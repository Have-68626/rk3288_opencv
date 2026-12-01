<!-- DOCSYNC_DOC
type=plan
status=living
as_of=2026-12-01
-->

# 全仓技术债治理与架构重构实施计划（原子化执行 SOP 版）

> **基线与定位**：基于 `docs/linux-alignment-2026-11-06` 工作分支（相对 `master` `25ed2753` 领先 4 个提交）与源码逐行复核编制，同步结合主仓库 `graphify-out/GRAPH_REPORT.md`（`d80a19c8` 快照）。所有技术分歧已拍板为唯一方案，拆分为可独立编译验证的原子微任务（每步 ≤ 5 个核心源码文件），供执行模型严格按 Allowlist 与模板实施。
> **总体排期**：`Stage 0`（分支合入 `master`）→ `Stage 1`（C++ 核心引擎）→ `Stage 2`（Android）→ `Stage 3`（Web SPA）→ `Stage 4`（Win/Linux 服务重构与旧 Win UI 停用）→ `Stage 5`（Linux 实机、工具链模块化与 CI 渐进收口）→ `Stage 6`（文档治理专项）→ `§4`（长期跨子系统架构演进）。

---

## 0. 执行模型操作协议与硬性护栏（必读）

### 0.1 环境、Worktree 与标准构建命令速查

1. **Git Worktree 与脚本运行宿主约束**：
   - Windows 创建的 worktree（如 `.claude/worktrees/strange-brattain-dfa933`）内部 `.git` 指针含 Windows 盘符路径（`D:/...`）。**禁止在 WSL 内对 Windows worktree 直接运行 `git` 或 `scripts/check-raii-violations.py`**；所有 `git` 状态查看、提交及 Python RAII 扫描均应在 **Windows PowerShell / Git Bash** 中执行。
   - Linux/WSL 编译仅用于 C++ 核心、CLI、`linux_local_service` 与交叉编译检查；操作构建前必须净化 `PATH`，防止 CMake 误抓 Windows Anaconda 包（如 OpenJPEG/tiff）。
2. **构建目录位置约束**：所有新 CMake 构建目录一律放在 `cache/builds/<name>`（或 `cmake --preset` 对应目录），**严禁在仓库根目录创建 `build/`**。
3. **5 组权威验证命令（对齐 `docs/guides/build-and-test.md`，直接复制使用）**：

```powershell
# [1] C++ 核心无 OpenCV 快通道（PowerShell / Windows）
cmake -S . -B cache/builds/core-tests -G Ninja -DRK_SKIP_OPENCV=ON -DRK_BUILD_CORE_UNIT_TESTS=ON
cmake --build cache/builds/core-tests --target core_unit_tests
ctest --test-dir cache/builds/core-tests -R '^core_unit_tests$' --output-on-failure

# [2] Windows 服务与选定 C++ 测试（PowerShell / VS2022 x64，按需传 -DOPENCV_ROOT / -DOPENCV_CONTRIB_ROOT）
cmake --build cache/builds/windows-tests --config Release --target core_unit_tests core_gtest_tests win_unit_tests face_infer_unit_tests rk3288_cli
ctest --test-dir cache/builds/windows-tests -C Release -R '^(core_unit_tests|core_gtest_tests|win_unit_tests|face_infer_unit_tests|engine_run_reentry_behavior)$' --output-on-failure
```

```bash
# [3] Linux (WSL2 Ubuntu 24.04 + GCC 13) 源码 OpenCV 全量构建与测试
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
export OPENCV_ROOT=/mnt/d/ProgramData/OpenCV/opencv-4.10.0
export OPENCV_CONTRIB_ROOT=/mnt/d/ProgramData/OpenCV/opencv_contrib-4.10.0
cmake --preset linux
cmake --build --preset linux -j "$(nproc)" --target core_unit_tests core_gtest_tests face_infer_unit_tests rk3288_cli linux_local_service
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

1. **开工核对**：确认处于正确工作分支，读取本微任务的全部 Allowlist 文件后再修改，禁止凭记忆改代码。
2. **严格守边界**：每次只执行 **1 个原子微任务**，只编辑该微任务明确列出的 **允许修改文件白名单（Allowlist）**。
3. **修改后即验**：改完立即执行该微任务指定的编译与测试命令（**不得跳过**），记录真实退出码与关键计数。
4. **交付节奏**：每完成 1 个微任务即输出变更清单、验证输出和遵循 Conventional Commits（英文 type/scope + 中文描述，≤ 72 字符，无末尾句号）的建议提交信息；**等待用户明确确认后才执行 `git commit`**。

### 0.3 硬性禁令（Do-Not List）

- **严禁**为了“快速变绿”删除、注释或放宽已有测试断言，**严禁**私自添加 `GTEST_SKIP`、`@Ignore` 或 `continue-on-error: true`。
- **严禁**执行 `git add -A`、`git reset --hard` 或暂存/覆盖其他会话未提交文件，**严禁**把 `cache/`、`models/`、`tests/reports/` 纳入提交。
- **严禁**未经用户明确授权执行 `git commit`、`git push` 或任何分支合并操作。
- **严禁**在任何仓库 `.md` 文档内写入本机绝对路径链接（如 `file://` 协议或盘符/WSL 绝对路径，必须使用仓库相对链接或反引号路径）。
- **严禁**在 `Stage 1–6` 期间私自引入新第三方依赖库、自创 C++20 语法（全仓固定 **C++17**）或提前重命名 `src/win/` 目录。

### 0.4 熔断与上报条件（Stop & Escalate）

1. **连续失败熔断**：同一个编译错误或测试失败连续尝试修复 **2 次** 仍未通过时，**立即停止编辑（禁止第 3 次盲试）**，原样报告失败命令、完整错误日志与已改动文件，等待人工指示。
2. **范围越界熔断**：若发现某个修改破坏了 Allowlist 之外超过 **3 个**文件，立即暂停并汇报受影响文件清单，不得擅自扩大修改面。

---

## 1. 问题存在性核实与修正矩阵

