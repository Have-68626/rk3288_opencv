// Task W2-1（W-04 / 选项 A 便携隔离契约）：ServiceGuardCore 的 Windows 实现。
//
// 关键约定（与 Controller 裁决一致）：
//  - 所有 Win32 HANDLE 走本地 ScopedWinHandle RAII；不出现裸 fopen/open/socket/malloc。
//  - 子进程固定 <exeDir>/win_local_service.exe（或测试接缝 engineExe），参数逐个按 Windows
//    命令行引号规则拼接，绝不经过 cmd/shell。
//  - CREATE_SUSPENDED 创建 → 挂带 KILL_ON_JOB_CLOSE 的 Job Object → ResumeThread，
//    消除「子进程先跑、再挂 Job」的孤儿窗口；Job 关闭即整棵子进程树被杀。
//  - 具名停止事件 Local\vf_service_guard_stop_<pid>_<seq> 唯一化（同进程多实例/并行测试不冲突）。
//  - 人工 stopEngine 置 manualStop_，之后任何 supervisor tick 都不得再自动重启，直到显式 start。
//  - guard token 只在内存与文件间流转；日志读取线程对行做脱敏，绝不把原文写进错误/日志。
//  - 非 Windows 分支仅提供最小桩，保证该 TU 误入其它平台编译时语法安全（Linux 不编本文件）。

#include "ServiceGuardCore.h"

#include "vf_service/Platform.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <deque>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <aclapi.h>
#include <bcrypt.h>
#endif

#ifndef BUILD_ID
#define BUILD_ID "unknown-dev"
#endif

namespace vf_service::guard {

namespace {

constexpr std::uint64_t kMaxLogBytes = 2ULL * 1024ULL * 1024ULL;
constexpr std::size_t kMaxTailLines = 1000;
constexpr std::uint64_t kMaxTokenBytesInFile = 256;
constexpr std::uint64_t kMinTokenBytesInFile = 32;
constexpr wchar_t kTokenFileName[] = L"guard_token.txt";
constexpr wchar_t kLogFileName[] = L"engine.log";
constexpr wchar_t kEngineExeName[] = L"win_local_service.exe";

// 进程级具名事件序号：同一测试/守护进程内多个 core 实例也取到不同事件名，避免互相踩踏。
std::atomic<std::uint64_t> g_eventSeq{0};

}  // namespace

#ifdef _WIN32

namespace {

// Win32 句柄 RAII：析构即 CloseHandle；禁止拷贝、允许移动。
struct ScopedWinHandle {
    HANDLE h = nullptr;

    ScopedWinHandle() = default;
    explicit ScopedWinHandle(HANDLE value) : h(value) {}
    ~ScopedWinHandle() { reset(); }
    ScopedWinHandle(const ScopedWinHandle&) = delete;
    ScopedWinHandle& operator=(const ScopedWinHandle&) = delete;
    ScopedWinHandle(ScopedWinHandle&& other) noexcept : h(other.h) { other.h = nullptr; }
    ScopedWinHandle& operator=(ScopedWinHandle&& other) noexcept {
        if (this != &other) {
            reset();
            h = other.h;
            other.h = nullptr;
        }
        return *this;
    }
    void reset(HANDLE value = nullptr) {
        if (h != nullptr && h != INVALID_HANDLE_VALUE) CloseHandle(h);
        h = value;
    }
    HANDLE get() const { return h; }
    bool valid() const { return h != nullptr && h != INVALID_HANDLE_VALUE; }
    explicit operator bool() const { return valid(); }
};

std::wstring readEnvVar(const wchar_t* name) {
    const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0) return {};
    std::wstring value(needed, L'\0');
    const DWORD got = GetEnvironmentVariableW(name, value.data(), needed);
    if (got == 0 || got >= needed) return {};
    value.resize(got);
    return value;
}

// 命令行参数转义：遵循 CommandLineToArgvW / MSVC CRT 规则（双引号 + 反斜杠计数）。
std::wstring quoteArg(const std::wstring& arg) {
    if (arg.empty()) return L"\"\"";
    bool needsQuote = false;
    for (const wchar_t c : arg) {
        if (c == L' ' || c == L'\t' || c == L'"' || c == L'\n' || c == L'\v') {
            needsQuote = true;
            break;
        }
    }
    if (!needsQuote) return arg;
    std::wstring out;
    out.push_back(L'"');
    std::size_t backslashes = 0;
    for (const wchar_t c : arg) {
        if (c == L'\\') {
            ++backslashes;
            continue;
        }
        if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            backslashes = 0;
            continue;
        }
        if (backslashes > 0) {
            out.append(backslashes, L'\\');
            backslashes = 0;
        }
        out.push_back(c);
    }
    // 结尾反斜杠必须加倍，否则会转义掉收尾引号。
    if (backslashes > 0) out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

std::string toLowerAscii(const std::string& text) {
    std::string out = text;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string replaceAll(std::string text, const std::string& from, const std::string& to) {
    if (from.empty()) return text;
    std::size_t pos = 0;
    while ((pos = text.find(from, pos)) != std::string::npos) {
        text.replace(pos, from.size(), to);
        pos += to.size();
    }
    return text;
}

// 把 `<key><value>` 形态里的 value 替换成 [REDACTED]；value 到空白/引号/分隔符为止。
void maskKeyValue(std::string& line, const std::string& keyLower, bool skipSpacesAfterKey) {
    const std::string kMask = "[REDACTED]";
    std::size_t search = 0;
    for (;;) {
        // 每次替换后长度变化，重新计算小写视图（行很短，代价可忽略）。
        const std::string lower = toLowerAscii(line);
        const std::size_t pos = lower.find(keyLower, search);
        if (pos == std::string::npos) return;
        std::size_t valueStart = pos + keyLower.size();
        if (skipSpacesAfterKey) {
            while (valueStart < line.size() && (line[valueStart] == ' ' || line[valueStart] == '\t')) ++valueStart;
        }
        std::size_t valueEnd = valueStart;
        while (valueEnd < line.size()) {
            const char c = line[valueEnd];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '"' || c == '\'' ||
                c == ',' || c == ';' || c == '&' || c == '}' || c == ']') {
                break;
            }
            ++valueEnd;
        }
        if (valueEnd == valueStart) {
            search = valueStart;
            continue;
        }
        if (line.compare(valueStart, valueEnd - valueStart, kMask) == 0) {
            search = valueEnd;
            continue;
        }
        line.replace(valueStart, valueEnd - valueStart, kMask);
        search = valueStart + kMask.size();
    }
}

// 日志行脱敏：当前 guard token 任意出现、Bearer 凭据、X-VF-Guard-Token 头值、
// 常见 token=/password=/secret= 键值与 JSON 同名字段。
std::string redactLine(std::string line, const std::string& token) {
    if (!token.empty()) line = replaceAll(std::move(line), token, "[REDACTED]");
    maskKeyValue(line, "bearer ", false);
    maskKeyValue(line, "x-vf-guard-token:", true);
    maskKeyValue(line, "token=", false);
    maskKeyValue(line, "password=", false);
    maskKeyValue(line, "secret=", false);
    maskKeyValue(line, "\"token\":\"", false);
    maskKeyValue(line, "\"password\":\"", false);
    maskKeyValue(line, "\"secret\":\"", false);
    // JSON 形态的守护头（含冒号后带空格的常见序列化变体）。
    maskKeyValue(line, "\"x-vf-guard-token\":\"", false);
    maskKeyValue(line, "\"x-vf-guard-token\": \"", true);
    return line;
}

bool isHexToken(const std::string& token) {
    if (token.size() < kMinTokenBytesInFile || token.size() > kMaxTokenBytesInFile) return false;
    for (const char c : token) {
        const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!hex) return false;
    }
    return true;
}

