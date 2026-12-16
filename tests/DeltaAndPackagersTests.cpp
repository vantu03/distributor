// SPDX-License-Identifier: MIT
// Tests for signed binary deltas (.distdelta) and zero-external-tool Linux
// packagers (DEB, RPM v4, SquashFS 4.0, AppImage), validated against real
// system readers (dpkg-deb and unsquashfs) when present on the host.
#include "LocalHttpServer.hpp"
#include "TestSupport.hpp"

#include "core/Install.hpp"
#include "core/Update.hpp"
#include "foundation/Process.hpp"
#include "package/CodeSign.hpp"
#include "package/Delta.hpp"
#include "package/LinuxPackages.hpp"
#include "package/Package.hpp"
#include "package/PeResources.hpp"
#include "platform/macos/DsStore.hpp"
#if defined(__APPLE__)
#include "platform/macos/PlatformApple.hpp"
#include <sys/xattr.h>
#endif
#if defined(_WIN32)
#include <windows.h>
#include <winver.h>
#endif

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstring>
#include <random>

using namespace distributor;
using namespace distributor::package;
using test::TempDir;

namespace {

std::string pseudo_binary(std::size_t size, std::uint32_t seed) {
    std::mt19937 rng(seed);
    std::string out(size, '\0');
    for (std::size_t i = 0; i < size; ++i) out[i] = static_cast<char>(rng() & 0xffu);
    return out;
}

}  // namespace

TEST_CASE("signed binary delta compresses modified binaries, handles copies/renames and rejects tampering",
          "[delta][security]") {
    TempDir dir;
    auto keys = test::make_keys("com.example.delta");

    // 512 KiB pseudo-random binary: incompressible on its own, so a small
    // edit produces a dramatic delta saving.
    const std::string bin_v1 = pseudo_binary(512 * 1024, 42);
    std::string bin_v2 = bin_v1;
    for (std::size_t i = 0; i < 64; ++i) bin_v2[200000 + i] ^= 0x3cu;  // tiny patch in middle

    const std::string shared = pseudo_binary(256 * 1024, 99);
    const std::string moved = pseudo_binary(128 * 1024, 7);

    // v1 tree
    test::write(dir / "v1" / "app", bin_v1, true);
    test::write(dir / "v1" / "lib" / "shared.so", shared);
    test::write(dir / "v1" / "assets" / "old_name.dat", moved);
    test::write(dir / "v1" / "removed.txt", "bye");
    std::filesystem::create_symlink("shared.so", dir / "v1" / "lib" / "shared.so.1");

    // v2 tree
    test::write(dir / "v2" / "app", bin_v2, true);
    test::write(dir / "v2" / "lib" / "shared.so", shared);
    test::write(dir / "v2" / "assets" / "new_name.dat", moved);  // renamed identical file
    test::write(dir / "v2" / "added.txt", "hello");
    std::filesystem::create_symlink("shared.so", dir / "v2" / "lib" / "shared.so.1");

    auto pack = [&](const std::filesystem::path& in, std::string_view ver) {
        PackOptions o;
        o.input_dir = in;
        o.output_file = dir / ("pkg-" + std::string(ver) + ".distpkg");
        o.app_id = "com.example.delta";
        o.app_name = "DeltaApp";
        o.version = *Version::parse(ver);
        o.os = "linux";
        o.arch = "x64";
        o.entry = "app";
        o.zstd.level = 3;
        auto r = create_package(o, keys.release, CancelToken{});
        REQUIRE(r);
        return *r;
    };
    const auto p1 = pack(dir / "v1", "1.0.0");
    const auto p2 = pack(dir / "v2", "1.1.0");

    DeltaOptions dopt;
    dopt.from_package = p1.file;
    dopt.to_package = p2.file;
    dopt.output_file = dir / "delta-1.0.0-1.1.0.distdelta";
    dopt.root = keys.meta;
    dopt.zstd.level = 3;
    auto delta = create_delta(dopt, keys.release, CancelToken{});
    REQUIRE(delta);
    CHECK(delta->copied_files == 2);   // shared.so + renamed new_name.dat
    CHECK(delta->patched_files == 1);  // app
    CHECK(delta->full_files == 1);     // added.txt
    // Full package is ~896 KiB of random bytes; delta must be tiny (< 10 KiB).
    CHECK(delta->size < p2.size / 20);

    // Apply delta against v1 directory -> must match v2 bit-for-bit.
    auto applied = apply_delta(delta->file, dir / "v1", dir / "applied", keys.meta,
                               {"com.example.delta", "linux", "x64", *Version::parse("1.1.0")}, "1.0.0", nullptr,
                               CancelToken{});
    REQUIRE(applied);
    CHECK(test::read(dir / "applied" / "app") == bin_v2);
    CHECK(test::read(dir / "applied" / "lib" / "shared.so") == shared);
    CHECK(test::read(dir / "applied" / "assets" / "new_name.dat") == moved);
    CHECK(test::read(dir / "applied" / "added.txt") == "hello");
    CHECK_FALSE(std::filesystem::exists(dir / "applied" / "removed.txt"));
    CHECK(std::filesystem::read_symlink(dir / "applied" / "lib" / "shared.so.1") == "shared.so");
    CHECK(verify_tree(dir / "applied", *applied));

    // Reject wrong source version.
    CHECK(apply_delta(delta->file, dir / "v1", dir / "badver", keys.meta, {}, "0.9.0", nullptr, CancelToken{})
              .error().code == Errc::incompatible);

    // Reject untrusted signer.
    auto attacker = test::make_keys("com.example.delta");
    CHECK(apply_delta(delta->file, dir / "v1", dir / "badkey", attacker.meta, {}, "1.0.0", nullptr, CancelToken{})
              .error().code == Errc::signature_invalid);

    // Modifying an installed source file makes delta fail cleanly (so UpdateClient can fall back to full).
    test::write(dir / "v1" / "app", "corrupted");
    auto tampered = apply_delta(delta->file, dir / "v1", dir / "tampered", keys.meta, {}, "1.0.0", nullptr, CancelToken{});
    REQUIRE_FALSE(tampered);
    CHECK(tampered.error().code == Errc::hash_mismatch);
    CHECK_FALSE(std::filesystem::exists(dir / "tampered"));
}

