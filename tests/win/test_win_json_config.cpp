#include "test_win_json_config_common.h"

using namespace cfgtest;

// PUT（updateFromJsonBody）成功后配置代数 +1，消费方可感知并恰好消费一次。
// 修复前：PUT 落盘自更新 lastWriteTime_，pollReloadOnce 检测不到，事件丢失。
bool test_config_put_bumps_generation() {
    const auto dir = makeTempDir("put_gen");
    ConfigEnvGuard env(dir / "config.json");

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);

    const std::uint64_t gen0 = store.generation();
    const auto res = store.updateFromJsonBody("{\"camera\":{\"width\":800}}");
    if (!res.ok) return false;
    const std::uint64_t gen1 = store.generation();
    return gen1 == gen0 + 1;
}

// 外部写入 config.json：pollReloadOnce 感知并 +1；再次轮询无新变更不重复 +1。
bool test_config_external_write_bumps_generation_once() {
    const auto dir = makeTempDir("ext_gen");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);

    const std::uint64_t gen0 = store.generation();
    if (!touchConfigFile(cfgPath)) return false;

    bool applied = false;
    std::string err;
    store.pollReloadOnce(applied, err);
    if (!applied) return false;  // 外部变更应被 reload
    const std::uint64_t gen1 = store.generation();
    if (gen1 != gen0 + 1) return false;  // 外部写入 +1

    // 再次轮询：无新变更，不重复 +1
    bool applied2 = false;
    store.pollReloadOnce(applied2, err);
    if (applied2) return false;
    return store.generation() == gen1;
}

// ★ 2026-09-28 新增（外部审查 [P2]「一次临时读取失败会使热重载停止重试」的**判别用例**）。
// 缺陷：`reloadFromDisk` 原先在 `readFileAll` 失败时**记录该文件的 mtime** ⇒ 之后每次轮询都在
//   `lastWriteTime_ == wt` 处早退。而「可读性恢复」这件事在 Windows 上**不会**更新 LastWriteTime
//   （解除独占占用、放宽 ACL 都只动 ChangeTime）⇒ 文件恢复可读后仍被**永久跳过**，配置一直陈旧到
//   下一次真实写入或重启，且没有任何用户可见提示。
// 修复：读取失败**不**标记已处理，下次轮询（≤1s）重试。
//
// 判别力（**确定性**，不依赖线程交错、不依赖独占句柄）：要让「旧实现红、新实现绿」，必须构造
//   「可读性恢复、但 mtime 未变」——做法是先用**超上限**的文件让读取失败（该分支填 err 且不碰
//   mtime、且 `last_write_time` 照常可取），再把文件改回合法大小，并把 mtime **精确设回**失败时
//   观察到的值。旧实现已把 lastWriteTime_ 记成该值 ⇒ 相等早退 ⇒ `applied2` 为 false（红）；
//   新实现未记 ⇒ 正常读入并应用（绿）。
// 前置锚（两处，均**响亮 return false**，绝不静默跳过）：① 第一次轮询必须失败**且带 err**
//   （否则可能只是 mtime 查询失败那条早退，等于没测到目标分支）；② 设回的 mtime 必须与 t1
//   **精确相等**（否则旧实现也会重试 ⇒ 本用例失去判别力，会退化成恒真）。
//
// ⚠️ **已知「误红面」（对抗性核查指出，如实登记，不视为缺陷但改动本用例前必须一并考虑）**：
//   ① 锚 ① 与实现常量**耦合**：超限内容 = `good + 11 MiB 空白`，而判据是
//      `kMaxConfigFileBytes`（当前 10 MiB）。**若有人把上限抬到 ≥ 11 MiB**，`readFileAll` 就会成功、
//      `applied1` 为 true ⇒ 本用例在**正确实现**上变红。⇒ 届时须同步把这里的 11 MiB 调大。
//   ② 锚 ② 对**卷的时间戳粒度**敏感：`makeTempDir` 用的是 `temp_directory_path()`；若落在
//      FAT/exFAT（2s 粒度）或某些重定向的 `%TEMP%` 上，`last_write_time(path, t1)` 会被取整 ⇒
//      `t1back != t1` ⇒ 同样在**正确实现**上变红。⇒ 本机（NTFS）实测精确，但换环境需留意。
//   ③ 同族的构造性依赖：`bumpMtimePlus2s` 失败 / 11 MiB 写入因配额或磁盘满失败 ⇒ 也是红（非静默）。
bool test_config_reload_retries_after_read_failure_without_mtime_change() {
    const auto dir = makeTempDir("reload_read_retry");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);

    // 留一份 initialize 产出的**合法**配置原文，供第 2 步原样写回（保证 schema 校验通过，
    // 避免把「内容非法 ⇒ 走隔离」误当成「重试成功」）。
    std::string good;
    if (!readAllText(cfgPath, good)) return false;
    if (good.empty()) return false;

    // 第 1 步：写入超上限内容（走 readFileAll 的「文件超过大小上限」分支）。
    std::string oversized = good;
    oversized.append(11u * 1024u * 1024u, ' ');  // 11MB > kMaxConfigFileBytes(10MB)
    if (!writeAllText(cfgPath, oversized)) return false;
    if (!bumpMtimePlus2s(cfgPath)) return false;

    std::error_code ec;
    const auto t1 = std::filesystem::last_write_time(cfgPath, ec);
    if (ec) return false;

    bool applied1 = true;
    std::string err;
    store.pollReloadOnce(applied1, err);
    if (applied1) return false;    // 前置锚 ①-a：必须先失败
    if (err.empty()) return false; // 前置锚 ①-b：且必须**带 err**（区别于 mtime 查询失败的静默早退）

    // 第 2 步：恢复可读性，但把 mtime 精确设回 t1 —— 这正是缺陷的前提。
    if (!writeAllText(cfgPath, good)) return false;
    std::filesystem::last_write_time(cfgPath, t1, ec);
    if (ec) return false;
    std::error_code ecChk;
    const auto t1back = std::filesystem::last_write_time(cfgPath, ecChk);
    if (ecChk || t1back != t1) return false;  // 前置锚 ②：设回必须精确，否则本用例无判别力

    // 第 3 步：★ 核心断言（旧实现必红）——可读性恢复后必须能重载。
    bool applied2 = false;
    store.pollReloadOnce(applied2, err);
    if (!applied2) return false;
    return true;
}

// PUT 与外部写入两来源各消费一次、无重复/遗漏（模拟服务主循环 lastGen 去重判定）。
bool test_config_put_and_external_each_consumed_once() {
    const auto dir = makeTempDir("both_gen");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);

    std::uint64_t lastApplied = store.generation();  // 服务主循环记录的已消费代数
    int consumed = 0;

    // PUT 变更 → 恰好消费一次
    const auto res = store.updateFromJsonBody("{\"camera\":{\"width\":800}}");
    if (!res.ok) return false;
    if (store.generation() != lastApplied) { lastApplied = store.generation(); consumed++; }
    if (consumed != 1) return false;
    // 无新变更 → 不重复消费
    if (store.generation() != lastApplied) consumed++;
    if (consumed != 1) return false;

    // 外部写入变更 → 再消费一次
    if (!touchConfigFile(cfgPath)) return false;
    bool applied = false;
    std::string err;
    store.pollReloadOnce(applied, err);
    if (!applied) return false;
    if (store.generation() != lastApplied) { lastApplied = store.generation(); consumed++; }
    if (consumed != 2) return false;

    return true;
}

// 默认序列化（initialize 生成的配置 JSON）应通过自身 schema。
// 修复前：buildSettingsJson 输出的任何字段若 schema 不允许（如 model.int8Enabled 曾被遗漏）
//   → 校验失败；B06-015 已修 int8Enabled，本测试系统化验证无其他不一致。
bool test_config_default_serialization_passes_schema() {
    const auto dir = makeTempDir("default_schema");
    ConfigEnvGuard env(dir / "config.json");

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);

    const std::string json = store.currentRedactedJsonPretty();
    vf_service::JsonValue doc;
    std::string perr;
    if (!vf_service::parseJson(json, doc, perr)) return false;
    std::string schemaErr;
    return vf_service::JsonSchemaValidator::validate(
        vf_service::JsonSchemaValidator::buildSettingsDocSchema(), doc, &schemaErr);
}

