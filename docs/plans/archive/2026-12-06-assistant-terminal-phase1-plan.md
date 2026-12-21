<!-- DOCSYNC_DOC
type=plan
status=snapshot
as_of=2026-12-17
-->

# 个人桌面助手终端 Phase 1 实施计划（面向弱执行模型 SOP 版）

> **For agentic workers:** REQUIRED SUB-SKILL: Use `superpowers:subagent-driven-development` (recommended, 每卡独立子代理实施 + 独立审校) or `superpowers:executing-plans` 按复选框（`- [ ]` → `- [x]`）逐卡推进。本手册兼容较弱执行模型 **`deepseekv4.1flash1017`**（Claude Code Desktop / ccswitch / opencode go）按原子任务安全交付；开工前须先完整阅读 [项目 AI 助手协作指南](../../../AGENTS.md)、上游设计文档及本卡 Allowlist 全部已存在文件。
>
> **Goal:** 按已批准的**路径 A**，在 [视觉识别核心与本地服务系统演进执行手册](../2026-12-05-vision-core-service-evolution-plan.md)（M1–M4：`vf_service` 迁移、M3-2 共享 JPEG 缓存、M4-2b 局域网强制鉴权、M4-5 Android `CameraForegroundService`）之上，交付个人桌面助手终端 Phase 1：三节点（笔记本 + `.2` + `.3`）无墙钟加密双向 WebSocket 与离线待办同步（`[冲突副本]`）、4 类基础信息流（待办、天气、节假日、完整传统电子黄历）、Android App 内可独立开关的高控制力自研设备锁（Device Owner + Lock Task + 无障碍 + 解锁回原桌面 + 2A 触摸识别窗口 + 3A 开机自启含 ADB `:5555` 与最终保底离线 PIN）、笔记本 Web SPA 管理页，以及面向大模型/工业视觉模型的 L0–L2 能力开放接缝。
>
> **Architecture:** 笔记本侧复用 M2 中性化后的通用服务 `vf_service`（`HttpFacesServer` + `EndpointRegistry` + `WinCrypto` + `JsonLite`）扩展多级作用域 Token 注册表、RFC 6455 加密双向 WebSocket 枢纽、逻辑版本号持久化、天气/节假日数据源与 L0/L1 开放接口；Android 侧在现有 `com.example.rk3288_opencv` App 内新增默认关闭的隔离 `assistant` 子包（零侵入 `src/cpp`），内置单调时钟锚点、嵌入式轻量 WS 服务端、MIT 传统黄历引擎与高控自研锁屏状态机；Web SPA 以懒加载路由新增 `#/assistant` 管理页，严守 `700 KB` 首屏预算。
>
> **Tech Stack:** C++17（MSVC VS2022 x64 `/MT` / GCC 13 / OpenSSL + Windows CNG BCrypt）、CMake + Ninja / Presets、Android Java 11（Gradle 9.0 + Java 21 CI，`minSdk 21` / `targetSdk 34`，MIT `6tail/tyme4j` 或 `lunar-java`）、React 18 + TypeScript 5.9 + Ant Design 5 + Vite 8 + Vitest 4 + Cypress 13（`pnpm 10.33.0`）、Python 3、Node.js 22。
>
> **Spec:** [个人桌面助手终端 Phase 1 设计](../../specs/2026-12-06-assistant-terminal-phase1-design.md)（前置衔接：[M1–M4 演进设计](../../specs/2026-12-05-vision-core-service-evolution-design.md) 与 [M1–M4 执行手册](../2026-12-05-vision-core-service-evolution-plan.md)）。

---

## 0. 执行前置门禁与弱模型硬护栏

1. **路径 A 前置门禁（开工前必查）**：本计划仅在 M1–M4 落地后启动。启动 `Task A1-1` 前必须核实：① 服务源码已由旧目录迁至通用服务目录（`vf_service` 命名空间与 `VF_SERVICE_HTTP_AUTH_TOKEN` 已就位）；② M3-2 `EncodedPreviewCache` 已就位；③ M4-2b 非回环 `--host` 强制鉴权已合入；④ M4-5 Android `CameraForegroundService` 已就位。**严禁向已迁出的旧 `src/win/` 目录新建或写回文件。**
2. **单卡 Allowlist 死锁 + 先红后绿（RED → GREEN）**：每次只执行 1 张卡；修改前先读完本卡 Allowlist 全部已存在文件；每卡严格先写失败测试并观察真实 FAIL，再写最小实现并观察真实 PASS；严禁删除/放宽已有断言或私加 `GTEST_SKIP`/`@Ignore`。
3. **两击熔断**：同一编译、链接或测试错误连续修改 2 次未解决即立刻停止，原样上报失败命令、关键报错与 `git diff --stat`。
4. **宿主环境铁律**：Web 全部命令仅在 **Windows PowerShell（`pnpm 10.33.0`）** 运行，**严禁在 WSL 下对 `web/` 运行 `pnpm install`**；WSL 跑 CMake/CTest 前必先 `export PATH=/usr/bin:/bin:/usr/sbin:/sbin`，构建目录统一放 `cache/builds/`；VS2022 显式 `--config Release` / `-C Release` 且跑服务单测须设置独立 `TEMP`/`TMP`；Gradle 始终 `--no-daemon`。
5. **现场与 Git 红线**：严禁动/暂存无关未提交文件（含既有 `M CLAUDE.md`）；严禁 `git add -A`、`--no-verify`、`--amend`、`reset --hard`；每卡只输出 Conventional Commits 提交草案，获得用户明确许可后方可 commit / push，合入 `master` 仅允许 Squash and Merge。
6. **文档门禁防错**：仓库 `.md` 内严禁出现 `file://`、本机绝对路径；凡尚未落盘的新文件在文档反引号中仅写裸文件名，确保 `node scripts/docs-sync-audit.js --skip-links` 维持 `high=0, medium=0` 且 `refpath` 零新增。

---

## 1. Global Constraints（全局工程红线）

- **彻底无墙钟（免疫死纽扣电池）**：RK3288 认证防重放、数据冲突裁决、退避计时、无操作自动回锁与缓存老化一律禁用 `System.currentTimeMillis()` / `time()`，必须使用 `SystemClock.elapsedRealtime()` / `std::chrono::steady_clock` 与单调逻辑版本号。
- **双机一致性（不依赖 Magisk）**：机 A（`.2`）有 Magisk、机 B（`.3`）无 Magisk；锁屏高控架构严禁依赖 App 内 `su`，统一采用 `adb shell` 一次性授权的 Device Owner + Lock Task Mode + `AccessibilityService`。
- **零新增重型依赖**：C++ 侧不引入第三方 JSON 库（复用 `JsonLite`）与外部 TLS 服务端库（WS 保密走 `WinCrypto` + Android JCE 应用层 AES-256-GCM 强制加密）；Android 侧传统黄历引入 MIT 零依赖库 `6tail/tyme4j`（或兼容回退 `6tail/lunar-java`），同步登记至 [供应链账本](../../security/supply-chain-ledger.md)。
- **安全隔离与协议红线**：PIN（含常规 PIN 与最终保底 PIN）明文永不离开笔记本、永不落盘；人脸模板沿用 `FeatureTemplateEncryptedStore`；`/ws/assistant` 不复用全局 Admin Bearer Token；L0/L1 Token 访问既有管理端点必返 `403`；L2 能力在协议层零暴露；不破坏 `tests/scripts/openapi-mirror.test.js` `SEMANTIC_PINS`（`/api/v1/faces` 不泄露 `personId`）；Web 首屏 eager JS ≤ `700 KB`（`web/scripts/check-bundle-budget.mjs`）；APK 严禁内置人脸模型（保留 `checkApkFaceModels`）。
- **零侵入视觉核心**：桌面助手业务逻辑严禁写入 `src/cpp/` 核心算法库；不修改 `src/cpp/include/InferenceThrottle.h` 的 `[80, 500]` ms 节流范围。
- **诚实验收口径**：本机单测、循环联调与 RK3288 真机实测分开报告；未在机 A/B 实测前绝不宣称 Device Owner、开机自启锁屏、2GB RAM 峰值或断网双机互通已真机通过。

---

## 2. Review Focus（5 类高危失守边界，对应任务卡测试钉死）

1. **死纽扣电池导致墙钟倒流 9 年（2026 → 2017），引发退避永久锁死或错误展示 2017 黄历** → 钉死于 **`Task A3-1`、`Task A3-3`、`Task A4-1`**：单测显式注入墙钟向过去跳变 9 年，断言单调时钟锚点正常走字、PIN/人脸退避倒计时不受影响、重启无锚点时黄历返回 `CALIBRATION_REQUIRED` 暂停翻日。
2. **锁定态 `ResultPublisher` 每 1.2s 连发 `AUTH_FAIL Unknown` 导致路人 6 秒打满退避，或非授权人解锁私人待办** → 钉死于 **`Task A4-1`**：在单次 10 秒识别窗口内注入 8 次 `AUTH_FAIL Unknown` 仅计 1 次失败；人脸库中已注册但不在授权 `userId` 白名单的人脸触发 `VERIFIED` 时仍拒绝解锁。
3. **断电重启开机自启锁屏（3A）在无网、无时钟锚点或常规 PIN 退避时把工控机锁死变砖** → 钉死于 **`Task A2-4`、`Task A4-1`、`Task A4-2`**：激活开机锁屏前校验 TCP ADB `:5555` 未开启即失败阻断；`BootReceiver` 检测到 `/data/local/tmp` 逃生标记时跳过 `startLockTask()`；无网无锚点且常规 PIN 退避锁定期间，独立慢哈希**最终保底离线 PIN** 仍可解锁并写入审计事件。
4. **被攻破的 RK3288 或 L0/L1 大模型 Token 越权调笔记本管理端点，或对端设备伪造 PIN/策略推送** → 钉死于 **`Task A1-1`、`Task A2-3`、`Task A3-2`**：`/ws/assistant` 不携带 Admin Token；L0/L1 Token 调 `/api/v1/settings`、`/api/v1/persons/*` 返回 `403`，L2 禁止路径返回 `404`/`403`；Android 端收到非 `laptop` 节点（`.2`/`.3`）发来的 PIN 或策略变更帧一律拒绝并记录安全告警。
5. **局域网 WS 重放/乱序攻击与 Web SPA 新增 `#/assistant` 击穿 `700 KB` 首屏预算** → 钉死于 **`Task A1-2`、`Task A3-2`、`Task A5-1`**：C++ 与 Java 双向跑同一确定性 AEAD 向量并断言 `seq <= lastRxSeq` 与错误 AAD 立即断连；Web 采用 `React.lazy` 懒加载并由 `pnpm -C web bundle:check`（≤ `700 KB`）与 `openapi-mirror.test.js` 钉死。

---

## 3. 文件结构总览与 Wave 依赖 DAG

### 3.1 规划新建/修改模块职责映射

- **笔记本本地服务（M2 迁移后的 `vf_service` 目录）**：
  - 鉴权与密码学：`ScopedTokenRegistry`（L0/L1 Token 签发/吊销/DPAPI+0600 持久化）、扩展 `WinCrypto`/`ServiceCrypto`（HMAC/HKDF/PBKDF2-210k）、`AssistantAeadSession`（严格单调帧序号 AES-256-GCM 信封）；
  - 通信与同步：`WebSocketCodec`（RFC 6455 编解码）、`AssistantWsHandshake`（无墙钟三对 PSK 挑战-响应）、`AssistantWsHub`（`/ws/assistant`）；
  - 数据与信息流：`AssistantStore`（待办逻辑版本号 + `[冲突副本]` + 通用卡片 + 锁屏策略 + 双级 PIN 信封）、`WeatherFetcher`（Open-Meteo 适配器）、`HolidayTableLoader`（年度静态调休表）、`AssistantHttpHandlers`（Admin / L0 / L1 端点注册）。
- **运维与配对工具（`scripts/` 与 `tests/scripts/`）**：
  - `assistant_pair_nodes.py`（生成 3 对 PSK 与高复杂度最终保底 PIN 及 KDF 信封）、`assistant_adb_ops.py`（ADB `:5555` 前置核验、Device Owner 一次性开通、紧急解锁逃生口）。
- **Android 隔离助手模块（`com.example.rk3288_opencv.assistant.*` 子包）**：
  - 同步与数据：`AssistantModuleConfig`、`MonotonicClockAnchor`、`AssistantTodoMergeEngine`、`AssistantLocalStore`、`AssistantAeadCodec`、`AssistantWsClient`、`AssistantEmbeddedWsServer`、`NodeSyncCoordinator`；
  - 信息流与黄历：`TraditionalAlmanacProvider`（封装 MIT `tyme4j`/`lunar-java`）、`FeedCardViewModel`；
  - 高控锁屏与 UI：`OfflinePinVerifier`、`FaceUnlockGate`、`DeviceLockStateMachine`、`AuthCapabilitySelfCheck`、`AssistantDeviceAdminReceiver`、`KioskLockController`、`AssistantLockAccessibilityService`、`AssistantBootReceiver`、`AssistantLockActivity`、`AssistantHomeActivity`。
- **笔记本 Web SPA（`web/src/`）**：
  - 懒加载页 `AssistantPage.tsx` 及子面板（待办、锁屏与授权白名单/PIN 轮换、L0/L1 Token 管理、三节点在线状态）。

### 3.2 执行依赖 DAG

