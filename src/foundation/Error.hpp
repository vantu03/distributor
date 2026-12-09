// SPDX-License-Identifier: MIT
// Structured error handling shared by every Distributor layer.
#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace distributor {

// Stable error categories. The numeric values are mirrored by the public C
// ABI (distributor_status) and must never be renumbered.
enum class Errc : std::int32_t {
    ok = 0,
    invalid_argument = 1,
    io = 2,
    not_found = 3,
    permission_denied = 4,
    disk_full = 5,
    already_exists = 6,
    busy = 7,
    cancelled = 8,
    network = 9,
    http_status = 10,
    timeout = 11,
    corrupt = 12,
    unsafe_path = 13,
    limit_exceeded = 14,
    hash_mismatch = 15,
    signature_invalid = 16,
    untrusted = 17,
    expired = 18,
    rollback_detected = 19,
    incompatible = 20,
    unsupported = 21,
    not_installed = 22,
    state = 23,
    internal = 24,
};

[[nodiscard]] std::string_view errc_name(Errc code) noexcept;

struct Error {
    Errc code = Errc::internal;
    std::string message;
    // Native OS error (errno / GetLastError) or HTTP status, 0 when absent.
    std::int64_t native = 0;

    [[nodiscard]] std::string describe() const;
};

template <typename T = void>
using Result = std::expected<T, Error>;

[[nodiscard]] inline std::unexpected<Error> fail(Errc code, std::string message,
                                                 std::int64_t native = 0) {
    return std::unexpected<Error>(Error{code, std::move(message), native});
}

// Maps a std::error_code from the standard library or the OS onto Errc while
// keeping the native value for diagnostics.
[[nodiscard]] Errc errc_from_system(const std::error_code& ec) noexcept;
[[nodiscard]] std::unexpected<Error> fail_system(const std::error_code& ec, std::string context);
// errno (POSIX) or GetLastError() (Windows) of the calling thread.
[[nodiscard]] std::unexpected<Error> fail_last_os_error(std::string context);

// Prefixes context onto an existing error (keeps code and native value).
[[nodiscard]] inline std::unexpected<Error> rethrow(Error error, std::string_view context) {
    error.message = std::string(context) + ": " + error.message;
    return std::unexpected<Error>(std::move(error));
}

}  // namespace distributor

// Propagates the error of a Result expression, otherwise yields nothing.
#define DIST_TRY(expr)                                                     \
    do {                                                                   \
        if (auto&& dist_try_result_ = (expr); !dist_try_result_) {          \
            return std::unexpected<::distributor::Error>(                  \
                std::move(dist_try_result_).error());                      \
        }                                                                  \
    } while (false)

// Declares `var` from the value of a Result expression or propagates its error.
#define DIST_CONCAT_INNER_(a, b) a##b
#define DIST_CONCAT_(a, b) DIST_CONCAT_INNER_(a, b)
#define DIST_ASSIGN(var, expr) DIST_ASSIGN_IMPL_(var, expr, DIST_CONCAT_(dist_r_, __LINE__))
#define DIST_ASSIGN_IMPL_(var, expr, tmp)                                  \
    auto tmp = (expr);                                                     \
    if (!tmp) {                                                            \
        return std::unexpected<::distributor::Error>(std::move(tmp).error()); \
    }                                                                      \
    var = std::move(*tmp)
