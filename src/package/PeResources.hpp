// SPDX-License-Identifier: MIT
// Windows PE resource patching (VERSIONINFO + ICO group/frames) for generated
// setup and launcher executables. Pure binary encoders are cross-platform so
// every host can unit-test them; live Win32 UpdateResourceW runs on Windows.
#pragma once

#include "foundation/Error.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace distributor::package {

struct PeResourcePatch {
    std::string product_name;
    std::string company_name;
    std::string file_description;
    std::string file_version;          // e.g. "1.2.3" or "1.2.3.0"
    std::string internal_name;
    std::string original_filename;
    std::filesystem::path icon_ico;    // optional .ico file to embed as RT_GROUP_ICON / RT_ICON
    std::filesystem::path icon_from_exe;  // fallback PE exe to extract RT_GROUP_ICON / RT_ICON from (e.g. main app .exe)
};

struct PeIconFrame {
    std::uint8_t width = 0;
    std::uint8_t height = 0;
    std::uint8_t color_count = 0;
    std::uint8_t reserved = 0;
    std::uint16_t planes = 1;
    std::uint16_t bit_count = 32;
    std::vector<std::byte> data;
};

struct PeIconBundle {
    std::vector<std::byte> group_icon_resource;  // RT_GROUP_ICON payload (GRPICONDIR + GRPICONDIRENTRY[])
    std::vector<PeIconFrame> frames;             // RT_ICON payloads (IDs 1..N)
};

// Encodes a binary Win32 VS_VERSIONINFO resource block (language 0x0409, codepage 0x04B0).
[[nodiscard]] Result<std::vector<std::byte>> build_vs_version_info_blob(const PeResourcePatch& patch);

// Parses a Windows .ico byte buffer into RT_GROUP_ICON + RT_ICON resource payloads.
[[nodiscard]] Result<PeIconBundle> parse_ico_for_pe_resources(std::span<const std::byte> ico_bytes);

// Extracts the primary RT_GROUP_ICON + RT_ICON frames from an existing Windows PE executable
// (e.g. a Flutter or CMake app .exe whose icon was compiled into its resources).
// Returns std::nullopt when the PE has no embedded icon resources (or on non-Windows hosts).
[[nodiscard]] Result<std::optional<PeIconBundle>> extract_pe_icon_bundle(const std::filesystem::path& source_exe);

// Patches VERSIONINFO (and optional .ico or exe-extracted icon) on a Windows PE executable in place.
// Must be called BEFORE appending any SFX bundle payload or Authenticode signature.
// On non-Windows hosts this is a no-op returning success.
[[nodiscard]] Result<> patch_pe_resources(const std::filesystem::path& exe_path, const PeResourcePatch& patch);

}  // namespace distributor::package
