#include "test_win_json_config_common.h"

using namespace cfgtest;

// ─────────────────────────────────────────────────────────────────────────────
// ★ 2026-09-29 新增（项 3）：rotateKeyAndReencrypt 的「快照在锁外」竞态判别用例（A2 查出、本批修复）。
//
// 缺陷（修复前）：快照在锁外取、序列化也在锁外，只有「写盘 + 提交 cfg_」在 mu_ 内 ⇒ 并发 PUT 成功提交
//   的新配置会被 rotate 的**旧快照**静默覆盖（磁盘与内存一起退回旧值）。
// 修复：锁内记 generation_，写盘前在同一临界区复核未变；变了（期间有 PUT / 热重载提交）则恢复旧密钥、
//   重取快照重试（有界）；耗尽返回 409。
// 判别构造：测试接缝 setRotateTestHookForTesting 在「取快照之后、写盘之前」同步触发
//   一次合法 PUT（此刻未持 mu_；刻意在密钥替换之前，否则 PUT 会因 postUrl 密文与密钥错配而解析失败）。
//   断言 PUT 的配置在**内存与磁盘两侧**都存活。
//   · 修复后：rotate 复核 generation 发现变化 ⇒ 重取快照（含 PUT 的 width=999）⇒ 写盘 999、内存 999。
//   · 变异回旧序（快照在锁外且不复核 generation）：rotate 把旧快照 width=800 写回 ⇒ 磁盘/内存退 800 ⇒ 红。
bool test_config_rotate_does_not_clobber_concurrent_put() {
    const auto dir = makeTempDir("rotate_no_clobber_put");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);
    if (!store.updateFromJsonBody("{\"camera\":{\"width\":800}}").ok) return false;
    if (store.current().camera.width != 800) return false;

    // 接缝：只触发一次合法 PUT（width=999），制造「rotate 取快照 → 并发 PUT → rotate 写盘」交错。
    std::atomic<bool> fired{false};
    store.setRotateTestHookForTesting([&store, &fired]() {
        if (fired.exchange(true)) return;
        (void)store.updateFromJsonBody("{\"camera\":{\"width\":999}}");  // 此刻未持 mu_ ⇒ 不自锁
    });

    const auto res = store.rotateKeyAndReencrypt();
    store.setRotateTestHookForTesting(nullptr);

    if (!res.ok) {
        std::cerr << "[rotate_no_clobber_put] rotate 返回失败: code=" << res.code << " msg=" << res.message
                  << "（修复后应经代次复核重取快照后成功）" << std::endl;
        return false;
    }
    // (a) 内存配置 = PUT 的 width=999（旧序会退回 800）。
    if (store.current().camera.width != 999) {
        std::cerr << "[rotate_no_clobber_put] 内存 camera.width=" << store.current().camera.width
                  << "（期望 999）——rotate 的旧快照覆盖了已提交的 PUT" << std::endl;
        return false;
    }
    // (b) 磁盘配置 = width=999（与内存语义一致）。
    std::string back;
    if (!readAllText(cfgPath, back)) return false;
    vf_service::JsonValue backDoc;
    std::string berr;
    if (!vf_service::parseJson(back, backDoc, berr) || !backDoc.isObject()) return false;
    const vf_service::JsonValue* cam = backDoc.find("camera");
    if (!cam || !cam->isObject()) return false;
    const vf_service::JsonValue* wv = cam->find("width");
    if (!wv || !wv->isNumber() || wv->n != 999) {
        std::cerr << "[rotate_no_clobber_put] 磁盘 camera.width != 999 —— 磁盘被旧快照覆盖或与内存不一致"
                  << std::endl;
        return false;
    }
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
// ★ 2026-09-29 新增（项 A）：**密钥/密文同源不变量** —— rotate 与 PUT 交错后，盘上的 config.json 必须
//   能用盘上的密钥文件成功解密并解析（往返）。
//
// 被钉的不变量（承重，直接钉住而非实现细节）：**并发交错下**盘上的 config.json 恒能用盘上的密钥文件解开
//   （⚠️ **残余**：密钥文件与 config.json 是两个文件、无法原子同写 ⇒「写密钥之后、写 config.json 之前」
//   若**进程崩溃**仍会错配 —— 该崩溃窗口本批不消除，详见 WinJsonConfig.h 类级注释「项 A / 残余」）。
//   判据 = 新建一个**全新** WinJsonConfigStore 去装载盘上的文件——只有私钥能解开密文时才会成功，
//   否则 parseAndValidateSettingsDoc 解密失败 ⇒ 被隔离 + 降级启动（configRejectedOnLoad()==true）
//   ⇒ 断言 (b) 变红。故本用例**不**依赖任何实现细节（不提 generation_、不提锁）。
// 修复前的失效模式：rotate 的「新密钥文件写入」在 mu_ 之外，而 PUT 的加密（buildSettingsJson →
//   ensureOrLoadKey 每次重读密钥文件）也在 mu_ 之外 ⇒ 某 PUT 可在 rotate 写入新密钥**之后**读取密钥
//   并加密 config.json，随后 rotate 的代次复核发现变化 ⇒ 冲突分支 restoreOldKey() 把**旧**密钥写回
//   ⇒ 磁盘密钥=旧、磁盘密文=新 ⇒ 下次启动解密失败、用户设置静默丢失。
// 交错构造（可确定性构造的一种）：rotate 钩子在「取快照后、替换密钥之前」同步触发**一次**合法 PUT
//   （同时改 camera.width 与**敏感字段** poster.postUrl ⇒ 覆盖「重加密密文」路径）。修复后 rotate
//   经代次复核重取快照后成功；磁盘与内存都应留有 PUT 的值，且**新密钥能解开新密文**。
bool test_config_rotate_and_put_keep_disk_key_matched() {
    // 清空会改写配置解析结果的环境覆盖项（与既有用例一致，保证确定性）。
    SetEnvironmentVariableW(L"RK_WCFR_DNN_MODEL", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_DNN_CONFIG", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_POST_URL", nullptr);

    const auto dir = makeTempDir("rotate_put_invariant");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);
    if (!store.updateFromJsonBody("{\"camera\":{\"width\":800}}").ok) return false;

    const std::string putUrl = "https://race.example/api/faces";
    std::atomic<bool> fired{false};
    store.setRotateTestHookForTesting([&store, &fired, &putUrl]() {
        if (fired.exchange(true)) return;
        (void)store.updateFromJsonBody(
            "{\"camera\":{\"width\":997},\"poster\":{\"postUrl\":\"" + putUrl + "\"}}");
    });

    const auto res = store.rotateKeyAndReencrypt();
    store.setRotateTestHookForTesting(nullptr);
    if (!res.ok) {
        std::cerr << "[rotate_put_invariant] rotate 返回失败: code=" << res.code << std::endl;
        return false;
    }

    // (a) 内存：PUT 的值存活（旧快照被代次复核拦下）。
    if (store.current().camera.width != 997) return false;
    if (store.current().poster.postUrl != putUrl) return false;

    // (b) ★ 不变量：全新 store 必须能装载盘上的 config.json（唯一判据 = 私钥能解开密文）。
    {
        vf_service::WinJsonConfigStore reloaded;
        std::string warn2;
        reloaded.initialize(warn2);
        if (reloaded.configRejectedOnLoad()) {
            std::cerr << "[rotate_put_invariant] 新密钥解不开盘上密文（不变量破坏）：" << warn2 << std::endl;
            return false;
        }
        if (!reloaded.initQuarantineFileName().empty()) return false;
        if (reloaded.current().camera.width != 997) return false;
        if (reloaded.current().poster.postUrl != putUrl) return false;
    }
    if (!listCorruptConfigs(dir).empty()) return false;
    return true;
}

