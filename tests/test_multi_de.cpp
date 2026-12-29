#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <iostream>
#include <cstdlib>
#include <fstream>
#include <filesystem>
#include <limits>
#include <sys/stat.h>
#include "config.hpp"
#include "camera_utils.hpp"
#include "face_engine.hpp"
#include "dbus_listener.hpp"

namespace fs = std::filesystem;

void test_detection_xfce() {
    setenv("XDG_CURRENT_DESKTOP", "XFCE", 1);
    unsetenv("DESKTOP_SESSION");
    assert(AppConfig::detect_desktop_environment() == "xfce");

    setenv("XDG_CURRENT_DESKTOP", "X-XFCE", 1);
    assert(AppConfig::detect_desktop_environment() == "xfce");

    unsetenv("XDG_CURRENT_DESKTOP");
    setenv("DESKTOP_SESSION", "xfce", 1);
    assert(AppConfig::detect_desktop_environment() == "xfce");

    setenv("DESKTOP_SESSION", "xubuntu", 1);
    assert(AppConfig::detect_desktop_environment() == "xfce");
    std::cout << "[PASS] XFCE detection\n";
}

void test_detection_cinnamon() {
    setenv("XDG_CURRENT_DESKTOP", "X-Cinnamon", 1);
    unsetenv("DESKTOP_SESSION");
    assert(AppConfig::detect_desktop_environment() == "cinnamon");

    setenv("XDG_CURRENT_DESKTOP", "Cinnamon", 1);
    assert(AppConfig::detect_desktop_environment() == "cinnamon");

    unsetenv("XDG_CURRENT_DESKTOP");
    setenv("DESKTOP_SESSION", "cinnamon", 1);
    assert(AppConfig::detect_desktop_environment() == "cinnamon");
    std::cout << "[PASS] Cinnamon detection\n";
}

void test_detection_mate() {
    setenv("XDG_CURRENT_DESKTOP", "MATE", 1);
    unsetenv("DESKTOP_SESSION");
    assert(AppConfig::detect_desktop_environment() == "mate");

    unsetenv("XDG_CURRENT_DESKTOP");
    setenv("DESKTOP_SESSION", "mate", 1);
    assert(AppConfig::detect_desktop_environment() == "mate");
    std::cout << "[PASS] MATE detection\n";
}

void test_detection_generic_kde() {
    setenv("XDG_CURRENT_DESKTOP", "KDE", 1);
    unsetenv("DESKTOP_SESSION");
    assert(AppConfig::detect_desktop_environment() == "generic");

    setenv("XDG_CURRENT_DESKTOP", "ubuntu:GNOME", 1);
    assert(AppConfig::detect_desktop_environment() == "generic");

    unsetenv("XDG_CURRENT_DESKTOP");
    setenv("DESKTOP_SESSION", "plasma", 1);
    assert(AppConfig::detect_desktop_environment() == "generic");
    std::cout << "[PASS] Generic / KDE / GNOME detection\n";
}

void test_profiles() {
    AppConfig cfg;

    cfg.apply_de_profile("xfce");
    assert(cfg.unlock.screensaver_dbus_dest == "org.xfce.ScreenSaver");
    assert(cfg.unlock.screensaver_dbus_path == "/org/xfce/ScreenSaver");
    assert(cfg.unlock.screensaver_dbus_interface == "org.xfce.ScreenSaver");
    assert(cfg.unlock.primary_command == std::vector<std::string>({"xfce4-screensaver-command", "-d"}));
    assert(cfg.unlock.fallback_command == std::vector<std::string>({"loginctl", "unlock-session"}));
    assert(cfg.unlock.query_command == "xfce4-screensaver-command -q");

    cfg.apply_de_profile("cinnamon");
    assert(cfg.unlock.screensaver_dbus_dest == "org.cinnamon.ScreenSaver");
    assert(cfg.unlock.screensaver_dbus_path == "/org/cinnamon/ScreenSaver");
    assert(cfg.unlock.screensaver_dbus_interface == "org.cinnamon.ScreenSaver");
    assert(cfg.unlock.primary_command == std::vector<std::string>({"cinnamon-screensaver-command", "-d"}));
    assert(cfg.unlock.fallback_command == std::vector<std::string>({"loginctl", "unlock-session"}));
    assert(cfg.unlock.query_command == "cinnamon-screensaver-command -q");

    cfg.apply_de_profile("mate");
    assert(cfg.unlock.screensaver_dbus_dest == "org.mate.ScreenSaver");
    assert(cfg.unlock.screensaver_dbus_path == "/org/mate/ScreenSaver");
    assert(cfg.unlock.screensaver_dbus_interface == "org.mate.ScreenSaver");
    assert(cfg.unlock.primary_command == std::vector<std::string>({"mate-screensaver-command", "-d"}));
    assert(cfg.unlock.fallback_command == std::vector<std::string>({"loginctl", "unlock-session"}));
    assert(cfg.unlock.query_command == "mate-screensaver-command -q");

    cfg.apply_de_profile("generic");
    assert(cfg.unlock.screensaver_dbus_dest == "org.freedesktop.ScreenSaver");
    assert(cfg.unlock.screensaver_dbus_path == "/org/freedesktop/ScreenSaver");
    assert(cfg.unlock.screensaver_dbus_interface == "org.freedesktop.ScreenSaver");
    assert(cfg.unlock.primary_command == std::vector<std::string>({"loginctl", "unlock-session"}));
    assert(cfg.unlock.fallback_command == std::vector<std::string>({"loginctl", "unlock-session"}));
    assert(cfg.unlock.query_command == "");

    cfg.apply_de_profile("gnome");
    assert(cfg.unlock.screensaver_dbus_dest == "org.freedesktop.ScreenSaver");

    cfg.apply_de_profile("unknown_de");
    assert(cfg.unlock.screensaver_dbus_dest == "org.freedesktop.ScreenSaver");

    std::cout << "[PASS] Profiles mapping\n";
}

