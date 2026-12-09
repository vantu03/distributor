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

#include <nlohmann/json.hpp>

#include <cstdio>
#include <format>
#include <iostream>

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

int apply(const tools::Args& args) {
    const auto root = args.value("root");
    if (!root) {
        report("apply requires --root");
        return usage;
    }
    const core::Layout layout{fs::from_utf8(*root)};
    const auto log = make_logger(args.flag("verbose"), false);
    if (const auto pid = args.value("wait-pid")) {
        const auto seconds = std::stoll(args.value("timeout").value_or("120"));
        log->info(std::format("waiting for process {} to exit", *pid));
        if (auto waited = process::wait_for_exit(std::stoll(*pid), std::chrono::seconds(seconds)); !waited) {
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
    auto state = core::load_state(layout);
    if (!state) {
        report(state.error().describe());
        return failed;
    }
    if (auto removed = core::uninstall({layout, true}); !removed) {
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
    o.icon = config.value("icon", std::string());
    o.launcher_binary = temp / core::executable_name("distributor-launcher");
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
    if (args.flag("launch")) {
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

}  // namespace

int main(int argc, char** argv) {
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
    const std::set<std::string> flags = {"restart", "quiet", "silent", "verbose", "no-desktop", "launch", "help"};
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
