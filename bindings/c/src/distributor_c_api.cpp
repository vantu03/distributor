// SPDX-License-Identifier: MIT
// Implementation of the public C ABI on top of Distributor::Core.
#include "distributor/distributor.h"

#include "core/Update.hpp"
#include "foundation/Fs.hpp"
#include "foundation/Http.hpp"

#include <condition_variable>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <vector>

using namespace distributor;

namespace {

thread_local std::string t_last_error;

distributor_status set_error(const Error& e) {
    t_last_error = e.describe();
    return static_cast<distributor_status>(e.code);
}

distributor_status set_error(distributor_status code, std::string message) {
    t_last_error = std::move(message);
    return code;
}

char* dup(std::string_view s) {
    auto* p = static_cast<char*>(std::malloc(s.size() + 1));
    if (p == nullptr) return nullptr;
    std::memcpy(p, s.data(), s.size());
    p[s.size()] = '\0';
    return p;
}

template <typename F>
distributor_status guarded(F&& f) noexcept {
    t_last_error.clear();
    try {
        return f();
    } catch (const std::bad_alloc&) {
        return set_error(DISTRIBUTOR_E_INTERNAL, "out of memory");
    } catch (const std::exception& e) {
        return set_error(DISTRIBUTOR_E_INTERNAL, e.what());
    } catch (...) {
        return set_error(DISTRIBUTOR_E_INTERNAL, "unknown internal error");
    }
}

// Copies a caller struct that may be older (smaller) than ours.
template <typename T>
bool read_versioned(const T* in, T& out) {
    out = T{};
    if (in == nullptr || in->struct_size < sizeof(std::uint32_t)) return false;
    std::memcpy(&out, in, std::min<std::size_t>(in->struct_size, sizeof(T)));
    out.struct_size = sizeof(T);
    return true;
}

struct OperationState {
    CancelToken cancel;
    std::mutex mutex;
    std::condition_variable cv;
    bool pausable = false;
    bool done = false;
    distributor_status status = DISTRIBUTOR_OK;
    std::string error_message;
    std::deque<distributor_progress_info> progress_queue;
    std::thread thread;
    std::once_flag joined;

    void join() {
        std::call_once(joined, [this] {
            if (thread.joinable()) {
                if (thread.get_id() == std::this_thread::get_id()) thread.detach();
                else thread.join();
            }
        });
    }
};

}  // namespace

struct distributor_context {
    std::unique_ptr<core::UpdateClient> client;
    std::shared_ptr<Logger> logger;
    std::mutex mutex;
    std::optional<core::UpdateInfo> last_check;
    std::shared_ptr<OperationState> active;  // at most one running operation
    std::mutex log_mutex;
    std::deque<std::pair<int32_t, std::string>> log_queue;
    std::mutex event_mutex;
    std::deque<core::UpdateEvent> event_queue;
    distributor_event_fn event_callback = nullptr;
    void* event_user_data = nullptr;
};

struct distributor_operation {
    std::shared_ptr<OperationState> state;
};

