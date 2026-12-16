// SPDX-License-Identifier: MIT
// Unit and CLI E2E tests for macOS Universal Binary (lipo) merging, Mach-O
// inspection, multi-arch packaging (split arm64/x64 + merged universal), and
// universal update fallback.
#include "LocalHttpServer.hpp"
#include "TestSupport.hpp"

#include "core/Update.hpp"
#include "foundation/Fs.hpp"
#include "foundation/Process.hpp"
#include "foundation/Runtime.hpp"
#include "package/Delta.hpp"
#include "package/Metadata.hpp"
#include "package/Package.hpp"
#include "package/Signing.hpp"
#include "package/UniversalMacos.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

using namespace distributor;
using test::TempDir;

namespace {

namespace stdfs = std::filesystem;

void push_be32(std::string& out, std::uint32_t v) {
    out.push_back(static_cast<char>((v >> 24u) & 0xFFu));
    out.push_back(static_cast<char>((v >> 16u) & 0xFFu));
    out.push_back(static_cast<char>((v >> 8u) & 0xFFu));
    out.push_back(static_cast<char>(v & 0xFFu));
}

void push_le32(std::string& out, std::uint32_t v) {
    out.push_back(static_cast<char>(v & 0xFFu));
    out.push_back(static_cast<char>((v >> 8u) & 0xFFu));
    out.push_back(static_cast<char>((v >> 16u) & 0xFFu));
    out.push_back(static_cast<char>((v >> 24u) & 0xFFu));
}

void push_be64(std::string& out, std::uint64_t v) {
    push_be32(out, static_cast<std::uint32_t>(v >> 32u));
    push_be32(out, static_cast<std::uint32_t>(v & 0xFFFFFFFFu));
}

// Synthetic thin 64-bit little-endian Mach-O header + payload.
std::string make_thin_macho(std::uint32_t cpu_type, std::string_view tag) {
    std::string out;
    push_be32(out, 0xCFFAEDFEu);  // MH_CIGAM_64 (little-endian 64-bit Mach-O)
    push_le32(out, cpu_type);
    push_le32(out, 0);   // cpusubtype
    push_le32(out, 2);   // MH_EXECUTE
    push_le32(out, 0);   // ncmds
    push_le32(out, 0);   // sizeofcmds
    push_le32(out, 0);   // flags
    push_le32(out, 0);   // reserved
    out.append(tag);
    return out;
}

// Synthetic 32-bit FAT universal Mach-O header with arbitrary CPU slices.
std::string make_fat_macho(const std::vector<std::uint32_t>& cpus, std::string_view payload) {
    std::string out;
    push_be32(out, 0xCAFEBABEu);
    push_be32(out, static_cast<std::uint32_t>(cpus.size()));
    std::uint32_t offset = 8u + static_cast<std::uint32_t>(cpus.size()) * 20u;
    for (std::uint32_t cpu : cpus) {
        push_be32(out, cpu);
        push_be32(out, 0);  // cpusubtype
        push_be32(out, offset);
        push_be32(out, static_cast<std::uint32_t>(payload.size()));
        push_be32(out, 14);  // align
    }
    out.append(payload);
    return out;
}

// Synthetic 64-bit FAT universal Mach-O header.
std::string make_fat64_macho(const std::vector<std::uint32_t>& cpus, std::string_view payload) {
    std::string out;
    push_be32(out, 0xCAFEBABFu);
    push_be32(out, static_cast<std::uint32_t>(cpus.size()));
    std::uint64_t offset = 8u + static_cast<std::uint64_t>(cpus.size()) * 32u;
    for (std::uint32_t cpu : cpus) {
        push_be32(out, cpu);
        push_be32(out, 0);  // cpusubtype
        push_be64(out, offset);
        push_be64(out, payload.size());
        push_be32(out, 14);  // align
        push_be32(out, 0);   // reserved
    }
    out.append(payload);
    return out;
}

// Java `.class` file shares 0xCAFEBABE magic but bytes 4..7 hold (minor=0, major=61).
std::string make_java_class_bytes() {
    std::string out;
    push_be32(out, 0xCAFEBABEu);
    push_be32(out, 61u);  // minor=0, major=61 (Java 17)
    out.append(128, 'J');
    return out;
}

constexpr std::uint32_t kArm64Cpu = 0x0100000Cu;
constexpr std::uint32_t kX64Cpu = 0x01000007u;

#if !defined(_WIN32)
// Tiny POSIX mock `lipo` script that validates `-create <in1> <in2> -output <out>`
// and writes a real FAT Mach-O header (arm64 + x86_64) followed by both slices.
stdfs::path create_mock_lipo(const stdfs::path& dir) {
    const stdfs::path script = dir / "mock-lipo.sh";
    const std::string body = R"(#!/bin/sh
set -eu
if [ "$#" -ne 5 ] || [ "$1" != "-create" ] || [ "$4" != "-output" ]; then
    echo "unexpected args: $*" >&2
    exit 2
fi
in1="$2"
in2="$3"
out="$5"
# FAT_MAGIC (CAFEBABE), nfat_arch=2, arm64 (0100000C) + x86_64 (01000007) 20-byte entries
printf '\312\376\272\276\000\000\000\002' > "$out"
printf '\001\000\000\014\000\000\000\000\000\000\000\060\000\000\000\040\000\000\000\016' >> "$out"
printf '\001\000\000\007\000\000\000\000\000\000\000\120\000\000\000\040\000\000\000\016' >> "$out"
cat "$in1" "$in2" >> "$out"
)";
    test::write(script, body, true);
    return script;
}
#endif

