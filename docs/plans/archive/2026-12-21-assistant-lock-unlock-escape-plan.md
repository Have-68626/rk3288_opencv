<!-- DOCSYNC_DOC
type=plan
status=snapshot
as_of=2026-12-21
-->

# 桌面助手锁屏 PIN 输入与运行时逃生广播修复实施计划（A 组 · 面向弱执行模型 SOP 版）

> **For agentic workers:** REQUIRED SUB-SKILL: Use `superpowers:subagent-driven-development` (recommended, 每卡独立子代理实施 + 独立审校) or `superpowers:executing-plans` 按复选框（`- [ ]` → `- [x]`）逐卡推进。本手册兼容较弱执行模型 **`deepseekv4.1flash1017`**（Claude Code Desktop / ccswitch / opencode go）按原子任务安全交付；开工前须先完整阅读 [项目 AI 助手协作指南](../../../AGENTS.md)、上游设计规格及本卡 Allowlist 内全部已存在文件。
>
> **Goal:** 按 2026-12-21 修订后的 A 组设计规格，修复两台 RK3288 真机暴露的锁屏保底/常规 PIN 无法正确输入与运行时 `EXIT_KIOSK` 逃生广播未处理两项可用性缺陷，并消除静态导出接收器重锁风险、主线程 210,000 轮 PBKDF2 阻塞及 Manifest 契约测试截断假绿。
>
> **Architecture:** 在 `assistant.lock` 包新增无 `startActivity` 转发的 `AssistantExitKioskReceiver`（含纯 JVM 可测的 `ExitPolicy`、`sanitizeReason` 与 `dispatchIfAllowed`）；在 `AssistantLockActivity` 生命周期内通过 `ContextCompat.registerReceiver(..., ContextCompat.RECEIVER_EXPORTED)` 动态注册监听并复用 `exiting` 互斥守卫与 `onDestroy()` 兜底清理；锁屏 `et_pin` 移除 `textCapCharacters` 并补齐 `maxLines="1"` / `flagNoExtractUi` / `maxLength="64"`，PIN 校验切入后台单线程 `ExecutorService` 并防连点；同时修复 `tests/scripts/android-boundary-contract.test.js` 的 `<receiver>` 截断正则并追加静态零暴露负向断言。
>
> **Tech Stack:** Android Java 11（Gradle 9.0 + Java 21 CI，`minSdk 21` / `targetSdk 34`、`androidx.appcompat:1.6.1` / `androidx.core:1.9+`）、JUnit 4.13.2、Node.js 22（`node:test`）、Python 3（`unittest`）、ADB。
>
> **Spec:** [桌面助手锁屏 PIN 输入与运行时逃生广播设计（A 组）](../../specs/archive/2026-12-20-assistant-lock-unlock-escape-design.md)（真机背景与验收回填目标：[RK3288 设备验收指南](../../guides/rk3288-device-acceptance.md)）。

---

## 0. 执行前置门禁与弱模型硬护栏

1. **单卡 Allowlist 死锁 + 先红后绿（RED → GREEN）**：每次只执行 1 张卡；修改前先读完本卡 Allowlist 内全部已存在文件；严格先写失败测试并观察真实 FAIL，再写最小实现并观察真实 PASS；严禁删除或放宽既有断言（尤其须保留 `AssistantUiPresenterTest` 的锁屏源码守卫）。
2. **两击熔断**：同一编译、Lint 或测试错误连续修改 2 次未解决即立刻停止，原样上报失败命令、关键报错与 `git diff --stat`。
3. **范围隔离**：**严禁修改 `app/src/main/AndroidManifest.xml`**；**严禁修改 `scripts/assistant_adb_ops.py`**（其中第 26 行 `ACCESSIBILITY_COMPONENT` 缺 `Lock` 为既知旁证项，另行专项修正）；严禁修改 B–E 组功能、PIN KDF 参数、信封格式或 `scripts/assistant_pair_nodes.py`。
4. **宿主与构建红线**：Gradle 始终带 `--no-daemon`；严禁动/暂存无关未提交文件（含既有 `CLAUDE.md`）；严禁 `git add -A`、`--no-verify`、`--amend`、`reset --hard`；每卡仅输出 Conventional Commits 提交草案，获用户明确许可后方可 commit / push；合入 `master` 仅允许 Squash and Merge。
5. **文档门禁防错**：仓库 `.md` 内严禁出现 `file://` 或宿主绝对路径；凡尚未落盘的新文件在文档反引号中仅写裸文件名，确保 `node scripts/docs-sync-audit.js --skip-links` 维持 `high=0, medium=0` 且 `refpath` 零新增。