// 每个单字段 PUT（各对象一个代表性字段）应通过自身 schema（updateFromJsonBody 内校验）。
// 若生成配置（baseDoc）含 schema 不允许的字段，任一 PUT 都会失败。
bool test_config_each_single_field_put_passes_schema() {
    const auto dir = makeTempDir("single_field_schema");
    ConfigEnvGuard env(dir / "config.json");

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);

    const char* patches[] = {
        "{\"camera\":{\"width\":800}}",
        "{\"recognition\":{\"minFaceSizePx\":80}}",
        "{\"inference\":{\"intervalMs\":300}}",
        "{\"dnn\":{\"inputWidth\":320}}",
        "{\"model\":{\"recognition\":\"arcface\"}}",
        "{\"http\":{\"port\":8081}}",
        "{\"poster\":{\"enable\":true}}",
        "{\"log\":{\"maxRollFiles\":3}}",
        "{\"ui\":{\"windowWidth\":1024}}",
        "{\"display\":{\"width\":1920}}",
        "{\"acceleration\":{\"enableOpenCL\":false}}",
    };
    for (const char* p : patches) {
        const auto res = store.updateFromJsonBody(p);
        if (!res.ok) return false;  // 单字段 PUT 未通过 schema（生成配置含 schema 不允许字段）
    }
    return true;
}

// B08-004：默认配置“序列化 → 反序列化 → 再序列化”往返不变量 + 与运行时 schema 逐字段对拍。
//
// 判别逻辑（修复前若 C++ 侧存在字段缺口/默认值不一致即失败）：
//   1) 往返不变量：首版脱敏 JSON（currentRedactedJsonPretty，等价于 buildSettingsJson 脱敏输出）
//      经公开 API 路径 updateFromJsonBody 全量写回（内部 = parseAndValidateSettingsDoc + schema 校验 +
//      落盘），再序列化必须与首版逐字符一致。敏感字段走脱敏形态（postUrl="***"），避开加密
//      nonce 随机导致的天然不等；RK_WCFR_* 环境覆盖项会改写解析结果，先清空保证纯默认配置。
//   2) 逐字段对拍：序列化文档顶层段集 == 运行时 buildSettingsDocSchema().properties 段集，
//      且每段字段集双向一致（schema 声明的段必须被序列化，序列化字段不得越出 schema）。
bool test_config_roundtrip_and_schema_alignment() {
    // 清空会改写配置解析结果的环境覆盖项（dnn model/config、http port、poster url）。
    SetEnvironmentVariableW(L"RK_WCFR_DNN_MODEL", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_DNN_CONFIG", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_POST_URL", nullptr);

    const auto dir = makeTempDir("roundtrip_alignment");
    ConfigEnvGuard env(dir / "config.json");

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);

    const std::string json1 = store.currentRedactedJsonPretty();
    if (json1.find("\"_error\"") != std::string::npos) return false;

    // 1) 往返不变量：全量写回再序列化必须与首版一致
    const auto res = store.updateFromJsonBody(json1);
    if (!res.ok) return false;
    const std::string json2 = store.currentRedactedJsonPretty();
    if (json1 != json2) return false;

    // 2) 逐字段对拍：序列化输出字段树与运行时 schema 的段集/字段集双向一致
    vf_service::JsonValue doc;
    std::string perr;
    if (!vf_service::parseJson(json2, doc, perr) || !doc.isObject()) return false;
    const vf_service::JsonValue schema = vf_service::JsonSchemaValidator::buildSettingsDocSchema();
    const vf_service::JsonValue* schemaProps = schema.find("properties");
    if (!schemaProps || !schemaProps->isObject()) return false;

    // 段集一致：doc 顶层键集合 == schema.properties 键集合
    if (doc.o.size() != schemaProps->o.size()) return false;
    for (const auto& [k, v] : schemaProps->o) {
        if (doc.o.find(k) == doc.o.end()) return false;
        (void)v;
    }

    // 每段字段集一致：schema 声明为 object 且带 properties 的段，doc 段字段集必须相同
    for (const auto& [k, v] : schemaProps->o) {
        if (!v.isObject()) continue;
        const vf_service::JsonValue* sp = v.find("properties");
        if (!sp || !sp->isObject()) continue;  // schemaVersion 等标量段跳过
        const auto it = doc.o.find(k);
        if (it == doc.o.end() || !it->second.isObject()) return false;  // schema 段必须被序列化
        if (it->second.o.size() != sp->o.size()) return false;
        for (const auto& [fk, fv] : sp->o) {
            if (it->second.o.find(fk) == it->second.o.end()) return false;
            (void)fv;
        }
    }
    return true;
}

// B08-004-R2：脱敏全量回写不得销毁敏感字段真实值（"***" 哨兵语义 = 不修改）。
//
// 场景：API 调用者 GET settings（currentRedactedJsonPretty）拿到敏感字段的 "***" 占位，
// 直接把该输出全量回写 updateFromJsonBody。修复前 deepMergeObject 把 base 中的
// encrypted-object 覆盖为字面量 "***"；校验仅拦 isObject()，字符串 "***" 直接收下，
// parseAndValidateSettingsDoc 置 postUrl="***"，buildSettingsJson 重加密落盘 → 真实密文永久丢失。
//
// 判别：先设置真实 postUrl，再回写 "***" 占位；updateFromJsonBody 必须成功（正常合并语义
// 不变），且 store.current().poster.postUrl 必须仍是真实值（修复前为字面量 "***"）——用
// current() 访问器读内存明文，避免脱敏输出恒为 "***" 掩盖破坏（脱敏相等不可判）。
bool test_config_masked_echo_preserves_real_value() {
    // 清空环境覆盖项，避免改写解析结果（同 roundtrip 测试）
    SetEnvironmentVariableW(L"RK_WCFR_DNN_MODEL", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_DNN_CONFIG", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_POST_URL", nullptr);

    const auto dir = makeTempDir("masked_echo");
    ConfigEnvGuard env(dir / "config.json");

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);

    const std::string realUrl = "https://real.example/api/faces";
    const auto resSet = store.updateFromJsonBody(
        "{\"poster\":{\"postUrl\":\"" + realUrl + "\"}}");
    if (!resSet.ok) return false;
    if (store.current().poster.postUrl != realUrl) return false;

    // 模拟脱敏回写：echo GET 输出的 "***" 占位，同时携带一个正常字段变更（enable）
    const auto resEcho = store.updateFromJsonBody(
        "{\"poster\":{\"postUrl\":\"***\",\"enable\":true}}");
    if (!resEcho.ok) return false;

    // 修复前：postUrl 被覆盖为字面量 "***"（RED 失败点）
    if (store.current().poster.postUrl != realUrl) return false;
    // 正常字段应照常合并：哨兵剔除不得误伤同对象其他字段
    return store.current().poster.enable;
}