void create_fake_app_tree(const stdfs::path& root, std::uint32_t cpu, std::string_view plist_content,
                          std::string_view sig_content) {
    const stdfs::path app = root / "Demo.app" / "Contents";
    test::write(app / "MacOS" / "Demo", make_thin_macho(cpu, cpu == kArm64Cpu ? "ARM64-MAIN" : "X64-MAIN"), true);
    test::write(app / "Frameworks" / "Core.framework" / "Versions" / "A" / "Core",
                make_thin_macho(cpu, cpu == kArm64Cpu ? "ARM64-FW" : "X64-FW"), true);
    test::write(app / "Frameworks" / "AlreadyUniversal.dylib",
                make_fat_macho({kArm64Cpu, kX64Cpu}, "PREMERGED-UNIVERSAL"), true);
    test::write(app / "Resources" / "Helper.class", make_java_class_bytes(), false);
    test::write(app / "Info.plist", plist_content, false);
    test::write(app / "_CodeSignature" / "CodeResources", sig_content, false);
#if !defined(_WIN32)
    std::error_code ec;
    stdfs::create_symlink("A", app / "Frameworks" / "Core.framework" / "Versions" / "Current", ec);
    REQUIRE(!ec);
    stdfs::create_symlink("Versions/Current/Core", app / "Frameworks" / "Core.framework" / "Core", ec);
    REQUIRE(!ec);
#endif
}

int run_cli(const stdfs::path& cwd, std::vector<std::string> args) {
    process::SpawnOptions o;
    o.executable = stdfs::path(DISTRIBUTOR_TEST_BIN_DIR) / core::executable_name("distributor");
    o.args = std::move(args);
    o.working_directory = cwd;
    auto rc = process::run(o);
    REQUIRE(rc);
    return *rc;
}

}  // namespace

TEST_CASE("runtime: macOS universal package arch support and host compatibility", "[universal][unit]") {
    CHECK(platform::is_supported_package_arch("macos", "arm64"));
    CHECK(platform::is_supported_package_arch("macos", "x64"));
    CHECK(platform::is_supported_package_arch("macos", "universal"));
    CHECK_FALSE(platform::is_supported_package_arch("linux", "universal"));
    CHECK_FALSE(platform::is_supported_package_arch("windows", "universal"));
    CHECK_FALSE(platform::is_supported_package_arch("macos", "ppc64"));

    CHECK(platform::is_arch_compatible("macos", "universal", "arm64"));
    CHECK(platform::is_arch_compatible("macos", "universal", "x64"));
    CHECK(platform::is_arch_compatible("macos", "arm64", "arm64"));
    CHECK_FALSE(platform::is_arch_compatible("macos", "arm64", "x64"));
    CHECK_FALSE(platform::is_arch_compatible("macos", "x64", "arm64"));
    CHECK_FALSE(platform::is_arch_compatible("linux", "universal", "x64"));
    CHECK_FALSE(platform::is_arch_compatible("windows", "universal", "x64"));
}

