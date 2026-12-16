// SPDX-License-Identifier: MIT
// Package format, signature chain and secure extraction tests, including
// hostile packages crafted by hand.
#include "TestSupport.hpp"

#include "package/Bundle.hpp"
#include "package/Package.hpp"
#include "package/Streams.hpp"
#include "package/Tar.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace distributor;
using namespace distributor::package;
using test::TempDir;

namespace {

struct RawEntry {
    tar::Entry entry;
    std::string data;
};

// Writes an arbitrary (possibly malicious) package signed by `key`.
void craft(const std::filesystem::path& out, std::string_view manifest_json, const std::vector<RawEntry>& entries,
           const crypto::SecretKey& key, bool include_manifest = true) {
    auto file = fs::File::open(out, fs::File::Mode::write_truncate);
    REQUIRE(file);
    FileSink sink(*file);
    auto z = ZstdCompressSink::create(sink, {.level = 3});
    REQUIRE(z);
    tar::Writer tw(**z, 0);
    if (include_manifest) {
        const std::string env = sign_envelope(payload_type_manifest, manifest_json, {&key});
        REQUIRE(tw.begin_entry({std::string(manifest_entry), tar::EntryType::file, 0644, env.size(), {}}));
        REQUIRE(tw.write_data(std::as_bytes(std::span(env))));
        REQUIRE(tw.end_entry());
    }
    for (const auto& e : entries) {
        tar::Entry copy = e.entry;
        copy.size = e.entry.type == tar::EntryType::file ? e.data.size() : 0;
        REQUIRE(tw.begin_entry(copy));
        if (!e.data.empty()) REQUIRE(tw.write_data(std::as_bytes(std::span(e.data))));
        REQUIRE(tw.end_entry());
    }
    REQUIRE(tw.finish());
    REQUIRE(file->close());
}

std::string sha(std::string_view s) { return crypto::hex(crypto::sha256(s)); }

std::string manifest_for(std::string_view files_json, std::string_view entry = "app") {
    return std::format(R"({{"_type":"manifest","format_version":1,"app":{{"id":"com.example.test","name":"T","version":"1.0.0"}},
"platform":{{"os":"linux","arch":"x64"}},"entry":"{}","created":"2026-01-01T00:00:00Z","files":[{}]}})",
                       entry, files_json);
}

Manifest sample_tree(const std::filesystem::path& dir) {
    test::write(dir / "app", "#!/bin/sh\necho hi\n", true);
    test::write(dir / "lib" / "libx.so.1", std::string(200000, 'L'));
    std::filesystem::create_symlink("libx.so.1", dir / "lib" / "libx.so");
    test::write(dir / "share" / "data.txt", "data");
    return {};
}

PackOptions pack_options(const std::filesystem::path& in, const std::filesystem::path& out) {
    PackOptions o;
    o.input_dir = in;
    o.output_file = out;
    o.app_id = "com.example.test";
    o.app_name = "Test";
    o.version = *Version::parse("1.0.0");
    o.os = "linux";
    o.arch = "x64";
    o.entry = "app";
    o.zstd.level = 3;
    o.mtime = 1700000000;
    return o;
}

}  // namespace

TEST_CASE("tar writer and strict reader round-trip long and unicode names", "[package][tar]") {
    TempDir dir;
    const std::string long_name = std::string(150, 'a') + "/" + std::string(120, 'b') + "/file.txt";
    const std::string unicode = "dữ-liệu/tệp.txt";
    {
        auto f = fs::File::open(dir / "t.tar", fs::File::Mode::write_new);
        REQUIRE(f);
        FileSink sink(*f);
        tar::Writer w(sink, 0);
        for (const auto& name : {long_name, unicode}) {
            REQUIRE(w.begin_entry({name, tar::EntryType::file, 0755, 3, {}}));
            REQUIRE(w.write_data(std::as_bytes(std::span(std::string_view("abc")))));
            REQUIRE(w.end_entry());
        }
        REQUIRE(w.begin_entry({"link", tar::EntryType::symlink, 0777, 0, std::string(130, 'c')}));
        REQUIRE(w.end_entry());
        REQUIRE(w.finish());
    }
    auto f = fs::File::open(dir / "t.tar", fs::File::Mode::read);
    REQUIRE(f);
    FileSource src(*f);
    tar::Reader r(src);
    tar::Entry e;
    REQUIRE(*r.next(e));
    CHECK(e.path == long_name);
    CHECK(e.mode == 0755);
    REQUIRE(*r.next(e));
    CHECK(e.path == unicode);
    REQUIRE(*r.next(e));
    CHECK(e.type == tar::EntryType::symlink);
    CHECK(e.link_target == std::string(130, 'c'));
    CHECK_FALSE(*r.next(e));
}

