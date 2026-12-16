// SPDX-License-Identifier: MIT
// distributor-updater: installer bootstrapper, update applier and uninstaller.
//
//   <setup>                          run as a self-extracting installer when a
//                                    payload is appended (see Bundle.hpp)
//   distributor-updater apply --root R --wait-pid P [--timeout S] [--restart] [-- args]
//   distributor-updater uninstall [--root R]
//   distributor-updater --version
#include "../common/Args.hpp"
#include "core/Install.hpp"
#include "core/State.hpp"
#include "foundation/Fs.hpp"
#include "foundation/Process.hpp"
#include "foundation/Runtime.hpp"
#include "package/Bundle.hpp"
#if defined(__APPLE__)
#include "platform/macos/PlatformApple.hpp"
#endif
#if defined(_WIN32)
#include "WinGui.hpp"
#elif defined(__linux__)
#include "LinuxGui.hpp"
#endif

#include <nlohmann/json.hpp>

#include <charconv>
#include <cstdio>
#include <format>
#include <functional>
#include <iostream>

#if defined(_WIN32)
#include <windows.h>
#include <shellapi.h>
#elif defined(__APPLE__) || defined(__linux__)
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace distributor;

namespace {

enum Exit : int { ok = 0, usage = 2, failed = 1, busy = 3, timeout = 4 };

#if defined(_WIN32)
bool g_has_console_io = false;

bool use_win_gui(bool quiet) {
    if (quiet || g_has_console_io) return false;
    if (const auto no_gui = platform::env("DISTRIBUTOR_NO_GUI");
        no_gui && (*no_gui == "1" || *no_gui == "true")) {
        return false;
    }
    return true;
}
#endif

void say(bool quiet, std::string_view m) {
    if (!quiet) std::fprintf(stdout, "%.*s\n", static_cast<int>(m.size()), m.data());
}
void report(std::string_view m) { std::fprintf(stderr, "distributor-updater: %.*s\n", static_cast<int>(m.size()), m.data()); }

void report_gui_error(bool quiet, std::string_view title, std::string_view header, std::string_view details) {
    report(details);
#if defined(_WIN32)
    if (use_win_gui(quiet)) updater_gui::show_error_dialog(title, header, details);
#elif defined(__linux__)
    if (!quiet && linux_gui::is_gui_session()) linux_gui::show_error(title, std::format("{}\n\n{}", header, details));
#elif defined(__APPLE__)
    const auto no_gui = platform::env("DISTRIBUTOR_NO_GUI");
    const bool suppressed = no_gui && (*no_gui == "1" || *no_gui == "true");
    if (!quiet && !suppressed && !::isatty(STDOUT_FILENO)) {
        process::SpawnOptions o;
        o.executable = "/usr/bin/osascript";
        o.args = {"-e", "on run argv",
                  "-e", "display alert (item 1 of argv) message (item 2 of argv) as critical",
                  "-e", "end run",
                  "--", std::string(header.empty() ? title : header), std::string(details)};
        (void)process::run(o);
    }
#else
    (void)quiet;
    (void)title;
    (void)header;
#endif
}

#if defined(__APPLE__)
std::string shell_single_quote(std::string_view s) {
    std::string out = "'";
    for (const char c : s) {
        if (c == '\'') out += "'\\''";
        else out.push_back(c);
    }
    out.push_back('\'');
    return out;
}

Result<> swap_macos_bundle_in_place(const std::filesystem::path& staged_app, const std::filesystem::path& target_app,
                                    const std::filesystem::path& backup_app, const std::shared_ptr<Logger>& log) {
    (void)platform::macos::clear_quarantine(staged_app);
    if (auto v = platform::macos::verify_codesign(staged_app); !v) {
        log->warn("staged .app codesign check: " + v.error().describe());
    }

    const auto parent = target_app.parent_path();
    std::error_code ec;
    if (!parent.empty() && ::access(parent.c_str(), W_OK) == 0) {
        std::filesystem::path swapped_old = staged_app;
        if (auto sw = platform::macos::swap_app_bundle(staged_app, target_app); !sw) {
            // Cross-volume fallback: ditto into a hidden sibling on the target volume, then RENAME_SWAP.
            const auto sibling = parent / fs::from_utf8(std::format(".distributor-staging-{}.app", process::current_pid()));
            (void)fs::remove_all(sibling);
            DIST_TRY(platform::macos::ditto_copy(staged_app, sibling));
            (void)platform::macos::clear_quarantine(sibling);
            if (auto sw2 = platform::macos::swap_app_bundle(sibling, target_app); !sw2) {
                (void)fs::remove_all(sibling);
                return sw2;
            }
            swapped_old = sibling;
        }
        if (!backup_app.empty()) {
            (void)fs::remove_all(backup_app);
            (void)fs::create_directories(backup_app.parent_path());
            std::filesystem::rename(swapped_old, backup_app, ec);
            if (ec) {
                (void)platform::macos::ditto_copy(swapped_old, backup_app);
                (void)fs::remove_all(swapped_old);
            }
        } else {
            (void)fs::remove_all(swapped_old);
        }
        return {};
    }

    // Elevated swap via macOS standard administrator authentication dialog (Velopack UpdateMac strategy).
    const std::string pid_str = std::to_string(process::current_pid());
    const auto new_sib = parent / fs::from_utf8(std::format(".distributor-new-{}.app", pid_str));
    const auto old_sib = parent / fs::from_utf8(std::format(".distributor-old-{}.app", pid_str));
    const std::string cmd =
        "set -e; "
        "rm -rf " + shell_single_quote(new_sib.string()) + " " + shell_single_quote(old_sib.string()) + "; "
        "/usr/bin/ditto " + shell_single_quote(staged_app.string()) + " " + shell_single_quote(new_sib.string()) + "; "
        "/usr/bin/xattr -dr com.apple.quarantine " + shell_single_quote(new_sib.string()) + " 2>/dev/null || true; "
        "mv " + shell_single_quote(target_app.string()) + " " + shell_single_quote(old_sib.string()) + "; "
        "if ! mv " + shell_single_quote(new_sib.string()) + " " + shell_single_quote(target_app.string()) + "; then "
        "  mv " + shell_single_quote(old_sib.string()) + " " + shell_single_quote(target_app.string()) + " || true; "
        "  rm -rf " + shell_single_quote(new_sib.string()) + "; exit 1; "
        "fi; "
        "rm -rf " + shell_single_quote(old_sib.string());

    process::SpawnOptions osa;
    osa.executable = "/usr/bin/osascript";
    osa.args = {"-e", "on run argv",
                "-e", "do shell script (item 1 of argv) with administrator privileges",
                "-e", "end run",
                "--", cmd};
    DIST_ASSIGN(const int rc, process::run(osa));
    if (rc != 0) {
        return fail(Errc::permission_denied, "administrator authorization was cancelled or failed while replacing " +
                                                 fs::to_utf8(target_app));
    }
    return {};
}
#endif

#if defined(__linux__)
Result<> copy_dir_tree_linux(const std::filesystem::path& src, const std::filesystem::path& dst) {
    std::error_code ec;
    std::filesystem::create_directories(dst, ec);
    if (ec) return fail_system(ec, "create staging dir " + fs::to_utf8(dst));
    std::filesystem::copy(src, dst,
                          std::filesystem::copy_options::recursive | std::filesystem::copy_options::copy_symlinks |
                              std::filesystem::copy_options::overwrite_existing,
                          ec);
    if (ec) return fail_system(ec, "copy update tree to " + fs::to_utf8(dst));
    return {};
}

void chown_recursive_matching(const std::filesystem::path& dir, uid_t uid, gid_t gid) {
    (void)::lchown(dir.c_str(), uid, gid);
    std::error_code ec;
    for (auto it = std::filesystem::recursive_directory_iterator(
             dir, std::filesystem::directory_options::skip_permission_denied, ec);
         !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        (void)::lchown(it->path().c_str(), uid, gid);
    }
}

bool is_safe_linux_swap_target(const std::filesystem::path& p) {
    if (!p.is_absolute()) return false;
    const std::string s = fs::to_utf8(p.lexically_normal());
    if (s.find("..") != std::string::npos) return false;
    for (std::string_view forbidden :
         {"/", "/bin", "/boot", "/dev", "/etc", "/home", "/lib", "/lib64", "/opt", "/proc", "/root", "/run", "/sbin",
          "/srv", "/sys", "/tmp", "/usr", "/usr/bin", "/usr/local", "/var"}) {
        if (s == forbidden) return false;
    }
    std::error_code ec;
    const auto st = std::filesystem::symlink_status(p, ec);
    return !ec && std::filesystem::is_directory(st) && !std::filesystem::is_symlink(st);
}

Result<> swap_linux_dir_atomic(const std::filesystem::path& staged_dir, const std::filesystem::path& target_dir,
                               const std::filesystem::path& backup_dir, bool preserve_target_owner) {
    if (!is_safe_linux_swap_target(target_dir)) {
        return fail(Errc::unsafe_path, "refusing to swap unsafe target directory: " + fs::to_utf8(target_dir));
    }
    const auto parent = target_dir.parent_path();
    const std::string pid_str = std::to_string(process::current_pid());
    const auto new_sib = parent / fs::from_utf8(std::format(".distributor-new-{}", pid_str));
    const auto old_sib = parent / fs::from_utf8(std::format(".distributor-old-{}", pid_str));
    (void)fs::remove_all(new_sib);
    (void)fs::remove_all(old_sib);

    struct stat target_st{};
    const bool have_owner = preserve_target_owner && (::lstat(target_dir.c_str(), &target_st) == 0);

    std::error_code ec;
    bool moved_from_staged = false;
    if (!preserve_target_owner) {
        std::filesystem::rename(staged_dir, new_sib, ec);
        moved_from_staged = !ec;
    }
    if (!moved_from_staged) {
        ec.clear();
        DIST_TRY(copy_dir_tree_linux(staged_dir, new_sib));
    }
    if (have_owner) {
        chown_recursive_matching(new_sib, target_st.st_uid, target_st.st_gid);
    }

    std::filesystem::rename(target_dir, old_sib, ec);
    if (ec) {
        if (moved_from_staged) {
            std::error_code rec;
            std::filesystem::rename(new_sib, staged_dir, rec);
        } else {
            (void)fs::remove_all(new_sib);
        }
        return fail_system(ec, "rename existing target aside: " + fs::to_utf8(target_dir));
    }
    std::filesystem::rename(new_sib, target_dir, ec);
    if (ec) {
        // Immediate 1-step rollback so the existing application stays intact.
        std::error_code rbec;
        std::filesystem::rename(old_sib, target_dir, rbec);
        (void)fs::remove_all(new_sib);
        return fail_system(ec, "install updated directory into " + fs::to_utf8(target_dir));
    }
    if (!backup_dir.empty()) {
        (void)fs::remove_all(backup_dir);
        (void)fs::create_directories(backup_dir.parent_path());
        std::filesystem::rename(old_sib, backup_dir, ec);
        if (ec) (void)fs::remove_all(old_sib);
    } else {
        (void)fs::remove_all(old_sib);
    }
    return {};
}

int apply_privileged(const tools::Args& args) {
    const auto staged = args.value("staged");
    const auto target = args.value("target");
    if (!staged || !target) {
        report("apply-privileged requires --staged and --target");
        return usage;
    }
    const auto staged_p = fs::from_utf8(*staged);
    const auto target_p = fs::from_utf8(*target);
    std::error_code ec;
    if (!staged_p.is_absolute() || !std::filesystem::is_directory(staged_p, ec) ||
        std::filesystem::is_symlink(std::filesystem::symlink_status(staged_p, ec))) {
        report("invalid --staged directory");
        return usage;
    }
    if (auto sw = swap_linux_dir_atomic(staged_p, target_p, {}, /*preserve_target_owner=*/true); !sw) {
        report(sw.error().describe());
        return failed;
    }
    return ok;
}
#endif

std::shared_ptr<Logger> make_logger(bool verbose, bool quiet) {
    return std::make_shared<Logger>(
        [quiet](LogLevel level, std::string_view m) {
            if (quiet && level < LogLevel::warning) return;
            std::fprintf(level >= LogLevel::warning ? stderr : stdout, "%.*s\n", static_cast<int>(m.size()), m.data());
        },
        verbose ? LogLevel::debug : LogLevel::info);
}

std::optional<std::int64_t> parse_int64(std::string_view s) {
    if (s.empty()) return std::nullopt;
    std::int64_t v = 0;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc{} || ptr != s.data() + s.size()) return std::nullopt;
    return v;
}

