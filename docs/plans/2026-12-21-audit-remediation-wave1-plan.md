<!-- DOCSYNC_DOC
type=plan
status=living
as_of=2026-12-21
-->

# 全链路审计修复 Wave 1 实施计划：运行时与安全基线（面向弱执行模型 SOP 版）

> **For agentic workers:** REQUIRED SUB-SKILL: Use `superpowers:subagent-driven-development` (recommended, 每卡独立子代理实施 + 独立审校) or `superpowers:executing-plans` 按复选框（`- [ ]` → `- [x]`）逐卡推进。本手册兼容较弱执行模型 **`deepseekv4.1flash1017`**（运行于 Claude Code Desktop / ccswitch / opencode go）按原子任务安全交付；开工前须先完整阅读 [项目 AI 助手协作指南](../../AGENTS.md)、[全链路审计修复总纲](../specs/2026-12-21-audit-remediation-design.md) 与本卡 Allowlist 全部已存在文件。
>
> **Goal:** 关闭审计总纲 Wave 1 的全部运行时、安全、并发、脚本与 Android 后台锁屏/数据正确性缺陷，实现 Windows / Linux 共享入口的真实助手装配与非 503 冒烟，打牢安全规格与跨端边界契约，为 Wave 2–4 与后续绿色便携包铺平基线。
>
> **Architecture:** 服务端围绕既有 `src/service/app/win_local_service_main.cpp`（`win_local_service` 与 `linux_local_service` 共用）补齐 `AssistantRuntime` 装配层，在 `HttpFacesServer::handleClient` 流式旁路入口统一收口作用域检查，并将 `AssistantStore` 写路径收敛为单锁原子写穿/回滚；Android 侧抽离进程级 `AssistantLockController` 脱离 Activity 前台 ticker，并同步加固 WS 加解密锁序、JSON 反转义、UTC+8 黄历与本地 `lastWriter`；脚本侧对齐无障碍组件并收紧 Windows ACL。
>
> **Tech Stack:** C++17（MSVC VS2022 x64 `/MT` 与 Ubuntu 24.04 GCC 13）、CMake ≥ 3.21 + Presets、Java 11 源码（Gradle Wrapper 9.0 `--no-daemon`，CI Java 21，JUnit 4.13.2 无 Robolectric）、Python 3 标准库（显式 UTF-8）、Node.js 22（`node:test`）。
>
> **Spec:** [全链路审计修复总纲](../specs/2026-12-21-audit-remediation-design.md)（前置：总纲已修订完成；下一波：[Wave 2 守护与服务管理](2026-12-21-audit-remediation-wave2-plan.md)）。

---

## 0. 执行前置门禁与弱模型硬护栏

1. **严格顺序与前置核验**：启动 `Task W1-1` 前先检查 `git status` 与最新 `HEAD`，确保工作区无无关冲突改动；**先改安全规格（`Task W1-1` Step 1 更新 `docs/security/auth-model.md`）再改实现与测试**。
2. **单卡 Allowlist 死锁 + RED → GREEN 铁律**：每次只执行 1 张任务卡；动代码前先读完本卡 Allowlist 内全部已存在文件；严格按 Step 1 写失败测试 → Step 2 观察真实 FAIL → Step 3 最小实现 → Step 4 全套复验 PASS 推进，禁止删改/放宽既有断言或私加跳过。
3. **两击熔断**：同一编译、链接或测试错误连续修改 2 次仍未解决立即停手，原样汇报失败命令、关键报错行与 `git diff --stat`，严禁第 3 次盲试。
4. **宿主环境铁律**：
   - WSL 下执行 CMake/CTest/Linux 编译前必先 `export PATH=/usr/bin:/bin:/usr/sbin:/sbin`；
   - Windows VS2022 构建与 CTest 必带 `--config Release` / `-C Release`；跑 `win_unit_tests` 前设独立 `TEMP`/`TMP`；
   - Android Gradle 始终传 `--no-daemon`，桩通道单测加 `-PRK_SKIP_OPENCV=true`；
   - Python 文件读写与标准流显式 UTF-8，回归加测 `LC_ALL=C PYTHONUTF8=0`；
   - 绝不在 WSL 跑 `pnpm install`（本波不涉及 Web 代码）。
5. **现场与 Git 红线**：保留既有 `M CLAUDE.md` 及其他会话未提交文件不动；严禁 `git add -A`、`--no-verify`、`--amend`、`reset --hard`；每卡收尾仅输出 Conventional Commits 提交草案，获用户明确许可后才能 commit / push，合入 `master` 仅允许 Squash and Merge。
6. **保密与文档门禁**：严禁在日志、断言输出或提交中打印真实 PIN/PSK/Token；仓库 `.md` 内严禁 `file://`、本机绝对路径或全角字母数字空格；未建新文件在反引号中仅写裸文件名，收尾 `node scripts/docs-sync-audit.js --skip-links` 须保持 `high=0, medium=0`。

---

## 1. Global Constraints（Wave 1 全局红线）

