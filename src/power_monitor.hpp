/**
 * @file power_monitor.hpp
 * @brief Power management, hardware lid switch, and X11 activity monitors.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#ifndef POWER_MONITOR_HPP
#define POWER_MONITOR_HPP

#include <chrono>
#include <string>
#include <X11/Xlib.h>
#include <X11/extensions/scrnsaver.h>
#include <X11/extensions/dpms.h>

/**
 * @brief Checks whether the laptop lid is currently closed.
 * Inspects /proc/acpi/button/lid/<lid_id>/state.
 * @return True if closed, False if open or unsupported.
 */
bool is_laptop_lid_closed();

/**
 * @brief Monitor class for X11 DPMS display state and user idle time.
 */
class X11Monitor {
public:
    X11Monitor();
    ~X11Monitor();

    X11Monitor(const X11Monitor&) = delete;
    X11Monitor& operator=(const X11Monitor&) = delete;

    /**
     * @brief Checks if connection to X11 display is active and valid.
     */
    bool is_available() const { return display_ != nullptr; }

    /**
     * @brief Attempts (rate-limited) to connect to the local X11 display if not yet connected.
     *        Handles user daemons started before DISPLAY/XAUTHORITY are imported into systemd --user.
     */
    bool ensure_connected();

    /**
     * @brief Checks whether the display is currently powered on via DPMS.
     * @return True if display is ON, False if blanked/sleeping/off.
     */
    bool is_display_on();

    /**
     * @brief Wakes display by forcing DPMSModeOn and resetting XScreenSaver.
     */
    void wake_display();

    /**
     * @brief Queries user idle time in milliseconds using XScreenSaver extension.
     * @return Milliseconds since last keyboard/mouse event, or -1 on error.
     */
    long get_user_idle_ms();

private:
    Display* display_ = nullptr;
    Window root_window_ = 0;
    bool has_dpms_ = false;
    bool has_xss_ = false;
    XScreenSaverInfo* xss_info_ = nullptr;
    int (*prev_error_handler_)(Display*, XErrorEvent*) = nullptr;
    bool installed_error_handler_ = false;
    bool warned_no_display_ = false;
    unsigned int connect_failures_ = 0;
    std::chrono::steady_clock::time_point last_connect_attempt_{};
};

#endif // POWER_MONITOR_HPP