int apply(const tools::Args& args, const std::filesystem::path& self) {
    (void)self;
    const bool quiet = args.flag("quiet") || args.flag("silent");
    const auto root = args.value("root");
    if (!root) {
        report("apply requires --root");
        return usage;
    }
    const core::Layout layout{fs::from_utf8(*root)};
    const auto log = make_logger(args.flag("verbose"), quiet);
    std::optional<std::filesystem::path> cli_target;
    if (const auto t = args.value("target"); t && !t->empty()) {
        cli_target = fs::from_utf8(*t);
    }

    std::optional<std::int64_t> wait_pid;
    std::int64_t wait_seconds = 120;
    if (const auto pid_str = args.value("wait-pid")) {
        const auto pid = parse_int64(*pid_str);
        const auto seconds = parse_int64(args.value("timeout").value_or("120"));
        if (!pid || *pid <= 0 || !seconds || *seconds < 0) {
            report("invalid --wait-pid or --timeout value");
            return usage;
        }
        wait_pid = *pid;
        wait_seconds = *seconds;
    }

    // Read display metadata upfront so the update progress dialog shows the real app name & version.
    std::string app_name = "Application";
    std::string target_version;
    if (auto preview = core::load_state(layout)) {
        if (!preview->app_name.empty()) app_name = preview->app_name;
        else if (!preview->app_id.empty()) app_name = preview->app_id;
        if (preview->pending) target_version = *preview->pending;
    }
    const std::string title = std::format("{} Update", app_name);
    const std::string header = target_version.empty()
                                   ? std::format("Updating {}...", app_name)
                                   : std::format("Updating {} to {}...", app_name, target_version);

    int rc = ok;
    std::string error_header;
    std::string error_details;

    auto run_apply = [&](const std::function<void(int, std::string)>& on_stage) {
        if (wait_pid) {
            on_stage(-1, std::format("Waiting for {} to close...", app_name));
            log->info(std::format("waiting for process {} to exit", *wait_pid));
            if (auto waited = process::wait_for_exit(*wait_pid, std::chrono::seconds(wait_seconds)); !waited) {
                // Never terminate the application: it may be saving user data.
                error_header = std::format("{} did not close in time.", app_name);
                error_details = "The update stays ready and will be applied the next time you start the app.";
                rc = timeout;
                return;
            }
        }
        on_stage(40, target_version.empty() ? std::format("Applying update for {}...", app_name)
                                            : std::format("Applying {} {}...", app_name, target_version));
        {
            auto lock = core::lock_state(layout);
            if (!lock) {
                error_header = std::format("Could not apply update for {}.", app_name);
                error_details = lock.error().describe();
                rc = lock.error().code == Errc::busy ? busy : failed;
                return;
            }
            auto state = core::load_state(layout);
            if (!state) {
                error_header = std::format("Could not read installation state for {}.", app_name);
                error_details = state.error().describe();
                rc = failed;
                return;
            }
            const std::optional<std::filesystem::path> target_path =
                cli_target ? cli_target
                           : (!state->target_path.empty() ? std::optional<std::filesystem::path>(fs::from_utf8(state->target_path))
                                                          : std::nullopt);
            if (state->pending) {
                if (target_path) {
                    const std::string next_ver = *state->pending;
                    const std::string prev_ver = state->current;
                    const auto staged_dir = layout.version_dir(next_ver);
#if defined(__APPLE__)
                    std::filesystem::path staged_app = staged_dir / target_path->filename();
                    std::error_code aec;
                    if (!std::filesystem::is_directory(staged_app, aec)) {
                        staged_app.clear();
                        for (auto it = std::filesystem::directory_iterator(staged_dir, aec);
                             !aec && it != std::filesystem::directory_iterator(); it.increment(aec)) {
                            if (it->is_directory(aec) && it->path().extension() == ".app") {
                                staged_app = it->path();
                                break;
                            }
                        }
                    }
                    if (staged_app.empty()) {
                        error_header = std::format("Could not find updated {} bundle.", app_name);
                        error_details = "Staged update did not contain an .app bundle: " + fs::to_utf8(staged_dir);
                        rc = failed;
                        return;
                    }
                    const auto backup_app = layout.root / "backup" / target_path->filename();
                    if (auto sw = swap_macos_bundle_in_place(staged_app, *target_path, backup_app, log); !sw) {
                        error_header = std::format("Could not replace {}.", app_name);
                        error_details = sw.error().describe();
                        state->last_error = sw.error().message;
                        (void)core::save_state(layout, *state);
                        rc = failed;
                        return;
                    }
#elif defined(__linux__)
                    // Preserve & update package-manager install.json inside /opt/<app_id> when present.
                    const core::Layout target_layout{*target_path};
                    if (auto pkg_st = core::load_state(target_layout); pkg_st) {
                        pkg_st->current = next_ver;
                        pkg_st->last_known_good = prev_ver;
                        pkg_st->pending.reset();
                        pkg_st->updated_at = platform::unix_now();
                        (void)fs::create_directories(staged_dir / "state");
                        (void)fs::write_file_atomic(staged_dir / "state" / "install.json",
                                                    core::serialize_state(*pkg_st));
                    }
                    const bool dir_writable =
                        ::access(target_path->c_str(), W_OK) == 0 &&
                        ::access(target_path->parent_path().c_str(), W_OK) == 0;
                    if (dir_writable) {
                        const auto backup_dir = layout.root / "backup" / fs::from_utf8(prev_ver);
                        if (auto sw = swap_linux_dir_atomic(staged_dir, *target_path, backup_dir, false); !sw) {
                            error_header = std::format("Could not replace {}.", app_name);
                            error_details = sw.error().describe();
                            state->last_error = sw.error().message;
                            (void)core::save_state(layout, *state);
                            rc = failed;
                            return;
                        }
                    } else {
                        process::SpawnOptions pk;
                        pk.executable = "/usr/bin/pkexec";
                        pk.args = {self.string(), "apply-privileged", "--staged", staged_dir.string(), "--target",
                                   target_path->string()};
                        auto pk_rc = process::run(pk);
                        if (!pk_rc || *pk_rc != 0) {
                            error_header = std::format("Could not replace {}.", app_name);
                            error_details = pk_rc
                                                ? "Administrator authorization via pkexec was cancelled or failed."
                                                : pk_rc.error().describe();
                            state->last_error = error_details;
                            (void)core::save_state(layout, *state);
                            rc = failed;
                            return;
                        }
                    }
#else
                    error_header = std::format("In-place target update is not supported on this platform.");
                    error_details = fs::to_utf8(*target_path);
                    rc = failed;
                    return;
#endif
                    (void)fs::remove_all(staged_dir);
                    state->last_known_good = prev_ver;
                    state->current = next_ver;
                    state->trial.reset();
                    state->pending.reset();
                    state->last_error.clear();
                    state->updated_at = platform::unix_now();
                    if (auto saved = core::save_state(layout, *state); !saved) {
                        error_header = std::format("Could not save updated state for {}.", app_name);
                        error_details = saved.error().describe();
                        rc = failed;
                        return;
                    }
                    log->info("in-place updated " + fs::to_utf8(*target_path) + " to version " + state->current);
                } else {
#if defined(__APPLE__)
                    // If an .app bundle sits at <root>/<name>.app and the staged tree
                    // contains a matching .app bundle, clear quarantine, verify codesign,
                    // and swap atomically via renamex_np(RENAME_SWAP) preserving the
                    // previous bundle as a 1-step rollback backup.
                    const auto staged_dir = layout.version_dir(*state->pending);
                    std::error_code aec;
                    for (auto it = std::filesystem::directory_iterator(staged_dir, aec);
                         !aec && it != std::filesystem::directory_iterator(); it.increment(aec)) {
                        if (it->is_directory(aec) && it->path().extension() == ".app") {
                            const auto installed_app = layout.root / it->path().filename();
                            if (std::filesystem::is_directory(installed_app, aec)) {
                                (void)platform::macos::clear_quarantine(it->path());
                                if (auto v = platform::macos::verify_codesign(it->path()); !v) {
                                    log->warn("staged .app codesign check: " + v.error().describe());
                                }
                                if (auto sw = platform::macos::swap_app_bundle(it->path(), installed_app); !sw) {
                                    error_header = std::format("Could not replace {}.", app_name);
                                    error_details = sw.error().describe();
                                    rc = failed;
                                    return;
                                }
                            }
                            break;
                        }
                    }
#endif
                    if (auto activated = core::activate_pending(*state, layout); !activated) {
                        error_header = std::format("Could not activate {} {}.", app_name, *state->pending);
                        error_details = activated.error().describe();
                        state->last_error = activated.error().message;
                        (void)core::save_state(layout, *state);
                        rc = failed;
                        return;
                    }
                    if (auto saved = core::save_state(layout, *state); !saved) {
                        error_header = std::format("Could not save updated state for {}.", app_name);
                        error_details = saved.error().describe();
                        rc = failed;
                        return;
                    }
                    log->info("activated version " + state->current);
                }
            }
            on_stage(85, std::format("Starting {} {}...", app_name, state->current));
            if (args.flag("restart")) {
                process::SpawnOptions launch;
                launch.detached = true;
                if (target_path) {
#if defined(__APPLE__)
                    launch.executable = "/usr/bin/open";
                    launch.args = {"-n", target_path->string()};
                    if (!args.trailing().empty()) {
                        launch.args.emplace_back("--args");
                        for (const auto& a : args.trailing()) launch.args.push_back(a);
                    }
#else
                    launch.executable = *target_path / fs::from_utf8(state->entry);
                    launch.args = args.trailing();
#endif
                } else {
                    launch.executable = layout.launcher(state->launcher);
                    launch.args = args.trailing();
                }
                lock = std::unexpected(Error{});  // release before the launcher takes it
                if (auto pid = process::spawn(launch); !pid) {
                    error_header = std::format("{} was updated, but could not restart automatically.", app_name);
                    error_details = pid.error().describe();
                    rc = failed;
                    return;
                }
            }
        }
        on_stage(100, "Update complete.");
    };

#if defined(_WIN32)
    if (use_win_gui(quiet)) {
        CancelToken no_cancel;
        updater_gui::run_with_progress_dialog(
            title, header, std::format("Waiting for {} to close...", app_name), no_cancel,
            [&](updater_gui::ProgressReporter& ui) {
                run_apply([&](int pct, std::string msg) {
                    if (pct >= 0) ui.set_percent(pct);
                    ui.set_status(std::move(msg));
                });
            },
            /*cancellable=*/false);
    } else
#endif
    {
#if defined(__linux__)
        linux_gui::ProgressPipe linux_progress;
        const bool show_linux_gui = !quiet && linux_gui::is_gui_session();
        if (show_linux_gui) {
            linux_progress.start(title, header, /*pulsate=*/true);
        }
#endif
        run_apply([&](int pct, std::string msg) {
#if defined(__linux__)
            if (show_linux_gui) linux_progress.update(pct < 0 ? 10 : pct, msg);
#else
            (void)pct;
            (void)msg;
#endif
        });
#if defined(__linux__)
        linux_progress.finish();
#endif
    }

    if (rc != ok) {
        report_gui_error(quiet, title, error_header.empty() ? "Update failed." : error_header, error_details);
    }
    return rc;
}

