// SPDX-License-Identifier: MIT
// macOS Universal Binary (lipo) Mach-O inspection, bundle/binary merge
// planning, and argv-only execution.
//
// Planning is pure inspection + deterministic diffing so Mach-O detection,
// duplicate-architecture rejection, conflict handling, symlink preservation,
// and `_CodeSignature` stripping are unit-tested on every host OS without
// requiring macOS `/usr/bin/lipo`.
#pragma once

#include "foundation/Error.hpp"
#include "foundation/Runtime.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace distributor::package {

enum class MachOKind {
    none,        // not a Mach-O file (e.g. plist, PNG, text, Java .class)
    thin_arm64,  // single-architecture arm64 Mach-O
    thin_x64,    // single-architecture x86_64 Mach-O
    thin_other,  // single-architecture Mach-O for another CPU type
    fat,         // universal / multi-architecture Mach-O (FAT_MAGIC / FAT_MAGIC_64)
};

struct MachOInfo {
    MachOKind kind = MachOKind::none;
    bool is_64 = false;
    // Normalized Distributor architecture labels present in this binary:
    // "arm64", "x64", or other CPU names ("arm", "x86", "ppc", ...).
    std::vector<std::string> archs;

    [[nodiscard]] bool is_macho() const noexcept { return kind != MachOKind::none; }
    [[nodiscard]] bool is_fat() const noexcept { return kind == MachOKind::fat; }
    [[nodiscard]] bool has_arch(std::string_view arch) const noexcept;
    [[nodiscard]] bool is_universal_arm64_x64() const noexcept { return has_arch("arm64") && has_arch("x64"); }
};

// Inspects the leading Mach-O / FAT header bytes of `file`.
// Disambiguates Java `.class` files (which share the 0xCAFEBABE magic) from
// universal Mach-O binaries using `nfat_arch` bounds and file size validation.
[[nodiscard]] Result<MachOInfo> inspect_macho(const std::filesystem::path& file);

enum class UniversalConflictPolicy {
    fail,          // fail if a non-Mach-O file or already-fat binary differs between arm64 and x64
    prefer_arm64,  // pick the arm64 input on non-Mach-O conflicts
    prefer_x64,    // pick the x64 input on non-Mach-O conflicts
};

[[nodiscard]] Result<UniversalConflictPolicy> parse_universal_conflict_policy(std::string_view text);
[[nodiscard]] std::string_view to_string(UniversalConflictPolicy policy) noexcept;

struct UniversalMergeOptions {
    std::filesystem::path arm64_input;
    std::filesystem::path x64_input;
    std::filesystem::path output_path;
    std::string lipo_executable = "/usr/bin/lipo";
    UniversalConflictPolicy conflict_policy = UniversalConflictPolicy::fail;
    // Strip `_CodeSignature/` trees while merging `.app` bundles because
    // signatures are invalidated once Mach-O slices are rewritten by lipo.
    bool strip_code_signatures = true;
    // Allow files/symlinks/directories that exist in only one of the two trees.
    bool allow_arch_only_files = false;
};

enum class UniversalMergeAction {
    create_dir,
    create_symlink,
    copy_file,
    lipo_merge,
    skip_signature,
};

struct UniversalMergeStep {
    UniversalMergeAction action = UniversalMergeAction::copy_file;
    // Relative UTF-8 path inside output_path (empty for single-file merges).
    std::string relative_path;
    std::filesystem::path arm64_source;
    std::filesystem::path x64_source;
    std::string symlink_target;
    std::uint32_t mode = 0644;
    // Exact argv-only lipo command for `lipo_merge` steps (targeting final output path).
    std::vector<std::string> lipo_args;
    bool resolved_conflict = false;
};

struct UniversalMergePlan {
    bool is_directory = false;
    std::filesystem::path arm64_input;
    std::filesystem::path x64_input;
    std::filesystem::path output_path;
    std::string lipo_executable = "/usr/bin/lipo";
    std::vector<UniversalMergeStep> steps;
    std::size_t merged_binaries = 0;
    std::size_t preserved_universal_binaries = 0;
    std::size_t copied_files = 0;
    std::size_t directories = 0;
    std::size_t symlinks = 0;
    std::size_t skipped_signatures = 0;
    std::size_t resolved_conflicts = 0;
};

struct UniversalMergeReport {
    std::filesystem::path output_path;
    std::size_t merged_binaries = 0;
    std::size_t preserved_universal_binaries = 0;
    std::size_t copied_files = 0;
    std::size_t directories = 0;
    std::size_t symlinks = 0;
    std::size_t skipped_signatures = 0;
    std::size_t resolved_conflicts = 0;
    bool dry_run = false;
};

// Plans merging either two single Mach-O binaries or two directory trees
// (such as macOS `.app` bundles) into a single universal output.
[[nodiscard]] Result<UniversalMergePlan> plan_universal_merge(const UniversalMergeOptions& options);

// Executes a planned universal merge into a staging sibling and swaps it
// atomically into `plan.output_path`. When `dry_run` is true, logs the plan
// without touching the filesystem or invoking lipo.
[[nodiscard]] Result<UniversalMergeReport> execute_universal_merge(
    const UniversalMergePlan& plan, const std::shared_ptr<Logger>& logger = {}, bool dry_run = false,
    const CancelToken& cancel = {});

}  // namespace distributor::package
