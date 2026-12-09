// SPDX-License-Identifier: MIT
// Desktop integration. Linux: XDG desktop entry (per user). Windows and macOS
// integration is implemented in platform-specific translation units.
#include "core/Install.hpp"

#include "foundation/Fs.hpp"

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

Result<stdfs::path> applications_dir() {
    DIST_ASSIGN(const stdfs::path data, platform::user_data_dir());
    return data / "applications";
}

}  // namespace

Result<> register_application(const DesktopEntry& e) {
    DIST_ASSIGN(const stdfs::path dir, applications_dir());
    DIST_TRY(fs::create_directories(dir));
    std::string content = "[Desktop Entry]\nType=Application\n";
    content += "Name=" + sanitize_value(e.name) + "\n";
    content += "Exec=" + quote_exec(fs::to_utf8(e.launcher)) + " %U\n";
    content += "TryExec=" + sanitize_value(fs::to_utf8(e.launcher)) + "\n";
    if (!e.icon.empty()) content += "Icon=" + sanitize_value(fs::to_utf8(e.icon)) + "\n";
    content += "Terminal=false\nCategories=Utility;\n";
    content += "StartupWMClass=" + sanitize_value(e.app_id) + "\n";
    content += "X-Distributor-AppId=" + sanitize_value(e.app_id) + "\n";
    content += "X-Distributor-Version=" + sanitize_value(e.version) + "\n";
    return fs::write_file_atomic(dir / fs::from_utf8(e.app_id + ".desktop"), content);
}

Result<> unregister_application(std::string_view app_id) {
    DIST_ASSIGN(const stdfs::path dir, applications_dir());
    std::error_code ec;
    stdfs::remove(dir / fs::from_utf8(std::string(app_id) + ".desktop"), ec);
    if (ec) return fail_system(ec, "remove desktop entry");
    return {};
}

#elif !defined(_WIN32)

Result<> register_application(const DesktopEntry&) {
    return fail(Errc::unsupported, "desktop integration is not implemented for this platform yet");
}
Result<> unregister_application(std::string_view) { return {}; }

#endif

}  // namespace distributor::core::integration
