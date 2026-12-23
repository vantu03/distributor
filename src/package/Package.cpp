// SPDX-License-Identifier: MIT
#include "package/Package.hpp"

#include "foundation/Fs.hpp"
#include "package/Signing.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <set>
#include <unordered_set>

namespace distributor::package {

using nlohmann::json;
namespace stdfs = std::filesystem;

namespace {

constexpr std::size_t io_buffer = 1u << 20;

std::string_view type_name(tar::EntryType t) {
    switch (t) {
        case tar::EntryType::file: return "file";
        case tar::EntryType::directory: return "dir";
        case tar::EntryType::symlink: return "symlink";
    }
    return "file";
}

std::string ascii_fold(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string parent_of(std::string_view path) {
    const auto slash = path.rfind('/');
    return slash == std::string_view::npos ? std::string() : std::string(path.substr(0, slash));
}

std::uint32_t sanitize_mode(tar::EntryType type, std::uint32_t mode) {
    if (type == tar::EntryType::directory) return 0755;
    if (type == tar::EntryType::symlink) return 0777;
    return (mode & 0111) != 0 ? 0755u : 0644u;
}

// Lexically resolves a symlink target relative to the link's directory and
// requires the result to stay inside the package root.
Result<> validate_symlink_target(std::string_view link_path, std::string_view target) {
    if (target.empty() || target.size() > 4096 || target.front() == '/' || target.find('\0') != std::string_view::npos ||
        target.find('\\') != std::string_view::npos || (target.size() > 1 && target[1] == ':')) {
        return fail(Errc::unsafe_path, std::format("symlink {} has an unsafe target '{}'", link_path, target));
    }
    std::vector<std::string> stack;
    const std::string parent = parent_of(link_path);
    auto push_parts = [&](std::string_view p) -> bool {
        std::size_t start = 0;
        while (start <= p.size()) {
            const auto end = p.find('/', start);
            const std::string_view part = p.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
            if (part == "..") {
                if (stack.empty()) return false;
                stack.pop_back();
            } else if (!part.empty() && part != ".") {
                stack.emplace_back(part);
            }
            if (end == std::string_view::npos) break;
            start = end + 1;
        }
        return true;
    };
    if (!push_parts(parent) || !push_parts(target)) {
        return fail(Errc::unsafe_path, std::format("symlink {} points outside the package ('{}')", link_path, target));
    }
    return {};
}

Result<json> parse_object(std::string_view text) {
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return fail(Errc::corrupt, "manifest is not a JSON object");
    return j;
}

}  // namespace

std::uint64_t Manifest::total_bytes() const noexcept {
    std::uint64_t total = 0;
    for (const auto& f : files) total += f.size;
    return total;
}

Result<> validate_relative_path(std::string_view path, std::string_view target_os) {
    if (path.empty() || path.size() > 4096) return fail(Errc::unsafe_path, "empty or overlong path");
    if (path.front() == '/' || path.back() == '/') return fail(Errc::unsafe_path, "absolute path: " + std::string(path));
    if (path.find('\0') != std::string_view::npos || path.find('\\') != std::string_view::npos) {
        return fail(Errc::unsafe_path, "invalid character in path: " + std::string(path));
    }
    if (path == manifest_entry || path == ".distributor" || path.starts_with(".distributor/")) {
        return fail(Errc::unsafe_path, "reserved path: " + std::string(path));
    }
    std::size_t start = 0;
    while (start <= path.size()) {
        const auto end = path.find('/', start);
        const std::string_view part = path.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
        if (part.empty() || part == "." || part == ".." || part.size() > 255) {
            return fail(Errc::unsafe_path, "invalid path component in: " + std::string(path));
        }
        for (const char c : part) {
            if (static_cast<unsigned char>(c) < 0x20) return fail(Errc::unsafe_path, "control character in path");
        }
        if (target_os == "windows") {
            if (part.find_first_of("<>:\"|?*") != std::string_view::npos || part.back() == '.' || part.back() == ' ') {
                return fail(Errc::unsafe_path, "path not valid on Windows: " + std::string(path));
            }
            std::string stem = ascii_fold(part.substr(0, part.find('.')));
            static const std::set<std::string> reserved = {"con", "prn", "aux", "nul", "com1", "com2", "com3",
                                                           "com4", "com5", "com6", "com7", "com8", "com9", "lpt1",
                                                           "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9"};
            if (reserved.contains(stem)) return fail(Errc::unsafe_path, "reserved Windows name: " + std::string(path));
        }
        if (end == std::string_view::npos) break;
        start = end + 1;
    }
    return {};
}

std::string serialize_manifest(const Manifest& m) {
    json files = json::array();
    for (const auto& f : m.files) {
        json fj = {{"path", f.path}, {"type", type_name(f.type)}, {"mode", f.mode}};
        if (f.type == tar::EntryType::file) {
            fj["size"] = f.size;
            fj["sha256"] = f.sha256;
        } else if (f.type == tar::EntryType::symlink) {
            fj["target"] = f.target;
        }
        files.push_back(std::move(fj));
    }
    json j = {{"_type", "manifest"},
              {"format_version", manifest_format_version},
              {"app", {{"id", m.app_id}, {"name", m.app_name}, {"version", m.version.to_string()}}},
              {"platform", {{"os", m.os}, {"arch", m.arch}}},
              {"entry", m.entry},
              {"created", platform::format_rfc3339(m.created)},
              {"totals", {{"entries", m.files.size()}, {"bytes", m.total_bytes()}}},
              {"files", files}};
    if (!m.url_schemes.empty()) j["url_schemes"] = m.url_schemes;
    return j.dump(1) + "\n";
}

Result<Manifest> parse_manifest(std::string_view payload) {
    DIST_ASSIGN(const json j, parse_object(payload));
    try {
        if (j.at("_type").get<std::string>() != "manifest") return fail(Errc::corrupt, "not a package manifest");
        if (j.at("format_version").get<int>() != manifest_format_version) {
            return fail(Errc::incompatible, "unsupported package manifest format_version");
        }
        Manifest m;
        const auto& app = j.at("app");
        m.app_id = app.at("id").get<std::string>();
        m.app_name = app.value("name", m.app_id);
        DIST_ASSIGN(m.version, Version::parse(app.at("version").get<std::string>()));
        m.os = j.at("platform").at("os").get<std::string>();
        m.arch = j.at("platform").at("arch").get<std::string>();
        m.entry = j.at("entry").get<std::string>();
        if (const auto us = j.find("url_schemes"); us != j.end() && !us->is_null()) {
            if (!us->is_array()) return fail(Errc::corrupt, "manifest: url_schemes must be an array");
            std::vector<std::string> raw_schemes;
            for (const auto& item : *us) {
                if (!item.is_string()) return fail(Errc::corrupt, "manifest: url_schemes entries must be strings");
                raw_schemes.push_back(item.get<std::string>());
            }
            DIST_ASSIGN(m.url_schemes, normalize_url_schemes(raw_schemes));
        }
        if (const auto c = j.find("created"); c != j.end() && c->is_string()) {
            DIST_ASSIGN(m.created, platform::parse_rfc3339(c->get<std::string>()));
        }
        if (!is_valid_app_id(m.app_id)) return fail(Errc::corrupt, "manifest: invalid app id");
        if (!platform::is_supported_package_arch(m.os, m.arch)) {
            return fail(Errc::corrupt, "manifest: unsupported platform " + m.os + "/" + m.arch);
        }
        const auto& files = j.at("files");
        if (!files.is_array()) return fail(Errc::corrupt, "manifest: files must be an array");
        std::unordered_set<std::string> seen;
        std::unordered_set<std::string> dirs;
        std::unordered_set<std::string> folded;
        const bool case_insensitive = m.os != "linux";
        bool entry_found = false;
        for (const auto& fj : files) {
            FileEntry f;
            f.path = fj.at("path").get<std::string>();
            const std::string type = fj.at("type").get<std::string>();
            f.mode = fj.at("mode").get<std::uint32_t>();
            if (type == "file") {
                f.type = tar::EntryType::file;
                f.size = fj.at("size").get<std::uint64_t>();
                f.sha256 = fj.at("sha256").get<std::string>();
                if (!is_hex_sha256(f.sha256)) return fail(Errc::corrupt, "manifest: invalid sha256 for " + f.path);
            } else if (type == "dir") {
                f.type = tar::EntryType::directory;
            } else if (type == "symlink") {
                f.type = tar::EntryType::symlink;
                f.target = fj.at("target").get<std::string>();
                DIST_TRY(validate_symlink_target(f.path, f.target));
            } else {
                return fail(Errc::unsupported, "manifest: unsupported entry type " + type);
            }
            DIST_TRY(validate_relative_path(f.path, m.os));
            if (f.mode != sanitize_mode(f.type, f.mode)) return fail(Errc::corrupt, "manifest: unexpected mode for " + f.path);
            if (!seen.insert(f.path).second) return fail(Errc::corrupt, "manifest: duplicate path " + f.path);
            if (case_insensitive && !folded.insert(ascii_fold(f.path)).second) {
                return fail(Errc::unsafe_path, "manifest: case-insensitive path collision " + f.path);
            }
            // Every parent must be a directory declared earlier: no entry can be
            // reached through a symlink or a file.
            if (const std::string parent = parent_of(f.path); !parent.empty() && !dirs.contains(parent)) {
                return fail(Errc::unsafe_path, "manifest: parent of " + f.path + " is not a declared directory");
            }
            if (f.type == tar::EntryType::directory) dirs.insert(f.path);
            if (f.path == m.entry && f.type == tar::EntryType::file) entry_found = true;
            m.files.push_back(std::move(f));
        }
        if (!entry_found) return fail(Errc::corrupt, "manifest: entry executable '" + m.entry + "' is not a file in the package");
        return m;
    } catch (const json::exception& e) {
        return fail(Errc::corrupt, std::string("manifest: ") + e.what());
    }
}

// ---------------------------------------------------------------------------
// Creation
// ---------------------------------------------------------------------------

namespace {

Result<std::vector<FileEntry>> scan_tree(const stdfs::path& root, std::string_view os) {
    std::vector<FileEntry> entries;
    std::error_code ec;
    if (!stdfs::is_directory(root, ec)) return fail(Errc::not_found, "input directory not found: " + fs::to_utf8(root));
    stdfs::recursive_directory_iterator it(root, stdfs::directory_options::none, ec);
    if (ec) return fail_system(ec, "scan " + fs::to_utf8(root));
    for (; it != stdfs::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) return fail_system(ec, "scan " + fs::to_utf8(root));
        const stdfs::path& p = it->path();
        FileEntry f;
        f.path = fs::to_utf8(p.lexically_relative(root));
        DIST_TRY(validate_relative_path(f.path, os));
        const auto st = it->symlink_status(ec);
        if (ec) return fail_system(ec, "stat " + fs::to_utf8(p));
        if (stdfs::is_symlink(st)) {
            if (os == "windows") {
                return fail(Errc::unsupported, "symbolic links are not supported in Windows packages: " + f.path);
            }
            f.type = tar::EntryType::symlink;
            f.target = fs::to_utf8(stdfs::read_symlink(p, ec));
            if (ec) return fail_system(ec, "readlink " + fs::to_utf8(p));
            DIST_TRY(validate_symlink_target(f.path, f.target));
            it.disable_recursion_pending();
        } else if (stdfs::is_directory(st)) {
            f.type = tar::EntryType::directory;
        } else if (stdfs::is_regular_file(st)) {
            f.type = tar::EntryType::file;
            f.size = stdfs::file_size(p, ec);
            if (ec) return fail_system(ec, "stat " + fs::to_utf8(p));
            DIST_ASSIGN(const std::uint32_t perms, fs::get_permissions(p));
            f.mode = perms;
        } else {
            return fail(Errc::unsupported, "unsupported file type (device, socket or FIFO): " + f.path);
        }
        f.mode = sanitize_mode(f.type, f.mode);
        entries.push_back(std::move(f));
    }
    std::ranges::sort(entries, [](const FileEntry& a, const FileEntry& b) { return a.path < b.path; });
    return entries;
}

}  // namespace

Result<PackResult> create_package(const PackOptions& o, const crypto::SecretKey& release_key, const CancelToken& cancel) {
    if (!is_valid_app_id(o.app_id)) return fail(Errc::invalid_argument, "invalid app id: " + o.app_id);
    if (!platform::is_supported_package_arch(o.os, o.arch)) {
        return fail(Errc::invalid_argument, "unsupported target " + o.os + "/" + o.arch);
    }
    Manifest m;
    m.app_id = o.app_id;
    m.app_name = o.app_name.empty() ? o.app_id : o.app_name;
    m.version = o.version;
    m.os = o.os;
    m.arch = o.arch;
    m.entry = o.entry;
    DIST_ASSIGN(m.url_schemes, normalize_url_schemes(o.url_schemes));
    m.created = o.mtime;
    DIST_ASSIGN(m.files, scan_tree(o.input_dir, o.os));
    if (m.files.empty()) return fail(Errc::invalid_argument, "input directory is empty");

    // Hash pass. The write pass re-hashes and fails if inputs changed.
    const std::uint64_t total = m.total_bytes();
    std::uint64_t done = 0;
    for (auto& f : m.files) {
        DIST_TRY(cancel.check());
        if (f.type != tar::EntryType::file) continue;
        DIST_ASSIGN(const auto digest, crypto::sha256_file(o.input_dir / fs::from_utf8(f.path)));
        f.sha256 = crypto::hex(digest);
        done += f.size;
        if (o.progress) o.progress(done / 2, total);
    }
    // Validates entry/parents exactly like a consumer would.
    const std::string manifest_json = serialize_manifest(m);
    DIST_TRY(parse_manifest(manifest_json));
    const std::string envelope = sign_envelope(payload_type_manifest, manifest_json, {&release_key});

    DIST_TRY(fs::create_directories(o.output_file.parent_path().empty() ? stdfs::path(".") : o.output_file.parent_path()));
    const stdfs::path tmp = fs::temp_sibling(o.output_file, "partial");
    auto written = [&]() -> Result<PackResult> {
        DIST_ASSIGN(fs::File out, fs::File::open(tmp, fs::File::Mode::write_new));
        FileSink file_sink(out);
        HashingSink hashed(file_sink);
        DIST_ASSIGN(auto zstd, ZstdCompressSink::create(hashed, o.zstd));
        tar::Writer tw(*zstd, o.mtime);

        tar::Entry me{std::string(manifest_entry), tar::EntryType::file, 0644, envelope.size(), {}};
        DIST_TRY(tw.begin_entry(me));
        DIST_TRY(tw.write_data(std::as_bytes(std::span(envelope))));
        DIST_TRY(tw.end_entry());

        std::vector<std::byte> buffer(io_buffer);
        std::uint64_t written_bytes = 0;
        for (const auto& f : m.files) {
            DIST_TRY(cancel.check());
            tar::Entry e{f.path, f.type, f.mode, f.size, f.target};
            DIST_TRY(tw.begin_entry(e));
            if (f.type == tar::EntryType::file) {
                DIST_ASSIGN(fs::File in, fs::File::open(o.input_dir / fs::from_utf8(f.path), fs::File::Mode::read));
                crypto::Sha256 h;
                std::uint64_t left = f.size;
                while (left > 0) {
                    const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(left, buffer.size()));
                    DIST_ASSIGN(const std::size_t n, in.read(std::span(buffer).first(want)));
                    if (n == 0) return fail(Errc::state, "input file shrank while packaging: " + f.path);
                    h.update(std::span(buffer).first(n));
                    DIST_TRY(tw.write_data(std::span(buffer).first(n)));
                    left -= n;
                    written_bytes += n;
                    if (o.progress) o.progress(total / 2 + written_bytes / 2, total);
                }
                std::array<std::byte, 1> probe{};
                DIST_ASSIGN(const std::size_t extra, in.read(probe));
                if (extra != 0 || crypto::hex(h.finish()) != f.sha256) {
                    return fail(Errc::state, "input file changed while packaging: " + f.path);
                }
            }
            DIST_TRY(tw.end_entry());
        }
        DIST_TRY(tw.finish());
        DIST_TRY(out.sync());
        DIST_TRY(out.close());
        PackResult r;
        r.size = hashed.bytes();
        r.sha256 = crypto::hex(hashed.digest());
        return r;
    }();
    if (!written) {
        std::error_code ignored;
        stdfs::remove(tmp, ignored);
        return written;
    }
    DIST_TRY(fs::rename_replace(tmp, o.output_file));
    written->file = o.output_file;
    written->manifest = std::move(m);
    if (o.progress) o.progress(total, total);
    return written;
}

