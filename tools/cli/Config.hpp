// SPDX-License-Identifier: MIT
// distributor.yaml project configuration.
#pragma once

#include "foundation/Error.hpp"

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace distributor::cli {

struct CliConfig {
    std::string name;       // command name (e.g. "minicut"); defaults to stem of entry
    std::string entry;      // relative path to CLI binary inside build output
    bool disabled = false;  // explicit opt-out (cli: false / enabled: false)
};

struct TargetConfig {
    std::vector<std::string> formats;          // distpkg, setup, tar.zst, zip, deb, rpm, sqfs, appimage, dmg, pkg
    std::vector<std::string> archs;            // e.g. [arm64, x64, universal] on macos
    std::string input;                         // single-arch prebuilt output directory override
    std::map<std::string, std::string> inputs; // per-arch input directories (arm64, x64, universal)
    std::string entry;                         // entry executable override
    std::string icon;                          // per-OS icon override (.ico / .icns / .png / .svg)
    std::optional<CliConfig> cli;              // per-OS optional CLI override (or explicit disable)
    std::optional<std::vector<std::string>> url_schemes;  // per-OS custom URL scheme override (empty [] disables)
    std::string default_install_dir;           // optional per-OS default installation directory template
    std::string on_conflict;                   // macOS universal merge policy: fail | arm64 | x64
    std::string lipo;                          // optional lipo executable path (default /usr/bin/lipo)
};

struct Config {
    std::filesystem::path file;
    std::filesystem::path project_dir;

    std::string app_id;
    std::string app_name;
    std::string version;
    std::string publisher;
    std::string entry;  // main executable, relative to the build output
    std::string icon;   // optional, relative to the build output
    std::optional<CliConfig> cli;  // optional companion CLI configuration
    std::vector<std::string> url_schemes;  // optional custom URL schemes (deep linking, e.g. [myapp])

    std::string build_provider = "prebuilt";  // flutter | cmake | custom | prebuilt
    std::string build_mode = "release";
    std::vector<std::string> build_command;   // custom provider
    std::string build_dir = "build";          // cmake provider
    std::string build_output;                 // directory with the built application

    std::map<std::string, TargetConfig> targets;

    std::string channel = "stable";
    std::string repository_url;  // where installed apps look for updates
    int metadata_expiry_days = 30;
    int root_expiry_days = 365;
    // Optional non-installer / store links emitted into manifest.json (e.g. ios, android, web).
    std::map<std::string, std::string> external_platforms;

    std::string release_key = "keys/release.key";
    std::string root_key = "keys/root.key";
    std::string root_metadata = "keys/root.json";

    // Optional OS-level code signing (macOS codesign/notarytool/stapler, Windows signtool).
    std::string macos_identity;
    std::string macos_installer_identity;
    std::string macos_entitlements;
    std::string macos_keychain;
    std::string macos_notary_profile;
    std::string macos_notary_key;
    std::string macos_notary_key_id;
    std::string macos_notary_issuer;
    std::string macos_apple_id;
    std::string macos_team_id;
    std::string macos_password_env;
    std::string windows_signtool = "signtool.exe";
    std::string windows_cert_file;
    std::string windows_cert_thumbprint;
    std::string windows_cert_subject;
    std::string windows_timestamp_url = "http://timestamp.digicert.com";
    std::string windows_password_env;

    std::string output_dir = "dist";
    std::string repository_dir = "dist/repository";
    std::string publish_provider = "local";
    std::string publish_path;

    std::string artifact_name;  // optional release filename prefix (defaults to sanitized app.name)
    int zstd_level = 19;

    // Optional interactive installer preferences embedded into setup.json.
    bool allow_custom_install_dir = true;
    std::string default_install_dir;
};

[[nodiscard]] bool is_valid_artifact_name(std::string_view name) noexcept;
[[nodiscard]] std::string sanitize_artifact_name(std::string_view raw);
[[nodiscard]] std::string default_artifact_name(std::string_view app_id, std::string_view app_name,
                                                std::string_view explicit_name = {});
[[nodiscard]] Result<Config> load_config(const std::filesystem::path& file);
[[nodiscard]] std::string config_template(std::string_view app_id, std::string_view name);
[[nodiscard]] Result<> validate_config(const Config& config);

}  // namespace distributor::cli