- **共享入口必双端同步**：`cmake/linux.cmake` 的 `linux_local_service` 与 `win_local_service` 共用 `src/service/app/win_local_service_main.cpp`；任何新增 C++ 源文件（如 `AssistantRuntime.cpp`）必须同步加入 `cmake/windows.cmake` 与 `cmake/linux.cmake`。
- **流式端点 3 路径统一鉴权**：`/api/faces/stream`、`/api/v1/faces/stream`、`/api/v1/preview.mjpeg` 必须统一在 `HttpFacesServer.cpp` 的 `stream::isStreamRequest(...)` 入口校验 `callerScope == AuthScope::Admin`，绝不允许按单条路径散落判断。
- **`HttpFacesServer` 无 `setHolidayTableLoader`**：`AssistantRuntime` 仅调用现有 setter（`setScopedTokenRegistry`、`setAssistantStore`、`setAssistantWsHub`、`setAssistantWeatherFetcher`、`setWsAssistantSessionHandler`）；`HolidayTableLoader` 由后台刷新循环消费后写入 `AssistantStore`。
- **RAII 与层依赖阻断门禁**：生产目录 `src/cpp/` 与 `src/service/` 改动必须通过 `python3 scripts/check-raii-violations.py`（0 违规）与 `python3 scripts/check-layer-deps.py`（禁止 `src/cpp/` 反向包含 `vf_service/`）。
- **默认 fail-closed 与无硬件诚实口径**：缺失配对文件/存储损坏时对应助手能力 fail-closed 并记录脱敏事件，不拖垮主 HTTP/相机服务；本波单测与回环冒烟通过不等于 RK3288 真机通过（真机验收归 Wave 4 `Task W4-4`）。

---

## 2. Review Focus（5 类最高危失守边界，对应任务卡钉死）

1. **L0/L1 Token 绕过新路径检查继续拉取旧别名 `/api/faces/stream`，或跨站网页直接抢占 `/ws/assistant` 64 连接配额** → 钉死于 **`Task W1-1`**：分别以 L0 与 L1 Token 请求 `/api/faces/stream`、`/api/v1/faces/stream`、`/api/v1/preview.mjpeg` 断言均返回 403；以非回环 `Origin`、`Sec-Fetch-Site: cross-site` 及超预认证配额并发握手 `/ws/assistant` 断言拒绝且不回 101。
2. **`AssistantStore` 写盘失败留下脏内存，或 L1 Token 自报 `source=builtin.weather` 污染锁屏公开区、覆盖 `doc_rev` 或压降 PIN 版本** → 钉死于 **`Task W1-2`**：注入只读/不可写目录故障验证内存状态回滚；L1 无 `allow_public_lockscreen` 提交公开卡或自报内置来源必返回 403；L1 覆盖 `doc_rev`、超配额与长度 <6 或同版本 PIN 覆盖均被拒绝。
3. **`AssistantRuntime` 仅加入 `cmake/windows.cmake` 漏加 `cmake/linux.cmake` 导致 Linux 断链，或生产启动时 `/api/v1/assistant/*` 仍返回 503** → 钉死于 **`Task W1-3`**：真实二进制无头启动冒烟验证临时端口/数据目录下 `/api/v1/assistant/policy` 返回非 503、`/ws/assistant` 可进入握手，同时 WSL 构建 `linux_local_service` 并运行 `linux_service_smoke`。
4. **Android 退后台切离 `AssistantHomeActivity` 后 ticker 停转永不自动回锁，或 `lockNow()` 拉起新旧实例时 `onDestroy` 误清全局锁标志** → 钉死于 **`Task W1-5`**：`AssistantLockControllerTest` 使用假单调时钟验证 Activity `onPause`/`onDestroy` 后到 5 分钟仍触发锁定并递增引用计数，旧实例先销毁后新实例仍保持 `isLockScreenActive()==true`。
5. **Android 跨 UTC 日界（UTC+8 的 00:00–07:59）黄历翻日错位、含引号/反斜杠/换行的待办 WS 同步损坏、或并发 close+send 抛 NPE 崩进程** → 钉死于 **`Task W1-6`**：`TraditionalAlmanacProviderTest` 钉死 UTC `2026-12-20T18:00:00Z` 对应 UTC+8 `2026-12-21`；WS 协议单测往返特殊字符与 Unicode；并发 close+send 压测零未捕获异常。

---

## 3. 文件结构与 Wave 1 任务 DAG

```mermaid
flowchart TD
    W1_1["W1-1: 流作用域/WS安全/Hub竞态/auth-model同步"] --> W1_3["W1-3: AssistantRuntime双端装配与真实服务冒烟"]
    W1_2["W1-2: Store原子写穿/L1能力与配额/PIN与加密加固"] --> W1_3
    W1_4["W1-4: 配对ACL/无障碍组件/gitignore (可并行)"]
    W1_5["W1-5: Android进程级锁控制器与锁屏加固 (可并行)"]
    W1_6["W1-6: Android待办writer/UTC+8/WS并发与反转义 (可并行)"]
    W1_5 --> W1_7["W1-7: Manifest边界正则与无Robolectric注释"]
```

---

## 4. Wave 1 原子任务卡

### Task W1-1: 服务端流式作用域、`/ws/assistant` 安全边界、`AssistantWsHub` 竞态与安全规格同步

**Covers:** `R-02`、`R-03`、`R-04`、`R-15`、`R-16`、`R-17`（`auth-model.md`）、`D-05`（`auth-model.md`）

**Files (Allowlist):**
- Modify: `docs/security/auth-model.md`、`src/service/include/vf_service/HttpFacesServer.h`、`src/service/src/HttpFacesServer.cpp`、`src/service/include/vf_service/AssistantWsHub.h`、`src/service/src/AssistantWsHub.cpp`、`src/service/src/AssistantWsHandshake.cpp`
- Test: `tests/win/test_http_faces_server.cpp`、`tests/win/test_assistant_ws.cpp`

