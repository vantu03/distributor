// SPDX-License-Identifier: MIT
#include "platform/macos/DsStore.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <format>
#include <utility>
#include <variant>

namespace distributor::platform::macos {

namespace {

void push_u8(std::vector<std::byte>& out, std::uint8_t v) { out.push_back(static_cast<std::byte>(v)); }

void push_u16be(std::vector<std::byte>& out, std::uint16_t v) {
    push_u8(out, static_cast<std::uint8_t>((v >> 8) & 0xFF));
    push_u8(out, static_cast<std::uint8_t>(v & 0xFF));
}

void push_u32be(std::vector<std::byte>& out, std::uint32_t v) {
    push_u8(out, static_cast<std::uint8_t>((v >> 24) & 0xFF));
    push_u8(out, static_cast<std::uint8_t>((v >> 16) & 0xFF));
    push_u8(out, static_cast<std::uint8_t>((v >> 8) & 0xFF));
    push_u8(out, static_cast<std::uint8_t>(v & 0xFF));
}

void push_u64be(std::vector<std::byte>& out, std::uint64_t v) {
    push_u32be(out, static_cast<std::uint32_t>((v >> 32) & 0xFFFFFFFFu));
    push_u32be(out, static_cast<std::uint32_t>(v & 0xFFFFFFFFu));
}

void push_bytes(std::vector<std::byte>& out, std::string_view s) {
    for (const char c : s) push_u8(out, static_cast<std::uint8_t>(c));
}

void push_bytes(std::vector<std::byte>& out, const std::vector<std::byte>& src) {
    out.insert(out.end(), src.begin(), src.end());
}

void write_u32be_at(std::vector<std::byte>& buf, std::size_t off, std::uint32_t v) {
    buf[off + 0] = static_cast<std::byte>((v >> 24) & 0xFF);
    buf[off + 1] = static_cast<std::byte>((v >> 16) & 0xFF);
    buf[off + 2] = static_cast<std::byte>((v >> 8) & 0xFF);
    buf[off + 3] = static_cast<std::byte>(v & 0xFF);
}

// Minimal UTF-8 -> UTF-16 code units (BMP + surrogate pairs for supplementary plane).
std::vector<std::uint16_t> utf8_to_utf16(std::string_view s) {
    std::vector<std::uint16_t> out;
    out.reserve(s.size());
    std::size_t i = 0;
    while (i < s.size()) {
        const auto c0 = static_cast<std::uint8_t>(s[i]);
        std::uint32_t cp = 0;
        if (c0 < 0x80) {
            cp = c0;
            i += 1;
        } else if ((c0 & 0xE0) == 0xC0 && i + 1 < s.size()) {
            cp = ((c0 & 0x1Fu) << 6) | (static_cast<std::uint8_t>(s[i + 1]) & 0x3Fu);
            i += 2;
        } else if ((c0 & 0xF0) == 0xE0 && i + 2 < s.size()) {
            cp = ((c0 & 0x0Fu) << 12) | ((static_cast<std::uint8_t>(s[i + 1]) & 0x3Fu) << 6) |
                 (static_cast<std::uint8_t>(s[i + 2]) & 0x3Fu);
            i += 3;
        } else if ((c0 & 0xF8) == 0xF0 && i + 3 < s.size()) {
            cp = ((c0 & 0x07u) << 18) | ((static_cast<std::uint8_t>(s[i + 1]) & 0x3Fu) << 12) |
                 ((static_cast<std::uint8_t>(s[i + 2]) & 0x3Fu) << 6) |
                 (static_cast<std::uint8_t>(s[i + 3]) & 0x3Fu);
            i += 4;
        } else {
            cp = 0xFFFD;
            i += 1;
        }
        if (cp <= 0xFFFFu) {
            out.push_back(static_cast<std::uint16_t>(cp));
        } else {
            cp -= 0x10000u;
            out.push_back(static_cast<std::uint16_t>(0xD800u + (cp >> 10)));
            out.push_back(static_cast<std::uint16_t>(0xDC00u + (cp & 0x3FFu)));
        }
    }
    return out;
}

std::uint16_t ascii_lower_u16(std::uint16_t c) { return (c >= 'A' && c <= 'Z') ? static_cast<std::uint16_t>(c + 32) : c; }

// Minimal Apple binary plist (`bplist00`) encoder for flat dictionaries whose
// values are bool, int64, double, or ASCII string.
using PlistVal = std::variant<bool, std::int64_t, double, std::string>;

void encode_bplist_count(std::vector<std::byte>& out, std::uint8_t high_nibble, std::size_t count) {
    if (count < 15) {
        push_u8(out, static_cast<std::uint8_t>(high_nibble | static_cast<std::uint8_t>(count)));
    } else if (count < 256) {
        push_u8(out, static_cast<std::uint8_t>(high_nibble | 0x0Fu));
        push_u8(out, 0x10);  // 1-byte integer
        push_u8(out, static_cast<std::uint8_t>(count));
    } else {
        push_u8(out, static_cast<std::uint8_t>(high_nibble | 0x0Fu));
        push_u8(out, 0x11);  // 2-byte big-endian integer
        push_u16be(out, static_cast<std::uint16_t>(count));
    }
}

void encode_bplist_ascii_string(std::vector<std::byte>& out, std::string_view s) {
    encode_bplist_count(out, 0x50, s.size());
    push_bytes(out, s);
}

void encode_bplist_value(std::vector<std::byte>& out, const PlistVal& val) {
    if (const auto* b = std::get_if<bool>(&val)) {
        push_u8(out, *b ? 0x09 : 0x08);
    } else if (const auto* iv = std::get_if<std::int64_t>(&val)) {
        if (*iv >= 0 && *iv <= 255) {
            push_u8(out, 0x10);
            push_u8(out, static_cast<std::uint8_t>(*iv));
        } else {
            push_u8(out, 0x13);
            push_u64be(out, static_cast<std::uint64_t>(*iv));
        }
    } else if (const auto* dv = std::get_if<double>(&val)) {
        push_u8(out, 0x23);  // 64-bit IEEE-754 float
        push_u64be(out, std::bit_cast<std::uint64_t>(*dv));
    } else if (const auto* sv = std::get_if<std::string>(&val)) {
        encode_bplist_ascii_string(out, *sv);
    }
}

std::vector<std::byte> encode_bplist_dict(const std::vector<std::pair<std::string, PlistVal>>& entries) {
    std::vector<std::byte> out;
    out.reserve(512);
    push_bytes(out, "bplist00");

    const std::size_t n = entries.size();
    std::vector<std::uint16_t> offsets;
    offsets.reserve(1 + 2 * n);

    // Object 0: root dictionary (objectRefSize = 1 since 1 + 2*n < 256).
    offsets.push_back(static_cast<std::uint16_t>(out.size()));
    encode_bplist_count(out, 0xD0, n);
    for (std::size_t i = 0; i < n; ++i) push_u8(out, static_cast<std::uint8_t>(1 + i));
    for (std::size_t i = 0; i < n; ++i) push_u8(out, static_cast<std::uint8_t>(1 + n + i));

    // Objects 1..n: keys.
    for (const auto& [k, _] : entries) {
        offsets.push_back(static_cast<std::uint16_t>(out.size()));
        encode_bplist_ascii_string(out, k);
    }
    // Objects (n+1)..(2n): values.
    for (const auto& [_, v] : entries) {
        offsets.push_back(static_cast<std::uint16_t>(out.size()));
        encode_bplist_value(out, v);
    }

    const std::uint64_t offset_table_off = out.size();
    for (const std::uint16_t off : offsets) push_u16be(out, off);

    // 32-byte bplist00 trailer.
    for (int i = 0; i < 6; ++i) push_u8(out, 0);
    push_u8(out, 2);  // offsetIntSize = 2 bytes
    push_u8(out, 1);  // objectRefSize = 1 byte
    push_u64be(out, offsets.size());
    push_u64be(out, 0);  // topObject = 0
    push_u64be(out, offset_table_off);
    return out;
}

struct DsRecord {
    std::string filename;
    std::array<char, 4> code{};
    std::array<char, 4> dtype{};
    std::vector<std::byte> payload;  // already formatted per dtype (blob includes 4-byte length prefix)
};

DsRecord make_blob_record(std::string filename, std::string_view code, const std::vector<std::byte>& blob) {
    DsRecord r;
    r.filename = std::move(filename);
    std::memcpy(r.code.data(), code.data(), 4);
    std::memcpy(r.dtype.data(), "blob", 4);
    push_u32be(r.payload, static_cast<std::uint32_t>(blob.size()));
    push_bytes(r.payload, blob);
    return r;
}

DsRecord make_long_record(std::string filename, std::string_view code, std::uint32_t value) {
    DsRecord r;
    r.filename = std::move(filename);
    std::memcpy(r.code.data(), code.data(), 4);
    std::memcpy(r.dtype.data(), "long", 4);
    push_u32be(r.payload, value);
    return r;
}

DsRecord make_type_record(std::string filename, std::string_view code, std::string_view fourcc) {
    DsRecord r;
    r.filename = std::move(filename);
    std::memcpy(r.code.data(), code.data(), 4);
    std::memcpy(r.dtype.data(), "type", 4);
    push_bytes(r.payload, fourcc.substr(0, 4));
    return r;
}

std::vector<std::byte> make_iloc_blob(std::uint32_t x, std::uint32_t y) {
    std::vector<std::byte> b;
    b.reserve(16);
    push_u32be(b, x);
    push_u32be(b, y);
    push_u32be(b, 0xFFFFFFFFu);
    push_u32be(b, 0xFFFF0000u);
    return b;
}

bool ds_record_less(const DsRecord& a, const DsRecord& b) {
    const auto ua = utf8_to_utf16(a.filename);
    const auto ub = utf8_to_utf16(b.filename);
    const std::size_t n = std::min(ua.size(), ub.size());
    for (std::size_t i = 0; i < n; ++i) {
        const auto ca = ascii_lower_u16(ua[i]);
        const auto cb = ascii_lower_u16(ub[i]);
        if (ca != cb) return ca < cb;
    }
    if (ua.size() != ub.size()) return ua.size() < ub.size();
    return std::memcmp(a.code.data(), b.code.data(), 4) < 0;
}

}  // namespace

Result<std::vector<std::byte>> build_dmg_ds_store(const DmgFinderLayout& layout) {
    if (layout.app_bundle_name.empty()) {
        return fail(Errc::invalid_argument, "DMG Finder layout requires a non-empty app_bundle_name");
    }

    const std::string bounds = std::format("{{{{{}, {}}}, {{{}, {}}}}}", layout.window_x, layout.window_y,
                                           layout.window_width, layout.window_height);
    const auto bwsp_blob = encode_bplist_dict({
        {"ContainerShowSidebar", false},
        {"ShowPathbar", false},
        {"ShowSidebar", false},
        {"ShowStatusBar", false},
        {"ShowTabView", false},
        {"ShowToolbar", false},
        {"SidebarWidth", std::int64_t{0}},
        {"WindowBounds", bounds},
    });
    const auto icvp_blob = encode_bplist_dict({
        {"arrangeBy", std::string("none")},
        {"backgroundColorBlue", 1.0},
        {"backgroundColorGreen", 1.0},
        {"backgroundColorRed", 1.0},
        {"backgroundType", std::int64_t{0}},
        {"gridOffsetX", 0.0},
        {"gridOffsetY", 0.0},
        {"gridSpacing", 100.0},
        {"iconSize", static_cast<double>(layout.icon_size)},
        {"labelOnBottom", true},
        {"scrollPositionX", 0.0},
        {"scrollPositionY", 0.0},
        {"showIconPreview", true},
        {"showItemInfo", false},
        {"textSize", static_cast<double>(layout.text_size)},
        {"viewOptionsVersion", std::int64_t{1}},
    });

    std::vector<DsRecord> records;
    records.push_back(make_blob_record(".", "bwsp", bwsp_blob));
    records.push_back(make_blob_record(".", "icvp", icvp_blob));
    records.push_back(make_long_record(".", "vSrn", 1));
    records.push_back(make_type_record(".", "vstl", "icnv"));
    records.push_back(make_blob_record(layout.app_bundle_name, "Iloc", make_iloc_blob(layout.app_x, layout.app_y)));
    records.push_back(
        make_blob_record("Applications", "Iloc", make_iloc_blob(layout.applications_x, layout.applications_y)));
    std::ranges::sort(records, ds_record_less);

    // Serialize single B-tree leaf node (page size 4096 bytes).
    std::vector<std::byte> leaf;
    leaf.reserve(4096);
    push_u32be(leaf, 0);  // P = 0 (leaf node)
    push_u32be(leaf, static_cast<std::uint32_t>(records.size()));
    for (const auto& r : records) {
        const auto u16 = utf8_to_utf16(r.filename);
        push_u32be(leaf, static_cast<std::uint32_t>(u16.size()));
        for (const std::uint16_t ch : u16) push_u16be(leaf, ch);
        push_bytes(leaf, std::string_view(r.code.data(), 4));
        push_bytes(leaf, std::string_view(r.dtype.data(), 4));
        push_bytes(leaf, r.payload);
    }
    if (leaf.size() > 4096) {
        return fail(Errc::invalid_argument, "DS_Store leaf node exceeded 4096 bytes");
    }

    // Total file size: 4-byte leading alignment int + 0x2800 buddy space = 10,244 bytes.
    constexpr std::size_t kBase = 4;
    constexpr std::size_t kRootOff = 0x2000;
    constexpr std::size_t kRootSize = 0x0800;
    constexpr std::size_t kDsdbOff = 0x0040;
    constexpr std::size_t kLeafOff = 0x1000;
    std::vector<std::byte> file(kBase + kRootOff + kRootSize, std::byte{0});

    // Leading alignment int (1) + Bud1 header at file offset 4.
    write_u32be_at(file, 0, 1);
    std::memcpy(file.data() + kBase, "Bud1", 4);
    write_u32be_at(file, kBase + 4, static_cast<std::uint32_t>(kRootOff));
    write_u32be_at(file, kBase + 8, static_cast<std::uint32_t>(kRootSize));
    write_u32be_at(file, kBase + 12, static_cast<std::uint32_t>(kRootOff));
    write_u32be_at(file, kBase + 16, static_cast<std::uint32_t>(kLeafOff | 12u));

    // Block 1: DSDB superblock at buddy offset 0x0040 (size 32 = 2^5).
    write_u32be_at(file, kBase + kDsdbOff + 0, 2);  // root_node = block 2
    write_u32be_at(file, kBase + kDsdbOff + 4, 0);  // levels = 0 (leaf only)
    write_u32be_at(file, kBase + kDsdbOff + 8, static_cast<std::uint32_t>(records.size()));
    write_u32be_at(file, kBase + kDsdbOff + 12, 1);     // num_nodes = 1
    write_u32be_at(file, kBase + kDsdbOff + 16, 4096);  // page_size = 4096

    // Block 2: B-tree leaf at buddy offset 0x1000 (size 4096 = 2^12).
    std::memcpy(file.data() + kBase + kLeafOff, leaf.data(), leaf.size());

    // Block 0: Buddy allocator root block at buddy offset 0x2000 (size 2048 = 2^11).
    std::vector<std::byte> root;
    root.reserve(kRootSize);
    push_u32be(root, 3);  // num_offsets = 3
    push_u32be(root, 0);  // unknown = 0
    push_u32be(root, static_cast<std::uint32_t>(kRootOff | 11u));  // block 0: 0x2000, 2^11
    push_u32be(root, static_cast<std::uint32_t>(kDsdbOff | 5u));   // block 1: 0x0040, 2^5
    push_u32be(root, static_cast<std::uint32_t>(kLeafOff | 12u));  // block 2: 0x1000, 2^12
    for (int i = 3; i < 256; ++i) push_u32be(root, 0);

    // Table of contents: 1 entry ("DSDB" -> block 1).
    push_u32be(root, 1);
    push_u8(root, 4);
    push_bytes(root, "DSDB");
    push_u32be(root, 1);

    // 32 buddy free-lists matching the exact allocated layout in [0, 2^31).
    for (unsigned i = 0; i < 32; ++i) {
        if (i == 5) {
            push_u32be(root, 2);
            push_u32be(root, 0x0020u);
            push_u32be(root, 0x0060u);
        } else if (i == 7) {
            push_u32be(root, 1);
            push_u32be(root, 0x0080u);
        } else if (i == 8) {
            push_u32be(root, 1);
            push_u32be(root, 0x0100u);
        } else if (i == 9) {
            push_u32be(root, 1);
            push_u32be(root, 0x0200u);
        } else if (i == 10) {
            push_u32be(root, 1);
            push_u32be(root, 0x0400u);
        } else if (i == 11) {
            push_u32be(root, 2);
            push_u32be(root, 0x0800u);
            push_u32be(root, 0x2800u);
        } else if (i == 12) {
            push_u32be(root, 1);
            push_u32be(root, 0x3000u);
        } else if (i >= 14 && i <= 30) {
            push_u32be(root, 1);
            push_u32be(root, 1u << i);
        } else {
            push_u32be(root, 0);
        }
    }
    std::memcpy(file.data() + kBase + kRootOff, root.data(), root.size());
    return file;
}

}  // namespace distributor::platform::macos