void test_config_json_auto_and_overrides() {
    std::string tmp_config = "test_custom_config.json";

    // Case 1: auto on Cinnamon
    setenv("XDG_CURRENT_DESKTOP", "X-Cinnamon", 1);
    {
        std::ofstream f(tmp_config);
        f << "{\"desktop_environment\": \"auto\"}\n";
    }
    {
        AppConfig cfg;
        assert(cfg.load(tmp_config));
        assert(cfg.unlock.desktop_environment == "cinnamon");
        assert(cfg.unlock.primary_command == std::vector<std::string>({"cinnamon-screensaver-command", "-d"}));
        assert(cfg.unlock.query_command == "cinnamon-screensaver-command -q");
        assert(cfg.unlock.screensaver_dbus_dest == "org.cinnamon.ScreenSaver");
    }

    // Case 2: explicit desktop_environment: "mate" overriding XDG_CURRENT_DESKTOP
    setenv("XDG_CURRENT_DESKTOP", "XFCE", 1);
    {
        std::ofstream f(tmp_config);
        f << "{\"desktop_environment\": \"mate\"}\n";
    }
    {
        AppConfig cfg;
        assert(cfg.load(tmp_config));
        assert(cfg.unlock.desktop_environment == "mate");
        assert(cfg.unlock.primary_command == std::vector<std::string>({"mate-screensaver-command", "-d"}));
        assert(cfg.unlock.query_command == "mate-screensaver-command -q");
        assert(cfg.unlock.screensaver_dbus_dest == "org.mate.ScreenSaver");
    }

    // Case 3: auto on Cinnamon but with user-defined primary_command override
    setenv("XDG_CURRENT_DESKTOP", "X-Cinnamon", 1);
    {
        std::ofstream f(tmp_config);
        f << "{\n"
          << "  \"desktop_environment\": \"auto\",\n"
          << "  \"unlock\": {\n"
          << "    \"primary_command\": [\"my-custom-unlock\", \"--force\"],\n"
          << "    \"screensaver_dbus_dest\": \"org.custom.Locker\"\n"
          << "  }\n"
          << "}\n";
    }
    {
        AppConfig cfg;
        assert(cfg.load(tmp_config));
        // DE is cinnamon, but primary_command and screensaver_dbus_dest are overridden!
        assert(cfg.unlock.desktop_environment == "cinnamon");
        assert(cfg.unlock.primary_command == std::vector<std::string>({"my-custom-unlock", "--force"}));
        assert(cfg.unlock.screensaver_dbus_dest == "org.custom.Locker");
        // Non-overridden fields come from cinnamon profile:
        assert(cfg.unlock.screensaver_dbus_path == "/org/cinnamon/ScreenSaver");
        assert(cfg.unlock.query_command == "cinnamon-screensaver-command -q");
    }

    // Case 4: custom desktop_environment
    {
        std::ofstream f(tmp_config);
        f << "{\n"
          << "  \"desktop_environment\": \"custom\",\n"
          << "  \"unlock\": {\n"
          << "    \"primary_command\": [\"custom-lock-cmd\"],\n"
          << "    \"query_command\": \"custom-query-cmd\"\n"
          << "  }\n"
          << "}\n";
    }
    {
        AppConfig cfg;
        assert(cfg.load(tmp_config));
        assert(cfg.unlock.desktop_environment == "custom");
        assert(cfg.unlock.primary_command == std::vector<std::string>({"custom-lock-cmd"}));
        assert(cfg.unlock.query_command == "custom-query-cmd");
    }

    // Cleanup
    fs::remove(tmp_config);
    std::cout << "[PASS] JSON config auto and overrides\n";
}

