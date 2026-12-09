# Benchmarks (Measured on Linux x64 Release)

Measured locally on Linux x86_64 (GCC 15.2.0, `-O3`, vcpkg static Release) via
`./build/linux-x64-release/distributor_benchmark`.

## Stripped Binary Footprint (Self-Contained, Zero Non-glibc Runtime Deps)

| Artifact | Size | Notes |
| --- | --- | --- |
| `distributor-launcher` | **1.4 MB** | Stable entry point + trial supervisor + rollback |
| `distributor-updater` | **2.2 MB** | SFX setup bootstrapper + detached applier + uninstaller |
| `libdistributor.so.0.1.0` | **3.7 MB** | Complete C ABI runtime (static libstdc++, libsodium, zstd, libcurl, Mbed TLS, zlib) |
| `distributor` (CLI) | **3.9 MB** | Full CLI + `.distpkg`, `.distdelta`, `setup`, `.deb`, `.rpm`, `.sqfs`, `AppImage` |
| `distributor-sdk-0.1.0-linux-x64.tar.gz` | **4.9 MB** | Full CPack Native SDK archive (library, headers, CMake config, CLI, stubs, notices) |

## Packaging, Verification, Delta & Native Linux Formats

Workload: **32.0 MiB** mixed application tree (12 MiB semi-compressible main
executable + 12 MiB shared library + 8 MiB incompressible assets; 4 KiB patched
in the main executable for v1 -> v2).

| Operation | Output Size | Elapsed | Throughput |
| --- | --- | --- | --- |
| `.distpkg` pack (Zstd L6, 4 threads) | 19.00 MiB | 0.320 s | **100.1 MiB/s** |
| `.distpkg` Ed25519 verify + stream extract | 32.00 MiB | 0.169 s | **188.9 MiB/s** |
| `.distdelta` generate (v1 -> v2) | **5.31 KiB (0.03% of full)** | 0.679 s | — |
| `.distdelta` Ed25519 verify + apply | 32.00 MiB | 0.167 s | **191.7 MiB/s** |
| Native `.deb` (`ar` + gzip control + zstd data) | 19.00 MiB | 0.224 s | 142.9 MiB/s |
| Native `.rpm` v4 (Lead + SHA-256 + zstd cpio) | 19.00 MiB | 0.339 s | 94.4 MiB/s |
| Native SquashFS 4.0 (128 KiB Zstd blocks) | 25.71 MiB | 0.411 s | 77.9 MiB/s |

Peak resident memory across the entire benchmark process (including in-memory
32 MiB test fixture synthesis + delta prefix reference): `VmHWM: 138,996 kB`
(~135.7 MiB).
