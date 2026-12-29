/**
 * @file gui_process.cpp
 * @brief Implementation of asynchronous GSubprocess runner for Linux Face Unlock GUI.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#include "gui_process.hpp"

#include <utility>

namespace {

struct AsyncCmdContext {
    std::shared_ptr<std::atomic<bool>> ui_alive;
    std::function<void(const AsyncCommandResult&)> callback;
};

std::string bytes_to_valid_utf8(GBytes* bytes) {
    if (!bytes) {
        return {};
    }
    gsize size = 0;
    const char* raw = static_cast<const char*>(g_bytes_get_data(bytes, &size));
    if (!raw || size == 0) {
        return {};
    }
    gchar* valid = g_utf8_make_valid(raw, static_cast<gssize>(size));
    std::string result = valid ? valid : "";
    g_free(valid);
    return result;
}

void on_subprocess_communicate_done(GObject* source_object, GAsyncResult* res, gpointer user_data) {
    auto* ctx = static_cast<AsyncCmdContext*>(user_data);
    GSubprocess* proc = G_SUBPROCESS(source_object);

    GBytes* stdout_bytes = nullptr;
    GBytes* stderr_bytes = nullptr;
    GError* error = nullptr;

    gboolean ok = g_subprocess_communicate_finish(proc, res, &stdout_bytes, &stderr_bytes, &error);

    AsyncCommandResult result;
    result.launched = true;

    if (!ok) {
        result.error_message = (error && error->message) ? error->message : "Subprocess communication error";
        bool cancelled = (error && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED));
        if (error) {
            g_error_free(error);
        }
        if (stdout_bytes) g_bytes_unref(stdout_bytes);
        if (stderr_bytes) g_bytes_unref(stderr_bytes);

        if (!cancelled && ctx->ui_alive && ctx->ui_alive->load() && ctx->callback) {
            ctx->callback(result);
        }
        delete ctx;
        return;
    }

    result.stdout_text = bytes_to_valid_utf8(stdout_bytes);
    result.stderr_text = bytes_to_valid_utf8(stderr_bytes);
    if (stdout_bytes) g_bytes_unref(stdout_bytes);
    if (stderr_bytes) g_bytes_unref(stderr_bytes);

    if (g_subprocess_get_if_exited(proc)) {
        result.exited = true;
        result.exit_code = g_subprocess_get_exit_status(proc);
    }

    if (ctx->ui_alive && ctx->ui_alive->load() && ctx->callback) {
        ctx->callback(result);
    }
    delete ctx;
}

} // namespace

void run_command_async(
    const std::vector<std::string>& args,
    GCancellable* cancellable,
    std::shared_ptr<std::atomic<bool>> ui_alive,
    std::function<void(const AsyncCommandResult&)> callback
) {
    if (args.empty()) {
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

    auto* ctx = new AsyncCmdContext{std::move(ui_alive), std::move(callback)};
    g_subprocess_communicate_async(proc, nullptr, cancellable, on_subprocess_communicate_done, ctx);
    g_object_unref(proc);
}
