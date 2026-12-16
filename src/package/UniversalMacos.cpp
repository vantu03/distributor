// SPDX-License-Identifier: MIT
#include "package/UniversalMacos.hpp"

#include "foundation/Crypto.hpp"
#include "foundation/Fs.hpp"
#include "foundation/Process.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <map>
#include <set>

namespace distributor::package {

namespace stdfs = std::filesystem;

namespace {

constexpr std::uint32_t kMachMagic32Be = 0xFEEDFACEu;
constexpr std::uint32_t kMachMagic32Le = 0xCEFAEDFEu;
constexpr std::uint32_t kMachMagic64Be = 0xFEEDFACFu;
constexpr std::uint32_t kMachMagic64Le = 0xCFFAEDFEu;

constexpr std::uint32_t kFatMagicBe = 0xCAFEBABEu;
constexpr std::uint32_t kFatMagicLe = 0xBEBAFECAu;
constexpr std::uint32_t kFatMagic64Be = 0xCAFEBABFu;
constexpr std::uint32_t kFatMagic64Le = 0xBFBAFECAu;

constexpr std::uint32_t kCpuArchAbi64 = 0x01000000u;
constexpr std::uint32_t kCpuArchAbi64_32 = 0x02000000u;
constexpr std::uint32_t kCpuTypeX86 = 7u;
constexpr std::uint32_t kCpuTypeX86_64 = kCpuTypeX86 | kCpuArchAbi64;
constexpr std::uint32_t kCpuTypeArm = 12u;
constexpr std::uint32_t kCpuTypeArm64 = kCpuTypeArm | kCpuArchAbi64;
constexpr std::uint32_t kCpuTypeArm64_32 = kCpuTypeArm | kCpuArchAbi64_32;
constexpr std::uint32_t kCpuTypePpc = 18u;
constexpr std::uint32_t kCpuTypePpc64 = kCpuTypePpc | kCpuArchAbi64;

constexpr std::uint32_t kMaxFatSlices = 32u;

std::uint32_t read_be32(const std::byte* p) noexcept {
    return (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[0])) << 24u) |
           (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[1])) << 16u) |
           (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[2])) << 8u) |
           static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[3]));
}

std::uint32_t read_le32(const std::byte* p) noexcept {
    return static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[0])) |
           (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[1])) << 8u) |
           (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[2])) << 16u) |
           (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[3])) << 24u);
}

std::string cpu_type_name(std::uint32_t cpu_type) {
    switch (cpu_type) {
        case kCpuTypeArm64: return "arm64";
        case kCpuTypeX86_64: return "x64";
        case kCpuTypeArm64_32: return "arm64_32";
        case kCpuTypeArm: return "arm";
        case kCpuTypeX86: return "x86";
        case kCpuTypePpc: return "ppc";
        case kCpuTypePpc64: return "ppc64";
        default: return std::format("cpu_{:#x}", cpu_type);
    }
}

void push_unique(std::vector<std::string>& out, std::string value) {
    if (std::ranges::find(out, value) == out.end()) {
        out.push_back(std::move(value));
    }
}

stdfs::path normalize_path(stdfs::path p) {
    p = p.lexically_normal();
    while (p.filename().empty() && p.has_parent_path() && p != p.parent_path()) {
        p = p.parent_path();
    }
    return p;
}

bool path_equals_or_inside(const stdfs::path& candidate, const stdfs::path& base) {
    std::error_code ec;
    const stdfs::path norm_cand = stdfs::weakly_canonical(candidate, ec);
    const stdfs::path norm_base = stdfs::weakly_canonical(base, ec);
    const stdfs::path& c = norm_cand.empty() ? candidate.lexically_normal() : norm_cand;
    const stdfs::path& b = norm_base.empty() ? base.lexically_normal() : norm_base;
    auto bit = b.begin();
    auto cit = c.begin();
    for (; bit != b.end(); ++bit, ++cit) {
        if (cit == c.end() || *cit != *bit) return false;
    }
    return true;
}

