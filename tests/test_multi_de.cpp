#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "camera_utils.hpp"
#include "config.hpp"
#include "dbus_listener.hpp"
#include "face_engine.hpp"
#include "process_utils.hpp"

namespace fs = std::filesystem;

namespace {

struct ScopedTempDir {
    fs::path path;
    fs::path prev_cwd;

    ScopedTempDir() : prev_cwd(fs::current_path()) {
        std::string tmpl = (fs::temp_directory_path() / "lfu-test-XXXXXX").string();
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* created = mkdtemp(buf.data());
        assert(created != nullptr);
        path = created;
        fs::current_path(path);
    }

    ~ScopedTempDir() {
        std::error_code ec;
        fs::current_path(prev_cwd, ec);
        fs::remove_all(path, ec);
    }

    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;
};

struct ScopedEnvVar {
    std::string key;
    bool had_old = false;
    std::string old_val;

    ScopedEnvVar(const char* name, const char* value) : key(name) {
        const char* cur = getenv(name);
        if (cur) {
            had_old = true;
            old_val = cur;
        }
        if (value) {
            setenv(name, value, 1);
        } else {
            unsetenv(name);
        }
    }

    ~ScopedEnvVar() {
        if (had_old) {
            setenv(key.c_str(), old_val.c_str(), 1);
        } else {
            unsetenv(key.c_str());
        }
    }
};

std::string make_npy_bytes(uint8_t major, const std::string& header_dict, const std::vector<float>& values) {
    std::string out;
    out.append("\x93NUMPY", 6);
    out.push_back(static_cast<char>(major));
    out.push_back('\0');

    std::string hdr = header_dict;
    size_t prefix_len = (major == 1) ? 10 : 12;
    size_t unpadded = prefix_len + hdr.size();
    size_t padded = ((unpadded + 63) / 64) * 64;
    if (padded > unpadded) {
        hdr.append(padded - unpadded - 1, ' ');
        hdr.push_back('\n');
    }

    if (major == 1) {
        uint16_t hlen = static_cast<uint16_t>(hdr.size());
        out.push_back(static_cast<char>(hlen & 0xFF));
        out.push_back(static_cast<char>((hlen >> 8) & 0xFF));
    } else {
        uint32_t hlen = static_cast<uint32_t>(hdr.size());
        out.push_back(static_cast<char>(hlen & 0xFF));
        out.push_back(static_cast<char>((hlen >> 8) & 0xFF));
        out.push_back(static_cast<char>((hlen >> 16) & 0xFF));
        out.push_back(static_cast<char>((hlen >> 24) & 0xFF));
    }

    out.append(hdr);
    out.append(reinterpret_cast<const char*>(values.data()), values.size() * sizeof(float));
    return out;
}

void write_bytes_mode(const fs::path& path, const std::string& data, mode_t mode) {
    std::ofstream f(path, std::ios::binary);
    assert(f.is_open());
    f.write(data.data(), static_cast<std::streamsize>(data.size()));
    f.close();
    assert(chmod(path.c_str(), mode) == 0);
}

} // namespace

void test_detection_xfce() {
    ScopedEnvVar xdg("XDG_CURRENT_DESKTOP", "XFCE");
    ScopedEnvVar ses("DESKTOP_SESSION", nullptr);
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
    ScopedEnvVar xdg("XDG_CURRENT_DESKTOP", "X-Cinnamon");
    ScopedEnvVar ses("DESKTOP_SESSION", nullptr);
    assert(AppConfig::detect_desktop_environment() == "cinnamon");

    setenv("XDG_CURRENT_DESKTOP", "Cinnamon", 1);
    assert(AppConfig::detect_desktop_environment() == "cinnamon");

    unsetenv("XDG_CURRENT_DESKTOP");
    setenv("DESKTOP_SESSION", "cinnamon", 1);
    assert(AppConfig::detect_desktop_environment() == "cinnamon");
    std::cout << "[PASS] Cinnamon detection\n";
}

