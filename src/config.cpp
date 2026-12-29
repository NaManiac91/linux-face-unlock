/**
 * @file config.cpp
 * @brief Implementation of configuration loading and path resolution.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#include "config.hpp"

#include <iostream>
#include <fstream>
#include <filesystem>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <pwd.h>
#include <nlohmann/json.hpp>

namespace fs = std::filesystem;
using json = nlohmann::json;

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
    if (filepath.empty()) {
        if (error_out) *error_out = "Empty target filepath";
        return false;
    }

    fs::path p(filepath);
    std::error_code ec;
    if (p.has_parent_path()) {
        bool existed = fs::exists(p.parent_path(), ec);
        fs::create_directories(p.parent_path(), ec);
        if (ec) {
            if (error_out) *error_out = "Cannot create directory: " + ec.message();
            return false;
        }
        if (!existed && dir_mode != 0) {
            chmod(p.parent_path().c_str(), static_cast<mode_t>(dir_mode));
        }
    }

    std::string tmpl_str = filepath + ".tmp.XXXXXX";
    std::vector<char> tmpl(tmpl_str.begin(), tmpl_str.end());
    tmpl.push_back('\0');

    int fd = mkstemp(tmpl.data());
    if (fd < 0) {
        if (error_out) *error_out = std::string("mkstemp failed: ") + std::strerror(errno);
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
            unlink(tmpl.data());
            return false;
        }
        written += static_cast<size_t>(n);
    }

    if (fchmod(fd, static_cast<mode_t>(file_mode)) != 0) {
        if (error_out) *error_out = std::string("fchmod failed: ") + std::strerror(errno);
        close(fd);
        unlink(tmpl.data());
        return false;
    }

    if (close(fd) != 0) {
        if (error_out) *error_out = std::string("close failed: ") + std::strerror(errno);
        unlink(tmpl.data());
        return false;
    }

    fs::rename(tmpl.data(), filepath, ec);
    if (ec) {
        unlink(tmpl.data());
        if (error_out) *error_out = "Atomic rename failed: " + ec.message();
        return false;
    }

    return true;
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
    if (camera.fourcc.size() != 4) {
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

    biometrics.detection_threshold = sanitize_float(biometrics.detection_threshold, 0.7f, 0.1f, 0.99f);
    biometrics.cosine_similarity_threshold = sanitize_float(biometrics.cosine_similarity_threshold, 0.42f, 0.10f, 0.95f);
    biometrics.consecutive_matches_required = std::clamp(biometrics.consecutive_matches_required, 1, 10);
    biometrics.min_brightness = sanitize_float(biometrics.min_brightness, 30.0f, 0.0f, 255.0f);
    biometrics.min_sharpness_laplacian_var = sanitize_float(biometrics.min_sharpness_laplacian_var, 45.0f, 0.0f, 2000.0f);
    biometrics.samples_to_enroll = std::clamp(biometrics.samples_to_enroll, 3, 20);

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
        }
    } else {
        std::string user_home = get_user_home();
        std::vector<std::string> search_paths = {"config.json"};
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
        base_dir_ = ".";
        std::cout << "[INFO] Desktop environment auto-detected: " << desktop_environment << "\n";
        return true;
    }

    loaded_config_path_ = config_file;
    base_dir_ = fs::path(config_file).parent_path().string();
    if (base_dir_.empty()) {
        base_dir_ = ".";
    }

    try {
        std::ifstream f(config_file);
        if (!f.is_open()) {
            std::cerr << "[WARN] Unable to open config file: " << config_file << ". Using defaults.\n";
            reset_defaults();
            loaded_config_path_.clear();
            base_dir_ = ".";
            return false;
        }

        json j;
        f >> j;

        // Desktop environment selection
        if (j.contains("desktop_environment") && j["desktop_environment"].is_string()) {
            desktop_environment = j["desktop_environment"].get<std::string>();
            unlock.desktop_environment = desktop_environment;
        }
        if (j.contains("unlock") && j["unlock"].contains("desktop_environment") && j["unlock"]["desktop_environment"].is_string()) {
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
        base_dir_ = ".";
        return false;
    }
}

std::string AppConfig::resolve_writable_config_path() const {
    if (!explicit_config_path_.empty()) {
        return explicit_config_path_;
    }

    std::string user_home = get_user_home();
    std::string user_cfg = user_home.empty() ? "" : (user_home + "/.config/linux-face-unlock/config.json");

    if (!loaded_config_path_.empty()) {
        std::error_code ec;
        fs::path abs_loaded = fs::weakly_canonical(fs::absolute(loaded_config_path_, ec), ec);
        std::string abs_str = abs_loaded.string();

        // System paths must never be written directly by userspace GUI
        static constexpr const char* kSystemPrefixes[] = {
            "/usr/", "/etc/", "/lib/", "/opt/", "/var/", "/bin/", "/sbin/"
        };
        bool is_system_path = false;
        for (const char* prefix : kSystemPrefixes) {
            if (abs_str.rfind(prefix, 0) == 0) {
                is_system_path = true;
                break;
            }
        }

        if (!is_system_path && !abs_str.empty()) {
            if (!user_cfg.empty() && loaded_config_path_ == user_cfg) {
                return loaded_config_path_;
            }
            if (fs::path(loaded_config_path_).filename() == "config.json" &&
                access(loaded_config_path_.c_str(), W_OK) == 0) {
                return loaded_config_path_;
            }
        }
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
    if (!atomic_write_file(target_path, content.data(), content.size(), 0644, 0700, error_out)) {
        return false;
    }

    loaded_config_path_ = target_path;
    return true;
}

std::string AppConfig::resolve_path(const std::string& path) const {
    if (path.empty()) return "";
    if (fs::path(path).is_absolute()) {
        return path;
    }

    std::string user_home = get_user_home();
    std::vector<std::string> search_roots = { base_dir_, "." };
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
        fs::path p = fs::path(root) / path;
        if (fs::exists(p, ec)) {
            fs::path canonical = fs::canonical(p, ec);
            return ec ? p.string() : canonical.string();
        }
    }

    // Return relative to base_dir as fallback
    return (fs::path(base_dir_) / path).string();
}

std::string AppConfig::resolve_model_path(const std::string& model_filename) const {
    return resolve_path(model_filename);
}

std::string AppConfig::resolve_embeddings_path() const {
    if (fs::path(biometrics.embeddings_file).is_absolute()) {
        return biometrics.embeddings_file;
    }

    std::string filename = fs::path(biometrics.embeddings_file).filename().string();
    if (filename.empty()) {
        filename = "user_embeddings.npy";
    }

    std::string user_home = get_user_home();
    std::error_code ec;

    if (!user_home.empty()) {
        // 1. Check standard XDG user data directory (~/.local/share/linux-face-unlock/<filename>)
        std::string xdg_path = user_home + "/.local/share/linux-face-unlock/" + filename;
        if (fs::exists(xdg_path, ec)) {
            return xdg_path;
        }

        // 2. Check legacy XDG user data directory (~/.local/share/xfce-face-unlock/<filename>)
        std::string legacy_xdg = user_home + "/.local/share/xfce-face-unlock/" + filename;
        if (fs::exists(legacy_xdg, ec)) {
            return legacy_xdg;
        }
    }

    // 3. Check if candidate exists in any standard search root (e.g. data/user_embeddings.npy in local repo)
    std::string candidate = resolve_path(biometrics.embeddings_file);
    if (!candidate.empty() && fs::exists(candidate, ec)) {
        return candidate;
    }

    // 4. Default to standard XDG data directory for enrollment and daemon runtime
    if (!user_home.empty()) {
        return user_home + "/.local/share/linux-face-unlock/" + filename;
    }
    return (fs::path(base_dir_) / biometrics.embeddings_file).string();
}
