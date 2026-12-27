// Task P1-1（B8）：服务端 --portable / --data-dir 与双根相对路径解析 GTest 用例。
// 覆盖：便携隔离（不读宿主机 rk_wcfr）、磁盘相对路径保活（迁移目录后仍可用）、
// 双根解析（只读资产/模型 → exeDir；可写运行态 → dataDir）、便携 + --config 仅覆盖配置与密钥、
// 系统模式绝对路径回写零回归。
#include "test_win_json_config_common.h"
#include "vf_service/AssistantRuntime.h"
#include "vf_service/AssistantStore.h"
#include "vf_service/EventLogger.h"
#include "vf_service/FaceDatabase.h"
#include "vf_service/JsonLite.h"
#include "vf_service/ScopedTokenRegistry.h"
#include "vf_service/ServiceCliArgs.h"
#include "vf_service/WinConfig.h"
#include "vf_service/WinJsonConfig.h"

#include <gtest/gtest.h>

using namespace cfgtest;

namespace {

std::string utf8Path(const std::filesystem::path& p) {
    return p.u8string();
}

vf_service::ServiceCliOptions parseOk(const std::vector<std::string>& args) {
    vf_service::ServiceCliOptions o;
    EXPECT_EQ(vf_service::parseServiceCliArgs(args, o), vf_service::ServiceCliParseResult::Ok);
    return o;
}

bool readSettingsDoc(const std::filesystem::path& cfgPath, vf_service::JsonValue& doc) {
    std::string raw;
    if (!readAllText(cfgPath, raw)) return false;
    std::string err;
    return vf_service::parseJson(raw, doc, err) && doc.isObject();
}

std::string jsonStringField(const vf_service::JsonValue& doc, const char* section, const char* key) {
    const vf_service::JsonValue* sec = doc.find(section);
    if (!sec || !sec->isObject()) return {};
    const vf_service::JsonValue* v = sec->find(key);
    if (!v || !v->isString()) return {};
    return v->s;
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (const char c : s) {
        if (c == '\\') {
            out += "\\\\";
        } else if (c == '"') {
            out += "\\\"";
        } else {
            out += c;
        }
    }
    return out;
}

}  // namespace

