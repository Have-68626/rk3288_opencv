#include "vf_service/HttpFacesServerPath.h"
#include "vf_service/HttpFacesServer.h"
#include "vf_service/WinConfig.h"
#include "vf_service/JsonLite.h"  // reload 响应体按顶层键解析（断言 data.ok 存在性，见 HttpFacesRuntimeStatus ④）
#include "vf_service/ScopedTokenRegistry.h"
#include "vf_service/ServiceGuardClient.h"
#include "vf_service/EndpointRegistry.h"

#if defined(RK_SKIP_OPENCV) && RK_SKIP_OPENCV
// core_unit_tests 以 RK_SKIP_OPENCV=1 构建且不提供 opencv2/objdetect.hpp。
// persons CRUD 用例依赖的 FramePipeline.h → FaceRecognizer.h → FaceDetector.h →
// internal/CascadeDetectorCore.h 会拉入该头，故这些用例只在非 skip-OpenCV 构建
// （win_unit_tests）编译；本文件的其余用例保持原有零 OpenCV 依赖。
#else
#include "vf_service/FaceRecognizer.h"
#include "vf_service/FramePipeline.h"
#endif

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>

TEST(HttpFacesServer, PathValidation) {
    std::filesystem::path docRoot = std::filesystem::temp_directory_path() / "rk_http_faces_server_path_test_root";
    std::error_code ec;
    std::filesystem::remove_all(docRoot, ec);
    std::filesystem::create_directories(docRoot, ec);
    std::filesystem::create_directories(docRoot / "assets", ec);
    ASSERT_TRUE(!ec && std::filesystem::exists(docRoot))
        << "unable to create docRoot path=" << docRoot.string()
        << " ec=" << ec.value() << " message=" << ec.message();
    {
        std::ofstream out(docRoot / "index.html");
        out.put('\n');
    }

    auto check = [&](const std::string& urlPath, bool expected) {
        std::filesystem::path out;
        bool ok = vf_service::isSafeRelativePath(docRoot, urlPath, out);
        EXPECT_EQ(ok, expected) << "urlPath=" << urlPath;
    };

    auto checkResolved = [&](const std::string& urlPath, const std::filesystem::path& expectedSuffix) {
        std::filesystem::path out;
        bool ok = vf_service::isSafeRelativePath(docRoot, urlPath, out);
        ASSERT_TRUE(ok) << "urlPath=" << urlPath;
        // isSafeRelativePath 内部用 weakly_canonical 把 8.3 短名（如 RUNNER~1）
        // 解析为长名（runneradmin）。期望值也必须先 canonical 再比较，否则在
        // 使用 8.3 短名 profile 路径的 CI runner上会不相等。
        std::error_code ec;
        const std::filesystem::path docRootCanon = std::filesystem::weakly_canonical(docRoot, ec);
        ASSERT_FALSE(ec) << "weakly_canonical(docRoot) failed: " << ec.message();
        const std::filesystem::path expectedPath = (docRootCanon / expectedSuffix).lexically_normal();
        EXPECT_EQ(out.lexically_normal(), expectedPath) << "urlPath=" << urlPath;
    };

    // Safe paths
    check("/index.html", true);
    check("/assets/style.css", true);
    check("/assets/logo%20new.png", true);
    check("/assets/logo+new.png", true);
    check("/assets/missing/deep/file.js", true);
    check("/assets/a..b.png", true);
    checkResolved("/assets/missing/deep/file.js", std::filesystem::path("assets") / "missing" / "deep" / "file.js");
    checkResolved("/assets/a..b.png", std::filesystem::path("assets") / "a..b.png");

    // Malicious paths
    check("../", false);
    check("/../", false);
    check("/assets/../../", false);
    check("/..\\", false);
    check("/%2e%2e/", false);
    check("/assets/%2e%2e%2f", false);
    check("/C:%5cWindows%5cSystem32", false);
    check("/%5c%5cserver%5cshare", false);
    check("//server/share", false);
    check("/%zz%xx", false);

    // Incomplete hex encoding
    check("/%", false);
    check("/%A", false);
    check("/abc%", false);

    // Non-existent base directory
    std::filesystem::path fakeRoot = docRoot.parent_path() / "rk_http_faces_server_path_missing_root";
    std::filesystem::remove_all(fakeRoot, ec);
    std::filesystem::path out;
    bool ok = vf_service::isSafeRelativePath(fakeRoot, "/index.html", out);
    EXPECT_FALSE(ok) << "Expected false for non-existent base directory.";

    // Symlink escape: skip if current environment cannot create the symlink.
    std::filesystem::path outsideRoot = docRoot.parent_path() / "rk_http_faces_server_path_outside_root";
    std::filesystem::remove_all(outsideRoot, ec);
    std::filesystem::create_directories(outsideRoot / "escape", ec);
    std::filesystem::path linkPath = docRoot / "link_outside";
    std::filesystem::remove(linkPath, ec);
    ec.clear();
    std::filesystem::create_directory_symlink(outsideRoot, linkPath, ec);
    if (ec) {
        GTEST_SKIP() << "create_directory_symlink failed: " << ec.message();
    } else {
        check("/link_outside/escape/file.txt", false);
    }
}

// ── Q-CQ-B06-017：客户端线程/句柄回收机制（有界性）────────────────────
#ifdef RK_TEST_SOURCE_ROOT
// 无需制造时序窗口：结构断言保证逐层相对固定目录句柄打开，且拒绝重解析点。
TEST(StaticFileToctouIntegration, OpensRelativeToPinnedRootWithoutReparsePoints) {
    const std::string path = std::string(RK_TEST_SOURCE_ROOT) + "/src/service/src/HttpFacesServerPath.cpp";
    std::ifstream in(path, std::ios::binary);
    std::ostringstream source;
    source << in.rdbuf();
    const std::string code = source.str();
    ASSERT_FALSE(code.empty()) << "无法读取 HttpFacesServerPath.cpp";

    const std::size_t relativeOpenPos = code.find("static HANDLE openRelativeObject");
    const std::size_t rootedAttributesPos = code.find(
        "InitializeObjectAttributes(&attributes, &objectName, OBJ_CASE_INSENSITIVE, parentHandle, nullptr)");
    const std::size_t reparseFlagPos = code.find("FILE_OPEN_REPARSE_POINT", relativeOpenPos);
    const std::size_t rootedWalkPos = code.find("static HANDLE openNoReparsePointRelativeToRoot");
    const std::size_t usePos = code.find("openNoReparsePointRelativeToRoot(rootHandle, path)");
    const std::size_t rootTreePos = code.find("static HANDLE openNoReparseDirectoryTree");
    const std::size_t rootFlagPos = code.find("FILE_FLAG_OPEN_REPARSE_POINT", rootTreePos);
    const std::size_t rootUsePos = code.find("openNoReparseDirectoryTree(docRoot)");
    ASSERT_NE(relativeOpenPos, std::string::npos);
    ASSERT_NE(rootedAttributesPos, std::string::npos);
    ASSERT_NE(reparseFlagPos, std::string::npos);
    ASSERT_NE(rootedWalkPos, std::string::npos);
    ASSERT_NE(usePos, std::string::npos);
    ASSERT_NE(rootTreePos, std::string::npos);
    ASSERT_NE(rootFlagPos, std::string::npos);
    ASSERT_NE(rootUsePos, std::string::npos);
    EXPECT_LT(relativeOpenPos, reparseFlagPos);
    EXPECT_LT(relativeOpenPos, rootedAttributesPos);
    EXPECT_LT(reparseFlagPos, rootedWalkPos);
    EXPECT_LT(rootedWalkPos, usePos);
    EXPECT_LT(rootTreePos, rootFlagPos);
    EXPECT_LT(rootFlagPos, rootUsePos);
    EXPECT_EQ(code.find("GetFinalPathNameByHandleW"), std::string::npos);
}
#endif

// 背景：HttpFacesServer 每个连接一个 std::thread，修复前仅 stop() 才 join，
// 已完成连接的线程句柄随请求总量无限累积（线性增长）。
// 修复后 acceptLoop 每次 accept 后调用 ClientThreadPool::reclaimFinished()，
// 及时 join 已完成线程。
// 仅 win_unit_tests（Windows + OpenCV）运行：core_unit_tests 保持无 std::thread
// 依赖（Linux 下不显式链接 pthread），故非该目标时全部 GTEST_SKIP。
#if defined(_WIN32) && !defined(RK_SKIP_OPENCV)
#include "vf_service/FramePipeline.h"
#include "vf_service/JsonEndpointHandlers.h"  // FACE-ARCWIN-003：直调 health / reload handler
#include "vf_service/EncodedPreviewCache.h"   // M3-2：帧级共享 JPEG 编码缓存
#include "vf_service/WinJsonConfig.h"
#include "vf_service/HttpFacesPoster.h"
#include "vf_service/EventLogger.h"
#include <opencv2/imgcodecs.hpp>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

TEST(HttpFacesPoster, RequiresAnExplicitHttpDestination) {
    vf_service::FramePipeline pipe;
    vf_service::HttpFacesPoster poster;
    EXPECT_TRUE(vf_service::AppConfig{}.poster.postUrl.empty());
    const char* invalid[] = {"", "file:///tmp/result", "ftp://localhost/result", "http:///result",
                             "https://", "http://localhost/has space", "http://localhost/\r\n"};
    for (const char* url : invalid) {
        // 不输出输入值，避免以后误把真实凭证带进失败诊断。
        EXPECT_FALSE(poster.start(&pipe, nullptr, url, 0, 50, 50));
        poster.stop();
    }
    for (const char* url : {"http://127.0.0.1/result", "HTTPS://localhost/result"}) {
        ASSERT_TRUE(poster.start(&pipe, nullptr, url, 0, 50, 50));
        poster.stop();
    }
}

TEST(HttpFacesPoster, RejectsControlBytesMalformedIpv6AndZeroPort) {
    vf_service::FramePipeline pipe;
    vf_service::HttpFacesPoster poster;
    for (int byte = 0; byte <= 0x20; ++byte) {
        const std::string url = "http://localhost/path" + std::string(1, static_cast<char>(byte));
        EXPECT_FALSE(poster.start(&pipe, nullptr, url, 0, 50, 50)) << "byte=" << byte;
        poster.stop();
    }
    for (const std::string url : {std::string("http://localhost/path") + char(0x7f),
             std::string("http://[malformed]/"), std::string("http://localhost:0/")}) {
        EXPECT_FALSE(poster.start(&pipe, nullptr, url, 0, 50, 50));
        poster.stop();
    }
    for (const char* url : {"http://[::1]/", "http://localhost:65535/", "http://localhost?x=fixture"}) {
        EXPECT_TRUE(poster.start(&pipe, nullptr, url, 0, 50, 50));
        poster.stop();
    }
}

TEST(HttpFacesPoster, LifecycleLogsNeverContainDestinationCredentials) {
    const auto dir = std::filesystem::temp_directory_path() /
        ("rk_poster_privacy_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    vf_service::EventLogger events;
    ASSERT_TRUE(events.open(dir));
    vf_service::FramePipeline pipe;
    vf_service::HttpFacesPoster poster;
    // 仅使用合成标记；没有输入帧，工作线程不会发送任何 HTTP 请求。
    const std::string url = "https://fixture-user:fixture-pass@localhost/result?token=fixture-secret";
    ASSERT_TRUE(poster.start(&pipe, &events, url, 0, 50, 50));
    poster.stop();
    events.close();
    std::ifstream input(dir / "event_log.jsonl");
    std::ostringstream contents;
    contents << input.rdbuf();
    const std::string log = contents.str();
    EXPECT_NE(log.find("post_start"), std::string::npos);
    EXPECT_NE(log.find("post_stop"), std::string::npos);
    EXPECT_EQ(log.find("fixture-"), std::string::npos);
    EXPECT_EQ(log.find("localhost"), std::string::npos);
}

TEST(ClientThreadPool, ReclaimsFinishedThreads) {
    vf_service::HttpFacesServer::ClientThreadPool pool;
    constexpr int kCount = 200;
    for (int i = 0; i < kCount; ++i) {
        auto done = std::make_shared<std::atomic<bool>>(false);
        std::thread t([done]() { *done = true; });
        pool.add(std::move(t), std::move(done));
    }
    // 轮询回收直到全部完成（避免尚未调度的线程 done 未置位导致偶发失败）
    std::size_t totalReclaimed = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (pool.size() > 0 && std::chrono::steady_clock::now() < deadline) {
        totalReclaimed += pool.reclaimFinished();
        if (pool.size() == 0) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    // 全部线程体已返回 → 全部被 join 并清空
    EXPECT_EQ(totalReclaimed, static_cast<std::size_t>(kCount));
    EXPECT_EQ(pool.size(), static_cast<std::size_t>(0));
}

TEST(ClientThreadPool, RunningThreadNotReclaimedUntilFinished) {
    vf_service::HttpFacesServer::ClientThreadPool pool;
    auto done = std::make_shared<std::atomic<bool>>(false);
    std::thread t([done]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        *done = true;
    });
    pool.add(std::move(t), std::move(done));
    // 线程仍在运行 → 不应被提前回收（避免 join 长连接导致 acceptLoop 阻塞）
    EXPECT_EQ(pool.reclaimFinished(), static_cast<std::size_t>(0));
    EXPECT_EQ(pool.size(), static_cast<std::size_t>(1));
    // 等待线程结束 → 再次回收应成功
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (pool.size() != 0 && std::chrono::steady_clock::now() < deadline) {
        pool.reclaimFinished();
        if (pool.size() == 0) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_EQ(pool.size(), static_cast<std::size_t>(0));
    pool.joinAll();  // 兜底，确保测试无残留线程
}

TEST(ClientThreadPool, BoundedUnderChurn) {
    // 模拟 acceptLoop 节奏：每轮加入并发上限数量的短连接线程，完成后回收。
    // 总量远超并发上限（10 轮 × 32 = 320），但跟踪线程数峰值不应随总量线性增长。
    vf_service::HttpFacesServer::ClientThreadPool pool;
    constexpr int kConcurrent = 32;
    constexpr int kRounds = 10;
    std::size_t maxSeen = 0;
    for (int round = 0; round < kRounds; ++round) {
        for (int i = 0; i < kConcurrent; ++i) {
            auto done = std::make_shared<std::atomic<bool>>(false);
            std::thread t([done]() {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                *done = true;
            });
            pool.add(std::move(t), std::move(done));
        }
        maxSeen = std::max(maxSeen, pool.size());
        EXPECT_LE(pool.size(), static_cast<std::size_t>(kConcurrent));
        // 等待该轮线程完成并被回收
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (pool.size() > 0 && std::chrono::steady_clock::now() < deadline) {
            pool.reclaimFinished();
            if (pool.size() == 0) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        EXPECT_EQ(pool.size(), static_cast<std::size_t>(0)) << "第 " << round << " 轮结束后线程未被回收";
    }
    // 有界断言：峰值 ≤ 并发数，而非随总请求量（320）线性增长
    EXPECT_LE(maxSeen, static_cast<std::size_t>(kConcurrent));
}

// ── 真实服务端连接洪泛 RED 测试 ────────────────────────────────────────
// RED 判别逻辑：发起远超并发配额（64）的请求量，断言跟踪线程数长期有界。
// 修复前 acceptLoop 只增不减（仅 stop() 才 join），clientThreads_.size() 随请求数
// 线性增长（≈400），断言必然失败；修复后每 accept 回收已完成线程，跟踪数回落并
// 稳定 ≤ 并发上限 + 余量，断言通过。
TEST(HttpFacesServer, ClientThreadsBoundedAfterConnectionFlood) {
    constexpr int kFloodConnections = 400;  // 远超 ConnectionQuota 上限 64

    WSADATA wsa;
    ASSERT_EQ(WSAStartup(MAKEWORD(2, 2), &wsa), 0);

    // 找空闲端口：先 bind(0) 让系统分配，再关闭交给 HttpFacesServer
    SOCKET probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ASSERT_NE(probe, INVALID_SOCKET);
    sockaddr_in probeAddr{};
    probeAddr.sin_family = AF_INET;
    probeAddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ASSERT_EQ(bind(probe, reinterpret_cast<sockaddr*>(&probeAddr), sizeof(probeAddr)), 0);
    int len = sizeof(probeAddr);
    ASSERT_EQ(getsockname(probe, reinterpret_cast<sockaddr*>(&probeAddr), &len), 0);
    const int port = ntohs(probeAddr.sin_port);
    closesocket(probe);

    vf_service::HttpFacesServer server;
    ASSERT_TRUE(server.start(nullptr, nullptr, port, nullptr))
        << "HttpFacesServer 启动失败 port=" << port;

    // 洪泛：每个连接发一个普通 GET（命中 404 路径，不触达 pipe/settings）后关闭
    for (int i = 0; i < kFloodConnections; ++i) {
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        ASSERT_NE(s, INVALID_SOCKET);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(static_cast<u_short>(port));
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
            closesocket(s);  // 配额满时服务器直接关闭连接；继续下一轮
            continue;
        }
        const char* req = "GET /rk-flood-no-such-file HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
        send(s, req, static_cast<int>(std::strlen(req)), 0);
        char buf[256];
        while (recv(s, buf, sizeof(buf), 0) > 0) {}  // 读到 EOF（Connection: close）
        closesocket(s);
    }

    // 等待所有客户端连接处理完成
    const auto drainDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (server.activeClientCount() > 0 && std::chrono::steady_clock::now() < drainDeadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(server.activeClientCount(), 0) << "连接洪泛后仍有活动客户端";

    // 长期有界断言：跟踪线程数（= 未回收线程句柄数）不随请求总量线性增长。
    // 修复前恒为 400（线性）；修复后 ≤ 并发上限 64 + 余量。
    constexpr int kTrackedThreadBound = 128;  // 2 × MAX_CONCURRENT_CONNECTIONS
    const auto boundDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (server.clientThreadCount() > static_cast<std::size_t>(kTrackedThreadBound) &&
           std::chrono::steady_clock::now() < boundDeadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_LE(server.clientThreadCount(), static_cast<std::size_t>(kTrackedThreadBound))
        << "跟踪客户端线程数超出有界上限（泄漏：已完成线程/句柄未被回收）";

    server.stop();
    WSACleanup();
}

// ── S-SEC-B09-001：HTTP 认证授权（Bearer Token）────────────────────
// 认证模型冻结于 docs/security/auth-model.md：
//  - token 来源 = 环境变量 RK_WCFR_HTTP_AUTH_TOKEN（start() 时读取）；
//  - 未配置 token = 兼容模式（匿名放行，残余风险见规格 §3.3）；
//  - 匿名白名单 = 静态文件 + /api/v1/health + /api/v1/acceleration；
//  - 其余一切 /api 请求（含 SSE/MJPEG 流）须携带有效 Bearer token，否则 401。

namespace {

// RAII：设置/清除环境变量，析构时清除（value==nullptr 表示清除），避免跨用例污染。
struct AuthEnvGuard {
    const wchar_t* name_;
    AuthEnvGuard(const wchar_t* name, const wchar_t* value) : name_(name) {
        SetEnvironmentVariableW(name_, value);  // nullptr → 删除变量
    }
    ~AuthEnvGuard() { SetEnvironmentVariableW(name_, nullptr); }
};

// 找空闲端口：bind(0) 由系统分配后关闭，交给 HttpFacesServer（与洪泛用例同法）。
int findFreePort() {
    SOCKET probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (probe == INVALID_SOCKET) return 0;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(probe, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        closesocket(probe);
        return 0;
    }
    int len = sizeof(addr);
    if (getsockname(probe, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        closesocket(probe);
        return 0;
    }
    const int port = ntohs(addr.sin_port);
    closesocket(probe);
    return port;
}

struct RawHttpResult {
    int status = 0;
    std::string response;
    bool connected = false;
};

// 发送原始 HTTP 请求并读取完整响应（非流式响应均为 Connection: close，读到 EOF）。
RawHttpResult rawHttpExchange(int port, const std::string& request, bool headersOnly = false) {
    RawHttpResult out;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return out;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<u_short>(port));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
        closesocket(s);
        return out;
    }
    out.connected = true;
    (void)send(s, request.data(), static_cast<int>(request.size()), 0);
    char buf[4096];
    int n;
    while ((n = recv(s, buf, static_cast<int>(sizeof(buf)), 0)) > 0) {
        out.response.append(buf, buf + n);
        // 流式拒绝测试在旧实现上会进入无限流；取响应头后断开，才能有限地证明门禁失效。
        if (headersOnly && out.response.find("\r\n\r\n") != std::string::npos) break;
    }
    closesocket(s);
    const auto sp = out.response.find(' ');
    if (sp != std::string::npos) {
        out.status = std::atoi(out.response.c_str() + static_cast<long>(sp) + 1);
    }
    return out;
}

// 设置 token 环境变量 → 启动真实服务端 → 执行一次 HTTP 请求 → 停止。
// tokenValue==nullptr 表示"未配置 token"（兼容模式）。
RawHttpResult runHttpRequest(const wchar_t* tokenValue, const std::string& request,
                             vf_service::WinJsonConfigStore* store, bool headersOnly = false) {
    AuthEnvGuard tokenGuard(L"RK_WCFR_HTTP_AUTH_TOKEN", tokenValue);
    // findFreePort 使用 socket()，须先 WSAStartup（与洪泛用例一致；HttpFacesServer 内部
    // 的静态 WsaGuard 也会再调用一次，Winsock 引用计数递增，进程内无害）。
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        return RawHttpResult{};
    }
    const int port = findFreePort();
    vf_service::HttpFacesServer server;
    if (port == 0 || !server.start(nullptr, nullptr, port, store)) {
        return RawHttpResult{};
    }
    RawHttpResult r = rawHttpExchange(port, request, headersOnly);
    server.stop();
    return r;
}

// A1-1：与 runHttpRequest 同法，但在 start 之前允许调用方装配服务端（作用域 Token 注册表、
// WS 握手处理器等），用于验证 L0/L1 403 与 /ws/assistant 豁免。
RawHttpResult runHttpRequestWithSetup(const wchar_t* tokenValue, const std::string& request,
                                      vf_service::WinJsonConfigStore* store,
                                      const std::function<void(vf_service::HttpFacesServer&)>& configure) {
    AuthEnvGuard tokenGuard(L"RK_WCFR_HTTP_AUTH_TOKEN", tokenValue);
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        return RawHttpResult{};
    }
    const int port = findFreePort();
    vf_service::HttpFacesServer server;
    if (configure) configure(server);
    if (port == 0 || !server.start(nullptr, nullptr, port, store)) {
        return RawHttpResult{};
    }
    RawHttpResult r = rawHttpExchange(port, request, false);
    server.stop();
    return r;
}

// 流式端点拒绝用例专用：带接收超时有界读取。旧实现下 MJPEG 无 pipeline 时仍会回 200 流头
// 并持续循环，不设上界会把用例拖到 CTest 超时；头完整且响应体已齐（或无 Content-Length 的
// 流式头）即结束，超时仅作兜底。
RawHttpResult rawHttpExchangeBounded(int port, const std::string& request, DWORD timeoutMs) {
    RawHttpResult out;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return out;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<u_short>(port));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
        closesocket(s);
        return out;
    }
    out.connected = true;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
    (void)send(s, request.data(), static_cast<int>(request.size()), 0);
    char buf[4096];
    for (;;) {
        const int n = recv(s, buf, static_cast<int>(sizeof(buf)), 0);
        if (n <= 0) break;
        out.response.append(buf, buf + n);
        const auto headerEnd = out.response.find("\r\n\r\n");
        if (headerEnd == std::string::npos) continue;
        const std::size_t clPos = out.response.find("Content-Length: ");
        if (clPos == std::string::npos) break;  // 流式头无定长，只取头部即可判别
        const std::size_t clValStart = clPos + std::strlen("Content-Length: ");
        const std::size_t clEnd = out.response.find("\r\n", clValStart);
        if (clEnd == std::string::npos) continue;
        const std::size_t contentLen = static_cast<std::size_t>(
            std::strtoull(out.response.substr(clValStart, clEnd - clValStart).c_str(), nullptr, 10));
        if (out.response.size() >= headerEnd + 4 + contentLen) break;
    }
    closesocket(s);
    const auto sp = out.response.find(' ');
    if (sp != std::string::npos) {
        out.status = std::atoi(out.response.c_str() + static_cast<long>(sp) + 1);
    }
    return out;
}

