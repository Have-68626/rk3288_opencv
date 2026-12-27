#include "vf_service/AssistantWsHub.h"

#include "vf_service/AssistantWsHandshake.h"
#include "vf_service/JsonLite.h"
#include "vf_service/PlatformNet.h"
#include "vf_service/WebSocketCodec.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <string_view>
#include <utility>

namespace vf_service {

struct AssistantWsHub::Connection {
    std::string nodeId;
    net::Socket sock = net::kInvalidSocket;
    mutable std::mutex txMu;
    std::unique_ptr<AssistantAeadSession> session;
    std::atomic<bool> connected{true};
    std::atomic<bool> handshakeComplete{false};
    std::atomic<std::uint64_t> lastTxSeq{0};
    std::atomic<std::uint64_t> lastRxSeq{0};
};

namespace {

enum class RecvStatus { Data, Closed, Timeout, Error };

RecvStatus recvChunk(net::Socket s, char* buf, int cap, int& nOut) {
    nOut = 0;
    const int r = ::recv(s, buf, cap, 0);
    if (r > 0) {
        nOut = r;
        return RecvStatus::Data;
    }
    if (r == 0) return RecvStatus::Closed;
    const int e = net::lastError();
#ifdef _WIN32
    if (e == WSAETIMEDOUT || e == WSAEWOULDBLOCK) return RecvStatus::Timeout;
#else
    if (e == EAGAIN || e == EWOULDBLOCK || e == ETIMEDOUT || e == EINTR) return RecvStatus::Timeout;
#endif
    return RecvStatus::Error;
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

bool sendWsFrame(net::Socket s, WsOpcode opcode, std::string_view payload) {
    const auto bytes = WebSocketCodec::encodeFrame(opcode, payload, false);
    if (bytes.empty()) return false;
    return sendAll(s, bytes.data(), bytes.size());
}

bool sendCloseFrame(net::Socket s, std::uint16_t code) {
    std::string payload;
    payload.push_back(static_cast<char>((code >> 8) & 0xFF));
    payload.push_back(static_cast<char>(code & 0xFF));
    return sendWsFrame(s, WsOpcode::Close, payload);
}

enum class FrameRead { Ok, Closed, Error };

FrameRead readNextFrame(net::Socket s, std::string& buffer, WsFrame& frameOut, bool allowTimeoutRetry) {
    for (;;) {
        std::size_t consumed = 0;
        const auto st = WebSocketCodec::tryDecodeFrame(buffer, frameOut, consumed);
        if (st == WsDecodeStatus::Ok) {
            buffer.erase(0, consumed);
            return FrameRead::Ok;
        }
        if (st == WsDecodeStatus::ProtocolError) return FrameRead::Error;
        char tmp[4096];
        int n = 0;
        const auto rs = recvChunk(s, tmp, static_cast<int>(sizeof(tmp)), n);
        if (rs == RecvStatus::Data) {
            buffer.append(tmp, tmp + n);
            continue;
        }
        if (rs == RecvStatus::Timeout && allowTimeoutRetry) continue;
        if (rs == RecvStatus::Closed) return FrameRead::Closed;
        return FrameRead::Error;
    }
}

std::string toLowerCopy(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trimCopy(std::string s) {
    auto isSpace = [](char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; };
    while (!s.empty() && isSpace(s.front())) s.erase(s.begin());
    while (!s.empty() && isSpace(s.back())) s.pop_back();
    return s;
}

std::string headerValue(const HttpFacesServer::HttpRequest& req, const char* lowerName) {
    for (const auto& kv : req.headers) {
        if (kv.first == lowerName) return kv.second;
    }
    return {};
}

bool headerHasToken(const std::string& headerVal, const char* tokenLower) {
    std::size_t pos = 0;
    while (pos <= headerVal.size()) {
        const auto comma = headerVal.find(',', pos);
        const std::string part = toLowerCopy(
            trimCopy(comma == std::string::npos ? headerVal.substr(pos) : headerVal.substr(pos, comma - pos)));
        if (part == tokenLower) return true;
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return false;
}

const char* statusText(int status) {
    switch (status) {
        case 400: return "Bad Request";
        case 403: return "Forbidden";
        case 405: return "Method Not Allowed";
        case 429: return "Too Many Requests";
        case 500: return "Internal Server Error";
        default: return "Bad Request";
    }
}

void writeHttpError(net::Socket s, int status, const std::string& code) {
    const std::string body = "{\"error\":{\"code\":\"" + code + "\"}}";
    const std::string resp = "HTTP/1.1 " + std::to_string(status) + " " + statusText(status) +
                             "\r\nContent-Type: application/json; charset=utf-8\r\nContent-Length: " +
                             std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
    (void)sendAll(s, resp.data(), resp.size());
}

// R-03：预认证名额 RAII 守卫。名额在构造前经 CAS 占用；任何退出路径（含提前 return）都在
// 析构时归还，握手成功后调用 release() 提前释放（已认证长连接不占配额）。
struct PendingHandshakeGuard {
    std::atomic<int>& counter;
    bool armed = false;
    PendingHandshakeGuard(std::atomic<int>& c, bool acquired) : counter(c), armed(acquired) {}
    ~PendingHandshakeGuard() {
        if (armed) counter.fetch_sub(1, std::memory_order_acq_rel);
    }
    void release() {
        if (armed) {
            armed = false;
            counter.fetch_sub(1, std::memory_order_acq_rel);
        }
    }
    PendingHandshakeGuard(const PendingHandshakeGuard&) = delete;
    PendingHandshakeGuard& operator=(const PendingHandshakeGuard&) = delete;
};

std::uint64_t readBe64(const char* p) {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v = (v << 8) | static_cast<std::uint8_t>(p[i]);
    }
    return v;
}

}  // namespace

AssistantWsHub::AssistantWsHub() = default;
AssistantWsHub::~AssistantWsHub() = default;

void AssistantWsHub::setServerId(std::string serverId) {
    std::lock_guard<std::mutex> lk(mu_);
    serverId_ = std::move(serverId);
}

void AssistantWsHub::setPairKeys(std::vector<PeerConfig> peers) {
    std::lock_guard<std::mutex> lk(mu_);
    pairKeys_.clear();
    for (auto& peer : peers) {
        if (peer.pairKey32.size() != 32 || peer.nodeId.empty()) continue;
        std::string id = std::move(peer.nodeId);
        pairKeys_[id] = std::move(peer.pairKey32);
    }
}

void AssistantWsHub::setMessageHandler(MessageHandler handler) {
    std::lock_guard<std::mutex> lk(mu_);
    messageHandler_ = std::move(handler);
}

void AssistantWsHub::setUtcClockForTesting(std::function<std::uint64_t()> clock) {
    std::lock_guard<std::mutex> lk(mu_);
    utcClock_ = std::move(clock);
}

std::uint64_t AssistantWsHub::utcNowMs() const {
    std::function<std::uint64_t()> clock;
    {
        std::lock_guard<std::mutex> lk(mu_);
        clock = utcClock_;
    }
    if (clock) return clock();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count());
}

std::shared_ptr<AssistantWsHub::Connection> AssistantWsHub::findConnection(const std::string& nodeId) const {
    std::lock_guard<std::mutex> lk(mu_);
    const auto it = connections_.find(nodeId);
    if (it == connections_.end()) return nullptr;
    return it->second;
}

void AssistantWsHub::removeConnection(const std::string& nodeId, const std::shared_ptr<Connection>& conn) {
    std::lock_guard<std::mutex> lk(mu_);
    const auto it = connections_.find(nodeId);
    if (it != connections_.end() && it->second == conn) connections_.erase(it);
}

void AssistantWsHub::handleUpgrade(std::uintptr_t socketFd, const HttpFacesServer::HttpRequest& req) {
    const net::Socket s = static_cast<net::Socket>(socketFd);
    if (req.method != "GET") {
        writeHttpError(s, 405, "method_not_allowed");
        return;
    }
    if (toLowerCopy(headerValue(req, "upgrade")) != "websocket" ||
        !headerHasToken(headerValue(req, "connection"), "upgrade")) {
        writeHttpError(s, 400, "upgrade_required");
        return;
    }
    if (headerValue(req, "sec-websocket-version") != "13") {
        writeHttpError(s, 400, "unsupported_ws_version");
        return;
    }
    const std::string wsKey = headerValue(req, "sec-websocket-key");
    if (wsKey.empty()) {
        writeHttpError(s, 400, "missing_ws_key");
        return;
    }

    std::string nodeId;
    CryptoBytes clientNonce;
    std::string err;
    if (!AssistantWsHandshake::parseUpgradeQuery(req.query, nodeId, clientNonce, err)) {
        writeHttpError(s, 400, err);
        return;
    }

    std::string serverId;
    CryptoBytes pairKey;
    {
        std::lock_guard<std::mutex> lk(mu_);
        serverId = serverId_;
        const auto it = pairKeys_.find(nodeId);
        if (it == pairKeys_.end()) {
            writeHttpError(s, 403, "unknown_node");
            return;
        }
        pairKey = it->second;
    }

    // R-03（auth-model.md §9.5）：在发送 101 之前占用预认证名额；超限直接 429，不发 101。
    bool acquired = false;
    {
        int cur = pendingHandshakes_.load(std::memory_order_relaxed);
        while (cur < kMaxPendingHandshakes) {
            if (pendingHandshakes_.compare_exchange_weak(cur, cur + 1, std::memory_order_acq_rel)) {
                acquired = true;
                break;
            }
        }
    }
    if (!acquired) {
        writeHttpError(s, 429, "too_many_pending_handshakes");
        return;
    }
    PendingHandshakeGuard pendingGuard(pendingHandshakes_, true);

    const std::string accept = WebSocketCodec::computeAcceptKey(wsKey);
    if (accept.empty()) {
        writeHttpError(s, 500, "accept_key_failed");
        return;
    }
    const std::string switching = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                                  "Connection: Upgrade\r\nSec-WebSocket-Accept: " + accept + "\r\n\r\n";
    if (!sendAll(s, switching.data(), switching.size())) return;

    CryptoBytes serverNonce;
    if (!randomBytes(16, serverNonce, err)) return;
    std::string challenge;
    if (!AssistantWsHandshake::serverRespond(serverId, nodeId, pairKey, clientNonce, serverNonce, utcNowMs(),
                                             challenge, err)) {
        return;
    }
    if (!sendWsFrame(s, WsOpcode::Text, challenge)) return;

    // 握手完成前只接受带掩码的单个 Text 帧 {"type":"handshake_auth","client_mac":"..."}；
    // 其余任何帧（含业务二进制帧）立即断开。
    std::string buffer;
    WsFrame authFrame;
    const auto authRead = readNextFrame(s, buffer, authFrame, /*allowTimeoutRetry=*/false);
    if (authRead != FrameRead::Ok) return;
    if (!authFrame.masked || !authFrame.fin || authFrame.opcode != WsOpcode::Text) {
        (void)sendCloseFrame(s, 1002);
        return;
    }
    // R-15：握手帧严格 JSON 解析：必须是对象，顶层 type 严格等于 "handshake_auth"，
    // client_mac 必须是字符串（十六进制校验仍由 AssistantWsHandshake 负责）。
    JsonValue authDoc;
    std::string parseErr;
    if (!parseJson(authFrame.payload, authDoc, parseErr) || !authDoc.isObject()) {
        (void)sendCloseFrame(s, 1002);
        return;
    }
    const JsonValue* typeField = authDoc.find("type");
    const JsonValue* macField = authDoc.find("client_mac");
    if (!typeField || !typeField->isString() || typeField->s != "handshake_auth" ||
        !macField || !macField->isString()) {
        (void)sendCloseFrame(s, 1002);
        return;
    }
    const std::string clientMacHex = macField->s;
    if (!AssistantWsHandshake::serverVerifyClientMac(pairKey, serverId, nodeId, clientNonce, serverNonce,
                                                     clientMacHex, err)) {
        (void)sendCloseFrame(s, 1008);
        return;
    }
    // 认证完成：不再计入预认证名额。
    pendingGuard.release();

    CryptoBytes kc2s;
    CryptoBytes ks2c;
    if (!deriveAssistantSessionKeys(pairKey, clientNonce, serverNonce, kc2s, ks2c, err)) return;
    const std::string pairId = serverId + "-" + nodeId;
    auto session = std::make_unique<AssistantAeadSession>(
        pairId, kAssistantDirectionS2c, kAssistantDirectionC2s, ks2c, kc2s,
        std::array<std::uint8_t, 4>{kAssistantS2cNoncePrefix[0], kAssistantS2cNoncePrefix[1],
                                    kAssistantS2cNoncePrefix[2], kAssistantS2cNoncePrefix[3]},
        std::array<std::uint8_t, 4>{kAssistantC2sNoncePrefix[0], kAssistantC2sNoncePrefix[1],
                                    kAssistantC2sNoncePrefix[2], kAssistantC2sNoncePrefix[3]});

    auto conn = std::make_shared<Connection>();
    conn->nodeId = nodeId;
    conn->sock = s;
    conn->session = std::move(session);
    conn->handshakeComplete = true;
    // R-04：断开状态必须在 conn->txMu 内与 sendEncryptedToNode 的发送临界区互斥，
    // 确保返回后调用方关闭 fd 时不会有在途/后续 send 复用该 fd。
    auto markDisconnected = [](const std::shared_ptr<Connection>& c) {
        std::lock_guard<std::mutex> tx(c->txMu);
        c->connected = false;
    };
    {
        std::shared_ptr<Connection> old;
        {
            std::lock_guard<std::mutex> lk(mu_);
            const auto it = connections_.find(nodeId);
            if (it != connections_.end()) {
                old = it->second;
                it->second = conn;
            } else {
                connections_[nodeId] = conn;
            }
        }
        if (old) {
            // 先释放 mu_ 再取 old->txMu，避免与 sendEncryptedToNode 形成锁序反转。
            markDisconnected(old);
            net::shutdownBoth(old->sock);
        }
    }

    const std::string handshakeOk = "{\"type\":\"handshake_ok\",\"protocol_version\":1,\"server_utc_ms\":" +
                                    std::to_string(utcNowMs()) + "}";
    if (!sendWsFrame(s, WsOpcode::Text, handshakeOk)) {
        markDisconnected(conn);
        removeConnection(nodeId, conn);
        return;
    }

    MessageHandler handler;
    {
        std::lock_guard<std::mutex> lk(mu_);
        handler = messageHandler_;
    }

    std::string messageBuf;
    WsOpcode messageOpcode = WsOpcode::Binary;
    bool havePartial = false;
    for (;;) {
        WsFrame f;
        const auto rd = readNextFrame(s, buffer, f, /*allowTimeoutRetry=*/true);
        if (rd != FrameRead::Ok) break;
        if (!f.masked) {
            (void)sendCloseFrame(s, 1002);
            break;
        }
        if (f.opcode == WsOpcode::Close) {
            (void)sendCloseFrame(s, 1000);
            break;
        }
        if (f.opcode == WsOpcode::Ping) {
            (void)sendWsFrame(s, WsOpcode::Pong, f.payload);
            continue;
        }
        if (f.opcode == WsOpcode::Pong) continue;

        if (f.opcode == WsOpcode::Continuation) {
            if (!havePartial) {
                (void)sendCloseFrame(s, 1002);
                break;
            }
            if (messageBuf.size() + f.payload.size() > kMaxWsFramePayload) {
                (void)sendCloseFrame(s, 1009);
                break;
            }
            messageBuf += f.payload;
        } else {
            if (havePartial) {
                (void)sendCloseFrame(s, 1002);
                break;
            }
            messageOpcode = f.opcode;
            messageBuf = f.payload;
            havePartial = true;
        }
        if (!f.fin) {
            havePartial = true;
            continue;
        }
        havePartial = false;
        std::string message = std::move(messageBuf);
        messageBuf.clear();
        if (messageOpcode != WsOpcode::Binary) {
            (void)sendCloseFrame(s, 1003);
            break;
        }
        if (message.size() < 8 + 16) {
            (void)sendCloseFrame(s, 1002);
            break;
        }
        const std::uint64_t seq = readBe64(message.data());
        CryptoBytes frameBytes(message.begin() + 8, message.end());
        std::string plain;
        std::string derr;
        if (!conn->session->decryptFrame(seq, frameBytes, plain, &derr)) {
            (void)sendCloseFrame(s, 1008);
            break;
        }
        conn->lastRxSeq = seq;
        if (handler) handler(nodeId, plain);
    }
    markDisconnected(conn);
    removeConnection(nodeId, conn);
}

bool AssistantWsHub::sendEncryptedToNode(const std::string& nodeId, const std::string& jsonMsg) {
    auto conn = findConnection(nodeId);
    if (!conn || !conn->connected.load()) return false;
    std::lock_guard<std::mutex> tx(conn->txMu);
    if (!conn->connected.load() || !conn->session) return false;
    std::uint64_t seq = 0;
    CryptoBytes frame;
    std::string err;
    if (!conn->session->encryptFrame(jsonMsg, seq, frame, &err)) return false;
    CryptoBytes payload;
    payload.reserve(8 + frame.size());
    for (int shift = 56; shift >= 0; shift -= 8) {
        payload.push_back(static_cast<std::uint8_t>((seq >> shift) & 0xFF));
    }
    payload.insert(payload.end(), frame.begin(), frame.end());
    const std::string_view sv(reinterpret_cast<const char*>(payload.data()), payload.size());
    const auto wsBytes = WebSocketCodec::encodeFrame(WsOpcode::Binary, sv, false);
    if (wsBytes.empty() || !sendAll(conn->sock, wsBytes.data(), wsBytes.size())) {
        conn->connected = false;
        return false;
    }
    conn->lastTxSeq = seq;
    return true;
}

std::size_t AssistantWsHub::broadcastEncrypted(const std::string& jsonMsg) {
    std::vector<std::string> nodeIds;
    {
        std::lock_guard<std::mutex> lk(mu_);
        nodeIds.reserve(connections_.size());
        for (const auto& kv : connections_) {
            if (kv.second && kv.second->connected.load()) nodeIds.push_back(kv.first);
        }
    }
    std::size_t sent = 0;
    for (const auto& id : nodeIds) {
        if (sendEncryptedToNode(id, jsonMsg)) ++sent;
    }
    return sent;
}

std::vector<AssistantWsHub::NodeConnectionSnapshot> AssistantWsHub::getNodeConnectionSnapshots() const {
    std::vector<NodeConnectionSnapshot> out;
    std::lock_guard<std::mutex> lk(mu_);
    out.reserve(connections_.size());
    for (const auto& kv : connections_) {
        NodeConnectionSnapshot snap;
        snap.nodeId = kv.first;
        if (kv.second) {
            snap.connected = kv.second->connected.load();
            snap.handshakeComplete = kv.second->handshakeComplete.load();
            snap.lastTxSeq = kv.second->lastTxSeq.load();
            snap.lastRxSeq = kv.second->lastRxSeq.load();
        }
        out.push_back(std::move(snap));
    }
    return out;
}

}  // namespace vf_service
