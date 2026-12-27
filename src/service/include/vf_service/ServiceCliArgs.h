#pragma once


// 服务 CLI 参数解析（M4-2a）：Windows 与 Linux 共用。
// 优先级契约：CLI 参数 > 环境变量 > config.json > 默认值；CLI 覆盖值只驻留内存。
// 消费边界：--config/--port/--source 在本卡生效；--host 的绑定鉴权语义归 M4-2b；
// --webroot 的静态根接线另行授权；--headless 为无桌面模式标记（预览跳过由活跃消费端门控承担）。

#include <filesystem>
#include <string>
#include <vector>

#include "vf_service/WinConfig.h"

namespace vf_service {

struct ServiceCliOptions {
    bool help = false;
    bool version = false;
    bool headless = false;

    // B8（便携包 P1-1）：--portable 等价于 --data-dir <exeDir>/data；--data-dir 显式指定数据根。
    bool portable = false;
    bool hasDataDir = false;
    std::filesystem::path dataDir;

    // 显式 config 路径：CLI --config 优先于 VF_SERVICE_CONFIG/RK_WCFR_CONFIG。
    // 便携模式下相对路径按 exeDir 解析（保证绿色目录整体搬移后不依赖进程 CWD）。
    bool hasConfigPath = false;
    std::filesystem::path configPath;

    bool hasPort = false;
    int port = 0;

    bool hasHost = false;
    std::string host;

    bool hasWebroot = false;
    std::filesystem::path webroot;

    bool hasSource = false;
    // 由 --source <uri> 按 URI 形态推断 type：rtsp(s):// / http(s):// → rtsp，目录 → images，
    // 其余本地文件 → video；loop/readTimeoutMs/reconnectMs 取 SourceConfig 默认值。
    SourceConfig source;

    std::string errorCode;
    std::string errorMessage;
};

enum class ServiceCliParseResult {
    Ok = 0,
    Help,
    Version,
    Error,
};

// args 为**不含程序名**的 UTF-8 参数列表。未知参数、缺值或非法端口返回 Error 并填 errorCode/errorMessage。
ServiceCliParseResult parseServiceCliArgs(const std::vector<std::string>& args, ServiceCliOptions& out);

// 采集 UTF-8 参数（不含程序名）。Windows 经 GetCommandLineW 保真转换（argv 为 ANSI 代码页，
// 直接使用会让中文路径失真）；其余平台直接使用 argv。
std::vector<std::string> collectServiceCliArgsUtf8(int argc, char** argv);

// usage 文本：如实标注 --host/--webroot 的生效卡，避免「解析了但静默不生效」。
std::string serviceCliUsageText();

// B8（便携包 P1-1）：解析服务双根路径。
// 优先级：显式 CLI --data-dir / --portable（--data-dir 胜过 --portable）→ 环境变量 VF_SERVICE_DATA_DIR →
// 未启用则系统目录模式（portableMode=false, dataDir 为空）。
ServicePathRoots resolveServicePathRoots(const ServiceCliOptions& args, const std::filesystem::path& exeDir);

}  // namespace vf_service