| 编号 | 待治理问题 | 实测存在性 | 代码锚点与复核修正形态 |
|---|---|---|---|
| `P-CPP-01` | `Engine` 死字段与失效 CLI 参数 | **确认存在** | `src/cpp/include/Engine.h` `lastDetStartMs_`（:581）、`lastRecStartMs_`（:584）全仓零引用；`maxFrames_`（:346, :595）只写不读；`Engine.cpp:735–743` 的 `MOTION_TRIGGERED` 分支提前 `continue`；`src/cpp/main.cpp:1377–1393` 静默吞 `argv[4]` 解析异常 |
| `P-CPP-02` | `renderResults()` 门内外双绘制与 1px 残影 | **确认存在** | `src/cpp/src/Engine.cpp:1537–1585` 门外 `drawTracks`（3px 绿框）+ 门内校验②失败重绘（2px 红框）残留外圈；关联像素断言位于 `tests/cpp/test_engine.cpp:1712` |
| `P-CPP-03` | `open/close` 族裸配对与 RAII 扫描限制 | **存在（词法待升级）** | `PerfReporter.cpp:71–78` 与 `MppDecoder.cpp:103, 266` 存在裸 `fopen/fclose`；`scripts/testing/raii.py` 的 `TOKEN` 正则不识别 `.`/`->`，且 `scripts/check-raii-violations.py` 扫全仓含 `tests/` 与 `third_party/`、原因码写死 `BARE_ANDROID_LOCK` |
| `P-CPP-04` | `Engine` 初始化依赖与状态/错误通道契约未闭环 | **确认存在** | `Engine.h` 缺 `Engine::Options`（契约 #5）；`currentTracks_` 仍受 `tracksMu_` 保护（契约 #3，C++17 必须用 `std::atomic_load`/`atomic_store`，`docs/architecture/ARCHITECTURE.md:110` 误写 C++20 语法）；`BioAuth::verifyMulti()`（`BioAuth.h:70`）全仓仅 `Engine.cpp:781` 1 处调用（契约 #4） |
| `P-CPP-05` | `NativeLog.cpp` POSIX `open/close` 裸配对 | **确认存在** | `src/cpp/src/NativeLog.cpp:133–150` 裸 `open`/`close(fd)` 与 `:278–279` 全局 fd 手工关闭 |
| `P-CPP-06` | 核心库 `std::cerr`/`std::cout` 绕过 `rklog` 与静默 `catch` | **确认存在** | `VideoManager.cpp` 多处 `std::cerr` 且 `:590, :874` 为静默 `catch (...) {}`；`BioAuth.cpp:33–65`、`YoloFaceDetector.cpp:267–393`、`Engine.cpp:591–647, :696, :1623` 直出 |
| `P-CPP-07` | CLI 入口膨胀与旧桌面渲染器注释耦合 | **确认存在** | `src/cpp/main.cpp`（`1,413` 行）集 5 个子命令于单文件，`:616` 仍注释关联 `D3D11Renderer.cpp`；`inference_bench_cli.cpp`（`1,235` 行）暂不并入本批 |
| `P-CPP-08` | `ResultPublisher` 墙钟回拨与 `0` 哨兵陷阱 | **确认存在** | `src/cpp/src/pipeline/ResultPublisher.cpp:15–64` 默认取 `system_clock` 可因回拨静默；且 5 个 `last*Ms_` 初值为 `0`、`ResultPublisher::publish` 优先读 `outcome.events[0].timestampMs`（直换 `steady_clock` 须同步防首帧被吞及双钟混用） |
| `P-CPP-09` | `Engine::eventManager_` 为全仓零调用死组件 | **确认存在** | `Engine.h:66, 435`、`Engine.cpp:447` 注入但全仓零调用 `logEvent()`；`EventManager.cpp:30` 硬编码相对 `CACHE_DIR` |
| `P-CPP-10` | `FrameInputChannel` 缺少关闭唤醒机制 | **确认存在** | `FrameInputChannel.cpp:38–43, 101–115` `clear()` 不 `notify_all()`，`Engine::stop()`（`Engine.cpp:1610–1618`）无法立即唤醒阻塞在 `waitPop()` 的线程 |
| `P-CPP-11` | `FaceSearch` 排序比较器违反严格弱序（UB） | **确认存在** | `FaceSearch.cpp:228–243` `tieEpsilon > 0` 时构成不可传递比较环（`std::sort`/`partial_sort` UB） |
| `P-CPP-12` | `FaceInferencePipeline` Linux x86_64 ABI 错配 | **确认存在** | `FaceInferencePipeline.cpp:119–131` 在 `__x86_64__` 统一返回 `"windows-x64"`；关联单测 `tests/cpp/test_face_infer_pipeline.cpp:876, 932, 1081` 也硬编码 `"windows-x64"` |
| `P-CPP-13` | `Storage::ensureDirectory` 非 Windows 未捕获异常 | **确认存在** | `Storage.cpp:20–35` `#else`（Linux/Android）分支调用抛异常重载且未判 `is_directory`，遇普通文件误返 `true` |
| `P-CPP-14` | 检测节流 `detThrottleMode_` 未接线（伪生效开关） | **确认存在** | `Engine.cpp:1222–1297` 从未按 `detThrottleMode_` 跳过检测；若跳过时返回 `false`，`processFrameRealtime():1234` 会误清 `currentTracks_` 造成闪框 |
| `P-CPP-15` | `FaceSearch` ARMv7 NEON 路径高频退化标量 | **确认存在** | `FaceSearch.cpp:40–47, 61–64` 强制双指针 16 字节对齐，RK3288 32 位仅保 8 字节对齐，约 75% 调用退化标量 |
| `P-AND-01` | `MainActivity.java` 超级上帝类 | **确认存在** | `5,453` 行；`:3799–5208` 占 `1,409` 行；内嵌 `JsonText`（:986）被 `MainActivityJsonTextTest.java` 直接引用 |
| `P-AND-02` | `FaceModelManager` 与 `AndroidEnrollmentRepository` 膨胀 | **确认存在** | 分别 `2,473` 行与 `1,637` 行；`FaceModelManagerTest.java` 达 `3,479` 行 |
| `P-AND-03` | `native_face_bridge.cpp` 集中 & 多处强绑定 | **确认存在** | `1,184` 行；`g_previewWindow` 在 `native-lib.cpp:51–53` 与 `preview.cpp:77–79` 双重释放；另被 `cmake/android.cmake:17, 42`、`NativeFaceBridgeJniContractTest.java:133, 517–730` 与 `.github/workflows/ci.yml:681–690` 强引用 |
| `P-AND-04` | `MainActivity.java` 18 处裸 `new Thread` 无托管 | **确认存在** | `MainActivity.java:707, 2356, 2388, 3049, 3910–5019(13处), 5447` 无线程池与销毁取消 |
| `P-AND-05` | Java 手工流关闭、空 `catch` 与 `printStackTrace` | **确认存在** | `MainActivity.java:2409–2541` 手工 close 流、`:3432` 空 `catch`；`LogViewerActivity.java:343` `e.printStackTrace()` |
| `P-WEB-01` | Vite 8 分包缺失、双 locale 静态导入与 `setNotify` 时序问题 | **存在（已修正方案）** | `web/vite.config.ts:10` 注释仍写 CivetWeb（Vite `~8.2.4`/Rolldown）；`App.tsx:3–4` 静态载入双 locale，`:96–100` render 期直调 `setNotify`（不可简单移入 `App` 的 `useEffect`，因子页 `SplashPage` effect 先执行，须移至 `main.tsx`） |
| `P-WEB-02` | `ServerSettingsTab.tsx` 单文件偏长 | **确认存在** | `813` 行；依赖 `Collapse` 内子表单挂载语义（`ServerSettingsTab.tsx:141`）；`:605` tooltip 含旧版 `render_metrics.jsonl` |
| `P-WIN-01` | `WinJsonConfig.cpp` 单文件与单测膨胀 | **确认存在** | `2,062` 行（与 `test_win_json_config.cpp` `3,018` 行）；同时被 `cmake/windows.cmake` 与 `cmake/linux.cmake:30` 消费 |
| `P-WIN-02` | `FramePipeline.cpp` 耦合切换与双线程循环 | **确认存在** | `1,066` 行；同时被 `cmake/windows.cmake` 与 `cmake/linux.cmake:47` 消费 |
| `P-WIN-03` | `HttpFacesServer.cpp` `SocketGuard` 未全覆盖 | **确认存在** | `:36` 已定义 `SocketGuard`，仅 `:744` 使用，`:220` 监听 socket 与 stop/accept 路径未封装 |
| `P-WIN-04` | 旧 Win UI 及其独占渲染器残留 | **确认存在** | `win_camera_face_recognition_main.cpp` 与 `D3D11Renderer.*`/`RenderMetricsLogger.*` 绑定 `CMakeLists.txt:94`、`cmake/windows.cmake:120–210, 369–374, 422(dxgi), 489, 521, 530` 及 3 个单测文件 |
| `P-WIN-05` | 服务部分识别/检测模块日志绕过 `StructuredLogger` | **确认存在** | `DnnSsdFaceDetector.cpp:73–76`、`FaceRecognizer.cpp:15–18`、`ArcFaceWinRecognizer.cpp:80, 100`、`FaceDatabase.cpp:71` 直出 `std::cerr`/`std::cout` |
| `P-WIN-06` | `Platform.cpp` 裸 `::open/::close` 与 `HttpFacesPoster.cpp` 手工释放 | **确认存在** | `Platform.cpp:132–154` 两处 POSIX `::open`/`::close`；`HttpFacesPoster.cpp:77–166` 手工释放 WinHTTP / libcurl 句柄 |
| `P-LNX-01` | `rk-wcfr.service` 缺 `SupplementaryGroups=video` | **确认存在** | `docs/guides/linux-service/rk-wcfr.service:8–21` 以 `rk-wcfr` 用户运行且未加 `video` 组 |
| `P-LNX-02` | `CameraSource.cpp` V4L2 枚举未过滤非采集节点且 `formats` 为空 | **确认存在** | `src/win/src/CameraSource.cpp:131–143` 仅判 `/dev/video0..63` 存在，未做 `VIDIOC_QUERYCAP` 与格式枚举 |
| `P-TOOL-01` | 巨型脚本、重复第三方文件与过期图谱 | **确认存在** | `docs-sync-audit.js`（`1,829` 行）、`clean-repo-junk.js`（`1,535` 行）；根级 `original_civetweb.c`（`616 KB`）；`graphify-out/` 滞后于 `d80a19c8` |
| `P-TOOL-02` | 脚本硬编码个人用户目录路径 | **确认存在** | `scripts/check-plan-freshness.js:320, 331` 硬编码 `%USERPROFILE%\.claude\plans\pending-only-2026-09-25.md` |
| `P-DOC-01` | 10 处 `refpath` 告警 | **存在（根因已厘清）** | `docs/index.md:115–116` 误报由 `docs-sync-audit.js:99–102` 的 `"patterns/"` 引起；`CHANGELOG.md:133–155, 301` 与 `CREDITS.md:141` 为真实失效引用 |
| `P-DOC-02` | `docs/plans/` 根目录积压历史 `snapshot` 计划 | **确认存在** | 23 份根目录计划中含 7 份 2026-07 `snapshot` 与多份 2026-10 已完结计划未归档 |
| `P-DOC-03` | 旧 Win UI 停用关联契约/指南耦合 | **确认存在** | `config.schema.json:151`、`openapi.yaml:953, 960`、`architecture.md:15`、`feature_parity.md:17`、`deploy_and_rollback.md:75–136`、`capability-matrix.md:22, 68`、`face-db-encryption.md:194–195` |
| `P-ARCH-01` | 双轨实时管线分裂（`Engine` vs `FramePipeline`） | **确认存在** | 纳入 `§4` 长期演进（`Stage 1–6` 不强行合并宿主） |
| `P-ARCH-02` | 横切基础设施（JSON / 日志）三端重复建设 | **确认存在** | 纳入 `§4` 长期演进 |
| `P-ARCH-03` | 配置契约“多处镜像”与 `enableLibyuv` 伪开关 | **确认存在** | 纳入 `§4` 长期演进 |
| `P-ARCH-04` | `src/win/` 目录与 `rk_win` 命名语义倒挂 | **确认存在** | 纳入 `§4` 长期演进（`Stage 1–6` 严禁搬家） |

---

## 2. 实施工作流编排（DAG：顺序、并行与互斥）

### 2.1 全局主线与并行轨道

> **图例约定**：实线 `-->` 表示**硬技术依赖**；虚线 `-.->` 表示**经评审确定的推荐排期顺序**。所有节点标签均采用双引号安全写法。