std::string readTokenFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    std::string text = ss.str();
    std::size_t begin = 0;
    while (begin < text.size() && (text[begin] == ' ' || text[begin] == '\t' || text[begin] == '\r' || text[begin] == '\n')) {
        ++begin;
    }
    std::size_t end = text.size();
    while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r' || text[end - 1] == '\n')) {
        --end;
    }
    return text.substr(begin, end - begin);
}

// 32 字节 CSPRNG → 64 字符 hex；失败返回空并写 err（不含任何密钥材料）。
std::string generateTokenHex(std::string& err) {
    constexpr std::size_t kTokenBytes = 32;
    unsigned char buffer[kTokenBytes] = {};
    const NTSTATUS status = BCryptGenRandom(nullptr, buffer, static_cast<ULONG>(kTokenBytes),
                                            BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (status != 0) {
        err = "bcrypt_gen_random_failed status=" + std::to_string(static_cast<long long>(status));
        return {};
    }
    static const char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(kTokenBytes * 2);
    for (const unsigned char b : buffer) {
        hex.push_back(kHex[b >> 4]);
        hex.push_back(kHex[b & 0x0F]);
    }
    return hex;
}

// 先写同目录临时文件再 MoveFileExW(REPLACE_EXISTING|WRITE_THROUGH) 原子替换，
// 避免半截 token 文件被并发读者当成有效值。
bool writeTokenFileAtomic(const std::filesystem::path& tokenFile, const std::string& token, std::string& err) {
    // 临时文件名带 pid + 进程内序号：并发冷启动或重入时各写各的临时文件，不会互相覆盖
    // 到一半再被对方 MoveFile 走（内容失配）。
    static std::atomic<std::uint64_t> tmpSeq{0};
    const std::wstring suffix = L"." + std::to_wstring(static_cast<unsigned long>(GetCurrentProcessId())) + L"." +
                                std::to_wstring(++tmpSeq) + L".tmp";
    const std::filesystem::path tmp = tokenFile.parent_path() / (tokenFile.filename().wstring() + suffix);
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            err = "token_tmp_open_failed";
            return false;
        }
        out.write(token.data(), static_cast<std::streamsize>(token.size()));
        out.flush();
        if (!out) {
            err = "token_tmp_write_failed";
            return false;
        }
    }
    if (MoveFileExW(tmp.wstring().c_str(), tokenFile.wstring().c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == FALSE) {
        err = "token_atomic_replace_failed code=" + std::to_string(static_cast<unsigned long>(GetLastError()));
        DeleteFileW(tmp.wstring().c_str());
        return false;
    }
    return true;
}

