// SPDX-License-Identifier: MIT
// Comprehensive unit + loopback HTTP + C ABI progress lifecycle tests:
//  - ProgressTracker deterministic speed, ETA, resume exclusion, Range reset,
//    stall decay, unknown total, and 100 ms throttling
//  - Real loopback HTTP Range resume, Range-ignored (200), unknown Content-Length,
//    header-discovered Content-Length (WinHTTP & libcurl parity), delta success,
//    delta download/checksum fallback, delta apply fallback, retry after 503/drop,
//    cancellation (never completed), checksum failure (never completed), and
//    high-chunk throttling via C ABI async progress queue.
#include "LocalHttpServer.hpp"
#include "TestSupport.hpp"
#include "core/Install.hpp"
#include "core/ProgressTracker.hpp"
#include "core/Update.hpp"
#include "distributor/distributor.h"
#include "distributor/distributor.hpp"
#include "foundation/Fs.hpp"
#include "package/Delta.hpp"
#include "package/Metadata.hpp"
#include "package/Package.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <format>
#include <mutex>
#include <random>
#include <string>
#include <vector>

using namespace distributor;
using namespace distributor::core;
using namespace distributor::package;
using namespace distributor::test;
using Catch::Approx;

namespace {

std::string make_incompressible(std::size_t size, std::uint32_t seed) {
    std::mt19937 rng(seed);
    std::string out(size, '\0');
    for (std::size_t i = 0; i < size; ++i) out[i] = static_cast<char>(rng() & 0xffu);
    return out;
}

struct ProgressFixture {
    TempDir tmp;
    test::Keys keys = make_keys("com.example.progress");
    stdfs::path repo_dir = tmp / "repo";
    stdfs::path install_root = tmp / "installed";
    std::string entry_name = platform::current_os() == "windows" ? "app.exe" : "app";
    std::string shared_blob = make_incompressible(512u << 10, 42);  // 512 KiB incompressible

    ProgressFixture() {
        stdfs::create_directories(repo_dir / "packages");
        (void)fs::write_file_atomic(repo_dir / "1.root.json", keys.root_envelope);
        (void)fs::write_file_atomic(repo_dir / "root.json", keys.root_envelope);
        const auto v1 = make_version("1.0.0", "one", shared_blob);
        InstallOptions io;
        io.package = v1.file;
        io.install_root = install_root;
        io.root_metadata = keys.root_envelope;
        io.source_url = "http://127.0.0.1/";
        io.channel = "stable";
        io.launcher_name = "progress_app";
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
        po.app_id = "com.example.progress";
        po.app_name = "Progress App";
        po.version = *Version::parse(ver);
        po.os = std::string(platform::current_os());
        po.arch = std::string(platform::current_arch());
        po.entry = entry_name;
        po.zstd.level = 1;
        return *create_package(po, keys.release, CancelToken{});
    }

    std::pair<PackResult, DeltaResult> make_v2_and_delta(const std::string& ver = "1.1.0",
                                                         std::size_t extra_bytes = 0) {
        std::string payload = shared_blob;
        if (extra_bytes > 0) payload += make_incompressible(extra_bytes, 99);
        const auto v1_pkg = tmp / "pkg-1.0.0.distpkg";
        auto v2 = make_version(ver, "two", payload);
        const auto v2_repo = repo_dir / "packages" / ("progress-" + ver + ".distpkg");
        REQUIRE(fs::copy_file(v2.file, v2_repo, true));
        const auto delta_repo = repo_dir / "packages" / ("progress-1.0.0-to-" + ver + ".distdelta");
        DeltaOptions dop;
        dop.from_package = v1_pkg;
        dop.to_package = v2.file;
        dop.output_file = delta_repo;
        dop.root = keys.meta;
        dop.zstd.level = 1;
        auto delta = *create_delta(dop, keys.release, CancelToken{});
        return std::make_pair(std::move(v2), std::move(delta));
    }

    stdfs::path full_partial_path(const std::string& ver = "1.1.0") const {
        return Layout{install_root}.cache_dir() /
               fs::from_utf8(std::format("com.example.progress-{}-{}-{}-full.distpkg.partial", ver,
                                         platform::current_os(), platform::current_arch()));
    }

    static bool has_stage(const std::vector<distributor::sdk::DownloadProgress>& evs,
                          distributor::sdk::ProgressStage s) {
        return std::any_of(evs.begin(), evs.end(), [s](const auto& e) { return e.stage == s; });
    }
};

}  // namespace

