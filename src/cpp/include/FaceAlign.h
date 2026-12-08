#pragma once

#include "FaceDetections.h"

#include <opencv2/core.hpp>

#include <string>

struct FaceAlignOptions {
    int outW = 112;
    int outH = 112;
    bool preferKeypoints5 = true;
};

struct FaceAlignResult {
    cv::Mat alignedBgr;
    bool usedKeypoints5 = false;
    bool usedBboxFallback = false;
    std::string err;
};

FaceAlignResult alignFaceForArcFace112(const cv::Mat& bgr, const FaceDetection& det, const FaceAlignOptions& opt);

// M3-4：复用调用方预分配的输出缓冲区（同尺寸/同类型时不重新分配；返回结果中的
// alignedBgr 与该缓冲区共享像素，调用方须在下次调用前用完）。失败时返回空的
// alignedBgr；缓冲区内容仅在确实开始渲染后才有定义。旧接口保持原值返回语义不变。
FaceAlignResult alignFaceForArcFace112Into(const cv::Mat& bgr, const FaceDetection& det,
                                           const FaceAlignOptions& opt,
                                           cv::Mat& reusableAlignedBgr);

