// SPDX-License-Identifier: MIT
// Comprehensive unit and cross-platform E2E tests for Custom Install Directory:
//   - Install directory template expansion (~, ${APP_ID}, ${APP_NAME}, OS vars)
//   - User-chosen folder normalization (appending app subfolder on non-empty/root dirs, preserving existing installs)
//   - Strict safety validation (system roots, traversal, user-data isolation collision, foreign apps, ACL/disk space)
//   - distributor.yaml `install:` config, setup.json flags, --install-dir, in-place upgrade discovery, and auto-uninstall
#include "TestSupport.hpp"

#include "core/Install.hpp"
#include "core/State.hpp"
#include "core/Update.hpp"
#include "foundation/Fs.hpp"
#include "foundation/Process.hpp"
#include "foundation/Runtime.hpp"
#include "package/Bundle.hpp"
#include "package/Package.hpp"

#include <distributor/distributor.h>
#include <distributor/distributor.hpp>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <cstdlib>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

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

#if !defined(_WIN32)
struct ScopedEnv {
    std::string key;
    std::optional<std::string> prev;
    ScopedEnv(std::string k, const std::string& val) : key(std::move(k)) {
        if (const char* cur = std::getenv(key.c_str())) prev = cur;
        ::setenv(key.c_str(), val.c_str(), 1);
    }
    ~ScopedEnv() {
        if (prev) ::setenv(key.c_str(), prev->c_str(), 1);
        else ::unsetenv(key.c_str());
    }
};
#endif

}  // namespace

TEST_CASE("custom install dir: template expansion and chosen-folder normalization", "[custom_dir][unit]") {
    TempDir tmp;

    // 1. Template expansion.
    auto t1 = core::expand_install_dir_template("~/MyApps/${APP_NAME}", "com.example.demo", "Demo:App/1");
    REQUIRE(t1);
    auto home = platform::home_dir();
    REQUIRE(home);
    CHECK(*t1 == (*home / "MyApps" / "DemoApp1").lexically_normal());

    auto t2 = core::expand_install_dir_template("${HOME}/Custom/${APP_ID}", "com.example.demo", "Demo");
    REQUIRE(t2);
    CHECK(*t2 == (*home / "Custom" / "com.example.demo").lexically_normal());

    auto data = platform::user_data_dir();
    REQUIRE(data);
    auto t3 = core::expand_install_dir_template("${XDG_DATA_HOME}/Apps/${APP_NAME}", "com.example.demo", "Demo");
    REQUIRE(t3);
    CHECK(*t3 == (*data / "Apps" / "Demo").lexically_normal());

    CHECK_FALSE(core::expand_install_dir_template("", "com.example.demo", "Demo").has_value());

    // 2. resolve_chosen_install_root:
    // Non-existent or empty target stays as-is.
    const stdfs::path fresh = tmp / "BrandNewAppDir";
    CHECK(core::resolve_chosen_install_root(fresh, "com.example.demo", "DemoApp") == fresh.lexically_normal());

    const stdfs::path empty_dir = tmp / "EmptyDir";
    stdfs::create_directories(empty_dir);
    CHECK(core::resolve_chosen_install_root(empty_dir, "com.example.demo", "DemoApp") == empty_dir.lexically_normal());

    // Non-empty parent folder with unrelated files -> appends sanitized app name subfolder.
    const stdfs::path apps_parent = tmp / "AllMyApps";
    test::write(apps_parent / "other-tool.txt", "keep me safe");
    CHECK(core::resolve_chosen_install_root(apps_parent, "com.example.demo", "DemoApp") ==
          (apps_parent / "DemoApp").lexically_normal());

    // Existing installation of the SAME app -> preserved in-place (never nested into DemoApp/DemoApp).
    const stdfs::path existing_dir = tmp / "ExistingDemo";
    stdfs::create_directories(existing_dir / "state");
    core::InstallState st;
    st.app_id = "com.example.demo";
    st.app_name = "DemoApp";
    st.os = std::string(platform::current_os());
    st.arch = std::string(platform::current_arch());
    st.launcher = "demo";
    st.entry = "demo";
    st.current = "1.0.0";
    REQUIRE(core::save_state(core::Layout{existing_dir}, st));
    CHECK(core::resolve_chosen_install_root(existing_dir, "com.example.demo", "DemoApp") ==
          existing_dir.lexically_normal());

    // Filesystem / drive root -> appends app name subfolder.
#if defined(_WIN32)
    const stdfs::path drive_root = tmp.path().root_path();
    CHECK(core::resolve_chosen_install_root(drive_root, "com.example.demo", "DemoApp") ==
          (drive_root / "DemoApp").lexically_normal());
#else
    CHECK(core::resolve_chosen_install_root(stdfs::path("/"), "com.example.demo", "DemoApp") ==
          stdfs::path("/DemoApp"));
#endif
}

