// SPDX-License-Identifier: MIT
// Comprehensive unit and cross-platform E2E tests for URL Schemes (Deep Linking):
//   - RFC 3986 validation, normalization, deduplication, and reserved-scheme denylist
//   - .distpkg manifest and InstallState serialization & backwards compatibility
//   - macOS Info.plist CFBundleURLTypes XML injection, merging, and idempotency (+ plutil -lint on macOS)
//   - Native Linux .deb and .rpm MimeType=x-scheme-handler/<scheme>; + desktop-db hooks
//   - Live OS registration, launcher URL arg passthrough, upgrade refresh, ownership-safe uninstall,
//     and C ABI / C++ SDK InstallInfo.url_schemes inspection
#include "TestSupport.hpp"

#include "core/Install.hpp"
#include "core/State.hpp"
#include "core/Update.hpp"
#include "foundation/Fs.hpp"
#include "foundation/Process.hpp"
#include "foundation/Runtime.hpp"
#include "package/LinuxPackages.hpp"
#include "package/Metadata.hpp"
#include "package/Package.hpp"
#include "package/Plist.hpp"
#include "package/Streams.hpp"
#include "package/Tar.hpp"

#include <distributor/distributor.h>
#include <distributor/distributor.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <format>
#include <map>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <cstdlib>
#endif

using namespace distributor;
using namespace distributor::package;
using test::TempDir;