// ===========================================================================
// 1. Deterministic ProgressTracker unit tests (monotonic clock)
// ===========================================================================

TEST_CASE("ProgressTracker computes accurate smoothed speed, ETA, and excludes resumed bytes", "[progress][unit]") {
    using Clock = ProgressTracker::Clock;
    using Ms = std::chrono::milliseconds;
    const auto t0 = Clock::now();
    std::vector<UpdateProgress> events;
    ProgressTracker tracker([&](const UpdateProgress& p) { events.push_back(p); }, Ms(100), t0);
    tracker.set_using_delta(false);

    // 10 MiB already on disk (resumed), 20 MiB total, wire streaming at 2 MiB/s (32 KiB every 16 ms).
    const std::uint64_t kResumed = 10u << 20;
    const std::uint64_t kTotal = 20u << 20;
    const std::uint64_t kChunk = 32u << 10;  // 32 KiB
    const double kExpectedRate = static_cast<double>(kChunk) / 0.016;  // 2,048,000 B/s

    tracker.on_transfer(net::TransferEvent{kResumed, kTotal, kResumed, 0, true, false}, t0);
    REQUIRE(events.size() == 1);
    CHECK(events[0].stage == ProgressStage::downloading);
    CHECK(events[0].received_bytes == kResumed);
    CHECK(events[0].resumed_bytes == kResumed);
    CHECK(events[0].bytes_per_second == 0.0);
    CHECK(events[0].remaining_seconds < 0.0);  // insufficient samples

    // Stream 100 chunks (1.6 seconds, 3.2 MiB newly transferred over wire).
    std::uint64_t received = kResumed;
    for (int i = 1; i <= 100; ++i) {
        received += kChunk;
        tracker.on_transfer(net::TransferEvent{received, kTotal, kResumed, kChunk, false, false},
                            t0 + Ms(i * 16));
    }

    // Throttled to ~100ms intervals over 1.6s: far fewer than 100 raw chunks.
    CHECK(events.size() >= 12);
    CHECK(events.size() <= 20);

    // First chunk (< 100ms) had no speed; final emitted event has accurate rate & ETA,
    // strictly excluding the 10 MiB resumed bytes (last intermediate chunk may be
    // throttled within the trailing < 100 ms window).
    const auto& last = events.back();
    CHECK(last.resumed_bytes == kResumed);
    CHECK(last.received_bytes <= received);
    CHECK(received - last.received_bytes < 7 * kChunk);
    CHECK(last.elapsed_ms >= 1500);
    CHECK(last.bytes_per_second == Approx(kExpectedRate).margin(kExpectedRate * 0.03));
    const double expected_eta = static_cast<double>(kTotal - last.received_bytes) / kExpectedRate;
    REQUIRE(last.remaining_seconds >= 0.0);
    CHECK(last.remaining_seconds == Approx(expected_eta).margin(0.25));
}