TEST_CASE("macho: inspects thin, fat32, fat64, and ignores Java .class files", "[universal][unit]") {
    TempDir tmp;
    const stdfs::path arm = tmp / "bin-arm64";
    const stdfs::path x64 = tmp / "bin-x64";
    const stdfs::path fat32 = tmp / "bin-fat32";
    const stdfs::path fat64 = tmp / "bin-fat64";
    const stdfs::path java_cls = tmp / "Hello.class";
    const stdfs::path txt = tmp / "readme.txt";

    test::write(arm, make_thin_macho(kArm64Cpu, "A"), true);
    test::write(x64, make_thin_macho(kX64Cpu, "X"), true);
    test::write(fat32, make_fat_macho({kArm64Cpu, kX64Cpu}, "U32"), true);
    test::write(fat64, make_fat64_macho({kArm64Cpu, kX64Cpu}, "U64"), true);
    test::write(java_cls, make_java_class_bytes(), false);
    test::write(txt, "plain text", false);

    auto ia = package::inspect_macho(arm);
    REQUIRE(ia);
    CHECK(ia->kind == package::MachOKind::thin_arm64);
    CHECK(ia->is_64);
    CHECK(ia->has_arch("arm64"));
    CHECK_FALSE(ia->has_arch("x64"));

    auto ix = package::inspect_macho(x64);
    REQUIRE(ix);
    CHECK(ix->kind == package::MachOKind::thin_x64);
    CHECK(ix->has_arch("x64"));
    CHECK_FALSE(ix->has_arch("arm64"));

    auto if32 = package::inspect_macho(fat32);
    REQUIRE(if32);
    CHECK(if32->kind == package::MachOKind::fat);
    CHECK(if32->is_universal_arm64_x64());
    CHECK_FALSE(if32->is_64);

    auto if64 = package::inspect_macho(fat64);
    REQUIRE(if64);
    CHECK(if64->kind == package::MachOKind::fat);
    CHECK(if64->is_universal_arm64_x64());
    CHECK(if64->is_64);

    auto ij = package::inspect_macho(java_cls);
    REQUIRE(ij);
    CHECK(ij->kind == package::MachOKind::none);
    CHECK_FALSE(ij->is_macho());

    auto it = package::inspect_macho(txt);
    REQUIRE(it);
    CHECK(it->kind == package::MachOKind::none);
}

