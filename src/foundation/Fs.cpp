// SPDX-License-Identifier: MIT
#include "foundation/Fs.hpp"

#include "foundation/Crypto.hpp"

#include <array>
#include <format>
#include <limits>
#include <system_error>

#if defined(_WIN32)
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#endif

namespace distributor::fs {

stdfs::path from_utf8(std::string_view utf8) {
    std::u8string u8(utf8.begin(), utf8.end());
    return stdfs::path(u8);
}

std::string to_utf8(const stdfs::path& path) {
    const std::u8string u8 = path.generic_u8string();
    return std::string(u8.begin(), u8.end());
}

stdfs::path temp_sibling(const stdfs::path& path, std::string_view tag) {
    std::array<std::uint8_t, 6> nonce{};
    crypto::random_bytes(nonce);
    const std::string name = std::format(".{}.{}.{}", to_utf8(path.filename()),
                                         crypto::hex(nonce), tag);
    return path.parent_path() / from_utf8(name);
}

// ---------------------------------------------------------------------------
// File
// ---------------------------------------------------------------------------

#if defined(_WIN32)

File::~File() { (void)close(); }
File::File(File&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
File& File::operator=(File&& other) noexcept {
    if (this != &other) {
        (void)close();
        handle_ = std::exchange(other.handle_, nullptr);
    }
    return *this;
}
bool File::is_open() const noexcept { return handle_ != nullptr; }

Result<File> File::open(const stdfs::path& path, Mode mode, bool) {
    DWORD access = GENERIC_READ;
    DWORD disposition = OPEN_EXISTING;
    switch (mode) {
        case Mode::read: break;
        case Mode::write_new: access = GENERIC_WRITE; disposition = CREATE_NEW; break;
        case Mode::write_truncate: access = GENERIC_WRITE; disposition = CREATE_ALWAYS; break;
        case Mode::read_write: access = GENERIC_READ | GENERIC_WRITE; disposition = OPEN_ALWAYS; break;
        case Mode::append: access = FILE_APPEND_DATA; disposition = OPEN_ALWAYS; break;
    }
    const DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    const DWORD flags =
        FILE_ATTRIBUTE_NORMAL | (mode == Mode::read ? 0u : static_cast<DWORD>(FILE_FLAG_OPEN_REPARSE_POINT));
    HANDLE h = ::CreateFileW(path.c_str(), access, share, nullptr, disposition, flags, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return fail_last_os_error("open " + to_utf8(path));
    }
    File f;
    f.handle_ = h;
    return f;
}

Result<std::size_t> File::read(std::span<std::byte> buffer) {
    DWORD got = 0;
    const DWORD want = static_cast<DWORD>(std::min<std::size_t>(buffer.size(), 1u << 30));
    if (!::ReadFile(handle_, buffer.data(), want, &got, nullptr)) {
        return fail_last_os_error("read");
    }
    return static_cast<std::size_t>(got);
}

Result<> File::write_all(std::span<const std::byte> data) {
    while (!data.empty()) {
        DWORD wrote = 0;
        const DWORD want = static_cast<DWORD>(std::min<std::size_t>(data.size(), 1u << 30));
        if (!::WriteFile(handle_, data.data(), want, &wrote, nullptr)) {
            return fail_last_os_error("write");
        }
        data = data.subspan(wrote);
    }
    return {};
}

Result<> File::seek(std::uint64_t offset) {
    LARGE_INTEGER li;
    li.QuadPart = static_cast<LONGLONG>(offset);
    if (!::SetFilePointerEx(handle_, li, nullptr, FILE_BEGIN)) {
        return fail_last_os_error("seek");
    }
    return {};
}

Result<std::uint64_t> File::size() const {
    LARGE_INTEGER li;
    if (!::GetFileSizeEx(handle_, &li)) {
        return fail_last_os_error("size");
    }
    return static_cast<std::uint64_t>(li.QuadPart);
}

Result<> File::truncate(std::uint64_t size) {
    DIST_TRY(seek(size));
    if (!::SetEndOfFile(handle_)) {
        return fail_last_os_error("truncate");
    }
    return {};
}

Result<> File::sync() {
    if (!::FlushFileBuffers(handle_)) {
        return fail_last_os_error("flush");
    }
    return {};
}

Result<> File::close() {
    if (handle_ != nullptr) {
        HANDLE h = std::exchange(handle_, nullptr);
        if (!::CloseHandle(h)) {
            return fail_last_os_error("close");
        }
    }
    return {};
}

#else  // POSIX

File::~File() { (void)close(); }
File::File(File&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
File& File::operator=(File&& other) noexcept {
    if (this != &other) {
        (void)close();
        fd_ = std::exchange(other.fd_, -1);
    }
    return *this;
}
bool File::is_open() const noexcept { return fd_ >= 0; }

Result<File> File::open(const stdfs::path& path, Mode mode, bool executable) {
    int flags = O_CLOEXEC;
    switch (mode) {
        case Mode::read: flags |= O_RDONLY; break;
        case Mode::write_new: flags |= O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW; break;
        case Mode::write_truncate: flags |= O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW; break;
        case Mode::read_write: flags |= O_RDWR | O_CREAT | O_NOFOLLOW; break;
        case Mode::append: flags |= O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW; break;
    }
    const mode_t perms = executable ? 0755 : 0644;
    int fd = -1;
    do {
        fd = ::open(path.c_str(), flags, perms);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        return fail_last_os_error("open " + to_utf8(path));
    }
    File f;
    f.fd_ = fd;
    return f;
}

Result<std::size_t> File::read(std::span<std::byte> buffer) {
    for (;;) {
        const ssize_t n = ::read(fd_, buffer.data(), buffer.size());
        if (n >= 0) {
            return static_cast<std::size_t>(n);
        }
        if (errno != EINTR) {
            return fail_last_os_error("read");
        }
    }
}

Result<> File::write_all(std::span<const std::byte> data) {
    while (!data.empty()) {
        const ssize_t n = ::write(fd_, data.data(), data.size());
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return fail_last_os_error("write");
        }
        data = data.subspan(static_cast<std::size_t>(n));
    }
    return {};
}

Result<> File::seek(std::uint64_t offset) {
    if (::lseek(fd_, static_cast<off_t>(offset), SEEK_SET) < 0) {
        return fail_last_os_error("seek");
    }
    return {};
}

Result<std::uint64_t> File::size() const {
    struct stat st{};
    if (::fstat(fd_, &st) != 0) {
        return fail_last_os_error("stat");
    }
    return static_cast<std::uint64_t>(st.st_size);
}

Result<> File::truncate(std::uint64_t size) {
    if (::ftruncate(fd_, static_cast<off_t>(size)) != 0) {
        return fail_last_os_error("truncate");
    }
    return {};
}

Result<> File::sync() {
#if defined(__APPLE__)
    // fsync on Darwin does not flush the drive cache; F_FULLFSYNC does.
    if (::fcntl(fd_, F_FULLFSYNC) == 0) {
        return {};
    }
#endif
    if (::fsync(fd_) != 0) {
        return fail_last_os_error("fsync");
    }
    return {};
}

Result<> File::close() {
    if (fd_ >= 0) {
        const int fd = std::exchange(fd_, -1);
        if (::close(fd) != 0 && errno != EINTR) {
            return fail_last_os_error("close");
        }
    }
    return {};
}

#endif

Result<> File::read_exact(std::span<std::byte> buffer) {
    while (!buffer.empty()) {
        DIST_ASSIGN(const std::size_t n, read(buffer));
        if (n == 0) {
            return fail(Errc::corrupt, "unexpected end of file");
        }
        buffer = buffer.subspan(n);
    }
    return {};
}

// ---------------------------------------------------------------------------
// Whole-file helpers
// ---------------------------------------------------------------------------

Result<std::string> read_file(const stdfs::path& path, std::size_t max_bytes) {
    DIST_ASSIGN(File file, File::open(path, File::Mode::read));
    DIST_ASSIGN(const std::uint64_t size, file.size());
    if (size > max_bytes) {
        return fail(Errc::limit_exceeded,
                    std::format("{} is {} bytes, limit is {}", to_utf8(path), size, max_bytes));
    }
    if (size > 0) {
        std::string content(static_cast<std::size_t>(size), '\0');
        DIST_TRY(file.read_exact(std::as_writable_bytes(std::span(content))));
        return content;
    }
    // Regular empty file or virtual file (e.g. /proc) whose st_size is 0.
    std::string content;
    std::array<std::byte, 4096> chunk{};
    for (;;) {
        DIST_ASSIGN(const std::size_t n, file.read(chunk));
        if (n == 0) break;
        if (content.size() + n > max_bytes) {
            return fail(Errc::limit_exceeded,
                        std::format("{} exceeds limit of {} bytes", to_utf8(path), max_bytes));
        }
        content.append(reinterpret_cast<const char*>(chunk.data()), n);
    }
    return content;
}

Result<> sync_directory(const stdfs::path& dir) {
#if defined(_WIN32)
    (void)dir;
    return {};
#else
    const int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        return fail_last_os_error("open directory " + to_utf8(dir));
    }
    const int rc = ::fsync(fd);
    ::close(fd);
    if (rc != 0 && errno != EINVAL) {
        return fail_last_os_error("fsync directory " + to_utf8(dir));
    }
    return {};
#endif
}

Result<> rename_replace(const stdfs::path& from, const stdfs::path& to) {
#if defined(_WIN32)
    if (!::MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return fail_last_os_error("rename " + to_utf8(from) + " -> " + to_utf8(to));
    }
    return {};
#else
    if (::rename(from.c_str(), to.c_str()) != 0) {
        return fail_last_os_error("rename " + to_utf8(from) + " -> " + to_utf8(to));
    }
    return {};
#endif
}

Result<> write_file_atomic(const stdfs::path& path, std::string_view content, bool executable) {
    const stdfs::path tmp = temp_sibling(path);
    {
        DIST_ASSIGN(File file, File::open(tmp, File::Mode::write_new, executable));
        auto written = file.write_all(std::as_bytes(std::span(content)));
        if (written) {
            written = file.sync();
        }
        if (written) {
            written = file.close();
        }
        if (!written) {
            std::error_code ignored;
            stdfs::remove(tmp, ignored);
            return std::unexpected(written.error());
        }
    }
    if (auto renamed = rename_replace(tmp, path); !renamed) {
        std::error_code ignored;
        stdfs::remove(tmp, ignored);
        return renamed;
    }
    return sync_directory(path.parent_path().empty() ? stdfs::path(".") : path.parent_path());
}

Result<> create_directories(const stdfs::path& dir) {
    std::error_code ec;
    stdfs::create_directories(dir, ec);
    if (ec) {
        return fail_system(ec, "create directory " + to_utf8(dir));
    }
    return {};
}

Result<> create_private_directory(const stdfs::path& dir) {
#if defined(_WIN32)
    if (!::CreateDirectoryW(dir.c_str(), nullptr)) {
        return fail_last_os_error("create directory " + to_utf8(dir));
    }
    return {};
#else
    if (::mkdir(dir.c_str(), 0700) != 0) {
        return fail_last_os_error("create directory " + to_utf8(dir));
    }
    return {};
#endif
}

Result<> remove_all(const stdfs::path& path) {
    // std::filesystem::remove_all does not follow symlinks (it removes the link).
    std::error_code ec;
    stdfs::remove_all(path, ec);
    if (ec && ec != std::errc::no_such_file_or_directory) {
        return fail_system(ec, "remove " + to_utf8(path));
    }
    return {};
}

Result<bool> exists(const stdfs::path& path) {
    std::error_code ec;
    const auto st = stdfs::symlink_status(path, ec);
    if (ec && ec != std::errc::no_such_file_or_directory) {
        return fail_system(ec, "stat " + to_utf8(path));
    }
    return stdfs::exists(st);
}

Result<> copy_file(const stdfs::path& from, const stdfs::path& to, bool executable) {
    DIST_ASSIGN(File in, File::open(from, File::Mode::read));
    const stdfs::path tmp = temp_sibling(to);
    DIST_ASSIGN(File out, File::open(tmp, File::Mode::write_new, executable));
    std::vector<std::byte> buffer(1u << 20);
    auto copied = [&]() -> Result<> {
        for (;;) {
            DIST_ASSIGN(const std::size_t n, in.read(buffer));
            if (n == 0) {
                break;
            }
            DIST_TRY(out.write_all(std::span(buffer).first(n)));
        }
        DIST_TRY(out.sync());
        return out.close();
    }();
    if (!copied) {
        std::error_code ignored;
        stdfs::remove(tmp, ignored);
        return copied;
    }
    if (executable) {
        DIST_TRY(set_permissions(tmp, 0755));
    }
    return rename_replace(tmp, to);
}

Result<std::uint64_t> directory_size(const stdfs::path& dir) {
    std::uint64_t total = 0;
    std::error_code ec;
    for (auto it = stdfs::recursive_directory_iterator(dir, ec); !ec && it != stdfs::recursive_directory_iterator();
         it.increment(ec)) {
        if (it->is_regular_file(ec) && !it->is_symlink(ec)) {
            total += it->file_size(ec);
        }
    }
    if (ec) {
        return fail_system(ec, "scan " + to_utf8(dir));
    }
    return total;
}

Result<> set_permissions(const stdfs::path& path, std::uint32_t mode) {
#if defined(_WIN32)
    (void)path;
    (void)mode;
    return {};
#else
    if (::chmod(path.c_str(), static_cast<mode_t>(mode & 07777)) != 0) {
        return fail_last_os_error("chmod " + to_utf8(path));
    }
    return {};
#endif
}

Result<std::uint32_t> get_permissions(const stdfs::path& path) {
#if defined(_WIN32)
    (void)path;
    return 0644u;
#else
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0) {
        return fail_last_os_error("stat " + to_utf8(path));
    }
    return static_cast<std::uint32_t>(st.st_mode & 07777);
#endif
}

