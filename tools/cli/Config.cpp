// SPDX-License-Identifier: MIT
#include "Config.hpp"

#include "core/State.hpp"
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

Result<std::optional<CliConfig>> parse_cli_node(const YAML::Node& parent, std::string_view context) {
    const YAML::Node n = parent["cli"];
    if (!n) return std::optional<CliConfig>{};
    if (n.IsNull()) return std::optional<CliConfig>{CliConfig{"", "", true}};
    if (n.IsScalar()) {
        const std::string val = n.as<std::string>();
        if (val == "false" || val == "off" || val == "none") {
            return std::optional<CliConfig>{CliConfig{"", "", true}};
        }
        return fail(Errc::invalid_argument, std::string(context) + ".cli must be a mapping ({name, entry}) or false");
    }
    if (!n.IsMap()) {
        return fail(Errc::invalid_argument, std::string(context) + ".cli must be a mapping ({name, entry}) or false");
    }
    CliConfig cli;
    bool enabled = true;
    read(n, "enabled", enabled);
    if (!enabled) {
        cli.disabled = true;
        return std::optional<CliConfig>{cli};
    }
    read(n, "name", cli.name);
    read(n, "entry", cli.entry);
    return std::optional<CliConfig>{cli};
}

Result<std::optional<std::vector<std::string>>> parse_url_schemes_node(const YAML::Node& parent,
                                                                       std::string_view context) {
    const YAML::Node n = parent["url_schemes"];
    if (!n) return std::optional<std::vector<std::string>>{};
    if (n.IsNull()) return std::optional<std::vector<std::string>>{std::vector<std::string>{}};
    std::vector<std::string> raw;
    if (n.IsSequence()) {
        for (const auto& item : n) {
            if (!item.IsScalar()) {
                return fail(Errc::invalid_argument,
                            std::string(context) + ".url_schemes entries must be strings");
            }
            raw.push_back(item.as<std::string>());
        }
    } else if (n.IsScalar()) {
        const std::string val = n.as<std::string>();
        if (val == "false" || val == "off" || val == "none") {
            return std::optional<std::vector<std::string>>{std::vector<std::string>{}};
        }
        raw.push_back(val);
    } else {
        return fail(Errc::invalid_argument,
                    std::string(context) + ".url_schemes must be a list of scheme names (e.g. [myapp])");
    }
    DIST_ASSIGN(auto normalized, package::normalize_url_schemes(raw));
    return std::optional<std::vector<std::string>>{std::move(normalized)};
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
        static const std::set<std::string> known = {"app",     "build",   "targets", "updates", "signing",
                                                    "publish", "output",  "package", "install"};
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
            DIST_ASSIGN(c.cli, parse_cli_node(app, "app"));
            DIST_ASSIGN(auto app_schemes, parse_url_schemes_node(app, "app"));
            if (app_schemes) c.url_schemes = std::move(*app_schemes);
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
                if (const auto a = v["archs"]; a && !a.IsNull()) {
                    if (a.IsSequence()) tc.archs = a.as<std::vector<std::string>>();
                    else if (a.IsScalar()) tc.archs = {a.as<std::string>()};
                    else return fail(Errc::invalid_argument, "targets.<os>.archs must be a list of architectures");
                }
                read(v, "input", tc.input);
                if (const auto ins = v["inputs"]; ins && !ins.IsNull()) {
                    if (!ins.IsMap()) {
                        return fail(Errc::invalid_argument, "targets.<os>.inputs must be a mapping of arch -> path");
                    }
                    for (const auto& ikv : ins) {
                        tc.inputs[ikv.first.as<std::string>()] = ikv.second.as<std::string>();
                    }
                }
                read(v, "entry", tc.entry);
                read(v, "icon", tc.icon);
                DIST_ASSIGN(tc.cli, parse_cli_node(v, "targets." + kv.first.as<std::string>()));
                DIST_ASSIGN(tc.url_schemes, parse_url_schemes_node(v, "targets." + kv.first.as<std::string>()));
                read(v, "default_install_dir", tc.default_install_dir);
                read(v, "on_conflict", tc.on_conflict);
                read(v, "lipo", tc.lipo);
                c.targets[kv.first.as<std::string>()] = std::move(tc);
            }
        }
        if (const auto u = root["updates"]) {
            read(u, "channel", c.channel);
            read(u, "repository", c.repository_url);
            read(u, "metadata_expiry_days", c.metadata_expiry_days);
            read(u, "root_expiry_days", c.root_expiry_days);
            if (const auto ext = u["external_platforms"]; ext && ext.IsMap()) {
                for (const auto& kv : ext) {
                    c.external_platforms[kv.first.as<std::string>()] = kv.second.as<std::string>();
                }
            }
        }
        if (const auto s = root["signing"]) {
            read(s, "release_key", c.release_key);
            read(s, "root_key", c.root_key);
            read(s, "root_metadata", c.root_metadata);
            read(s, "macos_identity", c.macos_identity);
            read(s, "macos_installer_identity", c.macos_installer_identity);
            read(s, "macos_entitlements", c.macos_entitlements);
            read(s, "macos_keychain", c.macos_keychain);
            read(s, "macos_notary_profile", c.macos_notary_profile);
            read(s, "macos_notary_key", c.macos_notary_key);
            read(s, "macos_notary_key_id", c.macos_notary_key_id);
            read(s, "macos_notary_issuer", c.macos_notary_issuer);
            read(s, "macos_apple_id", c.macos_apple_id);
            read(s, "macos_team_id", c.macos_team_id);
            read(s, "macos_password_env", c.macos_password_env);
            read(s, "windows_signtool", c.windows_signtool);
            read(s, "windows_cert_file", c.windows_cert_file);
            read(s, "windows_cert_thumbprint", c.windows_cert_thumbprint);
            read(s, "windows_cert_subject", c.windows_cert_subject);
            read(s, "windows_timestamp_url", c.windows_timestamp_url);
            read(s, "windows_password_env", c.windows_password_env);
        }
        if (const auto p = root["publish"]) {
            read(p, "provider", c.publish_provider);
            read(p, "path", c.publish_path);
        }
        if (const auto o = root["output"]) {
            read(o, "dir", c.output_dir);
            read(o, "repository", c.repository_dir);
        }
        if (const auto p = root["package"]) {
            read(p, "zstd_level", c.zstd_level);
            read(p, "artifact_name", c.artifact_name);
        }
        if (const auto ins = root["install"]) {
            if (!ins.IsMap()) return fail(Errc::invalid_argument, "install section must be a mapping");
            read(ins, "allow_custom_dir", c.allow_custom_install_dir);
            read(ins, "default_dir", c.default_install_dir);
        }
    } catch (const YAML::Exception& e) {
        return fail(Errc::invalid_argument, std::format("{}: {}", fs::to_utf8(file), e.what()));
    }
    DIST_TRY(validate_config(c));
    return c;
}

