#pragma once


#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace vf_service {

// Base64（使用 Windows Crypt32 实现）
bool base64Encode(const std::vector<std::uint8_t>& bin, std::string& outB64);
bool base64Decode(std::string_view b64, std::vector<std::uint8_t>& outBin);

// DPAPI：用于保护 AES 主密钥（避免密钥明文落盘）
// - 选择 DPAPI 的原因：无需自带证书/密钥管理，默认绑定到当前用户或本机；
// - 坑：同一配置文件复制到另一台机器/用户会无法解密，需要在产品层面明确迁移策略。
bool dpapiProtect(const std::vector<std::uint8_t>& plain, std::vector<std::uint8_t>& protectedOut, std::string& errOut);
bool dpapiUnprotect(const std::vector<std::uint8_t>& protectedIn, std::vector<std::uint8_t>& plainOut, std::string& errOut);

// AES-256-GCM（CNG/BCrypt）
struct AesGcmCiphertext {
    std::vector<std::uint8_t> nonce;       // 建议 12 bytes
    std::vector<std::uint8_t> ciphertext;  // 与明文等长
    std::vector<std::uint8_t> tag;         // 16 bytes
};

bool aes256gcmEncrypt(const std::vector<std::uint8_t>& key32,
                      const std::vector<std::uint8_t>& plain,
                      AesGcmCiphertext& out,
                      std::string& errOut,
                      std::string_view aad = {});

// 显式 nonce 变体：供帧级确定性 nonce（会话前缀 || be64(seq)）使用；nonce 必须为 12 bytes。
bool aes256gcmEncryptWithNonce(const std::vector<std::uint8_t>& key32,
                               const std::vector<std::uint8_t>& nonce,
                               const std::vector<std::uint8_t>& plain,
                               AesGcmCiphertext& out,
                               std::string& errOut,
                               std::string_view aad = {});

bool aes256gcmDecrypt(const std::vector<std::uint8_t>& key32,
                      const AesGcmCiphertext& in,
                      std::vector<std::uint8_t>& plainOut,
                      std::string& errOut,
                      std::string_view aad = {});

// 安全随机数
bool randomBytes(std::size_t n, std::vector<std::uint8_t>& out, std::string& errOut);

#if defined(RK_ENABLE_TEST_SEAMS)
// 测试接缝（仅 RK_ENABLE_TEST_SEAMS 构建；生产不定义该宏）：固定 nonce 以便跨平台
// 对同一 AES-256-GCM 向量比对（Windows BCrypt vs Linux OpenSSL）。
bool aes256gcmSetNonceForTesting(const std::vector<std::uint8_t>& nonce);
void aes256gcmClearNonceForTesting();
#endif

}  // namespace vf_service

