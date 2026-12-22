// SPDX-License-Identifier: MIT
#include "foundation/Crypto.hpp"

#include "foundation/Fs.hpp"

#include <sodium.h>

#include <cstring>
#include <mutex>
#include <utility>

namespace distributor::crypto {

static_assert(sizeof(crypto_hash_sha256_state) <= 128, "Sha256 state buffer too small");
static_assert(crypto_sign_PUBLICKEYBYTES == public_key_size);
static_assert(crypto_sign_SECRETKEYBYTES == secret_key_size);
static_assert(crypto_sign_BYTES == signature_size);

Result<> initialize() {
    static const int rc = ::sodium_init();
    if (rc < 0) {
        return fail(Errc::internal, "libsodium initialization failed");
    }
    return {};
}

namespace {
void ensure_init() noexcept { (void)initialize(); }
}  // namespace

void random_bytes(std::span<std::uint8_t> out) noexcept {
    ensure_init();
    ::randombytes_buf(out.data(), out.size());
}

void secure_zero(void* data, std::size_t size) noexcept {
    if (data != nullptr && size > 0) {
        ::sodium_memzero(data, size);
    }
}

std::string hex(std::span<const std::uint8_t> bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (const std::uint8_t b : bytes) {
        out.push_back(digits[b >> 4]);
        out.push_back(digits[b & 0x0f]);
    }
    return out;
}

Result<std::vector<std::uint8_t>> unhex(std::string_view text) {
    if (text.size() % 2 != 0) {
        return fail(Errc::invalid_argument, "hex string has odd length");
    }
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::vector<std::uint8_t> out(text.size() / 2);
    for (std::size_t i = 0; i < out.size(); ++i) {
        const int hi = nibble(text[2 * i]);
        const int lo = nibble(text[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            return fail(Errc::invalid_argument, "invalid hex digit");
        }
        out[i] = static_cast<std::uint8_t>((hi << 4) | lo);
    }
    return out;
}

std::string base64(std::span<const std::uint8_t> bytes) {
    ensure_init();
    const std::size_t len = sodium_base64_encoded_len(bytes.size(), sodium_base64_VARIANT_ORIGINAL);
    std::string out(len, '\0');
    sodium_bin2base64(out.data(), out.size(), bytes.data(), bytes.size(),
                      sodium_base64_VARIANT_ORIGINAL);
    out.resize(std::strlen(out.c_str()));
    return out;
}

Result<std::vector<std::uint8_t>> unbase64(std::string_view text) {
    ensure_init();
    std::vector<std::uint8_t> out(text.size() / 4 * 3 + 3);
    std::size_t len = 0;
    const char* end = nullptr;
    if (sodium_base642bin(out.data(), out.size(), text.data(), text.size(), nullptr, &len, &end,
                          sodium_base64_VARIANT_ORIGINAL) != 0 ||
        end != text.data() + text.size()) {
        return fail(Errc::invalid_argument, "invalid base64");
    }
    out.resize(len);
    return out;
}

bool equal(std::span<const std::uint8_t> a, std::span<const std::uint8_t> b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    return a.empty() || sodium_memcmp(a.data(), b.data(), a.size()) == 0;
}

Sha256::Sha256() {
    ensure_init();
    crypto_hash_sha256_init(reinterpret_cast<crypto_hash_sha256_state*>(state_.data()));
}

Sha256::~Sha256() { sodium_memzero(state_.data(), state_.size()); }

void Sha256::update(std::span<const std::byte> data) noexcept {
    crypto_hash_sha256_update(reinterpret_cast<crypto_hash_sha256_state*>(state_.data()),
                              reinterpret_cast<const unsigned char*>(data.data()), data.size());
}

Sha256Digest Sha256::finish() noexcept {
    Sha256Digest out{};
    crypto_hash_sha256_final(reinterpret_cast<crypto_hash_sha256_state*>(state_.data()), out.data());
    return out;
}

Sha256Digest sha256(std::string_view data) noexcept {
    Sha256 h;
    h.update(data);
    return h.finish();
}

Result<Sha256Digest> sha256_file(const std::filesystem::path& path) {
    return sha256_file(path, nullptr, CancelToken{});
}

Result<Sha256Digest> sha256_file(const std::filesystem::path& path, const ProgressFn& progress,
                                 const CancelToken& cancel) {
    DIST_ASSIGN(fs::File file, fs::File::open(path, fs::File::Mode::read));
    DIST_ASSIGN(const std::uint64_t total, file.size());
    Sha256 h;
    std::vector<std::byte> buffer(1u << 20);
    std::uint64_t done = 0;
    if (progress) progress(0, total);
    for (;;) {
        DIST_TRY(cancel.check());
        DIST_ASSIGN(const std::size_t n, file.read(buffer));
        if (n == 0) {
            break;
        }
        h.update(std::span(buffer).first(n));
        done += n;
        if (progress) progress(done, total);
    }
    return h.finish();
}

SecretKey::~SecretKey() { sodium_memzero(bytes_.data(), bytes_.size()); }

SecretKey::SecretKey(SecretKey&& other) noexcept : bytes_(other.bytes_) {
    sodium_memzero(other.bytes_.data(), other.bytes_.size());
}

SecretKey& SecretKey::operator=(SecretKey&& other) noexcept {
    if (this != &other) {
        bytes_ = other.bytes_;
        sodium_memzero(other.bytes_.data(), other.bytes_.size());
    }
    return *this;
}

Result<SecretKey> SecretKey::generate() {
    DIST_TRY(initialize());
    SecretKey key;
    PublicKey pk{};
    if (crypto_sign_keypair(pk.data(), key.bytes_.data()) != 0) {
        return fail(Errc::internal, "Ed25519 key generation failed");
    }
    return key;
}

Result<SecretKey> SecretKey::from_bytes(std::span<const std::uint8_t> bytes) {
    DIST_TRY(initialize());
    SecretKey key;
    if (bytes.size() == crypto_sign_SEEDBYTES) {
        PublicKey pk{};
        if (crypto_sign_seed_keypair(pk.data(), key.bytes_.data(), bytes.data()) != 0) {
            return fail(Errc::invalid_argument, "invalid Ed25519 seed");
        }
        return key;
    }
    if (bytes.size() != secret_key_size) {
        return fail(Errc::invalid_argument, "Ed25519 secret key must be 32 or 64 bytes");
    }
    std::memcpy(key.bytes_.data(), bytes.data(), secret_key_size);
    // Reject keys whose embedded public half does not match the seed.
    PublicKey derived{};
    crypto_sign_ed25519_sk_to_pk(derived.data(), key.bytes_.data());
    std::array<std::uint8_t, crypto_sign_SEEDBYTES> seed{};
    crypto_sign_ed25519_sk_to_seed(seed.data(), key.bytes_.data());
    SecretKey check;
    PublicKey from_seed{};
    crypto_sign_seed_keypair(from_seed.data(), check.bytes_.data(), seed.data());
    sodium_memzero(seed.data(), seed.size());
    if (!equal(derived, from_seed)) {
        return fail(Errc::invalid_argument, "Ed25519 secret key is inconsistent");
    }
    return key;
}

PublicKey SecretKey::public_key() const noexcept {
    PublicKey pk{};
    crypto_sign_ed25519_sk_to_pk(pk.data(), bytes_.data());
    return pk;
}

Signature SecretKey::sign(std::span<const std::byte> message) const noexcept {
    Signature sig{};
    crypto_sign_detached(sig.data(), nullptr, reinterpret_cast<const unsigned char*>(message.data()),
                         message.size(), bytes_.data());
    return sig;
}

bool verify(const PublicKey& key, std::span<const std::byte> message,
            std::span<const std::uint8_t> signature) noexcept {
    ensure_init();
    if (signature.size() != signature_size) {
        return false;
    }
    return crypto_sign_verify_detached(signature.data(),
                                       reinterpret_cast<const unsigned char*>(message.data()),
                                       message.size(), key.data()) == 0;
}

std::string key_id(const PublicKey& key) {
    const auto digest = sha256(std::string_view(reinterpret_cast<const char*>(key.data()), key.size()));
    return hex(digest);
}

}  // namespace distributor::crypto
