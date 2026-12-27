<!-- DOCSYNC_DOC
type=guide
status=living
as_of=2026-12-27
-->

# 机器视觉引擎

一套离线人脸识别系统，最初基于 Android RK3288 硬件开发（仓库名沿用 `rk3288_opencv`），后续开发不再绑定单一硬件。Android 现场端负责采集与本地识别，Windows/Linux 主机提供本地服务、实时预览与 Web 管理界面，核心推理管线为 C++17。

## 项目简介

项目起步于 RK3288（Cortex-A17 / ARMv7、2GB 内存、无 NPU）这类低算力 Android 设备，纯 CPU 推理就能完成人脸检测与识别。**后续开发不再绑定单一硬件**：推理后端、相机输入与加速能力通过平台抽象（`InferenceBackendRegistry`、`IFrameSource`、`ICameraEnumerator` 等）接入，硬件相关的限制收敛在各自的平台约束文档中（例如 [RK3288 约束](docs/RK3288_CONSTRAINTS.md) 只描述 RK3288）。主机侧提供同一套源码的 Windows/Linux 本地服务与 Web 管理端，形成「现场端 + 主控端 + 管理界面」的完整方案。

### 它能做什么

- **实时人脸检测与识别**：CameraX 采集 → 人脸检测 → 对齐 → 特征提取 → 向量检索；ncnn 为主后端、OpenCV DNN 为备选，可选 INT8 量化模型。
- **人脸注册与底库管理**：8 样本采集注册、personId 与显示名管理、加密模板存储。
- **低配设备优化**：SoA 内存布局与 AVX2/SSE4.1/NEON 向量检索、共享 JPEG 缓存、检测/识别节流、`--headless` 无预览模式。
- **推流与后台运行**：可选 RTMP 推流（FFmpegKit）、后台持续运行、隐藏预览（含 FLAG_SECURE）。
- **Windows 本地服务**：REST API、SSE/MJPEG 预览、配置热更新、静态页面托管。
- **Linux 本地服务（初版）**：同一份服务源码，V4L2 相机、REST/SSE/MJPEG。
- **Web 管理界面**：实时预览、人脸注册与人员管理、相机与模型设置、中英双语。
- **多平台 / 多硬件**：同一套核心可用于 Android、Windows 与 Linux；推理后端与相机输入按平台抽象接入，便于适配新硬件（RK3288 只是首个参考平台）。
- **命令行工具**：`vf_cli`、`opencv_verify_cli`、`inference_bench_cli`、`win_face_eval_cli`、`win_face_bench_cli`，用于调试、校验、基准与精度评估。
- **可选「桌面助手」模块**（默认关闭）：待办、天气、节假日、电子黄历、离线 PIN 设备锁（Kiosk）与局域网加密同步。

### 适用场景

- 存量 RK3288 平板/一体机的离线人脸识别（考勤、门店等局域网自持场景）——RK3288 是项目起步与当前的参考平台。
- 需要离线人脸识别的其他 Android/ARM 设备与 Windows/Linux 主机：新硬件通过推理后端与平台 profile 接入。
- 在低算力设备上做视觉推理与工程化落地的参考实现。

## 快速开始

前置条件：按下一节准备对应端的工具链；**人脸模型需要自行准备**（仓库与 APK 都不内置模型权重），按[模型存储与消费者](docs/guides/model-storage-and-consumers.md)获取并导入后识别才可用。

### Android 现场端

```powershell
.\gradlew.bat --no-daemon :app:assembleDebug :app:checkApkFaceModels
```

- 产物：`app/build/outputs/apk/debug/app-debug.apk`
- 需要已配置 OpenCV 与 ncnn 的 Android 构建环境，步骤见[构建与测试](docs/guides/build-and-test.md)。

不编 OpenCV 的桩构建（跑 Android 单测与 lint，不做真实推理）：

```powershell
.\gradlew.bat --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest :app:lintDebug
```

### Windows 本地服务

```powershell
cmake -S . -B build_win -G "Visual Studio 17 2022" -A x64 `
  -DOPENCV_ROOT=<OpenCV 源码根> -DOPENCV_CONTRIB_ROOT=<opencv_contrib 源码根>
