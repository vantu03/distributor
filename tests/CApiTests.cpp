// SPDX-License-Identifier: MIT
// C ABI and header-only C++ SDK integration tests against a real installation.
#include "LocalHttpServer.hpp"
#include "TestSupport.hpp"

#include "core/Install.hpp"
#include "foundation/Http.hpp"
#include "package/Delta.hpp"
#include "package/Metadata.hpp"
#include "package/Package.hpp"

#include <distributor/distributor.h>
#include <distributor/distributor.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <condition_variable>
#include <mutex>

using namespace distributor;
using test::TempDir;

namespace {

struct InstalledFixture {
    TempDir tmp;
    test::Keys keys;
    std::filesystem::path repo_dir;
    std::filesystem::path install_root;

    InstalledFixture() : keys(test::make_keys("com.example.capi")) {
        repo_dir = tmp / "repo";
        install_root = tmp / "install";
        std::filesystem::create_directories(repo_dir / "packages");
        std::filesystem::create_directories(repo_dir / "root");
        test::write(repo_dir / "root" / "1.root.json", keys.root_envelope);
        test::write(repo_dir / "root.json", keys.root_envelope);

        make_version("1.0.0", "one");
        core::InstallOptions o;
        o.package = tmp / "pkg-1.0.0.distpkg";
        o.root_metadata = keys.root_envelope;
        o.install_root = install_root;
        o.channel = "stable";
        o.source_url = net::file_url(repo_dir) + "/";
        o.launcher_name = "capi_app";
        o.desktop_integration = false;
        REQUIRE(core::install(o, CancelToken{}));
    }

    package::PackResult make_version(std::string_view ver, std::string_view payload) {
        const auto in = tmp / ("in-" + std::string(ver));
        test::write(in / "capi_app", "#!/bin/sh\necho " + std::string(payload) + "\n", true);
        test::write(in / "data.bin", std::string(120000, payload.front()));
        package::PackOptions po;
        po.input_dir = in;
        po.output_file = tmp / ("pkg-" + std::string(ver) + ".distpkg");
        po.app_id = "com.example.capi";
        po.app_name = "C API Test";
        po.version = *Version::parse(ver);
        po.os = std::string(platform::current_os());
        po.arch = std::string(platform::current_arch());
        po.entry = "capi_app";
        po.zstd.level = 1;
        auto packed = package::create_package(po, keys.release, CancelToken{});
        REQUIRE(packed);
        return *packed;
    }

    void publish_version(std::string_view ver, std::string_view payload, std::uint64_t meta_ver,
                         bool mandatory = false) {
        const auto pkg = make_version(ver, payload);
        const std::string rel = "packages/capi-" + std::string(ver) + ".distpkg";
        REQUIRE(fs::copy_file(pkg.file, repo_dir / fs::from_utf8(rel), false));
        package::ReleaseIndex idx;
        idx.version = meta_ver;
        idx.app_id = "com.example.capi";
        idx.channel = "stable";
        idx.published = platform::unix_now();
        idx.expires = idx.published + 86400;
        package::Release r;
        r.version = *Version::parse(ver);
        r.notes = "Release " + std::string(ver);
        r.mandatory = mandatory;
        r.published = idx.published;
        r.artifacts.push_back({std::string(platform::current_os()), std::string(platform::current_arch()),
                               package::ArtifactKind::full, "", rel, pkg.size, pkg.sha256});
        idx.releases.push_back(r);
        test::write(repo_dir / "release.stable.json",
                    package::sign_envelope(package::payload_type_release, package::serialize_release_index(idx),
                                           {&keys.release}));
    }
};

}  // namespace