```mermaid
flowchart TD
    S0["Stage 0: 合入 docs/linux-alignment-2026-11-06 到 master"] --> S1A["Task 1.1: Engine 死字段清理与 maxFrames_ 实装"]
    S1A --> S1B["Task 1.2: 核心缺陷止血与 detThrottleMode_ 接线"]
    S1B --> S1C1["Task 1.3a: compositeFrame 消除 1px 残影"]
    S1C1 --> S1C2["Task 1.3b: ScopedFile 与 ScopedFd 落地"]
    S1C2 --> S1C3["Task 1.3c: 核心库日志收敛 rklog"]
    S1C3 --> S1C4["Task 1.3d: main.cpp CLI 子命令拆分"]
    S1C4 --> S1C5["Task 1.3e: BioAuth 与 Engine::Options 与 currentTracks_"]

    S1C5 -.-> S2A1["Task 2.1a: MainActivity 首轮剥离与线程池托管"]
    S2A1 --> S2A2["Task 2.1b: MainActivity 二轮协调器拆分与异常清理"]
    S1C5 --> S2B["Task 2.2: native_face_bridge 拆分与单点预览释放"]
    S2A2 -.-> S2B
    S2A2 -.-> S2C["Task 2.3: FaceModelManager 与单测拆分"]

    S2A2 -.-> S3["Stage 3: Web SPA 分包/locale懒加载/main.tsx setNotify/设置页拆分"]
    S3 -.-> S4A1["Task 4a-1: HttpFacesServer SocketGuard + Platform ScopedFd + Poster RAII"]
    S4A1 --> S4A2["Task 4a-2: 彻底停用旧 Win UI/D3D11/RenderMetrics 与测试同步"]
    S4A2 -.-> S4B["Task 4b: WinJsonConfig 拆分(Win+Linux) 与服务日志收敛"]
    S4B --> S4C["Task 4c: FramePipeline 解耦(Win+Linux)"]

    S3 --> S5A["Task 5a: rk-wcfr.service(video组) + CameraSource V4L2 + Linux实机验收"]
    S4A2 --> S5A
    S4C --> S5A

    S0 --> S5B["Task 5b(并行轨): docs-sync-audit/clean-repo-junk 模块化 + refpath + 去硬编码"]
    S1C2 --> T2["Task 5c-RAII-1: 升级 raii.py 词法器与白名单 并开启 fopen/open 检查"]
    S4A1 --> T2
    S4A1 --> T3["Task 5c-RAII-2: raii.py 开启 socket/closeSocket 检查"]

    S5A --> S5C["Task 5c: original_civetweb 清理 + graphify update + CI 渐进转正"]
    S5B --> S5C
    T2 --> S5C
    T3 --> S5C

    S4A2 --> S6["Stage 6: 文档治理与卫生处置专项(与 Task 5b 互斥)"]
    S5B -.-> S6
```

### 2.2 编排约束矩阵

| 关系类型 | 任务对 / 模块 | 约束说明 |
|---|---|---|
| **必须先后** | `Stage 0` → 全部后续 Stage | 先将 `docs/linux-alignment-2026-11-06` 合入 `master`，避免多分支反复 rebase 冲突 |
| **必须先后** | `Task 1.3b`（`NativeLog` `ScopedFd`）+ `Task 4a-1`（`Platform.cpp` `ScopedFd`）+ **升级 `raii.py` 词法器识别 `.`/`->` 且排除 `tests/` 与 `third_party/`** → `T2` | 先清零裸配对并修复词法器，否则 `file.open()` / `Platform.cpp` 会引发上百条误报 |
| **必须先后** | `Task 4a-1`（`SocketGuard` 全覆盖）→ `T3` | 先清零 `HttpFacesServer.cpp` 裸 socket 再开扫描 |
| **必须先后** | `Stage 1` 全部收口 → `Task 2.2`（`native_face_bridge.cpp` 拆分） | 待 `Engine::Options` / `maxFrames_` 定型后再拆 JNI |
| **必须先后** | `Task 4a-2`（停用旧 Win UI）与 `Task 6.3`（更新文档 + `ServerSettingsTab.tsx:605` tooltip）联动 | `WinConfig.h` 与 7 份文档统一维持 `kLogFileSetCount = 4` 向后兼容口径 |
| **必须同提交** | `Task 2.2`: `native_face_bridge.cpp` + 新建 bridge 文件 + `cmake/android.cmake:17, 42` + `.github/workflows/ci.yml:681–690` + `NativeFaceBridgeJniContractTest.java` | 遗漏任意一处都会导致合同测试或 CI JNI 语法检查失败 |
| **必须同提交** | `Task 4b` / `Task 4c`: 拆分后的 `.cpp` 必须同时登记进 `cmake/windows.cmake` **与** `cmake/linux.cmake` | 遗漏 `cmake/linux.cmake` 会导致 `linux_local_service` 链接报未定义符号 |
| **必须互斥** | `Stage 1` 内 7 个微任务（共用 `Engine.h`/`Engine.cpp`）；`Task 2.1a`/`2.1b`（共用 `MainActivity.java`）；`Task 5b` 与 `Stage 6` | 严禁同文件双分支并行；脚手架重构与大批量文档移动分批进行 |
| **可以并行** | `Task 2.3`（Java 模型管理）∥ `Stage 3`（Web SPA）∥ `Task 5b`（`scripts/` 模块化） | 目录与构建链完全隔离，可独立提交验收 |

---

## 3. 分阶段原子微任务 SOP

### Stage 1：C++ 核心引擎修复（最高优先级）

#### Task 1.1：清理死字段并实装 `maxFrames_` 帧数上限（方案 A）
- **Allowlist**：`src/cpp/include/Engine.h`、`src/cpp/src/Engine.cpp`、`src/cpp/main.cpp`、`tests/cpp/test_engine.cpp`。
- **精确改动步骤**：
  1. 在 `src/cpp/include/Engine.h`:
     - 删除死字段 `lastDetStartMs_`（:581）与 `lastRecStartMs_`（:584）及其过期注释。
     - 将 `int maxFrames_ = 0;`（:595）改为 `std::atomic<int> maxFrames_{0};`（注意 `std::atomic` 不可拷贝，检查 `Engine` 本身已不可拷贝）。
     - 修改 `setMaxFrames(int max)`（:346）：
       ```cpp
       void setMaxFrames(int max) { maxFrames_.store(max > 0 ? max : 0, std::memory_order_relaxed); }
       ```
       同步移除“只写不读”的旧警示注释，改写为准确契约注释。
  2. 在 `src/cpp/src/Engine.cpp:698–756`（`Engine::run()`）：
     - 在 `while (isRunning_)` 之前声明 `int processedFrames = 0;`。
     - **致命坑位规避**：原第 735–743 行的 `MOTION_TRIGGERED` 分支在发布 `"WAITING"` 后直接 `continue;`，会导致循环尾不计数、永不退出！必须改写为 `if / else` 结构，仅当 `!processed` 时才 `continue;`：
       ```cpp
       if (!processed) {
           std::this_thread::sleep_for(std::chrono::milliseconds(5));
           continue;
       }
       if (currentMode_ == MonitoringMode::MOTION_TRIGGERED && !motionDetector_->detect(frame)) {
           pipeline::FrameOutcome outcome;
           outcome.renderFrame = frame.clone();
           cv::putText(outcome.renderFrame, "WAITING", cv::Point(20, 40),
               cv::FONT_HERSHEY_SIMPLEX, 1.0, cv::Scalar(0, 255, 0), 2);
           publisher_->publish(std::move(outcome));
       } else {
           processFrame(frame, decodeMs);
       }
       consecutiveErrors = 0;
       ++processedFrames;
       const int limit = maxFrames_.load(std::memory_order_relaxed);
       if (limit > 0 && processedFrames >= limit) {
           isRunning_ = false;
           break;
       }
       ```
     - **红线**：达上限退出时**只置 `isRunning_ = false` 并 `break`，严禁调用 `stop()`**（否则会清空 `initialized_` 并关闭可复用的外部输入通道）。
  3. 在 `src/cpp/main.cpp:1377–1393`：
     - **已拍板唯一方案**：当提供了 `argc > 4` 时，用 `std::stoi(argv[4], &pos)` 严格解析整个字符串（`pos == std::strlen(argv[4])`）且检查 `maxFrames > 0`；解析失败或 `<= 0` 时向 `std::cerr` 打印明确错误与用法（提示正整数）并直接 `return 2;`，删除静默 `catch (...) {}`。
  4. 在 `tests/cpp/test_engine.cpp` 新增 GoogleTest 用例：启用外部输入、`setMaxFrames(3)`、推入并驱动 5 帧，断言 `run()` 仅处理 3 帧即自动返回，且未清零初始化状态（仍可安全查询 `getTrackViews()`）。
- **验证命令与通过标准**：
  - 构建：`cmake --build <build-dir> --target core_unit_tests core_gtest_tests rk3288_cli`
  - 运行：`ctest --test-dir <build-dir> -R '^(core_unit_tests|core_gtest_tests)$' --output-on-failure`（全部通过，无新增跳过）。

