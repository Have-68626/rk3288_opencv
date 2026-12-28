<!-- DOCSYNC_DOC
type=plan
status=living
as_of=2026-12-28
-->

# 全链路审计修复 Wave 4 实施计划：既有缺口接线、真机验收与文档收口（面向弱执行模型 SOP 版）

> **For agentic workers:** REQUIRED SUB-SKILL: Use `superpowers:subagent-driven-development` (recommended, 每卡独立子代理实施 + 独立审校) or `superpowers:executing-plans` 按复选框（`- [ ]` → `- [x]`）逐卡推进。本手册兼容较弱执行模型 **`deepseekv4.1flash1017`**；开工前须先完整阅读 [项目 AI 助手协作指南](../../AGENTS.md)、[全链路审计修复总纲](../specs/2026-12-21-audit-remediation-design.md) §5.4 与本卡 Allowlist 全部已存在文件。
>
> **Goal:** 在 Wave 1–3 基线上闭环个人桌面助手剩余既有缺口（2A 人脸解锁事件桥、锁前 15s 在座复核、双机 P2P `NodeSyncCoordinator` 启动与导入接线），在 RK3288 双机可用时执行完整真机验收（无设备则诚实记录阻塞），并一次性收口全部文档事实偏差、台账、OpenAPI 响应与生成物行尾空白，完成后交接给 [绿色便携包计划](2026-12-06-portable-bundle-plan.md) 与 [文档治理阶段二（Wave G4）](archive/2026-12-06-docs-governance-consolidation-plan.md)。
>
> **Architecture:** 严格**不修改 `src/cpp/`**，在 Android 助手包内新增轻薄事件桥与节点导入管理器，复用 Wave 1 的 `AssistantLockController`、`FaceUnlockGate`、`NodeSyncCoordinator` 与 Wave 3 重做后的双态 UI；文档收口与 OpenAPI 同步沿用仓库既有门禁验证。
>
> **Tech Stack:** Java 11（Gradle Wrapper 9.0 `--no-daemon`，CI Java 21，JUnit 4.13.2）、Python 3 标准库（显式 UTF-8）、ADB（仅真机可用时）、OpenAPI/Node 文档门禁。
>
> **Spec:** [全链路审计修复总纲](../specs/2026-12-21-audit-remediation-design.md)（前置：[Wave 3 Web 与 Android UI 重做](2026-12-21-audit-remediation-wave3-plan.md)；后续：[绿色便携包计划](2026-12-06-portable-bundle-plan.md) → [文档治理阶段二](archive/2026-12-06-docs-governance-consolidation-plan.md)）。

---

## 0. 执行前置门禁与弱模型硬护栏

1. **跨波前置核验（开工前必做）**：启动前确认 Wave 1–3 全部合入，重新 `read_file` 核对 `AssistantLockController.java`、`AssistantLockActivity.java`、`AssistantHomeActivity.java`、`FaceUnlockGate.java`、`NodeSyncCoordinator.java` 与 `scripts/assistant_adb_ops.py` 的实际签名；若有差异，以最新源码为准调整并先汇报。
2. **单卡 Allowlist 死锁 + RED → GREEN + 两击熔断**：每次只做 1 张卡；严禁修改 `src/cpp/`；同错连续 2 次未解决即停止上报。
3. **真机与保密铁律**：
   - RK3288 设备 `192.168.5.2:5555`、`192.168.5.3:5555` 不可达或缺少 Android `NCNN_DIR` 时，**`Task W4-4` 必须诚实标为 `BLOCKED`，严禁伪造或借桩测试宣称真机通过**；
   - 严禁打印、落日志或入库明文 PIN、PSK 或临时配对文件；真机测完必须清理设备临时文件并确认 `:5555` 调试端口存活；
   - Gradle 始终 `--no-daemon`；构建真实 APK 后保留 `:app:checkApkFaceModels` 校验。
4. **现场与 Git 红线**：保留 `M CLAUDE.md` 不动；严禁 `git add -A`、`--no-verify`、`--amend`、`reset --hard`；每卡仅出提交草案待确认。
5. **文档门禁防错**：仓库 `.md` 严禁 `file://`、本机绝对路径或全角字符；未建新文件反引号内仅写裸文件名；`CHANGELOG.md` 既有历史条目绝不改写。

