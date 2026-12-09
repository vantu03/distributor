// SPDX-License-Identifier: MIT
// Tests for signed binary deltas (.distdelta) and zero-external-tool Linux
// packagers (DEB, RPM v4, SquashFS 4.0, AppImage), validated against real
// system readers (dpkg-deb and unsquashfs) when present on the host.
#include "LocalHttpServer.hpp"
#include "TestSupport.hpp"

#include "core/Install.hpp"
#include "core/Update.hpp"
#include "foundation/Process.hpp"
#include "package/Delta.hpp"
#include "package/LinuxPackages.hpp"
#include "package/Package.hpp"

#include <catch2/catch_test_macros.hpp>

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

        auto client = core::UpdateClient::open({root, std::nullopt, std::nullopt, false, nullptr});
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
}
