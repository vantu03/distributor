// SPDX-License-Identifier: MIT
#include "package/Metadata.hpp"

#include "foundation/Runtime.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <format>
#include <set>

namespace distributor::package {

using nlohmann::json;

namespace {

Result<json> parse_object(std::string_view text, std::string_view what) {
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return fail(Errc::corrupt, std::string(what) + " is not a JSON object");
    return j;
}

Result<std::string> str(const json& j, const char* key, std::string_view what, bool required = true) {
    const auto it = j.find(key);
    if (it == j.end() || it->is_null()) {
        if (!required) return std::string();
        return fail(Errc::corrupt, std::format("{}: missing '{}'", what, key));
    }
    if (!it->is_string()) return fail(Errc::corrupt, std::format("{}: '{}' must be a string", what, key));
    return it->get<std::string>();
}

Result<std::uint64_t> uint(const json& j, const char* key, std::string_view what) {
    const auto it = j.find(key);
    if (it == j.end() || !it->is_number_unsigned()) {
        return fail(Errc::corrupt, std::format("{}: '{}' must be a non-negative integer", what, key));
    }
    return it->get<std::uint64_t>();
}

Result<std::int64_t> timestamp(const json& j, const char* key, std::string_view what, bool required = true) {
    DIST_ASSIGN(const std::string text, str(j, key, what, required));
    if (text.empty()) return std::int64_t{0};
    return platform::parse_rfc3339(text);
}

Result<> check_type(const json& j, std::string_view type, std::string_view what) {
    DIST_ASSIGN(const std::string t, str(j, "_type", what));
    if (t != type) return fail(Errc::corrupt, std::format("{}: _type is '{}', expected '{}'", what, t, type));
    DIST_ASSIGN(const std::uint64_t spec, uint(j, "spec_version", what));
    if (spec != metadata_spec_version) {
        return fail(Errc::incompatible, std::format("{}: unsupported spec_version {}", what, spec));
    }
    return {};
}

Result<RoleKeys> parse_role(const json& roles, const char* name, const std::map<std::string, crypto::PublicKey>& keys) {
    const auto it = roles.find(name);
    if (it == roles.end() || !it->is_object()) return fail(Errc::corrupt, std::format("root: missing role '{}'", name));
    RoleKeys role;
    DIST_ASSIGN(const std::uint64_t threshold, uint(*it, "threshold", "root role"));
    const auto ids = it->find("keyids");
    if (ids == it->end() || !ids->is_array()) return fail(Errc::corrupt, "root role: keyids must be an array");
    std::set<std::string> unique;
    for (const auto& id : *ids) {
        if (!id.is_string()) return fail(Errc::corrupt, "root role: key id must be a string");
        const std::string s = id.get<std::string>();
        if (!keys.contains(s)) return fail(Errc::corrupt, "root role references unknown key " + s);
        if (unique.insert(s).second) role.key_ids.push_back(s);
    }
    if (threshold == 0 || threshold > role.key_ids.size()) {
        return fail(Errc::corrupt, std::format("root role '{}': threshold {} with {} keys", name, threshold,
                                               role.key_ids.size()));
    }
    role.threshold = static_cast<std::size_t>(threshold);
    return role;
}

}  // namespace

bool is_valid_app_id(std::string_view id) noexcept {
    // Reverse-DNS style identifiers: [A-Za-z0-9] plus '.', '-', '_', no leading
    // dot, max 128. Used in filesystem paths, so nothing else is allowed.
    if (id.empty() || id.size() > 128 || id.front() == '.' || id.front() == '-' || id.back() == '.') return false;
    if (id.find("..") != std::string_view::npos) return false;
    return std::ranges::all_of(id, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' ||
               c == '_';
    });
}

bool is_valid_channel(std::string_view channel) noexcept {
    if (channel.empty() || channel.size() > 64) return false;
    return std::ranges::all_of(channel, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
    });
}

