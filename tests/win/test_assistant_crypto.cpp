// A1-2：无墙钟密码学原语、双级离线 PIN KDF 与严格单调帧序号 AEAD 信封契约测试。
// 固定向量由独立工具预先算出（Python HMAC/HKDF 与 Node aes-256-gcm），
// 供 Task A3-2 Android JUnit 原样互验。

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include "vf_service/AssistantCrypto.h"

namespace {

std::vector<std::uint8_t> fromHex(const std::string& hex) {
    std::vector<std::uint8_t> out;
    out.reserve(hex.size() / 2);
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        const auto nibble = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        out.push_back(static_cast<std::uint8_t>((nibble(hex[i]) << 4) | nibble(hex[i + 1])));
    }
    return out;
}

std::string toHex(const std::vector<std::uint8_t>& bytes) {
    static const char* kHex = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (std::uint8_t b : bytes) {
        out.push_back(kHex[(b >> 4) & 0x0f]);
        out.push_back(kHex[b & 0x0f]);
    }
    return out;
}

std::vector<std::uint8_t> fromText(std::string_view text) {
    return std::vector<std::uint8_t>(text.begin(), text.end());
}

}  // namespace

// RFC 4231 Test Case 2（HMAC-SHA256）与 RFC 5869 Test Case 1（HKDF-SHA256）。
TEST(AssistantCrypto, RfcVectorsHmacAndHkdfPass) {
    std::array<std::uint8_t, 32> mac{};
    std::string err;
    ASSERT_TRUE(vf_service::hmacSha256(fromText("Jefe"), fromText("what do ya want for nothing?"), mac, err))
        << err;
    EXPECT_EQ(toHex(std::vector<std::uint8_t>(mac.begin(), mac.end())),
              "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");

    const std::vector<std::uint8_t> ikm(22, 0x0b);
    const auto salt = fromHex("000102030405060708090a0b0c");
    const auto info = fromHex("f0f1f2f3f4f5f6f7f8f9");
    const std::string_view infoSv(reinterpret_cast<const char*>(info.data()), info.size());
    std::vector<std::uint8_t> okm;
    ASSERT_TRUE(vf_service::hkdfSha256(ikm, salt, infoSv, 42, okm, err)) << err;
    EXPECT_EQ(toHex(okm),
              "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865");
}

// 硬底线 iterations >= 210000；210,000 轮派生与正确/错误 PIN 校验；低轮数信封拒绝。
TEST(AssistantCrypto, Pbkdf2RejectsWeakIterationsAndVerifiesPin) {
    const std::vector<std::uint8_t> salt(16, 0x11);
    std::vector<std::uint8_t> out;
    std::string err;
    EXPECT_FALSE(vf_service::pbkdf2HmacSha256("804213", salt, 209999, 32, out, err));
    EXPECT_EQ(err, "iterations_below_minimum");

    vf_service::PinKdfEnvelope env;
    ASSERT_TRUE(vf_service::derivePinEnvelope("804213", 7, false, env, err)) << err;
    EXPECT_EQ(env.version, 7u);
    EXPECT_EQ(env.kdf, "pbkdf2-hmac-sha256");
    EXPECT_EQ(env.iterations, 210000u);
    EXPECT_FALSE(env.saltB64.empty());
    EXPECT_FALSE(env.hashB64.empty());
    EXPECT_FALSE(env.isEmergency);
    EXPECT_TRUE(vf_service::verifyPinEnvelope("804213", env, err)) << err;
    EXPECT_FALSE(vf_service::verifyPinEnvelope("804214", env, err));

    vf_service::PinKdfEnvelope weak = env;
    weak.iterations = 1000;
    EXPECT_FALSE(vf_service::verifyPinEnvelope("804213", weak, err));

    vf_service::PinKdfEnvelope emergency;
    ASSERT_TRUE(vf_service::derivePinEnvelope("EMERGENCY-PIN-9F3A", 1, true, emergency, err)) << err;
    EXPECT_TRUE(emergency.isEmergency);
    EXPECT_TRUE(vf_service::verifyPinEnvelope("EMERGENCY-PIN-9F3A", emergency, err));
}