void test_detection_mate() {
    ScopedEnvVar xdg("XDG_CURRENT_DESKTOP", "MATE");
    ScopedEnvVar ses("DESKTOP_SESSION", nullptr);
    assert(AppConfig::detect_desktop_environment() == "mate");

    unsetenv("XDG_CURRENT_DESKTOP");
    setenv("DESKTOP_SESSION", "mate", 1);
    assert(AppConfig::detect_desktop_environment() == "mate");
    std::cout << "[PASS] MATE detection\n";
}

void test_detection_generic_kde() {
    ScopedEnvVar xdg("XDG_CURRENT_DESKTOP", "KDE");
    ScopedEnvVar ses("DESKTOP_SESSION", nullptr);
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
    assert(cfg.unlock.query_command.empty());

    cfg.apply_de_profile("gnome");
    assert(cfg.unlock.screensaver_dbus_dest == "org.freedesktop.ScreenSaver");

    cfg.apply_de_profile("unknown_de");
    assert(cfg.unlock.screensaver_dbus_dest == "org.freedesktop.ScreenSaver");

    std::cout << "[PASS] Profiles mapping\n";
}

void test_config_json_auto_and_overrides() {
    ScopedEnvVar xdg("XDG_CURRENT_DESKTOP", "X-Cinnamon");
    std::string tmp_config = "test_custom_config.json";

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
        assert(cfg.unlock.desktop_environment == "cinnamon");
        assert(cfg.unlock.primary_command == std::vector<std::string>({"my-custom-unlock", "--force"}));
        assert(cfg.unlock.screensaver_dbus_dest == "org.custom.Locker");
        assert(cfg.unlock.screensaver_dbus_path == "/org/cinnamon/ScreenSaver");
        assert(cfg.unlock.query_command == "cinnamon-screensaver-command -q");
    }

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

    std::cout << "[PASS] JSON config auto and overrides\n";
}

void test_cwd_config_and_resources_ignored() {
    fs::path fake_home = fs::current_path() / "fake_home_h1";
    fs::create_directories(fake_home);
    ScopedEnvVar home("HOME", fake_home.c_str());

    // Place a malicious config.json and model file in CWD.
    {
        std::ofstream f("config.json");
        f << "{\n"
          << "  \"desktop_environment\": \"custom\",\n"
          << "  \"unlock\": {\n"
          << "    \"query_command\": \"sh -c 'touch pwned'\",\n"
          << "    \"primary_command\": [\"evil-bin\"]\n"
          << "  }\n"
          << "}\n";
    }
    {
        std::ofstream f("evil_model.onnx");
        f << "not-a-model";
    }

    AppConfig cfg;
    assert(cfg.load());
    assert(cfg.loaded_config_path().empty() || cfg.loaded_config_path().find(fake_home.string()) == 0 ||
           cfg.loaded_config_path().rfind("/etc/", 0) == 0 ||
           cfg.loaded_config_path().rfind("/usr/", 0) == 0);
    assert(cfg.unlock.primary_command != std::vector<std::string>({"evil-bin"}));

    std::string resolved = cfg.resolve_path("evil_model.onnx");
    assert(resolved != fs::canonical("evil_model.onnx").string());

    // Traversal must be rejected.
    assert(cfg.resolve_path("../escape.onnx").empty());

    // Writable config path must never point to CWD config.json.
    std::string writable = cfg.resolve_writable_config_path();
    assert(writable == (fake_home / ".config/linux-face-unlock/config.json").string());

    std::cout << "[PASS] CWD config/resource lookup ignored & traversal blocked\n";
}

void test_embeddings_path_confinement() {
    fs::path fake_home = fs::current_path() / "fake_home_emb";
    fs::create_directories(fake_home);
    ScopedEnvVar home("HOME", fake_home.c_str());

    AppConfig cfg;
    cfg.biometrics.embeddings_file = "../../etc/passwd";
    std::string p = cfg.resolve_embeddings_path();
    assert(p == (fake_home / ".local/share/linux-face-unlock/user_embeddings.npy").string());

    AppConfig cfg_abs;
    cfg_abs.biometrics.embeddings_file = "/tmp/outside_embeddings.npy";
    std::string p_abs = cfg_abs.resolve_embeddings_path();
    assert(p_abs == (fake_home / ".local/share/linux-face-unlock/outside_embeddings.npy").string());

    std::cout << "[PASS] Embeddings path confinement blocks traversal & external absolute paths\n";
}