TEST_CASE("universal merge: plans bundle merge, catches duplicate arch & conflicts, and executes with mock lipo",
          "[universal][unit]") {
    TempDir tmp;
    const stdfs::path arm_root = tmp / "arm64";
    const stdfs::path x64_root = tmp / "x64";
    const stdfs::path out_root = tmp / "universal";

    create_fake_app_tree(arm_root, kArm64Cpu, "<plist>v1</plist>", "arm-sig");
    create_fake_app_tree(x64_root, kX64Cpu, "<plist>v1</plist>", "x64-sig");

    // Passing two arm64 builds must be caught immediately by Mach-O arch validation.
    {
        package::UniversalMergeOptions bad;
        bad.arm64_input = arm_root;
        bad.x64_input = arm_root;
        bad.output_path = tmp / "bad-dup";
        auto res = package::plan_universal_merge(bad);
        REQUIRE_FALSE(res);
        CHECK(res.error().code == Errc::incompatible);
    }

    // Conflicting non-Mach-O file fails under default policy, succeeds with prefer_arm64 / prefer_x64.
    {
        const stdfs::path x64_diff = tmp / "x64-diff";
        create_fake_app_tree(x64_diff, kX64Cpu, "<plist>v1-x64-only</plist>", "x64-sig");

        package::UniversalMergeOptions opts;
        opts.arm64_input = arm_root;
        opts.x64_input = x64_diff;
        opts.output_path = tmp / "conflict-out";
        auto fail_res = package::plan_universal_merge(opts);
        REQUIRE_FALSE(fail_res);
        CHECK(fail_res.error().code == Errc::incompatible);

        opts.conflict_policy = package::UniversalConflictPolicy::prefer_x64;
        auto ok_res = package::plan_universal_merge(opts);
        REQUIRE(ok_res);
        CHECK(ok_res->resolved_conflicts == 1);
    }

    // Valid bundle merge plan: 2 thin Mach-O binaries merged, 1 already-universal copied,
    // Java .class + Info.plist copied, _CodeSignature stripped, symlinks preserved.
    package::UniversalMergeOptions opts;
    opts.arm64_input = arm_root;
    opts.x64_input = x64_root;
    opts.output_path = out_root;
#if !defined(_WIN32)
    opts.lipo_executable = fs::to_utf8(create_mock_lipo(tmp.path()));
#endif
    auto plan = package::plan_universal_merge(opts);
    REQUIRE(plan);
    CHECK(plan->is_directory);
    CHECK(plan->merged_binaries == 2);
    CHECK(plan->preserved_universal_binaries == 1);
    CHECK(plan->copied_files == 2);  // Info.plist + Helper.class
    CHECK(plan->skipped_signatures >= 2);  // _CodeSignature dir + CodeResources
#if !defined(_WIN32)
    CHECK(plan->symlinks == 2);

    // Dry run must not write output_path.
    auto dry = package::execute_universal_merge(*plan, {}, true);
    REQUIRE(dry);
    CHECK(dry->dry_run);
    CHECK_FALSE(stdfs::exists(out_root));

    // Real execution via mock lipo.
    auto rep = package::execute_universal_merge(*plan, {}, false);
    REQUIRE(rep);
    CHECK(rep->merged_binaries == 2);
    CHECK(stdfs::is_directory(out_root / "Demo.app"));
    CHECK_FALSE(stdfs::exists(out_root / "Demo.app" / "Contents" / "_CodeSignature"));

    auto main_info = package::inspect_macho(out_root / "Demo.app" / "Contents" / "MacOS" / "Demo");
    REQUIRE(main_info);
    CHECK(main_info->is_universal_arm64_x64());
    auto fw_info =
        package::inspect_macho(out_root / "Demo.app" / "Contents" / "Frameworks" / "Core.framework" / "Versions" / "A" / "Core");
    REQUIRE(fw_info);
    CHECK(fw_info->is_universal_arm64_x64());

    // Symlinks must stay symlinks with exact relative targets.
    const stdfs::path cur_link = out_root / "Demo.app" / "Contents" / "Frameworks" / "Core.framework" / "Versions" / "Current";
    CHECK(stdfs::is_symlink(stdfs::symlink_status(cur_link)));
    CHECK(fs::to_utf8(stdfs::read_symlink(cur_link)) == "A");

    // Java .class copied intact (not passed through lipo).
    CHECK(test::read(out_root / "Demo.app" / "Contents" / "Resources" / "Helper.class") == make_java_class_bytes());

    // Single-file Mach-O merge + atomic overwrite of existing target.
    const stdfs::path single_out = tmp / "single-universal";
    test::write(single_out, "stale-old-content", false);
    package::UniversalMergeOptions single_opts;
    single_opts.arm64_input = arm_root / "Demo.app" / "Contents" / "MacOS" / "Demo";
    single_opts.x64_input = x64_root / "Demo.app" / "Contents" / "MacOS" / "Demo";
    single_opts.output_path = single_out;
    single_opts.lipo_executable = opts.lipo_executable;
    auto single_plan = package::plan_universal_merge(single_opts);
    REQUIRE(single_plan);
    CHECK_FALSE(single_plan->is_directory);
    CHECK(single_plan->merged_binaries == 1);
    auto single_rep = package::execute_universal_merge(*single_plan, {}, false);
    REQUIRE(single_rep);
    auto single_info = package::inspect_macho(single_out);
    REQUIRE(single_info);
    CHECK(single_info->is_universal_arm64_x64());
#endif
}

