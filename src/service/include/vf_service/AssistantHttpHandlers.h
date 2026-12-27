#pragma once

// 助手 REST API（A2-3）：Admin（Token/PIN/策略/节点）、L0 只读感知面、L1 受限写入面。
// L2 绝对禁止面（远程解锁 / PIN 导出 / PSK 读取 / 模板导出）在协议层不注册任何路由。

#include <chrono>
#include <functional>
#include <mutex>

#include "EndpointRegistry.h"

namespace vf_service {

// L0 视觉帧按需抓取限频器：严格基于 std::chrono::steady_clock（零墙钟依赖）。
class AssistantFrameRateLimiter {
public:
    explicit AssistantFrameRateLimiter(std::chrono::milliseconds minInterval = std::chrono::milliseconds(1000));

    // 距上次允许间隔已满返回 true 并记录本次时间；否则返回 false。
    bool tryAcquire();
    void reset();
    void setClockForTesting(std::function<std::chrono::steady_clock::time_point()> clock);

private:
    std::mutex mu_;
    std::chrono::milliseconds minInterval_;
    bool hasLast_ = false;
    std::chrono::steady_clock::time_point last_{};
    std::function<std::chrono::steady_clock::time_point()> clock_;
};

namespace handlers {

// Admin（AuthScope::Admin）
HttpFacesServer::HttpResponse handleAssistantListTokens(const HttpFacesServer::HttpRequest& req,
                                                        EndpointContext& ctx);
HttpFacesServer::HttpResponse handleAssistantIssueToken(const HttpFacesServer::HttpRequest& req,
                                                        EndpointContext& ctx);
HttpFacesServer::HttpResponse handleAssistantRevokeToken(const HttpFacesServer::HttpRequest& req,
                                                         EndpointContext& ctx);
HttpFacesServer::HttpResponse handleAssistantPutPin(const HttpFacesServer::HttpRequest& req, EndpointContext& ctx);
HttpFacesServer::HttpResponse handleAssistantGetPolicy(const HttpFacesServer::HttpRequest& req,
                                                       EndpointContext& ctx);
HttpFacesServer::HttpResponse handleAssistantPutPolicy(const HttpFacesServer::HttpRequest& req,
                                                       EndpointContext& ctx);
HttpFacesServer::HttpResponse handleAssistantListNodes(const HttpFacesServer::HttpRequest& req,
                                                       EndpointContext& ctx);

// L0（AuthScope::L0Read）
HttpFacesServer::HttpResponse handleL0VisionFrame(const HttpFacesServer::HttpRequest& req, EndpointContext& ctx);
HttpFacesServer::HttpResponse handleL0VisionEvents(const HttpFacesServer::HttpRequest& req, EndpointContext& ctx);
HttpFacesServer::HttpResponse handleL0Feed(const HttpFacesServer::HttpRequest& req, EndpointContext& ctx);
HttpFacesServer::HttpResponse handleL0ListTodos(const HttpFacesServer::HttpRequest& req, EndpointContext& ctx);

// L1（AuthScope::L1Write）
HttpFacesServer::HttpResponse handleL1CreateCard(const HttpFacesServer::HttpRequest& req, EndpointContext& ctx);
HttpFacesServer::HttpResponse handleL1CreateTodo(const HttpFacesServer::HttpRequest& req, EndpointContext& ctx);
HttpFacesServer::HttpResponse handleL1PatchTodo(const HttpFacesServer::HttpRequest& req, EndpointContext& ctx);
HttpFacesServer::HttpResponse handleL1DeleteTodo(const HttpFacesServer::HttpRequest& req, EndpointContext& ctx);
HttpFacesServer::HttpResponse handleL1RemoteLock(const HttpFacesServer::HttpRequest& req, EndpointContext& ctx);

void registerAssistantHttpEndpoints(EndpointRegistry& reg);

}  // namespace handlers
}  // namespace vf_service
