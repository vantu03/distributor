// SPDX-License-Identifier: MIT
// Repository metadata: root rotation, release index verification, rollback
// and freeze protection.
#include "TestSupport.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace distributor;
using namespace distributor::package;

namespace {

ReleaseIndex sample_index(std::uint64_t version, std::int64_t expires_in = 86400) {
    ReleaseIndex idx;
    idx.version = version;
    idx.app_id = "com.example.test";
    idx.channel = "stable";
    idx.published = platform::unix_now();
    idx.expires = platform::unix_now() + expires_in;
    Release r;
    r.version = *Version::parse("1.1.0");
    r.artifacts.push_back({"linux", "x64", ArtifactKind::full, "", "packages/a.distpkg", 10, std::string(64, 'a')});
    idx.releases.push_back(r);
    return idx;
}

std::string sign_index(const ReleaseIndex& idx, const crypto::SecretKey& key) {
    return sign_envelope(payload_type_release, serialize_release_index(idx), {&key});
}

ReleaseIndexExpectations expect(std::uint64_t min_version = 0) {
    return {"com.example.test", "stable", platform::unix_now(), min_version};
}

}  // namespace

TEST_CASE("root metadata is self-signed and round-trips", "[metadata]") {
    auto keys = test::make_keys();
    auto root = verify_initial_root(keys.root_envelope);
    REQUIRE(root);
    CHECK(root->app_id == "com.example.test");
    CHECK(root->release.threshold == 1);
    // Signed by the release key instead of the root key: rejected.
    const auto forged = sign_envelope(payload_type_root, serialize_root(keys.meta), {&keys.release});
    CHECK(verify_initial_root(forged).error().code == Errc::signature_invalid);
    // Wrong payload type (a release signature cannot be replayed as root).
    const auto confused = sign_envelope(payload_type_release, serialize_root(keys.meta), {&keys.root});
    CHECK(verify_initial_root(confused).error().code == Errc::signature_invalid);
}

TEST_CASE("root rotation requires old and new root signatures", "[metadata][rotation]") {
    auto keys = test::make_keys();
    auto new_root_key = *crypto::SecretKey::generate();
    Root next = keys.meta;
    next.version = 2;
    const auto nid = crypto::key_id(new_root_key.public_key());
    next.keys.erase(keys.meta.root.key_ids.front());
    next.keys.emplace(nid, new_root_key.public_key());
    next.root = {{nid}, 1};
    const std::string payload = serialize_root(next);

    SECTION("signed by both: accepted") {
        auto r = verify_next_root(keys.meta, sign_envelope(payload_type_root, payload, {&keys.root, &new_root_key}));
        REQUIRE(r);
        CHECK(r->version == 2);
    }
    SECTION("signed only by the new key: rejected") {
        auto r = verify_next_root(keys.meta, sign_envelope(payload_type_root, payload, {&new_root_key}));
        CHECK(r.error().code == Errc::signature_invalid);
    }
    SECTION("signed only by the old key: rejected") {
        auto r = verify_next_root(keys.meta, sign_envelope(payload_type_root, payload, {&keys.root}));
        CHECK(r.error().code == Errc::signature_invalid);
    }
    SECTION("version must increase by exactly one") {
        next.version = 3;
        auto r = verify_next_root(keys.meta,
                                  sign_envelope(payload_type_root, serialize_root(next), {&keys.root, &new_root_key}));
        CHECK(r.error().code == Errc::rollback_detected);
    }
}

