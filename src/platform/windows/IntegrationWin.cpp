// SPDX-License-Identifier: MIT
// Windows desktop integration: Start Menu shortcuts (IShellLinkW +
// AppUserModelID) and per-user Add/Remove Programs registration (HKCU).
// Compiled on Windows targets only; source-reviewed on Linux hosts.
#if defined(_WIN32)

#include "core/Install.hpp"
#include "foundation/Fs.hpp"

#include <windows.h>
#include <objbase.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <propsys.h>
#include <propkey.h>
#include <propvarutil.h>

#include <format>

namespace distributor::core::integration {

namespace {

struct ComScope {
    HRESULT hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ~ComScope() {
        if (SUCCEEDED(hr)) ::CoUninitialize();
    }
};

Result<stdfs::path> programs_dir() {
    PWSTR raw = nullptr;
    if (FAILED(::SHGetKnownFolderPath(FOLDERID_Programs, KF_FLAG_CREATE, nullptr, &raw))) {
        return fail(Errc::not_found, "cannot resolve Start Menu Programs folder");
    }
    stdfs::path p(raw);
    ::CoTaskMemFree(raw);
    return p;
}

Result<stdfs::path> desktop_dir() {
    PWSTR raw = nullptr;
    if (FAILED(::SHGetKnownFolderPath(FOLDERID_Desktop, KF_FLAG_CREATE, nullptr, &raw))) {
        return fail(Errc::not_found, "cannot resolve Desktop folder");
    }
    stdfs::path p(raw);
    ::CoTaskMemFree(raw);
    return p;
}

void remove_registry_shortcut(HKEY key, const wchar_t* value_name) {
    wchar_t buf[32768];
    DWORD type = 0;
    DWORD bytes = sizeof(buf) - sizeof(wchar_t);
    if (::RegQueryValueExW(key, value_name, nullptr, &type, reinterpret_cast<BYTE*>(buf), &bytes) == ERROR_SUCCESS &&
        type == REG_SZ) {
        buf[bytes / sizeof(wchar_t)] = L'\0';
        std::error_code ec;
        stdfs::remove(stdfs::path(buf), ec);
    }
}

Result<> create_shortcut(const stdfs::path& lnk_path, const DesktopEntry& e) {
    ComScope com;
    IShellLinkW* link = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) {
        return fail(Errc::internal, "CoCreateInstance(CLSID_ShellLink) failed");
    }
    struct Release {
        IUnknown* p;
        ~Release() {
            if (p) p->Release();
        }
    } r_link{link};

    link->SetPath(e.launcher.c_str());
    link->SetWorkingDirectory(e.launcher.parent_path().c_str());
    link->SetDescription(fs::from_utf8(e.name).c_str());
    if (!e.icon.empty()) link->SetIconLocation(e.icon.c_str(), 0);
    else link->SetIconLocation(e.launcher.c_str(), 0);

    IPropertyStore* store = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&store)))) {
        Release r_store{store};
        PROPVARIANT pv;
        if (SUCCEEDED(::InitPropVariantFromString(fs::from_utf8(e.app_id).c_str(), &pv))) {
            store->SetValue(PKEY_AppUserModel_ID, pv);
            store->Commit();
            ::PropVariantClear(&pv);
        }
    }

    IPersistFile* pf = nullptr;
    if (FAILED(link->QueryInterface(IID_PPV_ARGS(&pf)))) return fail(Errc::internal, "QueryInterface(IPersistFile) failed");
    Release r_pf{pf};
    if (FAILED(pf->Save(lnk_path.c_str(), TRUE))) return fail(Errc::io, "save shortcut " + fs::to_utf8(lnk_path));
    return {};
}

std::wstring arp_key_path(std::string_view app_id) {
    return L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\" + fs::from_utf8(app_id).wstring();
}

void set_reg_sz(HKEY key, const wchar_t* name, const std::wstring& value) {
    ::RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                     static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
}

void set_reg_dword(HKEY key, const wchar_t* name, DWORD value) {
    ::RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
}

}  // namespace

Result<> register_application(const DesktopEntry& e) {
    DIST_ASSIGN(const stdfs::path menu, programs_dir());
    const stdfs::path lnk = menu / fs::from_utf8(e.name + ".lnk");
    DIST_TRY(create_shortcut(lnk, e));

    // Also place a Desktop shortcut (best-effort) so users can immediately find
    // and launch the installed app just like standard Windows installers.
    stdfs::path desktop_lnk;
    if (auto desk = desktop_dir(); desk) {
        const stdfs::path cand = *desk / fs::from_utf8(e.name + ".lnk");
        if (create_shortcut(cand, e).has_value()) desktop_lnk = cand;
    }

    HKEY key = nullptr;
    const std::wstring subkey = arp_key_path(e.app_id);
    if (::RegCreateKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) !=
        ERROR_SUCCESS) {
        return fail_last_os_error("RegCreateKeyExW Uninstall");
    }
    set_reg_sz(key, L"DisplayName", fs::from_utf8(e.name).wstring());
    set_reg_sz(key, L"DisplayVersion", fs::from_utf8(e.version).wstring());
    if (!e.publisher.empty()) set_reg_sz(key, L"Publisher", fs::from_utf8(e.publisher).wstring());
    set_reg_sz(key, L"InstallLocation", e.launcher.parent_path().wstring());
    set_reg_sz(key, L"DisplayIcon", (e.icon.empty() ? e.launcher : e.icon).wstring() + L",0");
    set_reg_sz(key, L"DistributorShortcutPath", lnk.wstring());
    if (!desktop_lnk.empty()) set_reg_sz(key, L"DistributorDesktopShortcutPath", desktop_lnk.wstring());
    const std::wstring root_arg = L"\"" + e.uninstaller.wstring() + L"\" uninstall --root \"" +
                                  e.launcher.parent_path().wstring() + L"\"";
    set_reg_sz(key, L"UninstallString", root_arg);
    set_reg_sz(key, L"QuietUninstallString", root_arg + L" --quiet");
    set_reg_dword(key, L"NoModify", 1);
    set_reg_dword(key, L"NoRepair", 1);
    if (e.estimated_size > 0) set_reg_dword(key, L"EstimatedSize", static_cast<DWORD>((e.estimated_size + 1023) / 1024));
    ::RegCloseKey(key);
    return {};
}

Result<> unregister_application(std::string_view app_id) {
    const std::wstring subkey = arp_key_path(app_id);
    HKEY key = nullptr;
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, KEY_READ, &key) == ERROR_SUCCESS) {
        remove_registry_shortcut(key, L"DistributorShortcutPath");
        remove_registry_shortcut(key, L"DistributorDesktopShortcutPath");
        ::RegCloseKey(key);
    }
    ::RegDeleteTreeW(HKEY_CURRENT_USER, subkey.c_str());
    return {};
}

// Windows policy: never mutate HKCU\Environment\Path or broadcast
// WM_SETTINGCHANGE. The CLI shim is placed cleanly inside <install_root>\bin\
// so users or apps can copy/add the directory manually if desired.
Result<stdfs::path> register_cli_link(std::string_view, const stdfs::path&, const std::optional<stdfs::path>&) {
    return stdfs::path{};
}

Result<> unregister_cli_link(const stdfs::path&, const stdfs::path&) { return {}; }

}  // namespace distributor::core::integration

#endif
