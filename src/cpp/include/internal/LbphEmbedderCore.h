#pragma once

#include "NamespaceCompat.h"

#include <vector>

#include <opencv2/core.hpp>

namespace vf_core::internal {

// LBPH 灰度直方图嵌入核心（平台无关）。
// 对外兼容名 rk_win::LbphEmbedder 继承本类，公开字段与方法签名保持不变。
class LbphEmbedderCore {
public:
    int gridX = 8;
    int gridY = 8;
    int resizeWidth = 128;
    int resizeHeight = 128;

    std::vector<float> embedFaceGray(const cv::Mat& faceGray) const;
    static double chiSquareDistance(const std::vector<float>& a, const std::vector<float>& b);
};

}  // namespace vf_core::internal
