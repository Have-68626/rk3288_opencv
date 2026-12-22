#include "vf_service/ScopedTokenRegistry.h"

#include "vf_service/WinCrypto.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <sstream>
#include <system_error>
#include <utility>

#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace vf_service {
namespace {

constexpr std::uint32_t kSha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

std::uint32_t rotr(std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

// 自包含 SHA-256（无外部依赖，Windows/Linux 字节一致）——仅用于 token 摘要，不用于密钥派生。
std::string sha256Hex(const std::string& data) {
    std::uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                          0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    std::vector<std::uint8_t> msg(data.begin(), data.end());
    const std::uint64_t bitLen = static_cast<std::uint64_t>(msg.size()) * 8u;
    msg.push_back(0x80u);
    while (msg.size() % 64u != 56u) msg.push_back(0u);
    for (int i = 7; i >= 0; --i) msg.push_back(static_cast<std::uint8_t>((bitLen >> (i * 8)) & 0xffu));

    for (std::size_t chunk = 0; chunk < msg.size(); chunk += 64u) {
        std::uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            const std::size_t p = chunk + static_cast<std::size_t>(i) * 4u;
            w[i] = (static_cast<std::uint32_t>(msg[p]) << 24) | (static_cast<std::uint32_t>(msg[p + 1]) << 16) |
                   (static_cast<std::uint32_t>(msg[p + 2]) << 8) | static_cast<std::uint32_t>(msg[p + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const std::uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const std::uint32_t ch = (e & f) ^ ((~e) & g);
            const std::uint32_t t1 = hh + S1 + ch + kSha256K[i] + w[i];
            const std::uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t t2 = S0 + maj;
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    static const char* kHex = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (std::uint32_t word : h) {
        for (int shift = 28; shift >= 0; shift -= 4) out.push_back(kHex[(word >> shift) & 0x0fu]);
    }
    return out;
}

std::string bytesToHex(const std::vector<std::uint8_t>& bytes) {
    static const char* kHex = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2u);
    for (std::uint8_t b : bytes) {
        out.push_back(kHex[(b >> 4) & 0x0fu]);
        out.push_back(kHex[b & 0x0fu]);
    }
    return out;
}

bool constantTimeEqualsHex(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]);
    }
    return diff == 0;
}

const char* scopeToString(AuthScope scope) {
    switch (scope) {
        case AuthScope::Anonymous: return "anonymous";
        case AuthScope::Admin: return "admin";
        case AuthScope::L0Read: return "l0_read";
        case AuthScope::L1Write: return "l1_write";
        case AuthScope::WsPskOnly: return "ws_psk_only";
    }
    return "";
}

void setErr(std::string* errOut, const std::string& msg) {
    if (errOut) *errOut = msg;
}

}  // namespace

ScopedTokenRegistry::ScopedTokenRegistry(std::filesystem::path storagePath)
    : path_(std::move(storagePath)) {}

bool ScopedTokenRegistry::issueToken(AuthScope scope, const std::string& label, std::string& tokenPlainOut,
                                     std::string& tokenIdOut, std::string* errOut, bool allowPublicLockscreen) {
    if (scope != AuthScope::L0Read && scope != AuthScope::L1Write) {
        setErr(errOut, "unsupported_scope");
        return false;
    }
    // R-06：公开锁屏能力位仅 L1 写入 Token 可持有，L0 只读凭据不得被误授。
    if (allowPublicLockscreen && scope != AuthScope::L1Write) {
        setErr(errOut, "capability_requires_l1_write");
        return false;
    }
    std::vector<std::uint8_t> tokenBytes;
    std::vector<std::uint8_t> idBytes;
    std::string err;
    if (!randomBytes(32, tokenBytes, err) || !randomBytes(16, idBytes, err)) {
        setErr(errOut, err);
        return false;
    }
    Record rec;
    rec.tokenId = bytesToHex(idBytes);
    rec.scope = scope;
    rec.label = label;
    rec.revoked = false;
    rec.allowPublicLockscreen = allowPublicLockscreen;
    rec.digestHex = sha256Hex(bytesToHex(tokenBytes));

    std::lock_guard<std::mutex> lock(mu_);
    for (const auto& existing : records_) {
        if (existing.tokenId == rec.tokenId) {
            setErr(errOut, "token_id_collision");
            return false;
        }
    }
    records_.push_back(rec);
    if (!path_.empty() && !saveLocked(errOut)) {
        records_.pop_back();
        return false;
    }
    tokenPlainOut = bytesToHex(tokenBytes);
    tokenIdOut = rec.tokenId;
    if (errOut) errOut->clear();
    return true;
}

bool ScopedTokenRegistry::revokeToken(const std::string& tokenId, std::string* errOut) {
    std::lock_guard<std::mutex> lock(mu_);
    for (auto& rec : records_) {
        if (rec.tokenId == tokenId) {
            const bool wasRevoked = rec.revoked;
            rec.revoked = true;
            if (!path_.empty() && !saveLocked(errOut)) {
                rec.revoked = wasRevoked;
                return false;
            }
            if (errOut) errOut->clear();
            return true;
        }
    }
    setErr(errOut, "token_not_found");
    return false;
}

std::vector<ScopedTokenInfo> ScopedTokenRegistry::listTokens() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<ScopedTokenInfo> out;
    out.reserve(records_.size());
    for (const auto& rec : records_) {
        ScopedTokenInfo info;
        info.tokenId = rec.tokenId;
        info.scope = rec.scope;
        info.label = rec.label;
        info.revoked = rec.revoked;
        info.allowPublicLockscreen = rec.allowPublicLockscreen;
        out.push_back(std::move(info));
    }
    return out;
}