```mermaid
flowchart TD
    PRE["前置门禁: M1-M4 已落地 (vf_service + M3-2 + M4-2b + M4-5)"] --> A1_1["A1-1: 重冻结 auth-model + 多级 Token 注册表"]
    PRE --> A1_2["A1-2: 无墙钟密码原语 + PIN KDF + AEAD 帧信封"]
    A1_1 --> A1_3["A1-3: 笔记本 RFC 6455 WS 引擎 + PSK 握手"]
    A1_2 --> A1_3

    A1_2 --> A2_1["A2-1: 待办冲突副本合并引擎 + 通用卡片持久化"]
    A2_1 --> A2_2["A2-2: Open-Meteo 天气适配器 + 年度节假日表"]
    A1_1 --> A2_3["A2-3: 助手 REST API + L0/L1 接缝 + L2 隔离"]
    A1_3 --> A2_3
    A2_1 --> A2_3
    A2_2 --> A2_3
    A1_2 --> A2_4["A2-4: 三节点配对脚本 + ADB :5555/逃生脚本"]

    PRE --> A3_1["A3-1: Android 总开关 + 单调时钟锚点 + Todo 合并内核"]
    A1_2 --> A3_2["A3-2: Android AEAD 加密 WS 客户端/服务端 + P2P 故障转移"]
    A3_1 --> A3_2
    A3_1 --> A3_3["A3-3: 传统电子黄历 (MIT tyme4j/lunar) + 卡片模型"]

    A3_1 --> A4_1["A4-1: 双级离线 PIN + 2A 扫脸窗口 + D11 锁屏状态机"]
    A4_1 --> A4_2["A4-2: Device Owner + LockTask + 无障碍 + 3A BootReceiver"]
    A3_2 --> A4_3["A4-3: Android 1920x1080 锁定态/解锁态横屏 UI"]
    A3_3 --> A4_3
    A4_2 --> A4_3

    A2_3 --> A5_1["A5-1: Web SPA 懒加载 #/assistant 管理页"]
    A4_3 --> A5_2["A5-2: 跨端集成验证 + 文档同步 + RK3288 真机验收清单"]
    A5_1 --> A5_2
    A2_4 --> A5_2
```

---

## 4. Wave A1：安全规格重冻结、无墙钟密码原语与加密 WebSocket 枢纽（`vf_service`）

### Task A1-1: 重冻结安全规格并落地多级作用域 Token 注册表（Admin / L0 / L1）

**Files (Allowlist):**
- Modify: `docs/security/auth-model.md`, `tests/scripts/security-policy-audit.test.js`, 服务目录既有 `EndpointRegistry` 与 `HttpFacesServer` 头文件/实现及 `CMake` 列表
- Create: 服务目录新建 `ScopedTokenRegistry.h` 与 `ScopedTokenRegistry.cpp`
- Test: 服务测试目录既有认证测试文件，新增用例组 `ScopedTokenAuth`

**Interfaces:**
- Consumes: `vf_service::dpapiProtect` / `dpapiUnprotect`（Linux 为 `0600` 密钥存储封装）、`VF_SERVICE_HTTP_AUTH_TOKEN`（回退 `RK_WCFR_HTTP_AUTH_TOKEN`）
- Produces:
  - `enum class AuthScope { Anonymous, Admin, L0Read, L1Write, WsPskOnly };`（新增至 `EndpointDef::requiredScope`，默认 `AuthScope::Admin`）
  - `class ScopedTokenRegistry`：`issueToken(scope, label, tokenPlainOut, tokenIdOut)`、`revokeToken(tokenId)`、`listTokens()`（仅返 `tokenId/scope/label/revoked`，永不返明文）、`authenticate(bearerToken, matchedScopeOut, labelOut)`（恒定时间比对）、`load()` / `saveAtomic()`

- [x] **Step 1: 同步修订 `docs/security/auth-model.md` 与安全审计测试（先规格后代码）**
  - 在 `docs/security/auth-model.md` 显式新增章节记录：Admin（既有环境变量 Token）/ L0 只读 / L1 受限写三级作用域、L0/L1 访问管理端点强制 `403`、以及 `/ws/assistant` 豁免全局 HTTP Admin Bearer Token 改走 PSK 双向认证；保持 `scripts/security-policy-audit.js` 必需锚点完整。
- [x] **Step 2: 写失败测试（RED）**
  - 在服务认证单测新增：
    - `ScopedTokenRegistry.IssueAuthenticateAndRevoke`（签发 L0/L1 Token、验证恒定时间鉴权通过、`listTokens()` 不含明文、吊销后即刻拒接）；
    - `HttpFacesAuth.L0AndL1TokensForbiddenOnAdminEndpoints`（带有效 L0 或 L1 Token 请求 `PUT /api/v1/settings` 与 `DELETE /api/v1/persons/u1` 返回 `403` JSON 错误体）；
    - `HttpFacesAuth.WsAssistantExemptFromAdminBearerToken`（配置全局 Admin Token 时，未带 HTTP Bearer 的 `/ws/assistant` 升级请求进入 WS 握手处理器而非直接被外层 HTTP 鉴权截断，但普通 `/api/v1/settings` 仍返 `401`）。
- [x] **Step 3: 运行测试确认变红（FAIL）**
  - WSL（先净化 PATH）或 VS2022 Release 构建并运行 `ctest -R 'service_unit_tests|win_unit_tests' --output-on-failure` 与 `node --test tests/scripts/security-policy-audit.test.js`，观察上述新用例编译/断言失败。
- [x] **Step 4: 最小实现 `ScopedTokenRegistry` 与 `EndpointRegistry::dispatch` 作用域拦截**
  - Token 存储仅保存 SHA-256 摘要（或 DPAPI/0600 保护哈希），校验采用恒定时间比较；`HttpFacesServer` 将未认证返回 `401`、已认证但权限不足返回 `403`；Admin Token 放行 `Admin`/`L0Read`/`L1Write`，L0 仅放行 `L0Read`，L1 仅放行 `L1Write`；`WsPskOnly` 交由 WS 握手层强制鉴权。

> **2026-12-17 完成记录（A1-1）**：**先规格后代码**——`docs/security/auth-model.md` 新增 §9（Admin / L0Read / L1Write 三级作用域、403 矩阵、`/ws/assistant` 豁免外层 Admin Bearer 改走 PSK 双向认证），`tests/scripts/security-policy-audit.test.js` 新增锚点回归（`node --test` 6/6 通过）。**RED 实测**：Windows VS2022 `win_unit_tests` 编译报 C1083「`vf_service/ScopedTokenRegistry.h` 无法打开」。**实现**：新增 `ScopedTokenRegistry.h/.cpp`（只存 SHA-256 摘要、恒定时间比较、禁止签发 Admin/WsPskOnly、吊销即时生效、`saveAtomic`/`load` 原子持久化、Linux `0600`；`randomBytes` 复用 `WinCrypto`）；`EndpointDef::requiredScope` 默认 `AuthScope::Admin`、`EndpointContext::callerScope`、`EndpointRegistry::dispatch` 作用域拦截返回 `403 forbidden`；`HttpFacesServer` 增加 `authorizeRequest`（Admin 环境变量 / L0-L1 注册表 / 匿名 / WsPskOnly）、`setScopedTokenRegistry` 与 `setWsAssistantHandler`，`/ws/assistant` 在 Host/CSRF 校验后进入握手处理器（未安装返回 503 `ws_assistant_unavailable`），不落回静态文件；`windows.cmake`（`win_local_service` 与 `win_unit_tests`）与 `linux.cmake` 源清单加入 `ScopedTokenRegistry.cpp`。**GREEN 实测**：`win_unit_tests --gtest_filter="ScopedTokenRegistry.*:HttpFacesAuth.*"` **29/29 通过**（含 3 条新用例）；完整 gtest **76 通过 / 7 跳过**；自定义 bool 套件仅既有负载敏感 flake `pipeline_stale_command_does_not_run_after_reload_wait` 失败（与本卡改动无可达路径，CI #523 上该套件通过）；MSBuild 单独构建 `core_unit_tests` 通过；`node --test tests/scripts/security-policy-audit.test.js` **6/6**；`python scripts/check-raii-violations.py` 与 `check-layer-deps.py` 均 0 违规；`docs-sync-audit --skip-links` high=0 / medium=0（2 条既有 low 时效提示）。**Allowlist 偏差 2**：`docs/plans/2026-12-06-assistant-terminal-phase1-plan.md`（本计划登记）与 `src/service/src/JsonEndpointHandlers.cpp`（把 `/api/v1/health`、`/api/v1/acceleration` 显式标注 `AuthScope::Anonymous`）。
- [ ] **Step 5: 验证全绿（PASS）与提交草案**
  - 重跑服务单测、`node --test tests/scripts/security-policy-audit.test.js`、`python3 scripts/check-raii-violations.py`、`python3 scripts/check-layer-deps.py`，全部 PASS 后输出提交草案 `feat(service,security): 重冻结认证模型并新增 L0/L1 作用域 Token 注册表`。

---

### Task A1-2: 无墙钟密码学原语、双级离线 PIN KDF 与严格单调帧序号 AEAD 信封

**Files (Allowlist):**
- Modify: 服务目录既有 `WinCrypto` / `ServiceCrypto` 头文件、Windows/Linux 实现及服务 `CMake`
- Create: 服务目录新建 `AssistantCrypto.h` 与 `AssistantCrypto.cpp`
- Test: 服务测试目录新建 `test_assistant_crypto.cpp`（注册进服务测试目标）

**Interfaces:**
- Consumes: `aes256gcmEncrypt`、`aes256gcmDecrypt`、`randomBytes`、`base64Encode`、`base64Decode`（来自既有加密模块）
- Produces:
  - `bool hmacSha256(bytes key, bytes msg, std::array<uint8_t, 32>& macOut, std::string& errOut)`
  - `bool hkdfSha256(bytes ikm, bytes salt, std::string_view info, size_t outLen, bytes& out, std::string& errOut)`
  - `bool pbkdf2HmacSha256(std::string_view pin, bytes salt, uint32_t iterations, size_t outLen, bytes& out, std::string& errOut)`（硬底线 `iterations >= 210000`）
  - `struct PinKdfEnvelope { uint64_t version; std::string kdf; uint32_t iterations; std::string saltB64; std::string hashB64; bool isEmergency; };` 与 `derivePinEnvelope(...)` / `verifyPinEnvelope(...)`（恒定时间比对，处理后擦除临时明文缓冲）
  - `class AssistantAeadSession`：`encryptFrame(std::string_view plainJson, uint64_t& seqOut, bytes& frameOut)`、`decryptFrame(uint64_t seq, bytes cipherFrame, std::string& plainJsonOut)`（单调 `seq > lastRxSeq_`，AAD 固定为 `direction + "|" + pairId + "|" + std::to_string(seq)`，nonce 为 `txNoncePrefix4 || be64(seq)`）

- [x] **Step 1: 写失败测试（RED）**
  - 在 `test_assistant_crypto.cpp` 写入：
    - `RfcVectorsHmacAndHkdfPass`（RFC 4231 Case 2 与 RFC 5869 Case 1 已知答案向量）；
    - `Pbkdf2RejectsWeakIterationsAndVerifiesPin`（`iterations < 210000` 拒绝；210,000 轮派生与正确/错误 PIN 校验）；
    - `AeadSessionRejectsReplayOutOfOrderAndTamperedAad`（`seq=1` 通过后重放 `seq=1` 或乱序 `seq=0` 必失败；篡改 1 bit 密文或 AAD 必失败）；
    - `CrossPlatformFixedVectorMatchesJavaSpec`（固定 `K_pair`、`client_nonce`、`server_nonce` 导出确定性明文→密文十六进制常量，供 `Task A3-2` Android JUnit 原样互验）。
- [x] **Step 2: 运行测试确认变红（FAIL）**
  - 运行服务测试目标并观察新用例失败。
- [x] **Step 3: 最小实现跨平台（Windows BCrypt + Linux OpenSSL）原语与 `AssistantAeadSession`**
  - Windows 使用 `BCryptCreateHash(BCRYPT_ALG_HANDLE_HMAC_FLAG)` 与 `BCryptDeriveKeyPBKDF2`；Linux 使用 OpenSSL `HMAC` 与 `PKCS5_PBKDF2_HMAC`；临时 PIN 与派生中间缓冲退出作用域前就地擦除（`OPENSSL_cleanse` / `SecureZeroMemory`）。
- [x] **Step 4: 验证全绿（PASS）与提交草案**
  - 在 WSL（GCC 13）与 Windows（VS2022 Release）分别运行 `AssistantCrypto` 套件全绿；输出提交草案 `feat(service): 新增无墙钟 HMAC/HKDF/PBKDF2 与单调序号 AEAD 会话信封`。

