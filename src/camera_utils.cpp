/**
 * @file camera_utils.cpp
 * @brief Implementation of V4L2-only camera opening and ambient frame validation.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#include "camera_utils.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <utility>
#include <opencv2/imgproc.hpp>

namespace fs = std::filesystem;

namespace {

bool is_valid_fourcc(const std::string& fourcc) {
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

bool is_valid_camera_node(const std::string& device_path, fs::path* canonical_out = nullptr) {
    if (device_path.empty() || device_path.find('\0') != std::string::npos) {
        return false;
    }
    std::error_code ec;
    if (!fs::exists(device_path, ec) || ec) {
        return false;
    }
    fs::path canonical = fs::canonical(device_path, ec);
    if (ec) {
        return false;
    }
    std::string canon_str = canonical.string();
    if (canon_str.rfind("/dev/", 0) != 0) {
        return false;
    }
    if (!fs::is_character_file(canonical, ec) || ec) {
        return false;
    }
    if (canonical_out) {
        *canonical_out = std::move(canonical);
    }
    return true;
}

} // namespace

int parse_video_device_index(const std::string& filename) {
    constexpr const char* prefix = "video";
    if (filename.rfind(prefix, 0) != 0 || filename.size() <= 5) {
        return -1;
    }
    for (size_t i = 5; i < filename.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(filename[i]))) {
            return -1;
        }
    }
    try {
        return std::stoi(filename.substr(5));
    } catch (...) {
        return -1;
    }
}

std::vector<CameraDeviceInfo> list_camera_devices() {
    std::vector<std::pair<int, CameraDeviceInfo>> found;
    std::error_code ec;

    if (!fs::exists("/dev", ec) || ec) {
        return {};
    }

    for (const auto& entry : fs::directory_iterator("/dev", fs::directory_options::skip_permission_denied, ec)) {
        if (ec) {
            break;
        }
        std::string name = entry.path().filename().string();
        int idx = parse_video_device_index(name);
        if (idx < 0) {
            continue;
        }

        std::error_code status_ec;
        if (!fs::is_character_file(entry.status(status_ec)) || status_ec) {
            continue;
        }

        CameraDeviceInfo info;
        info.path = entry.path().string();
        info.display_name = info.path;

        // Enrich label from sysfs if available
        std::string sysfs_name_path = "/sys/class/video4linux/" + name + "/name";
        std::ifstream name_file(sysfs_name_path);
        std::string card_name;
        if (name_file.is_open() && std::getline(name_file, card_name)) {
            while (!card_name.empty() && std::isspace(static_cast<unsigned char>(card_name.back()))) {
                card_name.pop_back();
            }
            if (!card_name.empty()) {
                info.display_name = info.path + " — " + card_name;
            }
        }

        found.emplace_back(idx, std::move(info));
    }

    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) {
        return a.first < b.first;
    });

    std::vector<CameraDeviceInfo> devices;
    devices.reserve(found.size());
    for (auto& item : found) {
        devices.push_back(std::move(item.second));
    }
    return devices;
}

std::string resolve_camera_device(const CameraConfig& cfg) {
    if (is_valid_camera_node(cfg.primary_device)) {
        return cfg.primary_device;
    }

    if (is_valid_camera_node(cfg.fallback_device)) {
        return cfg.fallback_device;
    }

    if (is_valid_camera_node("/dev/video0")) {
        return "/dev/video0";
    }

    // Search /dev/v4l/by-id directory (skip broken symlinks and non-character targets)
    std::error_code ec;
    const std::string by_id_dir = "/dev/v4l/by-id";
    if (fs::exists(by_id_dir, ec) && !ec) {
        for (const auto& entry : fs::directory_iterator(by_id_dir, fs::directory_options::skip_permission_denied, ec)) {
            if (ec) break;
            if (is_valid_camera_node(entry.path().string())) {
                return entry.path().string();
            }
        }
    }

    return "/dev/video0";
}

std::unique_ptr<cv::VideoCapture> open_camera(
    const std::string& device_path,
    int width,
    int height,
    int fps,
    const std::string& fourcc
) {
    fs::path canonical;
    if (!is_valid_camera_node(device_path, &canonical)) {
        throw std::runtime_error("Camera device is missing or not a V4L2 character device under /dev/: " + device_path);
    }

    auto cap = std::make_unique<cv::VideoCapture>();
    bool opened = false;

    // 1. V4L2 with canonical device path (no auto/FFmpeg/GStreamer fallback to prevent reading regular files)
    if (cap->open(canonical.string(), cv::CAP_V4L2)) {
        opened = true;
    } else if (canonical.parent_path() == "/dev") {
        // 2. V4L2 with strict numeric index (e.g. /dev/video0 -> 0)
        int idx = parse_video_device_index(canonical.filename().string());
        if (idx >= 0 && cap->open(idx, cv::CAP_V4L2)) {
            opened = true;
        }
    }

    if (!opened) {
        throw std::runtime_error("Could not open V4L2 camera device at: " + canonical.string());
    }

    // Set FourCC only if strictly 4 ASCII alphanumeric characters
    if (is_valid_fourcc(fourcc)) {
        cap->set(cv::CAP_PROP_FOURCC, cv::VideoWriter::fourcc(
            fourcc[0], fourcc[1], fourcc[2], fourcc[3]
        ));
    }

    cap->set(cv::CAP_PROP_FRAME_WIDTH, width);
    cap->set(cv::CAP_PROP_FRAME_HEIGHT, height);
    cap->set(cv::CAP_PROP_FPS, fps);
    // Request single-frame buffer to prevent old frame buffering
    cap->set(cv::CAP_PROP_BUFFERSIZE, 1);

    // Warm-up discard first 2 frames for auto-exposure stabilization
    cv::Mat dummy;
    for (int i = 0; i < 2; ++i) {
        cap->read(dummy);
    }

    return cap;
}

std::unique_ptr<cv::VideoCapture> open_camera_with_fallback(const CameraConfig& cfg) {
    std::string primary = resolve_camera_device(cfg);
    try {
        return open_camera(primary, cfg.width, cfg.height, cfg.fps, cfg.fourcc);
    } catch (const std::exception& e) {
        if (!cfg.fallback_device.empty() && cfg.fallback_device != primary &&
            is_valid_camera_node(cfg.fallback_device)) {
            std::cerr << "[WARN] Primary camera (" << primary << ") failed: " << e.what()
                      << ". Trying fallback camera (" << cfg.fallback_device << ")...\n";
            return open_camera(cfg.fallback_device, cfg.width, cfg.height, cfg.fps, cfg.fourcc);
        }
        throw;
    }
}

AmbientQuality check_ambient_quality(
    const cv::Mat& frame,
    float min_brightness,
    float min_sharpness
) {
    AmbientQuality q;
    if (frame.empty()) {
        q.is_valid = false;
        q.reason = "Empty frame";
        return q;
    }

    if (frame.depth() != CV_8U) {
        q.is_valid = false;
        q.reason = "Unsupported frame bit depth";
        return q;
    }

    // Convert to single-channel 8-bit grayscale safely
    cv::Mat gray;
    switch (frame.channels()) {
        case 1:
            gray = frame;
            break;
        case 2:
            cv::extractChannel(frame, gray, 0);
            break;
        case 3:
            cv::cvtColor(frame, gray, cv::COLOR_BGR2GRAY);
            break;
        case 4:
            cv::cvtColor(frame, gray, cv::COLOR_BGRA2GRAY);
            break;
        default:
            q.is_valid = false;
            q.reason = "Unsupported frame channel count";
            return q;
    }

    // Calculate mean pixel brightness
    cv::Scalar mean_val = cv::mean(gray);
    q.brightness = static_cast<float>(mean_val[0]);

    if (q.brightness < min_brightness) {
        q.is_valid = false;
        q.reason = "Lighting too dark";
        return q;
    }

    // Calculate focus sharpness via Laplacian variance
    cv::Mat laplacian;
    cv::Laplacian(gray, laplacian, CV_64F);
    cv::Scalar mean_lap, stddev_lap;
    cv::meanStdDev(laplacian, mean_lap, stddev_lap);
    q.sharpness = static_cast<float>(stddev_lap[0] * stddev_lap[0]);

    if (q.sharpness < min_sharpness) {
        q.is_valid = false;
        q.reason = "Frame blurry or out of focus";
        return q;
    }

    q.is_valid = true;
    q.reason = "OK";
    return q;
}
