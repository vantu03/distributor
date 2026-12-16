// SPDX-License-Identifier: MIT
#include "package/PeResources.hpp"

#include "foundation/Fs.hpp"
#include "foundation/Version.hpp"

#include <algorithm>
#include <cstring>
#include <optional>

#if defined(_WIN32)
#include <windows.h>
#include <winver.h>
#endif

namespace distributor::package {

namespace {

void append_u16(std::vector<std::byte>& out, std::uint16_t v) {
    out.push_back(static_cast<std::byte>(v & 0xffu));
    out.push_back(static_cast<std::byte>((v >> 8) & 0xffu));
}

void append_u32(std::vector<std::byte>& out, std::uint32_t v) {
    out.push_back(static_cast<std::byte>(v & 0xffu));
    out.push_back(static_cast<std::byte>((v >> 8) & 0xffu));
    out.push_back(static_cast<std::byte>((v >> 16) & 0xffu));
    out.push_back(static_cast<std::byte>((v >> 24) & 0xffu));
}

void patch_u16(std::vector<std::byte>& out, std::size_t pos, std::uint16_t v) {
    out[pos] = static_cast<std::byte>(v & 0xffu);
    out[pos + 1] = static_cast<std::byte>((v >> 8) & 0xffu);
}

std::uint16_t read_u16(std::span<const std::byte> s, std::size_t pos) {
    return static_cast<std::uint16_t>(std::to_integer<std::uint16_t>(s[pos]) |
                                      (std::to_integer<std::uint16_t>(s[pos + 1]) << 8));
}

std::uint32_t read_u32(std::span<const std::byte> s, std::size_t pos) {
    return static_cast<std::uint32_t>(std::to_integer<std::uint32_t>(s[pos]) |
                                      (std::to_integer<std::uint32_t>(s[pos + 1]) << 8) |
                                      (std::to_integer<std::uint32_t>(s[pos + 2]) << 16) |
                                      (std::to_integer<std::uint32_t>(s[pos + 3]) << 24));
}

void align4(std::vector<std::byte>& out) {
    while ((out.size() & 3u) != 0) out.push_back(std::byte{0});
}

// Decodes UTF-8 into UTF-16LE code units (including trailing NUL).
std::vector<std::uint16_t> utf8_to_utf16_nul(std::string_view s) {
    std::vector<std::uint16_t> out;
    out.reserve(s.size() + 1);
    std::size_t i = 0;
    while (i < s.size()) {
        const auto c = static_cast<unsigned char>(s[i]);
        std::uint32_t cp = 0;
        if (c < 0x80u) {
            cp = c;
            i += 1;
        } else if ((c & 0xe0u) == 0xc0u && i + 1 < s.size()) {
            cp = ((c & 0x1fu) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3fu);
            i += 2;
        } else if ((c & 0xf0u) == 0xe0u && i + 2 < s.size()) {
            cp = ((c & 0x0fu) << 12) | ((static_cast<unsigned char>(s[i + 1]) & 0x3fu) << 6) |
                 (static_cast<unsigned char>(s[i + 2]) & 0x3fu);
            i += 3;
        } else if ((c & 0xf8u) == 0xf0u && i + 3 < s.size()) {
            cp = ((c & 0x07u) << 18) | ((static_cast<unsigned char>(s[i + 1]) & 0x3fu) << 12) |
                 ((static_cast<unsigned char>(s[i + 2]) & 0x3fu) << 6) |
                 (static_cast<unsigned char>(s[i + 3]) & 0x3fu);
            i += 4;
        } else {
            cp = 0xfffdu;
            i += 1;
        }
        if (cp <= 0xffffu) {
            out.push_back(static_cast<std::uint16_t>(cp));
        } else {
            cp -= 0x10000u;
            out.push_back(static_cast<std::uint16_t>(0xd800u | (cp >> 10)));
            out.push_back(static_cast<std::uint16_t>(0xdc00u | (cp & 0x3ffu)));
        }
    }
    out.push_back(0);
    return out;
}

void append_utf16(std::vector<std::byte>& out, const std::vector<std::uint16_t>& units) {
    for (const std::uint16_t u : units) append_u16(out, u);
}

void write_string_entry(std::vector<std::byte>& out, std::string_view key, std::string_view val) {
    align4(out);
    const std::size_t start = out.size();
    const auto wkey = utf8_to_utf16_nul(key);
    const auto wval = utf8_to_utf16_nul(val);
    append_u16(out, 0);  // wLength placeholder
    append_u16(out, static_cast<std::uint16_t>(wval.size()));
    append_u16(out, 1);  // wType = text
    append_utf16(out, wkey);
    align4(out);
    append_utf16(out, wval);
    patch_u16(out, start, static_cast<std::uint16_t>(out.size() - start));
}

void parse_version_quad(std::string_view ver_str, std::uint16_t (&q)[4]) {
    q[0] = q[1] = q[2] = q[3] = 0;
    if (auto v = Version::parse(ver_str)) {
        q[0] = static_cast<std::uint16_t>(std::min<std::uint64_t>(v->major(), 65535u));
        q[1] = static_cast<std::uint16_t>(std::min<std::uint64_t>(v->minor(), 65535u));
        q[2] = static_cast<std::uint16_t>(std::min<std::uint64_t>(v->patch(), 65535u));
        q[3] = 0;
        return;
    }
    std::size_t pos = 0;
    for (int part = 0; part < 4 && pos < ver_str.size(); ++part) {
        std::uint64_t val = 0;
        bool any = false;
        while (pos < ver_str.size() && ver_str[pos] >= '0' && ver_str[pos] <= '9') {
            val = std::min<std::uint64_t>(val * 10u + static_cast<std::uint64_t>(ver_str[pos] - '0'), 65535u);
            ++pos;
            any = true;
        }
        if (any) q[part] = static_cast<std::uint16_t>(val);
        if (pos < ver_str.size() && ver_str[pos] == '.') ++pos;
        else break;
    }
}

}  // namespace

Result<std::vector<std::byte>> build_vs_version_info_blob(const PeResourcePatch& patch) {
    std::uint16_t q[4]{};
    parse_version_quad(patch.file_version, q);

    std::vector<std::byte> out;
    out.reserve(1024);

    // Root VS_VERSIONINFO
    const std::size_t root_start = out.size();
    append_u16(out, 0);   // wLength placeholder
    append_u16(out, 52);  // sizeof(VS_FIXEDFILEINFO)
    append_u16(out, 0);   // wType = binary
    append_utf16(out, utf8_to_utf16_nul("VS_VERSION_INFO"));
    align4(out);

    // VS_FIXEDFILEINFO (52 bytes)
    append_u32(out, 0xFEEF04BDu);                                             // dwSignature
    append_u32(out, 0x00010000u);                                             // dwStrucVersion
    append_u32(out, (static_cast<std::uint32_t>(q[0]) << 16) | q[1]);         // dwFileVersionMS
    append_u32(out, (static_cast<std::uint32_t>(q[2]) << 16) | q[3]);         // dwFileVersionLS
    append_u32(out, (static_cast<std::uint32_t>(q[0]) << 16) | q[1]);         // dwProductVersionMS
    append_u32(out, (static_cast<std::uint32_t>(q[2]) << 16) | q[3]);         // dwProductVersionLS
    append_u32(out, 0x0000003Fu);                                             // dwFileFlagsMask
    append_u32(out, 0x00000000u);                                             // dwFileFlags
    append_u32(out, 0x00040004u);                                             // dwFileOS = VOS_NT_WINDOWS32
    append_u32(out, 0x00000001u);                                             // dwFileType = VFT_APP
    append_u32(out, 0x00000000u);                                             // dwFileSubtype
    append_u32(out, 0x00000000u);                                             // dwFileDateMS
    append_u32(out, 0x00000000u);                                             // dwFileDateLS

    // Child 1: StringFileInfo
    align4(out);
    const std::size_t sfi_start = out.size();
    append_u16(out, 0);
    append_u16(out, 0);
    append_u16(out, 1);
    append_utf16(out, utf8_to_utf16_nul("StringFileInfo"));
    align4(out);

    // Child of StringFileInfo: StringTable ("040904B0" = US English, UTF-16LE)
    const std::size_t st_start = out.size();
    append_u16(out, 0);
    append_u16(out, 0);
    append_u16(out, 1);
    append_utf16(out, utf8_to_utf16_nul("040904B0"));

    const std::string product = patch.product_name.empty() ? "Application" : patch.product_name;
    const std::string company = patch.company_name.empty() ? product : patch.company_name;
    const std::string desc = patch.file_description.empty() ? product : patch.file_description;
    const std::string ver = patch.file_version.empty() ? "1.0.0" : patch.file_version;
    const std::string orig = patch.original_filename.empty() ? (product + ".exe") : patch.original_filename;
    const std::string internal = patch.internal_name.empty() ? product : patch.internal_name;

    write_string_entry(out, "CompanyName", company);
    write_string_entry(out, "FileDescription", desc);
    write_string_entry(out, "FileVersion", ver);
    write_string_entry(out, "InternalName", internal);
    write_string_entry(out, "OriginalFilename", orig);
    write_string_entry(out, "ProductName", product);
    write_string_entry(out, "ProductVersion", ver);

    patch_u16(out, st_start, static_cast<std::uint16_t>(out.size() - st_start));
    patch_u16(out, sfi_start, static_cast<std::uint16_t>(out.size() - sfi_start));

    // Child 2: VarFileInfo
    align4(out);
    const std::size_t vfi_start = out.size();
    append_u16(out, 0);
    append_u16(out, 0);
    append_u16(out, 1);
    append_utf16(out, utf8_to_utf16_nul("VarFileInfo"));
    align4(out);

    const std::size_t var_start = out.size();
    append_u16(out, 0);
    append_u16(out, 4);  // 4 bytes (two WORDs: langid + codepage)
    append_u16(out, 0);  // binary
    append_utf16(out, utf8_to_utf16_nul("Translation"));
    align4(out);
    append_u16(out, 0x0409u);
    append_u16(out, 0x04B0u);
    patch_u16(out, var_start, static_cast<std::uint16_t>(out.size() - var_start));
    patch_u16(out, vfi_start, static_cast<std::uint16_t>(out.size() - vfi_start));

    if (out.size() > 65535u) {
        return fail(Errc::invalid_argument, "VS_VERSIONINFO payload exceeds 64 KiB limit");
    }
    patch_u16(out, root_start, static_cast<std::uint16_t>(out.size() - root_start));
    return out;
}

Result<PeIconBundle> parse_ico_for_pe_resources(std::span<const std::byte> ico) {
    if (ico.size() < 6) return fail(Errc::corrupt, "ICO file too small");
    const std::uint16_t reserved = read_u16(ico, 0);
    const std::uint16_t type = read_u16(ico, 2);
    const std::uint16_t count = read_u16(ico, 4);
    if (reserved != 0 || type != 1 || count == 0 || count > 64) {
        return fail(Errc::corrupt, "invalid ICO header (expected type=1 and 1..64 frames)");
    }
    const std::size_t dir_bytes = 6u + static_cast<std::size_t>(count) * 16u;
    if (ico.size() < dir_bytes) return fail(Errc::corrupt, "truncated ICO directory");

    PeIconBundle bundle;
    bundle.group_icon_resource.reserve(6u + static_cast<std::size_t>(count) * 14u);
    append_u16(bundle.group_icon_resource, 0);      // idReserved
    append_u16(bundle.group_icon_resource, 1);      // idType = RT_ICON
    append_u16(bundle.group_icon_resource, count);  // idCount

    bundle.frames.reserve(count);
    for (std::uint16_t i = 0; i < count; ++i) {
        const std::size_t off = 6u + static_cast<std::size_t>(i) * 16u;
        PeIconFrame f;
        f.width = std::to_integer<std::uint8_t>(ico[off + 0]);
        f.height = std::to_integer<std::uint8_t>(ico[off + 1]);
        f.color_count = std::to_integer<std::uint8_t>(ico[off + 2]);
        f.reserved = std::to_integer<std::uint8_t>(ico[off + 3]);
        f.planes = read_u16(ico, off + 4);
        f.bit_count = read_u16(ico, off + 6);
        const std::uint32_t bytes_in_res = read_u32(ico, off + 8);
        const std::uint32_t image_offset = read_u32(ico, off + 12);
        if (bytes_in_res == 0 || static_cast<std::uint64_t>(image_offset) + bytes_in_res > ico.size()) {
            return fail(Errc::corrupt, "ICO frame offset/size out of bounds");
        }
        f.data.assign(ico.begin() + image_offset, ico.begin() + image_offset + bytes_in_res);

        // GRPICONDIRENTRY (14 bytes)
        bundle.group_icon_resource.push_back(static_cast<std::byte>(f.width));
        bundle.group_icon_resource.push_back(static_cast<std::byte>(f.height));
        bundle.group_icon_resource.push_back(static_cast<std::byte>(f.color_count));
        bundle.group_icon_resource.push_back(static_cast<std::byte>(f.reserved));
        append_u16(bundle.group_icon_resource, f.planes == 0 ? 1u : f.planes);
        append_u16(bundle.group_icon_resource, f.bit_count == 0 ? 32u : f.bit_count);
        append_u32(bundle.group_icon_resource, bytes_in_res);
        append_u16(bundle.group_icon_resource, static_cast<std::uint16_t>(i + 1u));  // nID

        bundle.frames.push_back(std::move(f));
    }
    return bundle;
}

Result<std::optional<PeIconBundle>> extract_pe_icon_bundle(const std::filesystem::path& source_exe) {
#if defined(_WIN32)
    std::error_code ec;
    if (!std::filesystem::is_regular_file(source_exe, ec)) return std::optional<PeIconBundle>{};

    HMODULE mod = ::LoadLibraryExW(source_exe.c_str(), nullptr,
                                   LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (mod == nullptr) return std::optional<PeIconBundle>{};
    struct ModGuard {
        HMODULE m;
        ~ModGuard() {
            if (m) ::FreeLibrary(m);
        }
    } guard{mod};

    struct FirstGroup {
        bool found = false;
        bool is_int = false;
        WORD int_id = 0;
        std::wstring str_name;
    } first{};

    auto enum_cb = [](HMODULE, LPCWSTR, LPWSTR lpName, LONG_PTR lParam) -> BOOL {
        auto* fg = reinterpret_cast<FirstGroup*>(lParam);
        fg->found = true;
        if (IS_INTRESOURCE(lpName)) {
            fg->is_int = true;
            fg->int_id = static_cast<WORD>(reinterpret_cast<std::uintptr_t>(lpName));
        } else {
            fg->is_int = false;
            fg->str_name = lpName;
        }
        return FALSE;  // stop at the primary icon group
    };
    ::EnumResourceNamesW(mod, RT_GROUP_ICON, enum_cb, reinterpret_cast<LONG_PTR>(&first));
    if (!first.found) return std::optional<PeIconBundle>{};

    LPCWSTR grp_id = first.is_int ? MAKEINTRESOURCEW(first.int_id) : first.str_name.c_str();
    HRSRC h_grp = ::FindResourceW(mod, grp_id, RT_GROUP_ICON);
    if (!h_grp) return std::optional<PeIconBundle>{};
    HGLOBAL g_grp = ::LoadResource(mod, h_grp);
    const DWORD grp_size = ::SizeofResource(mod, h_grp);
    if (!g_grp || grp_size < 6) return std::optional<PeIconBundle>{};
    const auto* grp_raw = static_cast<const std::byte*>(::LockResource(g_grp));
    if (!grp_raw) return std::optional<PeIconBundle>{};

    const std::span<const std::byte> grp_span(grp_raw, grp_size);
    const std::uint16_t type = read_u16(grp_span, 2);
    const std::uint16_t count = read_u16(grp_span, 4);
    if (type != 1 || count == 0 || count > 64 || grp_size < 6u + static_cast<std::size_t>(count) * 14u) {
        return std::optional<PeIconBundle>{};
    }

    PeIconBundle bundle;
    bundle.group_icon_resource.reserve(6u + static_cast<std::size_t>(count) * 14u);
    append_u16(bundle.group_icon_resource, 0);
    append_u16(bundle.group_icon_resource, 1);
    append_u16(bundle.group_icon_resource, 0);  // patched below with actual loaded frame count

    for (std::uint16_t i = 0; i < count; ++i) {
        const std::size_t off = 6u + static_cast<std::size_t>(i) * 14u;
        const std::uint16_t orig_id = read_u16(grp_span, off + 12);
        HRSRC h_ico = ::FindResourceW(mod, MAKEINTRESOURCEW(orig_id), RT_ICON);
        if (!h_ico) continue;
        HGLOBAL g_ico = ::LoadResource(mod, h_ico);
        const DWORD ico_size = ::SizeofResource(mod, h_ico);
        if (!g_ico || ico_size == 0) continue;
        const auto* ico_raw = static_cast<const std::byte*>(::LockResource(g_ico));
        if (!ico_raw) continue;

        PeIconFrame f;
        f.width = std::to_integer<std::uint8_t>(grp_span[off + 0]);
        f.height = std::to_integer<std::uint8_t>(grp_span[off + 1]);
        f.color_count = std::to_integer<std::uint8_t>(grp_span[off + 2]);
        f.reserved = std::to_integer<std::uint8_t>(grp_span[off + 3]);
        f.planes = read_u16(grp_span, off + 4);
        f.bit_count = read_u16(grp_span, off + 6);
        f.data.assign(ico_raw, ico_raw + ico_size);

        const auto new_id = static_cast<std::uint16_t>(bundle.frames.size() + 1u);
        bundle.group_icon_resource.push_back(static_cast<std::byte>(f.width));
        bundle.group_icon_resource.push_back(static_cast<std::byte>(f.height));
        bundle.group_icon_resource.push_back(static_cast<std::byte>(f.color_count));
        bundle.group_icon_resource.push_back(static_cast<std::byte>(f.reserved));
        append_u16(bundle.group_icon_resource, f.planes == 0 ? 1u : f.planes);
        append_u16(bundle.group_icon_resource, f.bit_count == 0 ? 32u : f.bit_count);
        append_u32(bundle.group_icon_resource, static_cast<std::uint32_t>(ico_size));
        append_u16(bundle.group_icon_resource, new_id);
        bundle.frames.push_back(std::move(f));
    }
    if (bundle.frames.empty()) return std::optional<PeIconBundle>{};
    patch_u16(bundle.group_icon_resource, 4, static_cast<std::uint16_t>(bundle.frames.size()));
    return std::optional<PeIconBundle>(std::move(bundle));
#else
    (void)source_exe;
    return std::optional<PeIconBundle>{};
#endif
}

Result<> patch_pe_resources(const std::filesystem::path& exe_path, const PeResourcePatch& patch) {
#if defined(_WIN32)
    DIST_ASSIGN(const auto version_blob, build_vs_version_info_blob(patch));
    std::optional<PeIconBundle> icon_bundle;
    if (!patch.icon_ico.empty()) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(patch.icon_ico, ec)) {
            DIST_ASSIGN(const std::string raw, fs::read_file(patch.icon_ico, 16u << 20));
            const auto span = std::as_bytes(std::span<const char>(raw.data(), raw.size()));
            DIST_ASSIGN(icon_bundle, parse_ico_for_pe_resources(span));
        }
    }
    if (!icon_bundle && !patch.icon_from_exe.empty()) {
        DIST_ASSIGN(icon_bundle, extract_pe_icon_bundle(patch.icon_from_exe));
    }

