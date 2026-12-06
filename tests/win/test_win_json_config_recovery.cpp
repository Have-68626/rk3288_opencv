#include "test_win_json_config_common.h"

using namespace cfgtest;

// FACE-CONFIG-001 T1：config.json 存在但被 schema 拒绝 ⇒ 先改名另存（保全证据）再以默认值启动。
//
// 判别性断言：隔离文件内容必须与原坏文件**逐字节相同**——否则只是「删掉重建」，不是保全证据。
bool test_config_rejected_load_quarantines_and_degrades() {
    const auto dir = makeTempDir("reject_quarantine");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    // 1) 先落盘一份默认（合法）配置，作为「真实用户配置」基底。
    {
        vf_service::WinJsonConfigStore s;
        std::string w;
        s.initialize(w);
    }
    // 2) 引入单处类型错误：minFaceSizePx 期望 number，改为字符串 ⇒ JSON 可解析但 schema 拒绝。
    std::string base;
    if (!readAllText(cfgPath, base)) return false;
    vf_service::JsonValue doc;
    std::string perr;
    if (!vf_service::parseJson(base, doc, perr) || !doc.isObject()) return false;
    vf_service::JsonValue* rec = doc.find("recognition");
    if (!rec || !rec->isObject()) return false;
    rec->o["minFaceSizePx"] = vf_service::JsonValue::makeString("80");
    const std::string bad = vf_service::toJsonString(doc, true);
    if (!writeAllText(cfgPath, bad)) return false;

    // 3) 启动装载：坏配置必须被隔离且降级启动。
    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);

    // (e) 诊断访问器：降级启动 + 有隔离文件名 + 告警副本一致。
    if (!store.configRejectedOnLoad()) return false;
    const std::string qname = store.initQuarantineFileName();
    if (qname.empty()) return false;
    if (store.initWarning() != warn) return false;
    // (d) 告警非空且含隔离文件名。
    if (warn.empty() || warn.find(qname) == std::string::npos) return false;

    // (a) 目录里恰好一个隔离文件，且名字与访问器一致（时间戳 → 只能前缀匹配，不得硬编码）。
    const auto corrupts = listCorruptConfigs(dir);
    if (corrupts.size() != 1) return false;
    if (corrupts[0].filename().string() != qname) return false;
    // (b) 隔离文件内容与原坏文件逐字节相同（保全证据）。
    std::string qtext;
    if (!readAllText(corrupts[0], qtext)) return false;
    if (qtext != bad) return false;

    // (c) config.json 仍存在（以默认值重新落地），且可被再次正常装载。
    if (!std::filesystem::exists(cfgPath)) return false;
    vf_service::WinJsonConfigStore store2;
    std::string warn2;
    store2.initialize(warn2);
    if (!warn2.empty()) return false;
    if (store2.configRejectedOnLoad()) return false;
    return true;
}

// FACE-CONFIG-001 T2：语法坏 JSON（截断）同属「无法装载」⇒ 同样隔离 + 降级，且内容逐字节保全。
// 覆盖 parseAndValidateSettingsDoc 的「解析失败」分支（readFileAll 成功、parseJson 失败）。
bool test_config_parse_failure_quarantines_and_degrades() {
    const auto dir = makeTempDir("parse_quarantine");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    const std::string bad = "{\"camera\": ";  // 截断，parseJson 必然失败
    if (!writeAllText(cfgPath, bad)) return false;

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);

    if (!store.configRejectedOnLoad()) return false;
    const std::string qname = store.initQuarantineFileName();
    if (qname.empty()) return false;
    if (warn.empty() || warn.find(qname) == std::string::npos) return false;

    const auto corrupts = listCorruptConfigs(dir);
    if (corrupts.size() != 1) return false;
    std::string qtext;
    if (!readAllText(corrupts[0], qtext)) return false;
    if (qtext != bad) return false;
    return true;
}

// FACE-CONFIG-001 T3（负对照）：合法 config.json 不得被隔离，且无告警、非降级启动。
bool test_config_healthy_load_not_quarantined() {
    const auto dir = makeTempDir("healthy_no_quarantine");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    // 先落盘一份默认（合法）配置。
    {
        vf_service::WinJsonConfigStore s;
        std::string w;
        s.initialize(w);
    }
    if (!std::filesystem::exists(cfgPath)) return false;

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);

    if (!warn.empty()) return false;
    if (store.configRejectedOnLoad()) return false;
    if (!store.initQuarantineFileName().empty()) return false;
    if (!store.initWarning().empty()) return false;
    if (!listCorruptConfigs(dir).empty()) return false;  // 健康配置绝不产生隔离文件
    return true;
}

// FACE-CONFIG-001 T4（**核心不变量**）：隔离失败时，坏配置**永不**被销毁。
// 修复前的失效模式是「无法装载 ⇒ 无条件覆盖写 config.json」，坏文件被整份丢弃；新语义的底线是：
// 坏文件**要么改名另存、要么原封不动**——绝不允许「既没另存、又被覆盖」这第三种结局。
// 构造手段：以**独占句柄**（dwShareMode = 0）持有 config.json ⇒ 随后对该文件的 rename 会失败
//（Windows 上目标句柄未共享删除权限时 MoveFileEx 报 sharing violation）。此时：
//   · 隔离必然失败 ⇒ initQuarantineFileName() 必须为空、目录里不得出现 *.corrupt.*；
//   · config.json 内容必须与写入时**逐字节相同** —— 这就是「保全证据」的可执行判据。
// 附带：本用例实际走的是「不可读」分支（独占句柄使 ifstream 打开即失败），补齐了此前只覆盖
// 「解析失败」的空白。
// ⚠️ **判别力边界（如实标注）**：本构造下**写盘本身也会失败**——`writeAtomicallyWithBackup` 的
//    `MoveFileExW` 对同一个独占句柄同样报 sharing violation，故「原文件未被销毁」在这里**也会**由
//    「覆盖恰好失败」达成。也就是说，本用例断言的是**结果**，它**不能**把 initialize 里的
//    `skipWrite` 护栏（「隔离失败 ⇒ 不落盘」）与「落盘恰好也失败了」区分开。
//    为补上该护栏的判别力，本用例**另加一条副作用断言**：若 `skipWrite` 被移除而写盘路径被进入，
//    `writeAtomicallyWithBackup` 会在替换目标**之前**先做 `.bak` 轮转（把既有 `config.json.bak`
//    改名为 `.bak.1`）——这一步不触碰被独占句柄锁住的 config.json，因此**必然成功**。
//    于是「`.bak` 原封不动且不存在 `.bak.1`」即可判别「写盘路径未被进入」。
bool test_config_quarantine_failure_preserves_original() {
    const auto dir = makeTempDir("quarantine_failure_preserves");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    const std::string bad = "{\"camera\": { \"fps\": 30 ";  // 截断 JSON；内容独特，便于逐字节比对
    if (!writeAllText(cfgPath, bad)) return false;
    // 预置一份 .bak，用于判别「写盘路径是否被进入」（见上方判别力边界说明）。
    if (!writeAllText(dir / "config.json.bak", "{\"schemaVersion\":1}")) return false;

    const HANDLE hold = CreateFileW(cfgPath.wstring().c_str(), GENERIC_READ, 0, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    // 构造不出场景时必须**响亮失败**，绝不静默跳过——否则本用例会退化成恒真断言。
    if (hold == INVALID_HANDLE_VALUE) return false;

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);

    const bool rejected = store.configRejectedOnLoad();
    const bool noQuarantineName = store.initQuarantineFileName().empty();
    const bool noCorruptFile = listCorruptConfigs(dir).empty();
    const bool warned = !warn.empty();
    const bool bakUntouched = std::filesystem::exists(dir / "config.json.bak");
    const bool noBakRotation = !std::filesystem::exists(dir / "config.json.bak.1");

    CloseHandle(hold);  // 释放独占句柄，随后才可安全读回原文件

    std::string after;
    const bool readOk = readAllText(cfgPath, after);

    if (!rejected) return false;         // 独占句柄下不可读 ⇒ 必须判定为「无法装载」
    if (!warned) return false;           // 失败必须可见（warnOut，并同时直写 stderr）
    if (!noQuarantineName) return false; // 隔离确实失败了
    if (!noCorruptFile) return false;    // 失败就不该有隔离产物
    if (!bakUntouched) return false;     // .bak 被轮转 ⇒ 写盘路径被进入（skipWrite 护栏失效）
    if (!noBakRotation) return false;    // 同上，双保险（轮转产物出现即证明写盘被调用）
    if (!readOk) return false;
    if (after != bad) return false;      // ★ 核心断言：原文件逐字节未被动过
    return true;
}

