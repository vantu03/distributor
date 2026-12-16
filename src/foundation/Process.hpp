// SPDX-License-Identifier: MIT
// Process creation without a shell (argv vectors only, so arguments can never
// be interpreted as shell syntax) and waiting for foreign processes.
#pragma once

#include "foundation/Error.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace distributor::process {

using Pid = std::int64_t;

struct SpawnOptions {
    std::filesystem::path executable;
    std::vector<std::string> args;  // argv[1..], UTF-8
    std::optional<std::filesystem::path> working_directory;
    // Extra environment variables (added to/overriding the inherited set).
    std::vector<std::pair<std::string, std::string>> env;
    // Detached processes get their own session/process group and survive the
    // parent; stdio is redirected to the null device.
    bool detached = false;
};

struct CaptureResult {
    int exit_code = -1;
    std::string stdout_text;
    std::string stderr_text;
};

[[nodiscard]] Pid current_pid() noexcept;
[[nodiscard]] Result<std::filesystem::path> current_executable();

[[nodiscard]] Result<Pid> spawn(const SpawnOptions& options);
// Spawns a child, inherits stdio and waits; returns the exit code.
[[nodiscard]] Result<int> run(const SpawnOptions& options);
// Spawns a child, captures stdout and stderr (bounded by max_bytes each) and waits.
[[nodiscard]] Result<CaptureResult> run_capture(const SpawnOptions& options, std::size_t max_bytes = 1u << 20);
// Waits for a direct child spawned with detached=false.
[[nodiscard]] Result<int> wait_child(Pid pid);
// Non-blocking poll for a direct child; std::nullopt while still running.
[[nodiscard]] Result<std::optional<int>> try_wait_child(Pid pid);

// Waits until an arbitrary process exits. Returns Errc::timeout if it is still
// running after `timeout`. A pid that does not exist counts as exited.
[[nodiscard]] Result<> wait_for_exit(Pid pid, std::chrono::milliseconds timeout);
[[nodiscard]] bool is_running(Pid pid) noexcept;

// Windows command-line quoting (CommandLineToArgvW rules); exposed for tests.
[[nodiscard]] std::wstring quote_windows_arg(const std::wstring& arg);

}  // namespace distributor::process