#if !defined(_WIN32)
TEST_CASE("UpdateClient prefers delta updates and automatically falls back to full on damaged source",
          "[delta][update]") {
    TempDir dir;
    auto keys = test::make_keys("com.example.du");
    const std::string bin1 = pseudo_binary(300 * 1024, 1);
    std::string bin2 = bin1;
    bin2[1000] ^= 0x55;

    test::write(dir / "v1" / "app", bin1, true);
    test::write(dir / "v2" / "app", bin2, true);
    auto make_pkg = [&](const std::filesystem::path& in, std::string_view v) {
        PackOptions o;
        o.input_dir = in;
        o.output_file = dir / ("du-" + std::string(v) + ".distpkg");
        o.app_id = "com.example.du";
        o.app_name = "DU";
        o.version = *Version::parse(v);
        o.os = std::string(platform::current_os());
        o.arch = std::string(platform::current_arch());
        o.entry = "app";
        o.zstd.level = 1;
        return *create_package(o, keys.release, CancelToken{});
    };
    const auto p1 = make_pkg(dir / "v1", "1.0.0");
    const auto p2 = make_pkg(dir / "v2", "1.1.0");
    const auto d12 = *create_delta({p1.file, p2.file, dir / "du-1.0-1.1.distdelta", keys.meta, {.level = 1},
                                    default_max_patch_file_bytes, 0, nullptr},
                                   keys.release, CancelToken{});

    const auto repo = dir / "repo";
    std::filesystem::create_directories(repo / "packages");
    std::filesystem::create_directories(repo / "root");
    test::write(repo / "root" / "1.root.json", keys.root_envelope);
    REQUIRE(fs::copy_file(p2.file, repo / "packages" / p2.file.filename(), false));
    REQUIRE(fs::copy_file(d12.file, repo / "packages" / d12.file.filename(), false));

    ReleaseIndex idx;
    idx.version = 1;
    idx.app_id = "com.example.du";
    idx.channel = "stable";
    idx.published = platform::unix_now();
    idx.expires = idx.published + 86400;
    Release r;
    r.version = *Version::parse("1.1.0");
    r.published = idx.published;
    r.artifacts.push_back({std::string(platform::current_os()), std::string(platform::current_arch()),
                           ArtifactKind::full, "", "packages/" + fs::to_utf8(p2.file.filename()), p2.size, p2.sha256});
    r.artifacts.push_back({std::string(platform::current_os()), std::string(platform::current_arch()),
                           ArtifactKind::delta, "1.0.0", "packages/" + fs::to_utf8(d12.file.filename()), d12.size,
                           d12.sha256});
    idx.releases.push_back(r);
    test::write(repo / "release.stable.json",
                sign_envelope(payload_type_release, serialize_release_index(idx), {&keys.release}));

    test::LocalHttpServer server(repo);

    auto run_scenario = [&](bool corrupt_source) {
        const auto root = dir / (corrupt_source ? "inst_fallback" : "inst_delta");
        core::InstallOptions io;
        io.package = p1.file;
        io.root_metadata = keys.root_envelope;
        io.install_root = root;
        io.source_url = server.base_url();
        io.launcher_name = "app";
        io.desktop_integration = false;
        REQUIRE(core::install(io, CancelToken{}));
        if (corrupt_source) test::write(root / "versions" / "1.0.0" / "app", "modified-on-disk", true);

        core::ClientOptions co;
        co.install_root = root;
        auto client = core::UpdateClient::open(co);
        REQUIRE(client);
        auto upd = (*client)->check(CancelToken{});
        REQUIRE(upd);
        REQUIRE(upd->available);
        CHECK(upd->using_delta);
        CHECK(upd->download_size == d12.size);
        REQUIRE((*client)->download(*upd, nullptr, CancelToken{}));
        CHECK(test::read(root / "versions" / "1.1.0" / "app") == bin2);
    };

    run_scenario(false);  // fast delta path
    run_scenario(true);   // delta fails hash check -> automatic full fallback succeeds
}
#endif

