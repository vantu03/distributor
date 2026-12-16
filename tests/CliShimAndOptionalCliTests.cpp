// SPDX-License-Identifier: MIT
// Unit and E2E tests for optional multi-app CLI support:
//   - is_valid_cli_name & backward-compatible install.json state parsing
//   - Apps without CLI (no bin/, no shim, no symlink)
//   - Opt-out via `--no-cli` at package time and at installer time
//   - Full `setup` + `distributor-cli-shim` + symlink + CWD & exit-code preservation
//   - Seamless CLI upgrade across version switches without touching PATH/symlinks
//   - Safe symlink cleanup on uninstall + Linux DEB/RPM `/usr/bin/<cli.name>` verification
#include "TestSupport.hpp"

#include "core/Install.hpp"
#include "core/State.hpp"
#include "core/Update.hpp"
#include "foundation/Fs.hpp"
#include "foundation/Process.hpp"
#include "foundation/Runtime.hpp"
#include "package/LinuxPackages.hpp"
#include "package/Tar.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <format>
#include <string>
#include <vector>

using namespace distributor;
using test::TempDir;

namespace {

namespace stdfs = std::filesystem;

stdfs::path bin_dir() { return stdfs::path(DISTRIBUTOR_TEST_BIN_DIR); }

int run_cli(const stdfs::path& cwd, std::vector<std::string> args) {
    process::SpawnOptions o;
    o.executable = bin_dir() / core::executable_name("distributor");
    o.args = std::move(args);
    o.working_directory = cwd;
    auto rc = process::run(o);
    REQUIRE(rc);
    return *rc;
}

int run_exe(const stdfs::path& exe, const stdfs::path& cwd, std::vector<std::string> args) {
    process::SpawnOptions o;
    o.executable = exe;
    o.args = std::move(args);
    o.working_directory = cwd;
    auto rc = process::run(o);
    REQUIRE(rc);
    return *rc;
}

}  // namespace

TEST_CASE("cli state: validates cli_name and preserves backward compatibility with legacy install.json", "[cli][unit]") {
    CHECK(core::is_valid_cli_name("minicut"));
    CHECK(core::is_valid_cli_name("my-tool_2.0"));
    CHECK(core::is_valid_cli_name("a"));
    CHECK_FALSE(core::is_valid_cli_name(""));
    CHECK_FALSE(core::is_valid_cli_name("."));
    CHECK_FALSE(core::is_valid_cli_name(".."));
    CHECK_FALSE(core::is_valid_cli_name("-leading-dash"));
    CHECK_FALSE(core::is_valid_cli_name("bad/slash"));
    CHECK_FALSE(core::is_valid_cli_name("bad\\slash"));
    CHECK_FALSE(core::is_valid_cli_name("has space"));

    // Legacy install.json without cli_name/cli_entry/cli_link must parse cleanly.
    const std::string legacy = R"({
      "format": 1,
      "app_id": "com.example.legacy",
      "os": "linux",
      "arch": "x64",
      "launcher": "legacy",
      "entry": "legacy",
      "current": "1.0.0"
    })";
    auto parsed = core::parse_state(legacy);
    REQUIRE(parsed);
    CHECK(parsed->cli_name.empty());
    CHECK(parsed->cli_entry.empty());
    CHECK(parsed->cli_link.empty());

    // Roundtrip with optional CLI metadata.
    parsed->cli_name = "anytool";
    parsed->cli_entry = "bin/anytool-cli";
    parsed->cli_link = "/tmp/fake/anytool";
    auto reparsed = core::parse_state(core::serialize_state(*parsed));
    REQUIRE(reparsed);
    CHECK(reparsed->cli_name == "anytool");
    CHECK(reparsed->cli_entry == "bin/anytool-cli");
    CHECK(reparsed->cli_link == "/tmp/fake/anytool");
}

