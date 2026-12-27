#pragma once


#include "Compat.h"

#include <cstdint>
#include <optional>
#include <string>

namespace vf_service {

struct CameraConfig {
    std::wstring preferredDeviceId;
    int width = 640;
    int height = 480;
    int fps = 30;
    // M4-2a：翻转状态纳入配置持久化（PUT /api/v1/camera/flip 写回 config.json）。
    // 默认 false 且保持可选：旧 config.json 缺键时按 false 装载，不触发迁移/拒绝。
    bool flipX = false;
    bool flipY = false;
};

// 通用帧源配置（M4-1b）：top-level `source` 段。
// 兼容契约：未配置 source（旧 config.json）或 type=="camera" 时沿用 camera 段与物理设备逻辑；
// 其余 type 由 FramePipeline 在启动时构造对应 IFrameSource，跳过物理设备枚举。
// uri 为空串时由具体源自行决定（camera 走 camera.preferredDeviceId；video/images 必须显式给路径）。
struct SourceConfig {
    std::string type = "camera";  // camera | video | rtsp | images
    std::wstring uri;
    bool loop = false;
    int readTimeoutMs = 3000;  // rtsp 读帧等待上限；readFrameBgr 不阻塞超过该值
    int reconnectMs = 1000;    // rtsp 断线重连基准间隔（指数退避起点）
};

struct RecognitionConfig {
    std::filesystem::path cascadePath;
    std::filesystem::path databasePath;
    std::filesystem::path arcFaceModelPath;
    // ArcFace OpenCV-DNN 的输入/输出节点名（FACE-ARCWIN-001）。
    // **默认留空**——空串即走 OpenCV「自动默认输入 / 首个输出」兜底，这正是修复本身：
    // 此前该节点名被硬编码为 `data`/`output`（其实是 ArcFaceEmbedderConfig 的 ncnn 字段默认值），
    // 与真实 ONNX 图命名不符，导致推理期抛 `Requested blob "data" not found`（异常被吞 ⇒
    // identify() 恒返回 UNKNOWN）。勿再把 `data`/`output` 作为回退默认值引入。
    std::string arcFaceInputName;
    std::string arcFaceOutputName;
    int minFaceSizePx = 60;
    // **LBPH 专用**阈值：卡方距离，`FaceRecognizer::identify` 用「距离 <= 阈值」判定。
    // 合法区间 = [1, 64]（上界 64 是卡方距离的物理上界，推导见 clampIdentifyThreshold；下界 1 与
    //    三方 schema 的 minimum 同值）。钳制只发生在**上界侧**：`> 64` 的值在解析/序列化两侧均被
    //    clampIdentifyThreshold **只钳不拒**地就地修正为 64 并告警（启动期硬拒会触发 INI 回落清空
    //    用户配置）；`< 1` 的值**不钳** —— JSON 侧仍被 schema 的 `minimum: 1.0` 判**拒**（隔离坏配置
    //    + 默认值启动），只有 INI 读入路径会钳到 1。逐条射程见 clampIdentifyThreshold 的订正说明。
    // ⚠️ 勿把它当作通用阈值传给其它识别后端——历史上 ArcFace 分支曾逐字复用它做**余弦相似度**判定，
    //    导致 `bestSim(∈[-1,1]) >= 55.0` 恒假、识别恒返回 UNKNOWN（FACE-ARCWIN-006 的根因，
    //    即「一个字段被两个量纲不同的后端共用」）。ArcFace 请用下方 identifyThresholdArcFace。
    //    键名/默认值/语义一律保持不变：改名会让既有 config.json 的旧键在启动校验时被直接拒绝。
    double identifyThreshold = 55.0;
    // ArcFace 专用阈值：**余弦相似度**语义（值域 [-1,1]，取 [0,1] 为合法阈值区间）。
    // `ArcFaceWinRecognizer::identify` 用「bestSim >= 阈值」判定，与 identifyThreshold 的量纲无关。
    double identifyThresholdArcFace = 0.45;
    int enrollSamples = 12;
};

struct InferenceConfig {
    std::string throttleMode = "auto";
    int intervalMs = 150;
};

struct DnnConfig {
    bool enable = true;
    std::filesystem::path modelPath;
    std::filesystem::path configPath;
    int inputWidth = 300;
    int inputHeight = 300;
    double scale = 1.0;
    int meanB = 104;
    int meanG = 177;
    int meanR = 123;
    bool swapRB = false;
    double confThreshold = 0.50;
    int backend = 0;
    int target = 0;
};

struct HttpServerConfig {
    bool enable = true;
    int port = 8080;
};

struct HttpPosterConfig {
    bool enable = false;
    // 本服务的人脸接口只接受 GET；推送必须显式配置接收端。
    std::string postUrl;
    int throttleMs = 100;
    int backoffMinMs = 200;
    int backoffMaxMs = 5000;
};

struct LogConfig {
    std::filesystem::path logDir;
    // FACE-CONFIG-017：单份日志文件上限与轮转档数共同决定**单份文件集**的落盘量
    //   （= maxFileBytes × (maxRollFiles + 1)）；服务进程实际写 3 份文件集 —— recognition.csv、
    //   recognition.jsonl（StructuredLogger）与 event_log.jsonl（EventLogger **复用同一对上限、
    //   同一目录**，接线点见 win_local_service_main.cpp 的 events.open(...)）。
    //   Task 4a-2 已下线旧版 UI 目标及其第 4 份 render_metrics.jsonl；预算分母仍按 4 份记账
    //   （3 份核心 + 1 份历史扩展预留），以维持既有配置的钳制行为不变（推导见 kLogFileSetCount）。
    //   两者在解析/序列化两侧均经 clampLogMaxFileBytes / clampLogMaxRollFiles **只钳不拒**地压进
    //   总预算 512 MiB 的**均分额**（= kLogPerSetBudgetBytes = 512 MiB / 4 = 134217728 字节 = 128 MiB；
    //   默认 10 MiB × 6 = 60 MiB 每份，仅占均分额 46.9% ⇒ 健康装载零告警）。
    std::uint64_t maxFileBytes = 10ULL * 1024ULL * 1024ULL;
    int maxRollFiles = 5;
};

struct UiConfig {
    int windowWidth = 1280;
    int windowHeight = 800;
    int previewScaleMode = 0;
};

struct DisplayConfig {
    int outputIndex = 0;
    int width = 0;
    int height = 0;
    std::uint32_t refreshNumerator = 0;
    std::uint32_t refreshDenominator = 1;

