// SPDX-License-Identifier: MIT
// Windows native WinHTTP transport: uses the Windows certificate store and
// system proxy / WPAD configuration with zero third-party TLS dependencies.
// Compiled on Windows targets only; source-reviewed on Linux hosts.
#if defined(_WIN32)

#include "foundation/Fs.hpp"
#include "foundation/Http.hpp"

#include <windows.h>
#include <winhttp.h>

#include <charconv>
#include <format>
#include <optional>
#include <vector>

namespace distributor::net::detail {

namespace {

Error winhttp_error(std::string_view context, DWORD err) {
    if (err == ERROR_WINHTTP_TIMEOUT) return {Errc::timeout, std::string(context) + ": WinHTTP timed out", static_cast<std::int64_t>(err)};
    if (err == ERROR_WINHTTP_SECURE_FAILURE ||
        (err >= ERROR_WINHTTP_SECURE_CERT_DATE_INVALID && err <= ERROR_WINHTTP_SECURE_CERT_WRONG_USAGE)) {
        return {Errc::untrusted, std::string(context) + ": TLS certificate verification failed", static_cast<std::int64_t>(err)};
    }
    return {Errc::network, std::string(context) + ": WinHTTP error " + std::to_string(err), static_cast<std::int64_t>(err)};
}

std::optional<std::uint64_t> query_content_length(HINTERNET req) {
    wchar_t buf[64]{};
    DWORD bytes = sizeof(buf) - sizeof(wchar_t);
    if (!::WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, buf, &bytes,
                               WINHTTP_NO_HEADER_INDEX)) {
        return std::nullopt;
    }
    const std::string utf8 = fs::to_utf8(std::filesystem::path(buf));
    std::string_view sv(utf8);
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) sv.remove_prefix(1);
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) sv.remove_suffix(1);
    std::uint64_t value = 0;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), value);
    if (ec != std::errc{} || ptr != sv.data() + sv.size()) return std::nullopt;
    return value;
}

std::optional<std::uint64_t> query_content_range_total(HINTERNET req) {
    wchar_t buf[128]{};
    DWORD bytes = sizeof(buf) - sizeof(wchar_t);
    if (!::WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_RANGE, WINHTTP_HEADER_NAME_BY_INDEX, buf, &bytes,
                               WINHTTP_NO_HEADER_INDEX)) {
        return std::nullopt;
    }
    const std::string utf8 = fs::to_utf8(std::filesystem::path(buf));
    const auto slash = utf8.rfind('/');
    if (slash == std::string::npos || slash + 1 >= utf8.size()) return std::nullopt;
    std::string_view sv(utf8.data() + slash + 1, utf8.size() - slash - 1);
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) sv.remove_prefix(1);
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) sv.remove_suffix(1);
    if (sv.empty() || sv == "*") return std::nullopt;
    std::uint64_t value = 0;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), value);
    if (ec != std::errc{} || ptr != sv.data() + sv.size()) return std::nullopt;
    return value;
}

}  // namespace

struct WinHandle {
    HINTERNET h = nullptr;
    ~WinHandle() {
        if (h) ::WinHttpCloseHandle(h);
    }
    explicit operator bool() const noexcept { return h != nullptr; }
};

struct ParsedUrl {
    std::wstring host;
    std::wstring path;
    INTERNET_PORT port = 0;
    bool secure = true;
};

Result<ParsedUrl> crack_url(const std::string& utf8) {
    const std::wstring wurl = fs::from_utf8(utf8).wstring();
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    uc.dwHostNameLength = static_cast<DWORD>(-1);
    uc.dwUrlPathLength = static_cast<DWORD>(-1);
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!::WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc)) {
        return fail_last_os_error("WinHttpCrackUrl");
    }
    ParsedUrl out;
    out.host.assign(uc.lpszHostName, uc.dwHostNameLength);
    out.path.assign(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.dwExtraInfoLength > 0) out.path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    if (out.path.empty()) out.path = L"/";
    out.port = uc.nPort;
    out.secure = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    return out;
}

