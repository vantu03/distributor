// SPDX-License-Identifier: MIT
// Native Debian binary package (.deb) writer per deb(5).
// Uses zlib (control.tar.gz) and zstd (data.tar.zst); requires no dpkg-deb.
#include "package/LinuxPackages.hpp"

#include "foundation/Crypto.hpp"
#include "foundation/Fs.hpp"
#include "package/Metadata.hpp"
#include "package/Package.hpp"
#include "package/Tar.hpp"

#include <nlohmann/json.hpp>
#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <vector>

namespace distributor::package {

namespace stdfs = std::filesystem;

namespace {

// Streaming gzip sink backed by zlib (windowBits = 15 + 16 -> gzip header).
class GzipSink final : public Sink {
public:
    static Result<std::unique_ptr<GzipSink>> create(Sink& next) {
        std::unique_ptr<GzipSink> s(new GzipSink(next));
        if (deflateInit2(&s->zs_, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
            return fail(Errc::internal, "zlib deflateInit2 failed");
        }
        s->init_ = true;
        s->out_.resize(65536);
        return s;
    }
    ~GzipSink() override {
        if (init_) deflateEnd(&zs_);
    }
    Result<> write(std::span<const std::byte> data) override {
        zs_.next_in = reinterpret_cast<Bytef*>(const_cast<std::byte*>(data.data()));
        zs_.avail_in = static_cast<uInt>(data.size());
        while (zs_.avail_in > 0) {
            zs_.next_out = reinterpret_cast<Bytef*>(out_.data());
            zs_.avail_out = static_cast<uInt>(out_.size());
            const int rc = deflate(&zs_, Z_NO_FLUSH);
            if (rc == Z_STREAM_ERROR) return fail(Errc::internal, "zlib deflate failed");
            const std::size_t have = out_.size() - zs_.avail_out;
            if (have > 0) DIST_TRY(next_.write(std::span(out_).first(have)));
        }
        return {};
    }
    Result<> finish() override {
        zs_.next_in = nullptr;
        zs_.avail_in = 0;
        for (;;) {
            zs_.next_out = reinterpret_cast<Bytef*>(out_.data());
            zs_.avail_out = static_cast<uInt>(out_.size());
            const int rc = deflate(&zs_, Z_FINISH);
            if (rc == Z_STREAM_ERROR) return fail(Errc::internal, "zlib finish failed");
            const std::size_t have = out_.size() - zs_.avail_out;
            if (have > 0) DIST_TRY(next_.write(std::span(out_).first(have)));
            if (rc == Z_STREAM_END) break;
        }
        return next_.finish();
    }

private:
    explicit GzipSink(Sink& next) : next_(next) {}
    Sink& next_;
    z_stream zs_{};
    bool init_ = false;
    std::vector<std::byte> out_;
};

class MemorySink final : public Sink {
public:
    Result<> write(std::span<const std::byte> data) override {
        bytes.insert(bytes.end(), data.begin(), data.end());
        return {};
    }
    Result<> finish() override { return {}; }
    std::vector<std::byte> bytes;
};

std::string debian_package_name(std::string_view app_id) {
    std::string out;
    for (const char c : app_id) {
        if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c - 'A' + 'a'));
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '+') out.push_back(c);
        else out.push_back('-');
    }
    if (out.size() < 2) out += "app";
    return out;
}

std::string debian_arch(std::string_view arch) {
    if (arch == "x64") return "amd64";
    if (arch == "arm64") return "arm64";
    return {};
}

std::string desktop_file(const LinuxPackageOptions& o, const std::vector<std::string>& schemes,
                         bool has_hicolor_icon) {
    const std::string bin = "/opt/" + o.app_id + "/" + o.entry;
    std::string s = "[Desktop Entry]\nType=Application\n";
    s += "Name=" + (o.app_name.empty() ? o.app_id : o.app_name) + "\n";
    s += "Exec=\"" + bin + "\" %U\n";
    s += "TryExec=" + bin + "\n";
    if (has_hicolor_icon) {
        s += "Icon=" + o.app_id + "\n";
    } else if (!o.icon.empty()) {
        s += "Icon=/opt/" + o.app_id + "/" + o.icon + "\n";
    }
    s += "Terminal=false\nCategories=Utility;\n";
    if (!schemes.empty()) {
        s += "MimeType=";
        for (const auto& sc : schemes) s += "x-scheme-handler/" + sc + ";";
        s += "\n";
    }
    s += "StartupWMClass=" + o.app_id + "\n";
    return s;
}

