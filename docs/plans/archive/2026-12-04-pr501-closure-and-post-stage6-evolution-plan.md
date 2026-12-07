<!-- DOCSYNC_DOC
type=plan
status=snapshot
as_of=2026-12-07
-->

# PR #501 收口修复与 Post-Stage 6 后续演进任务执行手册（面向弱执行模型 SOP 版）

> **For agentic workers / 执行器适配说明**：本手册专用于约束较弱执行模型 **`deepseekv4.1flash1017`（运行于 Claude Code Desktop / ccswitch / opencode go）** 按原子任务逐卡安全交付。执行前请先读 `AGENTS.md`（规则事实源）及对应任务卡的 **Allowlist 全部源码**；每完成 1 个步骤即勾选 `- [ ]` → `- [x]`。
>
> **Goal**：完成 PR #501（`feat/tech-debt-stage4-6`，基线 `d3081b5`）合并前剩余 **1 项 Web E2E 真实回归 + 6 项 `Important` + 6 项 `Minor`** 收口修复、全量本地/远端 CI 复验与 squash 合并；随后按短周期独立 PR 有序推进遗留 CI 门禁、Task 5a 实机验收及 `§4` 长期架构演进。
>
> **Architecture**：Part I（PR #501 收口）拆成 **6 张零文件交集的任务卡（`C1`–`C6`）并行收尾 → `C7` 文档口径统一与全量本地 CI → `C8` 远端复核与 squash 合并**；Part II（Post-PR #501 演进）拆为 **2 条运维/门禁轨道（`Track A-1`、`Track A-2`）+ 4 个长期架构阶段（`Phase E1`–`E4`）**，通过前置“反向依赖清理”把双轨内核下沉与目录迁移的风险隔离到最小。
>
> **Tech Stack**：C++17（MSVC VS2022 x64 / GCC 13 / NDK）、CMake + Ninja / Presets、Android Java 11（Gradle 9.0 + Java 21 CI）、React 18 + TypeScript + Ant Design 5.27 + React Router 7 + Vite 8 + Vitest 4 + Cypress 13（pnpm 10.33.0）、Python 3、Node.js 22、GitHub Actions。
>
> **执行状态（2026-12-04）**：C1–C6 已提交（`67839bf`、`9f43768`、`a1e8f28`、`2dd24e4`、`28000a6`、`74d1e67`）并通过本地 Windows/Linux/Android 验证；C7 文档口径已同步；C8 需用户明确授权后执行。
>
> **2026-12-07 复核（归档时）**：PR #501 已 squash 合入 `master`，C1–C8 全部完成；`Track A-1` 的 `A1-1`/`A1-2`/`A1-4` 与 `Phase E1`–`E3` 已完成，`A1-3`（`linux` 转必需检查）与 `A2-1`（实机验收）仍未完成；`Phase E4` 由 2026-12-05 计划的 `M1`/`M2` 系列取代落地。本计划自此转为 `status=snapshot` 并归档于 `docs/plans/archive/`。

> **Spec / 上游事实源**：`docs/plans/archive/2026-12-01-tech-debt-and-architecture-remediation-plan.md`、`docs/architecture/ARCHITECTURE.md`、`docs/guides/build-and-test.md`、`docs/guides/ci-local-mapping.md`、`AGENTS.md`。

---

## 0. 执行模型硬性护栏（`deepseekv4.1flash1017` 必读，逐条强制遵守）

> 弱执行模型禁止“自己发挥、顺手重构、跨卡片改文件或凭记忆写 API”。下面 6 条规则优先级高于任何临时判断。

1. **单卡原子执行 + Allowlist 白名单死锁**：
   - 每次只接 **1 张任务卡**。动手改任何代码前，**必须先用读文件工具完整读取本卡 Allowlist 列出的全部文件**；未读源码前禁止写修改。
   - **严禁编辑 Allowlist 之外的任何文件**。若发现修复必然波及 Allowlist 外超过 **3 个**文件，立即停手并原样上报受影响路径，等待人工裁决。
2. **先测试变红（RED）→ 最小修复（GREEN）铁律**：
   - 每个代码任务卡都规定了“先加失败测试并运行确认失败（RED）→ 再改最少代码使测试通过（GREEN）”。禁止先改实现再补测，严禁为了变绿删掉、注释或放宽原有断言，严禁私加 `GTEST_SKIP`、`@Ignore` 或 `continue-on-error: true`。
3. **两击熔断机制（Stop & Escalate）**：
   - 同一个编译错误、链接错误或测试失败，连续修改尝试 **2 次** 仍未通过时，**立即停止编辑（严禁第 3 次盲试）**！原样输出：① 失败的完整命令、② 关键错误输出原文、③ 已改动的 `git diff --stat`，交由人类或高阶模型接管。
4. **宿主与环境铁律（最容易踩坑的 5 件事）**：
   - **Worktree 与脚本宿主**：若在 Windows 下新建了 git worktree，禁止从 WSL 对该 worktree 直接运行 `git` 或 `scripts/check-raii-violations.py`，应在 **Windows PowerShell / Git Bash** 运行。
   - **Web 依赖红线**：`web/node_modules/` 含 Windows 原生绑定（`@rolldown/binding-win32-x64-msvc` 等），**严禁在 WSL/Linux 下对 `web/` 运行 `pnpm install`**！Web 的 `lint`/`test`/`build`/`bundle:check` 与 `scripts/run-web-e2e.ps1` 一律在 **Windows PowerShell（pnpm 10.33.0）** 运行。
   - **Windows VS2022 参数与 TEMP**：使用 `Visual Studio 17 2022` 构建与测试必须显式带 `--config Release` / `-C Release`；跑 `win_unit_tests` 前须先在当前 PowerShell 进程设置独立临时目录：`$env:TEMP = "$PWD\cache\reports\win-unit-tests-temp"; $env:TMP = $env:TEMP`（避免 `std::filesystem::temp_directory_path()` 在受限会话报错 5 导致 `test_log_rotation` 失败）。
   - **WSL 构建 PATH 净化**：在 WSL 运行 Linux CMake/CTest 前**必须先执行** `export PATH=/usr/bin:/bin:/usr/sbin:/sbin`，防止 CMake 误抓 Windows Anaconda 的 OpenJPEG/tiff；构建目录一律放在 `cache/builds/<name>`，严禁在仓库根目录建 `build/`。
   - **编码与 C++ 标准**：全仓固定 **C++17**、UTF-8；Python 文件文本读写及标准流须显式 UTF-8；关键硬件/算法/JNI 逻辑注释用简体中文解释“为什么”。
5. **现场保护与 Git 禁令**：
   - 工作区当前保留有既有未提交单行修改 `M CLAUDE.md`（本机 `.claude/CLAUDE.md` 记忆例外说明），**严禁修改、暂存、提交、revert 或 `git reset` 该文件**。
   - 严禁执行 `git add -A`、`git commit --no-verify`、`git commit --amend`、`git reset --hard`；每张卡验证全部通过后，只列出改动清单、实测输出与建议提交信息（Conventional Commits：英文 `type(scope): 中文描述`，≤ 72 字符，无末尾句号），**获得用户明确许可后才能执行 `git commit` / `git push`**；合入 `master` **只允许 Squash and Merge**。
6. **文档门禁防错（极其重要）**：
   - 严禁在仓库任何 `.md` 文件内写本机绝对路径（盘符/WSL 绝对路径）或 `file://` 协议链接，必须使用仓库相对链接或反引号仓内路径。
   - 凡是**仓库里尚未创建**的未来目录或新文件名，未建文件前**严禁在 `.md` 中用反引号包裹成路径样式**，否则 `scripts/docs-sync-audit.js` 会报 `refpath` 告警。
   - 长期演进轨标为 **`[需短设计评审]`** 的任务（`E2-3`、`E3-1`、`E3-2`、`E4-1`..`E4-3`），开工前必须先产出一页以内的接口/方案确认单并获批准，禁止弱模型自行拍板大重构。

---

## 1. Review Focus（5 类已实证高频失守边界，对应任务卡死守）

> 每次 Code Review 与自验必须逐项核对以下 5 条边界是否已被自动化测试钉死：

1. **`antd` `ConfigProvider` 条件包裹触发路由树卸载重挂载** → 归属 **Task C1**：`web/src/App.tsx:56` 若传 `locale={undefined}`，`antd@5.27.0` 在 `locale` 到来后才插入 `<LocaleProvider>`，导致 `<HashRouter>` 与 `<SplashPage />` 整棵重挂载、重置 `did` ref 并双发 `GET /api/v1/settings`。测试须模拟真实 `if (locale)` 包裹语义并断言 `GET /api/v1/settings` 严格为 `1` 次。
2. **Linux V4L2 枚举 `ENOENT` 刷屏与跨像素格式污染** → 归属 **Task C2**：`/dev/video0..63` 遍历遇到不存在节点未跳过 `ENOENT` 会每次吐 ~62 条 `logWarn`；`VIDIOC_G_FMT` 回退未校对 `format.fmt.pix.pixelformat == pixelFormat` 会把当前格式分辨率错挂到其他格式；`v4l2_fmtdesc` 循环外声明未清零保留字违背 UAPI。
3. **RAII 扫描器表达式间隙漏洞（5 类可复现漏报）** → 归属 **Task C3**：`scripts/testing/raii.py` 若用黑名单排除表达式运算符，会放行函数实参内的命名空间调用（`foo(bar, rk_win::net::closeSocket(s))`）以及 `&&` / `||` / `?:` / `<<` 右侧裸调用；必须改用返回类型声明间隙**白名单**并在回归测试钉死全部 5 例。
4. **JNI OOM 残留明文向量与错误码吞并** → 归属 **Task C4**：`bridge_enrollment.cpp` 先 `memcpy` 512 维明文到复用 direct `ByteBuffer` 再调 `NewFloatArray` 会在 OOM 时留下明文模板；`bridge_gallery.cpp:103` 与 `bridge_runtime.cpp` 需用 `readStringChecked` 区分 `Null` 与 `Oom`，避免 OOM 被吞成空串误报。
5. **`asof-drift.js` 重复拉起子进程与 `master` push 静默空转** → 归属 **Task C5**：对 70+ 篇文档逐篇执行 `git diff` 产生 140+ 次子进程导致单测超时；`push` 到 `master` 时 `merge-base HEAD origin/master == HEAD` 导致 `diff` 恒为空而漏检，须改为分支/工作区变更文件缓存与 `base === head` 时回退 `HEAD^`。

