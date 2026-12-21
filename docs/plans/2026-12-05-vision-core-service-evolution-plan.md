<!-- DOCSYNC_DOC
type=plan
status=living
as_of=2026-12-17
-->

# 视觉识别核心与本地服务系统演进执行手册（M1–M4 · 面向弱执行模型 SOP 版）

> **For agentic workers / 执行器适配说明**：本手册专用于约束较弱执行模型 **`deepseekv4.1flash1017`（运行于 Claude Code Desktop / ccswitch / opencode go）** 按原子任务逐卡安全交付；兼容 `superpowers:subagent-driven-development`（每卡独立子代理实施 + 独立审校）或 `superpowers:executing-plans` 按复选框（`- [ ]` → `- [x]`）逐卡推进。动手改任何代码前，必须先完整阅读 [项目 AI 助手协作指南](../../AGENTS.md)、上游设计文档与本卡 Allowlist 全部文件。
>
> **Goal:** 在现有 `40b7c2fe`（`E2-1` 已完成、`E2-2` 进行中）基线上，按 `M1 → M2 → M3 / M4` 顺序完成架构解耦与契约闭环（`M1`）、内部全面去 `rk`/`rk3288` 硬件命名至 `vf` 前缀与推理/硬件后端注册表（`M2`）、基准驱动的向量检索 SoA/SIMD 与共享 JPEG 编码提速（`M3`），以及通用帧输入源、局域网强制鉴权运维、三端人脸图库 CRUD（含 Android `renameUserId` 与 Web 独立 `#/persons` 页）、Web 全站 i18n、Android 真后台隐藏预览（同步遮蔽识别文字）与活体独立门禁评测（`M4`）。
>
> **Architecture:** 承接 [2026-12-04 收口与演进手册](archive/2026-12-04-pr501-closure-and-post-stage6-evolution-plan.md) 的 `Track A-1` 与 `E1–E3`，先以 `M1` 清零核心对服务层反向依赖并收口 5 条架构契约；再以严格串行的 `M2` 一步完成内部 `vf` 中性化、服务目录迁至通用服务目录 `src/service/` 及 `InferenceBackendRegistry` 插件化（保留方案 A 外部兼容桥）；随后在干净架构上并行推进基准驱动的 `M3` 提速波与 `M4` 泛用拓展波，彻底避免先开发后大改名的二次返工。
>
> **Tech Stack:** C++17（MSVC VS2022 x64 `/MT` / GCC 13 / Android NDK）、CMake + Ninja / Presets、Android Java 11（Gradle 9.0 + Java 21 CI，`targetSdk 34`）、React 18 + TypeScript 5.9 + Ant Design 5.27 + React Router 7 + Vite 8 + Vitest 4 + Cypress 13（`pnpm 10.33.0`）、Python 3、Node.js 22。
>
> **Spec:** [2026-12-05 视觉识别核心与本地服务系统演进设计](../specs/2026-12-05-vision-core-service-evolution-design.md)（上游衔接：[archive/2026-12-04-pr501-closure-and-post-stage6-evolution-plan.md](archive/2026-12-04-pr501-closure-and-post-stage6-evolution-plan.md)）。

---

## 0. 执行模型硬性护栏（`deepseekv4.1flash1017` 必读，7 条强制规则）

> 以下 7 条铁律优先级高于任何临时判断，禁止以“顺手优化、我以为、差不多”为由绕过。

1. **单卡原子执行 + Allowlist 白名单死锁**：
   - 每次只接 **1 张任务卡**。编辑任何文件前，**必须先完整读取本卡 Allowlist 列出的全部已存在源码与测试文件**。
   - **严禁修改 Allowlist 之外的任何文件**。若发现修复必然波及 Allowlist 外超过 **3 个**文件，立即停止编辑并原样上报受影响路径等待裁决。
2. **先测试变红（RED）→ 最小修复（GREEN）铁律**：
   - 每张代码卡严格按 `Step 1（写失败测试）→ Step 2（跑出真实 FAIL）→ Step 3（最小实现）→ Step 4（跑出真实 PASS）` 执行。严禁先改实现后补测，严禁删除/放宽已有断言，严禁私加 `GTEST_SKIP`、`@Ignore` 或 `continue-on-error: true`。
3. **两击熔断机制（Stop & Escalate）**：
   - 同一个编译错误、链接错误或测试失败，连续修改尝试 **2 次** 仍未通过时，**立即停止编辑（禁止第 3 次盲试）**，原样输出：① 失败命令、② 关键报错原文、③ `git diff --stat`，交由人类或高阶模型接管。
4. **宿主与环境 5 条铁律**：
   - **Worktree 与脚本宿主**：Windows 下新建 git worktree 后，禁止从 WSL 对该 worktree 直接运行 `git` 或 RAII/Python 检查脚本，应在 **Windows PowerShell / Git Bash** 运行。
   - **Web 依赖红线**：`web/node_modules/` 含 Windows 原生绑定（`@rolldown/binding-win32-x64-msvc` 等），**严禁在 WSL/Linux 下对 `web/` 运行 `pnpm install`**！Web 的 `lint`、`test`、`build`、`bundle:check` 与 `scripts/run-web-e2e.ps1` 一律在 **Windows PowerShell（`pnpm 10.33.0`）** 执行。
   - **VS2022 参数与独立 TEMP**：使用 `Visual Studio 17 2022` 构建与 CTest 必须显式带 `--config Release` / `-C Release`；跑 `win_unit_tests` 前须先设置独立临时目录：`$env:TEMP = "$PWD\cache\reports\win-unit-tests-temp"; $env:TMP = $env:TEMP`。
   - **WSL PATH 净化与构建目录**：WSL 下运行 CMake/CTest 前**必先执行** `export PATH=/usr/bin:/bin:/usr/sbin:/sbin`（防误抓 Windows Anaconda 包）；构建目录一律置于 `cache/builds/` 下，严禁在仓库根建 `build/`。
   - **编码与 C++ 标准**：全仓固定 **C++17**、UTF-8；Python 文件读写与标准流显式 UTF-8；算法/JNI/硬件差异注释使用简体中文解释“为什么”。
5. **现场保护与 Git 禁令**：
   - 保留既有未提交改动 `M CLAUDE.md` 及其他并行会话在工作树中的未提交文件原样不动，**严禁修改、暂存、提交、revert 或 `git reset`**。
   - 严禁执行 `git add -A`、`git commit --no-verify`、`git commit --amend`、`git reset --hard`。每张卡仅列出待确认提交草案（Conventional Commits：英文 `type(scope): 中文描述`，≤ 72 字符，无末尾句号），**获得用户明确许可后才能执行 `git commit` / `git push`**；合入 `master` **仅允许 Squash and Merge**。
6. **文档门禁防错（极重要）**：
   - 严禁在仓库任何 `.md` 中写入 `file://` 链接、本机盘符或 WSL 绝对路径、正文散文日期行或全角字母数字空格。
   - 凡仓库中**尚未创建**的新文件或目标迁移后目录，未落地前**严禁在 `.md` 反引号内写成已知顶层目录+扩展名路径**（如不要在未创建前写成“顶层目录/子路径/NewFile.h”形式），一律使用**裸文件名**或“对应目录 + 裸文件名”表述，确保 `node scripts/docs-sync-audit.js --skip-links` 达到 `high=0, medium=0` 且 `refpath` 零新增告警。
7. **`M2-3` 目录迁移路径锚定守则**：
   - `M1` 与 `M2-1`～`M2-3a` 卡片使用当前仓库实测路径（`src/win/` 等）；`M2-3a` 完成服务目录迁移至通用服务目录 `src/service/` 后，`M2-4`、`M3` 与 `M4` 卡片一律以迁移后的新目录结构为基准（开工前先列新服务目录文件确认实际路径，**严禁向已迁出的旧 `src/win/` 目录新建或写回文件**）。

---

## 1. Global Constraints（全局工程红线）

1. **排除范围**：[桌面助手终端愿景](../designs/assistant-terminal-vision.md) 的三节点同步、设备锁/PIN、信息流、B站/微信桥及 RK3288 指纹 `/dev/sg0` 全量排除出本手册。
2. **零新增禁止依赖**：严禁引入第三方 JSON 库（继续复用零依赖 `JsonLite`）；严禁提前引入 `hnswlib`/`faiss`、无许可 `mjpg-streamer` 或未经实测对比的 TurboJPEG；严禁用 `Engine` 强替 `FramePipeline`。
3. **方案 A 去硬件命名边界**：
   - 内部命名空间统一迁移：`rk_core` → `vf_core`、`rk_win` → `vf_service`、`rklog` → `vflog`、`rk_accel` → `vf_accel`、`rk_wcfr` 并入 `vf_core`、`rk_jni` → `vf_jni`、`rk_facebridge` → `vf_facebridge`、测试命名空间同步迁为 `vf_test`/`vf_face_infer_test`/`vf_service_test`；CMake 核心与辅助库迁为 `vf_core`、`vf_libyuv`、CLI 目标 `rk3288_cli` → `vf_cli`；内部宏与选项主名迁为 `VF_*`。
   - 外部兼容桥**永久/过渡保留**：Android `applicationId` 与 Java 包名 `com.example.rk3288_opencv`（152 文件及现有 JNI 签名）**不变**；本地配置默认检查 `vf_service/config.json`，不存在而旧 `rk_wcfr/config.json` 存在时原地只读回退（**绝不自动搬迁或删除旧配置、旧 `.key` 与旧图库**）；环境变量优先 `VF_*` 回退 `RK_USE_*`/`RK_WCFR_*`；CMake 外部 `-DRK_*` 参数经兼容桥自动映射。
4. **安全与协议红线**：
   - 严守生物特征模板内存就地擦除（`FACE-ENROLL-009` / `eraseFaceSearchEntrySecrets`）与 `templateSpaceId` 路径防注入及空间隔离；
   - 默认 HTTP 仅监听 `127.0.0.1`；通过 `--host` 绑定非回环地址（局域网 IP / `0.0.0.0`）时，**必须强制配置非空 Bearer Token，否则拒绝启动**，并先更新已锁定的 [HTTP 认证授权模型](../security/auth-model.md)；
   - 缺模型不得静默回退 LBPH/LBP，必须保留 `AccelerationContract.h` 单行 `ACCEL_SELF_CHECK` 格式及 7 个固定 reason 码；
   - Web SPA 首屏 eager JS（`index.html` 静态 `module` script + `modulepreload` 共享 chunk）总字节预算硬顶为 **`700 KB` raw**（`web/scripts/check-bundle-budget.mjs`）；`tests/scripts/openapi-mirror.test.js` 的 `SEMANTIC_PINS` 严禁将 `/api/v1/faces`（当前帧快照）与人脸库混淆。
5. **实证与硬件诚实口径**：C++ 核心、CLI、服务与 Android/Web 测试均按各自框架（GoogleTest / 自定义 `bool` / JUnit / Vitest / Cypress / Node & Python 脚本）真跑实报；无真实硬件禁止宣称 `M4-7`（`Task 5a`）或真机性能已验收。

---

## 2. Review Focus（5 类已实证高危失守边界，对应任务卡死守）

> 每次审阅或自验必须核对以下 5 条高危红线已被对应卡片的自动化测试钉死：

1. **非回环 `--host` 缺 Token 静默匿名放行 & `PATCH` 漏过 CSRF 校验** → 归属 **`M4-2b`** 与 **`M4-3a`**：`HttpFacesServer.cpp` 默认允许空 `authToken_` 匿名访问且 `csrfCheckPasses` 仅检查 `POST`/`PUT`/`DELETE`。必须用单测钉死：`non_loopback_host_without_token_refuses_start`、`non_loopback_host_with_token_allows_authorized_host_and_blocks_mismatched_host`、`patch_method_requires_csrf_origin_and_token`。
2. **`FaceSearchLinearIndex` SoA 改造破坏 `assumeL2Normalized=true` 严格弱序或漏擦除对齐矩阵** → 归属 **`M3-1`**：`tests/cpp/test_face_search.cpp` 存在喂入非单位向量却置 `assumeL2Normalized=true` 验证严格弱序的既有单测（`TieEpsilonComparatorIsStrictWeakOrder`），若 `reset()` 强行归一化内部矩阵会直接破坏该用例；若仅擦除部分行指针则违背 `FACE-ENROLL-009`。必须保持 `assumeL2Normalized` 原有 `true`/`false` 语义，并在 `SoaMatrixZeroedOnResetAndDestruction` 验证整块 32B 对齐连续内存与 `ids_` 全量清零。
3. **Android `renameUserId` 裸改文件名导致模板与显示名 AAD 解密永久失效或崩溃撕裂** → 归属 **`M4-3b`**：`FeatureTemplateEncryptedStore.java` 中模板文件（`aad = userId || mv || sv`）与显示名文件（`aad = "NAM0" || sha256(personId)`）均将身份 ID 绑定进 AES-GCM AAD！简单对 `.bin`/`.enc` 做文件系统改名会导致永远无法解密。必须通过解密后按新 ID 重新加密落盘、校验、升级写回 `FREG2` 注册表并擦除明文 `byte[]`，且钉死 `renameUserIdReencryptsTemplateAndDisplayNameWithNewAad` 与 `renameUserIdRollbackOnRegistryFailureLeavesOldDataIntact`。
4. **Android `M4-5` 真后台服务缺 `FOREGROUND_SERVICE_CAMERA` / 隐藏预览漏遮识别文字 / 误断 RTMP 叠加** → 归属 **`M4-5`**：`targetSdk 34` 下无 `FOREGROUND_SERVICE_CAMERA` 与 `camera` 类型前台服务在退后台采流时会直接崩溃；`StatusService` 当前缺悬浮窗权限就 `stopSelf()`。必须用单元测试与 Manifest 静态契约测试钉死：Manifest 权限与 `LifecycleService` 绑定、隐藏预览下同步遮蔽 UI 识别结果文字（仅留运行状态）、以及 `HiddenPreviewKeepsRtmpOverlayActive`。
5. **Web 新增独立 `#/persons` 页与全站 i18n 击穿 `700KB` 首屏预算或破坏 `SEMANTIC_PINS`** → 归属 **`M4-3c`** 与 **`M4-4`**：新页面或完整词典若以顶层静态 import 打入主包会令 `bundle:check` 越过 `700KB` 预算；把“人员库”混入 `/api/v1/faces` 文案会破坏 `openapi-mirror.test.js`。必须用 `React.lazy` + 按语言动态拆分词典、`pnpm -C web bundle:check`（≤ 700 KB）、Cypress `#/persons` 与 `#/faces` 独立渲染断言钉死。

---

## 3. 全局执行顺序、依赖 DAG 与调度总表

```mermaid
flowchart TD
    B["基线 @ 40b7c2fe (E2-1 已合 / E2-2 起步)"] --> M1_0["M1-0: 承接 2026-12-04 手册 E2-2/E2-3/E1/E3/Track-A1"]
    M1_0 --> M1_1["M1-1: E4-1 下沉 3 适配器实现 + 契约 6 静态门禁"]
    M1_1 --> M1_2["M1-2: 契约 #2 compositeFrame 纯函数 DrawCommand"]
    M1_1 --> M1_3["M1-3: 契约 #3 g_previewWindow 单一持有者收口"]
    M1_1 --> M1_4["M1-4: 契约 #1 RAII 扩展 WinHTTP/libcurl/内存族"]
    M1_1 --> M1_5["M1-5: 契约 #5 FaceInferRequest 边界与符号可见性"]

    M1_2 --> M2_1["M2-1: 兼容桥就位 (env/vf_accel/CMake RK->VF/vf_checked_arith)"]
    M1_3 --> M2_1
    M1_4 --> M2_1
    M1_5 --> M2_1

    M2_1 --> M2_2a["M2-2a: 核心与核心测试内部命名 -> vf_core / vflog"]
    M2_2a --> M2_2b["M2-2b: 服务与服务测试内部命名 -> vf_service"]
    M2_2b --> M2_2c["M2-2c: Android JNI 内部与脚本内部命名 -> vf_facebridge / vf_jni"]
    M2_2c --> M2_3a["M2-3a: src/win 迁至 src/service + vf_cli + CMake/CI/Web路径同步"]
    M2_3a --> M2_3b["M2-3b: 清理纯内部兼容别名 + 防回流门禁 + graphify/文档同步"]
    M2_3b --> M2_4["M2-4: InferenceBackendRegistry 插件化 + MPP/SNPE 默认解耦"]

    M2_4 --> M3_1["M3-1: FaceSearch SoA 32B对齐矩阵 + x86 AVX2/SSE4.1 SIMD"]
    M3_1 --> M3_4["M3-4: 推理线程预算 + 预分配缓冲池调优"]
    M2_4 --> M3_2["M3-2: EncodedPreviewCache 帧级共享 JPEG + 去白框"]
    M3_2 --> M3_3["M3-3: 热路径去 clone + 按需 DrawCommand 渲染"]

    M2_4 --> M4_1a["M4-1a: IFrameSource/ICameraEnumerator 拆分 + Video/ImageSeq 源"]
    M4_1a --> M4_1b["M4-1b: RtspStreamSource 线程超时重连 + Schema source 段 + Web 联动"]
    M4_1b --> M4_2a["M4-2a: CLI 参数解析 + 翻转持久化 + ARM 服务构建解禁"]
    M4_2a --> M4_2b["M4-2b: --host 非回环强制 Bearer Token + auth-model 升级"]
    M4_2b --> M4_3a["M4-3a: FaceDatabase RKFDBSER2 + IRecognizer/REST CRUD + PATCH CSRF"]
    M2_4 --> M4_3b["M4-3b: Android renameUserId (模板+显示名 AAD 重加密迁移)"]
    M4_3a --> M4_3c["M4-3c: Web 独立 #/persons 懒加载页 + E2E"]
    M4_3c --> M4_4["M4-4: Web 全站中/英 i18n 收口"]
    M2_4 --> M4_5["M4-5: 服务端 --headless + Android LifecycleService 隐藏预览遮文字"]
    M4_5 --> M4_10["M4-10: 服务端 --headless 预览禁用（M4-5 后续）"]
    M2_4 -.-> M4_6["M4-6: 活体检测独立准入评测 (条件项)"]
    M2_4 -.-> M4_7["M4-7: Task 5a 真机验收 (硬件就绪触发)"]
```

| 波次 | 卡片 | 并行/串行纪律 | 前置依赖 | Allowlist 冲突提示 |
|---|---|---|---|---|
| **M1（解耦与契约）** | `M1-0` → `M1-1` → (`M1-2`..`M1-5`) | `M1-0` 按 2026-12-04 手册执行；`M1-1` 收口后 `M1-2`～`M1-5` 零文件交集可并行（单模型建议 `M1-2→M1-3→M1-4→M1-5`） | 基线 `40b7c2fe` + `E2-2` | `M1-1` 改 `CMakeLists.txt`/`cmake/`，必等 `E2-2` 收尾后开 |
| **M2（去硬件命名与后端）** | `M2-1 → M2-2a → M2-2b → M2-2c → M2-3a → M2-3b → M2-4` | **全阶段绝对串行，单卡一 PR，严禁与任何其它 C++/CMake PR 并发** | `M1-1`～`M1-5` 全部合入 | 每步跨全仓多处头文件与构建文件，只允许串行合入 |
| **M3（速度优化波）** | Track P1: `M3-1 → M3-4`；Track P2: `M3-2 → M3-3` | Track P1（核心检索/推理缓冲）与 Track P2（服务 JPEG 缓存/渲染）文件零交集可并行 | `M2-4` 合入 `master` | `M3-3` 亦触及 `Engine.cpp`，勿与 `M3-4` 同改 `Engine.cpp` |
| **M4（泛用与功能波）** | 服务/Web 轨：`M4-1a → M4-1b → M4-2a → M4-2b → M4-3a → M4-3c → M4-4`；Android 独立轨：`M4-3b`、`M4-5`、`M4-8（M4-3b 后续结构守卫）`、`M4-9（M4-5 后续退出语义与真机复验）`；服务端后续：`M4-10（M4-5 后续 --headless 预览禁用）` | Android 轨（`M4-3b`、`M4-5`）与服务/Web 轨文件零交集可完全并行（注意两卡不可同改 `MainActivity` / `EnrollmentAndModelUiController` 并发）；服务/Web 轨内按顺序串行避免 `config.schema.json`/`openapi.yaml`/Web 路由冲突 | `M2-4` 合入 `master`；`M4-5` 依赖 `M1-2`+`M1-3`；`M4-3c` 依赖 `M4-3a`；`M4-10` 依赖 `M4-5` | `M4-2b` 与 `M4-3a` 同改 `HttpFacesServer`，须串行；`M4-1b`～`M4-4` 均触及 Schema/Web，须串行 |
| **条件 / 硬件轨** | `M4-6`（活体评测）、`M4-7`（`Task 5a`） | 独立立项；不阻塞主线合入 | `M2-4`；`M4-7` 须真机与摄像头就绪 | 无硬件严禁开 `M4-7` |

> **合并进度（2026-12-17 核对）**：`M3-1`～`M3-4` 已随 PR #519（squash `63e5555`）合入；`M4-1a`～`M4-5` 已随 PR #520（squash `88ec3eb`）合入；`M4-3c` 随 PR #521（squash `f8c182a`）、`M4-4` 随 PR #522（squash `f61cbf5`）合入；`M4-8`、`M4-9` 纯代码子项与 `M4-10` 已随 PR #523（squash `f0ba686`，17 项 CI 全绿）合入。`M4-9` 真机复验部分与 `M4-7` 仍为条件/硬件触发项；`M4-6` 已于 2026-12-12 开工（接口与门禁契约，2/5），但于 2026-12-17 按用户决定暂停且未完成（缺模型权重与 spoof 集，恢复后继续 Step 3–5）。各卡完成记录只保留当时验证读数，合并去向以本段与各卡 Step 5 备注为准。

---

## 4. Milestone M1：架构解耦基石与契约闭环

### Task M1-0：收口 2026-12-04 手册既有前置卡片 `[承接过渡卡]`

- **前置依赖**：`E2-1` 已提交于 `40b7c2fe`，当前分支正在推进 `E2-2`。
- **职责**：不重复抄写上游手册步骤，直接按 [2026-12-04 收口与演进手册](archive/2026-12-04-pr501-closure-and-post-stage6-evolution-plan.md) 完成以下既定前置卡（各自沿用该手册原 Allowlist 与 RED/GREEN 验收命令）：
  - [x] 完成 `Task E2-2`（生产目录日志旁路静态门禁）
  - [x] 完成 `Task E2-3`（Android `JsonText` 与 `AndroidEnrollmentRepository.java` 评估拆解）
  - [x] 完成 `Task E1-1` + `E1-2`（`enableLibyuv` 伪开关降级 + 四端配置契约全字段校验）
  - [x] 完成 `Task E3-1` → `Task E3-2`（`ProfileWinRecognizer` 接入 `FaceSearchLinearIndex`、`FrameProcessor` 接入 `TrackCoordinator` 与 `InferenceThrottle`）
  - [ ] 按授权推进 `Track A-1`（`A1-1`～`A1-4` CI 门禁与 Action 升级）（2026-12-07 复核：`A1-1`/`A1-2`/`A1-4` 已完成，`A1-3` 未完成）

---

### Task M1-1：消除 `src/cpp/` 最后 3 处反向包含 + 落地契约 6 静态门禁（强化版 `E4-1`）

