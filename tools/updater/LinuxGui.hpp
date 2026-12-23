// SPDX-License-Identifier: MIT
// Optional native Linux GUI progress/error helper when a self-extracting setup
// binary is launched from a desktop file manager (no TTY attached). Uses
// zenity or kdialog if installed; silently no-ops when neither is available.
#pragma once

#if defined(__linux__)

#include "foundation/Process.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace distributor::linux_gui {

inline bool is_gui_session() {
    if (const char* no_gui = std::getenv("DISTRIBUTOR_NO_GUI");
        no_gui && (std::strcmp(no_gui, "1") == 0 || std::strcmp(no_gui, "true") == 0)) {
        return false;
    }
    if (::isatty(STDOUT_FILENO)) return false;
    const char* disp = std::getenv("DISPLAY");
    const char* wayland = std::getenv("WAYLAND_DISPLAY");
    return (disp && *disp) || (wayland && *wayland);
}

inline std::optional<std::filesystem::path> find_on_path(std::string_view name) {
    const char* path_env = std::getenv("PATH");
    if (!path_env) return std::nullopt;
    std::string_view sv(path_env);
    while (!sv.empty()) {
        const auto sep = sv.find(':');
        const auto dir = sv.substr(0, sep);
        if (!dir.empty()) {
            std::error_code ec;
            auto cand = std::filesystem::path(dir) / name;
            if (std::filesystem::is_regular_file(cand, ec) && ::access(cand.c_str(), X_OK) == 0) {
                return cand;
            }
        }
        if (sep == std::string_view::npos) break;
        sv.remove_prefix(sep + 1);
    }
    return std::nullopt;
}

inline void show_error(std::string_view title, std::string_view message) {
    if (auto z = find_on_path("zenity")) {
        process::SpawnOptions o;
        o.executable = *z;
        o.args = {"--error", "--title=" + std::string(title), "--text=" + std::string(message)};
        (void)process::run(o);
        return;
    }
    if (auto k = find_on_path("kdialog")) {
        process::SpawnOptions o;
        o.executable = *k;
        o.args = {"--title", std::string(title), "--error", std::string(message)};
        (void)process::run(o);
    }
}

inline void show_info(std::string_view title, std::string_view message) {
    if (auto z = find_on_path("zenity")) {
        process::SpawnOptions o;
        o.executable = *z;
        o.args = {"--info", "--title=" + std::string(title), "--text=" + std::string(message)};
        (void)process::run(o);
        return;
    }
    if (auto k = find_on_path("kdialog")) {
        process::SpawnOptions o;
        o.executable = *k;
        o.args = {"--title", std::string(title), "--msgbox", std::string(message)};
        (void)process::run(o);
    }
}

inline bool confirm(std::string_view title, std::string_view message) {
    if (auto z = find_on_path("zenity")) {
        process::SpawnOptions o;
        o.executable = *z;
        o.args = {"--question", "--title=" + std::string(title), "--text=" + std::string(message)};
        auto rc = process::run(o);
        return rc && *rc == 0;
    }
    if (auto k = find_on_path("kdialog")) {
        process::SpawnOptions o;
        o.executable = *k;
        o.args = {"--title", std::string(title), "--yesno", std::string(message)};
        auto rc = process::run(o);
        return rc && *rc == 0;
    }
    return true;
}

inline std::string trim_trailing_newlines(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}

inline std::optional<std::filesystem::path> pick_directory(std::string_view title,
                                                           const std::filesystem::path& initial_dir) {
    std::filesystem::path start = initial_dir;
    std::error_code ec;
    while (!start.empty() && !std::filesystem::is_directory(start, ec)) {
        const auto parent = start.parent_path();
        if (parent == start) break;
        start = parent;
    }
    if (auto z = find_on_path("zenity")) {
        process::SpawnOptions o;
        o.executable = *z;
        o.args = {"--file-selection", "--directory", "--title=" + std::string(title)};
        if (!start.empty() && std::filesystem::is_directory(start, ec)) {
            std::string dir_str = start.string();
            if (!dir_str.ends_with('/')) dir_str.push_back('/');
            o.args.push_back("--filename=" + dir_str);
        }
        auto cap = process::run_capture(o, 32u << 10);
        if (cap && cap->exit_code == 0) {
            const std::string chosen = trim_trailing_newlines(std::move(cap->stdout_text));
            if (!chosen.empty()) return std::filesystem::path(chosen);
        }
        return std::nullopt;
    }
    if (auto k = find_on_path("kdialog")) {
        process::SpawnOptions o;
        o.executable = *k;
        o.args = {"--title", std::string(title), "--getexistingdirectory",
                  (!start.empty() && std::filesystem::is_directory(start, ec)) ? start.string() : std::string(".")};
        auto cap = process::run_capture(o, 32u << 10);
        if (cap && cap->exit_code == 0) {
            const std::string chosen = trim_trailing_newlines(std::move(cap->stdout_text));
            if (!chosen.empty()) return std::filesystem::path(chosen);
        }
        return std::nullopt;
    }
    return std::nullopt;
}

enum class InstallLocationChoice { install, change_folder, cancel };