bool ScopedTokenRegistry::authenticate(const std::string& bearerToken, AuthScope& matchedScopeOut,
                                       std::string& labelOut, std::string* tokenIdOut,
                                       bool* allowPublicLockscreenOut) const {
    if (bearerToken.empty()) return false;
    const std::string digest = sha256Hex(bearerToken);
    std::lock_guard<std::mutex> lock(mu_);
    bool matched = false;
    // 遍历全部记录而非提前返回：避免以命中位置泄露信息。
    for (const auto& rec : records_) {
        const bool same = constantTimeEqualsHex(digest, rec.digestHex);
        if (same && !rec.revoked) {
            matched = true;
            matchedScopeOut = rec.scope;
            labelOut = rec.label;
            if (tokenIdOut != nullptr) *tokenIdOut = rec.tokenId;
            if (allowPublicLockscreenOut != nullptr) *allowPublicLockscreenOut = rec.allowPublicLockscreen;
        }
    }
    return matched;
}

bool ScopedTokenRegistry::load(std::string* errOut) {
    std::lock_guard<std::mutex> lock(mu_);
    records_.clear();
    if (path_.empty()) {
        setErr(errOut, "no_storage_path");
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::exists(path_, ec)) {
        if (errOut) errOut->clear();
        return true;  // 尚无落盘文件 = 空注册表
    }
    std::ifstream in(path_, std::ios::binary);
    if (!in) {
        setErr(errOut, "open_failed");
        return false;
    }
    std::string line;
    if (!std::getline(in, line) || line != "v1") {
        setErr(errOut, "bad_header");
        return false;
    }
    std::vector<Record> parsed;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        std::istringstream ss(line);
        std::string tokenId, scopeText, revokedText, digestHex, labelB64;
        if (!std::getline(ss, tokenId, '\t') || !std::getline(ss, scopeText, '\t') ||
            !std::getline(ss, revokedText, '\t') || !std::getline(ss, digestHex, '\t') ||
            !std::getline(ss, labelB64, '\t')) {
            setErr(errOut, "malformed_line");
            return false;
        }
        // R-06：第 6 列 allow_public_lockscreen 为可选扩展列；旧 5 列行按 false 兼容。
        std::string capText;
        if (std::getline(ss, capText) && !capText.empty()) {
            if (capText != "0" && capText != "1") {
                setErr(errOut, "malformed_line");
                return false;
            }
        }
        Record rec;
        rec.tokenId = tokenId;
        if (scopeText == "l0_read") rec.scope = AuthScope::L0Read;
        else if (scopeText == "l1_write") rec.scope = AuthScope::L1Write;
        else { setErr(errOut, "malformed_line"); return false; }
        if (revokedText != "0" && revokedText != "1") { setErr(errOut, "malformed_line"); return false; }
        rec.revoked = revokedText == "1";
        // 纵深防御：能力位只对 l1_write 生效，非 L1 记录即使文件被写成 1 也强制降为 false。
        rec.allowPublicLockscreen = (rec.scope == AuthScope::L1Write) && (capText == "1");
        if (tokenId.empty() || digestHex.size() != 64u) { setErr(errOut, "malformed_line"); return false; }
        rec.digestHex = digestHex;
        std::vector<std::uint8_t> labelBytes;
        if (!labelB64.empty() && !base64Decode(labelB64, labelBytes)) {
            setErr(errOut, "malformed_line");
            return false;
        }
        rec.label.assign(labelBytes.begin(), labelBytes.end());
        parsed.push_back(std::move(rec));
    }
    records_ = std::move(parsed);
    if (errOut) errOut->clear();
    return true;
}

bool ScopedTokenRegistry::saveLocked(std::string* errOut) const {
    if (path_.empty()) {
        setErr(errOut, "no_storage_path");
        return false;
    }
    std::error_code ec;
    const std::filesystem::path parent = path_.parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, ec);

    std::ostringstream out;
    out << "v1\n";
    for (const auto& rec : records_) {
        std::vector<std::uint8_t> labelBytes(rec.label.begin(), rec.label.end());
        std::string labelB64;
        if (!labelBytes.empty() && !base64Encode(labelBytes, labelB64)) {
            setErr(errOut, "label_encode_failed");
            return false;
        }
        out << rec.tokenId << '\t' << scopeToString(rec.scope) << '\t' << (rec.revoked ? '1' : '0') << '\t'
            << rec.digestHex << '\t' << labelB64 << '\t' << (rec.allowPublicLockscreen ? '1' : '0') << '\n';
    }
    const std::string content = out.str();

    std::filesystem::path tmp = path_;
    tmp += ".tmp";
    {
        std::ofstream file(tmp, std::ios::binary | std::ios::trunc);
        if (!file) {
            setErr(errOut, "write_failed");
            return false;
        }
        file.write(content.data(), static_cast<std::streamsize>(content.size()));
        if (!file) {
            setErr(errOut, "write_failed");
            return false;
        }
    }
#ifndef _WIN32
    // Linux：注册表文件仅当前用户可读写（0600）。
    ::chmod(tmp.c_str(), S_IRUSR | S_IWUSR);
#endif
    std::filesystem::rename(tmp, path_, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        setErr(errOut, "rename_failed");
        return false;
    }
    if (errOut) errOut->clear();
    return true;
}

bool ScopedTokenRegistry::saveAtomic(std::string* errOut) {
    std::lock_guard<std::mutex> lock(mu_);
    return saveLocked(errOut);
}

}  // namespace vf_service
