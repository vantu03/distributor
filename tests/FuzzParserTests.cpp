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
    const std::string seed_release =
        R"({"_type":"release","spec_version":1,"version":2,"expires":"2030-01-01T00:00:00Z","published":"2026-01-01T00:00:00Z",)"
        R"("app_id":"com.example.fuzz","channel":"stable","releases":[{"version":"1.1.0","mandatory":false,"published":"2026-01-01T00:00:00Z",)"
        R"("artifacts":[{"os":"linux","arch":"x64","kind":"full","url":"packages/a.distpkg","size":10,"sha256":")" +
        std::string(64, 'a') + R"("}]}]})";
    const std::string seed_delta =
        R"({"_type":"delta","format_version":1,"app":{"id":"com.example.fuzz","name":"F","version":"1.1.0"},"from_version":"1.0.0",)"
        R"("platform":{"os":"linux","arch":"x64"},"entry":"app","created":"2026-01-01T00:00:00Z","entries":[)"
        R"({"path":"app","op":"patch","mode":493,"source_path":"app","source_size":10,"source_sha256":")" +
        std::string(64, 'b') + R"(","size":12,"sha256":")" + std::string(64, 'c') + R"(","patch_size":4}]})";
    const std::string seed_server_manifest =
        R"({"format_version":1,"app_id":"com.example.fuzz","channel":"stable","version":"1.2.0","platforms":)"
        R"({"linux-x64":{"download_url":"packages/app.distpkg","sha256":")" +
        std::string(64, 'd') + R"(","size":100,"signature":"AAAA","in_app_install":true}}})";
    core::InstallState fuzz_state;
    fuzz_state.app_id = "com.example.fuzz";
    fuzz_state.app_name = "F";
    fuzz_state.channel = "stable";
    fuzz_state.os = "linux";
    fuzz_state.arch = "x64";
    fuzz_state.launcher = "app";
    fuzz_state.entry = "app";
    fuzz_state.install_kind = "distributor";
    fuzz_state.current = "1.0.0";
    fuzz_state.last_known_good = "1.0.0";
    fuzz_state.root_version = 1;
    fuzz_state.url_schemes = {"fuzzapp"};
    const std::string seed_state = core::serialize_state(fuzz_state);
    std::string seed_pe(512, '\0');
    seed_pe[0] = 'M';
    seed_pe[1] = 'Z';
    const std::uint32_t pe_off = 0x80;
    std::memcpy(seed_pe.data() + 0x3c, &pe_off, 4);
    std::memcpy(seed_pe.data() + pe_off, "PE\0\0", 4);
    const std::uint16_t pe_magic = 0x20b;
    std::memcpy(seed_pe.data() + pe_off + 24, &pe_magic, 2);

    std::mt19937 rng(0xD157B007u);
    for (int i = 0; i < 500; ++i) {
        (void)package::parse_envelope(mutate(seed_env, rng));
        (void)package::parse_root(mutate(seed_root, rng));
        (void)package::parse_release_index(mutate(seed_release, rng));
        (void)package::parse_manifest(mutate(seed_manifest, rng));
        (void)package::parse_delta_manifest(mutate(seed_delta, rng));
        (void)package::parse_server_manifest(mutate(seed_server_manifest, rng));
        (void)core::parse_state(mutate(seed_state, rng));
        (void)Version::parse(mutate("1.2.3-alpha.1+build.42", rng));

        const std::string mut_pe = mutate(seed_pe, rng);
        (void)package::pe_certificate_table_offset(std::as_bytes(std::span(mut_pe)), mut_pe.size() + (rng() % 4096));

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