std::string package_manager_state(const LinuxPackageOptions& o, const std::vector<std::string>& schemes,
                                  std::string_view kind) {
    nlohmann::json j = {{"format", 1},
                        {"app_id", o.app_id},
                        {"app_name", o.app_name.empty() ? o.app_id : o.app_name},
                        {"channel", "stable"},
                        {"os", "linux"},
                        {"arch", o.arch},
                        {"launcher", fs::to_utf8(fs::from_utf8(o.entry).stem())},
                        {"entry", o.entry},
                        {"source_url", ""},
                        {"install_kind", kind},
                        {"current", o.version.to_string()},
                        {"last_known_good", o.version.to_string()},
                        {"pending", nullptr},
                        {"trial", nullptr},
                        {"blocked", nlohmann::json::array()},
                        {"installed_at", o.mtime},
                        {"updated_at", o.mtime}};
    if (!schemes.empty()) j["url_schemes"] = schemes;
    return j.dump(2) + "\n";
}

Result<> write_ar_member(Sink& sink, std::string_view name, std::int64_t mtime, std::span<const std::byte> data) {
    if (name.size() > 16) return fail(Errc::invalid_argument, "ar member name > 16 chars");
    char hdr[60];
    std::memset(hdr, ' ', sizeof(hdr));
    std::memcpy(hdr, name.data(), name.size());
    auto put = [&](std::size_t off, std::size_t len, const std::string& val) {
        std::memcpy(hdr + off, val.data(), std::min(len, val.size()));
    };
    put(16, 12, std::to_string(std::max<std::int64_t>(mtime, 0)));
    put(28, 6, "0");
    put(34, 6, "0");
    put(40, 8, "100644");
    put(48, 10, std::to_string(data.size()));
    hdr[58] = '`';
    hdr[59] = '\n';
    DIST_TRY(sink.write(std::as_bytes(std::span(hdr, sizeof(hdr)))));
    DIST_TRY(sink.write(data));
    if (data.size() % 2 != 0) {
        const std::byte nl = static_cast<std::byte>('\n');
        DIST_TRY(sink.write(std::span(&nl, 1)));
    }
    return {};
}

Result<> write_ar_file_member(Sink& sink, std::string_view name, std::int64_t mtime, const stdfs::path& file) {
    DIST_ASSIGN(fs::File in, fs::File::open(file, fs::File::Mode::read));
    DIST_ASSIGN(const std::uint64_t size, in.size());
    char hdr[60];
    std::memset(hdr, ' ', sizeof(hdr));
    std::memcpy(hdr, name.data(), std::min<std::size_t>(16, name.size()));
    auto put = [&](std::size_t off, std::size_t len, const std::string& val) {
        std::memcpy(hdr + off, val.data(), std::min(len, val.size()));
    };
    put(16, 12, std::to_string(std::max<std::int64_t>(mtime, 0)));
    put(28, 6, "0");
    put(34, 6, "0");
    put(40, 8, "100644");
    put(48, 10, std::to_string(size));
    hdr[58] = '`';
    hdr[59] = '\n';
    DIST_TRY(sink.write(std::as_bytes(std::span(hdr, sizeof(hdr)))));
    std::vector<std::byte> buf(1u << 20);
    std::uint64_t written = 0;
    for (;;) {
        DIST_ASSIGN(const std::size_t n, in.read(buf));
        if (n == 0) break;
        DIST_TRY(sink.write(std::span(buf).first(n)));
        written += n;
    }
    if (written != size) return fail(Errc::corrupt, "ar member size changed while writing");
    if (size % 2 != 0) {
        const std::byte nl = static_cast<std::byte>('\n');
        DIST_TRY(sink.write(std::span(&nl, 1)));
    }
    return {};
}

