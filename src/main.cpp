/**
 * @file main.cpp
 * @brief Main entrypoint and CLI driver for Linux Face Unlock (userspace-face-unlock).
 *
 * Licensed under the GNU General Public License v3.0.
 */

#include "daemon.hpp"
#include "camera_utils.hpp"
#include "face_engine.hpp"
#include "config.hpp"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <sys/file.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {

volatile sig_atomic_t g_enroll_stop = 0;

void enroll_signal_handler(int signum) {
    g_enroll_stop = signum;
}

bool proc_matches_uid(int pid, uid_t expected_uid) {
    std::ifstream status_f("/proc/" + std::to_string(pid) + "/status");
    if (!status_f.is_open()) {
        return false;
    }
    std::string line;
    while (std::getline(status_f, line)) {
        if (line.rfind("Uid:", 0) == 0) {
            std::istringstream iss(line.substr(4));
            unsigned long ruid = 0;
            if (iss >> ruid) {
                return static_cast<uid_t>(ruid) == expected_uid;
            }
            return false;
        }
    }
    return false;
}

bool proc_is_face_unlock(int pid) {
    std::ifstream cmd_f("/proc/" + std::to_string(pid) + "/cmdline", std::ios::binary);
    if (!cmd_f.is_open()) {
        return false;
    }
    std::string argv0;
    if (!std::getline(cmd_f, argv0, '\0')) {
        return false;
    }
    std::string base = fs::path(argv0).filename().string();
    return base == "linux-face-unlock";
}

} // namespace

static void print_usage(const char* prog_name) {
    std::cout << "Usage: " << prog_name << " [OPTION]\n"
              << "A lightweight userspace facial recognition convenience unlock tool for Linux desktops (XFCE, Cinnamon, MATE, KDE/freedesktop).\n\n"
              << "Options:\n"
              << "  --daemon         Run background screen monitoring daemon (default)\n"
              << "  --enroll         Interactively enroll facial templates from webcam\n"
              << "  --test           Run live camera and biometric recognition diagnostic\n"
              << "  --status         Display system configuration, hardware, and service status\n"
              << "  --config <path>  Specify custom path to config.json\n"
              << "  -v, --version    Show version and build details\n"
              << "  -h, --help       Display this help message and exit\n";
}

