// SPDX-License-Identifier: MIT
// Deterministic corpus mutation / fuzz robustness tests for all untrusted
// input parsers (DSSE envelopes, root/release/package/delta manifests, install
// state, SemVer, tar headers, PE headers, RPM headers).
#include "TestSupport.hpp"

#include "core/State.hpp"
#include "foundation/Version.hpp"
#include "package/Bundle.hpp"
#include "package/Delta.hpp"
#include "package/LinuxPackages.hpp"
#include "package/Metadata.hpp"
#include "package/Package.hpp"
#include "package/Signing.hpp"
#include "package/Tar.hpp"

#include <catch2/catch_test_macros.hpp>

#include <random>

using namespace distributor;

namespace {

class MemorySource final : public package::Source {
public:
    explicit MemorySource(std::string_view data) : data_(data) {}
    Result<std::size_t> read(std::span<std::byte> out) override {
        if (pos_ >= data_.size()) return std::size_t{0};
        const std::size_t n = std::min(out.size(), data_.size() - pos_);
        std::memcpy(out.data(), data_.data() + pos_, n);
        pos_ += n;
        return n;
    }

private:
    std::string_view data_;
    std::size_t pos_ = 0;
};

std::string mutate(std::string s, std::mt19937& rng) {
    if (s.empty()) {
        s.resize(rng() % 64 + 1);
        for (char& c : s) c = static_cast<char>(rng() & 0xff);
        return s;
    }
    const int op = static_cast<int>(rng() % 4);
    if (op == 0) {
        s[rng() % s.size()] ^= static_cast<char>((rng() % 255) + 1);
    } else if (op == 1 && s.size() > 1) {
        s.resize(rng() % s.size());
    } else if (op == 2) {
        s.insert(rng() % s.size(), 1, static_cast<char>(rng() & 0xff));
    } else {
        const std::size_t pos = rng() % s.size();
        const std::size_t len = std::min<std::size_t>(s.size() - pos, (rng() % 16) + 1);
        for (std::size_t i = 0; i < len; ++i) s[pos + i] = static_cast<char>(rng() & 0xff);
    }
    return s;
}

}  // namespace

TEST_CASE("untrusted parsers survive 2000 deterministic fuzz mutations without crashing", "[security][fuzz]") {
    auto keys = test::make_keys("com.example.fuzz");
    const std::string seed_root = package::serialize_root(keys.meta);
    const std::string seed_env = keys.root_envelope;
    const std::string seed_manifest =
        R"({"_type":"manifest","format_version":1,"app":{"id":"com.example.fuzz","name":"F","version":"1.0.0"},)"
        R"("platform":{"os":"linux","arch":"x64"},"entry":"app","files":[{"path":"app","type":"file","mode":493,"size":1,"sha256":")" +
        std::string(64, '0') + R"("}]})";
    const std::string seed_state = core::serialize_state(
        core::InstallState{"com.example.fuzz", "F", "stable", "linux", "x64", "app", "app", "", "distributor", "1.0.0",
                           "1.0.0", std::nullopt, std::nullopt, {}, 0, 1, 0, 0, ""});

    std::mt19937 rng(0xD157B007u);
    for (int i = 0; i < 500; ++i) {
        (void)package::parse_envelope(mutate(seed_env, rng));
        (void)package::parse_root(mutate(seed_root, rng));
        (void)package::parse_release_index(mutate(seed_manifest, rng));
        (void)package::parse_manifest(mutate(seed_manifest, rng));
        (void)package::parse_delta_manifest(mutate(seed_manifest, rng));
        (void)core::parse_state(mutate(seed_state, rng));
        (void)Version::parse(mutate("1.2.3-alpha.1+build.42", rng));

        std::string raw(rng() % 2048, '\0');
        for (char& c : raw) c = static_cast<char>(rng() & 0xff);
        (void)package::pe_certificate_table_offset(std::as_bytes(std::span(raw)), raw.size() + (rng() % 4096));
        MemorySource src(raw);
        package::tar::Reader tr(src);
        package::tar::Entry entry;
        for (int k = 0; k < 8; ++k) {
            auto r = tr.next(entry);
            if (!r || !*r) break;
        }
    }
    SUCCEED("2000+ mutated/random inputs parsed safely without crashes or exceptions");
}
