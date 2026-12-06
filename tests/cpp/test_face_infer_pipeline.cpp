#include "FaceInferencePipeline.h"

using namespace vf_core;

#include "FaceDetector.h"
#include "FaceInferStages.h"
#include "FaceProfileRequest.h"
#include "FaceRuntimeProfile.h"
#include "FaceTemplate.h"
#include "ModelRegistry.h"
#include "adapters/ArcFaceAdapter.h"
#include "adapters/ScrfdNcnnAdapter.h"
#include "adapters/YoloFaceAdapter.h"
#include "ncnn_test_models.h"
#include "vf_service/JsonLite.h"

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <atomic>
#include <condition_variable>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <regex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {
// Task 1.2.2：本机编译 ABI（与 FaceInferencePipeline.cpp 的 currentAbiString 同口径）。
constexpr const char* kHostAbi =
#if defined(_WIN32)
    "x86_64";
#elif defined(__aarch64__)
    "arm64-v8a";
#elif defined(__arm__)
    "armeabi-v7a";
#elif defined(__linux__) && defined(__x86_64__)
    "x86_64";
#else
    "unknown";
#endif
}  // namespace

namespace {

static bool writeAllBytes(const std::filesystem::path& p, const std::vector<std::uint8_t>& bytes) {
    std::ofstream f(p, std::ios::binary);
    if (!f.is_open()) return false;
    f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(f);
}

static std::filesystem::path makeTempDir(const std::string& suffix) {
    const auto root = std::filesystem::temp_directory_path() / "rk3288_opencv_face_infer_unit_tests";
    std::error_code ec;
    std::filesystem::create_directories(root, ec);

    const auto dir = root / suffix;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

static std::filesystem::path writeTestImage(const std::filesystem::path& dir, const std::string& name) {
    const auto path = dir / name;
    cv::Mat img(64, 64, CV_8UC3, cv::Scalar(10, 20, 30));
    cv::circle(img, cv::Point(32, 32), 12, cv::Scalar(200, 200, 200), -1);
    cv::imwrite(path.string(), img);
    return path;
}

static bool contains(const std::string& s, const std::string& sub) {
    return s.find(sub) != std::string::npos;
}

// —— B06-008 可判别并发 key 切换：A 命中缓存 K1 并在 detect 中阻塞，B 切到 K2，
//    断言使用中的 K1 实例不被销毁（调用期局部共享所有权）。——

static std::mutex g_detMu;
static std::condition_variable g_detCv;
static std::atomic<int> g_detEntered{0};
static std::atomic<bool> g_detRelease{false};
static std::atomic<bool> g_k1Destroyed{false};

struct FakeDetector final : public FaceDetector {
    std::string path;
    ~FakeDetector() override {
        if (path == "/fake/K1.onnx") g_k1Destroyed.store(true);
    }
    bool load(const std::string& modelPath, std::string&) override { path = modelPath; return true; }
    FaceDetections detect(const cv::Mat&, std::string&) override {
        g_detEntered.fetch_add(1);
        g_detCv.notify_all();
        std::unique_lock<std::mutex> lk(g_detMu);
        g_detCv.wait(lk, [] { return g_detRelease.load(); });
        return {};
    }
    const char* name() const override { return "FakeDetector"; }
};

// 节点注入必须先于显式 ArcFace 装配；在替身 load() 内捕获，能发现注入丢失或顺序错误。
// 当前按 embedderId 选择单一适配器，加载失败明确返回，不再尝试 INT8/FP32 回落候选队列。
// 夹具不依赖真实权重；INT8 资产与后端真实性由下方专门用例验证。
static std::mutex g_int8Mu;
static int g_int8LoadCalls = 0;
static std::string g_int8InputName;
static std::string g_int8OutputName;

struct NodeNameCapturingArcFaceAdapter final : public ArcFaceAdapter {
    bool load(const std::string& modelPath, std::string& err) override {
        {
            // `inputNodeName()` 返回的是内部引用，必须**拷成值**后带出对象生命周期（A2 审计 M2）。
            std::lock_guard<std::mutex> lk(g_int8Mu);
            g_int8LoadCalls++;
            g_int8InputName = inputNodeName();
            g_int8OutputName = outputNodeName();
        }
        return ArcFaceAdapter::load(modelPath, err);
    }
};

// 「加载成功但输出维度不符」的 INT8 替身（FACE-PIPE-INT8-DIM 用）。
// 刻意**不**碰真实文件：`load` 直接返回 true（模拟加载成功），`embed` 返回 256 维（≠512）。
static std::atomic<int> g_wrongDimEmbedCalls{0};

struct WrongDimInt8Adapter final : public ArcFaceAdapter {
    bool load(const std::string&, std::string&) override { return true; }
    std::optional<std::vector<float>> embed(const cv::Mat&, std::string&) override {
        g_wrongDimEmbedCalls.fetch_add(1);
        return std::vector<float>(256, 0.5f);
    }
};

}  // namespace

bool test_face_infer_image_load_failure() {
    FaceInferRequest req;
    req.imagePath = "this_file_should_not_exist__rk_face_infer__test.jpg";
    req.fakeDetect = true;
    req.fakeEmbedding = true;

    const auto out = runFaceInferOnce(req);
    if (out.ok) return false;
    if (out.stage != "image_load") return false;
    if (out.errorCode != 100) return false;

    if (!contains(out.json, "\"ok\":false")) return false;
    if (!contains(out.json, "\"stage\":\"image_load\"")) return false;
    if (!contains(out.json, "\"frame\":{")) return false;
    if (!contains(out.json, "\"w\":0")) return false;
    if (!contains(out.json, "\"h\":0")) return false;
    if (!contains(out.json, "\"metrics\":{")) return false;
    if (!contains(out.json, "\"msLoad\":")) return false;
    if (!contains(out.json, "\"msTotal\":")) return false;
    return true;
}

bool test_face_infer_rejects_multiframe_consecutive_requirement() {
    const auto dir = makeTempDir("single_frame_consecutive");
    FaceInferRequest request;
    request.imagePath = writeTestImage(dir, "image.jpg").string();
    request.fakeDetect = true;
    request.fakeEmbedding = true;
    request.consecutivePassesToTrigger = 3;
    const auto unsupported = runFaceInferOnce(request);
    if (unsupported.ok || unsupported.stage != "request" ||
        !contains(unsupported.message, "single_frame_consecutive_requires_one")) return false;
    request.consecutivePassesToTrigger = 1;
    return runFaceInferOnce(request).ok;
}

bool test_face_infer_yolo_load_failure() {
    const auto dir = makeTempDir("yolo_load_failure");
    const auto imgPath = writeTestImage(dir, "img.jpg");

    FaceInferRequest req;
    req.imagePath = imgPath.string();
    req.fakeDetect = false;
    req.fakeEmbedding = true;
    req.yoloBackend = "opencv";
    req.yoloModelPath = "";

    const auto out = runFaceInferOnce(req);
    if (out.ok) return false;
    if (out.stage != "yolo_load") return false;
    if (out.errorCode != 200) return false;
    if (!contains(out.json, "\"stage\":\"yolo_load\"")) return false;
    if (!contains(out.json, "\"image\":")) return false;
    if (!contains(out.json, "yolo_load_failure")) return false;
    if (!contains(out.json, "img.jpg")) return false;
    return true;
}

bool test_face_infer_concurrent_model_key_switch() {
    // 并发切换模型 key：修复后缓存为 shared_ptr 且调用期局部持有，无悬空访问。
    // 无有效模型（opencv backend 无 .onnx）时 load 失败不缓存，UAF 真实复现
    // 需可加载模型（本地 ncnn 模型需 ncnn 支持）；本测试验证并发调用不崩溃、结果确定。
    const auto dir = makeTempDir("concurrent_key_switch");
    const auto imgPath = writeTestImage(dir, "img.jpg");

    std::atomic<int> okCount{0};
    const int kThreads = 8;
    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (int i = 0; i < kThreads; i++) {
        threads.emplace_back([&, i] {
            FaceInferRequest req;
            req.imagePath = imgPath.string();
            req.fakeDetect = false;
            req.fakeEmbedding = true;
            req.yoloBackend = "opencv";
            req.yoloModelPath = "/nonexistent/yolo_" + std::to_string(i) + ".onnx";
            const auto out = runFaceInferOnce(req);
            if (out.ok) okCount.fetch_add(1);
        });
    }
    for (auto& t : threads) t.join();
    // 全部应 yolo_load 失败（模型不存在），okCount==0；并发调用不崩溃
    return okCount.load() == 0;
}

bool test_face_infer_concurrent_key_switch_keeps_in_use_detector() {
    // 判别性验证：线程 A 命中缓存 K1 并在 detect 中阻塞，线程 B 切换到 K2。
    // 若调用期未持有共享所有权（修复前 localDet 于 if 块末析构），B 替换缓存会销毁
    // 正在使用的 K1 实例（UAF 窗口）；本测试断言 K1 在使用中不被销毁。
    const auto dir = makeTempDir("concurrent_key_switch_disc");
    const auto imgPath = writeTestImage(dir, "img.jpg");

    ModelRegistry::instance().registerDetector(
        "fake_det",
        []() -> std::unique_ptr<FaceDetector> { return std::make_unique<FakeDetector>(); },
        ModelEntry{"fake_det", "FakeDetector", "detect", "B06-008 判别测试", "balanced", 0});

    g_detEntered.store(0);
    g_detRelease.store(false);
    g_k1Destroyed.store(false);

    std::thread tA([&] {
        FaceInferRequest req;
        req.imagePath = imgPath.string();
        req.fakeDetect = false;
        req.fakeEmbedding = true;
        req.detectorId = "fake_det";  // §I3：装配按 detectorId 路由（不再用 yoloBackend 当注册表 key）
        req.yoloModelPath = "/fake/K1.onnx";
        runFaceInferOnce(req);
    });

    // 等 A 进入 detect（K1 已建立缓存）
    {
        std::unique_lock<std::mutex> lk(g_detMu);
        g_detCv.wait(lk, [] { return g_detEntered.load() >= 1; });
    }

    // B 切换缓存 key 到 K2（若 A 未持有所有权，K1 在此被销毁）
    std::thread tB([&] {
        FaceInferRequest req;
        req.imagePath = imgPath.string();
        req.fakeDetect = false;
        req.fakeEmbedding = true;
        req.detectorId = "fake_det";  // §I3：装配按 detectorId 路由
        req.yoloModelPath = "/fake/K2.onnx";
        runFaceInferOnce(req);
    });

    // 等 B 完成缓存替换（进入 detect）
    {
        std::unique_lock<std::mutex> lk(g_detMu);
        g_detCv.wait(lk, [] { return g_detEntered.load() >= 2; });
    }

    // 关键判别：使用中的 K1 实例不得被销毁（修复后 localDet 函数级持有）
    const bool k1Alive = !g_k1Destroyed.load();

    g_detRelease.store(true);
    g_detCv.notify_all();
    tA.join();
    tB.join();

    return k1Alive;
}

bool test_face_infer_done_no_face() {
    const auto dir = makeTempDir("done_no_face");
    const auto imgPath = writeTestImage(dir, "img.jpg");

    FaceInferRequest req;
    req.imagePath = imgPath.string();
    req.fakeDetect = true;
    req.fakeEmbedding = true;
    req.faceSelectPolicy = "fake_none";

    const auto out = runFaceInferOnce(req);
    if (!out.ok) return false;
    if (out.stage != "done") return false;
    if (out.message != "no_face_detected") return false;
    if (!contains(out.json, "\"face\":{")) return false;
    if (!contains(out.json, "\"hasFace\":false")) return false;
    return true;
}

bool test_face_infer_done_hit() {
    const auto dir = makeTempDir("done_hit");
    const auto imgPath = writeTestImage(dir, "img.jpg");

    const auto galleryDir = dir / "gallery";
    std::error_code ec;
    std::filesystem::create_directories(galleryDir, ec);

    const auto fakeEmb = FaceInferStages::makeFakeEmbedding512(cv::Rect2f(16.0f, 16.0f, 32.0f, 32.0f), cv::Size(64, 64));
    FaceTemplate t;
    t.embedding = fakeEmb;
    auto bytes = serializeFaceTemplate(t);
    if (!writeAllBytes(galleryDir / "p1.bin", bytes)) return false;

    FaceInferRequest req;
    req.imagePath = imgPath.string();
    req.fakeDetect = true;
    req.fakeEmbedding = true;
    req.galleryDir = galleryDir.string();
    req.topK = 1;
    req.acceptThreshold = 0.0f;

    const auto out = runFaceInferOnce(req);
    if (!out.ok) return false;
    if (out.stage != "done") return false;
    if (!contains(out.json, "\"TopK\":{")) return false;
    if (!contains(out.json, "\"id\":\"p1\"")) return false;
    return true;
}

// §I3：装配按 embedderId 路由到对应适配器，并把请求节点名经 configure() 透传到适配器。
// 判别点（捕获发生在**替身适配器的 load() 内**）：
//   · 若装配未按 embedderId 路由 / 未调用 configure() ⇒ 读到 ArcFaceAdapter 默认节点名
//     `data`/`output`，断言红；
//   · 若 configure() 未透传节点名 ⇒ 同上，红。
bool test_face_infer_routes_embedder_id_and_configures_arcface() {
    const auto dir = makeTempDir("embedder_route");
    const auto imgPath = writeTestImage(dir, "img.jpg");

    // 先用内建条目注册完，再用替身覆盖 `arcface`（ensureBuiltinRegistered 是一次性的）。
    ModelRegistry::ensureBuiltinRegistered();
    ModelRegistry::instance().registerEmbedder(
        "arcface",
        []() -> std::unique_ptr<Embedder> { return std::make_unique<NodeNameCapturingArcFaceAdapter>(); },
        ModelEntry{"arcface", "Capturing ArcFace", "recognize", "装配路由替身（测试用）", "high_speed", 2});

    {
        std::lock_guard<std::mutex> lk(g_int8Mu);
        g_int8LoadCalls = 0;
        g_int8InputName.clear();
        g_int8OutputName.clear();
    }

    FaceInferRequest req;
    req.imagePath = imgPath.string();
    req.fakeDetect = true;       // 只关心嵌入段
    req.fakeEmbedding = false;   // 必须走真实嵌入装配
    req.embedderId = "arcface";
    req.arcBackend = "ncnn";                 // 节点名经 configure 透传（ncnn 侧字段）
    req.arcNcnnInput = "in0";
    req.arcNcnnOutput = "out0";
    req.arcModelPath = (dir / "embedder_route.param").string();  // 路径不存在 ⇒ 适配器 load 失败

    runFaceInferOnce(req);
    {
        std::lock_guard<std::mutex> lk(g_int8Mu);
        if (g_int8LoadCalls != 1) return false;      // 装配必须调用一次 load
        if (g_int8InputName != "in0") return false;  // configure 透传了请求节点名
        if (g_int8OutputName != "out0") return false;
    }

    // 还原内建 arcface 工厂（本覆盖在进程内持续；不还原会污染后续用例）。
    ModelRegistry::instance().reloadEmbedder(
        "arcface",
        []() -> std::unique_ptr<Embedder> { return std::make_unique<ArcFaceAdapter>(); });
    return true;
}

// FACE-TEST-005①：embed 失败时 **err 必须带出差异化文本**，不得丢弃成固定文案。
//
// 为什么之前没有守护：上一批把 `FaceInferStages.cpp` FP32 回落链尾的 `failStatus("arc_embed",
// "arc_embed_failed")` 改成「有 err 就带出」，但变异性扫掠实测「改回硬编码 ⇒ core_* 全绿」
// ⇒ 该口径**无判别用例**。本用例补上**可达**那条（注入路径，与回落链尾同口径）的守护。
//
// 怎么造出确定性的「embed 失败且 err 非空」：用一个**极小合成 ONNX**（`tests/fixtures/onnx/`，
// 生成脚本与期望 sha256 见该目录）——`readNet` 接受它（故 `ArcFaceEmbedder::initialize` 成功），
// 但它是 `Identity`，前向把 `1×3×112×112` 原样透传 ⇒ 输出 37632 个元素 ≠ 512 ⇒ 命中
// `takeFirst512AsF32` 的 `total != 512`，而 `ArcFaceEmbedder` 的**每一条**失败路径都写 `*err`。
//
// 判别点：把 `failStatus("arc_embed", …)` 的 err 支改回硬编码 `"arc_embed_failed"` ⇒ 本用例红。
//
// ⚠️ 如实登记两处边界：
//   ① 本用例走的是 **ctx.embedder 非空**的**注入路径**（`FaceInferStages.cpp` 的 embed 分支），
//      **不是** FP32 回落链尾那一处。后者在现有架构下**不可达**：Pipeline 级与 Stage 级用**同一份
//      cfg / 同一路径**构建嵌入器 ⇒ 「Pipeline 级 init 失败（ctx.embedder 为 null）」必然蕴含
//      「Stage 级 init 也失败」⇒ 控制流停在 `arc_init` 出口，永远到不了链尾。该结论已用「把链尾
//      改成哨兵文本后整套 C++ 用例无一变化」实测印证。
//   ② 固定件缺失 ⇒ **报错返回 false**（固定件在库内，缺失即真错），不静默跳过。
bool test_face_infer_embed_failure_carries_differential_err() {
    const std::filesystem::path model = "tests/fixtures/onnx/tiny_identity_1x512.onnx";
    if (!std::filesystem::exists(model)) {
        std::cerr << "[face_infer_embed_err] 前置缺失（固定件应在库内）：" << model.string()
                  << "（ctest 的 WORKING_DIRECTORY 已设为源码根；手工运行时请在仓库根执行）" << std::endl;
        return false;
    }

    const auto dir = makeTempDir("fp32_embed_err");
    const auto imgPath = writeTestImage(dir, "img.jpg");

    FaceInferRequest req;
    req.imagePath = imgPath.string();
    req.fakeDetect = true;      // 只关心嵌入段，避免依赖检测模型
    req.fakeEmbedding = false;  // 关键：必须走真实嵌入路径
    req.int8Enabled = false;
    req.arcBackend = "opencv";
    req.arcModelPath = model.string();  // 合成件：initialize 成功、embed 必失败（见上）

    const auto out = runFaceInferOnce(req);

    // 判别点 1：必须真的走到 embed 段并以失败收场（否则本用例的判据不在射程内）。
    if (out.ok) {
        std::cerr << "[face_infer_embed_err] 期望 embed 失败，实际 ok（合成件或链路口径已变）" << std::endl;
        return false;
    }
    if (out.stage != "arc_embed") {
        std::cerr << "[face_infer_embed_err] 期望 stage=arc_embed，实际=" << out.stage
                  << "（若停在 arc_init，说明嵌入器 initialize 未成功）" << std::endl;
        return false;
    }

    // 判别点 2（本用例的核心）：err 必须是上游带出的差异化文本，**不得**是固定回落文案。
    if (out.message.empty()) {
        std::cerr << "[face_infer_embed_err] err 为空——失败静默，违反「失败不静默」" << std::endl;
        return false;
    }
    if (out.message == "arc_embed_failed") {
        std::cerr << "[face_infer_embed_err] err 是固定文案 arc_embed_failed ⇒ 上游差异化文本被丢弃"
                     "（这正是本用例要拦的回退）" << std::endl;
        return false;
    }
    return true;
}

// §I3（由原 FACE-PIPE-INT8-DIM 用例改造）：统一 Embedder 接口**不得**把「输出维度不符」当成功。
// 背景：装配集中后 ctx.embedder 类型改为 vf_core::Embedder*，旧 ArcFaceEmbedder 的
//「has_value() 蕴含 512 维」静态保证对派生实现不再成立 ⇒ computeEmbedding 必须**显式校验维度**，
// 不符即失败（不静默）、返回不含身份。
// 判别点：注册表替身「加载成功但输出 256 维」——
//   去掉 computeEmbedding 的维度校验 ⇒ 整体 outcome ok=true（静默成功）⇒ 本用例红；
//   保留校验 ⇒ 失败（stage=arc_embed）⇒ 整体 ok=false ⇒ 绿。
// 前置锚 `g_wrongDimEmbedCalls >= 1`：证明真的走到了 embed 分支（防「路径没走到也绿」）。
bool test_face_infer_embedder_dim_mismatch_is_not_silent() {
    const auto dir = makeTempDir("embedder_dim_mismatch");
    const auto imgPath = writeTestImage(dir, "img.jpg");

    ModelRegistry::ensureBuiltinRegistered();
    ModelRegistry::instance().registerEmbedder(
        "arcface",
        []() -> std::unique_ptr<Embedder> { return std::make_unique<WrongDimInt8Adapter>(); },
        ModelEntry{"arcface", "Wrong-dim stub", "recognize", "维度不符替身（测试用）", "high_speed", 2});
    g_wrongDimEmbedCalls.store(0);

    FaceInferRequest req;
    req.imagePath = imgPath.string();
    req.fakeDetect = true;      // 只关心嵌入段
    req.fakeEmbedding = false;  // 必须走真实嵌入装配
    req.embedderId = "arcface";
    req.arcBackend = "opencv";
    req.arcModelPath = (dir / "dim_stub.onnx").string();

    const auto out = runFaceInferOnce(req);

    ModelRegistry::instance().reloadEmbedder(
        "arcface",
        []() -> std::unique_ptr<Embedder> { return std::make_unique<ArcFaceAdapter>(); });

    if (g_wrongDimEmbedCalls.load() < 1) {
        std::cerr << "[embedder_dim] 替身未被调用 ⇒ 本用例没走到 embed 分支，判据不在射程内" << std::endl;
        return false;
    }
    if (out.ok) {
        std::cerr << "[embedder_dim] 嵌入输出 256 维（≠512）却被判成功 ⇒ 失败被静默吞掉" << std::endl;
        return false;
    }
    if (out.stage != "arc_embed") {
        std::cerr << "[embedder_dim] 期望 stage=arc_embed，实际=" << out.stage << std::endl;
        return false;
    }
    return true;
}


// ═══════════════════════════════════════════════════════════════════════════════
// §3.3 判别测试（A16/A4/D4：单次管线统一装配）
// ═══════════════════════════════════════════════════════════════════════════════

// §3.3 核心探针：覆盖 YoloFaceAdapter::load，证明「装配真的调用了被路由到的适配器的 load()」。
// 判别点：把 runFaceInferOnce 里对组装实例的 load 调用删掉/挪位 ⇒ calls 恒 0 ⇒ 红。
class LoadProbeYoloAdapter final : public YoloFaceAdapter {
public:
    explicit LoadProbeYoloAdapter(int& calls) : calls_(calls) {}
    bool load(const std::string&, std::string& err) override {
        ++calls_;
        err = "test_load_was_called";
        return false;
    }
private:
    int& calls_;
};

// 计数检测器：load 成功、detect 返回空（配 fakeEmbedding 时整体 ok=true），用于验证缓存复用/重装。
struct CountingDet final : public FaceDetector {
    bool load(const std::string&, std::string&) override { return true; }
    FaceDetections detect(const cv::Mat&, std::string&) override { return {}; }
    const char* name() const override { return "CountingDet"; }
};

bool test_face_infer_routes_detector_id_and_calls_load() {
    const auto dir = makeTempDir("det_load_probe");
    const auto imgPath = writeTestImage(dir, "img.jpg");

    ModelRegistry::ensureBuiltinRegistered();
    int calls = 0;
    ModelRegistry::instance().reloadDetector(
        "yolo_face",
        [&calls]() -> std::unique_ptr<FaceDetector> { return std::make_unique<LoadProbeYoloAdapter>(calls); });

    FaceInferRequest req;
    req.imagePath = imgPath.string();
    req.fakeDetect = false;
    req.fakeEmbedding = true;
    req.detectorId = "yolo_face";  // 默认 ID；旧后端名仍保留（A4：区分后端名与模型 ID）
    req.yoloBackend = "opencv";
    req.yoloModelPath = (dir / "probe_unique.onnx").string();  // 唯一路径 ⇒ 缓存未命中

    const auto out = runFaceInferOnce(req);
    // 同 spec 再跑一次：失败 load 不得进缓存 ⇒ 再次调用 load（calls 递增）。
    const auto out2 = runFaceInferOnce(req);

    // 还原内建工厂（探针覆盖了内建条目；不还原会污染后续用例）。
    ModelRegistry::instance().reloadDetector(
        "yolo_face",
        []() -> std::unique_ptr<FaceDetector> { return std::make_unique<YoloFaceAdapter>(); });

    if (calls != 2) { std::cerr << "[det_probe] load calls=" << calls << "（期望 2：首装 + 失败不缓存后再装）" << std::endl; return false; }
    if (out.ok || out2.ok) return false;
    if (out.stage != "yolo_load") { std::cerr << "[det_probe] stage=" << out.stage << std::endl; return false; }
    if (!contains(out.json, "test_load_was_called")) return false;
    return true;
}

bool test_face_infer_unknown_ids_fail_without_load() {
    const auto dir = makeTempDir("unknown_ids");
    const auto imgPath = writeTestImage(dir, "img.jpg");

    ModelRegistry::ensureBuiltinRegistered();
    int calls = 0;
    ModelRegistry::instance().reloadDetector(
        "yolo_face",
        [&calls]() -> std::unique_ptr<FaceDetector> { return std::make_unique<LoadProbeYoloAdapter>(calls); });

    // unknown detector id ⇒ 失败且不触达已注册的 yolo_face 工厂
    FaceInferRequest req;
    req.imagePath = imgPath.string();
    req.fakeDetect = false;
    req.fakeEmbedding = true;
    req.detectorId = "no_such_detector_id";
    req.yoloModelPath = (dir / "m.onnx").string();
    const auto out = runFaceInferOnce(req);

    ModelRegistry::instance().reloadDetector(
        "yolo_face",
        []() -> std::unique_ptr<FaceDetector> { return std::make_unique<YoloFaceAdapter>(); });

    if (calls != 0) { std::cerr << "[unknown_id] 未知检测 ID 竟触达 yolo_face 工厂" << std::endl; return false; }
    if (out.ok) return false;
    if (out.stage != "yolo_load") return false;

    // unknown embedder id ⇒ 失败（stage=arc_init）
    FaceInferRequest req2;
    req2.imagePath = imgPath.string();
    req2.fakeDetect = true;
    req2.fakeEmbedding = false;
    req2.embedderId = "no_such_embedder_id";
    const auto out2 = runFaceInferOnce(req2);
    if (out2.ok) return false;
    if (out2.stage != "arc_init") return false;
    return true;
}

bool test_face_infer_arcface_failure_does_not_try_mobilefacenet() {
    const auto dir = makeTempDir("no_mobile_fallback");
    const auto imgPath = writeTestImage(dir, "img.jpg");

    ModelRegistry::ensureBuiltinRegistered();
    int mobileCreates = 0;
    // 计数器只在工厂被调用时递增；返回任意 Embedder 即可（本用例只验证「是否被调用」）。
    ModelRegistry::instance().reloadEmbedder(
        "mobilefacenet",
        [&mobileCreates]() -> std::unique_ptr<Embedder> {
            ++mobileCreates;
            return std::make_unique<ArcFaceAdapter>();
        });

    // embedderId=arcface（模型不存在 ⇒ ArcFace 装配失败）⇒ 绝不能尝试 mobilefacenet 工厂
    FaceInferRequest req;
    req.imagePath = imgPath.string();
    req.fakeDetect = true;
    req.fakeEmbedding = false;
    req.embedderId = "arcface";
    req.arcBackend = "opencv";
    req.arcModelPath = (dir / "no_arcface.onnx").string();
    const auto out = runFaceInferOnce(req);
    if (mobileCreates != 0) {
        std::cerr << "[no_mobile_fallback] ArcFace 失败却调用了 mobilefacenet 工厂（禁止盲试式回落）" << std::endl;
        return false;
    }
    if (out.ok) return false;

    // 显式 embedderId=mobilefacenet ⇒ 工厂才被调用
    FaceInferRequest req2;
    req2.imagePath = imgPath.string();
    req2.fakeDetect = true;
    req2.fakeEmbedding = false;
    req2.embedderId = "mobilefacenet";
    req2.arcModelPath = (dir / "no_mobile.onnx").string();
    runFaceInferOnce(req2);

    ModelRegistry::instance().reloadEmbedder(
        "mobilefacenet",
        []() -> std::unique_ptr<Embedder> { return std::make_unique<ArcFaceAdapter>(); });

    if (mobileCreates < 1) { std::cerr << "[no_mobile_fallback] 显式 mobilefacenet 未调用工厂" << std::endl; return false; }
    return true;
}

bool test_face_infer_detector_cache_reinstalls_on_spec_change() {
    const auto dir = makeTempDir("det_cache_reinstall");
    const auto imgPath = writeTestImage(dir, "img.jpg");

    ModelRegistry::ensureBuiltinRegistered();
    int creates = 0;
    ModelRegistry::instance().reloadDetector(
        "yolo_face",
        [&creates]() -> std::unique_ptr<FaceDetector> { ++creates; return std::make_unique<CountingDet>(); });

    const auto run = [&](const std::string& node) {
        FaceInferRequest req;
        req.imagePath = imgPath.string();
        req.fakeDetect = false;
        req.fakeEmbedding = true;
        req.detectorId = "yolo_face";
        req.yoloBackend = "opencv";
        req.yoloModelPath = (dir / "cache_probe.onnx").string();
        req.yoloNcnnInput = node;  // 参与缓存 key：改变 node 必须重装
        return runFaceInferOnce(req);
    };

    const auto o1 = run("inA");  // 首次装配
    const auto o2 = run("inA");  // 同 spec ⇒ 缓存复用（不再装配）
    const auto o3 = run("inB");  // spec 变（节点名）⇒ 必须重装

    ModelRegistry::instance().reloadDetector(
        "yolo_face",
        []() -> std::unique_ptr<FaceDetector> { return std::make_unique<YoloFaceAdapter>(); });

    if (creates != 2) { std::cerr << "[det_cache] creates=" << creates << "（期望 2：首装 + spec 变化重装）" << std::endl; return false; }
    if (!o1.ok || !o2.ok || !o3.ok) return false;
    return true;
}

// §3.3 缓存 key 完整性（detKey）：装配缓存 key 曾漏掉「OpenCV-DNN spec / 预处理 / ncnn 运行时」
// 一类字段，仅它们不同的两次请求会静默复用首个装配实例（错配）。本用例以「证明会重装」判别。
// 判别点：把 detKey 里新增的任一字段（此处取 yoloLetterbox）去掉 ⇒ 仅该字段变化的第二次请求
//        复用缓存、装配工厂不再被调用 ⇒ creates==1 ⇒ 红；字段在 key 内 ⇒ creates==2 ⇒ 绿。
bool test_face_infer_detector_cache_reinstalls_on_option_change() {
    const auto dir = makeTempDir("det_cache_option");
    const auto imgPath = writeTestImage(dir, "img.jpg");

    ModelRegistry::ensureBuiltinRegistered();
    int creates = 0;
    ModelRegistry::instance().reloadDetector(
        "yolo_face",
        [&creates]() -> std::unique_ptr<FaceDetector> { ++creates; return std::make_unique<CountingDet>(); });

    const auto run = [&](bool letterbox) {
        FaceInferRequest req;
        req.imagePath = imgPath.string();
        req.fakeDetect = false;
        req.fakeEmbedding = true;
        req.detectorId = "yolo_face";
        req.yoloBackend = "opencv";
        req.yoloModelPath = (dir / "cache_option.onnx").string();
        req.yoloLetterbox = letterbox;  // 仅预处理选项不同（此前不在缓存 key 内）
        return runFaceInferOnce(req);
    };

    const auto o1 = run(true);   // 首次装配
    const auto o2 = run(true);   // 同 spec ⇒ 缓存复用（不再装配）
    const auto o3 = run(false);  // 仅 letterbox 变 ⇒ 必须重装

    ModelRegistry::instance().reloadDetector(
        "yolo_face",
        []() -> std::unique_ptr<FaceDetector> { return std::make_unique<YoloFaceAdapter>(); });

    if (creates != 2) { std::cerr << "[det_cache_option] creates=" << creates
                                  << "（期望 2：首装 + 选项变化重装）" << std::endl; return false; }
    if (!o1.ok || !o2.ok || !o3.ok) return false;
    return true;
}

// 计数嵌入器：load 成功、embed 返回合法 512 维，用于验证嵌入缓存复用/重装。
struct CountingEmb final : public Embedder {
    bool load(const std::string&, std::string&) override { return true; }
    std::optional<std::vector<float>> embed(const cv::Mat&, std::string&) override {
        return std::vector<float>(512, 0.1f);
    }
    int embeddingDim() const override { return 512; }
    const char* name() const override { return "CountingEmb"; }
};

// §3.3 缓存 key 完整性（embKey）：同 detKey，embKey 曾漏掉「OpenCV-DNN spec / 预处理版本 /
// ncnn 运行时」字段，仅它们不同的两次请求会静默复用首个嵌入实例（错配）。
// 判别点：把 embKey 里新增的任一字段（此处取 arcPreprocessVersion）去掉 ⇒ 仅该字段变化的
//        第二次请求复用缓存 ⇒ creates==1 ⇒ 红；字段在 key 内 ⇒ creates==2 ⇒ 绿。
bool test_face_infer_embedder_cache_reinstalls_on_option_change() {
    const auto dir = makeTempDir("emb_cache_option");
    const auto imgPath = writeTestImage(dir, "img.jpg");

    ModelRegistry::ensureBuiltinRegistered();
    int creates = 0;
    ModelRegistry::instance().reloadEmbedder(
        "arcface",
        [&creates]() -> std::unique_ptr<Embedder> { ++creates; return std::make_unique<CountingEmb>(); });

    const auto run = [&](std::uint32_t preprocessVersion) {
        FaceInferRequest req;
        req.imagePath = imgPath.string();
        req.fakeDetect = true;
        req.fakeEmbedding = false;
        req.embedderId = "arcface";
        req.arcBackend = "opencv";
        req.arcModelPath = (dir / "cache_emb.onnx").string();
        req.arcPreprocessVersion = preprocessVersion;  // 仅预处理版本不同（此前不在缓存 key 内）
        return runFaceInferOnce(req);
    };

    run(1);  // 首次装配
    run(1);  // 同 spec ⇒ 缓存复用（不再装配）
    run(2);  // 仅 preprocessVersion 变 ⇒ 必须重装

    ModelRegistry::instance().reloadEmbedder(
        "arcface",
        []() -> std::unique_ptr<Embedder> { return std::make_unique<ArcFaceAdapter>(); });

    if (creates != 2) { std::cerr << "[emb_cache_option] creates=" << creates
                                  << "（期望 2：首装 + 选项变化重装）" << std::endl; return false; }
    return true;
}

bool test_face_infer_wrong_backend_for_filetype_fails() {
    const auto dir = makeTempDir("wrong_backend");
    const auto imgPath = writeTestImage(dir, "img.jpg");
    ModelRegistry::ensureBuiltinRegistered();

    // backend=ncnn（本机未编译 ncnn）⇒ 明确失败，不静默换 opencv
    FaceInferRequest req;
    req.imagePath = imgPath.string();
    req.fakeDetect = false;
    req.fakeEmbedding = true;
    req.detectorId = "yolo_face";
    req.yoloBackend = "ncnn";
    req.yoloModelPath = (dir / "wb.onnx").string();
    const auto out = runFaceInferOnce(req);
    if (out.ok) return false;
    if (out.stage != "yolo_load") { std::cerr << "[wrong_backend] ncnn stage=" << out.stage << std::endl; return false; }

    // backend=opencv，但给了 .param（ncnn 文件）⇒ 显式后端不匹配 ⇒ 失败（不按后缀静默换后端）
    FaceInferRequest req2;
    req2.imagePath = imgPath.string();
    req2.fakeDetect = false;
    req2.fakeEmbedding = true;
    req2.detectorId = "yolo_face";
    req2.yoloBackend = "opencv";
    req2.yoloModelPath = (dir / "wb.param").string();
    const auto out2 = runFaceInferOnce(req2);
    if (out2.ok) return false;
    if (out2.stage != "yolo_load") { std::cerr << "[wrong_backend] opencv/.param stage=" << out2.stage << std::endl; return false; }
    return true;
}

// 写合成 profile 目录：manifest + 4 个 dummy 模型文件（不带 sha256 ⇒ verifyFiles 只校验存在性）。
static bool writeProfileDir(const std::filesystem::path& dir, const std::string& abi,
                            const std::string& detPrec, const std::string& embPrec) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    auto wr = [&](const char* n, const char* c) {
        std::ofstream f(dir / n, std::ios::binary);
        f << c;
    };
    wr("scrfd.param", "dummy");
    wr("scrfd.bin", "dummy");
    wr("arcface.param", "dummy");
    wr("arcface.bin", "dummy");
    std::ofstream m(dir / "manifest.json", std::ios::binary);
    m << "{\n"
      << "  \"schemaVersion\": 1,\n"
      << "  \"profileId\": \"test_profile\",\n"
      << "  \"displayName\": \"Test Profile\",\n"
      << "  \"supportedAbis\": [\"" << abi << "\"],\n"
      << "  \"detector\": {\"param\": {\"path\": \"scrfd.param\"}, \"bin\": {\"path\": \"scrfd.bin\"},"
         " \"input\": \"input.1\", \"outputs\": [\"s8\",\"s16\",\"s32\",\"b8\",\"b16\",\"b32\",\"k8\",\"k16\",\"k32\"],"
         " \"inputWidth\": 640, \"inputHeight\": 640, \"decodeMode\": \"distance\","
         " \"anchorsPerPos\": [2,2,2], \"outputLayout\": \"nchw\", \"precision\": \"" << detPrec << "\"},\n"
      << "  \"embedder\": {\"param\": {\"path\": \"arcface.param\"}, \"bin\": {\"path\": \"arcface.bin\"},"
         " \"input\": \"in0\", \"output\": \"out0\", \"inputWidth\": 112, \"inputHeight\": 112,"
         " \"embeddingDim\": 512, \"precision\": \"" << embPrec << "\"},\n"
      << "  \"detectionConfidence\": 0.5, \"nmsIou\": 0.4, \"identitySimilarity\": 0.45, \"modelVersion\": \"2\"\n"
      << "}\n";
    return m.good();
}