TEST_CASE("ProgressTracker handles Range-ignore reset, stall decay to zero, unknown total, and stage transitions",
          "[progress][unit]") {
    using Clock = ProgressTracker::Clock;
    using Ms = std::chrono::milliseconds;
    const auto t0 = Clock::now();
    std::vector<UpdateProgress> events;
    ProgressTracker tracker([&](const UpdateProgress& p) { events.push_back(p); }, Ms(100), t0);

    // Start with unknown total (0), resumed 4 MiB.
    tracker.on_transfer(net::TransferEvent{4u << 20, 0, 4u << 20, 0, true, false}, t0);
    CHECK(events.back().total_bytes == 0);
    CHECK(events.back().remaining_seconds < 0.0);

    // Server ignores Range and resets to 0 with unknown total — must emit immediately even within < 100 ms.
    tracker.on_transfer(net::TransferEvent{0, 0, 0, 0, true, false}, t0 + Ms(20));
    REQUIRE(events.size() == 2);
    CHECK(events.back().resumed_bytes == 0);
    CHECK(events.back().received_bytes == 0);
    CHECK(events.back().bytes_per_second == 0.0);
    CHECK(events.back().remaining_seconds < 0.0);

    // Receive chunks at 1 MiB/s with unknown total -> speed computes, ETA stays unavailable (< 0).
    std::uint64_t got = 0;
    for (int i = 1; i <= 25; ++i) {
        got += 20u << 10;  // 20 KiB / 20ms = 1 MiB/s
        tracker.on_transfer(net::TransferEvent{got, 0, 0, 20u << 10, false, false}, t0 + Ms(20 + i * 20));
    }
    CHECK(events.back().total_bytes == 0);
    CHECK(events.back().bytes_per_second == Approx(1024.0 * 1024.0).margin(64.0 * 1024.0));
    CHECK(events.back().remaining_seconds < 0.0);

    // Stall for 2.1 seconds with heartbeat (newly_received = 0) -> speed decays to 0, ETA unavailable.
    tracker.on_transfer(net::TransferEvent{got, 0, 0, 0, false, false}, t0 + Ms(2700));
    CHECK(events.back().bytes_per_second == 0.0);
    CHECK(events.back().remaining_seconds < 0.0);

    // Rapid stage transitions within 1 ms must NEVER be dropped by 100 ms throttle.
    const std::size_t before_stages = events.size();
    tracker.begin_stage(ProgressStage::verifying, true, 1000, t0 + Ms(2701));
    tracker.begin_stage(ProgressStage::applying_delta, true, 2000, t0 + Ms(2702));
    tracker.begin_stage(ProgressStage::falling_back_to_full, false, 5000, t0 + Ms(2703));
    tracker.begin_stage(ProgressStage::extracting, false, 5000, t0 + Ms(2704));
    tracker.complete(false, 5000, t0 + Ms(2705));
    REQUIRE(events.size() == before_stages + 5);
    CHECK(events[before_stages + 0].stage == ProgressStage::verifying);
    CHECK(events[before_stages + 1].stage == ProgressStage::applying_delta);
    CHECK(events[before_stages + 2].stage == ProgressStage::falling_back_to_full);
    CHECK(events[before_stages + 2].using_delta == false);
    CHECK(events[before_stages + 3].stage == ProgressStage::extracting);
    CHECK(events[before_stages + 4].stage == ProgressStage::completed);
    CHECK(events[before_stages + 4].received_bytes == 5000);
    CHECK(events[before_stages + 4].total_bytes == 5000);
}

// ===========================================================================
// 2. Real loopback HTTP + Core + C ABI end-to-end progress tests
// ===========================================================================

TEST_CASE("HTTP Range resume excludes resumed bytes from speed and completes full stage lifecycle",
          "[progress][http][resume]") {
    ProgressFixture fx;
    const auto [v2, delta] = fx.make_v2_and_delta("1.1.0");
    (void)delta;

    // Pre-populate 50% of the full .distpkg into the cache .partial file.
    const auto full_repo = fx.repo_dir / "packages" / "progress-1.1.0.distpkg";
    const std::uint64_t half = v2.size / 2;
    const auto full_bytes = *fs::read_file(full_repo, v2.size + 1024);
    stdfs::create_directories(Layout{fx.install_root}.cache_dir());
    REQUIRE(fs::write_file_atomic(fx.full_partial_path("1.1.0"),
                                  std::string_view(full_bytes.data(), static_cast<std::size_t>(half))));

    LocalHttpServer server(fx.repo_dir);
    server.set_chunk_size(16384);
    server.throttle_bytes_per_second(384u << 10);  // 384 KiB/s -> remaining ~256 KiB takes ~0.67s

    distributor::sdk::Options opts;
    opts.install_root = fs::to_utf8(fx.install_root);
    auto [updater, oerr] = distributor::sdk::Updater::open(opts);
    REQUIRE_FALSE(oerr);

    distributor::sdk::RemoteRelease rel;
    rel.version = "1.1.0";
    rel.download_url = server.base_url() + "packages/progress-1.1.0.distpkg";
    rel.sha256 = v2.sha256;
    rel.download_size = v2.size;
    auto [upd, eerr] = updater->evaluate_update(rel);
    REQUIRE_FALSE(eerr);
    REQUIRE(upd.available);
    CHECK_FALSE(upd.using_delta);

    std::vector<distributor::sdk::DownloadProgress> events;
    auto derr = updater->download_ex([&](const distributor::sdk::DownloadProgress& p) { events.push_back(p); });
    REQUIRE_FALSE(derr);
    REQUIRE(server.range_request_count() >= 1);
    REQUIRE_FALSE(events.empty());

    CHECK(ProgressFixture::has_stage(events, distributor::sdk::ProgressStage::downloading));
    CHECK(ProgressFixture::has_stage(events, distributor::sdk::ProgressStage::verifying));
    CHECK(ProgressFixture::has_stage(events, distributor::sdk::ProgressStage::extracting));
    CHECK(events.back().stage == distributor::sdk::ProgressStage::completed);
    CHECK(events.back().received_bytes == v2.size);
    CHECK(events.back().total_bytes == v2.size);
    CHECK_FALSE(events.back().using_delta);

    // Every downloading event reports resumed_bytes == half and realistic wire rate (not 2x inflated!).
    double max_bps = 0.0;
    bool saw_eta = false;
    for (const auto& e : events) {
        if (e.stage == distributor::sdk::ProgressStage::downloading) {
            CHECK(e.resumed_bytes == half);
            CHECK(e.received_bytes >= half);
            CHECK(e.total_bytes == v2.size);
            if (e.bytes_per_second > max_bps) max_bps = e.bytes_per_second;
            if (e.remaining_seconds && *e.remaining_seconds > 0.0) saw_eta = true;
        }
    }
    CHECK(max_bps > 150000.0);
    CHECK(max_bps < 600000.0);  // must NOT be inflated by the 256 KiB pre-existing resumed bytes
    CHECK(saw_eta);
}

