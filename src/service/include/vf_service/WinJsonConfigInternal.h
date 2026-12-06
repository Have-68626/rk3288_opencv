#pragma once
#include "ServiceNamespaceCompat.h"  // M2-2b: rk_win 兼容别名（M2-3b 移除）


// Task 4b（P-WIN-01）：WinJsonConfig 拆分后的内部契约。
// 仅供 src/service 内部实现文件使用；**不是**公开 API，WinJsonConfig.h 的类接口不变。
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "vf_service/JsonLite.h"
#include "vf_service/WinConfig.h"
#include "vf_service/WinCrypto.h"

namespace vf_service {
namespace detail {

// 脱敏输出占位哨兵：GET 输出对敏感字段（poster.postUrl）写该字面量；回写语义 = "不修改该字段"。
inline constexpr const char* kMaskedSentinel = "***";

// ── ConfigFileOps.cpp：文件 I/O 原语 ──
bool readFileAll(const std::filesystem::path& p, std::string& out, std::string& err);
bool writeFileAll(const std::filesystem::path& p, const std::string& data, std::string& err);
bool writeKeyFile(const std::filesystem::path& p, const std::string& data, std::string& err);
bool ensureParentDir(const std::filesystem::path& p, std::string& err);
bool moveReplaceWriteThrough(const std::filesystem::path& src, const std::filesystem::path& dst, std::string& err);
bool quarantineConfigFile(const std::filesystem::path& p, std::filesystem::path& movedTo, std::string& err);

// ── ConfigCryptoCodec.cpp：敏感字段加解密与脱敏哨兵 ──
bool parseEncryptedStringObject(const JsonValue& v, AesGcmCiphertext& ct, std::string& err);
JsonValue buildEncryptedStringObject(const AesGcmCiphertext& ct, std::string& err);
bool decryptSensitiveWithLegacyFallback(const std::vector<std::uint8_t>& key,
                                        const AesGcmCiphertext& ct,
                                        std::vector<std::uint8_t>& plain,
                                        std::string& err);
void stripMaskedSentinels(JsonValue& obj);

// ── ConfigValidator.cpp：schema 前置规范化与校验 ──
bool getNumber(const JsonValue& o, const char* k, double& out);
bool getBool(const JsonValue& o, const char* k, bool& out);
bool getString(const JsonValue& o, const char* k, std::string& out);
std::string takeNormalizeWarnings();
AppConfig defaultAppConfig();
void normalizeRecognitionKeys(JsonValue& doc);
void normalizeLogBudgetKeys(JsonValue& doc);
void warnUnsafeConfigPaths(JsonValue& doc);
bool serializedDocIsWritable(const std::string& pretty, std::string& whyNot);
bool isValidPostUrlScheme(const std::string& raw);

}  // namespace detail
}  // namespace vf_service