---

## 1. Global Constraints（全局工程红线）

- **PIN 原样校验与全路径擦除**：常规 PIN 与保底 PIN 按原样 `char[]` 参与 PBKDF2-HMAC-SHA256（210,000 轮），不做 `trim`、大小写转换或字符过滤；所有路径（含线程池 `RejectedExecutionException` 拒绝提交分支）均必须调用 `Arrays.fill(pin, '\0')` 擦除；明文 PIN 永不写入日志、仓库或报告。
- **输入框约束**：`et_pin` 必须为 `android:inputType="textPassword|textNoSuggestions"`（禁用 `numberPassword` 与 `textCapCharacters`）、`android:maxLength="64"`、`android:maxLines="1"`、`android:imeOptions="actionDone|flagNoExtractUi"`，保留 `android:importantForAutofill="no"`、`hint`、颜色与 ID。
- **动态注册与零静态导出**：`EXIT_KIOSK` 仅在 `AssistantLockActivity` 存活期间通过 `ContextCompat.registerReceiver(..., ContextCompat.RECEIVER_EXPORTED)` 动态注册；`app/src/main/AndroidManifest.xml` 不得声明静态 `AssistantExitKioskReceiver` 或 `EXIT_KIOSK` action；接收器绝不调用 `startActivity()`。
- **既有源码守卫兼容**：`AssistantLockActivity` 必须继续保留 `AssistantUiPresenterTest` 断言的 `buildLockUiState`、`btn_face_unlock`、`btn_pin_regular`、`btn_pin_emergency`，且不得包含 `buildUnlockedCards` 或 `listTodos(`。
- **诚实验收口径**：本机 JVM 单测、`:app:lintDebug`、脚本契约回归与 RK3288 真机实测分开报告；APK 严禁内置人脸模型（真机包构建后须保留 `:app:checkApkFaceModels` 门禁）；无硬件实测证据前不得宣称 A 组已关闭。

---

## 2. Review Focus（5 类最易失守边界，对应任务卡测试钉死）

1. **纯 JVM 单测环境无 Robolectric，直接构造 Android `Intent` 会抛 `not mocked`，导致接收器分发逻辑未真测** → 钉死于 **`Task A-Fix-1`**：抽出无 `Intent` 依赖的包级方法 `dispatchIfAllowed(action, escapeMarkerPresent, lockScreenActive, rawReason, callback)` 与 `sanitizeReason(rawReason)`，在纯 JVM 下实测 8 组真值组合、单次回调、空回调与换行/控制字符/超长清洗截断。
2. **后台 `pinExecutor` 在销毁瞬间 `shutdownNow()` 后拒绝提交（`RejectedExecutionException`），导致 `char[] pin` 明文未擦除且按钮永久卡死禁用** → 钉死于 **`Task A-Fix-2`**：提交处包 `try/catch (RejectedExecutionException)` 立即擦除 `pin` 并恢复 `verifyingPin` 与按钮可用态；后台任务 `finally` 再次擦除 `pin`。
3. **PIN 解锁成功 `unlockAndEnterHome()` 与 `EXIT_KIOSK` 广播同时到达，引发双跳转竞态或 `onResume()` 重启 `ticker`** → 钉死于 **`Task A-Fix-2`**：`unlockAndEnterHome()` 与 `exitToLauncher()` 共用 `exiting` 互斥守卫，`onResume()` 开头判断 `if (exiting || isFinishing()) return;`。
4. **既有 `tests/scripts/android-boundary-contract.test.js` 第 49 行正则 `/<receiver\b[\s\S]*?\/>/g` 在 `<meta-data ... />` 子标签处提前截断，造成跨块假绿** → 钉死于 **`Task A-Fix-3`**：改为完整块匹配 `/<receiver\b[\s\S]*?<\/receiver>/g` 并对每个组件块独立断言，再补静态零暴露负向断言。
5. **真机复测向 `assistant_runtime.xml` 注入信封未先 `am force-stop` 导致 `SharedPreferences` 缓存不生效，或机 A `Override density=186` 坐标点偏，或逃生后被无障碍拉回** → 钉死于 **`Task A-Fix-4`**：强制先 `am force-stop` 并对齐属主/权限至 App UID、点击前 `uiautomator dump` 获取真实 `bounds`、逃生后等待 3–5 秒复查前台、补测常规 PIN（含数字与小写字母）与「非锁定态 + 逃生标记」门禁。