namespace {

namespace stdfs = std::filesystem;

stdfs::path bin_dir() { return stdfs::path(DISTRIBUTOR_TEST_BIN_DIR); }

int run_cli(const stdfs::path& cwd, std::vector<std::string> args) {
    process::SpawnOptions o;
    o.executable = bin_dir() / core::executable_name("distributor");
    o.args = std::move(args);
    o.working_directory = cwd;
    auto rc = process::run(o);
    REQUIRE(rc);
    return *rc;
}

class MemorySource final : public Source {
public:
    explicit MemorySource(std::span<const std::byte> data) : data_(data) {}
    Result<std::size_t> read(std::span<std::byte> out) override {
        const std::size_t avail = data_.size() - pos_;
        const std::size_t take = std::min(avail, out.size());
        if (take > 0) {
            std::memcpy(out.data(), data_.data() + pos_, take);
            pos_ += take;
        }
        return take;
    }

private:
    std::span<const std::byte> data_;
    std::size_t pos_ = 0;
};

// Extracts named members from a Debian `ar` container.
std::map<std::string, std::vector<std::byte>> read_ar_members(const stdfs::path& deb_file) {
    auto raw_res = fs::read_file(deb_file, 64u << 20);
    REQUIRE(raw_res);
    const std::string& raw = *raw_res;
    REQUIRE(raw.size() >= 8);
    REQUIRE(raw.substr(0, 8) == "!<arch>\n");
    std::map<std::string, std::vector<std::byte>> members;
    std::size_t off = 8;
    while (off + 60 <= raw.size()) {
        std::string name = raw.substr(off, 16);
        while (!name.empty() && (name.back() == ' ' || name.back() == '/')) name.pop_back();
        std::string sz_str = raw.substr(off + 48, 10);
        const std::size_t sz = static_cast<std::size_t>(std::stoull(sz_str));
        off += 60;
        REQUIRE(off + sz <= raw.size());
        std::vector<std::byte> bytes(sz);
        if (sz > 0) std::memcpy(bytes.data(), raw.data() + off, sz);
        members.emplace(std::move(name), std::move(bytes));
        off += sz + (sz % 2);
    }
    return members;
}

// Extracts all regular text entries from a zstd-compressed tar stream.
std::map<std::string, std::string> read_tar_zst(std::span<const std::byte> zst_bytes) {
    MemorySource ms(zst_bytes);
    auto z = ZstdDecompressSource::create(ms);
    REQUIRE(z);
    tar::Reader tr(**z);
    std::map<std::string, std::string> files;
    for (;;) {
        tar::Entry e;
        auto has = tr.next(e);
        REQUIRE(has);
        if (!*has) break;
        if (e.type == tar::EntryType::file && e.size <= (4u << 20)) {
            std::string body(static_cast<std::size_t>(e.size), '\0');
            auto span = std::as_writable_bytes(std::span(body));
            while (!span.empty()) {
                auto n = tr.read_data(span);
                REQUIRE(n);
                REQUIRE(*n > 0);
                span = span.subspan(*n);
            }
            files.emplace(e.path, std::move(body));
        }
    }
    return files;
}

std::uint32_t read_be32(const unsigned char* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

// Decompresses the zstd cpio payload from an RPM v4 file.
std::string read_rpm_cpio_payload(const stdfs::path& rpm_file) {
    auto raw_res = fs::read_file(rpm_file, 64u << 20);
    REQUIRE(raw_res);
    const std::string& raw = *raw_res;
    REQUIRE(raw.size() > 96 + 32);
    std::size_t off = 96;  // skip lead
    auto skip_header = [&](bool pad8) {
        const auto* h = reinterpret_cast<const unsigned char*>(raw.data() + off);
        const std::uint32_t nindex = read_be32(h + 8);
        const std::uint32_t hsize = read_be32(h + 12);
        off += 16 + static_cast<std::size_t>(nindex) * 16 + hsize;
        if (pad8) off += (8 - (off % 8)) % 8;
    };
    skip_header(true);   // signature header
    skip_header(false);  // main header
    REQUIRE(off < raw.size());
    auto payload_span = std::as_bytes(std::span(raw.data() + off, raw.size() - off));
    MemorySource ms(payload_span);
    auto z = ZstdDecompressSource::create(ms);
    REQUIRE(z);
    std::string out;
    std::vector<std::byte> buf(65536);
    for (;;) {
        auto n = (*z)->read(buf);
        REQUIRE(n);
        if (*n == 0) break;
        out.append(reinterpret_cast<const char*>(buf.data()), *n);
    }
    return out;
}

#if defined(__linux__)
struct ScopedEnv {
    std::string key;
    std::optional<std::string> prev;
    ScopedEnv(std::string k, const std::string& val) : key(std::move(k)) {
        if (const char* cur = std::getenv(key.c_str())) prev = cur;
        ::setenv(key.c_str(), val.c_str(), 1);
    }
    ~ScopedEnv() {
        if (prev) ::setenv(key.c_str(), prev->c_str(), 1);
        else ::unsetenv(key.c_str());
    }
};
#endif

#if defined(_WIN32)
bool reg_key_exists(const std::wstring& subkey) {
    HKEY k = nullptr;
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    ::RegCloseKey(k);
    return true;
}

std::optional<std::wstring> reg_read_sz(const std::wstring& subkey, const wchar_t* value_name) {
    HKEY k = nullptr;
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return std::nullopt;
    DWORD type = 0;
    DWORD bytes = 0;
    const LONG rc1 = ::RegQueryValueExW(k, value_name, nullptr, &type, nullptr, &bytes);
    if (rc1 != ERROR_SUCCESS || type != REG_SZ) {
        ::RegCloseKey(k);
        return std::nullopt;
    }
    std::wstring buf(bytes / sizeof(wchar_t) + 1, L'\0');
    const LONG rc2 = ::RegQueryValueExW(k, value_name, nullptr, &type, reinterpret_cast<BYTE*>(buf.data()), &bytes);
    ::RegCloseKey(k);
    if (rc2 != ERROR_SUCCESS) return std::nullopt;
    buf.resize(wcsnlen(buf.c_str(), buf.size()));
    return buf;
}
#endif

}  // namespace

TEST_CASE("url schemes: RFC 3986 validation, normalization, deduplication, and reserved denylist",
          "[url_schemes][unit][security]") {
    CHECK(is_valid_url_scheme("myapp"));
    CHECK(is_valid_url_scheme("my-app+dev.2"));
    CHECK(is_valid_url_scheme("ab"));

    // Invalid syntax / single-letter drive-letter collision / injection characters.
    CHECK_FALSE(is_valid_url_scheme(""));
    CHECK_FALSE(is_valid_url_scheme("c"));
    CHECK_FALSE(is_valid_url_scheme("1app"));
    CHECK_FALSE(is_valid_url_scheme("-app"));
    CHECK_FALSE(is_valid_url_scheme("MyApp"));  // is_valid_url_scheme expects normalized lowercase
    CHECK_FALSE(is_valid_url_scheme("myapp://"));
    CHECK_FALSE(is_valid_url_scheme("my app"));
    CHECK_FALSE(is_valid_url_scheme("my\\app"));
    CHECK_FALSE(is_valid_url_scheme("my/app"));
    CHECK_FALSE(is_valid_url_scheme(std::string(65, 'a')));

    // Reserved/system schemes must be refused.
    for (std::string_view bad : {"http", "https", "file", "ftp", "mailto", "javascript", "vbscript", "data", "blob",
                                 "tel", "sms", "smb", "ssh", "ms-settings", "search-ms", "cmd", "shell", "chrome",
                                 "itms-apps"}) {
        CHECK(is_reserved_url_scheme(bad));
        CHECK_FALSE(is_valid_url_scheme(bad));
    }

    // Normalization lowercases, deduplicates preserving order, and rejects invalid/reserved inputs.
    auto norm = normalize_url_schemes({"MyApp", "myapp-beta", "MYAPP", "app.2+dev"});
    REQUIRE(norm);
    CHECK(*norm == std::vector<std::string>{"myapp", "myapp-beta", "app.2+dev"});
    CHECK(join_url_schemes(*norm) == "myapp,myapp-beta,app.2+dev");
    CHECK(split_url_schemes("myapp,myapp-beta,app.2+dev") == *norm);

    CHECK_FALSE(normalize_url_schemes({"HTTPS"}).has_value());
    CHECK_FALSE(normalize_url_schemes({"myapp://open"}).has_value());
    CHECK_FALSE(normalize_url_schemes({"c"}).has_value());

    std::vector<std::string> too_many;
    for (int i = 0; i < 33; ++i) too_many.push_back("scheme-" + std::to_string(i));
    auto lim = normalize_url_schemes(too_many);
    REQUIRE_FALSE(lim);
    CHECK(lim.error().code == Errc::limit_exceeded);
}

TEST_CASE("url schemes: manifest & InstallState roundtrip and backwards compatibility", "[url_schemes][unit]") {
    TempDir dir;
    auto keys = test::make_keys("com.example.deeplink");
    test::write(dir / "app" / "demo", "#!/bin/sh\necho ok\n", true);

    PackOptions po;
    po.input_dir = dir / "app";
    po.output_file = dir / "demo-1.0.0.distpkg";
    po.app_id = "com.example.deeplink";
    po.app_name = "DeepLink";
    po.version = *Version::parse("1.0.0");
    po.os = "linux";
    po.arch = "x64";
    po.entry = "demo";
    po.url_schemes = {"DeepLink", "deeplink-dev", "deeplink"};
    po.zstd.level = 1;
    auto packed = create_package(po, keys.release, CancelToken{});
    REQUIRE(packed);
    CHECK(packed->manifest.url_schemes == std::vector<std::string>{"deeplink", "deeplink-dev"});

    auto m = read_manifest(packed->file, keys.meta);
    REQUIRE(m);
    CHECK(m->url_schemes == std::vector<std::string>{"deeplink", "deeplink-dev"});

    // Manifest without url_schemes stays backwards compatible.
    PackOptions po_plain = po;
    po_plain.output_file = dir / "plain-1.0.0.distpkg";
    po_plain.url_schemes.clear();
    auto plain_packed = create_package(po_plain, keys.release, CancelToken{});
    REQUIRE(plain_packed);
    CHECK(serialize_manifest(plain_packed->manifest).find("url_schemes") == std::string::npos);
    auto m_plain = read_manifest(plain_packed->file, keys.meta);
    REQUIRE(m_plain);
    CHECK(m_plain->url_schemes.empty());

    // Tampered manifest with reserved scheme must be rejected.
    std::string bad_manifest = serialize_manifest(*m);
    const auto pos = bad_manifest.find("\"deeplink\"");
    REQUIRE(pos != std::string::npos);
    bad_manifest.replace(pos, 10, "\"https\"");
    CHECK_FALSE(parse_manifest(bad_manifest).has_value());

    // Legacy install.json without url_schemes/desktop_integrated parses cleanly.
    const std::string legacy = R"({
      "format": 1,
      "app_id": "com.example.legacy",
      "os": "linux",
      "arch": "x64",
      "launcher": "legacy",
      "entry": "legacy",
      "current": "1.0.0"
    })";
    auto parsed = core::parse_state(legacy);
    REQUIRE(parsed);
    CHECK(parsed->url_schemes.empty());
    CHECK_FALSE(parsed->desktop_integrated);

    parsed->url_schemes = {"legacyapp", "legacy-dev"};
    parsed->icon = "icon.png";
    parsed->publisher = "Legacy Co";
    parsed->desktop_integrated = true;
    auto reparsed = core::parse_state(core::serialize_state(*parsed));
    REQUIRE(reparsed);
    CHECK(reparsed->url_schemes == std::vector<std::string>{"legacyapp", "legacy-dev"});
    CHECK(reparsed->icon == "icon.png");
    CHECK(reparsed->publisher == "Legacy Co");
    CHECK(reparsed->desktop_integrated);
}

