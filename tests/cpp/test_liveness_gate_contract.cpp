// M4-6：活体检测独立准入门禁的契约测试。
// 本文件只钉死「默认关闭零开销」与「开启但缺模型绝不静默放行」两条红线，
// 不涉及任何真实活体模型或精度断言（模型与评测集就绪前不得宣称防伪能力）。

#include <string>

#include <gtest/gtest.h>

#include "pipeline/IRealtimeLivenessChecker.h"

namespace {

using pipeline::DisabledLivenessChecker;
using pipeline::GuardLivenessChecker;

// 默认关闭：不阻塞、不计分、不报告生效，错误串保持为空。
TEST(LivenessGate, DisabledCheckerIsZeroOverheadAndNeverReportsLive) {
    DisabledLivenessChecker checker;
    cv::Mat empty;
    std::string err = "sentinel";
    const auto r = checker.check(empty, err);
    EXPECT_FALSE(r.isLive);
    EXPECT_FALSE(r.effective);
    EXPECT_FLOAT_EQ(r.score, 0.0f);
    EXPECT_EQ(r.reason, "disabled");
    EXPECT_TRUE(err.empty());
}

// 开启但缺模型：必须显式返回 missing_model，绝不把缺模型当作真人放行。
TEST(LivenessGate, EnabledWithoutModelReturnsMissingModelNeverLive) {
    GuardLivenessChecker checker(true, "");
    cv::Mat face;
    std::string err;
    const auto r = checker.check(face, err);
    EXPECT_FALSE(r.isLive);
    EXPECT_FALSE(r.effective);
    EXPECT_EQ(r.reason, "missing_model");
    EXPECT_EQ(err, "missing_model");
}

// 模型路径存在但推理尚未接入：仍不得声称生效或真人，原因码为 not_implemented。
TEST(LivenessGate, EnabledWithModelDoesNotClaimLiveWithoutInference) {
    GuardLivenessChecker checker(true, "model.bin");
    cv::Mat face;
    std::string err;
    const auto r = checker.check(face, err);
    EXPECT_FALSE(r.isLive);
    EXPECT_FALSE(r.effective);
    EXPECT_EQ(r.reason, "not_implemented");
    EXPECT_EQ(err, "not_implemented");
}

// 门禁桩在关闭时等价于默认实现：无论是否配置模型路径都返回 disabled。
TEST(LivenessGate, GuardStubDisabledRegardlessOfModelPath) {
    GuardLivenessChecker checker(false, "model.bin");
    cv::Mat face;
    std::string err = "sentinel";
    const auto r = checker.check(face, err);
    EXPECT_FALSE(r.isLive);
    EXPECT_FALSE(r.effective);
    EXPECT_EQ(r.reason, "disabled");
    EXPECT_TRUE(err.empty());
}

}  // namespace