// 清空 postUrl 的**端到端**完备性（「经 UI 清空」这一修复的后端承重路径，此前**零覆盖**）。
//
// 为什么必须有这条：前端「把 "***" 删空并保存 = 显式清空」能成立，**前提是后端接受并持久化空串**。
//   空串在这条链上要连过四关，任一关被改坏都会让「清空」静默失效甚至更糟：
//     ① updateFromJsonBody 的 stripMaskedSentinels **只剔精确 "***"、不剔 ""**（若哪天连空串也剔，
//        语义就变成"不修改" ⇒ 清空永久不生效，且界面仍报保存成功）；
//     ② schema 的 poster.postUrl 串分支**无 minLength / pattern**（JsonSchemaValidator 也未实现
//        minLength）⇒ "" 通过校验；
//     ③ **空明文加解密往返**：encryptSensitive 分支对空串加密 ⇒ base64Encode(空缓冲) 显式早退返回
//        空 ciphertext ⇒ 解密侧只守 nonce/tag、不守 ciphertext ⇒ 还原为空明文。
//        ⚠️ 这一步在 MSVC/BCrypt 上搭了「pbInput 与 pbOutput **同为 NULL** ⇒ 按零长度认证加密处理」
//        这一**特例**的便车（空 vector 的 data() 为 nullptr）。若该特例不成立，落盘 tag 会是全零 ⇒
//        重启解密失败 ⇒ 整份 config 被隔离（FACE-CONFIG-001）⇒ **清空被静默撤销**并回落默认 URL。
//        故本用例是这条特例的**唯一**实测判据。
//     ④ 装载侧对 postUrl 用 `find("postUrl")` 的**存在性**判据（不是 getString 的缺失回退）⇒ 键存在
//        且为空串时**保留空串**，不会被 defaultAppConfig 的默认 URL 顶回。
//   ③ 最危险且全仓此前没有任何用例触达：默认 postUrl 非空（WinConfig.h 的默认值），既有的 roundtrip /
//   masked-echo 用例都不写空 postUrl，`tests/` 也从不直接测 aes256gcm*。
// 判别点：① 若 strip 改成也剔空串 / ③ 若给加密加空输入早退 / ④ 若装载侧改成"空串视为缺失"，
//   下方对应断言即变红；把 PUT 改成不落盘同样红（重载实例会看到默认 URL）。
bool test_config_empty_post_url_round_trips_and_survives_reload() {
    SetEnvironmentVariableW(L"RK_WCFR_DNN_MODEL", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_DNN_CONFIG", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);
    // 该 env 会在装载时**覆盖** postUrl（WinJsonConfig 的冗余 env 覆盖块），必须清掉否则本用例假红。
    SetEnvironmentVariableW(L"RK_WCFR_POST_URL", nullptr);

    const auto dir = makeTempDir("empty_posturl");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);

    const std::string realUrl = "https://real.example/api/faces";
    const auto resSet = store.updateFromJsonBody("{\"poster\":{\"postUrl\":\"" + realUrl + "\"}}");
    if (!resSet.ok) return false;
    if (store.current().poster.postUrl != realUrl) return false;

    // ① + ③：PUT 显式清空（这正是 UI 从「删空 "***"」发出的形状——哨兵在前端已被折算掉，补丁里就是空串）。
    // 同时改一个**可判别**的同段字段：若落盘文件被损坏到无法装载、或以默认值启动，throttleMs 会是默认
    // 100 而非 1234 ⇒ 下面那条断言即可区分「读到了同一份文件」与「整体回落默认值」。
    const auto resClear = store.updateFromJsonBody("{\"poster\":{\"postUrl\":\"\",\"throttleMs\":1234}}");
    if (!resClear.ok) return false;
    if (!store.current().poster.postUrl.empty()) {
        std::cerr << "[empty_posturl] PUT 空串后 current().poster.postUrl 非空（长度 "
                  << store.current().poster.postUrl.size() << "）" << std::endl;
        return false;
    }
    if (!std::filesystem::exists(cfgPath)) return false;

    // ② + ④：**新实例**读同一份落盘 config.json ⇒ 完整覆盖「空明文加密 → base64Encode(空) → 解密还原」
    // 与「键存在且为空串 ⇒ 保留空串」。
    vf_service::WinJsonConfigStore reloaded;
    std::string warn2;
    reloaded.initialize(warn2);
    if (!reloaded.current().poster.postUrl.empty()) {
        std::cerr << "[empty_posturl] 重载后 postUrl 非空（长度 "
                  << reloaded.current().poster.postUrl.size()
                  << "）——空明文往返失败，或空串被当成缺失而回落默认值/旧值" << std::endl;
        return false;
    }
    if (reloaded.current().poster.throttleMs != 1234) {
        std::cerr << "[empty_posturl] 重载后 throttleMs=" << reloaded.current().poster.throttleMs
                  << "（期望 1234）——落盘文件未生效或被拒后以默认值启动" << std::endl;
        return false;
    }
    return true;
}


// FACE-CONFIG-017（**核心判别 / PUT 路径**）：落盘产物必须**不含** RK_WCFR_* 环境覆盖值，而内存 cfg_ 仍含
//   （env-applied）。背景：parseAndValidateSettingsDoc 把 env 覆盖**无条件**套进 cfg；若落盘侧（序列化）沿用
//   该 env-applied cfg，一次 PUT / 回滚会把 env 值静默烤进 config.json —— 此后不带该 env 启动行为随之改变、
//   用户原值被替换。修法：本函数另留一份「套用 env **之前**」的 **env-free 快照**，落盘一律用它。
// 构造：清空 env → initialize → **先 PUT 把 http.port 置为「非默认」哨兵 12345**（无 env 时落盘 = 12345）→
//   注入 RK_WCFR_HTTP_PORT=39999 → PUT 一个无关字段（不触碰 http）。断言：① 内存 current().http.port == 39999
//   （env 生效于内存）；② 磁盘 config.json 的 http.port 仍为 **12345**（**未**被 env 值污染）。
//   ⚠️ 为何用「非默认」哨兵 12345 而非默认值 p0：若断言 `diskPort == p0`，则「快照填充被移除」时 envFreeCfg_
//   回落到**默认构造值**（其 http.port 恰为默认）⇒ 恰好也等于 p0 ⇒ 用例**误绿**（盲区，已实测）。用 12345 后，
//   删掉 parseAndValidateSettingsDoc 里那句 `if (envFreeOut) *envFreeOut = cfg;`（快照填充）⇒ 磁盘回落默认 ⇒ 红。
bool test_config_disk_write_excludes_env_overrides() {
    SetEnvironmentVariableW(L"RK_WCFR_DNN_MODEL", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_DNN_CONFIG", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_POST_URL", nullptr);

    const auto dir = makeTempDir("env_free_put_write");
    ConfigEnvGuard env(dir / "config.json");
    const auto cfgPath = dir / "config.json";

    vf_service::WinJsonConfigStore store;
    std::string warn;
    if (!store.initialize(warn)) return false;

    // 先把 http.port 置为**非默认**哨兵值（无 env 时落盘 = 该值、envFreeCfg_ 亦 = 该值）。
    constexpr int kUserPort = 12345;
    if (store.current().http.port == kUserPort) return false;  // 哨兵不得与默认值重合（否则判别失效）
    if (!store.updateFromJsonBody("{\"http\":{\"port\":12345}}").ok) return false;
    if (store.current().http.port != kUserPort) return false;

    constexpr int kEnvPort = 39999;
    if (kUserPort == kEnvPort) return false;
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", L"39999");

    const auto res = store.updateFromJsonBody("{\"camera\":{\"width\":800}}");
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);  // 及时清理，避免污染后续用例
    if (!res.ok) return false;

    const bool memHasEnv = (store.current().http.port == kEnvPort);  // ① 内存为 env-applied

    std::string disk;  // ② 磁盘为 env-free（= 用户哨兵 12345，非 env 值、也非默认值）
    if (!readAllText(cfgPath, disk)) return false;
    vf_service::JsonValue doc;
    std::string perr;
    if (!vf_service::parseJson(disk, doc, perr) || !doc.isObject()) return false;
    const vf_service::JsonValue* http = doc.find("http");
    if (!http || !http->isObject()) return false;
    const vf_service::JsonValue* pv = http->find("port");
    if (!pv || !pv->isNumber()) return false;
    const int diskPort = static_cast<int>(pv->n);

    return memHasEnv && diskPort == kUserPort;  // 修复前 diskPort == 39999（env 被烤进磁盘）⇒ 红
}

