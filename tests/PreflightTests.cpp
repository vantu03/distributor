// SPDX-License-Identifier: MIT
// Unit + integration tests for Distributor Core preflight checks:
//  - Cross-platform disk_space, probe_directory_writable, same_filesystem
//  - Healthy install preflight & .partial resume subtraction from required_bytes
//  - Insufficient disk space (shortfall calculation + download() failing fast
//    with Errc::disk_full before issuing any HTTP request)
//  - Non-writable staging directory (POSIX chmod / Windows NTFS ACL + download()
//    failing fast with Errc::permission_denied before any HTTP request)
//  - Active update.lock detection (update_in_progress)
//  - Check-only unsupported install reporting
//  - C ABI distributor_preflight() & C++17 SDK Updater::preflight()
#include "LocalHttpServer.hpp"
#include "TestSupport.hpp"
#include "core/Install.hpp"
#include "core/Update.hpp"
#include "distributor/distributor.h"
#include "distributor/distributor.hpp"
#include "foundation/Fs.hpp"
#include "foundation/Process.hpp"
#include "package/Package.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <format>
#include <string>

#if !defined(_WIN32)
#include <unistd.h>
#endif

using namespace distributor;
using namespace distributor::core;
using namespace distributor::package;
using namespace distributor::test;

namespace {

// RAII helper that denies write access to a directory and restores it on exit.
struct DenyWriteGuard {
    stdfs::path dir;
    bool active = false;
#if defined(_WIN32)
    std::string username;
#endif

    explicit DenyWriteGuard(stdfs::path d) : dir(std::move(d)) {
#if defined(_WIN32)
        if (auto u = platform::env("USERNAME"); u && !u->empty()) {
            username = *u;
            process::SpawnOptions sp;
            sp.executable = fs::from_utf8("C:/Windows/System32/icacls.exe");
            sp.args = {fs::to_utf8(dir), "/deny", username + ":(WD,AD)"};
            if (auto r = process::run(sp); r && *r == 0) {
                active = true;
            }
        }
#else
        if (::geteuid() != 0) {
            if (fs::set_permissions(dir, 0555)) active = true;
        }
#endif
    }

    ~DenyWriteGuard() {
        if (!active) return;
#if defined(_WIN32)
        process::SpawnOptions sp;
        sp.executable = fs::from_utf8("C:/Windows/System32/icacls.exe");
        sp.args = {fs::to_utf8(dir), "/remove:d", username};
        (void)process::run(sp);
#else
        (void)fs::set_permissions(dir, 0755);
#endif
    }

    DenyWriteGuard(const DenyWriteGuard&) = delete;
    DenyWriteGuard& operator=(const DenyWriteGuard&) = delete;
};

struct PreflightFixture {
    TempDir tmp;
    test::Keys keys = make_keys("com.example.preflight");
    stdfs::path install_root = tmp / "installed";
    std::string entry_name = platform::current_os() == "windows" ? "app.exe" : "app";

    PreflightFixture() {
        const stdfs::path src = tmp / "src-1.0.0";
        stdfs::create_directories(src);
        (void)fs::write_file_atomic(src / entry_name, "#!/bin/sh\necho 1.0.0\n", true);
        (void)fs::write_file_atomic(src / "data.bin", std::string(64u << 10, 'A'));
        PackOptions po;
        po.input_dir = src;
        po.output_file = tmp / "pkg-1.0.0.distpkg";
        po.app_id = "com.example.preflight";
        po.app_name = "Preflight App";
        po.version = *Version::parse("1.0.0");
        po.os = std::string(platform::current_os());
        po.arch = std::string(platform::current_arch());
        po.entry = entry_name;
        po.zstd.level = 1;
        auto packed = create_package(po, keys.release, CancelToken{});
        REQUIRE(packed);

        InstallOptions io;
        io.package = packed->file;
        io.install_root = install_root;
        io.root_metadata = keys.root_envelope;
        io.source_url = "http://127.0.0.1/";
        io.channel = "stable";
        io.launcher_name = "preflight_app";
        io.desktop_integration = false;
        REQUIRE(core::install(io, CancelToken{}));
    }