> **2026-12-17 完成记录（A1-2）**：**RED 实测**：Windows VS2022 `win_unit_tests` 编译报 C1083「`vf_service/AssistantCrypto.h` 无法打开」。**实现**：新增 `AssistantCrypto.h/.cpp`——`hmacSha256`（Windows `BCryptCreateHash(BCRYPT_ALG_HANDLE_HMAC_FLAG)` / Linux `HMAC(EVP_sha256())`）、`hkdfSha256`（RFC 5869 Extract/Expand 基于 HMAC 组合，空盐取 32 字节零盐，`outLen` 上限 `255*32`）、`pbkdf2HmacSha256`（Windows `BCryptDeriveKeyPBKDF2` / Linux `PKCS5_PBKDF2_HMAC`，`iterations < 210000` 返回 `false` 且 `errOut="iterations_below_minimum"`）、`PinKdfEnvelope` + `derivePinEnvelope`（随机 16 字节盐 + 210,000 轮 -> 32 字节 base64 信封，`isEmergency` 区分常规/保底）与 `verifyPinEnvelope`（恒定时间比对、拒绝低轮数信封；派生缓冲经作用域 `BufferWiper` 以 `SecureZeroMemory`/`OPENSSL_cleanse` 擦除）、`deriveAssistantSessionKeys`（`salt = client_nonce || server_nonce`，info 串 `assistant-session-v1|client->server` / `assistant-session-v1|server->client`）、`AssistantAeadSession`（AES-256-GCM，首帧 `seq=1`，`seq==0 || seq<=lastRxSeq` 拒绝重放/乱序，失败不推进 `lastRxSeq`；`nonce = txNoncePrefix4 || be64(seq)`，`AAD = direction|pairId|seq`，`frame = ciphertext || tag(16)`）。`WinCrypto.h/.cpp` 新增 `aes256gcmEncryptWithNonce`（12 字节显式 nonce，复用现有 BCrypt/OpenSSL EVP 实现与 `aes256gcmDecrypt`）；`windows.cmake`（`win_local_service` 与 `win_unit_tests` 源清单 + 测试文件）与 `linux.cmake` 源清单加入 `AssistantCrypto.cpp`。**GREEN 实测**：Windows VS2022 Release `win_unit_tests --gtest_filter="AssistantCrypto.*"` **4/4 通过**（PBKDF2 组约 905 ms）；同二进制自定义 bool 套件仅既有负载敏感 flake `pipeline_stale_command_does_not_run_after_reload_wait` 失败；WSL GCC 13.3 + OpenSSL 3.0.13 以同一 `test_assistant_crypto.cpp` 手工编译链接 **4/4 通过**，固定向量 `k_c2s=44eb0e1d…90420d`、`k_s2c=d5c1929a…160f6b`、`frame=93286a94…5dd1d030` 两端完全一致，可供 Task A3-2 Java JUnit 原样互验；`python scripts/check-raii-violations.py` 与 `check-layer-deps.py` 均 0 违规；`docs-sync-audit --skip-links` high=0 / medium=0（low=59 均为全仓 version 时效提示，与本卡无关）。**Allowlist 偏差 1**：`docs/plans/2026-12-06-assistant-terminal-phase1-plan.md`（本计划登记）；`ServiceCrypto` 在服务目录中不存在独立头文件（Linux 实现即 `WinCrypto.cpp` 的 `#else` 分支），故未新增/改动。

---

### Task A1-3: 笔记本原生 RFC 6455 双向 WebSocket 引擎与三对 PSK 无墙钟握手

**Files (Allowlist):**
- Create: 服务目录新建 `WebSocketCodec.h`、`WebSocketCodec.cpp`、`AssistantWsHandshake.h`、`AssistantWsHandshake.cpp`、`AssistantWsHub.h`、`AssistantWsHub.cpp`
- Modify: 服务目录既有 `HttpFacesServer.h`、`HttpFacesServer.cpp`、`CMake`
- Test: 服务测试目录新建 `test_assistant_ws.cpp`（注册进服务测试目标）

**Interfaces:**
- Consumes: `AssistantAeadSession`、`hmacSha256`、`hkdfSha256`、`randomBytes`（`Task A1-2`）；`AuthScope::WsPskOnly`（`Task A1-1`）
- Produces:
  - `WebSocketCodec::computeAcceptKey(std::string_view clientKey)`、`encodeFrame(opcode, payload, mask)`、`tryDecodeFrame(buffer, frameOut, consumedOut)`（单帧上限 `1 MiB`，越界返回协议错误关闭连接）
  - `AssistantWsHandshake::serverRespond(...)`、`serverVerifyClientMac(...)`（严格按设计 §5.2 `"srv|..."` / `"cli|..."` 签名格式，零墙钟校验）
  - `class AssistantWsHub`：`handleUpgrade(socketFd, req)`、`sendEncryptedToNode(nodeId, jsonMsg)`、`broadcastEncrypted(jsonMsg)`、`setMessageHandler(cb)`、`getNodeConnectionSnapshots()`

- [x] **Step 1: 写失败测试（RED）**
  - 在 `test_assistant_ws.cpp` 写入：
    - `Rfc6455AcceptKeyAndMaskedFrameRoundTrip`（RFC 6455 §1.3 官方 `dGhlIHNhbXBsZSBub25jZQ==` → `s3pPLMBiTxaQ9kYGzzhZRbK+xOo=` 向量 + 客户端掩码帧解码 + 超 1 MiB 帧拒绝）；
    - `MutualPskHandshakeSucceedsAndRejectsTamperedMacOrPreAuthData`（正常完成 3 步握手进入加密会话；篡改 `client_mac` 断开；握手完成前直接发业务帧立刻断开）；
    - `LoopbackEncryptedPingPongAndDisconnect`（真实本机回环 socket 升级 `/ws/assistant`、完成握手与加密业务帧往返、优雅关闭）。
- [x] **Step 2: 运行测试确认变红（FAIL）**
- [x] **Step 3: 最小实现 RFC 6455 编解码、无墙钟 PSK 握手与 `AssistantWsHub`**
  - Socket 生命周期严格复用既有 RAII 包装（确保 `scripts/check-raii-violations.py` 保持 0 违规）；握手响应同时附带权威 `server_utc_ms` 与 `protocol_version: 1`。
- [x] **Step 4: 验证全绿（PASS）与提交草案**
  - 跑通 `test_assistant_ws` + `scripts/check-raii-violations.py` + `scripts/check-layer-deps.py`；输出提交草案 `feat(service): 新增 RFC 6455 双向 WebSocket 与无墙钟 PSK 加密握手`。

> **2026-12-17 完成记录（A1-3）**：**RED 实测**：Windows VS2022 `win_unit_tests` 编译报 C1083「`vf_service/WebSocketCodec.h` 无法打开」。**实现**：`WebSocketCodec.h/.cpp`（`computeAcceptKey` 走 BCrypt/OpenSSL SHA-1 + `base64Encode`；`encodeFrame(opcode,payload,mask)` 掩码随机 4 字节、126/127 扩展长度；`tryDecodeFrame(buffer,frameOut,consumedOut)` 拒绝 RSV 置位、未知 opcode、非最小长度编码、控制帧分片或负载 >125、超 `1 MiB` 单帧硬上限，未收齐返回 `NeedMore`）；`AssistantWsHandshake.h/.cpp`（`parseUpgradeQuery` 解析 `node_id` 与 32 位十六进制 `client_nonce`；`serverRespond` 输出 `handshake_challenge` JSON，含 `protocol_version:1`、`server_nonce`、`server_mac` 与权威 `server_utc_ms`；`serverVerifyClientMac` 恒定时间校验；MAC 输入为 `"srv|"+server_id+"|"+client_id+"|"+client_nonce_16B+"|"+server_nonce_16B` 与 `"cli|"+client_id+"|"+server_id+"|"+server_nonce_16B+"|"+client_nonce_16B`，零墙钟）；`AssistantWsHub.h/.cpp`（`handleUpgrade(socketFd,req)` 写 101 后发挑战、仅接受带掩码 Text `handshake_auth`、校验失败发 Close 1008 断开、握手前任何非认证帧发 Close 1002 断开、成功后回 `handshake_ok` 并进入会话循环：客户端帧必须掩码、Close 回显、Ping→Pong、支持分片聚合、业务帧为 WS 二进制帧 `be64(seq) || ciphertext||tag(16)` 经 `AssistantAeadSession::decryptFrame`，解密/序号非法立刻 Close 1008 断开，回调 `MessageHandler`；`sendEncryptedToNode`/`broadcastEncrypted`/`getNodeConnectionSnapshots`/`setPairKeys`/`setUtcClockForTesting`；会话方向 `c2s`/`s2c`，`pairId = server_id + "-" + client_id`，nonce 前缀 `00000001`/`00000002`）；`HttpFacesServer.h/.cpp` 新增 `WsAssistantSessionHandler` 与 `setWsAssistantSessionHandler`，`/ws/assistant` 优先由会话处理器接管 socket（未安装时保持 A1-1 的响应处理器与 503 回退）；`windows.cmake`/`linux.cmake` 源清单加入三个新实现文件。**GREEN 实测**：Windows VS2022 Release `win_unit_tests --gtest_filter="AssistantWs.*"` **4/4 通过**（含卡外补充用例 `LoopbackHandshakeThenGracefulClose`）；回归过滤 `HttpFacesAuth.*:HttpFacesHost.*:ScopedTokenRegistry.*:AssistantCrypto.*:AssistantWs.*` **41/41 通过**，同次运行自定义 bool 套件 **157/157 通过**（既有 flake 本次未复现）；`win_local_service` 目标构建通过；WSL GCC 13.3 + OpenSSL 3.0.13 手工编译同一 `test_assistant_ws.cpp`（链接系统 OpenCV）**4/4 通过**；`python scripts/check-raii-violations.py` 与 `check-layer-deps.py` 均 0 违规；`docs-sync-audit --skip-links` high=0 / medium=0。**说明**：WSL 的 `ninja linux_local_service` 因 CMake 重配触发 OpenCV 整树重编，进行到 548/662（含新文件编译通过）后由本会话手动中断，Linux 运行验证改用手工 g++ 编译链接完成。**Allowlist 偏差 1**：`docs/plans/2026-12-06-assistant-terminal-phase1-plan.md`（本计划登记）。

---

## 5. Wave A2：笔记本状态持久化、4 类基础信息流、L0/L1 开放接缝与运维脚本

### Task A2-1: 待办逻辑版本号冲突副本引擎与通用卡片持久化存储

**Files (Allowlist):**
- Create: 服务目录新建 `AssistantStore.h`、`AssistantStore.cpp`
- Modify: 服务 `CMake`
- Test: 服务测试目录新建 `test_assistant_store.cpp`

**Interfaces:**
- Consumes: `vf_core::JsonLite`、`PinKdfEnvelope`（`Task A1-2`）
- Produces:
  - `struct TodoItem { std::string todoId; std::string title; std::string note; bool completed; bool deleted; uint64_t docRev; std::string lastWriter; bool isConflictCopy; };`
  - `struct FeedCardEnvelope { std::string cardId; std::string cardType; std::string source; std::string visibility; int priority; uint64_t docRev; int64_t issuedUtcMs; int ttlSec; std::string title; std::string summary; std::string payloadJson; };`
  - `struct LockPolicyConfig { std::vector<std::string> authorizedUserIds; std::vector<std::string> publicLockCardTypes; std::vector<std::string> mirrorWhitelistPackages; int autoLockIdleSec; double faceLockThreshold; };`
  - `class AssistantStore`：`upsertLocalTodo(...)`、`mergeRemoteTodo(remote, baseRev, conflictCopyOut)`（固定节点序 `laptop > node_a > node_b`，冲突克隆带 `[冲突副本] ` 前缀新条目）、`upsertCard(...)`、`listCards(includePrivate)`、`setRegularPin(env)`、`setEmergencyPin(env)`、`getPolicy()`、`setPolicy(...)`、`saveAtomic()` / `load()`

- [x] **Step 1: 写失败测试（RED）**
  - `MergeFastForwardUpdatesWithoutConflictCopy`
  - `ConcurrentConflictFollowsDeterministicNodeOrderAndCreatesConflictCopy`（`node_a` 与 `node_b` 同 `baseRev=3` 改同一 `todo_id`，`node_a` 胜出留原 ID 且 `docRev=5`，`node_b` 内容落入 `[冲突副本] ` 新条目；`laptop` vs `node_a` 时 `laptop` 胜出）
  - `UnknownCardTypePreservedAcrossAtomicReload`
  - `PinEnvelopesPersistWithoutPlaintextAndRejectVersionDowngrade`
- [x] **Step 2: 运行测试确认变红（FAIL）**
- [x] **Step 3: 最小实现 `AssistantStore`**
  - 原子写盘沿用“写 `.tmp` → flush → rename 替换”模式；锁屏默认 `publicLockCardTypes = {"weather", "holiday", "almanac"}`，`mirrorWhitelistPackages = {"ph.spacedesk.beta"}`（可配），`autoLockIdleSec = 300`。
- [x] **Step 4: 验证全绿（PASS）与提交草案**
  - 输出提交草案 `feat(service): 新增待办逻辑版本冲突副本合并引擎与助手持久化存储`。

> **2026-12-17 完成记录（A2-1）**：**RED 实测**：Windows VS2022 `win_unit_tests` 编译报 C1083「`vf_service/AssistantStore.h` 无法打开」。**实现**：新增 `AssistantStore.h/.cpp`——`TodoItem`/`FeedCardEnvelope`/`LockPolicyConfig` 与 `AssistantStore`（`upsertLocalTodo` 本地编辑 docRev 单调加一、空 todoId 生成 UUID；`mergeRemoteTodo(remote, baseRev, conflictCopyOut)`：未知 todoId 直接插入、`baseRev == local.docRev && remote.docRev > local.docRev` 无冲突快进、陈旧/base 快照不覆盖、并行分叉按固定节点序 `laptop > node_a > node_b` 选胜方且 `docRev = max + 1`、败方克隆为新 UUID 带 `[冲突副本] ` 前缀且 `isConflictCopy=true`；`upsertCard`/`listCards(includePrivate)` 原样保留未知 card_type，未知可见性按私有处理；`setRegularPin`/`setEmergencyPin` 校验 KDF 与 210,000 轮硬底线并拒绝版本降级且不落明文 PIN，`getRegularPin`/`getEmergencyPin`；`getPolicy`/`setPolicy` 默认公开卡片类型 `{"weather","holiday","almanac"}`、投屏白名单 `{"ph.spacedesk.beta"}`、`autoLockIdleSec=300`；`saveAtomic`/`load` 以 `JsonLite` 序列化为单一带版本号 JSON，写 `.tmp` → flush → `restrictFileOwnerOnly` → `replaceFileWriteThrough` 原子替换）。`windows.cmake`（`win_local_service` 与 `win_unit_tests` 源清单 + 测试文件）与 `linux.cmake` 加入 `AssistantStore.cpp`。**GREEN 实测**：Windows VS2022 Release `win_unit_tests --gtest_filter="AssistantStore.*"` **4/4 通过**（含自定义 bool 套件 157/157）；`win_local_service` 构建通过；WSL GCC 13.3 + OpenSSL 3.0.13 手工编译同一测试 **4/4 通过**；`python scripts/check-raii-violations.py` 与 `check-layer-deps.py` 均 0 违规；`docs-sync-audit --skip-links` high=0 / medium=0。**Allowlist 偏差 1**：`docs/plans/2026-12-06-assistant-terminal-phase1-plan.md`（本计划登记）。