- **前置依赖**：`M1-0` 中 `E2-2` 与 `E3-2` 已合入（确保 `CMake` 接线稳定）。
- **Files / Allowlist:**
  - Create: 在 `src/cpp/include/internal/` 下新建 `CascadeDetectorCore.h`、`DnnSsdDetectorCore.h`、`LbphEmbedderCore.h`；在 `src/cpp/src/internal/` 下新建对应 `.cpp`；在 `scripts/` 下新建 `check-layer-deps.py`；在 `tests/scripts/` 下新建 `test_layer_deps.py`
  - Modify: `src/cpp/include/adapters/CascadeAdapter.h`、`src/cpp/include/adapters/DnnSsdAdapter.h`、`src/cpp/include/adapters/LbphAdapter.h`、`src/cpp/src/adapters/CascadeAdapter.cpp`、`src/cpp/src/adapters/DnnSsdAdapter.cpp`、`src/cpp/src/adapters/LbphAdapter.cpp`、`FaceDetector.h`、`DnnSsdFaceDetector.h`、`LbphEmbedder.h`、`FaceDetector.cpp`、`DnnSsdFaceDetector.cpp`、`LbphEmbedder.cpp`（以上 6 份为当时 `src/win/` 服务层文件，M2-3a 已迁至 `src/service/`）、`CMakeLists.txt`、`cmake/core.cmake`、`cmake/android.cmake`、`cmake/windows.cmake`、`cmake/linux.cmake`、`docs/architecture/ARCHITECTURE.md`、`.github/workflows/ci.yml`、`tests/scripts/workflow-blocking-gates.test.js`
  - Test: `tests/cpp/test_adapters.cpp`、`tests/win/test_lbph_embedder.cpp`、及新建 `test_layer_deps.py`
- **Interfaces:**
  - Consumes: `rk_core::FaceDetector`、`rk_core::Embedder` 抽象基类及现有 `rk_win::FaceDetector`、`rk_win::DnnSsdFaceDetector`、`rk_win::LbphEmbedder` 行为。
  - Produces: `rk_core::internal::CascadeDetectorCore`、`rk_core::internal::DnnSsdDetectorCore`、`rk_core::internal::LbphEmbedderCore`（由 `src/cpp/` 三适配器直接组合）；`src/win/` 原三头文件退化为兼容/别名包装或转发调用内部核心实现；`docs/architecture/ARCHITECTURE.md` 契约 6（禁止 `src/cpp/` 反向 `#include` 服务层头）。

- [x] **Step 1: 编写失败测试（RED）**
  - 在新建 `test_layer_deps.py` 中编写：扫描 `src/cpp/` 全部受跟踪 `.h`/`.hpp`/`.cpp`/`.cc`，检测任何包含 `"rk_win/` 或 `<rk_win/`（及迁移后服务头目录）的指令；存在即打印文件名/行号并退出非零；另含合成正反例（注释/字符串内允许，真实 `#include` 拦截）。
  - 在 `tests/cpp/test_adapters.cpp` 新增断言：`CascadeAdapter`、`DnnSsdAdapter`、`LbphAdapter` 头文件在仅传入 `-Isrc/cpp/include`（不传 `-Isrc/win/include`）时即可完成独立编译期实例化或接口调用（先构造一个不带 `-Isrc/win/include` 的编译探针确认当前因 `#include "rk_win/..."` 而失败）。
- [x] **Step 2: 运行测试确认失败（RED）**
  - Run: `python3 tests/scripts/test_layer_deps.py`（全仓扫描模式）及 `git grep -n "rk_win" -- src/cpp/`
  - Expected: FAIL，命中 `CascadeAdapter.h`、`DnnSsdAdapter.h`、`LbphAdapter.h` 共 3 个文件（7 处符号与 include）。
- [x] **Step 3: 最小实现下沉核心与落地契约 6（GREEN）**
  - 将 `FaceDetector.cpp`、`DnnSsdFaceDetector.cpp`、`LbphEmbedder.cpp` 中无平台 UI 耦合的 OpenCV 检测/特征实现抽入 `src/cpp/include/internal/` 与 `src/cpp/src/internal/`（命名空间 `rk_core::internal`）；
  - 修改 `CascadeAdapter.h`、`DnnSsdAdapter.h`、`LbphAdapter.h` 仅包含内部核心头，彻底清除 `rk_win/` 引用；
  - 将 `src/win/` 下对应 3 个文件改为薄转发/继承或复用内部核心（维持 `src/win/` 现有签名 `rk_win::FaceDetector` / `DnnSsdFaceDetector` / `LbphEmbedder` 对服务层与 `tests/win/` 调用方零破坏）；
  - 同步更新 5 份 CMake（及 `.github/workflows/ci.yml` 的 `unit-tests` 共享源检查列表与 JNI 语法检查 include 边界），注意保持 `cmake/linux.cmake` 不把服务子目录头路径混入 `linux_local_service`；
  - 在 `docs/architecture/ARCHITECTURE.md` 新增 **契约 6：单向分层依赖（禁止核心层反向包含服务层）**，并将 `check-layer-deps.py` 接入 `.github/workflows/ci.yml` 的 `repo-hygiene` 阻断门禁（同步更新 `tests/scripts/workflow-blocking-gates.test.js`）。
- [x] **Step 4: 全端验证通过（GREEN）**
  - WSL（先执行 `export PATH=/usr/bin:/bin:/usr/sbin:/sbin`）：`cmake --preset linux && cmake --build --preset linux -j "$(nproc)" --target core_unit_tests core_gtest_tests face_infer_unit_tests rk3288_cli linux_local_service && ctest --preset linux -R 'unit_tests|core_gtest_tests|linux_service_smoke' --output-on-failure`
  - Windows VS2022 Release：构建并跑 `win_unit_tests`、`core_unit_tests`、`core_gtest_tests`、`face_infer_unit_tests`、`rk3288_cli`
  - Android 桩与语法：`.\gradlew.bat --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest`
  - 门禁：`git grep -n "rk_win" -- src/cpp/`（必须 **0 命中**）、`python3 -m pytest tests/scripts/test_layer_deps.py -q`、`node --test tests/scripts/workflow-blocking-gates.test.js`
  - Expected: 全部 PASS，核心层对 `rk_win` 零引用。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`refactor(core,win): 消除核心适配器反向依赖并落地契约 6 门禁`

---

### Task M1-2：契约 #2 `Engine::compositeFrame()` 改造为纯函数 `DrawCommand` 输出

- **前置依赖**：`M1-1` 已合入。
- **Files / Allowlist:**
  - Create: 在 `src/cpp/include/pipeline/` 下新建 `DrawCommand.h`
  - Modify: `src/cpp/include/Engine.h`、`src/cpp/src/Engine.cpp`、`src/cpp/include/pipeline/ResultPublisher.h`、`src/cpp/src/pipeline/ResultPublisher.cpp`、`src/cpp/jni/preview.cpp`、`docs/architecture/ARCHITECTURE.md`
  - Test: `tests/cpp/test_engine.cpp`、`tests/cpp/test_result_publisher.cpp`
- **Interfaces:**
  - Consumes: `pipeline::TrackView`、`pipeline::FrameOutcome`。
  - Produces:
    - `struct DrawCommand { enum class Kind { Rect, Text }; Kind kind; cv::Rect rect; cv::Point origin; std::string text; std::array<uint8_t, 3> bgrColor; int thickness; double fontScale; };`
    - `static std::vector<pipeline::DrawCommand> Engine::compositeFrame(const std::vector<pipeline::TrackView>& tracks, bool isWaiting);`（纯函数，无 `cv::Mat` 像素写副作用）
    - `pipeline::FrameOutcome` 新增 `std::vector<pipeline::DrawCommand> drawCommands;`，`ResultPublisher` 在 `getRenderFrame()` 按 `seq` 惰性调用 `void pipeline::applyDrawCommands(cv::Mat& bgr, const std::vector<DrawCommand>& cmds)` 完成像素合成（并保证 `identityVersion_` 发布校验②语义与 `WAITING` 帧文字提示 100% 等价）

- [x] **Step 1: 编写失败测试（RED）**
  - 在 `tests/cpp/test_engine.cpp` 新增 `TEST(EngineCompositePure, ReturnsDrawCommandsWithoutMutatingFrame)`：输入 2 条轨迹（1 条已验证绿框、1 条未识别红框）及 `isWaiting=true` 场景，调用纯函数 `Engine::compositeFrame(tracks, isWaiting)` 断言返回精确 `DrawCommand` 列表（含矩形坐标、标签文本、BGR 颜色、WAITING 文本命令），且输入源像素矩阵内存逐字节不被修改。
  - 在 `tests/cpp/test_result_publisher.cpp` 新增测试验证发布时保留 `drawCommands` 与惰性/按需像素合成结果等价于原绿/红框渲染。
- [x] **Step 2: 运行测试确认失败（RED）**
  - Run: `ctest --preset linux -R 'core_gtest_tests|core_unit_tests' --output-on-failure`
  - Expected: FAIL，编译失败（`DrawCommand` / 纯函数签名尚未存在）。
- [x] **Step 3: 最小实现纯函数绘制命令与边界渲染（GREEN）**
  - 在 `src/cpp/include/pipeline/` 创建 `DrawCommand.h`；
  - 将 `src/cpp/src/Engine.cpp` 内原有 `cv::putText`（含 `WAITING` 分支）与 `cv::rectangle` 逻辑提取为无状态纯函数 `Engine::compositeFrame(tracks, isWaiting)` 返回 `std::vector<DrawCommand>`；
  - 在 `ResultPublisher` 中保存原始只读帧引用与 `drawCommands`，在 `getRenderFrame()`（按 `seq` 惰性合成并写时复制一次）及 JNI `preview.cpp`（包括 `preview_nativeGetRtmpFrame` 推流路径）边界完成像素叠加；**严格保留 `identityEmitMu_` 临界区内校验②的不可分身份清理语义**；
  - 更新 `docs/architecture/ARCHITECTURE.md` 契约 #2 与合规总表。
- [x] **Step 4: 验证通过（GREEN）**
  - Run: WSL 下构建并跑 `ctest --preset linux -R 'core_unit_tests|core_gtest_tests|engine_run_reentry_behavior' --output-on-failure`；Windows 下同跑 `core_unit_tests` + `core_gtest_tests` + `engine_run_reentry_behavior`。
  - Expected: 全数 PASS，`Engine` 撤销后不发射旧 `VERIFIED` 用例全绿。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`refactor(core,jni): 提取 compositeFrame 纯函数绘制命令收口契约 #2`

---

### Task M1-3：契约 #3 收口 `g_previewWindow` 与 `g_previewGeneration` 单一持有者

- **前置依赖**：`M1-1` 已合入。
- **Files / Allowlist:**
  - Create: 在 `src/cpp/include/` 下新建 `PreviewWindowHolder.h`
  - Modify: `src/cpp/include/jni_shared.h`、`src/cpp/native-lib.cpp`、`src/cpp/jni/preview.cpp`、`src/cpp/jni/engine.cpp`、`CMakeLists.txt`、`cmake/android.cmake`、`docs/architecture/ARCHITECTURE.md`
  - Test: `tests/cpp/test_resource_cleanup.cpp`、`tests/cpp/test_jni_exception_handling.cpp`
- **Interfaces:**
  - Consumes: `ANativeWindow*` 与代次计数语义。
  - Produces: `class PreviewWindowHolder`（封装互斥锁、内部引用计数获取 `ScopedWindowRef acquire(uint64_t* outGen = nullptr)`、`uint64_t reset(ANativeWindow* newWin)` 唯一析构/释放点、`void clear()`），彻底移除分散在 `native-lib.cpp` 与 `preview.cpp` 两处的裸 `ANativeWindow_release(g_previewWindow)`。

- [x] **Step 1: 编写失败测试（RED）**
  - 在 `tests/cpp/test_resource_cleanup.cpp` 编写纯 C++ 多线程测试（注入轻量测试替身 Release 计数器）：并发执行 `reset(winA)` → `acquire()` → `reset(winB)` → `clear()`，断言每个窗口句柄的 `release` 次数严格等于 `1 + acquire` 次数，且代次单调严格递增、无双重释放或悬空指针。
- [x] **Step 2: 运行测试确认失败（RED）**
  - Run: `ctest --preset linux -R 'core_gtest_tests|core_unit_tests' --output-on-failure`
  - Expected: FAIL，未定义 `PreviewWindowHolder`。
- [x] **Step 3: 最小实现单一持有者与文档同步（GREEN）**
  - 在 `src/cpp/include/` 新增 `PreviewWindowHolder.h`，在 `native-lib.cpp`（或持有者实现）实例化全局唯一 `g_previewHolder`；
  - 修改 `preview.cpp` 的 `preview_nativeSetPreviewSurface`、`preview_nativeRenderFrameToSurface` 与 `native-lib.cpp` 的 `stopAndJoinEngineThreadIfRunning` 全部走 `g_previewHolder`；同时验证 `scripts/check-raii-violations.py` 0 违规；
  - 更新 `docs/architecture/ARCHITECTURE.md` 契约 #3 与合规总表。
- [x] **Step 4: 验证通过（GREEN）**
  - Run: WSL 跑 `core_unit_tests` + `core_gtest_tests` + `python3 scripts/check-raii-violations.py`；Android 跑 `.\gradlew.bat --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest` + CI 等价 11 个 JNI 源语法检查（`-Isrc/cpp/include -Isrc/cpp/include/adapters -Isrc/win/include`）。
  - Expected: 全部 PASS，`RAII_SCAN violations=0`。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`refactor(jni): 收口 g_previewWindow 原子持有与唯一释放入口`

---

### Task M1-4：契约 #1 扩展 `raii.py` 扫描 WinHTTP / libcurl / 可控内存配对族

- **前置依赖**：`M1-1` 已合入。
- **Files / Allowlist:**
  - Modify: `scripts/testing/raii.py`、`scripts/check-raii-violations.py`、`HttpFacesPoster.cpp`、`PlatformNet.cpp`（如有裸句柄则收敛为 RAII 守卫）、`docs/architecture/ARCHITECTURE.md`
  - Test: `tests/scripts/test_raii_scanner.py`
- **Interfaces:**
  - Consumes: 现有 `scripts/testing/raii.py` 词法家族表 `FAMILIES`。
  - Produces: 新增 `BARE_HTTP_CLIENT_HANDLE`（`WinHttpOpen` / `WinHttpConnect` / `WinHttpOpenRequest` / `WinHttpCloseHandle` / `curl_easy_init` / `curl_easy_cleanup` / `curl_slist_free_all`，对应包装作用域 `ScopedWinHttpHandle` / `ScopedCurl` / `ScopedCurlSlist`）及 `BARE_C_ALLOC`（仅针对生产源码中裸 `malloc`/`calloc`/`realloc`/`free`，引导改用标准容器或 `ScopedMalloc`）。

- [x] **Step 1: 编写失败测试（RED）**
  - 在 `tests/scripts/test_raii_scanner.py` 新增 4 条正反例测试：拦截同族包装作用域外的裸 `WinHttpOpen(...)`、`curl_easy_init()`、`malloc(...)`/`free(...)`，并放行对应 `ScopedCurl` / `ScopedWinHttpHandle` / `std::vector` 成员方法调用（如 `.free()`）。
- [x] **Step 2: 运行测试确认失败（RED）**
  - Run: `python3 -m pytest tests/scripts/test_raii_scanner.py -q`
  - Expected: FAIL，新增规则尚未注册，裸调用未被检出。
- [x] **Step 3: 最小实现扩展扫描族与生产收敛（GREEN）**
  - 在 `scripts/testing/raii.py` 新增规则族并在 `check-raii-violations.py` 汇总标识同步扩展；
  - 若全仓扫描在 `HttpFacesPoster.cpp` 等生产文件命中裸 `WinHTTP` / `curl_easy_init` / `malloc`，收口为局部 RAII 守卫后复验；
  - 更新 `docs/architecture/ARCHITECTURE.md` 契约 #1 合规总表与扫描族边界（保留“词法边界不证明跨方法 `release()` 所有权语义”诚实边界）。
- [x] **Step 4: 验证通过（GREEN）**
  - Run: `python3 -m pytest tests/scripts/test_raii_scanner.py -q && python3 scripts/check-raii-violations.py` + Windows/Linux 复编译 `win_unit_tests` / `linux_local_service`。
  - Expected: `pytest` 全部 PASS，全仓 `violations=0`。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`chore(raii): 扩展词法扫描覆盖 WinHTTP/libcurl 与 C 内存配对族`

---

### Task M1-5：契约 #5 复核 `FaceInferRequest` 接口隔离边界与符号隐藏

- **前置依赖**：`M1-1` 已合入。
- **Files / Allowlist:**
  - Modify: `src/cpp/include/FaceInferencePipeline.h`、`src/cpp/src/FaceInferencePipeline.cpp`、`cmake/core.cmake`、`docs/architecture/ARCHITECTURE.md`
  - Test: `tests/cpp/test_face_infer_pipeline.cpp`
- **Interfaces:**
  - Consumes: `FaceInferRequest`、`FaceInferOutcome`、`runFaceInferOnce` 既有调用方（`cmd_face_infer.cpp`、`jni/native_face_bridge.cpp`、`face_infer_unit_tests`）。
  - Produces: 确认并固化跨子系统调用方所需最小接口契约，验证非公开核心符号处于 `-fvisibility=hidden` 隔离下且不破坏跨共享库/测试目标链接。

- [x] **Step 1: 编写失败/契约核验测试（RED）**
  - 在 `tests/cpp/test_face_infer_pipeline.cpp` 添加静态边界或接口不变量验证（确保 `runFaceInferOnce` 无内部私有状态或第三方实现头泄漏到 `FaceInferencePipeline.h`），并检查非导出内部符号可见性基线。
- [x] **Step 2: 运行基线核验（RED）**
  - Run: `cmake --build --preset linux -j "$(nproc)" --target face_infer_unit_tests rk3288_cli && ctest --preset linux -R 'face_infer_unit_tests' --output-on-failure`
  - Expected: 记录当前基线（如私有辅助符号是否误暴露、头文件是否存在多余内部实现依赖）。
- [x] **Step 3: 最小收口导出边界与文档定论（GREEN）**
  - 保持 `FaceInferRequest` / `FaceInferOutcome` / `runFaceInferOnce` 公开函数接口向后兼容，剥离任何不必要的内部头暴露，确保纯抽象/不透明实现隐藏在 `.cpp`；在 `docs/architecture/ARCHITECTURE.md` 契约 #5 如实登记最终评估结果与合规总表状态。
- [x] **Step 4: 验证通过（GREEN）**
  - Run: WSL & Windows 均构建并运行 `face_infer_unit_tests`、`rk3288_cli`、`core_unit_tests` 及 Android 桩 JNI 测试。
  - Expected: 全端 PASS，无未解析符号。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`refactor(core): 复核 FaceInferRequest 接口边界并收口契约 #5`

---

## 5. Milestone M2：一步内部去硬件命名 + 可插拔后端注册表 `[严格串行]`

> **严格串行铁律**：本阶段 `M2-1` → `M2-2a` → `M2-2b` → `M2-2c` → `M2-3a` → `M2-3b` → `M2-4` 严禁跳步或与其它 C++/CMake PR 并行；每一步结束必须跑通全端编译与关键测试方可开启下一步。

### Task M2-1：就位中性化兼容桥（命名空间别名、Env 双读、`VF_*`/`RK_*` CMake 桥）

- **前置依赖**：`M1-1`～`M1-5` 全部合并。
- **Files / Allowlist:**
  - Create: 在 `src/cpp/include/` 下新建 `EnvCompat.h` 与 `vf_checked_arith.h`
  - Modify: `src/cpp/include/AccelerationContract.h`、`rk_checked_arith.h`、`src/cpp/include/NativeLog.h`、`src/cpp/include/FileHash.h`、`CMakeLists.txt`、`cmake/core.cmake`、`cmake/windows.cmake`、`cmake/linux.cmake`、`cmake/android.cmake`、`cmake/opencv.cmake`
  - Test: `tests/cpp/test_acceleration_contract.cpp`、`tests/cpp/test_checked_arith.cpp`、`tests/cpp/test_file_hash.cpp`
- **Interfaces:**
  - Produces:
    - `namespace vf_core`、`namespace vf_accel`、`namespace vflog`、`namespace vf_jni` 主定义（通过 `namespace rk_core = vf_core;`、`namespace rk_accel = vf_accel;`、`namespace rklog = vflog;`、`namespace rk_jni = vf_jni;`、`namespace rk_wcfr { using vf_core::calculateSHA256; }` 双向兼容）；
    - `vf_core::getEnvWithFallback(const char* primaryName, const char* legacyName)`（先读 `VF_*`，未设则回退 `RK_*`）；
    - `CMakeLists.txt` 配置期宏映射：同时定义主变量 `VF_*` 并兼容接收外部传入的 `-DRK_*`；保留 `add_library(rk_core ALIAS vf_core)`。

- [x] **Step 1: 编写失败测试（RED）**
  - 在 `tests/cpp/test_acceleration_contract.cpp` 新增用例：断言 `vf_accel::normalizeContractKey("VF_USE_OPENCL") == "opencl"`、`vf_accel::normalizeContractKey("RK_USE_OPENCL") == "opencl"`，且 `rk_accel` 与 `vf_accel` 符号完全互通；另测 `vf_core::getEnvWithFallback` 优先级为 `VF_* > RK_* > 默认值`。
- [x] **Step 2: 运行测试确认失败（RED）**
  - Run: `ctest --preset linux -R 'core_unit_tests' --output-on-failure`
  - Expected: FAIL，尚无 `vf_accel` / `EnvCompat.h`。
- [x] **Step 3: 最小实现兼容桥（GREEN）**
  - 建立 `EnvCompat.h` 与 `vf_checked_arith.h`（原 `rk_checked_arith.h` 改为转发 + `namespace rk_jni = vf_jni;`）；
  - 将 `AccelerationContract.h`、`NativeLog.h`、`FileHash.h` 迁为主命名空间 `vf_accel`/`vflog`/`vf_core` 并留过渡别名；
  - 在 `CMakeLists.txt` 及 `cmake/*.cmake` 建立 `VF_*` 主选项与 `RK_*` 兼容映射、库目标别名 `rk_core`→`vf_core`。
- [x] **Step 4: 验证通过（GREEN）**
  - Run: WSL 跑 `core_unit_tests` + `core_gtest_tests` + `linux_local_service`；Windows 跑 `win_unit_tests` + `core_unit_tests`；Android 跑 `.\gradlew.bat --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest`。
  - Expected: 全端 100% 绿灯，零破坏既有调用方。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`refactor(build,core): 建立 vf_* 命名空间与 VF_*/RK_* 兼容桥`

---

### Task M2-2a：核心层与核心单测内部标识符迁至 `vf_core` / `vflog`

- **前置依赖**：`M2-1` 已合入。
- **Files / Allowlist:**
  - Modify: `src/cpp/include/*.h`、`src/cpp/include/adapters/*.h`、`src/cpp/include/pipeline/*.h`、`src/cpp/src/*.cpp`、`src/cpp/src/**/*.cpp`、`src/cpp/cli/*.cpp`、`src/cpp/tools/*.cpp`、`src/cpp/opencv_verify_cli.cpp`、`src/cpp/main.cpp`、`tests/cpp/*.cpp`、`tests/cpp/*.h`（注：跳过 `src/cpp/jni/` 与 `native-lib*.cpp`，留待 `M2-2c`）
