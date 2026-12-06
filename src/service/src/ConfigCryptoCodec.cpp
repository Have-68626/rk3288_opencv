// Task 4b（P-WIN-01）：敏感字段加解密对象与脱敏哨兵（自 WinJsonConfig.cpp 拆出，逻辑未改）。
#include "vf_service/WinJsonConfigInternal.h"

#include <string>
#include <vector>

namespace vf_service {
namespace detail {
// --- 加解密字段格式 ---
bool parseEncryptedStringObject(const JsonValue& v, AesGcmCiphertext& ct, std::string& err) {
    err.clear();
    if (!v.isObject()) {
        err = "期望加密对象";
        return false;
    }
    const JsonValue* nonce = v.find("nonce");
    const JsonValue* ciph = v.find("ciphertext");
    const JsonValue* tag = v.find("tag");
    if (!nonce || !ciph || !tag || !nonce->isString() || !ciph->isString() || !tag->isString()) {
        err = "加密对象缺少 nonce/ciphertext/tag";
        return false;
    }
    if (!base64Decode(nonce->s, ct.nonce)) {
        err = "nonce base64 解码失败";
        return false;
    }
    if (!base64Decode(ciph->s, ct.ciphertext)) {
        err = "ciphertext base64 解码失败";
        return false;
    }
    if (!base64Decode(tag->s, ct.tag)) {
        err = "tag base64 解码失败";
        return false;
    }
    return true;
}

JsonValue buildEncryptedStringObject(const AesGcmCiphertext& ct, std::string& err) {
    err.clear();
    JsonValue o = JsonValue::makeObject();
    o.o["v"] = JsonValue::makeNumber(1);
    o.o["alg"] = JsonValue::makeString("AES-256-GCM");
    std::string b64;
    if (!base64Encode(ct.nonce, b64)) {
        err = "nonce base64 编码失败";
        return JsonValue{};
    }
    o.o["nonce"] = JsonValue::makeString(b64);
    if (!base64Encode(ct.ciphertext, b64)) {
        err = "ciphertext base64 编码失败";
        return JsonValue{};
    }
    o.o["ciphertext"] = JsonValue::makeString(b64);
    if (!base64Encode(ct.tag, b64)) {
        err = "tag base64 编码失败";
        return JsonValue{};
    }
    o.o["tag"] = JsonValue::makeString(b64);
    return o;
}


// 旧版 Windows 未把 AAD 计入 GCM tag（见 WinCrypto 的 AAD 注释与 2026-11-05 向量回归）。
// 读取时先按当前 AAD 解密，失败再按空 AAD 回退一次；回退成功即 legacy 密文，
// 下次保存会以新语义（pbAuthData）重写。
bool decryptSensitiveWithLegacyFallback(const std::vector<std::uint8_t>& key,
                                               const AesGcmCiphertext& ct,
                                               std::vector<std::uint8_t>& plain,
                                               std::string& err) {
    if (aes256gcmDecrypt(key, ct, plain, err, "poster.postUrl")) return true;
    std::string legacyErr;
    std::vector<std::uint8_t> legacyPlain;
    if (aes256gcmDecrypt(key, ct, legacyPlain, legacyErr, {})) {
        plain = std::move(legacyPlain);
        err.clear();
        return true;
    }
    return false;
}

// 剔除脱敏回写哨兵（kMaskedSentinel="***"）：GET 输出中敏感字段以 "***" 占位，
// 客户端全量回写会把 "***" 原样带回；若直接 deepMerge 会覆盖 base 中的真实密文，
// 且校验仅拦 isObject() 放过字符串，buildSettingsJson 重加密后密文永久丢失
// （S3 CONFIRMED：脱敏全量回写不得销毁密文）。
// 因此哨兵语义 = "不修改该字段"：合并前从 patch 中剔除该键，等价于保留 base 既有值；
// 递归处理嵌套对象，保证任意层级的脱敏字段都走同一保护。
void stripMaskedSentinels(JsonValue& obj) {
    if (!obj.isObject()) return;
    for (auto it = obj.o.begin(); it != obj.o.end();) {
        if (it->second.isString() && it->second.s == kMaskedSentinel) {
            it = obj.o.erase(it);
        } else {
            stripMaskedSentinels(it->second);
            ++it;
        }
    }
}

}  // namespace detail
}  // namespace vf_service
