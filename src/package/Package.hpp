// SPDX-License-Identifier: MIT
// Distributor package (.distpkg) creation, inspection and secure extraction.
//
// Format (docs/specs/package-format.md): a Zstandard-compressed POSIX pax
// archive. Entry 0 is ".distributor/manifest.dsse", a DSSE envelope over the
// manifest JSON signed by the release role. The remaining entries are the
// application tree, in exactly the order listed by the manifest, each with a
// SHA-256 digest. Extraction verifies the signature before writing anything
// and verifies every byte against the manifest while streaming.
#pragma once

#include "foundation/Crypto.hpp"
#include "foundation/Error.hpp"
#include "foundation/Runtime.hpp"
#include "foundation/Version.hpp"
#include "package/Metadata.hpp"
#include "package/Streams.hpp"
#include "package/Tar.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace distributor::package {

inline constexpr std::string_view package_extension = ".distpkg";
inline constexpr std::string_view manifest_entry = ".distributor/manifest.dsse";
inline constexpr int manifest_format_version = 1;

struct FileEntry {
    std::string path;
    tar::EntryType type = tar::EntryType::file;
    std::uint32_t mode = 0644;
    std::uint64_t size = 0;
    std::string sha256;  // files only
    std::string target;  // symlinks only
};

struct Manifest {
    std::string app_id;
    std::string app_name;
    Version version;
    std::string os;
    std::string arch;
    std::string entry;  // main executable, relative to the package root
    std::int64_t created = 0;
    std::vector<FileEntry> files;
    std::vector<std::string> url_schemes;  // optional custom URL schemes (RFC 3986, lowercase)

    [[nodiscard]] std::uint64_t total_bytes() const noexcept;
};

[[nodiscard]] std::string serialize_manifest(const Manifest& manifest);
[[nodiscard]] Result<Manifest> parse_manifest(std::string_view payload);

// Validates a relative package path for the target OS (no traversal,
// absolute paths, reserved names or characters).
[[nodiscard]] Result<> validate_relative_path(std::string_view path, std::string_view target_os);

struct PackOptions {
    std::filesystem::path input_dir;
    std::filesystem::path output_file;
    std::string app_id;
    std::string app_name;
    Version version;
    std::string os;
    std::string arch;
    std::string entry;
    ZstdOptions zstd;
    std::int64_t mtime = 0;  // SOURCE_DATE_EPOCH-style fixed timestamp
    ProgressFn progress;
    std::vector<std::string> url_schemes;
};

struct PackResult {
    std::filesystem::path file;
    std::uint64_t size = 0;
    std::string sha256;
    Manifest manifest;
};

[[nodiscard]] Result<PackResult> create_package(const PackOptions& options, const crypto::SecretKey& release_key,
                                                const CancelToken& cancel);

// Plain portable archive (zstd-compressed pax tar of the application tree
// under `top_dir/`), extractable with standard tools: tar --zstd -xf.
[[nodiscard]] Result<PackResult> create_portable_archive(const std::filesystem::path& input_dir,
                                                         const std::filesystem::path& output_file,
                                                         std::string_view top_dir, std::string_view os,
                                                         const ZstdOptions& zstd, std::int64_t mtime,
                                                         const CancelToken& cancel);

struct ExtractLimits {
    std::uint64_t max_total_bytes = 64ull << 30;  // 64 GiB of application data
    std::size_t max_entries = 1'000'000;
};

struct ExpectedIdentity {
    std::string app_id;
    std::string os;
    std::string arch;
    std::optional<Version> version;
};

// Reads and verifies the signed manifest without extracting.
[[nodiscard]] Result<Manifest> read_manifest(const std::filesystem::path& package, const Root& root);

// Extracts into `destination`, which must not exist. On any failure the
// partially written destination is removed.
[[nodiscard]] Result<Manifest> extract_package(const std::filesystem::path& package,
                                               const std::filesystem::path& destination, const Root& root,
                                               const ExpectedIdentity& expect, const ProgressFn& progress,
                                               const CancelToken& cancel, const ExtractLimits& limits = {});

// Re-hashes an extracted tree against its manifest (repair / health checks).
[[nodiscard]] Result<> verify_tree(const std::filesystem::path& root_dir, const Manifest& manifest);

}  // namespace distributor::package
