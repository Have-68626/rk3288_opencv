<!-- DOCSYNC_DOC
type=design
status=snapshot
as_of=2026-12-21
-->

# 桌面助手锁屏 PIN 输入与运行时逃生广播设计（A 组）

本规格是 2026-12-20 对 1206 助手终端的 6 项失败/阻塞及 1205 遗留项拆分评估中的 **A 组**，仅覆盖两项锁屏可用性缺陷：① 保底离线 PIN 无法输入；② 运行时 `EXIT_KIOSK` 逃生广播未被处理。其余 B–E 组不在本规格范围内。背景与既有真机结论见 [RK3288 设备验收指南](../../guides/rk3288-device-acceptance.md)。

2026-12-21 审阅修订：将运行时 `EXIT_KIOSK` 由静态 Manifest 导出接收器改为 `AssistantLockActivity` 生命周期内动态注册（消除 `startActivity` 转发误进 `onCreate()` 重锁、`onNewIntent` → `onResume` 回弹、Android 8+ 隐式广播失效与 `ExportedReceiver` 告警）；去掉 `et_pin` 的 `textCapCharacters` 并补齐 `flagNoExtractUi`；增加后台单线程 PBKDF2 校验与防连点守卫；补齐真机复测步骤与契约正则修复要求。

## 1. 背景与问题

2026-12-20 无人值守真机验收暴露以下两项失败：

1. **最终保底离线 PIN 解锁失败（两机）**：`activity_assistant_lock.xml` 中 `et_pin` 的 `inputType` 为 `numberPassword`，只能输入数字；而保底 PIN 由配对脚本生成，格式为 4 组 4 位大写字母/数字用 `-` 连接（字符集 `ABCDEFGHJKLMNPQRSTUVWXYZ23456789`，例如 `ABCD-EFGH-JKLM-NPQR`），因此无法在锁屏页输入，日志中没有 `emergency_pin_accepted` 审计事件。另外后端 `PUT /api/v1/assistant/pin` 允许常规 PIN 最长 64 字符，而布局 `maxLength` 仅为 32。
2. **运行时 `EXIT_KIOSK` 逃生广播失败（机 A 实测）**：`scripts/assistant_adb_ops.py emergency-unlock` 会先写 `/data/local/tmp/vf_assistant_escape` 再广播 `com.example.rk3288_opencv.assistant.action.EXIT_KIOSK`（无 `-p` 包名的隐式广播），但 App 没有注册任何监听该 action 的接收器，锁屏页仍停留在前台。同时，`Activity.stopLockTask()` 必须由处于 Lock Task 模式中的 `AssistantLockActivity` 调用，无法在脱离 Activity 实例的普通静态 `BroadcastReceiver` 内直接完成。

## 2. 目标与非目标

### 2.1 目标

- 锁屏 PIN 输入框以密文方式接受字母、数字与连字符等任意单行文本，最多 64 字符，且不改写用户输入（不做大小写转换或首尾空白裁剪）；不默认锁定大写，不触发横屏全屏 ExtractUI 遮挡底栏按钮，两种 PIN 都按原样参与既有 PBKDF2 校验。
- PIN 校验不得阻塞 UI 主线程，避免 RK3288 单核执行 210,000 轮 PBKDF2 引发界面卡顿、ANR 或连点导致清空后的空串被误计为失败。
- 运行时 `EXIT_KIOSK` 采用锁屏页生命周期内动态注册，同时兼容 Android 7.1.2 与 Android 8–14（`targetSdk=34`），不在 `AndroidManifest.xml` 中永久暴露无权限的静态导出接收器。
- 运行时存在逃生标记且处于锁定态时，`EXIT_KIOSK` 广播必须使当前锁屏页幂等退出 Lock Task、解除锁定态并回到系统原 Launcher；不改 `assistant_mode_enabled`，不删除逃生标记。
- 普通应用伪造 `EXIT_KIOSK` 广播时，在无逃生标记或未处于锁定态的情况下不得改变 Kiosk 状态、不得触发退出或拉起任何 Activity。
- A 组实施完成后，必须在两台 RK3288 真机上复测保底 PIN 解锁、常规 PIN 回归、无标记门禁、非锁定态门禁与运行时逃生，并回填验收记录。

### 2.2 非目标

