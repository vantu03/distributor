// SPDX-License-Identifier: MIT
// Unit + integration tests for cooperative download Pause / Resume:
//  - CancelToken pause(), resume(), paused(), wait_while_paused(), cancel() wake
//  - ProgressTracker elapsed time freeze across pause & wire speed isolation on resume
//  - Multi-cycle HTTP Range (206) pause/resume via C ABI & C++17 SDK (verifying TCP
//    connection closure while paused, .partial persistence, Range offsets, and events)
//  - Pause/resume against Range-ignoring (200 OK) server
//  - Cancel while paused, destroy while paused (no deadlock), and C ABI error contracts
#include "LocalHttpServer.hpp"
#include "TestSupport.hpp"
#include "core/Install.hpp"
#include "core/ProgressTracker.hpp"
#include "core/Update.hpp"
#include "distributor/distributor.h"
#include "distributor/distributor.hpp"
#include "foundation/Fs.hpp"
#include "foundation/Runtime.hpp"
#include "package/Metadata.hpp"
#include "package/Package.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <random>
#include <string>
#include <thread>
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

template <typename Pred>
bool wait_until(Pred&& pred, std::chrono::milliseconds timeout = std::chrono::milliseconds(5000)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return pred();
}

struct PauseFixture {
    TempDir tmp;
    test::Keys keys = make_keys("com.example.pauseresume");
    stdfs::path repo_dir = tmp / "repo";
    stdfs::path install_root = tmp / "installed";
    std::string entry_name = platform::current_os() == "windows" ? "app.exe" : "app";
    std::string payload_blob = make_incompressible(512u << 10, 4242);
    PackResult v1_pkg;
    PackResult v2_pkg;

    PauseFixture() {
        stdfs::create_directories(repo_dir / "packages");
        (void)fs::write_file_atomic(repo_dir / "1.root.json", keys.root_envelope);
        (void)fs::write_file_atomic(repo_dir / "root.json", keys.root_envelope);
        v1_pkg = make_version("1.0.0", "one", "small-v1");
        v2_pkg = make_version("1.1.0", "two", payload_blob);

        const auto v2_repo = repo_dir / "packages" / "pauseresume-1.1.0.distpkg";
        REQUIRE(fs::copy_file(v2_pkg.file, v2_repo, true));
        write_release_index();

        InstallOptions io;
        io.package = v1_pkg.file;
        io.install_root = install_root;
        io.root_metadata = keys.root_envelope;
        io.source_url = "http://127.0.0.1/";
        io.channel = "stable";
        io.launcher_name = "pause_app";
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
        po.app_id = "com.example.pauseresume";
        po.app_name = "Pause App";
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
        idx.app_id = "com.example.pauseresume";
        idx.channel = "stable";
        idx.version = 1;
        idx.expires = platform::unix_now() + 86400;
        Release r110;
        r110.version = *Version::parse("1.1.0");
        r110.notes = "Pause/Resume release";
        r110.artifacts.push_back(Artifact{std::string(platform::current_os()), std::string(platform::current_arch()),
                                          ArtifactKind::full, "", "packages/pauseresume-1.1.0.distpkg", v2_pkg.size,
                                          v2_pkg.sha256});
        idx.releases.push_back(std::move(r110));
        const std::string signed_idx =
            sign_envelope(payload_type_release, serialize_release_index(idx), {&keys.release});
        REQUIRE(fs::write_file_atomic(repo_dir / "release.stable.json", signed_idx));
    }

    std::uint64_t find_partial_size() const {
        std::error_code ec;
        const auto cache = install_root / "cache";
        if (!stdfs::is_directory(cache, ec)) return 0;
        for (const auto& entry : stdfs::directory_iterator(cache, ec)) {
            if (entry.is_regular_file(ec) && entry.path().extension() == ".partial") {
                const auto sz = entry.file_size(ec);
                if (!ec) return sz;
            }
        }
        return 0;
    }
};

}  // namespace

