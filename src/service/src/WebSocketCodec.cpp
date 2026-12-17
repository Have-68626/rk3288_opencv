#include "vf_service/WebSocketCodec.h"

#include "vf_service/WinCrypto.h"

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#else
#include <openssl/evp.h>
#endif

namespace vf_service {

std::string WebSocketCodec::computeAcceptKey(std::string_view clientKey) {
    static constexpr char kGuid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    std::string input(clientKey);
    input += kGuid;
    std::uint8_t digest[20] = {};
#ifdef _WIN32
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA1_ALGORITHM, nullptr, 0) != 0) return {};
    BCRYPT_HASH_HANDLE hHash = nullptr;
    NTSTATUS st = BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0);
    if (st == 0) {
        st = BCryptHashData(hHash, reinterpret_cast<PUCHAR>(input.data()), static_cast<ULONG>(input.size()), 0);
    }
    if (st == 0) {
        st = BCryptFinishHash(hHash, digest, static_cast<ULONG>(sizeof(digest)), 0);
    }
    if (hHash != nullptr) BCryptDestroyHash(hHash);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    if (st != 0) return {};
#else
    unsigned int dlen = 0;
    if (EVP_Digest(input.data(), input.size(), digest, &dlen, EVP_sha1(), nullptr) != 1 || dlen != 20) {
        return {};
    }
#endif
    const std::vector<std::uint8_t> raw(digest, digest + sizeof(digest));
    std::string out;
    if (!base64Encode(raw, out)) return {};
    return out;
}

std::vector<std::uint8_t> WebSocketCodec::encodeFrame(WsOpcode opcode, std::string_view payload, bool mask) {
    std::vector<std::uint8_t> out;
    if (payload.size() > kMaxWsFramePayload) return out;
    const auto op = static_cast<std::uint8_t>(opcode);
    out.push_back(static_cast<std::uint8_t>(0x80 | op));  // FIN=1
    const auto maskBit = static_cast<std::uint8_t>(mask ? 0x80 : 0x00);
    const std::uint64_t len = payload.size();
    if (len <= 125) {
        out.push_back(static_cast<std::uint8_t>(maskBit | len));
    } else if (len <= 0xFFFF) {
        out.push_back(static_cast<std::uint8_t>(maskBit | 126));
        out.push_back(static_cast<std::uint8_t>((len >> 8) & 0xFF));
        out.push_back(static_cast<std::uint8_t>(len & 0xFF));
    } else {
        out.push_back(static_cast<std::uint8_t>(maskBit | 127));
        for (int shift = 56; shift >= 0; shift -= 8) {
            out.push_back(static_cast<std::uint8_t>((len >> shift) & 0xFF));
        }
    }
    if (mask) {
        std::vector<std::uint8_t> key;
        std::string err;
        if (!randomBytes(4, key, err) || key.size() != 4) return {};
        out.insert(out.end(), key.begin(), key.end());
        out.reserve(out.size() + payload.size());
        for (std::size_t i = 0; i < payload.size(); ++i) {
            out.push_back(static_cast<std::uint8_t>(payload[i]) ^ key[i % 4]);
        }
    } else {
        out.insert(out.end(), payload.begin(), payload.end());
    }
    return out;
}

WsDecodeStatus WebSocketCodec::tryDecodeFrame(std::string_view buffer, WsFrame& frameOut, std::size_t& consumedOut,
                                              std::string* errOut) {
    auto fail = [&](const char* msg) {
        if (errOut != nullptr) *errOut = msg;
        return WsDecodeStatus::ProtocolError;
    };
    consumedOut = 0;
    frameOut = WsFrame{};
    if (buffer.size() < 2) return WsDecodeStatus::NeedMore;

    const auto b0 = static_cast<std::uint8_t>(buffer[0]);
    const auto b1 = static_cast<std::uint8_t>(buffer[1]);
    const bool fin = (b0 & 0x80) != 0;
    if ((b0 & 0x70) != 0) return fail("rsv_bits_set");
    const std::uint8_t opRaw = b0 & 0x0F;
    WsOpcode op = WsOpcode::Text;
    switch (opRaw) {
        case 0x0: op = WsOpcode::Continuation; break;
        case 0x1: op = WsOpcode::Text; break;
        case 0x2: op = WsOpcode::Binary; break;
        case 0x8: op = WsOpcode::Close; break;
        case 0x9: op = WsOpcode::Ping; break;
        case 0xA: op = WsOpcode::Pong; break;
        default: return fail("unknown_opcode");
    }
    const bool masked = (b1 & 0x80) != 0;
    std::uint64_t len = b1 & 0x7F;
    std::size_t offset = 2;
    if (len == 126) {
        if (buffer.size() < offset + 2) return WsDecodeStatus::NeedMore;
        len = (static_cast<std::uint64_t>(static_cast<std::uint8_t>(buffer[2])) << 8) |
              static_cast<std::uint8_t>(buffer[3]);
        if (len < 126) return fail("non_minimal_length");
        offset += 2;
    } else if (len == 127) {
        if (buffer.size() < offset + 8) return WsDecodeStatus::NeedMore;
        if ((static_cast<std::uint8_t>(buffer[2]) & 0x80) != 0) return fail("length_msb_set");
        len = 0;
        for (std::size_t i = 0; i < 8; ++i) {
            len = (len << 8) | static_cast<std::uint8_t>(buffer[2 + i]);
        }
        if (len < 65536) return fail("non_minimal_length");
        offset += 8;
    }
    const bool control = (opRaw & 0x08) != 0;
    if (len > kMaxWsFramePayload) return fail("frame_too_large");
    if (control && (!fin || len > 125)) return fail("invalid_control_frame");

    std::size_t maskOffset = 0;
    if (masked) {
        if (buffer.size() < offset + 4) return WsDecodeStatus::NeedMore;
        maskOffset = offset;
        offset += 4;
    }
    if (buffer.size() - offset < len) return WsDecodeStatus::NeedMore;

    std::string payload(buffer.substr(offset, static_cast<std::size_t>(len)));
    if (masked) {
        for (std::size_t i = 0; i < payload.size(); ++i) {
            payload[i] = static_cast<char>(static_cast<std::uint8_t>(payload[i]) ^
                                           static_cast<std::uint8_t>(buffer[maskOffset + (i % 4)]));
        }
    }
    frameOut.fin = fin;
    frameOut.opcode = op;
    frameOut.masked = masked;
    frameOut.payload = std::move(payload);
    consumedOut = offset + static_cast<std::size_t>(len);
    return WsDecodeStatus::Ok;
}

}  // namespace vf_service
