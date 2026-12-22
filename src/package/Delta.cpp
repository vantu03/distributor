// SPDX-License-Identifier: MIT
#include "package/Delta.hpp"

#include "foundation/Fs.hpp"
#include "package/Signing.hpp"
#include "package/Streams.hpp"
#include "package/Tar.hpp"

#include <nlohmann/json.hpp>
#include <zstd.h>

#include <algorithm>
#include <array>
#include <format>
#include <map>
#include <unordered_map>

namespace distributor::package {

using nlohmann::json;
namespace stdfs = std::filesystem;

namespace {

constexpr std::size_t io_buffer = 1u << 20;

std::string_view op_name(DeltaOp op) {
    switch (op) {
        case DeltaOp::copy: return "copy";
        case DeltaOp::patch: return "patch";
        case DeltaOp::full: return "full";
        case DeltaOp::dir: return "dir";
        case DeltaOp::symlink: return "symlink";
    }
    return "full";
}

struct ScopedDir {
    stdfs::path path;
    ~ScopedDir() {
        if (!path.empty()) (void)fs::remove_all(path);
    }
};

Result<stdfs::path> make_temp_dir(std::string_view tag) {
    std::array<std::uint8_t, 6> r{};
    crypto::random_bytes(r);
    std::error_code ec;
    const stdfs::path p = stdfs::temp_directory_path(ec) /
                          fs::from_utf8(std::format("distributor-{}-{}", tag, crypto::hex(r)));
    if (ec) return fail_system(ec, "temp_directory_path");
    return p;
}

// Compresses `target` using `source` as a Zstandard raw prefix dictionary.
Result<std::vector<std::byte>> make_zstd_patch(std::span<const std::byte> source, std::span<const std::byte> target,
                                               int level) {
    struct Ctx {
        ZSTD_CCtx* p = ZSTD_createCCtx();
        ~Ctx() { ZSTD_freeCCtx(p); }
    } ctx;
    if (!ctx.p) return fail(Errc::internal, "ZSTD_createCCtx failed");
    auto check = [](std::size_t rc, std::string_view w) -> Result<> {
        if (ZSTD_isError(rc)) return fail(Errc::corrupt, std::format("zstd delta {}: {}", w, ZSTD_getErrorName(rc)));
        return {};
    };
    DIST_TRY(check(ZSTD_CCtx_setParameter(ctx.p, ZSTD_c_compressionLevel, level), "level"));
    DIST_TRY(check(ZSTD_CCtx_setParameter(ctx.p, ZSTD_c_checksumFlag, 1), "checksum"));
    DIST_TRY(check(ZSTD_CCtx_setParameter(ctx.p, ZSTD_c_enableLongDistanceMatching, 1), "ldm"));
    DIST_TRY(check(ZSTD_CCtx_setParameter(ctx.p, ZSTD_c_windowLog, zstd_window_log_max), "window"));
    DIST_TRY(check(ZSTD_CCtx_refPrefix(ctx.p, source.data(), source.size()), "refPrefix"));

    std::vector<std::byte> out(ZSTD_compressBound(target.size()));
    const std::size_t written = ZSTD_compress2(ctx.p, out.data(), out.size(), target.data(), target.size());
    DIST_TRY(check(written, "compress2"));
    out.resize(written);
    return out;
}

// Applies a Zstandard prefix patch streaming directly to `out_file`, verifying
// exact target size and SHA-256 without buffering the output file in RAM.
Result<> apply_zstd_patch_stream(std::span<const std::byte> source, std::span<const std::byte> patch,
                                 fs::File& out_file, std::uint64_t expected_size, std::string_view expected_sha256) {
    struct Ctx {
        ZSTD_DCtx* p = ZSTD_createDCtx();
        ~Ctx() { ZSTD_freeDCtx(p); }
    } ctx;
    if (!ctx.p) return fail(Errc::internal, "ZSTD_createDCtx failed");
    auto check = [](std::size_t rc, std::string_view w) -> Result<> {
        if (ZSTD_isError(rc)) return fail(Errc::corrupt, std::format("zstd patch {}: {}", w, ZSTD_getErrorName(rc)));
        return {};
    };
    DIST_TRY(check(ZSTD_DCtx_setParameter(ctx.p, ZSTD_d_windowLogMax, zstd_window_log_max), "window"));
    DIST_TRY(check(ZSTD_DCtx_refPrefix(ctx.p, source.data(), source.size()), "refPrefix"));

    ZSTD_inBuffer in{patch.data(), patch.size(), 0};
    std::vector<std::byte> buf(ZSTD_DStreamOutSize());
    crypto::Sha256 hash;
    std::uint64_t written = 0;
    std::size_t last_rc = 1;
    while (in.pos < in.size) {
        ZSTD_outBuffer out{buf.data(), buf.size(), 0};
        last_rc = ZSTD_decompressStream(ctx.p, &out, &in);
        DIST_TRY(check(last_rc, "decompress"));
        if (out.pos > 0) {
            if (written + out.pos > expected_size) {
                return fail(Errc::limit_exceeded, "delta patch expanded beyond declared target size");
            }
            const auto span = std::span(buf).first(out.pos);
            hash.update(span);
            DIST_TRY(out_file.write_all(span));
            written += out.pos;
        }
        if (last_rc == 0 && in.pos < in.size) {
            return fail(Errc::corrupt, "unexpected trailing data in delta patch");
        }
    }
    if (last_rc != 0) return fail(Errc::corrupt, "truncated delta patch frame");
    if (written != expected_size) {
        return fail(Errc::corrupt, std::format("delta patch produced {} bytes, expected {}", written, expected_size));
    }
    if (crypto::hex(hash.finish()) != expected_sha256) {
        return fail(Errc::hash_mismatch, "patched file content does not match signed delta manifest");
    }
    return {};
}

Result<std::vector<std::byte>> read_regular_file_bytes(const stdfs::path& p, std::uint64_t expected_size,
                                                       std::string_view expected_sha256) {
    std::error_code ec;
    const auto st = stdfs::symlink_status(p, ec);
    if (ec || !stdfs::is_regular_file(st)) return fail(Errc::corrupt, "source file missing or not regular: " + fs::to_utf8(p));
    DIST_ASSIGN(fs::File f, fs::File::open(p, fs::File::Mode::read));
    DIST_ASSIGN(const std::uint64_t size, f.size());
    if (size != expected_size) {
        return fail(Errc::hash_mismatch, std::format("source file {} size {} != expected {}", fs::to_utf8(p), size, expected_size));
    }
    std::vector<std::byte> data(static_cast<std::size_t>(size));
    DIST_TRY(f.read_exact(data));
    crypto::Sha256 h;
    h.update(data);
    if (crypto::hex(h.finish()) != expected_sha256) {
        return fail(Errc::hash_mismatch, "source file was modified: " + fs::to_utf8(p));
    }
    return data;
}

}  // namespace

Manifest DeltaManifest::to_target_manifest() const {
    Manifest m;
    m.app_id = app_id;
    m.app_name = app_name;
    m.version = to_version;
    m.os = os;
    m.arch = arch;
    m.entry = entry;
    m.created = created;
    for (const auto& e : entries) {
        FileEntry f;
        f.path = e.path;
        f.mode = e.mode;
        switch (e.op) {
            case DeltaOp::dir: f.type = tar::EntryType::directory; break;
            case DeltaOp::symlink:
                f.type = tar::EntryType::symlink;
                f.target = e.target;
                break;
            case DeltaOp::copy:
            case DeltaOp::patch:
            case DeltaOp::full:
                f.type = tar::EntryType::file;
                f.size = e.size;
                f.sha256 = e.sha256;
                break;
        }
        m.files.push_back(std::move(f));
    }
    return m;
}

std::string serialize_delta_manifest(const DeltaManifest& dm) {
    json entries = json::array();
    for (const auto& e : dm.entries) {
        json ej = {{"path", e.path}, {"op", op_name(e.op)}, {"mode", e.mode}};
        switch (e.op) {
            case DeltaOp::dir: break;
            case DeltaOp::symlink: ej["target"] = e.target; break;
            case DeltaOp::copy:
                ej["source_path"] = e.source_path;
                ej["size"] = e.size;
                ej["sha256"] = e.sha256;
                break;
            case DeltaOp::patch:
                ej["source_path"] = e.source_path;
                ej["source_size"] = e.source_size;
                ej["source_sha256"] = e.source_sha256;
                ej["size"] = e.size;
                ej["sha256"] = e.sha256;
                ej["patch_size"] = e.patch_size;
                break;
            case DeltaOp::full:
                ej["size"] = e.size;
                ej["sha256"] = e.sha256;
                break;
        }
        entries.push_back(std::move(ej));
    }
    const json j = {{"_type", "delta"},
                    {"format_version", delta_format_version},
                    {"app", {{"id", dm.app_id}, {"name", dm.app_name}, {"version", dm.to_version.to_string()}}},
                    {"from_version", dm.from_version.to_string()},
                    {"platform", {{"os", dm.os}, {"arch", dm.arch}}},
                    {"entry", dm.entry},
                    {"created", platform::format_rfc3339(dm.created)},
                    {"entries", entries}};
    return j.dump(1) + "\n";
}

Result<DeltaManifest> parse_delta_manifest(std::string_view payload) {
    const json j = json::parse(payload, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return fail(Errc::corrupt, "delta manifest is not a JSON object");
    try {
        if (j.at("_type").get<std::string>() != "delta") return fail(Errc::corrupt, "not a delta manifest");
        if (j.at("format_version").get<int>() != delta_format_version) {
            return fail(Errc::incompatible, "unsupported delta format_version");
        }
        DeltaManifest dm;
        const auto& app = j.at("app");
        dm.app_id = app.at("id").get<std::string>();
        dm.app_name = app.value("name", dm.app_id);
        DIST_ASSIGN(dm.to_version, Version::parse(app.at("version").get<std::string>()));
        DIST_ASSIGN(dm.from_version, Version::parse(j.at("from_version").get<std::string>()));
        dm.os = j.at("platform").at("os").get<std::string>();
        dm.arch = j.at("platform").at("arch").get<std::string>();
        dm.entry = j.at("entry").get<std::string>();
        if (const auto c = j.find("created"); c != j.end() && c->is_string()) {
            DIST_ASSIGN(dm.created, platform::parse_rfc3339(c->get<std::string>()));
        }
        const auto& entries = j.at("entries");
        if (!entries.is_array()) return fail(Errc::corrupt, "delta manifest: entries must be an array");
        for (const auto& ej : entries) {
            DeltaEntry e;
            e.path = ej.at("path").get<std::string>();
            e.mode = ej.at("mode").get<std::uint32_t>();
            const std::string op = ej.at("op").get<std::string>();
            if (op == "dir") {
                e.op = DeltaOp::dir;
            } else if (op == "symlink") {
                e.op = DeltaOp::symlink;
                e.target = ej.at("target").get<std::string>();
            } else if (op == "copy") {
                e.op = DeltaOp::copy;
                e.source_path = ej.at("source_path").get<std::string>();
                e.size = ej.at("size").get<std::uint64_t>();
                e.sha256 = ej.at("sha256").get<std::string>();
                DIST_TRY(validate_relative_path(e.source_path, dm.os));
            } else if (op == "patch") {
                e.op = DeltaOp::patch;
                e.source_path = ej.at("source_path").get<std::string>();
                e.source_size = ej.at("source_size").get<std::uint64_t>();
                e.source_sha256 = ej.at("source_sha256").get<std::string>();
                e.size = ej.at("size").get<std::uint64_t>();
                e.sha256 = ej.at("sha256").get<std::string>();
                e.patch_size = ej.at("patch_size").get<std::uint64_t>();
                DIST_TRY(validate_relative_path(e.source_path, dm.os));
                if (!is_hex_sha256(e.source_sha256)) return fail(Errc::corrupt, "delta: invalid source_sha256");
            } else if (op == "full") {
                e.op = DeltaOp::full;
                e.size = ej.at("size").get<std::uint64_t>();
                e.sha256 = ej.at("sha256").get<std::string>();
            } else {
                return fail(Errc::unsupported, "delta: unknown op " + op);
            }
            dm.entries.push_back(std::move(e));
        }
        // Validate the entire reconstructed target tree using the strict full-manifest validator.
        DIST_TRY(parse_manifest(serialize_manifest(dm.to_target_manifest())));
        return dm;
    } catch (const json::exception& e) {
        return fail(Errc::corrupt, std::string("delta manifest: ") + e.what());
    }
}

Result<DeltaResult> create_delta(const DeltaOptions& o, const crypto::SecretKey& release_key,
                                 const CancelToken& cancel) {
    DIST_ASSIGN(const stdfs::path work, make_temp_dir("delta"));
    ScopedDir cleanup{work};
    DIST_TRY(fs::create_private_directory(work));
    const stdfs::path from_dir = work / "from";
    const stdfs::path to_dir = work / "to";
    const stdfs::path patch_dir = work / "patches";
    DIST_TRY(fs::create_directories(patch_dir));

    DIST_ASSIGN(const Manifest from_m, extract_package(o.from_package, from_dir, o.root, {}, nullptr, cancel));
    DIST_ASSIGN(const Manifest to_m, extract_package(o.to_package, to_dir, o.root,
                                                     {from_m.app_id, from_m.os, from_m.arch, {}}, nullptr, cancel));
    if (from_m.version == to_m.version) {
        return fail(Errc::invalid_argument, "from and to packages have the same version " + from_m.version.to_string());
    }

    std::unordered_map<std::string, const FileEntry*> by_path;
    std::unordered_map<std::string, const FileEntry*> by_hash;
    for (const auto& f : from_m.files) {
        if (f.type == tar::EntryType::file) {
            by_path.emplace(f.path, &f);
            by_hash.try_emplace(f.sha256, &f);
        }
    }

    DeltaManifest dm;
    dm.app_id = to_m.app_id;
    dm.app_name = to_m.app_name;
    dm.from_version = from_m.version;
    dm.to_version = to_m.version;
    dm.os = to_m.os;
    dm.arch = to_m.arch;
    dm.entry = to_m.entry;
    dm.created = o.mtime;

    DeltaResult res;
    std::map<std::string, stdfs::path> patch_files;
    std::size_t idx_counter = 0;

    for (const auto& f : to_m.files) {
        DIST_TRY(cancel.check());
        DeltaEntry de;
        de.path = f.path;
        de.mode = f.mode;
        if (f.type == tar::EntryType::directory) {
            de.op = DeltaOp::dir;
            dm.entries.push_back(std::move(de));
            continue;
        }
        if (f.type == tar::EntryType::symlink) {
            de.op = DeltaOp::symlink;
            de.target = f.target;
            dm.entries.push_back(std::move(de));
            continue;
        }
        de.size = f.size;
        de.sha256 = f.sha256;

        // 1. Exact content match (same path preferred, else renamed copy).
        const auto same = by_path.find(f.path);
        if (same != by_path.end() && same->second->sha256 == f.sha256) {
            de.op = DeltaOp::copy;
            de.source_path = same->second->path;
            res.copied_files++;
            dm.entries.push_back(std::move(de));
            continue;
        }
        if (const auto moved = by_hash.find(f.sha256); moved != by_hash.end()) {
            de.op = DeltaOp::copy;
            de.source_path = moved->second->path;
            res.copied_files++;
            dm.entries.push_back(std::move(de));
            continue;
        }

        // 2. Modified file at the same path within the bounded memory limit.
        bool patched = false;
        if (same != by_path.end() && f.size >= 4096 && same->second->size > 0 &&
            same->second->size <= o.max_patch_file_bytes && f.size <= o.max_patch_file_bytes) {
            auto src_bytes = read_regular_file_bytes(from_dir / fs::from_utf8(same->second->path), same->second->size,
                                                     same->second->sha256);
            auto dst_bytes = read_regular_file_bytes(to_dir / fs::from_utf8(f.path), f.size, f.sha256);
            if (src_bytes && dst_bytes) {
                auto patch = make_zstd_patch(*src_bytes, *dst_bytes, o.zstd.level);
                auto plain = make_zstd_patch({}, *dst_bytes, o.zstd.level);
                if (patch && plain && patch->size() + 128 < plain->size()) {
                    const stdfs::path pf = patch_dir / std::format("{}.patch", idx_counter++);
                    DIST_ASSIGN(fs::File out, fs::File::open(pf, fs::File::Mode::write_new));
                    DIST_TRY(out.write_all(*patch));
                    DIST_TRY(out.close());
                    de.op = DeltaOp::patch;
                    de.source_path = same->second->path;
                    de.source_size = same->second->size;
                    de.source_sha256 = same->second->sha256;
                    de.patch_size = patch->size();
                    patch_files.emplace(f.path, pf);
                    res.patched_files++;
                    patched = true;
                }
            }
        }
        if (!patched) {
            de.op = DeltaOp::full;
            res.full_files++;
        }
        dm.entries.push_back(std::move(de));
    }

    const std::string dm_json = serialize_delta_manifest(dm);
    DIST_TRY(parse_delta_manifest(dm_json));
    const std::string env = sign_envelope(payload_type_delta, dm_json, {&release_key});

    DIST_TRY(fs::create_directories(o.output_file.parent_path().empty() ? stdfs::path(".") : o.output_file.parent_path()));
    const stdfs::path tmp = fs::temp_sibling(o.output_file, "partial");
    auto written = [&]() -> Result<std::pair<std::uint64_t, std::string>> {
        DIST_ASSIGN(fs::File out, fs::File::open(tmp, fs::File::Mode::write_new));
        FileSink file_sink(out);
        HashingSink hashed(file_sink);
        DIST_ASSIGN(auto zstd, ZstdCompressSink::create(hashed, o.zstd));
        tar::Writer tw(*zstd, o.mtime);

        DIST_TRY(tw.begin_entry({std::string(delta_manifest_entry), tar::EntryType::file, 0644, env.size(), {}}));
        DIST_TRY(tw.write_data(std::as_bytes(std::span(env))));
        DIST_TRY(tw.end_entry());

        std::vector<std::byte> buf(io_buffer);
        for (const auto& de : dm.entries) {
            DIST_TRY(cancel.check());
            if (de.op != DeltaOp::patch && de.op != DeltaOp::full) continue;
            const stdfs::path src = de.op == DeltaOp::patch ? patch_files.at(de.path) : (to_dir / fs::from_utf8(de.path));
            const std::uint64_t payload_size = de.op == DeltaOp::patch ? de.patch_size : de.size;
            DIST_TRY(tw.begin_entry({de.path, tar::EntryType::file, 0644, payload_size, {}}));
            DIST_ASSIGN(fs::File in, fs::File::open(src, fs::File::Mode::read));
            std::uint64_t left = payload_size;
            while (left > 0) {
                const auto want = static_cast<std::size_t>(std::min<std::uint64_t>(left, buf.size()));
                DIST_ASSIGN(const std::size_t n, in.read(std::span(buf).first(want)));
                if (n == 0) return fail(Errc::corrupt, "short read building delta");
                DIST_TRY(tw.write_data(std::span(buf).first(n)));
                left -= n;
            }
            DIST_TRY(tw.end_entry());
        }
        DIST_TRY(tw.finish());
        DIST_TRY(out.sync());
        DIST_TRY(out.close());
        return std::pair{hashed.bytes(), crypto::hex(hashed.digest())};
    }();
    if (!written) {
        (void)fs::remove_all(tmp);
        return std::unexpected(written.error());
    }
    DIST_TRY(fs::rename_replace(tmp, o.output_file));
    res.file = o.output_file;
    res.size = written->first;
    res.sha256 = written->second;
    res.manifest = std::move(dm);
    return res;
}

namespace {
struct OpenDelta {
    fs::File file;
    std::unique_ptr<FileSource> raw;
    std::unique_ptr<ZstdDecompressSource> zstd;
    std::unique_ptr<tar::Reader> tar;
    DeltaManifest manifest;
};

Result<std::unique_ptr<OpenDelta>> open_delta(const stdfs::path& path, const Root& root) {
    auto d = std::make_unique<OpenDelta>();
    DIST_ASSIGN(d->file, fs::File::open(path, fs::File::Mode::read));
    d->raw = std::make_unique<FileSource>(d->file);
    DIST_ASSIGN(d->zstd, ZstdDecompressSource::create(*d->raw));
    d->tar = std::make_unique<tar::Reader>(*d->zstd);
    tar::Entry first;
    DIST_ASSIGN(const bool has, d->tar->next(first));
    if (!has || first.path != delta_manifest_entry || first.type != tar::EntryType::file) {
        return fail(Errc::corrupt, "delta package does not start with a signed delta manifest");
    }
    if (first.size > (64u << 20)) return fail(Errc::limit_exceeded, "delta manifest too large");
    std::string env_text(static_cast<std::size_t>(first.size), '\0');
    std::span<std::byte> out = std::as_writable_bytes(std::span(env_text));
    while (!out.empty()) {
        DIST_ASSIGN(const std::size_t n, d->tar->read_data(out));
        if (n == 0) return fail(Errc::corrupt, "truncated delta manifest");
        out = out.subspan(n);
    }
    DIST_ASSIGN(const Envelope env, parse_envelope(env_text, 48u << 20));
    if (auto ok = verify_threshold(env, payload_type_delta, root.keys, root.release.key_ids, root.release.threshold);
        !ok) {
        return rethrow(ok.error(), "delta manifest");
    }
    DIST_ASSIGN(d->manifest, parse_delta_manifest(env.payload));
    if (d->manifest.app_id != root.app_id) return fail(Errc::untrusted, "delta package app_id does not match trusted root");
    return d;
}
}  // namespace

Result<DeltaManifest> read_delta_manifest(const stdfs::path& delta_file, const Root& root) {
    DIST_ASSIGN(auto d, open_delta(delta_file, root));
    return std::move(d->manifest);
}

Result<Manifest> apply_delta(const stdfs::path& delta_file, const stdfs::path& source_dir,
                             const stdfs::path& destination, const Root& root, const ExpectedIdentity& expect,
                             std::string_view expected_from_version, const ProgressFn& progress,
                             const CancelToken& cancel, std::uint64_t max_patch_file_bytes,
                             const ExtractLimits& limits) {
    DIST_ASSIGN(auto d, open_delta(delta_file, root));
    const DeltaManifest& dm = d->manifest;
    const Manifest target_m = dm.to_target_manifest();
    if (!expect.app_id.empty() && dm.app_id != expect.app_id) return fail(Errc::untrusted, "delta app_id mismatch");
    if (!expect.os.empty() && dm.os != expect.os) return fail(Errc::incompatible, "delta OS mismatch");
    if (!expect.arch.empty() && dm.arch != expect.arch) return fail(Errc::incompatible, "delta arch mismatch");
    if (expect.version && dm.to_version != *expect.version) return fail(Errc::untrusted, "delta target version mismatch");
    if (!expected_from_version.empty() && dm.from_version.to_string() != expected_from_version) {
        return fail(Errc::incompatible, "delta applies to " + dm.from_version.to_string() + ", installed is " +
                                            std::string(expected_from_version));
    }
    const std::uint64_t total = target_m.total_bytes();
    if (total > limits.max_total_bytes || dm.entries.size() > limits.max_entries) {
        return fail(Errc::limit_exceeded, "delta target exceeds extraction limits");
    }

    DIST_TRY(fs::create_private_directory(destination));
    auto applied = [&]() -> Result<> {
        std::vector<std::byte> buf(io_buffer);
        std::uint64_t done = 0;
        if (progress) progress(0, total);
        for (const auto& de : dm.entries) {
            DIST_TRY(cancel.check());
            const stdfs::path out_path = destination / fs::from_utf8(de.path);
            switch (de.op) {
                case DeltaOp::dir: {
                    std::error_code ec;
                    if (!stdfs::create_directory(out_path, ec) || ec) {
                        return ec ? fail_system(ec, "mkdir " + de.path)
                                  : fail(Errc::unsafe_path, "directory already exists: " + de.path);
                    }
                    break;
                }
                case DeltaOp::symlink: {
                    std::error_code ec;
                    stdfs::create_symlink(fs::from_utf8(de.target), out_path, ec);
                    if (ec) return fail_system(ec, "symlink " + de.path);
                    break;
                }
                case DeltaOp::copy: {
                    const stdfs::path src_path = source_dir / fs::from_utf8(de.source_path);
                    std::error_code ec;
                    const auto st = stdfs::symlink_status(src_path, ec);
                    if (ec || !stdfs::is_regular_file(st)) {
                        return fail(Errc::corrupt, "delta source file missing: " + de.source_path);
                    }
                    DIST_ASSIGN(fs::File in, fs::File::open(src_path, fs::File::Mode::read));
                    DIST_ASSIGN(fs::File out, fs::File::open(out_path, fs::File::Mode::write_new, de.mode & 0111));
                    crypto::Sha256 h;
                    std::uint64_t copied = 0;
                    for (;;) {
                        DIST_TRY(cancel.check());
                        DIST_ASSIGN(const std::size_t n, in.read(buf));
                        if (n == 0) break;
                        if (copied + n > de.size) return fail(Errc::hash_mismatch, "source file grew: " + de.source_path);
                        h.update(std::span(buf).first(n));
                        DIST_TRY(out.write_all(std::span(buf).first(n)));
                        copied += n;
                        done += n;
                        if (progress) progress(done, total);
                    }
                    if (copied != de.size || crypto::hex(h.finish()) != de.sha256) {
                        return fail(Errc::hash_mismatch, "installed source file differs from expected digest: " + de.source_path);
                    }
                    DIST_TRY(out.sync());
                    DIST_TRY(out.close());
                    DIST_TRY(fs::set_permissions(out_path, de.mode));
                    break;
                }
                case DeltaOp::full: {
                    tar::Entry te;
                    DIST_ASSIGN(const bool has, d->tar->next(te));
                    if (!has || te.path != de.path || te.type != tar::EntryType::file || te.size != de.size) {
                        return fail(Errc::corrupt, "delta archive entry mismatch for " + de.path);
                    }
                    DIST_ASSIGN(fs::File out, fs::File::open(out_path, fs::File::Mode::write_new, de.mode & 0111));
                    crypto::Sha256 h;
                    for (;;) {
                        DIST_TRY(cancel.check());
                        DIST_ASSIGN(const std::size_t n, d->tar->read_data(buf));
                        if (n == 0) break;
                        h.update(std::span(buf).first(n));
                        DIST_TRY(out.write_all(std::span(buf).first(n)));
                        done += n;
                        if (progress) progress(done, total);
                    }
                    if (crypto::hex(h.finish()) != de.sha256) {
                        return fail(Errc::hash_mismatch, "delta full file hash mismatch: " + de.path);
                    }
                    DIST_TRY(out.sync());
                    DIST_TRY(out.close());
                    DIST_TRY(fs::set_permissions(out_path, de.mode));
                    break;
                }
                case DeltaOp::patch: {
                    if (de.source_size > max_patch_file_bytes || de.size > max_patch_file_bytes ||
                        de.patch_size > max_patch_file_bytes + (1u << 20)) {
                        return fail(Errc::limit_exceeded, "delta patch entry exceeds memory budget: " + de.path);
                    }
                    tar::Entry te;
                    DIST_ASSIGN(const bool has, d->tar->next(te));
                    if (!has || te.path != de.path || te.type != tar::EntryType::file || te.size != de.patch_size) {
                        return fail(Errc::corrupt, "delta patch archive entry mismatch for " + de.path);
                    }
                    DIST_ASSIGN(const auto src_bytes,
                                read_regular_file_bytes(source_dir / fs::from_utf8(de.source_path), de.source_size,
                                                        de.source_sha256));
                    std::vector<std::byte> patch_bytes(static_cast<std::size_t>(de.patch_size));
                    std::span<std::byte> rem(patch_bytes);
                    while (!rem.empty()) {
                        DIST_ASSIGN(const std::size_t n, d->tar->read_data(rem));
                        if (n == 0) return fail(Errc::corrupt, "truncated delta patch entry: " + de.path);
                        rem = rem.subspan(n);
                    }
                    DIST_ASSIGN(fs::File out, fs::File::open(out_path, fs::File::Mode::write_new, de.mode & 0111));
                    DIST_TRY(apply_zstd_patch_stream(src_bytes, patch_bytes, out, de.size, de.sha256));
                    DIST_TRY(out.sync());
                    DIST_TRY(out.close());
                    DIST_TRY(fs::set_permissions(out_path, de.mode));
                    done += de.size;
                    if (progress) progress(done, total);
                    break;
                }
            }
        }
        if (progress && done < total) progress(total, total);
        tar::Entry trailing;
        DIST_ASSIGN(const bool extra, d->tar->next(trailing));
        if (extra) return fail(Errc::corrupt, "delta contains extra archive entry: " + trailing.path);
        std::array<std::byte, 512> probe{};
        DIST_ASSIGN(const std::size_t rest, d->zstd->read(probe));
        if (rest != 0) return fail(Errc::corrupt, "unexpected data after delta archive end");
        for (const auto& de : dm.entries) {
            if (de.op == DeltaOp::dir) DIST_TRY(fs::set_permissions(destination / fs::from_utf8(de.path), 0755));
        }
        DIST_TRY(fs::set_permissions(destination, 0755));
        return fs::sync_directory(destination);
    }();
    if (!applied) {
        (void)fs::remove_all(destination);
        return std::unexpected(applied.error());
    }
    return target_m;
}

}  // namespace distributor::package