// FACE-CONFIG-006（命名格式）+ FACE-CONFIG-007（隔离 = 改名/移动而非拷贝）合并用例。
//
// (1) 命名格式：隔离产物必须为 config.json.corrupt.<十进制毫秒>。断言后缀为纯数字且位数 ≥ 12
//     ——毫秒时间戳自 epoch 约 1.7e12（13 位），秒级约 1.7e9（10 位），故位数可判「毫秒而非秒」；
//     后缀非纯十进制则说明换成了秒/其它后缀（如 .bak）。
// (2) 移动判据：比对隔离**前后**两个文件的唯一标识（卷序列号 + 文件索引）。重命名只改目录项、
//     保留 MFT 记录（文件索引不变）；拷贝会新建文件、得到不同标识。故「标识相同」⟺ 隔离是移动而非拷贝。
//     判别力说明：仅断言「隔离内容与原内容逐字节相同」**不能**区分移动与拷贝（拷贝也满足）；
//     若把 quarantineConfigFile 改成 copy_file + 覆盖原文件，本用例的标识比对立即变红。
bool test_config_quarantine_move_and_name() {
    const auto dir = makeTempDir("quarantine_move_name");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    const std::string bad = "{\"camera\": { \"fps\": 30 ";  // 截断 JSON；内容独特，便于逐字节比对
    if (!writeAllText(cfgPath, bad)) return false;

    FileId before{};                                // 隔离前原文件的身份
    if (!fileIdOf(cfgPath, before)) return false;   // 构造不出场景则响亮失败，绝不静默通过

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);

    const auto corrupts = listCorruptConfigs(dir);
    if (corrupts.size() != 1) return false;         // 隔离成功：恰好一个 corrupt 产物

    // (1) 命名格式：config.json.corrupt.<十进制毫秒>
    const std::string name = corrupts[0].filename().string();
    const std::string prefix = "config.json.corrupt.";
    if (name.rfind(prefix, 0) != 0) return false;
    const std::string suffix = name.substr(prefix.size());
    if (suffix.size() < 12) return false;           // 位数不足 ⇒ 很可能是秒级时间戳
    for (const char c : suffix) {
        if (c < '0' || c > '9') return false;       // 非纯十进制（秒/其它后缀）⇒ 红
    }

    // 内容逐字节保全（移动与拷贝都满足，仅证明证据完整，不作判别）。
    std::string qtext;
    if (!readAllText(corrupts[0], qtext) || qtext != bad) return false;

    // (2) 移动判据：隔离产物与原文件是**同一个文件**（唯一标识不变）。
    FileId after{};
    if (!fileIdOf(corrupts[0], after)) return false;
    return sameFileId(before, after);
}

