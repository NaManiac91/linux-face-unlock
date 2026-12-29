/**
 * @file process_utils.hpp
 * @brief Safe, shell-free subprocess execution and command tokenization helpers.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#ifndef PROCESS_UTILS_HPP
#define PROCESS_UTILS_HPP

#include <cstddef>
#include <string>
#include <vector>

struct CommandResult {
    bool spawned = false;
    bool timed_out = false;
    int exit_code = -1;
    std::string stdout_text;

    bool succeeded() const {
        return spawned && !timed_out && exit_code == 0;
    }
};

/**
 * @brief Validates an argv vector (non-empty, non-empty argv[0], no embedded NUL bytes).
 */
bool is_valid_command(const std::vector<std::string>& argv);

/**
 * @brief Splits a command string into argv tokens without invoking a shell.
 *        Supports whitespace separation, single/double quotes, and backslash escapes.
 *        Returns false on empty command, NUL bytes, trailing backslash, or unclosed quotes.
 */
bool tokenize_command(const std::string& cmd_line, std::vector<std::string>& out_tokens);

/**
 * @brief Executes an argv vector directly via posix_spawnp (no shell) with FD isolation and timeout.
 */
CommandResult run_command_argv(
    const std::vector<std::string>& argv,
    double timeout_seconds = 5.0,
    bool capture_stdout = false,
    bool force_c_locale = false,
    size_t max_stdout_bytes = 65536
);

/**
 * @brief Convenience wrapper returning true only when the command exited cleanly with code 0.
 */
bool execute_command_argv(
    const std::vector<std::string>& argv,
    double timeout_seconds = 5.0
);

#endif // PROCESS_UTILS_HPP