TEST_CASE("Server ignoring Range (200 OK) resets resumedBytes to zero and succeeds", "[progress][http][no-range]") {
    ProgressFixture fx;
    const auto [v2, delta] = fx.make_v2_and_delta("1.1.0");
    (void)delta;

    const auto full_repo = fx.repo_dir / "packages" / "progress-1.1.0.distpkg";
    const auto full_bytes = *fs::read_file(full_repo, v2.size + 1024);
    const std::uint64_t half = v2.size / 2;
    stdfs::create_directories(Layout{fx.install_root}.cache_dir());
    REQUIRE(fs::write_file_atomic(fx.full_partial_path("1.1.0"),
                                  std::string_view(full_bytes.data(), static_cast<std::size_t>(half))));

    LocalHttpServer server(fx.repo_dir);
    server.ignore_range(true);  // Always replies 200 OK with full body

    distributor::sdk::Options opts;
    opts.install_root = fs::to_utf8(fx.install_root);
    auto [updater, oerr] = distributor::sdk::Updater::open(opts);
    REQUIRE_FALSE(oerr);

    distributor::sdk::RemoteRelease rel;
    rel.version = "1.1.0";
    rel.download_url = server.base_url() + "packages/progress-1.1.0.distpkg";
    rel.sha256 = v2.sha256;
    rel.download_size = 0;  // also verify Content-Length discovery on 200 OK!
    auto [upd, eerr] = updater->evaluate_update(rel);
    REQUIRE_FALSE(eerr);

    std::vector<distributor::sdk::DownloadProgress> events;
    auto derr = updater->download_ex([&](const distributor::sdk::DownloadProgress& p) { events.push_back(p); });
    REQUIRE_FALSE(derr);
    CHECK(server.range_request_count() >= 1);

    // Initially resumed_bytes == half, then resets to 0 once 200 OK arrives, and discovers Content-Length == v2.size.
    bool saw_initial_resumed = false;
    bool saw_reset_to_zero = false;
    bool discovered_total_in_download = false;
    for (const auto& e : events) {
        if (e.stage == distributor::sdk::ProgressStage::downloading) {
            if (e.resumed_bytes == half) saw_initial_resumed = true;
            if (saw_initial_resumed && e.resumed_bytes == 0) saw_reset_to_zero = true;
            if (e.total_bytes == v2.size) discovered_total_in_download = true;
        }
    }
    CHECK(saw_initial_resumed);
    CHECK(saw_reset_to_zero);
    CHECK(discovered_total_in_download);
    CHECK(events.back().stage == distributor::sdk::ProgressStage::completed);
    CHECK(events.back().resumed_bytes == 0);
}

