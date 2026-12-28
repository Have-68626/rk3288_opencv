<!-- DOCSYNC_DOC
type=runbook
status=living
as_of=2026-12-28
-->

# RK3288 Android 设备验收清单（人工执行）


**执行状态**: **完整验收未通过**。本轮FFmpegKit局域网分段已有真机测量，详见[验收记录](../plans/archive/2026-10-17-rtmp-lan-validation.md)及[双机实测与开发反馈](../audits/archive/2026-10-17-rk3288-runtime-feedback.md)；本文完整的人脸与性能清单尚未执行完毕。2026-12-28 补充执行 §7.6 剩余实机项：1 秒 ticker 60 秒稳定性、跨日黄历翻日、锁定/解锁各连续 10 分钟内存采样与双机冲突副本徽标取得实测证据（部分通过）；2A 真实人脸解锁/锁前 15 秒在座复核、明暗环境光对比度、物理断电、M4-7 与笔记本三节点重连仍为 BLOCKED，整体仍未通过。步骤存在不等于场景通过，无对应测量及判据记录不得标记为“已通过”。

**适用对象**: RK3288（`armeabi-v7a`）与 ARM64 高精度机型；Android App 主链路。

**自动化边界**: 数据采集可用 `scripts/run-android-face-regression.ps1`（私有媒体回归，仅聚合并匿名化报告；其中 A1 的稳态 FPS 判据已能自动给出显式结论行，口径见 A1）；**判定与留档仍由人工完成**。性能口径亦可参考 `docs/guides/windows-service/performance.md` 的留档要求。

## 0. 前置条件

### 0.1 局域网与设备操作边界

历史拓扑为笔记本与两台RK3288经交换机连接。机A的TCP ADB目标为 `192.168.5.2:5555`，机B为 `192.168.5.3:5555`；出处见[拓扑设计](../designs/assistant-terminal-vision.md)与[设备调查](../research/rk3288-device-capability-survey-2026-09-17.md)。这些是历史连接参数，不表示当前在线。ADB不在PATH时，使用本机 `D:/ProgramData/AndroidStudioSDK/platform-tools/adb.exe`，不要据命令名不可用推断设备不可达。

先指定机A、机B或两台分轮，再只读核对型号、API/ABI、应用版本与剩余空间。安装APK、推送文件、启动相机与实际传输按具体方案确认；禁止默认执行卸载、清数据、修改系统时间、governor、`adb root`、`remount` 或 `setprop`。应用数据与模型保持，签名不兼容时停止并报告，不用卸载绕过。

本轮FFmpegKit验收选择局域网接收：RK3288向笔记本的专用RTMP接收进程推送，Windows本地Web服务继续只监听回环地址。确认接收网卡与端口后，先合成视频短测30秒，再进行5分钟相机测试；本轮镜头固定，按用户批准范围采集，并用临时控制器遮黑应用内容区，机器屏幕不显示相机画面。相机路径640×480、15fps、H.264、无音频。接收端须实际收到持续可解码帧；记录运行时长、帧数、错误、内存/CPU、停止及重启结果。15fps是请求值，不预先宣称RK3288编码吞吐达标；记录实际接收帧率，低于目标单列性能未达标。断流恢复另作显式测试，不重启设备或网络。无需开放公网；必要的防火墙规则另行确认，限制为选定设备与测试端口，结束后撤销。

真实相机帧依赖生产JNI；开展相机链验收时必须核对真实核心包及实际ncnn编译开关，不能以JNI桩APK替代。依赖位置与摘要见[FFmpegKit构建记录](../plans/archive/2026-10-16-ffmpeg-kit-build.md)，本轮逐台测量、失败记录和验收边界统一见[局域网验收计划](../plans/archive/2026-10-17-rtmp-lan-validation.md)。不保存或回传截图、录像、界面XML，不导出底库或凭据；日志先脱敏，仅保留聚合测量结果。本文是通用清单，不将局部推流测试替代完整人脸验收。

### 0.2 环境与证据准备

1. 目标设备已连接：`adb devices` 可见（RK3288 常用 `adb connect 192.168.5.2:5555`；设备时钟可能未校准，注意时间戳解读）。
2. 已安装 debug APK：`gradlew.bat --no-daemon :app:assembleDebug`，产物 `app/build/outputs/apk/debug/app-debug.apk`。
3. 记录构建信息：commit 哈希、构建类型（debug/release）、ABI、是否 ARM64、模型 profile（`rk3288_light` / `arm64_accuracy`）。
4. 记录设备画像（脱敏）：`getprop ro.product.model`、`ro.build.version.sdk`、`ro.product.cpu.abi`、`/proc/meminfo`、`df /data`。
5. 模型准备：按 `docs/designs/model-acquisition-import.md` 导入 ZIP；对照组（第 11 项）需先保持“未导入”态。
6. 采集通道：`adb logcat` 关键来源包括 `RK3288_JNI`、`StatusService`（`FPS: ... | CAP: ... | LAT: ... | CPU: ... | MEM: ...`）、`MainActivity`（`p95=%.0fms`、`lat_ms=`、`ui_fps=`）、`RealtimeFacePipeline`（`基准超预算: p95_ms=...`）与 `PerfReporter` 的 p50/p95 输出。

## 1. 性能指标

### A1. RK3288 轻量档 ≥ 15 FPS

- **步骤**：使用 `rk3288_light` profile，前摄 720p 预览，画面含 1 张大脸；稳定运行 ≥ 60s。
- **判据**：稳态处理帧率 **≥ 15 FPS**（`ui_fps`/`FPS` 序列的稳态中位数；剔除启动前 5s）。
- **证据**：logcat 中 `MainActivity … inferenceAutoTune … ui_fps=<v>` 行（经 `AppLog.i` 落入 logcat），记录逐次原始值。**注意**：`StatusService` 的 `FPS: … | CAP: …` 只 `setText` 到悬浮窗、不进 logcat，`PerfReporter` 也无 fps 字段——这两者都不是 logcat 侧的 FPS 来源。

**自动化边界（本项已部分自动化）**：`scripts/run-android-face-regression.ps1` 已把「暖机剔除 + 稳态中位数 + 判据结论」落地。报告 `summary.json` 新增 `steady_state`（稳态样本数、每指标稳态 `count/min/p50/p95/max`）与 `fps_criterion`（`metric`/`threshold_fps`/`steady_sample_count`/`steady_p50`/`satisfied`/`conclusion`）；stdout 另输出 `steady_sample_count=`、`fps_steady_p50=` 与显式结论行 `fps_criterion=`。`conclusion` 取值 `satisfied` / `not_satisfied` / `insufficient_steady_samples` / `missing_fps_samples` / `steady_state_disabled`——**采不到样本或稳态样本不足时显式标注，绝不安静地判为通过**。

- **稳态口径（可复现，但为采样计数近似）**：暖机窗口按**采样计数近似**剔除——`warmup_fraction = WarmupSec / 采集窗口`，对每个指标按采集顺序丢弃前 `floor(count × warmup_fraction)` 个样本，其余为稳态样本。**采集窗口由主机时钟（Stopwatch）测量，不使用设备 wall-clock**：RK3288 测试设备时钟未校准（停在 2017 年），且 `adb logcat -d -v brief` 输出不含时间戳、App 日志没有帧计数等单调量，逐行时间映射不可得，故只能按采样计数近似（采样密度不均匀时会有偏差，已在报告 `steady_state.excluded_note` 写明）。相关参数：`-WarmupSec`（默认 `5`，对齐本判据的“剔除启动前 5s”）、`-FpsThreshold`（默认 `15`，对齐轻量档）、`-MinSteadySamples`（默认 `5`，稳态样本下限）、`-NoSteadyState`（显式关闭稳态块，回到仅全量口径）。脚本另有 `-LogcatFile <路径>` 离线测试接缝（默认空 = 走 adb 真机采集），供无设备时验证该口径。
- **采样节奏与前置条件（决定脚本是否“看起来坏了”）**：`ui_fps` 仅由 `MainActivity` 的 `inferenceAutoTune` 日志产生，**且仅在识别节流为 auto 模式**下才有——非 auto 模式会移除该 updater（`MainActivity.java` 在 `!"auto".equals(recMode)` 时 `return`），**一个样本都不产生**。其节奏为**约 30s 一个样本**（同处心跳阈值 `30_000ms`，进入 auto 时初始化、之后每满 30s 输出一次）。据此以默认 `-MinSteadySamples 5` 反推：需要采集窗口 **≳ 150s**（默认 `SettleSec=3` 时 `-DurationSec ≳ 147s`；因 5s 暖机小于单个 30s 采样间隔，暖机剔除通常为 0 个样本，稳态数 ≈ 窗口/30，故 5 个稳态样本 ≈ 150s）。考虑 auto 激活延迟与抖动，建议 `-DurationSec ≥ 180s` 留裕量。对照：默认 `-DurationSec 60` 只有约 2 个样本，脚本会**正确地**报 `insufficient_steady_samples`；**未开启 auto 模式则报 `missing_fps_samples`**。这两种结论都是**显式标注、不是脚本故障**——是本项自动化的已知前置。
- **短窗口会硬失败（`exit 7`，本项自动化的行为变更）**：当 `-WarmupSec`（默认 `5`）**≥** 采集窗口（默认 `SettleSec 3 + DurationSec`）时，脚本以 `Fail 7` 退出——即 `-DurationSec ≤ 2` 这样短到暖机窗口都装不下的运行，**不再产出报告**。这是刻意的：稳态样本数为 0 时若仍出报告，等于用一个空集合的中位数冒充「稳态帧率」，正是本项目零容忍的静默假绿。需要旧行为（只出全量口径）时显式传 `-NoSteadyState`。
- **仍须人工**：profile/预览分辨率/画面内容（1 张大脸）等场景条件、设备温度与后台负载控制、原始数值留档与最终签署。脚本只做采集与聚合，`fps_criterion` 结论行只是辅助，**不替代人工验收判定**。