- 不涉及人脸解锁、15 秒前在座复核、双机 P2P 同步、1205 M4-9 遗留项或 M4-7 环境阻塞（分别属于 B–E 组）。
- 不修改 PIN 的 KDF 参数、信封格式、配对脚本或 `scripts/assistant_adb_ops.py` 的命令行与广播 action。
- 顺带记录的既有旁证项（不在本组修改范围）：`scripts/assistant_adb_ops.py` 第 26 行 `ACCESSIBILITY_COMPONENT` 拼写缺 `Lock`（与 Manifest 中的 `.assistant.lock.AssistantLockAccessibilityService` 不一致），留待后续运维脚本专项修正。
- 运行时逃生不自动关闭助手模块总开关，也不自动清理 `/data/local/tmp/vf_assistant_escape`；这仍由运维操作决定。
- 不调整锁屏页其余布局与认证入口。

## 3. 设计

### 3.1 锁屏 PIN 输入与异步校验

修改 `app/src/main/res/layout/activity_assistant_lock.xml` 中的 `et_pin`：

- `android:inputType` 由 `numberPassword` 改为 `textPassword|textNoSuggestions`（**去掉 `textCapCharacters`**，避免遵循该标志的软键盘默认锁大写而误伤大小写敏感的常规 PIN，也避免不同输入法在 `textPassword` 下行为不一致）；
- `android:maxLength` 由 `32` 改为 `64`，与后端 `PUT /api/v1/assistant/pin` 的长度上限一致；
- 补充 `android:maxLines="1"` 与 `android:imeOptions="actionDone|flagNoExtractUi"`，避免 1920×1080 横屏点击输入框时切入全屏 ExtractUI 遮挡底栏「常规 PIN 解锁」「保底 PIN 解锁」按钮；
- 保留 `android:importantForAutofill="no"`、`hint`、颜色与 ID。

`AssistantLockActivity.readAndClearPin()` 保持现有读取与清空语义：不做 `trim`、大小写转换或字符过滤，确保与 Web 端设置的常规 PIN 及脚本生成的保底 PIN 字节一致；常规 PIN 与保底 PIN 继续共用该输入框，各自的成功/退避/错误 Toast 与退避逻辑不变，常规 PIN 校验成功后继续进入 `AssistantHomeActivity`。

为避免 RK3288 Cortex-A17 主线程同步跑 210,000 轮 PBKDF2 引发卡顿/ANR 与连点误计失败，在 `AssistantLockActivity` 内将 PIN 校验改为后台单线程异步执行并防连点：

- 持有单线程 `ExecutorService`（在 `onDestroy()` 中 `shutdownNow()`）与 `boolean verifyingPin` 标志；
- 点击 `btn_pin_regular` 或 `btn_pin_emergency` 时，若 `verifyingPin` 或 `exiting` 为 `true` 直接忽略；
- 否则在主线程置 `verifyingPin = true`、禁用两个 PIN 按钮，调用 `readAndClearPin(pinInput)` 取得 `char[]` 后提交到后台线程执行 `OfflinePinVerifier.verifyRegularPin(pin)` 或 `verifyEmergencyFallbackPin(pin)`（`OfflinePinVerifier` 仍在 `finally` 中擦除 `char[]`）；
- 通过 `runOnUiThread` 或 `handler.post` 切回主线程处理结果前，先检查 `exiting || isFinishing() || isDestroyed()`（已退出或已销毁则直接丢弃结果）；
- 若仍存活，恢复 `verifyingPin = false` 与两个 PIN 按钮可用态；校验通过则走既有 `unlockAndEnterHome()`，失败则按既有 Toast 提示并调用 `render()`。

### 3.2 运行时 `EXIT_KIOSK` 动态接收器

在 `assistant.lock` 包新增 `AssistantExitKioskReceiver extends BroadcastReceiver`：

- 公开常量 `ACTION_EXIT_KIOSK = "com.example.rk3288_opencv.assistant.action.EXIT_KIOSK"`，与 `scripts/assistant_adb_ops.py` 中已有 action 保持一致；逃生标记路径复用 `AssistantBootReceiver.ESCAPE_MARKER_PATH`（`/data/local/tmp/vf_assistant_escape`）。
- 提供纯 JVM 可测策略 `ExitPolicy.shouldExit(String action, boolean escapeMarkerPresent, boolean lockScreenActive)`：仅当 `action` 等于 `ACTION_EXIT_KIOSK`、逃生标记文件存在且 `KioskLockController.isLockScreenActive()` 为 `true` 时返回 `true`。
- 定义轻量回调接口 `ExitCallback { void onExitRequested(String reason); }`，通过构造方法注入；`onReceive()` 先校验 `intent != null` 与 `ExitPolicy.shouldExit(...)`，任一条件不满足仅记录不含秘密的日志并返回；满足时从 `intent` 读取可选 `reason` extra（做限长与去换行/控制字符脱敏），直接调用 `callback.onExitRequested(reason)`。**该接收器绝不调用 `startActivity()` 拉起新 Activity。**

