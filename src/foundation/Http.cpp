// SPDX-License-Identifier: MIT
#include "foundation/Http.hpp"

#include "foundation/Fs.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <format>
#include <thread>

#if defined(DISTRIBUTOR_HAS_CURL)
#include <curl/curl.h>
#endif

namespace distributor::net {

namespace {

bool starts_with_ci(std::string_view s, std::string_view prefix) {
    if (s.size() < prefix.size()) return false;
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        char a = s[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (a != prefix[i]) return false;
    }
    return true;
}

bool has_scheme(std::string_view s) {
    const auto colon = s.find("://");
    if (colon == std::string_view::npos || colon == 0) return false;
    return std::all_of(s.begin(), s.begin() + static_cast<std::ptrdiff_t>(colon), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '+' ||
               c == '-' || c == '.';
    });
}

std::string percent_decode(std::string_view s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            auto hexv = [](char c) {
                return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            };
            const int hi = hexv(s[i + 1]), lo = hexv(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>(hi * 16 + lo));
                i += 2;
                continue;
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

std::string percent_encode_path(std::string_view s) {
    static constexpr char digits[] = "0123456789ABCDEF";
    std::string out;
    for (const unsigned char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '/' || c == '-' ||
            c == '_' || c == '.' || c == '~' || c == ':') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(digits[c >> 4]);
            out.push_back(digits[c & 15]);
        }
    }
    return out;
}

bool is_loopback_http(std::string_view url) {
    for (std::string_view host : {"http://127.0.0.1", "http://localhost", "http://[::1]"}) {
        if (starts_with_ci(url, host) && (url.size() == host.size() || url[host.size()] == ':' || url[host.size()] == '/')) {
            return true;
        }
    }
    return false;
}

Result<> check_scheme(const Request& r) {
    if (starts_with_ci(r.url, "https://") || starts_with_ci(r.url, "file://")) return {};
    if (starts_with_ci(r.url, "http://")) {
        if (is_loopback_http(r.url) || r.allow_insecure_http) return {};
        return fail(Errc::untrusted, "refusing plain http:// for a non-loopback host: " + r.url);
    }
    return fail(Errc::unsupported, "unsupported URL scheme: " + r.url);
}

bool retryable(const Error& e) {
    switch (e.code) {
        case Errc::network:
        case Errc::timeout:
            return true;
        case Errc::http_status:
            return e.native == 408 || e.native == 429 || e.native >= 500;
        default:
            return false;
    }
}

