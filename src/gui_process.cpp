/**
 * @file gui_process.cpp
 * @brief Implementation of asynchronous bounded GSubprocess runner for Linux Face Unlock GUI.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#include "gui_process.hpp"

#include <algorithm>
#include <utility>

namespace {

constexpr size_t MAX_SUBPROCESS_OUTPUT_BYTES = 64 * 1024;
constexpr guint SUBPROCESS_TIMEOUT_SECONDS = 15;

std::string bytes_to_valid_utf8(const std::string& raw) {
    if (raw.empty()) {
        return {};
    }
    gchar* valid = g_utf8_make_valid(raw.data(), static_cast<gssize>(raw.size()));
    std::string result = valid ? valid : "";
    g_free(valid);
    return result;
}

struct AsyncCmdContext {
    GSubprocess* proc = nullptr;
    GCancellable* caller_cancellable = nullptr;
    GCancellable* work_cancellable = nullptr;
    gulong caller_cancel_handler_id = 0;
    gulong work_cancel_handler_id = 0;
    GSource* timeout_source = nullptr;
    std::shared_ptr<std::atomic<bool>> ui_alive;
    std::function<void(const AsyncCommandResult&)> callback;
    GInputStream* stdout_stream = nullptr;
    GInputStream* stderr_stream = nullptr;
    std::string stdout_raw;
    std::string stderr_raw;
    char stdout_buf[4096]{};
    char stderr_buf[4096]{};
    int pending_ops = 0;
    std::atomic<bool> caller_cancelled{false};
    bool timed_out = false;
    AsyncCommandResult result;
};

gboolean on_timeout(gpointer user_data) {
    auto* ctx = static_cast<AsyncCmdContext*>(user_data);
    if (!ctx) {
        return G_SOURCE_REMOVE;
    }
    ctx->timed_out = true;
    const std::string timeout_msg = "Command timed out after " + std::to_string(SUBPROCESS_TIMEOUT_SECONDS) + "s";
    if (ctx->result.error_message.empty()) {
        ctx->result.error_message = timeout_msg;
    } else if (ctx->result.error_message.find("timed out") == std::string::npos) {
        ctx->result.error_message += " (" + timeout_msg + ")";
    }
    if (ctx->proc) {
        g_subprocess_force_exit(ctx->proc);
    }
    if (ctx->work_cancellable && !g_cancellable_is_cancelled(ctx->work_cancellable)) {
        g_cancellable_cancel(ctx->work_cancellable);
    }
    return G_SOURCE_REMOVE;
}

void on_caller_cancelled(GCancellable*, gpointer user_data) {
    auto* ctx = static_cast<AsyncCmdContext*>(user_data);
    if (!ctx) {
        return;
    }
    ctx->caller_cancelled.store(true);
    if (ctx->work_cancellable && !g_cancellable_is_cancelled(ctx->work_cancellable)) {
        g_cancellable_cancel(ctx->work_cancellable);
    }
}

void on_work_cancelled(GCancellable*, gpointer user_data) {
    auto* ctx = static_cast<AsyncCmdContext*>(user_data);
    if (ctx && ctx->proc) {
        g_subprocess_force_exit(ctx->proc);
    }
}

void finish_one_op(AsyncCmdContext* ctx) {
    if (--ctx->pending_ops > 0) {
        return;
    }

    if (ctx->timeout_source) {
        g_source_destroy(ctx->timeout_source);
        g_source_unref(ctx->timeout_source);
        ctx->timeout_source = nullptr;
    }
    if (ctx->caller_cancellable && ctx->caller_cancel_handler_id != 0) {
        g_cancellable_disconnect(ctx->caller_cancellable, ctx->caller_cancel_handler_id);
        ctx->caller_cancel_handler_id = 0;
    }
    if (ctx->work_cancellable && ctx->work_cancel_handler_id != 0) {
        g_cancellable_disconnect(ctx->work_cancellable, ctx->work_cancel_handler_id);
        ctx->work_cancel_handler_id = 0;
    }

    ctx->result.stdout_text = bytes_to_valid_utf8(ctx->stdout_raw);
    ctx->result.stderr_text = bytes_to_valid_utf8(ctx->stderr_raw);

    if (!ctx->caller_cancelled.load() && ctx->ui_alive && ctx->ui_alive->load() && ctx->callback) {
        ctx->callback(ctx->result);
    }

    if (ctx->proc) {
        g_object_unref(ctx->proc);
        ctx->proc = nullptr;
    }
    if (ctx->caller_cancellable) {
        g_object_unref(ctx->caller_cancellable);
        ctx->caller_cancellable = nullptr;
    }
    if (ctx->work_cancellable) {
        g_object_unref(ctx->work_cancellable);
        ctx->work_cancellable = nullptr;
    }
    delete ctx;
}

struct StreamReadCtx {
    AsyncCmdContext* parent;
    bool is_stdout;
};

void start_stream_read(AsyncCmdContext* parent, bool is_stdout);

void on_stream_read_done(GObject* source_object, GAsyncResult* res, gpointer user_data) {
    auto* sctx = static_cast<StreamReadCtx*>(user_data);
    AsyncCmdContext* ctx = sctx->parent;
    bool is_stdout = sctx->is_stdout;
    delete sctx;

    GInputStream* stream = G_INPUT_STREAM(source_object);
    GError* error = nullptr;
    gssize n = g_input_stream_read_finish(stream, res, &error);

    if (n > 0) {
        std::string& dst = is_stdout ? ctx->stdout_raw : ctx->stderr_raw;
        const char* buf = is_stdout ? ctx->stdout_buf : ctx->stderr_buf;
        if (dst.size() < MAX_SUBPROCESS_OUTPUT_BYTES) {
            size_t avail = MAX_SUBPROCESS_OUTPUT_BYTES - dst.size();
            dst.append(buf, std::min(avail, static_cast<size_t>(n)));
        }
        start_stream_read(ctx, is_stdout);
        return;
    }

    if (n < 0) {
        if (error && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
            if (!ctx->timed_out) {
                ctx->caller_cancelled.store(true);
            }
        } else if (error && error->message && ctx->result.error_message.empty()) {
            ctx->result.error_message = error->message;
        }
        if (error) {
            g_error_free(error);
        }
    }

    finish_one_op(ctx);
}

void start_stream_read(AsyncCmdContext* parent, bool is_stdout) {
    GInputStream* stream = is_stdout ? parent->stdout_stream : parent->stderr_stream;
    char* buf = is_stdout ? parent->stdout_buf : parent->stderr_buf;
    auto* sctx = new StreamReadCtx{parent, is_stdout};
    g_input_stream_read_async(
        stream,
        buf,
        4096,
        G_PRIORITY_DEFAULT,
        parent->work_cancellable,
        on_stream_read_done,
        sctx
    );
}

void on_wait_done(GObject* source_object, GAsyncResult* res, gpointer user_data) {
    auto* ctx = static_cast<AsyncCmdContext*>(user_data);
    GSubprocess* proc = G_SUBPROCESS(source_object);
    GError* error = nullptr;
    gboolean ok = g_subprocess_wait_finish(proc, res, &error);

    if (!ok) {
        if (error && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
            if (!ctx->timed_out) {
                ctx->caller_cancelled.store(true);
            }
            g_subprocess_force_exit(proc);
        } else if (error && error->message && ctx->result.error_message.empty()) {
            ctx->result.error_message = error->message;
        }
        if (error) {
            g_error_free(error);
        }
    } else if (g_subprocess_get_if_exited(proc)) {
        ctx->result.exited = true;
        ctx->result.exit_code = g_subprocess_get_exit_status(proc);
    }

    finish_one_op(ctx);
}

} // namespace

void run_command_async(
    const std::vector<std::string>& args,
    GCancellable* cancellable,
    std::shared_ptr<std::atomic<bool>> ui_alive,
    std::function<void(const AsyncCommandResult&)> callback
) {
    if (args.empty() || args[0].empty()) {
        AsyncCommandResult res;
        res.error_message = "Empty command";
        if (ui_alive && ui_alive->load() && callback) {
            callback(res);
        }
        return;
    }

    std::vector<const char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& token : args) {
        argv.push_back(token.c_str());
    }
    argv.push_back(nullptr);

    GError* error = nullptr;
    GSubprocess* proc = g_subprocess_newv(
        argv.data(),
        static_cast<GSubprocessFlags>(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE),
        &error
    );

    if (!proc) {
        AsyncCommandResult res;
        res.error_message = (error && error->message) ? error->message : "Failed to launch subprocess";
        if (error) {
            g_error_free(error);
        }
        if (ui_alive && ui_alive->load() && callback) {
            callback(res);
        }
        return;
    }

    auto* ctx = new AsyncCmdContext{};
    ctx->proc = proc;
    ctx->caller_cancellable = cancellable ? G_CANCELLABLE(g_object_ref(cancellable)) : nullptr;
    ctx->work_cancellable = g_cancellable_new();
    ctx->ui_alive = std::move(ui_alive);
    ctx->callback = std::move(callback);
    ctx->result.launched = true;
    ctx->stdout_stream = g_subprocess_get_stdout_pipe(proc);
    ctx->stderr_stream = g_subprocess_get_stderr_pipe(proc);
    ctx->pending_ops = 1 + (ctx->stdout_stream ? 1 : 0) + (ctx->stderr_stream ? 1 : 0);

    ctx->work_cancel_handler_id = g_cancellable_connect(
        ctx->work_cancellable,
        G_CALLBACK(on_work_cancelled),
        ctx,
        nullptr
    );
    if (ctx->caller_cancellable) {
        ctx->caller_cancel_handler_id = g_cancellable_connect(
            ctx->caller_cancellable,
            G_CALLBACK(on_caller_cancelled),
            ctx,
            nullptr
        );
    }

    if (ctx->stdout_stream) {
        start_stream_read(ctx, true);
    }
    if (ctx->stderr_stream) {
        start_stream_read(ctx, false);
    }
    ctx->timeout_source = g_timeout_source_new_seconds(SUBPROCESS_TIMEOUT_SECONDS);
    g_source_set_callback(ctx->timeout_source, on_timeout, ctx, nullptr);
    g_source_attach(ctx->timeout_source, g_main_context_get_thread_default());
    g_subprocess_wait_async(proc, ctx->work_cancellable, on_wait_done, ctx);
}