// 非便携私有目录/文件收紧 ACL：去除继承，仅当前进程用户完全控制。
// 失败只登记不崩溃（调用方记为最近错误），因为受限账户/特殊文件系统上 ACL API 可能被拒绝。
bool tightenAclOwnerOnly(const std::filesystem::path& path) {
    HANDLE rawToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &rawToken)) return false;
    ScopedWinHandle token(rawToken);
    DWORD needed = 0;
    GetTokenInformation(token.get(), TokenUser, nullptr, 0, &needed);
    if (needed == 0) return false;
    std::vector<unsigned char> buffer(needed);
    if (!GetTokenInformation(token.get(), TokenUser, buffer.data(), needed, &needed)) return false;
    const auto* user = reinterpret_cast<const TOKEN_USER*>(buffer.data());

    EXPLICIT_ACCESS_W access{};
    access.grfAccessPermissions = GENERIC_ALL;
    access.grfAccessMode = SET_ACCESS;
    access.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
    access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    access.Trustee.TrusteeType = TRUSTEE_IS_USER;
    access.Trustee.ptstrName = reinterpret_cast<LPWSTR>(const_cast<PSID>(user->User.Sid));

    PACL dacl = nullptr;
    if (SetEntriesInAclW(1, &access, nullptr, &dacl) != ERROR_SUCCESS) return false;
    std::wstring wide = path.wstring();
    const DWORD rc = SetNamedSecurityInfoW(wide.data(), SE_FILE_OBJECT,
                                           DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                           nullptr, nullptr, dacl, nullptr);
    LocalFree(dacl);
    return rc == ERROR_SUCCESS;
}

std::uint16_t parsePortFromArgs(const std::vector<std::string>& args) {
    for (std::size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] != "--port") continue;
        const std::string& value = args[i + 1];
        if (value.empty()) return 0;
        long long port = 0;
        for (const char c : value) {
            if (c < '0' || c > '9') return 0;
            port = port * 10 + (c - '0');
            if (port > 65535) return 0;
        }
        if (port >= 1 && port <= 65535) return static_cast<std::uint16_t>(port);
    }
    return 0;
}

