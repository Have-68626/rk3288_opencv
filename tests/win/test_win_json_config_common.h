#include "vf_service/WinJsonConfig.h"
#include "vf_service/JsonLite.h"
#include "vf_service/JsonSchemaValidator.h"
#include "vf_service/WinCrypto.h"  // A6：按既有加密格式构造 postUrl 加密对象（验证「先解密再校验」）

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <io.h>  // MSVC: _dup/_dup2/_close/_fileno（FACE-CONFIG-012 stderr 重定向捕获）
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace cfgtest {

// RK_WCFR_CONFIG 环境变量注入临时 config.json 路径（defaultConfigPath 读取）。
// 析构时删除环境变量，避免污染同进程其他测试的 WinJsonConfigStore 构造。
struct ConfigEnvGuard {
    explicit ConfigEnvGuard(const std::filesystem::path& cfgPath) {
        SetEnvironmentVariableW(L"RK_WCFR_CONFIG", cfgPath.wstring().c_str());
    }
    ~ConfigEnvGuard() { SetEnvironmentVariableW(L"RK_WCFR_CONFIG", NULL); }
};

inline std::filesystem::path makeTempDir(const std::string& suffix) {
    const auto base = std::filesystem::temp_directory_path() / "rk3288_opencv_win_json_config_tests";
    std::error_code ec;
    std::filesystem::create_directories(base, ec);
    const auto dir = base / suffix;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

// 外部写入：追加空白到 config.json 触发 mtime 变化（JSON 尾随空白合法，语义不变）。
// 追加写后显式设置 mtime +2s：reloadFromDisk 做 lastWriteTime_ == wt 精确比较，
// 粗粒度文件系统（FAT 2s 粒度）或两次写入落同一 tick 时追加写不会刷新 mtime，
// 导致 applied=false 的 flaky（B06-015 遗留）。必须先 close 落盘再设 mtime：
// 若流仍打开，析构 flush 会把 mtime 覆盖回写入时刻，+2s 被抹掉（首版修复教训）；
// 且以写入后的实际 mtime 为基准（而非 now）加 2s，保证与 store 初始化记录必然不同。
inline bool touchConfigFile(const std::filesystem::path& cfgPath) {
    std::ofstream f(cfgPath, std::ios::app | std::ios::binary);
    if (!f.is_open()) return false;
    f << " \n";
    if (!f) { f.close(); return false; }
    f.close();
    // error_code 重载：与生产 WinJsonConfig.cpp 一致，失败返回 false 而非抛异常中止测试
    std::error_code ec;
    const auto base = std::filesystem::last_write_time(cfgPath, ec);
    if (ec) return false;
    std::filesystem::last_write_time(cfgPath, base + std::chrono::seconds(2), ec);
    return !ec;
}

// 把文件 mtime 拨快 +2s（以当前实际 mtime 为基准）。用于「已整份覆盖写入新内容」的场景：
// reloadFromDisk 做 lastWriteTime_ == wt 精确比较，粗粒度文件系统（FAT 2s 粒度）或两次写入落同一
// tick 时，覆盖写不会刷新出与 store 记录不同的 mtime，导致 applied=false 的 flaky。须在关闭写流
// 之后调用（touchConfigFile 的同因教训：流仍打开时析构 flush 会把 mtime 覆盖回写入时刻）。
inline bool bumpMtimePlus2s(const std::filesystem::path& p) {
    std::error_code ec;
    const auto base = std::filesystem::last_write_time(p, ec);
    if (ec) return false;
    std::filesystem::last_write_time(p, base + std::chrono::seconds(2), ec);
    return !ec;
}

// 列出目录下所有 "config.json.corrupt." 前缀文件（FACE-CONFIG-001 隔离命名含毫秒时间戳 ⇒ 不得硬编码文件名）。
inline std::vector<std::filesystem::path> listCorruptConfigs(const std::filesystem::path& dir) {
    std::vector<std::filesystem::path> out;
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
        if (e.path().filename().string().rfind("config.json.corrupt.", 0) == 0) out.push_back(e.path());
    }
    return out;
}

// 读文件全部内容（失败返回 false）。用于逐字节比对隔离产物。
inline bool readAllText(const std::filesystem::path& p, std::string& out) {
    out.clear();
    std::ifstream in(p, std::ios::binary);
    if (!in.is_open()) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

// 覆盖写文件全部内容（失败返回 false）。
inline bool writeAllText(const std::filesystem::path& p, const std::string& data) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return false;
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(out);
}

// FACE-CONFIG-012：把 stderr（含 std::cerr）重定向到文件以捕获 initialize 的独立可见通道输出。
// 捕获手段**照抄** tests/win/test_frame_pipeline_reload.cpp 的 _dup/_dup2/freopen 三连（MSVC fd 语义）：
//   fflush(stdout)/fflush(stderr)/cerr.flush() → _dup 保存原 fd → freopen 指向捕获文件 → 收尾 _dup2 还原。
// 与先例的差异（本文件是 return-false 风格、存在大量提前 return）：改用 **RAII** 守卫，保证任何提前
//   return（甚至中途断言失败）都还原 stderr——否则 fd 2 会永久指向捕获文件，后续用例输出全部丢失。
struct StderrCapture {
    int savedFd = -1;
    bool active = false;
    std::filesystem::path path;

    explicit StderrCapture(const std::filesystem::path& p) : path(p) {
        fflush(stdout);
        fflush(stderr);
        std::cerr.flush();
        savedFd = _dup(_fileno(stderr));
        if (savedFd < 0) return;
        if (freopen(path.string().c_str(), "w", stderr) == nullptr) {
            _close(savedFd);
            savedFd = -1;
            return;
        }
        active = true;
    }
    // 结束捕获：flush 后还原 stderr，再读回捕获文本（空串 = 捕获不可用或确无输出）。
    std::string finish() {
        if (!active) return std::string();
        fflush(stderr);
        std::cerr.flush();
        _dup2(savedFd, _fileno(stderr));
        _close(savedFd);
        savedFd = -1;
        active = false;
        std::string out;
        std::ifstream in(path, std::ios::binary);
        if (in.is_open()) out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        return out;
    }
    ~StderrCapture() {
        if (!active) return;
        // 兜底还原（用例未调 finish 就提前 return 时）。
        fflush(stderr);
        std::cerr.flush();
        _dup2(savedFd, _fileno(stderr));
        _close(savedFd);
    }
};

// 文件的唯一标识（卷序列号 + 文件索引）。重命名（移动）只改目录项、保留 MFT 记录（索引不变）；
// 拷贝会新建文件、得到不同标识。用于判别隔离是「改名（移动）」还是「拷贝」。
struct FileId {
    DWORD volume = 0;
    DWORD indexHigh = 0;
    DWORD indexLow = 0;
};

inline bool fileIdOf(const std::filesystem::path& p, FileId& idOut) {
    const HANDLE h = CreateFileW(p.wstring().c_str(), 0,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION info{};
    const bool ok = GetFileInformationByHandle(h, &info) != FALSE;
    CloseHandle(h);
    if (!ok) return false;
    idOut.volume = info.dwVolumeSerialNumber;
    idOut.indexHigh = info.nFileIndexHigh;
    idOut.indexLow = info.nFileIndexLow;
    return true;
}

inline bool sameFileId(const FileId& a, const FileId& b) {
    return a.volume == b.volume && a.indexHigh == b.indexHigh && a.indexLow == b.indexLow;
}

// A6：按 WinJsonConfig 的既有加密格式，用 store 的密钥文件构造一个 postUrl 加密对象 JSON 片段。
// 目的：验证后端对**加密对象**先解密出候选明文再校验 scheme（不能对 ciphertext 做 scheme 匹配或放行）。
// 密钥文件为 DPAPI 保护的 base64(32B AES 主密钥)（与 defaultKeyPath 同布局）。
inline bool buildEncryptedPostUrlObject(const std::filesystem::path& keyPath, const std::string& plaintext,
                                 const std::string& aad, std::string& outJsonFragment) {
    std::string b64;
    if (!readAllText(keyPath, b64)) return false;
    std::vector<std::uint8_t> prot, key;
    if (!vf_service::base64Decode(b64, prot)) return false;
    std::string err;
    if (!vf_service::dpapiUnprotect(prot, key, err)) return false;
    if (key.size() != 32) return false;
    std::vector<std::uint8_t> plain(plaintext.begin(), plaintext.end());
    vf_service::AesGcmCiphertext ct;
    if (!vf_service::aes256gcmEncrypt(key, plain, ct, err, aad)) return false;
    std::string n, c, t;
    if (!vf_service::base64Encode(ct.nonce, n)) return false;
    if (!vf_service::base64Encode(ct.ciphertext, c)) return false;
    if (!vf_service::base64Encode(ct.tag, t)) return false;
    outJsonFragment = "{\"v\":1,\"alg\":\"AES-256-GCM\",\"nonce\":\"" + n +
                      "\",\"ciphertext\":\"" + c + "\",\"tag\":\"" + t + "\"}";
    return true;
}

// M2-2b：通用环境变量守卫——构造时保存旧值并写入新值（value==nullptr 表示清空），
// 析构时还原。用于把 APPDATA 指向临时目录、或隔离 VF_SERVICE_CONFIG/RK_WCFR_CONFIG。
struct EnvVarGuard {
    std::wstring name_;
    std::wstring saved_;
    bool had_ = false;
    EnvVarGuard(const wchar_t* name, const wchar_t* value) : name_(name) {
        const DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
        if (n > 0) {
            saved_.resize(n);
            const DWORD got = GetEnvironmentVariableW(name, saved_.data(), n);
            saved_.resize(got);
            had_ = true;
        }
        SetEnvironmentVariableW(name, value);
    }
    ~EnvVarGuard() { SetEnvironmentVariableW(name_.c_str(), had_ ? saved_.c_str() : nullptr); }
};

}  // namespace cfgtest
