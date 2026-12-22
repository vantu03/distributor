// SPDX-License-Identifier: MIT
#include "core/Update.hpp"

#include "foundation/Crypto.hpp"
#include "foundation/Process.hpp"
#include "package/CodeSign.hpp"
#include "package/Delta.hpp"
#include "package/Package.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#if defined(__APPLE__) || defined(__linux__)
#include <sys/statvfs.h>
#include <unistd.h>
#endif
#if defined(__APPLE__)
#include <sys/xattr.h>
#endif

namespace distributor::core {

namespace {

constexpr std::size_t max_metadata_bytes = 16u << 20;
constexpr int max_root_rotations_per_check = 32;

bool is_missing(const Error& e) {
    return e.code == Errc::not_found || (e.code == Errc::http_status && (e.native == 404 || e.native == 403));
}

bool is_direct_manifest_url(std::string_view url) {
    std::string_view clean = url;
    if (const auto q = clean.find_first_of("?#"); q != std::string_view::npos) clean = clean.substr(0, q);
    return clean.ends_with(".json");
}

#if defined(__APPLE__)
bool is_macos_app_sandboxed() noexcept {
    // macOS launchd/Seatbelt sets APP_SANDBOX_CONTAINER_ID for every App-Sandboxed
    // process. Sandboxed apps cannot execute copied helper binaries from their
    // container (kernel denies process-exec* with QTN_FLAG_SANDBOX 0x0086) nor
    // atomically replace /Applications/<App>.app outside the container.
    if (auto cid = platform::env("APP_SANDBOX_CONTAINER_ID"); cid && !cid->empty()) {
        return true;
    }
    if (auto home = platform::env("HOME"); home && home->find("/Library/Containers/") != std::string::npos) {
        return true;
    }
    return false;
}
#endif

bool platform_supports_self_update() noexcept {
#if defined(__APPLE__)
    return net::https_supported() && !is_macos_app_sandboxed();
#elif defined(__linux__) || defined(_WIN32)
    return net::https_supported();
#else
    return false;
#endif
}

#if defined(__APPLE__) || defined(__linux__)
bool is_read_only_filesystem(const stdfs::path& p) noexcept {
    struct statvfs sv{};
    if (::statvfs(p.c_str(), &sv) != 0) return false;
    return (sv.f_flag & ST_RDONLY) != 0;
}

bool is_executable_file(const stdfs::path& p) noexcept {
    std::error_code ec;
    return stdfs::is_regular_file(p, ec) && ::access(p.c_str(), X_OK) == 0;
}

std::optional<stdfs::path> find_bundled_updater_for_target(const stdfs::path& target) {
    if (auto env_up = platform::env("DISTRIBUTOR_UPDATER_PATH"); env_up && !env_up->empty()) {
        const stdfs::path p = fs::from_utf8(*env_up);
        if (is_executable_file(p)) return p;
    }
#if defined(__APPLE__)
    if (target.extension() == ".app") {
        for (const auto& cand : {target / "Contents" / "Helpers" / std::string(updater_basename),
                                 target / "Contents" / "MacOS" / std::string(updater_basename)}) {
            if (is_executable_file(cand)) return cand;
        }
    }
#endif
    const stdfs::path direct = target / std::string(updater_basename);
    if (is_executable_file(direct)) return direct;
    return std::nullopt;
}

std::optional<stdfs::path> find_bundled_root_for_target(const stdfs::path& target) {
    std::error_code ec;
#if defined(__APPLE__)
    if (target.extension() == ".app") {
        const stdfs::path p = target / "Contents" / "Resources" / "distributor-root.json";
        if (stdfs::is_regular_file(p, ec)) return p;
    }
#endif
    for (const auto& cand : {target / "distributor-root.json", target / "trust" / "root.json"}) {
        if (stdfs::is_regular_file(cand, ec)) return cand;
    }
    return std::nullopt;
}
#endif

#if defined(__APPLE__)
std::optional<stdfs::path> find_enclosing_app_bundle(const stdfs::path& exe) {
    std::error_code ec;
    stdfs::path p = stdfs::weakly_canonical(exe, ec);
    if (ec) p = exe;
    for (int depth = 0; depth < 16 && !p.empty(); ++depth) {
        if (p.extension() == ".app" && stdfs::is_regular_file(p / "Contents" / "Info.plist", ec)) {
            return p;
        }
        const auto parent = p.parent_path();
        if (parent == p) break;
        p = parent;
    }
    return std::nullopt;
}

std::string plist_xml_string(std::string_view xml, std::string_view key) {
    const std::string needle = std::format("<key>{}</key>", key);
    const auto kp = xml.find(needle);
    if (kp == std::string_view::npos) return {};
    const auto s1 = xml.find("<string>", kp + needle.size());
    const auto next_key = xml.find("<key>", kp + needle.size());
    if (s1 == std::string_view::npos || (next_key != std::string_view::npos && s1 > next_key)) return {};
    const auto s2 = xml.find("</string>", s1 + 8);
    if (s2 == std::string_view::npos) return {};
    return std::string(xml.substr(s1 + 8, s2 - (s1 + 8)));
}
#endif

}  // namespace

std::string repository_file(std::string_view base, std::string_view relative) {
    std::string b(base);
    if (!b.empty() && b.back() != '/') b.push_back('/');
    return net::resolve_url(b, relative);
}

void UpdateClient::log(LogLevel level, std::string_view message) const {
    if (options_.logger) options_.logger->log(level, message);
}

Result<InstallState> UpdateClient::current_state() const {
    if (check_only_ && synthetic_state_) return *synthetic_state_;
    return load_state(layout_);
}

Result<std::unique_ptr<UpdateClient>> UpdateClient::open(const ClientOptions& options) {
    DIST_TRY(crypto::initialize());
    Layout layout;
    bool have_root = false;
    if (options.install_root) {
        layout.root = *options.install_root;
        have_root = true;
    } else if (auto env_root = platform::env("DISTRIBUTOR_INSTALL_ROOT"); env_root && !env_root->empty()) {
        layout.root = fs::from_utf8(*env_root);
        have_root = true;
    } else if (auto exe = process::current_executable()) {
        if (auto discovered = discover_layout(*exe)) {
            layout = std::move(*discovered);
            have_root = true;
        }
    }

    std::optional<Error> explicit_root_err;
    if (have_root) {
        auto state = load_state(layout);
        if (state) {
            std::optional<stdfs::path> helper;
            std::optional<stdfs::path> bundled_root;
#if defined(__APPLE__) || defined(__linux__)
            if (!state->target_path.empty()) {
                const stdfs::path tp = fs::from_utf8(state->target_path);
                helper = find_bundled_updater_for_target(tp);
                bundled_root = find_bundled_root_for_target(tp);
            }
#endif
            return std::unique_ptr<UpdateClient>(new UpdateClient(std::move(layout), options, false, std::nullopt,
                                                                  std::move(helper), std::move(bundled_root)));
        }
        // Only fall through if caller provided current_version or we can discover an in-place bundle below.
        if (!options.current_version && !options.install_root) {
            return std::unexpected(state.error());
        }
        explicit_root_err = std::move(state.error());
    }

#if defined(__APPLE__)
    // Auto-detect standard macOS .app bundle installations (e.g. dragged from .dmg
    // to /Applications or ~/Applications, or installed via .pkg/.zip) so updates
    // download, verify, atomically swap via renamex_np, and relaunch right in-app.
    if (platform_supports_self_update()) {
        std::optional<stdfs::path> exe;
        if (auto env_exe = platform::env("DISTRIBUTOR_EXECUTABLE_PATH"); env_exe && !env_exe->empty()) {
            exe = fs::from_utf8(*env_exe);
        } else if (auto cur = process::current_executable()) {
            exe = *cur;
        }
        if (exe) {
            if (auto bundle = find_enclosing_app_bundle(*exe)) {
                const std::string bundle_utf8 = fs::to_utf8(*bundle);
                const stdfs::path parent = bundle->parent_path();
                const bool blocked_location = bundle_utf8.starts_with("/Volumes/") ||
                                              bundle_utf8.find("/AppTranslocation/") != std::string::npos;
                const bool parent_writable = !parent.empty() && ::access(parent.c_str(), W_OK) == 0;
                const bool can_elevate_applications =
                    !parent_writable && fs::to_utf8(parent) == "/Applications" && is_executable_file("/usr/bin/osascript");
                auto helper = find_bundled_updater_for_target(*bundle);
                auto bundled_root = find_bundled_root_for_target(*bundle);
                const bool have_trust =
                    options.trusted_root_metadata.has_value() || options.trusted_public_key_b64.has_value() ||
                    bundled_root.has_value();

                if (!blocked_location && !is_read_only_filesystem(parent) &&
                    (parent_writable || can_elevate_applications) && helper && have_trust) {
                    std::string plist_xml;
                    if (auto raw = fs::read_file(*bundle / "Contents" / "Info.plist", 1u << 20)) {
                        plist_xml = std::move(*raw);
                    }
                    std::string app_id = options.app_id.value_or("");
                    if (app_id.empty()) app_id = plist_xml_string(plist_xml, "CFBundleIdentifier");
                    std::string app_name = plist_xml_string(plist_xml, "CFBundleDisplayName");
                    if (app_name.empty()) app_name = plist_xml_string(plist_xml, "CFBundleName");
                    if (app_name.empty()) app_name = fs::to_utf8(bundle->stem());
                    std::string cur_ver_str = options.current_version.value_or("");
                    if (cur_ver_str.empty()) cur_ver_str = plist_xml_string(plist_xml, "CFBundleShortVersionString");

                    const auto parsed_ver = Version::parse(cur_ver_str);
                    if (package::is_valid_app_id(app_id) && parsed_ver) {
                        Result<stdfs::path> state_root =
                            options.install_root ? Result<stdfs::path>(*options.install_root)
                                                 : default_bundle_state_root(app_id);
                        if (state_root) {
                            Layout bl{*state_root};
                            if (fs::create_directories(bl.state_dir()) && fs::create_directories(bl.versions_dir()) &&
                                fs::create_directories(bl.cache_dir())) {
                                InstallState st;
                                if (auto prev = load_state(bl); prev && prev->app_id == app_id) {
                                    st = std::move(*prev);
                                }
                                st.app_id = app_id;
                                st.app_name = app_name;
                                st.channel = options.channel.value_or(st.channel.empty() ? "stable" : st.channel);
                                st.os = "macos";
                                st.arch = options.arch.value_or(std::string(platform::current_arch()));
                                st.launcher = fs::to_utf8(bundle->stem());
                                std::error_code rec;
                                stdfs::path canon_exe = stdfs::weakly_canonical(*exe, rec);
                                if (rec) canon_exe = *exe;
                                stdfs::path canon_parent = stdfs::weakly_canonical(parent, rec);
                                if (rec) canon_parent = parent;
                                st.entry = fs::to_utf8(canon_exe.lexically_relative(canon_parent));
                                if (options.source_url) st.source_url = *options.source_url;
                                st.install_kind = "distributor";
                                st.target_path = bundle_utf8;
                                st.current = parsed_ver->to_string();
                                if (st.last_known_good.empty()) st.last_known_good = st.current;
                                if (st.pending && *st.pending == st.current) st.pending.reset();
                                if (st.installed_at == 0) st.installed_at = platform::unix_now();
                                if (auto lk = lock_state(bl); lk && save_state(bl, st)) {
                                    return std::unique_ptr<UpdateClient>(
                                        new UpdateClient(std::move(bl), options, false, std::nullopt,
                                                         std::move(helper), std::move(bundled_root)));
                                }
                            }
                        }
                    }
                }
            }
        }
    }
#elif defined(__linux__)
    // Auto-detect Linux in-place installations (portable tar.zst directory or
    // .deb/.rpm /opt/<app_id> directory) when a bundled distributor-updater helper
    // sits alongside the executable, enabling direct in-app self-update (using
    // atomic user-level swap when writable, or pkexec elevation for /opt/<app_id>).
    if (platform_supports_self_update()) {
        std::optional<stdfs::path> exe;
        if (auto env_exe = platform::env("DISTRIBUTOR_EXECUTABLE_PATH"); env_exe && !env_exe->empty()) {
            exe = fs::from_utf8(*env_exe);
        } else if (auto cur = process::current_executable()) {
            exe = *cur;
        }
        if (exe) {
            std::error_code ec;
            stdfs::path canon_exe = stdfs::weakly_canonical(*exe, ec);
            if (ec) canon_exe = *exe;
            const stdfs::path app_dir = canon_exe.parent_path();
            const stdfs::path parent = app_dir.parent_path();
            auto helper = find_bundled_updater_for_target(app_dir);
            auto bundled_root = find_bundled_root_for_target(app_dir);
            const bool have_trust =
                options.trusted_root_metadata.has_value() || options.trusted_public_key_b64.has_value() ||
                bundled_root.has_value();
            const bool dir_writable = !app_dir.empty() && !parent.empty() &&
                                      ::access(app_dir.c_str(), W_OK) == 0 && ::access(parent.c_str(), W_OK) == 0;
            const bool has_gui_session =
                platform::env("DISPLAY").has_value() || platform::env("WAYLAND_DISPLAY").has_value();
            const bool can_pkexec =
                !dir_writable && has_gui_session && is_executable_file("/usr/bin/pkexec");

            if (helper && have_trust && !is_read_only_filesystem(app_dir) && (dir_writable || can_pkexec)) {
                // Read optional package-manager state (<app_dir>/state/install.json) if present.
                std::optional<InstallState> pkg_state;
                if (auto ps = load_state(Layout{app_dir}); ps) pkg_state = std::move(*ps);

                std::string app_id = options.app_id.value_or(pkg_state ? pkg_state->app_id : "");
                std::string app_name = pkg_state && !pkg_state->app_name.empty() ? pkg_state->app_name : app_id;
                std::string cur_ver_str = options.current_version.value_or(pkg_state ? pkg_state->current : "");
                const auto parsed_ver = Version::parse(cur_ver_str);

                if (package::is_valid_app_id(app_id) && parsed_ver) {
                    Result<stdfs::path> state_root =
                        options.install_root ? Result<stdfs::path>(*options.install_root)
                                             : default_bundle_state_root(app_id);
                    if (state_root) {
                        Layout bl{*state_root};
                        if (fs::create_directories(bl.state_dir()) && fs::create_directories(bl.versions_dir()) &&
                            fs::create_directories(bl.cache_dir())) {
                            InstallState st;
                            if (auto prev = load_state(bl); prev && prev->app_id == app_id) {
                                st = std::move(*prev);
                            }
                            st.app_id = app_id;
                            st.app_name = app_name;
                            st.channel = options.channel.value_or(st.channel.empty() ? "stable" : st.channel);
                            st.os = "linux";
                            st.arch = options.arch.value_or(
                                pkg_state && !pkg_state->arch.empty() ? pkg_state->arch : std::string(platform::current_arch()));
                            st.launcher = fs::to_utf8(canon_exe.stem());
                            st.entry = fs::to_utf8(canon_exe.filename());
                            if (options.source_url) st.source_url = *options.source_url;
                            st.install_kind = "distributor";
                            st.target_path = fs::to_utf8(app_dir);
                            st.current = parsed_ver->to_string();
                            if (st.last_known_good.empty()) st.last_known_good = st.current;
                            if (st.pending && *st.pending == st.current) st.pending.reset();
                            if (st.installed_at == 0) st.installed_at = platform::unix_now();
                            if (auto lk = lock_state(bl); lk && save_state(bl, st)) {
                                return std::unique_ptr<UpdateClient>(
                                    new UpdateClient(std::move(bl), options, false, std::nullopt,
                                                     std::move(helper), std::move(bundled_root)));
                            }
                        }
                    }
                }
            }
        }
    }
#endif

    if (options.current_version) {
        DIST_ASSIGN(const Version ver, Version::parse(*options.current_version));
        InstallState synthetic;
        synthetic.app_id = options.app_id.value_or("");
        if (!synthetic.app_id.empty() && !package::is_valid_app_id(synthetic.app_id)) {
            return fail(Errc::invalid_argument, "invalid app_id for check-only client");
        }
        synthetic.app_name = synthetic.app_id;
        synthetic.channel = options.channel.value_or("stable");
        synthetic.os = options.platform.value_or(std::string(platform::current_os()));
        synthetic.arch = options.arch.value_or(std::string(platform::current_arch()));
        synthetic.source_url = options.source_url.value_or("");
        synthetic.install_kind = "check_only";
        synthetic.current = ver.to_string();
        synthetic.last_known_good = ver.to_string();
        synthetic.auto_update = options.auto_update;
        return std::unique_ptr<UpdateClient>(new UpdateClient(Layout{}, options, true, std::move(synthetic)));
    }

    if (explicit_root_err) return std::unexpected(*explicit_root_err);
    return fail(Errc::not_installed, "no Distributor installation found (pass install_root or current_version)");
}

std::vector<std::pair<std::string, std::string>> UpdateClient::merge_headers(
    const std::optional<std::string>& auth_token,
    const std::vector<std::pair<std::string, std::string>>& extra) const {
    std::vector<std::pair<std::string, std::string>> merged = options_.headers;
    for (const auto& kv : extra) merged.push_back(kv);
    const auto& tok = auth_token && !auth_token->empty() ? auth_token : options_.auth_token;
    if (tok && !tok->empty()) {
        const bool has_auth = std::ranges::any_of(merged, [](const auto& kv) {
            std::string k = kv.first;
            std::ranges::transform(k, k.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return k == "authorization";
        });
        if (!has_auth) merged.emplace_back("Authorization", "Bearer " + *tok);
    }
    return merged;
}

std::string UpdateClient::source_url(const InstallState& s) const {
    return options_.source_url ? *options_.source_url : s.source_url;
}

std::string UpdateClient::channel(const InstallState& s) const {
    return options_.channel ? *options_.channel : s.channel;
}

Result<InstallInfo> UpdateClient::info() const {
    DIST_ASSIGN(const InstallState s, current_state());
    InstallInfo i;
    i.app_id = s.app_id;
    i.app_name = s.app_name;
    i.version = s.current;
    i.channel = channel(s);
    i.os = s.os;
    i.arch = s.arch;
    i.root = s.target_path.empty() ? layout_.root : fs::from_utf8(s.target_path);
    i.source_url = source_url(s);
    i.pending = s.pending;
    i.in_trial = !check_only_ && s.trial && s.trial->version == s.current;
    i.last_known_good = s.last_known_good;
    i.install_kind = s.install_kind;
    i.self_update_supported = !check_only_ && s.install_kind == "distributor" && platform_supports_self_update();
    i.last_error = s.last_error;
    i.auto_update = s.auto_update;
    i.cli_name = s.cli_name;
    if (!check_only_ && !s.cli_name.empty()) {
        std::error_code ec;
        if (stdfs::is_regular_file(layout_.cli_shim(s.cli_name), ec)) {
            i.cli_bin_dir = fs::to_utf8(layout_.bin_dir());
        }
    }
    return i;
}

Result<package::Root> UpdateClient::resolve_trust_root(const InstallState& s) const {
    std::error_code ec;
    if (!layout_.root.empty() && stdfs::is_regular_file(layout_.root_metadata(), ec)) {
        DIST_ASSIGN(const std::string root_text, fs::read_file(layout_.root_metadata(), 1u << 20));
        return package::verify_initial_root(root_text);
    }
    if (options_.trusted_root_metadata && !options_.trusted_root_metadata->empty()) {
        return package::verify_initial_root(*options_.trusted_root_metadata);
    }
    if (bundled_root_json_ && stdfs::is_regular_file(*bundled_root_json_, ec)) {
        DIST_ASSIGN(const std::string root_text, fs::read_file(*bundled_root_json_, 1u << 20));
        return package::verify_initial_root(root_text);
    }
    if (options_.trusted_public_key_b64 && !options_.trusted_public_key_b64->empty()) {
        DIST_ASSIGN(const auto pk, package::parse_public_key_b64(*options_.trusted_public_key_b64));
        const std::string kid = crypto::key_id(pk);
        package::Root synthetic;
        synthetic.version = 1;
        synthetic.expires = platform::unix_now() + 86400;
        synthetic.app_id = s.app_id;
        synthetic.keys.emplace(kid, pk);
        synthetic.root = {{kid}, 1};
        synthetic.release = {{kid}, 1};
        return synthetic;
    }
    return fail(Errc::untrusted, "no trusted root metadata or Ed25519 public key configured");
}

Result<package::Root> UpdateClient::refresh_root(const CancelToken& cancel, const std::string& base,
                                                 const std::vector<std::pair<std::string, std::string>>& headers,
                                                 bool allow_insecure_http) {
    std::string trusted_text;
    std::error_code ec;
    if (!check_only_ && !layout_.root.empty() && stdfs::is_regular_file(layout_.root_metadata(), ec)) {
        DIST_ASSIGN(trusted_text, fs::read_file(layout_.root_metadata(), 1u << 20));
    } else if (options_.trusted_root_metadata && !options_.trusted_root_metadata->empty()) {
        trusted_text = *options_.trusted_root_metadata;
    } else if (bundled_root_json_ && stdfs::is_regular_file(*bundled_root_json_, ec)) {
        DIST_ASSIGN(trusted_text, fs::read_file(*bundled_root_json_, 1u << 20));
    } else {
        return fail(Errc::not_found, "no trusted root metadata configured");
    }
    DIST_ASSIGN(package::Root root, package::verify_initial_root(trusted_text));
    if (!is_direct_manifest_url(base) && !check_only_) {
        net::Request req;
        req.allow_insecure_http = allow_insecure_http;
        req.headers = headers;
        for (int i = 0; i < max_root_rotations_per_check; ++i) {
            req.url = repository_file(base, std::format("root/{}.root.json", root.version + 1));
            auto next_text = net::fetch(req, 1u << 20, cancel);
            if (!next_text) {
                if (is_missing(next_text.error())) break;
                return rethrow(next_text.error(), "fetch root rotation");
            }
            DIST_ASSIGN(package::Root next, package::verify_next_root(root, *next_text));
            if (!check_only_) {
                auto state = load_state(layout_);
                if (state && state->install_kind == "distributor") {
                    DIST_TRY(fs::write_file_atomic(layout_.root_metadata(), *next_text));
                }
            }
            log(LogLevel::info, std::format("trusted root rotated to version {}", next.version));
            root = std::move(next);
        }
    }
    // Freeze-attack protection: the final trusted root must be current.
    DIST_TRY(package::check_not_expired(root.expires, platform::unix_now(), "trusted root metadata"));
    return root;
}

Result<UpdateInfo> UpdateClient::check_server_manifest(const InstallState& s, const std::optional<package::Root>& root,
                                                       const std::string& manifest_url, bool can_install_in_app,
                                                       const std::vector<std::pair<std::string, std::string>>& headers,
                                                       bool allow_insecure_http, const CancelToken& cancel) {
    net::Request req;
    req.url = manifest_url;
    req.allow_insecure_http = allow_insecure_http;
    req.headers = headers;
    log(LogLevel::debug, "fetching server manifest " + req.url);
    DIST_ASSIGN(const std::string body, net::fetch(req, max_metadata_bytes, cancel));
    DIST_ASSIGN(const package::ServerManifest m, package::parse_server_manifest(body));
    if (!s.app_id.empty() && !m.app_id.empty() && m.app_id != s.app_id) {
        return fail(Errc::untrusted, std::format("manifest.json is for '{}', expected '{}'", m.app_id, s.app_id));
    }
    if (m.expires != 0) {
        DIST_TRY(package::check_not_expired(m.expires, platform::unix_now(), "manifest.json"));
    }

    const std::string plat_key = s.arch.empty() ? s.os : std::format("{}-{}", s.os, s.arch);
    auto pit = m.platforms.find(plat_key);
    std::string matched_arch = s.arch;
    if (pit == m.platforms.end() && s.os == "macos") {
        if (s.arch != "universal") {
            pit = m.platforms.find("macos-universal");
            if (pit != m.platforms.end()) matched_arch = "universal";
        } else if (platform::current_os() == "macos") {
            const std::string host_arch(platform::current_arch());
            pit = m.platforms.find(std::format("macos-{}", host_arch));
            if (pit != m.platforms.end()) matched_arch = host_arch;
        }
    }
    if (pit == m.platforms.end()) {
        pit = m.platforms.find(s.os);
        if (pit != m.platforms.end()) matched_arch = s.arch;
    }

    UpdateInfo info;
    info.current_version = s.current;
    info.in_app_install_supported = can_install_in_app;
    info.request_headers = headers;
    if (pit == m.platforms.end()) {
        log(LogLevel::info, "no manifest entry for platform " + plat_key);
        return info;
    }

    const auto& entry = pit->second;
    const std::string& matched_key = pit->first;
    // Always enforce Ed25519 signature when installing in-app or when trust material is supplied.
    if (root) {
        DIST_TRY(package::verify_server_manifest_platform(m, matched_key, entry, *root));
    } else if (options_.trusted_public_key_b64) {
        DIST_ASSIGN(const auto pk, package::parse_public_key_b64(*options_.trusted_public_key_b64));
        DIST_TRY(package::verify_server_manifest_platform_with_key(m, matched_key, entry, pk));
    } else if (can_install_in_app) {
        return fail(Errc::untrusted, "cannot verify manifest.json signature without trusted root or public key");
    }

    DIST_ASSIGN(const Version current, Version::parse(s.current));
    if (m.version <= current) {
        log(LogLevel::info, "no update available");
        return info;
    }
    const std::string v = m.version.to_string();
    if (std::ranges::find(s.blocked, v) != s.blocked.end()) {
        log(LogLevel::info, "skipping blocked version " + v);
        return info;
    }
    if (!m.min_app_version.empty()) {
        auto min = Version::parse(m.min_app_version);
        if (!min || current < *min) {
            log(LogLevel::info, std::format("{} requires at least {}; skipping", v, m.min_app_version));
            return info;
        }
    }

    const bool entry_installable = can_install_in_app && entry.in_app_install && !entry.sha256.empty();
    info.available = true;
    info.mandatory = m.mandatory;
    info.version = v;
    info.notes = m.notes;
    info.notes_url = m.notes_url;
    info.download_size = entry.size;
    info.download_url = entry.download_url.empty() ? std::string() : net::resolve_url(req.url, entry.download_url);
    info.in_app_install_supported = entry_installable;
    info.artifact = package::Artifact{s.os, matched_arch, package::ArtifactKind::full, "", info.download_url, entry.size,
                                      entry.sha256};
    log(LogLevel::info, "update available via manifest.json: " + info.version);
    return info;
}

Result<UpdateInfo> UpdateClient::check(const CancelToken& cancel) {
    return check(CheckOptions{}, cancel);
}

Result<UpdateInfo> UpdateClient::check(const CheckOptions& options, const CancelToken& cancel) {
    const std::scoped_lock guard(mutex_);
    DIST_ASSIGN(InstallState s, current_state());
    if (options.current_version && !options.current_version->empty()) {
        DIST_ASSIGN(const Version override_ver, Version::parse(*options.current_version));
        s.current = override_ver.to_string();
    }
    if (options.platform && !options.platform->empty()) s.os = *options.platform;
    if (options.arch && !options.arch->empty()) s.arch = *options.arch;

    const bool matches_host =
        (s.os == platform::current_os()) &&
        (s.arch.empty() || platform::is_arch_compatible(s.os, s.arch, platform::current_arch()));
    const bool can_install_in_app =
        !check_only_ && s.install_kind == "distributor" && matches_host && platform_supports_self_update();
    const std::string base = (options.feed_url && !options.feed_url->empty()) ? *options.feed_url : source_url(s);
    if (base.empty()) return fail(Errc::invalid_argument, "no release repository or feed URL is configured");
    const std::string ch = (options.channel && !options.channel->empty()) ? *options.channel : channel(s);
    if (!package::is_valid_channel(ch)) return fail(Errc::invalid_argument, "invalid channel " + ch);
    const bool allow_insecure = options.allow_insecure_http.value_or(options_.allow_insecure_http);
    const auto headers = merge_headers(options.auth_token, options.headers);

    // Load optional or required trusted root.
    std::optional<package::Root> root;
    {
        auto refreshed = refresh_root(cancel, base, headers, allow_insecure);
        if (refreshed) {
            root = std::move(*refreshed);
        } else if (can_install_in_app) {
            return std::unexpected(refreshed.error());
        } else if (refreshed.error().code != Errc::not_found) {
            return std::unexpected(refreshed.error());
        }
    }

    // Direct manifest/feed JSON URL (e.g. https://api.example.com/v1/manifest.json).
    if (is_direct_manifest_url(base)) {
        return check_server_manifest(s, root, base, can_install_in_app, headers, allow_insecure, cancel);
    }

    // Repository URL: prefer signed release.<channel>.json when root is available,
    // falling back to manifest.json if the server hosts only manifest.json.
    if (!root) {
        return check_server_manifest(s, std::nullopt, repository_file(base, "manifest.json"), false, headers,
                                     allow_insecure, cancel);
    }

    net::Request req;
    req.allow_insecure_http = allow_insecure;
    req.headers = headers;
    req.url = repository_file(base, std::format("release.{}.json", ch));
    log(LogLevel::debug, "fetching " + req.url);
    auto envelope = net::fetch(req, max_metadata_bytes, cancel);
    if (!envelope) {
        if (is_missing(envelope.error())) {
            return check_server_manifest(s, root, repository_file(base, "manifest.json"), can_install_in_app, headers,
                                         allow_insecure, cancel);
        }
        return std::unexpected(envelope.error());
    }

    package::ReleaseIndexExpectations expect{s.app_id, ch, platform::unix_now(), s.release_metadata_version};
    DIST_ASSIGN(const package::ReleaseIndex index, package::verify_release_index(*root, *envelope, expect));

    if (can_install_in_app) {
        // Persist anti-rollback watermarks only for Distributor-owned writable installs.
        DIST_ASSIGN(auto lock, lock_state(layout_));
        DIST_ASSIGN(InstallState fresh, load_state(layout_));
        bool dirty = false;
        if (index.version > fresh.release_metadata_version) {
            fresh.release_metadata_version = index.version;
            dirty = true;
        }
        if (root->version > fresh.root_version) {
            fresh.root_version = root->version;
            dirty = true;
        }
        if (dirty) DIST_TRY(save_state(layout_, fresh));
        if (!options.current_version) s.current = fresh.current;
        s.blocked = fresh.blocked;
    }

    DIST_ASSIGN(const Version current, Version::parse(s.current));
    UpdateInfo info;
    info.current_version = s.current;
    info.in_app_install_supported = can_install_in_app;
    info.request_headers = headers;
    info.metadata_version = index.version;
    bool mandatory_in_between = false;
    for (const auto& rel : index.releases) {  // sorted newest first
        if (rel.version <= current) break;
        const std::string v = rel.version.to_string();
        if (rel.mandatory) mandatory_in_between = true;
        if (std::ranges::find(s.blocked, v) != s.blocked.end()) {
            log(LogLevel::info, "skipping blocked version " + v);
            continue;
        }
        if (!rel.min_app_version.empty()) {
            auto min = Version::parse(rel.min_app_version);
            if (!min || current < *min) {
                log(LogLevel::info, std::format("{} requires at least {}; skipping", v, rel.min_app_version));
                continue;
            }
        }
        auto find_full = [&](std::string_view arch) {
            return std::ranges::find_if(rel.artifacts, [&](const package::Artifact& a) {
                return a.kind == package::ArtifactKind::full && a.os == s.os && a.arch == arch;
            });
        };
        auto art = find_full(s.arch);
        if (art == rel.artifacts.end() && s.os == "macos") {
            if (s.arch != "universal") {
                art = find_full("universal");
            } else if (platform::current_os() == "macos") {
                art = find_full(platform::current_arch());
            }
        }
        if (art == rel.artifacts.end()) continue;
        info.available = true;
        info.version = v;
        info.notes = rel.notes;
        info.notes_url = rel.notes_url;
        info.artifact = *art;
        info.artifact.url = net::resolve_url(req.url, art->url);
        info.download_url = info.artifact.url;
        info.download_size = art->size;
        if (can_install_in_app && art->arch == s.arch) {
            const auto delta = std::ranges::find_if(rel.artifacts, [&](const package::Artifact& a) {
                return a.kind == package::ArtifactKind::delta && a.os == s.os && a.arch == art->arch &&
                       a.from_version == s.current;
            });
            if (delta != rel.artifacts.end() && delta->size < art->size) {
                package::Artifact resolved = *delta;
                resolved.url = net::resolve_url(req.url, delta->url);
                info.delta_artifact = std::move(resolved);
                info.using_delta = true;
                info.download_size = info.delta_artifact->size;
            }
        }
        break;
    }
    info.mandatory = info.available && mandatory_in_between;
    log(LogLevel::info, info.available ? "update available: " + info.version : "no update available");
    return info;
}

Result<UpdateInfo> UpdateClient::evaluate_remote_release(const RemoteReleaseInput& input) {
    const std::scoped_lock guard(mutex_);
    if (input.version.empty()) return fail(Errc::invalid_argument, "remote release version is required");
    DIST_ASSIGN(const Version remote_ver, Version::parse(input.version));
    DIST_ASSIGN(InstallState s, current_state());
    const std::string installed_arch = s.arch;
    if (!input.current_version.empty()) {
        DIST_ASSIGN(const Version cur_override, Version::parse(input.current_version));
        s.current = cur_override.to_string();
    }
    if (!input.platform.empty()) s.os = input.platform;
    if (!input.arch.empty()) s.arch = input.arch;

    if (!input.sha256.empty() && !package::is_hex_sha256(input.sha256)) {
        return fail(Errc::invalid_argument, "sha256 must be 64 lowercase hex characters");
    }
    if (input.download_url.find_first_of("\r\n\t ") != std::string::npos) {
        return fail(Errc::invalid_argument, "invalid download_url");
    }
    if (!input.delta_sha256.empty() && !package::is_hex_sha256(input.delta_sha256)) {
        return fail(Errc::invalid_argument, "delta_sha256 must be 64 lowercase hex characters");
    }
    if (input.delta_url.find_first_of("\r\n\t ") != std::string::npos) {
        return fail(Errc::invalid_argument, "invalid delta_url");
    }

    const bool matches_host =
        (s.os == platform::current_os()) &&
        (s.arch.empty() || platform::is_arch_compatible(s.os, s.arch, platform::current_arch()));
    const bool platform_installable =
        !check_only_ && s.install_kind == "distributor" && matches_host && platform_supports_self_update();
    const bool caller_allows_install = input.in_app_install_supported != 0;
    const bool can_install_in_app =
        platform_installable && caller_allows_install && !input.download_url.empty() && !input.sha256.empty();

    // Verify Ed25519 signature whenever caller supplies one (or when trusted_public_key_b64 is configured).
    const std::string plat_key = s.arch.empty() ? s.os : std::format("{}-{}", s.os, s.arch);
    if (!input.signature.empty() || options_.trusted_public_key_b64) {
        package::ServerManifest sm;
        sm.app_id = s.app_id;
        sm.version = remote_ver;
        package::ServerManifestPlatform p;
        p.download_url = input.download_url;
        p.sha256 = input.sha256;
        p.size = input.download_size;
        p.signature = input.signature;
        p.key_id = input.key_id;
        p.in_app_install = can_install_in_app;

        if (options_.trusted_public_key_b64) {
            DIST_ASSIGN(const auto pk, package::parse_public_key_b64(*options_.trusted_public_key_b64));
            DIST_TRY(package::verify_server_manifest_platform_with_key(sm, plat_key, p, pk));
        } else if (!check_only_) {
            DIST_ASSIGN(const package::Root root, resolve_trust_root(s));
            DIST_TRY(package::verify_server_manifest_platform(sm, plat_key, p, root));
        } else if (options_.trusted_root_metadata) {
            DIST_ASSIGN(const package::Root root, package::verify_initial_root(*options_.trusted_root_metadata));
            DIST_TRY(package::verify_server_manifest_platform(sm, plat_key, p, root));
        } else if (!input.signature.empty()) {
            return fail(Errc::untrusted, "signature supplied without trusted root metadata or public key");
        }
    }

    DIST_ASSIGN(const Version current, Version::parse(s.current));
    UpdateInfo info;
    info.current_version = s.current;
    info.in_app_install_supported = can_install_in_app;
    info.request_headers = merge_headers(input.auth_token, input.headers);

    if (remote_ver <= current) {
        log(LogLevel::info, "evaluated remote release: already up to date");
        return info;
    }
    const std::string v = remote_ver.to_string();
    if (std::ranges::find(s.blocked, v) != s.blocked.end()) {
        log(LogLevel::info, "evaluated remote release: skipping blocked version " + v);
        return info;
    }
    if (!input.min_app_version.empty()) {
        auto min = Version::parse(input.min_app_version);
        if (!min || current < *min) {
            log(LogLevel::info, std::format("{} requires at least {}; skipping", v, input.min_app_version));
            return info;
        }
    }

    info.available = true;
    info.mandatory = input.mandatory;
    info.version = v;
    info.notes = input.notes;
    info.notes_url = input.notes_url;
    info.download_size = input.download_size;
    info.download_url = input.download_url;
    info.artifact =
        package::Artifact{s.os, s.arch, package::ArtifactKind::full, "", input.download_url, input.download_size, input.sha256};
    if (can_install_in_app && s.arch == installed_arch && !input.delta_url.empty() && !input.delta_sha256.empty()) {
        const bool from_matches = input.delta_from_version.empty() || input.delta_from_version == s.current;
        const bool smaller = input.delta_size == 0 || input.download_size == 0 || input.delta_size < input.download_size;
        if (from_matches && smaller) {
            info.delta_artifact = package::Artifact{s.os, s.arch, package::ArtifactKind::delta, s.current,
                                                    input.delta_url, input.delta_size, input.delta_sha256};
            info.using_delta = true;
            if (input.delta_size > 0) info.download_size = input.delta_size;
        }
    }
    log(LogLevel::info, "evaluated remote release: update available " + info.version);
    return info;
}

Result<> UpdateClient::download(const UpdateInfo& update, const UpdateProgressFn& progress, const CancelToken& cancel) {
    if (!update.available) return fail(Errc::invalid_argument, "no update to download");
    if (check_only_) {
        return fail(Errc::unsupported, "in-app update download is not supported in check-only mode");
    }
    DIST_ASSIGN(const InstallState check_s, load_state(layout_));
    if (check_s.install_kind != "distributor" || !update.in_app_install_supported) {
        return fail(Errc::unsupported,
                    "in-app update download is not supported for this installation (" + check_s.install_kind + ")");
    }
    DIST_ASSIGN(const Version target, Version::parse(update.version));
    auto update_lock = fs::FileLock::try_acquire(layout_.update_lock());
    if (!update_lock) {
        if (update_lock.error().code == Errc::busy) return fail(Errc::busy, "another update operation is in progress");
        return std::unexpected(update_lock.error());
    }
    DIST_ASSIGN(const InstallState s, load_state(layout_));
    const std::string v = target.to_string();
    ProgressTracker tracker(progress);
    std::error_code ec;
    if (s.pending == v && stdfs::is_directory(layout_.version_dir(v), ec)) {
        tracker.complete(update.using_delta, update.download_size);
        return {};  // already staged
    }
    if (v == s.current) return fail(Errc::state, "version " + v + " is already installed");

    DIST_TRY(fs::create_directories(layout_.cache_dir()));
    DIST_TRY(fs::create_directories(layout_.versions_dir()));
    DIST_ASSIGN(const package::Root root, resolve_trust_root(s));
    const stdfs::path staging = fs::temp_sibling(layout_.version_dir(v), "staging");
    const std::string target_arch = update.artifact.arch.empty() ? s.arch : update.artifact.arch;
    if (!platform::is_arch_compatible(s.os, target_arch, platform::current_arch())) {
        return fail(Errc::incompatible, std::format("update artifact targets {}/{}, incompatible with host {}/{}", s.os,
                                                    target_arch, platform::current_os(), platform::current_arch()));
    }
    package::ExpectedIdentity expect{s.app_id, s.os, target_arch, target};

    auto download_and_verify = [&](const package::Artifact& art, std::string_view suffix, bool is_delta,
                                   stdfs::path& out_verified, std::uint64_t& out_size) -> Result<> {
        const std::string base_name = std::format("{}-{}-{}-{}-{}", s.app_id, v, s.os, target_arch, suffix);
        const stdfs::path partial = layout_.cache_dir() / fs::from_utf8(base_name + ".partial");
        out_verified = layout_.cache_dir() / fs::from_utf8(base_name);
        net::Request req;
        req.url = art.url;
        req.allow_insecure_http = options_.allow_insecure_http;
        req.headers = !update.request_headers.empty() ? update.request_headers : merge_headers(std::nullopt, {});
        log(LogLevel::info, "downloading " + req.url);
        tracker.set_using_delta(is_delta);
        DIST_TRY(net::download(
            req, partial, art.size,
            [&tracker](const net::TransferEvent& ev) { tracker.on_transfer(ev); }, cancel));
        DIST_ASSIGN(fs::File f, fs::File::open(partial, fs::File::Mode::read));
        DIST_ASSIGN(const std::uint64_t size, f.size());
        (void)f.close();
        out_size = size;
        if (art.size != 0 && size != art.size) {
            return fail(Errc::corrupt, std::format("downloaded {} bytes, release metadata declares {}", size, art.size));
        }
        tracker.begin_stage(ProgressStage::verifying, is_delta, size);
        DIST_ASSIGN(const auto digest,
                    crypto::sha256_file(
                        partial, [&tracker](std::uint64_t d, std::uint64_t t) { tracker.update_stage(d, t); },
                        cancel));
        if (crypto::hex(digest) != art.sha256) {
            (void)fs::remove_all(partial);
            return fail(Errc::hash_mismatch, "downloaded package does not match the signed release metadata");
        }
        return fs::rename_replace(partial, out_verified);
    };

    std::optional<package::Manifest> staged_manifest;
    bool used_delta = false;
    std::uint64_t final_package_bytes = 0;
    if (update.delta_artifact) {
        stdfs::path verified_delta;
        std::uint64_t delta_file_bytes = 0;
        auto dr = download_and_verify(*update.delta_artifact, "delta.distdelta", true, verified_delta, delta_file_bytes);
        if (dr) {
            log(LogLevel::info, std::format("applying delta {} -> {}", s.current, v));
            const stdfs::path delta_source = [&]() -> stdfs::path {
                if (!s.target_path.empty()) {
                    const stdfs::path tp = fs::from_utf8(s.target_path);
#if defined(__APPLE__)
                    if (tp.extension() == ".app") return tp.parent_path();
#endif
                    return tp;
                }
                return layout_.version_dir(s.current);
            }();
            tracker.begin_stage(ProgressStage::applying_delta, true, 0);
            auto applied = package::apply_delta(
                verified_delta, delta_source, staging, root, expect, s.current,
                [&tracker](std::uint64_t d, std::uint64_t t) { tracker.update_stage(d, t); }, cancel);
            (void)fs::remove_all(verified_delta);
            if (applied) {
                staged_manifest = std::move(*applied);
                used_delta = true;
                final_package_bytes = delta_file_bytes;
            } else if (applied.error().code == Errc::cancelled) {
                return std::unexpected(applied.error());
            } else {
                log(LogLevel::warning, "delta apply failed (" + applied.error().describe() + "); falling back to full package");
                (void)fs::remove_all(staging);
                tracker.begin_stage(ProgressStage::falling_back_to_full, false, update.artifact.size);
            }
        } else if (dr.error().code == Errc::cancelled) {
            return std::unexpected(dr.error());
        } else {
            log(LogLevel::warning, "delta download failed (" + dr.error().describe() + "); falling back to full package");
            tracker.begin_stage(ProgressStage::falling_back_to_full, false, update.artifact.size);
        }
    }

    if (!staged_manifest) {
        stdfs::path verified;
        std::uint64_t full_file_bytes = 0;
        DIST_TRY(download_and_verify(update.artifact, "full.distpkg", false, verified, full_file_bytes));
        log(LogLevel::info, "verifying and staging " + v);
        tracker.begin_stage(ProgressStage::extracting, false, 0);
        DIST_ASSIGN(package::Manifest m,
                    package::extract_package(
                        verified, staging, root, expect,
                        [&tracker](std::uint64_t d, std::uint64_t t) { tracker.update_stage(d, t); }, cancel));
        (void)fs::remove_all(verified);
        staged_manifest = std::move(m);
        used_delta = false;
        final_package_bytes = full_file_bytes;
    }

    if (options_.require_os_signature) {
        const stdfs::path staged_entry = staging / fs::from_utf8(staged_manifest->entry);
        if (auto sig = package::verify_os_signature(staged_entry); !sig) {
            (void)fs::remove_all(staging);
            return std::unexpected(sig.error());
        }
    }

    DIST_TRY(fs::create_directories(layout_.state_dir() / "manifests"));
    DIST_TRY(fs::write_file_atomic(layout_.manifest_file(v), package::serialize_manifest(*staged_manifest)));
    const stdfs::path final_dir = layout_.version_dir(v);
    if (stdfs::exists(final_dir, ec)) DIST_TRY(fs::remove_all(final_dir));  // leftover of an interrupted attempt
    if (auto moved = fs::rename_replace(staging, final_dir); !moved) {
        (void)fs::remove_all(staging);
        return moved;
    }
    DIST_TRY(fs::sync_directory(layout_.versions_dir()));

    DIST_ASSIGN(auto lock, lock_state(layout_));
    DIST_ASSIGN(InstallState fresh, load_state(layout_));
    fresh.pending = v;
    fresh.last_error.clear();
    DIST_TRY(save_state(layout_, fresh));
    log(LogLevel::info, "update " + v + " is staged and ready to apply");
    tracker.complete(used_delta, final_package_bytes);
    return {};
}

Result<> UpdateClient::apply(const ApplyOptions& options) {
    if (check_only_) {
        return fail(Errc::unsupported, "in-app update apply is not supported in check-only mode");
    }
    DIST_ASSIGN(const InstallState s, load_state(layout_));
    if (s.install_kind != "distributor" || !platform_supports_self_update()) {
        return fail(Errc::unsupported,
                    "in-app update apply is not supported for this installation (" + s.install_kind + ")");
    }
    if (!s.pending) return fail(Errc::state, "no staged update; call download first");
    std::error_code ec;
    stdfs::path updater_exe = layout_.updater();
    if (!s.target_path.empty()) {
        stdfs::path src_helper;
        if (bundled_updater_ && stdfs::is_regular_file(*bundled_updater_, ec)) {
            src_helper = *bundled_updater_;
        }
#if defined(__APPLE__) || defined(__linux__)
        if (src_helper.empty()) {
            if (auto found = find_bundled_updater_for_target(fs::from_utf8(s.target_path))) {
                src_helper = *found;
            }
        }
#endif
        if (src_helper.empty()) {
            return fail(Errc::not_found, "bundled updater helper is missing for in-place update");
        }
        // Copy helper out of target_path before spawning so target_path can be
        // replaced atomically without executing from inside the replaced tree.
        DIST_TRY(fs::create_directories(layout_.cache_dir()));
        updater_exe = layout_.cache_dir() / executable_name(updater_basename);
        DIST_TRY(fs::copy_file(src_helper, updater_exe, true));
        DIST_TRY(fs::set_permissions(updater_exe, 0755));
#if defined(__APPLE__)
        // Clear any inherited browser quarantine xattr on the copied helper
        // (for non-sandboxed direct-download apps) before posix_spawn.
        (void)::removexattr(updater_exe.c_str(), "com.apple.quarantine", 0);
#endif
    } else if (!stdfs::is_regular_file(updater_exe, ec)) {
        return fail(Errc::not_found, "updater executable is missing: " + fs::to_utf8(updater_exe));
    }
    process::SpawnOptions spawn;
    spawn.executable = updater_exe;
    spawn.detached = true;
    spawn.args = {"apply",
                  "--root",
                  fs::to_utf8(layout_.root),
                  "--wait-pid",
                  std::to_string(process::current_pid()),
                  "--timeout",
                  std::to_string(options.exit_timeout.count())};
    if (!s.target_path.empty()) {
        spawn.args.emplace_back("--target");
        spawn.args.emplace_back(s.target_path);
    }
    if (options.restart) spawn.args.emplace_back("--restart");
    if (!options.restart_args.empty()) {
        spawn.args.emplace_back("--");
        for (const auto& a : options.restart_args) spawn.args.push_back(a);
    }
    log(LogLevel::info, "handing update " + *s.pending + " to the native updater");
    DIST_TRY(process::spawn(spawn));
    return {};
}

Result<> UpdateClient::uninstall(const UninstallCallOptions& options) {
    if (check_only_) {
        return fail(Errc::unsupported, "in-app uninstall is not supported in check-only mode");
    }
    DIST_ASSIGN(const InstallState s, load_state(layout_));
    if (s.install_kind != "distributor") {
        return fail(Errc::unsupported,
                    "in-app uninstall is not supported for externally managed installation (" + s.install_kind + ")");
    }
    if (!s.target_path.empty()) {
        return fail(Errc::unsupported,
                    "in-app uninstall is not supported for bundle/package installations; remove the app via your OS");
    }
    std::error_code ec;
    if (!stdfs::is_regular_file(layout_.updater(), ec)) {
        return fail(Errc::not_found, "updater executable is missing: " + fs::to_utf8(layout_.updater()));
    }
    process::SpawnOptions spawn;
    spawn.executable = layout_.updater();
    spawn.detached = true;
    spawn.args = {"uninstall",
                  "--root",
                  fs::to_utf8(layout_.root),
                  "--wait-pid",
                  std::to_string(process::current_pid()),
                  "--timeout",
                  std::to_string(options.exit_timeout.count()),
                  "--quiet"};
    if (!options.remove_desktop_integration) spawn.args.emplace_back("--keep-desktop");
    log(LogLevel::info, "handing uninstall of " + s.app_id + " to the native updater (user data preserved)");
    DIST_TRY(process::spawn(spawn));
    return {};
}

Result<bool> UpdateClient::mark_healthy() {
    if (check_only_) return false;
    DIST_ASSIGN(auto lock, lock_state(layout_));
    DIST_ASSIGN(InstallState s, load_state(layout_));
    // The launcher exports the version it started; fall back to "current".
    const std::string running = platform::env("DISTRIBUTOR_VERSION").value_or(s.current);
    if (!core::mark_healthy(s, running)) return false;
    DIST_TRY(save_state(layout_, s));
    log(LogLevel::info, "version " + running + " marked healthy");
    if (auto ul = fs::FileLock::try_acquire(layout_.update_lock()); ul) collect_garbage(s, layout_);
    return true;
}

Result<std::string> UpdateClient::rollback() {
    if (check_only_) {
        return fail(Errc::unsupported, "rollback is not supported in check-only mode");
    }
    DIST_ASSIGN(auto lock, lock_state(layout_));
    DIST_ASSIGN(InstallState s, load_state(layout_));
    DIST_ASSIGN(const std::string from, rollback_to_last_known_good(s, layout_));
    DIST_TRY(save_state(layout_, s));
    log(LogLevel::warning, std::format("rolled back from {} to {}", from, s.current));
    return s.current;
}

Result<bool> UpdateClient::auto_update() const {
    DIST_ASSIGN(const InstallState s, current_state());
    return s.auto_update;
}

Result<> UpdateClient::set_auto_update(bool enabled) {
    if (check_only_) {
        if (synthetic_state_) synthetic_state_->auto_update = enabled;
        return {};
    }
    DIST_ASSIGN(auto lock, lock_state(layout_));
    DIST_ASSIGN(InstallState s, load_state(layout_));
    if (s.install_kind != "distributor") {
        return fail(Errc::unsupported, "cannot persist auto_update for externally managed installation");
    }
    s.auto_update = enabled;
    return save_state(layout_, s);
}

Result<UserPaths> UpdateClient::user_paths() const {
    DIST_ASSIGN(const InstallState s, current_state());
    if (s.app_id.empty()) return fail(Errc::invalid_argument, "app_id is required to resolve user data directories");
    return user_paths_for(s.app_id);
}

}  // namespace distributor::core
