#include "vf_service/AssistantRuntime.h"
#include "vf_service/EventLogger.h"
#include "vf_service/FramePipeline.h"
#include "vf_service/HttpFacesPoster.h"
#include "vf_service/HttpFacesServer.h"
#include "vf_service/Platform.h"
#include "vf_service/ServiceCliArgs.h"
#include "vf_service/ServiceGuardClient.h"
#include "vf_service/WinJsonConfig.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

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

#ifdef _WIN32
// Win32 句柄 RAII（本 TU 仅具名停止事件监听需要）。
struct ScopedGuardWinHandle {
    HANDLE h = nullptr;
    ~ScopedGuardWinHandle() {
        if (h != nullptr && h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
    void reset(HANDLE value) {
        if (h != nullptr && h != INVALID_HANDLE_VALUE) CloseHandle(h);
        h = value;
    }
    HANDLE get() const { return h; }
};

// Task W2-1：--guard-stop-event 是 vf_service_guard 注入的内部隐藏参数，不写入 usage
// （ServiceCliArgs.cpp 不在本卡 Allowlist，故在此摘除后再交给通用解析）。名字限制 1..128
// 且只允许事件名常见安全字符，避免把任意字符串当对象名打开。
bool isValidGuardStopEventName(const std::string& name) {
    if (name.empty() || name.size() > 128) return false;
    for (const char c : name) {
        const bool allowed = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                             c == '_' || c == '-' || c == '.' || c == '\\';
        if (!allowed) return false;
    }
    return true;
}

// Task W2-3：读取守护回环配置环境变量（宽字符 → UTF-8）。仅本 TU 内部使用。
std::string readGuardEnvUtf8(const wchar_t* name) {
    const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0) return {};
    std::wstring value(needed, L'\0');
    const DWORD written = GetEnvironmentVariableW(name, value.data(), needed);
    if (written == 0 || written >= needed) return {};
    value.resize(written);
    return vf_service::platform::utf8FromWide(value);
}

// 只接受纯十进制 1..65535；拒绝空白/符号及长度>1 的前导 '0'（避免 08080 之类歧义写法）。
bool parseGuardPort(const std::string& text, std::uint16_t& portOut) {
    if (text.empty() || text.size() > 5) return false;
    if (text.size() > 1 && text.front() == '0') return false;
    unsigned long value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + static_cast<unsigned long>(c - '0');
        if (value > 65535) return false;
    }
    if (value == 0) return false;
    portOut = static_cast<std::uint16_t>(value);
    return true;
}

