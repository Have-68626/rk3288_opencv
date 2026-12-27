<!-- DOCSYNC_DOC
type=reference
status=living
as_of=2026-12-27
-->

# 终端能力矩阵（Android / Windows / Linux / Web / CLI）


**状态**: 现状快照（以仓库当前代码与构建脚本为准）。本文回答“每个终端**有什么构建产物、能做什么、边界在哪**”，不表示任何终端已完成真机验收；验收口径见 `docs/guides/rk3288-device-acceptance.md`。

**范围**: Android App、Windows 本地服务、Linux 本地服务、Web SPA，以及 5 个命令行工具（`vf_cli`、`opencv_verify_cli`、`inference_bench_cli`、`win_face_eval_cli`、`win_face_bench_cli`）。

## 1. 总览

| # | 终端 / 入口 | 构建产物 | 构建命令 | 平台 | 状态 |
|---|---|---|---|---|---|
| 1 | Android App | `app/build/outputs/apk/debug/app-debug.apk` | `gradlew.bat --no-daemon :app:assembleDebug` | Android（`armeabi-v7a` + `arm64-v8a`） | 主交付（现场端） |
| 2 | Windows 本地服务 | `build_win\Release\win_local_service.exe` | `cmake -S . -B build_win -G "Visual Studio 17 2022" -A x64 -DOPENCV_ROOT=... -DOPENCV_CONTRIB_ROOT=...` → `cmake --build build_win --config Release --target win_local_service` | Windows x64 | 主交付（主控端） |
| 3 | Linux 本地服务 | `cache/builds/linux-gcc13/bin/linux_local_service` | `cmake --preset linux` → `cmake --build --preset linux --target linux_local_service` | Linux x86_64（ARM 只做交叉编译，且不含该目标） | 初版：可构建、可启动、健康接口可用；真机/ARM/systemd 未验收 |
| 4 | Web SPA | `src/service/app/webroot/`（Vite 产物，入库） | `pnpm -C web install && pnpm -C web build` | 浏览器（Chrome/Edge/Firefox） | 主交付（UI） |
| 5 | `vf_cli` | `vf_cli`（主机/Android） | 交叉/主机 OpenCV 构建后构建该 target | 跨平台（含 Android） | 算法与基线调试工具 |
| 6 | `opencv_verify_cli` | `opencv_verify_cli` | 同上 | 跨平台 | 静态图检测校验工具 |
| 7 | `inference_bench_cli` | `inference_bench_cli` | 同上 | 跨平台 | 推理后端基准工具 |
| 8 | `win_face_eval_cli` | `win_face_eval_cli.exe` | Windows 全量构建后 `--target win_face_eval_cli` | Windows only | 识别精度评估工具 |
| 9 | `win_face_bench_cli` | `win_face_bench_cli.exe` | Windows 全量构建后 `--target win_face_bench_cli` | Windows only | 识别吞吐基准工具 |

构建门禁说明：

- 目标 5–7 仅在 `NOT RK_SKIP_OPENCV` 时创建（`CMakeLists.txt`）；`vf_cli` 需要 OpenCV，`--yolo-ncnn-*` / ncnn 后端需 `RK_HAVE_NCNN`，libyuv 需 `RK_HAVE_LIBYUV`。
- 目标 2、8、9 位于 `cmake/windows.cmake`，仅当 `WIN32 AND NOT RK_SKIP_OPENCV AND RK_BUILD_WINDOWS_CAMERA_FACE_RECOGNITION`（默认 **ON**）时纳入构建。
- 目标 3 位于 `cmake/linux.cmake`，由 `CMakeLists.txt` 以 `UNIX AND NOT ANDROID AND NOT APPLE AND NOT RK_SKIP_OPENCV` 且 `RK_BUILD_LINUX_SERVICE` 为真时纳入：原生构建需要宿主 OpenSSL 与 libcurl；ARM 交叉构建默认仍不包含，仅在显式 `-DRK_ENABLE_LINUX_SERVICE_CROSS=ON` 且工具链 sysroot 能 `find_package(OpenSSL/CURL)` 时启用（M4-2a）。
- `core_unit_tests` 可用 `-DRK_SKIP_OPENCV=ON` 在无 OpenCV 环境构建，用于 CI；模型缺失的 INT8 结构测试走 `fileExists()` 跳过。

