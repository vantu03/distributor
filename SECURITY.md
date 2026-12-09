# Security Policy

Distributor downloads, verifies, extracts, and executes application updates.
Security is a core design constraint, not an afterthought.

## Security Guarantees

1. **No unsigned execution:** Every release index, full package (`.distpkg`),
   and binary delta (`.distdelta`) must carry a valid Ed25519 signature (via
   DSSE PAE) from a key authorized in the installation's trusted `root.json`.
   SHA-256 hashes alone are never treated as publisher authentication.
2. **Role separation & key rotation:** Offline `root` keys authorize `release`
   keys and rotate via chained `N.root.json -> (N+1).root.json` updates signed
   by a threshold of both the old and new root keys.
3. **Freeze & rollback protection:** `root.json` and `release.<channel>.json`
   carry strict RFC 3339 expiration timestamps and monotonic version numbers
   persisted locally.
4. **Domain separation:** DSSE payload types (`root`, `release`, `manifest`,
   `delta`) prevent cross-type signature replay.
5. **Strict archive extraction:** Packages are verified before extraction,
   cannot overwrite existing paths, reject path traversal, absolute paths,
   escaping symlinks, hard links, special files, setuid bits, Windows reserved
   names, case-insensitive collisions, and declared sizes above limits.
6. **Transport hygiene:** Non-loopback plain `http://` is rejected by default;
   HTTPS enforces TLS peer & hostname verification against OS trust stores.
7. **No shell injection:** All child processes are spawned via argv arrays
   (`posix_spawn` / `CreateProcessW`), never via `/bin/sh -c` or `cmd /c`.
8. **No hardcoded secrets:** Signing keys are written `0600`, wiped from memory
   (`sodium_memzero`) on destruction, and never printed to logs.

## Current Limitations (Honest Scope)

- Distributor implements a **TUF-inspired two-role subset** (`root` + `release`),
  not full TUF (no separate `snapshot`/`timestamp` roles or delegations).
  Therefore, Distributor does **not** claim formal TUF compliance.
- Native OS code signing (Windows Authenticode `WinVerifyTrust`, macOS
  `SecStaticCodeCheckValidity` / notarization) is not yet enforced automatically
  by the updater binary; publishers should sign installers using platform tools
  before release.

## Reporting a Vulnerability

Please open a private security advisory on GitHub or contact the maintainer
directly with reproduction steps and affected versions. Do not file public
issues for unpatched vulnerabilities.
