// SPDX-License-Identifier: MIT
#include "Config.hpp"

#include "foundation/Fs.hpp"
#include "foundation/Runtime.hpp"
#include "foundation/Version.hpp"
#include "package/Metadata.hpp"

#include <yaml-cpp/yaml.h>

#include <format>
#include <set>

namespace distributor::cli {

namespace {

template <typename T>
void read(const YAML::Node& node, const char* key, T& out) {
    if (const YAML::Node v = node[key]; v && !v.IsNull()) out = v.as<T>();
}

}  // namespace

Result<Config> load_config(const std::filesystem::path& file) {
    DIST_ASSIGN(const std::string text, fs::read_file(file, 1u << 20));
    Config c;
    c.file = file;
    std::error_code ec;
    c.project_dir = std::filesystem::absolute(file, ec).parent_path();
    try {
        const YAML::Node root = YAML::Load(text);
        if (!root.IsMap()) return fail(Errc::invalid_argument, fs::to_utf8(file) + ": top level must be a mapping");
        static const std::set<std::string> known = {"app", "build", "targets", "updates", "signing", "publish", "output", "package"};
        for (const auto& kv : root) {
            const auto key = kv.first.as<std::string>();
            if (!known.contains(key)) return fail(Errc::invalid_argument, std::format("{}: unknown section '{}'", fs::to_utf8(file), key));
        }
        if (const auto app = root["app"]) {
            read(app, "id", c.app_id);
            read(app, "name", c.app_name);
            read(app, "version", c.version);
            read(app, "publisher", c.publisher);
            read(app, "entry", c.entry);
            read(app, "icon", c.icon);
        }
        if (const auto b = root["build"]) {
            read(b, "provider", c.build_provider);
            read(b, "mode", c.build_mode);
            read(b, "dir", c.build_dir);
            read(b, "output", c.build_output);
            if (const auto cmd = b["command"]) {
                if (cmd.IsSequence()) c.build_command = cmd.as<std::vector<std::string>>();
                else return fail(Errc::invalid_argument, "build.command must be a list of arguments (no shell)");
            }
        }
        if (const auto t = root["targets"]) {
            for (const auto& kv : t) {
                TargetConfig tc;
                const YAML::Node v = kv.second;
                if (const auto f = v["formats"]) tc.formats = f.as<std::vector<std::string>>();
                read(v, "input", tc.input);
                read(v, "entry", tc.entry);
                c.targets[kv.first.as<std::string>()] = std::move(tc);
            }
        }
        if (const auto u = root["updates"]) {
            read(u, "channel", c.channel);
            read(u, "repository", c.repository_url);
            read(u, "metadata_expiry_days", c.metadata_expiry_days);
            read(u, "root_expiry_days", c.root_expiry_days);
        }
        if (const auto s = root["signing"]) {
            read(s, "release_key", c.release_key);
            read(s, "root_key", c.root_key);
            read(s, "root_metadata", c.root_metadata);
        }
        if (const auto p = root["publish"]) {
            read(p, "provider", c.publish_provider);
            read(p, "path", c.publish_path);
        }
        if (const auto o = root["output"]) {
            read(o, "dir", c.output_dir);
            read(o, "repository", c.repository_dir);
        }
        if (const auto p = root["package"]) read(p, "zstd_level", c.zstd_level);
    } catch (const YAML::Exception& e) {
        return fail(Errc::invalid_argument, std::format("{}: {}", fs::to_utf8(file), e.what()));
    }
    DIST_TRY(validate_config(c));
    return c;
}

Result<> validate_config(const Config& c) {
    if (!package::is_valid_app_id(c.app_id)) return fail(Errc::invalid_argument, "app.id must be a reverse-DNS identifier");
    if (!c.version.empty() && !Version::parse(c.version)) return fail(Errc::invalid_argument, "app.version is not SemVer");
    static const std::set<std::string> providers = {"flutter", "cmake", "custom", "prebuilt"};
    if (!providers.contains(c.build_provider)) return fail(Errc::invalid_argument, "build.provider must be flutter, cmake, custom or prebuilt");
    if (c.build_provider == "custom" && c.build_command.empty()) {
        return fail(Errc::invalid_argument, "build.command is required for the custom provider");
    }
    static const std::set<std::string> formats = {"distpkg", "setup", "tar.zst", "deb", "rpm", "sqfs", "appimage"};
    for (const auto& [os, t] : c.targets) {
        if (!platform::is_supported_os(os)) return fail(Errc::invalid_argument, "unknown target OS " + os);
        for (const auto& f : t.formats) {
            if (!formats.contains(f)) {
                return fail(Errc::unsupported, std::format("format '{}' for {} is not implemented (available: distpkg, setup, tar.zst, deb, rpm, sqfs, appimage)", f, os));
            }
        }
    }
    if (!package::is_valid_channel(c.channel)) return fail(Errc::invalid_argument, "updates.channel is invalid");
    if (c.metadata_expiry_days < 1 || c.metadata_expiry_days > 3650) return fail(Errc::invalid_argument, "updates.metadata_expiry_days out of range");
    if (c.zstd_level < 1 || c.zstd_level > 22) return fail(Errc::invalid_argument, "package.zstd_level must be 1..22");
    return {};
}

std::string config_template(std::string_view app_id, std::string_view name) {
    return std::format(R"(# Distributor project configuration. Reference: docs/cli.md
app:
  id: {0}
  name: {1}
  version: 1.0.0
  publisher: Example Publisher
  entry: {2}            # main executable, relative to the build output

build:
  provider: prebuilt   # flutter | cmake | custom | prebuilt
  mode: release
  output: build/release

targets:
  linux:
    formats: [distpkg, setup, tar.zst]

updates:
  channel: stable
  repository: https://downloads.example.com/{0}/   # base URL of the release repository
  metadata_expiry_days: 30

signing:
  release_key: keys/release.key   # never commit secret keys
  root_key: keys/root.key
  root_metadata: keys/root.json

output:
  dir: dist
  repository: dist/repository

publish:
  provider: local
  path: /srv/www/downloads/{0}
)",
                       app_id, name, name.empty() ? std::string("app") : std::string(name));
}

}  // namespace distributor::cli
