#include "vf_service/FramePipeline.h"
#include "vf_service/RuntimeBootstrap.h"
#include "vf_service/RuntimeSnapshotInternal.h"

#include "vf_service/DnnSsdFaceDetector.h"
#include "vf_service/ICameraEnumerator.h"
#include "vf_service/ImageSequenceSource.h"
#include "vf_service/OverlayRenderer.h"
#include "vf_service/RtspStreamSource.h"
#include "vf_service/VideoFileSource.h"
#include "vf_service/EventLogger.h"
#include "vf_service/FrameProcessor.h"
#include "vf_service/SideEffectSink.h"
#include "InferenceThrottle.h"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <chrono>
#include <iomanip>
#include <sstream>

namespace vf_service {
namespace {
thread_local const FramePipeline* publishingPipeline = nullptr;
struct PublicationScope {
    const FramePipeline* previous;
    explicit PublicationScope(const FramePipeline* pipeline) : previous(publishingPipeline) { publishingPipeline = pipeline; }
    ~PublicationScope() { publishingPipeline = previous; }
};

// M3-3：预览消费活跃窗口的单调毫秒时间戳（与 ResultPublisher 的判据同口径）。
long long steadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

// M4-1b：SourceConfig → 帧源类型 / 规格 / 实例。type 已在配置解析层归一，这里再兜底一次。
FrameSourceType frameSourceTypeFromConfig(const std::string& raw) {
    const std::string type = asciiLower(raw);
    if (type == "video") return FrameSourceType::VideoFile;
    if (type == "images") return FrameSourceType::ImageSequence;
    if (type == "rtsp") return FrameSourceType::RtspStream;
    return FrameSourceType::Camera;
}

FrameSourceSpec frameSourceSpecFromConfig(const SourceConfig& sc, const CameraConfig& cam) {
    FrameSourceSpec spec;
    spec.type = frameSourceTypeFromConfig(sc.type);
    spec.uri = sc.uri;
    spec.width = cam.width;
    spec.height = cam.height;
    spec.fps = cam.fps;
    spec.loop = sc.loop;
    return spec;
}

std::unique_ptr<IFrameSource> createFrameSourceFromConfig(const SourceConfig& sc, const CameraConfig& cam) {
    switch (frameSourceTypeFromConfig(sc.type)) {
    case FrameSourceType::VideoFile:
        return std::make_unique<VideoFileSource>();
    case FrameSourceType::ImageSequence:
        return std::make_unique<ImageSequenceSource>();
    case FrameSourceType::RtspStream: {
        RtspStreamSettings settings;
        settings.readTimeoutMs = sc.readTimeoutMs;
        settings.reconnectMinMs = sc.reconnectMs;
        // 配置只暴露基准间隔：上限按 16 倍收敛，并夹在 [基准, 60s]。
        const long long maxMs = std::min<long long>(
            std::max<long long>(static_cast<long long>(sc.reconnectMs) * 16, sc.reconnectMs), 60000);
        settings.reconnectMaxMs = static_cast<int>(maxMs);
        return std::make_unique<RtspStreamSource>(settings);
    }
    case FrameSourceType::Camera:
    default:
        return createCameraSource();
    }
}
}

namespace detail {
// Task 4c：RuntimeReloadCoordinator.cpp 的 reloadRuntime 需要判定「当前线程是否处于发布回调」，
// 该 thread_local 的存储仍留在本 TU（PublicationScope 也在本 TU）。
bool isPipelinePublishing(const FramePipeline* pipeline) { return publishingPipeline == pipeline; }
}  // namespace detail

// 不可变运行时快照定义见 vf_service/RuntimeSnapshotInternal.h（Task 4c 拆分后的唯一 ODR 来源）。

std::shared_ptr<RuntimeSnapshot> FramePipeline::runtimeSnapshot() const {
    std::lock_guard<std::mutex> lock(runtimeMu_);
    return runtime_;
}

// 运行时是否已装配（见头文件注释）：判据是 runtime_ 快照是否已建立，而非 running_。
bool FramePipeline::runtimeReady() const {
    std::lock_guard<std::mutex> lock(runtimeMu_);
    return runtime_ != nullptr;
}

void applyFlip(cv::Mat& bgr, bool flipX, bool flipY) {
    if (bgr.empty()) return;
    if (!flipX && !flipY) return;
    int code = 1;
    if (flipX && flipY) code = -1;
    else if (flipY) code = 0;
    else code = 1;
    cv::flip(bgr, bgr, code);
}

FramePipeline::FramePipeline() = default;

FramePipeline::~FramePipeline() {
    shutdown();
}

bool FramePipeline::initialize(const AppConfig& cfg) {
    std::lock_guard<std::mutex> lifecycleLock(lifecycleMu_);
    // 活跃线程持有相机与运行时；重复初始化必须在任何资源突变前拒绝，避免覆盖 joinable 线程。
    if (running_ || captureThread_.joinable() || processThread_.joinable()) return false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        cfg_ = cfg;
        sourceSpec_ = frameSourceSpecFromConfig(cfg.source, cfg.camera);
        // M4-2a：启动即应用持久化翻转初值（旧配置缺键为 false，零行为变化）。
        flipX_ = cfg.camera.flipX;
        flipY_ = cfg.camera.flipY;
    }
    // M4-1b：非 camera 源启动时跳过物理设备枚举/打开；由 initialize 末尾直接拉起采集线程。
    const bool cameraSource = sourceSpec_.type == FrameSourceType::Camera;
    if (cameraSource) {
        camera_ = createCameraSource();
        devices_ = createCameraEnumerator()->enumerateDevices();
    } else {
        camera_ = createFrameSourceFromConfig(cfg.source, cfg.camera);
        {
            std::lock_guard<std::mutex> lock(mu_);
            devices_.clear();
        }
    }

    // 日志初始化（保留）
    if (!logger_.open(cfg.log.logDir, cfg.log.maxFileBytes, cfg.log.maxRollFiles)) {
        std::lock_guard<std::mutex> lock(renderMu_);
        render_.status = "日志打开失败（将继续运行但不会落盘日志）";
    }