// 单实例互斥量名基于规范化 guardDir 的 64 位 FNV-1a 哈希（大小写不敏感）：
// 同一数据目录拒绝第二实例；不同便携目录/并行测试互不干扰。
std::uint64_t hashPathForMutex(const std::filesystem::path& path) {
    std::error_code ec;
    std::filesystem::path abs = std::filesystem::absolute(path, ec);
    if (ec) abs = path;
    std::wstring text = abs.lexically_normal().wstring();
    for (wchar_t& c : text) c = static_cast<wchar_t>(towlower(c));
    std::uint64_t h = 1469598103934665603ULL;
    for (const wchar_t c : text) {
        h ^= static_cast<std::uint64_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

std::wstring toHex16(std::uint64_t value) {
    static const wchar_t kDigits[] = L"0123456789abcdef";
    std::wstring out(16, L'0');
    for (int i = 15; i >= 0; --i) {
        out[static_cast<std::size_t>(i)] = kDigits[value & 0xF];
        value >>= 4;
    }
    return out;
}

}  // namespace

struct ServiceGuardCore::Impl {
    explicit Impl(GuardConfig config) : cfg(std::move(config)) {}

    GuardConfig cfg;
    GuardPaths paths;

    mutable std::mutex mu_;  // 状态快照/生命周期
    std::mutex spawnMu_;     // 串行化 start/stop/spawn：stop 持锁期间不允许新进程落地
    mutable std::mutex logMu_;  // 日志文件读写（tailLogs 为 const 快照读）
    std::mutex threadMu_;    // 后台线程句柄
    std::condition_variable stateCv_;

    ScopedWinHandle singletonMutex_;
    bool initialized_ = false;
    std::string lastError_;
    std::string guardToken_;

    // 子进程与监督状态（均受 mu_ 保护）
    ScopedWinHandle job_;
    ScopedWinHandle process_;
    ScopedWinHandle processWait_;  // 监督线程取走等待；避免与 stopEngine 竞争关闭句柄
    ScopedWinHandle stopEvent_;
    bool running_ = false;
    bool backoffPending_ = false;
    bool terminatedByTimeout_ = false;
    std::int64_t backoffDeadlineMs_ = 0;
    std::int64_t processStartMs_ = 0;
    std::uint32_t consecutiveFailures_ = 0;
    std::uint32_t restartCount_ = 0;
    std::uint64_t pid_ = 0;
    std::uint16_t port_ = 0;
    std::string version_ = BUILD_ID;
    std::string health_ = "stopped";
    std::string lastExitReason_;
    std::uint64_t nextRestartDelayMs_ = 0;

    std::atomic<bool> manualStop_{false};
    std::atomic<bool> supervisorStop_{false};
    std::thread supervisor_;
    std::thread logThread_;

    std::int64_t clockMs() const {
        if (cfg.monotonicClockMs) return cfg.monotonicClockMs();
        return static_cast<std::int64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch())
                .count());
    }

    void setError(const std::string& message) {
        std::lock_guard<std::mutex> lock(mu_);
        lastError_ = message;
    }

    // 调用方须已持 mu_。
    bool initializeLocked(std::string& err) {
        if (initialized_) {
            err.clear();
            return true;
        }
        const GuardPaths resolved = resolveGuardPaths(cfg);
        if (resolved.guardDir.empty()) {
            err = "guard_dir_unresolved";
            lastError_ = err;
            return false;
        }
        paths = resolved;

        // 单实例互斥量最先获取：目录/ACL/token/日志等一切写操作都在持锁之后。
        // 第二实例在这里立即失败，不创建任何目录、不读改 token、不留临时文件。
        const std::wstring mutexName = L"Local\\vf_service_guard_singleton_" + toHex16(hashPathForMutex(paths.guardDir));
        const HANDLE mutex = CreateMutexW(nullptr, TRUE, mutexName.c_str());
        if (mutex == nullptr) {
            err = "singleton_mutex_create_failed code=" + std::to_string(static_cast<unsigned long>(GetLastError()));
            lastError_ = err;
            return false;
        }
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            CloseHandle(mutex);
            err = "singleton_already_running";
            lastError_ = err;
            return false;
        }
        singletonMutex_.reset(mutex);
        // 已持锁后若后续初始化失败，必须释放互斥量，避免本实例残锁阻塞重试/后续进程。
        const auto releaseMutexOnFailure = [this]() {
            if (singletonMutex_.valid()) {
                ReleaseMutex(singletonMutex_.get());
                singletonMutex_.reset();
            }
        };

        std::error_code ec;
        std::filesystem::create_directories(paths.guardDir, ec);
        if (!std::filesystem::is_directory(paths.guardDir, ec)) {
            err = "guard_dir_create_failed";
            lastError_ = err;
            releaseMutexOnFailure();
            return false;
        }
        // 非便携模式下私有目录应只允许当前用户访问；失败只记录，不阻断守护启动。
        if (!cfg.portableMode) {
            if (!tightenAclOwnerOnly(paths.guardDir)) {
                lastError_ = "acl_tighten_failed dir";
            }
        }

        // token：存在且形如 hex 就复用，否则重新生成并原子落盘。
        std::string token;
        if (std::filesystem::exists(paths.tokenFile, ec)) token = readTokenFile(paths.tokenFile);
        if (!isHexToken(token)) {
            token = generateTokenHex(err);
            if (token.empty()) {
                lastError_ = err;
                releaseMutexOnFailure();
                return false;
            }
            if (!writeTokenFileAtomic(paths.tokenFile, token, err)) {
                lastError_ = err;
                releaseMutexOnFailure();
                return false;
            }
            if (!cfg.portableMode && !tightenAclOwnerOnly(paths.tokenFile)) {
                lastError_ = "acl_tighten_failed token";
            }
        }
        guardToken_ = token;
        port_ = parsePortFromArgs(cfg.engineArgs);
        // 日志文件在初始化即落盘（空文件）：tailLogs/运维探活可立即定位文件是否存在，
        // 不依赖子进程是否已经输出第一行。
        if (!std::filesystem::exists(paths.logFile, ec)) {
            std::ofstream touch(paths.logFile, std::ios::binary | std::ios::app);
            if (touch && !cfg.portableMode && !tightenAclOwnerOnly(paths.logFile)) {
                lastError_ = "acl_tighten_failed log";
            }
        }

        health_ = "stopped";
        initialized_ = true;
        lastError_.clear();
        err.clear();
        return true;
    }

    void ensureSupervisorStarted() {
        std::lock_guard<std::mutex> lock(threadMu_);
        if (supervisor_.joinable()) return;
        supervisorStop_.store(false);
        supervisor_ = std::thread([this]() { superviseLoop(); });
    }

    void joinSupervisor() {
        std::thread t;
        {
            std::lock_guard<std::mutex> lock(threadMu_);
            t = std::move(supervisor_);
        }
        if (t.joinable()) t.join();
    }

    void joinLogThread() {
        std::thread t;
        {
            std::lock_guard<std::mutex> lock(threadMu_);
            t = std::move(logThread_);
        }
        if (t.joinable()) t.join();
    }

    void startLogThread(ScopedWinHandle readEnd) {
        // 上一轮读线程必须先退出再覆盖 threadMu_ 下的句柄；此时上一子进程已回收 ⇒ 管道已 EOF。
        joinLogThread();
        std::lock_guard<std::mutex> lock(threadMu_);
        logThread_ = std::thread([this, end = std::move(readEnd)]() mutable {
            logReaderMain(std::move(end));
        });
    }

    void logReaderMain(ScopedWinHandle readEnd) {
        char buffer[4096];
        std::string pending;
        for (;;) {
            DWORD got = 0;
            const BOOL ok = ReadFile(readEnd.get(), buffer, sizeof(buffer), &got, nullptr);
            if (!ok || got == 0) break;
            pending.append(buffer, got);
            std::size_t nl = std::string::npos;
            while ((nl = pending.find('\n')) != std::string::npos) {
                std::string line = pending.substr(0, nl);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                appendLogLine(line);
                pending.erase(0, nl + 1);
            }
            // 超长无换行输出（如 base64 大块）也必须落盘，避免内存无界增长。
            if (pending.size() > 64 * 1024) {
                appendLogLine(pending);
                pending.clear();
            }
        }
        if (!pending.empty()) appendLogLine(pending);
    }

    void rotateLogLocked() {
        std::wstring rotated = paths.logFile.wstring() + L".1";
        // Windows 上先删旧档再改名：避免旧 .1 只读/占用时 MOVEFILE_REPLACE_EXISTING 失败。
        DeleteFileW(rotated.c_str());
        if (MoveFileExW(paths.logFile.wstring().c_str(), rotated.c_str(), MOVEFILE_REPLACE_EXISTING) == FALSE) {
            // 轮转失败不阻断日志写入：退化为继续追加当前文件。
        }
    }

    void appendLogLine(const std::string& raw) {
        std::lock_guard<std::mutex> lock(logMu_);
        if (paths.logFile.empty()) return;
        // guardToken_ 在 initialize 后只读，无需额外加锁；永不把 token 原文写下。
        const std::string line = redactLine(raw, guardToken_) + "\n";
        std::error_code ec;
        std::uintmax_t size = 0;
        if (std::filesystem::exists(paths.logFile, ec)) {
            size = std::filesystem::file_size(paths.logFile, ec);
            if (ec) size = 0;
        }
        if (size > 0 && size + line.size() > kMaxLogBytes) rotateLogLocked();
        // 每次 append 开闭：规避 Windows 上对仍打开文件改名会冲突（同 EventLogger 轮转注释）。
        std::ofstream out(paths.logFile, std::ios::binary | std::ios::app);
        if (out) out.write(line.data(), static_cast<std::streamsize>(line.size()));
    }

    // 调用方须已持 spawnMu_。
    void scheduleSpawnFailureBackoff() {
        if (manualStop_.load() || supervisorStop_.load()) return;
        const std::int64_t now = clockMs();
        std::lock_guard<std::mutex> lock(mu_);
        consecutiveFailures_ += 1;
        const std::uint64_t delay = ServiceGuardCore::backoffDelayMsForFailure(consecutiveFailures_);
        nextRestartDelayMs_ = delay;
        backoffDeadlineMs_ = now + static_cast<std::int64_t>(delay);
        backoffPending_ = true;
        health_ = "backoff";
        lastExitReason_ = "spawn_failed";
        stateCv_.notify_all();
    }

    // 调用方须已持 spawnMu_。成功发布状态后返回 true；失败置 lastError（isRestart 时安排退避）。
    bool spawnEngineLocked(bool isRestart) {
        if (manualStop_.load() || supervisorStop_.load()) return false;

        const std::filesystem::path enginePath =
            cfg.engineExe.empty() ? (cfg.exeDir / kEngineExeName) : cfg.engineExe;
        std::error_code ec;
        if (enginePath.empty() || !std::filesystem::exists(enginePath, ec)) {
            setError("engine_exe_missing");
            if (isRestart) scheduleSpawnFailureBackoff();
            return false;
        }

        // 1) 具名停止事件（手动重置）：唯一化名字，立即创建，保证子进程启动后 OpenEvent 必成功。
        const std::wstring eventName = L"Local\\vf_service_guard_stop_" +
                                       std::to_wstring(static_cast<unsigned long>(GetCurrentProcessId())) + L"_" +
                                       std::to_wstring(++g_eventSeq);
        ScopedWinHandle stopEvent(CreateEventW(nullptr, TRUE, FALSE, eventName.c_str()));
        if (!stopEvent) {
            setError("stop_event_create_failed code=" + std::to_string(static_cast<unsigned long>(GetLastError())));
            if (isRestart) scheduleSpawnFailureBackoff();
            return false;
        }

        // 2) Job Object：KILL_ON_JOB_CLOSE ⇒ guard 退出/崩溃时 OS 回收整棵引擎进程树。
        ScopedWinHandle job(CreateJobObjectW(nullptr, nullptr));
        if (!job) {
            setError("job_object_create_failed code=" + std::to_string(static_cast<unsigned long>(GetLastError())));
            if (isRestart) scheduleSpawnFailureBackoff();
            return false;
        }
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jobInfo{};
        jobInfo.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &jobInfo, sizeof(jobInfo)) == FALSE) {
            setError("job_object_configure_failed code=" +
                     std::to_string(static_cast<unsigned long>(GetLastError())));
            if (isRestart) scheduleSpawnFailureBackoff();
            return false;
        }

        // 3) stdout/stderr 重定向管道：读端归日志线程，写端交给子进程并在创建后立即关闭父副本。
        SECURITY_ATTRIBUTES inheritable{};
        inheritable.nLength = sizeof(inheritable);
        inheritable.bInheritHandle = TRUE;
        HANDLE rawRead = nullptr;
        HANDLE rawWrite = nullptr;
        if (CreatePipe(&rawRead, &rawWrite, &inheritable, 0) == FALSE) {
            setError("pipe_create_failed code=" + std::to_string(static_cast<unsigned long>(GetLastError())));
            if (isRestart) scheduleSpawnFailureBackoff();
            return false;
        }
        ScopedWinHandle readEnd(rawRead);
        ScopedWinHandle writeEnd(rawWrite);
        if (SetHandleInformation(readEnd.get(), HANDLE_FLAG_INHERIT, 0) == FALSE) {
            // 读端若仍可继承，子进程会持有自己 stdout 的读端 ⇒ 永无 EOF，读线程无法退出。
            setError("pipe_inherit_flag_failed code=" + std::to_string(static_cast<unsigned long>(GetLastError())));
            if (isRestart) scheduleSpawnFailureBackoff();
            return false;
        }

        // stdin 给 NUL 设备：STARTF_USESTDHANDLES 下三个句柄都应为有效可继承句柄，
        // 否则子进程直到被测路径之外的地方才暴露问题。
        ScopedWinHandle nulIn(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                          &inheritable, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));

        // 4) 命令行：exe 与参数逐个加引号拼接；最后一对参数是内部隐藏通道 --guard-stop-event。
        std::vector<std::string> args = cfg.engineArgs;
        args.push_back("--guard-stop-event");
        args.push_back(platform::utf8FromWide(eventName));
        std::wstring cmdLine = quoteArg(enginePath.wstring());
        for (const auto& arg : args) {
            cmdLine.push_back(L' ');
            cmdLine += quoteArg(platform::wideFromUtf8(arg));
        }

        // 5) 暂停态创建 → 挂 Job → 恢复：消除子进程抢跑导致挂不上的孤儿窗口。
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = writeEnd.get();
        si.hStdError = writeEnd.get();
        si.hStdInput = nulIn.valid() ? nulIn.get() : nullptr;
        PROCESS_INFORMATION pi{};
        const std::wstring cwd = cfg.exeDir.empty() ? std::wstring() : cfg.exeDir.wstring();
        const BOOL created = CreateProcessW(enginePath.wstring().c_str(), cmdLine.data(), nullptr, nullptr, TRUE,
                                            CREATE_SUSPENDED | CREATE_NEW_PROCESS_GROUP | CREATE_NO_WINDOW,
                                            nullptr, cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
        // 无论成功失败，父进程都必须关写端，否则子进程退出后读线程等不到 EOF。
        writeEnd.reset();
        nulIn.reset();
        if (created == FALSE) {
            setError("engine_create_process_failed code=" +
                     std::to_string(static_cast<unsigned long>(GetLastError())));
            if (isRestart) scheduleSpawnFailureBackoff();
            return false;
        }
        ScopedWinHandle proc(pi.hProcess);
        ScopedWinHandle thread(pi.hThread);

        if (AssignProcessToJobObject(job.get(), proc.get()) == FALSE) {
            const DWORD code = GetLastError();
            TerminateProcess(proc.get(), 1);
            WaitForSingleObject(proc.get(), 2000);
            setError("job_assign_failed code=" + std::to_string(static_cast<unsigned long>(code)));
            if (isRestart) scheduleSpawnFailureBackoff();
            return false;
        }
        if (ResumeThread(thread.get()) == static_cast<DWORD>(-1)) {
            TerminateProcess(proc.get(), 1);
            WaitForSingleObject(proc.get(), 2000);
            setError("resume_thread_failed");
            if (isRestart) scheduleSpawnFailureBackoff();
            return false;
        }
        // 监督线程需要独立等待句柄：stopEngine 只读 process_ 不关闭它，但重入回收时避免竞态。
        HANDLE rawWaitDup = nullptr;
        if (DuplicateHandle(GetCurrentProcess(), proc.get(), GetCurrentProcess(), &rawWaitDup,
                            SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, 0) == FALSE) {
            TerminateProcess(proc.get(), 1);
            WaitForSingleObject(proc.get(), 2000);
            setError("duplicate_process_handle_failed");
            if (isRestart) scheduleSpawnFailureBackoff();
            return false;
        }
        ScopedWinHandle waitDup(rawWaitDup);

        // 上一轮读线程必须已随上一进程退出而结束，才能把新管道交给它。
        joinLogThread();

        {
            std::lock_guard<std::mutex> lock(mu_);
            if (manualStop_.load() || supervisorStop_.load()) {
                // 与 stopEngine 赛跑：发布前检测到人工停止则放弃本次启动。
                TerminateProcess(proc.get(), 1);
                WaitForSingleObject(proc.get(), 2000);
                return false;
            }
            job_ = std::move(job);
            process_ = std::move(proc);
            processWait_ = std::move(waitDup);
            stopEvent_ = std::move(stopEvent);
            pid_ = static_cast<std::uint64_t>(pi.dwProcessId);
            running_ = true;
            backoffPending_ = false;
            terminatedByTimeout_ = false;
            // 注意：consecutiveFailures_ 不在此清零 —— 自动重启成功后若再次异常退出，
            // 必须继续沿退避表递进（1s→2s→5s→10s→30s）；显式人工 startEngine 才重置计数。
            nextRestartDelayMs_ = 0;
            health_ = "running";
            processStartMs_ = clockMs();
            if (isRestart) restartCount_ += 1;
            lastError_.clear();
            stateCv_.notify_all();
        }
        startLogThread(std::move(readEnd));
        return true;
    }

    // 由监督线程或 stopEngine 兜底调用；以 mu_ 串行化，重复调用自动忽略。
    void reapProcess(HANDLE waitProc) {
        DWORD exitCode = 0;
        if (waitProc != nullptr) GetExitCodeProcess(waitProc, &exitCode);
        std::lock_guard<std::mutex> lock(mu_);
        if (!running_) return;
        process_.reset();
        job_.reset();        // 亲进程退出后关闭 Job：清理可能残留的孙进程（KILL_ON_JOB_CLOSE）
        stopEvent_.reset();
        running_ = false;
        pid_ = 0;
        const bool byTimeout = terminatedByTimeout_;
        terminatedByTimeout_ = false;
        const bool manual = manualStop_.load();
        if (byTimeout) {
            lastExitReason_ = "terminated_timeout";
        } else if (manual) {
            lastExitReason_ = "manual_stop_exit_" + std::to_string(exitCode);
        } else {
            lastExitReason_ = "engine_exit_" + std::to_string(exitCode);
        }
        if (manual || supervisorStop_.load()) {
            health_ = "stopped";
            backoffPending_ = false;
            nextRestartDelayMs_ = 0;
        } else {
            // 非人工停止的任意退出（含 0 退出码）都视为异常：按规格退避重启。
            consecutiveFailures_ += 1;
            const std::uint64_t delay = ServiceGuardCore::backoffDelayMsForFailure(consecutiveFailures_);
            nextRestartDelayMs_ = delay;
            backoffDeadlineMs_ = clockMs() + static_cast<std::int64_t>(delay);
            backoffPending_ = true;
            health_ = "backoff";
        }
        stateCv_.notify_all();
    }

    void superviseLoop() {
        for (;;) {
            bool hasProcess = false;
            {
                std::lock_guard<std::mutex> lock(mu_);
                hasProcess = processWait_.valid();
            }
            // 停止请求已发出且无在管进程 ⇒ 退出；若仍有进程必须继续等待其退出并记账，
            // 否则 stopEngine 只能等满超时再兜底回收。
            if (supervisorStop_.load() && !hasProcess) break;

            ScopedWinHandle waitProc;
            {
                std::lock_guard<std::mutex> lock(mu_);
                if (processWait_.valid()) waitProc = std::move(processWait_);
            }
            if (waitProc.valid()) {
                const DWORD waitResult = WaitForSingleObject(waitProc.get(), 20);
                if (waitResult == WAIT_OBJECT_0) {
                    reapProcess(waitProc.get());
                } else {
                    std::lock_guard<std::mutex> lock(mu_);
                    // 仅当没有别的路径重置状态时放回，否则丢弃这个已过期的副本。
                    if (!processWait_.valid() && running_) processWait_ = std::move(waitProc);
                }
                continue;
            }

            // 无在管进程：退避到期（按注入/单调时钟）则自动重启；否则在条件变量上等待。
            // 真实时钟按剩余退避（封顶 50ms）等待；假时钟可被测试瞬时推进，故用 5ms 短超时轮询；
            // 空闲/人工停止时等通知或 200ms 兜底，避免手动 Stop 后监督线程 100Hz 空转。
            bool shouldSpawn = false;
            {
                std::unique_lock<std::mutex> lock(mu_);
                const bool backoffActive = backoffPending_ && !manualStop_.load() && !supervisorStop_.load();
                if (backoffActive && clockMs() >= backoffDeadlineMs_) {
                    backoffPending_ = false;
                    shouldSpawn = true;
                } else if (backoffActive) {
                    if (cfg.monotonicClockMs) {
                        stateCv_.wait_for(lock, std::chrono::milliseconds(5));
                    } else {
                        const std::int64_t remaining = backoffDeadlineMs_ - clockMs();
                        const auto waitMs = static_cast<std::int64_t>(
                            std::min<std::int64_t>(remaining > 0 ? remaining : 1, 50));
                        stateCv_.wait_for(lock, std::chrono::milliseconds(waitMs));
                    }
                } else {
                    stateCv_.wait_for(lock, std::chrono::milliseconds(200));
                }
            }
            if (shouldSpawn) {
                std::lock_guard<std::mutex> spawnLock(spawnMu_);
                if (manualStop_.load() || supervisorStop_.load()) continue;
                bool idle = false;
                {
                    std::lock_guard<std::mutex> lock(mu_);
                    idle = initialized_ && !running_;
                }
                if (idle) spawnEngineLocked(true);
            }
        }
    }

    bool startEngine() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (!initialized_) {
                std::string err;
                if (!initializeLocked(err)) return false;
            }
        }
        manualStop_.store(false);
        std::lock_guard<std::mutex> spawnLock(spawnMu_);
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (running_) return true;  // 幂等
            backoffPending_ = false;
            nextRestartDelayMs_ = 0;
            consecutiveFailures_ = 0;
            health_ = "stopped";
        }
        if (!spawnEngineLocked(false)) return false;
        ensureSupervisorStarted();
        return true;
    }

    bool stopEngine(int timeoutMs) {
        // 先置标志：即使 supervisor 此刻正准备重启，下面取 spawnMu_ 时也会被拦住。
        manualStop_.store(true);
        std::lock_guard<std::mutex> spawnLock(spawnMu_);
        ScopedWinHandle procDup;
        bool nothingRunning = false;
        {
            std::lock_guard<std::mutex> lock(mu_);
            backoffPending_ = false;
            nextRestartDelayMs_ = 0;
            if (!running_ || !process_.valid()) {
                health_ = "stopped";
                stateCv_.notify_all();
                nothingRunning = true;
            } else {
                HANDLE dup = nullptr;
                if (DuplicateHandle(GetCurrentProcess(), process_.get(), GetCurrentProcess(), &dup,
                                    PROCESS_TERMINATE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, 0) == FALSE) {
                    lastError_ = "stop_duplicate_handle_failed";
                    return false;
                }
                procDup.reset(dup);
                if (stopEvent_.valid()) SetEvent(stopEvent_.get());
            }
        }
        if (nothingRunning) {
            // 返回前收尾日志读线程：保证 stop 返回后调用方追加/读取日志无并发写者。
            joinLogThread();
            return true;
        }

        const DWORD waitMs = timeoutMs < 0 ? 0u : static_cast<DWORD>(timeoutMs);
        const DWORD waitResult = WaitForSingleObject(procDup.get(), waitMs);
        if (waitResult == WAIT_TIMEOUT) {
            // 超时回退：先记原因再强杀，reapProcess 依据该标志给出 terminated_timeout。
            {
                std::lock_guard<std::mutex> lock(mu_);
                terminatedByTimeout_ = true;
            }
            TerminateProcess(procDup.get(), 1);
            WaitForSingleObject(procDup.get(), 5000);
        }

        bool stopped = false;
        {
            std::unique_lock<std::mutex> lock(mu_);
            if (!running_) {
                stopped = true;
            } else {
                stopped = stateCv_.wait_for(lock, std::chrono::seconds(5), [this] { return !running_; });
            }
        }
        if (!stopped) {
            // 监督线程不在时由调用线程兜底回收（reapProcess 幂等），保证不留孤儿/不卡状态。
            reapProcess(procDup.get());
            std::lock_guard<std::mutex> lock(mu_);
            stopped = !running_;
        }
        // 子进程已退出且 Job 已关闭（孙进程已被回收）⇒ 管道 EOF 可期；join 读线程消除竞态，
        // 保证调用方在 stop 返回后读写日志文件时不存在并发写者。
        joinLogThread();
        return stopped;
    }

    bool restartEngine(int timeoutMs) {
        if (!stopEngine(timeoutMs)) return false;
        return startEngine();
    }

    GuardSnapshot snapshot() const {
        GuardSnapshot s;
        std::lock_guard<std::mutex> lock(mu_);
        s.pid = pid_;
        s.port = port_;
        s.version = version_;
        if (running_) {
            const std::int64_t now = clockMs();
            s.uptimeMs = now > processStartMs_ ? static_cast<std::uint64_t>(now - processStartMs_) : 0;
        }
        s.lastExitReason = lastExitReason_;
        s.health = health_;
        s.restartCount = restartCount_;
        s.nextRestartDelayMs = nextRestartDelayMs_;
        return s;
    }

    std::vector<std::string> tailLogs(std::size_t maxLines) const {
        if (maxLines == 0) return {};
        if (maxLines > kMaxTailLines) maxLines = kMaxTailLines;
        std::lock_guard<std::mutex> lock(logMu_);
        std::deque<std::string> ring;
        std::ifstream in(paths.logFile, std::ios::binary);
        if (!in) return {};
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (ring.size() == maxLines) ring.pop_front();
            ring.push_back(std::move(line));
        }
        return std::vector<std::string>(ring.begin(), ring.end());
    }

    ~Impl() {
        supervisorStop_.store(true);
        manualStop_.store(true);
        // 顺序：先停进程（supervisor 仍在位负责回收并记账）→ 再 join supervisor → 最后 join 日志线程。
        stopEngine(5000);
        joinSupervisor();
        joinLogThread();
        if (singletonMutex_.valid()) {
            ReleaseMutex(singletonMutex_.get());
            singletonMutex_.reset();
        }
    }
};