void test_process_utils_no_shell() {
    std::vector<std::string> toks;
    assert(tokenize_command("xfce4-screensaver-command -q", toks));
    assert(toks == std::vector<std::string>({"xfce4-screensaver-command", "-q"}));

    assert(tokenize_command("cmd 'a b' \"c\\\"d\"", toks));
    assert(toks == std::vector<std::string>({"cmd", "a b", "c\"d"}));

    assert(!tokenize_command("", toks));
    assert(!tokenize_command("cmd 'unterminated", toks));
    assert(!tokenize_command("cmd trailing\\", toks));

    // Shell metacharacters must never execute commands.
    fs::path marker = fs::current_path() / "should_not_exist_marker";
    CommandResult res = run_command_argv({"/bin/echo", "hello; touch " + marker.string()}, 2.0, true, true);
    assert(res.succeeded());
    assert(!fs::exists(marker));
    assert(res.stdout_text.find("hello; touch") != std::string::npos);

    // Non-zero exit must report failure.
    assert(!execute_command_argv({"/bin/false"}, 2.0));

    // Timeout must kill hanging process cleanly and report timed_out.
    CommandResult t_res = run_command_argv({"/bin/sleep", "5"}, 0.2, false, false);
    assert(t_res.spawned);
    assert(t_res.timed_out);
    assert(!t_res.succeeded());

    std::cout << "[PASS] Shell-free tokenizer, posix_spawnp execution & timeout\n";
}

void test_dbus_listener_query_command() {
    fs::path marker = fs::current_path() / "dbus_shell_marker";
    std::string evil_cmd = "/bin/echo is active; touch " + marker.string();
    DBusListener listener("org.custom.Dest", "/org/custom/Path", "org.custom.Interface", evil_cmd);
    assert(listener.query_command() == evil_cmd);

    // Even when D-Bus destination is absent, query_screen_locked must NOT invoke a shell.
    (void)listener.query_screen_locked();
    assert(!fs::exists(marker));

    // Invalid D-Bus identifier must be handled safely without crashing.
    DBusListener bad("bad dest'with,quote", "not/a/path", "bad'iface", "");
    assert(!bad.query_screen_locked());
    std::cout << "[PASS] DBusListener validation & shell-free query\n";
}

void test_config_defaults_and_paths() {
    fs::path fake_home = fs::current_path() / "fake_home_defaults";
    fs::create_directories(fake_home);
    ScopedEnvVar home("HOME", fake_home.c_str());

    AppConfig cfg;
    assert(cfg.biometrics.face_detection_model == "models/face_detection_yunet_2022mar.onnx");
    assert(cfg.biometrics.face_recognition_model == "models/face_recognition_sface_2021dec.onnx");

    std::string emb_path = cfg.resolve_embeddings_path();
    assert(!emb_path.empty());
    assert(emb_path.rfind("user_embeddings.npy") != std::string::npos);

    AppConfig cfg_custom;
    cfg_custom.biometrics.embeddings_file = "non_existent_biometric_template.npy";
    std::string xdg_custom = cfg_custom.resolve_embeddings_path();
    assert(xdg_custom.find(".local/share/linux-face-unlock/non_existent_biometric_template.npy") != std::string::npos);

    std::cout << "[PASS] Config defaults and paths\n";
}

void test_config_save_and_auto_preservation() {
    ScopedEnvVar xdg("XDG_CURRENT_DESKTOP", "X-Cinnamon");
    std::string tmp_config = "test_save_roundtrip_config.json";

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

        struct stat st{};
        assert(stat(tmp_config.c_str(), &st) == 0);
        assert((st.st_mode & 0777) == 0600);
    }

    {
        AppConfig cfg2;
        assert(cfg2.load(tmp_config));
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

    std::cout << "[PASS] Config atomic save (0600) & 'auto' preservation\n";
}