TEST_CASE("url schemes: macOS Info.plist CFBundleURLTypes injection, merging, and idempotency",
          "[url_schemes][macos][unit]") {
    const std::string base_plist = R"(<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleIdentifier</key>
	<string>com.example.demo</string>
	<key>CFBundleName</key>
	<string>Demo</string>
</dict>
</plist>
)";

    // Fresh injection creates CFBundleURLTypes.
    auto injected = inject_info_plist_url_schemes(base_plist, "com.example.demo", {"DemoApp", "demo-link"});
    REQUIRE(injected);
    CHECK(injected->find("<key>CFBundleURLTypes</key>") != std::string::npos);
    CHECK(injected->find("<key>CFBundleTypeRole</key>") != std::string::npos);
    CHECK(injected->find("<string>Viewer</string>") != std::string::npos);
    CHECK(injected->find("<string>com.example.demo</string>") != std::string::npos);
    CHECK(extract_info_plist_url_schemes(*injected) == std::vector<std::string>{"demoapp", "demo-link"});

    // Idempotent: re-injecting the same schemes makes zero changes.
    auto again = inject_info_plist_url_schemes(*injected, "com.example.demo", {"demoapp", "DEMO-LINK"});
    REQUIRE(again);
    CHECK(*again == *injected);

    // Adding a new scheme merges cleanly into the existing CFBundleURLTypes <array>
    // without disturbing already-declared entries.
    auto merged = inject_info_plist_url_schemes(*injected, "com.example.demo", {"demoapp", "demo-extra"});
    REQUIRE(merged);
    CHECK(extract_info_plist_url_schemes(*merged) == std::vector<std::string>{"demoapp", "demo-link", "demo-extra"});

    // Self-closing <array/> under CFBundleURLTypes expands cleanly.
    const std::string empty_array_plist = R"(<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0">