template <typename F>
auto with_retry(const RetryPolicy& policy, const CancelToken& cancel,
                const std::function<void(int attempt, const Error& err)>& on_retry, F&& attempt)
    -> decltype(attempt()) {
    auto backoff = policy.initial_backoff;
    for (int i = 1;; ++i) {
        auto result = attempt();
        if (result || i >= policy.attempts || !retryable(result.error()) || cancel.cancelled() || cancel.paused()) {
            return result;
        }
        if (on_retry) on_retry(i, result.error());
        const auto until = std::chrono::steady_clock::now() + backoff;
        while (std::chrono::steady_clock::now() < until) {
            if (cancel.cancelled()) return fail(Errc::cancelled, "operation cancelled");
            if (cancel.paused()) return fail(Errc::cancelled, "download paused");
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        backoff = std::min(backoff * 2, policy.max_backoff);
    }
}

// --- file:// transport ------------------------------------------------------

Result<std::string> fetch_file(const Request& r, std::size_t max_bytes) {
    DIST_ASSIGN(const auto path, file_url_to_path(r.url));
    return fs::read_file(path, max_bytes);
}

Result<> download_file(const Request& r, const std::filesystem::path& dest, std::uint64_t expected,
                       const TransferProgressFn& progress, const CancelToken& cancel) {
    DIST_ASSIGN(const auto src_path, file_url_to_path(r.url));
    DIST_ASSIGN(fs::File in, fs::File::open(src_path, fs::File::Mode::read));
    DIST_ASSIGN(const std::uint64_t total, in.size());
    if (expected != 0 && total > expected) {
        return fail(Errc::limit_exceeded, std::format("{} is larger than declared ({} > {})", r.url, total, expected));
    }
    DIST_ASSIGN(fs::File out, fs::File::open(dest, fs::File::Mode::read_write));
    DIST_ASSIGN(std::uint64_t offset, out.size());
    if (offset > total) {
        DIST_TRY(out.truncate(0));
        offset = 0;
    }
    if (progress) {
        progress(TransferEvent{offset, total, offset, 0, true, offset == total});
    }
    if (offset == total) {
        return out.close();
    }
    DIST_TRY(in.seek(offset));
    DIST_TRY(out.seek(offset));
    std::vector<std::byte> buffer(1u << 20);
    std::uint64_t done = offset;
    for (;;) {
        DIST_TRY(cancel.check());
        if (cancel.paused()) {
            DIST_TRY(out.sync());
            return fail(Errc::cancelled, "download paused");
        }
        DIST_ASSIGN(const std::size_t n, in.read(buffer));
        if (n == 0) break;
        DIST_TRY(out.write_all(std::span(buffer).first(n)));
        done += n;
        if (progress) progress(TransferEvent{done, total, offset, n, false, false});
    }
    DIST_TRY(out.sync());
    DIST_TRY(out.close());
    if (progress) progress(TransferEvent{done, total, offset, 0, false, true});
    return {};
}

// --- libcurl transport ------------------------------------------------------

#if defined(DISTRIBUTOR_HAS_CURL)

struct CurlGlobal {
    CurlGlobal() { curl_global_init(CURL_GLOBAL_DEFAULT); }
    ~CurlGlobal() { curl_global_cleanup(); }
};

void ensure_curl() {
    static CurlGlobal global;
    (void)global;
}

std::string ca_bundle() {
    if (auto v = platform::env("SSL_CERT_FILE"); v && !v->empty()) return *v;
    static constexpr std::array candidates = {
        "/etc/ssl/certs/ca-certificates.crt",                 // Debian, Ubuntu, Arch, Gentoo
        "/etc/pki/tls/certs/ca-bundle.crt",                   // Fedora, RHEL
        "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",  // RHEL 7+
        "/etc/ssl/ca-bundle.pem",                             // openSUSE
        "/etc/ssl/cert.pem",                                  // Alpine, macOS
    };
    for (const char* c : candidates) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(c, ec)) return c;
    }
    return {};
}

struct Transfer {
    const CancelToken* cancel = nullptr;
    const TransferProgressFn* progress = nullptr;
    std::uint64_t base = 0;          // bytes already present for this HTTP attempt
    std::uint64_t* resumed = nullptr;  // pre-existing resumed bytes (reset to 0 if server ignores Range)
    std::uint64_t limit = 0;         // maximum total bytes (0 = unlimited)
    std::uint64_t received = 0;      // bytes received in this attempt
    std::uint64_t total = 0;         // declared or discovered total size (0 = unknown)
    std::uint64_t header_range_total = 0;
    std::string* memory = nullptr;
    fs::File* file = nullptr;
    bool over_limit = false;
    Error write_error{};
    bool write_failed = false;
    CURL* handle = nullptr;
    bool status_checked = false;
    bool discard = false;
    bool wrote_any = false;
    bool aborted_by_token = false;
    std::chrono::steady_clock::time_point last_write_time{std::chrono::steady_clock::now()};
};

std::size_t on_header(char* data, std::size_t size, std::size_t nmemb, void* user) {
    auto* t = static_cast<Transfer*>(user);
    const std::size_t n = size * nmemb;
    std::string_view line(data, n);
    if (starts_with_ci(line, "http/")) {
        // New response (e.g. after redirect): clear header state from previous hop.
        t->header_range_total = 0;
        return n;
    }
    if (starts_with_ci(line, "content-range:")) {
        const auto slash = line.rfind('/');
        if (slash != std::string_view::npos && slash + 1 < line.size()) {
            std::string_view sv = line.substr(slash + 1);
            while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) sv.remove_prefix(1);
            while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
                sv.remove_suffix(1);
            }
            if (!sv.empty() && sv != "*") {
                std::uint64_t value = 0;
                const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), value);
                if (ec == std::errc{} && ptr == sv.data() + sv.size()) {
                    t->header_range_total = value;
                }
            }
        }
    }
    return n;
}