TEST_CASE("native DEB, RPM v4, SquashFS 4.0 and AppImage writers produce valid packages", "[packagers][linux]") {
    TempDir dir;
    const auto in = dir / "app";
    test::write(in / "demo", "#!/bin/sh\necho ok\n", true);
    test::write(in / "lib" / "big.bin", pseudo_binary(300 * 1024, 123));  // > 2 SquashFS blocks
    test::write(in / "share" / "readme.txt", "hello world\n");
    test::write(in / "share" / "icon.png", "\x89PNG\r\n\x1a\nDEMOICON");
    std::filesystem::create_symlink("big.bin", in / "lib" / "big.link");

    LinuxPackageOptions o;
    o.input_dir = in;
    o.app_id = "com.example.demo";
    o.app_name = "Demo App";
    o.summary = "Demo cross-platform application";
    o.maintainer = "Distributor Tests <test@example.invalid>";
    o.license = "MIT";
    o.version = *Version::parse("2.3.4");
    o.arch = "x64";
    o.entry = "demo";
    o.icon = "share/icon.png";
    o.zstd.level = 3;
    o.mtime = 1765000000;

    SECTION("DEB validated by system dpkg-deb") {
        o.output_file = dir / "demo.deb";
        auto deb = create_deb(o, CancelToken{});
        REQUIRE(deb);
        CHECK(deb->size > 0);
        if (std::filesystem::is_regular_file("/usr/bin/dpkg-deb")) {
            REQUIRE(*process::run({"/usr/bin/dpkg-deb", {"--info", fs::to_utf8(deb->file)}, {}, {}, false}) == 0);
            REQUIRE(*process::run({"/usr/bin/dpkg-deb", {"--contents", fs::to_utf8(deb->file)}, {}, {}, false}) == 0);
            const auto out = dir / "deb-extracted";
            REQUIRE(*process::run({"/usr/bin/dpkg-deb", {"--extract", fs::to_utf8(deb->file), fs::to_utf8(out)}, {}, {}, false}) == 0);
            CHECK(test::read(out / "opt" / "com.example.demo" / "share" / "readme.txt") == "hello world\n");
            CHECK(test::read(out / "opt" / "com.example.demo" / "state" / "install.json").find("\"deb\"") != std::string::npos);
            CHECK(std::filesystem::read_symlink(out / "usr" / "bin" / "demo") == "/opt/com.example.demo/demo");
            CHECK(std::filesystem::is_regular_file(out / "usr" / "share" / "icons" / "hicolor" / "256x256" / "apps" /
                                                   "com.example.demo.png"));
            CHECK(test::read(out / "usr" / "share" / "applications" / "com.example.demo.desktop").find("Icon=com.example.demo") !=
                  std::string::npos);
        }
    }

    SECTION("RPM v4 verified structurally and detects tampering") {
        o.output_file = dir / "demo.rpm";
        auto rpm = create_rpm(o, CancelToken{});
        REQUIRE(rpm);
        auto sum = verify_rpm(rpm->file);
        REQUIRE(sum);
        CHECK(sum->name == "com.example.demo");
        CHECK(sum->version == "2.3.4");
        CHECK(sum->arch == "x86_64");
        CHECK(sum->payload_compressor == "zstd");
        CHECK(sum->file_count >= 7);

        auto bytes = test::read(rpm->file);
        bytes.back() ^= 0x01;
        test::write(dir / "bad.rpm", bytes);
        CHECK(verify_rpm(dir / "bad.rpm").error().code == Errc::hash_mismatch);
    }

    SECTION("SquashFS 4.0 validated by system unsquashfs") {
        const auto sqfs_path = dir / "demo.sqfs";
        auto sqfs = create_squashfs({in, sqfs_path, 3, 1765000000}, CancelToken{});
        REQUIRE(sqfs);
        CHECK(sqfs->size % 4096 == 0);
        if (std::filesystem::is_regular_file("/usr/bin/unsquashfs")) {
            const auto out = dir / "sqfs-extracted";
            REQUIRE(*process::run({"/usr/bin/unsquashfs", {"-d", fs::to_utf8(out), fs::to_utf8(sqfs_path)}, {}, {}, false}) == 0);
            CHECK(test::read(out / "lib" / "big.bin") == test::read(in / "lib" / "big.bin"));
            CHECK(test::read(out / "share" / "readme.txt") == "hello world\n");
            CHECK(std::filesystem::read_symlink(out / "lib" / "big.link") == "big.bin");
            CHECK((*fs::get_permissions(out / "demo") & 0111) != 0);
        }
    }

    SECTION("AppImage Type-2 assembly validated at runtime offset") {
        // Minimal 4 KiB synthetic ELF stub to verify offset/SquashFS layout
        // without bundling LGPL libfuse binaries in the repository.
        std::string elf(4096, '\0');
        elf[0] = 0x7f; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
        elf[8] = 'A'; elf[9] = 'I'; elf[10] = 0x02;
        test::write(dir / "fake-runtime", elf, true);
        o.output_file = dir / "demo.AppImage";
        auto ai = create_appimage({o, dir / "fake-runtime"}, CancelToken{});
        REQUIRE(ai);
        if (std::filesystem::is_regular_file("/usr/bin/unsquashfs")) {
            const auto out = dir / "ai-extracted";
            REQUIRE(*process::run({"/usr/bin/unsquashfs",
                                   {"-o", "4096", "-d", fs::to_utf8(out), fs::to_utf8(ai->file)},
                                   {}, {}, false}) == 0);
            CHECK(std::filesystem::is_regular_file(out / "AppRun"));
            CHECK(std::filesystem::is_regular_file(out / "com.example.demo.desktop"));
            CHECK(test::read(out / "usr" / "bin" / "share" / "readme.txt") == "hello world\n");
        }
    }

    SECTION("Portable ZIP writer produces valid DEFLATE/CRC32 archive") {
        const auto zip_path = dir / "demo.zip";
        auto z = create_portable_zip(in, zip_path, "DemoApp-2.3.4", "windows", CancelToken{});
        REQUIRE(z);
        CHECK(z->size > 22);
        const std::string raw = test::read(zip_path);
        REQUIRE(raw.size() >= 4);
        CHECK(raw[0] == 'P');
        CHECK(raw[1] == 'K');
        CHECK(raw[2] == '\x03');
        CHECK(raw[3] == '\x04');
        CHECK(raw.find("DemoApp-2.3.4/share/readme.txt") != std::string::npos);
        if (std::filesystem::is_regular_file("/usr/bin/unzip")) {
            REQUIRE(*process::run({"/usr/bin/unzip", {"-t", "-q", fs::to_utf8(zip_path)}, {}, {}, false}) == 0);
        }
    }

    SECTION("RPM header verifier survives random/mutated inputs") {
        o.output_file = dir / "seed.rpm";
        auto rpm = create_rpm(o, CancelToken{});
        REQUIRE(rpm);
        const std::string seed = test::read(rpm->file);
        std::mt19937 rng(0x52504Du);
        for (int i = 0; i < 64; ++i) {
            std::string m = seed;
            if (!m.empty()) m[rng() % m.size()] ^= static_cast<char>((rng() % 255) + 1);
            if (i % 3 == 0 && m.size() > 16) m.resize(rng() % m.size());
            const auto p = dir / std::format("fuzz-{}.rpm", i);
            test::write(p, m);
            (void)verify_rpm(p);
        }
        SUCCEED("RPM verifier survived mutated inputs");
    }
}