#else  // 非 Windows：最小桩，仅保证本 TU 误编入其它平台时链接可过。

struct ServiceGuardCore::Impl {
    explicit Impl(GuardConfig config) : cfg(std::move(config)) {}
    GuardConfig cfg;
    GuardPaths paths;
};

#endif  // _WIN32

GuardPaths resolveGuardPaths(const GuardConfig& cfg) {
    GuardPaths paths;
    if (cfg.portableMode) {
        // 便携契约红线：绝不读 %LOCALAPPDATA%；dataDir 为空就返回空由调用方拒绝。
        if (cfg.dataDir.empty()) return paths;
        paths.guardDir = cfg.dataDir / L"guard";
    } else {
        std::filesystem::path base;
#ifdef _WIN32
        const std::wstring localAppData = readEnvVar(L"LOCALAPPDATA");
        if (!localAppData.empty()) base = std::filesystem::path(localAppData);
#endif
        if (base.empty()) {
            std::error_code ec;
            base = std::filesystem::temp_directory_path(ec);
            if (ec || base.empty()) base = std::filesystem::current_path(ec);
        }
        paths.guardDir = base / L"vf_service" / L"guard";
    }
    paths.tokenFile = paths.guardDir / kTokenFileName;
    paths.logFile = paths.guardDir / kLogFileName;
    return paths;
}