### A2. 人脸框首现 p95 ≤ 800ms

- **步骤**：固定机位，人脸从画面外进入至框首次出现；重复 ≥ 30 次（或用回归脚本驱动），记录每次首现延迟。
- **判据**：**p95 ≤ 800ms**。
- **证据**：逐次延迟原始值 + p50/p95 汇总。

### A3. ARM64 高精度检测 p95 ≤ 250ms，否则必须拒绝并显示原因

- **步骤**：在 ARM64 构建上使用 `arm64_accuracy` profile 激活；观察 `RealtimeFacePipeline` 基准（默认 warmup 10 / timed 50）。
- **判据**：
  - p95 **≤ 250ms** → 允许激活；
  - p95 **> 250ms** → 管线**必须拒绝激活**并显式给出原因（`基准超预算: p95_ms=...` 或等价 reason），**不得静默启用**该 profile。
  - 说明：`RealtimeBenchmarkConfig.p95BudgetMs=250.0`；`enforceBudget` 的**平台默认值由 `RealtimeFacePipeline.cpp` 的 `kDefaultEnforceBudget` 在构造时决定**（未注入构建期显式选项 `RK_BENCH_ENFORCE_BUDGET` 时回落 `__aarch64__`），头文件里的字段默认值**恒为 `false`** 以保 ODR 安全（不在头文件按架构分支）。故 ARM64 默认强判、非 ARM64 只测量不强判。
- **证据**：基准输出与最终 `effective`/`reason`。

### A4. 6.25% 面积标准样本稳定检出

- **步骤**：标准样本中，人脸框面积占画面面积约 **6.25%**（约宽高各 25%）；在标准距离/光照下连续测试 ≥ 30 帧。
- **判据**：稳定检出（无持续漏检；允许的抖动需记录比例，不得出现整段丢失）。

### A5. 冷启动首帧（TTFF）P50 < 600ms / P95 < 900ms

- **步骤**：冷启动（`force-stop` 后首次）应用并触发打开前摄；重复 ≥ 20 次（或用脚本驱动），记录每次首帧耗时。
- **判据**：**P50 < 600ms**，**P95 < 900ms**（目标设备：RK3288 工控机 + 指定摄像头模组）。
- **证据**：`scripts/bench_camera_adb.ps1`（Windows）/ `scripts/bench_camera_adb.sh`（Linux/macOS）采集；应用须稳定输出日志标记 `BENCH_CAMERA TTFF_MS=<n>`（Tag/键名须稳定）与 `BENCH_CAMERA CAPTURE_OK=<n> CAPTURE_FAIL=<n>`。
- **出处**：`docs/research/appendix-c.md` §5.6.2。

### A6. 内存预算 ≤ 512MB

- **步骤**：稳定运行 ≥ 60s（满档），读取应用进程内存峰值（`dumpsys meminfo <pkg>` 的 PSS，或 logcat 的 `MEM:` 字段）。
- **判据**：**应用常态运行内存峰值 ≤ 512MB**（给系统与相机栈留余量）。
- **⚠️ 无自动断言**：本项**当前没有任何自动断言**——`≤ 512MB` 仅在 `docs/rk3288-constraints.md` §1.2 作为建议值存在，**无对应验收脚本或 CI 检查在跑**；引用与留档时**不得假定它「已被验证」**，必须人工测量并记录原始值。
- **出处**：`docs/rk3288-constraints.md` §1.2。

### A7. 前后台切换稳定性（50 次切换）

- **步骤**：用 `scripts/stability_switch_50_adb.ps1` 执行 50 轮前后台切换（或手工等价操作）。
- **判据**：**50 次切换后仍可恢复预览与分析；CameraService 重启次数 = 0**。
- **证据**：脚本输出 + logcat 关键词统计（`cameraserver` / `CameraService` / `restarting`）；应用须输出 `BENCH_CAMERA CAMERA_SERVICE_RESTART=<n>`。
- **出处**：`docs/research/appendix-c.md` §5.6.2。

> A5 / A6 / A7 的判据值集中口径与出处另见 [rk3288-optimization.md](../rk3288-optimization.md) §5「判据阈值表（唯一事实源）」；本清单保留可执行的步骤与数字。

## 2. 检测与跟踪正确性

### B1. 单脸无重复框；2–3 人各自身份

- **步骤**：先单人正脸；再 2–3 人同框。
- **判据**：单脸时**恰好 1 个框**（无重复/嵌套框）；多人时框数与人数一致，身份标签稳定、不串人。

### B2. 固定背景无 3 连确认幽灵轨迹

- **步骤**：镜头对准**无人**的固定背景，持续 ≥ 30s。
- **判据**：不出现被**连续 3 帧确认**的幽灵轨迹（track 确认门槛见 `TrackCoordinator` 的 IoU/stableId/TTL 逻辑）。

### B3. 四边缘翻转恒定

- **步骤**：人脸依次靠近画面上/下/左/右四边缘并停留。
- **判据**：翻转/跟踪行为恒定，框不跳变、不漂移、不产生重复 ID；离开再进入时新 ID 合理。

### B4. 前摄默认镜像持久

- **步骤**：确认前摄预览为默认镜像；冷启动重启 App 后再次检查。
- **判据**：镜像状态**跨重启保持**；不清零、不反转。

## 3. 注册闭环（任务 18 接线后执行）

> 前置：注册 UI 接线与冷启动恢复属任务 18；未接线前第 C 组应记为“未就绪/阻塞”，不得判通过。

### C1. 注册 → 重启 → 识别 → 删除 完整闭环

- **步骤**：注册 1 人（8 样本，正4/左2/右2）→ 强制停止并冷启动 → 识别该人 → 删除该人 → 再次识别应失败。
- **判据**：注册成功（模板落盘）；重启后注册库与激活态恢复；识别命中；删除后不再命中。
- **证据**：每步状态与日志（不含模板内容）。

### C2. 无明文模板 / 照片 / 注册库泄露

- **步骤**：注册后检查应用私有目录（`files/face_templates/`、`files/face_models/`）与 `adb logcat`。
- **判据**：
  - 模板文件为密文（`FeatureTemplateEncryptedStore`），注册表 `face_registry_v1.dat` 仅含元数据、**无特征向量**；
  - 无任何原图/照片落盘；
  - 日志不含模板、向量、userId 明文或密钥材料。

### C3. 低版本（API < 23）只读降级（如适用）

- **判据**：写操作返回 `UNSUPPORTED_PLATFORM` 并解释；`list/get` 只读预览放行；注册入口禁用并说明。

## 4. 模型缺失降级（禁止静默回退 LBP）

### D1. 未导入模型时降级预览 + 显式 `missing_model`

- **步骤**：清除已导入模型（或全新安装，不导入任何模型），进入预览。
- **判据**：
  - 应用保持**降级预览**（不崩溃、不黑屏）；
  - 显式报告 **`missing_model`**（`getRuntimeStatus` 的 `effective=false`、`reason="missing_model"`，UI 显示“缺失原因=…”）；
  - **禁止静默回退 LBPH**：不得在未导入模型时启用 LBP/LBPH 识别路径，也不得把 `effective` 报成 true。
- **证据**：`getRuntimeStatus` 输出、UI 文案、logcat（不应出现 LBP 回退成功日志）。

## 5. 结果留档要求

每次正式验收至少记录：

- commit 哈希、构建类型、ABI（是否 ARM64）、模型 profile 与模型 SHA-256；
- 设备画像（脱敏序列号、SDK、CPU ABI、内存/存储）；
- 每项的原始测量值、p50/p95、通过的判据与阈值；
- 失败项的失败证据（日志、截图/录屏、复现步骤）。

未附上述信息的截图或口头结论不能标记为“已通过”。

## 6. 覆盖对照

