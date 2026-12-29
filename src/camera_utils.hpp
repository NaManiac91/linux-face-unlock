/**
 * @file camera_utils.hpp
 * @brief V4L2 camera acquisition and ambient quality validation helpers.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#ifndef CAMERA_UTILS_HPP
#define CAMERA_UTILS_HPP

#include "config.hpp"

#include <string>
#include <vector>
#include <memory>
#include <opencv2/core.hpp>
#include <opencv2/videoio.hpp>

struct CameraDeviceInfo {
    std::string path;
    std::string display_name;
};

struct AmbientQuality {
    bool is_valid = false;
    float brightness = 0.0f;
    float sharpness = 0.0f;
    std::string reason;
};

/**
 * @brief Parses numeric suffix from a video device filename (e.g., "video12" -> 12), or -1 if invalid.
 */
int parse_video_device_index(const std::string& filename);

/**
 * @brief Enumerates available V4L2 /dev/video* character devices sorted by index.
 */
std::vector<CameraDeviceInfo> list_camera_devices();

/**
 * @brief Resolves best available camera device node (/dev/videoX or /dev/v4l/by-id).
 */
std::string resolve_camera_device(const CameraConfig& cfg);

/**
 * @brief Opens V4L2 camera with specified resolution, framerate, and pixel format.
 * Sets buffer size to 1 to guarantee zero frame lag.
 */
std::unique_ptr<cv::VideoCapture> open_camera(
    const std::string& device_path,
    int width = 640,
    int height = 480,
    int fps = 30,
    const std::string& fourcc = "MJPG"
);

/**
 * @brief Opens camera with automatic fallback to fallback_device if primary fails.
 */
std::unique_ptr<cv::VideoCapture> open_camera_with_fallback(
    const CameraConfig& cfg
);

/**
 * @brief Analyzes frame for minimum ambient brightness and Laplacian sharpness.
 */
AmbientQuality check_ambient_quality(
    const cv::Mat& frame,
    float min_brightness = 30.0f,
    float min_sharpness = 45.0f
);

#endif // CAMERA_UTILS_HPP
