// SPDX-License-Identifier: MIT
#include "package/Tar.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstring>
#include <format>
#include <optional>

namespace distributor::package::tar {

namespace {

constexpr std::size_t block = 512;

struct Header {
    char name[100];
    char mode[8];
    char uid[8];
    char gid[8];
    char size[12];
    char mtime[12];
    char chksum[8];
    char typeflag;
    char linkname[100];
    char magic[6];
    char version[2];
    char uname[32];
    char gname[32];
    char devmajor[8];
    char devminor[8];
    char prefix[155];
    char pad[12];
};
static_assert(sizeof(Header) == block);

void put_octal(char* field, std::size_t width, std::uint64_t value) {
    // width includes the terminating NUL.
    std::string digits = std::format("{:o}", value);
    if (digits.size() > width - 1) {
        digits.assign(width - 1, '7');  // caller guarantees range via pax records
    }
    std::memset(field, '0', width - 1);
    std::memcpy(field + (width - 1 - digits.size()), digits.data(), digits.size());
    field[width - 1] = '\0';
}

std::uint32_t checksum(const Header& h) {
    const auto* bytes = reinterpret_cast<const unsigned char*>(&h);
    std::uint32_t sum = 0;
    for (std::size_t i = 0; i < block; ++i) {
        const bool in_chksum = i >= offsetof(Header, chksum) && i < offsetof(Header, chksum) + 8;
        sum += in_chksum ? static_cast<unsigned char>(' ') : bytes[i];
    }
    return sum;
}

Result<std::uint64_t> parse_number(const char* field, std::size_t width) {
    const auto* u = reinterpret_cast<const unsigned char*>(field);
    if (u[0] & 0x80) {
        // GNU base-256 encoding for large values.
        if (u[0] != 0x80) return fail(Errc::corrupt, "negative tar number");
        std::uint64_t v = 0;
        for (std::size_t i = 1; i < width; ++i) {
            if (v >> 56) return fail(Errc::corrupt, "tar number overflow");
            v = (v << 8) | u[i];
        }
        return v;
    }
    std::size_t begin = 0;
    while (begin < width && (field[begin] == ' ' || field[begin] == '0')) ++begin;
    std::size_t end = begin;
    while (end < width && field[end] >= '0' && field[end] <= '7') ++end;
    for (std::size_t i = end; i < width; ++i) {
        if (field[i] != '\0' && field[i] != ' ') return fail(Errc::corrupt, "malformed tar number");
    }
    std::uint64_t v = 0;
    if (end > begin) {
        const auto [ptr, ec] = std::from_chars(field + begin, field + end, v, 8);
        if (ec != std::errc{}) return fail(Errc::corrupt, "tar number out of range");
    }
    return v;
}

std::string field_string(const char* field, std::size_t width) {
    return std::string(field, strnlen(field, width));
}

std::string pax_record(std::string_view key, std::string_view value) {
    // "<len> <key>=<value>\n" where <len> counts the whole record.
    const std::size_t body = 1 + key.size() + 1 + value.size() + 1;
    std::size_t len = body + 1;
    while (std::to_string(len).size() + body != len) {
        len = std::to_string(len).size() + body;
    }
    return std::format("{} {}={}\n", len, key, value);
}

bool fits_ustar_name(std::string_view path, std::string& name, std::string& prefix) {
    if (path.size() <= 100) {
        name = path;
        prefix.clear();
        return true;
    }
    // Split at a '/' so that prefix <= 155 and name <= 100.
    for (std::size_t pos = path.find('/'); pos != std::string_view::npos; pos = path.find('/', pos + 1)) {
        if (pos <= 155 && path.size() - pos - 1 <= 100 && path.size() - pos - 1 > 0) {
            prefix = path.substr(0, pos);
            name = path.substr(pos + 1);
            return true;
        }
    }
    return false;
}

bool is_ascii(std::string_view s) {
    return std::ranges::all_of(s, [](char c) { return static_cast<unsigned char>(c) < 0x80; });
}

}  // namespace

// ---------------------------------------------------------------------------
// Writer
// ---------------------------------------------------------------------------

Result<> Writer::write_header(const Entry& entry, char typeflag, std::string_view name, std::uint64_t size) {
    Header h{};
    std::string ustar_name;
    std::string prefix;
    if (!fits_ustar_name(name, ustar_name, prefix)) {
        ustar_name = name.substr(0, 100);
    }
    std::memcpy(h.name, ustar_name.data(), std::min<std::size_t>(ustar_name.size(), 100));
    std::memcpy(h.prefix, prefix.data(), std::min<std::size_t>(prefix.size(), 155));
    put_octal(h.mode, 8, entry.mode & 07777);
    put_octal(h.uid, 8, 0);
    put_octal(h.gid, 8, 0);
    put_octal(h.size, 12, size);
    put_octal(h.mtime, 12, static_cast<std::uint64_t>(std::max<std::int64_t>(mtime_, 0)));
    h.typeflag = typeflag;
    if (typeflag == '2') {
        std::memcpy(h.linkname, entry.link_target.data(), std::min<std::size_t>(entry.link_target.size(), 100));
    }
    std::memcpy(h.magic, "ustar", 6);
    std::memcpy(h.version, "00", 2);
    put_octal(h.chksum, 7, checksum(h));
    h.chksum[7] = ' ';
    return sink_.write(std::as_bytes(std::span(&h, 1)));
}

Result<> Writer::pad(std::uint64_t size) {
    static constexpr std::array<std::byte, block> zeros{};
    const std::size_t rem = static_cast<std::size_t>(size % block);
    if (rem != 0) {
        return sink_.write(std::span(zeros).first(block - rem));
    }
    return {};
}

Result<> Writer::begin_entry(const Entry& entry) {
    if (in_entry_) return fail(Errc::internal, "tar entry still open");
    if (entry.path.empty() || entry.path.find('\0') != std::string::npos) {
        return fail(Errc::invalid_argument, "invalid tar path");
    }
    std::string path = entry.path;
    if (entry.type == EntryType::directory) path += '/';
    const std::uint64_t size = entry.type == EntryType::file ? entry.size : 0;

    std::string ustar_name;
    std::string prefix;
    std::string pax;
    if (!is_ascii(path) || !fits_ustar_name(path, ustar_name, prefix)) pax += pax_record("path", path);
    if (entry.type == EntryType::symlink && (entry.link_target.size() > 100 || !is_ascii(entry.link_target))) {
        pax += pax_record("linkpath", entry.link_target);
    }
    if (size > 077777777777ULL) pax += pax_record("size", std::to_string(size));
    if (!pax.empty()) {
        Entry pax_entry;
        pax_entry.mode = 0644;
        DIST_TRY(write_header(pax_entry, 'x', "PaxHeaders/entry", pax.size()));
        DIST_TRY(sink_.write(std::as_bytes(std::span(pax))));
        DIST_TRY(pad(pax.size()));
    }
    const char typeflag = entry.type == EntryType::file ? '0' : entry.type == EntryType::directory ? '5' : '2';
    DIST_TRY(write_header(entry, typeflag, path, size));
    remaining_ = size;
    current_size_ = size;
    in_entry_ = true;
    return {};
}

Result<> Writer::write_data(std::span<const std::byte> data) {
    if (!in_entry_ || data.size() > remaining_) {
        return fail(Errc::internal, "tar entry data exceeds declared size");
    }
    remaining_ -= data.size();
    return sink_.write(data);
}

Result<> Writer::end_entry() {
    if (!in_entry_ || remaining_ != 0) {
        return fail(Errc::internal, "tar entry data shorter than declared size");
    }
    in_entry_ = false;
    return pad(current_size_);
}

Result<> Writer::finish() {
    if (in_entry_) return fail(Errc::internal, "tar entry still open");
    static constexpr std::array<std::byte, block * 2> zeros{};
    DIST_TRY(sink_.write(zeros));
    return sink_.finish();
}

// ---------------------------------------------------------------------------
// Reader
// ---------------------------------------------------------------------------

Result<> Reader::skip_padding() {
    std::array<std::byte, block> scratch{};
    if (padding_ > 0) {
        DIST_TRY(source_.read_exact(std::span(scratch).first(static_cast<std::size_t>(padding_))));
        padding_ = 0;
    }
    return {};
}

Result<> Reader::skip_data() {
    std::array<std::byte, 16 * 1024> scratch{};
    while (remaining_ > 0) {
        DIST_ASSIGN(const std::size_t n, read_data(scratch));
        if (n == 0) break;
    }
    return skip_padding();
}

Result<std::size_t> Reader::read_data(std::span<std::byte> out) {
    if (remaining_ == 0) return std::size_t{0};
    const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(out.size(), remaining_));
    DIST_ASSIGN(const std::size_t n, source_.read(out.first(want)));
    if (n == 0) return fail(Errc::corrupt, "truncated tar entry data");
    remaining_ -= n;
    return n;
}

