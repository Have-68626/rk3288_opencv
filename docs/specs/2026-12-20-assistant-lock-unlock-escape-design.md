<!-- DOCSYNC_DOC
type=design
status=living
as_of=2026-12-20
-->

# 桌面助手锁屏 PIN 输入与运行时逃生广播设计（A 组）

本规格是 2026-12-20 对 1206 助手终端的 6 项失败/阻塞及 1205 遗留项拆分评估中的 **A 组**，仅覆盖两项锁屏可用性缺陷：① 保底离线 PIN 无法输入；② 运行时 `EXIT_KIOSK` 逃生广播未被处理。其余 B–E 组不在本规格范围内。背景与既有真机结论见 [RK3288 设备验收指南](../guides/rk3288-device-acceptance.md)。

## 1. 背景与问题

2026-12-20 无人值守真机验收暴露以下两项失败：

1. **最终保底离线 PIN 解锁失败（两机）**：`activity_assistant_lock.xml` 中 `et_pin` 的 `inputType` 为 `numberPassword`，只能输入数字；而保底 PIN 由配对脚本生成，格式为 4 组 4 位大写字母/数字用 `-` 连接（字符集 `ABCDEFGHJKLMNPQRSTUVWXYZ23456789`，例如 `ABCD-EFGH-JKLM-NPQR`），因此无法在锁屏页输入，日志中没有 `emergency_pin_accepted` 审计事件。另外后端 `PUT /api/v1/assistant/pin` 允许常规 PIN 最长 64 字符，而布局 `maxLength` 仅为 32。
2. **运行时 `EXIT_KIOSK` 逃生广播失败（机 A 实测）**：`scripts/assistant_adb_ops.py emergency-unlock` 会先写 `/data/local/tmp/vf_assistant_escape` 再广播 `com.example.rk3288_opencv.assistant.action.EXIT_KIOSK`，但 App 没有注册任何监听该 action 的接收器，锁屏页仍停留在前台。同时，`Activity.stopLockTask()` 必须由处于 Lock Task 模式中的 `AssistantLockActivity` 调用，无法只在普通 `BroadcastReceiver` 内直接完成。

## 2. 目标与非目标

### 2.1 目标

- 锁屏 PIN 输入框以密文方式接受字母、数字与连字符等任意文本，最多 64 字符，且不改写用户输入（不做大小写转换或首尾空白裁剪），两种 PIN 都按原样参与既有 PBKDF2 校验。
- 运行时存在逃生标记时，`EXIT_KIOSK` 广播必须使当前锁屏页退出 Lock Task、解除锁定态并回到系统原 Launcher；不改 `assistant_mode_enabled`，不删除逃生标记。
- 普通应用伪造 `EXIT_KIOSK` 广播时，在无逃生标记或未处于锁定态的情况下不得改变 Kiosk 状态或拉起任何 Activity。
- A 组实施完成后，必须在两台 RK3288 真机上复测保底 PIN 解锁与运行时逃生，并回填验收记录。

### 2.2 非目标

- 不涉及人脸解锁、15 秒前在座复核、双机 P2P 同步、1205 M4-9 遗留项或 M4-7 环境阻塞（分别属于 B–E 组）。
- 不修改 PIN 的 KDF 参数、信封格式、配对脚本或 `assistant_adb_ops.py` 的命令行与广播 action。
- 运行时逃生不自动关闭助手模块总开关，也不自动清理 `/data/local/tmp/vf_assistant_escape`；这仍由运维操作决定。
- 不调整锁屏页其余布局与认证入口。

## 3. 设计

### 3.1 锁屏 PIN 输入

修改 `app/src/main/res/layout/activity_assistant_lock.xml` 中的 `et_pin`：

- `android:inputType` 由 `numberPassword` 改为 `textPassword|textNoSuggestions|textCapCharacters`；
- `android:maxLength` 由 `32` 改为 `64`，与后端 `PUT /api/v1/assistant/pin` 的长度上限一致；
- 保留 `android:importantForAutofill="no"`、`hint`、颜色与 ID。