// ★ 2026-09-29 新增（项 A）：**409 重试耗尽路径** + 不变量（上一轮明确登记为**零覆盖**）。
//
// 构造：rotate 钩子**每次 attempt 都**触发一次合法 PUT（不设去重 ⇒ 反复改 generation）⇒ rotate 每轮
//   代次复核都发现变化 ⇒ kMaxRotateAttempts 耗尽 ⇒ 返回**可见失败码**（409 / code=conflict）。
// 判别点：
//   (a) 返回码可见（此路径此前无任何运行时判据）；
//   (b) 事后的**不变量仍成立** —— 全新 store 必须能装载盘上的 config.json。修复后冲突分支**不写盘**
//       ⇒ 密钥/密文同源保持；若冲突分支改成「写新密钥（而不写 config.json）」或去掉「冲突不写盘」的
//       纪律 ⇒ 磁盘密钥=新、密文=旧 ⇒ 全新 store 解密失败 ⇒ (b) 红。
bool test_config_rotate_conflict_exhaustion_keeps_invariant() {
    SetEnvironmentVariableW(L"RK_WCFR_DNN_MODEL", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_DNN_CONFIG", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_POST_URL", nullptr);

    const auto dir = makeTempDir("rotate_conflict_exhaust");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);
    if (!store.updateFromJsonBody("{\"camera\":{\"width\":800}}").ok) return false;

    // 每次 attempt 都触发一次 PUT（**无**去重）：rotate 每轮都会看到 generation 变化 ⇒ 有界重试耗尽。
    std::atomic<int> putCount{0};
    store.setRotateTestHookForTesting([&store, &putCount]() {
        const int n = putCount.fetch_add(1) + 1;
        (void)store.updateFromJsonBody("{\"camera\":{\"width\":" + std::to_string(800 + n) + "}}");
    });

    const auto res = store.rotateKeyAndReencrypt();
    store.setRotateTestHookForTesting(nullptr);

    // (a) 可见失败码：耗尽 ⇒ 409 / conflict（而非静默成功或旧快照覆盖）。
    if (res.ok) {
        std::cerr << "[rotate_conflict_exhaust] 期望失败但 rotate 返回成功" << std::endl;
        return false;
    }
    if (res.httpStatus != 409) {
        std::cerr << "[rotate_conflict_exhaust] 期望 409 但得到 " << res.httpStatus << std::endl;
        return false;
    }
    if (res.code != "conflict") return false;

    // (b) ★ 不变量：全新 store 必须能装载盘上的 config.json（密钥与密文同源）。
    {
        vf_service::WinJsonConfigStore reloaded;
        std::string warn2;
        reloaded.initialize(warn2);
        if (reloaded.configRejectedOnLoad()) {
            std::cerr << "[rotate_conflict_exhaust] 耗尽后盘上密文无法用盘上密钥解开：" << warn2 << std::endl;
            return false;
        }
        if (!reloaded.initQuarantineFileName().empty()) return false;
        if (!listCorruptConfigs(dir).empty()) return false;
    }
    return true;
}