TEST_CASE("C ABI async check, download, progress and install info", "[c-api]") {
    InstalledFixture fx;
    fx.publish_version("1.1.0", "two", 1, true);

    std::mutex log_mu;
    int log_count = 0;
    distributor_context_options opts;
    distributor_context_options_init(&opts);
    const std::string root_utf8 = fs::to_utf8(fx.install_root);
    opts.install_root = root_utf8.c_str();
    opts.log_level = DISTRIBUTOR_LOG_DEBUG;
    opts.log_user_data = &log_count;
    opts.log_callback = [](void* user, int32_t, const char* msg) {
        if (msg != nullptr) ++(*static_cast<int*>(user));
    };

    distributor_context* ctx = nullptr;
    REQUIRE(distributor_context_create(&opts, &ctx) == DISTRIBUTOR_OK);
    REQUIRE(ctx != nullptr);

    // Inspect install info.
    distributor_install_info info;
    distributor_install_info_init(&info);
    REQUIRE(distributor_get_install_info(ctx, &info) == DISTRIBUTOR_OK);
    CHECK(std::string(info.app_id) == "com.example.capi");
    CHECK(std::string(info.version) == "1.0.0");
    CHECK(info.pending_version == nullptr);
    CHECK(info.self_update_supported == 1);
    CHECK(std::string(info.cli_name).empty());
    CHECK(std::string(info.cli_bin_dir).empty());
    distributor_install_info_free(&info);

    // Async check.
    struct Done {
        std::mutex mu;
        std::condition_variable cv;
        bool fired = false;
        distributor_status status = DISTRIBUTOR_E_INTERNAL;
    } check_done;

    distributor_operation* op = nullptr;
    REQUIRE(distributor_check_async(
                ctx,
                [](void* user, distributor_status st, const char*) {
                    auto* d = static_cast<Done*>(user);
                    {
                        std::scoped_lock lk(d->mu);
                        d->status = st;
                        d->fired = true;
                    }
                    d->cv.notify_all();
                },
                &check_done, &op) == DISTRIBUTOR_OK);
    REQUIRE(distributor_operation_wait(op) == DISTRIBUTOR_OK);
    {
        std::unique_lock lk(check_done.mu);
        check_done.cv.wait(lk, [&] { return check_done.fired; });
        CHECK(check_done.status == DISTRIBUTOR_OK);
    }
    distributor_operation_destroy(op);

    distributor_update_info u;
    distributor_update_info_init(&u);
    REQUIRE(distributor_get_update_info(ctx, &u) == DISTRIBUTOR_OK);
    CHECK(u.available == 1);
    CHECK(u.mandatory == 1);
    CHECK(std::string(u.version) == "1.1.0");
    CHECK(std::string(u.notes) == "Release 1.1.0");
    CHECK(u.download_size > 0);
    distributor_update_info_free(&u);

    // Async download with progress and completion sharing user_data.
    struct DlState {
        std::atomic<std::uint64_t> max_done{0};
        std::mutex mu;
        std::condition_variable cv;
        bool fired = false;
        distributor_status status = DISTRIBUTOR_E_INTERNAL;
    } dl;
    distributor_operation* dl_op = nullptr;
    REQUIRE(distributor_download_async(
                ctx,
                [](void* user, uint64_t done, uint64_t) {
                    static_cast<DlState*>(user)->max_done.store(done);
                },
                [](void* user, distributor_status st, const char*) {
                    auto* d = static_cast<DlState*>(user);
                    {
                        std::scoped_lock lk(d->mu);
                        d->status = st;
                        d->fired = true;
                    }
                    d->cv.notify_all();
                },
                &dl, &dl_op) == DISTRIBUTOR_OK);
    REQUIRE(distributor_operation_wait(dl_op) == DISTRIBUTOR_OK);
    {
        std::unique_lock lk(dl.mu);
        dl.cv.wait(lk, [&] { return dl.fired; });
        CHECK(dl.status == DISTRIBUTOR_OK);
    }
    CHECK(dl.max_done.load() > 0);
    distributor_operation_destroy(dl_op);
    distributor_context_destroy(ctx);
    CHECK(log_count > 0);
    (void)log_mu;
}