`AssistantLockActivity.readAndClearPin()` 保持现有行为：点击任一 PIN 解锁按钮时立即读取文本并清空 `EditText`，随后 `OfflinePinVerifier` 在 `char[]` 上完成校验并在 `finally` 中擦除数组。输入内容不做 `trim`、大小写转换或字符过滤，确保与 Web 端设置的常规 PIN 及脚本生成的保底 PIN 字节一致。常规 PIN 与保底 PIN 继续共用该输入框，各自的成功/退避/错误 Toast 与退避逻辑不变；常规 PIN 校验成功后继续进入 `AssistantHomeActivity`。

### 3.2 运行时 `EXIT_KIOSK` 接收器

在 `assistant.lock` 包新增 `AssistantExitKioskReceiver extends BroadcastReceiver`：

- 公开常量 `ACTION_EXIT_KIOSK = "com.example.rk3288_opencv.assistant.action.EXIT_KIOSK"`，与 `scripts/assistant_adb_ops.py` 中已有 action 保持一致；逃生标记路径复用 `AssistantBootReceiver.ESCAPE_MARKER_PATH`（`/data/local/tmp/vf_assistant_escape`）。
- 提供纯 JVM 可测策略 `ExitPolicy.shouldExit(String action, boolean escapeMarkerPresent, boolean lockScreenActive)`：仅当 action 等于 `ACTION_EXIT_KIOSK`、逃标文件存在且 `KioskLockController.isLockScreenActive()` 为 true 时返回 true。
- `onReceive()` 先校验 `intent != null` 与上述策略；任一条件不满足时仅记录日志并返回，不启动 Activity、不修改任何状态。
- 校验通过后构造指向 `AssistantLockActivity` 的显式 Intent：action 仍为 `ACTION_EXIT_KIOSK`，携带 `reason` extra（若广播中存在），flags 为 `FLAG_ACTIVITY_NEW_TASK | FLAG_ACTIVITY_SINGLE_TOP | FLAG_ACTIVITY_CLEAR_TOP`，调用 `startActivity`；捕获 `RuntimeException` 并记录日志，避免接收器崩溃。
- 在 `app/src/main/AndroidManifest.xml` 注册该接收器，`android:enabled="true"`、`android:exported="true"`，`intent-filter` 仅监听上述 action。导出是 `adb shell am broadcast` 隐式广播能够送达的必要条件；实际放行由逃生标记与锁定态双重校验保护（见第 5 节）。

### 3.3 锁屏页执行退出

修改 `AssistantLockActivity`：

- 重写 `onNewIntent(Intent intent)`，调用 `super.onNewIntent(intent)` 与 `setIntent(intent)`；若 action 为 `ACTION_EXIT_KIOSK`，再次检查 `ExitPolicy`（action、逃生标记存在、锁定态），不满足则记录日志并忽略，满足则调用 `exitToLauncher()`。
- 新增 `exitToLauncher()`，按顺序执行：
  1. 停止周期刷新 `ticker`，调用 `lockMachine.unlockToAssistant()` 通知 `CameraWakeCallback.onStopCamera()` 停采并重置状态；
  2. 调用 `KioskLockController.exitLockedKiosk(this)`，由既有实现恢复系统栏、调用 `stopLockTask()` 并将 `lockScreenActive` 置为 false；记录返回的 `Outcome`（模式与原因，不含敏感信息）；
  3. 启动系统 Launcher：`Intent(Intent.ACTION_MAIN)` + `addCategory(Intent.CATEGORY_HOME)` + `addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)`；捕获 `RuntimeException` 并记录；
  4. 调用 `finishAndRemoveTask()` 结束并移除锁屏任务（API 21+ 可用）。
- 记录不含秘密的审计日志（如退出被接受/被忽略及原因），便于真机验收取证。

## 4. 数据流与错误处理

### 4.1 PIN 解锁数据流

