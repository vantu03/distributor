// SPDX-License-Identifier: MIT
// Unit + integration tests for Distributor Core structured update events:
//  - Full lifecycle: check_started -> check_completed -> preflight_completed ->
//    download_started -> download_retry (HTTP 503) -> verify_failed ->
//    delta_fallback -> full download -> stage_started -> stage_completed
//  - Preflight failure (disk_full), full checksum verify_failed + download_failed,
//    and download_cancelled events
//  - C ABI distributor_pop_event FIFO, distributor_set_event_callback,
//    distributor_event_type_name, and C++17 SDK Updater::on_event / drain_events
#include "LocalHttpServer.hpp"
#include "TestSupport.hpp"
#include "core/Install.hpp"
#include "core/Update.hpp"
#include "distributor/distributor.h"
#include "distributor/distributor.hpp"
#include "foundation/Fs.hpp"
#include "package/Delta.hpp"
#include "package/Metadata.hpp"
#include "package/Package.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <random>
#include <string>
#include <vector>

using namespace distributor;
using namespace distributor::core;
using namespace distributor::package;
using namespace distributor::test;

namespace {

std::string make_incompressible(std::size_t size, std::uint32_t seed) {
    std::mt19937 rng(seed);
    std::string out(size, '\0');
    for (std::size_t i = 0; i < size; ++i) out[i] = static_cast<char>(rng() & 0xffu);
    return out;
}

struct EventFixture {
    TempDir tmp;
    test::Keys keys = make_keys("com.example.events");
    stdfs::path repo_dir = tmp / "repo";
    stdfs::path install_root = tmp / "installed";
    std::string entry_name = platform::current_os() == "windows" ? "app.exe" : "app";
    std::string shared_blob = make_incompressible(256u << 10, 77);
    PackResult v1_pkg;
    PackResult v2_pkg;
    DeltaResult delta_pkg;

    EventFixture() {
        stdfs::create_directories(repo_dir / "packages");
        (void)fs::write_file_atomic(repo_dir / "1.root.json", keys.root_envelope);
        (void)fs::write_file_atomic(repo_dir / "root.json", keys.root_envelope);
        v1_pkg = make_version("1.0.0", "one", shared_blob);
        v2_pkg = make_version("1.1.0", "two", shared_blob);

        const auto v2_repo = repo_dir / "packages" / "events-1.1.0.distpkg";
        REQUIRE(fs::copy_file(v2_pkg.file, v2_repo, true));
        const auto delta_repo = repo_dir / "packages" / "events-1.0.0-to-1.1.0.distdelta";
        DeltaOptions dopt;
        dopt.from_package = v1_pkg.file;
        dopt.to_package = v2_pkg.file;
        dopt.output_file = delta_repo;
        dopt.root = keys.meta;
        dopt.zstd.level = 1;
        auto dr = create_delta(dopt, keys.release, CancelToken{});
        REQUIRE(dr);
        delta_pkg = std::move(*dr);

        InstallOptions io;
        io.package = v1_pkg.file;
        io.install_root = install_root;
        io.root_metadata = keys.root_envelope;
        io.source_url = "http://127.0.0.1/";
        io.channel = "stable";
        io.launcher_name = "events_app";
        io.desktop_integration = false;
        REQUIRE(core::install(io, CancelToken{}));
    }

    PackResult make_version(const std::string& ver, const std::string& marker, const std::string& payload) {
        const stdfs::path src = tmp / ("src-" + ver);
        stdfs::create_directories(src);
        (void)fs::write_file_atomic(src / entry_name, "#!/bin/sh\necho " + marker + "\n", true);
        (void)fs::write_file_atomic(src / "assets.bin", payload);
        PackOptions po;
        po.input_dir = src;
        po.output_file = tmp / ("pkg-" + ver + ".distpkg");
        po.app_id = "com.example.events";
        po.app_name = "Events App";
        po.version = *Version::parse(ver);
        po.os = std::string(platform::current_os());
        po.arch = std::string(platform::current_arch());
        po.entry = entry_name;
        po.zstd.level = 1;
        auto packed = create_package(po, keys.release, CancelToken{});
        REQUIRE(packed);
        return std::move(*packed);
    }