---

### Task A2-2: Open-Meteo 天气定时适配器与年度节假日/调休静态表加载器

**Files (Allowlist):**
- Create: 服务目录新建 `WeatherFetcher.h`、`WeatherFetcher.cpp`、`HolidayTableLoader.h`、`HolidayTableLoader.cpp`；配置目录新建默认年度节假日样例表 `holidays_sample.json`
- Modify: 服务 `CMake`
- Test: 服务测试目录新建 `test_assistant_feeds.cpp`

**Interfaces:**
- Consumes: `FeedCardEnvelope`（`Task A2-1`）；`std::chrono::steady_clock`；既有 WinHTTP / libcurl RAII 客户端
- Produces:
  - `class WeatherFetcher`：构造注入可替换 `HttpGetFn`、`fetchOnce(lat, lon, cityLabel, cardOut, errOut)`、`monotonicAgeSec()`（网络失败保留最近缓存并正确累计单调老化秒数）
  - `class HolidayTableLoader`：`loadFromFile(path, errOut)`、`evaluateDate(int year, int month, int day)`（返回 `dayTag: workday|holiday|adjusted_workday`、`nextHolidayName`、`daysUntilNext`、`tableExpired: bool`）

- [x] **Step 1: 写失败测试（RED）**
  - `WeatherFetcherParsesOpenMeteoAndRetainsStaleCacheOnFailure`（使用 mock JSON 响应，验证零联网测试确定性通过，且二次失败后保留旧缓存并单调递增老化秒数）
  - `HolidayTableEvaluatesAdjustedWorkdayAndFlagsExpiredYear`（覆盖法定节假日、调休补班日、倒计时天数，以及跨入未配置年份时 `tableExpired == true` 不盲猜调休）
- [x] **Step 2: 运行测试确认变红（FAIL）**
- [x] **Step 3: 最小实现天气适配器与节假日表加载器**
- [x] **Step 4: 验证全绿（PASS）与提交草案**
  - 输出提交草案 `feat(service): 新增 Open-Meteo 天气抓取适配器与年度节假日调休加载器`。

> **2026-12-17 完成记录（A2-2）**：**RED 实测**：Windows VS2022 `win_unit_tests` 编译报 C1083「`vf_service/WeatherFetcher.h` 无法打开」。**实现**：新增 `WeatherFetcher.h/.cpp`——默认 `HttpGetFn` 走 WinHTTP（Windows `WinHttpHandleGuard` RAII）/ libcurl（Linux `CurlEasyGuard` RAII）10 秒超时、1 MiB 响应上限、仅 2xx 成功；`buildForecastUrl` 生成 Open-Meteo `current` + `hourly=precipitation_probability` 查询；`fetchOnce(lat, lon, cityLabel, cardOut, errOut)` 解析 `current.temperature_2m` 等字段（`precipitation_probability` 缺省回退 `hourly[0]`），天气码映射中文描述，生成 `FeedCardEnvelope`（`cardId=weather:<city>`、`cardType=weather`、`source=builtin.weather`、`visibility=public_lockscreen`、`priority=50`、`ttlSec=900`、`docRev` 每次成功递增、`issuedUtcMs` 为显示数据、`payloadJson` 为结构化 JSON）；失败保留最近成功缓存，`monotonicAgeSec()` 基于 `std::chrono::steady_clock` 单调累计（无缓存返回 -1，可用 `setMonotonicClockForTesting` 注入），另提供 `getCachedCard`。新增 `HolidayTableLoader.h/.cpp`——`loadFromFile(path, errOut)` 解析版本 1 JSON（`years."YYYY".holidays[{name,start,end}]` 与 `adjusted_workdays[{date,name}]`，严格校验日期与年份归属）；`evaluateDate(year,month,day)` 纯公历天数运算（`daysFromCivil`，零墙钟/时区）：调休补班优先 → 节假日区间 → 普通工作日，返回 `dayTag`、`dayName`、`nextHolidayName`、`daysUntilNext`（全表中年份 ≥ 当日且起始日 ≥ 当日的最近节假日），未配置年份返回 `tableExpired=true` 且 `nextHolidayName` 空、`daysUntilNext=-1`；另提供 `hasYear`/`coveredYears`。`config/holidays_sample.json` 新增 2026 年度样例表（含节假日与调休补班，标注为样例需按年核对）。`windows.cmake`（`win_local_service`、`win_unit_tests` 源清单 + 测试文件）与 `linux.cmake` 加入两个实现文件。**GREEN 实测**：Windows VS2022 Release `win_unit_tests --gtest_filter="AssistantFeeds.*"` **2/2 通过**（含 `RK_TEST_SOURCE_ROOT` 下样例表加载断言；同次自定义 bool 套件 157/157）；`win_local_service` 构建通过；WSL GCC 13.3 + libcurl 手工编译同一测试 **2/2 通过**；`python scripts/check-raii-violations.py` 与 `check-layer-deps.py` 均 0 违规；`docs-sync-audit --skip-links` high=0 / medium=0。**Allowlist 偏差 1**：`docs/plans/2026-12-06-assistant-terminal-phase1-plan.md`（本计划登记）。

---

### Task A2-3: 助手 REST API、L0 只读感知面（1A）、L1 受限写入面与 L2 硬隔离

**Files (Allowlist):**
- Create: 服务目录新建 `AssistantHttpHandlers.h`、`AssistantHttpHandlers.cpp`
- Modify: 服务目录既有 `JsonEndpointHandlers`、`HttpFacesServer`、`docs/windows-web-spa/openapi.yaml`、`CMake`
- Test: 服务测试目录新建 `test_assistant_http_api.cpp`；执行既有 `tests/scripts/openapi-mirror.test.js`

**Interfaces:**
- Consumes: `ScopedTokenRegistry`（`Task A1-1`）、`AssistantWsHub`（`Task A1-3`）、`AssistantStore`（`Task A2-1`）、`WeatherFetcher` & `HolidayTableLoader`（`Task A2-2`）、M3-2 `EncodedPreviewCache`（笔记本本地管线）
- Produces:
  - Admin (`AuthScope::Admin`): `GET/POST/DELETE /api/v1/assistant/tokens`、`PUT /api/v1/assistant/pin`（生成常规 PIN KDF 并向在线节点推送）、`GET/PUT /api/v1/assistant/policy`、`GET /api/v1/assistant/nodes`
  - L0 (`AuthScope::L0Read`): `GET /api/v1/vision/frame`（限频读取**笔记本本地** `EncodedPreviewCache` JPEG + 元数据，零 RK3288 中继）、`GET /api/v1/vision/events`（独立 L0 结构化视觉事件 + 三节点健康度，不碰 `/api/v1/faces` 语义）、`GET /api/v1/assistant/feed`、`GET /api/v1/assistant/todos`
  - L1 (`AuthScope::L1Write`): `POST /api/v1/assistant/cards`（必填 `source`、默认强制 `visibility="private_unlocked"`、写审计日志与配额检查）、`POST/PATCH/DELETE /api/v1/assistant/todos`、`POST /api/v1/assistant/nodes/{id}/lock`（单向远程上锁）
  - L2 绝对禁止：零暴露远程解锁、PIN 明文/摘要读取、模板导出或 PSK 读取端点

- [x] **Step 1: 写失败测试（RED）**
  - `L0TokenReadsLocalVisionFrameWithRateLimitAndForbiddenOnWriteOrAdmin`
  - `L1TokenWritesCardWithAuditAndDefaultPrivateVisibilityAndRemoteLockOnly`
  - `L2SensitiveUnlockAndSecretRoutesDoNotExist`（请求 `/api/v1/assistant/nodes/node_a/unlock`、`/api/v1/assistant/pin/export`、`/api/v1/assistant/psk` 恒返 `404`/`403`）
  - `OpenApiMirrorSemanticPinsRemainGreen`（`/api/v1/faces` 语义钉住不变）
- [x] **Step 2: 运行测试确认变红（FAIL）**
- [x] **Step 3: 最小实现 `AssistantHttpHandlers` 并同步 `docs/windows-web-spa/openapi.yaml`**
- [x] **Step 4: 验证全绿（PASS）与提交草案**
  - 跑通服务单测 + `node --test tests/scripts/openapi-mirror.test.js`；输出提交草案 `feat(service,api): 新增助手 REST API 与大模型 L0/L1/L2 能力开放契约`。

> **2026-12-17 完成记录（A2-3）**：**RED 实测**：Windows VS2022 `win_unit_tests` 编译报 C1083「`vf_service/AssistantHttpHandlers.h` 无法打开」。**实现**：新增 `AssistantHttpHandlers.h/.cpp`（`AssistantFrameRateLimiter` 基于 `steady_clock` 默认 1 秒间隔；Admin：`GET/POST/DELETE /api/v1/assistant/tokens`（签发明文仅返回一次、列表不含明文/摘要、吊销即刻生效并落盘）、`PUT /api/v1/assistant/pin`（210,000 轮 `derivePinEnvelope` 常规信封、版本降级 409、响应与审计不含 PIN 明文、向在线节点广播 `pin_update` 信封）、`GET/PUT /api/v1/assistant/policy`（默认值与校验、向节点广播 `policy_update`）、`GET /api/v1/assistant/nodes`（WS 枢纽连接快照）；L0：`GET /api/v1/vision/frame`（复用 `EncodedPreviewCache` JPEG + `X-Assistant-Frame-Source/Seq/Width/Height/Timestamp100ns` 元数据，超频 429 `rate_limited`，headless 503）、`GET /api/v1/vision/events`（检测框/置信度/接收态，不含 `personId`，附三节点健康度）、`GET /api/v1/assistant/feed`（公开卡片 + 天气缓存合并）、`GET /api/v1/assistant/todos`（默认过滤墓碑）；L1：`POST /api/v1/assistant/cards`（必填 `source`、默认强制 `private_unlocked`、`public_lockscreen` 需 `card_type` 在策略白名单、权限/大小/配额检查 `413`/`429`）、`POST/PATCH/DELETE /api/v1/assistant/todos`（逻辑版本号递增与墓碑）、`POST /api/v1/assistant/nodes/{id}/lock`（经 `AssistantWsHub::sendEncryptedToNode` 下发 `lock_command`，离线 404 `node_not_connected`）；全部 L1 操作写 `EventLogger` 审计记录（`source` / `action` / `result`）；L2 远程解锁、PIN 导出、PSK 读取等路由不注册）。`JsonEndpointHandlers.cpp` 调用 `registerAssistantHttpEndpoints(reg)` 并同步内嵌 OpenAPI（16 个新操作）；`docs/windows-web-spa/openapi.yaml` 同步新增同名 `METHOD path` 与 summary；`HttpFacesServer.h/.cpp` 新增 `setAssistantStore` / `setAssistantWsHub` / `setAssistantWeatherFetcher` 与内部 `AssistantFrameRateLimiter`，`handleApi` 填充 `EndpointContext` 助手依赖；`EndpointRegistry.h` 的 `EndpointContext` 新增上述可选指针字段；`windows.cmake`（`win_local_service` / `win_unit_tests` 源清单 + 测试文件）与 `linux.cmake` 加入 `AssistantHttpHandlers.cpp`。**GREEN 实测**：Windows VS2022 Release `win_unit_tests --gtest_filter="AssistantHttpApi.*"` **5/5 通过**（含卡外补充用例 `AdminManagesTokensPolicyPinAndNodes`；同次自定义 bool 套件 157/157）；`node --test tests/scripts/openapi-mirror.test.js` **4/4**、`security-policy-audit.test.js` 合计 **10/10**、`config-contract.test.js` **16/16**；`win_local_service` 构建通过；WSL GCC 13.3 + OpenSSL/libcurl + 系统 OpenCV 手工编译同一测试 **5/5 通过**；`python scripts/check-raii-violations.py` 与 `check-layer-deps.py` 均 0 违规；`docs-sync-audit --skip-links` high=0 / medium=0。**Allowlist 偏差 2**：`docs/plans/2026-12-06-assistant-terminal-phase1-plan.md`（本计划登记）与 `src/service/include/vf_service/EndpointRegistry.h`（`EndpointContext` 增字段以向处理器传递 `AssistantStore` / `ScopedTokenRegistry` / `AssistantWsHub` / `WeatherFetcher` / `EventLogger` / `AssistantFrameRateLimiter`，无法在不改动该头的前提下注入依赖）。

---

### Task A2-4: 三节点离线配对脚本与 ADB `:5555` 前置检查/逃生运维脚本

**Files (Allowlist):**
- Create: `scripts/` 下新建 `assistant_pair_nodes.py`、`assistant_adb_ops.py`；`tests/scripts/` 下新建 `test_assistant_ops_scripts.py`
- Modify: `scripts/README.md`

**Interfaces:**
- Consumes: Python 标准库 `secrets`、`hashlib.pbkdf2_hmac`、`json`、`subprocess`（显式 UTF-8，无第三方 pip 依赖）
- Produces:
  - `assistant_pair_nodes.py`：一次性生成 3 对 32-byte PSK（`K_laptop_A`、`K_laptop_B`、`K_A_B`）与高复杂度**最终保底离线 PIN**（PBKDF2-HMAC-SHA256 210,000 轮信封），分别输出笔记本 0600 配置文件与机 A/B 导入包（不入 Git，明文保底 PIN 仅终端一次性展示并提示离线抄录保管）
  - `assistant_adb_ops.py`：
    - `verify_adb_tcp_5555(runner, serial)`：核验 `getprop service.adb.tcp.port == 5555` 且目标 `:5555` 可达，未开启时**fail-closed 拒绝继续激活开机自启锁屏**；
    - `provision_device_owner(runner, serial)`：先跑 `:5555` 前置检查，通过后再生成/执行 `dpm set-device-owner` 与无障碍白名单开通命令；
    - `emergency_unlock(runner, serial)`：写入 `/data/local/tmp/vf_assistant_escape` 逃生标记并拉起退出 Kiosk 广播。

