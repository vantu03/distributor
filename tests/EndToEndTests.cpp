// SPDX-License-Identifier: MIT
// Full end-to-end lifecycle test:
//   CLI init/keygen/package/release/publish -> self-extracting setup ->
//   launcher starts v1.0.0 -> creates user data -> loopback HTTP server
//   (with transient 503 + mid-stream truncation) -> in-app update to v1.1.0 ->
//   verify restart, health mark and user data -> update to broken v1.2.0 ->
//   automatic rollback to v1.1.0 + blocklist -> root key rotation ->
//   tampered-artifact rejection -> repair -> uninstall.
#include "LocalHttpServer.hpp"
#include "TestSupport.hpp"

#include "core/State.hpp"
#include "foundation/Fs.hpp"
#include "foundation/Process.hpp"
#include "package/Metadata.hpp"
#include "package/Signing.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <format>
#include <thread>

using namespace distributor;
using test::TempDir;

namespace {

namespace stdfs = std::filesystem;

stdfs::path bin_dir() { return stdfs::path(DISTRIBUTOR_TEST_BIN_DIR); }
stdfs::path examples_dir() { return stdfs::path(DISTRIBUTOR_TEST_EXAMPLES_DIR); }

int run_cli(const stdfs::path& cwd, std::vector<std::string> args) {
    process::SpawnOptions o;
    o.executable = bin_dir() / core::executable_name("distributor");
    o.args = std::move(args);
    o.working_directory = cwd;
    auto rc = process::run(o);
    REQUIRE(rc);
    return *rc;
}

bool wait_for_file_contains(const stdfs::path& file, std::string_view needle, std::chrono::seconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (auto text = fs::read_file(file); text && text->find(needle) != std::string::npos) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
}

bool wait_for_state(const core::Layout& layout, const std::function<bool(const core::InstallState&)>& pred,
                    std::chrono::seconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (auto s = core::load_state(layout); s && pred(*s)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
}

}  // namespace

TEST_CASE("end-to-end: package, setup, HTTP update with resume, rollback, rotation, repair, uninstall", "[e2e]") {
    TempDir tmp;
    const stdfs::path project = tmp / "project";
    const stdfs::path server_dir = tmp / "server";
    const stdfs::path install_root = tmp / "installed";
    const stdfs::path user_data = tmp / "user_data";
    stdfs::create_directories(project);
    stdfs::create_directories(server_dir);
    stdfs::create_directories(user_data);

    const std::string os = std::string(platform::current_os());
    const std::string arch = std::string(platform::current_arch());
    const std::string entry = core::executable_name("hello_update");
    const std::string formats = (os == "windows") ? "[distpkg, setup, zip]" : "[distpkg, setup, tar.zst]";

    test::LocalHttpServer server(server_dir);
    const std::string repo_url = server.base_url();

    // 1. Project configuration and key generation via native CLI.
    test::write(project / "distributor.yaml", std::format(R"(app:
  id: com.example.hello
  name: Hello Update
  version: 1.0.0
  publisher: Distributor E2E
  entry: {}
build:
  provider: prebuilt
targets:
  {}:
    formats: {}
updates:
  channel: stable
  repository: {}
  metadata_expiry_days: 30
signing:
  release_key: keys/release.key
  root_key: keys/root.key
  root_metadata: keys/root.json
output:
  dir: dist
  repository: dist/repository
publish:
  provider: local
  path: {}
package:
  zstd_level: 1
)",
                                                          entry, os, formats, repo_url, fs::to_utf8(server_dir)));

    REQUIRE(run_cli(project, {"keygen", "--quiet"}) == 0);