    // 装配运行时（委托 RuntimeBootstrap）——替代原有的内联构造
    auto bootstrap = RuntimeBootstrap::build(cfg);
    {
        std::lock_guard<std::mutex> lock(modelsMu_);
        activeModels_ = std::move(bootstrap.models);
    }
    auto snap = std::make_shared<RuntimeSnapshot>();
    snap->recognizer = std::move(bootstrap.recognizer);
    snap->dnn = std::move(bootstrap.detector);
    snap->processor = std::make_shared<FrameProcessor>(snap->recognizer.get());
    {
        std::lock_guard<std::mutex> lock(runtimeMu_);
        runtime_ = std::move(snap);
    }

    // 装配失败的处理：**完整保留**原有的 render_.status 写入（不删、不改 —— 既有显示路径靠它），
    // 在其之后**追加**两件事：
    //  ① 一等化为 degraded_（供 /api/v1/health 只读发布；本批前该告警从不上线）；
    //  ② 落一条 model_init_failed 事件到 EventLogger（落盘可见性）。
    // ⚠️ 两件新增都不改阻断语义：本函数下方仍恒 return true，调用方（两个 main）也仍不检查返回值。
    if (!bootstrap.ok) {
        std::lock_guard<std::mutex> lock(renderMu_);
        render_.status = bootstrap.warning;
    }
    updateDegradedState(bootstrap.ok, bootstrap.warning);
    {
        // 事件落盘：events_ 由 eventsMu_ 保护，EventLogger::append 自身另取自己的 mu_，
        // 不回调 FramePipeline ⇒ 无锁环。必须在 renderMu_ 临界区**之外**（避免锁嵌套）。
        // ⚠️ 落盘可见性只对本地服务成立：本 append 以 events_ 非空为前提，而 events_ 由
        //    win_local_service_main.cpp 注入。旧 Win32 UI 目标已随 Task 4a-2 下线，其初始化顺序
        //    问题不再适用；不要据旧注释推断其它入口的落盘行为。
        //   `POST /api/v1/models/reload` 端点会调 `pipe->reloadRuntime(...)`
        //   （JsonEndpointHandlers.cpp:184）⇒ 该路径的 append 是**可达**的（http.enable 默认 true）。
        //   结论：initialize 的 model_init_failed 只在 win_local_service 落盘；reloadRuntime 的
        //   两个调用方（配置监听经 applyModelAndCameraChanges → FramePipeline.cpp:268，以及上述
        //   HTTP 端点）都能落盘。两处不可一概而论。
        std::lock_guard<std::mutex> lock(eventsMu_);
        if (events_ && !bootstrap.ok) events_->append("model_init_failed", bootstrap.warning);
    }

    // Manifest check（保留——这是运行时自检，不归 bootstrap 管）
    {
        std::lock_guard<std::mutex> lock(modelsMu_);
        checkModelManifestsLocked();
    }

    // 装配 SideEffectSink（纯计算 + 副作用收口）；FrameProcessor 已在 runtime 快照内
    sink_ = std::make_unique<SideEffectSink>(&logger_, &render_);

    running_ = true;
    processThread_ = std::thread(&FramePipeline::processLoop, this);
    if (!cameraSource) {
        {
            std::lock_guard<std::mutex> lock(cameraSignalMu_);
            cameraSignal_ = 0;
        }
        cameraRunning_ = true;
        captureThread_ = std::thread(&FramePipeline::captureLoop, this);
    }
    return true;
}

void FramePipeline::shutdown() {
    std::lock_guard<std::mutex> lifecycleLock(lifecycleMu_);
    running_ = false;
    requestStopCamera();
    frameCv_.notify_all();

    if (captureThread_.joinable()) {
        bool rtspSource = false;
        {
            std::lock_guard<std::mutex> lock(mu_);
            rtspSource = sourceSpec_.type == FrameSourceType::RtspStream;
        }
        // RTSP 源可能阻塞在读帧等待里（最长 readTimeoutMs）；先 close 唤醒再 join，避免关停被拖住。
        // 视频/图片序列的读取有界且 close 与并发 read 存在后端限制，仍保持先 join 再 close。
        if (rtspSource && camera_) camera_->close();
        captureThread_.join();
        if (!rtspSource && camera_) camera_->close();
    }
    if (processThread_.joinable()) processThread_.join();
    logger_.close();
}

std::vector<CameraDevice> FramePipeline::devices() const {
    std::lock_guard<std::mutex> lock(mu_);
    return devices_;
}

std::vector<CameraFormat> FramePipeline::formatsForDeviceIndex(int index) const {
    std::lock_guard<std::mutex> lock(mu_);
    return devices_[static_cast<size_t>(index)].formats;
}

