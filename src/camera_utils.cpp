/**
 * @file camera_utils.cpp
 * @brief Implementation of camera opening and ambient frame validation.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#include "camera_utils.hpp"

#include <iostream>
#include <fstream>
#include <filesystem>
#include <algorithm>
#include <cctype>
#include <utility>
#include <opencv2/imgproc.hpp>

namespace fs = std::filesystem;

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

    if (!fs::exists("/dev", ec)) {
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
    std::error_code ec;
    if (!cfg.primary_device.empty() && fs::exists(cfg.primary_device, ec)) {
        return cfg.primary_device;
    }

    // Check fallback device
    if (!cfg.fallback_device.empty() && fs::exists(cfg.fallback_device, ec)) {
        return cfg.fallback_device;
    }

    // Check default /dev/video0
    if (fs::exists("/dev/video0", ec)) {
        return "/dev/video0";
    }

    // Search /dev/v4l/by-id directory
    const std::string by_id_dir = "/dev/v4l/by-id";
    if (fs::exists(by_id_dir, ec)) {
        for (const auto& entry : fs::directory_iterator(by_id_dir, fs::directory_options::skip_permission_denied, ec)) {
            if (ec) break;
            std::error_code st_ec;
            auto status = entry.symlink_status(st_ec);
            if (!st_ec && (fs::is_character_file(status) || fs::is_symlink(status))) {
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
    if (!fs::exists(device_path)) {
        throw std::runtime_error("Camera device does not exist: " + device_path);
    }

    auto cap = std::make_unique<cv::VideoCapture>();

    bool opened = false;
    // 1. Try V4L2 with explicit string path
    if (cap->open(device_path, cv::CAP_V4L2)) {
        opened = true;
    } else if (device_path.rfind("/dev/video", 0) == 0) {
        // 2. Try V4L2 with numeric index (e.g. /dev/video0 -> 0)
        try {
            int idx = std::stoi(device_path.substr(10));
            if (cap->open(idx, cv::CAP_V4L2)) {
                opened = true;
            }
        } catch (...) {}
    }

    // 3. Fallback to default auto backend
    if (!opened && !cap->open(device_path)) {
        throw std::runtime_error("Could not open camera device at: " + device_path);
    }

    // Set FourCC if requested (e.g. MJPG)
    if (fourcc.length() == 4) {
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
        if (!cfg.fallback_device.empty() && cfg.fallback_device != primary && fs::exists(cfg.fallback_device)) {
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

    // Convert to grayscale for metrics
    cv::Mat gray;
    if (frame.channels() == 3) {
        cv::cvtColor(frame, gray, cv::COLOR_BGR2GRAY);
    } else {
        gray = frame;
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