1. 用户在 `et_pin` 输入常规或保底 PIN（密文显示）；
2. 点击解锁按钮，`readAndClearPin()` 读取并立即清空输入框；
3. `OfflinePinVerifier.verifyRegularPin` / `verifyEmergencyFallbackPin` 原样使用 `char[]` 做 PBKDF2 校验并擦除数组；
4. 通过时走既有正常解锁路径：`KioskLockController.exitLockedKiosk(this)`、`lockMachine.unlockToAssistant()`、启动 `AssistantHomeActivity`、`finish()`；失败时按既有 Toast 提示并刷新界面。

### 4.2 运行时逃生数据流

1. 运维脚本 `emergency-unlock` 写 `/data/local/tmp/vf_assistant_escape`，随后广播 `EXIT_KIOSK`；
2. `AssistantExitKioskReceiver` 在进程内校验 action、标记存在与锁定态；
3. 校验通过后显式转发到 `AssistantLockActivity`；
4. `onNewIntent` 二次校验标记与锁定态后执行 `exitToLauncher()`；
5. `exitLockedKiosk` 释放 Lock Task 并使 `KioskLockController.isLockScreenActive()` 为 false，无障碍服务不再强拉回锁屏；随后系统 Launcher 到前台，锁屏任务被移除。

### 4.3 失败处理

- 错误/缺失 action、逃生标记不存在、当前不在锁定态：接收器与 Activity 均只记录日志并忽略，不崩溃、不启动组件、不改变状态；
- 转发 Intent 启动异常：接收器捕获 `RuntimeException` 并记录日志；
- `stopLockTask()` 失败或异常：`KioskLockController.exitLockedKiosk()` 内部已捕获并返回 `Outcome`，`exitToLauncher()` 记录原因后仍尝试启动 Launcher 并结束锁屏任务；
- 启动 Launcher 异常：记录日志后仍执行 `finishAndRemoveTask()`，避免锁屏页残留阻塞操作。

## 5. 安全边界

- `AssistantExitKioskReceiver` 必须导出才能接收 `adb shell` 的隐式广播，因此可被普通第三方应用发送同 action 广播；安全门禁是 `/data/local/tmp/vf_assistant_escape` 必须存在。普通应用无权限在该目录创建文件，只有 `adb shell`（root）运维操作能写入，因此无法伪造逃生。
- `KioskLockController.isLockScreenActive()` 必须为 true，避免无关广播在非锁定态拉起 `AssistantLockActivity` 或误改状态。
- `AssistantLockActivity` 保持 `exported="false"`，外部应用无法直接启动；它只接受同进程接收器转发的显式 Intent，且 `onNewIntent` 再次校验逃生标记，防止标记在广播后被删除的竞态。
- 退出流程不修改 `assistant_mode_enabled`、不删除逃生标记、不触碰 ADB 端口或网络配置；运维清理标记后，下次重启由 `AssistantBootReceiver` 按原逻辑决定是否锁屏。
- PIN 明文不写入日志或文档；测试产生的配对文件必须删除。

## 6. 验证与验收

### 6.1 自动化验证

- 新增 JVM 单测 `AssistantExitKioskReceiverTest`（位于 `tests/unit/java/com/example/rk3288_opencv/assistant/lock/`）：
  - 覆盖 `ExitPolicy.shouldExit` 的真值组合：值为 true 仅出现在 action 匹配、逃生标记存在、锁定态为 true 三者同时成立时；
  - 源码/契约检查：接收器校验逃生标记与 `KioskLockController.isLockScreenActive`，目标是 `AssistantLockActivity`；锁屏 Activity 的 `onNewIntent` 处理 `ACTION_EXIT_KIOSK`，退出路径调用 `exitLockedKiosk` 并启动 HOME；`activity_assistant_lock.xml` 中 `et_pin` 不含 `numberPassword`，包含 `textPassword`、`textNoSuggestions`、`textCapCharacters` 且 `maxLength` 不小于 64。