struct TreeItem {
    std::string rel;
    tar::EntryType type = tar::EntryType::file;
    std::uint32_t mode = 0644;
    std::uint64_t size = 0;
    std::string target;
    stdfs::path source;
};

Result<std::vector<TreeItem>> collect_input(const stdfs::path& root) {
    std::vector<TreeItem> items;
    std::error_code ec;
    if (!stdfs::is_directory(root, ec)) return fail(Errc::not_found, "input directory not found: " + fs::to_utf8(root));
    for (stdfs::recursive_directory_iterator it(root, stdfs::directory_options::none, ec);
         !ec && it != stdfs::recursive_directory_iterator(); it.increment(ec)) {
        const stdfs::path p = it->path();
        TreeItem item;
        item.rel = fs::to_utf8(p.lexically_relative(root));
        DIST_TRY(validate_relative_path(item.rel, "linux"));
        const auto st = it->symlink_status(ec);
        if (ec) return fail_system(ec, "stat " + item.rel);
        if (stdfs::is_symlink(st)) {
            item.type = tar::EntryType::symlink;
            item.mode = 0777;
            item.target = fs::to_utf8(stdfs::read_symlink(p, ec));
            it.disable_recursion_pending();
        } else if (stdfs::is_directory(st)) {
            item.type = tar::EntryType::directory;
            item.mode = 0755;
        } else if (stdfs::is_regular_file(st)) {
            item.type = tar::EntryType::file;
            item.size = stdfs::file_size(p, ec);
            DIST_ASSIGN(const auto perms, fs::get_permissions(p));
            item.mode = (perms & 0111) ? 0755u : 0644u;
            item.source = p;
        } else {
            continue;
        }
        items.push_back(std::move(item));
    }
    if (ec) return fail_system(ec, "scan input directory");
    std::ranges::sort(items, [](const TreeItem& a, const TreeItem& b) { return a.rel < b.rel; });
    return items;
}

}  // namespace