TEST_CASE("package & delta: macos/universal .distpkg and .distdelta work; non-macos universal rejected",
          "[universal][unit]") {
    TempDir tmp;
    auto keys = test::make_keys("com.example.macuni");
    const stdfs::path v1_dir = tmp / "v1";
    const stdfs::path v2_dir = tmp / "v2";
    test::write(v1_dir / "Demo.app" / "Contents" / "MacOS" / "Demo",
                make_fat_macho({kArm64Cpu, kX64Cpu}, "V1-UNIVERSAL-PAYLOAD"), true);
    test::write(v1_dir / "Demo.app" / "Contents" / "Info.plist", "<plist>1.0.0</plist>", false);

    test::write(v2_dir / "Demo.app" / "Contents" / "MacOS" / "Demo",
                make_fat_macho({kArm64Cpu, kX64Cpu}, "V2-UNIVERSAL-PAYLOAD-EXTENDED"), true);
    test::write(v2_dir / "Demo.app" / "Contents" / "Info.plist", "<plist>1.1.0</plist>", false);

    // Linux/Windows universal must be rejected.
    package::PackOptions bad_linux;
    bad_linux.input_dir = v1_dir;
    bad_linux.output_file = tmp / "bad-linux.distpkg";
    bad_linux.app_id = "com.example.macuni";
    bad_linux.version = *Version::parse("1.0.0");
    bad_linux.os = "linux";
    bad_linux.arch = "universal";
    bad_linux.entry = "Demo.app/Contents/MacOS/Demo";
    CHECK_FALSE(package::create_package(bad_linux, keys.release, CancelToken{}));

    // macOS universal succeeds.
    package::PackOptions p1 = bad_linux;
    p1.os = "macos";
    p1.output_file = tmp / "v1-macos-universal.distpkg";
    REQUIRE(package::create_package(p1, keys.release, CancelToken{}));
    auto m1 = package::read_manifest(p1.output_file, keys.meta);
    REQUIRE(m1);
    CHECK(m1->os == "macos");
    CHECK(m1->arch == "universal");

    package::PackOptions p2 = p1;
    p2.input_dir = v2_dir;
    p2.version = *Version::parse("1.1.0");
    p2.output_file = tmp / "v2-macos-universal.distpkg";
    REQUIRE(package::create_package(p2, keys.release, CancelToken{}));

    // macOS universal delta roundtrip.
    package::DeltaOptions dopt;
    dopt.from_package = p1.output_file;
    dopt.to_package = p2.output_file;
    dopt.output_file = tmp / "delta-universal.distdelta";
    dopt.root = keys.meta;
    REQUIRE(package::create_delta(dopt, keys.release, CancelToken{}));

    const stdfs::path applied = tmp / "applied-v2";
    auto dm = package::apply_delta(dopt.output_file, v1_dir, applied, keys.meta,
                                   {"com.example.macuni", "macos", "universal", *Version::parse("1.1.0")}, "1.0.0",
                                   nullptr, CancelToken{});
    REQUIRE(dm);
    CHECK(dm->arch == "universal");
    CHECK(test::read(applied / "Demo.app" / "Contents" / "Info.plist") == "<plist>1.1.0</plist>");
}