TEST_CASE("OS code signing planners generate exact argv sequences for macOS codesign+notarytool+stapler+spctl and Windows signtool",
          "[codesign][security]") {
    SECTION("macOS .app signing + notarization + stapling + spctl") {
        MacSignOptions mo;
        mo.identity = "Developer ID Application: Example Corp (TEAM123456)";
        mo.entitlements = "entitlements.plist";
        mo.keychain = "/tmp/build.keychain-db";
        mo.notarize = true;
        mo.notary_profile = "notary-prod";
        auto plan = plan_macos_sign("/tmp/MiniCut.app", mo, "/tmp/MiniCut.zip");
        REQUIRE(plan);
        REQUIRE(plan->size() == 7);
        CHECK((*plan)[0].executable == "/usr/bin/codesign");
        CHECK(std::ranges::find((*plan)[0].args, std::string("runtime")) != (*plan)[0].args.end());
        CHECK(std::ranges::find((*plan)[0].args, std::string("--timestamp")) != (*plan)[0].args.end());
        CHECK(std::ranges::find((*plan)[0].args, std::string("--keychain")) != (*plan)[0].args.end());
        CHECK((*plan)[1].executable == "/usr/bin/codesign");
        CHECK(std::ranges::find((*plan)[1].args, std::string("--verify")) != (*plan)[1].args.end());
        CHECK((*plan)[2].executable == "/usr/bin/ditto");
        CHECK(std::ranges::find((*plan)[2].args, std::string("--sequesterRsrc")) != (*plan)[2].args.end());
        CHECK((*plan)[3].executable == "/usr/bin/xcrun");
        CHECK((*plan)[3].args[0] == "notarytool");
        CHECK((*plan)[3].args[1] == "submit");
        CHECK(std::ranges::find((*plan)[3].args, std::string("--output-format")) != (*plan)[3].args.end());
        CHECK((*plan)[4].executable == "/usr/bin/xcrun");
        CHECK((*plan)[4].args[0] == "stapler");
        CHECK((*plan)[4].args[1] == "staple");
        CHECK((*plan)[5].executable == "/usr/bin/xcrun");
        CHECK((*plan)[5].args[0] == "stapler");
        CHECK((*plan)[5].args[1] == "validate");
        CHECK((*plan)[6].executable == "/usr/sbin/spctl");
        CHECK(std::ranges::find((*plan)[6].args, std::string("execute")) != (*plan)[6].args.end());
        REQUIRE(execute_sign_plan(*plan, nullptr, true));  // dry-run succeeds on Linux
    }

    SECTION("macOS .pkg uses separate installer_identity and .p8 API key notarization") {
        MacSignOptions mo;
        mo.identity = "Developer ID Application: Example Corp";
        mo.installer_identity = "Developer ID Installer: Example Corp";
        mo.notarize = true;
        mo.notary_key = "/tmp/AuthKey_QQHVA76523.p8";
        mo.notary_key_id = "QQHVA76523";
        mo.notary_issuer = "11111111-2222-3333-4444-555555555555";
        auto pkg_plan = plan_macos_sign("/tmp/MiniCut.pkg", mo);
        REQUIRE(pkg_plan);
        REQUIRE(pkg_plan->size() == 7);
        CHECK((*pkg_plan)[0].executable == "/usr/bin/productsign");
        CHECK(std::ranges::find((*pkg_plan)[0].args, std::string("Developer ID Installer: Example Corp")) !=
              (*pkg_plan)[0].args.end());
        CHECK((*pkg_plan)[3].args[0] == "notarytool");
        CHECK(std::ranges::find((*pkg_plan)[3].args, std::string("--key")) != (*pkg_plan)[3].args.end());
        CHECK(std::ranges::find((*pkg_plan)[3].args, std::string("QQHVA76523")) != (*pkg_plan)[3].args.end());
        CHECK((*pkg_plan)[4].args[0] == "stapler");
        CHECK((*pkg_plan)[6].executable == "/usr/sbin/spctl");
        CHECK(std::ranges::find((*pkg_plan)[6].args, std::string("install")) != (*pkg_plan)[6].args.end());

        auto dmg_plan = plan_macos_sign("/tmp/MiniCut.dmg", mo);
        REQUIRE(dmg_plan);
        REQUIRE(dmg_plan->size() == 6);
        CHECK((*dmg_plan)[0].executable == "/usr/bin/codesign");
        CHECK(std::ranges::find((*dmg_plan)[0].args, std::string("Developer ID Application: Example Corp")) !=
              (*dmg_plan)[0].args.end());
        CHECK((*dmg_plan)[5].executable == "/usr/sbin/spctl");
        CHECK(std::ranges::find((*dmg_plan)[5].args, std::string("context:primary-signature")) !=
              (*dmg_plan)[5].args.end());

        auto missing_id = plan_macos_sign("/tmp/MiniCut.dmg", MacSignOptions{});
        CHECK(missing_id.error().code == Errc::invalid_argument);
    }

    SECTION("Windows Authenticode signtool plan") {
        WindowsSignOptions wo;
        wo.cert_thumbprint = "ABCDEF0123456789";
        wo.description = "MiniCut";
        auto plan = plan_windows_sign("C:/dist/MiniCut-setup.exe", wo);
        REQUIRE(plan);
        REQUIRE(plan->size() == 2);
        CHECK((*plan)[0].executable == "signtool.exe");
        CHECK(std::ranges::find((*plan)[0].args, std::string("SHA256")) != (*plan)[0].args.end());
        CHECK(std::ranges::find((*plan)[0].args, std::string("/sha1")) != (*plan)[0].args.end());
        CHECK(std::ranges::find((*plan)[0].args, std::string("/d")) != (*plan)[0].args.end());
        CHECK(std::ranges::find((*plan)[0].args, std::string("MiniCut")) != (*plan)[0].args.end());
        CHECK((*plan)[1].args[0] == "verify");

        CHECK(plan_windows_sign("C:/dist/MiniCut-setup.exe", WindowsSignOptions{}).error().code ==
              Errc::invalid_argument);
    }
}

