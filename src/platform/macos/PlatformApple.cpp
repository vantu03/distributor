// SPDX-License-Identifier: MIT
// macOS platform helpers: atomic .app bundle replacement via renamex_np
// (RENAME_SWAP) and official system tool wrappers (hdiutil, pkgbuild,
// codesign, ditto) — zero third-party macOS packagers required.
// Compiled on Apple targets only; source-reviewed on Linux hosts.
#if defined(__APPLE__)

#include "foundation/Error.hpp"
#include "foundation/Fs.hpp"
#include "foundation/Process.hpp"

#include <cstdio>
#include <filesystem>
#include <sys/attr.h>
#include <sys/stat.h>

namespace distributor::platform::macos {

namespace stdfs = std::filesystem;

// Atomically swaps `staged_app` with `installed_app` on the same APFS/HFS+
// volume (Sparkle SUFileManager strategy). The previous bundle ends up at
// `staged_app` so callers can preserve it as a rollback backup.
Result<> swap_app_bundle(const stdfs::path& staged_app, const stdfs::path& installed_app) {
    if (::renamex_np(staged_app.c_str(), installed_app.c_str(), RENAME_SWAP) != 0) {
        return fail_last_os_error("renamex_np(RENAME_SWAP) " + fs::to_utf8(installed_app));
    }
    return {};
}

// Removes com.apple.quarantine on a staged, signature-verified bundle before
// swap so Gatekeeper does not re-translocate it after an in-app update.
Result<> clear_quarantine(const stdfs::path& app_bundle) {
    process::SpawnOptions o;
    o.executable = "/usr/bin/xattr";
    o.args = {"-dr", "com.apple.quarantine", app_bundle.string()};
    auto rc = process::run(o);
    if (!rc) return std::unexpected(rc.error());
    return {};
}

// Verifies a macOS code signature using Apple's official codesign tool.
Result<> verify_codesign(const stdfs::path& app_bundle) {
    process::SpawnOptions o;
    o.executable = "/usr/bin/codesign";
    o.args = {"--verify", "--deep", "--strict", app_bundle.string()};
    DIST_ASSIGN(const int rc, process::run(o));
    if (rc != 0) return fail(Errc::signature_invalid, "codesign verification failed for " + fs::to_utf8(app_bundle));
    return {};
}

// Creates a compressed UDZO disk image (.dmg) using system /usr/bin/hdiutil.
Result<> create_dmg(const stdfs::path& app_bundle, const stdfs::path& output_dmg, std::string_view volume_name) {
    process::SpawnOptions o;
    o.executable = "/usr/bin/hdiutil";
    o.args = {"create", "-volname", std::string(volume_name), "-srcfolder", app_bundle.string(), "-ov", "-format",
              "UDZO", output_dmg.string()};
    DIST_ASSIGN(const int rc, process::run(o));
    if (rc != 0) return fail(Errc::state, "hdiutil create failed");
    return {};
}

// Creates a component installer (.pkg) using system /usr/bin/pkgbuild.
Result<> create_pkg(const stdfs::path& app_bundle, const stdfs::path& output_pkg, std::string_view app_id,
                    std::string_view version) {
    process::SpawnOptions o;
    o.executable = "/usr/bin/pkgbuild";
    o.args = {"--component", app_bundle.string(), "--install-location", "/Applications", "--identifier",
              std::string(app_id), "--version", std::string(version), output_pkg.string()};
    DIST_ASSIGN(const int rc, process::run(o));
    if (rc != 0) return fail(Errc::state, "pkgbuild failed");
    return {};
}

}  // namespace distributor::platform::macos

#endif