---

## 2. 全局执行顺序、并行轨道与依赖关系（调度总图）

### 2.1 全阶段依赖 DAG

```mermaid
flowchart TD
    B["PR #501 当前基线 @ d3081b5 (feat/tech-debt-stage4-6)"] --> C1["Wave P1 - Task C1 [并行]\nWeb E2E 3条缓存回归 + webroot 重建"]
    B --> C2["Wave P1 - Task C2 [并行]\nV4L2 ENOENT/G_FMT/循环结构体 + 格式枚举"]
    B --> C3["Wave P1 - Task C3 [并行]\nRAII 白名单间隙修复 + 5条漏报回归"]
    B --> C4["Wave P1 - Task C4 [并行]\nJNI OOM/明文顺序 + ScopedFd/File 自重置"]
    B --> C5["Wave P1 - Task C5 [并行]\nasof-drift 集合缓存与 HEAD^ 回退"]
    B --> C6["Wave P1 - Task C6 [并行]\nCMakeLists 交叉编译 JDK 与冗余 OpenSSL 清理"]

    C1 --> C7["Wave P2 - Task C7 [严格汇聚]\n计划与 ARCHITECTURE 口径统一 + 全量本地 CI + 更新 PR 正文"]
    C2 --> C7
    C3 --> C7
    C4 --> C7
    C5 --> C7
    C6 --> C7

    C7 --> C8["Wave P3 - Task C8 [严格串行]\n远端 17/17 + E2E 全绿确认 -> Ready -> Squash Merge -> 对齐本地 master"]

    C8 --> A1["Track A-1 [Post-PR #501 并行 PR]\nCI 门禁转阻断与弃用 Action 升级"]
    C8 -.-> A2["Track A-2 [硬件就绪触发]\nTask 5a V4L2/ARM/systemd 真机实测"]
    C8 --> E1["Phase E1 [Post-PR #501 并行 PR]\nP-ARCH-03 配置单一事实源 + enableLibyuv 降级"]
    C8 --> E2["Phase E2 [Post-PR #501 并行 PR]\nP-ARCH-02 JsonLite 下沉 src/cpp + 日志旁路门禁"]

    C3 -.-> A1
    C1 -.-> A1
    E2 --> E3["Phase E3 [短设计后串行两 PR]\nP-ARCH-01 ProfileWinRecognizer + FrameProcessor 接核心"]
    C8 --> E3
    E2 --> E4["Phase E4 [最后执行 三步串行]\nP-ARCH-04 解耦 adapters -> rk_service 别名 -> 服务目录迁移"]
    E3 --> E4
    A2 -.-> E4
```

### 2.2 并行与串行调度总表（开干前先查本表）

| 波次 / 轨道 | 包含任务 | 是否可并行 | 严格前置依赖 | 单模型推荐串行次序 / 多 Worker 拆分建议 |
|---|---|---|---|---|
| **Wave P1（Part I 代码修复）** | `C1`、`C2`、`C3`、`C4`、`C5`、`C6` | **全部 6 卡完全并行（Allowlist 零文件交集）** | 基线 `d3081b5`（已在 PR #501） | 单模型按 **`C1 → C3 → C5 → C4 → C2 → C6`** 顺序逐卡提交；若开多个独立分支/worktree 并行，禁止在 WSL 对 Windows worktree 跑脚本 |
| **Wave P2（Part I 收口校验）** | `C7` | **不可并行（单一汇聚点）** | **必须等 `C1`–`C6` 全部合入同一分支且各自单测通过** | 在 `C1`–`C6` 全绿后一次性改两份文档 + 跑全量本地 CI + 更新 PR #501 正文 |
| **Wave P3（PR #501 合并）** | `C8` | **严格串行** | `C7` 已推送且远端 17/17 + E2E 34/34 全绿 + 用户授权 | Ready → Squash & Merge → 等用户确认后重置本地 `master` 至 `origin/master` |
| **Track A-1（CI 收口）** | `A1-1`..`A1-4` | **A1-4 可独立开 PR**；`A1-1` 等 `C3` 合并稳定；`A1-2` 等 `C1` 合并稳定；`A1-3` 等 `linux-build-test` 连续绿 | PR #501 已合并 | 与 `Phase E1`、`Phase E2` 互不冲突，可各自独立短 PR 并行；`A1-1..A1-3` 均改 `.github/workflows/ci.yml`，同文件建议合并为 1 个或串行提交 |
| **Track A-2（Task 5a 硬件）** | `A2-1` | **外部硬件门控，随时独立进行** | 目标 Linux/ARM 硬件 + 真实 USB V4L2 摄像头 | 与 `E1`–`E3` 无文件阻塞；为 `E4` 目录大迁移的推荐前置信号 |
| **Phase E1（`P-ARCH-03`）** | `E1-1` → `E1-2` | **可与 `Track A-1`、`E2` 并行（独立短 PR）**；内部建议 `E1-1 → E1-2` 同 PR 串行 | PR #501 已合并 | **推荐成为 Post-PR #501 第 1 个架构演进 PR**（改动可控、机械检查立竿见影） |
| **Phase E2（`P-ARCH-02`）** | `E2-1`、`E2-2`、`E2-3` | `E2-1` 与 `E2-2` 可同阶段或分两个独立小 PR 并行；`E2-3` 属于 Android 线，与 C++ 完全解耦可并行 | PR #501 已合并 | **`E2-1` 是 `Phase E4` 的硬前置**（先消掉 `src/cpp/` 对 `vf_service/JsonLite.h` 的 2 处反向依赖） |
| **Phase E3（`P-ARCH-01`）** | `E3-1` → `E3-2` | **内部严格 `E3-1 → E3-2` 串行（拆 2 个短 PR）**；勿与 `E4` 并行 | PR #501 已合并（建议 `E2-1` 后启动） | 均触及 Windows/Linux 管线与 CMake 目标清单，必须先完 `E3-1` 并跑完基准性能与服务单测，再开 `E3-2` |
| **Phase E4（`P-ARCH-04`）** | `E4-1` → `E4-2` → `E4-3` | **严格最后执行，内部三步绝对串行** | **硬前置：`E2-1` + `E3-2` 已合入**；软前置：`A2-1` 实机通过 | 触及 ~104 个 `rk_win` 引用与全部构建/CI 路径过滤，严禁与任何其它 C++/CMake PR 并发 |

---

## 3. Part I：PR #501 合并前收口原子任务卡（当前分支 `feat/tech-debt-stage4-6`）

> 以下 `C1`–`C6` 共覆盖已查明的 **Web E2E 3 条回归 + 5 项代码中 `Important` + 5 项代码中 `Minor`**（剩余 `Important #5` 与 `Minor #6` 由汇聚卡 `C7` 统一处置）。

### Task C1：修复 Web E2E 3 条缓存回归用例 `[Wave P1 | 并行可开 | P0 真实回归]`

- **解决问题**：远端 `web-build-test` Step 12 `Test (E2E)` 在 3 条用例（`内存缓存避免重复请求，过期后重新请求服务端`、`本地缓存bad-shape按有效期与格式决定是否请求后端`、`本地缓存failed-envelope按有效期与格式决定是否请求后端`）报 `AssertionError: expected [ Array(2) ] to have a length of 1 but got 2`。
- **根因锚点**：`web/src/App.tsx:56` 用 `useState<Locale | undefined>(undefined)` 异步加载 antd locale；`antd@5.27.0` 的 `ConfigProvider` 仅在 `locale` 为 truthy 时才包裹 `<LocaleProvider>`，导致 `locale` 从 `undefined` 变成对象时 `ConfigProvider` 子节点类型切换、整棵 `<HashRouter>` 与 `<SplashPage />` 重挂载、重置 `SplashPage` 的 `did.current`，引发竞态双发 `GET /api/v1/settings`。现有 `web/src/__tests__/App.routes.test.tsx:90` mock 了透传 `ConfigProvider`，未能抓住该重挂载。
- **Allowlist（仅允许修改以下路径）**：
  - `web/src/App.tsx`
  - `web/src/__tests__/App.routes.test.tsx`
  - `src/service/app/webroot/`（由 Windows `pnpm -C web build` 自动重写，禁止手工编辑）

- [x] **Step 1：通读 Allowlist 与关联页面确认现状**
  - 读取 `web/src/App.tsx`、`web/src/__tests__/App.routes.test.tsx:85-165, 380-469` 及 `web/src/app/pages/SplashPage.tsx:14-30`。
