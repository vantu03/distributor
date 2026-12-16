// SPDX-License-Identifier: MIT
#include "package/Bundle.hpp"

#include "foundation/Fs.hpp"
#include "package/Tar.hpp"

#include <array>
#include <cstring>
#include <format>
#include <set>

namespace distributor::package {

namespace {

constexpr std::array<char, 16> footer_magic = {'D', 'I', 'S', 'T', 'R', 'I', 'B', 'U',
                                               'T', 'O', 'R', '-', 'S', 'F', 'X', '1'};
constexpr std::uint32_t footer_version = 1;

void put_u64(std::byte* p, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<std::byte>((v >> (8 * i)) & 0xff);
}
void put_u32(std::byte* p, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<std::byte>((v >> (8 * i)) & 0xff);
}
std::uint64_t get_u64(const std::byte* p) {
    std::uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | std::to_integer<std::uint64_t>(p[i]);
    return v;
}
std::uint32_t get_u32(const std::byte* p) {
    std::uint32_t v = 0;
    for (int i = 3; i >= 0; --i) v = (v << 8) | std::to_integer<std::uint32_t>(p[i]);
    return v;
}
std::uint16_t get_u16(const std::byte* p) {
    return static_cast<std::uint16_t>(std::to_integer<std::uint16_t>(p[0]) | (std::to_integer<std::uint16_t>(p[1]) << 8));
}

// Footer layout (little endian):
//   0  magic[16]  16 u32 version  20 u32 reserved  24 u64 offset  32 u64 size
//   40 sha256[32] 72 reserved[24]
std::array<std::byte, bundle_footer_size> encode_footer(const BundleLocation& loc) {
    std::array<std::byte, bundle_footer_size> f{};
    std::memcpy(f.data(), footer_magic.data(), footer_magic.size());
    put_u32(f.data() + 16, footer_version);
    put_u64(f.data() + 24, loc.payload_offset);
    put_u64(f.data() + 32, loc.payload_size);
    std::memcpy(f.data() + 40, loc.payload_sha256.data(), 32);
    return f;
}

std::optional<BundleLocation> decode_footer(std::span<const std::byte> f, std::uint64_t footer_pos) {
    if (f.size() != bundle_footer_size || std::memcmp(f.data(), footer_magic.data(), footer_magic.size()) != 0) {
        return std::nullopt;
    }
    if (get_u32(f.data() + 16) != footer_version) return std::nullopt;
    BundleLocation loc;
    loc.payload_offset = get_u64(f.data() + 24);
    loc.payload_size = get_u64(f.data() + 32);
    std::memcpy(loc.payload_sha256.data(), f.data() + 40, 32);
    if (loc.payload_offset > footer_pos || footer_pos - loc.payload_offset != loc.payload_size) return std::nullopt;
    return loc;
}

class RegionSource final : public Source {
public:
    RegionSource(fs::File& file, std::uint64_t size) : file_(file), left_(size) {}
    Result<std::size_t> read(std::span<std::byte> out) override {
        if (left_ == 0) return std::size_t{0};
        const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(out.size(), left_));
        DIST_ASSIGN(const std::size_t n, file_.read(out.first(want)));
        if (n == 0) return fail(Errc::corrupt, "truncated installer payload");
        left_ -= n;
        return n;
    }

private:
    fs::File& file_;
    std::uint64_t left_;
};

}  // namespace

std::optional<std::uint64_t> pe_certificate_table_offset(std::span<const std::byte> head, std::uint64_t file_size) {
    if (head.size() < 0x40 || std::to_integer<char>(head[0]) != 'M' || std::to_integer<char>(head[1]) != 'Z') {
        return std::nullopt;
    }
    const std::size_t pe = static_cast<std::size_t>(get_u32(head.data() + 0x3c));
    if (pe > head.size() || head.size() - pe < 26 || std::memcmp(head.data() + pe, "PE\0\0", 4) != 0) {
        return std::nullopt;
    }
    const std::size_t opt = pe + 24;
    const std::uint16_t magic = get_u16(head.data() + opt);
    std::size_t dir_offset = 0;
    if (magic == 0x10b) dir_offset = 96;        // PE32
    else if (magic == 0x20b) dir_offset = 112;  // PE32+
    else return std::nullopt;
    const std::size_t security_rel = dir_offset + 4 * 8;  // IMAGE_DIRECTORY_ENTRY_SECURITY
    if (head.size() - opt < security_rel + 8) return std::nullopt;
    const std::size_t security = opt + security_rel;
    const std::uint32_t offset = get_u32(head.data() + security);  // file offset, not RVA
    const std::uint32_t size = get_u32(head.data() + security + 4);
    if (offset == 0 || size == 0 || static_cast<std::uint64_t>(offset) + size > file_size) return std::nullopt;
    return offset;
}

