// A2-3：助手 REST API、L0 只读感知面（1A）、L1 受限写入面与 L2 硬隔离。
// 测试通过真实回环 HTTP（HttpFacesServer + ScopedTokenRegistry）验证作用域、限频、审计与 L2 路由不存在。

#include "vf_service/AssistantHttpHandlers.h"
#include "vf_service/AssistantStore.h"
#include "vf_service/AssistantWsHub.h"
#include "vf_service/AssistantCrypto.h"
#include "vf_service/EventLogger.h"
#include "vf_service/FramePipeline.h"
#include "vf_service/HttpFacesServer.h"
#include "vf_service/JsonEndpointHandlers.h"
#include "vf_service/JsonLite.h"
#include "vf_service/PlatformNet.h"
#include "vf_service/ScopedTokenRegistry.h"

#include <gtest/gtest.h>
#include <opencv2/core.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace vf_service;

namespace {

struct EnvGuard {
    const char* name_;
    EnvGuard(const char* name, const char* value) : name_(name) {
#ifdef _WIN32
        std::wstring wname(name, name + std::strlen(name));
        std::wstring wvalue;
        if (value) wvalue.assign(value, value + std::strlen(value));
        SetEnvironmentVariableW(wname.c_str(), value ? wvalue.c_str() : nullptr);
#else
        if (value) setenv(name, value, 1);
        else unsetenv(name);
#endif
    }
    ~EnvGuard() {
#ifdef _WIN32
        std::wstring wname(name_, name_ + std::strlen(name_));
        SetEnvironmentVariableW(wname.c_str(), nullptr);
#else
        unsetenv(name_);
#endif
    }
};

int findFreePort() {
    net::Socket probe = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (probe == net::kInvalidSocket) return 0;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(probe, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        net::closeSocket(probe);
        return 0;
    }
    net::SockLen len = sizeof(addr);
    if (::getsockname(probe, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        net::closeSocket(probe);
        return 0;
    }
    const int port = ntohs(addr.sin_port);
    net::closeSocket(probe);
    return port;
}

std::string toLower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(std::string s) {
    auto ws = [](unsigned char c) { return std::isspace(c) != 0; };
    while (!s.empty() && ws(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && ws(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

struct RawResp {
    bool connected = false;
    int status = 0;
    std::string headers;
    std::string body;

    std::string header(const std::string& lowerName) const {
        std::istringstream ss(headers);
        std::string line;
        std::getline(ss, line);
        while (std::getline(ss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const auto p = line.find(':');
            if (p == std::string::npos) continue;
            if (toLower(line.substr(0, p)) == lowerName) return trim(line.substr(p + 1));
        }
        return {};
    }
};

RawResp httpRequest(int port, const std::string& method, const std::string& path, const std::string& token,
                    const std::string& body = {}) {
    RawResp out;
    net::Socket s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == net::kInvalidSocket) return out;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<unsigned short>(port));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
        net::closeSocket(s);
        return out;
    }
#ifdef _WIN32
    DWORD tv = 8000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
    struct timeval tv;
    tv.tv_sec = 8;
    tv.tv_usec = 0;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
    out.connected = true;
    std::string req = method + " " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n";
    if (!token.empty()) req += "Authorization: Bearer " + token + "\r\n";
    if (!body.empty()) {
        req += "Content-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
    }
    req += "\r\n" + body;
    const char* p = req.data();
    std::size_t left = req.size();
    while (left > 0) {
        const auto w = net::sendSome(s, p, left);
        if (w <= 0) break;
        p += w;
        left -= static_cast<std::size_t>(w);
    }
    std::string raw;
    char buf[4096];
    for (;;) {
        const int r = ::recv(s, buf, static_cast<int>(sizeof(buf)), 0);
        if (r <= 0) break;
        raw.append(buf, buf + r);
    }
    net::closeSocket(s);

    const auto sp = raw.find(' ');
    if (sp != std::string::npos) out.status = std::atoi(raw.c_str() + static_cast<long>(sp) + 1);
    const auto headEnd = raw.find("\r\n\r\n");
    if (headEnd != std::string::npos) {
        out.headers = raw.substr(0, headEnd);
        out.body = raw.substr(headEnd + 4);
    } else {
        out.headers = raw;
    }
    return out;
}

JsonValue parseBody(const RawResp& r) {
    JsonValue v;
    std::string err;
    (void)parseJson(r.body, v, err);
    return v;
}

std::string jStr(const JsonValue& obj, const char* key) {
    const JsonValue* f = obj.find(key);
    return (f && f->isString()) ? f->s : std::string();
}

double jNum(const JsonValue& obj, const char* key) {
    const JsonValue* f = obj.find(key);
    return (f && f->isNumber()) ? f->n : -1.0;
}

bool jBool(const JsonValue& obj, const char* key) {
    const JsonValue* f = obj.find(key);
    return (f && f->isBool()) ? f->b : false;
}

const JsonValue* jData(const JsonValue& root) { return root.find("data"); }

std::filesystem::path freshTestDir(const std::wstring& name) {
    const auto base = std::filesystem::temp_directory_path() / L"rk3288_opencv_assistant_http_api_tests" / name;
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(base, ec);
    return base;
}

std::string readTextFile(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// 通过 Admin API 签发 L0/L1 token（同时覆盖 POST /api/v1/assistant/tokens）。
struct IssuedToken {
    std::string token;
    std::string tokenId;
};

IssuedToken issueScopedToken(int port, const std::string& adminToken, const std::string& scope,
                             const std::string& label) {
    IssuedToken out;
    const auto r = httpRequest(port, "POST", "/api/v1/assistant/tokens", adminToken,
                               "{\"scope\":\"" + scope + "\",\"label\":\"" + label + "\"}");
    if (r.status != 200) return out;
    const JsonValue root = parseBody(r);
    const JsonValue* data = jData(root);
    if (!data) return out;
    out.token = jStr(*data, "token");
    out.tokenId = jStr(*data, "token_id");
    return out;
}

}  // namespace

// L0 token：可限频读取笔记本本地帧（200 后立刻第二帧 429）；访问写端点/管理端点一律 403。
TEST(AssistantHttpApi, L0TokenReadsLocalVisionFrameWithRateLimitAndForbiddenOnWriteOrAdmin) {
    EnvGuard legacyClear("RK_WCFR_HTTP_AUTH_TOKEN", nullptr);
    EnvGuard primary("VF_SERVICE_HTTP_AUTH_TOKEN", "admin-secret-token");
    ASSERT_TRUE(net::ensureRuntime());
    const auto dir = freshTestDir(L"l0");
    ScopedTokenRegistry tokens(dir / L"tokens.txt");

    FramePipeline pipe;
    cv::Mat frame(24, 32, CV_8UC3, cv::Scalar(10, 20, 30));
    FaceMatch face;
    face.rect = cv::Rect(2, 3, 10, 8);
    face.personId = "p1";
    face.confidence = 0.9;
    face.accepted = true;
    pipe.setRenderStateForTest(frame, {face});

    const int port = findFreePort();
    ASSERT_NE(port, 0);
    HttpFacesServer server;
    server.setScopedTokenRegistry(&tokens);
    ASSERT_TRUE(server.start(&pipe, nullptr, port, nullptr));

    const std::string adminToken = "admin-secret-token";
    const IssuedToken l0 = issueScopedToken(port, adminToken, "l0_read", "vision-agent");
    ASSERT_FALSE(l0.token.empty());
    ASSERT_FALSE(l0.tokenId.empty());
    EXPECT_EQ(l0.token.find("admin-secret-token"), std::string::npos) << "L0 token 必须是独立签发的随机凭据";

    const auto frame1 = httpRequest(port, "GET", "/api/v1/vision/frame", l0.token);
    ASSERT_TRUE(frame1.connected);
    ASSERT_EQ(frame1.status, 200) << frame1.body;
    EXPECT_NE(toLower(frame1.header("content-type")).find("image/jpeg"), std::string::npos);
    ASSERT_GE(frame1.body.size(), 4u);
    EXPECT_EQ(static_cast<unsigned char>(frame1.body[0]), 0xFF);
    EXPECT_EQ(static_cast<unsigned char>(frame1.body[1]), 0xD8);
    EXPECT_EQ(frame1.header("x-assistant-frame-source"), "laptop.local_pipeline");
    EXPECT_EQ(frame1.header("x-assistant-frame-width"), "32");
    EXPECT_EQ(frame1.header("x-assistant-frame-height"), "24");
    EXPECT_FALSE(frame1.header("x-assistant-frame-seq").empty());

    // 立即再次请求：触发 L0 帧限频。
    const auto frame2 = httpRequest(port, "GET", "/api/v1/vision/frame", l0.token);
    ASSERT_TRUE(frame2.connected);
    EXPECT_EQ(frame2.status, 429) << frame2.body;
    EXPECT_NE(frame2.body.find("rate_limited"), std::string::npos) << frame2.body;

    // L0 token 访问管理端点与写端点：一律 403。
    for (const auto& probe : {
             std::make_tuple("GET", "/api/v1/settings", std::string()),
             std::make_tuple("GET", "/api/v1/assistant/nodes", std::string()),
             std::make_tuple("GET", "/api/v1/assistant/tokens", std::string()),
             std::make_tuple("POST", "/api/v1/assistant/cards", std::string("{\"source\":\"x\"}")),
             std::make_tuple("POST", "/api/v1/assistant/nodes/node_a/lock", std::string()),
         }) {
        const auto r = httpRequest(port, std::get<0>(probe), std::get<1>(probe), l0.token, std::get<2>(probe));
        ASSERT_TRUE(r.connected);
        EXPECT_EQ(r.status, 403) << std::get<1>(probe) << " -> " << r.body;
    }

    // L1 token 也不能读取 L0 帧端点。
    const IssuedToken l1 = issueScopedToken(port, adminToken, "l1_write", "writer-agent");
    ASSERT_FALSE(l1.token.empty());
    const auto l1Frame = httpRequest(port, "GET", "/api/v1/vision/frame", l1.token);
    EXPECT_EQ(l1Frame.status, 403) << l1Frame.body;

    server.stop();
}

// L1 token：写卡片默认强制 private_unlocked、写审计日志；待办增删改勾走逻辑版本；
// 远程上锁端点存在（节点离线返回 404），且不可越权访问管理端点。
TEST(AssistantHttpApi, L1TokenWritesCardWithAuditAndDefaultPrivateVisibilityAndRemoteLockOnly) {
    EnvGuard legacyClear("RK_WCFR_HTTP_AUTH_TOKEN", nullptr);
    EnvGuard primary("VF_SERVICE_HTTP_AUTH_TOKEN", "admin-secret-token");
    ASSERT_TRUE(net::ensureRuntime());
    const auto dir = freshTestDir(L"l1");
    AssistantStore store(dir / L"assistant_store.json");
    EventLogger events;
    ASSERT_TRUE(events.open(dir / L"events"));
    ScopedTokenRegistry tokens(dir / L"tokens.txt");
    AssistantWsHub hub;
    hub.setServerId("laptop");
    hub.setPairKeys({{"node_a", CryptoBytes(32, 0x42)}});
    hub.setUtcClockForTesting([] { return 1700000000000ull; });

    const int port = findFreePort();
    ASSERT_NE(port, 0);
    HttpFacesServer server;
    server.setScopedTokenRegistry(&tokens);
    server.setAssistantStore(&store);
    server.setAssistantWsHub(&hub);
    ASSERT_TRUE(server.start(nullptr, &events, port, nullptr));

    const std::string adminToken = "admin-secret-token";
    const IssuedToken l1 = issueScopedToken(port, adminToken, "l1_write", "ext-agent");
    const IssuedToken l0 = issueScopedToken(port, adminToken, "l0_read", "feed-reader");
    ASSERT_FALSE(l1.token.empty());
    ASSERT_FALSE(l0.token.empty());

    // 写卡片：未指定 visibility → 强制 private_unlocked。
    const auto cardResp = httpRequest(
        port, "POST", "/api/v1/assistant/cards", l1.token,
        "{\"source\":\"ext.test_agent\",\"card_type\":\"alert\",\"title\":\"设备告警\",\"summary\":\"温度过高\","
        "\"payload\":{\"value\":42},\"priority\":80,\"ttl_sec\":120}");
    ASSERT_EQ(cardResp.status, 200) << cardResp.body;
    {
        const JsonValue root = parseBody(cardResp);
        const JsonValue* data = jData(root);
        ASSERT_NE(data, nullptr);
        EXPECT_FALSE(jStr(*data, "card_id").empty());
        EXPECT_EQ(jStr(*data, "visibility"), "private_unlocked");
        EXPECT_EQ(jStr(*data, "source"), "ext.test_agent");
        EXPECT_EQ(jStr(*data, "card_type"), "alert");
        EXPECT_EQ(jStr(*data, "title"), "设备告警");
        EXPECT_NEAR(jNum(*data, "priority"), 80.0, 1e-9);
        EXPECT_NEAR(jNum(*data, "ttl_sec"), 120.0, 1e-9);
    }
    ASSERT_EQ(store.listCards(true).size(), 1u);
    EXPECT_EQ(store.listCards(true)[0].visibility, "private_unlocked");
    EXPECT_TRUE(store.listCards(false).empty());

    // L0 feed 不含 private_unlocked 卡片。
    const auto feedPrivate = httpRequest(port, "GET", "/api/v1/assistant/feed", l0.token);
    ASSERT_EQ(feedPrivate.status, 200) << feedPrivate.body;
    {
        const JsonValue root = parseBody(feedPrivate);
        const JsonValue* data = jData(root);
        ASSERT_NE(data, nullptr);
        const JsonValue* cards = data->find("cards");
        ASSERT_NE(cards, nullptr);
        ASSERT_TRUE(cards->isArray());
        EXPECT_TRUE(cards->a.empty()) << "私有卡片不得出现在公开 feed";
    }

    // 缺少 source：400。
    const auto missingSource = httpRequest(port, "POST", "/api/v1/assistant/cards", l1.token,
                                           "{\"card_type\":\"alert\",\"title\":\"x\"}");
    EXPECT_EQ(missingSource.status, 400) << missingSource.body;
    EXPECT_NE(missingSource.body.find("missing_source"), std::string::npos) << missingSource.body;

    // 显式 public_lockscreen 且 card_type 在策略白名单（weather）：允许公开并出现在 L0 feed。
    const auto publicResp = httpRequest(
        port, "POST", "/api/v1/assistant/cards", l1.token,
        "{\"source\":\"builtin.tester\",\"card_type\":\"weather\",\"visibility\":\"public_lockscreen\","
        "\"title\":\"天气测试\",\"summary\":\"晴\",\"payload\":{}}");
    ASSERT_EQ(publicResp.status, 200) << publicResp.body;
    const JsonValue pubRoot = parseBody(publicResp);
    const JsonValue* pubData = jData(pubRoot);
    ASSERT_NE(pubData, nullptr);
    const std::string pubCardId = jStr(*pubData, "card_id");
    EXPECT_EQ(jStr(*pubData, "visibility"), "public_lockscreen");
    {
        const auto feed = httpRequest(port, "GET", "/api/v1/assistant/feed", l0.token);
        ASSERT_EQ(feed.status, 200) << feed.body;
        const JsonValue root = parseBody(feed);
        const JsonValue* data = jData(root);
        ASSERT_NE(data, nullptr);
        const JsonValue* cards = data->find("cards");
        ASSERT_NE(cards, nullptr);
        ASSERT_EQ(cards->a.size(), 1u);
        EXPECT_EQ(jStr(cards->a[0], "card_id"), pubCardId);
    }

    // 待办：POST 创建 → PATCH 改完成 → DELETE 逻辑删除；L0 只读列表过滤墓碑。
    const auto todoCreate = httpRequest(port, "POST", "/api/v1/assistant/todos", l1.token,
                                        "{\"title\":\"买菜\",\"note\":\"牛奶\"}");
    ASSERT_EQ(todoCreate.status, 200) << todoCreate.body;
    std::string todoId;
    {
        const JsonValue root = parseBody(todoCreate);
        const JsonValue* data = jData(root);
        ASSERT_NE(data, nullptr);
        todoId = jStr(*data, "todo_id");
        ASSERT_FALSE(todoId.empty());
        EXPECT_EQ(jStr(*data, "title"), "买菜");
        EXPECT_EQ(jStr(*data, "note"), "牛奶");
        EXPECT_FALSE(jBool(*data, "completed"));
        EXPECT_FALSE(jBool(*data, "deleted"));
        EXPECT_NEAR(jNum(*data, "doc_rev"), 1.0, 1e-9);
        EXPECT_EQ(jStr(*data, "last_writer"), "laptop");
    }
    const auto todoPatch = httpRequest(port, "PATCH", "/api/v1/assistant/todos", l1.token,
                                       "{\"todo_id\":\"" + todoId + "\",\"completed\":true}");
    ASSERT_EQ(todoPatch.status, 200) << todoPatch.body;
    {
        const JsonValue root = parseBody(todoPatch);
        const JsonValue* data = jData(root);
        ASSERT_NE(data, nullptr);
        EXPECT_TRUE(jBool(*data, "completed"));
        EXPECT_NEAR(jNum(*data, "doc_rev"), 2.0, 1e-9);
    }
    {
        const auto list = httpRequest(port, "GET", "/api/v1/assistant/todos", l0.token);
        ASSERT_EQ(list.status, 200) << list.body;
        const JsonValue root = parseBody(list);
        const JsonValue* data = jData(root);
        ASSERT_NE(data, nullptr);
        const JsonValue* todos = data->find("todos");
        ASSERT_NE(todos, nullptr);
        ASSERT_EQ(todos->a.size(), 1u);
        EXPECT_EQ(jStr(todos->a[0], "todo_id"), todoId);
        EXPECT_TRUE(jBool(todos->a[0], "completed"));
    }
    // L0 token 不能写待办。
    EXPECT_EQ(httpRequest(port, "POST", "/api/v1/assistant/todos", l0.token, "{\"title\":\"x\"}").status, 403);

    const auto todoDelete = httpRequest(port, "DELETE", "/api/v1/assistant/todos", l1.token,
                                        "{\"todo_id\":\"" + todoId + "\"}");
    ASSERT_EQ(todoDelete.status, 200) << todoDelete.body;
    {
        const JsonValue root = parseBody(todoDelete);
        const JsonValue* data = jData(root);
        ASSERT_NE(data, nullptr);
        EXPECT_TRUE(jBool(*data, "deleted"));
        EXPECT_NEAR(jNum(*data, "doc_rev"), 3.0, 1e-9);
    }
    {
        const auto list = httpRequest(port, "GET", "/api/v1/assistant/todos", l0.token);
        ASSERT_EQ(list.status, 200) << list.body;
        const JsonValue root = parseBody(list);
        const JsonValue* data = jData(root);
        ASSERT_NE(data, nullptr);
        const JsonValue* todos = data->find("todos");
        ASSERT_NE(todos, nullptr);
        EXPECT_TRUE(todos->a.empty()) << "逻辑删除墓碑不应出现在默认列表";
    }

    // 远程上锁：端点存在且经 hub 投递；节点离线时 404 node_not_connected。
    const auto lockResp = httpRequest(port, "POST", "/api/v1/assistant/nodes/node_a/lock", l1.token);
    EXPECT_EQ(lockResp.status, 404) << lockResp.body;
    EXPECT_NE(lockResp.body.find("node_not_connected"), std::string::npos) << lockResp.body;
    // 远程解锁路由不存在。
    const auto unlockResp = httpRequest(port, "POST", "/api/v1/assistant/nodes/node_a/unlock", l1.token);
    EXPECT_TRUE(unlockResp.status == 404 || unlockResp.status == 403) << unlockResp.body;

    // L1 token 不得访问管理端点。
    EXPECT_EQ(httpRequest(port, "GET", "/api/v1/assistant/tokens", l1.token).status, 403);
    EXPECT_EQ(httpRequest(port, "GET", "/api/v1/settings", l1.token).status, 403);

    // 审计日志：记录 source / action / 结果码。
    events.close();
    const std::string audit = readTextFile(dir / L"events" / "event_log.jsonl");
    EXPECT_NE(audit.find("ext.test_agent"), std::string::npos) << audit;
    EXPECT_NE(audit.find("card_create"), std::string::npos) << audit;
    EXPECT_NE(audit.find("todo_create"), std::string::npos) << audit;
    EXPECT_NE(audit.find("remote_lock"), std::string::npos) << audit;

    server.stop();
}

// Admin：Token 列表/吊销、策略读写、常规 PIN 派生下发（响应不回显明文）、节点列表。
TEST(AssistantHttpApi, AdminManagesTokensPolicyPinAndNodes) {
    EnvGuard legacyClear("RK_WCFR_HTTP_AUTH_TOKEN", nullptr);
    EnvGuard primary("VF_SERVICE_HTTP_AUTH_TOKEN", "admin-secret-token");
    ASSERT_TRUE(net::ensureRuntime());
    const auto dir = freshTestDir(L"admin");
    AssistantStore store(dir / L"assistant_store.json");
    ScopedTokenRegistry tokens(dir / L"tokens.txt");
    AssistantWsHub hub;
    hub.setServerId("laptop");
    hub.setPairKeys({{"node_a", CryptoBytes(32, 0x42)}});

    const int port = findFreePort();
    ASSERT_NE(port, 0);
    HttpFacesServer server;
    server.setScopedTokenRegistry(&tokens);
    server.setAssistantStore(&store);
    server.setAssistantWsHub(&hub);
    ASSERT_TRUE(server.start(nullptr, nullptr, port, nullptr));
    const std::string adminToken = "admin-secret-token";

    const IssuedToken l0 = issueScopedToken(port, adminToken, "l0_read", "agent-a");
    ASSERT_FALSE(l0.token.empty());
    {
        const auto list = httpRequest(port, "GET", "/api/v1/assistant/tokens", adminToken);
        ASSERT_EQ(list.status, 200) << list.body;
        const JsonValue root = parseBody(list);
        const JsonValue* data = jData(root);
        ASSERT_NE(data, nullptr);
        const JsonValue* arr = data->find("tokens");
        ASSERT_NE(arr, nullptr);
        ASSERT_EQ(arr->a.size(), 1u);
        EXPECT_EQ(jStr(arr->a[0], "token_id"), l0.tokenId);
        EXPECT_EQ(jStr(arr->a[0], "scope"), "l0_read");
        EXPECT_EQ(jStr(arr->a[0], "label"), "agent-a");
        EXPECT_FALSE(jBool(arr->a[0], "revoked"));
        EXPECT_EQ(list.body.find(l0.token), std::string::npos) << "列表不得回显明文 token";
    }
    {
        const auto del = httpRequest(port, "DELETE", "/api/v1/assistant/tokens", adminToken,
                                     "{\"token_id\":\"" + l0.tokenId + "\"}");
        ASSERT_EQ(del.status, 200) << del.body;
        // 吊销后 token 立即失效（401/403，不再可读 L0 端点）。
        const auto after = httpRequest(port, "GET", "/api/v1/assistant/feed", l0.token);
        EXPECT_TRUE(after.status == 401 || after.status == 403) << after.body;
    }
    {
        const auto getPolicy = httpRequest(port, "GET", "/api/v1/assistant/policy", adminToken);
        ASSERT_EQ(getPolicy.status, 200) << getPolicy.body;
        const JsonValue root = parseBody(getPolicy);
        const JsonValue* data = jData(root);
        ASSERT_NE(data, nullptr);
        EXPECT_NEAR(jNum(*data, "autoLockIdleSec"), 300.0, 1e-9);
        const JsonValue* types = data->find("publicLockCardTypes");
        ASSERT_NE(types, nullptr);
        ASSERT_TRUE(types->isArray());
        bool hasWeather = false;
        for (const auto& t : types->a) {
            if (t.isString() && t.s == "weather") hasWeather = true;
        }
        EXPECT_TRUE(hasWeather);

        const auto putPolicy = httpRequest(
            port, "PUT", "/api/v1/assistant/policy", adminToken,
            "{\"authorizedUserIds\":[\"u_alice\"],\"publicLockCardTypes\":[\"weather\",\"holiday\",\"almanac\"],"
            "\"mirrorWhitelistPackages\":[\"ph.spacedesk.beta\"],\"autoLockIdleSec\":120,\"faceLockThreshold\":0.8}");
        ASSERT_EQ(putPolicy.status, 200) << putPolicy.body;
        const LockPolicyConfig saved = store.getPolicy();
        EXPECT_EQ(saved.autoLockIdleSec, 120);
        ASSERT_EQ(saved.authorizedUserIds.size(), 1u);
        EXPECT_EQ(saved.authorizedUserIds[0], "u_alice");
    }
    {
        const auto pinResp = httpRequest(port, "PUT", "/api/v1/assistant/pin", adminToken,
                                         "{\"pin\":\"804213\",\"version\":2}");
        ASSERT_EQ(pinResp.status, 200) << pinResp.body;
        EXPECT_EQ(pinResp.body.find("804213"), std::string::npos) << "响应不得回显 PIN 明文";
        const JsonValue root = parseBody(pinResp);
        const JsonValue* data = jData(root);
        ASSERT_NE(data, nullptr);
        EXPECT_NEAR(jNum(*data, "version"), 2.0, 1e-9);
        EXPECT_EQ(jStr(*data, "kdf"), "pbkdf2-hmac-sha256");
        EXPECT_NEAR(jNum(*data, "iterations"), 210000.0, 1e-9);
        PinKdfEnvelope env;
        ASSERT_TRUE(store.getRegularPin(env));
        EXPECT_EQ(env.version, 2u);
        EXPECT_EQ(env.isEmergency, false);
        EXPECT_FALSE(env.saltB64.empty());
        EXPECT_FALSE(env.hashB64.empty());

        // 版本降级被拒绝（409）。
        const auto downgrade = httpRequest(port, "PUT", "/api/v1/assistant/pin", adminToken,
                                           "{\"pin\":\"804213\",\"version\":1}");
        EXPECT_EQ(downgrade.status, 409) << downgrade.body;
    }
    {
        const auto nodes = httpRequest(port, "GET", "/api/v1/assistant/nodes", adminToken);
        ASSERT_EQ(nodes.status, 200) << nodes.body;
        const JsonValue root = parseBody(nodes);
        const JsonValue* data = jData(root);
        ASSERT_NE(data, nullptr);
        const JsonValue* arr = data->find("nodes");
        ASSERT_NE(arr, nullptr);
        EXPECT_TRUE(arr->isArray());
        EXPECT_TRUE(arr->a.empty());
    }

    server.stop();
}

// L2 绝对禁止面：远程解锁、PIN 导出、PSK 读取路由在协议层不存在（最强 Admin 调用亦 404/403）。
TEST(AssistantHttpApi, L2SensitiveUnlockAndSecretRoutesDoNotExist) {
    EnvGuard legacyClear("RK_WCFR_HTTP_AUTH_TOKEN", nullptr);
    EnvGuard primary("VF_SERVICE_HTTP_AUTH_TOKEN", "admin-secret-token");
    ASSERT_TRUE(net::ensureRuntime());
    const auto dir = freshTestDir(L"l2");
    ScopedTokenRegistry tokens(dir / L"tokens.txt");
    const int port = findFreePort();
    ASSERT_NE(port, 0);
    HttpFacesServer server;
    server.setScopedTokenRegistry(&tokens);
    ASSERT_TRUE(server.start(nullptr, nullptr, port, nullptr));
    const std::string adminToken = "admin-secret-token";
    const IssuedToken l1 = issueScopedToken(port, adminToken, "l1_write", "locker");
    ASSERT_FALSE(l1.token.empty());

    for (const auto& [method, path] : {
             std::pair<std::string, std::string>("POST", "/api/v1/assistant/nodes/node_a/unlock"),
             std::pair<std::string, std::string>("GET", "/api/v1/assistant/pin/export"),
             std::pair<std::string, std::string>("GET", "/api/v1/assistant/psk"),
         }) {
        for (const std::string& token : {adminToken, l1.token}) {
            const auto r = httpRequest(port, method, path, token);
            ASSERT_TRUE(r.connected);
            EXPECT_TRUE(r.status == 404 || r.status == 403) << method << " " << path << " -> " << r.status << " " << r.body;
        }
    }
    server.stop();
}

// OpenAPI 内嵌镜像：/api/faces 与 /api/v1/faces 语义钉不变，新助手/视觉端点已声明，L2 敏感路由不出现。
TEST(AssistantHttpApi, OpenApiMirrorSemanticPinsRemainGreen) {
    HttpFacesServer::HttpRequest req;
    req.method = "GET";
    req.path = "/api/v1/openapi";
    EndpointContext ctx;
    const auto resp = handlers::handleGetOpenApi(req, ctx);
    ASSERT_EQ(resp.status, 200);
    JsonValue doc;
    std::string err;
    ASSERT_TRUE(parseJson(resp.body, doc, err)) << err;
    const JsonValue* paths = doc.find("paths");
    ASSERT_NE(paths, nullptr);
    for (const char* facesPath : {"/api/faces", "/api/v1/faces"}) {
        const JsonValue* p = paths->find(facesPath);
        ASSERT_NE(p, nullptr) << facesPath;
        const JsonValue* get = p->find("get");
        ASSERT_NE(get, nullptr);
        const std::string summary = jStr(*get, "summary");
        EXPECT_NE(summary.find("当前帧人脸快照"), std::string::npos) << summary;
        EXPECT_EQ(summary.find("人脸库"), std::string::npos) << summary;
    }
    struct ExpectOp {
        const char* path;
        const char* method;
    };
    for (const auto& op : {ExpectOp{"/api/v1/assistant/cards", "post"},
                           ExpectOp{"/api/v1/vision/frame", "get"},
                           ExpectOp{"/api/v1/assistant/nodes/{id}/lock", "post"},
                           ExpectOp{"/api/v1/assistant/tokens", "post"},
                           ExpectOp{"/api/v1/assistant/todos", "patch"}}) {
        const JsonValue* p = paths->find(op.path);
        ASSERT_NE(p, nullptr) << op.path;
        EXPECT_NE(p->find(op.method), nullptr) << op.method << " " << op.path;
    }
    EXPECT_EQ(paths->find("/api/v1/assistant/pin/export"), nullptr);
    EXPECT_EQ(paths->find("/api/v1/assistant/psk"), nullptr);
    EXPECT_EQ(paths->find("/api/v1/assistant/nodes/{id}/unlock"), nullptr);
}
