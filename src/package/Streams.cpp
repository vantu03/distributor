// SPDX-License-Identifier: MIT
#include "package/Streams.hpp"

#include <zstd.h>

#include <format>

namespace distributor::package {

Result<> Source::read_exact(std::span<std::byte> out) {
    while (!out.empty()) {
        DIST_ASSIGN(const std::size_t n, read(out));
        if (n == 0) {
            return fail(Errc::corrupt, "unexpected end of stream");
        }
        out = out.subspan(n);
    }
    return {};
}

namespace {
Result<> zstd_check(std::size_t rc, std::string_view what) {
    if (ZSTD_isError(rc)) {
        return fail(Errc::corrupt, std::format("zstd {}: {}", what, ZSTD_getErrorName(rc)));
    }
    return {};
}
}  // namespace

Result<std::unique_ptr<ZstdCompressSink>> ZstdCompressSink::create(Sink& next, const ZstdOptions& options) {
    std::unique_ptr<ZstdCompressSink> sink(new ZstdCompressSink(next));
    ZSTD_CCtx* cctx = ZSTD_createCCtx();
    if (cctx == nullptr) {
        return fail(Errc::internal, "ZSTD_createCCtx failed");
    }
    sink->cctx_ = cctx;
    DIST_TRY(zstd_check(ZSTD_CCtx_setParameter(cctx, ZSTD_c_compressionLevel, options.level), "level"));
    DIST_TRY(zstd_check(ZSTD_CCtx_setParameter(cctx, ZSTD_c_checksumFlag, 1), "checksum"));
    if (options.long_distance) {
        DIST_TRY(zstd_check(ZSTD_CCtx_setParameter(cctx, ZSTD_c_enableLongDistanceMatching, 1), "ldm"));
        DIST_TRY(zstd_check(ZSTD_CCtx_setParameter(cctx, ZSTD_c_windowLog, zstd_window_log_max), "window"));
    }
    if (options.threads > 0) {
        // Silently single-threaded if the library was built without MT.
        (void)ZSTD_CCtx_setParameter(cctx, ZSTD_c_nbWorkers, options.threads);
    }
    sink->out_.resize(ZSTD_CStreamOutSize());
    return sink;
}

ZstdCompressSink::~ZstdCompressSink() { ZSTD_freeCCtx(static_cast<ZSTD_CCtx*>(cctx_)); }

Result<> ZstdCompressSink::write(std::span<const std::byte> data) {
    ZSTD_inBuffer in{data.data(), data.size(), 0};
    while (in.pos < in.size) {
        ZSTD_outBuffer out{out_.data(), out_.size(), 0};
        DIST_TRY(zstd_check(ZSTD_compressStream2(static_cast<ZSTD_CCtx*>(cctx_), &out, &in, ZSTD_e_continue),
                            "compress"));
        if (out.pos > 0) {
            DIST_TRY(next_.write(std::span(out_).first(out.pos)));
        }
    }
    return {};
}

Result<> ZstdCompressSink::finish() {
    ZSTD_inBuffer in{nullptr, 0, 0};
    for (;;) {
        ZSTD_outBuffer out{out_.data(), out_.size(), 0};
        const std::size_t remaining = ZSTD_compressStream2(static_cast<ZSTD_CCtx*>(cctx_), &out, &in, ZSTD_e_end);
        DIST_TRY(zstd_check(remaining, "finish"));
        if (out.pos > 0) {
            DIST_TRY(next_.write(std::span(out_).first(out.pos)));
        }
        if (remaining == 0) {
            break;
        }
    }
    return next_.finish();
}

Result<std::unique_ptr<ZstdDecompressSource>> ZstdDecompressSource::create(Source& upstream) {
    std::unique_ptr<ZstdDecompressSource> src(new ZstdDecompressSource(upstream));
    ZSTD_DCtx* dctx = ZSTD_createDCtx();
    if (dctx == nullptr) {
        return fail(Errc::internal, "ZSTD_createDCtx failed");
    }
    src->dctx_ = dctx;
    DIST_TRY(zstd_check(ZSTD_DCtx_setParameter(dctx, ZSTD_d_windowLogMax, zstd_window_log_max), "window"));
    src->in_.resize(ZSTD_DStreamInSize());
    return src;
}

ZstdDecompressSource::~ZstdDecompressSource() { ZSTD_freeDCtx(static_cast<ZSTD_DCtx*>(dctx_)); }

Result<std::size_t> ZstdDecompressSource::read(std::span<std::byte> dest) {
    if (dest.empty()) {
        return std::size_t{0};
    }
    for (;;) {
        if (in_pos_ == in_size_ && !upstream_eof_) {
            DIST_ASSIGN(in_size_, upstream_.read(in_));
            in_pos_ = 0;
            if (in_size_ == 0) {
                upstream_eof_ = true;
            }
        }
        ZSTD_inBuffer in{in_.data(), in_size_, in_pos_};
        ZSTD_outBuffer out{dest.data(), dest.size(), 0};
        const std::size_t consumed_before = in.pos;
        const std::size_t rc = ZSTD_decompressStream(static_cast<ZSTD_DCtx*>(dctx_), &out, &in);
        DIST_TRY(zstd_check(rc, "decompress"));
        // A call without input or output says nothing about frame state
        // (it would report the header size of a not-yet-started next frame).
        if (in.pos != consumed_before || out.pos > 0) frame_complete_ = (rc == 0);
        in_pos_ = in.pos;
        if (out.pos > 0) {
            return out.pos;
        }
        if (upstream_eof_ && in_pos_ == in_size_) {
            if (!frame_complete_) {
                return fail(Errc::corrupt, "truncated zstd stream");
            }
            return std::size_t{0};
        }
    }
}

}  // namespace distributor::package
