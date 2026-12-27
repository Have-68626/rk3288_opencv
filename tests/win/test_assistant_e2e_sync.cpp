// A5-2：笔记本 vf_service ↔ 模拟双机（node_a / node_b）跨端闭环集成测试。
// 覆盖 5 条 Review Focus 的自动化闭环：
//   1. 无墙钟 PSK 握手 + AEAD 加密推送天气/节假日/PIN/策略（墙钟注入 2017 死纽扣电池态）；
//   2. 模拟笔记本断线后双机离线改同一待办并经 P2P 合并生成 `[冲突副本]`，笔记本重连收拢不丢数据；
//   3. L0 抓笔记本帧/事件与公开信息流、L1 推自定义卡片与单向远程上锁、L2 敏感端点全部拒接；
//   4. 重放/乱序加密帧立即断连（seq 严格单调）。
// （ResultPublisher 连发防打满退避与开机逃生标记另由 Android 单测 A4-1/A4-2 与脚本测试 A2-4 钉死。）

#include "vf_service/AssistantCrypto.h"
#include "vf_service/AssistantHttpHandlers.h"
#include "vf_service/AssistantStore.h"
#include "vf_service/AssistantWsHandshake.h"
#include "vf_service/AssistantWsHub.h"
#include "vf_service/EventLogger.h"
#include "vf_service/FramePipeline.h"
#include "vf_service/HttpFacesServer.h"
#include "vf_service/JsonLite.h"
#include "vf_service/PlatformNet.h"
#include "vf_service/ScopedTokenRegistry.h"
#include "vf_service/WebSocketCodec.h"

#include <gtest/gtest.h>
#include <opencv2/core.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

using namespace vf_service;