- [x] **Step 2：先在 `web/src/__tests__/App.routes.test.tsx` 补失败回归测试（RED）**
  - 将 `vi.mock('antd', ...)` 中的 `ConfigProvider` 改写为**显式模拟 antd 条件包裹语义**：当传了 truthy `locale` 时包裹一层虚拟组件（如 `function MockLocaleProvider({ children }) { return children }`），为 `undefined` 时直接返回 `children`（保持不引入额外 DOM 节点，但让 React 调和时真实经历元素类型切换）。
  - 新增测试用例：以默认 `zh-CN` 挂载 `<App />`，await 首轮微任务使异步 `import('antd/locale/zh_CN')` 解析完成后，断言 `routeSpy.splash` **仅被调用 1 次**（若 `App.tsx` 仍以 `undefined` 起步导致重挂载，此处应变为 `2` 次并 **FAIL**）。
- [x] **Step 3：运行 Vitest 确认新测试变红（RED，Windows PowerShell）**
  - 命令：`pnpm -C web test`
  - 预期：`App.routes.test.tsx` 中新增用例失败（`expected 2 to be 1`）。
- [x] **Step 4：修改 `web/src/App.tsx` 固定从首帧挂载 `<LocaleProvider>`（GREEN）**
  - 在 `AntdAndRouteInner` 外定义模块级常量：`const EMPTY_LOCALE = { locale: '' } as Locale`（验证 `antd` `useLocale` 在 `exist && !localeCode` 时原生回退 `en_US`，0 字节额外包导入）。
  - 将 `web/src/App.tsx:56` 的 `useState<Locale | undefined>(undefined)` 改为 `useState<Locale>(EMPTY_LOCALE)`。禁止改动 `useMemo(..., [])`、`useEffect` 取消门和路由表。
- [x] **Step 5：全量 Web 验证与 E2E 复核（Windows PowerShell，严禁在 WSL 跑）**
  - 命令 1（构建与包预算）：`pnpm -C web lint && pnpm -C web test && pnpm -C web build && pnpm -C web bundle:check`
  - 预期 1：lint 退出码 0；Vitest 13 个文件 **全部通过**；build 成功更新 `src/service/app/webroot/`；`bundle:check` 输出 PASS 且 `≤ 700 KB`（较之前 ~643 KB 应几乎零增长）。
  - 命令 2（Cypress 34 条 E2E 实测）：`pwsh -NoProfile -File scripts/run-web-e2e.ps1`
  - 预期 2：`app.cy.ts` **34/34 通过，0 失败**（重点确认那 3 条缓存用例全部通过），`coverage:report` 正常生成。
- [x] **Step 6：产出验收汇总并等待确认**
  - 建议提交信息：`fix(web): 固定首帧 Locale 占位消除路由树重挂载导致的双发请求`

---

### Task C2：修复 Linux V4L2 枚举刷屏、跨格式错配与枚举细节 `[Wave P1 | 并行可开 | Important #1, #2 + Minor #1]`

- **解决问题**：
  1. `CameraSource.cpp:257-262` 对 `/dev/video0..63` 不存在节点打印 ~62 条 `logWarn` 刷屏（`Important #1`）；
  2. `CameraSource.cpp:115-130` `G_FMT` 回退未检查 `format.fmt.pix.pixelformat == pixelFormat`，会跨像素格式错配分辨率与帧率，且 `:134-143` `v4l2_fmtdesc desc{}` 在循环外声明未每次清零保留字（`Important #2`）；
  3. `CameraFormatEnumeration.h:136-138, 168-176` 离散分支重复调用 `enumSize(0, first)`，且 `addForSize` 未提前拦截 `<=0` 尺寸（`Minor #1`）。
- **Allowlist（仅允许修改以下路径）**：
  - `src/service/src/CameraSource.cpp`
  - `src/service/include/vf_service/CameraFormatEnumeration.h`
  - `tests/cpp/test_camera_format_enumeration.cpp`

- [x] **Step 1：通读 Allowlist 全部源码**
  - 完整读取 `src/service/src/CameraSource.cpp`、`src/service/include/vf_service/CameraFormatEnumeration.h`、`tests/cpp/test_camera_format_enumeration.cpp`。
- [x] **Step 2：先在 `tests/cpp/test_camera_format_enumeration.cpp` 补两条失败回归测试（RED）**
  - 用例 1（`DiscreteSizeDoesNotCallIndexZeroTwice`）：构造返回 2 个离散尺寸的 `enumSize` 并在回调内统计每个 `index` 的调用次数；断言 `buildCameraFormats(...)` 后 `index == 0` 调用次数**精确为 `1`**（改前 `CameraFormatEnumeration.h:169` 和 `:172` 各调 1 次，会是 `2` 次并 **FAIL**）。
  - 用例 2（`NonPositiveSizeSkipsIntervalEnumeration`）：`enumSize` 返回 `width = 0, height = 480`（或负数），记录 `enumInterval` 调用计数并断言 `enumInterval` **调用次数为 `0`**（改前 `addForSize` 会继续进入 `enumInterval` 并转 `uint32_t`，导致 **FAIL**）。
  - 注：`CameraSource.cpp` 中依赖真实 `ioctl` fd 的分支不在纯内存单元测试强行模拟 kernel fd，按 CMake `linux_local_service` + 静态走读/烟测验证。
- [x] **Step 3：运行 `core_gtest_tests` 确认新单测变红（RED）**
  - WSL（净化 PATH）构建：`cmake --build --preset linux -j "$(nproc)" --target core_gtest_tests`
  - 运行：`ctest --preset linux -R '^core_gtest_tests$' --output-on-failure`（或 `--gtest_filter=CameraFormatEnumeration.*`）。
  - 预期：新增 2 条用例失败。
- [x] **Step 4：实施 `CameraFormatEnumeration.h` 与 `CameraSource.cpp` 最小修复（GREEN）**
  - 修改 `src/service/include/vf_service/CameraFormatEnumeration.h`：
    1. 在 `addForSize(int width, int height)` 开头加早退守卫：`if (width <= 0 || height <= 0) return;`；
    2. 在 `Discrete` 分支，先直接调用 `addForSize(first.width, first.height);`，随后循环改为 `for (unsigned index = 1;; ++index)` 枚举剩余尺寸，避免重复触发 `enumSize(0, ...)`。
  - 修改 `src/service/src/CameraSource.cpp`：
    1. 第 257–262 行：`const int savedErrno = errno;` 后，仅当 `savedErrno != ENOENT` 时才调用 `rklog::logWarn(...)`，节点不存在直接 `continue`；
    2. 第 115–130 行：`source.current` lambda 捕获 `pixelFormat`，调用 `VIDIOC_G_FMT` 后立即校对 `if (format.fmt.pix.pixelformat != pixelFormat) return false;`，避免跨像素格式张冠李戴；
    3. 第 134–143 行：`appendFormats` 循环体内每轮构造全新 `v4l2_fmtdesc desc{}; desc.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; desc.index = index;` 再调用 `xioctl(fd, VIDIOC_ENUM_FMT, &desc)`（满足 V4L2 UAPI 保留字清零要求）；并在循环结束后检查：若所有已枚举像素格式均未产出任何条目（`out.empty()`），再单独读一次 `VIDIOC_G_FMT` + `VIDIOC_G_PARM` 按实际 `format.fmt.pix.pixelformat` 做一次设备级兜底追加（仅在 `width > 0 && height > 0 && fps > 0` 时追加）。
- [x] **Step 5：编译并运行验证（WSL + 可选 Windows，严禁跳步）**
  - WSL（先 `export PATH=/usr/bin:/bin:/usr/sbin:/sbin` 与设定 `OPENCV_ROOT`/`OPENCV_CONTRIB_ROOT`）：
    - `cmake --preset linux`
    - `cmake --build --preset linux -j "$(nproc)" --target core_gtest_tests linux_local_service`
    - `ctest --preset linux -R 'core_gtest_tests|linux_service_smoke' --output-on-failure`
  - 预期：`core_gtest_tests` 全绿（含两条新增 `CameraFormatEnumeration.*`），`linux_local_service` 无新增编译告警并成功通过 `linux_service_smoke`。
- [x] **Step 6：产出验收汇总并等待确认**
  - 建议提交信息：`fix(linux,win): 过滤 V4L2 ENOENT 告警、校验 G_FMT 像素格式并收敛枚举边界`

---

### Task C3：修补 RAII 扫描器 5 类可复现漏报 `[Wave P1 | 并行可开 | Important #3 + Minor #5]`

- **解决问题**：`scripts/testing/raii.py:72-104` 在函数实参内的命名空间限定调用（`foo(bar, rk_win::net::closeSocket(s))`）与逻辑/三目/流表达式右侧裸调用（`a && close(fd)`、`a ? b : close(fd)`、`std::cout << close(fd)`、`a ? b : rk_win::net::closeSocket(s)`）下全部漏报；第 72/89 行 `in ('*','&')` 为死代码；`tests/scripts/test_raii_scanner.py:1` 顶部 docstring 过时。
- **Allowlist（仅允许修改以下路径）**：
  - `scripts/testing/raii.py`
  - `tests/scripts/test_raii_scanner.py`

- [x] **Step 1：通读 Allowlist 全部源码**
  - 完整读取 `scripts/testing/raii.py`（166 行）与 `tests/scripts/test_raii_scanner.py`（110 行）。
