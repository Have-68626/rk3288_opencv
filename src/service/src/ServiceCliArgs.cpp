#include "vf_service/ServiceCliArgs.h"
#include "vf_service/Platform.h"

#include <algorithm>
#include <cctype>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

namespace vf_service {

namespace {

bool startsWith(const std::string& text, const char* prefix) {
    const std::size_t n = std::char_traits<char>::length(prefix);
    return text.size() >= n && text.compare(0, n, prefix) == 0;
}

bool parsePort(const std::string& text, int& outPort) {
    if (text.empty()) return false;
    for (const char c : text) {
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
    }
    long long value = 0;
    for (const char c : text) {
        value = value * 10 + (c - '0');
        if (value > 65535) return false;
    }
    if (value < 1 || value > 65535) return false;
    outPort = static_cast<int>(value);
    return true;
}

void inferSourceType(const std::string& uri, SourceConfig& source) {
    const std::string lower = asciiLower(uri);
    if (startsWith(lower, "rtsp://") || startsWith(lower, "rtsps://") ||
        startsWith(lower, "http://") || startsWith(lower, "https://")) {
        source.type = "rtsp";
        return;
    }
    std::error_code ec;
    const std::filesystem::path path = wideFromUtf8(uri);
    if (!path.empty() && std::filesystem::is_directory(path, ec)) {
        source.type = "images";
        return;
    }
    source.type = "video";
}

ServiceCliParseResult fail(ServiceCliOptions& out, const char* code, const std::string& message) {
    out.errorCode = code;
    out.errorMessage = message;
    return ServiceCliParseResult::Error;
}

}  // namespace

ServiceCliParseResult parseServiceCliArgs(const std::vector<std::string>& args, ServiceCliOptions& out) {
    out = ServiceCliOptions{};
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "--help") {
            out.help = true;
            return ServiceCliParseResult::Help;
        }
        if (arg == "--version") {
            out.version = true;
            return ServiceCliParseResult::Version;
        }
        if (arg == "--headless") {
            out.headless = true;
            continue;
        }
        if (arg == "--portable") {
            // B8：等价于 --data-dir <exeDir>/data；与 --data-dir 并用时以显式 --data-dir 为准。
            out.portable = true;
            continue;
        }

        const auto takeValue = [&](const char* option, std::string& value) -> bool {
            if (i + 1 >= args.size()) {
                fail(out, "missing_value", std::string(option) + " 缺少参数值");
                return false;
            }
            value = args[++i];
            if (value.empty()) {
                fail(out, "missing_value", std::string(option) + " 参数值不能为空");
                return false;
            }
            if (value.rfind("--", 0) == 0) {
                // 紧随其后的选项（如 `--data-dir --portable`）不得被当成取值吞掉。
                fail(out, "missing_value", std::string(option) + " 缺少参数值");
                return false;
            }
            return true;
        };

        if (arg == "--config") {
            std::string value;
            if (!takeValue("--config", value)) return ServiceCliParseResult::Error;
            out.hasConfigPath = true;
            out.configPath = wideFromUtf8(value);
            continue;
        }
        if (arg == "--data-dir") {
            std::string value;
            if (!takeValue("--data-dir", value)) return ServiceCliParseResult::Error;
            out.hasDataDir = true;
            out.dataDir = wideFromUtf8(value);
            continue;
        }
        if (arg == "--port") {
            std::string value;
            if (!takeValue("--port", value)) return ServiceCliParseResult::Error;
            if (!parsePort(value, out.port)) {
                return fail(out, "invalid_port", "--port 必须是 1-65535 的整数: " + value);
            }
            out.hasPort = true;
            continue;
        }
        if (arg == "--host") {
            std::string value;
            if (!takeValue("--host", value)) return ServiceCliParseResult::Error;
            out.hasHost = true;
            out.host = value;
            continue;
        }
        if (arg == "--webroot") {
            std::string value;
            if (!takeValue("--webroot", value)) return ServiceCliParseResult::Error;
            out.hasWebroot = true;
            out.webroot = wideFromUtf8(value);
            continue;
        }
        if (arg == "--source") {
            std::string value;
            if (!takeValue("--source", value)) return ServiceCliParseResult::Error;
            out.hasSource = true;
            out.source = SourceConfig{};
            out.source.uri = wideFromUtf8(value);
            inferSourceType(value, out.source);
            continue;
        }

