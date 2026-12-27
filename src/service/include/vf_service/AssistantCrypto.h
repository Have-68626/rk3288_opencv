#pragma once

// 桌面助手终端 Phase 1 服务端密码学信封（A1-2）。
// 设计规格：docs/specs/2026-12-06-assistant-terminal-phase1-design.md §5.2 与双级离线 PIN。
// 全部原语不依赖墙钟，仅由调用方提供的输入决定输出，便于跨平台（Windows BCrypt / Linux OpenSSL）
// 与 Android（Java JCA）互验固定向量。

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "vf_service/WinCrypto.h"

namespace vf_service {

using CryptoBytes = std::vector<std::uint8_t>;

// 硬底线：离线 PIN 的 PBKDF2-HMAC-SHA256 迭代轮数不得低于此值（常规与保底信封同用）。
inline constexpr std::uint32_t kMinPinPbkdf2Iterations = 210000;
inline constexpr std::uint32_t kDefaultPinPbkdf2Iterations = 210000;
// R-13：迭代上限，防止被篡改信封触发无界的 PBKDF2 计算（CPU 拒绝服务）。
inline constexpr std::uint32_t kMaxPinPbkdf2Iterations = 1000000;

// HMAC-SHA256：输出 32 字节 MAC。
bool hmacSha256(const CryptoBytes& key, const CryptoBytes& msg,
                std::array<std::uint8_t, 32>& macOut, std::string& errOut);

// HKDF-SHA256（RFC 5869）：salt 为空时取 32 字节零盐；outLen 上限 255*32。
bool hkdfSha256(const CryptoBytes& ikm, const CryptoBytes& salt, std::string_view info,
                std::size_t outLen, CryptoBytes& out, std::string& errOut);

// PBKDF2-HMAC-SHA256：iterations < kMinPinPbkdf2Iterations 时拒绝（errOut="iterations_below_minimum"）。
bool pbkdf2HmacSha256(std::string_view pin, const CryptoBytes& salt, std::uint32_t iterations,
                      std::size_t outLen, CryptoBytes& out, std::string& errOut);

// 双级离线 PIN 派生信封：KDF 参数随信封编码；明文 PIN 不落盘。
// 常规 PIN 与保底 PIN 使用各自独立信封，由 isEmergency 区分。
struct PinKdfEnvelope {
    std::uint64_t version = 0;
    std::string kdf = "pbkdf2-hmac-sha256";
    std::uint32_t iterations = kDefaultPinPbkdf2Iterations;
    std::string saltB64;
    std::string hashB64;
    bool isEmergency = false;
};

// 随机 16 字节盐 + 210,000 轮 PBKDF2 派生；派生中间缓冲在返回前擦除。
bool derivePinEnvelope(std::string_view pin, std::uint64_t version, bool isEmergency,
                       PinKdfEnvelope& out, std::string& errOut);

// 恒定时间比对；轮数低于硬底线的信封一律拒绝。临时派生缓冲在返回前擦除。
bool verifyPinEnvelope(std::string_view pin, const PinKdfEnvelope& env, std::string& errOut);

// 会话密钥派生（规格 §5.2）：salt = client_nonce || server_nonce，HKDF-SHA256 输出 (K_c2s, K_s2c)。
inline constexpr char kAssistantInfoClientToServer[] = "assistant-session-v1|client->server";
inline constexpr char kAssistantInfoServerToClient[] = "assistant-session-v1|server->client";

bool deriveAssistantSessionKeys(const CryptoBytes& pairKey32, const CryptoBytes& clientNonce16,
                                const CryptoBytes& serverNonce16, CryptoBytes& kClientToServer32,
                                CryptoBytes& kServerToClient32, std::string& errOut);

// 帧级 AEAD 会话：AES-256-GCM + 严格单调 64 位帧序号（首帧 seq=1）。
// 契约：nonce = txNoncePrefix4 || be64(seq)；AAD = direction|pairId|seq；
// frame = ciphertext || tag(16)。接收侧 seq <= lastRxSeq 或 seq == 0 一律拒绝，失败不推进序号。
class AssistantAeadSession {
public:
    AssistantAeadSession(std::string pairId, std::string txDirection, std::string rxDirection,
                         CryptoBytes txKey32, CryptoBytes rxKey32,
                         std::array<std::uint8_t, 4> txNoncePrefix,
                         std::array<std::uint8_t, 4> rxNoncePrefix);
    // R-13：析构时安全清零会话密钥（防止密钥副本随对象销毁滞留在堆中）。
    ~AssistantAeadSession();

    bool encryptFrame(std::string_view plainJson, std::uint64_t& seqOut, CryptoBytes& frameOut,
                      std::string* errOut = nullptr);
    bool decryptFrame(std::uint64_t seq, const CryptoBytes& cipherFrame, std::string& plainJsonOut,
                      std::string* errOut = nullptr);

    std::uint64_t lastTxSeq() const { return lastTxSeq_; }
    std::uint64_t lastRxSeq() const { return lastRxSeq_; }

private:
    std::string pairId_;
    std::string txDirection_;
    std::string rxDirection_;
    CryptoBytes txKey_;
    CryptoBytes rxKey_;
    std::array<std::uint8_t, 4> txNoncePrefix_;
    std::array<std::uint8_t, 4> rxNoncePrefix_;
    std::uint64_t lastTxSeq_ = 0;
    std::uint64_t lastRxSeq_ = 0;
};

}  // namespace vf_service
