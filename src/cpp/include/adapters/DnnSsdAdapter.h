#pragma once

#include "FaceDetector.h"
#include "internal/DnnSsdDetectorCore.h"

#include <mutex>
#include <string>

namespace rk_core {

class DnnSsdAdapter : public FaceDetector {
public:
    DnnSsdAdapter();
    ~DnnSsdAdapter() override;

    bool load(const std::string& modelPath, std::string& err) override;
    FaceDetections detect(const cv::Mat& bgr, std::string& err) override;
    const char* name() const override;

private:
    mutable std::mutex mu_;
    internal::DnnSsdDetectorCore inner_;
    internal::DnnSsdDetectorConfig cfg_;
    bool loaded_ = false;
    std::string currentName_;
};

} // namespace rk_core
