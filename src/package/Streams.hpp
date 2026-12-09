// SPDX-License-Identifier: MIT
// Streaming byte pipes: files, hashing and Zstandard (de)compression.
// Nothing in the package layer holds a whole package in memory.
#pragma once

#include "foundation/Crypto.hpp"
#include "foundation/Error.hpp"
#include "foundation/Fs.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace distributor::package {

class Sink {
public:
    virtual ~Sink() = default;
    [[nodiscard]] virtual Result<> write(std::span<const std::byte> data) = 0;
    // Flushes buffered data downstream (does not close the final file).
    [[nodiscard]] virtual Result<> finish() = 0;
};

class Source {
public:
    virtual ~Source() = default;
    // Returns 0 only at end of stream.
    [[nodiscard]] virtual Result<std::size_t> read(std::span<std::byte> out) = 0;
    [[nodiscard]] Result<> read_exact(std::span<std::byte> out);
};

class FileSink final : public Sink {
public:
    explicit FileSink(fs::File& file) : file_(file) {}
    Result<> write(std::span<const std::byte> data) override { return file_.write_all(data); }
    Result<> finish() override { return {}; }

private:
    fs::File& file_;
};

class FileSource final : public Source {
public:
    explicit FileSource(fs::File& file) : file_(file) {}
    Result<std::size_t> read(std::span<std::byte> out) override { return file_.read(out); }

private:
    fs::File& file_;
};

// Counts and hashes everything that passes through to the next sink.
class HashingSink final : public Sink {
public:
    explicit HashingSink(Sink& next) : next_(next) {}
    Result<> write(std::span<const std::byte> data) override {
        hash_.update(data);
        bytes_ += data.size();
        return next_.write(data);
    }
    Result<> finish() override { return next_.finish(); }
    [[nodiscard]] crypto::Sha256Digest digest() { return hash_.finish(); }
    [[nodiscard]] std::uint64_t bytes() const noexcept { return bytes_; }

private:
    Sink& next_;
    crypto::Sha256 hash_;
    std::uint64_t bytes_ = 0;
};

struct ZstdOptions {
    int level = 19;
    int threads = 0;            // 0 = single-threaded; >0 uses zstd workers
    bool long_distance = true;  // long-distance matching, window 2^27
};

class ZstdCompressSink final : public Sink {
public:
    static Result<std::unique_ptr<ZstdCompressSink>> create(Sink& next, const ZstdOptions& options);
    ~ZstdCompressSink() override;
    Result<> write(std::span<const std::byte> data) override;
    Result<> finish() override;

private:
    explicit ZstdCompressSink(Sink& next) : next_(next) {}
    Sink& next_;
    void* cctx_ = nullptr;
    std::vector<std::byte> out_;
};

// Decompresses a zstd stream. The window is capped (2^27 bytes) so a hostile
// frame header cannot force a multi-gigabyte allocation.
class ZstdDecompressSource final : public Source {
public:
    static Result<std::unique_ptr<ZstdDecompressSource>> create(Source& upstream);
    ~ZstdDecompressSource() override;
    Result<std::size_t> read(std::span<std::byte> out) override;

private:
    explicit ZstdDecompressSource(Source& upstream) : upstream_(upstream) {}
    Source& upstream_;
    void* dctx_ = nullptr;
    std::vector<std::byte> in_;
    std::size_t in_pos_ = 0;
    std::size_t in_size_ = 0;
    bool upstream_eof_ = false;
    bool frame_complete_ = true;
};

inline constexpr int zstd_window_log_max = 27;

}  // namespace distributor::package
