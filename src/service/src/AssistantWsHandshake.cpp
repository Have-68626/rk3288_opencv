#include "vf_service/AssistantWsHandshake.h"

#include <array>

namespace vf_service {

namespace {

bool isSafeId(const std::string& id) {
    if (id.empty() || id.size() > 64) return false;
    for (const char ch : id) {
        const bool ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                        (ch >= '0' && ch <= '9') || ch == '_' || ch == '.' || ch == '-';
        if (!ok) return false;
    }
    return true;
}

bool constantTimeEquals(const CryptoBytes& a, const CryptoBytes& b) {
    if (a.size() != b.size()) return false;
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<std::uint8_t>(a[i] ^ b[i]);
    }
    return diff == 0;
}

void appendString(CryptoBytes& out, const std::string& s) {
    out.insert(out.end(), s.begin(), s.end());
}

void appendBytes(CryptoBytes& out, const CryptoBytes& b) {
    out.insert(out.end(), b.begin(), b.end());
}

void appendSeparator(CryptoBytes& out) { out.push_back(static_cast<std::uint8_t>('|')); }

}  // namespace

std::string AssistantWsHandshake::toHexLower(const std::uint8_t* data, std::size_t n) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(n * 2);
    for (std::size_t i = 0; i < n; ++i) {
        out.push_back(kHex[(data[i] >> 4) & 0x0F]);
        out.push_back(kHex[data[i] & 0x0F]);
    }
    return out;
}

bool AssistantWsHandshake::fromHex(const std::string& hex, CryptoBytes& out) {
    out.clear();
    if (hex.size() % 2 != 0) return false;
    out.reserve(hex.size() / 2);
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        const int hi = nibble(hex[i]);
        const int lo = nibble(hex[i + 1]);
        if (hi < 0 || lo < 0) {
            out.clear();
            return false;
        }
        out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return true;
}

bool AssistantWsHandshake::parseUpgradeQuery(std::string_view query, std::string& nodeIdOut,
                                             CryptoBytes& clientNonce16Out, std::string& errOut) {
    errOut.clear();
    nodeIdOut.clear();
    clientNonce16Out.clear();
    std::string nodeId;
    std::string clientNonceHex;
    std::size_t pos = 0;
    while (pos <= query.size()) {
        const auto amp = query.find('&', pos);
        const std::string_view part = amp == std::string_view::npos ? query.substr(pos) : query.substr(pos, amp - pos);
        const auto eq = part.find('=');
        if (eq != std::string_view::npos) {
            const std::string_view key = part.substr(0, eq);
            const std::string_view val = part.substr(eq + 1);
            if (key == "node_id") nodeId.assign(val.begin(), val.end());
            else if (key == "client_nonce") clientNonceHex.assign(val.begin(), val.end());
        }
        if (amp == std::string_view::npos) break;
        pos = amp + 1;
    }
    if (!isSafeId(nodeId)) {
        errOut = "invalid_node_id";
        return false;
    }
    CryptoBytes nonce;
    if (clientNonceHex.size() != 32 || !fromHex(clientNonceHex, nonce) || nonce.size() != 16) {
        errOut = "invalid_client_nonce";
        return false;
    }
    nodeIdOut = std::move(nodeId);
    clientNonce16Out = std::move(nonce);
    return true;
}

bool AssistantWsHandshake::serverRespond(const std::string& serverId, const std::string& clientId,
                                         const CryptoBytes& pairKey32, const CryptoBytes& clientNonce16,
                                         const CryptoBytes& serverNonce16, std::uint64_t serverUtcMs,
                                         std::string& challengeJsonOut, std::string& errOut) {
    errOut.clear();
    challengeJsonOut.clear();
    if (!isSafeId(serverId) || !isSafeId(clientId)) {
        errOut = "invalid_node_id";
        return false;
    }
    if (pairKey32.size() != 32) {
        errOut = "invalid_pair_key_length";
        return false;
    }
    if (clientNonce16.size() != 16 || serverNonce16.size() != 16) {
        errOut = "invalid_nonce_length";
        return false;
    }
    CryptoBytes msg;
    appendString(msg, "srv|");
    appendString(msg, serverId);
    appendSeparator(msg);
    appendString(msg, clientId);
    appendSeparator(msg);
    appendBytes(msg, clientNonce16);
    appendSeparator(msg);
    appendBytes(msg, serverNonce16);
    std::array<std::uint8_t, 32> mac{};
    if (!hmacSha256(pairKey32, msg, mac, errOut)) return false;

    challengeJsonOut = "{\"type\":\"handshake_challenge\",\"protocol_version\":1,\"server_id\":\"" + serverId +
                       "\",\"client_id\":\"" + clientId + "\",\"server_nonce\":\"" +
                       toHexLower(serverNonce16.data(), serverNonce16.size()) + "\",\"server_mac\":\"" +
                       toHexLower(mac.data(), mac.size()) + "\",\"server_utc_ms\":" +
                       std::to_string(serverUtcMs) + "}";
    return true;
}

bool AssistantWsHandshake::serverVerifyClientMac(const CryptoBytes& pairKey32, const std::string& serverId,
                                                 const std::string& clientId, const CryptoBytes& clientNonce16,
                                                 const CryptoBytes& serverNonce16, std::string_view clientMacHex,
                                                 std::string& errOut) {
    errOut.clear();
    if (!isSafeId(serverId) || !isSafeId(clientId)) {
        errOut = "invalid_node_id";
        return false;
    }
    if (pairKey32.size() != 32) {
        errOut = "invalid_pair_key_length";
        return false;
    }
    if (clientNonce16.size() != 16 || serverNonce16.size() != 16) {
        errOut = "invalid_nonce_length";
        return false;
    }
    CryptoBytes provided;
    if (clientMacHex.size() != 64 || !fromHex(std::string(clientMacHex), provided) || provided.size() != 32) {
        errOut = "invalid_client_mac_hex";
        return false;
    }
    CryptoBytes msg;
    appendString(msg, "cli|");
    appendString(msg, clientId);
    appendSeparator(msg);
    appendString(msg, serverId);
    appendSeparator(msg);
    appendBytes(msg, serverNonce16);
    appendSeparator(msg);
    appendBytes(msg, clientNonce16);
    std::array<std::uint8_t, 32> expected{};
    if (!hmacSha256(pairKey32, msg, expected, errOut)) return false;
    const CryptoBytes expectedBytes(expected.begin(), expected.end());
    if (!constantTimeEquals(expectedBytes, provided)) {
        errOut = "client_mac_mismatch";
        return false;
    }
    return true;
}

}  // namespace vf_service