TEST_CASE("CancelToken supports pause, resume, idempotent calls, and cancel wakeup", "[pause_resume][unit]") {
    CancelToken tok;
    CHECK_FALSE(tok.cancelled());
    CHECK_FALSE(tok.paused());

    tok.pause();
    CHECK(tok.paused());
    tok.pause();  // idempotent
    CHECK(tok.paused());

    std::atomic<bool> entered{false};
    std::atomic<int> wake_result{-1};
    std::thread waiter([&] {
        entered.store(true);
        wake_result.store(tok.wait_while_paused() ? 1 : 0);
    });
    REQUIRE(wait_until([&] { return entered.load(); }));
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    CHECK(wake_result.load() == -1);  // still waiting while paused

    tok.resume();
    waiter.join();
    CHECK(wake_result.load() == 1);
    CHECK_FALSE(tok.paused());

    // Pause again and cancel -> must wake immediately and return false.
    tok.pause();
    CHECK(tok.paused());
    entered.store(false);
    wake_result.store(-1);
    std::thread waiter2([&] {
        entered.store(true);
        wake_result.store(tok.wait_while_paused() ? 1 : 0);
    });
    REQUIRE(wait_until([&] { return entered.load(); }));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    tok.cancel();
    waiter2.join();
    CHECK(wake_result.load() == 0);
    CHECK(tok.cancelled());
    CHECK_FALSE(tok.paused());

    // Pausing an already-cancelled token must remain a no-op.
    tok.pause();
    CHECK_FALSE(tok.paused());
}

TEST_CASE("ProgressTracker freezes elapsed time while paused and isolates post-resume wire speed",
          "[pause_resume][unit]") {
    using namespace std::chrono_literals;
    const auto t0 = ProgressTracker::Clock::now();
    std::vector<UpdateProgress> snaps;
    ProgressTracker tracker([&](const UpdateProgress& p) { snaps.push_back(p); }, 100ms, t0);

    const std::uint64_t total = 500u * 1024u;
    const std::uint64_t chunk = 10u * 1024u;
    // Transfer 100 KiB over 1000 ms (100 KiB/s).
    for (int i = 1; i <= 10; ++i) {
        const auto received = static_cast<std::uint64_t>(i) * chunk;
        tracker.on_transfer(net::TransferEvent{received, total, 0, chunk, i == 1, false}, t0 + i * 100ms);
    }
    REQUIRE_FALSE(snaps.empty());
    CHECK(snaps.back().elapsed_ms == 1000);
    CHECK(snaps.back().bytes_per_second > 80000.0);

    // Pause at t0 + 1000ms.
    tracker.pause(100u * 1024u, total, t0 + 1000ms);
    const auto paused_snap = snaps.back();
    CHECK(paused_snap.stage == ProgressStage::paused);
    CHECK(paused_snap.received_bytes == 100u * 1024u);
    CHECK(paused_snap.total_bytes == total);
    CHECK(paused_snap.bytes_per_second == 0.0);
    CHECK(paused_snap.remaining_seconds < 0.0);
    CHECK(paused_snap.elapsed_ms == 1000);

    // Stay paused for a full 10 seconds, then resume at t0 + 11000ms.
    tracker.resume(t0 + 11000ms);

    // First reset event after resume carries resumed_bytes = 100 KiB, newly_received = 0.
    tracker.on_transfer(net::TransferEvent{100u * 1024u, total, 100u * 1024u, 0, true, false}, t0 + 11000ms);
    CHECK(snaps.back().stage == ProgressStage::downloading);
    CHECK(snaps.back().elapsed_ms == 1000);
    CHECK(snaps.back().resumed_bytes == 100u * 1024u);
    CHECK(snaps.back().bytes_per_second == 0.0);

    // Transfer 200 KiB of new wire data over 1000 ms (200 KiB/s).
    const std::uint64_t post_chunk = 20u * 1024u;
    for (int i = 1; i <= 10; ++i) {
        const auto received = 100u * 1024u + static_cast<std::uint64_t>(i) * post_chunk;
        tracker.on_transfer(net::TransferEvent{received, total, 100u * 1024u, post_chunk, false, false},
                            t0 + 11000ms + i * 100ms);
    }
    const auto after = snaps.back();
    CHECK(after.stage == ProgressStage::downloading);
    CHECK(after.received_bytes == 300u * 1024u);
    CHECK(after.resumed_bytes == 100u * 1024u);
    // Elapsed excludes the 10-second pause: 1000ms before + 1000ms after = 2000ms.
    CHECK(after.elapsed_ms == 2000);
    // Speed reflects ONLY the 200 KiB/s post-resume wire transfer, NOT the 100 KiB already on disk.
    CHECK(after.bytes_per_second == Catch::Approx(200.0 * 1024.0).margin(25.0 * 1024.0));
    // Remaining 200 KiB at ~200 KiB/s -> ~1.0 s ETA.
    CHECK(after.remaining_seconds == Catch::Approx(1.0).margin(0.25));
}