bool is_valid_artifact_name(std::string_view name) noexcept {
    if (name.empty() || name.size() > 128 || name.front() == '.' || name.front() == '-' || name.back() == '.') {
        return false;
    }
    if (name.find("..") != std::string_view::npos) return false;
    for (const char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
                        c == '-' || c == '_';
        if (!ok) return false;
    }
    return true;
}

std::string sanitize_artifact_name(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    bool prev_dash = false;
    for (const char c : raw) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                        c == '.';
        if (ok) {
            if (c == '.' && !out.empty() && out.back() == '.') continue;
            out.push_back(c);
            prev_dash = false;
        } else if (c == '-' || c == ' ' || c == '\t' || c == '/' || c == '\\') {
            if (!out.empty() && !prev_dash) {
                out.push_back('-');
                prev_dash = true;
            }
        }
    }
    while (!out.empty() && (out.front() == '.' || out.front() == '-')) out.erase(out.begin());
    while (!out.empty() && (out.back() == '.' || out.back() == '-')) out.pop_back();
    if (out.size() > 128) out.resize(128);
    while (!out.empty() && (out.back() == '.' || out.back() == '-')) out.pop_back();
    return out;
}

std::string default_artifact_name(std::string_view app_id, std::string_view app_name, std::string_view explicit_name) {
    if (!explicit_name.empty()) {
        if (is_valid_artifact_name(explicit_name)) return std::string(explicit_name);
        if (auto clean = sanitize_artifact_name(explicit_name); !clean.empty()) return clean;
    }
    if (!app_name.empty()) {
        if (auto clean = sanitize_artifact_name(app_name); !clean.empty()) return clean;
    }
    if (!app_id.empty()) {
        const auto dot = app_id.rfind('.');
        const std::string_view tail = (dot != std::string_view::npos && dot + 1 < app_id.size())
                                          ? app_id.substr(dot + 1)
                                          : app_id;
        if (auto clean = sanitize_artifact_name(tail); !clean.empty()) return clean;
    }
    return std::string(app_id);
}