TEST_CASE("Header Content-Length is discovered when download_size is 0, and omitted Content-Length stays indeterminate",
          "[progress][http][content-length]") {
    ProgressFixture fx;
    const auto [v2, delta] = fx.make_v2_and_delta("1.1.0");
    (void)delta;

    // Case A: download_size == 0, server sends Content-Length -> discovered on BOTH libcurl and WinHTTP.
    {
        LocalHttpServer server(fx.repo_dir);
        distributor::sdk::Options opts;
        opts.install_root = fs::to_utf8(fx.install_root);
        auto [updater, oerr] = distributor::sdk::Updater::open(opts);
        REQUIRE_FALSE(oerr);

        distributor::sdk::RemoteRelease rel;
        rel.version = "1.1.0";
        rel.download_url = server.base_url() + "packages/progress-1.1.0.distpkg";
        rel.sha256 = v2.sha256;
        rel.download_size = 0;  // intentionally unknown in metadata
        REQUIRE_FALSE(updater->evaluate_update(rel).second);

        std::vector<distributor::sdk::DownloadProgress> events;
        REQUIRE_FALSE(updater->download_ex([&](const auto& p) { events.push_back(p); }));
        bool saw_known_total = false;
        for (const auto& e : events) {
            if (e.stage == distributor::sdk::ProgressStage::downloading && e.total_bytes == v2.size) {
                saw_known_total = true;
            }
        }
        CHECK(saw_known_total);
        CHECK(events.back().stage == distributor::sdk::ProgressStage::completed);
    }

    // Case B: download_size == 0 AND server omits Content-Length -> total_bytes == 0, ETA unavailable, speed > 0.
    {
        ProgressFixture fx2;
        const auto [v2b, deltab] = fx2.make_v2_and_delta("1.1.0");
        (void)deltab;
        LocalHttpServer server(fx2.repo_dir);
        server.omit_content_length(true);
        server.set_chunk_size(16384);
        server.throttle_bytes_per_second(768u << 10);  // ~0.65s for ~512 KiB

        distributor::sdk::Options opts;
        opts.install_root = fs::to_utf8(fx2.install_root);
        auto [updater, oerr] = distributor::sdk::Updater::open(opts);
        REQUIRE_FALSE(oerr);

        distributor::sdk::RemoteRelease rel;
        rel.version = "1.1.0";
        rel.download_url = server.base_url() + "packages/progress-1.1.0.distpkg";
        rel.sha256 = v2b.sha256;
        rel.download_size = 0;
        REQUIRE_FALSE(updater->evaluate_update(rel).second);

        std::vector<distributor::sdk::DownloadProgress> events;
        REQUIRE_FALSE(updater->download_ex([&](const auto& p) { events.push_back(p); }));

        bool saw_speed = false;
        bool saw_verifying_total = false;
        for (const auto& e : events) {
            if (e.stage == distributor::sdk::ProgressStage::downloading) {
                CHECK(e.total_bytes == 0);
                CHECK_FALSE(e.remaining_seconds.has_value());
                if (e.bytes_per_second > 100000.0) saw_speed = true;
            }
            if (e.stage == distributor::sdk::ProgressStage::verifying && e.total_bytes == v2b.size) {
                saw_verifying_total = true;
            }
        }
        CHECK(saw_speed);
        CHECK(saw_verifying_total);
        CHECK(events.back().stage == distributor::sdk::ProgressStage::completed);
        CHECK(events.back().total_bytes == v2b.size);
    }
}

