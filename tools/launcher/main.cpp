// SPDX-License-Identifier: MIT
// distributor-launcher: the stable entry point of an installed application.
//
// Installed as <root>/<app>[.exe]. On every start it:
//   1. activates a staged update (versioned directories make this safe even
//      while older instances are still running),
//   2. counts trial launches of a freshly updated version and rolls back to
//      the last known good version when the trial fails,
//   3. starts versions/<current>/<entry> with the original arguments.
// While a version is in trial the launcher supervises the first run: if the
// new version exits with an error before it reports itself healthy, the
// launcher rolls back immediately and starts the previous version instead.
#include "core/State.hpp"
#include "foundation/Fs.hpp"
#include "foundation/Process.hpp"
#include "foundation/Runtime.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <format>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#include <shellapi.h>
#else
#include <unistd.h>
#endif

using namespace distributor;

namespace {

constexpr auto trial_supervision = std::chrono::seconds(120);
constexpr int exit_launch_failed = 70;

void report(std::string_view message) {
    std::fprintf(stderr, "distributor-launcher: %.*s\n", static_cast<int>(message.size()), message.data());
}

void report_fatal(std::string_view message) {
    report(message);
#if defined(_WIN32)
    const HANDLE h_err = ::GetStdHandle(STD_ERROR_HANDLE);
    const bool has_console =
        (h_err != nullptr && h_err != INVALID_HANDLE_VALUE && ::GetFileType(h_err) != FILE_TYPE_UNKNOWN);
    if (!has_console) {
        const std::wstring text = fs::from_utf8(message).wstring();
        ::MessageBoxW(nullptr, text.c_str(), L"Application Launch Error", MB_OK | MB_ICONERROR);
    }
#endif
}

Result<core::LaunchDecision> decide(const core::Layout& layout, core::InstallState& state) {
    DIST_ASSIGN(auto lock, core::lock_state(layout));
    DIST_ASSIGN(state, core::load_state(layout));
    DIST_ASSIGN(auto decision, core::begin_launch(state, layout));
    DIST_TRY(core::save_state(layout, state));
    return decision;
}

process::SpawnOptions command_for(const core::Layout& layout, const core::InstallState& state, std::string_view version,
                                  const std::vector<std::string>& args) {
    process::SpawnOptions o;
    o.executable = layout.version_dir(version) / fs::from_utf8(state.entry);
    o.args = args;
    o.working_directory = layout.version_dir(version);
    o.env = {{"DISTRIBUTOR_INSTALL_ROOT", fs::to_utf8(layout.root)},
             {"DISTRIBUTOR_VERSION", std::string(version)},
             {"DISTRIBUTOR_LAUNCHER", "1"}};
    return o;
}

[[noreturn]] void exec_or_exit(const process::SpawnOptions& o) {
#if defined(_WIN32)
    auto pid = process::spawn(o);
    if (!pid) {
        report_fatal(pid.error().describe());
        std::exit(exit_launch_failed);
    }
    std::exit(0);
#else
    for (const auto& [k, v] : o.env) ::setenv(k.c_str(), v.c_str(), 1);
    if (o.working_directory) {
        if (::chdir(o.working_directory->c_str()) != 0) {
            report(std::format("warning: chdir({}) failed: {}", o.working_directory->string(), std::strerror(errno)));
        }
    }
    std::vector<std::string> storage{o.executable.string()};
    for (const auto& a : o.args) storage.push_back(a);
    std::vector<char*> argv;
    for (auto& s : storage) argv.push_back(s.data());
    argv.push_back(nullptr);
    ::execv(o.executable.c_str(), argv.data());
    report(std::format("cannot start {}: {}", o.executable.string(), std::strerror(errno)));
    std::exit(exit_launch_failed);
#endif
}

bool still_in_trial(const core::Layout& layout, std::string_view version) {
    auto s = core::load_state(layout);
    return s && s->trial && s->trial->version == version && s->current == version;
}

int run_launcher(const std::vector<std::string>& args) {
    auto exe = process::current_executable();
    if (!exe) {
        report_fatal(exe.error().describe());
        return exit_launch_failed;
    }
    const core::Layout layout{exe->parent_path()};
    core::InstallState state;
    auto decision = decide(layout, state);
    if (!decision) {
        report_fatal(decision.error().describe());
        return exit_launch_failed;
    }
    if (decision->rolled_back) {
        report(std::format("version {} failed its trial; running {} instead", decision->rolled_back_from,
                           decision->version));
    }
    if (!decision->in_trial) exec_or_exit(command_for(layout, state, decision->version, args));

    // Supervised trial run.
    auto child = process::spawn(command_for(layout, state, decision->version, args));
    if (!child) {
        report(child.error().describe());
        auto lock = core::lock_state(layout);
        auto s = core::load_state(layout);
        if (lock && s && core::rollback_trial(*s, "could not be started: " + child.error().message)) {
            (void)core::save_state(layout, *s);
            exec_or_exit(command_for(layout, *s, s->current, args));
        }
        return exit_launch_failed;
    }
    const auto deadline = std::chrono::steady_clock::now() + trial_supervision;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto polled = process::try_wait_child(*child);
        if (polled && polled->has_value()) {
            const int exit_code = **polled;
            if (exit_code != 0 && still_in_trial(layout, decision->version)) {
                auto lock = core::lock_state(layout);
                auto s = core::load_state(layout);
                if (lock && s) {
                    auto failed = core::rollback_trial(
                        *s, std::format("exited with code {} before reporting healthy", exit_code));
                    if (failed && core::save_state(layout, *s)) {
                        report(std::format("version {} exited with code {} during its trial; rolled back to {}",
                                           *failed, exit_code, s->current));
                        lock = std::unexpected(Error{});
                        exec_or_exit(command_for(layout, *s, s->current, args));
                    }
                }
            }
            return exit_code;
        }
        if (!still_in_trial(layout, decision->version)) break;  // healthy: stop supervising
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
#if defined(_WIN32)
    return 0;
#else
    // Keep the launcher's exit status meaningful for terminals and scripts.
    const auto code = process::wait_child(*child);
    return code ? *code : 0;
#endif
}

}  // namespace

#if defined(_WIN32)
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
    // Defend against DLL sideloading when launched from untrusted folders.
    ::SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    int argc = 0;
    LPWSTR* wargv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);
    std::vector<std::string> args;
    if (wargv) {
        for (int i = 1; i < argc; ++i) args.push_back(fs::to_utf8(std::filesystem::path(wargv[i])));
        ::LocalFree(wargv);
    }
    return run_launcher(args);
}
#else
int main(int argc, char** argv) {
    std::vector<std::string> args;
    args.reserve(argc > 1 ? static_cast<std::size_t>(argc - 1) : 0);
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    return run_launcher(args);
}
#endif