bool is_code_signature_path(std::string_view rel) {
    std::size_t pos = 0;
    while (pos <= rel.size()) {
        const std::size_t slash = rel.find('/', pos);
        const std::string_view seg = (slash == std::string_view::npos) ? rel.substr(pos) : rel.substr(pos, slash - pos);
        if (seg == "_CodeSignature") return true;
        if (slash == std::string_view::npos) break;
        pos = slash + 1;
    }
    return false;
}

std::string find_overlapping_arch(const MachOInfo& a, const MachOInfo& b) {
    for (const auto& arch : a.archs) {
        if (b.has_arch(arch)) return arch;
    }
    return {};
}

std::string join_archs(const std::vector<std::string>& archs) {
    std::string out;
    for (std::size_t i = 0; i < archs.size(); ++i) {
        if (i != 0) out += ",";
        out += archs[i];
    }
    return out;
}

Result<bool> files_identical(const stdfs::path& a, const stdfs::path& b) {
    std::error_code ec;
    const std::uint64_t sa = stdfs::file_size(a, ec);
    if (ec) return fail_system(ec, "stat " + fs::to_utf8(a));
    const std::uint64_t sb = stdfs::file_size(b, ec);
    if (ec) return fail_system(ec, "stat " + fs::to_utf8(b));
    if (sa != sb) return false;
    DIST_ASSIGN(const auto ha, crypto::sha256_file(a));
    DIST_ASSIGN(const auto hb, crypto::sha256_file(b));
    return ha == hb;
}

enum class TreeEntryKind { directory, file, symlink };

struct TreeEntry {
    TreeEntryKind kind = TreeEntryKind::file;
    stdfs::path full_path;
    std::string symlink_target;
    std::uint32_t mode = 0644;
};

Result<std::map<std::string, TreeEntry>> scan_bundle_tree(const stdfs::path& root) {
    std::map<std::string, TreeEntry> out;
    std::error_code ec;
    stdfs::recursive_directory_iterator it(root, stdfs::directory_options::none, ec);
    if (ec) return fail_system(ec, "scan " + fs::to_utf8(root));
    for (; it != stdfs::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) return fail_system(ec, "scan " + fs::to_utf8(root));
        const stdfs::path p = it->path();
        const std::string rel = fs::to_utf8(p.lexically_relative(root));
        if (rel.empty() || rel == ".") continue;
        const auto st = it->symlink_status(ec);
        if (ec) return fail_system(ec, "stat " + fs::to_utf8(p));
        TreeEntry entry;
        entry.full_path = p;
        if (stdfs::is_symlink(st)) {
            entry.kind = TreeEntryKind::symlink;
            entry.symlink_target = fs::to_utf8(stdfs::read_symlink(p, ec));
            if (ec) return fail_system(ec, "readlink " + fs::to_utf8(p));
            entry.mode = 0777;
            it.disable_recursion_pending();
        } else if (stdfs::is_directory(st)) {
            entry.kind = TreeEntryKind::directory;
            entry.mode = 0755;
        } else if (stdfs::is_regular_file(st)) {
            entry.kind = TreeEntryKind::file;
            DIST_ASSIGN(const std::uint32_t perms, fs::get_permissions(p));
            entry.mode = (perms & 0111u) != 0 ? 0755u : 0644u;
        } else {
            return fail(Errc::unsupported, "unsupported entry type in macOS bundle: " + rel);
        }
        out.emplace(rel, std::move(entry));
    }
    return out;
}

std::string describe_entry_kind(TreeEntryKind kind) {
    switch (kind) {
        case TreeEntryKind::directory: return "directory";
        case TreeEntryKind::file: return "file";
        case TreeEntryKind::symlink: return "symlink";
    }
    return "entry";
}

std::vector<std::string> build_lipo_args(const stdfs::path& arm64_src, const stdfs::path& x64_src,
                                         const stdfs::path& output) {
    return {"-create", fs::to_utf8(arm64_src), fs::to_utf8(x64_src), "-output", fs::to_utf8(output)};
}

}  // namespace

bool MachOInfo::has_arch(std::string_view arch) const noexcept {
    return std::ranges::find(archs, arch) != archs.end();
}

