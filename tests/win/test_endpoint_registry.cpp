#include "vf_service/EndpointRegistry.h"
#include "vf_service/FramePipeline.h"
#include "vf_service/JsonEndpointHandlers.h"
#include "vf_service/JsonLite.h"
#include "vf_service/WinJsonConfig.h"

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>

// ──── 测试：精确匹配返回 200 ────────────────────────────────
bool test_registry_dispatch_returns_200_for_matching_route() {
    vf_service::EndpointRegistry reg;
    reg.add({
        "GET",
        "/test",
        [](const vf_service::HttpFacesServer::HttpRequest&, vf_service::EndpointContext&)
            -> vf_service::HttpFacesServer::HttpResponse {
            vf_service::HttpFacesServer::HttpResponse resp;
            resp.status = 200;
            resp.reason = "OK";
            resp.contentType = "application/json; charset=utf-8";
            resp.body = "{\"ok\":true}";
            resp.close = true;
            return resp;
        }
    });

    vf_service::HttpFacesServer::HttpRequest req;
    req.method = "GET";
    req.path = "/test";

    vf_service::EndpointContext ctx;
    const auto resp = reg.dispatch(req, ctx);

    if (resp.status != 200) {
        std::cerr << "Expected status 200, got " << resp.status << std::endl;
        return false;
    }
    if (resp.body != "{\"ok\":true}") {
        std::cerr << "Expected body {\"ok\":true}, got " << resp.body << std::endl;
        return false;
    }
    return true;
}

// ──── 测试：Method 不匹配返回 405 ────────────────────────────
bool test_registry_returns_405_for_method_mismatch() {
    vf_service::EndpointRegistry reg;
    reg.add({
        "POST",
        "/test",
        [](const vf_service::HttpFacesServer::HttpRequest&, vf_service::EndpointContext&)
            -> vf_service::HttpFacesServer::HttpResponse {
            vf_service::HttpFacesServer::HttpResponse resp;
            resp.status = 200;
            resp.reason = "OK";
            resp.contentType = "application/json; charset=utf-8";
            resp.body = "{\"ok\":true}";
            resp.close = true;
            return resp;
        }
    });

    vf_service::HttpFacesServer::HttpRequest req;
    req.method = "GET";
    req.path = "/test";

    vf_service::EndpointContext ctx;
    const auto resp = reg.dispatch(req, ctx);

    if (resp.status != 405) {
        std::cerr << "Expected status 405, got " << resp.status << std::endl;
        return false;
    }
    return true;
}

namespace {
// RK_WCFR_CONFIG 环境变量注入临时 config.json 路径（WinJsonConfigStore::defaultConfigPath 读取）。
// 析构时删除环境变量，避免污染同进程其他测试的 WinJsonConfigStore 构造。
struct ConfigEnvGuard {
    explicit ConfigEnvGuard(const std::filesystem::path& cfgPath) {
        SetEnvironmentVariableW(L"RK_WCFR_CONFIG", cfgPath.wstring().c_str());
    }
    ~ConfigEnvGuard() { SetEnvironmentVariableW(L"RK_WCFR_CONFIG", NULL); }
};

std::filesystem::path makeTempDir(const std::string& suffix) {
    const auto base = std::filesystem::temp_directory_path() / "rk3288_opencv_win_endpoint_tests";
    std::error_code ec;
    std::filesystem::create_directories(base, ec);
    const auto dir = base / suffix;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}
}  // namespace

// B06-020：POST /api/v1/models/reload 必须真正触发运行时重载，成功后代次必须变化。
// 修复前：handleReloadModel 仅返回 status="reload_requested"，从不调用 reloadRuntime，
//   runtimeReloadGen 恒不变 → gen1 == gen0，断言失败（RED）。
// 修复后：端点以当前配置调用 pipe->reloadRuntime，代次 +1，且响应携带新代次 → GREEN。
bool test_reload_endpoint_bumps_generation() {
    const auto dir = makeTempDir("reload_gen");
    ConfigEnvGuard env(dir / "config.json");

    vf_service::WinJsonConfigStore store;
    std::string warn;
    if (!store.initialize(warn)) return false;

    // 不调 initialize（避免枚举真实相机/启动线程），直接 reloadRuntime 填充 activeModels_
    vf_service::FramePipeline fp;
    vf_service::AppConfig cfg;
    cfg.model.recognition = "lbph";
    cfg.recognition.cascadePath = "assets/lbpcascade_frontalface.xml";
    cfg.recognition.databasePath = ".";
    cfg.dnn.enable = false;
    fp.reloadRuntime(cfg);

    vf_service::EndpointRegistry reg;
    vf_service::handlers::registerAllHttpApi(reg);

    vf_service::EndpointContext ctx;
    ctx.pipe = &fp;
    ctx.settings = &store;

    const std::uint64_t gen0 = fp.runtimeReloadGen();

    vf_service::HttpFacesServer::HttpRequest req;
    req.method = "POST";
    req.path = "/api/v1/models/reload";
    req.body = "{\"id\":\"cascade_frontalface\"}";
    const auto resp = reg.dispatch(req, ctx);

    const std::uint64_t gen1 = fp.runtimeReloadGen();
    fp.shutdown();

    // 成功重载必须改变代次（B06-020 治理项：禁止"伪成功"）
    if (resp.status != 200 || gen1 <= gen0) {
        std::cerr << "reload 后 generation 未变化: gen0=" << gen0 << " gen1=" << gen1
                  << " http=" << resp.status << std::endl;
        return false;
    }
    // 响应须携带新的 generation，且与管线代次一致
    vf_service::JsonValue bodyDoc;
    std::string perr;
    if (!vf_service::parseJson(resp.body, bodyDoc, perr) || !bodyDoc.isObject()) return false;
    const vf_service::JsonValue* okv = bodyDoc.find("ok");
    if (!okv || !okv->isBool() || !okv->b) return false;
    const vf_service::JsonValue* data = bodyDoc.find("data");
    if (!data || !data->isObject()) return false;
    const vf_service::JsonValue* genv = data->find("generation");
    return genv && genv->isNumber() && genv->n == static_cast<double>(gen1);
}