// FACE-CONFIG-006（时间戳冲突重试）：候选名全部被占满 ⇒ 隔离失败并**保留原文件**。
//
// 构造（自适应 + 封顶，替代早期「固定预建 8192 个」的做法）：
//   quarantineConfigFile 以「调用时刻的毫秒 ms」为基准，尝试 [ms, ms+99] 共 100 个连号候选名。
//   我们先在 [t0, t0+N-1] 预建占位文件（t0 = 预建前测得的毫秒）。因 ms ≥ t0 + elapsed（elapsed = 预建
//   耗时），窗口右端 ms+99 ≤ t0 + elapsed + 99；只要 N ≥ elapsed + 200，就有 t0+N-1 ≥ t0+elapsed+199
//   ≥ ms+99 ⇒ 候选窗被完全覆盖 ⇒ 隔离必然失败。判据**自适应**：循环持续预建直到 N ≥ elapsed + 200
//   （每 64 个文件重测一次 elapsed），不依赖任何「预建耗时 < 固定窗口」的固定假设。
//   （订正：早前 8192 个固定占位 + 「余量数百倍」的说法不实——实际余量仅约 82×（8192/99），且加宽固定
//    窗口会同时抬高预建成本、比值不变，慢盘/杀软下仍会偶发红。故改为自适应判据。）
//   封顶：若磁盘极慢 / 杀软逐文件扫描（每文件 ≈1ms ⇒ elapsed ≈ N，判据永不满足），到 N > 200000 或
//   elapsed > 60s 即停止并**跳过**（打一行 stderr 说明），而非判失败——这是「构造不出场景」而不是
//   「被测行为错误」，静默通过或偶发红都比显式跳过更糟。
//
// 判别力（订正早前的不实描述）：
//   · 若**去掉** quarantineConfigFile 的 `exists(dst) → continue` 预探（本平台 rename 会**覆盖**已存在
//     目标），attempt=0 会覆盖某个占位 ⇒ 隔离「成功」⇒ initQuarantineFileName() 非空 ⇒ 用例变红。
//   · 反之，**仅**把取名恒定为 attempt=0 而**保留**预探时，`exists(dst)` 恒真 ⇒ 仍穷尽 100 次后失败、
//     用例**仍绿**。故本用例判的是「预探 + 连号重试」的组合，早前「恒用 attempt=0 会让用例变红」不成立。
//   · 同时要求原文件逐字节未被覆盖（隔离失败 ⇒ 不落盘默认值；「不被就地覆盖」仅限本次装载，见源码注释）。
bool test_config_quarantine_timestamp_collision_preserves_original() {
    const auto dir = makeTempDir("quarantine_collision");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    const std::string bad = "{\"camera\": { \"fps\": 30 ";
    if (!writeAllText(cfgPath, bad)) return false;

    const auto nowMs = [] {
        return static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch())
                .count());
    };
    const std::uint64_t t0 = nowMs();
    std::uint64_t created = 0;
    std::uint64_t elapsed = 0;
    bool capped = false;
    for (;;) {
        if (created > 200000 || elapsed > 60000) { capped = true; break; }
        if (created >= elapsed + 200) break;  // 已覆盖候选窗且留 200ms 余量
        if (!writeAllText(dir / ("config.json.corrupt." + std::to_string(t0 + created)), "")) return false;
        ++created;
        if ((created & 63) == 0) elapsed = nowMs() - t0;  // 周期性重测，避免每文件一次 syscall
    }
    if (capped) {
        std::cerr << "[skip] test_config_quarantine_timestamp_collision_preserves_original: 场景未能构造"
                     "（占位未达覆盖窗内 200ms 余量：N=" << created << ", elapsed=" << elapsed << "ms），本用例跳过"
                  << std::endl;
        return true;  // 构造不出场景 ⇒ 跳过，不判失败（见上方封顶说明）
    }

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);

    // 覆盖性复核（防偶发红）：隔离调用时刻 ms ≤ tAfter（本行测得）。若 tAfter+99 ≤ t0+N-1 仍成立，则
    // 候选窗 [ms, ms+99] 必被 [t0, t0+N-1] 完整覆盖（因 ms ≤ tAfter ⇒ ms+99 ≤ tAfter+99 ≤ t0+N-1）⇒
    // 隔离**必然**失败。若此条不成立（占位期间/初始化出现 >100ms 级停顿），场景未能构造 ⇒ 跳过而非判失败。
    const std::uint64_t tAfter = nowMs();
    if (tAfter + 100 > t0 + created) {
        std::cerr << "[skip] test_config_quarantine_timestamp_collision_preserves_original: 场景未能构造"
                     "（预建跨度未覆盖调用时刻候选窗：t0+created=" << (t0 + created) << ", tAfter=" << tAfter
                  << "），本用例跳过" << std::endl;
        return true;
    }

    // 隔离必然失败：无隔离文件名、告警含失败原因、原文件未被覆盖。
    if (!store.configRejectedOnLoad()) return false;
    if (!store.initQuarantineFileName().empty()) return false;  // 覆盖了占位 ⇒ 红
    if (warn.find("隔离失败") == std::string::npos) return false;
    std::string after;
    if (!readAllText(cfgPath, after)) return false;
    if (after != bad) return false;  // ★ 原文件逐字节未被动过
    return true;
}

// FACE-CONFIG-006 补充：隔离**重试成功**路径（上方 collision 用例只压「穷尽失败」路径）。
//
// 构造：占位候选窗的**前若干个**名字 [t0, t0+K]（t0 = 占位前测得的毫秒），使 attempt=0..K 落空、
//   下一个空位（= t0+K+1）命中 ⇒ 隔离成功，产物名应恰为 t0+K+1（即 ms + attempt，attempt = t0+K+1−ms ≥ 1）。
// 判据为何成立：quarantine 的 ms 取自其调用时刻（≥ t0）；若「占位 → pollReloadOnce」全程在 K 毫秒内
//   完成（tAfter ≤ t0+K），则 ms ≤ tAfter ≤ t0+K ⇒ 候选 [ms, ms+99] 中被占位的恰为 [ms, t0+K]，
//   首个空位 = t0+K+1 ⇒ 产物后缀必为 t0+K+1 且 attempt ≥ 1（attempt=0 的产物名会落在被占位区间内）。
// 约束：若超出 K 毫秒（慢盘 / 杀软），场景未能构造 ⇒ 打一行 stderr 说明并**跳过**（不偶发失败）。
bool test_config_quarantine_retry_succeeds_after_collisions() {
    const auto dir = makeTempDir("quarantine_retry_success");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    // 先 initialize 落地默认配置（同时生成密钥），使后面 pollReloadOnce 只做轻量的 reload，
    // 不把 DPAPI 初始化耗时计入 K 窗口。
    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);
    if (std::filesystem::exists(dir / "config.json.bak")) return false;  // 前置条件：无 .bak（fresh 目录）

    // 外部把 config.json 写成坏内容并拨快 mtime。
    const std::string bad = "{\"camera\": { \"fps\": 30 ";
    if (!writeAllText(cfgPath, bad)) return false;
    if (!bumpMtimePlus2s(cfgPath)) return false;

    const auto nowMs = [] {
        return static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch())
                .count());
    };
    const std::uint64_t K = 50;
    const std::uint64_t t0 = nowMs();
    for (std::uint64_t i = 0; i <= K; ++i) {
        if (!writeAllText(dir / ("config.json.corrupt." + std::to_string(t0 + i)), "")) return false;
    }

    bool applied = true;
    std::string err;
    store.pollReloadOnce(applied, err);
    const std::uint64_t tAfter = nowMs();
    if (tAfter > t0 + K) {
        std::cerr << "[skip] test_config_quarantine_retry_succeeds_after_collisions: 场景未能构造"
                     "（占位 + poll 超出 K=" << K << "ms 窗口），本用例跳过" << std::endl;
        return true;
    }

    if (applied) return false;  // 被拒 ⇒ 不应用
    // 隔离成功：产物名 = t0+K+1（首个未占位候选 = ms + attempt，attempt ≥ 1）。
    const std::uint64_t expect = t0 + K + 1;
    const auto corrupts = listCorruptConfigs(dir);
    if (corrupts.size() != (K + 2)) return false;  // K+1 个占位 + 1 个隔离产物
    for (const auto& p : corrupts) {
        if (p.filename().string() == "config.json.corrupt." + std::to_string(expect)) {
            std::string txt;
            if (!readAllText(p, txt) || txt != bad) return false;  // 逐字节保全
            return true;
        }
    }
    return false;  // 未命中预期名 ⇒ 重试/取名逻辑偏离
}

