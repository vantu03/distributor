// SPDX-License-Identifier: MIT
// Signed repository metadata: a TUF-inspired subset with two roles.
//
//   root.json            trusted keys + thresholds for "root" and "release";
//                        rotated through a chain N -> N+1, each step signed by
//                        a threshold of the old AND the new root keys.
//   release.<ch>.json    per-channel release index signed by the release role,
//                        with a monotonic version and an expiry (anti-rollback
//                        and freeze protection).
//
// See docs/specs/update-protocol.md. This is not a full TUF implementation
// (no snapshot/timestamp roles, no delegations).
#pragma once

#include "foundation/Crypto.hpp"
#include "foundation/Error.hpp"
#include "foundation/Version.hpp"
#include "package/Signing.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace distributor::package {

inline constexpr int metadata_spec_version = 1;

struct RoleKeys {
    std::vector<std::string> key_ids;
    std::size_t threshold = 1;
};

struct Root {
    std::uint64_t version = 1;
    std::int64_t expires = 0;  // unix seconds
    std::string app_id;
    std::map<std::string, crypto::PublicKey> keys;
    RoleKeys root;
    RoleKeys release;
};

[[nodiscard]] std::string serialize_root(const Root& root);
[[nodiscard]] Result<Root> parse_root(std::string_view payload);

// Verifies a root envelope against its own root role (bootstrap trust: the
// file was shipped inside a signed installer or configured by the developer).
[[nodiscard]] Result<Root> verify_initial_root(std::string_view envelope_json);
// Verifies the next root in the rotation chain.
[[nodiscard]] Result<Root> verify_next_root(const Root& trusted, std::string_view envelope_json);
[[nodiscard]] Result<> check_not_expired(std::int64_t expires, std::int64_t now, std::string_view what);

enum class ArtifactKind { full, delta };

struct Artifact {
    std::string os;
    std::string arch;
    ArtifactKind kind = ArtifactKind::full;
    std::string from_version;  // delta only
    std::string url;           // relative to the release index or absolute
    std::uint64_t size = 0;
    std::string sha256;        // lowercase hex
};

struct Release {
    Version version;
    std::string build;
    std::string notes;
    std::string notes_url;
    bool mandatory = false;
    std::string min_app_version;  // updates from older versions need a reinstall
    std::string min_os_version;
    std::int64_t published = 0;
    std::vector<Artifact> artifacts;
};

struct ReleaseIndex {
    std::uint64_t version = 1;  // metadata version, strictly increasing per channel
    std::int64_t expires = 0;
    std::int64_t published = 0;
    std::string app_id;
    std::string channel;
    std::vector<Release> releases;
};

[[nodiscard]] std::string serialize_release_index(const ReleaseIndex& index);
[[nodiscard]] Result<ReleaseIndex> parse_release_index(std::string_view payload);

struct ReleaseIndexExpectations {
    std::string app_id;
    std::string channel;
    std::int64_t now = 0;
    std::uint64_t min_metadata_version = 0;  // last version seen (anti-rollback)
};

[[nodiscard]] Result<ReleaseIndex> verify_release_index(const Root& root, std::string_view envelope_json,
                                                        const ReleaseIndexExpectations& expect);

// Simple static-server manifest.json format:
//   {
//     "format_version": 1,
//     "app_id": "com.example.app",
//     "channel": "stable",
//     "version": "1.2.0",
//     "published": "...",
//     "notes": "...",
//     "platforms": {
//       "linux-x64": { "download_url": "...", "sha256": "...", "size": 1234, "signature": "...", "key_id": "..." },
//       "ios":       { "download_url": "...", "sha256": "", "size": 0, "signature": "...", "in_app_install": false }
//     }
//   }
inline constexpr int server_manifest_format_version = 1;

struct ServerManifestPlatform {
    std::string download_url;
    std::string sha256;          // 64-char lowercase hex (required when in_app_install is true)
    std::uint64_t size = 0;      // bytes (0 allowed for external/non-installer links)
    std::string signature;       // base64 Ed25519 signature over canonical message
    std::string key_id;          // optional lowercase hex SHA-256 of signing public key
    bool in_app_install = true;  // false for mobile/web/external-only targets
};

struct ServerManifest {
    int format_version = server_manifest_format_version;
    std::string app_id;
    std::string channel = "stable";
    Version version;
    std::int64_t published = 0;
    std::int64_t expires = 0;  // optional (0 = no expiry)
    bool mandatory = false;
    std::string notes;
    std::string notes_url;
    std::string min_app_version;
    std::string min_os_version;
    std::map<std::string, ServerManifestPlatform> platforms;
};

[[nodiscard]] std::string server_manifest_signing_message(std::string_view app_id, const Version& version,
                                                          std::string_view platform_key,
                                                          const ServerManifestPlatform& entry);
void sign_server_manifest_platform(const ServerManifest& manifest, std::string_view platform_key,
                                   ServerManifestPlatform& entry, const crypto::SecretKey& release_key);
[[nodiscard]] Result<> verify_server_manifest_platform(const ServerManifest& manifest, std::string_view platform_key,
                                                       const ServerManifestPlatform& entry, const Root& root);
[[nodiscard]] Result<> verify_server_manifest_platform_with_key(const ServerManifest& manifest,
                                                                std::string_view platform_key,
                                                                const ServerManifestPlatform& entry,
                                                                const crypto::PublicKey& public_key);
[[nodiscard]] std::string serialize_server_manifest(const ServerManifest& manifest);
[[nodiscard]] Result<ServerManifest> parse_server_manifest(std::string_view json_text);

[[nodiscard]] bool is_valid_app_id(std::string_view id) noexcept;
[[nodiscard]] bool is_valid_channel(std::string_view channel) noexcept;
[[nodiscard]] bool is_hex_sha256(std::string_view s) noexcept;

// RFC 3986 §3.1 custom URL scheme helpers (length 2..64, [a-z][a-z0-9+.-]*,
// rejecting OS/browser-reserved schemes such as http, https, file, mailto,
// javascript, ms-settings, etc. to prevent protocol hijacking).
[[nodiscard]] bool is_reserved_url_scheme(std::string_view lowercase_scheme) noexcept;
[[nodiscard]] bool is_valid_url_scheme(std::string_view scheme) noexcept;
[[nodiscard]] Result<std::vector<std::string>> normalize_url_schemes(const std::vector<std::string>& raw);
[[nodiscard]] std::string join_url_schemes(const std::vector<std::string>& schemes, char sep = ',');
[[nodiscard]] std::vector<std::string> split_url_schemes(std::string_view joined, char sep = ',');

}  // namespace distributor::package