bool is_hex_sha256(std::string_view s) noexcept {
    return s.size() == 64 && std::ranges::all_of(s, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

bool is_reserved_url_scheme(std::string_view s) noexcept {
    // Deny well-known web, browser, OS, and script execution schemes so an app
    // cannot accidentally or maliciously hijack system protocol handlers.
    static constexpr std::string_view reserved[] = {
        "about",      "android-app", "blob",       "chrome",     "cmd",         "content",
        "data",       "edge",        "file",       "firefox",    "ftp",         "ftps",
        "http",       "https",       "intent",     "itms",       "itms-apps",   "javascript",
        "ldap",       "ldaps",       "mailto",     "market",     "ms-settings", "ms-windows-store",
        "news",       "nntp",        "rlogin",     "safari",     "search-ms",   "sftp",
        "shell",      "smb",         "sms",        "ssh",        "tel",         "telnet",
        "urn",        "vbscript",    "view-source","ws",         "wss",
    };
    return std::ranges::find(reserved, s) != std::end(reserved);
}

bool is_valid_url_scheme(std::string_view scheme) noexcept {
    // Minimum length 2 avoids single-letter Windows drive-letter collisions (c:, d:, ...).
    if (scheme.size() < 2 || scheme.size() > 64) return false;
    if (scheme.front() < 'a' || scheme.front() > 'z') return false;
    for (const char c : scheme) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.';
        if (!ok) return false;
    }
    return !is_reserved_url_scheme(scheme);
}

Result<std::vector<std::string>> normalize_url_schemes(const std::vector<std::string>& raw) {
    constexpr std::size_t max_schemes = 32;
    std::vector<std::string> out;
    out.reserve(raw.size());
    std::set<std::string> seen;
    for (const auto& item : raw) {
        std::string lower;
        lower.reserve(item.size());
        for (const char c : item) {
            lower.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c);
        }
        if (lower.empty()) {
            return fail(Errc::invalid_argument, "URL scheme must not be empty");
        }
        if (lower.find("://") != std::string::npos || lower.find(':') != std::string::npos ||
            lower.find('/') != std::string::npos) {
            return fail(Errc::invalid_argument,
                        std::format("invalid URL scheme '{}' (specify scheme name only without '://', e.g. 'myapp')",
                                    item));
        }
        if (lower.size() < 2 || lower.size() > 64 || lower.front() < 'a' || lower.front() > 'z' ||
            !std::ranges::all_of(lower, [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.';
            })) {
            return fail(Errc::invalid_argument,
                        std::format("invalid URL scheme '{}' (must match RFC 3986 [a-z][a-z0-9+.-]{{1,63}})", item));
        }
        if (is_reserved_url_scheme(lower)) {
            return fail(Errc::invalid_argument,
                        std::format("refusing to register reserved/system URL scheme '{}'", lower));
        }
        if (seen.insert(lower).second) {
            if (out.size() >= max_schemes) {
                return fail(Errc::limit_exceeded, std::format("too many URL schemes (maximum {})", max_schemes));
            }
            out.push_back(std::move(lower));
        }
    }
    return out;
}

std::string join_url_schemes(const std::vector<std::string>& schemes, char sep) {
    std::string out;
    for (std::size_t i = 0; i < schemes.size(); ++i) {
        if (i > 0) out.push_back(sep);
        out += schemes[i];
    }
    return out;
}

std::vector<std::string> split_url_schemes(std::string_view joined, char sep) {
    std::vector<std::string> out;
    std::size_t pos = 0;
    while (pos <= joined.size()) {
        const auto next = joined.find(sep, pos);
        const std::string_view part =
            (next == std::string_view::npos) ? joined.substr(pos) : joined.substr(pos, next - pos);
        if (!part.empty()) out.emplace_back(part);
        if (next == std::string_view::npos) break;
        pos = next + 1;
    }
    return out;
}

