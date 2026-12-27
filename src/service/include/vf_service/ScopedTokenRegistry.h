#pragma once

#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace vf_service {

// A1-1（auth-model.md §9）：多级作用域枚举。
// - Anonymous：匿名白名单端点（health / acceleration）
// - Admin：既有环境变量凭据（VF_SERVICE_HTTP_AUTH_TOKEN，回退 RK_WCFR_HTTP_AUTH_TOKEN）
// - L0Read / L1Write：由 ScopedTokenRegistry 按消费方签发与吊销的作用域 Token
// - WsPskOnly：仅由 /ws/assistant 的 WS 双向 PSK 握手层强制鉴权，不接受 HTTP Bearer
enum class AuthScope { Anonymous, Admin, L0Read, L1Write, WsPskOnly };

// 注册表公开元数据：永不包含明文 token 或摘要。
struct ScopedTokenInfo {
    std::string tokenId;
    AuthScope scope = AuthScope::L0Read;
    std::string label;
    bool revoked = false;
    // R-06（auth-model.md §9.5）：L1 公开锁屏卡片能力位，默认 false、仅 Admin 签发时授予。
    bool allowPublicLockscreen = false;
};

// A1-1：L0Read / L1Write 作用域 Token 注册表。
// - 明文 Token 只在 issueToken 输出一次；内存与落盘文件只保存 SHA-256 摘要；
// - authenticate 使用恒定时间比较；吊销即时生效；
// - load() / saveAtomic() 提供原子持久化（Linux 落盘权限 0600）；
// - 全部公开方法线程安全。
class ScopedTokenRegistry {
public:
    explicit ScopedTokenRegistry(std::filesystem::path storagePath = {});

    // 只允许签发 L0Read / L1Write（Admin 凭据来自环境变量，不入注册表）。
    // allowPublicLockscreen 仅 L1Write 可携带（L0Read + true → capability_requires_l1_write）。
    bool issueToken(AuthScope scope, const std::string& label, std::string& tokenPlainOut,
                    std::string& tokenIdOut, std::string* errOut = nullptr,
                    bool allowPublicLockscreen = false);

    // 吊销后立即失效；未知 tokenId 返回 false。
    bool revokeToken(const std::string& tokenId, std::string* errOut = nullptr);

    // 仅返回 tokenId / scope / label / revoked（永不返回明文或摘要）。
    std::vector<ScopedTokenInfo> listTokens() const;

    // 恒定时间比对；命中未吊销的 L0Read / L1Write token 时回填 matchedScopeOut / labelOut，
    // 可选回填 tokenIdOut 与 allowPublicLockscreenOut（审计归属与能力位判定）。
    bool authenticate(const std::string& bearerToken, AuthScope& matchedScopeOut, std::string& labelOut,
                      std::string* tokenIdOut = nullptr, bool* allowPublicLockscreenOut = nullptr) const;

    bool load(std::string* errOut = nullptr);
    bool saveAtomic(std::string* errOut = nullptr);

private:
    struct Record {
        std::string tokenId;
        AuthScope scope = AuthScope::L0Read;
        std::string label;
        bool revoked = false;
        bool allowPublicLockscreen = false;
        std::string digestHex;  // SHA-256(明文 token) 的十六进制
    };

    bool saveLocked(std::string* errOut) const;

    std::filesystem::path path_;
    mutable std::mutex mu_;
    std::vector<Record> records_;
};

}  // namespace vf_service