std::size_t on_write(char* data, std::size_t size, std::size_t nmemb, void* user) {
    auto* t = static_cast<Transfer*>(user);
    const std::size_t n = size * nmemb;
    if (!t->status_checked) {
        // First body bytes of the final response: decide resume vs restart.
        t->status_checked = true;
        long status = 0;
        curl_easy_getinfo(t->handle, CURLINFO_RESPONSE_CODE, &status);
        if (status >= 300) {
            t->discard = true;  // error page: never written to the destination
        } else {
            bool range_ignored_reset = false;
            if (status == 200 && t->base > 0 && t->file) {
                // Server ignored Range and sent the whole body: restart at zero.
                auto r = t->file->truncate(0);
                if (r) r = t->file->seek(0);
                if (!r) {
                    t->write_error = r.error();
                    t->write_failed = true;
                    return 0;
                }
                t->base = 0;
                if (t->resumed) *t->resumed = 0;
                range_ignored_reset = true;
            }
            if (t->total == 0) {
                if (status == 206 && t->header_range_total > 0) {
                    t->total = t->header_range_total;
                } else {
                    curl_off_t cl = -1;
                    if (curl_easy_getinfo(t->handle, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &cl) == CURLE_OK && cl >= 0) {
                        t->total = t->base + static_cast<std::uint64_t>(cl);
                    }
                }
            }
            if (range_ignored_reset && t->progress && *t->progress) {
                (*t->progress)(TransferEvent{0, t->total, 0, 0, true, false});
            }
        }
    }
    if (t->discard) {
        t->received += n;
        if (t->received > (64u << 10)) {
            t->over_limit = true;  // endless error body
            return 0;
        }
        return n;
    }
    if (t->limit != 0 && t->base + t->received + n > t->limit) {
        t->over_limit = true;
        return 0;
    }
    if (t->memory) {
        t->memory->append(data, n);
    } else if (t->file) {
        auto r = t->file->write_all(std::as_bytes(std::span(data, n)));
        if (!r) {
            t->write_error = r.error();
            t->write_failed = true;
            return 0;
        }
    }
    t->received += n;
    t->wrote_any = true;
    t->last_write_time = std::chrono::steady_clock::now();
    if (t->progress && *t->progress) {
        const std::uint64_t resumed_val = t->resumed ? *t->resumed : 0;
        (*t->progress)(TransferEvent{t->base + t->received, t->total, resumed_val, n, false, false});
    }
    if (t->cancel && (t->cancel->cancelled() || t->cancel->paused())) {
        t->aborted_by_token = true;
        return 0;  // abort immediately after flushing this chunk cleanly to disk
    }
    return n;
}

int on_progress(void* user, curl_off_t dltotal, curl_off_t, curl_off_t, curl_off_t) {
    auto* t = static_cast<Transfer*>(user);
    if (t->cancel->cancelled() || t->cancel->paused()) return 1;
    if (t->status_checked && !t->discard) {
        if (dltotal > 0 && t->total == 0) {
            t->total = t->base + static_cast<std::uint64_t>(dltotal);
        }
        if (t->wrote_any && t->progress && *t->progress) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= t->last_write_time &&
                (now - t->last_write_time) >= std::chrono::milliseconds(1000)) {
                const std::uint64_t resumed_val = t->resumed ? *t->resumed : 0;
                (*t->progress)(TransferEvent{t->base + t->received, t->total, resumed_val, 0, false, false});
            }
        }
    }
    return 0;
}

using CurlPtr = std::unique_ptr<CURL, decltype(&curl_easy_cleanup)>;
using SlistPtr = std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)>;