Result<> check_not_expired(std::int64_t expires, std::int64_t now, std::string_view what) {
    if (expires <= now) {
        return fail(Errc::expired, std::format("{} expired at {}", what, platform::format_rfc3339(expires)));
    }
    return {};
}

std::string serialize_root(const Root& root) {
    json keys = json::object();
    for (const auto& [id, pk] : root.keys) keys[id] = {{"keytype", "ed25519"}, {"public", crypto::base64(pk)}};
    auto role = [](const RoleKeys& r) { return json{{"keyids", r.key_ids}, {"threshold", r.threshold}}; };
    const json j = {{"_type", "root"},
                    {"spec_version", metadata_spec_version},
                    {"version", root.version},
                    {"expires", platform::format_rfc3339(root.expires)},
                    {"app_id", root.app_id},
                    {"keys", keys},
                    {"roles", {{"root", role(root.root)}, {"release", role(root.release)}}}};
    return j.dump(2) + "\n";
}

Result<Root> parse_root(std::string_view payload) {
    DIST_ASSIGN(const json j, parse_object(payload, "root"));
    DIST_TRY(check_type(j, "root", "root"));
    Root r;
    DIST_ASSIGN(r.version, uint(j, "version", "root"));
    if (r.version == 0) return fail(Errc::corrupt, "root: version must be >= 1");
    DIST_ASSIGN(r.expires, timestamp(j, "expires", "root"));
    DIST_ASSIGN(r.app_id, str(j, "app_id", "root"));
    if (!is_valid_app_id(r.app_id)) return fail(Errc::corrupt, "root: invalid app_id");
    const auto keys = j.find("keys");
    if (keys == j.end() || !keys->is_object() || keys->size() > 64) return fail(Errc::corrupt, "root: invalid keys");
    for (const auto& [id, k] : keys->items()) {
        if (!k.is_object()) return fail(Errc::corrupt, "root: invalid key entry");
        DIST_ASSIGN(const std::string type, str(k, "keytype", "root key"));
        if (type != "ed25519") return fail(Errc::unsupported, "root: unsupported key type " + type);
        DIST_ASSIGN(const std::string b64, str(k, "public", "root key"));
        DIST_ASSIGN(const crypto::PublicKey pk, parse_public_key_b64(b64));
        if (crypto::key_id(pk) != id) return fail(Errc::corrupt, "root: key id does not match key material");
        r.keys.emplace(id, pk);
    }
    const auto roles = j.find("roles");
    if (roles == j.end() || !roles->is_object()) return fail(Errc::corrupt, "root: missing roles");
    DIST_ASSIGN(r.root, parse_role(*roles, "root", r.keys));
    DIST_ASSIGN(r.release, parse_role(*roles, "release", r.keys));
    return r;
}

Result<Root> verify_initial_root(std::string_view envelope_json) {
    DIST_ASSIGN(const Envelope env, parse_envelope(envelope_json, 1u << 20));
    DIST_ASSIGN(Root root, parse_root(env.payload));
    if (auto ok = verify_threshold(env, payload_type_root, root.keys, root.root.key_ids, root.root.threshold); !ok) {
        return rethrow(ok.error(), "root metadata");
    }
    return root;
}

Result<Root> verify_next_root(const Root& trusted, std::string_view envelope_json) {
    DIST_ASSIGN(const Envelope env, parse_envelope(envelope_json, 1u << 20));
    DIST_ASSIGN(Root next, parse_root(env.payload));
    if (next.version != trusted.version + 1) {
        return fail(Errc::rollback_detected,
                    std::format("root version {} does not follow trusted version {}", next.version, trusted.version));
    }
    if (next.app_id != trusted.app_id) return fail(Errc::untrusted, "root rotation changes app_id");
    if (auto ok = verify_threshold(env, payload_type_root, trusted.keys, trusted.root.key_ids, trusted.root.threshold); !ok) {
        return rethrow(ok.error(), std::format("root v{} (signatures by previous root keys)", next.version));
    }
    if (auto ok = verify_threshold(env, payload_type_root, next.keys, next.root.key_ids, next.root.threshold); !ok) {
        return rethrow(ok.error(), std::format("root v{} (signatures by its own root keys)", next.version));
    }
    return next;
}