// FACE-CONFIG-001 / FACE-CONFIG-010 补充：热重载被拒且**无可用 .bak** ⇒ 用内存中当前生效的配置写回。
// （FACE-CONFIG-010 之前：无 .bak 即不写盘，config.json 消失、磁盘与内存脱节；现在即便无 .bak 也把内存
//   配置写回，磁盘与内存保持一致。）
bool test_config_reload_rejected_no_bak_rewrites_from_memory() {
    const auto dir = makeTempDir("reload_reject_no_bak");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);
    if (std::filesystem::exists(dir / "config.json.bak")) return false;  // 前置条件防呆：无 .bak
    const std::uint64_t gen0 = store.generation();

    const std::string bad = "{\"camera\": { \"fps\": 30 ";
    if (!writeAllText(cfgPath, bad)) return false;
    if (!bumpMtimePlus2s(cfgPath)) return false;

    bool applied = true;
    std::string err;
    store.pollReloadOnce(applied, err);

    if (applied) return false;
    if (store.generation() != gen0) return false;  // 不应用：代数不变
    // 原文件被隔离（逐字节保全）。
    const auto corrupts = listCorruptConfigs(dir);
    if (corrupts.size() != 1) return false;
    std::string qtext;
    if (!readAllText(corrupts[0], qtext) || qtext != bad) return false;
    // FACE-CONFIG-010：无 .bak 也写回内存配置 ⇒ config.json 存在且是一份合法 settings 文档。
    if (!std::filesystem::exists(cfgPath)) return false;
    std::string back;
    if (!readAllText(cfgPath, back)) return false;
    if (back == bad) return false;  // 不得把坏内容原地留回
    vf_service::JsonValue backDoc;
    std::string berr;
    if (!vf_service::parseJson(back, backDoc, berr) || !backDoc.isObject()) return false;
    std::string schemaErr;
    if (!vf_service::JsonSchemaValidator::validate(
            vf_service::JsonSchemaValidator::buildSettingsDocSchema(), backDoc, &schemaErr)) {
        return false;  // 写回的必须是可再次装载的合法配置（而非 _error stub / 坏内容）
    }
    // 无回滚临时文件残留。
    if (std::filesystem::exists(dir / "config.json.rollback.tmp")) return false;
    return true;
}

// FACE-CONFIG-010（**核心判别**）：热重载被拒时写回 config.json 的必须是**内存中当前生效的配置**，
// 而非可能更旧的 .bak（.bak 是「上一次写入前」的副本，会静默回退用户最近一次成功 PUT）。
// 构造：initialize 落地默认（width=640）→ PUT width=800（此后 .bak = width 640 的旧配置）→ 外部把
//   config.json 改成坏内容 → pollReloadOnce 被拒。修复前写回 .bak ⇒ 磁盘 width=640；修复后写回内存
//   ⇒ 磁盘 width=800。本用例对磁盘内容直接断言，红在「回滚源用 .bak」这一改法上。
bool test_config_reload_rejected_rewrites_memory_not_stale_bak() {
    const auto dir = makeTempDir("reload_reject_memory_not_bak");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);
    if (!store.updateFromJsonBody("{\"camera\":{\"width\":800}}").ok) return false;
    if (store.current().camera.width != 800) return false;
    if (!std::filesystem::exists(dir / "config.json.bak")) return false;  // 前置条件：.bak 存在才有判别力
    const std::uint64_t gen0 = store.generation();

    // 坏内容（JSON 可解析但被 schema 拒：minFaceSizePx 期望 number）。
    std::string base;
    if (!readAllText(cfgPath, base)) return false;
    vf_service::JsonValue doc;
    std::string perr;
    if (!vf_service::parseJson(base, doc, perr) || !doc.isObject()) return false;
    vf_service::JsonValue* rec = doc.find("recognition");
    if (!rec || !rec->isObject()) return false;
    rec->o["minFaceSizePx"] = vf_service::JsonValue::makeString("80");
    if (!writeAllText(cfgPath, vf_service::toJsonString(doc, true))) return false;
    if (!bumpMtimePlus2s(cfgPath)) return false;

    bool applied = true;
    std::string err;
    store.pollReloadOnce(applied, err);
    if (applied) return false;
    if (store.generation() != gen0) return false;
    if (store.current().camera.width != 800) return false;  // 不应用：内存仍为 PUT 后的 800

    // ★ 写回的 config.json 必须是内存配置（width=800），而非 .bak（width=640）。
    std::string back;
    if (!readAllText(cfgPath, back)) return false;
    vf_service::JsonValue backDoc;
    std::string berr;
    if (!vf_service::parseJson(back, backDoc, berr) || !backDoc.isObject()) return false;
    const vf_service::JsonValue* cam = backDoc.find("camera");
    if (!cam || !cam->isObject()) return false;
    const vf_service::JsonValue* wv = cam->find("width");
    if (!wv || !wv->isNumber()) return false;
    return wv->n == 800;  // 修复前 = 640（旧 .bak）⇒ 红
}


// FACE-CONFIG-001 补充（**核心**）：热重载被拒 ⇒ 隔离 + 保全证据 + **不应用**。
//
// 判别力：这是本轮「回退改动前语义」的行为钉。构造使 .bak 合法但比内存配置**更旧**：
//   initialize 落地默认配置（width=640）→ PUT 改 width=800（此后 .bak = width=640 的旧配置）
//   → 外部把 config.json 改成**坏内容**。修复前（rolledBack 跳过守卫）：隔离后采纳 .bak ⇒
//   cfg_.camera.width 变回 640 且 generation+1（经 win_local_service_main 触发管线 FullRestart）
//   ——即一次无关的外部坏写静默撤销用户最近一次 PUT。修复后：隔离坏文件、把**内存中当前生效的配置**
//   （width=800）写回 config.json（FACE-CONFIG-010：不再用可能更旧的 .bak），但内存仍为 width=800、
//   generation 不变、outApplied=false。本用例对每一环分别断言。
bool test_config_reload_rejected_quarantines_and_not_applied() {
    const auto dir = makeTempDir("reload_reject_not_applied");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    // 1) 落地默认配置，再 PUT 把 width 改成非默认 800（同时把旧配置备份进 .bak）。
    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);
    if (!store.updateFromJsonBody("{\"camera\":{\"width\":800}}").ok) return false;
    if (store.current().camera.width != 800) return false;
    if (!std::filesystem::exists(dir / "config.json.bak")) return false;  // 前置条件：.bak 存在才有判别力
    const std::uint64_t gen0 = store.generation();

    // 2) 外部把 config.json 改成坏内容（JSON 可解析但被 schema 拒：minFaceSizePx 期望 number）。
    std::string base;
    if (!readAllText(cfgPath, base)) return false;
    vf_service::JsonValue doc;
    std::string perr;
    if (!vf_service::parseJson(base, doc, perr) || !doc.isObject()) return false;
    vf_service::JsonValue* rec = doc.find("recognition");
    if (!rec || !rec->isObject()) return false;
    rec->o["minFaceSizePx"] = vf_service::JsonValue::makeString("80");
    const std::string bad = vf_service::toJsonString(doc, true);
    if (!writeAllText(cfgPath, bad)) return false;
    if (!bumpMtimePlus2s(cfgPath)) return false;

    // 3) 热重载：必须被拒（不应用）。
    bool applied = true;
    std::string err;
    store.pollReloadOnce(applied, err);

    // (a) 目录出现恰好一个隔离产物。
    const auto corrupts = listCorruptConfigs(dir);
    if (corrupts.size() != 1) return false;
    // (b) 隔离文件与坏内容逐字节相同（保全证据，而非删除重建）。
    std::string qtext;
    if (!readAllText(corrupts[0], qtext)) return false;
    if (qtext != bad) return false;
    // (c) 未应用且代数未变（「不撤销最近一次 PUT / 不触发管线重启」的判据）。
    if (applied) return false;
    if (store.generation() != gen0) return false;
    // (d) 内存配置仍是原来那份（width=800；修复前会被 .bak 回滚成 640）。
    if (store.current().camera.width != 800) return false;
    return true;
}