#### Task 1.2：核心引擎高危缺陷止血与 `detThrottleMode_` 接线
- **Allowlist**：`src/cpp/src/FaceSearch.cpp`、`tests/cpp/test_face_search.cpp`、`src/cpp/src/FaceInferencePipeline.cpp`、`tests/cpp/test_face_infer_pipeline.cpp`、`src/cpp/src/Storage.cpp`、`src/cpp/include/pipeline/ResultPublisher.h`、`src/cpp/src/pipeline/ResultPublisher.cpp`、`tests/cpp/test_result_publisher.cpp`、`src/cpp/include/FrameInputChannel.h`、`src/cpp/src/FrameInputChannel.cpp`、`src/cpp/include/Engine.h`、`src/cpp/src/Engine.cpp`、`tests/cpp/test_engine.cpp`。
- **精确改动步骤（建议按 1.2.1 → 1.2.4 顺序改完逐一编译测试）**：
  1. **`1.2.1` `FaceSearch.cpp` 严格弱序 & ARMv7 NEON 对齐优化（`P-CPP-11`, `P-CPP-15`）**：
     - **已拍板唯一方案（量化桶严格弱序）**：修改 `src/cpp/src/FaceSearch.cpp:228–243`（需 `#include <cmath>`），先将非有限值（`!std::isfinite`）排在有限值之后；当 `eps > 0.0f` 时在预计算字段或比较器中将分数转为 `const long long qa = std::llround(static_cast<double>(a.score) / static_cast<double>(eps));`，先按 `qa != qb ? qa > qb` 排序，量化桶相同时再按 `a.index < b.index` 打破平局（`eps == 0.0f` 时直接比较 `a.score != b.score ? a.score > b.score : a.index < b.index`）。保留 `tests/cpp/test_face_search.cpp:146–240` 全部已有断言通过，并新增三元传递性边界用例（构造相邻差值约 `0.6 * eps` 的 `A/B/C` 候选，断言满足严格弱序无环）。
     - `dotProductNeon` / `l2NormNeon`（`FaceSearch.cpp:40–80`）：移除 16 字节对齐失败就退化标量的判断（`if (!aligned) return dotProductScalar(...)`），保留 `alignof(float) == 4` 前提注释，直接使用 `vld1q_f32` 执行 NEON 向量加载并保持标量尾循环不变。
  2. **`1.2.2` Linux x86_64 ABI 修正与 `Storage.cpp` 无异常重写（`P-CPP-12`, `P-CPP-13`）**：
     - 修改 `src/cpp/src/FaceInferencePipeline.cpp:119–131` `currentAbiString()`：
       ```cpp
       #if defined(__aarch64__)
           return "arm64-v8a";
       #elif defined(__arm__)
           return "armeabi-v7a";
       #elif defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
           return "windows-x64";
       #elif defined(__linux__) && defined(__x86_64__)
           return "x86_64";
       #elif defined(__i386__) || defined(_M_IX86)
           return "x86";
       #else
           return "unknown";
       #endif
       ```
     - **致命坑位（测试同步必改）**：同步更新 `tests/cpp/test_face_infer_pipeline.cpp:876, 932, 1081` 三处调用 `runFaceInferOnce()` 且在 manifest 硬编码 `"windows-x64"` 的测试，抽一个编译期常量 `kHostAbi`（`_WIN32` 为 `"windows-x64"`，`__linux__ && __x86_64__` 为 `"x86_64"`，`__aarch64__` 为 `"arm64-v8a"`，`__arm__` 为 `"armeabi-v7a"`）。**严禁修改第 `814, 819, 856` 行显式传参 `"windows-x64"` 给 `applyFaceProfileToRequest` 的跨平台测试！** 并补 1 条验证本机 ABI 通过、异架构拒绝的单测。
     - 统一 `src/cpp/src/Storage.cpp:20–35` `ensureDirectory()`：删除 `#ifdef _WIN32` 分支，全平台统一无异常实现：
       ```cpp
       if (path.empty()) return false;
       std::error_code ec;
       const std::filesystem::path p(path);
       if (std::filesystem::exists(p, ec)) {
           return !ec && std::filesystem::is_directory(p, ec) && !ec;
       }
       std::filesystem::create_directories(p, ec);
       return !ec && std::filesystem::is_directory(p, ec) && !ec;
       ```
  3. **`1.2.3` `ResultPublisher` 单调钟 & `FrameInputChannel` 关闭唤醒（`P-CPP-08`, `P-CPP-10`）**：
     - 修改 `src/cpp/include/pipeline/ResultPublisher.h:56–62` 与 `src/cpp/src/pipeline/ResultPublisher.cpp:14–65`：
       - **致命坑位**：不能简单把 `0` 哨兵直接换成 `steady_clock`（刚开机/容器启动不足 2000ms 时 `now - 0 <= 2000` 会吞掉首帧回调），且 `tests/cpp/test_result_publisher.cpp:24, 50, 76` 会主动传入 `outcome.events[0].timestampMs`。必须为 5 个节流通道各配布尔首帧标记（`hasLastNoFace_`, `hasLastUnknown_`, `hasLastVerified_`, `hasLastPending_`, `hasLastMulti_` 初值 `false`），判据写 `if (!hasLastNoFace_ || now - lastNoFaceMs_ > 2000)`；`outcome.events` 为空或 `timestampMs == 0` 时改取 `std::chrono::steady_clock::now()` 毫秒数。在 `tests/cpp/test_result_publisher.cpp` 新增低单调时间戳（如 `100ms`）首帧必发测试。
     - 修改 `src/cpp/include/FrameInputChannel.h` 与 `src/cpp/src/FrameInputChannel.cpp:38–43, 101–127`：
       - 增加私有成员 `bool closed_ = false;` 与公有方法 `void close()`、`void reopen()`：`close()` 锁内 `closed_ = true;` 后调 `cv_.notify_all();`；`reopen()` 锁内 `closed_ = false;`；`clear()` 也于释放帧后 `cv_.notify_all();`；`waitPop()` 谓词加入 `closed_ || pred()`，当退出等待是因为 `closed_` 且通道无帧时立即返回 `false`。
       - 在 `Engine::stop()`（`Engine.cpp:1615–1617`）先调用 `externalInput_->close();` 再 `clear()`；在 `Engine::run()`（`Engine.cpp:676` 附近）循环启动前调用 `if (externalInput_) externalInput_->reopen();`。
  4. **`1.2.4` 真正接线 `detThrottleMode_` 检测节流（`P-CPP-14`）**：
     - 在 `Engine.h` 私有成员区新增推理线程局部节流状态 `bool hasLastDetTime_ = false; long long lastDetSteadyMs_ = 0; std::uint64_t appliedDetThrottleGen_ = 0;` 与 `std::atomic<std::uint64_t> detThrottleGen_{0};`。在 `updateInferenceThrottle()` / `updateDetectionThrottle()` 写入原子值后执行 `detThrottleGen_.fetch_add(1, std::memory_order_release);`。
     - 在 `src/cpp/src/Engine.cpp:1250–1297` `runRealtimeDetect()` 中严格按顺序实现（**严守 4 条不变量**）：
       1. **必须先完成** `if (!pipe)` 与 `if (!snap || !snap->effective || !snap->detector)` 检查（模型缺失时绝不能走节流返回）。
       2. 读取节流代数 `const std::uint64_t gen = detThrottleGen_.load(std::memory_order_acquire);`，若 `gen != appliedDetThrottleGen_` 则重置 `hasLastDetTime_ = false; appliedDetThrottleGen_ = gen;`。
       3. 若 `detThrottleMode_.load() != InferenceThrottleMode::Off`（**红线：C++ 侧对 `Manual` 与 `Auto` 均按 `detIntervalMs_.load()` 统一节流，严禁自造动态帧率反馈算法**，自适应在 Java 侧）且 `hasLastDetTime_` 为真，检查当前单调毫秒与 `lastDetSteadyMs_` 差值 `< detIntervalMs_.load()`：命中则 **设置 `setRealtimeReason("ok");`，保持 `outFaces.clear(); detectionRan = false;` 并 `return true;`**（**严禁返回 `false`**，否则 `processFrameRealtime():1234` 会清空 `currentTracks_` 导致画框闪烁！）。
       4. 未跳过并成功执行 `snap->detector->detect(...)` 后记录 `hasLastDetTime_ = true; lastDetSteadyMs_ = nowMs;`。
     - 在 `tests/cpp/test_engine.cpp` 新增单测（复用 `ScriptedDetector` 统计 `detect` 调用次数）：启用 `updateDetectionThrottle("manual", 500)` 连喂两帧含人脸图像，断言第 2 帧跳过检测（检测调用次数为 1）、`getTrackViews()` 轨迹仍保留不清空；等待/切换回 `"off"` 后恢复检测。
- **验证命令与通过标准**：
  - `ctest --test-dir <build-dir> -R '^(core_unit_tests|face_infer_unit_tests|core_gtest_tests)$' --output-on-failure` 全绿。

#### Task 1.3a：纯函数 `compositeFrame` 消除 `renderResults()` 双绘制与 1px 残影（`P-CPP-02`）
- **Allowlist**：`src/cpp/src/Engine.cpp`、`tests/cpp/test_engine.cpp`。
- **精确改动步骤**：
  1. 在 `src/cpp/src/Engine.cpp` 匿名命名空间提取静态辅助函数：
     ```cpp
     cv::Mat compositeFrame(const cv::Mat& baseFrame, const std::vector<pipeline::TrackView>& tracks) {
         if (tracks.empty()) return baseFrame;
         cv::Mat out = baseFrame.clone();
         Engine::drawTracks(out, tracks);
         return out;
     }
     ```
  2. 修改 `Engine::renderResults()`（`Engine.cpp:1515–1588`），遵守**门外克隆底图 + 门内仅绘一次**轻量临界区规范：
     - 在 `identityEmitMu_` 门**外**：删除原本 `:1537–1545` 的门外 `drawTracks`。改为仅当 `!outcome.tracks.empty()` 时在门外执行一次 `cv::Mat drawBuf = processedFrame_.clone();`（无脸帧不发生拷贝），并保留校验①。
     - 进入 `identityEmitMu_` 门**内**：先跑 `onBeforePublishLocked()` 与校验②（`if (snapshotIdentityVer != identityVersion_.load(std::memory_order_acquire)) clearStableIdentities(outcome.tracks);`）；随后设置 `if (!outcome.tracks.empty()) { Engine::drawTracks(drawBuf, outcome.tracks); outcome.renderFrame = std::move(drawBuf); } else { outcome.renderFrame = processedFrame_; }`，再调用 `publisher_->publish(std::move(outcome));`。
  3. 核对 `tests/cpp/test_engine.cpp:1712`（`FACE-PIPE-017`）无需放松直接通过，并在该用例末尾或相邻用例补断言：门内撤销后不仅顶边变红，外圈更不会残留 1px 绿色像素。
- **验证命令**：构建并运行 `core_gtest_tests`。

#### Task 1.3b：`ScopedFile` / `ScopedFd` 落地替换裸 `fopen` / `open`（`P-CPP-03`, `P-CPP-05`）
- **Allowlist**：`src/cpp/include/ScopedFile.h`（待新建）、`src/cpp/include/ScopedFd.h`（待新建）、`src/cpp/src/pipeline/PerfReporter.cpp`、`src/cpp/src/MppDecoder.cpp`、`src/cpp/src/NativeLog.cpp`。
- **精确模板**：
  - `ScopedFile.h`（`namespace rk_core`，`#include <cstdio>`）：禁用拷贝；支持移动构造/移动赋值；提供 `FILE* get() const noexcept`、`void reset(FILE* fp = nullptr) noexcept`（释放旧非空句柄 `std::fclose`）、`explicit operator bool() const noexcept`。
  - `ScopedFd.h`（`namespace rk_core`，POSIX 下 `#include <unistd.h>`，`#if !defined(_WIN32)`）：`int fd_ = -1`；禁用拷贝；支持移动；`reset(int fd = -1)` 在 `fd_ >= 0` 时调用 `::close(fd_)`。
  - **替换清单**：`PerfReporter.cpp:71–78`、`MppDecoder.cpp:103, 266` 改用 `ScopedFile`；`NativeLog.cpp:133–150, 278–279` 改用 `ScopedFd`。
  - **注意**：本微任务先不改 `scripts/testing/raii.py`（留待 `Task 4a-1` 的 `Platform.cpp` 也完成替换且升级词法器后再统一开扫描）。
