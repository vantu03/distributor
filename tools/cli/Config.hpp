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

struct TargetConfig {
    std::vector<std::string> formats;  // distpkg, setup, tar.zst
    std::string input;                 // prebuilt output directory override
    std::string entry;                 // entry executable override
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

    std::string release_key = "keys/release.key";
    std::string root_key = "keys/root.key";
    std::string root_metadata = "keys/root.json";

    std::string output_dir = "dist";
    std::string repository_dir = "dist/repository";
    std::string publish_provider = "local";
    std::string publish_path;

    int zstd_level = 19;
};

[[nodiscard]] Result<Config> load_config(const std::filesystem::path& file);
[[nodiscard]] std::string config_template(std::string_view app_id, std::string_view name);
[[nodiscard]] Result<> validate_config(const Config& config);

}  // namespace distributor::cli
