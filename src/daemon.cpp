/**
 * @file daemon.cpp
 * @brief Implementation of the background Face Unlock Daemon.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#include "daemon.hpp"
#include "camera_utils.hpp"
#include "process_utils.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <sys/file.h>
#include <unistd.h>

namespace {

volatile sig_atomic_t g_stop_signal = 0;

void signal_handler(int signum) {
    g_stop_signal = signum;
}

bool is_valid_session_id(const char* val) {
    if (!val || val[0] == '\0' || val[0] == '-') {
        return false;
    }
    size_t len = 0;
    for (const char* p = val; *p != '\0'; ++p) {
        unsigned char c = static_cast<unsigned char>(*p);
        if (!std::isalnum(c) && c != '_' && c != '-') {
            return false;
        }
        if (++len > 64) {
            return false;
        }
    }
    return true;
}

std::vector<std::string> resolve_unlock_command(const std::vector<std::string>& base_cmd) {
    std::vector<std::string> cmd = base_cmd;
    if (cmd.size() == 2 && cmd[0] == "loginctl" && cmd[1] == "unlock-session") {
        const char* session_id = getenv("XDG_SESSION_ID");
        if (is_valid_session_id(session_id)) {
            cmd.emplace_back(session_id);
        } else {
            CommandResult res = run_command_argv(
                {"loginctl", "show-user", std::to_string(getuid()), "-p", "Display", "--value"},
                1.5,
                true,
                true,
                128
            );
            if (res.succeeded()) {
                std::string sid = res.stdout_text;
                while (!sid.empty() && (sid.back() == '\n' || sid.back() == '\r' || sid.back() == ' ')) {
                    sid.pop_back();
                }
                if (is_valid_session_id(sid.c_str())) {
                    cmd.push_back(std::move(sid));
                }
            }
        }
    }
    return cmd;
}

} // namespace

LinuxFaceUnlockDaemon::LinuxFaceUnlockDaemon(const std::string& config_path)
    : config_path_(config_path) {
    config_loaded_ = config_.load(config_path_);
    if (!config_loaded_) {
        std::cerr << "[ERROR] Configuration failed to load; daemon will refuse to start with downgraded defaults.\n";
    }

    g_stop_signal = 0;
    struct sigaction sa{};
    sa.sa_handler = signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
}

LinuxFaceUnlockDaemon::~LinuxFaceUnlockDaemon() {
    release_instance_lock();
}

bool LinuxFaceUnlockDaemon::should_continue() const {
    return running_.load() && g_stop_signal == 0;
}

bool LinuxFaceUnlockDaemon::acquire_instance_lock() {
    std::string lock_path;
    std::string lock_err;
    lock_fd_ = open_instance_lockfile(true, &lock_path, &lock_err);
    if (lock_fd_ < 0) {
        std::cerr << "[ERROR] Failed to open instance lockfile (" << lock_path << "): " << lock_err << "\n";
        return false;
    }

    if (flock(lock_fd_, LOCK_EX | LOCK_NB) < 0) {
        std::cerr << "============================================================\n";
        std::cerr << "[ERROR] Another instance of linux-face-unlock is already running!\n";
        std::cerr << "Stop the background service first: systemctl --user stop linux-face-unlock.service\n";
        std::cerr << "============================================================\n";
        close(lock_fd_);
        lock_fd_ = -1;
        return false;
    }

    std::string pid_str = std::to_string(getpid()) + "\n";
    if (ftruncate(lock_fd_, 0) == 0) {
        size_t written = 0;
        while (written < pid_str.size()) {
            ssize_t n = write(lock_fd_, pid_str.data() + written, pid_str.size() - written);
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            written += static_cast<size_t>(n);
        }
    }
    return true;
}

void LinuxFaceUnlockDaemon::release_instance_lock() {
    if (lock_fd_ >= 0) {
        flock(lock_fd_, LOCK_UN);
        close(lock_fd_);
        lock_fd_ = -1;
    }
}

void LinuxFaceUnlockDaemon::stop() {
    running_.store(false);
}

bool LinuxFaceUnlockDaemon::initialize() {
    if (!config_loaded_) {
        std::cerr << "[ERROR] Aborting daemon startup because configuration failed to load.\n";
        return false;
    }
    if (!acquire_instance_lock()) {
        return false;
    }

    std::cout << "[INFO] Initializing YuNet and SFace neural network models...\n";

    std::string det_path = config_.resolve_model_path(config_.biometrics.face_detection_model);
    std::string rec_path = config_.resolve_model_path(config_.biometrics.face_recognition_model);
    std::string emb_path = config_.resolve_embeddings_path();

    try {
        engine_ = std::make_unique<FaceEngine>(
            det_path,
            rec_path,
            config_.camera.width,
            config_.camera.height,
            config_.biometrics.detection_threshold
        );
    } catch (const std::exception& e) {
        std::cerr << "[ERROR] Model initialization failed: " << e.what() << "\n";
        return false;
    }

    enrolled_embeddings_ = FaceEngine::load_embeddings(emb_path);
    if (enrolled_embeddings_.empty()) {
        std::cerr << "[ERROR] No valid enrolled face templates found at: " << emb_path << "\n";
        std::cerr << "[ERROR] Please run 'linux-face-unlock --enroll' first to register your face.\n";
        return false;
    }

    std::cout << "[INFO] Loaded " << enrolled_embeddings_.size() << " enrolled face biometric templates.\n";

    dbus_listener_ = std::make_unique<DBusListener>(
        config_.unlock.screensaver_dbus_dest,
        config_.unlock.screensaver_dbus_path,
        config_.unlock.screensaver_dbus_interface,
        config_.unlock.query_command
    );

    return true;
}

bool LinuxFaceUnlockDaemon::trigger_unlock() {
    std::cout << "[INFO] Triggering screen unlock...\n";

    // Wake and reset X11 display first
    x11_monitor_.ensure_connected();
    x11_monitor_.wake_display();

    // 1. Try primary unlock command
    auto primary_cmd = resolve_unlock_command(config_.unlock.primary_command);
    if (is_valid_command(primary_cmd) && execute_command_argv(primary_cmd, 5.0)) {
        std::cout << "[INFO] Screen unlocked successfully via primary command.\n";
        is_locked_ = false;
        x11_monitor_.wake_display();
        return true;
    }

    // 2. Fallback command
    auto fallback_cmd = resolve_unlock_command(config_.unlock.fallback_command);
    if (is_valid_command(fallback_cmd)) {
        std::cout << "[WARN] Primary unlock failed. Attempting fallback command...\n";
        if (execute_command_argv(fallback_cmd, 5.0)) {
            std::cout << "[INFO] Screen unlocked successfully via fallback command.\n";
            is_locked_ = false;
            x11_monitor_.wake_display();
            return true;
        }
    }

    std::cerr << "[ERROR] All unlock commands failed.\n";
    return false;
}

bool LinuxFaceUnlockDaemon::attempt_face_recognition() {
    return run_recognition_attempt() == AttemptOutcome::Unlocked;
}

LinuxFaceUnlockDaemon::AttemptOutcome LinuxFaceUnlockDaemon::run_recognition_attempt() {
    std::string camera_device = resolve_camera_device(config_.camera);
    double max_timeout = config_.camera.capture_timeout_seconds;
    float cos_threshold = config_.biometrics.cosine_similarity_threshold;
    int consecutive_required = config_.biometrics.consecutive_matches_required;
    float min_brightness = config_.biometrics.min_brightness;
    float min_sharpness = config_.biometrics.min_sharpness_laplacian_var;

    std::cout << "[INFO] Activating camera (" << camera_device
              << ") for face recognition (timeout: " << max_timeout << "s)...\n";

    std::unique_ptr<cv::VideoCapture> cap;
    try {
        cap = open_camera_with_fallback(config_.camera);
    } catch (const std::exception& e) {
        std::cerr << "[WARN] Camera device unavailable: " << e.what() << "\n";
        return AttemptOutcome::AmbientAbort;
    }

    auto start_time = std::chrono::steady_clock::now();
    int consecutive_matches = 0;
    int dark_frames_count = 0;
    bool saw_unverified_face = false;
    bool aborted_dark = false;
    cv::Mat frame;

    while (should_continue()) {
        // Check timeout
        auto now = std::chrono::steady_clock::now();
        double elapsed = std::chrono::duration<double>(now - start_time).count();
        if (elapsed >= max_timeout) {
            break;
        }

        // Abort immediately if laptop lid closed or display powered off
        if (config_.unlock.check_lid_state && is_laptop_lid_closed()) {
            std::cout << "[INFO] Laptop lid closed during recognition. Releasing camera.\n";
            cap->release();
            return AttemptOutcome::AmbientAbort;
        }
        if (config_.unlock.check_dpms_state && !x11_monitor_.is_display_on()) {
            std::cout << "[INFO] Display entered sleep during recognition. Releasing camera.\n";
            cap->release();
            return AttemptOutcome::AmbientAbort;
        }

        // Check if unlocked externally (e.g. password entered)
        bool current_locked = is_locked_;
        if (dbus_listener_->check_signal(current_locked)) {
            if (!current_locked) {
                std::cout << "[INFO] Screen unlocked externally. Releasing camera.\n";
                is_locked_ = false;
                cap->release();
                return AttemptOutcome::Unlocked;
            }
        }

        if (!cap->read(frame) || frame.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }

        // Check ambient lighting and focus quality
        AmbientQuality quality = check_ambient_quality(frame, min_brightness, min_sharpness);
        if (!quality.is_valid) {
            if (quality.brightness < min_brightness) {
                dark_frames_count++;
                if (dark_frames_count >= 12) {
                    std::cout << "[INFO] Ambient lighting too dark (mean: "
                              << quality.brightness << "). Aborting camera attempt.\n";
                    aborted_dark = true;
                    break;
                }
            } else {
                dark_frames_count = 0;
            }
            consecutive_matches = 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        dark_frames_count = 0;

        // Detect face and extract embedding safely
        cv::Mat faces;
        try {
            faces = engine_->detect_faces(frame);
        } catch (const std::exception& e) {
            std::cerr << "[WARN] Face detection error: " << e.what() << "\n";
            consecutive_matches = 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }

        if (!faces.empty() && faces.rows == 1 &&
            FaceEngine::is_face_size_valid(faces.row(0), frame.cols, frame.rows)) {
            cv::Mat embedding;
            try {
                embedding = engine_->extract_embedding(frame, faces.row(0));
            } catch (const std::exception& e) {
                std::cerr << "[WARN] Embedding extraction error: " << e.what() << "\n";
                consecutive_matches = 0;
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                continue;
            }

            if (embedding.empty()) {
                consecutive_matches = 0;
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                continue;
            }

            double score = engine_->compare_against_enrolled(embedding, enrolled_embeddings_);
            if (score >= cos_threshold) {
                consecutive_matches++;
                std::cout << "[INFO] Match frame #" << consecutive_matches << "/" << consecutive_required
                          << " (Score: " << score << " >= " << cos_threshold << ")\n";

                if (consecutive_matches >= consecutive_required) {
                    std::cout << "[INFO] Face verified! Releasing camera and triggering unlock...\n";
                    cap->release();
                    return trigger_unlock() ? AttemptOutcome::Unlocked : AttemptOutcome::UnlockFailed;
                }
            } else {
                saw_unverified_face = true;
                consecutive_matches = 0;
            }
        } else {
            consecutive_matches = 0;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    cap->release();
    if (!aborted_dark) {
        std::cout << "[INFO] Face recognition timed out after " << max_timeout << "s without confirmation.\n";
    }
    if (saw_unverified_face) {
        return AttemptOutcome::Mismatch;
    }
    return AttemptOutcome::AmbientAbort;
}

bool LinuxFaceUnlockDaemon::run() {
    if (!initialize()) {
        std::cerr << "[ERROR] Daemon initialization failed. Exiting.\n";
        return false;
    }

    std::string de_label = config_.unlock.desktop_environment;
    std::transform(de_label.begin(), de_label.end(), de_label.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    std::cout << "[INFO] Daemon started. Monitoring " << de_label << " lock state.\n";

    double retry_cooldown = config_.unlock.retry_delay_seconds;
    double standby_cooldown = config_.unlock.standby_delay_seconds;
    int max_attempts = config_.unlock.max_consecutive_attempts;
    int max_cycle_attempts = std::max(max_attempts, std::min(max_attempts * 3, 15));

    auto last_attempt_time = std::chrono::steady_clock::time_point{};
    auto last_watchdog_time = std::chrono::steady_clock::now();

    is_locked_ = dbus_listener_->query_screen_locked();
    failed_attempts_ = 0;
    total_failed_attempts_ = 0;
    lock_cycle_exhausted_ = false;
    display_was_active_ = x11_monitor_.is_display_on();
    lid_was_closed_ = is_laptop_lid_closed();
    last_idle_ms_ = x11_monitor_.get_user_idle_ms();

    while (should_continue()) {
        // 1. Process incoming D-Bus signals
        bool signal_locked = is_locked_;
        if (dbus_listener_->check_signal(signal_locked)) {
            if (signal_locked != is_locked_) {
                is_locked_ = signal_locked;
                failed_attempts_ = 0;
                total_failed_attempts_ = 0;
                lock_cycle_exhausted_ = false;
                last_attempt_time = std::chrono::steady_clock::time_point{};
                lid_was_closed_ = is_laptop_lid_closed();
                last_idle_ms_ = x11_monitor_.get_user_idle_ms();

                std::cout << "[INFO] D-Bus ActiveChanged signal received: Screen "
                          << (is_locked_ ? "LOCKED" : "UNLOCKED") << ".\n";
            }
        }

        auto now = std::chrono::steady_clock::now();

        // 2. Slow fallback watchdog check, X11 reconnect & throttled D-Bus reconnect (rate-limited)
        if (!x11_monitor_.is_available()) {
            x11_monitor_.ensure_connected();
        }
        double watchdog_elapsed = std::chrono::duration<double>(now - last_watchdog_time).count();
        if (watchdog_elapsed >= 20.0) {
            last_watchdog_time = now;
            dbus_listener_->reconnect();
            bool queried_locked = dbus_listener_->query_screen_locked();
            if (queried_locked != is_locked_) {
                is_locked_ = queried_locked;
                failed_attempts_ = 0;
                total_failed_attempts_ = 0;
                lock_cycle_exhausted_ = false;
                last_attempt_time = std::chrono::steady_clock::time_point{};
                std::cout << "[INFO] Lock state updated via watchdog query: "
                          << (is_locked_ ? "LOCKED" : "UNLOCKED") << ".\n";
            }
        }

        if (is_locked_) {
            if (lock_cycle_exhausted_) {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                continue;
            }

            // Check hardware laptop lid
            if (config_.unlock.check_lid_state) {
                bool lid_closed = is_laptop_lid_closed();
                if (lid_closed) {
                    if (!lid_was_closed_) {
                        std::cout << "[INFO] Laptop lid is closed. Pausing camera attempts to preserve battery.\n";
                        lid_was_closed_ = true;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(500));
                    continue;
                }

                if (lid_was_closed_ && !lid_closed) {
                    std::cout << "[INFO] Laptop lid opened. Initiating face recognition immediately.\n";
                    lid_was_closed_ = false;
                    failed_attempts_ = 0;
                    last_attempt_time = std::chrono::steady_clock::time_point{};
                }
            }

            // Check display DPMS status
            if (config_.unlock.check_dpms_state) {
                bool display_active = x11_monitor_.is_display_on();
                if (!display_active) {
                    if (display_was_active_) {
                        std::cout << "[INFO] Display is sleeping (DPMS Off). Pausing camera attempts.\n";
                        display_was_active_ = false;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(500));
                    continue;
                }

                if (!display_was_active_ && display_active) {
                    std::cout << "[INFO] Display woke up (DPMS On). Resetting unlock attempts.\n";
                    display_was_active_ = true;
                    failed_attempts_ = 0;
                    last_attempt_time = std::chrono::steady_clock::time_point{};
                }
            }

            // Check user activity via X11 idle time (keyboard/mouse)
            if (config_.unlock.check_user_activity) {
                long idle_ms = x11_monitor_.get_user_idle_ms();
                if (idle_ms >= 0) {
                    if (idle_ms < 1000 && last_idle_ms_ > 1500) {
                        double current_cd = (failed_attempts_ >= max_attempts) ? standby_cooldown : retry_cooldown;
                        double since_last = std::chrono::duration<double>(now - last_attempt_time).count();
                        if (failed_attempts_ > 0 || since_last < current_cd) {
                            std::cout << "[INFO] User activity detected (idle: " << idle_ms
                                      << " ms). Resetting unlock cooldown.\n";
                            failed_attempts_ = 0;
                            last_attempt_time = std::chrono::steady_clock::time_point{};
                        }
                    }
                    last_idle_ms_ = idle_ms;
                }
            }

            double current_cooldown = (failed_attempts_ >= max_attempts) ? standby_cooldown : retry_cooldown;
            double time_since_last = std::chrono::duration<double>(now - last_attempt_time).count();

            if (time_since_last >= current_cooldown) {
                if (failed_attempts_ >= max_attempts) {
                    std::cout << "[INFO] Retrying face recognition after standby (cooldown: "
                              << standby_cooldown << "s)...\n";
                } else {
                    std::cout << "[INFO] Screen is locked (attempt " << (failed_attempts_ + 1)
                              << "/" << max_attempts << ", mismatches " << total_failed_attempts_
                              << "/" << max_cycle_attempts << "). Initiating face recognition...\n";
                }

                AttemptOutcome outcome = run_recognition_attempt();
                last_attempt_time = std::chrono::steady_clock::now();

                if (outcome == AttemptOutcome::Unlocked) {
                    is_locked_ = false;
                    failed_attempts_ = 0;
                    total_failed_attempts_ = 0;
                    lock_cycle_exhausted_ = false;
                    std::this_thread::sleep_for(std::chrono::seconds(1));
                } else {
                    failed_attempts_++;
                    if (outcome == AttemptOutcome::Mismatch) {
                        total_failed_attempts_++;
                    }
                    if (total_failed_attempts_ >= max_cycle_attempts) {
                        lock_cycle_exhausted_ = true;
                        std::cout << "[INFO] Maximum biometric mismatch attempts (" << max_cycle_attempts
                                  << ") reached for this lock cycle. Please unlock with your password.\n";
                    } else if (failed_attempts_ >= max_attempts) {
                        std::cout << "[INFO] Max consecutive attempts (" << max_attempts
                                  << ") reached. Entering power-save standby (cooldown: "
                                  << standby_cooldown << "s until wake or timeout)...\n";
                    }
                }
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            }
        } else {
            display_was_active_ = true;
            lid_was_closed_ = is_laptop_lid_closed();
            last_idle_ms_ = x11_monitor_.get_user_idle_ms();

            // Unlocked: sleep calmly to keep CPU usage minimal
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    }

    if (g_stop_signal != 0) {
        std::cout << "\n[INFO] Received termination signal (" << g_stop_signal << "). Shutting down...\n";
    }
    std::cout << "[INFO] Daemon stopped.\n";
    return true;
}
