// SPDX-License-Identifier: MIT
// Clean-room portable ZIP archive writer (DEFLATE via vcpkg zlib + CRC32).
// Produces standard cross-platform .zip archives (Windows, macOS, Linux) with
// zero external zip executables.
#include "package/LinuxPackages.hpp"

#include "foundation/Crypto.hpp"
#include "foundation/Fs.hpp"
#include "package/Package.hpp"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

namespace distributor::package {

namespace stdfs = std::filesystem;

namespace {

void put16(std::vector<std::byte>& b, std::uint16_t v) {
    b.push_back(static_cast<std::byte>(v & 0xffu));
    b.push_back(static_cast<std::byte>((v >> 8) & 0xffu));
}

void put32(std::vector<std::byte>& b, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<std::byte>((v >> (8 * i)) & 0xffu));
}

struct ZipRecord {
    std::string name;
    std::uint32_t crc = 0;
    std::uint32_t comp_size = 0;
    std::uint32_t uncomp_size = 0;
    std::uint16_t method = 0;
    std::uint32_t external_attr = 0;
    std::uint32_t local_offset = 0;
};

struct ZipInput {
    std::string rel;
    bool is_dir = false;
    std::uint32_t mode = 0644;
    stdfs::path source;
};

Result<std::pair<std::vector<std::byte>, std::uint32_t>> deflate_file(const stdfs::path& src, std::uint32_t& raw_size,
                                                                      bool& compressed_ok) {
    DIST_ASSIGN(fs::File in, fs::File::open(src, fs::File::Mode::read));
    DIST_ASSIGN(const std::uint64_t fsize, in.size());
    if (fsize > 0xffffffffULL) return fail(Errc::unsupported, "ZIP32 does not support files >= 4 GiB");
    raw_size = static_cast<std::uint32_t>(fsize);

    std::vector<std::byte> raw(raw_size);
    if (raw_size > 0) DIST_TRY(in.read_exact(raw));
    const std::uint32_t crc = static_cast<std::uint32_t>(
        ::crc32(0L, reinterpret_cast<const Bytef*>(raw.data()), static_cast<uInt>(raw.size())));

    if (raw_size == 0) {
        compressed_ok = false;
        return std::pair{std::vector<std::byte>{}, crc};
    }

    z_stream zs{};
    // Raw deflate (windowBits = -15) as required by ZIP method 8.
    if (::deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
        return fail(Errc::internal, "zlib deflateInit2 failed for ZIP");
    }
    struct End {
        z_stream* s;
        ~End() { ::deflateEnd(s); }
    } guard{&zs};

    std::vector<std::byte> comp(raw.size() + (raw.size() >> 3) + 64);
    zs.next_in = reinterpret_cast<Bytef*>(raw.data());
    zs.avail_in = static_cast<uInt>(raw.size());
    zs.next_out = reinterpret_cast<Bytef*>(comp.data());
    zs.avail_out = static_cast<uInt>(comp.size());
    const int rc = ::deflate(&zs, Z_FINISH);
    if (rc == Z_STREAM_END && zs.total_out < raw.size()) {
        comp.resize(zs.total_out);
        compressed_ok = true;
        return std::pair{std::move(comp), crc};
    }
    compressed_ok = false;
    return std::pair{std::move(raw), crc};
}

}  // namespace