    bool vsync = true;
    int swapchainBuffers = 2;
    bool fullscreen = false;
    bool allowSystemModeSwitch = false;

    bool enableSRGB = true;
    double gamma = 2.2;
    int colorTempK = 6500;

    int aaSamples = 1;
    int anisoLevel = 1;
};

struct AccelerationConfig {
    bool enableOpenCL = false;
    bool enableLibyuv = false;
    bool enableMpp = false;
    bool enableQualcomm = false;
};

struct ModelConfig {
    // 非空时以 manifest 装配 SCRFD/ArcFace，模板库按其已校验空间隔离；空值保留旧配置路径。
    std::filesystem::path faceProfileDir;
    std::string detection = "yolo_face";
    std::string recognition = "arcface";
    std::string backend = "opencv_dnn";
    std::string detectorBackend = "opencv_dnn";
    std::string recognitionBackend = "opencv_dnn";
    bool autoFallback = true;
    // 旧入口的 INT8 请求（faceProfileDir 为空时才消费）。profile 入口以 manifest.precision 为准。
    // 消费点：`RuntimeBootstrap::build()`——**仅在 Windows 侧**记一条 `status="disabled"` 的
    // `int8_recognition` 快照（**恒可经 `/api/v1/models` 的 activeModels 观测**）并追加一条启动告警
    // （⚠️ 告警的可见性有条件：`FramePipeline` 只在 `!bootstrap.ok` 时才把它落到 `render_.status` /
    //  health 的 `warning`；识别器装配成功时这条文本不会上线，快照才是恒定的观测面）。
    // ⚠️ **如实口径**：Windows 运行时**没有**可用的 INT8 推理路径（`ArcFaceWinRecognizer` 把后端
    //    定死为 `OpenCvDnn`，而 INT8 产物是 ncnn 的 `.param`/`.bin`；`DnnSsdFaceDetector` 亦无 INT8
    //    入口）⇒ 置 true **不会**真的启用 INT8，只是把「该请求未被满足」变得可见。
    // ⚠️ 本键**不是** `vf_core::FaceInferRequest::int8Enabled` 的生产者：Windows 运行时
    //    （FramePipeline / RuntimeBootstrap）不构造 `FaceInferRequest`，核心 INT8 回落链的生产者是
    //    `vf_cli` 的 `--int8 1|0`（见 src/cpp/main.cpp 与 FaceInferencePipeline.h 的字段注释）。
    //    两者同名但走不同通路，**勿**据此推断「配了就走了核心 INT8 链」。
    // 默认 false ⇒ RuntimeBootstrap 不增减快照/告警，零行为变化。
    bool int8Enabled = false;
};

struct AppConfig {
    std::filesystem::path configPath;
    CameraConfig camera;
    SourceConfig source;
    RecognitionConfig recognition;
    InferenceConfig inference;
    DnnConfig dnn;
    HttpServerConfig http;
    HttpPosterConfig poster;
    LogConfig log;
    UiConfig ui;
    DisplayConfig display;
    AccelerationConfig acceleration;
    ModelConfig model;
};

// 配置热更新类别（M4-2a：自 win_local_service_main.cpp 匿名命名空间迁入，供 main 与测试共用）。
// 判定优先级：FullRestart（加速参数）→ Source → Camera → Model → Preview → None。
// Source 先于 Camera：切换帧源类型时即使 camera 段同时变化，也必须先重建采集源；
// 翻转（flipX/flipY）属 Preview（只调 setFlip，不重开相机），不参与 Camera 判定。
enum class ChangeKind { None, Camera, Model, Preview, Source, FullRestart };
ChangeKind classifyChange(const AppConfig& prev, const AppConfig& next);

// B8（便携包 P1-1）：服务双根路径契约。
// 便携模式：exeDir 为只读资产/模型根，dataDir 为可写运行态根；系统模式（portableMode=false）
// 保持既有全部相对路径按 exeDir 解析与绝对路径回写行为。
struct ServicePathRoots {
    std::filesystem::path exeDir;
    std::filesystem::path dataDir;
    bool portableMode = false;
    std::optional<std::filesystem::path> explicitConfigPath;
};

// 便携模式默认 AppConfig：只读资产/模型指向 exeDir、可写运行态指向 dataDir，
// DNN 默认走 resolvePortableDnnDefaultPath（优先 <exeDir>/models/，兼容 <exeDir>/storage/models/）。
AppConfig makeDefaultAppConfig(const ServicePathRoots& roots);

// A18（FACE-CONFIG-017 补口）：从 INI/默认值装载配置。
// 为什么带可选出参：INI 首装 → JSON 落盘这条路径（WinJsonConfigStore::initialize 的 INI 分支）
//   此前**取不到** env-free 来源快照，只能把已套用 RK_WCFR_* 覆盖的 cfg 落盘 ⇒ 首装即把环境覆盖值
//   烤进 config.json（与 JSON 侧 FACE-CONFIG-017 的修法不对称）。补出参后，调用方可在**套用取值覆盖
//   之前**取到「纯 INI + 默认值 + 路径解析」的来源快照，供落盘侧使用；运行 current() 仍用 env-applied 值。
//   envFreeOut 非空时回填该来源快照；为 nullptr 时行为与旧签名逐字一致（向后兼容既有调用点）。
//   ⚠️ RK_WCFR_CONFIG 是**来源选择**（决定读哪个 INI/配置文件），不是取值覆盖 ⇒ 对快照与运行值同源、一并生效。
//   B8：roots 非空且 portableMode=true 时按双根解析（写型路径落 dataDir、DNN 默认优先 models/）；
//   roots 为空或系统模式时行为与旧签名逐字一致（tests/win 既有 INI 用例依赖）。
AppConfig loadConfigFromIniOrDefault(AppConfig* envFreeOut = nullptr, const ServicePathRoots* roots = nullptr);
bool saveConfigToIni(const AppConfig& cfg);

std::filesystem::path resolvePathFromExeDir(const std::filesystem::path& p);
std::filesystem::path getExeDir();

// B8：双根解析原语（系统模式 portableMode=false 时与旧 resolvePathFromExeDir 行为一致）。
std::filesystem::path resolveReadOnlyAssetPath(const ServicePathRoots& roots, const std::filesystem::path& p);
std::filesystem::path resolveWritableStatePath(const ServicePathRoots& roots, const std::filesystem::path& p);
// 便携模式 DNN 默认模型路径：优先 <exeDir>/models/<fileName>，不存在时兼容回退 <exeDir>/storage/models/<fileName>，
// 两者皆无则返回 <exeDir>/models/<fileName>。
std::filesystem::path resolvePortableDnnDefaultPath(const std::filesystem::path& exeDir, const wchar_t* fileName);
// 便携模式落盘相对路径（I1/N2 安全口径）：先对 p/root 做 lexically_normal() 再按段比较（Windows 大小写不敏感、
// 正/反斜杠等价）。仅当规范后 p 位于 root 之内时返回相对路径；p 与 root 等价（含 p==root 或仅尾分隔符/写法差异）
// 固定返回 "."（重载时由 resolve*Path 规范化回 root 自身，无尾分隔符歧义）。
// `..` 越出 root（如 <root>/../x）、跨盘符、root 相对/空、空 p 均返回 nullopt；已是相对路径且不含 `..`/可疑分量时
// 原样（规范化后）保留，含 `..` 的逃逸式相对路径同样返回 nullopt（调用方按原值落盘）。
// Windows 下对每个分量剔除尾随空格/点后判父目录引用，并保守拒绝含尾随点/空格或首尾空白的可疑分量
// （`".. "`/`".. ."` 等）；POSIX 保持精确 `..` 语义。
std::optional<std::filesystem::path> makePathRelativeToRoot(const std::filesystem::path& p, const std::filesystem::path& root);

// 助手运行时可写存储根：便携模式固定 <dataDir>/assistant；系统模式沿用配置所在目录（配置不在目录内时回落 cwd）。
std::filesystem::path resolveAssistantDataDir(const ServicePathRoots& roots, const std::filesystem::path& configPath);

// ─── 共享工具函数 ────────────────────────────────────────────
// 以下函数供 WinConfig.cpp / WinJsonConfig.cpp 共同使用，避免实现漂移。

// 环境变量读取（Windows wide-char 版本）
std::wstring getEnvW(const wchar_t* name);
// M2-2b：VF_SERVICE_*（主）优先、RK_WCFR_*（旧）回退；旧名命中时最多告警一次。
std::wstring getEnvWFallback(const wchar_t* primary, const wchar_t* legacy);
std::string utf8FromWide(const std::wstring& ws);
std::wstring wideFromUtf8(const std::string& s);

// 推理节流参数规范化
std::string asciiLower(std::string s);
std::string normalizeInferenceThrottleMode(std::string s);
int clampInferenceIntervalMs(int v);

// ── 边界钳制与路径校验（FACE-ARCWIN-010 / FACE-CONFIG-017 / FACE-CONFIG-018）──
// 统一形态与 clampInferenceIntervalMs 一致：**只钳不拒**（路径校验入口本批亦只告警）。
// 为什么一律只钳不拒（承重理由，勿改成「拒绝」）：WinJsonConfigStore::initialize 在**校验失败**时
//   会走 INI 回落 + 写盘 ⇒ 清空用户全部配置。任何新增校验规则若让启动期
//   parseAndValidateSettingsDoc 返回 false，就是给用户造成配置丢失。故越界值一律
//   「warning + 就地修正」，只有 PUT（updateFromJsonBody）才允许拒绝（400）。

// FACE-ARCWIN-010（S-6）：LBPH 卡方距离阈值的物理上下界。
// 上界 64 的推导：LbphEmbedder 每 cell 归一化（Σ=1，共 gridX*gridY = 64 个 cell），
//   chiSquareDistance = 0.5·Σ(a−b)²/(a+b)；由 (a−b)² ≤ (a+b)² 得单 cell 项 ≤ 2 ⇒ 全局上界 64。
//   阈值 > 64 时 `distance <= thr` 恒真、阈值形同虚设。
// 下界 1.0 = 运行时 schema 的 minimum（JsonSchemaValidator.cpp），与 config.schema.json /
//   openapi.yaml 三方同值 ⇒ clamp 输出**恒**落在 schema 合法区间内，杜绝「钳完仍不合法 ⇒ 启动校验
//   被拒 ⇒ 清空配置」的死角。**不**取 0：取 0 就必须同步把三方 minimum 放宽到 0，而 docs/ 侧本批
//   已由另一代理收口、不在本次改动射程内（详见 WinConfig.cpp 定义处的取舍说明）。
// 这两个常量同时被 WinConfig.cpp 与 WinJsonConfig.cpp（规范化告警文本）使用 ⇒ 置于头文件。
inline constexpr double kIdentifyThresholdMin = 1.0;
inline constexpr double kIdentifyThresholdMax = 64.0;
double clampIdentifyThreshold(double v);

// FACE-CONFIG-017（S-3）：log 段写放大总预算。
// 落盘面按**最多 4 份文件集**记账，各写 maxFileBytes × (maxRollFiles + 1) 字节：
//   服务进程实际写 3 份 —— recognition.csv 与 recognition.jsonl（StructuredLogger）、
//   event_log.jsonl（EventLogger —— 随 cfg.log.maxFileBytes / maxRollFiles 接线，见
//   win_local_service_main.cpp 的 events.open(...)）；第 4 份为历史扩展预留。
//   Task 4a-2 已下线旧版 UI 目标（win_camera_face_recognition）及其 render_metrics.jsonl。
// 份数仍取 4（**取历史最大值上界，勿退回按当前进程计数**）：预算分母一旦缩小，
//   kLogPerSetBudgetBytes 会变大、进而放宽 clampLogMaxFileBytes / clampLogMaxRollFiles 的生效上界，
//   使**既有配置**的钳制行为发生变化；维持 4 是为了让升级前后同一份 config.json 的钳制结果保持一致。
//   ⚠️ 未来若新增第 5 份日志，必须同步把 kLogFileSetCount 调到 5（「预算口径漏算一份」正是本项
//   原始缺陷形态，历史上漏的是 EventLogger 复用的那一份）。
// 预算取 512 MiB **总预算**（kLogBudgetBytes），四份均分 ⇒ 单份均分额 kLogPerSetBudgetBytes =
//   512 MiB / 4 = 134217728 字节（整除，余数 0），最坏实占磁盘 = 4 × 134217728 = 536870912 字节 =
//   512 MiB。改动前（无总预算钳制、schema 允许单份 1 GiB × 1001）最坏实占磁盘约 4 TiB
//   ⇒ 可通过配置造成磁盘耗尽。
// 总预算取 512 MiB 的理由：
//   · 与默认配置相容——默认每份 10 MiB × (5 + 1) = 60 MiB，仅占均分额 134217728 的 46.9%
//     ⇒ 既有默认部署**零告警**（「健康装载必须零告警」是硬约束，见 initialize 的 warnOut 语义）；
//   · 有明确上界且可解释——最坏实占磁盘 = 512 MiB（四份**合计**），相对改动前的最坏约 4 TiB；
//   · 单份预留 2.13× 余量，正常调大轮转档位的用户不会被误钳。
// maxFileBytes 的上界取**均分额的一半**：maxRollFiles 的 schema 下界是 1，即单份日志至少要占
//   maxFileBytes × 2；若只钳 maxRollFiles，maxFileBytes 取 schema 允许的 1 GiB 时乘积下界已是
//   2 GiB > 均分额 ⇒ 均分额无法成立。故必须同时给 maxFileBytes 留出「×2 后仍不超均分额」的空间。
// **只压上界、不抬下界**：下界（1024 / 1）属既有 schema 契约，放宽会改变「既有非法配置被拒」的语义。
// ⚠️ 份数一旦变化（新增第 5 份日志 / 退回 3 份），**必须**同步改下文两个常量 —— 「预算口径漏算
//   一份」正是本项要修的原始缺陷形态（历史上漏的是 EventLogger 复用的那一份）。
inline constexpr std::uint64_t kLogBudgetBytes = 512ULL * 1024ULL * 1024ULL;
// 落盘面记账份数：当前服务进程写 3 份（recognition.csv + recognition.jsonl + event_log.jsonl），
//   第 4 份为历史扩展预留（旧版 UI 的 render_metrics.jsonl 已随 Task 4a-2 下线）。
// ⚠️ 维持 4 不变是**有意的向后兼容口径**：该常量参与 clamp 上界推导，改回 3 会放宽生效上限、
//   改变既有 config.json 的钳制结果与告警行为（FACE-CONFIG-017 的 64 MiB 数值断言也按 4 钉死）。
//   既有配置若超过生效上界（maxFileBytes > 64 MiB 或 maxRollFiles > 11）仍会在启动装载时被
//   **只钳不拒**地收敛并产生告警（configStatus 转 degraded）。
//   未来新增第 5 份日志时必须同步 +1（历史上漏算过 EventLogger 复用的一份）。
inline constexpr std::uint64_t kLogFileSetCount = 4;
// 单份文件集的均分额 = 总预算 / 份数 = 536870912 / 4 = 134217728（整除，恒 ≤ 总预算）。
inline constexpr std::uint64_t kLogPerSetBudgetBytes = kLogBudgetBytes / kLogFileSetCount;
inline constexpr std::uint64_t kLogMaxFileBytesCap = kLogPerSetBudgetBytes / 2;
std::uint64_t clampLogMaxFileBytes(std::uint64_t v);
int clampLogMaxRollFiles(std::uint64_t maxFileBytes, int v);

// FACE-CONFIG-018（S-1）：配置路径强化校验。
// Strict：调用方会对违规**拒绝**（本批仅 PUT 路径可用；启动期绝不可用——见上「只钳不拒」）；
// Warn  ：调用方只**告警**（启动期 / 热重载）。
// ⚠️ 两档的**判据完全相同**（只判 `..` 段），差别只在调用方的处置；绝对路径在两档下都**不**判违规
//   （绝对路径是本项目官方用法，理由见 WinConfig.cpp 定义处的取舍说明）。
// 返回 true = 通过（无违规）；false 时 reasonOut 说明原因。
enum class PathPolicy { Strict, Warn };
bool checkConfigPath(const std::filesystem::path& p, PathPolicy pol, std::string& reasonOut);

// B8 便携可写根白名单：便携模式下写型路径（databasePath / logDir）必须落在 dataDir 内。
// 空路径/不含父目录引用的相对路径合法；绝对路径须经规范化后位于 dataDir 内；
// 越出 dataDir 的绝对路径、UNC/跨盘符、含 `..` 或 Windows 可疑分量的相对路径返回 false。
bool checkPortableWritablePath(const std::filesystem::path& p,
                               const std::filesystem::path& dataDir,
                               std::string& reasonOut);

}  // namespace vf_service