TEST_CASE("Windows PE resource builders encode VS_VERSIONINFO and ICO resources cleanly", "[pe][windows][unit]") {
    PeResourcePatch patch;
    patch.product_name = "MiniCut";
    patch.company_name = "Van Tu";
    patch.file_description = "MiniCut Setup";
    patch.file_version = "2.4.1";
    patch.internal_name = "MiniCut-setup";
    patch.original_filename = "MiniCut-2.4.1-windows-x64-setup.exe";

    auto blob = build_vs_version_info_blob(patch);
    REQUIRE(blob);
    REQUIRE(blob->size() > 100);
    // Verify VS_FIXEDFILEINFO signature 0xFEEF04BD exists in the blob.
    const std::array<std::byte, 4> sig = {std::byte{0xBD}, std::byte{0x04}, std::byte{0xEF}, std::byte{0xFE}};
    auto it = std::search(blob->begin(), blob->end(), sig.begin(), sig.end());
    REQUIRE(it != blob->end());
    const std::size_t off = static_cast<std::size_t>(it - blob->begin());
    REQUIRE(off + 16 <= blob->size());
    // FileVersionMS = (2 << 16) | 4 -> little-endian {0x04, 0x00, 0x02, 0x00}
    CHECK((*blob)[off + 8] == std::byte{4});
    CHECK((*blob)[off + 10] == std::byte{2});
    // FileVersionLS = (1 << 16) | 0 -> little-endian {0x00, 0x00, 0x01, 0x00}
    CHECK((*blob)[off + 14] == std::byte{1});

    // Build a valid minimal 1-frame ICO (header 6 + entry 16 + 8-byte PNG signature payload).
    std::vector<std::byte> ico(6 + 16 + 8, std::byte{0});
    ico[2] = std::byte{1};   // type = 1 (ICO)
    ico[4] = std::byte{1};   // count = 1
    ico[6] = std::byte{32};  // width
    ico[7] = std::byte{32};  // height
    ico[10] = std::byte{1};  // planes
    ico[12] = std::byte{32}; // bit count
    ico[14] = std::byte{8};  // bytes_in_res = 8
    ico[18] = std::byte{22}; // image_offset = 22
    const std::array<std::byte, 8> png_magic = {std::byte{0x89}, std::byte{'P'}, std::byte{'N'}, std::byte{'G'},
                                                std::byte{0x0D}, std::byte{0x0A}, std::byte{0x1A}, std::byte{0x0A}};
    std::copy(png_magic.begin(), png_magic.end(), ico.begin() + 22);

    auto parsed = parse_ico_for_pe_resources(ico);
    REQUIRE(parsed);
    REQUIRE(parsed->frames.size() == 1);
    CHECK(parsed->frames[0].width == 32);
    CHECK(parsed->frames[0].data.size() == 8);
    CHECK(parsed->group_icon_resource.size() == 6 + 14);
    // GRPICONDIRENTRY nID = 1 at bytes [18..19]
    CHECK(parsed->group_icon_resource[18] == std::byte{1});
    CHECK(parsed->group_icon_resource[19] == std::byte{0});

    // Reject truncated/invalid ICO cleanly.
    std::vector<std::byte> bad_ico = ico;
    bad_ico[14] = std::byte{99};  // out-of-bounds frame size
    CHECK_FALSE(parse_ico_for_pe_resources(bad_ico));

#if defined(_WIN32)
    // Live Win32 verification: copy distributor-updater.exe, patch VERSIONINFO + ICO,
    // then read back both resources + embedded manifest via official Win32 APIs.
    TempDir dir;
    const auto src_exe = std::filesystem::path(DISTRIBUTOR_TEST_BIN_DIR) / "distributor-updater.exe";
    const auto dst_exe = dir / "MiniCut-setup-test.exe";
    const auto ico_file = dir / "minicut.ico";
    REQUIRE(fs::copy_file(src_exe, dst_exe, true));
    test::write(ico_file, std::string(reinterpret_cast<const char*>(ico.data()), ico.size()));

    patch.icon_ico = ico_file;
    REQUIRE(patch_pe_resources(dst_exe, patch));

    DWORD dummy = 0;
    const DWORD ver_size = ::GetFileVersionInfoSizeW(dst_exe.c_str(), &dummy);
    REQUIRE(ver_size > 0);
    std::vector<std::byte> ver_buf(ver_size);
    REQUIRE(::GetFileVersionInfoW(dst_exe.c_str(), 0, ver_size, ver_buf.data()) != 0);

    auto query_str = [&](const wchar_t* subblock) -> std::wstring {
        void* ptr = nullptr;
        UINT len = 0;
        if (!::VerQueryValueW(ver_buf.data(), subblock, &ptr, &len) || !ptr || len == 0) return {};
        return std::wstring(static_cast<const wchar_t*>(ptr));
    };
    CHECK(query_str(L"\\StringFileInfo\\040904B0\\ProductName") == L"MiniCut");
    CHECK(query_str(L"\\StringFileInfo\\040904B0\\CompanyName") == L"Van Tu");
    CHECK(query_str(L"\\StringFileInfo\\040904B0\\FileVersion") == L"2.4.1");
    CHECK(query_str(L"\\StringFileInfo\\040904B0\\OriginalFilename") == L"MiniCut-2.4.1-windows-x64-setup.exe");

    HMODULE mod = ::LoadLibraryExW(dst_exe.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE);
    REQUIRE(mod != nullptr);
    CHECK(::FindResourceW(mod, MAKEINTRESOURCEW(1), RT_GROUP_ICON) != nullptr);
    CHECK(::FindResourceW(mod, MAKEINTRESOURCEW(1), RT_ICON) != nullptr);
    CHECK(::FindResourceW(mod, MAKEINTRESOURCEW(1), RT_MANIFEST) != nullptr);
    ::FreeLibrary(mod);

    // Verify automatic icon extraction from an existing PE executable (icon_from_exe, no .ico file).
    const auto dst_exe2 = dir / "MiniCut-setup-from-exe.exe";
    REQUIRE(fs::copy_file(src_exe, dst_exe2, true));
    PeResourcePatch auto_patch = patch;
    auto_patch.icon_ico.clear();
    auto_patch.icon_from_exe = dst_exe;
    REQUIRE(patch_pe_resources(dst_exe2, auto_patch));
    HMODULE mod2 = ::LoadLibraryExW(dst_exe2.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE);
    REQUIRE(mod2 != nullptr);
    CHECK(::FindResourceW(mod2, MAKEINTRESOURCEW(1), RT_GROUP_ICON) != nullptr);
    CHECK(::FindResourceW(mod2, MAKEINTRESOURCEW(1), RT_ICON) != nullptr);
    ::FreeLibrary(mod2);
#endif
}

