// Task W2-1（W-04）：Windows 专属守护进程 vf_service_guard 入口。
//
// 模式：
//  1) 正常守护：解析 --portable/--data-dir/--port/-- <engineArgs>，用 ServiceGuardCore 托管
//     同目录 win_local_service.exe，等待 Ctrl-C/控制事件后优雅停止。W2-2 会把回环控制 HTTP 接进来。
//  2) 测试桩（隐藏，仅测试用）：--stub-engine [name] / --stub-exit-immediately <code> /
//     --ignore-event / --stub-print <text>。tests/win/test_service_guard.cpp 通过 GuardConfig.engineExe
//     指向本可执行文件来模拟确定性子进程（不依赖 win_local_service.exe / OpenCV / 相机）。
//     生产调用面不会命中这些参数（正常守护只把它们当未知参数或 -- 之后原样转发）。
//
// 约束：未识别参数以退出码 2 报错到 stderr；日志/错误输出绝不包含 guard token 原文。

#include "ServiceGuardCore.h"
#include "ServiceGuardHttp.h"
#include "vf_service/Platform.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

#ifndef BUILD_ID
#define BUILD_ID "unknown-dev"
#endif

namespace {

using vf_service::guard::GuardConfig;
using vf_service::guard::ServiceGuardCore;
using vf_service::guard::ServiceGuardHttpServer;

std::atomic<bool> g_stopRequested{false};

void onTerminate() {
    g_stopRequested.store(true);
}

std::vector<std::string> collectArgsUtf8(int argc, char** argv) {
#ifdef _WIN32
    (void)argc;
    (void)argv;
    std::vector<std::string> out;
    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv == nullptr) return out;
    out.reserve(wargc > 1 ? static_cast<std::size_t>(wargc - 1) : 0);
    for (int i = 1; i < wargc; ++i) {
        out.push_back(vf_service::platform::utf8FromWide(wargv[i] ? std::wstring(wargv[i]) : std::wstring()));
    }
    LocalFree(wargv);
    return out;
#else
    std::vector<std::string> out;
    for (int i = 1; i < argc; ++i) out.push_back(argv[i] ? std::string(argv[i]) : std::string());
    return out;
#endif
}

}  // namespace

#ifdef _WIN32