Result<long> perform(const Request& r, Transfer& t, std::uint64_t resume_from) {
    ensure_curl();
    CurlPtr curl(curl_easy_init(), &curl_easy_cleanup);
    if (!curl) return fail(Errc::internal, "curl_easy_init failed");
    CURL* h = curl.get();
    t.handle = h;
    SlistPtr headers(nullptr, &curl_slist_free_all);
    for (const auto& [k, v] : r.headers) {
        if (k.find_first_of("\r\n:") != std::string::npos || v.find_first_of("\r\n") != std::string::npos) {
            return fail(Errc::invalid_argument, "invalid HTTP header");
        }
        headers.reset(curl_slist_append(headers.release(), (k + ": " + v).c_str()));
    }
    if (resume_from > 0) {
        // Use an explicit Range header (matching WinHTTP) instead of
        // CURLOPT_RESUME_FROM_LARGE so a server that ignores Range and replies
        // 200 OK streams seamlessly into on_write() where we truncate & restart
        // from byte 0 in a single request rather than aborting with CURLE_RANGE_ERROR.
        const std::string range_hdr = std::format("Range: bytes={}-", resume_from);
        headers.reset(curl_slist_append(headers.release(), range_hdr.c_str()));
    }
    char errbuf[CURL_ERROR_SIZE] = {};
    curl_easy_setopt(h, CURLOPT_URL, r.url.c_str());
    curl_easy_setopt(h, CURLOPT_ERRORBUFFER, errbuf);
    curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(h, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, r.allow_insecure_http || is_loopback_http(r.url) ? "http,https" : "https");
    curl_easy_setopt(h, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    curl_easy_setopt(h, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(h, CURLOPT_SSL_VERIFYHOST, 2L);
    if (const std::string ca = ca_bundle(); !ca.empty()) curl_easy_setopt(h, CURLOPT_CAINFO, ca.c_str());
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, static_cast<long>(r.connect_timeout.count()));
    curl_easy_setopt(h, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(h, CURLOPT_LOW_SPEED_TIME, static_cast<long>(r.stall_timeout.count()));
    curl_easy_setopt(h, CURLOPT_USERAGENT, "Distributor/0.1");
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h, CURLOPT_FAILONERROR, 0L);
    if (headers) curl_easy_setopt(h, CURLOPT_HTTPHEADER, headers.get());
    curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, &on_header);
    curl_easy_setopt(h, CURLOPT_HEADERDATA, &t);
    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, &on_write);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, &t);
    curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, &on_progress);
    curl_easy_setopt(h, CURLOPT_XFERINFODATA, &t);

    const CURLcode rc = curl_easy_perform(h);
    long status = 0;
    curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &status);
    if (t.over_limit) return fail(Errc::limit_exceeded, "server sent more data than declared: " + r.url);
    if (t.write_failed) return std::unexpected(t.write_error);
    if (t.aborted_by_token || rc == CURLE_ABORTED_BY_CALLBACK) {
        return fail(Errc::cancelled, (t.cancel && t.cancel->paused()) ? "download paused" : "download cancelled");
    }
    if (rc == CURLE_OPERATION_TIMEDOUT) return fail(Errc::timeout, std::string("timed out: ") + errbuf);
    if (rc == CURLE_PEER_FAILED_VERIFICATION || rc == CURLE_SSL_CACERT_BADFILE || rc == CURLE_SSL_CONNECT_ERROR) {
        return fail(Errc::untrusted, std::string("TLS verification failed: ") + (errbuf[0] ? errbuf : curl_easy_strerror(rc)), rc);
    }
    if (rc == CURLE_RANGE_ERROR) return status;  // handled by caller as 416-like
    if (rc != CURLE_OK) {
        return fail(Errc::network, std::string(errbuf[0] ? errbuf : curl_easy_strerror(rc)), rc);
    }
    return status;
}

Result<std::string> fetch_http(const Request& r, std::size_t max_bytes, const CancelToken& cancel) {
    std::string body;
    Transfer t;
    t.cancel = &cancel;
    t.limit = max_bytes;
    t.memory = &body;
    DIST_ASSIGN(const long status, perform(r, t, 0));
    if (status != 200) return fail(Errc::http_status, std::format("HTTP {} for {}", status, r.url), status);
    return body;
}

Result<> download_http(const Request& r, const std::filesystem::path& dest, std::uint64_t expected,
                       std::uint64_t& effective_resumed, const TransferProgressFn& progress,
                       const CancelToken& cancel) {
    DIST_ASSIGN(fs::File out, fs::File::open(dest, fs::File::Mode::read_write));
    DIST_ASSIGN(std::uint64_t offset, out.size());
    if (expected != 0 && offset > expected) {
        DIST_TRY(out.truncate(0));
        offset = 0;
        effective_resumed = 0;
    }
    if (expected != 0 && offset == expected) {
        if (progress) progress(TransferEvent{offset, expected, effective_resumed, 0, true, true});
        return out.close();
    }
    for (int restart = 0; restart < 2; ++restart) {
        DIST_TRY(out.seek(offset));
        if (progress) {
            progress(TransferEvent{offset, expected, effective_resumed, 0, true, false});
        }
        Transfer t;
        t.cancel = &cancel;
        t.progress = &progress;
        t.base = offset;
        t.resumed = &effective_resumed;
        t.limit = expected;
        t.total = expected;
        t.file = &out;
        auto status = perform(r, t, offset);
        if (!status) {
            DIST_TRY(out.sync());
            return std::unexpected(status.error());
        }
        if (*status == 206 || *status == 200) {
            DIST_TRY(out.sync());
            const std::uint64_t final_received = t.base + t.received;
            if (expected != 0 && final_received < expected) {
                return fail(Errc::network,
                            std::format("short download: {} of {} bytes for {}", final_received, expected, r.url));
            }
            DIST_TRY(out.close());
            if (progress) {
                progress(TransferEvent{final_received, t.total, effective_resumed, 0, false, true});
            }
            return {};
        }
        if (*status == 416) {
            DIST_TRY(out.truncate(0));
            offset = 0;
            effective_resumed = 0;
            continue;
        }
        return fail(Errc::http_status, std::format("HTTP {} for {}", *status, r.url), *status);
    }
    return fail(Errc::network, "server does not honour range requests consistently: " + r.url);
}

