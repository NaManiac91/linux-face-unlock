/**
 * @file config.cpp
 * @brief Implementation of configuration loading and path resolution.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#include "config.hpp"
#include "process_utils.hpp"

#include <iostream>
#include <fstream>
#include <filesystem>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <random>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <pwd.h>
#include <nlohmann/json.hpp>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

constexpr size_t MAX_CONFIG_FILE_BYTES = 256 * 1024;

bool has_parent_traversal(const fs::path& p) {
    for (const auto& part : p) {
        if (part == "..") {
            return true;
        }
    }
    return false;
}

bool is_within_dir(const fs::path& candidate, const fs::path& root) {
    auto c_it = candidate.begin();
    auto r_it = root.begin();
    for (; r_it != root.end(); ++r_it, ++c_it) {
        if (c_it == candidate.end() || *c_it != *r_it) {
            return false;
        }
    }
    return true;
}

bool is_safe_dbus_token(const std::string& s, bool is_path) {
    if (s.empty() || s.size() > 255) {
        return false;
    }
    if (is_path && s[0] != '/') {
        return false;
    }
    for (unsigned char c : s) {
        bool ok = std::isalnum(c) || c == '.' || c == '_' || c == '-';
        if (is_path) {
            ok = std::isalnum(c) || c == '/' || c == '_';
        }
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool is_valid_fourcc_str(const std::string& fourcc) {
    if (fourcc.size() != 4) {
        return false;
    }
    for (unsigned char c : fourcc) {
        if (!std::isalnum(c)) {
            return false;
        }
    }
    return true;
}

std::string random_suffix() {
    static constexpr char kHex[] = "0123456789abcdef";
    std::random_device rd;
    std::string out(16, '0');
    for (size_t i = 0; i < out.size(); ++i) {
        out[i] = kHex[rd() & 0xF];
    }
    return out;
}

bool read_regular_file_bounded(const std::string& filepath, size_t max_bytes, std::string& out, std::string* error_out) {
    int fd = open(filepath.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        if (error_out) *error_out = std::strerror(errno);
        return false;
    }
    struct stat st{};
    if (fstat(fd, &st) != 0) {
        if (error_out) *error_out = std::strerror(errno);
        close(fd);
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        if (error_out) *error_out = "Not a regular file";
        close(fd);
        return false;
    }
    if (st.st_size < 0 || static_cast<size_t>(st.st_size) > max_bytes) {
        if (error_out) *error_out = "File exceeds maximum allowed size";
        close(fd);
        return false;
    }

    out.clear();
    out.reserve(static_cast<size_t>(st.st_size));
    char buf[4096];
    while (true) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n > 0) {
            if (out.size() + static_cast<size_t>(n) > max_bytes) {
                if (error_out) *error_out = "File exceeds maximum allowed size";
                close(fd);
                out.clear();
                return false;
            }
            out.append(buf, static_cast<size_t>(n));
        } else if (n == 0) {
            break;
        } else if (errno == EINTR) {
            continue;
        } else {
            if (error_out) *error_out = std::strerror(errno);
            close(fd);
            out.clear();
            return false;
        }
    }
    close(fd);
    return true;
}

} // namespace

static std::string get_user_home() {
    const char* home = getenv("HOME");
    if (home && home[0] != '\0') {
        return std::string(home);
    }
    struct passwd* pw = getpwuid(getuid());
    if (pw && pw->pw_dir && pw->pw_dir[0] != '\0') {
        return std::string(pw->pw_dir);
    }
    return "";
}

bool atomic_write_file(
    const std::string& filepath,
    const char* data,
    size_t size,
    unsigned int file_mode,
    unsigned int dir_mode,
    std::string* error_out
) {
    if (filepath.empty() || filepath.find('\0') != std::string::npos) {
        if (error_out) *error_out = "Invalid target filepath";
        return false;
    }

    fs::path p(filepath);
    std::string base_name = p.filename().string();
    if (base_name.empty() || base_name == "." || base_name == "..") {
        if (error_out) *error_out = "Target filepath must name a file";
        return false;
    }

    fs::path parent = p.has_parent_path() ? p.parent_path() : fs::path(".");
    std::error_code ec;
    if (p.has_parent_path()) {
        fs::create_directories(parent, ec);
        if (ec) {
            if (error_out) *error_out = "Cannot create directory: " + ec.message();
            return false;
        }
    }

    int dir_fd = open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir_fd < 0) {
        if (error_out) *error_out = std::string("Cannot open parent directory safely: ") + std::strerror(errno);
        return false;
    }

    struct stat dst{};
    if (fstat(dir_fd, &dst) != 0 || !S_ISDIR(dst.st_mode)) {
        if (error_out) *error_out = "Parent path is not a valid directory";
        close(dir_fd);
        return false;
    }

    if (dir_mode != 0 && p.has_parent_path() && parent != fs::path(".") && dst.st_uid == getuid()) {
        std::string parent_norm = fs::weakly_canonical(parent, ec).string();
        std::string user_home = get_user_home();
        std::string home_norm = user_home.empty() ? "" : fs::weakly_canonical(user_home, ec).string();
        bool is_shared_root = (parent_norm == "/" || parent_norm == "/tmp" || parent_norm == "/var/tmp" ||
                               (!home_norm.empty() && parent_norm == home_norm) ||
                               (dst.st_mode & S_ISVTX) != 0);
        if (!is_shared_root) {
            if (fchmod(dir_fd, static_cast<mode_t>(dir_mode)) != 0) {
                if (error_out) *error_out = std::string("fchmod on parent directory failed: ") + std::strerror(errno);
                close(dir_fd);
                return false;
            }
        }
    }

    std::string tmp_name;
    int fd = -1;
    for (int attempt = 0; attempt < 16; ++attempt) {
        tmp_name = "." + base_name + ".tmp." + random_suffix();
        fd = openat(
            dir_fd,
            tmp_name.c_str(),
            O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
            static_cast<mode_t>(file_mode)
        );
        if (fd >= 0) {
            break;
        }
        if (errno != EEXIST) {
            break;
        }
    }
    if (fd < 0) {
        if (error_out) *error_out = std::string("Temporary file creation failed: ") + std::strerror(errno);
        close(dir_fd);
        return false;
    }

    size_t written = 0;
    while (written < size) {
        ssize_t n = write(fd, data + written, size - written);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (error_out) *error_out = std::string("Write error: ") + std::strerror(errno);
            close(fd);
            unlinkat(dir_fd, tmp_name.c_str(), 0);
            close(dir_fd);
            return false;
        }
        written += static_cast<size_t>(n);
    }

    if (fchmod(fd, static_cast<mode_t>(file_mode)) != 0) {
        if (error_out) *error_out = std::string("fchmod failed: ") + std::strerror(errno);
        close(fd);
        unlinkat(dir_fd, tmp_name.c_str(), 0);
        close(dir_fd);
        return false;
    }

    if (fsync(fd) != 0) {
        if (error_out) *error_out = std::string("fsync failed: ") + std::strerror(errno);
        close(fd);
        unlinkat(dir_fd, tmp_name.c_str(), 0);
        close(dir_fd);
        return false;
    }

    if (close(fd) != 0) {
        if (error_out) *error_out = std::string("close failed: ") + std::strerror(errno);
        unlinkat(dir_fd, tmp_name.c_str(), 0);
        close(dir_fd);
        return false;
    }

    if (renameat(dir_fd, tmp_name.c_str(), dir_fd, base_name.c_str()) != 0) {
        if (error_out) *error_out = std::string("Atomic renameat failed: ") + std::strerror(errno);
        unlinkat(dir_fd, tmp_name.c_str(), 0);
        close(dir_fd);
        return false;
    }

    if (fsync(dir_fd) != 0 && errno != EINVAL && errno != EROFS) {
        if (error_out) *error_out = std::string("Directory fsync failed: ") + std::strerror(errno);
        close(dir_fd);
        return false;
    }

    close(dir_fd);
    return true;
}

int open_instance_lockfile(bool create, std::string* path_out, std::string* error_out) {
    uid_t uid = getuid();
    std::string lock_dir;
    bool enforce_dir_mode = false;

    const char* xdg_runtime = getenv("XDG_RUNTIME_DIR");
    if (xdg_runtime && xdg_runtime[0] != '\0' && xdg_runtime[0] == '/') {
        struct stat st{};
        if (stat(xdg_runtime, &st) == 0 && S_ISDIR(st.st_mode) &&
            st.st_uid == uid && (st.st_mode & 0077) == 0) {
            lock_dir = xdg_runtime;
        }
    }

    if (lock_dir.empty()) {
        std::string user_home = get_user_home();
        if (!user_home.empty()) {
            lock_dir = user_home + "/.cache/linux-face-unlock";
        } else {
            lock_dir = "/tmp/linux-face-unlock-" + std::to_string(uid);
        }
        enforce_dir_mode = true;
    }

    std::string lock_name = "linux-face-unlock-" + std::to_string(uid) + ".lock";
    std::string full_path = lock_dir + "/" + lock_name;
    if (path_out) {
        *path_out = full_path;
    }

    if (create && enforce_dir_mode) {
        std::error_code ec;
        fs::create_directories(lock_dir, ec);
        if (ec) {
            if (error_out) *error_out = "Cannot create lock directory: " + ec.message();
            return -1;
        }
    }

    int dir_fd = open(lock_dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir_fd < 0) {
        if (error_out) *error_out = std::string("Cannot open lock directory: ") + std::strerror(errno);
        return -1;
    }

    struct stat dst{};
    if (fstat(dir_fd, &dst) != 0 || !S_ISDIR(dst.st_mode) || dst.st_uid != uid) {
        if (error_out) *error_out = "Lock directory is not owned by the current user";
        close(dir_fd);
        return -1;
    }

    if (enforce_dir_mode) {
        if (create) {
            if (fchmod(dir_fd, 0700) != 0) {
                if (error_out) *error_out = std::string("Failed to secure lock directory: ") + std::strerror(errno);
                close(dir_fd);
                return -1;
            }
        } else if ((dst.st_mode & 0077) != 0) {
            if (error_out) *error_out = "Lock directory has insecure permissions";
            close(dir_fd);
            return -1;
        }
    } else if ((dst.st_mode & 0077) != 0) {
        if (error_out) *error_out = "Runtime lock directory has insecure permissions";
        close(dir_fd);
        return -1;
    }

    int flags = O_RDWR | O_NOFOLLOW | O_CLOEXEC | (create ? O_CREAT : 0);
    int fd = openat(dir_fd, lock_name.c_str(), flags, 0600);
    close(dir_fd);
    if (fd < 0) {
        if (error_out) *error_out = std::string("Cannot open lockfile: ") + std::strerror(errno);
        return -1;
    }

    struct stat fst{};
    if (fstat(fd, &fst) != 0 || !S_ISREG(fst.st_mode) || fst.st_uid != uid) {
        if (error_out) *error_out = "Lockfile must be a regular file owned by the current user";
        close(fd);
        return -1;
    }
    if (create) {
        if (fchmod(fd, 0600) != 0) {
            if (error_out) *error_out = std::string("Failed to set lockfile permissions: ") + std::strerror(errno);
            close(fd);
            return -1;
        }
    } else if ((fst.st_mode & 0077) != 0) {
        if (error_out) *error_out = "Lockfile has insecure permissions";
        close(fd);
        return -1;
    }

    return fd;
}

static std::string to_lower_str(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string AppConfig::detect_desktop_environment() {
    const char* xdg_current = getenv("XDG_CURRENT_DESKTOP");
    std::string env_str = xdg_current ? xdg_current : "";
    if (env_str.empty()) {
        const char* desktop_session = getenv("DESKTOP_SESSION");
        if (desktop_session) {
            env_str = desktop_session;
        }
    }

    std::string upper_str = env_str;
    std::transform(upper_str.begin(), upper_str.end(), upper_str.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });

    if (upper_str.find("CINNAMON") != std::string::npos) {
        return "cinnamon";
    }
    if (upper_str.find("XFCE") != std::string::npos || upper_str.find("XUBUNTU") != std::string::npos) {
        return "xfce";
    }
    if (upper_str.find("MATE") != std::string::npos) {
        return "mate";
    }
    if (!upper_str.empty()) {
        return "generic";
    }

    return "xfce";
}

void AppConfig::apply_de_profile(const std::string& de_name) {
    std::string de = to_lower_str(de_name);
    if (de == "cinnamon") {
        unlock.screensaver_dbus_dest = "org.cinnamon.ScreenSaver";
        unlock.screensaver_dbus_path = "/org/cinnamon/ScreenSaver";
        unlock.screensaver_dbus_interface = "org.cinnamon.ScreenSaver";
        unlock.primary_command = {"cinnamon-screensaver-command", "-d"};
        unlock.fallback_command = {"loginctl", "unlock-session"};
        unlock.query_command = "cinnamon-screensaver-command -q";
    } else if (de == "mate") {
        unlock.screensaver_dbus_dest = "org.mate.ScreenSaver";
        unlock.screensaver_dbus_path = "/org/mate/ScreenSaver";
        unlock.screensaver_dbus_interface = "org.mate.ScreenSaver";
        unlock.primary_command = {"mate-screensaver-command", "-d"};
        unlock.fallback_command = {"loginctl", "unlock-session"};
        unlock.query_command = "mate-screensaver-command -q";
    } else if (de == "generic" || de == "kde" || de == "gnome") {
        unlock.screensaver_dbus_dest = "org.freedesktop.ScreenSaver";
        unlock.screensaver_dbus_path = "/org/freedesktop/ScreenSaver";
        unlock.screensaver_dbus_interface = "org.freedesktop.ScreenSaver";
        unlock.primary_command = {"loginctl", "unlock-session"};
        unlock.fallback_command = {"loginctl", "unlock-session"};
        unlock.query_command = "";
    } else if (de == "xfce") {
        unlock.screensaver_dbus_dest = "org.xfce.ScreenSaver";
        unlock.screensaver_dbus_path = "/org/xfce/ScreenSaver";
        unlock.screensaver_dbus_interface = "org.xfce.ScreenSaver";
        unlock.primary_command = {"xfce4-screensaver-command", "-d"};
        unlock.fallback_command = {"loginctl", "unlock-session"};
        unlock.query_command = "xfce4-screensaver-command -q";
    } else {
        std::cerr << "[WARN] Unrecognized desktop environment profile '" << de_name 
                  << "'. Falling back to generic freedesktop profile.\n";
        apply_de_profile("generic");
    }
}

void AppConfig::reset_defaults() {
    desktop_environment = "auto";
    configured_desktop_environment_ = "auto";
    camera = CameraConfig{};
    biometrics = BiometricsConfig{};
    unlock = UnlockConfig{};
    has_explicit_unlock_overrides_ = false;
    std::string detected = detect_desktop_environment();
    apply_de_profile(detected);
    desktop_environment = detected;
    unlock.desktop_environment = detected;
}

void AppConfig::set_configured_desktop_environment(const std::string& de_name) {
    std::string lower_de = to_lower_str(de_name);
    if (lower_de.empty()) {
        lower_de = "auto";
    }
    if (lower_de != configured_desktop_environment_) {
        has_explicit_unlock_overrides_ = false;
    }
    configured_desktop_environment_ = lower_de;
    if (lower_de == "auto") {
        std::string detected = detect_desktop_environment();
        apply_de_profile(detected);
        desktop_environment = detected;
        unlock.desktop_environment = detected;
    } else if (lower_de == "custom") {
        desktop_environment = "custom";
        unlock.desktop_environment = "custom";
    } else {
        apply_de_profile(lower_de);
        desktop_environment = lower_de;
        unlock.desktop_environment = lower_de;
    }
}

void AppConfig::validate() {
    configured_desktop_environment_ = to_lower_str(configured_desktop_environment_);
    if (configured_desktop_environment_.empty()) {
        configured_desktop_environment_ = "auto";
    }
    if (camera.primary_device.empty()) {
        camera.primary_device = "/dev/video0";
    }
    if (camera.fallback_device.empty()) {
        camera.fallback_device = camera.primary_device;
    }
    camera.width = std::clamp(camera.width, 160, 3840);
    camera.height = std::clamp(camera.height, 120, 2160);
    camera.fps = std::clamp(camera.fps, 1, 120);
    if (!is_valid_fourcc_str(camera.fourcc)) {
        camera.fourcc = "MJPG";
    }

    auto sanitize_double = [](double val, double fallback, double lo, double hi) {
        if (!std::isfinite(val)) return fallback;
        return std::clamp(val, lo, hi);
    };
    auto sanitize_float = [](float val, float fallback, float lo, float hi) {
        if (!std::isfinite(val)) return fallback;
        return std::clamp(val, lo, hi);
    };

    camera.capture_timeout_seconds = sanitize_double(camera.capture_timeout_seconds, 5.0, 0.5, 60.0);

    biometrics.detection_threshold = sanitize_float(biometrics.detection_threshold, 0.7f, 0.3f, 0.99f);
    biometrics.cosine_similarity_threshold = sanitize_float(biometrics.cosine_similarity_threshold, 0.42f, 0.36f, 0.95f);
    if (biometrics.cosine_similarity_threshold < 0.40f) {
        std::cerr << "[WARN] cosine_similarity_threshold (" << biometrics.cosine_similarity_threshold
                  << ") is low and may increase false accepts.\n";
    }
    biometrics.consecutive_matches_required = std::clamp(biometrics.consecutive_matches_required, 2, 10);
    biometrics.min_brightness = sanitize_float(biometrics.min_brightness, 30.0f, 0.0f, 255.0f);
    if (biometrics.min_brightness < 10.0f) {
        std::cerr << "[WARN] min_brightness (" << biometrics.min_brightness << ") is very low.\n";
    }
    biometrics.min_sharpness_laplacian_var = sanitize_float(biometrics.min_sharpness_laplacian_var, 45.0f, 0.0f, 2000.0f);
    if (biometrics.min_sharpness_laplacian_var < 20.0f) {
        std::cerr << "[WARN] min_sharpness_laplacian_var (" << biometrics.min_sharpness_laplacian_var << ") is very low.\n";
    }
    biometrics.samples_to_enroll = std::clamp(biometrics.samples_to_enroll, 3, 20);

    if (!unlock.primary_command.empty() && !is_valid_command(unlock.primary_command)) {
        std::cerr << "[WARN] Invalid unlock.primary_command (empty argv[0] or NUL byte); clearing.\n";
        unlock.primary_command.clear();
    }
    if (!unlock.fallback_command.empty() && !is_valid_command(unlock.fallback_command)) {
        std::cerr << "[WARN] Invalid unlock.fallback_command (empty argv[0] or NUL byte); clearing.\n";
        unlock.fallback_command.clear();
    }
    if (!unlock.query_command.empty()) {
        std::vector<std::string> qtoks;
        if (!tokenize_command(unlock.query_command, qtoks)) {
            std::cerr << "[WARN] Invalid unlock.query_command; clearing.\n";
            unlock.query_command.clear();
        }
    }
    if (!unlock.screensaver_dbus_dest.empty() && !is_safe_dbus_token(unlock.screensaver_dbus_dest, false)) {
        std::cerr << "[WARN] Invalid screensaver_dbus_dest; clearing.\n";
        unlock.screensaver_dbus_dest.clear();
    }
    if (!unlock.screensaver_dbus_interface.empty() && !is_safe_dbus_token(unlock.screensaver_dbus_interface, false)) {
        std::cerr << "[WARN] Invalid screensaver_dbus_interface; clearing.\n";
        unlock.screensaver_dbus_interface.clear();
    }
    if (!unlock.screensaver_dbus_path.empty() && !is_safe_dbus_token(unlock.screensaver_dbus_path, true)) {
        std::cerr << "[WARN] Invalid screensaver_dbus_path; clearing.\n";
        unlock.screensaver_dbus_path.clear();
    }

    unlock.retry_delay_seconds = sanitize_double(unlock.retry_delay_seconds, 3.0, 0.5, 120.0);
    unlock.standby_delay_seconds = sanitize_double(unlock.standby_delay_seconds, 30.0, 1.0, 600.0);
    unlock.max_consecutive_attempts = std::clamp(unlock.max_consecutive_attempts, 1, 50);
}

bool AppConfig::load(const std::string& custom_path) {
    reset_defaults();
    explicit_config_path_ = custom_path;
    loaded_config_path_.clear();

    std::string config_file;

    if (!custom_path.empty()) {
        std::error_code ec;
        if (fs::exists(custom_path, ec)) {
            config_file = custom_path;
        } else {
            std::cerr << "[ERROR] Specified config file not found: " << custom_path << "\n";
            base_dir_.clear();
            return false;
        }
    } else {
        std::string user_home = get_user_home();
        std::vector<std::string> search_paths;
        if (!user_home.empty()) {
            search_paths.push_back(user_home + "/.config/linux-face-unlock/config.json");
            search_paths.push_back(user_home + "/.config/xfce-face-unlock/config.json");
        }
        search_paths.push_back("/etc/linux-face-unlock/config.json");
        search_paths.push_back("/etc/xfce-face-unlock/config.json");
        search_paths.push_back("/usr/local/share/linux-face-unlock/config.json");
        search_paths.push_back("/usr/share/linux-face-unlock/config.json");

        std::error_code ec;
        for (const auto& path : search_paths) {
            if (fs::exists(path, ec)) {
                config_file = path;
                break;
            }
        }
    }

    if (config_file.empty()) {
        std::cout << "[INFO] config.json not found in search paths. Using internal default values.\n";
        base_dir_.clear();
        std::cout << "[INFO] Desktop environment auto-detected: " << desktop_environment << "\n";
        return true;
    }

    loaded_config_path_ = config_file;
    base_dir_ = fs::path(config_file).parent_path().string();
    if (base_dir_.empty()) {
        base_dir_ = ".";
    }

    try {
        std::string raw_json;
        std::string read_err;
        if (!read_regular_file_bounded(config_file, MAX_CONFIG_FILE_BYTES, raw_json, &read_err)) {
            std::cerr << "[WARN] Unable to read config file: " << config_file << " (" << read_err << "). Using defaults.\n";
            reset_defaults();
            loaded_config_path_.clear();
            base_dir_.clear();
            return false;
        }

        json j = json::parse(raw_json);
        if (!j.is_object()) {
            std::cerr << "[ERROR] Config JSON root must be an object. Falling back to defaults.\n";
            reset_defaults();
            loaded_config_path_.clear();
            base_dir_.clear();
            return false;
        }

        // Desktop environment selection
        if (j.contains("desktop_environment") && j["desktop_environment"].is_string()) {
            desktop_environment = j["desktop_environment"].get<std::string>();
            unlock.desktop_environment = desktop_environment;
        }
        if (j.contains("unlock") && j["unlock"].is_object() &&
            j["unlock"].contains("desktop_environment") && j["unlock"]["desktop_environment"].is_string()) {
            desktop_environment = j["unlock"]["desktop_environment"].get<std::string>();
            unlock.desktop_environment = desktop_environment;
        }

        std::string lower_de = to_lower_str(desktop_environment);
        if (lower_de.empty()) {
            lower_de = "auto";
        }
        configured_desktop_environment_ = lower_de;

        if (lower_de == "auto") {
            std::string detected = detect_desktop_environment();
            std::cout << "[INFO] Desktop environment auto-detected: " << detected << "\n";
            apply_de_profile(detected);
            desktop_environment = detected;
            unlock.desktop_environment = detected;
        } else if (lower_de == "custom") {
            std::cout << "[INFO] Using custom desktop environment configuration.\n";
            desktop_environment = "custom";
            unlock.desktop_environment = "custom";
        } else {
            std::cout << "[INFO] Applying configured desktop environment profile: " << lower_de << "\n";
            apply_de_profile(lower_de);
            desktop_environment = lower_de;
            unlock.desktop_environment = lower_de;
        }

        // Camera section
        if (j.contains("camera") && j["camera"].is_object()) {
            auto& c = j["camera"];
            camera.primary_device = c.value("primary_device", camera.primary_device);
            camera.fallback_device = c.value("fallback_device", camera.fallback_device);
            camera.width = c.value("width", camera.width);
            camera.height = c.value("height", camera.height);
            camera.fps = c.value("fps", camera.fps);
            camera.fourcc = c.value("fourcc", camera.fourcc);
            camera.capture_timeout_seconds = c.value("capture_timeout_seconds", camera.capture_timeout_seconds);
        }

        // Biometrics section
        if (j.contains("biometrics") && j["biometrics"].is_object()) {
            auto& b = j["biometrics"];
            biometrics.face_detection_model = b.value("face_detection_model", biometrics.face_detection_model);
            biometrics.face_recognition_model = b.value("face_recognition_model", biometrics.face_recognition_model);
            biometrics.embeddings_file = b.value("embeddings_file", biometrics.embeddings_file);
            biometrics.detection_threshold = b.value("detection_threshold", biometrics.detection_threshold);
            biometrics.cosine_similarity_threshold = b.value("cosine_similarity_threshold", biometrics.cosine_similarity_threshold);
            biometrics.consecutive_matches_required = b.value("consecutive_matches_required", biometrics.consecutive_matches_required);
            biometrics.min_brightness = b.value("min_brightness", biometrics.min_brightness);
            biometrics.min_sharpness_laplacian_var = b.value("min_sharpness_laplacian_var", biometrics.min_sharpness_laplacian_var);
            biometrics.samples_to_enroll = b.value("samples_to_enroll", biometrics.samples_to_enroll);
        }

        // Unlock section (explicit settings override desktop profile)
        if (j.contains("unlock") && j["unlock"].is_object()) {
            auto& u = j["unlock"];
            if (u.contains("primary_command") && u["primary_command"].is_array()) {
                unlock.primary_command = u["primary_command"].get<std::vector<std::string>>();
                has_explicit_unlock_overrides_ = true;
            }
            if (u.contains("fallback_command") && u["fallback_command"].is_array()) {
                unlock.fallback_command = u["fallback_command"].get<std::vector<std::string>>();
                has_explicit_unlock_overrides_ = true;
            }
            if (u.contains("query_command") && u["query_command"].is_string()) {
                unlock.query_command = u["query_command"].get<std::string>();
                has_explicit_unlock_overrides_ = true;
            }
            if (u.contains("screensaver_dbus_dest") && u["screensaver_dbus_dest"].is_string()) {
                unlock.screensaver_dbus_dest = u["screensaver_dbus_dest"].get<std::string>();
                has_explicit_unlock_overrides_ = true;
            }
            if (u.contains("screensaver_dbus_path") && u["screensaver_dbus_path"].is_string()) {
                unlock.screensaver_dbus_path = u["screensaver_dbus_path"].get<std::string>();
                has_explicit_unlock_overrides_ = true;
            }
            if (u.contains("screensaver_dbus_interface") && u["screensaver_dbus_interface"].is_string()) {
                unlock.screensaver_dbus_interface = u["screensaver_dbus_interface"].get<std::string>();
                has_explicit_unlock_overrides_ = true;
            }
            unlock.retry_delay_seconds = u.value("retry_delay_seconds", unlock.retry_delay_seconds);
            unlock.standby_delay_seconds = u.value("standby_delay_seconds", unlock.standby_delay_seconds);
            unlock.max_consecutive_attempts = u.value("max_consecutive_attempts", unlock.max_consecutive_attempts);
            unlock.check_dpms_state = u.value("check_dpms_state", unlock.check_dpms_state);
            unlock.check_lid_state = u.value("check_lid_state", unlock.check_lid_state);
            unlock.check_user_activity = u.value("check_user_activity", unlock.check_user_activity);
        }

        validate();
        std::cout << "[INFO] Loaded configuration from: " << config_file << "\n";
        return true;
    } catch (const std::exception& e) {
        std::cerr << "[ERROR] Exception parsing config JSON: " << e.what() << ". Falling back to defaults.\n";
        reset_defaults();
        loaded_config_path_.clear();
        base_dir_.clear();
        return false;
    }
}

std::string AppConfig::resolve_writable_config_path() const {
    if (!explicit_config_path_.empty()) {
        return explicit_config_path_;
    }

    std::string user_home = get_user_home();
    std::string user_cfg = user_home.empty() ? "" : (user_home + "/.config/linux-face-unlock/config.json");

    if (!user_cfg.empty() && loaded_config_path_ == user_cfg) {
        return loaded_config_path_;
    }

    return user_cfg;
}

bool AppConfig::save(const std::string& custom_path, std::string* error_out) {
    validate();

    std::string target_path = custom_path.empty() ? resolve_writable_config_path() : custom_path;
    if (target_path.empty()) {
        if (error_out) *error_out = "Unable to determine a writable user config path";
        return false;
    }

    auto round2 = [](double v) { return std::round(v * 100.0) / 100.0; };
    auto round3 = [](double v) { return std::round(v * 1000.0) / 1000.0; };

    json j;
    j["desktop_environment"] = configured_desktop_environment_;
    j["camera"] = {
        {"primary_device", camera.primary_device},
        {"fallback_device", camera.fallback_device},
        {"width", camera.width},
        {"height", camera.height},
        {"fps", camera.fps},
        {"fourcc", camera.fourcc},
        {"capture_timeout_seconds", round2(camera.capture_timeout_seconds)}
    };
    j["biometrics"] = {
        {"face_detection_model", biometrics.face_detection_model},
        {"face_recognition_model", biometrics.face_recognition_model},
        {"embeddings_file", biometrics.embeddings_file},
        {"detection_threshold", round3(biometrics.detection_threshold)},
        {"cosine_similarity_threshold", round3(biometrics.cosine_similarity_threshold)},
        {"consecutive_matches_required", biometrics.consecutive_matches_required},
        {"min_brightness", round2(biometrics.min_brightness)},
        {"min_sharpness_laplacian_var", round2(biometrics.min_sharpness_laplacian_var)},
        {"samples_to_enroll", biometrics.samples_to_enroll}
    };

    json unlock_j = {
        {"retry_delay_seconds", round2(unlock.retry_delay_seconds)},
        {"standby_delay_seconds", round2(unlock.standby_delay_seconds)},
        {"max_consecutive_attempts", unlock.max_consecutive_attempts},
        {"check_dpms_state", unlock.check_dpms_state},
        {"check_lid_state", unlock.check_lid_state},
        {"check_user_activity", unlock.check_user_activity}
    };

    if (configured_desktop_environment_ == "custom" || has_explicit_unlock_overrides_) {
        unlock_j["primary_command"] = unlock.primary_command;
        unlock_j["fallback_command"] = unlock.fallback_command;
        unlock_j["query_command"] = unlock.query_command;
        unlock_j["screensaver_dbus_dest"] = unlock.screensaver_dbus_dest;
        unlock_j["screensaver_dbus_path"] = unlock.screensaver_dbus_path;
        unlock_j["screensaver_dbus_interface"] = unlock.screensaver_dbus_interface;
    }
    j["unlock"] = unlock_j;

    std::string content = j.dump(2) + "\n";
    unsigned int dir_mode = 0;
    std::string user_home = get_user_home();
    if (!user_home.empty()) {
        std::error_code ec;
        fs::path target_norm = fs::weakly_canonical(target_path, ec);
        if (!ec) {
            fs::path app_cfg_dir = fs::weakly_canonical(user_home + "/.config/linux-face-unlock", ec);
            if (!ec && is_within_dir(target_norm, app_cfg_dir)) {
                dir_mode = 0700;
            }
        }
    }
    if (!atomic_write_file(target_path, content.data(), content.size(), 0600, dir_mode, error_out)) {
        return false;
    }

    loaded_config_path_ = target_path;
    return true;
}

std::string AppConfig::resolve_path(const std::string& path) const {
    if (path.empty() || path.find('\0') != std::string::npos) return "";
    fs::path rel_path(path);
    if (rel_path.is_absolute()) {
        return path;
    }
    if (has_parent_traversal(rel_path)) {
        std::cerr << "[WARN] Rejecting relative path containing '..': " << path << "\n";
        return "";
    }

    std::string user_home = get_user_home();
    std::vector<std::string> search_roots;
    if (!base_dir_.empty()) {
        search_roots.push_back(base_dir_);
    }
    if (!user_home.empty()) {
        search_roots.push_back(user_home + "/.local/share/linux-face-unlock");
        search_roots.push_back(user_home + "/.local/share/xfce-face-unlock");
    }
    search_roots.push_back("/usr/local/share/linux-face-unlock");
    search_roots.push_back("/usr/local/share/xfce-face-unlock");
    search_roots.push_back("/usr/share/linux-face-unlock");
    search_roots.push_back("/usr/share/xfce-face-unlock");

    std::error_code ec;
    for (const auto& root : search_roots) {
        fs::path root_canon = fs::canonical(root, ec);
        if (ec) {
            ec.clear();
            continue;
        }
        fs::path p = root_canon / rel_path;
        if (fs::exists(p, ec) && !ec) {
            fs::path canonical = fs::canonical(p, ec);
            if (!ec && is_within_dir(canonical, root_canon)) {
                return canonical.string();
            }
        }
        ec.clear();
    }

    if (!base_dir_.empty()) {
        return (fs::path(base_dir_) / rel_path).string();
    }
    if (!user_home.empty()) {
        return (fs::path(user_home) / ".local/share/linux-face-unlock" / rel_path).string();
    }
    return "";
}

std::string AppConfig::resolve_model_path(const std::string& model_filename) const {
    return resolve_path(model_filename);
}

std::string AppConfig::resolve_embeddings_path() const {
    std::string user_home = get_user_home();
    std::string default_dir = user_home.empty() ? "" : (user_home + "/.local/share/linux-face-unlock");
    std::string legacy_dir = user_home.empty() ? "" : (user_home + "/.local/share/xfce-face-unlock");

    fs::path configured(biometrics.embeddings_file);
    bool invalid = biometrics.embeddings_file.empty() ||
                   biometrics.embeddings_file.find('\0') != std::string::npos ||
                   has_parent_traversal(configured);

    std::string filename = invalid ? "user_embeddings.npy" : configured.filename().string();
    if (filename.empty() || filename == "." || filename == "..") {
        filename = "user_embeddings.npy";
        invalid = true;
    }

    std::error_code ec;
    if (!invalid && configured.is_absolute()) {
        fs::path norm_cfg = fs::weakly_canonical(configured, ec);
        if (!ec) {
            bool in_user_dir = false;
            for (const auto& allowed : {default_dir, legacy_dir}) {
                if (!allowed.empty()) {
                    fs::path norm_allowed = fs::weakly_canonical(allowed, ec);
                    if (!ec && is_within_dir(norm_cfg, norm_allowed)) {
                        in_user_dir = true;
                        break;
                    }
                    ec.clear();
                }
            }
            if (in_user_dir || !explicit_config_path_.empty()) {
                return norm_cfg.string();
            }
        }
        std::cerr << "[WARN] Confining absolute embeddings_file to user data directory: " << filename << "\n";
    } else if (invalid) {
        std::cerr << "[WARN] Invalid embeddings_file path; using default user data directory.\n";
    }

    if (!default_dir.empty()) {
        // 1. Check standard XDG user data directory (~/.local/share/linux-face-unlock/<filename>)
        std::string xdg_path = default_dir + "/" + filename;
        auto st = fs::symlink_status(xdg_path, ec);
        if (!ec && fs::exists(st)) {
            return xdg_path;
        }
        ec.clear();

        // 2. Check legacy XDG user data directory (~/.local/share/xfce-face-unlock/<filename>)
        std::string legacy_xdg = legacy_dir + "/" + filename;
        auto legacy_st = fs::symlink_status(legacy_xdg, ec);
        if (!ec && fs::exists(legacy_st)) {
            return legacy_xdg;
        }
        ec.clear();
    }

    // 3. Only when an explicit --config path was provided, check relative to that config's directory
    if (!invalid && !explicit_config_path_.empty() && !base_dir_.empty()) {
        fs::path base_canon = fs::canonical(base_dir_, ec);
        if (!ec) {
            fs::path candidate = base_canon / configured;
            auto cand_st = fs::symlink_status(candidate, ec);
            if (!ec && fs::exists(cand_st)) {
                fs::path cand_canon = fs::canonical(candidate, ec);
                if (!ec && is_within_dir(cand_canon, base_canon)) {
                    return cand_canon.string();
                }
            }
        }
        ec.clear();
    }

    // 4. Default to standard XDG data directory for enrollment and daemon runtime
    if (!default_dir.empty()) {
        return default_dir + "/" + filename;
    }
    if (!base_dir_.empty()) {
        return (fs::path(base_dir_) / filename).string();
    }
    return filename;
}