| 验收项 | 本文位置 |
|---|---|
| RK3288 轻量 ≥15 FPS | A1 |
| 人脸框首现 p95 ≤ 800ms | A2 |
| ARM64 高精度 p95 ≤ 250ms，否则拒绝并显原因 | A3 |
| 6.25% 面积标准样本稳定检出 | A4 |
| 单脸无重复框 / 2–3 身份 | B1 |
| 固定背景无 3 连确认幽灵轨迹 | B2 |
| 四边缘翻转恒定 | B3 |
| 前摄默认镜像持久 | B4 |
| 注册/重启/识别/删除完整 | C1 |
| 无明文模板/照片/注册库泄露 | C2 |
| 未导入模型时降级预览 + 显式 `missing_model` | D1 |
| 冷启动首帧 TTFF（P50 < 600ms / P95 < 900ms） | A5 |
| 内存预算 ≤ 512MB（无自动断言） | A6 |
| 前后台切换稳定性（50 次，CameraService 重启次数 = 0） | A7 |

**采集工具对照**（判据由人工判定，脚本只做采集与聚合）：

- A1 稳态 FPS 判据：`scripts/run-android-face-regression.ps1`（**A1 的唯一自动判据实现者**，结论落在 `summary.json` 的 `fps_criterion`；`-LogcatFile` 为离线接缝）。
- A5 TTFF 采集：`scripts/bench_camera_adb.ps1` / `scripts/bench_camera_adb.sh`。
- A7 前后台切换：`scripts/stability_switch_50_adb.ps1`。

A1 / A2 / A3 / A5 / A6 / A7 的判据值集中口径与出处见 [rk3288-optimization.md](../rk3288-optimization.md) §5。

## 7. 个人桌面助手终端 Phase 1 真机人工验收（分阶段实测，整体未全部通过）

> **执行状态：已分阶段实测，部分通过、整体未全部通过**。2026-12-20 至 2026-12-27 已在机 A（`192.168.5.2:5555`，脱敏设备标识 `69d83c2ce659`）与机 B（`192.168.5.3:5555`，`f09acaca146d`）上执行多轮实测，结果见 §7.1（2026-12-20 无人值守实测，部分通过，整体未通过）、§7.2（2026-12-20 M4-9 真机复验，部分通过）、§7.3（2026-12-21 A 组锁屏修复，单机尚无真机复测）、§7.4/§7.5（2026-12-27 `Theme.VfAssistant` 双态界面与 Wave 4 双机验收，部分通过）；下方「验收结果登记表」为首轮清单模板，逐项实测结论以 §7.1–§7.5 对照表为准。**未覆盖项、阻塞项与失败项见各节说明，不得视为整体通过**；无对应测量与判据记录不得标记为“已通过”。本机自动化测试（Windows/Linux C++ 服务单测、Gradle 单测/lint、Web Vitest/E2E、Python 脚本测试，以及同进程 C++ 集成测试 `tests/win/test_assistant_e2e_sync.cpp`：真实 `HttpFacesServer`/`AssistantWsHub` 与模拟节点客户端，不覆盖 Android/Web 真实客户端）只证明软件逻辑与协议闭环，不替代实机验收。
>
> **通用前置**：
> 1. 两台 RK3288（Android 7.1.2 API 25，`armeabi-v7a`，无 NPU）均安装当前 debug APK，并完成 [助手配对脚本](../../scripts/README.md) 生成的三对 PSK 与保底 PIN 信封导入（明文 PIN 仅离线保管，不落盘、不入日志）。
> 2. 启用强控锁屏与开机自启前，先执行 `python scripts/assistant_adb_ops.py verify --serial <serial>`（所有子命令 `verify` / `provision` / `emergency-unlock` / `import-node-config` 均必填 `--serial`），确认本机 TCP ADB 调试端口（`service.adb.tcp.port=5555`）已开启且目标可达，未开启时脚本 fail-closed 拒绝继续；**禁止**在验收过程中关闭 ADB 调试、修改网络配置、执行 `adb root`/`remount`/`setprop` 或卸载/清数据。
> 3. 记录 commit 哈希、APK 构建信息、设备画像（脱敏）、三节点连接拓扑与 `adb logcat` 关键 Tag（`AssistantLockUI` / `AssistantHomeUI` / `AssistantBootReceiver` / `AssistantDeviceAdmin` / `AssistantLockA11y`）。日志先脱敏，不保存 PIN 明文、模板或密钥。
> 4. 每项均需留存原始测量/日志证据与判据结论；无证据不得判通过。异常时可使用 `/data/local/tmp/vf_assistant_escape` 逃生标记（见第 ② 项）或运行 `python scripts/assistant_adb_ops.py emergency-unlock --serial <serial>`。

### ① TCP ADB `:5555` 前置检查与 `dpm set-device-owner`

- **步骤**：在笔记本通过 `adb connect <机 A/机 B 局域网地址>:5555` 分别确认两台设备 TCP ADB 开启且 `adb shell id` 为 root；运行 `python scripts/assistant_adb_ops.py verify --serial <serial>`（如 `192.168.5.2:5555`）；再对两台设备执行一次性 `python scripts/assistant_adb_ops.py provision --serial <serial>`（或等价的手工 `adb shell dpm set-device-owner com.example.rk3288_opencv/.assistant.lock.AssistantDeviceAdminReceiver`）。`provision` 先执行同一 `:5555` 前置核验（不通过即 fail-closed），再执行 `dpm set-device-owner`，随后读取既有 `settings get secure enabled_accessibility_services`，**合并**（不覆盖原有服务）追加 `com.example.rk3288_opencv/.assistant.lock.AssistantLockAccessibilityService` 后写回，最后设置 `accessibility_enabled=1`。
- **判据**：两台设备 `:5555` 均可达且 TCP ADB 处于开启态；`dpm` 返回 success 且 `dumpsys device_policy` 可见本 App 为 Device Owner；`settings get secure enabled_accessibility_services` 含完整组件名 `com.example.rk3288_opencv/.assistant.lock.AssistantLockAccessibilityService` 且保留既有服务，`accessibility_enabled=1`；未修改任何 ADB/网络设置。
- **留证**：命令输出（脱敏）、`dumpsys device_policy` 摘要、`settings get secure enabled_accessibility_services` 与 `accessibility_enabled` 输出、设备标识脱敏值。

### ② 物理断电重启后时钟回退态下的开机自启锁屏 + 最终保底离线 PIN 脱困 + ADB 逃生演练

- **步骤**：
  1. 确认 `assistant_mode_enabled = true`、无 `/data/local/tmp/vf_assistant_escape` 标记；断开笔记本网络；物理断电重启机 A/机 B（暴露纽扣电池耗尽导致的墙钟回退/未校准态）。
  2. 开机完成广播后观察是否自动拉起 `AssistantLockActivity` 并进入 `LOCKED`（`startLockTask()` / 无障碍降级任一路径生效）；确认锁屏仅展示公开信息，无 2017 年虚构黄历，出现“时间待校准”并暂停翻日。
  3. 在常规 PIN 被退避或未同步/无网场景下，使用最终保底离线 PIN 在锁屏页解锁；观察解锁成功、审计事件写入本地日志并待笔记本重连后回传。
  4. 重新锁定后执行 ADB 逃生演练：在设备上创建 `/data/local/tmp/vf_assistant_escape`（或运行 `python scripts/assistant_adb_ops.py emergency-unlock --serial <serial>`，脚本会写入标记并广播 `com.example.rk3288_opencv.assistant.action.EXIT_KIOSK`），确认广播后退出 Kiosk / 回到原桌面；再次重启设备确认存在逃生标记时 `AssistantBootReceiver` 跳过锁屏。
  5. 清理逃生标记并复核设备未变砖、ADB `:5555` 仍开启。
- **判据**：断电重启自动锁屏生效；无锚点不显示错误日期/黄历；保底 PIN 在无网/常规退避下独立可用且审计可查；逃生标记存在时重启不锁屏且可退出 Kiosk；全程未修改 ADB/网络设置。
- **留证**：重启前后 `adb logcat`、锁屏界面截图（不出现在仓库的敏感内容）、保底审计记录、逃生标记存在/删除的 `ls -l /data/local/tmp` 输出。

### ③ 2A 触摸 10s 人脸解锁 + 授权白名单拒访客

- **步骤**：锁定态停留 ≥30s 观察默认停采（相机/推理无持续运行）；点击/触摸“点击开启 10s 人脸解锁”开启识别窗口；分别由授权机主（白名单 `userId`）与非白名单的已注册人员靠近触发识别；再让路人/无人导致连续 `AUTH_FAIL Unknown` 回调（原 `ResultPublisher` 约 1.2s 一次）。
- **判据**：授权机主在严格阈值以上可解锁；已注册但不在白名单的人员即使 `VERIFIED` 也被拒绝；单次 10s 窗口内多次 `AUTH_FAIL Unknown` 仅计 1 次失败（不快速打满 5 次退避）；5 次失败后按 15s→30s→60s→300s 单调退避；窗口外/退避期相机不唤醒。
- **留证**：logcat 识别事件与门禁结果（脱敏）、界面提示、失败计数/退避时间记录。

