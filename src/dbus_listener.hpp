/**
 * @file dbus_listener.hpp
 * @brief Native D-Bus session listener for screensaver ActiveChanged signals (XFCE, Cinnamon, MATE, freedesktop).
 *
 * Licensed under the GNU General Public License v3.0.
 */

#ifndef DBUS_LISTENER_HPP
#define DBUS_LISTENER_HPP

#include <chrono>
#include <string>
#include <dbus/dbus.h>

class DBusListener {
public:
    DBusListener(
        const std::string& destination = "org.xfce.ScreenSaver",
        const std::string& object_path = "/org/xfce/ScreenSaver",
        const std::string& interface_name = "org.xfce.ScreenSaver",
        const std::string& query_command = "xfce4-screensaver-command -q"
    );
    ~DBusListener();

    DBusListener(const DBusListener&) = delete;
    DBusListener& operator=(const DBusListener&) = delete;

    /**
     * @brief Checks if connection to D-Bus session bus is established and currently connected.
     */
    bool is_connected() const;

    /**
     * @brief Reconnects to the D-Bus session bus if disconnected.
     */
    bool reconnect();

    /**
     * @brief Checks pending messages for incoming ActiveChanged signals non-blockingly.
     * @param[out] is_locked Set to true if locked, false if unlocked.
     * @return True if a new signal was processed, False otherwise.
     */
    bool check_signal(bool& is_locked);

    /**
     * @brief Queries current screen lock status via D-Bus method call GetActive().
     */
    bool query_screen_locked();

    /**
     * @brief Returns the fallback command used to query screen lock status.
     */
    const std::string& query_command() const { return query_command_; }

private:
    bool connect_bus();
    void disconnect_bus();
    void ensure_match_rules();
    void refresh_destination_owner(bool force = false);

    std::string destination_;
    std::string object_path_;
    std::string interface_name_;
    std::string query_command_;
    std::string destination_owner_;
    bool valid_destination_ = false;
    bool valid_path_ = false;
    bool valid_interface_ = false;
    bool active_match_added_ = false;
    bool owner_match_added_ = false;
    std::chrono::steady_clock::time_point last_owner_refresh_{};
    DBusConnection* conn_ = nullptr;
};

#endif // DBUS_LISTENER_HPP