// FACE-CONFIG-017（**回滚路径判别**）：热重载被拒后的「内存写回 config.json」臂（reloadFromDisk）也必须写
//   **env-free** 版本 —— 该臂取的是 envFreeCfg_ 成员，而非 env-applied 的 cfg_。
// 构造：清空 env → initialize → **先 PUT 把 http.port 置为非默认哨兵 12345**（无 env 时落盘 = 12345、envFreeCfg_
//   = 12345）→ 注入 RK_WCFR_HTTP_PORT=39999 → PUT 一个无关字段（此后内存 cfg_ 为 env-applied port=39999、
//   envFreeCfg_ 仍为 12345）→ 外部把 config.json 改成坏内容触发 pollReloadOnce。断言：回滚写回的 config.json
//   的 http.port == **12345**（env-free）；且内存 current().http.port 仍 == 39999（回滚**不**应用、内存保持 env-applied）。
//   ⚠️ 用非默认哨兵而非默认值 p0 的理由同 test_config_disk_write_excludes_env_overrides：默认值与「快照未填充时
//   的默认构造值」重合会致**误绿**。删掉 `if (envFreeOut) *envFreeOut = cfg;` ⇒ 磁盘回落默认 ⇒ 红（已实测）。
bool test_config_rollback_write_excludes_env_overrides() {
    SetEnvironmentVariableW(L"RK_WCFR_DNN_MODEL", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_DNN_CONFIG", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_POST_URL", nullptr);

    const auto dir = makeTempDir("env_free_rollback_write");
    ConfigEnvGuard env(dir / "config.json");
    const auto cfgPath = dir / "config.json";

    vf_service::WinJsonConfigStore store;
    std::string warn;
    if (!store.initialize(warn)) return false;

    constexpr int kUserPort = 12345;
    if (store.current().http.port == kUserPort) return false;
    if (!store.updateFromJsonBody("{\"http\":{\"port\":12345}}").ok) return false;
    if (store.current().http.port != kUserPort) return false;

    constexpr int kEnvPort = 39999;
    if (kUserPort == kEnvPort) return false;
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", L"39999");
    const auto res = store.updateFromJsonBody("{\"camera\":{\"width\":800}}");
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);
    if (!res.ok) return false;
    if (store.current().http.port != kEnvPort) return false;  // 前置：内存已为 env-applied

    // 触发回滚：把 config.json 改成「JSON 可解析但被 schema 拒」的内容。
    std::string base;
    if (!readAllText(cfgPath, base)) return false;
    vf_service::JsonValue doc;
    std::string perr;
    if (!vf_service::parseJson(base, doc, perr) || !doc.isObject()) return false;
    vf_service::JsonValue* rec = doc.find("recognition");
    if (!rec || !rec->isObject()) return false;
    rec->o["minFaceSizePx"] = vf_service::JsonValue::makeString("80");  // 期望 number ⇒ schema 拒
    if (!writeAllText(cfgPath, vf_service::toJsonString(doc, true))) return false;
    if (!bumpMtimePlus2s(cfgPath)) return false;

    bool applied = true;
    std::string err;
    store.pollReloadOnce(applied, err);
    if (applied) return false;
    if (store.current().http.port != kEnvPort) return false;  // 回滚不应用：内存仍 env-applied

    // 回滚写回的 config.json 必须为 env-free（http.port == 12345，而非 env 值 39999、也非默认值）。
    std::string back;
    if (!readAllText(cfgPath, back)) return false;
    vf_service::JsonValue backDoc;
    std::string berr;
    if (!vf_service::parseJson(back, backDoc, berr) || !backDoc.isObject()) return false;
    const vf_service::JsonValue* http = backDoc.find("http");
    if (!http || !http->isObject()) return false;
    const vf_service::JsonValue* pv = http->find("port");
    if (!pv || !pv->isNumber()) return false;
    return static_cast<int>(pv->n) == kUserPort;  // 修复前 == 39999（env 被写回）⇒ 红
}

// FACE-CONFIG-017（**rotate 显式落盘路径判别**）：rotateKeyAndReencrypt 的重加密落盘用 **env-free** 快照
//   envFreeCfg_，而非 env-applied 的 cfg_ —— 否则一次密钥轮换会把 env 覆盖值烤进 config.json。
// 构造：清空 env → initialize → PUT 把 http.port 置为**非默认**哨兵 12345（无 env，落盘=12345、envFreeCfg_=12345）
//   → 注入 RK_WCFR_HTTP_PORT=39999 → PUT 一个无关字段（此后内存 cfg_=39999、envFreeCfg_=12345）→ 清 env →
//   rotate（显式重加密落盘）。断言：磁盘 http.port == **12345**（env-free），且内存 current().http.port == 39999。
// 判别力（两处均实测）：① 把 rotate 落盘改回用 cfg_（env-applied）⇒ 磁盘变 39999 ⇒ 红；② 删掉
//   parseAndValidateSettingsDoc 里的 `if (envFreeOut) *envFreeOut = cfg;`（快照填充）⇒ envFreeCfg_ 回落到默认
//   构造值（默认 port 8080）⇒ 磁盘变 8080 ⇒ 红。
bool test_config_rotate_write_excludes_env_overrides() {
    SetEnvironmentVariableW(L"RK_WCFR_DNN_MODEL", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_DNN_CONFIG", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_POST_URL", nullptr);

    const auto dir = makeTempDir("env_free_rotate_write");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    vf_service::WinJsonConfigStore store;
    std::string warn;
    if (!store.initialize(warn)) return false;

    constexpr int kUserPort = 12345;
    if (store.current().http.port == kUserPort) return false;
    if (!store.updateFromJsonBody("{\"http\":{\"port\":12345}}").ok) return false;
    if (store.current().http.port != kUserPort) return false;

    constexpr int kEnvPort = 39999;
    if (kUserPort == kEnvPort) return false;
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", L"39999");
    const auto res = store.updateFromJsonBody("{\"camera\":{\"width\":800}}");
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);
    if (!res.ok) return false;
    if (store.current().http.port != kEnvPort) return false;  // 前置：内存已 env-applied

    const auto rr = store.rotateKeyAndReencrypt();
    if (!rr.ok) {
        std::cerr << "[env_free_rotate_write] rotate 返回失败: code=" << rr.code << std::endl;
        return false;
    }
    if (store.current().http.port != kEnvPort) return false;  // rotate 不改内存 env-applied

    std::string disk;
    if (!readAllText(cfgPath, disk)) return false;
    vf_service::JsonValue doc;
    std::string perr;
    if (!vf_service::parseJson(disk, doc, perr) || !doc.isObject()) return false;
    const vf_service::JsonValue* http = doc.find("http");
    if (!http || !http->isObject()) return false;
    const vf_service::JsonValue* pv = http->find("port");
    if (!pv || !pv->isNumber()) return false;
    return static_cast<int>(pv->n) == kUserPort;  // rotate 落盘若用 cfg_ ⇒ 39999 ⇒ 红
}

