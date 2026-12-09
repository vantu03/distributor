// SPDX-License-Identifier: MIT
// C ABI and header-only C++ SDK integration tests against a real installation.
#include "LocalHttpServer.hpp"
#include "TestSupport.hpp"

#include "core/Install.hpp"
#include "foundation/Http.hpp"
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

#if !defined(_WIN32)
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
#endif