---

## 1. Global Constraints（Wave 4 全局红线）

- **不修改 `src/cpp/` 识别主链路**：2A 人脸解锁与 15s 在座复核仅通过 Android 侧事件桥消费识别结果并控制相机启停，不改动底层 C++ 模型与权重策略（APK 仍不内置人脸模型）。
- **无模型/无模板 fail-closed**：设备端未配置人脸模型或白名单模板时，明确提示「人脸解锁不可用（缺模型或模板）」并保持按钮禁用，绝不假解锁或静默绕过。
- **不把阻塞写成通过**：若无在线 RK3288，真机条目（原 A-Fix-4 及新 UI/2A/15s/P2P）保留阻塞说明，并在 `docs/guides/rk3288-device-acceptance.md` 中诚实分开“自动化通过”与“真机待验”。
- **文档治理边界**：本波不提前执行 Wave G4（`docs/windows-web-spa/` 拆迁与 `RK3288_*` 改名须待本波与便携包计划全部落地后再启动）。

---

## 2. Review Focus（5 类最高危失守边界，对应任务卡钉死）

1. **2A 人脸识别窗口结束后未停止相机，或无授权模型/模板时按钮误启用造成常开耗电/卡死** → 钉死于 **`Task W4-1`**：假时钟+假识别源单测断言点击按钮开启 10s 窗口、成功/超时/离开页面均调用 `stopCamera()`，且能力检查返回缺失时按钮保持禁用。
2. **15s 前在座复核回调阻塞锁控制器定时器线程，或收到非授权人脸仍续期解锁态** → 钉死于 **`Task W4-2`**：验证复核异步执行、仅白名单授权事件触发续期并停采，超时/未授权/能力缺失到点仍准时锁屏。
3. **运维脚本导入 `node_*_import.json` 时把 PSK 或 PIN 明文打印进终端日志或残留 `/data/local/tmp/`** → 钉死于 **`Task W4-3`**：单测捕获 stdout/stderr 断言不含测试 PSK/PIN 明文，且导入完成后调用清理临时文件命令。
4. **真机 `SharedPreferences` 内存缓存导致覆盖 `assistant_runtime.xml` 无效，或硬编码点击坐标在 `Override density=186` 下点偏** → 钉死于 **`Task W4-4`**：执行清单强制写入前 `am force-stop` + 对齐 UID/`chmod 660`、点击前先 `uiautomator dump` 读取真实 bounds，并在 `EXIT_KIOSK` 后等待 3–5s 确认无障碍不回拉。
5. **文档修订遗漏 OpenAPI 镜像一致或误把 `2026-12-06` 治理设计阶段一状态写回过期** → 钉死于 **`Task W4-5`**：必跑 `node --test tests/scripts/openapi-mirror.test.js`、`node scripts/docs-sync-audit.js`（全量 `xref`，`high=0, medium=0`）与 `git diff --check`。

---

## 3. 文件结构与 Wave 4 任务 DAG

```mermaid
flowchart TD
    PRE["前置: Wave 1-3 已合入并核验签名"] --> W4_1["W4-1: Android 2A 人脸解锁事件桥 (不改 src/cpp)"]
    W4_1 --> W4_2["W4-2: Android 锁前 15s 在座复核"]
    PRE --> W4_3["W4-3: Android 双机 P2P 导入与同步接线 (可并行)"]
    W4_2 --> W4_4["W4-4: RK3288 双机真机验收与回填 (无设备则 BLOCKED)"]
    W4_3 --> W4_4
    PRE --> W4_5["W4-5: 文档事实/CREDITS/OpenAPI/空白收口 (可并行)"]
    W4_4 --> DONE["交接: 便携包计划 -> 文档治理 Wave G4"]
    W4_5 --> DONE
```

---

## 4. Wave 4 原子任务卡

### Task W4-1: Android 2A 人脸解锁识别事件桥与按需 10s 相机窗口

**Covers:** `E-01`

**Files (Allowlist):**
- Create: 在 `src/java/com/example/rk3288_opencv/assistant/lock/` 下新建 `AssistantFaceRecognitionBridge.java`、在 `tests/unit/java/com/example/rk3288_opencv/assistant/lock/` 下新建 `AssistantFaceRecognitionBridgeTest.java`
- Modify: `src/java/com/example/rk3288_opencv/assistant/lock/FaceUnlockGate.java`、`src/java/com/example/rk3288_opencv/assistant/ui/AssistantLockActivity.java`