bool FramePipeline::startCameraByIndex(int deviceIndex, int formatIndex) {
    std::lock_guard<std::mutex> lifecycleLock(lifecycleMu_);
    bool cameraSource = true;
    {
        std::lock_guard<std::mutex> lock(mu_);
        cameraSource = sourceSpec_.type == FrameSourceType::Camera;
    }
    // 物理相机需要设备索引与格式；图片序列/视频文件等通用源不依赖设备枚举。
    if (cameraSource) {
        if (deviceIndex < 0) return false;
        std::lock_guard<std::mutex> lock(mu_);
        if (deviceIndex >= static_cast<int>(devices_.size())) return false;
        activeDeviceIndex_ = deviceIndex;
        activeFormatIndex_ = formatIndex;
        if (!devices_[static_cast<size_t>(deviceIndex)].formats.empty() && formatIndex >= 0 &&
            formatIndex < static_cast<int>(devices_[static_cast<size_t>(deviceIndex)].formats.size())) {
            desiredFormat_ = devices_[static_cast<size_t>(deviceIndex)].formats[static_cast<size_t>(formatIndex)];
            desiredFormat_.width = cfg_.camera.width;
            desiredFormat_.height = cfg_.camera.height;
            desiredFormat_.fps = cfg_.camera.fps;
        }
        activeCameraNameUtf8_ = utf8FromWide(devices_[static_cast<size_t>(deviceIndex)].name);
        activeCameraIdUtf8_ = utf8FromWide(devices_[static_cast<size_t>(deviceIndex)].deviceId);
    } else {
        // 非相机源：清空物理设备索引，避免后续相机路径误用陈旧设备。
        std::lock_guard<std::mutex> lock(mu_);
        activeDeviceIndex_ = -1;
        activeFormatIndex_ = -1;
        activeCameraNameUtf8_ = utf8FromWide(sourceSpec_.uri);
        activeCameraIdUtf8_ = activeCameraNameUtf8_;
    }

    requestStopCamera();
    // RTSP 源先 close 唤醒可能阻塞的读帧等待；相机/视频/图片序列仍先 join 再 close。
    bool rtspSource = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        rtspSource = sourceSpec_.type == FrameSourceType::RtspStream;
    }
    if (rtspSource && camera_) camera_->close();
    if (captureThread_.joinable()) captureThread_.join();
    if (!rtspSource && camera_) camera_->close();

    {
        std::lock_guard<std::mutex> lock(cameraSignalMu_);
        cameraSignal_ = 0;
    }

    cameraRunning_ = true;
    captureThread_ = std::thread(&FramePipeline::captureLoop, this);
    return true;
}


CameraSwitchResult FramePipeline::applyCameraSettings(int deviceIndex, int width, int height, int fps, int maxTotalMs) {
    std::lock_guard<std::mutex> lifecycleLock(lifecycleMu_);
    CameraFormat desired;
    desired.width = width;
    desired.height = height;
    desired.fps = fps;
    return startCameraWithRollbackLocked(deviceIndex, desired, maxTotalMs);
}

void FramePipeline::requestStopCamera() {
    cameraRunning_ = false;
}

void FramePipeline::stopCameraLocked() {
    cameraRunning_ = false;
    if (captureThread_.joinable()) captureThread_.join();
    camera_->close();
}

CameraOpenResult FramePipeline::openOnce() {
    FrameSourceSpec spec;
    {
        std::lock_guard<std::mutex> lock(mu_);
        spec = sourceSpec_;
        if (spec.type == FrameSourceType::Camera) {
            if (activeDeviceIndex_ < 0 || static_cast<std::size_t>(activeDeviceIndex_) >= devices_.size()) {
                CameraOpenResult r;
                r.ok = false;
                r.category = ErrorCategory::BackendFailure;
                r.code = "no_device";
                r.message = "没有活动摄像头设备";
                return r;
            }
            spec.uri = devices_[static_cast<std::size_t>(activeDeviceIndex_)].deviceId;
            spec.width = desiredFormat_.width;
            spec.height = desiredFormat_.height;
            spec.fps = desiredFormat_.fps;
        }
    }
    if (!camera_) return CameraOpenResult{false, ErrorCategory::BackendFailure, "no_source", "帧源未装配"};
    SourceOpenResult r;
    camera_->open(spec, r);
    return r;
}

void FramePipeline::setFlip(bool flipX, bool flipY) {
    std::lock_guard<std::mutex> lock(mu_);
    flipX_ = flipX;
    flipY_ = flipY;
}

void FramePipeline::setEventLogger(EventLogger* logger) {
    // ⚠️ 如实口径：本函数在上一批之前是**事实上的 no-op** —— FramePipeline 内的 events_ 只被写入、
    // 从未被读取，因为 FramePipeline 内当时**不存在**任何 events_->append(...) 调用点。本批新增的
    // model_init_failed 事件（initialize / reloadRuntime）是 FramePipeline 侧**首个**真实消费者，
    // 也就是说：设置事件日志器的接线自本批起才真正生效。不要据旧注释以为它早已有消费者。
    // ⚠️ 历史订正（Task 4a-2 后）：旧注释曾断言「全仓 append 仅在 AbcTestRunner / HttpFacesPoster」，
    //   该断言不实；AbcTestRunner 已随旧 Win32 UI 删除，HttpFacesPoster 仍保留并继续写入同一
    //   EventLogger。当前事实：调用方传入的同一个 EventLogger 在 win_local_service_main.cpp 与
    //   HttpFacesPoster.cpp 另有写入点；FramePipeline 内部的 model_init_failed（initialize /
    //   reloadRuntime）是本类首个真实消费者。
    std::lock_guard<std::mutex> lock(eventsMu_);
    events_ = logger;
}

void FramePipeline::setPreviewLayout(int previewW, int previewH, int previewScaleMode) {
    std::lock_guard<std::mutex> lock(previewMu_);
    previewW_ = previewW;
    previewH_ = previewH;
    previewScaleMode_ = previewScaleMode;
}

void FramePipeline::setHeadlessMode(bool enabled) {
    headlessMode_.store(enabled);
}

bool FramePipeline::isHeadlessMode() const {
    return headlessMode_.load();
}

// ── ReloadPolicy 热更新方法 ──

void FramePipeline::applyModelAndCameraChanges(const AppConfig& previous, const AppConfig& next) {
    const bool cameraChanged = previous.camera.preferredDeviceId != next.camera.preferredDeviceId ||
        previous.camera.width != next.camera.width || previous.camera.height != next.camera.height ||
        previous.camera.fps != next.camera.fps;
    const bool modelChanged = previous.model.faceProfileDir != next.model.faceProfileDir ||
        previous.model.recognition != next.model.recognition || previous.dnn.enable != next.dnn.enable ||
        previous.dnn.modelPath != next.dnn.modelPath || previous.recognition.cascadePath != next.recognition.cascadePath ||
        previous.recognition.databasePath != next.recognition.databasePath;
    const bool inferenceChanged = previous.inference.throttleMode != next.inference.throttleMode ||
        previous.inference.intervalMs != next.inference.intervalMs;
    // 一域失败不吞掉另一域请求；两个方法各自负责保留对应的旧可用状态。
    if (modelChanged) reloadRuntime(next);
    if (cameraChanged) switchCamera(next);
    if (inferenceChanged) {
        // 节流配置无需重建运行时；processLoop 每帧从 cfg_ 读取，下一帧即生效。
        std::lock_guard<std::mutex> lock(mu_);
        cfg_.inference = next.inference;
    }
}

