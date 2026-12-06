#include "vf_service/EventLogger.h"
#include "vf_service/FramePipeline.h"
#include "vf_service/HttpFacesPoster.h"
#include "vf_service/HttpFacesServer.h"
#include "vf_service/Platform.h"
#include "vf_service/WinJsonConfig.h"

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#endif

// OpenCL 守卫：本 TU 未无条件直接 include ocl.hpp（下方为条件 include），
// HAVE_OPENCL 依赖 vf_service 头传递包含；守卫保证无 OpenCL 构建下不引用 cv::ocl 符号。
#if defined(HAVE_OPENCL) && defined(__has_include)
#  if __has_include(<opencv2/core/ocl.hpp>)
#    include <opencv2/core/ocl.hpp>
#  endif
#endif

namespace vf_service {
namespace {

std::atomic<bool> g_running{true};

// 终止回调：只置原子标志（Windows 控制事件与 POSIX 信号共用）。
void onTermination() {
    g_running = false;
}

int findDeviceIndexById(const std::vector<CameraDevice>& devices, const std::wstring& preferredId) {
    if (devices.empty()) return -1;
    if (!preferredId.empty()) {
        for (int i = 0; i < static_cast<int>(devices.size()); i++) {
            if (devices[i].deviceId == preferredId) return i;
        }
    }
    return 0;
}

void ensureCameraRunning(FramePipeline& pipe, const AppConfig& cfg, EventLogger& events) {
    const auto devs = pipe.devices();
    const int deviceIndex = findDeviceIndexById(devs, cfg.camera.preferredDeviceId);
    if (deviceIndex < 0) {
        events.append("camera_no_device", "no_camera_devices");
        return;
    }
    const auto r = pipe.applyCameraSettings(deviceIndex, cfg.camera.width, cfg.camera.height, cfg.camera.fps);
    if (!r.ok) {
        events.append("camera_apply_failed", r.reason);
    } else if (r.rolledBack) {
        events.append("camera_apply_rollback", r.reason);
    } else {
        events.append("camera_apply_ok",
                      "w=" + std::to_string(r.width) + " h=" + std::to_string(r.height) + " fps=" + std::to_string(r.fps));
    }
}

// ── ReloadPolicy 热更新 ──
enum class ChangeKind { None, Camera, Model, Preview, FullRestart };

ChangeKind classifyChange(const AppConfig& prev, const AppConfig& next) {
    // 加速参数变化需要整管线重启
    if (prev.acceleration.enableOpenCL != next.acceleration.enableOpenCL ||
        prev.acceleration.enableMpp != next.acceleration.enableMpp ||
        prev.acceleration.enableQualcomm != next.acceleration.enableQualcomm) {
        return ChangeKind::FullRestart;
    }
    // 相机参数变化（仅切换摄像头，不重建模型）
    if (prev.camera.preferredDeviceId != next.camera.preferredDeviceId ||
        prev.camera.width != next.camera.width ||
        prev.camera.height != next.camera.height ||
        prev.camera.fps != next.camera.fps) {
        return ChangeKind::Camera;
    }
    // 模型参数变化（重建 DNN + Recognizer）
    if (prev.model.faceProfileDir != next.model.faceProfileDir ||
        prev.model.recognition != next.model.recognition ||
        prev.dnn.enable != next.dnn.enable ||
        prev.dnn.modelPath != next.dnn.modelPath ||
        prev.recognition.cascadePath != next.recognition.cascadePath ||
        prev.recognition.databasePath != next.recognition.databasePath) {
        return ChangeKind::Model;
    }
    // 预览/UI 参数变化（仅更新布局）
    if (prev.ui.previewScaleMode != next.ui.previewScaleMode) {
        return ChangeKind::Preview;
    }
    return ChangeKind::None;
}

}  // namespace
}  // namespace vf_service