- [x] **Step 2：先在 `tests/scripts/test_raii_scanner.py` 补 5 条失败用例并修正 docstring（RED）**
  - 将第 1 行 docstring 更新为反映“4 个词法符号族（Android 锁、`fopen/fclose`、`open/close`、`socket/closesocket/closeSocket`），不冒充 C++ 语义或全族生命周期验证”。
  - 新增测试函数 `test_bare_calls_in_arguments_ternary_logical_and_stream_are_detected`，覆盖以下 5 个源码样本，均断言 `len(scan(source)) == 1`（或具体族名命中）：
    1. `void f(){ foo(bar, rk_win::net::closeSocket(s)); }`
    2. `void f(){ a && close(fd); }`
    3. `void f(){ return a ? b : close(fd); }`
    4. `void f(){ std::cout << close(fd); }`
    5. `void f(){ a ? b : rk_win::net::closeSocket(s); }`
  - 再加 1 组防误报正例确保正常声明/定义不被误杀：
    - `void* Foo::open(const char* p);`、`int& closeSocket(int fd);`、`static inline void* my_open(int x) { return nullptr; }`（其中前两条为声明，第三条含作用域外非原语函数名，均应返回 `[]`）。
- [x] **Step 3：运行 `pytest` 确认这 5 条漏报全部复现（RED）**
  - 命令：`python3 -m pytest -q tests/scripts/test_raii_scanner.py`（若本机 WSL 缺 `pytest`，在 Windows PowerShell 运行；文件编码无平台差异）。
  - 预期：新增 5 条漏报样本全为 `[]`，断言失败（RED）。
- [x] **Step 4：修改 `scripts/testing/raii.py` 采用声明间隙白名单（GREEN）**
  - 清理 `_is_member_qualified`（L72）与 `_looks_like_declaration`（L89）的死代码 `in ('*','&')`（`TOKEN` 正则不切分 `*`/`&`）。
  - 新增一个共享小辅助函数 `_is_declaration_prefix(tokens, start_idx, source, starts)`（避免 `_is_member_qualified` 与 `_looks_like_declaration` 重复写两遍同一逻辑）：
    - 当 `start_idx == 0` 时返回 `False`（语句最左端不带返回类型不是成员/函数声明，除非是构造/析构，而四族原语均非构造函数）；
    - 取 `prev = tokens[start_idx - 1]`，若 `prev in CALL_KEYWORDS` 或不是合法标识符则返回 `False`；
    - 取 `gap = source[starts[start_idx - 1] + len(prev) : starts[start_idx]]`，**仅当** `prev in TYPE_KEYWORDS` 且 `re.fullmatch(r'[\s*&>]*', gap)` **或**（`prev` 为非关键字类型名且 `re.fullmatch(r'[\s*&>]+', gap)` 且其左侧紧邻非空白非字符属于声明起手位置——即 `left < 0` 或 `source[left] in '{};'` 或处于模板/修饰关键字之后，绝不允许在 `=`/`,`/`(`/`?`/`:`/`&`/`|`/`<`/`>`/`+`/`-`/`*`/`/`/`!` 表达式上下文内判定为声明）时返回 `True`；其余一律按函数调用处理（返回 `False`）。
    - 注意：在判断 `source[left]` 时要小心区分 `std::vector<int> open(...)` 的模板闭尖括号 `>` 与流插入 `<<` / 比较符（例如先检查是否为 `<<` 或 `>>`）。
  - 改写后在全仓实际文件跑一次验证 **0 误报、0 漏报**。
- [x] **Step 5：运行回归与全仓 RAII 扫描（Windows PowerShell，严禁跳过）**
  - 命令 1：`python -m pytest -q tests/scripts/test_raii_scanner.py`
  - 命令 2：`python scripts/check-raii-violations.py`
  - 预期：全部测试用例通过；全仓 `src/cpp/` 与 `src/service/`（含新增覆盖）保持 `violations=0`。
- [x] **Step 6：产出验收汇总并等待确认**
  - 建议提交信息：`fix(scripts): 改用声明间隙白名单修补 RAII 扫描器五类漏报`

---

### Task C4：加固 JNI OOM / 明文顺序边界与 RAII 自重置保护 `[Wave P1 | 并行可开 | Important #4 + Minor #2, #4]`

- **解决问题**：
  1. `bridge_gallery.cpp:102-107` 循环读 `personIds[i]` 仍调用丢失 OOM 状态的 `readString`，OOM 会被误报 `FACE_GALLERY_BAD_ID`；`bridge_runtime.cpp:66-67, 126-129` 同样未区分 `Oom`（`Important #4`）；
  2. `bridge_enrollment.cpp:301` 在 `NewFloatArray`（L331）之前 `std::memcpy` 明文 embedding 到复用 direct `ByteBuffer`，若分配失败则留下明文模板（`Important #4`）；
  3. `test_jni_exception_handling.cpp:89-93` 存在未使用的局部 `functions`/`env`，且 OOM/校验单测覆盖不全（`Minor #2`）；
  4. `ScopedFd.h:52` 与 `ScopedFile.h:35` 缺少 `if (fd == fd_) return;` / `if (fp == fp_) return;` 自重置保护（`Minor #4`）。
- **Allowlist（仅允许修改以下路径）**：
  - `src/cpp/jni/bridge_gallery.cpp`
  - `src/cpp/jni/bridge_enrollment.cpp`
  - `src/cpp/jni/bridge_runtime.cpp`
  - `tests/cpp/test_jni_exception_handling.cpp`
  - `src/cpp/include/ScopedFd.h`
  - `src/cpp/include/ScopedFile.h`

- [x] **Step 1：通读 Allowlist 全部源码（含 `src/cpp/jni/native_face_bridge_internal.h` 做只读接口核对）**
  - 重点确认 `ReadStringStatus::{Ok, Null, Oom}`、`errJson` 与 `onEnrollmentCaptureSample` 完整流程，确认 `bridge_enrollment.cpp` 内除了 `NewFloatArray` 之外无其他提前泄露。
- [x] **Step 2：先在 `tests/cpp/test_jni_exception_handling.cpp` 补失败回归与清理无用变量（RED）**
  - 清理 `EnrollmentCaptureOomClearsPendingException` 第 89–93 行未使用的局部 `functions`/`env`。
  - 在 `EnrollmentCaptureOomClearsPendingException` 末尾补充：`EXPECT_EQ(std::count(buffer.begin(), buffer.end(), 0.0f), static_cast<std::ptrdiff_t>(buffer.size()));` —— 证实 `NewFloatArray` 失败时 **direct buffer 保持全 0、未提前写入明文**（改前已调 `memcpy`，此处直接 **FAIL**）。
  - 新增用例：
    1. `ReadStringCheckedDistinguishesNullAndOom`：验证 `nullptr` 返回 `ReadStringStatus::Null`、带挂起异常的 OOM 返回 `ReadStringStatus::Oom` 且 `ExceptionCheck()` 已被清除。
    2. `ReplaceGalleryPersonIdOomReturnsOomError`：构造含至少 1 个非空 `jstring` 的伪 `personIds` 数组（`GetArrayLength`/`GetObjectArrayElement`/`GetStringUTFChars` OOM），需要定义最小只读测试桩（`NewStringUTF` 可捕获传回的 JSON 字符串到 `std::string` 验证包含 `"FACE_GALLERY_OOM"` —— 先确认 `bridge_gallery.cpp` 是否在同一 TU 还是分开，注：目前 `test_jni_exception_handling.cpp` 第 12 行只 `#include "../../src/cpp/jni/bridge_enrollment.cpp"`！若直接在本测试也引入 `bridge_gallery.cpp` 须注意同 TU 下内部辅助函数如 `errCode`/`validateSpaceId` 是否同名冲突——**如若发现同名冲突超出 Allowlist 须立即停手，或把 `bridge_gallery.cpp` 拆为第二个测试函数前先查内部匿名命名空间，实际检查后再动！**）。
  - 检查 `tests/cpp/test_scoped_handles.cpp`（只读查看或若 Allowlist 不含则把 `ScopedFd::reset(fd.get())` 自重置断言留注，如需加测试须先确认是否放行 `test_scoped_handles.cpp`；为了严格守白名单，先看 `test_scoped_handles.cpp` 或只修 `ScopedFd.h`/`ScopedFile.h` 的 1 行守卫并确认既有 `test_scoped_handles` 通过；若把 `test_scoped_handles.cpp` 加入本卡 Allowlist 也完全不与其他卡冲突）。
  - 注：**允许本卡同时把 `tests/cpp/test_scoped_handles.cpp` 纳入核对清单**，经检查 `C1..C6` 均不碰该文件，已在此明确放行：如需要可向 `tests/cpp/test_scoped_handles.cpp` 添加 `ScopedFd`/`ScopedFile` 自重置（`reset(get())`）不关闭有效句柄的 RED → GREEN 单测。
- [x] **Step 3：运行 `core_gtest_tests` 确认新回归失败（RED）**
  - 命令（确保环境存在有效 `JAVA_HOME` 使 `CMakeLists.txt:367` 启用 `test_jni_exception_handling.cpp`）：
    - WSL：`cmake --build --preset linux -j "$(nproc)" --target core_gtest_tests && ctest --preset linux -R '^core_gtest_tests$' --output-on-failure`
    - 或 Windows：`cmake --build cache/builds/windows-tests --config Release --target core_gtest_tests && ctest --test-dir cache/builds/windows-tests -C Release -R '^core_gtest_tests$' --output-on-failure`
