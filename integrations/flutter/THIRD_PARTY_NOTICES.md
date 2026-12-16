# Third-Party Notices

Distributor is licensed under the MIT License (see [LICENSE](LICENSE)).

## Direct Native Dependencies (Pinned via Strict vcpkg Manifest Mode)

vcpkg baseline: `0e54c56a29db185d784a3afeb864b8ca822c1866` (`https://github.com/microsoft/vcpkg.git`).

| Library | Version | License | Scope | Redistribution Notes |
| --- | --- | --- | --- | --- |
| **Zstandard (zstd)** | 1.6.0 | BSD-3-Clause (elected over GPL-2.0) | Runtime & CLI | BSD-3 copyright notice included in SDK `share/licenses/Distributor/vcpkg/zstd/` |
| **libsodium** | 1.0.22 (port-version 1) | ISC | Runtime & CLI | ISC copyright notice included in SDK |
| **nlohmann/json** | 3.12.0 (port-version 2) | MIT | Runtime & CLI | MIT notice included in SDK |
| **libcurl** | 8.23.0 | curl (MIT-like) | Linux runtime & CLI | curl notice included in SDK (Windows uses WinHTTP) |
| **Mbed TLS** | 3.6.5 (port-version 1) | Apache-2.0 (elected over GPL-2.0) | Linux runtime & CLI (curl TLS backend) | Apache-2.0 license included in SDK |
| **zlib** | 1.4 | Zlib | CLI & Linux curl | Permissive zlib license |
| **yaml-cpp** | 0.9.0 (port-version 1) | MIT | CLI only (never linked into `libdistributor`) | MIT notice included in SDK |
| **Catch2** | 3.16.1 | BSL-1.0 | Tests only (never shipped) | Build/test only |

Full upstream license texts are staged automatically during `cmake --install` into
`share/licenses/Distributor/vcpkg/<port>/copyright`.

## External AppImage Runtime Notice

Distributor's native SquashFS 4.0 writer is clean-room MIT-licensed C++26 code.
It does **not** bundle or statically link `squashfs-tools` (GPL-2.0),
`squashfs-tools-ng` (LGPL-3.0+), or `libfuse` (LGPL-2.1). When assembling an
AppImage with `--format appimage --appimage-runtime <path>`, the developer
provides an external AppImage Type-2 runtime binary (for example, from
`AppImage/type2-runtime`) and is responsible for complying with that runtime's
license notices (including LGPL-2.1 notices for `libfuse3`).

## Open-Source Prior Art Studied (Design Inspiration Only — No Copied Code)

Distributor's design draws on architectural lessons from the following projects
(without linking, wrapping, or copying their implementations):

- **MC Engine** — C++26 layering, strict vcpkg Manifest Mode isolation, single
  C ABI shared library, linker version scripts, and thin Dart/Flutter bindings.
- **The Update Framework (TUF)** and **DSSE** — root key rotation chains,
  role separation, metadata expiry, anti-rollback watermarks, and
  pre-authentication encoding (PAE) over exact bytes.
- **Squirrel.Windows** & **Velopack** — per-user versioned directories,
  launcher indirection, and appended self-extracting installer overlays.
- **Sparkle 2** — Ed25519 signature checks, atomic macOS `renamex_np(RENAME_SWAP)`
  bundle swap, and out-of-bundle updater helper lifecycle.
- **ChromeOS / Android A/B** — trial attempt counter + `mark_healthy()` commit
  with automatic rollback and version blocklisting.
- **deb(5)**, **RPM v4 specification**, **Linux Kernel SquashFS 4.0 specification** —
  binary specifications implemented clean-room in C++26.
