// SPDX-License-Identifier: MIT
// Semantic Versioning 2.0.0 parsing and precedence.
#pragma once

#include "foundation/Error.hpp"

#include <compare>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace distributor {

class Version {
public:
    Version() = default;

    // Accepts "MAJOR.MINOR.PATCH[-prerelease][+build]". A leading 'v' is
    // tolerated for tags such as v1.2.3. Numeric identifiers must not have
    // leading zeros, as required by SemVer.
    [[nodiscard]] static Result<Version> parse(std::string_view text);

    [[nodiscard]] std::uint64_t major() const noexcept { return major_; }
    [[nodiscard]] std::uint64_t minor() const noexcept { return minor_; }
    [[nodiscard]] std::uint64_t patch() const noexcept { return patch_; }
    [[nodiscard]] const std::vector<std::string>& prerelease() const noexcept { return pre_; }
    [[nodiscard]] const std::string& build() const noexcept { return build_; }
    [[nodiscard]] bool is_prerelease() const noexcept { return !pre_.empty(); }

    [[nodiscard]] std::string to_string() const;

    // Precedence per SemVer section 11; build metadata is ignored.
    [[nodiscard]] std::strong_ordering operator<=>(const Version& other) const noexcept;
    [[nodiscard]] bool operator==(const Version& other) const noexcept {
        return (*this <=> other) == std::strong_ordering::equal;
    }

private:
    std::uint64_t major_ = 0;
    std::uint64_t minor_ = 0;
    std::uint64_t patch_ = 0;
    std::vector<std::string> pre_;
    std::string build_;
};

}  // namespace distributor