// FACE-CONFIG-017（**initialize 级联迁移落盘判别**）：命中级联路径迁移时的落盘用 **env-free** 快照 envFree
//   （迁移只改 cascadePath，envFree 同步改），而非 env-applied 的 cfg —— 否则迁移写盘会把 env 覆盖值烤进磁盘。
// 构造：seed store（无 env）PUT 把 cascadePath 指到**不存在**的 tests/data 旧路径、并把 http.port 置为非默认哨兵
//   12345 → 注入 RK_WCFR_HTTP_PORT=39999 → 新 store.initialize()（读既有 config.json；cfg=env-applied 39999、
//   envFree=12345）⇒ 命中迁移分支并落盘。断言：磁盘 http.port == **12345**（env-free）；且内存 cascadePath 已改指
//   assets；且 initWarning 为空（迁移落盘成功、非降级）。
// 判别力：把迁移落盘改回用 cfg（env-applied）⇒ 磁盘 port 变 39999 ⇒ 红（已实测）。
bool test_config_migration_write_excludes_env_overrides() {
    SetEnvironmentVariableW(L"RK_WCFR_DNN_MODEL", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_DNN_CONFIG", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_POST_URL", nullptr);

    const auto dir = makeTempDir("env_free_migration_write");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    // seed：落默认配置，再经 PUT 指到旧 cascade 路径 + 非默认 port。
    vf_service::WinJsonConfigStore seed;
    std::string w;
    if (!seed.initialize(w)) return false;
    if (!seed.updateFromJsonBody(
             "{\"recognition\":{\"cascadePath\":\"tests/data/lbpcascade_frontalface.xml\"},\"http\":{\"port\":12345}}")
             .ok) {
        return false;
    }
    // 前置：旧 cascade 路径确实解析为绝对路径且该文件不存在（否则迁移分支不触发 ⇒ 用例无判别力）。
    {
        std::string txt;
        if (!readAllText(cfgPath, txt)) return false;
        vf_service::JsonValue doc;
        std::string perr;
        if (!vf_service::parseJson(txt, doc, perr) || !doc.isObject()) return false;
        const vf_service::JsonValue* rec = doc.find("recognition");
        if (!rec || !rec->isObject()) return false;
        const vf_service::JsonValue* cp = rec->find("cascadePath");
        if (!cp || !cp->isString() || cp->s.empty()) return false;
        if (std::filesystem::exists(cp->s)) return false;  // 场景前提：旧文件确实不存在
    }

    constexpr int kEnvPort = 39999;
    if (kEnvPort == 12345) return false;
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", L"39999");
    vf_service::WinJsonConfigStore store;
    std::string warn;
    if (!store.initialize(warn)) return false;
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);

    if (store.configRejectedOnLoad()) return false;
    if (!store.initWarning().empty()) return false;  // 迁移必须**成功落盘**（非降级）
    if (store.current().recognition.cascadePath.string().find("assets") == std::string::npos) return false;

    std::string disk;
    if (!readAllText(cfgPath, disk)) return false;
    vf_service::JsonValue doc;
    std::string perr;
    if (!vf_service::parseJson(disk, doc, perr) || !doc.isObject()) return false;
    const vf_service::JsonValue* http = doc.find("http");
    if (!http || !http->isObject()) return false;
    const vf_service::JsonValue* pv = http->find("port");
    if (!pv || !pv->isNumber()) return false;

    // FACE-CONFIG-017 判别锚：迁移落盘取自 **envFree 快照**（buildSettingsJson(envFree, ...)）。
    //   承重行 `envFree.recognition.cascadePath = cfg.recognition.cascadePath;` 若被删，envFree 仍持
    //   **未迁移的旧路径**（tests/data/…，该文件不存在）⇒ 磁盘写回旧路径；而 cfg 在迁移分支已改指
    //   assets 路径、经 store.current() 可见 ⇒ 二者不一致 ⇒ 红。
    //   断言「磁盘 cascadePath == 内存迁移后 cascadePath」——取内存真值比对，不复抄常量。
    const vf_service::JsonValue* rec = doc.find("recognition");
    if (!rec || !rec->isObject()) return false;
    const vf_service::JsonValue* dv = rec->find("cascadePath");
    if (!dv || !dv->isString()) return false;
    if (dv->s != store.current().recognition.cascadePath.string()) return false;  // envFree 未同步 ⇒ 磁盘旧路径 ⇒ 红

    return static_cast<int>(pv->n) == 12345;  // 迁移落盘若用 cfg ⇒ 39999 ⇒ 红
}

// FACE-CONFIG-017（**initialize 成功分支 lastGoodJsonPretty_ 判别**）：成功装载既有 config.json 时，
//   lastGoodJsonPretty_（后续 PUT 的 env-free 合并基底）由 env-free 快照序列化而来，而非 env-applied 的 cfg。
// 构造：seed（无 env）PUT 把 http.port 置为非默认哨兵 12345 → 注入 RK_WCFR_HTTP_PORT=39999 → 新 store.initialize()
//   （读既有 config.json）⇒ lastGoodJsonPretty_ 应为 env-free(12345)；清 env → PUT 一个无关字段（基底 =
//   lastGoodJsonPretty_）。断言：磁盘 http.port == **12345**。
// 判别力：把 initialize 的 `const std::string pretty = buildSettingsJson(envFree, ...)` 改回用 cfg ⇒ lastGood
//   含 env ⇒ 随后 PUT 基底变 39999 ⇒ 磁盘 39999 ⇒ 红（已实测）。
bool test_config_initialize_lastgood_excludes_env_overrides() {
    SetEnvironmentVariableW(L"RK_WCFR_DNN_MODEL", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_DNN_CONFIG", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_POST_URL", nullptr);

    const auto dir = makeTempDir("env_free_init_lastgood");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    vf_service::WinJsonConfigStore seed;
    std::string w;
    if (!seed.initialize(w)) return false;
    if (!seed.updateFromJsonBody("{\"http\":{\"port\":12345}}").ok) return false;

    constexpr int kEnvPort = 39999;
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", L"39999");
    vf_service::WinJsonConfigStore store;
    std::string warn;
    if (!store.initialize(warn)) return false;
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);
    if (store.configRejectedOnLoad()) return false;

    // PUT 一个无关字段：合并基底 = lastGoodJsonPretty_（若 env-free ⇒ 磁盘 port 保持 12345）。
    if (!store.updateFromJsonBody("{\"camera\":{\"width\":800}}").ok) return false;
    (void)kEnvPort;

    std::string disk;
    if (!readAllText(cfgPath, disk)) return false;
    vf_service::JsonValue doc;
    std::string perr;
    if (!vf_service::parseJson(disk, doc, perr) || !doc.isObject()) return false;
    const vf_service::JsonValue* http = doc.find("http");
    if (!http || !http->isObject()) return false;
    const vf_service::JsonValue* pv = http->find("port");
    if (!pv || !pv->isNumber()) return false;
    return static_cast<int>(pv->n) == 12345;  // lastGood 若为 env-applied ⇒ 磁盘 39999 ⇒ 红
}

// FACE-CONFIG-017（**reloadFromDisk 成功分支 lastGoodJsonPretty_ 判别**）：成功热重载应用外部变更时，
//   lastGoodJsonPretty_ 取 env-free 快照，供后续 PUT 作为合并基底。
// 构造：initialize（无 env）PUT 把 http.port 置为非默认哨兵 12345 → 注入 RK_WCFR_HTTP_PORT=39999 → 外部改
//   config.json（camera.width=800）触发 pollReloadOnce（applied）→ 清 env → PUT 一个无关字段。断言：① 热重载
//   应用后内存 http.port == 39999（env-applied）；② 随后 PUT 落盘 http.port == **12345**（env-free 基底）。
// 判别力：把 reload 成功分支的 `const std::string pretty = buildSettingsJson(envFree, ...)` 改回用 cfg ⇒ lastGood
//   含 env ⇒ 随后 PUT 基底变 39999 ⇒ 磁盘 39999 ⇒ 红（已实测）。
bool test_config_reload_lastgood_excludes_env_overrides() {
    SetEnvironmentVariableW(L"RK_WCFR_DNN_MODEL", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_DNN_CONFIG", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_POST_URL", nullptr);

    const auto dir = makeTempDir("env_free_reload_lastgood");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    vf_service::WinJsonConfigStore store;
    std::string warn;
    if (!store.initialize(warn)) return false;
    if (!store.updateFromJsonBody("{\"http\":{\"port\":12345}}").ok) return false;

    // 外部改一个合法字段（camera.width=800）⇒ 触发一次成功热重载。
    constexpr int kEnvPort = 39999;
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", L"39999");
    std::string base;
    if (!readAllText(cfgPath, base)) return false;
    vf_service::JsonValue doc;
    std::string perr;
    if (!vf_service::parseJson(base, doc, perr) || !doc.isObject()) return false;
    vf_service::JsonValue* cam = doc.find("camera");
    if (!cam || !cam->isObject()) return false;
    cam->o["width"] = vf_service::JsonValue::makeNumber(800);
    if (!writeAllText(cfgPath, vf_service::toJsonString(doc, true))) return false;
    if (!bumpMtimePlus2s(cfgPath)) return false;

    bool applied = false;
    std::string err;
    store.pollReloadOnce(applied, err);
    if (!applied) return false;                                // 前置：热重载必须应用
    if (store.current().http.port != kEnvPort) return false;   // ① 内存为 env-applied
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);

    // ② PUT 一个无关字段：基底 = lastGoodJsonPretty_（应为 env-free 12345）。
    if (!store.updateFromJsonBody("{\"camera\":{\"height\":600}}").ok) return false;

    std::string disk;
    if (!readAllText(cfgPath, disk)) return false;
    vf_service::JsonValue ddoc;
    std::string derr;
    if (!vf_service::parseJson(disk, ddoc, derr) || !ddoc.isObject()) return false;
    const vf_service::JsonValue* http = ddoc.find("http");
    if (!http || !http->isObject()) return false;
    const vf_service::JsonValue* pv = http->find("port");
    if (!pv || !pv->isNumber()) return false;
    return static_cast<int>(pv->n) == 12345;  // lastGood 若为 env-applied ⇒ 磁盘 39999 ⇒ 红
}