<dict>
	<key>CFBundleURLTypes</key>
	<array/>
</dict>
</plist>
)";
    auto expanded = inject_info_plist_url_schemes(empty_array_plist, "com.example.empty", {"emptyapp"});
    REQUIRE(expanded);
    CHECK(extract_info_plist_url_schemes(*expanded) == std::vector<std::string>{"emptyapp"});

    // Reject reserved scheme.
    CHECK_FALSE(inject_info_plist_url_schemes(base_plist, "com.example.demo", {"https"}).has_value());

    // Bundle-level file patcher + native Apple plutil -lint validation on macOS.
    TempDir dir;
    const stdfs::path app = dir / "Demo.app";
    test::write(app / "Contents" / "Info.plist", base_plist);
    auto changed1 = patch_app_bundle_url_schemes(app, "com.example.demo", {"demoapp", "demo-link"});
    REQUIRE(changed1);
    CHECK(*changed1 == true);
    auto changed2 = patch_app_bundle_url_schemes(app, "com.example.demo", {"demoapp", "demo-link"});
    REQUIRE(changed2);
    CHECK(*changed2 == false);
#if defined(__APPLE__)
    auto lint = process::run({"/usr/bin/plutil", {"-lint", (app / "Contents" / "Info.plist").string()}, {}, {}, false});
    REQUIRE(lint);
    CHECK(*lint == 0);
#endif
}

TEST_CASE("url schemes: native Linux .deb and .rpm emit MimeType=x-scheme-handler and desktop hooks",
          "[url_schemes][packagers][unit]") {
    TempDir dir;
    test::write(dir / "app" / "demo", "#!/bin/sh\necho hi\n", true);

    LinuxPackageOptions o;
    o.input_dir = dir / "app";
    o.app_id = "com.example.deeplink";
    o.app_name = "DeepLink";
    o.version = *Version::parse("1.0.0");
    o.arch = "x64";
    o.entry = "demo";
    o.url_schemes = {"DeepApp", "deep-link"};
    o.zstd.level = 1;
    o.mtime = 1700000000;

    // .deb verification
    o.output_file = dir / "deeplink.deb";
    auto deb = create_deb(o, CancelToken{});
    REQUIRE(deb);
    const auto members = read_ar_members(deb->file);
    REQUIRE(members.contains("control.tar.gz"));
    REQUIRE(members.contains("data.tar.zst"));
    const auto data_files = read_tar_zst(members.at("data.tar.zst"));
    const std::string desktop_key = "./usr/share/applications/com.example.deeplink.desktop";
    REQUIRE(data_files.contains(desktop_key));
    CHECK(data_files.at(desktop_key).find("Exec=\"/opt/com.example.deeplink/demo\" %U") != std::string::npos);
    CHECK(data_files.at(desktop_key).find("MimeType=x-scheme-handler/deepapp;x-scheme-handler/deep-link;") !=
          std::string::npos);
    const std::string state_key = "./opt/com.example.deeplink/state/install.json";
    REQUIRE(data_files.contains(state_key));
    CHECK(data_files.at(state_key).find("\"deepapp\"") != std::string::npos);
#if defined(__linux__)
    std::error_code ec;
    if (stdfs::is_regular_file("/usr/bin/dpkg-deb", ec)) {
        auto rc = process::run({"/usr/bin/dpkg-deb", {"--info", deb->file.string()}, {}, {}, false});
        REQUIRE(rc);
        CHECK(*rc == 0);
        const stdfs::path ctrl_dir = dir / "deb-ctrl";
        auto rc2 = process::run({"/usr/bin/dpkg-deb", {"-e", deb->file.string(), ctrl_dir.string()}, {}, {}, false});
        REQUIRE(rc2);
        CHECK(*rc2 == 0);
        REQUIRE(stdfs::is_regular_file(ctrl_dir / "postinst", ec));
        REQUIRE(stdfs::is_regular_file(ctrl_dir / "postrm", ec));
        CHECK(test::read(ctrl_dir / "postinst").find("update-desktop-database") != std::string::npos);
    }
#endif

    // .rpm verification
    o.output_file = dir / "deeplink.rpm";
    auto rpm = create_rpm(o, CancelToken{});
    REQUIRE(rpm);
    auto summary = verify_rpm(rpm->file);
    REQUIRE(summary);
    CHECK(summary->name == "com.example.deeplink");
    const std::string cpio = read_rpm_cpio_payload(rpm->file);
    CHECK(cpio.find("MimeType=x-scheme-handler/deepapp;x-scheme-handler/deep-link;") != std::string::npos);
    CHECK(cpio.find("Exec=\"/opt/com.example.deeplink/demo\" %U") != std::string::npos);

    // Reserved scheme rejected by packagers too.
    o.url_schemes = {"https"};
    CHECK_FALSE(create_deb(o, CancelToken{}).has_value());
    CHECK_FALSE(create_rpm(o, CancelToken{}).has_value());
}