Result<bool> Reader::next(Entry& entry) {
    if (ended_) return false;
    DIST_TRY(skip_data());

    std::string pax_path;
    std::string pax_link;
    std::optional<std::uint64_t> pax_size;
    bool have_pax = false;

    for (;;) {
        Header h{};
        DIST_TRY(source_.read_exact(std::as_writable_bytes(std::span(&h, 1))));
        const auto* raw = reinterpret_cast<const unsigned char*>(&h);
        if (std::all_of(raw, raw + block, [](unsigned char c) { return c == 0; })) {
            Header second{};
            DIST_TRY(source_.read_exact(std::as_writable_bytes(std::span(&second, 1))));
            const auto* r2 = reinterpret_cast<const unsigned char*>(&second);
            if (!std::all_of(r2, r2 + block, [](unsigned char c) { return c == 0; })) {
                return fail(Errc::corrupt, "malformed tar end-of-archive marker");
            }
            if (have_pax) return fail(Errc::corrupt, "dangling pax header");
            ended_ = true;
            return false;
        }
        DIST_ASSIGN(const std::uint64_t stored_sum, parse_number(h.chksum, 8));
        if (stored_sum != checksum(h)) return fail(Errc::corrupt, "tar header checksum mismatch");
        if (std::memcmp(h.magic, "ustar", 5) != 0) return fail(Errc::corrupt, "not a ustar/pax archive");
        DIST_ASSIGN(std::uint64_t size, parse_number(h.size, 12));

        if (h.typeflag == 'x') {
            if (have_pax) return fail(Errc::corrupt, "consecutive pax headers");
            if (size > limits_.max_pax_bytes) return fail(Errc::limit_exceeded, "pax header too large");
            std::string records(static_cast<std::size_t>(size), '\0');
            DIST_TRY(source_.read_exact(std::as_writable_bytes(std::span(records))));
            padding_ = (block - size % block) % block;
            DIST_TRY(skip_padding());
            std::string_view rest = records;
            while (!rest.empty()) {
                const auto space = rest.find(' ');
                if (space == std::string_view::npos) return fail(Errc::corrupt, "malformed pax record");
                std::size_t len = 0;
                const auto [p, ec] = std::from_chars(rest.data(), rest.data() + space, len);
                if (ec != std::errc{} || p != rest.data() + space || len <= space + 1 || len > rest.size() ||
                    rest[len - 1] != '\n') {
                    return fail(Errc::corrupt, "malformed pax record length");
                }
                const std::string_view kv = rest.substr(space + 1, len - space - 2);
                const auto eq = kv.find('=');
                if (eq == std::string_view::npos) return fail(Errc::corrupt, "malformed pax record");
                const std::string_view key = kv.substr(0, eq);
                const std::string_view value = kv.substr(eq + 1);
                if (key == "path") {
                    pax_path = value;
                } else if (key == "linkpath") {
                    pax_link = value;
                } else if (key == "size") {
                    std::uint64_t v = 0;
                    const auto [q, ec2] = std::from_chars(value.data(), value.data() + value.size(), v);
                    if (ec2 != std::errc{} || q != value.data() + value.size()) {
                        return fail(Errc::corrupt, "malformed pax size");
                    }
                    pax_size = v;
                } else if (key == "mtime" || key == "atime" || key == "ctime" || key == "uid" || key == "gid" ||
                           key == "uname" || key == "gname" || key.starts_with("SCHILY.") || key.starts_with("LIBARCHIVE.")) {
                    // Ownership and timestamps are never applied.
                } else {
                    return fail(Errc::unsupported, "unsupported pax record '" + std::string(key) + "'");
                }
                rest.remove_prefix(len);
            }
            have_pax = true;
            continue;
        }

        Entry e;
        switch (h.typeflag) {
            case '0':
            case '\0': e.type = EntryType::file; break;
            case '5': e.type = EntryType::directory; break;
            case '2': e.type = EntryType::symlink; break;
            case '1': return fail(Errc::unsafe_path, "hard links are not permitted in packages");
            default:
                return fail(Errc::unsupported, std::format("unsupported tar entry type '{}'", h.typeflag));
        }
        if (!pax_path.empty()) {
            e.path = std::move(pax_path);
        } else {
            const std::string name = field_string(h.name, 100);
            const std::string prefix = field_string(h.prefix, 155);
            e.path = prefix.empty() ? name : prefix + "/" + name;
        }
        if (e.type == EntryType::directory) {
            while (e.path.size() > 1 && e.path.back() == '/') e.path.pop_back();
        }
        if (e.path.size() > limits_.max_path_bytes) return fail(Errc::limit_exceeded, "tar path too long");
        if (e.path.find('\0') != std::string::npos) return fail(Errc::unsafe_path, "NUL in tar path");
        DIST_ASSIGN(const std::uint64_t mode, parse_number(h.mode, 8));
        e.mode = static_cast<std::uint32_t>(mode & 07777);
        if (pax_size) size = *pax_size;
        if (e.type == EntryType::symlink) {
            e.link_target = pax_link.empty() ? field_string(h.linkname, 100) : pax_link;
            if (size != 0) return fail(Errc::corrupt, "symlink with data");
        }
        if (e.type == EntryType::directory && size != 0) return fail(Errc::corrupt, "directory with data");
        e.size = size;
        remaining_ = size;
        padding_ = (block - size % block) % block;
        entry = std::move(e);
        return true;
    }
}

}  // namespace distributor::package::tar