## 2. 交付终端

### 2.1 Android App（现场端）

- **产物 / 构建**：`app/build/outputs/apk/debug/app-debug.apk`；`gradlew.bat --no-daemon :app:assembleDebug :app:testDebugUnitTest :app:lintDebug`。默认只打 `armeabi-v7a` + `arm64-v8a`，`x86_64` 需 `-PRK_ENABLE_X86_64=true`；`splits.abi.enable=false`、`universalApk=false`。
- **入口**：`src/cpp/native-lib.cpp` 与拆分后的 `src/cpp/jni/{engine,camera,config,preview,registry,native_face_bridge}.cpp`（`System.loadLibrary("native-lib")`，`JNINativeMethod` 注册）；Java 入口 `src/java/com/example/rk3288_opencv/MainActivity.java`，后台采集前台服务 `CameraForegroundService.java`，状态悬浮窗服务 `StatusService.java`，相机 CameraX 1.3.4。
- **能力**：相机预览、人脸检测/识别、八样本注册会话与加密模板仓库、外部/模拟输入（`nativeConfigureExternalInput`）、运行时加速能力文本（`buildRuntimeCapabilityText`）、可选 RTMP 推流（仅当 `app/libs/ffmpeg-kit.aar` 存在）。
- **后台与隐藏预览（M4-5，2026-12-09）**：开启「后台持续运行」后以 `camera|dataSync` 前台服务保活，Activity 退后台/熄屏不停止采集、Engine 与 RTMP；「隐藏预览」隐藏 SurfaceView/ImageView 两条预览路径、清空并遮蔽识别文字（仅保留「后台隐身运行中」），可选 `FLAG_SECURE`；RTMP 推流活跃时仍持续消费带框叠加帧。
- **限制**：目标机 RK3288 为 32 位 `armeabi-v7a`、Cortex-A17、2GB RAM、Android 7.1.2，**无 NPU/NNAPI**；内存峰值预算 ≤512MB；Gradle 显式传 `-DRK_ENABLE_LIBYUV=OFF`，故不启用 libyuv；**APK 默认不内置模型**（`checkApkFaceModels` 会在 APK 中出现 `assets/face_models/` 时让构建失败）；`ncnn_precision_test` 不在 Android 构建；Java source/target 11。**M4-9 真机复验（2026-12-20，部分通过）**：真实 OpenCV+ncnn APK 在两机验证隐藏预览设置 `FLAG_SECURE` 且 `screencap -p` 返回 0 字节、后台运行 305s 后 `CameraForegroundService` 保持前台存活且无崩溃/无 `CAMERA_INPUT_FAILED`、回前台存活、强杀后无残留通知/服务；RTMP 帧数增长、关闭隐藏预览后的前台预览恢复与隐藏态 UI 层级取证尚未完成，记录见 `docs/guides/rk3288-device-acceptance.md` §7.2。服务端 `--headless` 已于 M4-10 实现（见 §2.2 / §2.5）。
- **"CPU-only" 的口径（2026-09-18 实测）**：**无 NPU/NNAPI，CPU-only 仅指推理路径**。设备另有两类可用通路（结论，不重述实测细节，见 `docs/RK3288_CONSTRAINTS.md` §0.4 与 `docs/research/rk3288-device-capability-survey-2026-09-17.md`）：
  - **VPU 硬解码**：设备节点 `/dev/vpu-service`、`/dev/hevc-service` 均存在且权限 `crw-rw-rw-`（**免 root**，设备节点路径）；实测 1080p 约 31fps / 720p 约 55fps，解码时 `media.codec` 仅约 1% CPU。
  - **Mali GPU**：驱动自报名 `Mali-T760`（芯片实际型号 `Mali-T764 MP4`），报告 `OpenGL ES 3.2`；**OpenCL 是否存在未验证**，不得作强依赖。