    void write_release_index() {
        ReleaseIndex idx;
        idx.app_id = "com.example.events";
        idx.channel = "stable";
        idx.version = 1;
        idx.expires = platform::unix_now() + 86400;
        Release r110;
        r110.version = *Version::parse("1.1.0");
        r110.notes = "Events release";
        r110.artifacts.push_back(Artifact{std::string(platform::current_os()), std::string(platform::current_arch()),
                                          ArtifactKind::full, "", "packages/events-1.1.0.distpkg", v2_pkg.size,
                                          v2_pkg.sha256});
        r110.artifacts.push_back(Artifact{std::string(platform::current_os()), std::string(platform::current_arch()),
                                          ArtifactKind::delta, "1.0.0", "packages/events-1.0.0-to-1.1.0.distdelta",
                                          delta_pkg.size, delta_pkg.sha256});
        idx.releases.push_back(std::move(r110));
        const std::string signed_idx =
            sign_envelope(payload_type_release, serialize_release_index(idx), {&keys.release});
        REQUIRE(fs::write_file_atomic(repo_dir / "release.stable.json", signed_idx));
    }
};

}  // namespace

TEST_CASE("Core emits structured events for check, preflight, HTTP 503 retry, delta fallback, and stage completion",
          "[events][core]") {
    EventFixture fx;
    fx.write_release_index();

    // Corrupt delta on disk so delta download retries after 503, fails hash verify,
    // emits delta_fallback, and succeeds via full .distpkg.
    const auto delta_path = fx.repo_dir / "packages" / "events-1.0.0-to-1.1.0.distdelta";
    auto raw_delta = fs::read_file(delta_path);
    REQUIRE(raw_delta);
    (*raw_delta)[raw_delta->size() / 2] = static_cast<char>((*raw_delta)[raw_delta->size() / 2] ^ 0xff);
    REQUIRE(fs::write_file_atomic(delta_path, *raw_delta));

    LocalHttpServer server(fx.repo_dir);

    std::mutex mu;
    std::vector<UpdateEvent> events;
    ClientOptions opts;
    opts.install_root = fx.install_root;
    opts.source_url = server.base_url();
    opts.allow_insecure_http = true;
    opts.event_sink = [&](const UpdateEvent& ev) {
        const std::scoped_lock lk(mu);
        events.push_back(ev);
    };
    auto client = UpdateClient::open(opts);
    REQUIRE(client);

    auto upd = (*client)->check(CancelToken{});
    REQUIRE(upd);
    REQUIRE(upd->available);
    REQUIRE(upd->using_delta);

    auto pf = (*client)->preflight(*upd);
    REQUIRE(pf);
    REQUIRE(pf->ok);

    // Inject one transient HTTP 503 right before the delta download starts.
    server.fail_next_with_503(1);
    REQUIRE((*client)->download(*upd, {}, CancelToken{}));

    auto has = [&](UpdateEventType t) {
        return std::ranges::any_of(events, [&](const UpdateEvent& e) { return e.type == t; });
    };

    CHECK(has(UpdateEventType::check_started));
    CHECK(has(UpdateEventType::check_completed));
    CHECK(has(UpdateEventType::preflight_completed));
    CHECK(has(UpdateEventType::download_started));
    CHECK(has(UpdateEventType::download_completed));
    CHECK(has(UpdateEventType::verify_started));
    CHECK(has(UpdateEventType::stage_started));
    CHECK(has(UpdateEventType::stage_completed));

    // Verify HTTP 503 retry event recorded attempt=1, error_code=http_status, native_error=503.
    const auto retry_it = std::ranges::find_if(events, [](const UpdateEvent& e) {
        return e.type == UpdateEventType::download_retry;
    });
    REQUIRE(retry_it != events.end());
    CHECK(retry_it->attempt == 1);
    CHECK(retry_it->error_code == Errc::http_status);
    CHECK(retry_it->native_error == 503);
    CHECK(retry_it->using_delta);
    CHECK(retry_it->timestamp_unix_ms > 0);

    // Verify verify_failed and delta_fallback recorded hash_mismatch on delta.
    const auto vf_it = std::ranges::find_if(events, [](const UpdateEvent& e) {
        return e.type == UpdateEventType::verify_failed;
    });
    REQUIRE(vf_it != events.end());
    CHECK(vf_it->error_code == Errc::hash_mismatch);
    CHECK(vf_it->using_delta);

    const auto fb_it = std::ranges::find_if(events, [](const UpdateEvent& e) {
        return e.type == UpdateEventType::delta_fallback;
    });
    REQUIRE(fb_it != events.end());
    CHECK(fb_it->error_code == Errc::hash_mismatch);
    CHECK(fb_it->version == "1.1.0");
    CHECK(fb_it->from_version == "1.0.0");

    // Final stage_completed must reflect full package (using_delta == false).
    const auto done_it = std::ranges::find_if(events, [](const UpdateEvent& e) {
        return e.type == UpdateEventType::stage_completed;
    });
    REQUIRE(done_it != events.end());
    CHECK_FALSE(done_it->using_delta);
    CHECK(done_it->bytes == fx.v2_pkg.size);
    CHECK(done_it->version == "1.1.0");
    CHECK(done_it->from_version == "1.0.0");
}

