# ADR-0003: TUF-Inspired Two-Role Trust Model over DSSE Envelopes

- **Status:** Accepted
- **Date:** 2026-12-09

## Decision

1. Use Ed25519 + SHA-256 from `libsodium` (ISC license). Never implement
   cryptographic primitives in-house.
2. Sign exact raw payload bytes using DSSE v1 Pre-Authentication Encoding
   (`DSSEv1 <len(type)> <type> <len(payload)> <payload>`), eliminating JSON
   canonicalization bugs and providing strict domain separation between `root`,
   `release`, `manifest`, and `delta` documents.
3. Use a minimal TUF-inspired two-role chain:
   - `root.json`: offline root keys + threshold + expiry + authorized release keys,
     rotated sequentially (`N -> N+1`) with threshold signatures from both old
     and new root keys.
   - `release.<channel>.json`: online release key + monotonic metadata version
     (anti-rollback) + expiry (bounded freeze protection).
4. Never claim formal TUF compliance while `snapshot`/`timestamp` roles and
   delegations are absent.
