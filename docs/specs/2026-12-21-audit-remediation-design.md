<!-- DOCSYNC_DOC
type=design
status=living
as_of=2026-12-28
-->

# 全链路审计修复总纲设计（Win 服务运行时/服务管理 · Web/Android UI · 安全与数据 · 文档验收）

本规格是 2026-12-21 对最近 19 个本地提交做四路代码审计、真实浏览器 UI 复现与既有计划复核后的**跨端修复总纲**。它不重复既有架构设计正文，而是给出完整问题清单、四波修复架构、验收口径与文档归档/衔接方案；各波次实施计划另行生成。基线架构继续以 [个人桌面助手终端 Phase 1 设计](../specs/2026-12-06-assistant-terminal-phase1-design.md) 与 [视觉识别核心与本地服务系统演进设计](../specs/2026-12-05-vision-core-service-evolution-design.md) 为准。

## 1. 背景、审计来源与已确认事实

2026-12-21 对 `origin/master..HEAD`（`f0ba686..0d07087`，19 个提交）执行了四路只读审计：C++ 服务端/API/安全/脚本、Android、Web/文档事实核验、跨端安全与测试有效性；另用真实浏览器（Vite + 实际页面）复现了启动页对比度与侧栏折叠问题，并核查了 Windows 端服务管理/引擎启动能力的仓库现状。审计结论一致：核心密码学原语（HMAC/HKDF/PBKDF2/AEAD 会话与单调序号）、PSK 握手、RFC 6455 编解码、Token 摘要存储与作用域矩阵、Android 离线 PIN 慢哈希与锁屏组件本身质量较好；主要问题集中在**生产入口未装配、流式/WS 安全旁路、Store 复合写与并发竞态、Android 后台状态机失效与数据正确性、Web/Android 真实界面未被视觉验证、服务管理能力缺失以及文档/验收口径失真**。

同时确认：当前仓库**没有**可用的“服务管理/页面启动本地引擎”实现；`docs/plans/2026-12-06-portable-bundle-plan.md` 设计过的 `vf-launcher` 尚未开工（全部步骤未勾选），旧 Win32 窗口已按 `docs/designs/web-spa-feature-parity.md` 下线。生产 Web SPA 由 `win_local_service` 自身托管，服务未启动时浏览器无法打开生产页面；开发模式 Vite 仅代理 `/api`，会显示 502。浏览器页面也不能直接拉起本机 exe，必须有一个独立的本地守护/启动器或系统服务。另经源码确认，`win_local_service_main.cpp` 从未注入助手运行时依赖，真实服务下 `/api/v1/assistant/*` 与 `/ws/assistant` 恒为 503。

## 2. 目标、非目标与总原则

### 2.1 目标

- 将审计发现的全部 Critical / Important / Minor 问题与既有未完成缺口汇总为可追踪清单，并为每项指定修复波次或明确的保留归属。
- 按风险优先完成四波修复：Wave 1 运行时与安全基线、Wave 2 本地守护/服务管理与 Web 控制面、Wave 3 Web 与 Android UI 重做、Wave 4 既有功能缺口与验收/文档收口。
- 保持文档单一事实源与可追溯性：总纲引用既有设计；已完成或被取代的规格/计划规范迁入 `archive/` 并更新索引与链接；活跃计划不被吞并或重复设计。
- 建立不依赖 mock 假绿的验证闭环：真实 `win_local_service` 启动装配冒烟、真实浏览器计算样式/交互断言、Android 行为/布局契约与真机逐屏检查清单。

### 2.2 非目标

- 不改变核心算法、模型权重、许可证边界或 `src/cpp` 识别主链路；不引入新的重型前端/Android UI 依赖。
- 不在本总纲内重新设计 M4-6（活体检测暂停）、M4-7（Linux/ARM 与 V4L2 硬件验收）、M4-9 剩余真机项、便携包打包细节或文档治理 G4 拆迁；它们继续由各自活跃计划跟踪，本总纲仅定义需要衔接的接口（如守护进程供便携启动器调用）。
- 不以自动化测试通过冒充真机通过；无在线 RK3288 时相关真机项保持阻塞记录。

### 2.3 总原则

- **安全默认 fail-closed，不静默降级**：缺失依赖返回明确错误码/事件日志，不出现假成功；所有错误路径保持无泄漏（PIN/PSK/Token 不写日志）。
- **单一事实源**：每个问题的行为定义只保留在本总纲的波次章节；既有设计只引用不复制，历史归档只做 `status=snapshot` 与机械修链。
- **先红后绿与真实路径**：每波实施计划必须包含失败测试/真实复现、最小实现、真实服务/浏览器/设备证据；不得只做源码字符串断言替代行为覆盖。

## 3. 文档衔接与归档方案

### 3.1 文档关系