Result<MachOInfo> inspect_macho(const stdfs::path& file) {
    DIST_ASSIGN(fs::File in, fs::File::open(file, fs::File::Mode::read));
    DIST_ASSIGN(const std::uint64_t file_size, in.size());
    MachOInfo info;
    if (file_size < 8) return info;

    std::array<std::byte, 8 + static_cast<std::size_t>(kMaxFatSlices) * 32> buf{};
    const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(file_size, buf.size()));
    std::size_t filled = 0;
    while (filled < want) {
        DIST_ASSIGN(const std::size_t got, in.read(std::span(buf).subspan(filled, want - filled)));
        if (got == 0) break;
        filled += got;
    }
    if (filled < 8) return info;

    const std::uint32_t magic_be = read_be32(buf.data());
    auto classify_thin = [&](std::uint32_t cpu_type, bool is_64) {
        info.is_64 = is_64;
        if (cpu_type == kCpuTypeArm64) {
            info.kind = MachOKind::thin_arm64;
        } else if (cpu_type == kCpuTypeX86_64) {
            info.kind = MachOKind::thin_x64;
        } else {
            info.kind = MachOKind::thin_other;
        }
        info.archs.push_back(cpu_type_name(cpu_type));
    };

    if (magic_be == kMachMagic32Be || magic_be == kMachMagic64Be) {
        classify_thin(read_be32(buf.data() + 4), magic_be == kMachMagic64Be);
        return info;
    }
    if (magic_be == kMachMagic32Le || magic_be == kMachMagic64Le) {
        classify_thin(read_le32(buf.data() + 4), magic_be == kMachMagic64Le);
        return info;
    }

    const bool fat_32_be = (magic_be == kFatMagicBe);
    const bool fat_32_le = (magic_be == kFatMagicLe);
    const bool fat_64_be = (magic_be == kFatMagic64Be);
    const bool fat_64_le = (magic_be == kFatMagic64Le);
    if (fat_32_be || fat_32_le || fat_64_be || fat_64_le) {
        const bool is_be = fat_32_be || fat_64_be;
        const bool is_64 = fat_64_be || fat_64_le;
        const std::size_t entry_size = is_64 ? 32u : 20u;
        const std::uint32_t nfat_arch = is_be ? read_be32(buf.data() + 4) : read_le32(buf.data() + 4);
        // Java `.class` files share 0xCAFEBABE, with bytes 4..7 encoding
        // (minor_version << 16 | major_version) where major_version >= 45.
        // Real Mach-O fat binaries carry 1..32 architecture slices and must
        // contain at least the full fat_arch table.
        if (nfat_arch == 0 || nfat_arch > kMaxFatSlices) return info;
        const std::uint64_t required = 8u + static_cast<std::uint64_t>(nfat_arch) * entry_size;
        if (file_size < required || filled < required) return info;
        info.kind = MachOKind::fat;
        info.is_64 = is_64;
        for (std::uint32_t i = 0; i < nfat_arch; ++i) {
            const std::byte* entry_ptr = buf.data() + 8 + static_cast<std::size_t>(i) * entry_size;
            const std::uint32_t cpu_type = is_be ? read_be32(entry_ptr) : read_le32(entry_ptr);
            push_unique(info.archs, cpu_type_name(cpu_type));
        }
        return info;
    }

    return info;
}

Result<UniversalConflictPolicy> parse_universal_conflict_policy(std::string_view text) {
    if (text.empty() || text == "fail") return UniversalConflictPolicy::fail;
    if (text == "arm64" || text == "prefer_arm64") return UniversalConflictPolicy::prefer_arm64;
    if (text == "x64" || text == "prefer_x64") return UniversalConflictPolicy::prefer_x64;
    return fail(Errc::invalid_argument,
                "unsupported conflict policy '" + std::string(text) + "' (expected fail, arm64, or x64)");
}

std::string_view to_string(UniversalConflictPolicy policy) noexcept {
    switch (policy) {
        case UniversalConflictPolicy::fail: return "fail";
        case UniversalConflictPolicy::prefer_arm64: return "arm64";
        case UniversalConflictPolicy::prefer_x64: return "x64";
    }
    return "fail";
}