**Interfaces:**
- Consumes: `src/service/src/StreamSession.cpp` 的 `stream::isStreamRequest(path, method)`、`AuthScope`、`JsonLite`
- Produces:
  - `HttpFacesServer::handleClient` 在 `stream::isStreamRequest(...)` 分支入口强制 `callerScope == AuthScope::Admin`（否则返回 `403`）；
  - `/ws/assistant` 升级前强制 Origin / `Sec-Fetch-Site` 校验 + 预认证并发连接配额/短超时；
  - `AssistantWsHub` 在 `conn->txMu` 内完成断开与发送状态同步，杜绝 fd 关闭/复用竞态；
  - 更新后的 `docs/security/auth-model.md` §3.6 与 §9 权威安全规格。

- [x] **Step 1: 先更新安全规格并写失败测试（RED）**
  - 在 `docs/security/auth-model.md` §3.6 补充残余风险：「非回环明文 HTTP（无 TLS）传输 Bearer Token / PIN 存在链路窃听风险」；在 §9 增补 3 条流式端点统一要求 `Admin`、`/ws/assistant` 跨站 Origin/`Sec-Fetch-Site` 拒绝与预认证并发上限、以及 L1 `allow_public_lockscreen` 能力位（默认 `false`）；
  - 在 `tests/win/test_http_faces_server.cpp` 新增用例：
    - `StreamEndpointsRejectL0AndL1Tokens`（L0 与 L1 Token 分别请求 `/api/faces/stream`、`/api/v1/faces/stream`、`/api/v1/preview.mjpeg`，断言全部返回 `403` JSON 错误体）；
    - `WsAssistantRejectsCrossSiteOriginAndSecFetchSite`（带 `Sec-Fetch-Site: cross-site` 或非本机/非法 `Origin` 请求 `/ws/assistant` 返回 `403` 不回 `101`）；
  - 在 `tests/win/test_assistant_ws.cpp` 新增用例：
    - `WsHandshakeUsesJsonLiteAndRejectsUnmaskedClientFrame`（畸形 JSON/未掩码客户端帧均断开）；
    - `WsPreAuthConcurrencyLimitEnforced`（超出预认证配额的未认证升级请求被快速拒绝，不占满已认证连接配额）；
    - `WsHubConcurrentCloseAndSendSafe`（多线程反复触发 `handleUpgrade` 退出与 `sendEncryptedToNode`，无崩溃/无写入已关闭 fd）。
- [x] **Step 2: 运行测试确认变红（FAIL）**
  - WSL（净化 PATH）或 VS2022 Release 编译并运行 `win_unit_tests` / 对应筛选用例（Linux 下若 `test_http_faces_server` 仅 Windows 编入，在 Windows VS2022 运行），确认新用例 FAIL。
- [x] **Step 3: 最小实现（GREEN）**
  - `HttpFacesServer.cpp`：在 `if (stream::isStreamRequest(req.path, req.method))` 分支最前方校验 `callerScope != AuthScope::Admin` 即回 `403 forbidden`；在 `/ws/assistant` 接管前增加 Origin 与 `Sec-Fetch-Site` 校验（复用既有回环/绑定 host 判据）；删除死代码 `requestAuthorized` 与未使用的 `matchedLabel` 局部变量；
  - `AssistantWsHandshake.cpp`：将握手 JSON 帧解析从朴素字符串查找替换为 `JsonLite`，严格拒绝未掩码客户端帧与超时/超预认证配额连接；
  - `AssistantWsHub.cpp`：`handleUpgrade` 退出清理时持 `conn->txMu` 置 `connected = false` 后再 `removeConnection`；`sendEncryptedToNode` 在 `conn->txMu` 内检查 `connected` 并在发送失败时立即置断开。
- [x] **Step 4: 验证全绿与提交草案（PASS）**
  - Run（Windows VS2022 Release，独立 `TEMP`/`TMP`）：`ctest --preset windows -C Release -R "win_unit_tests" --output-on-failure`
  - Run（WSL，净化 PATH）：`export PATH=/usr/bin:/bin:/usr/sbin:/sbin && cmake --preset linux && cmake --build --preset linux -j "$(nproc)" --target linux_local_service && python3 scripts/check-raii-violations.py && python3 scripts/check-layer-deps.py`
  - 输出提交草案：`fix(service,security): 收口流作用域与 WS 跨站防护并修复 Hub 竞态`。

---

### Task W1-2: `AssistantStore` 原子复合写穿/回滚、L1 能力位与配额、PIN 策略与密码学/节假日加固

**Covers:** `R-05`、`R-06`、`R-07`、`R-09`、`R-10`、`R-11`、`R-12`、`R-13`、`R-14`

**Files (Allowlist):**
- Modify: `src/service/include/vf_service/EndpointRegistry.h`、`src/service/include/vf_service/ScopedTokenRegistry.h`、`src/service/src/ScopedTokenRegistry.cpp`、`src/service/include/vf_service/AssistantStore.h`、`src/service/src/AssistantStore.cpp`、`src/service/src/AssistantHttpHandlers.cpp`、`src/service/include/vf_service/AssistantCrypto.h`、`src/service/src/AssistantCrypto.cpp`、`src/service/include/vf_service/HolidayTableLoader.h`、`src/service/src/HolidayTableLoader.cpp`、`config/holidays_sample.json`（改动前须核对官方 2026 春节调休补班公告；无可靠核实证据时仅加注释登记待核验，绝不凭猜测改日期）
- Test: `tests/win/test_assistant_store.cpp`、`tests/win/test_assistant_http_api.cpp`、`tests/win/test_assistant_crypto.cpp`、`tests/win/test_assistant_feeds.cpp`

