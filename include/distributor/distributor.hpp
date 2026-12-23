// SPDX-License-Identifier: MIT
// Header-only C++ convenience API over the Distributor C ABI.
//
// Everything here is inline and talks to libdistributor only through
// distributor.h, so C++ applications (including Qt) get RAII and exceptions-
// free error values without depending on any internal C++ symbol.
#pragma once

#include <distributor/distributor.h>

#include <chrono>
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
    std::string install_kind;
    bool auto_update = false;
    std::string cli_name;
    std::string cli_bin_dir;
    std::vector<std::string> url_schemes;
};

struct UpdateInfo {
    bool available = false;  // has_update
    bool mandatory = false;
    std::string version, notes, notes_url;
    std::uint64_t download_size = 0;
    std::string download_url;
    std::string current_version;
    bool in_app_install_supported = false;
    bool using_delta = false;
    [[nodiscard]] bool has_update() const noexcept { return available; }
};

struct UserPaths {
    std::string data_dir;
    std::string config_dir;
    std::string cache_dir;
};

enum class ProgressStage : std::int32_t {
    downloading = DISTRIBUTOR_PROGRESS_STAGE_DOWNLOADING,
    verifying = DISTRIBUTOR_PROGRESS_STAGE_VERIFYING,
    applying_delta = DISTRIBUTOR_PROGRESS_STAGE_APPLYING_DELTA,
    falling_back_to_full = DISTRIBUTOR_PROGRESS_STAGE_FALLING_BACK_TO_FULL,
    extracting = DISTRIBUTOR_PROGRESS_STAGE_EXTRACTING,
    completed = DISTRIBUTOR_PROGRESS_STAGE_COMPLETED,
    paused = DISTRIBUTOR_PROGRESS_STAGE_PAUSED,
};

struct DownloadProgress {
    ProgressStage stage = ProgressStage::downloading;
    bool using_delta = false;
    std::uint64_t received_bytes = 0;
    std::uint64_t total_bytes = 0;
    std::uint64_t resumed_bytes = 0;
    std::chrono::milliseconds elapsed{0};
    double bytes_per_second = 0.0;
    std::optional<double> remaining_seconds;
};

namespace preflight_issue {
inline constexpr std::uint32_t none = DISTRIBUTOR_PREFLIGHT_OK;
inline constexpr std::uint32_t unsupported_install = DISTRIBUTOR_PREFLIGHT_UNSUPPORTED_INSTALL;
inline constexpr std::uint32_t insufficient_disk_space = DISTRIBUTOR_PREFLIGHT_INSUFFICIENT_DISK_SPACE;
inline constexpr std::uint32_t staging_not_writable = DISTRIBUTOR_PREFLIGHT_STAGING_NOT_WRITABLE;
inline constexpr std::uint32_t install_not_writable = DISTRIBUTOR_PREFLIGHT_INSTALL_NOT_WRITABLE;
inline constexpr std::uint32_t read_only_filesystem = DISTRIBUTOR_PREFLIGHT_READ_ONLY_FILESYSTEM;
inline constexpr std::uint32_t update_in_progress = DISTRIBUTOR_PREFLIGHT_UPDATE_IN_PROGRESS;
inline constexpr std::uint32_t incompatible_arch = DISTRIBUTOR_PREFLIGHT_INCOMPATIBLE_ARCH;
inline constexpr std::uint32_t already_installed = DISTRIBUTOR_PREFLIGHT_ALREADY_INSTALLED;
}  // namespace preflight_issue

struct PreflightOptions {
    std::uint64_t required_bytes = 0;
    std::uint64_t extra_margin_bytes = 0;
};