TEST_CASE("C ABI async download progress and C++ SDK wrapper", "[c-api][cpp-sdk]") {
    InstalledFixture fx;
    fx.publish_version("1.1.0", "two", 1, false);

    // Header-only C++ wrapper over C ABI.
    distributor::sdk::Options opts;
    opts.install_root = fs::to_utf8(fx.install_root);
    auto [updater, err] = distributor::sdk::Updater::open(opts);
    REQUIRE_FALSE(err);
    auto [info, ierr] = updater->info();
    REQUIRE_FALSE(ierr);
    CHECK(info.version == "1.0.0");

    auto [upd, cerr] = updater->check();
    REQUIRE_FALSE(cerr);
    REQUIRE(upd.available);
    CHECK(upd.version == "1.1.0");

    std::uint64_t seen_bytes = 0;
    auto derr = updater->download([&](std::uint64_t d, std::uint64_t) { seen_bytes = d; });
    REQUIRE_FALSE(derr);
    CHECK(seen_bytes == upd.download_size);

    auto [info2, ierr2] = updater->info();
    REQUIRE_FALSE(ierr2);
    REQUIRE(info2.pending_version.has_value());
    CHECK(*info2.pending_version == "1.1.0");
}

TEST_CASE("C ABI checks and downloads over loopback HTTP with retry and resume", "[c-api][http]") {
    InstalledFixture fx;
    fx.publish_version("1.1.0", "http", 1, false);
    test::LocalHttpServer server(fx.repo_dir);
    server.fail_next_with_503(1);
    server.truncate_first_package_at(256);

    distributor::sdk::Options opts;
    opts.install_root = fs::to_utf8(fx.install_root);
    opts.source_url = server.base_url();
    auto [updater, err] = distributor::sdk::Updater::open(opts);
    REQUIRE_FALSE(err);

    auto [upd, cerr] = updater->check();
    REQUIRE_FALSE(cerr);
    REQUIRE(upd.available);
    CHECK(upd.version == "1.1.0");

    // Download gets truncated on attempt 1, then resumes via Range on attempt 2.
    auto derr = updater->download();
    REQUIRE_FALSE(derr);
    CHECK(server.range_request_count() >= 1);
    auto [info, ierr] = updater->info();
    REQUIRE_FALSE(ierr);
    CHECK(info.pending_version == "1.1.0");
}