    std::unique_ptr<UpdateClient> open_client() const {
        ClientOptions opts;
        opts.install_root = install_root;
        opts.allow_insecure_http = true;
        auto client = UpdateClient::open(opts);
        REQUIRE(client);
        return std::move(*client);
    }
};

}  // namespace

TEST_CASE("Foundation disk_space, probe_directory_writable, and same_filesystem", "[preflight][foundation]") {
    TempDir tmp;
    const stdfs::path nested_nonexistent = tmp / "future" / "sub" / "cache";

    auto sp = fs::disk_space(nested_nonexistent);
    REQUIRE(sp);
    CHECK(sp->available_bytes > 0);
    CHECK(sp->capacity_bytes >= sp->available_bytes);

    auto probe = fs::probe_directory_writable(nested_nonexistent);
    CHECK(probe.writable);
    CHECK_FALSE(probe.read_only_filesystem);
    CHECK(probe.error_code == Errc::ok);
    // Must not permanently create missing directories during preflight probe.
    CHECK_FALSE(stdfs::exists(tmp / "future"));

    CHECK(fs::same_filesystem(tmp.path(), nested_nonexistent));

    const stdfs::path locked_dir = tmp / "readonly";
    stdfs::create_directories(locked_dir);
    DenyWriteGuard deny(locked_dir);
    if (deny.active) {
        auto denied = fs::probe_directory_writable(locked_dir);
        CHECK_FALSE(denied.writable);
        CHECK(denied.error_code == Errc::permission_denied);
    }
}

TEST_CASE("Core preflight passes on healthy install and accounts for existing partial resume", "[preflight][core]") {
    PreflightFixture fx;
    auto client = fx.open_client();

    // Preflight without an update still checks writability and disk availability.
    auto base_pf = client->preflight();
    REQUIRE(base_pf);
    CHECK(base_pf->ok);
    CHECK(base_pf->disk_space_ok);
    CHECK(base_pf->writable);
    CHECK(base_pf->staging_writable);
    CHECK(base_pf->install_writable);
    CHECK_FALSE(base_pf->read_only_filesystem);
    CHECK_FALSE(base_pf->update_in_progress);
    CHECK(base_pf->issues == preflight_issue::none);
    CHECK(base_pf->available_bytes > 0);
    CHECK(base_pf->shortfall_bytes == 0);
    CHECK_FALSE(base_pf->staging_path.empty());
    CHECK_FALSE(base_pf->install_path.empty());

    // Evaluate a 10 MiB remote update.
    RemoteReleaseInput rel;
    rel.version = "1.1.0";
    rel.download_url = "http://127.0.0.1/pkg-1.1.0.distpkg";
    rel.sha256 = std::string(64, 'a');
    rel.download_size = 10u << 20;  // 10 MiB
    auto upd = client->evaluate_remote_release(rel);
    REQUIRE(upd);
    REQUIRE(upd->available);

    auto pf1 = client->preflight(*upd);
    REQUIRE(pf1);
    CHECK(pf1->ok);
    CHECK(pf1->required_bytes > (30u << 20));  // 10 MiB download + ~20 MiB unpacked + margin

    // Write a 4 MiB .partial file in cache_dir; preflight should subtract 4 MiB from required_bytes.
    REQUIRE(fs::create_directories(client->layout().cache_dir()));
    const stdfs::path partial =
        client->layout().cache_dir() /
        fs::from_utf8(std::format("com.example.preflight-1.1.0-{}-{}-full.distpkg.partial",
                                  platform::current_os(), platform::current_arch()));
    REQUIRE(fs::write_file_atomic(partial, std::string(4u << 20, 'X')));

    auto pf2 = client->preflight(*upd);
    REQUIRE(pf2);
    CHECK(pf2->ok);
    CHECK(pf2->required_bytes == pf1->required_bytes - (4u << 20));
}

