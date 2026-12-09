// SPDX-License-Identifier: MIT
// Native benchmark measuring real throughput, compression ratios, delta
// savings, and peak resident memory (VmHWM on Linux) on a realistic 32 MiB
// desktop application tree (incompressible binaries + compressible assets).
#include "foundation/Crypto.hpp"
#include "foundation/Fs.hpp"
#include "foundation/Runtime.hpp"
#include "package/Delta.hpp"
#include "package/LinuxPackages.hpp"
#include "package/Metadata.hpp"
#include "package/Package.hpp"
#include "package/Signing.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <format>
#include <random>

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

    std::printf("  %s\n", peak_rss_kb().c_str());
    return 0;
}
