/**
 * @file gui_window.cpp
 * @brief Implementation of the native GTK3 companion GUI for Linux Face Unlock.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#include "gui_window.hpp"
#include "gui_process.hpp"
#include "camera_utils.hpp"
#include "face_engine.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <utility>
#include <opencv2/imgproc.hpp>

namespace fs = std::filesystem;

namespace {

constexpr const char* SERVICE_NAME = "linux-face-unlock.service";

template <typename Fn>
void post_to_ui(const std::shared_ptr<std::atomic<bool>>& ui_alive, Fn&& fn) {
    struct IdlePayload {
        std::shared_ptr<std::atomic<bool>> alive;
        std::decay_t<Fn> func;
    };
    auto* payload = new IdlePayload{ui_alive, std::forward<Fn>(fn)};
    g_idle_add([](gpointer data) -> gboolean {
        auto* p = static_cast<IdlePayload*>(data);
        if (p->alive && p->alive->load()) {
            p->func();
        }
        delete p;
        return G_SOURCE_REMOVE;
    }, payload);
}

std::string trim_whitespace(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\n' || s[start] == '\r')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\n' || s[end - 1] == '\r')) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string format_double(double val, int precision = 2) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(precision) << val;
    return oss.str();
}

std::string to_valid_utf8(const std::string& input) {
    if (input.empty()) {
        return {};
    }
    gchar* valid = g_utf8_make_valid(input.data(), static_cast<gssize>(input.size()));
    std::string out = valid ? valid : "";
    g_free(valid);
    return out;
}

GtkWidget* make_key_label(const char* text) {
    GtkWidget* lbl = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
    gtk_widget_set_valign(lbl, GTK_ALIGN_CENTER);
    return lbl;
}

GtkWidget* make_val_label(const char* text) {
    GtkWidget* lbl = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
    gtk_label_set_line_wrap(GTK_LABEL(lbl), TRUE);
    gtk_label_set_selectable(GTK_LABEL(lbl), TRUE);
    gtk_widget_set_hexpand(lbl, TRUE);
    return lbl;
}

void set_label_bold(GtkWidget* label, const std::string& text) {
    gchar* escaped = g_markup_escape_text(text.c_str(), -1);
    std::string markup = std::string("<b>") + escaped + "</b>";
    gtk_label_set_markup(GTK_LABEL(label), markup.c_str());
    g_free(escaped);
}

std::string pose_instruction_for_step(int step_index, int total_samples) {
    static constexpr const char* kPoses[] = {
        "Look straight at the camera",
        "Turn your head slightly LEFT",
        "Turn your head slightly RIGHT",
        "Tilt your head slightly UP",
        "Tilt your head slightly DOWN"
    };
    return "Step " + std::to_string(step_index + 1) + "/" + std::to_string(total_samples) +
           ": " + kPoses[step_index % 5];
}

} // namespace

GuiWindow::GuiWindow(const std::string& custom_config_path)
    : custom_config_path_(custom_config_path),
      ui_alive_(std::make_shared<std::atomic<bool>>(true)),
      cancellable_(g_cancellable_new()) {
    bool config_loaded_ok = config_.load(custom_config_path_);
    apply_css();

    window_ = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(window_), "Linux Face Unlock");
    gtk_window_set_default_size(GTK_WINDOW(window_), 760, 640);
    gtk_window_set_icon_name(GTK_WINDOW(window_), "camera-web");

    g_signal_connect(window_, "destroy", G_CALLBACK(on_window_destroy), this);

    GtkWidget* root_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(window_), root_box);

    // Non-intrusive notification bar
    info_bar_ = gtk_info_bar_new();
    gtk_info_bar_add_button(GTK_INFO_BAR(info_bar_), "Dismiss", GTK_RESPONSE_CLOSE);
    gtk_widget_set_no_show_all(info_bar_, TRUE);
    info_bar_label_ = gtk_label_new("");
    gtk_label_set_line_wrap(GTK_LABEL(info_bar_label_), TRUE);
    gtk_label_set_xalign(GTK_LABEL(info_bar_label_), 0.0f);
    GtkWidget* info_content = gtk_info_bar_get_content_area(GTK_INFO_BAR(info_bar_));
    gtk_container_add(GTK_CONTAINER(info_content), info_bar_label_);
    g_signal_connect(info_bar_, "response", G_CALLBACK(on_info_bar_response), this);
    gtk_box_pack_start(GTK_BOX(root_box), info_bar_, FALSE, FALSE, 0);

    // Main tabbed notebook
    notebook_ = gtk_notebook_new();
    gtk_widget_set_margin_start(notebook_, 10);
    gtk_widget_set_margin_end(notebook_, 10);
    gtk_widget_set_margin_top(notebook_, 10);
    gtk_widget_set_margin_bottom(notebook_, 10);
    gtk_box_pack_start(GTK_BOX(root_box), notebook_, TRUE, TRUE, 0);

    gtk_notebook_append_page(GTK_NOTEBOOK(notebook_), build_status_tab(), gtk_label_new("Status & Service"));
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook_), build_enrollment_tab(), gtk_label_new("Face Enrollment & Test"));
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook_), build_settings_tab(), gtk_label_new("Settings"));

    // Populate initial state
    refresh_system_info();
    update_enrollment_status_ui();
    load_settings_into_ui();
    refresh_service_status();
    refresh_logs();
    if (!config_loaded_ok) {
        show_info_bar(
            GTK_MESSAGE_WARNING,
            "Failed to load configuration file; using built-in default values."
        );
    }
}

GuiWindow::~GuiWindow() {
    ui_alive_->store(false);
    if (cancellable_) {
        g_cancellable_cancel(cancellable_);
    }
    stop_camera_worker_sync();
    if (cancellable_) {
        g_object_unref(cancellable_);
        cancellable_ = nullptr;
    }
}

void GuiWindow::show() {
    gtk_widget_show_all(window_);
}

void GuiWindow::apply_css() {
    static constexpr const char* kCss =
        ".status-pill { padding: 3px 10px; border-radius: 999px; font-weight: bold; }\n"
        ".status-active { background-color: #2e7d32; color: #ffffff; }\n"
        ".status-inactive { background-color: #616161; color: #ffffff; }\n"
        ".status-failed { background-color: #c62828; color: #ffffff; }\n"
        ".status-warn { background-color: #ef6c00; color: #ffffff; }\n"
        ".pose-title { font-size: 1.12em; font-weight: bold; }\n"
        ".monospace-log { font-family: monospace; font-size: 0.9em; }\n";

    GtkCssProvider* provider = gtk_css_provider_new();
    gtk_css_provider_load_from_data(provider, kCss, -1, nullptr);
    GdkScreen* screen = gdk_screen_get_default();
    if (screen) {
        gtk_style_context_add_provider_for_screen(
            screen,
            GTK_STYLE_PROVIDER(provider),
            GTK_STYLE_PROVIDER_PRIORITY_APPLICATION
        );
    }
    g_object_unref(provider);
}

GtkWidget* GuiWindow::build_status_tab() {
    GtkWidget* page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_start(page, 12);
    gtk_widget_set_margin_end(page, 12);
    gtk_widget_set_margin_top(page, 12);
    gtk_widget_set_margin_bottom(page, 12);

    // 1. System Info Card
    GtkWidget* info_frame = gtk_frame_new("System Information");
    GtkWidget* info_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_margin_start(info_box, 12);
    gtk_widget_set_margin_end(info_box, 12);
    gtk_widget_set_margin_top(info_box, 10);
    gtk_widget_set_margin_bottom(info_box, 10);
    gtk_container_add(GTK_CONTAINER(info_frame), info_box);

    GtkWidget* grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 16);
    gtk_box_pack_start(GTK_BOX(info_box), grid, FALSE, FALSE, 0);

    info_de_label_ = make_val_label("-");
    info_cam_label_ = make_val_label("-");
    info_det_model_label_ = make_val_label("-");
    info_rec_model_label_ = make_val_label("-");
    info_emb_label_ = make_val_label("-");

    gtk_grid_attach(GTK_GRID(grid), make_key_label("Desktop Environment:"), 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), info_de_label_, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), make_key_label("Camera Device:"), 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), info_cam_label_, 1, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), make_key_label("Detection Model (YuNet):"), 0, 2, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), info_det_model_label_, 1, 2, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), make_key_label("Recognition Model (SFace):"), 0, 3, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), info_rec_model_label_, 1, 3, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), make_key_label("Face Embeddings:"), 0, 4, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), info_emb_label_, 1, 4, 1, 1);

    GtkWidget* refresh_info_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* refresh_info_btn = gtk_button_new_with_label("Refresh System Info");
    g_signal_connect(refresh_info_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
        auto* self = static_cast<GuiWindow*>(data);
        self->refresh_system_info();
        self->update_enrollment_status_ui();
    }), this);
    gtk_box_pack_end(GTK_BOX(refresh_info_row), refresh_info_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(info_box), refresh_info_row, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(page), info_frame, FALSE, FALSE, 0);

    // 2. Daemon Controls Card
    GtkWidget* svc_frame = gtk_frame_new("Daemon Service Control (systemd --user)");
    GtkWidget* svc_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_start(svc_box, 12);
    gtk_widget_set_margin_end(svc_box, 12);
    gtk_widget_set_margin_top(svc_box, 10);
    gtk_widget_set_margin_bottom(svc_box, 10);
    gtk_container_add(GTK_CONTAINER(svc_frame), svc_box);

    GtkWidget* status_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_box_pack_start(GTK_BOX(status_row), make_key_label("Service Status:"), FALSE, FALSE, 0);
    service_badge_label_ = gtk_label_new("Checking...");
    gtk_style_context_add_class(gtk_widget_get_style_context(service_badge_label_), "status-pill");
    gtk_style_context_add_class(gtk_widget_get_style_context(service_badge_label_), "status-inactive");
    gtk_box_pack_start(GTK_BOX(status_row), service_badge_label_, FALSE, FALSE, 0);

    start_btn_ = gtk_button_new_with_label("Start");
    stop_btn_ = gtk_button_new_with_label("Stop");
    restart_btn_ = gtk_button_new_with_label("Restart");
    GtkWidget* refresh_svc_btn = gtk_button_new_with_label("Refresh");

    g_signal_connect(start_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
        static_cast<GuiWindow*>(data)->run_service_action("start");
    }), this);
    g_signal_connect(stop_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
        static_cast<GuiWindow*>(data)->run_service_action("stop");
    }), this);
    g_signal_connect(restart_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
        static_cast<GuiWindow*>(data)->run_service_action("restart");
    }), this);
    g_signal_connect(refresh_svc_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
        static_cast<GuiWindow*>(data)->refresh_service_status();
    }), this);

    gtk_box_pack_end(GTK_BOX(status_row), refresh_svc_btn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(status_row), restart_btn_, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(status_row), stop_btn_, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(status_row), start_btn_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(svc_box), status_row, FALSE, FALSE, 0);

    GtkWidget* autostart_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget* autostart_lbl = make_key_label("Start automatically on login");
    gtk_widget_set_hexpand(autostart_lbl, TRUE);
    autostart_switch_ = gtk_switch_new();
    g_signal_connect(autostart_switch_, "notify::active", G_CALLBACK(on_autostart_toggled), this);
    gtk_box_pack_start(GTK_BOX(autostart_row), autostart_lbl, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(autostart_row), autostart_switch_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(svc_box), autostart_row, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(page), svc_frame, FALSE, FALSE, 0);

    // 3. Collapsible Quick Logs
    logs_expander_ = gtk_expander_new("Recent Daemon Logs (Last 20 lines)");
    gtk_expander_set_expanded(GTK_EXPANDER(logs_expander_), TRUE);

    GtkWidget* logs_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_margin_top(logs_box, 6);
    gtk_container_add(GTK_CONTAINER(logs_expander_), logs_box);

    GtkWidget* logs_toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* logs_hint = make_key_label("journalctl --user -u linux-face-unlock.service -n 20");
    gtk_widget_set_hexpand(logs_hint, TRUE);
    refresh_logs_btn_ = gtk_button_new_with_label("Refresh Logs");
    g_signal_connect(refresh_logs_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
        static_cast<GuiWindow*>(data)->refresh_logs();
    }), this);
    gtk_box_pack_start(GTK_BOX(logs_toolbar), logs_hint, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(logs_toolbar), refresh_logs_btn_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(logs_box), logs_toolbar, FALSE, FALSE, 0);

    GtkWidget* logs_scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(logs_scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(logs_scroll), GTK_SHADOW_IN);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(logs_scroll), 150);

    logs_text_view_ = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(logs_text_view_), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(logs_text_view_), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(logs_text_view_), GTK_WRAP_WORD_CHAR);
    gtk_style_context_add_class(gtk_widget_get_style_context(logs_text_view_), "monospace-log");
    gtk_container_add(GTK_CONTAINER(logs_scroll), logs_text_view_);
    gtk_box_pack_start(GTK_BOX(logs_box), logs_scroll, TRUE, TRUE, 0);

    gtk_box_pack_start(GTK_BOX(page), logs_expander_, TRUE, TRUE, 0);
    return page;
}

GtkWidget* GuiWindow::build_enrollment_tab() {
    GtkWidget* page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_start(page, 12);
    gtk_widget_set_margin_end(page, 12);
    gtk_widget_set_margin_top(page, 12);
    gtk_widget_set_margin_bottom(page, 12);

    // 1. Face Enrollment Section
    GtkWidget* enroll_frame = gtk_frame_new("Face Enrollment (5-Sample Biometric Capture)");
    GtkWidget* enroll_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_start(enroll_box, 12);
    gtk_widget_set_margin_end(enroll_box, 12);
    gtk_widget_set_margin_top(enroll_box, 10);
    gtk_widget_set_margin_bottom(enroll_box, 10);
    gtk_container_add(GTK_CONTAINER(enroll_frame), enroll_box);

    enroll_summary_label_ = make_val_label("Checking enrollment status...");
    gtk_box_pack_start(GTK_BOX(enroll_box), enroll_summary_label_, FALSE, FALSE, 0);

    GtkWidget* enroll_btn_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    enroll_btn_ = gtk_button_new_with_label("Enroll Face");
    gtk_style_context_add_class(gtk_widget_get_style_context(enroll_btn_), "suggested-action");
    delete_emb_btn_ = gtk_button_new_with_label("Delete Existing Embeddings");
    gtk_style_context_add_class(gtk_widget_get_style_context(delete_emb_btn_), "destructive-action");

    g_signal_connect(enroll_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
        static_cast<GuiWindow*>(data)->toggle_enrollment();
    }), this);
    g_signal_connect(delete_emb_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
        static_cast<GuiWindow*>(data)->confirm_delete_embeddings();
    }), this);

    gtk_box_pack_start(GTK_BOX(enroll_btn_row), enroll_btn_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(enroll_btn_row), delete_emb_btn_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(enroll_box), enroll_btn_row, FALSE, FALSE, 0);

    enroll_instruction_label_ = gtk_label_new("Click 'Enroll Face' and follow the 5 pose prompts.");
    gtk_label_set_xalign(GTK_LABEL(enroll_instruction_label_), 0.0f);
    gtk_label_set_line_wrap(GTK_LABEL(enroll_instruction_label_), TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(enroll_instruction_label_), "pose-title");
    gtk_box_pack_start(GTK_BOX(enroll_box), enroll_instruction_label_, FALSE, FALSE, 0);

    enroll_progress_bar_ = gtk_progress_bar_new();
    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(enroll_progress_bar_), TRUE);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(enroll_progress_bar_), "0 / 5");
    gtk_box_pack_start(GTK_BOX(enroll_box), enroll_progress_bar_, FALSE, FALSE, 0);

    enroll_feedback_label_ = make_val_label("Idle.");
    gtk_box_pack_start(GTK_BOX(enroll_box), enroll_feedback_label_, FALSE, FALSE, 0);

    GtkWidget* security_note = make_val_label(
        "Security note: RGB face matching is for convenience unlock only and does not protect against printed photos, screens, or replay attacks. Keep a strong account password enabled."
    );
    gtk_box_pack_start(GTK_BOX(enroll_box), security_note, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(page), enroll_frame, FALSE, FALSE, 0);

    // 2. Live Recognition Test Section
    GtkWidget* test_frame = gtk_frame_new("Live Recognition Diagnostic Test");
    GtkWidget* test_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_start(test_box, 12);
    gtk_widget_set_margin_end(test_box, 12);
    gtk_widget_set_margin_top(test_box, 10);
    gtk_widget_set_margin_bottom(test_box, 10);
    gtk_container_add(GTK_CONTAINER(test_frame), test_box);

    GtkWidget* test_btn_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    test_btn_ = gtk_button_new_with_label("Live Recognition Test");
    g_signal_connect(test_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
        static_cast<GuiWindow*>(data)->toggle_live_test();
    }), this);
    GtkWidget* test_hint = make_val_label("Streams real-time detection, similarity, brightness, and sharpness without unlocking.");
    gtk_box_pack_start(GTK_BOX(test_btn_row), test_btn_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(test_btn_row), test_hint, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(test_box), test_btn_row, FALSE, FALSE, 0);

    GtkWidget* test_grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(test_grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(test_grid), 16);
    gtk_box_pack_start(GTK_BOX(test_box), test_grid, FALSE, FALSE, 0);

    test_face_label_ = make_val_label("-");
    test_similarity_label_ = make_val_label("-");
    test_similarity_bar_ = gtk_progress_bar_new();
    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(test_similarity_bar_), FALSE);
    gtk_widget_set_hexpand(test_similarity_bar_, TRUE);
    test_brightness_label_ = make_val_label("-");
    test_sharpness_label_ = make_val_label("-");
    test_status_label_ = make_val_label("Stopped.");

    gtk_grid_attach(GTK_GRID(test_grid), make_key_label("Face Detected:"), 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(test_grid), test_face_label_, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(test_grid), make_key_label("Cosine Similarity:"), 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(test_grid), test_similarity_label_, 1, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(test_grid), test_similarity_bar_, 1, 2, 1, 1);
    gtk_grid_attach(GTK_GRID(test_grid), make_key_label("Brightness:"), 0, 3, 1, 1);
    gtk_grid_attach(GTK_GRID(test_grid), test_brightness_label_, 1, 3, 1, 1);
    gtk_grid_attach(GTK_GRID(test_grid), make_key_label("Sharpness (Laplacian Var):"), 0, 4, 1, 1);
    gtk_grid_attach(GTK_GRID(test_grid), test_sharpness_label_, 1, 4, 1, 1);
    gtk_grid_attach(GTK_GRID(test_grid), make_key_label("Diagnostic Status:"), 0, 5, 1, 1);
    gtk_grid_attach(GTK_GRID(test_grid), test_status_label_, 1, 5, 1, 1);

    gtk_box_pack_start(GTK_BOX(page), test_frame, FALSE, FALSE, 0);
    return page;
}

GtkWidget* GuiWindow::build_settings_tab() {
    GtkWidget* outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_margin_start(outer, 12);
    gtk_widget_set_margin_end(outer, 12);
    gtk_widget_set_margin_top(outer, 12);
    gtk_widget_set_margin_bottom(outer, 12);

    GtkWidget* scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_box_pack_start(GTK_BOX(outer), scroll, TRUE, TRUE, 0);

    GtkWidget* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_end(content, 8);
    gtk_container_add(GTK_CONTAINER(scroll), content);

    // 1. Camera Settings
    GtkWidget* cam_frame = gtk_frame_new("Camera");
    GtkWidget* cam_grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(cam_grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(cam_grid), 16);
    gtk_widget_set_margin_start(cam_grid, 12);
    gtk_widget_set_margin_end(cam_grid, 12);
    gtk_widget_set_margin_top(cam_grid, 10);
    gtk_widget_set_margin_bottom(cam_grid, 10);
    gtk_container_add(GTK_CONTAINER(cam_frame), cam_grid);

    GtkWidget* cam_dev_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    settings_cam_combo_ = gtk_combo_box_text_new();
    gtk_widget_set_hexpand(settings_cam_combo_, TRUE);
    settings_cam_rescan_btn_ = gtk_button_new_with_label("Rescan");
    g_signal_connect(settings_cam_rescan_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
        static_cast<GuiWindow*>(data)->populate_camera_devices();
    }), this);
    gtk_box_pack_start(GTK_BOX(cam_dev_row), settings_cam_combo_, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(cam_dev_row), settings_cam_rescan_btn_, FALSE, FALSE, 0);

    settings_cam_timeout_spin_ = gtk_spin_button_new_with_range(0.5, 60.0, 0.5);
    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(settings_cam_timeout_spin_), 1);

    gtk_grid_attach(GTK_GRID(cam_grid), make_key_label("Video Device:"), 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(cam_grid), cam_dev_row, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(cam_grid), make_key_label("Capture Timeout (seconds):"), 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(cam_grid), settings_cam_timeout_spin_, 1, 1, 1, 1);
    gtk_box_pack_start(GTK_BOX(content), cam_frame, FALSE, FALSE, 0);

    // 2. Desktop Environment Settings
    GtkWidget* de_frame = gtk_frame_new("Desktop Environment");
    GtkWidget* de_grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(de_grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(de_grid), 16);
    gtk_widget_set_margin_start(de_grid, 12);
    gtk_widget_set_margin_end(de_grid, 12);
    gtk_widget_set_margin_top(de_grid, 10);
    gtk_widget_set_margin_bottom(de_grid, 10);
    gtk_container_add(GTK_CONTAINER(de_frame), de_grid);

    settings_de_combo_ = gtk_combo_box_text_new();
    gtk_widget_set_hexpand(settings_de_combo_, TRUE);
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(settings_de_combo_), "auto", "auto (Auto-detect session)");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(settings_de_combo_), "xfce", "xfce (xfce4-screensaver)");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(settings_de_combo_), "cinnamon", "cinnamon (cinnamon-screensaver)");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(settings_de_combo_), "mate", "mate (mate-screensaver)");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(settings_de_combo_), "generic", "generic (freedesktop / KDE / GNOME)");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(settings_de_combo_), "custom", "custom (Manual config.json commands)");

    gtk_grid_attach(GTK_GRID(de_grid), make_key_label("Desktop Environment:"), 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(de_grid), settings_de_combo_, 1, 0, 1, 1);
    gtk_box_pack_start(GTK_BOX(content), de_frame, FALSE, FALSE, 0);

    // 3. Biometrics Settings
    GtkWidget* bio_frame = gtk_frame_new("Biometrics");
    GtkWidget* bio_grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(bio_grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(bio_grid), 16);
    gtk_widget_set_margin_start(bio_grid, 12);
    gtk_widget_set_margin_end(bio_grid, 12);
    gtk_widget_set_margin_top(bio_grid, 10);
    gtk_widget_set_margin_bottom(bio_grid, 10);
    gtk_container_add(GTK_CONTAINER(bio_frame), bio_grid);

    GtkAdjustment* sim_adj = gtk_adjustment_new(0.42, 0.36, 0.95, 0.01, 0.05, 0.0);
    settings_sim_scale_ = gtk_scale_new(GTK_ORIENTATION_HORIZONTAL, sim_adj);
    gtk_scale_set_draw_value(GTK_SCALE(settings_sim_scale_), FALSE);
    gtk_scale_set_digits(GTK_SCALE(settings_sim_scale_), 2);
    gtk_widget_set_hexpand(settings_sim_scale_, TRUE);
    settings_sim_spin_ = gtk_spin_button_new(sim_adj, 0.01, 2);

    GtkWidget* sim_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(sim_box), settings_sim_scale_, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(sim_box), settings_sim_spin_, FALSE, FALSE, 0);

    settings_matches_spin_ = gtk_spin_button_new_with_range(2.0, 10.0, 1.0);
    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(settings_matches_spin_), 0);

    settings_brightness_spin_ = gtk_spin_button_new_with_range(0.0, 255.0, 1.0);
    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(settings_brightness_spin_), 1);

    settings_sharpness_spin_ = gtk_spin_button_new_with_range(0.0, 2000.0, 1.0);
    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(settings_sharpness_spin_), 1);

    gtk_grid_attach(GTK_GRID(bio_grid), make_key_label("Cosine Similarity Threshold:"), 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(bio_grid), sim_box, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(bio_grid), make_key_label("Consecutive Matches Required:"), 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(bio_grid), settings_matches_spin_, 1, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(bio_grid), make_key_label("Minimum Brightness:"), 0, 2, 1, 1);
    gtk_grid_attach(GTK_GRID(bio_grid), settings_brightness_spin_, 1, 2, 1, 1);
    gtk_grid_attach(GTK_GRID(bio_grid), make_key_label("Minimum Sharpness (Laplacian Var):"), 0, 3, 1, 1);
    gtk_grid_attach(GTK_GRID(bio_grid), settings_sharpness_spin_, 1, 3, 1, 1);
    gtk_box_pack_start(GTK_BOX(content), bio_frame, FALSE, FALSE, 0);

    // 4. Power & Battery Settings
    GtkWidget* pwr_frame = gtk_frame_new("Power & Battery");
    GtkWidget* pwr_grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(pwr_grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(pwr_grid), 16);
    gtk_widget_set_margin_start(pwr_grid, 12);
    gtk_widget_set_margin_end(pwr_grid, 12);
    gtk_widget_set_margin_top(pwr_grid, 10);
    gtk_widget_set_margin_bottom(pwr_grid, 10);
    gtk_container_add(GTK_CONTAINER(pwr_frame), pwr_grid);

    settings_lid_switch_ = gtk_switch_new();
    gtk_widget_set_halign(settings_lid_switch_, GTK_ALIGN_START);
    settings_dpms_switch_ = gtk_switch_new();
    gtk_widget_set_halign(settings_dpms_switch_, GTK_ALIGN_START);
    settings_activity_switch_ = gtk_switch_new();
    gtk_widget_set_halign(settings_activity_switch_, GTK_ALIGN_START);

    settings_max_attempts_spin_ = gtk_spin_button_new_with_range(1.0, 50.0, 1.0);
    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(settings_max_attempts_spin_), 0);
    gtk_widget_set_hexpand(settings_max_attempts_spin_, TRUE);

    settings_retry_spin_ = gtk_spin_button_new_with_range(0.5, 120.0, 0.5);
    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(settings_retry_spin_), 1);

    settings_standby_spin_ = gtk_spin_button_new_with_range(1.0, 600.0, 1.0);
    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(settings_standby_spin_), 1);

    gtk_grid_attach(GTK_GRID(pwr_grid), make_key_label("Pause when laptop lid is closed:"), 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(pwr_grid), settings_lid_switch_, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(pwr_grid), make_key_label("Pause when display is sleeping:"), 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(pwr_grid), settings_dpms_switch_, 1, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(pwr_grid), make_key_label("Wake immediately on mouse/keyboard activity:"), 0, 2, 1, 1);
    gtk_grid_attach(GTK_GRID(pwr_grid), settings_activity_switch_, 1, 2, 1, 1);
    gtk_grid_attach(GTK_GRID(pwr_grid), make_key_label("Max Consecutive Attempts:"), 0, 3, 1, 1);
    gtk_grid_attach(GTK_GRID(pwr_grid), settings_max_attempts_spin_, 1, 3, 1, 1);
    gtk_grid_attach(GTK_GRID(pwr_grid), make_key_label("Retry Delay (seconds):"), 0, 4, 1, 1);
    gtk_grid_attach(GTK_GRID(pwr_grid), settings_retry_spin_, 1, 4, 1, 1);
    gtk_grid_attach(GTK_GRID(pwr_grid), make_key_label("Standby Delay (seconds):"), 0, 5, 1, 1);
    gtk_grid_attach(GTK_GRID(pwr_grid), settings_standby_spin_, 1, 5, 1, 1);
    gtk_box_pack_start(GTK_BOX(content), pwr_frame, FALSE, FALSE, 0);

    // Pinned bottom button bar
    GtkWidget* action_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    settings_reset_btn_ = gtk_button_new_with_label("Reset to Defaults");
    settings_save_btn_ = gtk_button_new_with_label("Save & Apply");
    gtk_style_context_add_class(gtk_widget_get_style_context(settings_save_btn_), "suggested-action");

    g_signal_connect(settings_reset_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
        static_cast<GuiWindow*>(data)->on_reset_defaults_clicked();
    }), this);
    g_signal_connect(settings_save_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
        static_cast<GuiWindow*>(data)->on_save_and_apply_clicked();
    }), this);

    gtk_box_pack_start(GTK_BOX(action_bar), settings_reset_btn_, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(action_bar), settings_save_btn_, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(outer), action_bar, FALSE, FALSE, 0);

    return outer;
}

void GuiWindow::refresh_system_info() {
    std::string detected_de = AppConfig::detect_desktop_environment();
    std::string cfg_de = config_.configured_desktop_environment();
    gtk_label_set_text(GTK_LABEL(info_de_label_),
                       to_valid_utf8(detected_de + " (configured: " + cfg_de + ")").c_str());

    std::string resolved_cam = resolve_camera_device(config_.camera);
    std::error_code ec;
    bool cam_exists = !resolved_cam.empty() && fs::exists(resolved_cam, ec);
    auto all_cams = list_camera_devices();
    std::string cam_text = resolved_cam + (cam_exists ? " [Available]" : " [Not Found]");
    if (!all_cams.empty()) {
        cam_text += " (" + std::to_string(all_cams.size()) + " device(s) detected)";
    }
    gtk_label_set_text(GTK_LABEL(info_cam_label_), to_valid_utf8(cam_text).c_str());

    std::string det_path = config_.resolve_model_path(config_.biometrics.face_detection_model);
    std::string rec_path = config_.resolve_model_path(config_.biometrics.face_recognition_model);
    bool det_ok = !det_path.empty() && fs::exists(det_path, ec);
    bool rec_ok = !rec_path.empty() && fs::exists(rec_path, ec);
    gtk_label_set_text(GTK_LABEL(info_det_model_label_), det_ok ? "OK" : "Missing (run setup.sh or reinstall package)");
    gtk_widget_set_tooltip_text(info_det_model_label_, to_valid_utf8(det_path).c_str());
    gtk_label_set_text(GTK_LABEL(info_rec_model_label_), rec_ok ? "OK" : "Missing (run setup.sh or reinstall package)");
    gtk_widget_set_tooltip_text(info_rec_model_label_, to_valid_utf8(rec_path).c_str());

    std::string emb_path = config_.resolve_embeddings_path();
    std::vector<cv::Mat> enrolled = FaceEngine::load_embeddings(emb_path);
    has_enrolled_embeddings_ = !enrolled.empty();
    enrolled_count_ = enrolled.size();
    if (has_enrolled_embeddings_) {
        gtk_label_set_text(GTK_LABEL(info_emb_label_),
                           ("Enrolled (" + std::to_string(enrolled_count_) + " samples)").c_str());
    } else {
        gtk_label_set_text(GTK_LABEL(info_emb_label_), "Not Enrolled");
    }
    gtk_widget_set_tooltip_text(info_emb_label_, to_valid_utf8(emb_path).c_str());
}

void GuiWindow::update_service_badge(const std::string& raw_state) {
    std::string state = trim_whitespace(raw_state);
    GtkStyleContext* ctx = gtk_widget_get_style_context(service_badge_label_);
    gtk_style_context_remove_class(ctx, "status-active");
    gtk_style_context_remove_class(ctx, "status-inactive");
    gtk_style_context_remove_class(ctx, "status-failed");
    gtk_style_context_remove_class(ctx, "status-warn");

    if (state == "active") {
        gtk_label_set_text(GTK_LABEL(service_badge_label_), "Active");
        gtk_style_context_add_class(ctx, "status-active");
    } else if (state == "failed") {
        gtk_label_set_text(GTK_LABEL(service_badge_label_), "Failed");
        gtk_style_context_add_class(ctx, "status-failed");
    } else if (state == "activating" || state == "deactivating" || state == "reloading") {
        gtk_label_set_text(GTK_LABEL(service_badge_label_), state.c_str());
        gtk_style_context_add_class(ctx, "status-warn");
    } else if (state == "inactive" || state == "dead") {
        gtk_label_set_text(GTK_LABEL(service_badge_label_), "Inactive");
        gtk_style_context_add_class(ctx, "status-inactive");
    } else {
        gtk_label_set_text(GTK_LABEL(service_badge_label_), state.empty() ? "Inactive" : state.c_str());
        gtk_style_context_add_class(ctx, "status-inactive");
    }
}

void GuiWindow::set_service_controls_sensitive(bool sensitive) {
    gtk_widget_set_sensitive(start_btn_, sensitive);
    gtk_widget_set_sensitive(stop_btn_, sensitive);
    gtk_widget_set_sensitive(restart_btn_, sensitive);
    gtk_widget_set_sensitive(autostart_switch_, sensitive);
}

void GuiWindow::refresh_service_status() {
    run_command_async(
        {"systemctl", "--user", "is-active", SERVICE_NAME},
        cancellable_,
        ui_alive_,
        [this](const AsyncCommandResult& res) {
            if (!res.launched) {
                update_service_badge("Unavailable");
                return;
            }
            std::string state = trim_whitespace(res.stdout_text);
            if (state.empty()) {
                state = trim_whitespace(res.stderr_text);
            }
            update_service_badge(state.empty() ? "Inactive" : state);
        }
    );

    run_command_async(
        {"systemctl", "--user", "is-enabled", SERVICE_NAME},
        cancellable_,
        ui_alive_,
        [this](const AsyncCommandResult& res) {
            std::string enabled_str = trim_whitespace(res.stdout_text);
            bool is_enabled = (res.exited && res.exit_code == 0 &&
                               (enabled_str == "enabled" || enabled_str == "enabled-runtime"));
            updating_autostart_ui_ = true;
            gtk_switch_set_active(GTK_SWITCH(autostart_switch_), is_enabled ? TRUE : FALSE);
            updating_autostart_ui_ = false;
        }
    );
}

bool GuiWindow::run_service_action(
    const std::string& action,
    bool quiet_success,
    const std::string& custom_success_msg
) {
    if (action != "start" && action != "stop" && action != "restart" &&
        action != "enable" && action != "disable") {
        show_info_bar(GTK_MESSAGE_ERROR, "Unsupported service action: " + action);
        return false;
    }

    if (service_action_in_flight_) {
        return false;
    }
    service_action_in_flight_ = true;
    set_service_controls_sensitive(false);

    run_command_async(
        {"systemctl", "--user", action, SERVICE_NAME},
        cancellable_,
        ui_alive_,
        [this, action, quiet_success, custom_success_msg](const AsyncCommandResult& res) {
            service_action_in_flight_ = false;
            set_service_controls_sensitive(true);

            if (!res.launched || !res.exited || res.exit_code != 0) {
                std::string msg = "systemctl --user " + action + " failed";
                std::string detail = trim_whitespace(res.stderr_text);
                if (detail.empty()) detail = trim_whitespace(res.error_message);
                if (!detail.empty()) msg += ": " + detail;
                show_info_bar(GTK_MESSAGE_ERROR, msg);
            } else if (!quiet_success) {
                std::string ok_msg = custom_success_msg.empty()
                    ? ("Service action '" + action + "' completed successfully.")
                    : custom_success_msg;
                show_info_bar(GTK_MESSAGE_INFO, ok_msg);
            }

            refresh_service_status();
            refresh_logs();
        }
    );
    return true;
}

void GuiWindow::refresh_logs() {
    gtk_widget_set_sensitive(refresh_logs_btn_, FALSE);

    run_command_async(
        {"journalctl", "--user", "-u", SERVICE_NAME, "-n", "20", "--no-pager"},
        cancellable_,
        ui_alive_,
        [this](const AsyncCommandResult& res) {
            gtk_widget_set_sensitive(refresh_logs_btn_, TRUE);

            std::string text;
            if (!res.launched) {
                text = "Unable to run journalctl: " + res.error_message;
            } else if (!trim_whitespace(res.stdout_text).empty()) {
                text = res.stdout_text;
            } else if (!trim_whitespace(res.stderr_text).empty()) {
                text = res.stderr_text;
            } else {
                text = "(No log entries found for linux-face-unlock.service)";
            }

            GtkTextBuffer* buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(logs_text_view_));
            gtk_text_buffer_set_text(buf, text.c_str(), -1);
        }
    );
}

void GuiWindow::update_enrollment_status_ui() {
    std::string emb_path = config_.resolve_embeddings_path();
    std::vector<cv::Mat> enrolled = FaceEngine::load_embeddings(emb_path);
    has_enrolled_embeddings_ = !enrolled.empty();
    enrolled_count_ = enrolled.size();

    std::string safe_path = to_valid_utf8(emb_path);
    if (has_enrolled_embeddings_) {
        gtk_label_set_text(
            GTK_LABEL(enroll_summary_label_),
            ("Enrolled: " + std::to_string(enrolled_count_) + " face template(s) at " + safe_path).c_str()
        );
    } else {
        gtk_label_set_text(GTK_LABEL(enroll_summary_label_),
                           ("Not enrolled yet. Target path: " + safe_path).c_str());
    }
    set_camera_buttons_state();
}

void GuiWindow::set_camera_buttons_state() {
    bool running = worker_running_.load();
    if (!running) {
        gtk_button_set_label(GTK_BUTTON(enroll_btn_), has_enrolled_embeddings_ ? "Re-enroll Face" : "Enroll Face");
        gtk_widget_set_sensitive(enroll_btn_, TRUE);
        gtk_widget_set_sensitive(delete_emb_btn_, has_enrolled_embeddings_ ? TRUE : FALSE);
        gtk_button_set_label(GTK_BUTTON(test_btn_), "Live Recognition Test");
        gtk_widget_set_sensitive(test_btn_, TRUE);
    } else if (active_worker_mode_ == WorkerMode::Enroll) {
        gtk_button_set_label(GTK_BUTTON(enroll_btn_), "Cancel Enrollment");
        gtk_widget_set_sensitive(enroll_btn_, TRUE);
        gtk_widget_set_sensitive(delete_emb_btn_, FALSE);
        gtk_widget_set_sensitive(test_btn_, FALSE);
    } else if (active_worker_mode_ == WorkerMode::LiveTest) {
        gtk_widget_set_sensitive(enroll_btn_, FALSE);
        gtk_widget_set_sensitive(delete_emb_btn_, FALSE);
        gtk_button_set_label(GTK_BUTTON(test_btn_), "Stop Live Test");
        gtk_widget_set_sensitive(test_btn_, TRUE);
    }
}

void GuiWindow::stop_camera_worker_sync() {
    worker_stop_requested_.store(true);
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
    worker_running_.store(false);
    active_worker_mode_ = WorkerMode::None;
}

void GuiWindow::toggle_enrollment() {
    if (worker_running_.load()) {
        if (active_worker_mode_ == WorkerMode::Enroll) {
            worker_stop_requested_.store(true);
            gtk_widget_set_sensitive(enroll_btn_, FALSE);
            gtk_label_set_text(GTK_LABEL(enroll_feedback_label_), "Cancelling enrollment and releasing camera...");
        }
        return;
    }

    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }

    AppConfig cfg = config_;
    int target_samples = cfg.biometrics.samples_to_enroll;
    if (target_samples < 3) target_samples = 5;

    worker_stop_requested_.store(false);
    worker_running_.store(true);
    active_worker_mode_ = WorkerMode::Enroll;
    set_camera_buttons_state();

    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(enroll_progress_bar_), 0.0);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(enroll_progress_bar_), ("0 / " + std::to_string(target_samples)).c_str());
    set_label_bold(enroll_instruction_label_, pose_instruction_for_step(0, target_samples));
    gtk_label_set_text(GTK_LABEL(enroll_feedback_label_), "Initializing FaceEngine and opening camera...");

    auto alive = ui_alive_;
    worker_thread_ = std::thread([this, cfg, target_samples, alive]() {
        bool success = false;
        std::string final_message;

        std::string det_path = cfg.resolve_model_path(cfg.biometrics.face_detection_model);
        std::string rec_path = cfg.resolve_model_path(cfg.biometrics.face_recognition_model);
        std::string emb_path = cfg.resolve_embeddings_path();

        std::unique_ptr<FaceEngine> engine;
        std::unique_ptr<cv::VideoCapture> cap;

        try {
            engine = std::make_unique<FaceEngine>(
                det_path,
                rec_path,
                cfg.camera.width,
                cfg.camera.height,
                cfg.biometrics.detection_threshold
            );

            if (!worker_stop_requested_.load()) {
                cap = open_camera_with_fallback(cfg.camera);
            }

            std::vector<cv::Mat> captured_embeddings;
            cv::Mat frame;
            int consecutive_empty_frames = 0;
            constexpr double ENROLL_TIMEOUT_SECONDS = 60.0;
            const auto enroll_start = std::chrono::steady_clock::now();
            bool timed_out = false;

            while (cap && !worker_stop_requested_.load() &&
                   static_cast<int>(captured_embeddings.size()) < target_samples) {
                double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - enroll_start).count();
                if (elapsed >= ENROLL_TIMEOUT_SECONDS) {
                    timed_out = true;
                    break;
                }
                if (!cap->read(frame) || frame.empty()) {
                    ++consecutive_empty_frames;
                    if (consecutive_empty_frames > 100) {
                        throw std::runtime_error("Camera stopped providing frames.");
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    continue;
                }
                consecutive_empty_frames = 0;

                AmbientQuality q = check_ambient_quality(
                    frame,
                    cfg.biometrics.min_brightness,
                    cfg.biometrics.min_sharpness_laplacian_var
                );

                if (!q.is_valid) {
                    std::string fb = q.reason + " (B: " + format_double(q.brightness, 1) +
                                     ", S: " + format_double(q.sharpness, 1) + ")";
                    post_to_ui(alive, [this, fb]() {
                        gtk_label_set_text(GTK_LABEL(enroll_feedback_label_), fb.c_str());
                    });
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    continue;
                }

                cv::Mat faces = engine->detect_faces(frame);
                if (faces.empty()) {
                    post_to_ui(alive, [this]() {
                        gtk_label_set_text(GTK_LABEL(enroll_feedback_label_), "No face detected — look at the camera.");
                    });
                    std::this_thread::sleep_for(std::chrono::milliseconds(80));
                    continue;
                }

                if (faces.rows > 1) {
                    post_to_ui(alive, [this]() {
                        gtk_label_set_text(GTK_LABEL(enroll_feedback_label_),
                                           "Multiple faces detected — ensure only you are in frame.");
                    });
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    continue;
                }

                if (!FaceEngine::is_face_size_valid(faces.row(0), frame.cols, frame.rows)) {
                    post_to_ui(alive, [this]() {
                        gtk_label_set_text(GTK_LABEL(enroll_feedback_label_),
                                           "Face too small — move closer to the camera.");
                    });
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    continue;
                }

                cv::Mat emb = engine->extract_embedding(frame, faces.row(0));
                if (!emb.empty()) {
                    if (!captured_embeddings.empty()) {
                        double coherence = engine->compare_embedding(emb, captured_embeddings[0]);
                        if (coherence < 0.30) {
                            post_to_ui(alive, [this]() {
                                gtk_label_set_text(GTK_LABEL(enroll_feedback_label_),
                                                   "Sample rejected (inconsistent with first pose) — keep your face centered.");
                            });
                            std::this_thread::sleep_for(std::chrono::milliseconds(150));
                            continue;
                        }
                    }
                    captured_embeddings.push_back(emb);
                    int count = static_cast<int>(captured_embeddings.size());
                    double frac = static_cast<double>(count) / static_cast<double>(target_samples);

                    post_to_ui(alive, [this, count, target_samples, frac, q]() {
                        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(enroll_progress_bar_), frac);
                        gtk_progress_bar_set_text(GTK_PROGRESS_BAR(enroll_progress_bar_),
                                                  (std::to_string(count) + " / " + std::to_string(target_samples)).c_str());
                        if (count < target_samples) {
                            set_label_bold(enroll_instruction_label_, pose_instruction_for_step(count, target_samples));
                            std::string fb = "Sample #" + std::to_string(count) + " captured (B: " +
                                             format_double(q.brightness, 0) + ", S: " +
                                             format_double(q.sharpness, 0) + "). Prepare next pose...";
                            gtk_label_set_text(GTK_LABEL(enroll_feedback_label_), fb.c_str());
                        } else {
                            set_label_bold(enroll_instruction_label_, "Saving biometric templates...");
                        }
                    });

                    // Brief pause between poses so user can adjust head angle while staying responsive to cancel
                    if (count < target_samples) {
                        for (int i = 0; i < 18 && !worker_stop_requested_.load(); ++i) {
                            std::this_thread::sleep_for(std::chrono::milliseconds(50));
                        }
                    }
                } else {
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                }
            }

            if (cap) {
                cap->release();
                cap.reset();
            }

            if (worker_stop_requested_.load()) {
                final_message = "Enrollment cancelled. Camera released.";
            } else if (timed_out) {
                final_message = "Enrollment timed out after 60 seconds. Camera released.";
            } else if (static_cast<int>(captured_embeddings.size()) == target_samples) {
                if (FaceEngine::save_embeddings(emb_path, captured_embeddings)) {
                    success = true;
                    final_message = "Enrolled " + std::to_string(target_samples) +
                                    " samples securely (chmod 0600) to " + emb_path;
                } else {
                    final_message = "Failed to save embeddings to " + emb_path;
                }
            }
        } catch (const std::exception& e) {
            if (cap) {
                cap->release();
                cap.reset();
            }
            final_message = std::string("Enrollment error: ") + e.what();
        }

        post_to_ui(alive, [this, success, final_message, target_samples]() {
            worker_running_.store(false);
            active_worker_mode_ = WorkerMode::None;
            set_camera_buttons_state();

            if (success) {
                set_label_bold(enroll_instruction_label_, "Enrollment Complete!");
                gtk_label_set_text(GTK_LABEL(enroll_feedback_label_), to_valid_utf8(final_message).c_str());
                refresh_system_info();
                update_enrollment_status_ui();
                show_info_bar(GTK_MESSAGE_INFO, to_valid_utf8(final_message));

                // If daemon is active, restart so it loads the updated embeddings
                run_command_async(
                    {"systemctl", "--user", "is-active", SERVICE_NAME},
                    cancellable_,
                    ui_alive_,
                    [this, final_message](const AsyncCommandResult& res) {
                        if (res.exited && res.exit_code == 0 && trim_whitespace(res.stdout_text) == "active") {
                            if (!run_service_action("restart", false,
                                                    "Enrollment saved and active background service restarted.")) {
                                show_info_bar(GTK_MESSAGE_WARNING,
                                              to_valid_utf8(final_message) +
                                              " (Service busy; restart manually from Status tab.)");
                            }
                        }
                    }
                );
            } else {
                set_label_bold(enroll_instruction_label_, "Click 'Enroll Face' and follow the 5 pose prompts.");
                gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(enroll_progress_bar_), 0.0);
                gtk_progress_bar_set_text(GTK_PROGRESS_BAR(enroll_progress_bar_),
                                          ("0 / " + std::to_string(target_samples)).c_str());
                gtk_label_set_text(GTK_LABEL(enroll_feedback_label_), to_valid_utf8(final_message).c_str());
                if (!worker_stop_requested_.load()) {
                    show_info_bar(GTK_MESSAGE_ERROR, to_valid_utf8(final_message));
                }
            }
        });
    });
}

void GuiWindow::confirm_delete_embeddings() {
    if (worker_running_.load()) {
        return;
    }

    std::string emb_path = config_.resolve_embeddings_path();
    std::string safe_path = to_valid_utf8(emb_path);
    std::string prompt = "Delete stored facial embeddings?\n\nFile: " + safe_path +
                         "\n\nFace unlock will stop working until you re-enroll.";

    show_confirm_dialog(prompt, "Cancel", "Delete", [this, emb_path, safe_path]() {
        if (worker_running_.load()) {
            return;
        }
        if (!FaceEngine::delete_embeddings(emb_path)) {
            show_info_bar(GTK_MESSAGE_ERROR, "Failed to delete embeddings file at " + safe_path);
            return;
        }

        refresh_system_info();
        update_enrollment_status_ui();
        gtk_label_set_text(GTK_LABEL(enroll_feedback_label_), "Existing embeddings deleted.");
        show_info_bar(GTK_MESSAGE_INFO, "Deleted facial embeddings at " + safe_path);

        // Stop active daemon so stale in-memory templates cannot continue unlocking
        run_command_async(
            {"systemctl", "--user", "is-active", SERVICE_NAME},
            cancellable_,
            ui_alive_,
            [this](const AsyncCommandResult& res) {
                if (res.exited && res.exit_code == 0 && trim_whitespace(res.stdout_text) == "active") {
                    if (!run_service_action("stop", false,
                                            "Deleted facial embeddings and stopped active background service.")) {
                        show_info_bar(GTK_MESSAGE_WARNING,
                                      "Embeddings deleted, but service is busy — stop linux-face-unlock.service manually.");
                    }
                }
            }
        );
    });
}

void GuiWindow::toggle_live_test() {
    if (worker_running_.load()) {
        if (active_worker_mode_ == WorkerMode::LiveTest) {
            worker_stop_requested_.store(true);
            gtk_widget_set_sensitive(test_btn_, FALSE);
            gtk_label_set_text(GTK_LABEL(test_status_label_), "Stopping live test and releasing camera...");
        }
        return;
    }

    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }

    AppConfig cfg = config_;

    worker_stop_requested_.store(false);
    worker_running_.store(true);
    active_worker_mode_ = WorkerMode::LiveTest;
    set_camera_buttons_state();

    gtk_label_set_text(GTK_LABEL(test_face_label_), "-");
    gtk_label_set_text(GTK_LABEL(test_similarity_label_), "-");
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(test_similarity_bar_), 0.0);
    gtk_label_set_text(GTK_LABEL(test_brightness_label_), "-");
    gtk_label_set_text(GTK_LABEL(test_sharpness_label_), "-");
    gtk_label_set_text(GTK_LABEL(test_status_label_), "Opening camera and loading models...");

    auto alive = ui_alive_;
    worker_thread_ = std::thread([this, cfg, alive]() {
        std::string stop_reason = "Live test stopped.";
        bool had_error = false;

        std::string det_path = cfg.resolve_model_path(cfg.biometrics.face_detection_model);
        std::string rec_path = cfg.resolve_model_path(cfg.biometrics.face_recognition_model);
        std::string emb_path = cfg.resolve_embeddings_path();

        std::unique_ptr<FaceEngine> engine;
        std::unique_ptr<cv::VideoCapture> cap;

        try {
            engine = std::make_unique<FaceEngine>(
                det_path,
                rec_path,
                cfg.camera.width,
                cfg.camera.height,
                cfg.biometrics.detection_threshold
            );

            std::vector<cv::Mat> enrolled = FaceEngine::load_embeddings(emb_path);
            if (!worker_stop_requested_.load()) {
                cap = open_camera_with_fallback(cfg.camera);
            }

            cv::Mat frame;
            int consecutive_empty_frames = 0;

            while (cap && !worker_stop_requested_.load()) {
                if (!cap->read(frame) || frame.empty()) {
                    ++consecutive_empty_frames;
                    if (consecutive_empty_frames > 100) {
                        throw std::runtime_error("Camera stopped providing frames.");
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(30));
                    continue;
                }
                consecutive_empty_frames = 0;

                AmbientQuality q = check_ambient_quality(
                    frame,
                    cfg.biometrics.min_brightness,
                    cfg.biometrics.min_sharpness_laplacian_var
                );

                // Compute sharpness even when brightness fails so diagnostics remain informative
                float displayed_sharpness = q.sharpness;
                if (!q.is_valid && q.brightness < cfg.biometrics.min_brightness) {
                    AmbientQuality full_metrics = check_ambient_quality(
                        frame, 0.0f, cfg.biometrics.min_sharpness_laplacian_var
                    );
                    displayed_sharpness = full_metrics.sharpness;
                }

                cv::Mat faces = engine->detect_faces(frame);
                bool face_detected = !faces.empty();
                int faces_count = face_detected ? faces.rows : 0;

                double score = 0.0;
                bool has_enrolled = !enrolled.empty();
                bool single_valid_face = (faces_count == 1 &&
                                          FaceEngine::is_face_size_valid(faces.row(0), frame.cols, frame.rows));
                if (q.is_valid && single_valid_face && has_enrolled) {
                    cv::Mat emb = engine->extract_embedding(frame, faces.row(0));
                    score = engine->compare_against_enrolled(emb, enrolled);
                }

                double threshold = cfg.biometrics.cosine_similarity_threshold;
                float min_b = cfg.biometrics.min_brightness;
                float min_s = cfg.biometrics.min_sharpness_laplacian_var;

                post_to_ui(alive, [=]() {
                    gtk_label_set_text(
                        GTK_LABEL(test_face_label_),
                        face_detected ? ("Yes (" + std::to_string(faces_count) + ")").c_str() : "No"
                    );

                    std::string b_str = format_double(q.brightness, 1) + " (Min: " + format_double(min_b, 1) + ")";
                    std::string s_str = format_double(displayed_sharpness, 1) + " (Min: " + format_double(min_s, 1) + ")";
                    gtk_label_set_text(GTK_LABEL(test_brightness_label_), b_str.c_str());
                    gtk_label_set_text(GTK_LABEL(test_sharpness_label_), s_str.c_str());

                    if (!has_enrolled) {
                        gtk_label_set_text(GTK_LABEL(test_similarity_label_), "N/A (no enrolled templates)");
                        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(test_similarity_bar_), 0.0);
                    } else if (!q.is_valid) {
                        gtk_label_set_text(GTK_LABEL(test_similarity_label_), "Skipped (poor frame quality)");
                        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(test_similarity_bar_), 0.0);
                    } else if (!face_detected) {
                        gtk_label_set_text(GTK_LABEL(test_similarity_label_),
                                           ("0.000 / " + format_double(threshold, 2) + " (No face)").c_str());
                        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(test_similarity_bar_), 0.0);
                    } else if (faces_count > 1) {
                        gtk_label_set_text(GTK_LABEL(test_similarity_label_),
                                           "Skipped (multiple faces detected — only 1 allowed)");
                        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(test_similarity_bar_), 0.0);
                    } else if (!single_valid_face) {
                        gtk_label_set_text(GTK_LABEL(test_similarity_label_),
                                           "Skipped (face too small / too far)");
                        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(test_similarity_bar_), 0.0);
                    } else {
                        bool is_match = (score >= threshold);
                        std::string sim_str = format_double(score, 3) + " / " + format_double(threshold, 2) +
                                              (is_match ? "  [MATCH]" : "  [NO MATCH]");
                        gtk_label_set_text(GTK_LABEL(test_similarity_label_), sim_str.c_str());
                        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(test_similarity_bar_),
                                                      std::clamp(score, 0.0, 1.0));
                    }

                    std::string status = q.is_valid ? "Quality OK" : ("Poor quality: " + q.reason);
                    if (!has_enrolled) {
                        status += " (Enroll face to enable matching)";
                    }
                    gtk_label_set_text(GTK_LABEL(test_status_label_), status.c_str());
                });

                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }

            if (cap) {
                cap->release();
                cap.reset();
            }
        } catch (const std::exception& e) {
            if (cap) {
                cap->release();
                cap.reset();
            }
            had_error = true;
            stop_reason = std::string("Live test error: ") + e.what();
        }

        post_to_ui(alive, [this, stop_reason, had_error]() {
            worker_running_.store(false);
            active_worker_mode_ = WorkerMode::None;
            set_camera_buttons_state();
            gtk_label_set_text(GTK_LABEL(test_status_label_), to_valid_utf8(stop_reason).c_str());
            if (had_error) {
                show_info_bar(GTK_MESSAGE_ERROR, stop_reason);
            }
        });
    });
}

void GuiWindow::populate_camera_devices(const std::string& preferred_device) {
    std::string previous_id = preferred_device;
    if (previous_id.empty()) {
        const gchar* active = gtk_combo_box_get_active_id(GTK_COMBO_BOX(settings_cam_combo_));
        previous_id = active ? active : config_.camera.primary_device;
    }

    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(settings_cam_combo_));

    auto devices = list_camera_devices();
    bool found_previous = false;
    for (const auto& dev : devices) {
        gtk_combo_box_text_append(
            GTK_COMBO_BOX_TEXT(settings_cam_combo_),
            dev.path.c_str(),
            to_valid_utf8(dev.display_name).c_str()
        );
        if (dev.path == previous_id) {
            found_previous = true;
        }
    }

    if (!previous_id.empty() && !found_previous) {
        std::string label = to_valid_utf8(previous_id) + " (not connected)";
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(settings_cam_combo_), previous_id.c_str(), label.c_str());
    }

    if (!previous_id.empty()) {
        gtk_combo_box_set_active_id(GTK_COMBO_BOX(settings_cam_combo_), previous_id.c_str());
    } else if (!devices.empty()) {
        gtk_combo_box_set_active(GTK_COMBO_BOX(settings_cam_combo_), 0);
    }
}

void GuiWindow::load_settings_into_ui() {
    settings_reset_pending_ = false;
    populate_camera_devices(config_.camera.primary_device);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(settings_cam_timeout_spin_), config_.camera.capture_timeout_seconds);

    const std::string& cfg_de = config_.configured_desktop_environment();
    if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(settings_de_combo_), cfg_de.c_str())) {
        if (!cfg_de.empty()) {
            gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(settings_de_combo_),
                                      cfg_de.c_str(),
                                      to_valid_utf8(cfg_de + " (profile)").c_str());
            gtk_combo_box_set_active_id(GTK_COMBO_BOX(settings_de_combo_), cfg_de.c_str());
        } else {
            gtk_combo_box_set_active_id(GTK_COMBO_BOX(settings_de_combo_), "auto");
        }
    }

    gtk_spin_button_set_value(GTK_SPIN_BUTTON(settings_sim_spin_), config_.biometrics.cosine_similarity_threshold);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(settings_matches_spin_), config_.biometrics.consecutive_matches_required);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(settings_brightness_spin_), config_.biometrics.min_brightness);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(settings_sharpness_spin_), config_.biometrics.min_sharpness_laplacian_var);

    gtk_switch_set_active(GTK_SWITCH(settings_lid_switch_), config_.unlock.check_lid_state ? TRUE : FALSE);
    gtk_switch_set_active(GTK_SWITCH(settings_dpms_switch_), config_.unlock.check_dpms_state ? TRUE : FALSE);
    gtk_switch_set_active(GTK_SWITCH(settings_activity_switch_), config_.unlock.check_user_activity ? TRUE : FALSE);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(settings_max_attempts_spin_), config_.unlock.max_consecutive_attempts);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(settings_retry_spin_), config_.unlock.retry_delay_seconds);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(settings_standby_spin_), config_.unlock.standby_delay_seconds);
}

void GuiWindow::on_reset_defaults_clicked() {
    show_confirm_dialog(
        "Reset all settings (including advanced config.json fields not shown here, such as custom commands, model paths, and resolution) to default values?\n\nClick 'Save & Apply' afterward to persist changes.",
        "Cancel",
        "Reset",
        [this]() {
            AppConfig defaults;
            defaults.reset_defaults();
            settings_reset_pending_ = true;

            populate_camera_devices(defaults.camera.primary_device);
            gtk_spin_button_set_value(GTK_SPIN_BUTTON(settings_cam_timeout_spin_),
                                      defaults.camera.capture_timeout_seconds);
            gtk_combo_box_set_active_id(GTK_COMBO_BOX(settings_de_combo_),
                                        defaults.configured_desktop_environment().c_str());

            gtk_spin_button_set_value(GTK_SPIN_BUTTON(settings_sim_spin_),
                                      defaults.biometrics.cosine_similarity_threshold);
            gtk_spin_button_set_value(GTK_SPIN_BUTTON(settings_matches_spin_),
                                      defaults.biometrics.consecutive_matches_required);
            gtk_spin_button_set_value(GTK_SPIN_BUTTON(settings_brightness_spin_),
                                      defaults.biometrics.min_brightness);
            gtk_spin_button_set_value(GTK_SPIN_BUTTON(settings_sharpness_spin_),
                                      defaults.biometrics.min_sharpness_laplacian_var);

            gtk_switch_set_active(GTK_SWITCH(settings_lid_switch_), defaults.unlock.check_lid_state ? TRUE : FALSE);
            gtk_switch_set_active(GTK_SWITCH(settings_dpms_switch_), defaults.unlock.check_dpms_state ? TRUE : FALSE);
            gtk_switch_set_active(GTK_SWITCH(settings_activity_switch_),
                                  defaults.unlock.check_user_activity ? TRUE : FALSE);
            gtk_spin_button_set_value(GTK_SPIN_BUTTON(settings_max_attempts_spin_),
                                      defaults.unlock.max_consecutive_attempts);
            gtk_spin_button_set_value(GTK_SPIN_BUTTON(settings_retry_spin_), defaults.unlock.retry_delay_seconds);
            gtk_spin_button_set_value(GTK_SPIN_BUTTON(settings_standby_spin_), defaults.unlock.standby_delay_seconds);

            show_info_bar(GTK_MESSAGE_INFO, "Default values loaded into form. Click 'Save & Apply' to save.");
        }
    );
}

void GuiWindow::on_save_and_apply_clicked() {
    if (settings_reset_pending_) {
        config_.reset_defaults();
        settings_reset_pending_ = false;
    }

    const gchar* cam_id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(settings_cam_combo_));
    if (cam_id && cam_id[0] != '\0') {
        config_.camera.primary_device = cam_id;
    }
    config_.camera.capture_timeout_seconds =
        gtk_spin_button_get_value(GTK_SPIN_BUTTON(settings_cam_timeout_spin_));

    const gchar* de_id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(settings_de_combo_));
    config_.set_configured_desktop_environment(de_id ? de_id : "auto");

    config_.biometrics.cosine_similarity_threshold =
        static_cast<float>(gtk_spin_button_get_value(GTK_SPIN_BUTTON(settings_sim_spin_)));
    config_.biometrics.consecutive_matches_required =
        gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(settings_matches_spin_));
    config_.biometrics.min_brightness =
        static_cast<float>(gtk_spin_button_get_value(GTK_SPIN_BUTTON(settings_brightness_spin_)));
    config_.biometrics.min_sharpness_laplacian_var =
        static_cast<float>(gtk_spin_button_get_value(GTK_SPIN_BUTTON(settings_sharpness_spin_)));

    config_.unlock.check_lid_state = gtk_switch_get_active(GTK_SWITCH(settings_lid_switch_)) != FALSE;
    config_.unlock.check_dpms_state = gtk_switch_get_active(GTK_SWITCH(settings_dpms_switch_)) != FALSE;
    config_.unlock.check_user_activity = gtk_switch_get_active(GTK_SWITCH(settings_activity_switch_)) != FALSE;
    config_.unlock.max_consecutive_attempts =
        gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(settings_max_attempts_spin_));
    config_.unlock.retry_delay_seconds =
        gtk_spin_button_get_value(GTK_SPIN_BUTTON(settings_retry_spin_));
    config_.unlock.standby_delay_seconds =
        gtk_spin_button_get_value(GTK_SPIN_BUTTON(settings_standby_spin_));

    std::string err;
    if (!config_.save(custom_config_path_, &err)) {
        show_info_bar(GTK_MESSAGE_ERROR, "Failed to save configuration: " + err);
        return;
    }

    refresh_system_info();
    std::string saved_path = to_valid_utf8(config_.loaded_config_path());

    // Check if service is active; prompt user asynchronously to restart so changes take effect
    run_command_async(
        {"systemctl", "--user", "is-active", SERVICE_NAME},
        cancellable_,
        ui_alive_,
        [this, saved_path](const AsyncCommandResult& res) {
            if (res.exited && res.exit_code == 0 && trim_whitespace(res.stdout_text) == "active") {
                std::string prompt = "Configuration saved to:\n" + saved_path +
                                     "\n\nThe background service is currently active. Restart it now to apply changes?";
                show_confirm_dialog(
                    prompt,
                    "Later",
                    "Restart Service",
                    [this, saved_path]() {
                        if (!run_service_action("restart", false,
                                                "Configuration saved and background service restarted.")) {
                            show_info_bar(GTK_MESSAGE_WARNING,
                                          "Configuration saved to " + saved_path +
                                          " (service busy; restart manually from Status tab).");
                        }
                    },
                    [this, saved_path]() {
                        show_info_bar(GTK_MESSAGE_INFO, "Configuration saved to " + saved_path);
                    }
                );
            } else {
                show_info_bar(GTK_MESSAGE_INFO, "Configuration saved to " + saved_path);
            }
        }
    );
}

void GuiWindow::show_info_bar(GtkMessageType type, const std::string& message) {
    gtk_info_bar_set_message_type(GTK_INFO_BAR(info_bar_), type);
    gtk_label_set_text(GTK_LABEL(info_bar_label_), to_valid_utf8(message).c_str());
    gtk_widget_show_all(info_bar_);
}

void GuiWindow::show_confirm_dialog(
    const std::string& message,
    const char* cancel_label,
    const char* accept_label,
    std::function<void()> on_accept,
    std::function<void()> on_cancel
) {
    struct DialogContext {
        std::shared_ptr<std::atomic<bool>> alive;
        std::function<void()> on_accept;
        std::function<void()> on_cancel;
    };

    GtkWidget* dialog = gtk_message_dialog_new(
        GTK_WINDOW(window_),
        static_cast<GtkDialogFlags>(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
        GTK_MESSAGE_QUESTION,
        GTK_BUTTONS_NONE,
        "%s",
        to_valid_utf8(message).c_str()
    );
    gtk_dialog_add_buttons(GTK_DIALOG(dialog),
                           cancel_label, GTK_RESPONSE_CANCEL,
                           accept_label, GTK_RESPONSE_ACCEPT,
                           nullptr);

    auto* ctx = new DialogContext{ui_alive_, std::move(on_accept), std::move(on_cancel)};
    g_object_set_data_full(G_OBJECT(dialog), "dialog_ctx", ctx, +[](gpointer d) {
        delete static_cast<DialogContext*>(d);
    });

    g_signal_connect(dialog, "response", G_CALLBACK(+[](GtkDialog* dlg, gint response_id, gpointer data) {
        auto* c = static_cast<DialogContext*>(data);
        auto alive = c->alive;
        auto accept_cb = std::move(c->on_accept);
        auto cancel_cb = std::move(c->on_cancel);

        gtk_widget_destroy(GTK_WIDGET(dlg));

        if (!alive || !alive->load()) {
            return;
        }
        if (response_id == GTK_RESPONSE_ACCEPT) {
            if (accept_cb) accept_cb();
        } else {
            if (cancel_cb) cancel_cb();
        }
    }), ctx);

    gtk_widget_show_all(dialog);
}

void GuiWindow::on_window_destroy(GtkWidget*, gpointer user_data) {
    auto* self = static_cast<GuiWindow*>(user_data);
    self->ui_alive_->store(false);
    if (self->cancellable_) {
        g_cancellable_cancel(self->cancellable_);
    }
    self->stop_camera_worker_sync();
    gtk_main_quit();
}

void GuiWindow::on_info_bar_response(GtkInfoBar* info_bar, gint, gpointer) {
    gtk_widget_hide(GTK_WIDGET(info_bar));
}

void GuiWindow::on_autostart_toggled(GObject*, GParamSpec*, gpointer user_data) {
    auto* self = static_cast<GuiWindow*>(user_data);
    if (self->updating_autostart_ui_ || self->service_action_in_flight_) {
        return;
    }
    bool desired = gtk_switch_get_active(GTK_SWITCH(self->autostart_switch_)) != FALSE;
    self->run_service_action(desired ? "enable" : "disable", false);
}