Result<UniversalMergePlan> plan_universal_merge(const UniversalMergeOptions& options) {
    if (options.arm64_input.empty()) return fail(Errc::invalid_argument, "arm64 input path is required");
    if (options.x64_input.empty()) return fail(Errc::invalid_argument, "x64 input path is required");
    if (options.output_path.empty()) return fail(Errc::invalid_argument, "universal output path is required");
    if (options.lipo_executable.empty()) return fail(Errc::invalid_argument, "lipo executable path is required");

    const stdfs::path arm64_in = normalize_path(options.arm64_input);
    const stdfs::path x64_in = normalize_path(options.x64_input);
    const stdfs::path out_path = normalize_path(options.output_path);

    std::error_code ec;
    const auto st_arm64 = stdfs::status(arm64_in, ec);
    if (ec || !stdfs::exists(st_arm64)) {
        return fail(Errc::not_found, "arm64 input not found: " + fs::to_utf8(arm64_in));
    }
    const auto st_x64 = stdfs::status(x64_in, ec);
    if (ec || !stdfs::exists(st_x64)) {
        return fail(Errc::not_found, "x64 input not found: " + fs::to_utf8(x64_in));
    }
    if (path_equals_or_inside(out_path, arm64_in) || path_equals_or_inside(out_path, x64_in)) {
        return fail(Errc::invalid_argument,
                    "universal output path cannot overlap either input: " + fs::to_utf8(out_path));
    }

    const bool arm64_dir = stdfs::is_directory(st_arm64);
    const bool x64_dir = stdfs::is_directory(st_x64);
    const bool arm64_file = stdfs::is_regular_file(st_arm64);
    const bool x64_file = stdfs::is_regular_file(st_x64);
    if (arm64_dir != x64_dir || (!arm64_dir && (!arm64_file || !x64_file))) {
        return fail(Errc::invalid_argument,
                    "arm64 and x64 inputs must both be directories (.app bundles) or both be Mach-O files");
    }

    UniversalMergePlan plan;
    plan.is_directory = arm64_dir;
    plan.arm64_input = arm64_in;
    plan.x64_input = x64_in;
    plan.output_path = out_path;
    plan.lipo_executable = options.lipo_executable;

    auto plan_file_pair = [&](const std::string& rel, const stdfs::path& fa, const stdfs::path& fx,
                              std::uint32_t mode) -> Result<> {
        DIST_ASSIGN(const MachOInfo ma, inspect_macho(fa));
        DIST_ASSIGN(const MachOInfo mx, inspect_macho(fx));
        const std::string label = rel.empty() ? fs::to_utf8(out_path.filename()) : rel;
        if (ma.is_macho() != mx.is_macho()) {
            return fail(Errc::incompatible,
                        std::format("'{}' is a Mach-O binary in only one input (arm64={}, x64={})", label,
                                    ma.is_macho() ? join_archs(ma.archs) : "non-Mach-O",
                                    mx.is_macho() ? join_archs(mx.archs) : "non-Mach-O"));
        }
        if (ma.is_macho() && mx.is_macho()) {
            if (ma.is_universal_arm64_x64() && mx.is_universal_arm64_x64()) {
                DIST_ASSIGN(const bool same, files_identical(fa, fx));
                UniversalMergeStep step;
                step.action = UniversalMergeAction::copy_file;
                step.relative_path = rel;
                step.mode = mode;
                if (same) {
                    step.arm64_source = fa;
                } else if (options.conflict_policy == UniversalConflictPolicy::prefer_arm64) {
                    step.arm64_source = fa;
                    step.resolved_conflict = true;
                    plan.resolved_conflicts += 1;
                } else if (options.conflict_policy == UniversalConflictPolicy::prefer_x64) {
                    step.arm64_source = fx;
                    step.resolved_conflict = true;
                    plan.resolved_conflicts += 1;
                } else {
                    return fail(Errc::incompatible,
                                std::format("already-universal Mach-O '{}' differs between arm64 and x64 inputs "
                                            "(pass --on-conflict arm64|x64 to resolve)",
                                            label));
                }
                plan.preserved_universal_binaries += 1;
                plan.steps.push_back(std::move(step));
                return {};
            }
            if (const std::string dup = find_overlapping_arch(ma, mx); !dup.empty()) {
                return fail(Errc::incompatible,
                            std::format("Mach-O binary '{}' contains duplicate architecture '{}' in both inputs "
                                        "(arm64 input has [{}], x64 input has [{}])",
                                        label, dup, join_archs(ma.archs), join_archs(mx.archs)));
            }
            UniversalMergeStep step;
            step.action = UniversalMergeAction::lipo_merge;
            step.relative_path = rel;
            step.arm64_source = fa;
            step.x64_source = fx;
            step.mode = mode;
            const stdfs::path target = rel.empty() ? out_path : (out_path / fs::from_utf8(rel));
            step.lipo_args = build_lipo_args(fa, fx, target);
            plan.merged_binaries += 1;
            plan.steps.push_back(std::move(step));
            return {};
        }

        if (!plan.is_directory) {
            return fail(Errc::invalid_argument,
                        std::format("input files are not Mach-O binaries: '{}' and '{}'", fs::to_utf8(fa),
                                    fs::to_utf8(fx)));
        }

        DIST_ASSIGN(const bool same, files_identical(fa, fx));
        UniversalMergeStep step;
        step.action = UniversalMergeAction::copy_file;
        step.relative_path = rel;
        step.mode = mode;
        if (same) {
            step.arm64_source = fa;
        } else if (options.conflict_policy == UniversalConflictPolicy::prefer_arm64) {
            step.arm64_source = fa;
            step.resolved_conflict = true;
            plan.resolved_conflicts += 1;
        } else if (options.conflict_policy == UniversalConflictPolicy::prefer_x64) {
            step.arm64_source = fx;
            step.resolved_conflict = true;
            plan.resolved_conflicts += 1;
        } else {
            return fail(Errc::incompatible,
                        std::format("non-Mach-O file '{}' differs between arm64 and x64 inputs "
                                    "(pass --on-conflict arm64|x64 to resolve)",
                                    rel));
        }
        plan.copied_files += 1;
        plan.steps.push_back(std::move(step));
        return {};
    };

    if (!plan.is_directory) {
        DIST_ASSIGN(const std::uint32_t pa, fs::get_permissions(arm64_in));
        DIST_ASSIGN(const std::uint32_t px, fs::get_permissions(x64_in));
        const std::uint32_t mode = ((pa | px) & 0111u) != 0 ? 0755u : 0644u;
        DIST_TRY(plan_file_pair("", arm64_in, x64_in, mode));
        return plan;
    }

    DIST_ASSIGN(const auto arm64_tree, scan_bundle_tree(arm64_in));
    DIST_ASSIGN(const auto x64_tree, scan_bundle_tree(x64_in));

    std::set<std::string> all_paths;
    for (const auto& [rel, _] : arm64_tree) all_paths.insert(rel);
    for (const auto& [rel, _] : x64_tree) all_paths.insert(rel);

    for (const auto& rel : all_paths) {
        if (options.strip_code_signatures && is_code_signature_path(rel)) {
            UniversalMergeStep step;
            step.action = UniversalMergeAction::skip_signature;
            step.relative_path = rel;
            plan.skipped_signatures += 1;
            plan.steps.push_back(std::move(step));
            continue;
        }
        const auto ita = arm64_tree.find(rel);
        const auto itx = x64_tree.find(rel);
        const bool in_a = ita != arm64_tree.end();
        const bool in_x = itx != x64_tree.end();

        if (!in_a || !in_x) {
            if (!options.allow_arch_only_files) {
                return fail(Errc::incompatible,
                            std::format("path '{}' exists only in {} input", rel, in_a ? "arm64" : "x64"));
            }
            const TreeEntry& only = in_a ? ita->second : itx->second;
            UniversalMergeStep step;
            step.relative_path = rel;
            step.mode = only.mode;
            if (only.kind == TreeEntryKind::directory) {
                step.action = UniversalMergeAction::create_dir;
                plan.directories += 1;
            } else if (only.kind == TreeEntryKind::symlink) {
                step.action = UniversalMergeAction::create_symlink;
                step.symlink_target = only.symlink_target;
                plan.symlinks += 1;
            } else {
                step.action = UniversalMergeAction::copy_file;
                step.arm64_source = only.full_path;
                plan.copied_files += 1;
            }
            plan.steps.push_back(std::move(step));
            continue;
        }

        const TreeEntry& ea = ita->second;
        const TreeEntry& ex = itx->second;
        if (ea.kind != ex.kind) {
            return fail(Errc::incompatible,
                        std::format("entry '{}' has mismatched types (arm64={}, x64={})", rel,
                                    describe_entry_kind(ea.kind), describe_entry_kind(ex.kind)));
        }

        if (ea.kind == TreeEntryKind::directory) {
            UniversalMergeStep step;
            step.action = UniversalMergeAction::create_dir;
            step.relative_path = rel;
            step.mode = 0755;
            plan.directories += 1;
            plan.steps.push_back(std::move(step));
        } else if (ea.kind == TreeEntryKind::symlink) {
            UniversalMergeStep step;
            step.action = UniversalMergeAction::create_symlink;
            step.relative_path = rel;
            step.mode = 0777;
            if (ea.symlink_target == ex.symlink_target) {
                step.symlink_target = ea.symlink_target;
            } else if (options.conflict_policy == UniversalConflictPolicy::prefer_arm64) {
                step.symlink_target = ea.symlink_target;
                step.resolved_conflict = true;
                plan.resolved_conflicts += 1;
            } else if (options.conflict_policy == UniversalConflictPolicy::prefer_x64) {
                step.symlink_target = ex.symlink_target;
                step.resolved_conflict = true;
                plan.resolved_conflicts += 1;
            } else {
                return fail(Errc::incompatible,
                            std::format("symlink '{}' target differs (arm64='{}', x64='{}')", rel, ea.symlink_target,
                                        ex.symlink_target));
            }
            plan.symlinks += 1;
            plan.steps.push_back(std::move(step));
        } else {
            const std::uint32_t mode = ((ea.mode | ex.mode) & 0111u) != 0 ? 0755u : 0644u;
            DIST_TRY(plan_file_pair(rel, ea.full_path, ex.full_path, mode));
        }
    }

    if (plan.merged_binaries == 0 && plan.preserved_universal_binaries == 0) {
        return fail(Errc::invalid_argument,
                    "no Mach-O binaries found in arm64/x64 inputs; nothing to merge into a universal binary");
    }
    return plan;
}

