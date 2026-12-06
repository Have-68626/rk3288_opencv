#pragma once
#include "ServiceNamespaceCompat.h"  // M2-2b: rk_win 兼容别名（M2-3b 移除）


#include "FaceRecognizer.h"

#ifndef VF_SERVICE_HAS_OPENCV
#if __has_include(<opencv2/core.hpp>)
#define VF_SERVICE_HAS_OPENCV 1
#else
#define VF_SERVICE_HAS_OPENCV 0
#endif
#endif

#if VF_SERVICE_HAS_OPENCV
#include <opencv2/core.hpp>
#else
namespace cv {
struct Mat;
}
#endif

#include <vector>

namespace vf_service {

void drawFacesOverlay(cv::Mat& bgr, const std::vector<FaceMatch>& faces);

}  // namespace vf_service

