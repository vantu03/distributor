// SPDX-License-Identifier: MIT
// Installation layout and persistent installation state.
//
//   <root>/
//     <launcher>[.exe]            stable entry point (shortcuts point here)
//     distributor-updater[.exe]   apply / uninstall helper
//     versions/<version>/...      immutable application trees
//     state/install.json          single atomic commit point
//     state/install.lock          state mutation lock
//     state/update.lock           download/staging lock
//     trust/root.json             trusted root metadata
//     cache/                      partial and verified downloads
//
// install.json is only ever replaced atomically (write temp, fsync, rename,
// fsync dir), so a crash leaves either the old or the new state.
#pragma once

#include "foundation/Error.hpp"
#include "foundation/Fs.hpp"
#include "foundation/Version.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace distributor::core {

namespace stdfs = std::filesystem;

inline constexpr std::string_view updater_basename = "distributor-updater";
inline constexpr std::string_view cli_shim_basename = "distributor-cli-shim";
inline constexpr int state_format_version = 1;
inline constexpr int default_max_trial_attempts = 3;

struct Layout {
    stdfs::path root;

    [[nodiscard]] stdfs::path versions_dir() const { return root / "versions"; }
    [[nodiscard]] stdfs::path version_dir(std::string_view version) const;
    [[nodiscard]] stdfs::path state_dir() const { return root / "state"; }
    [[nodiscard]] stdfs::path state_file() const { return state_dir() / "install.json"; }
    [[nodiscard]] stdfs::path state_lock() const { return state_dir() / "install.lock"; }
    [[nodiscard]] stdfs::path update_lock() const { return state_dir() / "update.lock"; }
    [[nodiscard]] stdfs::path trust_dir() const { return root / "trust"; }
    [[nodiscard]] stdfs::path root_metadata() const { return trust_dir() / "root.json"; }
    [[nodiscard]] stdfs::path cache_dir() const { return root / "cache"; }
    [[nodiscard]] stdfs::path bin_dir() const { return root / "bin"; }
    [[nodiscard]] stdfs::path manifest_file(std::string_view version) const;
    [[nodiscard]] stdfs::path updater() const;
    [[nodiscard]] stdfs::path launcher(std::string_view launcher_name) const;
    [[nodiscard]] stdfs::path cli_shim(std::string_view cli_name) const;
};

[[nodiscard]] std::string executable_name(std::string_view base);
// Validates an optional CLI command name ([a-zA-Z0-9][a-zA-Z0-9._-]{0,63}).
[[nodiscard]] bool is_valid_cli_name(std::string_view name) noexcept;

// Default per-user installation root for an application id, strictly separated
// from user application data directories so updates/uninstalls never touch user
// databases, projects, or caches:
//   Linux:   $XDG_DATA_HOME/distributor/apps/<id>
//   macOS:   ~/Library/Application Support/Distributor/Apps/<id>
//   Windows: %LOCALAPPDATA%\Programs\<id>
[[nodiscard]] Result<stdfs::path> default_install_root(std::string_view app_id);

// Per-user staging/state directory for in-place bundle/directory self-updates
// (macOS .app bundles in /Applications or ~/Applications; Linux portable or
// /opt/<id> installs) so staging, caches, and backups never pollute the target:
//   Linux:   $XDG_DATA_HOME/distributor/bundles/<id>
//   macOS:   ~/Library/Application Support/Distributor/Bundles/<id>
//   Windows: %LOCALAPPDATA%\Programs\DistributorBundles\<id>
[[nodiscard]] Result<stdfs::path> default_bundle_state_root(std::string_view app_id);

// Per-user application data, configuration and cache directories.
// Guaranteed disjoint from default_install_root(app_id) on every OS so updates
// never overwrite user data and uninstall preserves it by default.
struct UserPaths {
    stdfs::path data_dir;
    stdfs::path config_dir;
    stdfs::path cache_dir;
};
[[nodiscard]] Result<UserPaths> user_paths_for(std::string_view app_id);

// Finds the installation that contains `path` (an executable inside
// versions/<v>/ or the launcher at the root).
[[nodiscard]] Result<Layout> discover_layout(const stdfs::path& path);

struct Trial {
    std::string version;
    int attempts = 0;
    int max_attempts = default_max_trial_attempts;
};

struct InstallState {
    std::string app_id;
    std::string app_name;
    std::string channel = "stable";
    std::string os;
    std::string arch;
    std::string launcher;  // launcher base name (no extension)
    std::string entry;     // main executable relative to the version directory
    std::string source_url;  // release repository base URL
    // "distributor" for self-managed installs; anything else (deb, rpm,
    // store) disables self-update.
    std::string install_kind = "distributor";
    std::string current;
    std::string last_known_good;
    std::optional<Trial> trial;
    std::optional<std::string> pending;
    std::vector<std::string> blocked;
    std::uint64_t release_metadata_version = 0;
    std::uint64_t root_version = 0;
    std::int64_t installed_at = 0;
    std::int64_t updated_at = 0;
    std::string last_error;
    // Policy flag for callers: automatic background updates are OFF by default.
    bool auto_update = false;
    // Optional companion CLI configuration (all empty when no CLI is installed).
    std::string cli_name;
    std::string cli_entry;
    std::string cli_link;
    // Optional registered custom URL schemes (RFC 3986, lowercase) and desktop
    // integration metadata so updates can refresh and uninstall can clean up
    // registered protocol handlers cleanly.
    std::vector<std::string> url_schemes;
    std::string icon;
    std::string publisher;
    bool desktop_integrated = false;
    // Non-empty for in-place bundle/directory installs whose staging & state
    // live under default_bundle_state_root (e.g. "/Applications/MiniCut.app"
    // on macOS or "/opt/com.vantu.minicut" / "~/Apps/MiniCut" on Linux).
    std::string target_path;
};

[[nodiscard]] Result<InstallState> load_state(const Layout& layout);
[[nodiscard]] Result<> save_state(const Layout& layout, const InstallState& state);
[[nodiscard]] std::string serialize_state(const InstallState& state);
[[nodiscard]] Result<InstallState> parse_state(std::string_view json);

// Exclusive lock around read-modify-write of install.json. Waits up to
// `timeout` for a concurrent holder, then fails with Errc::busy.
[[nodiscard]] Result<fs::FileLock> lock_state(const Layout& layout,
                                              std::chrono::milliseconds timeout = std::chrono::seconds(30));

// --- State transitions (pure; callers persist the result) ------------------

// Makes the staged `pending` version current and starts its trial.
[[nodiscard]] Result<> activate_pending(InstallState& state, const Layout& layout);

struct LaunchDecision {
    std::string version;  // version to launch
    bool in_trial = false;
    bool rolled_back = false;
    std::string rolled_back_from;
};

// Called by the launcher before each start: counts trial attempts and rolls
// back to the last known good version once max_attempts is exceeded.
[[nodiscard]] Result<LaunchDecision> begin_launch(InstallState& state, const Layout& layout);
// Immediate rollback after the trial version failed (crash before healthy).
[[nodiscard]] Result<std::string> rollback_trial(InstallState& state, std::string_view reason);
// Marks the running version healthy; ends the trial.
[[nodiscard]] bool mark_healthy(InstallState& state, std::string_view running_version);
// Explicit user/developer rollback to the last known good version.
[[nodiscard]] Result<std::string> rollback_to_last_known_good(InstallState& state, const Layout& layout);

// Removes version directories that are neither current, last known good nor
// pending, and stale staging directories. Locked files (Windows) are left for
// the next run.
void collect_garbage(const InstallState& state, const Layout& layout);

}  // namespace distributor::core