// 单调 seq：重放/乱序/篡改密文/篡改 AAD 必失败；失败不推进接收序号。
TEST(AssistantCrypto, AeadSessionRejectsReplayOutOfOrderAndTamperedAad) {
    std::vector<std::uint8_t> pairKey(32, 0x5a);
    std::vector<std::uint8_t> cn(16, 0x01), sn(16, 0x02), kc2s, ks2c;
    std::string err;
    ASSERT_TRUE(vf_service::deriveAssistantSessionKeys(pairKey, cn, sn, kc2s, ks2c, err)) << err;
    vf_service::AssistantAeadSession client("laptop-node_a", "c2s", "s2c", kc2s, ks2c, {1, 2, 3, 4}, {5, 6, 7, 8});
    vf_service::AssistantAeadSession server("laptop-node_a", "s2c", "c2s", ks2c, kc2s, {5, 6, 7, 8}, {1, 2, 3, 4});

    std::uint64_t seq = 0;
    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(client.encryptFrame("{\"k\":\"v\"}", seq, frame, &err)) << err;
    EXPECT_EQ(seq, 1u);

    std::string plain;
    EXPECT_FALSE(server.decryptFrame(0, frame, plain, &err));  // 乱序 seq=0
    ASSERT_TRUE(server.decryptFrame(1, frame, plain, &err)) << err;
    EXPECT_EQ(plain, "{\"k\":\"v\"}");
    EXPECT_FALSE(server.decryptFrame(1, frame, plain, &err));  // 重放 seq=1

    std::uint64_t seq2 = 0;
    std::vector<std::uint8_t> frame2;
    ASSERT_TRUE(client.encryptFrame("{\"k\":\"w\"}", seq2, frame2, &err)) << err;
    ASSERT_EQ(seq2, 2u);
    std::vector<std::uint8_t> tampered = frame2;
    tampered[0] ^= 0x01;
    EXPECT_FALSE(server.decryptFrame(2, tampered, plain, &err));  // 篡改 1 bit 密文
    ASSERT_TRUE(server.decryptFrame(2, frame2, plain, &err)) << err;  // 失败不推进序号，原帧仍可过
    EXPECT_EQ(plain, "{\"k\":\"w\"}");

    vf_service::AssistantAeadSession otherServer("laptop-node_b", "s2c", "c2s", ks2c, kc2s, {5, 6, 7, 8}, {1, 2, 3, 4});
    std::uint64_t seq3 = 0;
    std::vector<std::uint8_t> frame3;
    ASSERT_TRUE(client.encryptFrame("{\"k\":\"x\"}", seq3, frame3, &err)) << err;
    EXPECT_FALSE(otherServer.decryptFrame(seq3, frame3, plain, &err));  // AAD 的 pairId 不匹配
}

// R-13：iterations 超上限或输出长度不是 32 字节的信封直接拒绝（避免无界 PBKDF2 与可变长度摘要）。
TEST(AssistantCrypto, VerifyPinEnvelopeRejectsExcessiveIterationsAndBadOutputLen) {
    std::string err;
    vf_service::PinKdfEnvelope env;
    ASSERT_TRUE(vf_service::derivePinEnvelope("804213", 1, false, env, err)) << err;

    vf_service::PinKdfEnvelope tooMany = env;
    tooMany.iterations = vf_service::kMaxPinPbkdf2Iterations + 1;
    EXPECT_FALSE(vf_service::verifyPinEnvelope("804213", tooMany, err));
    EXPECT_EQ(err, "iterations_above_maximum");

    std::vector<std::uint8_t> out;
    const std::vector<std::uint8_t> salt(16, 0x11);
    EXPECT_FALSE(
        vf_service::pbkdf2HmacSha256("804213", salt, vf_service::kMaxPinPbkdf2Iterations + 1, 32, out, err));
    EXPECT_EQ(err, "iterations_above_maximum");

    // 合法迭代但摘要解码后为 16 字节（非 32 字节）→ 拒绝，不做变长派生。
    const std::vector<std::uint8_t> shortHash(16, 0x22);
    std::string shortB64;
    ASSERT_TRUE(vf_service::base64Encode(shortHash, shortB64));
    vf_service::PinKdfEnvelope badLen = env;
    badLen.hashB64 = shortB64;
    EXPECT_FALSE(vf_service::verifyPinEnvelope("804213", badLen, err));
    EXPECT_EQ(err, "invalid_hash_length");
}

// 固定向量：K_pair / client_nonce / server_nonce → 会话密钥与确定性明文→密文十六进制常量。
// 契约：salt = client_nonce || server_nonce；info 为 kAssistantInfoClientToServer /
// kAssistantInfoServerToClient；nonce = txNoncePrefix4 || be64(seq)；AAD = direction|pairId|seq；
// frame = ciphertext || tag(16)。
TEST(AssistantCrypto, CrossPlatformFixedVectorMatchesJavaSpec) {
    const auto pairKey = fromHex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    const auto clientNonce = fromHex("000102030405060708090a0b0c0d0e0f");
    const auto serverNonce = fromHex("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");
    std::vector<std::uint8_t> kc2s, ks2c;
    std::string err;
    ASSERT_TRUE(vf_service::deriveAssistantSessionKeys(pairKey, clientNonce, serverNonce, kc2s, ks2c, err)) << err;
    EXPECT_EQ(toHex(kc2s), "44eb0e1dae6ca5fa68ac0c72bd32ff77ff6479ea2a9677f7fc376760e290420d");
    EXPECT_EQ(toHex(ks2c), "d5c1929ae7de42130c76004f5da6f01ed54eb80877b6dcd232948bd473160f6b");

    vf_service::AssistantAeadSession client("laptop-node_a", "c2s", "s2c", kc2s, ks2c,
                                            {0x01, 0x02, 0x03, 0x04}, {0x05, 0x06, 0x07, 0x08});
    std::uint64_t seq = 0;
    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(client.encryptFrame("{\"type\":\"ping\",\"n\":1}", seq, frame, &err)) << err;
    EXPECT_EQ(seq, 1u);
    EXPECT_EQ(toHex(frame), "93286a942687f36d08c5accc558adbedefcfed58ef6d032013a1067f9d19f50f375dd1d030");

    vf_service::AssistantAeadSession server("laptop-node_a", "s2c", "c2s", ks2c, kc2s,
                                            {0x05, 0x06, 0x07, 0x08}, {0x01, 0x02, 0x03, 0x04});
    std::string plain;
    ASSERT_TRUE(server.decryptFrame(1, frame, plain, &err)) << err;
    EXPECT_EQ(plain, "{\"type\":\"ping\",\"n\":1}");
}