// ★ 2026-09-29 新增（项 A）：普通 rotate（无并发）后敏感字段往返 —— 新密钥必须能解开 rotate 写下的密文。
// 直接钉「rotate 结束后磁盘密钥/密文同源」：PUT 一个真实 postUrl → rotate（换新密钥、重加密落盘）→
// 全新 store 装载 → postUrl 必须仍是真实值（若密钥与密文错配，装载会解密失败 ⇒ 走隔离+默认值 ⇒ 红）。
bool test_config_rotate_preserves_sensitive_field_roundtrip() {
    SetEnvironmentVariableW(L"RK_WCFR_DNN_MODEL", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_DNN_CONFIG", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_POST_URL", nullptr);

    const auto dir = makeTempDir("rotate_sensitive_roundtrip");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    const std::string realUrl = "https://rotate.example/api/faces";
    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);
    if (!store.updateFromJsonBody("{\"poster\":{\"postUrl\":\"" + realUrl + "\"}}").ok) return false;
    if (store.current().poster.postUrl != realUrl) return false;

    const auto res = store.rotateKeyAndReencrypt();
    if (!res.ok) return false;

    vf_service::WinJsonConfigStore reloaded;
    std::string warn2;
    reloaded.initialize(warn2);
    if (reloaded.configRejectedOnLoad()) {
        std::cerr << "[rotate_sensitive_roundtrip] rotate 后盘上密文无法解开：" << warn2 << std::endl;
        return false;
    }
    if (!reloaded.initQuarantineFileName().empty()) return false;
    return reloaded.current().poster.postUrl == realUrl;
}