**Interfaces:**
- Consumes: `docs/security/auth-model.md` §9（`Task W1-1`）、`EndpointContext`
- Produces:
  - `EndpointContext` 新增 `std::string callerLabel; std::string callerTokenId;`（审计日志记录调用身份归属）；
  - `ScopedTokenRegistry` 的 `ScopedTokenInfo` 与 `issueToken` 支持 `bool allowPublicLockscreen = false`（仅 Admin 可授；`authenticate` 回填 `tokenIdOut` 与 `allowPublicLockscreenOut`）；
  - `AssistantStore` 提供单锁原子复合写穿接口（待办增改删、策略更新、卡片配额与来源/可见性门禁、PIN 更新均单锁完成“校验 → 修改 → 原子落盘”，落盘失败自动回滚内存状态），消除 handler 侧跨锁读-改-写与双重 `saveAtomic`；
  - `setRegularPin` / `setEmergencyPin` 拒绝 `version <= existing.version`（同版本拒绝，对齐 Android）且 HTTP 层校验 PIN 长度 `6 <= len <= 64`；
  - `HolidayTableLoader` 内部加 `mutable std::mutex mu_;` 实现并发读写安全；`AssistantAeadSession` 析构清零密钥与明文副本。

- [x] **Step 1: 写失败测试（RED）**
  - `tests/win/test_assistant_store.cpp`：
    - `AtomicWriteRollsBackMemoryOnPersistFailure`（构造不可写父目录或占用文件使落盘失败，断言返回 `false` 且内存 `listTodos`/`getPolicy`/`getRegularPin` 与失败前完全一致）；
    - `PinRejectsEqualVersionAndTooShortLength`（同版本 `version == existing.version` 返回 `false`，错误码 `pin_version_downgrade`）；
    - `ConcurrentTodoAndPolicyUpdatesNeverLoseUpdates`（多线程并发增改不同待办与策略，断言全部成功不丢更新）。
  - `tests/win/test_assistant_http_api.cpp`：
    - `L1CannotForgeBuiltinSourceOrPublicLockscreenWithoutCapability`（默认 L1 传 `source="builtin.weather"` 或 `visibility="public_lockscreen"` 返回 `403`）；
    - `L1TodoQuotaAndDocRevProtection`（超单条 title/note 长度返回 `413`、超总数/每 Token 频次返回 `429`、L1 传 `doc_rev` 被忽略或拒绝）；
    - `PutPinRejectsShortPinAndEqualVersion`（5 字节 PIN 返回 `400`，同版本返回 `409`/`400`）；
    - `IssueTokenPersistsOnceAndRecordsAuditCaller`（验证单次落盘且事件日志含 `tokenId`/`label`）；
    - `InvalidOutOfRangeNumbersRejected`（非有限/超界 JSON 数值返回 `400` 而非 `llround` 窄化）。
  - `tests/win/test_assistant_crypto.cpp`：
    - `VerifyPinEnvelopeRejectsExcessiveIterationsAndBadOutputLen`（超出迭代上限或非 32 字节输出长度直接返回 `false`）。
  - `tests/win/test_assistant_feeds.cpp`：
    - `HolidayTableLoaderConcurrentLoadAndEvaluate`（并发 `loadFromFile` + `evaluateDate` 无竞态崩溃）。
- [x] **Step 2: 运行测试确认变红（FAIL）**
  - Windows VS2022 Release 运行 `ctest --preset windows -C Release -R "win_unit_tests" --output-on-failure`（或独立筛选），观察新用例 FAIL。
- [x] **Step 3: 最小实现（GREEN）**
  - 按 Interfaces 逐文件最小修改：`AssistantStore` 实现单锁“校验→暂存快照→修改→`saveLocked`→失败还原快照”；`AssistantHttpHandlers.cpp` 改调原子方法、删除重复 `saveAtomic`、注入 `callerLabel`/`callerTokenId` 审计与数值范围校验、实施 L1 能力位/来源门禁与待办配额；`AssistantCrypto.cpp` 限制 `iterations` 上限（如 `1000000`）与 `derivedKey` 32 字节长度并在 `AssistantAeadSession` 析构用安全清零擦除密钥/明文；`HolidayTableLoader` 所有公开方法持 `mu_`。
- [x] **Step 4: 验证全绿与提交草案（PASS）**
  - Run（Windows VS2022 Release）：`ctest --preset windows -C Release -R "win_unit_tests" --output-on-failure`
  - Run（WSL，净化 PATH）：`export PATH=/usr/bin:/bin:/usr/sbin:/sbin && cmake --build --preset linux -j "$(nproc)" --target linux_local_service && python3 scripts/check-raii-violations.py && python3 scripts/check-layer-deps.py`
  - 输出提交草案：`fix(service): 加固 AssistantStore 原子写穿回滚、L1 能力配额与密码学边界`。

---

### Task W1-3: Win/Linux 共享入口 `AssistantRuntime` 生产装配与真实服务启动冒烟

**Covers:** `R-01`、`W-04`（助手装配）、`D-06`（真实服务启动冒烟）

**Files (Allowlist):**
- Create: 在 `src/service/include/vf_service/` 下新建 `AssistantRuntime.h`、在 `src/service/src/` 下新建 `AssistantRuntime.cpp`、在 `tests/scripts/` 下新建 `win_service_smoke.py`
- Modify: `src/service/app/win_local_service_main.cpp`、`cmake/windows.cmake`、`cmake/linux.cmake`、`tests/scripts/linux_service_smoke.py`