namespace {

// 本 TU 的 Win32 句柄 RAII（桩模式自启孙进程只需 Process/Thread 两枚）。
struct ScopedStubHandle {
    HANDLE h = nullptr;
    ScopedStubHandle() = default;
    explicit ScopedStubHandle(HANDLE value) : h(value) {}
    ~ScopedStubHandle() { reset(); }
    ScopedStubHandle(const ScopedStubHandle&) = delete;
    ScopedStubHandle& operator=(const ScopedStubHandle&) = delete;
    void reset(HANDLE value = nullptr) {
        if (h != nullptr && h != INVALID_HANDLE_VALUE) CloseHandle(h);
        h = value;
    }
    HANDLE get() const { return h; }
    bool valid() const { return h != nullptr && h != INVALID_HANDLE_VALUE; }
};

// 按 Windows 命令行引号规则转义单个参数（路径含空格/引号时自启仍正确）。
std::wstring quoteWindowsArg(const std::wstring& arg) {
    if (arg.empty()) return L"\"\"";
    bool needsQuote = false;
    for (const wchar_t c : arg) {
        if (c == L' ' || c == L'\t' || c == L'"') {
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
    if (backslashes > 0) out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

// 测试桩模式（仅测试用）。返回值即进程退出码：
//   --stub-exit-immediately <code>：立即以 code 退出（退避时间表测试用）。
//   --ignore-event：忽略具名停止事件，Sleep 60s 后以 3 退出（等父进程 TerminateProcess）。
//   --stub-print <text>：向 stdout 打印一行（脱敏测试用），随后等待事件。
//   --stub-spawn-child [--stub-child-pid-file <path>]：额外拉起一个 `--ignore-event` 桩孙进程
//       （继承本进程所在 Job Object），并把孙进程 pid 写入文件或 stdout；用于验证
//       Job Object KILL_ON_JOB_CLOSE 在守护关闭 Job 时确实回收整棵进程树。
//   默认：等待 --guard-stop-event（优先）或 --stub-engine 后的名字对应的事件，触发后以 0 退出。
int runStubMode(const std::vector<std::string>& args) {
    std::string stopEventName;
    std::string stubName;
    std::string printText;
    std::string childPidFile;
    bool ignoreEvent = false;
    bool exitImmediately = false;
    bool spawnChild = false;
    int immediateCode = 0;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "--guard-stop-event" && i + 1 < args.size()) {
            stopEventName = args[++i];
        } else if (arg == "--stub-engine") {
            // 名字可选：core 追加的 --guard-stop-event 才是权威事件名。
            if (i + 1 < args.size() && args[i + 1].rfind("--", 0) != 0) stubName = args[++i];
        } else if (arg == "--ignore-event") {
            ignoreEvent = true;
        } else if (arg == "--stub-exit-immediately") {
            exitImmediately = true;
            if (i + 1 < args.size()) immediateCode = std::atoi(args[++i].c_str());
        } else if (arg == "--stub-print" && i + 1 < args.size()) {
            printText = args[++i];
        } else if (arg == "--stub-spawn-child") {
            spawnChild = true;
        } else if (arg == "--stub-child-pid-file" && i + 1 < args.size()) {
            childPidFile = args[++i];
        }
    }
    if (exitImmediately) return immediateCode;
    if (!printText.empty()) {
        // LOG_BYPASS_OK: 桩模式直接写 stdout（管道接入守护日志，无需 logger）
        std::cout << printText << std::endl;
    }
    if (spawnChild) {
        // 孙进程以普通方式（bInheritHandles=FALSE、不带 BREAKAWAY_FROM_JOB）创建 ⇒ 自动继承
        // 当前进程的 Job 成员资格；守护关闭 Job 时 KILL_ON_JOB_CLOSE 应把孙进程一并杀掉。
        wchar_t selfPath[MAX_PATH];
        const DWORD selfLen = GetModuleFileNameW(nullptr, selfPath, MAX_PATH);
        if (selfLen == 0 || selfLen >= MAX_PATH) return 4;
        const std::wstring cmdLine = quoteWindowsArg(selfPath) + L" --stub-engine stub-child --ignore-event";
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(selfPath, const_cast<LPWSTR>(cmdLine.c_str()), nullptr, nullptr, FALSE,
                           CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi) == FALSE) {
            // LOG_BYPASS_OK: 桩模式错误，直接 stderr
            std::cerr << "stub_spawn_child_failed code=" << static_cast<unsigned long>(GetLastError()) << "\n";
            return 4;
        }
        ScopedStubHandle childProcess(pi.hProcess);
        ScopedStubHandle childThread(pi.hThread);
        const unsigned long childPid = static_cast<unsigned long>(pi.dwProcessId);
        if (!childPidFile.empty()) {
            const std::filesystem::path pidPath = vf_service::platform::wideFromUtf8(childPidFile);
            std::ofstream out(pidPath, std::ios::binary | std::ios::trunc);
            out << childPid;
            out.flush();
        } else {
            // LOG_BYPASS_OK: 桩模式结果输出
            std::cout << "stub-child-pid=" << childPid << std::endl;
        }
    }
    if (ignoreEvent) {
        Sleep(60000);
        return 3;
    }
    const std::string eventName = !stopEventName.empty() ? stopEventName : stubName;
    if (eventName.empty()) return 2;
    const std::wstring wideName = vf_service::platform::wideFromUtf8(eventName);
    HANDLE raw = nullptr;
    // 父进程在 CreateProcess 前已 CreateEventW；这里保留最长 5s 的打开重试窗口，容忍慢磁盘/负载。
    for (int attempt = 0; attempt < 250 && raw == nullptr; ++attempt) {
        raw = OpenEventW(SYNCHRONIZE, FALSE, wideName.c_str());
        if (raw != nullptr) break;
        Sleep(20);
    }
    if (raw == nullptr) return 2;
    struct EventGuard {
        HANDLE handle;
        ~EventGuard() {
            if (handle != nullptr && handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
        }
    } guard{raw};
    WaitForSingleObject(guard.handle, INFINITE);
    return 0;
}

}  // namespace

#endif  // _WIN32

namespace {

struct GuardCliOptions {
    bool help = false;
    bool version = false;
    bool portable = false;
    bool hasDataDir = false;
    std::filesystem::path dataDir;
    bool hasPort = false;
    std::uint16_t port = 0;
    std::vector<std::string> engineArgs;
};

std::string guardUsageText() {
    return
        "用法: vf_service_guard.exe [options] [-- <win_local_service 参数...>]\n"
        "  --portable        便携模式：token 与日志严格落在 <data-dir>/guard/，不写 %LOCALAPPDATA%\n"
        "  --data-dir <dir>  数据目录（仅便携模式，必须与 --portable 同时使用）\n"
        "  --port <port>     守护 HTTP 端口（1-65535；W2-2 起提供控制面）\n"
        "  -- <args...>      原样转发给同目录 win_local_service.exe 的参数\n"
        "  --version         打印版本并退出\n"
        "  --help            打印本帮助并退出\n";
}

bool parseGuardCli(const std::vector<std::string>& args, GuardCliOptions& out, std::string& error) {
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "--") {
            for (std::size_t j = i + 1; j < args.size(); ++j) out.engineArgs.push_back(args[j]);
            return true;
        }
        if (arg == "--help" || arg == "-h") {
            out.help = true;
            return true;
        }
        if (arg == "--version") {
            out.version = true;
            return true;
        }
        if (arg == "--portable") {
            out.portable = true;
            continue;
        }
        if (arg == "--data-dir") {
            if (i + 1 >= args.size() || args[i + 1].empty()) {
                error = "--data-dir 缺少参数值";
                return false;
            }
            out.hasDataDir = true;
            out.dataDir = vf_service::platform::wideFromUtf8(args[++i]);
            continue;
        }
        if (arg == "--port") {
            if (i + 1 >= args.size() || args[i + 1].empty()) {
                error = "--port 缺少参数值";
                return false;
            }
            const std::string& value = args[++i];
            long long port = 0;
            for (const char c : value) {
                if (c < '0' || c > '9') {
                    error = "--port 必须是 1-65535 的整数: " + value;
                    return false;
                }
                port = port * 10 + (c - '0');
                if (port > 65535) break;
            }
            if (port < 1 || port > 65535) {
                error = "--port 必须是 1-65535 的整数: " + value;
                return false;
            }
            out.hasPort = true;
            out.port = static_cast<std::uint16_t>(port);
            continue;
        }
        error = "未知参数: " + arg;
        return false;
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    const std::vector<std::string> args = collectArgsUtf8(argc, argv);

#ifdef _WIN32
    // 测试桩模式优先于正常守护解析：桩参数不属于生产 CLI 表面（见文件头说明）。
    // 仅扫描 `--` 之前的部分：`--` 之后原样转发给引擎，即使出现同名字面量也不得误入桩模式。
    for (const auto& arg : args) {
        if (arg == "--") break;
        if (arg == "--stub-engine" || arg == "--stub-exit-immediately") {
            return runStubMode(args);
        }
    }
#endif

