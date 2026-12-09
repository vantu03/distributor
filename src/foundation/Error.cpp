// SPDX-License-Identifier: MIT
#include "foundation/Error.hpp"

#include <cerrno>
#include <format>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace distributor {

std::string_view errc_name(Errc code) noexcept {
    switch (code) {
        case Errc::ok: return "ok";
        case Errc::invalid_argument: return "invalid_argument";
        case Errc::io: return "io";
        case Errc::not_found: return "not_found";
        case Errc::permission_denied: return "permission_denied";
        case Errc::disk_full: return "disk_full";
        case Errc::already_exists: return "already_exists";
        case Errc::busy: return "busy";
        case Errc::cancelled: return "cancelled";
        case Errc::network: return "network";
        case Errc::http_status: return "http_status";
        case Errc::timeout: return "timeout";
        case Errc::corrupt: return "corrupt";
        case Errc::unsafe_path: return "unsafe_path";
        case Errc::limit_exceeded: return "limit_exceeded";
        case Errc::hash_mismatch: return "hash_mismatch";
        case Errc::signature_invalid: return "signature_invalid";
        case Errc::untrusted: return "untrusted";
        case Errc::expired: return "expired";
        case Errc::rollback_detected: return "rollback_detected";
        case Errc::incompatible: return "incompatible";
        case Errc::unsupported: return "unsupported";
        case Errc::not_installed: return "not_installed";
        case Errc::state: return "state";
        case Errc::internal: return "internal";
    }
    return "unknown";
}

std::string Error::describe() const {
    if (native != 0) {
        return std::format("{} ({}, native {})", message, errc_name(code), native);
    }
    return std::format("{} ({})", message, errc_name(code));
}

Errc errc_from_system(const std::error_code& ec) noexcept {
    if (!ec) {
        return Errc::ok;
    }
    const auto cond = ec.default_error_condition();
    if (cond.category() == std::generic_category()) {
        switch (static_cast<std::errc>(cond.value())) {
            case std::errc::no_such_file_or_directory: return Errc::not_found;
            case std::errc::permission_denied:
            case std::errc::operation_not_permitted:
            case std::errc::read_only_file_system: return Errc::permission_denied;
            case std::errc::no_space_on_device:
            case std::errc::file_too_large: return Errc::disk_full;
            case std::errc::file_exists:
            case std::errc::directory_not_empty: return Errc::already_exists;
            case std::errc::device_or_resource_busy:
            case std::errc::text_file_busy:
            case std::errc::resource_unavailable_try_again: return Errc::busy;
            case std::errc::timed_out: return Errc::timeout;
            case std::errc::operation_canceled: return Errc::cancelled;
            case std::errc::invalid_argument:
            case std::errc::filename_too_long: return Errc::invalid_argument;
            default: break;
        }
    }
#if defined(_WIN32)
    if (ec.category() == std::system_category()) {
        switch (ec.value()) {
            case ERROR_FILE_NOT_FOUND:
            case ERROR_PATH_NOT_FOUND: return Errc::not_found;
            case ERROR_ACCESS_DENIED: return Errc::permission_denied;
            case ERROR_SHARING_VIOLATION:
            case ERROR_LOCK_VIOLATION: return Errc::busy;
            case ERROR_DISK_FULL:
            case ERROR_HANDLE_DISK_FULL: return Errc::disk_full;
            case ERROR_ALREADY_EXISTS:
            case ERROR_FILE_EXISTS: return Errc::already_exists;
            default: break;
        }
    }
#endif
    return Errc::io;
}

std::unexpected<Error> fail_system(const std::error_code& ec, std::string context) {
    return fail(errc_from_system(ec), std::move(context) + ": " + ec.message(), ec.value());
}

std::unexpected<Error> fail_last_os_error(std::string context) {
#if defined(_WIN32)
    const std::error_code ec(static_cast<int>(::GetLastError()), std::system_category());
#else
    const std::error_code ec(errno, std::generic_category());
#endif
    return fail_system(ec, std::move(context));
}

}  // namespace distributor