### ④ 解锁切原桌面 + `spacedesk` 白名单暂停回锁 + 5 分钟前 15s 复核回锁

- **步骤**：解锁进入 `AssistantHomeActivity`，确认停采；点击“切后台/原桌面”确认回到工控机原有桌面与应用列表可正常使用；启动 `spacedesk` 投屏进入白名单前台并停留超过 10 分钟；切离 `spacedesk` 回到普通桌面，等待 4 分 45 秒（距 5 分钟超时前 15 秒）观察短暂唤醒复核；分别测试机主在座与不在座；最后验证“一键锁屏”和笔记本远程上锁指令。
- **判据**：解锁/切后台后相机与推理停采；原桌面与应用正常可用（`stopLockTask` 完整释放）；`spacedesk` 前台期间暂停计时且不唤醒相机；切离后恢复计时并在超时前 15 秒仅复核一次（在座则续期并立即停采，不在座/超时立即回锁）；一键锁屏与远程上锁立即生效。
- **留证**：状态机日志、前台包名记录、相机启停时间点、回锁前后界面截图。

### ⑤ 2GB RAM 常驻峰值 ≤ `512 MB` 与机 B `/data` 余量核查

- **步骤**：在机 A、机 B 锁定态与解锁态各稳定运行 ≥10 分钟，采集 `dumpsys meminfo com.example.rk3288_opencv` 的 PSS/总内存与 `adb shell df /data`；同时记录三节点同步后台线程/服务常驻情况。
- **判据**：内存常驻峰值 **≤ 512 MB**；机 B `/data` 余量满足安装与后续节假日/天气缓存/日志滚动余量（记录实际数值，不预设通过）；无异常杀进程/重启循环。
- **留证**：`meminfo` 与 `df /data` 原始输出（脱敏）、采样时段与场景。

### ⑥ 断开笔记本双机离线改待办互通与重连合并

- **步骤**：确认机 A、机 B 与笔记本三节点在线且待办同步完成；断开笔记本（关机/断网）超过心跳超时（默认 15s），观察两机切换为 P2P 直连；在两机各自离线编辑同一条待办（如机 A 改标题、机 B 改备注/标题），等待 P2P 合并；恢复笔记本上线并等待重连收拢；检查三端待办列表与逻辑版本号。
- **判据**：笔记本离线后 15s 内感知并建立 `.2`↔`.3` P2P；两机对同一待办的并行修改按 `laptop > node_a > node_b` 确定性规则保留胜方主版本，败方生成带 `[冲突副本] ` 前缀的新待办；笔记本重连后三端收拢一致、无待办静默丢失；对端伪造的 PIN/策略帧被拒绝并记录安全告警。
- **留证**：三端待办列表（脱敏）、P2P/重连日志、冲突副本标题与 `doc_rev` 记录、安全告警日志。

### 验收结果登记表（首轮历史模板，最新结果见 §7.1–§7.5）

| 项 | 机 A 结果 | 机 B 结果 | 证据位置 | 执行人/日期 |
|---|---|---|---|---|
| ① ADB 前置与 Device Owner | 待执行 | 待执行 | | |
| ② 断电重启自启锁屏/保底 PIN/逃生 | 待执行 | 待执行 | | |
| ③ 2A 人脸窗口与白名单 | 待执行 | 待执行 | | |
| ④ 原桌面/spacedesk/15s 复核 | 待执行 | 待执行 | | |
| ⑤ 内存峰值与 `/data` 余量 | 待执行 | 待执行 | | |
| ⑥ 双机离线 P2P 与重连合并 | 待执行 | 待执行 | | |

### 7.1 2026-12-20 无人值守实机执行记录（部分通过，整体未通过）

> **结论：未整体通过**。本节记录 Claude 于 2026-12-20 在两台通过有线以太网连接的 RK3288（`192.168.5.2:5555` 机 A、`192.168.5.3:5555` 机 B；`yx_rk3288` / Android 7.1.2 API 25 / `armeabi-v7a` / 2 GB RAM / 1920×1080，系统墙钟停在 2017-01-01，已装 `spacedesk` 且相机权限已授予）上实际执行的命令与结果。助手锁屏/解锁 UI 验收使用当前仓库 debug APK（以 `-PRK_SKIP_OPENCV=true` 构建；助手 UI 不触达 nativeInit，但 `MainActivity` 相机链路因 nativeInit 会失败）；随后已改用真实 OpenCV+ncnn 构建的 debug APK（61.4 MB，无内置 `assets/face_models`）完成 M4-9 相机链路验收，详见本节末与 §7.2。测试后已将两机 `assistant_mode_enabled` 恢复为 `false`、移除 `assistant_runtime.xml` 与 `/data/local/tmp/vf_assistant_escape`；Device Owner 与无障碍白名单保持已开通状态。

| 项 | 结果 | 实测证据与说明 |
|---|---|---|
| ① ADB `:5555` 前置核验 | **通过（两机）** | `python scripts/assistant_adb_ops.py verify --serial 192.168.5.2:5555` / `--serial 192.168.5.3:5555` 均 rc=0；`service.adb.tcp.port=5555`、`id` 为 `uid=0(root)`。 |
| ① Device Owner 与无障碍白名单 | **通过（两机；合并去重待修订后脚本真机复测）** | 2026-12-20 执行当时版本的 `provision`（两机 rc=0；当时组件常量与无障碍写入尚未修复，合并去重与完整组件名系 2026-12-22 提交 `01a527e` 引入，首轮未留存完整组件名与保留既有服务证据）；`dumpsys device_policy` 显示 `Device Owner: com.example.rk3288_opencv/.assistant.lock.AssistantDeviceAdminReceiver`（provisioningState: 3）；首轮文档记录原文称 `enabled_accessibility_services` 含 `AssistantLockAccessibilityService`、`accessibility_enabled=1`（与当时脚本旧组件常量不一致，且未留存原始 `settings get secure` 输出，待真机复核，不作为已证实证据）。2026-12-27（§7.5）以 `settings put secure enabled_accessibility_services com.example.rk3288_opencv/.assistant.lock.AssistantLockAccessibilityService` 重新启用并确认生效（未重跑 `provision`）；修订后 `provision` 的读取合并去重契约由自动化测试覆盖，合并写入不覆盖既有服务待后续以修订后脚本真机复测。 |
| ② 重启自启锁屏 + 墙钟回退/无锚点降级 | **通过（两机，`adb reboot` 非物理断电）** | 注入 `assistant_mode_enabled=true` 且无逃生标记后执行 `adb reboot`；两机 `sys.boot_completed=1` 后前台均为 `AssistantLockActivity`；UI 文本含「--:--」「时间待校准」「时间待校准，暂停翻日」，不含「2017」虚构日期。 |
| ② 最终保底离线 PIN 解锁 | **失败（两机）** | 生成一次性配对产物并仅内存持有 PIN，向 `assistant_runtime` 注入保底 PIN 信封；锁屏输入 PIN 并点击「保底 PIN 解锁」后前台仍停留在 `AssistantLockActivity`，`AssistantLockUI` 日志无 `emergency_pin_accepted` 审计行。根因：`activity_assistant_lock.xml` 中 `et_pin` 为 `inputType="numberPassword"`，只能输入数字，无法输入含字母与 `-` 的保底 PIN（真机 UI 缺陷）。 |
| ② 逃生标记存在时跳过锁屏 | **通过（两机）** | 写入 `/data/local/tmp/vf_assistant_escape` 后 `adb reboot`，两机启动后前台均为 `Launcher`，未进入锁屏；验证后已删除标记。 |
| ② 运行时 `EXIT_KIOSK` 逃生广播 | **失败（机 A 实测）** | 无逃生标记下拉起 `AssistantLockActivity` 后执行 `python scripts/assistant_adb_ops.py emergency-unlock --serial <serial>`（写标记并广播 `com.example.rk3288_opencv.assistant.action.EXIT_KIOSK`），前台仍为 `AssistantLockActivity`；App 当前未注册该广播接收器（仅 `AssistantBootReceiver` 启动时检查标记文件）。随后通过 `am force-stop` 恢复桌面。 |
| ③ 2A 触摸 10s 人脸解锁 + 白名单拒访客 | **未通过 / 阻塞** | 锁屏 UI 存在「点击开启 10S 人脸解锁」按钮，但 `FaceUnlockGate.onRecognitionEvent` 未接入 App 相机识别回调，且设备无授权白名单/已注册人脸模板与模型权重（应用 files 下仅有 `lbpcascade_frontalface.xml`）；真实人脸解锁与访客拒绝无法实测。 |
| ④ 解锁切原桌面 / 投屏 spacedesk / 一键锁屏 | **部分通过（机 B 全部；机 A 切后台通过）** | 机 B 以坐标点击实测：切后台/原桌面后前台为 `Launcher`；点击投屏后前台切至 spacedesk 窗口（`Auto-connecting to 192.168.5.1`）；点击一键锁屏后进入 `AssistantLockActivity`，`dumpsys activity` 显示 `mLockTaskModeState=LOCKED` 且 LockTask 任务为本 App。机 A（`Override density=186`，应用区 1920×1015）实测切后台/原桌面回到 `Launcher`；投屏与一键锁屏两次坐标点击未命中对应按钮（无通过证据）。 |
| ④ 无操作自动回锁 | **通过（两机，300s 观测点）** | 两机启动 `AssistantHomeActivity` 后不做交互，300.8s / 303.0s 检查前台均已变为 `AssistantLockActivity`。说明：当前 `CameraWakeCallback.onPresenceCheck()` 在 UI 中固定返回 `false`，未接入真实 15s 前相机复核，因此「机主在座则续期」未实测。 |
| ⑤ 内存峰值与机 B `/data` 余量 | **部分通过（助手 UI 进程）** | 助手界面运行期间两机 `/proc/<pid>/status`：机 A `VmRSS=124476 kB`、`VmHWM=125668 kB`；机 B `VmRSS=124000 kB`、`VmHWM=125048 kB`，均远低于 512 MB（未含 MainActivity 相机/推理负载）。`df /data`：机 A 可用 1,848,956 kB（62% used），机 B 可用 568,852–614,436 kB（88–89% used，余量偏紧但已记录实际值）。 |
| ⑥ 断开笔记本双机离线改待办 P2P 与重连合并 | **未通过 / 阻塞** | 当前 `AssistantHomeActivity` 仅持有 `NodeSyncCoordinator` 可选引用，未启动协调器、未加载 PSK/节点配置，也无设备端导入 UI；真实双机离线 P2P 互通与笔记本重连收拢无法执行。该闭环目前仅由 C++/Java 自动化测试（含 `test_assistant_e2e_sync.cpp`）覆盖。 |