TEST_CASE("Core emits preflight_failed, download_failed on bad hash, and download_cancelled", "[events][core]") {
    EventFixture fx;
    LocalHttpServer server(fx.repo_dir);

    std::vector<UpdateEvent> events;
    ClientOptions opts;
    opts.install_root = fx.install_root;
    opts.allow_insecure_http = true;
    opts.event_sink = [&](const UpdateEvent& ev) { events.push_back(ev); };
    auto client = UpdateClient::open(opts);
    REQUIRE(client);

    // 1. Preflight failed (insufficient disk space)
    auto pf = (*client)->preflight(PreflightOptions{.required_bytes_override = std::uint64_t{1} << 60});
    REQUIRE(pf);
    CHECK_FALSE(pf->ok);
    REQUIRE_FALSE(events.empty());
    CHECK(events.back().type == UpdateEventType::preflight_failed);
    CHECK(events.back().error_code == Errc::disk_full);
    events.clear();

    // 2. Full package bad checksum -> verify_failed + download_failed, never stage_completed
    RemoteReleaseInput bad_rel;
    bad_rel.version = "1.1.0";
    bad_rel.download_url = server.base_url() + "packages/events-1.1.0.distpkg";
    bad_rel.sha256 = std::string(64, '0');
    bad_rel.download_size = fx.v2_pkg.size;
    auto bad_upd = (*client)->evaluate_remote_release(bad_rel);
    REQUIRE(bad_upd);
    auto bad_dl = (*client)->download(*bad_upd, {}, CancelToken{});
    REQUIRE_FALSE(bad_dl);
    CHECK(bad_dl.error().code == Errc::hash_mismatch);
    CHECK(std::ranges::any_of(events, [](const UpdateEvent& e) {
        return e.type == UpdateEventType::verify_failed && e.error_code == Errc::hash_mismatch;
    }));
    CHECK(std::ranges::any_of(events, [](const UpdateEvent& e) {
        return e.type == UpdateEventType::download_failed && e.error_code == Errc::hash_mismatch;
    }));
    CHECK_FALSE(std::ranges::any_of(events, [](const UpdateEvent& e) {
        return e.type == UpdateEventType::stage_completed;
    }));
    events.clear();

    // 3. Pre-cancelled download -> download_cancelled
    RemoteReleaseInput good_rel;
    good_rel.version = "1.1.0";
    good_rel.download_url = server.base_url() + "packages/events-1.1.0.distpkg";
    good_rel.sha256 = fx.v2_pkg.sha256;
    good_rel.download_size = fx.v2_pkg.size;
    auto good_upd = (*client)->evaluate_remote_release(good_rel);
    REQUIRE(good_upd);
    CancelToken cancel;
    cancel.cancel();
    auto cdl = (*client)->download(*good_upd, {}, cancel);
    REQUIRE_FALSE(cdl);
    CHECK(cdl.error().code == Errc::cancelled);
    CHECK(std::ranges::any_of(events, [](const UpdateEvent& e) {
        return e.type == UpdateEventType::download_cancelled && e.error_code == Errc::cancelled;
    }));
}