Result<PackResult> create_portable_archive(const stdfs::path& input_dir, const stdfs::path& output_file,
                                           std::string_view top_dir, std::string_view os, const ZstdOptions& zstd,
                                           std::int64_t mtime, const CancelToken& cancel) {
    DIST_TRY(validate_relative_path(top_dir, os));
    DIST_ASSIGN(const auto entries, scan_tree(input_dir, os));
    const stdfs::path tmp = fs::temp_sibling(output_file, "partial");
    auto written = [&]() -> Result<PackResult> {
        DIST_ASSIGN(fs::File out, fs::File::open(tmp, fs::File::Mode::write_new));
        FileSink file_sink(out);
        HashingSink hashed(file_sink);
        DIST_ASSIGN(auto z, ZstdCompressSink::create(hashed, zstd));
        tar::Writer tw(*z, mtime);
        DIST_TRY(tw.begin_entry({std::string(top_dir), tar::EntryType::directory, 0755, 0, {}}));
        DIST_TRY(tw.end_entry());
        std::vector<std::byte> buffer(io_buffer);
        for (const auto& f : entries) {
            DIST_TRY(cancel.check());
            DIST_TRY(tw.begin_entry({std::string(top_dir) + "/" + f.path, f.type, f.mode, f.size, f.target}));
            if (f.type == tar::EntryType::file) {
                DIST_ASSIGN(fs::File in, fs::File::open(input_dir / fs::from_utf8(f.path), fs::File::Mode::read));
                std::uint64_t left = f.size;
                while (left > 0) {
                    const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(left, buffer.size()));
                    DIST_ASSIGN(const std::size_t n, in.read(std::span(buffer).first(want)));
                    if (n == 0) return fail(Errc::state, "input file shrank while packaging: " + f.path);
                    DIST_TRY(tw.write_data(std::span(buffer).first(n)));
                    left -= n;
                }
            }
            DIST_TRY(tw.end_entry());
        }
        DIST_TRY(tw.finish());
        DIST_TRY(out.sync());
        DIST_TRY(out.close());
        PackResult r;
        r.size = hashed.bytes();
        r.sha256 = crypto::hex(hashed.digest());
        return r;
    }();
    if (!written) {
        std::error_code ignored;
        stdfs::remove(tmp, ignored);
        return written;
    }
    DIST_TRY(fs::rename_replace(tmp, output_file));
    written->file = output_file;
    return written;
}

