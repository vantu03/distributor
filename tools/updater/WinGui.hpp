// SPDX-License-Identifier: MIT
// Lightweight native Win32 TaskDialog UI for interactive *-setup.exe and
// uninstaller runs (zero external dependencies; uses Common Controls v6 from
// tools/windows/distributor.manifest).
#pragma once

#if defined(_WIN32)

#include "foundation/Fs.hpp"
#include "foundation/Runtime.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <atomic>
#include <filesystem>
#include <format>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace distributor::updater_gui {

inline void init_common_controls() {
    static const bool initialized = [] {
        INITCOMMONCONTROLSEX icc{};
        icc.dwSize = sizeof(icc);
        icc.dwICC = ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS;
        ::InitCommonControlsEx(&icc);
        return true;
    }();
    (void)initialized;
}

inline HICON load_app_icon() {
    return static_cast<HICON>(::LoadImageW(::GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, 0, 0,
                                           LR_DEFAULTSIZE | LR_SHARED));
}

inline std::wstring to_wide(std::string_view utf8) { return fs::from_utf8(utf8).wstring(); }

inline std::string format_bytes_human(std::uint64_t bytes) {
    constexpr double kKiB = 1024.0;
    constexpr double kMiB = 1024.0 * 1024.0;
    constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
    if (static_cast<double>(bytes) >= kGiB) return std::format("{:.1f} GB", static_cast<double>(bytes) / kGiB);
    if (static_cast<double>(bytes) >= kMiB) return std::format("{:.1f} MB", static_cast<double>(bytes) / kMiB);
    if (static_cast<double>(bytes) >= kKiB) return std::format("{:.0f} KB", static_cast<double>(bytes) / kKiB);
    return std::format("{} B", bytes);
}

// Opens the modern Vista+ native folder picker (IFileOpenDialog with FOS_PICKFOLDERS).
inline std::optional<std::filesystem::path> browse_for_folder(const std::filesystem::path& initial_dir,
                                                              std::string_view title_utf8) {
    const HRESULT com_hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool need_uninit = SUCCEEDED(com_hr);
    struct ComGuard {
        bool active;
        ~ComGuard() {
            if (active) ::CoUninitialize();
        }
    } com_guard{need_uninit};

    IFileOpenDialog* dialog = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
        return std::nullopt;
    }
    struct Release {
        IUnknown* p;
        ~Release() {
            if (p) p->Release();
        }
    } r_dialog{dialog};

    DWORD opts = 0;
    if (SUCCEEDED(dialog->GetOptions(&opts))) {
        dialog->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    }
    const std::wstring title = to_wide(title_utf8);
    dialog->SetTitle(title.c_str());

    // Position the picker at the nearest existing ancestor of `initial_dir`.
    std::filesystem::path start = initial_dir;
    std::error_code ec;
    while (!start.empty() && !std::filesystem::is_directory(start, ec)) {
        const auto parent = start.parent_path();
        if (parent == start) break;
        start = parent;
    }
    if (!start.empty() && std::filesystem::is_directory(start, ec)) {
        IShellItem* init_item = nullptr;
        if (SUCCEEDED(::SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&init_item)))) {
            Release r_init{init_item};
            dialog->SetFolder(init_item);
        }
    }

    if (dialog->Show(nullptr) != S_OK) return std::nullopt;
    IShellItem* result = nullptr;
    if (FAILED(dialog->GetResult(&result)) || !result) return std::nullopt;
    Release r_res{result};

    PWSTR raw_path = nullptr;
    if (FAILED(result->GetDisplayName(SIGDN_FILESYSPATH, &raw_path)) || !raw_path) return std::nullopt;
    std::filesystem::path chosen(raw_path);
    ::CoTaskMemFree(raw_path);
    return chosen;
}

enum class InstallLocationChoice { install, change_folder, cancel };