- **Interfaces:**
  - Consumes: `M2-1` 建立的 `vf_core` / `vflog` / `vf_accel` / `EnvCompat.h` 与 `VF_HAVE_*` 编译宏。
  - Produces: `src/cpp/` 非 JNI 核心代码与 `tests/cpp/` 全部切换为 `vf_core`、`vflog`、`vf_test`、`vf_face_infer_test` 及 `VF_USE_*` 环境变量主名（经 `getEnvWithFallback` 保留 `RK_USE_*` 回退）。

- [x] **Step 1: 编写/运行 RED 门禁探针（RED）**
  - Run: `git grep -n -E "\b(rk_core|rklog|rk_test|rk_face_infer_test)\b" -- src/cpp/include/ src/cpp/src/ src/cpp/cli/ src/cpp/tools/ tests/cpp/`（预期命中 >300 处，先记录基线清单并仅替换核心非别名引用）。
- [x] **Step 2: 确认当前基线命中数（RED）**
  - Expected: 存在大量 `rk_core` / `rklog` 命中（不包括过渡兼容别名文件）。
- [x] **Step 3: 批量切换核心层与核心测试内部命名（GREEN）**
  - 将 `src/cpp/` 非兼容头及 `tests/cpp/` 中的 `rk_core`→`vf_core`、`rklog`→`vflog`、`rk_wcfr`→`vf_core`、`rk_test`→`vf_test`、`rk_face_infer_test`→`vf_face_infer_test`；
  - 将 `Engine.cpp` 等处的 `std::getenv("RK_USE_*")` 全部改用 `getEnvWithFallback("VF_USE_*", "RK_USE_*")`；
  - 将核心内部宏判断从 `RK_HAVE_*`/`RK_ENABLE_TEST_SEAMS` 过渡至 `VF_HAVE_*`/`VF_ENABLE_TEST_SEAMS`（保证 `CMake` 同传两套过渡宏）。
- [x] **Step 4: 全端验证通过（GREEN）**
  - Run: WSL 跑 `cmake --preset linux && cmake --build --preset linux -j "$(nproc)" --target core_unit_tests core_gtest_tests face_infer_unit_tests rk3288_cli opencv_verify_cli inference_bench_cli linux_local_service && ctest --preset linux --output-on-failure`；Windows 跑 VS2022 Release 全核心测试 + `win_unit_tests`。
  - Expected: 全部 PASS，核心层自身不再直接使用旧 `rk_core`/`rklog`（过渡头别名除外）。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`refactor(core): 将核心源码与单测内部命名迁至 vf_core 与 vflog`

---

### Task M2-2b：服务层与服务单测内部标识符迁至 `vf_service`（含 `rk_wcfr` 只读回退）

- **前置依赖**：`M2-2a` 已合入。
- **Files / Allowlist:**
  - Modify: `src/win/include/rk_win/*.h`、`src/win/src/*.cpp`、`win_local_service_main.cpp`、`src/win/tools/*.cpp`、`tests/win/*.cpp`、`tests/win/*.h`（注：不动 `src/win/third_party/`，不动本地服务磁盘路径兼容行为）
- **Interfaces:**
  - Consumes: `vf_core`、`vflog`、`EnvCompat.h`。
  - Produces: 服务层主命名空间 `vf_service`（含 `vf_service::net`、`vf_service::platform`）及 `vf_service_test`；默认配置文件解析优先 `%APPDATA%/vf_service/config.json`（Linux `$XDG_CONFIG_HOME/vf_service/config.json`），不存在且旧 `rk_wcfr/config.json` 存在时原地只读回退并记一次 INFO；OpenAPI 标题与服务描述改为通用视觉服务描述。

- [x] **Step 1: 编写失败测试（RED）**
  - 在 `tests/win/test_win_json_config.cpp` 新增配置目录兼容回退用例：
    1. 仅存在新路径 `vf_service/config.json` 时加载新路径；
    2. 新路径不存在而旧 `rk_wcfr/config.json` 存在时，继续原地读取并写入旧路径（绝不自动迁移或删除旧密钥/图库）；
    3. `VF_SERVICE_CONFIG` > `RK_WCFR_CONFIG`；
    4. 两者皆无时创建并写盘至新路径 `vf_service/config.json`。
  - 另在 `tests/win/test_http_faces_server.cpp` 更新/新增断言：`VF_SERVICE_HTTP_AUTH_TOKEN` 优先且回退支持 `RK_WCFR_HTTP_AUTH_TOKEN`。
- [x] **Step 2: 运行测试确认失败（RED）**
  - Run: Windows 下 `ctest --test-dir cache/builds/windows-tests -C Release -R '^win_unit_tests$' --output-on-failure`（或独立单测）
  - Expected: FAIL，尚未实现 `vf_service` 目录解析与新优先级。
- [x] **Step 3: 切换服务层内部命名并落地目录兼容回退（GREEN）**
  - 在 `src/win/` 头/源（保留 `namespace rk_win = vf_service;` 兼容别名直至 `M2-3b`）与 `tests/win/` 将 `rk_win`→`vf_service`、`rk_win_test`→`vf_service_test`、内部 `RK_WIN_*`→`VF_SERVICE_*`；
  - 将 `WinConfig.cpp`、`WinJsonConfig.cpp`、`HttpFacesServer.cpp`、`JsonEndpointHandlers.cpp`（OpenAPI title/desc，**同步核对不破坏 `tests/scripts/openapi-mirror.test.js` 的 `SEMANTIC_PINS`**）切至 `VF_SERVICE_*` 并实现 `vf_service` 优先 + `rk_wcfr` 回退路径解析。
- [x] **Step 4: 验证通过（GREEN）**
  - Run: Windows `win_unit_tests` + `win_face_eval_cli` + `win_face_bench_cli`；WSL `linux_local_service` + `ctest --preset linux -R 'linux_service_smoke' --output-on-failure`；脚本 `node --test tests/scripts/openapi-mirror.test.js tests/scripts/config-contract.test.js`。
  - Expected: 全数 PASS。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`refactor(service): 服务层内部命名迁至 vf_service 并支持 rk_wcfr 配置回退`

---

### Task M2-2c：Android JNI 内部与构建/脚本内部选项迁至 `vf_*`（不动包名）

- **前置依赖**：`M2-2b` 已合入。
- **Files / Allowlist:**
  - Modify: `src/cpp/native-lib.cpp`、`src/cpp/native-lib-stub.cpp`、`src/cpp/jni/*.cpp`、`src/cpp/jni/*.h`、`src/cpp/include/jni_shared.h`、`src/java/com/example/rk3288_opencv/EngineViewModel.java`、`src/java/com/example/rk3288_opencv/MainActivity.java`（仅 `Os.setenv` 优先改写 `VF_USE_*` 同步兼容键或只读消费）、`app/build.gradle`、`CMakePresets.json`、`tests/scripts/*.js`、`tests/scripts/*.py`（仅涉及内部 CMake 参数迁移部分）
- **Interfaces:**
  - Consumes: Android JNI 导出签名与 `com.example.rk3288_opencv` 包名（**严格保持不变**）。
  - Produces: JNI 内部命名空间全面切为 `vf_facebridge`、`vf_jni`、`vf_core`、`vflog`；`app/build.gradle` 与 `CMakePresets.json` 主参数改传 `VF_*`（同步保持外部 `-PRK_SKIP_OPENCV=true` Gradle 属性兼容别名）；`EngineViewModel` / `MainActivity` 通过 `VF_USE_*` 驱动（保留旧 `RK_USE_*` 兼容）。

- [x] **Step 1: 编写/运行门禁校验（RED）**
  - Run: `git grep -n -E "\b(rk_facebridge|rk_jni)\b" -- src/cpp/` 及 `node --test tests/scripts/jni-sync-audit.test.js tests/scripts/jni-stub-init-contract.test.js`
  - Expected: JNI 内部仍存旧命名空间。
- [x] **Step 2: 确认待改点且守住 JNI 导出门禁（RED）**
  - Expected: `jni-sync-audit` 当前 PASS，改造后严禁破坏任何 `Java_com_example_rk3288_1opencv_*` 符号。
- [x] **Step 3: 最小实现 JNI 内部切换（GREEN）**
  - 将 `src/cpp/jni/` 与 `native-lib*.cpp` 中 `rk_facebridge`→`vf_facebridge`、`rk_jni`→`vf_jni`、`rk_core`→`vf_core`、`rklog`→`vflog`、`rk_checked_arith.h`→`vf_checked_arith.h`；
  - 更新 `CMakePresets.json` 与 `app/build.gradle` 主 cmake 参数为 `-DVF_*`（同时保留 `-PRK_SKIP_OPENCV`/`-PRK_ENABLE_X86_64`/`-PRK_BUNDLE_FACE_MODELS` 等外部 Gradle 属性读入兼容）。
- [x] **Step 4: 全端验证通过（GREEN）**
  - Run: Android `.\gradlew.bat --no-daemon -PRK_SKIP_OPENCV=true :app:assembleDebug :app:checkApkFaceModels :app:testDebugUnitTest :app:lintDebug`；WSL JNI 11 源语法检查；`node --test tests/scripts/jni-sync-audit.test.js tests/scripts/jni-stub-init-contract.test.js tests/scripts/android-boundary-contract.test.js`。
  - Expected: 全部 PASS，JNI 同步检查 0 缺失、0 额外符号。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`refactor(jni,build): 迁移 JNI 内部命名空间与 Gradle/CMake VF_* 选项`

---

### Task M2-3a：服务目录整体迁至 `src/service/` + `rk3288_cli` 更名为 `vf_cli`

- **前置依赖**：`M2-2c` 已合入。**执行本卡时绝对禁止有任何其他未合并源码分支冲突**。
- **Files / Allowlist:**
  - Move（`git mv`）：将 `src/win/` 全部目录内容（含 `include/`、`src/`、`app/`、`tools/`、`third_party/`）迁移至通用服务目录 `src/service/`；公共服务头子目录同步重命名为 `vf_service`（确保不包含旧名称 `rk_win`）
  - Modify: `CMakeLists.txt`、`cmake/core.cmake`、`cmake/android.cmake`、`cmake/windows.cmake`、`cmake/linux.cmake`、`cmake/opencv.cmake`、`web/vite.config.ts`、`web/scripts/check-bundle-budget.mjs`、`.github/workflows/ci.yml`、`scripts/check-raii-violations.py`、`scripts/check-log-bypass.py`、`scripts/clean-repo-junk.rules.json`、`scripts/lib/` 与 `tests/scripts/` 内引用原 `src/win/` 或 `rk3288_cli` 路径的检查脚本与单测、相关文档与索引
- **Interfaces:**
  - Produces: 新服务根目录 `src/service/`；新服务头目录 `include/vf_service/`；CLI 构建目标 `vf_cli`（旧 `rk3288_cli` 可视脚本过渡需求在 CMake 保留 alias 或按测试/CI 同步切完）；`webroot` 构建输出与静态托管根同步指向新服务目录。

- [x] **Step 1: 盘点全仓路径引用并生成替换校验清单（RED）**
  - Run: `git grep -n -E "src/win|include/rk_win|rk3288_cli|rk_libyuv" -- CMakeLists.txt cmake/ .github/ web/ scripts/ tests/ src/ app/`
  - Expected: 列明全部真实引用点，作为本卡唯一清单（确保不漏 `web/scripts/check-bundle-budget.mjs`、`scripts/check-raii-violations.py`、`ci.yml` 的 `unit-tests` / `changes` / `windows` / `linux` 路径）。
- [x] **Step 2: 执行目录迁移与跨文件接线替换（GREEN）**
  - 用 `git mv` 移动目录树与服务头子目录，保持 `include` 隔离纪律（延续 `cmake/linux.cmake` 不把服务重名头子目录混入 `linux_local_service`）；
  - 全局同步 5 份 CMake 文件、`web/vite.config.ts`、`web/scripts/check-bundle-budget.mjs`、`.github/workflows/ci.yml`、`scripts/check-raii-violations.py`、`scripts/check-log-bypass.py`、`tests/scripts/` 契约；
  - 将 `rk3288_cli` 目标更名为 `vf_cli`、`rk_libyuv` 更名为 `vf_libyuv`、`rk_core` 主目标设为 `vf_core`。
- [x] **Step 3: 同步更新文档与全端重建验证（GREEN）**
  - Run（WSL 净化 PATH）: `cmake --preset linux && cmake --build --preset linux -j "$(nproc)" --target core_unit_tests core_gtest_tests face_infer_unit_tests jni_engine_exception_probe vf_cli opencv_verify_cli inference_bench_cli linux_local_service && ctest --preset linux --output-on-failure`
  - Run（Windows VS2022 Release）: 全目标构建与 CTest（含 `win_local_service`、`win_unit_tests`、`vf_cli`、`win_face_database_perf`）
  - Run（Windows PowerShell Web）: `pnpm -C web lint && pnpm -C web test && pnpm -C web build && pnpm -C web bundle:check`（验证新目录 `webroot` 输出正常）
  - Run（Android + Scripts）: Gradle 桩单测 + `python3 scripts/check-raii-violations.py` + `python3 scripts/check-log-bypass.py` + `node --test tests/scripts/*.test.js` + `python3 -m pytest tests/scripts/ -q`
  - Expected: 全端构建与脚本全绿。
- [x] **Step 4: 提交草案（待用户许可）**
  - 建议信息：`refactor(repo): 将服务目录迁至 src/service 并将 rk3288_cli 更名为 vf_cli`

---

### Task M2-3b：清理纯内部过渡层 + 新增防回流静态检查 + 图谱与文档同步

- **前置依赖**：`M2-3a` 已合入。
- **Files / Allowlist:**
  - Remove: 服务目录迁移后的纯内部兼容别名头（如不再需要的原 `rk_win/JsonLite.h`、原 `rk_checked_arith.h` 等内部转发头）及头文件内 `namespace rk_core = vf_core;`、`namespace rk_win = vf_service;`、`namespace rklog = vflog;`、`namespace rk_accel = vf_accel;`、`namespace rk_jni = vf_jni;`、`namespace rk_wcfr` 内部别名
  - Modify: `CMakeLists.txt`（移除内部 `rk_core` 目标别名，**保留外部 `-DRK_*` 参数桥与环境变量/目录回退**）、`M1-1` 新建的分层依赖检查脚本 `check-layer-deps.py`（增加对 `src/cpp/` 与服务层目录回流 `rk_core`/`rk_win`/`rklog`/`rk_accel` 的静态拦截）、`AGENTS.md`、`CLAUDE.md`、`DEVELOP.md`、`docs/` 各活文档链接及 `graphify-out/`
- **Interfaces:**
  - Produces: 全仓内部命名彻底脱 `rk`（`git grep -n -E "\b(rk_core|rk_win|rklog|rk_accel|rk_facebridge|rk_jni)\b" -- src/ tests/` 返回 **0 命中**），同时保留 §5.3 外部兼容桥（Android 包名、`rk_wcfr` 配置目录只读回退、`RK_USE_*`/`RK_WCFR_*` env 回退、CMake `-DRK_*` 参数映射）。

- [x] **Step 1: 编写失败测试（RED）**
  - 在 `M1-1` 新建的 `test_layer_deps.py` 新增“内部命名去 `rk` 防回流检查”断言：全仓生产与测试 C++ 目录不得出现已退役的 `rk_core`/`rk_win`/`rklog`/`rk_accel`/`rk_facebridge`/`rk_jni` 标识符。
- [x] **Step 2: 运行检查确认待清项（RED）**
  - Run: `python3 -m pytest tests/scripts/test_layer_deps.py -q`
  - Expected: FAIL，命中残留兼容别名头与 `namespace rk_* = vf_*;` 声明。
- [x] **Step 3: 清除内部兼容层并同步图谱与文档（GREEN）**
  - 移除内部兼容转发头与 `namespace rk_* = ...` 别名，保留外部兼容桥不变；
  - 更新 `AGENTS.md`、`DEVELOP.md`、`docs/capability-matrix.md`、`docs/architecture/ARCHITECTURE.md`、`docs/index.md` 等活文档（同步检查 `CLAUDE.md` 共享事实块，如有既有本地未提交变动则先向用户确认后再处理）；
  - 执行 `graphify update .` 更新 AST 知识图谱。
- [x] **Step 4: 全端与文档门禁验收（GREEN）**
  - Run: WSL + Windows + Android + Web 全端复验；`node scripts/docs-sync-audit.js`（全量含链接校验，`high=0, medium=0`，0 `refpath`）；`python3 -m pytest tests/scripts/test_layer_deps.py -q`
  - Expected: 全部 PASS，内部 `rk*` 命名空间彻底清零。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`chore(core,service,docs): 清理内部 rk 命名兼容层并同步图谱与文档`

---

### Task M2-4：`InferenceBackendRegistry` 插件化注册表与可选平台后端解耦

- **前置依赖**：`M2-3b` 已合入。
- **Files / Allowlist:**
  - Create: 在 `src/cpp/include/` 下新建 `InferenceBackendRegistry.h`；在 `src/cpp/src/` 下新建 `InferenceBackendRegistry.cpp`；在 `tests/cpp/` 下新建 `test_inference_backend_registry.cpp`
  - Modify: `src/cpp/include/adapters/YoloFaceAdapter.h`、`src/cpp/include/adapters/ScrfdNcnnAdapter.h`、`src/cpp/include/FaceDetector.h`、`src/cpp/include/Embedder.h`、`src/cpp/src/FaceInferencePipeline.cpp`、`src/cpp/src/Engine.cpp`、`src/cpp/cli/cmd_face_infer.cpp`、`CMakeLists.txt`、`cmake/core.cmake`、`cmake/linux.cmake`、`cmake/windows.cmake`
  - Test: `test_inference_backend_registry.cpp`、`tests/cpp/test_model_registry.cpp`、`tests/cpp/test_acceleration_contract.cpp`、`tests/cpp/test_face_infer_pipeline.cpp`
- **Interfaces:**
  - Consumes: `vf_core::ModelRegistry`（保持其原有公开 API 不变）、`vf_accel::AccelContractStatus`。
  - Produces:
    - `struct DetectorBackendOptions { ... };`（承载统一检测参数，经虚接口 `virtual bool configure(const DetectorBackendOptions&, std::string& err)` 注入适配器，替代 `FaceInferencePipeline.cpp` 中的 `dynamic_cast<YoloFaceAdapter*>` 以完全兼容 `-fno-rtti`）
    - `class InferenceBackendRegistry`（位于 `ModelRegistry` 之下的执行/加速后端提供方注册表，统一注册 `opencv_dnn`、`ncnn`、`qualcomm`、`mpp`、`opencl` 的探测器与构建钩子，统一输出 `AccelContractStatus` 自检与预留新后端注册口）
    - CMake 默认策略修正：`VF_ENABLE_MPP` / `VF_ENABLE_QUALCOMM` 仅在目标平台（`CMAKE_SYSTEM_PROCESSOR` 为 ARM / 目标配置显式开启）下默认探测，非目标主机默认 `OFF`；`RuntimeBootstrap` 旧非 Profile 分支在本卡保持原样不扩大重构面。

- [x] **Step 1: 编写失败测试（RED）**
  - 在新建 `test_inference_backend_registry.cpp` 中编写：
    1. 注册自定义 mock 后端提供方 `"mock_ort"` 并验证通过 `InferenceBackendRegistry::instance()` 可直接被 `runFaceInferOnce` 装配调用（无需修改 `Engine.cpp` / `FaceInferencePipeline.cpp` 主干代码）；
    2. 未启用/缺失后端 `"ncnn"` 或 `"qualcomm"` 时返回标准 `AccelContractStatus`（原因码 `build_disabled` / `missing_dependency`，符合 `AccelerationContract.h` 格式）；
    3. 替换 `dynamic_cast` 后在开启 `-fno-rtti` 的目标下编过并完成 `YoloFaceAdapter` 参数配置。
- [x] **Step 2: 运行测试确认失败（RED）**
  - Run: `ctest --preset linux -R 'core_unit_tests' --output-on-failure`
  - Expected: FAIL，未定义 `InferenceBackendRegistry`。
- [x] **Step 3: 最小实现注册表与解耦（GREEN）**
  - 实现 `InferenceBackendRegistry` 并将 `Engine.cpp`、`FaceInferencePipeline.cpp`、`cmd_face_infer.cpp` 的散落 `#ifdef VF_HAVE_*` 收拢至后端注册单元；
  - 将 `YoloFaceAdapter` 配置改走纯虚基类接口 `configure(...)`，消除 `dynamic_cast`；
  - 调整 `CMakeLists.txt` 中 `VF_ENABLE_MPP`/`VF_ENABLE_QUALCOMM` 非目标平台默认值逻辑；保持 `ModelRegistry` API 与 `test_model_registry.cpp` 全部兼容。
- [x] **Step 4: 验证通过（GREEN）**
  - Run: WSL + Windows 跑 `core_unit_tests`、`core_gtest_tests`、`face_infer_unit_tests`、`vf_cli`、`win_unit_tests`；验证 `core_unit_tests` 带 `-fno-rtti` 目标编译链接通过。
  - Expected: 全部 PASS。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`refactor(core,build): 引入 InferenceBackendRegistry 并解耦平台加速后端`

---

## 6. Milestone M3：基准驱动的速度优化波

> **准入硬门禁**：`M3` 所有任务均在 `M2-4` 合并后启动；每张优化卡开工前**必须先在干净基线上跑出真实基准数字**（含 CPU 型号、样本数 `N`、维度 `dim`、预热轮数、稳态窗口、p50/p95 与吞吐），交付时同条件下对比且所有精度/功能/安全断言零退化。

### Task M3-1：`FaceSearchLinearIndex` SoA 平坦连续内存布局 + x86 AVX2/SSE4.1 SIMD

- **前置依赖**：`M2-4` 已合入。
- **Files / Allowlist:**
  - Modify: `src/cpp/include/FaceSearch.h`、`src/cpp/src/FaceSearch.cpp`、`src/cpp/jni/bridge_gallery.cpp`、`tests/cpp/test_face_search.cpp`、`CMakeLists.txt`（仅 SIMD 编译探测，如有）
  - Test: `tests/cpp/test_face_search.cpp`、及新建或扩展性能基准 `win_face_database_perf` / `inference_bench_cli`
- **Interfaces:**
  - Consumes: `FaceSearchEntry`、`FaceSearchOptions`（**保留 `assumeL2Normalized` 原有 `true`/`false` 行为契约**）。
  - Produces:
    - 内部 32 字节对齐平坦连续矩阵缓冲 `AlignedFloatMatrix`（行主序 `N × paddedStride` 或 `N × dim`）+ `std::vector<std::string> ids_` + `std::vector<float> norms_`；
    - 对外以 `const std::vector<std::string>& ids() const` 与只读行指针 `const float* rowData(std::size_t idx) const` 替代原 `entries()`（同步更新仅有的 2 处消费方：`bridge_gallery.cpp` 与 `test_face_search.cpp`）；
    - x86_64 AVX2/FMA 与 SSE4.1 点积/L2 范数内核（保留 ARM NEON 内核及安全标量尾部循环）。