---

## 3. 文件结构总览与执行依赖 DAG

### 3.1 涉及文件与职责

- `src/java/com/example/rk3288_opencv/assistant/lock/` 目录下新增 `AssistantExitKioskReceiver.java`：`ACTION_EXIT_KIOSK` 常量、`ExitPolicy` 纯决策、`sanitizeReason` 脱敏、`dispatchIfAllowed` 纯 JVM 可测分发与 `BroadcastReceiver` 入口（绝不调 `startActivity`）。
- `tests/unit/java/com/example/rk3288_opencv/assistant/lock/` 目录下新增 `AssistantExitKioskReceiverTest.java`：覆盖 `ExitPolicy` 全真值组合、分发/脱敏行为与 `AssistantExitKioskReceiver` / `AssistantLockActivity` / `activity_assistant_lock.xml` 源码契约。
- `app/src/main/res/layout/activity_assistant_lock.xml`（第 142–153 行）：`et_pin` 改为单行密文文本输入、去掉 `textCapCharacters`、补 `flagNoExtractUi`、`maxLength="64"`。
- `src/java/com/example/rk3288_opencv/assistant/ui/AssistantLockActivity.java`：动态注册/注销接收器、`exiting` 互斥守卫、`onResume` / `onDestroy` 生命周期防护、后台单线程 PBKDF2 异步校验与防连点、幂等 `exitToLauncher`。
- `tests/scripts/android-boundary-contract.test.js`：修复 `<receiver>` 截断正则，新增静态零暴露 `EXIT_KIOSK` / `AssistantExitKioskReceiver` 负向断言。
- `docs/guides/rk3288-device-acceptance.md`（及按需同步 `docs/index.md`）：回填两台 RK3288 真机复测结果与单次 PBKDF2 耗时。

### 3.2 执行依赖 DAG

```mermaid
flowchart LR
    T1["Task A-Fix-1: AssistantExitKioskReceiver + 纯 JVM 单测"] --> T2["Task A-Fix-2: et_pin 布局 + LockActivity 动态注册/异步校验"]
    T2 --> T4["Task A-Fix-4: 双机 RK3288 真机复测与验收回填"]
    T3["Task A-Fix-3: Manifest 契约正则修复与负向断言"] --> T4
```

`Task A-Fix-3` 可与 `Task A-Fix-1` / `Task A-Fix-2` 并行；`Task A-Fix-4` 须待前三卡全部通过后再执行。

---

## 4. 原子修复任务卡

### Task A-Fix-1: 新增 `AssistantExitKioskReceiver` 策略、脱敏与分发内核（纯 JVM 单测）

**Files (Allowlist):**
- Create: 目录 `src/java/com/example/rk3288_opencv/assistant/lock/` 下新建 `AssistantExitKioskReceiver.java`
- Test (Create): 目录 `tests/unit/java/com/example/rk3288_opencv/assistant/lock/` 下新建 `AssistantExitKioskReceiverTest.java`

**Interfaces:**
- Consumes:
  - `AssistantBootReceiver.ESCAPE_MARKER_PATH`（`/data/local/tmp/vf_assistant_escape`）
  - `KioskLockController.isLockScreenActive()`
