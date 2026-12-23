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
#include "package/CodeSign.hpp"
#include "package/Delta.hpp"
#include "package/LinuxPackages.hpp"
#include "package/Metadata.hpp"
#include "package/Package.hpp"
#include "package/PeResources.hpp"
#include "package/Plist.hpp"
#include "package/UniversalMacos.hpp"
#if defined(__APPLE__)
#include "platform/macos/PlatformApple.hpp"
#endif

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

// Native stubs (launcher/updater) for the requested platform/arch. Search order:
// --stubs-<arch> DIR, --stubs DIR, next to the CLI (when matching host),
// <prefix>/lib/distributor/stubs/<os>-<arch>.
Result<stdfs::path> find_stub_for(const Context& c, std::string_view base, std::string_view os,
                                  std::string_view arch) {
    const std::string name = (os == "windows") ? (std::string(base) + ".exe") : std::string(base);
    std::vector<stdfs::path> dirs;
    if (auto sa = c.args.value(std::format("stubs-{}", arch))) dirs.push_back(fs::from_utf8(*sa));
    if (auto s = c.args.value("stubs")) dirs.push_back(fs::from_utf8(*s));
    const bool matches_host_os = (os == platform::current_os());
    const bool matches_host_arch = (arch == platform::current_arch());
    if (auto exe = process::current_executable()) {
        if (matches_host_os && matches_host_arch) {
            dirs.push_back(exe->parent_path());
        }
        dirs.push_back(exe->parent_path().parent_path() / "lib" / "distributor" / "stubs" /
                       std::format("{}-{}", os, arch));
    }
    for (const auto& d : dirs) {
        std::error_code ec;
        if (stdfs::is_regular_file(d / name, ec)) return d / name;
    }
    return fail(Errc::not_found,
                std::format("cannot find the {}/{} {} stub (pass --stubs-{} DIR or --stubs DIR)", os, arch, name, arch));
}

