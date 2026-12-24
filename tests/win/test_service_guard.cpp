// Task W2-1（W-04）：Windows 守护核心 vf_service_guard 的 GTest 用例。
// 覆盖：便携隔离、退避时间表（静态 + 假单调时钟驱动）、具名事件人工停止抑制自动重启、
// 超时强杀回退、单实例互斥、日志脱敏与 tailLogs 上限、startEngine 幂等。
// 禁区：任何断言/日志都不得输出 guard token 原文，只看存在性/长度/等值布尔。

#include "ServiceGuardCore.h"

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
