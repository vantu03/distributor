// SPDX-License-Identifier: MIT
// In-application update client: check, download, verify, stage, apply.
#pragma once

#include "core/ProgressTracker.hpp"
#include "core/State.hpp"
#include "foundation/Http.hpp"
#include "foundation/Runtime.hpp"
#include "package/Metadata.hpp"

#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace distributor::core {

struct ClientOptions {
    std::optional<stdfs::path> install_root;  // default: discover from the running executable
    std::optional<std::string> source_url;    // override the installed repository URL (or feed URL)
    std::optional<std::string> channel;       // override the installed channel
    bool allow_insecure_http = false;         // plain http:// to non-loopback hosts
    std::shared_ptr<Logger> logger;
    // Optional check-only / custom-backend mode fields when running without a Distributor installation:
    std::optional<std::string> app_id;
    std::optional<std::string> current_version;
    std::optional<std::string> trusted_root_metadata;   // optional root.json envelope
    std::optional<std::string> trusted_public_key_b64;  // optional Ed25519 pubkey for signature verification
    bool require_os_signature = false;                  // verify OS code signature (codesign / WinVerifyTrust)
    std::optional<std::string> platform;                // optional OS override ("linux","windows","macos","ios","android","web")
    std::optional<std::string> arch;                    // optional arch override ("x64","arm64",...)
    std::optional<std::string> auth_token;              // optional Bearer token
    std::vector<std::pair<std::string, std::string>> headers;  // optional custom HTTP headers
    bool auto_update = false;                           // default OFF
};

struct CheckOptions {
    std::optional<std::string> feed_url;
    std::optional<std::string> current_version;
    std::optional<std::string> channel;
    std::optional<std::string> platform;
    std::optional<std::string> arch;
    std::optional<std::string> auth_token;
    std::vector<std::pair<std::string, std::string>> headers;
    std::optional<bool> allow_insecure_http;
    bool auto_update = false;  // policy flag; check never auto-downloads or applies
};

// Typed release metadata supplied directly by an application that queries its
// own backend API (no Distributor JSON format required).
struct RemoteReleaseInput {
    std::string version;
    std::string download_url;
    std::string sha256;
    std::string signature;          // optional base64 Ed25519 signature
    std::string key_id;             // optional hex SHA-256 key id
    std::uint64_t download_size = 0;
    std::string notes;
    std::string notes_url;
    bool mandatory = false;
    std::string min_app_version;
    std::string min_os_version;
    std::string current_version;    // optional override
    std::string platform;           // optional override ("linux","windows","macos","ios","android","web")
    std::string arch;               // optional override
    int in_app_install_supported = -1;  // -1: auto-detect, 0: false (check-only), 1: true
    std::optional<std::string> auth_token;
    std::vector<std::pair<std::string, std::string>> headers;
    // Optional incremental binary delta (.distdelta) from current version.
    // When supplied alongside full `download_url`, download() tries the delta
    // first and automatically falls back to the full `.distpkg` on any error.
    std::string delta_url;
    std::string delta_sha256;
    std::uint64_t delta_size = 0;
    std::string delta_from_version;
};

struct InstallInfo {
    std::string app_id;
    std::string app_name;
    std::string version;
    std::string channel;
    std::string os;
    std::string arch;
    stdfs::path root;
    std::string source_url;
    std::optional<std::string> pending;
    bool in_trial = false;
    std::string last_known_good;
    bool self_update_supported = true;
    std::string last_error;
    std::string install_kind = "distributor";
    bool auto_update = false;
    std::string cli_name;     // optional installed CLI command name (empty if none)
    std::string cli_bin_dir;  // optional <install_root>/bin directory containing the CLI shim
};

struct UpdateInfo {
    bool available = false;  // has_update
    std::string version;
    std::string notes;
    std::string notes_url;
    bool mandatory = false;
    std::uint64_t download_size = 0;
    std::uint64_t metadata_version = 0;
    package::Artifact artifact;                        // full package (always present when available)
    std::optional<package::Artifact> delta_artifact;   // matching delta from current version, if offered
    bool using_delta = false;
    std::string current_version;
    std::string download_url;
    bool in_app_install_supported = false;
    std::vector<std::pair<std::string, std::string>> request_headers;