struct PreflightResult {
    bool ok = false;
    bool disk_space_ok = false;
    bool writable = false;
    bool staging_writable = false;
    bool install_writable = false;
    bool requires_elevation = false;
    bool read_only_filesystem = false;
    bool update_in_progress = false;
    std::uint32_t issues = preflight_issue::none;
    std::uint64_t required_bytes = 0;
    std::uint64_t available_bytes = 0;
    std::uint64_t shortfall_bytes = 0;
    std::uint64_t staging_available_bytes = 0;
    std::uint64_t install_available_bytes = 0;
    std::string staging_path;
    std::string install_path;
    std::string message;
};

enum class EventType : std::int32_t {
    check_started = DISTRIBUTOR_EVENT_CHECK_STARTED,
    check_completed = DISTRIBUTOR_EVENT_CHECK_COMPLETED,
    check_failed = DISTRIBUTOR_EVENT_CHECK_FAILED,
    preflight_completed = DISTRIBUTOR_EVENT_PREFLIGHT_COMPLETED,
    preflight_failed = DISTRIBUTOR_EVENT_PREFLIGHT_FAILED,
    download_started = DISTRIBUTOR_EVENT_DOWNLOAD_STARTED,
    download_retry = DISTRIBUTOR_EVENT_DOWNLOAD_RETRY,
    download_completed = DISTRIBUTOR_EVENT_DOWNLOAD_COMPLETED,
    download_failed = DISTRIBUTOR_EVENT_DOWNLOAD_FAILED,
    download_cancelled = DISTRIBUTOR_EVENT_DOWNLOAD_CANCELLED,
    verify_started = DISTRIBUTOR_EVENT_VERIFY_STARTED,
    verify_failed = DISTRIBUTOR_EVENT_VERIFY_FAILED,
    delta_fallback = DISTRIBUTOR_EVENT_DELTA_FALLBACK,
    stage_started = DISTRIBUTOR_EVENT_STAGE_STARTED,
    stage_completed = DISTRIBUTOR_EVENT_STAGE_COMPLETED,
    apply_started = DISTRIBUTOR_EVENT_APPLY_STARTED,
    apply_failed = DISTRIBUTOR_EVENT_APPLY_FAILED,
    healthy_marked = DISTRIBUTOR_EVENT_HEALTHY_MARKED,
    rollback_triggered = DISTRIBUTOR_EVENT_ROLLBACK_TRIGGERED,
    root_rotated = DISTRIBUTOR_EVENT_ROOT_ROTATED,
    download_paused = DISTRIBUTOR_EVENT_DOWNLOAD_PAUSED,
    download_resumed = DISTRIBUTOR_EVENT_DOWNLOAD_RESUMED,
};

struct UpdateEvent {
    EventType type = EventType::check_started;
    std::string type_name;
    distributor_status error_code = DISTRIBUTOR_OK;
    std::string error_name;
    bool using_delta = false;
    std::int32_t attempt = 0;
    std::int64_t timestamp_unix_ms = 0;
    std::int64_t native_error = 0;
    std::uint64_t duration_ms = 0;
    std::uint64_t bytes = 0;
    std::uint64_t total_bytes = 0;
    std::string version;
    std::string from_version;
    std::string message;
};

struct Options {
    std::optional<std::string> install_root;
    std::optional<std::string> source_url;
    std::optional<std::string> channel;
    bool allow_insecure_http = false;
    std::function<void(int level, const std::string& message)> log;
    std::function<void(const UpdateEvent& event)> on_event;
    int log_level = DISTRIBUTOR_LOG_INFO;
    std::optional<std::string> app_id;
    std::optional<std::string> current_version;
    std::optional<std::string> trusted_root_metadata;
    std::optional<std::string> trusted_public_key_b64;
    bool require_os_signature = false;
    std::optional<std::string> platform;
    std::optional<std::string> arch;
    std::optional<std::string> auth_token;
    std::vector<std::pair<std::string, std::string>> headers;
    bool auto_update = false;
};

struct CheckOptions {
    std::optional<std::string> feed_url;
    std::optional<std::string> current_version;
    std::optional<std::string> channel;
    std::optional<std::string> platform;
    std::optional<std::string> arch;
    std::optional<std::string> auth_token;
    std::vector<std::pair<std::string, std::string>> headers;
    std::optional<bool> allow_insecure_http;
    bool auto_update = false;
};

