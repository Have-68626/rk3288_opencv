#include "vf_service/AssistantCrypto.h"

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#else
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#endif

#include <algorithm>
#include <limits>
#include <utility>

namespace vf_service {

namespace {

void secureWipe(void* data, std::size_t size) {
    if (data == nullptr || size == 0) return;
#ifdef _WIN32
    SecureZeroMemory(data, size);
#else
    OPENSSL_cleanse(data, size);
#endif
}

// 作用域退出时擦除临时明文/密钥中间缓冲（派生值、PRK 等）。
struct BufferWiper {
    CryptoBytes* buf;
    ~BufferWiper() {
        if (buf != nullptr && !buf->empty()) {
            secureWipe(buf->data(), buf->size());
        }
    }
};

bool constantTimeEquals(const std::uint8_t* a, const std::uint8_t* b, std::size_t n) {
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < n; ++i) {
        diff |= static_cast<std::uint8_t>(a[i] ^ b[i]);
    }
    return diff == 0;
}

std::string frameAad(const std::string& direction, const std::string& pairId, std::uint64_t seq) {
    return direction + "|" + pairId + "|" + std::to_string(seq);
}

CryptoBytes buildFrameNonce(const std::array<std::uint8_t, 4>& prefix, std::uint64_t seq) {
    CryptoBytes nonce;
    nonce.reserve(12);
    nonce.insert(nonce.end(), prefix.begin(), prefix.end());
    for (int shift = 56; shift >= 0; shift -= 8) {
        nonce.push_back(static_cast<std::uint8_t>((seq >> shift) & 0xFF));
    }
    return nonce;
}

}  // namespace

bool hmacSha256(const CryptoBytes& key, const CryptoBytes& msg,
                std::array<std::uint8_t, 32>& macOut, std::string& errOut) {
    errOut.clear();
    macOut.fill(0);
    static const std::uint8_t kEmpty = 0;
    const std::uint8_t* keyPtr = key.empty() ? &kEmpty : key.data();
    const std::uint8_t* msgPtr = msg.empty() ? &kEmpty : msg.data();
#ifdef _WIN32
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    NTSTATUS st = BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr,
                                              BCRYPT_ALG_HANDLE_HMAC_FLAG);
    if (st != 0) {
        errOut = "BCryptOpenAlgorithmProvider(HMAC-SHA256) failed";
        return false;
    }
    BCRYPT_HASH_HANDLE hHash = nullptr;
    st = BCryptCreateHash(hAlg, &hHash, nullptr, 0,
                          const_cast<PUCHAR>(keyPtr), static_cast<ULONG>(key.size()), 0);
    if (st != 0) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        errOut = "BCryptCreateHash(HMAC-SHA256) failed";
        return false;
    }
    if (!msg.empty()) {
        st = BCryptHashData(hHash, const_cast<PUCHAR>(msgPtr), static_cast<ULONG>(msg.size()), 0);
    }
    if (st == 0) {
        st = BCryptFinishHash(hHash, macOut.data(), static_cast<ULONG>(macOut.size()), 0);
    }
    BCryptDestroyHash(hHash);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    if (st != 0) {
        macOut.fill(0);
        errOut = "HMAC-SHA256 failed";
        return false;
    }
    return true;
#else
    unsigned int len = 0;
    if (HMAC(EVP_sha256(), keyPtr, static_cast<int>(key.size()), msgPtr, msg.size(),
             macOut.data(), &len) == nullptr ||
        len != macOut.size()) {
        macOut.fill(0);
        errOut = "HMAC-SHA256 failed";
        return false;
    }
    return true;
#endif
}