#endif

}  // namespace

std::string file_url(const std::filesystem::path& path) {
    std::error_code ec;
    auto abs = std::filesystem::absolute(path, ec);
    std::string p = fs::to_utf8(ec ? path : abs);
#if defined(_WIN32)
    if (!p.empty() && p.front() != '/') p.insert(p.begin(), '/');
#endif
    return "file://" + percent_encode_path(p);
}

Result<std::filesystem::path> file_url_to_path(std::string_view url) {
    if (!starts_with_ci(url, "file://")) return fail(Errc::invalid_argument, "not a file URL");
    std::string_view rest = url.substr(7);
    if (!rest.starts_with('/')) {
        // file://host/path is only meaningful for "localhost".
        if (!starts_with_ci(rest, "localhost/")) return fail(Errc::unsupported, "remote file URLs are not supported");
        rest.remove_prefix(9);
    }
    std::string decoded = percent_decode(rest);
    if (decoded.find('\0') != std::string::npos) return fail(Errc::invalid_argument, "NUL in file URL");
#if defined(_WIN32)
    if (decoded.size() >= 3 && decoded[0] == '/' && decoded[2] == ':') decoded.erase(0, 1);
#endif
    return fs::from_utf8(decoded);
}

std::string resolve_url(std::string_view base, std::string_view reference) {
    if (has_scheme(reference)) return std::string(reference);
    if (!has_scheme(base)) {
        // Plain filesystem base path.
        return resolve_url(file_url(fs::from_utf8(base)), reference);
    }
    const auto scheme_end = base.find("://") + 3;
    const auto path_start = base.find('/', scheme_end);
    std::string_view origin = path_start == std::string_view::npos ? base : base.substr(0, path_start);
    if (reference.starts_with('/')) return std::string(origin) + std::string(reference);
    std::string_view dir = base;
    if (const auto q = dir.find_first_of("?#"); q != std::string_view::npos) dir = dir.substr(0, q);
    const auto last = dir.rfind('/');
    if (last == std::string_view::npos || last < scheme_end) return std::string(dir) + "/" + std::string(reference);
    return std::string(dir.substr(0, last + 1)) + std::string(reference);
}

#if defined(_WIN32)
namespace detail {
Result<long> winhttp_stream(
    const Request& r, std::uint64_t resume_from, std::uint64_t limit,
    const std::function<Result<>(std::span<const std::byte>, long status, std::uint64_t response_total)>& on_chunk,
    const CancelToken& cancel);
}  // namespace detail
#endif

bool https_supported() noexcept {
#if defined(DISTRIBUTOR_HAS_CURL) || defined(_WIN32)
    return true;
#else
    return false;
#endif
}

Result<std::string> fetch(const Request& request, std::size_t max_bytes, const CancelToken& cancel,
                          const RetryPolicy& retry) {
    DIST_TRY(check_scheme(request));
    if (starts_with_ci(request.url, "file://")) return fetch_file(request, max_bytes);
#if defined(DISTRIBUTOR_HAS_CURL)
    return with_retry(retry, cancel, request.on_retry, [&] { return fetch_http(request, max_bytes, cancel); });
#elif defined(_WIN32)
    return with_retry(retry, cancel, request.on_retry, [&]() -> Result<std::string> {
        std::string body;
        DIST_ASSIGN(const long status, detail::winhttp_stream(
                                           request, 0, max_bytes,
                                           [&](std::span<const std::byte> data, long st, std::uint64_t) -> Result<> {
                                               if (st == 200 && !data.empty()) {
                                                   body.append(reinterpret_cast<const char*>(data.data()), data.size());
                                               }
                                               return {};
                                           },
                                           cancel));
        if (status != 200) return fail(Errc::http_status, std::format("HTTP {} for {}", status, request.url), status);
        return body;
    });
#else
    (void)retry;
    (void)cancel;
    return fail(Errc::unsupported, "this build has no HTTP transport for " + std::string(platform::current_os()));
#endif
}