- Produces（包 `com.example.rk3288_opencv.assistant.lock`）:
  - `public static final String ACTION_EXIT_KIOSK = "com.example.rk3288_opencv.assistant.action.EXIT_KIOSK";`
  - `public static final String EXTRA_REASON = "reason";`
  - `public static final int MAX_REASON_LENGTH = 64;`
  - `public interface ExitCallback { void onExitRequested(String reason); }`
  - `public static final class ExitPolicy { public static boolean shouldExit(String action, boolean escapeMarkerPresent, boolean lockScreenActive); }`
  - `static String sanitizeReason(String rawReason)`
  - `static boolean dispatchIfAllowed(String action, boolean escapeMarkerPresent, boolean lockScreenActive, String rawReason, ExitCallback callback)`
  - `public AssistantExitKioskReceiver(ExitCallback callback)`
  - `@Override public void onReceive(Context context, Intent intent)`

- [x] **Step 1: 编写失败单测 `AssistantExitKioskReceiverTest.java`**
  - 在 `tests/unit/java/com/example/rk3288_opencv/assistant/lock/` 下创建 `AssistantExitKioskReceiverTest.java`，仿照 `AssistantBootReceiverTest.java` 的 `readSource(...)` 定位仓库根方式，编写以下 4 个 `@Test` 方法：
    - `exitPolicyAllowsOnlyWhenAllConditionsMatch()`：穷举 `action`（`ACTION_EXIT_KIOSK`、`null`、错误 action）× `escapeMarkerPresent`（`true`/`false`）× `lockScreenActive`（`true`/`false`），断言仅三者同时满足时 `ExitPolicy.shouldExit(...)` 返回 `true`。
    - `dispatchIfAllowedInvokesCallbackOnceOnlyWhenAllowedAndSanitizesReason()`：验证允许路径触发 `callback.onExitRequested(reason)` 恰好 1 次并返回 `true`；拒绝路径（任一条件不满足或 `callback == null`）触发 0 次并返回 `false`；传入含 `\r\n\t` 控制字符且超 64 字符的 `rawReason` 时被清洗且长度不超过 `MAX_REASON_LENGTH`，`null` 或纯空白回退为 `"unspecified"`。
    - `sanitizeReasonHandlesBoundaryLengthsAndControlChars()`：验证正常短字符串原样保留、含换行符/ASCII 控制字符被替换或剔除、长度恰好 64 不截断、长度 > 64 截断至 64。
    - `receiverSourceChecksMarkerAndLockStateWithoutStartActivity()`：读取源码断言包含 `ESCAPE_MARKER_PATH`、`KioskLockController.isLockScreenActive()`、`dispatchIfAllowed`、不含 `startActivity`。

- [x] **Step 2: 运行测试确认 RED**
  - Run: `./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest --tests "com.example.rk3288_opencv.assistant.lock.AssistantExitKioskReceiverTest"`
  - Expected: FAIL（编译报错，找不到 `AssistantExitKioskReceiver`）。

- [x] **Step 3: 实现 `AssistantExitKioskReceiver.java`**
  - 在 `src/java/com/example/rk3288_opencv/assistant/lock/` 下创建 `AssistantExitKioskReceiver.java`，实现 Produces 列出的全部常量、接口与方法：
    - `ExitPolicy.shouldExit(...)` 仅当 `ACTION_EXIT_KIOSK.equals(action) && escapeMarkerPresent && lockScreenActive` 返回 `true`；
    - `sanitizeReason(String rawReason)`：`null` 或去空白后为空返回 `"unspecified"`；去除或空格化 `< 0x20` 及 `0x7F` 控制字符（含 `\r`、`\n`），最后若长度超过 `MAX_REASON_LENGTH`（64）则截断；
    - `dispatchIfAllowed(...)` 先判 `ExitPolicy.shouldExit(...)`，通过且 `callback != null` 时调用 `callback.onExitRequested(sanitizeReason(rawReason))` 并返回 `true`，其余情况返回 `false`；
    - `onReceive(Context context, Intent intent)`：若 `intent == null` 直接记日志返回；读取 `new File(AssistantBootReceiver.ESCAPE_MARKER_PATH).exists()` 与 `KioskLockController.isLockScreenActive()`、`intent.getStringExtra(EXTRA_REASON)`，交由 `dispatchIfAllowed(...)` 处理并记录不含秘密的审计日志（接受/忽略及脱敏 reason）；**绝不调用 `startActivity()`**。