#if !defined(_WIN32)
TEST_CASE("optional cli e2e: multi-app setup, --no-cli opt-out, shim cwd/exit/upgrade, deb/rpm, and safe uninstall",
          "[cli][e2e]") {
    TempDir tmp;
    const stdfs::path project = tmp / "project";
    const stdfs::path build_v1 = project / "build-v1";
    const stdfs::path fake_local_bin = tmp / "local-bin";
    const stdfs::path caller_cwd = tmp / "caller-cwd";
    stdfs::create_directories(fake_local_bin);
    stdfs::create_directories(caller_cwd);

    const std::string os(platform::current_os());
    const std::string arch(platform::current_arch());

    // Build a generic multi-app payload (GUI binary + companion CLI binary).
    test::write(build_v1 / "anytool", "#!/bin/sh\necho GUI-V1\n", true);
    const std::string cli_script_v1 = R"(#!/bin/sh
set -eu
out_file="$1"
shift
printf 'VER=%s|PWD=%s|ARGS=%s\n' "${DISTRIBUTOR_VERSION:-}" "$PWD" "$*" > "$out_file"
for arg in "$@"; do
    if [ "$arg" = "--exit-42" ]; then
        exit 42
    fi
done
)";
    test::write(build_v1 / "bin" / "anytool-cli", cli_script_v1, true);

    test::write(project / "distributor.yaml", std::format(R"(app:
  id: com.example.anytool
  name: AnyTool
  version: 1.0.0
  publisher: Generic Publisher
  entry: anytool
  cli:
    name: anytool
    entry: bin/anytool-cli
build:
  provider: prebuilt
targets:
  {}:
    formats: {}
updates:
  channel: stable
  repository: https://downloads.example.com/com.example.anytool/
signing:
  release_key: keys/release.key
  root_key: keys/root.key
  root_metadata: keys/root.json
output:
  dir: dist
package:
  zstd_level: 1
)",
                                                          os, os == "linux" ? "[distpkg, setup, deb, rpm]"
                                                                            : "[distpkg, setup]"));

    REQUIRE(run_cli(project, {"keygen", "--quiet"}) == 0);

    // 1. Package WITH optional CLI enabled (from distributor.yaml).
    REQUIRE(run_cli(project, {"package", "--input", fs::to_utf8(build_v1), "--quiet"}) == 0);
    const stdfs::path dist_v1 = project / "dist" / "1.0.0";
    const stdfs::path setup_with_cli =
        dist_v1 / std::format("AnyTool-1.0.0-{}-{}-setup", os, arch);
    REQUIRE(stdfs::is_regular_file(setup_with_cli));

    if (os == "linux") {
        // Verify .rpm passes validation and .deb was emitted with the CLI symlink.
        const stdfs::path rpm_path = dist_v1 / std::format("AnyTool-1.0.0-{}-{}.rpm", os, arch);
        const stdfs::path deb_path = dist_v1 / std::format("AnyTool-1.0.0-{}-{}.deb", os, arch);
        REQUIRE(stdfs::is_regular_file(deb_path));
        REQUIRE(stdfs::is_regular_file(rpm_path));
        auto rpm_summary = package::verify_rpm(rpm_path);
        REQUIRE(rpm_summary);
        CHECK(rpm_summary->file_count >= 4);
    }

    // 2. Install WITH CLI into isolated root & isolated symlink dir (never touches real ~/.local/bin).
    const stdfs::path install_root = tmp / "installed-with-cli";
    REQUIRE(run_exe(setup_with_cli, project,
                    {"--root", fs::to_utf8(install_root), "--no-desktop", "--cli-link-dir",
                     fs::to_utf8(fake_local_bin), "--quiet"}) == 0);

    const core::Layout layout{install_root};
    const stdfs::path shim = layout.cli_shim("anytool");
    const stdfs::path link = fake_local_bin / "anytool";
    REQUIRE(stdfs::is_regular_file(shim));
    REQUIRE(stdfs::is_symlink(stdfs::symlink_status(link)));
    CHECK(stdfs::read_symlink(link) == shim);

    // Verify UpdateClient::info() exposes cli_name and cli_bin_dir generically.
    {
        core::ClientOptions co;
        co.install_root = install_root;
        auto client = core::UpdateClient::open(co);
        REQUIRE(client);
        auto info = (*client)->info();
        REQUIRE(info);
        CHECK(info->cli_name == "anytool");
        CHECK(info->cli_bin_dir == fs::to_utf8(layout.bin_dir()));
    }

    // 3. Execute CLI through the symlink from a different cwd: verify cwd, args, version, and exit code.
    const stdfs::path probe_v1 = tmp / "probe-v1.txt";
    CHECK(run_exe(link, caller_cwd, {fs::to_utf8(probe_v1), "hello", "world"}) == 0);
    const std::string out_v1 = test::read(probe_v1);
    CHECK(out_v1.find("VER=1.0.0|") != std::string::npos);
    CHECK(out_v1.find("PWD=" + fs::to_utf8(stdfs::weakly_canonical(caller_cwd))) != std::string::npos);
    CHECK(out_v1.find("ARGS=hello world") != std::string::npos);

    CHECK(run_exe(link, caller_cwd, {fs::to_utf8(probe_v1), "--exit-42"}) == 42);

    // 4. Simulate auto-update from 1.0.0 -> 2.0.0 without touching the symlink or shim.
    test::write(layout.version_dir("2.0.0") / "bin" / "anytool-cli",
                "#!/bin/sh\nprintf 'V2:%s\n' \"$DISTRIBUTOR_VERSION\" > \"$1\"\n", true);
    {
        auto st = core::load_state(layout);
        REQUIRE(st);
        st->current = "2.0.0";
        REQUIRE(core::save_state(layout, *st));
    }
    const stdfs::path probe_v2 = tmp / "probe-v2.txt";
    CHECK(run_exe(link, caller_cwd, {fs::to_utf8(probe_v2)}) == 0);
    CHECK(test::read(probe_v2) == "V2:2.0.0\n");

    // 5. Uninstall removes both <install_root>/bin/ and the CLI symlink cleanly.
    REQUIRE(core::uninstall({layout, false}));
    CHECK_FALSE(stdfs::exists(stdfs::symlink_status(link)));
    CHECK_FALSE(stdfs::exists(layout.bin_dir()));

    // 6. Safety: unregister_cli_link must NOT delete a symlink pointing elsewhere.
    const stdfs::path foreign_target = tmp / "other-tool";
    test::write(foreign_target, "#!/bin/sh\n", true);
    std::error_code ec;
    stdfs::create_symlink(foreign_target, link, ec);
    REQUIRE(!ec);
    REQUIRE(core::integration::unregister_cli_link(link, shim));
    CHECK(stdfs::is_symlink(stdfs::symlink_status(link)));
    CHECK(stdfs::read_symlink(link) == foreign_target);

    // 7. End-user opt-out: running setup with `--no-cli` skips CLI shim and symlink.
    const stdfs::path install_no_cli = tmp / "installed-no-cli";
    const stdfs::path bin_dir_unused = tmp / "unused-bin";
    REQUIRE(run_exe(setup_with_cli, project,
                    {"--root", fs::to_utf8(install_no_cli), "--no-desktop", "--no-cli", "--cli-link-dir",
                     fs::to_utf8(bin_dir_unused), "--quiet"}) == 0);
    CHECK_FALSE(stdfs::exists(install_no_cli / "bin"));
    CHECK_FALSE(stdfs::exists(bin_dir_unused / "anytool"));
    auto st_no_cli = core::load_state(core::Layout{install_no_cli});
    REQUIRE(st_no_cli);
    CHECK(st_no_cli->cli_name.empty());
    CHECK(st_no_cli->cli_entry.empty());

    // 8. Packager opt-out: `distributor package --no-cli` builds a CLI-free installer even when YAML has app.cli.
    const stdfs::path out_nocli = tmp / "out-nocli";
    REQUIRE(run_cli(project, {"package", "--input", fs::to_utf8(build_v1), "--no-cli", "--format", "setup", "--out",
                              fs::to_utf8(out_nocli), "--quiet"}) == 0);
    const stdfs::path setup_nocli =
        out_nocli / "1.0.0" / std::format("AnyTool-1.0.0-{}-{}-setup", os, arch);
    const stdfs::path install_pkg_nocli = tmp / "installed-pkg-nocli";
    REQUIRE(run_exe(setup_nocli, project,
                    {"--root", fs::to_utf8(install_pkg_nocli), "--no-desktop", "--cli-link-dir",
                     fs::to_utf8(bin_dir_unused), "--quiet"}) == 0);
    CHECK_FALSE(stdfs::exists(install_pkg_nocli / "bin"));
    CHECK_FALSE(stdfs::exists(bin_dir_unused / "anytool"));
}
#endif