void test_dbus_listener_query_command() {
    DBusListener listener("org.custom.Dest", "/org/custom/Path", "org.custom.Interface", "my-query-cmd -q");
    assert(listener.query_command() == "my-query-cmd -q");
    std::cout << "[PASS] DBusListener query_command\n";
}

void test_config_defaults_and_paths() {
    AppConfig cfg;
    assert(cfg.biometrics.face_detection_model == "models/face_detection_yunet_2022mar.onnx");
    assert(cfg.biometrics.face_recognition_model == "models/face_recognition_sface_2021dec.onnx");

    std::string emb_path = cfg.resolve_embeddings_path();
    assert(!emb_path.empty());
    assert(emb_path.rfind("user_embeddings.npy") != std::string::npos);

    // Test with non-existent custom filename defaulting to XDG
    AppConfig cfg_custom;
    cfg_custom.biometrics.embeddings_file = "non_existent_biometric_template.npy";
    std::string xdg_custom = cfg_custom.resolve_embeddings_path();
    assert(xdg_custom.find(".local/share/linux-face-unlock/non_existent_biometric_template.npy") != std::string::npos);

    std::cout << "[PASS] Config defaults and paths\n";
}

void test_config_save_and_auto_preservation() {
    std::string tmp_config = "test_save_roundtrip_config.json";
    fs::remove(tmp_config);

    setenv("XDG_CURRENT_DESKTOP", "X-Cinnamon", 1);
    {
        std::ofstream f(tmp_config);
        f << "{\n"
          << "  \"desktop_environment\": \"auto\",\n"
          << "  \"camera\": { \"primary_device\": \"/dev/video2\", \"capture_timeout_seconds\": 7.5 },\n"
          << "  \"biometrics\": { \"cosine_similarity_threshold\": 0.52, \"consecutive_matches_required\": 3 },\n"
          << "  \"unlock\": { \"check_lid_state\": false, \"max_consecutive_attempts\": 4 }\n"
          << "}\n";
    }

    {
        AppConfig cfg;
        assert(cfg.load(tmp_config));
        assert(cfg.unlock.desktop_environment == "cinnamon");
        assert(cfg.configured_desktop_environment() == "auto");
        assert(cfg.loaded_config_path() == tmp_config);

        cfg.biometrics.cosine_similarity_threshold = 0.58f;
        cfg.unlock.check_dpms_state = false;
        std::string err;
        assert(cfg.save("", &err));
        assert(err.empty());
    }

    {
        AppConfig cfg2;
        assert(cfg2.load(tmp_config));
        // Saving must preserve "auto" rather than hardcoding "cinnamon"
        assert(cfg2.configured_desktop_environment() == "auto");
        assert(cfg2.unlock.desktop_environment == "cinnamon");
        assert(cfg2.camera.primary_device == "/dev/video2");
        assert(std::fabs(cfg2.camera.capture_timeout_seconds - 7.5) < 0.01);
        assert(std::fabs(cfg2.biometrics.cosine_similarity_threshold - 0.58f) < 0.01f);
        assert(cfg2.biometrics.consecutive_matches_required == 3);
        assert(cfg2.unlock.check_lid_state == false);
        assert(cfg2.unlock.check_dpms_state == false);
        assert(cfg2.unlock.max_consecutive_attempts == 4);
    }

    fs::remove(tmp_config);
    std::cout << "[PASS] Config atomic save & 'auto' preservation\n";
}

void test_config_validation_and_user_fallback() {
    AppConfig cfg;
    cfg.camera.width = 10;
    cfg.camera.fourcc = "INVALID";
    cfg.camera.capture_timeout_seconds = -5.0;
    cfg.biometrics.cosine_similarity_threshold = 2.0f;
    cfg.biometrics.consecutive_matches_required = 99;
    cfg.biometrics.min_brightness = -10.0f;
    cfg.unlock.max_consecutive_attempts = 0;
    cfg.validate();

    assert(cfg.camera.width == 160);
    assert(cfg.camera.fourcc == "MJPG");
    assert(cfg.camera.capture_timeout_seconds >= 0.5);
    assert(cfg.biometrics.cosine_similarity_threshold <= 0.95f);
    assert(cfg.biometrics.consecutive_matches_required == 10);
    assert(cfg.biometrics.min_brightness == 0.0f);
    assert(cfg.unlock.max_consecutive_attempts == 1);

    // Test user-writable fallback path when HOME is isolated in workspace
    const char* orig_home = getenv("HOME");
    std::string saved_home = orig_home ? orig_home : "";
    std::string fake_home = (fs::current_path() / "test_tmp_home_dir").string();
    fs::remove_all(fake_home);
    fs::create_directories(fake_home);
    setenv("HOME", fake_home.c_str(), 1);

    AppConfig fallback_cfg;
    fallback_cfg.reset_defaults();
    std::string writable = fallback_cfg.resolve_writable_config_path();
    assert(writable == fake_home + "/.config/linux-face-unlock/config.json");
    assert(fallback_cfg.save());
    assert(fs::exists(writable));

    if (!saved_home.empty()) {
        setenv("HOME", saved_home.c_str(), 1);
    } else {
        unsetenv("HOME");
    }
    fs::remove_all(fake_home);
    std::cout << "[PASS] Config validation & user-writable fallback\n";
}