std::string serialize_release_index(const ReleaseIndex& index) {
    json releases = json::array();
    for (const auto& r : index.releases) {
        json artifacts = json::array();
        for (const auto& a : r.artifacts) {
            json aj = {{"os", a.os},
                       {"arch", a.arch},
                       {"kind", a.kind == ArtifactKind::full ? "full" : "delta"},
                       {"url", a.url},
                       {"size", a.size},
                       {"sha256", a.sha256}};
            if (a.kind == ArtifactKind::delta) aj["from"] = a.from_version;
            artifacts.push_back(std::move(aj));
        }
        json rj = {{"version", r.version.to_string()},
                   {"mandatory", r.mandatory},
                   {"published", platform::format_rfc3339(r.published)},
                   {"artifacts", artifacts}};
        if (!r.build.empty()) rj["build"] = r.build;
        if (!r.notes.empty()) rj["notes"] = r.notes;
        if (!r.notes_url.empty()) rj["notes_url"] = r.notes_url;
        if (!r.min_app_version.empty()) rj["min_app_version"] = r.min_app_version;
        if (!r.min_os_version.empty()) rj["min_os_version"] = r.min_os_version;
        releases.push_back(std::move(rj));
    }
    const json j = {{"_type", "release"},
                    {"spec_version", metadata_spec_version},
                    {"version", index.version},
                    {"expires", platform::format_rfc3339(index.expires)},
                    {"published", platform::format_rfc3339(index.published)},
                    {"app_id", index.app_id},
                    {"channel", index.channel},
                    {"releases", releases}};
    return j.dump(2) + "\n";
}

Result<ReleaseIndex> parse_release_index(std::string_view payload) {
    DIST_ASSIGN(const json j, parse_object(payload, "release index"));
    DIST_TRY(check_type(j, "release", "release index"));
    ReleaseIndex idx;
    DIST_ASSIGN(idx.version, uint(j, "version", "release index"));
    DIST_ASSIGN(idx.expires, timestamp(j, "expires", "release index"));
    DIST_ASSIGN(idx.published, timestamp(j, "published", "release index", false));
    DIST_ASSIGN(idx.app_id, str(j, "app_id", "release index"));
    DIST_ASSIGN(idx.channel, str(j, "channel", "release index"));
    if (!is_valid_app_id(idx.app_id) || !is_valid_channel(idx.channel)) {
        return fail(Errc::corrupt, "release index: invalid app_id or channel");
    }
    const auto releases = j.find("releases");
    if (releases == j.end() || !releases->is_array() || releases->size() > 10000) {
        return fail(Errc::corrupt, "release index: invalid releases array");
    }
    std::set<std::string> seen_versions;
    for (const auto& rj : *releases) {
        if (!rj.is_object()) return fail(Errc::corrupt, "release index: invalid release");
        Release r;
        DIST_ASSIGN(const std::string vtext, str(rj, "version", "release"));
        DIST_ASSIGN(r.version, Version::parse(vtext));
        if (!seen_versions.insert(r.version.to_string()).second) {
            return fail(Errc::corrupt, "release index: duplicate version " + vtext);
        }
        DIST_ASSIGN(r.build, str(rj, "build", "release", false));
        DIST_ASSIGN(r.notes, str(rj, "notes", "release", false));
        DIST_ASSIGN(r.notes_url, str(rj, "notes_url", "release", false));
        DIST_ASSIGN(r.min_app_version, str(rj, "min_app_version", "release", false));
        DIST_ASSIGN(r.min_os_version, str(rj, "min_os_version", "release", false));
        DIST_ASSIGN(r.published, timestamp(rj, "published", "release", false));
        if (const auto m = rj.find("mandatory"); m != rj.end()) {
            if (!m->is_boolean()) return fail(Errc::corrupt, "release: mandatory must be boolean");
            r.mandatory = m->get<bool>();
        }
        const auto arts = rj.find("artifacts");
        if (arts == rj.end() || !arts->is_array() || arts->size() > 256) {
            return fail(Errc::corrupt, "release: invalid artifacts");
        }
        for (const auto& aj : *arts) {
            if (!aj.is_object()) return fail(Errc::corrupt, "release: invalid artifact");
            Artifact a;
            DIST_ASSIGN(a.os, str(aj, "os", "artifact"));
            DIST_ASSIGN(a.arch, str(aj, "arch", "artifact"));
            DIST_ASSIGN(const std::string kind, str(aj, "kind", "artifact"));
            if (kind == "full") {
                a.kind = ArtifactKind::full;
            } else if (kind == "delta") {
                a.kind = ArtifactKind::delta;
                DIST_ASSIGN(a.from_version, str(aj, "from", "artifact"));
            } else {
                continue;  // unknown artifact kinds are ignored for forward compatibility
            }
            DIST_ASSIGN(a.url, str(aj, "url", "artifact"));
            DIST_ASSIGN(a.size, uint(aj, "size", "artifact"));
            DIST_ASSIGN(a.sha256, str(aj, "sha256", "artifact"));
            if (!is_hex_sha256(a.sha256)) return fail(Errc::corrupt, "artifact: sha256 must be lowercase hex");
            if (a.url.empty() || a.url.find_first_of("\r\n\t ") != std::string::npos) {
                return fail(Errc::corrupt, "artifact: invalid url");
            }
            r.artifacts.push_back(std::move(a));
        }
        idx.releases.push_back(std::move(r));
    }
    std::ranges::sort(idx.releases, [](const Release& a, const Release& b) { return a.version > b.version; });
    return idx;
}