namespace {

Result<std::shared_ptr<OperationState>> reserve(distributor_context* ctx) {
    const std::scoped_lock lock(ctx->mutex);
    if (ctx->active) {
        std::unique_lock op_lock(ctx->active->mutex);
        if (!ctx->active->done) return fail(Errc::busy, "another update operation is running on this context");
    }
    ctx->active = std::make_shared<OperationState>();
    return ctx->active;
}

void finish(const std::shared_ptr<OperationState>& op, distributor_status status, std::string error = {}) {
    {
        const std::scoped_lock lock(op->mutex);
        op->status = status;
        op->error_message = std::move(error);
        op->done = true;
    }
    op->cv.notify_all();
}

void fill_update(const core::UpdateInfo& u, distributor_update_info* out) {
    const std::uint32_t caller = out->struct_size;
    distributor_update_info tmp{};
    tmp.struct_size = sizeof(tmp);
    tmp.available = u.available ? 1 : 0;
    tmp.mandatory = u.mandatory ? 1 : 0;
    tmp.version = dup(u.version);
    tmp.notes = dup(u.notes);
    tmp.notes_url = dup(u.notes_url);
    tmp.download_size = u.download_size;
    if (caller >= offsetof(distributor_update_info, download_url) + sizeof(tmp.download_url)) {
        tmp.download_url = dup(u.download_url);
    }
    if (caller >= offsetof(distributor_update_info, current_version) + sizeof(tmp.current_version)) {
        tmp.current_version = dup(u.current_version);
    }
    tmp.in_app_install_supported = u.in_app_install_supported ? 1 : 0;
    tmp.using_delta = u.using_delta ? 1 : 0;
    std::memcpy(out, &tmp, std::min<std::size_t>(caller, sizeof(tmp)));
    out->struct_size = caller;
}

distributor_status do_check(distributor_context* ctx, const core::CheckOptions& opts, const CancelToken& cancel) {
    auto info = ctx->client->check(opts, cancel);
    if (!info) return set_error(info.error());
    const std::scoped_lock lock(ctx->mutex);
    ctx->last_check = std::move(*info);
    return DISTRIBUTOR_OK;
}

Result<core::CheckOptions> convert_check_options(const distributor_check_options* options) {
    core::CheckOptions out;
    if (options == nullptr) return out;
    distributor_check_options o{};
    if (!read_versioned(options, o)) return fail(Errc::invalid_argument, "options.struct_size is not set");
    if (o.feed_url != nullptr) out.feed_url = o.feed_url;
    if (o.current_version != nullptr) out.current_version = o.current_version;
    if (o.channel != nullptr) out.channel = o.channel;
    if (o.platform != nullptr) out.platform = o.platform;
    if (o.arch != nullptr) out.arch = o.arch;
    if (o.auth_token != nullptr) out.auth_token = o.auth_token;
    if (o.headers != nullptr) {
        for (std::size_t i = 0; i < o.header_count; ++i) {
            if (o.headers[i].name == nullptr || o.headers[i].value == nullptr) {
                return fail(Errc::invalid_argument, "NULL HTTP header name or value");
            }
            out.headers.emplace_back(o.headers[i].name, o.headers[i].value);
        }
    }
    out.auto_update = o.auto_update != 0;
    if (o.allow_insecure_http >= 0) out.allow_insecure_http = (o.allow_insecure_http != 0);
    return out;
}

distributor_progress_info to_c_progress(const core::UpdateProgress& p) noexcept {
    distributor_progress_info out{};
    out.struct_size = sizeof(out);
    out.stage = static_cast<int32_t>(p.stage);
    out.using_delta = p.using_delta ? 1 : 0;
    out.reserved = 0;
    out.received_bytes = p.received_bytes;
    out.total_bytes = p.total_bytes;
    out.resumed_bytes = p.resumed_bytes;
    out.elapsed_ms = p.elapsed_ms;
    out.bytes_per_second = p.bytes_per_second;
    out.remaining_seconds = p.remaining_seconds;
    return out;
}

void enqueue_progress(OperationState& op, const distributor_progress_info& info) {
    const std::scoped_lock lock(op.mutex);
    constexpr std::size_t kMaxBufferedProgress = 64;
    if (op.progress_queue.size() >= kMaxBufferedProgress) {
        // Coalesce an older intermediate event in the same stage rather than
        // dropping stage transitions or completion.
        bool erased = false;
        for (std::size_t i = 0; i + 1 < op.progress_queue.size(); ++i) {
            if (op.progress_queue[i].stage == op.progress_queue[i + 1].stage &&
                op.progress_queue[i].using_delta == op.progress_queue[i + 1].using_delta &&
                op.progress_queue[i].stage != DISTRIBUTOR_PROGRESS_STAGE_COMPLETED) {
                op.progress_queue.erase(op.progress_queue.begin() + static_cast<std::ptrdiff_t>(i));
                erased = true;
                break;
            }
        }
        if (!erased) op.progress_queue.pop_front();
    }
    op.progress_queue.push_back(info);
}

distributor_status do_download_impl(distributor_context* ctx, OperationState* queue_state,
                                    distributor_progress_ex_fn progress_ex, distributor_progress_fn progress_v1,
                                    void* user, const CancelToken& cancel) {
    std::optional<core::UpdateInfo> update;
    {
        const std::scoped_lock lock(ctx->mutex);
        update = ctx->last_check;
    }
    if (!update || !update->available) {
        return set_error(DISTRIBUTOR_E_STATE, "no update available; call distributor_check first");
    }
    core::UpdateProgressFn fn;
    if (queue_state != nullptr || progress_ex != nullptr || progress_v1 != nullptr) {
        fn = [queue_state, progress_ex, progress_v1, user](const core::UpdateProgress& p) {
            const distributor_progress_info c_info = to_c_progress(p);
            if (queue_state != nullptr) {
                enqueue_progress(*queue_state, c_info);
            }
            if (progress_ex != nullptr) {
                progress_ex(user, &c_info);
            }
            if (progress_v1 != nullptr &&
                (p.stage == core::ProgressStage::downloading || p.stage == core::ProgressStage::completed)) {
                progress_v1(user, p.received_bytes, p.total_bytes);
            }
        };
    }
    auto r = ctx->client->download(*update, fn, cancel);
    if (!r) return set_error(r.error());
    return DISTRIBUTOR_OK;
}

}  // namespace

namespace {
template <typename Work>
distributor_status start_async(distributor_context* context, distributor_complete_fn on_complete, void* user_data,
                               distributor_operation** out_operation, Work work) {
    return guarded([&]() -> distributor_status {
        if (context == nullptr || out_operation == nullptr) {
            return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "invalid arguments");
        }
        *out_operation = nullptr;
        auto op = reserve(context);
        if (!op) return set_error(op.error());
        auto handle = std::make_unique<distributor_operation>();
        handle->state = *op;
        std::shared_ptr<OperationState> state = *op;
        state->thread = std::thread([context, state, on_complete, user_data, work]() noexcept {
            distributor_status st = DISTRIBUTOR_OK;
            std::string message;
            try {
                st = work(context, state->cancel);
                if (st != DISTRIBUTOR_OK) message = t_last_error;
            } catch (...) {
                st = DISTRIBUTOR_E_INTERNAL;
                message = "unknown internal error";
            }
            finish(state, st, message);
            if (on_complete != nullptr) on_complete(user_data, st, st == DISTRIBUTOR_OK ? nullptr : message.c_str());
        });
        *out_operation = handle.release();
        return DISTRIBUTOR_OK;
    });
}
}  // namespace