TEST_CASE("Multi-cycle Range (206) pause/resume releases TCP socket, preserves .partial, and stages cleanly",
          "[pause_resume][e2e][abi]") {
    PauseFixture fx;
    LocalHttpServer server(fx.repo_dir);
    server.set_chunk_size(4096);
    server.throttle_bytes_per_second(200u * 1024u);  // ~2.6 s for 512 KiB

    std::mutex ev_mu;
    std::vector<distributor::sdk::UpdateEvent> events;
    distributor::sdk::Options sopt;
    sopt.install_root = fs::to_utf8(fx.install_root);
    sopt.source_url = server.base_url();
    sopt.allow_insecure_http = true;
    sopt.on_event = [&](const distributor::sdk::UpdateEvent& e) {
        const std::scoped_lock lk(ev_mu);
        events.push_back(e);
    };
    auto [updater, open_err] = distributor::sdk::Updater::open(sopt);
    REQUIRE_FALSE(open_err);

    auto [upd, chk_err] = updater->check();
    REQUIRE_FALSE(chk_err);
    REQUIRE(upd.available);

    std::mutex prog_mu;
    std::vector<distributor::sdk::DownloadProgress> snaps;
    std::atomic<std::uint64_t> latest_received{0};
    std::atomic<int> paused_count{0};
    std::atomic<bool> completed_cb{false};

    auto [op, start_err] = updater->start_download(
        [&](const distributor::sdk::DownloadProgress& p) {
            const std::scoped_lock lk(prog_mu);
            snaps.push_back(p);
            if (p.stage == distributor::sdk::ProgressStage::downloading) {
                latest_received.store(p.received_bytes);
            } else if (p.stage == distributor::sdk::ProgressStage::paused) {
                paused_count.fetch_add(1);
            }
        },
        [&](distributor::sdk::Error) { completed_cb.store(true); });
    REQUIRE_FALSE(start_err);

    // Cycle 1: pause after >= 64 KiB downloaded.
    REQUIRE(wait_until([&] { return latest_received.load() >= (64u << 10); }));
    REQUIRE_FALSE(op.pause());
    REQUIRE(wait_until([&] { return paused_count.load() >= 1; }));
    CHECK(op.is_paused());

    // Prove the server connection actually closed while paused (no idle socket held).
    REQUIRE(wait_until([&] { return server.active_connections() == 0; }));
    const std::uint64_t partial_1 = fx.find_partial_size();
    CHECK(partial_1 >= (64u << 10));
    CHECK(partial_1 < fx.v2_pkg.size);

    {
        const std::scoped_lock lk(prog_mu);
        auto it = std::ranges::find_if(snaps, [](const auto& s) {
            return s.stage == distributor::sdk::ProgressStage::paused;
        });
        REQUIRE(it != snaps.end());
        CHECK(it->bytes_per_second == 0.0);
        CHECK(it->remaining_seconds < 0.0);
        CHECK(it->received_bytes == partial_1);
    }

    // Idle while paused: no bytes should arrive and no active connection should exist.
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    CHECK(fx.find_partial_size() == partial_1);
    CHECK(server.active_connections() == 0);

    // Resume cycle 1.
    REQUIRE_FALSE(op.resume());
    CHECK_FALSE(op.is_paused());

    // Cycle 2: pause again after another >= 64 KiB downloaded.
    REQUIRE(wait_until([&] { return latest_received.load() >= partial_1 + (64u << 10); }));
    REQUIRE_FALSE(op.pause());
    REQUIRE(wait_until([&] { return paused_count.load() >= 2; }));
    CHECK(op.is_paused());
    REQUIRE(wait_until([&] { return server.active_connections() == 0; }));
    const std::uint64_t partial_2 = fx.find_partial_size();
    CHECK(partial_2 > partial_1);
    CHECK(partial_2 < fx.v2_pkg.size);

    // Resume cycle 2 and let download + verification + staging complete.
    REQUIRE_FALSE(op.resume());
    auto wait_err = op.wait();
    REQUIRE_FALSE(wait_err);
    CHECK_FALSE(op.is_paused());
    REQUIRE(wait_until([&] { return completed_cb.load(); }));

    // Verify Range requests matched paused offsets.
    CHECK(server.range_request_count() >= 2);
    const auto offsets = server.range_offsets();
    REQUIRE(offsets.size() >= 2);
    CHECK(offsets[0] == partial_1);
    CHECK(offsets[1] == partial_2);

    // Verify final progress reached completed.
    {
        const std::scoped_lock lk(prog_mu);
        REQUIRE_FALSE(snaps.empty());
        CHECK(snaps.back().stage == distributor::sdk::ProgressStage::completed);
        CHECK(snaps.back().received_bytes == fx.v2_pkg.size);
    }

    // Verify structured events emitted 2x download_paused + 2x download_resumed + stage_completed.
    {
        const std::scoped_lock lk(ev_mu);
        const auto num_paused = std::ranges::count_if(events, [](const auto& e) {
            return e.type == distributor::sdk::EventType::download_paused;
        });
        const auto num_resumed = std::ranges::count_if(events, [](const auto& e) {
            return e.type == distributor::sdk::EventType::download_resumed;
        });
        CHECK(num_paused == 2);
        CHECK(num_resumed == 2);
        CHECK(std::ranges::any_of(events, [](const auto& e) {
            return e.type == distributor::sdk::EventType::stage_completed;
        }));
    }

    auto [info, info_err] = updater->info();
    REQUIRE_FALSE(info_err);
    CHECK(info.pending_version == "1.1.0");
}

