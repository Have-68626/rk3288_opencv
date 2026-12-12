#pragma once

#include <string>
#include <utility>

#include <opencv2/core.hpp>

namespace pipeline {

// M4-6：活体检测可选接口（默认关闭）。
// 本卡只建立契约与门禁校验桩，不执行任何活体推理、不接入默认识别主链路；
// 真实模型（MiniFASNet V2@2.7 + V1SE@4.0）经独立准入评测通过并由人工批准后，
// 才由后续独立接入卡实现真正生效的 check()。
struct LivenessResult {
    bool isLive = false;     // 仅在真实推理完成且达标时为 true
    float score = 0.0f;      // 模型原始分数；未接入时恒为 0
    bool effective = false;  // 检测是否真实生效；默认关闭/缺模型/桩实现均为 false
    std::string reason;      // disabled / missing_model / not_implemented
};

class IRealtimeLivenessChecker {
public:
    virtual ~IRealtimeLivenessChecker() = default;

    // alignedFaceBgr 为已对齐的人脸裁剪（与 embed() 入参同源）。
    // 失败时通过 err 给出可记录的原因码，禁止据此放行为真人。
    virtual LivenessResult check(const cv::Mat& alignedFaceBgr, std::string& err) = 0;
};

// 默认实现：关闭状态，不触碰像素、不产生分配，识别主链路零额外开销。
class DisabledLivenessChecker final : public IRealtimeLivenessChecker {
public:
    LivenessResult check(const cv::Mat&, std::string& err) override {
        err.clear();
        return LivenessResult{false, 0.0f, false, "disabled"};
    }
};

// 门禁校验桩：不执行推理，只校验配置是否具备生效前提。
// 开启但缺模型时显式返回 missing_model，绝不静默把结果当作真人；
// 模型路径存在但推理尚未接入时返回 not_implemented。
class GuardLivenessChecker final : public IRealtimeLivenessChecker {
public:
    GuardLivenessChecker(bool enabled, std::string modelPath)
        : enabled_(enabled), modelPath_(std::move(modelPath)) {}

    LivenessResult check(const cv::Mat&, std::string& err) override {
        if (!enabled_) {
            err.clear();
            return LivenessResult{false, 0.0f, false, "disabled"};
        }
        if (modelPath_.empty()) {
            err = "missing_model";
            return LivenessResult{false, 0.0f, false, "missing_model"};
        }
        err = "not_implemented";
        return LivenessResult{false, 0.0f, false, "not_implemented"};
    }

private:
    bool enabled_ = false;
    std::string modelPath_;
};

}  // namespace pipeline