int uninstall(const tools::Args& args, const std::filesystem::path& self) {
    core::Layout layout{args.value("root") ? fs::from_utf8(*args.value("root")) : self.parent_path()};
    const bool quiet = args.flag("quiet") || args.flag("silent");

    std::optional<std::int64_t> wait_pid;
    std::int64_t wait_seconds = 120;
    if (const auto pid_str = args.value("wait-pid")) {
        const auto pid = parse_int64(*pid_str);
        const auto seconds = parse_int64(args.value("timeout").value_or("120"));
        if (!pid || *pid <= 0 || !seconds || *seconds < 0) {
            report("invalid --wait-pid or --timeout value");
            return usage;
        }
        wait_pid = *pid;
        wait_seconds = *seconds;
    }

    auto state = core::load_state(layout);
    if (!state) {
        report_gui_error(quiet, "Uninstall Failed", "Could not read installation state.", state.error().describe());
        return failed;
    }
    const std::string app_name = state->app_name.empty() ? state->app_id : state->app_name;
    const std::string title = std::format("Uninstall {}", app_name);
#if defined(_WIN32)
    if (use_win_gui(quiet) && !updater_gui::confirm_uninstall_dialog(app_name)) {
        return ok;
    }
#elif defined(__linux__)
    if (!quiet && linux_gui::is_gui_session() &&
        !linux_gui::confirm(
            title, std::format("Remove {} from this computer?\n\nYour projects, media library, and personal settings "
                               "will be kept.",
                               app_name))) {
        return ok;
    }
#endif

    int rc = ok;
    std::string error_header;
    std::string error_details;

    auto run_uninstall = [&](const std::function<void(int, std::string)>& on_stage) {
        if (wait_pid) {
            on_stage(-1, std::format("Waiting for {} to close...", app_name));
            if (auto waited = process::wait_for_exit(*wait_pid, std::chrono::seconds(wait_seconds)); !waited) {
                error_header = std::format("{} is still running.", app_name);
                error_details = "Please close the application and try uninstalling again.";
                rc = timeout;
                return;
            }
        }
        on_stage(40, std::format("Removing {} files and shortcuts...", app_name));
        if (auto removed = core::uninstall({layout, !args.flag("keep-desktop")}); !removed) {
            error_header = std::format("Could not uninstall {}.", app_name);
            error_details = removed.error().describe();
            rc = removed.error().code == Errc::busy ? busy : failed;
            return;
        }
        on_stage(100, std::format("{} was uninstalled.", app_name));
    };

#if defined(_WIN32)
    if (use_win_gui(quiet)) {
        CancelToken no_cancel;
        updater_gui::run_with_progress_dialog(
            title, std::format("Uninstalling {}...", app_name),
            std::format("Removing {} files...", app_name), no_cancel,
            [&](updater_gui::ProgressReporter& ui) {
                run_uninstall([&](int pct, std::string msg) {
                    if (pct >= 0) ui.set_percent(pct);
                    ui.set_status(std::move(msg));
                });
            },
            /*cancellable=*/false);
    } else
#endif
    {
#if defined(__linux__)
        linux_gui::ProgressPipe linux_progress;
        const bool show_linux_gui = !quiet && linux_gui::is_gui_session();
        if (show_linux_gui) {
            linux_progress.start(title, std::format("Uninstalling {}...", app_name), /*pulsate=*/true);
        }
#endif
        run_uninstall([&](int pct, std::string msg) {
#if defined(__linux__)
            if (show_linux_gui) linux_progress.update(pct < 0 ? 10 : pct, msg);
#else
            (void)pct;
            (void)msg;
#endif
        });
#if defined(__linux__)
        linux_progress.finish();
#endif
    }

    if (rc != ok) {
        report_gui_error(quiet, title, error_header.empty() ? "Uninstall failed." : error_header, error_details);
        return rc;
    }

    const std::string done_msg =
        std::format("{} was uninstalled. Your documents and settings were not removed.", app_name);
    say(quiet, done_msg);
#if defined(_WIN32)
    if (use_win_gui(quiet)) {
        updater_gui::show_info_dialog(title, std::format("{} was uninstalled", app_name),
                                      "Your projects, media library, and personal settings were kept.");
    }
#elif defined(__linux__)
    if (!quiet && linux_gui::is_gui_session()) {
        linux_gui::show_info(title, done_msg);
    }
#endif
    return ok;
}