struct RemoteRelease {
    std::string version;
    std::string download_url;
    std::string sha256;
    std::string signature;
    std::string key_id;
    std::uint64_t download_size = 0;
    std::string notes;
    std::string notes_url;
    bool mandatory = false;
    std::string min_app_version;
    std::string min_os_version;
    std::optional<std::string> current_version;
    std::optional<std::string> platform;
    std::optional<std::string> arch;
    std::optional<bool> in_app_install_supported;
    std::optional<std::string> auth_token;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string delta_url;
    std::string delta_sha256;
    std::uint64_t delta_size = 0;
    std::string delta_from_version;
};

class Updater {
public:
    // Opens the installation of the running executable (or options.install_root).
    static std::pair<std::unique_ptr<Updater>, Error> open(Options options = {}) {
        auto self = std::unique_ptr<Updater>(new Updater());
        self->log_ = std::move(options.log);
        self->on_event_ = std::move(options.on_event);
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
        if (options.app_id) o.app_id = options.app_id->c_str();
        if (options.current_version) o.current_version = options.current_version->c_str();
        if (options.trusted_root_metadata) o.trusted_root_metadata = options.trusted_root_metadata->c_str();
        if (options.trusted_public_key_b64) o.trusted_public_key_b64 = options.trusted_public_key_b64->c_str();
        o.require_os_signature = options.require_os_signature ? 1 : 0;
        if (options.platform) o.platform = options.platform->c_str();
        if (options.arch) o.arch = options.arch->c_str();
        if (options.auth_token) o.auth_token = options.auth_token->c_str();
        std::vector<distributor_http_header> hdrs;
        hdrs.reserve(options.headers.size());
        for (const auto& [k, v] : options.headers) hdrs.push_back({k.c_str(), v.c_str()});
        if (!hdrs.empty()) {
            o.headers = hdrs.data();
            o.header_count = hdrs.size();
        }
        o.auto_update = options.auto_update ? 1 : 0;
        distributor_context* ctx = nullptr;
        if (const auto st = distributor_context_create(&o, &ctx); st != DISTRIBUTOR_OK) return {nullptr, last_error(st)};
        self->ctx_ = ctx;
        if (self->on_event_) {
            (void)distributor_set_event_callback(ctx, &Updater::on_event_raw, self.get());
        }
        return {std::move(self), Error{}};
    }

    ~Updater() {
        if (ctx_ != nullptr) {
            (void)distributor_set_event_callback(ctx_, nullptr, nullptr);
            distributor_context_destroy(ctx_);
        }
    }
    Updater(const Updater&) = delete;
    Updater& operator=(const Updater&) = delete;

    std::pair<InstallInfo, Error> info() const {
        distributor_install_info raw;
        distributor_install_info_init(&raw);
        if (const auto st = distributor_get_install_info(ctx_, &raw); st != DISTRIBUTOR_OK) return {{}, last_error(st)};
        InstallInfo i{detail::take(raw.app_id), detail::take(raw.app_name), detail::take(raw.version),
                      detail::take(raw.channel), detail::take(raw.os), detail::take(raw.arch),
                      detail::take(raw.install_root), detail::take(raw.source_url), detail::take(raw.last_known_good),
                      detail::take(raw.last_error), std::nullopt, raw.in_trial != 0, raw.self_update_supported != 0,
                      detail::take(raw.install_kind), raw.auto_update != 0, detail::take(raw.cli_name),
                      detail::take(raw.cli_bin_dir), {}};
        if (raw.pending_version != nullptr) i.pending_version = raw.pending_version;
        if (raw.url_schemes != nullptr && raw.url_schemes[0] != '\0') {
            std::string_view sv(raw.url_schemes);
            std::size_t pos = 0;
            while (pos <= sv.size()) {
                const auto next = sv.find(',', pos);
                const std::string_view part = (next == std::string_view::npos) ? sv.substr(pos) : sv.substr(pos, next - pos);
                if (!part.empty()) i.url_schemes.emplace_back(part);
                if (next == std::string_view::npos) break;
                pos = next + 1;
            }
        }
        distributor_install_info_free(&raw);
        return {std::move(i), Error{}};
    }