ServiceGuardCore::ServiceGuardCore(GuardConfig cfg) : impl_(std::make_unique<Impl>(std::move(cfg))) {}

ServiceGuardCore::~ServiceGuardCore() = default;

bool ServiceGuardCore::initialize(std::string* errorOut) {
#ifdef _WIN32
    std::string err;
    bool ok = false;
    {
        std::lock_guard<std::mutex> lock(impl_->mu_);
        ok = impl_->initializeLocked(err);
    }
    if (errorOut) *errorOut = ok ? std::string() : err;
    return ok;
#else
    if (errorOut) *errorOut = "platform_not_supported";
    return false;
#endif
}

bool ServiceGuardCore::startEngine() {
#ifdef _WIN32
    return impl_->startEngine();
#else
    return false;
#endif
}

bool ServiceGuardCore::stopEngine(int timeoutMs) {
#ifdef _WIN32
    return impl_->stopEngine(timeoutMs);
#else
    (void)timeoutMs;
    return true;
#endif
}

bool ServiceGuardCore::restartEngine(int timeoutMs) {
#ifdef _WIN32
    return impl_->restartEngine(timeoutMs);
#else
    (void)timeoutMs;
    return false;
#endif
}

GuardSnapshot ServiceGuardCore::snapshot() const {
#ifdef _WIN32
    return impl_->snapshot();
#else
    return {};
#endif
}