- [x] **Step 1: 写失败测试（RED）**
  - 在 `test_assistant_ops_scripts.py` 写入：
    - `test_pair_nodes_generates_distinct_psks_and_valid_emergency_pin_kdf`
    - `test_provision_fails_closed_when_adb_tcp_5555_disabled`
    - `test_emergency_unlock_writes_escape_marker_and_clears_lock`
    - `test_scripts_handle_chinese_output_under_ascii_locale`（强制 `PYTHONUTF8=0` / `LC_ALL=C` 验证中文标准流零编码异常）
- [x] **Step 2: 运行测试确认变红（FAIL）**
  - `python3 -m unittest discover -s tests/scripts -p "test_assistant_ops*"`
- [x] **Step 3: 最小实现两份 Python 脚本并更新 `scripts/README.md`**
- [x] **Step 4: 验证全绿（PASS）与提交草案**
  - 输出提交草案 `feat(scripts): 新增三节点配对与 ADB 5555 前置核验及逃生脚本`。

> **2026-12-17 完成记录（A2-4）**：**RED 实测**：`python -m unittest discover -s tests/scripts -p "test_assistant_ops*"` 报 `ModuleNotFoundError: No module named 'assistant_pair_nodes'`。**实现**：新增 `scripts/assistant_pair_nodes.py`（仅标准库 `secrets`/`hashlib.pbkdf2_hmac`/`json`：一次性生成 `laptop-node_a`、`laptop-node_b`、`node_a-node_b` 三对 32 字节不同 PSK 与 16 字符约 80 bit 最终保底离线 PIN，生成 16 字节盐 + 210,000 轮 PBKDF2-HMAC-SHA256（32 字节）信封；输出 `laptop_assistant_pairing.json` 与 `node_a_import.json` / `node_b_import.json`，每个文件以 `O_CREAT|O_EXCL` 与 `0600` 权限落盘，默认拒绝覆盖已存在文件（需显式 `--force`）；明文保底 PIN 仅终端一次性展示并提示离线抄录，任何输出文件均不含明文 PIN）；新增 `scripts/assistant_adb_ops.py`（`verify_adb_tcp_5555(runner, serial, tcp_probe=None)` 要求 `getprop service.adb.tcp.port == 5555` 且 `:5555` TCP 可达，不满足抛 `AdbPrecheckError` fail-closed；`provision_device_owner` 先跑前置检查，通过后才执行 `dpm set-device-owner` 与无障碍白名单 `settings put secure enabled_accessibility_services` / `accessibility_enabled 1`；`emergency_unlock` 先写 `/data/local/tmp/vf_assistant_escape` 成功后再 `am broadcast` 退出 Kiosk 动作 `com.example.rk3288_opencv.assistant.action.EXIT_KIOSK`，写标记失败不广播；CLI 提供 `verify`/`provision`/`emergency-unlock` 子命令与 `--serial`/`--adb`；两脚本启动时 `configure_stdio()` 强制 UTF-8 输出，ASCII/`LC_ALL=C`/`PYTHONIOENCODING=ascii` 下中文标准流零异常）；`scripts/README.md` 登记两份脚本职责与「产出物禁止入 Git」约束。**GREEN 实测**：`python -m unittest discover -s tests/scripts -p "test_assistant_ops*" -v` **4/4 通过**（Windows 本机；不访问真实设备，全部设备访问经 FakeRunner 替身）；`docs-sync-audit --skip-links` high=0 / medium=0。**Allowlist 偏差 1**：`docs/plans/2026-12-06-assistant-terminal-phase1-plan.md`（本计划登记）。

---

## 6. Wave A3：Android 隔离模块底座、无墙钟双机同步与传统电子黄历

### Task A3-1: Android 隔离模块总开关、单调时钟锚点与待办冲突副本合并内核

**Files (Allowlist):**
- Create: `src/java/com/example/rk3288_opencv/assistant/` 下新建 `AssistantModuleConfig.java`、`ElapsedRealtimeClock.java`、`MonotonicClockAnchor.java`、`AssistantTodoItem.java`、`AssistantTodoMergeEngine.java`、`AssistantLocalStore.java`
- Test: `tests/unit/java/com/example/rk3288_opencv/assistant/` 下新建 `MonotonicClockAnchorTest.java`、`AssistantTodoMergeEngineTest.java`

**Interfaces:**
- Consumes: Android `SystemClock.elapsedRealtime()`（经 `ElapsedRealtimeClock` 接口注入以便 JUnit 确定性测试）
- Produces:
  - `AssistantModuleConfig.isAssistantModeEnabled(Context)`（默认 `false`）
  - `MonotonicClockAnchor`：`updateFromLaptop(utcMs)`、`updateFromPeer(utcMs)`（仅当当前非 `LAPTOP` 有效锚点时采纳）、`currentDisplayUtcMs()`、`getSource()`（`LAPTOP` / `PEER_ESTIMATED` / `UNCALIBRATED`）、`hasValidCalendarDate()`
  - `AssistantTodoMergeEngine.merge(local, remote, baseRev, localNodeId)`（与 C++ `Task A2-1` 完全一致的 `laptop > node_a > node_b` + `[冲突副本] ` 语义）

- [x] **Step 1: 写失败测试（RED）**
  - `MonotonicClockAnchorTest`：`anchorIgnoresSystemWallClockRewindTo2017`、`peerAnchorDoesNotOverwriteLaptopAnchor`、`laptopAnchorOverwritesPeerAnchor`、`uncalibratedReturnsFalseForCalendarDate`
  - `AssistantTodoMergeEngineTest`：与 `Task A2-1` 同一组冲突向量逐字对齐
- [x] **Step 2: 运行 Gradle 单测确认变红（FAIL）**
  - `./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest --tests "com.example.rk3288_opencv.assistant.*"`
- [x] **Step 3: 最小实现上述 Java 类**
- [x] **Step 4: 验证全绿（PASS）与提交草案**
  - 输出提交草案 `feat(android): 新增助手隔离开关、单调时钟锚点与待办冲突合并内核`。

> **2026-12-17 完成记录（A3-1）**：**RED 实测**：Gradle `:app:testDebugUnitTest --tests "com.example.rk3288_opencv.assistant.*"` 编译失败（50 个错误，`MonotonicClockAnchor`/`AssistantTodoMergeEngine` 等 package 不存在）。**实现**：在 `src/java/com/example/rk3288_opencv/assistant/` 新增 6 个类——`ElapsedRealtimeClock`（函数式接口 `elapsedRealtimeMs()`，生产 `system()` 委托 `SystemClock.elapsedRealtime()`）；`MonotonicClockAnchor`（`Source{LAPTOP,PEER_ESTIMATED,UNCALIBRATED}`，`updateFromLaptop` 总覆盖、`updateFromPeer` 仅在无有效 LAPTOP 锚点时采纳、`currentDisplayUtcMs = anchorUtc + clamp(elapsedDelta)`、`hasValidCalendarDate` 要求已校准且不早于 2000-01-01；不引用任何系统墙钟 API）；`AssistantTodoItem`（与 C++ A2-1 字段对齐 + `copy()`）；`AssistantTodoMergeEngine.merge(local, remote, baseRev, localNodeId)`（快进 / 陈旧不覆盖 / 幂等重放 / `laptop > node_a > node_b` 并行冲突、胜方 `docRev = max+1`、败方新 UUID 克隆带 `[冲突副本] ` 前缀且 `isConflictCopy=true`、`docRev=1`）；`AssistantLocalStore`（待办单一文件 `VF_ASSISTANT_STORE_V1` 文本格式、`.tmp` → `fsync` → 重命名原子替换、`upsertLocal` 逻辑版本递增、`mergeRemote` 落内存并由 `save()` 落盘、损坏文件抛 `IOException`）；`AssistantModuleConfig`（`isAssistantModeEnabled(Context)` 读取 SharedPreferences 键 `assistant_mode_enabled`，默认关闭且任何异常 fail-closed 返回 false，另提供 `setAssistantModeEnabled`）。**GREEN 实测**：`--tests "com.example.rk3288_opencv.assistant.*"` **7/7 通过**（`MonotonicClockAnchorTest` 4 条 + `AssistantTodoMergeEngineTest` 3 条含本地存储重载）；全量 `:app:testDebugUnitTest` **436/436 通过**（42 个 testsuite，0 失败/0 跳过）；`docs-sync-audit --skip-links` high=0 / medium=0。**Allowlist 偏差 1**：`docs/plans/2026-12-06-assistant-terminal-phase1-plan.md`（本计划登记）。

---

### Task A3-2: Android AEAD 加密双向 WS 客户端/嵌入式服务端与 `.2`↔`.3` 离线故障转移

**Files (Allowlist):**
- Create: `src/java/com/example/rk3288_opencv/assistant/sync/` 下新建 `AssistantAeadCodec.java`、`AssistantWsProtocol.java`、`AssistantWsClient.java`、`AssistantEmbeddedWsServer.java`、`NodeSyncCoordinator.java`
- Test: `tests/unit/java/com/example/rk3288_opencv/assistant/sync/` 下新建 `AssistantAeadCodecTest.java`、`NodeSyncCoordinatorTest.java`

**Interfaces:**
- Consumes: `MonotonicClockAnchor`、`AssistantTodoMergeEngine`、`AssistantLocalStore`（`Task A3-1`）；`Task A1-2` 导出的跨语言确定性 AEAD 十六进制向量；Android Keystore / 加密存储包装器
- Produces:
  - `AssistantAeadCodec`（JCE `AES/GCM/NoPadding` + `HmacSHA256` + HKDF + 严格单调 64 位帧序号防重放，与 C++ `AssistantAeadSession` 字节级互通）
  - `NodeSyncCoordinator`：`start()`、`stop()`、`publishLocalTodoChange(todo)`、`getSyncState()`（笔记本 15s 单调心跳超时 → 自动 P2P 连对端 `.2`↔`.3` 仅同步待办与锚点中继；对端发来的 PIN/策略变更帧一律拒绝；笔记本恢复后切回并双向补差）

- [x] **Step 1: 写失败测试（RED）**
  - `AssistantAeadCodecTest`：`decryptsCppReferenceVectorExactMatch`、`rejectsReplayedOrOutOfOrderSeq`、`rejectsTamperedCiphertext`
  - `NodeSyncCoordinatorTest`：`failoverToPeerSyncsTodoAndRelaysAnchorWhenLaptopOffline`、`rejectsPinAndPolicyMutationFromPeerNode`、`reconnectsLaptopAndOverwritesPeerAnchor`
- [x] **Step 2: 运行 Gradle 单测确认变红（FAIL）**
- [x] **Step 3: 最小实现纯 Java RFC 6455 客户端/嵌入式服务端（或极简无重依赖库）与故障转移状态机**
  - 嵌入式服务端只绑定配置的内网地址/端口，单帧硬上限 `1 MiB`，零壁钟依赖。
- [x] **Step 4: 验证全绿（PASS）与提交草案**
  - 输出提交草案 `feat(android): 新增无墙钟加密双向 WS 客户端/服务端与双机离线同步`。

> **2026-12-17 完成记录（A3-2）**：**RED 实测**：Gradle `:app:testDebugUnitTest --tests "com.example.rk3288_opencv.assistant.sync.*"` 编译失败（88 个错误，`AssistantAeadCodec`/`AssistantWsProtocol`/`AssistantWsClient`/`AssistantEmbeddedWsServer`/`NodeSyncCoordinator` 不存在）。**实现**：在 `src/java/com/example/rk3288_opencv/assistant/sync/` 新增 5 个纯 Java 类（零 Android framework 依赖，兼容 API 21）——`AssistantAeadCodec`（JCE `HmacSHA256` + RFC 5869 HKDF + `AES/GCM/NoPadding`；`deriveAssistantSessionKeys` salt=`client_nonce||server_nonce`、info 串与 C++ A1-2 完全一致；`Session` 首帧 seq=1、`nonce=prefix4||be64(seq)`、`AAD=direction|pairId|seq`、`frame=ciphertext||tag(16)`、严格单调 `seq > lastRxSeq`、重放/乱序/篡改/错 AAD 抛 `AeadException` 且不推进接收序号）；`AssistantWsProtocol`（纯 Java RFC 6455 帧编解码：客户端掩码/服务端非掩码、126/127 扩展长度、控制帧约束、1 MiB 单帧硬上限、自实现 Base64/Hex、`computeAcceptKey`、`srv|`/`cli|` MAC 计算、握手 JSON 构造与提取、`be64(seq)||frame` 业务帧编解码；方向 `c2s`/`s2c`、nonce 前缀 `00000001`/`00000002`、`pairId=serverId+"-"+clientId` 与 C++ A1-3 完全一致）；`AssistantWsClient`（发起升级请求携带 `node_id`/`client_nonce`、校验 101 `Sec-WebSocket-Accept`、校验 `server_mac`、回发 `client_mac`、接收 `handshake_ok.server_utc_ms`、读线程解密回调业务 JSON、Ping/Pong/Close 处理）；`AssistantEmbeddedWsServer`（严格绑定配置的 `bindHost:port`，握手挑战/校验/`handshake_ok`，会话循环要求客户端帧带掩码，解密失败/协议错误关闭连接，`sendEncryptedToNode`、`ConnectionListener`、`disconnectClient`）；`NodeSyncCoordinator`（`start`/`stop`/`tick`/`publishLocalTodoChange`/`getSyncState`：优先笔记本长连，笔记本离线或 15 秒单调心跳超时（`HEARTBEAT_TIMEOUT_MS=15000`，基于注入 `ElapsedRealtimeClock`）自动故障转移至对端 P2P；连接建立即发送本地待办快照 `todo_upsert` 与 `anchor_relay`，接收方经 `AssistantLocalStore.mergeRemote` 与 `AssistantTodoMergeEngine` 合并；P2P 链路收到 `pin_update`/`policy_update` 一律拒绝并记录安全告警 `rejected_<type>_from_<node>`，不更新控制状态；笔记本恢复后切回、关闭 P2P 链路、以 `server_utc_ms` 覆盖邻机锚点并双向补差）。**GREEN 实测**：`--tests "com.example.rk3288_opencv.assistant.sync.*"` **7/7 通过**（`AssistantAeadCodecTest` 3 条：Java 加密结果与 C++ 固定向量 `93286a94…5dd1d030` 逐字节一致、Java 解密 C++ 固定向量明文一致；`NodeSyncCoordinatorTest` 4 条含卡外补充 `laptopHeartbeatTimeoutIsMeasuredOnMonotonicClock`）；全量 `:app:testDebugUnitTest` **443/443 通过**（44 个 testsuite，0 失败/0 跳过）；`docs-sync-audit --skip-links` high=0 / medium=0。**Allowlist 偏差 1**：`docs/plans/2026-12-06-assistant-terminal-phase1-plan.md`（本计划登记）。

