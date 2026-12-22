# Benchmarks (Measured Across Linux, macOS, and Windows)

Measured natively on hardware via `distributor_benchmark` (`Release` builds,
static vcpkg dependencies) across all three desktop operating systems.

## 1. Progress Engine: Callback Throttling, CPU Overhead & Speed Accuracy

Measures the single-source-of-truth C++ `ProgressTracker` + native HTTP
transport (`libcurl[mbedtls]` on Linux/macOS, native `WinHTTP` on Windows):

- **Synthetic stress:** 100,000 raw transfer chunks spanning 10.0 s of monotonic
  time — compares unthrottled per-chunk dispatch vs ~100 ms monotonic throttling.
- **Loopback HTTP fresh (2.0 MiB @ 2.0 MiB/s throttled server):** Verifies real
  HTTP chunk callback reduction and smoothed wire speed accuracy vs ground-truth
  wall-clock throughput.
- **Loopback HTTP 50% resumed (1.0 MiB already on disk + 1.0 MiB over wire @
  2.0 MiB/s):** Verifies `resumed_bytes` is strictly excluded from
  `bytes_per_second` (no inflated speed spike on resume).

| Platform (Transport & Compiler) | Synthetic 100k Chunks (Raw → Throttled) | CPU Overhead / Chunk | Loopback Fresh (Raw → Throttled, Speed Accuracy) | Loopback 50% Resumed (Raw → Throttled, Wire Speed Accuracy) |
| --- | --- | --- | --- | --- |
| **Linux x64** (`libcurl[mbedtls]`, GCC 15.2 `-O3`) | `100,000 → 101` (`-99.90%`) | `10 ns/chunk` (`1.04 ms` total vs `1.87 ms` raw) | `130 → 12 cbs` (`-90.8%`), actual `2.01 MiB/s`, reported `2.00 MiB/s` (**`0.7%` err**) | `66 → 7 cbs` (`-89.4%`), actual `2.03 MiB/s`, reported `2.00 MiB/s` (**`1.5%` err**) |
| **macOS ARM64** (`libcurl[mbedtls]`, Apple Clang 21) | `100,000 → 101` (`-99.90%`) | `9 ns/chunk` (`0.90 ms` total vs `1.33 ms` raw) | `131 → 12 cbs` (`-90.8%`), actual `1.99 MiB/s`, reported `2.00 MiB/s` (**`0.2%` err**) | `66 → 7 cbs` (`-89.4%`), actual `1.99 MiB/s`, reported `1.99 MiB/s` (**`0.1%` err**) |
| **Windows 11 x64** (native `WinHTTP`, MSVC 19.52 `/MT`) | `100,000 → 101` (`-99.90%`) | `42 ns/chunk` (`4.18 ms` total vs `1.67 ms` raw) | `259 → 12 cbs` (`-95.4%`), actual `1.93 MiB/s`, reported `1.98 MiB/s` (**`2.9%` err**) | `131 → 7 cbs` (`-94.7%`), actual `1.89 MiB/s`, reported `1.93 MiB/s` (**`2.5%` err**) |

Key takeaways:
- **90%–99.9% fewer cross-ABI / FFI callbacks** while guaranteeing immediate
  delivery of start, stage transitions, `Content-Length` discovery, Range-ignore
  resets, and terminal `completed` events.
- **Negligible CPU cost** (`9–42 ns` per raw chunk, i.e., `< 4.2 ms` across
  100,000 chunks).
- **Sub-3% speed error** across all three OSes, with `0.1%–2.5%` error on 50%
  resumed transfers proving `resumed_bytes` never distorts wire speed or ETA.

## 2. Packaging, Verification, Delta & Native Linux Formats

Workload: **32.0 MiB** mixed application tree (12 MiB semi-compressible main
executable + 12 MiB shared library + 8 MiB incompressible assets; 4 KiB patched
in the main executable for v1 -> v2).

| Operation | Output Size | Linux x64 (GCC 15.2) | macOS ARM64 (Apple Clang 21) | Windows 11 x64 (MSVC 19.52) |
| --- | --- | --- | --- | --- |
| `.distpkg` pack (Zstd L6, 4 threads) | `19.00 MiB` | `0.320 s` (`100.1 MiB/s`) | `0.287 s` (`111.4 MiB/s`) | `0.965 s` (`33.2 MiB/s`) |
| `.distpkg` Ed25519 verify + stream extract | `32.00 MiB` | `0.169 s` (`188.9 MiB/s`) | `0.179 s` (`178.9 MiB/s`) | `0.535 s` (`59.8 MiB/s`) |
| `.distdelta` generate (v1 -> v2) | **`5.31 KiB` (`0.03%`)** | `0.679 s` | `0.596 s` | `1.995 s` |
| `.distdelta` Ed25519 verify + apply | `32.00 MiB` | `0.167 s` (`191.7 MiB/s`) | `0.204 s` (`156.7 MiB/s`) | `0.474 s` (`67.5 MiB/s`) |
| Native `.deb` (`ar` + gzip control + zstd data) | `19.00 MiB` | `0.224 s` | `0.179 s` | `0.558 s` |
| Native `.rpm` v4 (Lead + SHA-256 + zstd cpio) | `19.00 MiB` | `0.339 s` | `0.327 s` | `1.050 s` |
| Native SquashFS 4.0 (128 KiB Zstd blocks) | `25.71 MiB` | `0.411 s` | `0.379 s` | `1.413 s` |

Peak resident memory on Linux x64 across the entire benchmark process (including
in-memory 32 MiB test fixture synthesis + delta prefix reference):
`VmHWM: 138,996 kB` (~135.7 MiB).

## 3. Stripped Binary Footprint (Linux x64 Release, Zero Non-glibc Runtime Deps)

| Artifact | Size | Notes |
| --- | --- | --- |
| `distributor-launcher` | **1.4 MB** | Stable entry point + trial supervisor + rollback |
| `distributor-updater` | **2.2 MB** | SFX setup bootstrapper + detached applier + uninstaller |
| `libdistributor.so.1` | **3.7 MB** | Complete C ABI runtime (45 symbols, static `libstdc++`, `libsodium`, `zstd`, `libcurl`, `Mbed TLS`, `zlib`) |
| `distributor` (CLI) | **3.9 MB** | Full CLI + `.distpkg`, `.distdelta`, `setup`, `.deb`, `.rpm`, `.sqfs`, `AppImage` |
| `distributor-sdk-*-linux-x64.tar.gz` | **~1.8 MB** | Prebuilt Native Assets / CMake SDK archive |