extern "C" {

uint32_t distributor_abi_version(void) { return DISTRIBUTOR_ABI_VERSION; }

const char* distributor_version_string(void) { return DISTRIBUTOR_VERSION_STRING; }

uint64_t distributor_capabilities(void) {
    uint64_t caps = DISTRIBUTOR_CAP_ROLLBACK | DISTRIBUTOR_CAP_DELTA;
    if (net::https_supported()) caps |= DISTRIBUTOR_CAP_HTTPS;
#if defined(__linux__) || defined(_WIN32) || defined(__APPLE__)
    if (net::https_supported()) caps |= DISTRIBUTOR_CAP_SELF_UPDATE;
#endif
    return caps;
}

size_t distributor_last_error(char* buffer, size_t capacity) {
    if (buffer != nullptr && capacity > 0) {
        const std::size_t n = std::min(capacity - 1, t_last_error.size());
        std::memcpy(buffer, t_last_error.data(), n);
        buffer[n] = '\0';
    }
    return t_last_error.size();
}

const char* distributor_status_name(distributor_status status) {
    if (status < 0 || status > DISTRIBUTOR_E_INTERNAL) return "unknown";
    return errc_name(static_cast<Errc>(status)).data();
}

void distributor_free(void* memory) { std::free(memory); }

void distributor_context_options_init(distributor_context_options* options) {
    if (options == nullptr) return;
    *options = distributor_context_options{};
    options->struct_size = sizeof(*options);
    options->log_level = DISTRIBUTOR_LOG_INFO;
}

distributor_status distributor_context_create(const distributor_context_options* options,
                                              distributor_context** out_context) {
    return guarded([&]() -> distributor_status {
        if (out_context == nullptr) return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "out_context is NULL");
        *out_context = nullptr;
        distributor_context_options o{};
        if (options != nullptr && !read_versioned(options, o)) {
            return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "options.struct_size is not set");
        }
        if (options == nullptr) distributor_context_options_init(&o);
        auto ctx = std::make_unique<distributor_context>();
        ctx->logger = std::make_shared<Logger>();
        auto* raw_ctx = ctx.get();
        const auto cb = o.log_callback;
        void* user = o.log_user_data;
        ctx->logger->set_sink(
            [raw_ctx, cb, user](LogLevel level, std::string_view message) {
                const std::string copy(message);
                {
                    const std::scoped_lock lk(raw_ctx->log_mutex);
                    if (raw_ctx->log_queue.size() >= 256) raw_ctx->log_queue.pop_front();
                    raw_ctx->log_queue.emplace_back(static_cast<int32_t>(level), copy);
                }
                if (cb != nullptr) cb(user, static_cast<int32_t>(level), copy.c_str());
            },
            static_cast<LogLevel>(std::clamp<int32_t>(o.log_level, 0, 4)));
        core::ClientOptions co;
        if (o.install_root != nullptr) co.install_root = fs::from_utf8(o.install_root);
        if (o.source_url != nullptr) co.source_url = o.source_url;
        if (o.channel != nullptr) co.channel = o.channel;
        co.allow_insecure_http = o.allow_insecure_http != 0;
        co.logger = ctx->logger;
        co.event_sink = [raw_ctx](const core::UpdateEvent& ev) {
            distributor_event_fn ecb = nullptr;
            void* euser = nullptr;
            {
                const std::scoped_lock lk(raw_ctx->event_mutex);
                constexpr std::size_t kMaxBufferedEvents = 256;
                if (raw_ctx->event_queue.size() >= kMaxBufferedEvents) {
                    raw_ctx->event_queue.pop_front();
                }
                raw_ctx->event_queue.push_back(ev);
                ecb = raw_ctx->event_callback;
                euser = raw_ctx->event_user_data;
            }
            if (ecb != nullptr) {
                distributor_event c_ev{};
                c_ev.struct_size = sizeof(c_ev);
                c_ev.type = static_cast<int32_t>(ev.type);
                c_ev.error_code = static_cast<int32_t>(ev.error_code);
                c_ev.using_delta = ev.using_delta ? 1 : 0;
                c_ev.attempt = ev.attempt;
                c_ev.timestamp_unix_ms = ev.timestamp_unix_ms;
                c_ev.native_error = ev.native_error;
                c_ev.duration_ms = ev.duration_ms;
                c_ev.bytes = ev.bytes;
                c_ev.total_bytes = ev.total_bytes;
                c_ev.version = const_cast<char*>(ev.version.c_str());
                c_ev.from_version = const_cast<char*>(ev.from_version.c_str());
                c_ev.message = const_cast<char*>(ev.message.c_str());
                ecb(euser, &c_ev);
            }
        };
        if (o.app_id != nullptr) co.app_id = o.app_id;
        if (o.current_version != nullptr) co.current_version = o.current_version;
        if (o.trusted_root_metadata != nullptr) co.trusted_root_metadata = o.trusted_root_metadata;
        if (o.trusted_public_key_b64 != nullptr) co.trusted_public_key_b64 = o.trusted_public_key_b64;
        co.require_os_signature = o.require_os_signature != 0;
        if (o.platform != nullptr) co.platform = o.platform;
        if (o.arch != nullptr) co.arch = o.arch;
        if (o.auth_token != nullptr) co.auth_token = o.auth_token;
        if (o.headers != nullptr) {
            for (std::size_t i = 0; i < o.header_count; ++i) {
                if (o.headers[i].name == nullptr || o.headers[i].value == nullptr) {
                    return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "NULL HTTP header name or value");
                }
                co.headers.emplace_back(o.headers[i].name, o.headers[i].value);
            }
        }
        co.auto_update = o.auto_update != 0;
        auto client = core::UpdateClient::open(co);
        if (!client) return set_error(client.error());
        ctx->client = std::move(*client);
        *out_context = ctx.release();
        return DISTRIBUTOR_OK;
    });
}

void distributor_context_destroy(distributor_context* context) {
    if (context == nullptr) return;
    try {
        std::shared_ptr<OperationState> active;
        {
            const std::scoped_lock lock(context->mutex);
            active = context->active;
        }
        if (active) {
            active->cancel.cancel();
            active->join();
        }
        {
            const std::scoped_lock lk(context->event_mutex);
            context->event_callback = nullptr;
            context->event_user_data = nullptr;
        }
    } catch (...) {
    }
    delete context;
}

void distributor_install_info_init(distributor_install_info* info) {
    if (info == nullptr) return;
    *info = distributor_install_info{};
    info->struct_size = sizeof(*info);
}