**Interfaces:**
- Consumes: `Task W1-1` 与 `Task W1-2` 的 `HttpFacesServer`、`AssistantStore`、`ScopedTokenRegistry`、`AssistantWsHub`、`WeatherFetcher`、`HolidayTableLoader`、`EventLogger`、`WinJsonConfigStore`
- Produces:
  - `class AssistantRuntime`：
    - `bool initialize(const std::filesystem::path& dataDir, const std::filesystem::path& exeDir, EventLogger& events);`（Windows 默认受保护用户目录，Linux 遵循 XDG 与 `0600`；读取同级/数据目录 `laptop_assistant_pairing.json` 但绝不打印 PSK/PIN）；
    - `void attachToHttpServer(HttpFacesServer& http);`（仅调用现有 setter：`setScopedTokenRegistry`、`setAssistantStore`、`setAssistantWsHub`、`setAssistantWeatherFetcher`、`setWsAssistantSessionHandler`，**禁止新增 `setHolidayTableLoader`**）；
    - `void startBackgroundRefresh();` / `void stop();`（单调时钟驱动天气/节假日刷新，将节假日表结果写入 `AssistantStore`，析构/退出时反序停止并 join）。

- [x] **Step 1: 写失败冒烟测试（RED）**
  - 扩展 `tests/scripts/linux_service_smoke.py` 与新建 `win_service_smoke.py`：在临时配置/数据目录与随机空闲端口启动真实 `linux_local_service` / `win_local_service.exe`（传 `--config`、`--port`、`--headless`，设置临时测试 Admin Bearer Token），断言：
    1. `GET /api/v1/health` 返回 `200`；
    2. 带 Admin Token 请求 `GET /api/v1/assistant/policy` 返回 `200`（**绝非 `503`**）；
    3. 请求 `/ws/assistant` 带合法 Upgrade 头（含本机 Origin）可到达 WS 握手层（非 `503 ws_assistant_unavailable`）；
    4. 优雅停止退出码为 `0` 且无临时密钥写入日志。
- [x] **Step 2: 运行冒烟确认变红（FAIL）**
  - WSL（净化 PATH）：`export PATH=/usr/bin:/bin:/usr/sbin:/sbin && ctest --preset linux -R "linux_service_smoke" --output-on-failure`（当前未装配，`GET /api/v1/assistant/policy` 必返回 `503`）。
- [x] **Step 3: 实现 `AssistantRuntime` 并双端接入（GREEN）**
  - 在 `src/service/include/vf_service/` 与 `src/service/src/` 新建 `AssistantRuntime.h` / `AssistantRuntime.cpp`（注意全部文件句柄/线程生命周期遵循 RAII 与析构反序 join）；
  - **同步**将 `AssistantRuntime.cpp` 加入 `cmake/windows.cmake`（`win_local_service`）与 `cmake/linux.cmake`（`linux_local_service`）；
  - 在 `src/service/app/win_local_service_main.cpp` 中，于 `events.open(...)` 之后、`http.start(...)` 之前构造并初始化 `AssistantRuntime`，调用 `attachToHttpServer(http)` 与 `startBackgroundRefresh()`；关闭阶段在 `http.stop()` 之后调用 `assistantRuntime.stop()`；存储或配对加载失败时仅将对应子能力 fail-closed 并记录脱敏事件日志，不阻断主 HTTP/相机启动。
- [x] **Step 4: 验证全绿与提交草案（PASS）**
  - Run（WSL，净化 PATH）：`export PATH=/usr/bin:/bin:/usr/sbin:/sbin && cmake --preset linux && cmake --build --preset linux -j "$(nproc)" --target linux_local_service core_unit_tests core_gtest_tests && ctest --preset linux -R "linux_service_smoke|unit_tests|core_gtest_tests" --output-on-failure`
  - Run（Windows VS2022 Release）：构建 `win_local_service` 后跑 `python3 tests/scripts/win_service_smoke.py <win_local_service.exe>` 与 `python3 scripts/check-raii-violations.py && python3 scripts/check-layer-deps.py`
  - 输出提交草案：`feat(service): 在 Win/Linux 共享入口装配 AssistantRuntime 并补齐真实服务冒烟`。

---

### Task W1-4: 运维脚本 Windows ACL/原子覆写、无障碍组件修复与 `.gitignore` 配对产物隔离

**Covers:** `R-08`、`W-10`（`.gitignore`）、`D-02a`

**Files (Allowlist):**
- Modify: `scripts/assistant_pair_nodes.py`、`scripts/assistant_adb_ops.py`、`.gitignore`、`tests/scripts/test_assistant_ops_scripts.py`

**Interfaces:**
- Consumes: `app/src/main/AndroidManifest.xml`（作为无障碍组件类名的唯一事实源）
- Produces:
  - `assistant_pair_nodes.py` 在 Windows 平台调用 `icacls` 收紧生成文件 ACL 至当前用户，`--force` 改用同目录临时文件 + `os.replace` 原子替换；
  - `assistant_adb_ops.py` 的 `ACCESSIBILITY_COMPONENT` 与 `AndroidManifest.xml` 精确一致（`.assistant.lock.AssistantLockAccessibilityService`），且 `provision_device_owner` 先读取已有 `enabled_accessibility_services` 追加去重，不覆盖用户既有服务；
  - `.gitignore` 忽略 `laptop_assistant_pairing.json`、`node_a_import.json`、`node_b_import.json`。

