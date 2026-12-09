// SPDX-License-Identifier: MIT
#include "core/Install.hpp"

#include "foundation/Crypto.hpp"
#include "foundation/Fs.hpp"

#include <format>

namespace distributor::core {

namespace {

void log(const std::shared_ptr<Logger>& logger, LogLevel level, std::string_view message) {
    if (logger) logger->log(level, message);
}

Result<> copy_prefix(const stdfs::path& from, const stdfs::path& to, std::uint64_t limit) {
    DIST_ASSIGN(fs::File in, fs::File::open(from, fs::File::Mode::read));
    DIST_ASSIGN(const std::uint64_t size, in.size());
    const std::uint64_t n = limit == 0 ? size : std::min(limit, size);
    const stdfs::path tmp = fs::temp_sibling(to);
    DIST_ASSIGN(fs::File out, fs::File::open(tmp, fs::File::Mode::write_new, true));
    std::vector<std::byte> buffer(1u << 20);
    std::uint64_t left = n;
    while (left > 0) {
        const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(left, buffer.size()));
        DIST_ASSIGN(const std::size_t got, in.read(std::span(buffer).first(want)));
        if (got == 0) return fail(Errc::corrupt, "short read copying " + fs::to_utf8(from));
        DIST_TRY(out.write_all(std::span(buffer).first(got)));
        left -= got;
    }
    DIST_TRY(out.sync());
    DIST_TRY(out.close());
    DIST_TRY(fs::set_permissions(tmp, 0755));
#if defined(_WIN32)
    // A running executable cannot be replaced but can be renamed aside.
    std::error_code ec;
    if (stdfs::exists(to, ec)) {
        const stdfs::path old = fs::temp_sibling(to, "old");
        stdfs::rename(to, old, ec);
    }
#endif
    return fs::rename_replace(tmp, to);
}

}  // namespace