TEST_CASE("C ABI auto_update defaults to OFF, exposes isolated user paths and supports check-only/custom-API params",
          "[c-api][custom-api][manifest]") {
    InstalledFixture fx;
    const auto pkg = fx.make_version("1.2.0", "three");
    const std::string rel = "packages/capi-1.2.0.distpkg";
    REQUIRE(fs::copy_file(pkg.file, fx.repo_dir / fs::from_utf8(rel), false));

    // Write signed server manifest.json with both host desktop and iOS external target.
    package::ServerManifest sm;
    sm.app_id = "com.example.capi";
    sm.channel = "stable";
    sm.version = *Version::parse("1.2.0");
    sm.published = platform::unix_now();
    sm.notes = "Manifest release 1.2.0";

    const std::string host_key = std::format("{}-{}", platform::current_os(), platform::current_arch());
    package::ServerManifestPlatform host_plat;
    host_plat.download_url = rel;
    host_plat.sha256 = pkg.sha256;
    host_plat.size = pkg.size;
    host_plat.in_app_install = true;
    package::sign_server_manifest_platform(sm, host_key, host_plat, fx.keys.release);
    sm.platforms.emplace(host_key, host_plat);

    package::ServerManifestPlatform ios_plat;
    ios_plat.download_url = "https://apps.apple.com/app/id999999";
    ios_plat.in_app_install = false;
    package::sign_server_manifest_platform(sm, "ios", ios_plat, fx.keys.release);
    sm.platforms.emplace("ios", ios_plat);

    test::write(fx.repo_dir / "manifest.json", package::serialize_server_manifest(sm));

    test::LocalHttpServer server(fx.repo_dir);
    server.require_header("authorization: bearer secret-tok");

    // 1. Default auto_update is OFF, persists on toggle, and user paths are disjoint from install_root.
    {
        distributor::sdk::Options opts;
        opts.install_root = fs::to_utf8(fx.install_root);
        auto [updater, err] = distributor::sdk::Updater::open(opts);
        REQUIRE_FALSE(err);
        auto [auto_upd, aerr] = updater->auto_update();
        REQUIRE_FALSE(aerr);
        CHECK_FALSE(auto_upd);
        REQUIRE_FALSE(updater->set_auto_update(true));
        auto [auto_upd2, aerr2] = updater->auto_update();
        REQUIRE_FALSE(aerr2);
        CHECK(auto_upd2);
        REQUIRE_FALSE(updater->set_auto_update(false));

        auto [paths, perr] = updater->user_paths();
        REQUIRE_FALSE(perr);
        CHECK_FALSE(paths.data_dir.empty());
        CHECK_FALSE(paths.config_dir.empty());
        CHECK_FALSE(paths.cache_dir.empty());
        CHECK(paths.data_dir != fs::to_utf8(fx.install_root));

        // 2. Check via direct manifest.json feed_url with auth_token & custom header.
        distributor::sdk::CheckOptions co;
        co.feed_url = server.base_url() + "manifest.json";
        co.auth_token = "secret-tok";
        co.headers = {{"X-Client-App", "minicut"}};
        co.auto_update = false;
        auto [upd, cerr] = updater->check(co);
        REQUIRE_FALSE(cerr);
        CHECK(upd.has_update());
        CHECK(upd.version == "1.2.0");
        CHECK(upd.current_version == "1.0.0");
        CHECK(upd.in_app_install_supported);
        CHECK(upd.download_url == server.base_url() + rel);
        // Download uses the authenticated headers carried from check().
        REQUIRE_FALSE(updater->download());

        // 3. Passing unsupported mobile platform ("ios") still detects version change,
        // reports in_app_install_supported = false, and refuses download/apply.
        distributor::sdk::CheckOptions ios_co;
        ios_co.feed_url = server.base_url() + "manifest.json";
        ios_co.current_version = "1.0.0";
        ios_co.platform = "ios";
        ios_co.arch = "";
        ios_co.auth_token = "secret-tok";
        auto [ios_upd, ios_err] = updater->check(ios_co);
        REQUIRE_FALSE(ios_err);
        CHECK(ios_upd.has_update());
        CHECK(ios_upd.version == "1.2.0");
        CHECK_FALSE(ios_upd.in_app_install_supported);
        CHECK(ios_upd.download_url == "https://apps.apple.com/app/id999999");
        CHECK(updater->download().code == DISTRIBUTOR_E_UNSUPPORTED);
    }

    // 4. App-owned custom API flow: caller passes typed C params directly (zero JSON string).
    {
        distributor::sdk::Options opts;
        opts.install_root = fs::to_utf8(fx.install_root);
        auto [updater, err] = distributor::sdk::Updater::open(opts);
        REQUIRE_FALSE(err);

        // Build signature for absolute URL passed by app's custom backend.
        const std::string abs_url = server.base_url() + rel;
        package::ServerManifestPlatform custom_p;
        custom_p.download_url = abs_url;
        custom_p.sha256 = pkg.sha256;
        custom_p.size = pkg.size;
        package::sign_server_manifest_platform(sm, host_key, custom_p, fx.keys.release);

        distributor::sdk::RemoteRelease r;
        r.version = "1.2.0";
        r.download_url = abs_url;
        r.sha256 = pkg.sha256;
        r.signature = custom_p.signature;
        r.key_id = custom_p.key_id;
        r.download_size = pkg.size;
        r.notes = "From custom backend API";
        r.auth_token = "secret-tok";

        auto [upd, eerr] = updater->evaluate_update(r);
        REQUIRE_FALSE(eerr);
        CHECK(upd.has_update());
        CHECK(upd.in_app_install_supported);
        CHECK(upd.notes == "From custom backend API");

        // Tampered signature must be rejected immediately.
        r.signature = crypto::base64(std::vector<std::uint8_t>(64, 0));
        auto [bad_upd, bad_err] = updater->evaluate_update(r);
        CHECK(bad_err.code == DISTRIBUTOR_E_SIGNATURE_INVALID);
    }

    // 5. Check-only mode without any Distributor installation (e.g. mobile/external/portable app):
    {
        distributor::sdk::Options opts;
        opts.app_id = "com.example.capi";
        opts.current_version = "1.0.0";
        opts.platform = "android";
        auto [checker, err] = distributor::sdk::Updater::open(opts);
        REQUIRE_FALSE(err);

        distributor::sdk::RemoteRelease r;
        r.version = "1.2.0";
        r.download_url = "https://play.google.com/store/apps/details?id=com.example.capi";
        r.notes = "Android release";
        auto [upd, eerr] = checker->evaluate_update(r);
        REQUIRE_FALSE(eerr);
        CHECK(upd.has_update());
        CHECK(upd.version == "1.2.0");
        CHECK(upd.current_version == "1.0.0");
        CHECK_FALSE(upd.in_app_install_supported);
        CHECK(upd.download_url == r.download_url);
        CHECK(checker->download().code == DISTRIBUTOR_E_UNSUPPORTED);
        CHECK(checker->apply_and_restart().code == DISTRIBUTOR_E_UNSUPPORTED);
        CHECK(checker->uninstall().code == DISTRIBUTOR_E_UNSUPPORTED);
    }

    // 6. C ABI buffered log polling and smaller-struct backward compatibility.
    {
        distributor_context_options copts;
        distributor_context_options_init(&copts);
        const std::string root_utf8 = fs::to_utf8(fx.install_root);
        copts.install_root = root_utf8.c_str();
        copts.log_level = DISTRIBUTOR_LOG_DEBUG;
        distributor_context* ctx = nullptr;
        REQUIRE(distributor_context_create(&copts, &ctx) == DISTRIBUTOR_OK);

        // Simulate older v1.0 caller passing a smaller distributor_install_info struct_size.
        distributor_install_info old_info{};
        old_info.struct_size = static_cast<uint32_t>(offsetof(distributor_install_info, self_update_supported) + sizeof(int32_t));
        REQUIRE(distributor_get_install_info(ctx, &old_info) == DISTRIBUTOR_OK);
        CHECK(std::string(old_info.app_id) == "com.example.capi");
        CHECK(old_info.install_kind == nullptr);  // beyond caller's struct_size
        distributor_install_info_free(&old_info);

        distributor_check_options co;
        distributor_check_options_init(&co);
        const std::string murl = server.base_url() + "manifest.json";
        co.feed_url = murl.c_str();
        co.auth_token = "secret-tok";
        REQUIRE(distributor_check_with_options(ctx, &co, nullptr) == DISTRIBUTOR_OK);

        int32_t lvl = -1;
        char buf[256] = {};
        CHECK(distributor_pop_log(ctx, &lvl, buf, sizeof(buf)) > 0);
        distributor_context_destroy(ctx);
    }
}