// §3.3：applyFaceProfileToRequest 一次性派生请求字段 + profile 九节点/distance/2anchors/layout
// 实际到达 configFromProfile（供解码消费）。
bool test_face_infer_profile_apply_derives_and_reaches_config() {
    const auto dir = makeTempDir("profile_apply") / "prof";
    if (!writeProfileDir(dir, "x86_64", "int8", "int8")) return false;

    FaceInferRequest req;
    FaceRuntimeProfile prof;
    std::string err;
    if (!applyFaceProfileToRequest(dir.string(), "x86_64", req, prof, err)) {
        std::cerr << "[profile_apply] apply failed: " << err << std::endl;
        return false;
    }
    if (req.detectorId != "scrfd_0.5gf") return false;
    if (req.embedderId != "arcface") return false;
    if (req.yoloBackend != "ncnn" || req.arcBackend != "ncnn") return false;
    if (!req.int8Enabled) return false;  // 双 precision=int8 ⇒ true
    if (req.yoloInputW != 640 || req.yoloInputH != 640) return false;
    if (req.arcModelVersion != 2) return false;
    if (req.yoloNcnnParam.find("scrfd.param") == std::string::npos) return false;

    std::string cerr;
    ScrfdNcnnConfig cfg = ScrfdNcnnAdapter::configFromProfile(prof, req.yoloNcnnParam, req.yoloNcnnBin, cerr);
    if (!cerr.empty()) { std::cerr << "[profile_apply] config err=" << cerr << std::endl; return false; }
    if (cfg.decodeMode != pipeline::DecodeMode::kDistance) return false;
    if (cfg.anchorsPerPos[0] != 2 || cfg.anchorsPerPos[1] != 2 || cfg.anchorsPerPos[2] != 2) return false;
    if (cfg.outputLayout != ScrfdNcnnConfig::OutputLayout::kNChw) return false;
    if (cfg.inputName != "input.1") return false;
    if (cfg.scoreNames[0] != "s8" || cfg.bboxNames[0] != "b8" || cfg.kpsNames[2] != "k32") return false;
    if (cfg.inputW != 640 || cfg.inputH != 640) return false;
    if (!(cfg.confThreshold == 0.5f)) return false;
    return true;
}

