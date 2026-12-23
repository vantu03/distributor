// SPDX-License-Identifier: MIT
#include "package/Plist.hpp"

#include "foundation/Fs.hpp"
#include "foundation/Process.hpp"
#include "package/Metadata.hpp"

#include <algorithm>
#include <set>

namespace distributor::package {

namespace stdfs = std::filesystem;

namespace {

std::string xml_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (const char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string_view trim_ws(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return s;
}

// Finds the range [open_tag_start, close_tag_end) of an <array>...</array>
// (or <array/>) starting at or after `search_from`, correctly tracking nested
// <array> elements (such as CFBundleURLSchemes inside CFBundleURLTypes).
struct ArraySpan {
    std::size_t open_start = std::string_view::npos;
    std::size_t close_start = std::string_view::npos;
    std::size_t close_end = std::string_view::npos;
    bool self_closing = false;
};

ArraySpan find_next_array(std::string_view xml, std::size_t search_from) {
    ArraySpan span;
    std::size_t pos = search_from;
    while (pos < xml.size()) {
        const auto lt = xml.find('<', pos);
        if (lt == std::string_view::npos) return {};
        const auto gt = xml.find('>', lt + 1);
        if (gt == std::string_view::npos) return {};
        const std::string_view tag = trim_ws(xml.substr(lt + 1, gt - lt - 1));
        if (tag == "array/") {
            span.open_start = lt;
            span.close_start = lt;
            span.close_end = gt + 1;
            span.self_closing = true;
            return span;
        }
        if (tag == "array") {
            span.open_start = lt;
            int depth = 1;
            std::size_t cur = gt + 1;
            while (cur < xml.size() && depth > 0) {
                const auto nlt = xml.find('<', cur);
                if (nlt == std::string_view::npos) return {};
                const auto ngt = xml.find('>', nlt + 1);
                if (ngt == std::string_view::npos) return {};
                const std::string_view inner = trim_ws(xml.substr(nlt + 1, ngt - nlt - 1));
                if (inner == "array") {
                    ++depth;
                } else if (inner == "/array") {
                    --depth;
                    if (depth == 0) {
                        span.close_start = nlt;
                        span.close_end = ngt + 1;
                        return span;
                    }
                }
                cur = ngt + 1;
            }
            return {};
        }
        // Only skip whitespace or XML comments between <key>...</key> and its value.
        if (tag.starts_with("!--")) {
            const auto comment_end = xml.find("-->", lt + 4);
            if (comment_end == std::string_view::npos) return {};
            pos = comment_end + 3;
            continue;
        }
        return {};
    }
    return {};
}

std::string render_url_type_dict(std::string_view url_name, const std::vector<std::string>& schemes) {
    std::string block;
    block += "\t\t<dict>\n";
    block += "\t\t\t<key>CFBundleTypeRole</key>\n";
    block += "\t\t\t<string>Viewer</string>\n";
    block += "\t\t\t<key>CFBundleURLName</key>\n";
    block += "\t\t\t<string>" + xml_escape(url_name) + "</string>\n";
    block += "\t\t\t<key>CFBundleURLSchemes</key>\n";
    block += "\t\t\t<array>\n";
    for (const auto& s : schemes) {
        block += "\t\t\t\t<string>" + xml_escape(s) + "</string>\n";
    }
    block += "\t\t\t</array>\n";
    block += "\t\t</dict>\n";
    return block;
}

}  // namespace

std::vector<std::string> extract_info_plist_url_schemes(std::string_view plist_xml) {
    std::vector<std::string> found;
    std::set<std::string> seen;

    constexpr std::string_view url_types_key = "<key>CFBundleURLTypes</key>";
    const auto types_pos = plist_xml.find(url_types_key);
    if (types_pos == std::string_view::npos) return found;

    const ArraySpan outer = find_next_array(plist_xml, types_pos + url_types_key.size());
    if (outer.open_start == std::string_view::npos || outer.self_closing) return found;

    const std::string_view types_body = plist_xml.substr(outer.open_start, outer.close_end - outer.open_start);
    constexpr std::string_view schemes_key = "<key>CFBundleURLSchemes</key>";
    std::size_t pos = 0;
    while ((pos = types_body.find(schemes_key, pos)) != std::string_view::npos) {
        pos += schemes_key.size();
        const ArraySpan inner = find_next_array(types_body, pos);
        if (inner.open_start == std::string_view::npos) break;
        if (!inner.self_closing) {
            const std::string_view arr = types_body.substr(inner.open_start, inner.close_end - inner.open_start);
            std::size_t s_pos = 0;
            while ((s_pos = arr.find("<string>", s_pos)) != std::string_view::npos) {
                s_pos += 8;
                const auto s_end = arr.find("</string>", s_pos);
                if (s_end == std::string_view::npos) break;
                const std::string val = to_lower_ascii(trim_ws(arr.substr(s_pos, s_end - s_pos)));
                if (!val.empty() && seen.insert(val).second) {
                    found.push_back(val);
                }
                s_pos = s_end + 9;
            }
        }
        pos = inner.close_end;
    }
    return found;
}

Result<std::string> inject_info_plist_url_schemes(std::string_view plist_xml, std::string_view url_name,
                                                  const std::vector<std::string>& raw_schemes) {
    DIST_ASSIGN(const auto normalized, normalize_url_schemes(raw_schemes));
    if (normalized.empty()) return std::string(plist_xml);
    if (plist_xml.find("<plist") == std::string_view::npos || plist_xml.find("</dict>") == std::string_view::npos) {
        return fail(Errc::corrupt, "Info.plist is not a valid XML property list");
    }

    const auto existing = extract_info_plist_url_schemes(plist_xml);
    std::set<std::string> existing_set(existing.begin(), existing.end());
    std::vector<std::string> missing;
    for (const auto& s : normalized) {
        if (!existing_set.contains(s)) missing.push_back(s);
    }
    if (missing.empty()) return std::string(plist_xml);

    const std::string entry_xml = render_url_type_dict(url_name, missing);
    std::string out(plist_xml);

    constexpr std::string_view url_types_key = "<key>CFBundleURLTypes</key>";
    if (const auto key_pos = out.find(url_types_key); key_pos != std::string::npos) {
        const ArraySpan outer = find_next_array(out, key_pos + url_types_key.size());
        if (outer.open_start == std::string_view::npos) {
            return fail(Errc::corrupt, "Info.plist CFBundleURLTypes does not contain a valid <array>");
        }
        if (outer.self_closing) {
            const std::string expanded = "<array>\n" + entry_xml + "\t</array>";
            out.replace(outer.open_start, outer.close_end - outer.open_start, expanded);
            return out;
        }
        // Insert right before the closing </array> (ensuring a clean leading newline).
        std::string insert_text = entry_xml;
        if (outer.close_start > 0 && out[outer.close_start - 1] != '\n') {
            insert_text = "\n" + insert_text;
        }
        // Preserve closing indentation if </array> is indented on its own line.
        std::size_t line_start = outer.close_start;
        while (line_start > 0 && (out[line_start - 1] == ' ' || out[line_start - 1] == '\t')) --line_start;
        out.insert(line_start, insert_text);
        return out;
    }

    // Insert a brand-new CFBundleURLTypes block right before the top-level </dict> preceding </plist>.
    const auto plist_close = out.rfind("</plist>");
    const auto top_dict_close =
        (plist_close == std::string::npos) ? out.rfind("</dict>") : out.rfind("</dict>", plist_close);
    if (top_dict_close == std::string::npos) {
        return fail(Errc::corrupt, "Info.plist missing closing </dict>");
    }
    std::string block;
    if (top_dict_close > 0 && out[top_dict_close - 1] != '\n') block += "\n";
    block += "\t<key>CFBundleURLTypes</key>\n\t<array>\n";
    block += entry_xml;
    block += "\t</array>\n";
    out.insert(top_dict_close, block);
    return out;
}

Result<bool> patch_app_bundle_url_schemes(const stdfs::path& app_bundle, std::string_view app_id,
                                          const std::vector<std::string>& schemes) {
    DIST_ASSIGN(const auto normalized, normalize_url_schemes(schemes));
    if (normalized.empty()) return false;
    const stdfs::path plist_path = app_bundle / "Contents" / "Info.plist";
    std::error_code ec;
    if (!stdfs::is_regular_file(plist_path, ec)) {
        return fail(Errc::not_found, "macOS bundle Info.plist not found: " + fs::to_utf8(plist_path));
    }
    DIST_ASSIGN(std::string raw, fs::read_file(plist_path, 4u << 20));
    if (raw.starts_with("bplist")) {
#if defined(__APPLE__)
        process::SpawnOptions conv;
        conv.executable = "/usr/bin/plutil";
        conv.args = {"-convert", "xml1", plist_path.string()};
        DIST_ASSIGN(const int rc, process::run(conv));
        if (rc != 0) return fail(Errc::state, "plutil -convert xml1 failed for " + fs::to_utf8(plist_path));
        DIST_ASSIGN(raw, fs::read_file(plist_path, 4u << 20));
#else
        return fail(Errc::unsupported,
                    "binary Info.plist cannot be patched on non-macOS hosts; convert Info.plist to XML first");
#endif
    }
    DIST_ASSIGN(const std::string updated, inject_info_plist_url_schemes(raw, app_id, normalized));
    if (updated == raw) return false;
    DIST_TRY(fs::write_file_atomic(plist_path, updated));
    return true;
}

}  // namespace distributor::package