int setup(const tools::Args& args, const std::filesystem::path& self, const package::BundleLocation& loc) {
    if (args.flag("help")) {
        std::printf(
            "Usage: %s [options]\n"
            "  --root DIR       Install into DIR instead of the default per-user directory\n"
            "  --quiet          Run without interactive dialogs or progress output\n"
            "  --silent         Alias for --quiet\n"
            "  --launch         Launch the application after installing\n"
            "  --no-launch      Do not launch the application after installing\n"
            "  --no-desktop     Skip desktop/Start Menu shortcut registration\n"
            "  --no-cli         Skip optional CLI installation\n"
            "  --verbose        Print detailed installation logs\n",
            fs::to_utf8(self.filename()).c_str());
        return ok;
    }
    const bool quiet = args.flag("quiet") || args.flag("silent");
    const auto log = make_logger(args.flag("verbose"), quiet);
    std::error_code ec;
    const auto temp = std::filesystem::temp_directory_path(ec) / fs::from_utf8(std::format(
                          "distributor-setup-{}", process::current_pid()));
    (void)fs::remove_all(temp);
    auto names = package::extract_bundle(self, loc, temp);
    if (!names) {
        report_gui_error(quiet, "Setup Failed", "Could not read installer package.", names.error().describe());
        return failed;
    }
    struct Cleanup {
        std::filesystem::path p;
        ~Cleanup() { (void)fs::remove_all(p); }
    } cleanup{temp};

    auto config_text = fs::read_file(temp / "setup.json", 1u << 20);
    auto root_text = fs::read_file(temp / "root.json", 1u << 20);
    if (!config_text || !root_text) {
        report_gui_error(quiet, "Setup Failed", "Installer payload is incomplete.",
                         "Please re-download the installer and try again.");
        return failed;
    }
    const auto config = nlohmann::json::parse(*config_text, nullptr, false);
    if (config.is_discarded() || !config.is_object()) {
        report_gui_error(quiet, "Setup Failed", "Installer configuration is malformed.",
                         "Please re-download the installer and try again.");
        return failed;
    }
    const std::string app_id = config.value("app_id", std::string());
    const std::string app_name = config.value("name", std::string("Application"));
    const std::string app_version = config.value("version", std::string());
    const std::string title = std::format("{} Setup", app_name);

    core::InstallOptions o;
    o.package = temp / "app.distpkg";
    o.root_metadata = *root_text;
    o.channel = config.value("channel", std::string("stable"));
    o.source_url = config.value("source_url", std::string());
    o.launcher_name = config.value("launcher", std::string());
    o.cli_name = config.value("cli_name", std::string());
    o.cli_entry = config.value("cli_entry", std::string());
    o.install_cli = !args.flag("no-cli");
    if (const auto cld = args.value("cli-link-dir")) o.cli_link_dir = fs::from_utf8(*cld);
    o.icon = config.value("icon", std::string());
    o.publisher = config.value("publisher", std::string());
    o.launcher_binary = temp / core::executable_name("distributor-launcher");
    if (o.install_cli && !o.cli_entry.empty()) {
        const auto shim = temp / core::executable_name(core::cli_shim_basename);
        if (std::filesystem::is_regular_file(shim, ec)) o.cli_shim_binary = shim;
    }
    o.updater_binary = self;
    o.updater_binary_size = loc.payload_offset;  // strip the payload from the installed copy
    o.desktop_integration = !args.flag("no-desktop");
    o.logger = log;
    if (const auto r = args.value("root")) o.install_root = fs::from_utf8(*r);

    // Check existing installation before running interactive GUI so reinstalling
    // the exact same version shows a helpful Repair / Open Folder / Cancel dialog.
    [[maybe_unused]] bool is_upgrade = false;
    if (!app_id.empty()) {
        std::optional<std::filesystem::path> probe_root = o.install_root;
        if (!probe_root) {
            if (auto def = core::default_install_root(app_id)) probe_root = *def;
        }
        if (probe_root) {
            const core::Layout probe_layout{*probe_root};
            if (auto existing = core::load_state(probe_layout); existing && existing->app_id == app_id) {
                const auto cur_v = Version::parse(existing->current);
                const auto new_v = Version::parse(app_version);
                if (cur_v && new_v && *new_v > *cur_v) {
                    is_upgrade = true;
                }
#if defined(_WIN32)
                else if (use_win_gui(quiet) && !o.install_root && cur_v && new_v && *new_v <= *cur_v) {
                    const auto choice =
                        updater_gui::show_already_installed_dialog(app_name, existing->current, *probe_root);
                    if (choice != updater_gui::AlreadyInstalledChoice::repair) return ok;
                }
#elif defined(__linux__)
                else if (!quiet && linux_gui::is_gui_session() && !o.install_root && cur_v && new_v && *new_v <= *cur_v) {
                    if (!linux_gui::confirm(
                            title, std::format("{} {} is already installed at:\n{}\n\nDo you want to repair or reinstall it?",
                                               app_name, existing->current, fs::to_utf8(*probe_root)))) {
                        return ok;
                    }
                }
#endif
            }
        }
    }

    CancelToken cancel;
    Result<core::InstallResult> result = fail(Errc::internal, "installation did not run");

#if defined(_WIN32)
    if (use_win_gui(quiet)) {
        const std::string header = is_upgrade ? std::format("Updating {} to {}...", app_name, app_version)
                                              : std::format("Installing {} {}...", app_name, app_version);
        updater_gui::run_with_progress_dialog(
            title, header, "Extracting application files...", cancel, [&](updater_gui::ProgressReporter& ui) {
                std::uint64_t last_pct = 101;
                o.progress = [&](std::uint64_t done, std::uint64_t total) {
                    if (total == 0) return;
                    const std::uint64_t pct = std::min<std::uint64_t>(100, done * 100 / total);
                    if (pct != last_pct) {
                        ui.set_percent(static_cast<int>(pct));
                        ui.set_status(std::format("Installing {}... {}%", app_name, pct));
                        last_pct = pct;
                    }
                };
                result = core::install(o, cancel);
                if (result) {
                    ui.set_percent(100);
                    ui.set_status(std::format("Starting {}...", app_name));
                }
            });
    } else
#endif
    {
#if defined(__linux__)
        linux_gui::ProgressPipe linux_progress;
        const bool show_linux_gui = !quiet && linux_gui::is_gui_session();
        if (show_linux_gui) {
            linux_progress.start(title, std::format("Installing {} {}...", app_name, app_version));
        }
#endif
        std::uint64_t last_percent = 101;
        o.progress = [&](std::uint64_t done, std::uint64_t total) {
            if (quiet || total == 0) return;
            const std::uint64_t pct = std::min<std::uint64_t>(100, done * 100 / total);
#if defined(__linux__)
            if (show_linux_gui && pct != last_percent) {
                linux_progress.update(static_cast<int>(pct), std::format("Installing {} {}... {}%", app_name, app_version, pct));
            }
#endif
            if (pct / 10 != last_percent / 10) {
                std::fprintf(stdout, "  installing... %3llu%%\n", static_cast<unsigned long long>(pct));
                last_percent = pct;
            }
        };
        say(quiet, std::format("Installing {} {}", app_name, app_version));
        result = core::install(o, cancel);
#if defined(__linux__)
        linux_progress.finish();
#endif
    }

    if (cancel.cancelled()) {
        say(quiet, "Installation cancelled.");
        return ok;
    }
    if (!result) {
        report_gui_error(quiet, title, std::format("Could not install {} {}.", app_name, app_version),
                         result.error().describe());
        return failed;
    }
    say(quiet, std::format("Installed into {}", fs::to_utf8(result->layout.root)));
    if (o.install_cli && !o.cli_entry.empty()) {
        if (auto st = core::load_state(result->layout); st && !st->cli_name.empty()) {
#if defined(_WIN32)
            say(quiet, std::format("CLI installed at {} (add {} to PATH if needed)",
                                   fs::to_utf8(result->layout.cli_shim(st->cli_name)),
                                   fs::to_utf8(result->layout.bin_dir())));
#else
            if (!st->cli_link.empty()) {
                say(quiet, std::format("CLI linked at {}", st->cli_link));
            } else {
                say(quiet, std::format("CLI installed at {}", fs::to_utf8(result->layout.cli_shim(st->cli_name))));
            }
#endif
        }
    }
    const bool auto_launch = args.flag("launch")
#if defined(_WIN32) || defined(__linux__)
                             || (!quiet && !args.flag("no-launch") && args.value("root") == std::nullopt &&
                                 args.positional().empty()
#if defined(__linux__)
                                 && linux_gui::is_gui_session()
#endif
                                 )
#endif
        ;
    if (auto_launch) {
        auto state = core::load_state(result->layout);
        if (state) {
            process::SpawnOptions launch;
            launch.executable = result->layout.launcher(state->launcher);
            launch.detached = true;
            if (auto pid = process::spawn(launch); !pid) {
                report_gui_error(quiet, title,
                                 std::format("{} {} was installed, but could not be started automatically.", app_name,
                                             app_version),
                                 pid.error().describe());
                return failed;
            }
        }
    } else {
#if defined(_WIN32)
        if (use_win_gui(quiet)) {
            updater_gui::show_info_dialog(title, std::format("{} {} has been installed", app_name, app_version),
                                          std::format("Installed into:\n{}", fs::to_utf8(result->layout.root)));
        }
#elif defined(__linux__)
        if (!quiet && linux_gui::is_gui_session()) {
            linux_gui::show_info(title, std::format("{} {} has been installed into:\n{}", app_name, app_version,
                                                    fs::to_utf8(result->layout.root)));
        }
#endif
    }
    return ok;
}