    // 2. Package, release and publish v1.0.0.
    // Release filenames default to sanitized app.name ("Hello-Update"), never exposing reverse-DNS app.id.
    REQUIRE(run_cli(project, {"package", "--input", fs::to_utf8(examples_dir() / "hello-v1"), "--version", "1.0.0",
                              "--quiet"}) == 0);
    const stdfs::path pkg_v1 =
        project / "dist" / "1.0.0" / std::format("Hello-Update-1.0.0-{}-{}-full.distpkg", os, arch);
    const stdfs::path setup_v1 = project / "dist" / "1.0.0" /
                                 core::executable_name(std::format("Hello-Update-1.0.0-{}-{}-setup", os, arch));
    REQUIRE(stdfs::is_regular_file(pkg_v1));
    REQUIRE(stdfs::is_regular_file(setup_v1));
    if (os == "windows") {
        const stdfs::path zip_v1 =
            project / "dist" / "1.0.0" / std::format("Hello-Update-1.0.0-{}-{}-portable.zip", os, arch);
        REQUIRE(stdfs::is_regular_file(zip_v1));
    }
    REQUIRE(run_cli(project, {"verify", fs::to_utf8(pkg_v1), "--quiet"}) == 0);
    REQUIRE(run_cli(project, {"release", "--version", "1.0.0", "--notes", "Initial release", "--quiet"}) == 0);
    REQUIRE(run_cli(project, {"publish", "--quiet"}) == 0);

    // 3. Install using the generated self-extracting setup binary.
    {
        process::SpawnOptions o;
        o.executable = setup_v1;
        o.args = {"--root", fs::to_utf8(install_root), "--no-desktop", "--quiet"};
        auto rc = process::run(o);
        REQUIRE(rc);
        REQUIRE(*rc == 0);
    }

    const core::Layout layout{install_root};
    const stdfs::path launcher = layout.launcher("hello_update");
    const stdfs::path history = user_data / "history.txt";
    REQUIRE(stdfs::is_regular_file(launcher));
    REQUIRE(stdfs::is_regular_file(layout.updater()));

    // 4. Launch installed v1.0.0 and record user data.
    auto run_app = [&](std::vector<std::string> args) -> int {
        process::SpawnOptions o;
        o.executable = launcher;
        o.args = std::move(args);
        o.env = {{"HELLO_DATA_DIR", fs::to_utf8(user_data)}};
        auto rc = process::run(o);
        REQUIRE(rc);
        return *rc;
    };
    REQUIRE(run_app({"--info"}) == 0);
    REQUIRE(wait_for_file_contains(history, "1.0.0 start", std::chrono::seconds(15)));

    // 5. Release v1.1.0 and update in-app over loopback HTTP with fault injection.
    REQUIRE(run_cli(project, {"package", "--input", fs::to_utf8(examples_dir() / "hello-v2"), "--version", "1.1.0",
                              "--format", "distpkg", "--quiet"}) == 0);
    REQUIRE(run_cli(project, {"release", "--version", "1.1.0", "--notes", "Bug fixes", "--quiet"}) == 0);
    REQUIRE(run_cli(project, {"publish", "--quiet"}) == 0);

    server.fail_next_with_503(1);
    server.truncate_first_package_at(1024);

    REQUIRE(run_app({"--update"}) == 0);

    // Wait for detached updater -> activate -> restart -> v1.1.0 mark healthy.
    REQUIRE(wait_for_file_contains(history, "1.1.0 start", std::chrono::seconds(15)));
    REQUIRE(wait_for_state(
        layout, [](const core::InstallState& s) { return s.current == "1.1.0" && !s.trial && !s.pending; },
        std::chrono::seconds(15)));

    CHECK(server.range_request_count() >= 1);
    const std::string hist_v2 = test::read(history);
    CHECK(hist_v2.find("1.0.0 start") != std::string::npos);
    CHECK(hist_v2.find("1.1.0 start") != std::string::npos);

    // 6. Release broken v1.2.0 and verify automatic rollback + blocklisting.
    REQUIRE(run_cli(project, {"package", "--input", fs::to_utf8(examples_dir() / "hello-broken"), "--version", "1.2.0",
                              "--format", "distpkg", "--quiet"}) == 0);
    REQUIRE(run_cli(project, {"release", "--version", "1.2.0", "--notes", "Broken build", "--quiet"}) == 0);
    REQUIRE(run_cli(project, {"publish", "--quiet"}) == 0);