cmake --build build_win --config Release --target win_local_service
.\build_win\Release\win_local_service.exe
```

启动后浏览器打开 `http://127.0.0.1:8080` 进入 Web 管理界面（默认只监听回环地址）。

### Linux 本地服务（初版）

```bash
cmake --preset linux
cmake --build --preset linux --target linux_local_service
```

### Web 管理界面（开发模式）

```powershell
pnpm -C web install --frozen-lockfile
pnpm -C web dev
```

开发服务器把 `/api` 代理到 `http://127.0.0.1:8080`，请先启动本地服务。`pnpm -C web build` 会把构建产物写入 `src/service/app/webroot/`（该目录受 Git 跟踪）。

### 只跑 C++ 核心单测（无需 OpenCV）

```powershell
cmake --preset default
cmake --build --preset default --target core_unit_tests
ctest --preset default -R '^core_unit_tests$' --output-on-failure
```

## 依赖与环境要求

| 端 | 需要 |
|---|---|
| Android | Android SDK/NDK、CMake；Gradle Wrapper 9.0、JDK 21（源码级别 11）；完整推理需要 OpenCV 与对应 ABI 的 ncnn SDK |
| Windows | C++17、CMake、VS2022 x64；OpenCV 4.10.0 源码与 opencv_contrib（`OPENCV_ROOT` 指向源码根而非安装目录）；ncnn 可选，需匹配 `/MT` 静态 CRT |
| Linux | GCC 13、CMake、OpenSSL、libcurl |
| Web | Node.js 22、pnpm 10.33.0；E2E 另需 Cypress 二进制 |
| 模型 | 自行准备，见[模型存储与消费者](docs/guides/model-storage-and-consumers.md)；来源与许可见 [CREDITS.md](CREDITS.md) |

可选组件（ncnn、FFmpegKit、MPP、libyuv、SNPE 等）按构建开关与运行时条件启用，说明见[构建与测试](docs/guides/build-and-test.md)。

## 构建

各端完整构建命令、CMake preset 与选定目标见[构建与测试](docs/guides/build-and-test.md)。常用 CMake 目标：

| 目标 | 用途 |
|---|---|
| `core_unit_tests` | C++ 核心单测（可不依赖 OpenCV） |
| `win_local_service` | Windows 本地服务 |
| `linux_local_service` | Linux 本地服务 |
| `vf_cli`、`opencv_verify_cli`、`inference_bench_cli` | 调试、校验与基准工具 |
| `win_face_eval_cli`、`win_face_bench_cli` | Windows 精度评估与吞吐基准 |

新增构建目录放在 `cache/builds/`，报告放在 `cache/reports/`。

## 测试

```powershell
# C++ 核心测试
ctest --preset default -R '^core_unit_tests$' --output-on-failure

# Android 单测与 lint（不编 OpenCV 的桩构建）
.\gradlew.bat --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest :app:lintDebug

# Web 单测
pnpm -C web test

# Web E2E（先准备 Cypress 二进制）
pnpm -C web exec cypress install
pwsh -NoProfile -File scripts/run-web-e2e.ps1

# 文档审计（修改文档后运行）
node --test tests/scripts/docs-sync-audit.test.js tests/scripts/docs-sync-audit-gate.test.js
node scripts/docs-sync-audit.js --skip-links
```

更多测试入口（Windows 服务测试、Python 脚本测试、覆盖率等）见[开发指南](DEVELOP.md)。CI 使用 GitHub Actions：主 CI 见 [ci.yml](.github/workflows/ci.yml)，文档审计见 [docs-audit.yml](.github/workflows/docs-audit.yml)。

## 项目结构

