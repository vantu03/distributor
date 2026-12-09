# Package Format Specification (`.distpkg` & SFX Bundles)

## `.distpkg` Layout (Format Version 1)

A `.distpkg` file is a Zstandard-compressed (`ZSTD_c_checksumFlag=1`, max
window `2^27` = 128 MiB) POSIX pax/ustar archive with fixed reproducible
timestamps (`mtime`) and deterministic lexicographical entry order:

1. **Entry 0 (mandatory):** `.distributor/manifest.dsse` — a DSSE v1 envelope
   (`payloadType: "application/vnd.distributor.manifest+json"`) signed by the
   authorized `release` role key(s).
2. **Entries 1..N:** Every entry declared in `manifest.files[]`, in exact order,
   matching type (`file`, `dir`, `symlink`), size, and symlink target.

### Extraction Invariants

- Entry 0's Ed25519 signature and identity (`app.id`, `os`, `arch`, `version`)
  are verified **before** creating the destination directory.
- Hard links (`typeflag '1'`), devices, FIFOs, setuid/setgid/sticky bits,
  absolute paths, `..`, Windows reserved names, case-insensitive collisions on
  non-Linux targets, and symlinks escaping the package root are rejected.
- Every parent directory must appear before its children (preventing writes
  through symlinks).
- Every regular file is hashed with SHA-256 while streaming; mismatch or
  trailing archive entries remove the staging tree immediately.

## Self-Extracting Installer Bundle (`setup` / `setup.exe`)

```text
[ distributor-updater stub ][ uncompressed pax tar payload ][ 96-byte footer ]
```

Appended **before** platform code signing (Authenticode hashes overlays placed
before `IMAGE_DIRECTORY_ENTRY_SECURITY`). The 96-byte little-endian footer
contains:

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 16 | Magic `DISTRIBUTOR-SFX1` |
| 16 | 4 | Version (`1`) |
| 20 | 4 | Reserved (`0`) |
| 24 | 8 | `payload_offset` (`uint64`) |
| 32 | 8 | `payload_size` (`uint64`) |
| 40 | 32 | `payload_sha256` |
| 72 | 24 | Reserved (`0`) |

Payload files: `setup.json`, `root.json`, `app.distpkg`, and
`distributor-launcher[.exe]`. During installation, the updater copies only its
prefix `[0, payload_offset)` into `<install_root>/distributor-updater[.exe]`.