### 7.2 2026-12-20 1205 计划 M4-9 真机复验记录（部分通过）

- **环境与 APK**：真实 OpenCV+ncnn debug APK（`lib/arm64-v8a/libnative-lib.so` 10,961,504 字节、`lib/armeabi-v7a/libnative-lib.so` 6,353,880 字节；`assets/face_models/` 为空；模型未导入时状态区报 `missing_model` 属于预期）；两机安装 `-r` 成功，`MainActivity` 冷启动无崩溃并成功推入 Camera2 首帧（`logcat` 记录 `[capture] 首帧推入 ok ... src=Camera2 camId=0`）。
- **隐藏预览与 `FLAG_SECURE`（两机）**：基线（隐藏预览关闭）窗口属性无 `FLAG_SECURE`，`screencap -p` 返回 152,627 / 143,775 字节正常 PNG；开启 `pref_hidden_preview_enabled` 与 `pref_hidden_preview_flag_secure` 后，两机 `MainActivity` 窗口 `flags` 均出现 `FLAG_SECURE`（`0x2000`），`screencap -p` 输出为 **0 字节**（截屏被拦截）。`uiautomator dump` 在相机运行态无法取得 idle 状态，故「两条预览路径不可见 / 状态栏文案」未取得真机 UI 层级证据（仍由 `HiddenPreviewPrivacyTest` 等自动化覆盖）。
- **后台运行 5 分钟（两机）**：开启 `pref_background_run_enabled` 并启动监控后按 HOME 退后台 305s：两机进程存活（PID 保持 28275 / 22870）、`CameraForegroundService` 持续 `isForeground=true`（通知 ID 2202）、`MainActivity` 日志记录 `[onStop] 后台运行开启，保持采集与推流，已剪枝预览帧循环`、无崩溃、日志无 `CAMERA_INPUT_FAILED`。因保持隐藏预览开启且截屏被 `FLAG_SECURE` 阻断，未单独验证「关闭隐藏预览后回前台预览画面恢复」；RTMP 接收端帧数持续增长未测（未配置 RTMP 接收端）。
- **强杀进程**：`am force-stop` 后两机 `pidof` 为空、无 `CameraForegroundService` 服务记录、无 `rk3288_camera_capture` 残留通知；测试结束已恢复两机原始 `RK3288_Prefs.xml`。
- **结论**：M4-9 自动化部分此前已通过；真机项中「隐藏预览 `FLAG_SECURE` 拦截截屏」「后台运行 5 分钟服务存活与回前台不崩溃」「强杀无残留通知」取得两机通过证据；「RTMP 帧数增长」「前台预览恢复画面」「隐藏态 UI 文本/路径不可见」未完成实测，M4-9 Step 4 仍保持未勾选，不以本记录替代完整真机验收。

### 7.3 2026-12-21 A 组锁屏 PIN/逃生修复状态（单机，真机复测阻塞）

- **环境**：当前为 Windows 单机环境，`adb devices` 无在线设备，未执行 [A 组修复实施计划](../plans/archive/2026-12-21-assistant-lock-unlock-escape-plan.md) 的 Task A-Fix-4 双机复测；§7.1 中「最终保底离线 PIN 解锁」与「运行时 `EXIT_KIOSK` 逃生广播」两行保留 2026-12-20 的失败实测记录，A 组**尚未以真机证据关闭**。
- **已完成代码修复**：`et_pin` 改为 `textPassword|textNoSuggestions`、`maxLength=64`、`maxLines=1`、`imeOptions=actionDone|flagNoExtractUi`（不锁大写、不触发全屏 ExtractUI），PIN 校验移入后台单线程执行并防连点/处理提交被拒后的擦除与按钮恢复；`AssistantLockActivity` 存活期间通过 `ContextCompat.registerReceiver(..., ContextCompat.RECEIVER_EXPORTED)` 动态注册 `AssistantExitKioskReceiver`，校验逃生标记与锁定态后经 `exitToLauncher()` 释放 Lock Task 并回系统 Launcher，`AndroidManifest.xml` 不暴露静态导出接收器。
- **本机自动化证据**：`./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest :app:lintDebug` 构建成功，Android 单测 475/475 通过（新增 `AssistantExitKioskReceiverTest` 6/6），Lint 无新增 `ExportedReceiver` 告警；`node --test tests/scripts/android-boundary-contract.test.js tests/scripts/security-policy-audit.test.js` 12/12 通过；`python -m unittest discover -s tests/scripts -p "test_assistant_ops_scripts.py"` 4/4 通过。
- **待真机复测**：需在两台 RK3288 上按实施计划 Task A-Fix-4 验证保底 PIN（含大写字母与 `-`）、常规 PIN（含数字与小写字母）、无标记广播门禁、运行时逃生回 Launcher 且无障碍不回拉、非锁定态加标记门禁与清理防变砖，再回填 §7.1 对应两行与单次 PBKDF2 耗时。

### 7.4 桌面助手 `Theme.VfAssistant` 双态新 UI 逐屏截图检查表（2026-12-27 已执行，结果见 §7.5）

> 状态：**2026-12-27 已在机 A（`192.168.5.2:5555`）与机 B（`192.168.5.3:5555`）执行**，下表已按真机证据回填；未测边界与截图文件名以 §7.5 为准。每屏为 1920×1080 横屏截图；明暗两种环境光下的对比度未在真机物理复核。