// 1) 便携模式在宿主机存在旧 rk_wcfr/config.json 时不得读取旧配置；
//    配置/密钥/数据库/日志/助手存储全部落入 <dataDir>；CLI 与环境变量优先级符合契约。
TEST(PortablePathsTest, PortableModeIsolatesAllWritesUnderDataDirAndIgnoresLegacyHostConfig) {
    const auto root = makeTempDir("portable_isolate");
    const auto appdata = root / "host" / "appdata";
    const auto legacyDir = appdata / "rk_wcfr";
    std::error_code ec;
    std::filesystem::create_directories(legacyDir, ec);
    // 旧宿主机配置（若被读取会把 camera.width 改成 777）与旧密钥占位文件。
    const auto legacyCfg = legacyDir / "config.json";
    const std::string legacyContent = "{\"camera\":{\"width\":777}}";
    ASSERT_TRUE(writeAllText(legacyCfg, legacyContent));
    const auto legacyKey = legacyDir / "config.key.dpapi";
    ASSERT_TRUE(writeAllText(legacyKey, "legacy-key-placeholder"));

    EnvVarGuard appdataEnv(L"APPDATA", appdata.wstring().c_str());
    EnvVarGuard cfgEnv(L"VF_SERVICE_CONFIG", nullptr);
    EnvVarGuard legacyCfgEnv(L"RK_WCFR_CONFIG", nullptr);
    EnvVarGuard dataDirEnv(L"VF_SERVICE_DATA_DIR", nullptr);

    const auto exeDir = root / "exe";
    std::filesystem::create_directories(exeDir, ec);

    // 优先级：CLI --portable / --data-dir > VF_SERVICE_DATA_DIR；--data-dir 胜过 --portable。
    {
        const auto envData = root / "env_data";
        EnvVarGuard envDataGuard(L"VF_SERVICE_DATA_DIR", envData.wstring().c_str());

        const auto cliPortable = parseOk({"--portable"});
        EXPECT_TRUE(cliPortable.portable);
        EXPECT_FALSE(cliPortable.hasDataDir);
        const auto roots = vf_service::resolveServicePathRoots(cliPortable, exeDir);
        EXPECT_TRUE(roots.portableMode);
        EXPECT_EQ(roots.exeDir, exeDir);
        EXPECT_EQ(roots.dataDir, exeDir / "data");

        const auto cliExplicit = parseOk({"--data-dir", utf8Path(root / "explicit_data")});
        EXPECT_TRUE(cliExplicit.hasDataDir);
        const auto explicitRoots = vf_service::resolveServicePathRoots(cliExplicit, exeDir);
        EXPECT_TRUE(explicitRoots.portableMode);
        EXPECT_EQ(explicitRoots.dataDir, root / "explicit_data");

        const auto cliNone = parseOk({});
        const auto envRoots = vf_service::resolveServicePathRoots(cliNone, exeDir);
        EXPECT_TRUE(envRoots.portableMode);
        EXPECT_EQ(envRoots.dataDir, envData);

        // 组合开关：--portable 与 --data-dir 同时给出时 --data-dir 优先（等价于显式数据根）。
        const auto cliBoth = parseOk({"--portable", "--data-dir", utf8Path(root / "combined_data")});
        EXPECT_TRUE(cliBoth.portable);
        EXPECT_TRUE(cliBoth.hasDataDir);
        const auto bothRoots = vf_service::resolveServicePathRoots(cliBoth, exeDir);
        EXPECT_TRUE(bothRoots.portableMode);
        EXPECT_EQ(bothRoots.dataDir, root / "combined_data");
    }

    const auto cli = parseOk({"--portable"});
    const auto roots = vf_service::resolveServicePathRoots(cli, exeDir);
    ASSERT_TRUE(roots.portableMode);
    const auto dataDir = roots.dataDir;

    // M1：生产使用的带 roots 构造（main 同路径）在便携模式下不执行 defaultConfigPath 宿主机探测。
    vf_service::WinJsonConfigStore store(roots);
    std::string warn;
    ASSERT_TRUE(store.initialize(warn));
    EXPECT_TRUE(warn.empty()) << warn;

    const auto cfg = store.current();
    EXPECT_NE(cfg.camera.width, 777) << "便携模式不得读取宿主机 %APPDATA%/rk_wcfr/config.json";
    EXPECT_EQ(cfg.camera.width, 640);

    // 配置 + 主密钥落在 <dataDir>/config/，旧宿主机目录一字节未动。
    EXPECT_EQ(store.configPath(), dataDir / "config" / "config.json");
    EXPECT_TRUE(std::filesystem::exists(dataDir / "config" / "config.json"));
    EXPECT_TRUE(std::filesystem::exists(dataDir / "config" / "config.key.dpapi"));
    EXPECT_TRUE(std::filesystem::exists(legacyCfg));
    EXPECT_TRUE(std::filesystem::exists(legacyKey));
    std::string legacyAfter;
    ASSERT_TRUE(readAllText(legacyCfg, legacyAfter));
    EXPECT_EQ(legacyAfter, legacyContent);
    EXPECT_FALSE(std::filesystem::exists(appdata / "vf_service"));

    // 可写运行态默认值全部指向 <dataDir>，只读资产/模型指向 <exeDir>。
    EXPECT_EQ(cfg.recognition.databasePath, dataDir / "storage" / "win_face_db.yml");
    EXPECT_EQ(cfg.log.logDir, dataDir / "storage" / "win_logs");
    EXPECT_EQ(cfg.recognition.cascadePath, exeDir / "assets" / "lbpcascade_frontalface.xml");
    EXPECT_EQ(cfg.recognition.arcFaceModelPath, exeDir / "models" / "arcface_w600k_r50.onnx");

    // 人脸库真实落盘于 <dataDir>（含 DPAPI 主密钥，均在 dataDir/storage 下）。
    vf_service::FaceDatabase db;
    ASSERT_TRUE(db.save(cfg.recognition.databasePath));
    EXPECT_TRUE(std::filesystem::exists(cfg.recognition.databasePath));
    const auto dbKeyPath = vf_service::FaceDatabase::keyPathFor(cfg.recognition.databasePath);
    EXPECT_TRUE(std::filesystem::exists(dbKeyPath));
    EXPECT_EQ(dbKeyPath.parent_path(), dataDir / "storage");

    // 日志 / 助手存储实际落盘于 <dataDir>（事件日志 + AssistantRuntime 生产装配路径）。
    vf_service::EventLogger events;
    ASSERT_TRUE(events.open(cfg.log.logDir, cfg.log.maxFileBytes, cfg.log.maxRollFiles));
    events.append("portable_probe", "probe");
    const auto assistantDir = vf_service::resolveAssistantDataDir(roots, store.configPath());
    EXPECT_EQ(assistantDir, dataDir / "assistant");
    vf_service::AssistantRuntime assistantRuntime;
    EXPECT_TRUE(assistantRuntime.initialize(assistantDir, exeDir, events));
    assistantRuntime.stop();
    events.close();
    EXPECT_TRUE(std::filesystem::exists(cfg.log.logDir / "event_log.jsonl"));

    vf_service::ScopedTokenRegistry tokens(assistantDir / "scoped_tokens.txt");
    std::string tokenText;
    std::string tokenId;
    std::string tokenErr;
    ASSERT_TRUE(tokens.issueToken(vf_service::AuthScope::L0Read, "portable-probe", tokenText, tokenId, &tokenErr));
    ASSERT_TRUE(tokens.saveAtomic(&tokenErr)) << tokenErr;
    vf_service::AssistantStore assistant(assistantDir / "assistant_store.json");
    ASSERT_TRUE(assistant.saveAtomic(&tokenErr)) << tokenErr;
    EXPECT_TRUE(std::filesystem::exists(assistantDir / "scoped_tokens.txt"));
    EXPECT_TRUE(std::filesystem::exists(assistantDir / "assistant_store.json"));
    EXPECT_FALSE(std::filesystem::exists(appdata / "rk_wcfr" / "assistant"));
}

