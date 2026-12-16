// SPDX-License-Identifier: MIT
#include "foundation/Runtime.hpp"

#include "foundation/Fs.hpp"

#include <chrono>
#include <cstdlib>
#include <format>

#if defined(_WIN32)
#include <windows.h>
#include <shlobj.h>
#else
#include <pwd.h>
#include <unistd.h>
#endif

namespace distributor {

void Logger::set_sink(LogSink sink, LogLevel min_level) {
    const std::scoped_lock lock(mutex_);
    sink_ = std::move(sink);
    min_level_ = min_level;
}

void Logger::log(LogLevel level, std::string_view message) const {
    const std::scoped_lock lock(mutex_);
    if (sink_ && level >= min_level_) {
        sink_(level, message);
    }
}

namespace platform {

std::string_view current_os() noexcept {
#if defined(_WIN32)
    return "windows";
#elif defined(__APPLE__)
    return "macos";
#elif defined(__linux__)
    return "linux";
#else
    return "unknown";
#endif
}

std::string_view current_arch() noexcept {
#if defined(__x86_64__) || defined(_M_X64)
    return "x64";
#elif defined(__aarch64__) || defined(_M_ARM64)
    return "arm64";
#else
    return "unknown";
#endif
}

bool is_supported_os(std::string_view os) noexcept {
    return os == "linux" || os == "windows" || os == "macos";
}

bool is_supported_arch(std::string_view arch) noexcept { return arch == "x64" || arch == "arm64"; }

bool is_supported_package_arch(std::string_view os, std::string_view arch) noexcept {
    if (!is_supported_os(os)) return false;
    if (is_supported_arch(arch)) return true;
    return os == "macos" && arch == "universal";
}

bool is_arch_compatible(std::string_view os, std::string_view package_arch, std::string_view host_arch) noexcept {
    if (!is_supported_package_arch(os, package_arch) || !is_supported_arch(host_arch)) return false;
    if (package_arch == host_arch) return true;
    return os == "macos" && package_arch == "universal";
}

std::optional<std::string> env(std::string_view name) {
#if defined(_WIN32)
    const std::wstring wname = fs::from_utf8(name).wstring();
    const DWORD n = ::GetEnvironmentVariableW(wname.c_str(), nullptr, 0);
    if (n == 0) {
        return std::nullopt;
    }
    std::wstring value(n, L'\0');
    const DWORD got = ::GetEnvironmentVariableW(wname.c_str(), value.data(), n);
    value.resize(got);
    return fs::to_utf8(std::filesystem::path(value));
#else
    const std::string key(name);
    if (const char* v = std::getenv(key.c_str()); v != nullptr) {  // NOLINT(concurrency-mt-unsafe)
        return std::string(v);
    }
    return std::nullopt;
#endif
}

Result<std::filesystem::path> home_dir() {
#if defined(_WIN32)
    if (auto profile = env("USERPROFILE"); profile && !profile->empty()) {
        return fs::from_utf8(*profile);
    }
    return fail(Errc::not_found, "USERPROFILE is not set");
#else
    if (auto home = env("HOME"); home && !home->empty()) {
        return std::filesystem::path(*home);
    }
    if (const passwd* pw = ::getpwuid(::getuid()); pw != nullptr && pw->pw_dir != nullptr) {
        return std::filesystem::path(pw->pw_dir);
    }
    return fail(Errc::not_found, "cannot determine the home directory");
#endif
}

Result<std::filesystem::path> user_data_dir() {
#if defined(_WIN32)
    PWSTR raw = nullptr;
    if (FAILED(::SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &raw))) {
        return fail(Errc::not_found, "cannot resolve %LOCALAPPDATA%");
    }
    std::filesystem::path p(raw);
    ::CoTaskMemFree(raw);
    return p;
#elif defined(__APPLE__)
    DIST_ASSIGN(auto home, home_dir());
    return home / "Library" / "Application Support";
#else
    if (auto xdg = env("XDG_DATA_HOME"); xdg && !xdg->empty() && xdg->front() == '/') {
        return std::filesystem::path(*xdg);
    }
    DIST_ASSIGN(auto home, home_dir());
    return home / ".local" / "share";
#endif
}

Result<std::filesystem::path> user_config_dir() {
#if defined(_WIN32)
    PWSTR raw = nullptr;
    if (FAILED(::SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_CREATE, nullptr, &raw))) {
        return fail(Errc::not_found, "cannot resolve %APPDATA%");
    }
    std::filesystem::path p(raw);
    ::CoTaskMemFree(raw);
    return p;
#elif defined(__APPLE__)
    DIST_ASSIGN(auto home, home_dir());
    return home / "Library" / "Preferences";
#else
    if (auto xdg = env("XDG_CONFIG_HOME"); xdg && !xdg->empty() && xdg->front() == '/') {
        return std::filesystem::path(*xdg);
    }
    DIST_ASSIGN(auto home, home_dir());
    return home / ".config";
#endif
}

Result<std::filesystem::path> user_cache_dir() {
#if defined(_WIN32)
    return user_data_dir();
#elif defined(__APPLE__)
    DIST_ASSIGN(auto home, home_dir());
    return home / "Library" / "Caches";
#else
    if (auto xdg = env("XDG_CACHE_HOME"); xdg && !xdg->empty() && xdg->front() == '/') {
        return std::filesystem::path(*xdg);
    }
    DIST_ASSIGN(auto home, home_dir());
    return home / ".cache";
#endif
}

std::int64_t unix_now() noexcept {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string format_rfc3339(std::int64_t unix_seconds) {
    const std::chrono::sys_seconds tp{std::chrono::seconds(unix_seconds)};
    return std::format("{:%Y-%m-%dT%H:%M:%SZ}", tp);
}

Result<std::int64_t> parse_rfc3339(std::string_view text) {
    // Strict UTC form produced by format_rfc3339: YYYY-MM-DDTHH:MM:SSZ.
    if (text.size() != 20 || text[4] != '-' || text[7] != '-' || text[10] != 'T' || text[13] != ':' ||
        text[16] != ':' || text[19] != 'Z') {
        return fail(Errc::invalid_argument, "timestamp '" + std::string(text) + "' is not YYYY-MM-DDTHH:MM:SSZ");
    }
    auto num = [&](std::size_t pos, std::size_t len) -> int {
        int v = 0;
        for (std::size_t i = pos; i < pos + len; ++i) {
            if (text[i] < '0' || text[i] > '9') return -1;
            v = v * 10 + (text[i] - '0');
        }
        return v;
    };
    const int y = num(0, 4), mo = num(5, 2), d = num(8, 2), h = num(11, 2), mi = num(14, 2), s = num(17, 2);
    if (y < 0 || mo < 1 || mo > 12 || d < 1 || h < 0 || h > 23 || mi < 0 || mi > 59 || s < 0 || s > 60) {
        return fail(Errc::invalid_argument, "timestamp '" + std::string(text) + "' is out of range");
    }
    const std::chrono::year_month_day ymd{std::chrono::year(y), std::chrono::month(static_cast<unsigned>(mo)),
                                          std::chrono::day(static_cast<unsigned>(d))};
    if (!ymd.ok()) {
        return fail(Errc::invalid_argument, "timestamp '" + std::string(text) + "' is not a calendar date");
    }
    const auto days = std::chrono::sys_days(ymd);
    const auto secs = days.time_since_epoch() + std::chrono::hours(h) + std::chrono::minutes(mi) +
                      std::chrono::seconds(s);
    return std::chrono::duration_cast<std::chrono::seconds>(secs).count();
}

}  // namespace platform

}  // namespace distributor