选择**在 `AssistantLockActivity` 生命周期内动态注册**，而非在 `app/src/main/AndroidManifest.xml` 中注册静态 `exported="true"` 接收器转发 `onNewIntent`，基于以下 4 项理由：

1. **全版本兼容隐式广播**：`scripts/assistant_adb_ops.py` 发送的是不带 `-p` 的纯隐式广播；动态注册在 Android 7.1.2 与 Android 8–14（`targetSdk=34`）均可送达，而静态 Manifest 接收器在 Android 8+ 上无法接收无 `-p` 隐式广播。
2. **消除逃生反重锁与生命周期竞态**：无需经过 `startActivity(FLAG_ACTIVITY_NEW_TASK | FLAG_ACTIVITY_SINGLE_TOP | FLAG_ACTIVITY_CLEAR_TOP)` 中转，彻底避免实例被销毁重建或被其它窗口压栈时误走 `onCreate()` 重新执行 `enterLockedKiosk(this)`，也消除 `onNewIntent()` 后紧跟 `onResume()` 的竞态窗口。
3. **收敛暴露面与 Lint 告警**：不在 Manifest 永久暴露无权限的 `exported="true"` 接收器，消除 `:app:lintDebug` 的 `ExportedReceiver` 告警及第三方 App 在非锁定态唤醒冷进程的风险。
4. **职责边界清晰**：进程不存在或 `AssistantLockActivity` 未存活时，不存在活跃 Lock Task 需要释放；开机防锁屏仍由既有 `AssistantBootReceiver` 负责。

### 3.3 锁屏页生命周期防护与执行退出

修改 `AssistantLockActivity`（无需修改 `app/src/main/AndroidManifest.xml`）：

- 新增字段：`boolean exiting`、`boolean exitReceiverRegistered`、`AssistantExitKioskReceiver exitKioskReceiver`、`boolean verifyingPin` 与单线程 `ExecutorService pinExecutor`。
- 在 `onCreate()` 调用 `KioskLockController.enterLockedKiosk(this)` 之后，构造 `AssistantExitKioskReceiver`（回调直接调用 `exitToLauncher(reason)`），通过 `ContextCompat.registerReceiver(this, exitKioskReceiver, new IntentFilter(AssistantExitKioskReceiver.ACTION_EXIT_KIOSK), ContextCompat.RECEIVER_EXPORTED)` 动态注册（当前依赖 `androidx.appcompat:appcompat:1.6.1` 已传递引入支持该 API 的 `androidx.core`）；注册成功置 `exitReceiverRegistered = true`，捕获 `RuntimeException` 并记录日志，避免锁屏页启动崩溃。
- 在 `onResume()` 开头增加守卫：`if (exiting || isFinishing()) return;`，防止退出途中重新置 `resumed = true` 或重新启动 `ticker`。
- 重写 `onDestroy()`：
  1. 若 `exitReceiverRegistered` 为 `true`，调用 `unregisterReceiver(exitKioskReceiver)` 并将标志置 `false`（捕获 `IllegalArgumentException` 等异常保证幂等）；
  2. 置 `resumed = false`，调用 `handler.removeCallbacks(ticker)`；
  3. 调用 `pinExecutor.shutdownNow()`；
  4. 兜底调用 `KioskLockController.setLockScreenActive(false)`，防止锁屏页异常销毁导致全局锁定态永久卡死为 `true`（仅在 `!isChangingConfigurations()` 等场景或直接兜底重置，注意当前 `AssistantLockActivity` 已声明 `configChanges="orientation|screenSize|screenLayout"`，正常不会因方向变化销毁重建）。
