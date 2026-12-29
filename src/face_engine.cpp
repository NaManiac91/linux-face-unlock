/**
 * @file face_engine.cpp
 * @brief Implementation of OpenCV Zoo YuNet detection and SFace recognition pipeline.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#include "face_engine.hpp"
#include "config.hpp"

#include <iostream>
#include <fstream>
#include <filesystem>
#include <cstring>
#include <opencv2/dnn.hpp>
#include <opencv2/imgproc.hpp>

namespace fs = std::filesystem;

FaceEngine::FaceEngine(
    const std::string& detection_model_path,
    const std::string& recognition_model_path,
    int input_width,
    int input_height,
    float score_threshold,
    float nms_threshold,
    int top_k
) : current_input_size_(input_width, input_height) {
    if (!fs::exists(detection_model_path)) {
        throw std::runtime_error("Face detection model file not found: " + detection_model_path);
    }
    if (!fs::exists(recognition_model_path)) {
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

cv::Mat FaceEngine::detect_faces(const cv::Mat& frame) {
    if (frame.empty()) {
        return cv::Mat();
    }

    // Update input size if frame dimensions changed
    cv::Size frame_size(frame.cols, frame.rows);
    if (frame_size != current_input_size_) {
        current_input_size_ = frame_size;
        detector_->setInputSize(current_input_size_);
    }

    cv::Mat faces;
    detector_->detect(frame, faces);
    return faces;
}

cv::Mat FaceEngine::extract_embedding(const cv::Mat& frame, const cv::Mat& face_row) {
    if (frame.empty() || face_row.empty()) {
        return cv::Mat();
    }

    cv::Mat aligned_face;
    recognizer_->alignCrop(frame, face_row, aligned_face);

    cv::Mat feature;
    recognizer_->feature(aligned_face, feature);
    return feature.clone();
}

double FaceEngine::compare_embedding(const cv::Mat& emb1, const cv::Mat& emb2) const {
    if (emb1.empty() || emb2.empty()) {
        return 0.0;
    }
    return recognizer_->match(emb1, emb2, cv::FaceRecognizerSF::FR_COSINE);
}

double FaceEngine::compare_against_enrolled(
    const cv::Mat& query_embedding,
    const std::vector<cv::Mat>& enrolled_embeddings
) const {
    if (query_embedding.empty() || enrolled_embeddings.empty()) {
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

    if (!fs::exists(filepath)) {
        return embeddings;
    }

    std::ifstream file(filepath, std::ios::binary);
    if (!file.is_open()) {
        std::cerr << "[ERROR] Cannot open embeddings file: " << filepath << "\n";
        return embeddings;
    }

    // Check for NumPy .npy format header
    char magic[6];
    file.read(magic, 6);
    if (file.gcount() == 6 && std::memcmp(magic, "\x93NUMPY", 6) == 0) {
        // Read major & minor versions
        char ver[2];
        file.read(ver, 2);

        // Read header length (2 bytes, little-endian)
        uint16_t header_len = 0;
        file.read(reinterpret_cast<char*>(&header_len), 2);

        // Skip ASCII header
        file.seekg(header_len, std::ios::cur);
    } else {
        // Not .npy format, rewind to start for raw binary float data
        file.seekg(0, std::ios::beg);
    }

    // Read remaining 128-float chunks
    constexpr int EMBEDDING_DIMS = 128;
    std::vector<float> buffer(EMBEDDING_DIMS);

    while (file.read(reinterpret_cast<char*>(buffer.data()), EMBEDDING_DIMS * sizeof(float))) {
        cv::Mat mat(1, EMBEDDING_DIMS, CV_32F);
        std::memcpy(mat.ptr<float>(), buffer.data(), EMBEDDING_DIMS * sizeof(float));
        embeddings.push_back(mat);
    }

    return embeddings;
}

bool FaceEngine::save_embeddings(const std::string& filepath, const std::vector<cv::Mat>& embeddings) {
    if (embeddings.empty() || filepath.empty()) {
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
    constexpr size_t EMBEDDING_DIMS = 128;

    std::string buffer;
    buffer.reserve(10 + dict_str.size() + num_embeddings * EMBEDDING_DIMS * sizeof(float));
    buffer.append("\x93NUMPY\x01\x00", 8);
    buffer.append(reinterpret_cast<const char*>(&header_len), 2);
    buffer.append(dict_str);

    for (const auto& mat : embeddings) {
        if (mat.empty() || mat.total() < EMBEDDING_DIMS || mat.type() != CV_32F) {
            std::cerr << "[ERROR] Invalid embedding matrix dimensions or type.\n";
            return false;
        }
        cv::Mat continuous_mat = mat.isContinuous() ? mat : mat.clone();
        buffer.append(reinterpret_cast<const char*>(continuous_mat.ptr<float>()),
                      EMBEDDING_DIMS * sizeof(float));
    }

    std::string err;
    if (!atomic_write_file(filepath, buffer.data(), buffer.size(), 0600, 0700, &err)) {
        std::cerr << "[ERROR] Failed to save embeddings atomically: " << err << "\n";
        return false;
    }

    return true;
}

bool FaceEngine::delete_embeddings(const std::string& filepath) {
    if (filepath.empty()) {
        return false;
    }
    std::error_code ec;
    if (!fs::exists(filepath, ec)) {
        return !ec;
    }
    return fs::remove(filepath, ec) && !ec;
}