Result<LinuxPackageResult> create_portable_zip(const stdfs::path& input_dir, const stdfs::path& output_file,
                                               std::string_view top_dir, std::string_view os,
                                               const CancelToken& cancel) {
    DIST_TRY(validate_relative_path(top_dir, os));
    std::error_code ec;
    if (!stdfs::is_directory(input_dir, ec)) {
        return fail(Errc::not_found, "input directory not found: " + fs::to_utf8(input_dir));
    }

    std::vector<ZipInput> items;
    for (stdfs::recursive_directory_iterator it(input_dir, stdfs::directory_options::none, ec);
         !ec && it != stdfs::recursive_directory_iterator(); it.increment(ec)) {
        const stdfs::path p = it->path();
        const std::string rel = fs::to_utf8(p.lexically_relative(input_dir));
        DIST_TRY(validate_relative_path(rel, os));
        const auto st = it->symlink_status(ec);
        if (ec) return fail_system(ec, "stat " + rel);
        if (stdfs::is_symlink(st)) {
            it.disable_recursion_pending();
            continue;
        }
        if (stdfs::is_directory(st)) {
            items.push_back({rel, true, 0755, p});
        } else if (stdfs::is_regular_file(st)) {
            DIST_ASSIGN(const auto perms, fs::get_permissions(p));
            items.push_back({rel, false, (perms & 0111) ? 0755u : 0644u, p});
        }
    }
    if (ec) return fail_system(ec, "scan input directory for ZIP");
    std::ranges::sort(items, [](const ZipInput& a, const ZipInput& b) { return a.rel < b.rel; });

    DIST_TRY(fs::create_directories(output_file.parent_path().empty() ? stdfs::path(".") : output_file.parent_path()));
    const stdfs::path tmp = fs::temp_sibling(output_file, "partial");
    struct Clean {
        stdfs::path p;
        ~Clean() {
            std::error_code ignored;
            if (!p.empty()) stdfs::remove(p, ignored);
        }
    } clean{tmp};

    DIST_ASSIGN(fs::File out, fs::File::open(tmp, fs::File::Mode::write_new));
    FileSink file_sink(out);
    HashingSink hashed(file_sink);
    std::uint64_t offset = 0;
    std::vector<ZipRecord> records;

    auto emit_entry = [&](const std::string& name, bool is_dir, std::uint32_t mode, std::span<const std::byte> body,
                          std::uint32_t uncomp_size, std::uint32_t crc, std::uint16_t method) -> Result<> {
        if (offset > 0xffffffffULL) return fail(Errc::unsupported, "ZIP archive exceeds 4 GiB limit");
        ZipRecord rec;
        rec.name = name;
        rec.crc = crc;
        rec.comp_size = static_cast<std::uint32_t>(body.size());
        rec.uncomp_size = uncomp_size;
        rec.method = method;
        rec.external_attr = is_dir ? ((0040755u << 16) | 0x10u) : ((0100000u | mode) << 16);
        rec.local_offset = static_cast<std::uint32_t>(offset);

        std::vector<std::byte> lfh;
        lfh.reserve(30 + name.size());
        put32(lfh, 0x04034b50u);  // Local file header signature
        put16(lfh, 20);           // Version needed (2.0)
        put16(lfh, 0x0800u);      // UTF-8 filename flag
        put16(lfh, method);
        put16(lfh, 0);            // DOS time
        put16(lfh, 0x0021u);      // DOS date (1980-01-01)
        put32(lfh, crc);
        put32(lfh, rec.comp_size);
        put32(lfh, rec.uncomp_size);
        put16(lfh, static_cast<std::uint16_t>(name.size()));
        put16(lfh, 0);            // extra len
        for (char c : name) lfh.push_back(static_cast<std::byte>(c));

        DIST_TRY(hashed.write(lfh));
        if (!body.empty()) DIST_TRY(hashed.write(body));
        offset += lfh.size() + body.size();
        records.push_back(std::move(rec));
        return {};
    };

    DIST_TRY(emit_entry(std::string(top_dir) + "/", true, 0755, {}, 0, 0, 0));
    for (const auto& item : items) {
        DIST_TRY(cancel.check());
        const std::string name = std::string(top_dir) + "/" + item.rel + (item.is_dir ? "/" : "");
        if (item.is_dir) {
            DIST_TRY(emit_entry(name, true, 0755, {}, 0, 0, 0));
        } else {
            std::uint32_t raw_size = 0;
            bool deflated = false;
            DIST_ASSIGN(auto res, deflate_file(item.source, raw_size, deflated));
            DIST_TRY(emit_entry(name, false, item.mode, res.first, raw_size, res.second, deflated ? 8u : 0u));
        }
    }

    const std::uint64_t cd_offset = offset;
    std::uint64_t cd_size = 0;
    for (const auto& rec : records) {
        std::vector<std::byte> cdfh;
        cdfh.reserve(46 + rec.name.size());
        put32(cdfh, 0x02014b50u);  // Central directory file header signature
        put16(cdfh, 0x0314u);      // Version made by: Unix, 2.0
        put16(cdfh, 20);           // Version needed: 2.0
        put16(cdfh, 0x0800u);      // UTF-8 flag
        put16(cdfh, rec.method);
        put16(cdfh, 0);
        put16(cdfh, 0x0021u);
        put32(cdfh, rec.crc);
        put32(cdfh, rec.comp_size);
        put32(cdfh, rec.uncomp_size);
        put16(cdfh, static_cast<std::uint16_t>(rec.name.size()));
        put16(cdfh, 0);
        put16(cdfh, 0);
        put16(cdfh, 0);
        put16(cdfh, 0);
        put32(cdfh, rec.external_attr);
        put32(cdfh, rec.local_offset);
        for (char c : rec.name) cdfh.push_back(static_cast<std::byte>(c));
        DIST_TRY(hashed.write(cdfh));
        cd_size += cdfh.size();
    }

    std::vector<std::byte> eocd;
    eocd.reserve(22);
    put32(eocd, 0x06054b50u);  // End of central directory signature
    put16(eocd, 0);
    put16(eocd, 0);
    put16(eocd, static_cast<std::uint16_t>(records.size()));
    put16(eocd, static_cast<std::uint16_t>(records.size()));
    put32(eocd, static_cast<std::uint32_t>(cd_size));
    put32(eocd, static_cast<std::uint32_t>(cd_offset));
    put16(eocd, 0);
    DIST_TRY(hashed.write(eocd));
    DIST_TRY(hashed.finish());
    DIST_TRY(out.sync());
    DIST_TRY(out.close());
    DIST_TRY(fs::rename_replace(tmp, output_file));
    clean.p.clear();
    return LinuxPackageResult{output_file, hashed.bytes(), crypto::hex(hashed.digest())};
}

}  // namespace distributor::package
