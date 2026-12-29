/**
 * @file power_monitor.cpp
 * @brief Implementation of hardware lid and X11 activity monitors.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#include "power_monitor.hpp"

#include <iostream>
#include <fstream>
#include <filesystem>
#include <algorithm>
#include <cstdlib>

namespace fs = std::filesystem;

bool is_laptop_lid_closed() {
    const std::string lid_dir = "/proc/acpi/button/lid";
    if (!fs::exists(lid_dir)) {
        return false;
    }

    try {
        for (const auto& entry : fs::directory_iterator(lid_dir)) {
            if (entry.is_directory()) {
                fs::path state_file = entry.path() / "state";
                if (fs::exists(state_file)) {
                    std::ifstream f(state_file);
                    std::string line;
                    while (std::getline(f, line)) {
                        std::transform(line.begin(), line.end(), line.begin(), ::tolower);
                        if (line.find("closed") != std::string::npos) {
                            return true;
                        }
                    }
                }
            }
        }
    } catch (const std::exception&) {
        // Fallback: ignore filesystem errors and assume open
    }
    return false;
}

X11Monitor::X11Monitor() {
    const char* display_name = getenv("DISPLAY");
    display_ = XOpenDisplay(display_name ? display_name : ":0");
    if (!display_) {
        std::cerr << "[WARN] Unable to connect to X11 display: " 
                  << (display_name ? display_name : ":0") << "\n";
        return;
    }

    root_window_ = DefaultRootWindow(display_);

    int dummy1, dummy2;
    has_dpms_ = DPMSQueryExtension(display_, &dummy1, &dummy2) && DPMSCapable(display_);
    has_xss_ = XScreenSaverQueryExtension(display_, &dummy1, &dummy2);

    if (has_xss_) {
        xss_info_ = XScreenSaverAllocInfo();
    }
}

X11Monitor::~X11Monitor() {
    if (xss_info_) {
        XFree(xss_info_);
        xss_info_ = nullptr;
    }
    if (display_) {
        XCloseDisplay(display_);
        display_ = nullptr;
    }
}

bool X11Monitor::is_display_on() {
    if (!display_ || !has_dpms_) {
        return true; // Safe fallback: assume screen is on
    }

    CARD16 power_level = 0;
    BOOL state = False;
    if (DPMSInfo(display_, &power_level, &state)) {
        if (!state) {
            // DPMS is not enabled on this screen, monitor is active
            return true;
        }
        // DPMSModeOn = 0; Standby = 1; Suspend = 2; Off = 3
        return (power_level == DPMSModeOn);
    }
    return true;
}

void X11Monitor::wake_display() {
    if (!display_) return;

    if (has_dpms_) {
        DPMSForceLevel(display_, DPMSModeOn);
    }
    XResetScreenSaver(display_);
    XFlush(display_);
}

long X11Monitor::get_user_idle_ms() {
    if (!display_ || !has_xss_ || !xss_info_) {
        return -1;
    }

    if (XScreenSaverQueryInfo(display_, root_window_, xss_info_)) {
        return static_cast<long>(xss_info_->idle);
    }
    return -1;
}