// ─────────────────────────────────────────────────────────────────────────────
// ★ 2026-09-29 新增（项 2）：给「PUT 的**解密**与提交同处一个 mu_ 临界区、以同一密钥」建立判别锚。
//
// 缺口（修复前）：updateFromJsonBody 的加密 + 写盘 + 提交已进 mu_，但**解密**
//   （parseAndValidateSettingsDoc → ensureOrLoadKey **每次重读密钥文件**）仍在锁外 ⇒ 存在交错：父代基底
//   base 在锁外读、其后 rotateKeyAndReencrypt 把密钥从 K1 换成 K2 并重写盘 ⇒ 解密 base 的 postUrl 密文
//   （K1 加密）时读到的却是 K2 ⇒ 解密失败 ⇒ 整次 PUT **响亮失败**（非静默、不损坏磁盘，但拒绝服务）。
//
// 本用例构造：接缝 setPutPreDecryptTestHookForTesting 位于「读 base / 合并 / schema 校验之后，解密之前」⇒
//   **此刻已持 mu_**（项 2 修复后）。钩子只做**不加锁**的动作：唤起后台线程 R 去**尝试** rotate，再有界等待
//   （steady_clock 截止点 + 1ms 轮询）。
//     · 正确实现（解密与提交同在 mu_ 内）：钩子持 mu_ ⇒ R 的 rotate 被挡在临界区外 ⇒ 解密仍用 K1
//       （= base 密文的密钥）⇒ PUT 成功 ⇒ 断言 (a)(b)(c) 绿。
//     · 变异（把 mu_ 缩回「仅加密 + 写盘 + 提交」、解密回到锁外，hook 点随之落在锁外）：R 先换密钥 K2 并
//       重写盘，PUT 再用 K2 解 base 的 K1 密文 ⇒ 失败 ⇒ 断言 (a) 红（(b) 亦红：R 在钩子窗口内已完成）。
//   ★ 前置锚（本轮新增，**防判据空转**）：后台线程**在调用 rotate 之前**先置 rotAttempting；钩子先**限时等待**
//      该标志为真，**观察不到即落 sceneBuilt=false**；主线程据 sceneBuilt **响亮 return false**
//      （文案「场景未能构造：后台线程未在限时内开始尝试 rotate」），**绝不允许静默通过**。否则若后台线程根本
//      没被调度起来，「rotDone 仍为假」会**平凡成立** ⇒ 高负载下坏实现可能误绿。
//   ⚠️ 钩子在**持 mu_** 时被调用 ⇒ 钩子内**绝不可**调用会取 mu_ 的公共 API（自锁死）——只置位 / 起线程 / 轮询。
//   ⚠️ **判别力边界（本轮由变异实测**收窄到恰好等于实测面**）**：断言 (b) 的判据就是「**hook 点**是否持
//      mu_」，故本锚**只**钉住「**解密**与提交同临界区」这一条。它**不**判别「**读父代基底
//      lastGoodJsonPretty_ **是否在锁内」——把**基底读取**单独移出锁、而解密仍在锁内时，hook 点仍在锁内 ⇒
//      R 仍被挡 ⇒ 断言 (a)(b)(c) 全绿（本轮**实测**为**阴性/绿**）。⇒ 切勿据本用例声称已封死
//      「基底锁外读取」这一交错；那需要**更靠前**（基底读取之前）的接缝，本轮未做。
//   ⚠️ watchdog（有界失败，不挂死 ctest）：钩子等待有上限、对 R 的 join 亦有界——任一超时都**响亮 return false**。
//   ⚠️ 单次运行代价（**本轮实测订正**）：正确实现下 R 被 mu_ 挡住、永不完成 ⇒ Phase 2 必等满 kHookWait
//      （500ms）；Phase 1 另用**独立**的较短窗口 kAttemptWait（300ms），不占用 Phase 2 的预算 ⇒ 改用
//      steady_clock 截止点后**名义时长 == 实耗时**，本用例实测（5 次）≈ 0.57–0.60s。（此前按「迭代次数」
//      而非毫秒计时：500 次 sleep 的实际耗时由 Windows 默认定时器粒度与负载决定，旧实耗 ≈ 7.8s，约名义
//      值的 15.6×。）
bool test_config_put_decrypt_shares_key_with_commit() {
    SetEnvironmentVariableW(L"RK_WCFR_DNN_MODEL", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_DNN_CONFIG", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_POST_URL", nullptr);

    const auto dir = makeTempDir("put_decrypt_key");
    const auto cfgPath = dir / "config.json";
    ConfigEnvGuard env(cfgPath);

    vf_service::WinJsonConfigStore store;
    std::string warn;
    store.initialize(warn);
    // 先 PUT 一个真实 postUrl，使 base 含**以当前密钥加密**的密文（解密路径可达，非空明文退化路径）。
    const std::string url = "https://keyatomic.example/api/faces";
    if (!store.updateFromJsonBody("{\"poster\":{\"postUrl\":\"" + url + "\"}}").ok) return false;
    if (store.current().poster.postUrl != url) return false;

    std::atomic<bool> rotAttempting{false};  // ★ 前置锚：后台线程开始尝试 rotate 前先置位
    std::atomic<bool> rotDone{false};
    std::atomic<bool> rotBlockedInHook{false};
    std::atomic<bool> hookRan{false};
    std::atomic<bool> sceneBuilt{false};  // 钩子在限时内观察到「后台已开始尝试」
    std::thread rotThread;

    // 时间基（steady_clock）：钩子窗口与 join 等待都以**真实截止点**判定，名义时长 == 实耗时。
    constexpr auto kAttemptWait = std::chrono::milliseconds(300);  // Phase 1：等「后台已开始尝试」（较短）
    constexpr auto kHookWait = std::chrono::milliseconds(500);     // Phase 2：等「是否被挡」（完整）
    constexpr auto kJoinWait = std::chrono::milliseconds(5000);

    // 钩子：**持 mu_** 时被调用。只起线程 + 有界等待，**不调** store 的公共 API（会自锁死）。
    store.setPutPreDecryptTestHookForTesting([&]() {
        if (hookRan.exchange(true)) return;  // 只跑一次（对 joinable thread 二次赋值会 terminate）
        rotThread = std::thread([&store, &rotAttempting, &rotDone]() {
            rotAttempting.store(true);  // ★ 先置位，再真正调 rotate
            (void)store.rotateKeyAndReencrypt();
            rotDone.store(true);
        });
        // Phase 1（**较短**窗口）：等后台线程**确实开始尝试**（否则「未完成」会平凡成立）。
        const auto attemptDeadline = std::chrono::steady_clock::now() + kAttemptWait;
        while (!rotAttempting.load() && std::chrono::steady_clock::now() < attemptDeadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (!rotAttempting.load()) {
            sceneBuilt.store(false);
            return;  // 场景未能构造 ⇒ 交主线程**响亮**失败（绝不静默通过）
        }
        sceneBuilt.store(true);
        // Phase 2（**独立**的完整窗口）：再测量「是否被挡」——从此刻**重新**计时，绝不复用 Phase 1
        //   的截止点（否则 Phase 1 延迟会吃掉本段预算 ⇒ 观测窗塌缩 ⇒ 坏实现可能被误判为「被挡」）。
        const auto observeDeadline = std::chrono::steady_clock::now() + kHookWait;
        while (!rotDone.load() && std::chrono::steady_clock::now() < observeDeadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        rotBlockedInHook.store(!rotDone.load());
    });

    const auto res = store.updateFromJsonBody("{\"camera\":{\"width\":777}}");
    store.setPutPreDecryptTestHookForTesting(nullptr);  // 幂等收尾

    // 有界等待 R（正确实现下 R 在 PUT 释放 mu_ 后才轮换）。超时 ⇒ watchdog 有界失败。
    {
        const auto deadline = std::chrono::steady_clock::now() + kJoinWait;
        while (!rotDone.load() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    if (rotThread.joinable()) rotThread.join();

    // ★ 前置锚先于判别断言：场景未构造 ⇒ 响亮失败（而非让「未完成」平凡成立）。
    if (!sceneBuilt.load()) {
        std::cerr << "[put_decrypt_key] 场景未能构造：后台线程未在限时内开始尝试 rotate"
                     "（判据不成立，本用例失败而非静默通过）" << std::endl;
        return false;
    }
    if (!rotDone.load()) {
        std::cerr << "[put_decrypt_key] watchdog：后台 rotate 未在时限内完成（有界失败，不挂死）" << std::endl;
        return false;
    }

    // (a) ★ 判别锚：PUT 必须成功（解密读到的密钥 == base 密文所用的密钥）。
    if (!res.ok) {
        std::cerr << "[put_decrypt_key] PUT 失败（code=" << res.code << "）⇒ 解密读到的密钥 ≠ 基线密文所用的密钥"
                     "（解密落在 mu_ 之外、被并发 rotate 换了密钥）" << std::endl;
        return false;
    }
    // (b) ★ 判别锚：钩子持锁窗口内 rotate 必被挡在临界区外（未完成）。
    if (!rotBlockedInHook.load()) {
        std::cerr << "[put_decrypt_key] 钩子持锁窗口内后台 rotate 已完成 ⇒ 解密/提交未与 rotate 互斥"
                  << std::endl;
        return false;
    }
    // (c) PUT 的 width=777 必须落盘（且随后 rotate 以新密钥重加密 cfg_ 时保留它）。
    if (store.current().camera.width != 777) return false;
    std::string back;
    if (!readAllText(cfgPath, back)) return false;
    vf_service::JsonValue bd;
    std::string berr;
    if (!vf_service::parseJson(back, bd, berr) || !bd.isObject()) return false;
    const vf_service::JsonValue* cam = bd.find("camera");
    if (!cam || !cam->isObject()) return false;
    const vf_service::JsonValue* wv = cam->find("width");
    if (!wv || !wv->isNumber() || wv->n != 777) {
        std::cerr << "[put_decrypt_key] 磁盘 camera.width 非 777（PUT 未落盘，或未在随后 rotate 中保留）"
                  << std::endl;
        return false;
    }
    // (d) 不变量：全新 store 必须能装载盘上的 config.json（rotate 在 PUT 之后以新密钥重加密，仍同源）。
    {
        vf_service::WinJsonConfigStore reloaded;
        std::string w2;
        reloaded.initialize(w2);
        if (reloaded.configRejectedOnLoad()) {
            std::cerr << "[put_decrypt_key] 全新 store 无法装载（密钥/密文错配）：" << w2 << std::endl;
            return false;
        }
        if (reloaded.current().camera.width != 777) return false;
        if (reloaded.current().poster.postUrl != url) return false;
    }
    if (!listCorruptConfigs(dir).empty()) return false;
    return true;
}

// ── A18：INI 来源快照（env-free）──────────────────────────────────────


// A6（**后端独立校验判别**）：PUT 的 poster.postUrl 只接受 http/https（空串=清空、缺字段/"***"=保持来源值）。
//   非法新值返回既有错误结构/HTTP 400，不落盘、不回显 URL。
// 判别点：删掉 updateFromJsonBody 里的独立校验 ⇒ 非法值经 schema（串分支无 pattern）落盘并被接受 ⇒ 红。
bool test_config_put_post_url_scheme_rejected() {
    SetEnvironmentVariableW(L"RK_WCFR_DNN_MODEL", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_DNN_CONFIG", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_POST_URL", nullptr);

    const auto dir = makeTempDir("post_url_scheme");
    ConfigEnvGuard env(dir / "config.json");
    vf_service::WinJsonConfigStore store;
    std::string warn;
    if (!store.initialize(warn)) return false;

    const std::string baseUrl = "https://good.example/x";
    if (!store.updateFromJsonBody("{\"poster\":{\"postUrl\":\"" + baseUrl + "\"}}").ok) return false;
    if (store.current().poster.postUrl != baseUrl) return false;

    const char* bad[] = {
        "ftp://evil.example/x", "javascript://h/x", "rtmp://x/y", "data:text/plain,x",
        "http://", "https:///nohost", "ht tp://x", "//no-scheme.example/x",
    };
    for (const char* b : bad) {
        const auto res = store.updateFromJsonBody("{\"poster\":{\"postUrl\":\"" + std::string(b) + "\"}}");
        if (res.ok) {
            std::cerr << "[post_url_scheme] 非法 postUrl 被接受（未独立校验）" << std::endl;
            return false;
        }
        if (res.httpStatus != 400) return false;
        // 不落盘：内存基线不变。
        if (store.current().poster.postUrl != baseUrl) return false;
        // 不回显 URL：错误消息/详情不得含该值。
        if (res.message.find(b) != std::string::npos) return false;
        for (const auto& d : res.details) {
            if (d.find(b) != std::string::npos) return false;
        }
    }
    // 合法 http/https 仍可提交（大小写 scheme）。
    if (!store.updateFromJsonBody("{\"poster\":{\"postUrl\":\"HTTP://OK.example/y\"}}").ok) return false;
    if (store.current().poster.postUrl != "HTTP://OK.example/y") return false;
    return true;
}

// A6：缺字段/"***" 保持来源值、空串清空、改其他字段仍可用（不得因历史非法值锁死整个 PUT）。
bool test_config_put_post_url_masked_and_empty() {
    SetEnvironmentVariableW(L"RK_WCFR_DNN_MODEL", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_DNN_CONFIG", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_POST_URL", nullptr);

    const auto dir = makeTempDir("post_url_masked_empty");
    ConfigEnvGuard env(dir / "config.json");
    vf_service::WinJsonConfigStore store;
    std::string warn;
    if (!store.initialize(warn)) return false;

    const std::string baseUrl = "https://good.example/x";
    if (!store.updateFromJsonBody("{\"poster\":{\"postUrl\":\"" + baseUrl + "\"}}").ok) return false;

    // "***" ⇒ 保持来源值。
    if (!store.updateFromJsonBody("{\"poster\":{\"postUrl\":\"***\",\"enable\":true}}").ok) return false;
    if (store.current().poster.postUrl != baseUrl) return false;
    if (!store.current().poster.enable) return false;

    // 空串 ⇒ 清空。
    if (!store.updateFromJsonBody("{\"poster\":{\"postUrl\":\"\"}}").ok) return false;
    if (!store.current().poster.postUrl.empty()) return false;

    // 清空后新合法值仍可设，且改其他字段不受影响。
    if (!store.updateFromJsonBody("{\"poster\":{\"postUrl\":\"https://after.example/z\"}}").ok) return false;
    if (!store.updateFromJsonBody("{\"camera\":{\"width\":800}}").ok) return false;
    if (store.current().poster.postUrl != "https://after.example/z") return false;
    if (store.current().camera.width != 800) return false;
    return true;
}

// A6（**加密对象须先解密候选明文再校验**）：patch 里的 postUrl 若为加密对象，后端必须解密出候选明文
//   再判 scheme——不得对 ciphertext 做 scheme 匹配或直接放行。
// 判别点：若校验只对**明文串**生效、对**加密对象**放行 ⇒ 携带非法明文的加密对象被接受 ⇒ 红。
bool test_config_put_post_url_encrypted_object_checked_after_decrypt() {
    SetEnvironmentVariableW(L"RK_WCFR_DNN_MODEL", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_DNN_CONFIG", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_HTTP_PORT", nullptr);
    SetEnvironmentVariableW(L"RK_WCFR_POST_URL", nullptr);

    const auto dir = makeTempDir("post_url_encrypted");
    ConfigEnvGuard env(dir / "config.json");
    vf_service::WinJsonConfigStore store;
    std::string warn;
    if (!store.initialize(warn)) return false;

    const std::string baseUrl = "https://good.example/x";
    if (!store.updateFromJsonBody("{\"poster\":{\"postUrl\":\"" + baseUrl + "\"}}").ok) return false;

    const auto keyPath = dir / "config.key.dpapi";  // defaultKeyPath(config.json)
    const std::string aad = "poster.postUrl";       // 与 WinJsonConfig 的加密 AAD 一致

    // 加密对象携带**非法**明文 ⇒ 必须解密后拒绝。
    std::string frag;
    if (!buildEncryptedPostUrlObject(keyPath, "ftp://evil.example/x", aad, frag)) return false;
    const auto res = store.updateFromJsonBody("{\"poster\":{\"postUrl\":" + frag + "}}");
    if (res.ok) {
        std::cerr << "[post_url_encrypted] 非法明文的加密对象被接受（未解密后再校验）" << std::endl;
        return false;
    }
    if (res.httpStatus != 400) return false;
    if (store.current().poster.postUrl != baseUrl) return false;  // 不落盘
    if (res.message.find("ftp://evil.example/x") != std::string::npos) return false;  // 不回显
    for (const auto& d : res.details) {
        if (d.find("ftp://evil.example/x") != std::string::npos) return false;
    }

    // 对照：加密对象携带**合法**明文应被接受（证明不是「一律拒绝对象」）。
    std::string frag2;
    if (!buildEncryptedPostUrlObject(keyPath, "https://enc.example/ok", aad, frag2)) return false;
    const auto res2 = store.updateFromJsonBody("{\"poster\":{\"postUrl\":" + frag2 + "}}");
    if (!res2.ok) return false;
    if (store.current().poster.postUrl != "https://enc.example/ok") return false;
    return true;
}