    REQUIRE(run_app({"--update"}) == 0);

    // Updater activates 1.2.0 -> launcher runs 1.2.0 (exits 3 before healthy) ->
    // launcher rolls back to 1.1.0, blocks 1.2.0, and restarts 1.1.0.
    REQUIRE(wait_for_file_contains(history, "1.2.0 broken-start", std::chrono::seconds(15)));
    REQUIRE(wait_for_state(
        layout,
        [](const core::InstallState& s) {
            return s.current == "1.1.0" && !s.trial &&
                   std::ranges::find(s.blocked, std::string("1.2.0")) != s.blocked.end();
        },
        std::chrono::seconds(15)));

    // Subsequent update check must skip blocked 1.2.0 (no re-download/apply).
    const int reqs_before = server.request_count();
    REQUIRE(run_app({"--update"}) == 0);
    const auto req_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (server.request_count() == reqs_before && std::chrono::steady_clock::now() < req_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    auto st_after = core::load_state(layout);
    REQUIRE(st_after);
    CHECK(st_after->current == "1.1.0");
    CHECK_FALSE(st_after->pending.has_value());

    // 7. Root key rotation: rotate to root v2 with a brand-new release key,
    //    re-sign v1.3.0 with the new release key, and verify in-app update succeeds.
    {
        auto old_root_key = package::read_secret_key(project / "keys" / "root.key");
        REQUIRE(old_root_key);
        auto new_root_key = crypto::SecretKey::generate();
        auto new_release_key = crypto::SecretKey::generate();
        REQUIRE(new_root_key);
        REQUIRE(new_release_key);

        const auto nrid = crypto::key_id(new_root_key->public_key());
        const auto nlid = crypto::key_id(new_release_key->public_key());
        package::Root root2;
        root2.version = 2;
        root2.app_id = "com.example.hello";
        root2.expires = platform::unix_now() + 86400 * 365;
        root2.keys = {{nrid, new_root_key->public_key()}, {nlid, new_release_key->public_key()}};
        root2.root = {{nrid}, 1};
        root2.release = {{nlid}, 1};
        const std::string root2_env = package::sign_envelope(package::payload_type_root, package::serialize_root(root2),
                                                             {&old_root_key->key, &*new_root_key});
        // Write rotated keys/root to project and publish 2.root.json to the server.
        stdfs::remove(project / "keys" / "root.key");
        stdfs::remove(project / "keys" / "release.key");
        REQUIRE(package::write_secret_key(project / "keys" / "root.key", {"root", std::move(*new_root_key)}));
        REQUIRE(package::write_secret_key(project / "keys" / "release.key", {"release", std::move(*new_release_key)}));
        test::write(project / "keys" / "root.json", root2_env);
        test::write(server_dir / "root" / "2.root.json", root2_env);
        // Remove old local repo channel index (signed by old key) so release starts fresh with v2 metadata.
        stdfs::remove(project / "dist" / "repository" / "release.stable.json");
        // Ensure metadata version > previous (3 -> bump twice or write version 10).
        REQUIRE(run_cli(project, {"package", "--input", fs::to_utf8(examples_dir() / "hello-v2"), "--version", "1.3.0",
                                  "--format", "distpkg", "--quiet"}) == 0);
        // Manually write channel index at metadata version 10 signed by new release key.
        auto rel_key_loaded = package::read_secret_key(project / "keys" / "release.key");
        REQUIRE(rel_key_loaded);
        const stdfs::path pkg_13 =
            project / "dist" / "1.3.0" / std::format("Hello-Update-1.3.0-{}-{}-full.distpkg", os, arch);
        REQUIRE(fs::copy_file(pkg_13, server_dir / "packages" / pkg_13.filename(), false));
        package::ReleaseIndex idx;
        idx.version = 10;
        idx.app_id = "com.example.hello";
        idx.channel = "stable";
        idx.published = platform::unix_now();
        idx.expires = idx.published + 86400;
        package::Release r;
        r.version = *Version::parse("1.3.0");
        r.published = idx.published;
        r.artifacts.push_back({os, arch, package::ArtifactKind::full, "", "packages/" + fs::to_utf8(pkg_13.filename()),
                               stdfs::file_size(pkg_13), crypto::hex(*crypto::sha256_file(pkg_13))});
        idx.releases.push_back(r);
        test::write(server_dir / "release.stable.json",
                    package::sign_envelope(package::payload_type_release, package::serialize_release_index(idx),
                                           {&rel_key_loaded->key}));

        REQUIRE(run_app({"--update"}) == 0);
        REQUIRE(wait_for_state(
            layout, [](const core::InstallState& s) { return s.current == "1.3.0" && !s.trial && s.root_version == 2; },
            std::chrono::seconds(15)));
    }

    // 8. Tamper with an installed file, verify repair detects and fixes it.
    const std::string runtime_lib =
        (os == "windows") ? "distributor.dll" : ((os == "macos") ? "libdistributor.1.dylib" : "libdistributor.so.1");
    const stdfs::path installed_lib = layout.version_dir("1.3.0") / runtime_lib;
    {
        // On Windows the freshly healthy child process may still hold the DLL mapped briefly while exiting.
        Result<fs::File> f = fail(Errc::busy, "waiting");
        const auto tamper_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < tamper_deadline) {
            f = fs::File::open(installed_lib, fs::File::Mode::read_write);
            if (f) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        REQUIRE(f);
        const std::array<std::byte, 4> junk{std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}};
        REQUIRE(f->write_all(junk));
    }
    CHECK(run_cli(project, {"repair", "--install-root", fs::to_utf8(install_root), "--quiet"}) != 0);
    const stdfs::path pkg_13 =
        project / "dist" / "1.3.0" / std::format("Hello-Update-1.3.0-{}-{}-full.distpkg", os, arch);
    REQUIRE(run_cli(project, {"repair", "--install-root", fs::to_utf8(install_root), "--package", fs::to_utf8(pkg_13),
                              "--quiet"}) == 0);
    REQUIRE(run_cli(project, {"repair", "--install-root", fs::to_utf8(install_root), "--quiet"}) == 0);

