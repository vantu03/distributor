// SPDX-License-Identifier: MIT
// Clean-room SquashFS 4.0 writer (Zstandard, 128 KiB data blocks, 8 KiB
// metadata blocks) and AppImage Type-2 assembler.
//
// Written directly from the Linux kernel SquashFS 4.0 on-disk format
// specification (Documentation/filesystems/squashfs.rst); links no GPL/LGPL
// SquashFS tools or libfuse.
#include "package/LinuxPackages.hpp"

#include "foundation/Crypto.hpp"
#include "foundation/Fs.hpp"
#include "package/Metadata.hpp"
#include "package/Package.hpp"

#include <zstd.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <map>
#include <memory>
#include <vector>

namespace distributor::package {

namespace stdfs = std::filesystem;

namespace {

constexpr std::uint32_t sqfs_magic = 0x73717368u;       // "hsqs"
constexpr std::uint32_t sqfs_block_size = 131072u;      // 128 KiB
constexpr std::uint16_t sqfs_block_log = 17u;
constexpr std::uint16_t sqfs_comp_zstd = 6u;
constexpr std::uint16_t sqfs_flag_no_frag = 0x0010u;
constexpr std::uint16_t sqfs_flag_no_xattrs = 0x0200u;
constexpr std::size_t sqfs_meta_size = 8192u;
constexpr std::uint32_t sqfs_data_uncompressed = 1u << 24;
constexpr std::uint16_t sqfs_meta_uncompressed = 0x8000u;

void put16(std::vector<std::byte>& b, std::uint16_t v) {
    b.push_back(static_cast<std::byte>(v & 0xff));
    b.push_back(static_cast<std::byte>((v >> 8) & 0xff));
}
void put32(std::vector<std::byte>& b, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<std::byte>((v >> (8 * i)) & 0xff));
}
void put64(std::vector<std::byte>& b, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) b.push_back(static_cast<std::byte>((v >> (8 * i)) & 0xff));
}

// Buffers metadata bytes in 8 KiB uncompressed blocks, zstd-compressing each
// block when full. Returns (compressed_block_offset << 16) | offset_in_block.
class MetadataWriter {
public:
    explicit MetadataWriter(int level) : level_(level) {}

    [[nodiscard]] std::uint64_t current_ref() const noexcept {
        return (static_cast<std::uint64_t>(compressed_.size()) << 16) | current_.size();
    }

    Result<> append(std::span<const std::byte> data) {
        while (!data.empty()) {
            const std::size_t space = sqfs_meta_size - current_.size();
            const std::size_t take = std::min(space, data.size());
            current_.insert(current_.end(), data.begin(), data.begin() + static_cast<std::ptrdiff_t>(take));
            data = data.subspan(take);
            if (current_.size() == sqfs_meta_size) DIST_TRY(flush_block());
        }
        return {};
    }

    Result<> finish() {
        if (!current_.empty()) DIST_TRY(flush_block());
        return {};
    }

    [[nodiscard]] const std::vector<std::byte>& bytes() const noexcept { return compressed_; }

private:
    Result<> flush_block() {
        std::vector<std::byte> zbuf(ZSTD_compressBound(current_.size()));
        const std::size_t rc = ZSTD_compress(zbuf.data(), zbuf.size(), current_.data(), current_.size(), level_);
        if (!ZSTD_isError(rc) && rc < current_.size() && rc < 0x8000u) {
            put16(compressed_, static_cast<std::uint16_t>(rc));
            compressed_.insert(compressed_.end(), zbuf.begin(), zbuf.begin() + static_cast<std::ptrdiff_t>(rc));
        } else {
            put16(compressed_, static_cast<std::uint16_t>(current_.size() | sqfs_meta_uncompressed));
            compressed_.insert(compressed_.end(), current_.begin(), current_.end());
        }
        current_.clear();
        return {};
    }

    int level_;
    std::vector<std::byte> current_;
    std::vector<std::byte> compressed_;
};