// ②（对抗审查收口）：**密钥不可用**时热重载被拒 ⇒ 内存与 .bak **两臂皆不可用** ⇒ 不写盘。
// 判据：.bak 臂先经 parseAndValidateSettingsDoc，而该函数**成功路径必经** ensureOrLoadKey；密钥不可用
//   时 .bak 会被同判「也无效」⇒ 落到「.bak 也无效」臂（本用例的断言即要求 outErr 含该文案）。故「密钥不可用」**不会**回退 .bak、也不会把内存
//   stub 写回——而是两者都不写。修复前的注释/文档把「密钥不可用」当作回退 .bak 的场景，属失实（本用例
//   给出可判别证据：outErr 必须含「.bak 也无效」，且不得发生写回）。
bool test_config_reload_rejected_key_unavailable_bak_unusable() {
    const auto dir = makeTempDir("reload_key_bad_bak_unusable");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    // 1) 先落盘一份合法配置（含密钥），并把 config.json 复制为 .bak（schema-valid 且以当前密钥加密）。
    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);
    if (!std::filesystem::exists(cfgPath)) return false;
    {
        std::string t;
        if (!readAllText(cfgPath, t)) return false;
        if (!writeAllText(dir / "config.json.bak", t)) return false;
    }
    const std::uint64_t gen0 = store.generation();

    // 2) 破坏密钥：此后 buildSettingsJson 与 parseAndValidateSettingsDoc 都取不到可用密钥。
    if (!writeAllText(dir / "config.key.dpapi", "!!!not-base64!!!")) return false;

    // 3) 外部把 config.json 改成坏内容（截断 JSON）。
    const std::string bad = "{\"camera\": { \"fps\": 30 ";
    if (!writeAllText(cfgPath, bad)) return false;
    if (!bumpMtimePlus2s(cfgPath)) return false;

    bool applied = true;
    std::string err;
    store.pollReloadOnce(applied, err);

    if (applied) return false;
    if (store.generation() != gen0) return false;             // 不应用：代数不变
    // ★ 判别断言：.bak 因同一把密钥不可用而被判无效（而非「回退 .bak 成功」）。
    if (err.find(".bak 也无效") == std::string::npos) return false;
    // 两臂皆不可用 ⇒ 不写盘：config.json 已被隔离 ⇒ 不存在。
    if (std::filesystem::exists(cfgPath)) return false;
    const auto corrupts = listCorruptConfigs(dir);
    if (corrupts.size() != 1) return false;
    std::string qtext;
    if (!readAllText(corrupts[0], qtext) || qtext != bad) return false;
    if (std::filesystem::exists(dir / "config.json.rollback.tmp")) return false;  // 无临时残留
    return true;
}

// ③（对抗审查收口）：密钥不可用 + 无 .bak ⇒ 不写盘；config.json 已隔离 ⇒ **不存在** ⇒ 下次启动进入
//   「不存在」分支 ⇒ 不判 rejected、以默认值运行（密钥也坏 ⇒ degraded 可见）⇒ **用户原配置永不自动恢复**，
//   需人工把 config.json.corrupt.* 改名回 config.json。本用例把「不写盘 → 下次启动不 rejected」这一后果
//   端到端钉住（判别力：若回滚改成「无 .bak 也写默认/写内存」，config.json 会存在且本用例的 not-exist 断言红）。
bool test_config_reload_rejected_key_unavailable_no_bak_no_selfheal() {
    const auto dir = makeTempDir("reload_key_bad_no_bak");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);
    if (std::filesystem::exists(dir / "config.json.bak")) return false;  // 前置：确无 .bak
    const std::uint64_t gen0 = store.generation();

    if (!writeAllText(dir / "config.key.dpapi", "!!!not-base64!!!")) return false;
    const std::string bad = "{\"camera\": { \"fps\": 30 ";
    if (!writeAllText(cfgPath, bad)) return false;
    if (!bumpMtimePlus2s(cfgPath)) return false;

    bool applied = true;
    std::string err;
    store.pollReloadOnce(applied, err);

    if (applied) return false;
    if (store.generation() != gen0) return false;
    // ★ 走「无可用 .bak」臂，并如实报告「原配置未自动恢复」。
    if (err.find("无可用 .bak") == std::string::npos) return false;
    if (err.find("未自动恢复") == std::string::npos) return false;
    // 不写盘 ⇒ config.json 不存在（坏文件仅在隔离产物里）。
    if (std::filesystem::exists(cfgPath)) return false;
    if (listCorruptConfigs(dir).size() != 1) return false;

    // ③ 端到端后果：下次启动走「不存在」分支 ⇒ 不判 rejected（降级为默认值；密钥坏 ⇒ 有告警可见）。
    vf_service::WinJsonConfigStore store2;
    std::string warn2;
    store2.initialize(warn2);
    if (store2.configRejectedOnLoad()) return false;   // 非 rejected：config.json 本就不存在
    if (store2.initWarning().empty()) return false;    // 密钥仍坏 ⇒ degraded 必须在诊断上可见
    return true;
}