TEST_CASE("C ABI distributor_pop_event, push callback, type names, and C++ SDK Updater events", "[events][abi]") {
    EventFixture fx;
    const std::string root_utf8 = fs::to_utf8(fx.install_root);

    CHECK(std::string(distributor_event_type_name(DISTRIBUTOR_EVENT_DELTA_FALLBACK)) == "delta_fallback");
    CHECK(std::string(distributor_event_type_name(DISTRIBUTOR_EVENT_DOWNLOAD_RETRY)) == "download_retry");
    CHECK(std::string(distributor_event_type_name(999)) == "unknown");

    // 1. C ABI push callback + FIFO pop
    distributor_context_options copts;
    distributor_context_options_init(&copts);
    copts.install_root = root_utf8.c_str();
    distributor_context* ctx = nullptr;
    REQUIRE(distributor_context_create(&copts, &ctx) == DISTRIBUTOR_OK);

    int pushed_count = 0;
    auto cb = [](void* user, const distributor_event* ev) {
        if (ev != nullptr && ev->type > 0) {
            ++(*static_cast<int*>(user));
        }
    };
    REQUIRE(distributor_set_event_callback(ctx, cb, &pushed_count) == DISTRIBUTOR_OK);

    distributor_preflight_result pf;
    distributor_preflight_result_init(&pf);
    REQUIRE(distributor_preflight(ctx, nullptr, &pf) == DISTRIBUTOR_OK);
    distributor_preflight_result_free(&pf);
    CHECK(pushed_count == 1);

    distributor_event ev;
    distributor_event_init(&ev);
    REQUIRE(distributor_pop_event(ctx, &ev) == 1);
    CHECK(ev.type == DISTRIBUTOR_EVENT_PREFLIGHT_COMPLETED);
    CHECK(ev.error_code == DISTRIBUTOR_OK);
    CHECK(ev.timestamp_unix_ms > 0);
    distributor_event_free(&ev);
    CHECK(distributor_pop_event(ctx, &ev) == 0);

    REQUIRE(distributor_set_event_callback(ctx, nullptr, nullptr) == DISTRIBUTOR_OK);
    distributor_context_destroy(ctx);

    // 2. C++17 header-only SDK wrapper (on_event + drain_events)
    std::vector<distributor::sdk::UpdateEvent> pushed;
    distributor::sdk::Options sopt;
    sopt.install_root = root_utf8;
    sopt.on_event = [&](const distributor::sdk::UpdateEvent& e) { pushed.push_back(e); };
    auto [updater, err] = distributor::sdk::Updater::open(sopt);
    REQUIRE_FALSE(err);

    auto [spf, spf_err] = updater->preflight({.required_bytes = std::uint64_t{1} << 60});
    REQUIRE_FALSE(spf_err);
    CHECK_FALSE(spf.ok);
    REQUIRE(pushed.size() == 1);
    CHECK(pushed[0].type == distributor::sdk::EventType::preflight_failed);
    CHECK(pushed[0].type_name == "preflight_failed");
    CHECK(pushed[0].error_code == DISTRIBUTOR_E_DISK_FULL);
    CHECK(pushed[0].error_name == "disk_full");

    auto drained = updater->drain_events();
    REQUIRE(drained.size() == 1);
    CHECK(drained[0].type == distributor::sdk::EventType::preflight_failed);
    CHECK(updater->drain_events().empty());
}
