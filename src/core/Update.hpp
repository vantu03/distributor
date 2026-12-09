// SPDX-License-Identifier: MIT
// In-application update client: check, download, verify, stage, apply.
#pragma once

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
    std::optional<std::string> source_url;    // override the installed repository URL
    std::optional<std::string> channel;       // override the installed channel
    bool allow_insecure_http = false;         // plain http:// to non-loopback hosts
    std::shared_ptr<Logger> logger;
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
};

struct UpdateInfo {
    bool available = false;
    std::string version;
    std::string notes;
    std::string notes_url;
    bool mandatory = false;
    std::uint64_t download_size = 0;
    std::uint64_t metadata_version = 0;
    package::Artifact artifact;                        // full package (always present when available)
    std::optional<package::Artifact> delta_artifact;   // matching delta from current version, if offered
    bool using_delta = false;
};

struct ApplyOptions {
    bool restart = true;
    std::vector<std::string> restart_args;
    // How long the updater waits for this process to exit before giving up
    // (it never kills the application).
    std::chrono::seconds exit_timeout{120};
};

class UpdateClient {
public:
    [[nodiscard]] static Result<std::unique_ptr<UpdateClient>> open(const ClientOptions& options);

    [[nodiscard]] Result<InstallInfo> info() const;
    [[nodiscard]] Result<UpdateInfo> check(const CancelToken& cancel);
    // Downloads (resumable), verifies and stages `update`; afterwards the
    // update is "pending" and is activated by apply() or the next launch.
    [[nodiscard]] Result<> download(const UpdateInfo& update, const ProgressFn& progress, const CancelToken& cancel);
    // Hands the pending update to the native updater, which waits for this
    // process to exit. The caller is responsible for exiting afterwards.
    [[nodiscard]] Result<> apply(const ApplyOptions& options);
    [[nodiscard]] Result<bool> mark_healthy();
    [[nodiscard]] Result<std::string> rollback();
    [[nodiscard]] const Layout& layout() const noexcept { return layout_; }

private:
    UpdateClient(Layout layout, ClientOptions options) : layout_(std::move(layout)), options_(std::move(options)) {}
    Result<package::Root> refresh_root(const CancelToken& cancel, const std::string& base);
    std::string source_url(const InstallState& s) const;
    std::string channel(const InstallState& s) const;
    void log(LogLevel level, std::string_view message) const;

    Layout layout_;
    ClientOptions options_;
    mutable std::mutex mutex_;
};

// Base directory URL of a repository given either the base itself or a URL
// to a file in it.
[[nodiscard]] std::string repository_file(std::string_view base, std::string_view relative);

}  // namespace distributor::core