- 新增幂等方法 `exitToLauncher(String reason)`（若 `exiting` 已为 `true` 直接返回）：
  1. 立即置 `exiting = true`、`resumed = false`、`handler.removeCallbacks(ticker)`，调用 `lockMachine.unlockToAssistant()` 通知 `CameraWakeCallback.onStopCamera()` 停采并重置状态；
  2. 调用 `KioskLockController.exitLockedKiosk(this)`，由既有实现先将 `lockScreenActive` 置为 `false`、恢复系统栏，再调用 `stopLockTask()`；记录返回的 `Outcome`（模式、原因与脱敏限长的触发 `reason`，不含敏感信息）；
  3. 启动系统 Launcher：`Intent(Intent.ACTION_MAIN)` + `addCategory(Intent.CATEGORY_HOME)` + `addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)`；捕获 `RuntimeException` 并记录；
  4. 调用 `finishAndRemoveTask()` 结束并移除锁屏任务（说明：当 `AssistantLockActivity` 由 `MainActivity` 同栈拉起时，API 25 上非根 Activity 调用 `finishAndRemoveTask()` 不会移出底下的 `MainActivity` 后台任务，但系统 HOME 已切至前台，可接受）。
- 记录不含秘密的审计日志（如退出被接受/被忽略及脱敏原因），便于真机验收取证。

## 4. 数据流与错误处理

### 4.1 PIN 解锁数据流

1. 用户在 `et_pin` 输入常规或保底 PIN（单行密文显示，不锁大写，不触发全屏 ExtractUI）；
2. 点击解锁按钮，主线程校验 `!verifyingPin && !exiting`，置 `verifyingPin = true`、禁用两个 PIN 按钮，`readAndClearPin()` 读取并立即清空输入框；
3. 后台单线程调用 `OfflinePinVerifier.verifyRegularPin` / `verifyEmergencyFallbackPin`，原样使用 `char[]` 做 PBKDF2 校验并在 `finally` 中擦除数组；
4. 结果切回主线程：若页面已进入 `exiting || isFinishing() || isDestroyed()` 则丢弃；否则恢复按钮可用态与 `verifyingPin = false`，通过时走既有正常解锁路径（`KioskLockController.exitLockedKiosk(this)`、`lockMachine.unlockToAssistant()`、启动 `AssistantHomeActivity`、`finish()`），失败时按既有 Toast 提示并刷新界面。

### 4.2 运行时逃生数据流

1. 运维脚本 `emergency-unlock` 写 `/data/local/tmp/vf_assistant_escape`，随后广播 `EXIT_KIOSK`；
2. 仅当 `AssistantLockActivity` 存活并已动态注册 `AssistantExitKioskReceiver` 时接收该广播，在主线程调用 `ExitPolicy.shouldExit(action, escapeMarkerPresent, KioskLockController.isLockScreenActive())`；
3. 校验通过后直接通过 `ExitCallback` 回调当前 `AssistantLockActivity` 实例的 `exitToLauncher(reason)`（无 `startActivity` 转发、无 `onNewIntent` 中转）；
4. `exitToLauncher()` 置 `exiting = true` 防重入并阻止 `onResume` 回弹，停 `ticker` 与相机，调用 `exitLockedKiosk`（先置 `lockScreenActive = false`，再 `stopLockTask()`），使无障碍服务不再强拉回锁屏；随后启动系统 Launcher 并调用 `finishAndRemoveTask()`。

### 4.3 失败处理

- 错误/缺失 `action`、逃生标记不存在、当前不在锁定态：接收器仅记录不含秘密的日志并忽略，不崩溃、不触发回调、不改变状态；
- `ContextCompat.registerReceiver` 或 `unregisterReceiver` 抛出 `RuntimeException`：捕获并记录日志，不崩溃且状态标志保持一致；
- 重复广播触发：由 `exiting` 标志位保证 `exitToLauncher()` 幂等执行一次；
- `stopLockTask()` 失败或异常：`KioskLockController.exitLockedKiosk()` 内部已捕获并返回 `Outcome`，`exitToLauncher()` 记录原因后仍尝试启动 Launcher 并结束锁屏任务；
- 启动 Launcher 异常：记录日志后仍执行 `finishAndRemoveTask()`，避免锁屏页残留阻塞操作；
- 锁屏页异常销毁：`onDestroy()` 注销接收器、停止执行器并兜底重置 `KioskLockController.setLockScreenActive(false)`。

## 5. 安全边界