// FACE-CONFIG-004：同一 store 二次 initialize 必须复位上一轮的启动诊断。
// 同一 store 先装载坏配置（⇒ rejected + 隔离），再装载好配置 ⇒ 三个诊断字段全部复位。
bool test_config_second_initialize_resets_diagnostics() {
    const auto dir = makeTempDir("second_init_reset");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    // 1) 坏配置（截断 JSON）⇒ 首次 initialize 判为 rejected 且发生隔离。
    const std::string bad = "{\"camera\": { \"fps\": 30 ";
    if (!writeAllText(cfgPath, bad)) return false;

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);
    if (!store.configRejectedOnLoad()) return false;
    if (store.initQuarantineFileName().empty()) return false;

    // 2) 二次 initialize：config.json 已被首轮以默认值重新落地 ⇒ 装载成功，三个诊断字段必须复位。
    store.initialize(warn);
    if (store.configRejectedOnLoad()) return false;
    if (!store.initWarning().empty()) return false;
    if (!store.initQuarantineFileName().empty()) return false;
    return true;
}

// FACE-CONFIG 行为级收束：运行时**真的拒绝** schema 不允许的未知键（additionalProperties:false）。
//
// 背景：config-contract.test.js 仅查 schema **文本声明**，删掉 JsonSchemaValidator.cpp 的强制块（探针
//   在 validateSchemaRec 内）它仍绿。本用例钉住**行为**：
//   (1) PUT 路径（parseAndValidateSettingsDoc 的可达入口，间接经 updateFromJsonBody 的 schema 校验）：
//       给 camera 段加 schema 不允许的键、顶层加未知段，均必须被拒（res.ok == false）；
//   (2) 直接对运行时 schema 喂「合法默认文档 + 顶层未知键」⇒ validate 必须返回 false 且 err 非空。
//   任一强制块被删 ⇒ 未知键被收下 ⇒ 本用例变红。
bool test_config_unknown_key_rejected() {
    const auto dir = makeTempDir("unknown_key_reject");
    ConfigEnvGuard env(dir / "config.json");

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);

    // (1a) camera 段未知键。
    if (store.updateFromJsonBody("{\"camera\":{\"bogusUnknownKey\":1}}").ok) return false;
    // (1b) 顶层未知段。
    if (store.updateFromJsonBody("{\"bogusTopLevel\":{}}").ok) return false;

    // (2) 直接对运行时 schema 喂合法默认文档 + 未知键。
    const std::string json = store.currentRedactedJsonPretty();
    vf_service::JsonValue doc;
    std::string perr;
    if (!vf_service::parseJson(json, doc, perr) || !doc.isObject()) return false;
    doc.o["bogusUnknownKey"] = vf_service::JsonValue::makeNumber(1);
    std::string schemaErr;
    if (vf_service::JsonSchemaValidator::validate(
            vf_service::JsonSchemaValidator::buildSettingsDocSchema(), doc, &schemaErr)) {
        return false;  // 未知键被接受 ⇒ 收束未生效
    }
    return !schemaErr.empty();  // 失败须可见
}

// FACE-CONFIG-012：装载失败时 initialize 的**独立可见通道**（stderr 直写，FACE-CONFIG-001）必须有输出，
// 且含失败原因与（隔离成功时的）隔离文件名。此前该通道**零测试覆盖**（stderr 直写无人断言）。
// 判别力：删掉 initialize 里那句 std::cerr 直写（或把它降级为仅写 EventLogger）⇒ captured 为空 ⇒ 红。
bool test_config_load_failure_writes_stderr() {
    const auto dir = makeTempDir("stderr_load_failure");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    // 坏 JSON（截断）：readFileAll 成功、parseJson 失败 ⇒ 判定为「无法装载」⇒ 隔离 + stderr 输出。
    const std::string bad = "{\"camera\": ";
    if (!writeAllText(cfgPath, bad)) return false;

    vf_service::WinJsonConfigStore store;
    std::string warn;
    std::string captured;
    {
        StderrCapture cap(dir / "stderr_capture.log");
        store.initialize(warn);
        captured = cap.finish();
    }
    // 场景已构造（否则后续断言无意义）。
    if (!store.configRejectedOnLoad()) return false;
    // 失败原因原文必须出现在 stderr 通道上。
    if (captured.find("配置装载失败") == std::string::npos) return false;
    if (captured.find("JSON 解析失败") == std::string::npos) return false;
    // 隔离文件名（隔离成功时）也必须出现在 stderr 通道上。
    const std::string qname = store.initQuarantineFileName();
    if (qname.empty()) return false;
    if (captured.find(qname) == std::string::npos) return false;
    return true;
}

// FACE-CONFIG-012（另一半，同样重要）：合法配置装载成功时 stderr **必须为空**——正常启动零输出，
// 不得污染既有输出（含 harness / ctest 的 stderr）。
bool test_config_healthy_load_silent_stderr() {
    const auto dir = makeTempDir("stderr_healthy_silent");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    // 先生成一份合法 config.json（首次 initialize 走默认值落盘；该次不在捕获区间内）。
    {
        vf_service::WinJsonConfigStore seed;
        std::string w;
        seed.initialize(w);
    }
    if (!std::filesystem::exists(cfgPath)) return false;

    vf_service::WinJsonConfigStore store;
    std::string warn;
    std::string captured;
    {
        StderrCapture cap(dir / "stderr_capture.log");
        store.initialize(warn);
        captured = cap.finish();
    }
    if (!warn.empty()) return false;               // 健康装载无告警
    if (store.configRejectedOnLoad()) return false;
    return captured.empty();                       // ★ 正常启动零输出
}