TEST_CASE("update client: macOS split arch prefers native build and falls back to macos/universal",
          "[universal][integration]") {
    TempDir tmp;
    auto keys = test::make_keys("com.example.macuni");
    const stdfs::path server_dir = tmp / "server";
    stdfs::create_directories(server_dir / "root");
    test::write(server_dir / "root" / "1.root.json", keys.root_envelope);
    test::write(server_dir / "root.json", keys.root_envelope);

    test::LocalHttpServer server(server_dir);

    // 1. Release index containing all 3 artifacts (arm64, x64, universal):
    //    each client picks its exact matching arch.
    {
        package::ReleaseIndex idx;
        idx.version = 1;
        idx.app_id = "com.example.macuni";
        idx.channel = "stable";
        idx.published = platform::unix_now();
        idx.expires = idx.published + 86400;
        package::Release rel;
        rel.version = *Version::parse("2.0.0");
        rel.published = idx.published;
        rel.artifacts.push_back({"macos", "arm64", package::ArtifactKind::full, "", "packages/app-arm64.distpkg", 100,
                                 std::string(64, 'a')});
        rel.artifacts.push_back({"macos", "x64", package::ArtifactKind::full, "", "packages/app-x64.distpkg", 100,
                                 std::string(64, 'b')});
        rel.artifacts.push_back({"macos", "universal", package::ArtifactKind::full, "",
                                 "packages/app-universal.distpkg", 180, std::string(64, 'c')});
        idx.releases.push_back(rel);
        test::write(server_dir / "release.stable.json",
                    package::sign_envelope(package::payload_type_release, package::serialize_release_index(idx),
                                           {&keys.release}));

        core::ClientOptions uo;
        uo.app_id = "com.example.macuni";
        uo.current_version = "1.0.0";
        uo.source_url = server.base_url();
        uo.trusted_root_metadata = keys.root_envelope;
        uo.allow_insecure_http = true;
        auto client = core::UpdateClient::open(uo);
        REQUIRE(client);

        core::CheckOptions co;
        co.platform = "macos";
        co.arch = "arm64";
        auto r_arm = (*client)->check(co, CancelToken{});
        REQUIRE(r_arm);
        CHECK(r_arm->available);
        CHECK(r_arm->artifact.arch == "arm64");

        co.arch = "x64";
        auto r_x64 = (*client)->check(co, CancelToken{});
        REQUIRE(r_x64);
        CHECK(r_x64->available);
        CHECK(r_x64->artifact.arch == "x64");

        co.arch = "universal";
        auto r_uni = (*client)->check(co, CancelToken{});
        REQUIRE(r_uni);
        CHECK(r_uni->available);
        CHECK(r_uni->artifact.arch == "universal");
    }

    // 2. Release index containing ONLY macos/universal:
    //    both arm64 and x64 clients fall back cleanly to universal.
    {
        package::ReleaseIndex idx;
        idx.version = 2;
        idx.app_id = "com.example.macuni";
        idx.channel = "stable";
        idx.published = platform::unix_now();
        idx.expires = idx.published + 86400;
        package::Release rel;
        rel.version = *Version::parse("2.1.0");
        rel.published = idx.published;
        rel.artifacts.push_back({"macos", "universal", package::ArtifactKind::full, "",
                                 "packages/app-universal-2.1.distpkg", 200, std::string(64, 'd')});
        idx.releases.push_back(rel);
        test::write(server_dir / "release.stable.json",
                    package::sign_envelope(package::payload_type_release, package::serialize_release_index(idx),
                                           {&keys.release}));

        core::ClientOptions uo;
        uo.app_id = "com.example.macuni";
        uo.current_version = "1.0.0";
        uo.source_url = server.base_url();
        uo.trusted_root_metadata = keys.root_envelope;
        uo.allow_insecure_http = true;
        auto client = core::UpdateClient::open(uo);
        REQUIRE(client);

        for (const char* client_arch : {"arm64", "x64"}) {
            core::CheckOptions co;
            co.platform = "macos";
            co.arch = client_arch;
            auto r = (*client)->check(co, CancelToken{});
            REQUIRE(r);
            CHECK(r->available);
            CHECK(r->version == "2.1.0");
            CHECK(r->artifact.arch == "universal");
        }
    }

    // 3. Direct manifest.json containing ONLY macos-universal:
    //    arm64 client verifies signature against macos-universal and resolves universal artifact.
    {
        package::ServerManifest sm;
        sm.app_id = "com.example.macuni";
        sm.channel = "stable";
        sm.version = *Version::parse("2.2.0");
        sm.published = platform::unix_now();
        sm.expires = sm.published + 86400;
        package::ServerManifestPlatform p;
        p.download_url = "packages/app-2.2.0-macos-universal.distpkg";
        p.sha256 = std::string(64, 'e');
        p.size = 222;
        p.in_app_install = true;
        package::sign_server_manifest_platform(sm, "macos-universal", p, keys.release);
        sm.platforms["macos-universal"] = p;
        test::write(server_dir / "manifest.json", package::serialize_server_manifest(sm));

        core::ClientOptions uo;
        uo.app_id = "com.example.macuni";
        uo.current_version = "1.0.0";
        uo.source_url = server.base_url() + "/manifest.json";
        uo.trusted_root_metadata = keys.root_envelope;
        uo.allow_insecure_http = true;
        auto client = core::UpdateClient::open(uo);
        REQUIRE(client);

        core::CheckOptions co;
        co.platform = "macos";
        co.arch = "arm64";
        auto r = (*client)->check(co, CancelToken{});
        REQUIRE(r);
        CHECK(r->available);
        CHECK(r->version == "2.2.0");
        CHECK(r->artifact.arch == "universal");
    }
}