// 2) 便携模式落盘只保留相对路径；整个目录改名搬移后新进程内存全部解析到新根目录。
TEST(PortablePathsTest, PortableConfigPersistsRelativePathsAndSurvivesDirectoryMove) {
    const auto parent = makeTempDir("portable_move_parent");
    const auto root = parent / "bundle_a";
    std::error_code ec;
    std::filesystem::create_directories(root / "exe", ec);
    EnvVarGuard cfgEnv(L"VF_SERVICE_CONFIG", nullptr);
    EnvVarGuard legacyCfgEnv(L"RK_WCFR_CONFIG", nullptr);
    EnvVarGuard dataEnv(L"VF_SERVICE_DATA_DIR", nullptr);

    const auto cli = parseOk({"--portable"});
    const auto roots = vf_service::resolveServicePathRoots(cli, root / "exe");
    ASSERT_TRUE(roots.portableMode);
    const auto exeDir = roots.exeDir;
    const auto dataDir = roots.dataDir;
    ASSERT_EQ(dataDir, exeDir / "data");

    {
        vf_service::WinJsonConfigStore store(roots);
        std::string warn;
        ASSERT_TRUE(store.initialize(warn)) << warn;
        const auto res = store.updateFromJsonBody(
            "{\"camera\":{\"width\":777},\"model\":{\"faceProfileDir\":\"profiles/demo\"}}");
        ASSERT_TRUE(res.ok) << res.message;

        const auto cfg = store.current();
        EXPECT_EQ(cfg.camera.width, 777);
        EXPECT_EQ(cfg.recognition.cascadePath, exeDir / "assets" / "lbpcascade_frontalface.xml");
        EXPECT_EQ(cfg.recognition.databasePath, dataDir / "storage" / "win_face_db.yml");
        EXPECT_EQ(cfg.recognition.arcFaceModelPath, exeDir / "models" / "arcface_w600k_r50.onnx");
        EXPECT_EQ(cfg.log.logDir, dataDir / "storage" / "win_logs");
        EXPECT_EQ(cfg.model.faceProfileDir, exeDir / "profiles" / "demo");
    }

    // 磁盘 JSON 仅存相对路径（不含临时根绝对路径）。
    const auto cfgPath = dataDir / "config" / "config.json";
    vf_service::JsonValue doc;
    ASSERT_TRUE(readSettingsDoc(cfgPath, doc));
    EXPECT_EQ(jsonStringField(doc, "recognition", "cascadePath"), "assets/lbpcascade_frontalface.xml");
    EXPECT_EQ(jsonStringField(doc, "recognition", "databasePath"), "storage/win_face_db.yml");
    EXPECT_EQ(jsonStringField(doc, "recognition", "arcFaceModelPath"), "models/arcface_w600k_r50.onnx");
    EXPECT_EQ(jsonStringField(doc, "dnn", "modelPath"), "models/opencv_face_detector_uint8.pb");
    EXPECT_EQ(jsonStringField(doc, "dnn", "configPath"), "models/opencv_face_detector.pbtxt");
    EXPECT_EQ(jsonStringField(doc, "model", "faceProfileDir"), "profiles/demo");
    EXPECT_EQ(jsonStringField(doc, "log", "logDir"), "storage/win_logs");
    std::string raw;
    ASSERT_TRUE(readAllText(cfgPath, raw));
    EXPECT_EQ(raw.find("bundle_a"), std::string::npos) << "磁盘 JSON 不得含绝对路径";

    // 整目录改名（模拟更换盘符 / 重命名绿色包目录）。
    const auto movedRoot = parent / "bundle_b";
    std::filesystem::remove_all(movedRoot, ec);
    ec.clear();
    std::filesystem::rename(root, movedRoot, ec);
    ASSERT_FALSE(ec) << ec.message();

    const auto movedExeDir = movedRoot / "exe";
    const auto movedRoots = vf_service::resolveServicePathRoots(cli, movedExeDir);
    ASSERT_TRUE(movedRoots.portableMode);
    const auto movedDataDir = movedRoots.dataDir;
    ASSERT_EQ(movedDataDir, movedExeDir / "data");

    vf_service::WinJsonConfigStore reloaded(movedRoots);
    std::string warn;
    ASSERT_TRUE(reloaded.initialize(warn)) << warn;
    const auto cur = reloaded.current();
    EXPECT_EQ(cur.camera.width, 777);
    EXPECT_EQ(cur.recognition.cascadePath, movedExeDir / "assets" / "lbpcascade_frontalface.xml");
    EXPECT_EQ(cur.recognition.databasePath, movedDataDir / "storage" / "win_face_db.yml");
    EXPECT_EQ(cur.recognition.arcFaceModelPath, movedExeDir / "models" / "arcface_w600k_r50.onnx");
    EXPECT_EQ(cur.dnn.modelPath, movedExeDir / "models" / "opencv_face_detector_uint8.pb");
    EXPECT_EQ(cur.dnn.configPath, movedExeDir / "models" / "opencv_face_detector.pbtxt");
    EXPECT_EQ(cur.log.logDir, movedDataDir / "storage" / "win_logs");
    EXPECT_EQ(cur.model.faceProfileDir, movedExeDir / "profiles" / "demo");
    EXPECT_FALSE(std::filesystem::exists(root));
}