- [x] **Step 4: 运行测试确认 GREEN**
  - Run: `./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest --tests "com.example.rk3288_opencv.assistant.lock.AssistantExitKioskReceiverTest"`
  - Expected: PASS（4/4 通过）。

- [x] **Step 5: 输出提交草案（勿擅自提交）**
  - 仅列本卡 2 个新增文件；草案标题：`feat(assistant): 新增运行时 EXIT_KIOSK 动态接收器与纯 JVM 策略`。

---

### Task A-Fix-2: 锁屏布局 `et_pin` 修正 + `AssistantLockActivity` 动态注册、生命周期守卫与异步 PIN 校验

**Files (Allowlist):**
- Modify: `app/src/main/res/layout/activity_assistant_lock.xml`（仅第 142–153 行 `et_pin` 节点）
- Modify: `src/java/com/example/rk3288_opencv/assistant/ui/AssistantLockActivity.java`
- Test (Modify): 目录 `tests/unit/java/com/example/rk3288_opencv/assistant/lock/` 下 `AssistantExitKioskReceiverTest.java`

**Interfaces:**
- Consumes:
  - `AssistantExitKioskReceiver`（`ACTION_EXIT_KIOSK`、`ExitCallback`）
  - `androidx.core.content.ContextCompat.registerReceiver` 与 `ContextCompat.RECEIVER_EXPORTED`
  - `KioskLockController.exitLockedKiosk(Activity)` / `setLockScreenActive(boolean)`
  - `OfflinePinVerifier.verifyRegularPin(char[])` / `verifyEmergencyFallbackPin(char[])`
  - `DeviceLockStateMachine.unlockToAssistant()`
- Produces（`AssistantLockActivity` 内部）:
  - `private void verifyPinAsync(EditText pinInput, Button regularButton, Button emergencyButton, boolean emergency)`
  - `private void exitToLauncher(String reason)`
  - `@Override protected void onDestroy()`
  - 修正后的 `et_pin` XML 属性

- [x] **Step 1: 补充 2 个失败契约测试至 `AssistantExitKioskReceiverTest.java`**
  - `lockLayoutAcceptsAlphanumericPinWithoutForcedCapsOrExtractUi()`：截取 `activity_assistant_lock.xml` 中 `et_pin` 所在 `<EditText ... />` 节点，断言：
    - 不含 `numberPassword`、不含 `textCapCharacters`；
    - 包含 `textPassword`、`textNoSuggestions`、`android:maxLength="64"`、`android:maxLines="1"`、`flagNoExtractUi`、`android:importantForAutofill="no"`。
  - `lockActivityWiresDynamicExitReceiverAndAsyncPinGuard()`：读取 `AssistantLockActivity.java`，断言包含：
    - `ContextCompat.registerReceiver` 与 `ContextCompat.RECEIVER_EXPORTED`、`unregisterReceiver`；
    - `onDestroy()` 中调用 `shutdownNow()` 与 `KioskLockController.setLockScreenActive(false)`；
    - `onResume()` 含 `exiting || isFinishing()` 守卫；
    - `ExecutorService`、`RejectedExecutionException`、`Arrays.fill`、`verifyingPin`；
    - `exitLockedKiosk`、`Intent.CATEGORY_HOME`、`finishAndRemoveTask()`；
    - `unlockAndEnterHome()` 含 `if (exiting)` 守卫（与 `exitToLauncher` 共用互斥状态）。

- [x] **Step 2: 运行测试确认 RED**
  - Run: `./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest --tests "com.example.rk3288_opencv.assistant.lock.AssistantExitKioskReceiverTest"`
  - Expected: FAIL（新增 2 项契约断言失败）。