distributor_status distributor_get_install_info(distributor_context* context, distributor_install_info* out) {
    return guarded([&]() -> distributor_status {
        if (context == nullptr || out == nullptr ||
            out->struct_size < offsetof(distributor_install_info, self_update_supported) + sizeof(int32_t)) {
            return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "invalid arguments");
        }
        auto info = context->client->info();
        if (!info) return set_error(info.error());
        const std::uint32_t caller = out->struct_size;
        distributor_install_info tmp{};
        tmp.struct_size = sizeof(tmp);
        tmp.app_id = dup(info->app_id);
        tmp.app_name = dup(info->app_name);
        tmp.version = dup(info->version);
        tmp.channel = dup(info->channel);
        tmp.os = dup(info->os);
        tmp.arch = dup(info->arch);
        tmp.install_root = dup(fs::to_utf8(info->root));
        tmp.source_url = dup(info->source_url);
        tmp.pending_version = info->pending ? dup(*info->pending) : nullptr;
        tmp.last_known_good = dup(info->last_known_good);
        tmp.last_error = dup(info->last_error);
        tmp.in_trial = info->in_trial ? 1 : 0;
        tmp.self_update_supported = info->self_update_supported ? 1 : 0;
        if (caller >= offsetof(distributor_install_info, install_kind) + sizeof(tmp.install_kind)) {
            tmp.install_kind = dup(info->install_kind);
        }
        tmp.auto_update = info->auto_update ? 1 : 0;
        if (caller >= offsetof(distributor_install_info, cli_name) + sizeof(tmp.cli_name)) {
            tmp.cli_name = dup(info->cli_name);
        }
        if (caller >= offsetof(distributor_install_info, cli_bin_dir) + sizeof(tmp.cli_bin_dir)) {
            tmp.cli_bin_dir = dup(info->cli_bin_dir);
        }
        if (caller >= offsetof(distributor_install_info, url_schemes) + sizeof(tmp.url_schemes)) {
            tmp.url_schemes = dup(package::join_url_schemes(info->url_schemes));
        }
        std::memcpy(out, &tmp, std::min<std::size_t>(caller, sizeof(tmp)));
        out->struct_size = caller;
        return DISTRIBUTOR_OK;
    });
}

void distributor_install_info_free(distributor_install_info* info) {
    if (info == nullptr) return;
    for (char** p : {&info->app_id, &info->app_name, &info->version, &info->channel, &info->os, &info->arch,
                     &info->install_root, &info->source_url, &info->pending_version, &info->last_known_good,
                     &info->last_error}) {
        std::free(*p);
        *p = nullptr;
    }
    if (info->struct_size >= offsetof(distributor_install_info, install_kind) + sizeof(info->install_kind)) {
        std::free(info->install_kind);
        info->install_kind = nullptr;
    }
    if (info->struct_size >= offsetof(distributor_install_info, cli_name) + sizeof(info->cli_name)) {
        std::free(info->cli_name);
        info->cli_name = nullptr;
    }
    if (info->struct_size >= offsetof(distributor_install_info, cli_bin_dir) + sizeof(info->cli_bin_dir)) {
        std::free(info->cli_bin_dir);
        info->cli_bin_dir = nullptr;
    }
    if (info->struct_size >= offsetof(distributor_install_info, url_schemes) + sizeof(info->url_schemes)) {
        std::free(info->url_schemes);
        info->url_schemes = nullptr;
    }
}

void distributor_update_info_init(distributor_update_info* info) {
    if (info == nullptr) return;
    *info = distributor_update_info{};
    info->struct_size = sizeof(*info);
}

void distributor_update_info_free(distributor_update_info* info) {
    if (info == nullptr) return;
    std::free(info->version);
    std::free(info->notes);
    std::free(info->notes_url);
    info->version = info->notes = info->notes_url = nullptr;
    if (info->struct_size >= offsetof(distributor_update_info, download_url) + sizeof(info->download_url)) {
        std::free(info->download_url);
        info->download_url = nullptr;
    }
    if (info->struct_size >= offsetof(distributor_update_info, current_version) + sizeof(info->current_version)) {
        std::free(info->current_version);
        info->current_version = nullptr;
    }
}

void distributor_check_options_init(distributor_check_options* options) {
    if (options == nullptr) return;
    *options = distributor_check_options{};
    options->struct_size = sizeof(*options);
    options->auto_update = 0;
    options->allow_insecure_http = -1;
}

distributor_status distributor_check(distributor_context* context, distributor_update_info* out_info) {
    return distributor_check_with_options(context, nullptr, out_info);
}

distributor_status distributor_check_with_options(distributor_context* context,
                                                  const distributor_check_options* options,
                                                  distributor_update_info* out_info) {
    return guarded([&]() -> distributor_status {
        if (context == nullptr) return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "context is NULL");
        if (out_info != nullptr &&
            out_info->struct_size < offsetof(distributor_update_info, download_size) + sizeof(uint64_t)) {
            return set_error(DISTRIBUTOR_E_INCOMPATIBLE, "distributor_update_info is too small for this library");
        }
        auto co = convert_check_options(options);
        if (!co) return set_error(co.error());
        auto op = reserve(context);
        if (!op) return set_error(op.error());
        const distributor_status st = do_check(context, *co, (*op)->cancel);
        finish(*op, st);
        if (st == DISTRIBUTOR_OK && out_info != nullptr) {
            const std::scoped_lock lock(context->mutex);
            fill_update(*context->last_check, out_info);
        }
        return st;
    });
}

void distributor_remote_release_init(distributor_remote_release* release) {
    if (release == nullptr) return;
    *release = distributor_remote_release{};
    release->struct_size = sizeof(*release);
    release->in_app_install_supported = -1;
}

