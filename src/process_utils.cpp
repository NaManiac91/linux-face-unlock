/**
 * @file process_utils.cpp
 * @brief Implementation of safe posix_spawnp subprocess helpers.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#include "process_utils.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

bool is_valid_command(const std::vector<std::string>& argv) {
    if (argv.empty() || argv[0].empty()) {
        return false;
    }
    for (const auto& tok : argv) {
        if (tok.find('\0') != std::string::npos) {
            return false;
        }
    }
    return true;
}

bool tokenize_command(const std::string& cmd_line, std::vector<std::string>& out_tokens) {
    out_tokens.clear();
    if (cmd_line.find('\0') != std::string::npos) {
        return false;
    }

    std::string current;
    bool in_token = false;
    bool in_single = false;
    bool in_double = false;

    for (size_t i = 0; i < cmd_line.size(); ++i) {
        char c = cmd_line[i];

        if (in_single) {
            if (c == '\'') {
                in_single = false;
            } else {
                current.push_back(c);
            }
            continue;
        }

        if (in_double) {
            if (c == '"') {
                in_double = false;
            } else if (c == '\\') {
                if (i + 1 >= cmd_line.size()) {
                    return false;
                }
                char next = cmd_line[++i];
                if (next == '"' || next == '\\' || next == '$' || next == '`') {
                    current.push_back(next);
                } else {
                    current.push_back('\\');
                    current.push_back(next);
                }
            } else {
                current.push_back(c);
            }
            continue;
        }

        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (in_token) {
                out_tokens.push_back(std::move(current));
                current.clear();
                in_token = false;
            }
        } else if (c == '\'') {
            in_single = true;
            in_token = true;
        } else if (c == '"') {
            in_double = true;
            in_token = true;
        } else if (c == '\\') {
            if (i + 1 >= cmd_line.size()) {
                return false;
            }
            in_token = true;
            current.push_back(cmd_line[++i]);
        } else {
            in_token = true;
            current.push_back(c);
        }
    }

    if (in_single || in_double) {
        out_tokens.clear();
        return false;
    }
    if (in_token) {
        out_tokens.push_back(std::move(current));
    }

    return is_valid_command(out_tokens);
}

namespace {

int remaining_ms(std::chrono::steady_clock::time_point deadline) {
    auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
        return 0;
    }
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
    return static_cast<int>(std::clamp<long long>(ms, 1, 60000));
}

bool wait_for_exit(pid_t pid, int& status, std::chrono::steady_clock::time_point deadline) {
    while (true) {
        pid_t rc = waitpid(pid, &status, WNOHANG);
        if (rc == pid) {
            return true;
        }
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        poll(nullptr, 0, std::min(15, remaining_ms(deadline)));
    }
}

void reap_timed_out_child(pid_t pid, int& status) {
    kill(pid, SIGTERM);
    auto grace_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
    if (wait_for_exit(pid, status, grace_deadline)) {
        return;
    }
    kill(pid, SIGKILL);
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
}

std::vector<std::string> build_c_locale_env() {
    std::vector<std::string> env_entries;
    if (environ) {
        for (char** p = environ; *p != nullptr; ++p) {
            std::string entry(*p);
            if (entry.rfind("LC_ALL=", 0) == 0 ||
                entry.rfind("LANG=", 0) == 0 ||
                entry.rfind("LANGUAGE=", 0) == 0) {
                continue;
            }
            env_entries.push_back(std::move(entry));
        }
    }
    env_entries.emplace_back("LC_ALL=C");
    env_entries.emplace_back("LANG=C");
    env_entries.emplace_back("LANGUAGE=C");
    return env_entries;
}

} // namespace

CommandResult run_command_argv(
    const std::vector<std::string>& argv,
    double timeout_seconds,
    bool capture_stdout,
    bool force_c_locale,
    size_t max_stdout_bytes
) {
    CommandResult res;
    if (!is_valid_command(argv)) {
        return res;
    }
    if (!std::isfinite(timeout_seconds) || timeout_seconds <= 0.0) {
        timeout_seconds = 5.0;
    } else if (timeout_seconds > 300.0) {
        timeout_seconds = 300.0;
    }

    int pipefd[2] = {-1, -1};
    if (capture_stdout) {
        if (pipe2(pipefd, O_CLOEXEC) != 0) {
            return res;
        }
    }

    posix_spawn_file_actions_t fa;
    if (posix_spawn_file_actions_init(&fa) != 0) {
        if (pipefd[0] >= 0) close(pipefd[0]);
        if (pipefd[1] >= 0) close(pipefd[1]);
        return res;
    }

    posix_spawnattr_t attr;
    if (posix_spawnattr_init(&attr) != 0) {
        posix_spawn_file_actions_destroy(&fa);
        if (pipefd[0] >= 0) close(pipefd[0]);
        if (pipefd[1] >= 0) close(pipefd[1]);
        return res;
    }

    bool setup_ok = true;
    if (posix_spawn_file_actions_addopen(&fa, STDIN_FILENO, "/dev/null", O_RDONLY, 0) != 0) {
        setup_ok = false;
    }
    if (setup_ok && posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", O_WRONLY, 0) != 0) {
        setup_ok = false;
    }
    if (setup_ok && capture_stdout) {
        if (posix_spawn_file_actions_adddup2(&fa, pipefd[1], STDOUT_FILENO) != 0) {
            setup_ok = false;
        }
    } else if (setup_ok) {
        if (posix_spawn_file_actions_addopen(&fa, STDOUT_FILENO, "/dev/null", O_WRONLY, 0) != 0) {
            setup_ok = false;
        }
    }

#if defined(HAVE_POSIX_SPAWN_CLOSEFROM) || (defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 34)))
    if (setup_ok && posix_spawn_file_actions_addclosefrom_np(&fa, 3) != 0) {
        setup_ok = false;
    }
#else
    if (setup_ok && capture_stdout) {
        if (posix_spawn_file_actions_addclose(&fa, pipefd[0]) != 0 ||
            posix_spawn_file_actions_addclose(&fa, pipefd[1]) != 0) {
            setup_ok = false;
        }
    }
#endif

    if (!setup_ok) {
        posix_spawnattr_destroy(&attr);
        posix_spawn_file_actions_destroy(&fa);
        if (pipefd[0] >= 0) close(pipefd[0]);
        if (pipefd[1] >= 0) close(pipefd[1]);
        return res;
    }

    std::vector<char*> c_argv;
    c_argv.reserve(argv.size() + 1);
    for (const auto& token : argv) {
        c_argv.push_back(const_cast<char*>(token.c_str()));
    }
    c_argv.push_back(nullptr);

    std::vector<std::string> env_storage;
    std::vector<char*> c_envp;
    char** envp = environ;
    if (force_c_locale) {
        env_storage = build_c_locale_env();
        c_envp.reserve(env_storage.size() + 1);
        for (auto& entry : env_storage) {
            c_envp.push_back(const_cast<char*>(entry.c_str()));
        }
        c_envp.push_back(nullptr);
        envp = c_envp.data();
    }

    pid_t pid = -1;
    int spawn_rc = posix_spawnp(&pid, c_argv[0], &fa, &attr, c_argv.data(), envp);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&fa);

    if (pipefd[1] >= 0) {
        close(pipefd[1]);
        pipefd[1] = -1;
    }

    if (spawn_rc != 0 || pid <= 0) {
        if (pipefd[0] >= 0) close(pipefd[0]);
        return res;
    }

    res.spawned = true;
    auto deadline = std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(static_cast<long long>(timeout_seconds * 1000.0));

    if (capture_stdout && pipefd[0] >= 0) {
        int flags = fcntl(pipefd[0], F_GETFL, 0);
        if (flags >= 0) {
            fcntl(pipefd[0], F_SETFL, flags | O_NONBLOCK);
        }

        char buf[4096];
        bool eof = false;
        while (!eof && std::chrono::steady_clock::now() < deadline) {
            struct pollfd pfd{};
            pfd.fd = pipefd[0];
            pfd.events = POLLIN | POLLHUP | POLLERR;
            int prc = poll(&pfd, 1, remaining_ms(deadline));
            if (prc < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (prc == 0) {
                break;
            }
            while (true) {
                ssize_t n = read(pipefd[0], buf, sizeof(buf));
                if (n > 0) {
                    if (res.stdout_text.size() < max_stdout_bytes) {
                        size_t avail = max_stdout_bytes - res.stdout_text.size();
                        res.stdout_text.append(buf, std::min(avail, static_cast<size_t>(n)));
                    }
                } else if (n == 0) {
                    eof = true;
                    break;
                } else if (errno == EINTR) {
                    continue;
                } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break;
                } else {
                    eof = true;
                    break;
                }
            }
        }
        close(pipefd[0]);
        pipefd[0] = -1;
    }

    int status = 0;
    if (!wait_for_exit(pid, status, deadline)) {
        res.timed_out = true;
        reap_timed_out_child(pid, status);
        return res;
    }

    if (WIFEXITED(status)) {
        res.exit_code = WEXITSTATUS(status);
    }
    return res;
}

bool execute_command_argv(const std::vector<std::string>& argv, double timeout_seconds) {
    return run_command_argv(argv, timeout_seconds, false, false, 0).succeeded();
}
