// SPDX-License-Identifier: MIT
#include "package/Signing.hpp"

#include "foundation/Fs.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <format>
#include <set>

namespace distributor::package {

using nlohmann::json;

namespace {

Result<json> parse_json(std::string_view text, std::string_view what) {
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        return fail(Errc::corrupt, std::string(what) + " is not a JSON object");
    }
    return j;
}

Result<std::string> get_string(const json& j, const char* key, std::string_view what) {
    const auto it = j.find(key);
    if (it == j.end() || !it->is_string()) {
        return fail(Errc::corrupt, std::format("{}: missing string field '{}'", what, key));
    }
    return it->get<std::string>();
}

}  // namespace

Result<> write_secret_key(const std::filesystem::path& path, const NamedSecretKey& key) {
    const auto bytes = key.key.bytes();
    const json j = {{"type", "distributor-ed25519-secret"},
                    {"role", key.role},
                    {"key_id", crypto::key_id(key.key.public_key())},
                    {"seed", crypto::base64(bytes.first(32))}};
    std::string content = j.dump(2) + "\n";
    DIST_ASSIGN(fs::File file, fs::File::open(path, fs::File::Mode::write_new));
    DIST_TRY(fs::set_permissions(path, 0600));
    DIST_TRY(file.write_all(std::as_bytes(std::span(content))));
    crypto::secure_zero(content.data(), content.size());
    DIST_TRY(file.sync());
    return file.close();
}

Result<NamedSecretKey> read_secret_key(const std::filesystem::path& path) {
    DIST_ASSIGN(std::string text, fs::read_file(path, 64 * 1024));
    DIST_ASSIGN(const json j, parse_json(text, "secret key file"));
    crypto::secure_zero(text.data(), text.size());
    DIST_ASSIGN(const std::string type, get_string(j, "type", "secret key file"));
    if (type != "distributor-ed25519-secret") {
        return fail(Errc::invalid_argument, fs::to_utf8(path) + " is not a Distributor secret key");
    }
    DIST_ASSIGN(const std::string seed_b64, get_string(j, "seed", "secret key file"));
    DIST_ASSIGN(auto seed, crypto::unbase64(seed_b64));
    auto key = crypto::SecretKey::from_bytes(seed);
    crypto::secure_zero(seed.data(), seed.size());
    if (!key) return std::unexpected(key.error());
    NamedSecretKey out{j.value("role", std::string("release")), std::move(*key)};
    if (const auto id = j.find("key_id"); id != j.end() && id->is_string() &&
                                          id->get<std::string>() != crypto::key_id(out.key.public_key())) {
        return fail(Errc::corrupt, "secret key file key_id does not match its seed");
    }
    return out;
}

Result<crypto::PublicKey> parse_public_key_b64(std::string_view b64) {
    DIST_ASSIGN(const auto raw, crypto::unbase64(b64));
    if (raw.size() != crypto::public_key_size) {
        return fail(Errc::invalid_argument, "Ed25519 public key must be 32 bytes");
    }
    crypto::PublicKey pk{};
    std::copy(raw.begin(), raw.end(), pk.begin());
    return pk;
}

Result<> write_public_key(const std::filesystem::path& path, const crypto::PublicKey& key, std::string_view role) {
    const json j = {{"type", "distributor-ed25519-public"},
                    {"role", role},
                    {"key_id", crypto::key_id(key)},
                    {"public", crypto::base64(key)}};
    return fs::write_file_atomic(path, j.dump(2) + "\n");
}

Result<crypto::PublicKey> read_public_key(const std::filesystem::path& path) {
    DIST_ASSIGN(const std::string text, fs::read_file(path, 64 * 1024));
    DIST_ASSIGN(const json j, parse_json(text, "public key file"));
    DIST_ASSIGN(const std::string b64, get_string(j, "public", "public key file"));
    return parse_public_key_b64(b64);
}

std::string pae(std::string_view payload_type, std::string_view payload) {
    return std::format("DSSEv1 {} {} {} {}", payload_type.size(), payload_type, payload.size(), payload);
}

std::string sign_envelope(std::string_view payload_type, std::string_view payload,
                          const std::vector<const crypto::SecretKey*>& keys) {
    const std::string message = pae(payload_type, payload);
    json sigs = json::array();
    for (const auto* key : keys) {
        const auto sig = key->sign(std::as_bytes(std::span(message)));
        sigs.push_back({{"keyid", crypto::key_id(key->public_key())}, {"sig", crypto::base64(sig)}});
    }
    const std::vector<std::uint8_t> raw(payload.begin(), payload.end());
    const json env = {{"payloadType", payload_type}, {"payload", crypto::base64(raw)}, {"signatures", sigs}};
    return env.dump(2) + "\n";
}

Result<Envelope> parse_envelope(std::string_view text, std::size_t max_payload) {
    if (text.size() > max_payload * 2 + 64 * 1024) {
        return fail(Errc::limit_exceeded, "signed envelope too large");
    }
    DIST_ASSIGN(const json j, parse_json(text, "signed envelope"));
    Envelope env;
    DIST_ASSIGN(env.payload_type, get_string(j, "payloadType", "signed envelope"));
    DIST_ASSIGN(const std::string payload_b64, get_string(j, "payload", "signed envelope"));
    DIST_ASSIGN(const auto payload, crypto::unbase64(payload_b64));
    if (payload.size() > max_payload) return fail(Errc::limit_exceeded, "signed payload too large");
    env.payload.assign(payload.begin(), payload.end());
    const auto sigs = j.find("signatures");
    if (sigs == j.end() || !sigs->is_array() || sigs->size() > 64) {
        return fail(Errc::corrupt, "signed envelope: invalid signatures array");
    }
    for (const auto& s : *sigs) {
        if (!s.is_object()) return fail(Errc::corrupt, "signed envelope: invalid signature entry");
        Envelope::Sig sig;
        DIST_ASSIGN(sig.key_id, get_string(s, "keyid", "signature"));
        DIST_ASSIGN(const std::string sig_b64, get_string(s, "sig", "signature"));
        DIST_ASSIGN(sig.sig, crypto::unbase64(sig_b64));
        env.signatures.push_back(std::move(sig));
    }
    return env;
}

Result<> verify_threshold(const Envelope& envelope, std::string_view expected_type,
                          const std::map<std::string, crypto::PublicKey>& trusted,
                          const std::vector<std::string>& allowed_key_ids, std::size_t threshold) {
    if (envelope.payload_type != expected_type) {
        return fail(Errc::signature_invalid,
                    std::format("payload type '{}' where '{}' was expected", envelope.payload_type, expected_type));
    }
    if (threshold == 0) return fail(Errc::untrusted, "signature threshold must be at least 1");
    const std::string message = pae(envelope.payload_type, envelope.payload);
    std::set<std::string> valid;
    for (const auto& sig : envelope.signatures) {
        if (std::ranges::find(allowed_key_ids, sig.key_id) == allowed_key_ids.end()) continue;
        const auto key = trusted.find(sig.key_id);
        if (key == trusted.end()) continue;
        if (crypto::verify(key->second, std::as_bytes(std::span(message)), sig.sig)) valid.insert(sig.key_id);
    }
    if (valid.size() < threshold) {
        return fail(Errc::signature_invalid,
                    std::format("{} of required {} trusted signatures are valid", valid.size(), threshold));
    }
    return {};
}

}  // namespace distributor::package
