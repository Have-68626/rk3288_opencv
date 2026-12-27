#pragma once

// Task W2-1（W-04 / 选项 A 便携隔离契约）：Windows 专属守护核心。
//
// 设计边界：
//  - 仅由 cmake/windows.cmake 编译（vf_service_guard 与 win_unit_tests），Linux 不编本文件。
//  - Win32 句柄全部收在 ServiceGuardCore.cpp 的 Impl 内并用本地 RAII 包装，本头文件不引入
//    windows.h，避免宏污染（NOMINMAX/WIN32_LEAN_AND_MEAN 仍由 target 定义）并方便 W2-2 复用。
//  - 双根路径契约：portable 模式只认 <dataDir>/guard，绝不读 %LOCALAPPDATA%；
//    非便携模式落 %LOCALAPPDATA%/vf_service/guard 并收紧 ACL。
//  - token 只在内存与 0600 级别文件间流转；任何日志/快照/错误串都不得包含 token 原文。

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace vf_service::guard {

struct GuardConfig {
    std::filesystem::path exeDir;
    std::filesystem::path dataDir;
    bool portableMode = false;
    std::vector<std::string> engineArgs;
    std::uint16_t guardPort = 0;

    // 测试接缝（生产默认值不变）：空 ⇒ <exeDir>/win_local_service.exe；空 ⇒ steady_clock。
    std::filesystem::path engineExe;
    std::function<std::int64_t()> monotonicClockMs;
};

struct GuardPaths {
    std::filesystem::path guardDir;
    std::filesystem::path tokenFile;
    std::filesystem::path logFile;
};

// 纯路径解析，不创建目录、不读写环境变量文件：
//  - portable：<dataDir>/guard/{guard_token.txt, engine.log}；dataDir 为空返回全空（绝不回落）。
//  - 非 portable：%LOCALAPPDATA%/vf_service/guard/...（环境变量缺失回落临时目录）。
GuardPaths resolveGuardPaths(const GuardConfig& cfg);

struct GuardSnapshot {
    std::uint64_t pid = 0;
    std::uint16_t port = 0;
    std::string version;
    std::uint64_t uptimeMs = 0;
    std::string lastExitReason;
    std::string health = "stopped";  // running / stopped / backoff
    std::uint32_t restartCount = 0;
    std::uint64_t nextRestartDelayMs = 0;
};

class ServiceGuardCore {
public:
    explicit ServiceGuardCore(GuardConfig cfg);
    ~ServiceGuardCore();
    ServiceGuardCore(const ServiceGuardCore&) = delete;
    ServiceGuardCore& operator=(const ServiceGuardCore&) = delete;

    // 构造时会尝试一次；幂等。失败原因见 lastError()（不含 token 原文）。
    bool initialize(std::string* errorOut = nullptr);

    // 幂等：已运行直接返回 true。拉起固定 engineExe（绝不经过 shell），挂 Job Object，
    // 创建具名停止事件并追加 `--guard-stop-event <name>`。
    bool startEngine();

    // 置人工停止标志抑制自动重启 → SetEvent(停止事件) → 等 timeoutMs → 超时 TerminateProcess。
    bool stopEngine(int timeoutMs);

    // 先停后启；清除人工停止的抑制标志。成功返回 true。
    bool restartEngine(int timeoutMs = 5000);

    GuardSnapshot snapshot() const;
    std::vector<std::string> tailLogs(std::size_t maxLines) const;
    GuardPaths paths() const;
    std::string guardToken() const;
    std::string lastError() const;

    // 第 consecutiveFailures 次连续异常退出后的重启延迟（毫秒）：
    // 1→1000、2→2000、3→5000、4→10000、5+→30000（≤0 按首次处理）。
    static std::uint64_t backoffDelayMsForFailure(unsigned consecutiveFailures);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace vf_service::guard