TEST_CASE("Pause/resume recovers cleanly when server ignores Range and returns 200 OK",
          "[pause_resume][e2e]") {
    PauseFixture fx;
    LocalHttpServer server(fx.repo_dir);
    server.ignore_range(true);
    server.set_chunk_size(4096);
    server.throttle_bytes_per_second(240u * 1024u);

    distributor::sdk::Options sopt;
    sopt.install_root = fs::to_utf8(fx.install_root);
    sopt.source_url = server.base_url();
    sopt.allow_insecure_http = true;
    auto [updater, open_err] = distributor::sdk::Updater::open(sopt);
    REQUIRE_FALSE(open_err);

    auto [upd, chk_err] = updater->check();
    REQUIRE_FALSE(chk_err);
    REQUIRE(upd.available);

    std::atomic<std::uint64_t> latest_received{0};
    std::atomic<bool> saw_paused{false};
    auto [op, start_err] = updater->start_download([&](const distributor::sdk::DownloadProgress& p) {
        if (p.stage == distributor::sdk::ProgressStage::downloading) {
            latest_received.store(p.received_bytes);
        } else if (p.stage == distributor::sdk::ProgressStage::paused) {
            saw_paused.store(true);
        }
    });
    REQUIRE_FALSE(start_err);

    REQUIRE(wait_until([&] { return latest_received.load() >= (64u << 10); }));
    REQUIRE_FALSE(op.pause());
    REQUIRE(wait_until([&] { return saw_paused.load(); }));
    REQUIRE(wait_until([&] { return server.active_connections() == 0; }));

    // Resume: client sends Range, server ignores it and replies 200 OK -> clean reset & finish.
    REQUIRE_FALSE(op.resume());
    REQUIRE_FALSE(op.wait());
    CHECK(server.range_request_count() >= 1);

    auto [info, info_err] = updater->info();
    REQUIRE_FALSE(info_err);
    CHECK(info.pending_version == "1.1.0");
}

