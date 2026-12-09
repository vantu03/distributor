// SPDX-License-Identifier: MIT
// distributor: native build, packaging, release and installation CLI.
#include "../common/Args.hpp"
#include "Config.hpp"
#include "core/Install.hpp"
#include "core/State.hpp"
#include "foundation/Crypto.hpp"
#include "foundation/Fs.hpp"
#include "foundation/Http.hpp"
#include "foundation/Process.hpp"
#include "foundation/Runtime.hpp"
#include "package/Bundle.hpp"
#include "package/Delta.hpp"
#include "package/LinuxPackages.hpp"
#include "package/Metadata.hpp"
#include "package/Package.hpp"

#include <nlohmann/json.hpp>

#include <cstdio>
#include <format>
#include <functional>
#include <iostream>
#include <thread>

using namespace distributor;
namespace stdfs = std::filesystem;
using nlohmann::json;

namespace {

// Exit codes (docs/cli.md).
enum Exit : int {
    exit_ok = 0,
    exit_failure = 1,
    exit_usage = 2,
    exit_busy = 3,
    exit_verification = 4,
    exit_not_found = 5,
    exit_unsupported = 6,
    exit_cancelled = 130,
};

int exit_for(const Error& e) {
    switch (e.code) {
        case Errc::invalid_argument: return exit_usage;
        case Errc::busy: return exit_busy;
        case Errc::hash_mismatch:
        case Errc::signature_invalid:
        case Errc::untrusted:
        case Errc::expired:
        case Errc::rollback_detected:
        case Errc::corrupt:
        case Errc::unsafe_path: return exit_verification;
        case Errc::not_found:
        case Errc::not_installed: return exit_not_found;
        case Errc::unsupported: return exit_unsupported;
        case Errc::cancelled: return exit_cancelled;
        default: return exit_failure;
    }
}

struct Context {
    const tools::Args& args;
    bool json_output = false;
    bool verbose = false;
    bool quiet = false;
    bool dry_run = false;
    std::string command;
    json result = json::object();
    json artifacts = json::array();
    std::shared_ptr<Logger> logger{};