- 基线架构：[2026-12-06-assistant-terminal-phase1-design.md](../specs/2026-12-06-assistant-terminal-phase1-design.md)（活跃 living；Phase 1 主设计，本总纲修复其实现与验收缺陷并补注引用）。
- 上游演进：[2026-12-05-vision-core-service-evolution-design.md](../specs/2026-12-05-vision-core-service-evolution-design.md) 与 [2026-12-05-vision-core-service-evolution-plan.md](../plans/2026-12-05-vision-core-service-evolution-plan.md)（保持活跃，M4-6 暂停、M4-7 硬件阻塞、M4-9 部分真机项仍在其中）。
- 服务管理/启动器衔接：[2026-12-06-portable-bundle-design.md](../specs/2026-12-06-portable-bundle-design.md) 与 [2026-12-06-portable-bundle-plan.md](../plans/2026-12-06-portable-bundle-plan.md)（保持活跃，**选项 A**：`vf_service_guard` 仅面向 Windows 且支持 `--portable`/`--data-dir`；`2026-12-06-portable-bundle-plan.md` 排在 Wave 2 之后，Windows 便携包内置 `vf_service_guard.exe` 并由 `vf-launcher.bat` 统一调用，Linux 便携包保持 `vf-launcher.sh` 直接管理 `linux_local_service`，`/api/v1/service/*` 在 Linux 返回 `503 service_guard_unavailable`）。
- 文档治理衔接：[2026-12-06-docs-governance-consolidation-design.md](../specs/2026-12-06-docs-governance-consolidation-design.md) 与 [2026-12-06-docs-governance-consolidation-plan.md](../plans/archive/2026-12-06-docs-governance-consolidation-plan.md)（保持活跃；阶段一已完成，**阶段二 Wave G4 必须排在本总纲 Wave 1–4 与 `2026-12-06-portable-bundle-plan.md` 全部落地之后**再执行，防止提前拆迁 `docs/windows-web-spa/` 打碎 Wave 2/4 Allowlist；本总纲归档动作与其 `status=snapshot` + 修链规则一致）。

### 3.2 归档清单（本次执行）

迁入 `docs/specs/archive/` 并改 `status=snapshot`：
- `2026-10-17-rtmp-hidden-preview-design.md` → `archive/2026-10-17-rtmp-hidden-preview-design.md`（M4-5 正式功能已落地，剩余真机项由 1205 计划 M4-9 跟踪）。
- `2026-12-20-assistant-lock-unlock-escape-design.md` → `archive/2026-12-20-assistant-lock-unlock-escape-design.md`（A 组修复并入本总纲 Wave 3/Wave 4）。

迁入 `docs/plans/archive/` 并改 `status=snapshot`：
- `2026-12-06-assistant-terminal-phase1-plan.md` → `archive/2026-12-06-assistant-terminal-phase1-plan.md`（15 张任务卡均已有完成记录；验收缺陷与既有缺口转入本总纲）。
- `2026-12-21-assistant-lock-unlock-escape-plan.md` → `archive/2026-12-21-assistant-lock-unlock-escape-plan.md`（A-Fix-1/2/3 已提交；A-Fix-4 真机复测转入 Wave 4 验收清单）。

所有迁移文件同步修正内部相对链接，更新 `docs/index.md` 的活跃/归档表，以及全仓引用这些路径的文档与注释；归档文件只保留历史内容与 `status=snapshot`，不再继续追加实施勾选。

## 4. 完整问题清单（去重）

严重度沿用审计口径：Critical/Important 必须在对应波次修复或由用户明确延期；Minor 可并入同波次顺手修复或登记 Wave 4 卫生项。

### 4.1 Win 服务运行时、API 与安全

