// SPDX-License-Identifier: MIT
// Native Linux distribution package writers (zero external packaging tools):
//   - Debian .deb  (ar + gzip control.tar.gz + zstd data.tar.zst)
//   - RPM v4 .rpm  (lead + SHA-256 sig header + main header + zstd cpio newc)
//   - SquashFS 4.0 (.sqfs, zstd blocks) and AppImage Type-2 assembly
//
// Packages built for system package managers (DEB, RPM) include an
// install_kind marker ("deb" / "rpm") so Distributor's runtime disables
// self-update and never mutates package-manager-owned files.
#pragma once

#include "foundation/Error.hpp"
#include "foundation/Runtime.hpp"
#include "foundation/Version.hpp"
#include "package/Streams.hpp"

#include <cstdint>
#include <filesystem>
#include <string>

namespace distributor::package {

struct LinuxPackageOptions {
    std::filesystem::path input_dir;
    std::filesystem::path output_file;
    std::string app_id;
    std::string app_name;
    std::string summary;
    std::string maintainer;  // "Name <email>" or publisher name
    std::string license = "Proprietary";
    Version version;
    std::string arch;        // "x64" or "arm64"
    std::string entry;       // main executable relative to input_dir
    std::string icon;        // optional icon relative to input_dir
    std::string cli_name;    // optional CLI command symlinked into /usr/bin/<cli_name>
    std::string cli_entry;   // optional CLI executable relative to input_dir
    std::vector<std::string> url_schemes;  // optional custom URL schemes (x-scheme-handler/<scheme>)
    ZstdOptions zstd;
    std::int64_t mtime = 0;
};

struct LinuxPackageResult {
    std::filesystem::path file;
    std::uint64_t size = 0;
    std::string sha256;
};

[[nodiscard]] Result<LinuxPackageResult> create_deb(const LinuxPackageOptions& options, const CancelToken& cancel);
[[nodiscard]] Result<LinuxPackageResult> create_rpm(const LinuxPackageOptions& options, const CancelToken& cancel);

// Inspects an RPM v4 file and validates its lead, signature SHA-256 header
// digest, main header structure and payload digest.
struct RpmSummary {
    std::string name;
    std::string version;
    std::string release;
    std::string arch;
    std::string payload_compressor;
    std::size_t file_count = 0;
};
[[nodiscard]] Result<RpmSummary> verify_rpm(const std::filesystem::path& rpm_file);

// Clean-room SquashFS 4.0 writer with Zstandard compression (128 KiB blocks).
struct SquashFsOptions {
    std::filesystem::path input_dir;
    std::filesystem::path output_file;
    int zstd_level = 6;
    std::int64_t mtime = 0;
};
[[nodiscard]] Result<LinuxPackageResult> create_squashfs(const SquashFsOptions& options, const CancelToken& cancel);

// Builds an AppImage Type-2 binary by staging an AppDir (AppRun, .desktop,
// application files), writing a SquashFS 4.0 filesystem directly onto an
// AppImage Type-2 ELF runtime binary (supplied externally to keep LGPL-2.1
// libfuse out of the MIT codebase).
struct AppImageOptions {
    LinuxPackageOptions pkg;
    std::filesystem::path runtime_binary;  // AppImage/type2-runtime ELF binary
};
[[nodiscard]] Result<LinuxPackageResult> create_appimage(const AppImageOptions& options, const CancelToken& cancel);

// Clean-room portable ZIP archive (DEFLATE via zlib + CRC32) for Windows/macOS/Linux.
[[nodiscard]] Result<LinuxPackageResult> create_portable_zip(const std::filesystem::path& input_dir,
                                                             const std::filesystem::path& output_file,
                                                             std::string_view top_dir, std::string_view os,
                                                             const CancelToken& cancel);

}  // namespace distributor::package
