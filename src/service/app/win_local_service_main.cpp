#include "vf_service/AssistantRuntime.h"
#include "vf_service/EventLogger.h"
#include "vf_service/FramePipeline.h"
#include "vf_service/HttpFacesPoster.h"
#include "vf_service/HttpFacesServer.h"
#include "vf_service/Platform.h"
#include "vf_service/ServiceCliArgs.h"
#include "vf_service/WinJsonConfig.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <iostream>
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
    // M4-2a：非相机源（video/images/rtsp）没有物理设备可应用，跳过并避免误报 camera_no_device。
    if (asciiLower(cfg.source.type) != "camera") return;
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

}  // namespace
}  // namespace vf_service

int main(int argc, char** argv) {
#ifndef BUILD_ID
#define BUILD_ID "unknown-dev"
#endif

    // M4-2a：CLI 解析先于任何资源初始化；未知参数/非法端口以退出码 2 结束且不启动服务。
    const auto cliArgs = vf_service::collectServiceCliArgsUtf8(argc, argv);
    vf_service::ServiceCliOptions cli;
    const auto parsed = vf_service::parseServiceCliArgs(cliArgs, cli);
    if (parsed == vf_service::ServiceCliParseResult::Error) {
        // LOG_BYPASS_OK: CLI 入口参数错误，logger 尚未初始化，stderr 是唯一通道
        std::cerr << cli.errorMessage << "\n" << vf_service::serviceCliUsageText();
        return 2;
    }
    if (parsed == vf_service::ServiceCliParseResult::Help) {
        // LOG_BYPASS_OK: CLI --help 输出（logger 尚未初始化）
        std::cout << vf_service::serviceCliUsageText();
        return 0;
    }
    if (parsed == vf_service::ServiceCliParseResult::Version) {
        // LOG_BYPASS_OK: CLI --version 输出（logger 尚未初始化）
        std::cout << "win_local_service " << BUILD_ID << "\n";
        return 0;
    }

    vf_service::platform::installTerminationHandler(&vf_service::onTermination);

    vf_service::WinJsonConfigStore settings;
    if (cli.hasConfigPath) settings.setConfigPathOverride(cli.configPath);
    vf_service::WinJsonConfigStore::CliOverrides overrides;
    if (cli.hasPort) {
        overrides.overrideHttpPort = true;
        overrides.httpPort = cli.port;
    }
    if (cli.hasSource) {
        overrides.overrideSource = true;
        overrides.source = cli.source;
    }
    settings.setCliOverrides(overrides);

    std::string warn;
    settings.initialize(warn);
    settings.startWatching();

    vf_service::AppConfig cfg = settings.current();

    vf_service::EventLogger events;
    // 轮转参数取自配置（与 StructuredLogger 的接线同口径，见 FramePipeline.cpp 的 metrics.open）。
    events.open(cfg.log.logDir, cfg.log.maxFileBytes, cfg.log.maxRollFiles);

    events.append("app_start", std::string("version=") + BUILD_ID + (cli.headless ? " headless=1" : ""));
    if (cli.hasConfigPath) events.append("cli_config_path", vf_service::utf8FromWide(cli.configPath.wstring()));
    // M4-2b：--host 在进程期内固定监听地址（热重载只改端口，沿用该值）。
    const std::string bindHost = cli.hasHost ? cli.host : "127.0.0.1";
    if (cli.hasHost) events.append("cli_host", "host=" + bindHost);
    if (cli.hasWebroot) events.append("cli_webroot_parsed", "本版仅解析，静态根接线另行授权");

    if (!warn.empty()) events.append("config_init_warn", warn);

    // Task W1-3（R-01/W-04）：助手运行时生产装配。数据目录取 --config/默认配置所在目录，
    // 单点失败（存储损坏、配对非法等）只 fail-closed 并记脱敏事件，不阻断主 HTTP/相机服务启动。
    std::filesystem::path assistantDataDir = settings.configPath().parent_path();
    if (assistantDataDir.empty()) assistantDataDir = std::filesystem::current_path();
    vf_service::AssistantRuntime assistantRuntime;
    if (!assistantRuntime.initialize(assistantDataDir, vf_service::platform::executableDir(), events)) {
        events.append("assistant_runtime_init_failed", "code=initialize_failed");
    }

    vf_service::FramePipeline pipe;
    pipe.setEventLogger(&events);
    // M4-10：必须在 initialize 前注入 --headless；FullRestart 复用同一实例时标志保持。
    pipe.setHeadlessMode(cli.headless);
#if defined(HAVE_OPENCL) && defined(__has_include)
#  if __has_include(<opencv2/core/ocl.hpp>)
    cv::ocl::setUseOpenCL(cfg.acceleration.enableOpenCL);
#  endif
#endif
    pipe.initialize(cfg);
    pipe.setPreviewLayout(1280, 720, cfg.ui.previewScaleMode);
    vf_service::ensureCameraRunning(pipe, cfg, events);

    vf_service::HttpFacesServer http;
    // 仅调用现有 setter 注入助手子能力；WS 会话处理器始终安装（无配对密钥时按未知节点 403 拒绝）。
    assistantRuntime.attachToHttpServer(http);
    assistantRuntime.startBackgroundRefresh();
    if (cfg.http.enable) {
        if (!http.start(&pipe, &events, cfg.http.port, &settings, bindHost)) {
            // M4-2b：非回环绑定缺 token 属启动期安全硬拒绝，进程非零退出（事件已在 start 内脱敏落盘）。
            if (http.lastStartErrorCode() == "insecure_non_loopback_without_token") {
                http.stop();
                assistantRuntime.stop();
                pipe.shutdown();
                events.close();
                settings.stopWatching();
                return 1;
            }
            events.append("http_start_failed", "code=" + http.lastStartErrorCode());
        }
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
                if (next.http.enable &&
                    !http.start(&pipe, &events, next.http.port, &settings, bindHost)) {
                    events.append("http_start_failed", "code=" + http.lastStartErrorCode());
                }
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
                // 同一次更新可能同时改相机与翻转；翻转只走 setFlip，不触发重开相机。
                pipe.setFlip(next.camera.flipX, next.camera.flipY);
                break;
            case vf_service::ChangeKind::Source:
                // M4-2a：运行时帧源热切换；同一次更新若还改了模型/相机，先按既有策略消费，
                // 再切换 source（source 优先级最高，但不得吞掉模型热重载）。
                pipe.applyModelAndCameraChanges(cfg, next);
                pipe.switchFrameSource(next.source);
                vf_service::ensureCameraRunning(pipe, next, events);
                pipe.setFlip(next.camera.flipX, next.camera.flipY);
                break;
            case vf_service::ChangeKind::Preview:
                pipe.updatePreviewLayout(next.ui.windowWidth, next.ui.windowHeight,
                    std::to_string(next.ui.previewScaleMode));
                pipe.setFlip(next.camera.flipX, next.camera.flipY);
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
    assistantRuntime.stop();
    pipe.shutdown();
    events.close();
    settings.stopWatching();
    return 0;
}

