// SPDX-License-Identifier: MIT
// Implementation of the public C ABI on top of Distributor::Core.
#include "distributor/distributor.h"

#include "core/Update.hpp"
#include "foundation/Fs.hpp"
#include "foundation/Http.hpp"

#include <condition_variable>
#include <cstdlib>
#include <cstring>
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
    bool done = false;
    distributor_status status = DISTRIBUTOR_OK;
    std::string error_message;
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
    distributor_update_info tmp{};
    tmp.struct_size = sizeof(tmp);
    tmp.available = u.available ? 1 : 0;
    tmp.mandatory = u.mandatory ? 1 : 0;
    tmp.version = dup(u.version);
    tmp.notes = dup(u.notes);
    tmp.notes_url = dup(u.notes_url);
    tmp.download_size = u.download_size;
    const std::uint32_t caller = out->struct_size;
    std::memcpy(out, &tmp, std::min<std::size_t>(caller, sizeof(tmp)));
    out->struct_size = caller;
}

distributor_status do_check(distributor_context* ctx, const CancelToken& cancel) {
    auto info = ctx->client->check(cancel);
    if (!info) return set_error(info.error());
    const std::scoped_lock lock(ctx->mutex);
    ctx->last_check = std::move(*info);
    return DISTRIBUTOR_OK;
}

distributor_status do_download(distributor_context* ctx, distributor_progress_fn progress, void* user,
                               const CancelToken& cancel) {
    std::optional<core::UpdateInfo> update;
    {
        const std::scoped_lock lock(ctx->mutex);
        update = ctx->last_check;
    }
    if (!update || !update->available) {
        return set_error(DISTRIBUTOR_E_STATE, "no update available; call distributor_check first");
    }
    ProgressFn fn;
    if (progress != nullptr) fn = [progress, user](std::uint64_t d, std::uint64_t t) { progress(user, d, t); };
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
#if defined(__linux__) || defined(_WIN32)
    caps |= DISTRIBUTOR_CAP_SELF_UPDATE;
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
        if (o.log_callback != nullptr) {
            const auto cb = o.log_callback;
            void* user = o.log_user_data;
            ctx->logger->set_sink(
                [cb, user](LogLevel level, std::string_view message) {
                    const std::string copy(message);
                    cb(user, static_cast<int32_t>(level), copy.c_str());
                },
                static_cast<LogLevel>(std::clamp<int32_t>(o.log_level, 0, 4)));
        }
        core::ClientOptions co;
        if (o.install_root != nullptr) co.install_root = fs::from_utf8(o.install_root);
        if (o.source_url != nullptr) co.source_url = o.source_url;
        if (o.channel != nullptr) co.channel = o.channel;
        co.allow_insecure_http = o.allow_insecure_http != 0;
        co.logger = ctx->logger;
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
        if (context == nullptr || out == nullptr || out->struct_size < sizeof(std::uint32_t)) {
            return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "invalid arguments");
        }
        auto info = context->client->info();
        if (!info) return set_error(info.error());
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
        const std::uint32_t caller = out->struct_size;
        if (caller < sizeof(tmp)) {
            // Older caller: free the fields it cannot see.
            distributor_install_info_free(&tmp);
            return set_error(DISTRIBUTOR_E_INCOMPATIBLE, "distributor_install_info is too small for this library");
        }
        std::memcpy(out, &tmp, sizeof(tmp));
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
}

distributor_status distributor_check(distributor_context* context, distributor_update_info* out_info) {
    return guarded([&]() -> distributor_status {
        if (context == nullptr) return set_error(DISTRIBUTOR_E_INVALID_ARGUMENT, "context is NULL");
        if (out_info != nullptr && out_info->struct_size < sizeof(distributor_update_info)) {
            return set_error(DISTRIBUTOR_E_INCOMPATIBLE, "distributor_update_info is too small for this library");
        }
        auto op = reserve(context);
        if (!op) return set_error(op.error());
        const distributor_status st = do_check(context, (*op)->cancel);
        finish(*op, st);
        if (st == DISTRIBUTOR_OK && out_info != nullptr) {
            const std::scoped_lock lock(context->mutex);
            fill_update(*context->last_check, out_info);
        }
        return st;
    });
}

distributor_status distributor_get_update_info(distributor_context* context, distributor_update_info* out_info) {
    return guarded([&]() -> distributor_status {
        if (context == nullptr || out_info == nullptr || out_info->struct_size < sizeof(distributor_update_info)) {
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
        const distributor_status st = do_download(context, progress, user_data, (*op)->cancel);
        finish(*op, st);
        return st;
    });
}


distributor_status distributor_check_async(distributor_context* context, distributor_complete_fn on_complete,
                                           void* user_data, distributor_operation** out_operation) {
    return start_async(context, on_complete, user_data, out_operation,
                       [](distributor_context* ctx, const CancelToken& cancel) { return do_check(ctx, cancel); });
}

distributor_status distributor_download_async(distributor_context* context, distributor_progress_fn progress,
                                              distributor_complete_fn on_complete, void* user_data,
                                              distributor_operation** out_operation) {
    return start_async(context, on_complete, user_data, out_operation,
                       [progress, user_data](distributor_context* ctx, const CancelToken& cancel) {
                           return do_download(ctx, progress, user_data, cancel);
                       });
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
        if (operation->state) operation->state->join();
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

}  // extern "C"