- [x] **Step 1: 采集基线并编写失败测试（RED）**
  - 先运行当前 `win_face_database_perf` / `inference_bench_cli` 记录基线耗时（如 `N=1000..10000, dim=512` 检索耗时 p50/p95）。
  - 在 `tests/cpp/test_face_search.cpp` 先替换/新增：
    1. 将 `entries()` 消费断言更新为 `ids()` / `rowData(idx)`；
    2. 新增 `TEST(FaceSearch, SimdMatchesScalarAcrossNonMultipleDims)`：测试 `dim = 511, 512, 515`（覆盖 AVX2 8-lane 与 SSE4.1 4-lane 尾部）、`assumeL2Normalized = true/false` 下结果与纯标量参考实现误差 `< 1e-5f`；
    3. 新增 `TEST(FaceSearch, SoaMatrixZeroedOnResetAndDestruction)`：记录 32B 对齐矩阵首地址指针并在 `reset()` 失败、覆盖重置后验证全块 `float` 缓冲及 `ids_` 原地全量清零（守住 `FACE-ENROLL-009`）。
- [x] **Step 2: 运行测试确认失败（RED）**
  - Run: `ctest --preset linux -R 'core_gtest_tests' --output-on-failure`
  - Expected: FAIL，未定义 `ids()` / `rowData()`，对齐矩阵未落地。
- [x] **Step 3: 最小实现 SoA 布局与 x86 SIMD（GREEN）**
  - 实现 32B 对齐分配/析构自擦除连续浮点缓冲区（兼容 C++17 `::operator new(bytes, std::align_val_t{32})`）；
  - 实现 `__AVX2__`/`__FMA__` 与 `__SSE4_1__` 内核及运行时 CPUID 分发（或在不支持 AVX2 的 x86_64 目标安全回退 SSE4.1）；
  - 保留 `assumeL2Normalized = true` 时直接做 SIMD 点积（不破坏 `TieEpsilonComparatorIsStrictWeakOrder`），`false` 时 `dot / (qn * norms_[i])` 在内循环外仅做 1 次标量除法；
  - 同步更新 `bridge_gallery.cpp` 消费 `ids()`。
- [x] **Step 4: 验证通过与基准对比（GREEN）**
  - Run: WSL + Windows 跑 `core_gtest_tests`、`core_unit_tests`、`win_face_database_perf`；Android 跑 JNI 11 源语法检查 + 桩测试。
  - Expected: `test_face_search.cpp` 全绿（含 `TieEpsilonComparatorIsStrictWeakOrder` 与 `CosineWithoutNormalization`），检索吞吐较基线提升且 0 擦除遗漏。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`perf(core): 将 FaceSearchLinearIndex 重构为 SoA 对齐矩阵并补全 x86 SIMD`
  - 已随 PR #519 合入 `master`（squash `63e5555`）。

---

> **2026-12-08 完成记录**（i5-13500H / GCC 13.3，dim=512，200 查询，warmup 20）：检索 p50 由 N=1000/5000/10000 的 871.6/4453.7/9138.0 µs 降至 **46.4/277.5/860.5 µs**；Windows MSVC SSE4.1 路径 `win_face_database_perf` 的 INDEX_SEARCH_P50_US=19.4（N=100）PASS；Linux `core_unit_tests`/`core_gtest_tests` 与 Windows 两套件均 0 失败；JNI 11 源语法检查（NDK 27 头）通过。

### Task M3-2：服务侧 `EncodedPreviewCache` 帧级共享 JPEG 编码缓存

- **前置依赖**：`M2-4` 已合入。
- **Files / Allowlist:**
  - Create: 在服务层公共头目录新建 `EncodedPreviewCache.h`，在服务源码目录新建 `EncodedPreviewCache.cpp`
  - Modify: 服务层下的 `FramePipeline.h` / `FramePipeline.cpp`、`StreamSessionRunner.h` / `StreamSessionRunner.cpp`、`StreamSession.cpp`、`JsonEndpointHandlers.cpp`（移除 `handlePreviewJpg` 额外白框并复用共享编码缓存）、`cmake/windows.cmake`、`cmake/linux.cmake`
  - Test: `tests/win/test_http_faces_server.cpp`、`tests/win/test_endpoint_registry.cpp`（验证多客户端共享同一 JPEG 字节快照、0 消费端 0 编码）
- **Interfaces:**
  - Consumes: `RenderState`（含单调递增 `frameSeq`）。
  - Produces: `class EncodedPreviewCache`（按 `frameSeq` 懒编码，内部持有受互斥保护的 `std::shared_ptr<const std::vector<uint8_t>>`，提供 `getOrEncode(uint64_t seq, const cv::Mat& bgr, int quality = 80, std::size_t* encodeCountOut = nullptr)`）。

- [x] **Step 1: 编写失败测试（RED）**
  - 在 `tests/win/test_http_faces_server.cpp` 新增用例：
    1. 同一 `frameSeq` 下连续请求 3 次 `/api/v1/preview.jpg` 与 MJPEG 首帧，断言底层 `imencode` 执行次数严格为 **1** 次，且返回完全一致的只读 JPEG 缓冲；
    2. 当 `frameSeq` 未推进时不重复编码，无任何预览/快照请求时不触发编码（`encodeCount == 0`）；
    3. `handlePreviewJpg` 不再原地篡改共享 `render_.bgr` 像素。
- [x] **Step 2: 运行测试确认失败（RED）**
  - Run: Windows `win_unit_tests` / WSL `ctest --preset linux`
  - Expected: FAIL，当前每次 HTTP/MJPEG 拉帧独立调用 `cv::imencode`。
- [x] **Step 3: 最小实现共享缓存与去白框（GREEN）**
  - 实现 `EncodedPreviewCache` 并挂入 `FramePipeline`；
  - 修改 `StreamSessionRunner::runMjpeg` 与 `JsonEndpointHandlers::handlePreviewJpg` 统一通过 `EncodedPreviewCache` 获取只读 `std::shared_ptr<const std::vector<uint8_t>>`，移除 `handlePreviewJpg` 中直接向 `rs.bgr` 画额外白框的旧逻辑。
- [x] **Step 4: 验证通过（GREEN）**
  - Run: Windows `win_unit_tests`；WSL `linux_local_service` + `linux_service_smoke`；脚本 `node --test tests/scripts/web-contract.test.js`。
  - Expected: 全数 PASS，共享编码次数严格 = 1 / 帧。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`perf(service): 引入帧级共享 JPEG 编码缓存消除多路预览重复编码`
  - 已随 PR #519 合入 `master`（squash `63e5555`）。

---

> **2026-12-08 完成记录**：Windows `win_unit_tests` 自定义 143/0 失败、gtest 65 项 0 失败；新增 3 个 EncodedPreviewCache 测试（同帧单编码/跨帧重编码、HTTP 端点共享字节且无白框、MJPEG 首帧来自共享缓存）两次复跑均通过；`node --test tests/scripts/web-contract.test.js` 3/3；WSL 下 `linux_local_service` 全量构建与链接通过（OpenJPEG 2.5.0 使用 Temp 目录下的解包前缀、TIFF 使用系统库；`ldd` 无缺失依赖）。

### Task M3-3：核心与服务热路径去冗余 `clone()` + 按需 `DrawCommand` 合成

- **前置依赖**：`M1-2` 与 `M3-2` 已合入。
- **Files / Allowlist:**
  - Modify: `src/cpp/src/Engine.cpp`、`src/cpp/src/pipeline/ResultPublisher.cpp`、`src/cpp/jni/preview.cpp`、服务层 `FrameProcessor.cpp`、`FramePipeline.cpp`、`SideEffectSink.cpp`、`OverlayRenderer.cpp`
  - Test: `tests/cpp/test_engine.cpp`、`tests/cpp/test_result_publisher.cpp`、`tests/win/test_frame_pipeline_reload.cpp`
- **Interfaces:**
  - Consumes: `M1-2` 产生的 `DrawCommand` 与 `M3-2` 的活跃消费端状态（`hasActivePreviewConsumer()`）。
  - Produces: 服务端仅在存在活跃预览客户端（MJPEG 连接 > 0 或近期 `/api/v1/preview.jpg` 活跃窗口内）时才克隆渲染帧并绘制叠加；核心 `Engine` / `ResultPublisher` 按需合成 `DrawCommand`，无活跃消费端（如隐藏屏幕预览且 RTMP 未推流）直接跳过整帧拷贝与绘制；**RTMP 推流激活时 `preview_nativeGetRtmpFrame` 仍视为活跃渲染消费端保留叠加框**。

- [x] **Step 1: 编写失败测试（RED）**
  - 在 `tests/cpp/test_result_publisher.cpp` 新增 `publisher_drops_render_frame_without_active_consumer`（无消费端时发布不保存整帧/命令、取回为空；置活后保存且绘制只应用一次）与 `publisher_consumer_activity_window`（`getRenderFrame` 刷新 500ms 活跃窗口、超窗发布被丢弃、再轮询恢复）；窗口判据用注入单调钟，活跃开关用测试接缝，均与 `NoCloneOrDrawWhenNoActivePreviewConsumer` 的判别目标一致（未按 10 帧循环展开）。
  - 在 `tests/win/test_frame_pipeline_reload.cpp` 新增 `pipeline_skips_overlay_without_preview_consumer`：无任何预览消费时首帧不画人脸框（底图像素不变），首次 `tryGetRenderState` 建立活跃窗口后下一帧恢复红框。
- [x] **Step 2: 运行测试确认失败（RED）**
  - Run: `ctest --preset linux -R 'core_unit_tests|core_gtest_tests' --output-on-failure` 及 `win_unit_tests`
  - Expected: FAIL，当前无条件在热路径执行 `clone()` 与 `drawFacesOverlay()`。
- [x] **Step 3: 最小实现按需绘制与消去冗余拷贝（GREEN）**
  - `ResultPublisher` 增加 `hasActiveConsumer(maxIdleMs=500)` 活跃窗口（`getRenderFrame` 每次调用刷新）与发布时同判据丢弃；`Engine.cpp` 在无消费端时跳过整帧 `clone()`/绘制命令合成（publish 仍照常调用，文本回调与 tracks/events 语义不变）；`FramePipeline` 记录预览访问时间并在 `SideEffectSink::publish` 传入 `drawOverlay` 开关；RTMP 帧消费者经 `getRenderFrame`（`copyRenderFrameToBitmap`）自动计入活跃消费端。
- [x] **Step 4: 验证通过与基准对比（GREEN）**
  - Run: WSL + Windows 核心/服务单测全绿，对比 720p/1080p 帧处理 CPU/RSS 与吞吐率。
  - Expected: 全部 PASS，无预览场景下内存带宽与帧延迟显著降低。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`perf(core,service): 削减热路径整帧深拷贝并实现按需预览合成`
  - 已随 PR #519 合入 `master`（squash `63e5555`）。

> **2026-12-08 完成记录**：WSL 下 `core_gtest_tests` 172 项（170 通过、2 项因未启用 ncnn 跳过、0 失败）、`face_infer_unit_tests` 97/97（含 2 个新增 publisher 用例）；`linux_local_service` 增量构建与链接通过（沿用 Temp 解包前缀的 OpenJPEG 2.5.0 与系统 TIFF）。Windows 在 `cache/builds/windows-vs2022-x64-ncnn`（NCNN=ON）下 `win_unit_tests` 自定义 144/0 失败（含新增 `pipeline_skips_overlay_without_preview_consumer`）、gtest 58 通过 + 7 跳过（symlink/环境类）、0 失败。⚠️ 另一构建目录 `cache/builds/windows-tests`（NCNN=OFF）在本机存在与本任务无关的既有失败（日志轮转 26 项失败并在会话中途 fastfail 中断，历史日志同样如此），不作验收基线。**未完成项**：720p/1080p 的 CPU/RSS 与吞吐率前后对比未单独测量，行为正确性由上述判别用例覆盖；无预览路径的收益待合并 M3-1/M3-4 后统一基准。

---

### Task M3-4：推理线程预算统一配置与预分配缓冲池调优

- **前置依赖**：`M3-1` 与 `M2-4` 已合入（勿与 `M3-3` 并发改 `Engine.cpp`）。
- **Files / Allowlist:**
  - Modify: `src/cpp/include/FaceAlign.h`、`src/cpp/src/FaceAlign.cpp`、`src/cpp/src/adapters/ArcFaceAdapter.cpp`、`src/cpp/src/adapters/MobileFaceNetAdapter.cpp`、`src/cpp/src/adapters/ScrfdNcnnAdapter.cpp`、`src/cpp/src/Engine.cpp`、`src/cpp/tools/inference_bench_cli.cpp`
  - Test: `tests/cpp/test_face_align.cpp`、`tests/cpp/test_scrfd_ncnn_adapter.cpp`、及 `inference_bench_cli` 对比测试
- **Interfaces:**
  - Produces: `FaceAlignResult alignFaceForArcFace112Into(const cv::Mat& bgr, const FaceDetection& det, const FaceAlignOptions& opt, cv::Mat& reusableAlignedBgr);`（复用预分配目标 `cv::Mat` 缓冲区并保留原值返回重载兼容）；推理后端线程数遵循硬件并发上限防采集/HTTP 线程争抢。

- [x] **Step 1: 采集基线并编写测试（RED）**
  - 用 `inference_bench_cli` 采集 100 帧对齐+推理 p50/p95 与 RSS 基线（**实际口径**：该 CLI 只覆盖单网络推理，不执行 `alignFaceForArcFace112`；本轮记录的是改动后的 100 帧推理数值，见下方完成记录）；
  - 在 `tests/cpp/test_face_align.cpp` 新增测试：连续 20 次调用复用缓冲区版本 `alignFaceForArcFace112Into(..., preallocBuf)`，验证 `preallocBuf.data` 指针在同尺寸复用下不发生重新分配且输出像素与原接口逐字节一致。
- [x] **Step 2: 运行测试确认失败（RED）**
  - Run: `ctest --preset linux -R 'core_gtest_tests' --output-on-failure`
  - Expected: FAIL，尚未存在复用缓冲区接口。
- [x] **Step 3: 最小实现缓冲复用与线程预算收敛（GREEN）**
  - 在 `FaceAlign` 与各适配器实现预分配输出/blob 缓冲复用，并合理上限约束默认推理线程数（避免默认拉满全部逻辑核饿死采集与服务 IO 线程）。
- [x] **Step 4: 验证通过与复测对比（GREEN）**
  - Run: WSL + Windows 跑 `core_gtest_tests`、`face_infer_unit_tests` 与 `inference_bench_cli` 基准对比。
  - Expected: p95 延迟抖动下降、功能与精度零退化。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`perf(core): 复用对齐与预处理缓冲并统一推理线程预算`
  - 已随 PR #519 合入 `master`（squash `63e5555`）。

> **2026-12-08 完成记录**：`FaceAlign` 新增 `alignFaceForArcFace112Into`（warpAffine/resize 对同尺寸/同类型 OutputArray 原地写入），旧接口改为薄包装保留原值返回语义；Engine 注册采集与实时匹配两处逐脸路径改用 `thread_local` 对齐缓冲。新增 `vf_core::inferenceThreadBudget()`（硬件并发 − 1，上限 4，至少 1），Scrfd/ArcFace/MobileFaceNet 适配器在装配时收敛或解析 ncnn 线程数。测试：`face_align_reuses_output_buffer` 连续 20 次同尺寸调用 data 指针稳定且与旧接口逐字节一致（bbox 回退 + 关键点仿射两路径）、`InferenceThreadBudgetTest` 边界断言；WSL `core_gtest_tests` 173 项（171 通过、2 项未启用 ncnn 跳过、0 失败）、`face_infer_unit_tests` 98/98、`linux_local_service` 构建通过；Windows ncnn 配置 `win_unit_tests` 自定义 144/0、gtest 58 通过 + 7 跳过、0 失败。基准（Windows ncnn，100 次迭代，4 线程，`--format none` 控制台口径）：ArcFace 112×112 infer p95 ≈ 53.1 ms、RSS 峰值 ≈ 519.6 MB；SCRFD-10G-kps 640×640 infer p95 ≈ 84.4 ms、RSS 峰值 ≈ 329.3 MB。**限制**：改动前基线未在该 CLI 上采集（其对推理线程默认值不敏感、也不执行对齐），且 `--format json/csv` 在本机写入失败（`BENCH_ERROR write_failed`），故只有控制台 p95/RSS 数值；对齐缓冲收益由「指针稳定」判别用例覆盖，未做墙钟对比。`FaceInferStages.cpp`/服务 `ProfileWinRecognizer.cpp` 的对齐仍走旧接口（不在本卡 Allowlist，未改动）。

---

## 7. Milestone M4：泛用拓展与本体未实现功能补齐波

> **路径提示**：本阶段全部 C++/服务文件位于 `M2-3a` 迁移后的服务目录 `src/service/`，开工前先以 `ls` 核对精确路径。

### Task M4-1a：拆分 `IFrameSource` / `ICameraEnumerator` 并实现视频文件与图片序列源

- **前置依赖**：`M2-4` 已合入。**范围限定：仅面向本地服务及可选 `vf_cli`，不接入 Android**。
- **Files / Allowlist:**
  - Create: 在服务公共头目录新建 `IFrameSource.h`、`ICameraEnumerator.h`、`VideoFileSource.h`、`ImageSequenceSource.h`；在服务源码目录新建对应 `.cpp`；在 `tests/win/`（或对应服务测试目录）新建 `test_frame_sources.cpp`
  - Modify: 服务层 `CameraSource.h`（保留别名兼容）、`CameraSource.cpp`、`MfCamera.h` / `MfCamera.cpp`、`FramePipeline.h` / `FramePipeline.cpp`、`cmake/windows.cmake`、`cmake/linux.cmake`、`tests/win/win_unit_tests_main.cpp`
  - Test: `test_frame_sources.cpp`、`tests/win/test_frame_pipeline_reload.cpp`
- **Interfaces:**
  - Consumes: 原 `ICameraSource` 采集契约。
  - Produces:
    - `class IFrameSource { virtual bool open(const FrameSourceSpec&, SourceOpenResult& out) = 0; virtual void close() = 0; virtual bool readFrameBgr(cv::Mat& outBgr, uint64_t& outTs100ns, FrameReadStatus& status) = 0; virtual bool isOpen() const = 0; virtual SourceInfo info() const = 0; };`
    - `class ICameraEnumerator { virtual std::vector<CameraDevice> enumerateDevices() const = 0; };`
    - `VideoFileSource`（本地 MP4/AVI 读取、支持 `loop` 循环与 FPS 节流）与 `ImageSequenceSource`（目录按自然序读取 PNG/JPG/BMP 序列，支持循环/单遍结束标志）。

- [x] **Step 1: 编写失败测试（RED）**
  - 在 `test_frame_sources.cpp` 用程序合成内存编码序列图片及临时合成 MJPG AVI 验证：
    1. `ImageSequenceSource` 按文件名顺序准确读出全部合成帧，非循环模式末帧后返回 `EndOfStream`、循环模式回到第 1 帧；不存在目录返回受控失败而非崩溃；
    2. `VideoFileSource` 打开合成 AVI 成功读出指定帧数与宽高；损坏/空文件受控返回明确错误码；
    3. `FramePipeline` 通过抽象 `IFrameSource` 工厂注入 `ImageSequenceSource` 时无需任何物理摄像头即可跑完识别与快照输出。
- [x] **Step 2: 运行测试确认失败（RED）**
  - Run: Windows `win_unit_tests` / WSL `ctest --preset linux`
  - Expected: FAIL，尚无 `IFrameSource`、`VideoFileSource`、`ImageSequenceSource`。
- [x] **Step 3: 最小实现接口拆分与两类通用帧源（GREEN）**
  - 拆分 `IFrameSource` 与 `ICameraEnumerator`（令原有 Windows MF 与 Linux V4L2 物理采集器实现两者）；
  - 实现 `ImageSequenceSource` 与 `VideoFileSource`；更新 `FramePipeline` 依赖 `IFrameSource` 而不强制假设物理相机枚举非空。
- [x] **Step 4: 验证通过（GREEN）**
  - Run: Windows `win_unit_tests` + WSL `linux_local_service` + `linux_service_smoke`（需同步注册 `test_frame_sources.cpp` 用例进 `win_unit_tests_main.cpp` 的 `TestCase` 表）。
  - Expected: 全部 PASS。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`feat(service): 拆分 IFrameSource 抽象并实现视频文件与图片序列源`
  - 已随 PR #520 合入 `master`（squash `88ec3eb`）。

> **2026-12-09 完成记录**：接口拆分落地——`IFrameSource`（`FrameSourceSpec` / `SourceOpenResult` / `FrameReadStatus` / `SourceInfo`）与 `ICameraEnumerator` 独立成头；`CameraOpenResult` 保留为 `SourceOpenResult` 别名，`ICameraSource` 变为 `IFrameSource` 的兼容子接口（通用三方法由桥接默认实现，旧设备 ID + 宽高帧率语义不变）；`MfCamera` 与原静态枚举改为 `enumerateDevicesStatic()` + 实例 `enumerateDevices()`，同时实现 `IFrameSource` 与 `ICameraEnumerator`，Linux `OpenCvV4l2Camera` / 无 OpenCV 的 `NullCamera` 同样双实现，新增 `createCameraEnumerator()` 工厂。新增 `ImageSequenceSource`（PNG/JPG/JPEG/BMP 自然序、循环/单遍 `EndOfStream`、`dir_not_found` / `dir_unreadable` / `no_images` / `decode_failed` 受控错误）与 `VideoFileSource`（OpenCV VideoCapture、loop 回绕、`spec.fps` 优先否则文件帧率节流、`file_not_found` / `open_failed` / `rewind_failed` / `end_of_stream`）。`FramePipeline` 成员改为 `std::unique_ptr<IFrameSource>`，`initialize` 经 `createCameraEnumerator()` 枚举，`openOnce`/`captureLoop` 按 `FrameSourceSpec` 打开且非相机源不依赖 `devices_`；`EndOfStream` 受控停采，非相机源连续 10 次读取失败即停止（不做设备重连）。测试：6 条新用例注册进 `win_unit_tests_main.cpp`（自然序/循环与受控失败、合成 AVI 帧数与宽高/循环回绕、损坏与空文件、接口拆分编译期断言与枚举器工厂、FramePipeline 注入图片序列端到端），Windows `win_unit_tests` 自定义 150 项全过、gtest 58 通过 + 7 跳过（symlink 等环境跳过）/ 0 失败；**变异验证**：把自然序排序临时替换为字典序后仅 `image_sequence_source_reads_natural_order` 转红，恢复后全绿。WSL：`linux_local_service` 全量重配 + 增量编译链接通过，`linux_service_smoke` Passed（2.19s）。**限制与过程说明**：① 本卡实现与测试同批落地，未按 Step 2 先保留独立 RED 运行记录（实现前用例因引用尚不存在的类型而无法编译，属结构性 RED），以上述变异测试补证判别力；② 两次 `ctest` 分别偶发既有负载敏感用例 `pipeline_concurrent_reload_no_uaf` / `pipeline_stale_command_does_not_run_after_reload_wait` 失败，直接复跑全绿且与本卡改动无可达路径，最终 `ctest` 100%；③ 生产配置 `source` 段接入、`RtspStreamSource` 与 Web 源联动属 M4-1b，未在本卡实现；非相机源目前经 `setFrameSourceSpecForTest` 测试接缝驱动。