- **最小暴露面**：`app/src/main/AndroidManifest.xml` 不新增任何 `exported="true"` 静态接收器；`AssistantExitKioskReceiver` 仅在 `AssistantLockActivity` 存活期间通过 `ContextCompat.RECEIVER_EXPORTED` 动态注册以接收 `adb shell` 的隐式逃生广播。
- **逃生标记门禁**：动态接收器虽可被普通第三方应用在锁定页存活期间发送同 action 广播，但放行前提是 `/data/local/tmp/vf_assistant_escape` 存在。普通应用无权限在该目录创建文件，只有 `adb shell`（root）运维操作能写入，因此无法伪造逃生。
- **非锁定态零误触发**：未打开锁屏页时接收器根本未注册；即使接收器仍存活的极短窗口内，`ExitPolicy` 亦要求 `KioskLockController.isLockScreenActive()` 为 `true`。
- **Activity 不导出**：`AssistantLockActivity` 保持 `exported="false"`，外部应用无法直接启动。
- **跨版本 SELinux 提示**：当前 RK3288（Android 7.1.2）实测 App 可读取 `/data/local/tmp/vf_assistant_escape` 存在性；未来若升级到高版本 Android 且 SELinux 限制 `untrusted_app` 对 `/data/local/tmp` 执行 `stat`，需重新评估逃生标记路径或改为受权通道。
- **状态与密钥卫生**：退出流程不修改 `assistant_mode_enabled`、不删除逃生标记、不触碰 ADB 端口或网络配置；PIN 明文不写入日志或文档；测试产生的配对文件必须删除。

## 6. 验证与验收

### 6.1 自动化验证

- 新增 JVM 单测 `AssistantExitKioskReceiverTest`（位于 `tests/unit/java/com/example/rk3288_opencv/assistant/lock/`）：
  - 覆盖 `ExitPolicy.shouldExit` 的全部真值组合：结果为 `true` 仅出现在 `action` 匹配、逃生标记存在、锁定态为 `true` 三者同时成立时；
  - 源码/契约检查：接收器校验逃生标记与 `KioskLockController.isLockScreenActive`，通过回调触发退出且不含 `startActivity`；锁屏 `AssistantLockActivity` 包含 `ContextCompat.registerReceiver` + `RECEIVER_EXPORTED`、`unregisterReceiver`、`onResume` 对 `exiting`/`isFinishing` 的守卫、`onDestroy` 兜底重置 `lockScreenActive`、后台线程 PIN 校验与按钮禁用防连点、`exitLockedKiosk` 与 `CATEGORY_HOME`；`activity_assistant_lock.xml` 中 `et_pin` 不含 `numberPassword` 和 `textCapCharacters`，包含 `textPassword`、`textNoSuggestions`、`flagNoExtractUi` 且 `maxLength` 为 `64`。
- 修复并扩展 `tests/scripts/android-boundary-contract.test.js`：
  - 将既有第 49 行 `/<receiver\b[\s\S]*?\/>/g` 截断正则缺陷修正为 `/<receiver\b[\s\S]*?<\/receiver>/g`，确保在同一完整 `<receiver>...</receiver>` 组件块内校验 `name`、权限与子标签（避免被 `<meta-data ... />` 提前截断）；
  - 新增负向断言：确认 `app/src/main/AndroidManifest.xml` 不声明静态 `AssistantExitKioskReceiver`，也不暴露监听 `EXIT_KIOSK` 的静态导出接收器；保留既有 DeviceAdmin / BootReceiver / 无障碍 / 禁止 `QUERY_ALL_PACKAGES` 断言。
- 门禁命令：
  - `./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest :app:lintDebug`
  - `node --test tests/scripts/android-boundary-contract.test.js tests/scripts/security-policy-audit.test.js`
  - `python -m unittest discover -s tests/scripts -p "test_assistant_ops_scripts.py"`（脚本未改，作回归）
- 修改文档后运行 `node scripts/docs-sync-audit.js --skip-links`，要求 `high=0`、`medium=0`。

### 6.2 两台 RK3288 真机复测

在两台 RK3288（`192.168.5.2:5555`、`192.168.5.3:5555`）上使用真实 OpenCV+ncnn debug APK（`NCNN_DIR` 指向 Android SDK 目录构建，`adb install -r` 安装）复测：