// ---------------------------------------------------------------------------
// FileLock
// ---------------------------------------------------------------------------

namespace {
Result<> lock_handle(File& file, const stdfs::path& lock_path, bool wait) {
#if defined(_WIN32)
    HANDLE h = static_cast<HANDLE>(file.native_handle());
    OVERLAPPED ov{};
    const DWORD flags = LOCKFILE_EXCLUSIVE_LOCK | (wait ? 0 : LOCKFILE_FAIL_IMMEDIATELY);
    if (!::LockFileEx(h, flags, 0, MAXDWORD, MAXDWORD, &ov)) {
        const DWORD err = ::GetLastError();
        if (err == ERROR_LOCK_VIOLATION || err == ERROR_IO_PENDING) {
            return fail(Errc::busy, "another process holds " + to_utf8(lock_path));
        }
        return fail(Errc::io, "lock " + to_utf8(lock_path), static_cast<std::int64_t>(err));
    }
    return {};
#else
    for (;;) {
        if (::flock(file.native_handle(), LOCK_EX | (wait ? 0 : LOCK_NB)) == 0) {
            return {};
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EWOULDBLOCK) {
            return fail(Errc::busy, "another process holds " + to_utf8(lock_path));
        }
        return fail_last_os_error("lock " + to_utf8(lock_path));
    }
#endif
}

Result<FileLock> make_lock(const stdfs::path& lock_path, bool wait, File& out) {
    DIST_ASSIGN(File f, File::open(lock_path, File::Mode::read_write));
    DIST_TRY(lock_handle(f, lock_path, wait));
    out = std::move(f);
    return FileLock{};
}
}  // namespace

