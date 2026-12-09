// M4-2a：服务 CLI 参数解析、CLI 覆盖优先级（CLI > env > config.json > 默认值）、
// --source 类型推断/锁定，以及 camera.flipX/flipY 持久化与 ChangeKind::Preview 判定。
// Windows 专用目标：复用 test_win_json_config_common.h 的临时目录/环境守卫。
#include "test_win_json_config_common.h"
#include "vf_service/ServiceCliArgs.h"

using namespace cfgtest;

namespace {

vf_service::ServiceCliParseResult parseArgs(std::vector<std::string> args, vf_service::ServiceCliOptions& out) {
    out = vf_service::ServiceCliOptions{};
    return vf_service::parseServiceCliArgs(args, out);
}

}  // namespace

bool test_service_cli_args_parse_and_validation() {
    using vf_service::ServiceCliParseResult;
    vf_service::ServiceCliOptions o;

    if (parseArgs({"--port", "0"}, o) != ServiceCliParseResult::Error) return false;
    if (parseArgs({"--port", "70000"}, o) != ServiceCliParseResult::Error) return false;
    if (parseArgs({"--port", "abc"}, o) != ServiceCliParseResult::Error) return false;
    if (parseArgs({"--port"}, o) != ServiceCliParseResult::Error) return false;
    if (parseArgs({"--unknown-flag"}, o) != ServiceCliParseResult::Error) return false;
    if (parseArgs({"--help"}, o) != ServiceCliParseResult::Help) return false;
    if (parseArgs({"--version"}, o) != ServiceCliParseResult::Version) return false;

    if (parseArgs({"--port", "19090", "--headless", "--host", "0.0.0.0", "--webroot", "D:\\tmp\\webroot",
                   "--config", "D:\\tmp\\cfg.json", "--source", "rtsp://example.invalid/live"},
                  o) != ServiceCliParseResult::Ok) {
        return false;
    }
    if (!o.hasPort || o.port != 19090) return false;
    if (!o.headless) return false;
    if (!o.hasHost || o.host != "0.0.0.0") return false;
    if (!o.hasWebroot) return false;
    if (!o.hasConfigPath) return false;
    if (!o.hasSource || o.source.type != "rtsp") return false;
    if (o.source.uri != L"rtsp://example.invalid/live") return false;

    // --source 类型推断：目录 → images；本地文件 → video；https → rtsp。
    const auto dir = makeTempDir("cli_infer_images");
    if (parseArgs({"--source", dir.u8string()}, o) != ServiceCliParseResult::Ok) return false;
    if (o.source.type != "images") return false;

    const auto file = dir / "clip.mp4";
    { std::ofstream(file) << "not a real video"; }
    if (parseArgs({"--source", file.u8string()}, o) != ServiceCliParseResult::Ok) return false;
    if (o.source.type != "video") return false;

    if (parseArgs({"--source", "https://example.invalid/live"}, o) != ServiceCliParseResult::Ok) return false;
    if (o.source.type != "rtsp") return false;
    return true;
}

bool test_service_cli_overrides_beat_env_and_disk() {
    const auto dir = makeTempDir("cli_override");
    const auto cfgPath = dir / "config.json";
    EnvVarGuard cfgEnv(L"VF_SERVICE_CONFIG", cfgPath.wstring().c_str());
    EnvVarGuard legacyCfg(L"RK_WCFR_CONFIG", nullptr);
    EnvVarGuard portEnv(L"VF_SERVICE_HTTP_PORT", L"18080");
    EnvVarGuard legacyPort(L"RK_WCFR_HTTP_PORT", nullptr);

    vf_service::WinJsonConfigStore store;
    vf_service::WinJsonConfigStore::CliOverrides ov;
    ov.overrideHttpPort = true;
    ov.httpPort = 19090;
    ov.overrideSource = true;
    ov.source.type = "rtsp";
    ov.source.uri = L"rtsp://cli.example/live";
    store.setCliOverrides(ov);

    std::string warn;
    if (!store.initialize(warn)) return false;

    auto cur = store.current();
    if (cur.http.port != 19090) return false;  // CLI 胜过 VF_SERVICE_HTTP_PORT=18080 与磁盘默认
    if (cur.source.type != "rtsp" || cur.source.uri != L"rtsp://cli.example/live") return false;

    // PUT 对同字段的修改只落盘、不覆盖内存中的 CLI 锁定值。
    const auto res = store.updateFromJsonBody(
        "{\"http\":{\"port\":18888},\"source\":{\"type\":\"rtsp\",\"uri\":\"rtsp://put.example/other\","
        "\"loop\":false,\"readTimeoutMs\":3000,\"reconnectMs\":1000}}");
    if (!res.ok) return false;

    cur = store.current();
    if (cur.http.port != 19090) return false;
    if (cur.source.uri != L"rtsp://cli.example/live") return false;

    std::string disk;
    if (!readAllText(cfgPath, disk)) return false;
    if (disk.find("18888") == std::string::npos) return false;   // PUT 值已落盘
    if (disk.find("19090") != std::string::npos) return false;   // CLI 值未写回磁盘

    // --config 优先于环境变量选择来源。
    const auto altPath = dir / "alt.json";
    vf_service::WinJsonConfigStore alt;
    alt.setConfigPathOverride(altPath);
    if (!alt.initialize(warn)) return false;
    return std::filesystem::exists(altPath);
}

bool test_service_cli_flip_persists_and_classifies_preview() {
    const auto dir = makeTempDir("cli_flip");
    const auto cfgPath = dir / "config.json";
    EnvVarGuard cfgEnv(L"VF_SERVICE_CONFIG", cfgPath.wstring().c_str());
    EnvVarGuard legacyCfg(L"RK_WCFR_CONFIG", nullptr);

    {
        vf_service::WinJsonConfigStore store;
        std::string warn;
        if (!store.initialize(warn)) return false;
        const auto defaults = store.current();
        if (defaults.camera.flipX || defaults.camera.flipY) return false;
        const auto res = store.updateFromJsonBody("{\"camera\":{\"flipX\":true,\"flipY\":false}}");
        if (!res.ok) return false;
    }

    {
        vf_service::WinJsonConfigStore reloaded;
        std::string warn;
        if (!reloaded.initialize(warn)) return false;
        const auto cur = reloaded.current();
        if (!cur.camera.flipX || cur.camera.flipY) return false;
    }

    // 仅翻转变化 → Preview（不重开相机）；source 任一字段变化 → Source。
    vf_service::AppConfig a;
    vf_service::AppConfig b = a;
    b.camera.flipX = true;
    if (vf_service::classifyChange(a, b) != vf_service::ChangeKind::Preview) return false;

    b = a;
    b.source.uri = L"different-uri";
    if (vf_service::classifyChange(a, b) != vf_service::ChangeKind::Source) return false;

    b = a;
    b.source.readTimeoutMs += 1;
    if (vf_service::classifyChange(a, b) != vf_service::ChangeKind::Source) return false;

    b = a;
    b.source.loop = !b.source.loop;
    if (vf_service::classifyChange(a, b) != vf_service::ChangeKind::Source) return false;
    return true;
}