---

### Task M4-1b：实现 `RtspStreamSource` + 配置 `source` 段契约 + Web 源联动

- **前置依赖**：`M4-1a` 已合入。
- **Files / Allowlist:**
  - Create: 在服务公共头目录新建 `RtspStreamSource.h`、服务源码目录新建 `RtspStreamSource.cpp`
  - Modify: 服务层 `WinConfig.h`、`WinConfig.cpp`、`WinJsonConfig.cpp`、`JsonSchemaValidator.cpp`、`JsonEndpointHandlers.cpp`、`FramePipeline.cpp`、`docs/windows-web-spa/config.schema.json`、`docs/windows-web-spa/openapi.yaml`、`web/src/app/api/types.ts`、`web/src/app/pages/PreviewPage.tsx`、`web/src/app/pages/settings/CameraUploadSection.tsx`、`src/service/app/webroot/`（M2 后新 webroot 位置）、`tests/scripts/config-contract.test.js`、`tests/scripts/openapi-mirror.test.js`
  - Test: `test_frame_sources.cpp`、`tests/win/test_win_json_config_validate.cpp`、Web Vitest 与 `tests/scripts/config-contract.test.js`
- **Interfaces:**
  - Produces:
    - `RtspStreamSource`：独立后台读帧线程 + 条件变量超时看门狗（`readTimeoutMs`，不强依赖 OpenCV 后端 `CAP_PROP_READ_TIMEOUT_MSEC`）+ 指数退避断线重连（`reconnectMinMs`～`reconnectMaxMs`）；CI 拆分为「mock/卡死读帧状态机必跑超时与退避测试」+「缺 FFmpeg/RTSP 运行时显式跳过实流测试」；
    - Schema `source` 段：`{ type: "camera"|"video"|"rtsp"|"images", uri: string, loop: boolean, readTimeoutMs: integer, reconnectMs: integer }`；**兼容旧配置**：未填 `source` 时默认 `type="camera"`；切至非相机源时服务启动跳过打开物理设备，Web `PreviewPage` 禁用物理设备/分辨率下拉并在切回 `camera` 时恢复。

- [x] **Step 1: 编写失败测试（RED）**
  - 在 `tests/scripts/config-contract.test.js` 先写校验预期（因 `M1` 已扩展四端 100% 对齐校验，只更新一端必 RED）；
  - 在 `test_frame_sources.cpp` 注入可控假抓取器模拟“读帧阻塞超 `readTimeoutMs`”与“连续 3 次断流后重连成功”，断言 `RtspStreamSource` 在超时窗口内受控返回 `Timeout`（不阻塞主消费线程）且重连间隔满足指数退避、析构时安全回收读帧线程无死锁。
- [x] **Step 2: 运行测试确认失败（RED）**
  - Run: `win_unit_tests`、`node --test tests/scripts/config-contract.test.js`
  - Expected: FAIL。
- [x] **Step 3: 最小实现 `RtspStreamSource` 与四端 `source` 契约同步（GREEN）**
  - 实现 `RtspStreamSource`（服务侧独立线程+看门狗+退避重连，安全校验仅允许 `rtsp://`/`rtsps://`/`http://`/`https://` 协议头且禁止将含凭据的 RTSP URI 明文打入日志）；
  - 四端同步新增 `source` 段（`WinConfig` / `JsonSchemaValidator` / `config.schema.json` / `openapi.yaml` / `types.ts`）并更新 `PreviewPage.tsx` 与设置页控件联动（在 Windows PowerShell 重建 `webroot`）。
- [x] **Step 4: 全端验证通过（GREEN）**
  - Run: Windows `win_unit_tests`；WSL `linux_local_service`；Windows PowerShell `pnpm -C web lint && pnpm -C web test && pnpm -C web build && pnpm -C web bundle:check`；`node --test tests/scripts/config-contract.test.js tests/scripts/openapi-mirror.test.js tests/scripts/web-contract.test.js`。
  - Expected: 全数 PASS，四端契约 100% 对齐。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`feat(service,web): 支持 RTSP 超时重连帧源与 source 配置四端契约`
  - 已随 PR #520 合入 `master`（squash `88ec3eb`）。

> **2026-12-09 完成记录**：`RtspStreamSource` 落地——独立读帧线程 + `readFrameBgr` 条件变量超时（`readTimeoutMs`，不依赖后端读超时属性）+ 指数退避重连（`reconnectMs` 为起点、16 倍封顶且夹在 60s 内）+ scheme 白名单（rtsp/rtsps/http/https，其余 `unsupported_scheme` 受控拒绝）；对外 `info()`/状态文本统一脱敏（去除 `user:pass@`），原始凭据只留在内部抓取器；抓取器经 `IRtspGrabber` 可注入，生产实现为 OpenCV VideoCapture。四端 `source` 契约：`WinConfig` 新增 `SourceConfig`（type/uri/loop/readTimeoutMs/reconnectMs，默认 camera），`WinJsonConfig` 读写并归一未知 type 为 camera（只钳不拒，旧配置缺段零行为变化），运行时 schema/`config.schema.json`/`openapi.yaml`/`types.ts` 同步（段顶层可选、段内五字段必填，值域 readTimeoutMs [100,60000]、reconnectMs [50,60000]）；`FramePipeline::initialize` 按 `cfg.source` 直接装配 video/images/rtsp 源并跳过物理设备枚举（启动即生效，采集线程由 initialize 拉起）；`PreviewPage` 在非 camera 源时禁用设备/分辨率控件，设置页新增 source 控件。测试：`test_frame_sources.cpp` 新增 4 条 gtest（阻塞读帧超时不拖主循环且 close 可回收、退避间隔递增且恢复后取帧、非法 scheme 拒绝、FramePipeline 从 AppConfig 直接装配图片序列），`test_win_json_config_validate.cpp` 新增 gtest（默认序列化含 source、PUT 持久化、未知 type 归一、越界拒绝），`config-contract.test.js` 新增 source 专项四端断言。验证：Windows `win_unit_tests` 自定义 150/150、gtest 62 项全过（新增 5 条）/ 0 失败；WSL `linux_local_service` 重配+增量编译链接通过、`linux_service_smoke` Passed（2.54s）；Web `pnpm lint` 0 error、Vitest 167/167、`pnpm build` 成功、`bundle:check` PASS（628.1 KB ≤ 700 KB）；`node --test` 三套契约 21/21。**变异验证**：停用退避翻倍后 `ReconnectUsesExponentialBackoffAndRecovers` 恰好转红（gap2/gap3 断言失败），恢复后全绿。**范围说明**：① 按用户授权扩展了 4 个 Allowlist 外文件（`cmake/windows.cmake`、`cmake/linux.cmake`、`web/src/app/utils/serverFormModel.ts`、`web/src/app/utils/__tests__/serverFormModel.test.ts`）；实际还因 TS 字面量夹具与测试自动注册需要，同步改了 `web/src/app/state/__tests__/AppStore.race.test.tsx`（补 source 字段），且新 gtest 用例在测试文件内自动注册、未改 `win_unit_tests_main.cpp`；② `source` 变更本卡仅在服务启动时生效；运行时热切换（`classifyChange` 新增 `ChangeKind::Source`、`FramePipeline::switchFrameSource`、`ensureCameraRunning` 跳过非相机源）与 CLI `--source` 类型推断/锁定已**并入 M4-2a 任务卡**（见该卡 Interfaces 与 Step 1/3）；③ 本卡实现与测试同批落地，未保留独立 RED 运行记录，以变异测试补证判别力；④ RTSP 凭据仅在日志/info 脱敏，`GET/PUT /api/v1/settings` 仍返回 uri 原值（本地/已鉴权通道），未做设置接口脱敏。

---

### Task M4-2a：服务 CLI 参数解析 + 相机翻转持久化 + ARM 服务构建解禁

- **前置依赖**：`M4-1b` 已合入。
- **Files / Allowlist:**
  - Create: 在服务公共头目录新建 `ServiceCliArgs.h`、服务源码目录新建 `ServiceCliArgs.cpp`；在服务测试目录下新建 `test_service_cli_args.cpp`
  - Modify: 服务入口 `win_local_service_main.cpp`、服务 `WinConfig.h`、`WinConfig.cpp`、`WinJsonConfig.h`、`WinJsonConfig.cpp`、`JsonSchemaValidator.cpp`、`JsonEndpointHandlers.cpp`、`FramePipeline.h`、`FramePipeline.cpp`、`docs/windows-web-spa/config.schema.json`、`docs/windows-web-spa/openapi.yaml`、`web/src/app/api/types.ts`、`web/src/app/pages/PreviewPage.tsx`、`docs/windows-web-spa/feature_parity.md`、`cmake/linux.cmake`、`cmake/windows.cmake`、`CMakeLists.txt`、`docs/capability-matrix.md`、`tests/win/win_unit_tests_main.cpp`
  - Test: `test_service_cli_args.cpp`、`tests/win/test_win_json_config.cpp`、`tests/win/test_frame_sources.cpp`、`tests/scripts/config-contract.test.js`
- **Interfaces:**
  - Consumes: `WinJsonConfigStore`（`FACE-CONFIG-017` `envFreeCfg_` 机制）、M4-1b 的 `SourceConfig` / `IFrameSource` 工厂。
  - Produces:
    - CLI 解析支持 `--config <path>`、`--port <1-65535>`、`--host <addr>`、`--webroot <dir>`、`--source <uri>`、`--headless`、`--version`、`--help`（未知参数或非法端口直接打印 usage 并以退出码 2 退出，不启动服务）；
    - **CLI 参数消费边界（本卡如实约定）**：`--config` / `--port` / `--source` 在本卡生效；`--host` 仅解析与校验，非回环绑定鉴权语义归 `M4-2b`；`--webroot` 仅解析（`HttpFacesServer` 不在本卡 Allowlist，静态根接线另行授权）；`--headless` 仅解析并记录，预览合成跳过已由 `M3-3` 活跃消费端门控承担，服务端无桌面模式消费随 `M4-5` 服务端子项。`--help` 必须如实标注前三项的生效卡，禁止解析后静默不生效而不提示；
    - **`source` 运行时热切换（承 M4-1b 遗留）**：`classifyChange` 新增 `ChangeKind::Source`（`source.type` / `uri` / `loop` / `readTimeoutMs` / `reconnectMs` 任一变化）；`FramePipeline::switchFrameSource(const SourceConfig&)` 停旧采集（RTSP 先 `close` 唤醒再 `join`）→ 重建 `IFrameSource` → 切回 `camera` 时重新枚举设备并清空活动设备索引 → 启动采集；`ensureCameraRunning` 对非相机源直接返回，消除启动/整重启时误报 `camera_no_device`；切回 camera 后 Web 恢复的设备/分辨率控件须在**不重启进程**的前提下可用。
    - `WinJsonConfigStore` 内存覆盖优先级 **`CLI 参数 > 环境变量 > config.json > 默认值`**，CLI 覆盖值**只驻留内存不写回磁盘**，进程期免疫 `PUT /api/v1/settings` 与文件热重载覆盖；
    - **CLI `--source <uri>` 语义**：按 URI 形态推断帧源类型（`rtsp://`/`rtsps://`/`http://`/`https://` → `rtsp`，目录 → `images`，其余本地文件 → `video`），写入 `SourceConfig.uri` 并在进程期**锁定** source 段；锁定期间 PUT/热重载对 `source` 的修改只落盘、不生效（与端口等 CLI 覆盖同语义），`GET /api/v1/settings` 仍回显磁盘/生效文档；
    - `camera.flipX` / `camera.flipY` 纳入 Schema，`PUT /api/v1/camera/flip` 调用后同步写回 `config.json`，热重载仅翻转变化走 `ChangeKind::Preview` 直接调 `pipe.setFlip(...)` 不重开相机；`FramePipeline::initialize` 同时应用配置初值；
    - `ChangeKind` / `classifyChange` 由 `win_local_service_main.cpp` 匿名命名空间迁入 `WinConfig.h` / `WinConfig.cpp`（配置域判定，main 与测试共用），新增 `Source` 取值；预览判定纳入 `camera.flipX` / `flipY`；
    - `cmake/linux.cmake` 的 ARM 交叉构建：实际包含条件是根 `CMakeLists.txt` 的 `NOT CMAKE_CROSSCOMPILING`，且 `cmake/linux.cmake` 内为无条件 `find_package(OpenSSL/CURL REQUIRED)`。本卡在 `CMakeLists.txt` 增加 `RK_ENABLE_LINUX_SERVICE_CROSS` 选项，交叉模式下以 `find_package(... QUIET)` 探测 sysroot 依赖，命中且启用才包含 `linux.cmake`；默认关闭保持 `linux-arm-cross` 现状；`docs/capability-matrix.md` 同步条件说明。

- [x] **Step 1: 编写失败测试（RED）**
  - 在 `test_service_cli_args.cpp` 编写：
    1. `--port 0` / `--port 70000` / `--unknown-flag` 返回错误退出语义；
    2. CLI `--port 19090` 覆盖 `VF_SERVICE_HTTP_PORT=18080` 与磁盘 `8080`，且后续模拟 `PUT /api/v1/settings` 修改 `http.port=18888` 后磁盘按 `envFreeCfg_` 记录或明确响应，内存生效端口仍保持 CLI 锁定的 `19090`；
    3. `--source rtsp://example.invalid/live`（或 `--source <本地视频/图片目录>`）推断类型并锁定 source：随后 PUT 修改 `source.uri` 只落盘，`current().source.uri` 仍为 CLI 值；
    4. `PUT /api/v1/camera/flip`（`{flipX:true, flipY:false}`）后重建 `WinJsonConfigStore` 重新从磁盘读取仍为 `flipX=true`，且 `classifyChange` 返回 `ChangeKind::Preview`。
  - 在 `test_frame_sources.cpp` 新增 gtest：`FramePipeline::switchFrameSource` 从图片序列目录 A 切到目录 B 后，新渲染帧来自 B（尺寸或标记色不同、无进程重启）；`source` 段任一字段变化被 `classifyChange` 判为 `ChangeKind::Source`（可用与 main 共享的判定函数或复制断言）。
- [x] **Step 2: 运行测试确认失败（RED）**
  - Run: Windows `win_unit_tests` / WSL `ctest --preset linux`
  - Expected: FAIL，尚未存在 CLI 解析器、`camera.flipX`/`flipY` 字段、`ChangeKind::Source` 与 `switchFrameSource`。
- [x] **Step 3: 最小实现 CLI 覆盖、翻转持久化、source 热切换与 ARM 服务编译开关（GREEN）**
  - 实现 `ServiceCliArgs` 并接入 `win_local_service_main.cpp`（Windows 与 Linux 共用）；
  - 扩展 `WinJsonConfigStore` 持有不可变 `CliOverrides` 叠加层，并按上述规则实现 `--source` 的类型推断与锁定；
  - `FramePipeline` 新增 `switchFrameSource(const SourceConfig&)`（复用 M4-1b 的工厂与关停顺序），`classifyChange` 增加 `ChangeKind::Source` 分支，`ensureCameraRunning` 对非相机源跳过；
  - 同步四端 Schema 添加 `camera.flipX`/`camera.flipY`（默认 `false`）、更新 `handleFlipCamera` 落盘与 `classifyChange`；
  - 更新 `docs/windows-web-spa/feature_parity.md` 备注与 `cmake/linux.cmake` 交叉编译探测逻辑（需验证 `linux-arm-cross` 环境缺失时不破坏默认交叉 job）。
- [x] **Step 4: 验证通过（GREEN）**
  - Run: Windows `win_unit_tests`；WSL `linux_local_service` + `linux_service_smoke`；Windows PowerShell Web 构建与契约测试 `config-contract.test.js`、`openapi-mirror.test.js`、`web-contract.test.js`。
  - Expected: 全部 PASS。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`feat(service): 支持 CLI 覆盖、source 热切换、翻转持久化与 ARM 构建`
  - 已随 PR #520 合入 `master`（squash `88ec3eb`）。

> **2026-12-09 完成记录**：`ServiceCliArgs` 落地——支持 `--config/--port/--host/--webroot/--source/--headless/--version/--help`，未知参数/缺值/非法端口打印 usage 并以退出码 2 结束；Windows 经 `GetCommandLineW` + `CommandLineToArgvW` 保真采集 UTF-8 参数（加 `shell32` 链接），Linux 直接用 argv；`--source` 按 URI 形态推断 rtsp/images/video。`WinJsonConfigStore` 新增不可变 `CliOverrides`（HTTP 端口、source 段）与 `setConfigPathOverride`，`current()` 叠加 CLI 覆盖；PUT 合并基底仍为 env-free `lastGoodJsonPretty_` ⇒ CLI 值不落盘、进程期免疫 PUT 与热重载；`--config` 优先于 `VF_SERVICE_CONFIG/RK_WCFR_CONFIG`。`CameraConfig` 新增 `flipX/flipY`（默认 false、旧配置缺键兼容）；`handleFlipCamera` 经 `updateFromJsonBody` 写回 config.json；`ChangeKind`/`classifyChange` 迁入 `WinConfig.h/.cpp` 并新增 `Source`（优先级 FullRestart → Source → Camera → Model → Preview），翻转归 `Preview`。`FramePipeline::switchFrameSource` 停旧采集（RTSP 先 close 再 join）→ 重建源 → 切回 camera 重新枚举并清空活动索引，非相机源直接重启采集线程；`initialize` 应用翻转初值；`ensureCameraRunning` 对非相机源直接返回，消除 `camera_no_device` 误报。ARM：根 `CMakeLists.txt` 增加 `RK_ENABLE_LINUX_SERVICE_CROSS`（默认 OFF）并在交叉模式以 `find_package(OpenSSL/CURL QUIET)` 探测 sysroot，命中才包含 `linux.cmake`；`docs/capability-matrix.md` 同步。四端契约：`config.schema.json`/`openapi.yaml`/运行时 schema/`types.ts` 增加可选布尔 `camera.flipX/flipY`，webroot 已重建。测试：新增 4 条 bool 用例（CLI 解析/覆盖优先级与 source 锁定/翻转持久化与 Preview 判定/`test_win_json_config` 翻转往返）与 2 条 gtest（图片序列 A→B 热切换、`classifyChange` 全 source 字段）；RED 已实测（契约测试因缺 flip 键失败、构建因缺 `ServiceCliArgs.cpp` 失败）。验证：Windows `win_unit_tests` 自定义 **154/154**、gtest **65 通过 + 7 跳过**（symlink 等环境跳过）/ 0 失败；WSL `linux_local_service` 增量构建 + `linux_service_smoke` Passed（2.03s）；Web `pnpm lint` **0 error**（3 条来自 `coverage/` 产物的既有 warning）、Vitest **167/167**、`pnpm build` 成功、`bundle:check` **PASS（628.1 KB ≤ 700 KB）**；`node --test` 三套契约 **22/22**；docs 审计 **0/0/0**；日志旁路扫描 0、RAII 扫描 0（桥接调用改 `this->open` 以区分成员虚调用）。CLI 运行冒烟：`--help`/`--version` 退出 0，`--port 0`/未知参数退出 2。**范围与限制**：① 按用户授权把 `cmake/windows.cmake`、`CMakeLists.txt`、`docs/capability-matrix.md` 扩入 Allowlist；另因 `types.ts` 字段不可选（序列化恒输出），同步修改 3 个原 Allowlist 外 Web 文件（`serverFormModel.ts` 及两个测试夹具）以通过 `tsc -b`，`PreviewPage.tsx` 无需改动（M4-1b 已按 source 禁用控件，热切换后随配置轮询恢复）；② `GET /api/v1/settings` 仍回显 `cfg_`（含环境变量、不含 CLI 覆盖），CLI 生效值以 `current()` 为准；③ `--webroot` 仅解析并在事件日志标注生效卡（`--host` 在本卡完成时同样仅解析，随后由 `M4-2b` 实现为绑定生效），`--headless` 仅作为启动标记；其服务端消费（禁用静态预览合成与 JPEG 编码缓存写入）本卡未实现，`M4-5` 亦未承接，已由后续新增的 `M4-10` 承接；④ ARM 交叉构建未实际执行（仅保持默认关闭路径不变，需工具链与 sysroot 才可验证）；⑤ 负载下既有 `pipeline_stale_command_does_not_run_after_reload_wait` 偶发一次，单独复跑全绿，与本卡改动无可达路径。

---

### Task M4-2b：`--host` 放开局域网/非回环绑定安全闭环 `[已拍板 1B：强制 Bearer Token]`

- **前置依赖**：`M4-2a` 已合入。**红线：必须先更新锁定的 `docs/security/auth-model.md`，再改服务端代码！**
- **Files / Allowlist:**
  - Modify: `docs/security/auth-model.md`、`SECURITY.md`、`docs/security/enablement-plan.md`、`docs/capability-matrix.md`、服务层 `HttpFacesServer.h`、`HttpFacesServer.cpp`、`win_local_service_main.cpp`、`tests/win/test_http_faces_server.cpp`、`docs/windows-web-spa/openapi.yaml`、`docs/guides/linux-service-deploy.md`
  - Test: `tests/win/test_http_faces_server.cpp`
- **Interfaces:**
  - Consumes: `ServiceCliArgs::host`、`HttpFacesServer::start(..., const std::string& bindHost = "127.0.0.1")`、`VF_SERVICE_HTTP_AUTH_TOKEN` / `RK_WCFR_HTTP_AUTH_TOKEN`。
  - Produces:
    - 安全硬规：当 `bindHost` 不是回环地址（非 `127.0.0.1`/`::1`/`localhost`）时，若 `authToken_` 为空则 **`HttpFacesServer::start` 直接拒绝启动并返回 `false`**（记录脱敏启动失败事件，进程非零退出）；
    - `isAllowedAuthority(const HttpRequest& req, const std::string& bindHost)`：绑定 `127.0.0.1` 时仍严格只认回环 Host；绑定指定局域网 IP 时仅放行回环 + 该指定绑定 IP（绑定 `0.0.0.0` 时须要求非空合法 `Host` 头防重复 `Host` 头与畸形头）；`csrfCheckPasses` 对非回环绑定放行同 `Host` 同源请求但仍严拒 `Sec-Fetch-Site: cross-site` 与非绑定来源写请求。

- [x] **Step 1: 先更新安全规格并编写失败测试（RED）**
  - 先修订 `docs/security/auth-model.md` 增加局域网非回环监听安全条款（明确强制 Bearer Token 硬前提，维持回环模式向后兼容）。
  - 在 `tests/win/test_http_faces_server.cpp` 新增 4 条安全边界用例：
    1. `non_loopback_host_without_token_refuses_start`：传 `bindHost = "0.0.0.0"`（或局域网 IP）且未配置 Token，`start()` 返回 `false`；
    2. `non_loopback_host_with_token_starts_and_requires_bearer`：配置 Token 后启动成功，未带 Token 调 `/api/v1/settings` 仍返回 401，`/api/v1/health` 白名单仍匿名 200；
    3. `non_loopback_bound_ip_rejects_unrelated_host_header`：绑定具体局域网 IP 时带伪造第三方 `Host: evil.example` 返回 403；
    4. `loopback_default_unchanged`：默认 `127.0.0.1` 无 Token 兼容模式保持原状不破坏既有单测。
