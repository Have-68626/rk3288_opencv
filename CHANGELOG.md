<!-- DOCSYNC_DOC
type=reference
status=living
as_of=2026-12-04
-->

# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

> **关于版本号重置的说明 (Version Reset Notice)**
> 在项目早期的探索与架构验证阶段，曾短暂使用过 `1.x` 和 `2.0.0-rcX` 序列的版本号。随着 Windows 端向 Web SPA 架构（React + Vite + 本地 HTTP 服务）的全面迁移，以及 Android
与 Native 核心层的彻底重构，项目进入了实质性的 Beta 测试阶段。为了准确反映项目当前的成熟度与演进主线，版本号已从 `v0.1beta0` 开始重新校准，并统一收敛了全端的版本口径。

## [Unreleased]

> **本节按主题归纳 2026-07-22 之后的变更**（该区间共 160 个提交，逐条明细见 `git log`）。

### Changed — Windows profile ABI 命名（2026-12，PR #501）

- `currentAbiString()` 的 Windows 返回值从 `windows-x64` 改为 `x86_64`，与 Linux/macOS 的 uname 口径一致。既有 profile 目录或 manifest 若仍使用 `windows-x64`，需重命名/更新后再加载，否则会因 ABI 不匹配而失败（失败信息会给出期望 ABI）。

### Added / Changed — Linux 子系统恢复（2026-10 至 2026-11，PR #499）

- **开发目标**：Linux 重新纳入开发目标（x86_64 原生验收，ARM 只做交叉编译）；`unit-tests` 移除 job 级 `continue-on-error`，恢复阻断。
- **CI**：新增 `linux` / `linux-build-test`（源码构建 OpenCV 4.10，构建 6 个目标并运行 CTest）与 `linux-arm-cross`（armhf / aarch64 矩阵，只编不跑，job 级非阻断）。两者当前**均非必需检查**。
- **Linux 运行时服务初版**：平台层（`rk_win::platform` / `rk_win::net`）、V4L2 相机适配、XDG 配置与 0600 密钥、OpenSSL AES-256-GCM、libcurl 上报、`linux_local_service` 入口与 systemd 示例；冒烟用例（启动 → 健康接口 200 → SIGTERM 退出码 0）接入 CTest。
- **安全修复**：跨平台固定向量回归暴露 Windows 旧实现未把 AAD 计入 GCM tag；已改为 `pbAuthData/cbAuthData` 正确绑定。配置与人脸库读取时先按原 AAD、失败再按空 AAD 回退以兼容旧密文，下次保存以新语义重写。
- **边界**：真实 V4L2 摄像头、ARM 上运行服务、systemd 实机部署均未验收；ARM 交叉构建不包含 `linux_local_service`。

### Changed — 构建统筹与测试契约（2026-11，PR #498）

- 构建统筹 B01–B07：固定构建配置、独占产品装配、资源预算与串行互斥、CI 结果记录口径；新增 `scripts/run-builds.py` 与[CI 本地映射](docs/guides/ci-local-mapping.md)。

### Changed — 治理与入口文档（2026-10，PR #495–#497）

- PR #495：2026-10 治理轮次与决策落地（身份三次确认 / FREG2 / INT8 契约）。
- PR #496：PR #495 全量审计的 62 项整改，含同空间数据库锁修复。
- PR #497：重整项目入口文档与 AI 协作指南。

### Added — Android 注册与实时识别闭环（2026-09，任务 11–19）

- **实时管线**：`RealtimeFacePipeline` 统一实时路径，Android 迁移至该管线（任务 11/12）
- **JNI 桥接**：`NativeFaceBridge` 及逐帧注册 API，打通注册闭环（任务 13、开箱即用）
- **注册会话**：`EnrollmentSession` 八样本注册会话（任务 17）
- **加密人员仓库**：`AndroidEnrollmentRepository`，注册表落盘崩溃安全与 `.bak` 恢复
- **显示名加密**：显示名由明文 SharedPreferences 改为 KeyStore AES-GCM 加密存储（独立密钥与 AAD 域，与模板互不可换用）；采集期仅存内存、注册成功后才落盘（取消/失败无残留），含一次性明文迁移与孤儿清理
- **模型管理**：Android 模型管理器与 SAF 导入（任务 14），APK 不内置模型
- **UI 接线**：状态区、注册与人员管理界面接线；状态区增加模型来源与加速契约展示（任务 15/18）
- **识别结果**：JSON 增 `personId` / `displayName`（任务 18）
- **检测关键点**：透传至统一框结构，支撑注册采集对齐

### Fixed — 稳定性与并发（2026-09，三轮审查）

- **轨迹身份**：图库/身份变更时精准撤销，删除人员后不再输出 `VERIFIED`；未确认轨迹不输出
- **模型回滚**：同名覆盖失败回滚旧模型、切换失败保留旧配置；回滚改 intent-first 意图标记，失败文案按落盘状态如实上报；主线程改读状态快照
- **注册**：重复注册检查失败即阻止注册
- **引擎发布**：发布路径最终校验与事件发射同门原子化
- **帧输入**：帧回调捕获 epoch 阻断旧帧，代次门改 `AtomicLong`
- **坐标变换**：修正 `mapRect` 半开区间导致的 1px 偏移

