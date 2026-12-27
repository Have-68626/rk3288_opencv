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

bool contains64HexRun(const std::string& text) {
    std::size_t run = 0;
    for (const char ch : text) {
        const bool isHex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
        if (isHex) {
            if (++run >= 64) return true;
        } else {
            run = 0;
        }
    }
    return false;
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

// R-06：签发时显式携带 allow_public_lockscreen 能力位（仅 Admin 可授予）。
IssuedToken issueScopedTokenWithCapability(int port, const std::string& adminToken, const std::string& scope,
                                           const std::string& label, bool allowPublicLockscreen,
                                           int* statusOut = nullptr) {
    IssuedToken out;
    const auto r = httpRequest(port, "POST", "/api/v1/assistant/tokens", adminToken,
                               "{\"scope\":\"" + scope + "\",\"label\":\"" + label +
                                   "\",\"allow_public_lockscreen\":" +
                                   (allowPublicLockscreen ? "true" : "false") + "}");
    if (statusOut) *statusOut = r.status;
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

    // 显式 public_lockscreen 且 card_type 在策略白名单（weather）：R-06 新门禁要求 L1 持
    // allow_public_lockscreen 能力位且来源不得是 builtin.*；默认 L1 写 public 卡片见独立用例。
    const IssuedToken l1Public =
        issueScopedTokenWithCapability(port, adminToken, "l1_write", "ext-public-agent", true);
    ASSERT_FALSE(l1Public.token.empty());
    const auto publicResp = httpRequest(
        port, "POST", "/api/v1/assistant/cards", l1Public.token,
        "{\"source\":\"ext.tester\",\"card_type\":\"weather\",\"visibility\":\"public_lockscreen\","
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

// R-06：L1 不能伪造 builtin.* 来源；无 allow_public_lockscreen 能力位不能写公开锁屏卡片；
// 能力位仅 Admin 可授予且仅限 l1_write；Admin 可写 builtin.* 但仍受 publicLockCardTypes 白名单约束。
TEST(AssistantHttpApi, L1CannotForgeBuiltinSourceOrPublicLockscreenWithoutCapability) {
    EnvGuard legacyClear("RK_WCFR_HTTP_AUTH_TOKEN", nullptr);
    EnvGuard primary("VF_SERVICE_HTTP_AUTH_TOKEN", "admin-secret-token");
    ASSERT_TRUE(net::ensureRuntime());
    const auto dir = freshTestDir(L"l1_capability");
    AssistantStore store(dir / L"assistant_store.json");
    ScopedTokenRegistry tokens(dir / L"tokens.txt");
    const int port = findFreePort();
    ASSERT_NE(port, 0);
    HttpFacesServer server;
    server.setScopedTokenRegistry(&tokens);
    server.setAssistantStore(&store);
    ASSERT_TRUE(server.start(nullptr, nullptr, port, nullptr));
    const std::string adminToken = "admin-secret-token";

    const IssuedToken plainL1 = issueScopedToken(port, adminToken, "l1_write", "plain-agent");
    ASSERT_FALSE(plainL1.token.empty());
    int capStatus = 0;
    const IssuedToken capL1 =
        issueScopedTokenWithCapability(port, adminToken, "l1_write", "public-agent", true, &capStatus);
    ASSERT_EQ(capStatus, 200);
    ASSERT_FALSE(capL1.token.empty());

    // 能力位仅 l1_write 可携带：l0_read + true 必须 400；非布尔字段 400。
    int l0CapStatus = 0;
    const IssuedToken badL0 =
        issueScopedTokenWithCapability(port, adminToken, "l0_read", "bad-l0", true, &l0CapStatus);
    EXPECT_EQ(l0CapStatus, 400) << "l0_read 不能携带 allow_public_lockscreen";
    EXPECT_TRUE(badL0.token.empty());
    const auto nonBool = httpRequest(
        port, "POST", "/api/v1/assistant/tokens", adminToken,
        "{\"scope\":\"l1_write\",\"label\":\"bad-bool\",\"allow_public_lockscreen\":\"yes\"}");
    EXPECT_EQ(nonBool.status, 400) << nonBool.body;

    // 列表回显能力位。
    {
        const auto list = httpRequest(port, "GET", "/api/v1/assistant/tokens", adminToken);
        ASSERT_EQ(list.status, 200) << list.body;
        const JsonValue root = parseBody(list);
        const JsonValue* data = jData(root);
        ASSERT_NE(data, nullptr);
        const JsonValue* arr = data->find("tokens");
        ASSERT_NE(arr, nullptr);
        bool sawPlain = false;
        bool sawCap = false;
        for (const auto& item : arr->a) {
            if (jStr(item, "token_id") == plainL1.tokenId) {
                sawPlain = true;
                EXPECT_FALSE(jBool(item, "allow_public_lockscreen"));
            }
            if (jStr(item, "token_id") == capL1.tokenId) {
                sawCap = true;
                EXPECT_TRUE(jBool(item, "allow_public_lockscreen"));
            }
        }
        EXPECT_TRUE(sawPlain);
        EXPECT_TRUE(sawCap);
    }

    // 默认 L1：伪造 builtin.* 来源一律 403（即使 private）。
    const auto forged = httpRequest(
        port, "POST", "/api/v1/assistant/cards", plainL1.token,
        "{\"source\":\"builtin.weather\",\"card_type\":\"weather\",\"visibility\":\"private_unlocked\","
        "\"title\":\"伪造\",\"summary\":\"x\",\"payload\":{}}");
    EXPECT_EQ(forged.status, 403) << forged.body;
    EXPECT_NE(forged.body.find("forbidden_source"), std::string::npos) << forged.body;

    // 默认 L1：无能力位写 public_lockscreen 即使类型在白名单也 403。
    const auto noCap = httpRequest(
        port, "POST", "/api/v1/assistant/cards", plainL1.token,
        "{\"source\":\"ext.agent\",\"card_type\":\"weather\",\"visibility\":\"public_lockscreen\","
        "\"title\":\"越权\",\"summary\":\"x\",\"payload\":{}}");
    EXPECT_EQ(noCap.status, 403) << noCap.body;
    EXPECT_NE(noCap.body.find("public_capability_required"), std::string::npos) << noCap.body;

    // 持能力位 + 非 builtin 来源 + 白名单类型：200。
    const auto allowed = httpRequest(
        port, "POST", "/api/v1/assistant/cards", capL1.token,
        "{\"source\":\"ext.tester\",\"card_type\":\"weather\",\"visibility\":\"public_lockscreen\","
        "\"title\":\"合法公开\",\"summary\":\"晴\",\"payload\":{}}");
    ASSERT_EQ(allowed.status, 200) << allowed.body;
    {
        const JsonValue root = parseBody(allowed);
        const JsonValue* data = jData(root);
        ASSERT_NE(data, nullptr);
        EXPECT_EQ(jStr(*data, "visibility"), "public_lockscreen");
        EXPECT_EQ(jStr(*data, "source"), "ext.tester");
    }

    // 持能力位仍不能伪造 builtin.* 来源。
    const auto capForged = httpRequest(
        port, "POST", "/api/v1/assistant/cards", capL1.token,
        "{\"source\":\"builtin.weather\",\"card_type\":\"weather\",\"visibility\":\"public_lockscreen\","
        "\"title\":\"伪造2\",\"summary\":\"x\",\"payload\":{}}");
    EXPECT_EQ(capForged.status, 403) << capForged.body;
    EXPECT_NE(capForged.body.find("forbidden_source"), std::string::npos) << capForged.body;

    // 持能力位但 card_type 不在策略白名单：403 public_visibility_not_allowed。
    const auto notAllowedType = httpRequest(
        port, "POST", "/api/v1/assistant/cards", capL1.token,
        "{\"source\":\"ext.tester\",\"card_type\":\"alert\",\"visibility\":\"public_lockscreen\","
        "\"title\":\"类型越权\",\"summary\":\"x\",\"payload\":{}}");
    EXPECT_EQ(notAllowedType.status, 403) << notAllowedType.body;
    EXPECT_NE(notAllowedType.body.find("public_visibility_not_allowed"), std::string::npos)
        << notAllowedType.body;

    // Admin：可写 builtin.* 公开卡片（仍在白名单类型内）；非白名单类型仍 403。
    const auto adminBuiltin = httpRequest(
        port, "POST", "/api/v1/assistant/cards", adminToken,
        "{\"source\":\"builtin.weather\",\"card_type\":\"weather\",\"visibility\":\"public_lockscreen\","
        "\"title\":\"内置天气\",\"summary\":\"晴\",\"payload\":{}}");
    ASSERT_EQ(adminBuiltin.status, 200) << adminBuiltin.body;
    const auto adminNotAllowed = httpRequest(
        port, "POST", "/api/v1/assistant/cards", adminToken,
        "{\"source\":\"builtin.weather\",\"card_type\":\"alert\",\"visibility\":\"public_lockscreen\","
        "\"title\":\"类型越权\",\"summary\":\"x\",\"payload\":{}}");
    EXPECT_EQ(adminNotAllowed.status, 403) << adminNotAllowed.body;
    EXPECT_NE(adminNotAllowed.body.find("public_visibility_not_allowed"), std::string::npos)
        << adminNotAllowed.body;

    server.stop();
}

// R-07/R-12：L1 待办单条长度/请求体/总数/每 Token 频次配额；doc_rev 由服务端计算并忽略客户端值。
TEST(AssistantHttpApi, L1TodoQuotaAndDocRevProtection) {
    EnvGuard legacyClear("RK_WCFR_HTTP_AUTH_TOKEN", nullptr);
    EnvGuard primary("VF_SERVICE_HTTP_AUTH_TOKEN", "admin-secret-token");
    ASSERT_TRUE(net::ensureRuntime());
    const auto dir = freshTestDir(L"l1_todo_quota");
    AssistantStore store(dir / L"assistant_store.json");
    ScopedTokenRegistry tokens(dir / L"tokens.txt");
    const int port = findFreePort();
    ASSERT_NE(port, 0);
    HttpFacesServer server;
    server.setScopedTokenRegistry(&tokens);
    server.setAssistantStore(&store);
    ASSERT_TRUE(server.start(nullptr, nullptr, port, nullptr));
    const std::string adminToken = "admin-secret-token";

    const IssuedToken writer = issueScopedToken(port, adminToken, "l1_write", "todo-writer");
    ASSERT_FALSE(writer.token.empty());

    // doc_rev 忽略客户端值：新建 doc_rev=1，再次写入同 card_id doc_rev=2。
    {
        const auto first = httpRequest(
            port, "POST", "/api/v1/assistant/cards", writer.token,
            "{\"card_id\":\"c-doc\",\"source\":\"ext.agent\",\"card_type\":\"alert\",\"title\":\"v1\","
            "\"doc_rev\":999,\"payload\":{}}");
        ASSERT_EQ(first.status, 200) << first.body;
        const JsonValue root = parseBody(first);
        const JsonValue* data = jData(root);
        ASSERT_NE(data, nullptr);
        EXPECT_NEAR(jNum(*data, "doc_rev"), 1.0, 1e-9) << "L1 传入的 doc_rev 必须被忽略";

        const auto second = httpRequest(
            port, "POST", "/api/v1/assistant/cards", writer.token,
            "{\"card_id\":\"c-doc\",\"source\":\"ext.agent\",\"card_type\":\"alert\",\"title\":\"v2\","
            "\"doc_rev\":999,\"payload\":{}}");
        ASSERT_EQ(second.status, 200) << second.body;
        const JsonValue root2 = parseBody(second);
        const JsonValue* data2 = jData(root2);
        ASSERT_NE(data2, nullptr);
        EXPECT_NEAR(jNum(*data2, "doc_rev"), 2.0, 1e-9);
    }

    // 单条长度：title 257 字节 / note 4097 字节 → 413；请求体 > 16 KiB → 413。
    const auto longTitle = httpRequest(port, "POST", "/api/v1/assistant/todos", writer.token,
                                       "{\"title\":\"" + std::string(257, 'a') + "\"}");
    EXPECT_EQ(longTitle.status, 413) << longTitle.body;
    EXPECT_NE(longTitle.body.find("payload_too_large"), std::string::npos) << longTitle.body;

    const auto longNote = httpRequest(port, "POST", "/api/v1/assistant/todos", writer.token,
                                      "{\"title\":\"ok\",\"note\":\"" + std::string(4097, 'b') + "\"}");
    EXPECT_EQ(longNote.status, 413) << longNote.body;
    EXPECT_NE(longNote.body.find("payload_too_large"), std::string::npos) << longNote.body;

    const auto hugeBody = httpRequest(port, "POST", "/api/v1/assistant/todos", writer.token,
                                      "{\"title\":\"ok\",\"note\":\"" + std::string(17000, 'c') + "\"}");
    EXPECT_EQ(hugeBody.status, 413) << hugeBody.body;
    EXPECT_NE(hugeBody.body.find("payload_too_large"), std::string::npos) << hugeBody.body;

    // 合法待办 + PATCH 超长 note → 413。
    const auto legit = httpRequest(port, "POST", "/api/v1/assistant/todos", writer.token,
                                   "{\"title\":\"合法待办\"}");
    ASSERT_EQ(legit.status, 200) << legit.body;
    std::string legitId;
    {
        const JsonValue root = parseBody(legit);
        const JsonValue* data = jData(root);
        ASSERT_NE(data, nullptr);
        legitId = jStr(*data, "todo_id");
        ASSERT_FALSE(legitId.empty());
    }
    const auto patchLong = httpRequest(port, "PATCH", "/api/v1/assistant/todos", writer.token,
                                       "{\"todo_id\":\"" + legitId + "\",\"note\":\"" +
                                           std::string(4097, 'd') + "\"}");
    EXPECT_EQ(patchLong.status, 413) << patchLong.body;

    // 每 Token 频次：新 Token 的 30 次写入成功，第 31 次与后续 PATCH（即使 todo_id 不存在）均 429 rate_limited。
    const IssuedToken rlToken = issueScopedToken(port, adminToken, "l1_write", "rl-agent");
    ASSERT_FALSE(rlToken.token.empty());
    for (int i = 0; i < 30; ++i) {
        const auto r = httpRequest(port, "POST", "/api/v1/assistant/todos", rlToken.token,
                                   "{\"title\":\"rl-" + std::to_string(i) + "\"}");
        ASSERT_EQ(r.status, 200) << "i=" << i << " " << r.body;
    }
    const auto overLimit = httpRequest(port, "POST", "/api/v1/assistant/todos", rlToken.token,
                                       "{\"title\":\"rl-overflow\"}");
    EXPECT_EQ(overLimit.status, 429) << overLimit.body;
    EXPECT_NE(overLimit.body.find("rate_limited"), std::string::npos) << overLimit.body;
    const auto patchLimited = httpRequest(port, "PATCH", "/api/v1/assistant/todos", rlToken.token,
                                          "{\"todo_id\":\"does-not-exist\",\"completed\":true}");
    EXPECT_EQ(patchLimited.status, 429) << patchLimited.body;
    EXPECT_NE(patchLimited.body.find("rate_limited"), std::string::npos) << patchLimited.body;

    // 总存量上限：预填到 256 条后新 Token 新建待办 → 429 todo_quota_exceeded。
    {
        int fill = 0;
        std::string fillErr;
        while (store.listTodos(true).size() < AssistantStore::kMaxStoredTodos) {
            TodoItem item;
            item.todoId = "q-" + std::to_string(fill++);
            item.title = "fill";
            item.lastWriter = "laptop";
            TodoItem saved;
            ASSERT_TRUE(store.upsertLocalTodo(item, saved, &fillErr)) << fillErr;
        }
        ASSERT_TRUE(store.saveAtomic(&fillErr)) << fillErr;
        ASSERT_EQ(store.listTodos(true).size(), AssistantStore::kMaxStoredTodos);
    }
    const IssuedToken quotaToken = issueScopedToken(port, adminToken, "l1_write", "quota-agent");
    ASSERT_FALSE(quotaToken.token.empty());
    const auto quotaHit = httpRequest(port, "POST", "/api/v1/assistant/todos", quotaToken.token,
                                      "{\"title\":\"overflow\"}");
    EXPECT_EQ(quotaHit.status, 429) << quotaHit.body;
    EXPECT_NE(quotaHit.body.find("todo_quota_exceeded"), std::string::npos) << quotaHit.body;

    server.stop();
}

// R-09/R-10/R-12：HTTP PUT PIN 要求 6..64 字节；同版本/降级 409；version 必须为有限正整数。
TEST(AssistantHttpApi, PutPinRejectsShortPinAndEqualVersion) {
    EnvGuard legacyClear("RK_WCFR_HTTP_AUTH_TOKEN", nullptr);
    EnvGuard primary("VF_SERVICE_HTTP_AUTH_TOKEN", "admin-secret-token");
    ASSERT_TRUE(net::ensureRuntime());
    const auto dir = freshTestDir(L"pin_policy");
    AssistantStore store(dir / L"assistant_store.json");
    ScopedTokenRegistry tokens(dir / L"tokens.txt");
    const int port = findFreePort();
    ASSERT_NE(port, 0);
    HttpFacesServer server;
    server.setScopedTokenRegistry(&tokens);
    server.setAssistantStore(&store);
    ASSERT_TRUE(server.start(nullptr, nullptr, port, nullptr));
    const std::string adminToken = "admin-secret-token";

    const auto shortPin = httpRequest(port, "PUT", "/api/v1/assistant/pin", adminToken,
                                      "{\"pin\":\"12345\",\"version\":2}");
    EXPECT_EQ(shortPin.status, 400) << shortPin.body;
    EXPECT_NE(shortPin.body.find("invalid_pin"), std::string::npos) << shortPin.body;

    const auto emptyPin = httpRequest(port, "PUT", "/api/v1/assistant/pin", adminToken,
                                      "{\"pin\":\"\",\"version\":2}");
    EXPECT_EQ(emptyPin.status, 400) << emptyPin.body;

    const auto longPin = httpRequest(port, "PUT", "/api/v1/assistant/pin", adminToken,
                                     "{\"pin\":\"" + std::string(65, '9') + "\",\"version\":2}");
    EXPECT_EQ(longPin.status, 400) << longPin.body;

    const auto hugeVersion = httpRequest(port, "PUT", "/api/v1/assistant/pin", adminToken,
                                         "{\"pin\":\"804213\",\"version\":1e300}");
    EXPECT_EQ(hugeVersion.status, 400) << hugeVersion.body;
    const auto fracVersion = httpRequest(port, "PUT", "/api/v1/assistant/pin", adminToken,
                                         "{\"pin\":\"804213\",\"version\":2.5}");
    EXPECT_EQ(fracVersion.status, 400) << fracVersion.body;
    PinKdfEnvelope noneYet;
    EXPECT_FALSE(store.getRegularPin(noneYet)) << "被拒绝的 PIN 请求不得落库";

    const auto ok2 = httpRequest(port, "PUT", "/api/v1/assistant/pin", adminToken,
                                 "{\"pin\":\"804213\",\"version\":2}");
    ASSERT_EQ(ok2.status, 200) << ok2.body;

    // 同版本（== existing.version）与更低版本 → 409 pin_version_downgrade。
    const auto same = httpRequest(port, "PUT", "/api/v1/assistant/pin", adminToken,
                                  "{\"pin\":\"804213\",\"version\":2}");
    EXPECT_EQ(same.status, 409) << same.body;
    EXPECT_NE(same.body.find("pin_version_downgrade"), std::string::npos) << same.body;

    const auto lower = httpRequest(port, "PUT", "/api/v1/assistant/pin", adminToken,
                                   "{\"pin\":\"804213\",\"version\":1}");
    EXPECT_EQ(lower.status, 409) << lower.body;

    const auto ok3 = httpRequest(port, "PUT", "/api/v1/assistant/pin", adminToken,
                                 "{\"pin\":\"804213\",\"version\":3}");
    ASSERT_EQ(ok3.status, 200) << ok3.body;
    PinKdfEnvelope stored;
    ASSERT_TRUE(store.getRegularPin(stored));
    EXPECT_EQ(stored.version, 3u);

    server.stop();
}

// R-06/R-11：Token 签发/吊销单一落盘点；token_issue 审计含 tokenId/label；L1 请求审计含调用方身份。
TEST(AssistantHttpApi, IssueTokenPersistsOnceAndRecordsAuditCaller) {
    EnvGuard legacyClear("RK_WCFR_HTTP_AUTH_TOKEN", nullptr);
    EnvGuard primary("VF_SERVICE_HTTP_AUTH_TOKEN", "admin-secret-token");
    ASSERT_TRUE(net::ensureRuntime());
    const auto dir = freshTestDir(L"token_audit");
    AssistantStore store(dir / L"assistant_store.json");
    EventLogger events;
    ASSERT_TRUE(events.open(dir / L"events"));
    ScopedTokenRegistry tokens(dir / L"tokens.txt");
    const int port = findFreePort();
    ASSERT_NE(port, 0);
    HttpFacesServer server;
    server.setScopedTokenRegistry(&tokens);
    server.setAssistantStore(&store);
    ASSERT_TRUE(server.start(nullptr, &events, port, nullptr));
    const std::string adminToken = "admin-secret-token";

    const auto issue = httpRequest(port, "POST", "/api/v1/assistant/tokens", adminToken,
                                   "{\"scope\":\"l1_write\",\"label\":\"audit-agent\"}");
    ASSERT_EQ(issue.status, 200) << issue.body;
    const JsonValue issueRoot = parseBody(issue);
    const JsonValue* issueData = jData(issueRoot);
    ASSERT_NE(issueData, nullptr);
    const std::string token = jStr(*issueData, "token");
    const std::string tokenId = jStr(*issueData, "token_id");
    ASSERT_FALSE(token.empty());
    ASSERT_FALSE(tokenId.empty());
    EXPECT_FALSE(jBool(*issueData, "allow_public_lockscreen"));

    // 注册表文件：不含明文 token，且只出现一条该 tokenId 记录。
    const std::filesystem::path tokenFile = dir / L"tokens.txt";
    const std::string rawTokens = readTextFile(tokenFile);
    EXPECT_EQ(rawTokens.find(token), std::string::npos) << "明文 token 不得落盘";
    std::size_t occurrences = 0;
    for (std::size_t pos = rawTokens.find(tokenId); pos != std::string::npos;
         pos = rawTokens.find(tokenId, pos + tokenId.size())) {
        ++occurrences;
    }
    EXPECT_EQ(occurrences, 1u) << "落盘应只含一条该 tokenId 记录:\n" << rawTokens;

    // 重载文件后 token 可鉴权（签发内部单次落盘即生效，不依赖 handler 二次 saveAtomic）。
    {
        ScopedTokenRegistry reloaded(tokenFile);
        std::string err;
        ASSERT_TRUE(reloaded.load(&err)) << err;
        AuthScope scope = AuthScope::Anonymous;
        std::string label;
        ASSERT_TRUE(reloaded.authenticate(token, scope, label));
        EXPECT_EQ(scope, AuthScope::L1Write);
        EXPECT_EQ(label, "audit-agent");
    }

    // L1 请求：审计记录调用方身份归属。
    const auto todo = httpRequest(port, "POST", "/api/v1/assistant/todos", token,
                                  "{\"title\":\"审计归属\"}");
    ASSERT_EQ(todo.status, 200) << todo.body;

    // 吊销同样由注册表内部单次落盘并可重载生效。
    const auto revoke = httpRequest(port, "DELETE", "/api/v1/assistant/tokens", adminToken,
                                    "{\"token_id\":\"" + tokenId + "\"}");
    ASSERT_EQ(revoke.status, 200) << revoke.body;
    {
        ScopedTokenRegistry reloaded(tokenFile);
        std::string err;
        ASSERT_TRUE(reloaded.load(&err)) << err;
        AuthScope scope = AuthScope::Anonymous;
        std::string label;
        EXPECT_FALSE(reloaded.authenticate(token, scope, label));
    }

    events.close();
    const std::string audit = readTextFile(dir / L"events" / "event_log.jsonl");
    EXPECT_NE(audit.find("action=token_issue"), std::string::npos) << audit;
    EXPECT_NE(audit.find("tokenId=" + tokenId), std::string::npos) << audit;
    EXPECT_NE(audit.find("label=audit-agent"), std::string::npos) << audit;
    EXPECT_NE(audit.find("caller=admin"), std::string::npos) << audit;
    EXPECT_NE(audit.find("callerTokenId=env"), std::string::npos) << audit;
    EXPECT_NE(audit.find("action=todo_create"), std::string::npos) << audit;
    EXPECT_NE(audit.find("caller=audit-agent"), std::string::npos) << audit;
    EXPECT_NE(audit.find("callerTokenId=" + tokenId), std::string::npos) << audit;

    server.stop();
}

// R-12：卡片数值字段必须有限且在合理整数范围内，绝不把超界/非有限 double 窄化。
TEST(AssistantHttpApi, InvalidOutOfRangeNumbersRejected) {
    EnvGuard legacyClear("RK_WCFR_HTTP_AUTH_TOKEN", nullptr);
    EnvGuard primary("VF_SERVICE_HTTP_AUTH_TOKEN", "admin-secret-token");
    ASSERT_TRUE(net::ensureRuntime());
    const auto dir = freshTestDir(L"invalid_numbers");
    AssistantStore store(dir / L"assistant_store.json");
    ScopedTokenRegistry tokens(dir / L"tokens.txt");
    const int port = findFreePort();
    ASSERT_NE(port, 0);
    HttpFacesServer server;
    server.setScopedTokenRegistry(&tokens);
    server.setAssistantStore(&store);
    ASSERT_TRUE(server.start(nullptr, nullptr, port, nullptr));
    const std::string adminToken = "admin-secret-token";
    const IssuedToken l1 = issueScopedToken(port, adminToken, "l1_write", "num-agent");
    ASSERT_FALSE(l1.token.empty());

    struct BadCase {
        const char* name;
        const char* extra;
        bool parseRejected;  // 1e400 由 JsonLite 直接拒绝（invalid_json）
    };
    const BadCase badCases[] = {
        {"priority-1e300", "\"priority\":1e300", false},
        {"priority-negative", "\"priority\":-1", false},
        {"priority-fraction", "\"priority\":80.5", false},
        {"priority-string", "\"priority\":\"high\"", false},
        {"priority-1e400", "\"priority\":1e400", true},
        {"ttl-1e300", "\"ttl_sec\":1e300", false},
        {"ttl-negative", "\"ttl_sec\":-1", false},
        {"ttl-above-max", "\"ttl_sec\":2592001", false},
        {"ttl-1e400", "\"ttl_sec\":1e400", true},
        {"issued-1e300", "\"issued_utc_ms\":1e300", false},
        {"issued-below-min", "\"issued_utc_ms\":-1e16", false},
        {"issued-positive-overflow", "\"issued_utc_ms\":1.0e16", false},
    };
    for (const auto& tc : badCases) {
        const std::string body = std::string("{\"source\":\"ext.agent\",\"card_type\":\"alert\",") +
                                 "\"title\":\"数值校验\"," + tc.extra + "}";
        const auto r = httpRequest(port, "POST", "/api/v1/assistant/cards", l1.token, body);
        EXPECT_EQ(r.status, 400) << tc.name << " -> " << r.body;
        if (tc.parseRejected) {
            EXPECT_NE(r.body.find("invalid_json"), std::string::npos) << tc.name << " -> " << r.body;
        } else {
            EXPECT_NE(r.body.find("invalid_field"), std::string::npos) << tc.name << " -> " << r.body;
        }
    }
    EXPECT_TRUE(store.listCards(true).empty()) << "非法数值请求不得写入卡片";

    // 边界合法值可写入。
    const auto okBoundary = httpRequest(
        port, "POST", "/api/v1/assistant/cards", l1.token,
        "{\"source\":\"ext.agent\",\"card_type\":\"alert\",\"title\":\"边界\",\"priority\":1000,"
        "\"ttl_sec\":2592000,\"issued_utc_ms\":9000000000000000}");
    EXPECT_EQ(okBoundary.status, 200) << okBoundary.body;

    server.stop();
}

// R-05：PUT /policy 部分字段更新不得用旧快照覆盖未提交字段（Store 单锁合并）。
TEST(AssistantHttpApi, PutPolicyPartialUpdatePreservesUnsubmittedFields) {
    EnvGuard legacyClear("RK_WCFR_HTTP_AUTH_TOKEN", nullptr);
    EnvGuard primary("VF_SERVICE_HTTP_AUTH_TOKEN", "admin-secret-token");
    ASSERT_TRUE(net::ensureRuntime());
    const auto dir = freshTestDir(L"policy_partial");
    AssistantStore store(dir / L"assistant_store.json");
    ScopedTokenRegistry tokens(dir / L"tokens.txt");
    const int port = findFreePort();
    ASSERT_NE(port, 0);
    HttpFacesServer server;
    server.setScopedTokenRegistry(&tokens);
    server.setAssistantStore(&store);
    ASSERT_TRUE(server.start(nullptr, nullptr, port, nullptr));
    const std::string adminToken = "admin-secret-token";

    const auto full = httpRequest(
        port, "PUT", "/api/v1/assistant/policy", adminToken,
        "{\"authorizedUserIds\":[\"u_full\"],\"publicLockCardTypes\":[\"weather\"],"
        "\"mirrorWhitelistPackages\":[\"pkg.keep\"],\"autoLockIdleSec\":120,\"faceLockThreshold\":0.8}");
    ASSERT_EQ(full.status, 200) << full.body;

    // 只提交 autoLockIdleSec：其余字段必须保持既有值。
    const auto idleOnly = httpRequest(port, "PUT", "/api/v1/assistant/policy", adminToken,
                                      "{\"autoLockIdleSec\":240}");
    ASSERT_EQ(idleOnly.status, 200) << idleOnly.body;
    {
        const JsonValue root = parseBody(idleOnly);
        const JsonValue* data = jData(root);
        ASSERT_NE(data, nullptr);
        EXPECT_NEAR(jNum(*data, "autoLockIdleSec"), 240.0, 1e-9);
        EXPECT_NEAR(jNum(*data, "faceLockThreshold"), 0.8, 1e-9);
        const LockPolicyConfig saved = store.getPolicy();
        EXPECT_EQ(saved.autoLockIdleSec, 240);
        EXPECT_NEAR(saved.faceLockThreshold, 0.8, 1e-9);
        EXPECT_EQ(saved.authorizedUserIds, (std::vector<std::string>{"u_full"}));
        EXPECT_EQ(saved.mirrorWhitelistPackages, (std::vector<std::string>{"pkg.keep"}));
        EXPECT_EQ(saved.publicLockCardTypes, (std::vector<std::string>{"weather"}));
    }

    // 只提交 faceLockThreshold：之前提交的 autoLockIdleSec 不得被旧快照覆盖。
    const auto thresholdOnly = httpRequest(port, "PUT", "/api/v1/assistant/policy", adminToken,
                                           "{\"faceLockThreshold\":0.9}");
    ASSERT_EQ(thresholdOnly.status, 200) << thresholdOnly.body;
    {
        const LockPolicyConfig saved = store.getPolicy();
        EXPECT_EQ(saved.autoLockIdleSec, 240);
        EXPECT_NEAR(saved.faceLockThreshold, 0.9, 1e-9);
        EXPECT_EQ(saved.authorizedUserIds, (std::vector<std::string>{"u_full"}));
        EXPECT_EQ(saved.mirrorWhitelistPackages, (std::vector<std::string>{"pkg.keep"}));
    }

    // 类型/范围校验保持：非数组、超界、非有限仍 400。
    EXPECT_EQ(httpRequest(port, "PUT", "/api/v1/assistant/policy", adminToken,
                          "{\"authorizedUserIds\":\"u_bad\"}").status,
              400);
    EXPECT_EQ(httpRequest(port, "PUT", "/api/v1/assistant/policy", adminToken,
                          "{\"autoLockIdleSec\":1e300}").status,
              400);
    EXPECT_EQ(httpRequest(port, "PUT", "/api/v1/assistant/policy", adminToken,
                          "{\"faceLockThreshold\":1.5}").status,
              400);
    const LockPolicyConfig afterBad = store.getPolicy();
    EXPECT_EQ(afterBad.autoLockIdleSec, 240);
    EXPECT_NEAR(afterBad.faceLockThreshold, 0.9, 1e-9);

    server.stop();
}

// R-11：Token 签发/吊销落盘失败 → 500，无部分生效、不回显明文；移除故障后可重试成功。
TEST(AssistantHttpApi, PersistFailureReturns500WithoutPartialEffectForTokens) {
    EnvGuard legacyClear("RK_WCFR_HTTP_AUTH_TOKEN", nullptr);
    EnvGuard primary("VF_SERVICE_HTTP_AUTH_TOKEN", "admin-secret-token");
    ASSERT_TRUE(net::ensureRuntime());
    const auto dir = freshTestDir(L"token_persist_fail");
    ScopedTokenRegistry tokens(dir / L"tokens.txt");
    const int port = findFreePort();
    ASSERT_NE(port, 0);
    HttpFacesServer server;
    server.setScopedTokenRegistry(&tokens);
    ASSERT_TRUE(server.start(nullptr, nullptr, port, nullptr));
    const std::string adminToken = "admin-secret-token";
    const std::filesystem::path tokenFile = dir / L"tokens.txt";
    std::filesystem::path tmpDir = tokenFile;
    tmpDir += ".tmp";
    std::error_code ec;
    std::filesystem::create_directories(tmpDir, ec);
    ASSERT_TRUE(std::filesystem::is_directory(tmpDir));

    // 1) 签发落盘失败。
    const auto failedIssue = httpRequest(port, "POST", "/api/v1/assistant/tokens", adminToken,
                                         "{\"scope\":\"l1_write\",\"label\":\"fail-agent\"}");
    EXPECT_EQ(failedIssue.status, 500) << failedIssue.body;
    EXPECT_NE(failedIssue.body.find("token_persist_failed"), std::string::npos) << failedIssue.body;
    EXPECT_EQ(failedIssue.body.find("\"token\""), std::string::npos) << failedIssue.body;
    EXPECT_FALSE(contains64HexRun(failedIssue.body)) << failedIssue.body;
    EXPECT_TRUE(tokens.listTokens().empty()) << "落盘失败必须回滚内存记录";

    // 移除故障后重试成功。
    std::filesystem::remove_all(tmpDir, ec);
    const auto okIssue = httpRequest(port, "POST", "/api/v1/assistant/tokens", adminToken,
                                     "{\"scope\":\"l1_write\",\"label\":\"ok-agent\"}");
    ASSERT_EQ(okIssue.status, 200) << okIssue.body;
    std::string token;
    std::string tokenId;
    {
        const JsonValue root = parseBody(okIssue);
        const JsonValue* data = jData(root);
        ASSERT_NE(data, nullptr);
        token = jStr(*data, "token");
        tokenId = jStr(*data, "token_id");
        ASSERT_FALSE(token.empty());
        ASSERT_FALSE(tokenId.empty());
    }
    ASSERT_EQ(tokens.listTokens().size(), 1u);

    // 2) 吊销落盘失败。
    std::filesystem::create_directories(tmpDir, ec);
    ASSERT_TRUE(std::filesystem::is_directory(tmpDir));
    const auto failedRevoke = httpRequest(port, "DELETE", "/api/v1/assistant/tokens", adminToken,
                                          "{\"token_id\":\"" + tokenId + "\"}");
    EXPECT_EQ(failedRevoke.status, 500) << failedRevoke.body;
    EXPECT_NE(failedRevoke.body.find("token_persist_failed"), std::string::npos) << failedRevoke.body;
    {
        const auto list = tokens.listTokens();
        ASSERT_EQ(list.size(), 1u);
        EXPECT_FALSE(list[0].revoked) << "落盘失败必须回滚吊销状态";
        AuthScope scope = AuthScope::Anonymous;
        std::string label;
        EXPECT_TRUE(tokens.authenticate(token, scope, label)) << "吊销失败后 token 仍应有效";
    }

    // 移除故障后重试吊销成功并持久化。
    std::filesystem::remove_all(tmpDir, ec);
    const auto okRevoke = httpRequest(port, "DELETE", "/api/v1/assistant/tokens", adminToken,
                                      "{\"token_id\":\"" + tokenId + "\"}");
    ASSERT_EQ(okRevoke.status, 200) << okRevoke.body;
    {
        AuthScope scope = AuthScope::Anonymous;
        std::string label;
        EXPECT_FALSE(tokens.authenticate(token, scope, label));
    }

    server.stop();
}

// R-05/R-09/R-11：Store 持久化失败（PIN / 卡片）→ 500，无部分生效；移除故障后可重试成功。
TEST(AssistantHttpApi, PersistFailureReturns500WithoutPartialEffectForStore) {
    EnvGuard legacyClear("RK_WCFR_HTTP_AUTH_TOKEN", nullptr);
    EnvGuard primary("VF_SERVICE_HTTP_AUTH_TOKEN", "admin-secret-token");
    ASSERT_TRUE(net::ensureRuntime());
    const auto dir = freshTestDir(L"store_persist_fail");
    AssistantStore store(dir / L"assistant_store.json");
    ScopedTokenRegistry tokens(dir / L"tokens.txt");
    const int port = findFreePort();
    ASSERT_NE(port, 0);
    HttpFacesServer server;
    server.setScopedTokenRegistry(&tokens);
    server.setAssistantStore(&store);
    ASSERT_TRUE(server.start(nullptr, nullptr, port, nullptr));
    const std::string adminToken = "admin-secret-token";

    const std::filesystem::path storePath = dir / L"assistant_store.json";
    std::filesystem::path tmpDir = storePath;
    tmpDir += ".tmp";
    std::error_code ec;
    std::filesystem::create_directories(tmpDir, ec);
    ASSERT_TRUE(std::filesystem::is_directory(tmpDir));

    // PIN 落盘失败：500 store_persist_failed，响应不含 PIN 明文，内存无 PIN。
    const auto failedPin = httpRequest(port, "PUT", "/api/v1/assistant/pin", adminToken,
                                       "{\"pin\":\"804213\",\"version\":2}");
    EXPECT_EQ(failedPin.status, 500) << failedPin.body;
    EXPECT_NE(failedPin.body.find("store_persist_failed"), std::string::npos) << failedPin.body;
    EXPECT_EQ(failedPin.body.find("804213"), std::string::npos) << "响应不得回显 PIN 明文";
    PinKdfEnvelope pinOut;
    EXPECT_FALSE(store.getRegularPin(pinOut));
    EXPECT_TRUE(store.listCards(true).empty());

    // L1 卡片落盘失败：500 store_persist_failed，卡片列表无新增。
    const IssuedToken l1 = issueScopedToken(port, adminToken, "l1_write", "fail-card-agent");
    ASSERT_FALSE(l1.token.empty());
    const auto failedCard = httpRequest(
        port, "POST", "/api/v1/assistant/cards", l1.token,
        "{\"card_id\":\"c-fail\",\"source\":\"ext.agent\",\"card_type\":\"alert\",\"title\":\"失败注入\","
        "\"payload\":{}}");
    EXPECT_EQ(failedCard.status, 500) << failedCard.body;
    EXPECT_NE(failedCard.body.find("store_persist_failed"), std::string::npos) << failedCard.body;
    EXPECT_TRUE(store.listCards(true).empty()) << "落盘失败必须回滚卡片内存状态";

    // 策略落盘失败：500，策略保持默认值。
    const auto failedPolicy = httpRequest(port, "PUT", "/api/v1/assistant/policy", adminToken,
                                          "{\"autoLockIdleSec\":123}");
    EXPECT_EQ(failedPolicy.status, 500) << failedPolicy.body;
    EXPECT_NE(failedPolicy.body.find("store_persist_failed"), std::string::npos) << failedPolicy.body;
    EXPECT_EQ(store.getPolicy().autoLockIdleSec, 300);

    // 移除故障后重试全部成功。
    std::filesystem::remove_all(tmpDir, ec);
    const auto okPin = httpRequest(port, "PUT", "/api/v1/assistant/pin", adminToken,
                                   "{\"pin\":\"804213\",\"version\":2}");
    ASSERT_EQ(okPin.status, 200) << okPin.body;
    ASSERT_TRUE(store.getRegularPin(pinOut));
    EXPECT_EQ(pinOut.version, 2u);

    const auto okCard = httpRequest(
        port, "POST", "/api/v1/assistant/cards", l1.token,
        "{\"card_id\":\"c-fail\",\"source\":\"ext.agent\",\"card_type\":\"alert\",\"title\":\"恢复\","
        "\"payload\":{}}");
    ASSERT_EQ(okCard.status, 200) << okCard.body;
    ASSERT_EQ(store.listCards(true).size(), 1u);
    EXPECT_EQ(store.listCards(true)[0].cardId, "c-fail");
    EXPECT_EQ(store.listCards(true)[0].docRev, 1u);

    const auto okPolicy = httpRequest(port, "PUT", "/api/v1/assistant/policy", adminToken,
                                      "{\"autoLockIdleSec\":123}");
    ASSERT_EQ(okPolicy.status, 200) << okPolicy.body;
    EXPECT_EQ(store.getPolicy().autoLockIdleSec, 123);

    server.stop();
}

// R-06：旧 5 列 Token 文件兼容加载（allowPublicLockscreen 默认 false）；非 l1_write 能力位强制 false。
TEST(ScopedTokenRegistry, LegacyFiveColumnFileLoadsWithoutPublicCapability) {
    const auto dir = freshTestDir(L"legacy_token_file");
    const auto tokenFile = dir / L"tokens.txt";
    const std::string tokenId = "0123456789abcdef0123456789abcdef";
    const std::string digest(64, 'a');
    const std::vector<std::uint8_t> labelBytes = {'l', 'e', 'g', 'a', 'c', 'y'};
    std::string labelB64;
    ASSERT_TRUE(base64Encode(labelBytes, labelB64));

    // 旧格式：只有 5 列（无 allow_public_lockscreen 列）。
    {
        std::ofstream out(tokenFile, std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(out.good());
        out << "v1\n" << tokenId << "\tl0_read\t0\t" << digest << "\t" << labelB64 << "\n";
    }
    ScopedTokenRegistry registry(tokenFile);
    std::string err;
    ASSERT_TRUE(registry.load(&err)) << err;
    const auto list = registry.listTokens();
    ASSERT_EQ(list.size(), 1u);
    EXPECT_EQ(list[0].tokenId, tokenId);
    EXPECT_EQ(list[0].scope, AuthScope::L0Read);
    EXPECT_EQ(list[0].label, "legacy");
    EXPECT_FALSE(list[0].revoked);
    EXPECT_FALSE(list[0].allowPublicLockscreen);

    // 纵深防御：即便文件第 6 列被写成 1，非 l1_write 记录也强制 false。
    {
        std::ofstream out(tokenFile, std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(out.good());
        out << "v1\n" << tokenId << "\tl0_read\t0\t" << digest << "\t" << labelB64 << "\t1\n";
    }
    ScopedTokenRegistry tampered(tokenFile);
    ASSERT_TRUE(tampered.load(&err)) << err;
    const auto tamperedList = tampered.listTokens();
    ASSERT_EQ(tamperedList.size(), 1u);
    EXPECT_FALSE(tamperedList[0].allowPublicLockscreen);

    // 重新保存为含能力位列的新格式后可再次加载。
    ASSERT_TRUE(tampered.saveAtomic(&err)) << err;
    ScopedTokenRegistry reloaded(tokenFile);
    ASSERT_TRUE(reloaded.load(&err)) << err;
    ASSERT_EQ(reloaded.listTokens().size(), 1u);
    EXPECT_FALSE(reloaded.listTokens()[0].allowPublicLockscreen);
}