- [x] **Step 1: 写失败测试（RED）**
  - 在 `tests/scripts/test_assistant_ops_scripts.py` 新增用例：
    - `test_accessibility_component_matches_android_manifest`（直接解析 `app/src/main/AndroidManifest.xml` 提取绑定 `BIND_ACCESSIBILITY_SERVICE` 的组件名，断言等于 `assistant_adb_ops.ACCESSIBILITY_COMPONENT`）；
    - `test_provision_appends_accessibility_service_without_overwriting_existing`（桩 runner 返回已有 `com.other/.Svc`，断言写入值为 `com.other/.Svc:<ACCESSIBILITY_COMPONENT>` 且重复执行不产生重复项）；
    - `test_pair_nodes_force_replaces_atomically_and_invokes_icacls_on_windows`（模拟 `os.name == "nt"` 断言调用 `icacls` 且异常中断时保留原文件）；
    - `test_gitignore_ignores_pairing_artifacts`（检查 `.gitignore` 涵盖三份配对 JSON 文件名）。
- [x] **Step 2: 运行测试确认变红（FAIL）**
  - Run: `python3 -m unittest discover -s tests/scripts -p "test_assistant_ops_scripts.py"`
  - Expected: 4 项新用例 FAIL（当前常量缺 `Lock`、覆盖已有列表、未调用 `icacls`、`.gitignore` 缺条目）。
- [x] **Step 3: 最小实现（GREEN）**
  - 修订 `scripts/assistant_pair_nodes.py`、`scripts/assistant_adb_ops.py` 与 `.gitignore`（保留既有 `.gitignore` 规则不删改）。
- [x] **Step 4: 验证全绿与提交草案（PASS）**
  - Run: `LC_ALL=C PYTHONUTF8=0 python3 -m unittest discover -s tests/scripts -p "test_assistant_ops_scripts.py"`
  - 输出提交草案：`fix(scripts): 对齐无障碍组件名并加固配对脚本 Windows ACL 与原子替换`。

---

### Task W1-5: Android 进程级锁控制器 `AssistantLockController`、退后台自动回锁与锁屏安全加固

**Covers:** `A-01`、`A-07`、`A-08`、`A-09`、`A-10`、`A-13`（Home 包名误判）、`A-14`、`A-15`

**Files (Allowlist):**
- Create: 在 `src/java/com/example/rk3288_opencv/assistant/lock/` 下新建 `AssistantLockController.java`、在 `tests/unit/java/com/example/rk3288_opencv/assistant/lock/` 下新建 `AssistantLockControllerTest.java`
- Modify: `src/java/com/example/rk3288_opencv/assistant/lock/DeviceLockStateMachine.java`、`src/java/com/example/rk3288_opencv/assistant/lock/AssistantLockAccessibilityService.java`、`src/java/com/example/rk3288_opencv/assistant/lock/FaceUnlockGate.java`、`src/java/com/example/rk3288_opencv/assistant/lock/OfflinePinVerifier.java`、`src/java/com/example/rk3288_opencv/assistant/lock/KioskLockController.java`、`src/java/com/example/rk3288_opencv/assistant/lock/AssistantExitKioskReceiver.java`、`src/java/com/example/rk3288_opencv/assistant/ui/AssistantHomeActivity.java`、`src/java/com/example/rk3288_opencv/assistant/ui/AssistantLockActivity.java`
- Test: `tests/unit/java/com/example/rk3288_opencv/assistant/lock/DeviceLockStateMachineTest.java`、`tests/unit/java/com/example/rk3288_opencv/assistant/lock/FaceUnlockGateTest.java`、`tests/unit/java/com/example/rk3288_opencv/assistant/lock/OfflinePinVerifierTest.java`、`tests/unit/java/com/example/rk3288_opencv/assistant/lock/KioskLockControllerTest.java`、`tests/unit/java/com/example/rk3288_opencv/assistant/lock/AssistantExitKioskReceiverTest.java`

**Interfaces:**
- Consumes: `DeviceLockStateMachine`、`KioskLockController`、`OfflinePinVerifier`、`FaceUnlockGate`
- Produces:
  - `AssistantLockController`（进程级单例 + 可注入假单调时钟与启动回调供单测）：
    - 持有唯一 `DeviceLockStateMachine` 与后台定时器；Activity `onPause`/`onDestroy` 不停表；
    - 后台/投屏切离达 `autoLockIdleSec`（默认 300s）触发锁定回调：先递增 `KioskLockController` 锁屏引用计数，再以 `FLAG_ACTIVITY_NEW_TASK | FLAG_ACTIVITY_SINGLE_TOP | FLAG_ACTIVITY_REORDER_TO_FRONT` 拉起 `AssistantLockActivity`；
    - 未启用无障碍或进程被回收后重启时，由 `AssistantHomeActivity` `onStart`/`onResume` 补做 `tick()` 并重新绑定监听器（诚实声明降级边界，不假装无权限仍可强制拉回）。
  - `KioskLockController` 支持实例令牌/引用计数（`acquireLockScreenActive()` / `releaseLockScreenActive()`），旧实例 `onDestroy` 不误清活跃新实例标志；仅当 `setLockTaskPackages` 成功后才执行 `startLockTask()`，失败即回退状态。