struct Node {
    enum class Kind { dir, file, symlink } kind = Kind::dir;
    std::string name;
    std::uint16_t mode = 0755;
    std::uint64_t size = 0;
    std::string target;
    stdfs::path source;
    std::uint32_t inode_num = 0;
    std::uint64_t inode_ref = 0;
    // File data layout:
    std::uint64_t blocks_start = 0;
    std::vector<std::uint32_t> block_sizes;
    // Directory children (sorted by ASCII name):
    std::vector<std::unique_ptr<Node>> children;
};

Result<std::unique_ptr<Node>> scan_node(const stdfs::path& path, std::string name) {
    auto node = std::make_unique<Node>();
    node->name = std::move(name);
    std::error_code ec;
    const auto st = stdfs::symlink_status(path, ec);
    if (ec) return fail_system(ec, "stat " + fs::to_utf8(path));
    if (stdfs::is_symlink(st)) {
        node->kind = Node::Kind::symlink;
        node->mode = 0777;
        node->target = fs::to_utf8(stdfs::read_symlink(path, ec));
        if (ec) return fail_system(ec, "readlink " + fs::to_utf8(path));
        return node;
    }
    if (stdfs::is_regular_file(st)) {
        node->kind = Node::Kind::file;
        node->size = stdfs::file_size(path, ec);
        DIST_ASSIGN(const auto perms, fs::get_permissions(path));
        node->mode = static_cast<std::uint16_t>((perms & 0111) ? 0755 : 0644);
        node->source = path;
        return node;
    }
    if (stdfs::is_directory(st)) {
        node->kind = Node::Kind::dir;
        node->mode = 0755;
        for (stdfs::directory_iterator it(path, ec); !ec && it != stdfs::directory_iterator(); it.increment(ec)) {
            DIST_ASSIGN(auto child, scan_node(it->path(), fs::to_utf8(it->path().filename())));
            node->children.push_back(std::move(child));
        }
        if (ec) return fail_system(ec, "read directory " + fs::to_utf8(path));
        std::ranges::sort(node->children, [](const auto& a, const auto& b) { return a->name < b->name; });
        return node;
    }
    return fail(Errc::unsupported, "unsupported node type for SquashFS: " + fs::to_utf8(path));
}

void assign_inodes(Node& n, std::uint32_t& next_ino) {
    for (auto& c : n.children) assign_inodes(*c, next_ino);
    n.inode_num = next_ino++;
}

Result<> write_data_blocks(Node& n, fs::File& out, std::uint64_t& cursor, int zstd_level, const CancelToken& cancel) {
    DIST_TRY(cancel.check());
    if (n.kind == Node::Kind::file) {
        n.blocks_start = cursor;
        if (n.size > 0) {
            DIST_ASSIGN(fs::File in, fs::File::open(n.source, fs::File::Mode::read));
            std::vector<std::byte> raw(sqfs_block_size);
            std::vector<std::byte> comp(ZSTD_compressBound(sqfs_block_size));
            std::uint64_t left = n.size;
            while (left > 0) {
                const auto want = static_cast<std::size_t>(std::min<std::uint64_t>(left, sqfs_block_size));
                DIST_TRY(in.read_exact(std::span(raw).first(want)));
                const std::size_t rc = ZSTD_compress(comp.data(), comp.size(), raw.data(), want, zstd_level);
                if (!ZSTD_isError(rc) && rc < want) {
                    DIST_TRY(out.write_all(std::span(comp).first(rc)));
                    n.block_sizes.push_back(static_cast<std::uint32_t>(rc));
                    cursor += rc;
                } else {
                    DIST_TRY(out.write_all(std::span(raw).first(want)));
                    n.block_sizes.push_back(static_cast<std::uint32_t>(want) | sqfs_data_uncompressed);
                    cursor += want;
                }
                left -= want;
            }
        }
    }
    for (auto& c : n.children) DIST_TRY(write_data_blocks(*c, out, cursor, zstd_level, cancel));
    return {};
}