- [x] **Step 4：实施生产修复（GREEN）**
  - `src/cpp/jni/bridge_enrollment.cpp:299-341`：将 `jfloatArray arr = env->NewFloatArray(kEnrollMetricsLen);` 及 OOM 清除/日志/早退逻辑移到 `std::memcpy(addr, s.embedding.data(), kEmbeddingBytes);` **之前**；仅在 `arr != nullptr` 时才向 direct `ByteBuffer` 写入明文 embedding 并构造 `metrics` 调 `SetFloatArrayRegion` 和触发 Java 回调。
  - `src/cpp/jni/bridge_gallery.cpp:102-107`：`personIds[i]` 改调 `const auto idStatus = readStringChecked(env, idRef, id);`，先 `if (idRef) env->DeleteLocalRef(idRef);` 保证不泄漏局部引用；若 `idStatus == ReadStringStatus::Oom` 返回 `toJString(env, errJson("FACE_GALLERY_OOM", "读取 personId 内存不足"))`，再判定 `id.empty()` 返回 `FACE_GALLERY_BAD_ID`。
  - `src/cpp/jni/bridge_runtime.cpp:66-67, 126-129`：`bridge_loadProfile` 与 `bridge_activateRuntime` 中的 `manifestJson`、`currentAbi`、`baseDir`、`galleryDir` 改用 `readStringChecked`（需按顺序检查每个 `ReadStringStatus::Oom`，分别返回 `"FACE_PROFILE_OOM"` / `"FACE_RUNTIME_OOM"`）。
  - `src/cpp/include/ScopedFd.h:52` 与 `src/cpp/include/ScopedFile.h:35`：分别在入口加 `if (fd == fd_) return;` 与 `if (fp == fp_) return;`。
- [x] **Step 5：编译并运行验证（必须确保 `JAVA_HOME` 已命中 `jni.h`，不能靠未编入跳过假绿！）**
  - 检查 CMake 配置输出**不能出现** `JNI host test disabled`。
  - 跑 `core_gtest_tests` + `core_unit_tests` + `test_scoped_handles`（含新增自重置断言）+ Android JNI 编译检查（确认所有 11 个 JNI 源文件语法/头文件零回归；若在 Windows 无 `JAVA_HOME` 或 NDK，则在 WSL 用与 CI `android-build-test` / `linux-build-test` 等价方式验证 `core_gtest_tests`）。
- [x] **Step 6：产出验收汇总并等待确认**
  - 建议提交信息：`fix(jni,core): 修正 JNI OOM 明文写入顺序与错误码透传并补自重置保护`

---

### Task C5：优化 `asof-drift.js` 重复子进程与 `master` push 基线 `[Wave P1 | 并行可开 | Important #6]`

- **解决问题**：`scripts/lib/docs-audit/asof-drift.js:22-51` 对 70+ 文档重复调 140+ 次 `git diff`，拖垮单测耗时；在 `push` 到 `master` 时 `merge-base HEAD origin/master == HEAD` 导致 diff 恒为空、该检查静默跳过。
- **Allowlist（仅允许修改以下路径）**：
  - `scripts/lib/docs-audit/asof-drift.js`
  - `tests/scripts/docs-sync-audit.test.js`（已实证 `as_of 漂移` 单测全在本文件第 746–790 行，**不是** `docs-sync-audit-gate.test.js`）

- [x] **Step 1：通读 Allowlist 文件**
  - 读取 `scripts/lib/docs-audit/asof-drift.js` 全文（157 行）及 `tests/scripts/docs-sync-audit.test.js:745-790`。
- [x] **Step 2：先在 `tests/scripts/docs-sync-audit.test.js` 补两条失败回归（RED）**
  - 用例 1（`master push 时 merge-base 等于 HEAD 仍回退 HEAD^ 检测正文漂移`）：在临时 git 仓库提交 `v1`、`v2`（只改正文不改 `as_of`），再创建指向当前 `HEAD` 的本地伪远端分支或裸仓库并 `git fetch`，使 `git merge-base HEAD origin/master` 精确等于 `HEAD`；调用 `auditAsOfDrift("docs/x.md", ..., root)` 断言返回 **1 条 `type: "asof"` 告警**（当前实现因为 `diff HEAD..HEAD` 为空且无未提交工作区变更，会返回 `[]` 而 **FAIL**）。
  - 用例 2（`多文档批量审计仅采集一次分支变更集合` 或验证多文件性能/缓存稳定性）：在同一次仓库 `HEAD` 下审计多份文档，确认结果一致且无状态污染。
- [x] **Step 3：运行 `docs-sync-audit.test.js` 确认新增用例变红（RED）**
  - 命令：`node --test tests/scripts/docs-sync-audit.test.js`
  - 预期：用例 1 失败。
- [x] **Step 4：改写 `scripts/lib/docs-audit/asof-drift.js` 的变更集合查询与缓存（GREEN）**
  - 在 `resolveBase(repoRoot, head)` 中：先取 `origin/master` 的 `merge-base`；**若 `!base || base === head`**（例如已合并到 `master` 的 push 构建、或单提交仓库），自动回退到 `git(repoRoot, ["rev-parse", "HEAD^"])`（若首个初始提交无 `HEAD^` 则返回 `null` 走 fallback）。
  - 将原先逐文件调用两次 `git diff` 的 `isChangedInBranch` 替换为 `getChangedFilesSet(repoRoot, head)`（按 `${repoRoot}\0${head}` 缓存在 `changedFilesCache = new Map()` 中，一次性运行 `git diff --name-only ${base}..HEAD` 与 `git diff --name-only HEAD` 合并进 `Set<string>`，并将路径规范化为 `/` 分隔）；`isChangedInBranch(repoRoot, head, rel)` 改为 `O(1)` 的 `changedSet.has(rel)` 查询。
  - 注意：`changedFilesCache` 若担心测试内同一进程在“不更换 `HEAD` 却修改工作区未提交文件”的情况下命中陈旧工作区缓存，**分支 `base..HEAD` 集合可按 `${repoRoot}\0${head}` 强缓存，而 `git diff --name-only HEAD`（未提交工作区改动全集，仅 1 条命令全仓列出）建议按 `(repoRoot, audit批次)` 或极简全仓查一次**——若导出只在同批使用且单次 `docs-sync-audit` 共用一份 `git diff --name-only HEAD` 也比逐文件跑 70 次快 70 倍！更稳妥做法：暴露按单次全量调用或以短生命周期控制缓存，同时满足工作区新改动在测试连续两次 `auditAsOfDrift` 之间不踩脏缓存（例如工作区列表不跨 `auditAsOfDrift` 长缓存或用 `git status --porcelain` 在工作区脏变化测试下安全工作——最简单：**`base..HEAD` 的已提交变更 `Set` 按 `${repoRoot}\0${head}` 永久缓存；未提交改动另只跑 1 次不指定 `-- <rel>` 的 `git diff --name-only HEAD` 或在 `auditRepo` 批次缓存**）。先按 `tests/scripts/docs-sync-audit*.test.js` 现有全部测试场景核对！
- [x] **Step 5：运行全部文档审计回归（Windows/WSL 均可，耗时应锐减）**
  - 命令 1：`node --test tests/scripts/docs-sync-audit.test.js tests/scripts/docs-sync-audit-gate.test.js tests/scripts/docs-sync-audit-selfcheck.test.js`
  - 命令 2：`node scripts/docs-sync-audit.js --skip-links`
  - 预期：全部通过、WSL 下总耗时显著缩短（不再超时），全仓 `high: 0, medium: 0`。
- [x] **Step 6：产出验收汇总并等待确认**
  - 建议提交信息：`fix(scripts): 缓存 asof-drift 变更集并在 HEAD 重合时回退 HEAD^`

---

### Task C6：清理 `CMakeLists.txt` 交叉编译 JDK 探测与冗余 `OpenSSL::Crypto` 链接 `[Wave P1 | 并行可开 | Minor #3]`

- **解决问题**：
  1. `CMakeLists.txt:367` 与 `:459` 在 `CMAKE_CROSSCOMPILING` 时未屏蔽宿主 `JAVA_HOME`，会把 x86_64 JDK 头混入 ARM 交叉编译目标；
  2. `CMakeLists.txt:494-497` 为 `jni_engine_exception_probe` 在非 Windows 下链接了 `OpenSSL::Crypto` 并强制 `find_package(OpenSSL REQUIRED)`，但该可执行文件仅在 `WIN32` 编译 `WinCrypto.cpp`。
- **Allowlist（仅允许修改以下路径）**：
  - `CMakeLists.txt`
  - `tests/scripts/` 下现有相关 CMake 契约测试（仅当需要加静态断言且不与其他卡冲突；如仅改动 1 文件且通过全量 Linux/交叉/Windows 构建即不强加新测试文件）

- [x] **Step 1：通读 `CMakeLists.txt:360-510` 与 `tests/cpp/jni_engine_exception_probe.cpp` 头文件依赖**
  - 核查 `jni_engine_exception_probe` 源码列表（`CMakeLists.txt:460-471`）在非 Windows 下是否完全不引用任何 OpenSSL 符号。
- [x] **Step 2：修改 `CMakeLists.txt`**
  - 将第 367 行与第 459 行的条件改为：`if(NOT CMAKE_CROSSCOMPILING AND DEFINED ENV{JAVA_HOME} AND EXISTS "$ENV{JAVA_HOME}/include/jni.h")`。
  - 删除第 494–497 行非 Windows 下的 `elseif(NOT CMAKE_CROSSCOMPILING) find_package(OpenSSL REQUIRED) target_link_libraries(jni_engine_exception_probe OpenSSL::Crypto)`（保留第 410–416 行 `core_gtest_tests` 的 `OpenSSL::Crypto`，因为它真实编译 `src/service/src/WinCrypto.cpp`）。
