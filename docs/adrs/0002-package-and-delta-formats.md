# ADR-0002: Package (.distpkg), Delta (.distdelta), and Native Linux Packagers

- **Status:** Accepted
- **Date:** 2026-12-09

## Decision

1. Use Zstandard-compressed strict POSIX pax/ustar for `.distpkg` with a signed
   DSSE manifest as entry 0 (`.distributor/manifest.dsse`). Standard tar tools
   can inspect it; Distributor enforces strict manifest-order streaming
   extraction with per-file SHA-256 verification.
2. Use `.distdelta` (same container, `.distributor/delta.dsse`) combining
   zero-byte `copy` (including renames), Zstandard prefix patching
   (`ZSTD_CCtx_refPrefix` / `ZSTD_DCtx_refPrefix`, capped at 64 MiB per file for
   bounded RAM), and streaming `full` fallback. `UpdateClient` automatically
   falls back to the full `.distpkg` on any delta failure.
3. Implement clean-room `.deb` (`ar` + gzip `control.tar.gz` + zstd `data.tar.zst`),
   `.rpm` v4 (Lead + SHA-256 sig header + main header + zstd `cpio` `newc`), and
   SquashFS 4.0 (128 KiB Zstd blocks) directly in C++26 so Linux packaging
   requires zero external tools and links zero GPL/LGPL libraries.
4. Keep AppImage Type-2 ELF runtimes external (`--appimage-runtime`) so LGPL-2.1
   `libfuse3` never enters the MIT repository.