Result<FileLock> FileLock::try_acquire(const stdfs::path& lock_path) {
    FileLock lock;
    DIST_TRY(make_lock(lock_path, false, lock.file_));
    return lock;
}

Result<FileLock> FileLock::acquire(const stdfs::path& lock_path) {
    FileLock lock;
    DIST_TRY(make_lock(lock_path, true, lock.file_));
    return lock;
}

// ---------------------------------------------------------------------------
// Preflight filesystem probes (disk space, writability, volume identity)
// ---------------------------------------------------------------------------

namespace {

stdfs::path nearest_existing_dir(const stdfs::path& path) {
    std::error_code ec;
    stdfs::path cur = path;
    while (!cur.empty()) {
        if (stdfs::exists(cur, ec)) {
            if (stdfs::is_directory(cur, ec)) return cur;
            const stdfs::path parent = cur.parent_path();
            if (parent == cur) return cur;
            cur = parent;
            continue;
        }
        const stdfs::path parent = cur.parent_path();
        if (parent == cur) break;
        cur = parent;
    }
    return cur;
}

bool is_volume_read_only(const stdfs::path& dir) noexcept {
#if defined(_WIN32)
    wchar_t vol_root[MAX_PATH]{};
    if (!::GetVolumePathNameW(dir.c_str(), vol_root, MAX_PATH)) return false;
    DWORD flags = 0;
    if (!::GetVolumeInformationW(vol_root, nullptr, 0, nullptr, nullptr, &flags, nullptr, 0)) return false;
    return (flags & FILE_READ_ONLY_VOLUME) != 0;
#else
    struct statvfs sv{};
    if (::statvfs(dir.c_str(), &sv) != 0) return false;
    return (sv.f_flag & ST_RDONLY) != 0;
#endif
}

}  // namespace