inline InstallLocationChoice show_install_location_dialog(std::string_view app_name, std::string_view version,
                                                          const std::filesystem::path& target_dir,
                                                          std::uint64_t required_bytes, std::uint64_t available_bytes,
                                                          bool is_upgrade, bool allow_custom_dir,
                                                          std::string_view validation_error = {}) {
    init_common_controls();
    const std::wstring title = to_wide(std::format("{} Setup", app_name));
    const std::wstring header = to_wide(
        is_upgrade ? std::format("Update {} to {}", app_name, version)
                   : (version.empty() ? std::format("Install {}", app_name)
                                      : std::format("Install {} {}", app_name, version)));

    std::string body = std::format("Install location:\n{}", fs::to_utf8(target_dir));
    if (required_bytes > 0 || available_bytes > 0) {
        body += "\n\n";
        if (required_bytes > 0) body += std::format("Space required: {}", format_bytes_human(required_bytes));
        if (required_bytes > 0 && available_bytes > 0) body += "    |    ";
        if (available_bytes > 0) body += std::format("Available: {}", format_bytes_human(available_bytes));
    }
    if (!validation_error.empty()) {
        body += std::format("\n\nCannot install here:\n{}", validation_error);
    }
    const std::wstring content = to_wide(body);

    constexpr int kBtnInstall = 1001;
    constexpr int kBtnBrowse = 1002;
    const std::wstring install_label = is_upgrade ? L"Update" : L"Install";
    std::vector<TASKDIALOG_BUTTON> buttons;
    if (validation_error.empty()) {
        buttons.push_back({kBtnInstall, install_label.c_str()});
    }
    if (allow_custom_dir) {
        buttons.push_back({kBtnBrowse, L"Change Folder..."});
    }

    TASKDIALOGCONFIG cfg{};
    cfg.cbSize = sizeof(cfg);
    cfg.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
    cfg.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    cfg.pszWindowTitle = title.c_str();
    cfg.pszMainInstruction = header.c_str();
    cfg.pszContent = content.c_str();
    cfg.pButtons = buttons.empty() ? nullptr : buttons.data();
    cfg.cButtons = static_cast<UINT>(buttons.size());
    cfg.nDefaultButton =
        validation_error.empty() ? kBtnInstall : (allow_custom_dir ? kBtnBrowse : IDCANCEL);
    if (!validation_error.empty()) {
        cfg.pszMainIcon = TD_WARNING_ICON;
    } else if (HICON ico = load_app_icon()) {
        cfg.dwFlags |= TDF_USE_HICON_MAIN;
        cfg.hMainIcon = ico;
    } else {
        cfg.pszMainIcon = TD_INFORMATION_ICON;
    }

    int pressed = IDCANCEL;
    if (FAILED(::TaskDialogIndirect(&cfg, &pressed, nullptr, nullptr))) {
        if (!validation_error.empty()) return InstallLocationChoice::cancel;
        const int r = ::MessageBoxW(nullptr, (header + L"\n\n" + content).c_str(), title.c_str(),
                                    MB_OKCANCEL | MB_ICONINFORMATION);
        return r == IDOK ? InstallLocationChoice::install : InstallLocationChoice::cancel;
    }
    if (pressed == kBtnInstall) return InstallLocationChoice::install;
    if (pressed == kBtnBrowse) return InstallLocationChoice::change_folder;
    return InstallLocationChoice::cancel;
}

enum class AlreadyInstalledChoice { repair, change_folder, open_folder, cancel };

