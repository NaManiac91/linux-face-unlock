/**
 * @file dbus_listener.cpp
 * @brief Implementation of D-Bus signal monitoring and shell-free lock query.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#include "dbus_listener.hpp"
#include "process_utils.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <vector>

namespace {

std::string to_lower_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

void set_cloexec(int fd) {
    if (fd < 0) return;
    int flags = fcntl(fd, F_GETFD);
    if (flags >= 0) {
        fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
    }
}

} // namespace

DBusListener::DBusListener(
    const std::string& destination,
    const std::string& object_path,
    const std::string& interface_name,
    const std::string& query_command
) : destination_(destination),
    object_path_(object_path),
    interface_name_(interface_name),
    query_command_(query_command) {
    valid_destination_ = !destination_.empty() && dbus_validate_bus_name(destination_.c_str(), nullptr) != FALSE;
    valid_path_ = !object_path_.empty() && dbus_validate_path(object_path_.c_str(), nullptr) != FALSE;
    valid_interface_ = !interface_name_.empty() && dbus_validate_interface(interface_name_.c_str(), nullptr) != FALSE;

    if (!destination_.empty() && !valid_destination_) {
        std::cerr << "[WARN] Ignoring invalid D-Bus destination: " << destination_ << "\n";
    }
    if (!object_path_.empty() && !valid_path_) {
        std::cerr << "[WARN] Ignoring invalid D-Bus object path: " << object_path_ << "\n";
    }
    if (!interface_name_.empty() && !valid_interface_) {
        std::cerr << "[WARN] Ignoring invalid D-Bus interface: " << interface_name_ << "\n";
    }

    connect_bus();
}

DBusListener::~DBusListener() {
    disconnect_bus();
}

void DBusListener::disconnect_bus() {
    destination_owner_.clear();
    active_match_added_ = false;
    owner_match_added_ = false;
    last_owner_refresh_ = {};
    if (conn_) {
        // Shared session bus connection from dbus_bus_get(): unref only, never close.
        dbus_connection_unref(conn_);
        conn_ = nullptr;
    }
}

void DBusListener::ensure_match_rules() {
    if (!is_connected() || !valid_destination_) {
        return;
    }

    DBusError err;
    dbus_error_init(&err);

    if (valid_interface_ && !active_match_added_) {
        std::string rule =
            "type='signal',sender='" + destination_ + "',interface='" + interface_name_ + "',member='ActiveChanged'";
        if (valid_path_) {
            rule += ",path='" + object_path_ + "'";
        }
        dbus_bus_add_match(conn_, rule.c_str(), &err);
        if (dbus_error_is_set(&err)) {
            std::cerr << "[WARN] Failed to add D-Bus ActiveChanged match rule: " << err.message << "\n";
            dbus_error_free(&err);
        } else {
            active_match_added_ = true;
        }
    }

    if (!owner_match_added_) {
        std::string owner_rule =
            "type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',"
            "member='NameOwnerChanged',arg0='" + destination_ + "'";
        dbus_bus_add_match(conn_, owner_rule.c_str(), &err);
        if (dbus_error_is_set(&err)) {
            std::cerr << "[WARN] Failed to add D-Bus NameOwnerChanged match rule: " << err.message << "\n";
            dbus_error_free(&err);
        } else {
            owner_match_added_ = true;
        }
    }
}

bool DBusListener::is_connected() const {
    return conn_ != nullptr && dbus_connection_get_is_connected(conn_) != FALSE;
}

bool DBusListener::connect_bus() {
    disconnect_bus();

    DBusError err;
    dbus_error_init(&err);

    conn_ = dbus_bus_get(DBUS_BUS_SESSION, &err);
    if (dbus_error_is_set(&err) || !conn_) {
        std::cerr << "[WARN] D-Bus session connection failed: "
                  << (err.message ? err.message : "unknown error") << "\n";
        dbus_error_free(&err);
        conn_ = nullptr;
        return false;
    }

    int bus_fd = -1;
    if (dbus_connection_get_unix_fd(conn_, &bus_fd)) {
        set_cloexec(bus_fd);
    }

    if (valid_destination_) {
        ensure_match_rules();
        refresh_destination_owner(true);
    }

    dbus_connection_flush(conn_);
    return true;
}

bool DBusListener::reconnect() {
    if (is_connected()) {
        if (valid_destination_ && ((!active_match_added_ && valid_interface_) || !owner_match_added_)) {
            bool had_owner_match = owner_match_added_;
            ensure_match_rules();
            if (!had_owner_match && owner_match_added_) {
                refresh_destination_owner(true);
            }
            dbus_connection_flush(conn_);
        }
        return true;
    }
    return connect_bus();
}

void DBusListener::refresh_destination_owner(bool force) {
    if (!is_connected() || !valid_destination_) {
        destination_owner_.clear();
        return;
    }
    auto now = std::chrono::steady_clock::now();
    if (!force && last_owner_refresh_ != std::chrono::steady_clock::time_point{} &&
        std::chrono::duration<double>(now - last_owner_refresh_).count() < 3.0) {
        return;
    }
    last_owner_refresh_ = now;
    destination_owner_.clear();

    DBusError err;
    dbus_error_init(&err);

    DBusMessage* msg = dbus_message_new_method_call(
        "org.freedesktop.DBus",
        "/org/freedesktop/DBus",
        "org.freedesktop.DBus",
        "GetNameOwner"
    );
    if (!msg) {
        return;
    }
    const char* dest_c = destination_.c_str();
    if (!dbus_message_append_args(msg, DBUS_TYPE_STRING, &dest_c, DBUS_TYPE_INVALID)) {
        dbus_message_unref(msg);
        return;
    }

    DBusMessage* reply = dbus_connection_send_with_reply_and_block(conn_, msg, 300, &err);
    dbus_message_unref(msg);
    if (reply) {
        const char* owner = nullptr;
        if (dbus_message_get_args(reply, &err, DBUS_TYPE_STRING, &owner, DBUS_TYPE_INVALID) && owner) {
            destination_owner_ = owner;
        }
        dbus_message_unref(reply);
    }
    if (dbus_error_is_set(&err)) {
        dbus_error_free(&err);
    }
}

bool DBusListener::check_signal(bool& is_locked) {
    if (!is_connected()) {
        if (conn_) {
            disconnect_bus();
        }
        return false;
    }

    // Non-blocking read from socket
    dbus_connection_read_write(conn_, 0);
    if (!is_connected()) {
        disconnect_bus();
        return false;
    }

    bool received_signal = false;
    DBusMessage* msg = nullptr;
    constexpr int MAX_MESSAGES_PER_TICK = 64;

    for (int processed = 0; processed < MAX_MESSAGES_PER_TICK && (msg = dbus_connection_pop_message(conn_)) != nullptr; ++processed) {
        if (valid_destination_ &&
            dbus_message_is_signal(msg, "org.freedesktop.DBus", "NameOwnerChanged")) {
            const char* sender = dbus_message_get_sender(msg);
            if (sender && std::strcmp(sender, "org.freedesktop.DBus") == 0) {
                const char* name = nullptr;
                const char* old_owner = nullptr;
                const char* new_owner = nullptr;
                DBusError err;
                dbus_error_init(&err);
                if (dbus_message_get_args(
                        msg,
                        &err,
                        DBUS_TYPE_STRING, &name,
                        DBUS_TYPE_STRING, &old_owner,
                        DBUS_TYPE_STRING, &new_owner,
                        DBUS_TYPE_INVALID
                    ) && name && destination_ == name) {
                    destination_owner_ = (new_owner && new_owner[0] != '\0') ? new_owner : "";
                } else if (dbus_error_is_set(&err)) {
                    dbus_error_free(&err);
                }
            }
            dbus_message_unref(msg);
            continue;
        }

        if (valid_interface_ && valid_destination_ &&
            dbus_message_is_signal(msg, interface_name_.c_str(), "ActiveChanged")) {
            bool path_ok = !valid_path_ || dbus_message_has_path(msg, object_path_.c_str());
            if (destination_owner_.empty()) {
                refresh_destination_owner(false);
            }
            const char* sender = dbus_message_get_sender(msg);
            bool sender_ok = (!destination_owner_.empty() && sender != nullptr && destination_owner_ == sender);

            if (path_ok && sender_ok) {
                DBusError err;
                dbus_error_init(&err);
                dbus_bool_t val = FALSE;
                if (dbus_message_get_args(msg, &err, DBUS_TYPE_BOOLEAN, &val, DBUS_TYPE_INVALID)) {
                    is_locked = (val != FALSE);
                    received_signal = true;
                } else {
                    dbus_error_free(&err);
                }
            }
        }
        dbus_message_unref(msg);
    }

    return received_signal;
}

bool DBusListener::query_screen_locked() {
    if (is_connected() && valid_destination_ && valid_path_ && valid_interface_) {
        DBusError err;
        dbus_error_init(&err);

        DBusMessage* msg = dbus_message_new_method_call(
            destination_.c_str(),
            object_path_.c_str(),
            interface_name_.c_str(),
            "GetActive"
        );

        if (msg) {
            DBusMessage* reply = dbus_connection_send_with_reply_and_block(conn_, msg, 500, &err);
            dbus_message_unref(msg);

            if (reply) {
                dbus_bool_t active = FALSE;
                if (dbus_message_get_args(reply, &err, DBUS_TYPE_BOOLEAN, &active, DBUS_TYPE_INVALID)) {
                    dbus_message_unref(reply);
                    return (active != FALSE);
                }
                dbus_message_unref(reply);
            }
        }
        if (dbus_error_is_set(&err)) {
            dbus_error_free(&err);
        }
    } else if (conn_ && !is_connected()) {
        disconnect_bus();
    }

    // Fallback: shell-free command execution via posix_spawnp
    if (!query_command_.empty()) {
        std::vector<std::string> argv;
        if (!tokenize_command(query_command_, argv)) {
            return false;
        }
        CommandResult res = run_command_argv(argv, 2.0, true, true, 16384);
        if (!res.succeeded()) {
            return false;
        }
        std::string lower = to_lower_ascii(res.stdout_text);
        if (lower.find("is active") != std::string::npos &&
            lower.find("is inactive") == std::string::npos) {
            return true;
        }
    }

    return false;
}