TEST_CASE("custom install dir: validate_install_root enforces safety, isolation, permissions, and disk space",
          "[custom_dir][unit][security]") {
    TempDir tmp;
    const std::string app_id = "com.example.customval";

    // Valid fresh directory under temp passes.
    const stdfs::path good = tmp / "CustomApp";
    auto ok = core::validate_install_root(good, app_id, 4096);
    CHECK(ok.ok);
    CHECK(ok.writable);
    CHECK_FALSE(ok.read_only);
    CHECK(ok.disk_space_ok);
    CHECK(ok.available_bytes > 4096);
    CHECK(ok.normalized_path == good.lexically_normal());

    // Empty and traversal paths rejected.
    CHECK(core::validate_install_root({}, app_id).error_code == Errc::invalid_argument);
    CHECK(core::validate_install_root(tmp / "a" / ".." / "b", app_id).error_code == Errc::unsafe_path);

    // System / home roots rejected.
    auto home = platform::home_dir();
    REQUIRE(home);
    CHECK(core::validate_install_root(*home, app_id).error_code == Errc::unsafe_path);
#if defined(_WIN32)
    CHECK(core::validate_install_root(tmp.path().root_path(), app_id).error_code == Errc::unsafe_path);
    if (auto sysroot = platform::env("SystemRoot"); sysroot && !sysroot->empty()) {
        CHECK(core::validate_install_root(fs::from_utf8(*sysroot) / "SubApp", app_id).error_code == Errc::unsafe_path);
    }
#else
    for (std::string_view sys : {"/", "/usr", "/etc", "/tmp", "/opt"}) {
        CHECK(core::validate_install_root(stdfs::path(sys), app_id).error_code == Errc::unsafe_path);
    }
#endif

    // Collision with user_paths_for(app_id) MUST be rejected to preserve User Data Isolation.
    auto up = core::user_paths_for(app_id);
    REQUIRE(up);
    CHECK(core::validate_install_root(up->data_dir, app_id).error_code == Errc::unsafe_path);
    CHECK(core::validate_install_root(up->data_dir / "nested", app_id).error_code == Errc::unsafe_path);
    CHECK(core::validate_install_root(up->config_dir / "nested", app_id).error_code == Errc::unsafe_path);

    // Existing file (non-directory) rejected.
    const stdfs::path file_path = tmp / "a-file";
    test::write(file_path, "not a dir");
    CHECK(core::validate_install_root(file_path, app_id).error_code == Errc::already_exists);

    // Non-empty unrelated directory rejected.
    const stdfs::path non_empty = tmp / "unrelated";
    test::write(non_empty / "notes.txt", "user doc");
    CHECK(core::validate_install_root(non_empty, app_id).error_code == Errc::already_exists);

    // Foreign Distributor app rejected.
    const stdfs::path foreign = tmp / "foreign-app";
    stdfs::create_directories(foreign / "state");
    core::InstallState fst;
    fst.app_id = "com.other.vendor";
    fst.os = std::string(platform::current_os());
    fst.arch = std::string(platform::current_arch());
    fst.launcher = "other";
    fst.entry = "other";
    fst.current = "1.0.0";
    REQUIRE(core::save_state(core::Layout{foreign}, fst));
    CHECK(core::validate_install_root(foreign, app_id).error_code == Errc::already_exists);

    // Same Distributor app allowed (upgrade / repair).
    auto same_ok = core::validate_install_root(foreign, "com.other.vendor", 1024);
    CHECK(same_ok.ok);
    CHECK(same_ok.existing_same_app);
    CHECK(same_ok.existing_version == "1.0.0");

    // Impossible disk requirement rejected with Errc::disk_full.
    auto no_space = core::validate_install_root(good, app_id, 1ull << 60);
    CHECK_FALSE(no_space.ok);
    CHECK_FALSE(no_space.disk_space_ok);
    CHECK(no_space.error_code == Errc::disk_full);

    // Unwritable parent directory rejected with Errc::permission_denied.
#if !defined(_WIN32)
    if (::geteuid() != 0) {
        const stdfs::path ro_parent = tmp / "ro-parent";
        stdfs::create_directories(ro_parent);
        REQUIRE(::chmod(ro_parent.c_str(), 0555) == 0);
        struct RestoreMode {
            stdfs::path p;
            ~RestoreMode() { ::chmod(p.c_str(), 0755); }
        } restore{ro_parent};
        auto ro = core::validate_install_root(ro_parent / "MyApp", app_id, 1024);
        CHECK_FALSE(ro.ok);
        CHECK_FALSE(ro.writable);
        CHECK(ro.error_code == Errc::permission_denied);
    }
#endif
}