inline AlreadyInstalledChoice show_already_installed_dialog(std::string_view app_name,
                                                            std::string_view installed_version,
                                                            const std::filesystem::path& install_root,
                                                            bool allow_custom_dir = true) {
    init_common_controls();
    const std::wstring title = to_wide(std::format("{} Setup", app_name));
    const std::wstring header = to_wide(std::format("{} {} is already installed", app_name, installed_version));
    const std::wstring content =
        to_wide(std::format("This application is already installed on your computer. If it is not working correctly, "
                            "you can repair or reinstall it.\n\nInstalled at: {}",
                            fs::to_utf8(install_root)));

    constexpr int kBtnRepair = 1001;
    constexpr int kBtnChange = 1002;
    constexpr int kBtnOpen = 1003;
    std::vector<TASKDIALOG_BUTTON> buttons = {{kBtnRepair, L"Repair / Reinstall"}};
    if (allow_custom_dir) buttons.push_back({kBtnChange, L"Change Folder..."});
    buttons.push_back({kBtnOpen, L"Open Install Folder"});

    TASKDIALOGCONFIG cfg{};
    cfg.cbSize = sizeof(cfg);
    cfg.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
    cfg.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    cfg.pszWindowTitle = title.c_str();
    cfg.pszMainInstruction = header.c_str();
    cfg.pszContent = content.c_str();
    cfg.pButtons = buttons.data();
    cfg.cButtons = static_cast<UINT>(buttons.size());
    cfg.nDefaultButton = kBtnRepair;
    if (HICON ico = load_app_icon()) {
        cfg.dwFlags |= TDF_USE_HICON_MAIN;
        cfg.hMainIcon = ico;
    } else {
        cfg.pszMainIcon = TD_WARNING_ICON;
    }

    int pressed = IDCANCEL;
    if (FAILED(::TaskDialogIndirect(&cfg, &pressed, nullptr, nullptr))) {
        const int r = ::MessageBoxW(nullptr, (header + L"\n\n" + content).c_str(), title.c_str(),
                                    MB_YESNO | MB_ICONWARNING);
        return r == IDYES ? AlreadyInstalledChoice::repair : AlreadyInstalledChoice::cancel;
    }
    if (pressed == kBtnRepair) return AlreadyInstalledChoice::repair;
    if (pressed == kBtnChange) return AlreadyInstalledChoice::change_folder;
    if (pressed == kBtnOpen) {
        ::ShellExecuteW(nullptr, L"open", install_root.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return AlreadyInstalledChoice::open_folder;
    }
    return AlreadyInstalledChoice::cancel;
}

inline bool confirm_uninstall_dialog(std::string_view app_name) {
    init_common_controls();
    const std::wstring title = to_wide(std::format("Uninstall {}", app_name));
    const std::wstring header = to_wide(std::format("Remove {} from this computer?", app_name));
    const std::wstring content =
        L"Your projects, media library, and personal settings will be kept and will not be deleted.";

    constexpr int kBtnUninstall = 1001;
    const TASKDIALOG_BUTTON buttons[] = {{kBtnUninstall, L"Uninstall"}};

    TASKDIALOGCONFIG cfg{};
    cfg.cbSize = sizeof(cfg);
    cfg.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
    cfg.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    cfg.pszWindowTitle = title.c_str();
    cfg.pszMainInstruction = header.c_str();
    cfg.pszContent = content.c_str();
    cfg.pButtons = buttons;
    cfg.cButtons = 1;
    cfg.nDefaultButton = IDCANCEL;
    if (HICON ico = load_app_icon()) {
        cfg.dwFlags |= TDF_USE_HICON_MAIN;
        cfg.hMainIcon = ico;
    } else {
        cfg.pszMainIcon = TD_WARNING_ICON;
    }

    int pressed = IDCANCEL;
    if (FAILED(::TaskDialogIndirect(&cfg, &pressed, nullptr, nullptr))) {
        return ::MessageBoxW(nullptr, (header + L"\n\n" + content).c_str(), title.c_str(),
                             MB_YESNO | MB_ICONQUESTION) == IDYES;
    }
    return pressed == kBtnUninstall;
}

inline void show_error_dialog(std::string_view title_utf8, std::string_view header_utf8,
                              std::string_view details_utf8) {
    init_common_controls();
    const std::wstring title = to_wide(title_utf8);
    const std::wstring header = to_wide(header_utf8);
    const std::wstring details = to_wide(details_utf8);

    TASKDIALOGCONFIG cfg{};
    cfg.cbSize = sizeof(cfg);
    cfg.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
    cfg.dwCommonButtons = TDCBF_OK_BUTTON;
    cfg.pszWindowTitle = title.c_str();
    cfg.pszMainInstruction = header.c_str();
    cfg.pszContent = details.c_str();
    cfg.pszMainIcon = TD_ERROR_ICON;
    if (FAILED(::TaskDialogIndirect(&cfg, nullptr, nullptr, nullptr))) {
        ::MessageBoxW(nullptr, (header + L"\n\n" + details).c_str(), title.c_str(), MB_OK | MB_ICONERROR);
    }
}

inline void show_info_dialog(std::string_view title_utf8, std::string_view header_utf8, std::string_view details_utf8) {
    init_common_controls();
    const std::wstring title = to_wide(title_utf8);
    const std::wstring header = to_wide(header_utf8);
    const std::wstring details = to_wide(details_utf8);

    TASKDIALOGCONFIG cfg{};
    cfg.cbSize = sizeof(cfg);
    cfg.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
    cfg.dwCommonButtons = TDCBF_OK_BUTTON;
    cfg.pszWindowTitle = title.c_str();
    cfg.pszMainInstruction = header.c_str();
    cfg.pszContent = details.c_str();
    if (HICON ico = load_app_icon()) {
        cfg.dwFlags |= TDF_USE_HICON_MAIN;
        cfg.hMainIcon = ico;
    } else {
        cfg.pszMainIcon = TD_INFORMATION_ICON;
    }
    if (FAILED(::TaskDialogIndirect(&cfg, nullptr, nullptr, nullptr))) {
        ::MessageBoxW(nullptr, (header + L"\n\n" + details).c_str(), title.c_str(), MB_OK | MB_ICONINFORMATION);
    }
}

class ProgressReporter {
  public:
    void set_status(std::string text) {
        std::scoped_lock lk(mu_);
        status_ = std::move(text);
    }
    void set_percent(int pct) {
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        percent_.store(pct, std::memory_order_relaxed);
    }

  private:
    friend struct ProgressDialogContext;
    std::mutex mu_;
    std::string status_ = "Preparing installation...";
    std::atomic<int> percent_{-1};  // -1 = marquee, 0..100 = determinate
};

struct ProgressDialogContext {
    ProgressReporter reporter;
    std::function<void(ProgressReporter&)> work;
    CancelToken* cancel = nullptr;
    bool cancellable = true;
    std::atomic<bool> done{false};
    std::atomic<bool> cancelling{false};
    std::thread worker;
    bool marquee_active = true;
    int last_percent = -1;
    std::string last_status;

    static HRESULT CALLBACK callback(HWND hwnd, UINT msg, WPARAM wparam, LPARAM, LONG_PTR ref_data) {
        auto* ctx = reinterpret_cast<ProgressDialogContext*>(ref_data);
        if (!ctx) return S_OK;
        if (msg == TDN_CREATED) {
            ::SendMessageW(hwnd, TDM_SET_MARQUEE_PROGRESS_BAR, TRUE, 0);
            ::SendMessageW(hwnd, TDM_SET_PROGRESS_BAR_MARQUEE, TRUE, 30);
            if (!ctx->cancellable) {
                ::SendMessageW(hwnd, TDM_ENABLE_BUTTON, IDCANCEL, FALSE);
            }
            ctx->worker = std::thread([ctx] {
                try {
                    ctx->work(ctx->reporter);
                } catch (...) {
                }
                ctx->done.store(true, std::memory_order_release);
            });
            return S_OK;
        }
        if (msg == TDN_TIMER) {
            const int pct = ctx->reporter.percent_.load(std::memory_order_relaxed);
            if (pct >= 0) {
                if (ctx->marquee_active) {
                    ::SendMessageW(hwnd, TDM_SET_MARQUEE_PROGRESS_BAR, FALSE, 0);
                    ::SendMessageW(hwnd, TDM_SET_PROGRESS_BAR_RANGE, 0, MAKELPARAM(0, 100));
                    ctx->marquee_active = false;
                }
                if (pct != ctx->last_percent) {
                    ::SendMessageW(hwnd, TDM_SET_PROGRESS_BAR_POS, static_cast<WPARAM>(pct), 0);
                    ctx->last_percent = pct;
                }
            }
            std::string current_status;
            {
                std::scoped_lock lk(ctx->reporter.mu_);
                current_status = ctx->reporter.status_;
            }
            if (current_status != ctx->last_status) {
                const std::wstring ws = to_wide(current_status);
                ::SendMessageW(hwnd, TDM_SET_ELEMENT_TEXT, TDE_CONTENT, reinterpret_cast<LPARAM>(ws.c_str()));
                ctx->last_status = std::move(current_status);
            }
            if (ctx->done.load(std::memory_order_acquire)) {
                // Re-enable IDCANCEL momentarily if it was disabled so TDM_CLICK_BUTTON closes cleanly.
                if (!ctx->cancellable || ctx->cancelling.load(std::memory_order_acquire)) {
                    ::SendMessageW(hwnd, TDM_ENABLE_BUTTON, IDCANCEL, TRUE);
                }
                ::SendMessageW(hwnd, TDM_CLICK_BUTTON, IDCANCEL, 0);
            }
            return S_OK;
        }
        if (msg == TDN_BUTTON_CLICKED && wparam == IDCANCEL) {
            if (ctx->done.load(std::memory_order_acquire)) return S_OK;
            if (!ctx->cancellable) return S_FALSE;
            if (!ctx->cancelling.exchange(true, std::memory_order_acq_rel) && ctx->cancel) {
                ctx->cancel->cancel();
                ctx->reporter.set_status("Cancelling...");
                ::SendMessageW(hwnd, TDM_ENABLE_BUTTON, IDCANCEL, FALSE);
            }
            return S_FALSE;
        }
        return S_OK;
    }
};

inline void run_with_progress_dialog(std::string_view title_utf8, std::string_view header_utf8,
                                     std::string_view initial_status_utf8, CancelToken& cancel,
                                     std::function<void(ProgressReporter&)> work, bool cancellable = true) {
    init_common_controls();
    ProgressDialogContext ctx;
    ctx.work = std::move(work);
    ctx.cancel = &cancel;
    ctx.cancellable = cancellable;
    ctx.reporter.set_status(std::string(initial_status_utf8));
    ctx.last_status = std::string(initial_status_utf8);

    const std::wstring title = to_wide(title_utf8);
    const std::wstring header = to_wide(header_utf8);
    const std::wstring content = to_wide(initial_status_utf8);

    TASKDIALOGCONFIG cfg{};
    cfg.cbSize = sizeof(cfg);
    cfg.dwFlags = TDF_SHOW_PROGRESS_BAR | TDF_SHOW_MARQUEE_PROGRESS_BAR | TDF_CALLBACK_TIMER | TDF_SIZE_TO_CONTENT;
    if (cancellable) cfg.dwFlags |= TDF_ALLOW_DIALOG_CANCELLATION;
    cfg.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    cfg.pszWindowTitle = title.c_str();
    cfg.pszMainInstruction = header.c_str();
    cfg.pszContent = content.c_str();
    cfg.pfCallback = &ProgressDialogContext::callback;
    cfg.lpCallbackData = reinterpret_cast<LONG_PTR>(&ctx);
    if (HICON ico = load_app_icon()) {
        cfg.dwFlags |= TDF_USE_HICON_MAIN;
        cfg.hMainIcon = ico;
    }

    const HRESULT hr = ::TaskDialogIndirect(&cfg, nullptr, nullptr, nullptr);
    if (ctx.worker.joinable()) {
        ctx.worker.join();
    } else if (FAILED(hr)) {
        // Non-interactive desktop fallback: run synchronously without GUI.
        ctx.work(ctx.reporter);
    }
}

}  // namespace distributor::updater_gui

#endif