- 扩展 `tests/scripts/android-boundary-contract.test.js`：断言 Manifest 声明 `AssistantExitKioskReceiver` 且 `exported="true"`、intent-filter 包含 `EXIT_KIOSK` action；保留既有 DeviceAdmin/无障碍/禁止 `QUERY_ALL_PACKAGES` 断言。
- 门禁命令：
  - `./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest :app:lintDebug`
  - `node --test tests/scripts/android-boundary-contract.test.js tests/scripts/security-policy-audit.test.js`
  - `python -m unittest discover -s tests/scripts -p "test_assistant_ops_scripts.py"`（脚本未改，作回归）
- 修改文档后运行 `node scripts/docs-sync-audit.js --skip-links`，要求 `high=0`、`medium=0`。

### 6.2 两台 RK3288 真机复测

在两台 RK3288（`192.168.5.2:5555`、`192.168.5.3:5555`）上使用真实 OpenCV+ncnn debug APK（`NCNN_DIR` 指向 Android SDK 目录构建，`adb install -r` 安装）复测：

1. **保底 PIN 解锁（两机）**：用一次性临时配对产物（仅存临时目录，校验后删除；明文 PIN 只在内存中持有、不写日志/文档）向 `assistant_runtime` 注入保底 PIN 信封，设置 `assistant_mode_enabled=true` 且无逃生标记，拉起锁屏页；在 `et_pin` 输入含字母与 `-` 的保底 PIN 并点击「保底 PIN 解锁」。判据：进入 `AssistantHomeActivity`；logcat 出现 `emergency_pin_accepted` 审计记录；日志与文档不含 PIN 明文。
2. **无标记时广播门禁（两机）**：清除逃生标记，锁定态下直接执行 `adb shell am broadcast -a com.example.rk3288_opencv.assistant.action.EXIT_KIOSK --es reason test_no_marker`。判据：前台仍为 `AssistantLockActivity`，`dumpsys activity` 中 Lock Task 状态仍为 `LOCKED`，无退出审计日志。
3. **运行时逃生（两机）**：保持锁定态并执行 `python scripts/assistant_adb_ops.py emergency-unlock --serial <serial>`。判据：前台变为系统 Launcher；`dumpsys activity` 显示 Lock Task 已释放（非 `LOCKED`）；App 日志记录退出被接受。
4. **清理与复核**：删除 `/data/local/tmp/vf_assistant_escape`，恢复 `assistant_mode_enabled=false`，移除测试注入的 `assistant_runtime.xml`，删除临时配对产物；确认 ADB `:5555` 仍开启、设备未变砖。

### 6.3 文档回填

- 更新 `docs/guides/rk3288-device-acceptance.md` §7.1 中「最终保底离线 PIN 解锁」与「运行时 `EXIT_KIOSK` 逃生广播」两行，登记本次修复后的两机实测结果、日期与证据摘要；
- 总体结论仍保留「部分通过，整体未通过」，并说明 A 组两项已关闭，其余 2A 人脸、15s 在座复核、双机 P2P、机 A 按钮自动化等问题未关闭；
- 在 `docs/index.md` 登记本规格。

## 7. 文件影响清单

- 修改 `app/src/main/res/layout/activity_assistant_lock.xml`（PIN 输入类型与最大长度）；
- 修改 `app/src/main/AndroidManifest.xml`（注册 `AssistantExitKioskReceiver`）；
- 修改 `src/java/com/example/rk3288_opencv/assistant/ui/AssistantLockActivity.java`（`onNewIntent` 与退出到 Launcher 流程）；
- 新增 `assistant.lock` 包下的 `AssistantExitKioskReceiver.java`；
- 新增 `tests/unit/java/com/example/rk3288_opencv/assistant/lock/` 下的 `AssistantExitKioskReceiverTest.java`，并扩展 `tests/scripts/android-boundary-contract.test.js`；
- 实施完成后更新 `docs/guides/rk3288-device-acceptance.md` 与 `docs/index.md`。