    [[nodiscard]] bool has_update() const noexcept { return available; }
};

struct ApplyOptions {
    bool restart = true;
    std::vector<std::string> restart_args;
    // How long the updater waits for this process to exit before giving up
    // (it never kills the application).
    std::chrono::seconds exit_timeout{120};
};

struct UninstallCallOptions {
    bool remove_desktop_integration = true;
    std::chrono::seconds exit_timeout{120};
};

class UpdateClient {
public:
    [[nodiscard]] static Result<std::unique_ptr<UpdateClient>> open(const ClientOptions& options);

    [[nodiscard]] Result<InstallInfo> info() const;
    [[nodiscard]] Result<UpdateInfo> check(const CancelToken& cancel);
    [[nodiscard]] Result<UpdateInfo> check(const CheckOptions& options, const CancelToken& cancel);
    // Evaluates release parameters fetched by the calling app from its own API
    // (without requiring Distributor's manifest.json / release.<ch>.json).
    [[nodiscard]] Result<UpdateInfo> evaluate_remote_release(const RemoteReleaseInput& input);
    // Downloads (resumable), verifies and stages `update`; afterwards the
    // update is "pending" and is activated by apply() or the next launch.
    [[nodiscard]] Result<> download(const UpdateInfo& update, const UpdateProgressFn& progress,
                                    const CancelToken& cancel);
    // Hands the pending update to the native updater, which waits for this
    // process to exit. The caller is responsible for exiting afterwards.
    [[nodiscard]] Result<> apply(const ApplyOptions& options);
    // Hands uninstallation to the native updater, which waits for this process
    // to exit and removes only the installation root (never user data).
    [[nodiscard]] Result<> uninstall(const UninstallCallOptions& options = {});
    [[nodiscard]] Result<bool> mark_healthy();
    [[nodiscard]] Result<std::string> rollback();
    // Auto-update policy is OFF (false) by default; callers decide when to check/update.
    [[nodiscard]] Result<bool> auto_update() const;
    [[nodiscard]] Result<> set_auto_update(bool enabled);
    // Isolated user data / config / cache directories guaranteed outside install_root.
    [[nodiscard]] Result<UserPaths> user_paths() const;
    [[nodiscard]] const Layout& layout() const noexcept { return layout_; }

private:
    UpdateClient(Layout layout, ClientOptions options, bool check_only, std::optional<InstallState> synthetic_state,
                 std::optional<stdfs::path> bundled_updater = std::nullopt,
                 std::optional<stdfs::path> bundled_root_json = std::nullopt)
        : layout_(std::move(layout)),
          options_(std::move(options)),
          check_only_(check_only),
          synthetic_state_(std::move(synthetic_state)),
          bundled_updater_(std::move(bundled_updater)),
          bundled_root_json_(std::move(bundled_root_json)) {}
    Result<InstallState> current_state() const;
    Result<package::Root> resolve_trust_root(const InstallState& s) const;
    std::vector<std::pair<std::string, std::string>> merge_headers(
        const std::optional<std::string>& auth_token,
        const std::vector<std::pair<std::string, std::string>>& extra) const;
    Result<package::Root> refresh_root(const CancelToken& cancel, const std::string& base,
                                       const std::vector<std::pair<std::string, std::string>>& headers,
                                       bool allow_insecure_http);
    Result<UpdateInfo> check_server_manifest(const InstallState& s, const std::optional<package::Root>& root,
                                             const std::string& manifest_url, bool can_install_in_app,
                                             const std::vector<std::pair<std::string, std::string>>& headers,
                                             bool allow_insecure_http, const CancelToken& cancel);
    std::string source_url(const InstallState& s) const;
    std::string channel(const InstallState& s) const;
    void log(LogLevel level, std::string_view message) const;

    Layout layout_;
    ClientOptions options_;
    bool check_only_ = false;
    std::optional<InstallState> synthetic_state_;
    std::optional<stdfs::path> bundled_updater_;
    std::optional<stdfs::path> bundled_root_json_;
    mutable std::mutex mutex_;
};

// Base directory URL of a repository given either the base itself or a URL
// to a file in it.
[[nodiscard]] std::string repository_file(std::string_view base, std::string_view relative);

}  // namespace distributor::core