distributor_status distributor_evaluate_update(distributor_context* context,
                                               const distributor_remote_release* release,
                                               distributor_update_info* out_info) {
    return guarded([&]() -> distributor_status {
        if (context == nullptr || release == nullptr) {
            return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "context and release are required");
        }
        if (out_info != nullptr &&
            out_info->struct_size < offsetof(distributor_update_info, download_size) + sizeof(uint64_t)) {
            return set_error(DISTRIBUTOR_E_INCOMPATIBLE, "distributor_update_info is too small for this library");
        }
        distributor_remote_release r{};
        if (!read_versioned(release, r)) {
            return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "release.struct_size is not set");
        }
        core::RemoteReleaseInput in;
        if (r.version != nullptr) in.version = r.version;
        if (r.download_url != nullptr) in.download_url = r.download_url;
        if (r.sha256 != nullptr) in.sha256 = r.sha256;
        if (r.signature != nullptr) in.signature = r.signature;
        if (r.key_id != nullptr) in.key_id = r.key_id;
        in.download_size = r.download_size;
        if (r.notes != nullptr) in.notes = r.notes;
        if (r.notes_url != nullptr) in.notes_url = r.notes_url;
        in.mandatory = r.mandatory != 0;
        if (r.min_app_version != nullptr) in.min_app_version = r.min_app_version;
        if (r.min_os_version != nullptr) in.min_os_version = r.min_os_version;
        if (r.current_version != nullptr) in.current_version = r.current_version;
        if (r.platform != nullptr) in.platform = r.platform;
        if (r.arch != nullptr) in.arch = r.arch;
        in.in_app_install_supported = r.in_app_install_supported;
        if (r.auth_token != nullptr) in.auth_token = r.auth_token;
        if (r.headers != nullptr) {
            for (std::size_t i = 0; i < r.header_count; ++i) {
                if (r.headers[i].name == nullptr || r.headers[i].value == nullptr) {
                    return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "NULL HTTP header name or value");
                }
                in.headers.emplace_back(r.headers[i].name, r.headers[i].value);
            }
        }
        if (r.delta_url != nullptr) in.delta_url = r.delta_url;
        if (r.delta_sha256 != nullptr) in.delta_sha256 = r.delta_sha256;
        in.delta_size = r.delta_size;
        if (r.delta_from_version != nullptr) in.delta_from_version = r.delta_from_version;
        auto evaluated = context->client->evaluate_remote_release(in);
        if (!evaluated) return set_error(evaluated.error());
        {
            const std::scoped_lock lock(context->mutex);
            context->last_check = *evaluated;
        }
        if (out_info != nullptr) fill_update(*evaluated, out_info);
        return DISTRIBUTOR_OK;
    });
}

distributor_status distributor_get_update_info(distributor_context* context, distributor_update_info* out_info) {
    return guarded([&]() -> distributor_status {
        if (context == nullptr || out_info == nullptr ||
            out_info->struct_size < offsetof(distributor_update_info, download_size) + sizeof(uint64_t)) {
            return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "invalid arguments");
        }
        const std::scoped_lock lock(context->mutex);
        if (!context->last_check) return set_error(DISTRIBUTOR_E_STATE, "no check has completed yet");
        fill_update(*context->last_check, out_info);
        return DISTRIBUTOR_OK;
    });
}

distributor_status distributor_download(distributor_context* context, distributor_progress_fn progress,
                                        void* user_data) {
    return guarded([&]() -> distributor_status {
        if (context == nullptr) return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "context is NULL");
        auto op = reserve(context);
        if (!op) return set_error(op.error());
        const distributor_status st = do_download_impl(context, nullptr, nullptr, progress, user_data, (*op)->cancel);
        finish(*op, st);
        return st;
    });
}

void distributor_progress_info_init(distributor_progress_info* info) {
    if (info == nullptr) return;
    *info = distributor_progress_info{};
    info->struct_size = sizeof(*info);
    info->remaining_seconds = -1.0;
}

distributor_status distributor_download_ex(distributor_context* context, distributor_progress_ex_fn progress,
                                           void* user_data) {
    return guarded([&]() -> distributor_status {
        if (context == nullptr) return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "context is NULL");
        auto op = reserve(context);
        if (!op) return set_error(op.error());
        const distributor_status st = do_download_impl(context, nullptr, progress, nullptr, user_data, (*op)->cancel);
        finish(*op, st);
        return st;
    });
}


distributor_status distributor_check_async(distributor_context* context, distributor_complete_fn on_complete,
                                           void* user_data, distributor_operation** out_operation) {
    return distributor_check_async_with_options(context, nullptr, on_complete, user_data, out_operation);
}

distributor_status distributor_check_async_with_options(distributor_context* context,
                                                        const distributor_check_options* options,
                                                        distributor_complete_fn on_complete, void* user_data,
                                                        distributor_operation** out_operation) {
    auto co = convert_check_options(options);
    if (!co) return set_error(co.error());
    core::CheckOptions copied = std::move(*co);
    return start_async(context, on_complete, user_data, out_operation,
                       [opts = std::move(copied)](distributor_context* ctx, const CancelToken& cancel) {
                           return do_check(ctx, opts, cancel);
                       });
}

distributor_status distributor_download_async(distributor_context* context, distributor_progress_fn progress,
                                              distributor_complete_fn on_complete, void* user_data,
                                              distributor_operation** out_operation) {
    return guarded([&]() -> distributor_status {
        if (context == nullptr || out_operation == nullptr) {
            return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "invalid arguments");
        }
        *out_operation = nullptr;
        auto op = reserve(context);
        if (!op) return set_error(op.error());
        (*op)->pausable = true;
        auto handle = std::make_unique<distributor_operation>();
        handle->state = *op;
        std::shared_ptr<OperationState> state = *op;
        state->thread = std::thread([context, state, progress, on_complete, user_data]() noexcept {
            distributor_status st = DISTRIBUTOR_OK;
            std::string message;
            try {
                st = do_download_impl(context, nullptr, nullptr, progress, user_data, state->cancel);
                if (st != DISTRIBUTOR_OK) message = t_last_error;
            } catch (...) {
                st = DISTRIBUTOR_E_INTERNAL;
                message = "unknown internal error";
            }
            finish(state, st, message);
            if (on_complete != nullptr) on_complete(user_data, st, st == DISTRIBUTOR_OK ? nullptr : message.c_str());
        });
        *out_operation = handle.release();
        return DISTRIBUTOR_OK;
    });
}

