// SPDX-License-Identifier: MIT
// Tiny cross-platform (POSIX + Winsock2) loopback HTTP/1.1 file server for tests
// (zero external runtime). Supports GET, Range requests, fault injection
// (transient 503s, truncated response on first attempt for resume testing),
// required header checks, and request counting.
#pragma once

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "foundation/Fs.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace distributor::test {

class LocalHttpServer {
public:
#if defined(_WIN32)
    using SocketFd = SOCKET;
    static constexpr SocketFd kInvalidSocket = INVALID_SOCKET;
#else
    using SocketFd = int;
    static constexpr SocketFd kInvalidSocket = -1;
#endif

    explicit LocalHttpServer(std::filesystem::path root) : root_(std::move(root)) {
#if defined(_WIN32)
        struct WsaInit {
            WsaInit() {
                WSADATA data{};
                ::WSAStartup(MAKEWORD(2, 2), &data);
            }
        };
        static WsaInit wsa;
#endif
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        int opt = 1;
        ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        ::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        socklen_t len = sizeof(addr);
        ::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr), &len);
        port_ = ntohs(addr.sin_port);
        ::listen(listen_fd_, 16);
        thread_ = std::thread([this] { serve(); });
    }

    ~LocalHttpServer() { stop(); }
    LocalHttpServer(const LocalHttpServer&) = delete;
    LocalHttpServer& operator=(const LocalHttpServer&) = delete;

    void stop() {
        if (!stopping_.exchange(true)) {
            if (listen_fd_ != kInvalidSocket) {
                shutdown_socket(listen_fd_);
                close_socket(listen_fd_);
                listen_fd_ = kInvalidSocket;
            }
            if (thread_.joinable()) thread_.join();
        }
    }

    [[nodiscard]] std::uint16_t port() const noexcept { return port_; }
    [[nodiscard]] std::string base_url() const { return std::format("http://127.0.0.1:{}/", port_); }
    [[nodiscard]] int request_count() const noexcept { return requests_.load(); }
    [[nodiscard]] int range_request_count() const noexcept { return range_requests_.load(); }
    [[nodiscard]] int active_connections() const noexcept { return active_connections_.load(); }
    [[nodiscard]] std::vector<std::uint64_t> range_offsets() const {
        const std::scoped_lock lk(range_mu_);
        return range_offsets_;
    }

    // Fault injection & auth verification knobs.
    void fail_next_with_503(int count) { fail_503_.store(count); }
    void truncate_first_package_at(std::uint64_t bytes) { truncate_pkg_at_.store(bytes); }
    void ignore_range(bool enabled) { ignore_range_.store(enabled); }
    void omit_content_length(bool enabled) { omit_content_length_.store(enabled); }
    void throttle_bytes_per_second(std::uint64_t bps) { throttle_bps_.store(bps); }
    void set_chunk_size(std::size_t bytes) { chunk_size_.store(bytes == 0 ? 65536 : bytes); }
    void require_header(std::string lower_substring) {
        const std::scoped_lock lk(auth_mu_);
        required_header_ = std::move(lower_substring);
    }