// ---------------------------------------------------------------------------
// Reading and extraction
// ---------------------------------------------------------------------------

namespace {

struct OpenPackage {
    fs::File file;
    std::unique_ptr<FileSource> raw;
    std::unique_ptr<ZstdDecompressSource> zstd;
    std::unique_ptr<tar::Reader> tar;
    Manifest manifest;
};

Result<std::unique_ptr<OpenPackage>> open_package(const stdfs::path& path, const Root& root) {
    auto pkg = std::make_unique<OpenPackage>();
    DIST_ASSIGN(pkg->file, fs::File::open(path, fs::File::Mode::read));
    pkg->raw = std::make_unique<FileSource>(pkg->file);
    DIST_ASSIGN(pkg->zstd, ZstdDecompressSource::create(*pkg->raw));
    pkg->tar = std::make_unique<tar::Reader>(*pkg->zstd);
    tar::Entry first;
    DIST_ASSIGN(const bool has, pkg->tar->next(first));
    if (!has || first.path != manifest_entry || first.type != tar::EntryType::file) {
        return fail(Errc::corrupt, "package does not start with a signed manifest");
    }
    if (first.size > (64u << 20)) return fail(Errc::limit_exceeded, "package manifest too large");
    std::string envelope(static_cast<std::size_t>(first.size), '\0');
    std::span<std::byte> out = std::as_writable_bytes(std::span(envelope));
    while (!out.empty()) {
        DIST_ASSIGN(const std::size_t n, pkg->tar->read_data(out));
        if (n == 0) return fail(Errc::corrupt, "truncated package manifest");
        out = out.subspan(n);
    }
    DIST_ASSIGN(const Envelope env, parse_envelope(envelope, 48u << 20));
    if (auto ok = verify_threshold(env, payload_type_manifest, root.keys, root.release.key_ids, root.release.threshold);
        !ok) {
        return rethrow(ok.error(), "package manifest");
    }
    DIST_ASSIGN(pkg->manifest, parse_manifest(env.payload));
    if (pkg->manifest.app_id != root.app_id) {
        return fail(Errc::untrusted, "package is for '" + pkg->manifest.app_id + "', trusted root is for '" + root.app_id + "'");
    }
    return pkg;
}

Result<> check_identity(const Manifest& m, const ExpectedIdentity& e) {
    if (!e.app_id.empty() && m.app_id != e.app_id) return fail(Errc::untrusted, "package application id mismatch");
    if (!e.os.empty() && m.os != e.os) return fail(Errc::incompatible, "package is for OS " + m.os + ", expected " + e.os);
    if (!e.arch.empty() && m.arch != e.arch) {
        return fail(Errc::incompatible, "package is for architecture " + m.arch + ", expected " + e.arch);
    }
    if (e.version && m.version != *e.version) {
        return fail(Errc::untrusted, "package version " + m.version.to_string() + " does not match the release metadata " +
                                         e.version->to_string());
    }
    return {};
}

Result<> make_symlink(const stdfs::path& link, std::string_view target) {
    std::error_code ec;
    stdfs::create_symlink(fs::from_utf8(target), link, ec);
    if (ec) return fail_system(ec, "symlink " + fs::to_utf8(link));
    return {};
}

}  // namespace