Result<stdfs::path> find_stub(const Context& c, std::string_view base) {
    return find_stub_for(c, base, platform::current_os(), platform::current_arch());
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

std::string resolve_artifact_name(const Context& c, const cli::Config& cfg) {
    return cli::default_artifact_name(cfg.app_id, cfg.app_name, c.args.value("artifact-name").value_or(cfg.artifact_name));
}

std::string artifact_base(const Context& c, const cli::Config& cfg, std::string_view os, std::string_view arch) {
    return std::format("{}-{}-{}-{}", resolve_artifact_name(c, cfg), cfg.version, os, arch);
}

Result<std::vector<std::string>> parse_url_scheme_args(const std::vector<std::string>& raw_vals) {
    std::vector<std::string> tokens;
    for (const auto& item : raw_vals) {
        for (const auto& part : package::split_url_schemes(item, ',')) {
            tokens.push_back(part);
        }
    }
    return package::normalize_url_schemes(tokens);
}

package::MacSignOptions make_mac_sign_options(const Context& c, const std::optional<cli::Config>& cfg,
                                              bool allow_notarize) {
    package::MacSignOptions mo;
    mo.identity = c.args.value("identity").value_or(cfg ? cfg->macos_identity : "");
    mo.installer_identity = c.args.value("installer-identity").value_or(cfg ? cfg->macos_installer_identity : "");
    mo.entitlements = c.args.value("entitlements").value_or(cfg ? cfg->macos_entitlements : "");
    mo.keychain = c.args.value("keychain").value_or(cfg ? cfg->macos_keychain : "");
    mo.notary_profile = c.args.value("notary-profile").value_or(cfg ? cfg->macos_notary_profile : "");
    mo.notary_key = c.args.value("notary-key").value_or(cfg ? cfg->macos_notary_key : "");
    mo.notary_key_id = c.args.value("notary-key-id").value_or(cfg ? cfg->macos_notary_key_id : "");
    mo.notary_issuer = c.args.value("notary-issuer").value_or(cfg ? cfg->macos_notary_issuer : "");
    mo.apple_id = c.args.value("apple-id").value_or(cfg ? cfg->macos_apple_id : "");
    mo.team_id = c.args.value("team-id").value_or(cfg ? cfg->macos_team_id : "");
    mo.password_env = c.args.value("password-env").value_or(cfg ? cfg->macos_password_env : "");
    const bool has_config_notary =
        cfg && (!cfg->macos_notary_profile.empty() ||
                (!cfg->macos_notary_key.empty() && !cfg->macos_notary_key_id.empty() && !cfg->macos_notary_issuer.empty()));
    mo.notarize = allow_notarize && (c.args.flag("notarize") || has_config_notary);
    mo.spctl_assess = !c.args.flag("no-spctl");
    return mo;
}

package::WindowsSignOptions make_win_sign_options(const Context& c, const std::optional<cli::Config>& cfg) {
    package::WindowsSignOptions wo;
    wo.signtool = c.args.value("signtool").value_or(cfg ? cfg->windows_signtool : "signtool.exe");
    wo.cert_file = c.args.value("cert-file").value_or(cfg ? cfg->windows_cert_file : "");
    wo.cert_thumbprint = c.args.value("cert-thumbprint").value_or(cfg ? cfg->windows_cert_thumbprint : "");
    wo.cert_subject = c.args.value("cert-subject").value_or(cfg ? cfg->windows_cert_subject : "");
    wo.timestamp_url =
        c.args.value("timestamp-url").value_or(cfg ? cfg->windows_timestamp_url : "http://timestamp.digicert.com");
    wo.password_env = c.args.value("password-env").value_or(cfg ? cfg->windows_password_env : "");
    if (cfg) {
        wo.description = cfg->app_name.empty() ? cfg->app_id : cfg->app_name;
    }
    return wo;
}

bool ends_with_ci(std::string_view s, std::string_view suffix) {
    if (s.size() < suffix.size()) return false;
    const std::size_t off = s.size() - suffix.size();
    for (std::size_t i = 0; i < suffix.size(); ++i) {
        char a = s[off + i];
        char b = suffix[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

Result<> copy_dir_tree(const stdfs::path& src, const stdfs::path& dst) {
    std::error_code ec;
    stdfs::create_directories(dst, ec);
    if (ec) return fail_system(ec, "create staging directory " + fs::to_utf8(dst));
    stdfs::copy(src, dst, stdfs::copy_options::recursive | stdfs::copy_options::copy_symlinks |
                              stdfs::copy_options::overwrite_existing,
                ec);
    if (ec) return fail_system(ec, "copy staging directory " + fs::to_utf8(src));
    return {};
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
    for (const char* stub : {"distributor-launcher", "distributor-cli-shim", "distributor-updater"}) {
        auto p = find_stub(c, stub);
        check(stub, p.has_value(), p ? fs::to_utf8(*p) : p.error().message);
    }
#if defined(__APPLE__)
    {
        std::error_code lec;
        const bool has_lipo = stdfs::is_regular_file("/usr/bin/lipo", lec);
        check("lipo (universal binary)", has_lipo, has_lipo ? "/usr/bin/lipo" : "not found (install Xcode Command Line Tools)");
    }
#endif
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

Result<stdfs::path> resolve_input(const Context& c, const cli::Config& cfg, std::string_view os,
                                  std::string_view arch) {
    if (auto in = c.args.value("input")) return fs::from_utf8(*in);
    if (auto t = cfg.targets.find(std::string(os)); t != cfg.targets.end() && !t->second.input.empty()) {
        return project_path(cfg, t->second.input);
    }
    if (!cfg.build_output.empty()) return project_path(cfg, cfg.build_output);
    if (cfg.build_provider == "flutter") {
        if (os == "linux") {
            return cfg.project_dir / "build" / "linux" / (arch == "arm64" ? "arm64" : "x64") / cfg.build_mode / "bundle";
        }
        if (os == "windows") {
            const std::string mode_dir = cfg.build_mode == "debug" ? "Debug" : "Release";
            return cfg.project_dir / "build" / "windows" / (arch == "arm64" ? "arm64" : "x64") / "runner" / mode_dir;
        }
        if (os == "macos") {
            const std::string mode_dir = cfg.build_mode == "debug" ? "Debug" : "Release";
            return cfg.project_dir / "build" / "macos" / "Build" / "Products" / mode_dir;
        }
    }
    return fail(Errc::invalid_argument, "no input directory: pass --input or set build.output");
}

std::optional<stdfs::path> resolve_arch_input_opt(const Context& c, const cli::Config& cfg, std::string_view os,
                                                  std::string_view arch) {
    if (auto cli_in = c.args.value(std::format("input-{}", arch))) {
        return fs::from_utf8(*cli_in);
    }
    if (auto t = cfg.targets.find(std::string(os)); t != cfg.targets.end()) {
        if (auto it = t->second.inputs.find(std::string(arch)); it != t->second.inputs.end() && !it->second.empty()) {
            return project_path(cfg, it->second);
        }
    }
    return std::nullopt;
}

Result<std::vector<std::string>> resolve_package_archs(const Context& c, const cli::Config& cfg, std::string_view os) {
    std::vector<std::string> raw;
    if (auto cli_archs = c.args.values("arch"); !cli_archs.empty()) {
        for (const auto& item : cli_archs) {
            std::size_t pos = 0;
            while (pos <= item.size()) {
                const auto comma = item.find(',', pos);
                const std::string tok =
                    (comma == std::string::npos) ? item.substr(pos) : item.substr(pos, comma - pos);
                if (!tok.empty()) raw.push_back(tok);
                if (comma == std::string::npos) break;
                pos = comma + 1;
            }
        }
    } else if (auto t = cfg.targets.find(std::string(os)); t != cfg.targets.end() && !t->second.archs.empty()) {
        raw = t->second.archs;
    } else {
        const bool has_arm64 = resolve_arch_input_opt(c, cfg, os, "arm64").has_value();
        const bool has_x64 = resolve_arch_input_opt(c, cfg, os, "x64").has_value();
        const bool has_univ = os == "macos" && resolve_arch_input_opt(c, cfg, os, "universal").has_value();
        if (os == "macos" && has_arm64 && has_x64) {
            raw = {"arm64", "x64", "universal"};
        } else if (has_arm64 || has_x64 || has_univ) {
            if (has_arm64) raw.push_back("arm64");
            if (has_x64) raw.push_back("x64");
            if (has_univ) raw.push_back("universal");
        } else {
            raw.emplace_back(platform::current_arch());
        }
    }

    std::vector<std::string> out;
    auto push_unique = [&](const std::string& a) {
        if (std::ranges::find(out, a) == out.end()) out.push_back(a);
    };
    for (const auto& token : raw) {
        if (token == "all") {
            push_unique("arm64");
            push_unique("x64");
            if (os == "macos") push_unique("universal");
        } else {
            if (!platform::is_supported_package_arch(os, token)) {
                return fail(Errc::invalid_argument, std::format("unsupported architecture '{}' for target {}", token, os));
            }
            push_unique(token);
        }
    }
    if (out.empty()) {
        return fail(Errc::invalid_argument, "at least one target architecture is required");
    }
    return out;
}

stdfs::path find_app_bundle_in(const stdfs::path& input) {
    if (input.extension() == ".app") return input;
    std::error_code ec;
    for (auto it = stdfs::directory_iterator(input, ec); !ec && it != stdfs::directory_iterator(); it.increment(ec)) {
        if (it->is_directory(ec) && it->path().extension() == ".app") {
            return it->path();
        }
    }
    return input;
}

std::string resolve_lipo_executable(const Context& c, const std::optional<cli::Config>& cfg) {
    if (auto l = c.args.value("lipo")) return *l;
    if (cfg) {
        if (auto t = cfg->targets.find("macos"); t != cfg->targets.end() && !t->second.lipo.empty()) {
            return t->second.lipo;
        }
    }
    return "/usr/bin/lipo";
}

Result<package::UniversalConflictPolicy> resolve_conflict_policy(const Context& c,
                                                                 const std::optional<cli::Config>& cfg) {
    std::string raw;
    if (auto v = c.args.value("on-conflict")) {
        raw = *v;
    } else if (cfg) {
        if (auto t = cfg->targets.find("macos"); t != cfg->targets.end()) {
            raw = t->second.on_conflict;
        }
    }
    return package::parse_universal_conflict_policy(raw);
}

Result<> cmd_lipo(Context& c) {
    const auto arm64_arg = c.args.value("arm64");
    const auto x64_arg = c.args.value("x64");
    const auto out_arg = c.args.value("out");
    if (!arm64_arg || !x64_arg || !out_arg) {
        return fail(Errc::invalid_argument,
                    "usage: distributor lipo --arm64 <path> --x64 <path> --out <path> "
                    "[--on-conflict fail|arm64|x64] [--allow-arch-only] [--keep-signatures] "
                    "[--lipo PATH] [--sign] [--notarize]");
    }
    std::optional<cli::Config> cfg_opt;
    if (auto loaded = config_for(c); loaded) cfg_opt = std::move(*loaded);

    DIST_ASSIGN(const auto policy, resolve_conflict_policy(c, cfg_opt));
    package::UniversalMergeOptions opts;
    opts.arm64_input = fs::from_utf8(*arm64_arg);
    opts.x64_input = fs::from_utf8(*x64_arg);
    opts.output_path = fs::from_utf8(*out_arg);
    opts.lipo_executable = resolve_lipo_executable(c, cfg_opt);
    opts.conflict_policy = policy;
    opts.strip_code_signatures = !c.args.flag("keep-signatures");
    opts.allow_arch_only_files = c.args.flag("allow-arch-only");

    DIST_ASSIGN(const package::UniversalMergePlan plan, package::plan_universal_merge(opts));
    c.info(std::format("merging macOS universal {} -> {} ({} Mach-O lipo, {} already universal, {} copied)",
                       plan.is_directory ? "bundle" : "binary", fs::to_utf8(plan.output_path), plan.merged_binaries,
                       plan.preserved_universal_binaries, plan.copied_files));

    DIST_ASSIGN(const package::UniversalMergeReport report,
                package::execute_universal_merge(plan, c.logger, c.dry_run, CancelToken{}));

    json lipo_cmds = json::array();
    for (const auto& step : plan.steps) {
        if (step.action == package::UniversalMergeAction::lipo_merge) {
            lipo_cmds.push_back(
                {{"relative_path", step.relative_path}, {"executable", plan.lipo_executable}, {"args", step.lipo_args}});
        }
    }

    const bool do_sign = c.args.flag("sign") || c.args.flag("notarize");
    if (do_sign) {
        const auto mo = make_mac_sign_options(c, cfg_opt, true);
        const stdfs::path sign_target = plan.is_directory ? find_app_bundle_in(plan.output_path) : plan.output_path;
        DIST_ASSIGN(const auto sign_plan, package::plan_macos_sign(sign_target, mo));
        DIST_TRY(package::execute_sign_plan(sign_plan, c.logger, c.dry_run));
    } else if (report.skipped_signatures > 0 && !c.dry_run) {
        c.warn("stripped " + std::to_string(report.skipped_signatures) +
               " _CodeSignature entries; re-sign with `distributor sign` (or pass --sign) before distribution");
    }

    c.result = {{"output", fs::to_utf8(report.output_path)},
                {"is_directory", plan.is_directory},
                {"merged_binaries", report.merged_binaries},
                {"preserved_universal_binaries", report.preserved_universal_binaries},
                {"copied_files", report.copied_files},
                {"directories", report.directories},
                {"symlinks", report.symlinks},
                {"skipped_signatures", report.skipped_signatures},
                {"resolved_conflicts", report.resolved_conflicts},
                {"dry_run", report.dry_run},
                {"lipo_commands", lipo_cmds}};
    return {};
}

Result<> cmd_package(Context& c) {
    DIST_ASSIGN(const cli::Config cfg, config_for(c));
    if (cfg.version.empty()) return fail(Errc::invalid_argument, "app.version (or --version) is required");
    DIST_ASSIGN(const Version version, Version::parse(cfg.version));
    const std::string host_os(platform::current_os());
    const std::string os = c.args.value("target").value_or(host_os);
    if (!platform::is_supported_os(os)) {
        return fail(Errc::invalid_argument, "unsupported target OS: " + os);
    }
    DIST_ASSIGN(const std::vector<std::string> archs, resolve_package_archs(c, cfg, os));

    std::string entry = cfg.entry;
    std::string icon = cfg.icon;
    std::string cli_name;
    std::string cli_entry;
    if (cfg.cli && !cfg.cli->disabled) {
        cli_name = cfg.cli->name;
        cli_entry = cfg.cli->entry;
    }
    std::vector<std::string> url_schemes = cfg.url_schemes;
    bool allow_custom_install_dir = cfg.allow_custom_install_dir;
    std::string default_install_dir = cfg.default_install_dir;
    std::vector<std::string> formats = {"distpkg", "setup", "tar.zst"};
    if (auto t = cfg.targets.find(os); t != cfg.targets.end()) {
        if (!t->second.formats.empty()) formats = t->second.formats;
        if (!t->second.entry.empty()) entry = t->second.entry;
        if (!t->second.icon.empty()) icon = t->second.icon;
        if (t->second.cli) {
            if (t->second.cli->disabled) {
                cli_name.clear();
                cli_entry.clear();
            } else {
                if (!t->second.cli->name.empty()) cli_name = t->second.cli->name;
                if (!t->second.cli->entry.empty()) cli_entry = t->second.cli->entry;
            }
        }
        if (t->second.url_schemes) url_schemes = *t->second.url_schemes;
        if (!t->second.default_install_dir.empty()) default_install_dir = t->second.default_install_dir;
    }
    if (c.args.flag("no-custom-dir")) allow_custom_install_dir = false;
    if (auto did = c.args.value("default-install-dir")) {
        if (did->find("..") != std::string::npos || did->find('\0') != std::string::npos) {
            return fail(Errc::unsafe_path, "--default-install-dir must not contain '..' or control characters");
        }
        default_install_dir = *did;
    }
    if (c.args.flag("no-url-schemes")) {
        url_schemes.clear();
    } else if (auto us = c.args.values("url-scheme"); !us.empty()) {
        DIST_ASSIGN(url_schemes, parse_url_scheme_args(us));
    } else {
        DIST_ASSIGN(url_schemes, package::normalize_url_schemes(url_schemes));
    }
    if (c.args.flag("no-cli")) {
        cli_name.clear();
        cli_entry.clear();
    } else {
        if (auto ce = c.args.value("cli-entry")) cli_entry = *ce;
        if (auto cn = c.args.value("cli-name")) cli_name = *cn;
    }
    if (auto ic = c.args.value("icon")) icon = *ic;
    if (auto f = c.args.values("format"); !f.empty()) formats = f;
    if (os == "windows" && !entry.empty() && !entry.ends_with(".exe")) entry += ".exe";
    if (os == "windows" && !cli_entry.empty() && !cli_entry.ends_with(".exe")) cli_entry += ".exe";
    if (!cli_entry.empty()) {
        if (cli_name.empty()) cli_name = fs::to_utf8(fs::from_utf8(cli_entry).stem());
        if (!core::is_valid_cli_name(cli_name)) {
            return fail(Errc::invalid_argument, "invalid --cli-name '" + cli_name + "' (use [a-zA-Z0-9._-]+)");
        }
    } else if (!cli_name.empty()) {
        return fail(Errc::invalid_argument, "--cli-name requires --cli-entry (or app.cli.entry in distributor.yaml)");
    }
    if (entry.empty()) return fail(Errc::invalid_argument, "app.entry (main executable) is required");

    auto has_fmt = [&](std::string_view name) {
        return std::ranges::find(formats, std::string(name)) != formats.end();
    };
#if !defined(__APPLE__)
    if (!c.dry_run && os == "macos" && (has_fmt("dmg") || has_fmt("pkg"))) {
        return fail(Errc::unsupported, "macOS dmg and pkg formats require running on macOS (hdiutil / pkgbuild)");
    }
#endif

    const stdfs::path out_dir = project_path(cfg, c.args.value("out").value_or(cfg.output_dir)) / version.to_string();
    const std::optional<cli::Config> cfg_opt = cfg;
    DIST_ASSIGN(const auto conflict_policy, resolve_conflict_policy(c, cfg_opt));
    const std::string lipo_exe = resolve_lipo_executable(c, cfg_opt);

    struct ArchJob {
        std::string arch;
        stdfs::path input;
        bool merge_universal = false;
        std::optional<package::UniversalMergePlan> merge_plan;
        bool cleanup_merged = false;
    };

    std::vector<ArchJob> jobs;
    std::error_code ec;
    for (const auto& arch : archs) {
        ArchJob job;
        job.arch = arch;
        if (os == "macos" && arch == "universal") {
            auto premerged = resolve_arch_input_opt(c, cfg, os, "universal");
            auto arm64_in = resolve_arch_input_opt(c, cfg, os, "arm64");
            auto x64_in = resolve_arch_input_opt(c, cfg, os, "x64");
            if (premerged) {
                job.input = *premerged;
            } else if (arm64_in && x64_in) {
                if (!stdfs::is_regular_file(*arm64_in / fs::from_utf8(entry), ec)) {
                    return fail(Errc::not_found,
                                std::format("entry executable {} not found in arm64 input {}", entry, fs::to_utf8(*arm64_in)));
                }
                if (!stdfs::is_regular_file(*x64_in / fs::from_utf8(entry), ec)) {
                    return fail(Errc::not_found,
                                std::format("entry executable {} not found in x64 input {}", entry, fs::to_utf8(*x64_in)));
                }
                if (!cli_entry.empty()) {
                    if (!stdfs::is_regular_file(*arm64_in / fs::from_utf8(cli_entry), ec)) {
                        return fail(Errc::not_found,
                                    std::format("CLI executable {} not found in arm64 input {}", cli_entry,
                                                fs::to_utf8(*arm64_in)));
                    }
                    if (!stdfs::is_regular_file(*x64_in / fs::from_utf8(cli_entry), ec)) {
                        return fail(Errc::not_found,
                                    std::format("CLI executable {} not found in x64 input {}", cli_entry,
                                                fs::to_utf8(*x64_in)));
                    }
                }
                stdfs::path merged_out;
                if (auto udir = c.args.value("universal-dir")) {
                    merged_out = fs::from_utf8(*udir);
                    job.cleanup_merged = false;
                } else {
                    const stdfs::path leaf =
                        arm64_in->extension() == ".app" ? arm64_in->filename() : stdfs::path("merged");
                    merged_out = out_dir / ".universal-work" / leaf;
                    job.cleanup_merged = true;
                }
                package::UniversalMergeOptions uo;
                uo.arm64_input = *arm64_in;
                uo.x64_input = *x64_in;
                uo.output_path = merged_out;
                uo.lipo_executable = lipo_exe;
                uo.conflict_policy = conflict_policy;
                uo.strip_code_signatures = !c.args.flag("keep-signatures");
                uo.allow_arch_only_files = c.args.flag("allow-arch-only");
                DIST_ASSIGN(job.merge_plan, package::plan_universal_merge(uo));
                job.merge_universal = true;
                job.input = merged_out;
            } else if (archs.size() == 1) {
                DIST_ASSIGN(job.input, resolve_input(c, cfg, os, arch));
            } else {
                return fail(Errc::invalid_argument,
                            "macos/universal packaging requires either --input-universal DIR (or targets.macos.inputs.universal) "
                            "or both --input-arm64 DIR and --input-x64 DIR (or targets.macos.inputs.{arm64,x64})");
            }
        } else {
            if (auto explicit_in = resolve_arch_input_opt(c, cfg, os, arch)) {
                job.input = *explicit_in;
            } else if (archs.size() == 1) {
                DIST_ASSIGN(job.input, resolve_input(c, cfg, os, arch));
            } else {
                return fail(Errc::invalid_argument,
                            std::format("missing input directory for {}/{}: pass --input-{} DIR or set targets.{}.inputs.{}",
                                        os, arch, arch, os, arch));
            }
        }
        if (!job.merge_universal) {
            if (!stdfs::is_regular_file(job.input / fs::from_utf8(entry), ec)) {
                return fail(Errc::not_found,
                            std::format("entry executable {} not found in {} (did the build run?)", entry,
                                        fs::to_utf8(job.input)));
            }
            if (!cli_entry.empty() && !stdfs::is_regular_file(job.input / fs::from_utf8(cli_entry), ec)) {
                return fail(Errc::not_found,
                            std::format("CLI executable {} not found in {} (pass --no-cli to package without CLI)",
                                        cli_entry, fs::to_utf8(job.input)));
            }
        }
        jobs.push_back(std::move(job));
    }

    if (c.dry_run) {
        json planned = json::array();
        for (const auto& job : jobs) {
            c.info(std::format("packaging {} {} for {}/{} from {}", cfg.app_id, version.to_string(), os, job.arch,
                               fs::to_utf8(job.input)));
            json entry_j = {{"os", os}, {"arch", job.arch}, {"formats", formats}, {"input", fs::to_utf8(job.input)}};
            if (job.merge_universal && job.merge_plan) {
                c.info(std::format("  would lipo-merge {} Mach-O binaries ({} already universal, {} copied)",
                                   job.merge_plan->merged_binaries, job.merge_plan->preserved_universal_binaries,
                                   job.merge_plan->copied_files));
                entry_j["lipo_merged_binaries"] = job.merge_plan->merged_binaries;
            }
            for (const auto& f : formats) c.info("  would create " + f);
            planned.push_back(std::move(entry_j));
        }
        c.result["output_dir"] = fs::to_utf8(out_dir);
        c.result["version"] = version.to_string();
        c.result["archs"] = archs;
        if (!url_schemes.empty()) c.result["url_schemes"] = url_schemes;
        c.result["plan"] = planned;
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

    auto maybe_os_sign = [&](const stdfs::path& artifact_path, bool allow_notarize = true) -> Result<> {
        const bool do_sign = c.args.flag("sign") || c.args.flag("notarize");
        if (!do_sign) {
            if (os == "windows" || os == "macos") {
                c.warn("sign " + fs::to_utf8(artifact_path.filename()) +
                       " with `distributor sign` (or pass --sign) before distribution");
            }
            return {};
        }
        if (os == "macos") {
            const auto mo = make_mac_sign_options(c, cfg_opt, allow_notarize);
            DIST_ASSIGN(const auto plan, package::plan_macos_sign(artifact_path, mo));
            return package::execute_sign_plan(plan, c.logger, c.dry_run);
        }
        if (os == "windows") {
            const auto wo = make_win_sign_options(c, cfg_opt);
            DIST_ASSIGN(const auto plan, package::plan_windows_sign(artifact_path, wo));
            return package::execute_sign_plan(plan, c.logger, c.dry_run);
        }
        return {};
    };

    auto resolve_setup_stubs = [&](const std::string& arch, const stdfs::path& work)
        -> Result<std::pair<stdfs::path, stdfs::path>> {
        if (os == "macos" && arch == "universal") {
            const auto up_arm = c.args.value("updater-arm64");
            const auto up_x64 = c.args.value("updater-x64");
            const auto ln_arm = c.args.value("launcher-arm64");
            const auto ln_x64 = c.args.value("launcher-x64");
            std::optional<stdfs::path> updater_a, updater_x, launcher_a, launcher_x;
            if (up_arm && up_x64) {
                updater_a = fs::from_utf8(*up_arm);
                updater_x = fs::from_utf8(*up_x64);
            } else if (c.args.value("stubs-arm64") && c.args.value("stubs-x64")) {
                DIST_ASSIGN(updater_a, find_stub_for(c, "distributor-updater", os, "arm64"));
                DIST_ASSIGN(updater_x, find_stub_for(c, "distributor-updater", os, "x64"));
            }
            if (ln_arm && ln_x64) {
                launcher_a = fs::from_utf8(*ln_arm);
                launcher_x = fs::from_utf8(*ln_x64);
            } else if (c.args.value("stubs-arm64") && c.args.value("stubs-x64")) {
                DIST_ASSIGN(launcher_a, find_stub_for(c, "distributor-launcher", os, "arm64"));
                DIST_ASSIGN(launcher_x, find_stub_for(c, "distributor-launcher", os, "x64"));
            }
            if (updater_a && updater_x && launcher_a && launcher_x) {
                const stdfs::path u_out = work / "distributor-updater";
                const stdfs::path l_out = work / "distributor-launcher";
                DIST_ASSIGN(const auto up_plan,
                            package::plan_universal_merge({*updater_a, *updater_x, u_out, lipo_exe}));
                DIST_TRY(package::execute_universal_merge(up_plan, c.logger, false, CancelToken{}));
                DIST_ASSIGN(const auto ln_plan,
                            package::plan_universal_merge({*launcher_a, *launcher_x, l_out, lipo_exe}));
                DIST_TRY(package::execute_universal_merge(ln_plan, c.logger, false, CancelToken{}));
                return std::pair{u_out, l_out};
            }
            DIST_ASSIGN(const stdfs::path u, find_stub_for(c, "distributor-updater", os, arch));
            DIST_ASSIGN(const stdfs::path l, find_stub_for(c, "distributor-launcher", os, arch));
            DIST_ASSIGN(const auto ui, package::inspect_macho(u));
            DIST_ASSIGN(const auto li, package::inspect_macho(l));
            if (!ui.is_universal_arm64_x64() || !li.is_universal_arm64_x64()) {
                return fail(Errc::incompatible,
                            "macos/universal setup installer requires universal distributor-updater and distributor-launcher stubs "
                            "(pass --stubs-arm64 DIR --stubs-x64 DIR, --updater-arm64/--updater-x64 + --launcher-arm64/--launcher-x64, "
                            "or pre-merged universal stubs via --stubs-universal DIR)");
            }
            return std::pair{u, l};
        }

        DIST_ASSIGN(const stdfs::path u, find_stub_for(c, "distributor-updater", os, arch));
        DIST_ASSIGN(const stdfs::path l, find_stub_for(c, "distributor-launcher", os, arch));
        if (os == "macos") {
            DIST_ASSIGN(const auto ui, package::inspect_macho(u));
            DIST_ASSIGN(const auto li, package::inspect_macho(l));
            if ((ui.is_macho() && !ui.has_arch(arch)) || (li.is_macho() && !li.has_arch(arch))) {
                return fail(Errc::incompatible,
                            std::format("macOS setup stubs do not support target arch '{}' (pass --stubs-{} DIR)", arch,
                                        arch));
            }
        }
        return std::pair{u, l};
    };

    auto resolve_cli_shim_stub = [&](const std::string& arch, const stdfs::path& work) -> Result<stdfs::path> {
        if (auto explicit_shim = c.args.value("cli-shim")) {
            return fs::from_utf8(*explicit_shim);
        }
        if (os == "macos" && arch == "universal") {
            const auto sh_arm = c.args.value("cli-shim-arm64");
            const auto sh_x64 = c.args.value("cli-shim-x64");
            std::optional<stdfs::path> shim_a, shim_x;
            if (sh_arm && sh_x64) {
                shim_a = fs::from_utf8(*sh_arm);
                shim_x = fs::from_utf8(*sh_x64);
            } else if (c.args.value("stubs-arm64") && c.args.value("stubs-x64")) {
                DIST_ASSIGN(shim_a, find_stub_for(c, core::cli_shim_basename, os, "arm64"));
                DIST_ASSIGN(shim_x, find_stub_for(c, core::cli_shim_basename, os, "x64"));
            }
            if (shim_a && shim_x) {
                const stdfs::path s_out = work / std::string(core::cli_shim_basename);
                DIST_ASSIGN(const auto sh_plan,
                            package::plan_universal_merge({*shim_a, *shim_x, s_out, lipo_exe}));
                DIST_TRY(package::execute_universal_merge(sh_plan, c.logger, false, CancelToken{}));
                return s_out;
            }
            DIST_ASSIGN(const stdfs::path s, find_stub_for(c, core::cli_shim_basename, os, arch));
            DIST_ASSIGN(const auto si, package::inspect_macho(s));
            if (!si.is_universal_arm64_x64()) {
                return fail(Errc::incompatible,
                            "macos/universal setup with CLI requires universal distributor-cli-shim stub "
                            "(pass --stubs-arm64 DIR --stubs-x64 DIR or --cli-shim PATH)");
            }
            return s;
        }
        DIST_ASSIGN(const stdfs::path s, find_stub_for(c, core::cli_shim_basename, os, arch));
        if (os == "macos") {
            DIST_ASSIGN(const auto si, package::inspect_macho(s));
            if (si.is_macho() && !si.has_arch(arch)) {
                return fail(Errc::incompatible,
                            std::format("macOS distributor-cli-shim does not support target arch '{}' (pass --stubs-{} DIR)",
                                        arch, arch));
            }
        }
        return s;
    };

    for (const auto& job : jobs) {
        const std::string& arch = job.arch;
        stdfs::path effective_input = job.input;
        const std::string art_name = resolve_artifact_name(c, cfg);
        const std::string base = artifact_base(c, cfg, os, arch);

        struct DirCleanup {
            stdfs::path dir;
            bool active = false;
            ~DirCleanup() {
                if (active && !dir.empty()) (void)fs::remove_all(dir);
            }
        };
        DirCleanup merge_cleanup{out_dir / ".universal-work", job.cleanup_merged};
        DirCleanup sign_cleanup{out_dir / fs::from_utf8(".sign-work-" + arch), false};
        std::string effective_icon = icon;

        if (job.merge_universal && job.merge_plan) {
            c.info(std::format("merging macOS universal input ({} Mach-O binaries via lipo)",
                               job.merge_plan->merged_binaries));
            DIST_ASSIGN(const auto report,
                        package::execute_universal_merge(*job.merge_plan, c.logger, false, CancelToken{}));
            c.result["universal_merge"] = {
                {"output", fs::to_utf8(report.output_path)},
                {"merged_binaries", report.merged_binaries},
                {"preserved_universal_binaries", report.preserved_universal_binaries},
                {"copied_files", report.copied_files},
                {"skipped_signatures", report.skipped_signatures},
                {"resolved_conflicts", report.resolved_conflicts},
            };
            if (!stdfs::is_regular_file(effective_input / fs::from_utf8(entry), ec)) {
                return fail(Errc::not_found,
                            std::format("entry executable {} not found in merged universal input {}", entry,
                                        fs::to_utf8(effective_input)));
            }
        }

        // Helper to copy effective_input into an isolated staging directory before
        // mutating it (helper embedding, Linux icon copy, or OS code signing).
        auto ensure_staged_copy = [&]() -> Result<> {
            if (sign_cleanup.active || job.merge_universal) return {};
            (void)fs::remove_all(sign_cleanup.dir);
            const stdfs::path staged = (os == "macos" && effective_input.extension() == ".app")
                                           ? (sign_cleanup.dir / effective_input.filename())
                                           : sign_cleanup.dir;
#if defined(__APPLE__)
            if (os == "macos") {
                DIST_TRY(platform::macos::ditto_copy(effective_input, staged));
            } else {
                DIST_TRY(copy_dir_tree(effective_input, staged));
            }
#else
            DIST_TRY(copy_dir_tree(effective_input, staged));
#endif
            sign_cleanup.active = true;
            effective_input = staged;
            return {};
        };

        // Embed distributor-updater + distributor-root.json inside macOS .app bundles
        // (Contents/Helpers/distributor-updater) and Linux packages so in-app self-update
        // works out of the box for .dmg, .pkg, .zip, .deb, .rpm, and portable .tar.zst.
        const bool do_sign = c.args.flag("sign") || c.args.flag("notarize");
        bool embedded_macos_helper = false;
        bool patched_macos_plist = false;
        if (os == "macos") {
            const stdfs::path app_check = find_app_bundle_in(effective_input);
            if (app_check.extension() == ".app" &&
                !stdfs::is_regular_file(app_check / "Contents" / "Helpers" / std::string(core::updater_basename), ec)) {
                auto helper_stub = find_stub_for(c, core::updater_basename, os, arch);
                if (helper_stub) {
                    bool arch_ok = true;
                    if (auto ui = package::inspect_macho(*helper_stub); ui && ui->is_macho()) {
                        arch_ok = (arch == "universal") ? ui->is_universal_arm64_x64() : ui->has_arch(arch);
                    }
                    if (arch_ok) {
                        DIST_TRY(ensure_staged_copy());
                        const stdfs::path app_bundle = find_app_bundle_in(effective_input);
                        const stdfs::path helpers_dir = app_bundle / "Contents" / "Helpers";
                        const stdfs::path dst_helper = helpers_dir / std::string(core::updater_basename);
                        DIST_TRY(fs::create_directories(helpers_dir));
                        DIST_TRY(fs::copy_file(*helper_stub, dst_helper, false));
                        DIST_TRY(fs::set_permissions(dst_helper, 0755));
                        const stdfs::path res_dir = app_bundle / "Contents" / "Resources";
                        if (stdfs::is_directory(res_dir, ec) &&
                            !stdfs::exists(res_dir / "distributor-root.json", ec)) {
                            DIST_TRY(fs::write_file_atomic(res_dir / "distributor-root.json", root_text));
                        }
                        embedded_macos_helper = true;
                        c.detail("embedded macOS in-app updater helper at Contents/Helpers/distributor-updater");
                    }
                }
            }
            if (!url_schemes.empty() && app_check.extension() == ".app" &&
                stdfs::is_regular_file(app_check / "Contents" / "Info.plist", ec)) {
                DIST_TRY(ensure_staged_copy());
                const stdfs::path app_bundle = find_app_bundle_in(effective_input);
                DIST_ASSIGN(const bool changed,
                            package::patch_app_bundle_url_schemes(app_bundle, cfg.app_id, url_schemes));
                if (changed) {
                    patched_macos_plist = true;
                    c.detail("injected CFBundleURLTypes into Info.plist: " + package::join_url_schemes(url_schemes));
                }
            }
        } else if (os == "linux" &&
                   !stdfs::is_regular_file(effective_input / std::string(core::updater_basename), ec)) {
            const bool allow_host_stub =
                (os == platform::current_os() && arch == platform::current_arch()) ||
                c.args.value("stubs").has_value() || c.args.value("stubs-" + arch).has_value() ||
                c.args.value("updater").has_value();
            if (allow_host_stub) {
                if (auto helper_stub = find_stub_for(c, core::updater_basename, os, arch); helper_stub) {
                    DIST_TRY(ensure_staged_copy());
                    const stdfs::path dst_helper = effective_input / std::string(core::updater_basename);
                    DIST_TRY(fs::copy_file(*helper_stub, dst_helper, false));
                    DIST_TRY(fs::set_permissions(dst_helper, 0755));
                    if (!stdfs::exists(effective_input / "distributor-root.json", ec)) {
                        DIST_TRY(fs::write_file_atomic(effective_input / "distributor-root.json", root_text));
                    }
                    c.detail("embedded Linux in-app updater helper (distributor-updater)");
                }
            }
        }

        // Pre-package OS code signing for app payloads (both single-arch and universal):
        // signs into an isolated staging copy so the user's build directory is never mutated.
        if (do_sign && os == "macos") {
            DIST_TRY(ensure_staged_copy());
            const stdfs::path app_bundle = find_app_bundle_in(effective_input);
            if (app_bundle.extension() == ".app") {
                DIST_TRY(maybe_os_sign(app_bundle, c.args.flag("notarize")));
            } else {
                DIST_TRY(maybe_os_sign(effective_input / fs::from_utf8(entry), false));
            }
        } else if (!do_sign && (embedded_macos_helper || patched_macos_plist)) {
#if defined(__APPLE__)
            // Preserve existing ad-hoc signature integrity after modifying the staged .app bundle.
            const stdfs::path app_bundle = find_app_bundle_in(effective_input);
            if (app_bundle.extension() == ".app" && stdfs::is_directory(app_bundle / "Contents" / "_CodeSignature", ec)) {
                if (embedded_macos_helper) {
                    const stdfs::path dst_helper =
                        app_bundle / "Contents" / "Helpers" / std::string(core::updater_basename);
                    (void)process::run({"/usr/bin/codesign", {"--force", "--sign", "-", dst_helper.string()}, {}, {}, false});
                }
                (void)process::run({"/usr/bin/codesign",
                                    {"--force", "--sign", "-", "--preserve-metadata=entitlements", app_bundle.string()},
                                    {}, {}, false});
            }
#endif
        } else if (do_sign && os == "windows") {
            DIST_TRY(ensure_staged_copy());
            std::vector<stdfs::path> pe_files;
            for (auto it = stdfs::recursive_directory_iterator(effective_input, ec);
                 !ec && it != stdfs::recursive_directory_iterator(); it.increment(ec)) {
                if (!it->is_regular_file(ec)) continue;
                const std::string fn = fs::to_utf8(it->path().filename());
                if (ends_with_ci(fn, ".exe") || ends_with_ci(fn, ".dll")) {
                    pe_files.push_back(it->path());
                }
            }
            std::ranges::sort(pe_files);
            for (const auto& pe : pe_files) {
                DIST_TRY(maybe_os_sign(pe, false));
            }
        }

        // On Linux, if app/target icon points to a project-relative file outside the
        // build bundle (e.g. Flutter's assets/icon.png), embed it into a staging copy
        // so .distpkg, setup, .deb, .rpm, and AppImage all ship a working icon.
        if (os == "linux" && !effective_icon.empty() && !stdfs::is_regular_file(effective_input / fs::from_utf8(effective_icon), ec)) {
            const stdfs::path proj_icon = project_path(cfg, effective_icon);
            const stdfs::path raw_icon = fs::from_utf8(effective_icon);
            const stdfs::path src_icon =
                stdfs::is_regular_file(proj_icon, ec) ? proj_icon : (stdfs::is_regular_file(raw_icon, ec) ? raw_icon : stdfs::path{});
            if (!src_icon.empty()) {
                DIST_TRY(ensure_staged_copy());
                const stdfs::path rel = stdfs::path("share") / "icons" / src_icon.filename();
                DIST_TRY(fs::create_directories((effective_input / rel).parent_path()));
                DIST_TRY(fs::copy_file(src_icon, effective_input / rel, false));
                effective_icon = fs::to_utf8(rel);
            }
        }

        c.info(std::format("packaging {} {} for {}/{} from {}", cfg.app_id, version.to_string(), os, arch,
                           fs::to_utf8(effective_input)));

        const auto add_artifact = [&](std::string kind, const package::PackResult& r) {
            c.info(std::format("  {:8} {} ({} bytes)", kind, fs::to_utf8(r.file.filename()), r.size));
            c.artifacts.push_back({{"kind", kind},
                                   {"os", os},
                                   {"arch", arch},
                                   {"path", fs::to_utf8(r.file)},
                                   {"size", r.size},
                                   {"sha256", r.sha256}});
        };

        const stdfs::path pkg_file = out_dir / fs::from_utf8(base + "-full.distpkg");
        package::PackOptions po;
        po.input_dir = effective_input;
        po.output_file = pkg_file;
        po.app_id = cfg.app_id;
        po.app_name = cfg.app_name;
        po.version = version;
        po.os = os;
        po.arch = arch;
        po.entry = entry;
        po.url_schemes = url_schemes;
        po.zstd = zstd;
        po.mtime = mtime;
        po.progress = c.progress("compressing");
        DIST_ASSIGN(const package::PackResult pkg, package::create_package(po, release_key, CancelToken{}));
        add_artifact("distpkg", pkg);

        // Read back through the consumer path: proves the signature chain works.
        DIST_TRY(package::read_manifest(pkg_file, root));

        const std::string top_safe = art_name + "-" + version.to_string();
        if (has_fmt("tar.zst")) {
            DIST_ASSIGN(auto r,
                        package::create_portable_archive(effective_input,
                                                         out_dir / fs::from_utf8(base + "-portable.tar.zst"), top_safe,
                                                         os, zstd, mtime, CancelToken{}));
            add_artifact("tar.zst", r);
        }
        if (has_fmt("zip")) {
            const stdfs::path zip_out = out_dir / fs::from_utf8(base + "-portable.zip");
#if defined(__APPLE__)
            const stdfs::path mac_app = (os == "macos") ? find_app_bundle_in(effective_input) : stdfs::path{};
            if (os == "macos" && mac_app.extension() == ".app") {
                DIST_TRY(platform::macos::create_ditto_zip(mac_app, zip_out));
                DIST_ASSIGN(const auto digest, crypto::sha256_file(zip_out));
                const auto sz = stdfs::file_size(zip_out, ec);
                c.info(std::format("  {:8} {} ({} bytes)", "zip", fs::to_utf8(zip_out.filename()), sz));
                c.artifacts.push_back({{"kind", "zip"},
                                       {"os", os},
                                       {"arch", arch},
                                       {"path", fs::to_utf8(zip_out)},
                                       {"size", sz},
                                       {"sha256", crypto::hex(digest)}});
            } else
#endif
            {
                DIST_ASSIGN(auto r, package::create_portable_zip(effective_input, zip_out, top_safe, os, CancelToken{}));
                c.info(std::format("  {:8} {} ({} bytes)", "zip", fs::to_utf8(r.file.filename()), r.size));
                c.artifacts.push_back({{"kind", "zip"},
                                       {"os", os},
                                       {"arch", arch},
                                       {"path", fs::to_utf8(r.file)},
                                       {"size", r.size},
                                       {"sha256", r.sha256}});
            }
        }
        if (has_fmt("setup")) {
            const stdfs::path work = out_dir / ".setup-work";
            (void)fs::remove_all(work);
            DIST_TRY(fs::create_directories(work));
            DIST_ASSIGN(const auto stubs, resolve_setup_stubs(arch, work));
            stdfs::path updater = stubs.first;
            stdfs::path launcher = stubs.second;
            const std::string launcher_stem = fs::to_utf8(fs::from_utf8(entry).stem());
            json setup = {{"app_id", cfg.app_id},
                          {"name", cfg.app_name.empty() ? art_name : cfg.app_name},
                          {"version", version.to_string()},
                          {"publisher", cfg.publisher},
                          {"channel", cfg.channel},
                          {"source_url", cfg.repository_url},
                          {"icon", effective_icon},
                          {"launcher", launcher_stem}};
            if (!cli_entry.empty()) {
                setup["cli_name"] = cli_name;
                setup["cli_entry"] = cli_entry;
            }
            if (!url_schemes.empty()) {
                setup["url_schemes"] = url_schemes;
            }
            setup["allow_custom_dir"] = allow_custom_install_dir;
            if (!default_install_dir.empty()) {
                setup["default_install_dir"] = default_install_dir;
            }
            DIST_TRY(fs::write_file_atomic(work / "setup.json", setup.dump(2)));
            DIST_TRY(fs::write_file_atomic(work / "root.json", root_text));
            const std::string setup_name = base + (os == "windows" ? "-setup.exe" : "-setup");
            const std::string launcher_entry = os == "windows" ? "distributor-launcher.exe" : "distributor-launcher";

#if defined(_WIN32)
            if (os == "windows") {
                const stdfs::path updater_patched = work / "distributor-updater-patched.exe";
                const stdfs::path launcher_patched = work / "distributor-launcher-patched.exe";
                DIST_TRY(fs::copy_file(updater, updater_patched, true));
                DIST_TRY(fs::copy_file(launcher, launcher_patched, true));

                const std::string display_name = cfg.app_name.empty() ? art_name : cfg.app_name;
                stdfs::path ico_path;
                if (!effective_icon.empty() && ends_with_ci(effective_icon, ".ico")) {
                    for (const auto& cand : {effective_input / fs::from_utf8(effective_icon),
                                             project_path(cfg, effective_icon), fs::from_utf8(effective_icon)}) {
                        if (stdfs::is_regular_file(cand, ec)) {
                            ico_path = cand;
                            break;
                        }
                    }
                }

                package::PeResourcePatch up_patch;
                up_patch.product_name = display_name;
                up_patch.company_name = cfg.publisher;
                up_patch.file_description = display_name + " Setup";
                up_patch.file_version = version.to_string();
                up_patch.internal_name = art_name + "-setup";
                up_patch.original_filename = setup_name;
                up_patch.icon_ico = ico_path;
                // Automatically extract the app's compiled PE icon from the main entry .exe
                // when no explicit .ico file was supplied (standard for Flutter/CMake Windows apps).
                up_patch.icon_from_exe = effective_input / fs::from_utf8(entry);
                DIST_TRY(package::patch_pe_resources(updater_patched, up_patch));

                package::PeResourcePatch ln_patch = up_patch;
                ln_patch.file_description = display_name;
                ln_patch.internal_name = launcher_stem;
                ln_patch.original_filename = launcher_stem + ".exe";
                DIST_TRY(package::patch_pe_resources(launcher_patched, ln_patch));

                if (do_sign) {
                    DIST_TRY(maybe_os_sign(launcher_patched, false));
                }
                updater = updater_patched;
                launcher = launcher_patched;
            }
#endif

            std::vector<package::BundleFile> payload = {
                {"setup.json", work / "setup.json", false},
                {"root.json", work / "root.json", false},
                {"app.distpkg", pkg_file, false},
                {launcher_entry, launcher, true}};
            if (!cli_entry.empty()) {
                DIST_ASSIGN(const stdfs::path cli_shim, resolve_cli_shim_stub(arch, work));
                const std::string shim_entry =
                    os == "windows" ? (std::string(core::cli_shim_basename) + ".exe")
                                    : std::string(core::cli_shim_basename);
                payload.push_back({shim_entry, cli_shim, true});
            }
            const stdfs::path setup_file = out_dir / fs::from_utf8(setup_name);
            DIST_ASSIGN(const auto loc, package::create_bundle(updater, payload, setup_file));
            (void)fs::remove_all(work);
            DIST_TRY(maybe_os_sign(setup_file, false));
            package::PackResult r;
            r.file = setup_file;
            DIST_ASSIGN(const auto digest, crypto::sha256_file(r.file));
            r.sha256 = crypto::hex(digest);
            std::error_code sz_ec;
            r.size = stdfs::file_size(r.file, sz_ec);
            if (sz_ec) r.size = loc.payload_offset + loc.payload_size + package::bundle_footer_size;
            add_artifact("setup", r);
        }
#if defined(__APPLE__)
        if (os == "macos") {
            const stdfs::path app_bundle = find_app_bundle_in(effective_input);
            const std::string display_name = cfg.app_name.empty() ? art_name : cfg.app_name;
            if (has_fmt("dmg")) {
                const stdfs::path dmg = out_dir / fs::from_utf8(base + ".dmg");
                stdfs::path mac_icns;
                if (!effective_icon.empty() && ends_with_ci(effective_icon, ".icns")) {
                    for (const auto& cand : {effective_input / fs::from_utf8(effective_icon),
                                             project_path(cfg, effective_icon), fs::from_utf8(effective_icon)}) {
                        if (stdfs::is_regular_file(cand, ec)) {
                            mac_icns = cand;
                            break;
                        }
                    }
                }
                DIST_TRY(platform::macos::create_dmg(app_bundle, dmg, display_name, mac_icns));
                DIST_TRY(maybe_os_sign(dmg));
                DIST_ASSIGN(const auto digest, crypto::sha256_file(dmg));
                const auto sz = stdfs::file_size(dmg, ec);
                c.info(std::format("  {:8} {} ({} bytes)", "dmg", fs::to_utf8(dmg.filename()), sz));
                c.artifacts.push_back({{"kind", "dmg"},
                                       {"os", os},
                                       {"arch", arch},
                                       {"path", fs::to_utf8(dmg)},
                                       {"size", sz},
                                       {"sha256", crypto::hex(digest)}});
            }
            if (has_fmt("pkg")) {
                const stdfs::path pkg_out = out_dir / fs::from_utf8(base + ".pkg");
                DIST_TRY(platform::macos::create_pkg(app_bundle, pkg_out, cfg.app_id, version.to_string(), cli_name,
                                                     cli_entry, display_name));
                DIST_TRY(maybe_os_sign(pkg_out));
                DIST_ASSIGN(const auto digest, crypto::sha256_file(pkg_out));
                const auto sz = stdfs::file_size(pkg_out, ec);
                c.info(std::format("  {:8} {} ({} bytes)", "pkg", fs::to_utf8(pkg_out.filename()), sz));
                c.artifacts.push_back({{"kind", "pkg"},
                                       {"os", os},
                                       {"arch", arch},
                                       {"path", fs::to_utf8(pkg_out)},
                                       {"size", sz},
                                       {"sha256", crypto::hex(digest)}});
            }
        }
#endif
        if (os == "linux") {
            package::LinuxPackageOptions lo;
            lo.input_dir = effective_input;
            lo.app_id = cfg.app_id;
            lo.app_name = cfg.app_name;
            lo.summary = cfg.app_name.empty() ? cfg.app_id : cfg.app_name;
            lo.maintainer = cfg.publisher;
            lo.version = version;
            lo.arch = arch;
            lo.entry = entry;
            lo.icon = effective_icon;
            lo.cli_name = cli_name;
            lo.cli_entry = cli_entry;
            lo.url_schemes = url_schemes;
            lo.zstd = zstd;
            lo.mtime = mtime;
            auto add_linux_art = [&](std::string kind, const package::LinuxPackageResult& lr) {
                c.info(std::format("  {:8} {} ({} bytes)", kind, fs::to_utf8(lr.file.filename()), lr.size));
                c.artifacts.push_back({{"kind", kind},
                                       {"os", os},
                                       {"arch", arch},
                                       {"path", fs::to_utf8(lr.file)},
                                       {"size", lr.size},
                                       {"sha256", lr.sha256}});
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
                DIST_ASSIGN(const auto r,
                            package::create_squashfs({effective_input, out_dir / fs::from_utf8(base + ".sqfs"),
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
    }
    c.result["output_dir"] = fs::to_utf8(out_dir);
    c.result["version"] = version.to_string();
    c.result["archs"] = archs;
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
        std::ranges::sort(packages);
        std::ranges::sort(deltas);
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
    if (auto nu = c.args.value("notes-url")) rel.notes_url = *nu;
    if (auto min = c.args.value("min-app-version")) rel.min_app_version = *min;
    if (auto min_os = c.args.value("min-os-version")) rel.min_os_version = *min_os;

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
    // 3. Channel metadata and signed manifest.json last: clients never see a release before its files.
    const std::string payload = package::serialize_release_index(idx);
    DIST_TRY(fs::write_file_atomic(repo / fs::from_utf8("release." + cfg.channel + ".json"),
                                   package::sign_envelope(package::payload_type_release, payload, {&release_key})));

    // Emit signed server manifest.json for the newest release on this channel
    // (contains version, download_url, sha256, Ed25519 signature per OS/arch).
    if (!idx.releases.empty()) {
        const auto& latest = idx.releases.front();
        package::ServerManifest sm;
        sm.app_id = cfg.app_id;
        sm.channel = cfg.channel;
        sm.version = latest.version;
        sm.published = latest.published;
        sm.expires = idx.expires;
        sm.mandatory = latest.mandatory;
        sm.notes = latest.notes;
        sm.notes_url = latest.notes_url;
        sm.min_app_version = latest.min_app_version;
        sm.min_os_version = latest.min_os_version;
        for (const auto& art : latest.artifacts) {
            if (art.kind != package::ArtifactKind::full) continue;
            const std::string key = std::format("{}-{}", art.os, art.arch);
            package::ServerManifestPlatform p;
            p.download_url = art.url;
            p.sha256 = art.sha256;
            p.size = art.size;
            p.in_app_install = true;
            package::sign_server_manifest_platform(sm, key, p, release_key);
            sm.platforms[key] = std::move(p);
        }
        for (const auto& [ext_plat, ext_url] : cfg.external_platforms) {
            package::ServerManifestPlatform p;
            p.download_url = ext_url;
            p.in_app_install = false;
            package::sign_server_manifest_platform(sm, ext_plat, p, release_key);
            sm.platforms[ext_plat] = std::move(p);
        }
        const std::string sm_text = package::serialize_server_manifest(sm);
        if (cfg.channel == "stable") {
            DIST_TRY(fs::write_file_atomic(repo / "manifest.json", sm_text));
        } else {
            DIST_TRY(fs::write_file_atomic(repo / fs::from_utf8("manifest." + cfg.channel + ".json"), sm_text));
            std::error_code manifest_ec;
            if (!stdfs::exists(repo / "manifest.json", manifest_ec)) {
                DIST_TRY(fs::write_file_atomic(repo / "manifest.json", sm_text));
            }
        }
    }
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
    for (auto it = stdfs::directory_iterator(repo, ec); !ec && it != stdfs::directory_iterator(); it.increment(ec)) {
        const std::string n = fs::to_utf8(it->path().filename());
        if (n == "manifest.json" || (n.starts_with("manifest.") && n.ends_with(".json"))) {
            DIST_TRY(fs::copy_file(it->path(), dest / it->path().filename(), false));
        }
    }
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
    if (!m.url_schemes.empty()) {
        c.info(std::format("  schemes   {}", package::join_url_schemes(m.url_schemes)));
    }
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
    if (auto r = c.args.value("install-dir")) return core::Layout{fs::from_utf8(*r)};
    std::string app_id;
    if (auto id = c.args.value("app-id")) {
        app_id = *id;
    } else if (auto cfg = config_for(c)) {
        app_id = cfg->app_id;
    } else {
        return fail(Errc::invalid_argument, "pass --app-id or --install-root / --install-dir");
    }
    if (auto found = core::discover_installed_root(app_id)) return core::Layout{*found};
    DIST_ASSIGN(const auto root, core::default_install_root(app_id));
    return core::Layout{root};
}

Result<> cmd_install(Context& c) {
    if (c.args.positional().empty()) return fail(Errc::invalid_argument, "usage: distributor install <setup|package.distpkg>");
    const stdfs::path input = fs::from_utf8(c.args.positional().front());
    const auto explicit_root = c.args.value("install-root") ? c.args.value("install-root") : c.args.value("install-dir");
    DIST_ASSIGN(const auto bundle, package::find_bundle(input));
    if (bundle) {
        process::SpawnOptions o;
        o.executable = stdfs::absolute(input);
        if (explicit_root) o.args = {"--root", *explicit_root};
        if (c.quiet) o.args.emplace_back("--quiet");
        if (c.args.flag("yes")) o.args.emplace_back("--yes");
        if (c.args.flag("no-desktop")) o.args.emplace_back("--no-desktop");
        if (c.args.flag("no-cli")) o.args.emplace_back("--no-cli");
        if (c.args.flag("no-url-schemes")) o.args.emplace_back("--no-url-schemes");
        if (auto cld = c.args.value("cli-link-dir")) {
            o.args.emplace_back("--cli-link-dir");
            o.args.emplace_back(*cld);
        }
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
    if (explicit_root) o.install_root = fs::from_utf8(*explicit_root);
    o.channel = c.args.value("channel").value_or("stable");
    o.source_url = c.args.value("source").value_or("");
    DIST_ASSIGN(o.launcher_binary, find_stub(c, "distributor-launcher"));
    DIST_ASSIGN(o.updater_binary, find_stub(c, "distributor-updater"));
    o.install_cli = !c.args.flag("no-cli");
    if (auto cld = c.args.value("cli-link-dir")) o.cli_link_dir = fs::from_utf8(*cld);
    if (o.install_cli) {
        if (auto ce = c.args.value("cli-entry")) o.cli_entry = *ce;
        if (auto cn = c.args.value("cli-name")) o.cli_name = *cn;
        if (!o.cli_entry.empty()) {
            if (auto sh = c.args.value("cli-shim")) {
                o.cli_shim_binary = fs::from_utf8(*sh);
            } else {
                DIST_ASSIGN(o.cli_shim_binary, find_stub(c, core::cli_shim_basename));
            }
        }
    }
    if (c.args.flag("no-url-schemes")) {
        o.url_schemes = std::vector<std::string>{};
    } else if (auto us = c.args.values("url-scheme"); !us.empty()) {
        DIST_ASSIGN(auto parsed_schemes, parse_url_scheme_args(us));
        o.url_schemes = std::move(parsed_schemes);
    }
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
    o.cli_name = s.cli_name;
    o.cli_entry = s.cli_entry;
    o.icon = s.icon;
    o.publisher = s.publisher;
    if (!s.url_schemes.empty()) o.url_schemes = s.url_schemes;
    if (auto l = find_stub(c, "distributor-launcher")) o.launcher_binary = *l;
    if (!s.cli_entry.empty()) {
        if (auto sh = find_stub(c, core::cli_shim_basename)) o.cli_shim_binary = *sh;
    }
    if (auto u = find_stub(c, "distributor-updater")) o.updater_binary = *u;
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
        const std::string delta_prefix = cli::default_artifact_name(
            to_m.app_id, to_m.app_name.empty() ? cfg.app_name : to_m.app_name,
            c.args.value("artifact-name").value_or(cfg.artifact_name));
        out_file = to_pkg.parent_path() /
                   fs::from_utf8(std::format("{}-{}-from-{}-{}-{}.distdelta", delta_prefix, to_m.version.to_string(),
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

Result<> cmd_sign(Context& c) {
    if (c.args.positional().empty()) {
        return fail(Errc::invalid_argument,
                    "usage: distributor sign <artifact> [--platform macos|windows] [--notarize] [--dry-run]");
    }
    const stdfs::path target = fs::from_utf8(c.args.positional().front());
    std::optional<cli::Config> cfg_opt;
    if (auto loaded = config_for(c); loaded) cfg_opt = std::move(*loaded);
    const std::string plat = c.args.value("platform").value_or(std::string(platform::current_os()));

    std::vector<package::CodeSignCommand> plan;
    if (plat == "macos") {
        auto mo = make_mac_sign_options(c, cfg_opt, c.args.flag("notarize"));
        mo.notarize = c.args.flag("notarize");
        DIST_ASSIGN(plan, package::plan_macos_sign(target, mo));
    } else if (plat == "windows") {
        const auto wo = make_win_sign_options(c, cfg_opt);
        DIST_ASSIGN(plan, package::plan_windows_sign(target, wo));
    } else {
        return fail(Errc::unsupported,
                    "OS code signing is only for macos (codesign/notarytool/stapler) or windows (signtool); "
                    "Linux packages are already signed with Ed25519 DSSE by `distributor package`");
    }

    json steps = json::array();
    for (const auto& step : plan) {
        c.info(std::format("  {} ({})", step.description, step.executable));
        steps.push_back({{"description", step.description}, {"executable", step.executable}, {"args", step.args}});
    }
    c.result = {{"platform", plat}, {"target", fs::to_utf8(target)}, {"steps", steps}};
    return package::execute_sign_plan(plan, c.logger, c.dry_run);
}

Result<> cmd_rotate_key(Context& c) {
    DIST_ASSIGN(const cli::Config cfg, config_for(c));
    const stdfs::path root_key_path = project_path(cfg, cfg.root_key);
    const stdfs::path release_key_path = project_path(cfg, cfg.release_key);
    const stdfs::path root_meta_path = project_path(cfg, cfg.root_metadata);
    std::string old_root_text;
    DIST_ASSIGN(const package::Root old_root, load_root_metadata(root_meta_path, old_root_text));
    DIST_ASSIGN(const crypto::SecretKey old_root_key, load_key(root_key_path, "root"));

    const bool rotate_root = c.args.flag("rotate-root");
    const int days = cfg.root_expiry_days;

    if (c.dry_run) {
        c.info(std::format("would rotate {} and write root.json v{}", rotate_root ? "root+release keys" : "release key",
                           old_root.version + 1));
        return {};
    }

    DIST_ASSIGN(auto new_release_key, crypto::SecretKey::generate());
    std::optional<crypto::SecretKey> new_root_key;
    if (rotate_root) {
        DIST_ASSIGN(auto rk, crypto::SecretKey::generate());
        new_root_key = std::move(rk);
    }

    const crypto::PublicKey next_root_pk = new_root_key ? new_root_key->public_key() : old_root_key.public_key();
    const crypto::PublicKey next_rel_pk = new_release_key.public_key();
    const std::string rid = crypto::key_id(next_root_pk);
    const std::string lid = crypto::key_id(next_rel_pk);

    package::Root next;
    next.version = old_root.version + 1;
    next.app_id = old_root.app_id;
    next.expires = platform::unix_now() + static_cast<std::int64_t>(days) * 86400;
    next.keys = {{rid, next_root_pk}, {lid, next_rel_pk}};
    next.root = {{rid}, 1};
    next.release = {{lid}, 1};

    std::vector<const crypto::SecretKey*> signers = {&old_root_key};
    if (new_root_key) signers.push_back(&*new_root_key);
    const std::string next_env =
        package::sign_envelope(package::payload_type_root, package::serialize_root(next), signers);
    // Self-verify rotation chain before overwriting keys on disk.
    DIST_TRY(package::verify_next_root(old_root, next_env));

    const stdfs::path key_dir = root_meta_path.parent_path();
    const stdfs::path backup_dir = key_dir / std::format("v{}-backup", old_root.version);
    DIST_TRY(fs::create_directories(backup_dir));
    (void)fs::set_permissions(backup_dir, 0700);
    DIST_TRY(fs::copy_file(root_meta_path, backup_dir / "root.json", false));
    std::error_code ec;
    if (stdfs::exists(release_key_path, ec)) {
        DIST_TRY(fs::copy_file(release_key_path, backup_dir / "release.key", false));
        stdfs::remove(release_key_path, ec);
    }
    DIST_TRY(package::write_secret_key(release_key_path, {"release", std::move(new_release_key)}));
    DIST_TRY(package::write_public_key(key_dir / "release.pub", next_rel_pk, "release"));
    if (new_root_key) {
        DIST_TRY(fs::copy_file(root_key_path, backup_dir / "root.key", false));
        stdfs::remove(root_key_path, ec);
        DIST_TRY(package::write_secret_key(root_key_path, {"root", std::move(*new_root_key)}));
        DIST_TRY(package::write_public_key(key_dir / "root.pub", next_root_pk, "root"));
    }
    DIST_TRY(fs::write_file_atomic(root_meta_path, next_env));
    c.info(std::format("rotated keys -> root.json v{} (previous keys backed up in {})", next.version,
                       fs::to_utf8(backup_dir)));
    c.result = {{"root_version", next.version}, {"root_key_id", rid}, {"release_key_id", lid}};
    return {};
}

void print_help() {
    std::puts(R"(distributor - native application packaging, release and update tool

Usage: distributor <command> [options]

Project
  init        create distributor.yaml           --app-id ID --name NAME [--force]
  doctor      check environment and configuration
  keygen      create root/release signing keys and root.json   [--dir keys]
  rotate-key  rotate release/root keys (chained root.json N->N+1) [--rotate-root]
  build       run the configured build provider (flutter, cmake, custom)

Packaging and release
  lipo        merge arm64 + x64 macOS Mach-O binaries or .app bundles into a Universal Binary
              --arm64 PATH --x64 PATH --out PATH [--on-conflict fail|arm64|x64] [--sign] [--notarize]
  package     create .distpkg, setup, tar.zst, zip, deb, rpm, sqfs, appimage, dmg, pkg
              [--target OS] [--arch arm64|x64|universal|all]... [--input DIR]
              [--input-arm64 DIR] [--input-x64 DIR] [--input-universal DIR]
              [--artifact-name NAME] [--cli-entry PATH] [--cli-name NAME] [--no-cli]
              [--url-scheme SCHEME]... [--no-url-schemes]
              [--default-install-dir PATH] [--no-custom-dir]
              [--version V] [--format F]... [--sign] [--notarize] [--out DIR]
  sign        OS-sign & verify an artifact (macOS codesign+notarytool+stapler / Windows signtool)
              <artifact> [--platform macos|windows] [--identity ID] [--installer-identity ID]
              [--notarize] [--notary-profile P | --notary-key F --notary-key-id K --notary-issuer I]
  release     add packages/deltas to repo, sign release.<ch>.json and manifest.json
              [--channel C] [--delta FILE] [--notes TEXT] [--mandatory] [--repo DIR]
  publish     copy a verified repository (including manifest.json) to its destination (provider: local)
  delta       create a signed binary delta (.distdelta) between two .distpkg files
              --from <old.distpkg> --to <new.distpkg> [--out FILE]

Inspection
  inspect     show a package manifest (verifies the signature)  <pkg> [--root-metadata F]
  verify      verify signature and every file of a package       <pkg> [--root-metadata F]

Installation (for testing and administration)
  install     install from a setup executable or a .distpkg     <file> [--install-dir DIR]
  uninstall   remove an installation                             [--app-id ID|--install-dir DIR]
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
        {"init", cmd_init},       {"doctor", cmd_doctor},   {"keygen", cmd_keygen},       {"rotate-key", cmd_rotate_key},
        {"build", cmd_build},     {"lipo", cmd_lipo},       {"package", cmd_package},     {"sign", cmd_sign},
        {"release", cmd_release}, {"publish", cmd_publish}, {"inspect", cmd_inspect},     {"verify", cmd_verify},
        {"install", cmd_install}, {"uninstall", cmd_uninstall}, {"rollback", cmd_rollback}, {"repair", cmd_repair},
        {"delta", cmd_delta},
    };
    const auto it = commands.find(command);
    if (it == commands.end()) {
        std::fprintf(stderr, "error: unknown command '%s' (see distributor --help)\n", command.c_str());
        return exit_usage;
    }
    const tools::Args args(argc, argv, 2,
                           {"json", "dry-run", "verbose", "quiet", "help", "force", "mandatory", "no-desktop", "keep-desktop",
                            "no-cli", "no-url-schemes", "no-custom-dir", "yes", "non-interactive", "sign", "notarize",
                            "no-spctl", "rotate-root", "allow-arch-only", "keep-signatures"});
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