distributor_status distributor_download_async_ex(distributor_context* context, distributor_progress_ex_fn progress,
                                                 distributor_complete_fn on_complete, void* user_data,
                                                 distributor_operation** out_operation) {
    return guarded([&]() -> distributor_status {
        if (context == nullptr || out_operation == nullptr) {
            return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "invalid arguments");
        }
        *out_operation = nullptr;
        auto op = reserve(context);
        if (!op) return set_error(op.error());
        (*op)->pausable = true;
        auto handle = std::make_unique<distributor_operation>();
        handle->state = *op;
        std::shared_ptr<OperationState> state = *op;
        state->thread = std::thread([context, state, progress, on_complete, user_data]() noexcept {
            distributor_status st = DISTRIBUTOR_OK;
            std::string message;
            try {
                st = do_download_impl(context, state.get(), progress, nullptr, user_data, state->cancel);
                if (st != DISTRIBUTOR_OK) message = t_last_error;
            } catch (...) {
                st = DISTRIBUTOR_E_INTERNAL;
                message = "unknown internal error";
            }
            finish(state, st, message);
            if (on_complete != nullptr) on_complete(user_data, st, st == DISTRIBUTOR_OK ? nullptr : message.c_str());
        });
        *out_operation = handle.release();
        return DISTRIBUTOR_OK;
    });
}

int32_t distributor_operation_pop_progress(distributor_operation* operation, distributor_progress_info* out_info) {
    if (operation == nullptr || !operation->state || out_info == nullptr ||
        out_info->struct_size < sizeof(std::uint32_t)) {
        return 0;
    }
    distributor_progress_info next{};
    {
        const std::scoped_lock lock(operation->state->mutex);
        if (operation->state->progress_queue.empty()) return 0;
        next = operation->state->progress_queue.front();
        operation->state->progress_queue.pop_front();
    }
    const std::uint32_t caller = out_info->struct_size;
    std::memcpy(out_info, &next, std::min<std::size_t>(caller, sizeof(next)));
    out_info->struct_size = caller;
    return 1;
}

distributor_status distributor_operation_pause(distributor_operation* operation) {
    return guarded([&]() -> distributor_status {
        if (operation == nullptr || !operation->state) {
            return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "operation is NULL");
        }
        auto& st = *operation->state;
        {
            const std::scoped_lock lock(st.mutex);
            if (!st.pausable) {
                return set_error(DISTRIBUTOR_E_UNSUPPORTED, "operation does not support pause/resume");
            }
            if (st.done || st.cancel.cancelled()) {
                return set_error(DISTRIBUTOR_E_STATE, "operation is no longer active");
            }
        }
        st.cancel.pause();
        return DISTRIBUTOR_OK;
    });
}

distributor_status distributor_operation_resume(distributor_operation* operation) {
    return guarded([&]() -> distributor_status {
        if (operation == nullptr || !operation->state) {
            return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "operation is NULL");
        }
        auto& st = *operation->state;
        {
            const std::scoped_lock lock(st.mutex);
            if (!st.pausable) {
                return set_error(DISTRIBUTOR_E_UNSUPPORTED, "operation does not support pause/resume");
            }
            if (st.done || st.cancel.cancelled()) {
                return set_error(DISTRIBUTOR_E_STATE, "operation is no longer active");
            }
        }
        st.cancel.resume();
        return DISTRIBUTOR_OK;
    });
}

int32_t distributor_operation_is_paused(distributor_operation* operation) {
    if (operation == nullptr || !operation->state) return 0;
    auto& st = *operation->state;
    {
        const std::scoped_lock lock(st.mutex);
        if (st.done) return 0;
    }
    return st.cancel.paused() ? 1 : 0;
}

void distributor_operation_cancel(distributor_operation* operation) {
    if (operation != nullptr && operation->state) operation->state->cancel.cancel();
}

distributor_status distributor_operation_wait(distributor_operation* operation) {
    if (operation == nullptr || !operation->state) return DISTRIBUTOR_E_INVALID_ARGUMENT;
    std::unique_lock lock(operation->state->mutex);
    operation->state->cv.wait(lock, [&] { return operation->state->done; });
    return operation->state->status;
}

size_t distributor_operation_error(distributor_operation* operation, char* buffer, size_t capacity) {
    if (operation == nullptr || !operation->state) {
        if (buffer != nullptr && capacity > 0) buffer[0] = '\0';
        return 0;
    }
    const std::scoped_lock lock(operation->state->mutex);
    const std::string& msg = operation->state->error_message;
    if (buffer != nullptr && capacity > 0) {
        const std::size_t n = std::min(capacity - 1, msg.size());
        std::memcpy(buffer, msg.data(), n);
        buffer[n] = '\0';
    }
    return msg.size();
}

void distributor_operation_destroy(distributor_operation* operation) {
    if (operation == nullptr) return;
    try {
        if (operation->state) {
            if (operation->state->cancel.paused()) {
                operation->state->cancel.cancel();
            }
            operation->state->join();
        }
    } catch (...) {
    }
    delete operation;
}

void distributor_apply_options_init(distributor_apply_options* options) {
    if (options == nullptr) return;
    *options = distributor_apply_options{};
    options->struct_size = sizeof(*options);
    options->restart = 1;
}

distributor_status distributor_apply(distributor_context* context, const distributor_apply_options* options) {
    return guarded([&]() -> distributor_status {
        if (context == nullptr) return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "context is NULL");
        distributor_apply_options o{};
        if (options != nullptr) {
            if (!read_versioned(options, o)) return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "options.struct_size is not set");
        } else {
            distributor_apply_options_init(&o);
        }
        core::ApplyOptions ao;
        ao.restart = o.restart != 0;
        if (o.exit_timeout_seconds != 0) ao.exit_timeout = std::chrono::seconds(o.exit_timeout_seconds);
        if (o.restart_args != nullptr) {
            for (std::size_t i = 0; i < o.restart_arg_count; ++i) {
                if (o.restart_args[i] == nullptr) return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "NULL restart argument");
                ao.restart_args.emplace_back(o.restart_args[i]);
            }
        }
        auto r = context->client->apply(ao);
        if (!r) return set_error(r.error());
        return DISTRIBUTOR_OK;
    });
}