void FramePipeline::switchCamera(const AppConfig& cfg) {
    std::lock_guard<std::mutex> lifecycleLock(lifecycleMu_);
    // 从 preferredDeviceId 解析设备索引（与 ensureCameraRunning 逻辑一致）
    int idx = 0;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!cfg.camera.preferredDeviceId.empty()) {
            for (int i = 0; i < static_cast<int>(devices_.size()); i++) {
                if (devices_[static_cast<size_t>(i)].deviceId == cfg.camera.preferredDeviceId) {
                    idx = i;
                    break;
                }
            }
        }
    }

    CameraFormat desired;
    desired.width = cfg.camera.width;
    desired.height = cfg.camera.height;
    desired.fps = cfg.camera.fps;

    // 真正原子替换活动采集源（重启 captureLoop + 失败回滚），
    // 避免仅探测却未真正切换采集管线的问题
    const auto result = startCameraWithRollbackLocked(idx, desired, 300);
    {
        std::lock_guard<std::mutex> lock(renderMu_);
        render_.status = result.rolledBack ? "切换失败已回滚" : (result.ok ? "摄像头已切换" : result.reason);
    }
}

void FramePipeline::switchFrameSource(const SourceConfig& source) {
    std::lock_guard<std::mutex> lifecycleLock(lifecycleMu_);
    if (!running_) return;  // 未装配的管线没有采集线程可切换

    bool oldRtsp = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        oldRtsp = sourceSpec_.type == FrameSourceType::RtspStream;
    }
    requestStopCamera();
    // RTSP 读帧可能阻塞在 readTimeoutMs 内：先 close 唤醒再 join；其余源先 join 再 close。
    if (oldRtsp && camera_) camera_->close();
    if (captureThread_.joinable()) captureThread_.join();
    if (!oldRtsp && camera_) camera_->close();

    CameraConfig cameraCfg;
    FrameSourceSpec newSpec;
    bool cameraSource = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        cfg_.source = source;
        cameraCfg = cfg_.camera;
        sourceSpec_ = frameSourceSpecFromConfig(source, cameraCfg);
        newSpec = sourceSpec_;
        cameraSource = newSpec.type == FrameSourceType::Camera;
        activeDeviceIndex_ = -1;
        activeFormatIndex_ = -1;
        desiredFormat_ = CameraFormat{};
        if (cameraSource) {
            activeCameraNameUtf8_.clear();
            activeCameraIdUtf8_.clear();
        } else {
            devices_.clear();
            activeCameraNameUtf8_ = utf8FromWide(newSpec.uri);
            activeCameraIdUtf8_ = activeCameraNameUtf8_;
        }
    }

    if (cameraSource) {
        camera_ = createCameraSource();
        devices_ = createCameraEnumerator()->enumerateDevices();
        // 相机采集由调用方 ensureCameraRunning → applyCameraSettings 启动（保留失败回滚语义）。
        std::lock_guard<std::mutex> lock(renderMu_);
        render_.status = "帧源已切换为 camera，等待相机应用";
        return;
    }

    camera_ = createFrameSourceFromConfig(source, cameraCfg);
    {
        std::lock_guard<std::mutex> lock(cameraSignalMu_);
        cameraSignal_ = 0;
    }
    cameraRunning_ = true;
    captureThread_ = std::thread(&FramePipeline::captureLoop, this);
    {
        std::lock_guard<std::mutex> lock(renderMu_);
        render_.status = "帧源已切换";
    }
}

void FramePipeline::setCameraForTest(std::unique_ptr<IFrameSource> cam) {
    camera_ = std::move(cam);
}

void FramePipeline::setDevicesForTest(std::vector<CameraDevice> devs) {
    std::lock_guard<std::mutex> lock(mu_);
    devices_ = std::move(devs);
}

void FramePipeline::setFrameSourceSpecForTest(const FrameSourceSpec& spec) {
    std::lock_guard<std::mutex> lock(mu_);
    sourceSpec_ = spec;
}

void FramePipeline::setRecognizerForTest(std::shared_ptr<IRecognizer> rec) {
    // 原子替换快照内 recognizer 并成对重建 processor（旧 processor 持有旧 recognizer 裸指针，
    // 必须一起换避免新旧混用）；仅测试使用，调用时机须在 processLoop 空闲时（见头文件注释）。
    std::lock_guard<std::mutex> lock(runtimeMu_);
    if (!runtime_) return;
    runtime_->recognizer = std::move(rec);
    runtime_->processor = std::make_shared<FrameProcessor>(runtime_->recognizer.get());
}

int FramePipeline::enrollRemainingForTest() const {
    std::lock_guard<std::mutex> lock(mu_);
    return enrollRemaining_;
}