// §3.1：applyFaceProfileToRequest **失败不改 req**；runFaceInferOnce 在 profile 不可用时 stage=face_profile。
bool test_face_infer_profile_failure_leaves_request_unchanged() {
    const auto dir = makeTempDir("profile_fail") / "prof";
    // manifest 只列 armeabi-v7a：本机编译 ABI（x86_64）与显式传入的 ABI 都不匹配 ⇒ 必失败。
    if (!writeProfileDir(dir, "armeabi-v7a", "fp32", "fp32")) return false;

    FaceInferRequest req;
    req.detectorId = "keep_me";
    req.yoloBackend = "keep_backend";
    FaceRuntimeProfile prof;
    std::string err;
    // ABI 不匹配（manifest 仅列 armeabi-v7a，这里传 x86_64）⇒ 失败且不改 req
    const bool ok = applyFaceProfileToRequest(dir.string(), "x86_64", req, prof, err);
    if (ok) return false;
    if (req.detectorId != "keep_me") return false;
    if (req.yoloBackend != "keep_backend") return false;

    const auto imgDir = makeTempDir("profile_fail_img");
    const auto imgPath = writeTestImage(imgDir, "img.jpg");
    FaceInferRequest req2;
    req2.imagePath = imgPath.string();
    req2.faceProfileDir = dir.string();
    req2.fakeDetect = true;
    req2.fakeEmbedding = true;
    const auto out = runFaceInferOnce(req2);
    if (out.ok) return false;
    if (out.stage != "face_profile") { std::cerr << "[profile_fail] stage=" << out.stage << std::endl; return false; }
    return true;
}