distributor_status distributor_mark_healthy(distributor_context* context, int32_t* out_changed) {
    return guarded([&]() -> distributor_status {
        if (context == nullptr) return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "context is NULL");
        auto r = context->client->mark_healthy();
        if (!r) return set_error(r.error());
        if (out_changed != nullptr) *out_changed = *r ? 1 : 0;
        return DISTRIBUTOR_OK;
    });
}

distributor_status distributor_rollback(distributor_context* context) {
    return guarded([&]() -> distributor_status {
        if (context == nullptr) return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "context is NULL");
        auto r = context->client->rollback();
        if (!r) return set_error(r.error());
        return DISTRIBUTOR_OK;
    });
}

void distributor_user_paths_init(distributor_user_paths* paths) {
    if (paths == nullptr) return;
    *paths = distributor_user_paths{};
    paths->struct_size = sizeof(*paths);
}

static distributor_status fill_user_paths(const core::UserPaths& up, distributor_user_paths* out) {
    if (out == nullptr || out->struct_size < sizeof(distributor_user_paths)) {
        return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "invalid user_paths output buffer");
    }
    const std::uint32_t caller = out->struct_size;
    distributor_user_paths tmp{};
    tmp.struct_size = sizeof(tmp);
    tmp.data_dir = dup(fs::to_utf8(up.data_dir));
    tmp.config_dir = dup(fs::to_utf8(up.config_dir));
    tmp.cache_dir = dup(fs::to_utf8(up.cache_dir));
    std::memcpy(out, &tmp, std::min<std::size_t>(caller, sizeof(tmp)));
    out->struct_size = caller;
    return DISTRIBUTOR_OK;
}

distributor_status distributor_get_user_paths(distributor_context* context, distributor_user_paths* out_paths) {
    return guarded([&]() -> distributor_status {
        if (context == nullptr || out_paths == nullptr) {
            return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "invalid arguments");
        }
        auto up = context->client->user_paths();
        if (!up) return set_error(up.error());
        return fill_user_paths(*up, out_paths);
    });
}

distributor_status distributor_get_user_paths_for_app(const char* app_id, distributor_user_paths* out_paths) {
    return guarded([&]() -> distributor_status {
        if (app_id == nullptr || out_paths == nullptr) {
            return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "invalid arguments");
        }
        auto up = core::user_paths_for(app_id);
        if (!up) return set_error(up.error());
        return fill_user_paths(*up, out_paths);
    });
}

void distributor_user_paths_free(distributor_user_paths* paths) {
    if (paths == nullptr) return;
    std::free(paths->data_dir);
    std::free(paths->config_dir);
    std::free(paths->cache_dir);
    paths->data_dir = paths->config_dir = paths->cache_dir = nullptr;
}

distributor_status distributor_get_auto_update(distributor_context* context, int32_t* out_enabled) {
    return guarded([&]() -> distributor_status {
        if (context == nullptr || out_enabled == nullptr) {
            return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "invalid arguments");
        }
        auto r = context->client->auto_update();
        if (!r) return set_error(r.error());
        *out_enabled = *r ? 1 : 0;
        return DISTRIBUTOR_OK;
    });
}

distributor_status distributor_set_auto_update(distributor_context* context, int32_t enabled) {
    return guarded([&]() -> distributor_status {
        if (context == nullptr) return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "context is NULL");
        auto r = context->client->set_auto_update(enabled != 0);
        if (!r) return set_error(r.error());
        return DISTRIBUTOR_OK;
    });
}

void distributor_uninstall_options_init(distributor_uninstall_options* options) {
    if (options == nullptr) return;
    *options = distributor_uninstall_options{};
    options->struct_size = sizeof(*options);
    options->remove_desktop_integration = 1;
}

void distributor_preflight_options_init(distributor_preflight_options* options) {
    if (options == nullptr) return;
    *options = distributor_preflight_options{};
    options->struct_size = sizeof(*options);
}

void distributor_preflight_result_init(distributor_preflight_result* result) {
    if (result == nullptr) return;
    *result = distributor_preflight_result{};
    result->struct_size = sizeof(*result);
}

void distributor_preflight_result_free(distributor_preflight_result* result) {
    if (result == nullptr) return;
    std::free(result->staging_path);
    std::free(result->install_path);
    std::free(result->message);
    result->staging_path = result->install_path = result->message = nullptr;
}

