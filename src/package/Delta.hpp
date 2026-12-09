// SPDX-License-Identifier: MIT
// Signed binary delta packages (.distdelta) using Zstandard prefix patching
// (ZSTD_CCtx_refPrefix / ZSTD_DCtx_refPrefix), with bounded memory limits and
// automatic full-file fallback.
//
// Format (docs/specs/delta-format.md): a Zstandard-compressed pax archive.
// Entry 0 is ".distributor/delta.dsse" (DSSE envelope signed by the release
// role). Subsequent archive entries carry only "patch" and "full" payloads;
// unchanged files ("copy"), directories and symlinks take zero payload bytes.
//
// Applying a delta reads the installed source version strictly read-only,
// verifies source and target SHA-256 digests, and writes a fresh staging tree.
#pragma once

#include "foundation/Crypto.hpp"
#include "foundation/Error.hpp"
#include "foundation/Runtime.hpp"
#include "foundation/Version.hpp"
#include "package/Metadata.hpp"
#include "package/Package.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace distributor::package {

inline constexpr std::string_view delta_extension = ".distdelta";
inline constexpr std::string_view delta_manifest_entry = ".distributor/delta.dsse";
inline constexpr std::string_view payload_type_delta = "application/vnd.distributor.delta+json";
inline constexpr int delta_format_version = 1;
// Maximum individual file size eligible for in-memory prefix patching. Larger
// modified files fall back to streaming "full" entries to keep RAM bounded.
inline constexpr std::uint64_t default_max_patch_file_bytes = 64ull << 20;

enum class DeltaOp { copy, patch, full, dir, symlink };

struct DeltaEntry {
    std::string path;
    DeltaOp op = DeltaOp::full;
    std::uint32_t mode = 0644;
    std::uint64_t size = 0;         // target file size
    std::string sha256;             // target file sha256 (copy/patch/full)
    std::string source_path;        // copy/patch: relative path in source version
    std::string source_sha256;      // patch: expected sha256 of source file
    std::uint64_t source_size = 0;  // patch: expected size of source file
    std::uint64_t patch_size = 0;   // patch: payload size in archive
    std::string target;             // symlink target
};

struct DeltaManifest {
    std::string app_id;
    std::string app_name;
    Version from_version;
    Version to_version;
    std::string os;
    std::string arch;
    std::string entry;
    std::int64_t created = 0;
    std::vector<DeltaEntry> entries;

    [[nodiscard]] Manifest to_target_manifest() const;
};

[[nodiscard]] std::string serialize_delta_manifest(const DeltaManifest& dm);
[[nodiscard]] Result<DeltaManifest> parse_delta_manifest(std::string_view payload);

struct DeltaOptions {
    std::filesystem::path from_package;  // source .distpkg
    std::filesystem::path to_package;    // target .distpkg
    std::filesystem::path output_file;   // output .distdelta
    Root root;                           // trusted root to verify both inputs
    ZstdOptions zstd;
    std::uint64_t max_patch_file_bytes = default_max_patch_file_bytes;
    std::int64_t mtime = 0;
    ProgressFn progress;
};

struct DeltaResult {
    std::filesystem::path file;
    std::uint64_t size = 0;
    std::string sha256;
    std::uint64_t copied_files = 0;
    std::uint64_t patched_files = 0;
    std::uint64_t full_files = 0;
    DeltaManifest manifest;
};

[[nodiscard]] Result<DeltaResult> create_delta(const DeltaOptions& options, const crypto::SecretKey& release_key,
                                               const CancelToken& cancel);

[[nodiscard]] Result<DeltaManifest> read_delta_manifest(const std::filesystem::path& delta_file, const Root& root);

// Applies `delta_file` using `source_dir` (read-only) to build `destination`
// (must not exist). On any failure `destination` is removed.
[[nodiscard]] Result<Manifest> apply_delta(const std::filesystem::path& delta_file,
                                           const std::filesystem::path& source_dir,
                                           const std::filesystem::path& destination, const Root& root,
                                           const ExpectedIdentity& expect, std::string_view expected_from_version,
                                           const ProgressFn& progress, const CancelToken& cancel,
                                           std::uint64_t max_patch_file_bytes = default_max_patch_file_bytes,
                                           const ExtractLimits& limits = {});

}  // namespace distributor::package