RawHttpResult runStreamRequestWithSetup(const wchar_t* tokenValue, const std::string& request,
                                        const std::function<void(vf_service::HttpFacesServer&)>& configure) {
    AuthEnvGuard tokenGuard(L"RK_WCFR_HTTP_AUTH_TOKEN", tokenValue);
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        return RawHttpResult{};
    }
    const int port = findFreePort();
    vf_service::HttpFacesServer server;
    if (configure) configure(server);
    if (port == 0 || !server.start(nullptr, nullptr, port, nullptr)) {
        return RawHttpResult{};
    }
    RawHttpResult r = rawHttpExchangeBounded(port, request, 2000);
    server.stop();
    return r;
}

// M2-2b：同时控制主/旧两套 token 环境变量后发起一次请求，
// 验证 VF_SERVICE_HTTP_AUTH_TOKEN 优先与 RK_WCFR_HTTP_AUTH_TOKEN 回退。
RawHttpResult runHttpRequestWithTokenEnv(const wchar_t* primaryToken, const wchar_t* legacyToken,
                                         const std::string& request) {
    AuthEnvGuard primaryGuard(L"VF_SERVICE_HTTP_AUTH_TOKEN", primaryToken);
    AuthEnvGuard legacyGuard(L"RK_WCFR_HTTP_AUTH_TOKEN", legacyToken);
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        return RawHttpResult{};
    }
    const int port = findFreePort();
    vf_service::HttpFacesServer server;
    if (port == 0 || !server.start(nullptr, nullptr, port, nullptr)) {
        return RawHttpResult{};
    }
    RawHttpResult r = rawHttpExchange(port, request, false);
    server.stop();
    return r;
}

// 构造临时 config.json 的 WinJsonConfigStore（PUT settings 用例需要真实存储）。
std::unique_ptr<vf_service::WinJsonConfigStore> makeAuthConfigStore(const std::wstring& name) {
    const auto base = std::filesystem::temp_directory_path() / L"rk3288_opencv_win_auth_tests" / name;
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(base, ec);
    const auto cfgPath = base / L"config.json";
    AuthEnvGuard cfgGuard(L"RK_WCFR_CONFIG", cfgPath.c_str());
    auto store = std::make_unique<vf_service::WinJsonConfigStore>();
    std::string warn;
    (void)store->initialize(warn);
    return store;
}

// FACE-CONFIG-011：先写入一份无法装载的 config.json（截断的非法 JSON），再初始化 store，
// 复现「既有 config.json 存在但无法装载 ⇒ 改名另存证据 + 以默认值启动」的被拒路径。
// 用于验证 health 的独立可见通道在被拒启动时确实暴露诊断（configStatus=rejected）。
std::unique_ptr<vf_service::WinJsonConfigStore> makeRejectedConfigStore(const std::wstring& name) {
    const auto base = std::filesystem::temp_directory_path() / L"rk3288_opencv_win_auth_tests" / name;
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(base, ec);
    const auto cfgPath = base / L"config.json";
    {
        std::ofstream ofs(cfgPath, std::ios::binary);
        ofs << "{ \"http\": { \"port\": 8090 ";  // 截断：非良构 JSON ⇒ 无法装载
    }
    AuthEnvGuard cfgGuard(L"RK_WCFR_CONFIG", cfgPath.c_str());
    auto store = std::make_unique<vf_service::WinJsonConfigStore>();
    std::string warn;
    (void)store->initialize(warn);
    return store;
}

// FACE-CONFIG-011：构造「装载**成功但存在告警**」（降级）的 store——写入一份存在但 base64 非法的密钥文件
// （**不写** config.json），使默认配置序列化得到 {"_error":...} stub 而被落盘前闸门拒写 ⇒ initWarning 非空
// 且 configRejectedOnLoad=false。用于验证 health 暴露 configStatus:"degraded"
// （修复前会错误地报 "ok"：装载成功 ≠ 无告警）。
std::unique_ptr<vf_service::WinJsonConfigStore> makeDegradedConfigStore(const std::wstring& name) {
    const auto base = std::filesystem::temp_directory_path() / L"rk3288_opencv_win_auth_tests" / name;
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(base, ec);
    const auto cfgPath = base / L"config.json";
    {
        // 存在但 base64 非法的密钥文件：ensureOrLoadKey 的 base64Decode 失败 ⇒ 序列化 stub ⇒ 闸门拒写。
        std::ofstream ofs(base / L"config.key.dpapi", std::ios::binary);
        ofs << "!!!not-base64!!!";
    }
    AuthEnvGuard cfgGuard(L"RK_WCFR_CONFIG", cfgPath.c_str());
    auto store = std::make_unique<vf_service::WinJsonConfigStore>();
    std::string warn;
    (void)store->initialize(warn);
    return store;
}

}  // namespace

// ── M4-2b：非回环绑定与强制 Bearer Token（规格见 docs/security/auth-model.md §3.6）──
namespace {

// 指定目标 IPv4 的原始 HTTP 交换（回环 helper 只连 127.0.0.1，绑定具体局域网 IP 时需要）。
RawHttpResult rawHttpExchangeTo(int port, const std::string& targetIp, const std::string& request) {
    RawHttpResult out;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return out;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<u_short>(port));
    if (inet_pton(AF_INET, targetIp.c_str(), &a.sin_addr) != 1) {
        closesocket(s);
        return out;
    }
    if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
        closesocket(s);
        return out;
    }
    out.connected = true;
    (void)send(s, request.data(), static_cast<int>(request.size()), 0);
    char buf[4096];
    int n;
    while ((n = recv(s, buf, static_cast<int>(sizeof(buf)), 0)) > 0) {
        out.response.append(buf, buf + n);
    }
    closesocket(s);
    const auto sp = out.response.find(' ');
    if (sp != std::string::npos) {
        out.status = std::atoi(out.response.c_str() + static_cast<long>(sp) + 1);
    }
    return out;
}

// 找本机一个非回环 IPv4（无可用网卡时返回空串，用例 GTEST_SKIP）。
std::string findLocalNonLoopbackIpv4() {
    char host[256] = {};
    if (gethostname(host, static_cast<int>(sizeof(host))) != 0) return {};
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(host, nullptr, &hints, &res) != 0) return {};
    std::string out;
    for (addrinfo* p = res; p != nullptr; p = p->ai_next) {
        char buf[INET_ADDRSTRLEN] = {};
        const auto* sin = reinterpret_cast<const sockaddr_in*>(p->ai_addr);
        if (!inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf))) continue;
        std::string ip(buf);
        if (ip.rfind("127.", 0) == 0) continue;
        out = ip;
        break;
    }
    freeaddrinfo(res);
    return out;
}

}  // namespace

// 1) 非回环绑定且未配置 token：start() 必须拒绝，不创建监听 socket。
TEST(HttpFacesBindSecurity, NonLoopbackWithoutTokenRefusesStart) {
    AuthEnvGuard primary(L"VF_SERVICE_HTTP_AUTH_TOKEN", nullptr);
    AuthEnvGuard legacy(L"RK_WCFR_HTTP_AUTH_TOKEN", nullptr);
    WSADATA wsa;
    ASSERT_EQ(WSAStartup(MAKEWORD(2, 2), &wsa), 0);
    const int port = findFreePort();
    ASSERT_NE(port, 0);

    vf_service::HttpFacesServer server;
    EXPECT_FALSE(server.start(nullptr, nullptr, port, nullptr, "0.0.0.0"));
    EXPECT_EQ(server.lastStartErrorCode(), "insecure_non_loopback_without_token");
    server.stop();
}

// 2) 非回环 + token：启动成功；敏感端点无 token 仍 401，health 白名单匿名 200。
TEST(HttpFacesBindSecurity, NonLoopbackWithTokenStillRequiresBearer) {
    AuthEnvGuard primary(L"VF_SERVICE_HTTP_AUTH_TOKEN", L"test-secret-token");
    AuthEnvGuard legacy(L"RK_WCFR_HTTP_AUTH_TOKEN", nullptr);
    WSADATA wsa;
    ASSERT_EQ(WSAStartup(MAKEWORD(2, 2), &wsa), 0);
    const int port = findFreePort();
    ASSERT_NE(port, 0);

    vf_service::HttpFacesServer server;
    ASSERT_TRUE(server.start(nullptr, nullptr, port, nullptr, "0.0.0.0"));

    const auto settings = rawHttpExchange(port,
        "GET /api/v1/settings HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
    EXPECT_EQ(settings.status, 401) << settings.response;

    const auto health = rawHttpExchange(port,
        "GET /api/v1/health HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
    EXPECT_EQ(health.status, 200) << health.response;
    server.stop();
}

// 3) 绑定具体非回环 IP：只放行回环 + 该 IP 的 Host；伪造第三方 Host → 403。
TEST(HttpFacesBindSecurity, BoundIpRejectsUnrelatedHostHeader) {
    const std::string bindIp = findLocalNonLoopbackIpv4();
    if (bindIp.empty()) GTEST_SKIP() << "本机无可用非回环 IPv4";

    AuthEnvGuard primary(L"VF_SERVICE_HTTP_AUTH_TOKEN", L"test-secret-token");
    AuthEnvGuard legacy(L"RK_WCFR_HTTP_AUTH_TOKEN", nullptr);
    WSADATA wsa;
    ASSERT_EQ(WSAStartup(MAKEWORD(2, 2), &wsa), 0);
    const int port = findFreePort();
    ASSERT_NE(port, 0);

    vf_service::HttpFacesServer server;
    ASSERT_TRUE(server.start(nullptr, nullptr, port, nullptr, bindIp))
        << "bindIp=" << bindIp << " lastStartError=" << server.lastStartErrorCode();

    const auto forged = rawHttpExchangeTo(port, bindIp,
        "GET /api/v1/health HTTP/1.1\r\nHost: evil.example\r\n\r\n");
    EXPECT_EQ(forged.status, 403) << forged.response;

    const auto allowed = rawHttpExchangeTo(port, bindIp,
        "GET /api/v1/health HTTP/1.1\r\nHost: " + bindIp + ":" + std::to_string(port) + "\r\n\r\n");
    EXPECT_EQ(allowed.status, 200) << allowed.response;
    server.stop();
}

// 4) 默认回环绑定在无 token 时保持既有兼容行为（PUT settings 仍 200）。
TEST(HttpFacesBindSecurity, LoopbackDefaultWithoutTokenUnchanged) {
    AuthEnvGuard primary(L"VF_SERVICE_HTTP_AUTH_TOKEN", nullptr);
    AuthEnvGuard legacy(L"RK_WCFR_HTTP_AUTH_TOKEN", nullptr);
    const auto store = makeAuthConfigStore(L"bind_loopback_default");
    WSADATA wsa;
    ASSERT_EQ(WSAStartup(MAKEWORD(2, 2), &wsa), 0);
    const int port = findFreePort();
    ASSERT_NE(port, 0);

    vf_service::HttpFacesServer server;
    ASSERT_TRUE(server.start(nullptr, nullptr, port, store.get(), "127.0.0.1"));

    const auto r = rawHttpExchange(port,
        "PUT /api/v1/settings HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 2\r\n\r\n{}");
    EXPECT_EQ(r.status, 200) << r.response;
    server.stop();
}

#if !(defined(RK_SKIP_OPENCV) && RK_SKIP_OPENCV)
// ── M4-3a：人员图库 REST CRUD ─────────────────────────────────
namespace {

class CrudFakeRecognizer final : public vf_service::IRecognizer {
public:
    void add(const std::string& id, int count) {
        std::lock_guard<std::mutex> lock(mu_);
        persons_[id] = count;
    }
    std::vector<vf_service::FaceMatch> identify(const cv::Mat&) override { return {}; }
    bool enrollFromFrame(const std::string&, const cv::Mat&, int, int&) override { return false; }
    bool saveDb() const override { return true; }
    void clearDb() override {
        std::lock_guard<std::mutex> lock(mu_);
        persons_.clear();
    }
    double threshold() const override { return 0.5; }
    void setThreshold(double) override {}
    std::vector<std::string> personIds() const override {
        std::lock_guard<std::mutex> lock(mu_);
        std::vector<std::string> ids;
        for (const auto& kv : persons_) ids.push_back(kv.first);
        return ids;
    }
    vf_service::PersonMutationResult removePerson(const std::string& id) override {
        std::lock_guard<std::mutex> lock(mu_);
        const auto it = persons_.find(id);
        if (it == persons_.end()) return vf_service::PersonMutationResult::NotFound;
        persons_.erase(it);
        return vf_service::PersonMutationResult::Ok;
    }
    vf_service::PersonMutationResult renamePerson(const std::string& oldId, const std::string& newId) override {
        std::lock_guard<std::mutex> lock(mu_);
        const auto it = persons_.find(oldId);
        if (it == persons_.end()) return vf_service::PersonMutationResult::NotFound;
        if (persons_.find(newId) != persons_.end()) return vf_service::PersonMutationResult::Conflict;
        const int count = it->second;
        persons_.erase(it);
        persons_[newId] = count;
        return vf_service::PersonMutationResult::Ok;
    }
    std::vector<vf_service::PersonSummary> listPersonSummaries() const override {
        std::lock_guard<std::mutex> lock(mu_);
        std::vector<vf_service::PersonSummary> out;
        for (const auto& kv : persons_) out.push_back({kv.first, kv.second, 1234});
        std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        return out;
    }

private:
    mutable std::mutex mu_;
    std::map<std::string, int> persons_;
};

// 装配真实 FramePipeline（识别器用确定性桩）+ 真实 HttpFacesServer。
struct PersonsHttpFixture {
    vf_service::FramePipeline pipe;
    std::shared_ptr<CrudFakeRecognizer> fake = std::make_shared<CrudFakeRecognizer>();
    vf_service::HttpFacesServer server;
    int port = 0;
    bool ok = false;

    PersonsHttpFixture() {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return;
        vf_service::AppConfig cfg;
        cfg.model.recognition = "lbph";
        cfg.recognition.cascadePath = "assets/lbpcascade_frontalface.xml";
        cfg.recognition.databasePath = ".";
        cfg.dnn.enable = false;
        if (!pipe.initialize(cfg)) return;
        pipe.setRecognizerForTest(fake);
        port = findFreePort();
        if (port == 0) return;
        ok = server.start(&pipe, nullptr, port, nullptr);
    }
    ~PersonsHttpFixture() {
        server.stop();
        pipe.shutdown();
    }
};

}  // namespace

TEST(HttpFacesPersons, ListDeleteRenameAndConflicts) {
    AuthEnvGuard primary(L"VF_SERVICE_HTTP_AUTH_TOKEN", nullptr);
    AuthEnvGuard legacy(L"RK_WCFR_HTTP_AUTH_TOKEN", nullptr);
    PersonsHttpFixture f;
    ASSERT_TRUE(f.ok);
    f.fake->add("alice", 2);
    f.fake->add("bob", 1);

    auto list = rawHttpExchange(f.port, "GET /api/v1/persons HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
    ASSERT_EQ(list.status, 200) << list.response;
    EXPECT_NE(list.response.find("\"personId\":\"alice\""), std::string::npos) << list.response;
    EXPECT_NE(list.response.find("\"sampleCount\":2"), std::string::npos) << list.response;

    EXPECT_EQ(rawHttpExchange(f.port, "DELETE /api/v1/persons/alice HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n").status, 200);
    EXPECT_EQ(rawHttpExchange(f.port, "DELETE /api/v1/persons/alice HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n").status, 404);

    const std::string renameBody = "{\"newPersonId\":\"carol\"}";
    const std::string patchBob =
        "PATCH /api/v1/persons/bob HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: " +
        std::to_string(renameBody.size()) + "\r\n\r\n" + renameBody;
    EXPECT_EQ(rawHttpExchange(f.port, patchBob).status, 200);

    list = rawHttpExchange(f.port, "GET /api/v1/persons HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
    EXPECT_NE(list.response.find("\"personId\":\"carol\""), std::string::npos) << list.response;
    EXPECT_EQ(list.response.find("\"personId\":\"bob\""), std::string::npos) << list.response;

    f.fake->add("alice", 1);
    const std::string conflictBody = "{\"newPersonId\":\"alice\"}";
    const std::string patchConflict =
        "PATCH /api/v1/persons/carol HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: " +
        std::to_string(conflictBody.size()) + "\r\n\r\n" + conflictBody;
    EXPECT_EQ(rawHttpExchange(f.port, patchConflict).status, 409);

    const std::string invalidBody = "{\"newPersonId\":\"bad/id\"}";
    const std::string patchInvalid =
        "PATCH /api/v1/persons/carol HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: " +
        std::to_string(invalidBody.size()) + "\r\n\r\n" + invalidBody;
    EXPECT_EQ(rawHttpExchange(f.port, patchInvalid).status, 400);
    EXPECT_EQ(rawHttpExchange(f.port, "DELETE /api/v1/persons/a%2Fb HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n").status, 400);
}

TEST(HttpFacesPersons, PatchRequiresBearerAndCsrf) {
    AuthEnvGuard primary(L"VF_SERVICE_HTTP_AUTH_TOKEN", L"test-secret-token");
    AuthEnvGuard legacy(L"RK_WCFR_HTTP_AUTH_TOKEN", nullptr);
    PersonsHttpFixture f;
    ASSERT_TRUE(f.ok);
    f.fake->add("bob", 1);
    const std::string body = "{\"newPersonId\":\"carol\"}";
    const std::string headers = "PATCH /api/v1/persons/bob HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: " +
                                std::to_string(body.size()) + "\r\n";

    EXPECT_EQ(rawHttpExchange(f.port, headers + "\r\n" + body).status, 401);
    EXPECT_EQ(rawHttpExchange(f.port,
        headers + "Authorization: Bearer test-secret-token\r\nOrigin: https://evil.example\r\n\r\n" + body).status,
        403);
    EXPECT_EQ(rawHttpExchange(f.port,
        headers + "Authorization: Bearer test-secret-token\r\nOrigin: http://127.0.0.1:8080\r\n\r\n" + body).status,
        200);
}

#endif  // !(RK_SKIP_OPENCV)：persons CRUD 用例需要完整 FramePipeline/OpenCV 头

// exploit 证据（兼容模式）：未配置 token 时，无 Authorization 头的管理写请求先成功。
// 修复前后均返回 200 —— 证明"未认证写可达"是真实存在的状态，并记录 auth-model.md §3.3
// 的残余风险（未配置 token = 匿名兼容）。
TEST(HttpFacesOpenApi, AliasReturnsSameJsonAsApiRoute) {
    const auto canonical = runHttpRequest(nullptr,
        "GET /api/v1/openapi HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n", nullptr);
    const auto alias = runHttpRequest(nullptr,
        "GET /openapi.json HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n", nullptr);
    ASSERT_TRUE(canonical.connected);
    ASSERT_TRUE(alias.connected);
    ASSERT_EQ(canonical.status, 200);
    ASSERT_EQ(alias.status, 200);
    const auto bodyStart = canonical.response.find("\r\n\r\n");
    const auto aliasBodyStart = alias.response.find("\r\n\r\n");
    ASSERT_NE(bodyStart, std::string::npos);
    ASSERT_NE(aliasBodyStart, std::string::npos);
    EXPECT_EQ(alias.response.substr(aliasBodyStart + 4), canonical.response.substr(bodyStart + 4));
    EXPECT_NE(alias.response.find("\"openapi\""), std::string::npos);
    EXPECT_NE(alias.response.find("application/json"), std::string::npos);
}

TEST(HttpFacesOpenApi, AliasUsesRegistryMethodValidation) {
    const auto response = runHttpRequest(nullptr,
        "POST /openapi.json HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 0\r\n\r\n", nullptr);
    ASSERT_TRUE(response.connected);
    EXPECT_EQ(response.status, 405);
}

TEST(HttpFacesOpenApi, AliasRequiresAuthenticationLikeCanonicalRoute) {
    for (const std::string path : {"/api/v1/openapi", "/openapi.json"}) {
        const auto response = runHttpRequest(L"test-secret-token",
            "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n", nullptr);
        ASSERT_TRUE(response.connected);
        EXPECT_EQ(response.status, 401) << path;
    }
    const auto authenticated = runHttpRequest(L"test-secret-token",
        "GET /openapi.json HTTP/1.1\r\nHost: 127.0.0.1\r\n"
        "Authorization: Bearer test-secret-token\r\n\r\n", nullptr);
    EXPECT_EQ(authenticated.status, 200);
}

// M2-2b：VF_SERVICE_HTTP_AUTH_TOKEN 优先于 RK_WCFR_HTTP_AUTH_TOKEN。
// 主变量已设置时，旧变量里的 token 不得再被接受（优先级而非并集）。
TEST(HttpFacesAuth, ServiceTokenPreferredOverLegacyToken) {
    const auto withPrimary = runHttpRequestWithTokenEnv(L"vf-token", L"rk-token",
        "GET /api/v1/openapi HTTP/1.1\r\nHost: 127.0.0.1\r\n"
        "Authorization: Bearer vf-token\r\n\r\n");
    ASSERT_TRUE(withPrimary.connected);
    EXPECT_EQ(withPrimary.status, 200) << withPrimary.response;

    const auto withLegacy = runHttpRequestWithTokenEnv(L"vf-token", L"rk-token",
        "GET /api/v1/openapi HTTP/1.1\r\nHost: 127.0.0.1\r\n"
        "Authorization: Bearer rk-token\r\n\r\n");
    ASSERT_TRUE(withLegacy.connected);
    EXPECT_EQ(withLegacy.status, 401) << withLegacy.response;
}

// M2-2b：主变量未设置时，旧 RK_WCFR_HTTP_AUTH_TOKEN 仍被接受（存量部署兼容）。
TEST(HttpFacesAuth, LegacyTokenFallbackWhenServiceTokenUnset) {
    const auto r = runHttpRequestWithTokenEnv(nullptr, L"rk-token",
        "GET /api/v1/openapi HTTP/1.1\r\nHost: 127.0.0.1\r\n"
        "Authorization: Bearer rk-token\r\n\r\n");
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 200) << r.response;
}

TEST(HttpFacesAuth, AnonymousWriteReachableWithoutToken) {
    auto store = makeAuthConfigStore(L"anonymous_write");
    const std::string body = "{\"http\":{\"port\":8090}}";
    const std::string req = "PUT /api/v1/settings HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                            "Content-Type: application/json\r\nContent-Length: " +
                            std::to_string(body.size()) + "\r\n\r\n" + body;
    const auto r = runHttpRequest(nullptr, req, store.get());
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 200) << r.response;
}

// RED→GREEN 主判别：配置 token 后，未认证 PUT settings 必须 401。
// 修复前：无鉴权 → 200（本用例失败=RED）；修复后：401（GREEN）。
TEST(HttpFacesAuth, UnauthenticatedWriteRejectedWhenAuthEnabled) {
    auto store = makeAuthConfigStore(L"unauth_write_reject");
    const std::string body = "{\"http\":{\"port\":8090}}";
    const std::string req = "PUT /api/v1/settings HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                            "Content-Type: application/json\r\nContent-Length: " +
                            std::to_string(body.size()) + "\r\n\r\n" + body;
    const auto r = runHttpRequest(L"test-secret-token", req, store.get());
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 401) << r.response;
}

// RED→GREEN：配置 token 后，未认证 POST 动作（enroll）必须 401。
TEST(HttpFacesAuth, UnauthenticatedActionRejectedWhenAuthEnabled) {
    const std::string body = "{\"personId\":\"test\"}";
    const std::string req = "POST /api/v1/actions/enroll HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                            "Content-Type: application/json\r\nContent-Length: " +
                            std::to_string(body.size()) + "\r\n\r\n" + body;
    const auto r = runHttpRequest(L"test-secret-token", req, nullptr);
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 401) << r.response;
}