distributor_status distributor_preflight(distributor_context* context,
                                         const distributor_preflight_options* options,
                                         distributor_preflight_result* out_result) {
    return guarded([&]() -> distributor_status {
        if (context == nullptr || out_result == nullptr ||
            out_result->struct_size < sizeof(std::uint32_t)) {
            return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "invalid arguments");
        }
        distributor_preflight_options o{};
        if (options != nullptr) {
            if (!read_versioned(options, o)) {
                return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "options.struct_size is not set");
            }
        } else {
            distributor_preflight_options_init(&o);
        }
        core::PreflightOptions po;
        po.required_bytes_override = o.required_bytes;
        po.extra_margin_bytes = o.extra_margin_bytes;

        std::optional<core::UpdateInfo> last_update;
        {
            const std::scoped_lock lock(context->mutex);
            last_update = context->last_check;
        }
        const core::UpdateInfo* update_ptr = (last_update && last_update->available) ? &(*last_update) : nullptr;
        auto res = context->client->preflight(update_ptr, po);
        if (!res) return set_error(res.error());

        const std::uint32_t caller = out_result->struct_size;
        distributor_preflight_result tmp{};
        tmp.struct_size = sizeof(tmp);
        tmp.ok = res->ok ? 1 : 0;
        tmp.disk_space_ok = res->disk_space_ok ? 1 : 0;
        tmp.writable = res->writable ? 1 : 0;
        tmp.staging_writable = res->staging_writable ? 1 : 0;
        tmp.install_writable = res->install_writable ? 1 : 0;
        tmp.requires_elevation = res->requires_elevation ? 1 : 0;
        tmp.read_only_filesystem = res->read_only_filesystem ? 1 : 0;
        tmp.update_in_progress = res->update_in_progress ? 1 : 0;
        tmp.issues = res->issues;
        tmp.required_bytes = res->required_bytes;
        tmp.available_bytes = res->available_bytes;
        tmp.shortfall_bytes = res->shortfall_bytes;
        tmp.staging_available_bytes = res->staging_available_bytes;
        tmp.install_available_bytes = res->install_available_bytes;
        if (caller >= offsetof(distributor_preflight_result, staging_path) + sizeof(tmp.staging_path)) {
            tmp.staging_path = dup(res->staging_path);
        }
        if (caller >= offsetof(distributor_preflight_result, install_path) + sizeof(tmp.install_path)) {
            tmp.install_path = dup(res->install_path);
        }
        if (caller >= offsetof(distributor_preflight_result, message) + sizeof(tmp.message)) {
            tmp.message = dup(res->message);
        }
        std::memcpy(out_result, &tmp, std::min<std::size_t>(caller, sizeof(tmp)));
        out_result->struct_size = caller;
        return DISTRIBUTOR_OK;
    });
}

distributor_status distributor_uninstall(distributor_context* context, const distributor_uninstall_options* options) {
    return guarded([&]() -> distributor_status {
        if (context == nullptr) return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "context is NULL");
        distributor_uninstall_options o{};
        if (options != nullptr) {
            if (!read_versioned(options, o)) return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "options.struct_size is not set");
        } else {
            distributor_uninstall_options_init(&o);
        }
        core::UninstallCallOptions uo;
        uo.remove_desktop_integration = o.remove_desktop_integration != 0;
        if (o.exit_timeout_seconds != 0) uo.exit_timeout = std::chrono::seconds(o.exit_timeout_seconds);
        auto r = context->client->uninstall(uo);
        if (!r) return set_error(r.error());
        return DISTRIBUTOR_OK;
    });
}

size_t distributor_pop_log(distributor_context* context, int32_t* out_level, char* buffer, size_t capacity) {
    if (context == nullptr) {
        if (buffer != nullptr && capacity > 0) buffer[0] = '\0';
        return 0;
    }
    const std::scoped_lock lk(context->log_mutex);
    if (context->log_queue.empty()) {
        if (buffer != nullptr && capacity > 0) buffer[0] = '\0';
        return 0;
    }
    const auto entry = std::move(context->log_queue.front());
    context->log_queue.pop_front();
    if (out_level != nullptr) *out_level = entry.first;
    if (buffer != nullptr && capacity > 0) {
        const std::size_t n = std::min(capacity - 1, entry.second.size());
        std::memcpy(buffer, entry.second.data(), n);
        buffer[n] = '\0';
    }
    return entry.second.size();
}

const char* distributor_event_type_name(int32_t event_type) {
    if (event_type < DISTRIBUTOR_EVENT_CHECK_STARTED || event_type > DISTRIBUTOR_EVENT_DOWNLOAD_RESUMED) {
        return "unknown";
    }
    return core::update_event_type_name(static_cast<core::UpdateEventType>(event_type)).data();
}

void distributor_event_init(distributor_event* event) {
    if (event == nullptr) return;
    *event = distributor_event{};
    event->struct_size = sizeof(*event);
}

void distributor_event_free(distributor_event* event) {
    if (event == nullptr) return;
    std::free(event->version);
    std::free(event->from_version);
    std::free(event->message);
    event->version = event->from_version = event->message = nullptr;
}

int32_t distributor_pop_event(distributor_context* context, distributor_event* out_event) {
    if (context == nullptr || out_event == nullptr || out_event->struct_size < sizeof(std::uint32_t)) {
        return 0;
    }
    core::UpdateEvent ev;
    {
        const std::scoped_lock lk(context->event_mutex);
        if (context->event_queue.empty()) return 0;
        ev = std::move(context->event_queue.front());
        context->event_queue.pop_front();
    }
    const std::uint32_t caller = out_event->struct_size;
    distributor_event tmp{};
    tmp.struct_size = sizeof(tmp);
    tmp.type = static_cast<int32_t>(ev.type);
    tmp.error_code = static_cast<int32_t>(ev.error_code);
    tmp.using_delta = ev.using_delta ? 1 : 0;
    tmp.attempt = ev.attempt;
    tmp.timestamp_unix_ms = ev.timestamp_unix_ms;
    tmp.native_error = ev.native_error;
    tmp.duration_ms = ev.duration_ms;
    tmp.bytes = ev.bytes;
    tmp.total_bytes = ev.total_bytes;
    if (caller >= offsetof(distributor_event, version) + sizeof(tmp.version)) {
        tmp.version = dup(ev.version);
    }
    if (caller >= offsetof(distributor_event, from_version) + sizeof(tmp.from_version)) {
        tmp.from_version = dup(ev.from_version);
    }
    if (caller >= offsetof(distributor_event, message) + sizeof(tmp.message)) {
        tmp.message = dup(ev.message);
    }
    std::memcpy(out_event, &tmp, std::min<std::size_t>(caller, sizeof(tmp)));
    out_event->struct_size = caller;
    return 1;
}

distributor_status distributor_set_event_callback(distributor_context* context, distributor_event_fn callback,
                                                  void* user_data) {
    return guarded([&]() -> distributor_status {
        if (context == nullptr) return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "context is NULL");
        const std::scoped_lock lk(context->event_mutex);
        context->event_callback = callback;
        context->event_user_data = callback != nullptr ? user_data : nullptr;
        return DISTRIBUTOR_OK;
    });
}

}  // extern "C"