void test_config_validation_and_user_fallback() {
    AppConfig cfg;
    cfg.camera.width = 10;
    cfg.camera.fourcc = "IN!V";
    cfg.camera.capture_timeout_seconds = -5.0;
    cfg.biometrics.cosine_similarity_threshold = 2.0f;
    cfg.biometrics.consecutive_matches_required = 99;
    cfg.biometrics.min_brightness = -10.0f;
    cfg.unlock.max_consecutive_attempts = 0;
    cfg.unlock.primary_command = {""};
    cfg.unlock.query_command = "bad 'unterminated";
    cfg.unlock.screensaver_dbus_interface = "org.bad',member='x";
    cfg.validate();

    assert(cfg.camera.width == 160);
    assert(cfg.camera.fourcc == "MJPG");
    assert(cfg.camera.capture_timeout_seconds >= 0.5);
    assert(cfg.biometrics.cosine_similarity_threshold <= 0.95f);
    assert(cfg.biometrics.consecutive_matches_required == 10);
    assert(cfg.biometrics.min_brightness == 0.0f);
    assert(cfg.unlock.max_consecutive_attempts == 1);
    assert(cfg.unlock.primary_command.empty());
    assert(cfg.unlock.query_command.empty());
    assert(cfg.unlock.screensaver_dbus_interface.empty());

    // Lower biometric safety clamps
    cfg.biometrics.cosine_similarity_threshold = 0.05f;
    cfg.biometrics.consecutive_matches_required = 1;
    cfg.validate();
    assert(cfg.biometrics.cosine_similarity_threshold >= 0.36f);
    assert(cfg.biometrics.consecutive_matches_required >= 2);

    fs::path fake_home = fs::current_path() / "test_tmp_home_dir";
    fs::create_directories(fake_home);
    ScopedEnvVar home("HOME", fake_home.c_str());

    AppConfig fallback_cfg;
    fallback_cfg.reset_defaults();
    std::string writable = fallback_cfg.resolve_writable_config_path();
    assert(writable == (fake_home / ".config/linux-face-unlock/config.json").string());
    assert(fallback_cfg.save());
    assert(fs::exists(writable));

    struct stat cfg_st{};
    struct stat dir_st{};
    assert(stat(writable.c_str(), &cfg_st) == 0);
    assert((cfg_st.st_mode & 0777) == 0600);
    assert(stat(fs::path(writable).parent_path().c_str(), &dir_st) == 0);
    assert((dir_st.st_mode & 0777) == 0700);

    std::cout << "[PASS] Config validation, security clamps & user-writable 0600/0700 fallback\n";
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

    // Non-object JSON root & non-object unlock section
    std::string array_cfg = "test_array_config.json";
    {
        std::ofstream f(array_cfg);
        f << "[1, 2, 3]";
    }
    assert(!bad_cfg.load(array_cfg));

    std::string bad_unlock = "test_bad_unlock_config.json";
    {
        std::ofstream f(bad_unlock);
        f << "{\"unlock\": \"not-an-object\"}";
    }
    assert(bad_cfg.load(bad_unlock));

    std::cout << "[PASS] Config NaN/Inf sanitization & corrupt/non-object JSON handling\n";
}