- [x] **Step 1: 写失败测试（RED）**
  - `AssistantLockControllerTest`：
    - `autoLocksAfterIdleEvenWhenHomeActivityPausedOrDestroyed`（模拟 Home 切后台 300s 后调用假时钟推进，断言触发锁定、先增引用计数再触发拉起标志）；
    - `oldLockActivityDestroyDoesNotClearNewInstanceActiveFlag`（模拟新实例 acquire → 旧实例 release，断言 `isLockScreenActive()` 仍为 `true`）；
    - `ownPackageEventDoesNotMarkBackgroundState`（传自身包名事件时不误切后台态）。
  - `FaceUnlockGateTest`：`rejectedNotAuthorizedIncrementsFailureAndTriggersBackoff`（白名单外已识别人脸每窗口计 1 次失败并触发退避）。
  - `OfflinePinVerifierTest`：`backoffPersistsAcrossVerifierRecreationAndBootAwareAnchor`（重建实例后失败计数/退避不清零，且 PBKDF2 慢计算不在对象监控锁内阻塞只读状态查询）。
  - `KioskLockControllerTest`：`doesNotStartLockTaskWhenSetPackagesFails`（`setLockTaskPackages` 返回失败时不调用 `startLockTask` 且回退状态）。
  - `AssistantExitKioskReceiverTest`：`sanitizeReasonStripsUnicodeLineSeparators`（输入含 `\u2028`、`\u2029`、控制符均被剔除或替换）。
- [x] **Step 2: 运行测试确认变红（FAIL）**
  - Run: `./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest --tests "com.example.rk3288_opencv.assistant.lock.*"`
- [x] **Step 3: 最小实现（GREEN）**
  - 实现 `AssistantLockController` 并接入 `AssistantLockAccessibilityService` 与 `AssistantHomeActivity`（Home 仅订阅状态与转发用户活动，不在 `onPause` 停表，修复自身包名判断）；
  - 更新 `FaceUnlockGate`、`OfflinePinVerifier`（持久化接口 + 锁外执行 PBKDF2）、`KioskLockController`（引用计数 + `packagesSet` 门禁）、`AssistantExitKioskReceiver`（Unicode 行分隔符过滤与注记本地 `/data/local/tmp` 写权限风险边界）；
  - `AssistantLockActivity.readAndClearPin` 改为逐字符从 `Editable.getChars(...)` 拷入 `char[]` 后立即清零 `Editable`（避免生成不可擦除 `String` 副本）。保留 `btn_face_unlock`/`btn_pin_regular`/`btn_pin_emergency`/`buildLockUiState` 等既有 ID 与契约。
- [x] **Step 4: 验证全绿与提交草案（PASS）**
  - Run: `./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest :app:lintDebug`
  - Expected: 全部单测通过、`AssistantUiPresenterTest` 通过、`lintDebug` 无新增安全/阻断告警。
  - 输出提交草案：`fix(android): 抽离进程级锁控制器修复后台回锁并加固 PIN/Kiosk/逃生边界`。

---

### Task W1-6: Android 待办 `lastWriter`、UTC+8 黄历、WS 加密/反转义/异步同步与并发上限修复

**Covers:** `A-02`、`A-03`、`A-04`、`A-05`、`A-06`、`A-11`、`A-13`（`utcClockMs`）、`A-16`

**Files (Allowlist):**
- Modify: `src/java/com/example/rk3288_opencv/assistant/AssistantLocalStore.java`、`src/java/com/example/rk3288_opencv/assistant/feed/TraditionalAlmanacProvider.java`、`src/java/com/example/rk3288_opencv/assistant/feed/FeedCardViewModel.java`、`src/java/com/example/rk3288_opencv/assistant/ui/AssistantUiPresenter.java`、`src/java/com/example/rk3288_opencv/assistant/sync/AssistantWsClient.java`、`src/java/com/example/rk3288_opencv/assistant/sync/AssistantEmbeddedWsServer.java`、`src/java/com/example/rk3288_opencv/assistant/sync/AssistantWsProtocol.java`、`src/java/com/example/rk3288_opencv/assistant/sync/NodeSyncCoordinator.java`
- Test: `tests/unit/java/com/example/rk3288_opencv/assistant/AssistantTodoMergeEngineTest.java`、`tests/unit/java/com/example/rk3288_opencv/assistant/feed/TraditionalAlmanacProviderTest.java`、`tests/unit/java/com/example/rk3288_opencv/assistant/feed/FeedCardViewModelTest.java`、`tests/unit/java/com/example/rk3288_opencv/assistant/sync/NodeSyncCoordinatorTest.java`、`tests/unit/java/com/example/rk3288_opencv/assistant/ui/AssistantUiPresenterTest.java`

**Interfaces:**
- Consumes: `MonotonicClockAnchor`、`AssistantAeadCodec`
- Produces:
  - 本地编辑待办统一更新 `lastWriter = localNodeId()`；
  - `TraditionalAlmanacProvider` 统一按 UTC+8（`Asia/Shanghai` / 固定 `+08:00` 偏移，零系统默认时区依赖）计算公历日期与时辰柱；
  - `FeedCardViewModel.setCards` 对未知接收时间戳保持未知状态（`0` / 空文本），不伪造“刚刚更新”；
  - `AssistantWsProtocol` 支持完整 JSON 字符串反转义（`\"`、`\\`、`\n`、`\r`、`\t`、`\uXXXX`）；
  - `AssistantWsClient` 与 `AssistantEmbeddedWsServer` 统一写锁覆盖「加密递增序号 + socket 发送」，`close()` 同步并捕 `RuntimeException`；嵌入式服务端限制最大并发连接数（如 `8`）；
  - `NodeSyncCoordinator` 将连接建连移出全局锁、采用单调时钟指数退避重连、异步队列发布待办、`utcClockMs` 默认回退单调锚点而非 `0L`。