// Task 1.2.2（P-CPP-12）：本机编译 ABI 可加载 profile；异架构 ABI 必须被拒绝。
bool test_face_infer_profile_host_abi_and_foreign_abi() {
    const auto hostDir = makeTempDir("profile_host_abi");
    if (!writeProfileDir(hostDir, kHostAbi, "fp32", "fp32")) return false;
    FaceInferRequest hostReq;
    hostReq.imagePath = writeTestImage(hostDir, "image.jpg").string();
    hostReq.faceProfileDir = hostDir.string();
    hostReq.fakeDetect = true;
    hostReq.fakeEmbedding = true;
    const auto hostOut = runFaceInferOnce(hostReq);
    if (!hostOut.ok) {
        std::cerr << "[profile_host_abi] 本机 ABI=" << kHostAbi << " 被拒: "
                  << hostOut.stage << " / " << hostOut.message << std::endl;
        return false;
    }

    const std::string foreign = std::string(kHostAbi) == "armeabi-v7a" ? "arm64-v8a" : "armeabi-v7a";
    const auto foreignDir = makeTempDir("profile_foreign_abi");
    if (!writeProfileDir(foreignDir, foreign, "fp32", "fp32")) return false;
    FaceInferRequest foreignReq;
    foreignReq.imagePath = writeTestImage(foreignDir, "image.jpg").string();
    foreignReq.faceProfileDir = foreignDir.string();
    foreignReq.fakeDetect = true;
    foreignReq.fakeEmbedding = true;
    const auto foreignOut = runFaceInferOnce(foreignReq);
    if (foreignOut.ok || foreignOut.stage != "face_profile") {
        std::cerr << "[profile_foreign_abi] 异架构 ABI=" << foreign
                  << " 未被拒: " << foreignOut.stage << std::endl;
        return false;
    }
    return true;
}