    GuardCliOptions opts;
    std::string parseError;
    if (!parseGuardCli(args, opts, parseError)) {
        // LOG_BYPASS_OK: CLI 入口参数错误，logger 尚未接入，stderr 是唯一通道
        std::cerr << parseError << "\n" << guardUsageText();
        return 2;
    }
    if (opts.help) {
        // LOG_BYPASS_OK: CLI --help 输出（logger 尚未接入）
        std::cout << guardUsageText();
        return 0;
    }
    if (opts.version) {
        // LOG_BYPASS_OK: CLI --version 输出（logger 尚未接入）
        std::cout << "vf_service_guard " << BUILD_ID << "\n";
        return 0;
    }
    // 便携契约要求显式数据目录；缺省时拒绝启动，绝不回落宿主 %LOCALAPPDATA%。
    if (opts.portable && !opts.hasDataDir) {
        // LOG_BYPASS_OK: CLI 参数校验错误，logger 尚未接入
        std::cerr << "--portable 需要同时指定 --data-dir <dir>\n" << guardUsageText();
        return 2;
    }
    // --data-dir 只属于便携契约；不带 --portable 时语义未定义（禁止半吊子隔离），明确拒绝。
    if (opts.hasDataDir && !opts.portable) {
        // LOG_BYPASS_OK: CLI 参数校验错误，logger 尚未接入
        std::cerr << "--data-dir 仅用于便携模式，请与 --portable 同时指定\n" << guardUsageText();
        return 2;
    }