        return fail(out, "unknown_option", "未知参数: " + arg);
    }

    // 无参数或缺省值即正常启动；help/version 已在循环内提前返回。
    return ServiceCliParseResult::Ok;
}

std::vector<std::string> collectServiceCliArgsUtf8(int argc, char** argv) {
    std::vector<std::string> args;
#ifdef _WIN32
    (void)argc;
    (void)argv;
    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (!wargv) return args;
    args.reserve(wargc > 1 ? static_cast<std::size_t>(wargc - 1) : 0);
    for (int i = 1; i < wargc; ++i) {
        args.push_back(utf8FromWide(wargv[i] ? std::wstring(wargv[i]) : std::wstring()));
    }
    LocalFree(wargv);
#else
    args.reserve(argc > 1 ? static_cast<std::size_t>(argc - 1) : 0);
    for (int i = 1; i < argc; ++i) {
        args.push_back(argv[i] ? std::string(argv[i]) : std::string());
    }
#endif
    return args;
}

ServicePathRoots resolveServicePathRoots(const ServiceCliOptions& args, const std::filesystem::path& exeDir) {
    ServicePathRoots roots;
    roots.exeDir = exeDir;

    // 便携模式开关与数据根：显式 CLI（--data-dir 胜过 --portable）→ VF_SERVICE_DATA_DIR → 系统模式。
    bool portable = false;
    std::filesystem::path dataDir;
    if (args.hasDataDir) {
        portable = true;
        dataDir = args.dataDir;
    } else if (args.portable) {
        portable = true;
        dataDir = exeDir / L"data";
    } else {
        const std::wstring envDataDir = getEnvW(L"VF_SERVICE_DATA_DIR");
        if (!envDataDir.empty()) {
            portable = true;
            dataDir = std::filesystem::path(envDataDir);
        }
    }
    if (portable) {
        // 相对数据根按 exeDir 解析，保证绿色目录整体搬移后仍成立。
        if (dataDir.is_relative() && !exeDir.empty()) dataDir = exeDir / dataDir;
        roots.portableMode = true;
        roots.dataDir = dataDir;
    }

    // 显式配置路径：CLI --config 优先，其次 VF_SERVICE_CONFIG / RK_WCFR_CONFIG。
    if (args.hasConfigPath) {
        roots.explicitConfigPath = args.configPath;
    } else {
        const std::wstring envCfg = getEnvWFallback(L"VF_SERVICE_CONFIG", L"RK_WCFR_CONFIG");
        if (!envCfg.empty()) roots.explicitConfigPath = std::filesystem::path(envCfg);
    }
    // 便携模式下相对配置路径按 exeDir 解析（系统模式保持既有原样传参语义）。
    if (roots.portableMode && roots.explicitConfigPath.has_value() && roots.explicitConfigPath->is_relative() &&
        !exeDir.empty()) {
        roots.explicitConfigPath = exeDir / *roots.explicitConfigPath;
    }
    return roots;
}

std::string serviceCliUsageText() {
    return
        "用法: win_local_service [options]\n"
        "  --config <path>   指定 config.json（优先于 VF_SERVICE_CONFIG/RK_WCFR_CONFIG，仅本次进程；便携模式相对路径按 <exeDir> 解析）\n"
        "  --portable        便携模式：数据根为 <exeDir>/data（配置/密钥/数据库/日志/助手数据），不读宿主机 rk_wcfr\n"
        "  --data-dir <dir>  便携模式数据根目录（优先于 --portable 与 VF_SERVICE_DATA_DIR）\n"
        "  --port <port>     覆盖 HTTP 端口（1-65535；CLI > 环境变量 > config.json > 默认值）\n"
        "  --host <addr>     预留：非回环绑定的强制鉴权语义在 M4-2b 生效（本版仅解析）\n"
        "  --webroot <dir>   预留：静态根目录接线另行授权（本版仅解析）\n"
        "  --source <uri>    锁定帧源：rtsp(s):// 或 http(s):// 为 rtsp，目录为 images，其余本地文件为 video\n"
        "  --headless        无桌面模式标记（预览合成跳过由活跃消费端门控承担）\n"
        "  --version         打印版本并退出\n"
        "  --help            打印本帮助并退出\n";
}

}  // namespace vf_service