// 3) --data-dir <独立数据目录>：只读资产/模型（含 DNN 默认优先 models/、兼容 storage/models/）
//    走 exeDir，可写运行态（databasePath/logDir/assistant）走 dataDir。
TEST(PortablePathsTest, PortableModeKeepsModelsUnderExeDirAndWritableStateUnderDataDir) {
    EnvVarGuard cfgEnv(L"VF_SERVICE_CONFIG", nullptr);
    EnvVarGuard legacyCfgEnv(L"RK_WCFR_CONFIG", nullptr);
    EnvVarGuard dataEnv(L"VF_SERVICE_DATA_DIR", nullptr);
    EnvVarGuard dnnModel(L"VF_SERVICE_DNN_MODEL", nullptr);
    EnvVarGuard dnnConfig(L"VF_SERVICE_DNN_CONFIG", nullptr);

    const auto root = makeTempDir("portable_dual_root");
    std::error_code ec;
    const auto exeDir = root / "app";
    const auto dataDir = root / "state";
    std::filesystem::create_directories(exeDir / "models", ec);
    ASSERT_TRUE(writeAllText(exeDir / "models" / "opencv_face_detector_uint8.pb", "pb"));
    ASSERT_TRUE(writeAllText(exeDir / "models" / "opencv_face_detector.pbtxt", "pbtxt"));

    const auto cli = parseOk({"--data-dir", utf8Path(dataDir)});
    const auto roots = vf_service::resolveServicePathRoots(cli, exeDir);
    ASSERT_TRUE(roots.portableMode);
    ASSERT_EQ(roots.exeDir, exeDir);
    ASSERT_EQ(roots.dataDir, dataDir);

    vf_service::WinJsonConfigStore store;
    store.setPortableRoots(roots.exeDir, roots.dataDir);
    std::string warn;
    ASSERT_TRUE(store.initialize(warn)) << warn;

    auto cfg = store.current();
    EXPECT_EQ(cfg.recognition.cascadePath, exeDir / "assets" / "lbpcascade_frontalface.xml");
    EXPECT_EQ(cfg.recognition.arcFaceModelPath, exeDir / "models" / "arcface_w600k_r50.onnx");
    EXPECT_EQ(cfg.dnn.modelPath, exeDir / "models" / "opencv_face_detector_uint8.pb");
    EXPECT_EQ(cfg.dnn.configPath, exeDir / "models" / "opencv_face_detector.pbtxt");
    EXPECT_EQ(cfg.recognition.databasePath, dataDir / "storage" / "win_face_db.yml");
    EXPECT_EQ(cfg.log.logDir, dataDir / "storage" / "win_logs");
    EXPECT_EQ(vf_service::resolveAssistantDataDir(roots, store.configPath()), dataDir / "assistant");
    EXPECT_EQ(store.configPath(), dataDir / "config" / "config.json");
    EXPECT_TRUE(std::filesystem::exists(dataDir / "config" / "config.json"));
    EXPECT_TRUE(std::filesystem::exists(dataDir / "config" / "config.key.dpapi"));
    EXPECT_FALSE(std::filesystem::exists(exeDir / "config"));

    // 显式相对路径：模型/资产类落 exeDir，写型落 dataDir。
    const auto res = store.updateFromJsonBody(
        "{\"recognition\":{\"cascadePath\":\"assets/custom.xml\"},"
        "\"model\":{\"faceProfileDir\":\"profiles/demo\"},"
        "\"log\":{\"logDir\":\"storage/custom_logs\"}}");
    ASSERT_TRUE(res.ok) << res.message;
    cfg = store.current();
    EXPECT_EQ(cfg.recognition.cascadePath, exeDir / "assets" / "custom.xml");
    EXPECT_EQ(cfg.model.faceProfileDir, exeDir / "profiles" / "demo");
    EXPECT_EQ(cfg.log.logDir, dataDir / "storage" / "custom_logs");

    // DNN 回退：<exeDir>/models/ 不存在而 <exeDir>/storage/models/ 存在时兼容查后者。
    const auto exe2 = root / "app2";
    const auto data2 = root / "state2";
    std::filesystem::create_directories(exe2 / "storage" / "models", ec);
    ASSERT_TRUE(writeAllText(exe2 / "storage" / "models" / "opencv_face_detector.pbtxt", "pbtxt"));
    vf_service::WinJsonConfigStore store2;
    store2.setPortableRoots(exe2, data2);
    std::string warn2;
    ASSERT_TRUE(store2.initialize(warn2)) << warn2;
    const auto cfg2 = store2.current();
    EXPECT_EQ(cfg2.dnn.configPath, exe2 / "storage" / "models" / "opencv_face_detector.pbtxt");
    EXPECT_EQ(cfg2.dnn.modelPath, exe2 / "models" / "opencv_face_detector_uint8.pb");

    // M3：setPortableRoots(exeDir, {}) 空 dataDir 按 <exeDir>/data 补齐（portableDataDir_ 恒非空），
    // 配置与写型路径都落该根。
    const auto exe3 = root / "app3";
    vf_service::WinJsonConfigStore emptyDataStore;
    emptyDataStore.setPortableRoots(exe3, std::filesystem::path{});
    EXPECT_EQ(emptyDataStore.configPath(), exe3 / "data" / "config" / "config.json");
    std::string warn3;
    ASSERT_TRUE(emptyDataStore.initialize(warn3)) << warn3;
    const auto cfg3 = emptyDataStore.current();
    EXPECT_EQ(cfg3.recognition.databasePath, exe3 / "data" / "storage" / "win_face_db.yml");
    EXPECT_EQ(cfg3.log.logDir, exe3 / "data" / "storage" / "win_logs");
    EXPECT_EQ(cfg3.recognition.cascadePath, exe3 / "assets" / "lbpcascade_frontalface.xml");
    vf_service::ServicePathRoots emptyRoots;
    emptyRoots.exeDir = exe3;
    emptyRoots.portableMode = true;  // dataDir 故意留空：助手目录应回退 <exeDir>/data/assistant
    EXPECT_EQ(vf_service::resolveAssistantDataDir(emptyRoots, emptyDataStore.configPath()),
              exe3 / "data" / "assistant");

    // 相对 --data-dir 按 exeDir 解析；便携助手目录跟随解析后的 dataDir。
    const auto relCli = parseOk({"--data-dir", "state_rel"});
    const auto relRoots = vf_service::resolveServicePathRoots(relCli, exeDir);
    EXPECT_TRUE(relRoots.portableMode);
    EXPECT_EQ(relRoots.dataDir, exeDir / "state_rel");
    EXPECT_EQ(vf_service::resolveAssistantDataDir(relRoots, exeDir / "state_rel" / "config" / "config.json"),
              (exeDir / "state_rel" / "assistant").lexically_normal());

    // I1/M2：makePathRelativeToRoot 规范化后判界（拒绝越界、p==root 为 "."、`/./` 归一到根内、
    // 正/反斜杠与大小写写法差异等价）。
    const auto relRoot = root / "app";
    EXPECT_FALSE(vf_service::makePathRelativeToRoot(relRoot / ".." / "outside.xml", relRoot).has_value());
    EXPECT_FALSE(vf_service::makePathRelativeToRoot(std::filesystem::path("../escape.xml"), relRoot).has_value());
    EXPECT_FALSE(vf_service::makePathRelativeToRoot(std::filesystem::path("a/../../escape.xml"), relRoot).has_value());
    const auto dotRel = vf_service::makePathRelativeToRoot(relRoot / "." / "models" / "x.onnx", relRoot);
    ASSERT_TRUE(dotRel.has_value());
    EXPECT_EQ(*dotRel, std::filesystem::path("models") / "x.onnx");
    const auto selfRel = vf_service::makePathRelativeToRoot(relRoot, relRoot);
    ASSERT_TRUE(selfRel.has_value());
    EXPECT_EQ(*selfRel, std::filesystem::path("."));
    // N3：p 或 root 带尾分隔符时仍等价判等并返回 "."（无尾分隔符歧义）。
    const std::wstring trailingSep(1, std::filesystem::path::preferred_separator);
    const auto trailingRoot = std::filesystem::path(relRoot.wstring() + trailingSep);
    const auto selfTrailingRoot = vf_service::makePathRelativeToRoot(relRoot, trailingRoot);
    ASSERT_TRUE(selfTrailingRoot.has_value());
    EXPECT_EQ(*selfTrailingRoot, std::filesystem::path("."));
    const auto trailingP = vf_service::makePathRelativeToRoot(std::filesystem::path(relRoot.wstring() + trailingSep), relRoot);
    ASSERT_TRUE(trailingP.has_value());
    EXPECT_EQ(*trailingP, std::filesystem::path("."));
    // 下钻路径在带尾分隔符的 root 下仍正确相对化。
    const auto childOfTrailing = vf_service::makePathRelativeToRoot(relRoot / "models" / "x.onnx", trailingRoot);
    ASSERT_TRUE(childOfTrailing.has_value());
    EXPECT_EQ(*childOfTrailing, std::filesystem::path("models") / "x.onnx");
#ifdef _WIN32
    // N2：Windows 下尾随空格/点分量（`.. `、`.. .`）会被 Win32 归一为 `..` ⇒ 保守判为可疑/逃逸。
    EXPECT_FALSE(vf_service::makePathRelativeToRoot(std::filesystem::path(".. /escape.xml"), relRoot).has_value());
    EXPECT_FALSE(vf_service::makePathRelativeToRoot(std::filesystem::path(".. . /escape.xml"), relRoot).has_value());
    EXPECT_FALSE(vf_service::makePathRelativeToRoot(relRoot / ".. " / "outside.xml", relRoot).has_value());
    EXPECT_FALSE(vf_service::makePathRelativeToRoot(relRoot / ".. ." / "outside.xml", relRoot).has_value());
#endif
    // 正斜杠写法（合法 Windows 路径）仍识别为根内。
    std::wstring forwardWs = relRoot.wstring();
    for (auto& ch : forwardWs) {
        if (ch == L'\\') ch = L'/';
    }
    const auto forwardPath = std::filesystem::path(forwardWs) / L"models" / L"x.onnx";
    const auto slashRel = vf_service::makePathRelativeToRoot(forwardPath, relRoot);
    ASSERT_TRUE(slashRel.has_value());
    EXPECT_EQ(slashRel->generic_string(), "models/x.onnx");
#ifdef _WIN32
    // Windows 大小写不敏感：大写盘符/目录写法仍是根内路径。
    std::wstring upperWs = relRoot.wstring();
    for (auto& ch : upperWs) {
        if (ch >= L'a' && ch <= L'z') ch = static_cast<wchar_t>(ch - L'a' + L'A');
    }
    const auto upperPath = std::filesystem::path(upperWs) / L"models" / L"x.onnx";
    EXPECT_TRUE(vf_service::makePathRelativeToRoot(upperPath, relRoot).has_value());
#endif
}

