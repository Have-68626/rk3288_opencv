// Task W2-1（W-04）：Windows 守护核心 vf_service_guard 的 GTest 用例。
// Task W2-2（W-04）：追加回环控制 HTTP 面与内嵌管理页用例（鉴权/来源判定/会话安全头/生命周期）。
// 覆盖：便携隔离、退避时间表（静态 + 假单调时钟驱动）、具名事件人工停止抑制自动重启、
// 超时强杀回退、单实例互斥、日志脱敏与 tailLogs 上限、startEngine 幂等。
// 禁区：任何断言/日志都不得输出 guard token 原文，只看存在性/长度/等值布尔。

#include "ServiceGuardCore.h"
#include "ServiceGuardHttp.h"
// 必须在 <windows.h> 之前包含（winsock2.h 的包含顺序约束）；测试进程自身不启动 server。
#include "vf_service/PlatformNet.h"

#include <gtest/gtest.h>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace vf_service::guard;

// 测试进程内串行化对进程级环境变量的临时篡改（GTest 默认顺序执行，这里再兜一层）：
// GuardPortableModeIsolatesTokenAndLogsUnderDataDir 会伪造 LOCALAPPDATA 观察是否被写入。
std::mutex g_envMutex;

struct UniqueHandle {
    HANDLE h = nullptr;
    UniqueHandle() = default;
    explicit UniqueHandle(HANDLE value) : h(value) {}
    ~UniqueHandle() {
        if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    HANDLE get() const { return h; }
    explicit operator bool() const { return h != nullptr && h != INVALID_HANDLE_VALUE; }
};

std::filesystem::path executableDir() {
    wchar_t buf[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return std::filesystem::current_path();
    return std::filesystem::path(buf).parent_path();
}

std::filesystem::path guardExePath() {
    return executableDir() / L"vf_service_guard.exe";
}

// 临时根目录 RAII：构造时清空重建，析构时删除。
// 调用方须在本对象之后声明 core（C++ 逆序析构 ⇒ core 先析构、释放句柄，本对象再删目录）。
struct TempDir {
    std::filesystem::path path;
    explicit TempDir(const std::wstring& name) {
        static std::atomic<unsigned> seq{0};
        const unsigned id = ++seq;
        const auto pid = static_cast<unsigned long>(GetCurrentProcessId());
        path = std::filesystem::temp_directory_path() / L"rk3288_opencv_guard_tests" /
               (name + L"_" + std::to_wstring(pid) + L"_" + std::to_wstring(id));
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        std::filesystem::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

// 临时改写环境变量并在析构时恢复原值（原本不存在则删除）。
struct ScopedEnvVar {
    std::wstring name;
    bool hadOld = false;
    std::wstring oldValue;

    ScopedEnvVar(const wchar_t* varName, const std::wstring& value) : name(varName) {
        const DWORD n = GetEnvironmentVariableW(varName, nullptr, 0);
        if (n > 0) {
            hadOld = true;
            oldValue.resize(n);
            const DWORD got = GetEnvironmentVariableW(varName, oldValue.data(), n);
            if (got > 0) oldValue.resize(got);
        }
        SetEnvironmentVariableW(varName, value.c_str());
    }
    ~ScopedEnvVar() {
        SetEnvironmentVariableW(name.c_str(), hadOld ? oldValue.c_str() : nullptr);
    }
};

template <typename Pred>
bool waitUntil(Pred pred, int timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    for (;;) {
        if (pred()) return true;
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

std::string readTextTrimmed(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    std::string text = ss.str();
    while (!text.empty() && (text.back() == '\r' || text.back() == '\n' || text.back() == ' ' || text.back() == '\t')) {
        text.pop_back();
    }
    return text;
}

std::string readText(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// 递归列目录内所有条目（相对路径）；目录不存在返回空。
std::vector<std::string> listEntries(const std::filesystem::path& dir) {
    std::vector<std::string> out;
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) return out;
    for (auto it = std::filesystem::recursive_directory_iterator(dir, ec);
         it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) break;
        out.push_back(it->path().lexically_relative(dir).u8string());
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::wstring quoteArgW(const std::wstring& arg) {
    bool needsQuote = false;
    for (const wchar_t c : arg) {
        if (c == L' ' || c == L'\t' || c == L'"') {
            needsQuote = true;
            break;
        }
    }
    if (!needsQuote) return arg;
    std::wstring out(1, L'"');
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
    if (backslashes > 0) out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

// 以真实进程运行 vf_service_guard.exe 并取退出码；stdout/stderr 重定向到 NUL 避免污染测试输出。
int runGuardCli(const std::vector<std::wstring>& args) {
    const auto exe = guardExePath();
    std::wstring cmd = quoteArgW(exe.wstring());
    for (const auto& arg : args) {
        cmd.push_back(L' ');
        cmd += quoteArgW(arg);
    }
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    UniqueHandle nul(CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = nul.get();
    si.hStdError = nul.get();
    si.hStdInput = nul.get();
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(exe.wstring().c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                       nullptr, nullptr, &si, &pi) == FALSE) {
        return -1;
    }
    UniqueHandle proc(pi.hProcess);
    UniqueHandle thread(pi.hThread);
    WaitForSingleObject(proc.get(), 10000);
    DWORD code = 0;
    GetExitCodeProcess(proc.get(), &code);
    return static_cast<int>(code);
}

bool processAlive(DWORD pid) {
    if (pid == 0) return false;
    UniqueHandle h(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!h) return false;
    DWORD code = 0;
    const BOOL ok = GetExitCodeProcess(h.get(), &code);
    return ok && code == STILL_ACTIVE;
}

// 基础便携配置：临时 dataDir + 把 vf_service_guard.exe 自身当作桩引擎运行。
GuardConfig makePortableConfig(const std::filesystem::path& dataDir,
                               std::vector<std::string> engineArgs) {
    GuardConfig cfg;
    cfg.exeDir = executableDir();
    cfg.portableMode = true;
    cfg.dataDir = dataDir;
    cfg.engineExe = guardExePath();
    cfg.engineArgs = std::move(engineArgs);
    return cfg;
}

// ──── Task W2-2：回环 HTTP 测试客户端（不依赖 curl/外部工具）────

std::string trimAscii(const std::string& s) {
    std::size_t b = 0;
    std::size_t e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return s.substr(b, e - b);
}

std::string trimAsciiLower(const std::string& s) {
    std::string out = trimAscii(s);
    for (auto& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

struct HttpTestResponse {
    int status = 0;
    std::vector<std::pair<std::string, std::string>> headers;  // 名小写、值已 trim
    std::string body;

    bool header(const std::string& lowerName, std::string& out) const {
        for (const auto& h : headers) {
            if (h.first == lowerName) {
                out = h.second;
                return true;
            }
        }
        return false;
    }
    std::string headerOrEmpty(const std::string& lowerName) const {
        std::string v;
        header(lowerName, v);
        return v;
    }
};

// 测试侧阻塞 socket 守卫（析构关闭；测试目录不在生产 RAII 扫描范围）。
struct TestClientSocket {
    vf_service::net::Socket s = vf_service::net::kInvalidSocket;
    TestClientSocket() = default;
    ~TestClientSocket() {
        if (s != vf_service::net::kInvalidSocket) vf_service::net::closeSocket(s);
    }
    TestClientSocket(const TestClientSocket&) = delete;
    TestClientSocket& operator=(const TestClientSocket&) = delete;
};

// 把原始请求发给 127.0.0.1:port 并读完整响应（服务端 Connection: close，读到 EOF 或超时）。
// 连接失败/超时/无法解析返回 false（out.status 保持 0）；消息里绝不输出请求头里的凭据。
bool sendLoopbackRequest(std::uint16_t port, const std::string& rawRequest, HttpTestResponse& out) {
    static std::once_flag wsaOnce;
    std::call_once(wsaOnce, [] { vf_service::net::ensureRuntime(); });
    TestClientSocket sock;
    sock.s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock.s == vf_service::net::kInvalidSocket) return false;
    const DWORD timeoutMs = 5000;
    setsockopt(sock.s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
    setsockopt(sock.s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) != 1) return false;
    // 非阻塞 connect + 500ms select：Windows 上对未监听端口做阻塞 connect 可能耗时秒级，
    // 测试里多次「无监听」探针会被拖慢；这里统一给连接失败一个短上限。
    u_long nonBlocking = 1;
    ioctlsocket(sock.s, FIONBIO, &nonBlocking);
    int connectRc = connect(sock.s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
    bool connected = connectRc == 0;
    if (!connected) {
        const int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK || err == WSAEINPROGRESS) {
            fd_set writeSet;
            FD_ZERO(&writeSet);
            FD_SET(sock.s, &writeSet);
            timeval tv{};
            tv.tv_sec = 0;
            tv.tv_usec = 500 * 1000;
            if (select(0, nullptr, &writeSet, nullptr, &tv) > 0) {
                int soError = 0;
                int soLen = sizeof(soError);
                if (getsockopt(sock.s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soError), &soLen) == 0 &&
                    soError == 0) {
                    connected = true;
                }
            }
        }
    }
    if (!connected) return false;
    nonBlocking = 0;
    ioctlsocket(sock.s, FIONBIO, &nonBlocking);

    std::size_t sent = 0;
    while (sent < rawRequest.size()) {
        const std::ptrdiff_t w =
            vf_service::net::sendSome(sock.s, rawRequest.data() + sent, rawRequest.size() - sent);
        if (w <= 0) return false;
        sent += static_cast<std::size_t>(w);
    }
    std::string response;
    char buf[4096];
    for (;;) {
        const int n = recv(sock.s, buf, sizeof(buf), 0);
        if (n <= 0) break;
        response.append(buf, static_cast<std::size_t>(n));
    }
    vf_service::net::shutdownBoth(sock.s);

    const std::size_t headerEnd = response.find("\r\n\r\n");
    if (headerEnd == std::string::npos) return false;
    HttpTestResponse parsed;
    const std::string head = response.substr(0, headerEnd);
    parsed.body = response.substr(headerEnd + 4);
    const std::size_t lineEnd = head.find("\r\n");
    const std::string statusLine = head.substr(0, lineEnd);
    const std::size_t sp1 = statusLine.find(' ');
    if (sp1 == std::string::npos) return false;
    parsed.status = std::atoi(statusLine.c_str() + sp1 + 1);
    if (parsed.status <= 0) return false;
    std::size_t pos = lineEnd == std::string::npos ? head.size() : lineEnd + 2;
    while (pos < head.size()) {
        const std::size_t next = head.find("\r\n", pos);
        const std::string line = head.substr(pos, next == std::string::npos ? std::string::npos : next - pos);
        const std::size_t colon = line.find(':');
        if (colon != std::string::npos) {
            parsed.headers.emplace_back(trimAsciiLower(line.substr(0, colon)),
                                        trimAscii(line.substr(colon + 1)));
        }
        if (next == std::string::npos) break;
        pos = next + 2;
    }
    out = std::move(parsed);
    return true;
}

std::string buildHttpRequest(const std::string& method, const std::string& target,
                             const std::vector<std::pair<std::string, std::string>>& headers,
                             const std::string& body = std::string()) {
    std::string req = method + " " + target + " HTTP/1.1\r\n";
    for (const auto& h : headers) req += h.first + ": " + h.second + "\r\n";
    if (!body.empty()) req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    req += "Connection: close\r\n\r\n";
    req += body;
    return req;
}

std::string loopbackHostHeader(std::uint16_t port) {
    return "127.0.0.1:" + std::to_string(port);
}

// 统计 JSON 顶层字符串数组（"<key>":["a","b"]）的元素个数；解析失败返回 (size_t)-1。
// lastOut 非空时写出最后一个元素（仅处理测试用到的 \" \\ 转义）。
std::size_t countJsonStringArray(const std::string& json, const std::string& key, std::string* lastOut) {
    const std::string marker = "\"" + key + "\":[";
    const std::size_t start = json.find(marker);
    if (start == std::string::npos) return static_cast<std::size_t>(-1);
    std::size_t pos = start + marker.size();
    std::size_t count = 0;
    while (pos < json.size()) {
        while (pos < json.size() && (json[pos] == ' ' || json[pos] == ',')) ++pos;
        if (pos >= json.size() || json[pos] == ']') break;
        if (json[pos] != '"') return static_cast<std::size_t>(-1);
        ++pos;
        std::string value;
        while (pos < json.size() && json[pos] != '"') {
            if (json[pos] == '\\' && pos + 1 < json.size()) {
                value.push_back(json[pos + 1]);
                pos += 2;
            } else {
                value.push_back(json[pos]);
                ++pos;
            }
        }
        if (pos >= json.size()) return static_cast<std::size_t>(-1);
        ++pos;  // 跳过结束引号
        ++count;
        if (lastOut) *lastOut = value;
    }
    return count;
}

// 读取顶层无符号整数 JSON 字段（"key":123）；缺失/非数字返回 0。
unsigned long long extractUintField(const std::string& json, const std::string& key) {
    const std::string marker = "\"" + key + "\":";
    const std::size_t p = json.find(marker);
    if (p == std::string::npos) return 0;
    std::size_t i = p + marker.size();
    unsigned long long v = 0;
    bool any = false;
    while (i < json.size() && json[i] >= '0' && json[i] <= '9') {
        v = v * 10u + static_cast<unsigned long long>(json[i] - '0');
        ++i;
        any = true;
    }
    return any ? v : 0;
}

}  // namespace

// Step 1 必填用例 1：便携模式下 token/日志严格落在 <dataDir>/guard/，伪造 %LOCALAPPDATA% 零新增；
// 同时验证非便携解析指向 %LOCALAPPDATA%/vf_service/guard 且解析本身不写盘。
TEST(ServiceGuardTest, GuardPortableModeIsolatesTokenAndLogsUnderDataDir) {
    std::lock_guard<std::mutex> envLock(g_envMutex);
    TempDir root(L"portable");
    const auto dataDir = root.path / L"data";
    const auto fakeLocal = root.path / L"fake_localappdata";
    std::error_code ec;
    std::filesystem::create_directories(dataDir, ec);
    std::filesystem::create_directories(fakeLocal, ec);
    ASSERT_TRUE(std::filesystem::exists(guardExePath())) << "vf_service_guard.exe 未与测试同目录产出";

    ScopedEnvVar fakeEnv(L"LOCALAPPDATA", fakeLocal.wstring());
    auto cfg = makePortableConfig(dataDir, {"--stub-engine", "portable-mode"});

    const auto paths = resolveGuardPaths(cfg);
    const auto expectedDir = (dataDir / L"guard").lexically_normal();
    ASSERT_FALSE(paths.guardDir.empty());
    EXPECT_EQ(paths.guardDir.lexically_normal(), expectedDir);
    EXPECT_EQ(paths.tokenFile.parent_path().lexically_normal(), expectedDir);
    EXPECT_EQ(paths.logFile.parent_path().lexically_normal(), expectedDir);

    // 非便携解析：只看路径，不得创建目录。
    GuardConfig nonPortable = cfg;
    nonPortable.portableMode = false;
    const auto np = resolveGuardPaths(nonPortable);
    EXPECT_EQ(np.guardDir.lexically_normal(), (fakeLocal / L"vf_service" / L"guard").lexically_normal());
    EXPECT_TRUE(listEntries(fakeLocal).empty()) << "resolveGuardPaths 不得有写盘副作用";

    // portable 且 dataDir 为空：必须返回空而不是回落到 %LOCALAPPDATA%。
    GuardConfig bad = cfg;
    bad.dataDir.clear();
    EXPECT_TRUE(resolveGuardPaths(bad).guardDir.empty());

    ServiceGuardCore core(cfg);
    std::string err;
    ASSERT_TRUE(core.initialize(&err)) << "err=" << err;
    ASSERT_TRUE(core.startEngine()) << "err=" << core.lastError();

    ASSERT_TRUE(waitUntil([&] { return readTextTrimmed(paths.tokenFile).size() >= 32u; }, 3000))
        << "guard token 文件应存在且长度 >= 32（不打印值）";
    EXPECT_GE(core.guardToken().size(), 32u);

    ASSERT_TRUE(waitUntil([&] { return std::filesystem::exists(paths.logFile); }, 3000))
        << "便携模式日志文件应落在 <dataDir>/guard/";
    EXPECT_TRUE(listEntries(fakeLocal).empty()) << "伪造 LOCALAPPDATA 出现了新增条目（便携隔离被破坏）";

    EXPECT_TRUE(core.stopEngine(3000));
    EXPECT_NE(core.snapshot().health, "running");
    EXPECT_TRUE(listEntries(fakeLocal).empty()) << "停止后伪造 LOCALAPPDATA 仍不得有新增条目";
}

// Step 1 必填用例 2：退避时间表 1s→2s→5s→10s→30s，第 6 次保持 30s；
// 并以注入的假单调时钟驱动连续 6 次异常退出，断言每次 snapshot 暴露的下一次延迟符合规格。
TEST(ServiceGuardTest, GuardBackoffScheduleMatchesSpec) {
    EXPECT_EQ(ServiceGuardCore::backoffDelayMsForFailure(0), 1000u);
    EXPECT_EQ(ServiceGuardCore::backoffDelayMsForFailure(1), 1000u);
    EXPECT_EQ(ServiceGuardCore::backoffDelayMsForFailure(2), 2000u);
    EXPECT_EQ(ServiceGuardCore::backoffDelayMsForFailure(3), 5000u);
    EXPECT_EQ(ServiceGuardCore::backoffDelayMsForFailure(4), 10000u);
    EXPECT_EQ(ServiceGuardCore::backoffDelayMsForFailure(5), 30000u);
    EXPECT_EQ(ServiceGuardCore::backoffDelayMsForFailure(6), 30000u);
    EXPECT_EQ(ServiceGuardCore::backoffDelayMsForFailure(50), 30000u);

    TempDir root(L"backoff");
    const auto dataDir = root.path / L"data";
    std::atomic<std::int64_t> fakeNow{100000};
    auto cfg = makePortableConfig(dataDir, {"--stub-exit-immediately", "1"});
    cfg.monotonicClockMs = [&fakeNow]() -> std::int64_t { return fakeNow.load(); };

    ServiceGuardCore core(cfg);
    ASSERT_TRUE(core.initialize()) << core.lastError();
    ASSERT_TRUE(core.startEngine()) << core.lastError();

    const std::uint64_t expected[] = {1000, 2000, 5000, 10000, 30000, 30000};
    for (int i = 0; i < 6; ++i) {
        ASSERT_TRUE(waitUntil([&] {
            const auto s = core.snapshot();
            return s.health == "backoff" && s.nextRestartDelayMs == expected[i];
        }, 4000)) << "第 " << (i + 1) << " 次异常退出后延迟不符合规格，当前="
                  << core.snapshot().nextRestartDelayMs;
        if (i < 5) {
            const auto before = core.snapshot().restartCount;
            fakeNow += static_cast<std::int64_t>(expected[i]);
            ASSERT_TRUE(waitUntil([&] { return core.snapshot().restartCount == before + 1u; }, 4000))
                << "推进假时钟后应触发第 " << (i + 1) << " 次自动重启";
        }
    }

    // 人工停止必须清除退避并彻底抑制后续重启（即使假时钟继续前进）。
    EXPECT_TRUE(core.stopEngine(3000));
    const auto restartsAtStop = core.snapshot().restartCount;
    fakeNow += 120000;
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    EXPECT_EQ(core.snapshot().restartCount, restartsAtStop);
    EXPECT_NE(core.snapshot().health, "backoff");
    EXPECT_EQ(core.snapshot().pid, 0u);
}

// Step 1 必填用例 3：人工 stopEngine 通过具名事件让桩子进程以退出码 0 优雅结束；
// 停止标志抑制自动重启（超过最小退避 1000ms 后仍无新进程）；同时验证 startEngine 幂等。
TEST(ServiceGuardTest, GuardManualStopSuppressesAutoRestartAndUsesNamedEvent) {
    TempDir root(L"manual_stop");
    const auto dataDir = root.path / L"data";
    ASSERT_TRUE(std::filesystem::exists(guardExePath()));
    auto cfg = makePortableConfig(dataDir, {"--stub-engine", "manual-stop-nonce"});

    ServiceGuardCore core(cfg);
    ASSERT_TRUE(core.initialize()) << core.lastError();
    ASSERT_TRUE(core.startEngine()) << core.lastError();

    const auto running = core.snapshot();
    EXPECT_EQ(running.health, "running");
    ASSERT_GT(running.pid, 0u);
    const DWORD stubPid = static_cast<DWORD>(running.pid);
    ASSERT_TRUE(waitUntil([&] { return processAlive(stubPid); }, 2000));

    // startEngine 幂等：重复调用不得换进程、不得计为重启。
    ASSERT_TRUE(core.startEngine());
    EXPECT_EQ(core.snapshot().pid, running.pid);
    EXPECT_EQ(core.snapshot().restartCount, 0u);

    ASSERT_TRUE(core.stopEngine(3000));
    const auto stopped = core.snapshot();
    EXPECT_NE(stopped.health, "running");
    EXPECT_EQ(stopped.pid, 0u);
    EXPECT_EQ(stopped.lastExitReason, "manual_stop_exit_0");
    EXPECT_FALSE(processAlive(stubPid)) << "停止后不得残留子进程";

    // 明显超过最小退避（1000ms）后仍不得自动重启。
    std::this_thread::sleep_for(std::chrono::milliseconds(1300));
    const auto after = core.snapshot();
    EXPECT_EQ(after.pid, 0u);
    EXPECT_EQ(after.restartCount, 0u);
    EXPECT_EQ(after.health, "stopped");
    EXPECT_EQ(after.nextRestartDelayMs, 0u);
}

// Step 1 必填用例 4：桩引擎忽略具名事件，stopEngine(300) 超时后必须 TerminateProcess 并回收，
// 返回 true、快照非 running、不残留进程、不自动重启。
TEST(ServiceGuardTest, GuardHardStopFallsBackToTerminateOnTimeout) {
    TempDir root(L"hard_stop");
    const auto dataDir = root.path / L"data";
    ASSERT_TRUE(std::filesystem::exists(guardExePath()));
    auto cfg = makePortableConfig(dataDir, {"--stub-engine", "hard-stop-nonce", "--ignore-event"});

    ServiceGuardCore core(cfg);
    ASSERT_TRUE(core.initialize()) << core.lastError();
    ASSERT_TRUE(core.startEngine()) << core.lastError();
    const auto running = core.snapshot();
    ASSERT_GT(running.pid, 0u);
    const DWORD stubPid = static_cast<DWORD>(running.pid);

    ASSERT_TRUE(core.stopEngine(300));
    const auto after = core.snapshot();
    EXPECT_NE(after.health, "running");
    EXPECT_EQ(after.pid, 0u);
    EXPECT_EQ(after.lastExitReason, "terminated_timeout");
    EXPECT_TRUE(waitUntil([&] { return !processAlive(stubPid); }, 1000)) << "被强杀的桩进程不应残留";

    std::this_thread::sleep_for(std::chrono::milliseconds(1300));
    EXPECT_EQ(core.snapshot().pid, 0u);
    EXPECT_EQ(core.snapshot().restartCount, 0u);
    EXPECT_EQ(core.snapshot().health, "stopped");
}

// 补充（Important）：验证 Job Object 绑定与 KILL_ON_JOB_CLOSE 真实生效。
// 桩引擎额外拉起一个忽略事件的孙进程；人工停止只让桩本体因具名事件退出，孙进程仍在 Job 内，
// 必须由 reap 关闭 Job 时被杀。若删掉 JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE 或 AssignProcessToJobObject
// 变空操作，孙进程将残留 ⇒ 本用例 FAIL。
TEST(ServiceGuardTest, GuardJobObjectKillsChildTreeOnClose) {
    TempDir root(L"job_tree");
    const auto dataDir = root.path / L"data";
    const auto pidFile = root.path / L"grandchild.pid";
    ASSERT_TRUE(std::filesystem::exists(guardExePath()));
    auto cfg = makePortableConfig(dataDir, {"--stub-engine", "job-tree", "--stub-spawn-child",
                                            "--stub-child-pid-file", pidFile.u8string()});

    ServiceGuardCore core(cfg);
    ASSERT_TRUE(core.initialize()) << core.lastError();
    ASSERT_TRUE(core.startEngine()) << core.lastError();

    ASSERT_TRUE(waitUntil([&] { return !readTextTrimmed(pidFile).empty(); }, 4000)) << "桩未写出孙进程 pid";
    const DWORD grandchildPid =
        static_cast<DWORD>(std::strtoul(readTextTrimmed(pidFile).c_str(), nullptr, 10));
    ASSERT_GT(grandchildPid, 0u);
    ASSERT_TRUE(waitUntil([&] { return processAlive(grandchildPid); }, 2000)) << "孙进程应处于存活状态";

    const auto running = core.snapshot();
    ASSERT_GT(running.pid, 0u);
    const DWORD stubPid = static_cast<DWORD>(running.pid);
    ASSERT_TRUE(core.stopEngine(3000));
    EXPECT_FALSE(processAlive(stubPid)) << "桩引擎应已被具名事件优雅停止";

    const bool killed = waitUntil([&] { return !processAlive(grandchildPid); }, 3000);
    if (!killed) {
        // 测试卫生：即使断言失败也不给机器留残留进程。
        UniqueHandle h(OpenProcess(PROCESS_TERMINATE, FALSE, grandchildPid));
        if (h) TerminateProcess(h.get(), 1);
    }
    EXPECT_TRUE(killed) << "Job Object KILL_ON_JOB_CLOSE 未回收孙进程（pid 残留）";
    EXPECT_NE(core.snapshot().health, "running");
}

// 补充：同一 dataDir 的第二个实例必须在任何写副作用之前被命名互斥量拒绝；
// 不得改写既有 token、不得留下临时文件/目录内容；不同 dataDir 相互隔离。
TEST(ServiceGuardTest, GuardSingletonRejectsSecondInstance) {
    TempDir root(L"singleton");
    const auto dataA = root.path / L"data_a";
    const auto dataB = root.path / L"data_b";
    auto cfg1 = makePortableConfig(dataA, {"--stub-engine", "singleton-a"});
    auto cfg2 = makePortableConfig(dataA, {"--stub-engine", "singleton-b"});
    auto cfg3 = makePortableConfig(dataB, {"--stub-engine", "singleton-c"});

    ServiceGuardCore first(cfg1);
    ASSERT_TRUE(first.initialize()) << first.lastError();
    const auto guardDir = dataA / L"guard";
    const auto tokenFile = guardDir / L"guard_token.txt";
    ASSERT_TRUE(std::filesystem::exists(tokenFile));
    const std::string tokenBefore = readTextTrimmed(tokenFile);
    ASSERT_GE(tokenBefore.size(), 32u);
    const auto entriesBefore = listEntries(guardDir);
    ASSERT_FALSE(entriesBefore.empty());

    ServiceGuardCore second(cfg2);
    std::string err;
    EXPECT_FALSE(second.initialize(&err)) << "同 dataDir 第二实例应被单实例互斥量拒绝";
    EXPECT_FALSE(err.empty());
    // 第二实例获取互斥量失败后立即返回：不得改写既有 token、不得留下临时文件/新条目。
    EXPECT_TRUE(readTextTrimmed(tokenFile) == tokenBefore) << "第二实例不得改写既有 token";
    EXPECT_EQ(listEntries(guardDir), entriesBefore) << "第二实例不得产生文件副作用";
    for (const auto& entry : listEntries(guardDir)) {
        EXPECT_EQ(entry.find(".tmp"), std::string::npos) << "残留临时文件: " << entry;
    }

    // 清空 guardDir 内容后再次尝试第二实例：仍须零副作用（不得重建 token/日志）。
    {
        std::error_code ec;
        std::filesystem::remove(tokenFile, ec);
        std::filesystem::remove(guardDir / L"engine.log", ec);
    }
    ASSERT_TRUE(listEntries(guardDir).empty());
    ServiceGuardCore third(cfg2);
    EXPECT_FALSE(third.initialize(&err));
    EXPECT_TRUE(listEntries(guardDir).empty()) << "第二实例失败前不得创建 token/日志/临时文件";

    ServiceGuardCore other(cfg3);
    EXPECT_TRUE(other.initialize()) << other.lastError();
    EXPECT_TRUE(first.stopEngine(1000));
    EXPECT_TRUE(other.stopEngine(1000));
}

// 补充：CLI 契约 —— --data-dir 必须与 --portable 同时使用；缺失时退出码 2；
// --help/--version 退出码 0；-- 之后的 --stub-engine 不会误触发桩模式。
TEST(ServiceGuardTest, GuardCliRejectsPortableContractViolations) {
    TempDir root(L"cli");
    ASSERT_TRUE(std::filesystem::exists(guardExePath()));
    EXPECT_EQ(runGuardCli({L"--data-dir", root.path.wstring()}), 2) << "--data-dir 不带 --portable 应拒绝";
    EXPECT_EQ(runGuardCli({L"--portable"}), 2) << "--portable 不带 --data-dir 应拒绝";
    EXPECT_EQ(runGuardCli({L"--definitely-unknown-option"}), 2);
    EXPECT_EQ(runGuardCli({L"--help"}), 0);
    EXPECT_EQ(runGuardCli({L"--version"}), 0);
    // `--` 之后原样转发给引擎：即便出现 --stub-exit-immediately 字面量也不得进入桩模式。
    // 正确行为先命中「--portable 缺 --data-dir」校验返回 2；若误入桩模式会返回 7。
    EXPECT_EQ(runGuardCli({L"--portable", L"--", L"--stub-exit-immediately", L"7"}), 2)
        << "-- 之后的桩参数不得触发桩模式";
}

// 补充：子进程 stdout 中的 guard token 与 Bearer 凭据必须脱敏；tailLogs 上限 1000 行且取尾部。
TEST(ServiceGuardTest, GuardLogsRedactTokenAndTailLogsCapsAt1000) {
    TempDir root(L"logs");
    const auto dataDir = root.path / L"data";
    const auto guardDir = dataDir / L"guard";
    std::error_code ec;
    std::filesystem::create_directories(guardDir, ec);

    // 预置合成 token（非真实密钥，仅测试用 64 位 hex），让桩输出携带它来验证脱敏。
    std::string syntheticToken;
    for (int i = 0; i < 64; ++i) syntheticToken.push_back("0123456789abcdef"[i % 16]);
    {
        std::ofstream out(guardDir / L"guard_token.txt", std::ios::binary | std::ios::trunc);
        out << syntheticToken;
    }

    const std::string secretMarker = "bearer-secret-987654";
    const std::string line = "guard log probe X-VF-Guard-Token: " + syntheticToken +
                             " Authorization: Bearer " + secretMarker;
    auto cfg = makePortableConfig(dataDir, {"--stub-engine", "log-probe", "--stub-print", line});

    ServiceGuardCore core(cfg);
    ASSERT_TRUE(core.initialize()) << core.lastError();
    // 已存在的 token 必须被复读（只断言等值布尔与长度，绝不把 token 送进断言消息）。
    EXPECT_TRUE(core.guardToken() == syntheticToken);
    ASSERT_TRUE(core.startEngine()) << core.lastError();

    const auto paths = core.paths();
    ASSERT_TRUE(waitUntil([&] {
        const auto lines = core.tailLogs(100);
        for (const auto& l : lines) {
            if (l.find("[REDACTED]") != std::string::npos) return true;
        }
        return false;
    }, 3000)) << "桩输出未进入日志或未脱敏";

    const std::string logText = readText(paths.logFile);
    EXPECT_TRUE(logText.find(syntheticToken) == std::string::npos) << "日志泄漏了 guard token 原文";
    EXPECT_TRUE(logText.find(secretMarker) == std::string::npos) << "日志泄漏了 Bearer 凭据原文";
    EXPECT_NE(logText.find("[REDACTED]"), std::string::npos);

    EXPECT_TRUE(core.stopEngine(3000));

    // tailLogs 上限 1000、取尾部、maxLines==0 返回空。
    {
        std::ofstream append(paths.logFile, std::ios::binary | std::ios::app);
        for (int i = 0; i < 1100; ++i) append << "tail-line-" << i << "\n";
    }
    EXPECT_TRUE(core.tailLogs(0).empty());
    const auto capped = core.tailLogs(5000);
    EXPECT_EQ(capped.size(), 1000u);
    ASSERT_FALSE(capped.empty());
    EXPECT_EQ(capped.back(), "tail-line-1099");
    const auto three = core.tailLogs(3);
    ASSERT_EQ(three.size(), 3u);
    EXPECT_EQ(three[0], "tail-line-1097");
    EXPECT_EQ(three[2], "tail-line-1099");
}

// ──── Task W2-2：回环控制 HTTP 面与安全内嵌管理页 ────

// W2-2 必填用例 1：仅回环绑定。白名单只放行 127.0.0.1 / localhost；非回环主机 start() 直接失败，
// 不创建监听（复用刚释放端口反向验证），127.0.0.1 正对照可真实连通。
TEST(ServiceGuardTest, GuardHttpRejectsNonLoopbackBind) {
    EXPECT_TRUE(isAllowedLoopbackBindHost("127.0.0.1"));
    EXPECT_TRUE(isAllowedLoopbackBindHost("localhost"));
    EXPECT_FALSE(isAllowedLoopbackBindHost("0.0.0.0"));
    EXPECT_FALSE(isAllowedLoopbackBindHost("192.168.1.10"));
    EXPECT_FALSE(isAllowedLoopbackBindHost("::"));
    EXPECT_FALSE(isAllowedLoopbackBindHost("::1"));
    EXPECT_FALSE(isAllowedLoopbackBindHost(""));

    TempDir root(L"http_bind");
    auto cfg = makePortableConfig(root.path / L"data", {"--stub-engine", "http-bind"});
    ServiceGuardCore core(cfg);
    ASSERT_TRUE(core.initialize()) << core.lastError();

    // 正对照：127.0.0.1 + 系统临时端口真实监听，且无会话访问被拒。
    GuardHttpConfig okCfg;
    okCfg.bindHost = "127.0.0.1";
    okCfg.port = 0;
    ServiceGuardHttpServer server(core, okCfg);
    ASSERT_TRUE(server.start()) << server.lastError();
    const std::uint16_t port = server.boundPort();
    ASSERT_GT(port, 0u);
    HttpTestResponse resp;
    ASSERT_TRUE(sendLoopbackRequest(port, buildHttpRequest("GET", "/", {{"Host", loopbackHostHeader(port)}}), resp))
        << "127.0.0.1 监听应可连接";
    EXPECT_TRUE(resp.status == 401 || resp.status == 403) << "无会话访问管理页应拒绝, status=" << resp.status;
    server.stop();
    EXPECT_EQ(server.boundPort(), 0u);
    // 端口已释放：connect 必须失败（无残余监听）。
    ASSERT_TRUE(waitUntil(
        [&] {
            HttpTestResponse probe;
            return !sendLoopbackRequest(port, buildHttpRequest("GET", "/", {{"Host", loopbackHostHeader(port)}}), probe);
        },
        1500))
        << "stop() 后端口不应继续监听";

    // 非回环主机：start() 失败、不绑定监听；用同一空闲端口探测确认没有留下监听。
    const char* badHosts[] = {"0.0.0.0", "192.168.1.10", "::", ""};
    for (const char* bad : badHosts) {
        GuardHttpConfig badCfg;
        badCfg.bindHost = bad;
        badCfg.port = port;
        ServiceGuardHttpServer badServer(core, badCfg);
        std::string err;
        EXPECT_FALSE(badServer.start(&err)) << "非回环绑定应被拒绝: '" << bad << "'";
        EXPECT_FALSE(err.empty());
        EXPECT_EQ(badServer.boundPort(), 0u);
        HttpTestResponse probe;
        EXPECT_FALSE(sendLoopbackRequest(port, buildHttpRequest("GET", "/", {{"Host", loopbackHostHeader(port)}}), probe))
            << "被拒绝的绑定不得留下监听: '" << bad << "'";
    }

    // "localhost" 允许并归一为 127.0.0.1。
    GuardHttpConfig localCfg;
    localCfg.bindHost = "localhost";
    localCfg.port = 0;
    ServiceGuardHttpServer localServer(core, localCfg);
    ASSERT_TRUE(localServer.start()) << localServer.lastError();
    EXPECT_GT(localServer.boundPort(), 0u);
    localServer.stop();
    EXPECT_EQ(localServer.boundPort(), 0u);
}

// W2-2 必填用例 2：缺/错 token → 401；有效持久 token 读 → 200；写操作按来源判定：
// Sec-Fetch-Site: cross-site / 非回环 Origin / 非回环 Host → 403 且引擎状态不变；
// 合法同源（same-origin 或精确回环 Origin）写请求放行；错误/缺失 token 写请求一律 401。
TEST(ServiceGuardTest, GuardHttpRejectsMissingOrInvalidTokenAndCrossSiteWrites) {
    TempDir root(L"http_auth");
    auto cfg = makePortableConfig(root.path / L"data", {"--stub-engine", "http-auth"});
    ServiceGuardCore core(cfg);
    ASSERT_TRUE(core.initialize()) << core.lastError();
    ASSERT_TRUE(core.startEngine()) << core.lastError();
    const std::string token = core.guardToken();
    ASSERT_GE(token.size(), 32u);
    const auto running = core.snapshot();
    ASSERT_GT(running.pid, 0u);
    const DWORD stubPid = static_cast<DWORD>(running.pid);

    GuardHttpConfig hcfg;
    hcfg.bindHost = "127.0.0.1";
    hcfg.port = 0;
    hcfg.engineStopTimeoutMs = 1000;
    ServiceGuardHttpServer server(core, hcfg);
    ASSERT_TRUE(server.start()) << server.lastError();
    const std::uint16_t port = server.boundPort();
    ASSERT_GT(port, 0u);

    const std::string host = loopbackHostHeader(port);
    const std::string wrongToken = "invalid-token-value-not-matching";
    HttpTestResponse resp;

    // 读：缺 token / 错 token → 401；正确 token → 200。
    ASSERT_TRUE(sendLoopbackRequest(port, buildHttpRequest("GET", "/api/guard/status", {{"Host", host}}), resp));
    EXPECT_EQ(resp.status, 401);
    EXPECT_NE(resp.body.find("\"error\":\"unauthorized\""), std::string::npos);
    EXPECT_EQ(resp.body.find(token), std::string::npos);

    ASSERT_TRUE(sendLoopbackRequest(port,
        buildHttpRequest("GET", "/api/guard/status", {{"Host", host}, {"X-VF-Guard-Token", wrongToken}}), resp));
    EXPECT_EQ(resp.status, 401);

    ASSERT_TRUE(sendLoopbackRequest(port,
        buildHttpRequest("GET", "/api/guard/status", {{"Host", host}, {"X-VF-Guard-Token", token}}), resp));
    ASSERT_EQ(resp.status, 200);
    EXPECT_NE(resp.body.find("\"ok\":true"), std::string::npos);
    EXPECT_NE(resp.body.find("\"health\":\"running\""), std::string::npos);
    EXPECT_EQ(resp.body.find(token), std::string::npos) << "响应体不得回显 token";

    auto stillRunning = [&]() {
        const auto snap = core.snapshot();
        return snap.health == "running" && snap.pid == running.pid && processAlive(stubPid);
    };

    // 写：cross-site 一律 403 且引擎不受影响。
    ASSERT_TRUE(sendLoopbackRequest(port,
        buildHttpRequest("POST", "/api/guard/engine/stop",
                         {{"Host", host}, {"X-VF-Guard-Token", token}, {"Sec-Fetch-Site", "cross-site"}}),
        resp));
    EXPECT_EQ(resp.status, 403);
    EXPECT_NE(resp.body.find("\"error\":\"forbidden_origin\""), std::string::npos);
    EXPECT_TRUE(stillRunning()) << "跨站写请求不得停止引擎";

    // 写：非回环 Origin → 403。
    ASSERT_TRUE(sendLoopbackRequest(port,
        buildHttpRequest("POST", "/api/guard/engine/stop",
                         {{"Host", host}, {"X-VF-Guard-Token", token}, {"Origin", "http://evil.example"}}),
        resp));
    EXPECT_EQ(resp.status, 403);
    EXPECT_TRUE(stillRunning()) << "evil Origin 不得停止引擎";

    // 写：非回环 Host → 403。
    ASSERT_TRUE(sendLoopbackRequest(port,
        buildHttpRequest("POST", "/api/guard/engine/stop",
                         {{"Host", "evil.example"}, {"X-VF-Guard-Token", token}}),
        resp));
    EXPECT_EQ(resp.status, 403);
    EXPECT_TRUE(stillRunning()) << "evil Host 不得停止引擎";

    // 写：缺失 token / 错误 token → 401（即使来源头合法）。
    ASSERT_TRUE(sendLoopbackRequest(port,
        buildHttpRequest("POST", "/api/guard/engine/stop",
                         {{"Host", host}, {"Sec-Fetch-Site", "same-origin"}}),
        resp));
    EXPECT_EQ(resp.status, 401);
    ASSERT_TRUE(sendLoopbackRequest(port,
        buildHttpRequest("POST", "/api/guard/engine/stop",
                         {{"Host", host}, {"X-VF-Guard-Token", wrongToken},
                          {"Origin", "http://127.0.0.1:" + std::to_string(port)}}),
        resp));
    EXPECT_EQ(resp.status, 401);
    EXPECT_TRUE(stillRunning()) << "未授权写请求不得停止引擎";

    // obs-fold（行首空格的续行头）必须判 400，不能按冒号解析。
    {
        std::string raw = "GET /api/guard/status HTTP/1.1\r\nHost: " + host + "\r\nX-VF-Guard-Token: " + token +
                          "\r\n folded-header: x\r\nConnection: close\r\n\r\n";
        ASSERT_TRUE(sendLoopbackRequest(port, raw, resp));
        EXPECT_EQ(resp.status, 400) << "obs-fold 头行应被拒绝";
    }

    // 写：same-origin 合法来源 → 200，引擎停止。
    ASSERT_TRUE(sendLoopbackRequest(port,
        buildHttpRequest("POST", "/api/guard/engine/stop",
                         {{"Host", host}, {"X-VF-Guard-Token", token}, {"Sec-Fetch-Site", "same-origin"}}),
        resp));
    ASSERT_EQ(resp.status, 200);
    EXPECT_NE(resp.body.find("\"ok\":true"), std::string::npos);
    EXPECT_NE(core.snapshot().health, "running");
    EXPECT_TRUE(waitUntil([&] { return !processAlive(stubPid); }, 1500));

    // 写：精确回环 Origin → 放行（重新启动引擎）。
    ASSERT_TRUE(sendLoopbackRequest(port,
        buildHttpRequest("POST", "/api/guard/engine/start",
                         {{"Host", host}, {"X-VF-Guard-Token", token},
                          {"Origin", "http://127.0.0.1:" + std::to_string(port)}}),
        resp));
    ASSERT_EQ(resp.status, 200);
    const auto restarted = core.snapshot();
    EXPECT_EQ(restarted.health, "running");
    EXPECT_GT(restarted.pid, 0u);

    server.stop();
    EXPECT_EQ(server.boundPort(), 0u);
    EXPECT_TRUE(core.stopEngine(1000));
}

// W2-2 必填用例 3：内嵌管理页。无会话 → 401/403 且不返回页面；?session=<内存会话> →
// 200 HTML + Set-Cookie（同源会话）+ 三项强制安全头；页面/Cookie 不含磁盘持久 token 原文；
// 会话 Cookie 可同源访问控制 API；伪造 session 被拒。
TEST(ServiceGuardTest, GuardHttpEmbeddedPageNeverLeaksPersistentTokenAndSetsSecurityHeaders) {
    TempDir root(L"http_page");
    auto cfg = makePortableConfig(root.path / L"data", {"--stub-engine", "http-page"});
    ServiceGuardCore core(cfg);
    ASSERT_TRUE(core.initialize()) << core.lastError();
    const std::string persistentToken = core.guardToken();
    ASSERT_GE(persistentToken.size(), 32u);

    GuardHttpConfig hcfg;
    hcfg.bindHost = "127.0.0.1";
    hcfg.port = 0;
    ServiceGuardHttpServer server(core, hcfg);
    ASSERT_TRUE(server.start()) << server.lastError();
    const std::uint16_t port = server.boundPort();
    ASSERT_GT(port, 0u);
    const std::string host = loopbackHostHeader(port);

    const std::string consoleSession = server.sessionTokenForConsole();
    ASSERT_GE(consoleSession.size(), 32u);
    EXPECT_NE(consoleSession, persistentToken) << "内存会话必须独立于磁盘持久 token";
    EXPECT_EQ(consoleSession.find(persistentToken), std::string::npos);
    // 控制台会话链接只含内存会话，不含持久 token。
    const std::string link = server.consoleSessionLink();
    EXPECT_NE(link.find("http://127.0.0.1:"), std::string::npos);
    EXPECT_NE(link.find(consoleSession), std::string::npos);
    EXPECT_EQ(link.find(persistentToken), std::string::npos) << "控制台链接不得包含持久 token";

    HttpTestResponse resp;

    // 1) 无会话访问管理页 → 401/403，不返回页面，不泄漏持久 token。
    ASSERT_TRUE(sendLoopbackRequest(port, buildHttpRequest("GET", "/", {{"Host", host}}), resp));
    EXPECT_TRUE(resp.status == 401 || resp.status == 403) << "status=" << resp.status;
    EXPECT_EQ(resp.body.find("<html"), std::string::npos) << "未授权请求不得返回管理页";
    EXPECT_EQ(resp.body.find(persistentToken), std::string::npos) << "未授权响应不得泄漏持久 token";
    EXPECT_EQ(resp.body.find(consoleSession), std::string::npos) << "未授权响应不得回显会话凭据";

    // 2) 一次性会话链接换取管理页 + 同源 Cookie + 强制安全头。
    ASSERT_TRUE(sendLoopbackRequest(port, buildHttpRequest("GET", "/?session=" + consoleSession, {{"Host", host}}),
                                    resp));
    ASSERT_EQ(resp.status, 200);
    EXPECT_EQ(resp.headerOrEmpty("cache-control"), "no-store");
    EXPECT_EQ(resp.headerOrEmpty("x-frame-options"), "DENY");
    const std::string csp = resp.headerOrEmpty("content-security-policy");
    EXPECT_NE(csp.find("frame-ancestors 'none'"), std::string::npos)
        << "Content-Security-Policy 必须精确包含 frame-ancestors 'none', got: " << csp;
    const std::string setCookie = resp.headerOrEmpty("set-cookie");
    EXPECT_NE(setCookie.find("vf_guard_session="), std::string::npos);
    EXPECT_NE(setCookie.find("HttpOnly"), std::string::npos);
    EXPECT_NE(setCookie.find("SameSite=Strict"), std::string::npos);
    EXPECT_FALSE(resp.body.empty());
    EXPECT_NE(resp.body.find("<html"), std::string::npos) << "应返回管理页 HTML";
    EXPECT_EQ(resp.body.find(persistentToken), std::string::npos) << "管理页绝不得包含磁盘持久 token";
    EXPECT_EQ(resp.body.find(consoleSession), std::string::npos) << "管理页正文不得内嵌会话凭据";
    EXPECT_EQ(resp.body.find("X-VF-Guard-Token"), std::string::npos) << "管理页不得引用持久 token 头";

    // 提取会话 Cookie 值（只断言长度/不等，绝不输出原值）。
    std::string cookieValue;
    {
        const std::string prefix = "vf_guard_session=";
        const std::size_t p = setCookie.find(prefix);
        ASSERT_NE(p, std::string::npos);
        const std::size_t end = setCookie.find(';', p + prefix.size());
        cookieValue = trimAscii(setCookie.substr(
            p + prefix.size(), end == std::string::npos ? std::string::npos : end - p - prefix.size()));
    }
    ASSERT_GE(cookieValue.size(), 32u);
    EXPECT_NE(cookieValue, persistentToken) << "会话 Cookie 不得等于持久 token";
    EXPECT_EQ(resp.body.find(cookieValue), std::string::npos);

    // 3) 会话 Cookie 可同源访问控制 API 与管理页本身。
    ASSERT_TRUE(sendLoopbackRequest(port,
        buildHttpRequest("GET", "/api/guard/status",
                         {{"Host", host}, {"Cookie", "vf_guard_session=" + cookieValue}}),
        resp));
    EXPECT_EQ(resp.status, 200);
    EXPECT_NE(resp.body.find("\"ok\":true"), std::string::npos);
    EXPECT_EQ(resp.body.find(persistentToken), std::string::npos);

    ASSERT_TRUE(sendLoopbackRequest(port,
        buildHttpRequest("GET", "/", {{"Host", host}, {"Cookie", "vf_guard_session=" + cookieValue}}), resp));
    EXPECT_EQ(resp.status, 200);
    EXPECT_NE(resp.body.find("<html"), std::string::npos);

    // 3b) 会话 Cookie 可完成写操作（页面真实流程：同源写请求；不带 Origin 但带 Sec-Fetch-Site: same-origin）。
    ASSERT_TRUE(sendLoopbackRequest(port,
        buildHttpRequest("POST", "/api/guard/engine/start",
                         {{"Host", host}, {"Cookie", "vf_guard_session=" + cookieValue},
                          {"Sec-Fetch-Site", "same-origin"}}),
        resp));
    ASSERT_EQ(resp.status, 200) << "会话 Cookie 同源写请求应放行";
    EXPECT_EQ(core.snapshot().health, "running");
    ASSERT_TRUE(sendLoopbackRequest(port,
        buildHttpRequest("POST", "/api/guard/engine/stop",
                         {{"Host", host}, {"Cookie", "vf_guard_session=" + cookieValue},
                          {"Sec-Fetch-Site", "same-origin"}}),
        resp));
    ASSERT_EQ(resp.status, 200);
    EXPECT_NE(core.snapshot().health, "running");
    EXPECT_TRUE(core.stopEngine(1000));

    // 3c) 无效 ?session= 时回退检查有效 Cookie：过期书签不应误拒已登录浏览器。
    ASSERT_TRUE(sendLoopbackRequest(port,
        buildHttpRequest("GET", "/?session=not-a-valid-session-token",
                         {{"Host", host}, {"Cookie", "vf_guard_session=" + cookieValue}}),
        resp));
    EXPECT_EQ(resp.status, 200);
    EXPECT_NE(resp.body.find("<html"), std::string::npos);
    EXPECT_EQ(resp.body.find(persistentToken), std::string::npos);

    // 4) 伪造 / 无效会话（无有效 Cookie）一律拒绝，不返回页面。
    ASSERT_TRUE(sendLoopbackRequest(port,
        buildHttpRequest("GET", "/?session=not-a-valid-session-token", {{"Host", host}}), resp));
    EXPECT_TRUE(resp.status == 401 || resp.status == 403) << "status=" << resp.status;
    EXPECT_EQ(resp.body.find("<html"), std::string::npos);
    EXPECT_EQ(resp.body.find(persistentToken), std::string::npos);

    server.stop();
    EXPECT_EQ(server.boundPort(), 0u);
}

// W2-2 必填用例 4：控制面完整生命周期（桩引擎）：status 字段齐全 → start/stop/start/restart
// 均 200 且状态/pid 正确变化 → logs?tail=5 受上限约束 → tail=5000 夹到 1000 → tail 非法 400。
TEST(ServiceGuardTest, GuardHttpControlLifecycleWithStubEngine) {
    TempDir root(L"http_lifecycle");
    auto cfg = makePortableConfig(root.path / L"data",
                                  {"--stub-engine", "http-lifecycle", "--stub-print", "lifecycle-probe"});
    ServiceGuardCore core(cfg);
    ASSERT_TRUE(core.initialize()) << core.lastError();
    const std::string token = core.guardToken();
    ASSERT_GE(token.size(), 32u);

    GuardHttpConfig hcfg;
    hcfg.bindHost = "127.0.0.1";
    hcfg.port = 0;
    hcfg.engineStopTimeoutMs = 1000;
    ServiceGuardHttpServer server(core, hcfg);
    ASSERT_TRUE(server.start()) << server.lastError();
    const std::uint16_t port = server.boundPort();
    ASSERT_GT(port, 0u);
    const std::string host = loopbackHostHeader(port);

    // 服务端调用风格：合法回环 Host + 持久 token，不带 Origin/Sec-Fetch-Site（W2-3 客户端同路径）。
    auto request = [&](const std::string& method, const std::string& target, HttpTestResponse& resp) {
        return sendLoopbackRequest(port,
            buildHttpRequest(method, target, {{"Host", host}, {"X-VF-Guard-Token", token}}), resp);
    };

    HttpTestResponse resp;

    // 初始状态：引擎未启动，字段齐全且 bound_port 为本监听端口。
    ASSERT_TRUE(request("GET", "/api/guard/status", resp));
    ASSERT_EQ(resp.status, 200);
    EXPECT_EQ(resp.headerOrEmpty("cache-control"), "no-store");
    EXPECT_NE(resp.body.find("\"ok\":true"), std::string::npos);
    EXPECT_NE(resp.body.find("\"version\":\""), std::string::npos);
    EXPECT_NE(resp.body.find("\"uptime_ms\":"), std::string::npos);
    EXPECT_NE(resp.body.find("\"last_exit_reason\":\""), std::string::npos);
    EXPECT_NE(resp.body.find("\"health\":\"stopped\""), std::string::npos) << "初始应处于停止态";
    EXPECT_NE(resp.body.find("\"restart_count\":"), std::string::npos);
    EXPECT_NE(resp.body.find("\"next_restart_delay_ms\":"), std::string::npos);
    EXPECT_EQ(extractUintField(resp.body, "bound_port"), static_cast<unsigned long long>(port));
    EXPECT_EQ(extractUintField(resp.body, "pid"), 0ull);

    // start → running，pid > 0。
    ASSERT_TRUE(request("POST", "/api/guard/engine/start", resp));
    ASSERT_EQ(resp.status, 200);
    EXPECT_NE(resp.body.find("\"ok\":true"), std::string::npos);
    ASSERT_TRUE(request("GET", "/api/guard/status", resp));
    EXPECT_NE(resp.body.find("\"health\":\"running\""), std::string::npos);
    const unsigned long long pid1 = extractUintField(resp.body, "pid");
    ASSERT_GT(pid1, 0ull);

    // stop → stopped，pid 归零，进程退出。
    ASSERT_TRUE(request("POST", "/api/guard/engine/stop", resp));
    ASSERT_EQ(resp.status, 200);
    EXPECT_NE(resp.body.find("\"ok\":true"), std::string::npos);
    ASSERT_TRUE(request("GET", "/api/guard/status", resp));
    EXPECT_NE(resp.body.find("\"health\":\"stopped\""), std::string::npos);
    EXPECT_EQ(extractUintField(resp.body, "pid"), 0ull);
    EXPECT_TRUE(waitUntil([&] { return !processAlive(static_cast<DWORD>(pid1)); }, 1500))
        << "stop 后不得残留引擎进程";

    // 再次 start → running 且 pid 变化。
    ASSERT_TRUE(request("POST", "/api/guard/engine/start", resp));
    ASSERT_EQ(resp.status, 200);
    ASSERT_TRUE(request("GET", "/api/guard/status", resp));
    const unsigned long long pid2 = extractUintField(resp.body, "pid");
    ASSERT_GT(pid2, 0ull);
    EXPECT_NE(pid2, pid1) << "再次 start 应拉起新进程";

    // restart → running 且 pid 再次变化。
    ASSERT_TRUE(request("POST", "/api/guard/engine/restart", resp));
    ASSERT_EQ(resp.status, 200);
    ASSERT_TRUE(request("GET", "/api/guard/status", resp));
    EXPECT_NE(resp.body.find("\"health\":\"running\""), std::string::npos);
    const unsigned long long pid3 = extractUintField(resp.body, "pid");
    ASSERT_GT(pid3, 0ull);
    EXPECT_NE(pid3, pid2) << "restart 应更换引擎进程";

    // logs?tail=5：JSON 字符串数组，长度 ≤ 5；桩 --stub-print 输出至少进入 1 行。
    ASSERT_TRUE(waitUntil([&] { return !core.tailLogs(5).empty(); }, 2000))
        << "桩引擎输出尚未进入日志";
    ASSERT_TRUE(request("GET", "/api/guard/logs?tail=5", resp));
    ASSERT_EQ(resp.status, 200);
    EXPECT_NE(resp.body.find("\"ok\":true"), std::string::npos);
    const std::size_t count5 = countJsonStringArray(resp.body, "lines", nullptr);
    ASSERT_NE(count5, static_cast<std::size_t>(-1)) << "logs 响应应为 JSON 字符串数组";
    EXPECT_LE(count5, 5u);
    EXPECT_GE(count5, 1u);
    EXPECT_EQ(resp.body.find(token), std::string::npos) << "日志响应不得包含 token";

    // tail=0 夹到 1（与 1..1000 夹取规则一致：返回最后 1 行）。
    ASSERT_TRUE(request("GET", "/api/guard/logs?tail=0", resp));
    ASSERT_EQ(resp.status, 200);
    EXPECT_EQ(countJsonStringArray(resp.body, "lines", nullptr), 1u);

    // 非法 tail → 400。
    ASSERT_TRUE(request("GET", "/api/guard/logs?tail=abc", resp));
    EXPECT_EQ(resp.status, 400);
    EXPECT_NE(resp.body.find("\"error\":\"bad_request\""), std::string::npos);

    // 停引擎（确保日志线程已 join）后追加大量行，验证 tail=5000 夹到 1000 且取尾部。
    ASSERT_TRUE(request("POST", "/api/guard/engine/stop", resp));
    ASSERT_EQ(resp.status, 200);
    const auto logPath = core.paths().logFile;
    {
        std::ofstream append(logPath, std::ios::binary | std::ios::app);
        for (int i = 0; i < 1105; ++i) append << "http-tail-" << i << "\n";
    }
    ASSERT_TRUE(request("GET", "/api/guard/logs?tail=5000", resp));
    ASSERT_EQ(resp.status, 200);
    std::string lastLine;
    const std::size_t capped = countJsonStringArray(resp.body, "lines", &lastLine);
    EXPECT_EQ(capped, 1000u) << "tail 超过上限应夹到 1000 行";
    EXPECT_EQ(lastLine, "http-tail-1104");
    EXPECT_EQ(resp.body.find(token), std::string::npos);

    // 未知路径 404；方法不符 405 且带 Allow 头。
    ASSERT_TRUE(request("GET", "/api/guard/unknown", resp));
    EXPECT_EQ(resp.status, 404);
    EXPECT_NE(resp.body.find("\"error\":\"not_found\""), std::string::npos);
    ASSERT_TRUE(request("POST", "/api/guard/status", resp));
    EXPECT_EQ(resp.status, 405);
    EXPECT_EQ(resp.headerOrEmpty("allow"), "GET");
    ASSERT_TRUE(request("GET", "/api/guard/engine/start", resp));
    EXPECT_EQ(resp.status, 405);
    EXPECT_EQ(resp.headerOrEmpty("allow"), "POST");
    ASSERT_TRUE(request("POST", "/", resp));
    EXPECT_EQ(resp.status, 405);
    EXPECT_EQ(resp.headerOrEmpty("allow"), "GET");

    server.stop();
    EXPECT_EQ(server.boundPort(), 0u);
    EXPECT_TRUE(core.stopEngine(1000));
}

// W2-2 加固补充：内存会话 TTL 到期后，?session= 页面入口与 Cookie API 入口都必须拒绝（401/403）。
// TTL 取 150ms，用短轮询等待过期，避免固定 sleep 拉长测试。
TEST(ServiceGuardTest, GuardHttpExpiredSessionIsRejected) {
    TempDir root(L"http_expiry");
    auto cfg = makePortableConfig(root.path / L"data", {"--stub-engine", "http-expiry"});
    ServiceGuardCore core(cfg);
    ASSERT_TRUE(core.initialize()) << core.lastError();
    const std::string persistentToken = core.guardToken();
    ASSERT_GE(persistentToken.size(), 32u);

    GuardHttpConfig hcfg;
    hcfg.bindHost = "127.0.0.1";
    hcfg.port = 0;
    hcfg.sessionTtlMs = 150;
    ServiceGuardHttpServer server(core, hcfg);
    ASSERT_TRUE(server.start()) << server.lastError();
    const std::uint16_t port = server.boundPort();
    ASSERT_GT(port, 0u);
    const std::string host = loopbackHostHeader(port);
    const std::string session = server.sessionTokenForConsole();
    ASSERT_GE(session.size(), 32u);
    EXPECT_NE(session, persistentToken);

    HttpTestResponse resp;
    // TTL 内：Cookie 访问 API 有效。
    ASSERT_TRUE(sendLoopbackRequest(port,
        buildHttpRequest("GET", "/api/guard/status",
                         {{"Host", host}, {"Cookie", "vf_guard_session=" + session}}),
        resp));
    ASSERT_EQ(resp.status, 200) << "TTL 内会话应有效";

    // 过期后：页面入口与 API 入口都应拒绝；轮询到两者同时拒绝或超时。
    bool pageRejected = false;
    bool apiRejected = false;
    ASSERT_TRUE(waitUntil(
        [&] {
            HttpTestResponse r;
            if (!sendLoopbackRequest(port, buildHttpRequest("GET", "/?session=" + session, {{"Host", host}}), r)) {
                return false;
            }
            pageRejected = (r.status == 401 || r.status == 403);
            if (!sendLoopbackRequest(port,
                    buildHttpRequest("GET", "/api/guard/status",
                                     {{"Host", host}, {"Cookie", "vf_guard_session=" + session}}),
                    r)) {
                return false;
            }
            apiRejected = (r.status == 401 || r.status == 403);
            return pageRejected && apiRejected;
        },
        3000))
        << "会话 TTL 过期后页面与 API 均应拒绝, pageRejected=" << pageRejected << " apiRejected=" << apiRejected;

    server.stop();
    EXPECT_EQ(server.boundPort(), 0u);
}