// Writes inode and directory tables bottom-up so every child's inode_ref is
// known before its parent's directory entries are emitted.
Result<> write_tables(Node& n, std::uint32_t parent_ino, std::uint32_t mtime, MetadataWriter& inodes,
                      MetadataWriter& dirs) {
    for (auto& c : n.children) DIST_TRY(write_tables(*c, n.inode_num, mtime, inodes, dirs));

    std::vector<std::byte> rec;
    auto push_common = [&](std::uint16_t type) {
        put16(rec, type);
        put16(rec, n.mode);
        put16(rec, 0);  // uid index
        put16(rec, 0);  // gid index
        put32(rec, mtime);
        put32(rec, n.inode_num);
    };

    if (n.kind == Node::Kind::file) {
        const bool extended = n.blocks_start > 0xffffffffULL || n.size > 0xffffffffULL;
        push_common(extended ? 9u : 2u);
        if (extended) {
            put64(rec, n.blocks_start);
            put64(rec, n.size);
            put64(rec, 0);           // sparse
            put32(rec, 1);           // nlink
            put32(rec, 0xffffffffu); // no fragment
            put32(rec, 0);           // offset
            put32(rec, 0xffffffffu); // no xattr
        } else {
            put32(rec, static_cast<std::uint32_t>(n.blocks_start));
            put32(rec, 0xffffffffu);  // no fragment
            put32(rec, 0);            // offset
            put32(rec, static_cast<std::uint32_t>(n.size));
        }
        for (std::uint32_t bs : n.block_sizes) put32(rec, bs);
        n.inode_ref = inodes.current_ref();
        return inodes.append(rec);
    }

    if (n.kind == Node::Kind::symlink) {
        push_common(3u);
        put32(rec, 1);
        put32(rec, static_cast<std::uint32_t>(n.target.size()));
        for (char c : n.target) rec.push_back(static_cast<std::byte>(c));
        n.inode_ref = inodes.current_ref();
        return inodes.append(rec);
    }

    // Directory: write sorted children in groups sharing an inode metadata block.
    const std::uint64_t dir_ref = dirs.current_ref();
    const std::uint32_t dir_start_block = static_cast<std::uint32_t>(dir_ref >> 16);
    const std::uint16_t dir_offset = static_cast<std::uint16_t>(dir_ref & 0xffffu);
    std::uint32_t dir_bytes = 0;
    std::uint32_t subdirs = 0;

    std::size_t i = 0;
    while (i < n.children.size()) {
        const auto& first = *n.children[i];
        const std::uint32_t start_block = static_cast<std::uint32_t>(first.inode_ref >> 16);
        const std::uint32_t base_ino = first.inode_num;
        std::size_t j = i;
        while (j < n.children.size() && (j - i) < 256) {
            const auto& c = *n.children[j];
            const std::uint32_t blk = static_cast<std::uint32_t>(c.inode_ref >> 16);
            const std::int64_t diff = static_cast<std::int64_t>(c.inode_num) - static_cast<std::int64_t>(base_ino);
            if (blk != start_block || diff < -32768 || diff > 32767) break;
            ++j;
        }
        std::vector<std::byte> group;
        put32(group, static_cast<std::uint32_t>(j - i - 1));
        put32(group, start_block);
        put32(group, base_ino);
        for (std::size_t k = i; k < j; ++k) {
            const auto& c = *n.children[k];
            if (c.kind == Node::Kind::dir) ++subdirs;
            const std::uint16_t type = c.kind == Node::Kind::dir ? 1u : (c.kind == Node::Kind::file ? 2u : 3u);
            put16(group, static_cast<std::uint16_t>(c.inode_ref & 0xffffu));
            put16(group, static_cast<std::uint16_t>(static_cast<std::int16_t>(c.inode_num - base_ino)));
            put16(group, type);
            put16(group, static_cast<std::uint16_t>(c.name.size() - 1));
            for (char ch : c.name) group.push_back(static_cast<std::byte>(ch));
        }
        dir_bytes += static_cast<std::uint32_t>(group.size());
        DIST_TRY(dirs.append(group));
        i = j;
    }

    const std::uint32_t file_size = dir_bytes + 3u;  // SquashFS adds 3 for '.' and '..'
    if (file_size <= 0xffffu) {
        push_common(1u);
        put32(rec, dir_start_block);
        put32(rec, 2u + subdirs);
        put16(rec, static_cast<std::uint16_t>(file_size));
        put16(rec, dir_offset);
        put32(rec, parent_ino);
    } else {
        // Extended directory inode (type 8) for very large directories.
        push_common(8u);
        put32(rec, 2u + subdirs);
        put32(rec, file_size);
        put32(rec, dir_start_block);
        put32(rec, parent_ino);
        put16(rec, 0);  // i_count = 0 (no directory index)
        put16(rec, dir_offset);
        put32(rec, 0xffffffffu);  // no xattr
    }
    n.inode_ref = inodes.current_ref();
    return inodes.append(rec);
}

