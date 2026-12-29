/**
 * @file power_monitor.cpp
 * @brief Implementation of hardware lid and X11 activity monitors.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#include "power_monitor.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>

namespace fs = std::filesystem;

namespace {

int non_fatal_x11_error_handler(Display*, XErrorEvent* ev) {
    if (ev) {
        std::cerr << "[WARN] Transient X11 error ignored (code: "
                  << static_cast<int>(ev->error_code) << ", request: "
                  << static_cast<int>(ev->request_code) << ").\n";
    }
    return 0;
}

void set_cloexec(int fd) {
    if (fd < 0) return;
    int flags = fcntl(fd, F_GETFD);
    if (flags >= 0) {
        fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
    }
}

} // namespace

bool is_laptop_lid_closed() {
    const std::string lid_dir = "/proc/acpi/button/lid";
    std::error_code ec;
    if (!fs::exists(lid_dir, ec) || ec) {
        return false;
    }

    try {
        for (const auto& entry : fs::directory_iterator(lid_dir, fs::directory_options::skip_permission_denied, ec)) {
            if (ec) {
                break;
            }
            std::error_code dir_ec;
            if (!entry.is_directory(dir_ec) || dir_ec) {
                continue;
            }
            fs::path state_file = entry.path() / "state";
            std::error_code file_ec;
            if (!fs::exists(state_file, file_ec) || file_ec) {
                continue;
            }
            std::ifstream f(state_file);
            std::string line;
            while (std::getline(f, line)) {
                std::transform(line.begin(), line.end(), line.begin(), [](unsigned char c) {
                    return static_cast<char>(std::tolower(c));
                });
                if (line.find("closed") != std::string::npos) {
                    return true;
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
    if (!display_name || display_name[0] == '\0') {
        std::cerr << "[WARN] DISPLAY is not set; X11 DPMS/idle monitoring disabled.\n";
        return;
    }

    prev_error_handler_ = XSetErrorHandler(non_fatal_x11_error_handler);
    installed_error_handler_ = true;

    display_ = XOpenDisplay(display_name);
    if (!display_) {
        std::cerr << "[WARN] Unable to connect to X11 display: " << display_name << "\n";
        XSetErrorHandler(prev_error_handler_);
        installed_error_handler_ = false;
        prev_error_handler_ = nullptr;
        return;
    }

    set_cloexec(ConnectionNumber(display_));
    root_window_ = DefaultRootWindow(display_);

    int dummy1 = 0, dummy2 = 0;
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
    if (installed_error_handler_) {
        XSetErrorHandler(prev_error_handler_);
        installed_error_handler_ = false;
        prev_error_handler_ = nullptr;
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
        unsigned long raw_idle = xss_info_->idle;
        unsigned long max_signed = static_cast<unsigned long>(std::numeric_limits<long>::max());
        return static_cast<long>(std::min(raw_idle, max_signed));
    }
    return -1;
}
