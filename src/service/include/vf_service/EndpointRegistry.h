#pragma once

#include "vf_service/HttpFacesServer.h"
#include "vf_service/ScopedTokenRegistry.h"

#include <functional>
#include <string>
#include <vector>

namespace vf_service {

class FramePipeline;
class WinJsonConfigStore;
class AssistantStore;
class AssistantWsHub;
class WeatherFetcher;
class AssistantFrameRateLimiter;
// Task W2-3：/api/v1/service/* 转调 vf_service_guard 的客户端（跨平台；Linux 为空桩）。
class ServiceGuardClient;

/// 端点 dispatch 上下文：挂载 pipeline / settings 等运行时依赖
struct EndpointContext {
    FramePipeline* pipe = nullptr;
    WinJsonConfigStore* settings = nullptr;
    int port = 0;  // 服务器监听端口（health 端点使用）
    // M4-3a：参数化路径（如 /api/v1/persons/{id}）捕获值；已 URL 解码并通过 ID 校验。
    std::string pathParam;
    // A1-1：调用方经认证得到的作用域（auth-model.md §9）。默认 AuthScope::Admin
    // 保持认证关闭的兼容模式与直接 dispatch 的既有语义。
    AuthScope callerScope = AuthScope::Admin;
    // R-06：调用方身份归属（审计日志）与 L1 allow_public_lockscreen 能力位；直接 dispatch 的
    // 测试/兼容路径默认按 Admin 语义放行，审计回退为 admin/env。
    std::string callerLabel;
    std::string callerTokenId;
    bool callerAllowPublicLockscreen = false;
    // A2-3：助手 REST API 依赖（均可为空；为空时对应端点返回 503 或空列表）。
    AssistantStore* assistantStore = nullptr;
    ScopedTokenRegistry* scopedTokens = nullptr;
    AssistantWsHub* wsHub = nullptr;
    WeatherFetcher* weatherFetcher = nullptr;
    EventLogger* events = nullptr;
    AssistantFrameRateLimiter* frameRateLimiter = nullptr;
    // Task W2-3：服务管理端点依赖；为空或未配置时 /api/v1/service/* 返回 503 service_guard_unavailable。
    ServiceGuardClient* serviceGuardClient = nullptr;
};

/// 路由定义：method/path + handler
struct EndpointDef {
    const char* method;   // "GET", "POST", "PUT", "*" (any)
    const char* path;
    std::function<HttpFacesServer::HttpResponse(const HttpFacesServer::HttpRequest&, EndpointContext&)> handler;
    // A1-1：端点所需最小作用域，默认 Admin；匿名白名单端点显式标 Anonymous。
    AuthScope requiredScope = AuthScope::Admin;
};

/// 路由注册表：替代 HttpFacesServer 中 kRoutes + handleApi 的原始 if-else 模式
class EndpointRegistry {
public:
    void add(EndpointDef def);
    HttpFacesServer::HttpResponse dispatch(const HttpFacesServer::HttpRequest& req, EndpointContext& ctx) const;

private:
    std::vector<EndpointDef> routes_;
};

/// 统一响应工厂：生成标准 JSON 响应
namespace ResponseFactory {
    HttpFacesServer::HttpResponse ok(const std::string& jsonBody = "");
    HttpFacesServer::HttpResponse err(int code, const std::string& msg, const std::string& details = "");
}

// M4-3a：人员 ID 安全校验（URL 解码后的路径参数与 PATCH body 共用同一判据）：
// 非空、≤128 字节、合法 UTF-8，且不含控制字符、'/'、'\\' 或子串 ".."。
bool isValidPersonId(const std::string& id);

}  // namespace vf_service
