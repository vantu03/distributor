// SPDX-License-Identifier: MIT
#include "core/State.hpp"

#include "foundation/Runtime.hpp"
#include "package/Metadata.hpp"
#include "package/Package.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <format>
#include <thread>

namespace distributor::core {

using nlohmann::json;

stdfs::path Layout::version_dir(std::string_view version) const { return versions_dir() / fs::from_utf8(version); }

stdfs::path Layout::manifest_file(std::string_view version) const {
    return state_dir() / "manifests" / fs::from_utf8(std::string(version) + ".json");
}

std::string executable_name(std::string_view base) {
#if defined(_WIN32)
    return std::string(base) + ".exe";
#else
    return std::string(base);
#endif
}

stdfs::path Layout::updater() const { return root / executable_name(updater_basename); }
stdfs::path Layout::launcher(std::string_view name) const { return root / fs::from_utf8(executable_name(name)); }
stdfs::path Layout::cli_shim(std::string_view cli_name) const {
    return bin_dir() / fs::from_utf8(executable_name(cli_name));
}

bool is_valid_cli_name(std::string_view name) noexcept {
    if (name.empty() || name.size() > 64 || name == "." || name == "..") return false;
    const auto is_alnum = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    };
    if (!is_alnum(name.front())) return false;
    for (const char c : name) {
        if (!is_alnum(c) && c != '-' && c != '_' && c != '.') return false;
    }
    return true;
}

Result<stdfs::path> default_install_root(std::string_view app_id) {
    if (!package::is_valid_app_id(app_id)) return fail(Errc::invalid_argument, "invalid app id");
    DIST_ASSIGN(const stdfs::path data, platform::user_data_dir());
#if defined(_WIN32)
    return data / "Programs" / fs::from_utf8(app_id);
#elif defined(__APPLE__)
    return data / "Distributor" / "Apps" / fs::from_utf8(app_id);
#else
    return data / "distributor" / "apps" / fs::from_utf8(app_id);
#endif
}

Result<stdfs::path> default_bundle_state_root(std::string_view app_id) {
    if (!package::is_valid_app_id(app_id)) return fail(Errc::invalid_argument, "invalid app id");
    DIST_ASSIGN(const stdfs::path data, platform::user_data_dir());
#if defined(_WIN32)
    return data / "Programs" / "DistributorBundles" / fs::from_utf8(app_id);
#elif defined(__APPLE__)
    return data / "Distributor" / "Bundles" / fs::from_utf8(app_id);
#else
    return data / "distributor" / "bundles" / fs::from_utf8(app_id);
#endif
}

Result<UserPaths> user_paths_for(std::string_view app_id) {
    if (!package::is_valid_app_id(app_id)) return fail(Errc::invalid_argument, "invalid app id");
    DIST_ASSIGN(const stdfs::path data, platform::user_data_dir());
    DIST_ASSIGN(const stdfs::path config, platform::user_config_dir());
    DIST_ASSIGN(const stdfs::path cache, platform::user_cache_dir());
    const stdfs::path id = fs::from_utf8(app_id);
#if defined(_WIN32)
    return UserPaths{config / id, config / id / "Config", data / id / "Cache"};
#else
    return UserPaths{data / id, config / id, cache / id};
#endif
}

Result<Layout> discover_layout(const stdfs::path& path) {
    std::error_code ec;
    stdfs::path p = stdfs::weakly_canonical(path, ec);
    if (ec) p = path;
    for (int depth = 0; depth < 24 && !p.empty(); ++depth) {
        Layout l{p};
        if (stdfs::is_regular_file(l.state_file(), ec) && stdfs::is_directory(l.versions_dir(), ec)) return l;
        const auto parent = p.parent_path();
        if (parent == p) break;
        p = parent;
    }
    return fail(Errc::not_installed, "no Distributor installation contains " + fs::to_utf8(path));
}