#if defined(__linux__)
TEST_CASE("url schemes linux e2e: package, setup install, desktop MimeType, launcher passthrough, upgrade, uninstall",
          "[url_schemes][linux][e2e]") {
    TempDir tmp;
    const stdfs::path fake_xdg = tmp / "xdg-data";
    stdfs::create_directories(fake_xdg);
    ScopedEnv xdg_guard("XDG_DATA_HOME", fs::to_utf8(fake_xdg));
    ScopedEnv no_gui_guard("DISTRIBUTOR_NO_GUI", "1");

    const stdfs::path project = tmp / "project";
    const stdfs::path build_v1 = project / "build-v1";
    const stdfs::path build_v2 = project / "build-v2";
    const stdfs::path install_root = tmp / "installed";
    const stdfs::path url_capture = tmp / "captured-url.txt";

    const std::string app_script =
        "#!/bin/sh\n"
        "printf '%s|%s' \"${DISTRIBUTOR_VERSION:-}\" \"$*\" > \"" +
        fs::to_utf8(url_capture) + "\"\n";
    test::write(build_v1 / "deeplink", app_script, true);
    test::write(build_v2 / "deeplink", app_script, true);

    test::write(project / "distributor.yaml", R"(app:
  id: com.example.deeplink
  name: DeepLinkApp
  version: 1.0.0
  publisher: Example Inc
  entry: deeplink
  url_schemes: [disttest, disttest-beta]
build:
  provider: prebuilt
targets:
  linux:
    formats: [distpkg, setup]
updates:
  channel: stable
  repository: https://downloads.example.com/com.example.deeplink/
signing:
  release_key: keys/release.key
  root_key: keys/root.key
  root_metadata: keys/root.json
output:
  dir: dist
package:
  zstd_level: 1
)");

    REQUIRE(run_cli(project, {"keygen", "--quiet"}) == 0);
    // Reserved scheme via CLI flag must be refused (exit code 2 = usage/invalid_argument).
    CHECK(run_cli(project, {"package", "--input", fs::to_utf8(build_v1), "--url-scheme", "https", "--quiet"}) == 2);

    // Package v1.0.0 with [disttest, disttest-beta].
    REQUIRE(run_cli(project, {"package", "--input", fs::to_utf8(build_v1), "--quiet"}) == 0);
    const std::string arch(platform::current_arch());
    const stdfs::path setup_v1 =
        project / "dist" / "1.0.0" / std::format("DeepLinkApp-1.0.0-linux-{}-setup", arch);
    REQUIRE(stdfs::is_regular_file(setup_v1));

    // Install v1.0.0 WITH desktop integration into isolated XDG_DATA_HOME.
    auto inst_rc = process::run(
        {setup_v1, {"--root", fs::to_utf8(install_root), "--no-launch", "--quiet"}, project, {}, false});
    REQUIRE(inst_rc);
    REQUIRE(*inst_rc == 0);

    const stdfs::path desktop_path = fake_xdg / "applications" / "com.example.deeplink.desktop";
    REQUIRE(stdfs::is_regular_file(desktop_path));
    const std::string desktop_v1 = test::read(desktop_path);
    CHECK(desktop_v1.find("MimeType=x-scheme-handler/disttest;x-scheme-handler/disttest-beta;") != std::string::npos);
    CHECK(desktop_v1.find(" %U\n") != std::string::npos);

    // C ABI & C++ SDK InstallInfo expose url_schemes.
    {
        sdk::Options opts;
        opts.install_root = fs::to_utf8(install_root);
        auto [updater, err] = sdk::Updater::open(opts);
        REQUIRE_FALSE(err);
        auto [info, ierr] = updater->info();
        REQUIRE_FALSE(ierr);
        CHECK(info.url_schemes == std::vector<std::string>{"disttest", "disttest-beta"});
    }

    // Running the launcher with a deep-link URL forwards it unchanged to the app executable.
    const std::string deep_url = "disttest://open/project/42?tab=timeline";
    auto launch_rc =
        process::run({install_root / "deeplink", {deep_url}, tmp.path(), {}, false});
    REQUIRE(launch_rc);
    CHECK(*launch_rc == 0);
    CHECK(test::read(url_capture) == "1.0.0|" + deep_url);

    // Package v1.1.0 changing schemes to [disttest, disttest-v2] and apply via distributor-updater.
    REQUIRE(run_cli(project, {"package", "--input", fs::to_utf8(build_v2), "--version", "1.1.0", "--url-scheme",
                              "disttest,disttest-v2", "--format", "distpkg", "--quiet"}) == 0);
    const stdfs::path pkg_v2 =
        project / "dist" / "1.1.0" / std::format("DeepLinkApp-1.1.0-linux-{}-full.distpkg", arch);
    REQUIRE(stdfs::is_regular_file(pkg_v2));

    // Stage v1.1.0 into versions/1.1.0 + state/manifests/1.1.0.json and set pending = "1.1.0".
    const core::Layout layout{install_root};
    const std::string root_text = test::read(layout.root_metadata());
    auto root_meta = verify_initial_root(root_text);
    REQUIRE(root_meta);
    auto m2 = extract_package(pkg_v2, layout.version_dir("1.1.0"), *root_meta,
                              {"com.example.deeplink", "linux", arch, *Version::parse("1.1.0")}, nullptr,
                              CancelToken{});
    REQUIRE(m2);
    REQUIRE(fs::write_file_atomic(layout.manifest_file("1.1.0"), serialize_manifest(*m2)));
    auto st = core::load_state(layout);
    REQUIRE(st);
    st->pending = "1.1.0";
    REQUIRE(core::save_state(layout, *st));

    auto apply_rc = process::run(
        {layout.updater(), {"apply", "--root", fs::to_utf8(install_root), "--quiet"}, tmp.path(), {}, false});
    REQUIRE(apply_rc);
    REQUIRE(*apply_rc == 0);

    // Desktop file must have refreshed automatically to [disttest, disttest-v2].
    const std::string desktop_v2 = test::read(desktop_path);
    CHECK(desktop_v2.find("MimeType=x-scheme-handler/disttest;x-scheme-handler/disttest-v2;") != std::string::npos);
    CHECK(desktop_v2.find("disttest-beta") == std::string::npos);

    auto st_after = core::load_state(layout);
    REQUIRE(st_after);
    CHECK(st_after->url_schemes == std::vector<std::string>{"disttest", "disttest-v2"});

    // Uninstall removes .desktop cleanly.
    auto uninst_rc = process::run(
        {layout.updater(), {"uninstall", "--root", fs::to_utf8(install_root), "--quiet"}, tmp.path(), {}, false});
    REQUIRE(uninst_rc);
    REQUIRE(*uninst_rc == 0);
    CHECK_FALSE(stdfs::exists(desktop_path));
}
#endif

