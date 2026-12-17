#pragma once

// 三对节点无墙钟双向 PSK 握手原语（A1-3，设计规格 §5.2）。
// 契约（供 Task A3-2 Android 端字节级互通）：
// - 升级查询串：node_id=<client_id>&client_nonce=<32 位十六进制>（client_nonce 为 16 字节原文）
// - server_mac = HMAC-SHA256(K_pair, "srv|" || server_id || "|" || client_id || "|"
//                              || client_nonce_16B || "|" || server_nonce_16B)
// - client_mac = HMAC-SHA256(K_pair, "cli|" || client_id || "|" || server_id || "|"
//                              || server_nonce_16B || "|" || client_nonce_16B)
// 线上 JSON 以十六进制小写传输 nonce（32 字符）与 mac（64 字符）；全程不校验墙钟。

#include <cstdint>
#include <string>
#include <string_view>

#include "AssistantCrypto.h"

namespace vf_service {

class AssistantWsHandshake {
public:
    // 解析升级查询串中的 node_id（[A-Za-z0-9_.-]{1,64}）与 client_nonce（32 位十六进制）。
    static bool parseUpgradeQuery(std::string_view query, std::string& nodeIdOut,
                                  CryptoBytes& clientNonce16Out, std::string& errOut);

    // 步骤 2：计算 server_mac 并输出握手挑战 JSON 文本帧：
    // {"type":"handshake_challenge","protocol_version":1,"server_id":"...","client_id":"...",
    //  "server_nonce":"<hex32>","server_mac":"<hex64>","server_utc_ms":<uint64>}
    static bool serverRespond(const std::string& serverId, const std::string& clientId,
                              const CryptoBytes& pairKey32, const CryptoBytes& clientNonce16,
                              const CryptoBytes& serverNonce16, std::uint64_t serverUtcMs,
                              std::string& challengeJsonOut, std::string& errOut);

    // 步骤 4：恒定时间校验 client_mac 十六进制串。
    static bool serverVerifyClientMac(const CryptoBytes& pairKey32, const std::string& serverId,
                                      const std::string& clientId, const CryptoBytes& clientNonce16,
                                      const CryptoBytes& serverNonce16, std::string_view clientMacHex,
                                      std::string& errOut);

    static std::string toHexLower(const std::uint8_t* data, std::size_t n);
    static bool fromHex(const std::string& hex, CryptoBytes& out);
};

}  // namespace vf_service