TEST_CASE("Core preflight detects insufficient disk space and download fails fast with disk_full", "[preflight][core]") {
    PreflightFixture fx;
    auto client = fx.open_client();

    LocalHttpServer server(fx.tmp.path());
    RemoteReleaseInput rel;
    rel.version = "1.1.0";
    rel.download_url = server.base_url() + "never-fetched.distpkg";
    rel.sha256 = std::string(64, 'b');
    rel.download_size = 1024u * 1024u;
    auto upd = client->evaluate_remote_release(rel);
    REQUIRE(upd);

    // Explicit 1 EiB override deterministically triggers insufficient disk space on any host.
    constexpr std::uint64_t kHugeBytes = std::uint64_t{1} << 60;
    auto pf = client->preflight(*upd, PreflightOptions{.required_bytes_override = kHugeBytes});
    REQUIRE(pf);
    CHECK_FALSE(pf->ok);
    CHECK_FALSE(pf->disk_space_ok);
    CHECK((pf->issues & preflight_issue::insufficient_disk_space) != 0);
    CHECK(pf->required_bytes == kHugeBytes);
    CHECK(pf->available_bytes > 0);
    CHECK(pf->shortfall_bytes == kHugeBytes - pf->available_bytes);
    CHECK(pf->message.find("insufficient disk space") != std::string::npos);

    // download() with impossibly large declared artifact must fail fast with Errc::disk_full
    // BEFORE issuing any HTTP request.
    rel.download_size = std::uint64_t{1} << 58;
    auto huge_upd = client->evaluate_remote_release(rel);
    REQUIRE(huge_upd);
    auto dl = client->download(*huge_upd, {}, CancelToken{});
    REQUIRE_FALSE(dl);
    CHECK(dl.error().code == Errc::disk_full);
    CHECK(server.request_count() == 0);
}

TEST_CASE("Core preflight detects non-writable staging dir and download fails fast with permission_denied",
          "[preflight][core]") {
    PreflightFixture fx;
    auto client = fx.open_client();
    REQUIRE(fs::create_directories(client->layout().cache_dir()));

    LocalHttpServer server(fx.tmp.path());
    RemoteReleaseInput rel;
    rel.version = "1.1.0";
    rel.download_url = server.base_url() + "never-fetched.distpkg";
    rel.sha256 = std::string(64, 'c');
    rel.download_size = 1024u * 1024u;
    auto upd = client->evaluate_remote_release(rel);
    REQUIRE(upd);

    DenyWriteGuard deny(client->layout().cache_dir());
    if (!deny.active) {
        SUCCEED("Skipped permission denial probe when running with root override");
        return;
    }

    auto pf = client->preflight(*upd);
    REQUIRE(pf);
    CHECK_FALSE(pf->ok);
    CHECK_FALSE(pf->writable);
    CHECK_FALSE(pf->staging_writable);
    CHECK((pf->issues & preflight_issue::staging_not_writable) != 0);
    CHECK_FALSE(pf->message.empty());

    // download() must fail before contacting the HTTP server.
    auto dl = client->download(*upd, {}, CancelToken{});
    REQUIRE_FALSE(dl);
    CHECK(dl.error().code == Errc::permission_denied);
    CHECK(server.request_count() == 0);
}

TEST_CASE("Core preflight detects active update lock and check-only unsupported installs", "[preflight][core]") {
    PreflightFixture fx;
    auto client = fx.open_client();

    {
        auto lk = fs::FileLock::try_acquire(client->layout().update_lock());
        REQUIRE(lk);
        auto pf = client->preflight();
        REQUIRE(pf);
        CHECK_FALSE(pf->ok);
        CHECK(pf->update_in_progress);
        CHECK((pf->issues & preflight_issue::update_in_progress) != 0);
    }

    // Lock released -> preflight passes again.
    auto pf_clear = client->preflight();
    REQUIRE(pf_clear);
    CHECK(pf_clear->ok);
    CHECK_FALSE(pf_clear->update_in_progress);

    // Check-only client reports unsupported_install cleanly.
    ClientOptions check_only;
    check_only.app_id = "com.example.mobile";
    check_only.current_version = "1.0.0";
    check_only.platform = "ios";
    auto ro_client = UpdateClient::open(check_only);
    REQUIRE(ro_client);
    auto ro_pf = (*ro_client)->preflight();
    REQUIRE(ro_pf);
    CHECK_FALSE(ro_pf->ok);
    CHECK((ro_pf->issues & preflight_issue::unsupported_install) != 0);
}