// 4) --portable 与 --config <custom/cfg.json> 并存：仅 config.json 与同级 config.key* 跟随 custom/，
//    其余可写状态（storage/、assistant/）仍落入 <dataDir>。
TEST(PortablePathsTest, PortableWithExplicitConfigOverridesOnlyConfigAndKeyPath) {
    EnvVarGuard cfgEnv(L"VF_SERVICE_CONFIG", nullptr);
    EnvVarGuard legacyCfgEnv(L"RK_WCFR_CONFIG", nullptr);
    EnvVarGuard dataEnv(L"VF_SERVICE_DATA_DIR", nullptr);

    const auto root = makeTempDir("portable_explicit_cfg");
    EnvVarGuard appdataEnv(L"APPDATA", (root / "appdata").wstring().c_str());
    std::error_code ec;
    const auto exeDir = root / "exe";
    std::filesystem::create_directories(exeDir, ec);
    const auto customCfg = root / "custom" / "cfg.json";

    const auto cli = parseOk({"--portable", "--config", utf8Path(customCfg)});
    const auto roots = vf_service::resolveServicePathRoots(cli, exeDir);
    ASSERT_TRUE(roots.portableMode);
    ASSERT_TRUE(roots.explicitConfigPath.has_value());
    EXPECT_EQ(*roots.explicitConfigPath, customCfg);
    const auto dataDir = roots.dataDir;
    ASSERT_EQ(dataDir, exeDir / "data");

    // 便携模式下相对 --config / 相对 VF_SERVICE_CONFIG 按 exeDir 解析。
    const auto relCfgCli = parseOk({"--portable", "--config", "cfg/relative.json"});
    const auto relCfgRoots = vf_service::resolveServicePathRoots(relCfgCli, exeDir);
    ASSERT_TRUE(relCfgRoots.explicitConfigPath.has_value());
    EXPECT_EQ(*relCfgRoots.explicitConfigPath, (exeDir / "cfg" / "relative.json").lexically_normal());
    {
        EnvVarGuard relEnv(L"VF_SERVICE_CONFIG", L"cfg/env_relative.json");
        const auto envCli = parseOk({"--portable"});
        const auto envRoots = vf_service::resolveServicePathRoots(envCli, exeDir);
        ASSERT_TRUE(envRoots.explicitConfigPath.has_value());
        EXPECT_EQ(*envRoots.explicitConfigPath, (exeDir / "cfg" / "env_relative.json").lexically_normal());
    }

    // M1/N1：main 同款路径——直接带 roots 构造（不探测宿主机），构造即消费 roots.explicitConfigPath
    // （无需再手动 setConfigPathOverride）。
    vf_service::WinJsonConfigStore store(roots);
    ASSERT_EQ(store.configPath(), customCfg);  // 构造后、initialize 前即已生效
    std::string warn;
    ASSERT_TRUE(store.initialize(warn)) << warn;

    EXPECT_EQ(store.configPath(), customCfg);
    EXPECT_TRUE(std::filesystem::exists(customCfg));
    EXPECT_TRUE(std::filesystem::exists(customCfg.parent_path() / "config.key.dpapi"));
    EXPECT_FALSE(std::filesystem::exists(dataDir / "config"));

    const auto cfg = store.current();
    EXPECT_EQ(cfg.recognition.databasePath, dataDir / "storage" / "win_face_db.yml");
    EXPECT_EQ(cfg.log.logDir, dataDir / "storage" / "win_logs");
    const auto assistantDir = vf_service::resolveAssistantDataDir(roots, store.configPath());
    EXPECT_EQ(assistantDir, dataDir / "assistant");
    EXPECT_EQ(assistantDir.parent_path(), dataDir);

    // N1：相对 --config 经 resolveServicePathRoots 解析后直接传入 WinJsonConfigStore(roots)，
    // config/key/bak 跟随显式目录，storage/assistant 仍按 dataDir，且默认 <dataDir>/config 不创建。
    {
        vf_service::WinJsonConfigStore relStore(relCfgRoots);
        const auto expectedRelCfg = (exeDir / "cfg" / "relative.json").lexically_normal();
        ASSERT_EQ(relStore.configPath(), expectedRelCfg);
        std::string relWarn;
        ASSERT_TRUE(relStore.initialize(relWarn)) << relWarn;
        EXPECT_TRUE(std::filesystem::exists(expectedRelCfg));
        EXPECT_TRUE(std::filesystem::exists(expectedRelCfg.parent_path() / "config.key.dpapi"));
        EXPECT_FALSE(std::filesystem::exists(dataDir / "config"));
        EXPECT_EQ(relStore.current().recognition.databasePath, dataDir / "storage" / "win_face_db.yml");
        EXPECT_EQ(relStore.current().log.logDir, dataDir / "storage" / "win_logs");
        EXPECT_EQ(vf_service::resolveAssistantDataDir(relCfgRoots, relStore.configPath()), dataDir / "assistant");
    }

    const auto res = store.updateFromJsonBody("{\"camera\":{\"width\":800}}");
    ASSERT_TRUE(res.ok) << res.message;
    EXPECT_TRUE(std::filesystem::exists(customCfg.parent_path() / "config.json.bak"));
    EXPECT_FALSE(std::filesystem::exists(dataDir / "config"));

    vf_service::JsonValue doc;
    ASSERT_TRUE(readSettingsDoc(customCfg, doc));
    EXPECT_EQ(jsonStringField(doc, "recognition", "databasePath"), "storage/win_face_db.yml");
    EXPECT_EQ(jsonStringField(doc, "log", "logDir"), "storage/win_logs");

    // M5：先 setConfigPathOverride 再 setPortableRoots 时，显式配置路径必须被保留（不被默认路径覆盖）。
    {
        vf_service::WinJsonConfigStore preOverride;
        const auto preCfg = root / "pre" / "pre.json";
        preOverride.setConfigPathOverride(preCfg);
        preOverride.setPortableRoots(roots.exeDir, roots.dataDir);
        EXPECT_EQ(preOverride.configPath(), preCfg);
        std::string warnPre;
        ASSERT_TRUE(preOverride.initialize(warnPre)) << warnPre;
        EXPECT_TRUE(std::filesystem::exists(preCfg));
        EXPECT_EQ(preOverride.current().recognition.databasePath, dataDir / "storage" / "win_face_db.yml");
    }

    // I1 行为回归：便携模式下含 `..` 的路径归一后越出根 ⇒ 以规范化绝对路径落盘（绝不被写成 `../...`
    // 相对路径，否则目录搬移后会静默指向其它文件）；写型字段含 `..` 的 PUT 仍按既有严格校验被拒。
    {
        const auto travRoot = root / "traversal";
        const auto travExe = travRoot / "exe";
        const auto travData = travRoot / "data";
        std::filesystem::create_directories(travExe, ec);
        vf_service::ServicePathRoots travRoots;
        travRoots.exeDir = travExe;
        travRoots.dataDir = travData;
        travRoots.portableMode = true;
        vf_service::WinJsonConfigStore trav(travRoots);
        std::string travWarn;
        ASSERT_TRUE(trav.initialize(travWarn)) << travWarn;
        const auto travCfgPath = travData / "config" / "config.json";

        // 绝对只读路径 `<exeDir>/../outside/cascade.xml`：归一后越出 exeDir。
        const std::string absEscape = (travExe / ".." / "outside" / "cascade.xml").string();
        const auto absRes = trav.updateFromJsonBody("{\"recognition\":{\"cascadePath\":\"" + jsonEscape(absEscape) + "\"}}");
        ASSERT_TRUE(absRes.ok) << absRes.message;
        const auto expectedOutside = (travExe / ".." / "outside" / "cascade.xml").lexically_normal();
        EXPECT_EQ(trav.current().recognition.cascadePath, expectedOutside);
        vf_service::JsonValue travDoc;
        ASSERT_TRUE(readSettingsDoc(travCfgPath, travDoc));
        const std::string storedAbs = jsonStringField(travDoc, "recognition", "cascadePath");
        EXPECT_TRUE(std::filesystem::path(storedAbs).is_absolute()) << storedAbs;
        EXPECT_NE(storedAbs.rfind("..", 0), 0u) << storedAbs;
        EXPECT_EQ(std::filesystem::path(storedAbs), expectedOutside);

        // 相对逃逸路径 `../escape.xml`：内存归一为盘外绝对路径，磁盘同样不得出现 `../` 相对形式。
        const auto relRes = trav.updateFromJsonBody("{\"recognition\":{\"cascadePath\":\"../escape.xml\"}}");
        ASSERT_TRUE(relRes.ok) << relRes.message;
        const auto expectedRelEscape = (travExe / ".." / "escape.xml").lexically_normal();
        EXPECT_EQ(trav.current().recognition.cascadePath, expectedRelEscape);
        ASSERT_TRUE(readSettingsDoc(travCfgPath, travDoc));
        const std::string storedRel = jsonStringField(travDoc, "recognition", "cascadePath");
        EXPECT_TRUE(std::filesystem::path(storedRel).is_absolute()) << storedRel;
        EXPECT_EQ(std::filesystem::path(storedRel), expectedRelEscape);

#ifdef _WIN32
        // N2：尾随空格/点分量（`.. `、`.. .`）Win32 归一为 `..` —— 相对与绝对路径都不得写成 `../` 落盘。
        const auto wsRelRes = trav.updateFromJsonBody("{\"recognition\":{\"cascadePath\":\".. /escape_ws.xml\"}}");
        ASSERT_TRUE(wsRelRes.ok) << wsRelRes.message;
        const auto expectedWsRel = (travExe / ".. " / "escape_ws.xml").lexically_normal();
        EXPECT_EQ(trav.current().recognition.cascadePath, expectedWsRel);
        ASSERT_TRUE(readSettingsDoc(travCfgPath, travDoc));
        const std::string storedWsRel = jsonStringField(travDoc, "recognition", "cascadePath");
        EXPECT_TRUE(std::filesystem::path(storedWsRel).is_absolute()) << storedWsRel;
        EXPECT_NE(storedWsRel.rfind("..", 0), 0u) << storedWsRel;
        EXPECT_EQ(std::filesystem::path(storedWsRel), expectedWsRel);

        const std::string absWs = (travExe / ".. ." / "outside_ws" / "cascade.xml").string();
        const auto wsAbsRes = trav.updateFromJsonBody("{\"recognition\":{\"cascadePath\":\"" + jsonEscape(absWs) + "\"}}");
        ASSERT_TRUE(wsAbsRes.ok) << wsAbsRes.message;
        const auto expectedWsAbs = (travExe / ".. ." / "outside_ws" / "cascade.xml").lexically_normal();
        EXPECT_EQ(trav.current().recognition.cascadePath, expectedWsAbs);
        ASSERT_TRUE(readSettingsDoc(travCfgPath, travDoc));
        const std::string storedWsAbs = jsonStringField(travDoc, "recognition", "cascadePath");
        EXPECT_TRUE(std::filesystem::path(storedWsAbs).is_absolute()) << storedWsAbs;
        EXPECT_NE(storedWsAbs.rfind("..", 0), 0u) << storedWsAbs;
        EXPECT_EQ(std::filesystem::path(storedWsAbs), expectedWsAbs);
#endif

        // 写型路径含 `..` 的 PUT 仍按既有 PathPolicy::Strict 被拒（不落盘）。
        const std::string writeEscape = (travData / ".." / "outside_logs").string();
        const auto writeRes = trav.updateFromJsonBody("{\"log\":{\"logDir\":\"" + jsonEscape(writeEscape) + "\"}}");
        EXPECT_FALSE(writeRes.ok);
    }
}