| 屏 | 状态 | 检查项 | 判据 | 截图/结果 |
|---|---|---|---|---|
| 锁定态 | 未校准（无时钟锚点） | 统一主提示唯一性 | 仅 `tv_wait_banner` 展示一条「时间待校准 · 黄历暂停翻日」；日期、时钟来源、黄历摘要与黄历详情隐藏或置空，不出现多处「时间待校准」 | 通过（A/B）：`lock_uncalibrated_A.png`、`lock_uncalibrated_B.png` |
| 锁定态 | 未校准（无时钟锚点） | 天气/节假日空态 | 统一空态文案卡片（「天气信息待同步」「节假日信息待同步」），无空白占位或异常 | 通过（A/B）：显示「天气信息待同步」「节假日信息待同步」 |
| 锁定态 | 未校准（无时钟锚点） | 解锁面板人脸入口 | `btn_face_unlock` 仅在模型、模板库与授权白名单齐全时启用（文案「点击开启 10s 人脸解锁」），缺失时禁用并显示「人脸解锁不可用（缺模型、模板或授权白名单）」；`btn_pin_regular`、`btn_pin_emergency` 可点击 | 通过（fail-closed，A/B）：按钮禁用并显示缺失提示，PIN 按钮可点击；2A 授权成功路径未测（§7.5 ③） |
| 锁定态 | 未校准（无时钟锚点） | PIN 输入契约 | `et_pin` 为密文单行（`textPassword\|textNoSuggestions`），不触发全屏 ExtractUI，可输入含大写字母与 `-` 的 PIN，最大 64 字符 | 通过（A/B）：密文单行可输入含大写字母与 `-` 的合成 PIN 并完成校验 |
| 锁定态 | 已校准 | 卡片布局与明暗对比 | 左栏时间/状态卡 + 天气/节假日卡、右栏今日黄历卡；时间为大字号，文字与背景在明亮/昏暗环境光下均可读，卡片间距与 32dp 外边距一致 | 部分通过（A/B）：`lock_calibrated_A.png`、`lock_calibrated_B.png` 布局与文字正常；明暗环境光对比度未实测 |
| 锁定态 | 已校准 | 黄历与刷新 | 黄历摘要/干支/宜忌/冲煞/值星/胎神正常显示；跨日后黄历翻日 | 部分通过（A/B）：摘要/干支/宜忌/冲煞/值星/胎神正常显示；跨日翻日未在真机等待验证（JVM 覆盖） |
| 解锁态 | 已校准 | 左栏卡片流去重 | 天气与节假日只在概览 brief 区出现一次，扩展卡片区不重复出现天气/节假日/黄历 | 通过（A/B 截图核验）：`home_calibrated_A.png`、`home_calibrated_B.png` |
| 解锁态 | 已校准 | 右栏待办操作 | 每行可见「编辑」与「删除」按钮及复选框；冲突副本显示独立徽标；底部新增行 `et_new_todo` + `btn_add_todo` 可用；空态文案正常 | 部分通过（A/B）：编辑/删除/复选框与新增行可用；冲突副本徽标未在真机强制复现（§7.5 ⑥） |
| 解锁态 | 已校准 | 1 秒 ticker 稳定性 | 无操作停留 60 秒：时间/日期每秒更新；待办列表不整表重建或闪烁；黄历摘要仅跨分钟时刷新 | 部分通过（B 观察）：ticker 正常刷新；未录屏 60 秒逐帧核验 |
| 解锁态 | 已校准 | 底栏主次分区 | 「一键锁屏」为主按钮醒目且高度不小于 64dp；「切后台/原桌面」「投屏 spacedesk」「视觉设置」「同步详情」为次按钮 | 通过（A/B 截图核验）：底栏主次分区可见，一键锁屏为主按钮 |
| 解锁态 | 已校准 | 同步状态可见徽标 | 底栏可见同步状态徽标；点击「同步详情」弹出对话框显示状态与最近同步间隔，不仅依赖 Toast | 通过（A/B）：徽标显示 `peer:node_b` / `peer:node_a` / `disconnected`，同步详情为对话框（§7.5 ⑥） |
| 解锁态 | 已校准 | 切后台回原桌面 | 点击「切后台/原桌面」经显式 `Intent.ACTION_MAIN + CATEGORY_HOME` 回到系统 Launcher；无 HOME handler 时可兜底切后台 | 通过（A/B）：`mCurrentFocus=Launcher`，令牌泄漏修复后无回拉 |
| 双态切换 | 已校准 | 解锁与回锁 | 常规/保底 PIN 解锁进入解锁态；一键锁屏或超时回锁后回到锁定态，无私人待办残留 | 通过（A/B）：PIN 解锁进入 Home；一键锁屏进入 LockActivity 且 `mLockTaskModeState=LOCKED`；后台/前台无操作约 285s 自动回锁，任务栈只剩 LockActivity（§7.5 ④） |
| 双态 | 明暗环境光 | 对比度回归 | 在明亮与昏暗环境光下逐屏检查正文、次要文字、禁用态文字与卡片表面均可读，无低对比文字 | 未实测：仅默认室内光照截图，未在两种环境光下物理复核 |

### 7.5 2026-12-27 Wave 4 双机真机验收记录（部分通过）

> **结论：部分通过，整体未全部通过**。2026-12-27 在两台 RK3288 上以真实 OpenCV+ncnn debug APK 执行 Wave 4 相关真机验收：锁屏/解锁、常规与保底 PIN（含大小写区分）、运行时与重启逃生、`Theme.VfAssistant` 双态界面、无障碍防拉回、`spacedesk` 前台暂停回锁、P2P 待办双向同步与冲突副本、4 分 45 秒/5 分钟自动回锁均取得实测证据；2A 真实人脸授权解锁、锁前 15 秒在座续期、明暗环境光对比度、跨日翻日、锁定态/解锁态各连续 ≥10 分钟独立内存采样与笔记本三节点重连仍未验证或未通过（逐项见下）。

- **设备与环境**：机 A `192.168.5.2:5555`、机 B `192.168.5.3:5555`（`yx_rk3288`，Android 7.1.2 / API 25，`armeabi-v7a`，2 GB RAM，1920×1080 横屏，系统墙钟停在 2017-01-01）；两机 `adb shell id` 为 root、`:5555` 可达，Device Owner 均指向 `com.example.rk3288_opencv/.assistant.lock.AssistantDeviceAdminReceiver`（provisioningState 3）。系统在重启后会清空 `enabled_accessibility_services`，已按 §7 通用前置重新启用无障碍服务；全程未关闭 ADB 调试、未修改网络配置、未执行 `adb root`/`remount`/`setprop`。验收结束已恢复两机 `assistant_mode_enabled=false`、删除注入的 `assistant_runtime`/节点导入临时文件与测试待办、清理逃生标记；`scripts/assistant_adb_ops.py verify --serial ...` 两机均 rc=0。
- **APK 与构建信息**：以 Android SDK 的 `NCNN_DIR` 执行 `./gradlew.bat --no-daemon :app:assembleDebug :app:checkApkFaceModels`；APK 66,791,889 字节，SHA-256 `03b3242a48cd4a13f58901e32d6a9d5831ec92209318d67989eef8f21aa306b8`；两 ABI `CMakeCache.txt` 均 `VF_ENABLE_NCNN=ON`（`lib/arm64-v8a/libnative-lib.so` 10,961,504 字节、`lib/armeabi-v7a/libnative-lib.so` 6,353,880 字节）；`checkApkFaceModels` 通过，APK 不含 `assets/face_models/`。脱敏截图与日志摘要留存于仓库外临时目录并在验收结束后删除，未记录任何 PIN/PSK/密钥明文。
- **真机验收中发现并修复的缺陷（已编入最终 APK）**：
  1. W4-3 接线后同步徽标/详情直接把 `SyncState` 对象传给 `getString`，界面显示 `NodeSyncCoordinator$SyncState@...`；新增 `SyncState.summary()`（`laptop` / `peer:<nodeId>` / `disconnected`）并补单测及源码守卫，真机显示 `同步：peer:node_b` / `同步：peer:node_a` / `disconnected`。
  2. 控制器拉起锁屏携带 `EXTRA_LOCK_SCREEN_TOKEN` 的 Intent 被无障碍拉回的无 extra Intent 并发覆盖时，新锁屏实例再次 `acquire` 新令牌，旧令牌永久悬空，导致解锁后 HOME/切后台仍被无障碍拉回锁屏且任务栈异常。修复为控制器 `acquirePendingLockScreenActive()` 预登记、锁屏页无 extra 时优先 `claimPendingLockScreenActive()` 并 `confirmLockScreenActive(extraToken)`；真机复现步骤修复后按 HOME 停在前台 6s 无回拉。
  3. 解锁态退后台或前台无操作达到回锁点时，Home 在 `onStart/onResume`/每秒 ticker 进入 LOCKED 立即同步 `finish()`，结束唯一任务并取消尚未启动的 `AssistantLockActivity`（真机日志 `Finishing task with all activities already finished` / `Duplicate finish request for AssistantHomeActivity ... f`，前台仍为 Launcher）。修复为 `concealAndFinishLocked()` 立即隐藏根内容（`View.GONE`）、延迟 1500ms 并在 Home 仍前台且 LOCKED 时最多重试 3 次后再 finish；修复后 A 前台无操作与 B 切后台均成功回锁且任务栈只剩 `AssistantLockActivity`。
  - 以上改动经独立审校代理初审 Needs Fix（ticker 仍同步 finish、固定延迟缺少锁屏页接管确认等 2 项 Important 与 6 项 Minor），修复 I-1/I-2/M-1/M-3/M-5/M-6 后复审 Approved（v2，0 Critical / 0 Important）；剩余 Non-blocking Minor（M-2 既有 API 30+ 限制下 pending 抑制 tick 补拉起、M-4 onCreate 早退路径、Activity 接管分支源码守卫模式等）记录在仓库外审校报告中，不冒充已闭环。
- **自动化证据（最终代码）**：`./gradlew.bat --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest :app:lintDebug` 通过：56 个测试类 571 个用例 0 失败 0 跳过，Lint 0 error / 201 warnings；`LC_ALL=C PYTHONUTF8=0 python -m unittest discover -s tests/scripts -p "test_assistant_ops_scripts.py"` 11/11 通过；`node --test tests/scripts/android-boundary-contract.test.js tests/scripts/security-policy-audit.test.js` 12/12 通过；`node scripts/docs-sync-audit.js`（含 xref）high=0 / medium=0。

