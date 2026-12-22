// SPDX-License-Identifier: MIT
// Cryptographic primitives. All algorithms come from libsodium; nothing here
// implements cryptography itself.
#pragma once

#include "foundation/Error.hpp"
#include "foundation/Runtime.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace distributor::crypto {

inline constexpr std::size_t sha256_size = 32;
inline constexpr std::size_t public_key_size = 32;
inline constexpr std::size_t secret_key_size = 64;  // libsodium seed||public layout
inline constexpr std::size_t signature_size = 64;

using Sha256Digest = std::array<std::uint8_t, sha256_size>;
using PublicKey = std::array<std::uint8_t, public_key_size>;
using Signature = std::array<std::uint8_t, signature_size>;

// Initializes libsodium once (thread-safe, idempotent).
[[nodiscard]] Result<> initialize();

void random_bytes(std::span<std::uint8_t> out) noexcept;
// Securely zeroes sensitive memory without dead-store elimination.
void secure_zero(void* data, std::size_t size) noexcept;

[[nodiscard]] std::string hex(std::span<const std::uint8_t> bytes);
[[nodiscard]] Result<std::vector<std::uint8_t>> unhex(std::string_view text);
[[nodiscard]] std::string base64(std::span<const std::uint8_t> bytes);
[[nodiscard]] Result<std::vector<std::uint8_t>> unbase64(std::string_view text);

// Constant-time equality for digests and MACs.
[[nodiscard]] bool equal(std::span<const std::uint8_t> a, std::span<const std::uint8_t> b) noexcept;

class Sha256 {
public:
    Sha256();
    ~Sha256();
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;

    void update(std::span<const std::byte> data) noexcept;
    void update(std::string_view data) noexcept { update(std::as_bytes(std::span(data))); }
    [[nodiscard]] Sha256Digest finish() noexcept;

private:
    alignas(64) std::array<std::uint8_t, 128> state_{};
};

[[nodiscard]] Sha256Digest sha256(std::string_view data) noexcept;
[[nodiscard]] Result<Sha256Digest> sha256_file(const std::filesystem::path& path);
[[nodiscard]] Result<Sha256Digest> sha256_file(const std::filesystem::path& path, const ProgressFn& progress,
                                               const CancelToken& cancel);

// Ed25519 secret key; wiped from memory on destruction.
class SecretKey {
public:
    SecretKey() = default;
    ~SecretKey();
    SecretKey(SecretKey&& other) noexcept;
    SecretKey& operator=(SecretKey&& other) noexcept;
    SecretKey(const SecretKey&) = delete;
    SecretKey& operator=(const SecretKey&) = delete;

    [[nodiscard]] static Result<SecretKey> generate();
    [[nodiscard]] static Result<SecretKey> from_bytes(std::span<const std::uint8_t> bytes);

    [[nodiscard]] PublicKey public_key() const noexcept;
    [[nodiscard]] Signature sign(std::span<const std::byte> message) const noexcept;
    [[nodiscard]] std::span<const std::uint8_t> bytes() const noexcept { return bytes_; }

private:
    std::array<std::uint8_t, secret_key_size> bytes_{};
};

[[nodiscard]] bool verify(const PublicKey& key, std::span<const std::byte> message,
                          std::span<const std::uint8_t> signature) noexcept;

// Stable key identifier: lowercase hex SHA-256 of the raw public key.
[[nodiscard]] std::string key_id(const PublicKey& key);

}  // namespace distributor::crypto