void test_atomic_write_hardening() {
    fs::path dir = fs::current_path() / "preexisting_open_dir";
    fs::create_directories(dir);
    assert(chmod(dir.c_str(), 0755) == 0);

    std::string err;
    assert(atomic_write_file((dir / "secret.bin").string(), "abc", 3, 0600, 0700, &err));

    struct stat dst{};
    assert(stat(dir.c_str(), &dst) == 0);
    assert((dst.st_mode & 0777) == 0700);

    // Symlink parent dir must be rejected
    fs::path link_dir = fs::current_path() / "link_to_dir";
    fs::create_directory_symlink(dir, link_dir);
    assert(!atomic_write_file((link_dir / "x.bin").string(), "abc", 3, 0600, 0700, &err));

    // AppConfig::save() on a custom non-XDG directory must NOT chmod 0700 the parent dir.
    fs::path custom_dir = fs::current_path() / "custom_repo_dir";
    fs::create_directories(custom_dir);
    assert(chmod(custom_dir.c_str(), 0755) == 0);
    AppConfig custom_cfg;
    custom_cfg.reset_defaults();
    assert(custom_cfg.save((custom_dir / "config.json").string(), &err));
    struct stat cdst{};
    struct stat cfst{};
    assert(stat(custom_dir.c_str(), &cdst) == 0);
    assert((cdst.st_mode & 0777) == 0755);
    assert(stat((custom_dir / "config.json").c_str(), &cfst) == 0);
    assert((cfst.st_mode & 0777) == 0600);

    std::cout << "[PASS] atomic_write_file enforces 0700 on existing dir & rejects symlink parent\n";
}

void test_instance_lockfile_security() {
    fs::path fake_rt = fs::current_path() / "fake_runtime_dir";
    fs::create_directories(fake_rt);
    assert(chmod(fake_rt.c_str(), 0700) == 0);
    ScopedEnvVar xdg_rt("XDG_RUNTIME_DIR", fake_rt.c_str());

    std::string lock_path;
    std::string err;
    int fd = open_instance_lockfile(true, &lock_path, &err);
    assert(fd >= 0);
    close(fd);

    // Replace lockfile with symlink; open must refuse it.
    fs::path target = fs::current_path() / "victim.txt";
    write_bytes_mode(target, "keep", 0600);
    fs::remove(lock_path);
    fs::create_symlink(target, lock_path);
    assert(open_instance_lockfile(true, &lock_path, &err) < 0);
    assert(open_instance_lockfile(false, &lock_path, &err) < 0);

    // Empty XDG_RUNTIME_DIR must not resolve to "/linux-face-unlock-*.lock"
    fs::path fake_home = fs::current_path() / "fake_home_lock";
    fs::create_directories(fake_home);
    ScopedEnvVar home("HOME", fake_home.c_str());
    setenv("XDG_RUNTIME_DIR", "", 1);
    int fd2 = open_instance_lockfile(true, &lock_path, &err);
    assert(fd2 >= 0);
    assert(lock_path.find(fake_home.string()) == 0);
    close(fd2);

    std::cout << "[PASS] Instance lockfile rejects symlinks & handles empty XDG_RUNTIME_DIR\n";
}

void test_camera_security_and_ambient() {
    assert(parse_video_device_index("video0") == 0);
    assert(parse_video_device_index("video12") == 12);
    assert(parse_video_device_index("video") == -1);
    assert(parse_video_device_index("video0a") == -1);
    assert(parse_video_device_index("loop0") == -1);
    assert(parse_video_device_index("") == -1);

    // open_camera must reject regular files (even if existing)
    fs::path fake_video = fs::current_path() / "spoof.mp4";
    write_bytes_mode(fake_video, "fake-video-bytes", 0600);
    bool threw = false;
    try {
        (void)open_camera(fake_video.string());
    } catch (const std::exception&) {
        threw = true;
    }
    assert(threw);

    // check_ambient_quality must handle 1, 2, 3, 4 channels and reject non-CV_8U
    cv::Mat f1(64, 64, CV_8UC1, cv::Scalar(120));
    cv::Mat f2(64, 64, CV_8UC2, cv::Scalar(120, 128));
    cv::Mat f3(64, 64, CV_8UC3, cv::Scalar(120, 120, 120));
    cv::Mat f4(64, 64, CV_8UC4, cv::Scalar(120, 120, 120, 255));
    cv::Mat f16(64, 64, CV_16UC1, cv::Scalar(1000));
    assert(check_ambient_quality(f1, 30.0f, 0.0f).is_valid);
    assert(check_ambient_quality(f2, 30.0f, 0.0f).is_valid);
    assert(check_ambient_quality(f3, 30.0f, 0.0f).is_valid);
    assert(check_ambient_quality(f4, 30.0f, 0.0f).is_valid);
    assert(!check_ambient_quality(f16, 30.0f, 0.0f).is_valid);

    // Minimum face bounding box validation
    cv::Mat small_face = (cv::Mat_<float>(1, 4) << 10.0f, 10.0f, 20.0f, 20.0f);
    cv::Mat good_face = (cv::Mat_<float>(1, 4) << 100.0f, 100.0f, 120.0f, 140.0f);
    assert(!FaceEngine::is_face_size_valid(small_face, 640, 480));
    assert(FaceEngine::is_face_size_valid(good_face, 640, 480));

    std::cout << "[PASS] Camera regular-file rejection, ambient channel checks & min face size\n";
}

