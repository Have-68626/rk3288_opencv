// Task 4b（P-WIN-01）：WinJsonConfig 的文件 I/O 原语（自 WinJsonConfig.cpp 拆出，逻辑未改）。
#include "vf_service/WinJsonConfigInternal.h"

#include "vf_service/Platform.h"

#include <chrono>
#include <fstream>
#include <sstream>

namespace vf_service {
namespace detail {
constexpr std::uintmax_t kMaxConfigFileBytes = 10 * 1024 * 1024;      // 10MB max config file

bool readFileAll(const std::filesystem::path& p, std::string& out, std::string& err) {
    err.clear();
    out.clear();
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs) {
        err = "无法读取文件: " + p.string();
        return false;
    }
    std::error_code ec;
    const auto sz = std::filesystem::file_size(p, ec);
    if (!ec && sz > kMaxConfigFileBytes) {
        err = "文件超过大小上限 (" + std::to_string(kMaxConfigFileBytes / 1024 / 1024) + "MB)";
        return false;
    }
    if (!ec) {
        std::string data;
        data.resize(static_cast<std::size_t>(sz));
        ifs.read(data.data(), static_cast<std::streamsize>(data.size()));
        out = std::move(data);
    } else {
        // Fallback for special files where file_size fails
        std::ostringstream ss;
        ss << ifs.rdbuf();
        out = ss.str();
        if (out.size() > kMaxConfigFileBytes) {
            err = "文件超过大小上限";
            return false;
        }
    }
    return true;
}

bool writeFileAll(const std::filesystem::path& p, const std::string& data, std::string& err) {
    err.clear();
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        err = "无法写入文件: " + p.string();
        return false;
    }
    ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
    if (!ofs.good()) {
        err = "写入失败: " + p.string();
        return false;
    }
    return true;
}

// 密钥文件：写入后强制 0600（POSIX）。Windows 无操作，DPAPI 保护仍生效。
bool writeKeyFile(const std::filesystem::path& p, const std::string& data, std::string& err) {
    if (!writeFileAll(p, data, err)) return false;
    return platform::restrictFileOwnerOnly(p, err);
}

bool ensureParentDir(const std::filesystem::path& p, std::string& err) {
    err.clear();
    const auto dir = p.parent_path();
    if (dir.empty()) return true;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        err = "无法创建目录: " + dir.string();
        return false;
    }
    return true;
}

bool moveReplaceWriteThrough(const std::filesystem::path& src, const std::filesystem::path& dst, std::string& err) {
    if (!platform::replaceFileWriteThrough(src, dst, err)) {
        err = "MoveFileExW(REPLACE|WRITE_THROUGH) 失败（等价语义）: " + err;
        return false;
    }
    return true;
}

// 保全证据：把无法装载的 config.json 改名另存。命名对齐 Java 侧
// FeatureTemplateEncryptedStore.quarantine：<原文件名>.corrupt.<毫秒时间戳>，同目录。
// ⚠️ 与 Java 版有一处**语义差异，勿想当然**：Java 的 File.renameTo 在 Windows 上走 MoveFileW，
//    目标已存在时**失败**；而 C++ 的 std::filesystem::rename 按标准**替换**已存在的非目录文件
//    （MSVC 用 MoveFileExW + MOVEFILE_REPLACE_EXISTING）。所以「不覆盖更早的隔离证据」**不是**
//    rename 给的，而是下面那句 `exists(dst) → continue` 预探给的——**不要删掉它**。
// 另一处差异（有意更严）：失败必须回报调用方（Java 版忽略 renameTo 返回值），调用方据此做到
//    「隔离失败时不落盘默认值」。
// 返回 false 时 movedTo 无意义，err 说明原因。
bool quarantineConfigFile(const std::filesystem::path& p, std::filesystem::path& movedTo, std::string& err) {
    err.clear();
    movedTo.clear();
    const auto dir = p.parent_path();
    const std::string baseName = p.filename().string();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count();
    std::error_code ec;
    for (int attempt = 0; attempt < 100; ++attempt) {
        const std::filesystem::path dst = dir / (baseName + ".corrupt." + std::to_string(ms + attempt));
        // 先探存在性：本平台 rename 会**覆盖**已存在目标（与 Java 的 renameTo 相反），
        // 故必须自行探测，否则会销毁更早的隔离证据；冲突则换名重试。
        if (std::filesystem::exists(dst, ec)) continue;
        std::filesystem::rename(p, dst, ec);
        if (!ec) {
            movedTo = dst;
            return true;
        }
        err = "重命名失败: " + ec.message();
        return false;
    }
    err = "无法为隔离文件分配唯一名称（时间戳冲突）";
    return false;
}

}  // namespace detail
}  // namespace vf_service
