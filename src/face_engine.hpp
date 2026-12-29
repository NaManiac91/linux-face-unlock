/**
 * @file face_engine.hpp
 * @brief High-performance biometric face detection and recognition wrapper for OpenCV Zoo ONNX.
 *
 * Licensed under the GNU General Public License v3.0.
 */

#ifndef FACE_ENGINE_HPP
#define FACE_ENGINE_HPP

#include <string>
#include <vector>
#include <memory>
#include <opencv2/core.hpp>
#include <opencv2/objdetect.hpp>

class FaceEngine {
public:
    FaceEngine(
        const std::string& detection_model_path,
        const std::string& recognition_model_path,
        int input_width = 640,
        int input_height = 480,
        float score_threshold = 0.7f,
        float nms_threshold = 0.3f,
        int top_k = 5000
    );

    /**
     * @brief Detects faces in the given frame using YuNet ONNX model.
     * @return cv::Mat containing detected face rows, or empty Mat if no face.
     */
    cv::Mat detect_faces(const cv::Mat& frame);

    /**
     * @brief Aligns cropped face and extracts 128-D normalized embedding vector via SFace.
     */
    cv::Mat extract_embedding(const cv::Mat& frame, const cv::Mat& face_row);

    /**
     * @brief Computes Cosine Similarity between two 128-D biometric vectors.
     */
    double compare_embedding(const cv::Mat& emb1, const cv::Mat& emb2) const;

    /**
     * @brief Compares query embedding against a list of enrolled templates and returns max score.
     */
    double compare_against_enrolled(
        const cv::Mat& query_embedding,
        const std::vector<cv::Mat>& enrolled_embeddings
    ) const;

    /**
     * @brief Validates that a detected face bounding box meets minimum pixel dimensions.
     */
    static bool is_face_size_valid(const cv::Mat& face_row, int frame_width, int frame_height);

    /**
     * @brief Validates that an embedding is 128-D CV_32F with finite values and non-zero norm.
     */
    static bool is_embedding_valid(const cv::Mat& emb);

    /**
     * @brief Loads biometric embeddings strictly from a validated NumPy .npy (v1/v2/v3) file.
     *        Rejects symlinks, non-regular files, insecure permissions, oversized files, and raw binary.
     */
    static std::vector<cv::Mat> load_embeddings(const std::string& filepath);

    /**
     * @brief Saves biometric embeddings to file atomically with secure 0600 file / 0700 dir permissions.
     */
    static bool save_embeddings(const std::string& filepath, const std::vector<cv::Mat>& embeddings);

    /**
     * @brief Deletes stored biometric embeddings file or symlink if present.
     */
    static bool delete_embeddings(const std::string& filepath);

private:
    cv::Ptr<cv::FaceDetectorYN> detector_;
    cv::Ptr<cv::FaceRecognizerSF> recognizer_;
    cv::Size current_input_size_;
};

#endif // FACE_ENGINE_HPP
