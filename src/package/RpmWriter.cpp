// SPDX-License-Identifier: MIT
// Native RPM v4 binary package (.rpm) writer and structural verifier.
// Produces a valid RPM v4 lead, SHA-256 signature header, immutable main
// header and zstd-compressed SVR4 cpio (newc) payload without rpmbuild.
#include "package/LinuxPackages.hpp"

#include "foundation/Crypto.hpp"
#include "foundation/Fs.hpp"
#include "package/Metadata.hpp"
#include "package/Package.hpp"
#include "package/Streams.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <map>
#include <set>
#include <vector>

namespace distributor::package {

namespace stdfs = std::filesystem;

namespace {

enum RpmType : std::uint32_t {
    rpm_int16 = 3,
    rpm_int32 = 4,
    rpm_string = 6,
    rpm_bin = 7,
    rpm_string_array = 8,
    rpm_i18n_string = 9,
};

void push_be16(std::vector<std::byte>& v, std::uint16_t x) {
    v.push_back(static_cast<std::byte>((x >> 8) & 0xff));
    v.push_back(static_cast<std::byte>(x & 0xff));
}
void push_be32(std::vector<std::byte>& v, std::uint32_t x) {
    for (int s = 24; s >= 0; s -= 8) v.push_back(static_cast<std::byte>((x >> s) & 0xff));
}
std::uint32_t read_be32(const std::byte* p) {
    return (std::to_integer<std::uint32_t>(p[0]) << 24) | (std::to_integer<std::uint32_t>(p[1]) << 16) |
           (std::to_integer<std::uint32_t>(p[2]) << 8) | std::to_integer<std::uint32_t>(p[3]);
}

class HeaderBuilder {
public:
    struct Entry {
        std::uint32_t tag = 0;
        std::uint32_t type = 0;
        std::uint32_t count = 0;
        std::uint32_t align = 1;
        std::vector<std::byte> data;
    };

    void add_string(std::uint32_t tag, std::string_view s, RpmType type = rpm_string) {
        Entry e{tag, type, 1, 1, {}};
        e.data.reserve(s.size() + 1);
        for (char c : s) e.data.push_back(static_cast<std::byte>(c));
        e.data.push_back(std::byte{0});
        entries_.push_back(std::move(e));
    }
    void add_string_array(std::uint32_t tag, const std::vector<std::string>& arr) {
        if (arr.empty()) return;
        Entry e{tag, rpm_string_array, static_cast<std::uint32_t>(arr.size()), 1, {}};
        for (const auto& s : arr) {
            for (char c : s) e.data.push_back(static_cast<std::byte>(c));
            e.data.push_back(std::byte{0});
        }
        entries_.push_back(std::move(e));
    }
    void add_int32(std::uint32_t tag, std::uint32_t v) { add_int32_array(tag, {v}); }
    void add_int32_array(std::uint32_t tag, const std::vector<std::uint32_t>& arr) {
        if (arr.empty()) return;
        Entry e{tag, rpm_int32, static_cast<std::uint32_t>(arr.size()), 4, {}};
        for (auto v : arr) push_be32(e.data, v);
        entries_.push_back(std::move(e));
    }
    void add_int16_array(std::uint32_t tag, const std::vector<std::uint16_t>& arr) {
        if (arr.empty()) return;
        Entry e{tag, rpm_int16, static_cast<std::uint32_t>(arr.size()), 2, {}};
        for (auto v : arr) push_be16(e.data, v);
        entries_.push_back(std::move(e));
    }