Result<BundleLocation> create_bundle(const std::filesystem::path& stub, const std::vector<BundleFile>& files,
                                     const std::filesystem::path& output) {
    std::set<std::string> names;
    for (const auto& f : files) {
        if (f.name.empty() || f.name.find_first_of("/\\") != std::string::npos || f.name == "." || f.name == ".." ||
            !names.insert(f.name).second) {
            return fail(Errc::invalid_argument, "invalid bundle file name: " + f.name);
        }
    }
    const std::filesystem::path tmp = fs::temp_sibling(output, "partial");
    auto built = [&]() -> Result<BundleLocation> {
        DIST_ASSIGN(fs::File out, fs::File::open(tmp, fs::File::Mode::write_new, true));
        std::vector<std::byte> buffer(1u << 20);
        BundleLocation loc;
        {
            DIST_ASSIGN(fs::File in, fs::File::open(stub, fs::File::Mode::read));
            for (;;) {
                DIST_ASSIGN(const std::size_t n, in.read(buffer));
                if (n == 0) break;
                DIST_TRY(out.write_all(std::span(buffer).first(n)));
                loc.payload_offset += n;
            }
        }
        FileSink sink(out);
        HashingSink hashed(sink);
        tar::Writer tw(hashed, 0);
        for (const auto& f : files) {
            DIST_ASSIGN(fs::File in, fs::File::open(f.source, fs::File::Mode::read));
            DIST_ASSIGN(const std::uint64_t size, in.size());
            DIST_TRY(tw.begin_entry({f.name, tar::EntryType::file, f.executable ? 0755u : 0644u, size, {}}));
            for (;;) {
                DIST_ASSIGN(const std::size_t n, in.read(buffer));
                if (n == 0) break;
                DIST_TRY(tw.write_data(std::span(buffer).first(n)));
            }
            DIST_TRY(tw.end_entry());
        }
        DIST_TRY(tw.finish());
        loc.payload_size = hashed.bytes();
        loc.payload_sha256 = hashed.digest();
        const auto footer = encode_footer(loc);
        DIST_TRY(out.write_all(footer));
        DIST_TRY(out.sync());
        DIST_TRY(out.close());
        return loc;
    }();
    if (!built) {
        std::error_code ignored;
        std::filesystem::remove(tmp, ignored);
        return built;
    }
    DIST_TRY(fs::set_permissions(tmp, 0755));
    DIST_TRY(fs::rename_replace(tmp, output));
    return built;
}

Result<std::optional<BundleLocation>> find_bundle(const std::filesystem::path& executable) {
    DIST_ASSIGN(fs::File file, fs::File::open(executable, fs::File::Mode::read));
    DIST_ASSIGN(const std::uint64_t size, file.size());
    if (size < bundle_footer_size) return std::optional<BundleLocation>{};
    std::vector<std::uint64_t> candidates = {size - bundle_footer_size};
    {
        std::vector<std::byte> head(static_cast<std::size_t>(std::min<std::uint64_t>(size, 4096)));
        DIST_TRY(file.read_exact(head));
        if (auto cert = pe_certificate_table_offset(head, size); cert && *cert >= bundle_footer_size) {
            candidates.push_back(*cert - bundle_footer_size);
        }
    }
    for (const std::uint64_t pos : candidates) {
        std::array<std::byte, bundle_footer_size> footer{};
        DIST_TRY(file.seek(pos));
        DIST_TRY(file.read_exact(footer));
        auto loc = decode_footer(footer, pos);
        if (!loc) continue;
        DIST_TRY(file.seek(loc->payload_offset));
        RegionSource region(file, loc->payload_size);
        crypto::Sha256 h;
        std::vector<std::byte> buffer(1u << 20);
        for (;;) {
            DIST_ASSIGN(const std::size_t n, region.read(buffer));
            if (n == 0) break;
            h.update(std::span(buffer).first(n));
        }
        if (!crypto::equal(h.finish(), loc->payload_sha256)) {
            return fail(Errc::corrupt, "installer payload is corrupt (checksum mismatch); download it again");
        }
        return std::optional<BundleLocation>(*loc);
    }
    return std::optional<BundleLocation>{};
}

Result<std::vector<std::string>> extract_bundle(const std::filesystem::path& executable, const BundleLocation& loc,
                                                const std::filesystem::path& destination) {
    DIST_ASSIGN(fs::File file, fs::File::open(executable, fs::File::Mode::read));
    DIST_TRY(file.seek(loc.payload_offset));
    RegionSource region(file, loc.payload_size);
    tar::Reader reader(region);
    DIST_TRY(fs::create_private_directory(destination));
    std::vector<std::string> names;
    std::vector<std::byte> buffer(1u << 20);
    auto extracted = [&]() -> Result<> {
        for (;;) {
            tar::Entry e;
            DIST_ASSIGN(const bool has, reader.next(e));
            if (!has) break;
            if (e.type != tar::EntryType::file || e.path.find_first_of("/\\") != std::string::npos || e.path == "." ||
                e.path == ".." || names.size() > 64) {
                return fail(Errc::unsafe_path, "unexpected installer payload entry: " + e.path);
            }
            DIST_ASSIGN(fs::File out, fs::File::open(destination / fs::from_utf8(e.path), fs::File::Mode::write_new,
                                                     (e.mode & 0111) != 0));
            for (;;) {
                DIST_ASSIGN(const std::size_t n, reader.read_data(buffer));
                if (n == 0) break;
                DIST_TRY(out.write_all(std::span(buffer).first(n)));
            }
            DIST_TRY(out.close());
            if ((e.mode & 0111) != 0) DIST_TRY(fs::set_permissions(destination / fs::from_utf8(e.path), 0755));
            names.push_back(e.path);
        }
        return {};
    }();
    if (!extracted) {
        (void)fs::remove_all(destination);
        return std::unexpected(extracted.error());
    }
    return names;
}

}  // namespace distributor::package