TEST_CASE("release index verification", "[metadata]") {
    auto keys = test::make_keys();

    SECTION("valid index") {
        auto r = verify_release_index(keys.meta, sign_index(sample_index(5), keys.release), expect());
        REQUIRE(r);
        CHECK(r->releases.front().version.to_string() == "1.1.0");
    }
    SECTION("signed by the root key instead of the release role") {
        CHECK(verify_release_index(keys.meta, sign_index(sample_index(5), keys.root), expect()).error().code ==
              Errc::signature_invalid);
    }
    SECTION("replayed older metadata (rollback attack)") {
        CHECK(verify_release_index(keys.meta, sign_index(sample_index(4), keys.release), expect(5)).error().code ==
              Errc::rollback_detected);
    }
    SECTION("expired metadata (freeze attack)") {
        CHECK(verify_release_index(keys.meta, sign_index(sample_index(5, -10), keys.release), expect()).error().code ==
              Errc::expired);
    }
    SECTION("metadata for another application or channel") {
        auto idx = sample_index(5);
        idx.channel = "beta";
        CHECK(verify_release_index(keys.meta, sign_index(idx, keys.release), expect()).error().code == Errc::untrusted);
        idx.channel = "stable";
        idx.app_id = "com.example.other";
        CHECK(verify_release_index(keys.meta, sign_index(idx, keys.release), expect()).error().code == Errc::untrusted);
    }
    SECTION("payload modified after signing") {
        auto env = sign_index(sample_index(5), keys.release);
        auto parsed = parse_envelope(env);
        REQUIRE(parsed);
        std::string payload = parsed->payload;
        payload.replace(payload.find("1.1.0"), 5, "9.9.9");
        const std::string tampered = std::format(R"({{"payloadType":"{}","payload":"{}","signatures":[{{"keyid":"{}","sig":"{}"}}]}})",
                                                 payload_type_release,
                                                 crypto::base64(std::vector<std::uint8_t>(payload.begin(), payload.end())),
                                                 parsed->signatures[0].key_id, crypto::base64(parsed->signatures[0].sig));
        CHECK(verify_release_index(keys.meta, tampered, expect()).error().code == Errc::signature_invalid);
    }
    SECTION("malformed documents never crash the parser") {
        for (const char* junk : {"", "{}", "[]", "null", R"({"payloadType":1})", R"({"payloadType":"x","payload":"!!"})",
                                 "{\"payloadType\":\"x\",\"payload\":\"e30=\",\"signatures\":{}}"}) {
            CHECK_FALSE(verify_release_index(keys.meta, junk, expect()));
        }
    }
}

TEST_CASE("server manifest.json signs, verifies per OS/arch and rejects tampering", "[metadata][manifest]") {
    auto keys = test::make_keys("com.example.minicut");

    ServerManifest m;
    m.app_id = "com.example.minicut";
    m.channel = "stable";
    m.version = *Version::parse("2.0.0");
    m.published = platform::unix_now();
    m.notes = "Added timeline export";

    ServerManifestPlatform linux_x64;
    linux_x64.download_url = "packages/minicut-2.0.0-linux-x64-full.distpkg";
    linux_x64.sha256 = std::string(64, 'f');
    linux_x64.size = 42000;
    linux_x64.in_app_install = true;
    sign_server_manifest_platform(m, "linux-x64", linux_x64, keys.release);
    m.platforms.emplace("linux-x64", linux_x64);

    ServerManifestPlatform ios;
    ios.download_url = "https://apps.apple.com/app/id000000";
    ios.in_app_install = false;
    sign_server_manifest_platform(m, "ios", ios, keys.release);
    m.platforms.emplace("ios", ios);

    const std::string json_text = serialize_server_manifest(m);
    auto parsed = parse_server_manifest(json_text);
    REQUIRE(parsed);
    CHECK(parsed->version.to_string() == "2.0.0");
    REQUIRE(parsed->platforms.contains("linux-x64"));
    REQUIRE(parsed->platforms.contains("ios"));
    CHECK(parsed->platforms.at("linux-x64").in_app_install);
    CHECK_FALSE(parsed->platforms.at("ios").in_app_install);

    // Valid signature passes against both Root and raw PublicKey.
    CHECK(verify_server_manifest_platform(*parsed, "linux-x64", parsed->platforms.at("linux-x64"), keys.meta));
    CHECK(verify_server_manifest_platform_with_key(*parsed, "linux-x64", parsed->platforms.at("linux-x64"),
                                                   keys.release.public_key()));

    // Tampering with download_url, sha256, version or platform key invalidates signature.
    auto bad = parsed->platforms.at("linux-x64");
    bad.download_url = "https://evil.example/trojan.distpkg";
    CHECK(verify_server_manifest_platform(*parsed, "linux-x64", bad, keys.meta).error().code ==
          Errc::signature_invalid);

    CHECK(verify_server_manifest_platform(*parsed, "windows-x64", parsed->platforms.at("linux-x64"), keys.meta)
              .error()
              .code == Errc::signature_invalid);

    // Signed by untrusted attacker key: rejected.
    auto attacker = test::make_keys("com.example.minicut");
    CHECK(verify_server_manifest_platform(*parsed, "linux-x64", parsed->platforms.at("linux-x64"), attacker.meta)
              .error()
              .code == Errc::signature_invalid);
}