```text
rk3288_opencv/
├── app/                 Android Gradle 工程、资源与可选 AAR
├── src/
│   ├── cpp/             C++ 核心、JNI 与原生工具
│   ├── java/            Android 生产 Java 源码
│   └── service/         Windows/Linux 本地服务、守护进程与 webroot
├── web/                 Web 管理界面源码、单测与 Cypress E2E
├── cmake/               分平台 CMake 模块
├── config/              示例配置（节假日表、旧版 INI）
├── tests/               C++、Windows、Java 与脚本回归
├── scripts/             构建、审计、验收与配对工具
├── models/              模型契约与说明（权重需本地准备）
├── deps/                上游依赖输入
├── docs/                指南、设计、审计与归档
└── cache/               本地构建目录与报告（cache/builds/、cache/reports/）
```

各目录用途、模型与本地资产的存放规则见[仓库存储布局](docs/guides/repository-storage-layout.md)与[工具入口](scripts/README.md)。

## 文档导航

| 想做什么 | 看这里 |
|---|---|
| 构建、运行与测试 | [构建与测试](docs/guides/build-and-test.md)、[开发指南](DEVELOP.md) |
| 了解各端能力与边界 | [能力矩阵](docs/capability-matrix.md)、[架构说明](docs/architecture/ARCHITECTURE.md) |
| 准备与导入模型 | [模型存储与消费者](docs/guides/model-storage-and-consumers.md)、[INT8 量化](docs/guides/int8-quantization.md) |
| 部署本地服务 | [Windows 配置](docs/guides/windows-service/config.md)、[部署与回滚](docs/guides/windows-service/deploy_and_rollback.md)、[Linux 部署](docs/guides/linux-service-deploy.md) |
| 真机验收与 RK3288 约束 | [设备验收](docs/guides/rk3288-device-acceptance.md)、[RK3288 约束](docs/RK3288_CONSTRAINTS.md) |
| 全部文档 | [文档索引](docs/index.md) |
| 参与开发 / AI 协作 | [AGENTS.md](AGENTS.md)、[Claude Code 入口](CLAUDE.md) |

## 验证状态与已知限制

- **硬件平台**：RK3288 是项目起步与当前的真机参考平台；后续开发不再绑定单一硬件，新平台通过推理后端与平台 profile 接入，各平台的支持与验收状态以[能力矩阵](docs/capability-matrix.md)为准。
- **已验证**：C++ 核心、Windows 服务、Web 与 Android 桩构建在 CI 中固定运行；RK3288 双机上的基础人脸识别、推流、隐藏预览与锁屏/解锁双态界面已完成部分真机验收（逐项结果见[设备验收记录](docs/guides/rk3288-device-acceptance.md)）。
- **尚未验收**：参考平台 RK3288 的 GPU/VPU 硬件加速适配、Linux 服务在真实摄像头/ARM/systemd 上的部署、部分桌面助手实机项，详见[能力矩阵](docs/capability-matrix.md)。
- **已知限制**：
  - 活体检测尚未实现，当前不具备防照片/屏幕攻击能力；
  - 参考平台 RK3288 无 NPU，默认 CPU 推理（VPU 硬解与 Mali GPU 可用，但加速链路未完整验收）；其他平台按后端支持情况而定；
  - APK 不内置模型，需自行准备并按许可使用；
  - Linux 本地服务为初版，x86_64 原生构建与 WSL 命令为当前验收目标。

## 许可证与模型

- 仓库自有代码采用 [MIT License](LICENSE)。
- 人脸模型权重不随仓库分发：当前主路径使用的 InsightFace 权重及其量化派生产物仅限非商业研究，详见 [CREDITS.md](CREDITS.md)。
- 可选 FFmpegKit 6.0.LTS / x264 AAR 为 GPL 3.0 或更新版本（放在 `app/libs/ffmpeg-kit.aar`，不需要推流时可不提供），见 [FFmpegKit 说明](scripts/ffmpegkit/README.md)与[供应链账本](docs/security/supply-chain-ledger.md)。
- 安全问题上报见 [SECURITY.md](SECURITY.md)。

## 参与贡献

提交与 PR 流程、分支策略与 CI 门禁见 [AGENTS.md](AGENTS.md) 与 [DEVELOP.md](DEVELOP.md)；文档规范见 [docs/DOC_STANDARD.md](docs/DOC_STANDARD.md)。