// 降级状态一等化（FACE-ARCWIN-003 可观测性部分）：把 RuntimeBootstrap 的装配结果转成
// degraded_，供 /api/v1/health 只读发布。纯记账，不改任何阻断语义（initialize 仍恒返回 true）。
// 锁序：degradedMu_ → modelsMu_（调用方不得持 renderMu_ / modelsMu_ 进入，见头文件声明）。
void FramePipeline::updateDegradedState(bool bootstrapOk, const std::string& bootstrapWarning) {
    std::lock_guard<std::mutex> lock(degradedMu_);

    // availableFeatures 两种状态下都刷新：正常态即「可用能力清单」，降级态即「幸存的模型」。
    // 取值必须来自 activeModels_ —— initialize/reloadRuntime 在调用本函数前已把
    // BootstrapResult::models **移入** activeModels_，此时读 bootstrap.models 只会拿到空 vector。
    std::vector<std::string> loaded;
    {
        std::lock_guard<std::mutex> modelsLock(modelsMu_);
        for (const auto& m : activeModels_) {
            if (m.status == "loaded") loaded.push_back(m.id);
        }
    }
    degraded_.availableFeatures = std::move(loaded);

    if (bootstrapOk) {
        // 装配成功 ⇒ 清除降级。degradedSinceIso 一并清空，使其在**下次**降级时重新计时；
        // 若残留上一轮时间，会把「本轮已降级多久」报成跨轮累计，误导排查。
        degraded_.active = false;
        degraded_.reasonCode.clear();
        degraded_.warning.clear();
        degraded_.degradedSinceIso.clear();
        return;
    }

    const bool firstEntry = !degraded_.active;
    degraded_.active = true;
    // 契约码固定为 runtime_init_failed：RuntimeBootstrap 只回传「识别器初始化失败」这一事实，
    // 不区分 cascade 文件 / 识别模型（含节点名）/ database 路径，故不臆造 missing_model 等更细的码。
    degraded_.reasonCode = "runtime_init_failed";
    degraded_.warning = bootstrapWarning;
    // degradedSince 语义是「**首次**进入降级」：连续多次失败不刷新，使监控能算持续时长。
    if (firstEntry) degraded_.degradedSinceIso = nowIso8601Local();
}

std::string FramePipeline::runtimeReloadWarning() const {
    std::lock_guard<std::mutex> lock(runtimeMu_);
    return runtimeReloadWarning_;
}


void FramePipeline::updatePreviewLayout(int w, int h, const std::string& scaleMode) {
    // 只更新预览布局，不重建任何线程
    std::lock_guard<std::mutex> lock(previewMu_);
    previewW_ = w;
    previewH_ = h;
    previewScaleMode_ = std::stoi(scaleMode);
}

void FramePipeline::requestEnroll(const std::string& personId) {
    if (personId.empty()) return;
    std::lock_guard<std::mutex> lock(mu_);
    enrollPersonId_ = personId;
    enrollRemaining_ = cfg_.recognition.enrollSamples;
    // 新注册递增代次：处理中的旧命令回写时凭 epoch 差异识别"期间有新注册"，
    // 避免旧命令的递减/完成结果覆盖新请求的计数与 pending 标志（B06-018 残余竞态修复）。
    ++enrollEpoch_;
    enrollRequested_ = true;
}

void FramePipeline::requestClearDb() {
    // 与运行时提交排序，不能在切换的作废窗口中把旧清库请求带给新库。
    std::lock_guard<std::mutex> lock(mu_);
    clearDbRequested_ = true;
}

PersonMutationResult FramePipeline::removePerson(const std::string& personId) {
    std::lock_guard<std::mutex> dbLock(databaseMutationMu_);
    const auto rt = runtimeSnapshot();
    if (!rt || !rt->recognizer) return PersonMutationResult::Failed;
    {
        std::lock_guard<std::mutex> lock(mu_);
        // 命中在途注册：取消并递增代次，防止旧命令回写已删除人员。
        if (enrollRequested_ && enrollPersonId_ == personId) {
            enrollRequested_ = false;
            ++enrollEpoch_;
        }
    }
    const auto result = rt->recognizer->removePerson(personId);
    if (result == PersonMutationResult::Ok && !rt->recognizer->saveDb()) {
        return PersonMutationResult::Failed;
    }
    return result;
}

PersonMutationResult FramePipeline::renamePerson(const std::string& oldPersonId, const std::string& newPersonId) {
    std::lock_guard<std::mutex> dbLock(databaseMutationMu_);
    const auto rt = runtimeSnapshot();
    if (!rt || !rt->recognizer) return PersonMutationResult::Failed;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (enrollRequested_ && enrollPersonId_ == oldPersonId) {
            enrollRequested_ = false;
            ++enrollEpoch_;
        }
    }
    const auto result = rt->recognizer->renamePerson(oldPersonId, newPersonId);
    if (result == PersonMutationResult::Ok && !rt->recognizer->saveDb()) {
        return PersonMutationResult::Failed;
    }
    return result;
}

std::vector<PersonSummary> FramePipeline::listPersons() const {
    std::lock_guard<std::mutex> dbLock(databaseMutationMu_);
    const auto rt = runtimeSnapshot();
    if (!rt || !rt->recognizer) return {};
    return rt->recognizer->listPersonSummaries();
}

void FramePipeline::injectFrameForTest(const cv::Mat& bgr) {
    std::lock_guard<std::mutex> lock(frameMu_);
    latestFrame_ = bgr.clone();
    latestFrameTs_ = 0;
    hasFrame_ = true;
    frameCv_.notify_one();
}

bool FramePipeline::tryGetRenderState(RenderState& out) {
    // M3-3 / M4-10：非 headless 下才刷新活跃窗口；headless 模式禁止激活预览消费。
    if (!isHeadlessMode()) {
        lastPreviewAccessMs_.store(steadyNowMs(), std::memory_order_relaxed);
    }
    std::lock_guard<std::mutex> lock(renderMu_);
    if (render_.bgr.empty()) return false;
    render_.bgr.copyTo(out.bgr);
    out.faces = render_.faces;
    out.fps = render_.fps;
    out.inferMs = render_.inferMs;
    out.dropRate = render_.dropRate;
    out.stride = render_.stride;
    out.timestamp100ns = render_.timestamp100ns;
    out.frameSeq = render_.frameSeq;
    out.status = render_.status;
    return true;
}

void FramePipeline::setRenderStateForTest(const cv::Mat& bgr, const std::vector<FaceMatch>& faces) {
    std::lock_guard<std::mutex> lock(renderMu_);
    render_.bgr = bgr.clone();
    render_.faces = faces;
    render_.frameSeq++;
}

