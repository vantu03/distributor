// SPDX-License-Identifier: MIT
#include "TestSupport.hpp"

#include "foundation/Http.hpp"
#include "foundation/Process.hpp"
#include "foundation/Version.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>

using namespace distributor;
using test::TempDir;

TEST_CASE("semantic versions parse and order per SemVer 2.0", "[foundation][version]") {
    const auto v = [](std::string_view s) {
        auto r = Version::parse(s);
        REQUIRE(r);
        return *r;
    };
    CHECK(v("1.2.3").to_string() == "1.2.3");
    CHECK(v("v1.2.3").to_string() == "1.2.3");
    CHECK(v("1.0.0-alpha") < v("1.0.0-alpha.1"));
    CHECK(v("1.0.0-alpha.1") < v("1.0.0-alpha.beta"));
    CHECK(v("1.0.0-beta.2") < v("1.0.0-beta.11"));
    CHECK(v("1.0.0-rc.1") < v("1.0.0"));
    CHECK(v("1.0.0+build.5") == v("1.0.0"));
    CHECK(v("2.0.0") > v("1.99.99"));
    CHECK_FALSE(Version::parse("1.2"));
    CHECK_FALSE(Version::parse("01.2.3"));
    CHECK_FALSE(Version::parse("1.2.3-"));
    CHECK_FALSE(Version::parse("1.2.3-01"));
    CHECK_FALSE(Version::parse("1.2.3/../x"));
}

TEST_CASE("atomic writes replace content and leave no temporary files", "[foundation][fs]") {
    TempDir dir;
    const auto file = dir / "state.json";
    REQUIRE(fs::write_file_atomic(file, "one"));
    REQUIRE(fs::write_file_atomic(file, "two"));
    CHECK(test::read(file) == "two");
    int entries = 0;
    for ([[maybe_unused]] const auto& e : std::filesystem::directory_iterator(dir.path())) ++entries;
    CHECK(entries == 1);
}

TEST_CASE("read_file enforces its size limit", "[foundation][fs]") {
    TempDir dir;
    test::write(dir / "big", std::string(4096, 'x'));
    auto r = fs::read_file(dir / "big", 1024);
    REQUIRE_FALSE(r);
    CHECK(r.error().code == Errc::limit_exceeded);
}

TEST_CASE("file locks are exclusive across handles", "[foundation][fs]") {
    TempDir dir;
    auto a = fs::FileLock::try_acquire(dir / "lock");
    REQUIRE(a);
    auto b = fs::FileLock::try_acquire(dir / "lock");
    REQUIRE_FALSE(b);
    CHECK(b.error().code == Errc::busy);
    *a = fs::FileLock{};
    CHECK(fs::FileLock::try_acquire(dir / "lock"));
}

TEST_CASE("sha256 and Ed25519 primitives", "[foundation][crypto]") {
    CHECK(crypto::hex(crypto::sha256("abc")) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    auto key = crypto::SecretKey::generate();
    REQUIRE(key);
    const std::string msg = "payload";
    const auto sig = key->sign(std::as_bytes(std::span(msg)));
    CHECK(crypto::verify(key->public_key(), std::as_bytes(std::span(msg)), sig));
    const std::string other = "payloaD";
    CHECK_FALSE(crypto::verify(key->public_key(), std::as_bytes(std::span(other)), sig));
    auto b64 = crypto::unbase64(crypto::base64(sig));
    REQUIRE(b64);
    CHECK(b64->size() == crypto::signature_size);
    CHECK_FALSE(crypto::unbase64("not base64!"));
    std::string secret = "top-secret-seed-material";
    crypto::secure_zero(secret.data(), secret.size());
    CHECK(std::all_of(secret.begin(), secret.end(), [](char c) { return c == '\0'; }));
}

TEST_CASE("RFC 3339 timestamps round-trip", "[foundation]") {
    const std::int64_t t = 1765000000;
    const auto text = platform::format_rfc3339(t);
    auto back = platform::parse_rfc3339(text);
    REQUIRE(back);
    CHECK(*back == t);
    CHECK_FALSE(platform::parse_rfc3339("2026-02-30T00:00:00Z"));
    CHECK_FALSE(platform::parse_rfc3339("2026-01-01 00:00:00"));
}

TEST_CASE("URL resolution and scheme policy", "[foundation][net]") {
    CHECK(net::resolve_url("https://h/a/b/release.json", "packages/x.distpkg") == "https://h/a/b/packages/x.distpkg");
    CHECK(net::resolve_url("https://h/a/", "x") == "https://h/a/x");
    CHECK(net::resolve_url("https://h/a/b", "/x") == "https://h/x");
    CHECK(net::resolve_url("https://h/a/", "https://cdn/x") == "https://cdn/x");
    CancelToken cancel;
    net::Request insecure;
    insecure.url = "http://example.com/release.json";
    auto r = net::fetch(insecure, 1024, cancel);
    REQUIRE_FALSE(r);
    CHECK(r.error().code == Errc::untrusted);
    net::Request ftp;
    ftp.url = "ftp://example.com/x";
    CHECK(net::fetch(ftp, 1024, cancel).error().code == Errc::unsupported);
}

TEST_CASE("file:// downloads resume and enforce declared size", "[foundation][net]") {
    TempDir dir;
    const std::string body(300000, 'z');
    test::write(dir / "src.bin", body);
    test::write(dir / "dest.part", body.substr(0, 1000));  // partial earlier attempt
    CancelToken cancel;
    net::Request req;
    req.url = net::file_url(dir / "src.bin");
    REQUIRE(net::download(req, dir / "dest.part", body.size(), nullptr, cancel));
    CHECK(test::read(dir / "dest.part") == body);
    auto too_small = net::download(req, dir / "other.part", 10, nullptr, cancel);
    REQUIRE_FALSE(too_small);
    CHECK(too_small.error().code == Errc::limit_exceeded);
}

TEST_CASE("processes are spawned without a shell", "[foundation][process]") {
#if !defined(_WIN32)
    process::SpawnOptions o;
    o.executable = "/bin/sh";
    o.args = {"-c", "exit 7"};
    auto code = process::run(o);
    REQUIRE(code);
    CHECK(*code == 7);
    // Metacharacters in arguments are passed verbatim.
    TempDir dir;
    o.executable = std::filesystem::exists("/usr/bin/touch") ? "/usr/bin/touch" : "/bin/touch";
    o.args = {(dir / "a; rm -rf b").string()};
    REQUIRE(process::run(o));
    CHECK(std::filesystem::exists(dir / "a; rm -rf b"));
    CHECK_FALSE(process::is_running(999999999));
#endif
    CHECK(process::quote_windows_arg(L"a b") == L"\"a b\"");
    CHECK(process::quote_windows_arg(L"a\\\"b") == L"\"a\\\\\\\"b\"");
    CHECK(process::quote_windows_arg(L"plain") == L"plain");
}
