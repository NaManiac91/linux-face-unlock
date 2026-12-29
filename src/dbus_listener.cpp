/**
 * @file dbus_listener.cpp
 * @brief Implementation of D-Bus signal monitoring and lock query.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#include "dbus_listener.hpp"

#include <iostream>
#include <array>
#include <memory>
#include <cstdio>
#include <algorithm>

DBusListener::DBusListener(
    const std::string& destination,
    const std::string& object_path,
    const std::string& interface_name,
    const std::string& query_command
) : destination_(destination),
    object_path_(object_path),
    interface_name_(interface_name),
    query_command_(query_command) {
    DBusError err;
    dbus_error_init(&err);

    conn_ = dbus_bus_get(DBUS_BUS_SESSION, &err);
    if (dbus_error_is_set(&err) || !conn_) {
        std::cerr << "[WARN] D-Bus session connection failed: " 
                  << (err.message ? err.message : "unknown error") << "\n";
        dbus_error_free(&err);
        conn_ = nullptr;
        return;
    }

    std::string rule = "type='signal',interface='" + interface_name_ + "',member='ActiveChanged'";
    dbus_bus_add_match(conn_, rule.c_str(), &err);
    dbus_connection_flush(conn_);

    if (dbus_error_is_set(&err)) {
        std::cerr << "[WARN] Failed to add D-Bus match rule: " << err.message << "\n";
        dbus_error_free(&err);
    }
}

DBusListener::~DBusListener() {
    if (conn_) {
        dbus_connection_unref(conn_);
        conn_ = nullptr;
    }
}

bool DBusListener::check_signal(bool& is_locked) {
    if (!conn_) return false;

    // Non-blocking read from socket
    dbus_connection_read_write(conn_, 0);

    bool received_signal = false;
    DBusMessage* msg = nullptr;

    while ((msg = dbus_connection_pop_message(conn_)) != nullptr) {
        if (dbus_message_is_signal(msg, interface_name_.c_str(), "ActiveChanged")) {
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
        dbus_message_unref(msg);
    }

    return received_signal;
}

bool DBusListener::query_screen_locked() {
    if (conn_) {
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
        dbus_error_free(&err);
    }

    // Fallback: command query via query_command_
    if (!query_command_.empty()) {
        try {
            std::array<char, 128> buffer;
            std::string result;
            struct PipeDeleter {
                void operator()(FILE* f) const { if (f) pclose(f); }
            };
            std::string cmd = "LC_ALL=C " + query_command_ + " 2>/dev/null";
            std::unique_ptr<FILE, PipeDeleter> pipe(
                popen(cmd.c_str(), "r")
            );
            if (pipe) {
                while (fgets(buffer.data(), buffer.size(), pipe.get()) != nullptr) {
                    result += buffer.data();
                }
                std::transform(result.begin(), result.end(), result.begin(), [](unsigned char c) {
                    return static_cast<char>(std::tolower(c));
                });
                if (result.find("attivo") != std::string::npos || result.find("is active") != std::string::npos) {
                    if (result.find("inattivo") == std::string::npos && result.find("is inactive") == std::string::npos) {
                        return true;
                    }
                }
            }
        } catch (...) {}
    }

    return false;
}