std::string serialize_state(const InstallState& s) {
    json j = {{"format", state_format_version},
              {"app_id", s.app_id},
              {"app_name", s.app_name},
              {"channel", s.channel},
              {"os", s.os},
              {"arch", s.arch},
              {"launcher", s.launcher},
              {"entry", s.entry},
              {"cli_name", s.cli_name},
              {"cli_entry", s.cli_entry},
              {"cli_link", s.cli_link},
              {"source_url", s.source_url},
              {"install_kind", s.install_kind},
              {"current", s.current},
              {"last_known_good", s.last_known_good},
              {"pending", s.pending ? json(*s.pending) : json(nullptr)},
              {"blocked", s.blocked},
              {"release_metadata_version", s.release_metadata_version},
              {"root_version", s.root_version},
              {"installed_at", s.installed_at},
              {"updated_at", s.updated_at},
              {"last_error", s.last_error},
              {"auto_update", s.auto_update}};
    j["trial"] = s.trial ? json{{"version", s.trial->version},
                                {"attempts", s.trial->attempts},
                                {"max_attempts", s.trial->max_attempts}}
                         : json(nullptr);
    if (!s.url_schemes.empty()) j["url_schemes"] = s.url_schemes;
    if (!s.icon.empty()) j["icon"] = s.icon;
    if (!s.publisher.empty()) j["publisher"] = s.publisher;
    if (s.desktop_integrated) j["desktop_integrated"] = true;
    if (!s.target_path.empty()) j["target_path"] = s.target_path;
    return j.dump(2) + "\n";
}

Result<InstallState> parse_state(std::string_view text) {
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return fail(Errc::corrupt, "install state is not a JSON object");
    try {
        if (j.at("format").get<int>() != state_format_version) {
            return fail(Errc::incompatible, "unsupported install state format");
        }
        InstallState s;
        s.app_id = j.at("app_id").get<std::string>();
        s.app_name = j.value("app_name", s.app_id);
        s.channel = j.value("channel", std::string("stable"));
        s.os = j.at("os").get<std::string>();
        s.arch = j.at("arch").get<std::string>();
        s.launcher = j.at("launcher").get<std::string>();
        s.entry = j.at("entry").get<std::string>();
        s.cli_name = j.value("cli_name", std::string());
        s.cli_entry = j.value("cli_entry", std::string());
        s.cli_link = j.value("cli_link", std::string());
        s.source_url = j.value("source_url", std::string());
        s.install_kind = j.value("install_kind", std::string("distributor"));
        s.current = j.at("current").get<std::string>();
        s.last_known_good = j.value("last_known_good", std::string());
        if (const auto p = j.find("pending"); p != j.end() && p->is_string()) s.pending = p->get<std::string>();
        if (const auto t = j.find("trial"); t != j.end() && t->is_object()) {
            s.trial = Trial{t->at("version").get<std::string>(), t->at("attempts").get<int>(),
                            t->value("max_attempts", default_max_trial_attempts)};
        }
        s.blocked = j.value("blocked", std::vector<std::string>{});
        s.release_metadata_version = j.value("release_metadata_version", std::uint64_t{0});
        s.root_version = j.value("root_version", std::uint64_t{0});
        s.installed_at = j.value("installed_at", std::int64_t{0});
        s.updated_at = j.value("updated_at", std::int64_t{0});
        s.last_error = j.value("last_error", std::string());
        s.auto_update = j.value("auto_update", false);
        if (const auto us = j.find("url_schemes"); us != j.end() && !us->is_null()) {
            if (!us->is_array()) return fail(Errc::corrupt, "install state: url_schemes must be an array");
            std::vector<std::string> raw_schemes;
            for (const auto& item : *us) {
                if (!item.is_string()) return fail(Errc::corrupt, "install state: url_schemes entries must be strings");
                raw_schemes.push_back(item.get<std::string>());
            }
            DIST_ASSIGN(s.url_schemes, package::normalize_url_schemes(raw_schemes));
        }
        s.icon = j.value("icon", std::string());
        s.publisher = j.value("publisher", std::string());
        s.desktop_integrated = j.value("desktop_integrated", false);
        s.target_path = j.value("target_path", std::string());
        // Versions are used as directory names: validate them strictly.
        for (const std::string* v : {&s.current, &s.last_known_good}) {
            if (!v->empty() && !Version::parse(*v)) return fail(Errc::corrupt, "install state: invalid version " + *v);
        }
        if (s.pending && !Version::parse(*s.pending)) return fail(Errc::corrupt, "install state: invalid pending version");
        if (s.trial && !Version::parse(s.trial->version)) return fail(Errc::corrupt, "install state: invalid trial version");
        if (!package::is_valid_app_id(s.app_id) || s.current.empty()) return fail(Errc::corrupt, "install state: invalid identity");
        if (s.launcher.empty() || s.launcher.find_first_of("/\\") != std::string::npos) {
            return fail(Errc::corrupt, "install state: invalid launcher name");
        }
        if (!s.cli_name.empty() && !is_valid_cli_name(s.cli_name)) {
            return fail(Errc::corrupt, "install state: invalid cli_name");
        }
        return s;
    } catch (const json::exception& e) {
        return fail(Errc::corrupt, std::string("install state: ") + e.what());
    }
}