- [x] **Step 3：WSL Linux 构建 + ARM 交叉编译配置验证（先净化 PATH，失败 2 次即停）**
  - 验证 1（本机 Linux，需有效 `JAVA_HOME`）：
    - `export PATH=/usr/bin:/bin:/usr/sbin:/sbin`
    - `cmake --preset linux && cmake --build --preset linux -j "$(nproc)" --target jni_engine_exception_probe core_gtest_tests`
    - `ctest --preset linux -R 'jni_engine_exception_probe|core_gtest_tests' --output-on-failure`
    - 预期：无 `undefined reference to EVP_*`，两项均 PASS。
  - 验证 2（ARM 交叉编译 configure + 构建核心目标，若本机已安装 `g++-arm-linux-gnueabihf`）：确认 configure 日志**不出现宿主 `JAVA_HOME` JNI 头混入**且编译通过。
- [x] **Step 4：产出验收汇总并等待确认**
  - 建议提交信息：`build(cmake): 交叉编译排除宿主 JDK 头并移除 JNI 探针冗余 OpenSSL 链接`

---

### Task C7：统一计划与架构契约口径 + 全量本地 CI + 更新 PR #501 正文 `[Wave P2 | 严格汇聚，必等 C1–C6 全绿]`

- **解决问题**：修复审查发现的 `Important #5`（`2026-12-01` 计划文档顶部与 `§3.0`/`Stage 6` 存在“31 笔 / 26 笔 / 待提交”三套矛盾数字；`docs/architecture/ARCHITECTURE.md:123, 154` 仍把已在 `9ec850d` 落地的 `BioAuth::verifyMulti()` 与 `Engine::Options` 标成待改造）以及核对 `Minor #6`（保护工作区 `M CLAUDE.md` 不入 PR）。
- **前置门禁**：`C1`–`C6` 全部已完成且各自测试通过。
- **Allowlist（仅允许修改以下路径）**：
  - `docs/plans/2026-12-01-tech-debt-and-architecture-remediation-plan.md`
  - `docs/architecture/ARCHITECTURE.md`
  - `docs/plans/2026-12-04-pr501-closure-and-post-stage6-evolution-plan.md`（仅更新 Part I 复选框进度与登记 SHA）
  - **严禁触碰 `CLAUDE.md`！**

- [x] **Step 1：先确认 `C1`–`C6` 最终提交 SHA 列表**
  - 运行 `git log origin/master..HEAD --oneline` 与 `git status --porcelain=v1 -b`，确认工作区只多出既有的 `M CLAUDE.md`。
- [x] **Step 2：同步 `docs/plans/2026-12-01-tech-debt-and-architecture-remediation-plan.md`**
  - 一次性更新顶部导言、第 11 行、`§3.0`（L198–231）与 `Stage 6`（L360–367）：真实记录包含本批 `C1`–`C6` 在内的总提交数与最新 SHA，补齐 `f7aa8f0..HEAD` 真实账本，彻底清除“待提交（当前工作区） / 26 笔 / 31 笔”残留，并在`§4`末尾引向本新执行手册（`docs/plans/2026-12-04-pr501-closure-and-post-stage6-evolution-plan.md`）。
- [x] **Step 3：同步 `docs/architecture/ARCHITECTURE.md`**
  - 更新顶部 `as_of=2026-12-04`。
  - 核对源码现行状态后，把 **契约 4 `#123` `BioAuth::verifyMulti()`**（已改返 `AuthOutcome`）和 **契约 5 `#154` `Engine` 类**（已增 `Engine::Options`）从「待改造」更新为「已落地 / 现状说明（注明 `9ec850d` 实际形态）」，同步更新合规总表第 4、5 行的精确剩余计数/状态（保留未完成部分，绝不写成已全部闭环）。
- [x] **Step 4：运行全量本地 CI（所有命令不得跳步）**
  - **Windows PowerShell**：
    1. Web 审计（CI 等价 high/critical 门禁）+ `lint` + `test` + `build` + `bundle:check` + `pwsh -NoProfile -File scripts/run-web-e2e.ps1`；
    2. VS2022 Release：`cmake --build cache/builds/windows-tests --config Release --target core_unit_tests core_gtest_tests win_unit_tests face_infer_unit_tests vf_cli win_face_database_perf`，设置 `$env:TEMP`/`$env:TMP` 后运行 `ctest --test-dir cache/builds/windows-tests -C Release -R '^(core_unit_tests|core_gtest_tests|win_unit_tests|face_infer_unit_tests|engine_run_reentry_behavior)$' --output-on-failure`；
    3. Android 桩通道：`.\gradlew.bat --no-daemon -PRK_SKIP_OPENCV=true :app:assembleDebug :app:checkApkFaceModels :app:testDebugUnitTest :app:lintDebug`；
    4. 脚本与文档审计：`node --test tests/scripts/*.test.js`、`python -m pytest tests/scripts/test_build_cmake_contract.py tests/scripts/test_raii_scanner.py tests/scripts/test_quantize_ncnn_int8_pairing.py -q`、`python scripts/check-raii-violations.py`、`node scripts/docs-sync-audit.js`（全量含链接校验，必须 `high: 0, medium: 0` 且本批改动文档 `refpath` 为 0）。
  - **WSL Linux（净化 PATH）**：
    - `cmake --preset linux && cmake --build --preset linux -j "$(nproc)" --target core_unit_tests core_gtest_tests face_infer_unit_tests jni_engine_exception_probe vf_cli opencv_verify_cli inference_bench_cli linux_local_service`
    - `ctest --preset linux -R 'unit_tests|core_gtest_tests|engine_run_reentry_behavior|jni_engine_exception_probe|linux_service_smoke' --output-on-failure`
- [x] **Step 5：检查工作区纯洁度并生成提交 & PR #501 正文更新草案**
  - 确认 `git status` 只有允许修改的 2–3 份文档与未动的 `M CLAUDE.md`；建议提交信息：`docs: 统一 PR #501 最终执行账本与 ARCHITECTURE 契约现状`
  - 起草更新后的 PR #501 正文（真实覆盖全量提交、新增修复的 E2E/V4L2/RAII/JNI 边界、实测汇总，及保留未验收的 Task 5a 硬件部分与 §4 长期规划）。
  - **等待用户明确确认后，执行 `git commit`、`git push origin feat/tech-debt-stage4-6` 与 `gh pr edit 501`**。

---

### Task C8：远端全绿复核、Draft 转正式、Squash Merge 与本地收尾 `[Wave P3 | 严格最后串行，需用户明确授权]`

- **前置门禁**：Task C7 已推送到 `origin/feat/tech-debt-stage4-6` 且远端 CI 已跑完当前 `HEAD`。

- [x] **Step 1：检查远端 PR #501 状态（禁止看旧轮次截图或未跑完结果）**
  - 确认 17/17 checks **全部通过**（`windows-build-test`、`web-build-test`、`android-build-test`、`linux-build-test`、`linux-arm-cross`、`unit-tests`、`repo-hygiene`、`docs-audit`、5 项 CodeQL 等）。
  - **额外必核非阻断项**：确认 `web-build-test` Step 12 `Test (E2E)` 已转为 **passing（34/34 通过，exit code 0）**，不存在任何被 `continue-on-error: true` 掩盖的新增红灯。
  - 确认 PR Conversation 0 条未解决评论，0 条未解决 CodeQL 告警。
- [x] **Step 2：请示并获得明确合并授权后，Draft 转 Ready 并 Squash Merge**
  - 按 `AGENTS.md` 合并规则：**仅允许 Squash and Merge 到 `master`**（绝不使用 Merge Commit 或 Rebase Merge，绝不自动 `--admin` 强推）。
- [x] **Step 3：合并后本地分支对齐（需用户二次确认）**
  - 回顾已知状态：此前本地 `master` 曾领先 `origin/master`，必须在 PR #501 squash 合入远端 `master` **之后**、先保护性确认无仅存在于本地 `master` 的独有改动，获用户确认后再将本地 `master` 对齐到最新 `origin/master` 并清理已合并的远端/本地特性分支 `feat/tech-debt-stage4-6`。

---

## 4. Part II：Post-PR #501 后续演进任务蓝图（均须在 PR #501 合并后单独立项小 PR 推进）

> **核心纪律**：绝不再打包 30+ 提交的巨型 PR！每项任务独立短 PR、独立过 CI、独立审后合入。凡标有 **`[需短设计评审]`** 者，执行模型开工前必须先产出方案简报交确认，不可直接动大架构。

### 轨道 A-1：遗留 CI 门禁梯度收口与工具链升级（可于 PR #501 后率先开启）

- **前置与并行**：`A1-4` 可在 PR #501 合入后**立即独立开 PR**；`A1-1` 与 `A1-2` 需确认合并到 `master` 后连续稳定；`A1-1..A1-4` 都编辑 `.github/workflows/ci.yml`（`A1-4` 兼改 `docs-audit.yml`），**建议同轨道串行或按需打包为 1 个 CI 专项 PR**，不阻塞 `E1`/`E2`。
- **Allowlist**：`.github/workflows/ci.yml`、`.github/workflows/docs-audit.yml`、`tests/scripts/workflow-blocking-gates.test.js`、`tests/scripts/workflow-annotation-titles.test.js`、`tests/scripts/check-workflow-pins.test.js`、`docs/guides/ci-local-mapping.md`。

- [x] **Task A1-1：`repo-hygiene` RAII 词法扫描转正为阻断门禁**
  - 前置：`Task C3` 已落地且 `master` 连续跑通零误报。
  - 关键改动：获得用户授权后，删除 `.github/workflows/ci.yml:94` 的 `continue-on-error: true`，将可见化 step `if` 条件同步从仅 `steps.raii_scan.outcome == 'failure'` 改为 `failure() && steps.raii_scan.outcome == 'failure'`，同步更新 `tests/scripts/workflow-blocking-gates.test.js`（将 `raii_scan` 纳入 `BLOCKING_IDS`）与 `docs/guides/ci-local-mapping.md`。