    void info(std::string_view m) const {
        if (!quiet && !json_output) std::fprintf(stdout, "%.*s\n", static_cast<int>(m.size()), m.data());
    }
    void detail(std::string_view m) const {
        if (verbose && !json_output) std::fprintf(stdout, "  %.*s\n", static_cast<int>(m.size()), m.data());
    }
    void warn(std::string_view m) const {
        std::fprintf(stderr, "warning: %.*s\n", static_cast<int>(m.size()), m.data());
    }
    ProgressFn progress(std::string label) const {
        if (quiet || json_output) return nullptr;
        auto last = std::make_shared<int>(-1);
        return [label = std::move(label), last](std::uint64_t done, std::uint64_t total) {
            if (total == 0) return;
            const int pct = static_cast<int>(done * 100 / total);
            if (pct != *last && (pct % 5 == 0 || pct == 100)) {
                *last = pct;
                std::fprintf(stdout, "\r  %s %3d%%%s", label.c_str(), pct, pct == 100 ? "\n" : "");
                std::fflush(stdout);
            }
        };
    }
};

using Command = std::function<Result<>(Context&)>;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

std::optional<stdfs::path> find_in_path(std::string_view name) {
    const auto path = platform::env("PATH");
    if (!path) return std::nullopt;
#if defined(_WIN32)
    constexpr char sep = ';';
    const std::vector<std::string> exts = {".exe", ".bat", ".cmd", ""};
#else
    constexpr char sep = ':';
    const std::vector<std::string> exts = {""};
#endif
    std::size_t start = 0;
    while (start <= path->size()) {
        const auto end = path->find(sep, start);
        const std::string dir = path->substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!dir.empty()) {
            for (const auto& ext : exts) {
                const stdfs::path candidate = fs::from_utf8(dir) / fs::from_utf8(std::string(name) + ext);
                std::error_code ec;
                if (stdfs::is_regular_file(candidate, ec)) return candidate;
            }
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return std::nullopt;
}

Result<cli::Config> config_for(const Context& c) {
    const stdfs::path file = fs::from_utf8(c.args.value("config").value_or("distributor.yaml"));
    std::error_code ec;
    if (!stdfs::exists(file, ec)) {
        return fail(Errc::not_found, fs::to_utf8(file) + " not found (run `distributor init` or pass --config)");
    }
    DIST_ASSIGN(cli::Config cfg, cli::load_config(file));
    if (auto v = c.args.value("version")) cfg.version = *v;
    if (auto ch = c.args.value("channel")) cfg.channel = *ch;
    DIST_TRY(cli::validate_config(cfg));
    return cfg;
}

stdfs::path project_path(const cli::Config& cfg, std::string_view p) {
    const stdfs::path path = fs::from_utf8(p);
    return path.is_absolute() ? path : cfg.project_dir / path;
}

// Native stubs (launcher/updater) for the host platform. Search order:
// --stubs DIR, next to the CLI, <prefix>/lib/distributor/stubs/<os>-<arch>.
Result<stdfs::path> find_stub(const Context& c, std::string_view base) {
    const std::string name = core::executable_name(base);
    std::vector<stdfs::path> dirs;
    if (auto s = c.args.value("stubs")) dirs.push_back(fs::from_utf8(*s));
    if (auto exe = process::current_executable()) {
        dirs.push_back(exe->parent_path());
        dirs.push_back(exe->parent_path().parent_path() / "lib" / "distributor" / "stubs" /
                       std::format("{}-{}", platform::current_os(), platform::current_arch()));
    }
    for (const auto& d : dirs) {
        std::error_code ec;
        if (stdfs::is_regular_file(d / name, ec)) return d / name;
    }
    return fail(Errc::not_found, "cannot find the native " + name + " stub (pass --stubs DIR)");
}

Result<crypto::SecretKey> load_key(const stdfs::path& path, std::string_view role) {
    auto key = package::read_secret_key(path);
    if (!key) return rethrow(key.error(), std::format("{} key {}", role, fs::to_utf8(path)));
    return std::move(key->key);
}

Result<package::Root> load_root_metadata(const stdfs::path& path, std::string& text) {
    DIST_ASSIGN(text, fs::read_file(path, 1u << 20));
    return package::verify_initial_root(text);
}

std::string artifact_base(const cli::Config& cfg, std::string_view os, std::string_view arch) {
    return std::format("{}-{}-{}-{}", cfg.app_id, cfg.version, os, arch);
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------

Result<> cmd_init(Context& c) {
    const stdfs::path file = fs::from_utf8(c.args.value("config").value_or("distributor.yaml"));
    std::error_code ec;
    if (stdfs::exists(file, ec) && !c.args.flag("force")) {
        return fail(Errc::already_exists, fs::to_utf8(file) + " already exists (use --force to overwrite)");
    }
    const std::string id = c.args.value("app-id").value_or("com.example.app");
    if (!package::is_valid_app_id(id)) return fail(Errc::invalid_argument, "invalid --app-id");
    const std::string name = c.args.value("name").value_or(id.substr(id.rfind('.') + 1));
    if (!c.dry_run) DIST_TRY(fs::write_file_atomic(file, cli::config_template(id, name)));
    c.info("created " + fs::to_utf8(file));
    c.info("next: distributor keygen && distributor package");
    c.result["config"] = fs::to_utf8(file);
    return {};
}

Result<> cmd_doctor(Context& c) {
    json checks = json::array();
    auto check = [&](std::string name, bool ok, std::string detail) {
        c.info(std::format("[{}] {}: {}", ok ? " ok " : "warn", name, detail));
        checks.push_back({{"name", name}, {"ok", ok}, {"detail", detail}});
    };
    check("platform", platform::is_supported_os(platform::current_os()) && platform::is_supported_arch(platform::current_arch()),
          std::format("{}/{}", platform::current_os(), platform::current_arch()));
    check("https transport", net::https_supported(),
          net::https_supported() ? "available" : "not implemented on this platform yet");
    for (const char* stub : {"distributor-launcher", "distributor-updater"}) {
        auto p = find_stub(c, stub);
        check(stub, p.has_value(), p ? fs::to_utf8(*p) : p.error().message);
    }
    auto cfg = config_for(c);
    check("configuration", cfg.has_value(), cfg ? fs::to_utf8(cfg->file) : cfg.error().message);
    if (cfg) {
        for (const auto& [label, path] : {std::pair{"release key", cfg->release_key}, std::pair{"root metadata", cfg->root_metadata}}) {
            std::error_code ec;
            const bool exists = stdfs::exists(project_path(*cfg, path), ec);
            check(label, exists, exists ? path : path + " missing (run `distributor keygen`)");
        }
        if (cfg->build_provider == "flutter" || cfg->build_provider == "cmake") {
            auto tool = find_in_path(cfg->build_provider);
            check(cfg->build_provider + " (build provider)", tool.has_value(),
                  tool ? fs::to_utf8(*tool) : "not found in PATH (only needed for `distributor build`)");
        }
    }
    c.result["checks"] = checks;
    return {};
}

Result<> cmd_keygen(Context& c) {
    auto cfg = config_for(c);
    const std::string app_id = c.args.value("app-id").value_or(cfg ? cfg->app_id : "");
    if (!package::is_valid_app_id(app_id)) return fail(Errc::invalid_argument, "keygen needs --app-id or a distributor.yaml");
    const stdfs::path dir = fs::from_utf8(c.args.value("dir").value_or(cfg ? fs::to_utf8(project_path(*cfg, "keys")) : "keys"));
    const stdfs::path root_key = dir / "root.key";
    const stdfs::path release_key = dir / "release.key";
    const stdfs::path root_meta = dir / "root.json";
    std::error_code ec;
    for (const auto& p : {root_key, release_key, root_meta}) {
        if (stdfs::exists(p, ec)) return fail(Errc::already_exists, fs::to_utf8(p) + " already exists; refusing to replace keys");
    }
    if (c.dry_run) {
        c.info("would create " + fs::to_utf8(dir));
        return {};
    }
    DIST_TRY(fs::create_directories(dir));
    (void)fs::set_permissions(dir, 0700);
    DIST_ASSIGN(auto root, crypto::SecretKey::generate());
    DIST_ASSIGN(auto release, crypto::SecretKey::generate());
    DIST_TRY(package::write_secret_key(root_key, {"root", std::move(root)}));
    DIST_TRY(package::write_secret_key(release_key, {"release", std::move(release)}));
    DIST_ASSIGN(const auto root_loaded, package::read_secret_key(root_key));
    DIST_ASSIGN(const auto release_loaded, package::read_secret_key(release_key));
    DIST_TRY(package::write_public_key(dir / "root.pub", root_loaded.key.public_key(), "root"));
    DIST_TRY(package::write_public_key(dir / "release.pub", release_loaded.key.public_key(), "release"));

    package::Root meta;
    meta.version = 1;
    meta.app_id = app_id;
    const int days = cfg ? cfg->root_expiry_days : 365;
    meta.expires = platform::unix_now() + static_cast<std::int64_t>(days) * 86400;
    const auto rid = crypto::key_id(root_loaded.key.public_key());
    const auto lid = crypto::key_id(release_loaded.key.public_key());
    meta.keys = {{rid, root_loaded.key.public_key()}, {lid, release_loaded.key.public_key()}};
    meta.root = {{rid}, 1};
    meta.release = {{lid}, 1};
    const std::string payload = package::serialize_root(meta);
    DIST_TRY(fs::write_file_atomic(root_meta, package::sign_envelope(package::payload_type_root, payload, {&root_loaded.key})));
    c.info("created signing keys in " + fs::to_utf8(dir));
    c.info("  root.key     offline root key: store it securely (it authorises key rotation)");
    c.info("  release.key  signs packages and release metadata");
    c.info("  root.json    trusted root metadata shipped inside installers");
    c.warn("never commit *.key files; add the keys directory to .gitignore");
    c.result["keys"] = {{"root", rid}, {"release", lid}};
    return {};
}

Result<> cmd_build(Context& c) {
    DIST_ASSIGN(const cli::Config cfg, config_for(c));
    process::SpawnOptions o;
    o.working_directory = cfg.project_dir;
    if (cfg.build_provider == "prebuilt") {
        c.info("build provider is 'prebuilt': nothing to build");
        return {};
    }
    if (cfg.build_provider == "flutter") {
        auto flutter = find_in_path("flutter");
        if (!flutter) return fail(Errc::not_found, "flutter not found in PATH");
        o.executable = *flutter;
        o.args = {"build", std::string(platform::current_os()), "--" + cfg.build_mode};
    } else if (cfg.build_provider == "cmake") {
        auto cmake = find_in_path("cmake");
        if (!cmake) return fail(Errc::not_found, "cmake not found in PATH");
        o.executable = *cmake;
        o.args = {"--build", cfg.build_dir, "--config", cfg.build_mode == "debug" ? "Debug" : "Release"};
    } else {
        stdfs::path exe = fs::from_utf8(cfg.build_command.front());
        if (!exe.has_parent_path()) {
            auto found = find_in_path(cfg.build_command.front());
            if (!found) return fail(Errc::not_found, cfg.build_command.front() + " not found in PATH");
            exe = *found;
        }
        o.executable = exe;
        o.args.assign(cfg.build_command.begin() + 1, cfg.build_command.end());
    }
    std::string line = fs::to_utf8(o.executable);
    for (const auto& a : o.args) line += " " + a;
    c.info("running: " + line);
    if (c.dry_run) return {};
    DIST_ASSIGN(const int code, process::run(o));
    if (code != 0) return fail(Errc::state, std::format("build command failed with exit code {}", code));
    c.result["command"] = line;
    return {};
}

Result<stdfs::path> resolve_input(const Context& c, const cli::Config& cfg) {
    if (auto in = c.args.value("input")) return fs::from_utf8(*in);
    const auto os = std::string(platform::current_os());
    if (auto t = cfg.targets.find(os); t != cfg.targets.end() && !t->second.input.empty()) {
        return project_path(cfg, t->second.input);
    }
    if (!cfg.build_output.empty()) return project_path(cfg, cfg.build_output);
    if (cfg.build_provider == "flutter" && os == "linux") {
        return cfg.project_dir / "build" / "linux" / (platform::current_arch() == "arm64" ? "arm64" : "x64") /
               cfg.build_mode / "bundle";
    }
    return fail(Errc::invalid_argument, "no input directory: pass --input or set build.output");
}

Result<> cmd_package(Context& c) {
    DIST_ASSIGN(const cli::Config cfg, config_for(c));
    if (cfg.version.empty()) return fail(Errc::invalid_argument, "app.version (or --version) is required");
    DIST_ASSIGN(const Version version, Version::parse(cfg.version));
    const std::string os(platform::current_os());
    const std::string arch = c.args.value("arch").value_or(std::string(platform::current_arch()));
    if (auto target = c.args.value("target"); target && *target != os) {
        return fail(Errc::unsupported, std::format("packaging for {} on {} is not supported yet; run the CLI on the target OS", *target, os));
    }
    DIST_ASSIGN(const stdfs::path input, resolve_input(c, cfg));
    std::string entry = cfg.entry;
    std::vector<std::string> formats = {"distpkg", "setup", "tar.zst"};
    if (auto t = cfg.targets.find(os); t != cfg.targets.end()) {
        if (!t->second.formats.empty()) formats = t->second.formats;
        if (!t->second.entry.empty()) entry = t->second.entry;
    }
    if (auto f = c.args.values("format"); !f.empty()) formats = f;
#if defined(_WIN32)
    if (!entry.ends_with(".exe")) entry += ".exe";
#endif
    if (entry.empty()) return fail(Errc::invalid_argument, "app.entry (main executable) is required");
    std::error_code ec;
    if (!stdfs::is_regular_file(input / fs::from_utf8(entry), ec)) {
        return fail(Errc::not_found, std::format("entry executable {} not found in {} (did the build run?)", entry, fs::to_utf8(input)));
    }
    const stdfs::path out_dir = project_path(cfg, c.args.value("out").value_or(cfg.output_dir)) / version.to_string();
    const std::string base = artifact_base(cfg, os, arch);
    c.info(std::format("packaging {} {} for {}/{} from {}", cfg.app_id, version.to_string(), os, arch, fs::to_utf8(input)));
    if (c.dry_run) {
        for (const auto& f : formats) c.info("  would create " + f);
        return {};
    }
    DIST_TRY(fs::create_directories(out_dir));
    DIST_ASSIGN(const crypto::SecretKey release_key, load_key(project_path(cfg, cfg.release_key), "release"));
    std::string root_text;
    DIST_ASSIGN(const package::Root root, load_root_metadata(project_path(cfg, cfg.root_metadata), root_text));
    if (root.app_id != cfg.app_id) return fail(Errc::untrusted, "root metadata belongs to " + root.app_id);
    const auto rk = crypto::key_id(release_key.public_key());
    if (std::ranges::find(root.release.key_ids, rk) == root.release.key_ids.end()) {
        return fail(Errc::untrusted, "the release key is not authorised by the root metadata");
    }
    const std::int64_t mtime = [] {
        if (auto e = platform::env("SOURCE_DATE_EPOCH")) {
            try { return static_cast<std::int64_t>(std::stoll(*e)); } catch (...) {}
        }
        return platform::unix_now();
    }();
    package::ZstdOptions zstd;
    zstd.level = cfg.zstd_level;
    zstd.threads = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));

    const auto add_artifact = [&](std::string kind, const package::PackResult& r) {
        c.info(std::format("  {:8} {} ({} bytes)", kind, fs::to_utf8(r.file.filename()), r.size));
        c.artifacts.push_back({{"kind", kind}, {"path", fs::to_utf8(r.file)}, {"size", r.size}, {"sha256", r.sha256}});
    };

    const stdfs::path pkg_file = out_dir / fs::from_utf8(base + "-full.distpkg");
    package::PackOptions po;
    po.input_dir = input;
    po.output_file = pkg_file;
    po.app_id = cfg.app_id;
    po.app_name = cfg.app_name;
    po.version = version;
    po.os = os;
    po.arch = arch;
    po.entry = entry;
    po.zstd = zstd;
    po.mtime = mtime;
    po.progress = c.progress("compressing");
    DIST_ASSIGN(const package::PackResult pkg, package::create_package(po, release_key, CancelToken{}));
    add_artifact("distpkg", pkg);

    // Read back through the consumer path: proves the signature chain works.
    DIST_TRY(package::read_manifest(pkg_file, root));

    if (std::ranges::find(formats, std::string("tar.zst")) != formats.end()) {
        const std::string top = (cfg.app_name.empty() ? cfg.app_id : cfg.app_name) + "-" + version.to_string();
        std::string top_safe;
        for (const char ch : top) top_safe += (ch == ' ' || ch == '/' || ch == '\\') ? '-' : ch;
        DIST_ASSIGN(auto r, package::create_portable_archive(input, out_dir / fs::from_utf8(base + "-portable.tar.zst"),
                                                             top_safe, os, zstd, mtime, CancelToken{}));
        add_artifact("tar.zst", r);
    }
    if (std::ranges::find(formats, std::string("setup")) != formats.end()) {
        DIST_ASSIGN(const stdfs::path updater, find_stub(c, "distributor-updater"));
        DIST_ASSIGN(const stdfs::path launcher, find_stub(c, "distributor-launcher"));
        const stdfs::path work = out_dir / ".setup-work";
        (void)fs::remove_all(work);
        DIST_TRY(fs::create_directories(work));
        json setup = {{"app_id", cfg.app_id},
                      {"name", cfg.app_name.empty() ? cfg.app_id : cfg.app_name},
                      {"version", version.to_string()},
                      {"publisher", cfg.publisher},
                      {"channel", cfg.channel},
                      {"source_url", cfg.repository_url},
                      {"icon", cfg.icon},
                      {"launcher", fs::to_utf8(fs::from_utf8(entry).stem())}};
        DIST_TRY(fs::write_file_atomic(work / "setup.json", setup.dump(2)));
        DIST_TRY(fs::write_file_atomic(work / "root.json", root_text));
        const std::string setup_name = base + (os == "windows" ? "-setup.exe" : "-setup");
        const std::vector<package::BundleFile> payload = {
            {"setup.json", work / "setup.json", false},
            {"root.json", work / "root.json", false},
            {"app.distpkg", pkg_file, false},
            {core::executable_name("distributor-launcher"), launcher, true}};
        DIST_ASSIGN(const auto loc, package::create_bundle(updater, payload, out_dir / fs::from_utf8(setup_name)));
        (void)fs::remove_all(work);
        package::PackResult r;
        r.file = out_dir / fs::from_utf8(setup_name);
        DIST_ASSIGN(const auto digest, crypto::sha256_file(r.file));
        r.sha256 = crypto::hex(digest);
        r.size = loc.payload_offset + loc.payload_size + package::bundle_footer_size;
        add_artifact("setup", r);
        if (os == "windows" || os == "macos") {
            c.warn("sign the installer with your platform code-signing identity before distribution");
        }
    }
    if (os == "linux") {
        package::LinuxPackageOptions lo;
        lo.input_dir = input;
        lo.app_id = cfg.app_id;
        lo.app_name = cfg.app_name;
        lo.summary = cfg.app_name.empty() ? cfg.app_id : cfg.app_name;
        lo.maintainer = cfg.publisher;
        lo.version = version;
        lo.arch = arch;
        lo.entry = entry;
        lo.icon = cfg.icon;
        lo.zstd = zstd;
        lo.mtime = mtime;
        auto has_fmt = [&](std::string_view name) {
            return std::ranges::find(formats, std::string(name)) != formats.end();
        };
        auto add_linux_art = [&](std::string kind, const package::LinuxPackageResult& lr) {
            c.info(std::format("  {:8} {} ({} bytes)", kind, fs::to_utf8(lr.file.filename()), lr.size));
            c.artifacts.push_back({{"kind", kind}, {"path", fs::to_utf8(lr.file)}, {"size", lr.size}, {"sha256", lr.sha256}});
        };
        if (has_fmt("deb")) {
            lo.output_file = out_dir / fs::from_utf8(base + ".deb");
            DIST_ASSIGN(const auto r, package::create_deb(lo, CancelToken{}));
            add_linux_art("deb", r);
        }
        if (has_fmt("rpm")) {
            lo.output_file = out_dir / fs::from_utf8(base + ".rpm");
            DIST_ASSIGN(const auto r, package::create_rpm(lo, CancelToken{}));
            add_linux_art("rpm", r);
        }
        if (has_fmt("sqfs")) {
            DIST_ASSIGN(const auto r, package::create_squashfs({input, out_dir / fs::from_utf8(base + ".sqfs"),
                                                                cfg.zstd_level, mtime},
                                                               CancelToken{}));
            add_linux_art("sqfs", r);
        }
        if (has_fmt("appimage")) {
            const auto rt = c.args.value("appimage-runtime");
            if (!rt) {
                return fail(Errc::invalid_argument,
                            "appimage format requires --appimage-runtime PATH (external type2-runtime ELF binary)");
            }
            lo.output_file = out_dir / fs::from_utf8(base + ".AppImage");
            DIST_ASSIGN(const auto r, package::create_appimage({lo, fs::from_utf8(*rt)}, CancelToken{}));
            add_linux_art("appimage", r);
        }
    }
    c.result["output_dir"] = fs::to_utf8(out_dir);
    c.result["version"] = version.to_string();
    return {};
}

// Loads (and verifies) the existing channel metadata of a local repository.
Result<package::ReleaseIndex> load_channel(const stdfs::path& repo, const package::Root& root, const cli::Config& cfg) {
    const stdfs::path file = repo / fs::from_utf8("release." + cfg.channel + ".json");
    std::error_code ec;
    if (!stdfs::exists(file, ec)) {
        package::ReleaseIndex idx;
        idx.version = 0;
        idx.app_id = cfg.app_id;
        idx.channel = cfg.channel;
        return idx;
    }
    DIST_ASSIGN(const std::string text, fs::read_file(file, 16u << 20));
    // Expiry is not enforced when extending our own metadata.
    package::ReleaseIndexExpectations expect{cfg.app_id, cfg.channel, std::numeric_limits<std::int64_t>::min(), 0};
    auto idx = package::verify_release_index(root, text, expect);
    if (!idx) return rethrow(idx.error(), "existing " + fs::to_utf8(file) + " failed verification; refusing to extend it");
    return idx;
}

Result<> cmd_release(Context& c) {
    DIST_ASSIGN(const cli::Config cfg, config_for(c));
    if (cfg.version.empty()) return fail(Errc::invalid_argument, "app.version (or --version) is required");
    DIST_ASSIGN(const Version version, Version::parse(cfg.version));
    const stdfs::path repo = project_path(cfg, c.args.value("repo").value_or(cfg.repository_dir));
    const stdfs::path out_dir = project_path(cfg, c.args.value("out").value_or(cfg.output_dir)) / version.to_string();
    std::string root_text;
    DIST_ASSIGN(const package::Root root, load_root_metadata(project_path(cfg, cfg.root_metadata), root_text));
    DIST_ASSIGN(const crypto::SecretKey release_key, load_key(project_path(cfg, cfg.release_key), "release"));

    std::vector<stdfs::path> packages;
    std::vector<stdfs::path> deltas;
    for (const auto& p : c.args.values("package")) packages.push_back(fs::from_utf8(p));
    for (const auto& d : c.args.values("delta")) deltas.push_back(fs::from_utf8(d));
    if (packages.empty()) {
        std::error_code ec;
        for (auto it = stdfs::directory_iterator(out_dir, ec); !ec && it != stdfs::directory_iterator(); it.increment(ec)) {
            if (it->path().extension() == package::package_extension) packages.push_back(it->path());
            else if (deltas.empty() && it->path().extension() == package::delta_extension) deltas.push_back(it->path());
        }
    }
    if (packages.empty()) return fail(Errc::not_found, "no .distpkg found in " + fs::to_utf8(out_dir) + " (run `distributor package`)");

    DIST_ASSIGN(package::ReleaseIndex idx, load_channel(repo, root, cfg));
    package::Release rel;
    rel.version = version;
    rel.published = platform::unix_now();
    rel.mandatory = c.args.flag("mandatory");
    if (auto notes = c.args.value("notes")) rel.notes = *notes;
    if (auto nf = c.args.value("notes-file")) {
        DIST_ASSIGN(rel.notes, fs::read_file(fs::from_utf8(*nf), 1u << 20));
    }
    if (auto min = c.args.value("min-app-version")) rel.min_app_version = *min;

    std::vector<std::pair<stdfs::path, stdfs::path>> copies;
    for (const auto& p : packages) {
        DIST_ASSIGN(const package::Manifest m, package::read_manifest(p, root));
        if (m.app_id != cfg.app_id || m.version != version) {
            return fail(Errc::invalid_argument, fs::to_utf8(p) + " is not " + cfg.app_id + " " + version.to_string());
        }
        DIST_ASSIGN(const auto digest, crypto::sha256_file(p));
        std::error_code ec;
        const auto size = stdfs::file_size(p, ec);
        const std::string rel_url = "packages/" + fs::to_utf8(p.filename());
        rel.artifacts.push_back({m.os, m.arch, package::ArtifactKind::full, "", rel_url, size, crypto::hex(digest)});
        copies.emplace_back(p, repo / "packages" / p.filename());
    }
    for (const auto& d : deltas) {
        DIST_ASSIGN(const package::DeltaManifest dm, package::read_delta_manifest(d, root));
        if (dm.app_id != cfg.app_id || dm.to_version != version) {
            return fail(Errc::invalid_argument, fs::to_utf8(d) + " does not target " + cfg.app_id + " " + version.to_string());
        }
        DIST_ASSIGN(const auto digest, crypto::sha256_file(d));
        std::error_code ec;
        const auto size = stdfs::file_size(d, ec);
        const std::string rel_url = "packages/" + fs::to_utf8(d.filename());
        rel.artifacts.push_back({dm.os, dm.arch, package::ArtifactKind::delta, dm.from_version.to_string(), rel_url, size,
                                 crypto::hex(digest)});
        copies.emplace_back(d, repo / "packages" / d.filename());
    }
    const bool replacing = std::ranges::any_of(idx.releases, [&](const package::Release& r) { return r.version == version; });
    if (replacing && !c.args.flag("force")) {
        return fail(Errc::already_exists, version.to_string() + " is already released on " + cfg.channel + " (use --force to replace)");
    }
    std::erase_if(idx.releases, [&](const package::Release& r) { return r.version == version; });
    idx.releases.push_back(rel);
    std::ranges::sort(idx.releases, [](const auto& a, const auto& b) { return a.version > b.version; });
    idx.version += 1;
    idx.published = platform::unix_now();
    idx.expires = idx.published + static_cast<std::int64_t>(cfg.metadata_expiry_days) * 86400;
    idx.app_id = cfg.app_id;
    idx.channel = cfg.channel;

    c.info(std::format("releasing {} {} on channel '{}' (metadata version {})", cfg.app_id, version.to_string(), cfg.channel, idx.version));
    if (c.dry_run) return {};
    DIST_TRY(fs::create_directories(repo / "packages"));
    DIST_TRY(fs::create_directories(repo / "root"));
    // 1. Artifacts first, verified after the copy.
    for (const auto& [from, to] : copies) {
        DIST_TRY(fs::copy_file(from, to, false));
        DIST_ASSIGN(const auto digest, crypto::sha256_file(to));
        const auto& art = *std::ranges::find_if(rel.artifacts, [&](const auto& a) { return a.url == "packages/" + fs::to_utf8(to.filename()); });
        if (crypto::hex(digest) != art.sha256) return fail(Errc::hash_mismatch, "copy of " + fs::to_utf8(to) + " is corrupt");
        c.detail("published " + fs::to_utf8(to));
    }
    // 2. Trusted root history (clients walk root/<n>.root.json for rotations).
    DIST_TRY(fs::write_file_atomic(repo / "root" / std::format("{}.root.json", root.version), root_text));
    DIST_TRY(fs::write_file_atomic(repo / "root.json", root_text));
    // 3. Channel metadata last: clients never see a release before its files.
    const std::string payload = package::serialize_release_index(idx);
    DIST_TRY(fs::write_file_atomic(repo / fs::from_utf8("release." + cfg.channel + ".json"),
                                   package::sign_envelope(package::payload_type_release, payload, {&release_key})));
    c.info("  repository: " + fs::to_utf8(repo));
    c.result["repository"] = fs::to_utf8(repo);
    c.result["metadata_version"] = idx.version;
    return {};
}

Result<> cmd_publish(Context& c) {
    DIST_ASSIGN(const cli::Config cfg, config_for(c));
    const std::string provider = c.args.value("provider").value_or(cfg.publish_provider);
    if (provider != "local") {
        return fail(Errc::unsupported, "publish provider '" + provider + "' is not implemented yet (available: local)");
    }
    const stdfs::path repo = project_path(cfg, c.args.value("repo").value_or(cfg.repository_dir));
    const std::string dest_text = c.args.value("to").value_or(cfg.publish_path);
    if (dest_text.empty()) return fail(Errc::invalid_argument, "publish destination missing (--to or publish.path)");
    const stdfs::path dest = fs::from_utf8(dest_text);
    std::string root_text;
    DIST_ASSIGN(const package::Root root, load_root_metadata(project_path(cfg, cfg.root_metadata), root_text));
    // Verify the whole local repository before publishing anything.
    std::vector<std::string> channels;
    std::error_code ec;
    for (auto it = stdfs::directory_iterator(repo, ec); !ec && it != stdfs::directory_iterator(); it.increment(ec)) {
        const std::string n = fs::to_utf8(it->path().filename());
        if (n.starts_with("release.") && n.ends_with(".json")) channels.push_back(n);
    }
    if (channels.empty()) return fail(Errc::not_found, "no release metadata in " + fs::to_utf8(repo));
    std::set<std::string> referenced;
    for (const auto& ch : channels) {
        DIST_ASSIGN(const std::string text, fs::read_file(repo / fs::from_utf8(ch), 16u << 20));
        const std::string channel = ch.substr(8, ch.size() - 13);
        DIST_ASSIGN(const auto idx, package::verify_release_index(root, text, {cfg.app_id, channel, platform::unix_now(), 0}));
        for (const auto& r : idx.releases) {
            for (const auto& a : r.artifacts) {
                const stdfs::path local = repo / fs::from_utf8(a.url);
                DIST_ASSIGN(const auto digest, crypto::sha256_file(local));
                if (crypto::hex(digest) != a.sha256) return fail(Errc::hash_mismatch, a.url + " does not match its metadata");
                referenced.insert(a.url);
            }
        }
    }
    c.info(std::format("publishing {} artifacts and {} channel(s) to {}", referenced.size(), channels.size(), fs::to_utf8(dest)));
    if (c.dry_run) return {};
    DIST_TRY(fs::create_directories(dest / "packages"));
    DIST_TRY(fs::create_directories(dest / "root"));
    for (const auto& url : referenced) {
        const stdfs::path to = dest / fs::from_utf8(url);
        if (stdfs::exists(to, ec)) {
            if (auto d = crypto::sha256_file(to); d && *d == *crypto::sha256_file(repo / fs::from_utf8(url))) continue;
        }
        DIST_TRY(fs::copy_file(repo / fs::from_utf8(url), to, false));
    }
    for (auto it = stdfs::directory_iterator(repo / "root", ec); !ec && it != stdfs::directory_iterator(); it.increment(ec)) {
        DIST_TRY(fs::copy_file(it->path(), dest / "root" / it->path().filename(), false));
    }
    DIST_TRY(fs::copy_file(repo / "root.json", dest / "root.json", false));
    for (const auto& ch : channels) DIST_TRY(fs::copy_file(repo / fs::from_utf8(ch), dest / fs::from_utf8(ch), false));
    c.result["destination"] = fs::to_utf8(dest);
    return {};
}

Result<package::Root> root_from_args(const Context& c, std::string& text) {
    if (auto r = c.args.value("root-metadata")) return load_root_metadata(fs::from_utf8(*r), text);
    auto cfg = config_for(c);
    if (!cfg) return fail(Errc::invalid_argument, "pass --root-metadata FILE (trusted root.json)");
    return load_root_metadata(project_path(*cfg, cfg->root_metadata), text);
}

Result<> cmd_inspect(Context& c) {
    if (c.args.positional().empty()) return fail(Errc::invalid_argument, "usage: distributor inspect <package.distpkg>");
    const stdfs::path pkg = fs::from_utf8(c.args.positional().front());
    std::string root_text;
    DIST_ASSIGN(const package::Root root, root_from_args(c, root_text));
    DIST_ASSIGN(const package::Manifest m, package::read_manifest(pkg, root));
    c.info(std::format("{} ({}) {}", m.app_name, m.app_id, m.version.to_string()));
    c.info(std::format("  platform  {}/{}", m.os, m.arch));
    c.info(std::format("  entry     {}", m.entry));
    c.info(std::format("  created   {}", platform::format_rfc3339(m.created)));
    c.info(std::format("  entries   {} ({} bytes)", m.files.size(), m.total_bytes()));
    c.info("  signature valid (release role)");
    for (const auto& f : m.files) c.detail(std::format("{:7} {:>12} {}", f.type == package::tar::EntryType::file ? "file" : f.type == package::tar::EntryType::directory ? "dir" : "symlink", f.size, f.path));
    c.result = json::parse(package::serialize_manifest(m));
    return {};
}

Result<> cmd_verify(Context& c) {
    if (c.args.positional().empty()) return fail(Errc::invalid_argument, "usage: distributor verify <package.distpkg>");
    const stdfs::path pkg = fs::from_utf8(c.args.positional().front());
    std::string root_text;
    DIST_ASSIGN(const package::Root root, root_from_args(c, root_text));
    std::error_code ec;
    const stdfs::path tmp = stdfs::temp_directory_path(ec) / std::format("distributor-verify-{}", process::current_pid());
    (void)fs::remove_all(tmp);
    auto m = package::extract_package(pkg, tmp, root, {}, c.progress("verifying"), CancelToken{});
    (void)fs::remove_all(tmp);
    if (!m) return std::unexpected(m.error());
    c.info(std::format("OK: {} {} {}/{} - signature and all {} entries verified", m->app_id, m->version.to_string(), m->os,
                       m->arch, m->files.size()));
    c.result = {{"app_id", m->app_id}, {"version", m->version.to_string()}, {"verified", true}};
    return {};
}

Result<core::Layout> layout_from_args(const Context& c) {
    if (auto r = c.args.value("install-root")) return core::Layout{fs::from_utf8(*r)};
    std::string app_id;
    if (auto id = c.args.value("app-id")) {
        app_id = *id;
    } else if (auto cfg = config_for(c)) {
        app_id = cfg->app_id;
    } else {
        return fail(Errc::invalid_argument, "pass --app-id or --install-root");
    }
    DIST_ASSIGN(const auto root, core::default_install_root(app_id));
    return core::Layout{root};
}

Result<> cmd_install(Context& c) {
    if (c.args.positional().empty()) return fail(Errc::invalid_argument, "usage: distributor install <setup|package.distpkg>");
    const stdfs::path input = fs::from_utf8(c.args.positional().front());
    DIST_ASSIGN(const auto bundle, package::find_bundle(input));
    if (bundle) {
        process::SpawnOptions o;
        o.executable = stdfs::absolute(input);
        if (auto r = c.args.value("install-root")) o.args = {"--root", *r};
        if (c.quiet) o.args.emplace_back("--quiet");
        if (c.args.flag("no-desktop")) o.args.emplace_back("--no-desktop");
        if (c.dry_run) return {};
        DIST_ASSIGN(const int code, process::run(o));
        if (code != 0) return fail(Errc::state, std::format("installer exited with code {}", code));
        return {};
    }
    std::string root_text;
    DIST_ASSIGN(const package::Root root, root_from_args(c, root_text));
    (void)root;
    core::InstallOptions o;
    o.package = input;
    o.root_metadata = root_text;
    if (auto r = c.args.value("install-root")) o.install_root = fs::from_utf8(*r);
    o.channel = c.args.value("channel").value_or("stable");
    o.source_url = c.args.value("source").value_or("");
    DIST_ASSIGN(o.launcher_binary, find_stub(c, "distributor-launcher"));
    DIST_ASSIGN(o.updater_binary, find_stub(c, "distributor-updater"));
    o.desktop_integration = !c.args.flag("no-desktop");
    o.progress = c.progress("installing");
    o.logger = c.logger;
    if (c.dry_run) return {};
    DIST_ASSIGN(const auto r, core::install(o, CancelToken{}));
    c.info("installed " + r.version + " into " + fs::to_utf8(r.layout.root));
    c.result = {{"root", fs::to_utf8(r.layout.root)}, {"version", r.version}};
    return {};
}

Result<> cmd_uninstall(Context& c) {
    DIST_ASSIGN(const core::Layout layout, layout_from_args(c));
    DIST_ASSIGN(const core::InstallState s, core::load_state(layout));
    c.info("uninstalling " + s.app_id + " " + s.current + " from " + fs::to_utf8(layout.root));
    if (c.dry_run) return {};
    return core::uninstall({layout, !c.args.flag("keep-desktop")});
}

Result<> cmd_rollback(Context& c) {
    DIST_ASSIGN(const core::Layout layout, layout_from_args(c));
    DIST_ASSIGN(auto lock, core::lock_state(layout));
    DIST_ASSIGN(core::InstallState s, core::load_state(layout));
    const std::string from = s.current;
    DIST_ASSIGN(const std::string rolled, core::rollback_to_last_known_good(s, layout));
    (void)rolled;
    if (!c.dry_run) DIST_TRY(core::save_state(layout, s));
    c.info(std::format("rolled back {} from {} to {}", s.app_id, from, s.current));
    c.result = {{"from", from}, {"to", s.current}};
    return {};
}

Result<> cmd_repair(Context& c) {
    DIST_ASSIGN(const core::Layout layout, layout_from_args(c));
    auto verified = core::verify_installation(layout);
    if (verified) {
        c.info("installation is intact");
        c.result["intact"] = true;
        return {};
    }
    c.warn("installation is damaged: " + verified.error().message);
    c.result["intact"] = false;
    const auto pkg = c.args.value("package");
    if (!pkg) return fail(Errc::corrupt, "damaged installation; re-run with --package <distpkg> to repair");
    DIST_ASSIGN(const core::InstallState s, core::load_state(layout));
    DIST_ASSIGN(const std::string root_text, fs::read_file(layout.root_metadata(), 1u << 20));
    core::InstallOptions o;
    o.package = fs::from_utf8(*pkg);
    o.root_metadata = root_text;
    o.install_root = layout.root;
    o.channel = s.channel;
    o.source_url = s.source_url;
    o.launcher_name = s.launcher;
    o.desktop_integration = false;
    o.logger = c.logger;
    if (c.dry_run) return {};
    DIST_TRY(core::install(o, CancelToken{}));
    DIST_TRY(core::verify_installation(layout));
    c.info("repaired");
    return {};
}

Result<> cmd_delta(Context& c) {
    const auto from_arg = c.args.value("from");
    const auto to_arg = c.args.value("to");
    if (!from_arg || !to_arg) {
        return fail(Errc::invalid_argument, "usage: distributor delta --from <old.distpkg> --to <new.distpkg> [--out FILE]");
    }
    DIST_ASSIGN(const cli::Config cfg, config_for(c));
    std::string root_text;
    DIST_ASSIGN(const package::Root root, load_root_metadata(project_path(cfg, cfg.root_metadata), root_text));
    DIST_ASSIGN(const crypto::SecretKey release_key, load_key(project_path(cfg, cfg.release_key), "release"));

    const stdfs::path from_pkg = fs::from_utf8(*from_arg);
    const stdfs::path to_pkg = fs::from_utf8(*to_arg);
    DIST_ASSIGN(const package::Manifest from_m, package::read_manifest(from_pkg, root));
    DIST_ASSIGN(const package::Manifest to_m, package::read_manifest(to_pkg, root));
    stdfs::path out_file;
    if (auto o = c.args.value("out")) {
        out_file = fs::from_utf8(*o);
    } else {
        out_file = to_pkg.parent_path() /
                   fs::from_utf8(std::format("{}-{}-from-{}-{}-{}.distdelta", to_m.app_id, to_m.version.to_string(),
                                             from_m.version.to_string(), to_m.os, to_m.arch));
    }
    c.info(std::format("generating delta {} -> {} ({}/{})", from_m.version.to_string(), to_m.version.to_string(),
                       to_m.os, to_m.arch));
    if (c.dry_run) return {};

    package::DeltaOptions o;
    o.from_package = from_pkg;
    o.to_package = to_pkg;
    o.output_file = out_file;
    o.root = root;
    o.zstd.level = cfg.zstd_level;
    o.zstd.threads = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
    o.mtime = platform::unix_now();
    DIST_ASSIGN(const auto r, package::create_delta(o, release_key, CancelToken{}));
    std::error_code ec;
    const auto full_size = stdfs::file_size(to_pkg, ec);
    const double pct = full_size > 0 ? (100.0 * static_cast<double>(r.size) / static_cast<double>(full_size)) : 100.0;
    c.info(std::format("  delta    {} ({} bytes, {:.1f}% of full; {} copied, {} patched, {} full)",
                       fs::to_utf8(r.file.filename()), r.size, pct, r.copied_files, r.patched_files, r.full_files));
    c.artifacts.push_back({{"kind", "delta"}, {"path", fs::to_utf8(r.file)}, {"size", r.size}, {"sha256", r.sha256}});
    c.result = {{"from", from_m.version.to_string()}, {"to", to_m.version.to_string()}, {"size", r.size},
                {"full_size", full_size}, {"copied", r.copied_files}, {"patched", r.patched_files}, {"full", r.full_files}};
    return {};
}

void print_help() {
    std::puts(R"(distributor - native application packaging, release and update tool

Usage: distributor <command> [options]

Project
  init        create distributor.yaml           --app-id ID --name NAME [--force]
  doctor      check environment and configuration
  keygen      create root/release signing keys and root.json   [--dir keys]
  build       run the configured build provider (flutter, cmake, custom)

Packaging and release
  package     create .distpkg, setup, tar.zst, deb, rpm, sqfs, appimage
              [--input DIR] [--version V] [--format F]... [--out DIR]
  release     add packages/deltas to the local repository and sign metadata
              [--channel C] [--delta FILE] [--notes TEXT] [--mandatory] [--repo DIR]
  publish     copy a verified repository to its destination (provider: local)
  delta       create a signed binary delta (.distdelta) between two .distpkg files
              --from <old.distpkg> --to <new.distpkg> [--out FILE]

Inspection
  inspect     show a package manifest (verifies the signature)  <pkg> [--root-metadata F]
  verify      verify signature and every file of a package       <pkg> [--root-metadata F]

Installation (for testing and administration)
  install     install from a setup executable or a .distpkg     <file> [--install-root DIR]
  uninstall   remove an installation                             [--app-id ID|--install-root DIR]
  rollback    switch back to the last known good version
  repair      verify an installation; reinstall with --package

Global options
  --config FILE   project file (default distributor.yaml)
  --json          machine-readable output on stdout
  --dry-run       show what would happen without writing files
  --verbose, -v   more detail       --quiet, -q   errors only
  --version       print version     --help, -h    this help)");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        print_help();
        return exit_usage;
    }
    const std::string command = argv[1];
    if (command == "--help" || command == "-h" || command == "help") {
        print_help();
        return exit_ok;
    }
    if (command == "--version") {
        std::printf("distributor %s (%s/%s)\n", DISTRIBUTOR_VERSION_STRING, std::string(platform::current_os()).c_str(),
                    std::string(platform::current_arch()).c_str());
        return exit_ok;
    }
    const std::map<std::string, Command> commands = {
        {"init", cmd_init},       {"doctor", cmd_doctor},   {"keygen", cmd_keygen},       {"build", cmd_build},
        {"package", cmd_package}, {"release", cmd_release}, {"publish", cmd_publish},     {"inspect", cmd_inspect},
        {"verify", cmd_verify},   {"install", cmd_install}, {"uninstall", cmd_uninstall}, {"rollback", cmd_rollback},
        {"repair", cmd_repair},   {"delta", cmd_delta},
    };
    const auto it = commands.find(command);
    if (it == commands.end()) {
        std::fprintf(stderr, "error: unknown command '%s' (see distributor --help)\n", command.c_str());
        return exit_usage;
    }
    const tools::Args args(argc, argv, 2,
                           {"json", "dry-run", "verbose", "quiet", "help", "force", "mandatory", "no-desktop", "keep-desktop",
                            "non-interactive"});
    if (args.missing_value()) {
        std::fprintf(stderr, "error: option --%s needs a value\n", args.missing_value()->c_str());
        return exit_usage;
    }
    Context c{.args = args, .command = command};
    c.command = command;
    c.json_output = args.flag("json");
    c.verbose = args.flag("verbose");
    c.quiet = args.flag("quiet");
    c.dry_run = args.flag("dry-run");
    c.logger = std::make_shared<Logger>(
        [&c](LogLevel, std::string_view m) { c.detail(m); }, c.verbose ? LogLevel::debug : LogLevel::info);
    if (auto init = crypto::initialize(); !init) {
        std::fprintf(stderr, "error: %s\n", init.error().describe().c_str());
        return exit_failure;
    }
    const auto result = it->second(c);
    const int code = result ? exit_ok : exit_for(result.error());
    if (c.json_output) {
        json out = {{"schema_version", 1}, {"command", command}, {"status", result ? "ok" : "error"},
                    {"exit_code", code}, {"result", c.result}, {"artifacts", c.artifacts}};
        if (!result) {
            out["error"] = {{"code", std::string(errc_name(result.error().code))}, {"message", result.error().message}};
        }
        std::puts(out.dump(2).c_str());
    } else if (!result) {
        std::fprintf(stderr, "error: %s\n", result.error().describe().c_str());
    }
    return code;
}