inline InstallLocationChoice show_install_location_dialog(std::string_view title, std::string_view message,
                                                          std::string_view ok_label, bool allow_custom_dir,
                                                          bool can_install) {
    if (auto z = find_on_path("zenity")) {
        process::SpawnOptions o;
        o.executable = *z;
        if (can_install && allow_custom_dir) {
            o.args = {"--question",
                      "--title=" + std::string(title),
                      "--text=" + std::string(message),
                      "--ok-label=" + std::string(ok_label),
                      "--cancel-label=Cancel",
                      "--extra-button=Change Folder..."};
            auto cap = process::run_capture(o, 4096);
            if (!cap) return InstallLocationChoice::cancel;
            if (cap->exit_code == 0) return InstallLocationChoice::install;
            if (trim_trailing_newlines(cap->stdout_text) == "Change Folder...") {
                return InstallLocationChoice::change_folder;
            }
            return InstallLocationChoice::cancel;
        }
        if (!can_install && allow_custom_dir) {
            o.args = {"--question",
                      "--title=" + std::string(title),
                      "--text=" + std::string(message),
                      "--ok-label=Change Folder...",
                      "--cancel-label=Cancel"};
            auto rc = process::run(o);
            return (rc && *rc == 0) ? InstallLocationChoice::change_folder : InstallLocationChoice::cancel;
        }
        if (!can_install) {
            show_error(title, message);
            return InstallLocationChoice::cancel;
        }
        o.args = {"--question", "--title=" + std::string(title), "--text=" + std::string(message),
                  "--ok-label=" + std::string(ok_label), "--cancel-label=Cancel"};
        auto rc = process::run(o);
        return (rc && *rc == 0) ? InstallLocationChoice::install : InstallLocationChoice::cancel;
    }
    if (auto k = find_on_path("kdialog")) {
        process::SpawnOptions o;
        o.executable = *k;
        if (can_install && allow_custom_dir) {
            o.args = {"--title",     std::string(title), "--yesnocancel", std::string(message),
                      "--yes-label", std::string(ok_label), "--no-label", "Change Folder...", "--cancel-label",
                      "Cancel"};
            auto rc = process::run(o);
            if (!rc) return InstallLocationChoice::cancel;
            if (*rc == 0) return InstallLocationChoice::install;
            if (*rc == 1) return InstallLocationChoice::change_folder;
            return InstallLocationChoice::cancel;
        }
        if (!can_install && allow_custom_dir) {
            o.args = {"--title", std::string(title), "--yesno", std::string(message), "--yes-label",
                      "Change Folder...", "--no-label", "Cancel"};
            auto rc = process::run(o);
            return (rc && *rc == 0) ? InstallLocationChoice::change_folder : InstallLocationChoice::cancel;
        }
        if (!can_install) {
            show_error(title, message);
            return InstallLocationChoice::cancel;
        }
        return confirm(title, message) ? InstallLocationChoice::install : InstallLocationChoice::cancel;
    }
    return can_install ? InstallLocationChoice::install : InstallLocationChoice::cancel;
}

class ProgressPipe {
  public:
    ProgressPipe() = default;
    ~ProgressPipe() { finish(); }
    ProgressPipe(const ProgressPipe&) = delete;
    ProgressPipe& operator=(const ProgressPipe&) = delete;

    void start(std::string_view title, std::string_view initial_text, bool pulsate = false) {
        auto z = find_on_path("zenity");
        if (!z) return;
        int fds[2]{-1, -1};
        if (::pipe(fds) != 0) return;
        const pid_t pid = ::fork();
        if (pid < 0) {
            ::close(fds[0]);
            ::close(fds[1]);
            return;
        }
        if (pid == 0) {
            ::close(fds[1]);
            ::dup2(fds[0], STDIN_FILENO);
            ::close(fds[0]);
            const int null_fd = ::open("/dev/null", O_WRONLY);
            if (null_fd >= 0) {
                ::dup2(null_fd, STDOUT_FILENO);
                ::dup2(null_fd, STDERR_FILENO);
                ::close(null_fd);
            }
            std::vector<std::string> storage{
                z->string(),
                "--progress",
                "--title=" + std::string(title),
                "--text=" + std::string(initial_text),
                "--percentage=0",
                "--auto-close",
                "--no-cancel",
            };
            if (pulsate) storage.emplace_back("--pulsate");
            std::vector<char*> argv;
            for (auto& s : storage) argv.push_back(s.data());
            argv.push_back(nullptr);
            ::execv(z->c_str(), argv.data());
            ::_exit(127);
        }
        ::close(fds[0]);
        write_fd_ = fds[1];
        child_ = pid;
    }

    void update(int pct, std::string_view text = {}) {
        if (write_fd_ < 0) return;
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        std::string line = std::format("{}\n", pct);
        if (!text.empty()) {
            std::string clean(text);
            for (char& c : clean) {
                if (c == '\n' || c == '\r') c = ' ';
            }
            line += "# " + clean + "\n";
        }
        const auto written = ::write(write_fd_, line.data(), line.size());
        if (written < 0) {
            ::close(write_fd_);
            write_fd_ = -1;
        }
    }

    void finish() {
        if (write_fd_ >= 0) {
            update(100);
            ::close(write_fd_);
            write_fd_ = -1;
        }
        if (child_ > 0) {
            int st = 0;
            ::waitpid(child_, &st, 0);
            child_ = -1;
        }
    }

  private:
    int write_fd_ = -1;
    pid_t child_ = -1;
};

}  // namespace distributor::linux_gui

#endif