Result<LinuxPackageResult> create_deb(const LinuxPackageOptions& o, const CancelToken& cancel) {
    if (!is_valid_app_id(o.app_id)) return fail(Errc::invalid_argument, "invalid app_id");
    DIST_ASSIGN(const auto schemes, normalize_url_schemes(o.url_schemes));
    const std::string arch = debian_arch(o.arch);
    if (arch.empty()) return fail(Errc::invalid_argument, "unsupported DEB architecture: " + o.arch);
    DIST_ASSIGN(const auto items, collect_input(o.input_dir));

    std::uint64_t total_bytes = 0;
    for (const auto& it : items) total_bytes += it.size;
    std::string hicolor_rel;
    std::string hicolor_bytes;
    if (!o.icon.empty()) {
        const stdfs::path cand = o.input_dir / fs::from_utf8(o.icon);
        std::error_code iec;
        if (stdfs::is_regular_file(cand, iec)) {
            const std::string ext = fs::to_utf8(cand.extension());
            if (ext == ".png" || ext == ".PNG") {
                hicolor_rel = "256x256/apps/" + o.app_id + ".png";
                DIST_ASSIGN(hicolor_bytes, fs::read_file(cand, 16u << 20));
            } else if (ext == ".svg" || ext == ".SVG") {
                hicolor_rel = "scalable/apps/" + o.app_id + ".svg";
                DIST_ASSIGN(hicolor_bytes, fs::read_file(cand, 16u << 20));
            }
        }
    }
    const std::string state_json = package_manager_state(o, schemes, "deb");
    const std::string desktop = desktop_file(o, schemes, !hicolor_rel.empty());
    total_bytes += state_json.size() + desktop.size() + hicolor_bytes.size();

    // 1. Build control.tar.gz in memory (tiny).
    const std::string pkg_name = debian_package_name(o.app_id);
    const std::string maint = o.maintainer.empty() ? "Distributor Packager <noreply@example.invalid>" : o.maintainer;
    const std::string desc = o.summary.empty() ? (o.app_name.empty() ? o.app_id : o.app_name) : o.summary;
    const std::string control = std::format(
        "Package: {}\nVersion: {}\nArchitecture: {}\nMaintainer: {}\n"
        "Installed-Size: {}\nSection: utils\nPriority: optional\nDescription: {}\n",
        pkg_name, o.version.to_string(), arch, maint, std::max<std::uint64_t>(1, (total_bytes + 1023) / 1024), desc);

    MemorySink control_mem;
    {
        DIST_ASSIGN(auto gz, GzipSink::create(control_mem));
        tar::Writer tw(*gz, o.mtime);
        DIST_TRY(tw.begin_entry({"./control", tar::EntryType::file, 0644, control.size(), {}}));
        DIST_TRY(tw.write_data(std::as_bytes(std::span(control))));
        DIST_TRY(tw.end_entry());
        if (!schemes.empty()) {
            static constexpr std::string_view desktop_db_hook =
                "#!/bin/sh\n"
                "set -e\n"
                "if command -v update-desktop-database >/dev/null 2>&1; then\n"
                "    update-desktop-database -q /usr/share/applications || true\n"
                "fi\n"
                "exit 0\n";
            DIST_TRY(tw.begin_entry({"./postinst", tar::EntryType::file, 0755, desktop_db_hook.size(), {}}));
            DIST_TRY(tw.write_data(std::as_bytes(std::span(desktop_db_hook))));
            DIST_TRY(tw.end_entry());
            DIST_TRY(tw.begin_entry({"./postrm", tar::EntryType::file, 0755, desktop_db_hook.size(), {}}));
            DIST_TRY(tw.write_data(std::as_bytes(std::span(desktop_db_hook))));
            DIST_TRY(tw.end_entry());
        }
        DIST_TRY(tw.finish());
    }

    // 2. Stream data.tar.zst into a temporary file (bounded memory for multi-GB apps).
    DIST_TRY(fs::create_directories(o.output_file.parent_path().empty() ? stdfs::path(".") : o.output_file.parent_path()));
    const stdfs::path data_tmp = fs::temp_sibling(o.output_file, "data.tar.zst");
    struct CleanFile {
        stdfs::path p;
        ~CleanFile() {
            std::error_code ec;
            if (!p.empty()) stdfs::remove(p, ec);
        }
    } clean_data{data_tmp};

    {
        DIST_ASSIGN(fs::File df, fs::File::open(data_tmp, fs::File::Mode::write_new));
        FileSink fsink(df);
        DIST_ASSIGN(auto z, ZstdCompressSink::create(fsink, o.zstd));
        tar::Writer tw(*z, o.mtime);

        auto add_dir = [&](std::string path) -> Result<> {
            DIST_TRY(tw.begin_entry({std::move(path), tar::EntryType::directory, 0755, 0, {}}));
            return tw.end_entry();
        };
        auto add_text = [&](std::string path, std::string_view text) -> Result<> {
            DIST_TRY(tw.begin_entry({std::move(path), tar::EntryType::file, 0644, text.size(), {}}));
            DIST_TRY(tw.write_data(std::as_bytes(std::span(text))));
            return tw.end_entry();
        };

        const std::string base = "./opt/" + o.app_id;
        DIST_TRY(add_dir("./opt"));
        DIST_TRY(add_dir(base));
        DIST_TRY(add_dir(base + "/state"));
        DIST_TRY(add_text(base + "/state/install.json", state_json));

        std::vector<std::byte> buf(1u << 20);
        for (const auto& it : items) {
            DIST_TRY(cancel.check());
            const std::string p = base + "/" + it.rel;
            DIST_TRY(tw.begin_entry({p, it.type, it.mode, it.size, it.target}));
            if (it.type == tar::EntryType::file) {
                DIST_ASSIGN(fs::File in, fs::File::open(it.source, fs::File::Mode::read));
                std::uint64_t left = it.size;
                while (left > 0) {
                    const auto want = static_cast<std::size_t>(std::min<std::uint64_t>(left, buf.size()));
                    DIST_ASSIGN(const std::size_t n, in.read(std::span(buf).first(want)));
                    if (n == 0) return fail(Errc::state, "input file shrank while creating .deb");
                    DIST_TRY(tw.write_data(std::span(buf).first(n)));
                    left -= n;
                }
            }
            DIST_TRY(tw.end_entry());
        }

        const std::string bin_name = fs::to_utf8(fs::from_utf8(o.entry).stem());
        DIST_TRY(add_dir("./usr"));
        DIST_TRY(add_dir("./usr/bin"));
        if (!o.cli_entry.empty()) {
            DIST_TRY(validate_relative_path(o.cli_entry, "linux"));
            std::error_code cli_ec;
            if (!stdfs::is_regular_file(o.input_dir / fs::from_utf8(o.cli_entry), cli_ec)) {
                return fail(Errc::not_found, "deb: CLI executable not found in input: " + o.cli_entry);
            }
            const std::string cli_bin =
                o.cli_name.empty() ? fs::to_utf8(fs::from_utf8(o.cli_entry).stem()) : o.cli_name;
            if (cli_bin.empty() || cli_bin.find_first_of("/\\") != std::string::npos) {
                return fail(Errc::invalid_argument, "deb: invalid cli_name: " + cli_bin);
            }
            DIST_TRY(tw.begin_entry(
                {"./usr/bin/" + cli_bin, tar::EntryType::symlink, 0777, 0, "/opt/" + o.app_id + "/" + o.cli_entry}));
            DIST_TRY(tw.end_entry());
            if (bin_name != cli_bin) {
                DIST_TRY(tw.begin_entry(
                    {"./usr/bin/" + bin_name, tar::EntryType::symlink, 0777, 0, "/opt/" + o.app_id + "/" + o.entry}));
                DIST_TRY(tw.end_entry());
            }
        } else {
            DIST_TRY(tw.begin_entry(
                {"./usr/bin/" + bin_name, tar::EntryType::symlink, 0777, 0, "/opt/" + o.app_id + "/" + o.entry}));
            DIST_TRY(tw.end_entry());
        }
        DIST_TRY(add_dir("./usr/share"));
        DIST_TRY(add_dir("./usr/share/applications"));
        DIST_TRY(add_text("./usr/share/applications/" + o.app_id + ".desktop", desktop));
        if (!hicolor_rel.empty()) {
            DIST_TRY(add_dir("./usr/share/icons"));
            DIST_TRY(add_dir("./usr/share/icons/hicolor"));
            const auto slash = hicolor_rel.find('/');
            const std::string size_dir = hicolor_rel.substr(0, slash);
            DIST_TRY(add_dir("./usr/share/icons/hicolor/" + size_dir));
            DIST_TRY(add_dir("./usr/share/icons/hicolor/" + size_dir + "/apps"));
            DIST_TRY(add_text("./usr/share/icons/hicolor/" + hicolor_rel, hicolor_bytes));
        }
        DIST_TRY(tw.finish());
        DIST_TRY(df.sync());
        DIST_TRY(df.close());
    }

    // 3. Assemble the ar container atomically.
    const stdfs::path tmp = fs::temp_sibling(o.output_file, "partial");
    CleanFile clean_tmp{tmp};
    DIST_ASSIGN(fs::File out, fs::File::open(tmp, fs::File::Mode::write_new));
    FileSink file_sink(out);
    HashingSink hashed(file_sink);
    const std::string_view ar_magic = "!<arch>\n";
    DIST_TRY(hashed.write(std::as_bytes(std::span(ar_magic))));
    const std::string_view deb_ver = "2.0\n";
    DIST_TRY(write_ar_member(hashed, "debian-binary", o.mtime, std::as_bytes(std::span(deb_ver))));
    DIST_TRY(write_ar_member(hashed, "control.tar.gz", o.mtime, control_mem.bytes));
    DIST_TRY(write_ar_file_member(hashed, "data.tar.zst", o.mtime, data_tmp));
    DIST_TRY(hashed.finish());
    DIST_TRY(out.sync());
    DIST_TRY(out.close());
    DIST_TRY(fs::rename_replace(tmp, o.output_file));
    clean_tmp.p.clear();

    return LinuxPackageResult{o.output_file, hashed.bytes(), crypto::hex(hashed.digest())};
}

}  // namespace distributor::package