Result<std::uint64_t> write_squashfs_at(const SquashFsOptions& o, fs::File& out, std::uint64_t base_offset,
                                        const CancelToken& cancel) {
    DIST_ASSIGN(auto root, scan_node(o.input_dir, ""));
    if (root->kind != Node::Kind::dir) return fail(Errc::invalid_argument, "SquashFS input must be a directory");
    std::uint32_t next_ino = 1;
    assign_inodes(*root, next_ino);
    const std::uint32_t total_inodes = next_ino - 1;
    const std::uint32_t mtime = static_cast<std::uint32_t>(std::max<std::int64_t>(o.mtime, 0));

    // Reserve 96-byte superblock.
    std::array<std::byte, 96> zero_sb{};
    DIST_TRY(out.seek(base_offset));
    DIST_TRY(out.write_all(zero_sb));

    // Write file data blocks.
    std::uint64_t cursor = 96;  // offsets inside SquashFS are relative to base_offset
    DIST_TRY(write_data_blocks(*root, out, cursor, o.zstd_level, cancel));

    // Build inode, directory and ID tables.
    MetadataWriter inodes(o.zstd_level);
    MetadataWriter dirs(o.zstd_level);
    DIST_TRY(write_tables(*root, root->inode_num, mtime, inodes, dirs));
    DIST_TRY(inodes.finish());
    DIST_TRY(dirs.finish());

    MetadataWriter ids(o.zstd_level);
    std::vector<std::byte> zero_id;
    put32(zero_id, 0);
    DIST_TRY(ids.append(zero_id));
    DIST_TRY(ids.finish());

    const std::uint64_t inode_table_start = cursor;
    DIST_TRY(out.write_all(inodes.bytes()));
    cursor += inodes.bytes().size();

    const std::uint64_t dir_table_start = cursor;
    DIST_TRY(out.write_all(dirs.bytes()));
    cursor += dirs.bytes().size();

    const std::uint64_t id_block_start = cursor;
    DIST_TRY(out.write_all(ids.bytes()));
    cursor += ids.bytes().size();

    const std::uint64_t id_table_start = cursor;
    std::vector<std::byte> id_ptr;
    put64(id_ptr, id_block_start);
    DIST_TRY(out.write_all(id_ptr));
    cursor += id_ptr.size();

    const std::uint64_t bytes_used = cursor;
    const std::size_t pad = static_cast<std::size_t>((4096u - (cursor % 4096u)) % 4096u);
    if (pad > 0) {
        std::vector<std::byte> zeros(pad, std::byte{0});
        DIST_TRY(out.write_all(zeros));
        cursor += pad;
    }

    // Write Superblock at base_offset.
    std::vector<std::byte> sb;
    sb.reserve(96);
    put32(sb, sqfs_magic);
    put32(sb, total_inodes);
    put32(sb, mtime);
    put32(sb, sqfs_block_size);
    put32(sb, 0);  // fragments
    put16(sb, sqfs_comp_zstd);
    put16(sb, sqfs_block_log);
    put16(sb, sqfs_flag_no_frag | sqfs_flag_no_xattrs);
    put16(sb, 1);  // no_ids
    put16(sb, 4);  // major
    put16(sb, 0);  // minor
    put64(sb, root->inode_ref);
    put64(sb, bytes_used);
    put64(sb, id_table_start);
    put64(sb, 0xffffffffffffffffULL);  // xattr
    put64(sb, inode_table_start);
    put64(sb, dir_table_start);
    put64(sb, 0xffffffffffffffffULL);  // fragment
    put64(sb, 0xffffffffffffffffULL);  // export
    DIST_TRY(out.seek(base_offset));
    DIST_TRY(out.write_all(sb));
    return cursor;
}

}  // namespace

