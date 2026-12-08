#include "pipeline/ResultPublisher.h"
#include <algorithm>
#include <chrono>

namespace pipeline {

namespace {
long long steadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
}  // namespace

ResultPublisher::ResultPublisher() {}

long long ResultPublisher::nowMs() const {
#ifdef VF_ENABLE_TEST_SEAMS
    if (nowFn_) return nowFn_();
#endif
    return steadyNowMs();
}

bool ResultPublisher::consumerActiveLocked(long long now, long long maxIdleMs) const {
#ifdef VF_ENABLE_TEST_SEAMS
    if (forcedConsumerActive_.has_value()) return *forcedConsumerActive_;
#endif
    return hasConsumer_ && now - lastConsumerMs_ <= maxIdleMs;
}

bool ResultPublisher::hasActiveConsumer(long long maxIdleMs) const {
    std::lock_guard<std::mutex> lk(renderMu_);
    return consumerActiveLocked(nowMs(), maxIdleMs);
}

#ifdef VF_ENABLE_TEST_SEAMS
void ResultPublisher::setNowFnForTest(std::function<long long()> fn) {
    nowFn_ = std::move(fn);
}

void ResultPublisher::setPreviewConsumerActiveForTest(bool active) {
    std::lock_guard<std::mutex> lk(renderMu_);
    forcedConsumerActive_ = active;
}

std::uint64_t ResultPublisher::storedFramesForTest() const {
    std::lock_guard<std::mutex> lk(renderMu_);
    return storedFrames_;
}

std::uint64_t ResultPublisher::drawApplicationsForTest() const {
    std::lock_guard<std::mutex> lk(renderMu_);
    return drawApplications_;
}
#endif

void ResultPublisher::setCallback(TextCallback cb) {
    std::lock_guard<std::mutex> lk(cbMu_);
    callback_ = std::move(cb);
}

void ResultPublisher::publish(FrameOutcome&& outcome) {
    // 节流只依赖单调钟：即使调用方在 events 中携带 system_clock 时间戳，也不得参与判据。
    const long long now = nowMs();

    // 锁内复制回调快照、锁外调用：换回调与发布并发时，正在执行的回调不被 setCallback 销毁
    TextCallback cb;
    {
        std::lock_guard<std::mutex> lk(cbMu_);
        cb = callback_;
    }
    if (cb) {
        if (outcome.tracks.empty()) {
            if (!hasLastNoFace_ || now - lastNoFaceMs_ > 2000) {
                lastNoFaceMs_ = now;
                hasLastNoFace_ = true;
                cb("NO_FACE");
            }
        } else if (outcome.tracks.size() > 1) {
            if (!hasLastMulti_ || now - lastMultiMs_ > 650) {
                lastMultiMs_ = now;
                hasLastMulti_ = true;
                std::string msg = "FACES " + std::to_string(outcome.tracks.size());
                for (const auto& t : outcome.tracks) {
                    msg += " T" + std::to_string(t.trackId) + "=" + t.stableId;
                    if (t.stableId != "Unknown") {
                        msg += "(" + std::to_string(static_cast<int>(t.stableConfidence * 100)) + "%)";
                    }
                }
                cb(msg);
            }
        } else {
            const auto& t = outcome.tracks[0];
            if (t.identityPending) {
                if (!hasLastPending_ || now - lastPendingMs_ > 800) {
                    lastPendingMs_ = now;
                    hasLastPending_ = true;
                    cb("RECOGNIZING");
                }
            } else if (t.stableId != "Unknown") {
                if (!hasLastVerified_ || now - lastVerifiedMs_ > 800) {
                    lastVerifiedMs_ = now;
                    hasLastVerified_ = true;
                    cb("VERIFIED " + t.stableId + " " +
                        std::to_string(static_cast<int>(t.stableConfidence * 100)) + "%");
                }
            } else {
                if (!hasLastUnknown_ || now - lastUnknownMs_ > 1200) {
                    lastUnknownMs_ = now;
                    hasLastUnknown_ = true;
                    cb("AUTH_FAIL Unknown");
                }
            }
        }
    }

    // 发布渲染帧 — 使用移动语义，消除深拷贝；绘制命令随帧一同保存，像素合成延迟到读取端。
    // M3-3：无活跃渲染消费端（无预览轮询且 RTMP 未推流）时不保存整帧与命令——
    // Engine 侧同时跳过克隆与命令合成，此处为发布器侧的第二道门控。
    if (!outcome.renderFrame.empty()) {
        std::lock_guard<std::mutex> lk(renderMu_);
        if (consumerActiveLocked(nowMs(), 500)) {
            renderFrame_ = std::move(outcome.renderFrame);
            drawCommands_ = std::move(outcome.drawCommands);
            renderSeq_++;
#ifdef VF_ENABLE_TEST_SEAMS
            ++storedFrames_;
#endif
        }
    }
}

bool ResultPublisher::getRenderFrame(cv::Mat& out, uint64_t& seq) {
    std::lock_guard<std::mutex> lk(renderMu_);
    // M3-3：无论本次是否有新帧，都刷新消费端活跃窗口（预览线程每帧轮询即保持活跃）。
    hasConsumer_ = true;
    lastConsumerMs_ = nowMs();
    if (renderFrame_.empty()) return false;
    if (renderSeq_ == seq) return false;
    renderFrame_.copyTo(out);
    // M1-2（契约 #2）：在返回给消费者的副本上应用绘制命令（惰性、每次返回只合成一次）。
    if (!drawCommands_.empty()) {
        applyDrawCommands(out, drawCommands_);
#ifdef VF_ENABLE_TEST_SEAMS
        ++drawApplications_;
#endif
    }
    seq = renderSeq_;
    return true;
}

}  // namespace pipeline
