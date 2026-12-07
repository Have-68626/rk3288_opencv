#pragma once

#include "FaceDetections.h"

#include <opencv2/core.hpp>

#include <memory>
#include <string>
#include <vector>

namespace vf_core {

// M2-4：后端配置参数（定义于 InferenceBackendRegistry.h）。此处仅前向声明，
// 使 FaceDetector 能以虚接口接收配置而不引入注册表头（避免循环包含）。
struct DetectorBackendOptions;

/**
 * @brief Unified face detector interface for ModelRegistry.
 *
 * All detector implementations (YOLO Face, SCRFD, DNN SSD, Cascade LBP)
 * SHALL implement this interface so they can be registered and created
 * through the ModelRegistry singleton.
 */
class FaceDetector {
public:
    virtual ~FaceDetector() = default;

    /**
     * @brief 后端配置入口（M2-4）。
     *
     * 以虚接口替代 dynamic_cast<YoloFaceAdapter*>，兼容 -fno-rtti 目标。
     * 默认实现表示「该适配器无需后端配置」，返回 false 并置 err=kConfigureUnsupported；
     * 调用方应把该约定错误视为「跳过配置」而不是装配失败。
     * 覆写方必须在 load() 前完成配置，语义与旧 configureOpenCv/configureNcnn 相同。
     */
    virtual bool configure(const DetectorBackendOptions& /*options*/, std::string& err) {
        err = "configure_unsupported";
        return false;
    }

    /**
     * @brief Load model from the given path.
     * @param modelPath Path to the model file.
     * @param err Output error message on failure.
     * @return true if model loaded successfully.
     */
    virtual bool load(const std::string& modelPath, std::string& err) = 0;

    /**
     * @brief Detect faces in a BGR image.
     * @param bgr Input BGR image.
     * @param err Output error message on failure.
     * @return Detected faces.
     */
    virtual FaceDetections detect(const cv::Mat& bgr, std::string& err) = 0;

    /**
     * @brief Returns a human-readable name for this detector instance.
     */
    virtual const char* name() const = 0;
};

} // namespace vf_core
