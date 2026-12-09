// SPDX-License-Identifier: MIT
// Strict POSIX pax/ustar writer and reader.
//
// The reader accepts only what the writer emits: regular files, directories
// and symbolic links, with optional per-entry pax records (path, linkpath,
// size). Hard links, devices, FIFOs, GNU extensions and global pax headers
// are rejected so a crafted archive cannot smuggle unexpected node types.
#pragma once

#include "package/Streams.hpp"

#include <cstdint>
#include <string>

namespace distributor::package::tar {

enum class EntryType : std::uint8_t { file, directory, symlink };

struct Entry {
    std::string path;  // relative, '/'-separated, no trailing slash
    EntryType type = EntryType::file;
    std::uint32_t mode = 0644;
    std::uint64_t size = 0;
    std::string link_target;
};

class Writer {
public:
    // mtime is applied to every entry so identical inputs produce identical
    // archives (reproducible packages).
    Writer(Sink& sink, std::int64_t mtime) : sink_(sink), mtime_(mtime) {}

    [[nodiscard]] Result<> begin_entry(const Entry& entry);
    [[nodiscard]] Result<> write_data(std::span<const std::byte> data);
    [[nodiscard]] Result<> end_entry();
    [[nodiscard]] Result<> finish();  // two zero blocks + flush

private:
    Result<> write_header(const Entry& entry, char typeflag, std::string_view name, std::uint64_t size);
    Result<> pad(std::uint64_t size);

    Sink& sink_;
    std::int64_t mtime_;
    std::uint64_t remaining_ = 0;
    std::uint64_t current_size_ = 0;
    bool in_entry_ = false;
};

struct ReaderLimits {
    std::size_t max_path_bytes = 4096;
    std::size_t max_pax_bytes = 64 * 1024;
};

class Reader {
public:
    explicit Reader(Source& source, ReaderLimits limits = {}) : source_(source), limits_(limits) {}

    // Returns false at the end-of-archive marker.
    [[nodiscard]] Result<bool> next(Entry& entry);
    // Reads data of the current entry; returns 0 when the entry is exhausted.
    [[nodiscard]] Result<std::size_t> read_data(std::span<std::byte> out);
    [[nodiscard]] Result<> skip_data();

private:
    Result<> skip_padding();

    Source& source_;
    ReaderLimits limits_;
    std::uint64_t remaining_ = 0;
    std::uint64_t padding_ = 0;
    bool ended_ = false;
};

}  // namespace distributor::package::tar
