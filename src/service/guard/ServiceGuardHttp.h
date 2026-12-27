#pragma once

// Task W2-2（W-04）：vf_service_guard 的回环控制 HTTP 面与安全内嵌管理页。
//
// 设计边界（与控制器裁决一致）：
//  - 只允许绑定 127.0.0.1（"localhost" 归一为 127.0.0.1）；其它任何主机直接拒绝启动，
//    不创建/不绑定 socket，避免误暴露到局域网或通配地址。
//  - 认证双通道同权：请求头 `X-VF-Guard-Token`（磁盘持久 token）或内存短期会话 Cookie。
//    内存会话由 CSPRNG 生成，独立于持久 token，且绝不出现在 HTML/JS/错误里；
//    控制台只打印一次性回环会话链接。
//  - 写操作额外校验 Host / Sec-Fetch-Site / Origin（拒绝跨站与伪造 Host）。
//  - 本头文件不引入 winsock/windows.h：全部 Win32 细节收在 .cpp 的 Impl 与
//    名为 SocketGuard 的 RAII 包装内（满足 scripts/testing/raii.py 的裸 socket 扫描）。

#include <cstdint>
#include <memory>
#include <string>

namespace vf_service::guard {

class ServiceGuardCore;

struct GuardHttpConfig {
    std::string bindHost = "127.0.0.1";
    std::uint16_t port = 0;           // 0 = 由系统分配临时端口（测试与未指定 --port 时）
    int sessionTtlMs = 300000;        // 内存短期会话有效期（默认 5 分钟）
    int engineStopTimeoutMs = 5000;   // stop/restart 等待引擎退出的超时
};

// 仅接受精确回环主机名："127.0.0.1" 或 "localhost"。
// 空串、0.0.0.0、::、::1、任意具体非回环地址、任意其它主机名一律 false。
bool isAllowedLoopbackBindHost(const std::string& host);

class ServiceGuardHttpServer {
public:
    ServiceGuardHttpServer(ServiceGuardCore& core, GuardHttpConfig cfg);
    ~ServiceGuardHttpServer();
    ServiceGuardHttpServer(const ServiceGuardHttpServer&) = delete;
    ServiceGuardHttpServer& operator=(const ServiceGuardHttpServer&) = delete;

    // 校验仅回环 → bind 127.0.0.1:<port> → 起 accept 线程；失败返回 false 且不留下监听/线程。
    bool start(std::string* errorOut = nullptr);
    // 幂等：关闭监听 socket 唤醒阻塞 accept 并 join 线程，随后释放端口。
    void stop();
    // 当前监听端口；未启动或已 stop 返回 0。
    std::uint16_t boundPort() const;

    // 进程内存短期会话 token（与持久 guardToken 无关）；仅供控制台打印/测试读取，绝不进 HTML。
    std::string sessionTokenForConsole() const;
    std::string consoleSessionLink() const;
    std::string lastError() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace vf_service::guard