Result<> download(const Request& request, const std::filesystem::path& destination, std::uint64_t expected_size,
                  const TransferProgressFn& progress, const CancelToken& cancel, const RetryPolicy& retry) {
    DIST_TRY(check_scheme(request));
    if (starts_with_ci(request.url, "file://")) {
        return download_file(request, destination, expected_size, progress, cancel);
    }
    std::error_code ec;
    std::uint64_t effective_resumed =
        std::filesystem::is_regular_file(destination, ec) ? std::filesystem::file_size(destination, ec) : 0;
    if (ec || (expected_size != 0 && effective_resumed > expected_size)) {
        effective_resumed = 0;
    }
#if defined(DISTRIBUTOR_HAS_CURL)
    return with_retry(retry, cancel, request.on_retry, [&] {
        return download_http(request, destination, expected_size, effective_resumed, progress, cancel);
    });
#elif defined(_WIN32)
    return with_retry(retry, cancel, request.on_retry, [&]() -> Result<> {
        DIST_ASSIGN(fs::File out, fs::File::open(destination, fs::File::Mode::read_write));
        DIST_ASSIGN(std::uint64_t offset, out.size());
        if (expected_size != 0 && offset > expected_size) {
            DIST_TRY(out.truncate(0));
            offset = 0;
            effective_resumed = 0;
        }
        if (expected_size != 0 && offset == expected_size) {
            if (progress) progress(TransferEvent{offset, expected_size, effective_resumed, 0, true, true});
            return out.close();
        }
        for (int restart = 0; restart < 2; ++restart) {
            DIST_TRY(out.seek(offset));
            if (progress) {
                progress(TransferEvent{offset, expected_size, effective_resumed, 0, true, false});
            }
            bool reset = false;
            std::uint64_t done = offset;
            std::uint64_t known_total = expected_size;
            auto status = detail::winhttp_stream(
                request, offset, expected_size,
                [&](std::span<const std::byte> data, long st, std::uint64_t response_total) -> Result<> {
                    if (st != 200 && st != 206) return {};
                    bool range_ignored_reset = false;
                    if (st == 200 && offset > 0 && !reset) {
                        DIST_TRY(out.truncate(0));
                        DIST_TRY(out.seek(0));
                        done = 0;
                        effective_resumed = 0;
                        reset = true;
                        range_ignored_reset = true;
                    }
                    if (known_total == 0 && response_total > 0) {
                        known_total = response_total;
                    }
                    if (data.empty()) {
                        if (progress && (range_ignored_reset || known_total > 0)) {
                            progress(TransferEvent{done, known_total, effective_resumed, 0, range_ignored_reset, false});
                        }
                        return {};
                    }
                    DIST_TRY(out.write_all(data));
                    done += data.size();
                    if (progress) {
                        progress(TransferEvent{done, known_total, effective_resumed, data.size(), false, false});
                    }
                    return {};
                },
                cancel);
            if (!status) {
                DIST_TRY(out.sync());
                return std::unexpected(status.error());
            }
            if (*status == 200 || *status == 206) {
                DIST_TRY(out.sync());
                if (expected_size != 0 && done < expected_size) {
                    return fail(Errc::network,
                                std::format("short download: {} of {} bytes for {}", done, expected_size, request.url));
                }
                DIST_TRY(out.close());
                if (progress) {
                    progress(TransferEvent{done, known_total, effective_resumed, 0, false, true});
                }
                return {};
            }
            if (*status == 416) {
                DIST_TRY(out.truncate(0));
                offset = 0;
                effective_resumed = 0;
                continue;
            }
            DIST_TRY(out.sync());
            return fail(Errc::http_status, std::format("HTTP {} for {}", *status, request.url), *status);
        }
        return fail(Errc::network, "server does not honour range requests consistently: " + request.url);
    });
#else
    (void)retry;
    (void)cancel;
    (void)progress;
    return fail(Errc::unsupported, "this build has no HTTP transport for " + std::string(platform::current_os()));
#endif
}

}  // namespace distributor::net