- **验证命令**：构建并运行 `core_unit_tests`、`core_gtest_tests`（Linux 下另验证 ARM 交叉编译不含语法错误）。

#### Task 1.3c：核心库日志通道收敛 `rklog` 与静默 `catch` 清理（`P-CPP-06`）
- **Allowlist**：`src/cpp/src/VideoManager.cpp`、`src/cpp/src/BioAuth.cpp`、`src/cpp/src/YoloFaceDetector.cpp`、`src/cpp/src/Engine.cpp`（仅 `:591–647, :696, :1623` 非 CLI 路径）。
- **精确改动步骤**：
  1. 将 4 个文件中的库侧 `std::cerr` / `std::cout` 全部替换为 `rklog::logInfo` / `logWarn` / `logError`（必须保留 `VideoManager::sanitizeUriForLog` 路径脱敏逻辑，禁止打印明文凭据）。
  2. 修改 `VideoManager.cpp:590, :874` 两处空 `catch (...) {}`：改为分别捕获 `const std::exception& e` 记录 `rklog::logWarn("VideoManager", __func__, std::string("...") + e.what())` 与 `catch (...)` 记录固定告警文本。
- **验证命令**：`core_unit_tests`、`core_gtest_tests`。

#### Task 1.3d：`src/cpp/main.cpp` CLI 子命令拆分（`P-CPP-07`）
- **Allowlist**：`src/cpp/main.cpp`、`src/cpp/cli/cli_commands.h`（待新建）、`src/cpp/cli/cmd_analyze.cpp`（待新建）、`src/cpp/cli/cmd_face_infer.cpp`（待新建）、`src/cpp/cli/cmd_baseline.cpp`（待新建）、`CMakeLists.txt`（仅更新 `add_executable(rk3288_cli ...)` 源文件清单）。
- **精确改动步骤**：
  1. 只将 5 个 CLI 子命令拆出至 `src/cpp/cli/`，保持 `rk3288_cli` 所有命令行参数、帮助文本与退出码 100% 不变。
  2. `main.cpp:616` 关于 `D3D11Renderer` 的注释暂随对应子命令迁移，留待 `Task 4a-2` 一并清理；**禁止触碰 `src/cpp/tools/inference_bench_cli.cpp`**。
- **验证命令**：构建 `rk3288_cli` 并运行 `--help` 与关键子命令烟测；运行 `core_unit_tests`、`core_gtest_tests`。

#### Task 1.3e：`BioAuth` 错误通道、`Engine::Options`、`EventManager` 可选化与 `currentTracks_` 快照演进（`P-CPP-04`, `P-CPP-09`）
- **Allowlist**：`src/cpp/include/BioAuth.h`、`src/cpp/src/BioAuth.cpp`、`src/cpp/include/Engine.h`、`src/cpp/src/Engine.cpp`、`docs/architecture/ARCHITECTURE.md`（仅 `:110`）、`tests/cpp/test_engine.cpp`。
- **已拍板唯一方案与硬红线**：
  1. **契约 #4（`BioAuth::verifyMulti`）**：在 `BioAuth.h` 中将 `struct FaceAuthResult` 保持不变，新增：
     ```cpp
     struct AuthOutcome {
         bool detected = false;
         std::vector<FaceAuthResult> faces;
     };
     AuthOutcome verifyMulti(const cv::Mat& frame, int maxFaces = 3, bool enableRecognition = true);
     ```
     在 `BioAuth.cpp:143–200` 实现新签名并同步更新唯一调用点 `Engine.cpp:781`。
  2. **清理死依赖（`EventManager` 已拍板保留类与单测）**：**不要删除 `EventManager.h/.cpp` 及 `tests/cpp/test_event_manager.cpp`**！仅将 `Engine::Engine(vm, ba, em)` 中 `em` 允许为 `nullptr`、默认无参构造传递 `nullptr` 解除对 `EventManager` 的必选初始化构造耦合；并在 `Engine.h` 新增 `struct Options`（含 `cascadePath`, `storagePath`, `cameraId`, `filePath`, `maxFrames`, `externalInputEnabled`）及 `bool initialize(const Options& opt)` 重载，**必须保留原有 `initialize(int, ...)` 与 `initialize(const std::string&, ...)` 两个重载**（避免破坏既有 2,228 行 `test_engine.cpp` 与 JNI 调用方）。
  3. **契约 #3（`currentTracks_` 快照化，严守 C++17 与并发红线）**：
     - 将 `Engine.h:590` `currentTracks_` 变为 `std::shared_ptr<const std::vector<pipeline::TrackView>> currentTracks_ = std::make_shared<const std::vector<pipeline::TrackView>>();`。
     - 读写统一经 C++17 自由函数 `std::atomic_load` / `std::atomic_store`（**严禁使用 C++20 `std::atomic<std::shared_ptr<...>>`**），`getTrackViews()` 返回 `*std::atomic_load(&currentTracks_)`。
     - **致命红线**：在 `renderResults()` 拷贝快照与读取 `identityVersion_` 的配对点、以及所有写端（`trackFaces` / `revokeTrackIdentitiesLocked` / `processFrameRealtime`）**必须继续保留 `tracksMu_` 保护，严禁删除 `tracksMu_` 或 `reenteredFromIdentityEmitGate`**！
     - 同步修正 `docs/architecture/ARCHITECTURE.md:110` 笔误为 `std::atomic_load` / `std::atomic_store`（C++17 语义）。
- **验证命令**：
  - `ctest --test-dir <build-dir> -R '^(core_unit_tests|core_gtest_tests|engine_run_reentry_behavior)$' --output-on-failure`
  - `node scripts/docs-sync-audit.js`（确认 `ARCHITECTURE.md` 修改符合规范）。

---

### Stage 2：Android 子系统修复

#### Task 2.1a：`MainActivity.java` 首轮减负（模型/注册 UI 抽离 + `JsonText` + 线程池托管）
- **Allowlist**：`src/java/com/example/rk3288_opencv/MainActivity.java`、`src/java/com/example/rk3288_opencv/EnrollmentAndModelUiController.java`（待新建）、`src/java/com/example/rk3288_opencv/JsonText.java`（待新建）。
- **精确改动步骤（已拍板唯一方案）**：
  1. 将 `MainActivity.java:3799–5208`“任务18 / #1 模型管理与人员注册”完整迁入 `EnrollmentAndModelUiController.java`，通过显式回调 `HostBridge` 接口与 `MainActivity` 通信（**禁止在控制器中直接持有 Activity 私有 View 字段**）。
  2. 将 `MainActivity.java:986` 的静态内部类 `JsonText` 逻辑迁入顶层 `JsonText.java`，**同时在 `MainActivity` 内保留同名薄静态委托方法**（**严禁破坏 `MainActivityJsonTextTest.java` 的现有签名与包名调用**）。
  3. 将 `MainActivity.java` 中的 18 处裸 `new Thread(...)` 收敛至 1 个命名单线程或双线程 `ExecutorService ioExecutor`（按任务类别区分模型 IO 与常规杂项），在 `onDestroy()` 中调 `ioExecutor.shutdownNow()`，所有回主线程的回调必须校验 `!isFinishing() && !isDestroyed()`。
- **验证命令**：`./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:assembleDebug :app:testDebugUnitTest :app:lintDebug`（重点核对 `MainActivityJsonTextTest`）。

#### Task 2.1b：`MainActivity.java` 二轮协调器拆分 + 流/异常处理清理
- **Allowlist**：`src/java/com/example/rk3288_opencv/MainActivity.java`、`src/java/com/example/rk3288_opencv/CameraSessionCoordinator.java`（待新建）、`src/java/com/example/rk3288_opencv/RtmpStreamCoordinator.java`（待新建）、`src/java/com/example/rk3288_opencv/LogViewerActivity.java`、`tests/unit/java/com/example/rk3288_opencv/MainActivityDisplayNameLifecycleTest.java`。
- **精确改动步骤**：
  1. 分别拆出 `CameraSessionCoordinator`（双相机控制器切换与启动门槛）和 `RtmpStreamCoordinator`（推流状态与统计），使 `MainActivity.java` 降至 `< 800` 行薄壳；同步调整（如有调用点变化）`MainActivityDisplayNameLifecycleTest.java`。
  2. 将 `MainActivity.java:2409–2541` 手工 close 流改为 `try-with-resources`，消灭 `:3432` 空 `catch (Exception ignored) {}` 与 `LogViewerActivity.java:343` `e.printStackTrace()`，全部统一经 `AppLog`（脱敏）记录。
- **验证命令**：`./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:assembleDebug :app:checkApkFaceModels :app:testDebugUnitTest :app:lintDebug`。

