#pragma once


#include "FaceDatabase.h"
#include "FaceDetector.h"
#include "IRecognizer.h"
#include "LbphEmbedder.h"

#include "Compat.h"
#include <atomic>
#include <string>
#include <vector>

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
#ifndef VF_SERVICE_STUB_CV_RECT_DEFINED
#define VF_SERVICE_STUB_CV_RECT_DEFINED 1
struct Rect {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};
#endif
}
#endif

namespace vf_service {

struct FaceMatch {
    cv::Rect rect;
    std::string personId;
    double distance = 0.0;
    double confidence = 0.0;
    bool accepted = false;
};

class FaceRecognizer : public IRecognizer {
public:
    bool initialize(const std::string& cascadePath, const std::filesystem::path& dbPath, int minFaceSizePx, double identifyThreshold);

    std::vector<FaceMatch> identify(const cv::Mat& bgr) override;
    bool enrollFromFrame(const std::string& personId, const cv::Mat& bgr, int samplesToTake, int& samplesTakenOut) override;

    bool saveDb() const override;
    void clearDb() override;

    double threshold() const override;
    void setThreshold(double t) override;

    std::vector<std::string> personIds() const override;
    // M4-3a：人员 CRUD（FaceDatabase 直通）。
    PersonMutationResult removePerson(const std::string& personId) override;
    PersonMutationResult renamePerson(const std::string& oldId, const std::string& newId) override;
    std::vector<PersonSummary> listPersonSummaries() const override;

private:
    static cv::Rect pickLargest(const std::vector<cv::Rect>& faces);
    static cv::Mat cropAndNormalizeFaceGray(const cv::Mat& bgr, const cv::Rect& faceRect, int w, int h);

    FaceDetector detector_;
    LbphEmbedder embedder_;
    FaceDatabase db_;
    std::filesystem::path dbPath_;
    int minFaceSizePx_ = 60;
    std::atomic<double> identifyThreshold_{55.0};
};

}  // namespace vf_service