    // 9. Verify CLI generated signed manifest.json in published server repo,
    // plus CLI sign --dry-run (macOS codesign+notarytool+stapler+spctl & Windows signtool) and rotate-key.
    CHECK(stdfs::is_regular_file(server_dir / "manifest.json"));
    REQUIRE(run_cli(project, {"sign", fs::to_utf8(pkg_13), "--platform", "macos", "--identity", "DevID", "--notarize",
                              "--notary-profile", "prof", "--dry-run", "--quiet"}) == 0);
    REQUIRE(run_cli(project, {"sign", "MiniCut.pkg", "--platform", "macos", "--identity", "DevID App",
                              "--installer-identity", "DevID Installer", "--notarize", "--notary-key", "AuthKey.p8",
                              "--notary-key-id", "KEY1234567", "--notary-issuer", "00000000-0000-0000-0000-000000000000",
                              "--dry-run", "--quiet"}) == 0);
    REQUIRE(run_cli(project, {"sign", fs::to_utf8(setup_v1), "--platform", "windows", "--cert-file", "cert.pfx",
                              "--dry-run", "--quiet"}) == 0);
    REQUIRE(run_cli(project, {"rotate-key", "--quiet"}) == 0);

    // 10. Uninstall cleanly while preserving user data.
    REQUIRE(run_cli(project, {"uninstall", "--install-root", fs::to_utf8(install_root), "--quiet"}) == 0);
    CHECK_FALSE(stdfs::exists(layout.state_file()));
    CHECK(stdfs::is_regular_file(history));
}