- [x] **Step 2: 运行测试确认失败（RED）**
  - Run: Windows `win_unit_tests`（筛选 `HttpFaces`） / WSL `ctest --preset linux`
  - Expected: FAIL，`start()` 当前无 `bindHost` 重载或未拦截空 Token 非回环启动。
- [x] **Step 3: 最小实现局域网强制鉴权监听（GREEN）**
  - 为 `HttpFacesServer::start` 增加 `bindHost` 参数（支持 IPv4/IPv6 或点分地址绑定，保留原 4 参重载默认 `"127.0.0.1"`）；
  - 实现非回环绑定 + 空 Token 拒绝启动守卫、更新 `isAllowedAuthority` 与 `csrfCheckPasses`、接入 `win_local_service_main.cpp`。
- [x] **Step 4: 验证通过（GREEN）**
  - Run: Windows `win_unit_tests`；WSL `linux_local_service` + `linux_service_smoke`；`node scripts/security-policy-audit.js --ci && node --test tests/scripts/security-policy-audit.test.js`；`node scripts/docs-sync-audit.js --skip-links`（`high=0, medium=0`）。
  - Expected: 全部 PASS。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`feat(service,security): 支持 --host 非回环绑定并强制 Bearer Token 鉴权`
  - 已随 PR #520 合入 `master`（squash `88ec3eb`）。

> **2026-12-09 完成记录**：**先更新安全规格再改代码**（本卡红线）：`docs/security/auth-model.md` 新增 §3.6「非回环绑定与强制认证」，同步修订 §3.1/§3.5/§5/§7，并把默认监听口径从「仅 127.0.0.1」改为「默认回环、显式 `--host` 非回环需 Token」。实现：`HttpFacesServer::start` 增加 `bindHost`（默认 `127.0.0.1`，旧 4 参调用兼容）；非回环且 `authToken_` 为空时直接返回 false、置 `lastStartErrorCode()=="insecure_non_loopback_without_token"`、写脱敏事件 `http_start_refused`（只含 bind 地址与原因码，绝不含 token）；支持 IPv4 / IPv6 / `localhost` / 通配 `0.0.0.0`、`::`（`SocketGuard` 工厂按地址族创建 socket，IPv6 置双栈）。Host 门禁改为绑定感知 `isAllowedAuthority(req, bindHost)`：回环绑定仅回环 Host；指定 IP 放行回环 + 该 IP；通配要求唯一语法合法 Host（拒绝缺失/重复/畸形/非法端口）。CSRF `csrfCheckPasses` 扩展为绑定感知：回环 Origin 恒放行；指定 IP 放行该 IP Origin；通配仅放行与请求 Host 同源的 Origin。`win_local_service_main.cpp` 把 `--host` 传入初始与热重载启动；非回环缺 token 首次启动记录事件、清理后以退出码 1 结束。文档同步 `SECURITY.md`、`docs/security/enablement-plan.md`、`docs/capability-matrix.md`、`docs/guides/linux-service-deploy.md`、`openapi.yaml`（token 主/旧变量名、非回环强制认证与 Host 规则）。测试：`test_http_faces_server.cpp` 新增 4 条 `HttpFacesBindSecurity.*`（无 token 拒启、非回环 + token 仍 401/health 200、指定 IP 伪造 Host 403 与绑定 IP Host 200、默认回环无 token 兼容 200），本机找到非回环 IPv4 实际执行（未跳过）；`--host` 的 `BoundIp` 用例经真实网卡地址收发。RED 已实测：`start` 5 参重载与 `lastStartErrorCode` 缺失导致编译失败。验证：Windows 自定义 **154/154**、gtest **69 通过 + 7 跳过** / 0 失败；WSL `linux_local_service` 增量构建 + `linux_service_smoke` Passed（1.90s）；`security-policy-audit` GREEN（5/5 单测通过）；三套 Node 契约 **22/22**；docs 审计 **0/0/0**；RAII 扫描 0、日志旁路扫描 0。**限制**：① 通配绑定为兼容任意网卡地址而接受「语法合法的任意 Host」，与 §3.6 的残余风险一致，不应据此放宽回环模式；② IPv6 绑定路径已编译但未在 IPv6 环境实跑；③ 真机/局域网防火墙策略与 TLS 未涉及，暴露公网仍不自证安全；④ 非回环 token 仍仅来自环境变量，配置字段 `http.authToken` 继续待 CONFIG 任务。

---

### Task M4-3a：服务端人脸图库 CRUD 闭环（`RKFDBSER2` + `IRecognizer` + REST + `PATCH` CSRF）

- **前置依赖**：`M4-2b` 已合入。
- **Files / Allowlist:**
  - Modify: 服务层 `FaceDatabase.h`、`FaceDatabase.cpp`、`IRecognizer.h`、`ProfileWinRecognizer.h`、`ProfileWinRecognizer.cpp`、`ArcFaceWinRecognizer.h`、`ArcFaceWinRecognizer.cpp`、`FaceRecognizer.h`、`FaceRecognizer.cpp`、`FramePipeline.h`、`FramePipeline.cpp`、`EndpointRegistry.h`、`EndpointRegistry.cpp`、`JsonEndpointHandlers.cpp`、`HttpFacesServer.cpp`（将 `PATCH` 纳入 `csrfCheckPasses`）、`docs/windows-web-spa/openapi.yaml`、`docs/security/auth-model.md`（补充 `/api/v1/persons*` 至需认证清单）
  - Test: `tests/win/test_face_database_encryption.cpp`、`tests/win/test_profile_runtime.cpp`、`tests/win/test_endpoint_registry.cpp`、`tests/win/test_http_faces_server.cpp`、`tests/scripts/openapi-mirror.test.js`
- **Interfaces:**
  - Produces:
    - `struct PersonSummary { std::string id; int sampleCount = 0; std::int64_t updatedAtMs = 0; };`
    - `FaceDatabase` 载荷升级为 `RKFDBSER2`（每行末尾增加 `updatedAtMs`，兼容读取 `RKFDBSER1` 缺省 `0`），新增 `removePerson(const std::string& id)`、`renamePerson(const std::string& oldId, const std::string& newId)`、`listPersonSummaries()`；
    - `IRecognizer` 新增纯虚（或带默认实现）方法 `removePerson`、`renamePerson`、`listPersonSummaries`（3 个实现全部支持，`ProfileWinRecognizer` 删改后立即原子重建 `FaceSearchLinearIndex`）；
    - `FramePipeline` 提供同步受锁方法 `removePerson` / `renamePerson` / `listPersons`（与 `processLoop` 识别/注册互斥；命中在途 `enrollPersonId_` 时同步取消该注册并递增 `enrollEpoch_`）；
    - `EndpointRegistry` 支持带参数路径模板 `/api/v1/persons/{id}`（URL 解码后禁止 `/`、`\`、`..`、控制字符及长度 > 128 字节，放行合法 UTF-8）；
    - 新增 REST 路由：`GET /api/v1/persons`、`DELETE /api/v1/persons/{id}`（不存在→404）、`PATCH /api/v1/persons/{id}`（body `{"newPersonId": "..."}`；新 ID 非法→400、旧 ID 不存在→404、新 ID 已存在→409）；`HttpFacesServer::csrfCheckPasses` 把 `PATCH` 与 `POST`/`PUT`/`DELETE` 同等校验。

- [x] **Step 1: 编写失败测试（RED）**
  - 在 `tests/win/test_face_database_encryption.cpp` 新增测试：`RKFDBSER1` 兼容加载（`updatedAtMs == 0`）、新写入为 `RKFDBSER2` 保留时间戳、删除与重命名后密文重读一致、旧 ID 查找失败；
  - 在 `tests/win/test_profile_runtime.cpp` 新增测试：`ProfileWinRecognizer` 调用 `removePerson` / `renamePerson` 后 `identify()` 立即使用新身份与刷新后的 `FaceSearchLinearIndex`，不再匹配旧 ID；
  - 在 `tests/win/test_http_faces_server.cpp` 与 `tests/win/test_endpoint_registry.cpp` 新增测试：`GET/DELETE/PATCH /api/v1/persons` 正常/400（含 `..` 或 `/` 越界）/404/409、`patch_method_requires_csrf_origin_and_token` 拦截跨站 `PATCH` 请求。
- [x] **Step 2: 运行测试确认失败（RED）**
  - Run: Windows `win_unit_tests`
  - Expected: FAIL。
- [x] **Step 3: 最小实现持久化、索引重建、同步锁与 REST CRUD（GREEN）**
  - 实现 `FaceDatabase` `RKFDBSER2`、3 个识别器 CRUD 与 `ProfileWinRecognizer` 原子重建索引；
  - 在 `FramePipeline` 添加同步突变互斥与在途注册取消逻辑；
  - 升级 `EndpointRegistry` 参数化路径匹配与 ID 安全校验；实现 3 个 HTTP 端点、更新 `HttpFacesServer` `PATCH` CSRF 保护、更新 `openapi.yaml` 与 `JsonEndpointHandlers.cpp` 内嵌 OpenAPI 镜像（严守 `SEMANTIC_PINS`，不混入 `/api/v1/faces`）。
- [x] **Step 4: 全端验证通过（GREEN）**
  - Run: Windows `win_unit_tests` + `win_face_database_perf`；WSL `linux_local_service` + `linux_service_smoke`；`node --test tests/scripts/openapi-mirror.test.js`（更新 `embeddedOps.size` 最小数量断言或保持兼容 `>= 15`）。
  - Expected: 全部 PASS。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`feat(service): 实现人脸图库 RKFDBSER2 CRUD、REST 端点与 PATCH CSRF 防护`
  - 已随 PR #520 合入 `master`（squash `88ec3eb`）。

> **2026-12-09 完成记录**：`FaceDatabase` 载荷升级为 `RKFDBSER2`（行尾 `updatedAtMs`，读取兼容 `RKFDBSER1` 缺省 `0`），新增 `removePerson` / `renamePerson`（保留时间戳）/ `listPersonSummaries`（按 id 排序），`updateMean` 写入时间戳。`IRecognizer` 三个 CRUD 方法带默认实现（`Failed` / 空列表，避免测试桩编译破坏），`FaceRecognizer`、`ArcFaceWinRecognizer`、`ProfileWinRecognizer` 全部覆盖；Profile 在删改成功后立即 `rebuildSearchIndex`，识别切换断言通过。`FramePipeline` 以 `databaseMutationMu_` 串行化删除/重命名/列举与 `processLoop` 的写路径，命中在途 `enrollPersonId_` 时同步取消并递增 `enrollEpoch_`，成功后 `saveDb`。`EndpointRegistry` 改为「精确路由优先 → `{id}` 单参数模板」两段匹配，参数经百分号解码与 UTF-8 校验，拒绝 `/`、`\`、`..`、控制字符及超 128 字节（400），方法不符统一 405。REST 新增 `GET /api/v1/persons`（`persons[]`：`personId` / `sampleCount` / `updatedAtMs`）、`DELETE /api/v1/persons/{id}`（404 不存在）、`PATCH /api/v1/persons/{id}`（`newPersonId`；非法 400 / 不存在 404 / 冲突 409）；`csrfCheckPasses` 将 `PATCH` 并入写方法；`openapi.yaml` 与内嵌 OpenAPI 镜像同步，`auth-model.md` §3.2 登记三条端点需认证。**验证**：Windows `win_unit_tests` 自定义 157/157、gtest 71 通过 + 7 跳过（新增 `face_db_ser2_crud_and_v1_compat`、`profile_crud_rebuilds_search_index`、`registry_param_route_captures_and_validates`、`HttpFacesPersons.ListDeleteRenameAndConflicts`、`HttpFacesPersons.PatchRequiresBearerAndCsrf` 全部 PASS）；`win_face_database_perf` 20.3s PASS；WSL `linux_local_service` 构建通过、`linux_service_smoke` 2.53s PASS；`node --test tests/scripts/` 237/237；`docs-sync-audit` high/medium/low 均 0；RAII 与日志旁路扫描 0 违规。Allowlist 偏差 1 个文件：`tests/win/win_unit_tests_main.cpp`——自定义 bool 测试需在该注册器登记（沿用既有惯例，非实现代码）。**过程说明**：`profile_crud_rebuilds_search_index` 初版 `templateSpaceId` 用非 hex 字符 `g`，manifest 校验拒绝导致初始化失败；改为 `a` 后通过（暴露的正是既有 manifest 校验，实现无缺陷）。**限制**：`HttpFacesServer.PathValidation` 在 Windows 上保持既有跳过（依赖 POSIX 语义），与本次改动无关；Web 人员库页面属后续 `M4-3c`。

---

### Task M4-3b：Android 底层补齐 `renameUserId`（含模板与显示名 AAD 重加密迁移）`[已拍板 3A-2]`

- **前置依赖**：`M2-4` 及 `M1-0` 中的 `E2-3` 已合入。
- **Files / Allowlist:**
  - Modify: `src/java/com/example/rk3288_opencv/AndroidEnrollmentRepository.java`（或 `E2-3` 拆分后的仓储子模块）、`src/java/com/example/rk3288_opencv/PersonDisplayNameStore.java`、`src/java/com/example/rk3288_opencv/EnrollmentAndModelUiController.java`、`src/java/com/example/rk3288_opencv/MainActivity.java`、`docs/designs/android-enrollment-design.md`
  - Test: `tests/unit/java/com/example/rk3288_opencv/AndroidEnrollmentRepositoryTest.java`、`tests/unit/java/com/example/rk3288_opencv/PersonDisplayNameStoreTest.java`、`tests/unit/java/com/example/rk3288_opencv/FeaturePlaintextCopyZeroingStructureTest.java`
- **Interfaces:**
  - Consumes: `FeatureTemplateEncryptedStore`（模板 AAD `userId || mv || sv` 与显示名 AAD `NAM0 || sha256(personId)`）、`FileStoreUtils.dirLockFor`。
  - Produces:
    - `AndroidEnrollmentRepository.Result renameUserId(@NonNull String oldUserId, @NonNull String newUserId)`：在同目录 `dirLockFor` 锁内先检查枚举完整性与目标不冲突（存在则拒 `DUPLICATE_USER`）→ 读取并解密旧模板至内存 `byte[]` → 用 `newUserId` 重新计算新 AAD 加密写入新 `u_<sha256(newUserId)>.bin` 校验可读 → 原子持久化更新后的 `FREG2` 注册表 → 成功后再删除旧模板文件（任何一步失败均回滚删除新写入的孤儿密文并保留原条目与原模板，异常/结束路径必经 `Arrays.fill` 清零明文 `byte[]` 缓冲）；
    - `PersonDisplayNameStore.rename(@NonNull String oldPersonId, @NonNull String newPersonId)`：若旧显示名 `.enc` 存在，同样按旧 `oldPersonId` AAD 解密再按新 `newPersonId` AAD 重加密落盘并更新缓存、擦除明文字节；
    - `EnrollmentAndModelUiController` 在人员管理弹窗补齐重命名按钮/输入校验，成功后同步调用 `refreshGalleryFromRepository`（`replaceGallery`）。

- [x] **Step 1: 编写失败测试（RED）**
  - 在 `AndroidEnrollmentRepositoryTest.java` 新增：
    1. `renameUserIdReencryptsTemplateAndPreservesLookup`：用真实 AES-GCM test key provider 验证重命名后旧 `userId` 查无此人、新 `userId` 可正常通过 `readTemplate` 解密验证通过（证明新 AAD 与密文一致，而非裸改名导致 `BAD_AUTH`）；
    2. `renameUserIdRejectsDuplicateTargetWithoutDataLoss`：目标已存在时返回 `DUPLICATE_USER` 且双边数据不变；
    3. `renameUserIdRollbackOnRegistryFailureLeavesOldDataIntact`：注入 `persistRegistry` IO 失败，断言新文件回滚清理、旧条目与旧密文完好可读；
    4. `renameUserIdRefusesIncompleteRegistry`（沿用 A8 完整性门）。
  - 在 `PersonDisplayNameStoreTest.java` 新增 `renameReencryptsDisplayNameWithNewAad` 与旧显示名清理测试。
- [x] **Step 2: 运行测试确认失败（RED）**
  - Run: `.\gradlew.bat --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest --tests "*AndroidEnrollmentRepositoryTest*" --tests "*PersonDisplayNameStoreTest*"`
  - Expected: FAIL，未定义 `renameUserId` 与 `PersonDisplayNameStore.rename`。
- [x] **Step 3: 最小实现安全重加密迁移与 UI 联动（GREEN）**
  - 实现 `AndroidEnrollmentRepository.renameUserId`（严守先校验完整性、重加密校验、写注册表、清旧件、全程 `try/finally` 清零敏感缓冲）；
  - 实现 `PersonDisplayNameStore.rename`；
  - 在 `EnrollmentAndModelUiController` 添加“重命名”操作并同步刷新内存 `replaceGallery` 与缓存，注意符合 `FeaturePlaintextCopyZeroingStructureTest` 安全结构约束；同步更新 `docs/designs/android-enrollment-design.md`。
- [x] **Step 4: 验证通过（GREEN）**
  - Run: `.\gradlew.bat --no-daemon -PRK_SKIP_OPENCV=true :app:assembleDebug :app:checkApkFaceModels :app:testDebugUnitTest :app:lintDebug`
  - Expected: 全部 PASS（含 `FeaturePlaintextCopyZeroingStructureTest`）。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`feat(android): 补齐人员仓储 renameUserId 与模板/显示名重加密迁移`
  - 已随 PR #520 合入 `master`（squash `88ec3eb`）。

> **2026-12-09 完成记录**：`AndroidEnrollmentRepository.renameUserId` 在 `dirLockFor` 锁内按「完整性/冲突校验 → 旧 AAD 解密 → 新 AAD 重加密写入并回读校验 → FREG2 原子提交 → 删旧模板」执行；旧模板删除失败时回滚注册表并删除新密文，回滚本身失败则保留新密文并在文案中如实上报；明文模板缓冲在 `finally` 清零。`PersonDisplayNameStore.rename` 按 `NAM0||sha256(personId)` 重加密显示名、回读逐字节校验后清理旧 `.enc` 与 `.bak`，并迁移缓存；旧件只剩 `.bak` 时由读路径阶段 1 恢复基线接管后一并清理。UI 在人员管理弹窗新增「重命名人员…」入口（选择人员 → 输入新 id → 后台迁移 → `refreshGalleryFromRepository`），显示名迁移失败只降级显示、不回滚模板。**`MainActivity.java` 未改动**：人员管理/显示名 UI 已在 Task 2.1a 迁入控制器，且该文件由并行 M4-5 会话声明所有权。**Allowlist 偏差 1 个文件**：`RecoveryDialogBoundaryTest` 会抽取 `showPersonManagementDialog` 单独编译，故为其 HarnessUi 增加一个 no-op `showRenamePersonPicker` 桩（仅适配新入口，断言语义不变）。验证：RED 阶段 14 个「找不到符号」编译错误；`testDebugUnitTest` **425/425 通过、0 失败**（其中 `AndroidEnrollmentRepositoryTest` 52、`PersonDisplayNameStoreTest` 27、`RecoveryDialogBoundaryTest` 6、`FeaturePlaintextCopyZeroingStructureTest` 2）；`assembleDebug`、`checkApkFaceModels`（APK 内无 `assets/face_models`）、`lintDebug` 全部 BUILD SUCCESSFUL；`docs-sync-audit` high/medium/low 均为 0。**过程说明**：并行 M4-1b/M4-5 在同一 master 工作区构建，曾出现 `MainActivity` 半成品（`bindBackgroundPrivacyControls` 尚未落盘）与 `app/build` 中间产物被并发构建打坏（`NativeFaceBridge$EnrollmentFrameListener unavailable`）两次干扰；经跨会话协调、待 M4-5 空闲后重跑通过。**限制**：重命名 UI 仅有编译/结构级覆盖（`RecoveryDialogBoundaryTest` 不点击新入口），无 Robolectric 行为断言；RK3288 真机闭环仍未验收。UI 接线的结构守卫作为后续补齐并入 **M4-8**。

---

### Task M4-3c：Web SPA 新增独立「人员库（`#/persons`）」懒加载页面 `[已拍板 3B-1]`

- **前置依赖**：`M4-3a` 已合入。**Web 全部构建/测试命令必须在 Windows PowerShell 执行**。
- **Files / Allowlist:**
  - Create: 在 `web/src/app/api/` 下新建 `persons.ts`；在 `web/src/app/pages/` 下新建 `PersonsPage.tsx` 及 `web/src/app/pages/__tests__/` 下的 `PersonsPage.test.tsx`；在 `web/cypress/e2e/` 下新建 `persons.cy.ts`
  - Modify: `web/src/App.tsx`（添加 `React.lazy` `/persons` 路由）、`web/src/app/ui/MainLayout.tsx`（侧栏新增「人员库」菜单项，保持「人脸结果」对应 `/faces`）、`web/src/app/api/paths.ts`、`web/src/app/api/types.ts`、`src/service/app/webroot/`（M2 后新静态产物目录）、`docs/windows-web-spa/feature_parity.md`
  - Test: `PersonsPage.test.tsx`、`web/src/__tests__/App.routes.test.tsx`、`persons.cy.ts`、`tests/scripts/web-contract.test.js`
- **Interfaces:**
  - Consumes: `GET /api/v1/persons`、`DELETE /api/v1/persons/{id}`、`PATCH /api/v1/persons/{id}`（使用 `encodeURIComponent(personId)` 编码路径参数）。
  - Produces: 独立懒加载页面 `PersonsPage`（展示 `personId` / `sampleCount` / `updatedAtMs`、行内重命名弹窗/输入与重名 409 提示、单人删除二次确认、与 `FacesPage` 当前帧快照完全物理隔离）。

- [x] **Step 1: 编写失败测试（RED）**
  - 在 `PersonsPage.test.tsx` 编写 Vitest 用例：加载列表（断言调 `/api/v1/persons` 而**非** `/api/v1/faces`）、取消与确认删除调用 `DELETE`、重命名冲突 `409` 报错提示不丢表；
  - 在 `web/src/__tests__/App.routes.test.tsx` 验证 `#/persons` 懒加载挂载与侧栏高亮，且 `FacesPage` 仍只展示当前帧快照提示（不混用人脸库）。
- [x] **Step 2: 运行测试确认失败（RED）**
  - Run（Windows PowerShell）: `pnpm -C web test`
  - Expected: FAIL，尚未实现 `#/persons` 路由与 `PersonsPage`。
- [x] **Step 3: 最小实现独立页面与契约对齐（GREEN）**
  - 实现 `persons.ts`（含统一错误与 Bearer Token 头透传）与 `PersonsPage.tsx`；
  - 在 `App.tsx` 通过 `React.lazy` 注册 `/persons`、在 `MainLayout.tsx` 增加「人员库」导航项；同步补全 Cypress `persons.cy.ts` 并重建 `webroot` 产物。
- [x] **Step 4: 验证通过（GREEN）**
  - Run（Windows PowerShell）: `pnpm -C web lint && pnpm -C web test && pnpm -C web build && pnpm -C web bundle:check && pwsh -NoProfile -File scripts/run-web-e2e.ps1`；以及 `node --test tests/scripts/web-contract.test.js tests/scripts/openapi-mirror.test.js`。
  - Expected: 全数 PASS，且首屏 eager JS 总量严格 `<= 700 KB` raw！
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`feat(web): 新增独立人员库页面 #/persons 实现列表与删改闭环`
  - 已随 PR #521 合入 `master`（squash `f8c182a`）。

