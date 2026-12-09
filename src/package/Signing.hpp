// SPDX-License-Identifier: MIT
// Key files and DSSE envelopes (https://github.com/secure-systems-lab/dsse).
//
// Signatures always cover the exact payload bytes through the DSSE
// pre-authentication encoding, so no JSON canonicalisation is involved and a
// payload type cannot be confused with another (root vs release vs manifest).
#pragma once

#include "foundation/Crypto.hpp"
#include "foundation/Error.hpp"

#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace distributor::package {

inline constexpr std::string_view payload_type_root = "application/vnd.distributor.root+json";
inline constexpr std::string_view payload_type_release = "application/vnd.distributor.release+json";
inline constexpr std::string_view payload_type_manifest = "application/vnd.distributor.manifest+json";

struct NamedSecretKey {
    std::string role;  // "root" or "release" (informational)
    crypto::SecretKey key;
};

// Secret key file: JSON {"type":"distributor-ed25519-secret","role":..,"key_id":..,"seed":b64}.
// Written with owner-only permissions; never logged.
[[nodiscard]] Result<> write_secret_key(const std::filesystem::path& path, const NamedSecretKey& key);
[[nodiscard]] Result<NamedSecretKey> read_secret_key(const std::filesystem::path& path);
// Public key file: {"type":"distributor-ed25519-public","key_id":..,"public":b64}.
[[nodiscard]] Result<> write_public_key(const std::filesystem::path& path, const crypto::PublicKey& key,
                                        std::string_view role);
[[nodiscard]] Result<crypto::PublicKey> read_public_key(const std::filesystem::path& path);
[[nodiscard]] Result<crypto::PublicKey> parse_public_key_b64(std::string_view b64);

struct Envelope {
    std::string payload_type;
    std::string payload;  // exact signed bytes
    struct Sig {
        std::string key_id;
        std::vector<std::uint8_t> sig;
    };
    std::vector<Sig> signatures;
};

[[nodiscard]] std::string pae(std::string_view payload_type, std::string_view payload);
[[nodiscard]] std::string sign_envelope(std::string_view payload_type, std::string_view payload,
                                        const std::vector<const crypto::SecretKey*>& keys);
// Parses structure only; verification is a separate, explicit step.
[[nodiscard]] Result<Envelope> parse_envelope(std::string_view json, std::size_t max_payload = 32u << 20);

// Counts distinct trusted keys with a valid signature and requires
// `threshold` of them. Unknown key ids and bad signatures are ignored (as in
// TUF), but never counted.
[[nodiscard]] Result<> verify_threshold(const Envelope& envelope, std::string_view expected_type,
                                        const std::map<std::string, crypto::PublicKey>& trusted,
                                        const std::vector<std::string>& allowed_key_ids, std::size_t threshold);

}  // namespace distributor::package