| ID | 级别 | 问题（含定位） | 波次 |
|---|---|---|---|
| R-01 | Critical | `win_local_service_main.cpp` 未装配 `ScopedTokenRegistry`/`AssistantStore`/`AssistantWsHub`/`WeatherFetcher`/`HolidayTableLoader`/WS handler，生产助手 REST 与 `/ws/assistant` 恒 503；能力矩阵却宣称可用 | W1 |
| R-02 | Important | `/api/faces/stream`、`/api/v1/preview.mjpeg` 与 `/api/v1/faces/stream` 绕过作用域矩阵，L0/L1 Token 可访问 | W1 |
| R-03 | Important | `/ws/assistant` 无 Origin/Sec-Fetch-Site 校验，未认证即可拿 101 与挑战并占满 64 连接配额（跨站 WS 与资源耗尽） | W1 |
| R-04 | Important | `AssistantWsHub` `handleUpgrade` 退出与 `sendEncryptedToNode` 未同步，fd 关闭/复用竞态 | W1 |
| R-05 | Important | `AssistantHttpHandlers` 读-改-写跨多次锁导致待办丢更新、卡片配额/策略并发覆盖，且落盘失败未回滚内存 | W1 |
| R-06 | Important | 审计日志丢失 Token 身份归属；`source` 客户端自报，L1 可伪造 `builtin.weather` 上锁屏 | W1 |
| R-07 | Important | L1 待办写入面缺少单条/总数/频次配额与限流（仅卡片有配额） | W1 |
| R-08 | Important | `assistant_pair_nodes.py` 在 Windows 上 `0600` 无效、`.gitignore` 未忽略含 PSK 产物、`--force` 非原子 | W1 |
| R-09 | Important | 服务端 PIN 仅检查非空/≤64，无最小长度；同 `version` 覆盖成功而 Android 拒绝 `<=`，两端状态分歧 | W1 |
| R-10 | Important | `AssistantStore::setRegularPin`/HTTP handler 与 Android 退避/版本语义需统一（见 R-09、A-07） | W1 |
| R-11 | Minor | `handleAssistantIssueToken` 双重 `saveAtomic`，失败返回 500 但内存/首次落盘已生效 | W1 |
| R-12 | Minor | JSON 数值无范围校验即 `llround`/窄化；`doc_rev` 可由 L1 客户端任意覆盖 | W1 |
| R-13 | Minor | `verifyPinEnvelope` 无 `iterations` 上限与输出长度校验；`AssistantAeadSession` 密钥/明文副本未析构擦除 | W1 |
| R-14 | Minor | `HolidayTableLoader` 无锁；`config/holidays_sample.json` 疑似漏 2026-02-14 补班（改动前须核对官方安排） | W1 |
| R-15 | Minor | WS 握手用朴素字符串查找而非 `JsonLite`；未认证连接无节流；客户端帧未要求掩码测试缺口 | W1 |
| R-16 | Minor | 死代码 `requestAuthorized`/未使用 `matchedLabel`；`test_assistant_ws.cpp`/`http_api` 缺多类边界用例 | W1 |
| R-17 | Minor | `docs/security/auth-model.md` §3.6 已登记 DNS rebinding 残余风险，但缺少“非回环明文 HTTP（无 TLS）传输 Bearer Token/PIN 窃听风险”边界；Wave 1 流作用域/Origin/L1 能力位改动需同步更新 §9；设计 §8.1 的 DPAPI 描述与实现不一致 | W1（`auth-model.md`）/ W4（设计 §8.1） |
| R-18 | Minor | OpenAPI 新助手端点缺 requestBody/错误码，E2E“跨端回环”措辞夸大 | W4 |

### 4.2 Android 锁屏、同步与数据正确性

| ID | 级别 | 问题（含定位） | 波次 |
|---|---|---|---|
| A-01 | Critical | `DeviceLockStateMachine.tick()` 只在 `AssistantHomeActivity` 前台 ticker 中调用；`onPause()` 移除 ticker 后切后台/投屏/原桌面永不自动回锁 | W1 |
| A-02 | Important | 本地编辑已有待办（勾选/删除/改标题）不更新 `lastWriter`，冲突排序与归属错误 | W1 |
| A-03 | Important | `TraditionalAlmanacProvider` 按 UTC 日期/时辰计算，UI 按 UTC+8 显示，跨日 8 小时错位且时辰柱恒偏 8 小时 | W1 |
| A-04 | Important | `AssistantWsClient` close 与 readLoop/sendJson 竞态可抛未捕获 NPE 杀进程；加密在写锁外导致并发序号乱序断连（嵌入式服务端同） | W1 |
| A-05 | Important | `AssistantWsProtocol.extractJsonString` 不反转义，含引号/反斜杠/换行的待办跨端往返损坏 | W1 |
| A-06 | Important | `NodeSyncCoordinator` 持锁做阻塞握手且 100ms 无退避重试，主线程 `publishLocalTodoChange` 可被拖住 | W1 |
| A-07 | Important | `FaceUnlockGate` 对 `REJECTED_NOT_AUTHORIZED` 不计窗口失败/退避 | W1 |
| A-08 | Important | `OfflinePinVerifier` 失败计数/退避仅内存，Activity 重建或进程重启清零；`OfflinePinVerifier` synchronized 持锁过久 | W1 |
| A-09 | Minor | `KioskLockController` `setLockTaskPackages` 失败仍 `startLockTask` 且失败路径不回退 | W1 |
| A-10 | Minor | `readAndClearPin` 经不可擦除 `String` 副本；PIN 明文驻留堆 | W1 |
| A-11 | Minor | `FeedCardViewModel.setCards` 未知接收时刻退化为当前时间（旧数据误标“刚刚更新”） | W1 |
| A-12 | Minor | `AssistantHomeActivity` 每秒整表重建待办、重复计算黄历；`render()` 天气/节假日同时写入 brief/extension 造成重复 | W3 |
| A-13 | Minor | `NodeConfig.utcClockMs` 默认 `() -> 0L` 使锚点回退死代码；Home 收自身包名误标后台态 | W1 |
| A-14 | Minor | `sanitizeReason` 未处理 U+2028/U+2029 等 Unicode 控制字符 | W1 |
| A-15 | Minor | `AssistantLockActivity.onDestroy` 无条件置全局 `lockScreenActive=false` 可清掉另一实例；逃生标记接收器可被具备 `/data/local/tmp` 写权限的本地应用伪造 | W1 |
| A-16 | Minor | `AssistantEmbeddedWsServer` 每连接裸起线程无并发上限 | W1 |
| A-17 | Minor | `android-boundary-contract.test.js` 服务正则仍截断且无障碍断言未收敛块内；多处源码字符串断言/自证常量测试假绿 | W1（边界契约正则收敛） |
| A-18 | Minor | `AssistantExitKioskReceiverTest`/`AssistantBootReceiverTest` 未覆盖 `onReceive` 真实行为，仅子串守卫（受无 Robolectric 限制，需在注释与计划标注边界） | W1（注释边界标注） |

