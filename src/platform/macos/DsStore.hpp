// SPDX-License-Identifier: MIT
// Pure C++ Apple .DS_Store (Bud1 + DSDB B-tree + bplist00) generator for macOS
// drag-and-drop DMG Finder windows (compact bounds, icon view, app on left,
// Applications shortcut on right). Portable across all platforms for testing
// and requires no AppleScript or Finder Automation TCC permissions.
#pragma once

#include "foundation/Error.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace distributor::platform::macos {

struct DmgFinderLayout {
    std::string app_bundle_name;  // e.g. "MiniCut.app"
    std::uint32_t window_x = 260;
    std::uint32_t window_y = 220;
    std::uint32_t window_width = 540;
    std::uint32_t window_height = 320;
    std::uint32_t icon_size = 100;
    std::uint32_t text_size = 13;
    std::uint32_t app_x = 145;            // Left side (drag source)
    std::uint32_t app_y = 140;
    std::uint32_t applications_x = 395;   // Right side (drop target)
    std::uint32_t applications_y = 140;
};

// Generates a valid 10,244-byte Apple .DS_Store file configuring the Finder
// window of a DMG root directory so `<app_bundle_name>` appears on the left
// and `Applications` appears on the right in a compact toolbar-free window.
[[nodiscard]] Result<std::vector<std::byte>> build_dmg_ds_store(const DmgFinderLayout& layout);

}  // namespace distributor::platform::macos