// FACE-CONFIG-014：initialize 必须清扫上一次进程崩溃残留的回滚临时文件 config.json.rollback.tmp。
//
// 背景：reloadFromDisk 的回滚写回用**固定名** config.json.rollback.tmp（writeFileAll → moveReplaceWriteThrough），
//   进程若在这两步之间崩溃会残留该文件；修复前 initialize 与 writeAtomicallyWithBackup 都不清理它。
// 判别力：
//   (1) 正对照：预置一份残留 config.json.rollback.tmp ⇒ initialize 后必须**不存在** ⇒ 红在「不清扫」上。
//   (2) 负对照：清理必须**只针对该固定名**、不得波及合法资产——预置 `.bak` 与一份隔离产物
//       `config.json.corrupt.<毫秒>`，initialize 后它们（以及 config.json 本身）必须仍在；若清理被写成
//       remove_all / 通配删除，或误删 config.json，本组断言立即变红。
bool test_config_initialize_cleans_stale_rollback_tmp() {
    const auto dir = makeTempDir("init_clean_rollback_tmp");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    // 1) 先落盘一份合法配置（负对照载体之一）。
    {
        vf_service::WinJsonConfigStore seed;
        std::string w;
        seed.initialize(w);
    }
    if (!std::filesystem::exists(cfgPath)) return false;

    // 2) 预置崩溃残留（固定名）+ 两类**不得**被波及的合法资产。
    const std::filesystem::path rbTmp = dir / "config.json.rollback.tmp";
    const std::filesystem::path bakFile = dir / "config.json.bak";
    const std::filesystem::path corruptSample = dir / "config.json.corrupt.1700000000000";
    // 3b) FACE-CONFIG-014 判别补强：再预置一个**普通文件** config.json.tmp ⇒ initialize 后它必须仍在。
    //   若清扫被写成「同时清 config.json.tmp」（或通配删除），下面 §4 的对应断言立即变红 ⇒ 使
    //   「清扫**只**针对 rollback.tmp」有可执行判据（否则实现即使误清该名，本组其余断言仍会照绿）。
    //   ⚠️ 这里刻意用**普通文件**而非目录：目录占位是 test_config_cascade_migration_write_failure_degrades
    //   的构造手段（用**另一临时目录**强制迁移写盘失败），两者目录不同、互不干扰，但语义不同——勿混淆。
    const std::filesystem::path cfgTmp = dir / "config.json.tmp";
    if (!writeAllText(rbTmp, "{\"schemaVersion\":1}")) return false;
    if (!writeAllText(bakFile, "{\"schemaVersion\":1}")) return false;
    if (!writeAllText(corruptSample, "evidence")) return false;
    if (!writeAllText(cfgTmp, "{\"schemaVersion\":1}")) return false;
    if (!std::filesystem::exists(rbTmp)) return false;  // 场景已构造（否则后续断言退化）

    // 3) initialize 必须清扫残留。
    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);
    if (std::filesystem::exists(rbTmp)) return false;   // ★ 残留未清 ⇒ 红
    // ★ 清扫只针对 rollback.tmp：config.json.tmp 不得被扫（否则变红）。
    if (!std::filesystem::exists(cfgTmp)) return false;

    // 4) 负对照：清理只针对该固定名，合法资产不受影响，且 config.json 仍可再次正常装载。
    if (!std::filesystem::exists(cfgPath)) return false;
    if (!std::filesystem::exists(bakFile)) return false;
    if (!std::filesystem::exists(corruptSample)) return false;
    if (!std::filesystem::exists(cfgTmp)) return false;
    vf_service::WinJsonConfigStore store2;
    std::string warn2;
    store2.initialize(warn2);
    if (!warn2.empty()) return false;
    if (store2.configRejectedOnLoad()) return false;
    return true;
}