TEST_CASE("Delta success reports applyingDelta, and delta checksum/apply failures emit fallingBackToFull",
          "[progress][delta][fallback]") {
    // A: Delta succeeds cleanly.
    {
        ProgressFixture fx;
        const auto [v2, delta] = fx.make_v2_and_delta("1.1.0");
        LocalHttpServer server(fx.repo_dir);

        distributor::sdk::Options opts;
        opts.install_root = fs::to_utf8(fx.install_root);
        auto [updater, oerr] = distributor::sdk::Updater::open(opts);
        REQUIRE_FALSE(oerr);

        distributor::sdk::RemoteRelease rel;
        rel.version = "1.1.0";
        rel.download_url = server.base_url() + "packages/progress-1.1.0.distpkg";
        rel.sha256 = v2.sha256;
        rel.download_size = v2.size;
        rel.delta_url = server.base_url() + "packages/progress-1.0.0-to-1.1.0.distdelta";
        rel.delta_sha256 = delta.sha256;
        rel.delta_size = delta.size;
        rel.delta_from_version = "1.0.0";
        auto [upd, eerr] = updater->evaluate_update(rel);
        REQUIRE_FALSE(eerr);
        REQUIRE(upd.using_delta);

        std::vector<distributor::sdk::DownloadProgress> events;
        REQUIRE_FALSE(updater->download_ex([&](const auto& p) { events.push_back(p); }));
        CHECK(ProgressFixture::has_stage(events, distributor::sdk::ProgressStage::downloading));
        CHECK(ProgressFixture::has_stage(events, distributor::sdk::ProgressStage::verifying));
        CHECK(ProgressFixture::has_stage(events, distributor::sdk::ProgressStage::applying_delta));
        CHECK_FALSE(ProgressFixture::has_stage(events, distributor::sdk::ProgressStage::falling_back_to_full));
        CHECK_FALSE(ProgressFixture::has_stage(events, distributor::sdk::ProgressStage::extracting));
        CHECK(events.back().stage == distributor::sdk::ProgressStage::completed);
        for (const auto& e : events) CHECK(e.using_delta);
    }

    // B: Delta checksum mismatch -> fallingBackToFull -> full download/verify/extract -> completed (using_delta == false).
    {
        ProgressFixture fx;
        const auto [v2, delta] = fx.make_v2_and_delta("1.1.0");
        // Corrupt the delta file served on disk while keeping expected delta.sha256.
        const auto delta_path = fx.repo_dir / "packages" / "progress-1.0.0-to-1.1.0.distdelta";
        auto bytes = *fs::read_file(delta_path, delta.size + 1024);
        REQUIRE_FALSE(bytes.empty());
        bytes[bytes.size() / 2] = static_cast<char>(bytes[bytes.size() / 2] ^ 0xff);
        REQUIRE(fs::write_file_atomic(delta_path, bytes));

        LocalHttpServer server(fx.repo_dir);
        distributor::sdk::Options opts;
        opts.install_root = fs::to_utf8(fx.install_root);
        auto [updater, oerr] = distributor::sdk::Updater::open(opts);
        REQUIRE_FALSE(oerr);

        distributor::sdk::RemoteRelease rel;
        rel.version = "1.1.0";
        rel.download_url = server.base_url() + "packages/progress-1.1.0.distpkg";
        rel.sha256 = v2.sha256;
        rel.download_size = v2.size;
        rel.delta_url = server.base_url() + "packages/progress-1.0.0-to-1.1.0.distdelta";
        rel.delta_sha256 = delta.sha256;
        rel.delta_size = delta.size;
        rel.delta_from_version = "1.0.0";
        REQUIRE_FALSE(updater->evaluate_update(rel).second);

        std::vector<distributor::sdk::DownloadProgress> events;
        REQUIRE_FALSE(updater->download_ex([&](const auto& p) { events.push_back(p); }));

        auto fb_it = std::find_if(events.begin(), events.end(), [](const auto& e) {
            return e.stage == distributor::sdk::ProgressStage::falling_back_to_full;
        });
        REQUIRE(fb_it != events.end());
        CHECK_FALSE(fb_it->using_delta);
        // Before fallback: delta was active.
        CHECK(events.front().using_delta);
        // After fallback: full downloading, verifying, extracting, completed all have using_delta == false.
        bool saw_full_download = false, saw_full_extract = false;
        for (auto it = fb_it + 1; it != events.end(); ++it) {
            CHECK_FALSE(it->using_delta);
            if (it->stage == distributor::sdk::ProgressStage::downloading) saw_full_download = true;
            if (it->stage == distributor::sdk::ProgressStage::extracting) saw_full_extract = true;
        }
        CHECK(saw_full_download);
        CHECK(saw_full_extract);
        CHECK(events.back().stage == distributor::sdk::ProgressStage::completed);
        CHECK(events.back().received_bytes == v2.size);
    }

    // C: Delta apply failure (tampered v1 installed asset) -> applying_delta -> fallingBackToFull -> full -> completed.
    {
        ProgressFixture fx;
        const auto [v2, delta] = fx.make_v2_and_delta("1.1.0");
        // Tamper installed v1 assets.bin so apply_delta fails source hash check.
        const auto installed_asset = Layout{fx.install_root}.version_dir("1.0.0") / "assets.bin";
        REQUIRE(fs::write_file_atomic(installed_asset, std::string(512u << 10, 'X')));

        LocalHttpServer server(fx.repo_dir);
        distributor::sdk::Options opts;
        opts.install_root = fs::to_utf8(fx.install_root);
        auto [updater, oerr] = distributor::sdk::Updater::open(opts);
        REQUIRE_FALSE(oerr);

        distributor::sdk::RemoteRelease rel;
        rel.version = "1.1.0";
        rel.download_url = server.base_url() + "packages/progress-1.1.0.distpkg";
        rel.sha256 = v2.sha256;
        rel.download_size = v2.size;
        rel.delta_url = server.base_url() + "packages/progress-1.0.0-to-1.1.0.distdelta";
        rel.delta_sha256 = delta.sha256;
        rel.delta_size = delta.size;
        rel.delta_from_version = "1.0.0";
        REQUIRE_FALSE(updater->evaluate_update(rel).second);

        std::vector<distributor::sdk::DownloadProgress> events;
        REQUIRE_FALSE(updater->download_ex([&](const auto& p) { events.push_back(p); }));
        CHECK(ProgressFixture::has_stage(events, distributor::sdk::ProgressStage::applying_delta));
        CHECK(ProgressFixture::has_stage(events, distributor::sdk::ProgressStage::falling_back_to_full));
        CHECK(ProgressFixture::has_stage(events, distributor::sdk::ProgressStage::extracting));
        CHECK(events.back().stage == distributor::sdk::ProgressStage::completed);
        CHECK_FALSE(events.back().using_delta);
    }
}