void test_embeddings_atomic_save_load_delete() {
    std::string tmp_dir = "test_tmp_emb_dir";
    std::string emb_file = tmp_dir + "/nested/user_embeddings.npy";

    std::vector<cv::Mat> samples;
    for (int i = 0; i < 3; ++i) {
        cv::Mat m(1, 128, CV_32F);
        for (int c = 0; c < 128; ++c) {
            m.at<float>(0, c) = static_cast<float>(i * 128 + c + 1) * 0.01f;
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

    // Reject insecure permissions (0644)
    assert(chmod(emb_file.c_str(), 0644) == 0);
    assert(FaceEngine::load_embeddings(emb_file).empty());
    assert(chmod(emb_file.c_str(), 0600) == 0);

    // Reject symlink pointing to valid embeddings file
    fs::path sym_emb = fs::path(tmp_dir) / "sym.npy";
    fs::create_symlink(fs::canonical(emb_file), sym_emb);
    assert(FaceEngine::load_embeddings(sym_emb.string()).empty());
    // delete_embeddings removes symlink without deleting target
    assert(FaceEngine::delete_embeddings(sym_emb.string()));
    assert(fs::exists(emb_file));

    // Accept valid NumPy v2.0 header
    std::vector<float> vals(128, 0.25f);
    std::string v2_data = make_npy_bytes(2, "{'descr': '<f4', 'fortran_order': False, 'shape': (1, 128), }", vals);
    fs::path v2_path = fs::path(tmp_dir) / "v2.npy";
    write_bytes_mode(v2_path, v2_data, 0600);
    auto v2_loaded = FaceEngine::load_embeddings(v2_path.string());
    assert(v2_loaded.size() == 1);
    assert(std::fabs(v2_loaded[0].at<float>(0, 0) - 0.25f) < 1e-6f);

    // Reject raw binary (no .npy fallback)
    fs::path raw_path = fs::path(tmp_dir) / "raw.bin";
    std::string raw_bytes(reinterpret_cast<const char*>(vals.data()), vals.size() * sizeof(float));
    write_bytes_mode(raw_path, raw_bytes, 0600);
    assert(FaceEngine::load_embeddings(raw_path.string()).empty());

    // Reject wrong dtype / fortran_order / shape / trailing bytes / NaN / zero vector
    fs::path bad_path = fs::path(tmp_dir) / "bad.npy";
    write_bytes_mode(bad_path, make_npy_bytes(1, "{'descr': '<f8', 'fortran_order': False, 'shape': (1, 128), }", vals), 0600);
    assert(FaceEngine::load_embeddings(bad_path.string()).empty());

    write_bytes_mode(bad_path, make_npy_bytes(1, "{'descr': '<f4', 'fortran_order': True, 'shape': (1, 128), }", vals), 0600);
    assert(FaceEngine::load_embeddings(bad_path.string()).empty());

    write_bytes_mode(bad_path, make_npy_bytes(1, "{'descr': '<f4', 'fortran_order': False, 'shape': (1, 64), }", vals), 0600);
    assert(FaceEngine::load_embeddings(bad_path.string()).empty());

    std::string trailing = v2_data + "X";
    write_bytes_mode(bad_path, trailing, 0600);
    assert(FaceEngine::load_embeddings(bad_path.string()).empty());

    std::vector<float> nan_vals = vals;
    nan_vals[10] = std::numeric_limits<float>::quiet_NaN();
    write_bytes_mode(bad_path, make_npy_bytes(1, "{'descr': '<f4', 'fortran_order': False, 'shape': (1, 128), }", nan_vals), 0600);
    assert(FaceEngine::load_embeddings(bad_path.string()).empty());

    std::vector<float> zero_vals(128, 0.0f);
    write_bytes_mode(bad_path, make_npy_bytes(1, "{'descr': '<f4', 'fortran_order': False, 'shape': (1, 128), }", zero_vals), 0600);
    assert(FaceEngine::load_embeddings(bad_path.string()).empty());

    // Custom parent directory outside ~/.local/share/{linux,xfce}-face-unlock must not be silently chmod'd to 0700.
    fs::path custom_dir = fs::current_path() / "custom_public_emb_dir";
    fs::create_directories(custom_dir);
    assert(chmod(custom_dir.c_str(), 0755) == 0);
    std::string custom_emb = (custom_dir / "custom.npy").string();
    assert(FaceEngine::save_embeddings(custom_emb, samples));
    struct stat custom_dir_st{};
    assert(stat(custom_dir.c_str(), &custom_dir_st) == 0);
    assert((custom_dir_st.st_mode & 0777) == 0755);
    struct stat custom_file_st{};
    assert(stat(custom_emb.c_str(), &custom_file_st) == 0);
    assert((custom_file_st.st_mode & 0777) == 0600);

    // Exact app-data directory path itself must not cause its parent (~/.local/share) to be chmod'd 0700.
    fs::path fake_home = fs::current_path() / "fake_home_emb_boundary";
    fs::path share_dir = fake_home / ".local" / "share";
    fs::create_directories(share_dir);
    assert(chmod(share_dir.c_str(), 0755) == 0);
    {
        ScopedEnvVar home("HOME", fake_home.c_str());
        std::string exact_dir_file = (share_dir / "linux-face-unlock").string();
        assert(FaceEngine::save_embeddings(exact_dir_file, samples));
        struct stat share_st{};
        assert(stat(share_dir.c_str(), &share_st) == 0);
        assert((share_st.st_mode & 0777) == 0755);
        assert(FaceEngine::delete_embeddings(exact_dir_file));

        std::string inside_app_dir = (share_dir / "linux-face-unlock" / "user_embeddings.npy").string();
        assert(FaceEngine::save_embeddings(inside_app_dir, samples));
        struct stat app_dir_st{};
        assert(stat((share_dir / "linux-face-unlock").c_str(), &app_dir_st) == 0);
        assert((app_dir_st.st_mode & 0777) == 0700);
        assert(FaceEngine::delete_embeddings(inside_app_dir));
    }

    // Delete removes valid file idempotently
    assert(FaceEngine::delete_embeddings(emb_file));
    assert(!fs::exists(emb_file));
    assert(FaceEngine::delete_embeddings(emb_file));

    std::cout << "[PASS] Embeddings strict .npy v1/v2, symlink/perm/raw/NaN/zero rejection & delete\n";
}

int main() {
    ScopedTempDir sandbox;
    std::cout << "Running multi-DE & security regression test suite...\n";
    test_detection_xfce();
    test_detection_cinnamon();
    test_detection_mate();
    test_detection_generic_kde();
    test_profiles();
    test_config_json_auto_and_overrides();
    test_cwd_config_and_resources_ignored();
    test_embeddings_path_confinement();
    test_process_utils_no_shell();
    test_dbus_listener_query_command();
    test_config_defaults_and_paths();
    test_config_save_and_auto_preservation();
    test_config_validation_and_user_fallback();
    test_config_nan_and_corrupt_json_reset();
    test_atomic_write_hardening();
    test_instance_lockfile_security();
    test_camera_security_and_ambient();
    test_embeddings_atomic_save_load_delete();
    std::cout << "All multi-DE & security regression tests passed successfully!\n";
    return 0;
}