1. **保底 PIN 解锁与常规 PIN 回归（两机）**：注入 `assistant_runtime.xml` 前须先执行 `am force-stop com.example.rk3288_opencv`，并确保写入后文件属主/权限与 App UID 一致，避免进程内 `SharedPreferences` 缓存导致未重新加载；用一次性临时配对产物（仅存临时目录，校验后删除；明文 PIN 只在内存中持有、不写日志/文档）同时注入保底 PIN 信封与一条含数字及小写字母的常规 PIN 信封，设置 `assistant_mode_enabled=true` 且无逃生标记，拉起锁屏页。点击输入框与按钮前须先用 `uiautomator dump` 获取 `et_pin`、`btn_pin_regular`、`btn_pin_emergency` 的真实 `bounds` 坐标（防机 A `Override density=186` 坐标点偏）。分别验证：① 在 `et_pin` 输入含字母与 `-` 的保底 PIN 并点击「保底 PIN 解锁」，判据为进入 `AssistantHomeActivity`、logcat 出现 `emergency_pin_accepted` 审计记录、`dumpsys activity` 显示 Lock Task 已非 `LOCKED`、软键盘未全屏遮挡底栏按钮、记录单次 PBKDF2 校验耗时无 ANR；② 重新锁定后输入含数字与小写字母的常规 PIN 点击「常规 PIN 解锁」，判据为进入 `AssistantHomeActivity` 且 Lock Task 已非 `LOCKED`；日志与文档不含 PIN 明文。
2. **无标记时广播门禁（两机）**：清除逃生标记，锁定态下直接执行 `adb shell am broadcast -a com.example.rk3288_opencv.assistant.action.EXIT_KIOSK --es reason test_no_marker`。判据：前台仍为 `AssistantLockActivity`，`dumpsys activity` 中 Lock Task 状态仍为 `LOCKED`，无退出审计日志。
3. **运行时逃生与无障碍稳态（两机）**：保持锁定态并执行 `python scripts/assistant_adb_ops.py emergency-unlock --serial <serial>`。判据：前台变为系统 Launcher；`dumpsys activity` 显示 Lock Task 已释放（非 `LOCKED`）；App 日志记录退出被接受；**等待 3–5 秒后复查前台**，确认仍停留在系统 Launcher、未被 `AssistantLockAccessibilityService` 拉回锁屏页。
4. **非锁定态 + 逃生标记门禁（两机）**：保留逃生标记，分别在 `AssistantHomeActivity` 与系统 `Launcher` 前台状态下发送 `adb shell am broadcast -a com.example.rk3288_opencv.assistant.action.EXIT_KIOSK --es reason test_inactive`。判据：不拉起 `AssistantLockActivity`，前台页面保持不变，无异常退出日志。
5. **清理与复核**：删除 `/data/local/tmp/vf_assistant_escape`，恢复 `assistant_mode_enabled=false`，移除测试注入的 `assistant_runtime.xml`，删除临时配对产物；确认 ADB `:5555` 仍开启、设备未变砖。

### 6.3 文档回填

- 更新 `docs/guides/rk3288-device-acceptance.md` §7.1 中「最终保底离线 PIN 解锁」与「运行时 `EXIT_KIOSK` 逃生广播」两行，登记本次修复后的两机实测结果、日期、单次 PBKDF2 耗时与证据摘要；
- 总体结论仍保留「部分通过，整体未通过」，并说明 A 组两项已关闭，其余 2A 人脸、15s 在座复核、双机 P2P、机 A 按钮自动化等问题未关闭；
- `docs/index.md` 已在提交 `5c1b234` 登记本规格，实施完成后按需更新状态描述。

## 7. 文件影响清单

- 修改 `app/src/main/res/layout/activity_assistant_lock.xml`（PIN 输入类型去除 `textCapCharacters`、补齐 `maxLines="1"` 与 `flagNoExtractUi`、最大长度改为 `64`）；
- 新增 `assistant.lock` 包下的 `AssistantExitKioskReceiver`（纯 JVM `ExitPolicy` 与回调注入，无 `startActivity` 转发；**无需修改 `app/src/main/AndroidManifest.xml`**）；
- 修改 `src/java/com/example/rk3288_opencv/assistant/ui/AssistantLockActivity.java`（动态注册/注销接收器、`exiting` 守卫、`onDestroy` 兜底重置 `lockScreenActive`、后台单线程 PBKDF2 校验防连点、幂等 `exitToLauncher`）；
- 新增 `tests/unit/java/com/example/rk3288_opencv/assistant/lock/` 下的 `AssistantExitKioskReceiverTest`，并修复/扩展 `tests/scripts/android-boundary-contract.test.js`；
- 实施完成后更新 `docs/guides/rk3288-device-acceptance.md`（`docs/index.md` 已登记，按需同步）。
