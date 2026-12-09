// SPDX-License-Identifier: MIT
// Tiny argument parser shared by the native executables (no dependency).
#pragma once

#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace distributor::tools {

class Args {
public:
    // `flags` are options without values (e.g. --json); every other "--name"
    // consumes the next argument (or "--name=value"). "--" ends options.
    Args(int argc, char** argv, int first, std::set<std::string> flags) {
        bool rest = false;
        for (int i = first; i < argc; ++i) {
            std::string a = argv[i];
            if (rest) {
                trailing_.push_back(std::move(a));
                continue;
            }
            if (a == "--") {
                rest = true;
                continue;
            }
            if (a.starts_with("--") && a.size() > 2) {
                std::string name = a.substr(2);
                if (const auto eq = name.find('='); eq != std::string::npos) {
                    values_[name.substr(0, eq)].push_back(name.substr(eq + 1));
                } else if (flags.contains(name)) {
                    flags_.insert(name);
                } else if (i + 1 < argc) {
                    values_[name].push_back(argv[++i]);
                } else {
                    missing_value_ = name;
                }
                continue;
            }
            if (a.size() == 2 && a[0] == '-' && a[1] != '-') {
                // Short aliases for common flags.
                if (a == "-v") flags_.insert("verbose");
                else if (a == "-h") flags_.insert("help");
                else if (a == "-q") flags_.insert("quiet");
                else unknown_.push_back(a);
                continue;
            }
            positional_.push_back(std::move(a));
        }
    }

    [[nodiscard]] bool flag(std::string_view name) const { return flags_.contains(std::string(name)); }
    [[nodiscard]] std::optional<std::string> value(std::string_view name) const {
        const auto it = values_.find(std::string(name));
        if (it == values_.end() || it->second.empty()) return std::nullopt;
        return it->second.back();
    }
    [[nodiscard]] std::vector<std::string> values(std::string_view name) const {
        const auto it = values_.find(std::string(name));
        return it == values_.end() ? std::vector<std::string>{} : it->second;
    }
    [[nodiscard]] const std::vector<std::string>& positional() const { return positional_; }
    [[nodiscard]] const std::vector<std::string>& trailing() const { return trailing_; }
    [[nodiscard]] const std::optional<std::string>& missing_value() const { return missing_value_; }
    [[nodiscard]] const std::vector<std::string>& unknown() const { return unknown_; }
    [[nodiscard]] std::vector<std::string> option_names() const {
        std::vector<std::string> out;
        for (const auto& [k, v] : values_) out.push_back(k);
        for (const auto& f : flags_) out.push_back(f);
        return out;
    }

private:
    std::map<std::string, std::vector<std::string>> values_;
    std::set<std::string> flags_;
    std::vector<std::string> positional_;
    std::vector<std::string> trailing_;
    std::vector<std::string> unknown_;
    std::optional<std::string> missing_value_;
};

}  // namespace distributor::tools