Result<UniversalMergeReport> execute_universal_merge(const UniversalMergePlan& plan,
                                                     const std::shared_ptr<Logger>& logger, bool dry_run,
                                                     const CancelToken& cancel) {
    UniversalMergeReport report;
    report.output_path = plan.output_path;
    report.merged_binaries = plan.merged_binaries;
    report.preserved_universal_binaries = plan.preserved_universal_binaries;
    report.copied_files = plan.copied_files;
    report.directories = plan.directories;
    report.symlinks = plan.symlinks;
    report.skipped_signatures = plan.skipped_signatures;
    report.resolved_conflicts = plan.resolved_conflicts;
    report.dry_run = dry_run;

    auto log_info = [&](std::string_view msg) {
        if (logger) logger->info(msg);
    };

    if (dry_run) {
        for (const auto& step : plan.steps) {
            if (step.action == UniversalMergeAction::lipo_merge) {
                std::string cmd = plan.lipo_executable;
                for (const auto& a : step.lipo_args) {
                    cmd.push_back(' ');
                    cmd += a;
                }
                log_info("[dry-run] " + cmd);
            }
        }
        return report;
    }

    const stdfs::path parent = plan.output_path.parent_path().empty() ? stdfs::path(".") : plan.output_path.parent_path();
    DIST_TRY(fs::create_directories(parent));
    const stdfs::path staging = fs::temp_sibling(plan.output_path, "universal");

    auto cleanup_staging = [&]() { (void)fs::remove_all(staging); };

    if (plan.is_directory) {
        if (auto mk = fs::create_directories(staging); !mk) {
            cleanup_staging();
            return std::unexpected(mk.error());
        }
    }

    for (const auto& step : plan.steps) {
        if (auto c = cancel.check(); !c) {
            cleanup_staging();
            return std::unexpected(c.error());
        }
        const stdfs::path dst = plan.is_directory ? (staging / fs::from_utf8(step.relative_path)) : staging;
        switch (step.action) {
            case UniversalMergeAction::skip_signature:
                break;
            case UniversalMergeAction::create_dir:
                if (auto mk = fs::create_directories(dst); !mk) {
                    cleanup_staging();
                    return std::unexpected(mk.error());
                }
                break;
            case UniversalMergeAction::create_symlink: {
                if (!dst.parent_path().empty()) {
                    if (auto mk = fs::create_directories(dst.parent_path()); !mk) {
                        cleanup_staging();
                        return std::unexpected(mk.error());
                    }
                }
                std::error_code ec;
                stdfs::create_symlink(fs::from_utf8(step.symlink_target), dst, ec);
                if (ec) {
                    cleanup_staging();
                    return fail_system(ec, "create symlink " + fs::to_utf8(dst));
                }
                break;
            }
            case UniversalMergeAction::copy_file: {
                if (!dst.parent_path().empty()) {
                    if (auto mk = fs::create_directories(dst.parent_path()); !mk) {
                        cleanup_staging();
                        return std::unexpected(mk.error());
                    }
                }
                const bool executable = (step.mode & 0111u) != 0;
                if (auto cp = fs::copy_file(step.arm64_source, dst, executable); !cp) {
                    cleanup_staging();
                    return std::unexpected(cp.error());
                }
                break;
            }
            case UniversalMergeAction::lipo_merge: {
                if (!dst.parent_path().empty()) {
                    if (auto mk = fs::create_directories(dst.parent_path()); !mk) {
                        cleanup_staging();
                        return std::unexpected(mk.error());
                    }
                }
                process::SpawnOptions sp;
                sp.executable = fs::from_utf8(plan.lipo_executable);
                sp.args = build_lipo_args(step.arm64_source, step.x64_source, dst);
                log_info("lipo merge " + (step.relative_path.empty() ? fs::to_utf8(plan.output_path) : step.relative_path));
                auto rc = process::run(sp);
                if (!rc) {
                    cleanup_staging();
                    return fail(rc.error().code, "failed to invoke lipo (" + plan.lipo_executable + "): " + rc.error().message);
                }
                if (*rc != 0) {
                    cleanup_staging();
                    return fail(Errc::io, std::format("lipo failed with exit code {} for '{}'", *rc,
                                                      step.relative_path.empty() ? fs::to_utf8(plan.output_path)
                                                                                 : step.relative_path));
                }
                if (auto perm = fs::set_permissions(dst, step.mode); !perm) {
                    cleanup_staging();
                    return std::unexpected(perm.error());
                }
                break;
            }
        }
    }

    std::error_code ec;
    const bool had_existing = stdfs::exists(stdfs::symlink_status(plan.output_path, ec));
    if (had_existing) {
        const stdfs::path backup = fs::temp_sibling(plan.output_path, "old");
        if (auto mv_old = fs::rename_replace(plan.output_path, backup); !mv_old) {
            cleanup_staging();
            return std::unexpected(mv_old.error());
        }
        if (auto mv_new = fs::rename_replace(staging, plan.output_path); !mv_new) {
            (void)fs::rename_replace(backup, plan.output_path);
            cleanup_staging();
            return std::unexpected(mv_new.error());
        }
        (void)fs::remove_all(backup);
    } else {
        if (auto mv_new = fs::rename_replace(staging, plan.output_path); !mv_new) {
            cleanup_staging();
            return std::unexpected(mv_new.error());
        }
    }
    (void)fs::sync_directory(parent);
    return report;
}

}  // namespace distributor::package