TEST_CASE("C ABI distributor_preflight and C++ SDK Updater::preflight", "[preflight][abi]") {
    PreflightFixture fx;

    // 1. Direct C ABI
    distributor_context_options copts;
    distributor_context_options_init(&copts);
    const std::string root_utf8 = fs::to_utf8(fx.install_root);
    copts.install_root = root_utf8.c_str();
    copts.allow_insecure_http = 1;
    distributor_context* ctx = nullptr;
    REQUIRE(distributor_context_create(&copts, &ctx) == DISTRIBUTOR_OK);

    distributor_remote_release rel;
    distributor_remote_release_init(&rel);
    const std::string dummy_sha(64, 'd');
    rel.version = "1.2.0";
    rel.download_url = "http://127.0.0.1/pkg-1.2.0.distpkg";
    rel.sha256 = dummy_sha.c_str();
    rel.download_size = 512u * 1024u;
    distributor_update_info uinfo;
    distributor_update_info_init(&uinfo);
    REQUIRE(distributor_evaluate_update(ctx, &rel, &uinfo) == DISTRIBUTOR_OK);
    REQUIRE(uinfo.available == 1);
    distributor_update_info_free(&uinfo);

    distributor_preflight_result res;
    distributor_preflight_result_init(&res);
    REQUIRE(distributor_preflight(ctx, nullptr, &res) == DISTRIBUTOR_OK);
    CHECK(res.ok == 1);
    CHECK(res.disk_space_ok == 1);
    CHECK(res.writable == 1);
    CHECK(res.issues == DISTRIBUTOR_PREFLIGHT_OK);
    CHECK(res.required_bytes > 0);
    CHECK(res.available_bytes >= res.required_bytes);
    CHECK(res.shortfall_bytes == 0);
    CHECK(res.staging_path != nullptr);
    CHECK(res.install_path != nullptr);
    distributor_preflight_result_free(&res);

    distributor_preflight_options popts;
    distributor_preflight_options_init(&popts);
    popts.required_bytes = std::uint64_t{1} << 60;
    distributor_preflight_result_init(&res);
    REQUIRE(distributor_preflight(ctx, &popts, &res) == DISTRIBUTOR_OK);
    CHECK(res.ok == 0);
    CHECK(res.disk_space_ok == 0);
    CHECK((res.issues & DISTRIBUTOR_PREFLIGHT_INSUFFICIENT_DISK_SPACE) != 0);
    CHECK(res.shortfall_bytes > 0);
    CHECK(res.message != nullptr);
    distributor_preflight_result_free(&res);
    distributor_context_destroy(ctx);

    // 2. C++17 header-only SDK wrapper
    distributor::sdk::Options sopt;
    sopt.install_root = root_utf8;
    auto [updater, open_err] = distributor::sdk::Updater::open(sopt);
    REQUIRE_FALSE(open_err);
    auto [spf, spf_err] = updater->preflight();
    REQUIRE_FALSE(spf_err);
    CHECK(spf.ok);
    CHECK(spf.writable);
    CHECK(spf.disk_space_ok);
    CHECK(spf.available_bytes > 0);

    auto [spf_huge, spf_huge_err] = updater->preflight({.required_bytes = std::uint64_t{1} << 60});
    REQUIRE_FALSE(spf_huge_err);
    CHECK_FALSE(spf_huge.ok);
    CHECK_FALSE(spf_huge.disk_space_ok);
    CHECK((spf_huge.issues & distributor::sdk::preflight_issue::insufficient_disk_space) != 0);
}