Result<long> winhttp_stream(
    const Request& r, std::uint64_t resume_from, std::uint64_t limit,
    const std::function<Result<>(std::span<const std::byte>, long status, std::uint64_t response_total)>& on_chunk,
    const CancelToken& cancel) {
    DIST_ASSIGN(const auto url, crack_url(r.url));
    WinHandle session{::WinHttpOpen(L"Distributor/0.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session) return fail_last_os_error("WinHttpOpen");
    const int ms_conn = static_cast<int>(r.connect_timeout.count() * 1000);
    const int ms_stall = static_cast<int>(r.stall_timeout.count() * 1000);
    ::WinHttpSetTimeouts(session.h, ms_conn, ms_conn, ms_stall, ms_stall);

    WinHandle conn{::WinHttpConnect(session.h, url.host.c_str(), url.port, 0)};
    if (!conn) return fail_last_os_error("WinHttpConnect");
    WinHandle req{::WinHttpOpenRequest(conn.h, L"GET", url.path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES, url.secure ? WINHTTP_FLAG_SECURE : 0)};
    if (!req) return fail_last_os_error("WinHttpOpenRequest");

    if (url.secure) {
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
        ::WinHttpSetOption(req.h, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
    }
    std::wstring headers;
    if (resume_from > 0) headers += std::format(L"Range: bytes={}-\r\n", resume_from);
    for (const auto& [k, v] : r.headers) {
        if (k.find_first_of("\r\n:") != std::string::npos || v.find_first_of("\r\n") != std::string::npos) {
            return fail(Errc::invalid_argument, "invalid HTTP header");
        }
        headers += fs::from_utf8(k).wstring() + L": " + fs::from_utf8(v).wstring() + L"\r\n";
    }
    if (!::WinHttpSendRequest(req.h, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                              static_cast<DWORD>(headers.size()), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !::WinHttpReceiveResponse(req.h, nullptr)) {
        return std::unexpected(winhttp_error("WinHTTP request", ::GetLastError()));
    }

    DWORD status = 0, status_size = sizeof(status);
    ::WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                          &status, &status_size, WINHTTP_NO_HEADER_INDEX);
    const std::optional<std::uint64_t> content_length = query_content_length(req.h);
    const std::optional<std::uint64_t> range_total =
        (status == 206) ? query_content_range_total(req.h) : std::nullopt;
    std::uint64_t response_total = 0;
    if (status == 206) {
        if (range_total) response_total = *range_total;
        else if (content_length) response_total = resume_from + *content_length;
    } else if (status == 200) {
        if (content_length) response_total = *content_length;
    }
    // When server ignores Range and returns 200, full `limit` bytes are allowed;
    // when server honors Range (206), only `limit - resume_from` bytes remain.
    const std::uint64_t effective_limit =
        (limit == 0) ? 0 : (status == 206 && resume_from < limit ? limit - resume_from : limit);
    if (effective_limit != 0 && content_length && *content_length > effective_limit) {
        return fail(Errc::limit_exceeded, "response Content-Length exceeds declared size");
    }
    if (status == 200 || status == 206) {
        // Notify caller immediately on headers so Range-ignore (200) resets and
        // Content-Length discovery occur before the first body read finishes.
        DIST_TRY(on_chunk(std::span<const std::byte>{}, static_cast<long>(status), response_total));
    }
    std::vector<std::byte> buf(65536);
    std::uint64_t received = 0;
    for (;;) {
        DIST_TRY(cancel.check());
        if (cancel.paused()) return fail(Errc::cancelled, "download paused");
        DWORD avail = 0;
        if (!::WinHttpQueryDataAvailable(req.h, &avail)) {
            return std::unexpected(winhttp_error("WinHttpQueryDataAvailable", ::GetLastError()));
        }
        if (avail == 0) break;
        const DWORD want = static_cast<DWORD>(std::min<std::size_t>(avail, buf.size()));
        DWORD got = 0;
        if (!::WinHttpReadData(req.h, buf.data(), want, &got)) {
            return std::unexpected(winhttp_error("WinHttpReadData", ::GetLastError()));
        }
        if (got == 0) break;
        if (effective_limit != 0 && received + got > effective_limit) {
            return fail(Errc::limit_exceeded, "response exceeds declared size");
        }
        DIST_TRY(on_chunk(std::span(buf).first(got), static_cast<long>(status), response_total));
        received += got;
    }
    if ((status == 200 || status == 206) && content_length && received < *content_length) {
        return fail(Errc::network,
                    std::format("truncated HTTP response: received {} of {} bytes", received, *content_length));
    }
    return static_cast<long>(status);
}

}  // namespace distributor::net::detail

#endif