TEST_CASE("C ABI evaluate_update supports full + delta download with automatic fallback to full package",
          "[c-api][custom-api][delta]") {
    TempDir tmp;
    const auto keys = test::make_keys("com.example.deltaapi");
    const auto repo_dir = tmp / "repo";
    const auto install_root = tmp / "install";
    std::filesystem::create_directories(repo_dir / "packages");

    // Shared incompressible 192 KiB payload so .distdelta is strictly smaller than full .distpkg.
    std::string shared_blob(192 * 1024, '\0');
    std::uint32_t state = 0x12345678u;
    for (char& ch : shared_blob) {
        state = state * 1664525u + 1013904223u;
        ch = static_cast<char>((state >> 16) & 0xFFu);
    }

    auto build_pkg = [&](std::string_view ver, std::string_view marker) {
        const auto in = tmp / ("in-" + std::string(ver));
        test::write(in / "delta_app", "#!/bin/sh\necho " + std::string(marker) + "\n", true);
        test::write(in / "assets.bin", shared_blob);
        package::PackOptions po;
        po.input_dir = in;
        po.output_file = tmp / ("pkg-" + std::string(ver) + ".distpkg");
        po.app_id = "com.example.deltaapi";
        po.app_name = "Delta API Test";
        po.version = *Version::parse(ver);
        po.os = std::string(platform::current_os());
        po.arch = std::string(platform::current_arch());
        po.entry = "delta_app";
        po.zstd.level = 1;
        auto res = package::create_package(po, keys.release, CancelToken{});
        REQUIRE(res);
        return *res;
    };

    const auto pkg1 = build_pkg("1.0.0", "v1");
    const auto pkg2 = build_pkg("1.1.0", "v2");
    const auto pkg3 = build_pkg("1.2.0", "v3");

    const auto root = package::verify_initial_root(keys.root_envelope);
    REQUIRE(root);

    package::DeltaOptions dopts;
    dopts.from_package = pkg1.file;
    dopts.to_package = pkg2.file;
    dopts.output_file = tmp / "delta-1.0.0-to-1.1.0.distdelta";
    dopts.root = *root;
    dopts.zstd.level = 1;
    auto delta = package::create_delta(dopts, keys.release, CancelToken{});
    REQUIRE(delta);
    REQUIRE(delta->size < pkg2.size);

    REQUIRE(fs::copy_file(pkg2.file, repo_dir / "packages" / "app-1.1.0.distpkg", false));
    REQUIRE(fs::copy_file(delta->file, repo_dir / "packages" / "app-1.0.0-to-1.1.0.distdelta", false));
    REQUIRE(fs::copy_file(pkg3.file, repo_dir / "packages" / "app-1.2.0.distpkg", false));

    core::InstallOptions io;
    io.package = pkg1.file;
    io.root_metadata = keys.root_envelope;
    io.install_root = install_root;
    io.channel = "stable";
    io.source_url = "https://updates.example.com/";
    io.launcher_name = "delta_app";
    io.desktop_integration = false;
    REQUIRE(core::install(io, CancelToken{}));

    test::LocalHttpServer server(repo_dir);

    distributor::sdk::Options opts;
    opts.install_root = fs::to_utf8(install_root);
    auto [updater, err] = distributor::sdk::Updater::open(opts);
    REQUIRE_FALSE(err);

    // 1. Mismatched delta_from_version ignores delta and reports full package size.
    {
        distributor::sdk::RemoteRelease rel;
        rel.version = "1.1.0";
        rel.download_url = server.base_url() + "packages/app-1.1.0.distpkg";
        rel.sha256 = pkg2.sha256;
        rel.download_size = pkg2.size;
        rel.delta_url = server.base_url() + "packages/app-1.0.0-to-1.1.0.distdelta";
        rel.delta_sha256 = delta->sha256;
        rel.delta_size = delta->size;
        rel.delta_from_version = "0.9.0";

        auto [upd, eerr] = updater->evaluate_update(rel);
        REQUIRE_FALSE(eerr);
        CHECK(upd.has_update());
        CHECK(upd.in_app_install_supported);
        CHECK_FALSE(upd.using_delta);
        CHECK(upd.download_size == pkg2.size);
    }

    // 2. Matching delta patches v1.0.0 -> v1.1.0 via native download.
    {
        distributor::sdk::RemoteRelease rel;
        rel.version = "1.1.0";
        rel.download_url = server.base_url() + "packages/app-1.1.0.distpkg";
        rel.sha256 = pkg2.sha256;
        rel.download_size = pkg2.size;
        rel.delta_url = server.base_url() + "packages/app-1.0.0-to-1.1.0.distdelta";
        rel.delta_sha256 = delta->sha256;
        rel.delta_size = delta->size;
        rel.delta_from_version = "1.0.0";
        rel.notes = "Delta release 1.1.0";

        auto [upd, eerr] = updater->evaluate_update(rel);
        REQUIRE_FALSE(eerr);
        CHECK(upd.has_update());
        CHECK(upd.in_app_install_supported);
        CHECK(upd.using_delta);
        CHECK(upd.download_size == delta->size);
        CHECK(upd.download_url == rel.download_url);

        REQUIRE_FALSE(updater->download());
        auto [info, ierr] = updater->info();
        REQUIRE_FALSE(ierr);
        CHECK(info.pending_version == "1.1.0");
        const auto staged_entry = fs::read_file(install_root / "versions" / "1.1.0" / "delta_app", 1024);
        REQUIRE(staged_entry);
        CHECK(staged_entry->find("echo v2") != std::string::npos);
    }

    // 3. Missing/404 delta automatically falls back to full .distpkg and stages 1.2.0.
    {
        distributor::sdk::RemoteRelease rel;
        rel.version = "1.2.0";
        rel.download_url = server.base_url() + "packages/app-1.2.0.distpkg";
        rel.sha256 = pkg3.sha256;
        rel.download_size = pkg3.size;
        rel.delta_url = server.base_url() + "packages/missing-1.0.0-to-1.2.0.distdelta";
        rel.delta_sha256 = delta->sha256;
        rel.delta_size = delta->size;
        rel.delta_from_version = "1.0.0";

        auto [upd, eerr] = updater->evaluate_update(rel);
        REQUIRE_FALSE(eerr);
        CHECK(upd.has_update());
        CHECK(upd.using_delta);
        REQUIRE_FALSE(updater->download());

        auto [info, ierr] = updater->info();
        REQUIRE_FALSE(ierr);
        CHECK(info.pending_version == "1.2.0");
        const auto staged_entry = fs::read_file(install_root / "versions" / "1.2.0" / "delta_app", 1024);
        REQUIRE(staged_entry);
        CHECK(staged_entry->find("echo v3") != std::string::npos);
    }

    // 4. Older C ABI callers passing distributor_update_info without using_delta still succeed.
    {
        distributor_context_options copts;
        distributor_context_options_init(&copts);
        const std::string root_utf8 = fs::to_utf8(install_root);
        copts.install_root = root_utf8.c_str();
        distributor_context* ctx = nullptr;
        REQUIRE(distributor_context_create(&copts, &ctx) == DISTRIBUTOR_OK);

        distributor_remote_release c_rel;
        distributor_remote_release_init(&c_rel);
        c_rel.version = "1.1.0";
        const std::string full_url = server.base_url() + "packages/app-1.1.0.distpkg";
        const std::string delta_url = server.base_url() + "packages/app-1.0.0-to-1.1.0.distdelta";
        c_rel.download_url = full_url.c_str();
        c_rel.sha256 = pkg2.sha256.c_str();
        c_rel.download_size = pkg2.size;
        c_rel.delta_url = delta_url.c_str();
        c_rel.delta_sha256 = delta->sha256.c_str();
        c_rel.delta_size = delta->size;

        distributor_update_info old_upd{};
        old_upd.struct_size =
            static_cast<uint32_t>(offsetof(distributor_update_info, in_app_install_supported) + sizeof(int32_t));
        REQUIRE(distributor_evaluate_update(ctx, &c_rel, &old_upd) == DISTRIBUTOR_OK);
        CHECK(old_upd.available == 1);
        CHECK(old_upd.in_app_install_supported == 1);
        CHECK(old_upd.using_delta == 0);  // beyond caller's struct_size
        distributor_update_info_free(&old_upd);
        distributor_context_destroy(ctx);
    }
}