Result<InstallState> load_state(const Layout& layout) {
    auto text = fs::read_file(layout.state_file(), 1u << 20);
    if (!text) {
        if (text.error().code == Errc::not_found) return fail(Errc::not_installed, "not installed: " + fs::to_utf8(layout.root));
        return std::unexpected(text.error());
    }
    return parse_state(*text);
}

Result<> save_state(const Layout& layout, const InstallState& state) {
    return fs::write_file_atomic(layout.state_file(), serialize_state(state));
}

Result<fs::FileLock> lock_state(const Layout& layout, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        auto lock = fs::FileLock::try_acquire(layout.state_lock());
        if (lock || lock.error().code != Errc::busy || std::chrono::steady_clock::now() >= deadline) return lock;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

Result<> activate_pending(InstallState& s, const Layout& layout) {
    if (!s.pending) return fail(Errc::state, "no staged update to apply");
    const std::string next = *s.pending;
    std::error_code ec;
    if (!stdfs::is_directory(layout.version_dir(next), ec)) {
        s.pending.reset();
        return fail(Errc::corrupt, "staged version directory is missing: " + next);
    }
    if (next == s.current) {
        s.pending.reset();
        return {};
    }
    // Only a version that completed its trial is a rollback target.
    const std::string prev = s.current;
    if (!s.trial) s.last_known_good = s.current;
    s.current = next;
    std::vector<std::string> prev_manifest_schemes;
    if (auto prev_raw = fs::read_file(layout.manifest_file(prev), 16u << 20); prev_raw) {
        if (auto pm = package::parse_manifest(*prev_raw); pm) {
            prev_manifest_schemes = std::move(pm->url_schemes);
        }
    }
    if (auto raw = fs::read_file(layout.manifest_file(next), 16u << 20); raw) {
        if (auto m = package::parse_manifest(*raw); m) {
            if (!m->arch.empty()) s.arch = m->arch;
            if (!m->url_schemes.empty() || !prev_manifest_schemes.empty()) {
                s.url_schemes = m->url_schemes;
            }
        }
    }
    s.trial = Trial{next, 0, default_max_trial_attempts};
    s.pending.reset();
    s.updated_at = platform::unix_now();
    return {};
}

Result<std::string> rollback_trial(InstallState& s, std::string_view reason) {
    if (!s.trial || s.trial->version != s.current) return fail(Errc::state, "the current version is not in trial");
    if (s.last_known_good.empty() || s.last_known_good == s.current) {
        return fail(Errc::state, "no last known good version to roll back to");
    }
    const std::string failed = s.current;
    if (std::ranges::find(s.blocked, failed) == s.blocked.end()) s.blocked.push_back(failed);
    s.current = s.last_known_good;
    s.trial.reset();
    s.updated_at = platform::unix_now();
    s.last_error = std::format("rolled back from {}: {}", failed, reason);
    return failed;
}

Result<LaunchDecision> begin_launch(InstallState& s, const Layout& layout) {
    LaunchDecision d;
    if (s.pending) {
        if (auto activated = activate_pending(s, layout); !activated) s.last_error = activated.error().message;
    }
    std::error_code ec;
    if (s.trial && s.trial->version == s.current) {
        s.trial->attempts += 1;
        if (s.trial->attempts > s.trial->max_attempts) {
            DIST_ASSIGN(d.rolled_back_from, rollback_trial(s, "not marked healthy after the maximum number of launches"));
            d.rolled_back = true;
        } else {
            d.in_trial = true;
        }
    } else if (s.trial) {
        s.trial.reset();  // stale trial for a version that is no longer current
    }
    if (!stdfs::is_directory(layout.version_dir(s.current), ec)) {
        // The current tree vanished (manual deletion, failed disk): fall back.
        if (!s.last_known_good.empty() && s.last_known_good != s.current &&
            stdfs::is_directory(layout.version_dir(s.last_known_good), ec)) {
            d.rolled_back_from = s.current;
            d.rolled_back = true;
            s.current = s.last_known_good;
            s.trial.reset();
            d.in_trial = false;
            s.last_error = "current version directory missing; restored " + s.current;
        } else {
            return fail(Errc::corrupt, "installed version directory is missing: " + s.current);
        }
    }
    if (d.rolled_back) {
        if (auto raw = fs::read_file(layout.manifest_file(s.current), 16u << 20); raw) {
            if (auto m = package::parse_manifest(*raw); m && !m->arch.empty()) {
                s.arch = m->arch;
            }
        }
    }
    d.version = s.current;
    return d;
}

bool mark_healthy(InstallState& s, std::string_view running_version) {
    if (!s.trial || s.trial->version != running_version || s.current != running_version) return false;
    s.trial.reset();
    s.last_known_good = s.current;
    s.last_error.clear();
    return true;
}

Result<std::string> rollback_to_last_known_good(InstallState& s, const Layout& layout) {
    std::string target = s.last_known_good;
    if (target.empty() || target == s.current) {
        return fail(Errc::state, "no previous version is available for rollback");
    }
    std::error_code ec;
    if (!stdfs::is_directory(layout.version_dir(target), ec)) {
        return fail(Errc::corrupt, "previous version directory is missing: " + target);
    }
    const std::string from = s.current;
    if (std::ranges::find(s.blocked, from) == s.blocked.end()) s.blocked.push_back(from);
    s.current = target;
    if (auto raw = fs::read_file(layout.manifest_file(target), 16u << 20); raw) {
        if (auto m = package::parse_manifest(*raw); m && !m->arch.empty()) {
            s.arch = m->arch;
        }
    }
    s.trial.reset();
    s.pending.reset();
    s.updated_at = platform::unix_now();
    return from;
}

void collect_garbage(const InstallState& s, const Layout& layout) {
    std::error_code ec;
    for (auto it = stdfs::directory_iterator(layout.versions_dir(), ec); !ec && it != stdfs::directory_iterator();
         it.increment(ec)) {
        const std::string name = fs::to_utf8(it->path().filename());
        const bool keep = name == s.current || name == s.last_known_good || (s.pending && name == *s.pending);
        if (!keep) (void)fs::remove_all(it->path());
    }
    for (auto it = stdfs::directory_iterator(layout.cache_dir(), ec); !ec && it != stdfs::directory_iterator();
         it.increment(ec)) {
        const std::string name = fs::to_utf8(it->path().filename());
        // Keep resumable partial downloads; drop verified packages that were
        // already extracted.
        if (!name.ends_with(".partial")) (void)fs::remove_all(it->path());
    }
}

}  // namespace distributor::core
