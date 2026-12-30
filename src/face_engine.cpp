/**
 * @file face_engine.cpp
 * @brief Implementation of OpenCV Zoo YuNet detection and SFace recognition pipeline.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#include "face_engine.hpp"
#include "config.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <iostream>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>
#include <opencv2/dnn.hpp>
#include <opencv2/imgproc.hpp>

namespace fs = std::filesystem;

namespace {

constexpr size_t EMBEDDING_DIMS = 128;
constexpr size_t MAX_EMBEDDINGS_COUNT = 64;
constexpr size_t MAX_EMBEDDINGS_FILE_BYTES = 1024 * 1024;  // 1 MiB cap
constexpr size_t MAX_NPY_HEADER_LEN = 65536;

// Assumes standard Linux V4L2 layout: 1-ch grayscale, 2-ch YUY2, 3-ch BGR, 4-ch BGRA.
cv::Mat ensure_bgr_u8(const cv::Mat& frame) {
    if (frame.empty() || frame.dims != 2 || frame.depth() != CV_8U) {
        return cv::Mat();
    }
    cv::Mat bgr;
    switch (frame.channels()) {
        case 3:
            return frame;
        case 1:
            cv::cvtColor(frame, bgr, cv::COLOR_GRAY2BGR);
            return bgr;
        case 2:
            if ((frame.cols & 1) != 0) {
                return cv::Mat();
            }
            cv::cvtColor(frame, bgr, cv::COLOR_YUV2BGR_YUY2);
            return bgr;
        case 4:
            cv::cvtColor(frame, bgr, cv::COLOR_BGRA2BGR);
            return bgr;
        default:
            return cv::Mat();
    }
}

bool is_dedicated_app_data_dir(const std::string& filepath) {
    std::string home;
    if (const char* env_home = std::getenv("HOME"); env_home && env_home[0] != '\0') {
        home = env_home;
    } else if (struct passwd* pw = getpwuid(getuid()); pw && pw->pw_dir && pw->pw_dir[0] != '\0') {
        home = pw->pw_dir;
    }
    if (home.empty()) {
        return false;
    }
    std::error_code ec;
    fs::path target_norm = fs::weakly_canonical(filepath, ec);
    if (ec) {
        return false;
    }
    for (const char* rel : {"/.local/share/linux-face-unlock", "/.local/share/xfce-face-unlock"}) {
        fs::path app_dir = fs::weakly_canonical(home + rel, ec);
        if (!ec) {
            auto t_it = target_norm.begin();
            auto a_it = app_dir.begin();
            bool within = true;
            for (; a_it != app_dir.end(); ++a_it, ++t_it) {
                if (t_it == target_norm.end() || *t_it != *a_it) {
                    within = false;
                    break;
                }
            }
            if (within && t_it != target_norm.end()) {
                return true;
            }
        }
        ec.clear();
    }
    return false;
}

uint16_t read_u16_le(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t read_u32_le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

void skip_ws(const std::string& s, size_t& pos) {
    while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\r' || s[pos] == '\n')) {
        ++pos;
    }
}

bool parse_quoted_str(const std::string& s, size_t& pos, std::string& out) {
    skip_ws(s, pos);
    if (pos >= s.size() || (s[pos] != '\'' && s[pos] != '"')) {
        return false;
    }
    char quote = s[pos++];
    out.clear();
    while (pos < s.size() && s[pos] != quote) {
        if (static_cast<unsigned char>(s[pos]) < 0x20) {
            return false;
        }
        out.push_back(s[pos++]);
    }
    if (pos >= s.size() || s[pos] != quote) {
        return false;
    }
    ++pos;
    return true;
}

bool parse_uint(const std::string& s, size_t& pos, size_t& out) {
    skip_ws(s, pos);
    if (pos >= s.size() || !std::isdigit(static_cast<unsigned char>(s[pos]))) {
        return false;
    }
    size_t val = 0;
    while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) {
        size_t digit = static_cast<size_t>(s[pos++] - '0');
        if (val > (MAX_EMBEDDINGS_FILE_BYTES - digit) / 10) {
            return false;
        }
        val = val * 10 + digit;
    }
    out = val;
    return true;
}

bool parse_npy_header(const std::string& header, size_t& out_rows) {
    size_t pos = 0;
    skip_ws(header, pos);
    if (pos >= header.size() || header[pos++] != '{') {
        return false;
    }

    bool has_descr = false;
    bool has_fortran = false;
    bool has_shape = false;
    size_t rows = 0;

    while (true) {
        skip_ws(header, pos);
        if (pos >= header.size()) {
            return false;
        }
        if (header[pos] == '}') {
            ++pos;
            break;
        }

        std::string key;
        if (!parse_quoted_str(header, pos, key)) {
            return false;
        }
        skip_ws(header, pos);
        if (pos >= header.size() || header[pos++] != ':') {
            return false;
        }
        skip_ws(header, pos);

        if (key == "descr") {
            if (has_descr) return false;
            std::string descr;
            if (!parse_quoted_str(header, pos, descr) || descr != "<f4") {
                return false;
            }
            has_descr = true;
        } else if (key == "fortran_order") {
            if (has_fortran) return false;
            if (header.compare(pos, 5, "False") != 0) {
                return false;
            }
            pos += 5;
            has_fortran = true;
        } else if (key == "shape") {
            if (has_shape) return false;
            if (pos >= header.size() || header[pos++] != '(') {
                return false;
            }
            size_t cols = 0;
            if (!parse_uint(header, pos, rows)) {
                return false;
            }
            skip_ws(header, pos);
            if (pos >= header.size() || header[pos++] != ',') {
                return false;
            }
            if (!parse_uint(header, pos, cols) || cols != EMBEDDING_DIMS) {
                return false;
            }
            skip_ws(header, pos);
            if (pos < header.size() && header[pos] == ',') {
                ++pos;
                skip_ws(header, pos);
            }
            if (pos >= header.size() || header[pos++] != ')') {
                return false;
            }
            has_shape = true;
        } else {
            return false;
        }

        skip_ws(header, pos);
        if (pos >= header.size()) {
            return false;
        }
        if (header[pos] == ',') {
            ++pos;
            continue;
        }
        if (header[pos] == '}') {
            ++pos;
            break;
        }
        return false;
    }

    skip_ws(header, pos);
    if (pos != header.size()) {
        return false;
    }
    if (!has_descr || !has_fortran || !has_shape) {
        return false;
    }
    if (rows == 0 || rows > MAX_EMBEDDINGS_COUNT) {
        return false;
    }

    out_rows = rows;
    return true;
}

} // namespace

FaceEngine::FaceEngine(
    const std::string& detection_model_path,
    const std::string& recognition_model_path,
    int input_width,
    int input_height,
    float score_threshold,
    float nms_threshold,
    int top_k
) : current_input_size_(input_width, input_height) {
    std::error_code ec;
    if (detection_model_path.empty() || !fs::is_regular_file(detection_model_path, ec) || ec) {
        throw std::runtime_error("Face detection model file not found: " + detection_model_path);
    }
    ec.clear();
    if (recognition_model_path.empty() || !fs::is_regular_file(recognition_model_path, ec) || ec) {
        throw std::runtime_error("Face recognition model file not found: " + recognition_model_path);
    }

    detector_ = cv::FaceDetectorYN::create(
        detection_model_path,
        "",
        current_input_size_,
        score_threshold,
        nms_threshold,
        top_k
    );
    if (!detector_) {
        throw std::runtime_error("Failed to initialize FaceDetectorYN from: " + detection_model_path);
    }

    recognizer_ = cv::FaceRecognizerSF::create(recognition_model_path, "");
    if (!recognizer_) {
        throw std::runtime_error("Failed to initialize FaceRecognizerSF from: " + recognition_model_path);
    }
}

bool FaceEngine::is_face_size_valid(const cv::Mat& face_row, int frame_width, int frame_height) {
    if (face_row.empty() || face_row.cols < 4 || frame_width <= 0 || frame_height <= 0) {
        return false;
    }
    if (face_row.depth() != CV_32F) {
        return false;
    }
    float w = face_row.at<float>(0, 2);
    float h = face_row.at<float>(0, 3);
    if (!std::isfinite(w) || !std::isfinite(h)) {
        return false;
    }
    float min_dim = std::max(48.0f, 0.12f * static_cast<float>(std::min(frame_width, frame_height)));
    return (w >= min_dim && h >= min_dim);
}

bool FaceEngine::is_embedding_valid(const cv::Mat& emb) {
    if (emb.empty() || emb.type() != CV_32F || emb.total() != EMBEDDING_DIMS) {
        return false;
    }
    cv::Mat cont = emb.isContinuous() ? emb : emb.clone();
    const float* ptr = cont.ptr<float>();
    double norm_sq = 0.0;
    for (size_t i = 0; i < EMBEDDING_DIMS; ++i) {
        if (!std::isfinite(ptr[i])) {
            return false;
        }
        norm_sq += static_cast<double>(ptr[i]) * static_cast<double>(ptr[i]);
    }
    return std::isfinite(norm_sq) && norm_sq > 1e-12;
}

cv::Mat FaceEngine::detect_faces(const cv::Mat& frame) {
    cv::Mat bgr = ensure_bgr_u8(frame);
    if (bgr.empty()) {
        return cv::Mat();
    }

    // Update input size if frame dimensions changed
    cv::Size frame_size(bgr.cols, bgr.rows);
    if (frame_size != current_input_size_) {
        current_input_size_ = frame_size;
        detector_->setInputSize(current_input_size_);
    }

    cv::Mat faces;
    detector_->detect(bgr, faces);
    return faces;
}

cv::Mat FaceEngine::extract_embedding(const cv::Mat& frame, const cv::Mat& face_row) {
    cv::Mat bgr = ensure_bgr_u8(frame);
    if (bgr.empty() || face_row.empty()) {
        return cv::Mat();
    }

    cv::Mat aligned_face;
    recognizer_->alignCrop(bgr, face_row, aligned_face);

    cv::Mat feature;
    recognizer_->feature(aligned_face, feature);
    cv::Mat cloned = feature.clone();
    if (!is_embedding_valid(cloned)) {
        return cv::Mat();
    }
    return cloned;
}

double FaceEngine::compare_embedding(const cv::Mat& emb1, const cv::Mat& emb2) const {
    if (!is_embedding_valid(emb1) || !is_embedding_valid(emb2)) {
        return 0.0;
    }
    double score = recognizer_->match(emb1, emb2, cv::FaceRecognizerSF::FR_COSINE);
    if (!std::isfinite(score)) {
        return 0.0;
    }
    return score;
}

double FaceEngine::compare_against_enrolled(
    const cv::Mat& query_embedding,
    const std::vector<cv::Mat>& enrolled_embeddings
) const {
    if (!is_embedding_valid(query_embedding) || enrolled_embeddings.empty()) {
        return 0.0;
    }

    double max_similarity = 0.0;
    for (const auto& enrolled : enrolled_embeddings) {
        double score = compare_embedding(query_embedding, enrolled);
        if (score > max_similarity) {
            max_similarity = score;
        }
    }
    return max_similarity;
}

std::vector<cv::Mat> FaceEngine::load_embeddings(const std::string& filepath) {
    std::vector<cv::Mat> embeddings;
    if (filepath.empty() || filepath.find('\0') != std::string::npos) {
        return embeddings;
    }

    int fd = open(filepath.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        if (errno != ENOENT) {
            std::cerr << "[ERROR] Cannot open embeddings file safely '" << filepath
                      << "': " << std::strerror(errno) << "\n";
        }
        return embeddings;
    }

    struct stat st{};
    if (fstat(fd, &st) != 0) {
        std::cerr << "[ERROR] fstat failed on embeddings file: " << filepath << "\n";
        close(fd);
        return embeddings;
    }
    if (!S_ISREG(st.st_mode)) {
        std::cerr << "[ERROR] Embeddings path is not a regular file: " << filepath << "\n";
        close(fd);
        return embeddings;
    }
    if (st.st_uid != getuid()) {
        std::cerr << "[ERROR] Embeddings file is not owned by the current user: " << filepath << "\n";
        close(fd);
        return embeddings;
    }
    if ((st.st_mode & 0077) != 0) {
        std::cerr << "[ERROR] Embeddings file has insecure permissions (expected 0600): " << filepath << "\n";
        close(fd);
        return embeddings;
    }
    if (st.st_size < 10 || static_cast<size_t>(st.st_size) > MAX_EMBEDDINGS_FILE_BYTES) {
        std::cerr << "[ERROR] Embeddings file size out of allowed bounds: " << filepath << "\n";
        close(fd);
        return embeddings;
    }

    size_t expected_size = static_cast<size_t>(st.st_size);
    std::vector<uint8_t> raw(expected_size);
    size_t total_read = 0;
    while (total_read < expected_size) {
        ssize_t n = read(fd, raw.data() + total_read, expected_size - total_read);
        if (n > 0) {
            total_read += static_cast<size_t>(n);
        } else if (n == 0) {
            break;
        } else if (errno == EINTR) {
            continue;
        } else {
            std::cerr << "[ERROR] Error reading embeddings file: " << std::strerror(errno) << "\n";
            close(fd);
            return embeddings;
        }
    }

    uint8_t extra = 0;
    ssize_t extra_n = read(fd, &extra, 1);
    close(fd);
    if (total_read != expected_size || extra_n > 0) {
        std::cerr << "[ERROR] Embeddings file changed size during read: " << filepath << "\n";
        return embeddings;
    }

    // Strict NumPy .npy magic & version check (v1.0, v2.0, v3.0; no raw binary fallback)
    if (std::memcmp(raw.data(), "\x93NUMPY", 6) != 0) {
        std::cerr << "[ERROR] Invalid embeddings format (expected NumPy .npy): " << filepath << "\n";
        return embeddings;
    }
    uint8_t major = raw[6];
    uint8_t minor = raw[7];
    if ((major != 1 && major != 2 && major != 3) || minor != 0) {
        std::cerr << "[ERROR] Unsupported .npy version (" << static_cast<int>(major)
                  << "." << static_cast<int>(minor) << "): " << filepath << "\n";
        return embeddings;
    }

    size_t header_offset = 0;
    size_t header_len = 0;
    if (major == 1) {
        header_offset = 10;
        header_len = read_u16_le(raw.data() + 8);
    } else {
        if (raw.size() < 12) {
            std::cerr << "[ERROR] Truncated .npy v2/v3 header: " << filepath << "\n";
            return embeddings;
        }
        header_offset = 12;
        header_len = read_u32_le(raw.data() + 8);
    }

    if (header_len == 0 || header_len > MAX_NPY_HEADER_LEN ||
        header_offset + header_len > raw.size()) {
        std::cerr << "[ERROR] Invalid .npy header length: " << filepath << "\n";
        return embeddings;
    }

    std::string header_str(reinterpret_cast<const char*>(raw.data() + header_offset), header_len);
    size_t num_rows = 0;
    if (!parse_npy_header(header_str, num_rows)) {
        std::cerr << "[ERROR] Invalid .npy header metadata (expected <f4, C-order, shape (N, 128)): "
                  << filepath << "\n";
        return embeddings;
    }

    size_t payload_offset = header_offset + header_len;
    size_t expected_payload_bytes = num_rows * EMBEDDING_DIMS * sizeof(float);
    if (raw.size() - payload_offset != expected_payload_bytes) {
        std::cerr << "[ERROR] .npy payload size mismatch: " << filepath << "\n";
        return embeddings;
    }

    embeddings.reserve(num_rows);
    for (size_t i = 0; i < num_rows; ++i) {
        cv::Mat mat(1, static_cast<int>(EMBEDDING_DIMS), CV_32F);
        std::memcpy(
            mat.ptr<float>(),
            raw.data() + payload_offset + i * EMBEDDING_DIMS * sizeof(float),
            EMBEDDING_DIMS * sizeof(float)
        );
        if (!is_embedding_valid(mat)) {
            std::cerr << "[ERROR] Embeddings file contains non-finite or zero vector: " << filepath << "\n";
            embeddings.clear();
            return embeddings;
        }
        embeddings.push_back(std::move(mat));
    }

    return embeddings;
}

bool FaceEngine::save_embeddings(const std::string& filepath, const std::vector<cv::Mat>& embeddings) {
    if (embeddings.empty() || filepath.empty() || embeddings.size() > MAX_EMBEDDINGS_COUNT) {
        return false;
    }

    // Construct valid NumPy 1.0 header for compatibility with Python numpy.load()
    const size_t num_embeddings = embeddings.size();
    std::string dict_str = "{'descr': '<f4', 'fortran_order': False, 'shape': (" +
                           std::to_string(num_embeddings) + ", 128), }";

    // Header size calculation: 6 magic + 2 version + 2 len + header_str must be multiple of 64
    size_t unpadded_len = 10 + dict_str.size();
    size_t padded_len = ((unpadded_len + 63) / 64) * 64;
    size_t padding_needed = padded_len - unpadded_len;

    if (padding_needed > 0) {
        dict_str.append(padding_needed - 1, ' ');
        dict_str.push_back('\n');
    }

    uint16_t header_len = static_cast<uint16_t>(dict_str.size());
    std::string buffer;
    buffer.reserve(10 + dict_str.size() + num_embeddings * EMBEDDING_DIMS * sizeof(float));
    buffer.append("\x93NUMPY\x01\x00", 8);
    buffer.append(reinterpret_cast<const char*>(&header_len), 2);
    buffer.append(dict_str);

    for (const auto& mat : embeddings) {
        if (!is_embedding_valid(mat)) {
            std::cerr << "[ERROR] Invalid embedding matrix (expected finite 128-D CV_32F vector).\n";
            return false;
        }
        cv::Mat continuous_mat = mat.isContinuous() ? mat : mat.clone();
        buffer.append(reinterpret_cast<const char*>(continuous_mat.ptr<float>()),
                      EMBEDDING_DIMS * sizeof(float));
    }

    std::string err;
    unsigned int dir_mode = is_dedicated_app_data_dir(filepath) ? 0700 : 0;
    if (!atomic_write_file(filepath, buffer.data(), buffer.size(), 0600, dir_mode, &err)) {
        std::cerr << "[ERROR] Failed to save embeddings atomically: " << err << "\n";
        return false;
    }

    return true;
}

bool FaceEngine::delete_embeddings(const std::string& filepath) {
    if (filepath.empty() || filepath.find('\0') != std::string::npos) {
        return false;
    }
    if (unlink(filepath.c_str()) == 0 || errno == ENOENT) {
        return true;
    }
    return false;
}