EncodedPreviewCache::JpegPtr FramePipeline::getPreviewJpeg(int quality, std::size_t* encodeCountOut) {
    // M4-10：--headless 模式下禁止刷新活跃窗口与触发 JPEG 编码缓存。
    if (isHeadlessMode()) {
        if (encodeCountOut) *encodeCountOut = previewCache_.encodeCount();
        return nullptr;
    }
    // M3-3：预览 JPEG 消费（HTTP 快照 / MJPEG），无论是否有帧都刷新活跃窗口。
    lastPreviewAccessMs_.store(steadyNowMs(), std::memory_order_relaxed);
    std::uint64_t seq = 0;
    cv::Mat frame;
    {
        std::lock_guard<std::mutex> lock(renderMu_);
        if (render_.bgr.empty()) {
            if (encodeCountOut) *encodeCountOut = previewCache_.encodeCount();
            return nullptr;
        }
        seq = render_.frameSeq;
        // 浅拷贝：保持该帧缓冲存活；发布后该缓冲不再被写入（SideEffectSink 先绘制再 move，
        // 后续发布是整体替换 Mat，不会原地改写旧缓冲），故可在锁外安全编码。
        frame = render_.bgr;
    }
    auto jpeg = previewCache_.getOrEncode(seq, frame, quality, nullptr);
    if (encodeCountOut) *encodeCountOut = previewCache_.encodeCount();
    return jpeg;
}

bool FramePipeline::hasActivePreviewConsumer(long long maxIdleMs) const {
    // M4-10：--headless 模式下恒无活跃预览消费端，阻止 SideEffectSink::publish 叠加绘制。
    if (isHeadlessMode()) return false;
    const long long last = lastPreviewAccessMs_.load(std::memory_order_relaxed);
    if (last == 0) return false;
    return steadyNowMs() - last <= maxIdleMs;
}

bool FramePipeline::snapshotFaces(FacesSnapshot& out) {
    std::lock_guard<std::mutex> lock(renderMu_);
    if (render_.bgr.empty()) return false;
    out.faces = render_.faces;
    out.frameWidth = render_.bgr.cols;
    out.frameHeight = render_.bgr.rows;
    out.timestamp100ns = render_.timestamp100ns;
    out.inferMs = render_.inferMs;
    out.dropRate = render_.dropRate;
    out.stride = render_.stride;
    {
        std::lock_guard<std::mutex> lock(previewMu_);
        out.previewWidth = previewW_;
        out.previewHeight = previewH_;
        out.previewScaleMode = previewScaleMode_;
    }
    return true;
}

std::uint64_t FramePipeline::currentFacesSeq() const {
    std::lock_guard<std::mutex> lock(facesSeqMu_);
    return facesSeq_;
}

bool FramePipeline::waitFacesSeqChanged(std::uint64_t lastSeq, int timeoutMs, std::uint64_t& outSeq) const {
    std::unique_lock<std::mutex> lock(facesSeqMu_);
    facesSeqCv_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this, lastSeq] {
        return facesSeq_ != lastSeq;
    });
    outSeq = facesSeq_;
    return facesSeq_ != lastSeq;
}

bool FramePipeline::lastErrorIsPrivacyDenied() const {
    return lastPrivacyDenied_.load();
}

void FramePipeline::openPrivacySettings() const {
#ifdef _WIN32
    ShellExecuteW(nullptr, L"open", L"ms-settings:privacy-webcam", nullptr, nullptr, SW_SHOWNORMAL);
#endif
}

