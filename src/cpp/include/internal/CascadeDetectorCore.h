#pragma once

#include "NamespaceCompat.h"

#include <mutex>
#include <string>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/objdetect.hpp>

namespace vf_core::internal {

// OpenCV Haar/LBP Cascade 检测核心（平台无关）。
// 对外兼容名 rk_win::FaceDetector 继承本类，服务层与测试签名保持不变。
class CascadeDetectorCore {
public:
    bool loadCascade(const std::string& cascadePath);
    std::vector<cv::Rect> detect(const cv::Mat& bgr, int minFaceSizePx);

private:
    mutable std::mutex mu_;
    cv::CascadeClassifier cascade_;
};

}  // namespace vf_core::internal