namespace {

constexpr std::array<std::uint8_t, 4> kC2sPrefix = {0x00, 0x00, 0x00, 0x01};
constexpr std::array<std::uint8_t, 4> kS2cPrefix = {0x00, 0x00, 0x00, 0x02};
constexpr std::uint64_t kWallClock2017Ms = 1483228800000ull;  // 2017-01-01T00:00:00Z（死纽扣电池场景）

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

std::string toHex(const CryptoBytes& bytes) {
    if (bytes.empty()) return {};
    return AssistantWsHandshake::toHexLower(bytes.data(), bytes.size());
}

CryptoBytes fromHex(const std::string& hex) {
    CryptoBytes out;
    (void)AssistantWsHandshake::fromHex(hex, out);
    return out;
}

std::string jsonStringField(const std::string& json, const std::string& key) {
    const std::string pat = "\"" + key + "\":\"";
    const auto p = json.find(pat);
    if (p == std::string::npos) return {};
    const auto start = p + pat.size();
    const auto e = json.find('"', start);
    if (e == std::string::npos) return {};
    return json.substr(start, e - start);
}

std::string computeMacHex(const CryptoBytes& pairKey, const std::string& textPrefix,
                          const CryptoBytes& first, const CryptoBytes& second) {
    CryptoBytes msg(textPrefix.begin(), textPrefix.end());
    msg.insert(msg.end(), first.begin(), first.end());
    msg.push_back('|');
    msg.insert(msg.end(), second.begin(), second.end());
    std::array<std::uint8_t, 32> mac{};
    std::string err;
    if (!hmacSha256(pairKey, msg, mac, err)) return {};
    return AssistantWsHandshake::toHexLower(mac.data(), mac.size());
}

CryptoBytes encodeSeqPrefixed(std::uint64_t seq, const CryptoBytes& frame) {
    CryptoBytes out;
    out.reserve(8 + frame.size());
    for (int shift = 56; shift >= 0; shift -= 8) {
        out.push_back(static_cast<std::uint8_t>((seq >> shift) & 0xFF));
    }
    out.insert(out.end(), frame.begin(), frame.end());
    return out;
}

bool decodeSeqPrefixed(const std::string& payload, std::uint64_t& seqOut, CryptoBytes& frameOut) {
    if (payload.size() < 8 + 16) return false;
    std::uint64_t seq = 0;
    for (int i = 0; i < 8; ++i) {
        seq = (seq << 8) | static_cast<std::uint8_t>(payload[static_cast<std::size_t>(i)]);
    }
    seqOut = seq;
    frameOut.assign(payload.begin() + 8, payload.end());
    return true;
}

bool sendBytes(net::Socket s, const std::vector<std::uint8_t>& bytes) {
    const char* p = reinterpret_cast<const char*>(bytes.data());
    std::size_t left = bytes.size();
    while (left > 0) {
        const auto w = net::sendSome(s, p, left);
        if (w <= 0) return false;
        p += w;
        left -= static_cast<std::size_t>(w);
    }
    return true;
}

bool makeLoopbackPair(net::Socket& serverSock, net::Socket& clientSock) {
    net::Socket ls = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == net::kInvalidSocket) return false;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(ls, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || ::listen(ls, 1) != 0) {
        net::closeSocket(ls);
        return false;
    }
    net::SockLen len = sizeof(addr);
    if (::getsockname(ls, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        net::closeSocket(ls);
        return false;
    }
    net::Socket c = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (c == net::kInvalidSocket) {
        net::closeSocket(ls);
        return false;
    }
    if (::connect(c, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        net::closeSocket(c);
        net::closeSocket(ls);
        return false;
    }
    net::SockLen alen = sizeof(addr);
    net::Socket s = ::accept(ls, reinterpret_cast<sockaddr*>(&addr), &alen);
    net::closeSocket(ls);
    if (s == net::kInvalidSocket) {
        net::closeSocket(c);
        return false;
    }
#ifdef _WIN32
    DWORD tv = 8000;
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
    struct timeval tv;
    tv.tv_sec = 8;
    tv.tv_usec = 0;
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
    serverSock = s;
    clientSock = c;
    return true;
}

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

struct WsClient {
    net::Socket sock = net::kInvalidSocket;
    std::string buf;

    enum class Io { Ok, Closed, Error };
    enum class ReadOutcome { Frame, Closed, Error };

    Io recvMore() {
        char tmp[4096];
        const int r = ::recv(sock, tmp, static_cast<int>(sizeof(tmp)), 0);
        if (r > 0) {
            buf.append(tmp, tmp + r);
            return Io::Ok;
        }
        if (r == 0) return Io::Closed;
        return Io::Error;
    }

    bool readHttpHead(std::string& head) {
        while (buf.find("\r\n\r\n") == std::string::npos) {
            if (recvMore() != Io::Ok) return false;
        }
        const auto pos = buf.find("\r\n\r\n");
        head = buf.substr(0, pos);
        buf.erase(0, pos + 4);
        return true;
    }

    ReadOutcome readFrame(WsFrame& f) {
        for (;;) {
            std::size_t consumed = 0;
            const auto st = WebSocketCodec::tryDecodeFrame(buf, f, consumed);
            if (st == WsDecodeStatus::Ok) {
                buf.erase(0, consumed);
                return ReadOutcome::Frame;
            }
            if (st == WsDecodeStatus::ProtocolError) return ReadOutcome::Error;
            const auto io = recvMore();
            if (io == Io::Closed) return ReadOutcome::Closed;
            if (io == Io::Error) return ReadOutcome::Error;
        }
    }

    bool sendText(const std::string& text) {
        return sendBytes(sock, WebSocketCodec::encodeFrame(WsOpcode::Text, text, true));
    }

    bool sendBinary(const std::string& payload) {
        return sendBytes(sock, WebSocketCodec::encodeFrame(WsOpcode::Binary, payload, true));
    }
};

HttpFacesServer::HttpRequest makeUpgradeRequest(const std::string& query) {
    HttpFacesServer::HttpRequest req;
    req.method = "GET";
    req.path = "/ws/assistant";
    req.query = query;
    req.httpVersion = "HTTP/1.1";
    req.headers = {
        {"host", "127.0.0.1"},
        {"upgrade", "websocket"},
        {"connection", "Upgrade"},
        {"sec-websocket-key", "dGhlIHNhbXBsZSBub25jZQ=="},
        {"sec-websocket-version", "13"},
    };
    return req;
}

// 已认证节点连接（持有客户端 socket、服务端线程与 AEAD 会话）。
struct ClientNode {
    std::string nodeId;
    CryptoBytes pairKey;
    std::thread serverThread;
    WsClient ws;
    std::unique_ptr<AssistantAeadSession> session;
    std::atomic<bool> serverDone{false};

    ~ClientNode() { close(); }

    void close() {
        if (ws.sock != net::kInvalidSocket) {
            net::closeSocket(ws.sock);
            ws.sock = net::kInvalidSocket;
        }
        if (serverThread.joinable()) serverThread.join();
    }

    bool receivePlain(std::string& out, std::chrono::milliseconds timeout = std::chrono::milliseconds(3000)) {
        (void)timeout;
        WsFrame f;
        if (ws.readFrame(f) != WsClient::ReadOutcome::Frame) return false;
        if (f.opcode != WsOpcode::Binary) return false;
        std::uint64_t seq = 0;
        CryptoBytes frame;
        if (!decodeSeqPrefixed(f.payload, seq, frame)) return false;
        std::string err;
        return session && session->decryptFrame(seq, frame, out, &err);
    }

    bool sendAppMessage(const std::string& json, std::vector<std::uint8_t>& encodedOut) {
        std::uint64_t seq = 0;
        CryptoBytes frame;
        std::string err;
        if (!session || !session->encryptFrame(json, seq, frame, &err)) return false;
        const auto payload = encodeSeqPrefixed(seq, frame);
        encodedOut.assign(payload.begin(), payload.end());
        return ws.sendBinary(std::string(payload.begin(), payload.end()));
    }
};

bool connectNode(AssistantWsHub& hub, const CryptoBytes& pairKey, const std::string& nodeId,
                 std::uint64_t expectedUtcMs, ClientNode& out) {
    out.nodeId = nodeId;
    out.pairKey = pairKey;
    net::Socket serverSock = net::kInvalidSocket;
    net::Socket clientSock = net::kInvalidSocket;
    if (!makeLoopbackPair(serverSock, clientSock)) return false;
    out.ws.sock = clientSock;
    const CryptoBytes clientNonce = fromHex("101112131415161718191a1b1c1d1e1f");
    const std::string query = "node_id=" + nodeId + "&client_nonce=" + toHex(clientNonce);
    out.serverThread = std::thread([&hub, serverSock, query, &out] {
        hub.handleUpgrade(static_cast<std::uintptr_t>(serverSock), makeUpgradeRequest(query));
        net::closeSocket(serverSock);
        out.serverDone = true;
    });

    std::string head;
    if (!out.ws.readHttpHead(head) || head.find("HTTP/1.1 101") == std::string::npos) return false;
    WsFrame f;
    if (out.ws.readFrame(f) != WsClient::ReadOutcome::Frame || f.opcode != WsOpcode::Text) return false;
    const std::string& challenge = f.payload;
    if (challenge.find("\"type\":\"handshake_challenge\"") == std::string::npos) return false;
    if (challenge.find("\"server_utc_ms\":" + std::to_string(expectedUtcMs)) == std::string::npos) return false;
    const std::string serverId = jsonStringField(challenge, "server_id");
    const std::string serverNonceHex = jsonStringField(challenge, "server_nonce");
    const std::string serverMac = jsonStringField(challenge, "server_mac");
    if (serverId.empty() || serverNonceHex.size() != 32 || serverMac.size() != 64) return false;
    const CryptoBytes serverNonce = fromHex(serverNonceHex);
    const std::string expectedServerMac =
            computeMacHex(pairKey, "srv|" + serverId + "|" + nodeId + "|", clientNonce, serverNonce);
    if (serverMac != expectedServerMac) return false;
    const std::string clientMac =
            computeMacHex(pairKey, "cli|" + nodeId + "|" + serverId + "|", serverNonce, clientNonce);
    if (!out.ws.sendText("{\"type\":\"handshake_auth\",\"client_mac\":\"" + clientMac + "\"}")) return false;
    if (out.ws.readFrame(f) != WsClient::ReadOutcome::Frame || f.opcode != WsOpcode::Text) return false;
    if (f.payload.find("\"type\":\"handshake_ok\"") == std::string::npos) return false;

    CryptoBytes kc2s, ks2c;
    std::string err;
    if (!deriveAssistantSessionKeys(pairKey, clientNonce, serverNonce, kc2s, ks2c, err)) return false;
    out.session = std::make_unique<AssistantAeadSession>(
            "laptop-" + nodeId, "c2s", "s2c", kc2s, ks2c, kC2sPrefix, kS2cPrefix);
    return true;
}

struct HubState {
    AssistantWsHub hub;
    std::mutex mu;
    std::condition_variable cv;
    std::vector<std::pair<std::string, std::string>> received;

    HubState() {
        hub.setServerId("laptop");
        hub.setUtcClockForTesting([] { return kWallClock2017Ms; });
        hub.setMessageHandler([this](const std::string& node, const std::string& json) {
            {
                std::lock_guard<std::mutex> lk(mu);
                received.emplace_back(node, json);
            }
            cv.notify_all();
        });
    }

    bool waitReceived(const std::string& node, const std::string& json,
                      std::chrono::milliseconds timeout = std::chrono::milliseconds(3000)) {
        std::unique_lock<std::mutex> lk(mu);
        return cv.wait_for(lk, timeout, [&] {
            for (const auto& kv : received) {
                if (kv.first == node && kv.second == json) return true;
            }
            return false;
        });
    }
};

struct RawResp {
    bool connected = false;
    int status = 0;
    std::string headers;
    std::string body;

    std::string header(const std::string& lowerName) const {
        std::string lower = headers;
        for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        const auto p = lower.find("\r\n" + lowerName + ":");
        if (p == std::string::npos) return {};
        const auto start = p + lowerName.size() + 3;
        const auto end = headers.find("\r\n", start);
        return headers.substr(start, end == std::string::npos ? std::string::npos : end - start);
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

std::filesystem::path freshDir(const std::wstring& name) {
    const auto base = std::filesystem::temp_directory_path() / L"rk3288_opencv_assistant_e2e_tests" / name;
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(base, ec);
    return base;
}

const TodoItem* findTodo(const std::vector<TodoItem>& todos, const std::string& id) {
    for (const auto& t : todos) {
        if (t.todoId == id) return &t;
    }
    return nullptr;
}

}  // namespace

// 闭环 1 + 4 + 5：死纽扣电池墙钟停在 2017 仍完成双向 PSK 握手；AEAD 广播推送天气/节假日/PIN/策略；
// 重放同一加密序号立即断连，另一节点不受影响。
TEST(AssistantE2E, HandshakePushAndReplayRejectUnderWallClock2017) {
    ASSERT_TRUE(net::ensureRuntime());
    HubState fx;
    const CryptoBytes keyA(32, 0x11);
    const CryptoBytes keyB(32, 0x22);
    fx.hub.setPairKeys({{"node_a", keyA}, {"node_b", keyB}});

    ClientNode a;
    ClientNode b;
    ASSERT_TRUE(connectNode(fx.hub, keyA, "node_a", kWallClock2017Ms, a));
    ASSERT_TRUE(connectNode(fx.hub, keyB, "node_b", kWallClock2017Ms, b));

    // 实机双机各自收到 4 类加密推送（天气/节假日/PIN/策略）。
    const std::vector<std::string> pushes = {
            "{\"type\":\"weather_cache\",\"summary\":\"12C cloudy\"}",
            "{\"type\":\"holiday_cache\",\"title\":\"New Year\"}",
            "{\"type\":\"pin_update\",\"pin_version\":2}",
            "{\"type\":\"policy_update\",\"autoLockIdleSec\":300}",
    };
    for (const auto& msg : pushes) {
        ASSERT_TRUE(fx.hub.broadcastEncrypted(msg));
        std::string plainA;
        std::string plainB;
        ASSERT_TRUE(a.receivePlain(plainA)) << msg;
        ASSERT_TRUE(b.receivePlain(plainB)) << msg;
        EXPECT_EQ(plainA, msg);
        EXPECT_EQ(plainB, msg);
    }

    // 双级 PIN 信封：2017 墙钟与手写 PBKDF2 均不受影响且明文不落盘。
    PinKdfEnvelope env;
    std::string err;
    ASSERT_TRUE(derivePinEnvelope("246810", 1, false, env, err)) << err;
    EXPECT_FALSE(env.saltB64.empty());
    EXPECT_FALSE(env.hashB64.empty());
    EXPECT_TRUE(verifyPinEnvelope("246810", env, err)) << err;
    EXPECT_FALSE(verifyPinEnvelope("000000", env, err));

    // 节点 A 上行业务帧被服务端收到后，重放同一序号帧必须立即断连（严格单调反重放）。
    std::vector<std::uint8_t> encoded;
    ASSERT_TRUE(a.sendAppMessage("{\"type\":\"hello\",\"n\":1}", encoded));
    ASSERT_TRUE(fx.waitReceived("node_a", "{\"type\":\"hello\",\"n\":1}"));
    ASSERT_TRUE(a.ws.sendBinary(std::string(encoded.begin(), encoded.end())));
    WsFrame f;
    bool closed = false;
    for (int i = 0; i < 4; ++i) {
        const auto out = a.ws.readFrame(f);
        if (out != WsClient::ReadOutcome::Frame) {
            closed = (out == WsClient::ReadOutcome::Closed);
            break;
        }
    }
    EXPECT_TRUE(closed) << "重放/重复序号必须断开连接";

    // 节点 B 仍在线且可继续收到广播。
    ASSERT_EQ(fx.hub.broadcastEncrypted("{\"type\":\"after_replay\"}"), 1u);
    std::string plainB;
    ASSERT_TRUE(b.receivePlain(plainB));
    EXPECT_EQ(plainB, "{\"type\":\"after_replay\"}");
    const auto snaps = fx.hub.getNodeConnectionSnapshots();
    ASSERT_EQ(snaps.size(), 1u);
    EXPECT_EQ(snaps[0].nodeId, "node_b");
    a.close();
    b.close();
}

// 闭环 2：模拟笔记本断线后双机离线修改同一待办，经 P2P 合并生成 `[冲突副本]`；
// 笔记本重连后收拢快照不丢任何一方内容，并原子落盘可重载。
TEST(AssistantE2E, OfflineP2PConflictCopyAndLaptopReconnectMerge) {
    const auto dir = freshDir(L"p2p_conflict");
    AssistantStore laptop(dir / L"laptop.json");
    AssistantStore nodeA(dir / L"node_a.json");
    AssistantStore nodeB(dir / L"node_b.json");
    std::string err;

    TodoItem base;
    base.todoId = "todo-e2e";
    base.title = "基线待办";
    base.lastWriter = "laptop";
    TodoItem saved;
    ASSERT_TRUE(laptop.upsertLocalTodo(base, saved, &err)) << err;
    ASSERT_EQ(saved.docRev, 1u);
    ASSERT_TRUE(laptop.saveAtomic(&err)) << err;

    // 初始同步到双机（未知 todoId 直接插入）。
    TodoItem none;
    ASSERT_TRUE(nodeA.mergeRemoteTodo(saved, 0, none, &err)) << err;
    ASSERT_TRUE(nodeB.mergeRemoteTodo(saved, 0, none, &err)) << err;

    // 笔记本断线：A、B 离线基于 rev1 各自修改同一待办。
    TodoItem aEdit;
    ASSERT_TRUE(nodeA.getTodo("todo-e2e", aEdit));
    aEdit.title = "node_a 离线修改";
    aEdit.lastWriter = "node_a";
    TodoItem aSaved;
    ASSERT_TRUE(nodeA.upsertLocalTodo(aEdit, aSaved, &err)) << err;
    ASSERT_EQ(aSaved.docRev, 2u);

    TodoItem bEdit;
    ASSERT_TRUE(nodeB.getTodo("todo-e2e", bEdit));
    bEdit.title = "node_b 离线修改";
    bEdit.lastWriter = "node_b";
    TodoItem bSaved;
    ASSERT_TRUE(nodeB.upsertLocalTodo(bEdit, bSaved, &err)) << err;
    ASSERT_EQ(bSaved.docRev, 2u);

    // 双机 P2P 互通：确定性优先级 node_a > node_b，败方克隆为 `[冲突副本]`。
    TodoItem conflictA;
    ASSERT_TRUE(nodeA.mergeRemoteTodo(bSaved, 1, conflictA, &err)) << err;
    ASSERT_FALSE(conflictA.todoId.empty());
    EXPECT_TRUE(conflictA.isConflictCopy);
    EXPECT_EQ(conflictA.title.rfind("[冲突副本] ", 0), 0u);
    EXPECT_NE(conflictA.title.find("node_b 离线修改"), std::string::npos);

    TodoItem winnerA;
    ASSERT_TRUE(nodeA.getTodo("todo-e2e", winnerA));
    EXPECT_EQ(winnerA.title, "node_a 离线修改");
    EXPECT_EQ(winnerA.docRev, 3u);

    TodoItem conflictB;
    ASSERT_TRUE(nodeB.mergeRemoteTodo(aSaved, 1, conflictB, &err)) << err;
    ASSERT_FALSE(conflictB.todoId.empty());
    EXPECT_TRUE(conflictB.isConflictCopy);
    EXPECT_NE(conflictB.title.find("node_b 离线修改"), std::string::npos);
    TodoItem winnerB;
    ASSERT_TRUE(nodeB.getTodo("todo-e2e", winnerB));
    EXPECT_EQ(winnerB.title, "node_a 离线修改");
    EXPECT_EQ(winnerB.lastWriter, "node_a");

    // 笔记本重连收拢：快进接收 node_a 胜方 + 引入冲突副本。
    TodoItem laptopConflict;
    ASSERT_TRUE(laptop.mergeRemoteTodo(winnerA, 1, laptopConflict, &err)) << err;
    EXPECT_TRUE(laptopConflict.todoId.empty());
    ASSERT_TRUE(laptop.mergeRemoteTodo(conflictA, 0, laptopConflict, &err)) << err;
    EXPECT_TRUE(laptopConflict.todoId.empty());

    const auto merged = laptop.listTodos(false);
    ASSERT_EQ(merged.size(), 2u) << "胜方主版本与 `[冲突副本]` 必须同时保留";
    const TodoItem* mainTodo = findTodo(merged, "todo-e2e");
    ASSERT_NE(mainTodo, nullptr);
    EXPECT_EQ(mainTodo->title, "node_a 离线修改");
    EXPECT_EQ(mainTodo->docRev, 3u);
    bool sawConflictCopy = false;
    for (const auto& t : merged) {
        if (t.isConflictCopy) {
            sawConflictCopy = t.title.find("node_b 离线修改") != std::string::npos;
        }
    }
    EXPECT_TRUE(sawConflictCopy);

    ASSERT_TRUE(laptop.saveAtomic(&err)) << err;
    AssistantStore reloaded(dir / L"laptop.json");
    ASSERT_TRUE(reloaded.load(&err)) << err;
    EXPECT_EQ(reloaded.listTodos(false).size(), 2u);
}

// 闭环 3 + 4：真实回环 HTTP + WS 枢纽：L0 抓笔记本帧/事件与公开信息流；L1 推自定义卡片与单向远程上锁；
// Admin 仅下发 PIN/策略信封（明文不随帧外泄）；L0/L1 越权与 L2 敏感路由全部拒接。
TEST(AssistantE2E, HttpScopesFeedCardRemoteLockAndL2Denied) {
    EnvGuard legacyClear("RK_WCFR_HTTP_AUTH_TOKEN", nullptr);
    EnvGuard primary("VF_SERVICE_HTTP_AUTH_TOKEN", "admin-e2e-token");
    ASSERT_TRUE(net::ensureRuntime());
    const auto dir = freshDir(L"http_e2e");
    AssistantStore store(dir / L"assistant_store.json");
    EventLogger events;
    ASSERT_TRUE(events.open(dir / L"events"));
    ScopedTokenRegistry tokens(dir / L"tokens.txt");
    HubState hubFx;
    const CryptoBytes keyA(32, 0x33);
    hubFx.hub.setPairKeys({{"node_a", keyA}});

    // 预置公开卡片（天气/节假日）供 L0 feed 读取。
    std::string err;
    FeedCardEnvelope weather;
    weather.cardId = "weather:e2e";
    weather.cardType = "weather";
    weather.source = "builtin.weather";
    weather.visibility = "public_lockscreen";
    weather.docRev = 1;
    weather.title = "今日天气";
    weather.summary = "12C cloudy";
    weather.payloadJson = "{}";
    ASSERT_TRUE(store.upsertCard(weather, &err)) << err;
    FeedCardEnvelope holiday;
    holiday.cardId = "holiday:2026";
    holiday.cardType = "holiday";
    holiday.source = "builtin.holiday";
    holiday.visibility = "public_lockscreen";
    holiday.docRev = 1;
    holiday.title = "2026 节假日";
    holiday.summary = "今日休息";
    holiday.payloadJson = "{}";
    ASSERT_TRUE(store.upsertCard(holiday, &err)) << err;

    // 真实节点 A 先接入枢纽，用于接收 PIN/策略/远程上锁加密帧。
    ClientNode nodeA;
    ASSERT_TRUE(connectNode(hubFx.hub, keyA, "node_a", kWallClock2017Ms, nodeA));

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
    server.setAssistantStore(&store);
    server.setAssistantWsHub(&hubFx.hub);
    ASSERT_TRUE(server.start(&pipe, &events, port, nullptr));

    const std::string admin = "admin-e2e-token";
    const auto issue = [&](const std::string& scope, const std::string& label) {
        const auto r = httpRequest(port, "POST", "/api/v1/assistant/tokens", admin,
                                   "{\"scope\":\"" + scope + "\",\"label\":\"" + label + "\"}");
        std::string tok;
        if (r.status == 200) {
            const JsonValue root = parseBody(r);
            const JsonValue* data = root.find("data");
            if (data) tok = jStr(*data, "token");
        }
        return tok;
    };
    const std::string l0 = issue("l0_read", "e2e-l0");
    const std::string l1 = issue("l1_write", "e2e-l1");
    ASSERT_FALSE(l0.empty());
    ASSERT_FALSE(l1.empty());

    // L0：笔记本帧 / 结构化事件 / 公开信息流 / 待办只读。
    const auto frameResp = httpRequest(port, "GET", "/api/v1/vision/frame", l0);
    ASSERT_EQ(frameResp.status, 200) << frameResp.body;
    const std::string ct = frameResp.header("content-type");
    EXPECT_NE(ct.find("image/jpeg"), std::string::npos) << ct;
    ASSERT_GE(frameResp.body.size(), 2u);
    EXPECT_EQ(static_cast<unsigned char>(frameResp.body[0]), 0xFF);
    EXPECT_EQ(static_cast<unsigned char>(frameResp.body[1]), 0xD8);

    const auto eventsResp = httpRequest(port, "GET", "/api/v1/vision/events", l0);
    ASSERT_EQ(eventsResp.status, 200) << eventsResp.body;
    EXPECT_NE(eventsResp.body.find("\"frame\""), std::string::npos) << eventsResp.body;
    EXPECT_EQ(eventsResp.body.find("personId"), std::string::npos) << "L0 事件不得泄露 personId";

    const auto feedResp = httpRequest(port, "GET", "/api/v1/assistant/feed", l0);
    ASSERT_EQ(feedResp.status, 200) << feedResp.body;
    EXPECT_NE(feedResp.body.find("今日天气"), std::string::npos) << feedResp.body;
    EXPECT_NE(feedResp.body.find("2026 节假日"), std::string::npos) << feedResp.body;

    const auto todosResp = httpRequest(port, "GET", "/api/v1/assistant/todos", l0);
    ASSERT_EQ(todosResp.status, 200) << todosResp.body;

    // L1：推自定义卡片（默认 private_unlocked，不可进公开 feed）。
    const auto cardResp = httpRequest(
            port, "POST", "/api/v1/assistant/cards", l1,
            "{\"source\":\"ai.llm\",\"card_type\":\"summary\",\"title\":\"模型日报\",\"summary\":\"私有摘要\"}");
    ASSERT_EQ(cardResp.status, 200) << cardResp.body;
    {
        const JsonValue root = parseBody(cardResp);
        const JsonValue* data = root.find("data");
        ASSERT_NE(data, nullptr);
        EXPECT_EQ(jStr(*data, "visibility"), "private_unlocked");
    }
    const auto feedAfter = httpRequest(port, "GET", "/api/v1/assistant/feed", l0);
    ASSERT_EQ(feedAfter.status, 200);
    EXPECT_EQ(feedAfter.body.find("模型日报"), std::string::npos) << "私有卡片不得出现在公开 feed";

    // Admin 下发 PIN 信封：节点收到 pin_update 且帧明文不含 PIN 明文。
    const auto pinResp = httpRequest(port, "PUT", "/api/v1/assistant/pin", admin,
                                     "{\"pin\":\"246810\",\"version\":1}");
    ASSERT_EQ(pinResp.status, 200) << pinResp.body;
    std::string pinPush;
    ASSERT_TRUE(nodeA.receivePlain(pinPush));
    EXPECT_NE(pinPush.find("\"type\":\"pin_update\""), std::string::npos) << pinPush;
    EXPECT_EQ(pinPush.find("246810"), std::string::npos) << "PIN 明文不得随帧下发";

    // Admin 下发锁屏策略：节点收到 policy_update。
    const auto policyResp = httpRequest(
            port, "PUT", "/api/v1/assistant/policy", admin,
            "{\"authorizedUserIds\":[\"owner\"],\"publicLockCardTypes\":[\"weather\",\"holiday\",\"almanac\"],"
            "\"mirrorWhitelistPackages\":[\"ph.spacedesk.beta\"],\"autoLockIdleSec\":300,\"faceLockThreshold\":0.9}");
    ASSERT_EQ(policyResp.status, 200) << policyResp.body;
    std::string policyPush;
    ASSERT_TRUE(nodeA.receivePlain(policyPush));
    EXPECT_NE(policyPush.find("\"type\":\"policy_update\""), std::string::npos) << policyPush;
    EXPECT_NE(policyPush.find("owner"), std::string::npos) << policyPush;

    // L1 单向远程上锁（不提供远程解锁）：节点收到 lock_command(action=lock)。
    const auto lockResp = httpRequest(port, "POST", "/api/v1/assistant/nodes/node_a/lock", l1, "{}");
    ASSERT_EQ(lockResp.status, 200) << lockResp.body;
    EXPECT_NE(lockResp.body.find("\"delivered\":true"), std::string::npos) << lockResp.body;
    std::string lockPush;
    ASSERT_TRUE(nodeA.receivePlain(lockPush));
    EXPECT_NE(lockPush.find("\"type\":\"lock_command\""), std::string::npos) << lockPush;
    EXPECT_NE(lockPush.find("\"action\":\"lock\""), std::string::npos) << lockPush;

    // 越权与 L2 敏感能力：L0/L1 访问 Admin 端点 403；不存在的 L2 路由 404/403 且绝不 2xx。
    for (const auto& probe : {
             std::make_tuple("GET", "/api/v1/assistant/tokens"),
             std::make_tuple("GET", "/api/v1/assistant/policy"),
             std::make_tuple("PUT", "/api/v1/assistant/pin"),
         }) {
        for (const auto& tok : {l0, l1}) {
            const auto r = httpRequest(port, std::get<0>(probe), std::get<1>(probe), tok, "{\"pin\":\"1\"}");
            ASSERT_TRUE(r.connected);
            EXPECT_EQ(r.status, 403) << std::get<1>(probe) << " -> " << r.body;
        }
    }
    for (const auto& l2Path : {
             "/api/v1/assistant/unlock",
             "/api/v1/assistant/nodes/node_a/unlock",
             "/api/v1/assistant/pin/export",
             "/api/v1/assistant/emergency-pin",
             "/api/v1/assistant/psk",
             "/api/v1/assistant/faces/export",
             "/api/v1/assistant/escape",
         }) {
        const auto r = httpRequest(port, "POST", l2Path, admin, "{}");
        ASSERT_TRUE(r.connected);
        EXPECT_TRUE(r.status == 404 || r.status == 403) << l2Path << " -> " << r.status << " " << r.body;
    }

    server.stop();
    nodeA.close();
}