#if defined(__APPLE__)
TEST_CASE("macOS DMG drag-and-drop layout, non-relocatable PKG, and ditto ZIP", "[macos][packagers]") {
    TempDir dir;
    const auto app = dir / "MiniCut.app";
    test::write(app / "Contents" / "Info.plist",
                "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
                "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
                "<plist version=\"1.0\"><dict>\n"
                "<key>CFBundleIdentifier</key><string>com.example.minicut</string>\n"
                "<key>CFBundleName</key><string>MiniCut</string>\n"
                "<key>CFBundleExecutable</key><string>MiniCut</string>\n"
                "<key>CFBundleIconFile</key><string>AppIcon</string>\n"
                "<key>CFBundleVersion</key><string>1.0.0</string>\n"
                "<key>CFBundlePackageType</key><string>APPL</string>\n"
                "</dict></plist>\n");
    test::write(app / "Contents" / "MacOS" / "MiniCut", "#!/bin/sh\necho MiniCut\n", true);
    test::write(app / "Contents" / "Resources" / "readme.txt", "hello\n");
    test::write(app / "Contents" / "Resources" / "AppIcon.icns", "icns\x00\x00\x00\x08");
    std::error_code ec;
    std::filesystem::create_symlink("../Resources/readme.txt", app / "Contents" / "MacOS" / "readme-link", ec);
    REQUIRE(!ec);

    // 1. DMG must contain MiniCut.app, Applications -> /Applications symlink, and .VolumeIcon.icns.
    const auto dmg = dir / "MiniCut-1.0.0-macos.dmg";
    REQUIRE(platform::macos::create_dmg(app, dmg, "MiniCut"));
    REQUIRE(std::filesystem::is_regular_file(dmg));
    const auto mnt = dir / "mnt";
    std::filesystem::create_directories(mnt);
    auto attach = process::run({"/usr/bin/hdiutil",
                                {"attach", "-readonly", "-nobrowse", "-mountpoint", fs::to_utf8(mnt), fs::to_utf8(dmg)},
                                {}, {}, false});
    REQUIRE(attach);
    REQUIRE(*attach == 0);
    struct DetachGuard {
        std::filesystem::path p;
        ~DetachGuard() {
            (void)process::run({"/usr/bin/hdiutil", {"detach", "-force", fs::to_utf8(p)}, {}, {}, false});
        }
    } detach_guard{mnt};
    CHECK(std::filesystem::is_directory(mnt / "MiniCut.app"));
    CHECK(std::filesystem::is_regular_file(mnt / "MiniCut.app" / "Contents" / "MacOS" / "MiniCut"));
    CHECK(std::filesystem::is_regular_file(mnt / ".VolumeIcon.icns"));
    CHECK(std::filesystem::is_regular_file(mnt / ".DS_Store"));
    std::array<unsigned char, 32> finder_info{};
    const ssize_t fi_len = ::getxattr(mnt.c_str(), "com.apple.FinderInfo", finder_info.data(), finder_info.size(), 0, 0);
    CHECK(fi_len == 32);
    CHECK((finder_info[8] & 0x04u) != 0u);  // kHasCustomIcon on HFS+ volume root
    CHECK(std::filesystem::is_symlink(std::filesystem::symlink_status(mnt / "Applications")));
    CHECK(std::filesystem::read_symlink(mnt / "Applications") == std::filesystem::path("/Applications"));

    // 2. PKG must be a non-relocatable productbuild archive supporting per-user + system installs.
    const auto pkg = dir / "MiniCut-1.0.0-macos.pkg";
    REQUIRE(platform::macos::create_pkg(app, pkg, "com.example.minicut", "1.0.0", "minicut",
                                        "MiniCut.app/Contents/MacOS/MiniCut", "MiniCut"));
    REQUIRE(std::filesystem::is_regular_file(pkg));
    const auto expanded = dir / "pkg-expanded";
    auto exp = process::run({"/usr/sbin/pkgutil", {"--expand-full", fs::to_utf8(pkg), fs::to_utf8(expanded)}, {}, {}, false});
    REQUIRE(exp);
    REQUIRE(*exp == 0);
    const std::string dist_xml = test::read(expanded / "Distribution");
    CHECK(dist_xml.find("<title>MiniCut</title>") != std::string::npos);
    CHECK(dist_xml.find("enable_currentUserHome=\"true\"") != std::string::npos);
    CHECK(dist_xml.find("enable_localSystem=\"true\"") != std::string::npos);

    // 3. ditto ZIP must preserve symlinks inside the .app bundle.
    const auto zip = dir / "MiniCut-1.0.0-macos.zip";
    REQUIRE(platform::macos::create_ditto_zip(app, zip));
    const auto unzipped = dir / "unzipped";
    auto unz = process::run({"/usr/bin/ditto", {"-x", "-k", fs::to_utf8(zip), fs::to_utf8(unzipped)}, {}, {}, false});
    REQUIRE(unz);
    REQUIRE(*unz == 0);
    CHECK(std::filesystem::is_symlink(
        std::filesystem::symlink_status(unzipped / "MiniCut.app" / "Contents" / "MacOS" / "readme-link")));
}
#endif