bool hkdfSha256(const CryptoBytes& ikm, const CryptoBytes& salt, std::string_view info,
                std::size_t outLen, CryptoBytes& out, std::string& errOut) {
    errOut.clear();
    out.clear();
    if (outLen == 0 || outLen > 255 * 32) {
        errOut = "invalid_hkdf_output_length";
        return false;
    }
    CryptoBytes zeroSalt;
    const CryptoBytes* saltPtr = &salt;
    if (salt.empty()) {
        zeroSalt.assign(32, 0);
        saltPtr = &zeroSalt;
    }

    // Extract：PRK = HMAC(salt, IKM)
    CryptoBytes prk(32, 0);
    BufferWiper wipePrk{&prk};
    {
        std::array<std::uint8_t, 32> tmp{};
        if (!hmacSha256(*saltPtr, ikm, tmp, errOut)) return false;
        prk.assign(tmp.begin(), tmp.end());
        secureWipe(tmp.data(), tmp.size());
    }

    // Expand：T(i) = HMAC(PRK, T(i-1) || info || i)
    CryptoBytes okm;
    okm.reserve(outLen);
    CryptoBytes prev;
    BufferWiper wipePrev{&prev};
    std::uint8_t counter = 1;
    while (okm.size() < outLen) {
        CryptoBytes block = prev;
        BufferWiper wipeBlock{&block};
        block.insert(block.end(), info.begin(), info.end());
        block.push_back(counter);
        std::array<std::uint8_t, 32> t{};
        if (!hmacSha256(prk, block, t, errOut)) {
            secureWipe(t.data(), t.size());
            return false;
        }
        const std::size_t take = std::min<std::size_t>(32, outLen - okm.size());
        okm.insert(okm.end(), t.begin(), t.begin() + static_cast<std::ptrdiff_t>(take));
        prev.assign(t.begin(), t.end());
        secureWipe(t.data(), t.size());
        ++counter;
    }
    out = std::move(okm);
    return true;
}

bool pbkdf2HmacSha256(std::string_view pin, const CryptoBytes& salt, std::uint32_t iterations,
                      std::size_t outLen, CryptoBytes& out, std::string& errOut) {
    errOut.clear();
    out.clear();
    if (iterations < kMinPinPbkdf2Iterations) {
        errOut = "iterations_below_minimum";
        return false;
    }
    if (iterations > kMaxPinPbkdf2Iterations) {
        errOut = "iterations_above_maximum";
        return false;
    }
    if (outLen == 0 || outLen > 64 * 1024) {
        errOut = "invalid_pbkdf2_output_length";
        return false;
    }
    static const std::uint8_t kEmpty = 0;
    const std::uint8_t* pinPtr = pin.empty() ? &kEmpty : reinterpret_cast<const std::uint8_t*>(pin.data());
    const std::uint8_t* saltPtr = salt.empty() ? &kEmpty : salt.data();
#ifdef _WIN32
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    NTSTATUS st = BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr,
                                              BCRYPT_ALG_HANDLE_HMAC_FLAG);
    if (st != 0) {
        errOut = "BCryptOpenAlgorithmProvider(HMAC-SHA256) failed";
        return false;
    }
    out.assign(outLen, 0);
    st = BCryptDeriveKeyPBKDF2(hAlg,
                               const_cast<PUCHAR>(pinPtr), static_cast<ULONG>(pin.size()),
                               const_cast<PUCHAR>(saltPtr), static_cast<ULONG>(salt.size()),
                               iterations, out.data(), static_cast<ULONG>(outLen), 0);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    if (st != 0) {
        BufferWiper wipeOut{&out};
        out.clear();
        errOut = "BCryptDeriveKeyPBKDF2 failed";
        return false;
    }
    return true;
#else
    if (iterations > static_cast<std::uint32_t>(std::numeric_limits<int>::max())) {
        errOut = "iterations_out_of_range";
        return false;
    }
    out.assign(outLen, 0);
    if (PKCS5_PBKDF2_HMAC(reinterpret_cast<const char*>(pinPtr), static_cast<int>(pin.size()),
                          saltPtr, static_cast<int>(salt.size()), static_cast<int>(iterations),
                          EVP_sha256(), static_cast<int>(outLen), out.data()) != 1) {
        BufferWiper wipeOut{&out};
        out.clear();
        errOut = "PKCS5_PBKDF2_HMAC failed";
        return false;
    }
    return true;