TEST_CASE("Retry, cancellation, checksum failure, and C ABI async throttling behave accurately",
          "[progress][http][c-api][reliability]") {
    // A: Transient 503 + truncated drop -> transparent retry succeeds, resumedBytes stays 0 (fresh download).
    {
        ProgressFixture fx;
        const auto [v2, delta] = fx.make_v2_and_delta("1.1.0");
        (void)delta;
        LocalHttpServer server(fx.repo_dir);
        server.fail_next_with_503(1);
        server.truncate_first_package_at(v2.size / 3);

        distributor::sdk::Options opts;
        opts.install_root = fs::to_utf8(fx.install_root);
        auto [updater, oerr] = distributor::sdk::Updater::open(opts);
        REQUIRE_FALSE(oerr);

        distributor::sdk::RemoteRelease rel;
        rel.version = "1.1.0";
        rel.download_url = server.base_url() + "packages/progress-1.1.0.distpkg";
        rel.sha256 = v2.sha256;
        rel.download_size = v2.size;
        REQUIRE_FALSE(updater->evaluate_update(rel).second);

        std::vector<distributor::sdk::DownloadProgress> events;
        REQUIRE_FALSE(updater->download_ex([&](const auto& p) { events.push_back(p); }));
        CHECK(server.range_request_count() >= 1);
        for (const auto& e : events) CHECK(e.resumed_bytes == 0);
        CHECK(events.back().stage == distributor::sdk::ProgressStage::completed);
    }

    // B: Full package checksum failure -> verifying runs, fails with HASH_MISMATCH, NEVER emits completed.
    {
        ProgressFixture fx;
        const auto [v2, delta] = fx.make_v2_and_delta("1.1.0");
        (void)delta;
        const auto full_path = fx.repo_dir / "packages" / "progress-1.1.0.distpkg";
        auto bytes = *fs::read_file(full_path, v2.size + 1024);
        bytes[bytes.size() / 2] = static_cast<char>(bytes[bytes.size() / 2] ^ 0xff);
        REQUIRE(fs::write_file_atomic(full_path, bytes));

        LocalHttpServer server(fx.repo_dir);
        distributor::sdk::Options opts;
        opts.install_root = fs::to_utf8(fx.install_root);
        auto [updater, oerr] = distributor::sdk::Updater::open(opts);
        REQUIRE_FALSE(oerr);

        distributor::sdk::RemoteRelease rel;
        rel.version = "1.1.0";
        rel.download_url = server.base_url() + "packages/progress-1.1.0.distpkg";
        rel.sha256 = v2.sha256;
        rel.download_size = v2.size;
        REQUIRE_FALSE(updater->evaluate_update(rel).second);

        std::vector<distributor::sdk::DownloadProgress> events;
        auto derr = updater->download_ex([&](const auto& p) { events.push_back(p); });
        REQUIRE(derr.code == DISTRIBUTOR_E_HASH_MISMATCH);
        CHECK(ProgressFixture::has_stage(events, distributor::sdk::ProgressStage::downloading));
        CHECK(ProgressFixture::has_stage(events, distributor::sdk::ProgressStage::verifying));
        CHECK_FALSE(ProgressFixture::has_stage(events, distributor::sdk::ProgressStage::extracting));
        CHECK_FALSE(ProgressFixture::has_stage(events, distributor::sdk::ProgressStage::completed));
    }

    // C: Async cancellation mid-download via C ABI distributor_download_async_ex + pop_progress -> CANCELLED, NO completed.
    {
        ProgressFixture fx;
        const auto [v2, delta] = fx.make_v2_and_delta("1.1.0", 512u << 10);  // ~1 MiB
        (void)delta;
        LocalHttpServer server(fx.repo_dir);
        server.set_chunk_size(8192);
        server.throttle_bytes_per_second(128u << 10);  // slow stream so cancel triggers mid-download

        distributor_context_options copts;
        distributor_context_options_init(&copts);
        const std::string root_str = fs::to_utf8(fx.install_root);
        copts.install_root = root_str.c_str();
        distributor_context* ctx = nullptr;
        REQUIRE(distributor_context_create(&copts, &ctx) == DISTRIBUTOR_OK);

        distributor_remote_release rel;
        distributor_remote_release_init(&rel);
        const std::string url = server.base_url() + "packages/progress-1.1.0.distpkg";
        rel.version = "1.1.0";
        rel.download_url = url.c_str();
        rel.sha256 = v2.sha256.c_str();
        rel.download_size = v2.size;
        distributor_update_info uinfo;
        distributor_update_info_init(&uinfo);
        REQUIRE(distributor_evaluate_update(ctx, &rel, &uinfo) == DISTRIBUTOR_OK);
        distributor_update_info_free(&uinfo);

        struct AsyncCtx {
            std::atomic<distributor_operation*> op{nullptr};
            std::atomic<int> callbacks{0};
        } actx;

        auto on_prog = [](void* user, const distributor_progress_info* p) {
            auto* ac = static_cast<AsyncCtx*>(user);
            if (p != nullptr && p->received_bytes > 0) {
                ac->callbacks.fetch_add(1);
                if (auto* op = ac->op.load()) distributor_operation_cancel(op);
            }
        };

        distributor_operation* op = nullptr;
        REQUIRE(distributor_download_async_ex(ctx, on_prog, nullptr, &actx, &op) == DISTRIBUTOR_OK);
        actx.op.store(op);
        const distributor_status st = distributor_operation_wait(op);
        CHECK(st == DISTRIBUTOR_E_CANCELLED);

        std::vector<distributor_progress_info> drained;
        distributor_progress_info item;
        distributor_progress_info_init(&item);
        while (distributor_operation_pop_progress(op, &item) != 0) {
            drained.push_back(item);
            distributor_progress_info_init(&item);
        }
        CHECK_FALSE(drained.empty());
        for (const auto& e : drained) {
            CHECK(e.stage != DISTRIBUTOR_PROGRESS_STAGE_COMPLETED);
        }
        distributor_operation_destroy(op);
        distributor_context_destroy(ctx);
    }

    // D: High-chunk throttling via C ABI distributor_download_async_ex + distributor_operation_pop_progress.
    {
        ProgressFixture fx;
        const auto [v2, delta] = fx.make_v2_and_delta("1.1.0", 2u << 20);  // ~2.5 MiB
        (void)delta;
        LocalHttpServer server(fx.repo_dir);
        server.set_chunk_size(8192);                  // ~320 raw chunks
        server.throttle_bytes_per_second(4u << 20);   // ~0.6s total download

        distributor_context_options copts;
        distributor_context_options_init(&copts);
        const std::string root_str = fs::to_utf8(fx.install_root);
        copts.install_root = root_str.c_str();
        distributor_context* ctx = nullptr;
        REQUIRE(distributor_context_create(&copts, &ctx) == DISTRIBUTOR_OK);

        distributor_remote_release rel;
        distributor_remote_release_init(&rel);
        const std::string url = server.base_url() + "packages/progress-1.1.0.distpkg";
        rel.version = "1.1.0";
        rel.download_url = url.c_str();
        rel.sha256 = v2.sha256.c_str();
        rel.download_size = v2.size;
        REQUIRE(distributor_evaluate_update(ctx, &rel, nullptr) == DISTRIBUTOR_OK);

        std::atomic<int> cb_count{0};
        auto on_prog = [](void* user, const distributor_progress_info*) {
            static_cast<std::atomic<int>*>(user)->fetch_add(1);
        };
        distributor_operation* op = nullptr;
        REQUIRE(distributor_download_async_ex(ctx, on_prog, nullptr, &cb_count, &op) == DISTRIBUTOR_OK);
        REQUIRE(distributor_operation_wait(op) == DISTRIBUTOR_OK);

        std::vector<distributor_progress_info> drained;
        distributor_progress_info item;
        distributor_progress_info_init(&item);
        while (distributor_operation_pop_progress(op, &item) != 0) {
            drained.push_back(item);
            distributor_progress_info_init(&item);
        }
        // ~320 raw HTTP chunks must be throttled down dramatically (< 40 total events across all stages).
        CHECK(cb_count.load() == static_cast<int>(drained.size()));
        CHECK(drained.size() >= 4);
        CHECK(drained.size() < 40);
        CHECK(drained.back().stage == DISTRIBUTOR_PROGRESS_STAGE_COMPLETED);
        CHECK(drained.back().received_bytes == v2.size);

        distributor_operation_destroy(op);
        distributor_context_destroy(ctx);
    }
}