Result<> validate_config(const Config& c) {
    if (!package::is_valid_app_id(c.app_id)) {
        return fail(Errc::invalid_argument, "app.id must contain only [A-Za-z0-9._-] (e.g. com.example.app or myapp)");
    }
    if (!c.artifact_name.empty() && !is_valid_artifact_name(c.artifact_name)) {
        return fail(Errc::invalid_argument,
                    std::format("package.artifact_name '{}' is invalid (use [A-Za-z0-9._-])", c.artifact_name));
    }
    if (!c.version.empty() && !Version::parse(c.version)) return fail(Errc::invalid_argument, "app.version is not SemVer");
    static const std::set<std::string> providers = {"flutter", "cmake", "custom", "prebuilt"};
    if (!providers.contains(c.build_provider)) return fail(Errc::invalid_argument, "build.provider must be flutter, cmake, custom or prebuilt");
    if (c.build_provider == "custom" && c.build_command.empty()) {
        return fail(Errc::invalid_argument, "build.command is required for the custom provider");
    }
    auto validate_cli = [](const std::optional<CliConfig>& cli, std::string_view ctx) -> Result<> {
        if (!cli || cli->disabled) return {};
        if (!cli->name.empty() && !core::is_valid_cli_name(cli->name)) {
            return fail(Errc::invalid_argument,
                        std::format("{}.cli.name '{}' is invalid (use [a-zA-Z0-9._-]+)", ctx, cli->name));
        }
        if (cli->entry.empty() && !cli->name.empty()) {
            return fail(Errc::invalid_argument, std::format("{}.cli.entry is required when cli.name is set", ctx));
        }
        return {};
    };
    DIST_TRY(validate_cli(c.cli, "app"));
    DIST_TRY(package::normalize_url_schemes(c.url_schemes));
    static const std::set<std::string> formats = {"distpkg", "setup", "tar.zst", "zip", "deb",
                                                  "rpm",     "sqfs",  "appimage", "dmg", "pkg"};
    for (const auto& [os, t] : c.targets) {
        if (!platform::is_supported_os(os)) return fail(Errc::invalid_argument, "unknown target OS " + os);
        DIST_TRY(validate_cli(t.cli, "targets." + os));
        if (t.url_schemes) DIST_TRY(package::normalize_url_schemes(*t.url_schemes));
        for (const auto& f : t.formats) {
            if (!formats.contains(f)) {
                return fail(Errc::unsupported,
                            std::format("format '{}' for {} is not implemented (available: distpkg, setup, tar.zst, zip, deb, rpm, sqfs, appimage, dmg, pkg)",
                                        f, os));
            }
        }
        for (const auto& arch : t.archs) {
            if (arch != "all" && !platform::is_supported_package_arch(os, arch)) {
                return fail(Errc::invalid_argument, std::format("unsupported architecture '{}' for target {}", arch, os));
            }
        }
        for (const auto& [arch, _] : t.inputs) {
            if (!platform::is_supported_package_arch(os, arch)) {
                return fail(Errc::invalid_argument,
                            std::format("unsupported architecture '{}' in targets.{}.inputs", arch, os));
            }
        }
        if (!t.on_conflict.empty() && t.on_conflict != "fail" && t.on_conflict != "arm64" &&
            t.on_conflict != "prefer_arm64" && t.on_conflict != "x64" && t.on_conflict != "prefer_x64") {
            return fail(Errc::invalid_argument,
                        std::format("invalid targets.{}.on_conflict '{}' (expected fail, arm64, or x64)", os,
                                    t.on_conflict));
        }
    }
    if (!package::is_valid_channel(c.channel)) return fail(Errc::invalid_argument, "updates.channel is invalid");
    if (c.metadata_expiry_days < 1 || c.metadata_expiry_days > 3650) return fail(Errc::invalid_argument, "updates.metadata_expiry_days out of range");
    if (c.zstd_level < 1 || c.zstd_level > 22) return fail(Errc::invalid_argument, "package.zstd_level must be 1..22");
    auto validate_dir_tmpl = [](std::string_view tmpl, std::string_view ctx) -> Result<> {
        if (tmpl.empty()) return {};
        if (tmpl.find('\0') != std::string_view::npos || tmpl.find("..") != std::string_view::npos) {
            return fail(Errc::unsafe_path, std::format("{} must not contain '..' or control characters", ctx));
        }
        return {};
    };
    DIST_TRY(validate_dir_tmpl(c.default_install_dir, "install.default_dir"));
    for (const auto& [os, t] : c.targets) {
        DIST_TRY(validate_dir_tmpl(t.default_install_dir, "targets." + os + ".default_install_dir"));
    }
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