// RED→GREEN：错误 token 必须 401，且 401 体须符合规格 §3.4/§6：
// 含 unauthorized 错误码、不发送 WWW-Authenticate、不回显请求中的 token。
TEST(HttpFacesAuth, WrongBearerTokenRejected) {
    const std::string req = "GET /api/v1/models HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                            "Authorization: Bearer wrong-token\r\n\r\n";
    const auto r = runHttpRequest(L"test-secret-token", req, nullptr);
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 401) << r.response;
    EXPECT_NE(r.response.find("\"unauthorized\""), std::string::npos) << r.response;
    EXPECT_EQ(r.response.find("WWW-Authenticate"), std::string::npos) << r.response;
    EXPECT_EQ(r.response.find("test-secret-token"), std::string::npos) << r.response;
}

// 安全要求：有效 token 放行（管理读端点返回 200）。
TEST(HttpFacesAuth, ValidBearerTokenAccepted) {
    const std::string req = "GET /api/v1/models HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                            "Authorization: Bearer test-secret-token\r\n\r\n";
    const auto r = runHttpRequest(L"test-secret-token", req, nullptr);
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 200) << r.response;
}

// 匿名白名单：health / acceleration 在启用认证后仍无需 token。
// 唯一经**真实 HTTP 请求**且 store=nullptr 请求 health 的用例，故在此钉死 configStatus:"unknown"
// （ctx.settings 为空 ⇒ 状态未知，不得回落 "ok"）。
// 注：HttpFacesRuntimeStatus 组的用例也传 settings=nullptr，但它们**直调 handler**（不经 socket），
// 与本用例的「真实服务端 + 匿名白名单」路径不重叠，故上句的「唯一」限定为 HTTP 路径。
TEST(HttpFacesAuth, AnonymousWhitelistRemainsPublic) {
    {
        const std::string req = "GET /api/v1/health HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
        const auto r = runHttpRequest(L"test-secret-token", req, nullptr);
        ASSERT_TRUE(r.connected);
        EXPECT_EQ(r.status, 200) << r.response;
        // 「无法判定配置状态」与「配置已校验正常」是两种语义：store 为 nullptr 时必须报
        // unknown，混同为 ok 会让「配置被拒」在监控侧静默通过。
        EXPECT_NE(r.response.find("\"configStatus\":\"unknown\""), std::string::npos) << r.response;
        // 判空不得吞掉既有字段：name/port 仍须出现。
        EXPECT_NE(r.response.find("\"name\":\"rk_wcfr\""), std::string::npos) << r.response;
        EXPECT_NE(r.response.find("\"port\":"), std::string::npos) << r.response;
    }
    {
        const std::string req = "GET /api/v1/acceleration HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
        const auto r = runHttpRequest(L"test-secret-token", req, nullptr);
        ASSERT_TRUE(r.connected);
        EXPECT_EQ(r.status, 200) << r.response;
    }
}

// FACE-CONFIG-001 独立可见通道（正常装载侧）：从空目录初始化 store（无 config.json ⇒
// 落入默认值分支，configRejectedOnLoad=false），health 必须恒带 configStatus:"ok"。
// 断言 configStatus 的存在性即证明旧配置被拒时的监控语义可与「对端旧版本」区分。
TEST(HttpFacesAuth, HealthExposesConfigStatusOk) {
    auto store = makeAuthConfigStore(L"health_ok_config");
    const std::string req = "GET /api/v1/health HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
    const auto r = runHttpRequest(nullptr, req, store.get());
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 200) << r.response;
    EXPECT_NE(r.response.find("\"configStatus\":\"ok\""), std::string::npos) << r.response;
    // 正常装载无告警/无隔离 ⇒ 按需字段不出现。
    EXPECT_EQ(r.response.find("\"configWarning\""), std::string::npos) << r.response;
    EXPECT_EQ(r.response.find("\"configQuarantinedTo\""), std::string::npos) << r.response;
}

// FACE-CONFIG-001 独立可见通道（被拒侧）：config.json 存在但无法装载 ⇒ 以默认值启动，
// health 必须暴露 configStatus:"rejected"、configWarning（告警文本）与 configQuarantinedTo
// （被改名另存为证据的坏文件名）。注意：该用例依赖 IMP-CFG-core 冻结接口的实现语义，
// 若其实现改变（例如解析失败不触发隔离），此处会如实变红。
TEST(HttpFacesAuth, HealthExposesRejectedConfigStatus) {
    auto store = makeRejectedConfigStore(L"health_rejected_config");
    const std::string req = "GET /api/v1/health HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
    const auto r = runHttpRequest(nullptr, req, store.get());
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 200) << r.response;
    EXPECT_NE(r.response.find("\"configStatus\":\"rejected\""), std::string::npos) << r.response;
    EXPECT_NE(r.response.find("\"configWarning\""), std::string::npos) << r.response;
    EXPECT_NE(r.response.find("\"configQuarantinedTo\""), std::string::npos) << r.response;
}

// FACE-CONFIG-011 独立可见通道（**降级侧**）：装载完成但本次启动存在告警（密钥不可用 ⇒ 默认配置序列化
// 未通过 schema 被拒写）⇒ configRejectedOnLoad=false 而 initWarning 非空 ⇒ health 必须报
// configStatus:"degraded"。修复前该场景被错误地报成 "ok"（装载成功被当作无问题），与三态原则口径不一致：
// 「装载成功」与「装载成功且无告警」不是同一语义。判别力：把 handler 的判据退回仅看 configRejectedOnLoad
// ⇒ 本用例红。
TEST(HttpFacesAuth, HealthExposesDegradedConfigStatus) {
    auto store = makeDegradedConfigStore(L"health_degraded_config");
    ASSERT_FALSE(store->configRejectedOnLoad()) << "前置：降级场景不得被误判为 rejected";
    ASSERT_FALSE(store->initWarning().empty()) << "前置：降级场景必须有告警文本";
    const std::string req = "GET /api/v1/health HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
    const auto r = runHttpRequest(nullptr, req, store.get());
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 200) << r.response;
    EXPECT_NE(r.response.find("\"configStatus\":\"degraded\""), std::string::npos) << r.response;
    // 降级同时暴露告警文本（供监控定位）。
    EXPECT_NE(r.response.find("\"configWarning\""), std::string::npos) << r.response;
}

// RED→GREEN：SSE 流（StreamSessionRunner 旁路）在启用认证后必须 401。
// 修复前：无鉴权直通旁路 → pipe=null 返回 503（本用例失败=RED）；修复后：401。
TEST(HttpFacesAuth, UnauthenticatedStreamRejectedWhenAuthEnabled) {
    const std::string req = "GET /api/v1/faces/stream HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
    const auto r = runHttpRequest(L"test-secret-token", req, nullptr);
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 401) << r.response;
}

// ── S-SEC-B09-004：跨站请求伪造（CSRF）防护 ─────────────────────
TEST(HttpFacesHost, DnsRebindingWriteRejectedBeforeMutation) {
    auto store = makeAuthConfigStore(L"dns_rebinding");
    const int previousPort = store->current().http.port;
    const std::string body = "{\"http\":{\"port\":8090}}";
    const std::string req = "PUT /api/v1/settings HTTP/1.1\r\nHost: evil.example\r\n"
                            "Sec-Fetch-Site: same-site\r\n"
                            "Content-Type: application/json\r\nContent-Length: " +
                            std::to_string(body.size()) + "\r\n\r\n" + body;
    const auto r = runHttpRequest(nullptr, req, store.get());
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 403);
    EXPECT_EQ(store->current().http.port, previousPort);
}

TEST(HttpFacesHost, RebindingCannotReadApiStaticOrStreams) {
    for (const auto* path : {"/api/v1/health", "/", "/api/v1/faces/stream", "/api/v1/preview.mjpeg"}) {
        const auto r = runHttpRequest(nullptr, std::string("GET ") + path +
            " HTTP/1.1\r\nHost: evil.example\r\nSec-Fetch-Site: same-origin\r\n\r\n", nullptr, true);
        ASSERT_TRUE(r.connected);
        EXPECT_EQ(r.status, 403) << path;
    }
}

TEST(HttpFacesHost, LoopbackAuthoritiesAccepted) {
    for (const auto* authority : {"127.0.0.1", "127.0.0.1:8080", "localhost",
            "LOCALHOST:5173", "[::1]", "[::1]:65535"}) {
        const auto r = runHttpRequest(nullptr, std::string(
            "GET /api/v1/health HTTP/1.1\r\nHost: ") + authority + "\r\n\r\n", nullptr);
        ASSERT_TRUE(r.connected);
        EXPECT_EQ(r.status, 200) << authority;
    }
}

TEST(HttpFacesHost, MissingMalformedOrDuplicateAuthoritiesRejected) {
    for (const auto* headers : {"", "Host: \r\n", "Host: localhost.evil.example\r\n",
            "Host: 127.0.0.1.evil.example\r\n", "Host: localhost:abc\r\n",
            "Host: localhost:65536\r\n", "Host: localhost:\r\n", "Host: ::1\r\n",
            "Host: [::1]:80:90\r\n", "Host: user@localhost\r\n",
            "Host: 127.0.0.1\r\nhOsT: evil.example\r\n",
            "Host: 127.0.0.1\r\nHost: 127.0.0.1\r\n"}) {
        const auto r = runHttpRequest(nullptr,
            std::string("GET /api/v1/health HTTP/1.1\r\n") + headers + "\r\n", nullptr);
        ASSERT_TRUE(r.connected);
        EXPECT_EQ(r.status, 403);
    }
}

// 决策树（冻结于 docs/security/auth-model.md §3.5）：
//  - 仅对写方法（POST/PUT/DELETE）校验；读方法与 GET 不受影响；
//  - Sec-Fetch-Site: cross-site → 拒绝（现代浏览器强信号，独立于 Origin）；
//  - Sec-Fetch-Site 缺失（旧浏览器）：Origin 存在且 host 非本机回环 → 拒绝；
//    字面量 "null"（沙箱 iframe / data: 等无源上下文）→ 拒绝；
//  - Origin/Sec-Fetch-Site 均缺失（curl / API 客户端 / 旧浏览器）→ 放行；
//  - 同源写（Origin: http://127.0.0.1:* 或 http://localhost:*）→ 放行。
// 所有写请求均携带有效 Bearer token，以隔离"认证已通过、仅 CSRF 决定成败"。

// RED→GREEN 主判别：跨站 Origin 的已认证写请求必须 403。
// 修复前：无 CSRF 校验 → 200（本用例失败=RED）；修复后：403（GREEN）。
TEST(HttpFacesAuth, CrossSiteOriginWriteRejected) {
    auto store = makeAuthConfigStore(L"csrf_cross_site_origin");
    const std::string body = "{\"http\":{\"port\":8090}}";
    const std::string req = "PUT /api/v1/settings HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                            "Authorization: Bearer test-secret-token\r\n"
                            "Origin: https://evil.example\r\n"
                            "Content-Type: application/json\r\nContent-Length: " +
                            std::to_string(body.size()) + "\r\n\r\n" + body;
    const auto r = runHttpRequest(L"test-secret-token", req, store.get());
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 403) << r.response;
}

// 跨站表单 POST（application/x-www-form-urlencoded，无 CORS 预检的典型 CSRF 载体）
// 同样必须 403：浏览器强制携带 Origin，host 为攻击源。
TEST(HttpFacesAuth, CrossSiteFormPostRejected) {
    const std::string body = "personId=attacker";
    const std::string req = "POST /api/v1/actions/enroll HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                            "Authorization: Bearer test-secret-token\r\n"
                            "Origin: https://evil.example\r\n"
                            "Content-Type: application/x-www-form-urlencoded\r\nContent-Length: " +
                            std::to_string(body.size()) + "\r\n\r\n" + body;
    const auto r = runHttpRequest(L"test-secret-token", req, nullptr);
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 403) << r.response;
}

// 现代浏览器强信号：即便不带 Origin，Sec-Fetch-Site: cross-site 也必须 403。
TEST(HttpFacesAuth, CrossSiteSecFetchSiteRejected) {
    auto store = makeAuthConfigStore(L"csrf_cross_site_sec_fetch");
    const std::string body = "{\"http\":{\"port\":8090}}";
    const std::string req = "PUT /api/v1/settings HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                            "Authorization: Bearer test-secret-token\r\n"
                            "Sec-Fetch-Site: cross-site\r\n"
                            "Content-Type: application/json\r\nContent-Length: " +
                            std::to_string(body.size()) + "\r\n\r\n" + body;
    const auto r = runHttpRequest(L"test-secret-token", req, store.get());
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 403) << r.response;
}

// 合法同源写（SPA 由本服务以 127.0.0.1 托管）：Origin 为 http://127.0.0.1:* → 放行 200。
TEST(HttpFacesAuth, SameOriginLoopbackWriteAccepted) {
    auto store = makeAuthConfigStore(L"csrf_same_origin_127");
    const std::string body = "{\"http\":{\"port\":8090}}";
    const std::string req = "PUT /api/v1/settings HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                            "Authorization: Bearer test-secret-token\r\n"
                            "Origin: http://127.0.0.1:8080\r\n"
                            "Content-Type: application/json\r\nContent-Length: " +
                            std::to_string(body.size()) + "\r\n\r\n" + body;
    const auto r = runHttpRequest(L"test-secret-token", req, store.get());
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 200) << r.response;
}

// 合法同源写（localhost 别名）：Origin 为 http://localhost:* → 放行 200。
TEST(HttpFacesAuth, SameOriginLocalhostWriteAccepted) {
    auto store = makeAuthConfigStore(L"csrf_same_origin_localhost");
    const std::string body = "{\"http\":{\"port\":8090}}";
    const std::string req = "PUT /api/v1/settings HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                            "Authorization: Bearer test-secret-token\r\n"
                            "Origin: http://localhost:9000\r\n"
                            "Content-Type: application/json\r\nContent-Length: " +
                            std::to_string(body.size()) + "\r\n\r\n" + body;
    const auto r = runHttpRequest(L"test-secret-token", req, store.get());
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 200) << r.response;
}

// 同源写带 Sec-Fetch-Site: same-origin → 放行（非 cross-site 均放行）。
TEST(HttpFacesAuth, SameOriginSecFetchSiteAccepted) {
    auto store = makeAuthConfigStore(L"csrf_same_origin_sec_fetch");
    const std::string body = "{\"http\":{\"port\":8090}}";
    const std::string req = "PUT /api/v1/settings HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                            "Authorization: Bearer test-secret-token\r\n"
                            "Origin: http://127.0.0.1:8080\r\n"
                            "Sec-Fetch-Site: same-origin\r\n"
                            "Content-Type: application/json\r\nContent-Length: " +
                            std::to_string(body.size()) + "\r\n\r\n" + body;
    const auto r = runHttpRequest(L"test-secret-token", req, store.get());
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 200) << r.response;
}

// curl / API 客户端兼容：无 Origin / 无 Sec-Fetch-Site 的写请求照常放行（不破坏 SEC-02）。
TEST(HttpFacesAuth, HeadlessClientWriteAcceptedWithoutOrigin) {
    auto store = makeAuthConfigStore(L"csrf_headless_client");
    const std::string body = "{\"http\":{\"port\":8090}}";
    const std::string req = "PUT /api/v1/settings HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                            "Authorization: Bearer test-secret-token\r\n"
                            "Content-Type: application/json\r\nContent-Length: " +
                            std::to_string(body.size()) + "\r\n\r\n" + body;
    const auto r = runHttpRequest(L"test-secret-token", req, store.get());
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 200) << r.response;
}

// 无源上下文：Origin 头存在但值为空 → 403（与字面量 "null" 同判，见 auth-model.md §3.5）。
// 钉 HttpFacesServer.cpp:719 `v.empty() || v == "null"` 的拒绝分支 —— 空 Origin 的写请求
// 不得因"读取到空串"而被当作"头缺失"放行（缺失才放行，空值必须拒绝）。
TEST(HttpFacesAuth, WriteWithEmptyOriginRejected) {
    auto store = makeAuthConfigStore(L"csrf_empty_origin");
    const std::string body = "{\"http\":{\"port\":8090}}";
    const std::string req = "PUT /api/v1/settings HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                            "Authorization: Bearer test-secret-token\r\n"
                            "Origin:\r\n"
                            "Content-Type: application/json\r\nContent-Length: " +
                            std::to_string(body.size()) + "\r\n\r\n" + body;
    const auto r = runHttpRequest(L"test-secret-token", req, store.get());
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 403) << r.response;
}

// ── SEC-02：认证畸形 Authorization 头 fail-closed（RFC 6750 / auth-model.md §3.4）────
// HTTP 认证解析契约（生产实现 HttpFacesServer.cpp）：
//  - 仅接受 `Bearer` scheme（RFC 6750 scheme 大小写不敏感）；
//  - 分隔符必须是单个空格：无空格 / tab 分隔都视为畸形 → 拒绝；
//  - 多个 Authorization 头只取第一个（读取时 break），首条畸形即拒绝。
// 所有用例均启用认证（配置 token），验证畸形头一律 401，绝不因畸形而放行。

// Basic scheme（合法 HTTP 认证 scheme，但本项目只接受 Bearer）→ 401。
TEST(HttpFacesAuth, BasicSchemeRejected) {
    const std::string req = "GET /api/v1/models HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                            "Authorization: Basic dXNlcjpwYXNz\r\n\r\n";
    const auto r = runHttpRequest(L"test-secret-token", req, nullptr);
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 401) << r.response;
    EXPECT_NE(r.response.find("\"unauthorized\""), std::string::npos) << r.response;
}

