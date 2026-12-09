// SPDX-License-Identifier: MIT
// Self-extracting installer bundles.
//
//   [ stub executable ][ payload (uncompressed pax tar) ][ footer (96 bytes) ]
//
// The payload is appended BEFORE code signing, so on Windows the Authenticode
// signature (appended after the footer as the certificate table) covers it.
// The reader therefore looks for the footer either at the end of the file or
// immediately before the PE certificate table.
#pragma once

#include "foundation/Crypto.hpp"
#include "foundation/Error.hpp"
#include "package/Streams.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace distributor::package {

inline constexpr std::size_t bundle_footer_size = 96;

struct BundleLocation {
    std::uint64_t payload_offset = 0;
    std::uint64_t payload_size = 0;
    crypto::Sha256Digest payload_sha256{};
};

struct BundleFile {
    std::string name;  // flat file name inside the payload
    std::filesystem::path source;
    bool executable = false;
};

// Writes stub + payload + footer to `output` (replacing it atomically).
[[nodiscard]] Result<BundleLocation> create_bundle(const std::filesystem::path& stub,
                                                   const std::vector<BundleFile>& files,
                                                   const std::filesystem::path& output);

// Locates and integrity-checks the payload of `executable`. Returns
// std::nullopt when the file carries no payload (a plain stub).
[[nodiscard]] Result<std::optional<BundleLocation>> find_bundle(const std::filesystem::path& executable);

// Extracts the payload files into `destination` (must not exist).
[[nodiscard]] Result<std::vector<std::string>> extract_bundle(const std::filesystem::path& executable,
                                                              const BundleLocation& location,
                                                              const std::filesystem::path& destination);

// Offset of the PE certificate table (Authenticode), if the file is a signed PE.
[[nodiscard]] std::optional<std::uint64_t> pe_certificate_table_offset(std::span<const std::byte> head,
                                                                       std::uint64_t file_size);

}  // namespace distributor::package
