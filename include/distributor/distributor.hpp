// SPDX-License-Identifier: MIT
// Header-only C++ convenience API over the Distributor C ABI.
//
// Everything here is inline and talks to libdistributor only through
// distributor.h, so C++ applications (including Qt) get RAII and exceptions-
// free error values without depending on any internal C++ symbol.
#pragma once

#include <distributor/distributor.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace distributor::sdk {

struct Error {
    distributor_status code = DISTRIBUTOR_OK;
    std::string message;
    explicit operator bool() const noexcept { return code != DISTRIBUTOR_OK; }
};

inline Error last_error(distributor_status code) {
    Error e{code, {}};
    const std::size_t n = distributor_last_error(nullptr, 0);
    e.message.resize(n + 1);
    distributor_last_error(e.message.data(), e.message.size());
    e.message.resize(n);
    return e;
}

namespace detail {
inline std::string take(const char* s) { return s != nullptr ? std::string(s) : std::string(); }
}  // namespace detail

struct InstallInfo {
    std::string app_id, app_name, version, channel, os, arch, install_root, source_url, last_known_good, last_error;
    std::optional<std::string> pending_version;
    bool in_trial = false;
    bool self_update_supported = false;
};

struct UpdateInfo {
    bool available = false;
    bool mandatory = false;
    std::string version, notes, notes_url;
    std::uint64_t download_size = 0;
};

struct Options {
    std::optional<std::string> install_root;
    std::optional<std::string> source_url;
    std::optional<std::string> channel;
    bool allow_insecure_http = false;
    std::function<void(int level, const std::string& message)> log;
    int log_level = DISTRIBUTOR_LOG_INFO;
};

class Updater {
public:
    // Opens the installation of the running executable (or options.install_root).
    static std::pair<std::unique_ptr<Updater>, Error> open(Options options = {}) {
        auto self = std::unique_ptr<Updater>(new Updater());
        self->log_ = std::move(options.log);
        distributor_context_options o;
        distributor_context_options_init(&o);
        if (options.install_root) o.install_root = options.install_root->c_str();
        if (options.source_url) o.source_url = options.source_url->c_str();
        if (options.channel) o.channel = options.channel->c_str();
        o.allow_insecure_http = options.allow_insecure_http ? 1 : 0;
        if (self->log_) {
            o.log_callback = &Updater::on_log;
            o.log_user_data = self.get();
            o.log_level = options.log_level;
        }
        distributor_context* ctx = nullptr;
        if (const auto st = distributor_context_create(&o, &ctx); st != DISTRIBUTOR_OK) return {nullptr, last_error(st)};
        self->ctx_ = ctx;
        return {std::move(self), Error{}};
    }

    ~Updater() { distributor_context_destroy(ctx_); }
    Updater(const Updater&) = delete;
    Updater& operator=(const Updater&) = delete;

    std::pair<InstallInfo, Error> info() const {
        distributor_install_info raw;
        distributor_install_info_init(&raw);
        if (const auto st = distributor_get_install_info(ctx_, &raw); st != DISTRIBUTOR_OK) return {{}, last_error(st)};
        InstallInfo i{detail::take(raw.app_id), detail::take(raw.app_name), detail::take(raw.version),
                      detail::take(raw.channel), detail::take(raw.os), detail::take(raw.arch),
                      detail::take(raw.install_root), detail::take(raw.source_url), detail::take(raw.last_known_good),
                      detail::take(raw.last_error), std::nullopt, raw.in_trial != 0, raw.self_update_supported != 0};
        if (raw.pending_version != nullptr) i.pending_version = raw.pending_version;
        distributor_install_info_free(&raw);
        return {std::move(i), Error{}};
    }

    // Blocking; run it off the UI thread.
    std::pair<UpdateInfo, Error> check() {
        distributor_update_info raw;
        distributor_update_info_init(&raw);
        if (const auto st = distributor_check(ctx_, &raw); st != DISTRIBUTOR_OK) return {{}, last_error(st)};
        UpdateInfo u{raw.available != 0, raw.mandatory != 0, detail::take(raw.version), detail::take(raw.notes),
                     detail::take(raw.notes_url), raw.download_size};
        distributor_update_info_free(&raw);
        return {std::move(u), Error{}};
    }

    // Blocking download + verification + staging of the last checked update.
    Error download(std::function<void(std::uint64_t done, std::uint64_t total)> progress = {}) {
        struct Thunk {
            static void call(void* user, std::uint64_t d, std::uint64_t t) {
                (*static_cast<std::function<void(std::uint64_t, std::uint64_t)>*>(user))(d, t);
            }
        };
        const auto st = distributor_download(ctx_, progress ? &Thunk::call : nullptr, progress ? &progress : nullptr);
        return st == DISTRIBUTOR_OK ? Error{} : last_error(st);
    }

    // Hands over to the native updater; exit the application afterwards.
    Error apply_and_restart(const std::vector<std::string>& args = {}) { return apply(true, args); }
    Error apply_and_exit() { return apply(false, {}); }

    std::pair<bool, Error> mark_healthy() {
        std::int32_t changed = 0;
        if (const auto st = distributor_mark_healthy(ctx_, &changed); st != DISTRIBUTOR_OK) return {false, last_error(st)};
        return {changed != 0, Error{}};
    }

    Error rollback() {
        const auto st = distributor_rollback(ctx_);
        return st == DISTRIBUTOR_OK ? Error{} : last_error(st);
    }

    [[nodiscard]] distributor_context* native_handle() const noexcept { return ctx_; }

private:
    Updater() = default;

    Error apply(bool restart, const std::vector<std::string>& args) {
        std::vector<const char*> argv;
        for (const auto& a : args) argv.push_back(a.c_str());
        distributor_apply_options o;
        distributor_apply_options_init(&o);
        o.restart = restart ? 1 : 0;
        o.restart_args = argv.empty() ? nullptr : argv.data();
        o.restart_arg_count = argv.size();
        const auto st = distributor_apply(ctx_, &o);
        return st == DISTRIBUTOR_OK ? Error{} : last_error(st);
    }

    static void on_log(void* user, std::int32_t level, const char* message) {
        auto* self = static_cast<Updater*>(user);
        if (self->log_) self->log_(level, message != nullptr ? message : "");
    }

    distributor_context* ctx_ = nullptr;
    std::function<void(int, const std::string&)> log_;
};

}  // namespace distributor::sdk