// 5) 系统模式（无 --portable/--data-dir/VF_SERVICE_DATA_DIR）：既有绝对路径解析与回写 100% 不变。
TEST(PortablePathsTest, SystemModePreservesExistingAbsolutePathRoundtrip) {
    const auto dir = makeTempDir("system_mode_roundtrip");
    const auto cfgPath = dir / "config.json";
    EnvVarGuard cfgEnv(L"VF_SERVICE_CONFIG", cfgPath.wstring().c_str());
    EnvVarGuard legacyCfgEnv(L"RK_WCFR_CONFIG", nullptr);
    EnvVarGuard dataEnv(L"VF_SERVICE_DATA_DIR", nullptr);
    // 清空会改写解析结果的 env 覆盖项（与既有 roundtrip 用例同款）。
    EnvVarGuard dnnModel(L"VF_SERVICE_DNN_MODEL", nullptr);
    EnvVarGuard dnnConfig(L"VF_SERVICE_DNN_CONFIG", nullptr);
    EnvVarGuard httpPort(L"VF_SERVICE_HTTP_PORT", nullptr);
    EnvVarGuard postUrl(L"VF_SERVICE_POST_URL", nullptr);

    const auto cli = parseOk({});
    EXPECT_FALSE(cli.portable);
    EXPECT_FALSE(cli.hasDataDir);
    const auto exeDir = vf_service::getExeDir();
    const auto roots = vf_service::resolveServicePathRoots(cli, exeDir);
    EXPECT_FALSE(roots.portableMode);
    EXPECT_TRUE(roots.dataDir.empty());
    ASSERT_TRUE(roots.explicitConfigPath.has_value());
    EXPECT_EQ(*roots.explicitConfigPath, cfgPath);

    vf_service::WinJsonConfigStore store;
    std::string warn;
    ASSERT_TRUE(store.initialize(warn)) << warn;
    EXPECT_EQ(store.configPath(), cfgPath);

    const auto cfg = store.current();
    EXPECT_EQ(cfg.recognition.cascadePath, exeDir / "assets" / "lbpcascade_frontalface.xml");
    EXPECT_EQ(cfg.recognition.databasePath, exeDir / "storage" / "win_face_db.yml");
    EXPECT_EQ(cfg.recognition.arcFaceModelPath, exeDir / "models" / "arcface_w600k_r50.onnx");
    EXPECT_EQ(cfg.dnn.modelPath, exeDir / "storage" / "models" / "opencv_face_detector_uint8.pb");
    EXPECT_EQ(cfg.dnn.configPath, exeDir / "storage" / "models" / "opencv_face_detector.pbtxt");
    EXPECT_EQ(cfg.log.logDir, exeDir / "storage" / "win_logs");

    // 磁盘按既有系统模式写绝对路径（不因 B8 改动而变相对）。
    vf_service::JsonValue doc;
    ASSERT_TRUE(readSettingsDoc(cfgPath, doc));
    EXPECT_EQ(jsonStringField(doc, "recognition", "databasePath"),
              (exeDir / "storage/win_face_db.yml").string());
    EXPECT_EQ(jsonStringField(doc, "log", "logDir"), (exeDir / "storage/win_logs").string());

    // 既有无损 roundtrip：脱敏 JSON 全量回写后再次序列化逐字符一致。
    const std::string json1 = store.currentRedactedJsonPretty();
    ASSERT_TRUE(json1.find("\"_error\"") == std::string::npos);
    const auto res = store.updateFromJsonBody(json1);
    ASSERT_TRUE(res.ok) << res.message;
    const std::string json2 = store.currentRedactedJsonPretty();
    EXPECT_EQ(json1, json2);

    // 系统模式助手目录沿用旧行为：配置所在目录；配置无父目录时回落 cwd。
    vf_service::ServicePathRoots systemRoots;
    EXPECT_EQ(vf_service::resolveAssistantDataDir(systemRoots, cfgPath), dir);
    EXPECT_EQ(vf_service::resolveAssistantDataDir(systemRoots, std::filesystem::path("config.json")),
              std::filesystem::current_path());

    // 便携助手目录边界：相对 dataDir 按 exeDir 解析，空 dataDir 回落 <exeDir>/data。
    vf_service::ServicePathRoots portableRel;
    portableRel.portableMode = true;
    portableRel.exeDir = exeDir;
    portableRel.dataDir = "state_rel";
    EXPECT_EQ(vf_service::resolveAssistantDataDir(portableRel, cfgPath),
              (exeDir / "state_rel" / "assistant").lexically_normal());
    vf_service::ServicePathRoots portableEmptyData;
    portableEmptyData.portableMode = true;
    portableEmptyData.exeDir = exeDir;
    EXPECT_EQ(vf_service::resolveAssistantDataDir(portableEmptyData, cfgPath),
              (exeDir / "data" / "assistant").lexically_normal());
}

