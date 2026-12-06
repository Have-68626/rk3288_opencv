// Task 4c（P-WIN-02）：相机会话切换与回滚（自 FramePipeline.cpp 拆出，逻辑未改）。
// 目的：把「设备/格式切换 + 首帧等待 + 失败回滚」从主 TU 剥离；FramePipeline.h 公共接口零变化。
#include "vf_service/FramePipeline.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <optional>
#include <sstream>
#include <thread>

namespace vf_service {

namespace detail {
// 定义见 RuntimeReloadCoordinator.cpp（完整定义在 RuntimeSnapshotInternal.h）。
void resetDetectorForStream(const std::shared_ptr<RuntimeSnapshot>& rt);
}  // namespace detail

std::optional<int> FramePipeline::findExactFormatIndexLocked(int deviceIndex, int width, int height, int fps) const {
    if (deviceIndex < 0 || deviceIndex >= static_cast<int>(devices_.size())) return std::nullopt;
    const auto& fmts = devices_[static_cast<size_t>(deviceIndex)].formats;
    for (size_t i = 0; i < fmts.size(); i++) {
        const auto& f = fmts[i];
        if (f.width == width && f.height == height && f.fps == fps) return static_cast<int>(i);
    }
    return std::nullopt;
}

CameraSwitchResult FramePipeline::startCameraWithRollbackLocked(int deviceIndex, const CameraFormat& desired, int maxTotalMs) {
    using clock = std::chrono::steady_clock;
    CameraSwitchResult out;
    const auto t0 = clock::now();

    int desiredFormatIndex = -1;
    int prevDeviceIndex = -1;
    int prevFormatIndex = -1;
    std::string prevName;
    std::string prevId;
    CameraFormat prevDesired{};

    {
        std::lock_guard<std::mutex> lock(mu_);
        const auto idxOpt = findExactFormatIndexLocked(deviceIndex, desired.width, desired.height, desired.fps);
        if (!idxOpt) {
            out.ok = false;
            std::ostringstream oss;
            oss << "设备不支持 " << desired.width << "x" << desired.height << " @" << desired.fps << "fps";
            if (deviceIndex >= 0 && deviceIndex < static_cast<int>(devices_.size())) {
                const auto& fmts = devices_[static_cast<size_t>(deviceIndex)].formats;
                std::vector<int> fpsList;
                for (const auto& f : fmts) {
                    if (f.width == desired.width && f.height == desired.height && f.fps > 0) fpsList.push_back(f.fps);
                }
                std::sort(fpsList.begin(), fpsList.end());
                fpsList.erase(std::unique(fpsList.begin(), fpsList.end()), fpsList.end());
                if (!fpsList.empty()) {
                    oss << "；该分辨率可用FPS=";
                    for (size_t i = 0; i < fpsList.size(); i++) {
                        if (i) oss << "/";
                        oss << fpsList[i];
                    }
                    oss << "；请在日志中查看设备枚举到的格式列表";
                }
            }
            out.reason = oss.str();
            return out;
        }
        desiredFormatIndex = *idxOpt;
        prevDeviceIndex = activeDeviceIndex_;
        prevFormatIndex = activeFormatIndex_;
        prevDesired = desiredFormat_;
        prevName = activeCameraNameUtf8_;
        prevId = activeCameraIdUtf8_;

        activeDeviceIndex_ = deviceIndex;
        activeFormatIndex_ = desiredFormatIndex;
        desiredFormat_ = desired;
        activeCameraNameUtf8_ = utf8FromWide(devices_[static_cast<size_t>(deviceIndex)].name);
        activeCameraIdUtf8_ = utf8FromWide(devices_[static_cast<size_t>(deviceIndex)].deviceId);
    }

    requestStopCamera();
    if (captureThread_.joinable()) captureThread_.join();
    camera_->close();

    {
        std::lock_guard<std::mutex> lock(cameraSignalMu_);
        cameraSignal_ = 0;
    }

    cameraRunning_ = true;
    captureThread_ = std::thread(&FramePipeline::captureLoop, this);

    bool gotFirstFrame = false;
    bool openFailed = false;
    CameraOpenResult lastOpen{};
    {
        // 真正等待首帧（captureLoop 异步 open+采集 → cameraSignal_==4 成功 / ==3 打开失败），
        // 超时 maxTotalMs 视为切换失败。此前仅检查一次（cameraSignal_ 刚重置为 0）恒判失败。
        std::unique_lock<std::mutex> lock(cameraSignalMu_);
        cameraSignalCv_.wait_for(lock, std::chrono::milliseconds(maxTotalMs),
                                 [&] { return cameraSignal_ == 4 || cameraSignal_ == 3; });
        if (cameraSignal_ == 4) gotFirstFrame = true;
        else if (cameraSignal_ == 3) openFailed = true;
        lastOpen = lastCameraOpenResult_;
    }

    const auto t1 = clock::now();
    const auto cameraMs = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();

    out.width = desired.width;
    out.height = desired.height;
    out.fps = desired.fps;
    out.cameraMs = cameraMs;

    if (!gotFirstFrame) {
        out.ok = false;
        if (openFailed) out.reason = "摄像头打开失败: " + lastOpen.code + " " + lastOpen.message;
        else out.reason = "切换超时：未在目标时间内收到首帧";

        bool rolledBack = false;
        if (prevDeviceIndex >= 0) {
            {
                std::lock_guard<std::mutex> lock(mu_);
                activeDeviceIndex_ = prevDeviceIndex;
                activeFormatIndex_ = prevFormatIndex;
                desiredFormat_ = prevDesired;
                activeCameraNameUtf8_ = prevName;
                activeCameraIdUtf8_ = prevId;
            }

            requestStopCamera();
            if (captureThread_.joinable()) captureThread_.join();
            camera_->close();

            {
                std::lock_guard<std::mutex> lock(cameraSignalMu_);
                cameraSignal_ = 0;
            }

            cameraRunning_ = true;
            captureThread_ = std::thread(&FramePipeline::captureLoop, this);
            rolledBack = true;
        }
        out.rolledBack = rolledBack;
        out.totalMs = cameraMs;
        return out;
    }

    const auto td0 = clock::now();
    // Task 4c：快照解引用移入 RuntimeReloadCoordinator.cpp（完整定义见 RuntimeSnapshotInternal.h），
    // 本 TU 只持有 shared_ptr 并转交，避免内部类型跨 TU 重复定义。
    detail::resetDetectorForStream(runtimeSnapshot());
    const auto td1 = clock::now();
    out.detectorMs = std::chrono::duration_cast<std::chrono::milliseconds>(td1 - td0).count();

    const auto t2 = clock::now();
    const auto totalMs = std::chrono::duration_cast<std::chrono::milliseconds>(t2 - t0).count();
    out.totalMs = totalMs;
    out.ok = (totalMs <= maxTotalMs);
    if (!out.ok) {
        out.reason = "切换耗时超标（已按口径判定失败） total_ms=" + std::to_string(totalMs);
        bool rolledBack = false;
        if (prevDeviceIndex >= 0) {
            {
                std::lock_guard<std::mutex> lock(mu_);
                activeDeviceIndex_ = prevDeviceIndex;
                activeFormatIndex_ = prevFormatIndex;
                desiredFormat_ = prevDesired;
                activeCameraNameUtf8_ = prevName;
                activeCameraIdUtf8_ = prevId;
            }

            requestStopCamera();
            if (captureThread_.joinable()) captureThread_.join();
            camera_->close();

            {
                std::lock_guard<std::mutex> lock(cameraSignalMu_);
                cameraSignal_ = 0;
            }

            cameraRunning_ = true;
            captureThread_ = std::thread(&FramePipeline::captureLoop, this);
            rolledBack = true;
        }
        out.rolledBack = rolledBack;
        return out;
    }

    return out;
}

}  // namespace vf_service