### 4.3 Web UI、服务管理与文案

| ID | 级别 | 问题（含定位） | 波次 |
|---|---|---|---|
| W-01 | Important | 启动页固定深色渐变，错误态 antd `Result` 使用浅色主题深色文字，几乎不可读（真实浏览器已复现） | W3 |
| W-02 | Important | 侧栏收起后品牌标题/副标题仍渲染，逐字换行；概览与桌面助手复用同一 `AppstoreOutlined` 图标 | W3 |
| W-03 | Important | 策略表单 `Number(...)\|\|0` 将非法输入静默发为 0（关闭自动回锁/人脸阈值归零），无 `busy` 防连点 | W3 |
| W-04 | Important | 仓库无服务管理页/API/守护进程；管理页面无法启动 Win 本地引擎；`win_local_service` 也未装配助手 API | W1（助手装配）/ W2（守护与管理页） |
| W-05 | Minor | 待办删除失败使用 `assistant.todos.updateFail`；`pinValue.trim()` 与原样 PIN 不一致；写操作缺防连点 | W3 |
| W-06 | Minor | 签发 Token 明文常驻组件状态到下次签发/卸载；刷新列表不清除 | W3 |
| W-07 | Minor | 助手单测/ Cypress mock 全部接口，未验证 `AssistantApi` URL/方法/Authorization 与“仅调用一次”；Cypress 重试用例耦合 StrictMode 双挂载 | W3（`AssistantApi` 断言与重构） |
| W-08 | Minor | `App.tsx` 注释仍写 600KB 预算（实际 700KB，eager 653.8KB） | W4 |
| W-09 | Minor | `capability-matrix.md` 漏列既有 PersonsPage；`CREDITS.md` 未登记 tyme4j；OpenAPI 新端点响应不完整 | W4 |
| W-10 | Minor | 生成物 `table-*.js` 行尾空白；配对产物未入 `.gitignore` | W1（`.gitignore`）/ W4（生成物空白清理） |

### 4.4 文档事实与验收口径

| ID | 级别 | 问题（含定位） | 波次 |
|---|---|---|---|
| D-01 | Important | `rk3288-device-acceptance.md` §7 前导仍写“未执行实机”与 §7.1/7.2/7.3 两机记录矛盾；命令名（函数名 vs CLI 子命令）及 `provision` 无障碍组件证据与实际脚本不一致 | W4 |
| D-02a | Important | `scripts/assistant_adb_ops.py` 无障碍组件常量缺 `Lock` 且 `provision` 覆盖已有无障碍服务列表；需补 Manifest 交叉测试 | W1 |
| D-02b | Important | 验收指南中命令名与 `provision` 无障碍组件证据与修订后脚本不一致 | W4 |
| D-03 | Important | Phase1 living 设计 §4.3 声称节假日表导入、天气城市配置、PIN 吊销、待办标题/备注编辑等未实现功能，未标注延期 | W4 |
| D-04 | Important | 文档治理设计头部仍称“尚未生成实施计划/未执行”，与阶段一已完成状态矛盾 | 已于 2026-12-21 修订修正（W4 复核） |
| D-05 | Minor | `docs/security/auth-model.md` §3.6 缺非回环明文 HTTP（无 TLS）传输 PIN/Token 窃听风险边界；设计 §8.1 DPAPI 口径不一致 | W1（`auth-model.md`）/ W4（设计 §8.1） |
| D-06 | Minor | 缺少真实 win 服务启动冒烟与真实浏览器视觉验收；此前“测试通过”仅覆盖 mock/源码契约 | W1/W2/W3 |
| D-07 | Minor | 文档归档后旧路径（`docs/plans`/`docs/specs` 活跃表、全仓相对链接）需同步，否则 `xref` 阻断 | 本次归档+W4 |

### 4.5 既有计划遗留缺口（原计划归档后转入本总纲）

| ID | 级别 | 问题/缺口 | 波次 |
|---|---|---|---|
| E-01 | Important | 2A 人脸识别回调未接线，按钮文案误导；无授权白名单/模型/模板实测 | W4（UI 禁用态 W3） |
| E-02 | Important | 15s 前在座复核回调固定返回 false，未接入相机识别 | W4 |
| E-03 | Important | `NodeSyncCoordinator` 未启动、无 PSK/节点导入流程、`anchor_utc_ms`/PIN 信封/`node_id` 无应用内写入方、天气/节假日卡片未注入 `FeedCardViewModel` | W4 |
| E-04 | Important | A 组真机复测（字母 PIN、常规 PIN、无标记/非锁定态门禁、运行时逃生不回拉）及新 UI/2A/15s/P2P 真机验收尚未执行 | W4 |
| E-05 | 保留 | M4-6 暂停、M4-7 硬件阻塞、M4-9 真机部分项保留在 1205 活跃计划，不在本总纲重复设计 | 外部活跃计划 |

