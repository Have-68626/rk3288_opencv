#include "vf_service/FrameProcessor.h"
#include "vf_service/IRecognizer.h"
#include "vf_service/FaceRecognizer.h"   // FaceMatch 完整定义（IRecognizer 仅前向声明）

#include <algorithm>
#include <chrono>
#include <utility>

namespace vf_service {
namespace {

// E3-2：框首帧即可输出（保持现有每帧可见性）；身份仍由 TrackCoordinator 的
// 「连续 3 次实际识别」固定门槛决定。
pipeline::TrackConfig frameProcessorTrackConfig() {
    pipeline::TrackConfig cfg;
    cfg.stableFrames = 1;
    return cfg;
}

long long steadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

pipeline::DetectedFace toDetectedFace(const FaceMatch& fm) {
    pipeline::DetectedFace face;
    face.bbox = fm.rect;
    // 未接受的结果不携带可信身份；显式归一为 Unknown，避免 "UNKNOWN" 被当作稳定身份。
    face.identityId = fm.accepted ? fm.personId : "Unknown";
    face.confidence = static_cast<float>(fm.confidence);
    face.isAuthenticated = fm.accepted;
    return face;
}

DetectMatch toDetectMatch(const pipeline::TrackView& view) {
    DetectMatch match;
    match.bbox = view.bbox;
    match.confidence = view.stableConfidence;
    const bool identified = !view.stableId.empty() && view.stableId != "Unknown";
    // 对外标签保持既有大小写约定：未识别一律 "UNKNOWN"。
    match.personId = identified ? view.stableId : "UNKNOWN";
    match.isIdentified = identified;
    return match;
}

std::vector<DetectMatch> toDetectMatches(const std::vector<pipeline::TrackView>& views) {
    std::vector<DetectMatch> matches;
    matches.reserve(views.size());
    for (const auto& view : views) matches.push_back(toDetectMatch(view));
    return matches;
}

}  // namespace

// ──────────────────────────────────────────────
// 构造函数：持非拥有指针，调用方保证生命周期
// ──────────────────────────────────────────────
FrameProcessor::FrameProcessor(IRecognizer* recognizer)
    : recognizer_(recognizer), tracks_(frameProcessorTrackConfig()) {}

// ──────────────────────────────────────────────
// run()：纯计算入口
// 1. 消费清库/注册命令（与推理节流无关；保持既有命令顺序）
// 2. 按 detectStride + 推理节流决定本帧是否调用 identify
// 3. 实际推理 → TrackCoordinator(detectionRan=true)；跳过 → detectionRan=false 保留轨迹
// 4. 把确认轨迹映射为 DetectMatch 返回
// ──────────────────────────────────────────────
FrameResult FrameProcessor::run(cv::Mat bgr, ControlCommand& cmd) {
    FrameResult result;
    const int frameIndex = cmd.frameCounter;
    cmd.frameCounter++;
    cmd.detectStride = std::max(1, cmd.detectStride);

    // 无识别器：不能处理任何命令，也不能推理。保持“返回空结果而非崩溃”的边界。
    if (!recognizer_) {
        lastInferMs_ = 0.0;
        result.drawFrame = std::move(bgr);
        result.consumedCommand = cmd;
        result.inferMs = 0.0;
        return result;
    }

    // ── 清库 / 注册命令（先消费，与是否推理无关）──
    if (cmd.clearDb) {
        recognizer_->clearDb();
        cmd.clearDb = false;  // 已消费
    }
    if (cmd.enrollRequested && cmd.enrollRemaining > 0) {
        int taken = 0;
        if (recognizer_->enrollFromFrame(cmd.enrollPersonId, bgr, 1, taken) && taken > 0) {
            cmd.enrollRemaining -= taken;
            recognizer_->saveDb();
        }
        if (cmd.enrollRemaining <= 0) {
            cmd.enrollRequested = false;
        }
    }

    // 空帧：跳过推理与跟踪，但仍把帧交给预览。
    if (bgr.empty()) {
        lastInferMs_ = 0.0;
        result.drawFrame = std::move(bgr);
        result.consumedCommand = cmd;
        result.inferMs = 0.0;
        return result;
    }

    const long long nowMs = steadyNowMs();
    const int intervalMs = clampInferenceIntervalMs(cmd.throttleIntervalMs);
    if (cmd.throttleMode != lastThrottleMode_ || intervalMs != lastThrottleIntervalMs_) {
        // 配置变更（含配置热重载）：立即恢复一次推理，避免旧窗口继续跳过。
        hasLastInfer_ = false;
        lastThrottleMode_ = cmd.throttleMode;
        lastThrottleIntervalMs_ = intervalMs;
    }
    const bool strideDue = (cmd.detectStride <= 1) || (frameIndex % cmd.detectStride == 0);
    const bool throttleDue = (cmd.throttleMode == InferenceThrottleMode::Off) || !hasLastInfer_ ||
                             (nowMs - lastInferSteadyMs_ >= intervalMs);

    std::vector<DetectMatch> matches;
    if (strideDue && throttleDue) {
        const auto inferStart = std::chrono::steady_clock::now();
        std::vector<FaceMatch> faceMatches = recognizer_->identify(bgr);
        lastInferMs_ = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - inferStart).count();
        lastInferSteadyMs_ = nowMs;
        hasLastInfer_ = true;

        std::vector<pipeline::DetectedFace> faces;
        faces.reserve(faceMatches.size());
        for (const auto& fm : faceMatches) faces.push_back(toDetectedFace(fm));
        matches = toDetectMatches(tracks_.update(faces, nowMs, true));
        result.inferMs = lastInferMs_;
    } else {
        // 调度跳过：不计缺失、不新建/匹配；已确认轨迹继续对外输出（避免闪框）。
        matches = toDetectMatches(tracks_.update({}, nowMs, false));
        result.inferMs = 0.0;
    }

    result.drawFrame = std::move(bgr);
    result.matches = std::move(matches);
    result.consumedCommand = cmd;
    result.hasMatch = !result.matches.empty();
    return result;
}

}  // namespace vf_service
