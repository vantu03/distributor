// SPDX-License-Identifier: MIT
// Shared helpers for native tests.
#pragma once

#include "foundation/Crypto.hpp"
#include "foundation/Fs.hpp"
#include "foundation/Runtime.hpp"
#include "package/Metadata.hpp"
#include "package/Signing.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <filesystem>
#include <format>
#include <string>

namespace distributor::test {

namespace stdfs = std::filesystem;

// Unique temporary directory removed on destruction.
class TempDir {
public:
    TempDir() {
        static std::atomic<int> counter{0};
        std::array<std::uint8_t, 6> r{};
        crypto::random_bytes(r);
        path_ = stdfs::temp_directory_path() /
                std::format("distributor-test-{}-{}", crypto::hex(r), counter.fetch_add(1));
        stdfs::create_directories(path_);
    }
    ~TempDir() {
        std::error_code ec;
        stdfs::remove_all(path_, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    [[nodiscard]] const stdfs::path& path() const { return path_; }
    [[nodiscard]] stdfs::path operator/(std::string_view p) const { return path_ / p; }

private:
    stdfs::path path_;
};

inline void write(const stdfs::path& p, std::string_view content, bool exec = false) {
    stdfs::create_directories(p.parent_path());
    REQUIRE(fs::write_file_atomic(p, content, exec));
    if (exec) REQUIRE(fs::set_permissions(p, 0755));
}

inline std::string read(const stdfs::path& p) {
    auto r = fs::read_file(p);
    REQUIRE(r);
    return *r;
}

struct Keys {
    crypto::SecretKey root;
    crypto::SecretKey release;
    package::Root meta;
    std::string root_envelope;
};

inline Keys make_keys(std::string app_id = "com.example.test", std::int64_t expires_in = 86400 * 30) {
    Keys k{*crypto::SecretKey::generate(), *crypto::SecretKey::generate(), {}, {}};
    const auto rid = crypto::key_id(k.root.public_key());
    const auto lid = crypto::key_id(k.release.public_key());
    k.meta.version = 1;
    k.meta.app_id = std::move(app_id);
    k.meta.expires = platform::unix_now() + expires_in;
    k.meta.keys = {{rid, k.root.public_key()}, {lid, k.release.public_key()}};
    k.meta.root = {{rid}, 1};
    k.meta.release = {{lid}, 1};
    k.root_envelope = package::sign_envelope(package::payload_type_root, package::serialize_root(k.meta), {&k.root});
    return k;
}

}  // namespace distributor::test