TEST_CASE("custom install dir e2e: setup.json flags, custom --install-dir install, auto-discovery upgrade & uninstall",
          "[custom_dir][e2e]") {
    TempDir tmp;
    const std::string pid_tag = std::to_string(process::current_pid());
    const std::string app_id = "com.example.customdir." + pid_tag;
    const std::string os(platform::current_os());
    const std::string arch(platform::current_arch());
    const std::string entry_name = (os == "windows") ? "demo.exe" : "demo";

#if defined(__linux__)
    const stdfs::path fake_xdg = tmp / "xdg-data";
    stdfs::create_directories(fake_xdg);
    ScopedEnv xdg_guard("XDG_DATA_HOME", fs::to_utf8(fake_xdg));
    ScopedEnv no_gui_guard("DISTRIBUTOR_NO_GUI", "1");
#elif defined(__APPLE__)
    ScopedEnv no_gui_guard("DISTRIBUTOR_NO_GUI", "1");
#endif

    // Ensure OS desktop/ARP registration is always cleaned up even if a check fails.
    struct CleanupGuard {
        std::string id;
        ~CleanupGuard() { (void)core::integration::unregister_application(id); }
    } cleanup_guard{app_id};

    const stdfs::path project = tmp / "project";
    const stdfs::path build_v1 = project / "build-v1";
    const stdfs::path build_v2 = project / "build-v2";
    const stdfs::path custom_dir = tmp / "MyCustomApps" / "CustomDemo";
    const stdfs::path default_tmpl_dir = tmp / "ConfiguredDefault" / "CustomDemo";

    test::write(build_v1 / entry_name, "#!/bin/sh\necho v1\n", true);
    test::write(build_v2 / entry_name, "#!/bin/sh\necho v2\n", true);

    std::string tmpl_yaml = fs::to_utf8(tmp / "ConfiguredDefault") + "/${APP_NAME}";
    std::ranges::replace(tmpl_yaml, '\\', '/');

    test::write(project / "distributor.yaml", std::format(R"(app:
  id: {}
  name: CustomDemo
  version: 1.0.0
  publisher: Example Inc
  entry: {}
build:
  provider: prebuilt
targets:
  {}:
    formats: [distpkg, setup]
install:
  allow_custom_dir: true
  default_dir: "{}"
updates:
  channel: stable
  repository: https://downloads.example.com/{}/
signing:
  release_key: keys/release.key
  root_key: keys/root.key
  root_metadata: keys/root.json
output:
  dir: dist
package:
  zstd_level: 1
)",
                                                          app_id, entry_name, os, tmpl_yaml, app_id));

    REQUIRE(run_cli(project, {"keygen", "--quiet"}) == 0);
    REQUIRE(run_cli(project, {"package", "--input", fs::to_utf8(build_v1), "--quiet"}) == 0);

    const std::string setup_suffix = (os == "windows") ? "-setup.exe" : "-setup";
    const stdfs::path setup_v1 =
        project / "dist" / "1.0.0" / std::format("CustomDemo-1.0.0-{}-{}{}", os, arch, setup_suffix);
    REQUIRE(stdfs::is_regular_file(setup_v1));

    // Verify setup.json embedded inside the SFX bundle carries allow_custom_dir + default_install_dir.
    {
        auto loc = package::find_bundle(setup_v1);
        REQUIRE(loc);
        REQUIRE(*loc);
        const stdfs::path inspect_dir = tmp / "inspect-setup-v1";
        REQUIRE(package::extract_bundle(setup_v1, **loc, inspect_dir));
        const auto sj = nlohmann::json::parse(test::read(inspect_dir / "setup.json"));
        CHECK(sj.value("allow_custom_dir", false) == true);
        CHECK(sj.value("default_install_dir", std::string()) == tmpl_yaml);
    }

    // Verify --no-custom-dir sets allow_custom_dir: false in setup.json.
    REQUIRE(run_cli(project, {"package", "--input", fs::to_utf8(build_v2), "--version", "1.1.0", "--no-custom-dir",
                              "--quiet"}) == 0);
    const stdfs::path setup_v2 =
        project / "dist" / "1.1.0" / std::format("CustomDemo-1.1.0-{}-{}{}", os, arch, setup_suffix);
    REQUIRE(stdfs::is_regular_file(setup_v2));
    {
        auto loc = package::find_bundle(setup_v2);
        REQUIRE(loc);
        REQUIRE(*loc);
        const stdfs::path inspect_dir = tmp / "inspect-setup-v2";
        REQUIRE(package::extract_bundle(setup_v2, **loc, inspect_dir));
        const auto sj = nlohmann::json::parse(test::read(inspect_dir / "setup.json"));
        CHECK(sj.value("allow_custom_dir", true) == false);
    }

    // 1. Install v1.0.0 into a custom directory via --install-dir (with desktop integration enabled
    // on Linux/Windows so discover_installed_root exercises real .desktop / HKCU ARP lookup;
    // on macOS keep --no-desktop to avoid touching real ~/Applications).
    std::vector<std::string> install_args = {"--install-dir", fs::to_utf8(custom_dir), "--no-launch", "--quiet"};