#endif
}

bool derivePinEnvelope(std::string_view pin, std::uint64_t version, bool isEmergency,
                       PinKdfEnvelope& out, std::string& errOut) {
    errOut.clear();
    if (pin.empty()) {
        errOut = "empty_pin";
        return false;
    }
    CryptoBytes salt;
    if (!randomBytes(16, salt, errOut)) return false;
    CryptoBytes hash;
    BufferWiper wipeHash{&hash};
    if (!pbkdf2HmacSha256(pin, salt, kDefaultPinPbkdf2Iterations, 32, hash, errOut)) return false;

    PinKdfEnvelope env;
    env.version = version;
    env.kdf = "pbkdf2-hmac-sha256";
    env.iterations = kDefaultPinPbkdf2Iterations;
    if (!base64Encode(salt, env.saltB64) || !base64Encode(hash, env.hashB64)) {
        errOut = "base64_encode_failed";
        return false;
    }
    env.isEmergency = isEmergency;
    out = std::move(env);
    return true;
}

bool verifyPinEnvelope(std::string_view pin, const PinKdfEnvelope& env, std::string& errOut) {
    errOut.clear();
    if (pin.empty()) {
        errOut = "empty_pin";
        return false;
    }
    if (env.kdf != "pbkdf2-hmac-sha256") {
        errOut = "unsupported_kdf";
        return false;
    }
    if (env.iterations < kMinPinPbkdf2Iterations) {
        errOut = "iterations_below_minimum";
        return false;
    }
    if (env.iterations > kMaxPinPbkdf2Iterations) {
        errOut = "iterations_above_maximum";
        return false;
    }
    CryptoBytes salt;
    CryptoBytes expected;
    if (!base64Decode(env.saltB64, salt) || !base64Decode(env.hashB64, expected)) {
        errOut = "invalid_base64";
        return false;
    }
    if (salt.empty()) {
        errOut = "invalid_envelope";
        return false;
    }
    // R-13：离线 PIN 摘要固定 SHA-256 的 32 字节；变长摘要会削弱恒定时间比较并使信封语义不确定。
    if (expected.size() != 32) {
        errOut = "invalid_hash_length";
        return false;
    }
    CryptoBytes derived;
    BufferWiper wipeDerived{&derived};
    if (!pbkdf2HmacSha256(pin, salt, env.iterations, expected.size(), derived, errOut)) return false;
    if (!constantTimeEquals(derived.data(), expected.data(), expected.size())) {
        errOut = "pin_mismatch";
        return false;
    }
    return true;
}

bool deriveAssistantSessionKeys(const CryptoBytes& pairKey32, const CryptoBytes& clientNonce16,
                                const CryptoBytes& serverNonce16, CryptoBytes& kClientToServer32,
                                CryptoBytes& kServerToClient32, std::string& errOut) {
    errOut.clear();
    kClientToServer32.clear();
    kServerToClient32.clear();
    if (pairKey32.size() != 32) {
        errOut = "invalid_pair_key_length";
        return false;
    }
    if (clientNonce16.size() != 16 || serverNonce16.size() != 16) {
        errOut = "invalid_nonce_length";
        return false;
    }
    CryptoBytes salt = clientNonce16;
    salt.insert(salt.end(), serverNonce16.begin(), serverNonce16.end());
    CryptoBytes kc2s;
    CryptoBytes ks2c;
    if (!hkdfSha256(pairKey32, salt, std::string_view(kAssistantInfoClientToServer), 32, kc2s, errOut)) {
        return false;
    }
    if (!hkdfSha256(pairKey32, salt, std::string_view(kAssistantInfoServerToClient), 32, ks2c, errOut)) {
        BufferWiper wipeKc{&kc2s};
        return false;
    }
    kClientToServer32 = std::move(kc2s);
    kServerToClient32 = std::move(ks2c);
    return true;
}