#### Task 2.2：`native_face_bridge.cpp` 拆分与 `g_previewWindow` 单点释放（硬依赖 Stage 1）
- **Allowlist**：`src/cpp/jni/native_face_bridge.cpp`、`src/cpp/jni/bridge_runtime.cpp`（待新建）、`src/cpp/jni/bridge_gallery.cpp`（待新建）、`src/cpp/jni/bridge_enrollment.cpp`（待新建）、`src/cpp/jni/preview.cpp`、`src/cpp/native-lib.cpp`、`cmake/android.cmake`、`.github/workflows/ci.yml`、`tests/unit/java/com/example/rk3288_opencv/NativeFaceBridgeJniContractTest.java`。
- **致命坑位与硬红线**：
  1. **必须保留 `src/cpp/jni/native_face_bridge.cpp`** 作为薄入口/回调注册层，仅将运行时、图库、注册三组实现体拆分至 `bridge_runtime.cpp`、`bridge_gallery.cpp`、`bridge_enrollment.cpp`。
  2. **必须同一提交内四处同步**：
     - 更新 `cmake/android.cmake` 第 `11–20` 行（`RK_JNI_GATE_FILES`）与第 `34–45` 行（`add_library(native-lib ...)`）两处源文件列表；
     - 更新 `.github/workflows/ci.yml:681–690` 的 `JNI_SOURCES` 数组，使文件数量与清单完全对齐 `cmake/android.cmake`；
     - 更新 `NativeFaceBridgeJniContractTest.java:517–730` 对 `native_face_bridge.cpp` 单文件读取（改为读取并拼接上述 4 个 bridge `.cpp` 文件源码再跑相同正则断言，保留第 133 行仓库根锚点检测不动）；
     - 保持 `src/cpp/native-lib-stub.cpp` 的导出签名与参数类型与 `NativeFaceBridge.java` 完全一致。
  3. **单点释放预览窗口**：在 `src/cpp/jni/preview.cpp` 暴露共享辅助函数 `void releasePreviewWindowLocked()`（或 `releasePreviewWindow()`），替换 `src/cpp/native-lib.cpp:51–53` 与 `preview.cpp:77–79` 两处重复 `ANativeWindow_release(g_previewWindow)`。
- **验证命令**：
  - `./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest`（重点确认 `NativeFaceBridgeJniContractTest` 与 `NativeLibStubCoverageTest` 全绿）
  - `node --test tests/scripts/jni-sync-audit.test.js tests/scripts/jni-stub-init-contract.test.js`

#### Task 2.3：`FaceModelManager.java` 与单测拆分（可与 Stage 3 并行）
- **Allowlist**：`src/java/com/example/rk3288_opencv/FaceModelManager.java`、`ModelManifestParser.java`（待新建）、`ModelFileRollbackStore.java`（待新建）、`ModelActivationBridge.java`（待新建）、`tests/unit/java/com/example/rk3288_opencv/FaceModelManagerTest.java` 及对应 3 个拆分测试类（全在 `src/java/com/example/rk3288_opencv/` 与 `tests/unit/java/com/example/rk3288_opencv/`）。
- **精确改动步骤**：按“Manifest 解析”、“文件暂存与事务回滚”、“Native 激活与状态回报”拆为 3 个独立包内助手类，保留 `FaceModelManager` 原有公有方法签名向后兼容；同步将 3,479 行 `FaceModelManagerTest.java` 按对应 3 域拆出，全部保留原有用例与断言数不缩水。
- **验证命令**：`./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest :app:lintDebug`。

---

### Stage 3：Web SPA 前端修复（可与 Task 2.3 并行）

- **Allowlist**：`web/vite.config.ts`、`web/src/main.tsx`、`web/src/App.tsx`、`web/src/app/pages/ServerSettingsTab.tsx`、4 个新建 section 组件（位于 `web/src/app/pages/settings/`）、`src/win/app/webroot/`（Vite 构建自动生成目录，**严禁手工编辑内部混淆 JS**）。
- **精确改动步骤**：
  1. **`web/vite.config.ts:10–42` 分包与注释修正**：
     - 第 10 行注释“CivetWeb”改为 `HttpFacesServer`。
     - **Vite 8 / Rolldown 规范**：在 `build` 下按函数形式配置 `manualChunks(id)`（将 `node_modules/react/`、`node_modules/react-dom/`、`node_modules/react-router-dom/` 归入 `'vendor-react'`；将 `node_modules/antd/`、`node_modules/@ant-design/`、`node_modules/rc-` 归入 `'vendor-antd'`）。执行 `pnpm -C web build` 时若 Vite 8 / Rolldown 打印 `rollupOptions` 弃用提示，立即按报错改成对应 `rolldownOptions` 字段并消除警告；`server/preview/outDir` 保持不变。
  2. **`web/src/main.tsx` & `web/src/App.tsx` 修复 `setNotify` 时序与动态 Locale**：
     - **致命坑位**：在 React 中子组件 `SplashPage` 的 `useEffect` 先于父组件 `App` 的 `useEffect` 触发！因此**严禁**把 `App.tsx:96–100` 的 `setNotify(...)` 挪进 `App` 自己的 `useEffect`，而必须：
       1. 删除 `web/src/App.tsx:96–100` render 函数体内的 `setNotify(...)`；
       2. 在 `web/src/main.tsx` 中导入 `message`（from `'antd'`）与 `setNotify`（from `'./app/state/AppStore'`），在 `createRoot(...).render(...)` **之前**调用一次 `setNotify(...)`（这样 `SplashPage` 首帧挂载即可触发真实的提示，且 `AppStore.race.test.tsx` 在 Vitest 中不跑 `main.tsx`，仍安全保持默认 no-op）。
     - 删除 `web/src/App.tsx:3–4` 对 `antd/locale/en_US` 与 `antd/locale/zh_CN` 的顶层静态导入，改为在 `AntdAndRouteInner` 中以 `useState<Locale | undefined>(undefined)` + `useEffect` 按 `prefs.language` 动态 `import('antd/locale/en_US')` 或 `import('antd/locale/zh_CN')`，使用 `let cancelled = false;` 防止快速切换语言竞态覆盖。
  3. **拆分 `web/src/app/pages/ServerSettingsTab.tsx`（813 行）**：
     - 拆为 `ServiceNetworkSection.tsx`、`ModelThresholdSection.tsx`、`CameraUploadSection.tsx`、`SecurityCredentialSection.tsx` 4 个受控子组件（放于 `web/src/app/pages/settings/`）。
     - **致命坑位**：`Collapse` 的所有面板必须保留 `forceRender` 属性，确保未展开面板的表单字段照常挂载供 `form.validateFields()` 全量校验（见 `ServerSettingsTab.tsx:141`）。
     - `ServerSettingsTab.tsx:605` 日志上限 tooltip 文案中若有改动（随 `Task 4a-2`），统一按已拍板 `kLogFileSetCount = 4` 口径描述。
  4. **重建与预算验收**：运行构建自动刷新 `src/win/app/webroot/` 并核对结果。
- **验证命令与通过标准**：
  - `pnpm -C web lint && pnpm -C web test && pnpm -C web build && pnpm -C web bundle:check`（要求零 warning/error，且 `bundle:check` 输出 `PASS: 首屏 eager JS 总量 ... ≤ 预算 700 KB raw`）。
  - `pytest tests/scripts/test_build_web_budget.py`（若在完整环境可执行）。

---

### Stage 4：Windows / Linux 共用服务重构与旧 Win UI 停用

#### Task 4a-1：服务端全量 RAII 补齐（`P-WIN-03`, `P-WIN-06`）
- **Allowlist**：`src/win/src/HttpFacesServer.cpp`、`src/win/src/Platform.cpp`、`src/win/src/HttpFacesPoster.cpp`。
- **精确改动步骤**：
  1. `src/win/src/HttpFacesServer.cpp`：扩大 `:36` `SocketGuard` 作用域并覆盖 `:220` 监听 socket（bind/listen 失败出口自动关闭，成功创建线程或保存前按约定移交/守卫）、`:256` `stop()` 与 `:299` `acceptLoop()`，消除手动遗漏风险。
  2. `src/win/src/Platform.cpp:132–154`（`#else` POSIX 分支）：直接 `#include "ScopedFd.h"`（复用 `src/cpp/include/ScopedFd.h`，确认 `cmake/windows.cmake` 与 `cmake/linux.cmake` 均已包含 `${CMAKE_CURRENT_SOURCE_DIR}/src/cpp/include`），将 `fd` 与 `dirFd` 的两处裸 `::open`/`::close` 替换为 `rk_core::ScopedFd`（注意保留 `fsync(fd)` 后关闭 `fd` 再 `rename` 的原有精确顺序，可通过 `{ rk_core::ScopedFd fdGuard(...); ... }` 显式作用域控制）。
  3. `src/win/src/HttpFacesPoster.cpp:77–166`：在 Windows 分支引入局部轻量 `WinHttpHandle` 守卫（析构调 `WinHttpCloseHandle`）封装 `sess`/`conn`/`req`；在 `#else` Linux 分支引入局部 `CurlHandle` 与 `CurlSlist` 守卫（析构调 `curl_easy_cleanup` / `curl_slist_free_all`），消灭多出口手工释放。
- **验证命令**：构建并运行 `win_unit_tests` 与 `linux_local_service`（含 `linux_service_smoke`）。