| 项 | 结果 | 实测证据与说明 |
|---|---|---|
| ① ADB `:5555` 前置与 Device Owner | **通过（两机）** | `python scripts/assistant_adb_ops.py verify --serial 192.168.5.2:5555` 与 `python scripts/assistant_adb_ops.py verify --serial 192.168.5.3:5555` 均 rc=0（`service.adb.tcp.port=5555`，root）；`dumpsys device_policy` 显示 Device Owner 为本 App `AssistantDeviceAdminReceiver`（provisioningState 3）；无障碍服务按需重新启用后生效（本轮以 `settings put secure enabled_accessibility_services com.example.rk3288_opencv/.assistant.lock.AssistantLockAccessibilityService` 重新启用，未重跑 `provision`）。 |
| ② 重启自启锁屏 + 无锚点降级（`adb reboot` 非物理断电） | **通过（两机）** | 注入 `assistant_mode_enabled=true` 且无逃生标记后执行 `adb reboot`，开机完成广播后两机前台均为 `AssistantLockActivity`；无锚点 UI 显示 `--:--`、仅一条「时间待校准 · 黄历暂停翻日」，日期/时钟来源/黄历摘要与详情隐藏，天气/节假日为空态文案，`btn_face_unlock` 禁用并显示缺失提示。注入 `anchor_utc_ms` 后校准态显示 15:12/15:13、`2026-12-27 周日`、「时钟来源：笔记本已校准」、黄历摘要与干支/宜忌/冲煞/值星/胎神。局限：仅 `adb reboot`，未做物理断电/断纽扣电池；首次开机两机曾弹出 `com.android.settings` 的「请输入密码」悬浮窗，点「否」后锁屏正常，原因未定位，记录为异常观察。 |
| ② 常规/保底 PIN（合成测试 PIN） | **通过（两机）** | 常规 PIN 区分大小写：机 A 全小写错误等待 14s 仍锁屏，正确大小写约 7–11.3s 解锁；保底 PIN（含大写字母与 `-`）机 B 约 8.0–9.7s 解锁，`logcat` 有 `audit emergency_pin_accepted version=1`；PBKDF2 210k 单次校验在 RK3288 约 7–11s；`et_pin` 为密文单行、不触发全屏 ExtractUI。测试后临时配对目录与含 PIN 文件已删除。 |
| ② `EXIT_KIOSK` 逃生门禁 | **通过（两机）** | 机 A 无标记广播被拒绝（`audit exit_kiosk_ignored marker=false lock_screen_active=true`）；写标记后广播被接受（`audit exit_to_launcher ... mode=released outcome_reason=ok`）→ Launcher 且修复令牌泄漏后等待 ≥4s 无回拉；机 B 写标记重启后 `BootReceiver` 跳过锁屏直接 Launcher；两机标记测试后删除，未变砖。 |
| ③ 2A 人脸解锁与白名单 | **阻塞 / fail-closed 通过（两机）** | 两机无模型权重、无已注册人脸模板、无锁屏授权白名单（APK 无 `assets/face_models/`），`btn_face_unlock` 保持禁用并显示「人脸解锁不可用（缺模型、模板或授权白名单）」，`CameraForegroundService` 未启动；授权机主成功解锁、非白名单拒绝、5 次失败退避与窗口外停采未在真机实测（仅 JVM 单测覆盖）。 |
| ④ 切后台/原桌面、spacedesk、15s 复核、一键锁屏与自动回锁 | **部分通过（两机）** | 切后台/原桌面后 `mCurrentFocus=Launcher` 且无回拉；机 B 一键锁屏进入 LockActivity 且 `mLockTaskModeState=LOCKED`；机 A 启动 spacedesk 后前台为 `Auto-connecting to 192.168.5.1`，持续 626s（10 分 26 秒）保持前台未回锁、`mLockTaskModeState=NONE`、无 `CameraForegroundService`，验证白名单暂停计时。最终 APK 自动回锁：机 A 前台无操作观测 293.3s、机 B 切后台观测 292.4s（含轮询延迟；前一轮修复后实测 285.5s）均进入 `AssistantLockActivity`，`mLockTaskModeState=LOCKED`，任务栈只剩 `AssistantLockActivity`，无 Home 残留。局限：15s 在座复核因无模型/白名单 fail-closed 在 4 分 45 秒直接回锁，未验证「在座续期」及在座/不在座相机复核链路；未测试笔记本远程上锁指令。 |
| ⑤ 内存峰值与 `/data` 余量 | **部分通过** | 运行期间采样：机 A `VmRSS=129,696 kB`、`VmHWM=176,608 kB`（`dumpsys meminfo` 在 root shell 下 PSS 显示 0，改记 RSS/HWM），`/data` 可用 1,800,040 kB（63% used）；机 B 锁屏态 `TOTAL PSS=43,370 kB`、`VmRSS=141,976 kB`、`VmHWM=182,052 kB`，后台态 `PSS=42,993 kB`，`/data` 可用 565,488 kB（89% used，余量偏紧已记录）。均低于 512 MB，无异常杀进程/重启循环；局限：未按锁定态与解锁态各连续 ≥10 分钟单独取样（采样覆盖锁屏/Home/后台/spacedesk 运行窗口）。 |
| ⑥ 双机离线 P2P、编辑回传与冲突副本 | **通过（P2P/冲突副本），笔记本重连未测** | 两机配置节点 A/B 与 P2P 端口 19001 后 A→B TCP 连接建立；机 A 新增待办 `todo-from-a` 后约 2s 出现在机 B；机 B 编辑标题同步回机 A；并发编辑同一待办实测生成冲突副本：`to do－edited－-A1-A2` 为主版本（node_a 胜），`[冲突副本] to do－edited－-A1－B2` 为败方副本，两机列表一致（截图 `p2p_conflict_A.png`、`p2p_conflict_B.png`）；同步徽标显示 `peer:node_b` / `peer:node_a`，断开后 `disconnected`；同步详情对话框显示「同步状态：peer:node_b（最近同步间隔 ... ms）」。局限：未接入笔记本节点，故 laptop 离线后三节点重连收拢、对端伪造 PIN/策略帧真机拒绝与安全告警仅由 JVM/脚本测试覆盖。 |

### 7.6 2026-12-28 剩余实机验收记录（部分通过；2A 与硬件项 BLOCKED）

> **结论：部分通过，整体仍未全部通过**。2026-12-28 在两台 RK3288（机 A `192.168.5.2:5555`、机 B `192.168.5.3:5555`）上执行了 §7.5 余下、且在当前两台 Android 设备上可真实执行的实机项：1 秒 ticker 60 秒稳定性、跨日黄历翻日、锁定态/解锁态各连续 10 分钟内存采样、双机冲突副本徽标与列表一致。2A 真实人脸授权解锁与锁前 15 秒在座续期因缺已注册人脸模板/授权白名单（且无真实受试者、禁止伪造模板）仍为 **BLOCKED**；明暗环境光对比度、物理断电、M4-7（Linux/ARM 目标板 + V4L2 + systemd）与笔记本三节点重连仍为 **BLOCKED**。全程未关闭 ADB、未修改网络/系统时间、未执行 `adb root`/`remount`/`setprop`、未破坏 Device Owner 与无障碍配置；验收后已清理注入的 `assistant_runtime.xml`、测试待办 `assistant_store.txt`、上一轮遗留 `/data/local/tmp/w4_4_import.json` 与 `/sdcard/w4_ui.xml`，恢复机 B 原拼音输入法；两机 `python scripts/assistant_adb_ops.py verify --serial ...` 均 rc=0，`:5555` 仍在线。

- **设备与环境**：沿用与 §7.5 相同的最终 debug APK（设备 `base.apk` 66,791,889 字节，MD5 `c51350893c32c55c6e1b6ab9993d8c38` 与本地 `app/build/outputs/apk/debug/app-debug.apk` 一致，SHA-256 `03b3242a48cd4a13f58901e32d6a9d5831ec92209318d67989eef8f21aa306b8`；Android 生产源码最后改动为提交 `9426bf9`），本轮未重编 APK；两机 `yx_rk3288` / Android 7.1.2 API 25 / `armeabi-v7a` / 2 GB / 1920×1080 横屏，`adb shell id` 为 root，`service.adb.tcp.port=5555`，系统墙钟仍停在 `2017-01-01`（应用显示时间来自注入的 `anchor_utc_ms` 锚点）。Device Owner 两机均为 `com.example.rk3288_opencv/.assistant.lock.AssistantDeviceAdminReceiver`（provisioningState 3）；无障碍服务列表为空、`accessibility_enabled=0`（本轮未依赖也未修改，锁定态以 Device Owner LockTask 验证）。
- **测试期注入与输入**：每项测试前 `am force-stop`，经 `adb shell run-as com.example.rk3288_opencv sh -c 'cat > shared_prefs/assistant_runtime.xml'` 写入应用 UID/SELinux 域正确的测试期预置文件（`chmod 660`），字段仅含进程内随机生成的合成常规 PIN 的 PBKDF2-HMAC-SHA256（210,000 轮）信封、测试锚点，以及冲突副本测试用节点 ID/端口/测试期 PSK 与保底 PIN 信封；明文 PIN/PSK 不落盘、不入日志，合成 PIN 由 `input text` 输入并经 PBKDF2 校验（设备耗时约 7–10 秒）。点击前均先 `uiautomator dump` 读取真实 bounds。机 B 默认输入法为拼音（`input text` 会被 IME 转为中文），测试期临时切换 `com.android.inputmethod.latin/.LatinIME`，收尾恢复 `com.google.android.inputmethod.pinyin/.PinyinIME`。
- **构建与自动化**：本轮未运行构建/单测，不改变 §7.5 的自动化验证结论；证据为真机 UI dump、状态与内存采样原始值（脱敏摘要见下），临时截图/日志已随临时目录删除。

