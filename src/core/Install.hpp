// SPDX-License-Identifier: MIT
// First installation, repair, uninstallation and desktop integration.
#pragma once

#include "core/State.hpp"
#include "foundation/Runtime.hpp"
#include "package/Package.hpp"

#include <optional>
#include <string>

namespace distributor::core {

struct InstallOptions {
    stdfs::path package;            // verified .distpkg
    std::string root_metadata;      // root.json envelope (bootstrap trust)
    std::optional<stdfs::path> install_root;
    std::string channel = "stable";
    std::string source_url;         // release repository base URL
    std::string launcher_name;      // defaults to the last path component of the entry
    stdfs::path launcher_binary;    // distributor-launcher to copy as <root>/<launcher>
    stdfs::path updater_binary;     // distributor-updater to copy into <root>
    std::uint64_t updater_binary_size = 0;  // copy only this prefix (strips a setup payload)
    std::string cli_name;           // optional CLI command name (empty = no CLI installed)
    std::string cli_entry;          // optional CLI executable path inside the package
    stdfs::path cli_shim_binary;    // optional distributor-cli-shim copied as <root>/bin/<cli_name>[.exe]
    bool install_cli = true;        // false disables CLI shim & symlink installation (--no-cli)
    std::optional<stdfs::path> cli_link_dir;  // override symlink directory (defaults to ~/.local/bin on Unix)
    std::string icon;               // icon path inside the package (optional)
    std::string publisher;          // publisher / author name for desktop integration (optional)
    // Optional custom URL schemes override; std::nullopt inherits manifest.url_schemes,
    // an empty vector explicitly disables URL scheme registration.
    std::optional<std::vector<std::string>> url_schemes;
    bool desktop_integration = true;
    ProgressFn progress;
    std::shared_ptr<Logger> logger;
};

struct InstallResult {
    Layout layout;
    std::string version;
    bool upgraded = false;
};

[[nodiscard]] Result<InstallResult> install(const InstallOptions& options, const CancelToken& cancel);

struct UninstallOptions {
    Layout layout;
    bool remove_desktop_integration = true;
};

// Removes the installation directory and OS integration. Application user
// data (stored by the app outside the installation root) is never touched.
[[nodiscard]] Result<> uninstall(const UninstallOptions& options);

// Re-verifies the current version against the signed manifest in the cached
// package metadata (repair diagnostics).
[[nodiscard]] Result<> verify_installation(const Layout& layout);

// Expands portable placeholders in an install directory template:
//   ~ (leading)        -> user home directory
//   ${APP_ID}          -> app_id
//   ${APP_NAME}        -> sanitized folder name derived from app_name (or app_id)
//   ${HOME}            -> user home directory
//   ${LOCALAPPDATA}    -> user data directory (Windows %LOCALAPPDATA%, Unix user_data_dir)
//   ${XDG_DATA_HOME}   -> user data directory
[[nodiscard]] Result<stdfs::path> expand_install_dir_template(std::string_view tmpl, std::string_view app_id,
                                                              std::string_view app_name = {});

// Normalizes a directory selected by the user (e.g. from a native folder picker).
// If `chosen_dir` already holds an installation of `app_id`, returns it unchanged
// for in-place upgrade/repair. If it is a drive/filesystem root or a non-empty
// directory containing unrelated files, appends a safe subfolder derived from
// `app_name` (or `app_id`) so unrelated files are never mixed with the install.
[[nodiscard]] stdfs::path resolve_chosen_install_root(const stdfs::path& chosen_dir, std::string_view app_id,
                                                      std::string_view app_name = {});

struct InstallDirValidation {
    bool ok = false;
    stdfs::path normalized_path;
    bool writable = false;
    bool read_only = false;
    bool disk_space_ok = true;
    std::uint64_t available_bytes = 0;
    std::uint64_t required_bytes = 0;
    bool existing_same_app = false;
    std::string existing_version;
    Errc error_code = Errc::ok;
    std::string message;
};

// Validates a candidate installation root before installation: rejects relative
// or traversal paths, dangerous OS/system roots, collisions with user data
// directories (`user_paths_for(app_id)`), foreign applications, non-empty
// unrelated directories, unwritable/read-only locations, and insufficient disk space.
[[nodiscard]] InstallDirValidation validate_install_root(const stdfs::path& candidate, std::string_view app_id,
                                                         std::uint64_t required_bytes = 0);

// Discovers an existing installation root for `app_id` (checking OS desktop /
// ARP registration first so custom install directories are found automatically,
// then falling back to `default_install_root(app_id)`). Returns std::nullopt if
// no installation for `app_id` is found.
[[nodiscard]] std::optional<stdfs::path> discover_installed_root(std::string_view app_id);

namespace integration {
struct DesktopEntry {
    std::string app_id;
    std::string name;
    stdfs::path launcher;
    stdfs::path icon;  // absolute, optional
    stdfs::path uninstaller;
    std::string version;
    std::string publisher;
    std::uint64_t estimated_size = 0;
    std::vector<std::string> url_schemes;
    std::vector<std::string> previous_url_schemes;
};
[[nodiscard]] Result<> register_application(const DesktopEntry& entry);
[[nodiscard]] Result<> unregister_application(std::string_view app_id,
                                              const std::vector<std::string>& url_schemes = {});
// Queries OS desktop/ARP registration for an existing installation root of `app_id`.
[[nodiscard]] std::optional<stdfs::path> find_registered_install_root(std::string_view app_id);

// Registers a user-level CLI symlink without modifying PATH or shell rc files:
//   - Linux & macOS: <link_dir>/<cli_name> -> <cli_shim> (default ~/.local/bin)
//   - Windows:       no-op (never modifies HKCU\Environment\Path; returns empty path)
[[nodiscard]] Result<stdfs::path> register_cli_link(std::string_view cli_name, const stdfs::path& cli_shim,
                                                    const std::optional<stdfs::path>& link_dir = std::nullopt);
// Removes a CLI symlink only if it still points to `expected_target`.
[[nodiscard]] Result<> unregister_cli_link(const stdfs::path& link_path, const stdfs::path& expected_target);
}  // namespace integration

}  // namespace distributor::core