    // Serialises the RPM header with an immutable region tag (62 sig / 63 main).
    std::vector<std::byte> build(std::uint32_t region_tag) const {
        auto sorted = entries_;
        std::ranges::sort(sorted, [](const Entry& a, const Entry& b) { return a.tag < b.tag; });

        std::vector<std::byte> store;
        struct Idx {
            std::uint32_t tag, type, offset, count;
        };
        std::vector<Idx> index;
        index.reserve(sorted.size() + 1);
        index.push_back({region_tag, rpm_bin, 0, 16});  // filled after store layout

        for (const auto& e : sorted) {
            while (store.size() % e.align != 0) store.push_back(std::byte{0});
            index.push_back({e.tag, e.type, static_cast<std::uint32_t>(store.size()), e.count});
            store.insert(store.end(), e.data.begin(), e.data.end());
        }
        // Immutable region trailer sits at the end of the store.
        index[0].offset = static_cast<std::uint32_t>(store.size());
        const auto neg_index_bytes = static_cast<std::uint32_t>(-static_cast<std::int32_t>(index.size() * 16));
        push_be32(store, region_tag);
        push_be32(store, rpm_bin);
        push_be32(store, neg_index_bytes);
        push_be32(store, 16);

        std::vector<std::byte> out;
        out.reserve(16 + index.size() * 16 + store.size());
        static constexpr std::array<std::uint8_t, 8> magic = {0x8e, 0xad, 0xe8, 0x01, 0x00, 0x00, 0x00, 0x00};
        for (auto b : magic) out.push_back(static_cast<std::byte>(b));
        push_be32(out, static_cast<std::uint32_t>(index.size()));
        push_be32(out, static_cast<std::uint32_t>(store.size()));
        for (const auto& idx : index) {
            push_be32(out, idx.tag);
            push_be32(out, idx.type);
            push_be32(out, idx.offset);
            push_be32(out, idx.count);
        }
        out.insert(out.end(), store.begin(), store.end());
        return out;
    }

private:
    std::vector<Entry> entries_;
};

struct CpioFile {
    std::string abs_path;  // "/opt/..."
    std::uint16_t mode = 0;
    std::uint64_t size = 0;
    std::string sha256;       // regular files only
    std::string link_target;  // symlinks only
    std::string inline_data;  // synthetic files (desktop, install.json)
    stdfs::path source_file;  // on-disk regular files
};

Result<> write_cpio_entry(Sink& sink, std::uint32_t ino, std::uint32_t mode, std::int64_t mtime,
                          std::string_view name, std::uint64_t size, std::uint64_t& uncompressed_total) {
    if (size > 0xffffffffULL) return fail(Errc::unsupported, "RPM cpio newc does not support files >= 4 GiB: " + std::string(name));
    const std::uint32_t namesize = static_cast<std::uint32_t>(name.size() + 1);
    const std::string hdr = std::format("070701{:08X}{:08X}{:08X}{:08X}{:08X}{:08X}{:08X}{:08X}{:08X}{:08X}{:08X}{:08X}{:08X}",
                                        ino, mode, 0u, 0u, (mode & 0040000u) ? 2u : 1u,
                                        static_cast<std::uint32_t>(std::max<std::int64_t>(mtime, 0)),
                                        static_cast<std::uint32_t>(size), 0u, 0u, 0u, 0u, namesize, 0u);
    DIST_TRY(sink.write(std::as_bytes(std::span(hdr))));
    DIST_TRY(sink.write(std::as_bytes(std::span(name))));
    const std::byte nul{0};
    DIST_TRY(sink.write(std::span(&nul, 1)));
    std::size_t pos = hdr.size() + namesize;
    while (pos % 4 != 0) {
        DIST_TRY(sink.write(std::span(&nul, 1)));
        ++pos;
    }
    uncompressed_total += pos;
    return {};
}

Result<> pad_cpio_4(Sink& sink, std::uint64_t size, std::uint64_t& uncompressed_total) {
    const std::byte nul{0};
    const std::size_t rem = static_cast<std::size_t>(size % 4);
    if (rem != 0) {
        for (std::size_t i = 0; i < 4 - rem; ++i) DIST_TRY(sink.write(std::span(&nul, 1)));
        uncompressed_total += (4 - rem);
    }
    return {};
}

std::string rpm_arch(std::string_view arch, std::uint16_t& archnum) {
    if (arch == "x64") {
        archnum = 1;
        return "x86_64";
    }
    if (arch == "arm64") {
        archnum = 19;
        return "aarch64";
    }
    archnum = 0;
    return {};
}

std::string rpm_safe_version(const Version& v) {
    std::string s = v.to_string();
    std::ranges::replace(s, '-', '~');  // RPM sorts '~' before release, matching SemVer prereleases
    return s;
}

}  // namespace

Result<LinuxPackageResult> create_rpm(const LinuxPackageOptions& o, const CancelToken& cancel) {
    if (!is_valid_app_id(o.app_id)) return fail(Errc::invalid_argument, "invalid app_id");
    DIST_ASSIGN(const auto schemes, normalize_url_schemes(o.url_schemes));
    std::uint16_t archnum = 0;
    const std::string arch = rpm_arch(o.arch, archnum);
    if (arch.empty()) return fail(Errc::invalid_argument, "unsupported RPM architecture: " + o.arch);

    std::vector<CpioFile> files;
    const std::string base = "/opt/" + o.app_id;
    files.push_back({base, 0040755, 0, {}, {}, {}, {}});
    files.push_back({base + "/state", 0040755, 0, {}, {}, {}, {}});

    nlohmann::json state_j = {{"format", 1},
                              {"app_id", o.app_id},
                              {"app_name", o.app_name.empty() ? o.app_id : o.app_name},
                              {"channel", "stable"},
                              {"os", "linux"},
                              {"arch", o.arch},
                              {"launcher", fs::to_utf8(fs::from_utf8(o.entry).stem())},
                              {"entry", o.entry},
                              {"source_url", ""},
                              {"install_kind", "rpm"},
                              {"current", o.version.to_string()},
                              {"last_known_good", o.version.to_string()},
                              {"pending", nullptr},
                              {"trial", nullptr},
                              {"blocked", nlohmann::json::array()},
                              {"installed_at", o.mtime},
                              {"updated_at", o.mtime}};
    if (!schemes.empty()) state_j["url_schemes"] = schemes;
    const std::string state_text = state_j.dump(2) + "\n";
    files.push_back({base + "/state/install.json", 0100644, state_text.size(), crypto::hex(crypto::sha256(state_text)),
                     {}, state_text, {}});

    std::error_code ec;
    if (!stdfs::is_directory(o.input_dir, ec)) return fail(Errc::not_found, "input directory not found");
    std::vector<stdfs::path> scanned;
    for (stdfs::recursive_directory_iterator it(o.input_dir, stdfs::directory_options::none, ec);
         !ec && it != stdfs::recursive_directory_iterator(); it.increment(ec)) {
        scanned.push_back(it->path());
        if (it->is_symlink(ec)) it.disable_recursion_pending();
    }
    if (ec) return fail_system(ec, "scan input directory");
    std::ranges::sort(scanned);
    for (const auto& p : scanned) {
        DIST_TRY(cancel.check());
        const std::string rel = fs::to_utf8(p.lexically_relative(o.input_dir));
        DIST_TRY(validate_relative_path(rel, "linux"));
        const auto st = stdfs::symlink_status(p, ec);
        if (stdfs::is_symlink(st)) {
            const std::string target = fs::to_utf8(stdfs::read_symlink(p, ec));
            files.push_back({base + "/" + rel, 0120777, target.size(), {}, target, {}, {}});
        } else if (stdfs::is_directory(st)) {
            files.push_back({base + "/" + rel, 0040755, 0, {}, {}, {}, {}});
        } else if (stdfs::is_regular_file(st)) {
            DIST_ASSIGN(const auto perms, fs::get_permissions(p));
            DIST_ASSIGN(const auto digest, crypto::sha256_file(p));
            const std::uint16_t mode = (perms & 0111) ? 0100755u : 0100644u;
            files.push_back({base + "/" + rel, mode, stdfs::file_size(p, ec), crypto::hex(digest), {}, {}, p});
        }
    }

    const std::string bin_name = fs::to_utf8(fs::from_utf8(o.entry).stem());
    const std::string bin_target = base + "/" + o.entry;
    if (!o.cli_entry.empty()) {
        DIST_TRY(validate_relative_path(o.cli_entry, "linux"));
        std::error_code cli_ec;
        if (!stdfs::is_regular_file(o.input_dir / fs::from_utf8(o.cli_entry), cli_ec)) {
            return fail(Errc::not_found, "rpm: CLI executable not found in input: " + o.cli_entry);
        }
        const std::string cli_bin = o.cli_name.empty() ? fs::to_utf8(fs::from_utf8(o.cli_entry).stem()) : o.cli_name;
        if (cli_bin.empty() || cli_bin.find_first_of("/\\") != std::string::npos) {
            return fail(Errc::invalid_argument, "rpm: invalid cli_name: " + cli_bin);
        }
        const std::string cli_target = base + "/" + o.cli_entry;
        files.push_back({"/usr/bin/" + cli_bin, 0120777, cli_target.size(), {}, cli_target, {}, {}});
        if (bin_name != cli_bin) {
            files.push_back({"/usr/bin/" + bin_name, 0120777, bin_target.size(), {}, bin_target, {}, {}});
        }
    } else {
        files.push_back({"/usr/bin/" + bin_name, 0120777, bin_target.size(), {}, bin_target, {}, {}});
    }
    std::string hicolor_abs;
    std::string hicolor_bytes;
    if (!o.icon.empty()) {
        const stdfs::path cand = o.input_dir / fs::from_utf8(o.icon);
        std::error_code iec;
        if (stdfs::is_regular_file(cand, iec)) {
            const std::string ext = fs::to_utf8(cand.extension());
            if (ext == ".png" || ext == ".PNG") {
                hicolor_abs = "/usr/share/icons/hicolor/256x256/apps/" + o.app_id + ".png";
                DIST_ASSIGN(hicolor_bytes, fs::read_file(cand, 16u << 20));
            } else if (ext == ".svg" || ext == ".SVG") {
                hicolor_abs = "/usr/share/icons/hicolor/scalable/apps/" + o.app_id + ".svg";
                DIST_ASSIGN(hicolor_bytes, fs::read_file(cand, 16u << 20));
            }
        }
    }
    std::string desktop = "[Desktop Entry]\nType=Application\nName=" + (o.app_name.empty() ? o.app_id : o.app_name) +
                          "\nExec=\"" + bin_target + "\" %U\nTryExec=" + bin_target + "\n";
    if (!hicolor_abs.empty()) desktop += "Icon=" + o.app_id + "\n";
    else if (!o.icon.empty()) desktop += "Icon=" + base + "/" + o.icon + "\n";
    desktop += "Terminal=false\nCategories=Utility;\n";
    if (!schemes.empty()) {
        desktop += "MimeType=";
        for (const auto& sc : schemes) desktop += "x-scheme-handler/" + sc + ";";
        desktop += "\n";
    }
    desktop += "StartupWMClass=" + o.app_id + "\n";
    files.push_back({"/usr/share/applications/" + o.app_id + ".desktop", 0100644, desktop.size(),
                     crypto::hex(crypto::sha256(desktop)), {}, desktop, {}});
    if (!hicolor_abs.empty()) {
        files.push_back({hicolor_abs, 0100644, hicolor_bytes.size(),
                         crypto::hex(crypto::sha256(hicolor_bytes)), {}, std::move(hicolor_bytes), {}});
    }
    std::ranges::sort(files, [](const CpioFile& a, const CpioFile& b) { return a.abs_path < b.abs_path; });

    // 1. Stream compressed cpio payload to a temporary file.
    DIST_TRY(fs::create_directories(o.output_file.parent_path().empty() ? stdfs::path(".") : o.output_file.parent_path()));
    const stdfs::path payload_tmp = fs::temp_sibling(o.output_file, "cpio.zst");
    struct CleanFile {
        stdfs::path p;
        ~CleanFile() {
            std::error_code ignored;
            if (!p.empty()) stdfs::remove(p, ignored);
        }
    } clean_payload{payload_tmp};

    std::uint64_t uncompressed_cpio = 0;
    std::uint64_t compressed_payload_size = 0;
    std::string payload_sha256;
    {
        DIST_ASSIGN(fs::File pf, fs::File::open(payload_tmp, fs::File::Mode::write_new));
        FileSink fsink(pf);
        HashingSink hashed(fsink);
        DIST_ASSIGN(auto z, ZstdCompressSink::create(hashed, o.zstd));
        std::vector<std::byte> buf(1u << 20);
        std::uint32_t ino = 1;
        for (const auto& f : files) {
            DIST_TRY(cancel.check());
            const std::string cpio_name = "." + f.abs_path;
            const std::uint64_t body_size = (f.mode & 0170000u) == 0040000u ? 0 : f.size;
            DIST_TRY(write_cpio_entry(*z, ino++, f.mode, o.mtime, cpio_name, body_size, uncompressed_cpio));
            if ((f.mode & 0170000u) == 0120000u) {
                DIST_TRY(z->write(std::as_bytes(std::span(f.link_target))));
                uncompressed_cpio += f.link_target.size();
                DIST_TRY(pad_cpio_4(*z, f.link_target.size(), uncompressed_cpio));
            } else if ((f.mode & 0170000u) == 0100000u) {
                if (!f.source_file.empty()) {
                    DIST_ASSIGN(fs::File in, fs::File::open(f.source_file, fs::File::Mode::read));
                    std::uint64_t left = f.size;
                    while (left > 0) {
                        const auto want = static_cast<std::size_t>(std::min<std::uint64_t>(left, buf.size()));
                        DIST_ASSIGN(const std::size_t n, in.read(std::span(buf).first(want)));
                        if (n == 0) return fail(Errc::state, "input file shrank while writing .rpm");
                        DIST_TRY(z->write(std::span(buf).first(n)));
                        left -= n;
                    }
                } else {
                    DIST_TRY(z->write(std::as_bytes(std::span(f.inline_data))));
                }
                uncompressed_cpio += f.size;
                DIST_TRY(pad_cpio_4(*z, f.size, uncompressed_cpio));
            }
        }
        DIST_TRY(write_cpio_entry(*z, 0, 0, 0, "TRAILER!!!", 0, uncompressed_cpio));
        DIST_TRY(z->finish());
        DIST_TRY(pf.sync());
        DIST_TRY(pf.close());
        compressed_payload_size = hashed.bytes();
        payload_sha256 = crypto::hex(hashed.digest());
    }

    // 2. Build Main Header.
    std::vector<std::string> dirnames;
    std::map<std::string, std::uint32_t> dir_map;
    std::vector<std::uint32_t> dir_indexes, file_sizes, file_mtimes, file_flags, file_verify, file_devs, file_inodes;
    std::vector<std::uint16_t> file_modes, file_rdevs;
    std::vector<std::string> basenames, digests, linktos, users, groups, langs;
    std::uint64_t installed_bytes = 0;
    std::uint32_t ino = 1;
    for (const auto& f : files) {
        const auto slash = f.abs_path.rfind('/');
        const std::string dir = f.abs_path.substr(0, slash + 1);
        const std::string base_part = f.abs_path.substr(slash + 1);
        auto [it, inserted] = dir_map.emplace(dir, static_cast<std::uint32_t>(dirnames.size()));
        if (inserted) dirnames.push_back(dir);
        dir_indexes.push_back(it->second);
        basenames.push_back(base_part);
        file_sizes.push_back(static_cast<std::uint32_t>(f.size));
        file_modes.push_back(f.mode);
        file_rdevs.push_back(0);
        file_mtimes.push_back(static_cast<std::uint32_t>(std::max<std::int64_t>(o.mtime, 0)));
        digests.push_back(f.sha256);
        linktos.push_back(f.link_target);
        file_flags.push_back(0);
        users.emplace_back("root");
        groups.emplace_back("root");
        file_verify.push_back(0xffffffffu);
        file_devs.push_back(1);
        file_inodes.push_back(ino++);
        langs.emplace_back("");
        if ((f.mode & 0170000u) == 0100000u) installed_bytes += f.size;
    }

    const std::string rpm_ver = rpm_safe_version(o.version);
    HeaderBuilder main_hdr;
    main_hdr.add_string(1000, o.app_id);
    main_hdr.add_string(1001, rpm_ver);
    main_hdr.add_string(1002, "1");
    main_hdr.add_string(1004, o.summary.empty() ? (o.app_name.empty() ? o.app_id : o.app_name) : o.summary, rpm_i18n_string);
    main_hdr.add_string(1005, o.summary.empty() ? (o.app_name.empty() ? o.app_id : o.app_name) : o.summary, rpm_i18n_string);
    main_hdr.add_int32(1009, static_cast<std::uint32_t>(std::min<std::uint64_t>(installed_bytes, 0xffffffffu)));
    main_hdr.add_string(1014, o.license);
    main_hdr.add_string(1016, "Applications/System", rpm_i18n_string);
    main_hdr.add_string(1021, "linux");
    main_hdr.add_string(1022, arch);
    if (!schemes.empty()) {
        static constexpr std::string_view desktop_db_script =
            "if command -v update-desktop-database >/dev/null 2>&1; then\n"
            "  update-desktop-database -q /usr/share/applications || true\n"
            "fi\n";
        main_hdr.add_string(1024, desktop_db_script);  // RPMTAG_POSTIN
        main_hdr.add_string(1026, desktop_db_script);  // RPMTAG_POSTUN
        main_hdr.add_string(1086, "/bin/sh");          // RPMTAG_POSTINPROG
        main_hdr.add_string(1088, "/bin/sh");          // RPMTAG_POSTUNPROG
    }
    main_hdr.add_int32_array(1028, file_sizes);
    main_hdr.add_int16_array(1030, file_modes);
    main_hdr.add_int16_array(1033, file_rdevs);
    main_hdr.add_int32_array(1034, file_mtimes);
    main_hdr.add_string_array(1035, digests);
    main_hdr.add_string_array(1036, linktos);
    main_hdr.add_int32_array(1037, file_flags);
    main_hdr.add_string_array(1039, users);
    main_hdr.add_string_array(1040, groups);
    main_hdr.add_int32_array(1045, file_verify);
    main_hdr.add_int32_array(1095, file_devs);
    main_hdr.add_int32_array(1096, file_inodes);
    main_hdr.add_string_array(1097, langs);
    main_hdr.add_int32_array(1116, dir_indexes);
    main_hdr.add_string_array(1117, basenames);
    main_hdr.add_string_array(1118, dirnames);
    main_hdr.add_string(1124, "cpio");
    main_hdr.add_string(1125, "zstd");
    main_hdr.add_string(1126, std::to_string(o.zstd.level));
    main_hdr.add_int32(5011, 8);  // PGP_HASHALGO_SHA256
    main_hdr.add_string_array(5092, {payload_sha256});
    main_hdr.add_int32(5093, 8);
    const std::vector<std::byte> main_bytes = main_hdr.build(63);

    // 3. Build Signature Header (padded to 8-byte boundary).
    crypto::Sha256 hdr_hash;
    hdr_hash.update(main_bytes);
    const std::string header_sha256 = crypto::hex(hdr_hash.finish());
    HeaderBuilder sig_hdr;
    sig_hdr.add_string(273, header_sha256);  // RPMSIGTAG_SHA256
    sig_hdr.add_int32(1000, static_cast<std::uint32_t>(main_bytes.size() + compressed_payload_size));
    sig_hdr.add_int32(1007, static_cast<std::uint32_t>(std::min<std::uint64_t>(uncompressed_cpio, 0xffffffffu)));
    std::vector<std::byte> sig_bytes = sig_hdr.build(62);
    while (sig_bytes.size() % 8 != 0) sig_bytes.push_back(std::byte{0});

    // 4. Build 96-byte Lead and write final .rpm atomically.
    std::array<std::byte, 96> lead{};
    lead[0] = std::byte{0xed};
    lead[1] = std::byte{0xab};
    lead[2] = std::byte{0xee};
    lead[3] = std::byte{0xdb};
    lead[4] = std::byte{3};
    lead[5] = std::byte{0};
    lead[8] = static_cast<std::byte>((archnum >> 8) & 0xff);
    lead[9] = static_cast<std::byte>(archnum & 0xff);
    const std::string lead_name = o.app_id + "-" + rpm_ver + "-1";
    std::memcpy(lead.data() + 10, lead_name.data(), std::min<std::size_t>(65, lead_name.size()));
    lead[77] = std::byte{1};  // Linux
    lead[79] = std::byte{5};  // Header-style signature

    const stdfs::path tmp = fs::temp_sibling(o.output_file, "partial");
    CleanFile clean_tmp{tmp};
    DIST_ASSIGN(fs::File out, fs::File::open(tmp, fs::File::Mode::write_new));
    FileSink file_sink(out);
    HashingSink hashed(file_sink);
    DIST_TRY(hashed.write(lead));
    DIST_TRY(hashed.write(sig_bytes));
    DIST_TRY(hashed.write(main_bytes));
    {
        DIST_ASSIGN(fs::File in, fs::File::open(payload_tmp, fs::File::Mode::read));
        std::vector<std::byte> buf(1u << 20);
        for (;;) {
            DIST_ASSIGN(const std::size_t n, in.read(buf));
            if (n == 0) break;
            DIST_TRY(hashed.write(std::span(buf).first(n)));
        }
    }
    DIST_TRY(hashed.finish());
    DIST_TRY(out.sync());
    DIST_TRY(out.close());
    DIST_TRY(fs::rename_replace(tmp, o.output_file));
    clean_tmp.p.clear();
    return LinuxPackageResult{o.output_file, hashed.bytes(), crypto::hex(hashed.digest())};
}

Result<RpmSummary> verify_rpm(const stdfs::path& rpm_file) {
    DIST_ASSIGN(fs::File f, fs::File::open(rpm_file, fs::File::Mode::read));
    std::array<std::byte, 96> lead{};
    DIST_TRY(f.read_exact(lead));
    if (lead[0] != std::byte{0xed} || lead[1] != std::byte{0xab} || lead[2] != std::byte{0xee} ||
        lead[3] != std::byte{0xdb}) {
        return fail(Errc::corrupt, "not an RPM file (bad lead magic)");
    }
    auto read_header = [&](std::vector<std::byte>& raw_out, std::map<std::uint32_t, std::string>& strings,
                           std::size_t& basename_count) -> Result<> {
        std::array<std::byte, 16> intro{};
        DIST_TRY(f.read_exact(intro));
        static constexpr std::array<std::uint8_t, 8> magic = {0x8e, 0xad, 0xe8, 0x01, 0x00, 0x00, 0x00, 0x00};
        if (std::memcmp(intro.data(), magic.data(), 8) != 0) return fail(Errc::corrupt, "bad RPM header magic");
        const std::uint32_t nindex = read_be32(intro.data() + 8);
        const std::uint32_t hsize = read_be32(intro.data() + 12);
        if (nindex > 4096 || hsize > (64u << 20)) return fail(Errc::limit_exceeded, "RPM header too large");
        raw_out.resize(16 + static_cast<std::size_t>(nindex) * 16 + hsize);
        std::memcpy(raw_out.data(), intro.data(), 16);
        DIST_TRY(f.read_exact(std::span(raw_out).subspan(16)));
        const std::byte* store = raw_out.data() + 16 + static_cast<std::size_t>(nindex) * 16;
        for (std::uint32_t i = 0; i < nindex; ++i) {
            const std::byte* e = raw_out.data() + 16 + static_cast<std::size_t>(i) * 16;
            const std::uint32_t tag = read_be32(e);
            const std::uint32_t type = read_be32(e + 4);
            const std::uint32_t off = read_be32(e + 8);
            const std::uint32_t cnt = read_be32(e + 12);
            if (off >= hsize) return fail(Errc::corrupt, "RPM header offset out of bounds");
            if (type == rpm_string || type == rpm_string_array || type == rpm_i18n_string) {
                const char* s = reinterpret_cast<const char*>(store + off);
                const std::size_t max_len = hsize - off;
                strings[tag] = std::string(s, strnlen(s, max_len));
            }
            if (tag == 1117) basename_count = cnt;
        }
        return {};
    };

    std::vector<std::byte> sig_raw, main_raw;
    std::map<std::uint32_t, std::string> sig_str, main_str;
    std::size_t unused = 0, files_cnt = 0;
    DIST_TRY(read_header(sig_raw, sig_str, unused));
    const std::size_t pad = (8 - (sig_raw.size() % 8)) % 8;
    if (pad > 0) {
        std::array<std::byte, 8> skip{};
        DIST_TRY(f.read_exact(std::span(skip).first(pad)));
    }
    DIST_TRY(read_header(main_raw, main_str, files_cnt));
    crypto::Sha256 h;
    h.update(main_raw);
    if (sig_str.contains(273) && sig_str[273] != crypto::hex(h.finish())) {
        return fail(Errc::hash_mismatch, "RPM signature header SHA-256 mismatch");
    }
    // Verify compressed payload SHA-256 against tag 5092.
    crypto::Sha256 ph;
    std::vector<std::byte> buf(1u << 20);
    for (;;) {
        DIST_ASSIGN(const std::size_t n, f.read(buf));
        if (n == 0) break;
        ph.update(std::span(buf).first(n));
    }
    if (main_str.contains(5092) && main_str[5092] != crypto::hex(ph.finish())) {
        return fail(Errc::hash_mismatch, "RPM payload SHA-256 mismatch");
    }
    return RpmSummary{main_str[1000], main_str[1001], main_str[1002], main_str[1022], main_str[1125], files_cnt};
}

}  // namespace distributor::package
