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

#include <nlohmann/json.hpp>

#include <charconv>
#include <cstdio>
#include <format>
#include <iostream>

#if defined(_WIN32)
#include <windows.h>
#include <shellapi.h>
#endif

using namespace distributor;

namespace {

enum Exit : int { ok = 0, usage = 2, failed = 1, busy = 3, timeout = 4 };

void say(bool quiet, std::string_view m) {
    if (!quiet) std::fprintf(stdout, "%.*s\n", static_cast<int>(m.size()), m.data());
}
void report(std::string_view m) { std::fprintf(stderr, "distributor-updater: %.*s\n", static_cast<int>(m.size()), m.data()); }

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

int apply(const tools::Args& args) {
    const auto root = args.value("root");
    if (!root) {
        report("apply requires --root");
        return usage;
    }
    const core::Layout layout{fs::from_utf8(*root)};
    const auto log = make_logger(args.flag("verbose"), false);
    if (const auto pid_str = args.value("wait-pid")) {
        const auto pid = parse_int64(*pid_str);
        const auto seconds = parse_int64(args.value("timeout").value_or("120"));
        if (!pid || *pid <= 0 || !seconds || *seconds < 0) {
            report("invalid --wait-pid or --timeout value");
            return usage;
        }
        log->info(std::format("waiting for process {} to exit", *pid));
        if (auto waited = process::wait_for_exit(*pid, std::chrono::seconds(*seconds)); !waited) {
            // Never terminate the application: it may be saving user data.
            report("the application did not exit in time; the update stays pending for the next launch");
            return timeout;
        }
    }
    std::string version;
    {
        auto lock = core::lock_state(layout);
        if (!lock) {
            report(lock.error().describe());
            return lock.error().code == Errc::busy ? busy : failed;
        }
        auto state = core::load_state(layout);
        if (!state) {
            report(state.error().describe());
            return failed;
        }
        if (state->pending) {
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
                            report(sw.error().describe());
                            return failed;
                        }
                    }
                    break;
                }
            }
#endif
            if (auto activated = core::activate_pending(*state, layout); !activated) {
                report(activated.error().describe());
                state->last_error = activated.error().message;
                (void)core::save_state(layout, *state);
                return failed;
            }
            if (auto saved = core::save_state(layout, *state); !saved) {
                report(saved.error().describe());
                return failed;
            }
            log->info("activated version " + state->current);
        }
        version = state->current;
        if (args.flag("restart")) {
            process::SpawnOptions launch;
            launch.executable = layout.launcher(state->launcher);
            launch.args = args.trailing();
            launch.detached = true;
            lock = std::unexpected(Error{});  // release before the launcher takes it
            if (auto pid = process::spawn(launch); !pid) {
                report("update applied but restart failed: " + pid.error().describe());
                return failed;
            }
        }
    }
    return ok;
}

int uninstall(const tools::Args& args, const std::filesystem::path& self) {
    core::Layout layout{args.value("root") ? fs::from_utf8(*args.value("root")) : self.parent_path()};
    const bool quiet = args.flag("quiet");
    if (const auto pid_str = args.value("wait-pid")) {
        const auto pid = parse_int64(*pid_str);
        const auto seconds = parse_int64(args.value("timeout").value_or("120"));
        if (!pid || *pid <= 0 || !seconds || *seconds < 0) {
            report("invalid --wait-pid or --timeout value");
            return usage;
        }
        if (auto waited = process::wait_for_exit(*pid, std::chrono::seconds(*seconds)); !waited) {
            report("the application did not exit in time; uninstall aborted");
            return timeout;
        }
    }
    auto state = core::load_state(layout);
    if (!state) {
        report(state.error().describe());
        return failed;
    }
    if (auto removed = core::uninstall({layout, !args.flag("keep-desktop")}); !removed) {
        report(removed.error().describe());
        return removed.error().code == Errc::busy ? busy : failed;
    }
    say(quiet, std::format("{} was uninstalled. Your documents and settings were not removed.", state->app_name));
    return ok;
}

int setup(const tools::Args& args, const std::filesystem::path& self, const package::BundleLocation& loc) {
    const bool quiet = args.flag("quiet") || args.flag("silent");
    const auto log = make_logger(args.flag("verbose"), quiet);
    std::error_code ec;
    const auto temp = std::filesystem::temp_directory_path(ec) / fs::from_utf8(std::format(
                          "distributor-setup-{}", process::current_pid()));
    (void)fs::remove_all(temp);
    auto names = package::extract_bundle(self, loc, temp);
    if (!names) {
        report(names.error().describe());
        return failed;
    }
    struct Cleanup {
        std::filesystem::path p;
        ~Cleanup() { (void)fs::remove_all(p); }
    } cleanup{temp};

    auto config_text = fs::read_file(temp / "setup.json", 1u << 20);
    auto root_text = fs::read_file(temp / "root.json", 1u << 20);
    if (!config_text || !root_text) {
        report("installer payload is incomplete");
        return failed;
    }
    const auto config = nlohmann::json::parse(*config_text, nullptr, false);
    if (config.is_discarded() || !config.is_object()) {
        report("installer configuration is malformed");
        return failed;
    }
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
    std::uint64_t last_percent = 101;
    o.progress = [&](std::uint64_t done, std::uint64_t total) {
        if (quiet || total == 0) return;
        const std::uint64_t pct = done * 100 / total;
        if (pct / 10 != last_percent / 10) {
            std::fprintf(stdout, "  installing... %3llu%%\n", static_cast<unsigned long long>(pct));
            last_percent = pct;
        }
    };
    say(quiet, std::format("Installing {} {}", config.value("name", std::string("application")),
                           config.value("version", std::string())));
    auto result = core::install(o, CancelToken{});
    if (!result) {
        report(result.error().describe());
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
#if defined(_WIN32)
                             || (!quiet && !args.flag("no-launch") && args.value("root") == std::nullopt &&
                                 args.positional().empty())
#endif
        ;
    if (auto_launch) {
        auto state = core::load_state(result->layout);
        if (state) {
            process::SpawnOptions launch;
            launch.executable = result->layout.launcher(state->launcher);
            launch.detached = true;
            (void)process::spawn(launch);
        }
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
    if (command == "apply") return apply(args);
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
    if (!has_valid_stdout && ::AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE* fp = nullptr;
        ::freopen_s(&fp, "CONOUT$", "w", stdout);
        ::freopen_s(&fp, "CONOUT$", "w", stderr);
    }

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