// A18（**加载器直接判别**）：loadConfigFromIniOrDefault 的 envFreeOut 必须回填「套用 RK_WCFR_* 取值
//   覆盖**之前**」的来源快照（INI + 默认值 + 路径解析），而返回值仍为 env-applied。
// 构造：把 RK_WCFR_CONFIG 指向一个真实 INI（含非默认 port / dnn 两路径 / post_url）⇒ 同时注入同名
//   RK_WCFR_* 取值覆盖 ⇒ 直接调 loadConfigFromIniOrDefault(&envFree)。断言两者分离。
// 判别点：把快照取在 env 覆盖**之后**（或干脆不回填）⇒ envFree 带上 env 值（或为空串）⇒ 红。
bool test_load_config_ini_env_free_snapshot() {
    SetEnvironmentVariableW(L"RK_WCFR_DNN_MODEL", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_DNN_CONFIG", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_POST_URL", nullptr);

    const auto dir = makeTempDir("ini_env_free_snapshot");
    const auto iniPath = dir / "cfg.ini";
    {
        std::ofstream f(iniPath, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << "[http]\nport=12345\n"
          << "[dnn]\nmodel_path=storage/models/ini_only.pb\nconfig_path=storage/models/ini_only.pbtxt\n"
          << "[poster]\npost_url=https://example.invalid/face-event-ini\n";
    }
    ConfigEnvGuard env(iniPath);  // RK_WCFR_CONFIG：来源选择（对快照与运行值同源、一并生效）
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", L"39999");
    SetEnvironmentVariableW(L"RK_WCFR_DNN_MODEL", L"storage/models/env_only.pb");
    SetEnvironmentVariableW(L"RK_WCFR_DNN_CONFIG", L"storage/models/env_only.pbtxt");
    SetEnvironmentVariableW(L"RK_WCFR_POST_URL", L"https://example.invalid/face-event-env");

    vf_service::AppConfig envFree;
    const vf_service::AppConfig applied = vf_service::loadConfigFromIniOrDefault(&envFree);
    // 立即清理 env，避免断言失败时污染后续用例。
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_DNN_MODEL", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_DNN_CONFIG", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_POST_URL", nullptr);

    // 返回值 = env-applied。
    if (applied.http.port != 39999) return false;
    if (applied.dnn.modelPath != vf_service::resolvePathFromExeDir(L"storage/models/env_only.pb")) return false;
    if (applied.dnn.configPath != vf_service::resolvePathFromExeDir(L"storage/models/env_only.pbtxt")) return false;
    if (applied.poster.postUrl != "https://example.invalid/face-event-env") return false;

    // 快照 = INI 值（未受 env 影响，且路径经 resolvePathFromExeDir 解析）。
    if (envFree.http.port != 12345) return false;
    if (envFree.dnn.modelPath != vf_service::resolvePathFromExeDir(L"storage/models/ini_only.pb")) return false;
    if (envFree.dnn.configPath != vf_service::resolvePathFromExeDir(L"storage/models/ini_only.pbtxt")) return false;
    if (envFree.poster.postUrl != "https://example.invalid/face-event-ini") return false;

    // 向后兼容：无参调用仍可用（默认 nullptr）；env 已清 ⇒ 取 INI 值（RK_WCFR_CONFIG 仍在作用域内）。
    const vf_service::AppConfig noArg = vf_service::loadConfigFromIniOrDefault();
    if (noArg.http.port != 12345) return false;
    return true;
}

// A18（**initialize INI 分支接线判别**）：首装（config.json 不存在）走 loadConfigFromIniOrDefault
//   那一支时，落盘与 envFreeCfg_/lastGoodJsonPretty_ 必须取 **env-free 来源快照**，而内存 current() 保留
//   env 值。此前该支取不到快照、只能落盘 env-applied ⇒ 首装即把 env 覆盖值烤进 config.json。
// 判别锚（避开「快照未填充 ⇒ 回落默认构造值」的误绿）：env-free 的 dnn.modelPath 由 loadConfigFromIniOrDefault
//   经 resolvePathFromExeDir 落成 `<exeDir>/storage/models/opencv_face_detector_uint8.pb`（**非空**）；
//   而「未填充」的默认构造 AppConfig 其 modelPath 为**空串**、env-applied 则为 env 值 ⇒ 三者互异、可判别。
// 判别点：initialize 的 `buildSettingsJson(cfg, …)`/`envFreeCfg_ = cfg` 若沿用 env-applied ⇒ 磁盘 modelPath
//   为 env 值（或未填充时空串）⇒ 红。
bool test_initialize_ini_branch_writes_env_free() {
    SetEnvironmentVariableW(L"RK_WCFR_DNN_MODEL", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_DNN_CONFIG", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_POST_URL", nullptr);

    const auto dir = makeTempDir("ini_branch_env_free");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);  // 首装：config.json 与 INI 均不存在 ⇒ 走 INI/默认分支

    const std::wstring envModel = L"storage/models/from_env.pb";
    SetEnvironmentVariableW(L"RK_WCFR_DNN_MODEL", envModel.c_str());
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", L"39999");
    SetEnvironmentVariableW(L"RK_WCFR_POST_URL", L"https://example.invalid/face-event-env");

    vf_service::WinJsonConfigStore store;
    std::string warn;
    if (!store.initialize(warn)) return false;
    SetEnvironmentVariableW(L"RK_WCFR_DNN_MODEL", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_POST_URL", nullptr);

    if (store.configRejectedOnLoad()) return false;
    // 内存 = env-applied。
    if (store.current().http.port != 39999) return false;
    if (store.current().dnn.modelPath != vf_service::resolvePathFromExeDir(envModel)) return false;

    // 磁盘 = env-free：dnn.modelPath 为非空默认解析路径（判别锚见函数头注释）。
    const std::string expectedFree =
        vf_service::resolvePathFromExeDir(L"storage/models/opencv_face_detector_uint8.pb").string();
    {
        std::string disk;
        if (!readAllText(cfgPath, disk)) return false;
        vf_service::JsonValue doc;
        std::string perr;
        if (!vf_service::parseJson(disk, doc, perr) || !doc.isObject()) return false;
        const vf_service::JsonValue* dnn = doc.find("dnn");
        if (!dnn || !dnn->isObject()) return false;
        const vf_service::JsonValue* mp = dnn->find("modelPath");
        if (!mp || !mp->isString()) return false;
        if (mp->s != expectedFree) {
            std::cerr << "[ini_branch_env_free] 磁盘 dnn.modelPath 非 env-free 默认路径（env 覆盖被烤进磁盘？）"
                      << std::endl;
            return false;
        }
        const vf_service::JsonValue* http = doc.find("http");
        if (!http || !http->isObject()) return false;
        const vf_service::JsonValue* pv = http->find("port");
        if (!pv || !pv->isNumber() || static_cast<int>(pv->n) != 8080) return false;
    }

    // 「轮换」仍 env-free：rotate 落盘用 envFreeCfg_。
    const auto rr = store.rotateKeyAndReencrypt();
    if (!rr.ok) return false;

    // 「撤环境后重载」：新 store（无 env）读磁盘 ⇒ 必须看到 env-free 值（env 未被烤进磁盘）。
    vf_service::WinJsonConfigStore reloaded;
    std::string w2;
    if (!reloaded.initialize(w2)) return false;
    if (reloaded.current().http.port != 8080) return false;
    if (!reloaded.current().poster.postUrl.empty()) return false;
    if (reloaded.current().dnn.modelPath != vf_service::resolvePathFromExeDir(L"storage/models/opencv_face_detector_uint8.pb")) {
        return false;
    }
    return true;
}

// ── A6：POST URL 独立校验（后端）─────────────────────────────────────

// ── M2-2b：默认配置目录 vf_service 与旧 rk_wcfr 原地回退 ─────────────
// 设计约束（docs/specs/2026-12-05-vision-core-service-evolution-design.md §5）：
//   1) 无显式环境变量时优先 %APPDATA%/vf_service/config.json；
//   2) 新路径不存在而旧 %APPDATA%/rk_wcfr/config.json 存在 ⇒ 原地继续读写（记一次 INFO），
//      绝不自动迁移/删除旧密钥与模板数据库；
//   3) 环境变量显式路径 VF_SERVICE_CONFIG > RK_WCFR_CONFIG；
//   4) 两者皆无 ⇒ 首装创建并写盘到新路径 vf_service/config.json。

// 场景 1：新旧目录同时存在 ⇒ 必须选新路径（旧目录仅作回退，不得抢占）。
bool test_config_default_dir_prefers_vf_service() {
    const auto dir = makeTempDir("dir_prefers_vf_service");
    EnvVarGuard cfgs(L"VF_SERVICE_CONFIG", nullptr);
    EnvVarGuard cfgl(L"RK_WCFR_CONFIG", nullptr);
    EnvVarGuard appdata(L"APPDATA", dir.wstring().c_str());

    std::error_code ec;
    std::filesystem::create_directories(dir / "vf_service", ec);
    std::filesystem::create_directories(dir / "rk_wcfr", ec);
    if (!writeAllText(dir / "vf_service" / "config.json", "{\"schemaVersion\":1}")) return false;
    if (!writeAllText(dir / "rk_wcfr" / "config.json", "{\"schemaVersion\":1}")) return false;

    vf_service::WinJsonConfigStore store;
    return store.configPath() == dir / "vf_service" / "config.json";
}

// 场景 2：新路径不存在、旧路径存在 ⇒ 原地读取并写入旧路径；不得创建新目录、不得迁移密钥。
bool test_config_default_dir_legacy_in_place_fallback() {
    const auto dir = makeTempDir("dir_legacy_fallback");
    EnvVarGuard cfgs(L"VF_SERVICE_CONFIG", nullptr);
    EnvVarGuard cfgl(L"RK_WCFR_CONFIG", nullptr);
    EnvVarGuard appdata(L"APPDATA", dir.wstring().c_str());

    const auto oldDir = dir / "rk_wcfr";
    const auto oldPath = oldDir / "config.json";
    const auto newPath = dir / "vf_service" / "config.json";
    std::error_code ec;
    std::filesystem::create_directories(oldDir, ec);

    // 用旧 env 指向旧路径生成一份合法配置（密钥就地生成在旧目录）。
    {
        EnvVarGuard seedEnv(L"RK_WCFR_CONFIG", oldPath.wstring().c_str());
        vf_service::WinJsonConfigStore seed;
        std::string w;
        if (!seed.initialize(w)) return false;
    }
    if (!std::filesystem::exists(oldPath)) return false;

    vf_service::WinJsonConfigStore store;
    std::string warn;
    if (!store.initialize(warn)) return false;
    if (store.configPath() != oldPath) return false;  // 原地读取旧路径
    if (std::filesystem::exists(newPath)) return false;

    // 写入仍落旧路径；新目录不得被创建。
    if (!store.updateFromJsonBody("{\"http\":{\"port\":12345}}").ok) return false;
    if (!std::filesystem::exists(oldPath)) return false;
    if (std::filesystem::exists(newPath)) return false;
    if (std::filesystem::exists(dir / "vf_service")) return false;
    return std::filesystem::exists(oldDir / "config.key.dpapi");  // 旧密钥仍在旧目录
}

// 场景 3：VF_SERVICE_CONFIG 优先于 RK_WCFR_CONFIG；主变量未设时回退旧名。
bool test_config_env_config_service_priority() {
    const auto dir = makeTempDir("env_config_priority");
    const auto primary = dir / "primary.json";
    const auto legacy = dir / "legacy.json";
    EnvVarGuard cfgl(L"RK_WCFR_CONFIG", legacy.wstring().c_str());
    EnvVarGuard cfgs(L"VF_SERVICE_CONFIG", primary.wstring().c_str());
    {
        vf_service::WinJsonConfigStore store;
        if (store.configPath() != primary) return false;  // 主变量优先
    }
    {
        EnvVarGuard clearPrimary(L"VF_SERVICE_CONFIG", nullptr);
        vf_service::WinJsonConfigStore store;
        if (store.configPath() != legacy) return false;  // 主变量未设 ⇒ 回退旧名
    }
    return true;
}

// 场景 4：新旧目录皆无 ⇒ 默认路径为新目录，且首装写盘创建该文件。
bool test_config_default_dir_creates_vf_service() {
    const auto dir = makeTempDir("dir_creates_vf_service");
    EnvVarGuard cfgs(L"VF_SERVICE_CONFIG", nullptr);
    EnvVarGuard cfgl(L"RK_WCFR_CONFIG", nullptr);
    EnvVarGuard appdata(L"APPDATA", dir.wstring().c_str());

    vf_service::WinJsonConfigStore store;
    const auto expected = dir / "vf_service" / "config.json";
    if (store.configPath() != expected) return false;
    if (std::filesystem::exists(expected)) return false;  // 场景前提：尚未创建
    std::string warn;
    if (!store.initialize(warn)) return false;
    if (!std::filesystem::exists(expected)) return false;  // 首装写盘至新路径
    return !std::filesystem::exists(dir / "rk_wcfr");
}

// M4-2a：camera.flipX/flipY 纳入配置契约后，PUT 写盘并在新 store 重新装载时保持。
bool test_config_camera_flip_roundtrip() {
    const auto dir = makeTempDir("camera_flip_roundtrip");
    ConfigEnvGuard env(dir / "config.json");

    vf_service::WinJsonConfigStore store;
    std::string warn;
    if (!store.initialize(warn)) return false;

    const auto defaults = store.current();
    if (defaults.camera.flipX || defaults.camera.flipY) return false;

    const auto res = store.updateFromJsonBody("{\"camera\":{\"flipX\":true,\"flipY\":true}}");
    if (!res.ok) return false;

    vf_service::WinJsonConfigStore reloaded;
    if (!reloaded.initialize(warn)) return false;
    const auto cur = reloaded.current();
    return cur.camera.flipX && cur.camera.flipY;
}
