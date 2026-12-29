/**
 * @file config.hpp
 * @brief Configuration data structures and JSON loader for Linux Face Unlock (userspace-face-unlock).
 *
 * Licensed under the GNU General Public License v3.0.
 */

#ifndef CONFIG_HPP
#define CONFIG_HPP

#include <cstddef>
#include <string>
#include <vector>

/**
 * @brief Atomically writes a byte buffer to target filepath using openat(O_CREAT|O_EXCL|O_NOFOLLOW),
 *        fchmod, fsync, renameat, and dir fsync.
 * @param dir_mode If non-zero, enforces chmod(dir_mode) and ownership on parent directory (excluding root/tmp/HOME).
 */
bool atomic_write_file(
    const std::string& filepath,
    const char* data,
    size_t size,
    unsigned int file_mode = 0600,
    unsigned int dir_mode = 0,
    std::string* error_out = nullptr
);

/**
 * @brief Opens the per-user instance lockfile securely (O_NOFOLLOW | O_CLOEXEC, owner & regular file checks).
 * @param create If true, creates the lock directory and file when missing.
 * @return Open file descriptor on success, or -1 on error.
 */
int open_instance_lockfile(
    bool create,
    std::string* path_out = nullptr,
    std::string* error_out = nullptr
);

struct CameraConfig {
    std::string primary_device = "/dev/video0";
    std::string fallback_device = "/dev/video0";
    int width = 640;
    int height = 480;
    int fps = 30;
    std::string fourcc = "MJPG";
    double capture_timeout_seconds = 5.0;
};

struct BiometricsConfig {
    std::string face_detection_model = "models/face_detection_yunet_2022mar.onnx";
    std::string face_recognition_model = "models/face_recognition_sface_2021dec.onnx";
    std::string embeddings_file = "data/user_embeddings.npy";
    float detection_threshold = 0.7f;
    float cosine_similarity_threshold = 0.42f;
    int consecutive_matches_required = 2;
    float min_brightness = 30.0f;
    float min_sharpness_laplacian_var = 45.0f;
    int samples_to_enroll = 5;
};

struct UnlockConfig {
    std::string desktop_environment = "auto";
    std::vector<std::string> primary_command = {"xfce4-screensaver-command", "-d"};
    std::vector<std::string> fallback_command = {"loginctl", "unlock-session"};
    std::string query_command = "xfce4-screensaver-command -q";
    std::string screensaver_dbus_dest = "org.xfce.ScreenSaver";
    std::string screensaver_dbus_path = "/org/xfce/ScreenSaver";
    std::string screensaver_dbus_interface = "org.xfce.ScreenSaver";
    double retry_delay_seconds = 3.0;
    double standby_delay_seconds = 30.0;
    int max_consecutive_attempts = 2;
    bool check_dpms_state = true;
    bool check_lid_state = true;
    bool check_user_activity = true;
};

class AppConfig {
public:
    std::string desktop_environment = "auto";
    CameraConfig camera;
    BiometricsConfig biometrics;
    UnlockConfig unlock;

    /**
     * @brief Detects the active desktop environment using environment variables.
     * @return Lowercase string identifier: "xfce", "cinnamon", "mate", or "generic".
     */
    static std::string detect_desktop_environment();

    /**
     * @brief Applies default D-Bus and command settings for a given desktop environment.
     * @param de_name Name of the desktop environment ("xfce", "cinnamon", "mate", "generic", "kde").
     */
    void apply_de_profile(const std::string& de_name);

    /**
     * @brief Returns the configured desktop environment ("auto", "xfce", "cinnamon", "mate", "custom", ...).
     */
    const std::string& configured_desktop_environment() const { return configured_desktop_environment_; }

    /**
     * @brief Updates the configured desktop environment and applies the matching profile when not custom.
     */
    void set_configured_desktop_environment(const std::string& de_name);

    /**
     * @brief Resets all configuration fields to built-in defaults.
     */
    void reset_defaults();

    /**
     * @brief Validates and clamps numeric configuration bounds safely.
     */
    void validate();

    /**
     * @brief Loads configuration from specified path or standard search locations.
     * @param custom_path Optional explicit path to config.json.
     * @return True if successfully loaded or defaulted.
     */
    bool load(const std::string& custom_path = "");

    /**
     * @brief Returns the config file path loaded by load(), or empty if built-in defaults were used.
     */
    const std::string& loaded_config_path() const { return loaded_config_path_; }

    /**
     * @brief Resolves a user-writable path for saving config.json without root permissions.
     */
    std::string resolve_writable_config_path() const;

    /**
     * @brief Atomically writes current configuration to disk (temp file + rename).
     * @param custom_path Optional explicit target path; otherwise uses resolve_writable_config_path().
     * @param error_out Optional error message if saving fails.
     * @return True on success.
     */
    bool save(const std::string& custom_path = "", std::string* error_out = nullptr);

    /**
     * @brief Resolves relative file paths by searching standard app directories.
     */
    std::string resolve_path(const std::string& relative_or_absolute_path) const;

    /**
     * @brief Resolves model path looking in local directory and standard share paths.
     */
    std::string resolve_model_path(const std::string& model_filename) const;

    /**
     * @brief Resolves embeddings path looking in data/ and user share paths.
     */
    std::string resolve_embeddings_path() const;

private:
    std::string base_dir_;
    std::string configured_desktop_environment_ = "auto";
    std::string loaded_config_path_;
    std::string explicit_config_path_;
    bool has_explicit_unlock_overrides_ = false;
};

#endif // CONFIG_HPP
