#pragma once

#include "NamespaceCompat.h"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

namespace vf_core::internal {

struct DnnSsdDetectorConfig {
    std::filesystem::path modelPath;
    std::filesystem::path configPath;
    int inputWidth = 300;
    int inputHeight = 300;
    double scale = 1.0;
    int meanB = 104;
    int meanG = 177;
    int meanR = 123;
    bool swapRB = false;
    double confThreshold = 0.50;
    int backend = 0;
    int target = 0;
};

struct DnnSsdDetection {
    cv::Rect rect;
    float confidence = 0.0f;
};

// OpenCV DNN SSD 人脸检测核心（平台无关）。
// 对外兼容名 rk_win::DnnSsdFaceDetector 继承本类，配置/结果类型保留别名。
class DnnSsdDetectorCore {
public:
    DnnSsdDetectorCore();
    ~DnnSsdDetectorCore();

    bool initialize(const DnnSsdDetectorConfig& cfg, std::string& error);
    void resetForStream();
    void shutdown();

    bool ready() const;
    std::vector<DnnSsdDetection> detect(const cv::Mat& bgr, double& latencyMsOut);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace vf_core::internal