// ④（对抗审查收口）：initialize 成功分支里的级联路径迁移写盘失败**不再被吞** ⇒ 并入 warnOut/initWarning_
//   ⇒ health 体现为 degraded。此前 (void) 吞掉且成功分支无条件清空 initWarning_ ⇒ 迁移未持久化却报 ok。
// 构造（确定性）：迁移写盘走 writeAtomicallyWithBackup，其临时名为固定 `config.json.tmp`；用**目录**占住
//   该名 ⇒ writeFileAll 必失败 ⇒ 迁移写盘必失败（且不影响读取既有 config.json）。
bool test_config_cascade_migration_write_failure_degrades() {
    const auto dir = makeTempDir("cascade_migration_write_fail");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    // 1) 落盘默认配置，再把 cascadePath 经 PUT 指到旧的 tests/data 路径（resolvePathFromExeDir 转绝对路径）。
    vf_service::WinJsonConfigStore seed;
    std::string w;
    seed.initialize(w);
    if (!seed.updateFromJsonBody("{\"recognition\":{\"cascadePath\":\"tests/data/lbpcascade_frontalface.xml\"}}").ok) {
        return false;
    }
    // 读回确认「旧 cascade 路径」且该文件不存在（否则迁移分支不会触发 ⇒ 本用例构造失败，响亮返回）。
    std::filesystem::path oldCascadePath;
    {
        std::string txt;
        if (!readAllText(cfgPath, txt)) return false;
        vf_service::JsonValue doc;
        std::string perr;
        if (!vf_service::parseJson(txt, doc, perr) || !doc.isObject()) return false;
        const vf_service::JsonValue* rec = doc.find("recognition");
        if (!rec || !rec->isObject()) return false;
        const vf_service::JsonValue* cp = rec->find("cascadePath");
        if (!cp || !cp->isString()) return false;
        oldCascadePath = cp->s;
    }
    if (oldCascadePath.empty()) return false;
    if (std::filesystem::exists(oldCascadePath)) return false;  // 场景前提：旧文件确实不存在

    // 2) 用目录占住写盘临时名 config.json.tmp ⇒ 迁移写盘必失败。
    // ⚠️ **隐式耦合（钉住，勿无意打破）**：本构造依赖「initialize **不清理** config.json.tmp 这个名字」——
    //    若将来把 FACE-CONFIG-014 的启动清扫「对称化」地扩到 config.json.tmp（与本轮的 rollback.tmp 并列），
    //    该目录占位会在 initialize 开始时被删掉 ⇒ 迁移写盘**反而成功** ⇒ 本用例前提被**静默**打破（断言失真
    //    且不报错）。本批刻意**只清 rollback.tmp**：它由 reloadFromDisk 回滚的**固定名**产生、可被进程崩溃残留；
    //    而 config.json.tmp 由 writeAtomicallyWithBackup 每次写盘即时产生并即时消费，**不清它正是本用例的构造基础**。
    //    （判别补强见 test_config_initialize_cleans_stale_rollback_tmp 中「config.json.tmp 必须仍在」的断言。）
    {
        std::error_code ec;
        std::filesystem::create_directory(dir / "config.json.tmp", ec);
        if (ec) return false;
    }

    // 3) 重新 initialize（读既有 config.json）⇒ 命中迁移分支、写盘失败 ⇒ 必须降级可见。
    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);

    if (warn.find("写入 config.json 失败") == std::string::npos) return false;  // 区分「写盘失败」与「闸门触发」，失败不再被吞
    if (store.initWarning().empty()) return false;                             // health 可见（degraded）
    if (store.configRejectedOnLoad()) return false;                            // 成功分支：不是 rejected
    // 内存已改指新路径（迁移在内存生效），只是未落盘。
    if (store.current().recognition.cascadePath.string().find("assets") == std::string::npos) return false;
    return true;
}

// FACE-CONFIG-002：默认配置**序列化产物未通过 schema**（密钥不可用）时拒绝落盘 stub。
//
// 构造（确定性，不依赖墙钟/竞态）：预写 config.key.dpapi 为存在但 base64 非法的内容 ⇒
//   ensureOrLoadKey 的 base64Decode 失败（即便侥幸解码成功，dpapiUnprotect 也对垃圾字节失败）⇒
//   密钥不可用 ⇒ buildSettingsJson(..., encryptSensitive=true) 返回 {"schemaVersion":1,"_error":...} stub
//   ⇒ serializedDocIsWritable 拒之 ⇒ 不落盘。同时**不放** config.json。
bool test_config_missing_key_rejects_default_write() {
    const auto dir = makeTempDir("gate_key_unavailable");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    // 存在但 base64 非法的密钥文件；不写 config.json。
    if (!writeAllText(dir / "config.key.dpapi", "!!!not-base64!!!")) return false;

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);

    // (a) 拒绝把 stub 落盘 ⇒ config.json 不存在。
    if (std::filesystem::exists(cfgPath)) return false;
    // (b) 失败要有可见性：warn 含拒写原因。
    if (warn.find("序列化未通过 schema") == std::string::npos) return false;
    // (c) 本轮并无「既有配置被拒」（config.json 本就不存在）。
    if (store.configRejectedOnLoad()) return false;
    return true;
}


// ─────────────────────────────────────────────────────────────────────────────
// ★ 2026-09-29 新增（项 2）：「热重载隔离竞态」的**确定性判别用例**（S4：该修复此前零判别锚 ——
//   改回锁外/去掉复核 ⇒ 全绿，因纯黑盒无法确定性观测交错）。
//
// 被钉的修复：把「复核 mtime 未变 + quarantineConfigFile」放进**同一个 mu_ 临界区**，使「读坏文件 →
//   并发 PUT 写盘合法 B 并提交 cfg_=B → watch 线程据此复核」的交错下**不再隔离刚写好的合法 B**。
// 判别构造（借**测试接缝** setReloadTestHookForTesting 制造交错）：接缝位于「解析被拒之后、重新取锁
//   复核 mtime 之前」，此刻**未持 mu_** ⇒ 钩子内可同步调 updateFromJsonBody（合法 PUT）。
//   · 修复后：复核 mtime 发现 PUT 已改文件 ⇒ **放弃隔离**、outErr 如实说明、无 corrupt 产物、磁盘=PUT 的配置。
//   · 变异①（**去掉 mtime 复核**）：隔离会把 PUT 写的合法 B 改名成 config.json.corrupt.* ⇒ 本例
//     (b)「无 corrupt 产物」与 (c)「outErr 不谎称隔离」两条变红。
//   · 变异②（**把复核/隔离移回锁外**，但**保留复核**）：**本例仍绿、不能判别** —— 本接缝是**同线程同步**的
//     （钩子在锁外同步调一次 PUT，PUT 在钩子返回前**已完成**）⇒ 无论复核在锁内还是锁外，单线程都读到新
//     mtime、都放弃隔离 ⇒ 无 corrupt、err 亦不谎称隔离。实测已确认：仅删掉复核段外的 `lock_guard<mu_>`
//     时本例仍 TEST_PASS。⇒ **本用例只判别「有没有复核」，不判别「复核/隔离的锁归属」**；后者由
//     test_config_reload_isolation_holds_mu_across_recheck_and_rename（异步接缝）判别。
bool test_config_reload_isolation_skips_when_put_races() {
    const auto dir = makeTempDir("reload_isolation_race");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);

    // 接缝：在「解析被拒之后、重新取锁复核之前」同步触发**一次**合法 PUT（改一个可判别字段）。
    //   ⚠️ 只触发一次（atomic 去重）：修复后的重试/复核路径可能多次经过此处，反复改文件会掩盖结果。
    std::atomic<bool> fired{false};
    store.setReloadTestHookForTesting([&store, &fired]() {
        if (fired.exchange(true)) return;
        (void)store.updateFromJsonBody("{\"camera\":{\"width\":777}}");  // 此刻未持 mu_ ⇒ 不自锁
    });

    // 外部把 config.json 改成**坏内容**（JSON 可解析、schema 拒绝：minFaceSizePx 期望 number）并拨快 mtime。
    std::string base;
    if (!readAllText(cfgPath, base)) return false;
    vf_service::JsonValue doc;
    std::string perr;
    if (!vf_service::parseJson(base, doc, perr) || !doc.isObject()) return false;
    vf_service::JsonValue* rec = doc.find("recognition");
    if (!rec || !rec->isObject()) return false;
    rec->o["minFaceSizePx"] = vf_service::JsonValue::makeString("80");
    const std::string bad = vf_service::toJsonString(doc, true);
    if (!writeAllText(cfgPath, bad)) return false;
    // 使 wt（复核读到的坏文件 mtime）明显**晚于** PUT 的写入时刻，避开文件系统时间戳粒度盲区。
    if (!bumpMtimePlus2s(cfgPath)) return false;

    bool applied = true;
    std::string err;
    store.pollReloadOnce(applied, err);
    store.setReloadTestHookForTesting(nullptr);  // 幂等收尾，避免污染后续用例

    if (applied) return false;  // 坏内容不得被应用
    // (a) 磁盘上的配置必须是 PUT 写入的那份（camera.width == 777）。
    std::string back;
    if (!readAllText(cfgPath, back)) return false;
    vf_service::JsonValue backDoc;
    std::string berr;
    if (!vf_service::parseJson(back, backDoc, berr) || !backDoc.isObject()) return false;
    const vf_service::JsonValue* cam = backDoc.find("camera");
    if (!cam || !cam->isObject()) return false;
    const vf_service::JsonValue* wv = cam->find("width");
    if (!wv || !wv->isNumber() || wv->n != 777) {
        std::cerr << "[reload_isolation_race] 磁盘 camera.width 非 PUT 写入的 777"
                     "（隔离复核对并发 PUT 的处置偏离）" << std::endl;
        return false;
    }
    // (b) **没有**生成隔离产物（目录清单里不得出现 config.json.corrupt.*）。
    const auto corrupts = listCorruptConfigs(dir);
    if (!corrupts.empty()) {
        std::cerr << "[reload_isolation_race] 生成了 " << corrupts.size()
                  << " 个隔离产物（把刚 PUT 成功的合法配置当成坏文件改名了）" << std::endl;
        return false;
    }
    // (c) outErr **不谎称**隔离了坏配置。
    if (err.find("已隔离") != std::string::npos) {
        std::cerr << "[reload_isolation_race] outErr 谎称隔离: " << err << std::endl;
        return false;
    }
    return true;
}