---

### Task A3-3: 完整传统电子黄历引擎（MIT `tyme4j`/`lunar-java`）与 4 类基础卡片视图模型

**Files (Allowlist):**
- Modify: `app/build.gradle`（仅新增 MIT 历法库依赖，不改既有 OpenCV/ncnn/ABI 逻辑）、`docs/security/supply-chain-ledger.md`
- Create: `src/java/com/example/rk3288_opencv/assistant/feed/` 下新建 `TraditionalAlmanacSnapshot.java`、`TraditionalAlmanacProvider.java`、`AssistantFeedCard.java`、`FeedCardViewModel.java`
- Test: `tests/unit/java/com/example/rk3288_opencv/assistant/feed/` 下新建 `TraditionalAlmanacProviderTest.java`、`FeedCardViewModelTest.java`

**Interfaces:**
- Consumes: `MonotonicClockAnchor`（`Task A3-1`）、`AssistantLocalStore`（`Task A3-1`）
- Produces:
  - `TraditionalAlmanacSnapshot`（字段：`solarDate`、`lunarDate`、`ganZhiYear/Month/Day/Hour`、`zodiac`、`solarTerm`、`recommends` 宜、`avoids` 忌、`twelveHourFortune` 十二时辰吉凶、`chongSha` 冲煞、`auspiciousDirections` 喜/福/财/贵神方位、`dutyStar` 建除十二值星、`twentyEightStar` 二十八星宿、`fetalGod` 胎神方位、`pengZuTaboo` 彭祖百忌、`calibrationRequired`）
  - `TraditionalAlmanacProvider.compute(MonotonicClockAnchor)`（严禁调用 `new Date()` 或 `Calendar.getInstance()` 读墙钟；无有效锚点时返回 `calibrationRequired = true`）
  - `FeedCardViewModel.buildLockedCards()` / `buildUnlockedCards()`（严格按 `visibility` 过滤，未知 `card_type` 退化为通用标题/摘要/键值卡片）

- [x] **Step 1: 写失败测试（RED）**
  - `TraditionalAlmanacProviderTest`：`computesCompleteTraditionalFieldsForKnownDate`（断言农历、干支、宜忌、十二时辰吉凶、冲煞、吉神方位、彭祖百忌全非空且准确）、`returnsCalibrationRequiredWhenAnchorUncalibrated`
  - `FeedCardViewModelTest`：`lockedModeHidesPrivateTodoAndPrivateL1Cards`、`unknownCardTypeRendersGenericFallbackCard`、`weatherFreshnessUsesMonotonicElapsedOnly`
- [x] **Step 2: 运行 Gradle 单测确认变红（FAIL）**
- [x] **Step 3: 接入 MIT `cn.6tail:tyme4j`（若 API 25 脱糖受阻则用 `cn.6tail:lunar`）并实现 Provider 与 ViewModel，同步登记供应链账本**
- [x] **Step 4: 验证全绿（PASS）与提交草案**
  - 确认 `:app:testDebugUnitTest` 与 `checkApkFaceModels` 均 PASS；输出提交草案 `feat(android): 接入 MIT 传统黄历库并实现 4 类基础卡片与通用信封视图模型`。

> **2026-12-18 完成记录（A3-3）**：**RED 实测**：Gradle `:app:testDebugUnitTest --tests "com.example.rk3288_opencv.assistant.feed.*"` 编译失败（41 个错误，`TraditionalAlmanacProvider` / `FeedCardViewModel` 等不存在）。**依赖接入**：`app/build.gradle` 新增 `implementation 'cn.6tail:tyme4j:1.5.5'`（MIT，纯 Java 零传递依赖，兼容 API 21，未改动既有 OpenCV/ncnn/ABI 配置）；`docs/security/supply-chain-ledger.md` 登记 tyme4j 行（来源 Maven Central、版本 1.5.5、MIT、jar SHA-256 `422f54cfc23ed5a0383124c7cc9ab3b4265972e9e55bedb7bb76d05ce3032f83`、发布渠道与本地状态），并将既有 MiniFASNet 候选行的摘要状态 `[未入库]` 订正为账本测试允许的 `[未随附]`（修复该行长期未过 `supply-chain-ledger.test.js` 的既有问题）。**实现**：在 `src/java/com/example/rk3288_opencv/assistant/feed/` 新增 4 个类——`TraditionalAlmanacSnapshot`（规格 §7.1 全字段：`solarDate`、`lunarDate`、`ganZhiYear/Month/Day/Hour`、`zodiac`、`solarTerm`、`recommends`、`avoids`、`twelveHourFortune`、`chongSha`、`auspiciousDirections`、`dutyStar`、`twentyEightStar`（含吉凶扩展）、`fetalGod`、`pengZuTaboo`、`calibrationRequired`）；`TraditionalAlmanacProvider.compute(anchor)`（零墙钟：显示 UTC 毫秒经纯公历 `civilFromDays` 换算为年月日时，再经 tyme4j `SolarTime` / `LunarHour` / `SixtyCycleHour` / `SixtyCycleDay` 计算；2026-02-17T12:00:00Z 实测 `2026-02-17` / `农历丙午年正月初一` / 丙午 庚寅 壬戌 丙午 / 马 / 立春 / 宜 祭祀、破土 / 忌 嫁娶、入宅 / 十二时辰 `子时 凶(天牢/黑道)`…`午时 凶(天刑/黑道)`…`亥时 吉(玉堂/黄道)` / `冲龙煞北` / 喜神南、福神西北、财神南、贵神（阳贵）东 / 值星 成 / 二十八宿 室(吉) / 胎神 `仓库栖 外东南` / 彭祖百忌 `壬不泱水更难提防 戌不吃犬作怪上床`；源码不含 `new Date(`、`Calendar.getInstance`、`System.currentTimeMillis`；锚点未校准返回 `calibrationRequired=true` 且各列表为空）；`AssistantFeedCard`（通用卡片信封字段）；`FeedCardViewModel`（`buildLockedCards()` 严格仅保留 `public_lockscreen`，隐藏私有待办与私有 L1 卡片；`buildUnlockedCards()` 含全部卡片与未删除待办；未知 `card_type` 退化为通用标题/摘要/键值卡片 `genericFallback=true`；天气新鲜度仅用注入 `ElapsedRealtimeClock` 与接收时刻单调差，`issuedUtcMs` 墙钟字段不参与判断，超 `ttlSec` 标记 `freshnessStale` 并输出「数据过期（更新于 X 分钟前）」；另含黄历卡片与待办卡片构建）。**GREEN 实测**：`--tests "com.example.rk3288_opencv.assistant.feed.*"` **5/5 通过**（`TraditionalAlmanacProviderTest` 2 条 + `FeedCardViewModelTest` 3 条）；全量 `:app:testDebugUnitTest` **448/448 通过**（46 个 testsuite，0 失败/0 跳过）；`:app:checkApkFaceModels` **PASS**（APK 内无 `assets/face_models` 条目）；`node --test tests/scripts/supply-chain-ledger.test.js` **8/8 通过**；`docs-sync-audit --skip-links` high=0 / medium=0。**Allowlist 偏差 1**：`docs/plans/2026-12-06-assistant-terminal-phase1-plan.md`（本计划登记）。

---

## 7. Wave A4：高控制力自研设备锁、开机自启与 1920×1080 双态界面

### Task A4-1: 双级离线慢哈希 PIN、2A 人脸识别窗口与 D11 设备锁状态机

**Files (Allowlist):**
- Create: `src/java/com/example/rk3288_opencv/assistant/lock/` 下新建 `OfflinePinVerifier.java`、`FaceUnlockGate.java`、`DeviceLockState.java`、`DeviceLockStateMachine.java`、`AuthCapabilitySelfCheck.java`
- Test: `tests/unit/java/com/example/rk3288_opencv/assistant/lock/` 下新建 `OfflinePinVerifierTest.java`、`FaceUnlockGateTest.java`、`DeviceLockStateMachineTest.java`

**Interfaces:**
- Consumes: `ElapsedRealtimeClock`（`Task A3-1`）、M4-5 `CameraForegroundService` 识别事件回调（只读 `userId`、`similarity`、`eventType`）
- Produces:
  - `OfflinePinVerifier`：`verifyRegularPin(char[] pin)`、`verifyEmergencyFallbackPin(char[] pin)`（PBKDF2-HMAC-SHA256 ≥ 210,000 轮常量时间比对；输入 `char[]` 用后 `Arrays.fill('\0')`；常规与保底各自独立单调时钟退避计数；保底 PIN 解锁发审计事件）
  - `FaceUnlockGate`：`openRecognitionWindow()`（开启 10s 窗口）、`onRecognitionEvent(userId, score, isAuthFail)`（校验 `authorizedUserIds` 白名单 + 独立更高安全阈值；单次 10s 窗口最多只计 1 次失败；5 次失败后单调指数退避 15s → 30s → 60s → 300s）
  - `DeviceLockStateMachine`：状态 `LOCKED` / `UNLOCKED_ASSISTANT` / `UNLOCKED_BACKGROUND` / `UNLOCKED_MIRROR_WHITELIST`；解锁即通知停采；单调计时距 5 分钟超时前 15 秒触发 `CameraWakeCallback` 复核一次授权机主是否在座；`spacedesk` 白名单前台时暂停计时且不唤醒相机
  - `AuthCapabilitySelfCheck`：按 `AccelerationContract` 输出 `requested/effective/evidence/reason`（指纹固定报 `build_disabled`）

- [x] **Step 1: 写失败测试（RED）**
  - `OfflinePinVerifierTest`：`regularPinBackoffUsesMonotonicClockAndDoesNotBlockEmergencyPin`、`emergencyPinEmitsAuditEventAndWipesCharBuffer`、`pinVerificationWorksWhenWallClockIs2017`
  - `FaceUnlockGateTest`：`nonWhitelistedEnrolledUserCannotUnlock`、`eightRapidAuthFailCallbacksInOneWindowCountAsSingleFailure`、`strictThresholdRejectsLowScoreMatch`
  - `DeviceLockStateMachineTest`：`unlockStopsCameraAndPreTimeout15sCheckRenewsWhenOwnerPresent`、`spacedeskForegroundPausesAutoLockTimer`、`remoteLockCommandForcesLockedImmediately`
- [x] **Step 2: 运行 Gradle 单测确认变红（FAIL）**
- [x] **Step 3: 最小实现上述 5 个纯 Java 类（零 `src/cpp` 改动）**
- [x] **Step 4: 验证全绿（PASS）与提交草案**
  - 输出提交草案 `feat(android): 新增双级离线慢哈希 PIN、2A 扫脸窗口与 D11 设备锁状态机`。

> **2026-12-18 完成记录（A4-1）**：**RED 实测**：Gradle `:app:testDebugUnitTest --tests "com.example.rk3288_opencv.assistant.lock.*"` 编译失败（78 个错误，5 个目标类均不存在）。**实现**：在 `src/java/com/example/rk3288_opencv/assistant/lock/` 新增 5 个纯 Java 类（零 `src/cpp` 改动、零新依赖）——`OfflinePinVerifier`（纯 JCE `Mac` 手写 PBKDF2-HMAC-SHA256，兼容 Android API 21/25；常量 `MIN_PBKDF2_ITERATIONS=210000` 硬底线；`PinEnvelope` 字段与 C++ `PinKdfEnvelope`/配对脚本 JSON 对齐并支持 Base64 解码与 `derive`；常规与保底通道各自独立失败计数与单调指数退避 15s→30s→60s→300s / 60s→120s→300s→600s；常规退避不阻塞保底 PIN；校验参数 `char[]` 与派生缓冲用后清零、常量时间比对；保底 PIN 每次使用写入 `AuditSink` 事件；提供 `updateRegularEnvelope` 高版本覆盖常规信封并重置计数）、`FaceUnlockGate`（10s 识别窗口、`authorizedUserIds` 白名单 + 独立严格阈值 0.85、单次窗口最多计 1 次失败、5 次失败触发 15s→30s→60s→300s 单调退避、退避期间拒绝开窗/事件）、`DeviceLockState` 枚举（`LOCKED`/`UNLOCKED_ASSISTANT`/`UNLOCKED_BACKGROUND`/`UNLOCKED_MIRROR_WHITELIST`）、`DeviceLockStateMachine`（解锁即 `onStopCamera`；5 分钟单调无操作超时，前 15 秒调用 `CameraWakeCallback.onPresenceCheck()` 复核一次，命中则重置计时并立即停采，未命中/超时立即回锁；`spacedesk` 白名单前台暂停计时且不唤醒相机，切离后恢复完整计时；`onRemoteLockCommand` 任意状态立即锁定）、`AuthCapabilitySelfCheck`（沿用 `AccelerationContract` 的 `requested/effective/evidence/reason` + `ACCEL_SELF_CHECK` 行格式；指纹固定 `build_disabled`；人脸/常规 PIN/保底 PIN 如实报告配置状态）。所有锁类源码经测试扫描确认不含 `System.currentTimeMillis`/`currentTimeMillis`/`new Date(`/`Calendar.getInstance`。**GREEN 实测**：lock 过滤 **12/12 通过**（`OfflinePinVerifierTest` 5 含跨语言 PBKDF2 固定向量与 Base64 信封互通、`FaceUnlockGateTest` 4、`DeviceLockStateMachineTest` 3）；全量 `:app:testDebugUnitTest` **460/460 通过**（49 个 testsuite，0 失败/0 跳过）。**Allowlist 偏差 1**：`docs/plans/2026-12-06-assistant-terminal-phase1-plan.md`（本计划登记）。

