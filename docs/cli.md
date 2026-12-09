# Distributor CLI Reference

`distributor` is a standalone C++26 executable with zero Dart, Flutter, .NET,
Python, or external packager dependencies.

## Commands

| Command | Purpose |
| --- | --- |
| `distributor init` | Generate a starter `distributor.yaml` (`--app-id`, `--name`, `--force`). |
| `distributor doctor` | Check host platform, HTTPS transport, native stubs, keys, and build provider. |
| `distributor keygen` | Generate offline `root.key`, online `release.key`, public keys, and signed `root.json`. |
| `distributor build` | Run configured build provider (`flutter`, `cmake`, `custom`, or `prebuilt`). |
| `distributor package` | Create `.distpkg`, self-extracting `setup`, portable `tar.zst`, and native Linux `deb`, `rpm`, `sqfs`, `appimage`. |
| `distributor delta` | Generate a signed `.distdelta` between two verified `.distpkg` files (`--from`, `--to`, `--out`). |
| `distributor release` | Add `.distpkg` and `.distdelta` artifacts to the local repository and sign `release.<channel>.json`. |
| `distributor publish` | Verify repository completeness/hashes and copy to destination (`provider: local`). |
| `distributor inspect <pkg>` | Verify signature and display manifest details. |
| `distributor verify <pkg>` | Verify signature and stream-hash every file entry. |
| `distributor install <file>` | Install from a `setup` binary or `.distpkg`. |
| `distributor uninstall` | Remove installation and desktop integration while preserving user data. |
| `distributor rollback` | Switch an installation back to `last_known_good`. |
| `distributor repair` | Verify installed files against the stored manifest; reinstall with `--package`. |

## Global Flags & Exit Codes

Flags: `--config FILE`, `--json`, `--dry-run`, `--verbose` / `-v`, `--quiet` /
`-q`, `--non-interactive`, `--version`, `--help`.

Exit codes: `0` ok, `1` failure, `2` usage/config error, `3` busy/locked, `4`
verification/security error, `5` not found/not installed, `6` unsupported,
`130` cancelled.
