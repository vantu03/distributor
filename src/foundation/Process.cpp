// SPDX-License-Identifier: MIT
#include "foundation/Process.hpp"

#include "foundation/Fs.hpp"

#include <thread>

#if defined(_WIN32)
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <crt_externs.h>
#include <mach-o/dyld.h>
#include <sys/event.h>
#endif
extern char** environ;  // NOLINT
#endif

namespace distributor::process {

std::wstring quote_windows_arg(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        return arg;
    }
    std::wstring out = L"\"";
    for (auto it = arg.begin();; ++it) {
        std::size_t backslashes = 0;
        while (it != arg.end() && *it == L'\\') {
            ++it;
            ++backslashes;
        }
        if (it == arg.end()) {
            out.append(backslashes * 2, L'\\');
            break;
        }
        if (*it == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            out.append(backslashes, L'\\');
            out.push_back(*it);
        }
    }
    out.push_back(L'"');
    return out;
}

#if defined(_WIN32)

Pid current_pid() noexcept { return static_cast<Pid>(::GetCurrentProcessId()); }

Result<std::filesystem::path> current_executable() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = ::GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (n == 0) {
            return fail_last_os_error("GetModuleFileNameW");
        }
        if (n < buffer.size()) {
            buffer.resize(n);
            return std::filesystem::path(buffer);
        }
        buffer.resize(buffer.size() * 2);
    }
}

namespace {
Result<PROCESS_INFORMATION> create(const SpawnOptions& o, bool detached) {
    std::wstring cmd = quote_windows_arg(o.executable.wstring());
    for (const auto& a : o.args) {
        cmd += L' ';
        cmd += quote_windows_arg(fs::from_utf8(a).wstring());
    }
    std::wstring env_block;
    if (!o.env.empty()) {
        LPWCH current = ::GetEnvironmentStringsW();
        for (LPWCH p = current; *p; p += wcslen(p) + 1) {
            env_block.append(p);
            env_block.push_back(L'\0');
        }
        ::FreeEnvironmentStringsW(current);
        for (const auto& [k, v] : o.env) {
            env_block += fs::from_utf8(k).wstring() + L"=" + fs::from_utf8(v).wstring();
            env_block.push_back(L'\0');
        }
        env_block.push_back(L'\0');
    }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    DWORD flags = CREATE_UNICODE_ENVIRONMENT;
    if (detached) {
        flags |= DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP | CREATE_BREAKAWAY_FROM_JOB;
    }
    const std::wstring cwd = o.working_directory ? o.working_directory->wstring() : std::wstring();
    BOOL ok = ::CreateProcessW(o.executable.c_str(), cmd.data(), nullptr, nullptr, FALSE, flags,
                               env_block.empty() ? nullptr : env_block.data(),
                               cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
    if (!ok && detached && ::GetLastError() == ERROR_ACCESS_DENIED) {
        // Job objects that forbid breakaway: retry without the flag.
        flags &= ~static_cast<DWORD>(CREATE_BREAKAWAY_FROM_JOB);
        ok = ::CreateProcessW(o.executable.c_str(), cmd.data(), nullptr, nullptr, FALSE, flags,
                              env_block.empty() ? nullptr : env_block.data(),
                              cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
    }
    if (!ok) {
        return fail_last_os_error("CreateProcessW " + fs::to_utf8(o.executable));
    }
    return pi;
}
}  // namespace

Result<Pid> spawn(const SpawnOptions& options) {
    DIST_ASSIGN(PROCESS_INFORMATION pi, create(options, options.detached));
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    return static_cast<Pid>(pi.dwProcessId);
}

Result<int> run(const SpawnOptions& options) {
    DIST_ASSIGN(PROCESS_INFORMATION pi, create(options, false));
    ::CloseHandle(pi.hThread);
    ::WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    ::GetExitCodeProcess(pi.hProcess, &code);
    ::CloseHandle(pi.hProcess);
    return static_cast<int>(code);
}

Result<int> wait_child(Pid pid) {
    HANDLE h = ::OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (h == nullptr) {
        return fail_last_os_error("OpenProcess");
    }
    ::WaitForSingleObject(h, INFINITE);
    DWORD code = 0;
    ::GetExitCodeProcess(h, &code);
    ::CloseHandle(h);
    return static_cast<int>(code);
}

Result<std::optional<int>> try_wait_child(Pid pid) {
    HANDLE h = ::OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (h == nullptr) {
        return fail_last_os_error("OpenProcess");
    }
    const DWORD rc = ::WaitForSingleObject(h, 0);
    if (rc == WAIT_TIMEOUT) {
        ::CloseHandle(h);
        return std::optional<int>{};
    }
    DWORD code = 0;
    ::GetExitCodeProcess(h, &code);
    ::CloseHandle(h);
    return std::optional<int>{static_cast<int>(code)};
}

Result<> wait_for_exit(Pid pid, std::chrono::milliseconds timeout) {
    HANDLE h = ::OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
    if (h == nullptr) {
        return {};  // already gone (or not ours to observe)
    }
    const DWORD rc = ::WaitForSingleObject(h, static_cast<DWORD>(timeout.count()));
    ::CloseHandle(h);
    if (rc == WAIT_TIMEOUT) {
        return fail(Errc::timeout, "process " + std::to_string(pid) + " did not exit");
    }
    return {};
}

bool is_running(Pid pid) noexcept {
    HANDLE h = ::OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
    if (h == nullptr) {
        return false;
    }
    const bool running = ::WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    ::CloseHandle(h);
    return running;
}

#else  // POSIX

Pid current_pid() noexcept { return static_cast<Pid>(::getpid()); }

Result<std::filesystem::path> current_executable() {
#if defined(__APPLE__)
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string buffer(size, '\0');
    if (_NSGetExecutablePath(buffer.data(), &size) != 0) {
        return fail(Errc::internal, "_NSGetExecutablePath failed");
    }
    std::error_code ec;
    auto p = std::filesystem::canonical(buffer.c_str(), ec);
    if (ec) {
        return fail_system(ec, "resolve executable path");
    }
    return p;
#else
    std::error_code ec;
    auto p = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (ec) {
        return fail_system(ec, "read /proc/self/exe");
    }
    return p;
#endif
}

namespace {
struct CStrings {
    std::vector<std::string> storage;
    std::vector<char*> pointers;
    char** data() {
        pointers.clear();
        for (auto& s : storage) pointers.push_back(s.data());
        pointers.push_back(nullptr);
        return pointers.data();
    }
};

Result<Pid> spawn_posix(const SpawnOptions& o) {
    CStrings argv;
    argv.storage.push_back(o.executable.string());
    for (const auto& a : o.args) argv.storage.push_back(a);

    CStrings envp;
    for (char** e = environ; e != nullptr && *e != nullptr; ++e) {
        std::string_view kv(*e);
        bool overridden = false;
        for (const auto& [k, v] : o.env) {
            if (kv.size() > k.size() && kv.starts_with(k) && kv[k.size()] == '=') {
                overridden = true;
                break;
            }
        }
        if (!overridden) envp.storage.emplace_back(kv);
    }
    for (const auto& [k, v] : o.env) envp.storage.push_back(k + "=" + v);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    short flags = POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
    sigset_t empty_mask;
    sigemptyset(&empty_mask);
    posix_spawnattr_setsigmask(&attr, &empty_mask);
    sigset_t defaults;
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGPIPE);
    sigaddset(&defaults, SIGCHLD);
    posix_spawnattr_setsigdefault(&attr, &defaults);
    if (o.detached) {
#if defined(POSIX_SPAWN_SETSID)
        flags |= POSIX_SPAWN_SETSID;
#else
        flags |= POSIX_SPAWN_SETPGROUP;
        posix_spawnattr_setpgroup(&attr, 0);
#endif
        posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
        posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0);
    }
    if (o.working_directory) {
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 29))
        posix_spawn_file_actions_addchdir_np(&actions, o.working_directory->c_str());
#elif defined(__APPLE__)
        posix_spawn_file_actions_addchdir_np(&actions, o.working_directory->c_str());
#endif
    }
    posix_spawnattr_setflags(&attr, flags);
    pid_t pid = -1;
    const int rc = ::posix_spawn(&pid, o.executable.c_str(), &actions, &attr, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    if (rc != 0) {
        errno = rc;
        return fail_last_os_error("spawn " + o.executable.string());
    }
    return static_cast<Pid>(pid);
}
}  // namespace

