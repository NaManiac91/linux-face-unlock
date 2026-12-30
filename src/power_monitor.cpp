/**
 * @file power_monitor.cpp
 * @brief Implementation of hardware lid and X11 activity monitors.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#include "power_monitor.hpp"
#include "process_utils.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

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

bool is_local_display_spec(const std::string& val) {
    // Allow only local Unix-socket X11 displays: :<num> or :<num>.<num>
    if (val.size() < 2 || val[0] != ':') {
        return false;
    }
    size_t i = 1;
    size_t digits = 0;
    while (i < val.size() && std::isdigit(static_cast<unsigned char>(val[i]))) {
        ++i;
        ++digits;
    }
    if (digits == 0) {
        return false;
    }
    if (i == val.size()) {
        return true;
    }
    if (val[i++] != '.') {
        return false;
    }
    size_t screen_digits = 0;
    while (i < val.size() && std::isdigit(static_cast<unsigned char>(val[i]))) {
        ++i;
        ++screen_digits;
    }
    return screen_digits > 0 && i == val.size();
}

bool is_safe_xauthority_file(const std::string& path) {
    if (path.empty() || path[0] != '/' || path.find('\0') != std::string::npos) {
        return false;
    }
    struct stat st{};
    if (stat(path.c_str(), &st) != 0) {
        return false;
    }
    return S_ISREG(st.st_mode) && st.st_uid == getuid();
}

void query_systemd_x11_env(std::string& out_display, std::string& out_xauthority) {
    out_display.clear();
    out_xauthority.clear();

    CommandResult res = run_command_argv(
        {"systemctl", "--user", "show-environment"},
        1.5,
        true,
        true,
        16384
    );
    if (!res.succeeded()) {
        return;
    }

    std::istringstream iss(res.stdout_text);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.rfind("DISPLAY=", 0) == 0) {
            std::string cand = line.substr(8);
            if (is_local_display_spec(cand)) {
                out_display = std::move(cand);
            }
        } else if (line.rfind("XAUTHORITY=", 0) == 0) {
            std::string cand = line.substr(11);
            if (is_safe_xauthority_file(cand)) {
                out_xauthority = std::move(cand);
            }
        }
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
    ensure_connected();
}

bool X11Monitor::ensure_connected() {
    if (display_) {
        return true;
    }

    auto now = std::chrono::steady_clock::now();
    double retry_interval = (connect_failures_ < 4) ? 15.0 : 60.0;
    if (last_connect_attempt_ != std::chrono::steady_clock::time_point{} &&
        std::chrono::duration<double>(now - last_connect_attempt_).count() < retry_interval) {
        return false;
    }
    last_connect_attempt_ = now;

    std::string display_name;
    const char* env_display = getenv("DISPLAY");
    const char* cur_xauth = getenv("XAUTHORITY");
    if (env_display && env_display[0] != '\0') {
        display_name = env_display;
    }
    if (display_name.empty() || !cur_xauth || cur_xauth[0] == '\0') {
        std::string sd_display;
        std::string sd_xauth;
        query_systemd_x11_env(sd_display, sd_xauth);
        if (display_name.empty() && !sd_display.empty()) {
            display_name = sd_display;
        }
        if ((!cur_xauth || cur_xauth[0] == '\0') && !sd_xauth.empty() &&
            (sd_display.empty() || sd_display == display_name)) {
            setenv("XAUTHORITY", sd_xauth.c_str(), 1);
        }
    }

    if (display_name.empty()) {
        ++connect_failures_;
        if (!warned_no_display_) {
            std::cerr << "[WARN] DISPLAY is not set yet; X11 DPMS/idle monitoring paused until available.\n";
            warned_no_display_ = true;
        }
        return false;
    }

    prev_error_handler_ = XSetErrorHandler(non_fatal_x11_error_handler);
    installed_error_handler_ = true;

    display_ = XOpenDisplay(display_name.c_str());
    if (!display_) {
        ++connect_failures_;
        if (!warned_no_display_) {
            std::cerr << "[WARN] Unable to connect to X11 display: " << display_name << "\n";
            warned_no_display_ = true;
        }
        XSetErrorHandler(prev_error_handler_);
        installed_error_handler_ = false;
        prev_error_handler_ = nullptr;
        return false;
    }

    set_cloexec(ConnectionNumber(display_));
    root_window_ = DefaultRootWindow(display_);

    int dummy1 = 0, dummy2 = 0;
    has_dpms_ = DPMSQueryExtension(display_, &dummy1, &dummy2) && DPMSCapable(display_);
    has_xss_ = XScreenSaverQueryExtension(display_, &dummy1, &dummy2);

    if (has_xss_) {
        xss_info_ = XScreenSaverAllocInfo();
    }

    connect_failures_ = 0;
    if (warned_no_display_) {
        std::cout << "[INFO] Connected to X11 display (" << display_name
                  << "); DPMS/idle monitoring active.\n";
        warned_no_display_ = false;
    }
    return true;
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