int main() {
    vf_service::platform::installTerminationHandler(&vf_service::onTermination);

    vf_service::WinJsonConfigStore settings;
    std::string warn;
    settings.initialize(warn);
    settings.startWatching();

    vf_service::AppConfig cfg = settings.current();

    vf_service::EventLogger events;
    // 轮转参数取自配置（与 StructuredLogger 的接线同口径，见 FramePipeline.cpp 的 metrics.open）。
    events.open(cfg.log.logDir, cfg.log.maxFileBytes, cfg.log.maxRollFiles);

#ifndef BUILD_ID
#define BUILD_ID "unknown-dev"
#endif
    events.append("app_start", std::string("version=") + BUILD_ID);

    if (!warn.empty()) events.append("config_init_warn", warn);

    vf_service::FramePipeline pipe;
    pipe.setEventLogger(&events);
#if defined(HAVE_OPENCL) && defined(__has_include)
#  if __has_include(<opencv2/core/ocl.hpp>)
    cv::ocl::setUseOpenCL(cfg.acceleration.enableOpenCL);
#  endif
#endif
    pipe.initialize(cfg);
    pipe.setPreviewLayout(1280, 720, cfg.ui.previewScaleMode);
    vf_service::ensureCameraRunning(pipe, cfg, events);

    vf_service::HttpFacesServer http;
    if (cfg.http.enable) {
        http.start(&pipe, &events, cfg.http.port, &settings);
    }

    vf_service::HttpFacesPoster poster;
    if (cfg.poster.enable) {
        poster.start(&pipe, &events, cfg.poster.postUrl, cfg.poster.throttleMs, cfg.poster.backoffMinMs, cfg.poster.backoffMaxMs);
    }

    std::uint64_t lastAppliedGen = 0;  // 已消费的配置代数（PUT 或外部写入，恰好消费一次）
    while (vf_service::g_running) {
        bool applied = false;
        std::string err;
        // 驱动外部写入热重载（含校验/回滚）；PUT 落盘会自更新 lastWriteTime_，
        // pollReloadOnce 无法据此感知，消费统一由 generation 判定（两来源各一次、无重复/遗漏）
        settings.pollReloadOnce(applied, err);
        const std::uint64_t curGen = settings.generation();

        if (curGen != lastAppliedGen) {
            lastAppliedGen = curGen;
            vf_service::AppConfig next = settings.current();

            if (next.http.enable != cfg.http.enable || next.http.port != cfg.http.port) {
                http.stop();
                if (next.http.enable) http.start(&pipe, &events, next.http.port, &settings);
            }

            const bool posterChanged =
                (next.poster.enable != cfg.poster.enable) ||
                (next.poster.postUrl != cfg.poster.postUrl) ||
                (next.poster.throttleMs != cfg.poster.throttleMs) ||
                (next.poster.backoffMinMs != cfg.poster.backoffMinMs) ||
                (next.poster.backoffMaxMs != cfg.poster.backoffMaxMs);
            if (posterChanged) {
    poster.stop();
                if (next.poster.enable) {
                    poster.start(&pipe, &events, next.poster.postUrl, next.poster.throttleMs, next.poster.backoffMinMs, next.poster.backoffMaxMs);
                }
            }

            // ── ReloadPolicy：按变更类型局部热更新 ──
            auto kind = vf_service::classifyChange(cfg, next);
            switch (kind) {
            case vf_service::ChangeKind::Camera:
            case vf_service::ChangeKind::Model:
                pipe.applyModelAndCameraChanges(cfg, next);
                break;
            case vf_service::ChangeKind::Preview:
                pipe.updatePreviewLayout(next.ui.windowWidth, next.ui.windowHeight,
                    std::to_string(next.ui.previewScaleMode));
                break;
            case vf_service::ChangeKind::FullRestart:
#if defined(HAVE_OPENCL) && defined(__has_include)
#  if __has_include(<opencv2/core/ocl.hpp>)
                cv::ocl::setUseOpenCL(next.acceleration.enableOpenCL);
#  endif
#endif
                pipe.shutdown();
                pipe.initialize(next);
                pipe.setPreviewLayout(1280, 720, next.ui.previewScaleMode);
                vf_service::ensureCameraRunning(pipe, next, events);
                break;
            case vf_service::ChangeKind::None:
            default:
                break;
            }

            cfg = std::move(next);
        } else if (!err.empty()) {
            events.append("config_reload_error", err);
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(200));

    }

    poster.stop();
    http.stop();
    pipe.shutdown();
    events.close();
    settings.stopWatching();
    return 0;
}