| 项 | 结果 | 实测证据与说明 |
|---|---|---|
| 1 秒 ticker 60 秒稳定性 | **通过（机 B 干净轮；机 A 补充）** | 机 B：锚点 `2026-12-28 14:22:52 +08:00`，解锁 7.9 s 进入 `AssistantHomeActivity`，停留 66 s 每 5 s 采样 UI dump 与截图哈希：前景全程 Home、`mInputShown=false`；`tv_home_time` 在 t≈50 s 由 `14:23` 变为 `14:24`（分钟翻转 1 次），`tv_home_date` 保持 `2026-12-28 周一`，黄历摘要文本不变（跨分钟重算结果相同），待办行（编辑/删除按钮）全程存在；同分钟内截图哈希仅出现与输入焦点光标闪烁对应的两种值，未见整表重建/闪烁，无崩溃。机 A 首轮锚点 `14:00:52`：解锁 7.2 s，t≈50 s 时间由 `14:01` 变 `14:02`，前景全程 Home，待办 `ticker-todo` 持久显示；该轮因新增待办后 IME 未收起、布局被压缩，仅作补充。局限：时钟文本仅 `HH:mm`，无法从 UI 逐秒读数；未录屏逐帧核验。 |
| 跨日黄历翻日（不改系统时间） | **通过（两机）** | 将锚点设为本地 `2026-12-28 23:59:50 +08:00`，仅启动 `AssistantLockActivity`（校准态），约 20 s 后再次 dump：两机均由 `23:59` / `2026-12-28 周一` / `农历丙午年十一月二十 丁丑日` 变为 `00:00` / `2026-12-29 周二` / `农历丙午年十一月廿一 丁丑日`（宜忌/冲煞/值星/胎神文本不变）；前后 `adb shell date` 均为 `Sun Jan 1 23:xx CST 2017`，未修改系统墙钟。说明：公历/农历日期翻转作为判据；两样本干支日柱同为「丁丑」，本轮未据此判定干支边界。 |
| 双机冲突副本徽标与列表一致 | **通过（两机；观察同名冲突副本重复）** | 测试期以 `run-as` 写入节点配置：机 A 为 `node_a`（`peerPort=19001`，监听 19001）、机 B 为 `node_b`（`peerPort=19999` 无效端口，监听 19001），仅建立 A→B 的 P2P 连接（同步徽标两机分别显示 `peer:node_b` / `peer:node_a`）。机 A 新增 `cf-base` 后出现在机 B（相同待办、`doc_rev=1`）；随后两机切为隔离配置（`peerPort=19999`，两机同步徽标均为 `disconnected`）并重启进入 Home：机 A 将同一待办改为 `cf-baseA`（writer `node_a`）、机 B 改为 `cf-baseB`（writer `node_b`），两机各自 UI 仅显示自己的版本；再恢复机 A 连接机 B 服务器重连合并。合并后两机 UI dump 列表一致：主版本为 `cf-baseA`（`node_a` 胜，`doc_rev=3`，writer `node_a`），败方条目标题 `[冲突副本] cf-baseB`（`conflict=1`、writer `node_b`、`doc_rev=1`）并显示独立「冲突副本」徽标（两机各 2 行冲突副本、节点文本 `冲突副本` 与红色徽标截图一致）。与 §7.5 单条冲突副本的差异：本轮重连期间锁屏页与首页各启动一次同步协调器，产生两次握手，两机均生成 2 条同标题冲突副本（`todoId` 前 8 位 `450b76e7`、`62fa6882` 两机集合一致，仅排列顺序不同）；记为观察项，未修改实现。局限：未接入笔记本节点（`laptop` 路径未测）。 |
| 锁定态 / 解锁态各连续 ≥10 分钟内存采样 | **通过（均 ≤ 512 MB）** | 每 30 s 采样，每轮 610 s（21 个点，t=0…600 s），两轮并行。第 1 轮机 A 解锁态（pid 28096 不变）：`VmRSS` 151,516–153,920 kB、`VmHWM` 174,964 kB、`Pss`（`/proc/<pid>/smaps` 汇总）42,313–44,668 kB，`/data` 可用约 1,799,936 kB（63% used）；机 B 锁定态（pid 3614 不变）：`VmRSS` 135,216–136,568 kB、`VmHWM` 136,816–136,944 kB、`Pss` 38,311–39,411 kB，`/data` 可用约 554,368 kB（89% used）。第 2 轮机 A 锁定态（pid 12690 不变）：`VmRSS` 134,216–135,896 kB、`VmHWM` 135,884–136,044 kB、`Pss` 38,642–40,408 kB，`/data` 1,799,936 kB（63%）；机 B 解锁态（pid 2878 不变）：`VmRSS` 151,336–154,124 kB、`VmHWM` 174,460 kB、`Pss` 40,929–43,418 kB，`/data` 可用 554,360–554,368 kB（89%）。四组状态峰值均远低于 512 MB；锁定态 `mLockTaskModeState=LOCKED`、解锁态 `NONE` 且前台为对应 Activity，无异常杀进程/重启循环。解锁态采样期间每约 60 秒轻触非点击控件 `tv_home_time` 以重置 285 s 自动回锁计时（否则 10 分钟窗口会被自动回锁打断）。机 B `/data` 余量偏紧（89% used）如实记录。 |
| ③ 2A 人脸解锁/非白名单拒绝/5 次退避/锁前 15 s 复核 | **BLOCKED（未测）** | 两机 `files/face_templates/` 为空（无已注册模板）、无 `files/face_models/`（APK 无 `assets/face_models/`）、无 `assistant_store.txt`（无 `POLICY` 白名单）；清理后复测两机锁屏 `btn_face_unlock` 仍禁用并显示「人脸解锁不可用（缺模型、模板或授权白名单）」，`CameraForegroundService` 未启动。仓库本地存在与 `models/android/rk3288_light/manifest.json` 哈希一致的模型权重（`models/scrfd_face_detect_ncnn/scrfd_500m_kps-opt2.{param,bin}`、`models/int8/arcface_int8.{param,bin}`），但未导入设备；即使导入，合法模板仍需真实机主经 `MainActivity` 注册 8 样本（正 4/左 2/右 2），本轮无真实受试者且不得伪造模板/注册表条目。故授权机主成功解锁、非白名单已注册人员拒绝、单窗口 1 次失败计数、5 次失败 15s→30s→60s→300s 退避、窗口外停采及锁前 15s 在座续期/超时回锁均未在真机实测（仍仅由 JVM 单测覆盖）。剩余前置：① 合法注册至少一名真实机主人脸模板；② 配置非空 `POLICY` 白名单；③ 导入与 manifest 一致模型；随后按 §7 ③/④ 执行。 |
| 明暗环境光对比度 | **BLOCKED（未测）** | 远程自动化会话无法物理改变环境光；按要求不以软件屏幕亮度或截图滤镜冒充「环境光」，未在明亮/昏暗两种真实环境光下复核 §7.4 对比度项。 |
| 物理断电/断纽扣电池 | **BLOCKED（未执行）** | 远程只能 `adb reboot`，不能冒充物理断电；本轮未执行断电重启场景（§7.5 的 `adb reboot` 结果保留原样）。 |
| M4-7 真实 Linux/ARM 目标板 + USB V4L2 摄像头 + systemd 实机验收 | **BLOCKED** | 当前两台在线设备为 Android RK3288（`ro.build.version.sdk=25`、`armeabi-v7a`），并非该卡硬前置要求的 Linux/ARM 目标板；WSL 为 `x86_64`（systemd 可用，但 `ls /dev/video*` 与 `/sys/class/video4linux` 均不存在，无 V4L2 采集设备）。不以 Android 实机结果替代，M4-7 保持未勾选/未验收声明。 |
| 笔记本三节点重连收拢 | **BLOCKED** | 笔记本侧无 `%APPDATA%/rk_wcfr` 配置目录，未找到 `laptop_assistant_pairing.json` 等配对文件，无桌面助手/本地服务进程及对应助手监听端口；缺笔记本节点配对配置与在线服务，无法执行 laptop 离线后的三节点重连收拢（双机 P2P 冲突副本已见上行）。 |

> **未重新执行项**：指南 §1–§6 的 A1–A7、B1–B4、C1–C2、D1 需受控人脸/相机场景与专用采集流程，本轮未重新执行，不继承或改写历史结论，也不据本轮结果宣称通过。