// `Bearer` 无空格无 token（find(' ') 为 npos）→ 401。
TEST(HttpFacesAuth, BearerWithoutSpaceRejected) {
    const std::string req = "GET /api/v1/models HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                            "Authorization: Bearer\r\n\r\n";
    const auto r = runHttpRequest(L"test-secret-token", req, nullptr);
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 401) << r.response;
}

// 大写 scheme `BEARER`：RFC 6750 规定 scheme 大小写不敏感，故 `BEARER <正确 token>`
// 会被接受（生产注释明确此契约）。本用例验证的 fail-closed 性质是：大写 scheme 不构成
// 绕过——携带错误 token 时仍必须 401；同时以正确 token 断言大写 scheme 不破坏 RFC 契约。
TEST(HttpFacesAuth, UppercaseSchemeDoesNotBypassTokenCheck) {
    {
        const std::string req = "GET /api/v1/models HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                                "Authorization: BEARER wrong-token\r\n\r\n";
        const auto r = runHttpRequest(L"test-secret-token", req, nullptr);
        ASSERT_TRUE(r.connected);
        EXPECT_EQ(r.status, 401) << r.response;
    }
    {
        const std::string req = "GET /api/v1/models HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                                "Authorization: BEARER test-secret-token\r\n\r\n";
        const auto r = runHttpRequest(L"test-secret-token", req, nullptr);
        ASSERT_TRUE(r.connected);
        EXPECT_EQ(r.status, 200) << r.response;
    }
}

// tab 分隔 `Bearer\t<token>`：解析器只认空格，tab 使 find(' ') 为 npos →
// 即使 token 正确也畸形 → 401（fail-closed）。
TEST(HttpFacesAuth, TabSeparatedSchemeRejected) {
    const std::string req = "GET /api/v1/models HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                            "Authorization: Bearer\ttest-secret-token\r\n\r\n";
    const auto r = runHttpRequest(L"test-secret-token", req, nullptr);
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 401) << r.response;
}

// 多个 Authorization 头：读取仅取第一个，首条为畸形 Basic 时即使后随有效 Bearer 也必须
// 401 —— 头歧义不得通过"追加一条有效头"绕过校验（fail-closed）。
TEST(HttpFacesAuth, DuplicateAuthorizationMalformedFirstRejected) {
    const std::string req = "GET /api/v1/models HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                            "Authorization: Basic dXNlcjpwYXNz\r\n"
                            "Authorization: Bearer test-secret-token\r\n\r\n";
    const auto r = runHttpRequest(L"test-secret-token", req, nullptr);
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 401) << r.response;
}

// ── SEC-07：CSRF 与认证正交（auth-model.md §3.5）────────────────────
// 兼容模式（未配置 token = 匿名放行）只豁免"认证"，不豁免 CSRF：跨站 Origin 的写请求
// 在无 token 配置下同样必须 403。判别点：无 Authorization 头 + 跨站 Origin 的 POST。
TEST(HttpFacesAuth, CrossSiteWriteRejectedWithoutAuthToken) {
    const std::string body = "personId=attacker";
    const std::string req = "POST /api/v1/actions/enroll HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                            "Origin: https://evil.example\r\n"
                            "Content-Type: application/x-www-form-urlencoded\r\nContent-Length: " +
                            std::to_string(body.size()) + "\r\n\r\n" + body;
    const auto r = runHttpRequest(nullptr, req, nullptr);
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 403) << r.response;
    EXPECT_NE(r.response.find("\"cross_site_forbidden\""), std::string::npos) << r.response;
}

// ── A1-1：多级作用域 Token 注册表与 /ws/assistant 边界（auth-model.md §9）────

// 注册表只保存 SHA-256 摘要（落盘不含明文）、恒定时间鉴权、吊销即时生效、saveAtomic/load 往返。
TEST(ScopedTokenRegistry, IssueAuthenticateAndRevoke) {
    const auto base = std::filesystem::temp_directory_path() / L"rk3288_opencv_win_auth_tests" / L"scoped_registry";
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(base, ec);
    const auto storePath = base / "tokens.conf";

    vf_service::ScopedTokenRegistry registry(storePath);
    std::string token;
    std::string tokenId;
    ASSERT_TRUE(registry.issueToken(vf_service::AuthScope::L0Read, "consumer-l0", token, tokenId));
    EXPECT_FALSE(token.empty());
    EXPECT_FALSE(tokenId.empty());

    vf_service::AuthScope matched = vf_service::AuthScope::Anonymous;
    std::string label;
    ASSERT_TRUE(registry.authenticate(token, matched, label));
    EXPECT_EQ(matched, vf_service::AuthScope::L0Read);
    EXPECT_EQ(label, "consumer-l0");

    // listTokens 只返回元数据，不返回明文。
    const auto list = registry.listTokens();
    ASSERT_EQ(list.size(), 1u);
    EXPECT_EQ(list[0].tokenId, tokenId);
    EXPECT_EQ(list[0].scope, vf_service::AuthScope::L0Read);
    EXPECT_EQ(list[0].label, "consumer-l0");
    EXPECT_FALSE(list[0].revoked);

    // 落盘文件不得出现明文 token；load 后仍可鉴权。
    ASSERT_TRUE(registry.saveAtomic());
    {
        std::ifstream in(storePath, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        EXPECT_EQ(ss.str().find(token), std::string::npos);
    }
    vf_service::ScopedTokenRegistry reloaded(storePath);
    ASSERT_TRUE(reloaded.load());
    ASSERT_TRUE(reloaded.authenticate(token, matched, label));
    EXPECT_EQ(matched, vf_service::AuthScope::L0Read);

    // 吊销立即生效并持久化。
    ASSERT_TRUE(registry.revokeToken(tokenId));
    EXPECT_FALSE(registry.authenticate(token, matched, label));
    ASSERT_TRUE(registry.saveAtomic());
    vf_service::ScopedTokenRegistry afterRevoke(storePath);
    ASSERT_TRUE(afterRevoke.load());
    EXPECT_FALSE(afterRevoke.authenticate(token, matched, label));

    // 错误 token 与非法作用域签发均拒绝。
    EXPECT_FALSE(registry.authenticate("not-a-valid-token", matched, label));
    std::string badToken, badId;
    EXPECT_FALSE(registry.issueToken(vf_service::AuthScope::Admin, "bad-scope", badToken, badId));
}

// L0/L1 Token 访问既有管理端点（PUT settings / DELETE persons）必须 403（先 401 后 403）。
TEST(HttpFacesAuth, L0AndL1TokensForbiddenOnAdminEndpoints) {
    auto store = makeAuthConfigStore(L"scoped_forbidden");
    const auto base = std::filesystem::temp_directory_path() / L"rk3288_opencv_win_auth_tests" / L"scoped_http";
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(base, ec);
    vf_service::ScopedTokenRegistry registry(base / "tokens.conf");
    std::string l0Token, l0Id, l1Token, l1Id;
    ASSERT_TRUE(registry.issueToken(vf_service::AuthScope::L0Read, "consumer-l0", l0Token, l0Id));
    ASSERT_TRUE(registry.issueToken(vf_service::AuthScope::L1Write, "consumer-l1", l1Token, l1Id));
    const auto configure = [&registry](vf_service::HttpFacesServer& server) {
        server.setScopedTokenRegistry(&registry);
    };

    for (const std::string& token : {l0Token, l1Token}) {
        const std::string body = "{\"http\":{\"port\":8090}}";
        const std::string put = "PUT /api/v1/settings HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                                "Authorization: Bearer " + token + "\r\n"
                                "Content-Type: application/json\r\nContent-Length: " +
                                std::to_string(body.size()) + "\r\n\r\n" + body;
        const auto r = runHttpRequestWithSetup(L"test-secret-token", put, store.get(), configure);
        ASSERT_TRUE(r.connected);
        EXPECT_EQ(r.status, 403) << r.response;
        EXPECT_NE(r.response.find("\"forbidden\""), std::string::npos) << r.response;

        const std::string del = "DELETE /api/v1/persons/u1 HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                                "Authorization: Bearer " + token + "\r\nContent-Length: 0\r\n\r\n";
        const auto d = runHttpRequestWithSetup(L"test-secret-token", del, store.get(), configure);
        ASSERT_TRUE(d.connected);
        EXPECT_EQ(d.status, 403) << d.response;
        EXPECT_NE(d.response.find("\"forbidden\""), std::string::npos) << d.response;
    }
}

// 配置全局 Admin Token 时，/ws/assistant 升级请求不带 HTTP Bearer 仍进入 WS 握手处理器；
// 对照普通管理端点依然 401（不因该豁免被放宽）。
TEST(HttpFacesAuth, WsAssistantExemptFromAdminBearerToken) {
    bool handlerInvoked = false;
    const std::string upgrade = "GET /ws/assistant HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                                "Upgrade: websocket\r\nConnection: Upgrade\r\n"
                                "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                                "Sec-WebSocket-Version: 13\r\n\r\n";
    const auto ws = runHttpRequestWithSetup(L"test-secret-token", upgrade, nullptr,
        [&handlerInvoked](vf_service::HttpFacesServer& server) {
            server.setWsAssistantHandler([&handlerInvoked](const vf_service::HttpFacesServer::HttpRequest&) {
                handlerInvoked = true;
                vf_service::HttpFacesServer::HttpResponse resp;
                resp.status = 200;
                resp.reason = "OK";
                resp.contentType = "text/plain";
                resp.body = "ws-handshake-stub";
                return resp;
            });
        });
    ASSERT_TRUE(ws.connected);
    EXPECT_TRUE(handlerInvoked);
    EXPECT_EQ(ws.status, 200) << ws.response;
    EXPECT_NE(ws.response.find("ws-handshake-stub"), std::string::npos) << ws.response;

    const auto control = runHttpRequest(L"test-secret-token",
        "GET /api/v1/settings HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n", nullptr);
    ASSERT_TRUE(control.connected);
    EXPECT_EQ(control.status, 401) << control.response;
}

// R-02：流式端点统一要求 Admin 作用域；L0/L1 Token 访问三条流路径一律 403 JSON 错误体。
TEST(HttpFacesAuth, StreamEndpointsRejectL0AndL1Tokens) {
    const auto base = std::filesystem::temp_directory_path() / L"rk3288_opencv_win_auth_tests" / L"scoped_stream";
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(base, ec);
    vf_service::ScopedTokenRegistry registry(base / L"tokens.conf");
    std::string l0Token, l0Id, l1Token, l1Id;
    ASSERT_TRUE(registry.issueToken(vf_service::AuthScope::L0Read, "consumer-l0", l0Token, l0Id));
    ASSERT_TRUE(registry.issueToken(vf_service::AuthScope::L1Write, "consumer-l1", l1Token, l1Id));
    const auto configure = [&registry](vf_service::HttpFacesServer& server) {
        server.setScopedTokenRegistry(&registry);
    };
    const char* paths[] = {"/api/faces/stream", "/api/v1/faces/stream", "/api/v1/preview.mjpeg"};
    for (const std::string& token : {l0Token, l1Token}) {
        for (const char* path : paths) {
            const std::string req = std::string("GET ") + path +
                                    " HTTP/1.1\r\nHost: 127.0.0.1\r\nAuthorization: Bearer " + token + "\r\n\r\n";
            const auto r = runStreamRequestWithSetup(L"test-secret-token", req, configure);
            ASSERT_TRUE(r.connected) << path;
            EXPECT_EQ(r.status, 403) << path << " response=" << r.response;
            EXPECT_NE(r.response.find("\"forbidden\""), std::string::npos)
                << path << " response=" << r.response;
        }
    }
}

// R-03：/ws/assistant 升级前校验 Sec-Fetch-Site 与 Origin；跨站/非法 Origin 返回 403，
// 不调用 WS 处理器、不回 101；合法回环 Origin、非 cross-site 的 Sec-Fetch-Site 与无来源头客户端仍放行。
TEST(HttpFacesAuth, WsAssistantRejectsCrossSiteOriginAndSecFetchSite) {
    bool handlerInvoked = false;
    const auto configure = [&handlerInvoked](vf_service::HttpFacesServer& server) {
        server.setWsAssistantHandler([&handlerInvoked](const vf_service::HttpFacesServer::HttpRequest&) {
            handlerInvoked = true;
            vf_service::HttpFacesServer::HttpResponse resp;
            resp.status = 101;
            resp.reason = "Switching Protocols";
            resp.contentType = "text/plain";
            return resp;
        });
    };
    const std::string base = "GET /ws/assistant HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                             "Upgrade: websocket\r\nConnection: Upgrade\r\n"
                             "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                             "Sec-WebSocket-Version: 13\r\n";
    struct Case {
        const char* extra;
        bool blocked;
        const char* label;
    };
    const Case cases[] = {
        {"Sec-Fetch-Site: cross-site\r\n", true, "cross-site"},
        {"Sec-Fetch-Site: Cross-Site\r\n", true, "cross-site-case-insensitive"},
        {"Origin: https://evil.example\r\n", true, "cross-origin"},
        {"Origin: null\r\n", true, "null-origin"},
        {"Origin:\r\n", true, "empty-origin"},
        {"Origin: not-a-valid-origin\r\n", true, "malformed-origin"},
        {"Sec-Fetch-Site: same-origin\r\nOrigin: https://evil.example\r\n", false, "same-origin-signal"},
        {"Origin: http://127.0.0.1:5173\r\n", false, "loopback-origin"},
        {"", false, "no-origin-headers"},
    };
    for (const auto& tc : cases) {
        handlerInvoked = false;
        const auto r = runHttpRequestWithSetup(L"test-secret-token", base + tc.extra + "\r\n", nullptr, configure);
        ASSERT_TRUE(r.connected) << tc.label;
        if (tc.blocked) {
            EXPECT_EQ(r.status, 403) << tc.label << " response=" << r.response;
            EXPECT_EQ(r.response.find("HTTP/1.1 101"), std::string::npos)
                << tc.label << " response=" << r.response;
            EXPECT_NE(r.response.find("cross_site_forbidden"), std::string::npos)
                << tc.label << " response=" << r.response;
            EXPECT_FALSE(handlerInvoked) << tc.label;
        } else {
            EXPECT_EQ(r.status, 101) << tc.label << " response=" << r.response;
            EXPECT_TRUE(handlerInvoked) << tc.label;
        }
    }
}

// ── S-SEC-B09-005：流会话配额（FPS 预算 / 字节配额 / 会话超时）────────────────────
// 背景：全局 ConnectionQuota=64 只限制"并发连接数"，不限制单个流会话消耗的
// CPU / 字节 / 时长 —— MJPEG 可被恶意客户端迫使按源帧率（30+ fps）连续 JPEG 编码；
// SSE/MJPEG 会话可被无限期持有。本组用例直接驱动 StreamSessionRunner
// （真实 Winsock socket 对 + 合成帧提供器），以极小注入配额验证三种机制：
//  - FPS 预算：超过预算的写入被节流（帧间最小间隔 1000/fps ms）；
//  - 字节配额：单会话累计写字节超限 → 拒绝写入并终止会话；
//  - 会话超时：存活超过 maxSessionDuration → 自动断开（SSE/MJPEG 共用）。
// 生产默认值（mjpegMaxFps=20、8GiB 字节回退、30min 时长）及产品依据见
// StreamLimits 注释与 docs/security/auth-model.md §8。

namespace {

// 建立本机回环 socket 对：serverSock 供 StreamSessionRunner 写入，clientSock 供测试读取。
// 与 findFreePort 同法（bind(0) + listen + connect + accept），避免依赖固定测试端口。
bool makeLoopbackSocketPair(SOCKET& serverSock, SOCKET& clientSock) {
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == INVALID_SOCKET) return false;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(ls, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        listen(ls, 1) != 0) {
        closesocket(ls);
        return false;
    }
    int len = sizeof(addr);
    if (getsockname(ls, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        closesocket(ls);
        return false;
    }
    SOCKET c = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (c == INVALID_SOCKET) { closesocket(ls); return false; }
    if (connect(c, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        closesocket(c);
        closesocket(ls);
        return false;
    }
    SOCKET s = accept(ls, nullptr, nullptr);
    closesocket(ls);
    if (s == INVALID_SOCKET) { closesocket(c); return false; }
    // ★ 与服务端生产口径对齐（2026-09-28 补）：HttpFacesServer.cpp 对每个 accept 到的连接都设
    //   SO_SNDTIMEO（kSocketTimeoutMs = 5000），因为 StreamSessionRunner::writeRaw 的 `::send`
    //   是**阻塞**调用、自身无超时。本 helper 原先**不设**这一项 ⇒ 一旦读者停止消费，
    //   无界阻塞就完全交给 `th.join()` 承担，表现为 ctest 的 `TIMEOUT 120`（读数看起来像 flake，
    //   实际是阻塞）。补上后，最坏情况退化为「5s 后 writeRaw 返回 false、会话自行终止」，
    //   即**把无界挂起变成有界可观测的失败**。
    {
        const DWORD sndTimeoutMs = 5000;
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO,
                   reinterpret_cast<const char*>(&sndTimeoutMs), sizeof(sndTimeoutMs));
    }
    serverSock = s;
    clientSock = c;
    return true;
}

// 设置客户端接收超时：recv 在无数据时周期返回，令"等待 runnerDone / 截止时间"
// 的循环得以推进，避免服务端停止后 recv 永久阻塞。
void setRecvTimeoutMs(SOCKET s, DWORD ms) {
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ms), sizeof(ms));
}

// 读取 socket 直到连接关闭或超时（超时/无数据时继续，截止时间到才返回）。
std::string recvUntilDeadline(SOCKET s, std::chrono::milliseconds windowMs) {
    std::string out;
    const auto deadline = std::chrono::steady_clock::now() + windowMs;
    char buf[4096];
    while (std::chrono::steady_clock::now() < deadline) {
        const int n = recv(s, buf, static_cast<int>(sizeof(buf)), 0);
        if (n > 0) out.append(buf, buf + n);
        else if (n == 0) break;  // 对端关闭
    }
    return out;
}

}  // namespace

// RED→GREEN 判别 1：超过 FPS 预算的写入被节流。
// 修复前 runMjpeg 无帧间最小间隔 → 合成提供器立即出帧，1.5s 内编码/写入数百帧；
// 修复后 ≤ 预算帧率（fps=10 → 100ms 间隔）→ 1.5s 内 ≤ ~15 帧。
TEST(HttpFacesStreamQuota, MjpegFpsThrottle) {
    WSADATA wsaData;
    ASSERT_EQ(WSAStartup(MAKEWORD(2, 2), &wsaData), 0);
    SOCKET serverSock = INVALID_SOCKET, clientSock = INVALID_SOCKET;
    ASSERT_TRUE(makeLoopbackSocketPair(serverSock, clientSock));
    setRecvTimeoutMs(clientSock, 50);

    cv::Mat frame(48, 64, CV_8UC3, cv::Scalar(90, 60, 30));
    std::atomic<bool> running{true};
    vf_service::StreamLimits limits;
    limits.mjpegMaxFps = 10;  // 帧间最小间隔 100ms（生产默认 20fps，测试注入小预算加速判别）
    vf_service::StreamSessionRunner runner(
        running, [&](cv::Mat& out) { out = frame; return true; }, limits);

    std::thread th([&]() {
        runner.run(static_cast<std::uintptr_t>(serverSock), vf_service::StreamType::Mjpeg);
    });

    const std::string data = recvUntilDeadline(clientSock, std::chrono::milliseconds(1500));

    running = false;
    // ★ 顺序：先关**客户端** socket，再 join（2026-09-28 修）。此刻本线程已停止 recv，
    //   runner 的写入原语是阻塞 `::send`（StreamSessionRunner.cpp 的 writeRaw 循环；本文件的
    //   socket 对另有 `SO_SNDTIMEO = 5000` 兜底）⇒ 若服务端正卡在 send 上，`running = false`
    //   **无法**令其返回；join 只能靠「send 报错」或「5s 发送超时」才有可能返回。
    //   ⚠️ 原写「而原先**唯一**能解塞的动作（closesocket(clientSock)）」——**该全称句不成立**：
    //     关 serverSock 同样能让阻塞的 send 立即失败（实测 0ms），且上面的 `SO_SNDTIMEO` 也会兜底
    //     （有界 5s）。准确说法是：**关掉对端是「最快」的解塞手段**，把它排在 join 之后会让它来得
    //     太晚 —— 超过本用例的判据窗口。
    //   关掉对端 ⇒ send 立刻失败 ⇒ writeRaw 返回 false ⇒ 线程退出 ⇒ join 返回。
    closesocket(clientSock);
    th.join();
    closesocket(serverSock);
    WSACleanup();

    // 帧边界计数：multipart 每帧部分以 "--rk_boundary\r\n" 开头（响应头仅含
    // "boundary=rk_boundary"，无前导 --，不计数）。
    const std::string boundary = "--rk_boundary";
    int parts = 0;
    for (std::size_t pos = 0; (pos = data.find(boundary, pos)) != std::string::npos;) {
        ++parts;
        pos += boundary.size();
    }
    // 正常流可用：节流下仍持续出帧（1.5s / 100ms ≈ 15 帧）
    EXPECT_GE(parts, 3) << "正常 MJPEG 流未工作（无帧到达）";
    // 资源有界：写入被节流在预算内（≤ 窗口/间隔 + 首帧即时 + 调度抖动余量）
    EXPECT_LE(parts, 20) << "超过 FPS 预算的写入未被节流 parts=" << parts;
}

