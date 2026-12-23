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
| `distributor package` | Create `.distpkg`, SFX `setup`, portable `tar.zst`/`zip`, Linux `deb`/`rpm`/`sqfs`/`appimage`, and macOS `dmg` (drag-and-drop with `Applications` symlink)/`pkg` (non-relocatable product archive) across one or multiple arches (`--arch arm64,x64,universal` or `--arch all`, `--artifact-name NAME`, `--input-arm64`, `--input-x64`, `--input-universal`, optional `--cli-entry`/`--cli-name`/`--no-cli`, optional `--url-scheme SCHEME`/`--no-url-schemes`, optional `--default-install-dir PATH`/`--no-custom-dir`, `--sign`, `--notarize`). |
| `distributor sign <file>` | OS-sign and verify installers/bundles (macOS `codesign` + `productsign` + `xcrun notarytool` via keychain profile or `.p8` API key + `xcrun stapler` + `spctl --assess`; Windows `signtool`). |
| `distributor delta` | Generate a signed `.distdelta` between two verified `.distpkg` files (`--from`, `--to`, `--out`). |
| `distributor release` | Add `.distpkg`/`.distdelta` artifacts to the local repository and emit signed `release.<channel>.json` plus `manifest.json`. |
| `distributor publish` | Verify repository completeness/hashes and copy all artifacts, `release.*.json`, and `manifest.json` (`provider: local`). |
| `distributor inspect <pkg>` | Verify signature and display manifest details. |
| `distributor verify <pkg>` | Verify signature and stream-hash every file entry. |
| `distributor install <file>` | Install from a `setup` binary or `.distpkg` (`--install-dir DIR` / `--install-root DIR`, `--yes`). |
| `distributor uninstall` | Remove an installation (auto-discovers custom install directories via `--app-id`) and desktop integration while preserving user data. |
| `distributor rollback` | Switch an installation back to `last_known_good`. |
| `distributor repair` | Verify installed files against the stored manifest; reinstall with `--package`. |

## Global Flags & Exit Codes

Flags: `--config FILE`, `--json`, `--dry-run`, `--verbose` / `-v`, `--quiet` /
`-q`, `--non-interactive`, `--version`, `--help`.

Exit codes: `0` ok, `1` failure, `2` usage/config error, `3` busy/locked, `4`
verification/security error, `5` not found/not installed, `6` unsupported,
`130` cancelled.

## Custom URL Schemes (Deep Linking)

Declare custom URL schemes in `distributor.yaml` under `app.url_schemes` (with optional per-OS override under `targets.<os>.url_schemes`, or `[]` to disable for a specific OS), or override at package/install time with `--url-scheme <scheme>` (repeatable or comma-separated) and `--no-url-schemes`:

```yaml
app:
  id: com.example.myapp
  name: MyApp
  version: 1.0.0
  entry: myapp
  url_schemes: [myapp, myapp-beta]

targets:
  macos:
    url_schemes: [myapp]   # optional per-OS override
```

**Validation & safety:** Schemes are normalized to lowercase, deduplicated, validated against RFC 3986 (`[a-z][a-z0-9+.-]{1,63}`), and checked against a built-in denylist of reserved/system schemes (`http`, `https`, `file`, `ftp`, `mailto`, `javascript`, `ms-settings`, `cmd`, etc.).

**Per-OS registration & cleanup:**
- **Windows (`-setup.exe`):** Registers per-user handlers under `HKCU\Software\Classes\<scheme>` (`URL Protocol`, `DefaultIcon`, `shell\open\command` → `"<launcher>" "%1"`) with zero admin elevation and a `DistributorAppId` ownership marker so upgrades/uninstalls only remove schemes owned by this application, followed by `SHChangeNotify(SHCNE_ASSOCCHANGED)`.
- **macOS (`.dmg`, `.pkg`, `.zip`, `.distpkg`):** Injects `CFBundleURLTypes` (`CFBundleURLName`, `CFBundleTypeRole=Viewer`, `CFBundleURLSchemes`) idempotently into the staged `<App>.app/Contents/Info.plist` before signing/packaging without mutating your source build directory, and refreshes LaunchServices (`lsregister -f`) after in-app `.app` updates.
- **Linux (`-setup`, `.deb`, `.rpm`, `AppImage`):** Emits `MimeType=x-scheme-handler/<scheme>;` alongside `Exec="…" %U` in the `.desktop` entry and refreshes the desktop database via `update-desktop-database` (including `postinst`/`postrm` in `.deb` and `POSTIN`/`POSTUN` in `.rpm`).
- **In-app updates & runtime inspection:** Schemes are stored inside the signed `.distpkg` manifest and `state/install.json`, automatically refreshed when an update adds or removes schemes, forwarded transparently by `distributor-launcher` to your app executable's arguments, and readable at runtime via `InstallInfo.url_schemes` (`distributor_install_info.url_schemes` / Flutter `controller.urlSchemes`).

## Custom Install Directory

Interactive self-extracting installers (`-setup.exe` on Windows, `-setup` on Linux/macOS) allow users to choose a custom installation directory before installing (`allow_custom_dir: true` by default). Configure defaults in `distributor.yaml` or via CLI flags (`--default-install-dir PATH`, `--no-custom-dir`):

```yaml
install:
  allow_custom_dir: true                  # show native folder picker in GUI setup (default: true)
  default_dir: "~/Apps/${APP_NAME}"       # optional default template (~, ${HOME}, ${APP_ID}, ${APP_NAME}, ${LOCALAPPDATA}, ${XDG_DATA_HOME})

targets:
  windows:
    default_install_dir: "${LOCALAPPDATA}\\Programs\\${APP_NAME}"
```

**Native UX & unattended CLI flags:**
- **Windows:** Native `TaskDialogIndirect` showing required/available disk space + modern Vista+ `IFileOpenDialog` (`FOS_PICKFOLDERS`) folder picker.
- **Linux:** Native `zenity` / `kdialog` location prompt and directory chooser when launched without a TTY.
- **macOS:** Native `osascript` location prompt and Finder folder chooser for `-setup` bundles (`.dmg` continues using standard drag-and-drop to any folder).
- **Unattended / CI:** Pass `--install-dir DIR` (or `--root DIR` / `--dir DIR`), `--yes`, or `--quiet` to skip interactive prompts.

**Safety guardrails & upgrade/uninstall discovery:**
- Rejects relative/`..` traversal paths, protected system/root directories (`/`, `/usr`, `/etc`, `/private/*`, `C:\`, `C:\Windows`, `$HOME`, `%LOCALAPPDATA%`), collisions with user application data directories (`user_paths_for(app_id)`), foreign installations, unwritable/read-only locations, and volumes lacking free disk space.
- Picking a drive root or a non-empty parent folder (such as `D:\Apps`) automatically places the app inside a dedicated subfolder (`D:\Apps\<AppName>`), while picking an existing installation of the same app upgrades/repairs in place.
- Subsequent setup upgrades, repairs, and `distributor uninstall --app-id <id>` automatically discover the custom installation directory from Windows ARP `InstallLocation`, Linux `.desktop` `TryExec=`, or macOS `~/Applications/<app_id>` without creating duplicate installs.
