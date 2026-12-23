// SPDX-License-Identifier: MIT
// Cross-platform Apple XML Info.plist CFBundleURLTypes helper.
// Injects custom URL schemes into a macOS .app/Contents/Info.plist without
// duplicating existing schemes or disturbing unrelated keys.
#pragma once

#include "foundation/Error.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace distributor::package {

// Extracts all lowercase URL schemes currently declared inside
// CFBundleURLTypes -> CFBundleURLSchemes in an XML Info.plist document.
[[nodiscard]] std::vector<std::string> extract_info_plist_url_schemes(std::string_view plist_xml);

// Returns an updated XML Info.plist string with any missing schemes from
// `schemes` added under CFBundleURLTypes (with CFBundleURLName = `url_name`
// and CFBundleTypeRole = Viewer). Idempotent: already-declared schemes are
// skipped, and if none need adding the original XML is returned unchanged.
[[nodiscard]] Result<std::string> inject_info_plist_url_schemes(std::string_view plist_xml,
                                                                  std::string_view url_name,
                                                                  const std::vector<std::string>& schemes);

// Patches `<app_bundle>/Contents/Info.plist` in place (converting binary
// plists to xml1 via /usr/bin/plutil on macOS if necessary).
// Returns true if Info.plist was modified, false if all schemes were already present.
[[nodiscard]] Result<bool> patch_app_bundle_url_schemes(const std::filesystem::path& app_bundle,
                                                        std::string_view app_id,
                                                        const std::vector<std::string>& schemes);

}  // namespace distributor::package