## 5. 分波修复设计

### 5.1 Wave 1：运行时与安全基线

**本地服务端（Windows / Linux 共享入口 `win_local_service_main.cpp`）**
- `cmake/linux.cmake` 的 `linux_local_service` 与 `win_local_service` 共用 `src/service/app/win_local_service_main.cpp`，新增 `AssistantRuntime` 源文件必须**同步加入 `cmake/windows.cmake` 与 `cmake/linux.cmake`**。
- 新增 `AssistantRuntime` 由 `win_local_service_main.cpp` 在配置/事件初始化后、`http.start()` 前构造并持有：加载/创建 `ScopedTokenRegistry` 与 `AssistantStore`（持久化路径按平台落盘：Windows 走受保护用户目录，Linux 遵循 XDG 与 `0600` 权限；失败时对应能力 fail-closed 并写事件日志，不拖垮主 HTTP/相机）、解析配对 PSK 配置（`laptop_assistant_pairing.json`/节点 PSK，绝不打印密钥）、创建 `AssistantWsHub`/`WeatherFetcher`/`HolidayTableLoader`，仅调用 `HttpFacesServer` 现有 setter（`setScopedTokenRegistry`、`setAssistantStore`、`setAssistantWsHub`、`setAssistantWeatherFetcher`、`setWsAssistantSessionHandler`）；`HttpFacesServer` **无 `setHolidayTableLoader`**，`HolidayTableLoader` 由 `AssistantRuntime` 后台刷新循环消费并写入 `AssistantStore`，循环使用单调时钟，关闭时按反序 join。
- `HttpFacesServer::handleClient` 在 `stream::isStreamRequest(...)` 分支入口统一校验 `callerScope == AuthScope::Admin`（覆盖 `/api/faces/stream`、`/api/v1/faces/stream` 与 `/api/v1/preview.mjpeg` 全部 3 条路径），L0/L1 返回 403；`/ws/assistant` 拒绝非本机/跨站 `Origin` 与 `Sec-Fetch-Site: cross-site`，限制并发未认证握手（预认证配额/短超时），握手帧改用 `JsonLite` 解析并补负向测试。
- `AssistantWsHub::handleUpgrade` 退出前在 `conn->txMu` 内置 `connected=false` 并移除连接；`sendEncryptedToNode` 发送失败在锁内置断开，防止 fd 关闭/复用竞态。
- `AssistantStore` 增加原子复合操作：待办创建/更新/删除、策略更新、卡片配额（含来源/可见性门禁）、PIN 版本更新均在单一锁内完成“校验→修改→原子写穿落盘”，写盘失败回滚内存；重复的 handler 侧读改写与二次 `saveAtomic` 删除。所有数值字段做有限范围校验；L1 待办增加 title/note 长度、总条数与每 Token 频次配额并返回 429/413；服务端 PIN 要求长度 ≥6 且版本必须严格大于现有值，Android 同版本拒绝语义保持一致。
- `EndpointContext` 增加 `callerLabel/tokenId` 并写入审计；L1 Token 增加 `allow_public_lockscreen` 能力位（签发默认 false，仅 Admin 可授予），公开锁屏卡片必须由 Admin 或该能力 + 允许来源签发；禁止客户端自报 `source` 绕过。
- 密码学、安全规格与脚本加固：`verifyPinEnvelope` 限制迭代上限与输出 32 字节；AEAD 会话析构擦除密钥与明文副本；`HolidayTableLoader` 加锁；Windows 配对脚本用 `icacls` 收紧 ACL、`.gitignore` 登记三份产物、`force` 原子替换；`assistant_adb_ops.py` 无障碍组件常量与 Manifest 对齐、保留已有无障碍服务列表并补 Manifest 交叉测试（`D-02a`）；清理死代码 `requestAuthorized`/未使用 `matchedLabel`（`R-16`）；**随 Wave 1 同步更新 `docs/security/auth-model.md` §3.6/§9**（补充非回环明文 HTTP 窃听风险边界、流式端点作用域、`/ws/assistant` Origin/Sec-Fetch-Site 与 L1 `allow_public_lockscreen`）。