void test_config_nan_and_corrupt_json_reset() {
    AppConfig cfg;
    cfg.biometrics.cosine_similarity_threshold = std::numeric_limits<float>::quiet_NaN();
    cfg.camera.capture_timeout_seconds = std::numeric_limits<double>::infinity();
    cfg.unlock.retry_delay_seconds = -std::numeric_limits<double>::infinity();
    cfg.validate();

    assert(std::isfinite(cfg.biometrics.cosine_similarity_threshold));
    assert(std::fabs(cfg.biometrics.cosine_similarity_threshold - 0.42f) < 0.001f);
    assert(std::isfinite(cfg.camera.capture_timeout_seconds));
    assert(std::fabs(cfg.camera.capture_timeout_seconds - 5.0) < 0.001);
    assert(std::isfinite(cfg.unlock.retry_delay_seconds));

    std::string corrupt = "test_corrupt_config.json";
    {
        std::ofstream f(corrupt);
        f << "{ \"camera\": { \"width\": 1234 }, invalid_json ";
    }
    AppConfig bad_cfg;
    assert(!bad_cfg.load(corrupt));
    assert(bad_cfg.loaded_config_path().empty());
    assert(bad_cfg.camera.width == 640);
    fs::remove(corrupt);

    std::cout << "[PASS] Config NaN/Inf sanitization & corrupt JSON reset\n";
}

void test_camera_index_parser() {
    assert(parse_video_device_index("video0") == 0);
    assert(parse_video_device_index("video12") == 12);
    assert(parse_video_device_index("video") == -1);
    assert(parse_video_device_index("video0a") == -1);
    assert(parse_video_device_index("loop0") == -1);
    assert(parse_video_device_index("") == -1);
    std::cout << "[PASS] Video device index parser\n";
}

void test_embeddings_atomic_save_load_delete() {
    std::string tmp_dir = "test_tmp_emb_dir";
    fs::remove_all(tmp_dir);
    std::string emb_file = tmp_dir + "/nested/user_embeddings.npy";

    std::vector<cv::Mat> samples;
    for (int i = 0; i < 3; ++i) {
        cv::Mat m(1, 128, CV_32F);
        for (int c = 0; c < 128; ++c) {
            m.at<float>(0, c) = static_cast<float>(i * 128 + c) * 0.01f;
        }
        samples.push_back(m);
    }

    assert(FaceEngine::save_embeddings(emb_file, samples));
    assert(fs::exists(emb_file));

    struct stat st{};
    assert(stat(emb_file.c_str(), &st) == 0);
    assert((st.st_mode & 0777) == 0600);

    std::vector<cv::Mat> loaded = FaceEngine::load_embeddings(emb_file);
    assert(loaded.size() == 3);
    assert(loaded[0].cols == 128);
    assert(std::fabs(loaded[2].at<float>(0, 5) - samples[2].at<float>(0, 5)) < 1e-6f);

    assert(FaceEngine::delete_embeddings(emb_file));
    assert(!fs::exists(emb_file));
    // Deleting a non-existent file succeeds idempotently
    assert(FaceEngine::delete_embeddings(emb_file));

    fs::remove_all(tmp_dir);
    std::cout << "[PASS] Embeddings atomic save (0600), load & delete\n";
}

int main() {
    std::cout << "Running multi-DE test suite...\n";
    test_detection_xfce();
    test_detection_cinnamon();
    test_detection_mate();
    test_detection_generic_kde();
    test_profiles();
    test_config_json_auto_and_overrides();
    test_dbus_listener_query_command();
    test_config_defaults_and_paths();
    test_config_save_and_auto_preservation();
    test_config_validation_and_user_fallback();
    test_config_nan_and_corrupt_json_reset();
    test_camera_index_parser();
    test_embeddings_atomic_save_load_delete();
    std::cout << "All multi-DE tests passed successfully!\n";
    return 0;
}