Result<ReleaseIndex> verify_release_index(const Root& root, std::string_view envelope_json,
                                          const ReleaseIndexExpectations& expect) {
    DIST_ASSIGN(const Envelope env, parse_envelope(envelope_json, 16u << 20));
    if (auto ok = verify_threshold(env, payload_type_release, root.keys, root.release.key_ids, root.release.threshold);
        !ok) {
        return rethrow(ok.error(), "release index");
    }
    DIST_ASSIGN(ReleaseIndex idx, parse_release_index(env.payload));
    if (idx.app_id != expect.app_id) {
        return fail(Errc::untrusted, std::format("release index is for '{}', expected '{}'", idx.app_id, expect.app_id));
    }
    if (idx.app_id != root.app_id) return fail(Errc::untrusted, "release index app_id differs from root");
    if (idx.channel != expect.channel) {
        return fail(Errc::untrusted, std::format("release index is for channel '{}', expected '{}'", idx.channel,
                                                 expect.channel));
    }
    if (idx.version < expect.min_metadata_version) {
        return fail(Errc::rollback_detected,
                    std::format("release index version {} is older than previously seen {}", idx.version,
                                expect.min_metadata_version));
    }
    DIST_TRY(check_not_expired(idx.expires, expect.now, "release index"));
    return idx;
}

std::string server_manifest_signing_message(std::string_view app_id, const Version& version,
                                            std::string_view platform_key, const ServerManifestPlatform& entry) {
    return std::format("distributor-manifest-v1\n{}\n{}\n{}\n{}\n{}\n{}\n", app_id, version.to_string(),
                       platform_key, entry.download_url, entry.sha256, entry.size);
}

void sign_server_manifest_platform(const ServerManifest& manifest, std::string_view platform_key,
                                   ServerManifestPlatform& entry, const crypto::SecretKey& release_key) {
    const std::string msg = server_manifest_signing_message(manifest.app_id, manifest.version, platform_key, entry);
    const auto sig = release_key.sign(std::as_bytes(std::span(msg)));
    entry.signature = crypto::base64(sig);
    entry.key_id = crypto::key_id(release_key.public_key());
}

