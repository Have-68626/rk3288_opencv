#pragma once

#include "FaceDetector.h"
#include "internal/CascadeDetectorCore.h"

#include <mutex>
#include <string>

namespace vf_core {

class CascadeAdapter : public FaceDetector {
public:
    CascadeAdapter();
    ~CascadeAdapter() override;

    bool load(const std::string& modelPath, std::string& err) override;
    FaceDetections detect(const cv::Mat& bgr, std::string& err) override;
    const char* name() const override;

private:
    mutable std::mutex mu_;
    internal::CascadeDetectorCore inner_;
    bool loaded_ = false;
    std::string currentName_;
    int minFaceSizePx_ = 60;
};

} // namespace vf_core
