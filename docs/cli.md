# Distributor CLI Reference

`distributor` is a standalone C++26 executable with zero Dart, Flutter, .NET,
Python, or external packager dependencies.

## Commands

| Command | Purpose |
| --- | --- |
| `distributor init` | Generate a starter `distributor.yaml` (`--app-id`, `--name`, `--force`). |
| `distributor doctor` | Check host platform, HTTPS transport, native stubs, keys, and build provider. |
| `distributor keygen` | Generate offline `root.key`, online `release.key`, public keys, and signed `root.json`. |
| `distributor rotate-key` | Rotate `release.key` (and optionally `root.key` with `--rotate-root`) and emit chained `root.json` v(N+1). |
| `distributor build` | Run configured build provider (`flutter`, `cmake`, `custom`, or `prebuilt`). |
| `distributor lipo` | Merge `arm64` + `x64` macOS Mach-O binaries or `.app` bundles into a Universal Binary (`--arm64`, `--x64`, `--out`, `--on-conflict`, `--sign`, `--notarize`). |
| `distributor package` | Create `.distpkg`, SFX `setup`, portable `tar.zst`/`zip`, Linux `deb`/`rpm`/`sqfs`/`appimage`, and macOS `dmg` (drag-and-drop with `Applications` symlink)/`pkg` (non-relocatable product archive) across one or multiple arches (`--arch arm64,x64,universal` or `--arch all`, `--artifact-name NAME`, `--input-arm64`, `--input-x64`, `--input-universal`, optional `--cli-entry`/`--cli-name`/`--no-cli`, `--sign`, `--notarize`). |
| `distributor sign <file>` | OS-sign and verify installers/bundles (macOS `codesign` + `productsign` + `xcrun notarytool` via keychain profile or `.p8` API key + `xcrun stapler` + `spctl --assess`; Windows `signtool`). |
| `distributor delta` | Generate a signed `.distdelta` between two verified `.distpkg` files (`--from`, `--to`, `--out`). |
| `distributor release` | Add `.distpkg`/`.distdelta` artifacts to the local repository and emit signed `release.<channel>.json` plus `manifest.json`. |
| `distributor publish` | Verify repository completeness/hashes and copy all artifacts, `release.*.json`, and `manifest.json` (`provider: local`). |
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