#if defined(__APPLE__)
    install_args.emplace_back("--no-desktop");
#endif
    auto rc1 = process::run({setup_v1, install_args, project, {}, false});
    REQUIRE(rc1);
    REQUIRE(*rc1 == 0);
    REQUIRE(stdfs::is_regular_file(core::Layout{custom_dir}.state_file()));
    CHECK_FALSE(stdfs::exists(default_tmpl_dir));

    // C ABI & C++ SDK report custom install_root and preflight passes on the custom directory's volume.
    {
        sdk::Options opts;
        opts.install_root = fs::to_utf8(custom_dir);
        auto [updater, err] = sdk::Updater::open(opts);
        REQUIRE_FALSE(err);
        auto [info, ierr] = updater->info();
        REQUIRE_FALSE(ierr);
        CHECK(stdfs::path(fs::from_utf8(info.install_root)).lexically_normal() == custom_dir.lexically_normal());
        CHECK(info.version == "1.0.0");
        auto [pf, perr] = updater->preflight({4096, 0});
        REQUIRE_FALSE(perr);
        CHECK(pf.ok);
        CHECK(pf.writable);
    }

#if defined(__linux__) || defined(_WIN32)
    // 2. discover_installed_root locates the custom directory automatically without --install-dir!
    auto discovered = core::discover_installed_root(app_id);
    REQUIRE(discovered);
    CHECK(discovered->lexically_normal() == custom_dir.lexically_normal());

    // 3. Running setup v1.1.0 WITHOUT passing --root/--install-dir discovers and upgrades
    // the custom directory in-place instead of creating a duplicate install at the default path!
    auto rc2 = process::run({setup_v2, {"--no-launch", "--quiet"}, project, {}, false});
    REQUIRE(rc2);
    REQUIRE(*rc2 == 0);
    CHECK_FALSE(stdfs::exists(default_tmpl_dir));
    auto st_after = core::load_state(core::Layout{custom_dir});
    REQUIRE(st_after);
    CHECK(st_after->current == "1.1.0");
    CHECK(st_after->last_known_good == "1.0.0");

    // 4. `distributor uninstall --app-id <id>` (WITHOUT passing --install-root) discovers
    // and cleanly removes the custom installation!
    REQUIRE(run_cli(project, {"uninstall", "--app-id", app_id, "--quiet"}) == 0);
    CHECK_FALSE(stdfs::exists(core::Layout{custom_dir}.state_file()));
    CHECK_FALSE(core::discover_installed_root(app_id).has_value());
#else
    // On macOS (tested with --no-desktop to keep ~/Applications untouched), verify
    // `distributor install --install-dir` + `distributor uninstall --install-dir` cleanly.
    REQUIRE(run_cli(project, {"uninstall", "--install-dir", fs::to_utf8(custom_dir), "--quiet"}) == 0);
    CHECK_FALSE(stdfs::exists(core::Layout{custom_dir}.state_file()));
#endif
}