// ─────────────────────────────────────────────────────────────────────────────
// ★ 2026-09-29 新增（项 1）：给「复核 mtime 未变」与 `quarantineConfigFile` **同处一个 mu_ 临界区**这一
//   性质建立**判别锚**。
//
// 缺口（本批自陈）：既有 test_config_reload_isolation_skips_when_put_races 的接缝是同线程**同步**的——
//   钩子在**锁外**同步调一次 PUT，PUT 在钩子返回前就**已完成** ⇒ 无论复核在锁内还是锁外，单线程都读到新
//   mtime ⇒ 用例都绿。故那条用例只能判别「**有没有**复核」，**不能**判别「复核与 rename 是否同处一个临界区」。
//
// 本用例的构造：接缝 setReloadIsolationTestHookForTesting 位于「**复核 mtime 未变之后、rename 之前**」⇒
//   **此刻已持 mu_**。钩子只做**不加锁**的动作：唤起一个后台线程 P 去**尝试** PUT（camera.width=777），再
//   **有界等待** P 完成（原子标志 putDone；steady_clock 截止点 + 1ms 轮询）。关键判别：
//     · 正确实现（复核与 rename 同在 mu_ 内）：钩子持 mu_ ⇒ P 的 PUT 被 mu_ 挡在临界区外 ⇒ 持锁窗口内
//       putDone **恒假** ⇒ 断言 (a) 绿；复核通过后 rename 掉的是**原坏文件**（逐字节保全）⇒ 断言 (c) 绿。
//     · 变异（hook 点被移到 mu_ 之外）：P 立刻跑完 PUT（putDone 变真）⇒ 断言 (a) 红。
//   ★ 前置锚（本轮新增，**防判据空转**）：后台线程**在调用 PUT 之前**先置 putAttempting；钩子先**限时等待**
//      该标志为真，**观察不到即落 sceneBuilt=false**；主线程据 sceneBuilt **响亮 return false**
//      （文案「场景未能构造：后台线程未在限时内开始尝试 PUT」），**绝不允许静默通过**。否则若后台线程根本
//      没被调度起来，「putDone 仍为假」会**平凡成立** ⇒ 高负载下坏实现可能误绿。
//   ⚠️ 钩子在**持 mu_** 时被调用 ⇒ 钩子内**绝不可**调用任何会取 mu_ 的公共 API（mu_ 非递归 ⇒ 自锁死，比
//      断言失败更糟）——故钩子只置位 / 起线程 / 有界轮询原子量，**不碰** store 的任何公共方法。
//   ⚠️ **判别力边界（本轮由变异实测**收窄到恰好等于实测面**，绝不外推）**：断言 (a) 的判据就是
//      「**hook 点**是否持 mu_」。它在本轮实现下**恰好**钉住「hook 点持 mu_」这一条，而**不**钉住
//      「复核整体在 mu_ 内」或「rename 整体在 mu_ 内」——后两者是**更宽**的形态，本轮**实测**为**阴性/绿**：
//        (i) 把**复核**单独移出锁、而 hook 与 rename 仍留在锁内（hook 仍持锁 ⇒ (a) 绿）；
//        (ii) 复核与 rename 分属**两把不同的锁**（hook 落在其中一把内 ⇒ (a) 绿）。
//      ⇒ 本锚**只**能判别「hook 点持 mu_（即复核+rename 与 hook 同锁）」与「三者整体在锁外」两态；
//        **不能**判别复核/rename 各自的锁归属（拆分或单侧移出）。若将来要封死 (i)(ii)，须另设**复核之前**
//        的接缝与判据——勿据本用例误以为已覆盖。
//   ⚠️ watchdog（有界失败，不挂死 ctest）：钩子的等待有上限；对 P 的 join 亦有界——二者任一超时都**响亮
//      return false**，绝不无限等待。
//   ⚠️ 单次运行代价（**本轮实测订正**）：正确实现下 P 被锁挡住、永不完成 ⇒ Phase 2 必等满 kHookWait
//      （500ms）；Phase 1 另用**独立**的较短窗口 kAttemptWait（300ms），不占用 Phase 2 的预算 ⇒ 改用
//      steady_clock 截止点后**名义时长 == 实耗时**，本用例实测（5 次）≈ 0.55–0.57s。（此前按「迭代次数」
//      而非毫秒计时：500 次 sleep 的实际耗时由 Windows 默认定时器粒度与负载决定 —— 本机探针 500×
//      sleep(1ms) 轻载实测 4.0–7.2s，重载下 5 次采样的旧实耗 ≈ 7.8s，约名义值的 15.6×。）
//   📌 总量落点（本批，可复算）：本用例与 test_config_put_decrypt_shares_key_with_commit 的单次耗时已由
//      各 ≈7.8s 降到各 ≈0.55–0.60s ⇒ 两条合计省 ≈14.5s，与整二进制一次运行耗时由 ≈35s 降到约 20s
//      （本机实测 18.0–23.2s）同量级。
bool test_config_reload_isolation_holds_mu_across_recheck_and_rename() {
    const auto dir = makeTempDir("reload_isolation_mu");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);

    std::atomic<bool> putAttempting{false};  // ★ 前置锚：后台线程开始尝试 PUT 前先置位
    std::atomic<bool> putDone{false};
    std::atomic<bool> putWasBlockedInHook{false};
    std::atomic<bool> hookRan{false};
    std::atomic<bool> sceneBuilt{false};  // 钩子在限时内观察到「后台已开始尝试」
    std::thread putThread;

    // 时间基（steady_clock）：钩子窗口与 join 等待都以**真实截止点**判定，名义时长 == 实耗时。
    constexpr auto kAttemptWait = std::chrono::milliseconds(300);  // Phase 1：等「后台已开始尝试」（较短）
    constexpr auto kHookWait = std::chrono::milliseconds(500);     // Phase 2：等「是否被挡」（完整）
    constexpr auto kJoinWait = std::chrono::milliseconds(5000);

    // 钩子：**持 mu_** 时被调用。只起线程 + 有界等待，**不调** store 的公共 API（会自锁死）。
    store.setReloadIsolationTestHookForTesting([&]() {
        if (hookRan.exchange(true)) return;  // 只跑一次（对 joinable thread 二次赋值会 terminate）
        putThread = std::thread([&store, &putAttempting, &putDone]() {
            putAttempting.store(true);  // ★ 先置位，再真正调 PUT
            (void)store.updateFromJsonBody("{\"camera\":{\"width\":777}}");
            putDone.store(true);
        });
        // Phase 1（**较短**窗口）：等后台线程**确实开始尝试**（否则「未完成」会平凡成立）。
        const auto attemptDeadline = std::chrono::steady_clock::now() + kAttemptWait;
        while (!putAttempting.load() && std::chrono::steady_clock::now() < attemptDeadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (!putAttempting.load()) {
            sceneBuilt.store(false);
            return;  // 场景未能构造 ⇒ 交主线程**响亮**失败（绝不静默通过）
        }
        sceneBuilt.store(true);
        // Phase 2（**独立**的完整窗口）：再测量「是否被挡」——从此刻**重新**计时，绝不复用 Phase 1
        //   的截止点。否则 Phase 1 的调度延迟会吃掉本段预算、使观测窗塌缩 ⇒ 坏实现（未持锁）可能
        //   因「窗口内没等到它完成」被判为「被锁挡住」⇒ 假绿。
        const auto observeDeadline = std::chrono::steady_clock::now() + kHookWait;
        while (!putDone.load() && std::chrono::steady_clock::now() < observeDeadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        putWasBlockedInHook.store(!putDone.load());
    });

    // 外部把 config.json 改成坏内容（JSON 可解析、schema 拒绝：minFaceSizePx 期望 number）并拨快 mtime。
    std::string base;
    if (!readAllText(cfgPath, base)) return false;
    vf_service::JsonValue doc;
    std::string perr;
    if (!vf_service::parseJson(base, doc, perr) || !doc.isObject()) return false;
    vf_service::JsonValue* rec = doc.find("recognition");
    if (!rec || !rec->isObject()) return false;
    rec->o["minFaceSizePx"] = vf_service::JsonValue::makeString("80");
    const std::string bad = vf_service::toJsonString(doc, true);
    if (!writeAllText(cfgPath, bad)) return false;
    if (!bumpMtimePlus2s(cfgPath)) return false;

    bool applied = true;
    std::string err;
    store.pollReloadOnce(applied, err);
    store.setReloadIsolationTestHookForTesting(nullptr);  // 幂等收尾，避免污染后续用例

    // 有界等待 P 完成（正确实现下 P 在 reload 释放 mu_ 后才提交）。超时 ⇒ watchdog 有界失败。
    {
        const auto deadline = std::chrono::steady_clock::now() + kJoinWait;
        while (!putDone.load() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    if (putThread.joinable()) putThread.join();
    // ★ 前置锚先于判别断言：场景未构造 ⇒ 响亮失败（而非让「未完成」平凡成立）。
    if (!sceneBuilt.load()) {
        std::cerr << "[reload_isolation_mu] 场景未能构造：后台线程未在限时内开始尝试 PUT"
                     "（判据不成立，本用例失败而非静默通过）" << std::endl;
        return false;
    }
    if (!putDone.load()) {
        std::cerr << "[reload_isolation_mu] watchdog：后台 PUT 未在时限内完成（有界失败，不挂死）" << std::endl;
        return false;
    }

    // 坏内容不得被应用。
    if (applied) return false;
    // (a) ★ 判别锚一：复核+rename 持 mu_ 期间，PUT 必被挡在临界区外（未提交）。
    if (!putWasBlockedInHook.load()) {
        std::cerr << "[reload_isolation_mu] 复核持锁窗口内后台 PUT 已完成 ⇒ 复核/rename 未与 PUT 互斥"
                     "（复核或 rename 在 mu_ 之外）" << std::endl;
        return false;
    }
    // (b) 磁盘最终是 PUT 写入的那份（camera.width == 777）：确认交错确实发生、且最终状态自洽。
    std::string back;
    if (!readAllText(cfgPath, back)) return false;
    vf_service::JsonValue backDoc;
    std::string berr;
    if (!vf_service::parseJson(back, backDoc, berr) || !backDoc.isObject()) return false;
    const vf_service::JsonValue* cam = backDoc.find("camera");
    if (!cam || !cam->isObject()) return false;
    const vf_service::JsonValue* wv = cam->find("width");
    if (!wv || !wv->isNumber() || wv->n != 777) {
        std::cerr << "[reload_isolation_mu] 最终磁盘 camera.width 非 777（PUT 未落盘或未在 reload 后生效）"
                  << std::endl;
        return false;
    }
    // (c) ★ 判别锚二：隔离产物必须逐字节等于**原坏内容**（复核通过后才 rename ⇒ rename 掉的就是那份坏文件；
    //     若复核与 rename 分处不同临界区，rename 掉的会是 PUT 刚写的合法配置 ⇒ 内容不符 ⇒ 红）。
    const auto corrupts = listCorruptConfigs(dir);
    if (corrupts.size() != 1) {
        std::cerr << "[reload_isolation_mu] 隔离产物数 = " << corrupts.size() << "（期望 1）" << std::endl;
        return false;
    }
    std::string qtext;
    if (!readAllText(corrupts[0], qtext)) return false;
    if (qtext != bad) {
        std::cerr << "[reload_isolation_mu] 隔离产物内容 ≠ 原坏内容 ⇒ rename 掉的可能是并发 PUT 刚写的合法配置"
                  << std::endl;
        return false;
    }
    return true;
}
