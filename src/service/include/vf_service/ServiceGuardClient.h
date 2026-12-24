#pragma once

// Task W2-3（W-04）：共享服务访问 vf_service_guard 回环控制 API 的客户端抽象。
//
// 设计边界（与控制器裁决一致）：
//  - 跨平台接口：Windows 提供真实实现（Winsock 回环 HTTP/1.1）；其它平台为不可用空桩，
//    保证 linux_local_service 不 include/链接任何 Win32/WinHTTP 头或库。
//  - 配置 fail-closed：host 只接受精确回环字面量（127.0.0.1 / localhost）、port 非 0、
//    token 非空且长度合理；不满足时 isConfigured()==false，且绝不把 token 发往非回环地址。
//  - token 仅驻留内存，绝不写入日志/错误串/返回值。
//  - configure()/request() 绝不抛异常；网络失败、超时、响应非法时由调用方统一映射 503。

#include <cstdint>
#include <string>

namespace vf_service {

class ServiceGuardClient {
public:
    struct Config {
        std::string host = "127.0.0.1";
        std::uint16_t port = 0;
        std::string token;     // 持久 X-VF-Guard-Token（仅内存，绝不打印/记录）
        // 默认 7000ms = 守护 engineStopTimeoutMs(5000ms) 停止/重启等待 + 2s 余量：
        // 守护回环 HTTP 面单线程串行处理请求，stop/restart 最长可等 5s，慢停止与并发 status 排队时
        // 预算过小会在健康守护上误报 503；不可达端口由 connect 拒绝立即返回，不受该预算拖累。
        int timeoutMs = 7000;  // 连接+整体请求上限，避免悬挂
    };

    struct Response {
        bool reachable = false;   // 是否收到 HTTP 响应（含非 200）
        bool available = false;   // reachable && httpStatus == 200
        int httpStatus = 0;
        std::string body;         // guard 原始 JSON 响应体
        // 非完整枚举：成功为空串；失败可能为 service_guard_unavailable / connect_failed / timeout /
        // invalid_request / invalid_response / invalid_action / http_error。
        std::string errorCode;
    };

    ServiceGuardClient();
    explicit ServiceGuardClient(Config cfg);
    void configure(Config cfg);
    bool isConfigured() const;

    Response request(const std::string& method, const std::string& path);
    Response getStatus();                                   // GET /api/guard/status
    Response postEngineAction(const std::string& action);   // POST /api/guard/engine/{start|stop|restart}

    // Windows 为 true；其它平台为 false（Linux 恒走 503 降级）。
    static bool platformSupported();

private:
    Config cfg_;
    bool configured_ = false;
};

}  // namespace vf_service