TEST_CASE("Cancel while paused, destroy while paused, and C ABI pause/resume error contracts",
          "[pause_resume][abi]") {
    PauseFixture fx;
    LocalHttpServer server(fx.repo_dir);
    server.set_chunk_size(4096);
    server.throttle_bytes_per_second(180u * 1024u);

    // 1. C ABI NULL checks
    CHECK(distributor_operation_pause(nullptr) == DISTRIBUTOR_E_INVALID_ARGUMENT);
    CHECK(distributor_operation_resume(nullptr) == DISTRIBUTOR_E_INVALID_ARGUMENT);
    CHECK(distributor_operation_is_paused(nullptr) == 0);

    const std::string root_utf8 = fs::to_utf8(fx.install_root);
    const std::string url = server.base_url();
    distributor_context_options copts;
    distributor_context_options_init(&copts);
    copts.install_root = root_utf8.c_str();
    copts.source_url = url.c_str();
    copts.allow_insecure_http = 1;
    distributor_context* ctx = nullptr;
    REQUIRE(distributor_context_create(&copts, &ctx) == DISTRIBUTOR_OK);

    // 2. Non-pausable check_async op returns DISTRIBUTOR_E_UNSUPPORTED.
    distributor_operation* chk_op = nullptr;
    REQUIRE(distributor_check_async(ctx, nullptr, nullptr, &chk_op) == DISTRIBUTOR_OK);
    CHECK(distributor_operation_pause(chk_op) == DISTRIBUTOR_E_UNSUPPORTED);
    CHECK(distributor_operation_resume(chk_op) == DISTRIBUTOR_E_UNSUPPORTED);
    CHECK(distributor_operation_is_paused(chk_op) == 0);
    REQUIRE(distributor_operation_wait(chk_op) == DISTRIBUTOR_OK);
    distributor_operation_destroy(chk_op);

    // 3. Cancel while paused wakes immediately, returns CANCELLED, preserves .partial.
    struct CbState {
        std::atomic<std::uint64_t> received{0};
        std::atomic<bool> saw_paused{false};
    } cb_state;
    auto on_prog = [](void* user, const distributor_progress_info* p) {
        auto* s = static_cast<CbState*>(user);
        if (p->stage == DISTRIBUTOR_PROGRESS_STAGE_DOWNLOADING) {
            s->received.store(p->received_bytes);
        } else if (p->stage == DISTRIBUTOR_PROGRESS_STAGE_PAUSED) {
            s->saw_paused.store(true);
        }
    };
    distributor_operation* dl_op = nullptr;
    REQUIRE(distributor_download_async_ex(ctx, on_prog, nullptr, &cb_state, &dl_op) == DISTRIBUTOR_OK);
    REQUIRE(wait_until([&] { return cb_state.received.load() >= (48u << 10); }));
    REQUIRE(distributor_operation_pause(dl_op) == DISTRIBUTOR_OK);
    REQUIRE(wait_until([&] { return cb_state.saw_paused.load(); }));
    CHECK(distributor_operation_is_paused(dl_op) == 1);

    const auto cancel_t0 = std::chrono::steady_clock::now();
    distributor_operation_cancel(dl_op);
    CHECK(distributor_operation_wait(dl_op) == DISTRIBUTOR_E_CANCELLED);
    const auto cancel_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - cancel_t0)
                               .count();
    CHECK(cancel_ms < 1000);
    CHECK(distributor_operation_is_paused(dl_op) == 0);
    // Completed/cancelled operation must reject pause/resume with DISTRIBUTOR_E_STATE.
    CHECK(distributor_operation_pause(dl_op) == DISTRIBUTOR_E_STATE);
    CHECK(distributor_operation_resume(dl_op) == DISTRIBUTOR_E_STATE);
    distributor_operation_destroy(dl_op);

    // .partial must be preserved on disk for future resume.
    const std::uint64_t preserved = fx.find_partial_size();
    CHECK(preserved >= (48u << 10));

    // Verify download_cancelled event was emitted.
    bool saw_cancelled_event = false;
    distributor_event ev;
    distributor_event_init(&ev);
    while (distributor_pop_event(ctx, &ev) != 0) {
        if (ev.type == DISTRIBUTOR_EVENT_DOWNLOAD_CANCELLED) saw_cancelled_event = true;
        distributor_event_free(&ev);
        distributor_event_init(&ev);
    }
    CHECK(saw_cancelled_event);

    // 4. Destroying operation and context while paused must NOT deadlock.
    CbState cb_state2;
    distributor_operation* dl_op2 = nullptr;
    REQUIRE(distributor_download_async_ex(ctx, on_prog, nullptr, &cb_state2, &dl_op2) == DISTRIBUTOR_OK);
    REQUIRE(wait_until([&] { return cb_state2.received.load() >= preserved + (32u << 10); }));
    REQUIRE(distributor_operation_pause(dl_op2) == DISTRIBUTOR_OK);
    REQUIRE(wait_until([&] { return cb_state2.saw_paused.load(); }));

    const auto destroy_t0 = std::chrono::steady_clock::now();
    distributor_operation_destroy(dl_op2);
    distributor_context_destroy(ctx);
    const auto destroy_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - destroy_t0)
                                .count();
    CHECK(destroy_ms < 1500);
}
