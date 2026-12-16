# Update Protocol & Transaction Model

## Repository Layout

```text
<repository_base>/
  root.json                    Latest signed root metadata (bootstrap copy)
  root/
    1.root.json                Chained root rotation history (1 -> 2 -> ...)
    2.root.json
  release.<channel>.json       Signed per-channel release index (DSSE)
  manifest.json                Signed per-OS/arch static manifest (version, download_url, sha256, signature)
  packages/
    <app>-<ver>-<os>-<arch>-full.distpkg
    <app>-<ver>-from-<old>-<os>-<arch>.distdelta
```

Publishing writes artifacts first, verifies their SHA-256 digests, writes root
history second, and updates `release.<channel>.json` and `manifest.json` last so
clients never see an incomplete release. Applications that manage their own
custom backend API can skip Distributor's JSON feeds entirely and pass typed
release parameters directly into `distributor_evaluate_update()`.

## Client Verification Sequence (`UpdateClient::check`)

1. Determine `in_app_install_supported`: `true` only for native
   `install_kind == "distributor"` installs on matching desktop OS/arch; `false`
   for externally managed installs (`deb`, `rpm`, stores), check-only mode, or
   unsupported platforms (`ios`, `android`, `web`). Version checks **still run**
   when `in_app_install_supported == false` so the caller receives `has_update`,
   `latest_version`, and `download_url` as plain data (never auto-navigating);
   `download()`, `apply()`, and `uninstall()` return `Errc::unsupported`.
2. Load trusted `trust/root.json`. Probe `root/<v+1>.root.json` sequentially;
   each step must satisfy threshold signatures from both old and new root keys
   and preserve `app_id`. Persist each verified rotation atomically.
3. Verify the final `root.json` has not expired.
4. Fetch `release.<channel>.json` (HTTPS required for non-loopback hosts,
   size-capped, exponential backoff on 408/429/5xx/network errors).
5. Verify DSSE `release` threshold signature, `app_id`, `channel`,
   `version >= last_seen_metadata_version` (anti-rollback), and `expires > now`.
6. Persist updated anti-rollback watermarks atomically to `state/install.json`.
7. Pick the newest release `> current` that is not in `blocked[]` and satisfies
   `min_app_version`, selecting a matching delta if smaller than full.

## Transaction & Rollback State Machine

```text
IDLE -> DOWNLOADING (.partial, HTTP Range resume) -> VERIFIED (SHA-256 + length)
     -> STAGED (versions/<new>/ + install.json.pending)
     -> ACTIVATED (install.json.current=<new>, trial={attempts:0, max:3})
     -> TRIAL (launcher increments attempts, supervises process)
          ├── app calls mark_healthy() -> COMMITTED (last_known_good=<new>, GC old)
          └── non-zero exit before healthy OR attempts > 3
                -> ROLLBACK (current=last_known_good, blocked.push(<new>), launch LKG)
```

Every `state/install.json` mutation uses `temp file -> fsync -> atomic rename ->
directory fsync` under an exclusive advisory `FileLock` (`flock`/`LockFileEx`).