int run_updater(int argc, char** argv) {
    auto self = process::current_executable();
    if (!self) {
        report(self.error().describe());
        return failed;
    }
    const std::string command = argc > 1 ? argv[1] : "";
    if (command == "--version") {
        std::printf("distributor-updater %s\n", DISTRIBUTOR_VERSION_STRING);
        return ok;
    }
    auto bundle = package::find_bundle(*self);
    if (!bundle) {
        report(bundle.error().describe());
        return failed;
    }
    const std::set<std::string> flags = {"restart", "quiet", "silent", "verbose", "no-desktop", "keep-desktop",
                                         "no-cli",  "launch", "no-launch", "help"};
    if (*bundle) {
        tools::Args args(argc, argv, 1, flags);
        return setup(args, *self, **bundle);
    }
    tools::Args args(argc, argv, 2, flags);
    if (command == "apply") return apply(args, *self);
#if defined(__linux__)
    if (command == "apply-privileged") return apply_privileged(args);
#endif
    if (command == "uninstall") return uninstall(args, *self);
    report("usage: distributor-updater apply|uninstall [options]  (this helper is started by the application)");
    return usage;
}

}  // namespace

#if defined(_WIN32)
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
    // Defend against DLL sideloading when users run *-setup.exe directly from Downloads.
    ::SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);

    // Attach to parent terminal only when stdout is not already redirected/valid,
    // so double-clicking *-setup.exe from Explorer never flashes a black console window,
    // while CLI / CI / CTest invocations keep full stdout/stderr output.
    const HANDLE h_out = ::GetStdHandle(STD_OUTPUT_HANDLE);
    const bool has_valid_stdout =
        (h_out != nullptr && h_out != INVALID_HANDLE_VALUE && ::GetFileType(h_out) != FILE_TYPE_UNKNOWN);
    bool attached_console = false;
    if (!has_valid_stdout && ::AttachConsole(ATTACH_PARENT_PROCESS)) {
        attached_console = true;
        FILE* fp = nullptr;
        ::freopen_s(&fp, "CONOUT$", "w", stdout);
        ::freopen_s(&fp, "CONOUT$", "w", stderr);
    }
    g_has_console_io = has_valid_stdout || attached_console;

    int argc = 0;
    LPWSTR* wargv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);
    std::vector<std::string> storage;
    std::vector<char*> argv_ptrs;
    if (wargv && argc > 0) {
        storage.reserve(static_cast<std::size_t>(argc));
        argv_ptrs.reserve(static_cast<std::size_t>(argc));
        for (int i = 0; i < argc; ++i) {
            storage.push_back(fs::to_utf8(std::filesystem::path(wargv[i])));
        }
        ::LocalFree(wargv);
        for (auto& s : storage) argv_ptrs.push_back(s.data());
    } else {
        storage.emplace_back("distributor-updater.exe");
        argv_ptrs.push_back(storage[0].data());
    }
    return run_updater(static_cast<int>(argv_ptrs.size()), argv_ptrs.data());
}
#else
int main(int argc, char** argv) { return run_updater(argc, argv); }
#endif