TEST_CASE("relative path validation rejects traversal and reserved names", "[package][security]") {
    for (const char* bad : {"../x", "a/../../x", "/etc/passwd", "a//b", "a/./b", ".distributor/x", "a\\b", ""}) {
        INFO(bad);
        CHECK_FALSE(validate_relative_path(bad, "linux"));
    }
    CHECK(validate_relative_path("bin/app", "linux"));
    CHECK(validate_relative_path("a:b", "linux"));
    CHECK_FALSE(validate_relative_path("a:b", "windows"));
    CHECK_FALSE(validate_relative_path("dir/CON.txt", "windows"));
    CHECK_FALSE(validate_relative_path("name.", "windows"));
}

TEST_CASE("packages round-trip with permissions, symlinks and verification", "[package]") {
    TempDir dir;
    auto keys = test::make_keys();
    sample_tree(dir / "in");
    auto created = create_package(pack_options(dir / "in", dir / "app.distpkg"), keys.release, CancelToken{});
    REQUIRE(created);
    CHECK(created->sha256 == crypto::hex(*crypto::sha256_file(dir / "app.distpkg")));

    auto manifest = read_manifest(dir / "app.distpkg", keys.meta);
    REQUIRE(manifest);
    CHECK(manifest->files.size() == 6);  // app, lib, lib/libx.so, lib/libx.so.1, share, share/data.txt

    std::uint64_t last = 0;
    auto extracted = extract_package(dir / "app.distpkg", dir / "out", keys.meta,
                                     {"com.example.test", "linux", "x64", *Version::parse("1.0.0")},
                                     [&](std::uint64_t d, std::uint64_t) { last = d; }, CancelToken{});
    REQUIRE(extracted);
    CHECK(last == manifest->total_bytes());
    CHECK(test::read(dir / "out" / "lib" / "libx.so.1") == std::string(200000, 'L'));
    CHECK(std::filesystem::read_symlink(dir / "out" / "lib" / "libx.so") == "libx.so.1");
#if !defined(_WIN32)
    CHECK((*fs::get_permissions(dir / "out" / "app") & 0111) != 0);
#endif
    CHECK(verify_tree(dir / "out", *manifest));

    // Identical inputs produce byte-identical packages (reproducibility).
    auto again = create_package(pack_options(dir / "in", dir / "app2.distpkg"), keys.release, CancelToken{});
    REQUIRE(again);
    CHECK(again->sha256 == created->sha256);

    // Tampering with an extracted file is detected by verify_tree.
    test::write(dir / "out" / "share" / "data.txt", "DATA");
    CHECK(verify_tree(dir / "out", *manifest).error().code == Errc::hash_mismatch);
}

TEST_CASE("packages signed by an untrusted key are rejected before extraction", "[package][security]") {
    TempDir dir;
    auto trusted = test::make_keys();
    auto attacker = test::make_keys();
    sample_tree(dir / "in");
    REQUIRE(create_package(pack_options(dir / "in", dir / "evil.distpkg"), attacker.release, CancelToken{}));
    auto r = extract_package(dir / "evil.distpkg", dir / "out", trusted.meta, {}, nullptr, CancelToken{});
    REQUIRE_FALSE(r);
    CHECK(r.error().code == Errc::signature_invalid);
    CHECK_FALSE(std::filesystem::exists(dir / "out"));
}

