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
    std::string icon;               // icon path inside the package (optional)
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
};
[[nodiscard]] Result<> register_application(const DesktopEntry& entry);
[[nodiscard]] Result<> unregister_application(std::string_view app_id);
}  // namespace integration

}  // namespace distributor::core