// RED→GREEN 判别 2：单会话字节配额耗尽 → 拒绝写入并终止会话。
// 修复前无字节记账 → 会话持续编码/写入直至 running=false（runnerDone 不置位 = RED）。
TEST(HttpFacesStreamQuota, MjpegByteQuotaTerminatesSession) {
    WSADATA wsaData;
    ASSERT_EQ(WSAStartup(MAKEWORD(2, 2), &wsaData), 0);
    SOCKET serverSock = INVALID_SOCKET, clientSock = INVALID_SOCKET;
    ASSERT_TRUE(makeLoopbackSocketPair(serverSock, clientSock));
    setRecvTimeoutMs(clientSock, 100);

    cv::Mat frame(48, 64, CV_8UC3, cv::Scalar(90, 60, 30));
    std::atomic<bool> running{true};
    std::atomic<bool> runnerDone{false};
    vf_service::StreamLimits limits;
    limits.maxBytesPerSession = 4096;  // 极小配额：数百字节后即耗尽（生产默认 8GiB）
    vf_service::StreamSessionRunner runner(
        running, [&](cv::Mat& out) { out = frame; return true; }, limits);

    std::thread th([&]() {
        runner.run(static_cast<std::uintptr_t>(serverSock), vf_service::StreamType::Mjpeg);
        runnerDone = true;
    });

    std::string data;
    char buf[4096];
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline && !runnerDone.load()) {
        const int n = recv(clientSock, buf, static_cast<int>(sizeof(buf)), 0);
        if (n > 0) data.append(buf, buf + n);
        else if (n == 0) break;
    }

    running = false;
    // ★ 顺序：先关**客户端** socket，再 join（2026-09-28 修）。此刻本线程已停止 recv，
    //   runner 的写入原语是阻塞 `::send`（StreamSessionRunner.cpp 的 writeRaw 循环；本文件的
    //   socket 对另有 `SO_SNDTIMEO = 5000` 兜底）⇒ 若服务端正卡在 send 上，`running = false`
    //   **无法**令其返回；join 只能靠「send 报错」或「5s 发送超时」才有可能返回。
    //   ⚠️ 原写「而原先**唯一**能解塞的动作（closesocket(clientSock)）」——**该全称句不成立**：
    //     关 serverSock 同样能让阻塞的 send 立即失败（实测 0ms），且上面的 `SO_SNDTIMEO` 也会兜底
    //     （有界 5s）。准确说法是：**关掉对端是「最快」的解塞手段**，把它排在 join 之后会让它来得
    //     太晚 —— 超过本用例的判据窗口。
    //   关掉对端 ⇒ send 立刻失败 ⇒ writeRaw 返回 false ⇒ 线程退出 ⇒ join 返回。
    closesocket(clientSock);
    th.join();
    closesocket(serverSock);

    // 会话被字节配额终止（资源有界，而非依赖 running=false 外力停止）
    EXPECT_TRUE(runnerDone.load()) << "字节配额未生效：会话未自行终止";
    // 写出的数据不超配额（含头部/半帧余量）
    EXPECT_LE(data.size(), static_cast<std::size_t>(limits.maxBytesPerSession) + 1024)
        << "超出字节配额仍被写出 size=" << data.size();
    // 正常流可用：终止前已正常送出 MJPEG 响应头（配额内先服务、超限即断）
    EXPECT_NE(data.find("HTTP/1.1 200 OK"), std::string::npos) << "未收到 MJPEG 响应头";
    WSACleanup();
}

// RED→GREEN 判别 3：SSE/流超时终止 —— 会话存活超过 maxSessionDuration 自动断开。
// 修复前 runSse 无时长检查 → 会话无限持有（runnerDone 不置位 = RED）；修复后到期断开。
TEST(HttpFacesStreamQuota, SseDurationTerminatesSession) {
    WSADATA wsaData;
    ASSERT_EQ(WSAStartup(MAKEWORD(2, 2), &wsaData), 0);
    SOCKET serverSock = INVALID_SOCKET, clientSock = INVALID_SOCKET;
    ASSERT_TRUE(makeLoopbackSocketPair(serverSock, clientSock));
    setRecvTimeoutMs(clientSock, 100);

    std::atomic<bool> running{true};
    std::atomic<bool> runnerDone{false};
    vf_service::StreamLimits limits;
    limits.maxSessionDuration = std::chrono::milliseconds(250);  // 生产默认 30min
    vf_service::StreamSessionRunner runner(
        running, [](cv::Mat&) { return false; }, limits);

    vf_service::FramePipeline pipe;  // 默认构造（无相机/识别）：facesSeq 恒 0 → keepalive 路径
    runner.setPipe(&pipe);

    std::thread th([&]() {
        runner.run(static_cast<std::uintptr_t>(serverSock), vf_service::StreamType::Sse);
        runnerDone = true;
    });

    // 仅消费数据、轮询 runnerDone，直到会话自行终止或超时。
    // 关键：此阶段不触碰 running_ —— 只有"时长配额使 run() 自行返回"才能置位
    // runnerDone；否则（无时长检查）runnerDone 恒 false → 判别为 RED。
    std::string data;
    char buf[4096];
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline && !runnerDone.load()) {
        const int n = recv(clientSock, buf, static_cast<int>(sizeof(buf)), 0);
        if (n > 0) data.append(buf, buf + n);
    }
    // 记录"未外力干预（running_ 仍为 true）"时的终止状态
    const bool terminatedByTimeout = runnerDone.load();

    running = false;  // 兜底：确保线程可退出（未自行终止时）
    // ★ 同前：必须先关客户端 socket 再 join，否则「服务端卡在阻塞 send」时 join 自锁。
    closesocket(clientSock);
    th.join();
    closesocket(serverSock);

    // 超时终止生效（独立于全局 ConnectionQuota 的流级时长限制）
    EXPECT_TRUE(terminatedByTimeout) << "会话超时未生效：SSE 会话未自行终止";
    // 正常流可用：终止前已正常送出 SSE 响应头
    EXPECT_NE(data.find("HTTP/1.1 200 OK"), std::string::npos) << "SSE 未收到响应头";
    EXPECT_NE(data.find("text/event-stream"), std::string::npos) << "SSE 响应头缺 event-stream";
    WSACleanup();
}

// RED→GREEN 判别 4：读者停止消费 + 关掉对端时，runner 线程**必须能退出**（不得让 join 自锁）。
// 机制（见 StreamSessionRunner.cpp 的 writeRaw）：写入原语是**阻塞 `::send`**。当「单帧 JPEG 体积 >
// 客户端接收缓冲 + 服务端发送缓冲」且读者**完全不再 recv** 时，`::send` 会阻塞，`running = false`
// **不能**令其返回（循环体卡在 send 里，退出条件根本没机会被求值）。此时若把 `th.join()` 排在
// 「关掉对端」**之前**，join 在判据窗口内就不会返回 —— 这正是本用例要判别的形态。
//   ⚠️ 前提必须带上（增量核查指出，本注释原写成无前提的全称句）：**帧要足够大**才会阻塞。
//      实测本机：1080p 噪声帧 q80 编码 ≈1.32 MiB，而回环默认容量 ≈1.0 MiB ⇒ 首帧被吞下、次帧阻塞。
//   ⚠️ 也**不要**写成「没有任何动作能解塞 / 必然无界挂起」：本文件的 socket 对已由
//      makeLoopbackSocketPair 设了 `SO_SNDTIMEO = 5000`，即便无人关 socket，阻塞的 send 最迟
//      **5s 后也会自行失败**（即有界）。⇒ 准确说法是：**关掉对端能把「有界 5s」压到近 0ms**
//      （实测 0ms），而**本用例的判据是 3s** ⇒ 它判别的正是「有没有在等待之前先关掉对端」这一步。
//   ⚠️ 兜底的 `joiner.wait()` **本身不可超时**：它的有界性完全依赖上面那条 `SO_SNDTIMEO`
//      （以及本平台 `closesocket` 能唤醒阻塞 `send` 的语义）。⇒ 谁若删掉那个 setsockopt，且平台
//      语义不同（POSIX 下 `close` 不保证唤醒阻塞 send），兜底就会退回**无界挂起**。
// ★ 覆盖面（依据是一次**落盘变异**，过程与还原见本次改动对应的提交信息，不在本文件内）：
//   上方三条 stream 用例的参数（48×64 小帧 / 读者持续或短窗口消费 / 会话自终止）都**不足以**
//   制造出阻塞态 ⇒ 它们**不覆盖**本路径（该变异把 close/join 改回旧序并删掉 `SO_SNDTIMEO` 后，
//   那三条仍全绿、无 hang）。⇒ 本用例补上的是**此前无人覆盖**的那条路径。
// ★ 前置锚（见下）：先只置 `running = false` 并等一小段，确认它**没有**自行退出 —— 以此证明
//   「阻塞态确实被制造出来了」。否则本用例会因「帧太小 / 缓冲没填满」而**静默失去判别力**。
TEST(HttpFacesStreamQuota, RunnerExitsWhenReaderStopsAndPeerCloses) {
    WSADATA wsaData;
    ASSERT_EQ(WSAStartup(MAKEWORD(2, 2), &wsaData), 0);
    SOCKET serverSock = INVALID_SOCKET, clientSock = INVALID_SOCKET;
    ASSERT_TRUE(makeLoopbackSocketPair(serverSock, clientSock));
    setRecvTimeoutMs(clientSock, 50);

    // 高熵大帧（1080p 噪声、固定种子 ⇒ 内容可复现）：编码后体积须**大于**回环缓冲容量，才能在
    // 「读者不读」时把服务端卡在 send 上（实测本机：q80 编码 ≈1.32 MiB vs 默认回环容量 ≈1.0 MiB）。
    // （**不可**改用小帧或纯色帧：实测 48×64 纯色仅 **677 B**、1080p 纯色 q80 也仅 **≈32 KB**，
    //  都装得进缓冲 ⇒ 根本不会阻塞 ⇒ 本用例会**静默失去判别力**。）
    cv::Mat frame(1080, 1920, CV_8UC3);
    {
        std::uint32_t s = 0x12345678u;
        uchar* p = frame.data;
        const std::size_t n = frame.total() * frame.elemSize();
        for (std::size_t i = 0; i < n; ++i) {
            s = s * 1664525u + 1013904223u;
            p[i] = static_cast<uchar>(s >> 24);
        }
    }

    std::atomic<bool> running{true};
    std::atomic<bool> runnerExited{false};
    vf_service::StreamLimits limits;
    limits.mjpegMaxFps = 0;  // 不限速（0 ⇒ 帧间最小间隔 0），确保迅速填满发送缓冲
    vf_service::StreamSessionRunner runner(
        running, [&](cv::Mat& out) { out = frame; return true; }, limits);

    std::thread th([&]() {
        runner.run(static_cast<std::uintptr_t>(serverSock), vf_service::StreamType::Mjpeg);
        runnerExited = true;
    });

    // 故意**完全不 recv**：客户端接收缓冲 → 服务端发送缓冲依次填满 ⇒ 服务端卡在 ::send。
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));

    // ——— 前置锚：只停 running，**先不关 socket** ———
    running = false;
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    const bool blockedInSend = !runnerExited.load();

    // ——— 判别点：先关客户端 socket，再 join ———
    closesocket(clientSock);
    // join 自身不可超时 ⇒ 放进 async 里 wait_for：这样「自锁」表现为**断言失败**，
    // 而不是把整个测试进程挂死（旧写法正是如此，最终以 ctest 超时收场）。
    auto joiner = std::async(std::launch::async, [&]() { th.join(); });
    const bool exited = joiner.wait_for(std::chrono::seconds(3)) == std::future_status::ready;
    if (!exited) {
        // 兜底：连服务端 socket 一起关，强制阻塞中的 send 失败，避免留下 joinable 线程。
        closesocket(serverSock);
        joiner.wait();
        serverSock = INVALID_SOCKET;
    }
    EXPECT_TRUE(exited) << "runner 在读者停止消费 + 对端关闭后仍未退出（阻塞 ::send ⇒ join 自锁）";
    if (serverSock != INVALID_SOCKET) closesocket(serverSock);
    EXPECT_TRUE(blockedInSend)
        << "前置锚未成立：runner 在读者停读后已自行退出 ⇒ 本配置未制造出阻塞态，本用例无判别力"
           "（环境差异：发送缓冲过大而大帧仍未填满；此时应调大帧尺寸或调小 SO_SNDBUF）";
    WSACleanup();
}

// ── M3-2：帧级共享 JPEG 编码缓存（EncodedPreviewCache）──────────────────
// 背景：修复前每个 HTTP/MJPEG 消费者各自 tryGetRenderState（深拷贝）+ imencode；
// 多路预览对同一帧重复编码。修复后同一 frameSeq 共享同一只读 JPEG 快照，每帧至多编码一次。

TEST(EncodedPreviewCache, SharedJpegPerFrameSequence) {
    vf_service::EncodedPreviewCache cache;
    EXPECT_EQ(cache.encodeCount(), 0u) << "无请求时不得编码";

    cv::Mat frame(32, 32, CV_8UC3, cv::Scalar(10, 20, 30));
    std::size_t count = 0;
    auto first = cache.getOrEncode(7, frame, 80, &count);
    ASSERT_TRUE(first != nullptr);
    EXPECT_EQ(count, 1u);

    auto second = cache.getOrEncode(7, frame, 80, &count);
    auto third = cache.getOrEncode(7, frame, 80, &count);
    EXPECT_EQ(second.get(), first.get()) << "同一 frameSeq 必须共享同一只读缓冲";
    EXPECT_EQ(third.get(), first.get());
    EXPECT_EQ(count, 1u) << "同一 frameSeq 只允许编码一次";
    EXPECT_TRUE(*first == *second && *second == *third);

    auto next = cache.getOrEncode(8, frame, 80, &count);
    EXPECT_EQ(count, 2u) << "frameSeq 推进后必须重新编码";
    EXPECT_NE(next.get(), first.get());

    cv::Mat empty;
    std::size_t emptyCount = count;
    EXPECT_EQ(cache.getOrEncode(9, empty, 80, &emptyCount), nullptr);
    EXPECT_EQ(emptyCount, 2u) << "空帧不得编码";
    EXPECT_EQ(cache.encodeCount(), 2u);
}

TEST(EncodedPreviewCache, PipelineSharesJpegAndHandlerDoesNotAlterFrame) {
    vf_service::FramePipeline pipe;
    std::size_t count = 0;
    EXPECT_EQ(pipe.getPreviewJpeg(80, &count), nullptr) << "无渲染帧时不得产出/编码";
    EXPECT_EQ(count, 0u);

    cv::Mat frame(24, 32, CV_8UC3);
    for (int y = 0; y < frame.rows; ++y) {
        for (int x = 0; x < frame.cols; ++x) {
            frame.at<cv::Vec3b>(y, x) = cv::Vec3b(static_cast<uchar>(x), static_cast<uchar>(y), 77);
        }
    }
    vf_service::FaceMatch face;
    face.rect = cv::Rect(2, 3, 10, 8);
    face.personId = "p1";
    face.confidence = 0.9;
    face.accepted = true;
    pipe.setRenderStateForTest(frame, {face});

    auto j1 = pipe.getPreviewJpeg(80, &count);
    ASSERT_TRUE(j1 != nullptr);
    EXPECT_EQ(count, 1u);
    auto j2 = pipe.getPreviewJpeg(80, &count);
    EXPECT_EQ(j2.get(), j1.get());
    EXPECT_EQ(count, 1u);

    vf_service::EndpointContext ctx;
    ctx.pipe = &pipe;
    vf_service::HttpFacesServer::HttpRequest req;
    req.method = "GET";
    req.path = "/api/v1/preview.jpg";
    const auto r1 = vf_service::handlers::handlePreviewJpg(req, ctx);
    const auto r2 = vf_service::handlers::handlePreviewJpg(req, ctx);
    ASSERT_EQ(r1.status, 200) << r1.body;
    EXPECT_EQ(r1.contentType, "image/jpeg");
    EXPECT_EQ(r1.body, r2.body);
    EXPECT_EQ(count, 1u) << "HTTP 预览必须复用共享缓存，不得重复编码";

    // 判别：处理器返回的必须正是共享缓存字节；且解码后不得出现纯白人脸框
    // （旧实现会在画面上补白色 rectangle；本断言直接检测该回归，不依赖重新编码的字节确定性）。
    // ⚠️ 用同类型比较：JPEG 头字节 ≥0x80，`std::equal` 直接比 unsigned char 与有符号 char 会误判。
    ASSERT_EQ(r1.body.size(), j1->size());
    const std::string cachedBytes(j1->begin(), j1->end());
    EXPECT_EQ(cachedBytes, r1.body) << "HTTP 预览未直接复用共享 JPEG 缓冲区";
    std::vector<uchar> body(j1->begin(), j1->end());
    const cv::Mat decoded = cv::imdecode(body, cv::IMREAD_COLOR);
    ASSERT_FALSE(decoded.empty());
    int whitePixels = 0;
    for (int y = 0; y < decoded.rows; ++y) {
        for (int x = 0; x < decoded.cols; ++x) {
            const auto p = decoded.at<cv::Vec3b>(y, x);
            if (p[0] == 255 && p[1] == 255 && p[2] == 255) ++whitePixels;
        }
    }
    EXPECT_EQ(whitePixels, 0) << "预览解码后出现纯白像素（旧实现的额外白框仍在绘制？）";

    // 共享渲染帧像素不得被请求路径篡改。
    vf_service::RenderState rs;
    ASSERT_TRUE(pipe.tryGetRenderState(rs));
    ASSERT_EQ(rs.bgr.rows, frame.rows);
    ASSERT_EQ(rs.bgr.cols, frame.cols);
    for (int y = 0; y < frame.rows; ++y) {
        for (int x = 0; x < frame.cols; ++x) {
            const auto expected = frame.at<cv::Vec3b>(y, x);
            const auto actual = rs.bgr.at<cv::Vec3b>(y, x);
            ASSERT_EQ(expected[0], actual[0]) << x << "," << y;
            ASSERT_EQ(expected[1], actual[1]) << x << "," << y;
            ASSERT_EQ(expected[2], actual[2]) << x << "," << y;
        }
    }

    pipe.setRenderStateForTest(frame, {});
    auto j3 = pipe.getPreviewJpeg(80, &count);
    EXPECT_EQ(count, 2u) << "新帧必须触发重新编码";
    EXPECT_NE(j3.get(), j1.get());
}

TEST(EncodedPreviewCache, MjpegFirstFrameComesFromSharedCache) {
    WSADATA wsaData;
    ASSERT_EQ(WSAStartup(MAKEWORD(2, 2), &wsaData), 0);
    SOCKET serverSock = INVALID_SOCKET, clientSock = INVALID_SOCKET;
    ASSERT_TRUE(makeLoopbackSocketPair(serverSock, clientSock));
    setRecvTimeoutMs(clientSock, 50);

    vf_service::FramePipeline pipe;
    cv::Mat frame(48, 64, CV_8UC3, cv::Scalar(5, 10, 20));
    pipe.setRenderStateForTest(frame, {});

    std::atomic<bool> running{true};
    vf_service::StreamLimits limits;
    limits.mjpegMaxFps = 10;
    // provider 恒失败：只有缓存路径能产出 JPEG，从而证明字节来自共享缓存而非各会话独立编码。
    vf_service::StreamSessionRunner runner(
        running, [](cv::Mat&) { return false; }, limits);
    runner.setPipe(&pipe);

    std::thread th([&]() {
        runner.run(static_cast<std::uintptr_t>(serverSock), vf_service::StreamType::Mjpeg);
    });

    const std::string data = recvUntilDeadline(clientSock, std::chrono::milliseconds(1200));

    running = false;
    closesocket(clientSock);
    th.join();
    closesocket(serverSock);

    EXPECT_NE(data.find("--rk_boundary"), std::string::npos)
        << "MJPEG 未从共享缓存取到首帧（data.size=" << data.size() << "）";
    EXPECT_NE(data.find("Content-Type: image/jpeg"), std::string::npos);
    std::size_t count = 0;
    (void)pipe.getPreviewJpeg(80, &count);
    EXPECT_EQ(count, 1u) << "同一帧的 MJPEG 首帧不得引入额外编码";
    WSACleanup();
}

namespace {

RawHttpResult rawHttpGetBounded(int port, const std::string& request) {
    RawHttpResult out;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return out;
    setRecvTimeoutMs(s, 1000);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<u_short>(port));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
        closesocket(s);
        return out;
    }
    out.connected = true;
    (void)send(s, request.data(), static_cast<int>(request.size()), 0);
    char buf[4096];
    int n;
    std::size_t expectedTotal = std::string::npos;
    while ((n = recv(s, buf, static_cast<int>(sizeof(buf)), 0)) > 0) {
        out.response.append(buf, buf + n);
        const auto hdrEnd = out.response.find("\r\n\r\n");
        if (hdrEnd != std::string::npos) {
            const auto sp = out.response.find(' ');
            const int status = (sp != std::string::npos)
                ? std::atoi(out.response.c_str() + static_cast<long>(sp) + 1)
                : 0;
            const std::string headers = out.response.substr(0, hdrEnd);
            // 若流式端点未拦截并输出 200 MJPEG 流，立即中止读取避免挂起。
            if (status == 200 && headers.find("multipart/x-mixed-replace") != std::string::npos) break;
            if (expectedTotal == std::string::npos) {
                const auto cl = headers.find("Content-Length:");
                if (cl != std::string::npos) {
                    const auto len = std::strtoull(headers.c_str() + cl + 15, nullptr, 10);
                    expectedTotal = hdrEnd + 4 + static_cast<std::size_t>(len);
                }
            }
            if (expectedTotal != std::string::npos && out.response.size() >= expectedTotal) break;
        }
    }
    closesocket(s);
    const auto sp = out.response.find(' ');
    if (sp != std::string::npos) {
        out.status = std::atoi(out.response.c_str() + static_cast<long>(sp) + 1);
    }
    return out;
}

