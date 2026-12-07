<!-- DOCSYNC_DOC
type=plan
status=snapshot
as_of=2026-12-07
-->

# 全仓技术债治理与架构重构实施计划（原子化执行 SOP 版）

> **基线与现状口径（三层对齐）**：
> 1. **初始盘点基线**：`25ed275`（PR #499 后 `master`）；原工作分支 `docs/linux-alignment-2026-11-06`（`2746896`）相对 `25ed275` 领先 **5** 笔提交（`ea362a0`、`0196736`、`ecd7292`、`20ea576`、`2746896`），已通过 PR #500 squash 合入 `origin/master`（`f94e67a`，故 `2746896` 非 `f94e67a` 祖先）。
> 2. **当前执行进度（PR #501 `feat/tech-debt-stage4-6` @ `74d1e67`（C1–C6 已提交））**：基于 `origin/master`（`f94e67a`）已在 PR #501 累计交付 **37** 笔提交——`Stage 1`（`a458f22`～`9ec850d`）、`Stage 2`（`44a02ec`～`eb4708a`）、`Stage 3 + SEC-15`（`e98bb70`、`617511a`）、`Stage 4`（`8d06dbd`～`1a54533`）、`Stage 5` 代码/脚本/部分 CI 门禁（`e0f6b86`～`d5ee945`）、`Stage 6`（`46760f2`～`7ed1297`）以及 PR 收口（`31197b4` 补 `win_face_database_perf` 链接并升级 `react-router-dom`、`80d2374`～`d3081b5` 的 RAII/JNI 门禁与 V4L2/ODR/JNI 异常修复）。C1–C6 收口修复已提交（`67839bf`～`74d1e67`）；**未完结边界为 `Task 5a` 实机 Linux/ARM 与 systemd 验收（缺硬件阻塞）、`linux`/`linux-arm-cross`/Web E2E 后续转正与 `§4` 长期跨子系统架构演进**。
> 3. **图谱与粒度声明**：`graphify-out/GRAPH_REPORT.md` 已随 `73ce658` 更新至 `96528dca`（较 `HEAD` 的增量变化仍须对照现行源码复核）。微任务粒度**默认 ≤ 5 个核心源码文件；跨域微任务在对应任务卡内显式列全 Allowlist 并注明理由**。
>
> **总体排期（并行轨道见 §2）**：`Stage 0 [已完成]` → `Stage 1 [已完成]` → `Stage 2 [已完成]` → `Stage 3 [已完成 + PR #501 漏洞补修]` → `Stage 4 [已完成 + PR #501 链接补修]` → `Stage 5 [代码/工具链/JNI+CLI 门禁已完成；Task 5a 实机未验收]` → `Stage 6 [已完成 + 文档收口]` → `§4（长期跨子系统架构演进，待单独立项）`。

> **2026-12-07 复核（归档时）**：PR #501 已 squash 合入 `master`，Stage 1–6 全部完成；`Task 5a` 实机验收仍缺硬件，`linux`/`linux-arm-cross` 必需化与 Web E2E 阻断转正未完成；`§4` 的 `P-ARCH-01/03/04` 已由 2026-12-05 计划的 `E1`–`E3`、`M1`/`M2` 系列落地。本计划自此转为 `status=snapshot` 并归档于 `docs/plans/archive/`。

---

## 0. 执行模型操作协议与硬性护栏（必读）

### 0.1 环境、Worktree 与标准构建命令速查

1. **Git Worktree 与脚本运行宿主约束**：
   - 本仓库若使用 Windows 创建的 worktree（其 `.git` 指针含 Windows 盘符路径 `D:/...`），**禁止在 WSL 内对 Windows worktree 直接运行 `git` 或 `scripts/check-raii-violations.py`**；所有 `git` 操作及 Python RAII 扫描均应在 **Windows PowerShell / Git Bash** 中执行（主仓库 `master` 可在对应宿主按需执行）。
   - Linux/WSL 编译仅用于 C++ 核心、CLI、`linux_local_service` 与交叉编译检查；操作构建前必须净化 `PATH`，防止 CMake 误抓 Windows Anaconda 包（如 OpenJPEG/tiff）。
2. **构建目录与多配置参数约束**：
   - 所有新 CMake 构建目录一律放在 `cache/builds/<name>`（或 `cmake --preset` 对应目录），**严禁在仓库根目录创建 `build/`**。
   - **VS2022 多配置生成器强制参数**：Windows 下使用 `Visual Studio 17 2022` 时，**必须先执行 configure 再 build**，`cmake --build` 须传 `--config Release`，`ctest` 须传 `-C Release`（单配置 Ninja 生成器可省略 `--config` / `-C`）。
3. **5 组权威验证命令（对齐 `docs/guides/build-and-test.md`，按宿主环境选用）**：

```powershell
# [1] C++ 核心无 OpenCV 快通道（PowerShell / Ninja 单配置）
cmake -S . -B cache/builds/core-tests -G Ninja -DRK_SKIP_OPENCV=ON -DRK_BUILD_CORE_UNIT_TESTS=ON
cmake --build cache/builds/core-tests --target core_unit_tests
ctest --test-dir cache/builds/core-tests -R '^core_unit_tests$' --output-on-failure

# [2] Windows 服务与选定 C++ 测试（PowerShell / VS2022 x64 多配置）
cmake -S . -B cache/builds/windows-tests -G 'Visual Studio 17 2022' -A x64 `
  -DOPENCV_ROOT='path/to/opencv' -DOPENCV_CONTRIB_ROOT='path/to/opencv_contrib'
cmake --build cache/builds/windows-tests --config Release --target core_unit_tests core_gtest_tests win_unit_tests face_infer_unit_tests vf_cli
ctest --test-dir cache/builds/windows-tests -C Release -R '^(core_unit_tests|core_gtest_tests|win_unit_tests|face_infer_unit_tests|engine_run_reentry_behavior)$' --output-on-failure
```

```bash
# [3] Linux (WSL2 Ubuntu 24.04 + GCC 13) 源码 OpenCV 全量构建与测试（按本机源码路径覆盖变量）
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
export OPENCV_ROOT="${OPENCV_ROOT:-$HOME/opencv/opencv-4.10.0}"
export OPENCV_CONTRIB_ROOT="${OPENCV_CONTRIB_ROOT:-$HOME/opencv/opencv_contrib-4.10.0}"
cmake --preset linux
cmake --build --preset linux -j "$(nproc)" --target core_unit_tests core_gtest_tests face_infer_unit_tests vf_cli linux_local_service
ctest --preset linux -R 'unit_tests|core_gtest_tests|engine_run_reentry_behavior|linux_service_smoke' --output-on-failure
```

```bash
# [4] Android 桩通道（PowerShell 将 ./gradlew 换为 .\gradlew.bat）
./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:assembleDebug :app:checkApkFaceModels :app:testDebugUnitTest :app:lintDebug