// B08-005：openapi 端点必须返回含 openapi/info/paths 的规范 JSON，而非占位响应。
// 修复前：handleGetOpenApi 仅返回 {"ok":true,"data":{"note":"..."}} 占位，
//   顶层无 openapi/info/paths 键 → 断言失败（RED）。
// 修复后：返回 OpenAPI 3.0.3 规范文档（openapi/info/paths 齐备）→ 断言通过（GREEN）。
bool test_openapi_endpoint_returns_spec_json() {
    vf_service::EndpointRegistry reg;
    vf_service::handlers::registerAllHttpApi(reg);
    vf_service::EndpointContext ctx;

    const char* pathsToCheck[] = {"/api/v1/openapi", "/openapi.json"};
    for (const char* p : pathsToCheck) {
        vf_service::HttpFacesServer::HttpRequest req;
        req.method = "GET";
        req.path = p;
        const auto resp = reg.dispatch(req, ctx);
        if (resp.status != 200) return false;

        vf_service::JsonValue doc;
        std::string perr;
        if (!vf_service::parseJson(resp.body, doc, perr) || !doc.isObject()) return false;
        const vf_service::JsonValue* ver = doc.find("openapi");
        const vf_service::JsonValue* info = doc.find("info");
        const vf_service::JsonValue* paths = doc.find("paths");
        if (!ver || !ver->isString() || ver->s != "3.0.3") {
            std::cerr << "openapi 响应缺少 openapi 键或版本不正确: path=" << p << std::endl;
            return false;
        }
        if (!info || !info->isObject() || !info->find("title")) {
            std::cerr << "openapi 响应缺少 info 键: path=" << p << std::endl;
            return false;
        }
        if (!paths || !paths->isObject()) {
            std::cerr << "openapi 响应缺少 paths 键: path=" << p << std::endl;
            return false;
        }
    }
    return true;
}

// M4-3a：参数化路径模板捕获、URL 解码与人员 ID 安全校验。
bool test_registry_param_route_captures_and_validates() {
    vf_service::EndpointRegistry reg;
    std::string captured;
    reg.add({"GET", "/api/v1/exact", [](const vf_service::HttpFacesServer::HttpRequest&,
                                        vf_service::EndpointContext&) {
                 return vf_service::ResponseFactory::ok("{}");
             }});
    reg.add({"DELETE", "/api/v1/persons/{id}",
             [&captured](const vf_service::HttpFacesServer::HttpRequest&, vf_service::EndpointContext& ctx) {
                 captured = ctx.pathParam;
                 return vf_service::ResponseFactory::ok("{}");
             }});

    const auto dispatch = [&reg](const std::string& method, const std::string& path) {
        vf_service::HttpFacesServer::HttpRequest req;
        req.method = method;
        req.path = path;
        vf_service::EndpointContext ctx;
        return reg.dispatch(req, ctx);
    };

    if (dispatch("GET", "/api/v1/exact").status != 200) return false;
    if (dispatch("DELETE", "/api/v1/persons/alice").status != 200 || captured != "alice") return false;
    if (dispatch("DELETE", "/api/v1/persons/alice%20x").status != 200 || captured != "alice x") return false;
    if (dispatch("DELETE", "/api/v1/persons/a%2Fb").status != 400) return false;   // 解码后含 '/'
    if (dispatch("DELETE", "/api/v1/persons/..").status != 400) return false;      // 路径穿越
    if (dispatch("DELETE", "/api/v1/persons/%00").status != 400) return false;     // 控制字符
    const std::string tooLong(129, 'a');
    if (dispatch("DELETE", "/api/v1/persons/" + tooLong).status != 400) return false;
    if (dispatch("GET", "/api/v1/persons/alice").status != 405) return false;      // 路径匹配但方法不符
    if (dispatch("DELETE", "/api/v1/persons/alice/extra").status != 404) return false;
    return true;
}
