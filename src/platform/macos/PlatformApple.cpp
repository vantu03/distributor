// SPDX-License-Identifier: MIT
// macOS platform helpers: atomic .app bundle replacement via renamex_np
// (RENAME_SWAP) and official system tool wrappers (hdiutil, pkgbuild,
// codesign, ditto) — zero third-party macOS packagers required.
// Compiled on Apple targets only; source-reviewed on Linux hosts.
#if defined(__APPLE__)

#include "platform/macos/PlatformApple.hpp"
#include "platform/macos/DsStore.hpp"

#include "foundation/Error.hpp"
#include "foundation/Fs.hpp"
#include "foundation/Process.hpp"

#include <array>
#include <cstdio>
#include <filesystem>
#include <sys/attr.h>
#include <sys/stat.h>
#include <sys/xattr.h>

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

Result<> rollback_app_bundle(const stdfs::path& installed_app, const stdfs::path& backup_app) {
    return swap_app_bundle(backup_app, installed_app);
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

namespace {

std::string xml_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (const char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

std::string disable_bundle_relocation_xml(std::string xml) {
    const std::string key = "<key>BundleIsRelocatable</key>";
    std::size_t pos = 0;
    while ((pos = xml.find(key, pos)) != std::string::npos) {
        pos += key.size();
        const std::size_t true_pos = xml.find("<true/>", pos);
        const std::size_t next_key = xml.find("<key>", pos);
        if (true_pos != std::string::npos && (next_key == std::string::npos || true_pos < next_key)) {
            xml.replace(true_pos, 7, "<false/>");
            pos = true_pos + 8;
        }
    }
    return xml;
}

}  // namespace

Result<> ditto_copy(const stdfs::path& source, const stdfs::path& destination) {
    if (destination.has_parent_path()) DIST_TRY(fs::create_directories(destination.parent_path()));
    process::SpawnOptions o;
    o.executable = "/usr/bin/ditto";
    o.args = {source.string(), destination.string()};
    DIST_ASSIGN(const int rc, process::run(o));
    if (rc != 0) return fail(Errc::io, "ditto copy failed for " + fs::to_utf8(source));
    return {};
}

Result<> create_ditto_zip(const stdfs::path& source, const stdfs::path& output_zip) {
    std::error_code ec;
    stdfs::remove(output_zip, ec);
    process::SpawnOptions o;
    o.executable = "/usr/bin/ditto";
    o.args = {"-c", "-k", "--rsrc", "--keepParent", "--sequesterRsrc", source.string(), output_zip.string()};
    DIST_ASSIGN(const int rc, process::run(o));
    if (rc != 0) return fail(Errc::state, "ditto zip failed for " + fs::to_utf8(source));
    return {};
}

stdfs::path find_app_icns(const stdfs::path& app_bundle) {
    std::error_code ec;
    const stdfs::path res_dir = app_bundle / "Contents" / "Resources";
    if (!stdfs::is_directory(res_dir, ec)) return {};

    // Check CFBundleIconFile in Info.plist first.
    if (auto plist = fs::read_file(app_bundle / "Contents" / "Info.plist", 1u << 20)) {
        const std::string key = "<key>CFBundleIconFile</key>";
        if (const auto kp = plist->find(key); kp != std::string::npos) {
            const auto s1 = plist->find("<string>", kp + key.size());
            const auto s2 = (s1 != std::string::npos) ? plist->find("</string>", s1 + 8) : std::string::npos;
            if (s1 != std::string::npos && s2 != std::string::npos) {
                std::string icon_name = plist->substr(s1 + 8, s2 - (s1 + 8));
                if (!icon_name.empty()) {
                    if (!icon_name.ends_with(".icns")) icon_name += ".icns";
                    const stdfs::path cand = res_dir / fs::from_utf8(icon_name);
                    if (stdfs::is_regular_file(cand, ec)) return cand;
                }
            }
        }
    }
    if (stdfs::is_regular_file(res_dir / "AppIcon.icns", ec)) return res_dir / "AppIcon.icns";
    for (auto it = stdfs::directory_iterator(res_dir, ec); !ec && it != stdfs::directory_iterator();
         it.increment(ec)) {
        if (it->is_regular_file(ec) && it->path().extension() == ".icns") return it->path();
    }
    return {};
}

// Creates a drag-and-drop compressed UDZO disk image (.dmg) containing
// `<App>.app` alongside an `Applications -> /Applications` symlink and volume icon.
Result<> create_dmg(const stdfs::path& app_bundle, const stdfs::path& output_dmg, std::string_view volume_name,
                    const stdfs::path& volume_icon_icns) {
    const stdfs::path staging = fs::temp_sibling(output_dmg, "dmg-staging");
    (void)fs::remove_all(staging);
    struct StagingCleanup {
        stdfs::path dir;
        ~StagingCleanup() {
            if (!dir.empty()) (void)fs::remove_all(dir);
        }
    } cleanup{staging};

    DIST_TRY(fs::create_directories(staging));
    stdfs::path staged_app;
    const bool is_app_bundle = (app_bundle.extension() == ".app");
    if (is_app_bundle) {
        staged_app = staging / app_bundle.filename();
        DIST_TRY(ditto_copy(app_bundle, staged_app));
        std::error_code ec;
        stdfs::create_symlink("/Applications", staging / "Applications", ec);
        if (ec) return fail_system(ec, "create Applications symlink in DMG staging");
    } else {
        DIST_TRY(ditto_copy(app_bundle, staging));
        std::error_code ec;
        for (auto it = stdfs::directory_iterator(staging, ec); !ec && it != stdfs::directory_iterator();
             it.increment(ec)) {
            if (it->is_directory(ec) && it->path().extension() == ".app") {
                staged_app = it->path();
                break;
            }
        }
        if (!staged_app.empty() && !stdfs::exists(stdfs::symlink_status(staging / "Applications", ec))) {
            stdfs::create_symlink("/Applications", staging / "Applications", ec);
            if (ec) return fail_system(ec, "create Applications symlink in DMG staging");
        }
    }

    // Embed custom DMG volume icon (.VolumeIcon.icns). Setting kHasCustomIcon
    // must happen on the mounted HFS+ volume root because `hdiutil create
    // -srcfolder` copies children of `staging` rather than its root FinderInfo.
    bool has_volume_icon = false;
    std::error_code iec;
    stdfs::path icns = (!volume_icon_icns.empty() && stdfs::is_regular_file(volume_icon_icns, iec))
                           ? volume_icon_icns
                           : (!staged_app.empty() ? find_app_icns(staged_app) : stdfs::path{});
    if (!icns.empty()) {
        if (auto cp = fs::copy_file(icns, staging / ".VolumeIcon.icns", false); cp) {
            has_volume_icon = true;
        }
    }

    // Write a compact Finder .DS_Store layout so macOS opens the DMG in a clean
    // 540x320 icon-view window with `<App>.app` on the left and `Applications` on the right.
    if (!staged_app.empty()) {
        DmgFinderLayout layout;
        layout.app_bundle_name = fs::to_utf8(staged_app.filename());
        if (auto ds = build_dmg_ds_store(layout); ds) {
            const std::string_view sv(reinterpret_cast<const char*>(ds->data()), ds->size());
            DIST_TRY(fs::write_file_atomic(staging / ".DS_Store", sv));
        }
    }

    // Use HFS+ for maximum macOS Finder compatibility (.DS_Store layout + .VolumeIcon.icns).
    if (has_volume_icon) {
        stdfs::path rw_dmg = fs::temp_sibling(output_dmg, "dmg-rw");
        rw_dmg += ".dmg";
        const stdfs::path rw_mnt = fs::temp_sibling(output_dmg, "dmg-mnt");
        (void)fs::remove_all(rw_dmg);
        (void)fs::remove_all(rw_mnt);
        struct RwCleanup {
            stdfs::path dmg;
            stdfs::path mnt;
            bool attached = false;
            ~RwCleanup() {
                if (attached && !mnt.empty()) {
                    (void)process::run({"/usr/bin/hdiutil", {"detach", "-force", mnt.string()}, {}, {}, false});
                }
                if (!mnt.empty()) (void)fs::remove_all(mnt);
                if (!dmg.empty()) (void)fs::remove_all(dmg);
            }
        } rw_cleanup{rw_dmg, rw_mnt, false};

        process::SpawnOptions create_rw;
        create_rw.executable = "/usr/bin/hdiutil";
        create_rw.args = {"create", "-volname", std::string(volume_name), "-fs", "HFS+", "-srcfolder", staging.string(),
                          "-ov", "-format", "UDRW", rw_dmg.string()};
        DIST_ASSIGN(const int rw_rc, process::run(create_rw));
        if (rw_rc != 0) return fail(Errc::state, "hdiutil create (UDRW) failed");

        DIST_TRY(fs::create_directories(rw_mnt));
        process::SpawnOptions attach;
        attach.executable = "/usr/bin/hdiutil";
        attach.args = {"attach", "-readwrite", "-noverify", "-nobrowse", "-mountpoint", rw_mnt.string(), rw_dmg.string()};
        DIST_ASSIGN(const int att_rc, process::run(attach));
        if (att_rc == 0) {
            rw_cleanup.attached = true;
            std::array<unsigned char, 32> finder_info{};
            finder_info[8] = 0x04;  // kHasCustomIcon (0x0400 big-endian at offset 8)
            (void)::setxattr(rw_mnt.c_str(), "com.apple.FinderInfo", finder_info.data(), finder_info.size(), 0, 0);
            process::SpawnOptions detach;
            detach.executable = "/usr/bin/hdiutil";
            detach.args = {"detach", rw_mnt.string()};
            const auto det_rc = process::run(detach);
            if (!det_rc || *det_rc != 0) {
                (void)process::run({"/usr/bin/hdiutil", {"detach", "-force", rw_mnt.string()}, {}, {}, false});
            }
            rw_cleanup.attached = false;
        }

        process::SpawnOptions conv;
        conv.executable = "/usr/bin/hdiutil";
        conv.args = {"convert", rw_dmg.string(), "-format", "UDZO", "-imagekey", "zlib-level=9", "-ov", "-o",
                     output_dmg.string()};
        DIST_ASSIGN(const int conv_rc, process::run(conv));
        if (conv_rc != 0) return fail(Errc::state, "hdiutil convert (UDZO) failed");
        return {};
    }

    process::SpawnOptions o;
    o.executable = "/usr/bin/hdiutil";
    o.args = {"create", "-volname", std::string(volume_name), "-fs", "HFS+", "-srcfolder", staging.string(), "-ov",
              "-format", "UDZO", output_dmg.string()};
    DIST_ASSIGN(const int rc, process::run(o));
    if (rc != 0) return fail(Errc::state, "hdiutil create failed");
    return {};
}

// Creates a non-relocatable product installer (.pkg) using pkgbuild + productbuild.
Result<> create_pkg(const stdfs::path& app_bundle, const stdfs::path& output_pkg, std::string_view app_id,
                    std::string_view version, std::string_view cli_name, std::string_view cli_entry,
                    std::string_view app_title) {
    const stdfs::path work = fs::temp_sibling(output_pkg, "pkg-work");
    (void)fs::remove_all(work);
    struct WorkCleanup {
        stdfs::path dir;
        ~WorkCleanup() {
            if (!dir.empty()) (void)fs::remove_all(dir);
        }
    } cleanup{work};

    const stdfs::path root_dir = work / "root";
    const stdfs::path scripts_dir = work / "scripts";
    const stdfs::path comp_plist = work / "components.plist";
    const stdfs::path comp_pkg = work / "component.pkg";
    const stdfs::path dist_xml = work / "distribution.xml";
    DIST_TRY(fs::create_directories(root_dir));

    const stdfs::path staged_bundle = root_dir / app_bundle.filename();
    DIST_TRY(ditto_copy(app_bundle, staged_bundle));

    bool have_scripts = false;
    if (!cli_name.empty() && !cli_entry.empty()) {
        for (const char ch : cli_name) {
            const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
                            ch == '-' || ch == '_' || ch == '.';
            if (!ok) return fail(Errc::invalid_argument, "invalid macOS pkg cli_name");
        }
        const std::string bundle_name = fs::to_utf8(app_bundle.filename());
        std::string rel_cli(cli_entry);
        const std::string prefix = bundle_name + "/";
        if (rel_cli.starts_with(prefix)) rel_cli = rel_cli.substr(prefix.size());
        if (rel_cli.find_first_of("\"'`$\\\r\n") != std::string::npos ||
            bundle_name.find_first_of("\"'`$\\\r\n") != std::string::npos) {
            return fail(Errc::invalid_argument, "unsafe character in macOS pkg CLI path");
        }
        DIST_TRY(fs::create_directories(scripts_dir));
        // $2 is the installer target directory (/Applications or ~/Applications).
        const std::string postinstall =
            "#!/bin/sh\n"
            "set -e\n"
            "TARGET_DIR=\"${2:-/Applications}\"\n"
            "APP_CLI=\"$TARGET_DIR/" + bundle_name + "/" + rel_cli + "\"\n"
            "if [ ! -f \"$APP_CLI\" ]; then\n"
            "  APP_CLI=\"/Applications/" + bundle_name + "/" + rel_cli + "\"\n"
            "fi\n"
            "if [ -f \"$APP_CLI\" ]; then\n"
            "  if [ -w \"/usr/local/bin\" ] || mkdir -p \"/usr/local/bin\" 2>/dev/null; then\n"
            "    ln -sf \"$APP_CLI\" \"/usr/local/bin/" + std::string(cli_name) + "\"\n"
            "  elif [ -n \"${HOME:-}\" ]; then\n"
            "    mkdir -p \"$HOME/.local/bin\"\n"
            "    ln -sf \"$APP_CLI\" \"$HOME/.local/bin/" + std::string(cli_name) + "\"\n"
            "  fi\n"
            "fi\n"
            "exit 0\n";
        const stdfs::path script_file = scripts_dir / "postinstall";
        DIST_TRY(fs::write_file_atomic(script_file, postinstall, true));
        DIST_TRY(fs::set_permissions(script_file, 0755));
        have_scripts = true;
    }

    // Generate non-relocatable component plist so macOS Installer never relocates
    // the app onto a stale build directory instead of /Applications.
    bool use_component_plist = false;
    {
        process::SpawnOptions analyze;
        analyze.executable = "/usr/bin/pkgbuild";
        analyze.args = {"--analyze", "--root", root_dir.string(), comp_plist.string()};
        DIST_ASSIGN(const int rc, process::run(analyze));
        if (rc == 0) {
            process::SpawnOptions to_xml;
            to_xml.executable = "/usr/bin/plutil";
            to_xml.args = {"-convert", "xml1", comp_plist.string()};
            if (auto xrc = process::run(to_xml); xrc && *xrc == 0) {
                if (auto plist_text = fs::read_file(comp_plist, 1u << 20);
                    plist_text && plist_text->find("<dict>") != std::string::npos) {
                    DIST_TRY(fs::write_file_atomic(comp_plist, disable_bundle_relocation_xml(*plist_text)));
                    use_component_plist = true;
                }
            }
        }
    }

    {
        process::SpawnOptions pb;
        pb.executable = "/usr/bin/pkgbuild";
        if (use_component_plist) {
            pb.args = {"--root", root_dir.string(), "--component-plist", comp_plist.string(), "--install-location",
                       "/Applications", "--identifier", std::string(app_id), "--version", std::string(version)};
        } else {
            pb.args = {"--component", staged_bundle.string(), "--install-location", "/Applications", "--identifier",
                       std::string(app_id), "--version", std::string(version)};
        }
        if (have_scripts) {
            pb.args.emplace_back("--scripts");
            pb.args.push_back(scripts_dir.string());
        }
        pb.args.push_back(comp_pkg.string());
        DIST_ASSIGN(const int rc, process::run(pb));
        if (rc != 0) return fail(Errc::state, "pkgbuild failed");
    }

    // Wrap the component package in a distribution product archive so macOS Installer
    // shows the app title and lets users choose between ~/Applications and /Applications.
    {
        process::SpawnOptions synth;
        synth.executable = "/usr/bin/productbuild";
        synth.args = {"--synthesize", "--package", comp_pkg.string(), dist_xml.string()};
        DIST_ASSIGN(const int rc, process::run(synth));
        if (rc != 0) return fail(Errc::state, "productbuild --synthesize failed");
    }

    DIST_ASSIGN(std::string xml, fs::read_file(dist_xml, 1u << 20));
    const std::string title = xml_escape(app_title.empty() ? app_id : app_title);
    const std::string inject =
        "\n    <title>" + title +
        "</title>\n    <domains enable_anywhere=\"false\" enable_currentUserHome=\"true\" enable_localSystem=\"true\"/>";
    const auto tag_start = xml.find("<installer-gui-script");
    if (tag_start != std::string::npos) {
        const auto tag_end = xml.find('>', tag_start);
        if (tag_end != std::string::npos) {
            xml.insert(tag_end + 1, inject);
            DIST_TRY(fs::write_file_atomic(dist_xml, xml));
        }
    }

    {
        process::SpawnOptions prod;
        prod.executable = "/usr/bin/productbuild";
        prod.args = {"--distribution", dist_xml.string(), "--package-path", work.string(), output_pkg.string()};
        DIST_ASSIGN(const int rc, process::run(prod));
        if (rc != 0) return fail(Errc::state, "productbuild failed");
    }
    return {};
}

// Merges two single-architecture Mach-O binaries into a Universal Binary using /usr/bin/lipo.
Result<> lipo_create(const stdfs::path& arm64_binary, const stdfs::path& x64_binary,
                     const stdfs::path& output_binary) {
    process::SpawnOptions o;
    o.executable = "/usr/bin/lipo";
    o.args = {"-create", arm64_binary.string(), x64_binary.string(), "-output", output_binary.string()};
    DIST_ASSIGN(const int rc, process::run(o));
    if (rc != 0) return fail(Errc::io, "lipo -create failed for " + fs::to_utf8(output_binary));
    return {};
}

}  // namespace distributor::platform::macos

#endif