TEST_CASE("identity, OS and architecture mismatches are rejected", "[package][security]") {
    TempDir dir;
    auto keys = test::make_keys();
    sample_tree(dir / "in");
    REQUIRE(create_package(pack_options(dir / "in", dir / "app.distpkg"), keys.release, CancelToken{}));
    CHECK(extract_package(dir / "app.distpkg", dir / "o1", keys.meta, {"com.example.test", "linux", "arm64", {}}, nullptr, {})
              .error().code == Errc::incompatible);
    CHECK(extract_package(dir / "app.distpkg", dir / "o2", keys.meta, {"com.example.test", "windows", "x64", {}}, nullptr, {})
              .error().code == Errc::incompatible);
    CHECK(extract_package(dir / "app.distpkg", dir / "o3", keys.meta, {"com.example.test", "", "", *Version::parse("2.0.0")},
                          nullptr, {})
              .error().code == Errc::untrusted);
    auto other_app = test::make_keys("com.example.other");
    // Same key material, different app id in root: rejected.
    other_app.meta.keys = keys.meta.keys;
    other_app.meta.release = keys.meta.release;
    CHECK(read_manifest(dir / "app.distpkg", other_app.meta).error().code == Errc::untrusted);
}

TEST_CASE("hostile packages are rejected", "[package][security]") {
    TempDir dir;
    auto keys = test::make_keys();
    const std::string body = "#!/bin/sh\n";
    const std::string app_file = std::format(R"({{"path":"app","type":"file","mode":493,"size":{},"sha256":"{}"}})", body.size(), sha(body));
    auto expect_fail = [&](std::string name, std::string manifest, std::vector<RawEntry> entries, Errc code) {
        DYNAMIC_SECTION(name) {
            craft(dir / (name + ".distpkg"), manifest, entries, keys.release);
            auto r = extract_package(dir / (name + ".distpkg"), dir / ("out-" + name), keys.meta, {}, nullptr, {});
            REQUIRE_FALSE(r);
            CHECK(r.error().code == code);
            CHECK_FALSE(std::filesystem::exists(dir / ("out-" + name)));
        }
    };
    expect_fail("traversal-in-manifest",
                manifest_for(app_file + R"(,{"path":"../evil","type":"file","mode":420,"size":1,"sha256":")" + sha("x") + R"("})"),
                {{{"app", tar::EntryType::file, 0755, 0, {}}, body}, {{"../evil", tar::EntryType::file, 0644, 0, {}}, "x"}},
                Errc::unsafe_path);
    expect_fail("entry-not-in-manifest", manifest_for(app_file),
                {{{"app", tar::EntryType::file, 0755, 0, {}}, body}, {{"extra", tar::EntryType::file, 0644, 0, {}}, "x"}},
                Errc::corrupt);
    expect_fail("content-tampered", manifest_for(app_file), {{{"app", tar::EntryType::file, 0755, 0, {}}, "#!/bin/sX\n"}},
                Errc::hash_mismatch);
    expect_fail("absolute-symlink",
                manifest_for(app_file + R"(,{"path":"lib","type":"symlink","mode":511,"target":"/etc"})"),
                {{{"app", tar::EntryType::file, 0755, 0, {}}, body}, {{"lib", tar::EntryType::symlink, 0777, 0, "/etc"}, ""}},
                Errc::unsafe_path);
    expect_fail("escaping-symlink",
                manifest_for(app_file + R"(,{"path":"lib","type":"symlink","mode":511,"target":"../../.."})"),
                {{{"app", tar::EntryType::file, 0755, 0, {}}, body}, {{"lib", tar::EntryType::symlink, 0777, 0, "../../.."}, ""}},
                Errc::unsafe_path);
    expect_fail("write-through-symlink",
                manifest_for(app_file + R"(,{"path":"d","type":"symlink","mode":511,"target":"."},{"path":"d/x","type":"file","mode":420,"size":1,"sha256":")" + sha("x") + R"("})"),
                {{{"app", tar::EntryType::file, 0755, 0, {}}, body}}, Errc::unsafe_path);
    expect_fail("declared-size-lie", manifest_for(app_file), {{{"app", tar::EntryType::file, 0755, 0, {}}, body + "more"}},
                Errc::corrupt);
    expect_fail("missing-entry-file", manifest_for(app_file, "missing"), {{{"app", tar::EntryType::file, 0755, 0, {}}, body}},
                Errc::corrupt);
    expect_fail("setuid-mode", manifest_for(std::format(R"({{"path":"app","type":"file","mode":2541,"size":{},"sha256":"{}"}})", body.size(), sha(body))),
                {{{"app", tar::EntryType::file, 04755, 0, {}}, body}}, Errc::corrupt);

    SECTION("hard links are refused by the tar reader") {
        // Craft a raw ustar hard link header after a valid manifest.
        craft(dir / "hl.distpkg", manifest_for(app_file), {{{"app", tar::EntryType::file, 0755, 0, {}}, body}}, keys.release);
        // Re-open, append a hand-made '1' entry is not possible through the
        // writer API; instead verify the reader rejects typeflag '1'.
        std::string header(512, '\0');
        std::memcpy(header.data(), "evil", 4);
        std::memcpy(header.data() + 100, "0000644", 7);
        std::memcpy(header.data() + 124, "00000000000", 11);
        header[156] = '1';
        std::memcpy(header.data() + 157, "/etc/passwd", 11);
        std::memcpy(header.data() + 257, "ustar", 6);
        std::memcpy(header.data() + 263, "00", 2);
        unsigned sum = 0;
        std::memset(header.data() + 148, ' ', 8);
        for (unsigned char c : header) sum += c;
        auto oct = std::format("{:06o}", sum);
        std::memcpy(header.data() + 148, oct.data(), 6);
        header[154] = '\0';
        test::write(dir / "hl.tar", header + std::string(1024, '\0'));
        auto f = fs::File::open(dir / "hl.tar", fs::File::Mode::read);
        REQUIRE(f);
        FileSource src(*f);
        tar::Reader r(src);
        tar::Entry e;
        auto next = r.next(e);
        REQUIRE_FALSE(next);
        CHECK(next.error().code == Errc::unsafe_path);
    }

    SECTION("a package without a manifest is rejected") {
        craft(dir / "nomanifest.distpkg", "", {{{"app", tar::EntryType::file, 0755, 0, {}}, body}}, keys.release, false);
        CHECK(read_manifest(dir / "nomanifest.distpkg", keys.meta).error().code == Errc::corrupt);
    }

    SECTION("declared sizes above the limit are refused before writing") {
        const std::string huge = std::format(R"({{"path":"app","type":"file","mode":493,"size":{},"sha256":"{}"}})",
                                             std::uint64_t{1} << 40, sha(body));
        craft(dir / "bomb.distpkg", manifest_for(huge), {}, keys.release);
        auto r = extract_package(dir / "bomb.distpkg", dir / "bomb", keys.meta, {}, nullptr, {});
        REQUIRE_FALSE(r);
        CHECK(r.error().code == Errc::limit_exceeded);
    }

    SECTION("truncated packages are rejected") {
        craft(dir / "full.distpkg", manifest_for(app_file), {{{"app", tar::EntryType::file, 0755, 0, {}}, body}}, keys.release);
        auto full = test::read(dir / "full.distpkg");
        test::write(dir / "trunc.distpkg", full.substr(0, full.size() - 20));
        CHECK_FALSE(extract_package(dir / "trunc.distpkg", dir / "trunc", keys.meta, {}, nullptr, {}));
        CHECK_FALSE(std::filesystem::exists(dir / "trunc"));
    }
}