**Interfaces:**
- Consumes: `FaceUnlockGate`、`AuthCapabilitySelfCheck`、锁屏策略白名单（来自 `AssistantLocalStore`）
- Produces:
  - `class AssistantFaceRecognitionBridge`（可注入 `CameraDriver` 与假单调时钟供 JVM 单测）：
    - `boolean isAvailable()`（校验模型、模板库与授权白名单非空）；
    - `void startWindow(long durationMs, Callback cb)`（开启 10s 窗口按需启采；授权成功立刻停采解锁；超时/取消/销毁一律停采）；
    - `void onRecognitionResult(String userId, double score, boolean matched)`（转调 `FaceUnlockGate.onRecognitionEvent`，非白名单仍计入窗口失败）。
  - `AssistantLockActivity` 在 `isAvailable()==true` 时启用 `btn_face_unlock` 并更新文案，缺失能力时保持禁用与明确提示。

- [x] **Step 1: 写失败测试（RED）**
  - 在 `AssistantFaceRecognitionBridgeTest.java` 写入：
    - `unavailableWhenModelOrTemplatesOrWhitelistMissing`；
    - `authorizedEventUnlocksAndStopsCameraImmediately`；
    - `unauthorizedEventCountsFailureAndTimeoutStopsCamera`；
    - `cancelOnPauseOrDestroyAlwaysStopsCamera`。
- [x] **Step 2: 运行测试确认变红（FAIL）**
  - Run: `./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest --tests "com.example.rk3288_opencv.assistant.lock.AssistantFaceRecognitionBridgeTest"`
- [x] **Step 3: 最小实现（GREEN）**
  - 严禁触碰 `src/cpp/`；保留 `AssistantLockActivity` 既有守卫 View ID 与锁屏边界（禁止引用 `buildUnlockedCards`/`listTodos(`）。
- [x] **Step 4: 验证全绿与提交草案（PASS）**
  - Run: `./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest :app:lintDebug`
  - 输出提交草案：`feat(android): 新增 2A 人脸解锁识别事件桥与按需 10s 相机窗口`。

---

### Task W4-2: Android 锁前 15s 在座复核（挂载 `AssistantLockController`）

**Covers:** `E-02`

**Files (Allowlist):**
- Modify: `AssistantLockController.java`（Wave 1 `Task W1-5` 在 `src/java/com/example/rk3288_opencv/assistant/lock/` 新建）
- Test: `AssistantLockControllerTest.java`（Wave 1 `Task W1-5` 在 `tests/unit/java/com/example/rk3288_opencv/assistant/lock/` 新建）

**Interfaces:**
- Consumes: `AssistantLockController`（Wave 1 `Task W1-5`）、`AssistantFaceRecognitionBridge`（`Task W4-1`）
- Produces: 距 `autoLockIdleSec` 到期剩余 `15s` 时触发一次有界异步复核（绝不阻塞定时器线程）：授权识别到达 → 续期空闲倒计时并立即停采；超时/未授权/能力缺失 → 到点仍触发 `lockNow()`。

- [x] **Step 1: 写失败测试（RED）**
  - 在 `AssistantLockControllerTest.java` 补充：
    - `preLockPresenceCheckTriggers15sBeforeExpiryAndRenewsOnAuthorizedFace`；
    - `preLockPresenceCheckLocksOnTimeoutOrUnauthorizedFace`；
    - `preLockPresenceCheckSkipsCameraAndLocksWhenBridgeUnavailable`；
    - `preLockPresenceCheckDoesNotRepeatWithinSameIdleWindow`。
- [x] **Step 2: 运行测试确认变红（FAIL）**
  - Run: `./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest --tests "com.example.rk3288_opencv.assistant.lock.AssistantLockControllerTest"`
- [x] **Step 3: 最小实现（GREEN）**
  - 在 `AssistantLockController` 中接入可选 `PresenceCheckProvider`（默认绑定 `AssistantFaceRecognitionBridge`）与异步执行器，关闭/销毁时取消进行中复核并停采。
