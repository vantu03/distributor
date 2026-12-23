// SPDX-License-Identifier: MIT
// Filesystem primitives with explicit durability semantics.
#pragma once

#include "foundation/Error.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace distributor::fs {

namespace stdfs = std::filesystem;

// UTF-8 <-> native path conversion. All Distributor metadata stores paths as
// UTF-8 with '/' separators; this is the only place they become native.
[[nodiscard]] stdfs::path from_utf8(std::string_view utf8);
[[nodiscard]] std::string to_utf8(const stdfs::path& path);

// Reads a whole small file (metadata, configuration). Fails with
// limit_exceeded instead of allocating more than max_bytes.
[[nodiscard]] Result<std::string> read_file(const stdfs::path& path,
                                            std::size_t max_bytes = 16u << 20);

// Durable replace: writes a sibling temporary file, flushes it to stable
// storage, atomically renames it over `path` and flushes the directory entry.
// Readers observe either the old or the new content, never a torn file.
[[nodiscard]] Result<> write_file_atomic(const stdfs::path& path, std::string_view content,
                                         bool executable = false);

// Atomic rename within one filesystem (replace existing file).
[[nodiscard]] Result<> rename_replace(const stdfs::path& from, const stdfs::path& to);
// Flushes directory metadata (no-op on Windows where rename is write-through).
[[nodiscard]] Result<> sync_directory(const stdfs::path& dir);

[[nodiscard]] Result<> create_directories(const stdfs::path& dir);
// Creates a directory that must not exist yet, owner-only permissions on POSIX.
[[nodiscard]] Result<> create_private_directory(const stdfs::path& dir);
// Removes a tree without following symbolic links. Missing paths succeed.
[[nodiscard]] Result<> remove_all(const stdfs::path& path);
[[nodiscard]] Result<bool> exists(const stdfs::path& path);
[[nodiscard]] Result<> copy_file(const stdfs::path& from, const stdfs::path& to, bool executable);
[[nodiscard]] Result<std::uint64_t> directory_size(const stdfs::path& dir);

// Unique sibling name for temporary files (".<name>.<random>.tmp").
[[nodiscard]] stdfs::path temp_sibling(const stdfs::path& path, std::string_view tag = "tmp");

// RAII binary file handle. Unbuffered, 64-bit offsets, close-on-exec.
class File {
public:
    enum class Mode { read, write_new, write_truncate, read_write, append };

    File() = default;
    ~File();
    File(File&& other) noexcept;
    File& operator=(File&& other) noexcept;
    File(const File&) = delete;
    File& operator=(const File&) = delete;

    // write_new fails if the file exists and never follows a final symlink.
    [[nodiscard]] static Result<File> open(const stdfs::path& path, Mode mode,
                                           bool executable = false);

    [[nodiscard]] bool is_open() const noexcept;
#if defined(_WIN32)
    [[nodiscard]] void* native_handle() const noexcept { return handle_; }
#else
    [[nodiscard]] int native_handle() const noexcept { return fd_; }
#endif
    // Returns bytes read; 0 at end of file.
    [[nodiscard]] Result<std::size_t> read(std::span<std::byte> buffer);
    [[nodiscard]] Result<> read_exact(std::span<std::byte> buffer);
    [[nodiscard]] Result<> write_all(std::span<const std::byte> data);
    [[nodiscard]] Result<> seek(std::uint64_t offset);
    [[nodiscard]] Result<std::uint64_t> size() const;
    [[nodiscard]] Result<> truncate(std::uint64_t size);
    [[nodiscard]] Result<> sync();
    Result<> close();

private:
#if defined(_WIN32)
    void* handle_ = nullptr;
#else
    int fd_ = -1;
#endif
};

// Advisory exclusive lock on a lock file (flock / LockFileEx). The lock is
// released when the object is destroyed or the process dies, so a crashed
// updater never leaves a stale lock behind.
class FileLock {
public:
    FileLock() = default;
    FileLock(FileLock&&) noexcept = default;
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;
    FileLock& operator=(FileLock&&) noexcept = default;
    ~FileLock() = default;

    // try_lock: returns Errc::busy when another process holds the lock.
    [[nodiscard]] static Result<FileLock> try_acquire(const stdfs::path& lock_path);
    [[nodiscard]] static Result<FileLock> acquire(const stdfs::path& lock_path);

    [[nodiscard]] bool held() const noexcept { return file_.is_open(); }

private:
    File file_;
};

// Executable bit helpers (no-op on Windows).
[[nodiscard]] Result<> set_permissions(const stdfs::path& path, std::uint32_t mode);
[[nodiscard]] Result<std::uint32_t> get_permissions(const stdfs::path& path);

struct DiskSpaceInfo {
    std::uint64_t capacity_bytes = 0;
    std::uint64_t free_bytes = 0;
    std::uint64_t available_bytes = 0;  // available to current non-privileged user
};

struct WriteProbeResult {
    bool writable = false;
    bool read_only_filesystem = false;
    Errc error_code = Errc::ok;
    std::string detail;
};

// Queries filesystem capacity and available space for `path` (walking up to the
// nearest existing ancestor if `path` has not been created yet).
[[nodiscard]] Result<DiskSpaceInfo> disk_space(const stdfs::path& path);

// Tests whether `dir` (or its nearest existing ancestor if not yet created) is
// writable by the current user by atomically creating and removing a unique
// probe file. Also detects read-only mounts (statvfs ST_RDONLY / Windows
// FILE_READ_ONLY_VOLUME / EROFS / ERROR_WRITE_PROTECT).
[[nodiscard]] WriteProbeResult probe_directory_writable(const stdfs::path& dir);

// Returns true when `a` and `b` (or their nearest existing ancestors) reside on
// the same mounted filesystem / volume.
[[nodiscard]] bool same_filesystem(const stdfs::path& a, const stdfs::path& b) noexcept;

}  // namespace distributor::fs