Result<Pid> spawn(const SpawnOptions& options) { return spawn_posix(options); }

Result<int> wait_child(Pid pid) {
    int status = 0;
    for (;;) {
        const pid_t r = ::waitpid(static_cast<pid_t>(pid), &status, 0);
        if (r >= 0) break;
        if (errno != EINTR) return fail_last_os_error("waitpid");
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return -1;
}

Result<std::optional<int>> try_wait_child(Pid pid) {
    int status = 0;
    for (;;) {
        const pid_t r = ::waitpid(static_cast<pid_t>(pid), &status, WNOHANG);
        if (r == 0) return std::optional<int>{};
        if (r > 0) {
            if (WIFEXITED(status)) return std::optional<int>{WEXITSTATUS(status)};
            if (WIFSIGNALED(status)) return std::optional<int>{128 + WTERMSIG(status)};
            return std::optional<int>{-1};
        }
        if (errno != EINTR) return fail_last_os_error("waitpid");
    }
}

Result<int> run(const SpawnOptions& options) {
    SpawnOptions attached = options;
    attached.detached = false;
    DIST_ASSIGN(const Pid pid, spawn_posix(attached));
    return wait_child(pid);
}

bool is_running(Pid pid) noexcept {
    if (pid <= 0) return false;
    if (::kill(static_cast<pid_t>(pid), 0) == 0) {
#if defined(__linux__)
        // A zombie (exited, not yet reaped) is not running.
        std::error_code ec;
        const auto stat = fs::read_file("/proc/" + std::to_string(pid) + "/stat", 4096);
        if (stat) {
            const auto close_paren = stat->rfind(')');
            if (close_paren != std::string::npos && close_paren + 2 < stat->size() &&
                (*stat)[close_paren + 2] == 'Z') {
                return false;
            }
        }
#endif
        return true;
    }
    return errno == EPERM;
}

Result<> wait_for_exit(Pid pid, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
#if defined(__linux__) && defined(SYS_pidfd_open)
    const int pidfd = static_cast<int>(::syscall(SYS_pidfd_open, static_cast<pid_t>(pid), 0));
    if (pidfd >= 0) {
        pollfd pfd{pidfd, POLLIN, 0};
        for (;;) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now());
            if (left.count() <= 0) {
                ::close(pidfd);
                return fail(Errc::timeout, "process " + std::to_string(pid) + " did not exit");
            }
            const int rc = ::poll(&pfd, 1, static_cast<int>(std::min<std::int64_t>(left.count(), 1000)));
            if (rc > 0) {
                ::close(pidfd);
                return {};
            }
            if (rc < 0 && errno != EINTR) {
                break;  // fall back to polling
            }
            if (!is_running(pid)) {
                ::close(pidfd);
                return {};
            }
        }
        ::close(pidfd);
    } else if (errno == ESRCH) {
        return {};
    }
#endif
    while (is_running(pid)) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return fail(Errc::timeout, "process " + std::to_string(pid) + " did not exit");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return {};
}

#endif

}  // namespace distributor::process