> **2026-12-10 完成记录**：新增 `web/src/app/api/persons.ts`（`listPersons` / `removePerson` / `renamePerson`，统一经 `fetchJson` 透传 Bearer Token、超时与错误归一；列表不参与缓存），`types.ts` 增加 `PersonSummary` / `PersonsData`，`paths.ts` 增加 `persons` 与 `personPath()`（`encodeURIComponent` 编码人员 ID）。`PersonsPage.tsx` 展示 personId / 样本数 / 更新时间；删除走 Popconfirm 二次确认；重命名 Modal 含空值/同值校验，409 冲突提示「新人员 ID 已存在」且不刷新、不丢表；加载失败提供重试、空列表显示空态；与 `FacesPage` 当前帧快照物理隔离（不请求 `/api/v1/faces`）。`App.tsx` 以 `React.lazy` 注册 `/persons`，`MainLayout` 新增「人员库」菜单项与高亮，`人脸结果` 继续绑定 `/faces`。**验证**：Vitest **173/173**（新增 `PersonsPage.test.tsx` 4 条、`App.routes` 1 条、`MainLayout` 1 条）；lint 0 error（本地 3 条 warning 来自 `coverage/lcov-report` 产物，CI checkout 无该目录）；`pnpm build` + `bundle:check` PASS（首屏 eager **629.6 KB** ≤ 700 KB，`PersonsPage` 为独立懒加载 chunk 30.73 kB）；E2E **37/37**（`app.cy.ts` 34 + 新增 `persons.cy.ts` 3），覆盖率 statements **90.49%** / branches **82.52%** / functions **89.22%** / lines **93.96%**（均高于阈值）；`node --test` 契约 6/6；`docs-sync-audit` 0/0/0（`feature_parity.md` as_of 更新为 2026-12-10 并新增人员库行）。**过程说明**：E2E 两处选择器按 antd 实际 DOM 调整——两字按钮会被插入空格（「删 除」「取 消」），改用正则 `/删\s*除/`；antd 预创建隐藏 popconfirm 容器，选择器加 `:visible`。`tests/scripts/web-contract.test.js` 在 Allowlist 中但现有用例已覆盖所验契约，无需改动。

---

### Task M4-4：Web SPA 全站中/英双语（i18n）收口

- **前置依赖**：`M4-3c` 已合入。
- **Files / Allowlist:**
  - Create: 在 `web/src/app/i18n/` 下新建 `index.ts`、`zh-CN.ts`、`en-US.ts`（按语言动态加载，避免把双份完整词典同时打入首屏主包）及 `web/src/app/i18n/__tests__/` 下的 `i18n.test.ts`
  - Modify: `web/src/App.tsx`、`web/src/app/ui/MainLayout.tsx`、`web/src/app/pages/*.tsx`（`HomePage`、`SplashPage`、`PreviewPage`、`FacesPage`、`PersonsPage`、`SettingsPage`、`LocalSettingsTab`、`ServerSettingsTab`、`settings/*.tsx`）、`web/src/app/ui/DegradedBanner.tsx`、`web/src/app/ui/badge.ts`、`src/service/app/webroot/`、`docs/windows-web-spa/feature_parity.md`
  - Test: `i18n.test.ts`、全部 `web/src/app/**/__tests__/*.test.ts(x)`、Cypress E2E 语言切换回归
- **Interfaces:**
  - Produces: 类型安全词典键对齐检查（编译期约束 `en-US` 与 `zh-CN` 键集合完全相同，缺键报 TS 错误）+ `useI18n()` Hook；移除 `LocalSettingsTab` 原“仅限组件库双语”限制提示，同步更新 `feature_parity.md`。

- [x] **Step 1: 编写失败测试（RED）**
  - 在 `i18n.test.ts` 断言 `Object.keys(zhCN)` 与 `Object.keys(enUS)` 100% 集合相等；
  - 在 `MainLayout` / `LocalSettingsTab` 单测新增：当 `prefs.language === 'en-US'` 时，侧栏菜单、页面标题与主要操作按钮渲染英文文案而非硬编码中文。
- [x] **Step 2: 运行测试确认失败（RED）**
  - Run（Windows PowerShell）: `pnpm -C web test`
  - Expected: FAIL，目前页面正文硬编码中文。
- [x] **Step 3: 最小实现按需词典与全页替换（GREEN）**
  - 创建按 `prefs.language` 动态 `import` 的轻量词典，替换全部页面与状态组件硬编码文案，更新 `LocalSettingsTab.tsx` 说明与 `docs/windows-web-spa/feature_parity.md`，重建 `webroot`。
- [x] **Step 4: 验证通过（GREEN）**
  - Run（Windows PowerShell）: `pnpm -C web lint && pnpm -C web test && pnpm -C web build && pnpm -C web bundle:check && pwsh -NoProfile -File scripts/run-web-e2e.ps1`
  - Expected: 全部 PASS（特别确认中英双词典未击穿 `700 KB` 预算且全部既有 E2E 选择器兼容或同步通过）。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`feat(web): 实现 Web SPA 全站中英双语切换并移除组件库限制`
  - 已随 PR #522 合入 `master`（squash `f61cbf5`）。

> **2026-12-10 完成记录**：新增 `web/src/app/i18n/zh-CN.ts`（约 260 个键，按页面/组件域分组）、`en-US.ts`（以 `Dict` 类型逐键约束，缺键/多键为编译错误）、`index.ts`（`useI18n()` 与纯函数 `translate()` 支持 `{name}` 插值；中文词典静态引入作为默认语言，英文词典按需动态 `import`，不进入首屏主包；`t` 以 `useCallback` 按词典稳定，避免依赖它的请求 effect 重跑）。全站文案替换覆盖 `App`/`MainLayout`/`SplashPage`/`HomePage`/`PreviewPage`/`FacesPage`/`PersonsPage`/`SettingsPage`/`LocalSettingsTab`/`ServerSettingsTab`/`settings/*` 四子组件/`DegradedBanner`/`ErrorBoundary`/`badge.ts`；`LocalSettingsTab` 移除「English 仅切换组件库语言」限制提示，`feature_parity.md` 同步为全站双语。**验证**：Vitest **179/179**（新增 `i18n.test.ts` 4 条、`MainLayout` 英文渲染 1 条、新建 `LocalSettingsTab.test.tsx` 1 条）；lint 0 error；`pnpm build` + `bundle:check` PASS（首屏 eager **650.2 KB** ≤ 700 KB，英文词典为独立懒加载 chunk 21.2 kB）；E2E **37/37**（语言切换用例已扩展为切换后断言英文导航与设置页标题、刷新后仍英文），覆盖率 statements **90.97%** / branches **82.25%** / functions **88.63%** / lines **94.39%**；`node --test` 契约 6/6；`docs-sync-audit` 0/0/0；RAII/日志旁路扫描 0。**Allowlist 偏差 1 项**：`web/src/app/ui/ErrorBoundary.tsx`（错误页文案属全站收口，Allowlist 未列）；新增测试 `web/src/app/pages/__tests__/LocalSettingsTab.test.tsx` 落在本卡 Test 行「全部 `web/src/app/**/__tests__/*.test.ts(x)`」范围内，不计偏差。**范围外（如实登记）**：`api/*`（如 `http.ts` 的超时/网络错误文案）与 `utils/serverFormModel.ts` 的校验消息不在 Allowlist，英文 UI 下的错误详情仍可能为中文，属后续收口。

---

### Task M4-5：正式后台运行与隐藏预览模式 `[已拍板 2A：真后台持续运行 + 同步遮蔽文字]`

- **前置依赖**：`M1-2`、`M1-3`、`M2-4` 与 `M4-2a`（服务端 `--headless`）已合入（勿与 `M4-3b` 并发改 `MainActivity.java`）。
- **Files / Allowlist:**
  - Create: 在 `src/java/com/example/rk3288_opencv/` 下新建 `CameraForegroundService.java`；在 `tests/unit/java/com/example/rk3288_opencv/` 下新建 `CameraForegroundServiceTest.java` 与 `HiddenPreviewPrivacyTest.java`
  - Modify: `app/build.gradle`（按需引入 `androidx.lifecycle:lifecycle-service` 依赖）、`app/src/main/AndroidManifest.xml`（新增 `FOREGROUND_SERVICE_CAMERA` 权限与 `camera|dataSync` 前台服务类型适配 `targetSdk 34`）、`src/java/com/example/rk3288_opencv/MainActivity.java`、`src/java/com/example/rk3288_opencv/CameraXCaptureController.java`、`src/java/com/example/rk3288_opencv/StatusService.java`（解除无悬浮窗权限即 `stopSelf()` 的强耦合）、`src/java/com/example/rk3288_opencv/MonitoringCoordinator.java`、`src/java/com/example/rk3288_opencv/RtmpStreamCoordinator.java`、`src/cpp/jni/preview.cpp`、`src/cpp/jni/engine.cpp`、服务层 `win_local_service_main.cpp`、`docs/specs/archive/2026-10-17-rtmp-hidden-preview-design.md`、`docs/capability-matrix.md`、`res/layout*/` 与 `res/values/strings.xml`（隐藏预览开关、防截屏可选开关与遮蔽态占位视图）
  - Test: `CameraForegroundServiceTest.java`、`HiddenPreviewPrivacyTest.java`、`tests/unit/java/com/example/rk3288_opencv/MonitoringCoordinatorTest.java`、`tests/unit/java/com/example/rk3288_opencv/CameraXCaptureControllerStartGateTest.java`、`tests/scripts/android-boundary-contract.test.js`、`tests/scripts/android-layout-entry-parity.test.js`
- **Interfaces:**
  - Consumes: `CameraXCaptureController`、`MonitoringCoordinator`、`M1-2` 的 `DrawCommand` 与 `M1-3` 的 `PreviewWindowHolder`。
  - Produces:
    - Android `CameraForegroundService extends LifecycleService`（或持自定义 `LifecycleOwner` 托管 CameraX `ProcessCameraProvider.bindToLifecycle`，退后台/熄屏后继续运行 `ImageAnalysis`、`Engine` 与 RTMP 推流）；支持通知栏「恢复显示 / 停止运行」Action；
    - 正式隐藏预览开关（持久化于 SharedPreferences）：开启时停用 `SurfaceView` / `MonitorView` 渲染、**清空并遮蔽界面全部识别结果/人员 ID/置信度文字（仅保留“后台隐身运行中”通用状态指示）**、提供可选 `WindowManager.LayoutParams.FLAG_SECURE` 防截屏；
    - `preview_nativeGetRtmpFrame` 在 RTMP 推流活跃期间继续按需合成带框叠加帧；
    - 本地服务 `--headless` 模式下禁用静态预览合成与 JPEG 编码缓存写入（无预览消费端 0 合成开销）。

- [x] **Step 1: 编写失败测试（RED）**
  - 在 `CameraForegroundServiceTest.java`（纯 JVM / Android 单元测试）与 `tests/scripts/android-boundary-contract.test.js` 编写：
    1. Manifest 静态契约：声明 `android.permission.FOREGROUND_SERVICE_CAMERA` 且服务节点具备 `camera` foregroundServiceType；
    2. `MainActivity.onStop()` 在开启后台运行开关时不停止 CameraX 与引擎监控，关闭开关时仍按原策略停止；
    3. `StatusService` 在 `canDrawOverlays == false` 时仅跳过悬浮窗绘制而非自杀，保持前台通知存活。
  - 在 `HiddenPreviewPrivacyTest.java` 编写：开启隐藏预览后，UI 视图状态机进入遮蔽态（Surface/MonitorView 设为 `GONE` / 释放 `PreviewWindowHolder`、识别结果 TextView 文案强制不含人名/得分、而 `isRtmpOverlayConsumerActive()` 仍为 `true`）。
- [x] **Step 2: 运行测试确认失败（RED）**
  - Run: `.\gradlew.bat --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest`
  - Expected: FAIL，现有 `MainActivity.onStop()` 无条件停监控、Manifest 缺权限。
- [x] **Step 3: 最小实现真后台服务与隐藏预览遮蔽（GREEN）**
  - 将 `CameraXCaptureController` 绑定宿主迁移为可在 `CameraForegroundService` 的 `LifecycleOwner` 下运行；
  - 在 `AndroidManifest.xml` 添加 `FOREGROUND_SERVICE_CAMERA` 与服务声明（**注意检查并同步 `android-boundary-contract.test.js` 权限校验**）；解除 `StatusService` 对悬浮窗的强终止逻辑；
  - 在 `MainActivity` 落盘持久化隐藏预览与后台运行偏好，开启隐藏预览时清空并遮蔽识别结果文字、释放预览 Surface 渲染、`FLAG_SECURE` 控制，并维持 `preview_nativeGetRtmpFrame` 活跃标志；同步确保竖屏/横屏双布局新增控件同步并通过 `android-layout-entry-parity.test.js`。
- [x] **Step 4: 验证通过（GREEN）**
  - Run: Android `.\gradlew.bat --no-daemon -PRK_SKIP_OPENCV=true :app:assembleDebug :app:checkApkFaceModels :app:testDebugUnitTest :app:lintDebug`；WSL JNI 11 源语法检查；`node --test tests/scripts/android-boundary-contract.test.js tests/scripts/android-layout-entry-parity.test.js tests/scripts/android-rtmp-behavior.test.js`（注：`android-rtmp-behavior` 需有 `javac`/`java` 环境）。
  - Expected: 全部 PASS，无真机下诚实标注“真机熄屏/后台采流与防画面泄露待上机复验”。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`feat(android,service): 落地前台真后台采集服务与同步遮蔽文字的隐藏预览`
  - 已随 PR #520 合入 `master`（squash `88ec3eb`）。

> **2026-12-09 完成记录（Android 轨；服务端 `--headless` 未做）**：新增 `CameraForegroundService`（前台服务类型 `camera|dataSync`，通知栏「恢复显示 / 停止运行」Action，自定义常驻 STARTED 的 `LifecycleOwner` 供 CameraX `bindToLifecycle`，停止运行经同进程静态委托回调 `stopMonitoring`）；`MainActivity` 的 `onStop`/`onPause` 改走 `BackgroundPolicy`（后台运行开启时不停止监控、不释放采集；仅剪枝 UI 预览帧循环，回前台恢复），CameraX 宿主从 Activity 迁到服务级 LifecycleOwner；`StatusService` 无悬浮窗权限时仅跳过悬浮窗绘制、不再 `stopSelf`。隐藏预览：`HiddenPreviewPolicy` 纯策略 + `HiddenPreviewPolicy.Ui` 接缝，开启时隐藏 Surface/MonitorView 两条预览路径、清空并隐藏识别事件面板、状态栏强制「后台隐身运行中」、按偏好设置/清除 `FLAG_SECURE`，`onNativeResult` 在隐藏期间不再写入识别文字；RTMP 叠加消费端由 `RtmpStreamCoordinator.isRtmpOverlayConsumerActive()`（相机输入活跃）判定，隐藏预览不影响 `preview_nativeGetRtmpFrame` 的独立取帧。竖屏/横屏布局同步新增 `switch_background_run` / `switch_hidden_preview` / `switch_hidden_preview_flag_secure` 并加入 parity 白名单；`build.gradle` 引入已缓存的 `androidx.lifecycle:lifecycle-runtime:2.6.1`（不使用未缓存的 lifecycle-service）。测试：新增 `CameraForegroundServiceTest`（6 项：策略真值表、Manifest camera 型契约、StatusService 无权限不自杀的源码结构锚、MainActivity 策略接线）与 `HiddenPreviewPrivacyTest`（3 项：遮蔽态、无防截屏偏好、恢复态），Android 单元测试全量 **424/424 通过**（基线 415 项 + 新增 9 项）；`assembleDebug`、`checkApkFaceModels`（APK 无模型权重）、`lintDebug` 通过；`node --test` 三个脚本 8/8 通过（含 `android-rtmp-behavior` 用 JDK 21 实跑）；`jni-sync-audit` 无差异。**未做与限制**：① 服务端 `--headless` 子项未实现（本卡完成时 `M4-2a` 尚未合入，此后已随 PR #520 合入，该子项已由 `M4-10` 承接），本卡未触碰 `win_local_service_main.cpp`；② 真机退后台/熄屏采流、防画面泄露与 `FLAG_SECURE` 实际效果**待上机复验**；③ `src/cpp/jni/preview.cpp` / `engine.cpp` 未改（新增的 `isRtmpOverlayConsumerActive` 为 Java 侧状态，未新增 native 方法，`NativeLibStubCoverageTest` 不受影响）；④ 本卡与 M4-1b、M4-3b 并行于同一 `master` 工作区，提交时仅纳入本卡文件。退出语义硬化与真机复验已并入 **M4-9**。

> **遗留缺口（2026-12-10 核对登记，同日开卡；2026-12-12 已随 #523 关闭）**：`--headless` 预览禁用闭环已由 `M4-10` 实现（`14548a1`）并随 PR #523 合入 `master`（squash `f0ba686`），缺口已关闭；`M4-9` 范围不含此项。

---

### Task M4-6：活体检测独立准入评测门禁 `[条件项，严禁未验并入默认主线]` `[⏸ 暂停 · 未完成（2026-12-17）]`

- **前置依赖**：`M2-4` 已合入，且用户已指定候选模型与明确评测授权（仅限测试许可、性能与误判指标，**未通过三项准入前不得改写默认识别主链路**）。2026-12-12：用户指定 MiniFASNet 双模型（V2@2.7 + V1SE@4.0），并授权本期只做接口与门禁契约。
- **Files / Allowlist:**
  - Create: 在 `src/cpp/include/pipeline/` 下新建 `IRealtimeLivenessChecker.h`（仅接口，默认空实现）；在 `scripts/` 下新建 `eval_liveness_gate.py`；在 `tests/cpp/` 下新建 `test_liveness_gate_contract.cpp`
  - Modify: `docs/security/supply-chain-ledger.md`、`src/cpp/include/AccelerationContract.h`（如需登记 liveness 可选状态，不破坏 7 个原因码）
- **Interfaces:**
  - Produces: `class IRealtimeLivenessChecker { virtual LivenessResult check(const cv::Mat& alignedFaceBgr, std::string& err) = 0; };`（返回 `isLive`、`score`、`effective`、`reason`）；独立准入门禁脚本输出许可核验 + 延迟增量 + FAR/FRR 报告。

- [x] **Step 1: 编写门禁契约失败测试（RED）**
  - 在 `test_liveness_gate_contract.cpp` 验证：默认关闭活体检测时零开销不阻塞；开启但缺模型文件时必须显式返回 `missing_model` 而**绝不静默通过为真人**。
- [x] **Step 2: 运行测试确认失败（RED）**
  - Run: `ctest --preset linux -R 'core_unit_tests' --output-on-failure`
  - Expected: FAIL，尚未定义 `IRealtimeLivenessChecker`。
- [ ] **Step 3: 最小实现接口与独立评测脚本（GREEN）**
  - 定义 `IRealtimeLivenessChecker` 抽象接口与基于 `AccelerationContract` 语义的门禁校验桩（默认关闭）；实现 `eval_liveness_gate.py`（输入模型权重清单与标注评测集，缺集打印 `TEST_UNVERIFIED` 并退出非零，不允许合成数据冒充真人精度）；仅在全部实测指标达标且人类明确批准后才在下一张独立接入卡接线至管线。
- [ ] **Step 4: 验证通过（GREEN）**
  - Run: `core_unit_tests` + `python3 -m pytest` 门禁脚本正反例回归。
  - Expected: 契约全绿；准入报告如实标明实际实测前提与未接入边界。
- [ ] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`feat(core,security): 建立活体检测可选接口与独立准入评测门禁`

> **2026-12-12 部分完成记录（按用户决定：只做接口与门禁契约）**：新增 `pipeline/IRealtimeLivenessChecker.h`（`LivenessResult` + `IRealtimeLivenessChecker` + 默认关闭的 `DisabledLivenessChecker` + 门禁校验桩 `GuardLivenessChecker`）；`tests/cpp/test_liveness_gate_contract.cpp` 4 条契约——默认关闭零开销且不报告生效、开启但缺模型返回 `missing_model` 且绝不 `isLive`、有模型路径但推理未接入返回 `not_implemented`、关闭时忽略模型路径。**RED 实测**：测试挂入 `core_unit_tests` 后构建报 C1083「`pipeline/IRealtimeLivenessChecker.h` 无法打开」。**GREEN 实测**：Windows VS2022 `core_unit_tests` 构建通过；`--gtest_filter=LivenessGate.*` 4/4 通过；完整 `core_unit_tests` rc=0（`HttpFacesHeadless.*` 等按既有 `RK_SKIP_OPENCV` 规则跳过）。新增 `scripts/eval_liveness_gate.py` 仅做输入门禁：缺模型清单或评测集时打印 `TEST_UNVERIFIED` 并以非 0 退出（实测 rc=2），输入齐全时仍返回 `TEST_UNVERIFIED`（评测逻辑未实现），不产出任何精度结论。`docs/security/supply-chain-ledger.md` 登记 MiniFASNet 候选（未入库、未接入、须 FP16/FP32 不用 INT8）。**未完成**：Step 3 的 FAR/FRR 与延迟评测逻辑、Step 4 的评测集回归（当前无带标注真/假集）；`AccelerationContract.h` 未改、7 个固定原因码不变。**Allowlist 偏差 1**：`cmake/core.cmake`（把新测试源挂入 `core_unit_tests`，构建必需）。

> **2026-12-12 后续（数据集契约与正反例回归）**：`eval_liveness_gate.py` 扩展为模型清单 + 双类数据集契约（`--dataset` 的 `real/` 与 `spoof/`，或 `--real-dir`/`--spoof-dir` 分别指定），校验 `input_size=80`、模型文件存在且非空、两类样本非空；新增 `tests/scripts/test_eval_liveness_gate.py` 5 条正反例（无输入、仅 real 类、缺模型文件、`input_size` 非 80、输入齐全仍返回 `TEST_UNVERIFIED`），`pytest` **5/5 通过**。用户提供的 WIDER_train `4--Dancing` 子集（172 张真人照片，仓库外且被 gitignore；另有完整 WIDER_train 归档未解压）只覆盖 real 类，dry-run 输出 `real_samples=172 spoof_samples=0` 并以 rc=2 拒绝；完整 WIDER_train 同样只含真人样本，不能替代 spoof 类。模型权重与 spoof 集仍缺，FAR/FRR 与延迟评测逻辑未实现。

> **2026-12-17 暂停记录（用户决定跳过，未完成）**：本卡保持 **2/5**（Step 1–2 已勾选），Step 3–5 保持未勾选。已完成部分：`IRealtimeLivenessChecker` 接口与默认关闭/缺模型校验桩、`test_liveness_gate_contract.cpp` 4 条契约（`LivenessGate.*` 4/4，完整 `core_unit_tests` rc=0）、`eval_liveness_gate.py` 输入门禁与 `tests/scripts/test_eval_liveness_gate.py` 5 条正反例（`pytest` 5/5），全程未接入默认识别主链路、不产出精度结论。**暂停原因与剩余项**：MiniFASNet 模型权重未入库、缺带标注的 spoof 类评测集（现有 WIDER_train 仅真人样本）、FAR/FRR 与延迟评测逻辑未实现；恢复本卡时需先补齐模型权重与 spoof 集，再实现评测逻辑并完成 Step 3–5。