// 6) 观察项收口：便携写型路径可写根白名单（PUT/手工配置均不得越出 dataDir）、
//    `--data-dir --portable` 等选项值缺值不得吞掉后续选项、便携相对 --config 按 exeDir 解析。
TEST(PortablePathsTest, PortableWritableWhitelistAndCliMissingValueGuard) {
    EnvVarGuard cfgEnv(L"VF_SERVICE_CONFIG", nullptr);
    EnvVarGuard legacyCfgEnv(L"RK_WCFR_CONFIG", nullptr);
    EnvVarGuard dataEnv(L"VF_SERVICE_DATA_DIR", nullptr);

    const auto root = makeTempDir("portable_writable_whitelist");
    std::error_code ec;
    const auto exeDir = root / "exe";
    const auto dataDir = exeDir / "data";
    const auto outside = root / "outside";
    std::filesystem::create_directories(exeDir, ec);
    std::filesystem::create_directories(outside, ec);

    // 观察项 2：取值选项后紧跟另一选项时按 missing_value 拒绝，不把 `--portable` 当目录名吞掉。
    {
        vf_service::ServiceCliOptions badData;
        EXPECT_EQ(vf_service::parseServiceCliArgs({"--data-dir", "--portable"}, badData),
                  vf_service::ServiceCliParseResult::Error);
        EXPECT_EQ(badData.errorCode, "missing_value");
        vf_service::ServiceCliOptions badCfg;
        EXPECT_EQ(vf_service::parseServiceCliArgs({"--config", "--portable"}, badCfg),
                  vf_service::ServiceCliParseResult::Error);
        EXPECT_EQ(badCfg.errorCode, "missing_value");
    }

    const auto cli = parseOk({"--portable"});
    const auto roots = vf_service::resolveServicePathRoots(cli, exeDir);
    ASSERT_TRUE(roots.portableMode);
    ASSERT_EQ(roots.dataDir, dataDir);

    // 观察项 1：PUT 写型路径的绝对路径必须位于 dataDir 内；越界拒绝且不落盘。
    vf_service::WinJsonConfigStore store(roots);
    std::string warn;
    ASSERT_TRUE(store.initialize(warn)) << warn;
    const auto outsideDb = (outside / "db.yml").string();
    const auto outsideLogs = (outside / "logs").string();
    {
        const auto res = store.updateFromJsonBody(
            "{\"recognition\":{\"databasePath\":\"" + jsonEscape(outsideDb) + "\"}}");
        EXPECT_FALSE(res.ok);
        EXPECT_EQ(res.httpStatus, 400);
        EXPECT_EQ(store.current().recognition.databasePath, dataDir / "storage" / "win_face_db.yml");
        const auto resLog = store.updateFromJsonBody("{\"log\":{\"logDir\":\"" + jsonEscape(outsideLogs) + "\"}}");
        EXPECT_FALSE(resLog.ok);
        EXPECT_EQ(resLog.httpStatus, 400);
        EXPECT_EQ(store.current().log.logDir, dataDir / "storage" / "win_logs");
    }

    // dataDir 内的绝对路径合法：内存指向该路径，磁盘保留相对路径。
    const auto insideDb = dataDir / "custom" / "inside_db.yml";
    {
        const auto res = store.updateFromJsonBody(
            "{\"recognition\":{\"databasePath\":\"" + jsonEscape(insideDb.string()) + "\"}}");
        ASSERT_TRUE(res.ok) << res.message;
        EXPECT_EQ(store.current().recognition.databasePath, insideDb.lexically_normal());
        vf_service::JsonValue doc;
        ASSERT_TRUE(readSettingsDoc(store.configPath(), doc));
        EXPECT_EQ(std::filesystem::path(jsonStringField(doc, "recognition", "databasePath")),
                  std::filesystem::path("custom") / "inside_db.yml");
    }

    // 观察项 1（手工配置）：既有 config.json 携带越界绝对写路径时，启动装载不失败（只钳不拒），
    // 写型路径回退到 dataDir 默认值并产生可见告警，绝不把落盘外路径带入运行时。
    {
        vf_service::JsonValue doc;
        ASSERT_TRUE(readSettingsDoc(store.configPath(), doc));
        vf_service::JsonValue* rec = doc.find("recognition");
        vf_service::JsonValue* log = doc.find("log");
        ASSERT_NE(rec, nullptr);
        ASSERT_NE(log, nullptr);
        ASSERT_NE(rec->find("databasePath"), nullptr);
        ASSERT_NE(log->find("logDir"), nullptr);
        rec->find("databasePath")->s = outsideDb;
        log->find("logDir")->s = outsideLogs;
        ASSERT_TRUE(writeAllText(store.configPath(), vf_service::toJsonString(doc, true)));

        vf_service::WinJsonConfigStore reloaded(roots);
        std::string reloadWarn;
        ASSERT_TRUE(reloaded.initialize(reloadWarn));
        EXPECT_FALSE(reloadWarn.empty());
        EXPECT_NE(reloadWarn.find("便携模式写型路径"), std::string::npos) << reloadWarn;
        EXPECT_EQ(reloaded.current().recognition.databasePath, dataDir / "storage" / "win_face_db.yml");
        EXPECT_EQ(reloaded.current().log.logDir, dataDir / "storage" / "win_logs");
    }

    // 观察项 3：便携相对 --config 按 exeDir（而非进程 CWD）解析的契约已明示并钉死。
    EXPECT_NE(vf_service::serviceCliUsageText().find("便携模式相对路径按 <exeDir> 解析"), std::string::npos);
    const auto relativeCfg = parseOk({"--portable", "--config", "cfg/relative.json"});
    const auto relativeRoots = vf_service::resolveServicePathRoots(relativeCfg, exeDir);
    ASSERT_TRUE(relativeRoots.explicitConfigPath.has_value());
    EXPECT_EQ(*relativeRoots.explicitConfigPath, (exeDir / "cfg" / "relative.json").lexically_normal());
}
