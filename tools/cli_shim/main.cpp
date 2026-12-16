// SPDX-License-Identifier: MIT
// distributor-cli-shim: stable console entry point for an installed app's CLI.
//
// Installed as <install_root>/bin/<cli_name>[.exe] when an application defines
// an optional CLI entry. Unlike distributor-launcher:
//   - Always runs as a console executable (inherits stdin/stdout/stderr and
//     returns the exact child exit code on Windows, Linux, and macOS).
//   - Never changes the caller's working directory (relative CLI paths work).
//   - Resolves versions/<current>/<cli_entry> dynamically from install.json so
//     the CLI upgrades automatically alongside the app without touching PATH
//     or symlinks.
//   - Does not increment GUI trial counters.
#include "core/State.hpp"
#include "foundation/Fs.hpp"
#include "foundation/Process.hpp"
#include "foundation/Runtime.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <shellapi.h>
#else
#include <unistd.h>
#endif

using namespace distributor;
namespace stdfs = std::filesystem;

namespace {

constexpr int kExitExecFailed = 126;
constexpr int kExitNotFound = 127;

void report(std::string_view message) {
    std::fprintf(stderr, "distributor-cli-shim: %.*s\n", static_cast<int>(message.size()), message.data());
}

int run_shim(const std::vector<std::string>& args) {
    auto exe = process::current_executable();
    if (!exe) {
        report(exe.error().describe());
        return kExitExecFailed;
    }
    std::error_code ec;
    stdfs::path resolved = stdfs::weakly_canonical(*exe, ec);
    if (ec || resolved.empty()) resolved = *exe;

    auto layout = core::discover_layout(resolved);
    if (!layout) {
        report(layout.error().describe());
        return kExitNotFound;
    }
    auto state = core::load_state(*layout);
    if (!state) {
        report(state.error().describe());
        return kExitExecFailed;
    }
    if (state->cli_entry.empty()) {
        report("no CLI entry is configured for this installation");
        return kExitNotFound;
    }

    std::string active_version = state->current;
    stdfs::path target = layout->version_dir(active_version) / fs::from_utf8(state->cli_entry);
    if (!stdfs::is_regular_file(target, ec)) {
        if (!state->last_known_good.empty() && state->last_known_good != active_version) {
            const stdfs::path fallback = layout->version_dir(state->last_known_good) / fs::from_utf8(state->cli_entry);
            if (stdfs::is_regular_file(fallback, ec)) {
                active_version = state->last_known_good;
                target = fallback;
            }
        }
    }
    if (!stdfs::is_regular_file(target, ec)) {
        report("CLI executable not found: " + fs::to_utf8(target));
        return kExitNotFound;
    }

    process::SpawnOptions o;
    o.executable = target;
    o.args = args;
    // Deliberately leave o.working_directory unset to preserve caller's cwd.
    o.env = {{"DISTRIBUTOR_INSTALL_ROOT", fs::to_utf8(layout->root)},
             {"DISTRIBUTOR_VERSION", active_version},
             {"DISTRIBUTOR_CLI_SHIM", "1"}};

#if defined(_WIN32)
    auto rc = process::run(o);
    if (!rc) {
        report(rc.error().describe());
        return kExitExecFailed;
    }
    return *rc;
#else
    for (const auto& [k, v] : o.env) ::setenv(k.c_str(), v.c_str(), 1);
    std::vector<std::string> storage;
    storage.reserve(args.size() + 1);
    storage.push_back(target.string());
    for (const auto& a : args) storage.push_back(a);
    std::vector<char*> argv;
    argv.reserve(storage.size() + 1);
    for (auto& s : storage) argv.push_back(s.data());
    argv.push_back(nullptr);
    ::execv(target.c_str(), argv.data());
    report(std::format("cannot start {}: {}", target.string(), std::strerror(errno)));
    return kExitExecFailed;
#endif
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args;
#if defined(_WIN32)
    (void)argc;
    (void)argv;
    int wargc = 0;
    if (LPWSTR* wargv = ::CommandLineToArgvW(::GetCommandLineW(), &wargc); wargv != nullptr) {
        args.reserve(wargc > 1 ? static_cast<std::size_t>(wargc - 1) : 0);
        for (int i = 1; i < wargc; ++i) args.push_back(fs::to_utf8(stdfs::path(wargv[i])));
        ::LocalFree(wargv);
    }
#else
    args.reserve(argc > 1 ? static_cast<std::size_t>(argc - 1) : 0);
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
#endif
    return run_shim(args);
}