Result<LinuxPackageResult> create_squashfs(const SquashFsOptions& o, const CancelToken& cancel) {
    DIST_TRY(fs::create_directories(o.output_file.parent_path().empty() ? stdfs::path(".") : o.output_file.parent_path()));
    const stdfs::path tmp = fs::temp_sibling(o.output_file, "partial");
    struct Clean {
        stdfs::path p;
        ~Clean() {
            std::error_code ec;
            if (!p.empty()) stdfs::remove(p, ec);
        }
    } clean{tmp};
    DIST_ASSIGN(fs::File out, fs::File::open(tmp, fs::File::Mode::write_new));
    DIST_ASSIGN(const std::uint64_t written, write_squashfs_at(o, out, 0, cancel));
    DIST_TRY(out.sync());
    DIST_TRY(out.close());
    DIST_ASSIGN(const auto digest, crypto::sha256_file(tmp));
    DIST_TRY(fs::rename_replace(tmp, o.output_file));
    clean.p.clear();
    return LinuxPackageResult{o.output_file, written, crypto::hex(digest)};
}

Result<LinuxPackageResult> create_appimage(const AppImageOptions& o, const CancelToken& cancel) {
    if (!is_valid_app_id(o.pkg.app_id)) return fail(Errc::invalid_argument, "invalid app_id");
    DIST_ASSIGN(const auto schemes, normalize_url_schemes(o.pkg.url_schemes));
    std::error_code ec;
    if (!stdfs::is_regular_file(o.runtime_binary, ec)) {
        return fail(Errc::not_found,
                    "AppImage type2-runtime ELF binary not found at " + fs::to_utf8(o.runtime_binary) +
                        " (supply --appimage-runtime PATH; Distributor does not bundle LGPL libfuse binaries)");
    }
    // Verify the runtime starts with an ELF header.
    {
        DIST_ASSIGN(fs::File rf, fs::File::open(o.runtime_binary, fs::File::Mode::read));
        std::array<std::byte, 4> hdr{};
        DIST_TRY(rf.read_exact(hdr));
        if (hdr[0] != std::byte{0x7f} || hdr[1] != std::byte{'E'} || hdr[2] != std::byte{'L'} ||
            hdr[3] != std::byte{'F'}) {
            return fail(Errc::invalid_argument, "AppImage runtime is not an ELF binary");
        }
    }

    // Build an AppDir in a temporary directory.
    std::array<std::uint8_t, 6> nonce{};
    crypto::random_bytes(nonce);
    const stdfs::path appdir = stdfs::temp_directory_path(ec) / fs::from_utf8("distributor-appdir-" + crypto::hex(nonce));
    struct CleanDir {
        stdfs::path p;
        ~CleanDir() {
            if (!p.empty()) (void)fs::remove_all(p);
        }
    } clean_dir{appdir};
    DIST_TRY(fs::create_private_directory(appdir));
    const stdfs::path usr_bin = appdir / "usr" / "bin";
    DIST_TRY(fs::create_directories(usr_bin));

    // Copy application tree into AppDir/usr/bin/.
    for (stdfs::recursive_directory_iterator it(o.pkg.input_dir, stdfs::directory_options::none, ec);
         !ec && it != stdfs::recursive_directory_iterator(); it.increment(ec)) {
        const stdfs::path rel = it->path().lexically_relative(o.pkg.input_dir);
        const stdfs::path dst = usr_bin / rel;
        const auto st = it->symlink_status(ec);
        if (stdfs::is_directory(st)) {
            DIST_TRY(fs::create_directories(dst));
        } else if (stdfs::is_symlink(st)) {
            stdfs::create_symlink(stdfs::read_symlink(it->path(), ec), dst, ec);
            it.disable_recursion_pending();
        } else if (stdfs::is_regular_file(st)) {
            DIST_ASSIGN(const auto perms, fs::get_permissions(it->path()));
            DIST_TRY(fs::copy_file(it->path(), dst, (perms & 0111) != 0));
        }
    }
    if (ec) return fail_system(ec, "stage AppDir");

    // AppRun entry point and top-level .desktop file (required by AppImage spec).
    const std::string apprun = std::format("#!/bin/sh\nHERE=\"$(dirname \"$(readlink -f \"$0\")\")\"\n"
                                           "exec \"$HERE/usr/bin/{}\" \"$@\"\n",
                                           o.pkg.entry);
    DIST_TRY(fs::write_file_atomic(appdir / "AppRun", apprun, true));
    DIST_TRY(fs::set_permissions(appdir / "AppRun", 0755));
    std::string desktop = std::format("[Desktop Entry]\nType=Application\nName={}\nExec={} %U\nIcon={}\nCategories=Utility;\n",
                                      o.pkg.app_name.empty() ? o.pkg.app_id : o.pkg.app_name, o.pkg.entry, o.pkg.app_id);
    if (!schemes.empty()) {
        desktop += "MimeType=";
        for (const auto& sc : schemes) desktop += "x-scheme-handler/" + sc + ";";
        desktop += "\n";
    }
    DIST_TRY(fs::write_file_atomic(appdir / fs::from_utf8(o.pkg.app_id + ".desktop"), desktop));
    if (!o.pkg.icon.empty()) {
        const stdfs::path icon_src = o.pkg.input_dir / fs::from_utf8(o.pkg.icon);
        if (stdfs::is_regular_file(icon_src, ec)) {
            const std::string ext = icon_src.extension().empty() ? ".png" : fs::to_utf8(icon_src.extension());
            DIST_TRY(fs::copy_file(icon_src, appdir / fs::from_utf8(o.pkg.app_id + ext), false));
            DIST_TRY(fs::copy_file(icon_src, appdir / ".DirIcon", false));
        }
    }

    // Concatenate runtime + SquashFS image directly into the final AppImage.
    DIST_TRY(fs::create_directories(o.pkg.output_file.parent_path().empty() ? stdfs::path(".")
                                                                            : o.pkg.output_file.parent_path()));
    const stdfs::path tmp = fs::temp_sibling(o.pkg.output_file, "partial");
    struct CleanFile {
        stdfs::path p;
        ~CleanFile() {
            std::error_code ignored;
            if (!p.empty()) stdfs::remove(p, ignored);
        }
    } clean_tmp{tmp};

    DIST_ASSIGN(fs::File out, fs::File::open(tmp, fs::File::Mode::write_new, true));
    std::uint64_t runtime_size = 0;
    {
        DIST_ASSIGN(fs::File rt, fs::File::open(o.runtime_binary, fs::File::Mode::read));
        std::vector<std::byte> buf(1u << 20);
        for (;;) {
            DIST_ASSIGN(const std::size_t n, rt.read(buf));
            if (n == 0) break;
            DIST_TRY(out.write_all(std::span(buf).first(n)));
            runtime_size += n;
        }
    }
    DIST_ASSIGN(const std::uint64_t sqfs_size,
                write_squashfs_at({appdir, tmp, o.pkg.zstd.level, o.pkg.mtime}, out, runtime_size, cancel));
    DIST_TRY(out.sync());
    DIST_TRY(out.close());
    DIST_TRY(fs::set_permissions(tmp, 0755));
    DIST_ASSIGN(const auto digest, crypto::sha256_file(tmp));
    DIST_TRY(fs::rename_replace(tmp, o.pkg.output_file));
    clean_tmp.p.clear();
    return LinuxPackageResult{o.pkg.output_file, runtime_size + sqfs_size, crypto::hex(digest)};
}

}  // namespace distributor::package