    // Blocking; run it off the UI thread.
    std::pair<UpdateInfo, Error> check(const CheckOptions& options = {}) {
        distributor_check_options co;
        distributor_check_options_init(&co);
        if (options.feed_url) co.feed_url = options.feed_url->c_str();
        if (options.current_version) co.current_version = options.current_version->c_str();
        if (options.channel) co.channel = options.channel->c_str();
        if (options.platform) co.platform = options.platform->c_str();
        if (options.arch) co.arch = options.arch->c_str();
        if (options.auth_token) co.auth_token = options.auth_token->c_str();
        std::vector<distributor_http_header> hdrs;
        hdrs.reserve(options.headers.size());
        for (const auto& [k, v] : options.headers) hdrs.push_back({k.c_str(), v.c_str()});
        if (!hdrs.empty()) {
            co.headers = hdrs.data();
            co.header_count = hdrs.size();
        }
        co.auto_update = options.auto_update ? 1 : 0;
        if (options.allow_insecure_http) co.allow_insecure_http = *options.allow_insecure_http ? 1 : 0;

        distributor_update_info raw;
        distributor_update_info_init(&raw);
        if (const auto st = distributor_check_with_options(ctx_, &co, &raw); st != DISTRIBUTOR_OK) {
            return {{}, last_error(st)};
        }
        UpdateInfo u{raw.available != 0, raw.mandatory != 0, detail::take(raw.version), detail::take(raw.notes),
                     detail::take(raw.notes_url), raw.download_size, detail::take(raw.download_url),
                     detail::take(raw.current_version), raw.in_app_install_supported != 0, raw.using_delta != 0};
        distributor_update_info_free(&raw);
        return {std::move(u), Error{}};
    }

    // Evaluates release parameters fetched by the app from its own custom API
    // without requiring Distributor's manifest.json schema.
    std::pair<UpdateInfo, Error> evaluate_update(const RemoteRelease& rel) {
        distributor_remote_release r;
        distributor_remote_release_init(&r);
        r.version = rel.version.c_str();
        if (!rel.download_url.empty()) r.download_url = rel.download_url.c_str();
        if (!rel.sha256.empty()) r.sha256 = rel.sha256.c_str();
        if (!rel.signature.empty()) r.signature = rel.signature.c_str();
        if (!rel.key_id.empty()) r.key_id = rel.key_id.c_str();
        r.download_size = rel.download_size;
        if (!rel.notes.empty()) r.notes = rel.notes.c_str();
        if (!rel.notes_url.empty()) r.notes_url = rel.notes_url.c_str();
        r.mandatory = rel.mandatory ? 1 : 0;
        if (!rel.min_app_version.empty()) r.min_app_version = rel.min_app_version.c_str();
        if (!rel.min_os_version.empty()) r.min_os_version = rel.min_os_version.c_str();
        if (rel.current_version) r.current_version = rel.current_version->c_str();
        if (rel.platform) r.platform = rel.platform->c_str();
        if (rel.arch) r.arch = rel.arch->c_str();
        if (rel.in_app_install_supported) r.in_app_install_supported = *rel.in_app_install_supported ? 1 : 0;
        if (rel.auth_token) r.auth_token = rel.auth_token->c_str();
        std::vector<distributor_http_header> hdrs;
        hdrs.reserve(rel.headers.size());
        for (const auto& [k, v] : rel.headers) hdrs.push_back({k.c_str(), v.c_str()});
        if (!hdrs.empty()) {
            r.headers = hdrs.data();
            r.header_count = hdrs.size();
        }
        if (!rel.delta_url.empty()) r.delta_url = rel.delta_url.c_str();
        if (!rel.delta_sha256.empty()) r.delta_sha256 = rel.delta_sha256.c_str();
        r.delta_size = rel.delta_size;
        if (!rel.delta_from_version.empty()) r.delta_from_version = rel.delta_from_version.c_str();

        distributor_update_info raw;
        distributor_update_info_init(&raw);
        if (const auto st = distributor_evaluate_update(ctx_, &r, &raw); st != DISTRIBUTOR_OK) {
            return {{}, last_error(st)};
        }
        UpdateInfo u{raw.available != 0, raw.mandatory != 0, detail::take(raw.version), detail::take(raw.notes),
                     detail::take(raw.notes_url), raw.download_size, detail::take(raw.download_url),
                     detail::take(raw.current_version), raw.in_app_install_supported != 0, raw.using_delta != 0};
        distributor_update_info_free(&raw);
        return {std::move(u), Error{}};
    }

