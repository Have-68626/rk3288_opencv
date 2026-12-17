// A1-3：笔记本原生 RFC 6455 双向 WebSocket 引擎与三对 PSK 无墙钟握手。
// 协议契约（供 Task A3-2 Android 端字节级互通，见 AssistantWsHandshake.h）：
// - 升级查询：node_id=<client_id>&client_nonce=<32 位十六进制>（16 字节原文）
// - server_mac = HMAC-SHA256(K_pair, "srv|" || server_id || "|" || client_id || "|" || client_nonce_16B || "|" || server_nonce_16B)
// - client_mac = HMAC-SHA256(K_pair, "cli|" || client_id || "|" || server_id || "|" || server_nonce_16B || "|" || client_nonce_16B)
// - 握手后业务帧为 WS 二进制帧，负载 = be64(seq) || AssistantAeadSession::frame（密文||tag）；
//   方向 c2s/s2c，pairId = server_id + "-" + client_id，nonce 前缀 c2s={0,0,0,1}、s2c={0,0,0,2}。

#include "vf_service/WebSocketCodec.h"
#include "vf_service/AssistantWsHandshake.h"
#include "vf_service/AssistantWsHub.h"
#include "vf_service/AssistantCrypto.h"
#include "vf_service/HttpFacesServer.h"
#include "vf_service/PlatformNet.h"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace vf_service;