TEST_CASE("extraction refuses an existing destination", "[package][security]") {
    TempDir dir;
    auto keys = test::make_keys();
    sample_tree(dir / "in");
    REQUIRE(create_package(pack_options(dir / "in", dir / "app.distpkg"), keys.release, CancelToken{}));
    std::filesystem::create_directories(dir / "out");
    CHECK(extract_package(dir / "app.distpkg", dir / "out", keys.meta, {}, nullptr, {}).error().code == Errc::already_exists);
}

TEST_CASE("cancellation stops packaging and extraction", "[package]") {
    TempDir dir;
    auto keys = test::make_keys();
    sample_tree(dir / "in");
    CancelToken cancel;
    cancel.cancel();
    CHECK(create_package(pack_options(dir / "in", dir / "app.distpkg"), keys.release, cancel).error().code == Errc::cancelled);
    CHECK_FALSE(std::filesystem::exists(dir / "app.distpkg"));
}

TEST_CASE("self-extracting bundles locate and verify their payload", "[package][bundle]") {
    TempDir dir;
    test::write(dir / "stub", std::string(10000, 'S'), true);
    test::write(dir / "a.txt", "alpha");
    test::write(dir / "b.bin", std::string(70000, 'b'));
    auto loc = create_bundle(dir / "stub", {{"a.txt", dir / "a.txt", false}, {"b.bin", dir / "b.bin", true}}, dir / "setup");
    REQUIRE(loc);
    CHECK(loc->payload_offset == 10000);
    auto found = find_bundle(dir / "setup");
    REQUIRE(found);
    REQUIRE(found->has_value());
    CHECK((*found)->payload_size == loc->payload_size);
    auto names = extract_bundle(dir / "setup", **found, dir / "x");
    REQUIRE(names);
    CHECK(names->size() == 2);
    CHECK(test::read(dir / "x" / "b.bin") == std::string(70000, 'b'));
    // A plain stub has no payload.
    auto none = find_bundle(dir / "stub");
    REQUIRE(none);
    CHECK_FALSE(none->has_value());
    // Corrupting the payload is detected.
    auto bytes = test::read(dir / "setup");
    bytes[10000 + 600] ^= 0x55;
    test::write(dir / "bad", bytes);
    CHECK(find_bundle(dir / "bad").error().code == Errc::corrupt);
}