bool test_face_infer_profile_uses_manifest_identity_threshold() {
    const auto dir = makeTempDir("profile_identity_threshold");
    if (!writeProfileDir(dir, kHostAbi, "fp32", "fp32")) return false;
    FaceInferRequest req;
    req.imagePath = writeTestImage(dir, "image.jpg").string();
    req.faceProfileDir = dir.string();
    req.fakeDetect = true;
    req.fakeEmbedding = true;
    FaceInferContext context;
    FaceInferMetrics metrics;
    if (!FaceInferStages::loadImage(req, context, metrics).ok ||
        !FaceInferStages::detectFaces(req, context, metrics).ok) return false;
    FaceInferStages::selectMainFace(req, context);
    if (!FaceInferStages::computeEmbedding(req, context, metrics).ok) return false;
    // 从真实阶段输出构造单位模板，余弦固定为 0.40，避免只检查阈值字段而漏掉认证行为。
    auto orthogonal = context.embedding;
    const float projection = orthogonal[0];
    for (float& value : orthogonal) value *= -projection;
    orthogonal[0] += 1.0f;
    if (!ArcFaceEmbedder::l2Normalize(orthogonal)) return false;
    FaceSearchEntry entry;
    entry.id = "threshold_probe";
    entry.embedding.resize(context.embedding.size());
    for (std::size_t i = 0; i < entry.embedding.size(); ++i) {
        entry.embedding[i] = 0.4f * context.embedding[i] + std::sqrt(0.84f) * orthogonal[i];
    }
    auto gallery = std::make_shared<FaceSearchLinearIndex>();
    std::vector<FaceSearchEntry> entries;
    entries.push_back(std::move(entry));
    std::string err;
    if (!gallery->reset(std::move(entries), context.embedding.size(), err)) return false;
    req.gallerySnapshot = gallery;
    const auto decisionMatches = [](const FaceInferOutcome& out, double threshold, bool accepted) {
        rk_win::JsonValue json;
        std::string parseErr;
        if (!out.ok || !rk_win::parseJson(out.json, json, parseErr)) return false;
        const auto* decision = json.find("decision");
        if (!decision || !decision->isObject()) return false;
        const auto* score = decision->find("bestScore");
        const auto* actualThreshold = decision->find("threshold");
        const auto* pass = decision->find("passNow");
        return score && score->isNumber() && std::abs(score->n - 0.4) < 1e-4 &&
               actualThreshold && actualThreshold->isNumber() && std::abs(actualThreshold->n - threshold) < 1e-4 &&
               pass && pass->isBool() && pass->b == accepted;
    };
    const auto out = runFaceInferOnce(req);
    if (!decisionMatches(out, 0.45, false)) {
        std::cerr << "[profile_threshold] manifest 阈值 0.45 未拒绝真实检索得分 0.40" << std::endl;
        return false;
    }
    req.acceptThreshold = 0.35f;
    req.acceptThresholdExplicit = true;
    const auto overridden = runFaceInferOnce(req);
    return decisionMatches(overridden, 0.35, true);
}

