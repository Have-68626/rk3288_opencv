#pragma once

// 助手运行时生产装配（Task W1-3 / R-01、W-04）：Win/Linux 共享入口
// src/service/app/win_local_service_main.cpp 在配置与事件日志初始化后构造并持有本类。
// 负责：
//   - 数据目录持久化：AssistantStore（assistant_store.json）与 ScopedTokenRegistry（scoped_tokens.txt）；
//     Linux 由各自的落盘路径收紧为 0600，Windows 落在受保护用户目录（--config 时为配置所在目录）；
//   - 读取 laptop_assistant_pairing.json 并装配 AssistantWsHub 配对密钥与保底 PIN 信封
//     （绝不记录 PSK/PIN/文件内容，失败仅记脱敏事件码）；
//   - 仅通过 HttpFacesServer 现有 setter 注入子能力（无 setHolidayTableLoader）；
//   - 单调时钟后台刷新循环：节假日表评估写入 AssistantStore；天气默认离线（D-03）。
// 全部子能力 fail-closed：单点失败只记事件，不阻断主 HTTP/相机服务启动。

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "vf_service/AssistantStore.h"
#include "vf_service/AssistantWsHub.h"
#include "vf_service/HolidayTableLoader.h"
#include "vf_service/ScopedTokenRegistry.h"
#include "vf_service/WeatherFetcher.h"

namespace vf_service {

class EventLogger;
class HttpFacesServer;

class AssistantRuntime {
public:
    AssistantRuntime();
    ~AssistantRuntime();

    // 持有线程/互斥量，禁止拷贝。
    AssistantRuntime(const AssistantRuntime&) = delete;
    AssistantRuntime& operator=(const AssistantRuntime&) = delete;

    // 初始化存储、Token 注册表与配对文件。dataDir 为空等根本不可用返回 false；
    // 单个子能力失败仅 fail-closed 并记脱敏事件。绝不抛异常。
    bool initialize(const std::filesystem::path& dataDir, const std::filesystem::path& exeDir, EventLogger& events);

    // 仅调用 HttpFacesServer 现有 setter；未就绪的子能力（store/tokens）不注入。
    void attachToHttpServer(HttpFacesServer& http);

    // 启动单调时钟驱动的后台刷新线程（幂等）；stop() 可立即唤醒并 join。
    void startBackgroundRefresh();

    // 幂等：置停止标志、唤醒并 join 刷新线程。析构自动调用。
    void stop();

private:
    void loadPairing();
    void applyEmergencyPin(const PinKdfEnvelope& env);
    void refreshLoop();
    void refreshHolidayOnce();
    void refreshWeatherOnce();
    bool shouldLogRateLimited(std::chrono::steady_clock::time_point& last);

    // 声明顺序即 RAII 构造/析构顺序：存储 -> 网络/节假日 -> 事件与路径 -> 线程/同步状态。
    std::unique_ptr<ScopedTokenRegistry> tokens_;
    std::unique_ptr<AssistantStore> store_;
    AssistantWsHub wsHub_;
    WeatherFetcher weatherFetcher_;
    HolidayTableLoader holidayLoader_;

    EventLogger* events_ = nullptr;
    std::filesystem::path dataDir_;
    std::filesystem::path exeDir_;
    bool initialized_ = false;
    bool storeReady_ = false;
    bool tokensReady_ = false;

    // 天气配置属 Phase 1 已知延期项（D-03）：默认不得发起任何网络请求；
    // 仅当环境变量提供合法有限坐标时才按 10 分钟单调周期抓取。
    bool weatherConfigured_ = false;
    double weatherLat_ = 0.0;
    double weatherLon_ = 0.0;
    std::string weatherCity_;

    std::mutex refreshMu_;
    std::condition_variable refreshCv_;
    std::thread refreshThread_;
    bool stopRequested_ = false;
    bool refreshStarted_ = false;

    // 以下状态仅由刷新线程访问（限频/去重，避免事件日志刷屏）。
    bool holidayLoadFailureLogged_ = false;
    std::chrono::steady_clock::time_point lastHolidayPersistFailLog_{};
    std::chrono::steady_clock::time_point lastWeatherFetchFailLog_{};
    std::chrono::steady_clock::time_point lastWeatherPersistFailLog_{};
};

}  // namespace vf_service