void expectHeadless503Envelope(const RawHttpResult& res, const char* endpoint) {
    ASSERT_TRUE(res.connected) << endpoint;
    EXPECT_EQ(res.status, 503) << endpoint << " response=" << res.response;
    EXPECT_NE(res.response.find("application/json"), std::string::npos) << endpoint << " response=" << res.response;
    EXPECT_EQ(res.response.find("HTTP/1.1 200"), std::string::npos) << endpoint << " response=" << res.response;
    EXPECT_EQ(res.response.find("multipart/x-mixed-replace"), std::string::npos) << endpoint;
    EXPECT_EQ(res.response.find("--rk_boundary"), std::string::npos) << endpoint;
    EXPECT_EQ(res.response.find("\"frame_unavailable\""), std::string::npos) << endpoint;

    const auto hdrEnd = res.response.find("\r\n\r\n");
    ASSERT_NE(hdrEnd, std::string::npos) << endpoint << " response=" << res.response;
    const std::string body = res.response.substr(hdrEnd + 4);
    vf_service::JsonValue doc;
    std::string perr;
    ASSERT_TRUE(vf_service::parseJson(body, doc, perr)) << endpoint << " parseErr=" << perr << " body=" << body;
    const auto* ok = doc.find("ok");
    ASSERT_NE(ok, nullptr) << body;
    EXPECT_TRUE(ok->isBool() && !ok->b) << body;
    const auto* err = doc.find("error");
    ASSERT_NE(err, nullptr) << body;
    const auto* code = err->find("code");
    ASSERT_NE(code, nullptr) << body;
    EXPECT_EQ(code->s, "headless_no_preview") << body;
}

}  // namespace