# [5] Web SPA、脚本回归与全量文档审计
pnpm -C web lint && pnpm -C web test && pnpm -C web build && pnpm -C web bundle:check
node --test tests/scripts/*.test.js
pytest tests/scripts/test_build_cmake_contract.py tests/scripts/test_raii_scanner.py
node scripts/docs-sync-audit.js
```

### 0.2 微任务执行闭环（每步必做）

1. **开工核对**：对照 `§3.0` 确认任务状态为**待执行**（禁止重复执行已完成卡片），读取该微任务的全部 Allowlist 文件后再修改，禁止凭记忆改代码。
2. **严格守边界**：每次只执行 **1 个原子微任务**，只编辑该微任务明确列出的 **允许修改文件白名单（Allowlist）**。
3. **修改后即验**：改完立即执行该微任务指定的编译与测试命令（**不得跳过**），记录真实退出码与关键计数。
4. **交付节奏**：每完成 1 个微任务即输出变更清单、验证输出和遵循 Conventional Commits（英文 type/scope + 中文描述，≤ 72 字符，无末尾句号）的建议提交信息；**等待用户明确确认后才执行 `git commit`**。

### 0.3 硬性禁令（Do-Not List）

- **严禁**为了“快速变绿”删除、注释或放宽已有测试断言，**严禁**私自添加 `GTEST_SKIP`、`@Ignore` 或 `continue-on-error: true`。
- **严禁**执行 `git add -A`、`git reset --hard` 或暂存/覆盖其他会话未提交文件，**严禁**把本地模型权重、构建缓存与临时测试报告纳入提交（`models/` 下 `manifest.json`/`LICENSE.txt`/`NOTICE.txt` 与 `cache/README.md` 为合法受跟踪文件，仅在明确任务要求时修改）。
- **严禁**未经用户明确授权执行 `git commit`、`git push` 或任何分支合并操作。
- **严禁**在任何仓库 `.md` 文档内写入本机绝对路径链接（如 `file://` 协议或盘符/WSL 绝对路径，必须使用仓库相对链接或反引号路径）。
- **严禁**在 `Stage 4–6` 期间私自引入新第三方依赖库、使用 C++20 语法（全仓固定 **C++17**）或提前重命名 `src/service/` 目录。

### 0.4 熔断与上报条件（Stop & Escalate）

1. **连续失败熔断**：同一个编译错误或测试失败连续尝试修复 **2 次** 仍未通过时，**立即停止编辑（禁止第 3 次盲试）**，原样报告失败命令、完整错误日志与已改动文件，等待人工指示。
2. **范围越界熔断**：若发现某个修改破坏了 Allowlist 之外超过 **3 个**文件，立即暂停并汇报受影响文件清单，不得擅自扩大修改面。

---

## 1. 问题存在性核实与修正矩阵

> 基线锚点均经 `25ed275` 核实；已完成项标明本地 `master` 闭环提交，待执行项保留当前 `HEAD` 精确位置。

| 编号 | 待治理问题 | 当前状态 | 实测存在性与代码锚点（基线 `25ed275` / 当前 `HEAD`） |
|---|---|---|---|
| `P-CPP-01` | `Engine` 死字段与失效 CLI 参数 | **已闭环（`a458f22`）** | 基线 `Engine.h` 零引用 `lastDetStartMs_`（:581）、`lastRecStartMs_`（:584）、只写 `maxFrames_`（:346, :595）、`Engine.cpp:735–743`（`continue` 在 `:742`）及 `main.cpp:1377–1393` 已治理；新增 `Engine::isInitialized()` |
| `P-CPP-02` | `renderResults()` 门内外双绘制与 1px 残影 | **已闭环（`bc9ac72`）** | 基线 `Engine.cpp:1537–1585` 双绘制已改为门外克隆、门内单次 `compositeFrame`；关联像素断言 `tests/cpp/test_engine.cpp:1712` 已强化 |
| `P-CPP-03` | `open/close` 族裸配对与 RAII 扫描扩展 | **已闭环（`132901b`, `2eaf992`）** | `PerfReporter.cpp`、`MppDecoder.cpp` 等迁至 `ScopedFile`/`ScopedFd` 静态工厂；`raii.py` 扩展支持 `.`/`->`/`::` 识别及 `FILE_HANDLE`/`POSIX_FD` 族 |
| `P-CPP-04` | `Engine` 初始化依赖与状态/错误通道契约 | **已闭环（`9ec850d`）** | 已新增 `AuthOutcome`、`Engine::Options`、C++17 `std::atomic_load`/`atomic_store` 原地免锁化 `getTrackViews()`，同步修正 `docs/architecture/ARCHITECTURE.md:110` |
| `P-CPP-05` | `NativeLog.cpp` POSIX/CRT `open/close` 裸配对 | **已闭环（`132901b`, `2eaf992`）** | `NativeLog.cpp` 已改为跨平台 `ScopedFd::open`（POSIX `::close` / Windows `::_close`） |
| `P-CPP-06` | 核心库 `std::cerr`/`std::cout` 绕过 `rklog` 与静默 `catch` | **已闭环（`1ba5d5b`）** | `VideoManager.cpp`（含 `:590, :874` 静默 catch）、`BioAuth.cpp`、`YoloFaceDetector.cpp`、`Engine.cpp` 非 CLI 日志已收敛至 `rklog` |
| `P-CPP-07` | CLI 入口膨胀与旧桌面渲染器注释耦合 | **已闭环（`3bf637b`, `15c448c`）** | `main.cpp` 已拆出 `cmd_analyze.cpp`、`cmd_face_infer.cpp`、`cmd_baseline.cpp`；`cmd_baseline.cpp:128–132` 原 `D3D11Renderer` 注释已同步清理；`inference_bench_cli.cpp` 暂维持现状 |
| `P-CPP-08` | `ResultPublisher` 墙钟回拨与首帧吞帧隐患 | **已闭环（`a4eee8e`）** | `ResultPublisher` 默认时钟已改 `steady_clock` 并配首帧布尔标记，兼容外部 `events[0].timestampMs` |
| `P-CPP-09` | `Engine::eventManager_` 为全仓零调用死组件 | **已闭环（`9ec850d`）** | 默认构造不再强制创建 `EventManager`（允许 `nullptr`），类本体与 `test_event_manager.cpp` 保留 |
| `P-CPP-10` | `FrameInputChannel` 缺少关闭唤醒机制 | **已闭环（`a4eee8e`）** | 已补 `close()`/`reopen()`/`cv_.notify_all()`，并补齐 `test_frame_input_channel.cpp` `waitPop`/`close` 用例 |
| `P-CPP-11` | `FaceSearch` 排序比较器违反严格弱序（UB） | **已闭环（`a4eee8e`）** | 已改为量化桶严格弱序并补充三元传递性边界单测 |
| `P-CPP-12` | `FaceInferencePipeline` Linux x86_64 ABI 错配 | **已闭环（`a4eee8e`）** | `currentAbiString()` 在 Linux `__x86_64__` 改为 `"x86_64"`，并已同步 `test_face_infer_pipeline.cpp` 与 `face_infer_unit_tests_main.cpp` |
| `P-CPP-13` | `Storage::ensureDirectory` 非 Windows 未捕获异常 | **已闭环（`a4eee8e`）** | 基线 `Storage.cpp:33` 单参 `create_directories(path) || exists(path)` 调用抛异常重载（libstdc++ 遇普通文件直抛 `filesystem_error`）且缺 `is_directory` 校验，已统一改用 `std::error_code` |
| `P-CPP-14` | 检测节流 `detThrottleMode_` 未接线（伪生效开关） | **已闭环（`a4eee8e`）** | 已接线并在跳过分支返回 `true` + `detectionRan=false`（避免 `processFrameRealtime` 的 `else` 分支 `currentTracks_.clear()`，基线 `:1238`），且已将反向守卫改写为行为断言 |
| `P-CPP-15` | `FaceSearch` ARMv7 NEON 路径高频退化标量 | **已闭环（`a4eee8e`）** | 已移除 16 字节对齐失败退化标量的限制 |
| `P-AND-01` | `MainActivity.java` 超级上帝类 | **已闭环（`44a02ec`, `30876e0`）** | 已剥离 `EnrollmentAndModelUiController`、`JsonText`、`CameraSessionCoordinator`、`RtmpStreamCoordinator` |
| `P-AND-02` | `FaceModelManager` 与单测膨胀 | **已闭环（`eb4708a`）** | 已拆分为 `ModelManifestParser`、`ModelFileRollbackStore`、`ModelActivationBridge` 与 3 域测试（`AndroidEnrollmentRepository.java` `1,637` 行保留后续单立项） |
| `P-AND-03` | `native_face_bridge.cpp` 集中 & 多处强绑定 | **已闭环（`852ce11`）** | 已保留薄入口并拆出 `bridge_runtime/gallery/enrollment.cpp` + `native_face_bridge_internal.h`，同步更新 `android.cmake`/`ci.yml`/`NativeFaceBridgeJniContractTest` 并收敛 `releasePreviewWindow()` |
| `P-AND-04` | `MainActivity.java` 18 处裸 `new Thread` 无托管 | **已闭环（`44a02ec`）** | 已收敛为命名受管 `ExecutorService` 并在 `onDestroy()` 关闭清理 |
| `P-AND-05` | Java 手工流关闭、空 `catch` 与 `printStackTrace` | **已闭环（`30876e0`）** | 已改 `try-with-resources` 并统一改用 `AppLog` |
| `P-WEB-01` | Vite 8 分包、双 locale 静态导入与 `setNotify` 时序 | **已闭环（`e98bb70`, `617511a`）** | 已迁 `setNotify` 至 `main.tsx`、动态载入 locale、`rolldownOptions` 仅拆 `vendor-react`（实测 `vendor-antd` 超 700 KB 预算）、并覆盖 `cross-spawn` 7.1.2 修复 `pnpm audit` |
| `P-WEB-02` | `ServerSettingsTab.tsx` 单文件偏长 | **已闭环（`e98bb70`）** | 已拆为 `web/src/app/pages/settings/` 4 个受控子组件（保持惰性挂载，原 `ServerSettingsTab.tsx:605` tooltip 现位于 `web/src/app/pages/settings/ServiceNetworkSection.tsx:35`） |
| `P-WIN-01` | `WinJsonConfig.cpp` 单文件与单测膨胀 | **已闭环（`1c4a8fd` + PR #501 链接补修）** | 已拆出 `WinJsonConfigInternal.h` 与 `ConfigFileOps`/`ConfigCryptoCodec`/`ConfigValidator.cpp`（6 目标接线），单测拆 4 文件；`win_face_database_perf` 缺 `NativeLog.cpp` 已在 `cmake/windows.cmake` 补齐 |
| `P-WIN-02` | `FramePipeline.cpp` 耦合切换与双线程循环 | **已闭环（`1a54533`）** | 已剥离 `CameraSwitchCoordinator.cpp` 与 `RuntimeReloadCoordinator.cpp` 并接入 `cmake/windows.cmake` 与 `cmake/linux.cmake` |
| `P-WIN-03` | `HttpFacesServer.cpp` `SocketGuard` 未全覆盖 | **已闭环（`8d06dbd`, `96528dc`）** | 监听/stop/accept 全路径改由 `SocketGuard` + 静态工厂接管，`raii.py` 已开启 `BARE_SOCKET_HANDLE` 扫描（0 违规） |
| `P-WIN-04` | 旧 Win UI 及其独占渲染器残留 | **已闭环（`15c448c`, `7ed1297`）** | 已删除旧 UI 主入口、`D3D11Renderer`、`RenderMetricsLogger` 并同步 CMake、前端文案、3 组强耦合测试与 7 份契约/指南文档（维持 `kLogFileSetCount = 4`） |
| `P-WIN-05` | 服务部分识别/检测模块日志绕过日志器 | **已闭环（`1c4a8fd`）** | 4 个服务模块与单测已收敛至 `rklog`，并同步 5 个 Windows/Linux 消费目标链接 `NativeLog.cpp`（PR #501 补齐 `win_face_database_perf`） |
| `P-WIN-06` | `Platform.cpp` 裸 `::open/::close` 与 `HttpFacesPoster.cpp` 手工释放 | **已闭环（`8d06dbd`, `2eaf992`）** | `Platform.cpp` 改用 `ScopedFd::open`；`HttpFacesPoster.cpp` WinHTTP/libcurl 已加局部 RAII 守卫 |
| `P-LNX-01` | `rk-wcfr.service` 缺 `SupplementaryGroups=video` | **代码已改（`e0f6b86`）；实机部署待硬件** | 已追加 `SupplementaryGroups=video` 并更新 `linux-service-deploy.md`；systemd 实机因缺目标硬件阻塞未验收 |
| `P-LNX-02` | `CameraSource.cpp` V4L2 枚举未过滤非采集节点且 `formats` 为空 | **代码已改（`e0f6b86`）；真机待验证** | 已实现 `VIDIOC_QUERYCAP` 采集节点过滤与 `ENUM_FMT`/`ENUM_FRAMESIZES`/`ENUM_FRAMEINTERVALS` 枚举（采用 `ScopedFd::open`）；未在真实设备核对输出 |
| `P-TOOL-01` | 巨型脚本、重复第三方文件与过期图谱 | **已闭环（`aaef241`, `73ce658`）** | 已模块化 `docs-sync-audit` 与 `clean-repo-junk`，移除根级 `original_civetweb.c` 并更新 `graphify-out/` 至 `96528dca` |
| `P-TOOL-02` | 脚本硬编码个人用户目录路径 | **已闭环（`aaef241`）** | 已移除 `scripts/check-plan-freshness.js` 默认个人路径硬编码，改为必填 `--plan` 参数并补单测 |
| `P-DOC-01` | 历史台账与索引 `refpath` 告警 | **已闭环（`aaef241`, `46760f2` + 文档收口）** | `auditRefPaths` 支持相对解析并零 `docs/index.md` 误报；`CHANGELOG.md`/`CREDITS.md`/本计划文档 `refpath` 均已清零 |
| `P-DOC-02` | `docs/plans/` 根目录积压历史 `snapshot` 计划 | **已闭环（`bbf05aa`）** | 已归档 7 份 2026-07 快照与 4 份已完结 2026-10 计划到 `docs/plans/archive/` 并同步 `docs/index.md` |
| `P-DOC-03` | 旧 Win UI 停用关联契约/指南与 UI 文案耦合 | **已闭环（`15c448c`, `7ed1297` + 文档收口）** | 7 份核心契约/指南及前端 `ServiceNetworkSection.tsx` 已统一“3 核心 + 1 预留分母 4”；`AGENTS.md`/`ARCHITECTURE.md` 随本批收口 |
| `P-ARCH-01` | 双轨实时管线分裂（`Engine` vs `FramePipeline`） | **长期演进（`§4`）** | `Stage 4–6` 不强行合并宿主 |
| `P-ARCH-02` | 横切基础设施（JSON / 日志）三端重复建设 | **长期演进（`§4`）** | 同上 |
| `P-ARCH-03` | 配置契约“多处镜像”与 `enableLibyuv` 伪开关 | **长期演进（`§4`）** | 同上 |
| `P-ARCH-04` | `src/service/` 目录与 `rk_win` 命名语义倒挂 | **长期演进（`§4`）** | `Stage 4–6` 严禁搬家 |

---

## 2. 实施工作流编排（DAG：顺序、并行与互斥）

### 2.1 全局主线与并行轨道

> **图例约定**：实线 `-->` 表示**编译期/门禁硬技术依赖**；虚线 `-.->` 表示**推荐排期顺序**；`[已完成]` 节点仅作依赖锚点，**禁止重复执行**。

```mermaid
flowchart TD
    S0["Stage 0 [已完成 @ f94e67a]: PR #500 合入 origin/master"] --> S1A["Task 1.1 [已完成 @ a458f22]: Engine 死字段与 maxFrames_"]
    S1A --> S1B["Task 1.2 [已完成 @ a4eee8e]: 核心止血与 detThrottleMode_"]
    S1B --> S1C1["Task 1.3a [已完成 @ bc9ac72]: compositeFrame"]
    S1C1 --> S1C2["Task 1.3b [已完成 @ 132901b]: ScopedFile 与 ScopedFd"]
    S1C2 --> S1C3["Task 1.3c [已完成 @ 1ba5d5b]: 核心库日志收敛 rklog"]
    S1C3 --> S1C4["Task 1.3d [已完成 @ 3bf637b]: CLI 子命令拆分至 src/cpp/cli"]
    S1C4 --> S1C5["Task 1.3e [已完成 @ 9ec850d]: BioAuth/Options/currentTracks_"]

    S1C5 -.-> S2A1["Task 2.1a [已完成 @ 44a02ec]: MainActivity 首轮剥离"]
    S2A1 --> S2A2["Task 2.1b [已完成 @ 30876e0]: MainActivity 二轮协调器"]
    S1C5 --> S2B["Task 2.2 [已完成 @ 852ce11]: native_face_bridge 拆分"]
    S2A2 -.-> S2B
    S2A2 -.-> S2C["Task 2.3 [已完成 @ eb4708a]: FaceModelManager 拆分"]

    S2A2 -.-> S3["Stage 3 [已完成 @ e98bb70 + 617511a]: Web SPA 与审计修复（PR #501 补升 react-router-dom@^7.18.7）"]

    S1C2 --> S4A1["Task 4a-1 [已完成 @ 8d06dbd]: HttpFacesServer SocketGuard + Platform ScopedFd + Poster RAII"]
    S3 -.-> S4A1
    S4A1 --> S4A2["Task 4a-2 [已完成 @ 15c448c]: 停用旧 Win UI/D3D11/RenderMetrics 与测试/文案同步"]
    S1C4 --> S4A2
    S4A2 -.-> S4B["Task 4b [已完成 @ 1c4a8fd]: WinJsonConfig 拆分(Win+Linux) + 服务日志收敛（PR #501 补 perf 链接）"]
    S4B --> S4C["Task 4c [已完成 @ 1a54533]: FramePipeline 解耦(Win+Linux)"]

    S1C2 --> S5A["Task 5a [代码完成 @ e0f6b86 / 实机未验收]: rk-wcfr.service(video组) + CameraSource V4L2"]
    S3 --> S5A
    S4A2 --> S5A
    S4C --> S5A

    S0 --> S5B["Task 5b [已完成 @ aaef241]: docs-sync-audit/clean-repo-junk 模块化 + refpath + 去硬编码"]
    S4A1 --> T5C1["Task 5c-1 [已完成 @ 2eaf992]: ScopedFile/Fd 工厂化 + raii.py 词法升级与 fopen/open 扫描"]
    S5A --> T5C1
    S4A1 --> T5C2["Task 5c-2 [已完成 @ 96528dc]: SocketGuard 工厂化 + raii.py socket 扫描"]

    S5A --> T5D["Task 5d [阶段性完成 @ 73ce658, d5ee945]: civetweb/图谱 + JNI/CLI 门禁转正（linux/E2E 待后续）"]
    S5B --> T5D
    T5C1 --> T5D
    T5C2 --> T5D

    S4A2 --> S6["Stage 6 [已完成 @ 46760f2～7ed1297]: 文档治理与卫生处置专项"]
    S5B -.-> S6
```

### 2.2 编排约束矩阵（执行闭环与保留边界）

| 关系类型 | 任务对 / 模块 | 约束与实际执行说明 |
|---|---|---|
| **Stage 1–6 已合流** | `Stage 0` → `Stage 6`（PR #501） | 除 `Task 5a` 硬件实机验证与 `linux`/`linux-arm-cross`/Web E2E 远期门禁外，其余原子微任务均已按依赖顺序提交至 `feat/tech-debt-stage4-6` |
| **工厂化先行** | `Task 4a-1` + `Task 5a` + `Task 5c-1` → `Task 5c-2` | `ScopedFile`、`ScopedFd` 与 `SocketGuard` 均已完成静态工厂化，`raii.py` 扩展扫描（4 族，排除 `third_party/` 与 `tests/`）在生产目录实测 `0` 违规 |
| **多目标对齐** | `Task 4b` / `Task 4c` 与 PR #501 补充 | `cmake/windows.cmake`（含补充 `win_face_database_perf`）与 `cmake/linux.cmake` 已同步接线全部拆分子单元与 `NativeLog.cpp` |
| **旧 Win UI 联动** | `Task 4a-2` + `Task 6.3` + `AGENTS.md` | 代码、测试、前端 tooltip、7 份契约/指南与协作规则均已统一维持 `kLogFileSetCount = 4`（3 核心 + 1 预留）向后兼容口径 |
| **硬件/长期留白** | `Task 5a` 实机部分 & `§4` 架构演进 | V4L2/ARM/systemd 真机验收因无硬件阻塞未声称通过；`src/service/` 重命名与双轨内核融合留待 `§4` 单独立项，不在本轮实施 |

---

## 3. 已完成登记表与分阶段归档记录

### 3.0 已完成任务与门禁修复登记表（PR #501 `feat/tech-debt-stage4-6` @ `74d1e67`）

> `Stage 0`（PR #500）及下方 **37 笔** PR #501 提交，构成完整 Stage 1–6 执行账本，**禁止重复执行已完成卡片**。

| 阶段/任务 | 提交 SHA | 核心变更与验收备忘 |
|---|---|---|
| `Stage 0` | `f94e67a`（PR #500） | Squash 合入原 `docs/linux-alignment-2026-11-06` 5 笔提交到 `origin/master` |
| `Task 1.1` | `a458f22` | 4 文件：删除死字段，原子化 `maxFrames_`，新增 `Engine::isInitialized()`，实装 `Engine::run()` 上限退出，`argv[4]` 非法返回 `2` |
| `Task 1.2` | `a4eee8e` | 18 文件：FaceSearch 弱序/NEON、Linux `x86_64` ABI、Storage、ResultPublisher 单调钟、FrameInputChannel `close()`/`reopen()`、`detThrottleMode_` 接线及守卫行为化改造 |
| `Task 1.3a` | `bc9ac72` | 2 文件：`compositeFrame(..., preClonedBuffer)` 门内单次合成消除 1px 残影，补充红框内外像素断言 |
| `Task 1.3b` | `132901b` | 5 文件：新增 `ScopedFile.h` 与跨平台 `ScopedFd.h`（POSIX `::close` / Windows CRT `::_close`），替换 `PerfReporter`/`MppDecoder`/`NativeLog` |
| `Task 1.3c` | `1ba5d5b` | 4 文件：`VideoManager`/`BioAuth`/`YoloFaceDetector`/`Engine` 收敛 `rklog`，清理 `VideoManager` 两处静默 `catch` |
| `Task 1.3d` | `3bf637b` | 6 文件：拆出 `src/cpp/cli/cli_commands.h` 与 `cmd_analyze.cpp`、`cmd_face_infer.cpp`、`cmd_baseline.cpp`（更新 `CMakeLists.txt`） |
| `Task 1.3e` | `9ec850d` | 6 文件：`BioAuth::verifyMulti` 返 `AuthOutcome`，新增 `Engine::Options`，`EventManager` 构造参数可空，`currentTracks_` 原子快照化与 `getTrackViews()` 原地免锁读，修 `ARCHITECTURE.md:110` |
| `Task 2.1a` | `44a02ec` | 7 文件：抽离 `EnrollmentAndModelUiController`、`JsonText`，托管线程池，同步 4 份 Java 结构/生命周期测试 |
| `Task 2.1b` | `30876e0` | 7 文件：抽离 `CameraSessionCoordinator`、`RtmpStreamCoordinator`，改 `try-with-resources` 与 `AppLog`，同步 RTMP 模板与 JS 契约测试 |
| `Task 2.2` | `852ce11` | 10 文件：保留 `native_face_bridge.cpp` 薄入口，拆出 `bridge_runtime/gallery/enrollment.cpp` + `native_face_bridge_internal.h`，同步 `android.cmake`/`ci.yml`/`NativeFaceBridgeJniContractTest` 并收口 `releasePreviewWindow()` |
| `Task 2.3` | `eb4708a` | 10 文件：拆出 `ModelManifestParser`/`ModelFileRollbackStore`/`ModelActivationBridge` 与 `FaceModelManagerTestBase` + 3 测试类 |
| `Stage 3` (+ SEC-15) | `e98bb70` | 42 文件：`main.tsx` 绑定 `setNotify`、动态 locale、`ServerSettingsTab` 拆 4 子组件、`vite.config.ts` `rolldownOptions` 仅拆 `vendor-react`（609.8 KB PASS）、重建 `webroot`、修复 `supply-chain-ledger.md` OpenSSL/libcurl 项 |
| `门禁修复 (N-3)` | `617511a` | 2 文件：`web/package.json` + `pnpm-lock.yaml` 覆盖 `cross-spawn@>=7.0.0 <7.1.0` 至 `7.1.2` |
| `Task 4a-1` | `8d06dbd` | 3 文件：`HttpFacesServer.cpp` 监听/stop/accept 收归 `SocketGuard`，`Platform.cpp` POSIX 改 `ScopedFd`，`HttpFacesPoster.cpp` 为 WinHTTP/libcurl 句柄新增局部 RAII 守卫 |
| `Task 4a-2` | `15c448c` | 20 文件：删除旧 Win UI 与 `D3D11Renderer` / `RenderMetricsLogger`；同步 CMake、`cmd_baseline.cpp`、`WinConfig.h` 注释、前端文案并重建 `webroot`、调整 3 组强耦合测试（保持 `kLogFileSetCount = 4`） |
| `Task 4b` | `1c4a8fd` | 17 文件：新增 `WinJsonConfigInternal.h` 与 `ConfigFileOps`/`ConfigCryptoCodec`/`ConfigValidator.cpp`，拆 4 份单测（52 条全保留），4 个服务模块收敛 `rklog` 并接入 Windows/Linux 目标 |
| `Task 4c` | `1a54533` | 5 文件：拆出 `CameraSwitchCoordinator.cpp` 与 `RuntimeReloadCoordinator.cpp`（`FramePipeline.h` 接口不变），接入 Windows 2 目标与 `cmake/linux.cmake` |
| `Task 5a` | `e0f6b86`（代码已完成；实机未验收） | 3 文件：`rk-wcfr.service` 追加 `SupplementaryGroups=video`、`linux-service-deploy.md` 同步、`CameraSource.cpp` 实现 V4L2 `QUERYCAP`/`ENUM_FMT`/`ENUM_FRAMESIZES`/`ENUM_FRAMEINTERVALS` 枚举；**缺目标硬件，实机/ARM/systemd 阻塞未验收** |
| `Task 5b` | `aaef241` | 12 文件：`docs-sync-audit` 拆 `scripts/lib/docs-audit/` 四库、`clean-repo-junk` 拆 `scripts/lib/clean-junk/` 两库、`auditRefPaths` 支持相对引用、移除 `check-plan-freshness.js` 个人路径并改 `--plan` 必填、同步单测与夹具 |
| `Task 5c-1` | `2eaf992` | 11 文件：`ScopedFile`/`ScopedFd` 新增静态 `open` 工厂与 `release()` 并迁移 6 处调用点；`raii.py` 扩展 `FILE_HANDLE`/`POSIX_FD` 与 `.`/`->`/`::` 识别；`check-raii-violations.py` 收敛到生产目录且 0 违规 |
| `Task 5c-2` | `96528dc` | 5 文件：`SocketGuard` 增加 `createTcp`/`acceptFrom` 工厂并迁移 `HttpFacesServer.cpp`/`AbcTestRunner.cpp`；`raii.py` 开启 `BARE_SOCKET_HANDLE` 扫描及 `closeSocket` 包装函数豁免，0 违规 |
| `Task 5d (1/2)` | `73ce658` | 移除根级重复 `original_civetweb.c`，重建 `graphify-out/` 图谱至 `96528dca` |
| `Task 5d (2/2)` | `d5ee945` | `.github/workflows/ci.yml` 将 `check_native_lib_compile`（11 个 JNI 源）与 `build_vf_cli` 转正为阻断门禁；修 `bridge_enrollment.cpp` 非 `__ANDROID__` 分支与 NDK r27 宏兼容性；同步 `ci-local-mapping.md` |
| `Task 6.1` | `46760f2` | 2 文件：消除 `CHANGELOG.md` 与 `CREDITS.md` 真实失效 `refpath` 告警 |
| `Task 6.2` | `bbf05aa` | 17 文件：归档 7 份 2026-07 快照与 4 份已完结 2026-10 计划至 `docs/plans/archive/`，同步 `docs/index.md` 与入链 |
| `Task 6.3` | `7ed1297` | 7 文件：更新 `capability-matrix.md`、`deploy_and_rollback.md`、`face-db-encryption.md`、`architecture.md`、`feature_parity.md`、`config.schema.json`、`openapi.yaml` 下线旧 Win UI 并固化分母 4 口径 |
| `PR #501 CI 修复与文档收口` | `31197b4`～`d3081b5` | `31197b4` 补 `cmake/windows.cmake` `win_face_database_perf` 的 `NativeLog.cpp` 并升级 `react-router-dom@^7.18.7` 修 `GHSA-x8j4-g9rr-8j87`；`80d2374`～`d3081b5` 完成 RAII/JNI 门禁、as_of 审计、V4L2/ODR/JNI 异常修复与文档收口 |
| `PR #501 收口 C1–C6` | `67839bf`、`9f43768`、`a1e8f28`、`2dd24e4`、`28000a6`、`74d1e67` | Web 首帧 Locale 占位、V4L2 ENOENT/G_FMT/枚举边界、RAII 五类漏报、JNI OOM/明文顺序与 Scoped 自重置、asof-drift 缓存与 HEAD^ 回退、CMake 交叉编译 JDK/冗余 OpenSSL 清理 |

---

### Stage 0：文档基线与对齐提交合入（归档卡 `[已完成 @ f94e67a]`）

- **Allowlist**：原 `docs/linux-alignment-2026-11-06` 分支内 5 笔提交触达的文档、Windows 配置存储护栏（`FaceDatabase.cpp`）与本计划文档。
- **执行记录**：通过 PR #500 squash 合入 `origin/master`（`f94e67a`）。因当时按项目负责人指令跳过本地全量 CI，合入时未等全部检查完成即快速合并，后续暴露的 2 项远端门禁失败（`supply-chain-ledger` 缺系统包来源 URL、`pnpm audit` `cross-spawn` critical 漏洞）已分别由 `e98bb70` 与 `617511a` 闭环并通过本地复测。
- **治理固化规则**：后续任何 PR 合入 `master`，必须等待远端**全部必需检查变绿且完成**后方可合并，不再走未全绿豁免通道。

---

### Stage 1：C++ 核心引擎修复（归档卡 `[全部已完成，禁止重复执行]`）

#### Task 1.1：清理死字段并实装 `maxFrames_` 帧数上限 `[已完成 @ a458f22]`
- **Allowlist**：`src/cpp/include/Engine.h`、`src/cpp/src/Engine.cpp`、`src/cpp/main.cpp`、`tests/cpp/test_engine.cpp`。
- **契约变更声明**：本任务新增公开只读查询 `bool isInitialized() const`（读取 `initialized_`）并实装 `maxFrames_` 循环上限退出语义（不调 `stop()`，保留初始化态与通道复用）；**不依赖** `Task 1.3e` 的原子快照语义。
- **实现摘要**：删除 `lastDetStartMs_`/`lastRecStartMs_`；`maxFrames_` 原子化；`Engine::run()` 将 `MOTION_TRIGGERED` 的 `WAITING` 分支并入计帧（基线 `:735–743` 改为 `if/else`），达上限置 `isRunning_=false` + `break`；`main.cpp` `argv[4]` 严格纯数字解析，非法返回 `2`；`test_engine.cpp` 通过 `isInitialized()` 与通道复用断言验证。
- **标准验证命令**：VS2022 须传 `--config Release` / `-C Release`（Ninja 可省略）：
  - `cmake --build <build-dir> --config Release --target core_unit_tests core_gtest_tests vf_cli`
  - `ctest --test-dir <build-dir> -C Release -R '^(core_unit_tests|core_gtest_tests)$' --output-on-failure`

#### Task 1.2：核心引擎高危缺陷止血与 `detThrottleMode_` 接线 `[已完成 @ a4eee8e]`
- **Allowlist（跨域 18 文件，含守卫改写与表驱动注册）**：`src/cpp/src/FaceSearch.cpp`、`tests/cpp/test_face_search.cpp`、`src/cpp/src/FaceInferencePipeline.cpp`、`tests/cpp/test_face_infer_pipeline.cpp`、`src/cpp/src/Storage.cpp`、`src/cpp/include/pipeline/ResultPublisher.h`、`src/cpp/src/pipeline/ResultPublisher.cpp`、`tests/cpp/test_result_publisher.cpp`、`src/cpp/include/FrameInputChannel.h`、`src/cpp/src/FrameInputChannel.cpp`、`tests/cpp/test_frame_input_channel.cpp`、`src/cpp/include/pipeline/TrackCoordinator.h`、`src/cpp/src/pipeline/TrackCoordinator.cpp`、`tests/cpp/test_track_coordinator.cpp`、`tests/cpp/face_infer_unit_tests_main.cpp`、`src/cpp/include/Engine.h`、`src/cpp/src/Engine.cpp`、`tests/cpp/test_engine.cpp`。
- **实现与关键规则摘要**：
  1. `FaceSearch.cpp`：量化桶严格弱序 + 移除 NEON 16 字节对齐退化。
  2. `FaceInferencePipeline.cpp`：Linux `__x86_64__` 返回 `"x86_64"`；同步更新 `test_face_infer_pipeline.cpp` 3 处本机测试并**在 `tests/cpp/face_infer_unit_tests_main.cpp` 前置声明并表驱动注册**；`Storage.cpp` 全平台改 `std::error_code` + `is_directory`。
  3. `ResultPublisher` 改 `steady_clock` + 5 路首帧标记，在 `face_infer_unit_tests_main.cpp` 注册新用例；`FrameInputChannel` 实现 `close()`/`reopen()`/`notify_all()`（基线实现 `:38–43, 101–127`，因旧 `tests/cpp/test_frame_input_channel.cpp` 仅 53 行且无 `waitPop` 用例，已同步补测）。
  4. `detThrottleMode_` 接线 `runRealtimeDetect()`：节流跳过返回 `true` 且 `detectionRan=false`（防止进入 `processFrameRealtime` `else` 分支 `currentTracks_.clear()`，基线 `:1238`）；并将原反向守卫 `DetectionThrottleModeIsNotWiredIntoDetectPath` 与 `DetectionThrottleModeDoesNotSuppressRealDetection` **改写为行为断言（禁止只删守卫）**。
- **标准验证命令**：`ctest --test-dir <build-dir> -C Release -R '^(core_unit_tests|face_infer_unit_tests|core_gtest_tests)$' --output-on-failure`（Ninja 省略 `-C Release`）。

#### Task 1.3a：纯函数 `compositeFrame` 消除 1px 残影 `[已完成 @ bc9ac72]`
- **Allowlist**：`src/cpp/src/Engine.cpp`、`tests/cpp/test_engine.cpp`。
- **实现摘要**：提取 `compositeFrame(const cv::Mat& baseFrame, const std::vector<pipeline::TrackView>& tracks, cv::Mat* preClonedBuffer = nullptr)`；门外仅在有人脸时克隆 `drawBuf`，门内完成校验②后调用 `compositeFrame(processedFrame_, outcome.tracks, &drawBuf)` 单次绘制；同步增强 `test_engine.cpp:1712`（FACE-PIPE-017）断言红框外沿无绿色残影。

#### Task 1.3b：`ScopedFile` / `ScopedFd` 落地替换裸 `fopen` / `open` `[已完成 @ 132901b]`
- **Allowlist**：`src/cpp/include/ScopedFile.h`、`src/cpp/include/ScopedFd.h`、`src/cpp/src/pipeline/PerfReporter.cpp`、`src/cpp/src/MppDecoder.cpp`、`src/cpp/src/NativeLog.cpp`。
- **实现摘要**：
  - `ScopedFd.h` 含跨平台分支：`#if defined(_WIN32)` 引入 `<io.h>` 调 `::_close(fd_)`，POSIX 调 `::close(fd_)`；Windows 接管 CRT `_open`（及 `_open_osfhandle`）返回的整型 fd，严禁传入 Win32 `HANDLE` 或与 `CloseHandle` 混用。
  - `MppDecoder.cpp` 已将 `MppState::fileHandle` 全文件 `open`/`ftell`/`fread`/`feof`/`fseek`/`close`（10+ 处）统一改用 `.get()` 并收敛至 `ScopedFile::reset()`。

#### Task 1.3c：核心库日志通道收敛 `rklog` 与静默 `catch` 清理 `[已完成 @ 1ba5d5b]`
- **Allowlist**：`src/cpp/src/VideoManager.cpp`、`src/cpp/src/BioAuth.cpp`、`src/cpp/src/YoloFaceDetector.cpp`、`src/cpp/src/Engine.cpp`（不涉及任何 `tests/win/` 用例）。

#### Task 1.3d：`src/cpp/main.cpp` CLI 子命令拆分 `[已完成 @ 3bf637b]`
- **Allowlist**：`src/cpp/main.cpp`、`src/cpp/cli/cli_commands.h`、`src/cpp/cli/cmd_analyze.cpp`、`src/cpp/cli/cmd_face_infer.cpp`、`src/cpp/cli/cmd_baseline.cpp`、`CMakeLists.txt`。
- **实现摘要**：共拆出 3 个命令实现文件（`cmd_analyze.cpp` 含 `runAnalyze`、`cmd_face_infer.cpp` 含 `runFaceInferCli`/`runYoloFaceDetect`/`runListModels`、`cmd_baseline.cpp` 含 `runFaceBaselineCli`，且携带原 `main.cpp:616` `D3D11Renderer` 注释于 `cmd_baseline.cpp:128–132`），`main.cpp` 保留主入口与子命令分派。因原 CLI 无 `--help` 且无参会尝试开 `cameraId=0`，烟测口径为 `--list-models`、`--analyze`（缺参返回 `2`）与非法 `argv[4]` 返回 `2`。

#### Task 1.3e：`BioAuth`、`Engine::Options`、`EventManager` 可选化与 `currentTracks_` 原子快照 `[已完成 @ 9ec850d]`
- **Allowlist**：`src/cpp/include/BioAuth.h`、`src/cpp/src/BioAuth.cpp`、`src/cpp/include/Engine.h`、`src/cpp/src/Engine.cpp`、`docs/architecture/ARCHITECTURE.md`、`tests/cpp/test_engine.cpp`。
- **实现摘要**：`BioAuth::verifyMulti` 改返 `AuthOutcome`；新增 `Engine::Options` 并保留原双重载；`EventManager` 默认构造传 `nullptr`；`currentTracks_` 改 `std::shared_ptr<const std::vector<pipeline::TrackView>>` 经 C++17 `std::atomic_load` / `std::atomic_store` 读写，**原地将 `getTrackViews()` 改为免锁读取**（未另增访问器，写端与 `renderResults()` 仍持 `tracksMu_` 与 `reenteredFromIdentityEmitGate` 防线）。
- **标准验证命令**：`ctest --test-dir <build-dir> -C Release -R '^(core_unit_tests|core_gtest_tests|engine_run_reentry_behavior)$' --output-on-failure`。

---

### Stage 2：Android 子系统修复（归档卡 `[全部已完成，禁止重复执行]`）

- **`Task 2.1a [已完成 @ 44a02ec]`**：`MainActivity.java` 剥离 `EnrollmentAndModelUiController.java` 与 `JsonText.java`（保留 `MainActivity.JsonText` 委托），18 处裸线程收敛为托管 `ExecutorService`，同步 `FeaturePlaintextCopyZeroingStructureTest.java`、`MainActivityDisplayNameLifecycleTest.java`、`RecoveryDialogBoundaryTest.java`、`RegistryRecoveryUiStructureTest.java`。
- **`Task 2.1b [已完成 @ 30876e0]`**：拆出 `CameraSessionCoordinator.java`、`RtmpStreamCoordinator.java`，关流改为 `try-with-resources`，清理 `LogViewerActivity.java` `printStackTrace()`，同步 `tests/fixtures/rtmp/RtmpUiBoundary.java.template`、`android-rtmp-behavior.test.js`、`rtmp-jni-contract.test.js`。
- **`Task 2.2 [已完成 @ 852ce11]`**：保留 `src/cpp/jni/native_face_bridge.cpp` 薄入口，拆出 `bridge_runtime.cpp`、`bridge_gallery.cpp`、`bridge_enrollment.cpp` 与 `native_face_bridge_internal.h`，同步更新 `cmake/android.cmake` 两处清单、`.github/workflows/ci.yml` `JNI_SOURCES`、`NativeFaceBridgeJniContractTest.java`，并在 `preview.cpp` 单点收口 `releasePreviewWindow()`。
- **`Task 2.3 [已完成 @ eb4708a]`**：将 `FaceModelManager` 拆为 `ModelManifestParser.java`、`ModelFileRollbackStore.java`、`ModelActivationBridge.java`，同步拆出 `FaceModelManagerTestBase.java` 及 3 份对应单测与更新 `NativeFaceBridgeJniContractTest.java`。

---

### Stage 3：Web SPA 前端修复（归档卡 `[已完成 @ e98bb70 + 617511a，禁止重复执行]`）

- **Allowlist（实改含 SEC-15/audit 修复）**：`web/vite.config.ts`、`web/src/main.tsx`、`web/src/App.tsx`、`web/src/app/pages/ServerSettingsTab.tsx`、`web/src/app/pages/settings/{ServiceNetworkSection,ModelThresholdSection,CameraUploadSection,SecurityCredentialSection}.tsx`、`src/service/app/webroot/`、`docs/security/supply-chain-ledger.md`、`web/package.json`、`web/pnpm-lock.yaml`。
- **实装修正纪要**：
  1. `web/vite.config.ts`：使用 Vite 8 / Rolldown `build.rolldownOptions.output.manualChunks`；因实测将 `antd` 拆为单一 vendor chunk 会把懒加载页面组件提升至首屏导致 eager 达 `943–1068 KB > 700 KB`，**仅保留 `vendor-react`**（实测 `609.8 KB PASS`）。
  2. `web/src/main.tsx` & `web/src/App.tsx`：将 `setNotify(...)` 移至 `main.tsx` 挂载前一次性绑定，按 `prefs.language` 动态 `import()` antd locale 并使用 `useMemo` 稳定路由子树。
  3. `ServerSettingsTab.tsx` 拆为 `web/src/app/pages/settings/` 下 4 个受控子组件：**禁止新增 `Collapse` 的 `forceRender`**（面板维持惰性挂载，提交正确性由 `getFieldsValue(true)` 读整份 store + `diffPatch` 跳过 `undefined` 保证；另备注 `ServerSettingsTab.tsx:149` 留有一处 `// Task 2.3：` 注释笔误，可在后续 `Task 4a-2` 改文案时顺带修正为 `Stage 3`）。原 `:605` 日志上限 tooltip 已迁至 `web/src/app/pages/settings/ServiceNetworkSection.tsx:35`。
  4. `e98bb70` 同步补全 `supply-chain-ledger.md` OpenSSL/libcurl 源 URL 与 `[部署时验证]`；`617511a` 锁定 `cross-spawn` `7.1.2` 修复 `pnpm audit`。

---

### Stage 4：Windows / Linux 共用服务重构与旧 Win UI 停用（归档卡 `[全部已完成 @ 8d06dbd～1a54533 + PR #501 补修]`）

#### Task 4a-1：服务端全量 RAII 补齐 `[已完成 @ 8d06dbd]`
- **Allowlist**：`src/service/src/HttpFacesServer.cpp`、`src/service/src/Platform.cpp`、`src/service/src/HttpFacesPoster.cpp`。
- **实现摘要**：
  1. `HttpFacesServer.cpp`：监听/stop/accept 全路径已由 `SocketGuard` 接管，线程启动成功后调用 `release()` 移交所有权。
  2. `Platform.cpp`（POSIX `#else` 分支）：`atomicReplaceFile` 已引入 `rk_core::ScopedFd` 并严格维持先 `fsync` 与关闭 fd 再 `rename` 的精确顺序（`Task 5c-1` 随后收口为 `ScopedFd::open`）。
  3. `HttpFacesPoster.cpp`：`WinHttpHandleGuard`（WinHTTP）与 libcurl 局部 RAII 守卫已消除多出口手工释放。

#### Task 4a-2：彻底停用旧 Win UI、`D3D11Renderer` 与 `RenderMetricsLogger` `[已完成 @ 15c448c]`
- **已固化唯一口径**：**维持 `WinConfig.h` 中 `kLogFileSetCount = 4`（512 MiB 总预算 / 单文件生效上限保持 64 MiB）不变**，注释与前端文案统一说明“当前 3 份核心日志 + 1 份历史扩展预留，维持 4 份预算分母以保障向后兼容”。
- **Allowlist 与执行结果**：
  - 删除已退役源码与头文件：win_camera_face_recognition_main.cpp、D3D11Renderer.{h,cpp}、RenderMetricsLogger.{h,cpp}（已随 `15c448c` 从仓库移除）。
  - 修改 CMake：`CMakeLists.txt`、`cmake/windows.cmake`（移除旧 Win UI 目标及 `win_unit_tests` 中的 RenderMetricsLogger 源与 `dxgi` 链接）、`cmake/core.cmake`。
  - 修改注释与前端：`src/service/include/vf_service/{WinConfig.h,LogRotation.h,EventLogger.h,FramePipeline.h}`、`src/cpp/cli/cmd_baseline.cpp`、`web/src/app/pages/settings/ServiceNetworkSection.tsx`、`web/src/app/pages/ServerSettingsTab.tsx` 并重新生成 `src/service/app/webroot/`。
  - 同步 3 处强耦合测试：`tests/scripts/test_build_cmake_contract.py`、`tests/win/test_log_rotation.cpp`、`tests/win/win_unit_tests_main.cpp`、`tests/win/test_win_json_config.cpp`（保留 `64 MiB` 与分母 `4` 断言）。

#### Task 4b：拆分 `WinJsonConfig.cpp` 与服务日志收敛 `StructuredLogger` `[已完成 @ 1c4a8fd + PR #501 补修]`
- **Allowlist**：`src/service/src/WinJsonConfig.cpp`、`src/service/src/ConfigFileOps.cpp`、`src/service/src/ConfigCryptoCodec.cpp`、`src/service/src/ConfigValidator.cpp`、`src/service/include/vf_service/WinJsonConfigInternal.h`、`cmake/windows.cmake`、`cmake/linux.cmake`、`tests/win/test_win_json_config.cpp`、`tests/win/test_win_json_config_common.h`、`tests/win/test_win_json_config_{validate,recovery,crypto}.cpp`、`tests/win/test_face_database_encryption.cpp`、`src/service/src/{DnnSsdFaceDetector,FaceRecognizer,ArcFaceWinRecognizer,FaceDatabase}.cpp`。
- **实现摘要**：已拆分配置三域与 4 份单测文件（52 条用例全保留）；4 个检测/识别/建库模块日志已收敛至 `rklog`；Windows 5 个配置消费目标及 `cmake/linux.cmake` 已接线；PR #501 联调补齐 `cmake/windows.cmake` `win_face_database_perf` 对 `src/cpp/src/NativeLog.cpp` 的链接。

#### Task 4c：解耦 `FramePipeline.cpp` `[已完成 @ 1a54533]`
- **Allowlist**：`src/service/src/FramePipeline.cpp`、`src/service/src/CameraSwitchCoordinator.cpp`、`src/service/src/RuntimeReloadCoordinator.cpp`、`cmake/windows.cmake`、`cmake/linux.cmake`。
- **实现摘要**：`FramePipeline.h` 接口零变化，剥离 `CameraSwitchCoordinator.cpp` 与 `RuntimeReloadCoordinator.cpp` 并同步接入 Windows/Linux 三消费目标。

---

### Stage 5：Linux 实机验收、工具链模块化与 CI 渐进收口（归档卡 `[代码/工具链/部分门禁已完成；Task 5a 实机阻塞]`）

#### Task 5a：Linux V4L2/systemd 前置修复与实机验收 `[代码已完成 @ e0f6b86；实机/ARM/systemd 阻塞未验收]`
- **Allowlist**：`docs/guides/linux-service/rk-wcfr.service`、`docs/guides/linux-service-deploy.md`、`src/service/src/CameraSource.cpp`。
- **实际交付与限制**：
  1. `rk-wcfr.service` 已追加 `SupplementaryGroups=video`，`linux-service-deploy.md` 已同步权限检查与“未在实机核对枚举结果”边界。
  2. `CameraSource.cpp` Linux 分支已实现基于 `rk_core::ScopedFd` 的 `VIDIOC_QUERYCAP` 采集节点过滤与 `VIDIOC_ENUM_FMT`/`VIDIOC_ENUM_FRAMESIZES`/`VIDIOC_ENUM_FRAMEINTERVALS` 格式帧率枚举。
  3. **未完成边界**：真实摄像头采集、ARM 实机运行与 `systemd` 实机部署因缺目标硬件阻塞，未声称实机通过。

#### Task 5b：脚本模块化、`refpath` 修复与个人路径去硬编码 `[已完成 @ aaef241]`
- **Allowlist**：`scripts/docs-sync-audit.js`、`scripts/lib/docs-audit/*.js`、`tests/scripts/docs-sync-audit-gate.test.js`、`scripts/clean-repo-junk.js`、`scripts/lib/clean-junk/*.js`、`scripts/check-plan-freshness.js`、`tests/scripts/check-plan-freshness.test.js`、`tests/scripts/manifest-anchor-consistency.test.js`。
- **实现摘要**：完成 `docs-sync-audit.js`（4 个内部模块）与 `clean-repo-junk.js`（2 个内部模块）拆解；`auditRefPaths` 已支持文档所在目录相对解析；`check-plan-freshness.js` 已删除个人路径默认值并改 `--plan` 必填。

#### Task 5c-1：RAII 静态工厂收口与 `raii.py` 扩展扫描 `fopen` / `open` `[已完成 @ 2eaf992]`
- **Allowlist**：`src/cpp/include/ScopedFile.h`、`src/cpp/include/ScopedFd.h`、`src/cpp/src/pipeline/PerfReporter.cpp`、`src/cpp/src/MppDecoder.cpp`、`src/cpp/src/NativeLog.cpp`、`src/service/src/Platform.cpp`、`src/service/src/CameraSource.cpp`、`src/service/src/HttpFacesServerPath.cpp`、`scripts/testing/raii.py`、`scripts/check-raii-violations.py`、`tests/scripts/test_raii_scanner.py`。
- **实现摘要**：`ScopedFile`/`ScopedFd` 新增静态 `open` 工厂与 `release()` 并迁移生产调用点；`raii.py` 支持 `.`/`->`/`::` 成员识别与 `FILE_HANDLE`/`POSIX_FD` 同族作用域放行；扫描目录收紧为 `src/cpp/` 与 `src/service/`（跳过 `src/service/third_party/`），0 违规。

#### Task 5c-2：`SocketGuard` 工厂化与 `raii.py` 开启 `socket` 扫描 `[已完成 @ 96528dc]`
- **Allowlist**：`src/service/src/HttpFacesServer.cpp`、旧 `AbcTestRunner.cpp`（已随旧 Win32 UI 删除）、`scripts/testing/raii.py`、`scripts/check-raii-violations.py`、`tests/scripts/test_raii_scanner.py`。
- **实现摘要**：`SocketGuard` 新增 `createTcp` / `acceptFrom` 静态工厂；`raii.py` 开启 `BARE_SOCKET_HANDLE` 与 `FUNCTION_WRAPPER_FAMILIES`（`closeSocket`）规则，0 违规。

#### Task 5d：重复资产清理、图谱刷新与 CI 渐进转正 `[阶段性完成 @ 73ce658, d5ee945；后续转正待实机/E2E 稳定]`
- **Allowlist**：`original_civetweb.c`（已删除）、`graphify-out/`、`.github/workflows/ci.yml`、`docs/guides/ci-local-mapping.md`、`src/cpp/jni/bridge_enrollment.cpp`。
- **实现摘要**：`73ce658` 删除根级重复 `original_civetweb.c` 并更新 `graphify-out/` 至 `96528dca`；`d5ee945`（PR #501 获正式授权保留）已取消 `check_native_lib_compile`（11 个 JNI 源）与 `build_vf_cli` 的 `continue-on-error: true` 并修复 `bridge_enrollment.cpp` 宿主检查分支；PR #501 远端 `android-build-test` 新门禁已首测通过，`31197b4` 已补 `win_face_database_perf` 的 `NativeLog.cpp` 链接，待下一轮 CI 复核。`linux`/`linux-arm-cross`/Web E2E 转正仍留待后续硬件与环境稳定后另行推进。

---

### Stage 6：文档治理与卫生处置专项（归档卡 `[已完成 @ 46760f2～d3081b5 + C1–C6 收口]`）

- **已完成子项**：
  1. **`Task 6.1 [已完成 @ 46760f2]`**：已清理 `CHANGELOG.md` 与 `CREDITS.md` 真实失效 `refpath`（例如将上游 ncnn 的 paramdict 实现改为普通文字引用，不再带本仓库反引号路径前缀）。
  2. **`Task 6.2 [已完成 @ bbf05aa]`**：已将 7 份 2026-07 `snapshot` 计划与 4 份已完结 2026-10 计划移入 `docs/plans/archive/`，并同步 `docs/index.md`、`DEVELOP.md`、`docs/guides/build-coordination.md` 等入链，根目录保留 11 份计划文件（含本文件）。
  3. **`Task 6.3 [已完成 @ 7ed1297 + 本批收口]`**：`7ed1297` 已更新 `docs/capability-matrix.md`、`docs/security/face-db-encryption.md`、`docs/windows-web-spa/architecture.md`、`docs/windows-web-spa/feature_parity.md`、`docs/guides/windows-service/deploy_and_rollback.md`、`docs/windows-web-spa/config.schema.json`、`docs/windows-web-spa/openapi.yaml`，移除旧 Win UI 入口并固化 3 核心 + 1 预留分母 4 口径；本批同步完成 `AGENTS.md`、`docs/architecture/ARCHITECTURE.md` 与本计划文档收口，全量 `docs-sync-audit` 维持 `high: 0, medium: 0` 且本计划 `refpath` 告警归零。
- **PR #501 联动补修（已提交 `31197b4`～`d3081b5`，Windows 本机验证通过）**：
  - `web/package.json`、`web/vite.config.ts`、`web/src/__tests__/App.routes.test.tsx`：`31197b4` 升级 `react-router-dom` 至 `^7.18.7` 修复 `GHSA-x8j4-g9rr-8j87`（High）；随后在 Windows PowerShell 完成 `pnpm install`、audit、`lint`、`test`、`build`（刷新 `src/service/app/webroot/`）与 `bundle:check`，并与 `cmake/windows.cmake` 及文档收口一并提交。

---

## 4. 跨子系统架构演进与最优解路线（长期，Stage 4–6 稳定后推进）

> 以下议题涉及跨目录边界与长期演化，**严禁在 `Stage 4–6` 重构期间同步大搬家**，应在 `Stage 5a` / `Stage 6` 收口后再单独立项推进。

| 架构问题 | 不推荐方案（避坑） | 最优渐进解决方案 |
|---|---|---|
| **`P-ARCH-01` 双轨实时管线分裂** | 强行用 `Engine` 替代 `FramePipeline`（两者宿主生命周期与外部帧/HTTP 模型差异大，重写风险高） | **无状态内核下沉复用**：保持 `Engine` 与 `FramePipeline` 各自宿主外壳不变，先将 `ProfileWinRecognizer` 迁移复用 `rk_core::FaceSearchLinearIndex`，再让 `FrameProcessor` 接入 `rk_core::TrackCoordinator` 与 `InferenceThrottle`，统一两端防抖与节流语义 |
| **`P-ARCH-02` JSON 与日志重复建设** | 引入新第三方 JSON 库（增加供应链/编译/许可审查成本），或强行跨 C++/Java 共享同一日志库 | **先在 C++ 内部收敛**：待服务层稳定后，将现有无外部依赖的 `JsonLite` 下沉至 `src/cpp/` 替代手写 JSON 解析；Android 侧在 `MainActivity.JsonText` 独立后评估切向内置 `org.json.JSONObject`。日志保持三端门面，以静态门禁封堵 `cerr`/`cout`/`printStackTrace` 旁路 |
| **`P-ARCH-03` 配置多处镜像与伪开关** | 人工持续同步四处文档与代码 | **单一事实源 + 契约校验**：将 `acceleration.enableLibyuv` 等伪开关在 Schema/Web UI 显式降级为只读状态展示（或移除可写项）；以 `docs/windows-web-spa/config.schema.json` 为唯一事实源，扩展 `config-contract.test.js` 自动校验前后端字段对齐 |
| **`P-ARCH-04` `src/service/` 命名倒挂** | 当前直接重命名 `src/service/` → `src/service/`（会与 Stage 4/5 大量改动冲突并失效历史链接） | **稳定后双步迁移**：待 Linux 实机验收（`Stage 5a`）与文档归档（`Stage 6`）完成后，先引入 `rk_service` 命名空间别名与过渡头，再分批迁移目录并同步更新 CMake 与文档索引 |

> 后续执行：PR #501 收口与 Post-Stage 6 演进见 [2026-12-04 执行手册](2026-12-04-pr501-closure-and-post-stage6-evolution-plan.md)。