Result<> verify_server_manifest_platform_with_key(const ServerManifest& manifest, std::string_view platform_key,
                                                  const ServerManifestPlatform& entry,
                                                  const crypto::PublicKey& public_key) {
    if (entry.signature.empty()) {
        return fail(Errc::signature_invalid, "manifest platform '" + std::string(platform_key) + "' has no signature");
    }
    DIST_ASSIGN(const auto sig, crypto::unbase64(entry.signature));
    if (sig.size() != crypto::signature_size) {
        return fail(Errc::signature_invalid, "manifest signature must be 64 bytes");
    }
    if (!entry.key_id.empty() && entry.key_id != crypto::key_id(public_key)) {
        return fail(Errc::untrusted, "manifest key_id does not match trusted public key");
    }
    const std::string msg = server_manifest_signing_message(manifest.app_id, manifest.version, platform_key, entry);
    if (!crypto::verify(public_key, std::as_bytes(std::span(msg)), sig)) {
        return fail(Errc::signature_invalid,
                    "manifest Ed25519 signature verification failed for " + std::string(platform_key));
    }
    return {};
}

Result<> verify_server_manifest_platform(const ServerManifest& manifest, std::string_view platform_key,
                                         const ServerManifestPlatform& entry, const Root& root) {
    if (entry.signature.empty()) {
        return fail(Errc::signature_invalid, "manifest platform '" + std::string(platform_key) + "' has no signature");
    }
    if (!manifest.app_id.empty() && manifest.app_id != root.app_id) {
        return fail(Errc::untrusted,
                    std::format("manifest app_id '{}' differs from trusted root '{}'", manifest.app_id, root.app_id));
    }
    DIST_ASSIGN(const auto sig, crypto::unbase64(entry.signature));
    if (sig.size() != crypto::signature_size) {
        return fail(Errc::signature_invalid, "manifest signature must be 64 bytes");
    }
    const std::string msg = server_manifest_signing_message(manifest.app_id, manifest.version, platform_key, entry);
    for (const auto& kid : root.release.key_ids) {
        if (!entry.key_id.empty() && kid != entry.key_id) continue;
        const auto it = root.keys.find(kid);
        if (it == root.keys.end()) continue;
        if (crypto::verify(it->second, std::as_bytes(std::span(msg)), sig)) return {};
    }
    return fail(Errc::signature_invalid,
                "manifest Ed25519 signature is not trusted for " + std::string(platform_key));
}

std::string serialize_server_manifest(const ServerManifest& m) {
    json plats = json::object();
    for (const auto& [key, p] : m.platforms) {
        json pj = {{"download_url", p.download_url},
                   {"sha256", p.sha256},
                   {"size", p.size},
                   {"signature", p.signature},
                   {"in_app_install", p.in_app_install}};
        if (!p.key_id.empty()) pj["key_id"] = p.key_id;
        plats[key] = std::move(pj);
    }
    json j = {{"format_version", m.format_version},
              {"app_id", m.app_id},
              {"channel", m.channel},
              {"version", m.version.to_string()},
              {"mandatory", m.mandatory},
              {"platforms", std::move(plats)}};
    if (m.published != 0) j["published"] = platform::format_rfc3339(m.published);
    if (m.expires != 0) j["expires"] = platform::format_rfc3339(m.expires);
    if (!m.notes.empty()) j["notes"] = m.notes;
    if (!m.notes_url.empty()) j["notes_url"] = m.notes_url;
    if (!m.min_app_version.empty()) j["min_app_version"] = m.min_app_version;
    if (!m.min_os_version.empty()) j["min_os_version"] = m.min_os_version;
    return j.dump(2) + "\n";
}