- [ ] **Step 1: 写失败测试（RED）**
  - `AssistantTodoMergeEngineTest`：`localEditUpdatesLastWriterToLocalNodeId`（勾选/删除/改标题后断言 `lastWriter` 变为当前节点 ID）。
  - `TraditionalAlmanacProviderTest`：`crossUtcDayBoundaryUsesUtcPlus8ForDateAndHourPillar`（输入 `2026-12-20T18:00:00Z`，断言黄历日期为 `2026-12-21` 且时辰柱匹配 `02:00`）。
  - `FeedCardViewModelTest`：`unknownReceivedTimestampDoesNotFakeJustNow`（未带接收时间时断言不退化为当前系统时间）。
  - `NodeSyncCoordinatorTest`：
    - `wsProtocolRoundTripsEscapedQuotesBackslashNewlineAndUnicode`（往返 `"a\"b\\c\n中"` 无损坏）；
    - `concurrentSendAndClosePreservesSeqAndThrowsNoUncaughtNpe`；
    - `embeddedServerRejectsConnectionsAboveMaxLimit`；
    - `publishLocalTodoChangeDoesNotBlockOnHandshakeAndUsesBackoff`；
    - `defaultUtcClockFallsBackToMonotonicAnchorNotZero`。
- [ ] **Step 2: 运行测试确认变红（FAIL）**
  - Run: `./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest --tests "com.example.rk3288_opencv.assistant.*"`
- [ ] **Step 3: 最小实现（GREEN）**
  - 按 Interfaces 逐文件完成最小修复，不引入新第三方依赖。
- [ ] **Step 4: 验证全绿与提交草案（PASS）**
  - Run: `./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest :app:lintDebug`
  - 输出提交草案：`fix(android): 修复待办归属、UTC+8 黄历、WS 加密并发与 JSON 反转义`。

---

### Task W1-7: Android Manifest 边界契约正则收敛与无 Robolectric 测试边界注释

**Covers:** `A-17`、`A-18`

**Files (Allowlist):**
- Modify: `tests/scripts/android-boundary-contract.test.js`、`tests/unit/java/com/example/rk3288_opencv/assistant/lock/AssistantExitKioskReceiverTest.java`、`tests/unit/java/com/example/rk3288_opencv/assistant/lock/AssistantBootReceiverTest.java`

**Interfaces:**
- Consumes: `app/src/main/AndroidManifest.xml`
- Produces: 完整 `<service>...</service>` 块匹配并将无障碍 `<intent-filter>` / `<meta-data>` 断言收敛到 `a11y` 块内；两份 Java 单测文件头部显式标注无 Robolectric 限制边界。

- [ ] **Step 1: 写/调整失败契约用例（RED）**
  - 在 `tests/scripts/android-boundary-contract.test.js` 中，将 `services` 正则改为完整匹配自闭合与带子节点 `<service\b[\s\S]*?(?:\/>|<\/service>)`，把 L66–L67 对 `manifest` 的全文断言收紧到 `a11y` 块自身，并核实若将无障碍 `<meta-data>` 挪出 `a11y` 块会报错。
- [ ] **Step 2: 运行 Node 契约测试（检查当前行为）**
  - Run: `node --test tests/scripts/android-boundary-contract.test.js`
- [ ] **Step 3: 完成收敛修改与 Java 注释边界标注（GREEN）**
  - 更新 `tests/scripts/android-boundary-contract.test.js`；
  - 在 `AssistantExitKioskReceiverTest.java` 与 `AssistantBootReceiverTest.java` 类级注释写明：“受项目未引入 Robolectric 限制，本文件仅覆盖包级逻辑与源码守卫，不替代 `onReceive` 运行时测试；真实广播验证见真机验收”。
- [ ] **Step 4: 验证全绿与提交草案（PASS）**
  - Run: `node --test tests/scripts/android-boundary-contract.test.js tests/scripts/security-policy-audit.test.js` 与 `./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest --tests "com.example.rk3288_opencv.assistant.lock.AssistantExitKioskReceiverTest" --tests "com.example.rk3288_opencv.assistant.lock.AssistantBootReceiverTest"`
  - 输出提交草案：`test(android): 收敛 Manifest 无障碍块契约并标注无 Robolectric 边界`。

---

## 5. Wave 1 交付自检 Checklist

- [ ] `Task W1-1` 至 `W1-7` 全部完成，覆盖总纲全部 Wave 1 缺陷 ID 且零触碰 `CLAUDE.md` 与 Web 代码；
- [ ] `docs/security/auth-model.md` §3.6/§9 已随 `Task W1-1` 同步更新；
- [ ] Windows VS2022 `win_unit_tests` + `win_service_smoke.py`、WSL `linux_local_service` + `core_unit_tests` + `core_gtest_tests` + `linux_service_smoke` 全绿；
- [ ] Gradle `:app:testDebugUnitTest :app:lintDebug` 与 Node/Python 契约测试全绿；
- [ ] `python3 scripts/check-raii-violations.py`（0 违规）、`python3 scripts/check-layer-deps.py`（0 违规）、`node scripts/docs-sync-audit.js --skip-links`（`high=0, medium=0`）；
- [ ] 诚实声明：RK3288 真机验证尚未执行，归属 Wave 4 `Task W4-4`。
