// SPDX-License-Identifier: MIT
// Desktop integration. Linux: XDG desktop entry (per user). Windows and macOS
// integration is implemented in platform-specific translation units.
#include "core/Install.hpp"

#include "foundation/Fs.hpp"
#include "foundation/Process.hpp"
#include "package/Metadata.hpp"

#include <format>

namespace distributor::core::integration {

#if defined(__linux__)

namespace {

// Desktop Entry Specification: quote the Exec argument and escape the
// reserved characters inside double quotes.
std::string quote_exec(std::string_view arg) {
    std::string out = "\"";
    for (const char c : arg) {
        if (c == '"' || c == '`' || c == '$' || c == '\\') out += '\\';
        out += c;
    }
    out += '"';
    // Within a desktop file, backslashes themselves are escaped once more.
    std::string escaped;
    for (const char c : out) {
        if (c == '\\') escaped += "\\\\";
        else escaped += c;
    }
    return escaped;
}

std::string sanitize_value(std::string_view v) {
    std::string out;
    for (const char c : v) out += (c == '\n' || c == '\r') ? ' ' : c;
    return out;
}

void refresh_desktop_database(const stdfs::path& applications_dir) {
    std::error_code ec;
    if (!stdfs::is_directory(applications_dir, ec)) return;
    for (const char* candidate : {"/usr/bin/update-desktop-database", "/usr/local/bin/update-desktop-database"}) {
        if (stdfs::is_regular_file(candidate, ec)) {
            process::SpawnOptions o;
            o.executable = candidate;
            o.args = {"-q", applications_dir.string()};
            (void)process::run(o);
            return;
        }
    }
}

}  // namespace

Result<> register_application(const DesktopEntry& e) {
    DIST_ASSIGN(const auto schemes, package::normalize_url_schemes(e.url_schemes));
    DIST_ASSIGN(const stdfs::path data, platform::user_data_dir());
    const stdfs::path dir = data / "applications";
    DIST_TRY(fs::create_directories(dir));

    std::string icon_value;
    if (!e.icon.empty()) {
        std::error_code iec;
        const std::string ext = fs::to_utf8(e.icon.extension());
        if (stdfs::is_regular_file(e.icon, iec) && (ext == ".svg" || ext == ".SVG" || ext == ".png" || ext == ".PNG")) {
            const bool is_svg = (ext == ".svg" || ext == ".SVG");
            const stdfs::path hicolor_dir =
                data / "icons" / "hicolor" / (is_svg ? "scalable" : "256x256") / "apps";
            if (fs::create_directories(hicolor_dir).has_value()) {
                const stdfs::path dst = hicolor_dir / fs::from_utf8(e.app_id + (is_svg ? ".svg" : ".png"));
                if (fs::copy_file(e.icon, dst, false).has_value()) {
                    icon_value = e.app_id;
                }
            }
        }
        if (icon_value.empty()) icon_value = fs::to_utf8(e.icon);
    }

    std::string content = "[Desktop Entry]\nType=Application\n";
    content += "Name=" + sanitize_value(e.name) + "\n";
    content += "Exec=" + quote_exec(fs::to_utf8(e.launcher)) + " %U\n";
    content += "TryExec=" + sanitize_value(fs::to_utf8(e.launcher)) + "\n";
    if (!icon_value.empty()) content += "Icon=" + sanitize_value(icon_value) + "\n";
    content += "Terminal=false\nCategories=Utility;\n";
    if (!schemes.empty()) {
        content += "MimeType=";
        for (const auto& s : schemes) {
            content += "x-scheme-handler/" + s + ";";
        }
        content += "\n";
    }
    content += "StartupWMClass=" + sanitize_value(e.app_id) + "\n";
    content += "X-Distributor-AppId=" + sanitize_value(e.app_id) + "\n";
    content += "X-Distributor-Version=" + sanitize_value(e.version) + "\n";
    DIST_TRY(fs::write_file_atomic(dir / fs::from_utf8(e.app_id + ".desktop"), content));
    if (!schemes.empty() || !e.previous_url_schemes.empty()) {
        refresh_desktop_database(dir);
    }
    return {};
}

Result<> unregister_application(std::string_view app_id, const std::vector<std::string>& url_schemes) {
    DIST_ASSIGN(const stdfs::path data, platform::user_data_dir());
    const stdfs::path dir = data / "applications";
    std::error_code ec;
    const bool removed = stdfs::remove(dir / fs::from_utf8(std::string(app_id) + ".desktop"), ec);
    std::error_code iec;
    stdfs::remove(data / "icons" / "hicolor" / "scalable" / "apps" / fs::from_utf8(std::string(app_id) + ".svg"), iec);
    iec.clear();
    stdfs::remove(data / "icons" / "hicolor" / "256x256" / "apps" / fs::from_utf8(std::string(app_id) + ".png"), iec);
    if (ec && ec != std::errc::no_such_file_or_directory) return fail_system(ec, "remove desktop entry");
    if (removed || !url_schemes.empty()) {
        refresh_desktop_database(dir);
    }
    return {};
}

std::optional<stdfs::path> find_registered_install_root(std::string_view app_id) {
    auto data = platform::user_data_dir();
    if (!data) return std::nullopt;
    const stdfs::path desktop = *data / "applications" / fs::from_utf8(std::string(app_id) + ".desktop");
    auto text = fs::read_file(desktop, 256u << 10);
    if (!text) return std::nullopt;
    std::size_t pos = 0;
    while (pos < text->size()) {
        const auto nl = text->find('\n', pos);
        std::string_view line = (nl == std::string::npos) ? std::string_view(*text).substr(pos)
                                                          : std::string_view(*text).substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.starts_with("TryExec=")) {
            const stdfs::path launcher = fs::from_utf8(line.substr(8));
            if (launcher.is_absolute() && launcher.has_parent_path()) return launcher.parent_path();
        }
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    return std::nullopt;
}

#elif defined(__APPLE__)

Result<> register_application(const DesktopEntry& e) {
    DIST_ASSIGN(const stdfs::path home, platform::home_dir());
    const stdfs::path apps_dir = home / "Applications";
    DIST_TRY(fs::create_directories(apps_dir));
    const stdfs::path link_path = apps_dir / fs::from_utf8(e.app_id);
    std::error_code ec;
    stdfs::remove(link_path, ec);
    stdfs::create_symlink(e.launcher, link_path, ec);
    if (ec) return fail_system(ec, "create ~/Applications symlink");
    return {};
}

Result<> unregister_application(std::string_view app_id, const std::vector<std::string>&) {
    DIST_ASSIGN(const stdfs::path home, platform::home_dir());
    std::error_code ec;
    stdfs::remove(home / "Applications" / fs::from_utf8(app_id), ec);
    if (ec && ec != std::errc::no_such_file_or_directory) return fail_system(ec, "remove ~/Applications symlink");
    return {};
}

std::optional<stdfs::path> find_registered_install_root(std::string_view app_id) {
    auto home = platform::home_dir();
    if (!home) return std::nullopt;
    const stdfs::path link_path = *home / "Applications" / fs::from_utf8(app_id);
    std::error_code ec;
    if (!stdfs::is_symlink(stdfs::symlink_status(link_path, ec))) return std::nullopt;
    const stdfs::path target = stdfs::read_symlink(link_path, ec);
    if (ec || target.empty() || !target.has_parent_path()) return std::nullopt;
    return target.parent_path();
}

#elif !defined(_WIN32)

Result<> register_application(const DesktopEntry&) {
    return fail(Errc::unsupported, "desktop integration is not implemented for this platform yet");
}
Result<> unregister_application(std::string_view, const std::vector<std::string>&) { return {}; }
std::optional<stdfs::path> find_registered_install_root(std::string_view) { return std::nullopt; }

#endif

#if !defined(_WIN32)

Result<stdfs::path> register_cli_link(std::string_view cli_name, const stdfs::path& cli_shim,
                                      const std::optional<stdfs::path>& link_dir) {
    if (!is_valid_cli_name(cli_name)) {
        return fail(Errc::invalid_argument, "invalid CLI command name: " + std::string(cli_name));
    }
    stdfs::path dir;
    if (link_dir) {
        dir = *link_dir;
    } else {
        DIST_ASSIGN(const stdfs::path home, platform::home_dir());
        dir = home / ".local" / "bin";
    }
    DIST_TRY(fs::create_directories(dir));
    const stdfs::path link_path = dir / fs::from_utf8(cli_name);
    std::error_code ec;
    const auto st = stdfs::symlink_status(link_path, ec);
    if (!ec && stdfs::exists(st)) {
        if (!stdfs::is_symlink(st)) {
            return fail(Errc::already_exists,
                        "refusing to overwrite non-symlink file at " + fs::to_utf8(link_path));
        }
        stdfs::remove(link_path, ec);
        if (ec) return fail_system(ec, "replace CLI symlink " + fs::to_utf8(link_path));
    }
    stdfs::create_symlink(cli_shim, link_path, ec);
    if (ec) return fail_system(ec, "create CLI symlink " + fs::to_utf8(link_path));
    return link_path;
}

Result<> unregister_cli_link(const stdfs::path& link_path, const stdfs::path& expected_target) {
    if (link_path.empty()) return {};
    std::error_code ec;
    const auto st = stdfs::symlink_status(link_path, ec);
    if (ec || !stdfs::is_symlink(st)) return {};
    const stdfs::path target = stdfs::read_symlink(link_path, ec);
    if (ec) return {};
    if (target == expected_target) {
        stdfs::remove(link_path, ec);
        if (ec && ec != std::errc::no_such_file_or_directory) {
            return fail_system(ec, "remove CLI symlink " + fs::to_utf8(link_path));
        }
    }
    return {};
}

#endif

}  // namespace distributor::core::integration