**Android**
- 新增进程级锁控制器 `AssistantLockController`（或由 `AssistantLockAccessibilityService` 持有的共享状态机 + 定时器）：`DeviceLockStateMachine` 与 `tick()` 不再由 Activity ticker 独占；Activity `onPause/onDestroy` 不停止计时；后台/投屏切离后按单调时钟到 5 分钟触发 `lockNow()` 并由控制器拉起 `AssistantLockActivity`（Device Owner/LockTask 约束保持）；未启无障碍或进程被系统回收时需明确降级/恢复边界（如依赖 `onStart`/`onResume` 补做 `tick()` 与重新注册，绝不假装持续锁定）；拉起 `AssistantLockActivity` 时必须先置锁定态引用计数并使用 `FLAG_ACTIVITY_NEW_TASK | FLAG_ACTIVITY_SINGLE_TOP | FLAG_ACTIVITY_REORDER_TO_FRONT`，与 A-15 引用计数协调防止旧实例 `onDestroy` 误清全局锁标志；`AssistantHomeActivity` 仅作为视图订阅状态，`onUserActivity`/前台包名事件驱动同一实例。
- 数据与同步修复：待办编辑路径写 `lastWriter = localNodeId()`；`TraditionalAlmanacProvider` 与 `AssistantUiPresenter` 统一 UTC+8 日期/时辰计算并补跨 UTC 日界用例；`AssistantWsClient`/`AssistantEmbeddedWsServer` 用统一锁包住加密+发送并同步 close，读线程捕 `RuntimeException`；`AssistantWsProtocol` 完整 JSON 反转义；`NodeSyncCoordinator` 连接移出全局锁、单调时钟指数退避、发布待办改异步队列、`utcClockMs` 默认回退锚点；`FaceUnlockGate` 对白名单外已识别人脸每窗口计 1 次失败；`OfflinePinVerifier` 状态持久化（结合 boot-aware 单调锚点防止重启清零）并按锁外计算 PBKDF2；`KioskLockController` 仅 `packagesSet` 成功才 `startLockTask`，失败回退；`readAndClearPin` 直接逐字符拷贝后清空 `Editable`；`sanitizeReason` 过滤 Unicode 行分隔符；`onDestroy` 锁定标志引用计数；修复 Home 包名误判与嵌入式 WS 并发上限；收敛 `android-boundary-contract.test.js` 服务正则（`A-17`）并在无 Robolectric 测试中注释标注边界（`A-18`）。
- 测试：真实 `win_local_service_main` 启动冒烟（临时端口/配置/数据目录，验证 `/api/v1/assistant/*` 非 503、`/ws/assistant` 可握手）；流作用域/WS Origin/配额/close-send 并发竞态测试；Store 并发/落盘失败回滚/配额测试；Android 假时钟后台回锁、writer、时区、WS 竞态、JSON 特殊字符、PIN 退避持久化回归；RAII/层依赖/OpenAPI/Mirror/Android 边界/文档门禁。

### 5.2 Wave 2：本地守护/启动器与 Web 服务管理

- 新增、与 `win_local_service.exe` 同目录安装的 **Windows 专属** C++ 目标 `vf_service_guard.exe`（仅加入 `cmake/windows.cmake`）：
  - 以 `CreateProcessW`（带 `CREATE_NEW_PROCESS_GROUP`）启动并托管 `win_local_service.exe`，参数透传（支持 `--portable` / `--data-dir <path>`）；Windows Job Object `KILL_ON_JOB_CLOSE` 确保守护退出不留孤儿；单实例命名互斥量；日志重定向到受控文件（脱敏、限长）。
  - 严格支持 **`--portable` 与 `--data-dir <path>`**：非便携模式下 token 与日志落入 `%LOCALAPPDATA%` 私有目录并收紧 ACL；**便携模式下 token 与日志全部收口至 `<dataDir>/guard/`**，严禁写入宿主机 `%LOCALAPPDATA%`（保持便携包 B2 零残留）。
  - 以受控循环监控子进程与 `/api/v1/health`；异常退出按单调时钟 1s→2s→5s→10s→30s 退避自动重启；人工 Stop 后不自动重启；Stop **采用 Win32 具名退出事件（Named Event）或专用内部关闭通道**通知 `win_local_service.exe` 置退出标志优雅收尾，超时后再 `TerminateProcess`（避免裸 `GenerateConsoleCtrlEvent` 误杀守护自身或对无控制台子进程失效）。
  - 仅绑定 `127.0.0.1` 的控制 HTTP：`GET /api/guard/status`、`POST /api/guard/engine/start|stop|restart`、`GET /api/guard/logs?tail=N`。首次启动生成 32 字节随机持久主 token，按模式写入 `%LOCALAPPDATA%` 私有目录（收紧 ACL）或 `<dataDir>/guard/`；全部控制 API 常量时间校验 `X-VF-Guard-Token`；写操作校验 `Host`/`Origin`/`Sec-Fetch-Site`（回环白名单），拒绝非 loopback 绑定；不执行 shell 拼接、子进程 exe 固定为同目录。
  - 守护内嵌极简常驻管理页（同源，禁止跨源读取）：引擎停止时仍可在 `http://127.0.0.1:<guard_port>/` 查看状态、启动引擎、跳转主控制台；**`GET /` 绝不回显磁盘持久 `X-VF-Guard-Token`**，改用进程内存短期会话 token（或启动时控制台打印一次性回环会话链接换取），响应强制带 `Cache-Control: no-store`、`X-Frame-Options: DENY` 与 `Content-Security-Policy: frame-ancestors 'none'`。
  - **RAII 词法门禁**：若守护源码置于 `src/service/`，须复用 `SocketGuard` 并对 `HANDLE`/Job Object 做 RAII 包装，确保阻断门禁 `scripts/check-raii-violations.py` 维持 0 违规。
