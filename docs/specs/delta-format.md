# Binary Delta Format Specification (`.distdelta`)

A `.distdelta` file is a Zstandard-compressed POSIX pax/ustar archive using the
same streaming security rules as `.distpkg`:

1. **Entry 0:** `.distributor/delta.dsse` — DSSE v1 envelope with
   `payloadType: "application/vnd.distributor.delta+json"`, signed by the
   `release` role.
2. **Entries 1..K:** Payloads strictly in manifest order for `patch` and `full`
   entries only. `copy`, `dir`, and `symlink` entries occupy zero payload bytes.

## Operations per Target Entry

| `op` | Archive Payload | Apply Behavior |
| --- | --- | --- |
| `dir` | None | Creates directory in fresh staging tree. |
| `symlink` | None | Creates validated in-tree symlink. |
| `copy` | None | Stream-copies `source_path` (including renames) from read-only installed source version while verifying exact `size` and `sha256`. |
| `patch` | Zstd prefix-compressed frame | Reads source file (capped at `max_patch_file_bytes`, default 64 MiB), verifies `source_size` & `source_sha256`, applies `ZSTD_DCtx_refPrefix` streaming directly to disk while verifying `size` and target `sha256`. |
| `full` | Raw file bytes | Streams directly to staging while verifying target `sha256`. |

## Full Fallback Guarantee

`UpdateClient::download` prefers a delta matching the installed version when
smaller than the full package. If delta download, signature check, source file
verification (e.g., modified files on disk), or patch application fails for any
non-cancellation reason, `UpdateClient` removes the staging directory and
automatically downloads and verifies the full `.distpkg`.