- [x] **Step 3: 修改 `app/src/main/res/layout/activity_assistant_lock.xml`（仅 `et_pin`）**
  - `android:inputType="textPassword|textNoSuggestions"`（移除 `numberPassword`，不加 `textCapCharacters`）；
  - `android:maxLength="64"`；
  - 新增 `android:maxLines="1"` 与 `android:imeOptions="actionDone|flagNoExtractUi"`；
  - 保留 `android:id="@+id/et_pin"`、`layout_width`、`layout_height`、`layout_marginStart`、`hint`、`importantForAutofill="no"`、`textColor`、`textColorHint`。

- [x] **Step 4: 修改 `src/java/com/example/rk3288_opencv/assistant/ui/AssistantLockActivity.java`**
  - 新增字段：`private final ExecutorService pinExecutor = Executors.newSingleThreadExecutor();`、`private boolean verifyingPin;`、`private boolean exiting;`、`private boolean exitReceiverRegistered;`、`private AssistantExitKioskReceiver exitKioskReceiver;`、`private Button regularPinButton;`、`private Button emergencyPinButton;`。
  - `onCreate()` 在 `KioskLockController.enterLockedKiosk(this)` 之后：
    - 构造 `exitKioskReceiver = new AssistantExitKioskReceiver(this::exitToLauncher)`；
    - 使用 `try/catch (RuntimeException e)` 包裹 `ContextCompat.registerReceiver(this, exitKioskReceiver, new IntentFilter(AssistantExitKioskReceiver.ACTION_EXIT_KIOSK), ContextCompat.RECEIVER_EXPORTED)`，成功则 `exitReceiverRegistered = true`，失败记 `Log.w`。
  - 绑定 `btn_pin_regular` / `btn_pin_emergency` 统一调用 `verifyPinAsync(pinInput, regularPinButton, emergencyPinButton, false/true)`：
    - 主线程若 `verifyingPin || exiting` 直接返回；
    - 置 `verifyingPin = true`，禁用 `regularPinButton` 与 `emergencyPinButton`（判空），调用 `readAndClearPin(pinInput)` 取得 `char[] pin`；
    - 在 `try { pinExecutor.execute(...); } catch (RejectedExecutionException e)` 中提交校验；拒绝分支立即 `Arrays.fill(pin, '\0')` 并恢复 `verifyingPin = false` 与按钮可用态；
    - 后台任务 `try` 内按 `emergency` 调用 `pinVerifier.verifyEmergencyFallbackPin(pin)` 或 `verifyRegularPin(pin)`，`finally` 内再次 `Arrays.fill(pin, '\0')`；
    - 经 `handler.post(...)` 回主线程处理结果：开头判断 `if (exiting || isFinishing() || isDestroyed()) return;`；否则恢复 `verifyingPin = false` 与双按钮可用态，通过则调 `unlockAndEnterHome()`，失败则弹原有 Toast 文案并调用 `render()`。
  - `unlockAndEnterHome()` 开头新增：`if (exiting) { return; } exiting = true; resumed = false; handler.removeCallbacks(ticker);`，其余逻辑保持不变。
  - 新增 `private void exitToLauncher(String reason)`：
    1. 若 `exiting` 已为 `true` 直接返回；置 `exiting = true`、`resumed = false`、`handler.removeCallbacks(ticker)`，调用 `lockMachine.unlockToAssistant()` 停采；
    2. 调用 `KioskLockController.Outcome outcome = KioskLockController.exitLockedKiosk(this)`，记录 `mode`、`reason` 与传入的脱敏 `reason`（不含秘密）；
    3. 构造 `Intent(Intent.ACTION_MAIN)` + `addCategory(Intent.CATEGORY_HOME)` + `addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)` 并 `startActivity`（捕获 `RuntimeException` 记 `Log.w`）；
    4. 调用 `finishAndRemoveTask()`。
  - `onResume()` 开头新增：`if (exiting || isFinishing()) { return; }`。
  - 重写 `onDestroy()`：若 `exitReceiverRegistered` 则 `try { unregisterReceiver(exitKioskReceiver); } catch (IllegalArgumentException e) { ... }` 并置 `exitReceiverRegistered = false`；置 `resumed = false`、`handler.removeCallbacks(ticker)`、`pinExecutor.shutdownNow()`；兜底调用 `KioskLockController.setLockScreenActive(false)`；最后 `super.onDestroy()`。
  - **守卫核对**：确认保留 `buildLockUiState`、`btn_face_unlock`、`btn_pin_regular`、`btn_pin_emergency`，不含 `buildUnlockedCards` 或 `listTodos(`。