    GuardConfig cfg;
    cfg.exeDir = vf_service::platform::executableDir();
    cfg.dataDir = opts.dataDir;
    cfg.portableMode = opts.portable;
    cfg.engineArgs = opts.engineArgs;
    cfg.guardPort = opts.port;

    vf_service::platform::installTerminationHandler(&onTerminate);

    ServiceGuardCore core(cfg);
    std::string err;
    if (!core.initialize(&err)) {
        // LOG_BYPASS_OK: 启动期错误，日志系统尚未随守护服务接入
        std::cerr << "vf_service_guard: 初始化失败: " << err << "\n";
        return 1;
    }

    // Task W2-2：回环控制 HTTP 面。只绑定 127.0.0.1；--port 缺省为 0（系统分配临时端口）。
    vf_service::guard::GuardHttpConfig httpCfg;
    httpCfg.bindHost = "127.0.0.1";
    httpCfg.port = cfg.guardPort;
    httpCfg.sessionTtlMs = 300000;
    httpCfg.engineStopTimeoutMs = 5000;
    ServiceGuardHttpServer httpServer(core, httpCfg);
    std::string httpErr;
    if (!httpServer.start(&httpErr)) {
        // LOG_BYPASS_OK: 启动期错误，日志系统尚未随守护服务接入（错误串不含任何 token）
        std::cerr << "vf_service_guard: 控制面启动失败: " << httpErr << "\n";
        return 1;
    }
    // 控制台只打印一次性回环会话链接（含进程内存短期会话，不含磁盘持久 token）；
    // 磁盘持久 token 仅供 X-VF-Guard-Token 头使用，绝不打印、绝不进入 HTML。
    // LOG_BYPASS_OK: 控制台回环管理页链接是 CLI 启动输出契约（仅进程内存短期会话，不含磁盘持久 token）。
    std::cout << "vf_service_guard: 本机管理页（仅回环 127.0.0.1）: " << httpServer.consoleSessionLink()
              << std::endl;

    // W2-1 明确语义：首启失败直接以非零退出（不进入「无限等待」悬空态），
    // 是否由外部启动器重试由上层决定；异常退出后的自动重启由 core 监督线程负责。
    if (!core.startEngine()) {
        // LOG_BYPASS_OK: 启动期错误，日志系统尚未随守护服务接入
        std::cerr << "vf_service_guard: 引擎启动失败: " << core.lastError() << "\n";
        httpServer.stop();  // 先释放回环端口再退出，避免残留监听
        return 1;
    }

    while (!g_stopRequested.load()) {
#ifdef _WIN32
        Sleep(100);
#else
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
#endif
    }
    // 退出顺序：先停控制面（释放端口、join accept 线程）再停引擎，避免停机窗口内仍有控制面请求进来。
    httpServer.stop();
    core.stopEngine(5000);
    return 0;
}