    HANDLE h = ::BeginUpdateResourceW(exe_path.c_str(), FALSE);
    if (h == nullptr) return fail_last_os_error("BeginUpdateResourceW " + fs::to_utf8(exe_path));

    constexpr WORD kLangUsEnglish = MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US);
    if (!::UpdateResourceW(h, RT_VERSION, MAKEINTRESOURCEW(VS_VERSION_INFO), kLangUsEnglish,
                           const_cast<std::byte*>(version_blob.data()), static_cast<DWORD>(version_blob.size()))) {
        const auto err = fail_last_os_error("UpdateResourceW(RT_VERSION)");
        ::EndUpdateResourceW(h, TRUE);
        return err;
    }

    if (icon_bundle) {
        for (std::size_t i = 0; i < icon_bundle->frames.size(); ++i) {
            const auto& f = icon_bundle->frames[i];
            if (!::UpdateResourceW(h, RT_ICON, MAKEINTRESOURCEW(static_cast<WORD>(i + 1)), kLangUsEnglish,
                                   const_cast<std::byte*>(f.data.data()), static_cast<DWORD>(f.data.size()))) {
                const auto err = fail_last_os_error("UpdateResourceW(RT_ICON)");
                ::EndUpdateResourceW(h, TRUE);
                return err;
            }
        }
        if (!::UpdateResourceW(h, RT_GROUP_ICON, MAKEINTRESOURCEW(1), kLangUsEnglish,
                               const_cast<std::byte*>(icon_bundle->group_icon_resource.data()),
                               static_cast<DWORD>(icon_bundle->group_icon_resource.size()))) {
            const auto err = fail_last_os_error("UpdateResourceW(RT_GROUP_ICON)");
            ::EndUpdateResourceW(h, TRUE);
            return err;
        }
    }

    if (!::EndUpdateResourceW(h, FALSE)) {
        return fail_last_os_error("EndUpdateResourceW " + fs::to_utf8(exe_path));
    }
    return {};
#else
    (void)exe_path;
    (void)patch;
    return {};
#endif
}

}  // namespace distributor::package