- [x] **Step 5: 运行完整 Android 单元与 Lint 门禁确认 GREEN**
  - Run: `./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest :app:lintDebug`
  - Expected: BUILD SUCCESSFUL；`AssistantExitKioskReceiverTest`（6/6）与既有 `AssistantUiPresenterTest` 全部 PASS；`:app:lintDebug` 无新增 `ExportedReceiver` 错误或告警。

- [x] **Step 6: 输出提交草案（勿擅自提交）**
  - 仅列本卡 3 个改动文件；草案标题：`fix(assistant): 支持锁屏字母 PIN 异步校验并动态注册逃生广播`。

---

### Task A-Fix-3: 修复 `android-boundary-contract.test.js` 截断正则并补静态零暴露负向契约

**Files (Allowlist):**
- Modify: `tests/scripts/android-boundary-contract.test.js`（只读核对 `app/src/main/AndroidManifest.xml`，禁止修改 Manifest）

**Interfaces:**
- Consumes: `app/src/main/AndroidManifest.xml`
- Produces: 完整 `<receiver>...</receiver>` 块解析断言 + `EXIT_KIOSK` 静态零暴露负向测试

- [x] **Step 1: 更新 `tests/scripts/android-boundary-contract.test.js`**
  - 将第 49 行的 `/<receiver\b[\s\S]*?\/>/g` 替换为 `/<receiver\b[\s\S]*?<\/receiver>/g`；
  - 将 `DEVICE_ADMIN_ENABLED` 与 `assistant_device_admin` 的断言收敛到 `admin` 块内（而非全文 `manifest`）；将 `BOOT_COMPLETED` 的断言收敛到 `boot` 块内；
  - 新增独立测试用例 `'运行时 EXIT_KIOSK 采用动态注册，不在 Manifest 暴露静态导出接收器'`：断言 `manifest` 不含 `AssistantExitKioskReceiver` 且不含 `com.example.rk3288_opencv.assistant.action.EXIT_KIOSK`。

- [x] **Step 2: 运行 Node 与 Python 回归测试**
  - Run: `node --test tests/scripts/android-boundary-contract.test.js tests/scripts/security-policy-audit.test.js`
  - Run: `python3 -m unittest discover -s tests/scripts -p "test_assistant_ops_scripts.py"`（Windows PowerShell 下用 `python`）
  - Expected: 全部 PASS，exit 0。

- [x] **Step 3: 输出提交草案（勿擅自提交）**
  - 仅列本卡 1 个改动文件；草案标题：`test(android): 修复 receiver 契约正则并禁止 EXIT_KIOSK 静态导出`。

---

### Task A-Fix-4: 两台 RK3288 真机复测（真实 OpenCV+ncnn APK）与验收记录回填

**Files (Allowlist):**
- Modify: `docs/guides/rk3288-device-acceptance.md`（§7.1 对应行）
- Modify（按需）: `docs/index.md`（仅状态描述）

**前置条件：** `Task A-Fix-1`、`Task A-Fix-2`、`Task A-Fix-3` 全部完成且绿灯；以 `NCNN_DIR` 指向 Android SDK 目录构建真实 OpenCV+ncnn debug APK，并运行 `./gradlew --no-daemon :app:checkApkFaceModels` 确认无内置模型后，分别 `adb -s <serial> install -r` 到 `192.168.5.2:5555`（机 A）与 `192.168.5.3:5555`（机 B）。若无真机在线，标记本卡阻塞并如实保留未验证状态。
> **2026-12-21 单机执行记录**：Windows 单机环境中 `adb devices` 无在线设备，Task A-Fix-4 真机复测阻塞，Step 1–7 保持未勾选；已完成 A-Fix-1/2/3 的本地自动化门禁，并在 `docs/guides/rk3288-device-acceptance.md` §7.3 记录阻塞状态。


