#pragma once

// 笔记本侧 `/ws/assistant` 双向 WebSocket 枢纽（A1-3）。
// 每个已认证节点占一条 WS 连接（HttpFacesServer 客户端线程内同步运行 handleUpgrade）：
//   升级 → 101 → 握手挑战/校验 → handshake_ok → 加密二进制帧（seq 前缀 + AES-256-GCM 信封）。
// 握手完成前的任何非 handshake_auth 帧、重放/乱序/篡改帧、未掩码客户端帧一律断开。

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "AssistantCrypto.h"
#include "HttpFacesServer.h"

namespace vf_service {

// 会话帧方向约定（与 Task A3-2 Android 端互验）：
// 方向字符串 c2s / s2c；nonce 前缀 4 字节固定；AAD = direction|pairId|seq，pairId = server_id + "-" + client_id。
inline constexpr char kAssistantDirectionC2s[] = "c2s";
inline constexpr char kAssistantDirectionS2c[] = "s2c";
inline constexpr std::uint8_t kAssistantC2sNoncePrefix[4] = {0x00, 0x00, 0x00, 0x01};
inline constexpr std::uint8_t kAssistantS2cNoncePrefix[4] = {0x00, 0x00, 0x00, 0x02};

class AssistantWsHub {
public:
    struct PeerConfig {
        std::string nodeId;
        CryptoBytes pairKey32;
    };

    struct NodeConnectionSnapshot {
        std::string nodeId;
        bool connected = false;
        bool handshakeComplete = false;
        std::uint64_t lastTxSeq = 0;
        std::uint64_t lastRxSeq = 0;
    };

    using MessageHandler = std::function<void(const std::string& nodeId, const std::string& plainJson)>;

    AssistantWsHub();
    ~AssistantWsHub();

    void setServerId(std::string serverId);
    void setPairKeys(std::vector<PeerConfig> peers);
    void setMessageHandler(MessageHandler handler);
    // 测试接缝：注入权威 server_utc_ms 来源（默认 system_clock 毫秒，仅作显示锚点数据）。
    void setUtcClockForTesting(std::function<std::uint64_t()> clock);

    // 接管已升级的 socket（返回即由调用方关闭）；阻塞运行至连接关闭或协议错误。
    void handleUpgrade(std::uintptr_t socketFd, const HttpFacesServer::HttpRequest& req);

    // R-03（auth-model.md §9.5）：预认证阶段（已进入握手但尚未完成 handshake_auth 校验）的
    // 并发连接上限；超限在发送 101 之前返回 429 too_many_pending_handshakes。
    static constexpr int kMaxPendingHandshakes = 8;

    bool sendEncryptedToNode(const std::string& nodeId, const std::string& jsonMsg);
    std::size_t broadcastEncrypted(const std::string& jsonMsg);
    std::vector<NodeConnectionSnapshot> getNodeConnectionSnapshots() const;

private:
    struct Connection;

    std::shared_ptr<Connection> findConnection(const std::string& nodeId) const;
    void removeConnection(const std::string& nodeId, const std::shared_ptr<Connection>& conn);
    std::uint64_t utcNowMs() const;

    mutable std::mutex mu_;
    std::string serverId_ = "laptop";
    std::unordered_map<std::string, CryptoBytes> pairKeys_;
    std::unordered_map<std::string, std::shared_ptr<Connection>> connections_;
    MessageHandler messageHandler_;
    std::function<std::uint64_t()> utcClock_;
    // R-03：处于预认证阶段的连接数（见 kMaxPendingHandshakes）。
    std::atomic<int> pendingHandshakes_{0};
};

}  // namespace vf_service
