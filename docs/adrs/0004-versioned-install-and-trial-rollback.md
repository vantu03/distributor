# ADR-0004: Versioned Installation Layout and Trial-Based Automatic Rollback

- **Status:** Accepted
- **Date:** 2026-12-09

## Decision

1. Install each application version into an immutable `versions/<version>/`
   directory rather than mutating a single `current/` folder in place.
2. Point desktop shortcuts and launchers at a stable native `distributor-launcher`
   binary at the installation root.
3. Make `state/install.json` (written via temp file + `fsync` + atomic `rename`
   + directory `fsync`) the single atomic commit point.
4. Enter a supervised `trial` state upon activating a new version. The
   application calls `distributor_mark_healthy()` once initialized. If the new
   version exits non-zero before marking healthy or exceeds `max_attempts` (3),
   the launcher atomically rolls back to `last_known_good`, blocklists the
   broken version, and launches `last_known_good`.
5. Never delete user data (kept outside the installation root) and never claim
   automatic rollback of application-specific database schema migrations.