---

### Task M4-7：硬件就绪触发的 `Task 5a` 实机验收 `[不可模拟，事件驱动]`

- **硬前置（无真机禁止开卡）**：真实 Linux/ARM 目标板与 USB V4L2 摄像头就绪，且获用户真机验收授权。
- **Allowlist:** `docs/guides/linux-service-deploy.md`、`docs/capability-matrix.md`、`AGENTS.md`（同步检查 `CLAUDE.md` 共享事实块）。
- [ ] **Step 1**: 按 [Linux 服务部署指南](../guides/linux-service-deploy.md) 在目标机部署 `linux_local_service`（含新目录 `webroot`、XDG/0600 密钥、非回环 `--host` 搭配 `VF_SERVICE_HTTP_AUTH_TOKEN`、`systemd` 单元）。
- [ ] **Step 2**: 实测 V4L2 设备枚举（无 `ENOENT` 刷屏）、MJPEG/SSE 预览、图库 CRUD、退后台/真机熄屏推流（若同时验收 Android 端）并脱敏留存日志。
- [ ] **Step 3**: 仅针对真实通过的平台/条目，精确解除 `AGENTS.md` 与能力矩阵中的“未验收”声明（未实测项继续诚实留空），跑通 `node scripts/docs-sync-audit.js`。

> **2026-12-20 实机环境核对（仍保持未开卡/未勾选）**：本机当前经有线以太网连接的是两台 **Android 7.1.2（API 25）RK3288 工控机**（`192.168.5.2:5555` / `192.168.5.3:5555`），并非本卡硬前置要求的“真实 Linux/ARM 目标板 + USB V4L2 摄像头”；WSL 为 x86_64 开发环境且无 V4L2 采集设备。故 M4-7 的 `linux_local_service` 目标机部署、systemd 单元、V4L2 设备枚举、MJPEG/SSE、图库 CRUD 与真机熄屏推流**无法在本轮执行**，保持未勾选与“未验收”声明，不以 Android 实机结果替代。

---

### Task M4-8：Android 人员重命名 UI 结构守卫（M4-3b 后续补齐）

- **前置依赖**：`M4-3b` 已合入。**范围限定**：仅补测试守卫，不触碰 `MainActivity`（归 M4-5）；无 Robolectric，沿用本仓「源码结构守卫」范式（参照 `RegistryRecoveryUiStructureTest`）。
- **Background**：M4-3b 的重命名 UI 只有编译级覆盖（`RecoveryDialogBoundaryTest` 的抽方法探针不点击新入口），缺少对「入口接线 / 输入校验 / 调用顺序」的回归锚。安全关键的重加密与回滚已由仓库/存储层行为用例覆盖，本卡只补 UI 接线层。
- **Files / Allowlist:**
  - Create: 在现有 Android 单元测试目录下新建 `PersonRenameUiStructureTest.java`
  - Modify: `src/java/com/example/rk3288_opencv/EnrollmentAndModelUiController.java`（**仅当守卫暴露真实接线缺陷时**做最小修正）
- **Interfaces:**
  - Consumes: `EnrollmentAndModelUiController` 的 `showPersonManagementDialog` / `showRenamePersonPicker` / `promptRenamePerson` / `renamePerson` 源码文本（先剥离注释与字符串字面量再做结构匹配）。
  - Produces: 三条判别性结构断言——① 人员列表弹窗存在「重命名人员…」正按钮，且回调指向 `showRenamePersonPicker(entries, repo, names)`；② `promptRenamePerson` 在调用 `renamePerson(...)` 之前拒绝空 id 与新旧相同；③ `renamePerson` 的调用顺序为 `repo.renameUserId` → `names.rename` → `refreshGalleryFromRepository`（防止未来重排导致显示名或图库漏更新）。

- [x] **Step 1: 编写结构守卫（RED）**
  - 新建 `PersonRenameUiStructureTest`，按上述三条断言读取控制器源码；先断言当前接线存在（若不成立即说明 M4-3b 接线有缺陷）。
- [x] **Step 2: 运行并验证判别力**
  - Run: `.\gradlew.bat --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest --tests "*PersonRenameUiStructureTest*"`
  - Expected: PASS；再做两个变异（删除正按钮回调 / 调换 `renamePerson` 中 `names.rename` 与 `refreshGalleryFromRepository` 的顺序），要求恰好对应断言转红，恢复后全绿。
- [x] **Step 3: 最小修正（仅当暴露真实缺陷）**
  - 若 Step 1/2 暴露接线缺陷，在控制器内做最小修正；否则本卡不改生产代码。
- [x] **Step 4: 全量验证（GREEN）**
  - Run: `.\gradlew.bat --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest` 与 `node scripts/docs-sync-audit.js --skip-links`。
  - Expected: 全部 PASS；docs audit high/medium/low 均为 0。真机 UI 行为仍归属 M4-7/真机验收，不以结构守卫冒充。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`test(android): 补齐人员重命名 UI 结构守卫`
  - 已提交于特性分支 `feat/m4-code-closure`（`38fc4c6`），已随 PR #523 合入 `master`（squash `f0ba686`）。

> **2026-12-11 完成记录（分支 `feat/m4-code-closure`）**：新增 `tests/unit/java/com/example/rk3288_opencv/PersonRenameUiStructureTest.java`（284 行，3 条结构断言），剥离注释与字符串字面量后分别钉死：① `showPersonManagementDialog` 含「重命名人员…」正按钮并回调 `showRenamePersonPicker(entries, repo, names)`；② `promptRenamePerson` 在调用 `renamePerson` 前校验空 ID 与同 ID 并 `return`；③ `renamePerson` 严格按 `repo.renameUserId` → `names.rename` → `refreshGalleryFromRepository` 顺序执行。既有 `EnrollmentAndModelUiController.java` 接线已满足全部契约，未改生产源码。**判别力变异实测**：临时将正按钮回调改为 `null` 时仅第 1 条断言转红；临时将 `refreshGalleryFromRepository()` 移至 `names.rename(...)` 之前时仅第 3 条断言转红；干净还原后全绿。**全量验证**：`:app:testDebugUnitTest`（`-PRK_SKIP_OPENCV=true`）`428/428`（40 suites）通过；`docs-sync-audit --skip-links` `high=0, medium=0`（2 条 `low` 为跨日后 `as_of=2026-12-10` 提示）；`check-log-bypass.py` 0 违规。独立任务审校 `Spec compliant` / `Task quality: Approved`。**边界**：仅校验源码接线与顺序形态，不含 Robolectric 或真机 UI 交互。

### Task M4-9：M4-5 前台服务退出语义硬化与真机后台/隐藏预览复验（M4-5 后续）

- **前置依赖**：`M4-5` 已合入。**范围限定**：服务退出语义为纯代码小改；真机项须 RK3288 设备与用户真机验收授权，未授权时不得把本卡写成已完成。
- **Background**：M4-5 评估结论——除服务端 `--headless`（依赖 `M4-2a`，不在本卡）外无需追加功能性改动；JNI `preview.cpp` / `engine.cpp` 经复核不需要改（RTMP 活跃时 `getRenderFrame` 自身维持 500ms 消费窗口，隐藏预览不影响带框帧合成；`RtmpCameraInput` 允许 5 秒无新帧后重复上一帧，首帧延迟不构成失败）。剩余两项：① `CameraForegroundService` 对 `ACTION_START` 返回 `START_STICKY`，进程被杀后系统会重启一个无 Activity/Engine/采集的「僵尸通知」服务；② 真机退后台/熄屏与隐藏预览防泄露只有结构与单测覆盖。
- **Files / Allowlist:**
  - Modify: `src/java/com/example/rk3288_opencv/CameraForegroundService.java`、`tests/unit/java/com/example/rk3288_opencv/CameraForegroundServiceTest.java`、`docs/capability-matrix.md`、`docs/specs/archive/2026-10-17-rtmp-hidden-preview-design.md`
  - Test: `CameraForegroundServiceTest.java`（结构守卫）、真机复验记录
- **Interfaces:**
  - Produces: `ACTION_START` 路径返回 `START_NOT_STICKY`（进程死亡后不再自动复活空服务）；`CameraForegroundServiceTest` 增加源码结构断言，防止退回 `START_STICKY`；真机复验结果按条目写入能力矩阵与隐藏预览设计文档（未通过项继续如实留空）。

- [x] **Step 1: 编写失败测试（RED）**
  - 在 `CameraForegroundServiceTest` 增加结构断言：`onStartCommand` 的 `ACTION_STOP` 分支返回 `START_NOT_STICKY`，且默认（非停止）分支同样返回 `START_NOT_STICKY`；当前实现应为 FAIL。
- [x] **Step 2: 运行测试确认失败（RED）**
  - Run: `.\gradlew.bat --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest --tests "*CameraForegroundServiceTest*"`
  - Expected: FAIL，默认分支仍为 `START_STICKY`。
- [x] **Step 3: 最小实现（GREEN）**
  - 将默认分支改为 `START_NOT_STICKY`（服务只在监控运行期间有意义；进程死亡后由用户重新启动应用）。不改变通知、前台类型与停止委托语义。
- [ ] **Step 4: 自动化与真机验证**
  - Run: `:app:testDebugUnitTest`、`:app:assembleDebug`、`:app:lintDebug` 与 `node --test tests/scripts/android-boundary-contract.test.js tests/scripts/android-layout-entry-parity.test.js`。（**代码自动化已通过，待真机项完成后勾完本步**）
  - 真机（获授权后，两台分别执行）：开启后台运行 → 退后台/熄屏 5 分钟以上 → 确认预览可恢复、RTMP 接收端帧数持续增长、无 `CAMERA_INPUT_FAILED`；开启隐藏预览 → 截图/录屏被 `FLAG_SECURE` 拦截、两条预览路径不可见、识别面板/状态栏/通知栏无人名与置信度、RTMP 端仍有带框叠加；强杀进程 → 确认无遗留「后台运行中」通知。结果脱敏记录；未通过项不得写成已通过。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`fix(android): 前台服务退出不再自动复活并记录真机后台复验`
  - 实际提交为 `fix(android): 前台服务退出不再自动复活并补结构守卫`，已落在特性分支 `feat/m4-code-closure`（`d080f32`）并随 PR #523 合入 `master`（squash `f0ba686`）；Step 4 的真机复验仍未执行，真机记录不得由本步替代。

> **2026-12-11 纯代码子项完成记录（分支 `feat/m4-code-closure` @ `d080f32`；本卡整体仍待真机复验）**：`CameraForegroundService.onStartCommand` 默认启动分支已由 `START_STICKY` 改为 `START_NOT_STICKY`；`CameraForegroundServiceTest` 新增 `onStartCommandReturnsNotStickyInBothStopAndDefaultBranches()`（剥离注释后校验 `ACTION_STOP` 与默认分支均返回 `START_NOT_STICKY` 且方法内无 `START_STICKY`）。**RED 实测**：修改生产代码前运行 `*CameraForegroundServiceTest*` 失败（`7 tests completed, 1 failed`，第 103 行默认分支断言失败）。**GREEN 自动化实测**：Gradle 桩通道（`-PRK_SKIP_OPENCV=true`）`:app:testDebugUnitTest` `429/429`（含 `CameraForegroundServiceTest` `7/7`）、`:app:assembleDebug`、`:app:checkApkFaceModels`、`:app:lintDebug` 全部通过；Node `android-boundary-contract.test.js` + `android-layout-entry-parity.test.js` `7/7` 通过；`check-log-bypass.py` 0 违规。独立任务审校 `Spec compliant` / `Task quality: Approved`。**未完成**：无 RK3288 硬件与授权，Step 4 真机后台/熄屏与 `FLAG_SECURE` 复验及 `capability-matrix.md` / `2026-10-17-rtmp-hidden-preview-design.md` 真机记录均未执行，本卡保持未完全闭合。

> **2026-12-20 真机复验记录（部分通过，Step 4 保持未勾选）**：在机 A/机 B（RK3288 Android 7.1.2，`192.168.5.2:5555` / `.3`）安装真实 OpenCV+ncnn debug APK（无内置模型；`MainActivity` 首帧 Camera2 推入 ok）后实测：① 开启隐藏预览 + 禁止截屏后两机窗口均设置 `FLAG_SECURE`，`screencap -p` 输出 0 字节（基线为正常 PNG 152,627 / 143,775 字节）；② 开启后台运行并启动监控后 HOME 退后台 305s，两机进程存活、`CameraForegroundService` 持续 `isForeground=true`、`onStop` 记录「后台运行开启，保持采集与推流，已剪枝预览帧循环」、无崩溃与无 `CAMERA_INPUT_FAILED`；③ 回前台 `MainActivity` 存活无崩溃；④ `am force-stop` 后无残留 PID/服务/通知；测试后已恢复两机原始 `RK3288_Prefs.xml`。**未完成真机项**：RTMP 接收端帧数持续增长（未配置接收端）、关闭隐藏预览后的前台预览画面恢复、隐藏态两条预览路径/识别面板/状态栏文案的 UI 层级逐项取证（相机运行态 `uiautomator dump` 无法取 idle，仅由 `HiddenPreviewPrivacyTest` 等自动化覆盖）。完整记录见 `docs/guides/rk3288-device-acceptance.md` §7.2；`docs/capability-matrix.md` 与 `docs/specs/archive/2026-10-17-rtmp-hidden-preview-design.md` 已同步边界。

---

### Task M4-10：服务端 `--headless` 预览禁用闭环（M4-5 后续）

- **前置依赖**：`M4-2a`、`M4-5`、`M3-2`、`M3-3` 已合入。**范围限定**：仅服务端预览像素路径；Android 与 Web 侧不在本卡。
- **Background**：`M4-2a` 只解析 `--headless` 并在启动事件标注，`M4-5` 因当时前置未合入未实现其接口要求的「禁用静态预览合成与 JPEG 编码缓存写入」，`M4-9` 范围也不含此项（2026-12-10 核对登记，同日开卡）。当前 `getPreviewJpeg` 只要被请求就会刷新活跃窗口并调用 `EncodedPreviewCache::getOrEncode`，headless 进程仍可能被 HTTP 预览请求触发叠加绘制与 JPEG 编码。
- **Files / Allowlist:**
  - Modify: 服务入口 `win_local_service_main.cpp`、服务层 `FramePipeline.h`、`FramePipeline.cpp`、`JsonEndpointHandlers.cpp`（`handlePreviewJpg` 与内嵌 OpenAPI 镜像）、`StreamSessionRunner.h`、`StreamSessionRunner.cpp`（MJPEG 入口门控）、`docs/windows-web-spa/openapi.yaml`、`docs/windows-web-spa/feature_parity.md`、`docs/capability-matrix.md`
  - Test: `tests/win/test_frame_pipeline_reload.cpp`、`tests/win/test_http_faces_server.cpp`、`tests/scripts/openapi-mirror.test.js`
- **Interfaces:**
  - Consumes: `ServiceCliOptions::headless`（`M4-2a`）、`EncodedPreviewCache`（`M3-2`）、`hasActivePreviewConsumer()` 与 `SideEffectSink::publish(drawOverlay)`（`M3-3`）。
  - Produces:
    - `FramePipeline::setHeadlessMode(bool)` 与 `bool isHeadlessMode() const`：进程期常量，由入口在首次 `initialize` 前按 `cli.headless` 设置（`FullRestart` 复用同一实例，标志保持）；
    - headless 语义：`getPreviewJpeg()` 直接返回 `nullptr` 且**不刷新** `lastPreviewAccessMs_`、不调用 `EncodedPreviewCache::getOrEncode`（`encodeCount()` 恒 0）；`hasActivePreviewConsumer()` 恒 `false` ⇒ `SideEffectSink::publish` 的 `drawOverlay` 恒 `false`，不产生叠加绘制开销；渲染帧仍按原路径写入 `render_.bgr`，`/api/v1/faces` 快照与 SSE 识别结果不受影响；
    - `GET /api/v1/preview.jpg` 在 headless 下返回 `503` + `{"error":"headless_no_preview"}`（与 `frame_unavailable` 区分）；`GET /api/v1/preview.mjpeg` 在写 `200` 流式头**之前**返回同样 `503` JSON，不进入 `provider_` 逐会话 `imencode` 回退；
    - `openapi.yaml` 与内嵌 OpenAPI 镜像为两个预览端点补充 headless `503` 语义（`openapi-mirror.test.js` 的 `SEMANTIC_PINS` 不变），`feature_parity.md` 与 `capability-matrix.md` 把「服务端 `--headless` 未实现」改为已实现并注明预览端点行为。

- [x] **Step 1: 编写失败测试（RED）**
  - `test_frame_pipeline_reload.cpp` 新增 `headless_mode_disables_preview_encode`：headless 下发布渲染帧后 `getPreviewJpeg()` 返回 `nullptr`、`EncodedPreviewCache::encodeCount() == 0`、`hasActivePreviewConsumer()` 在 500ms 窗口内反复调用恒 `false`；关闭 headless 后同一帧首次请求编码一次、二次命中同一只读缓冲。
  - `test_http_faces_server.cpp` 新增 `headless_preview_endpoints_return_503`：headless 管道下 `GET /api/v1/preview.jpg` 返回 503 且错误码 `headless_no_preview`；`GET /api/v1/preview.mjpeg` 在流式头之前返回 503 JSON；`GET /api/v1/faces` 与 `GET /api/v1/health` 仍 200。
  - `openapi-mirror.test.js` 断言两个预览端点的 `503` 描述在 `openapi.yaml` 与内嵌镜像中一致。
- [x] **Step 2: 运行测试确认失败（RED）**
  - Run: Windows `win_unit_tests`（筛选 `FramePipeline` / `HttpFaces`）；`node --test tests/scripts/openapi-mirror.test.js`
  - Expected: FAIL，尚无 headless 门控与 `headless_no_preview`。
- [x] **Step 3: 最小实现 headless 门控（GREEN）**
  - `FramePipeline` 增加 headless 标志与查询接口，在 `getPreviewJpeg`、`hasActivePreviewConsumer` 首行短路；`win_local_service_main.cpp` 在 `initialize` 前按 `cli.headless` 设置并确认脱敏启动事件（只含 `headless=1`，不含路径与凭据）；
  - `handlePreviewJpg` 与 `StreamSessionRunner::runMjpeg` 按 `isHeadlessMode()` 返回 `headless_no_preview`；同步更新 `openapi.yaml`、内嵌 OpenAPI 镜像与两份文档备注。
- [x] **Step 4: 验证通过（GREEN）**
  - Run: Windows `win_unit_tests`；WSL `linux_local_service` + `linux_service_smoke`；`node --test tests/scripts/openapi-mirror.test.js tests/scripts/web-contract.test.js tests/scripts/config-contract.test.js`；`node scripts/docs-sync-audit.js --skip-links`（`high=0, medium=0`）。
  - Expected: 全部 PASS；headless 下预览端点 503、编码计数 0，非 headless 行为与 `M3-2`/`M3-3` 读数一致。
- [x] **Step 5: 提交草案（待用户许可）**
  - 建议信息：`feat(service): 在 --headless 模式下禁用预览合成与 JPEG 编码缓存`
  - 已提交于特性分支 `feat/m4-code-closure`（`14548a1`），已随 PR #523 合入 `master`（squash `f0ba686`）。

> **2026-12-10 完成记录（分支 `feat/m4-code-closure`）**：`FramePipeline` 新增进程期原子开关 `setHeadlessMode(bool)` / `isHeadlessMode()`（`initialize`/`shutdown`/`reloadRuntime` 不重置，保留 `FullRestart` 语义）；headless 下 `getPreviewJpeg()` 短路返回 `nullptr` 且不刷新 `lastPreviewAccessMs_`、不触发 `EncodedPreviewCache::getOrEncode()`，`hasActivePreviewConsumer()` 恒返 `false` 使 `SideEffectSink::publish(..., drawOverlay=false)` 跳过叠加绘制，`tryGetRenderState()` 同步跳过刷新活跃窗口，`snapshotFaces()` 与 SSE 不受影响。`win_local_service_main.cpp` 在首次 `initialize` 前注入 `cli.headless` 并保持 `app_start` 脱敏 `headless=1`。`handlePreviewJpg` 与 `StreamSessionRunner::runMjpeg`（在写 200 头与 `provider_` 回退前）返回 `503 headless_no_preview`；`openapi.yaml`、`kOpenApiJson`、`feature_parity.md` 与 `capability-matrix.md` 同步更新。**RED 实测**：`openapi-mirror.test.js` 因内嵌镜像缺 503 描述失败（3/4）；Windows `win_unit_tests` 编译报 `setHeadlessMode`/`isHeadlessMode` 未定义失败。**GREEN 实测**：Windows `win_unit_tests` + `win_local_service` 构建通过，`win_unit_tests` 自定义 bool `157/157`、GTest `73/80` 通过（7 条既有 Windows symlink `GTEST_SKIP`，`*Headless*` `3/3` 全绿）、`core_unit_tests` PASS（隔离 `TEMP`/`TMP`）；WSL `linux_local_service` `[126/126]` 与 `linux_service_smoke`（1.78s）、`core_unit_tests`（0.75s）均 PASS，且实跑 `linux_local_service --headless` 图片序列端到端验证 `/api/v1/health` 200、`/api/v1/faces` 200、`/api/v1/preview.jpg` 与 `/api/v1/preview.mjpeg` 返回 `503 headless_no_preview`、`event_log.jsonl` 含 `headless=1`；Node 契约 `23/23` PASS；`docs-sync-audit --skip-links` `0/0/0`；RAII/层依赖/日志旁路扫描全 0 违规。独立任务审校（`Spec compliant` / `Task quality: Approved`）无 Critical/Important 问题，记录 2 项 Minor（测试辅助循环早退判断与 503 HTTP reason 文案细节）留作可选打磨。**边界**：Web 预览页对 `503 headless_no_preview` 的友好提示文案属 Web 侧后续收口，不在本卡。

> **边界**：Web 预览页在 headless 下会收到 `503 headless_no_preview`，其友好提示与文案属 Web 侧后续收口，不在本卡；`/api/v1/faces` 快照与 SSE 不读预览像素，不受影响。

---

## 8. 执行模型自查打卡表（每卡交付前逐项勾选）

- [ ] 本次是否仅改了**单张任务卡 Allowlist 内**文件，且原样保留了 `M CLAUDE.md` 与外部会话脏文件？
- [ ] 代码卡片是否严格做过 **RED（先看真实失败）→ GREEN（最小修复）**，未删改或放宽既有断言、未私加跳过？
- [ ] Web 改动是否全部在 **Windows PowerShell（`pnpm 10.33.0`）** 执行 `lint` / `test` / `build` / `bundle:check`（首屏 `<= 700 KB`）与 E2E，未在 WSL 跑 `pnpm install`？
- [ ] 新增/修改的文档是否通过 `node scripts/docs-sync-audit.js --skip-links`（`high=0, medium=0`，0 `refpath`、0 `file://`、0 全角字符）？
- [ ] 同错连续 2 次失败是否已立即按 `§0.3` 熔断上报，没有第 3 次盲试？
- [ ] 汇报是否只陈述本次实测命令与真实输出，未把缺资产跳过、桩通道或无真机项写成全功能/硬件已验收？