private:
    static void close_socket(SocketFd s) noexcept {
#if defined(_WIN32)
        ::closesocket(s);
#else
        ::close(s);
#endif
    }

    static void shutdown_socket(SocketFd s) noexcept {
#if defined(_WIN32)
        ::shutdown(s, SD_BOTH);
#else
        ::shutdown(s, SHUT_RDWR);
#endif
    }

    static bool send_all_checked(SocketFd fd, std::string_view data) {
        while (!data.empty()) {
#if defined(_WIN32)
            const int want = static_cast<int>(std::min<std::size_t>(data.size(), 1u << 20));
            const int n = ::send(fd, data.data(), want, 0);
#elif defined(MSG_NOSIGNAL)
            const ssize_t n = ::send(fd, data.data(), data.size(), MSG_NOSIGNAL);
#else
            const ssize_t n = ::send(fd, data.data(), data.size(), 0);
#endif
            if (n <= 0) return false;
            data.remove_prefix(static_cast<std::size_t>(n));
        }
        return true;
    }

    static void send_all(SocketFd fd, std::string_view data) { (void)send_all_checked(fd, data); }

    void handle(SocketFd client) {
        std::string req;
        char buf[4096];
        while (req.find("\r\n\r\n") == std::string::npos && req.size() < 32768) {
#if defined(_WIN32)
            const int n = ::recv(client, buf, static_cast<int>(sizeof(buf)), 0);
#else
            const ssize_t n = ::recv(client, buf, sizeof(buf), 0);
#endif
            if (n <= 0) return;
            req.append(buf, static_cast<std::size_t>(n));
        }
        requests_.fetch_add(1);
        const auto first_end = req.find("\r\n");
        if (first_end == std::string::npos) return;
        const std::string_view line(req.data(), first_end);
        const auto sp1 = line.find(' ');
        const auto sp2 = sp1 == std::string_view::npos ? sp1 : line.find(' ', sp1 + 1);
        if (sp1 == std::string_view::npos || sp2 == std::string_view::npos) return;
        std::string target(line.substr(sp1 + 1, sp2 - sp1 - 1));
        if (const auto q = target.find('?'); q != std::string::npos) target.resize(q);
        while (!target.empty() && target.front() == '/') target.erase(0, 1);

        if (fail_503_.load() > 0 && fail_503_.fetch_sub(1) > 0) {
            send_all(client, "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 5\r\nConnection: close\r\n\r\nretry");
            return;
        }

        if (target.find("..") != std::string::npos) {
            send_all(client, "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
            return;
        }
        const auto path = root_ / fs::from_utf8(target);
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec)) {
            send_all(client, "HTTP/1.1 404 Not Found\r\nContent-Length: 9\r\nConnection: close\r\n\r\nnot found");
            return;
        }
        auto file = fs::File::open(path, fs::File::Mode::read);
        if (!file) {
            send_all(client, "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
            return;
        }
        const auto total = *file->size();
        std::uint64_t start = 0;
        bool has_range = false;
        const std::string lower_req = [&] {
            std::string s = req;
            for (char& c : s) {
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            }
            return s;
        }();
        {
            const std::scoped_lock lk(auth_mu_);
            if (!required_header_.empty() && lower_req.find(required_header_) == std::string::npos) {
                send_all(client, "HTTP/1.1 401 Unauthorized\r\nContent-Length: 12\r\nConnection: close\r\n\r\nunauthorized");
                return;
            }
        }
        if (const auto rpos = lower_req.find("\r\nrange: bytes="); rpos != std::string::npos) {
            const auto dash = lower_req.find('-', rpos + 15);
            if (dash != std::string::npos) {
                try {
                    const auto requested = std::stoull(lower_req.substr(rpos + 15, dash - (rpos + 15)));
                    range_requests_.fetch_add(1);
                    {
                        const std::scoped_lock lk(range_mu_);
                        range_offsets_.push_back(requested);
                    }
                    if (!ignore_range_.load()) {
                        start = requested;
                        has_range = true;
                    }
                } catch (...) {
                }
            }
        }
        if (has_range && start >= total) {
            send_all(client, std::format("HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */{}\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", total));
            return;
        }
        const std::uint64_t remaining = total - start;
        std::uint64_t send_limit = remaining;
        if (target.ends_with(".distpkg") || target.ends_with(".distdelta")) {
            const auto cut = truncate_pkg_at_.exchange(0);
            if (cut > 0 && cut < remaining) send_limit = cut;
        }
        const bool omit_cl = omit_content_length_.load();
        std::string hdr;
        if (has_range) {
            if (omit_cl) {
                hdr = std::format(
                    "HTTP/1.1 206 Partial Content\r\nAccept-Ranges: bytes\r\nContent-Range: bytes {}-{}/*\r\n"
                    "Connection: close\r\n\r\n",
                    start, total - 1);
            } else {
                hdr = std::format(
                    "HTTP/1.1 206 Partial Content\r\nAccept-Ranges: bytes\r\nContent-Range: bytes {}-{}/{}\r\n"
                    "Content-Length: {}\r\nConnection: close\r\n\r\n",
                    start, total - 1, total, remaining);
            }
        } else {
            if (omit_cl) {
                hdr = "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n";
            } else {
                hdr = std::format(
                    "HTTP/1.1 200 OK\r\nAccept-Ranges: bytes\r\nContent-Length: {}\r\nConnection: close\r\n\r\n", total);
            }
        }
        send_all(client, hdr);
        (void)file->seek(start);
        const std::size_t csize = chunk_size_.load();
        const std::uint64_t bps = throttle_bps_.load();
        std::vector<std::byte> chunk(csize);
        std::uint64_t sent = 0;
        const auto send_start = std::chrono::steady_clock::now();
        while (sent < send_limit && !stopping_.load()) {
            const auto want = static_cast<std::size_t>(std::min<std::uint64_t>(chunk.size(), send_limit - sent));
            auto got = file->read(std::span(chunk).first(want));
            if (!got || *got == 0) break;
            if (!send_all_checked(client, std::string_view(reinterpret_cast<const char*>(chunk.data()), *got))) {
                break;
            }
            sent += *got;
            if (bps > 0 && sent < send_limit) {
                const auto expected_us =
                    static_cast<std::int64_t>((static_cast<double>(sent) / static_cast<double>(bps)) * 1'000'000.0);
                const auto deadline = send_start + std::chrono::microseconds(expected_us);
                while (!stopping_.load() && std::chrono::steady_clock::now() < deadline) {
                    const auto rem = deadline - std::chrono::steady_clock::now();
                    std::this_thread::sleep_for(
                        std::min(rem, std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                          std::chrono::milliseconds(10))));
                }
            }
        }
    }

    void serve() {
        while (!stopping_.load()) {
            sockaddr_in peer{};
            socklen_t len = sizeof(peer);
            const SocketFd client = ::accept(listen_fd_, reinterpret_cast<sockaddr*>(&peer), &len);
            if (client == kInvalidSocket) {
                if (stopping_.load()) break;
                continue;
            }
#if defined(SO_NOSIGPIPE)
            int nosig = 1;
            ::setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &nosig, sizeof(nosig));
#endif
            active_connections_.fetch_add(1);
            handle(client);
            close_socket(client);
            active_connections_.fetch_sub(1);
        }
    }

    std::filesystem::path root_;
    SocketFd listen_fd_ = kInvalidSocket;
    std::uint16_t port_ = 0;
    std::atomic<bool> stopping_{false};
    std::atomic<int> requests_{0};
    std::atomic<int> range_requests_{0};
    std::atomic<int> active_connections_{0};
    mutable std::mutex range_mu_;
    std::vector<std::uint64_t> range_offsets_;
    std::atomic<int> fail_503_{0};
    std::atomic<std::uint64_t> truncate_pkg_at_{0};
    std::atomic<bool> ignore_range_{false};
    std::atomic<bool> omit_content_length_{false};
    std::atomic<std::uint64_t> throttle_bps_{0};
    std::atomic<std::size_t> chunk_size_{65536};
    std::mutex auth_mu_;
    std::string required_header_;
    std::thread thread_;
};

}  // namespace distributor::test