#if !defined(_WIN32)
TEST_CASE("cli e2e: lipo + multi-arch package (split arm64/x64, merged universal, and all 3) + release",
          "[universal][e2e]") {
    TempDir tmp;
    const stdfs::path project = tmp / "project";
    const stdfs::path arm_in = project / "build" / "macos" / "arm64";
    const stdfs::path x64_in = project / "build" / "macos" / "x64";
    const stdfs::path mock_lipo = create_mock_lipo(tmp.path());

    create_fake_app_tree(arm_in, kArm64Cpu, "<plist>1.0.0</plist>", "arm-sig");
    create_fake_app_tree(x64_in, kX64Cpu, "<plist>1.0.0</plist>", "x64-sig");

    test::write(project / "distributor.yaml", std::format(R"(app:
  id: com.example.macapp
  name: Mac Demo
  version: 1.0.0
  publisher: Distributor Universal E2E
  entry: Demo.app/Contents/MacOS/Demo
build:
  provider: prebuilt
targets:
  macos:
    archs: [arm64, x64, universal]
    inputs:
      arm64: build/macos/arm64
      x64: build/macos/x64
    formats: [distpkg, zip]
    on_conflict: fail
    lipo: {}
updates:
  channel: stable
  repository: https://downloads.example.com/com.example.macapp/
  metadata_expiry_days: 30
signing:
  release_key: keys/release.key
  root_key: keys/root.key
  root_metadata: keys/root.json
output:
  dir: dist
  repository: dist/repository
package:
  zstd_level: 1
)",
                                                          fs::to_utf8(mock_lipo)));

    REQUIRE(run_cli(project, {"keygen", "--quiet"}) == 0);

    // 1. Standalone `distributor lipo` dry-run and real merge.
    const stdfs::path manual_uni = tmp / "manual-universal";
    REQUIRE(run_cli(project, {"lipo", "--arm64", fs::to_utf8(arm_in), "--x64", fs::to_utf8(x64_in), "--out",
                              fs::to_utf8(manual_uni), "--lipo", fs::to_utf8(mock_lipo), "--dry-run", "--quiet"}) == 0);
    CHECK_FALSE(stdfs::exists(manual_uni));

    REQUIRE(run_cli(project, {"lipo", "--arm64", fs::to_utf8(arm_in), "--x64", fs::to_utf8(x64_in), "--out",
                              fs::to_utf8(manual_uni), "--lipo", fs::to_utf8(mock_lipo), "--quiet"}) == 0);
    auto merged_bin = package::inspect_macho(manual_uni / "Demo.app" / "Contents" / "MacOS" / "Demo");
    REQUIRE(merged_bin);
    CHECK(merged_bin->is_universal_arm64_x64());

    // 2. Output ONLY the 2 separate builds (arm64 & x64).
    const stdfs::path split_out = tmp / "out-split";
    REQUIRE(run_cli(project, {"package", "--target", "macos", "--arch", "arm64,x64", "--out", fs::to_utf8(split_out),
                              "--quiet"}) == 0);
    CHECK(stdfs::is_regular_file(split_out / "1.0.0" / "Mac-Demo-1.0.0-macos-arm64-full.distpkg"));
    CHECK(stdfs::is_regular_file(split_out / "1.0.0" / "Mac-Demo-1.0.0-macos-x64-full.distpkg"));
    CHECK_FALSE(stdfs::exists(split_out / "1.0.0" / "Mac-Demo-1.0.0-macos-universal-full.distpkg"));

    // 3. Output ONLY the 1 merged Universal Binary build (testing --artifact-name override).
    const stdfs::path uni_out = tmp / "out-uni";
    REQUIRE(run_cli(project, {"package", "--target", "macos", "--arch", "universal", "--artifact-name", "MiniCut",
                              "--out", fs::to_utf8(uni_out), "--quiet"}) == 0);
    CHECK(stdfs::is_regular_file(uni_out / "1.0.0" / "MiniCut-1.0.0-macos-universal-full.distpkg"));
    CHECK(stdfs::is_regular_file(uni_out / "1.0.0" / "MiniCut-1.0.0-macos-universal-portable.zip"));
    CHECK_FALSE(stdfs::exists(uni_out / "1.0.0" / "MiniCut-1.0.0-macos-arm64-full.distpkg"));
    CHECK_FALSE(stdfs::exists(uni_out / "1.0.0" / "MiniCut-1.0.0-macos-x64-full.distpkg"));

    // 4. Output ALL 3 (2 separate + 1 merged universal) in one invocation via distributor.yaml,
    //    then index all 3 with `distributor release`.
    REQUIRE(run_cli(project, {"package", "--target", "macos", "--quiet"}) == 0);
    const stdfs::path dist_v1 = project / "dist" / "1.0.0";
    for (const char* arch : {"arm64", "x64", "universal"}) {
        CHECK(stdfs::is_regular_file(dist_v1 / std::format("Mac-Demo-1.0.0-macos-{}-full.distpkg", arch)));
        CHECK(stdfs::is_regular_file(dist_v1 / std::format("Mac-Demo-1.0.0-macos-{}-portable.zip", arch)));
    }

    // Verify all 3 .distpkg manifests against root.json.
    auto root_text = fs::read_file(project / "keys" / "root.json");
    REQUIRE(root_text);
    auto root = package::verify_initial_root(*root_text);
    REQUIRE(root);
    for (const char* arch : {"arm64", "x64", "universal"}) {
        auto m = package::read_manifest(dist_v1 / std::format("Mac-Demo-1.0.0-macos-{}-full.distpkg", arch),
                                        *root);
        REQUIRE(m);
        CHECK(m->os == "macos");
        CHECK(m->arch == arch);
    }

    REQUIRE(run_cli(project, {"release", "--quiet"}) == 0);
    const stdfs::path repo = project / "dist" / "repository";
    auto rel_text = fs::read_file(repo / "release.stable.json");
    REQUIRE(rel_text);
    auto idx = package::verify_release_index(*root, *rel_text, {"com.example.macapp", "stable", platform::unix_now(), 0});
    REQUIRE(idx);
    REQUIRE(idx->releases.size() == 1);
    CHECK(idx->releases[0].artifacts.size() == 3);

    auto sm_text = fs::read_file(repo / "manifest.json");
    REQUIRE(sm_text);
    auto sm = package::parse_server_manifest(*sm_text);
    REQUIRE(sm);
    CHECK(sm->platforms.contains("macos-arm64"));
    CHECK(sm->platforms.contains("macos-x64"));
    CHECK(sm->platforms.contains("macos-universal"));
    for (const char* key : {"macos-arm64", "macos-x64", "macos-universal"}) {
        CHECK(package::verify_server_manifest_platform(*sm, key, sm->platforms.at(key), *root));
    }
}
#endif