- **模型策略**：模型由使用者自行获取并经 ZIP 导入，详见 `docs/designs/model-acquisition-import.md`。
- **桌面助手隔离模块（Phase 1，默认关闭）**：总开关 `assistant_mode_enabled` 默认 `false`，关闭时既有主流程零变化；开启后提供隔离的 `assistant` 子包（零 `src/cpp` 改动）：`AssistantModuleConfig`、无墙钟 `MonotonicClockAnchor`、待办逻辑版本与 `[冲突副本]` 合并（`AssistantLocalStore`/`AssistantTodoMergeEngine`）、JCE AES-256-GCM 加密 WS 同步与 P2P 故障转移（`AssistantWsClient`/`AssistantEmbeddedWsServer`/`NodeSyncCoordinator`）、MIT `tyme4j` 传统电子黄历（`TraditionalAlmanacProvider`）与 4 类基础卡片视图模型（`FeedCardViewModel`）、双级离线 PBKDF2 慢哈希 PIN/2A 人脸门禁/D11 设备锁状态机（`OfflinePinVerifier`/`FaceUnlockGate`/`DeviceLockStateMachine`/`AuthCapabilitySelfCheck`）、Device Owner LockTask + 无障碍防逃逸 + 3A 开机自启锁屏（`KioskLockController`/`AssistantDeviceAdminReceiver`/`AssistantLockAccessibilityService`/`AssistantBootReceiver`）以及 1920×1080 横屏锁定/解锁双态界面（`AssistantLockActivity`/`AssistantHomeActivity`/`AssistantUiPresenter`）。**实机验收边界（2026-12-20，部分通过/整体未通过）**：已在机 A/机 B 实测通过 ADB `:5555` 前置核验、Device Owner + 无障碍开通、`adb reboot` 后自动锁屏与「时间待校准」降级、逃生标记跳过锁屏、无操作约 300s 自动回锁、机 B 切原桌面/投屏 spacedesk/一键锁屏进入 LockTask LOCKED，以及助手 UI 进程内存峰值约 125 MB；**未通过项**：保底 PIN 因锁屏输入框 `numberPassword` 无法输入字母/连字符（两机失败）、运行时 `EXIT_KIOSK` 广播未接入、2A 人脸解锁未接入识别回调且无白名单/模型模板、真实 15s 前相机复核未接入、双机离线 P2P 未在 App 内启动、机 B `/data` 余量约 88–89% 已用需关注；完整记录见 `docs/guides/rk3288-device-acceptance.md` §7.1。

### 2.2 Windows 本地服务（主控端）

- **产物 / 构建**：`build_win\Release\win_local_service.exe`（target `win_local_service`，入口 `src/service/app/win_local_service_main.cpp`）；由 `RK_BUILD_WINDOWS_LOCAL_WEB_SERVICE`（默认 ON）门控。
- **能力**：自有 Winsock 的 `HttpFacesServer` 提供 `/api/v1/*` REST 与 `src/service/app/webroot/` 静态托管、MJPEG/SSE 预览、相机采集与人脸识别管线（`FramePipeline`）、结果推送（`HttpFacesPoster`）、JSON 配置热重载与回滚（`WinJsonConfigStore`，按变更分类 Camera/Model/Preview/FullRestart）。M4-10 起支持 `--headless` 预览禁用闭环：跳过预览叠加绘制与 JPEG 编码缓存，`/api/v1/preview.jpg` 与 `/api/v1/preview.mjpeg`（在流式头之前）返回 `503 headless_no_preview`，`/api/v1/faces` 与 SSE 识别结果流不受影响。
- **配置**：`%APPDATA%\rk_wcfr\config.json` 为唯一事实来源（Schema：`docs/windows-web-spa/config.schema.json`）；旧 INI 仅用于迁移；敏感字段 `poster.postUrl` 以 AES-256-GCM + DPAPI 落盘；`FaceDatabase` 已按 `docs/security/face-db-encryption.md` 做 DPAPI 密钥 + AES-256-GCM 版本化迁移。
- **限制**：默认仅监听 `127.0.0.1`（不暴露局域网/公网）；M4-2b 起 `--host` 可显式绑定非回环地址，但**必须**同时配置 `VF_SERVICE_HTTP_AUTH_TOKEN`，否则拒绝启动。需要 OpenCV **源码树** 与 contrib；MSVC x64 / VS2022；OpenCL、ncnn、MPP、Qualcomm SNPE 均为可选，缺失时回退 CPU 并在加速契约中给出 reason。
- **变体**：`win_unit_tests`（+ `win_face_database_perf`）、`win_face_eval_cli`、`win_face_bench_cli`。
- **桌面助手服务端（Phase 1）**：`/ws/assistant` 无墙钟双向 PSK-HMAC 握手 + HKDF/AES-256-GCM 帧加密 WS 枢纽（`AssistantWsHub`，单帧 1 MiB、严格单调序号反重放）；`AssistantStore` 持久化待办冲突副本、通用卡片信封、双级 PIN 信封（拒绝降级、PBKDF2 ≥210,000 轮）与锁屏策略；天气 Open-Meteo 适配器与年度节假日表加载器（`WeatherFetcher`/`HolidayTableLoader`）；REST `/api/v1/assistant/*`：Admin 管理 Token/策略/PIN/节点快照，L0 只读帧与视觉事件/公开信息流/待办，L1 推通用卡片与单向远程上锁，L2（远程解锁、PIN/模板/PSK 导出与逃生机制）协议层零暴露；`/ws/assistant` 不使用全局 Admin Token。同进程 C++ 集成测试（真实 `HttpFacesServer`/`AssistantWsHub` 与模拟节点客户端，不覆盖 Android/Web 真实客户端）见 `tests/win/test_assistant_e2e_sync.cpp`。

