// SPDX-License-Identifier: MIT
#include "core/Update.hpp"

#include "foundation/Crypto.hpp"
#include "foundation/Process.hpp"
#include "package/Delta.hpp"
#include "package/Package.hpp"

#include <algorithm>
#include <format>

namespace distributor::core {

namespace {

constexpr std::size_t max_metadata_bytes = 16u << 20;
constexpr int max_root_rotations_per_check = 32;

bool is_missing(const Error& e) {
    return e.code == Errc::not_found || (e.code == Errc::http_status && (e.native == 404 || e.native == 403));
}

}  // namespace

std::string repository_file(std::string_view base, std::string_view relative) {
    std::string b(base);
    if (!b.empty() && b.back() != '/') b.push_back('/');
    return net::resolve_url(b, relative);
}

void UpdateClient::log(LogLevel level, std::string_view message) const {
    if (options_.logger) options_.logger->log(level, message);
}

Result<std::unique_ptr<UpdateClient>> UpdateClient::open(const ClientOptions& options) {
    DIST_TRY(crypto::initialize());
    Layout layout;
    if (options.install_root) {
        layout.root = *options.install_root;
    } else if (auto env_root = platform::env("DISTRIBUTOR_INSTALL_ROOT"); env_root && !env_root->empty()) {
        layout.root = fs::from_utf8(*env_root);
    } else {
        DIST_ASSIGN(const auto exe, process::current_executable());
        DIST_ASSIGN(layout, discover_layout(exe));
    }
    DIST_TRY(load_state(layout));  // fail early with not_installed
    return std::unique_ptr<UpdateClient>(new UpdateClient(std::move(layout), options));
}

std::string UpdateClient::source_url(const InstallState& s) const {
    return options_.source_url ? *options_.source_url : s.source_url;
}

std::string UpdateClient::channel(const InstallState& s) const {
    return options_.channel ? *options_.channel : s.channel;
}

Result<InstallInfo> UpdateClient::info() const {
    DIST_ASSIGN(const InstallState s, load_state(layout_));
    InstallInfo i;
    i.app_id = s.app_id;
    i.app_name = s.app_name;
    i.version = s.current;
    i.channel = channel(s);
    i.os = s.os;
    i.arch = s.arch;
    i.root = layout_.root;
    i.source_url = source_url(s);
    i.pending = s.pending;
    i.in_trial = s.trial && s.trial->version == s.current;
    i.last_known_good = s.last_known_good;
    i.self_update_supported = s.install_kind == "distributor";
    i.last_error = s.last_error;
    return i;
}

Result<package::Root> UpdateClient::refresh_root(const CancelToken& cancel, const std::string& base) {
    DIST_ASSIGN(const std::string trusted_text, fs::read_file(layout_.root_metadata(), 1u << 20));
    DIST_ASSIGN(package::Root root, package::verify_initial_root(trusted_text));
    net::Request req;
    req.allow_insecure_http = options_.allow_insecure_http;
    for (int i = 0; i < max_root_rotations_per_check; ++i) {
        req.url = repository_file(base, std::format("root/{}.root.json", root.version + 1));
        auto next_text = net::fetch(req, 1u << 20, cancel);
        if (!next_text) {
            if (is_missing(next_text.error())) break;
            return rethrow(next_text.error(), "fetch root rotation");
        }
        DIST_ASSIGN(package::Root next, package::verify_next_root(root, *next_text));
        DIST_TRY(fs::write_file_atomic(layout_.root_metadata(), *next_text));
        log(LogLevel::info, std::format("trusted root rotated to version {}", next.version));
        root = std::move(next);
    }
    // Freeze-attack protection: the final trusted root must be current.
    DIST_TRY(package::check_not_expired(root.expires, platform::unix_now(), "trusted root metadata"));
    return root;
}

Result<UpdateInfo> UpdateClient::check(const CancelToken& cancel) {
    const std::scoped_lock guard(mutex_);
    DIST_ASSIGN(InstallState s, load_state(layout_));
    if (s.install_kind != "distributor") {
        return fail(Errc::unsupported, "updates for this installation are managed by " + s.install_kind);
    }
    const std::string base = source_url(s);
    if (base.empty()) return fail(Errc::invalid_argument, "no release repository URL is configured");
    const std::string ch = channel(s);
    if (!package::is_valid_channel(ch)) return fail(Errc::invalid_argument, "invalid channel " + ch);

    DIST_ASSIGN(const package::Root root, refresh_root(cancel, base));
    net::Request req;
    req.allow_insecure_http = options_.allow_insecure_http;
    req.url = repository_file(base, std::format("release.{}.json", ch));
    log(LogLevel::debug, "fetching " + req.url);
    DIST_ASSIGN(const std::string envelope, net::fetch(req, max_metadata_bytes, cancel));
    package::ReleaseIndexExpectations expect{s.app_id, ch, platform::unix_now(), s.release_metadata_version};
    DIST_ASSIGN(const package::ReleaseIndex index, package::verify_release_index(root, envelope, expect));

    {
        // Persist anti-rollback watermarks.
        DIST_ASSIGN(auto lock, lock_state(layout_));
        DIST_ASSIGN(InstallState fresh, load_state(layout_));
        bool dirty = false;
        if (index.version > fresh.release_metadata_version) {
            fresh.release_metadata_version = index.version;
            dirty = true;
        }
        if (root.version > fresh.root_version) {
            fresh.root_version = root.version;
            dirty = true;
        }
        if (dirty) DIST_TRY(save_state(layout_, fresh));
        s = std::move(fresh);
    }

    DIST_ASSIGN(const Version current, Version::parse(s.current));
    UpdateInfo info;
    info.metadata_version = index.version;
    bool mandatory_in_between = false;
    for (const auto& rel : index.releases) {  // sorted newest first
        if (rel.version <= current) break;
        const std::string v = rel.version.to_string();
        if (rel.mandatory) mandatory_in_between = true;
        if (std::ranges::find(s.blocked, v) != s.blocked.end()) {
            log(LogLevel::info, "skipping blocked version " + v);
            continue;
        }
        if (!rel.min_app_version.empty()) {
            auto min = Version::parse(rel.min_app_version);
            if (!min || current < *min) {
                log(LogLevel::info, std::format("{} requires at least {}; skipping", v, rel.min_app_version));
                continue;
            }
        }
        const auto art = std::ranges::find_if(rel.artifacts, [&](const package::Artifact& a) {
            return a.kind == package::ArtifactKind::full && a.os == s.os && a.arch == s.arch;
        });
        if (art == rel.artifacts.end()) continue;
        info.available = true;
        info.version = v;
        info.notes = rel.notes;
        info.notes_url = rel.notes_url;
        info.artifact = *art;
        info.artifact.url = net::resolve_url(req.url, art->url);
        info.download_size = art->size;
        const auto delta = std::ranges::find_if(rel.artifacts, [&](const package::Artifact& a) {
            return a.kind == package::ArtifactKind::delta && a.os == s.os && a.arch == s.arch &&
                   a.from_version == s.current;
        });
        if (delta != rel.artifacts.end() && delta->size < art->size) {
            package::Artifact resolved = *delta;
            resolved.url = net::resolve_url(req.url, delta->url);
            info.delta_artifact = std::move(resolved);
            info.using_delta = true;
            info.download_size = info.delta_artifact->size;
        }
        break;
    }
    info.mandatory = info.available && mandatory_in_between;
    log(LogLevel::info, info.available ? "update available: " + info.version : "no update available");
    return info;
}

Result<> UpdateClient::download(const UpdateInfo& update, const ProgressFn& progress, const CancelToken& cancel) {
    if (!update.available) return fail(Errc::invalid_argument, "no update to download");
    DIST_ASSIGN(const Version target, Version::parse(update.version));
    auto update_lock = fs::FileLock::try_acquire(layout_.update_lock());
    if (!update_lock) {
        if (update_lock.error().code == Errc::busy) return fail(Errc::busy, "another update operation is in progress");
        return std::unexpected(update_lock.error());
    }
    DIST_ASSIGN(const InstallState s, load_state(layout_));
    const std::string v = target.to_string();
    std::error_code ec;
    if (s.pending == v && stdfs::is_directory(layout_.version_dir(v), ec)) {
        if (progress) progress(update.download_size, update.download_size);
        return {};  // already staged
    }
    if (v == s.current) return fail(Errc::state, "version " + v + " is already installed");

    DIST_TRY(fs::create_directories(layout_.cache_dir()));
    DIST_TRY(fs::create_directories(layout_.versions_dir()));
    DIST_ASSIGN(const std::string root_text, fs::read_file(layout_.root_metadata(), 1u << 20));
    DIST_ASSIGN(const package::Root root, package::verify_initial_root(root_text));
    const stdfs::path staging = fs::temp_sibling(layout_.version_dir(v), "staging");
    package::ExpectedIdentity expect{s.app_id, s.os, s.arch, target};

    auto download_and_verify = [&](const package::Artifact& art, std::string_view suffix,
                                   stdfs::path& out_verified) -> Result<> {
        const std::string base_name = std::format("{}-{}-{}-{}-{}", s.app_id, v, s.os, s.arch, suffix);
        const stdfs::path partial = layout_.cache_dir() / fs::from_utf8(base_name + ".partial");
        out_verified = layout_.cache_dir() / fs::from_utf8(base_name);
        net::Request req;
        req.url = art.url;
        req.allow_insecure_http = options_.allow_insecure_http;
        log(LogLevel::info, "downloading " + req.url);
        DIST_TRY(net::download(req, partial, art.size, progress, cancel));
        DIST_ASSIGN(fs::File f, fs::File::open(partial, fs::File::Mode::read));
        DIST_ASSIGN(const std::uint64_t size, f.size());
        (void)f.close();
        if (size != art.size) {
            return fail(Errc::corrupt, std::format("downloaded {} bytes, release metadata declares {}", size, art.size));
        }
        DIST_ASSIGN(const auto digest, crypto::sha256_file(partial));
        if (crypto::hex(digest) != art.sha256) {
            (void)fs::remove_all(partial);
            return fail(Errc::hash_mismatch, "downloaded package does not match the signed release metadata");
        }
        return fs::rename_replace(partial, out_verified);
    };

    std::optional<package::Manifest> staged_manifest;
    if (update.delta_artifact) {
        stdfs::path verified_delta;
        auto dr = download_and_verify(*update.delta_artifact, "delta.distdelta", verified_delta);
        if (dr) {
            log(LogLevel::info, std::format("applying delta {} -> {}", s.current, v));
            auto applied = package::apply_delta(verified_delta, layout_.version_dir(s.current), staging, root, expect,
                                                s.current, nullptr, cancel);
            (void)fs::remove_all(verified_delta);
            if (applied) {
                staged_manifest = std::move(*applied);
            } else if (applied.error().code == Errc::cancelled) {
                return std::unexpected(applied.error());
            } else {
                log(LogLevel::warning, "delta apply failed (" + applied.error().describe() + "); falling back to full package");
                (void)fs::remove_all(staging);
            }
        } else if (dr.error().code == Errc::cancelled) {
            return std::unexpected(dr.error());
        } else {
            log(LogLevel::warning, "delta download failed (" + dr.error().describe() + "); falling back to full package");
        }
    }

    if (!staged_manifest) {
        stdfs::path verified;
        DIST_TRY(download_and_verify(update.artifact, "full.distpkg", verified));
        log(LogLevel::info, "verifying and staging " + v);
        DIST_ASSIGN(package::Manifest m, package::extract_package(verified, staging, root, expect, nullptr, cancel));
        (void)fs::remove_all(verified);
        staged_manifest = std::move(m);
    }

    DIST_TRY(fs::create_directories(layout_.state_dir() / "manifests"));
    DIST_TRY(fs::write_file_atomic(layout_.manifest_file(v), package::serialize_manifest(*staged_manifest)));
    const stdfs::path final_dir = layout_.version_dir(v);
    if (stdfs::exists(final_dir, ec)) DIST_TRY(fs::remove_all(final_dir));  // leftover of an interrupted attempt
    if (auto moved = fs::rename_replace(staging, final_dir); !moved) {
        (void)fs::remove_all(staging);
        return moved;
    }
    DIST_TRY(fs::sync_directory(layout_.versions_dir()));

    DIST_ASSIGN(auto lock, lock_state(layout_));
    DIST_ASSIGN(InstallState fresh, load_state(layout_));
    fresh.pending = v;
    fresh.last_error.clear();
    DIST_TRY(save_state(layout_, fresh));
    log(LogLevel::info, "update " + v + " is staged and ready to apply");
    return {};
}

Result<> UpdateClient::apply(const ApplyOptions& options) {
    DIST_ASSIGN(const InstallState s, load_state(layout_));
    if (!s.pending) return fail(Errc::state, "no staged update; call download first");
    std::error_code ec;
    if (!stdfs::is_regular_file(layout_.updater(), ec)) {
        return fail(Errc::not_found, "updater executable is missing: " + fs::to_utf8(layout_.updater()));
    }
    process::SpawnOptions spawn;
    spawn.executable = layout_.updater();
    spawn.detached = true;
    spawn.args = {"apply",
                  "--root",
                  fs::to_utf8(layout_.root),
                  "--wait-pid",
                  std::to_string(process::current_pid()),
                  "--timeout",
                  std::to_string(options.exit_timeout.count())};
    if (options.restart) spawn.args.emplace_back("--restart");
    if (!options.restart_args.empty()) {
        spawn.args.emplace_back("--");
        for (const auto& a : options.restart_args) spawn.args.push_back(a);
    }
    log(LogLevel::info, "handing update " + *s.pending + " to the native updater");
    DIST_TRY(process::spawn(spawn));
    return {};
}

Result<bool> UpdateClient::mark_healthy() {
    DIST_ASSIGN(auto lock, lock_state(layout_));
    DIST_ASSIGN(InstallState s, load_state(layout_));
    // The launcher exports the version it started; fall back to "current".
    const std::string running = platform::env("DISTRIBUTOR_VERSION").value_or(s.current);
    if (!core::mark_healthy(s, running)) return false;
    DIST_TRY(save_state(layout_, s));
    log(LogLevel::info, "version " + running + " marked healthy");
    if (auto ul = fs::FileLock::try_acquire(layout_.update_lock()); ul) collect_garbage(s, layout_);
    return true;
}

Result<std::string> UpdateClient::rollback() {
    DIST_ASSIGN(auto lock, lock_state(layout_));
    DIST_ASSIGN(InstallState s, load_state(layout_));
    DIST_ASSIGN(const std::string from, rollback_to_last_known_good(s, layout_));
    DIST_TRY(save_state(layout_, s));
    log(LogLevel::warning, std::format("rolled back from {} to {}", from, s.current));
    return s.current;
}

}  // namespace distributor::core
