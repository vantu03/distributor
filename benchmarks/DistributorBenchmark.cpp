// SPDX-License-Identifier: MIT
// Native benchmark measuring real throughput, compression ratios, delta
// savings, and peak resident memory (VmHWM on Linux) on a realistic 32 MiB
// desktop application tree (incompressible binaries + compressible assets).
#include "LocalHttpServer.hpp"
#include "core/ProgressTracker.hpp"
#include "foundation/Crypto.hpp"
#include "foundation/Fs.hpp"
#include "foundation/Http.hpp"
#include "foundation/Runtime.hpp"
#include "package/Delta.hpp"
#include "package/LinuxPackages.hpp"
#include "package/Metadata.hpp"
#include "package/Package.hpp"
#include "package/Signing.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <format>
#include <random>
#include <vector>

using namespace distributor;
using namespace distributor::package;
namespace stdfs = std::filesystem;

namespace {

double seconds_since(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

std::string peak_rss_kb() {
#if defined(__linux__)
    auto s = fs::read_file("/proc/self/status", 65536);
    if (s) {
        if (const auto pos = s->find("VmHWM:"); pos != std::string::npos) {
            const auto end = s->find('\n', pos);
            return s->substr(pos, end - pos);
        }
    }
#endif
    return "VmHWM: unavailable";
}

std::string make_blob(std::size_t size, std::uint32_t seed, bool semi_compressible) {
    std::mt19937 rng(seed);
    std::string out(size, '\0');
    if (semi_compressible) {
        // Simulated ELF/asset mix: repeating 64-byte patterns mixed with random data.
        std::array<char, 256> vocab{};
        for (auto& c : vocab) c = static_cast<char>(rng() & 0xffu);
        for (std::size_t i = 0; i < size; ++i) {
            out[i] = (i % 4 == 0) ? static_cast<char>(rng() & 0xffu) : vocab[(i / 3) % vocab.size()];
        }
    } else {
        for (std::size_t i = 0; i < size; ++i) out[i] = static_cast<char>(rng() & 0xffu);
    }
    return out;
}

}  // namespace

int main() {
    (void)crypto::initialize();
    std::array<std::uint8_t, 4> nonce{};
    crypto::random_bytes(nonce);
    const stdfs::path tmp = stdfs::temp_directory_path() / ("distributor-bench-" + crypto::hex(nonce));
    struct Clean {
        stdfs::path p;
        ~Clean() { (void)fs::remove_all(p); }
    } clean{tmp};
    stdfs::create_directories(tmp / "v1" / "lib");
    stdfs::create_directories(tmp / "v1" / "assets");
    stdfs::create_directories(tmp / "v2" / "lib");
    stdfs::create_directories(tmp / "v2" / "assets");

    // 32 MiB application tree:
    //   12 MiB main executable (semi-compressible, 4 KiB modified in v2)
    //   12 MiB native shared library (unchanged between v1 and v2)
    //    8 MiB compressed asset pack (random, unchanged)
    const std::string app_v1 = make_blob(12u << 20, 100, true);
    std::string app_v2 = app_v1;
    for (std::size_t i = 0; i < 4096; ++i) app_v2[(4u << 20) + i] ^= 0x5au;
    const std::string lib_blob = make_blob(12u << 20, 200, true);
    const std::string asset_blob = make_blob(8u << 20, 300, false);

    (void)fs::write_file_atomic(tmp / "v1" / "app", app_v1, true);
    (void)fs::write_file_atomic(tmp / "v1" / "lib" / "libengine.so", lib_blob);
    (void)fs::write_file_atomic(tmp / "v1" / "assets" / "pack.bin", asset_blob);

    (void)fs::write_file_atomic(tmp / "v2" / "app", app_v2, true);
    (void)fs::write_file_atomic(tmp / "v2" / "lib" / "libengine.so", lib_blob);
    (void)fs::write_file_atomic(tmp / "v2" / "assets" / "pack.bin", asset_blob);

    auto root_key = *crypto::SecretKey::generate();
    auto rel_key = *crypto::SecretKey::generate();
    Root root;
    root.version = 1;
    root.app_id = "com.example.bench";
    root.expires = platform::unix_now() + 86400;
    const auto rid = crypto::key_id(root_key.public_key());
    const auto lid = crypto::key_id(rel_key.public_key());
    root.keys = {{rid, root_key.public_key()}, {lid, rel_key.public_key()}};
    root.root = {{rid}, 1};
    root.release = {{lid}, 1};

    const double input_mib = 32.0;
    std::printf("Distributor Benchmark (32.0 MiB mixed app tree: 12 MiB exe + 12 MiB lib + 8 MiB assets)\n");

    auto pack = [&](const stdfs::path& in, const stdfs::path& out, const char* ver) {
        PackOptions o;
        o.input_dir = in;
        o.output_file = out;
        o.app_id = "com.example.bench";
        o.app_name = "Bench";
        o.version = *Version::parse(ver);
        o.os = "linux";
        o.arch = "x64";
        o.entry = "app";
        o.zstd.level = 6;
        o.zstd.threads = 4;
        return *create_package(o, rel_key, CancelToken{});
    };

    auto t0 = std::chrono::steady_clock::now();
    const auto p1 = pack(tmp / "v1", tmp / "v1.distpkg", "1.0.0");
    const double t_pack1 = seconds_since(t0);
    std::printf("  distpkg pack (zstd L6, 4t): %6.2f MiB in %.3f s (%.1f MiB/s)\n",
                static_cast<double>(p1.size) / (1024.0 * 1024.0), t_pack1, input_mib / t_pack1);

    const auto p2 = pack(tmp / "v2", tmp / "v2.distpkg", "1.1.0");

    t0 = std::chrono::steady_clock::now();
    (void)extract_package(p2.file, tmp / "extracted", root, {}, nullptr, CancelToken{});
    const double t_ext = seconds_since(t0);
    std::printf("  distpkg verify + extract:   32.00 MiB in %.3f s (%.1f MiB/s)\n", t_ext, input_mib / t_ext);

    t0 = std::chrono::steady_clock::now();
    const auto delta = *create_delta(
        {p1.file, p2.file, tmp / "v1-v2.distdelta", root, {.level = 6, .threads = 4}, default_max_patch_file_bytes, 0, nullptr},
        rel_key, CancelToken{});
    const double t_dgen = seconds_since(t0);
    std::printf("  delta generate (v1->v2):    %6.2f KiB (%.2f%% of full) in %.3f s (%llu copied, %llu patched)\n",
                static_cast<double>(delta.size) / 1024.0,
                100.0 * static_cast<double>(delta.size) / static_cast<double>(p2.size), t_dgen,
                static_cast<unsigned long long>(delta.copied_files),
                static_cast<unsigned long long>(delta.patched_files));

    t0 = std::chrono::steady_clock::now();
    (void)apply_delta(delta.file, tmp / "v1", tmp / "delta-out", root, {}, "1.0.0", nullptr, CancelToken{});
    const double t_dapply = seconds_since(t0);
    std::printf("  delta verify + apply:       32.00 MiB in %.3f s (%.1f MiB/s)\n", t_dapply, input_mib / t_dapply);

    LinuxPackageOptions lo;
    lo.input_dir = tmp / "v1";
    lo.app_id = "com.example.bench";
    lo.app_name = "Bench";
    lo.version = *Version::parse("1.0.0");
    lo.arch = "x64";
    lo.entry = "app";
    lo.zstd = {.level = 6, .threads = 4};

    t0 = std::chrono::steady_clock::now();
    lo.output_file = tmp / "bench.deb";
    const auto deb = *create_deb(lo, CancelToken{});
    std::printf("  native .deb:                %6.2f MiB in %.3f s\n",
                static_cast<double>(deb.size) / (1024.0 * 1024.0), seconds_since(t0));

    t0 = std::chrono::steady_clock::now();
    lo.output_file = tmp / "bench.rpm";
    const auto rpm = *create_rpm(lo, CancelToken{});
    std::printf("  native .rpm:                %6.2f MiB in %.3f s\n",
                static_cast<double>(rpm.size) / (1024.0 * 1024.0), seconds_since(t0));

    t0 = std::chrono::steady_clock::now();
    const auto sqfs = *create_squashfs({tmp / "v1", tmp / "bench.sqfs", 6, 0}, CancelToken{});
    std::printf("  native .sqfs (SquashFS 4):  %6.2f MiB in %.3f s\n",
                static_cast<double>(sqfs.size) / (1024.0 * 1024.0), seconds_since(t0));

    // --- Progress callback throttling, CPU overhead, and speed accuracy -----
    std::printf("\nProgress Engine Benchmark:\n");
    {
        // 1. CPU overhead of ProgressTracker hot-path over 100,000 chunks.
        using Clock = core::ProgressTracker::Clock;
        using Ms = std::chrono::milliseconds;
        const auto sim_t0 = Clock::now();
        std::uint64_t unthrottled_cbs = 0;
        std::uint64_t throttled_cbs = 0;
        constexpr int kChunks = 100000;
        constexpr std::uint64_t kChunkBytes = 16384;
        constexpr std::uint64_t kTotalBytes = static_cast<std::uint64_t>(kChunks) * kChunkBytes;

        core::ProgressTracker unthrottled([&](const core::UpdateProgress&) { ++unthrottled_cbs; }, Ms(0), sim_t0);
        auto cpu_t0 = Clock::now();
        for (int i = 0; i < kChunks; ++i) {
            unthrottled.on_transfer(
                net::TransferEvent{static_cast<std::uint64_t>(i + 1) * kChunkBytes, kTotalBytes, 0, kChunkBytes,
                                   i == 0, i + 1 == kChunks},
                sim_t0 + std::chrono::microseconds(i * 100));
        }
        const double unthrottled_ms = std::chrono::duration<double, std::milli>(Clock::now() - cpu_t0).count();

        core::ProgressTracker throttled([&](const core::UpdateProgress&) { ++throttled_cbs; }, Ms(100), sim_t0);
        cpu_t0 = Clock::now();
        for (int i = 0; i < kChunks; ++i) {
            throttled.on_transfer(
                net::TransferEvent{static_cast<std::uint64_t>(i + 1) * kChunkBytes, kTotalBytes, 0, kChunkBytes,
                                   i == 0, i + 1 == kChunks},
                sim_t0 + std::chrono::microseconds(i * 100));
        }
        const double throttled_ms = std::chrono::duration<double, std::milli>(Clock::now() - cpu_t0).count();
        std::printf(
            "  synthetic 100k chunks (10s): raw=%llu cbs (%.2f ms, %.0f ns/chunk) -> throttled=%llu cbs (%.2f ms, %.0f ns/chunk, -%.2f%% cbs)\n",
            static_cast<unsigned long long>(unthrottled_cbs), unthrottled_ms, (unthrottled_ms * 1e6) / kChunks,
            static_cast<unsigned long long>(throttled_cbs), throttled_ms, (throttled_ms * 1e6) / kChunks,
            100.0 * (1.0 - static_cast<double>(throttled_cbs) / static_cast<double>(unthrottled_cbs)));

        // 2. Real loopback HTTP transfer: raw chunk callbacks vs 100 ms throttled callbacks + speed accuracy.
        const stdfs::path http_dir = tmp / "http";
        stdfs::create_directories(http_dir);
        const std::string http_blob = make_blob(2u << 20, 777, false);  // 2.0 MiB
        (void)fs::write_file_atomic(http_dir / "payload.distpkg", http_blob);

        test::LocalHttpServer server(http_dir);
        server.set_chunk_size(16384);
        constexpr std::uint64_t kTargetBps = 2u << 20;  // 2.0 MiB/s (~1.0s fresh, ~0.5s resumed)
        server.throttle_bytes_per_second(kTargetBps);

        auto measure_http = [&](const char* label, std::uint64_t pre_resumed) {
            const stdfs::path dest = tmp / (std::string("dl-") + label + ".partial");
            (void)fs::remove_all(dest);
            if (pre_resumed > 0) {
                (void)fs::write_file_atomic(dest, std::string_view(http_blob.data(), static_cast<std::size_t>(pre_resumed)));
            }
            std::uint64_t raw_events = 0;
            std::vector<double> steady_rates;
            core::ProgressTracker tracker(
                [&](const core::UpdateProgress& p) {
                    if (p.stage == core::ProgressStage::downloading && p.bytes_per_second > 0.0 &&
                        p.received_bytes < p.total_bytes) {
                        steady_rates.push_back(p.bytes_per_second);
                    }
                },
                Ms(100));
            net::Request req;
            req.url = server.base_url() + "payload.distpkg";
            const auto dl_t0 = Clock::now();
            const auto dl_res = net::download(
                req, dest, http_blob.size(),
                [&](const net::TransferEvent& ev) {
                    ++raw_events;
                    tracker.on_transfer(ev);
                },
                CancelToken{});
            const double wall_s = std::chrono::duration<double>(Clock::now() - dl_t0).count();
            const double actual_bps = static_cast<double>(http_blob.size() - pre_resumed) / wall_s;
            const double reported_bps = steady_rates.empty() ? 0.0 : steady_rates.back();
            const double err_pct =
                actual_bps > 0.0 ? 100.0 * std::abs(reported_bps - actual_bps) / actual_bps : 0.0;
            std::printf(
                "  loopback HTTP (%-7s): raw=%llu cbs -> throttled=%llu cbs | actual=%.2f MiB/s reported=%.2f MiB/s (err=%.1f%%, ok=%d)\n",
                label, static_cast<unsigned long long>(raw_events),
                static_cast<unsigned long long>(tracker.emitted_count()), actual_bps / (1024.0 * 1024.0),
                reported_bps / (1024.0 * 1024.0), err_pct, dl_res ? 1 : 0);
        };

        measure_http("fresh", 0);
        measure_http("resumed", http_blob.size() / 2);
    }

    std::printf("\n  %s\n", peak_rss_kb().c_str());
    return 0;
}