#if defined(__APPLE__)
TEST_CASE("url schemes macos e2e: package patches staged .app Info.plist without mutating source bundle",
          "[url_schemes][macos][e2e]") {
    TempDir tmp;
    const stdfs::path project = tmp / "project";
    const stdfs::path src_app = project / "DeepLink.app";
    const std::string orig_plist = R"(<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleExecutable</key>
	<string>deeplink</string>
	<key>CFBundleIdentifier</key>
	<string>com.example.deeplinkmac</string>
	<key>CFBundleName</key>
	<string>DeepLink</string>
</dict>
</plist>
)";
    test::write(src_app / "Contents" / "Info.plist", orig_plist);
    test::write(src_app / "Contents" / "MacOS" / "deeplink", "#!/bin/sh\necho mac-ok\n", true);

    test::write(project / "distributor.yaml", R"(app:
  id: com.example.deeplinkmac
  name: DeepLink
  version: 1.0.0
  entry: Contents/MacOS/deeplink
  url_schemes: [distmac, distmac-beta]
build:
  provider: prebuilt
targets:
  macos:
    formats: [distpkg]
updates:
  channel: stable
  repository: https://downloads.example.com/com.example.deeplinkmac/
signing:
  release_key: keys/release.key
  root_key: keys/root.key
  root_metadata: keys/root.json
output:
  dir: dist
package:
  zstd_level: 1
)");

    REQUIRE(run_cli(project, {"keygen", "--quiet"}) == 0);
    REQUIRE(run_cli(project, {"package", "--input", fs::to_utf8(src_app), "--quiet"}) == 0);

    // Original source bundle must NOT be mutated.
    CHECK(test::read(src_app / "Contents" / "Info.plist") == orig_plist);

    // Packaged .distpkg contains the patched Info.plist AND url_schemes in manifest.
    const std::string arch(platform::current_arch());
    const stdfs::path pkg = project / "dist" / "1.0.0" / std::format("DeepLink-1.0.0-macos-{}-full.distpkg", arch);
    REQUIRE(stdfs::is_regular_file(pkg));

    auto root_meta = verify_initial_root(test::read(project / "keys" / "root.json"));
    REQUIRE(root_meta);
    const stdfs::path extracted = tmp / "extracted";
    auto m = extract_package(pkg, extracted, *root_meta,
                             {"com.example.deeplinkmac", "macos", arch, *Version::parse("1.0.0")}, nullptr,
                             CancelToken{});
    REQUIRE(m);
    CHECK(m->url_schemes == std::vector<std::string>{"distmac", "distmac-beta"});

    const stdfs::path patched_plist = extracted / "Contents" / "Info.plist";
    REQUIRE(stdfs::is_regular_file(patched_plist));
    CHECK(extract_info_plist_url_schemes(test::read(patched_plist)) ==
          std::vector<std::string>{"distmac", "distmac-beta"});
    auto lint = process::run({"/usr/bin/plutil", {"-lint", patched_plist.string()}, {}, {}, false});
    REQUIRE(lint);
    CHECK(*lint == 0);

    // Install into isolated root (no ~/Applications touch) and verify C ABI InstallInfo.url_schemes.
    const stdfs::path install_root = tmp / "installed";
    core::InstallOptions io;
    io.package = pkg;
    io.root_metadata = test::read(project / "keys" / "root.json");
    io.install_root = install_root;
    io.launcher_binary = bin_dir() / "distributor-launcher";
    io.updater_binary = bin_dir() / "distributor-updater";
    io.desktop_integration = false;
    auto installed = core::install(io, CancelToken{});
    REQUIRE(installed);
    {
        sdk::Options opts;
        opts.install_root = fs::to_utf8(install_root);
        auto [updater, err] = sdk::Updater::open(opts);
        REQUIRE_FALSE(err);
        auto [info, ierr] = updater->info();
        REQUIRE_FALSE(ierr);
        CHECK(info.url_schemes == std::vector<std::string>{"distmac", "distmac-beta"});
    }
}
#endif

