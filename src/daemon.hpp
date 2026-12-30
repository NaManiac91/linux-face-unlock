/**
 * @file daemon.hpp
 * @brief Background service daemon managing lock state, biometrics, and power states.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#ifndef DAEMON_HPP
#define DAEMON_HPP

#include "config.hpp"
#include "face_engine.hpp"
#include "power_monitor.hpp"
#include "dbus_listener.hpp"

#include <atomic>
#include <memory>
#include <string>
#include <vector>
#include <opencv2/core.hpp>

class LinuxFaceUnlockDaemon {
public:
    explicit LinuxFaceUnlockDaemon(const std::string& config_path = "");
    ~LinuxFaceUnlockDaemon();

    LinuxFaceUnlockDaemon(const LinuxFaceUnlockDaemon&) = delete;
    LinuxFaceUnlockDaemon& operator=(const LinuxFaceUnlockDaemon&) = delete;

    /**
     * @brief Initializes biometrics engine, loads enrolled templates, and acquires lock.
     */
    bool initialize();

    /**
     * @brief Starts daemon loop monitoring screen lock states.
     * @return True on clean shutdown, False if initialization failed.
     */
    bool run();

    /**
     * @brief Stops daemon loop gracefully upon signal.
     */
    void stop();

    /**
     * @brief Attempts facial recognition for up to capture_timeout_seconds.
     */
    bool attempt_face_recognition();

    /**
     * @brief Triggers screen unlock commands upon confirmed biometric match.
     */
    bool trigger_unlock();

private:
    enum class AttemptOutcome {
        Unlocked,
        Mismatch,
        AmbientAbort,
        UnlockFailed,
    };

    AttemptOutcome run_recognition_attempt();
    bool should_continue() const;
    bool acquire_instance_lock();
    void release_instance_lock();

    AppConfig config_;
    std::string config_path_;
    std::unique_ptr<FaceEngine> engine_;
    std::vector<cv::Mat> enrolled_embeddings_;
    X11Monitor x11_monitor_;
    std::unique_ptr<DBusListener> dbus_listener_;

    std::atomic<bool> running_{true};
    bool config_loaded_ = false;
    int lock_fd_ = -1;
    bool is_locked_ = false;
    int failed_attempts_ = 0;
    int total_failed_attempts_ = 0;
    bool lock_cycle_exhausted_ = false;
    bool display_was_active_ = true;
    bool lid_was_closed_ = false;
    long last_idle_ms_ = 0;
};

using XFCEFaceUnlockDaemon = LinuxFaceUnlockDaemon;

#endif // DAEMON_HPP