### 2.3 Web SPA

- **产物 / 构建**：`source → ../src/service/app/webroot`（Vite `emptyOutDir: true`、`base: './'`），构建产物入库供 Windows 服务托管；`pnpm -C web install && pnpm -C web build`（`tsc -b && vite build`）。
- **开发**：`pnpm -C web dev`（Vite），`/api` 代理到 `http://127.0.0.1:8080`，可用 `VITE_DEV_PROXY_TARGET` 覆盖。
- **页面**：`HomePage`、`SplashPage`、`PreviewPage`、`FacesPage`、懒加载人员库页 `PersonsPage`（`#/persons`，人员库列表、删除二次确认、重命名 409 冲突提示）、`SettingsPage`（含 `LocalSettingsTab`/`ServerSettingsTab`）与懒加载「桌面助手」管理页 `AssistantPage`（`#/assistant`）；栈为 React 18 + TypeScript 5.9 + Ant Design 5 + react-router。
- **能力**：MJPEG 预览、相机/分辨率/FPS、翻转 X/Y、注册 `personId`、清空库、模型状态/重载、设置读写（写 `%APPDATA%\rk_wcfr\config.json` 并热生效）、打开隐私设置、主题/语言/启动页本地偏好；`#/persons` 人员库管理（列表、删除二次确认、重命名冲突 409 保留弹窗）；`#/assistant` 懒加载管理页管理三节点在线状态、待办、锁屏公开策略与授权白名单、常规 PIN 轮换（不回显明文）、L0/L1 Token 签发与吊销（独立懒加载分 chunk，首屏 eager JS 预算 ≤700 KB）。
- **限制**：主题/语言/API 超时/缓存策略仅存浏览器本地，不写后端；不接触硬件与密钥；E2E 需要运行中的后端。

### 2.4 目标设备外设能力（Android 现场端，2026-09-18 实测）

以下只写"是否可用"的结论；外设表、命令与阴性对照不在此重述，统一引用 `docs/RK3288_CONSTRAINTS.md` §0.4 与 `docs/research/rk3288-device-capability-survey-2026-09-17.md`。

- **指纹 / 外设模块**：`WINUIM WMR06`，走设备节点 `/dev/sg0`（SCSI-over-USB）；`/dev/sg0` 权限为 `crw------- root root`，**应用须经 root 通道**。接入设计（**未落地**）见 `docs/designs/rk3288-fingerprint-integration-design.md`。**身份为指纹仪**（端到端采到带脊线的指纹图像；厂商 SDK 为 Futronic 系）；**是否兼具读卡功能未验证**。⚠️ **读卡区与指纹是两处独立的物理位置**（读卡在底部最左、指纹在底部最右），**不是同一设备**。
- **读卡器**：硬件存在（能独立读卡并蜂鸣），但对 Android 主机**零流量**——机 B（`device_id_hash` = `f09acaca146d`）内核计数 `iorequest_cnt=0x1`（自开机只收到枚举时的 1 条 INQUIRY）；**无任何进程持有** `/dev/sg0`；两台厂商 APK 与 rc/init 中**零读卡关键字**。→ **当前不可用**。
- **NFC**：**无 Android NFC 协议栈**（无 feature / 服务 / HAL）→ **不能用 `NfcAdapter`**。
- **蓝牙**：**硬件与协议栈存在、当前未启用**（用户通常关闭）——板级声明见 `rfkill` 的 DT
  `bluetooth-platdata` 与 `ro.rk.bt_enable=true`；芯片确切型号未定论。**不得写成"无蓝牙/无可用控制器"**。
  见 `docs/RK3288_CONSTRAINTS.md` §0.4。