TEST_CASE("PE certificate table offsets are parsed from the optional header", "[package][bundle]") {
    std::vector<std::byte> pe(1024, std::byte{0});
    pe[0] = std::byte{'M'};
    pe[1] = std::byte{'Z'};
    const std::uint32_t lfanew = 0x80;
    std::memcpy(pe.data() + 0x3c, &lfanew, 4);
    std::memcpy(pe.data() + lfanew, "PE\0\0", 4);
    const std::uint16_t magic = 0x20b;  // PE32+
    std::memcpy(pe.data() + lfanew + 24, &magic, 2);
    const std::uint32_t cert_offset = 5000, cert_size = 200;
    std::memcpy(pe.data() + lfanew + 24 + 112 + 32, &cert_offset, 4);
    std::memcpy(pe.data() + lfanew + 24 + 112 + 36, &cert_size, 4);
    CHECK(pe_certificate_table_offset(pe, 5200) == 5000u);
    CHECK_FALSE(pe_certificate_table_offset(pe, 5100));  // table beyond end of file

    // Crafted PE e_lfanew near UINT32_MAX must not wrap 32-bit arithmetic or read out of bounds.
    std::vector<std::byte> bad_pe(1024, std::byte{0});
    bad_pe[0] = std::byte{'M'};
    bad_pe[1] = std::byte{'Z'};
    for (const std::uint32_t bad_lfanew : {0xFFFFFFF0u, 0xFFFFFFEAu, 0xFFFFFFFFu, 0x80000000u}) {
        std::memcpy(bad_pe.data() + 0x3c, &bad_lfanew, 4);
        CHECK_FALSE(pe_certificate_table_offset(bad_pe, 4096));
    }
}
