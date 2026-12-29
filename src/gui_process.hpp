/**
 * @file gui_process.hpp
 * @brief Non-blocking GIO subprocess helpers for systemd user service and journalctl queries.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#ifndef GUI_PROCESS_HPP
#define GUI_PROCESS_HPP

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <gio/gio.h>

struct AsyncCommandResult {
    bool launched = false;
    bool exited = false;
    int exit_code = -1;
    std::string stdout_text;
    std::string stderr_text;
    std::string error_message;
};

/**
 * @brief Executes an argv vector asynchronously off the blocking path using GSubprocess.
 *        Does not invoke a shell. Safe against window destruction via ui_alive & cancellable.
 */
void run_command_async(
    const std::vector<std::string>& args,
    GCancellable* cancellable,
    std::shared_ptr<std::atomic<bool>> ui_alive,
    std::function<void(const AsyncCommandResult&)> callback
);

#endif // GUI_PROCESS_HPP
