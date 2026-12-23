// SPDX-License-Identifier: MIT
// Structured lifecycle & diagnostic events emitted by Distributor Core.
#pragma once

#include "foundation/Error.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace distributor::core {

// Numeric values are mirrored verbatim by DISTRIBUTOR_EVENT_* in distributor.h
// and must never be renumbered.
enum class UpdateEventType : std::int32_t {
    check_started = 1,
    check_completed = 2,
    check_failed = 3,
    preflight_completed = 4,
    preflight_failed = 5,
    download_started = 6,
    download_retry = 7,
    download_completed = 8,
    download_failed = 9,
    download_cancelled = 10,
    verify_started = 11,
    verify_failed = 12,
    delta_fallback = 13,
    stage_started = 14,
    stage_completed = 15,
    apply_started = 16,
    apply_failed = 17,
    healthy_marked = 18,
    rollback_triggered = 19,
    root_rotated = 20,
    download_paused = 21,
    download_resumed = 22,
};

[[nodiscard]] inline std::string_view update_event_type_name(UpdateEventType type) noexcept {
    switch (type) {
        case UpdateEventType::check_started: return "check_started";
        case UpdateEventType::check_completed: return "check_completed";
        case UpdateEventType::check_failed: return "check_failed";
        case UpdateEventType::preflight_completed: return "preflight_completed";
        case UpdateEventType::preflight_failed: return "preflight_failed";
        case UpdateEventType::download_started: return "download_started";
        case UpdateEventType::download_retry: return "download_retry";
        case UpdateEventType::download_completed: return "download_completed";
        case UpdateEventType::download_failed: return "download_failed";
        case UpdateEventType::download_cancelled: return "download_cancelled";
        case UpdateEventType::verify_started: return "verify_started";
        case UpdateEventType::verify_failed: return "verify_failed";
        case UpdateEventType::delta_fallback: return "delta_fallback";
        case UpdateEventType::stage_started: return "stage_started";
        case UpdateEventType::stage_completed: return "stage_completed";
        case UpdateEventType::apply_started: return "apply_started";
        case UpdateEventType::apply_failed: return "apply_failed";
        case UpdateEventType::healthy_marked: return "healthy_marked";
        case UpdateEventType::rollback_triggered: return "rollback_triggered";
        case UpdateEventType::root_rotated: return "root_rotated";
        case UpdateEventType::download_paused: return "download_paused";
        case UpdateEventType::download_resumed: return "download_resumed";
    }
    return "unknown";
}

[[nodiscard]] inline std::int64_t current_unix_ms() noexcept {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

struct UpdateEvent {
    UpdateEventType type = UpdateEventType::check_started;
    Errc error_code = Errc::ok;
    bool using_delta = false;
    std::int32_t attempt = 0;
    std::int64_t timestamp_unix_ms = 0;
    std::int64_t native_error = 0;  // OS errno / GetLastError / HTTP status code
    std::uint64_t duration_ms = 0;
    std::uint64_t bytes = 0;
    std::uint64_t total_bytes = 0;
    std::string version;
    std::string from_version;
    std::string message;
};

using UpdateEventFn = std::function<void(const UpdateEvent&)>;

}  // namespace distributor::core