AssistantAeadSession::AssistantAeadSession(std::string pairId, std::string txDirection, std::string rxDirection,
                                           CryptoBytes txKey32, CryptoBytes rxKey32,
                                           std::array<std::uint8_t, 4> txNoncePrefix,
                                           std::array<std::uint8_t, 4> rxNoncePrefix)
    : pairId_(std::move(pairId)),
      txDirection_(std::move(txDirection)),
      rxDirection_(std::move(rxDirection)),
      txKey_(std::move(txKey32)),
      rxKey_(std::move(rxKey32)),
      txNoncePrefix_(txNoncePrefix),
      rxNoncePrefix_(rxNoncePrefix) {}

// R-13：会话持有双向 AES 密钥，析构时清零，避免密钥副本长期驻留堆内存。
AssistantAeadSession::~AssistantAeadSession() {
    if (!txKey_.empty()) secureWipe(txKey_.data(), txKey_.size());
    if (!rxKey_.empty()) secureWipe(rxKey_.data(), rxKey_.size());
    txKey_.clear();
    rxKey_.clear();
}

bool AssistantAeadSession::encryptFrame(std::string_view plainJson, std::uint64_t& seqOut, CryptoBytes& frameOut,
                                        std::string* errOut) {
    std::string localErr;
    std::string& err = errOut != nullptr ? *errOut : localErr;
    err.clear();
    frameOut.clear();
    if (txKey_.size() != 32) {
        err = "invalid_tx_key";
        return false;
    }
    if (lastTxSeq_ == std::numeric_limits<std::uint64_t>::max()) {
        err = "tx_sequence_exhausted";
        return false;
    }
    const std::uint64_t seq = lastTxSeq_ + 1;
    const CryptoBytes nonce = buildFrameNonce(txNoncePrefix_, seq);
    const std::string aad = frameAad(txDirection_, pairId_, seq);
    CryptoBytes plain(plainJson.begin(), plainJson.end());
    BufferWiper wipePlain{&plain};  // 明文副本离开作用域即清零（调用方输出不在此列）
    AesGcmCiphertext ct;
    if (!aes256gcmEncryptWithNonce(txKey_, nonce, plain, ct, err, aad)) return false;
    if (ct.ciphertext.size() != plain.size() || ct.tag.size() != 16) {
        err = "unexpected_aead_output";
        return false;
    }
    frameOut = std::move(ct.ciphertext);
    frameOut.insert(frameOut.end(), ct.tag.begin(), ct.tag.end());
    lastTxSeq_ = seq;
    seqOut = seq;
    return true;
}

bool AssistantAeadSession::decryptFrame(std::uint64_t seq, const CryptoBytes& cipherFrame, std::string& plainJsonOut,
                                        std::string* errOut) {
    std::string localErr;
    std::string& err = errOut != nullptr ? *errOut : localErr;
    err.clear();
    plainJsonOut.clear();
    if (rxKey_.size() != 32) {
        err = "invalid_rx_key";
        return false;
    }
    if (seq == 0 || seq <= lastRxSeq_) {
        err = "replay_or_out_of_order";
        return false;
    }
    if (cipherFrame.size() < 16) {
        err = "frame_too_short";
        return false;
    }
    AesGcmCiphertext ct;
    ct.nonce = buildFrameNonce(rxNoncePrefix_, seq);
    ct.ciphertext.assign(cipherFrame.begin(), cipherFrame.end() - 16);
    ct.tag.assign(cipherFrame.end() - 16, cipherFrame.end());
    const std::string aad = frameAad(rxDirection_, pairId_, seq);
    CryptoBytes plain;
    BufferWiper wipePlain{&plain};  // 解密明文副本离开作用域即清零
    if (!aes256gcmDecrypt(rxKey_, ct, plain, err, aad)) return false;
    plainJsonOut.assign(plain.begin(), plain.end());
    lastRxSeq_ = seq;
    return true;
}

}  // namespace vf_service