bool test_face_infer_profile_rejects_anonymous_gallery_snapshot() {
    const auto dir = makeTempDir("profile_gallery_space");
    if (!writeProfileDir(dir, kHostAbi, "fp32", "fp32")) return false;
    const auto manifestPath = dir / "manifest.json";
    std::ifstream input(manifestPath);
    std::string manifest((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    input.close();
    manifest.insert(1, "\"templateSpaceId\":\"" + std::string(64, 'a') + "\",");
    std::ofstream(manifestPath) << manifest;
    FaceInferRequest req;
    req.imagePath = writeTestImage(dir, "image.jpg").string();
    req.faceProfileDir = dir.string();
    req.fakeDetect = true;
    req.fakeEmbedding = true;
    req.gallerySnapshot = std::make_shared<FaceSearchLinearIndex>();
    const auto result = runFaceInferOnce(req);
    return !result.ok && result.stage == "gallery_load" && result.message == "gallery_space_mismatch";
}

bool test_face_infer_gallery_template_space_isolation() {
    const auto dir = makeTempDir("gallery_space_isolation");
    const std::string spaceA(64, 'a'), spaceB(64, 'b');
    std::filesystem::create_directories(dir / "spaces" / spaceA);
    std::filesystem::create_directories(dir / "spaces" / spaceB);
    FaceTemplate value;
    value.embedding.assign(512, 0.0f);
    value.embedding[0] = 1.0f;
    const auto bytes = serializeFaceTemplate(value);
    if (!writeAllBytes(dir / "legacy.bin", bytes) ||
        !writeAllBytes(dir / "spaces" / spaceA / "space_a.bin", bytes) ||
        !writeAllBytes(dir / "spaces" / spaceB / "space_b.bin", bytes)) return false;
    FaceInferRequest request;
    request.galleryDir = dir.string();
    for (const std::string& space : {std::string(), spaceA, spaceB, std::string(64, 'c')}) {
        request.templateSpaceId = space;
        FaceInferContext context;
        if (!FaceInferStages::loadGallery(request, context).ok) return false;
        if (space == std::string(64, 'c')) {
            if (!context.galleryEntries.empty()) return false;
        } else if (context.galleryEntries.size() != 1 || context.galleryEntries[0].id !=
                (space.empty() ? "legacy" : space == spaceA ? "space_a" : "space_b")) return false;
    }
    request.gallerySnapshot = std::make_shared<const FaceSearchLinearIndex>();
    request.templateSpaceId = spaceA;
    for (const std::string& label : {std::string(), spaceB, spaceA}) {
        request.gallerySnapshotSpaceId = label;
        FaceInferContext context;
        const auto result = FaceInferStages::loadGallery(request, context);
        if (result.ok != (label == spaceA)) return false;
    }
    return std::filesystem::is_regular_file(dir / "legacy.bin");
}

bool test_face_infer_int8_rejects_real_opencv_backend() {
    const auto dir = makeTempDir("int8_backend_requirement");
    ModelRegistry::ensureBuiltinRegistered();
    ModelRegistry::instance().registerEmbedder("int8_backend_probe",
        []() { return std::make_unique<CountingEmb>(); },
        {"int8_backend_probe", "精度探针", "recognize", "测试", "", 0});
    FaceInferRequest req;
    req.imagePath = writeTestImage(dir, "image.jpg").string();
    req.embedderId = "int8_backend_probe";
    req.fakeDetect = true;
    req.int8Enabled = true;
    const auto out = runFaceInferOnce(req);
    if (out.ok || out.stage != "arc_init" || !contains(out.message, "int8_requires_ncnn")) {
        std::cerr << "[int8_backend] 实际 OpenCV 嵌入路径未拒绝 INT8 请求" << std::endl;
        return false;
    }
    req.fakeEmbedding = true;
    if (!runFaceInferOnce(req).ok) return false;
    ModelRegistry::instance().registerDetector("int8_detector_probe",
        []() { return std::make_unique<CountingDet>(); },
        {"int8_detector_probe", "检测精度探针", "detect", "测试", "", 0});
    req.detectorId = "int8_detector_probe";
    req.fakeDetect = false;
    const auto detected = runFaceInferOnce(req);
    return !detected.ok && detected.stage == "yolo_load" && contains(detected.message, "int8_requires_ncnn");
}

bool test_face_infer_int8_rejects_fp32_param_and_nonweight_flags() {
    const auto dir = makeTempDir("int8_asset_requirement");
    ModelRegistry::ensureBuiltinRegistered();
    ModelRegistry::instance().registerEmbedder("int8_asset_probe",
        []() { return std::make_unique<CountingEmb>(); },
        {"int8_asset_probe", "资产探针", "recognize", "测试", "", 0});
    FaceInferRequest req;
    req.imagePath = writeTestImage(dir, "image.jpg").string();
    req.embedderId = "int8_asset_probe";
    req.fakeDetect = true;
    req.arcBackend = "ncnn";
    req.int8Enabled = true;
    // 文件故意叫 INT8，只有参数图的量化权重层能证明精度。
    req.arcModelPath = (dir / "renamed_int8.param").string();
    req.arcNcnnParam = req.arcModelPath;
    for (const auto& graph : {
        "7767517\n2 2\nInput input 0 1 in0\nInnerProduct fp32 1 1 in0 out0 0=512 2=1536\n",
        "7767517\n2 2\nInput input 0 1 in0\nPadding pad 1 1 in0 out0 8=1\n",
        "7767517\n2 2\nInput input 0 1 in0\nInnerProduct fp32 1 1 in0 out0 0=512 2=1536 8=2 8=0\n"}) {
        std::ofstream(req.arcModelPath) << graph;
        const auto out = runFaceInferOnce(req);
        if (out.ok || out.stage != "arc_init" || !contains(out.message, "int8_required_param_not_quantized")) {
            std::cerr << "[int8_asset] 非量化参数图未拒绝 INT8 请求" << std::endl;
            return false;
        }
    }
#if defined(VF_HAVE_NCNN) && VF_HAVE_NCNN
    // 同一真实 FP32 图在普通请求下可推理，切换精度要求后必须在装配缓存之前拒绝。
    if (!vf_test::writeEmbeddingModel(dir, false)) return false;
    req.embedderId = "arcface";
    req.arcModelPath = (dir / "embedding.param").string();
    req.arcNcnnParam = req.arcModelPath;
    req.arcNcnnBin = (dir / "embedding.bin").string();
    req.arcNcnnInput = "in0";
    req.arcNcnnOutput = "out0";
    req.int8Enabled = false;
    if (!runFaceInferOnce(req).ok) return false;
    req.int8Enabled = true;
    const auto realFp32 = runFaceInferOnce(req);
    if (realFp32.ok || !contains(realFp32.message, "int8_required_param_not_quantized")) return false;
    for (const auto& suffix : {" 8=2 08=0", " 8=2 +8=0", " # 8=2",
            "\nInnerProduct ignored 1 1 out0 unused 0=512 2=1536 8=2"}) {
        if (!vf_test::writeEmbeddingModel(dir, false)) return false;
        std::ifstream input(req.arcNcnnParam);
        std::ostringstream graph;
        graph << input.rdbuf();
        std::string text = graph.str();
        text.insert(text.size() - 1, suffix);
        std::ofstream(req.arcNcnnParam) << text;
        // 更换版本使正常请求也真实重载改写后的图，避免缓存掩盖参数格式错误。
        ++req.arcModelVersion;
        req.int8Enabled = false;
        const auto fp32 = runFaceInferOnce(req);
        if (!fp32.ok) return false;
        req.int8Enabled = true;
        const auto required = runFaceInferOnce(req);
        if (required.ok || !contains(required.message, "int8_required_param_not_quantized")) {
            std::cerr << "[int8_asset] ncnn 实际未量化的图绕过参数守卫" << std::endl;
            return false;
        }
    }
#endif
    return true;
}

#if defined(VF_HAVE_NCNN) && VF_HAVE_NCNN
namespace {
bool writeScrfdCacheProfile(const std::filesystem::path& dir, const std::string& decode = "distance",
                           int anchors = 2, const std::string& layout = "nchw", int missingNode = -1) {
    std::ofstream manifest(dir / "manifest.json");
    manifest << "{\"schemaVersion\":1,\"profileId\":\"cache_contract\",\"displayName\":\"测试\","
             << "\"supportedAbis\":[\"" << kHostAbi << "\"],\"detector\":{\"param\":{\"path\":\"scrfd.param\"},"
             << "\"bin\":{\"path\":\"scrfd.bin\"},\"input\":\"input.1\",\"inputWidth\":320,\"inputHeight\":320,"
             << "\"decodeMode\":\"" << decode << "\",\"anchorsPerPos\":[" << anchors << ',' << anchors << ',' << anchors
             << "],\"outputLayout\":\"" << layout << "\",\"outputs\":[";
    const char* names[] = {"s8","s16","s32","b8","b16","b32","k8","k16","k32"};
    for (int i = 0; i < 9; ++i) {
        if (i) manifest << ',';
        manifest << '"' << (i == missingNode ? "missing_output" : names[i]) << '"';
    }
    manifest << "]},\"embedder\":{\"param\":{\"path\":\"embedding.param\"},\"bin\":{\"path\":\"embedding.bin\"}},"
             << "\"detectionConfidence\":0.5,\"nmsIou\":0.4,\"identitySimilarity\":0.45}";
    return static_cast<bool>(manifest);
}
}
#endif

bool test_face_infer_scrfd_cache_reloads_complete_decode_contract() {
#if defined(VF_HAVE_NCNN) && VF_HAVE_NCNN
    const auto dir = makeTempDir("scrfd_complete_cache_key");
    if (!vf_test::writeConstantScrfdModel(dir, 320) || !vf_test::writeEmbeddingModel(dir, false)) return false;
    FaceInferRequest req;
    req.imagePath = writeTestImage(dir, "image.jpg").string();
    req.faceProfileDir = dir.string();
    req.fakeEmbedding = true;
    const auto baseline = [&]() {
        if (!writeScrfdCacheProfile(dir)) return false;
        const auto out = runFaceInferOnce(req);
        return out.ok && contains(out.json, "\"hasFace\":true");
    };
    if (!baseline()) return false;
    for (int kind = 0; kind < 2; ++kind) {
        if (!writeScrfdCacheProfile(dir, kind == 0 ? "delta" : "distance", kind == 0 ? 2 : 3)) return false;
        const auto out = runFaceInferOnce(req);
        if (out.ok || out.stage != "yolo_detect") {
            std::cerr << "[scrfd_cache] 解码配置变化后仍复用旧检测器，kind=" << kind << std::endl;
            return false;
        }
        if (!baseline()) return false;
    }
    if (!writeScrfdCacheProfile(dir, "distance", 2, "flat")) return false;
    const auto changedLayout = runFaceInferOnce(req);
    // 同一平面内存改为 flat 后，高分 anchor 的位置应改变，而非继续使用缓存中的 NCHW 配置。
    if (!changedLayout.ok || !contains(changedLayout.json, "\"x\":38")) {
        std::cerr << "[scrfd_cache] outputLayout 变化后未使用新的解码布局" << std::endl;
        return false;
    }
    for (int node = 1; node < 9; ++node) {
        if (!baseline() || !writeScrfdCacheProfile(dir, "distance", 2, "nchw", node)) return false;
        const auto out = runFaceInferOnce(req);
        if (out.ok || out.stage != "yolo_detect") {
            std::cerr << "[scrfd_cache] 第 " << node << " 个输出节点变化未生效" << std::endl;
            return false;
        }
    }
#endif
    return true;
}

bool test_face_infer_int8_accepts_real_quantized_and_mixed_graphs() {
#if defined(VF_HAVE_NCNN) && VF_HAVE_NCNN
    for (bool mixed : {false, true}) {
        const auto dir = makeTempDir(mixed ? "int8_mixed_forward" : "int8_quantized_forward");
        if (!vf_test::writeEmbeddingModel(dir, true, mixed)) return false;
        FaceInferRequest req;
        req.imagePath = writeTestImage(dir, "image.jpg").string();
        req.fakeDetect = true;
        req.arcBackend = "ncnn";
        req.arcModelPath = (dir / "embedding.param").string();
        req.arcNcnnParam = req.arcModelPath;
        req.arcNcnnBin = (dir / "embedding.bin").string();
        req.arcNcnnInput = "in0";
        req.arcNcnnOutput = "out0";
        req.int8Enabled = true;
        const auto out = runFaceInferOnce(req);
        if (!out.ok || !contains(out.json, "\"dim\":512") || !contains(out.json, "\"backend\":\"ncnn\"")) {
            std::cerr << "[int8_forward] 合法量化图推理失败: " << out.message << std::endl;
            return false;
        }
    }
    // profile 的精度声明不能清除调用方显式要求；默认 FP32 则仍可正常推理。
    const auto dir = makeTempDir("profile_int8_requirement");
    if (!vf_test::writeConstantScrfdModel(dir, 320) || !vf_test::writeEmbeddingModel(dir, false)
            || !writeScrfdCacheProfile(dir)) return false;
    FaceInferRequest req;
    req.imagePath = writeTestImage(dir, "image.jpg").string();
    req.faceProfileDir = dir.string();
    req.fakeDetect = true;
    if (!runFaceInferOnce(req).ok) return false;
    req.int8Enabled = true;
    const auto required = runFaceInferOnce(req);
    if (required.ok || required.stage != "arc_init"
            || !contains(required.message, "int8_required_param_not_quantized")) {
        std::cerr << "[int8_profile] FP32 profile 清除了显式 INT8 要求" << std::endl;
        return false;
    }
    if (!vf_test::writeEmbeddingModel(dir, true)) return false;
    const auto quantized = runFaceInferOnce(req);
    if (!quantized.ok) return false;
#endif
    return true;
}

// M1-5（契约 #5）：FaceInferencePipeline.h 是跨子系统公开边界——只允许标准库包含 +
// 全局类型前置声明，不得暴露内部实现头或 detail/internal 命名空间；runFaceInferOnce
// 必须保持无内部私有状态的自由函数签名。
namespace {
std::filesystem::path faceInferHeaderRepoRoot() {
    std::vector<std::filesystem::path> candidates;
    const std::filesystem::path file = __FILE__;
    if (file.is_absolute()) {
        candidates.push_back(file.parent_path().parent_path().parent_path());
    }
    std::filesystem::path cur = std::filesystem::current_path();
    for (int i = 0; i < 5 && !cur.empty(); ++i, cur = cur.parent_path()) {
        candidates.push_back(cur);
    }
    for (const auto& candidate : candidates) {
        if (std::filesystem::exists(candidate / "src/cpp/include/FaceInferencePipeline.h")) {
            return candidate;
        }
    }
    return {};
}
}  // namespace

bool test_face_infer_public_header_boundary() {
    const auto root = faceInferHeaderRepoRoot();
    if (root.empty()) {
        std::cerr << "[header_boundary] 未能从 __FILE__/cwd 定位仓库根（契约 #5 核验无法进行）"
                  << std::endl;
        return false;
    }
    std::ifstream in(root / "src/cpp/include/FaceInferencePipeline.h");
    if (!in) {
        std::cerr << "[header_boundary] 无法读取 FaceInferencePipeline.h" << std::endl;
        return false;
    }
    // 公开头允许的标准库包含白名单；新增条目必须先复核是否属于最小接口契约。
    static const std::set<std::string> kAllowedIncludes = {"cstdint", "memory", "string", "vector"};
    static const std::regex kIncludeRe(R"(^\s*#\s*include\s*([<"])([^>"]+)[>"])");
    std::string text;
    std::string line;
    int includes = 0;
    while (std::getline(in, line)) {
        text += line;
        text += '\n';
        std::smatch m;
        if (!std::regex_search(line, m, kIncludeRe)) continue;
        ++includes;
        if (m[1].str() == "\"") {
            std::cerr << "[header_boundary] 公开头出现项目内包含（应改为前置声明）："
                      << m[2].str() << std::endl;
            return false;
        }
        if (!kAllowedIncludes.count(m[2].str())) {
            std::cerr << "[header_boundary] 公开头出现非白名单包含：" << m[2].str() << std::endl;
            return false;
        }
    }
    if (includes == 0) {
        std::cerr << "[header_boundary] 未解析到任何 include——正则或头文件形态已漂移" << std::endl;
        return false;
    }
    if (text.find("class FaceSearchLinearIndex;") == std::string::npos) {
        std::cerr << "[header_boundary] 缺少 FaceSearchLinearIndex 前置声明" << std::endl;
        return false;
    }
    // FaceSearch.h 的包含由上方「项目内包含」判据拦截；注释提及文件名不算泄漏，
    // 故此处只禁隐藏命名空间标记。
    for (const char* banned : {"namespace detail", "namespace internal"}) {
        if (text.find(banned) != std::string::npos) {
            std::cerr << "[header_boundary] 公开头泄漏内部实现标记：" << banned << std::endl;
            return false;
        }
    }
    if (text.find("FaceInferOutcome runFaceInferOnce(const FaceInferRequest& req);") ==
        std::string::npos) {
        std::cerr << "[header_boundary] runFaceInferOnce 的公开签名缺失或被改动" << std::endl;
        return false;
    }
    return true;
}
