// SPDX-License-Identifier: MIT
#include "core/Install.hpp"

#include "foundation/Crypto.hpp"
#include "foundation/Fs.hpp"
#include "package/Metadata.hpp"

#include <algorithm>
#include <format>
#if defined(_WIN32)
#include <windows.h>
#endif

namespace distributor::core {

namespace {

void log(const std::shared_ptr<Logger>& logger, LogLevel level, std::string_view message) {
    if (logger) logger->log(level, message);
}

bool is_old_temp_file(std::string_view name) {
    return name.size() > 5 && name.front() == '.' && (name.ends_with(".old") || name.ends_with(".tmp"));
}

void sweep_stale_old_files(const stdfs::path& dir) {
    std::error_code ec;
    for (auto it = stdfs::directory_iterator(dir, ec); !ec && it != stdfs::directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const std::string name = fs::to_utf8(it->path().filename());
        if (is_old_temp_file(name)) {
            std::error_code rec;
            stdfs::remove(it->path(), rec);
        }
    }
}

bool is_distributor_remnant(const stdfs::directory_entry& entry) {
    std::error_code ec;
    const std::string name = fs::to_utf8(entry.path().filename());
    if (entry.is_regular_file(ec)) {
        return is_old_temp_file(name) || name == executable_name(updater_basename);
    }
    if (entry.is_directory(ec) && name == ".distributor") {
        // Only treat .distributor as a remnant when no state.json remains.
        return !stdfs::exists(entry.path() / "state.json", ec);
    }
    return false;
}

std::string sanitize_folder_name(std::string_view app_name, std::string_view app_id) {
    auto clean = [](std::string_view raw) {
        std::string out;
        for (const char c : raw) {
            const bool bad = (static_cast<unsigned char>(c) < 0x20) || c == '/' || c == '\\' || c == ':' || c == '*' ||
                             c == '?' || c == '"' || c == '<' || c == '>' || c == '|';
            if (!bad) out.push_back(c);
        }
        while (!out.empty() && (out.front() == ' ' || out.front() == '.')) out.erase(out.begin());
        while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
        return out;
    };
    if (std::string n = clean(app_name); !n.empty()) return n;
    if (std::string id = clean(app_id); !id.empty()) return id;
    return "Application";
}

std::string fold_path_key(const stdfs::path& p) {
    std::error_code ec;
    stdfs::path norm = stdfs::weakly_canonical(p, ec);
    if (ec || norm.empty()) norm = p.lexically_normal();
    std::string s = fs::to_utf8(norm);
#if defined(_WIN32)
    std::ranges::replace(s, '\\', '/');
    while (s.size() > 3 && s.back() == '/') s.pop_back();
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
#else
    while (s.size() > 1 && s.back() == '/') s.pop_back();
#endif
    return s;
}

bool paths_overlap(const stdfs::path& a, const stdfs::path& b) {
    const std::string ka = fold_path_key(a);
    const std::string kb = fold_path_key(b);
    if (ka.empty() || kb.empty()) return false;
    if (ka == kb) return true;
    auto is_prefix = [](std::string_view base, std::string_view child) {
        if (child.size() <= base.size() || !child.starts_with(base)) return false;
        return base.back() == '/' || child[base.size()] == '/';
    };
    return is_prefix(ka, kb) || is_prefix(kb, ka);
}

bool is_filesystem_root(const stdfs::path& p) {
    const stdfs::path norm = p.lexically_normal();
    return norm == norm.root_path() || (!norm.has_relative_path());
}

bool is_forbidden_system_root(const stdfs::path& candidate) {
    if (is_filesystem_root(candidate)) return true;
    const std::string key = fold_path_key(candidate);
    if (key.empty()) return true;

    if (auto home = platform::home_dir(); home && key == fold_path_key(*home)) return true;
    if (auto data = platform::user_data_dir(); data && key == fold_path_key(*data)) return true;
    if (auto cfg = platform::user_config_dir(); cfg && key == fold_path_key(*cfg)) return true;
    if (auto cache = platform::user_cache_dir(); cache && key == fold_path_key(*cache)) return true;

#if defined(_WIN32)
    if (auto data = platform::user_data_dir(); data && key == fold_path_key(*data / "Programs")) return true;
    for (const char* env_name : {"SystemRoot", "WINDIR", "ProgramFiles", "ProgramFiles(x86)", "ProgramData",
                                 "USERPROFILE", "LOCALAPPDATA", "APPDATA", "TEMP", "TMP"}) {
        if (auto v = platform::env(env_name); v && !v->empty()) {
            const stdfs::path ep = fs::from_utf8(*v);
            if (key == fold_path_key(ep)) return true;
            if (std::string_view(env_name) == "SystemRoot" || std::string_view(env_name) == "WINDIR") {
                if (paths_overlap(candidate, ep)) return true;
            }
        }
    }
    return false;
#else
    for (std::string_view forbidden :
         {"/", "/bin", "/boot", "/dev", "/etc", "/home", "/lib", "/lib64", "/opt", "/private", "/private/etc",
          "/private/tmp", "/private/var", "/proc", "/root", "/run", "/sbin", "/srv", "/sys", "/tmp", "/usr",
          "/usr/bin", "/usr/local", "/var", "/Applications", "/Library", "/System", "/Users", "/Volumes"}) {
        if (key == forbidden) return true;
    }
    return false;
#endif
}

stdfs::path nearest_existing_ancestor(const stdfs::path& target) {
    stdfs::path p = target;
    std::error_code ec;
    while (!p.empty()) {
        if (stdfs::exists(p, ec)) return p;
        const stdfs::path parent = p.parent_path();
        if (parent == p) break;
        p = parent;
    }
    return {};
}

bool contains_only_remnants(const stdfs::path& dir) {
    std::error_code ec;
    for (auto it = stdfs::directory_iterator(dir, ec); !ec && it != stdfs::directory_iterator(); it.increment(ec)) {
        if (!is_distributor_remnant(*it)) return false;
    }
    return !ec;
}

std::string replace_all(std::string s, std::string_view from, std::string_view to) {
    if (from.empty()) return s;
    std::size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

#if defined(_WIN32)
void schedule_windows_self_cleanup(const stdfs::path& updater_exe, const stdfs::path& root_dir) {
    std::error_code ec;
    const stdfs::path temp = stdfs::temp_directory_path(ec);
    if (!ec && !temp.empty()) {
        ::SetCurrentDirectoryW(temp.c_str());
    }
    wchar_t sys_dir[MAX_PATH]{};
    const UINT n = ::GetSystemDirectoryW(sys_dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;
    const std::wstring cmd_exe = std::wstring(sys_dir, n) + L"\\cmd.exe";

    // Pass paths through environment variables + delayed expansion (/V:ON) so
    // spaces or special characters in user profile paths are never parsed as
    // cmd.exe metacharacters, and `rd /q` (without /s) only removes root when empty.
    ::SetEnvironmentVariableW(L"DIST_CLEANUP_EXE", updater_exe.c_str());
    ::SetEnvironmentVariableW(L"DIST_CLEANUP_ROOT", root_dir.c_str());

    std::wstring cmdline =
        L"\"" + cmd_exe +
        L"\" /D /V:ON /C \"for /L %i in (1,1,20) do @("
        L"del /f /q \"!DIST_CLEANUP_EXE!\" 2>nul & "
        L"del /f /q \"!DIST_CLEANUP_ROOT!\\.*.old\" 2>nul & "
        L"del /f /q \"!DIST_CLEANUP_ROOT!\\.*.tmp\" 2>nul & "
        L"rd /q \"!DIST_CLEANUP_ROOT!\" 2>nul & "
        L"if not exist \"!DIST_CLEANUP_ROOT!\" exit 0 & "
        L"ping -n 2 127.0.0.1 >nul)\"";

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    const BOOL ok = ::CreateProcessW(
        cmd_exe.c_str(), cmdline.data(), nullptr, nullptr, FALSE,
        CREATE_NO_WINDOW | DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP, nullptr,
        (!ec && !temp.empty()) ? temp.c_str() : nullptr, &si, &pi);
    ::SetEnvironmentVariableW(L"DIST_CLEANUP_EXE", nullptr);
    ::SetEnvironmentVariableW(L"DIST_CLEANUP_ROOT", nullptr);
    if (ok) {
        ::CloseHandle(pi.hThread);
        ::CloseHandle(pi.hProcess);
    }
}
#endif

Result<> copy_prefix(const stdfs::path& from, const stdfs::path& to, std::uint64_t limit) {
    DIST_ASSIGN(fs::File in, fs::File::open(from, fs::File::Mode::read));
    DIST_ASSIGN(const std::uint64_t size, in.size());
    const std::uint64_t n = limit == 0 ? size : std::min(limit, size);
    const stdfs::path tmp = fs::temp_sibling(to);
    DIST_ASSIGN(fs::File out, fs::File::open(tmp, fs::File::Mode::write_new, true));
    std::vector<std::byte> buffer(1u << 20);
    std::uint64_t left = n;
    while (left > 0) {
        const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(left, buffer.size()));
        DIST_ASSIGN(const std::size_t got, in.read(std::span(buffer).first(want)));
        if (got == 0) return fail(Errc::corrupt, "short read copying " + fs::to_utf8(from));
        DIST_TRY(out.write_all(std::span(buffer).first(got)));
        left -= got;
    }
    DIST_TRY(out.sync());
    DIST_TRY(out.close());
    DIST_TRY(fs::set_permissions(tmp, 0755));
#if defined(_WIN32)
    // A running executable cannot be replaced but can be renamed aside.
    std::error_code ec;
    if (stdfs::exists(to, ec)) {
        const stdfs::path old = fs::temp_sibling(to, "old");
        stdfs::rename(to, old, ec);
    }
#endif
    return fs::rename_replace(tmp, to);
}

}  // namespace

Result<stdfs::path> expand_install_dir_template(std::string_view tmpl, std::string_view app_id,
                                                std::string_view app_name) {
    if (tmpl.empty()) return fail(Errc::invalid_argument, "install directory template is empty");
    std::string expanded(tmpl);

    const auto home = platform::home_dir();
    const auto data = platform::user_data_dir();
    const std::string folder = sanitize_folder_name(app_name, app_id);

    if (expanded == "~" || expanded.starts_with("~/") || expanded.starts_with("~\\")) {
        if (!home) return fail(Errc::not_found, "cannot resolve home directory for '~' install path");
        expanded = fs::to_utf8(*home) + expanded.substr(1);
    }
    if (expanded.find("${HOME}") != std::string::npos) {
        if (!home) return fail(Errc::not_found, "cannot resolve ${HOME}");
        expanded = replace_all(std::move(expanded), "${HOME}", fs::to_utf8(*home));
    }
    if (expanded.find("${LOCALAPPDATA}") != std::string::npos) {
        if (!data) return fail(Errc::not_found, "cannot resolve ${LOCALAPPDATA}");
        expanded = replace_all(std::move(expanded), "${LOCALAPPDATA}", fs::to_utf8(*data));
    }
    if (expanded.find("${XDG_DATA_HOME}") != std::string::npos) {
        if (!data) return fail(Errc::not_found, "cannot resolve ${XDG_DATA_HOME}");
        expanded = replace_all(std::move(expanded), "${XDG_DATA_HOME}", fs::to_utf8(*data));
    }
    expanded = replace_all(std::move(expanded), "${APP_ID}", app_id);
    expanded = replace_all(std::move(expanded), "${APP_NAME}", folder);

    stdfs::path p = fs::from_utf8(expanded);
    if (!p.is_absolute()) {
        std::error_code ec;
        p = stdfs::absolute(p, ec);
        if (ec) return fail_system(ec, "resolve install directory path");
    }
    return p.lexically_normal();
}

stdfs::path resolve_chosen_install_root(const stdfs::path& chosen_dir, std::string_view app_id,
                                        std::string_view app_name) {
    if (chosen_dir.empty()) return chosen_dir;
    stdfs::path p = chosen_dir;
    const std::string raw_utf8 = fs::to_utf8(chosen_dir);
    if (raw_utf8 == "~" || raw_utf8.starts_with("~/") || raw_utf8.starts_with("~\\")) {
        if (auto exp = expand_install_dir_template(raw_utf8, app_id, app_name); exp) p = *exp;
    }
    p = p.lexically_normal();
    if (p.filename().empty() && p.has_parent_path() && !is_filesystem_root(p)) {
        p = p.parent_path();
    }

    // If the user picked an existing installation of this exact app, keep it for upgrade/repair.
    if (auto existing = load_state(Layout{p}); existing && existing->app_id == app_id) {
        return p;
    }

    const std::string folder = sanitize_folder_name(app_name, app_id);
    if (is_filesystem_root(p) || is_forbidden_system_root(p)) {
        return (p / fs::from_utf8(folder)).lexically_normal();
    }

    std::error_code ec;
    if (stdfs::is_directory(p, ec) && !stdfs::is_empty(p, ec) && !contains_only_remnants(p)) {
        // User selected an existing parent folder (e.g. D:\Apps) containing other files:
        // place this application in its own dedicated subfolder so unrelated files stay safe.
        const std::string leaf = fs::to_utf8(p.filename());
        auto eq_ci = [](std::string_view a, std::string_view b) {
            if (a.size() != b.size()) return false;
            for (std::size_t i = 0; i < a.size(); ++i) {
                char ca = (a[i] >= 'A' && a[i] <= 'Z') ? static_cast<char>(a[i] - 'A' + 'a') : a[i];
                char cb = (b[i] >= 'A' && b[i] <= 'Z') ? static_cast<char>(b[i] - 'A' + 'a') : b[i];
                if (ca != cb) return false;
            }
            return true;
        };
        if (!eq_ci(leaf, folder) && !eq_ci(leaf, app_id)) {
            return (p / fs::from_utf8(folder)).lexically_normal();
        }
    }
    return p;
}

InstallDirValidation validate_install_root(const stdfs::path& candidate, std::string_view app_id,
                                           std::uint64_t required_bytes) {
    InstallDirValidation v;
    v.required_bytes = required_bytes;

    if (candidate.empty()) {
        v.error_code = Errc::invalid_argument;
        v.message = "Installation directory must not be empty.";
        return v;
    }
    const std::string raw_utf8 = fs::to_utf8(candidate);
    if (raw_utf8.find('\0') != std::string::npos) {
        v.error_code = Errc::unsafe_path;
        v.message = "Installation directory contains invalid characters.";
        return v;
    }
    for (const auto& part : candidate) {
        if (part == "..") {
            v.error_code = Errc::unsafe_path;
            v.message = "Installation directory must not contain '..' path traversal components.";
            return v;
        }
    }

    stdfs::path p = candidate;
    if (!p.is_absolute()) {
        std::error_code ec;
        p = stdfs::absolute(p, ec);
        if (ec || !p.is_absolute()) {
            v.error_code = Errc::invalid_argument;
            v.message = "Installation directory must be a valid absolute path.";
            return v;
        }
    }
    p = p.lexically_normal();
    if (p.filename().empty() && p.has_parent_path() && !is_filesystem_root(p)) {
        p = p.parent_path();
    }
    v.normalized_path = p;

    if (is_forbidden_system_root(p)) {
        v.error_code = Errc::unsafe_path;
        v.message = std::format("Cannot install directly into protected system or root folder '{}'. Choose a "
                                "dedicated application subfolder instead.",
                                fs::to_utf8(p));
        return v;
    }

    if (package::is_valid_app_id(app_id)) {
        if (auto up = user_paths_for(app_id); up) {
            if (paths_overlap(p, up->data_dir) || paths_overlap(p, up->config_dir) || paths_overlap(p, up->cache_dir)) {
                v.error_code = Errc::unsafe_path;
                v.message = "Installation directory overlaps with user application data directory; choose a separate "
                            "folder so updates and uninstalls never affect user data.";
                return v;
            }
        }
    }

    std::error_code ec;
    const auto st = stdfs::symlink_status(p, ec);
    if (!ec && stdfs::exists(st)) {
        if (stdfs::is_symlink(st) || !stdfs::is_directory(st)) {
            v.error_code = Errc::already_exists;
            v.message = std::format("Target path '{}' exists and is not a directory.", fs::to_utf8(p));
            return v;
        }
        if (auto existing = load_state(Layout{p}); existing) {
            if (!app_id.empty() && existing->app_id != app_id) {
                v.error_code = Errc::already_exists;
                v.message = std::format("Folder '{}' already contains a different application ({}).", fs::to_utf8(p),
                                        existing->app_id);
                return v;
            }
            v.existing_same_app = true;
            v.existing_version = existing->current;
        } else if (!stdfs::is_empty(p, ec) && !contains_only_remnants(p)) {
            v.error_code = Errc::already_exists;
            v.message = std::format("Folder '{}' is not empty. Choose an empty folder or a new subfolder.",
                                    fs::to_utf8(p));
            return v;
        }
    }

    const stdfs::path probe_dir = nearest_existing_ancestor(p);
    if (probe_dir.empty() || !stdfs::is_directory(probe_dir, ec)) {
        v.error_code = Errc::not_found;
        v.message = std::format("Drive or parent folder for '{}' does not exist.", fs::to_utf8(p));
        return v;
    }

    const auto probe = fs::probe_directory_writable(probe_dir);
    v.writable = probe.writable;
    v.read_only = probe.read_only_filesystem;
    if (!probe.writable) {
        v.error_code = Errc::permission_denied;
        v.message = probe.read_only_filesystem
                        ? std::format("Target volume for '{}' is read-only.", fs::to_utf8(p))
                        : std::format("No write permission for '{}'. Choose a folder you can write to.",
                                      fs::to_utf8(p));
        return v;
    }

    if (auto space = fs::disk_space(probe_dir); space) {
        v.available_bytes = space->available_bytes;
        if (required_bytes > 0 && space->available_bytes < required_bytes) {
            v.disk_space_ok = false;
            v.error_code = Errc::disk_full;
            v.message = std::format("Not enough free disk space at '{}' (need {:.1f} MB, available {:.1f} MB).",
                                    fs::to_utf8(p), static_cast<double>(required_bytes) / (1024.0 * 1024.0),
                                    static_cast<double>(space->available_bytes) / (1024.0 * 1024.0));
            return v;
        }
    }

    v.ok = true;
    v.error_code = Errc::ok;
    return v;
}

std::optional<stdfs::path> discover_installed_root(std::string_view app_id) {
    if (!package::is_valid_app_id(app_id)) return std::nullopt;
    if (auto reg = integration::find_registered_install_root(app_id); reg) {
        if (auto st = load_state(Layout{*reg}); st && st->app_id == app_id) {
            return *reg;
        }
    }
    if (auto def = default_install_root(app_id); def) {
        if (auto st = load_state(Layout{*def}); st && st->app_id == app_id) {
            return *def;
        }
    }
    return std::nullopt;
}

Result<InstallResult> install(const InstallOptions& o, const CancelToken& cancel) {
    DIST_TRY(crypto::initialize());
    DIST_ASSIGN(const package::Root root, package::verify_initial_root(o.root_metadata));
    DIST_TRY(package::check_not_expired(root.expires, platform::unix_now(), "root metadata"));
    DIST_ASSIGN(const package::Manifest manifest, package::read_manifest(o.package, root));
    if (manifest.os != platform::current_os() ||
        !platform::is_arch_compatible(manifest.os, manifest.arch, platform::current_arch())) {
        return fail(Errc::incompatible, std::format("package targets {}/{}, this system is {}/{}", manifest.os,
                                                    manifest.arch, platform::current_os(), platform::current_arch()));
    }
    if (!package::is_valid_channel(o.channel)) return fail(Errc::invalid_argument, "invalid channel " + o.channel);

    Layout layout;
    if (o.install_root) {
        layout.root = *o.install_root;
    } else {
        DIST_ASSIGN(layout.root, default_install_root(manifest.app_id));
    }

    const std::uint64_t required_bytes = manifest.total_bytes() + (4ull << 20);
    const auto dir_check = validate_install_root(layout.root, manifest.app_id, required_bytes);
    if (!dir_check.ok) {
        return fail(dir_check.error_code, dir_check.message);
    }
    layout.root = dir_check.normalized_path;
    const std::string version = manifest.version.to_string();
    log(o.logger, LogLevel::info, std::format("installing {} {} into {}", manifest.app_id, version, fs::to_utf8(layout.root)));

    // Existing installation: only an installation of the same application may
    // be upgraded or repaired in place; anything else is refused. Leftover
    // Distributor remnants (e.g. Windows distributor-updater.exe or .*.old
    // files after an uninstall) are cleaned up automatically so reinstalling
    // never fails with already_exists.
    std::optional<InstallState> existing;
    std::error_code ec;
    if (stdfs::exists(layout.root, ec)) {
        auto st = load_state(layout);
        if (st) {
            if (st->app_id != manifest.app_id) {
                return fail(Errc::already_exists, "directory contains a different application: " + st->app_id);
            }
            existing = std::move(*st);
            sweep_stale_old_files(layout.root);
        } else if (!stdfs::is_empty(layout.root, ec)) {
            bool all_remnants = true;
            std::vector<stdfs::path> remnants;
            for (auto it = stdfs::directory_iterator(layout.root, ec); !ec && it != stdfs::directory_iterator();
                 it.increment(ec)) {
                if (!is_distributor_remnant(*it)) {
                    all_remnants = false;
                    break;
                }
                remnants.push_back(it->path());
            }
            if (!all_remnants) {
                return fail(Errc::already_exists, "install directory is not empty: " + fs::to_utf8(layout.root));
            }
            log(o.logger, LogLevel::info,
                "cleaning up leftover files from a previous installation in " + fs::to_utf8(layout.root));
            for (const auto& p : remnants) {
                std::error_code rec;
                stdfs::remove_all(p, rec);
            }
        }
    }

    for (const auto& dir : {layout.root, layout.versions_dir(), layout.state_dir(), layout.trust_dir(), layout.cache_dir(),
                            layout.state_dir() / "manifests"}) {
        DIST_TRY(fs::create_directories(dir));
    }
    DIST_ASSIGN(auto state_lock, lock_state(layout));
    DIST_ASSIGN(auto update_lock, fs::FileLock::try_acquire(layout.update_lock()));

    const stdfs::path final_dir = layout.version_dir(version);
    const bool reuse = existing && existing->current == version && stdfs::is_directory(final_dir, ec) &&
                       package::verify_tree(final_dir, manifest).has_value();
    if (!reuse) {
        const stdfs::path staging = fs::temp_sibling(final_dir, "staging");
        package::ExpectedIdentity expect{manifest.app_id, manifest.os, manifest.arch, manifest.version};
        DIST_TRY(package::extract_package(o.package, staging, root, expect, o.progress, cancel));
        if (stdfs::exists(final_dir, ec)) {
            if (existing && (existing->current == version || existing->last_known_good == version)) {
                // Repair of an active version: move the damaged tree aside first.
                const stdfs::path damaged = fs::temp_sibling(final_dir, "damaged");
                DIST_TRY(fs::rename_replace(final_dir, damaged));
                (void)fs::remove_all(damaged);
            } else {
                DIST_TRY(fs::remove_all(final_dir));
            }
        }
        if (auto moved = fs::rename_replace(staging, final_dir); !moved) {
            (void)fs::remove_all(staging);
            return std::unexpected(moved.error());
        }
        DIST_TRY(fs::sync_directory(layout.versions_dir()));
    }
    DIST_TRY(fs::write_file_atomic(layout.manifest_file(version), package::serialize_manifest(manifest)));

    std::string launcher_name = o.launcher_name;
    if (launcher_name.empty()) {
        launcher_name = fs::to_utf8(fs::from_utf8(manifest.entry).stem());
    }
    if (launcher_name.empty() || launcher_name == updater_basename || launcher_name.find_first_of("/\\") != std::string::npos) {
        return fail(Errc::invalid_argument, "invalid launcher name " + launcher_name);
    }
    if (!o.launcher_binary.empty()) DIST_TRY(copy_prefix(o.launcher_binary, layout.launcher(launcher_name), 0));
    if (!o.updater_binary.empty()) DIST_TRY(copy_prefix(o.updater_binary, layout.updater(), o.updater_binary_size));

    // Optional CLI shim installation (<root>/bin/<cli_name>[.exe]).
    // Completely skipped when no CLI entry is configured or --no-cli is passed.
    std::string cli_name;
    std::string cli_entry;
    std::string cli_link;
    if (o.install_cli && !o.cli_entry.empty()) {
        DIST_TRY(package::validate_relative_path(o.cli_entry, manifest.os));
        const stdfs::path cli_target = final_dir / fs::from_utf8(o.cli_entry);
        if (!stdfs::is_regular_file(cli_target, ec)) {
            return fail(Errc::not_found, "CLI executable '" + o.cli_entry + "' not found in package");
        }
        cli_entry = o.cli_entry;
        cli_name = o.cli_name.empty() ? fs::to_utf8(fs::from_utf8(cli_entry).stem()) : o.cli_name;
        if (!is_valid_cli_name(cli_name)) {
            return fail(Errc::invalid_argument, "invalid CLI command name '" + cli_name + "'");
        }
        if (existing && !existing->cli_name.empty() && existing->cli_name != cli_name) {
            if (!existing->cli_link.empty()) {
                (void)integration::unregister_cli_link(fs::from_utf8(existing->cli_link),
                                                       layout.cli_shim(existing->cli_name));
            }
            stdfs::remove(layout.cli_shim(existing->cli_name), ec);
        }
        if (!o.cli_shim_binary.empty()) {
            DIST_TRY(fs::create_directories(layout.bin_dir()));
            const stdfs::path shim_path = layout.cli_shim(cli_name);
            DIST_TRY(copy_prefix(o.cli_shim_binary, shim_path, 0));
            if (o.desktop_integration || o.cli_link_dir.has_value()) {
                if (auto linked = integration::register_cli_link(cli_name, shim_path, o.cli_link_dir); linked) {
                    if (!linked->empty()) cli_link = fs::to_utf8(*linked);
                } else {
                    log(o.logger, LogLevel::warning, "CLI symlink registration skipped: " + linked.error().describe());
                }
            }
        }
    } else if (existing && !existing->cli_name.empty()) {
        if (!existing->cli_link.empty()) {
            (void)integration::unregister_cli_link(fs::from_utf8(existing->cli_link),
                                                   layout.cli_shim(existing->cli_name));
        }
        (void)fs::remove_all(layout.bin_dir());
    }

    // Trust: a newer trusted root already on disk is never replaced by an
    // older one shipped in an installer.
    bool write_root = true;
    if (auto current_root = fs::read_file(layout.root_metadata(), 1u << 20); current_root) {
        if (auto r = package::verify_initial_root(*current_root); r && r->app_id == root.app_id && r->version > root.version) {
            write_root = false;
        }
    }
    if (write_root) DIST_TRY(fs::write_file_atomic(layout.root_metadata(), o.root_metadata));

    std::vector<std::string> effective_schemes;
    if (o.url_schemes.has_value()) {
        DIST_ASSIGN(effective_schemes, package::normalize_url_schemes(*o.url_schemes));
    } else {
        effective_schemes = manifest.url_schemes;
    }

    InstallState s = existing.value_or(InstallState{});
    const std::vector<std::string> previous_schemes = existing ? existing->url_schemes : std::vector<std::string>{};
    const bool upgraded = existing.has_value() && existing->current != version;
    s.app_id = manifest.app_id;
    s.app_name = manifest.app_name;
    s.channel = o.channel;
    s.os = manifest.os;
    s.arch = manifest.arch;
    s.launcher = launcher_name;
    s.entry = manifest.entry;
    s.cli_name = cli_name;
    s.cli_entry = cli_entry;
    s.cli_link = cli_link;
    s.url_schemes = effective_schemes;
    if (!o.icon.empty() || !existing) s.icon = o.icon;
    if (!o.publisher.empty() || !existing) s.publisher = o.publisher;
    if (!o.source_url.empty() || !existing) s.source_url = o.source_url;
    s.install_kind = "distributor";
    if (upgraded) {
        s.last_known_good = existing->trial ? existing->last_known_good : existing->current;
    } else if (!existing) {
        s.last_known_good = version;
        s.installed_at = platform::unix_now();
    }
    s.current = version;
    s.trial.reset();  // a deliberate (re)installation is trusted as healthy
    s.pending.reset();
    std::erase(s.blocked, version);
    s.root_version = std::max(s.root_version, root.version);
    s.updated_at = platform::unix_now();
    DIST_TRY(save_state(layout, s));
    collect_garbage(s, layout);

    if (o.desktop_integration) {
        integration::DesktopEntry entry;
        entry.app_id = s.app_id;
        entry.name = s.app_name;
        entry.launcher = layout.launcher(launcher_name);
        entry.uninstaller = layout.updater();
        entry.version = version;
        entry.publisher = s.publisher;
        entry.url_schemes = effective_schemes;
        entry.previous_url_schemes = previous_schemes;
        if (!s.icon.empty()) {
            if (auto ok = package::validate_relative_path(s.icon, manifest.os); ok) {
                const stdfs::path icon_candidate = final_dir / fs::from_utf8(s.icon);
                std::error_code iec;
                if (stdfs::is_regular_file(icon_candidate, iec)) entry.icon = icon_candidate;
            }
        }
        if (auto size = fs::directory_size(final_dir); size) entry.estimated_size = *size;
        if (auto reg = integration::register_application(entry); !reg) {
            log(o.logger, LogLevel::warning, "desktop integration failed: " + reg.error().describe());
        } else if (!s.desktop_integrated) {
            s.desktop_integrated = true;
            (void)save_state(layout, s);
        }
    }
    log(o.logger, LogLevel::info, "installed " + version);
    return InstallResult{layout, version, upgraded};
}

Result<> uninstall(const UninstallOptions& o) {
    DIST_ASSIGN(const InstallState s, load_state(o.layout));
    DIST_ASSIGN(auto lock, lock_state(o.layout));
    auto update_lock = fs::FileLock::try_acquire(o.layout.update_lock());
    if (!update_lock) return fail(Errc::busy, "an update is in progress; try again later");
    if (o.remove_desktop_integration) (void)integration::unregister_application(s.app_id, s.url_schemes);
    if (!s.cli_link.empty() && !s.cli_name.empty()) {
        (void)integration::unregister_cli_link(fs::from_utf8(s.cli_link), o.layout.cli_shim(s.cli_name));
    }
    // Delete the commit point first: a half-removed tree is then no longer
    // considered an installation.
    std::error_code ec;
    stdfs::remove(o.layout.state_file(), ec);
    for (const auto& dir : {o.layout.versions_dir(), o.layout.cache_dir(), o.layout.trust_dir(), o.layout.bin_dir()}) {
        DIST_TRY(fs::remove_all(dir));
    }
    stdfs::remove(o.layout.launcher(s.launcher), ec);
#if !defined(_WIN32)
    stdfs::remove(o.layout.updater(), ec);
    lock = {};
    update_lock = fs::FileLock{};
    DIST_TRY(fs::remove_all(o.layout.state_dir()));
    stdfs::remove(o.layout.root, ec);  // only if now empty
#else
    lock = {};
    update_lock = fs::FileLock{};
    (void)fs::remove_all(o.layout.state_dir());
    sweep_stale_old_files(o.layout.root);
    // When running from inside <root>, updater.exe cannot delete itself while
    // executing. Try immediate removal first; if files remain locked, spawn a
    // detached hidden per-user cleanup helper (requires no admin elevation,
    // unlike MOVEFILE_DELAY_UNTIL_REBOOT) so <root> disappears cleanly right
    // after this process exits.
    stdfs::remove(o.layout.updater(), ec);
    ec.clear();
    stdfs::remove(o.layout.root, ec);
    ec.clear();
    if (stdfs::exists(o.layout.updater(), ec) || stdfs::exists(o.layout.root, ec)) {
        schedule_windows_self_cleanup(o.layout.updater(), o.layout.root);
    }
#endif
    return {};
}

Result<> verify_installation(const Layout& layout) {
    DIST_ASSIGN(const InstallState s, load_state(layout));
    DIST_ASSIGN(const std::string text, fs::read_file(layout.manifest_file(s.current), 64u << 20));
    DIST_ASSIGN(const package::Manifest m, package::parse_manifest(text));
    return package::verify_tree(layout.version_dir(s.current), m);
}

}  // namespace distributor::core