### 2.5 Linux 本地服务（初版，2026-11-05 落地）

- **产物 / 构建**：`cache/builds/linux-gcc13/bin/linux_local_service`；`cmake --preset linux` → `cmake --build --preset linux --target linux_local_service`；由 `cmake/linux.cmake` 装配，原生构建条件为 `UNIX AND NOT ANDROID AND NOT APPLE AND NOT RK_SKIP_OPENCV`；交叉构建需显式 `-DRK_ENABLE_LINUX_SERVICE_CROSS=ON` 且 sysroot 探测到 OpenSSL/libcurl（M4-2a，默认关闭）。
- **能力**：复用 Windows 服务的同一份 `HttpFacesServer` / `FramePipeline` / `FaceDatabase` 源码——REST `/api/v1/*`、MJPEG/SSE 预览（含 M4-10 `--headless` 预览禁用与 `503 headless_no_preview`）、静态托管、V4L2 相机采集（`VideoCapture(CAP_V4L2)`，无设备时回退 `NullCamera`）、结果上报、配置读写与热重载。
- **配置与密钥**：配置走 XDG（`$XDG_CONFIG_HOME/rk_wcfr/config.json`，未设置时回落 `~/.config`），沿用同一份 JSON Schema；`config.key` 与人脸库 `.key` 均以 0600 落盘，威胁模型与 AAD 语义见 `docs/security/face-db-encryption.md` §2.3。
- **依赖**：宿主 OpenSSL（libcrypto）与 libcurl；不使用系统 `libopencv-dev`，仍按源码构建 OpenCV。
- **限制**：x86_64 原生构建已做本地验证；ARM 交叉构建自 M4-2a 起可由 `-DRK_ENABLE_LINUX_SERVICE_CROSS=ON` 按 sysroot 依赖探测开启，但**未在 ARM 上运行验收**。真实 V4L2 摄像头、ARM 上运行与 systemd 实机部署**未验收**；冒烟只覆盖「启动 → `/api/v1/health` 200 → SIGTERM 退出码 0」，缺模型资产时健康接口报 `degraded` 属预期。

## 3. 命令行工具

### 3.1 `vf_cli`（跨平台）

- **入口**：`src/cpp/main.cpp`。无子命令时进入实时引擎循环：`vf_cli [cameraId|file] [cascade] [storage] [maxFrames]`。
- **子命令**：
  - `--list-models`：打印 `ModelRegistry` 模型表。
  - `--analyze <imagePath> <cascadePath> [outDir]`：Cascade 检测 + 关键点，输出标注图 `annotated_*.jpg`。
  - `--yolo-face <imagePath> --model <model.onnx> [--backend opencv|ncnn] [--out-dir <dir>] [--out-prefix <name>]`：单图检测，写检测 JSON（默认 `tests/metrics`，失败时 `ErrorLog`）。
  - `--face-infer <imagePath> [...]`：单图检测+对齐+识别比对，JSON 到 stdout；支持 `--gallery-dir`、`--topk`、`--threshold`、`--fake-detect`、`--fake-embedding`。
  - `--face-baseline <imagePath|dir> [...]`：性能基线，写 `<stem>_raw.csv`、`<stem>_summary.csv`、`<stem>.md`（默认 `tests/reports/face_baseline`）。
- **限制**：依赖 OpenCV；YOLO/Arc 模式需对应模型；`--fake-*` 允许无模型跑通链路；ncnn 后端编译门控 `RK_HAVE_NCNN`。

### 3.2 `opencv_verify_cli`（跨平台）

- **入口**：`src/cpp/opencv_verify_cli.cpp`，无子命令，纯参数。
- **常用参数**：`--input --cascade --manifest --out --json --vis-dir --orb --scale --neighbors --min --max --nms-iou --param-list --top`。
- **输出**：默认 CSV `opencv_verify_results.csv`，`--json` 汇总，`--vis-dir` 标注 PNG；`--param-list` 做参数网格扫描并额外写 `grid_summary.md` 与逐次 CSV/JSON。
- **限制**：需要 OpenCV 头；无头构建下是 stub，打印 `VERIFY_ERROR opencv_headers_not_found` 退出码 2；cascade 加载失败退出 3。