### Added / Changed — 文档治理（2026-09）

- **文档规范**：新增 `docs/DOC_STANDARD.md` —— 元数据块（`type`/`status`/`as_of`）、放置规则、单一事实源、引用纪律
- **门禁修复**：`git log --merges` 基准在 squash-merge 仓库中冻结 31 天，产生 45 个假阳性 high 缺陷；改用「最近一次代码变更」基准，`version` 降为 low（复核清单）
- **门禁新增**：`doc-meta`（元数据块合法性）与 `doc-index`（索引完整性）两条阻断规则；`refpath`（路径存在性）与 `format`（全角字符）为提示级
- **关闭后门**：豁免由「文档放在哪个目录」改为「文档自述的 `status`」——挪进 `docs/research/` 不再能免检
- **元数据迁移**：全部 67 份项目文档补齐 `DOCSYNC_DOC` 块
- **目录重构**：`docs/superpowers/{plans,specs}` → `docs/plans`、`docs/specs`；新增 `docs/guides/`；6 份根级审计快照归档至 `docs/audits/archive/`
- **内容更正**：README 的 Gradle 版本与 CI 描述、`docs/index.md` 的路径与收录、`cpp-engine.md` 的行号引用等 10 处过期内容；测试框架口径由 4 处 3 种收敛为单一权威表；架构契约表述由「项目遵循」更正为「目标契约，5/5 待修复」
- **审计报告**：`docs/audits/archive/2026-09-15-documentation-audit.md`

### Added — 工程与流程（2026-09）

- **回归脚本**：`scripts/run-android-face-regression.ps1`（任务 19）
- **loop 脚手架**：根目录 5 份未定制模板填充为项目实际内容
- **.gitignore**：补充 OS/编辑器、Python venv、前端产物与备份文件规则
- **CI**：workflow Action SHA 锁定与安全治理门禁；`docs-audit` 测试步骤改用 glob（此前 docs-only PR 上两个测试文件均不执行）

