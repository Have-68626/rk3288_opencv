#pragma once
#include "ServiceNamespaceCompat.h"  // M2-2b: rk_win 兼容别名（M2-3b 移除）

#include "vf_service/HttpFacesServer.h"

#include <functional>
#include <string>
#include <vector>

namespace vf_service {

class FramePipeline;
class WinJsonConfigStore;

/// 端点 dispatch 上下文：挂载 pipeline / settings 等运行时依赖
struct EndpointContext {
    FramePipeline* pipe = nullptr;
    WinJsonConfigStore* settings = nullptr;
    int port = 0;  // 服务器监听端口（health 端点使用）
};

/// 路由定义：method/path + handler
struct EndpointDef {
    const char* method;   // "GET", "POST", "PUT", "*" (any)
    const char* path;
    std::function<HttpFacesServer::HttpResponse(const HttpFacesServer::HttpRequest&, EndpointContext&)> handler;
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

}  // namespace vf_service