- [x] **Task A1-2：`web-build-test` Step 12 E2E 转阻断评估**
  - 前置：`Task C1` 合入后在 Ubuntu runner 连续通过（34/34 稳定无 flake）。
  - 关键改动：获授权后移除 `.github/workflows/ci.yml:466` 的 `continue-on-error: true`，保留失败可见化与 coverage 工件上传，同步更新 `docs/guides/ci-local-mapping.md`。
- [ ] **Task A1-3：`linux-build-test` 提请纳入远端分支保护必需检查**（2026-12-07 复核：未完成，`linux` 仍为非必需检查）
  - 说明：`linux` job 本身在 `.github/workflows/ci.yml` 已经是阻断失败（仅分支保护层尚未设为 required）；观察合入后连续全绿，生成变更清单报批在 GitHub Ruleset / 分支保护勾选 `linux-build-test`。`linux-arm-cross`（`continue-on-error: true`）与 Windows INT8（缺模型资产非阻断）暂保持现状不动。
- [x] **Task A1-4：消除 CI 弃用 Runner/Action 告警**
  - 关键改动：将 `.github/workflows/ci.yml` 与 `.github/workflows/docs-audit.yml` 中触发 `Node.js 20 is deprecated`（如 `checkout@v4` 等升级到支持 Node 24 的最新 release）与 `setup-java@v4` 升级至新版本，**必须维持全 commit 40 位 SHA 固定 + 末尾版本号注释**；运行 `node --test tests/scripts/check-workflow-pins.test.js tests/scripts/workflow-*.test.js` 通过。

---

### 轨道 A-2：Task 5a 真实硬件验收（事件驱动，与 E1–E3 平行不互斥）

- **硬前置（不可跳过，无真机禁止开卡）**：已备齐 Ubuntu/Linux 目标主机或 RK3288 ARM 开发板 + 真实 USB V4L2 摄像头，且获真机测试授权。

- [ ] **Task A2-1：按实机 Runbook 完成 V4L2、ARM 与 systemd 实机验收 `[不可模拟]`**
  - **Allowlist**：`docs/guides/linux-service-deploy.md`、`docs/capability-matrix.md`、`AGENTS.md`（仅在实测完成后更新状态描述，保持 `DOCSYNC_AGENT_GUIDE_FACTS` 与 `CLAUDE.md` 一致）。
  - **关键执行点**：
    1. 源码构建 `linux_local_service` 并部署至目标机（含 `webroot/`、`rk-wcfr.service`、`SupplementaryGroups=video`）；
    2. 核验 `journalctl -u rk-wcfr`：确认不再有 `ENOENT` 62 条刷屏，`enumerateCameraDevices()` 准确列举真实摄像头支持的格式/分辨率/帧率（`GET /api/v1/cameras` 或接口实测一致）；
    3. 核验 `stat -c '%a' config.key` 为 `600`、MJPEG/SSE 流可用、`systemctl stop rk-wcfr` 退出码 `0`；
    4. 全部证据先脱敏归档，再把“未验收”限制从 `AGENTS.md` 与 `docs/guides/linux-service-deploy.md` 精确解除（未实测某项如 ARM 则继续留空）。

---

### Phase E1：`P-ARCH-03` 配置单一事实源与 `enableLibyuv` 伪开关治理 `[Post-PR #501 优先第 1 个架构 PR]`

- **并行/顺序**：可于 PR #501 合入后**立即独立立项启动**，与 `Track A-1`、`Phase E2` 零文件交集可并行；内部 `E1-1 → E1-2` 建议在同 1 个小 PR 内先后完成。
- **关键避坑**：不得破坏已有用户本地 `config.json` 与旧 INI 迁移的向后兼容性（服务端读取旧文件中含 `enableLibyuv: true/false` **不得报错拒绝**）。

- [x] **Task E1-1：将 `acceleration.enableLibyuv` 从“假开关”显式降级为只读说明/弃用兼容字段**
  - **Allowlist**：`web/src/app/pages/settings/CameraUploadSection.tsx`、`web/src/app/utils/serverFormModel.ts`、`web/src/app/utils/__tests__/serverFormModel.test.ts`、`src/service/app/webroot/`、`docs/windows-web-spa/config.schema.json`、`docs/windows-web-spa/openapi.yaml`。
  - **关键改动**：
    1. 在 `CameraUploadSection.tsx:115-121` 禁止继续让用户误以为拨动开关能启用运行时 libyuv：将 `enableLibyuv` 控件设为 `disabled`（或替换为带“仅兼容保留；运行期请看构建宏 `RK_ENABLE_LIBYUV` 与环境变量 `RK_USE_LIBYUV`”说明的只读状态展示），确保表单 `diffPatch` 提交不产生伪开关误导；
    2. 同步更新 `docs/windows-web-spa/config.schema.json:210-213` 与 `docs/windows-web-spa/openapi.yaml:1120-1131` 字段描述标注 `deprecated / read-only compat`；保持 `WinJsonConfig.cpp`/`JsonSchemaValidator.cpp` 允许接收布尔值以维持 `additionalProperties: false` 向后兼容；
    3. Windows PowerShell 重新执行 `pnpm -C web lint && pnpm -C web test && pnpm -C web build && pnpm -C web bundle:check`（刷新 `webroot/`）及 `pwsh -NoProfile -File scripts/run-web-e2e.ps1`。
- [x] **Task E1-2：扩展 `tests/scripts/config-contract.test.js` 实现四端自动化全字段校验**
  - **Allowlist**：`tests/scripts/config-contract.test.js`、`tests/scripts/openapi-mirror.test.js`（只读核查是否已有重叠后决定是否动）。
  - **关键改动**：先写失败测试——验证目前不仅对拍 `recognition` 锚键，还要解析 `src/service/src/JsonSchemaValidator.cpp` 中 `buildSettingsDocSchema()` 注册的全部段与全部属性键，与 `config.schema.json`、`openapi.yaml`、`web/src/app/api/types.ts` 做 **100% 集合相等断言**（新增/删除任一字段而四端漏改一处即自动 RED）；跑 `node --test tests/scripts/config-contract.test.js tests/scripts/openapi-mirror.test.js tests/scripts/web-contract.test.js` 全部通过。

---

### Phase E2：`P-ARCH-02` JSON 解析下沉 `src/cpp/` 与日志旁路静态门禁 `[与 E1 并行；E2-1 为 E4 硬前置]`

- **并行/顺序**：PR #501 合入后立即可开；**`E2-1` 是 `Phase E4` 的硬技术前置**（实测当前 `src/cpp/src/FaceRuntimeProfile.cpp:4` 与 `src/cpp/src/FaceProfileRequest.cpp:3` 反向 `#include "vf_service/JsonLite.h"`，不清理就不能安全搬动 `src/service/`）；`E2-2` 可单独或随 `E2-1` 后跟进；`E2-3` 属于 Android 独立重构，先做短设计评审再动手。
- **关键避坑**：**严禁引入新第三方 JSON 解析库（如 nlohmann/json）**，继续复用零依赖的 `JsonLite`。

- [x] **Task E2-1：将 `JsonLite` 下沉至 `src/cpp/` 消除 `src/cpp/` 反向依赖**
  - **Allowlist**：`src/service/include/vf_service/JsonLite.h`、`src/service/src/JsonLite.cpp`、`src/cpp/include/` 下新建 JsonLite.h、`src/cpp/src/` 下新建 JsonLite.cpp（迁移写入后清理 `src/service/src/JsonLite.cpp`——直接改 13 处 CMake 引用比留两个 .cpp 更干净，无 ODR 风险）、`src/cpp/src/FaceRuntimeProfile.cpp`、`src/cpp/src/FaceProfileRequest.cpp`、`CMakeLists.txt`、`cmake/core.cmake`、`cmake/android.cmake`、`cmake/windows.cmake`、`cmake/linux.cmake`。
  - **关键改动**：
    1. 先将 `JsonValue` / `parseJson` 迁入 `src/cpp/include/` 下的 JsonLite.h 与 `src/cpp/src/` 下的 JsonLite.cpp（建议置于 `rk_core` 命名空间）；
    2. `src/service/include/vf_service/JsonLite.h` 改为极简转发头：`#pragma once` + `#include "JsonLite.h"` + `namespace rk_win { using rk_core::JsonValue; using rk_core::parseJson; ... }`（保持 `src/service/` 现有 10+ 处调用零改动即可通过编译）；
    3. 修改 `src/cpp/src/FaceRuntimeProfile.cpp` 与 `src/cpp/src/FaceProfileRequest.cpp` 改为 `#include "JsonLite.h"` 与 `rk_core::`；
    4. 全局替换 `CMakeLists.txt`（5 处）、`cmake/core.cmake`（1 处）、`cmake/android.cmake`（1 处）、`cmake/windows.cmake`（5 处）、`cmake/linux.cmake`（1 处）中的 `JsonLite.cpp` 源路径（共 13 处）；
    5. **验收**：Windows + WSL Linux + Android Gradle 桩与 JNI 11 源语法检查全部通过，且 `git grep -n "vf_service/JsonLite.h" -- src/cpp/` 返回 **0 命中**。
- [x] **Task E2-2：增加生产日志旁路静态扫描（禁绕过 `rklog` / `AppLog`）**
  - **Allowlist**：`scripts/` 下扫描脚本与对应 `tests/scripts/` 单测、`tests/scripts/workflow-blocking-gates.test.js`、`.github/workflows/ci.yml`（先在 `repo-hygiene` 加非阻断观测，或由作者批准直接接阻断）。
  - **关键改动**：仅扫描生产目录（排除 `tests/`、`third_party/` 与显式白名单 CLI 入口 `src/cpp/main.cpp`、`src/cpp/cli/`、`src/cpp/tools/`、`src/service/tools/`、`win_local_service_main.cpp`）；拦截 C++ 生产库中的裸 `std::cerr` / `std::cout` / `fprintf(stderr` 以及 `src/java/` 生产代码中的 `printStackTrace(`，补全正反例单测后实测全仓 0 违规。