#### Task 4a-2：彻底停用旧 Win UI、`D3D11Renderer` 与 `RenderMetricsLogger`（`P-WIN-04`）
- **已拍板唯一口径**：**维持 `WinConfig.h:257` `inline constexpr std::uint64_t kLogFileSetCount = 4;`（512 MiB 总预算 / 单文件生效上限保持 64 MiB）不变**，不改变任何线上配置钳制行为与数值单测断言；仅将注释与 UI/文档说明更新为“当前 3 份核心日志 + 1 份历史扩展预留，维持 4 份预算分母以保障向后兼容”。
- **Allowlist（精确穷尽清单，按此删改）**：
  - 删除源码：`src/win/app/win_camera_face_recognition_main.cpp`、`src/win/include/rk_win/D3D11Renderer.h`、`src/win/src/D3D11Renderer.cpp`、`src/win/include/rk_win/RenderMetricsLogger.h`、`src/win/src/RenderMetricsLogger.cpp`。
  - 修改 CMake：`CMakeLists.txt:94`（从 `RK_ENGINE_TARGETS` 移除 `win_camera_face_recognition`）；`cmake/windows.cmake:120–210, 369–374, 422–428, 489–491, 521, 530–538`（移除 `win_camera_face_recognition` 目标及其 `install`/`target_sources`/POST_BUILD 块，从 `win_unit_tests` 源文件移除 `RenderMetricsLogger.cpp` 并移除仅为它引入的 `dxgi` 链接）；`cmake/core.cmake:194`（从注释中移除 `win_camera_face_recognition`）。
  - 修改源码注释与文案：`src/win/include/rk_win/{WinConfig.h,LogRotation.h,EventLogger.h,FramePipeline.h}`、已拆分后的 `src/cpp/cli/`（原 `main.cpp:616` `D3D11Renderer` 注释）、`web/src/app/pages/ServerSettingsTab.tsx:605` tooltip（并重新 `pnpm -C web build && pnpm -C web bundle:check` 刷新 `src/win/app/webroot/`）。
  - 同步改造 3 处强耦合测试：
    1. `tests/scripts/test_build_cmake_contract.py:40`：将 `@pytest.mark.parametrize('target', ['win_local_service', 'win_camera_face_recognition'])` 改为仅测 `'win_local_service'`。
    2. `tests/win/test_log_rotation.cpp:18, 747–1023` 与 `tests/win/win_unit_tests_main.cpp:51`：移除 `#include "rk_win/RenderMetricsLogger.h"`、C 组 `RenderMetricsLogger` 4 条用例实现及运行器表注册（保留 A 组原语、B 组 `StructuredLogger` 与 `EventLogger` 用例 100% 不动）。
    3. `tests/win/test_win_json_config.cpp:1979–1980`：仅同步注释（`64 MiB` 边界与 `kLogFileSetCount = 4` 断言完全保留）。
- **验证命令与通过标准**：
  - `cmake --build <win-build> --config Release --target win_local_service win_unit_tests rk3288_cli`
  - `ctest --test-dir <win-build> -C Release -R '^win_unit_tests$' --output-on-failure`
  - `pytest tests/scripts/test_build_cmake_contract.py`
  - 若改动了 `ServerSettingsTab.tsx:605`：`pnpm -C web lint && pnpm -C web test && pnpm -C web build && pnpm -C web bundle:check`。

#### Task 4b：拆分 `WinJsonConfig.cpp` 与服务日志收敛 `StructuredLogger`（`P-WIN-01`, `P-WIN-05`）
- **Allowlist**：`src/win/src/WinJsonConfig.cpp`、`src/win/src/ConfigFileOps.cpp`（待新建）、`src/win/src/ConfigCryptoCodec.cpp`（待新建）、`src/win/src/ConfigValidator.cpp`（待新建）、`src/win/include/rk_win/WinJsonConfigInternal.h`（待新建内部头，**不改变 `WinJsonConfig.h` 公开 API**）、**`cmake/windows.cmake` 与 `cmake/linux.cmake`**、`tests/win/test_win_json_config.cpp`（及拆分出的 3 份单测）、`src/win/src/{DnnSsdFaceDetector.cpp,FaceRecognizer.cpp,ArcFaceWinRecognizer.cpp,FaceDatabase.cpp}`。
- **致命坑位**：
  - 新增的 3 个 `.cpp` 文件**必须同时加入** `cmake/windows.cmake`（`win_local_service` 与 `win_unit_tests` 等所有消费 `WinJsonConfig.cpp` 的目标）**和** `cmake/linux.cmake`（`linux_local_service` 第 30 行附近），缺一即导致跨平台链接失败！
  - `DnnSsdFaceDetector.cpp:73–76`、`FaceRecognizer.cpp:15–18`、`ArcFaceWinRecognizer.cpp:80, 100`、`FaceDatabase.cpp:71` 中的 `std::cerr`/`std::cout` 收敛为 `StructuredLogger` 或项目内脱敏日志调用（禁止打印密钥或原始人脸路径）。
- **验证命令**：Windows `win_unit_tests` 与 `core_gtest_tests`；Linux `linux_local_service`。

#### Task 4c：解耦 `FramePipeline.cpp`（`P-WIN-02`）
- **Allowlist**：`src/win/src/FramePipeline.cpp`、`src/win/src/CameraSwitchCoordinator.cpp`（待新建）、`src/win/src/RuntimeReloadCoordinator.cpp`（待新建）、**`cmake/windows.cmake` 与 `cmake/linux.cmake`**。
- **精确改动步骤**：
  1. 保持 `FramePipeline.h` 公共接口零变化，剥离 `startCameraWithRollbackLocked` / `findExactFormatIndexLocked` 至 `CameraSwitchCoordinator.cpp`，剥离 `reloadRuntime` / `checkModelManifestsLocked` 至 `RuntimeReloadCoordinator.cpp`。
  2. **同步登记**：将新 `.cpp` 同时加入 `cmake/windows.cmake` 所有消费 `FramePipeline.cpp` 的目标与 `cmake/linux.cmake:47`。
- **验证命令**：Windows `win_unit_tests`（重点看 `test_frame_pipeline_reload` 与 `test_http_faces_server`）；Linux `linux_local_service`。

---

### Stage 5：Linux 实机验收、工具链模块化与 CI 渐进收口

#### Task 5a：Linux V4L2/systemd 前置修复与实机验收（硬依赖 Stage 3 + Stage 4，含 `P-LNX-01`, `P-LNX-02`）
- **Allowlist**：`docs/guides/linux-service/rk-wcfr.service`、`docs/guides/linux-service-deploy.md`、`src/win/src/CameraSource.cpp`。
- **精确改动步骤**：
  1. 修改 `docs/guides/linux-service/rk-wcfr.service` 第 9–10 行附近，追加 `SupplementaryGroups=video`；同步在 `docs/guides/linux-service-deploy.md` 补充宿主机用户组权限检查说明。
  2. 修改 `src/win/src/CameraSource.cpp:131–143`（仅 `#else` Linux 分支，包含 `<linux/videodev2.h>`、`<fcntl.h>`、`<sys/ioctl.h>` 与 `ScopedFd.h`）：
     - 遍历 `/dev/video0..63`，用 `rk_core::ScopedFd` 只读非阻塞打开节点，调用 `ioctl(fd.get(), VIDIOC_QUERYCAP, &cap)`：仅当具备 `V4L2_CAP_VIDEO_CAPTURE` 且在声明 `V4L2_CAP_DEVICE_CAPS` 时未只报告 `V4L2_CAP_META_CAPTURE` 才收录，设备显示名优先用 `cap.card`。
     - 严格按 `src/win/include/rk_win/CameraSource.h:32–37` 核实的结构体字段（`int width; int height; int fps; std::wstring subtype;`）枚举填充 `d.formats`：通过 `VIDIOC_ENUM_FMT`（转 FourCC 宽串如 `L"MJPG"` / `L"YUYV"` 到 `fmt.subtype`）与 `VIDIOC_ENUM_FRAMESIZES`（`DISCRETE` 取宽高；默认/枚举 `fps` via `VIDIOC_ENUM_FRAMEINTERVALS`，缺省兜底 `30`）填充分辨率与帧率列表。
  3. 按 `docs/guides/linux-service-deploy.md` 在实机 Linux/ARM 硬件完成 V4L2 采集、`0600` 密钥落盘、`tests/scripts/linux_service_smoke.py` 与 `systemd` 部署验证（缺实机硬件时停止并如实标注阻塞边界，禁止伪造实机验收结论）。
- **验证命令**：WSL/Linux `cmake --build --preset linux --target linux_local_service && ctest --preset linux -R '^linux_service_smoke$' --output-on-failure`（注意无真实摄像头/端口冲突可能返回 77 跳过，须区分环境跳过与真机通过）。

#### Task 5b：脚本模块化、`refpath` 修复与个人路径去硬编码（可从 Stage 0 后并行推进，含 `P-TOOL-01`, `P-TOOL-02`）
- **Allowlist**：`scripts/docs-sync-audit.js`、`scripts/lib/docs-audit/*.js`（待新建）、`tests/scripts/docs-sync-audit-gate.test.js`、`scripts/clean-repo-junk.js`、`scripts/lib/clean-junk/*.js`（待新建）、`scripts/check-plan-freshness.js`、`tests/scripts/check-plan-freshness.test.js`。
- **精确改动步骤（全部已拍板）**：
  1. **模块化 `docs-sync-audit.js`（`1,829` 行）**：按职责拆分为 `scripts/lib/docs-audit/doc-meta.js`、`version-freshness.js`、`markdown-links.js`、`text-format.js`；原 `scripts/docs-sync-audit.js` 保留 CLI 入口并**全量透传原 `module.exports`（包括 `auditDocIndex`, `REPO_REF_PREFIXES` 等所有被测试 `require()` 的符号）**；**同步修改 `tests/scripts/docs-sync-audit-gate.test.js:50` 的 `createCleanFixture()`，增加目录递归复制把 `scripts/lib/docs-audit/` 一并拷入临时夹具 `scripts/lib/docs-audit/`**（否则隔离进程运行测试会立即报 `MODULE_NOT_FOUND`）。
  2. **修复 `docs-sync-audit.js` 的 `refpath` 相对路径误报**：修改 `auditRefPaths`（`docs-sync-audit.js:1225–1237`），当文件存在于 `path.resolve(repoRoot, path.posix.dirname(fromFile), r.path)` 时同样视为有效路径通过（兼容 `docs/index.md:115–116` 中的 `patterns/daily-triage.md` 等相对路径；**严禁修改 `docs/index.md` 的相对路径约定**）。
  3. **模块化 `scripts/clean-repo-junk.js`（`1,535` 行）**：拆出清理规则清单与安全执行器到 `scripts/lib/clean-junk/`，保持 `tests/scripts/clean-repo-junk-scan-ci.test.js` 100% 兼容通过。
  4. **移除 `scripts/check-plan-freshness.js:320, 331` 个人路径硬编码（已拍板唯一方案）**：删除 `resolveDefaultPlan()` 与 `%USERPROFILE%\.claude\plans\pending-only-2026-09-25.md`，将 `planPath` 默认值设为 `null`（显式必填 `--plan <path>`）；未传 `--plan` 时向 `process.stderr` 打印缺参报错与更新后的 `printHelp()` 并 `process.exit(1)`。核对 `tests/scripts/check-plan-freshness.test.js` 通过（并可补一条未传 `--plan` 退出码非零的 CLI 用例）。