    // Verifies free disk space, write permissions, read-only mounts, elevation
    // capability, and update lock state prior to downloading.
    std::pair<PreflightResult, Error> preflight(const PreflightOptions& options = {}) const {
        distributor_preflight_options o;
        distributor_preflight_options_init(&o);
        o.required_bytes = options.required_bytes;
        o.extra_margin_bytes = options.extra_margin_bytes;
        distributor_preflight_result raw;
        distributor_preflight_result_init(&raw);
        if (const auto st = distributor_preflight(ctx_, &o, &raw); st != DISTRIBUTOR_OK) {
            return {{}, last_error(st)};
        }
        PreflightResult r;
        r.ok = raw.ok != 0;
        r.disk_space_ok = raw.disk_space_ok != 0;
        r.writable = raw.writable != 0;
        r.staging_writable = raw.staging_writable != 0;
        r.install_writable = raw.install_writable != 0;
        r.requires_elevation = raw.requires_elevation != 0;
        r.read_only_filesystem = raw.read_only_filesystem != 0;
        r.update_in_progress = raw.update_in_progress != 0;
        r.issues = raw.issues;
        r.required_bytes = raw.required_bytes;
        r.available_bytes = raw.available_bytes;
        r.shortfall_bytes = raw.shortfall_bytes;
        r.staging_available_bytes = raw.staging_available_bytes;
        r.install_available_bytes = raw.install_available_bytes;
        r.staging_path = detail::take(raw.staging_path);
        r.install_path = detail::take(raw.install_path);
        r.message = detail::take(raw.message);
        distributor_preflight_result_free(&raw);
        return {std::move(r), Error{}};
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

    // Blocking download + verification + staging with full lifecycle progress
    // (stage, using_delta, resumed_bytes, smoothed bytes_per_second, elapsed, ETA).
    Error download_ex(std::function<void(const DownloadProgress&)> progress) {
        struct Thunk {
            static void call(void* user, const distributor_progress_info* raw) {
                if (raw == nullptr) return;
                (*static_cast<std::function<void(const DownloadProgress&)>*>(user))(convert_progress(raw));
            }
        };
        const auto st = distributor_download_ex(ctx_, progress ? &Thunk::call : nullptr, progress ? &progress : nullptr);
        return st == DISTRIBUTOR_OK ? Error{} : last_error(st);
    }

    // RAII handle for an asynchronous download supporting cooperative pause/resume and cancel.
    class DownloadOperation {
    public:
        DownloadOperation() = default;
        ~DownloadOperation() {
            if (op_ != nullptr) {
                distributor_operation_cancel(op_);
                distributor_operation_destroy(op_);
            }
        }
        DownloadOperation(const DownloadOperation&) = delete;
        DownloadOperation& operator=(const DownloadOperation&) = delete;
        DownloadOperation(DownloadOperation&& other) noexcept
            : op_(std::exchange(other.op_, nullptr)), state_(std::move(other.state_)) {}
        DownloadOperation& operator=(DownloadOperation&& other) noexcept {
            if (this != &other) {
                if (op_ != nullptr) {
                    distributor_operation_cancel(op_);
                    distributor_operation_destroy(op_);
                }
                op_ = std::exchange(other.op_, nullptr);
                state_ = std::move(other.state_);
            }
            return *this;
        }

        Error pause() {
            const auto st = distributor_operation_pause(op_);
            return st == DISTRIBUTOR_OK ? Error{} : last_error(st);
        }
        Error resume() {
            const auto st = distributor_operation_resume(op_);
            return st == DISTRIBUTOR_OK ? Error{} : last_error(st);
        }
        [[nodiscard]] bool is_paused() const noexcept { return distributor_operation_is_paused(op_) != 0; }
        void cancel() noexcept { distributor_operation_cancel(op_); }

        Error wait() {
            const auto st = distributor_operation_wait(op_);
            if (st == DISTRIBUTOR_OK) return Error{};
            const std::size_t n = distributor_operation_error(op_, nullptr, 0);
            std::string msg(n + 1, '\0');
            distributor_operation_error(op_, msg.data(), msg.size());
            msg.resize(n);
            return Error{st, std::move(msg)};
        }

        [[nodiscard]] distributor_operation* native_handle() const noexcept { return op_; }

    private:
        friend class Updater;
        struct State {
            std::function<void(const DownloadProgress&)> on_progress;
            std::function<void(Error)> on_complete;
        };
        DownloadOperation(distributor_operation* op, std::unique_ptr<State> state)
            : op_(op), state_(std::move(state)) {}
        distributor_operation* op_ = nullptr;
        std::unique_ptr<State> state_;
    };

    // Starts an asynchronous download on Core's worker thread supporting pause(),
    // resume(), is_paused(), cancel(), and wait().
    std::pair<DownloadOperation, Error> start_download(std::function<void(const DownloadProgress&)> on_progress = {},
                                                       std::function<void(Error)> on_complete = {}) {
        auto state = std::make_unique<DownloadOperation::State>();
        state->on_progress = std::move(on_progress);
        state->on_complete = std::move(on_complete);
        struct Thunk {
            static void on_prog(void* user, const distributor_progress_info* raw) {
                auto* s = static_cast<DownloadOperation::State*>(user);
                if (s != nullptr && s->on_progress && raw != nullptr) s->on_progress(convert_progress(raw));
            }
            static void on_done(void* user, distributor_status st, const char* msg) {
                auto* s = static_cast<DownloadOperation::State*>(user);
                if (s != nullptr && s->on_complete) {
                    s->on_complete(st == DISTRIBUTOR_OK ? Error{} : Error{st, detail::take(msg)});
                }
            }
        };
        distributor_operation* op = nullptr;
        const auto st = distributor_download_async_ex(ctx_, state->on_progress ? &Thunk::on_prog : nullptr,
                                                      state->on_complete ? &Thunk::on_done : nullptr, state.get(), &op);
        if (st != DISTRIBUTOR_OK) return {DownloadOperation{}, last_error(st)};
        return {DownloadOperation{op, std::move(state)}, Error{}};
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

    std::pair<bool, Error> auto_update() const {
        std::int32_t enabled = 0;
        if (const auto st = distributor_get_auto_update(ctx_, &enabled); st != DISTRIBUTOR_OK) {
            return {false, last_error(st)};
        }
        return {enabled != 0, Error{}};
    }

    Error set_auto_update(bool enabled) {
        const auto st = distributor_set_auto_update(ctx_, enabled ? 1 : 0);
        return st == DISTRIBUTOR_OK ? Error{} : last_error(st);
    }

    std::pair<UserPaths, Error> user_paths() const {
        distributor_user_paths raw;
        distributor_user_paths_init(&raw);
        if (const auto st = distributor_get_user_paths(ctx_, &raw); st != DISTRIBUTOR_OK) return {{}, last_error(st)};
        UserPaths up{detail::take(raw.data_dir), detail::take(raw.config_dir), detail::take(raw.cache_dir)};
        distributor_user_paths_free(&raw);
        return {std::move(up), Error{}};
    }

    static std::pair<UserPaths, Error> user_paths_for_app(const std::string& app_id) {
        distributor_user_paths raw;
        distributor_user_paths_init(&raw);
        if (const auto st = distributor_get_user_paths_for_app(app_id.c_str(), &raw); st != DISTRIBUTOR_OK) {
            return {{}, last_error(st)};
        }
        UserPaths up{detail::take(raw.data_dir), detail::take(raw.config_dir), detail::take(raw.cache_dir)};
        distributor_user_paths_free(&raw);
        return {std::move(up), Error{}};
    }

    // Launches detached uninstaller; caller should save & exit. Preserves user data.
    Error uninstall(bool remove_desktop_integration = true, std::uint32_t exit_timeout_seconds = 120) {
        distributor_uninstall_options o;
        distributor_uninstall_options_init(&o);
        o.remove_desktop_integration = remove_desktop_integration ? 1 : 0;
        o.exit_timeout_seconds = exit_timeout_seconds;
        const auto st = distributor_uninstall(ctx_, &o);
        return st == DISTRIBUTOR_OK ? Error{} : last_error(st);
    }

    // Drains buffered structured lifecycle events emitted by Distributor Core.
    std::vector<UpdateEvent> drain_events() {
        std::vector<UpdateEvent> out;
        distributor_event raw;
        distributor_event_init(&raw);
        while (distributor_pop_event(ctx_, &raw) != 0) {
            out.push_back(convert_event(&raw));
            distributor_event_free(&raw);
            distributor_event_init(&raw);
        }
        return out;
    }

    [[nodiscard]] distributor_context* native_handle() const noexcept { return ctx_; }

private:
    Updater() = default;

    static DownloadProgress convert_progress(const distributor_progress_info* raw) {
        DownloadProgress p;
        p.stage = static_cast<ProgressStage>(raw->stage);
        p.using_delta = raw->using_delta != 0;
        p.received_bytes = raw->received_bytes;
        p.total_bytes = raw->total_bytes;
        p.resumed_bytes = raw->resumed_bytes;
        p.elapsed = std::chrono::milliseconds(raw->elapsed_ms);
        p.bytes_per_second = raw->bytes_per_second;
        if (raw->remaining_seconds >= 0.0) p.remaining_seconds = raw->remaining_seconds;
        return p;
    }

    static UpdateEvent convert_event(const distributor_event* raw) {
        UpdateEvent ev;
        ev.type = static_cast<EventType>(raw->type);
        ev.type_name = detail::take(distributor_event_type_name(raw->type));
        ev.error_code = static_cast<distributor_status>(raw->error_code);
        ev.error_name = detail::take(distributor_status_name(ev.error_code));
        ev.using_delta = raw->using_delta != 0;
        ev.attempt = raw->attempt;
        ev.timestamp_unix_ms = raw->timestamp_unix_ms;
        ev.native_error = raw->native_error;
        ev.duration_ms = raw->duration_ms;
        ev.bytes = raw->bytes;
        ev.total_bytes = raw->total_bytes;
        ev.version = detail::take(raw->version);
        ev.from_version = detail::take(raw->from_version);
        ev.message = detail::take(raw->message);
        return ev;
    }

    static void on_event_raw(void* user, const distributor_event* raw) {
        auto* self = static_cast<Updater*>(user);
        if (self != nullptr && self->on_event_ && raw != nullptr) {
            self->on_event_(convert_event(raw));
        }
    }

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
    std::function<void(const UpdateEvent&)> on_event_;
};

}  // namespace distributor::sdk