Result<InstallResult> install(const InstallOptions& o, const CancelToken& cancel) {
    DIST_TRY(crypto::initialize());
    DIST_ASSIGN(const package::Root root, package::verify_initial_root(o.root_metadata));
    DIST_TRY(package::check_not_expired(root.expires, platform::unix_now(), "root metadata"));
    DIST_ASSIGN(const package::Manifest manifest, package::read_manifest(o.package, root));
    if (manifest.os != platform::current_os() || manifest.arch != platform::current_arch()) {
        return fail(Errc::incompatible, std::format("package targets {}/{}, this system is {}/{}", manifest.os,
                                                    manifest.arch, platform::current_os(), platform::current_arch()));
    }
    if (!package::is_valid_channel(o.channel)) return fail(Errc::invalid_argument, "invalid channel " + o.channel);

    Layout layout;
    if (o.install_root) {
        layout.root = *o.install_root;
    } else {
        DIST_ASSIGN(layout.root, default_install_root(manifest.app_id));
    }
    const std::string version = manifest.version.to_string();
    log(o.logger, LogLevel::info, std::format("installing {} {} into {}", manifest.app_id, version, fs::to_utf8(layout.root)));

    // Existing installation: only an installation of the same application may
    // be upgraded or repaired in place; anything else is refused.
    std::optional<InstallState> existing;
    std::error_code ec;
    if (stdfs::exists(layout.root, ec)) {
        auto st = load_state(layout);
        if (st) {
            if (st->app_id != manifest.app_id) {
                return fail(Errc::already_exists, "directory contains a different application: " + st->app_id);
            }
            existing = std::move(*st);
        } else if (!stdfs::is_empty(layout.root, ec)) {
            return fail(Errc::already_exists, "install directory is not empty: " + fs::to_utf8(layout.root));
        }
    }

    for (const auto& dir : {layout.root, layout.versions_dir(), layout.state_dir(), layout.trust_dir(), layout.cache_dir(),
                            layout.state_dir() / "manifests"}) {
        DIST_TRY(fs::create_directories(dir));
    }
    DIST_ASSIGN(auto state_lock, lock_state(layout));
    DIST_ASSIGN(auto update_lock, fs::FileLock::try_acquire(layout.update_lock()));

    const stdfs::path final_dir = layout.version_dir(version);
    const bool reuse = existing && existing->current == version && stdfs::is_directory(final_dir, ec) &&
                       package::verify_tree(final_dir, manifest).has_value();
    if (!reuse) {
        const stdfs::path staging = fs::temp_sibling(final_dir, "staging");
        package::ExpectedIdentity expect{manifest.app_id, manifest.os, manifest.arch, manifest.version};
        DIST_TRY(package::extract_package(o.package, staging, root, expect, o.progress, cancel));
        if (stdfs::exists(final_dir, ec)) {
            if (existing && (existing->current == version || existing->last_known_good == version)) {
                // Repair of an active version: move the damaged tree aside first.
                const stdfs::path damaged = fs::temp_sibling(final_dir, "damaged");
                DIST_TRY(fs::rename_replace(final_dir, damaged));
                (void)fs::remove_all(damaged);
            } else {
                DIST_TRY(fs::remove_all(final_dir));
            }
        }
        if (auto moved = fs::rename_replace(staging, final_dir); !moved) {
            (void)fs::remove_all(staging);
            return std::unexpected(moved.error());
        }
        DIST_TRY(fs::sync_directory(layout.versions_dir()));
    }
    DIST_TRY(fs::write_file_atomic(layout.manifest_file(version), package::serialize_manifest(manifest)));

    std::string launcher_name = o.launcher_name;
    if (launcher_name.empty()) {
        launcher_name = fs::to_utf8(fs::from_utf8(manifest.entry).stem());
    }
    if (launcher_name.empty() || launcher_name == updater_basename || launcher_name.find_first_of("/\\") != std::string::npos) {
        return fail(Errc::invalid_argument, "invalid launcher name " + launcher_name);
    }
    if (!o.launcher_binary.empty()) DIST_TRY(copy_prefix(o.launcher_binary, layout.launcher(launcher_name), 0));
    if (!o.updater_binary.empty()) DIST_TRY(copy_prefix(o.updater_binary, layout.updater(), o.updater_binary_size));

    // Trust: a newer trusted root already on disk is never replaced by an
    // older one shipped in an installer.
    bool write_root = true;
    if (auto current_root = fs::read_file(layout.root_metadata(), 1u << 20); current_root) {
        if (auto r = package::verify_initial_root(*current_root); r && r->app_id == root.app_id && r->version > root.version) {
            write_root = false;
        }
    }
    if (write_root) DIST_TRY(fs::write_file_atomic(layout.root_metadata(), o.root_metadata));

    InstallState s = existing.value_or(InstallState{});
    const bool upgraded = existing.has_value() && existing->current != version;
    s.app_id = manifest.app_id;
    s.app_name = manifest.app_name;
    s.channel = o.channel;
    s.os = manifest.os;
    s.arch = manifest.arch;
    s.launcher = launcher_name;
    s.entry = manifest.entry;
    if (!o.source_url.empty() || !existing) s.source_url = o.source_url;
    s.install_kind = "distributor";
    if (upgraded) {
        s.last_known_good = existing->trial ? existing->last_known_good : existing->current;
    } else if (!existing) {
        s.last_known_good = version;
        s.installed_at = platform::unix_now();
    }
    s.current = version;
    s.trial.reset();  // a deliberate (re)installation is trusted as healthy
    s.pending.reset();
    std::erase(s.blocked, version);
    s.root_version = std::max(s.root_version, root.version);
    s.updated_at = platform::unix_now();
    DIST_TRY(save_state(layout, s));
    collect_garbage(s, layout);

    if (o.desktop_integration) {
        integration::DesktopEntry entry;
        entry.app_id = s.app_id;
        entry.name = s.app_name;
        entry.launcher = layout.launcher(launcher_name);
        entry.uninstaller = layout.updater();
        entry.version = version;
        if (!o.icon.empty()) {
            if (auto ok = package::validate_relative_path(o.icon, manifest.os); ok) entry.icon = final_dir / fs::from_utf8(o.icon);
        }
        if (auto size = fs::directory_size(final_dir); size) entry.estimated_size = *size;
        if (auto reg = integration::register_application(entry); !reg) {
            log(o.logger, LogLevel::warning, "desktop integration failed: " + reg.error().describe());
        }
    }
    log(o.logger, LogLevel::info, "installed " + version);
    return InstallResult{layout, version, upgraded};
}

Result<> uninstall(const UninstallOptions& o) {
    DIST_ASSIGN(const InstallState s, load_state(o.layout));
    DIST_ASSIGN(auto lock, lock_state(o.layout));
    auto update_lock = fs::FileLock::try_acquire(o.layout.update_lock());
    if (!update_lock) return fail(Errc::busy, "an update is in progress; try again later");
    if (o.remove_desktop_integration) (void)integration::unregister_application(s.app_id);
    // Delete the commit point first: a half-removed tree is then no longer
    // considered an installation.
    std::error_code ec;
    stdfs::remove(o.layout.state_file(), ec);
    for (const auto& dir : {o.layout.versions_dir(), o.layout.cache_dir(), o.layout.trust_dir()}) {
        DIST_TRY(fs::remove_all(dir));
    }
    stdfs::remove(o.layout.launcher(s.launcher), ec);
#if !defined(_WIN32)
    stdfs::remove(o.layout.updater(), ec);
    lock = {};
    update_lock = fs::FileLock{};
    DIST_TRY(fs::remove_all(o.layout.state_dir()));
    stdfs::remove(o.layout.root, ec);  // only if now empty
#endif
    return {};
}

Result<> verify_installation(const Layout& layout) {
    DIST_ASSIGN(const InstallState s, load_state(layout));
    DIST_ASSIGN(const std::string text, fs::read_file(layout.manifest_file(s.current), 64u << 20));
    DIST_ASSIGN(const package::Manifest m, package::parse_manifest(text));
    return package::verify_tree(layout.version_dir(s.current), m);
}

}  // namespace distributor::core