- [x] **Step 4: 验证全绿与提交草案（PASS）**
  - Run: `./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest :app:lintDebug`
  - 输出提交草案：`feat(android): 在进程级锁控制器接入锁前 15s 在座复核`。

---

### Task W4-3: Android 双机 P2P `NodeSyncCoordinator` 启动接线、节点导入与数据流打通

**Covers:** `E-03`

**Files (Allowlist):**
- Create: 在 `src/java/com/example/rk3288_opencv/assistant/sync/` 下新建 `AssistantNodeImportManager.java`、在 `tests/unit/java/com/example/rk3288_opencv/assistant/sync/` 下新建 `AssistantNodeImportManagerTest.java`
- Modify: `src/java/com/example/rk3288_opencv/assistant/AssistantLocalStore.java`、`src/java/com/example/rk3288_opencv/assistant/ui/AssistantHomeActivity.java`、`src/java/com/example/rk3288_opencv/assistant/ui/AssistantLockActivity.java`、`scripts/assistant_adb_ops.py`、`tests/scripts/test_assistant_ops_scripts.py`

**Interfaces:**
- Consumes: `NodeSyncCoordinator`（Wave 1 已修复异步队列/退避）、`FeedCardViewModel`、`MonotonicClockAnchor`、`scripts/assistant_pair_nodes.py` 生成的 `node_*_import.json` 契约
- Produces:
  - `AssistantNodeImportManager`：安全解析并原子写入 `node_id`、peer PSK、保底 PIN 信封与可选 `anchor_utc_ms` 至应用私有存储（**绝不打印明文 PSK/PIN 到 Logcat**）；
  - `AssistantHomeActivity` / `AssistantLockActivity` 在已导入有效节点配置后按生命周期启停 `NodeSyncCoordinator`，把收到的天气/节假日卡片真实注入 `FeedCardViewModel`，并在 Home 底栏展示真实连接/同步状态；
  - `scripts/assistant_adb_ops.py` 新增 `import-node-config` 子命令（写入后立即清理设备上临时中转文件，终端日志零泄露）。

- [x] **Step 1: 写失败测试（RED）**
  - `AssistantNodeImportManagerTest.java`：验证合法 `node_a_import.json` 写入 `node_id`/peer PSK/PIN 信封与 `anchor_utc_ms`；非法 JSON 或缺必填字段时拒绝且不污染原配置；
  - `test_assistant_ops_scripts.py`：`test_import_node_config_never_logs_secrets_and_cleans_temp_file`（断言 stdout/stderr 零 PSK/PIN 原文，且执行临时文件删除）。
- [x] **Step 2: 运行测试确认变红（FAIL）**
  - Run: `./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest --tests "com.example.rk3288_opencv.assistant.sync.AssistantNodeImportManagerTest"` 与 `python3 -m unittest discover -s tests/scripts -p "test_assistant_ops_scripts.py"`
- [x] **Step 3: 最小实现并接线（GREEN）**
  - 完成 `AssistantNodeImportManager`、`scripts/assistant_adb_ops.py` 子命令与双 Activity 数据流接线；维持 `AssistantLockActivity` 既有守卫边界不变。
- [x] **Step 4: 验证全绿与提交草案（PASS）**
  - Run: `./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest :app:lintDebug` 与 `LC_ALL=C PYTHONUTF8=0 python3 -m unittest discover -s tests/scripts -p "test_assistant_ops_scripts.py"`
  - 输出提交草案：`feat(android,scripts): 接通节点导入、P2P 同步生命周期与卡片数据流`。

---

### Task W4-4: RK3288 双机真机验收与证据回填（含原 A-Fix-4）

**Covers:** `E-04`

**Files (Allowlist):**
- Modify: `docs/guides/rk3288-device-acceptance.md`

**Interfaces:**
- Consumes: Wave 1–3 与 `Task W4-1`–`W4-3` 合入后的代码、两台 RK3288（`192.168.5.2:5555`、`192.168.5.3:5555`）、Android `NCNN_DIR`
- Produces: 脱敏后的真机实测结果回填记录（**无设备或无 `NCNN_DIR` 时明确登记 `BLOCKED` 原因与未验证边界**）。

- [x] **Step 1: 探测设备与真实构建前提**
  - 检查两台设备 ADB 连接状态与 `NCNN_DIR`；任一缺失则跳过 Step 2–3，直接按真实阻塞情况更新 `docs/guides/rk3288-device-acceptance.md` 并汇报 `BLOCKED`。