- 共享服务路由新增 Admin 作用域 `/api/v1/service/status|start|stop|restart`，通过 `ServiceGuardClient` 用守护 token 访问本地控制 API；非 Windows 平台（Linux `linux_local_service`）经平台编译隔离/空守护配置优雅返回 `503 service_guard_unavailable`，守护不可用时亦返回 `503 service_guard_unavailable`；同步更新 OpenAPI 与 `docs/designs/web-spa-feature-parity.md`。
- Web SPA 新增懒加载 `#/service`「服务管理」页：侧栏独立入口（使用与概览/助手不同的图标）、中英双语、懒加载 chunk 保持首屏 eager ≤700KB；展示守护/引擎状态（PID、端口、版本、运行时长、最近退出原因、健康状态），提供重启/停止（二次确认）/启动操作（经 Admin API 或跳转守护内嵌页），错误与禁用态清晰。
- 便携包衔接（**选项 A**）：`2026-12-06-portable-bundle-plan.md` 排在 Wave 2 之后；Windows 便携包将 `vf_service_guard.exe` 纳入 `COMPONENT vf_portable`，由 `vf-launcher.bat` 统一调用并透传 `--portable`/`--data-dir`（不写宿主机 `%LOCALAPPDATA%`）；Linux 便携包保持 `vf-launcher.sh` 直接管理 `linux_local_service`（不依赖 `.exe` 守护）。

### 5.3 Wave 3：Web 与 Android UI/UX 重做

**Web**
- `SplashPage` 使用 antd `theme.useToken()` 驱动背景渐变/文字/按钮/Result 色（明暗主题分别验证），消除深色背景配浅色主题黑字；加载与错误态均检查对比度（WCAG AA 目标）。
- `MainLayout` 改为受控 `collapsed`，`collapsedWidth=64`；收起时隐藏品牌文字、显示居中紧凑品牌图标（不换行），为「桌面助手」换独立图标（如 `DesktopOutlined`）并提供 aria/tooltip；侧栏菜单收起只显示图标且不截断。
- 管理页修复：策略表单严格校验（`autoLockIdleSec` 1–86400、`faceLockThreshold` 0–1、非法阻止提交并展示字段错误），写操作 `busy` 防连点；待办删除独立 i18n key；Token 明文可清除/刷新清空；PIN 提交不 trim、长度与后端一致；修复 App.tsx 预算注释。
- 服务管理页 `#/service` 使用统一 Card/Descriptions/Button 设计，与主题 token 一致。

**Android（两套 1920×1080 横屏布局完整重做）**
- 新增 `Theme.VfAssistant`（派生自深色 AppCompat NoActionBar，仅两个 Activity 使用）：`colors.xml`（背景/卡片/主次文字/主按钮/危险按钮）、`dimens.xml`（32dp 外边距、12/16dp 间距、≥64dp 触控高度）、`styles.xml`（Primary/Secondary/Danger Button、Card、标题/正文/辅助文本）、`strings.xml`（所有助手文案）与卡片/按钮 drawable；不再使用默认未风格化 AppCompat 按钮与硬编码字号。
- 锁定态布局：左右卡片化（时间与状态卡、今日黄历卡），公开天气/节假日卡片带统一空态；未校准时仅显示一条统一的「时间待校准 · 黄历暂停翻日」主提示（保留 `tv_lock_date/clock_source/wait_banner` 的必要语义但避免四处重复）；底部独立解锁面板：锁定提示、人脸按钮（2A 未接线时禁用并写「人脸解锁（待接入）」，Wave 4 接线后启用）、单行密文 PIN 输入框（`textPassword|textNoSuggestions`、`maxLength=64`、`maxLines=1`、`actionDone|flagNoExtractUi`）、常规/保底 PIN 按钮分区与间距、面板内校验结果提示。
- 解锁态布局：左栏卡片流（时间、公开摘要、黄历摘要+展开按钮、扩展卡片区），修正 Activity 渲染避免天气/节假日同时出现在摘要与扩展区；右栏待办卡片（标题+数量、复选框/标题/备注/冲突标签、可见编辑与删除按钮、底部新增行，编辑不再只藏长按）；底栏主次分区：一键锁屏为主按钮，切后台/原桌面、投屏 spacedesk、同步状态、视觉设置加间距；「切后台/原桌面」改为明确 HOME Intent，同步状态改为状态徽标/详情而非仅 Toast，按钮文案与实际动作一致。
- 验证：Web 新增 Cypress 计算样式/布局断言（启动页明暗主题 error/loading 对比度、侧栏折叠宽度与不换行、`#/service` 交互）及真实浏览器冒烟；Android 增加 Presenter/渲染回归与布局资源契约（确认禁用态/无重复文案/主题应用），重做布局必须保留 `AssistantUiPresenterTest.java` 与 `AssistantExitKioskReceiverTest.java` 守卫的关键 View ID 与调用边界（`btn_face_unlock`、`btn_pin_regular`、`btn_pin_emergency`、`buildLockUiState`，且锁屏 Activity 严禁出现 `buildUnlockedCards` / `listTodos(`），并在验收指南登记明暗/校准两状态逐屏截图检查项。

### 5.4 Wave 4：既有功能缺口、真机验收与文档收口