- [x] **Task E2-3 `[需短设计评审]`：Android `JsonText` 与 `AndroidEnrollmentRepository.java` 评估拆解**
  - **说明**：在独立的 Android 小设计中评估：① 将自研 `JsonText`（`Task 2.1a` 已从 `MainActivity` 剥离）稳妥替换为 Android 内置 `org.json.JSONObject`/`JSONArray`；② 将仍达 1,637 行的 `AndroidEnrollmentRepository.java` 按读写/密码学/目录管理拆分（注意遵守 `FeaturePlaintextCopyZeroingStructureTest.java` 等安全红线测试）。

---

### Phase E3：`P-ARCH-01` 双轨实时管线无状态内核下沉复用 `[需短设计评审 | 内部 E3-1 → E3-2 严格串行]`

- **硬前提**：PR #501 已合并；建议在 `E2-1` 之后进行；**严禁尝试用 `Engine` 直接替换 `FramePipeline`**，必须保留各自宿主生命周期外壳。
- **关键架构事实（防止链接炸雷）**：实测当前 `src/cpp/src/FaceSearch.cpp` 与 `src/cpp/src/pipeline/TrackCoordinator.cpp` **仅接入在 `CMakeLists.txt` 与 `cmake/core.cmake` 中，并未接入 `cmake/windows.cmake` 与 `cmake/linux.cmake`！** 在 `E3-1`/`E3-2` 中修改前必须先在 CMake 目标中补齐对应 `.cpp` 编译接线。

- [x] **Task E3-1 `[需短设计评审]`：`ProfileWinRecognizer` 迁移复用 `FaceSearchLinearIndex`**
  - **Allowlist**：`src/service/include/vf_service/ProfileWinRecognizer.h`、`src/service/src/ProfileWinRecognizer.cpp`、`cmake/windows.cmake`、`cmake/linux.cmake`、`tests/win/test_profile_runtime.cpp`、`tests/win/test_face_database_perf.cpp`。
  - **关键设计要点**：
    1. 将 `src/cpp/src/FaceSearch.cpp` 加入 `RK_WINDOWS_PROFILE_SOURCES`（`cmake/windows.cmake:426`）与 `RK_LINUX_PROFILE_SOURCES`（`cmake/linux.cmake:12`），**同时必须确保不将 `src/service/include/vf_service` 混入 Linux 适配器的 `FaceDetector.h` 解析冲突**（保持 `cmake/linux.cmake:69` 注释规则）；
    2. 在 `ProfileWinRecognizer` 内部以 `std::shared_ptr<const FaceSearchLinearIndex>` 持有当前只读图库快照，仅在 `initialize()`、`enrollFromFrame()`、`clearDb()` 成功后原子重建索引（消除目前 `ProfileWinRecognizer.cpp:98-106` 每帧对全库逐人重新 `normalizeEmbedding` 与标量点积的开销）；
    3. **红线**：必须保留 `templateSpaceId` 目录空间隔离（`face_spaces/<space>/`）与 `FaceDatabase` 加密落盘语义，**严禁自动迁移或删除旧模板库**；
    4. 验证：`win_unit_tests`（含 `test_profile_runtime`）、`win_face_database_perf`（对比重构前后吞吐指标）、Linux `linux_local_service` 构建全部通过。
- [x] **Task E3-2 `[需短设计评审]`：`FrameProcessor` 接入 `rk_core::TrackCoordinator` 与 `InferenceThrottle`**
  - **硬前置**：**`Task E3-1` 已完成合并**（同改服务端核心管线与 CMake）。
  - **Allowlist**：`src/service/include/vf_service/FrameProcessor.h`、`src/service/src/FrameProcessor.cpp`、`src/service/src/FramePipeline.cpp`（如配置透传需同步）、`cmake/windows.cmake`、`cmake/linux.cmake`、`tests/win/` 对应管线单测、`tests/cpp/test_track_coordinator.cpp`。
  - **关键设计要点**：
    1. 先将 `src/cpp/src/pipeline/TrackCoordinator.cpp` 加入 `win_local_service`、`win_unit_tests` 与 `linux_local_service`；
    2. 先写 `FrameProcessor` 行为测试：按现有 `ControlCommand::detectStride` / `InferenceThrottleMode`（`auto/manual/off`）与 `TrackCoordinator::update(...)` 验证跨帧追踪稳定与节流跳过语义（注意保留无识别器或空帧的边界语义）；
    3. 仅在 `FrameProcessor` 内部接入无状态 `TrackCoordinator::update` 与节流器，保持 `FramePipeline.h` 接口及 `HttpFacesServer` MJPEG/SSE/JSON 外部行为向后兼容。

---

### Phase E4：`P-ARCH-04` `src/service/` 目录与 `rk_win` 命名语义迁移 `[需短设计评审 | 严格最后执行 | 三步绝对串行]`

- **硬前置（缺一不可）**：
  1. **`Task E2-1` 已合并**（`src/cpp/` 对 `vf_service/JsonLite.h` 2 处依赖已归零）；
  2. **`Phase E3` 已收口**；
  3. **强烈建议 `Track A-2`（Task 5a 实机）稳定后再开**，以免迁移路径冲突；
  4. **内部 `E4-1 → E4-2 → E4-3` 严格三步串行、拆 3 个 PR**（当前 `rk_win` 涉及约 104 个源码与测试文件，禁止单步一把梭）。

- [x] **Task E4-1 `[需短设计评审]`：消除 `src/cpp/` 对 `src/service/` 仅剩的 3 处适配器反向依赖**（已由 2026-12-05 计划 `M1-1` 落地）
  - **前置**：`Task E2-1` 已合入（否则还留着 `JsonLite.h` 依赖）。
  - **Allowlist**：`src/cpp/include/adapters/CascadeAdapter.h`、`src/cpp/include/adapters/DnnSsdAdapter.h`、`src/cpp/include/adapters/LbphAdapter.h`（及对应底层实现头文件或迁移方案）、`CMakeLists.txt`、`cmake/core.cmake`、`tests/cpp/`。
  - **关键改动**：分析这 3 个适配器引用的 `vf_service/FaceDetector.h`、`vf_service/DnnSsdFaceDetector.h`、`vf_service/LbphEmbedder.h`：把纯核心检测/特征提取实现下沉进 `src/cpp/` 或改成接口注入，使 `git grep -n -E "rk_win" -- src/cpp/` 彻底返回 **0 命中**。
- [x] **Task E4-2：引入 `rk_service` 命名空间别名与过渡包含体系**（已由 2026-12-05 计划 `M2-1` 落地）
  - **硬前置**：`Task E4-1` 已合入。
  - **关键改动**：在不搬动目录的前提下引入 `namespace rk_service = rk_win;` 别名与兼容过渡头文件，分批将生产及测试调用从 `rk_win::` 平滑切换为 `rk_service::`（先保证 Windows/Linux 全目标零中断编译通过）。
- [x] **Task E4-3：分批迁移 `src/service/` 至目标服务目录并同步全仓构建、CI、脚本与图谱**（已由 2026-12-05 计划 `M2-2a`–`M2-3a` 落地）
  - **硬前置**：`Task E4-2` 已合入。
  - **关键改动（开工时按实操盘点锁定完整 Allowlist）**：
    1. 将原服务源码与头文件迁移到目标服务目录（目标命名如服务层目录 `src/service`，创建前在文档中勿写未落地反引号路径以免误触 `refpath`），清理 `rk_win` 兼容层；
    2. 同步更新 `CMakeLists.txt`、`cmake/windows.cmake`、`cmake/linux.cmake`、`cmake/core.cmake`、`cmake/android.cmake`；
    3. 同步更新 `.github/workflows/ci.yml`（含 `changes` / `unit-tests` 共享源 GCC 检查清单等路径匹配）、`scripts/check-raii-violations.py`（扫描目录清单）、`tests/scripts/` 中路径契约测试、`AGENTS.md` / `DEVELOP.md` / `docs/index.md` 等全部文档引用；
    4. 执行 `graphify update .` 更新 AST 图谱并运行全量本地 CI 与 `node scripts/docs-sync-audit.js`（0 死链、0 `refpath` 告警）。

---

## 5. 执行模型自查打卡表（每次汇报完成前逐项勾选）

- [ ] 本次是否仅改了**单张任务卡 Allowlist 内**的文件，且保留了 `M CLAUDE.md` 原样未动？
- [ ] 代码卡片是否严格做过 **先写失败测试（RED）→ 最小修复（GREEN）**，没有删除或放宽既有断言？
- [ ] 涉及 Web 是否全部在 **Windows PowerShell（pnpm 10.33.0）** 运行并同步刷新 `src/service/app/webroot/`，没有在 WSL 跑 `pnpm install`？
- [ ] 涉及文档改动是否已通过 `node scripts/docs-sync-audit.js --skip-links`（`high: 0, medium: 0`，新增/编辑文件 `refpath: 0`）且无 `file://` / 本机绝对路径？
- [ ] 遇到两次同错是否已立即按 `§0.3` 熔断上报，没有第三次盲猜？
- [ ] 汇报中是否只写了本次实测通过的命令与输出，没有把未运行、缺资产跳过或 Windows 通过写成跨平台/硬件已验收？