- **验证命令与通过标准**：
  - `node --test tests/scripts/*.test.js`（全量通过）
  - `node scripts/docs-sync-audit.js`（不带 `--skip-links`，确保 `high: 0`、`medium: 0` 且 `docs/index.md` `refpath` 误报清零）。

#### Task 5c：`raii.py` 升级扩展（`T2`/`T3`）、资产清理与 CI 渐进转正
- **Allowlist**：`scripts/testing/raii.py`、`scripts/check-raii-violations.py`、`tests/scripts/test_raii_scanner.py`；清理 `original_civetweb.c`（须二次确认审计定位归档）；`graphify-out/`；`.github/workflows/ci.yml`（修改 CI 门禁前须单独报告并获用户确认）。
- **精确改动步骤**：
  1. **升级 `raii.py`（硬前置：必须在 `Task 1.3b + 4a-1` 已将 `NativeLog.cpp` 与 `Platform.cpp` 迁至 `ScopedFd` 之后执行）**：
     - **致命坑位 1（防 `.open()` 成员函数误报）**：先修改 `scripts/testing/raii.py:4` 的 `TOKEN` 正则加入 `->` 与 `.`（即在 `[A-Za-z_]\w*|[{}();]` 基础上纳入 `->|\.`）；识别调用 `tokens[index+1].group() == '('` 时，**必须先判前一个 token 不是 `.` 且不是 `->`**（否则 `ofstream::open` / `cv::VideoCapture::open` / `events.open` / `Socket::close` 会瞬间报出上百条假阳性！）。
     - **致命坑位 2（分族规则表与白名单作用域）**：用字典将 `CALLS` 分为 4 组各自对应白名单 wrapper 与 `reason`：`ANDROID_LOCK`（原 4 函数 ↔ `ScopedWindowLock`/`ScopedBitmapLock`，reason `BARE_ANDROID_LOCK`）、`FILE_HANDLE`（`fopen`/`fclose` ↔ `ScopedFile`，reason `BARE_FILE_HANDLE`）、`POSIX_FD`（`open`/`close` ↔ `ScopedFd`，reason `BARE_POSIX_FD`）、`SOCKET_HANDLE`（`socket`/`closesocket`/`closeSocket` ↔ `SocketGuard`，reason `BARE_SOCKET_HANDLE`）。注意 `scopes` 必须改为记录当前作用域所属的 wrapper 名栈，仅当命中的 wrapper 属于当前调用族时才放行。
     - **致命坑位 3（收紧扫描目录）**：修改 `scripts/check-raii-violations.py:19–27`，只扫描生产前缀 `("src/cpp/", "src/win/")` 并明确跳过 `"src/win/third_party/"`，不扫描 `tests/` 夹具。
     - **TDD 先补单测**：扩展 `tests/scripts/test_raii_scanner.py`（验证 `file.open(...)` / `obj->close()` **不报错**，裸 `fopen(...)` / `::open(...)` / `socket(...)` 必报，且分别只在各自 `ScopedFile`/`ScopedFd`/`SocketGuard` 内放行）。
  2. **资产清理与图谱刷新**：核实 `src/win/third_party/civetweb/LEDGER.md` 与历史审计记录确认已定位归档且无其他消费者后，移除根级重复 `original_civetweb.c`；主要代码改动合入后执行 `graphify update .`。
  3. **CI 渐进转正（`.github/workflows/ci.yml`）**：确认远端连续绿灯并获用户授权后：① 取消 `check_native_lib_compile`（:563–564）与 `build_rk3288_cli` 的 `continue-on-error: true`，并**同步更新 `:713–733` 的非阻断告警描述与检查 `:745–766` 的步骤摘要逻辑**；② 待 Linux 实机验收与 Web E2E 稳定后，再推进 `linux` / `linux-arm-cross` 必需化与 Web E2E 阻断化。
- **验证命令**：
  - `pytest tests/scripts/test_raii_scanner.py`
  - Windows PowerShell 下运行 `python scripts/check-raii-violations.py`（退出码 `0`，`violations=0`）。

---

### Stage 6：文档治理与卫生处置专项

- **互斥与依赖**：`Task 6.1`、`6.2` 需与 `Task 5b`（`docs-sync-audit.js` 模块化）分批串行，严禁同时改动目录与审计器；`Task 6.3` 与 `Task 4a-2`（停用旧 Win UI）同步联动。
- **精确改动步骤**：
  1. **`Task 6.1` — 清理历史台账的真实失效 `refpath`（`P-DOC-01`）**：
     - **Allowlist**：`CHANGELOG.md`、`CREDITS.md`（**不动 `docs/index.md:115–116`**）。
     - 修订 `CHANGELOG.md:133–155, 301`（说明历史迁出/已移除状态，去掉会触发 `refpath` 误报的失效裸反引号旧路径或加上文字括号标注“已迁至…”）与 `CREDITS.md:141`（去除将上游 ncnn `src/paramdict.cpp` 写成仓库前缀反引号，改写为“上游 ncnn 的 paramdict 实现”）。
  2. **`Task 6.2` — 归档 `docs/plans/` 根目录积压的历史计划（`P-DOC-02`）**：
     - **Allowlist**：`docs/plans/2026-07-*.md`（7 份 `status=snapshot`）、已确认完结的 2026-10 计划、`docs/plans/archive/`、`docs/index.md`。
     - 将 7 份 2026-07 `snapshot` 计划移至 `docs/plans/archive/`；逐一核对 2026-10 计划的真实验收完成态，仅将确认已完结者改为 `status=snapshot` 并移入 `docs/plans/archive/`，同步更新 `docs/index.md` 索引路径与历史表（保留本文件与未完结计划在 `docs/plans/` 根目录）。
  3. **`Task 6.3` — 停用旧 Win UI 联动契约/指南修订（与 `Task 4a-2` 同步，`P-DOC-03`）**：
     - **Allowlist**：`README.md`、`docs/guides/build-and-test.md`、`docs/capability-matrix.md`、`docs/security/face-db-encryption.md`、`docs/windows-web-spa/architecture.md`、`docs/windows-web-spa/feature_parity.md`、`docs/guides/windows-service/deploy_and_rollback.md`、`docs/windows-web-spa/config.schema.json`、`docs/windows-web-spa/openapi.yaml`。
     - 同步移除 `win_camera_face_recognition` 构建与回滚入口（`capability-matrix.md:22, 68`、`architecture.md:15`、`feature_parity.md:17`、`deploy_and_rollback.md:75–136`）；在 `config.schema.json:151`、`openapi.yaml:953, 960` 与 `face-db-encryption.md:194–195` 统一明确：**旧版 `render_metrics.jsonl` 已随旧 Win UI 下线，总预算 512 MiB 与分母 `/ 4`（3 份核心日志 + 1 份预留，单份生效上限 64 MiB）维持不变以保障既有配置平滑兼容**。
- **验证命令与通过标准**：
  - `node scripts/docs-sync-audit.js`（不带 `--skip-links`）：退出码 `0`，`high: 0`、`medium: 0`，且 `CHANGELOG.md` / `CREDITS.md` 零 `refpath`。
  - `node --test tests/scripts/config-contract.test.js tests/scripts/openapi-mirror.test.js`（全绿）。

---

## 4. 跨子系统架构演进与最优解路线（长期，Stage 1–6 稳定后推进）

> 以下议题涉及跨目录边界与长期演化，**严禁在 `Stage 1–6` 重构期间同步大搬家**，应在 `Stage 5a` / `Stage 6` 收口后再单独立项推进。

| 架构问题 | 不推荐方案（避坑） | 最优渐进解决方案 |
|---|---|---|
| **`P-ARCH-01` 双轨实时管线分裂** | 强行用 `Engine` 替代 `FramePipeline`（两者宿主生命周期与外部帧/HTTP 模型差异大，重写风险高） | **无状态内核下沉复用**：保持 `Engine` 与 `FramePipeline` 各自宿主外壳不变，先将 `ProfileWinRecognizer` 迁移复用 `rk_core::FaceSearchLinearIndex`，再让 `FrameProcessor` 接入 `rk_core::TrackCoordinator` 与 `InferenceThrottle`，统一两端防抖与节流语义 |
| **`P-ARCH-02` JSON 与日志重复建设** | 引入新第三方 JSON 库（增加供应链/编译/许可审查成本），或强行跨 C++/Java 共享同一日志库 | **先在 C++ 内部收敛**：待服务层稳定后，将现有无外部依赖的 `JsonLite` 下沉至 `src/cpp/` 替代手写 JSON 解析；Android 侧在 `MainActivity.JsonText` 独立后评估切向内置 `org.json.JSONObject`。日志保持三端门面，以静态门禁封堵 `cerr`/`cout`/`printStackTrace` 旁路 |
| **`P-ARCH-03` 配置多处镜像与伪开关** | 人工持续同步四处文档与代码 | **单一事实源 + 契约校验**：将 `acceleration.enableLibyuv` 等伪开关在 Schema/Web UI 显式降级为只读状态展示（或移除可写项）；以 `docs/windows-web-spa/config.schema.json` 为唯一事实源，扩展 `config-contract.test.js` 自动校验前后端字段对齐 |
| **`P-ARCH-04` `src/win/` 命名倒挂** | 当前直接重命名 `src/win/` → `src/service/`（会与 Stage 4/5 大量改动冲突并失效历史链接） | **稳定后双步迁移**：待 Linux 实机验收（`Stage 5a`）与文档归档（`Stage 6`）完成后，先引入 `rk_service` 命名空间别名与过渡头，再分批迁移目录并同步更新 CMake 与文档索引 |
