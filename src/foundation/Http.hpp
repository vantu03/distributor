// SPDX-License-Identifier: MIT
// Minimal HTTP(S)/file transport used for release metadata and packages.
#pragma once

#include "foundation/Error.hpp"
#include "foundation/Runtime.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace distributor::net {

struct Request {
    std::string url;  // https://, http:// (loopback or explicit opt-in), file://
    std::vector<std::pair<std::string, std::string>> headers;
    std::chrono::seconds connect_timeout{30};
    // Abort when fewer than 1 byte/s arrives for this long.
    std::chrono::seconds stall_timeout{60};
    // Permit plain http:// to non-loopback hosts (tests and intranets only).
    bool allow_insecure_http = false;
    // Optional observer invoked right before backing off for a retryable failure.
    std::function<void(int attempt, const Error& err)> on_retry;
};

struct RetryPolicy {
    int attempts = 4;
    std::chrono::milliseconds initial_backoff{500};
    std::chrono::milliseconds max_backoff{8000};
};

// Raw transfer progress reported by net::download() for a single artifact.
// Consumers (e.g. core::ProgressTracker) use `newly_received` and `reset` to
// compute smoothed transfer speed without counting pre-existing resumed bytes.
struct TransferEvent {
    std::uint64_t received_bytes = 0;  // total bytes currently present on disk (resumed + newly written)
    std::uint64_t total_bytes = 0;     // declared or discovered total size (0 if unknown)
    std::uint64_t resumed_bytes = 0;   // bytes reused from disk before this transfer (0 if restarted from scratch)
    std::uint64_t newly_received = 0;  // wire bytes received in this callback only
    bool reset = false;                // true on attempt start, Range-ignore restart (200/416), or retry
    bool finished = false;             // true when the transfer completed cleanly
};

using TransferProgressFn = std::function<void(const TransferEvent&)>;

// Resolves a possibly relative reference against a base URL (RFC 3986 subset:
// absolute URLs pass through, "/x" replaces the path, "x" replaces the last
// segment). Local filesystem paths are converted to file:// URLs.
[[nodiscard]] std::string resolve_url(std::string_view base, std::string_view reference);
[[nodiscard]] std::string file_url(const std::filesystem::path& path);
[[nodiscard]] Result<std::filesystem::path> file_url_to_path(std::string_view url);

// Fetches a small document into memory; fails with limit_exceeded beyond max_bytes.
[[nodiscard]] Result<std::string> fetch(const Request& request, std::size_t max_bytes,
                                        const CancelToken& cancel, const RetryPolicy& retry = {});

// Downloads to `destination`, resuming from its current size with an HTTP
// Range request when possible. `expected_size` (0 = unknown) bounds the
// transfer: more bytes than declared is treated as an attack.
[[nodiscard]] Result<> download(const Request& request, const std::filesystem::path& destination,
                                std::uint64_t expected_size, const TransferProgressFn& progress,
                                const CancelToken& cancel, const RetryPolicy& retry = {});

// Whether the build has an HTTPS transport on this platform.
[[nodiscard]] bool https_supported() noexcept;

}  // namespace distributor::net
