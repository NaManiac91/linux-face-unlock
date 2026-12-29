/**
 * @file gui_window.hpp
 * @brief Main GTK3 window controller for Linux Face Unlock GUI.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#ifndef GUI_WINDOW_HPP
#define GUI_WINDOW_HPP

#include "config.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include <gtk/gtk.h>

class GuiWindow {
public:
    explicit GuiWindow(const std::string& custom_config_path = "");
    ~GuiWindow();

    GuiWindow(const GuiWindow&) = delete;
    GuiWindow& operator=(const GuiWindow&) = delete;

    void show();

private:
    // UI setup helpers
    void apply_css();
    GtkWidget* build_status_tab();
    GtkWidget* build_enrollment_tab();
    GtkWidget* build_settings_tab();

    // Status & service helpers
    void refresh_system_info();
    void refresh_service_status();
    void refresh_logs();
    bool run_service_action(
        const std::string& action,
        bool quiet_success = false,
        const std::string& custom_success_msg = ""
    );
    void set_service_controls_sensitive(bool sensitive);
    void update_service_badge(const std::string& state_text);

    // Enrollment & live test helpers
    void update_enrollment_status_ui();
    void toggle_enrollment();
    void confirm_delete_embeddings();
    void toggle_live_test();
    void stop_camera_worker_sync();
    void set_camera_buttons_state();

    // Settings helpers
    void populate_camera_devices(const std::string& preferred_device = "");
    void load_settings_into_ui();
    void on_save_and_apply_clicked();
    void on_reset_defaults_clicked();

    // Notifications & async confirmation dialogs
    void show_info_bar(GtkMessageType type, const std::string& message);
    void show_confirm_dialog(
        const std::string& message,
        const char* cancel_label,
        const char* accept_label,
        std::function<void()> on_accept,
        std::function<void()> on_cancel = nullptr
    );

    // GTK signal callbacks
    static void on_window_destroy(GtkWidget* widget, gpointer user_data);
    static void on_info_bar_response(GtkInfoBar* info_bar, gint response_id, gpointer user_data);
    static void on_autostart_toggled(GObject* obj, GParamSpec* pspec, gpointer user_data);

    AppConfig config_;
    std::string custom_config_path_;

    std::shared_ptr<std::atomic<bool>> ui_alive_;
    GCancellable* cancellable_ = nullptr;

    std::thread worker_thread_;
    std::atomic<bool> worker_stop_requested_{false};
    std::atomic<bool> worker_running_{false};
    enum class WorkerMode { None, Enroll, LiveTest } active_worker_mode_ = WorkerMode::None;

    bool updating_autostart_ui_ = false;
    bool service_action_in_flight_ = false;
    bool settings_reset_pending_ = false;
    bool has_enrolled_embeddings_ = false;
    size_t enrolled_count_ = 0;

    // Top-level widgets
    GtkWidget* window_ = nullptr;
    GtkWidget* info_bar_ = nullptr;
    GtkWidget* info_bar_label_ = nullptr;
    GtkWidget* notebook_ = nullptr;

    // Tab 1: Status & Service
    GtkWidget* info_de_label_ = nullptr;
    GtkWidget* info_cam_label_ = nullptr;
    GtkWidget* info_det_model_label_ = nullptr;
    GtkWidget* info_rec_model_label_ = nullptr;
    GtkWidget* info_emb_label_ = nullptr;
    GtkWidget* service_badge_label_ = nullptr;
    GtkWidget* start_btn_ = nullptr;
    GtkWidget* stop_btn_ = nullptr;
    GtkWidget* restart_btn_ = nullptr;
    GtkWidget* autostart_switch_ = nullptr;
    GtkWidget* logs_expander_ = nullptr;
    GtkWidget* logs_text_view_ = nullptr;
    GtkWidget* refresh_logs_btn_ = nullptr;

    // Tab 2: Enrollment & Live Test
    GtkWidget* enroll_summary_label_ = nullptr;
    GtkWidget* enroll_btn_ = nullptr;
    GtkWidget* delete_emb_btn_ = nullptr;
    GtkWidget* enroll_instruction_label_ = nullptr;
    GtkWidget* enroll_progress_bar_ = nullptr;
    GtkWidget* enroll_feedback_label_ = nullptr;

    GtkWidget* test_btn_ = nullptr;
    GtkWidget* test_face_label_ = nullptr;
    GtkWidget* test_similarity_label_ = nullptr;
    GtkWidget* test_similarity_bar_ = nullptr;
    GtkWidget* test_brightness_label_ = nullptr;
    GtkWidget* test_sharpness_label_ = nullptr;
    GtkWidget* test_status_label_ = nullptr;

    // Tab 3: Settings
    GtkWidget* settings_cam_combo_ = nullptr;
    GtkWidget* settings_cam_rescan_btn_ = nullptr;
    GtkWidget* settings_cam_timeout_spin_ = nullptr;
    GtkWidget* settings_de_combo_ = nullptr;
    GtkWidget* settings_sim_scale_ = nullptr;
    GtkWidget* settings_sim_spin_ = nullptr;
    GtkWidget* settings_matches_spin_ = nullptr;
    GtkWidget* settings_brightness_spin_ = nullptr;
    GtkWidget* settings_sharpness_spin_ = nullptr;
    GtkWidget* settings_lid_switch_ = nullptr;
    GtkWidget* settings_dpms_switch_ = nullptr;
    GtkWidget* settings_activity_switch_ = nullptr;
    GtkWidget* settings_max_attempts_spin_ = nullptr;
    GtkWidget* settings_retry_spin_ = nullptr;
    GtkWidget* settings_standby_spin_ = nullptr;
    GtkWidget* settings_reset_btn_ = nullptr;
    GtkWidget* settings_save_btn_ = nullptr;
};

#endif // GUI_WINDOW_HPP