Result<DiskSpaceInfo> disk_space(const stdfs::path& path) {
    if (path.empty()) return fail(Errc::invalid_argument, "disk_space path is empty");
    const stdfs::path existing = nearest_existing_dir(path);
    if (existing.empty()) return fail(Errc::not_found, "no existing ancestor directory for " + to_utf8(path));
    std::error_code ec;
    const stdfs::space_info sp = stdfs::space(existing, ec);
    if (ec) return fail_system(ec, "query disk space for " + to_utf8(existing));
    constexpr auto unknown = static_cast<std::uintmax_t>(-1);
    if (sp.available == unknown) {
        return fail(Errc::io, "filesystem did not report available space for " + to_utf8(existing));
    }
    DiskSpaceInfo out;
    out.capacity_bytes = sp.capacity == unknown ? 0 : static_cast<std::uint64_t>(sp.capacity);
    out.free_bytes = sp.free == unknown ? 0 : static_cast<std::uint64_t>(sp.free);
    out.available_bytes = static_cast<std::uint64_t>(sp.available);
    return out;
}

WriteProbeResult probe_directory_writable(const stdfs::path& dir) {
    WriteProbeResult res;
    if (dir.empty()) {
        res.error_code = Errc::invalid_argument;
        res.detail = "directory path is empty";
        return res;
    }
    const stdfs::path existing = nearest_existing_dir(dir);
    if (existing.empty()) {
        res.error_code = Errc::not_found;
        res.detail = "no existing ancestor directory for " + to_utf8(dir);
        return res;
    }
    if (is_volume_read_only(existing)) {
        res.read_only_filesystem = true;
        res.error_code = Errc::permission_denied;
        res.detail = "filesystem is mounted read-only: " + to_utf8(existing);
        return res;
    }
    std::array<std::uint8_t, 6> nonce{};
    crypto::random_bytes(nonce);
    const stdfs::path probe = existing / from_utf8(std::format(".distributor.{}.preflight.tmp", crypto::hex(nonce)));
    auto opened = File::open(probe, File::Mode::write_new);
    if (!opened) {
        res.error_code = opened.error().code;
        res.detail = opened.error().describe();
#if defined(_WIN32)
        if (opened.error().native == ERROR_WRITE_PROTECT) {
            res.read_only_filesystem = true;
            res.error_code = Errc::permission_denied;
        } else if (opened.error().native == ERROR_ACCESS_DENIED) {
            res.error_code = Errc::permission_denied;
        }
#else
        if (opened.error().native == EROFS) {
            res.read_only_filesystem = true;
            res.error_code = Errc::permission_denied;
        }
#endif
        return res;
    }
    (void)opened->close();
    std::error_code ec;
    stdfs::remove(probe, ec);
    res.writable = true;
    return res;
}

bool same_filesystem(const stdfs::path& a, const stdfs::path& b) noexcept {
    if (a.empty() || b.empty()) return false;
    const stdfs::path ea = nearest_existing_dir(a);
    const stdfs::path eb = nearest_existing_dir(b);
    if (ea.empty() || eb.empty()) return false;
#if defined(_WIN32)
    wchar_t va[MAX_PATH]{};
    wchar_t vb[MAX_PATH]{};
    if (!::GetVolumePathNameW(ea.c_str(), va, MAX_PATH) || !::GetVolumePathNameW(eb.c_str(), vb, MAX_PATH)) {
        return false;
    }
    return ::_wcsicmp(va, vb) == 0;
#else
    struct stat sa{};
    struct stat sb{};
    if (::stat(ea.c_str(), &sa) != 0 || ::stat(eb.c_str(), &sb) != 0) return false;
    return sa.st_dev == sb.st_dev;
#endif
}

}  // namespace distributor::fs