### 3.3 `inference_bench_cli`（跨平台）

- **入口**：`src/cpp/tools/inference_bench_cli.cpp`，纯参数。
- **参数**：`--backend both|opencv|ncnn|qualcomm`、各后端模型/配置/输入/输出/线程/lightmode、`--w --h --scale --mean-* --swap-rb`、`--warmup --iters --seed --use-opencl`、`--out-dir tests/metrics`、`--out-prefix infer_bench`、`--format both`。
- **输出**：`<prefix>_<ts>.csv` + `.json`（p50/p95、CPU/RSS、OpenCL 设备证据），stdout `BENCH_ENV`/`BENCH_RESULT`。
- **限制**：ncnn 未编入时明确报“当前构建未启用 ncnn”；Qualcomm SDK 缺失打印 `Fallback reason: QUALCOMM_SDK_UNAVAILABLE_SANDBOX` 并继续（不记录）；OpenCV 后端失败为致命（退出 3）且必须给 `--opencv-model`。该项目不依赖 NPU（RK3288 约束）。

### 3.4 `win_face_eval_cli`（Windows only）

- **入口**：`src/service/tools/win_face_eval_cli.cpp`。
- **参数**：`--enroll --probe --cascade --out_csv --out_json --db --min_face --threshold --target_accuracy`。
- **行为**：按人目录注册、逐一探针，输出 `storage/win_eval_results.csv`（ts/gt/pred/accepted/distance/confidence/image）与 `storage/win_eval_summary.json`（混淆矩阵、准确率、调参建议）；准确率低于 `--target_accuracy` 退出 5。
- **限制**：需 cascade XML、LBPH 库（会被清空重写）、OpenCV imgcodecs；无 usage 字符串，未知参数被忽略。

### 3.5 `win_face_bench_cli`（Windows only）

- **入口**：`src/service/tools/win_face_bench_cli.cpp`。
- **参数**：`--input --cascade --db --min_face --threshold --iters`。
- **输出**：不落文件，stdout 打印 `BENCH_SUMMARY images= iters= frames= faces= ms_total= fps= avg_ms= rss_bytes=`（RSS 取自 psapi）。
- **限制**：需 cascade 且至少一张 jpg/png/bmp（无图退出 2 `no_images`；初始化失败退出 3）；无 usage 字符串。

## 4. 共性边界

- **模型不随产品分发**：APK 不内置模型，Windows/CLI 需本地具备模型文件；模型缺失时不得静默回退 LBP，应显式给出 `missing_model`（见 `docs/designs/model-acquisition-import.md` 与加速契约 reason 码）。
- **加速契约**：MPP、ncnn、libyuv、Qualcomm、OpenCL 一律遵循 `requested`/`effective`/`evidence`/`reason`，reason 取固定码 `ok`、`build_disabled`、`unsupported_platform`、`missing_dependency`、`missing_model`、`runtime_init_failed`、`unsupported_input`。
- **加速契约的设备侧警告（2026-09-18 实测）**：目标机是旧 `vpu_service` 驱动、**不是 MPP 框架**（无 `/dev/mpp*`、无 `/proc/mpp_service`），`mpp-1.0.11` 与设备驱动的匹配性**从未真机验证**——**"本机能编过" ≠ "设备上能跑"**。
- **平台目标**：RK3288 目标 ABI 为 `armeabi-v7a`、NEON 必需、无 NPU；任何终端不得引入 rknn/rknpu 依赖。
- **测试框架**：`core_unit_tests`/`core_gtest_tests` 用 GoogleTest；`face_infer_unit_tests`/`win_unit_tests`/`ncnn_precision_test` 用自定义 `bool` 测试；新增测试沿用所在 target 框架。
- **相关文档**：`docs/RK3288_CONSTRAINTS.md`、`docs/windows-web-spa/architecture.md`、`docs/windows-web-spa/feature_parity.md`、`docs/guides/windows-service/performance.md`、`DEVELOP.md`、`CREDITS.md`。