static int run_enroll(const AppConfig& config) {
    std::cout << "============================================================\n";
    std::cout << "  Linux Face Unlock - Biometric Face Enrollment Tool\n";
    std::cout << "============================================================\n";
    std::cout << "[NOTE] RGB facial recognition provides convenience unlock only\n"
              << "       and does NOT protect against photos or screens.\n\n";

    g_enroll_stop = 0;
    struct sigaction sa{};
    sa.sa_handler = enroll_signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    struct sigaction old_int{};
    struct sigaction old_term{};
    sigaction(SIGINT, &sa, &old_int);
    sigaction(SIGTERM, &sa, &old_term);

    auto restore_signals = [&]() {
        sigaction(SIGINT, &old_int, nullptr);
        sigaction(SIGTERM, &old_term, nullptr);
    };

    std::string det_path = config.resolve_model_path(config.biometrics.face_detection_model);
    std::string rec_path = config.resolve_model_path(config.biometrics.face_recognition_model);
    std::string emb_path = config.resolve_embeddings_path();

    std::unique_ptr<FaceEngine> engine;
    try {
        engine = std::make_unique<FaceEngine>(
            det_path,
            rec_path,
            config.camera.width,
            config.camera.height,
            config.biometrics.detection_threshold
        );
    } catch (const std::exception& e) {
        std::cerr << "[ERROR] Could not initialize FaceEngine: " << e.what() << "\n";
        restore_signals();
        return 1;
    }

    std::string device = resolve_camera_device(config.camera);
    std::cout << "[INFO] Opening camera (" << device << ")...\n";

    std::unique_ptr<cv::VideoCapture> cap;
    try {
        cap = open_camera_with_fallback(config.camera);
    } catch (const std::exception& e) {
        std::cerr << "[ERROR] Cannot open camera: " << e.what() << "\n";
        restore_signals();
        return 1;
    }

    int target_samples = config.biometrics.samples_to_enroll;
    if (target_samples < 3) target_samples = 5;

    std::cout << "[INFO] Please look directly at the webcam.\n";
    std::cout << "[INFO] Capturing " << target_samples << " facial variations (straight, slight left/right/up/down, 60s timeout)...\n\n";

    std::vector<cv::Mat> captured_embeddings;
    cv::Mat frame;
    auto start_time = std::chrono::steady_clock::now();
    constexpr double ENROLL_TIMEOUT_SECONDS = 60.0;
    constexpr double MIN_INTER_SAMPLE_SIMILARITY = 0.30;

    while (g_enroll_stop == 0 && static_cast<int>(captured_embeddings.size()) < target_samples) {
        double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start_time).count();
        if (elapsed >= ENROLL_TIMEOUT_SECONDS) {
            std::cerr << "\n[ERROR] Enrollment timed out after " << ENROLL_TIMEOUT_SECONDS << " seconds.\n";
            break;
        }

        if (!cap->read(frame) || frame.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }

        AmbientQuality q = check_ambient_quality(
            frame,
            config.biometrics.min_brightness,
            config.biometrics.min_sharpness_laplacian_var
        );
        if (!q.is_valid) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        cv::Mat faces;
        try {
            faces = engine->detect_faces(frame);
        } catch (const std::exception& e) {
            std::cerr << "[WARN] Detection error: " << e.what() << "\n";
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }

        if (!faces.empty() && faces.rows == 1 &&
            FaceEngine::is_face_size_valid(faces.row(0), frame.cols, frame.rows)) {
            cv::Mat emb;
            try {
                emb = engine->extract_embedding(frame, faces.row(0));
            } catch (const std::exception& e) {
                std::cerr << "[WARN] Embedding extraction error: " << e.what() << "\n";
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                continue;
            }
            if (!emb.empty()) {
                if (!captured_embeddings.empty()) {
                    double coherence = engine->compare_embedding(emb, captured_embeddings[0]);
                    if (coherence < MIN_INTER_SAMPLE_SIMILARITY) {
                        std::cout << "  [!] Sample rejected (low consistency: " << coherence
                                  << "); keep the same face centered.\n";
                        std::this_thread::sleep_for(std::chrono::milliseconds(150));
                        continue;
                    }
                }
                captured_embeddings.push_back(emb);
                std::cout << "  [+] Sample #" << captured_embeddings.size() << "/" << target_samples
                          << " captured (Brightness: " << static_cast<int>(q.brightness)
                          << ", Sharpness: " << static_cast<int>(q.sharpness) << ")\n";
                std::this_thread::sleep_for(std::chrono::milliseconds(400));
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    cap->release();
    restore_signals();

    if (g_enroll_stop != 0) {
        std::cerr << "\n[INFO] Enrollment cancelled by signal.\n";
        return 1;
    }
    if (static_cast<int>(captured_embeddings.size()) < target_samples) {
        std::cerr << "[ERROR] Incomplete enrollment (" << captured_embeddings.size()
                  << "/" << target_samples << " samples); templates were not saved.\n";
        return 1;
    }

    std::cout << "\n[INFO] Saving " << captured_embeddings.size() << " biometric templates to: " << emb_path << "...\n";
    if (FaceEngine::save_embeddings(emb_path, captured_embeddings)) {
        std::cout << "[SUCCESS] Facial template enrolled and secured (chmod 0600) successfully!\n";
        return 0;
    } else {
        std::cerr << "[ERROR] Failed to save embeddings file.\n";
        return 1;
    }
}

static int run_test(const AppConfig& config) {
    std::cout << "============================================================\n";
    std::cout << "  Linux Face Unlock - Live Diagnostic & Verification Test\n";
    std::cout << "============================================================\n";

    std::string det_path = config.resolve_model_path(config.biometrics.face_detection_model);
    std::string rec_path = config.resolve_model_path(config.biometrics.face_recognition_model);
    std::string emb_path = config.resolve_embeddings_path();

    std::unique_ptr<FaceEngine> engine;
    try {
        engine = std::make_unique<FaceEngine>(
            det_path,
            rec_path,
            config.camera.width,
            config.camera.height,
            config.biometrics.detection_threshold
        );
    } catch (const std::exception& e) {
        std::cerr << "[ERROR] Could not initialize FaceEngine: " << e.what() << "\n";
        return 1;
    }

    std::vector<cv::Mat> enrolled = FaceEngine::load_embeddings(emb_path);
    if (enrolled.empty()) {
        std::cerr << "[ERROR] No valid enrolled templates found at " << emb_path << ". Run --enroll first.\n";
        return 1;
    }
    std::cout << "[INFO] Loaded " << enrolled.size() << " enrolled templates.\n";

    std::string device = resolve_camera_device(config.camera);
    std::cout << "[INFO] Opening camera: " << device << "...\n";

    std::unique_ptr<cv::VideoCapture> cap;
    try {
        cap = open_camera_with_fallback(config.camera);
    } catch (const std::exception& e) {
        std::cerr << "[ERROR] Camera error: " << e.what() << "\n";
        return 1;
    }

    std::cout << "[INFO] Running 10-second live test (cosine threshold: "
              << config.biometrics.cosine_similarity_threshold << ")...\n";

    auto start = std::chrono::steady_clock::now();
    cv::Mat frame;

    while (std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() < 10.0) {
        if (!cap->read(frame) || frame.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            continue;
        }

        AmbientQuality q = check_ambient_quality(
            frame,
            config.biometrics.min_brightness,
            config.biometrics.min_sharpness_laplacian_var
        );

        cv::Mat faces;
        try {
            faces = engine->detect_faces(frame);
        } catch (const std::exception& e) {
            std::cerr << "\n[WARN] Detection error: " << e.what() << "\n";
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        if (!q.is_valid) {
            std::cout << "  [Frame] Poor quality: " << q.reason
                      << " (B: " << q.brightness << ", S: " << q.sharpness << ")\r" << std::flush;
        } else if (faces.empty()) {
            std::cout << "  [Frame] Quality OK (B: " << static_cast<int>(q.brightness)
                      << ", S: " << static_cast<int>(q.sharpness) << "), No face detected.       \r" << std::flush;
        } else if (faces.rows > 1) {
            std::cout << "  [Frame] Multiple faces detected (" << faces.rows
                      << "); only 1 face is accepted for unlock.      \r" << std::flush;
        } else if (!FaceEngine::is_face_size_valid(faces.row(0), frame.cols, frame.rows)) {
            std::cout << "  [Frame] Face too small / too far from camera.                           \r" << std::flush;
        } else {
            cv::Mat emb;
            try {
                emb = engine->extract_embedding(frame, faces.row(0));
            } catch (const std::exception& e) {
                std::cerr << "\n[WARN] Embedding error: " << e.what() << "\n";
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }
            double score = engine->compare_against_enrolled(emb, enrolled);
            std::string match_str = (score >= config.biometrics.cosine_similarity_threshold) ? "[MATCH!]" : "[NO MATCH]";
            std::cout << "  " << match_str << " Score: " << score << " (Faces: " << faces.rows
                      << ", B: " << static_cast<int>(q.brightness) << ", S: " << static_cast<int>(q.sharpness) << ")    \n";
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    cap->release();
    std::cout << "\n[INFO] Diagnostic test complete.\n";
    return 0;
}

static int run_status(const AppConfig& config) {
    std::cout << "============================================================\n";
    std::cout << "  Linux Face Unlock - System Diagnostics & Status\n";
    std::cout << "============================================================\n";

    // 1. Desktop Environment & Lock Integration
    std::string detected_de = AppConfig::detect_desktop_environment();
    std::cout << "[*] Desktop Environment:\n"
              << "    Configured Profile:   " << config.desktop_environment << "\n"
              << "    Detected Session:     " << detected_de << "\n"
              << "    D-Bus ScreenSaver:    " << config.unlock.screensaver_dbus_dest << "\n"
              << "    Primary Command:      ";
    for (const auto& token : config.unlock.primary_command) {
        std::cout << token << " ";
    }
    std::cout << "\n    Fallback Command:     ";
    for (const auto& token : config.unlock.fallback_command) {
        std::cout << token << " ";
    }
    std::cout << "\n\n";

    // 2. Camera Configuration
    std::error_code ec;
    std::string primary_cam = config.camera.primary_device;
    std::string fallback_cam = config.camera.fallback_device;
    bool prim_exists = !primary_cam.empty() && fs::exists(primary_cam, ec) && !ec;
    ec.clear();
    bool fall_exists = !fallback_cam.empty() && fs::exists(fallback_cam, ec) && !ec;
    ec.clear();

    std::cout << "[*] Camera Configuration:\n"
              << "    Primary Device:       " << primary_cam << (prim_exists ? " [FOUND]" : " [NOT FOUND]") << "\n"
              << "    Fallback Device:      " << fallback_cam << (fall_exists ? " [FOUND]" : " [NOT FOUND]") << "\n"
              << "    Resolution / FPS:     " << config.camera.width << "x" << config.camera.height
              << " @ " << config.camera.fps << " FPS (" << config.camera.fourcc << ")\n\n";

    // 3. Neural Network Models
    std::string det_path = config.resolve_model_path(config.biometrics.face_detection_model);
    std::string rec_path = config.resolve_model_path(config.biometrics.face_recognition_model);
    bool det_found = !det_path.empty() && fs::is_regular_file(det_path, ec) && !ec;
    ec.clear();
    bool rec_found = !rec_path.empty() && fs::is_regular_file(rec_path, ec) && !ec;
    ec.clear();

    std::cout << "[*] Neural Network Models:\n"
              << "    Detection (YuNet):    " << det_path << (det_found ? " [OK]" : " [MISSING - run setup.sh]") << "\n"
              << "    Recognition (SFace):  " << rec_path << (rec_found ? " [OK]" : " [MISSING - run setup.sh]") << "\n\n";

    // 4. Biometric Enrolled Templates
    std::string emb_path = config.resolve_embeddings_path();
    std::vector<cv::Mat> enrolled = FaceEngine::load_embeddings(emb_path);

    std::cout << "[*] Biometric Enrollment:\n"
              << "    Template Path:        " << emb_path << "\n";
    if (enrolled.empty()) {
        std::cout << "    Enrollment Status:    [NOT ENROLLED] Run 'linux-face-unlock --enroll' first.\n\n";
    } else {
        std::cout << "    Enrollment Status:    [ENROLLED] (" << enrolled.size() << " face templates loaded)\n\n";
    }

    // 5. Background Daemon Status (verified via flock + UID + cmdline argv[0])
    std::cout << "[*] Daemon Service Status:\n";
    bool daemon_running = false;
    int pid = -1;
    std::string lock_path;
    int lock_fd = open_instance_lockfile(false, &lock_path);
    if (lock_fd >= 0) {
        if (flock(lock_fd, LOCK_EX | LOCK_NB) < 0 && (errno == EWOULDBLOCK || errno == EAGAIN)) {
            char buf[32]{};
            ssize_t n = read(lock_fd, buf, sizeof(buf) - 1);
            if (n > 0) {
                try {
                    int parsed_pid = std::stoi(std::string(buf, static_cast<size_t>(n)));
                    if (parsed_pid > 0 && proc_matches_uid(parsed_pid, getuid()) && proc_is_face_unlock(parsed_pid)) {
                        pid = parsed_pid;
                        daemon_running = true;
                    }
                } catch (...) {
                }
            }
        } else {
            flock(lock_fd, LOCK_UN);
        }
        close(lock_fd);
    }

    if (daemon_running) {
        std::cout << "    Active Daemon:        [RUNNING] (PID: " << pid << ")\n";
    } else {
        std::cout << "    Active Daemon:        [STOPPED] (Start with 'systemctl --user start linux-face-unlock.service')\n";
    }

    std::cout << "============================================================\n";
    return 0;
}

int main(int argc, char* argv[]) {
    // Enable line-buffered stdout and unbuffered stderr for real-time journalctl logging
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);

    std::string config_path;
    enum class Mode { Daemon, Enroll, Test, ShowStatus, Help, Version } mode = Mode::Daemon;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--daemon") {
            mode = Mode::Daemon;
        } else if (arg == "--enroll") {
            mode = Mode::Enroll;
        } else if (arg == "--test") {
            mode = Mode::Test;
        } else if (arg == "--status") {
            mode = Mode::ShowStatus;
        } else if (arg == "-h" || arg == "--help") {
            mode = Mode::Help;
        } else if (arg == "-v" || arg == "--version") {
            mode = Mode::Version;
        } else if (arg == "--config") {
            if (i + 1 >= argc) {
                std::cerr << "Option '--config' requires a path argument.\n";
                print_usage(argv[0]);
                return 1;
            }
            config_path = argv[++i];
        } else {
            std::cerr << "Unknown option: " << arg << "\n";
            print_usage(argv[0]);
            return 1;
        }
    }

    if (mode == Mode::Help) {
        print_usage(argv[0]);
        return 0;
    }

    if (mode == Mode::Version) {
        std::cout << "linux-face-unlock 1.0.0 (C++17 native userspace edition)\n"
                  << "OpenCV Version: " << CV_VERSION << "\n"
                  << "GPLv3 License - Community Edition\n";
        return 0;
    }

    if (mode == Mode::Daemon) {
        LinuxFaceUnlockDaemon daemon(config_path);
        return daemon.run() ? 0 : 1;
    }

    AppConfig config;
    if (!config.load(config_path)) {
        if (!config_path.empty()) {
            std::cerr << "[ERROR] Failed to load specified config file: " << config_path << "\n";
            return 1;
        }
        std::cerr << "[WARN] Config loading failed; continuing with built-in defaults.\n";
    }

    if (mode == Mode::Enroll) {
        return run_enroll(config);
    } else if (mode == Mode::Test) {
        return run_test(config);
    } else {
        return run_status(config);
    }
}