void FramePipeline::captureLoop() {
    bool flipX = false;
    bool flipY = false;
    bool cameraSource = true;

    {
        std::lock_guard<std::mutex> lock(mu_);
        flipX = flipX_;
        flipY = flipY_;
        cameraSource = sourceSpec_.type == FrameSourceType::Camera;
    }

    lastPrivacyDenied_ = false;
    int reopenBudget = 3;
    CameraOpenResult openRes = openOnce();
    while (!openRes.ok && reopenBudget-- > 0 && running_ && cameraRunning_ && openRes.category == ErrorCategory::BackendFailure) {
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        openRes = openOnce();
    }
    if (!openRes.ok) {
        lastPrivacyDenied_ = (openRes.category == ErrorCategory::PrivacyDenied);
        {
            std::lock_guard<std::mutex> lock(cameraSignalMu_);
            cameraSignal_ = 3;
            lastCameraOpenResult_ = openRes;
        }
        cameraSignalCv_.notify_all();
        FrameLogEntry le;
        le.tsIso8601 = nowIso8601Local();
        {
            std::lock_guard<std::mutex> lock(mu_);
            le.cameraName = activeCameraNameUtf8_;
            le.cameraId = activeCameraIdUtf8_;
        }
        le.errorCategory = openRes.category;
        le.errorCode = openRes.code;
        le.errorMessage = openRes.message;
        logger_.append(le);
        {
            std::lock_guard<std::mutex> lock(renderMu_);
            render_.status = std::string(cameraSource ? "摄像头打开失败: " : "帧源打开失败: ") +
                             openRes.code + " " + openRes.message;
        }
        cameraRunning_ = false;
        return;
    }

    {
        std::lock_guard<std::mutex> lock(renderMu_);
        render_.status = cameraSource ? "摄像头已打开" : "帧源已打开";
    }
    {
        std::lock_guard<std::mutex> lock(cameraSignalMu_);
        cameraSignal_ = 2;
        lastCameraOpenResult_ = openRes;
    }
    cameraSignalCv_.notify_all();

    int consecutiveFail = 0;
    while (running_ && cameraRunning_) {
        cv::Mat bgr;
        std::uint64_t ts = 0;
        FrameReadStatus st;
        bool got = false;
        if (camera_) {
            got = camera_->readFrameBgr(bgr, ts, st);
        } else {
            st.kind = FrameReadStatusKind::Error;
            st.category = ErrorCategory::BackendFailure;
            st.code = "no_source";
            st.message = "帧源未装配";
        }
        if (!got) {
            // 非循环视频/图片序列的正常终点：停止采集而不是按后端故障重试。
            if (st.kind == FrameReadStatusKind::EndOfStream) {
                {
                    std::lock_guard<std::mutex> lock(renderMu_);
                    render_.status = "帧源已播放完毕";
                }
                cameraRunning_ = false;
                break;
            }
            // M4-1b：RTSP 读帧超时由源内部看门狗产生，不累计失败、不触发外层重连；
            // 源自身在后台按指数退避重连，恢复后下一轮读取即可拿到新帧。
            if (st.kind == FrameReadStatusKind::Timeout) {
                {
                    std::lock_guard<std::mutex> lock(renderMu_);
                    render_.status = st.message.empty() ? "帧源读取超时，等待重连"
                                                        : st.message;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                continue;
            }
            lastPrivacyDenied_ = (st.category == ErrorCategory::PrivacyDenied);
            {
                std::lock_guard<std::mutex> lock(renderMu_);
                render_.status = "采集失败: " + st.code + " " + st.message;
            }
            consecutiveFail++;
            if (consecutiveFail == 1) {
                FrameLogEntry le;
                le.tsIso8601 = nowIso8601Local();
                {
                    std::lock_guard<std::mutex> lock(mu_);
                    le.cameraName = activeCameraNameUtf8_;
                    le.cameraId = activeCameraIdUtf8_;
                }
                le.errorCategory = st.category;
                le.errorCode = st.code;
                le.errorMessage = st.message;
                logger_.append(le);
            }
            if (consecutiveFail >= 10 && st.category == ErrorCategory::BackendFailure) {
                if (!cameraSource) {
                    // 文件/图片序列无设备可重连：连续失败即受控停止。
                    {
                        std::lock_guard<std::mutex> lock(renderMu_);
                        render_.status = "帧源连续读取失败，停止采集";
                    }
                    cameraRunning_ = false;
                    break;
                }
                camera_->close();
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                const auto re = openOnce();
                if (!re.ok) {
                    FrameLogEntry le;
                    le.tsIso8601 = nowIso8601Local();
                    {
                        std::lock_guard<std::mutex> lock(mu_);
                        le.cameraName = activeCameraNameUtf8_;
                        le.cameraId = activeCameraIdUtf8_;
                    }
                    le.errorCategory = re.category;
                    le.errorCode = re.code;
                    le.errorMessage = std::string("重连失败: ") + re.message;
                    logger_.append(le);
                    cameraRunning_ = false;
                    break;
                }
                consecutiveFail = 0;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        consecutiveFail = 0;
        {
            std::lock_guard<std::mutex> lock(cameraSignalMu_);
            if (cameraSignal_ != 4) cameraSignal_ = 4;
        }
        cameraSignalCv_.notify_all();

        {
            std::lock_guard<std::mutex> lock(mu_);
            flipX = flipX_;
            flipY = flipY_;
        }
        applyFlip(bgr, flipX, flipY);

        {
            std::lock_guard<std::mutex> lock(frameMu_);
            captureFrameCount_++;
            if (hasFrame_) overwriteDropCount_++;
            latestFrame_ = std::move(bgr);
            latestFrameTs_ = ts;
            hasFrame_ = true;
        }
        frameCv_.notify_one();
    }

    if (camera_) camera_->close();
}

void FramePipeline::processLoop() {
    using clock = std::chrono::steady_clock;
    auto lastFpsT = clock::now();
    std::uint64_t frames = 0;
    double fps = 0.0;
    std::uint64_t lastCap = 0;
    std::uint64_t lastDrop = 0;
    double lastDropRate = 0.0;
    cv::Mat frameBuffer;

    while (running_) {
        // ── 帧获取（保持 captureLoop → processLoop 的缓冲传递机制） ──
        std::uint64_t ts = 0;
        {
            std::unique_lock<std::mutex> lock(frameMu_);
            if (!running_) break;
            frameCv_.wait_for(lock, std::chrono::milliseconds(1000),
                              [this] { return hasFrame_ || !running_; });
            if (!hasFrame_ || !running_) continue;
            frameBuffer = std::move(latestFrame_);
            ts = latestFrameTs_;
            hasFrame_ = false;
        }

        // FPS 与采集覆盖丢帧统计；识别仍逐帧执行，stride 固定为 1。
        frames++;
        const auto now = clock::now();
        const auto dt = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastFpsT).count();
        if (dt >= 1000) {
            fps = (dt > 0) ? (1000.0 * static_cast<double>(frames) / static_cast<double>(dt)) : 0.0;
            frames = 0;
            lastFpsT = now;
            const std::uint64_t cap = captureFrameCount_.load();
            const std::uint64_t drop = overwriteDropCount_.load();
            const std::uint64_t capDelta = cap - lastCap;
            const std::uint64_t dropDelta = drop - lastDrop;
            lastCap = cap;
            lastDrop = drop;
            lastDropRate = (capDelta > 0) ? (static_cast<double>(dropDelta) / static_cast<double>(capDelta)) : 0.0;
        }

        // ── 构建控制命令 ──
        ControlCommand cmd;
        std::shared_ptr<RuntimeSnapshot> rt;
        // enroll 快照在 mu_ 锁内原子读取：enrollRequested_/personId/remaining/epoch 必须来自
        // 同一注册代次；若标志在锁外读、字段在锁内读（TOCTOU），新请求可能被旧命令的
        // 回写吃掉，epoch 守卫也会因"命令携带新 epoch + 旧标志"错配而失效。
        {
            // 命令和运行时必须来自同一次提交，不能取完旧命令后搭配新识别器。
            std::scoped_lock lock(mu_, runtimeMu_);
            rt = runtime_;
            cmd.clearDb = clearDbRequested_.exchange(false);
            cmd.enrollRequested = enrollRequested_.load();
            cmd.enrollPersonId = enrollPersonId_;
            cmd.enrollRemaining = enrollRemaining_;
            cmd.enrollEpoch = enrollEpoch_;
        }
        cmd.detectStride = detectStride_;
        cmd.frameCounter = frameIndex_;
        // E3-2：把 AppConfig.inference 的节流配置随命令下发；解析/钳制与 Engine 同口径。
        cmd.throttleMode = parseInferenceThrottleMode(cfg_.inference.throttleMode);
        cmd.throttleIntervalMs = clampInferenceIntervalMs(cfg_.inference.intervalMs);

        // ── 纯计算（检测/识别/清库/注册） ──
        // 与命令配套的快照保活整个 run()；重载只会作废旧帧的登记计数回写。
        if (!rt) continue;
        // 仅对会写库的命令（登记/清库）取数据库锁：与 reloadRuntime 的候选整库 load 互斥，
        // 保证候选看到的是在途 saveDb 落盘之后的库（不丢在途登记，也不会清库后复活）。
        // 纯识别不取此锁 ⇒ 候选装配期间旧预览继续发布。
        // run() 一结束立即释放，再进 publication 屏障，维持
        // lifecycleMu_ → databaseMutationMu_ → publicationMu_ 的锁序（不可倒置）。
        const bool mutatesDatabase = cmd.clearDb || (cmd.enrollRequested && cmd.enrollRemaining > 0);
        std::unique_lock<std::mutex> databaseLock(databaseMutationMu_, std::defer_lock);
        if (mutatesDatabase) {
            databaseLock.lock();
            // 取锁后复核运行时仍是当前：等待期间可能已成功重载（reload 持此锁完成候选加载
            // 与提交），旧快照不得再把结果写进已切换的空间。
            if (rt != runtimeSnapshot()) continue;
        }
        auto result = rt->processor->run(std::move(frameBuffer), cmd);
        if (databaseLock.owns_lock()) databaseLock.unlock();

        // 成功提交后，旧计算结果不得进入状态、日志或回调；屏障须覆盖下面整段发布。
        std::lock_guard<std::mutex> publicationLock(publicationMu_);
        if (rt != runtimeSnapshot()) continue;
        PublicationScope publicationScope(this);

        // ── 同步已消费命令回成员变量 ──
        detectStride_ = result.consumedCommand.detectStride;
        {
            // 写回 enroll 状态（与 requestEnroll 同锁 mu_，消除跨线程双写数据竞争 B06-018）。
            // epoch 守卫：cmd 携带构建时快照的 enrollEpoch_；回写时若当前 enrollEpoch_ 已递增，
            // 说明 run() 期间有新 requestEnroll 到达——旧命令的递减结果/完成标志不得覆盖新请求
            // 的计数与 pending 标志（修复既有注释承认的残余竞态：旧计数 12→11 覆盖新请求的 12）。
            std::lock_guard<std::mutex> lock(mu_);
            if (result.consumedCommand.enrollEpoch == enrollEpoch_) {
                enrollRemaining_ = result.consumedCommand.enrollRemaining;
                if (!result.consumedCommand.enrollRequested) {
                    enrollRequested_ = false;
                }
            }
        }

        // ── 构建日志条目元数据 ──
        FrameLogEntry le;
        le.tsIso8601 = nowIso8601Local();
        le.frameIndex = frameIndex_++;
        le.fps = fps;
        {
            std::lock_guard<std::mutex> lock(mu_);
            le.cameraName = activeCameraNameUtf8_;
            le.cameraId = activeCameraIdUtf8_;
        }

        // ── 副作用收口 + 渲染态状态文本（bgr/status 同临界区，读侧见原子一致快照） ──
        {
            std::lock_guard<std::mutex> lock(renderMu_);
            // M3-3：无活跃预览消费端时不绘制人脸框（Overlay 只影响像素输出）。
            sink_->publish(result, le, hasActivePreviewConsumer());
            render_.frameSeq++;  // M3-2：整帧提交后推进预览缓存键
            render_.fps = fps;
            render_.inferMs = result.inferMs;
            render_.dropRate = lastDropRate;
            render_.stride = detectStride_;
            render_.timestamp100ns = ts;

            if (result.consumedCommand.clearDb) {
                render_.status = "已清空人脸库";
            }
            if (cmd.enrollRequested) {
                // B06-018/RW3 遗留：epoch 失配时 status 须读当前 pending，避免显示旧注册。
                // 失配表示 run() 期间有新登记或运行时已切换；旧命令的信息不得覆盖当前状态。
                // 当前有 pending 时显示新请求，否则显示模型切换导致的取消。
                // epoch 比较与失配分支读当前 pending 共持一把 mu_ 锁：enrollEpoch_ 与
                // enrollRequested_/enrollPersonId_/enrollRemaining_ 同受 mu_ 保护，原两段相邻
                // 独立锁块合并为一次获取，减少锁开销并消除两次取锁间请求到达的显示不一致。
                bool epochMismatch;
                {
                    std::lock_guard<std::mutex> lock(mu_);
                    epochMismatch = (result.consumedCommand.enrollEpoch != enrollEpoch_);
                    if (epochMismatch) {
                        if (enrollRequested_) {
                            render_.status = "注册中: " + enrollPersonId_
                                + " 还需样本=" + std::to_string(enrollRemaining_);
                        } else {
                            // 成功切换已取消旧登记，不能把未完成采样呈现为注册完成。
                            render_.status = "模型已切换，登记已取消";
                        }
                    }
                }
                if (!epochMismatch) {
                    if (result.consumedCommand.enrollRequested) {
                        // 读 result.consumedCommand（本线程局部值）而非成员 enrollRemaining_，
                        // 消除对 mu_ 保护成员的无锁读；无并发时两者值恒等（上一行写回同一值）
                        render_.status = "注册中: " + cmd.enrollPersonId
                            + " 还需样本=" + std::to_string(result.consumedCommand.enrollRemaining);
                    } else {
                        render_.status = "注册完成: " + cmd.enrollPersonId;
                    }
                }
            }
        }

        // 回调可能再入快照读取接口，必须等渲染状态整帧提交并释放 renderMu_ 后执行。
        sink_->notifyFaces(result.matches);

        // ── 序列通知 ──
        {
            std::lock_guard<std::mutex> lock(facesSeqMu_);
            facesSeq_++;
        }
        facesSeqCv_.notify_all();
    }
}
}  // namespace vf_service