Result<ServerManifest> parse_server_manifest(std::string_view json_text) {
    DIST_ASSIGN(const json j, parse_object(json_text, "manifest.json"));
    ServerManifest m;
    if (const auto fv = j.find("format_version"); fv != j.end() && !fv->is_null()) {
        if (!fv->is_number_unsigned()) return fail(Errc::corrupt, "manifest.json: invalid format_version");
        const auto v = fv->get<std::uint64_t>();
        if (v != static_cast<std::uint64_t>(server_manifest_format_version)) {
            return fail(Errc::incompatible, std::format("manifest.json: unsupported format_version {}", v));
        }
        m.format_version = static_cast<int>(v);
    }
    DIST_ASSIGN(m.app_id, str(j, "app_id", "manifest.json", false));
    if (!m.app_id.empty() && !is_valid_app_id(m.app_id)) {
        return fail(Errc::corrupt, "manifest.json: invalid app_id");
    }
    DIST_ASSIGN(const std::string ch, str(j, "channel", "manifest.json", false));
    if (!ch.empty()) {
        if (!is_valid_channel(ch)) return fail(Errc::corrupt, "manifest.json: invalid channel");
        m.channel = ch;
    }
    DIST_ASSIGN(const std::string vtext, str(j, "version", "manifest.json"));
    DIST_ASSIGN(m.version, Version::parse(vtext));
    DIST_ASSIGN(m.published, timestamp(j, "published", "manifest.json", false));
    DIST_ASSIGN(m.expires, timestamp(j, "expires", "manifest.json", false));
    DIST_ASSIGN(m.notes, str(j, "notes", "manifest.json", false));
    DIST_ASSIGN(m.notes_url, str(j, "notes_url", "manifest.json", false));
    DIST_ASSIGN(m.min_app_version, str(j, "min_app_version", "manifest.json", false));
    DIST_ASSIGN(m.min_os_version, str(j, "min_os_version", "manifest.json", false));
    if (const auto mand = j.find("mandatory"); mand != j.end() && !mand->is_null()) {
        if (!mand->is_boolean()) return fail(Errc::corrupt, "manifest.json: mandatory must be boolean");
        m.mandatory = mand->get<bool>();
    }
    const auto plats = j.find("platforms");
    if (plats == j.end() || !plats->is_object() || plats->size() > 64) {
        return fail(Errc::corrupt, "manifest.json: missing or invalid platforms object");
    }
    for (const auto& [key, pj] : plats->items()) {
        if (key.empty() || key.size() > 64 || !pj.is_object()) {
            return fail(Errc::corrupt, "manifest.json: invalid platform entry");
        }
        ServerManifestPlatform p;
        DIST_ASSIGN(p.download_url, str(pj, "download_url", "manifest platform", false));
        if (p.download_url.find_first_of("\r\n\t ") != std::string::npos) {
            return fail(Errc::corrupt, "manifest.json: invalid download_url for " + key);
        }
        DIST_ASSIGN(p.sha256, str(pj, "sha256", "manifest platform", false));
        if (!p.sha256.empty() && !is_hex_sha256(p.sha256)) {
            return fail(Errc::corrupt, "manifest.json: sha256 must be lowercase hex for " + key);
        }
        if (const auto sz = pj.find("size"); sz != pj.end() && !sz->is_null()) {
            if (!sz->is_number_unsigned()) return fail(Errc::corrupt, "manifest.json: size must be unsigned int");
            p.size = sz->get<std::uint64_t>();
        }
        DIST_ASSIGN(p.signature, str(pj, "signature", "manifest platform", false));
        DIST_ASSIGN(p.key_id, str(pj, "key_id", "manifest platform", false));
        if (const auto iai = pj.find("in_app_install"); iai != pj.end() && !iai->is_null()) {
            if (!iai->is_boolean()) return fail(Errc::corrupt, "manifest.json: in_app_install must be boolean");
            p.in_app_install = iai->get<bool>();
        } else {
            p.in_app_install = (key != "ios" && key != "android" && key != "web");
        }
        m.platforms.emplace(key, std::move(p));
    }
    return m;
}

}  // namespace distributor::package