TEST_CASE("macOS DMG .DS_Store writer places app on left and Applications on right in compact window", "[packagers]") {
    auto read_u32be = [](const std::vector<std::byte>& buf, std::size_t off) -> std::uint32_t {
        return (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(buf[off + 0])) << 24) |
               (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(buf[off + 1])) << 16) |
               (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(buf[off + 2])) << 8) |
               static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(buf[off + 3]));
    };
    auto read_u16be = [](const std::vector<std::byte>& buf, std::size_t off) -> std::uint16_t {
        return static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(std::to_integer<std::uint8_t>(buf[off + 0])) << 8) |
            static_cast<std::uint16_t>(std::to_integer<std::uint8_t>(buf[off + 1])));
    };

    for (const std::string app_name : {"MiniCut.app", "Alpha.app"}) {
        platform::macos::DmgFinderLayout layout;
        layout.app_bundle_name = app_name;
        auto ds = platform::macos::build_dmg_ds_store(layout);
        REQUIRE(ds);
        REQUIRE(ds->size() == 10244);

        // Alignment header + Bud1 magic + root B-tree block address.
        CHECK(read_u32be(*ds, 0) == 1u);
        CHECK(std::memcmp(ds->data() + 4, "Bud1", 4) == 0);
        CHECK(read_u32be(*ds, 4 + 16) == 0x100Cu);

        // DSDB superblock at file offset 4 + 0x40.
        CHECK(read_u32be(*ds, 4 + 0x40 + 0) == 2u);     // root node = block 2
        CHECK(read_u32be(*ds, 4 + 0x40 + 4) == 0u);     // levels = 0
        CHECK(read_u32be(*ds, 4 + 0x40 + 8) == 6u);     // 6 records
        CHECK(read_u32be(*ds, 4 + 0x40 + 12) == 1u);    // 1 node
        CHECK(read_u32be(*ds, 4 + 0x40 + 16) == 4096u); // 4096-byte page

        // Parse leaf node at file offset 4 + 0x1000 and verify ordering, bplist blobs, and Iloc coordinates.
        std::size_t cur = 4 + 0x1000;
        CHECK(read_u32be(*ds, cur) == 0u);
        cur += 4;
        const std::uint32_t count = read_u32be(*ds, cur);
        cur += 4;
        REQUIRE(count == 6u);

        std::uint32_t app_x = 0, app_y = 0, apps_x = 0, apps_y = 0;
        bool saw_bwsp = false, saw_icvp = false, saw_vstl = false, saw_vsrn = false;
        std::string prev_sort_key;
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::uint32_t u16_len = read_u32be(*ds, cur);
            cur += 4;
            std::string fname;
            fname.reserve(u16_len);
            for (std::uint32_t j = 0; j < u16_len; ++j) {
                fname.push_back(static_cast<char>(read_u16be(*ds, cur)));
                cur += 2;
            }
            const std::string code(reinterpret_cast<const char*>(ds->data() + cur), 4);
            const std::string dtype(reinterpret_cast<const char*>(ds->data() + cur + 4), 4);
            cur += 8;

            std::string lower_name = fname;
            for (char& ch : lower_name) {
                if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + 32);
            }
            const std::string sort_key = lower_name + '\0' + code;
            if (!prev_sort_key.empty()) CHECK(prev_sort_key < sort_key);
            prev_sort_key = sort_key;

            if (dtype == "blob") {
                const std::uint32_t blen = read_u32be(*ds, cur);
                cur += 4;
                const std::string_view payload(reinterpret_cast<const char*>(ds->data() + cur), blen);
                cur += blen;
                if (fname == "." && code == "bwsp") {
                    saw_bwsp = true;
                    CHECK(payload.starts_with("bplist00"));
                    CHECK(payload.find("{{260, 220}, {540, 320}}") != std::string_view::npos);
                    CHECK(payload.find("SidebarWidth") != std::string_view::npos);
                } else if (fname == "." && code == "icvp") {
                    saw_icvp = true;
                    CHECK(payload.starts_with("bplist00"));
                    CHECK(payload.find("arrangeBy") != std::string_view::npos);
                } else if (code == "Iloc") {
                    REQUIRE(blen == 16u);
                    const std::uint32_t x = read_u32be(*ds, cur - blen);
                    const std::uint32_t y = read_u32be(*ds, cur - blen + 4);
                    if (fname == app_name) {
                        app_x = x;
                        app_y = y;
                    } else if (fname == "Applications") {
                        apps_x = x;
                        apps_y = y;
                    }
                }
            } else if (dtype == "long") {
                const std::uint32_t val = read_u32be(*ds, cur);
                cur += 4;
                if (fname == "." && code == "vSrn") {
                    saw_vsrn = true;
                    CHECK(val == 1u);
                }
            } else if (dtype == "type") {
                const std::string_view val(reinterpret_cast<const char*>(ds->data() + cur), 4);
                cur += 4;
                if (fname == "." && code == "vstl") {
                    saw_vstl = true;
                    CHECK(val == "icnv");
                }
            } else {
                FAIL("unexpected DS_Store dtype: " << dtype);
            }
        }
        CHECK(saw_bwsp);
        CHECK(saw_icvp);
        CHECK(saw_vsrn);
        CHECK(saw_vstl);
        CHECK(app_x == 145u);
        CHECK(app_y == 140u);
        CHECK(apps_x == 395u);
        CHECK(apps_y == 140u);
        CHECK(app_x < apps_x);
    }

    platform::macos::DmgFinderLayout empty;
    CHECK(!platform::macos::build_dmg_ds_store(empty));
}