std::vector<std::string> ServiceGuardCore::tailLogs(std::size_t maxLines) const {
#ifdef _WIN32
    return impl_->tailLogs(maxLines);
#else
    (void)maxLines;
    return {};
#endif
}

GuardPaths ServiceGuardCore::paths() const {
#ifdef _WIN32
    std::lock_guard<std::mutex> lock(impl_->mu_);
    return impl_->paths;
#else
    return {};
#endif
}

std::string ServiceGuardCore::guardToken() const {
#ifdef _WIN32
    std::lock_guard<std::mutex> lock(impl_->mu_);
    return impl_->guardToken_;
#else
    return {};
#endif
}

std::string ServiceGuardCore::lastError() const {
#ifdef _WIN32
    std::lock_guard<std::mutex> lock(impl_->mu_);
    return impl_->lastError_;
#else
    return "platform_not_supported";
#endif
}

std::uint64_t ServiceGuardCore::backoffDelayMsForFailure(unsigned consecutiveFailures) {
    // 规格表：1s → 2s → 5s → 10s → 30s，5 次之后保持 30s；0/1 都按首次退避。
    static constexpr std::uint64_t kSchedule[] = {1000, 2000, 5000, 10000, 30000};
    if (consecutiveFailures <= 1) return kSchedule[0];
    if (consecutiveFailures >= 5) return kSchedule[4];
    return kSchedule[consecutiveFailures - 1];
}

}  // namespace vf_service::guard