---

### Task A4-2: Device Owner + Lock Task、无障碍防逃逸、3A `BootReceiver` 与逃生门禁

**Files (Allowlist):**
- Create: `src/java/com/example/rk3288_opencv/assistant/lock/` 下新建 `AssistantDeviceAdminReceiver.java`、`KioskLockController.java`、`AssistantLockAccessibilityService.java`、`AssistantBootReceiver.java`；`app/src/main/res/xml/` 下新建 `assistant_device_admin.xml`、`assistant_accessibility_config.xml`
- Modify: `app/src/main/AndroidManifest.xml`（注册 Receiver / Service 与 `RECEIVE_BOOT_COMPLETED`）、`tests/scripts/android-boundary-contract.test.js`
- Test: `tests/unit/java/com/example/rk3288_opencv/assistant/lock/` 下新建 `KioskLockControllerTest.java`、`AssistantBootReceiverTest.java`

**Interfaces:**
- Consumes: `DeviceLockStateMachine`（`Task A4-1`）、`AssistantModuleConfig`（`Task A3-1`）
- Produces:
  - `KioskLockController`：`enterLockedKiosk(activity)`（若为 Device Owner 则 `setLockTaskPackages` + `startLockTask()` + 隐藏系统栏；否则降级为无障碍强拉回模式并记录原因）、`exitLockedKiosk(activity)`（`stopLockTask()` 完整释放回工控机原有桌面与应用列表）
  - `AssistantLockAccessibilityService`：监听 `TYPE_WINDOW_STATE_CHANGED`（锁定态发现非本 App 前台立刻拉回锁屏页；解锁后台态识别 `spacedesk` 白名单包名与用户交互心跳）
  - `AssistantBootReceiver`：仅当 `assistant_mode_enabled == true` 且 `/data/local/tmp/vf_assistant_escape` 不存在时，拉起 `AssistantLockActivity` 进入 `LOCKED`（绝不修改 ADB `:5555` 或网络配置）

- [x] **Step 1: 写失败测试（RED）**
  - `KioskLockControllerTest`：`deviceOwnerCallsStartAndStopLockTask`、`nonDeviceOwnerFallsBackToAccessibilityModeWithoutCrash`
  - `AssistantBootReceiverTest`：`bootEntersLockedWhenEnabledAndNoEscapeFile`、`bootSkipsLockWhenEscapeFilePresent`、`bootDoesNothingWhenAssistantModeDisabled`
  - 更新 `tests/scripts/android-boundary-contract.test.js` 显式断言 `RECEIVE_BOOT_COMPLETED`、DeviceAdminReceiver 与 AccessibilityService 声明且依然禁止 `QUERY_ALL_PACKAGES`
- [x] **Step 2: 运行测试确认变红（FAIL）**
- [x] **Step 3: 最小实现上述 Android 系统组件与 Manifest 声明**
- [x] **Step 4: 验证全绿（PASS）与提交草案**
  - 运行 `./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest :app:lintDebug` 与 `node --test tests/scripts/android-boundary-contract.test.js`；输出提交草案 `feat(android): 接入 Device Owner LockTask、无障碍防逃逸与 3A 开机自启锁屏`。

> **2026-12-18 完成记录（A4-2）**：**RED 实测**：`node --test tests/scripts/android-boundary-contract.test.js` 新增断言失败（Manifest 缺 `RECEIVE_BOOT_COMPLETED`/设备管理器/无障碍/开机接收器声明）；Gradle `:app:testDebugUnitTest --tests "com.example.rk3288_opencv.assistant.lock.*"` 编译失败（`KioskLockController`/`AssistantBootReceiver` 不存在）。**实现**：在 `src/java/com/example/rk3288_opencv/assistant/lock/` 新增 4 个 Android 组件——`AssistantDeviceAdminReceiver`（DeviceAdminReceiver，启用/停用日志，禁用提示）；`KioskLockController`（与框架解耦的 `Host` 接口 + `ActivityHost` 生产实现：Device Owner 走 `setLockTaskPackages` + `startLockTask()` + 隐藏系统栏；非 Device Owner 不崩溃，记录原因并降级无障碍强拉回模式；`exitLockedKiosk` 恢复系统栏并 `stopLockTask()` 完整释放；维护锁屏活动标记供无障碍服务判断）；`AssistantLockAccessibilityService`（仅监听 `TYPE_WINDOW_STATE_CHANGED`、不读窗口内容；锁定态前台非本 App 立即显式拉起锁屏页；解锁后台态识别 `spacedesk`（`ph.spacedesk.beta`）白名单并可通过 `ForegroundListener` 转发前台包名）；`AssistantBootReceiver`（仅 `BOOT_COMPLETED`、`AssistantModuleConfig.isAssistantModeEnabled` 为 true 且 `/data/local/tmp/vf_assistant_escape` 不存在时拉起锁屏 Activity；源码不含触碰 ADB 调试端口/su/网络配置逻辑）。新增 `app/src/main/res/xml/assistant_device_admin.xml` 与 `assistant_accessibility_config.xml`；`app/src/main/AndroidManifest.xml` 新增 `RECEIVE_BOOT_COMPLETED` 权限并注册 DeviceAdminReceiver（`BIND_DEVICE_ADMIN`）、BootReceiver（`BOOT_COMPLETED`）、AccessibilityService（`BIND_ACCESSIBILITY_SERVICE`、`typeWindowStateChanged`），未引入 `QUERY_ALL_PACKAGES`；`tests/scripts/android-boundary-contract.test.js` 新增显式契约断言。**GREEN 实测**：lock 过滤 **17/17 通过**（新增 `KioskLockControllerTest` 2 条 + `AssistantBootReceiverTest` 3 条）；全量 `:app:testDebugUnitTest` **465/465 通过**（51 个 testsuite，0 失败/0 跳过）；`:app:lintDebug` **BUILD SUCCESSFUL**（0 error，190 warning）；`android-boundary-contract.test.js` **5/5 通过**；`docs-sync-audit --skip-links` high=0 / medium=0。**Allowlist 偏差 3**：① `docs/plans/2026-12-06-assistant-terminal-phase1-plan.md`（本计划登记）；② `src/java/com/example/rk3288_opencv/assistant/sync/AssistantEmbeddedWsServer.java` 与 ③ `src/java/com/example/rk3288_opencv/assistant/sync/NodeSyncCoordinator.java`——首次运行 `:app:lintDebug` 暴露出 A3-2 既有 3 个 NewApi 错误（`java.util.function.LongSupplier#getAsLong` 需 API 24+、`Map#remove(k,v)` 默认方法需 API 24+，而 `minSdk=21` 且未启用脱糖，阻塞本卡要求的 lint 门禁），做最小 API 21 兼容修复：新增自定义函数接口 `AssistantEmbeddedWsServer.MillisSupplier`（`getMillis()`）替换 `LongSupplier`（调用方 lambda/方法引用目标类型自动兼容，测试无需改动），连接表字段静态类型改为 `ConcurrentHashMap` 以调用 API 1 的 `remove(k,v)`；未改变任何协议语义。

---

### Task A4-3: Android 1920×1080 横屏锁定态 / 解锁态双态界面与模块总开关入口

**Files (Allowlist):**
- Create: `src/java/com/example/rk3288_opencv/assistant/ui/` 下新建 `AssistantUiPresenter.java`、`AssistantLockActivity.java`、`AssistantHomeActivity.java`；`app/src/main/res/layout/` 下新建 `activity_assistant_lock.xml`、`activity_assistant_home.xml`、`dialog_almanac_detail.xml`
- Modify: `app/src/main/AndroidManifest.xml`（注册两个 Activity）、`src/java/com/example/rk3288_opencv/MainActivity.java`（仅新增“桌面助手模块开关与入口”，默认关闭时原流程零变化）
- Test: `tests/unit/java/com/example/rk3288_opencv/assistant/ui/` 下新建 `AssistantUiPresenterTest.java`

**Interfaces:**
- Consumes: `FeedCardViewModel`（`Task A3-3`）、`NodeSyncCoordinator`（`Task A3-2`）、`DeviceLockStateMachine` & `KioskLockController`（`Task A4-1`/`A4-2`）
- Produces:
  - `AssistantLockActivity`：1920×1080 左栏时间/锚点状态/节假日/天气，右栏传统黄历摘要，底栏“点击开启 10s 人脸解锁” + 常规 PIN / 保底 PIN 键盘（零私人待办展示）
  - `AssistantHomeActivity`：左栏基础卡片 + 可展开完整传统黄历弹窗，右栏待办增删改勾与 `[冲突副本]` 标签 + 扩展卡片区，底栏 `[一键锁屏]`、`[切后台/原桌面]`（调用 `moveTaskToBack(true)`）、`[投屏 spacedesk]`、`[同步状态]`、`[视觉设置]`

- [x] **Step 1: 写失败测试（RED）**
  - `AssistantUiPresenterTest`：`lockedStateNeverExposesPrivateTodos`、`uncalibratedClockShowsWaitBannerAndPausesAlmanac`、`conflictCopyTodoDisplaysDistinctBadge`、`disabledAssistantModeKeepsLegacyMainFlow`
- [x] **Step 2: 运行 Gradle 单测确认变红（FAIL）**
- [x] **Step 3: 最小实现 Presenter、两个 1920×1080 横屏 Activity 与默认关闭的总开关入口**
- [x] **Step 4: 验证全绿（PASS）与提交草案**
  - 运行 `./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:assembleDebug :app:testDebugUnitTest :app:lintDebug`（验证 `checkApkFaceModels` 仍通过）；输出提交草案 `feat(android): 新增 1920x1080 桌面助手锁定/解锁双态横屏界面`。

> **2026-12-19 完成记录（A4-3）**：**RED 实测**：Gradle `:app:testDebugUnitTest --tests "com.example.rk3288_opencv.assistant.ui.*"` 编译失败（22 个错误，`AssistantUiPresenter` 等目标类不存在）。**实现**：在 `src/java/com/example/rk3288_opencv/assistant/ui/` 新增 3 个类——`AssistantUiPresenter`（纯 Java：`buildLockUiState()` 二次过滤仅保留 `public_lockscreen` 且排除 `todo`/私有卡片，展示时间/日期/时间来源/天气/节假日/黄历摘要；无有效锚点时输出 `WAIT_BANNER`「时间待校准」与 `ALMANAC_PAUSED_TEXT`「时间待校准，暂停翻日」，`HomeUiState.almanacPaused=true` 且无任何虚构黄历条目；`buildHomeUiState()` 生成待办行 `TodoRow`，对 `isConflictCopy` 或 `[冲突副本]` 前缀标题给出独立 `冲突副本` 徽标；有锚点时输出完整传统黄历 13 行详情；`shouldLaunchAssistant(false)=false`；显示时间经纯公历 UTC+8 换算，零系统墙钟 API）；`AssistantLockActivity`（1920×1080 横屏锁定态：`enterLockedKiosk(this)`、锚点/离线慢哈希 PIN 信封从 `assistant_runtime` SharedPreferences 读取、`FaceUnlockGate` 10s 窗口、常规/保底 `OfflinePinVerifier` 两级解锁、解锁成功 `exitLockedKiosk` + 启动 Home；全程不调用 `buildUnlockedCards`/`listTodos`）；`AssistantHomeActivity`（解锁态：公开/扩展卡片、完整黄历 `AlertDialog` 弹窗、待办增（+新增）删（删除）改（长按标题弹窗编辑）勾（CheckBox）、`[冲突副本]` 红底徽标、底栏一键锁屏/`moveTaskToBack(true)` 切后台/投屏 `spacedesk`/同步状态（消费可选 `NodeSyncCoordinator.getSyncState()`/`getLastSyncElapsedMs()` 与 `publishLocalTodoChange`）/视觉设置回 `MainActivity`、注册无障碍 `ForegroundListener` 驱动锁状态机与无操作计时）。新增 `app/src/main/res/layout/activity_assistant_lock.xml`、`activity_assistant_home.xml`、`dialog_almanac_detail.xml`；`app/src/main/AndroidManifest.xml` 注册两个 `screenOrientation="landscape"` 的 Activity；`MainActivity.java` 仅在设置面板末尾以独立 `bindAssistantModuleEntry()` 追加“桌面助手模块”默认关闭开关与“进入桌面助手”入口（绑定顺序位于既有 `bindMainScreen`/`bindBackgroundPrivacyControls` 之后，关闭时强制拦截不启动且原流程零变化）。**GREEN 实测**：`assistant.ui.*` **4/4 通过**；全量 `:app:testDebugUnitTest` **469/469 通过**（52 个 testsuite，0 失败/0 跳过）；`:app:assembleDebug` BUILD SUCCESSFUL（产出 `app-debug.apk`）；`:app:lintDebug` **0 error**；`:app:checkApkFaceModels` **OK**（APK 内无 `assets/face_models` 条目）；`docs-sync-audit --skip-links` high=0 / medium=0。**Allowlist 偏差 1**：`docs/plans/2026-12-06-assistant-terminal-phase1-plan.md`（本计划登记）。