// M4-10：--headless 模式下预览端点（preview.jpg / preview.mjpeg）在流式头之前返回 503 headless_no_preview，
// 不触发 JPEG 编码或 provider_ 回退；/api/v1/faces 与 /api/v1/health 仍返回 200。
TEST(HttpFacesHeadless, HeadlessPreviewEndpointsReturn503) {
    AuthEnvGuard primary(L"VF_SERVICE_HTTP_AUTH_TOKEN", nullptr);
    AuthEnvGuard legacy(L"RK_WCFR_HTTP_AUTH_TOKEN", nullptr);

    WSADATA wsaData;
    ASSERT_EQ(WSAStartup(MAKEWORD(2, 2), &wsaData), 0);

    vf_service::FramePipeline pipe;
    pipe.setHeadlessMode(true);
    cv::Mat frame(32, 32, CV_8UC3, cv::Scalar(12, 34, 56));
    vf_service::FaceMatch face;
    face.rect = cv::Rect(4, 4, 12, 12);
    face.personId = "headless_user";
    face.confidence = 0.88;
    face.accepted = true;
    // 注入真实渲染帧：若无 headless 门控，/api/v1/preview.jpg 会返回 200 而非 503。
    pipe.setRenderStateForTest(frame, {face});

    const int port = findFreePort();
    ASSERT_NE(port, 0);
    vf_service::HttpFacesServer server;
    ASSERT_TRUE(server.start(&pipe, nullptr, port, nullptr));

    const auto jpgRes = rawHttpGetBounded(port, "GET /api/v1/preview.jpg HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
    expectHeadless503Envelope(jpgRes, "/api/v1/preview.jpg");

    const auto mjpegRes = rawHttpGetBounded(port, "GET /api/v1/preview.mjpeg HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
    expectHeadless503Envelope(mjpegRes, "/api/v1/preview.mjpeg");

    const auto facesRes = rawHttpGetBounded(port, "GET /api/v1/faces HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
    ASSERT_TRUE(facesRes.connected);
    EXPECT_EQ(facesRes.status, 200) << facesRes.response;
    EXPECT_NE(facesRes.response.find("\"faces\""), std::string::npos) << facesRes.response;

    const auto healthRes = rawHttpGetBounded(port, "GET /api/v1/health HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
    ASSERT_TRUE(healthRes.connected);
    EXPECT_EQ(healthRes.status, 200) << healthRes.response;

    std::size_t encodeCount = 999;
    EXPECT_EQ(pipe.getPreviewJpeg(80, &encodeCount), nullptr);
    EXPECT_EQ(encodeCount, 0u);
    EXPECT_FALSE(pipe.hasActivePreviewConsumer(500));

    server.stop();

    // 直接验证 StreamSessionRunner::runMjpeg 不进入 provider_ 逐会话 imencode 回退。
    SOCKET serverSock = INVALID_SOCKET, clientSock = INVALID_SOCKET;
    ASSERT_TRUE(makeLoopbackSocketPair(serverSock, clientSock));
    setRecvTimeoutMs(clientSock, 1000);
    std::atomic<bool> running{true};
    std::atomic<int> providerCalls{0};
    vf_service::StreamSessionRunner runner(
        running,
        [&](cv::Mat& out) {
            providerCalls.fetch_add(1);
            out = frame;
            return true;
        });
    runner.setPipe(&pipe);

    std::thread th([&]() {
        runner.run(static_cast<std::uintptr_t>(serverSock), vf_service::StreamType::Mjpeg);
    });
    std::string raw;
    char buf[4096];
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
        const int n = recv(clientSock, buf, static_cast<int>(sizeof(buf)), 0);
        if (n > 0) {
            raw.append(buf, buf + n);
            if (raw.find("HTTP/1.1 200") != std::string::npos) break;
            if (raw.find("headless_no_preview") != std::string::npos) break;
        } else {
            break;
        }
    }
    running = false;
    closesocket(clientSock);
    th.join();
    closesocket(serverSock);

    RawHttpResult runnerRes;
    runnerRes.connected = true;
    runnerRes.response = raw;
    const auto sp = raw.find(' ');
    if (sp != std::string::npos) runnerRes.status = std::atoi(raw.c_str() + static_cast<long>(sp) + 1);
    expectHeadless503Envelope(runnerRes, "StreamSessionRunner::runMjpeg");
    EXPECT_EQ(providerCalls.load(), 0) << "headless 模式下不得进入 provider_ 回退编码";

    WSACleanup();
}

// ── S-SEC-B09-007：静态文件 TOCTOU（校验与打开两步非原子）────────────────
// 背景：isSafeRelativePath 先对「路径字符串」做 weakly_canonical + 祖先校验（确认在
// webroot 内），随后旧 readFileBinary 按路径字符串独立 open —— 校验与打开是两次
// 独立系统调用。攻击者可在校验后、open 前把路径替换为指向 webroot 外的 symlink
// （symlink-swap TOCTOU）→ 越界打开。修复为固定 webroot 句柄，并从该句柄逐层
// 相对打开路径分量；每层都打开重解析点本身并拒绝，不再依赖可变路径字符串校验。

namespace {

struct ToctouFixture {
    std::filesystem::path base;
    std::filesystem::path webroot;
    std::filesystem::path outside;
    std::filesystem::path secret;
};

// 构造临时 webroot（含 sub/）与 webroot 外的 secret 文件（含唯一标记串）。
bool makeToctouFixture(ToctouFixture& f) {
    f.base = std::filesystem::temp_directory_path() / L"rk_toctou_s_sec_b09_007";
    std::error_code ec;
    std::filesystem::remove_all(f.base, ec);
    ec.clear();
    f.webroot = f.base / L"webroot";
    f.outside = f.base / L"outside";
    std::filesystem::create_directories(f.webroot / L"sub", ec);
    std::filesystem::create_directories(f.outside, ec);
    if (ec) return false;
    f.secret = f.outside / L"secret.txt";
    {
        std::ofstream ofs(f.secret);
        ofs << "TOCTOU_SECRET_MARKER";
    }
    return true;
}

// Win10 1703+ 且开启开发者模式（或管理员）时，非特权进程可创建 symlink，但必须带
// SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE；旧 SDK 缺失该宏时回退为常量 0x2。
#ifndef SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
#define SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE 0x2
#endif

// 在 link 处创建指向 target 的 file symlink；受限环境（无开发者模式/非管理员）则失败。
bool tryCreateFileSymlink(const std::filesystem::path& link,
                          const std::filesystem::path& target,
                          DWORD& lastError) {
    std::error_code ec;
    std::filesystem::remove(link, ec);
    SetLastError(ERROR_SUCCESS);
    if (CreateSymbolicLinkW(link.c_str(), target.c_str(),
                            SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE) != 0) {
        lastError = ERROR_SUCCESS;
        return true;
    }
    lastError = GetLastError();
    return false;
}

bool tryCreateDirectorySymlink(const std::filesystem::path& link,
                               const std::filesystem::path& target,
                               DWORD& lastError) {
    std::error_code ec;
    std::filesystem::remove(link, ec);
    SetLastError(ERROR_SUCCESS);
    if (CreateSymbolicLinkW(link.c_str(), target.c_str(),
                            SYMBOLIC_LINK_FLAG_DIRECTORY |
                                SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE) != 0) {
        lastError = ERROR_SUCCESS;
        return true;
    }
    lastError = GetLastError();
    return false;
}

}  // namespace

// 服务启动阶段也不得跟随 webroot 自身或其祖先中的 reparse point。
TEST(StaticFileToctou, StaticFileRootRejectsReparsePointInConfiguredRoot) {
    ToctouFixture f;
    ASSERT_TRUE(makeToctouFixture(f));
    const std::filesystem::path rootLink = f.base / L"webroot-link";
    DWORD symlinkError = ERROR_SUCCESS;
    if (!tryCreateDirectorySymlink(rootLink, f.webroot, symlinkError)) {
        GTEST_SKIP() << "无法创建目录 symlink（GetLastError=" << symlinkError << "，需开发者模式或管理员权限）";
    }

    vf_service::StaticFileRoot root;
    EXPECT_FALSE(root.open(rootLink));
}

TEST(StaticFileToctou, StaticFileRootRejectsReparsePointInRootAncestors) {
    ToctouFixture f;
    ASSERT_TRUE(makeToctouFixture(f));
    const std::filesystem::path parentLink = f.base / L"parent-link";
    DWORD symlinkError = ERROR_SUCCESS;
    if (!tryCreateDirectorySymlink(parentLink, f.base, symlinkError)) {
        GTEST_SKIP() << "无法创建目录 symlink（GetLastError=" << symlinkError << "，需开发者模式或管理员权限）";
    }

    vf_service::StaticFileRoot root;
    EXPECT_FALSE(root.open(parentLink / L"webroot"));
}

// RED 证据（正对照，修复前后恒通过）：确定性复现 TOCTOU 窗口 ——
// 先对「尚不存在的路径」做 isSafeRelativePath（resolveWithExistingAncestor 词法补全，
// 校验通过并返回 webroot 内路径），再在 open 前把该路径替换为指向 webroot 外的
// symlink，随后按当前旧读取方式（std::ifstream 按路径字符串 open）读到越界内容。
// 证明「校验字符串 + 独立 open」两步非原子：校验通过 ≠ open 安全。
TEST(StaticFileToctou, ValidatedPathSwappedOutsideIsReadableByRawOpen) {
    ToctouFixture f;
    ASSERT_TRUE(makeToctouFixture(f));

    // 1) 校验阶段：link 尚不存在 → isSafeRelativePath 对词法路径放行。
    std::filesystem::path resolved;
    ASSERT_TRUE(vf_service::isSafeRelativePath(f.webroot, "/sub/link.txt", resolved));

    // 2) open 前 swap：在已校验路径处创建指向 webroot 外的 symlink。
    DWORD symlinkError = ERROR_SUCCESS;
    if (!tryCreateFileSymlink(resolved, f.secret, symlinkError)) {
        GTEST_SKIP() << "无法创建 symlink（GetLastError=" << symlinkError << "，需开发者模式或管理员权限）";
    }

    // 3) 旧读取方式（按路径字符串 open）：跟随 symlink 读到越界内容。
    std::ostringstream oss;
    {
        std::ifstream ifs(resolved, std::ios::binary);
        oss << ifs.rdbuf();
    }
    EXPECT_NE(oss.str().find("TOCTOU_SECRET_MARKER"), std::string::npos)
        << "校验后、open 前被替换为越界 symlink 的路径仍可被原样打开（TOCTOU 窗口）";
}

// 即使受限环境无法创建 symlink，也验证读取函数拒绝绝对路径直接越界。
// naive 版本忽略 docRoot，会在此处读出 secret。
TEST(StaticFileToctou, ReadFileWithinRootRejectsDirectOutsidePath) {
    ToctouFixture f;
    ASSERT_TRUE(makeToctouFixture(f));
    vf_service::StaticFileRoot root;
    ASSERT_TRUE(root.open(f.webroot));

    std::string out;
    EXPECT_FALSE(vf_service::readFileWithinRoot(root, f.secret, out));
    EXPECT_EQ(out.find("TOCTOU_SECRET_MARKER"), std::string::npos);
}

// 根目录在路径校验后被整体换成外部目录时，读取仍必须绑定到原 webroot，不能重开新根。
// 根目录在校验后重绑定为新目录时，读取必须仍绑定到原根对象；此用例不依赖 symlink 权限。
TEST(StaticFileToctou, ReadFileWithinRootRejectsRootSwapToOutside) {
    ToctouFixture f;
    ASSERT_TRUE(makeToctouFixture(f));
    vf_service::StaticFileRoot root;
    ASSERT_TRUE(root.open(f.webroot));

    std::filesystem::path resolved;
    ASSERT_TRUE(root.resolve("/secret.txt", resolved));

    std::error_code ec;
    const std::filesystem::path originalRoot = f.base / L"webroot-original";
    std::filesystem::rename(f.webroot, originalRoot, ec);
    if (ec) {
#ifdef _WIN32
        // Win32 ERROR_SHARING_VIOLATION=32；其他错误不能被当作固定根保护成功。
        EXPECT_EQ(ec, std::error_code(32, std::system_category()))
            << "webroot 重命名失败原因异常: " << ec.message();
#else
        ADD_FAILURE() << "非 Windows 根目录重命名失败: " << ec.message();
#endif
        return;
    }

    std::filesystem::create_directories(f.webroot, ec);
    ASSERT_FALSE(ec) << "无法创建替换后的 webroot: " << ec.message();
    {
        std::ofstream ofs(f.webroot / L"secret.txt");
        ofs << "TOCTOU_SECRET_MARKER";
    }

    std::string out;
    EXPECT_FALSE(vf_service::readFileWithinRoot(root, resolved, out));
    EXPECT_EQ(out.find("TOCTOU_SECRET_MARKER"), std::string::npos);
}

// RED→GREEN 主判别：逐层句柄打开必须拒绝「webroot 内 symlink → webroot 外」。
// 修复前（naive 直接 open）：返回 true 且读到越界内容（本用例失败 = RED）；
// 修复后（FILE_OPEN_REPARSE_POINT 打开链接本身并拒绝）：返回 false、不输出越界内容（GREEN）。
TEST(StaticFileToctou, ReadFileWithinRootRejectsOutsideSymlink) {
    ToctouFixture f;
    ASSERT_TRUE(makeToctouFixture(f));
    vf_service::StaticFileRoot root;
    ASSERT_TRUE(root.open(f.webroot));
    const std::filesystem::path link = f.webroot / L"sub" / L"link.txt";
    DWORD symlinkError = ERROR_SUCCESS;
    if (!tryCreateFileSymlink(link, f.secret, symlinkError)) {
        GTEST_SKIP() << "无法创建 symlink（GetLastError=" << symlinkError << "，需开发者模式或管理员权限）";
    }
    std::string out;
    const bool ok = vf_service::readFileWithinRoot(root, std::filesystem::path(L"sub") / L"link.txt", out);
    EXPECT_FALSE(ok) << "指向 webroot 外的 symlink 必须在逐层句柄打开时被拒绝";
    EXPECT_EQ(out.find("TOCTOU_SECRET_MARKER"), std::string::npos) << "越界内容不得被读出";
}

// 中间目录也不能是 junction/symlink；否则仅保护叶文件仍可绕到 webroot 外。
TEST(StaticFileToctou, ReadFileWithinRootRejectsOutsideDirectorySymlink) {
    ToctouFixture f;
    ASSERT_TRUE(makeToctouFixture(f));
    vf_service::StaticFileRoot root;
    ASSERT_TRUE(root.open(f.webroot));
    const std::filesystem::path link = f.webroot / L"sub" / L"linked-outside";
    DWORD symlinkError = ERROR_SUCCESS;
    if (!tryCreateDirectorySymlink(link, f.outside, symlinkError)) {
        GTEST_SKIP() << "无法创建目录 symlink（GetLastError=" << symlinkError << "，需开发者模式或管理员权限）";
    }

    std::string out;
    const bool ok = vf_service::readFileWithinRoot(
        root, std::filesystem::path(L"sub") / L"linked-outside" / L"secret.txt", out);
    EXPECT_FALSE(ok) << "中间目录重解析点必须被拒绝";
    EXPECT_EQ(out.find("TOCTOU_SECRET_MARKER"), std::string::npos) << "越界内容不得被读出";
}

// 正常静态文件不受影响：webroot 内普通文件照常读取（行为回归）。
TEST(StaticFileToctou, ReadFileWithinRootAllowsInsideFiles) {
    ToctouFixture f;
    ASSERT_TRUE(makeToctouFixture(f));
    vf_service::StaticFileRoot root;
    ASSERT_TRUE(root.open(f.webroot));
    const std::filesystem::path inside = f.webroot / L"sub" / L"app.js";
    {
        std::ofstream ofs(inside);
        ofs << "window.hello=1;";
    }
    std::string out;
    ASSERT_TRUE(vf_service::readFileWithinRoot(root, std::filesystem::path(L"sub") / L"app.js", out));
    EXPECT_NE(out.find("window.hello"), std::string::npos) << "webroot 内正常文件读取失败";
}

// 为消除最终路径字符串校验的祖先重绑定竞态，静态资源路径中的所有重解析点均拒绝。
TEST(StaticFileToctou, ReadFileWithinRootRejectsInsideSymlink) {
    ToctouFixture f;
    ASSERT_TRUE(makeToctouFixture(f));
    vf_service::StaticFileRoot root;
    ASSERT_TRUE(root.open(f.webroot));
    const std::filesystem::path real = f.webroot / L"real.js";
    {
        std::ofstream ofs(real);
        ofs << "window.inside=1;";
    }
    const std::filesystem::path link = f.webroot / L"alias.js";
    DWORD symlinkError = ERROR_SUCCESS;
    if (!tryCreateFileSymlink(link, real, symlinkError)) {
        GTEST_SKIP() << "无法创建 symlink（GetLastError=" << symlinkError << "，需开发者模式或管理员权限）";
    }
    std::string out;
    EXPECT_FALSE(vf_service::readFileWithinRoot(root, std::filesystem::path(L"alias.js"), out));
    EXPECT_EQ(out.find("window.inside"), std::string::npos) << "重解析点不得被读取";
}

// 不存在文件 → false（与旧 readFileBinary 行为一致）。
TEST(StaticFileToctou, ReadFileWithinRootMissingFileReturnsFalse) {
    ToctouFixture f;
    ASSERT_TRUE(makeToctouFixture(f));
    vf_service::StaticFileRoot root;
    ASSERT_TRUE(root.open(f.webroot));
    std::string out;
    EXPECT_FALSE(vf_service::readFileWithinRoot(root, std::filesystem::path(L"no-such.txt"), out));
}

// ── FACE-ARCWIN-003：运行时**装配**状态的可观测性（health / reload）────────────────
// 背景：装配失败信号此前被三层各吞一口（RuntimeBootstrap 降为 warning → FramePipeline::initialize
// 只写 render_.status 且恒 return true → main 不检查返回值）；对外可见的只剩「模型快照的
// status=failed」（Web 设置页的「模型状态」区读的是它，模型列表端点也只暴露 status/计数，不暴露
// warning），而 **warning 文本本身无任何读取通道**。
// ⚠️ 现状（Task 4a-2 后）：全仓 tryGetRenderState 共 2 处调用点（JsonEndpointHandlers 的
//    handlePreviewJpg、StreamSession 的帧提供器），均只取帧、不读 status；旧 Win32 UI 与
//    AbcTestRunner 已下线，其 WM_TIMER 读取点不复存在。因此 status 写而不读；本组用例新增的
//    发布面是 HTTP / Web 通道（health 的 status/reasonCode/warning/degradedSince/availableFeatures
//    与 reload 的 ok/warning），与 RenderState::status 并列、不替代。
// 本组用例还**钉住红线**：degraded 不得映射为任何非 2xx。
// 本组用例直调 handler（不经真实 socket），故判别与网络环境无关。

namespace {

// 构造一个「装配失败」的 FramePipeline：cascadePath 指向**必然不存在**的文件，并显式选 LBPH 分支
// （`model.recognition != "arcface"`）。该分支的失败路径已核实：FaceRecognizer::initialize →
// detector_.loadCascade(不存在的路径) 返回 false ⇒ recognizerOk=false ⇒ BootstrapResult::ok=false。
// 选 LBPH 而非 ArcFace 是为了不引入「节点名/识别模型文件」等额外前置条件，令失败判定确定。
// 用 reloadRuntime 而非 initialize 注入：reloadRuntime 不建线程、不开相机、不写日志文件，
// 且同样会建立 runtime_ 快照（⟺ runtimeReady() 为真），语义等价而副作用面最小。
bool makeDegradedPipeline(vf_service::FramePipeline& pipe, std::filesystem::path& cascadePathOut) {
    const auto base = std::filesystem::temp_directory_path() / L"rk3288_opencv_win_runtime_status_tests";
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(base, ec);
    if (ec) return false;
    const auto cascade = base / L"no-such-cascade.xml";
    if (std::filesystem::exists(cascade)) return false;  // 前置：该路径必须不存在，否则判据失效

    vf_service::AppConfig cfg;
    cfg.model.recognition = "lbph";  // 固定走已验证失败路径的分支（见上方注释）
    cfg.recognition.cascadePath = cascade;
    cfg.dnn.enable = false;          // DNN 与判据无关，关掉以免引入额外告警文本；这**同时**是本用例
                                     // availableFeatures 为空的原因（见 ① 的前置断言注释），勿误读成
                                     // 「识别器失败 ⇒ availableFeatures 必空」
    pipe.reloadRuntime(cfg);
    cascadePathOut = cascade;
    return true;
}

vf_service::HttpFacesServer::HttpRequest makeGetHealthReq() {
    vf_service::HttpFacesServer::HttpRequest req;
    req.method = "GET";
    req.path = "/api/v1/health";
    req.httpVersion = "HTTP/1.1";
    return req;
}

}  // namespace

// ① 降级态发布：装配失败时 health 必须报 status:"degraded" + reasonCode + warning + degradedSince。
// 判别力：把新增字段块删掉（回到修复前）⇒ 本用例红。
TEST(HttpFacesRuntimeStatus, HealthReportsDegradedWithReasonCode) {
    vf_service::FramePipeline pipe;
    std::filesystem::path cascade;
    ASSERT_TRUE(makeDegradedPipeline(pipe, cascade));
    const auto deg = pipe.degraded();
    ASSERT_TRUE(deg.active) << "前置：cascade 指向不存在的文件，识别器装配必须失败";
    ASSERT_EQ(deg.reasonCode, "runtime_init_failed");
    ASSERT_EQ(deg.availableFeatures.size(), static_cast<std::size_t>(0))
        << "前置：本用例的 cfg.dnn.enable=false ⇒ dnn_face_detector 快照非 loaded，cascade 快照因装配"
           "失败亦非 loaded ⇒ availableFeatures 为空";
    // ⚠️ 如实口径（本次订正）：availableFeatures 取自 `activeModels_` 里 `status=="loaded"` 的 id
    //   （FramePipeline::updateDegradedState），**不是**「识别器失败的必然推论」。生产降级启动时
    //   `cfg.dnn.enable` 默认为 **true** ⇒ 完全可能是 ["dnn_face_detector"]。本用例之所以为空，
    //   是 makeDegradedPipeline 显式把 dnn.enable 关掉所致 ⇒ 勿把「识别器失败 ⇒ availableFeatures
    //   必空」当作一般规律（这正是旧注释的失真处）。

    vf_service::EndpointContext ctx;
    ctx.pipe = &pipe;
    ctx.settings = nullptr;  // 配置侧状态未知；用于验证两字段并存而非互相覆盖
    ctx.port = 8080;
    const auto resp = vf_service::handlers::handleGetHealth(makeGetHealthReq(), ctx);
    // 红线：degraded **不得**改变 HTTP 语义（仍是 200，仍匿名可读）。
    ASSERT_EQ(resp.status, 200) << resp.body;
    EXPECT_NE(resp.body.find("\"status\":\"degraded\""), std::string::npos) << resp.body;
    EXPECT_NE(resp.body.find("\"reasonCode\":\"runtime_init_failed\""), std::string::npos) << resp.body;
    EXPECT_NE(resp.body.find("\"warning\":"), std::string::npos) << resp.body;
    EXPECT_NE(resp.body.find("\"degradedSince\":"), std::string::npos) << resp.body;
    EXPECT_NE(resp.body.find("\"availableFeatures\":[]"), std::string::npos) << resp.body;
}

// ② 两个量并存：configStatus（**配置装载**）与 status（**运行时装配**）是不同量，不得合并/互相覆盖。
// 本用例构造「配置完全合法（configStatus=ok）+ 运行时装配失败（status=degraded）」这一组合
// —— 这正是只看 configStatus 会静默漏报的场景。判别力：把 status 实现成 configStatus 的副本
// （或反之覆盖）⇒ 两者不可能同时取到 ok 与 degraded ⇒ 本用例红。
TEST(HttpFacesRuntimeStatus, HealthKeepsConfigStatusAlongsideRuntimeStatus) {
    vf_service::FramePipeline pipe;
    std::filesystem::path cascade;
    ASSERT_TRUE(makeDegradedPipeline(pipe, cascade));
    auto store = makeAuthConfigStore(L"health_runtime_status_coexist");

    vf_service::EndpointContext ctx;
    ctx.pipe = &pipe;
    ctx.settings = store.get();
    ctx.port = 8080;
    const auto resp = vf_service::handlers::handleGetHealth(makeGetHealthReq(), ctx);
    ASSERT_EQ(resp.status, 200) << resp.body;
    EXPECT_NE(resp.body.find("\"configStatus\":\"ok\""), std::string::npos) << resp.body;
    EXPECT_NE(resp.body.find("\"status\":\"degraded\""), std::string::npos) << resp.body;
}

// ③ 未装配（starting）既不是降级也不是正常：未装配的 pipe 与未挂载的 pipe 都必须回落 starting，
// 且按需字段不得出现（避免把「未知」当「降级」）。同时覆盖 ctx.pipe==nullptr 的判空兜底
// （空指针解引用会砸掉整个服务）。
TEST(HttpFacesRuntimeStatus, HealthReportsStartingWhenNotAssembled) {
    vf_service::FramePipeline pipe;  // 从未 initialize / reloadRuntime
    ASSERT_FALSE(pipe.runtimeReady());

    vf_service::EndpointContext ctx;
    ctx.pipe = &pipe;
    ctx.settings = nullptr;
    ctx.port = 8080;
    const auto resp = vf_service::handlers::handleGetHealth(makeGetHealthReq(), ctx);
    ASSERT_EQ(resp.status, 200) << resp.body;
    EXPECT_NE(resp.body.find("\"status\":\"starting\""), std::string::npos) << resp.body;
    // 恒出现字段仍在（未装配 ≠ 缺字段）。
    EXPECT_NE(resp.body.find("\"availableFeatures\":[]"), std::string::npos) << resp.body;
    EXPECT_EQ(resp.body.find("\"reasonCode\""), std::string::npos) << resp.body;
    EXPECT_EQ(resp.body.find("\"degradedSince\""), std::string::npos) << resp.body;

    // pipeline 未挂载（测试 / 降级挂载路径）：同样 starting，且不得崩。
    vf_service::EndpointContext nullCtx;
    nullCtx.pipe = nullptr;
    nullCtx.port = 0;
    const auto nullResp = vf_service::handlers::handleGetHealth(makeGetHealthReq(), nullCtx);
    EXPECT_EQ(nullResp.status, 200) << nullResp.body;
    EXPECT_NE(nullResp.body.find("\"status\":\"starting\""), std::string::npos) << nullResp.body;
}

// ④ 重载响应回归钉住：**新增** ok/warning 两键，而 status 仍恒为 "reloaded"。
// status 的恒值属既有对外契约（既有消费者按字面值判断），把它改成受成败影响是破坏性变更，
// 本用例即为该变更的防线：把 status 改成 "ok"/"failed" 之类 ⇒ 本用例红。
TEST(HttpFacesRuntimeStatus, FailedReloadReportsFailureWhileOldRuntimeStaysHealthy) {
    auto store = makeAuthConfigStore(L"reload_keeps_healthy_runtime");
    auto cfg = store->current();
    cfg.model.recognition = "lbph";
    cfg.recognition.cascadePath = std::filesystem::path(RK_TEST_SOURCE_ROOT) /
        "app/src/main/assets/lbpcascade_frontalface.xml";
    cfg.recognition.databasePath = std::filesystem::temp_directory_path() / "reload_old_runtime_fixture.yml";
    cfg.dnn.enable = false;
    vf_service::FramePipeline pipe;
    ASSERT_TRUE(pipe.initialize(cfg));
    ASSERT_FALSE(pipe.degraded().active);
    const auto updated = store->updateFromJsonBody(
        "{\"recognition\":{\"cascadePath\":\"missing/reload_fixture.xml\"},\"dnn\":{\"enable\":false}}");
    ASSERT_TRUE(updated.ok);
    vf_service::EndpointContext ctx;
    ctx.pipe = &pipe;
    ctx.settings = store.get();
    vf_service::HttpFacesServer::HttpRequest request;
    request.method = "POST";
    request.path = "/api/v1/models/reload";
    request.body = "{\"id\":\"cascade_frontalface\"}";
    const auto response = vf_service::handlers::handleReloadModel(request, ctx);
    ASSERT_EQ(response.status, 200);
    vf_service::JsonValue envelope;
    std::string error;
    ASSERT_TRUE(vf_service::parseJson(response.body, envelope, error));
    const auto* data = envelope.find("data");
    ASSERT_NE(data, nullptr);
    const auto* ok = data->find("ok");
    ASSERT_NE(ok, nullptr);
    EXPECT_TRUE(ok->isBool());
    EXPECT_FALSE(ok->b);
    EXPECT_NE(data->find("warning"), nullptr);
    EXPECT_FALSE(pipe.degraded().active);
}

TEST(HttpFacesRuntimeStatus, FacesWithoutFrameUsesFrameUnavailable) {
    vf_service::FramePipeline pipe;
    vf_service::EndpointContext ctx;
    ctx.pipe = &pipe;
    vf_service::HttpFacesServer::HttpRequest request;
    request.method = "GET";
    request.path = "/api/faces";
    const auto response = vf_service::handlers::handleGetFaces(request, ctx);
    EXPECT_EQ(response.status, 503);
    EXPECT_NE(response.body.find("\"frame_unavailable\""), std::string::npos);
    ctx.pipe = nullptr;
    const auto absent = vf_service::handlers::handleGetFaces(request, ctx);
    EXPECT_NE(absent.body.find("\"pipeline_unavailable\""), std::string::npos);
}

TEST(HttpFacesRuntimeStatus, ReloadResponseKeepsReloadedStatusAndAddsOutcome) {
    vf_service::FramePipeline pipe;
    std::filesystem::path cascade;
    ASSERT_TRUE(makeDegradedPipeline(pipe, cascade));
    auto store = makeAuthConfigStore(L"reload_response_shape");

    vf_service::HttpFacesServer::HttpRequest req;
    req.method = "POST";
    req.path = "/api/v1/models/reload";
    req.httpVersion = "HTTP/1.1";
    // 该 id 由 RuntimeBootstrap 恒写入 activeModels_ ⇒ 恒通过 reload 端点的存在性门槛。
    req.body = "{\"id\":\"cascade_frontalface\"}";

    vf_service::EndpointContext ctx;
    ctx.pipe = &pipe;
    ctx.settings = store.get();  // reload 端点要求 settings 非空（否则 503）
    ctx.port = 8080;
    const auto resp = vf_service::handlers::handleReloadModel(req, ctx);
    ASSERT_EQ(resp.status, 200) << resp.body;

    // status 取值域不得被改动；generation 仍随响应返回。
    EXPECT_NE(resp.body.find("\"status\":\"reloaded\""), std::string::npos) << resp.body;
    EXPECT_NE(resp.body.find("\"generation\":"), std::string::npos) << resp.body;

    // 新增键 ok（位于 `data` 内，与 Envelope 根部恒为 true 的 ok **语义不同**）须**恒出现**，且其值
    // 必须与**重载后** pipe 的真实降级态一致。
    //
    // ⚠️ 如实口径（本次订正）：原注释称「ok 恒出现…断言…又不依赖环境」，两句都**失实**：
    //   (a) `ok` 的**存在性从未被断言**：原断言只比较取值，一个完全不输出该键的实现也能通过
    //       （彼时 bodySaysNotOk 恒 false，只要重载后未降级即恒真）。
    //   (b) 原断言在本机**退化为恒真**：reloadRuntime 用的是 settings 存储里的配置，其 cascadePath
    //       默认是 `resolvePathFromExeDir("assets/lbpcascade_frontalface.xml")`（= **测试可执行文件所在
    //       目录**下的 assets/，而 win_local_service 的 POST_BUILD 会把该 XML 拷到构建输出目录）⇒
    //       本机该文件**存在**，重载后恒 `degAfter.active==false`，恒走「未降级」那一侧；CI 只构建
    //       `win_unit_tests` 等测试 target、**不**构建 win_local_service ⇒ 该 assets 不存在，走另一侧。
    //       即同一用例在两环境下命中的分支**不同**，判别力也不同。
    //   故下方补一条**存在性断言**（解析响应体、要求顶层 `data.ok` 存在且为布尔）——它与降级与否
    //   无关，是两环境下都成立的那一半；取值一致性一条保留（它只在降级环境下具备判别力）。
    vf_service::JsonValue reloadDoc;
    std::string reloadParseErr;
    ASSERT_TRUE(vf_service::parseJson(resp.body, reloadDoc, reloadParseErr))
        << "reload 响应体不是良构 JSON: " << reloadParseErr << " body=" << resp.body;
    ASSERT_TRUE(reloadDoc.isObject()) << resp.body;
    const vf_service::JsonValue* reloadData = reloadDoc.find("data");
    ASSERT_NE(reloadData, nullptr) << "reload 响应缺 data 层（Envelope 形状被改？）: " << resp.body;
    ASSERT_TRUE(reloadData->isObject()) << resp.body;
    const vf_service::JsonValue* dataOk = reloadData->find("ok");
    ASSERT_NE(dataOk, nullptr)
        << "reload 的 data 必须**恒含** ok 键（与是否降级无关）: " << resp.body;
    ASSERT_TRUE(dataOk->isBool()) << resp.body;

    const auto degAfter = pipe.degraded();
    EXPECT_EQ(!dataOk->b, degAfter.active) << resp.body;
    EXPECT_EQ(resp.body.find("\"warning\"") != std::string::npos,
              degAfter.active && !degAfter.warning.empty())
        << resp.body;
}

// ── Task W2-3（W-04）：/api/v1/service/* 服务管理端点 ─────────────────────
// 三个必填用例：
//  1) L0/L1 访问 4 个管理端点一律 403 forbidden（Admin 作用域门槛）；
//  2) 客户端为空或守护端口不可达时一律 503 service_guard_unavailable，且耗时受控；
//  3) Windows 下经 ServiceGuardClient 转调回环桩，携带 X-VF-Guard-Token 与正确 Host，
//     并把守护 JSON 的 status 字段包进统一 Envelope（不泄露 token）。
namespace {

// 大小写不敏感的 ASCII 子串匹配（仅用于校验桩收到的请求头，不用于语义解析）。
bool containsLowerAscii(const std::string& raw, const std::string& lowerNeedle) {
    std::string lower = raw;
    for (auto& c : lower) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return lower.find(lowerNeedle) != std::string::npos;
}

// 构造桩回环服务器的原始 HTTP/1.1 响应；Connection: close 与 Content-Length 并存，
// 使客户端既可读满 body 即停，也能在旧逻辑下读到 EOF。
std::string makeStubHttpResponse(int status, const std::string& reason, const std::string& body) {
    return "HTTP/1.1 " + std::to_string(status) + " " + reason + "\r\n" +
           "Content-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) +
           "\r\nConnection: close\r\n\r\n" + body;
}

// 从 RawHttpResult 的原始响应里取出 body（找不到头结束标记时返回空串）。
std::string rawResponseBody(const RawHttpResult& r) {
    const std::size_t headerEnd = r.response.find("\r\n\r\n");
    if (headerEnd == std::string::npos) return {};
    return r.response.substr(headerEnd + 4);
}

// 回环 HTTP 响应桩：监听 127.0.0.1:0，按序为每个连接读出请求头并回一条预设响应。
// 析构/显式 stopAndJoin 负责 join 线程并关闭监听 socket，覆盖早退 ASSERT 路径不泄漏句柄。
struct LoopbackStubServer {
    SOCKET listenSock = INVALID_SOCKET;
    std::uint16_t port = 0;
    std::mutex mu;
    std::vector<std::string> captured;
    std::atomic<bool> stop{false};
    std::thread thread;

    LoopbackStubServer() = default;
    LoopbackStubServer(const LoopbackStubServer&) = delete;
    LoopbackStubServer& operator=(const LoopbackStubServer&) = delete;
    ~LoopbackStubServer() { stopAndJoin(); }

    bool open() {
        listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listenSock == INVALID_SOCKET) return false;
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (bind(listenSock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) return false;
        if (listen(listenSock, 8) != 0) return false;
        int addrLen = sizeof(addr);
        if (getsockname(listenSock, reinterpret_cast<sockaddr*>(&addr), &addrLen) != 0) return false;
        port = static_cast<std::uint16_t>(ntohs(addr.sin_port));
        return port != 0;
    }

    void start(std::vector<std::string> responses) {
        thread = std::thread([this, responses = std::move(responses)]() {
            for (const auto& response : responses) {
                for (;;) {
                    if (stop.load()) return;
                    fd_set readSet;
                    FD_ZERO(&readSet);
                    FD_SET(listenSock, &readSet);
                    timeval tv{};
                    tv.tv_sec = 0;
                    tv.tv_usec = 100 * 1000;
                    const int ready = select(0, &readSet, nullptr, nullptr, &tv);
                    if (ready <= 0 || !FD_ISSET(listenSock, &readSet)) continue;
                    SOCKET conn = accept(listenSock, nullptr, nullptr);
                    if (conn == INVALID_SOCKET) {
                        if (stop.load()) return;
                        continue;
                    }
                    const DWORD timeoutMs = 2000;
                    setsockopt(conn, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs),
                               sizeof(timeoutMs));
                    std::string raw;
                    char buf[2048];
                    while (raw.find("\r\n\r\n") == std::string::npos) {
                        const int n = recv(conn, buf, static_cast<int>(sizeof(buf)), 0);
                        if (n <= 0) break;
                        raw.append(buf, buf + n);
                    }
                    if (!raw.empty()) {
                        std::lock_guard<std::mutex> lk(mu);
                        captured.push_back(raw);
                    }
                    std::size_t sent = 0;
                    while (sent < response.size()) {
                        const int w = send(conn, response.data() + sent,
                                           static_cast<int>(response.size() - sent), 0);
                        if (w <= 0) break;
                        sent += static_cast<std::size_t>(w);
                    }
                    closesocket(conn);
                    break;  // 该响应已服务一个连接，换下一条响应
                }
            }
        });
    }

    void stopAndJoin() {
        stop.store(true);
        if (thread.joinable()) thread.join();
        if (listenSock != INVALID_SOCKET) {
            closesocket(listenSock);
            listenSock = INVALID_SOCKET;
        }
    }

    std::vector<std::string> capturedCopy() {
        std::lock_guard<std::mutex> lk(mu);
        return captured;
    }
};

}  // namespace

TEST(HttpFacesServer, ServiceManageEndpointsRequireAdminScope) {
    auto store = makeAuthConfigStore(L"service_manage_scope");
    const auto base = std::filesystem::temp_directory_path() / L"rk3288_opencv_win_auth_tests" /
                      L"service_manage_scope_tokens";
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(base, ec);
    vf_service::ScopedTokenRegistry registry(base / "tokens.conf");
    std::string l0Token, l0Id, l1Token, l1Id;
    ASSERT_TRUE(registry.issueToken(vf_service::AuthScope::L0Read, "consumer-l0", l0Token, l0Id));
    ASSERT_TRUE(registry.issueToken(vf_service::AuthScope::L1Write, "consumer-l1", l1Token, l1Id));
    const auto configure = [&registry](vf_service::HttpFacesServer& server) {
        server.setScopedTokenRegistry(&registry);
    };

    struct Route {
        const char* method;
        const char* path;
    };
    const Route routes[] = {
        {"GET", "/api/v1/service/status"},
        {"POST", "/api/v1/service/start"},
        {"POST", "/api/v1/service/stop"},
        {"POST", "/api/v1/service/restart"},
    };
    for (const std::string& token : {l0Token, l1Token}) {
        for (const auto& route : routes) {
            const std::string req = std::string(route.method) + " " + route.path +
                                    " HTTP/1.1\r\nHost: 127.0.0.1\r\nAuthorization: Bearer " + token +
                                    "\r\nContent-Length: 0\r\n\r\n";
            const auto r = runHttpRequestWithSetup(L"test-secret-token", req, store.get(), configure);
            ASSERT_TRUE(r.connected) << route.path;
            EXPECT_EQ(r.status, 403) << route.path;
            EXPECT_NE(r.response.find("\"forbidden\""), std::string::npos) << route.path;
        }
    }
}

TEST(HttpFacesServer, ServiceManageReturns503WhenGuardUnavailable) {
    auto store = makeAuthConfigStore(L"service_manage_503");
    WSADATA wsa;
    ASSERT_EQ(WSAStartup(MAKEWORD(2, 2), &wsa), 0);

    struct Route {
        const char* method;
        const char* path;
    };
    const Route routes[] = {
        {"GET", "/api/v1/service/status"},
        {"POST", "/api/v1/service/start"},
        {"POST", "/api/v1/service/stop"},
        {"POST", "/api/v1/service/restart"},
    };
    // 场景 1：未注入客户端（nullptr）时 4 个路由均 503 service_guard_unavailable。
    const auto noClient = [](vf_service::HttpFacesServer&) {};
    for (const auto& route : routes) {
        const std::string req = std::string(route.method) + " " + route.path +
                                " HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                                "Authorization: Bearer test-secret-token\r\nContent-Length: 0\r\n\r\n";
        const auto r = runHttpRequestWithSetup(L"test-secret-token", req, store.get(), noClient);
        ASSERT_TRUE(r.connected) << route.path;
        EXPECT_EQ(r.status, 503) << route.path;
        EXPECT_NE(r.response.find("service_guard_unavailable"), std::string::npos) << route.path;
    }

    // 场景 2：已配置但指向已关闭的回环端口（拒绝连接）→ 503，且总耗时受控（不挂起）。
    const int closedPort = findFreePort();
    ASSERT_NE(closedPort, 0);
    vf_service::ServiceGuardClient client;
    vf_service::ServiceGuardClient::Config cfg;
    cfg.host = "127.0.0.1";
    cfg.port = static_cast<std::uint16_t>(closedPort);
    cfg.token = "test-guard-token";  // 合成假值，非真实守护 token
    cfg.timeoutMs = 300;
    client.configure(cfg);
    ASSERT_TRUE(client.isConfigured());
    const auto configure = [&client](vf_service::HttpFacesServer& server) {
        server.setServiceGuardClient(&client);
    };
    const std::string req = "GET /api/v1/service/status HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                            "Authorization: Bearer test-secret-token\r\nContent-Length: 0\r\n\r\n";
    const auto started = std::chrono::steady_clock::now();
    const auto r = runHttpRequestWithSetup(L"test-secret-token", req, store.get(), configure);
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - started)
                               .count();
    ASSERT_TRUE(r.connected);
    EXPECT_EQ(r.status, 503) << r.response;
    EXPECT_NE(r.response.find("service_guard_unavailable"), std::string::npos) << r.response;
    EXPECT_LT(elapsedMs, 3000) << "elapsed_ms=" << elapsedMs;
}

// 配置 fail-closed：非回环 host、port 0、空/过短/含换行 token 一律 isConfigured()==false；
// 合法回环配置可生效，且失败配置会清掉先前有效配置（不残留旧 token）。
TEST(HttpFacesServer, ServiceManageClientConfigRejectsUnsafeValues) {
    vf_service::ServiceGuardClient client;
    vf_service::ServiceGuardClient::Config valid;
    valid.host = "127.0.0.1";
    valid.port = 12345;
    valid.token = "test-guard-token";  // 合成假值，非真实守护 token
    valid.timeoutMs = 7000;
    client.configure(valid);
    EXPECT_TRUE(client.isConfigured());

    auto expectRejected = [&client](vf_service::ServiceGuardClient::Config cfg, const char* label) {
        client.configure(cfg);
        EXPECT_FALSE(client.isConfigured()) << label;
    };
    { auto c = valid; c.host = "192.168.1.10"; expectRejected(c, "non_loopback_lan_host"); }
    { auto c = valid; c.host = "0.0.0.0"; expectRejected(c, "wildcard_host"); }
    { auto c = valid; c.host = ""; expectRejected(c, "empty_host"); }
    { auto c = valid; c.port = 0; expectRejected(c, "zero_port"); }
    { auto c = valid; c.token = ""; expectRejected(c, "empty_token"); }
    { auto c = valid; c.token = "short"; expectRejected(c, "short_token"); }
    { auto c = valid; c.token = "test-guard-\ntoken"; expectRejected(c, "newline_token"); }
    { auto c = valid; c.host = "localhost"; client.configure(c); EXPECT_TRUE(client.isConfigured()); }
}

TEST(HttpFacesServer, ServiceManageForwardsWithGuardTokenOnWindows) {
    WSADATA wsa;
    ASSERT_EQ(WSAStartup(MAKEWORD(2, 2), &wsa), 0);
    // 桩回环 HTTP 服务器：监听 127.0.0.1:0，逐个接受连接、读取完整请求头、回固定 JSON。
    LoopbackStubServer stub;
    ASSERT_TRUE(stub.open());

    const std::string stubBody =
        "{\"ok\":true,\"pid\":4242,\"port\":8080,\"version\":\"test\",\"uptime_ms\":7,"
        "\"last_exit_reason\":\"\",\"health\":\"running\",\"restart_count\":0,"
        "\"next_restart_delay_ms\":0,\"bound_port\":12345}";
    const std::string stubResponse = makeStubHttpResponse(200, "OK", stubBody);
    stub.start({stubResponse, stubResponse});

    vf_service::ServiceGuardClient client;
    vf_service::ServiceGuardClient::Config cfg;
    cfg.host = "127.0.0.1";
    cfg.port = stub.port;
    cfg.token = "test-guard-token";  // 合成假值，非真实守护 token
    cfg.timeoutMs = 2000;
    client.configure(cfg);
    EXPECT_TRUE(client.isConfigured());
    const auto configure = [&client](vf_service::HttpFacesServer& server) {
        server.setServiceGuardClient(&client);
    };
    const std::string statusReq = "GET /api/v1/service/status HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                                  "Authorization: Bearer test-secret-token\r\nContent-Length: 0\r\n\r\n";
    const std::string restartReq = "POST /api/v1/service/restart HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                                   "Authorization: Bearer test-secret-token\r\nContent-Length: 0\r\n\r\n";
    const auto statusResp = runHttpRequestWithSetup(L"test-secret-token", statusReq, nullptr, configure);
    const auto restartResp = runHttpRequestWithSetup(L"test-secret-token", restartReq, nullptr, configure);
    stub.stopAndJoin();

    ASSERT_TRUE(statusResp.connected);
    EXPECT_EQ(statusResp.status, 200) << statusResp.response;
    EXPECT_NE(statusResp.response.find("\"ok\":true"), std::string::npos) << statusResp.response;
    EXPECT_NE(statusResp.response.find("4242"), std::string::npos) << statusResp.response;
    EXPECT_NE(statusResp.response.find("running"), std::string::npos) << statusResp.response;
    ASSERT_TRUE(restartResp.connected);
    EXPECT_EQ(restartResp.status, 200) << restartResp.response;
    EXPECT_NE(restartResp.response.find("\"ok\":true"), std::string::npos) << restartResp.response;

    const std::vector<std::string> reqs = stub.capturedCopy();
    ASSERT_EQ(reqs.size(), 2u) << "stub_captured=" << reqs.size();
    EXPECT_EQ(reqs[0].rfind("GET /api/guard/status HTTP/1.1", 0), 0u);
    EXPECT_EQ(reqs[1].rfind("POST /api/guard/engine/restart HTTP/1.1", 0), 0u);
    const std::string hostNeedle = "host: 127.0.0.1:" + std::to_string(stub.port) + "\r\n";
    for (std::size_t i = 0; i < reqs.size(); ++i) {
        // 失败消息只报布尔判定，绝不输出含 token/完整头值的原始请求文本。
        EXPECT_TRUE(containsLowerAscii(reqs[i], "x-vf-guard-token: test-guard-token\r\n"))
            << "request index=" << i << " missing guard token header";
        EXPECT_TRUE(containsLowerAscii(reqs[i], hostNeedle))
            << "request index=" << i << " missing loopback Host header";
    }
}

// 守护异常响应统一映射 503 service_guard_unavailable：HTTP 500、200 但非 JSON、
// 200 但 ok:false 均不得漏成 200 或把原始守卫字符串拼进 Envelope。
TEST(HttpFacesServer, ServiceManageMapsGuardFailuresTo503) {
    WSADATA wsa;
    ASSERT_EQ(WSAStartup(MAKEWORD(2, 2), &wsa), 0);
    LoopbackStubServer stub;
    ASSERT_TRUE(stub.open());
    stub.start({
        makeStubHttpResponse(500, "Internal Server Error", "{\"ok\":false,\"error\":\"stop_failed\"}"),
        makeStubHttpResponse(200, "OK", "not-json-body"),
        makeStubHttpResponse(200, "OK", "{\"ok\":false,\"error\":\"start_failed\"}"),
    });

    vf_service::ServiceGuardClient client;
    vf_service::ServiceGuardClient::Config cfg;
    cfg.host = "127.0.0.1";
    cfg.port = stub.port;
    cfg.token = "test-guard-token";  // 合成假值，非真实守护 token
    cfg.timeoutMs = 2000;
    client.configure(cfg);
    ASSERT_TRUE(client.isConfigured());
    const auto configure = [&client](vf_service::HttpFacesServer& server) {
        server.setServiceGuardClient(&client);
    };
    const std::string statusReq = "GET /api/v1/service/status HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                                  "Authorization: Bearer test-secret-token\r\nContent-Length: 0\r\n\r\n";
    const std::string startReq = "POST /api/v1/service/start HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                                 "Authorization: Bearer test-secret-token\r\nContent-Length: 0\r\n\r\n";
    const std::string restartReq = "POST /api/v1/service/restart HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                                   "Authorization: Bearer test-secret-token\r\nContent-Length: 0\r\n\r\n";
    const auto r500 = runHttpRequestWithSetup(L"test-secret-token", statusReq, nullptr, configure);
    const auto rNonJson = runHttpRequestWithSetup(L"test-secret-token", startReq, nullptr, configure);
    const auto rOkFalse = runHttpRequestWithSetup(L"test-secret-token", restartReq, nullptr, configure);
    stub.stopAndJoin();

    auto check503 = [](const RawHttpResult& r, const char* label, const std::string& forbiddenSubstr) {
        ASSERT_TRUE(r.connected) << label;
        EXPECT_EQ(r.status, 503) << label;
        vf_service::JsonValue doc;
        std::string parseErr;
        const std::string body = rawResponseBody(r);
        ASSERT_TRUE(vf_service::parseJson(body, doc, parseErr)) << label << " parseErr=" << parseErr;
        ASSERT_TRUE(doc.isObject()) << label;
        const vf_service::JsonValue* okv = doc.find("ok");
        EXPECT_NE(okv, nullptr) << label;
        if (okv) EXPECT_FALSE(okv->b) << label;
        const vf_service::JsonValue* errObj = doc.find("error");
        ASSERT_NE(errObj, nullptr) << label;
        const vf_service::JsonValue* code = errObj->find("code");
        ASSERT_NE(code, nullptr) << label;
        EXPECT_EQ(code->s, "service_guard_unavailable") << label;
        if (!forbiddenSubstr.empty()) {
            // 不把守卫原始错误字符串/裸文本拼进 Envelope 错误体。
            EXPECT_EQ(body.find(forbiddenSubstr), std::string::npos) << label;
        }
    };
    check503(r500, "guard_http_500", "stop_failed");
    check503(rNonJson, "guard_non_json_body", "not-json-body");
    check503(rOkFalse, "guard_ok_false", "start_failed");
}
int run_http_contract_host() {
    wchar_t enabled[4]{};
    wchar_t configPath[32768]{};
    if (GetEnvironmentVariableW(L"RK_TEST_HTTP_CONTRACT", enabled, 4) != 1 || enabled[0] != L'1' ||
        GetEnvironmentVariableW(L"RK_WCFR_CONFIG", configPath, 32768) == 0) return 2;
    const std::filesystem::path config(configPath);
    if (!config.is_absolute() || config.filename() != L"config.json" ||
        config.parent_path() != std::filesystem::current_path() ||
        !std::filesystem::is_regular_file(config)) return 2;
    const auto directory = config.parent_path();
    vf_service::WinJsonConfigStore store;
    std::string warning;
    if (!store.initialize(warning)) return 2;
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 2;
    vf_service::HttpFacesServer server;
    const int port = findFreePort();
    if (port == 0 || !server.start(nullptr, nullptr, port, &store)) {
        WSACleanup();
        return 2;
    }
    { std::ofstream ready(directory / L"ready.txt"); ready << port; }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(45);
    while (!std::filesystem::exists(directory / L"stop.txt") && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    const bool stopped = std::filesystem::exists(directory / L"stop.txt");
    server.stop();
    WSACleanup();
    return stopped ? 0 : 2;
}
#else
int run_http_contract_host() { return 2; }
TEST(ClientThreadPool, ReclaimsFinishedThreads) {
    GTEST_SKIP() << "std::thread 用例仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(ClientThreadPool, RunningThreadNotReclaimedUntilFinished) {
    GTEST_SKIP() << "std::thread 用例仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(ClientThreadPool, BoundedUnderChurn) {
    GTEST_SKIP() << "std::thread 用例仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesServer, ClientThreadsBoundedAfterConnectionFlood) {
    GTEST_SKIP() << "需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesServer, ServiceManageEndpointsRequireAdminScope) {
    GTEST_SKIP() << "服务管理端点用例需要真实 Winsock 服务端与作用域注册表，仅在 win_unit_tests 下运行";
}
TEST(HttpFacesServer, ServiceManageReturns503WhenGuardUnavailable) {
    GTEST_SKIP() << "服务管理端点用例需要真实 Winsock 服务端，仅在 win_unit_tests 下运行";
}
TEST(HttpFacesServer, ServiceManageForwardsWithGuardTokenOnWindows) {
    GTEST_SKIP() << "服务管理转发用例需要 Windows Winsock 与回环桩，仅在 win_unit_tests 下运行";
}
TEST(HttpFacesServer, ServiceManageClientConfigRejectsUnsafeValues) {
    GTEST_SKIP() << "服务管理客户端配置用例仅在 win_unit_tests（Windows 真实实现）下运行";
}
TEST(HttpFacesServer, ServiceManageMapsGuardFailuresTo503) {
    GTEST_SKIP() << "服务管理错误映射用例需要真实 Winsock 服务端，仅在 win_unit_tests 下运行";
}
TEST(HttpFacesAuth, AnonymousWriteReachableWithoutToken) {
    GTEST_SKIP() << "HTTP 认证用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, UnauthenticatedWriteRejectedWhenAuthEnabled) {
    GTEST_SKIP() << "HTTP 认证用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, UnauthenticatedActionRejectedWhenAuthEnabled) {
    GTEST_SKIP() << "HTTP 认证用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, WrongBearerTokenRejected) {
    GTEST_SKIP() << "HTTP 认证用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, ValidBearerTokenAccepted) {
    GTEST_SKIP() << "HTTP 认证用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, AnonymousWhitelistRemainsPublic) {
    GTEST_SKIP() << "HTTP 认证用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, HealthExposesConfigStatusOk) {
    GTEST_SKIP() << "HTTP 认证用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, HealthExposesRejectedConfigStatus) {
    GTEST_SKIP() << "HTTP 认证用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, HealthExposesDegradedConfigStatus) {
    GTEST_SKIP() << "HTTP 认证用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, UnauthenticatedStreamRejectedWhenAuthEnabled) {
    GTEST_SKIP() << "HTTP 认证用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, CrossSiteOriginWriteRejected) {
    GTEST_SKIP() << "HTTP CSRF 用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, CrossSiteFormPostRejected) {
    GTEST_SKIP() << "HTTP CSRF 用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, CrossSiteSecFetchSiteRejected) {
    GTEST_SKIP() << "HTTP CSRF 用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, SameOriginLoopbackWriteAccepted) {
    GTEST_SKIP() << "HTTP CSRF 用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, SameOriginLocalhostWriteAccepted) {
    GTEST_SKIP() << "HTTP CSRF 用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, SameOriginSecFetchSiteAccepted) {
    GTEST_SKIP() << "HTTP CSRF 用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, HeadlessClientWriteAcceptedWithoutOrigin) {
    GTEST_SKIP() << "HTTP CSRF 用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, BasicSchemeRejected) {
    GTEST_SKIP() << "HTTP 认证用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, BearerWithoutSpaceRejected) {
    GTEST_SKIP() << "HTTP 认证用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, UppercaseSchemeDoesNotBypassTokenCheck) {
    GTEST_SKIP() << "HTTP 认证用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, TabSeparatedSchemeRejected) {
    GTEST_SKIP() << "HTTP 认证用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, DuplicateAuthorizationMalformedFirstRejected) {
    GTEST_SKIP() << "HTTP 认证用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, CrossSiteWriteRejectedWithoutAuthToken) {
    GTEST_SKIP() << "HTTP CSRF 用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, StreamEndpointsRejectL0AndL1Tokens) {
    GTEST_SKIP() << "流式作用域用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesAuth, WsAssistantRejectsCrossSiteOriginAndSecFetchSite) {
    GTEST_SKIP() << "/ws/assistant 来源校验用例需要真实 Winsock 服务端，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesStreamQuota, MjpegFpsThrottle) {
    GTEST_SKIP() << "流配额用例需要真实 Winsock socket 对，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesStreamQuota, MjpegByteQuotaTerminatesSession) {
    GTEST_SKIP() << "流配额用例需要真实 Winsock socket 对，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesStreamQuota, SseDurationTerminatesSession) {
    GTEST_SKIP() << "流配额用例需要真实 Winsock socket 对，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(HttpFacesStreamQuota, RunnerExitsWhenReaderStopsAndPeerCloses) {
    GTEST_SKIP() << "流配额用例需要真实 Winsock socket 对，仅在 win_unit_tests (Windows + OpenCV) 下运行";
}
TEST(StaticFileToctou, ValidatedPathSwappedOutsideIsReadableByRawOpen) {
    GTEST_SKIP() << "TOCTOU 用例需要 Windows symlink API，仅在 win_unit_tests 下运行";
}
TEST(StaticFileToctou, ReadFileWithinRootRejectsOutsideSymlink) {
    GTEST_SKIP() << "TOCTOU 用例需要 Windows symlink API，仅在 win_unit_tests 下运行";
}
TEST(StaticFileToctou, ReadFileWithinRootRejectsDirectOutsidePath) {
    const std::filesystem::path base = std::filesystem::temp_directory_path() / L"rk_toctou_direct_outside";
    const std::filesystem::path webroot = base / L"webroot";
    const std::filesystem::path secret = base / L"outside" / L"secret.txt";
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(webroot, ec);
    std::filesystem::create_directories(secret.parent_path(), ec);
    ASSERT_FALSE(ec) << "无法创建 TOCTOU 临时目录: " << ec.message();
    {
        std::ofstream ofs(secret);
        ofs << "TOCTOU_SECRET_MARKER";
    }

    vf_service::StaticFileRoot root;
    ASSERT_TRUE(root.open(webroot));
    std::string out;
    EXPECT_FALSE(vf_service::readFileWithinRoot(root, secret, out));
    EXPECT_EQ(out.find("TOCTOU_SECRET_MARKER"), std::string::npos);

    root.close();
    std::filesystem::remove_all(base, ec);
}
TEST(StaticFileToctou, ReadFileWithinRootRejectsRootSwapToOutside) {
    const std::filesystem::path base = std::filesystem::temp_directory_path() / L"rk_toctou_root_swap";
    const std::filesystem::path webroot = base / L"webroot";
    const std::filesystem::path originalRoot = base / L"webroot-original";
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(webroot, ec);
    ASSERT_FALSE(ec) << "无法创建 TOCTOU 临时目录: " << ec.message();

    vf_service::StaticFileRoot root;
    ASSERT_TRUE(root.open(webroot));
    std::filesystem::path resolved;
    ASSERT_TRUE(root.resolve("/secret.txt", resolved));

    std::filesystem::rename(webroot, originalRoot, ec);
    if (ec) {
#ifdef _WIN32
        // Win32 ERROR_SHARING_VIOLATION=32；其他错误不能被当作固定根保护成功。
        EXPECT_EQ(ec, std::error_code(32, std::system_category()))
            << "webroot 重命名失败原因异常: " << ec.message();
#else
        ADD_FAILURE() << "非 Windows 根目录重命名失败: " << ec.message();
#endif
        root.close();
        std::filesystem::remove_all(base, ec);
        return;
    }
    std::filesystem::create_directories(webroot, ec);
    ASSERT_FALSE(ec) << "无法创建替换后的 webroot: " << ec.message();
    {
        std::ofstream ofs(webroot / L"secret.txt");
        ofs << "TOCTOU_SECRET_MARKER";
    }

    std::string out;
    EXPECT_FALSE(vf_service::readFileWithinRoot(root, resolved, out));
    EXPECT_EQ(out.find("TOCTOU_SECRET_MARKER"), std::string::npos);

    root.close();
    std::filesystem::remove_all(base, ec);
}
TEST(StaticFileToctou, ReadFileWithinRootAllowsInsideFiles) {
#ifdef _WIN32
    const std::filesystem::path base = std::filesystem::temp_directory_path() / L"rk_toctou_inside_file";
    const std::filesystem::path webroot = base / L"webroot";
    const std::filesystem::path inside = webroot / L"sub" / L"app.js";
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(inside.parent_path(), ec);
    ASSERT_FALSE(ec) << "无法创建 TOCTOU 临时目录: " << ec.message();
    {
        std::ofstream ofs(inside);
        ofs << "window.hello=1;";
    }

    vf_service::StaticFileRoot root;
    ASSERT_TRUE(root.open(webroot));
    std::string out;
    ASSERT_TRUE(vf_service::readFileWithinRoot(root, std::filesystem::path(L"sub") / L"app.js", out));
    EXPECT_NE(out.find("window.hello"), std::string::npos);

    root.close();
    std::filesystem::remove_all(base, ec);
#else
    GTEST_SKIP() << "非 Windows 读取路径按设计 fail-closed";
#endif
}
TEST(StaticFileToctou, ReadFileWithinRootRejectsInsideSymlink) {
    GTEST_SKIP() << "TOCTOU 用例需要 Windows symlink API，仅在 win_unit_tests 下运行";
}
TEST(StaticFileToctou, ReadFileWithinRootMissingFileReturnsFalse) {
    GTEST_SKIP() << "TOCTOU 用例需要 Windows symlink API，仅在 win_unit_tests 下运行";
}
// FACE-ARCWIN-003 运行时装配状态用例：依赖 FramePipeline（std::thread / OpenCV 识别器装配），
// 仅在 win_unit_tests（Windows + OpenCV）下运行。
TEST(HttpFacesRuntimeStatus, HealthReportsDegradedWithReasonCode) {
    GTEST_SKIP() << "运行时装配状态用例需要 FramePipeline 与真实识别器装配，仅在 win_unit_tests 下运行";
}
TEST(HttpFacesRuntimeStatus, HealthKeepsConfigStatusAlongsideRuntimeStatus) {
    GTEST_SKIP() << "运行时装配状态用例需要 FramePipeline 与真实识别器装配，仅在 win_unit_tests 下运行";
}
TEST(HttpFacesRuntimeStatus, HealthReportsStartingWhenNotAssembled) {
    GTEST_SKIP() << "运行时装配状态用例需要 FramePipeline 与真实识别器装配，仅在 win_unit_tests 下运行";
}
TEST(HttpFacesRuntimeStatus, ReloadResponseKeepsReloadedStatusAndAddsOutcome) {
    GTEST_SKIP() << "运行时装配状态用例需要 FramePipeline 与真实识别器装配，仅在 win_unit_tests 下运行";
}
TEST(HttpFacesHeadless, HeadlessPreviewEndpointsReturn503) {
    GTEST_SKIP() << "headless 预览端点用例需要 FramePipeline 与 Winsock，仅在 win_unit_tests 下运行";
}
#endif
