#pragma once


#include "FaceDatabase.h"

#include <string>
#include <vector>

namespace cv {
class Mat;
}

namespace vf_service {

struct FaceMatch;  // defined in FaceRecognizer.h

class IRecognizer {
public:
    virtual ~IRecognizer() = default;

    virtual std::vector<FaceMatch> identify(const cv::Mat& bgr) = 0;
    virtual bool enrollFromFrame(const std::string& personId, const cv::Mat& bgr, int samplesToTake, int& samplesTakenOut) = 0;

    virtual bool saveDb() const = 0;
    virtual void clearDb() = 0;

    virtual double threshold() const = 0;
    virtual void setThreshold(double t) = 0;

    virtual std::vector<std::string> personIds() const = 0;

    // M4-3a：人员图库 CRUD。三个生产识别器全部实现；默认实现仅用于测试桩/第三方后端，
    // 返回 Failed 使 REST 层明确报错而不是伪装成功。
    virtual PersonMutationResult removePerson(const std::string&) { return PersonMutationResult::Failed; }
    virtual PersonMutationResult renamePerson(const std::string&, const std::string&) {
        return PersonMutationResult::Failed;
    }
    virtual std::vector<PersonSummary> listPersonSummaries() const { return {}; }
};

}  // namespace vf_service
