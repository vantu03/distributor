// SPDX-License-Identifier: MIT
// macOS platform helpers: atomic .app bundle replacement/rollback via
// renamex_np(RENAME_SWAP) and official system tool wrappers (hdiutil, pkgbuild,
// codesign, xattr).
#pragma once

#if defined(__APPLE__)

#include "foundation/Error.hpp"

#include <filesystem>
#include <string_view>

namespace distributor::platform::macos {

// Atomically swaps `staged_app` with `installed_app` on the same APFS/HFS+
// volume. The previous bundle moves to `staged_app` as a 1-step rollback backup.
[[nodiscard]] Result<> swap_app_bundle(const std::filesystem::path& staged_app,
                                       const std::filesystem::path& installed_app);

// Restores `backup_app` into `installed_app` in one atomic operation.
[[nodiscard]] Result<> rollback_app_bundle(const std::filesystem::path& installed_app,
                                           const std::filesystem::path& backup_app);

// Clears com.apple.quarantine on a verified staged .app bundle prior to swap.
[[nodiscard]] Result<> clear_quarantine(const std::filesystem::path& app_bundle);

// Runs /usr/bin/codesign --verify --deep --strict on `app_bundle`.
[[nodiscard]] Result<> verify_codesign(const std::filesystem::path& app_bundle);

// Creates a drag-and-drop compressed UDZO disk image (.dmg) using /usr/bin/ditto
// and /usr/bin/hdiutil, staging `<App>.app` alongside an `Applications -> /Applications`
// symlink so Finder presents the standard macOS drag-to-install layout.
// Automatically embeds `.VolumeIcon.icns` (from `volume_icon_icns` or auto-detected
// from `<App>.app/Contents/Resources/`) with the Finder custom-icon flag when available.
[[nodiscard]] Result<> create_dmg(const std::filesystem::path& app_bundle, const std::filesystem::path& output_dmg,
                                  std::string_view volume_name,
                                  const std::filesystem::path& volume_icon_icns = {});

// Archives a macOS file or .app bundle using /usr/bin/ditto (-c -k --rsrc --keepParent --sequesterRsrc)
// so symlinks, Mach-O permissions, resource forks, and code signatures stay intact.
[[nodiscard]] Result<> create_ditto_zip(const std::filesystem::path& source, const std::filesystem::path& output_zip);

// Copies a file or .app bundle preserving symlinks, xattrs, and code signatures via /usr/bin/ditto.
[[nodiscard]] Result<> ditto_copy(const std::filesystem::path& source, const std::filesystem::path& destination);

// Creates a non-relocatable product installer (.pkg) using /usr/bin/pkgbuild + /usr/bin/productbuild
// (BundleIsRelocatable=NO, supports installing for current user or all users).
// When `cli_name` and `cli_entry` are non-empty, includes a postinstall script
// that symlinks `/usr/local/bin/<cli_name>` (or `~/.local/bin/<cli_name>` for
// per-user installs) to the CLI binary inside the installed `.app` bundle.
[[nodiscard]] Result<> create_pkg(const std::filesystem::path& app_bundle, const std::filesystem::path& output_pkg,
                                  std::string_view app_id, std::string_view version, std::string_view cli_name = {},
                                  std::string_view cli_entry = {}, std::string_view app_title = {});

// Merges two single-architecture Mach-O binaries into a Universal Binary using /usr/bin/lipo.
[[nodiscard]] Result<> lipo_create(const std::filesystem::path& arm64_binary, const std::filesystem::path& x64_binary,
                                   const std::filesystem::path& output_binary);

}  // namespace distributor::platform::macos

#endif