- [x] **Step 2: 构建真实 debug APK 并核验模型禁入**
  - Run: `./gradlew --no-daemon :app:assembleDebug :app:checkApkFaceModels`（确认 APK 零人脸模型）。
- [x] **Step 3: 执行 6 项真机验收并留证（脱敏）**
  1. 写 `assistant_runtime.xml` 前先 `am force-stop com.example.rk3288_opencv` 并对齐 UID 与 `chmod 660`；点击按钮前先 `uiautomator dump` 获取真实 bounds；
  2. 验证字母/保底 PIN 与区分大小写常规 PIN（测完立即清零，不记明文）；
  3. 验证无标记/非锁定态 `EXIT_KIOSK` 广播门禁拒绝；
  4. 验证运行时 `EXIT_KIOSK` 逃生后等待 3–5s 无障碍服务不回拉锁屏；
  5. 验证新 `Theme.VfAssistant` 双态明暗/校准逐屏视觉、2A 人脸解锁（若已备模型/模板）、锁前 15s 复核、双机离线 P2P/重连冲突副本合并；
  6. 清理所有临时配对/标记文件并确认两机 `:5555` 调试端口存活。
- [x] **Step 4: 回填验收指南与提交草案**
  - 更新 `docs/guides/rk3288-device-acceptance.md` 实测时间、APK 摘要、逐项 PASS/FAIL/BLOCKED 与限制；
  - 输出提交草案：`docs(acceptance): 回填 RK3288 双机审计修复真机验收记录`。

---

### Task W4-5: 文档事实修正、依赖台账、OpenAPI 响应与生成物空白收口

**Covers:** `D-01`、`D-02b`、`D-03`、`D-04`（复核）、`R-17`/`D-05`（设计 §8.1）、`R-18`、`W-08`、`W-09`、`W-10`（生成物行尾空白）

**Files (Allowlist):**
- Modify: `docs/guides/rk3288-device-acceptance.md`、`docs/specs/2026-12-06-assistant-terminal-phase1-design.md`、`docs/specs/2026-12-06-docs-governance-consolidation-design.md`（仅复核，已修正则无需改动）、`docs/capability-matrix.md`、`CREDITS.md`、`docs/api/openapi.yaml`、`web/src/App.tsx`（仅 L12 注释 `600KB` → `700KB`）、`docs/index.md`、`src/service/app/webroot/`（清理 `table-*.js` 等生成物行尾空白）

**Interfaces:**
- Consumes: Wave 1 `Task W1-4` 的 `assistant_adb_ops.py` Manifest 交叉测试结果、Wave 2 `Task W2-3` 的 OpenAPI 端点更新
- Produces: 文档事实与现行代码 100% 对齐、全量门禁全绿、可交接进入便携包计划与文档治理 Wave G4。

- [x] **Step 1: 逐项修正文档事实与 OpenAPI**
  - `docs/guides/rk3288-device-acceptance.md`：修正 §7 前导“未执行实机”与 §7.1–7.3 记录矛盾，统一真实 CLI 子命令名与 `provision` 无障碍证据（`D-01`、`D-02b`）；
  - `docs/specs/2026-12-06-assistant-terminal-phase1-design.md`：§4.3 明确标注未实现项（节假日表导入、天气城市配置、PIN 吊销、待办备注编辑）为延期（`D-03`）；§8.1 对齐真实 DPAPI/0600 实现口径（`R-17`/`D-05`）；
  - `docs/capability-matrix.md` 补列既有 `PersonsPage`；`CREDITS.md` 登记 `tyme4j`（MIT 许可与来源）；`docs/api/openapi.yaml` 补全助手新端点的 `requestBody` 与错误码响应并校准 E2E 措辞（`R-18`、`W-09`）；
  - `web/src/App.tsx` L12 注释 `600KB` 改为 `700KB`（`W-08`）；清理 `src/service/app/webroot/` 生成物行尾空白（`W-10`）；复核 `docs/specs/2026-12-06-docs-governance-consolidation-design.md` 头部状态（`D-04`）。