namespace {

constexpr std::array<std::uint8_t, 4> kClientToServerPrefix = {0x00, 0x00, 0x00, 0x01};
constexpr std::array<std::uint8_t, 4> kServerToClientPrefix = {0x00, 0x00, 0x00, 0x02};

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

bool jsonNumberPresent(const std::string& json, const std::string& key, std::uint64_t expected) {
    return json.find("\"" + key + "\":" + std::to_string(expected)) != std::string::npos;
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

std::string serverMacHex(const CryptoBytes& pairKey, const std::string& serverId, const std::string& clientId,
                         const CryptoBytes& clientNonce, const CryptoBytes& serverNonce) {
    return computeMacHex(pairKey, "srv|" + serverId + "|" + clientId + "|", clientNonce, serverNonce);
}

std::string clientMacHex(const CryptoBytes& pairKey, const std::string& serverId, const std::string& clientId,
                         const CryptoBytes& clientNonce, const CryptoBytes& serverNonce) {
    return computeMacHex(pairKey, "cli|" + clientId + "|" + serverId + "|", serverNonce, clientNonce);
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

bool sendAll(net::Socket s, const void* data, std::size_t n) {
    const char* p = static_cast<const char*>(data);
    std::size_t left = n;
    while (left > 0) {
        const auto w = net::sendSome(s, p, left);
        if (w <= 0) return false;
        p += w;
        left -= static_cast<std::size_t>(w);
    }
    return true;
}

bool sendBytes(net::Socket s, const std::vector<std::uint8_t>& bytes) {
    return sendAll(s, bytes.data(), bytes.size());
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

bool connectLoopback(int port, net::Socket& outSock) {
    net::Socket s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == net::kInvalidSocket) return false;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<unsigned short>(port));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
        net::closeSocket(s);
        return false;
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
    outSock = s;
    return true;
}

// 测试客户端：维护读缓冲，区分 Frame / Closed / Error（超时归 Error，避免把“未断开”误判为断开）。
struct WsTestClient {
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
    bool sendClose(std::uint16_t code = 1000) {
        std::string payload;
        payload.push_back(static_cast<char>((code >> 8) & 0xFF));
        payload.push_back(static_cast<char>(code & 0xFF));
        return sendBytes(sock, WebSocketCodec::encodeFrame(WsOpcode::Close, payload, true));
    }
    bool sendPing(const std::string& payload) {
        return sendBytes(sock, WebSocketCodec::encodeFrame(WsOpcode::Ping, payload, true));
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

// 读取并校验 challenge 帧，返回 server_nonce 字节；失败时返回 false。
bool expectChallenge(WsTestClient& c, const CryptoBytes& pairKey, const std::string& clientId,
                     const CryptoBytes& clientNonce, const std::uint64_t expectedUtcMs,
                     CryptoBytes& serverNonceOut, std::string& challengeJsonOut) {
    WsFrame f;
    if (c.readFrame(f) != WsTestClient::ReadOutcome::Frame) return false;
    if (f.opcode != WsOpcode::Text || f.masked) return false;
    challengeJsonOut = f.payload;
    if (challengeJsonOut.find("\"type\":\"handshake_challenge\"") == std::string::npos) return false;
    if (challengeJsonOut.find("\"protocol_version\":1") == std::string::npos) return false;
    if (!jsonNumberPresent(challengeJsonOut, "server_utc_ms", expectedUtcMs)) return false;
    const std::string serverId = jsonStringField(challengeJsonOut, "server_id");
    const std::string serverNonceHex = jsonStringField(challengeJsonOut, "server_nonce");
    const std::string serverMac = jsonStringField(challengeJsonOut, "server_mac");
    if (serverId.empty() || serverNonceHex.size() != 32 || serverMac.size() != 64) return false;
    serverNonceOut = fromHex(serverNonceHex);
    if (serverNonceOut.size() != 16) return false;
    return serverMac == serverMacHex(pairKey, serverId, clientId, clientNonce, serverNonceOut);
}

struct HubFixture {
    AssistantWsHub hub;
    std::mutex mu;
    std::condition_variable cv;
    std::vector<std::pair<std::string, std::string>> received;

    explicit HubFixture(const CryptoBytes& pairKey, const std::string& nodeId = "node_a") {
        hub.setServerId("laptop");
        hub.setPairKeys({{nodeId, pairKey}});
        hub.setUtcClockForTesting([] { return 1700000000000ull; });
        hub.setMessageHandler([this](const std::string& node, const std::string& json) {
            {
                std::lock_guard<std::mutex> lk(mu);
                received.emplace_back(node, json);
            }
            cv.notify_all();
        });
    }

    bool waitReceived(const std::string& expectedJson, std::chrono::milliseconds timeout = std::chrono::milliseconds(3000)) {
        std::unique_lock<std::mutex> lk(mu);
        return cv.wait_for(lk, timeout, [&] {
            for (const auto& kv : received) {
                if (kv.second == expectedJson) return true;
            }
            return false;
        });
    }
};

}  // namespace

// RFC 6455 §1.3 官方 Accept-Key 向量、掩码/非掩码帧往返、126/127 扩展长度、半包与 1 MiB 上限拒绝。
TEST(AssistantWs, Rfc6455AcceptKeyAndMaskedFrameRoundTrip) {
    EXPECT_EQ(WebSocketCodec::computeAcceptKey("dGhlIHNhbXBsZSBub25jZQ=="),
              "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");

    const auto masked = WebSocketCodec::encodeFrame(WsOpcode::Text, "hello-ws", true);
    ASSERT_GE(masked.size(), 6u);
    ASSERT_NE(masked[1] & 0x80, 0);
    const std::string mtext(masked.begin(), masked.end());
    WsFrame f;
    std::size_t consumed = 0;
    std::string err;
    ASSERT_EQ(WebSocketCodec::tryDecodeFrame(mtext, f, consumed, &err), WsDecodeStatus::Ok) << err;
    EXPECT_EQ(consumed, masked.size());
    EXPECT_TRUE(f.fin);
    EXPECT_TRUE(f.masked);
    EXPECT_EQ(f.opcode, WsOpcode::Text);
    EXPECT_EQ(f.payload, "hello-ws");

    const std::string big130(130, 'a');
    const std::string m130 = [&] {
        const auto v = WebSocketCodec::encodeFrame(WsOpcode::Binary, big130, true);
        return std::string(v.begin(), v.end());
    }();
    ASSERT_EQ(WebSocketCodec::tryDecodeFrame(m130, f, consumed, &err), WsDecodeStatus::Ok) << err;
    EXPECT_EQ(f.payload, big130);

    const std::string big70k(70000, 'b');
    const std::string m70k = [&] {
        const auto v = WebSocketCodec::encodeFrame(WsOpcode::Binary, big70k, false);
        return std::string(v.begin(), v.end());
    }();
    ASSERT_EQ(WebSocketCodec::tryDecodeFrame(m70k, f, consumed, &err), WsDecodeStatus::Ok) << err;
    EXPECT_FALSE(f.masked);
    EXPECT_EQ(f.payload, big70k);

    EXPECT_EQ(WebSocketCodec::tryDecodeFrame(m130.substr(0, 5), f, consumed), WsDecodeStatus::NeedMore);

    // 超 1 MiB 帧头 → 协议错误（不等待负载）。
    std::string oversized;
    oversized.push_back(static_cast<char>(0x82));  // FIN | Binary
    oversized.push_back(static_cast<char>(127));   // 8 字节扩展长度
    const std::uint64_t len = kMaxWsFramePayload + 1;
    for (int i = 7; i >= 0; --i) oversized.push_back(static_cast<char>((len >> (i * 8)) & 0xFF));
    EXPECT_EQ(WebSocketCodec::tryDecodeFrame(oversized, f, consumed), WsDecodeStatus::ProtocolError);

    // 控制帧负载 > 125 → 协议错误。
    std::string badCtrl;
    badCtrl.push_back(static_cast<char>(0x89));  // FIN | Ping
    badCtrl.push_back(static_cast<char>(126));
    badCtrl.push_back(0);
    badCtrl.push_back(126);
    EXPECT_EQ(WebSocketCodec::tryDecodeFrame(badCtrl, f, consumed), WsDecodeStatus::ProtocolError);
}

// 正常完成 3 步握手进入加密会话（含双向加密帧与广播/快照）；篡改 client_mac 断开；握手前业务帧立刻断开。
TEST(AssistantWs, MutualPskHandshakeSucceedsAndRejectsTamperedMacOrPreAuthData) {
    ASSERT_TRUE(net::ensureRuntime());
    const CryptoBytes pairKey(32, 0x42);
    const CryptoBytes clientNonce = fromHex("101112131415161718191a1b1c1d1e1f");
    const std::uint64_t kUtcMs = 1700000000000ull;
    const std::string query = "node_id=node_a&client_nonce=" + toHex(clientNonce);

    // ── 正常握手 + 双向加密帧 ──────────────────────────────
    {
        HubFixture fx(pairKey);
        net::Socket serverSock = net::kInvalidSocket;
        net::Socket clientSock = net::kInvalidSocket;
        ASSERT_TRUE(makeLoopbackPair(serverSock, clientSock));
        WsTestClient c;
        c.sock = clientSock;
        std::atomic<bool> serverDone{false};
        std::thread serverThread([&] {
            fx.hub.handleUpgrade(static_cast<std::uintptr_t>(serverSock), makeUpgradeRequest(query));
            serverDone = true;
            net::closeSocket(serverSock);
        });

        std::string head;
        ASSERT_TRUE(c.readHttpHead(head)) << head;
        EXPECT_NE(head.find("HTTP/1.1 101"), std::string::npos) << head;
        EXPECT_NE(head.find("Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo="), std::string::npos) << head;

        CryptoBytes serverNonce;
        std::string challenge;
        ASSERT_TRUE(expectChallenge(c, pairKey, "node_a", clientNonce, kUtcMs, serverNonce, challenge)) << challenge;
        EXPECT_EQ(jsonStringField(challenge, "client_id"), "node_a");

        const std::string mac = clientMacHex(pairKey, "laptop", "node_a", clientNonce, serverNonce);
        ASSERT_EQ(mac.size(), 64u);
        ASSERT_TRUE(c.sendText("{\"type\":\"handshake_auth\",\"client_mac\":\"" + mac + "\"}"));

        WsFrame f;
        ASSERT_EQ(c.readFrame(f), WsTestClient::ReadOutcome::Frame);
        ASSERT_EQ(f.opcode, WsOpcode::Text);
        EXPECT_NE(f.payload.find("\"type\":\"handshake_ok\""), std::string::npos) << f.payload;
        EXPECT_NE(f.payload.find("\"protocol_version\":1"), std::string::npos) << f.payload;
        EXPECT_TRUE(jsonNumberPresent(f.payload, "server_utc_ms", kUtcMs)) << f.payload;

        CryptoBytes kc2s, ks2c;
        std::string err;
        ASSERT_TRUE(deriveAssistantSessionKeys(pairKey, clientNonce, serverNonce, kc2s, ks2c, err)) << err;
        AssistantAeadSession clientSession("laptop-node_a", "c2s", "s2c", kc2s, ks2c,
                                           kClientToServerPrefix, kServerToClientPrefix);

        std::uint64_t seq = 0;
        CryptoBytes frame;
        ASSERT_TRUE(clientSession.encryptFrame("{\"type\":\"hello\",\"n\":1}", seq, frame, &err)) << err;
        ASSERT_EQ(seq, 1u);
        const auto payload = encodeSeqPrefixed(seq, frame);
        ASSERT_TRUE(c.sendBinary(std::string(payload.begin(), payload.end())));
        ASSERT_TRUE(fx.waitReceived("{\"type\":\"hello\",\"n\":1}"));
        {
            std::lock_guard<std::mutex> lk(fx.mu);
            ASSERT_FALSE(fx.received.empty());
            EXPECT_EQ(fx.received.back().first, "node_a");
        }

        ASSERT_TRUE(fx.hub.sendEncryptedToNode("node_a", "{\"type\":\"ack\",\"n\":1}"));
        ASSERT_EQ(c.readFrame(f), WsTestClient::ReadOutcome::Frame);
        ASSERT_EQ(f.opcode, WsOpcode::Binary);
        EXPECT_FALSE(f.masked);
        std::uint64_t rxSeq = 0;
        CryptoBytes rxFrame;
        ASSERT_TRUE(decodeSeqPrefixed(f.payload, rxSeq, rxFrame));
        EXPECT_EQ(rxSeq, 1u);
        std::string plain;
        ASSERT_TRUE(clientSession.decryptFrame(rxSeq, rxFrame, plain, &err)) << err;
        EXPECT_EQ(plain, "{\"type\":\"ack\",\"n\":1}");

        EXPECT_EQ(fx.hub.broadcastEncrypted("{\"type\":\"bcast\"}"), 1u);
        ASSERT_EQ(c.readFrame(f), WsTestClient::ReadOutcome::Frame);
        ASSERT_EQ(f.opcode, WsOpcode::Binary);
        ASSERT_TRUE(decodeSeqPrefixed(f.payload, rxSeq, rxFrame));
        EXPECT_EQ(rxSeq, 2u);
        ASSERT_TRUE(clientSession.decryptFrame(rxSeq, rxFrame, plain, &err)) << err;
        EXPECT_EQ(plain, "{\"type\":\"bcast\"}");

        const auto snaps = fx.hub.getNodeConnectionSnapshots();
        ASSERT_EQ(snaps.size(), 1u);
        EXPECT_EQ(snaps[0].nodeId, "node_a");
        EXPECT_TRUE(snaps[0].connected);
        EXPECT_TRUE(snaps[0].handshakeComplete);
        EXPECT_GE(snaps[0].lastRxSeq, 1u);
        EXPECT_GE(snaps[0].lastTxSeq, 2u);

        ASSERT_TRUE(c.sendClose());
        ASSERT_EQ(c.readFrame(f), WsTestClient::ReadOutcome::Frame);
        EXPECT_EQ(f.opcode, WsOpcode::Close);
        EXPECT_EQ(c.readFrame(f), WsTestClient::ReadOutcome::Closed);
        serverThread.join();
        EXPECT_TRUE(serverDone.load());
        EXPECT_TRUE(fx.hub.getNodeConnectionSnapshots().empty());
    }

    // ── 篡改 client_mac：绝不发出 handshake_ok 并断开 ──────
    {
        HubFixture fx(pairKey);
        net::Socket serverSock = net::kInvalidSocket;
        net::Socket clientSock = net::kInvalidSocket;
        ASSERT_TRUE(makeLoopbackPair(serverSock, clientSock));
        WsTestClient c;
        c.sock = clientSock;
        std::thread serverThread([&] {
            fx.hub.handleUpgrade(static_cast<std::uintptr_t>(serverSock), makeUpgradeRequest(query));
            net::closeSocket(serverSock);
        });

        std::string head;
        ASSERT_TRUE(c.readHttpHead(head));
        CryptoBytes serverNonce;
        std::string challenge;
        ASSERT_TRUE(expectChallenge(c, pairKey, "node_a", clientNonce, kUtcMs, serverNonce, challenge)) << challenge;

        std::string badMac = clientMacHex(pairKey, "laptop", "node_a", clientNonce, serverNonce);
        ASSERT_EQ(badMac.size(), 64u);
        badMac.back() = (badMac.back() == '0') ? '1' : '0';
        ASSERT_TRUE(c.sendText("{\"type\":\"handshake_auth\",\"client_mac\":\"" + badMac + "\"}"));

        bool gotHandshakeOk = false;
        bool closed = false;
        for (int i = 0; i < 4; ++i) {
            WsFrame f;
            const auto out = c.readFrame(f);
            if (out != WsTestClient::ReadOutcome::Frame) {
                closed = (out == WsTestClient::ReadOutcome::Closed);
                break;
            }
            if (f.opcode == WsOpcode::Text && f.payload.find("handshake_ok") != std::string::npos) gotHandshakeOk = true;
        }
        EXPECT_FALSE(gotHandshakeOk);
        EXPECT_TRUE(closed);
        serverThread.join();
    }

    // ── 握手完成前直接发业务帧（二进制帧）：立刻断开 ────────
    {
        HubFixture fx(pairKey);
        net::Socket serverSock = net::kInvalidSocket;
        net::Socket clientSock = net::kInvalidSocket;
        ASSERT_TRUE(makeLoopbackPair(serverSock, clientSock));
        WsTestClient c;
        c.sock = clientSock;
        std::thread serverThread([&] {
            fx.hub.handleUpgrade(static_cast<std::uintptr_t>(serverSock), makeUpgradeRequest(query));
            net::closeSocket(serverSock);
        });

        std::string head;
        ASSERT_TRUE(c.readHttpHead(head));
        CryptoBytes serverNonce;
        std::string challenge;
        ASSERT_TRUE(expectChallenge(c, pairKey, "node_a", clientNonce, kUtcMs, serverNonce, challenge)) << challenge;

        // 不发送 handshake_auth，直接发 8 字节序号 + 伪密文的业务二进制帧。
        std::string biz(24, '\x07');
        ASSERT_TRUE(c.sendBinary(biz));

        bool gotHandshakeOk = false;
        bool closed = false;
        for (int i = 0; i < 4; ++i) {
            WsFrame f;
            const auto out = c.readFrame(f);
            if (out != WsTestClient::ReadOutcome::Frame) {
                closed = (out == WsTestClient::ReadOutcome::Closed);
                break;
            }
            if (f.opcode == WsOpcode::Text && f.payload.find("handshake_ok") != std::string::npos) gotHandshakeOk = true;
        }
        EXPECT_FALSE(gotHandshakeOk);
        EXPECT_TRUE(closed);
        serverThread.join();
    }
}

// 真实本机回环 TCP → HttpFacesServer `/ws/assistant` 升级 → 握手 → 加密 ping/pong 往返 → 优雅关闭。
TEST(AssistantWs, LoopbackEncryptedPingPongAndDisconnect) {
    ASSERT_TRUE(net::ensureRuntime());
    const int port = findFreePort();
    ASSERT_NE(port, 0);

    const CryptoBytes pairKey(32, 0x77);
    const CryptoBytes clientNonce = fromHex("202122232425262728292a2b2c2d2e2f");
    const std::uint64_t kUtcMs = 1700000000000ull;

    HubFixture fx(pairKey, "node_b");
    // 业务循环：服务端收到加密 ping 后经加密帧回 pong。
    fx.hub.setMessageHandler([&fx](const std::string& node, const std::string& json) {
        {
            std::lock_guard<std::mutex> lk(fx.mu);
            fx.received.emplace_back(node, json);
        }
        fx.cv.notify_all();
        if (json.find("\"type\":\"ping\"") != std::string::npos) {
            (void)fx.hub.sendEncryptedToNode(node, "{\"type\":\"pong\",\"n\":1}");
        }
    });

    vf_service::HttpFacesServer server;
    server.setWsAssistantSessionHandler(
        [&fx](std::uintptr_t sock, const vf_service::HttpFacesServer::HttpRequest& req) {
            fx.hub.handleUpgrade(sock, req);
        });
    ASSERT_TRUE(server.start(nullptr, nullptr, port, nullptr));

    net::Socket clientSock = net::kInvalidSocket;
    ASSERT_TRUE(connectLoopback(port, clientSock));
    WsTestClient c;
    c.sock = clientSock;

    const std::string upgrade =
        "GET /ws/assistant?node_id=node_b&client_nonce=" + toHex(clientNonce) + " HTTP/1.1\r\n"
        "Host: 127.0.0.1:" + std::to_string(port) + "\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n";
    ASSERT_TRUE(sendAll(clientSock, upgrade.data(), upgrade.size()));

    std::string head;
    ASSERT_TRUE(c.readHttpHead(head)) << head;
    EXPECT_NE(head.find("HTTP/1.1 101"), std::string::npos) << head;
    EXPECT_NE(head.find("Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo="), std::string::npos) << head;

    CryptoBytes serverNonce;
    std::string challenge;
    ASSERT_TRUE(expectChallenge(c, pairKey, "node_b", clientNonce, kUtcMs, serverNonce, challenge)) << challenge;

    const std::string mac = clientMacHex(pairKey, "laptop", "node_b", clientNonce, serverNonce);
    ASSERT_TRUE(c.sendText("{\"type\":\"handshake_auth\",\"client_mac\":\"" + mac + "\"}"));

    WsFrame f;
    ASSERT_EQ(c.readFrame(f), WsTestClient::ReadOutcome::Frame);
    ASSERT_EQ(f.opcode, WsOpcode::Text);
    ASSERT_NE(f.payload.find("\"type\":\"handshake_ok\""), std::string::npos) << f.payload;

    CryptoBytes kc2s, ks2c;
    std::string err;
    ASSERT_TRUE(deriveAssistantSessionKeys(pairKey, clientNonce, serverNonce, kc2s, ks2c, err)) << err;
    AssistantAeadSession clientSession("laptop-node_b", "c2s", "s2c", kc2s, ks2c,
                                       kClientToServerPrefix, kServerToClientPrefix);

    std::uint64_t seq = 0;
    CryptoBytes frame;
    ASSERT_TRUE(clientSession.encryptFrame("{\"type\":\"ping\",\"n\":1}", seq, frame, &err)) << err;
    ASSERT_EQ(seq, 1u);
    const auto pingPayload = encodeSeqPrefixed(seq, frame);
    ASSERT_TRUE(c.sendBinary(std::string(pingPayload.begin(), pingPayload.end())));

    ASSERT_EQ(c.readFrame(f), WsTestClient::ReadOutcome::Frame);
    ASSERT_EQ(f.opcode, WsOpcode::Binary);
    std::uint64_t rxSeq = 0;
    CryptoBytes rxFrame;
    ASSERT_TRUE(decodeSeqPrefixed(f.payload, rxSeq, rxFrame));
    EXPECT_EQ(rxSeq, 1u);
    std::string plain;
    ASSERT_TRUE(clientSession.decryptFrame(rxSeq, rxFrame, plain, &err)) << err;
    EXPECT_EQ(plain, "{\"type\":\"pong\",\"n\":1}");

    // 控制帧往返：Ping → Pong 原样负载。
    ASSERT_TRUE(c.sendPing("hb"));
    ASSERT_EQ(c.readFrame(f), WsTestClient::ReadOutcome::Frame);
    EXPECT_EQ(f.opcode, WsOpcode::Pong);
    EXPECT_EQ(f.payload, "hb");

    // 重放 seq=1：服务端必须断开（先发 Close，再关闭连接）。
    ASSERT_TRUE(c.sendBinary(std::string(pingPayload.begin(), pingPayload.end())));
    ASSERT_EQ(c.readFrame(f), WsTestClient::ReadOutcome::Frame);
    EXPECT_EQ(f.opcode, WsOpcode::Close);
    EXPECT_EQ(c.readFrame(f), WsTestClient::ReadOutcome::Closed);

    server.stop();
    net::closeSocket(clientSock);
    EXPECT_TRUE(fx.hub.getNodeConnectionSnapshots().empty());
}

// 优雅关闭路径单独覆盖：新连接完成后直接 Close 帧，服务端回 Close 并退出，HttpFacesServer 正常收尾。
TEST(AssistantWs, LoopbackHandshakeThenGracefulClose) {
    ASSERT_TRUE(net::ensureRuntime());
    const int port = findFreePort();
    ASSERT_NE(port, 0);
    const CryptoBytes pairKey(32, 0x55);
    const CryptoBytes clientNonce = fromHex("303132333435363738393a3b3c3d3e3f");
    HubFixture fx(pairKey, "node_c");
    vf_service::HttpFacesServer server;
    server.setWsAssistantSessionHandler(
        [&fx](std::uintptr_t sock, const vf_service::HttpFacesServer::HttpRequest& req) {
            fx.hub.handleUpgrade(sock, req);
        });
    ASSERT_TRUE(server.start(nullptr, nullptr, port, nullptr));

    net::Socket clientSock = net::kInvalidSocket;
    ASSERT_TRUE(connectLoopback(port, clientSock));
    WsTestClient c;
    c.sock = clientSock;
    const std::string upgrade =
        "GET /ws/assistant?node_id=node_c&client_nonce=" + toHex(clientNonce) + " HTTP/1.1\r\n"
        "Host: 127.0.0.1:" + std::to_string(port) + "\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n";
    ASSERT_TRUE(sendAll(clientSock, upgrade.data(), upgrade.size()));
    std::string head;
    ASSERT_TRUE(c.readHttpHead(head)) << head;
    CryptoBytes serverNonce;
    std::string challenge;
    ASSERT_TRUE(expectChallenge(c, pairKey, "node_c", clientNonce, 1700000000000ull, serverNonce, challenge)) << challenge;
    const std::string mac = clientMacHex(pairKey, "laptop", "node_c", clientNonce, serverNonce);
    ASSERT_TRUE(c.sendText("{\"type\":\"handshake_auth\",\"client_mac\":\"" + mac + "\"}"));
    WsFrame f;
    ASSERT_EQ(c.readFrame(f), WsTestClient::ReadOutcome::Frame);
    ASSERT_NE(f.payload.find("handshake_ok"), std::string::npos) << f.payload;

    ASSERT_TRUE(c.sendClose());
    ASSERT_EQ(c.readFrame(f), WsTestClient::ReadOutcome::Frame);
    EXPECT_EQ(f.opcode, WsOpcode::Close);
    EXPECT_EQ(c.readFrame(f), WsTestClient::ReadOutcome::Closed);

    server.stop();
    net::closeSocket(clientSock);
}
