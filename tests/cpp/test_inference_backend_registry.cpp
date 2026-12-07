#include "InferenceBackendRegistry.h"

#include "AccelerationContract.h"
#include "FaceInferencePipeline.h"
#include "adapters/YoloFaceAdapter.h"

#include <gtest/gtest.h>

#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <filesystem>
#include <memory>
#include <string>

using namespace vf_core;

namespace {

// 自定义后端提供方的探针：由测试在运行时注册，验证 runFaceInferOnce 无需改动
// Engine/FaceInferencePipeline 主干即可装配该后端（M2-4 Step 1 用例 1）。
struct MockBackendDetector final : public FaceDetector {
    static std::atomic<int> loads;
    static std::atomic<int> detects;

    bool load(const std::string&, std::string&) override {
        loads.fetch_add(1);
        return true;
    }
    FaceDetections detect(const cv::Mat&, std::string&) override {
        detects.fetch_add(1);
        return {};
    }
    const char* name() const override { return "mock_ort"; }
};

std::atomic<int> MockBackendDetector::loads{0};
std::atomic<int> MockBackendDetector::detects{0};

// 注册表是进程级单例，工厂可能活过当前用例；记录值用静态存储，避免悬空捕获。
std::string g_seenBackend;

std::filesystem::path writeRegistryTestImage() {
    const auto dir = std::filesystem::temp_directory_path() / "rk3288_opencv_backend_registry_tests";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const auto path = dir / "registry_probe.png";
    cv::Mat img(64, 64, CV_8UC3, cv::Scalar(10, 20, 30));
    cv::imwrite(path.string(), img);
    return path;
}

std::string lowerAscii(std::string raw) {
    for (char& c : raw) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    std::replace(raw.begin(), raw.end(), '-', '_');
    return raw;
}

}  // namespace

TEST(InferenceBackendRegistry, RegistersCustomProviderAndCreatesConfiguredDetector) {
    auto& registry = InferenceBackendRegistry::instance();
    g_seenBackend.clear();
    registry.registerDetectorBackend(
        "mock_ort_probe",
        [](const DetectorBackendOptions& options, std::string& err) {
            g_seenBackend = options.backend;
            err.clear();
            return std::unique_ptr<FaceDetector>(new MockBackendDetector());
        });

    DetectorBackendOptions options;
    options.backend = "mock_ort_probe";
    options.inputW = 320;
    options.inputH = 320;

    std::string err;
    auto detector = registry.createDetector("mock_ort_probe", options, err);
    ASSERT_NE(detector, nullptr) << err;
    EXPECT_TRUE(err.empty());
    EXPECT_EQ(g_seenBackend, "mock_ort_probe");
    EXPECT_TRUE(registry.hasDetectorBackend("mock_ort_probe"));
    const auto names = registry.listDetectorBackends();
    EXPECT_NE(std::find(names.begin(), names.end(), "mock_ort_probe"), names.end());
}

TEST(InferenceBackendRegistry, UnavailableBackendsReportStandardAccelContractStatus) {
    auto& registry = InferenceBackendRegistry::instance();

    const auto ncnn = registry.status("ncnn", false);
    EXPECT_EQ(ncnn.key, "ncnn");
#if defined(VF_HAVE_NCNN) && VF_HAVE_NCNN
    EXPECT_TRUE(ncnn.effective);
    EXPECT_EQ(ncnn.reason, "build_disabled");  // 未请求时的标准码
#else
    EXPECT_FALSE(ncnn.effective);
    EXPECT_EQ(ncnn.reason, "build_disabled");
#endif

    const auto qualcomm = registry.status("qualcomm", true);
    EXPECT_EQ(qualcomm.key, "qualcomm");
    EXPECT_TRUE(qualcomm.requested);
    EXPECT_FALSE(qualcomm.effective);
#if defined(VF_HAVE_QUALCOMM) && VF_HAVE_QUALCOMM
    EXPECT_EQ(qualcomm.reason, "runtime_init_failed");
#else
    EXPECT_EQ(qualcomm.reason, "missing_dependency");
#endif

    const std::string line = vf_accel::formatSelfCheckLine(qualcomm);
    EXPECT_NE(line.find("ACCEL_SELF_CHECK"), std::string::npos);
    EXPECT_NE(line.find("key=qualcomm"), std::string::npos);
    EXPECT_NE(line.find("requested=1"), std::string::npos);
}

TEST(InferenceBackendRegistry, MissingNcnnProviderFailsWithBuildDisabledReason) {
#if !(defined(VF_HAVE_NCNN) && VF_HAVE_NCNN)
    auto& registry = InferenceBackendRegistry::instance();
    DetectorBackendOptions options;
    options.backend = "ncnn";
    std::string err;
    auto detector = registry.createDetector("ncnn", options, err);
    EXPECT_EQ(detector, nullptr);
    EXPECT_EQ(err, "ncnn_backend_unavailable");
#endif
}

TEST(InferenceBackendRegistry, RunFaceInferOnceAssemblesRegisteredCustomBackend) {
    auto& registry = InferenceBackendRegistry::instance();
    MockBackendDetector::loads.store(0);
    MockBackendDetector::detects.store(0);
    registry.registerDetectorBackend(
        "mock_ort_pipeline",
        [](const DetectorBackendOptions&, std::string& err) {
            err.clear();
            return std::unique_ptr<FaceDetector>(new MockBackendDetector());
        });

    const auto image = writeRegistryTestImage();
    ASSERT_FALSE(image.empty());

    FaceInferRequest req;
    req.imagePath = image.string();
    req.detectorId = "yolo_face";
    req.yoloBackend = "mock_ort_pipeline";
    req.yoloModelPath = "mock-backend-does-not-read-model";
    req.fakeEmbedding = true;

    const FaceInferOutcome out = runFaceInferOnce(req);
    EXPECT_GT(MockBackendDetector::loads.load(), 0) << out.message;
    EXPECT_GT(MockBackendDetector::detects.load(), 0) << out.message;
    EXPECT_EQ(out.message.find("detector_not_found"), std::string::npos) << out.message;
    EXPECT_EQ(out.message.find("yolo_load_failed"), std::string::npos) << out.message;
    EXPECT_EQ(out.stage, "done") << out.message;
}

TEST(InferenceBackendRegistry, YoloAdapterConfigureRejectsUnknownBackendWithoutRtti) {
    YoloFaceAdapter adapter;
    DetectorBackendOptions options;
    options.backend = "bogus_backend";
    std::string err;
    EXPECT_FALSE(adapter.configure(options, err));
    EXPECT_EQ(err, "yolo_backend_unsupported: bogus_backend");
}

TEST(InferenceBackendRegistry, YoloAdapterConfigureAcceptsOpenCvAlias) {
    YoloFaceAdapter adapter;
    DetectorBackendOptions options;
    options.backend = "opencv";
    options.modelPath = "unused.onnx";
    options.inputW = 320;
    options.inputH = 320;
    std::string err;
    EXPECT_TRUE(adapter.configure(options, err)) << err;
    EXPECT_TRUE(err.empty());
    EXPECT_EQ(lowerAscii(adapter.name()), "");
}