Result<Manifest> read_manifest(const stdfs::path& package, const Root& root) {
    DIST_ASSIGN(auto pkg, open_package(package, root));
    return std::move(pkg->manifest);
}

Result<Manifest> extract_package(const stdfs::path& package, const stdfs::path& destination, const Root& root,
                                 const ExpectedIdentity& expect, const ProgressFn& progress, const CancelToken& cancel,
                                 const ExtractLimits& limits) {
    DIST_ASSIGN(auto pkg, open_package(package, root));
    const Manifest& m = pkg->manifest;
    DIST_TRY(check_identity(m, expect));
    const std::uint64_t total = m.total_bytes();
    if (total > limits.max_total_bytes || m.files.size() > limits.max_entries) {
        return fail(Errc::limit_exceeded, std::format("package declares {} bytes in {} entries, above the limits", total,
                                                      m.files.size()));
    }

    DIST_TRY(fs::create_private_directory(destination));
    auto extracted = [&]() -> Result<> {
        std::vector<std::byte> buffer(io_buffer);
        std::uint64_t done = 0;
        if (progress) progress(0, total);
        for (const auto& f : m.files) {
            DIST_TRY(cancel.check());
            tar::Entry e;
            DIST_ASSIGN(const bool has, pkg->tar->next(e));
            if (!has) return fail(Errc::corrupt, "package ends before " + f.path);
            if (e.path != f.path || e.type != f.type || (f.type == tar::EntryType::file && e.size != f.size) ||
                (f.type == tar::EntryType::symlink && e.link_target != f.target)) {
                return fail(Errc::corrupt, "package entry '" + e.path + "' does not match the signed manifest");
            }
            const stdfs::path target = destination / fs::from_utf8(f.path);
            switch (f.type) {
                case tar::EntryType::directory: {
                    std::error_code ec;
                    if (!stdfs::create_directory(target, ec) || ec) {
                        return ec ? fail_system(ec, "mkdir " + f.path)
                                  : fail(Errc::unsafe_path, "directory already exists: " + f.path);
                    }
                    break;
                }
                case tar::EntryType::symlink:
                    DIST_TRY(make_symlink(target, f.target));
                    break;
                case tar::EntryType::file: {
                    DIST_ASSIGN(fs::File out, fs::File::open(target, fs::File::Mode::write_new, f.mode & 0111));
                    crypto::Sha256 h;
                    for (;;) {
                        DIST_TRY(cancel.check());
                        DIST_ASSIGN(const std::size_t n, pkg->tar->read_data(buffer));
                        if (n == 0) break;
                        h.update(std::span(buffer).first(n));
                        DIST_TRY(out.write_all(std::span(buffer).first(n)));
                        done += n;
                        if (progress) progress(done, total);
                    }
                    if (crypto::hex(h.finish()) != f.sha256) {
                        return fail(Errc::hash_mismatch, "content of " + f.path + " does not match the signed manifest");
                    }
                    DIST_TRY(out.sync());
                    DIST_TRY(out.close());
                    DIST_TRY(fs::set_permissions(target, f.mode));
                    break;
                }
            }
        }
        if (progress && done < total) progress(total, total);
        tar::Entry trailing;
        DIST_ASSIGN(const bool extra, pkg->tar->next(trailing));
        if (extra) return fail(Errc::corrupt, "package contains entries not listed in the manifest: " + trailing.path);
        // Trailing bytes after the tar end marker are not allowed either.
        std::array<std::byte, 512> probe{};
        DIST_ASSIGN(const std::size_t rest, pkg->zstd->read(probe));
        if (rest != 0) return fail(Errc::corrupt, "unexpected data after the archive end");
        for (const auto& f : m.files) {
            if (f.type == tar::EntryType::directory) {
                DIST_TRY(fs::set_permissions(destination / fs::from_utf8(f.path), 0755));
            }
        }
        DIST_TRY(fs::set_permissions(destination, 0755));
        return fs::sync_directory(destination);
    }();
    if (!extracted) {
        (void)fs::remove_all(destination);
        return std::unexpected(extracted.error());
    }
    return pkg->manifest;
}

Result<> verify_tree(const stdfs::path& root_dir, const Manifest& m) {
    for (const auto& f : m.files) {
        const stdfs::path p = root_dir / fs::from_utf8(f.path);
        std::error_code ec;
        const auto st = stdfs::symlink_status(p, ec);
        if (ec) return fail(Errc::corrupt, "missing " + f.path);
        switch (f.type) {
            case tar::EntryType::directory:
                if (!stdfs::is_directory(st)) return fail(Errc::corrupt, f.path + " is not a directory");
                break;
            case tar::EntryType::symlink:
                if (!stdfs::is_symlink(st) || fs::to_utf8(stdfs::read_symlink(p, ec)) != f.target) {
                    return fail(Errc::corrupt, f.path + " is not the expected symlink");
                }
                break;
            case tar::EntryType::file: {
                if (!stdfs::is_regular_file(st)) return fail(Errc::corrupt, f.path + " is not a regular file");
                DIST_ASSIGN(const auto digest, crypto::sha256_file(p));
                if (crypto::hex(digest) != f.sha256) return fail(Errc::hash_mismatch, f.path + " was modified");
                break;
            }
        }
    }
    return {};
}

}  // namespace distributor::package