#if defined(_WIN32)
TEST_CASE("url schemes windows e2e: HKCU registry protocol, ownership-safe upgrade & uninstall, C ABI InstallInfo",
          "[url_schemes][windows][e2e]") {
    TempDir tmp;
    const std::string pid_tag = std::to_string(process::current_pid());
    const std::string app_id = "com.example.disturltest." + pid_tag;
    const std::string scheme1 = "disttest-" + pid_tag;
    const std::string scheme2 = "disttest2-" + pid_tag;
    const std::string scheme3 = "disttest3-" + pid_tag;
    const std::string foreign_scheme = "distforeign-" + pid_tag;

    // Guaranteed cleanup even if an assertion fails mid-test.
    struct RegistryGuard {
        std::string app_id;
        std::vector<std::string> schemes;
        ~RegistryGuard() {
            (void)core::integration::unregister_application(app_id, schemes);
            for (const auto& s : schemes) {
                const std::wstring k = L"Software\\Classes\\" + fs::from_utf8(s).wstring();
                ::RegDeleteTreeW(HKEY_CURRENT_USER, k.c_str());
            }
        }
    } guard{app_id, {scheme1, scheme2, scheme3, foreign_scheme}};

    // Seed a foreign app's scheme to prove Distributor NEVER deletes another app's handler.
    {
        const std::wstring fkey = L"Software\\Classes\\" + fs::from_utf8(foreign_scheme).wstring();
        HKEY k = nullptr;
        REQUIRE(::RegCreateKeyExW(HKEY_CURRENT_USER, fkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) ==
                ERROR_SUCCESS);
        const std::wstring owner = L"com.other.vendor.app";
        ::RegSetValueExW(k, L"DistributorAppId", 0, REG_SZ, reinterpret_cast<const BYTE*>(owner.c_str()),
                         static_cast<DWORD>((owner.size() + 1) * sizeof(wchar_t)));
        ::RegCloseKey(k);
    }

    auto keys = test::make_keys(app_id);
    const std::string arch(platform::current_arch());
    test::write(tmp / "v1" / "demo.exe", "MZ-v1", true);
    test::write(tmp / "v2" / "demo.exe", "MZ-v2", true);

    auto pack = [&](const stdfs::path& src, std::string_view ver, std::vector<std::string> schemes) {
        PackOptions po;
        po.input_dir = src;
        po.output_file = tmp / std::format("pkg-{}.distpkg", ver);
        po.app_id = app_id;
        po.app_name = "DistUrlTest " + pid_tag;
        po.version = *Version::parse(ver);
        po.os = "windows";
        po.arch = arch;
        po.entry = "demo.exe";
        po.url_schemes = std::move(schemes);
        po.zstd.level = 1;
        auto r = create_package(po, keys.release, CancelToken{});
        REQUIRE(r);
        return r->file;
    };

    const stdfs::path pkg1 = pack(tmp / "v1", "1.0.0", {scheme1, scheme2});
    const stdfs::path pkg2 = pack(tmp / "v2", "1.1.0", {scheme1, scheme3});
    const stdfs::path install_root = tmp / "installed";

    // Install v1.0.0 with desktop integration -> registers scheme1 & scheme2 in HKCU\Software\Classes.
    core::InstallOptions io;
    io.package = pkg1;
    io.root_metadata = keys.root_envelope;
    io.install_root = install_root;
    io.launcher_binary = bin_dir() / "distributor-launcher.exe";
    io.updater_binary = bin_dir() / "distributor-updater.exe";
    io.desktop_integration = true;
    auto inst1 = core::install(io, CancelToken{});
    REQUIRE(inst1);

    const std::wstring s1_key = L"Software\\Classes\\" + fs::from_utf8(scheme1).wstring();
    const std::wstring s2_key = L"Software\\Classes\\" + fs::from_utf8(scheme2).wstring();
    const std::wstring s3_key = L"Software\\Classes\\" + fs::from_utf8(scheme3).wstring();
    const std::wstring f_key = L"Software\\Classes\\" + fs::from_utf8(foreign_scheme).wstring();

    REQUIRE(reg_key_exists(s1_key));
    REQUIRE(reg_key_exists(s2_key));
    CHECK(reg_read_sz(s1_key, L"URL Protocol") == std::wstring(L""));
    CHECK(reg_read_sz(s1_key, L"DistributorAppId") == fs::from_utf8(app_id).wstring());
    const auto cmd1 = reg_read_sz(s1_key + L"\\shell\\open\\command", nullptr);
    REQUIRE(cmd1);
    CHECK(cmd1->find(L"demo.exe\" \"%1\"") != std::wstring::npos);

    // C ABI & C++ SDK InstallInfo expose url_schemes.
    {
        sdk::Options opts;
        opts.install_root = fs::to_utf8(install_root);
        auto [updater, err] = sdk::Updater::open(opts);
        REQUIRE_FALSE(err);
        auto [info, ierr] = updater->info();
        REQUIRE_FALSE(ierr);
        CHECK(info.url_schemes == std::vector<std::string>{scheme1, scheme2});
    }

    // Upgrade to v1.1.0 ([scheme1, scheme3]) -> removes scheme2, adds scheme3, preserves foreign_scheme.
    io.package = pkg2;
    auto inst2 = core::install(io, CancelToken{});
    REQUIRE(inst2);
    CHECK(reg_key_exists(s1_key));
    CHECK_FALSE(reg_key_exists(s2_key));
    CHECK(reg_key_exists(s3_key));
    CHECK(reg_key_exists(f_key));

    // Explicit unregister with foreign_scheme passed must NEVER delete foreign_scheme.
    REQUIRE(core::integration::unregister_application(app_id, {scheme1, scheme3, foreign_scheme}));
    CHECK_FALSE(reg_key_exists(s1_key));
    CHECK_FALSE(reg_key_exists(s3_key));
    CHECK(reg_key_exists(f_key));
}
#endif
