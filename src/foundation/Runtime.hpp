// SPDX-License-Identifier: MIT
// Logging, cancellation and small platform facts shared by all layers.
#pragma once

#include "foundation/Error.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace distributor {

enum class LogLevel : std::int32_t { trace = 0, debug = 1, info = 2, warning = 3, error = 4 };

using LogSink = std::function<void(LogLevel, std::string_view)>;

// A logger is owned by a context (C ABI context, CLI invocation, runtime
// executable). There is no process-global logger.
class Logger {
public:
    Logger() = default;
    explicit Logger(LogSink sink, LogLevel min_level = LogLevel::info)
        : sink_(std::move(sink)), min_level_(min_level) {}

    void set_sink(LogSink sink, LogLevel min_level);
    void log(LogLevel level, std::string_view message) const;
    void trace(std::string_view m) const { log(LogLevel::trace, m); }
    void debug(std::string_view m) const { log(LogLevel::debug, m); }
    void info(std::string_view m) const { log(LogLevel::info, m); }
    void warn(std::string_view m) const { log(LogLevel::warning, m); }
    void error(std::string_view m) const { log(LogLevel::error, m); }

private:
    mutable std::mutex mutex_;
    LogSink sink_;
    LogLevel min_level_ = LogLevel::info;
};

// Cooperative cancellation and pause/resume shared between a caller and a worker.
class CancelToken {
public:
    CancelToken() : state_(std::make_shared<State>()) {}
    void cancel() const noexcept {
        {
            const std::scoped_lock lk(state_->mu);
            state_->cancelled.store(true, std::memory_order_release);
            state_->paused.store(false, std::memory_order_release);
        }
        state_->cv.notify_all();
    }
    [[nodiscard]] bool cancelled() const noexcept {
        return state_->cancelled.load(std::memory_order_acquire);
    }

    // Cooperative pause/resume: pause signals active HTTP transfer loops to
    // flush and close `.partial` and release the socket cleanly, then block in
    // wait_while_paused() until resume() or cancel() is called.
    void pause() const noexcept {
        if (cancelled()) return;
        const std::scoped_lock lk(state_->mu);
        if (!state_->cancelled.load(std::memory_order_acquire)) {
            state_->paused.store(true, std::memory_order_release);
        }
    }
    void resume() const noexcept {
        {
            const std::scoped_lock lk(state_->mu);
            state_->paused.store(false, std::memory_order_release);
        }
        state_->cv.notify_all();
    }
    [[nodiscard]] bool paused() const noexcept {
        return state_->paused.load(std::memory_order_acquire) && !cancelled();
    }
    // Waits on condition_variable while paused. Returns true on resume, false if cancelled.
    [[nodiscard]] bool wait_while_paused() const {
        std::unique_lock lk(state_->mu);
        state_->cv.wait(lk, [this] {
            return state_->cancelled.load(std::memory_order_acquire) ||
                   !state_->paused.load(std::memory_order_acquire);
        });
        return !state_->cancelled.load(std::memory_order_acquire);
    }

    [[nodiscard]] Result<> check() const {
        if (cancelled()) {
            return fail(Errc::cancelled, "operation cancelled");
        }
        return {};
    }

private:
    struct State {
        std::mutex mu;
        std::condition_variable cv;
        std::atomic<bool> cancelled{false};
        std::atomic<bool> paused{false};
    };
    std::shared_ptr<State> state_;
};

// Progress callback: bytes done / total (total 0 when unknown).
using ProgressFn = std::function<void(std::uint64_t done, std::uint64_t total)>;

namespace platform {

// Distributor platform identifiers: "linux", "windows", "macos".
[[nodiscard]] std::string_view current_os() noexcept;
// "x64", "arm64" (host CPU architectures for supported desktop targets).
[[nodiscard]] std::string_view current_arch() noexcept;
[[nodiscard]] bool is_supported_os(std::string_view os) noexcept;
[[nodiscard]] bool is_supported_arch(std::string_view arch) noexcept;
// Supported package architecture for a target OS: "x64" and "arm64" on all
// supported OSes, plus "universal" (lipo fat binary) on "macos".
[[nodiscard]] bool is_supported_package_arch(std::string_view os, std::string_view arch) noexcept;
// Whether a package built for (os, package_arch) can execute on (os, host_arch).
[[nodiscard]] bool is_arch_compatible(std::string_view os, std::string_view package_arch,
                                      std::string_view host_arch) noexcept;

[[nodiscard]] std::optional<std::string> env(std::string_view name);

// Per-user directories:
//   Linux:   $XDG_DATA_HOME (~/.local/share), $XDG_CONFIG_HOME (~/.config), $XDG_CACHE_HOME (~/.cache)
//   macOS:   ~/Library/Application Support, ~/Library/Preferences, ~/Library/Caches
//   Windows: %LOCALAPPDATA% (local), %APPDATA% (config/roaming), %LOCALAPPDATA% (cache)
[[nodiscard]] Result<std::filesystem::path> user_data_dir();
[[nodiscard]] Result<std::filesystem::path> user_config_dir();
[[nodiscard]] Result<std::filesystem::path> user_cache_dir();
[[nodiscard]] Result<std::filesystem::path> home_dir();

// Seconds since the Unix epoch (UTC) and RFC 3339 formatting/parsing.
[[nodiscard]] std::int64_t unix_now() noexcept;
[[nodiscard]] std::string format_rfc3339(std::int64_t unix_seconds);
[[nodiscard]] Result<std::int64_t> parse_rfc3339(std::string_view text);

}  // namespace platform

}  // namespace distributor