- [x] **Step 2: 跑全套文档与契约门禁（PASS）**
  - Run: `node --test tests/scripts/openapi-mirror.test.js tests/scripts/config-contract.test.js tests/scripts/docs-sync-audit*.test.js tests/scripts/security-policy-audit.test.js`
  - Run: `node scripts/docs-sync-audit.js`（完整含 `xref` 链接校验，`high=0, medium=0`）
  - Run: `git diff --check`（0 空白/格式问题）
  - Run: 若改动了 `web/src/App.tsx` 注释，在 **Windows PowerShell** 补跑 `pnpm -C web lint && pnpm -C web test` 确认零回归。
  - 输出提交草案：`docs(remediation): 收口验收口径、依赖台账、OpenAPI 响应与预算注释`。

---

## 5. Wave 4 交付自检 Checklist

- [x] `Task W4-1`–`W4-3` 与 `W4-5` 全部完成，零触碰 `src/cpp/` 与 `CLAUDE.md`；
- [x] `Task W4-4` 已按真实设备状态记录实测证据或诚实标注 `BLOCKED`；
- [x] 全量跨端回归（Windows/Linux/Gradle/Web/Scripts/RAII/LayerDeps/OpenAPI/`docs-sync-audit`）按实测如实汇总；
- [ ] 完成后依次启动 [绿色便携包计划](2026-12-06-portable-bundle-plan.md) → [文档治理阶段二（Wave G4）](archive/2026-12-06-docs-governance-consolidation-plan.md)。

> **2026-12-27 Wave 4 验收实测记录**：
> - 范围核对：`aeebca8..5a58dc8` 的 8 个提交零触碰 `src/cpp/` 与 `CLAUDE.md`；W4-1–W4-3、W4-5 计划 Step 已全部勾选；W4-4 真机证据见 `docs/guides/rk3288-device-acceptance.md` §7.4–§7.5（验收时两台 RK3288 当前离线，未重复连接设备，沿用 2026-12-27 已记录的双机实测结果与未测边界）。
> - Windows VS2022（仓库内 TEMP 配方，避免沙箱下默认 TEMP 拒写）：`core_unit_tests`、`win_unit_tests`（143 GTest 中 136 通过 / 7 既有跳过 + 95 自定义 bool 全通过）、`win_face_database_perf`、`face_infer_unit_tests` **4/4 通过**（73.9s）。
> - WSL Linux GCC 13（PATH 净化）：增量重建 `core_unit_tests`/`core_gtest_tests`/`face_infer_unit_tests`/`linux_local_service`/`vf_cli`/`opencv_verify_cli`/`inference_bench_cli` 后 `ctest --preset linux` **6/6 通过**（22.9s，含 `linux_service_smoke`）。
> - Gradle（`-PRK_SKIP_OPENCV=true`）：`:app:testDebugUnitTest :app:lintDebug` 通过，**56 类 / 571 用例 0 失败 0 跳过**，Lint 0 error / 201 warnings。
> - Web（Windows PowerShell）：`pnpm -C web lint` 通过（仅既有 coverage 目录 3 条 warning）；`pnpm -C web test` **20 文件 / 220 用例通过**；`pnpm -C web bundle:check` 首屏 eager **674,884 字节（659.1 KB）≤ 700 KB**。
> - 脚本与静态门禁：Node 契约/全量脚本测试 **239/241 通过**（2 项失败均为 `run-web-e2e.test.js` 夹具尝试绑定回环 `5173` 端口，被本机 Windows 保留端口区间 `5147–5246` 拒绝（WSAEACCES），属环境端口排除，非 Wave 4 改动；其余 30 个测试文件全绿）；`pytest tests/scripts` **466 passed / 12 skipped / 5 failed**（4 项 `test_device_script_behavior.py` 因本机 Git Bash 安装布局不被测试探测路径命中；1 项 `test_log_bypass_scanner.py` 为既有 Wave 2 `vf_service_guard_main.cpp:386 std::cout` 缺 `LOG_BYPASS_OK` 标记，均非 Wave 4 引入）；`check-raii-violations.py` 0 违规、`check-layer-deps.py` 0 违规；OpenAPI 契约 113/113 通过；`docs-sync-audit.js` 完整含 xref **high=0 / medium=0**（low 存量未阻断）。
> - 结论：Wave 4 交付自检前三项通过；第 4 项后续计划启动保持未勾选，待用户确认后依次启动。
