// SPDX-License-Identifier: MIT
#include "foundation/Version.hpp"

#include <algorithm>
#include <charconv>
#include <ranges>

namespace distributor {

namespace {

bool is_numeric(std::string_view s) noexcept {
    return !s.empty() && std::ranges::all_of(s, [](char c) { return c >= '0' && c <= '9'; });
}

bool is_identifier(std::string_view s) noexcept {
    return !s.empty() && std::ranges::all_of(s, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-';
    });
}

Result<std::uint64_t> parse_number(std::string_view s, std::string_view what) {
    if (!is_numeric(s) || (s.size() > 1 && s.front() == '0')) {
        return fail(Errc::invalid_argument, "invalid " + std::string(what) + " '" + std::string(s) + "'");
    }
    std::uint64_t value = 0;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), value);
    if (ec != std::errc{} || ptr != s.data() + s.size()) {
        return fail(Errc::invalid_argument, "version component out of range");
    }
    return value;
}

std::vector<std::string_view> split(std::string_view s, char sep) {
    std::vector<std::string_view> out;
    for (auto part : std::views::split(s, sep)) {
        out.emplace_back(part.begin(), part.end());
    }
    return out;
}

}  // namespace

Result<Version> Version::parse(std::string_view text) {
    if (text.size() > 256) {
        return fail(Errc::invalid_argument, "version string too long");
    }
    std::string_view s = text;
    if (!s.empty() && (s.front() == 'v' || s.front() == 'V')) {
        s.remove_prefix(1);
    }
    Version v;
    if (const auto plus = s.find('+'); plus != std::string_view::npos) {
        const std::string_view build = s.substr(plus + 1);
        if (build.empty()) {
            return fail(Errc::invalid_argument, "empty build metadata in '" + std::string(text) + "'");
        }
        for (auto id : split(build, '.')) {
            if (!is_identifier(id)) {
                return fail(Errc::invalid_argument, "invalid build metadata in '" + std::string(text) + "'");
            }
        }
        v.build_ = std::string(build);
        s = s.substr(0, plus);
    }
    if (const auto dash = s.find('-'); dash != std::string_view::npos) {
        const std::string_view pre = s.substr(dash + 1);
        if (pre.empty()) {
            return fail(Errc::invalid_argument, "empty prerelease in '" + std::string(text) + "'");
        }
        for (auto id : split(pre, '.')) {
            if (!is_identifier(id) || (is_numeric(id) && id.size() > 1 && id.front() == '0')) {
                return fail(Errc::invalid_argument, "invalid prerelease in '" + std::string(text) + "'");
            }
            v.pre_.emplace_back(id);
        }
        s = s.substr(0, dash);
    }
    const auto core = split(s, '.');
    if (core.size() != 3) {
        return fail(Errc::invalid_argument, "version '" + std::string(text) + "' is not MAJOR.MINOR.PATCH");
    }
    DIST_ASSIGN(v.major_, parse_number(core[0], "major version"));
    DIST_ASSIGN(v.minor_, parse_number(core[1], "minor version"));
    DIST_ASSIGN(v.patch_, parse_number(core[2], "patch version"));
    return v;
}

std::string Version::to_string() const {
    std::string out = std::to_string(major_) + "." + std::to_string(minor_) + "." + std::to_string(patch_);
    if (!pre_.empty()) {
        out += '-';
        for (std::size_t i = 0; i < pre_.size(); ++i) {
            if (i) out += '.';
            out += pre_[i];
        }
    }
    if (!build_.empty()) {
        out += '+';
        out += build_;
    }
    return out;
}

std::strong_ordering Version::operator<=>(const Version& other) const noexcept {
    if (auto c = major_ <=> other.major_; c != 0) return c;
    if (auto c = minor_ <=> other.minor_; c != 0) return c;
    if (auto c = patch_ <=> other.patch_; c != 0) return c;
    if (pre_.empty() || other.pre_.empty()) {
        // A release has higher precedence than any of its prereleases.
        return other.pre_.size() == 0 ? (pre_.empty() ? std::strong_ordering::equal : std::strong_ordering::less)
                                      : std::strong_ordering::greater;
    }
    const std::size_t n = std::min(pre_.size(), other.pre_.size());
    for (std::size_t i = 0; i < n; ++i) {
        const auto& a = pre_[i];
        const auto& b = other.pre_[i];
        const bool an = is_numeric(a);
        const bool bn = is_numeric(b);
        if (an && bn) {
            if (auto c = a.size() <=> b.size(); c != 0) return c;  // no leading zeros
            if (auto c = a <=> b; c != 0) return c;
        } else if (an != bn) {
            return an ? std::strong_ordering::less : std::strong_ordering::greater;
        } else if (auto c = a <=> b; c != 0) {
            return c;
        }
    }
    return pre_.size() <=> other.pre_.size();
}

}  // namespace distributor