### Added
- **架构契约**: ARCHITECTURE.md — 5 条跨子系统规则 (RAII/纯函数管线/原子提交/错误通道/接口隔离) (#444)
- **RAII 封装**: ScopedWindowLock / ScopedBitmapLock — 消除 native-lib.cpp 裸 lock/unlock (#444)
- **JNI 回调节流器**: JniCallbackThrottle — 4 事件独立节流 (#444)
- **JNI 方法注册表**: JniMethodRegistry — 基于 EndpointRegistry 模式 (#444)
- **JNI 函数拆分**: native-lib.cpp 851→118 行，按领域拆分至 jni/ 目录 (#444)
- **Web 单元测试**: Vitest 基础设施（API 边界测试 + 状态迁移测试，3 tests）(#444)
- **CMake 模块化**: 5 模块文件（opencv/core/face_infer/android/windows），主文件 1000→333 行 (#444)
- **C++ 编译器契约**: -fno-exceptions -fno-rtti -fvisibility=hidden (rk_core target) (#444)
- **GitHub 扫描审计**: GITHUB_SCAN_AUDIT.md (#446)
- **治理验证报告**: GOVERNANCE_VERIFICATION.md (#446)
- **README 全面修订**: 反映三层重构 + Batch 1-5 + 架构治理 (#447)

### Changed
- **native-lib.cpp**: 精简重构（851→118 行），JNI 函数拆分至 jni/ 目录 (#444)
- **CMakeLists.txt**: 模块化拆分（1000→333 行），5 模块文件 (#444)
- **MainActivity.java**: 移除 INI 读写代码（-230 行），SharedPreferences 单源 (#444)
- **FlipSwitch.tsx**: 使用语义化 `<label>` + `React.useId()` 提升可访问性 (#441)
- **README.md**: 全面更新（235→130 行，-45%），新增架构契约章节 (#447)

### Fixed
- **JniCallbackThrottle**: time_point::min() → time_point{}（避免 signed overflow UB）(#445)
- **cmake/core.cmake**: rk_core INTERFACE 库移除无效 PRIVATE compile_options (#445)
- **windows.cmake**: 移除 test_endpoint_registry.cpp 重复源文件 (#445)
- **SettingsPage.tsx**: 修复 smart quotes 语法错误 (#441)
- **activity_log_detail.xml**: 修复 android:padding 复合值兼容性 (#441)

### Security
- **架构契约 #1**: RAII 资源封装消除裸 lock/unlock 资源泄漏风险
- **架构契约 #5**: 接口隔离 + -fvisibility=hidden 减少符号攻击面
- **Docs**: 修复 INT8 量化文档中 Google Test 引用错误（项目使用自定义 bool 函数，非 Google Test），更新校准图片说明为实际使用的 `deps/WIDER_train/`（`5dd5cbf`）
- **HttpFacesServer**: SseSession::writeFrame 缺 pipe 空指针检查，修复空转泄漏（`454a7e0`）
- **HttpFacesServer**: buildJpegWithOverlay 直接修改 rs.bgr → 多线程数据竞争，改用 clone() 隔离副本（`7c4a04b`）
- **HttpFacesServer**: StreamSession 指针转型未定义行为 — 构造函数注入 server 替换 reinterpret_cast（`68f6cfd`）
- **HttpFacesServer**: SseSession 静态变量（lastSeq/lastKeep）改为成员变量，修复多连接帧同步异常（`8c824bc`）
- **HttpFacesServer**: `escapeJsonString` 补全控制字符转义（`\b`/`\f`/`\n`/`\r`/`\t`/`\uXXXX`）（`4a13def`）
- **HttpFacesServer**: `onCameras` 改为 JsonValue 树构建，补全安全响应头（`4a13def`）
- **HttpFacesServer**: 新增 SocketGuard RAII 封装，消除 9 处手动 closesocket（`b83545a`）
- **HttpFacesServer**: `onSettings` 改用 parseJson+jsonOk，消除手工 JSON 拼接（`b83545a`）
- **HttpFacesServer**: `onModels` 移除 configuredPath/resolvedPath 路径泄露（`b83545a`）
- **HttpFacesServer**: 8 处魔法数字提取为命名常量（`acd6f93`）
- **HttpFacesServer**: MjpegSession 无 OpenCV 时返回 false 终止流（`acd6f93`）
- **HttpFacesServer**: `readFileBinary` 改用 seekg+read 取代 ostringstream（`acd6f93`）
- **All**: 5 项 Round 2 Code Review 问题修复（`c4724e6`）:
  - `native-lib.cpp` 重复 `JNIEXPORT jboolean JNICALL`（CR-06 ✅）
  - `Engine.cpp` bioAuth 初始化失败后 `return false`（CR-04 ✅）
  - `NativeBridge.java` 删除无实现声明 `nativeInitFile`（CR-08 ✅）
  - 新增 `ErrorBoundary.tsx` Web SPA 全局错误边界（CR-13 ✅）
  - `test_int8_quantization.cpp` 增强测试有效性
- **Round 2 剩余修复（工作区未提交）**:
  - `native-lib.cpp` 添加 `g_activityMutex` 保护全局 JNI 引用（CR-09 ✅）
  - `native-lib.cpp` `sendRecognitionResult` 添加 ExceptionCheck（CR-07 ✅）
  - `Engine.cpp` 移除 `const_cast`，NV21 → BGR 改用本地副本（CR-03 ✅）
  - `Engine.cpp` `thread_local cv::Mat` 改为局部变量（CR-05 ✅）
  - Web 前端 HTTP 封装（历史路径 web/http.ts，现为 `web/src/app/api/http.ts`）缓存命中/API 响应添加 `isValidEnvelope` 运行时校验（CR-10/CR-11 ✅）
  - Web 前端状态仓库（历史路径 web/AppStore.tsx，现为 `web/src/app/state/AppStore.tsx`）`patch: unknown` 改为 `patch: Partial<ServerSettingsDoc>`（CR-12 ✅）

### Refactored
- **HttpFacesServer**: 端点注册表 + 流式会话抽象，`handleApi()` 从 348 行缩减至 24 行，总计 -343 行（`3c576bc`）

### Added
- **Documentation**: 新增 `DEVELOP.md` 附录 A "代码速查"，整合原 `CODE_WIKI.md` 的关键类与函数参考。

### Changed
- **Documentation**: 精简 `README.md`，删除与 `DEVELOP.md`/`CREDITS.md` 重复的项目结构和依赖列表，改为交叉引用。
- **Documentation**: 在 `README.md` 新增 `🔧 脚本工具` 章节，为 `scripts/` 目录下的工具脚本添加显式引用说明。

### Removed
- **Documentation**: 删除冗余文档文件：
  - `CODE_WIKI.md`（内容已合并至 `DEVELOP.md` 附录 A）
  - `Model_Inventory.md`（内容已合并至 `CREDITS.md` 模型台账部分）
  - `win_cmake.txt` / `win_cmake2.txt`（CMake 代码已整合至 `CMakeLists.txt`）
  - `test_json.sh`（临时测试脚本）
  - docs/芯片调度优化与架构分析报告.md（学术论文，与项目无关；历史路径，已删除）
  - docs/ARM 平台加速方案与 OpenCV.md（与 `acceleration_study.md` 重复；历史路径，已删除）
  - docs/refactor-insights-audit-2026-05-16.md（临时审计产物；历史路径，已删除）
  - docs/perf/stutter-investigation-report.md（临时调试产物；历史路径，已删除）
  - `docs/documents/` 目录（重构洞察笔记，已归档）
  - `docs/superpowers/plans/` 目录（AI Agent 执行计划，已归档）

### Code Review (2026-06-23, Round 14) — 全部未决问题
> 第 14 轮审查覆盖最后 13 个未审文件，累计覆盖率达 100%。发现 2 项新问题。

#### ✅ 已修复确认
> Round 1-8 发现的 132 项问题已全部修复。Round 9-14 发现 22 项新问题，见下方 🔴 未决问题。
| # | 问题 | 修复 commit(s) | 所属轮次 |
|---|------|---------------|---------|
| CR-01 | `escapeJsonString` 控制字符未转义 | `4a13def` | R1 |
| CR-02 | `onCameras` 手工拼接 JSON 缺安全头 | `4a13def` | R1 |
| HR-01 | 无 RAII socket 封装 | `b83545a` | R1 |
| HR-02 | `onSettings` 手工拼接 JSON | `b83545a` | R1 |
| HR-03 | `onModels` 文件路径泄露 | `b83545a` | R1 |
| MR-01 | 8 处魔法数字 | `acd6f93` | R1 |
| MR-02 | MjpegSession 空转循环 | `acd6f93` | R1 |
| MR-03 | `readFileBinary` 低效实现 | `acd6f93` | R1 |
| CR-04 | bioAuth 初始化失败后未 `return false` | `c4724e6` | R2 |
| CR-06 | 重复 JNIEXPORT 声明 | `c4724e6` | R2 |
| CR-08 | NativeBridge 无实现声明 | `c4724e6` | R2 |
| CR-13 | Web 全局缺 Error Boundary | `c4724e6` | R2 |
| CR-03 | `const_cast` 绕过 NV21 常量性 | `337c58b` | R2 |
| CR-05 | `thread_local cv::Mat` 残留旧状态 | `337c58b` | R2 |
| CR-07 | `sendRecognitionResult` 缺 ExceptionCheck | `337c58b` | R2 |
| CR-09 | `g_activity` 数据竞争 | `337c58b` | R2 |
| CR-10 | Web 缓存无运行时校验 | `337c58b` | R2 |
| CR-11 | Web API 响应无 envelope 校验 | `337c58b` | R2 |
| CR-12 | `updateServerSettings` 参数 `unknown` | `337c58b` | R2 |
| CR-15 | test_video_manager 死代码未注册 | `96703eb` | R3 |
| CR-16 | 测试套件重复注册 | `96703eb` | R3 |
| CR-14 | INT8 测试 blob 名错误 | `96703eb` + `c4724e6` | R3 |
| CR-17 | FramePipeline 88 个缺失闭合大括号 | `436e068` | R3 |
| CR-18 | FramePipeline 未声明 `prevDesired` | `436e068` | R3 |
| CR-19 | FramePipeline 未声明 `d`/`f` | `436e068` | R3 |
| CR-20 | FramePipeline 未定义 `openOnce()` | `436e068` | R3 |
| CR-21 | `tryGetRenderState` 无锁 | `436e068` + `cffa4e3` | R3 |
| CR-22 | `snapshotFaces` 无锁 | `436e068` + `cffa4e3` | R3 |
| CR-23 | `waitFacesSeqChanged` 从不等待 | `436e068` + `cffa4e3` | R3 |
| HR-04 | `updateInferenceThrottle` 覆盖两套节流 | `740401f` | R3 |
| HR-05 | `fprintf` 热路径阻塞 IO | `ba1ac45` + `740401f` | R3 |
| HR-06 | 百分位 `v[-1]` 越界 | `ba1ac45` | R3 |
| HR-07 | `processFrame` 误导性可变引用 | `ba1ac45` + `740401f` | R3 |
| HR-20 | `render_.status` 字符串赋值无锁 | `436e068` + `cffa4e3` | R3 |
| MR-04 | 旋转尺寸检查逻辑修正 | `ba1ac45` | R3 |

#### 🔴 未决问题（Round 9-14 — 22 项）

##### CRITICAL
| # | 模块 | 文件 | 问题 | 状态 |
|---|------|------|------|------|
| CR-52 | 推理管线 | `FaceInferStages.cpp:426` | `loadGallery` 中 4 个 `static` 缓存变量（`s_lastDir`/`s_lastMtime`/`s_cachedEntries`/`s_cachedWarnings`）无同步 → 并发 UB | 🔴 Open |

##### HIGH
| # | 模块 | 文件 | 问题 | 状态 |
|---|------|------|------|------|
| HR-82 | Web | `PreviewPage.tsx:151` | MJPEG 预览 URL 硬编码 `/api/v1/preview.mjpeg`，未使用 `VITE_API_BASE` | 🔴 Open |
| HR-83 | 推理管线 | `FaceInferStages.cpp:220` | `detectFaces` 每帧通过 `createDetector()` 新建检测器 → 无缓存，反复文件 IO | 🔴 Open |
| HR-84 | 推理管线 | `FaceInferStages.cpp:396` | `computeEmbedding` 每帧创建 `ArcFaceEmbedder` 栈对象 → 反复初始化 | 🔴 Open |
| HR-85 | 嵌入计算 | `ArcFaceEmbedder.cpp:72,101` | OpenCV DNN 与 Qualcomm 后端初始化代码 30 行逐字重复 | 🔴 Open |
| HR-87 | 接口定义 | `IRecognizer.h:14` | 使用 `cv::Mat&` 参数但未包含 OpenCV 头文件或前向声明，编译依赖于包含顺序 | 🔴 Open |

##### MEDIUM
| # | 模块 | 文件 | 问题 | 状态 |
|---|------|------|------|------|
| MR-49 | JNI | `native-lib.cpp:272` | `nativeInit` 中 `GetStringUTFChars` 调用无 `ExceptionCheck` 保护 | 🔴 Open |
| MR-50 | 测试 | `tests/cpp/test_resource_cleanup.cpp` | 3 个测试函数未注册到任何 `*_main.cpp` 测试套件 → 死代码 | 🔴 Open |
| MR-51 | 推理管线 | `FaceInferStages.cpp:178` | `makeFakeEmbedding512ForTest` 公开测试方法在生产代码中 | 🔴 Open |
| MR-52 | 人脸搜索 | `FaceSearch.cpp:113` | 硬编码魔数 `10000` 作为最大检索条目 | 🔴 Open |
| MR-53 | 配置 | `WinConfig.cpp:55,66` | `readIniU64`/`readIniDouble` 中 `catch(...)` 静默吞异常，无日志 | 🔴 Open |
| MR-54 | 配置 | `WinConfig.cpp:24` | `readIniW` 固定 4096 字节缓冲区，长 INI 值静默截断 | 🔴 Open |
| MR-55 | 日志 | 3 个日志器 | JSONL 写后无 `flush()`，崩溃时丢失最后一条记录 | 🔴 Open |
| MR-56 | Windows | `DnnSsdFaceDetector.cpp:63` | `Impl*` 使用原始 `new`/`delete`，应改为 `std::unique_ptr` | 🔴 Open |
| MR-57 | Windows | `FacesJson.cpp:85,88,115` | `%g` 格式化可输出 `NaN`/`Inf` 到 JSON 中（同 HR-80） | 🔴 Open |
| MR-58 | Windows | `HttpFacesPoster.cpp:67` | C 风格转型 `(LPVOID)body.data()`，建议 `reinterpret_cast` | 🔴 Open |
| MR-59 | CLI | `main.cpp:489-543` | `loadGalleryDir` 与 `FaceInferStages.cpp:92-146` 逐字重复 55 行 | 🔴 Open |
| MR-60 | CLI | `main.cpp:561-568` | `percentileNearestRank` 与 `D3D11Renderer.cpp:84-92` 重复 | 🔴 Open |
| MR-61 | CLI | `main.cpp:1279` | `catch(...)` 中 `cameraId` 解析失败未记录原始输入值 | 🔴 Open |
| MR-62 | 推理管线 | `FaceInferencePipeline.cpp:71,85` | `errorCodeForStage` 函数在 `#if RK_CPP_HAS_OPENCV` 分支中重复定义 15 行 | 🔴 Open |
| MR-63 | Windows | `AbcTestRunner.cpp:44` | 原始 WinSock socket 无 RAII 封装，多返回路径可能遗漏 `closesocket` | 🔴 Open |
#### Findings Lifecycle Rules
- **🟡 Stale** — 已知但不紧急 | **🟡 Monitoring** — 持续观察
- **⏸️ Deferred** — 推迟评估

### Archived
- **Technical Plans**: 以下 AI Agent 执行计划已归档至本 CHANGELOG：

#### 检测/识别节流拆分与画框稳定性方案

**目标**：解决检测与识别共用节流参数导致的画框不稳定问题

**核心改动**：
- **A) 节流参数拆分**：新增 `DetectionThrottle` + `RecognitionThrottle` 两套独立参数
  - 检测节流：min=80ms、max=500ms
  - 识别节流：min=80ms、max=2000ms
- **B) 画框稳定性**：跳过推理的帧仍绘制"最近一次的稳定框/轨迹"
- **C) BioAuth 改造**：支持"只检测不识别"模式

**涉及文件**：`InferenceThrottle.h`、`Engine.cpp`、`BioAuth.cpp`、`NativeBridge.java`、`native-lib.cpp`、UI 布局与配置

#### Auto 推理节流日志方案

**目标**：在 Auto 推理节流模式下记录运行状态日志

**核心改动**：
- **变化日志**：每次 effective interval 变化时记录（包含 from/to、CPU/LAT/FPS）
- **心跳日志**：Auto 模式运行时每 30 秒记录一次当前状态
- 日志写入 `AppLog`，关键字 `inferenceAutoTune`

**涉及文件**：`MainActivity.java`

#### docs/ 目录审计计划

**执行结果**：删除 6 个冗余文档，保留核心目录（`bsp/`、`windows-web-spa/`、`runbooks/`、`feasibility/`）

## [0.1.1-beta.1] - 2026-04-16

### Added
- **Build System**: 向 Windows / CLI 的 CMake 构建链路中注入了 `BUILD_ID` 宏，使得二进制产物、评估工具（`win_face_eval_cli` / `inference_bench_cli`）以及应用启动日志都能输出一致的版本号。
- **Documentation**: 在 `CREDITS.md` 中新增了完整的**模型台账 (Model Inventory)**，明确了 OpenCV DNN 模型和 LBP 级联分类器的来源、部署路径与开源许可证。

### Changed
- **Versioning**: 升级全端版本号至 `v0.1beta1` (Android `versionCode 3`)，彻底消除 Android 构建、CMake 产物与文档之间的版本漂移。
- **Documentation**: 全面校准 `DEVELOP.md`，更新了包含 `web/` 的最新目录结构与前端技术栈（React 18 + AntD 5）。
- **Configuration**: 明确 `%APPDATA%\rk_wcfr\config.json` 为 Windows 端配置的唯一事实来源 (Source of Truth)，并在旧版 `config/windows_camera_face_recognition.ini` 中添加了废弃/迁移警告及模型下载指引。

### Documented
- **README 待办（完成项 37–38）**：从 `README.md` 清理迁移至此处归档。
  - 37. **[P0] 文档全量校准：修订 README/CHANGELOG/DEVELOP/CREDITS 与 `docs/`，确保与当前项目一致**（更新目录树、补齐模型台账、校准配置指引）
  - 38. **[P0] 版本号升级到 `v0.1beta1`：统一代码/构建/文档口径**（Windows/CLI 增加 BUILD_ID 宏注入并打印，Android versionCode 升级）

## [0.1.0-beta.0] - 2026-04-15

### Added
- **Documentation**: 全面重构 `DEVELOP.md`，采用标准化 Markdown、中英双语术语与工程化改进。
- **Examples**: 新增 `docs/examples/` 目录，包含 RK3288 平台的 8 个可编译 C++ 示例：
  - `01_v4l2_capture.cpp`: 直接使用 V4L2 + MMAP 采集摄像头。
  - `02_rkmpp_decode.cpp`: 使用 Rockchip MPP 硬件解码。
  - `03_rknn_inference.cpp`: 使用 RKNN API 进行 NPU 推理。
  - `04_drm_kms_display.cpp`: 使用 DRM/KMS + 双缓冲直接渲染。
  - `05_opencv_rknn_bridge.cpp`: OpenCV 预处理桥接 RKNN。
  - `06_integration_demo.cpp`: 集成 V4L2、RKNN 与显示逻辑的综合示例。
  - `07_camerax_jni_bridge.java`: Android CameraX 与 JNI 桥接实现零拷贝预览。
  - `07_jni_yuv_processor.cpp`: Native C++ 处理 CameraX YUV 流。
- **Architecture**: 在 `DEVELOP.md` 中新增混合架构 (CameraX + Native) 章节。
- **Checklists**: 新增验收清单 docs/checklist/acceptance.md（历史路径，已于后续清理中移除），涵盖开发、测试与发布阶段验收清单。
- **Quick Start**: 在 `DEVELOP.md` 中新增快速开始脚本指南与依赖矩阵。

### Removed
- **Legacy SDK**: 移除 `ColorOsSdkBridge`、`PlayIntegrityChecker`、`GmsDetector`、`PrivilegedCommandGate` 与 `DevicePolicy`，消除无效依赖。
- **Security**: 移除 `SecurityEventLogger` 作为 SDK 清理的一部分。

### Changed
- **Device Profiling**: 简化 `DeviceProfile`，聚焦于硬件数据采集（Build info、Memory/Storage）。
- **Documentation**: 在 `DEVELOP.md` 第 4.6 节新增简化版设备画像任务（待实现）。
- **Structure**: 重构 `DEVELOP.md` 为"概述 → 环境 → 核心开发 → 高级/排障"结构。
- **Content**: 扩展 V4L2、MPP、RKNN 与 DRM/KMS 的技术细节。
- **Style**: 强制执行严格 Markdown 标准与中英双语术语。
- **日志目录**: 错误日志目录统一为 `ErrorLog/`（区分大小写），不再兼容 `errorlog/`。

### Documented
- **Roadmap**: 将 `README.md` 中已完成的待办项迁移到 `CHANGELOG.md` 以保持可追溯性。
- **README 待办（完成项 1–15）**：从 `README.md` 清理迁移至此处归档（README 仅保留未完成待办 16+）。
  - 1. **[P0] 非 RK3288 设备：高分辨率/高帧率输入的稳定性与兼容性治理**（输入端强制 ≤1080p@60fps；超规格自动降档/拒绝并提示）
  - 2. **[P0] 外部帧输入性能优化（JNI 拷贝与 YUV 转换）**（降低拷贝与转换开销；推理前统一缩放到工作分辨率）
  - 3. **[P0] Mock（文件/URL）模式：大文件/高分辨率的 ANR 与卡顿治理**（初始化后台化+可取消；超规格降档/拒绝）
  - 4. **[P0] 识别事件面板无输出：打通 Native 事件→UI 列表的闭环**（补齐回调链路并做节流）
  - 5. **[P0] 屏幕旋转后预览未回正：旋转元数据与画面布局的稳定性修复**（rotationDegrees 口径统一+配置变更后重绑）
  - 6. **[P0] 人脸识别链路"检测驱动识别"**（仅对检测到的 ROI 识别；预留策略开关）
  - 7. **[P0] 预览叠加人脸框**（渲染帧绘制人脸框，主脸高亮）
  - 8. **[P0] 预览输出上限与低开销渲染**（Surface 渲染替代 Bitmap 高频刷新；输入端仍强制 ≤1080p60）
  - 9. **[P1] 输入源"预检 + 自动降档"策略（相机/文件统一）**（开始监控前预检并记录结果）
  - 10. **[P1] App 内日志查看能力增强**（突破 100KB 限制；支持抓取/展示 logcat）
  - 11. **[P1] 稳定性回归与问题收敛（ErrorLog 证据链）**（一键导出日志+logcat+设备信息+预检结果）
  - 12. **[P1] 悬浮窗开关状态与实际悬浮窗不同步**（以服务真实运行状态回填 UI，支持回前台自动校准）
  - 13. **[P1] 新增"退出"按钮**（停止监控/释放资源/停止悬浮窗并移除任务栈）
  - 14. **[P1] 日志详情页筛选**（支持正则与快捷筛选并高亮）
  - 15. **[P1] 日志删除与保留策略可配置**（手动删除 + 自动清理保留 1/7/14/30 天）
- **README 待办（完成项 16–34）**：从 `README.md` 清理迁移至此处归档（README 仅保留未完成待办 35+）。
  - 16. **[P0] 多人脸检测与识别**（多目标稳定输出与策略化节流）
  - 17. **[P1] 预览渲染降开销**（减少颜色转换/拷贝；Surface/Bitmap 回退）
  - 18. **[P1] CameraX 分辨率选择迁移**（`ResolutionSelector`/回退规则）
  - 19. **[P1] 图像分析背压与格式策略校准**（keep-latest；保持 YUV 输出）
  - 20. **[P1] 外部帧 JNI 提速（libyuv）**（YUV 打包/转换替换 OpenCV 关键路径）
  - 21. **[P1] Mock 初始化可取消**（取消可中断 native 阻塞；超时/降级）
  - 22. **[P1] 悬浮窗 Service 稳定性增强**（前台服务模式 + 通知关闭入口）
  - 23. **[P1] logcat 采集能力校准**（范围提示；失败降级；导出脱敏）
  - 24. **[P1] "退出"语义补强**（安全退出/强退二级选项与解释）
  - 25. **[P1] 日志筛选性能优化**（流式/分页；超时/长度保护）
  - 26. **[P0] 镜像/翻转语义统一**（flipX/flipY；端到端一致；可持久化）
  - 27. **[P0] Mock 文件加载大文件优化**（少拷贝；进度与可取消）
  - 28. **[P1] 日志选择器全选/反选与误触优化**（顶栏操作；扩大勾选热区）
  - 29. **[P1] 日志详情页交互修复**（看末尾/加载更多/看全部语义与反馈）
  - 30. **[P1] 日志筛选交互升级**（输入即筛选；右侧叉叉清空）
  - 31. **[P1] 日志可读性增强**（行号显示；详情页直接删除）
  - 32. **[P0] 热重启入口与黑屏恢复**（渲染停滞检测；Surface 重建；Bitmap 回退）
  - 33. **[P1] 识别事件面板覆盖式叠加**（HUD；不挤压预览）
  - 34. **[P1] 自动模式 UI 解释与展示**（灰显方案；展示当前生效方案与切换原因）
- **DEVELOP.md 修订记录**: 将 `DEVELOP.md` 末尾"修订记录"从开发设计书中移除，并迁移到此处归档。

| 日期 | 版本 | 修订来源 | 变更摘要 |
| :--- | :--- | :--- | :--- |
| 2026-03-03 | 2.0.0-rc1 | 项目初始化 | 建立基础开发指南、目录映射与核心模块说明 |
| 2026-03-22 | 2.0.0-rc2 | document-camera-face-research spec | 新增两大研究章节、图表索引、基准与脚本模板入口、风险清单与参考文献；调整章节编号以保持连续 |
| 2026-03-22 | 2.0.0-rc3 | 文档补齐 | 补充第三方库对比、Android 13+ 权限与后台限制、相机能力报告/拍照录像时序与格式、CameraService 重启检测；补齐人脸方案集成清单/PAD 指标/CI 门禁，并扩展参考文献与图表索引 |
| 2026-03-22 | 2.0.0-rc4 | 文档补齐 | 在第 5/6 章补充 Fotoapparat/CAMKit 对比；补齐 ML Kit/MediaPipe/ArcFace/Dlib/百度/优图 及 阿里/AWS/Azure 表格与集成模板；更新图表索引与参考文献编号 |
| 2026-03-22 | 2.0.0-rc5 | 文档补齐 | 5.3 增加广角/长焦/TOF/红外枚举方法与能力查询（闪光/对焦/曝光补偿等）；6.x 增加特征维度/模板大小/阈值/延迟对比表与逐方案集成模板；修正 ArcFace 表述并扩展参考文献与表索引 |
| 2026-03-22 | 2.0.0-rc6 | 文档补齐 | 6.5.1 补齐 AES-256-GCM+Keystore 关键代码模板与异常处理；6.6 补齐 Gradle7.5+NDK25 demo 构建脚本、JUnit+Robolectric 与 Espresso+MockCamera 模板、GitHub Actions 门禁（识别率≥97% 与 泄漏≤5MB）；更新表索引与参考文献 |
| 2026-03-22 | 2.0.0-rc7 | 文档补齐 | 6.5.1 增补 Java 版 AES/GCM/Keystore 示例（含 KeyStore/KeyGenerator/GCMParameterSpec）；6.6.3 增补 android-emulator-runner 模板以跑 connectedAndroidTest；更新参考文献与示例 build_id 口径 |
| 2026-03-23 | 2.0.0-rc8 | audit-camera-pipeline spec | 相机链路审计与最小修复：权限最小化、退后台释放与回前台恢复、拉帧背压与主线程卸载、Native 引擎线程 join；补齐审计报告与回归测试计划入口 |
| 2026-04-07 | 2.0.0-rc8 | fix-android-camera2-uvc-open-failure spec | 补充 Camera2/CameraX 采集方案复现/验收入口（Runbook 链接、自动/手动切换、热重启与已知限制）。 |

### Technical Highlights
- **Android Compatibility**: 支持 Android API 21–34；声明 camera/USB Host 为可选特性（`required=false`）；关键运行时权限缺失时进入 SAFE MODE；处理 Android 13+ 媒体权限与旧版 scoped-storage 差异。
- **Permissions**: 统一权限说明流程；处理"不再询问"引导至系统设置；权限缺失时阻塞监控启动与引擎初始化；区分 overlay 权限与运行时权限。
- **Logging & Export**: Session 日志命名（`rk3288_yyyyMMdd_HHmmss.log`）；Java+Native 双写；双路径持久化（internal + external）；按时间/数量清理；日志查看器与 ZIP 导出（CRC32 + `manifest.txt`）；敏感数据脱敏（`SensitiveDataUtil`）。
- **Camera Discovery**: 通过 `CameraManager.getCameraIdList()` 枚举摄像头；UI 切换配合 `SharedPreferences` 持久化；USB 热插拔刷新；Mock 源（系统摄像头返回 + 文件选择器）。
- **Overlay Metrics**: `StatusService` overlay 显示 FPS/CPU/MEM（500ms 刷新），仅在启用时请求 overlay 权限。
- **Debug Tooling**: 维护 Native CLI 入口（`main.cpp` / `rk3288_cli`），支持 cameraId 或文件输入，可选 cascadePath/storagePath。
- **Android Capture (Camera2/CameraX)**: 使用 Android 相机栈产生 `YUV_420_888` 帧并通过 JNI 推入 Native 层（含旋转/镜像归一化）；添加 watchdog 重试/退避与自动降级路径。
- **FFmpeg Mock & RTMP**: 支持 Mock URL (MP4/HLS/RTSP)；RTMP 推流入口；可选 `ffmpeg-kit.aar` 集成；循环播放（`-stream_loop -1`）；双 ABI（`arm64-v8a` + `armeabi-v7a`）策略。
- **UI Adaptation**: 竖屏/横屏双布局；基于 `onConfigurationChanged` 的旋转处理（无 Activity 重启）配合过渡动画；识别事件面板显示/隐藏配合 FAB 与持久化状态。
- **Stability & Performance**: 减少误导性的"SYSTEM NOT READY"日志；提升媒体布局适应性；启用 NEON 并减少 `Mat` 拷贝；容忍 CPU 采样中 `/proc/stat` 权限拒绝。

## [1.2.0] - 2026-02-09

### Added
- **System**: `PermissionStateMachine`，用于 Android 13+ 的健壮权限处理。
- **Logging**: `AppLog` / `FileLogSink` / `NativeLog` 双路径存储与自动回滚。
- **Monitoring**: `StatsRepository`，通过 `StatusService` 实现实时 FPS/CPU/MEM 监控。

### Changed
- **UI**: 改进 `LogViewerActivity`，支持导出与敏感数据脱敏。
- **Camera**: 动态摄像头发现与热插拔支持。

## [1.1.0] - 2026-02-09

### Added
- **Compatibility**: 优化 `AndroidManifest.xml` 以适配非工业 Android 设备。
- **Debug**: 修复 `main.cpp` CLI 构建问题。

### Fixed
- **Build**: 向 `main.cpp` 添加 `<string>` 头文件以修复编译错误。