- [ ] **Step 1: 注入一次性 PIN 信封（防缓存不生效）**
  - 使用 `scripts/assistant_pair_nodes.py` 在系统临时目录生成一次性配对产物（明文保底 PIN 仅内存持有，不落日志/文档）；另构造一条含数字与小写字母的常规 PIN 信封（PBKDF2 210,000 轮）。
  - 每台设备注入 `assistant_runtime.xml` 前**必须先执行** `adb -s <serial> shell am force-stop com.example.rk3288_opencv`，写入含 `assistant_mode_enabled=true` 及常规/保底 PIN 信封的 XML 后，将文件属主与权限对齐至 App UID（`chown`/`chmod 660`）。

- [ ] **Step 2: 复测保底 PIN 解锁与常规 PIN 回归（两机）**
  - 拉起 `AssistantLockActivity`，先用 `adb -s <serial> shell uiautomator dump` 拉取布局并读取 `et_pin`、`btn_pin_regular`、`btn_pin_emergency` 真实 `bounds` 中心坐标（防止机 A `Override density=186` 点偏）。
  - ① 输入含大写字母与 `-` 的保底 PIN 并点击「保底 PIN 解锁」：核验进入 `AssistantHomeActivity`、logcat 出现 `emergency_pin_accepted`、`dumpsys activity` 显示 Lock Task 非 `LOCKED`、软键盘未全屏遮挡底栏按钮、记录单次 PBKDF2 校验耗时无 ANR。
  - ② 重新锁定后输入含数字与小写字母的常规 PIN 并点击「常规 PIN 解锁」：核验进入 `AssistantHomeActivity` 且 Lock Task 非 `LOCKED`。全程确认日志不含 PIN 明文。

- [ ] **Step 3: 复测无标记时广播门禁（两机）**
  - 删除 `/data/local/tmp/vf_assistant_escape`，锁定态下执行 `adb -s <serial> shell am broadcast -a com.example.rk3288_opencv.assistant.action.EXIT_KIOSK --es reason test_no_marker`。
  - 判据：前台仍为 `AssistantLockActivity`，`dumpsys activity` 中 Lock Task 仍为 `LOCKED`，无退出审计日志。

- [ ] **Step 4: 复测运行时逃生与无障碍稳态（两机）**
  - 保持锁定态并执行 `python scripts/assistant_adb_ops.py emergency-unlock --serial <serial>`。
  - 判据：前台变为系统 Launcher；`dumpsys activity` 显示 Lock Task 已释放（非 `LOCKED`）；App 日志记录退出被接受；**等待 3–5 秒后复查前台**，确认未被 `AssistantLockAccessibilityService` 拉回锁屏页。

- [ ] **Step 5: 复测非锁定态 + 逃生标记门禁（两机）**
  - 保留 `/data/local/tmp/vf_assistant_escape`，分别在 `AssistantHomeActivity` 与系统 `Launcher` 前台状态下发送 `adb -s <serial> shell am broadcast -a com.example.rk3288_opencv.assistant.action.EXIT_KIOSK --es reason test_inactive`。
  - 判据：不拉起 `AssistantLockActivity`，前台页面保持不变，无异常退出日志。

- [ ] **Step 6: 清理现场与防变砖复核（两机）**
  - 删除 `/data/local/tmp/vf_assistant_escape`、恢复 `assistant_mode_enabled=false`、移除测试注入的 `assistant_runtime.xml`、删除本机临时配对目录；复核 `:5555` 仍开启且设备状态正常。

- [ ] **Step 7: 回填验收文档并过文档门禁**
  - 更新 `docs/guides/rk3288-device-acceptance.md` §7.1 中「最终保底离线 PIN 解锁」与「运行时 `EXIT_KIOSK` 逃生广播」两行（登记两机结果、日期、单次 PBKDF2 耗时与脱敏证据摘要）；总体结论保留「部分通过，整体未通过」并说明仅 A 组关闭。
  - 按需同步 `docs/index.md` 对应条目状态描述。
  - Run: `node scripts/docs-sync-audit.js --skip-links` 与 `git diff --check`；Expected: `high=0, medium=0`，退出码 0。