- **2A 人脸解锁**：在不触碰 `src/cpp` 前提下新增 Android 识别事件桥（把相机/识别结果转为 `FaceUnlockGate.onRecognitionEvent`），授权白名单从锁屏策略读取；点击人脸按钮仅开启 10s 窗口并按需启停相机，成功解锁后停采；未配置模型/模板时明确显示能力缺失，按钮保持禁用；补事件驱动单测与真机验收步骤。
- **15s 前在座复核**：在 Wave 1 的进程级锁控制器上实现有界异步复核（15s 前唤醒→收到授权识别则续期并停采；超时/未授权到点锁屏），由假时钟/假识别事件和真机验证。
- **双机同步接线**：`NodeSyncCoordinator` 在配置导入后启动并随应用/服务生命周期管理；扩展配对运维流程将 `node_*_import.json`（`node_id`/peerPsks/emergencyPin 信封）安全导入设备私有存储（不打印明文/PSK），补齐 `anchor_utc_ms`/PIN 信封/`node_id` 写入方与天气/节假日 `FeedCardViewModel` 注入；同步状态真实展示。
- **真机验收（原 A-Fix-4 及 Phase1 遗留）**：两台 RK3288 可用时验证字母/常规 PIN、无标记/非锁定态广播门禁、运行时 `EXIT_KIOSK` 回 Launcher 且无障碍不回拉、新 UI 逐屏视觉检查、2A/15s 复核、双机离线 P2P/重连合并；无设备时保持阻塞记录。
- **文档/验收修正**：更新 `rk3288-device-acceptance.md` §7 前导/命令名/provision 证据（`D-02b`，复核 W1 的 `assistant_adb_ops.py` Manifest 交叉测试结果）；更新 Phase1 设计 §4.3 实现范围与延期项、设计 §8.1 DPAPI 口径（`R-17`/`D-05`）、复核文档治理设计头部状态（`D-04`）、`capability-matrix`（PersonsPage）、`CREDITS.md`（tyme4j）、OpenAPI 响应/错误码；清理生成物空白（`W-10`）；修正 `docs/index.md` 与全仓归档链接。

## 6. 验证与验收总表

| 阶段 | 必跑门禁/证据 | 不通过即阻止 |
|---|---|---|
| 本次文档改动 | `node scripts/docs-sync-audit.js`（含 xref）、`git diff --check`、`docs/index.md` 条目与归档存在性 | 是 |
| Wave 1 | 真实 `win_local_service_main` 启动冒烟；服务单元/GTest 并发与安全负向用例；WSL `linux_local_service`/CTest；Gradle 全量单测/lint；Node/Python 契约；`docs-sync-audit`；RAII/层依赖 | 是 |
| Wave 2 | `vf_service_guard` 单测/桩引擎集成 + 真实 Windows 守护/服务启动冒烟（含 `--portable` 不写 `%LOCALAPPDATA%` 校验）；WSL `linux_local_service` 编译与 `linux_service_smoke` 回归；`python3 scripts/check-raii-violations.py`；OpenAPI 镜像；`pnpm` lint/test/build/bundle:check；Cypress `#/service` | 是 |
| Wave 3 | Web `pnpm lint/test/build/bundle:check` + 真实浏览器/Cypress 计算样式断言；Gradle 单测/lint；Android 资源/布局契约；无在线设备时真机截图项登记阻塞 | 是（自动化）；真机项诚实阻塞 |
| Wave 4 | 上述全部回归 + RK3288 真机验收记录；文档事实审计；明确未验证边界 | 是 |

## 7. 文件影响与后续计划

- 本总纲规格：`docs/specs/2026-12-21-audit-remediation-design.md`；四波独立原子化实施计划已生成，各波 Allowlist 互不重叠：
  - Wave 1（运行时与安全基线）：[2026-12-21-audit-remediation-wave1-plan.md](../plans/2026-12-21-audit-remediation-wave1-plan.md)
  - Wave 2（Windows 守护进程与 Web 服务管理）：[2026-12-21-audit-remediation-wave2-plan.md](../plans/2026-12-21-audit-remediation-wave2-plan.md)
  - Wave 3（Web 与 Android UI/UX 重做）：[2026-12-21-audit-remediation-wave3-plan.md](../plans/2026-12-21-audit-remediation-wave3-plan.md)
  - Wave 4（既有缺口接线、真机验收与文档收口）：[2026-12-21-audit-remediation-wave4-plan.md](../plans/2026-12-21-audit-remediation-wave4-plan.md)
- 本次同步执行归档：`docs/specs/archive/2026-10-17-rtmp-hidden-preview-design.md`、`docs/specs/archive/2026-12-20-assistant-lock-unlock-escape-design.md`、`docs/plans/archive/2026-12-06-assistant-terminal-phase1-plan.md`、`docs/plans/archive/2026-12-21-assistant-lock-unlock-escape-plan.md`，并更新 `docs/index.md`、相关活跃文档引用与全部受影响相对链接。
- 后续每波计划必须列出 Allowlist、RED→GREEN 用例、验证命令、边界/阻塞说明与提交草案；未获用户确认不执行提交。