std::string trimGuardText(std::string s) {
    auto isWs = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!s.empty() && isWs(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && isWs(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

// 有界读取 token 文件首行并 trim（最多读 1024 字节，避免超大首行分配）；
// 长度须在 16..256（与 ServiceGuardClient 配置校验一致）。绝不记录文件内容或路径到日志。
bool readGuardTokenFile(const std::string& utf8Path, std::string& tokenOut) {
    if (utf8Path.empty()) return false;
    const std::wstring widePath = vf_service::platform::wideFromUtf8(utf8Path);
    if (widePath.empty()) return false;
    std::ifstream in(std::filesystem::path(widePath), std::ios::binary);
    if (!in) return false;
    constexpr std::size_t kMaxReadBytes = 1024;
    std::string content(kMaxReadBytes, '\0');
    in.read(content.data(), static_cast<std::streamsize>(kMaxReadBytes));
    const std::streamsize n = in.gcount();
    if (n <= 0) return false;
    content.resize(static_cast<std::size_t>(n));
    const std::size_t newline = content.find('\n');
    if (newline != std::string::npos) content.resize(newline);
    if (!content.empty() && content.back() == '\r') content.pop_back();
    content = trimGuardText(std::move(content));
    if (content.size() < 16 || content.size() > 256) return false;
    tokenOut = std::move(content);
    return true;
}
#endif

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
    auto cliArgs = vf_service::collectServiceCliArgsUtf8(argc, argv);
#ifdef _WIN32
    // 先摘除守护注入的 `--guard-stop-event <name>`，否则通用解析会按未知参数拒绝启动。
    std::string guardStopEventName;
    {
        std::vector<std::string> forwarded;
        forwarded.reserve(cliArgs.size());
        for (std::size_t i = 0; i < cliArgs.size(); ++i) {
            if (cliArgs[i] == "--guard-stop-event") {
                // 仅当后继不像另一个选项时才取值，避免缺值时吞掉后续参数。
                if (i + 1 < cliArgs.size() && cliArgs[i + 1].rfind("--", 0) != 0) {
                    guardStopEventName = cliArgs[++i];
                }
                continue;
            }
            forwarded.push_back(cliArgs[i]);
        }
        cliArgs = std::move(forwarded);
    }
#endif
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

    // B8（便携包 P1-1）：双根路径解析。便携模式（--portable / --data-dir / VF_SERVICE_DATA_DIR）下
    // 只读资产/模型按 exeDir 解析、可写运行态按 dataDir 解析；系统模式保持既有绝对路径行为。
    const std::filesystem::path exeDir = vf_service::platform::executableDir();
    const vf_service::ServicePathRoots pathRoots = vf_service::resolveServicePathRoots(cli, exeDir);
    // M1：改用带 roots 的构造，便携模式下完全跳过 defaultConfigPath() 的宿主机目录探测。
    vf_service::WinJsonConfigStore settings(pathRoots);
    if (cli.hasConfigPath) {
        settings.setConfigPathOverride(pathRoots.explicitConfigPath ? *pathRoots.explicitConfigPath : cli.configPath);
    }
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
    if (pathRoots.portableMode) {
        events.append("portable_mode", "data_dir=" + vf_service::utf8FromWide(pathRoots.dataDir.wstring()));
    }
    // M4-2b：--host 在进程期内固定监听地址（热重载只改端口，沿用该值）。
    const std::string bindHost = cli.hasHost ? cli.host : "127.0.0.1";
    if (cli.hasHost) events.append("cli_host", "host=" + bindHost);
    if (cli.hasWebroot) events.append("cli_webroot_parsed", "本版仅解析，静态根接线另行授权");

    if (!warn.empty()) events.append("config_init_warn", warn);

#ifdef _WIN32
    // Task W2-1：具名停止事件监听。vf_service_guard 在 CreateProcess 前创建事件，这里打开后
    // 起后台线程等待；触发即走与 Ctrl-C 相同的 onTermination()（g_running=false → 正常清理 → 退出码 0）。
    // 打开失败只记脱敏事件，不阻断服务启动。
    std::thread guardStopWatcher;
    if (!guardStopEventName.empty()) {
        if (!vf_service::isValidGuardStopEventName(guardStopEventName)) {
            events.append("guard_stop_event_error", "code=invalid_name");
        } else {
            const std::wstring wideStopName = vf_service::platform::wideFromUtf8(guardStopEventName);
            HANDLE opened = nullptr;
            // 事件按契约先于子进程存在；仍给 1s 重试窗口，容忍调度抖动/启动压力。
            for (int attempt = 0; attempt < 50 && opened == nullptr; ++attempt) {
                opened = OpenEventW(SYNCHRONIZE, FALSE, wideStopName.c_str());
                if (opened != nullptr) break;
                if (!vf_service::g_running.load()) break;
                Sleep(20);
            }
            if (opened == nullptr) {
                events.append("guard_stop_event_error", "code=open_failed");
            } else {
                // 可退出监听线程：200ms 轮询既响应具名事件，也能在其它终止路径置 g_running=false 后退出；
                // 退出前由主线程 join（见下方全部 return 路径），避免进程退出时仍存在活跃线程。
                guardStopWatcher = std::thread([opened]() {
                    vf_service::ScopedGuardWinHandle evt;
                    evt.reset(opened);
                    for (;;) {
                        const DWORD waitResult = WaitForSingleObject(evt.get(), 200);
                        if (waitResult == WAIT_OBJECT_0) {
                            vf_service::onTermination();
                            return;
                        }
                        if (!vf_service::g_running.load()) return;
                    }
                });
            }
        }
    }
#endif

    // Task W1-3（R-01/W-04）：助手运行时生产装配。数据目录取 --config/默认配置所在目录，
    // B8：便携模式固定 <dataDir>/assistant/（与配置/密钥目录解耦，--config 仅覆盖 config.json 与密钥）。
    // 单点失败（存储损坏、配对非法等）只 fail-closed 并记脱敏事件，不阻断主 HTTP/相机服务启动。
    std::filesystem::path assistantDataDir = vf_service::resolveAssistantDataDir(pathRoots, settings.configPath());
    vf_service::AssistantRuntime assistantRuntime;
    if (!assistantRuntime.initialize(assistantDataDir, exeDir, events)) {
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

    // Task W2-3（W-04）：共享服务管理端点所需守护客户端。跨平台声明于 http 之前，
    // 保证 http.stop() 执行时客户端对象仍存活；非 Windows 为空桩（恒 503 service_guard_unavailable）。
    vf_service::ServiceGuardClient guardClient;
#ifdef _WIN32
    {
        // 环境变量显式约定（不新增 CLI 参数）：端口 + token 文件；任一无效则保持未配置，
        // 只让 /api/v1/service/* 返回 503 service_guard_unavailable，不阻断主服务启动。
        // 注意：vf_service_guard 尚未向子进程注入这两个变量（W2-2 范围外），残留衔接见 feature_parity。
        const std::string portText = vf_service::readGuardEnvUtf8(L"VF_SERVICE_GUARD_PORT");
        const std::string tokenFile = vf_service::readGuardEnvUtf8(L"VF_SERVICE_GUARD_TOKEN_FILE");
        std::uint16_t guardPort = 0;
        std::string guardToken;
        const char* configError = nullptr;
        if (!vf_service::parseGuardPort(portText, guardPort)) {
            configError = portText.empty() ? "port_missing" : "port_invalid";
        } else if (!vf_service::readGuardTokenFile(tokenFile, guardToken)) {
            configError = tokenFile.empty() ? "token_file_missing" : "token_file_unreadable";
        }
        if (configError == nullptr) {
            vf_service::ServiceGuardClient::Config guardCfg;
            guardCfg.host = "127.0.0.1";
            guardCfg.port = guardPort;
            guardCfg.token = std::move(guardToken);
            // 7000ms = 守护 engineStopTimeoutMs(5000ms) 停止/重启等待 + 2s 余量；守护控制面
            // 单线程串行处理请求，慢 stop/restart 或并发 status 排队时须留足预算，避免误报 503。
            guardCfg.timeoutMs = 7000;
            guardClient.configure(std::move(guardCfg));
            if (!guardClient.isConfigured()) configError = "config_rejected";
        }
        if (configError == nullptr) {
            events.append("service_guard_configured", "port=" + std::to_string(guardPort));
        } else {
            // 脱敏事件：只记原因码，绝不记录 token 内容。
            events.append("service_guard_config_unavailable", std::string("code=") + configError);
        }
    }
#endif
    vf_service::HttpFacesServer http;
    http.setServiceGuardClient(&guardClient);
    // 仅调用现有 setter 注入助手子能力；WS 会话处理器始终安装（无配对密钥时按未知节点 403 拒绝）。
    assistantRuntime.attachToHttpServer(http);
    assistantRuntime.startBackgroundRefresh();
    if (cfg.http.enable) {
        if (!http.start(&pipe, &events, cfg.http.port, &settings, bindHost)) {
            // M4-2b：非回环绑定缺 token 属启动期安全硬拒绝，进程非零退出（事件已在 start 内脱敏落盘）。
            if (http.lastStartErrorCode() == "insecure_non_loopback_without_token") {
                // 先置停止标志再 join 监听线程（否则它要等满 200ms 轮询才退出）。
                vf_service::onTermination();
#ifdef _WIN32
                if (guardStopWatcher.joinable()) guardStopWatcher.join();
#endif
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

#ifdef _WIN32
    // 循环因 g_running=false 退出 ⇒ 监听线程在 200ms 轮询内自行退出；join 保证无活跃线程收尾。
    if (guardStopWatcher.joinable()) guardStopWatcher.join();
#endif

    poster.stop();
    http.stop();
    assistantRuntime.stop();
    pipe.shutdown();
    events.close();
    settings.stopWatching();
    return 0;
}

