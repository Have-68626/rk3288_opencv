#pragma once

// M2-4：推理/加速后端提供方注册表。
//
// 分层：本注册表位于 ModelRegistry（模型目录与条目元数据）**之下**，只负责
// 「执行后端提供方」的注册、能力自检（AccelContractStatus）与带统一配置选项的
// 适配器工厂创建。ModelRegistry 的公开 API 不变。
//
// 目标：
//  1. 收拢 Engine / FaceInferencePipeline / CLI 中散落的 VF_HAVE_* 后端分派；
//  2. 用虚接口 configure(...) 替代 dynamic_cast<YoloFaceAdapter*>，兼容 -fno-rtti；
//  3. 预留抽象后端槽位：运行时注册自定义后端（如 mock_ort / ONNX Runtime）后，
//     runFaceInferOnce 无需改动主控代码即可装配。

#include "AccelerationContract.h"
#include "Embedder.h"
#include "FaceDetector.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <functional>
#include <memory>
#include <shared_mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace vf_core {

// 检测后端统一参数（由 FaceInferRequest 派生）。纯数据聚合，不持有资源。
struct DetectorBackendOptions {
    std::string backend;     // 后端名（opencv/opencv_dnn/ncnn/qualcomm/自定义）
    std::string detectorId;  // 模型/适配器 ID（yolo_face / yolo_face_int8 / ...）

    std::string modelPath;
    std::string configPath;
    std::string framework;
    std::string outputName;

    int inputW = 320;
    int inputH = 320;
    float scoreThreshold = 0.25f;
    float nmsIouThreshold = 0.45f;
    bool enableKeypoints5 = true;
    bool letterbox = true;
    bool swapRB = true;
    float scale = 1.0f / 255.0f;
    int meanB = 0;
    int meanG = 0;
    int meanR = 0;
    int opencvBackend = 0;
    int opencvTarget = 0;

    std::string ncnnParam;
    std::string ncnnBin;
    std::string ncnnInput = "data";
    std::string ncnnOutput = "output";
    int ncnnThreads = 1;
    bool ncnnLightmode = true;
};

// 嵌入后端统一参数。与 DetectorBackendOptions 分列，避免检测/识别字段互相污染。
struct EmbedderBackendOptions {
    std::string backend;
    std::string embedderId;

    std::string modelPath;
    std::string configPath;
    std::string framework;
    std::string outputName;
    std::string inputName;

    int inputW = 112;
    int inputH = 112;
    std::uint32_t modelVersion = 1;
    std::uint32_t preprocessVersion = 1;

    std::string ncnnParam;
    std::string ncnnBin;
    std::string ncnnInput = "data";
    std::string ncnnOutput = "output";
    int ncnnThreads = 1;
    bool ncnnLightmode = true;
};

// 后端名归一化：小写、'-'/空格 → '_'；历史别名 opencv 统一为 opencv_dnn。
// 注意：不做「未知名字回落到 opencv_dnn」——未知后端必须显式失败，避免静默换后端。
inline std::string normalizeBackendKey(std::string raw) {
    for (char& c : raw) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    std::replace(raw.begin(), raw.end(), '-', '_');
    std::replace(raw.begin(), raw.end(), ' ', '_');
    if (raw == "opencv") return "opencv_dnn";
    return raw;
}

// 适配器「不需要配置」的约定错误串：pipeline 据此区分「该适配器不支持 configure」
// 与「配置失败」。FaceDetector/Embedder 的默认实现即返回它。
inline constexpr const char kConfigureUnsupported[] = "configure_unsupported";

// M3-4：推理后端线程预算。默认取「硬件并发 - 1」（给采集/HTTP/渲染线程留余量），上限 4，
// 避免大核桌面机上 ncnn 默认拉满全部逻辑核饿死服务线程；低核设备至少 1。
// 显式配置的线程数由各适配器在装配时收敛到该上界；<=0 一律视为「自动」（取本值）。
inline int inferenceThreadBudget() {
    const unsigned hw = std::thread::hardware_concurrency();
    const int cores = hw == 0 ? 1 : static_cast<int>(hw);
    return std::clamp(cores - 1, 1, 4);
}

class InferenceBackendRegistry {
public:
    // 工厂返回已配置但尚未 load 的检测器；失败时置 err 并返回 nullptr。
    using DetectorFactory =
        std::function<std::unique_ptr<FaceDetector>(const DetectorBackendOptions&, std::string&)>;
    // 能力自检：requested 表示调用方是否请求了该加速；返回标准契约状态。
    using StatusProvider = std::function<vf_accel::AccelContractStatus(bool requested)>;

    static InferenceBackendRegistry& instance();

    // 幂等注册内置后端（opencv_dnn / ncnn / qualcomm / mpp / opencl）。
    // createDetector/status 会惰性调用，无需显式初始化。
    static void ensureBuiltinRegistered();

    // 注册/覆盖一个后端提供方。factory 可为空（仅提供能力自检，如 mpp/opencl）。
    // 名称经 normalizeBackendKey 归一化；重复注册覆盖旧提供方（测试隔离与热替换用）。
    void registerDetectorBackend(const std::string& name, DetectorFactory factory,
                                 StatusProvider status = StatusProvider());

    // 是否存在可创建检测器的后端（factory 非空）。
    bool hasDetectorBackend(const std::string& name) const;

    // 创建后端检测器。未知后端 → "<key>_backend_unavailable"；ncnn 未编译 → "ncnn_backend_unavailable"。
    std::unique_ptr<FaceDetector> createDetector(const std::string& backend,
                                                 const DetectorBackendOptions& options,
                                                 std::string& err);

    // 查询某个后端的能力状态（requested 参与 reason 计算，语义同 Engine::accelerationStatuses）。
    vf_accel::AccelContractStatus status(const std::string& name, bool requested) const;

    // 可创建检测器的后端名（不含仅自检的 mpp/opencl），按字典序返回。
    std::vector<std::string> listDetectorBackends() const;

private:
    InferenceBackendRegistry() = default;
    InferenceBackendRegistry(const InferenceBackendRegistry&) = delete;
    InferenceBackendRegistry& operator=(const InferenceBackendRegistry&) = delete;

    struct Slot {
        DetectorFactory factory;
        StatusProvider status;
    };

    mutable std::shared_mutex mu_;
    std::unordered_map<std::string, Slot> backends_;
};

}  // namespace vf_core
