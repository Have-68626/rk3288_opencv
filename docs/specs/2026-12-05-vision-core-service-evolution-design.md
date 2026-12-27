<!-- DOCSYNC_DOC
type=design
status=living
as_of=2026-12-05
-->

# 视觉识别核心与本地服务系统演进设计（去硬件绑定 · 组件解耦 · 性能与泛用拓展）

## 1. 意图与定位

本设计承接 [PR #501 收口与 Post-Stage 6 演进手册](../plans/archive/2026-12-04-pr501-closure-and-post-stage6-evolution-plan.md)（PR #501 已合入 `76a6160b`，`Task E2-1` 已于 `40b7c2fe` 提交，当前基线进入 `Task E2-2` / 分支 `arch/e2-2-log-bypass`），将本仓库定位从早期的 RK3288 专项工程，系统性演进为**硬件无关、组件解耦、高性能、易运维的通用跨平台视觉识别核心与本地服务系统**，覆盖 Android 现场端、Windows / Linux 本地服务、Web SPA 控制台与 CLI 工具链。

本文档是下一步调用 `writing-plans` 生成面向弱执行模型 **`deepseekv4.1flash1017`**（Claude Code Desktop / ccswitch / opencode go）原子化 SOP 执行手册的**上游设计事实源**。所有跨模块接口边界、命名映射、兼容桥规则与先后依赖均在此锁定，执行期只负责按卡拆解实施与 TDD 验收。

---

## 2. 目标、非目标与反目标

### 2.1 目标（Goals）

1. **组件解耦与架构契约闭环**：彻底清零 `src/cpp/` 对服务层头文件的反向依赖，保持双轨管线（`Engine` 与 `FramePipeline`）各自宿主外壳并共享无状态内核，收拢碎片化推理与硬件后端宏开关为统一插件化注册表，并推动 [架构契约](../architecture/ARCHITECTURE.md) 契约 #1–#5 闭环。
2. **去除内部硬件命名绑定（方案 A）**：将内部命名空间、CMake 选项/目标、服务目录及 CLI 工具名统一中性化为硬件无关前缀（设计方默认提议 `vf`），同时对存量配置目录、旧环境变量与 Android 安装标识保留兼容桥。
3. **端到端运行速度优化**：以基准驱动落实人脸向量检索平坦连续内存（SoA）与 x86 SIMD、MJPEG 帧级共享 JPEG 编码缓存、核心与服务热路径整帧深拷贝削减，以及张量/推理缓冲复用与线程调优。
4. **泛用能力拓展与本体未实现功能补齐**：脱离物理摄像头强绑定（在本地服务侧新增视频文件 / RTSP / 图片序列通用帧源）、补齐本地服务 CLI 启动参数与相机翻转持久化、打通图库人员 CRUD 闭环、完成 Web 全站双语 i18n、落地正式后台运行与隐藏预览模式，并为活体检测建立独立门禁评估通道。

### 2.2 非目标（Non-Goals）

- **明确排除桌面助手终端方向**：[桌面助手终端愿景](../designs/assistant-terminal-vision.md) 中的三节点离线同步、设备锁与 PIN、信息流面板、B站/微信桥及 RK3288 指纹外设 `/dev/sg0` 均**不纳入本轮演进与后续总手册范围**。
- **不引入第三方 JSON 解析库**：继续复用零依赖的 `JsonLite`（严禁引入 `nlohmann/json` 等库）。
- **不强行合并宿主生命周期外壳**：严禁用 `Engine` 直接替换 `FramePipeline`；两者异步采集/JNI/HTTP 宿主模型差异巨大，只下沉无状态算法与管线内核。
- **严格遵守 `AGENTS.md` 已确认技术取舍**：
  - 人脸检索保持线性扫描（`FaceSearchLinearIndex`），规模未达十万级前不引入 `hnswlib` / `faiss`；
  - 不以更换加密库宣称获得 RK3288 AES-GCM 硬件加速；
  - 不引入无明确开源许可声明的 `mjpg-streamer`；
  - 不在缺乏实测与 ARMv7 NEON 对比证据前擅自切换 TurboJPEG；
  - 默认 HTTP 服务仍仅绑定 `127.0.0.1`（不默认暴露局域网；仅当通过 `--host` 显式配置非回环地址时才放开监听，且必须强制配置非空 Bearer Token，否则拒绝启动）。
- **不虚构硬件或真机验收**：无真机环境下不得宣称 `Task 5a`（V4L2 / ARM / systemd）或真机性能/精度通过。

### 2.3 反目标（Anti-Goals · 工程红线）

- 禁止破坏存量用户 `%APPDATA%/rk_wcfr` 或 `$XDG_CONFIG_HOME/rk_wcfr` 配置与密钥的读取兼容性，禁止自动迁移或静默删除旧模板数据库与密钥文件（严格遵守 `templateSpaceId` 空间隔离）。
- 禁止为追求速度而绕过生物特征模板内存就地擦除红线（`FACE-ENROLL-009` / `eraseFaceSearchEntrySecrets`）或破坏非空 `templateSpaceId` 防路径拼接校验。
- 禁止在模型缺失时静默回退至 LBPH/LBP，禁止破坏 `AccelerationContract.h` 单行 `ACCEL_SELF_CHECK` 日志格式及 7 个固定原因码（`ok` / `build_disabled` / `unsupported_platform` / `missing_dependency` / `missing_model` / `runtime_init_failed` / `unsupported_input`）。
- 禁止在 WSL 下对 `web/` 执行 `pnpm install`（会破坏 Windows 原生绑定）；禁止将任何未建文件/目录写为仓库相对路径反引号（规避 `refpath` 告警）；禁止在未获授权时提交、推送或修改既有未提交单行改动 `CLAUDE.md`。

---

## 3. 全局工程约束

全仓遵循 [项目 AI 助手协作指南](../../AGENTS.md) 与 [终端能力矩阵](../capability-matrix.md) 的既有硬约束：

| 约束维度 | 强制规范 |
|---|---|
| 语言与编码 | C++17；全仓源文件与文档 UTF-8；Python 文件与标准流显式 UTF-8；算法关键逻辑、JNI 与硬件差异用简体中文注释说明“为什么” |
| Windows 构建与测试 | VS2022 x64、`/utf-8`、静态 CRT `/MT`（`ncnn` 必须匹配 `/MT`）、显式 `--config Release` / `-C Release`；跑 `win_unit_tests` 前必须把 `TEMP`/`TMP` 指到独立可写目录 |
| Linux 构建与测试 | Ubuntu 24.04 + GCC 13；源码 `add_subdirectory` 构建 OpenCV（不使用系统 `libopencv-dev`）；WSL 运行 CMake/CTest 前必先 `export PATH=/usr/bin:/bin:/usr/sbin:/sbin`；构建目录统一置于 `cache/builds/` |
| Android 构建 | Gradle Wrapper 9.0（始终 `--no-daemon`）；源码 Java 11 / CI Java 21；APK 严禁内置人脸模型（保留 `checkApkFaceModels`）；标准包包含 `armeabi-v7a` + `arm64-v8a` |
| Web SPA | Node 22 + `pnpm 10.33.0`（仅 Windows PowerShell 运行）；锁文件冻结安装；生产产物构建至静态 webroot 目录并受 Git 跟踪 |
| 测试与门禁 | GoogleTest 与自定义 `bool` 测试并存，沿用所在 target 既有框架；`docs-sync-audit` 门禁要求 `high=0`、`medium=0`，`refpath` 零新增告警 |
| 弱模型执行纪律 | 单卡 Allowlist 白名单死锁、先测试变红（RED）再最小修复（GREEN）、同错两击熔断上报、独立短 PR、Squash and Merge |

---

## 4. 备选方案与已拍板决策

### 4.1 去硬件命名边界决策

| 备选方案 | 范围描述 | 优势 | 代价与风险 | 结论 |
|---|---|---|---|---|
| **方案 A（已选）**：内部彻底中性化 + 外部契约保留兼容桥 | 代码命名空间、目录、内部类名、CMake 内部目标与宏逐步切至硬件中性前缀；保留 Android `applicationId`/Java 包名、旧配置目录读取回退、旧环境变量别名与 REST API 向后兼容 | 零破坏性升级，现有设备覆盖安装不丢数据，存量配置与 CI/脚本平滑过渡，适合弱模型分卡稳妥推进 | 短期内 Android 包名及旧配置目录回退逻辑仍保留历史字样 | **采纳** |
| **方案 B**：内外部一并彻底去 `rk` | 同步修改 Android `applicationId` 与 Java 包名（涉及 `src/java` 与 JNI 152 文件）、强制迁移配置目录、重命名 systemd 单元与环境变量 | 仓库内外视觉字样零残留 | Android 无法原地覆盖升级；存量密钥与加密库迁移风险高；152 文件 JNI mangled 符号大规模改写极易引发弱模型运行时崩溃 | 放弃 |

**实测影响面摸底（基线 `76a6160b`）**：
- `rk_core` 命名空间命中 116 个文件（385 处）；`rk_win` 命中 110 个文件（1093 处）；`rklog` 命中 29 个文件（239 处）；`RK_*` 宏/选项命中 120 个文件（786 处）；`rk3288`/`RK3288` 在代码、构建、测试与脚本中命中 177 个文件（429 处）；Android 包名与 JNI 相关 `rk3288`/`Rk3288` 命中 152 个文件（350 处）；`rk_wcfr`/`rk-wcfr` 命中 24 个文件（41 处）。方案 A 精确把 152 文件级的 Android 安装标识风险隔离在边界之外。

### 4.2 多阶段演进编排方案决策

| 备选方案 | 编排逻辑 | 优势 | 代价与风险 | 结论 |
|---|---|---|---|---|
| **方案 1（已选）**：三段式单册总手册（`M1 → M2 → M3 → M4`） | 一次产出完整演进总手册：先以 `M1` 收口 `E1–E3` 与 `E4-1` 解耦基石；紧接着用升级版 `E4`（`M2`）一步完成内部 `vf` 中性化与后端注册表；最后在干净架构上并行推进 `M3`（提速波）与 `M4`（泛用与未实现功能波） | 新性能与新功能代码全部直接写在新目录与 `vf_*` 命名空间下，**彻底消除先写后改名的二次返工**；与现有 `2026-12-04` 手册无缝接续 | `M3`/`M4` 的具体物理目录路径依赖 `M2` 落地，需要在总手册中明确“先锁定接口契约，待 `M2` 合入后刷新 `M3`/`M4` 目录锚点” | **采纳** |
| **方案 2**：价值前置、末尾大改名（`M1 → M3/M4 → M2`） | 先在现有目录与 `rk_win` 下做提速与功能，末尾统一改名搬目录 | 可更快看到新功能 | 所有新增源码、单测、CMake 与文档都会扩大 `M2` 改名面积，弱模型在最后大规模搬移时漏改概率倍增 | 放弃 |
| **方案 3**：轻总图 + 分阶段出多本手册 | 先落 `M1+M2` 手册，合入后再出 `M3`、`M4` 两本手册 | 每本篇幅更短 | 本轮无法形成覆盖泛用性、提速与未实现功能补全的完整交底蓝图 | 放弃 |

---

## 5. 硬件中性命名与外部兼容桥规范

> **设计方默认决策（审阅可一键替换）**：本设计默认选用短前缀 **`vf`**（**V**ision & **F**ace，与原 `rk` 同为两字母，diff 最紧凑、跨端辨识度高）。若审阅期望更换为其他中性前缀（如 `fc` / `vs`），在进入 `writing-plans` 前整表替换即可。

### 5.1 内部命名空间完整映射（已覆盖仓内实测全部 10 个 `rk*` 命名空间）

| 分类 | 现行命名空间 | 分布情况（实测） | 目标中性命名空间 | 过渡策略 |
|---|---|---|---|---|
| 生产 | `rk_core` / `rk_core::config` | 核心头/源（`src/cpp/`） | `vf_core` / `vf_core::config` | 过渡头内联/别名 `namespace rk_core = vf_core;` |
| 生产 | `rk_win` / `rk_win::net` / `rk_win::platform` | 本地服务（`src/win/`）与测试 | `vf_service` / `vf_service::net` / `vf_service::platform` | 过渡期保留 `namespace rk_win = vf_service;`（取代原 `E4-2` 的 `rk_service` 中间态，一步到位） |
| 生产 | `rklog` | 核心与服务日志门面（`NativeLog.h`） | `vflog` | 过渡头提供 `namespace rklog = vflog;` |
| 生产 | `rk_accel` | `AccelerationContract.h` | `vf_accel` | 过渡期提供 `namespace rk_accel = vf_accel;` |
| 生产 | `rk_wcfr` | `src/cpp/include/FileHash.h` 仅 1 处 | 并入 `vf_core` | 过渡期保留 `namespace rk_wcfr { using vf_core::calculateSHA256; }` |
| 生产 | `rk_jni` | `rk_checked_arith.h` | `vf_jni` | 新建中性头文件 `vf_checked_arith.h`，原头保留转发与 `namespace rk_jni = vf_jni;` 至清理步 |
| 生产 | `rk_facebridge` | `src/cpp/jni/native_face_bridge*.cpp/h`（5 文件） | `vf_facebridge` | 内部符号，直接随同批量切换 |
| 测试 | `rk_test` / `rk_face_infer_test` / `rk_win_test` | `tests/cpp/`、`tests/win/` | `vf_test` / `vf_face_infer_test` / `vf_service_test` | 随各自测试批同步替换 |

### 5.2 目录、构建目标与 CMake 宏映射

| 类别 | 现行标识 | 目标中性标识 | 说明与兼容桥 |
|---|---|---|---|
| 服务层目录 | `src/win/`（含 `include/rk_win/` 与 `app/webroot/`） | 服务层目录 `src/service/`（含公共服务头子目录与 `webroot` 资源目录） | 同步调整 `web/vite.config.ts`、`scripts/check-raii-violations.py`、`.github/workflows/ci.yml` 路径过滤与编译清单、`tests/scripts/` 路径契约及 `graphify update .` |
| CMake 核心库 | `rk_core`（`cmake/core.cmake`） | `vf_core` | 过渡期在 CMake 中保留 `add_library(rk_core ALIAS vf_core)` |
| CMake 辅助库 | `rk_libyuv`（`cmake/opencv.cmake`） | `vf_libyuv` | 同步替换 `CMakeLists.txt` 与 `cmake/android.cmake` 引用 |
| CLI 工具 | `rk3288_cli`（`CMakeLists.txt`） | `vf_cli` | 如部署脚本仍有调用需求，可在安装/CI 过渡期提供软链或独立说明 |
| 服务端目标 | `win_local_service` / `linux_local_service` | 保持平台区分可执行名（`win_local_service` / `linux_local_service`），内部前缀全部脱 `rk` | 避免无谓破坏现有部署文档与 Windows/Linux 服务启停脚本 |
| CMake 选项与宏 | `RK_ENABLE_NCNN`、`RK_SKIP_OPENCV`、`RK_ENABLE_LIBYUV`、`RK_ENABLE_MPP`、`RK_ENABLE_QUALCOMM`、`RK_HAVE_*`、`RK_BUILD_*`、`RK_COPY_DEV_MODELS`、`RK_ENABLE_TEST_SEAMS`、`RK_ENABLE_TRACK_RESET_SEAM` | 主选项与编译宏统一为 `VF_*`（如 `VF_ENABLE_NCNN`、`VF_SKIP_OPENCV`、`VF_HAVE_NCNN` 等） | 根 `CMakeLists.txt` 增加统一映射宏：若外部命令行/Gradle 传入旧 `-DRK_*`，自动映射至对应 `VF_*` 并打印一次性弃用提示；C++ 侧在过渡头/编译选项提供兼容过渡，最终核心源码只认 `VF_HAVE_*` |

> ⚠️ **注意 `cmake/windows.cmake` 与 `cmake/linux.cmake` 现行 `include` 冲突边界**：当前 Linux 构建专门禁止把Windows 实现子头路径混入 `linux_local_service`，防止 `ScrfdNcnnAdapter.h` 错误解析到服务侧 `FaceDetector.h`。在服务目录迁移后必须延续同一头目录隔离纪律，或直接消除重名头冲突。

### 5.3 外部兼容桥（方案 A 硬边界）

1. **Android 包标识与 JNI 导出不变**：`app/build.gradle` 的 `namespace` 与 `applicationId`（`com.example.rk3288_opencv`）、Java 包路径、现有 `MainActivity` / `NativeFaceBridge` 的 JNI 签名及其对应的 `tests/scripts/` 同步审计规则**保持原样不改**。
2. **本地配置与人脸库目录向后兼容（只读回退，绝不自动迁移）**：
   - 新默认路径：Windows `%APPDATA%/vf_service/config.json`，Linux `$XDG_CONFIG_HOME/vf_service/config.json`（回退 `~/.config/vf_service/config.json`）。
   - 解析顺序：若环境变量显式指定配置路径（主 `VF_SERVICE_CONFIG`，回退 `RK_WCFR_CONFIG`）则直接使用；否则优先检查新目录 `vf_service/config.json`；若不存在而旧目录 `rk_wcfr/config.json` 存在，**继续在旧目录原地读写**并输出一次 INFO 日志提示，**严禁在未获用户显式指令时自动搬迁/删除旧目录及 `.key` 与人脸模板数据库**。
   - OpenAPI 标题与服务自述同步改为通用本地视觉服务描述，不再出现 `Windows Camera Face Recognition` 误导字样；路由路径（`/api/v1/*`、`/api/faces`）与 `docs/windows-web-spa/config.schema.json` 既有字段 100% 保持兼容。
3. **环境变量与加速契约双向接受**：
   - 环境变量读取封装统一 helper（先读 `VF_*`，未设置时回退读 `RK_*` 并记一次去重警告）：覆盖 `VF_USE_OPENCL`/`RK_USE_OPENCL`、`VF_USE_LIBYUV`/`RK_USE_LIBYUV`、`VF_USE_MPP`/`RK_USE_MPP`、`VF_USE_QUALCOMM`/`RK_USE_QUALCOMM`，以及服务配置环境变量 `VF_SERVICE_CONFIG`/`HTTP_PORT`/`HTTP_AUTH_TOKEN`/`POST_URL` 对原 `RK_WCFR_*` 的回退支持。
   - `AccelerationContract.h` 的 `normalizeContractKey()` 同时接受 `vf_use_*` 与 `rk_use_*`，并归一化为标准契约键（`opencl` / `libyuv` / `mpp` / `qualcomm`），保证 `ACCEL_SELF_CHECK` 日志格式与现有测试向后兼容。

---

## 6. 四阶段演进架构设计（Milestones M1–M4）

### 6.1 Milestone M1：架构解耦基石与契约闭环（承接 `E1–E3` + `E4-1`）

**定位**：完成 [2026-12-04 演进手册](../plans/archive/2026-12-04-pr501-closure-and-post-stage6-evolution-plan.md) 既定演进前置与 [架构契约](../architecture/ARCHITECTURE.md) 剩余未闭环项，为后续去硬件重命名与提速扫清耦合障碍。

1. **收口既定前置任务**：
   - **`Track A-1`**：`repo-hygiene` RAII 扫描与 `web-build-test` E2E 门禁转阻断、CI 弃用 Action（Node 20 → Node 24）升级、`linux-build-test` 纳入分支保护建议。
   - **`Phase E1`**：`acceleration.enableLibyuv` 伪开关在 Web UI / Schema / OpenAPI 降级为只读说明，并由 `tests/scripts/config-contract.test.js` 对四端配置字段实现 100% 集合相等自动化断言。
   - **`Phase E2`**：`E2-1`（`JsonLite` 下沉 `src/cpp/`）已于 `40b7c2fe` 提交；完成 `E2-2`（生产目录日志旁路 `cerr`/`cout`/`fprintf`/`printStackTrace` 静态门禁）与 `E2-3`（Android `JsonText` 评估切向 `org.json`，`AndroidEnrollmentRepository.java` 1637 行按读写/密码学/目录管理拆分且守住明文清零红线）。
   - **`Phase E3`**：完成 `E3-1`（将 `src/cpp/src/FaceSearch.cpp` 接入 Windows/Linux CMake 目标，让 `ProfileWinRecognizer` 持有 `std::shared_ptr<const FaceSearchLinearIndex>` 仅在变更时原子重建）与 `E3-2`（将 `TrackCoordinator.cpp` 接入双端服务，`FrameProcessor` 落地真正有效的检测步长/节流跳过与跨帧 ID 稳定追踪）。
2. **消除核心对服务层的最后 3 处反向依赖（强化版 `E4-1`）**：
   - 核实当前 `src/cpp/include/adapters/` 下 `CascadeAdapter.h`、`DnnSsdAdapter.h`、`LbphAdapter.h` 仍反向 `#include` `rk_win/FaceDetector.h`、`rk_win/DnnSsdFaceDetector.h`、`rk_win/LbphEmbedder.h`。
   - **设计方案**：将这 3 个无平台 UI 依赖的纯粹 OpenCV 检测/特征实现（`FaceDetector.{h,cpp}`、`DnnSsdFaceDetector.{h,cpp}`、`LbphEmbedder.{h,cpp}`）下沉至 `src/cpp/` 内部私有实现层，服务层通过转发头或统一适配器消费，彻底消除 `src/cpp/` 对服务层目录的任何头文件引用。
   - **新增架构规则与门禁**：在 [架构契约](../architecture/ARCHITECTURE.md) 正式增补**契约 6（单向分层依赖禁止反向包含）**——严禁 `src/cpp/` 引用服务层（`src/win/` 及后续迁移目录）头文件，并落地脚本检查纳入 `repo-hygiene` 门禁（要求 0 命中）。
3. **补齐契约 #1–#5 剩余待改造项**：
   - **契约 #2（纯函数管线）**：将 `src/cpp/src/Engine.cpp` 现有的 `compositeFrame()` 从原地绘制 `cv::putText` / `cv::rectangle`（含 `WAITING` 提示与轨迹框）改造为纯函数，仅输出 `std::vector<DrawCommand>`（框、标签、颜色、状态提示）；把实际像素绘制压到消费者边界并结合 `M3-3` 懒渲染缓存在同一帧序号内最多合成一次。**设计方默认决策（可审阅覆写）**：`M4-5` Android 隐藏屏幕预览但开启 RTMP 推流时，`preview_nativeGetRtmpFrame` 仍计为活跃渲染消费端并保留叠加框与文字。
   - **契约 #3（原子状态提交）**：将 `g_previewWindow` 与 `g_previewGeneration` 在 `src/cpp/native-lib.cpp` 与 `src/cpp/jni/preview.cpp` 的多点 `ANativeWindow_release` 收口为统一 RAII/原子持有管理器，确保唯一释放入口。
   - **契约 #1（RAII 扩展族）**：扩展 `scripts/testing/raii.py`，新增平台资源句柄守卫（WinHTTP `HINTERNET`、libcurl `CURL*`/`curl_slist*`）与可控内存配对扫描族，更新合规总表边界说明。
   - **契约 #5（接口隔离）**：复核 `FaceInferRequest` / `FaceInferOutcome` / `runFaceInferOnce` 跨子系统导出边界与可见性控制。

---

### 6.2 Milestone M2：一步内部去硬件命名 + 可插拔后端注册表

**定位**：将原 `E4` 升级为一次到位的中性化重构，并借机把碎片化的加速与推理后端开关收拢为清晰接口。**本阶段内部各步严格串行，执行期间严禁与任何其它 C++/CMake PR 并发。**

1. **`M2-1` 中性化兼容桥就位**：
   - 在 `src/cpp/include/` 落地标准 env 读取工具、双读 `VF_*`/`RK_*` 环境变量逻辑、更新 `AccelerationContract.h` 至 `vf_accel`（保留 `rk_accel` 别名）、落地 CMake `RK_*` → `VF_*` 配置期兼容映射宏，确保现有全端构建 100% 绿灯。
2. **`M2-2` 按域分批内部标识符迁移**：
   - 按「核心库与 `src/cpp/` → 核心单测 `tests/cpp/` → 服务代码 → 服务单测 → Android JNI 内部命名空间（`vf_facebridge` / `vf_jni`）及工具脚本」拆分为多张独立小卡逐批替换 `rk_core`→`vf_core`、`rk_win`→`vf_service`、`rklog`→`vflog`、`RK_*`→`VF_*`。每批卡结束即跑全端构建验证与静态检查。
3. **`M2-3` 服务目录迁移与旧内部层清理（升级版 `E4-3`）**：
   - 将原 `src/win/` 整体迁移至服务层目录 `src/service/`（含公共服务头目录、源码、测试引用与前端静态产出目录）；把 `rk3288_cli` 目标更名为 `vf_cli`。
   - 同步更新全部 5 份 CMake 文件、`web/vite.config.ts`、`web/scripts/check-bundle-budget.mjs`、`scripts/check-raii-violations.py`、`.github/workflows/ci.yml`、`tests/scripts/` 契约测试、全仓文档链接，并在完成迁移后执行 `graphify update .` 更新 AST 图谱与全量 `docs-sync-audit`。
   - 清理纯内部兼容别名（仅保留 5.3 节规定的外部兼容桥：Android 包名、旧配置目录回退、`RK_USE_*`/`RK_WCFR_*` 环境变量及 CMake 外部入参桥）。
4. **`M2-4` 推理与硬件加速后端插件化注册表（`InferenceBackendRegistry`）**：
   - **解决痛点**：当前 `Engine.cpp`、`cmd_face_infer.cpp` 与 `RuntimeBootstrap.cpp` 存在大量零散 `#ifdef HAVE_NCNN / HAVE_MPP / HAVE_QUALCOMM` 分支与硬件宏（如非 ARM 平台也默认开启 `RK_ENABLE_MPP`/`RK_ENABLE_QUALCOMM` 探测），且 `FaceInferencePipeline.cpp` 使用了与 `-fno-rtti` 目标配置冲突的 `dynamic_cast`。
   - **接口设计（设计方默认决策）**：新增头文件 `InferenceBackendRegistry.h` 与注册表实现（无新第三方依赖）：
     - **与 `ModelRegistry` 的分层关系**：`InferenceBackendRegistry` 位于现有 `ModelRegistry`（模型目录与条目元数据）**之下**，专职执行/加速后端提供方（`opencv_dnn`、`ncnn`、`qualcomm`、`mpp`、`opencl`）注册、能力自检（`AccelContractStatus`）与带配置选项的适配器工厂创建（以虚接口/能力标记替代 `dynamic_cast<YoloFaceAdapter*>`，保持 `ModelRegistry` 公共 API 与 `test_model_registry.cpp` 兼容）；
     - 服务端 `RuntimeBootstrap` 的旧非 Profile 分支（`ArcFaceWinRecognizer`/`FaceRecognizer`/`DnnSsdFaceDetector`）在 `M2-4` 保持原样不扩大重构面，优先收拢 Profile 链路、`Engine` 与 CLI 的后端分派；
     - 将 `MppDecoder` 与 Qualcomm SNPE 收敛为纯可选平台插件单元：非目标平台默认 `VF_ENABLE_MPP=OFF`、`VF_ENABLE_QUALCOMM=OFF`（需显式开启或平台匹配才探测）；
     - 预留抽象后端接口槽位，使后续接入 ONNX Runtime / OpenVINO / CoreML 等通用推理后端时无需改动 `Engine` 或 `FramePipeline` 主控代码。

---

### 6.3 Milestone M3：基准驱动的速度优化波

**硬性准入门禁**：每一张速度优化卡开工前必须先运行基准采集（使用 `inference_bench_cli` 与 `win_face_database_perf`），记录硬件环境、样本数、稳态窗口、p50/p95 与吞吐率基线；交付时必须在同条件下复测证明加速比且精度/功能零退化。

1. **`M3-1` `FaceSearchLinearIndex` 平坦连续内存布局（SoA）与跨平台 SIMD**：
   - 将当前按人分散持有的 `std::vector<FaceSearchEntry>`，重构为内部 32 字节对齐的平坦连续单块 `float` 矩阵（`N × dim` 紧致排列）+ 独立 `ids_` + `norms_` 数组，彻底消除检索热点中的指针跳跃与 cache miss。
   - **API 与行为兼容边界（设计方默认决策）**：保留 `FaceSearchOptions::assumeL2Normalized` 既有 `true`/`false` 语义（`true` 直接点积、`false` 在 SIMD 点积后按预存 `norms_` 与查询范数做一次标量除法，确保不破坏既有严格弱序与非单位向量单测）；将仅由 `bridge_gallery.cpp` 与 `test_face_search.cpp` 使用的 `entries()` 替换为 `ids()` 与只读行指针 `rowData(idx)`，并在本卡内同步更新这两处调用方。
   - 保留现有 ARM NEON 内核，新增运行时/编译期 x86_64 AVX2/FMA 与 SSE4.1 点积实现（含安全尾处理与静态/动态派发自检）。
   - **安全红线守卫**：`FaceSearchLinearIndex` 的析构、移动、重置与校验失败路径必须对整块平坦缓冲及 `ids_` 执行全量就地清零擦除，维持 `FACE-ENROLL-009` 回归测试 100% 通过。
2. **`M3-2` MJPEG 帧级共享 JPEG 编码缓存**：
   - 解决 `StreamSessionRunner` 当前每路 MJPEG 连接独立轮询帧并各自 `cv::imencode(".jpg", ...)`、与 `GET /api/v1/preview.jpg` 各自重复编码（且后者额外在共享帧上叠加白框）的问题。
   - **设计方案**：在帧发布边界引入带单调递增 `frameSeq` 的 `EncodedPreviewCache`（仅在存在活跃消费端且 `frameSeq` 变化时懒编码一次，产出 `std::shared_ptr<const std::vector<uint8_t>>` 原子替换快照）；**设计方默认决策**：去掉 `handlePreviewJpg` 的额外白框（经核查无测试断言该白框且存在写共享帧隐患），使多路 MJPEG 客户端与 `/api/v1/preview.jpg` 100% 共享同一份只读 JPEG 字节缓冲；当活跃流连接数为 0 且无快照请求时 **0 次编码开销**。
3. **`M3-3` 热路径冗余深拷贝削减与按需叠加绘制**：
   - 结合 `M1` 抽出的纯函数 `compositeFrame()` 绘制命令列表，将服务端和 `Engine` 的叠加画框/文字延迟到确认有活跃预览接收端时执行，无预览端（如无头服务或后台检测模式）直接跳过绘制拷贝。
   - 清理 `Engine.cpp`、`FramePipeline.cpp`、`FrameProcessor.cpp` 中仅用于单方只读传递的不必要 `cv::Mat::clone()`（利用 `cv::Mat` 引用计数语义 + 写前按需拷贝/仅在渲染端拷贝），降低大分辨率帧内存带宽压力。
4. **`M3-4` 推理线程数、预热与临时缓冲池调优**：
   - 统一各端推理线程预算配置（避免 OpenCV DNN、ncnn 与采集/HTTP 线程互相抢核），为对齐变换 `alignFaceForArcFace112` 与预处理 blob 引入每工作线程复用的预分配 `cv::Mat` / `ncnn::Mat` 临时缓冲区，消除高频每帧小块堆分配抖动，并通过 `inference_bench_cli` 对比 p95 延迟与内存峰值。

---

### 6.4 Milestone M4：泛用能力拓展与本体未实现功能补齐波

**硬前提**：所有服务层功能均基于 `M2` 完成后的新服务层目录、`vf_*` 命名空间与统一配置体系构建。

1. **`M4-1` 通用帧输入源抽象（摆脱物理摄像头强绑定）**：
   - **适用范围（设计方默认决策）**：`IFrameSource` 体系演进自服务侧 `ICameraSource`，**仅面向本地服务（及可选 `vf_cli`）**，不接入 Android 端（Android 固定 `WITH_FFMPEG=OFF` 且已有 CameraX 与外部帧输入通道）。
   - 演进原 `ICameraSource` 体系，拆分出**通用帧采集源抽象 `IFrameSource`** 与**可选物理设备枚举器 `ICameraEnumerator`**：
     - 保留并兼容现有 Windows MediaFoundation 与 Linux V4L2 物理摄像头实现；
     - 新增 `VideoFileSource`（本地 MP4/AVI 等视频文件循环或单遍播放，支持倍速与真实帧率控速）；
     - 新增 `RtspStreamSource`（支持 RTSP/HTTP 网络流接入、在服务侧通过独立读帧线程与超时看门狗实现读帧超时保护而不强依赖 OpenCV 后端 `CAP_PROP_READ_TIMEOUT_MSEC`、配指数退避自动断线重连并返回明确诊断错误码；CI 拆分为「合成 AVI/图序 + mock 状态机必跑回归」与「需外部 FFmpeg/RTSP 运行时跳过测试」）；
     - 新增 `ImageSequenceSource`（目录图片序列回放，支撑无物理摄像头环境下的确定性端到端回归与离线验证）。
   - 扩展 `config.schema.json` 与 `openapi.yaml` 新增 `source` 段（`type`: `camera|video|rtsp|images`，`uri`、`loop`、`reconnectMs`），同时**保持既有 `camera.*` 配置字段 100% 向后兼容**（未配置 `source` 或 `source.type == "camera"` 时沿用原逻辑）。当 `source.type != "camera"` 时服务启动跳过物理设备打开，Web 端禁用物理设备/分辨率下拉（切换回相机模式时恢复）。
2. **`M4-2` 本地服务可运维化与构建解禁**：
   - **服务 CLI 参数与局域网鉴权边界（已拍板 `1B`）**：为 Windows 与 Linux 本地服务入口统一增加轻量参数解析模块（支持 `--config <path>`、`--port <1-65535>`、`--host <addr>` 默认 `127.0.0.1`、`--webroot <dir>`、`--source <uri>`、`--headless`、`--version`、`--help`），确立覆盖优先级：**`CLI 参数 > 环境变量 > config.json > 默认值`**；沿用 `FACE-CONFIG-017` 的 `envFreeCfg_` 叠加语义，CLI 覆盖值**只驻留内存不落盘**且在进程期内免疫 `PUT /api/v1/settings` 或热重载覆盖。同步修正 `feature_parity.md` 中“服务不解析任何命令行参数”的旧备注。
     - **非回环监听强制鉴权契约**：当 `--host <addr>` 为回环地址（`127.0.0.1`/`::1`/`localhost`）时保持既有匿名/有 Token 兼容语义；当传入非回环地址（如局域网 IP 或 `0.0.0.0`）时，**强制要求已配置非空 Bearer Token（`VF_SERVICE_HTTP_AUTH_TOKEN` 或回退 `RK_WCFR_HTTP_AUTH_TOKEN`），未配置则拒绝启动并退出非零**。落地前须先更新已锁定的安全规格 `docs/security/auth-model.md`，并将 `HttpFacesServer` 的 `hasLoopbackAuthority` 演进为 `isAllowedAuthority(req, bindHost)`、同步将 `PATCH` 纳入 `csrfCheckPasses` 写方法校验。
   - **相机翻转状态持久化**：将目前仅驻留内存的 `PUT /api/v1/camera/flip`（`flipX` / `flipY`）纳入 `config.schema.json`（`camera.flipX`、`camera.flipY`），`PUT /api/v1/camera/flip` 调用后同步写回 `config.json`；热重载仅 `flipX`/`flipY` 变化时走 `ChangeKind::Preview` 直接调 `setFlip()` 而**不重开相机**，四端契约同步校验通过。
   - **Linux ARM 服务可选构建解禁**：在 `cmake/linux.cmake` 移除一刀切的 `NOT CMAKE_CROSSCOMPILING` 限制，改为检查交叉工具链 sysroot 是否具备 OpenSSL 与 libcurl 开发包（命中且用户启用时允许交叉编译 `linux_local_service`；缺失时保持安全跳过或按需报错），使 ARM 板卡除核心 CLI 外亦可按需打包本地服务。
3. **`M4-3` 人脸图库 CRUD 全端闭环（已拍板 `3A-2` + `3B-1`）**：
   - 补齐当前服务侧仅支持 `enroll` 与全量 `db/clear` 的缺口，并同步补齐 Android 底层 `renameUserId` 与 Web 独立页面：
     - **服务端存储与核心层**：`FaceDatabase` 明文载荷升级为 `RKFDBSER2` 以持久化每人的 `updatedAtMs`（向后兼容读取 `RKFDBSER1` 缺省 `updatedAtMs = 0`）；`FaceDatabase` 与全部 3 个 `IRecognizer` 实现（`ProfileWinRecognizer`、`ArcFaceWinRecognizer`、`FaceRecognizer`）新增 `removePerson(personId)`、`renamePerson(oldId, newId)` 及 `listPersonSummaries()`（含入库样本数与更新时间）；每次删改成功后原子重建检索索引（如 `ProfileWinRecognizer` 的 `FaceSearchLinearIndex`）、擦除旧特征内存缓冲并加密落盘（严守 `templateSpaceId` 隔离）。
     - **REST & OpenAPI 层**：引入识别器/图库同步锁保护，使 HTTP 线程上的同步 `DELETE`/`PATCH` 与 `processLoop` 互斥（若操作目标命中在途 `enrollPersonId_` 则同步取消该注册）；扩展 `EndpointRegistry` 支持路径模板 `/api/v1/persons/{id}`（URL 解码后禁止控制字符、`/`、`\`、`..` 及超过 128 字节，保留合法 UTF-8 ID 支持），在 `JsonEndpointHandlers` 与 `openapi.yaml` 新增 `GET /api/v1/persons`、`DELETE /api/v1/persons/{id}`、`PATCH /api/v1/persons/{id}`（重名冲突返回 `409`、不存在返回 `404`）。
     - **Android 底层 `renameUserId` 闭环**：在 `AndroidEnrollmentRepository` 新增 `renameUserId(oldUserId, newUserId)`，同步迁移 `u_<sha256(userId)>.bin` 模板文件、注册表 `face_registry_v1.dat`（`FREG2`）与 `PersonDisplayNameStore` 的 `n_<sha256(personId)>.enc`。**加密 AAD 守则**：模板信封（`userId || mv || sv`）与显示名信封（`NAM0 || sha256(personId)`）均将身份 ID 绑定进 AES-GCM AAD，**严禁仅做文件系统裸 `rename`**；必须按旧 AAD 解密后以新 `userId` 重新加密落盘，写入校验通过后再提交注册表并原子清理旧工件（失败完整回滚、所有明文 `byte[]` 缓冲就地清零），随后在 `EnrollmentAndModelUiController` 补齐 UI 入口并同步调用 `replaceGallery`。
     - **Web SPA 独立「人员库」页面**：在左侧导航栏新增独立「人员库（`#/persons`）」页面（采用 `React.lazy` 懒加载守住 `700KB` 首屏 eager JS 总量预算），提供已注册人员列表、单人删除二次确认、行内重命名交互与对应 Vitest + Cypress E2E 测试；保持「人脸结果（`#/faces`）」仅展示 `/api/v1/faces` 当前帧快照，严守 `tests/scripts/openapi-mirror.test.js` 的 `SEMANTIC_PINS` 物理隔离语义。
4. **`M4-4` Web SPA 全站中/英双语（i18n）收口**：
   - 建立轻量类型安全词典与翻译 Hook（按语言拆分 chunk 守住主包预算），将目前仅覆盖 `antd` 组件库的语言切换扩展至全部页面（`HomePage`、`SplashPage`、`PreviewPage`、`FacesPage`、新增人员库页面、`SettingsPage` 与公共导航/错误提示），在移除 `LocalSettingsTab`“仅组件库双语”限制说明的同时更新 `feature_parity.md` 与双语切换 E2E 回归。
5. **`M4-5` 正式后台运行与隐藏预览模式（已拍板 `2A + 遮蔽识别结果文字`）**：
   - 承接 [实机推流隐藏预览设计](archive/2026-10-17-rtmp-hidden-preview-design.md) 列明的正式功能待办：
     - 服务端通过 `M4-2` 的 `--headless` 模式提供无桌面依赖后台守护运行，在 `M3-3` 按需绘制架构下自动跳过预览合成与 JPEG 编码；
     - Android 端升级为**真后台持续采集/识别/推流**：将 `CameraXCaptureController` 绑定宿主从 `MainActivity` 迁入独立前台 `LifecycleService`（在 `AndroidManifest.xml` 新增 `FOREGROUND_SERVICE_CAMERA` 权限与 `camera|dataSync` 前台服务类型适配 `targetSdk 34`，解除 `StatusService` 对悬浮窗权限 `SYSTEM_ALERT_WINDOW` 的强耦合），使用户切后台或熄屏后仍持续保持 CameraX `ImageAnalysis` 采集、识别与 RTMP 推流；
     - 隐藏预览开关（配置持久化 + 通知栏控制恢复）开启时：关闭 `SurfaceView` / `MonitorView` 渲染、**同步遮蔽界面识别结果文字（仅保留运行状态指示）**、支持可选 `FLAG_SECURE` 防截屏，同时 `preview_nativeGetRtmpFrame` 在 RTMP 推流活跃时继续作为渲染消费端输出叠加画面，并配无相机防画面与识别文字泄露自检。
6. **`M4-6` 活体检测独立准入评测门禁（条件项）**：
   - 遵守 `AGENTS.md` 边界，**不盲目将未验权重并入主线**：先新增独立 CLI/脚本评测卡，强制核验候选静默活体模型的开源许可证合规性、ARMv7/x64 推理延迟增量与实测误拒/误通过率；**仅当三项指标全部通过并获明确准入批准后**，才通过核心接口 `IRealtimeLivenessChecker`（默认关闭、支持 `AccelerationContract` 缺失/降级报告）接入识别前置过滤流程。
7. **`M4-7` 硬件就绪触发的 `Task 5a` 实机验收（不可模拟）**：
   - 保持事件驱动：待真实 Linux/ARM 目标机与 USB V4L2 摄像头就绪并获测试授权后，按实机 Runbook 验证 V4L2 枚举、MJPEG/SSE、XDG/0600 密钥权限与 `systemd` 服务生命周期，再精确解除 `AGENTS.md` 与能力矩阵中的“未验收”声明。

---

## 7. 依赖 DAG 与跨阶段并行边界

```mermaid
flowchart TD
    B["基线 @ 40b7c2fe (E2-1 已合 / E2-2 起步)"] --> M1A["M1 前半: E1 配置契约 + E2-2/E2-3 + Track A-1"]
    B --> M1B["M1 中段: E3-1 & E3-2 双轨内核下沉复用"]
    M1B --> M1C["M1 收口: E4-1 清零核心反向依赖 + 契约 #1-#5 闭环"]
    M1A --> M1C

    M1C --> M2A["M2-1: vf_* 命名空间别名 + CMake/Env/Schema 外部兼容桥"]
    M2A --> M2B["M2-2: 按域分批内部重命名 (核心 -> 核心测 -> 服务 -> 服务测 -> JNI内部)"]
    M2B --> M2C["M2-3: 服务目录迁至 src/service + vf_cli + 图谱/文档/CI 同步"]
    M2C --> M2D["M2-4: InferenceBackendRegistry 插件化 + MPP/SNPE 解耦"]

    M2D --> M3A["M3-1 & M3-4: FaceSearch SoA + x86 SIMD + 推理缓冲池 [核心性能轨]"]
    M2D --> M3B["M3-2 & M3-3: MJPEG 帧级共享缓存 + 热路径去 clone [传输渲染轨]"]

    M2D --> M4A["M4-1 & M4-2: IFrameSource(视频/RTSP/图序) + 服务 CLI 参数 + 翻转持久化"]
    M2D --> M4B["M4-3 & M4-4: 图库 CRUD 全端闭环 + Web 全站 i18n"]
    M2D --> M4C["M4-5: 服务端 headless + Android 正式后台/隐藏预览"]
    M2D -.-> M4D["M4-6: 活体检测准入评测 (条件项)"]
    M2D -.-> M4E["M4-7: Task 5a 真机验收 (硬件就绪触发)"]
```

**并行与互斥红线**：
- **`M2` 阶段（`M2-1` → `M2-2` → `M2-3` → `M2-4`）严格内部串行**，禁止与任何其他修改 C++ 源文件、头文件或 CMake 的任务并行。
- `M2-4` 合入后，**`M3`（核心性能轨与传输渲染轨）和 `M4`（泛用输入源/运维、图库/Web、后台模式）允许按互不重叠的文件 Allowlist 并行开卡**；但同触及 Web 前端或 `config.schema.json`/`openapi.yaml` 的卡片（如 `M4-2` 翻转持久化、`M4-3` 图库 CRUD、`M4-4` 全站 i18n）须串行提交，防止冲突与破坏四端契约门禁。

---

## 8. 留给执行手册（`writing-plans`）与构建者的边界

本设计审批通过后，后续 `writing-plans` 生成给 `deepseekv4.1flash1017` 的详细 SOP 手册时负责敲定以下细粒度内容，不再回退重新规划大方向：

1. **原子任务卡与 Allowlist 锁定**：每张卡片拆分至单一评审粒度，明确写出精确文件 Allowlist、接口签名、前置 RED 测试断言、GREEN 最小实现边界以及各端（Windows VS2022 / WSL Linux / Android Gradle / PowerShell Web / Node & Python 脚本）精确验收命令。
2. **`M3`/`M4` 物理路径锚定机制**：手册中 `M1`、`M2` 卡片使用当前仓库实测路径与行号；`M3`、`M4` 卡片在总手册中明确定义接口契约、函数签名与对应测试名，并规定“开卡前必读 `M2-3` 合入后的新目录映射锚点”以保证路径零漂移且不触发 `refpath` 误报。
3. **本设计已代定的默认决策汇总（供审阅时核对或覆写）**：
   - **新内部前缀**：默认采用 **`vf`**（`vf_core` / `vf_service` / `vflog` / `vf_accel` / `vf_cli` / `VF_*`）。
   - **服务层新目录**：`src/win/` 迁至通用服务目录 `src/service/`（非 `src/local_service/`）。
   - **配置覆盖优先级**：服务运行时统一遵循 `CLI 参数 > 环境变量（VF_* 回退 RK_*） > config.json（vf_service 回退 rk_wcfr） > 默认值`。
   - **通用帧源接口拆分**：将枚举能力从 `ICameraSource` 剥离至独立 `ICameraEnumerator`，使 `VideoFileSource` / `RtspStreamSource` / `ImageSequenceSource` 无须空实现硬件枚举方法，且仅适用于本地服务与 CLI。
   - **活体检测策略**：默认设为独立准入评测门禁项（`M4-6`），许可/延迟/精度全过并获批准后再接入可选接口，不在默认路径强绑模型文件。
   - **后端注册表与核心数据布局**：`InferenceBackendRegistry` 居于 `ModelRegistry` 之下，不破坏既有 API；`FaceSearchLinearIndex` 维持 `assumeL2Normalized` 既有语义并替换 `entries()` 为 `ids()`/`rowData()`；`FaceDatabase` 载荷升版至 `RKFDBSER2` 记录 `updatedAtMs`；`handlePreviewJpg` 去掉重复白框共享 `EncodedPreviewCache`；`PUT /api/v1/camera/flip` 同步写盘且仅触发 `ChangeKind::Preview`。

---

## 9. 已拍板关键决策归档

以下核心边界已获用户明确拍板并锁定写入上文设计规范（与 §8 设计方默认决策协同约束后续实施手册）：

1. **去硬件命名边界（方案 A）**：内部代码、命名空间（`vf` 前缀）、内部宏与服务目录彻底脱 `rk` 中性化；保留 Android `applicationId`/包名、旧 `rk_wcfr` 配置目录只读回退、`RK_USE_*`/`RK_WCFR_*` 环境变量及 CMake 入参兼容桥。
2. **演进编排体例（方案 1）**：单册总手册按 `M1 → M2 → M3 → M4` 推进，先落地中性化与后端解耦再开展提速与泛用拓展，避免先开发后大改名的二次返工。
3. **`M4-2` `--host <addr>` 安全边界（决策 `1B`）**：允许通过 `--host` 放开局域网/非回环监听，但**非回环绑定必须强制配置非空 Bearer Token 否则拒绝启动**，并同步更新 `docs/security/auth-model.md`、Host/Origin 校验与 `PATCH` CSRF 防护。
4. **`M4-5` Android 后台采集与隐藏预览（决策 `2A` + 遮蔽识别结果文字）**：采用前台 `LifecycleService` + `FOREGROUND_SERVICE_CAMERA` 实现退后台/熄屏真后台持续采集、识别与推流；开启隐藏预览时关闭预览画面渲染并**同步遮蔽识别结果文字**（仅保持状态指示与 RTMP 叠加输出）。
5. **`M4-3` 图库 CRUD 跨端范围与 Web 路由（决策 `3A-2` + `3B-1`）**：服务端/Web 之外同步补齐 Android `AndroidEnrollmentRepository.renameUserId`（严格按新 AAD 解密重加密迁移模板与 `PersonDisplayNameStore`）；Web 侧栏新增独立「人员库（`#/persons`）」懒加载页面，与「人脸结果（`#/faces`）」物理隔离。