---

## 8. Wave A5：笔记本 Web SPA 管理页、跨端联调验收与真机清单

### Task A5-1: Web SPA 懒加载「桌面助手（`#/assistant`）」管理页

**Files (Allowlist):**
- Create: `web/src/app/pages/` 下新建 `AssistantPage.tsx` 及子面板（待办、锁屏策略/授权白名单/PIN 轮换、L0/L1 Token 签发吊销、三节点在线状态）；`web/src/app/pages/__tests__/` 下新建 `AssistantPage.test.tsx`；Cypress 测试目录新建 `assistant.cy.ts`
- Modify: `web/src/App.tsx`（`React.lazy` 懒加载路由）、`web/src/app/ui/MainLayout.tsx`（新增侧栏入口）、i18n 词典文件、M2 迁移后的生产 webroot 目录（Windows PowerShell 构建生成）

**Interfaces:**
- Consumes: `Task A2-3` 的 `/api/v1/assistant/*` REST API
- Produces: `#/assistant` 懒加载路由页，支持管理待办、查看三节点同步/锁屏状态、配置锁屏公开卡片与授权解锁 `userId` 白名单、设置/轮换常规 PIN（绝不回显明文）、按消费方签发与吊销 L0/L1 Token

- [x] **Step 1: 写失败测试（RED）**
  - 在 `AssistantPage.test.tsx` 写入：渲染三节点状态卡片、新增/勾选待办、触发 PIN 轮换后清空输入框不回显明文、签发/吊销 L0/L1 Token 交互。
- [x] **Step 2: 在 Windows PowerShell 运行 Vitest 确认变红（FAIL）**
  - `pnpm -C web test -- AssistantPage`
- [x] **Step 3: 最小实现 `AssistantPage.tsx`（强制 `React.lazy` 分包，禁止顶层静态导入）并补齐双语 i18n 与 Cypress 用例**
- [x] **Step 4: 在 Windows PowerShell 验证全绿（PASS）与预算红线**
  - 依次运行：`pnpm -C web lint`、`pnpm -C web test`、`pnpm -C web build`、`pnpm -C web bundle:check`（**必须 ≤ `700 KB`**）、`scripts/run-web-e2e.ps1`；确认 webroot 差异干净后输出提交草案 `feat(web): 新增懒加载桌面助手管理页（待办/锁屏策略/PIN/L0-L1 Token）`。

> **2026-12-19 完成记录（A5-1）**：**RED 实测**：Windows PowerShell 下 `pnpm -C web test -- AssistantPage` 失败（`Cannot find module '/src/app/pages/AssistantPage'`）。**实现**：在 `web/src/app/pages/` 新建 `AssistantPage.tsx`（纯编排页）与 4 个子面板——`AssistantNodesPanel.tsx`（laptop/node_a/node_b 三节点在线状态卡片、握手与收发序号、加载失败重试）、`AssistantTodosPanel.tsx`（列表/新增/勾选完成/逻辑删除、[冲突副本] 标签、空态与校验）、`AssistantPolicyPanel.tsx`（授权 unlocked userId 白名单、可上锁屏卡片类型、投屏白名单包名、无操作回锁秒数、锁屏人脸阈值保存，常规 PIN 轮换在提交瞬间清空输入框且不回显明文）、`AssistantTokensPanel.tsx`（签发 L0 只读 / L1 读写 Token，明文仅在本次结果区显示一次，按 token_id 吊销）；配套 `AssistantApi.ts` 封装 Task A2-3 `/api/v1/assistant/*` REST（`fetchJson` 统一鉴权/超时/错误归一）。`web/src/App.tsx` 以 `React.lazy` 注册 `/assistant` 路由（不进入首屏 eager chunk）；`web/src/app/ui/MainLayout.tsx` 侧栏新增「桌面助手」入口与 `/assistant` 高亮；`zh-CN.ts`/`en-US.ts` 新增双语 `nav.assistant` 与 `assistant.*` 全部文案；`web/cypress/e2e/assistant.cy.ts` 新增 3 条 mock 冒烟（主流程含三节点/待办/ PIN 清空不回显/L0+L1 Token 签发与吊销/删除待办；策略保存、PIN 长度校验与节点错误重试；各面板错误拒绝与空输入校验）；Windows PowerShell 重新构建生成 `src/service/app/webroot/` 产物（新增独立懒加载 chunk `AssistantPage-*.js` 11.29 kB）。**GREEN 实测（Windows PowerShell）**：`pnpm -C web lint` 0 error（3 warning 均为既有 `web/coverage/lcov-report` 生成文件）；`pnpm -C web test` **184/184 通过**（17 个测试文件）；`pnpm -C web build` 成功；`pnpm -C web bundle:check` **PASS**：首屏 eager JS 669,474 字节（653.8 KB）≤ 700 KB；`scripts/run-web-e2e.ps1 -PnpmPath <本机 pnpm.CMD> -SkipInstall`（本机 PATH 无 corepack，依赖未变更故跳过安装）**40/40 通过**（app 34 + assistant 3 + persons 3），E2E 覆盖率门禁通过（Statements 90.26%、Branches 77.72%、Functions 89.24%、Lines 92.97%）；`docs-sync-audit --skip-links` high=0 / medium=0。**Allowlist 偏差 4**：① `docs/plans/2026-12-06-assistant-terminal-phase1-plan.md`（本计划登记）；② `web/src/app/pages/AssistantApi.ts`（pages 目录下的 REST 适配支撑模块）；③ `web/src/app/ui/__tests__/MainLayout.test.tsx`（侧栏菜单期望纳入新「桌面助手」项并补 `/assistant` 高亮用例，同时英文动态词典等待改为有界轮询避免并行时序抖动）；④ `web/src/app/pages/__tests__/LocalSettingsTab.test.tsx`（同级英文动态词典等待改为有界轮询，未放宽任何断言）。

---

### Task A5-2: 跨端集成联调验收、文档同步与 RK3288 真机人工验收清单

**Files (Allowlist):**
- Create: 服务集成测试目录新建 `test_assistant_e2e_sync.cpp`（或 Python 跨端回环联调测试 `test_assistant_e2e_loopback.py`）
- Modify: `docs/guides/rk3288-device-acceptance.md`（追加 Phase 1 RK3288 真机验收章节，明确标明“待人工实机执行”）、`docs/capability-matrix.md`（按真实落地状态更新，不虚报实机通过）

**Interfaces:**
- Consumes: Wave A1–A4 全部已落地组件
- Produces: 可重复运行的笔记本 ↔ 模拟双机端到端集成测试 + 真机人工验收操作单

- [x] **Step 1: 编写跨端集成验证（覆盖 5 条 Review Focus 闭环）**
  - 模拟笔记本 `vf_service` + 机 A + 机 B 三节点回环：完成无墙钟 PSK 握手 → AEAD 加密推送天气/节假日/PIN/策略 → 模拟笔记本断线 → 双机离线改同一待办并 P2P 互通生成 `[冲突副本]` → 笔记本重连收拢 → 验证 L0 抓笔记本帧/事件、L1 推自定义卡片与单向远程上锁、L2 全部拒接。
- [x] **Step 2: 补全 `docs/guides/rk3288-device-acceptance.md` Phase 1 真机人工验收清单**
  - 逐项列明需在机 A（`69d83c2ce659`）与机 B（`f09acaca146d`）真机实测并留证的条目：① TCP ADB `:5555` 前置检查与 `dpm set-device-owner`；② 物理断电重启后时钟回退态下的开机自启锁屏 + 最终保底离线 PIN 脱困 + ADB 逃生演练；③ 2A 触摸 10s 人脸解锁 + 授权白名单拒访客；④ 解锁切原桌面 + `spacedesk` 白名单暂停回锁 + 5 分钟前 15s 复核回锁；⑤ 2GB RAM 常驻峰值 ≤ `512 MB` 与机 B `/data` 余量核查；⑥ 断开笔记本双机离线改待办互通与重连合并。
- [x] **Step 3: 运行全套本机静态与自动化回归门禁**
  - WSL（先净化 PATH）：C++ 服务构建与 CTest；
  - Windows PowerShell：VS2022 Release 服务单测（独立 TEMP）、`pnpm -C web lint/test/build/bundle:check`、Gradle `:app:testDebugUnitTest :app:lintDebug`；
  - 通用门禁：`node scripts/docs-sync-audit.js --skip-links`（必为 `high=0, medium=0`）、`python3 scripts/check-raii-violations.py`、`python3 scripts/check-layer-deps.py`、`node --test tests/scripts/openapi-mirror.test.js tests/scripts/android-boundary-contract.test.js tests/scripts/security-policy-audit.test.js`、`python3 -m unittest discover -s tests/scripts -p "test_assistant_ops*"`。
- [x] **Step 4: 输出总验收报告与最终提交草案**
  - 如实分开列出“本机自动化已通过项”与“待 RK3288 实机验收项”，等待用户确认提交与 PR。

> **2026-12-20 完成记录（A5-2）**：**跨端集成验证**：新增 `tests/win/test_assistant_e2e_sync.cpp`（3 条 GTest，注册入 `win_unit_tests`）覆盖：① 死纽扣电池墙钟固定 2017 下双节点 PSK 握手成功、AEAD 广播天气/节假日/PIN/策略、双级 PBKDF2 信封校验、重放同序号加密帧立即断连且另一节点仍在线；② 笔记本断线后双机离线修改同一待办，经真实 `AssistantStore::mergeRemoteTodo` 按 `node_a > node_b` 产生 `[冲突副本]` 并原子落盘，笔记本重连收拢主版本与冲突副本不丢数据；③ 真实回环 `HttpFacesServer`+`AssistantWsHub`：L0 读 `/api/v1/vision/frame`（JPEG 头）/`/api/v1/vision/events`（不含 `personId`）/公开 feed/待办，L1 推自定义卡片（默认 `private_unlocked`，不进入公开 feed）与单向远程上锁（节点收到加密 `lock_command action=lock`），Admin 下发 PIN 信封推送 `pin_update` 且帧明文不含 PIN 明文、下发策略推送 `policy_update`；L0/L1 访问 Admin 端点 403，L2 敏感路径（unlock/pin export/emergency-pin/psk/faces export/escape）全部 404/403。实测 `--gtest_filter="AssistantE2E.*"` **3/3 通过**。**文档**：`docs/guides/rk3288-device-acceptance.md` 新增 §7 Phase 1 真机验收清单（六项，标明待人工实机执行）与 §7.1 2026-12-20 无人值守实机执行记录（诚实记录通过/失败/阻塞项）；`docs/capability-matrix.md` 同步 Android/Windows/Web 助手能力与实机验收边界。**Step 3 门禁实测**：WSL（PATH 净化）`linux_local_service` + `core_unit_tests` 增量构建通过，`ctest --output-on-failure -j2` **6/6 通过**（含 `linux_service_smoke` 1.82s）；Windows VS2022 Release `win_unit_tests`（独立 TEMP）自定义 bool **157/157 通过**、GTest **98 通过 / 7 既有跳过 / 0 失败**；Windows PowerShell `pnpm -C web lint` 0 error、`pnpm -C web test` **184/184**、`pnpm -C web build` 成功、`bundle:check` **653.8 KB ≤ 700 KB**；Gradle `:app:testDebugUnitTest :app:lintDebug` BUILD SUCCESSFUL（469 项全绿、lint 0 error）；`docs-sync-audit --skip-links` high=0/medium=0；`check-raii-violations.py` 0 违规、`check-layer-deps.py` 0 违规；`openapi-mirror`/`android-boundary-contract`/`security-policy-audit` **15/15**；`test_assistant_ops*` **4/4 OK**。**真机实际执行摘要（用户于 2026-12-20 授权并连接有线以太网后执行，详见验收文档 §7.1）**：两机（`192.168.5.2:5555`、`192.168.5.3:5555`，Android 7.1.2/API25/2GB/墙钟 2017）通过 `:5555` 前置核验、`provision` 开通 Device Owner 与无障碍白名单；`adb reboot` 后自动进入 `AssistantLockActivity` 且显示「时间待校准/暂停翻日」；逃生标记存在时重启跳过锁屏；无操作约 300s 均自动回锁；机 B 实测切后台回原桌面、投屏打开 spacedesk、一键锁屏进入 LockTask(`LOCKED`)；助手 UI 进程峰值约 125 MB；机 B `/data` 可用约 568–614 MB（88–89% used）。**未通过/阻塞项**：保底 PIN 因 `et_pin` 使用 `numberPassword` 无法输入字母/连字符（两机失败且无审计行）；运行时 `EXIT_KIOSK` 广播未被 App 监听；2A 人脸解锁未接入识别回调且无白名单/模板/模型；15s 前相机复核回调固定 false；双机离线 P2P 未在 App 内启动/无 PSK 导入入口；物理断电未执行（用 `adb reboot` 替代）。**Allowlist 偏差 2**：① `docs/plans/2026-12-06-assistant-terminal-phase1-plan.md`（本计划登记）；② `cmake/windows.cmake`（把 `tests/win/test_assistant_e2e_sync.cpp` 挂入 `win_unit_tests` 构建必需）。

---

## 9. 交付自检与执行交接清单

- [ ] 上游前置 `M1–M4` 全部门禁已落地且工作区无旧 `src/win/` 残留写入；
- [ ] 15 张原子任务卡（`A1-1`～`A5-2`）全部按 RED → GREEN 完成且复选框更新；
- [ ] 5 条 Review Focus 高危边界均有真实自动化测试通过输出；
- [ ] `docs-sync-audit`（`high=0, medium=0`）、RAII 扫描、层依赖扫描、OpenAPI 镜像、Android 清单契约、安全策略审计、Web `700 KB` 预算门禁全绿；
- [ ] 真机验收边界诚实标注，未在无实机证据时宣称 RK3288 实机通过。
