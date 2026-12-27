// Task W2-3（W-04）：/api/v1/service/* 管理端点实现。
//
// 约定：
//  - 4 个端点默认 AuthScope::Admin；L0/L1 由 EndpointRegistry 统一返回 403 forbidden。
//  - 未注入客户端/未配置（含 Linux 空桩）或守护不可达、超时、非 200、响应体非法 JSON
//    一律返回 503 service_guard_unavailable，绝不回显守护 token 或原始未校验文本。
//  - 成功时把守护返回对象去掉顶层 "ok" 后经统一 Envelope（{"ok":true,"data":{...}}）输出。

#include "vf_service/ServiceManageHandlers.h"

#include "vf_service/EndpointRegistry.h"
#include "vf_service/JsonLite.h"
#include "vf_service/ServiceGuardClient.h"

#include <string>
#include <utility>

namespace vf_service {
namespace {

using HttpReq = HttpFacesServer::HttpRequest;
using HttpResp = HttpFacesServer::HttpResponse;

HttpResp guardUnavailable() {
    return HttpFacesServer::jsonErr(503, "service_guard_unavailable",
                                    "守护服务不可用（未配置或当前平台不支持）");
}

// 严格解析守护响应：必须是 JSON 对象且 "ok":true；失败即按 503 处理，
// 禁止把守卫原始字符串未校验直接拼进 Envelope。
bool parseGuardData(const std::string& body, JsonValue& dataOut) {
    JsonValue parsed;
    std::string parseErr;
    if (!parseJson(body, parsed, parseErr) || !parsed.isObject()) return false;
    const JsonValue* ok = parsed.find("ok");
    if (!ok || !ok->isBool() || !ok->b) return false;
    // 去掉顶层 ok（Envelope 由共享服务重建），其余字段（pid/health 等快照字段）原样进入 data。
    parsed.o.erase("ok");
    dataOut = std::move(parsed);
    return true;
}

HttpResp forwardEngineAction(EndpointContext& ctx, const char* action) {
    if (ctx.serviceGuardClient == nullptr || !ctx.serviceGuardClient->isConfigured()) return guardUnavailable();
    const ServiceGuardClient::Response resp = ctx.serviceGuardClient->postEngineAction(action);
    if (!resp.available) return guardUnavailable();
    JsonValue data;
    if (!parseGuardData(resp.body, data)) return guardUnavailable();
    return HttpFacesServer::jsonOk(std::move(data));
}

HttpResp handleServiceStatus(const HttpReq&, EndpointContext& ctx) {
    if (ctx.serviceGuardClient == nullptr || !ctx.serviceGuardClient->isConfigured()) return guardUnavailable();
    const ServiceGuardClient::Response resp = ctx.serviceGuardClient->getStatus();
    if (!resp.available) return guardUnavailable();
    JsonValue data;
    if (!parseGuardData(resp.body, data)) return guardUnavailable();
    return HttpFacesServer::jsonOk(std::move(data));
}

HttpResp handleServiceStart(const HttpReq&, EndpointContext& ctx) {
    return forwardEngineAction(ctx, "start");
}

HttpResp handleServiceStop(const HttpReq&, EndpointContext& ctx) {
    return forwardEngineAction(ctx, "stop");
}

HttpResp handleServiceRestart(const HttpReq&, EndpointContext& ctx) {
    return forwardEngineAction(ctx, "restart");
}

}  // namespace

void registerServiceManageHandlers(EndpointRegistry& reg) {
    // 默认 requiredScope = AuthScope::Admin（EndpointDef 默认值）；L0/L1 由 registry 统一 403。
    reg.add({"GET", "/api/v1/service/status", handleServiceStatus});
    reg.add({"POST", "/api/v1/service/start", handleServiceStart});
    reg.add({"POST", "/api/v1/service/stop", handleServiceStop});
    reg.add({"POST", "/api/v1/service/restart", handleServiceRestart});
}

}  // namespace vf_service
