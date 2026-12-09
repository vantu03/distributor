// SPDX-License-Identifier: MIT
// Tiny POSIX loopback HTTP/1.1 file server for tests (zero external runtime).
// Supports GET, Range requests, fault injection (transient 503s, truncated
// response on first attempt for resume testing), and request counting.
#pragma once

#include "foundation/Fs.hpp"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <mutex>
#include <string>
#include <thread>

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

namespace distributor::test {

class LocalHttpServer {
public:
    explicit LocalHttpServer(std::filesystem::path root) : root_(std::move(root)) {
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        int opt = 1;
        ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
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
            if (listen_fd_ >= 0) {
                ::shutdown(listen_fd_, SHUT_RDWR);
                ::close(listen_fd_);
                listen_fd_ = -1;
            }
            if (thread_.joinable()) thread_.join();
        }
    }

    [[nodiscard]] std::uint16_t port() const noexcept { return port_; }
    [[nodiscard]] std::string base_url() const { return std::format("http://127.0.0.1:{}/", port_); }
    [[nodiscard]] int request_count() const noexcept { return requests_.load(); }
    [[nodiscard]] int range_request_count() const noexcept { return range_requests_.load(); }

    // Fault injection knobs.
    void fail_next_with_503(int count) { fail_503_.store(count); }
    void truncate_first_package_at(std::uint64_t bytes) { truncate_pkg_at_.store(bytes); }

private:
    static void send_all(int fd, std::string_view data) {
        while (!data.empty()) {
            const ssize_t n = ::send(fd, data.data(), data.size(), MSG_NOSIGNAL);
            if (n <= 0) return;
            data.remove_prefix(static_cast<std::size_t>(n));
        }
    }

    void handle(int client) {
        std::string req;
        char buf[4096];
        while (req.find("\r\n\r\n") == std::string::npos && req.size() < 32768) {
            const ssize_t n = ::recv(client, buf, sizeof(buf), 0);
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
        if (const auto rpos = lower_req.find("\r\nrange: bytes="); rpos != std::string::npos) {
            const auto dash = lower_req.find('-', rpos + 15);
            if (dash != std::string::npos) {
                try {
                    start = std::stoull(lower_req.substr(rpos + 15, dash - (rpos + 15)));
                    has_range = true;
                    range_requests_.fetch_add(1);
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
        std::string hdr;
        if (has_range) {
            hdr = std::format(
                "HTTP/1.1 206 Partial Content\r\nAccept-Ranges: bytes\r\nContent-Range: bytes {}-{}/{}\r\n"
                "Content-Length: {}\r\nConnection: close\r\n\r\n",
                start, total - 1, total, remaining);
        } else {
            hdr = std::format(
                "HTTP/1.1 200 OK\r\nAccept-Ranges: bytes\r\nContent-Length: {}\r\nConnection: close\r\n\r\n", total);
        }
        send_all(client, hdr);
        (void)file->seek(start);
        std::vector<std::byte> chunk(65536);
        std::uint64_t sent = 0;
        while (sent < send_limit) {
            const auto want = static_cast<std::size_t>(std::min<std::uint64_t>(chunk.size(), send_limit - sent));
            auto got = file->read(std::span(chunk).first(want));
            if (!got || *got == 0) break;
            send_all(client, std::string_view(reinterpret_cast<const char*>(chunk.data()), *got));
            sent += *got;
        }
    }

    void serve() {
        while (!stopping_.load()) {
            sockaddr_in peer{};
            socklen_t len = sizeof(peer);
            const int client = ::accept(listen_fd_, reinterpret_cast<sockaddr*>(&peer), &len);
            if (client < 0) {
                if (stopping_.load()) break;
                continue;
            }
            handle(client);
            ::close(client);
        }
    }

    std::filesystem::path root_;
    int listen_fd_ = -1;
    std::uint16_t port_ = 0;
    std::atomic<bool> stopping_{false};
    std::atomic<int> requests_{0};
    std::atomic<int> range_requests_{0};
    std::atomic<int> fail_503_{0};
    std::atomic<std::uint64_t> truncate_pkg_at_{0};
    std::thread thread_;
};

}  // namespace distributor::test
#endif
