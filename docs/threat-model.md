# Threat Model

## Assets Protected

- Integrity and authenticity of installed executables and shared libraries.
- Availability of a working application version after crashes or interrupted updates.
- Integrity of user documents/settings (kept strictly outside the installation root).
- Confidentiality of publisher signing keys (`root.key`, `release.key`).

## Threats and Mitigations

| Threat | Mitigation | Verification |
| --- | --- | --- |
| Compromised CDN / mirror serves trojan package | DSSE Ed25519 signature required on both release index and `.distpkg`/`.distdelta` manifest; SHA-256 alone is never trusted. | `PackageTests`, `MetadataTests`, `DeltaAndPackagersTests` |
| Compromised online release key | Offline `root.key` rotates `root.json` (`N -> N+1`) to revoke the compromised release key and authorize a replacement. | `MetadataTests`, `EndToEndTests` |
| Metadata replay / unauthorized downgrade | Monotonic `release_metadata_version` persisted in `install.json`; SemVer `<= current` never offered. | `MetadataTests`, `EndToEndTests` |
| Freeze attack (stale metadata forever) | Strict RFC 3339 `expires` checked on both `root.json` and `release.<channel>.json`. | `MetadataTests` |
| Cross-role signature confusion | DSSE v1 PAE binds explicit `payloadType` (`root`, `release`, `manifest`, `delta`). | `MetadataTests` |
| Zip Slip / path traversal / symlink & hardlink attacks | Strict path validator, parents-before-children check, escaping symlink rejection, hard links rejected in `tar::Reader`, `O_NOFOLLOW`/`O_EXCL` extraction into fresh `0700` dir. | `PackageTests` |
| Archive bomb / endless data download | Declared transfer length enforced in `Http`; Zstd decoder window capped at `2^27`; `ExtractLimits` bounds total bytes/entries; delta prefix patches capped at 64 MiB/file. | `FoundationTests`, `PackageTests`, `DeltaAndPackagersTests` |
| Malformed metadata/archive crash | Non-throwing `std::expected` parsers + 2000-mutation deterministic fuzz suite. | `FuzzParserTests` |
| Command injection via paths/args | All processes spawned via `argv` vectors (`posix_spawn` / `CreateProcessW`), never via a shell. | `FoundationTests` |
| Concurrent updater corruption | Exclusive advisory `FileLock` (`install.lock` & `update.lock`) + atomic `install.json` replacement. | `StateTests`, `EndToEndTests` |
| Broken update bricks application | Versioned directories + launcher trial supervision + automatic rollback & blocklist. | `StateTests`, `EndToEndTests` |
| Mutating unmanaged / read-only / Store-managed installs | Self-update only activates for Distributor-managed roots or bundles with an embedded `distributor-updater` and pinned trust root/key; read-only mounts (`/Volumes/`), Gatekeeper `AppTranslocation`, unmanaged installs, and mobile/web/store builds cleanly fall back to `check_only`. | `DeltaAndPackagersTests`, `EndToEndTests`, `Update.cpp` |
| Running updated GUI app as root after Linux `/opt` elevation | `pkexec` is invoked strictly for `apply-privileged` (atomic directory swap + package state sync); `distributor-updater` drops back to the original non-root caller before relaunching the application. | `EndToEndTests`, `tools/updater/main.cpp` |
