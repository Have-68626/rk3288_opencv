<!-- DOCSYNC_DOC
type=design
status=living
as_of=2026-12-21
-->

# 全仓文档治理收口与架构标准化设计（两阶段零干扰 · Loop 方案 A · 归档清噪 · 语义收口 · 契约迁移）

> **实现状态声明**：本文是全仓文档治理收口的**上游设计事实源**。实施计划见 [2026-12-06-docs-governance-consolidation-plan.md](../plans/2026-12-06-docs-governance-consolidation-plan.md)；**阶段一（Waves G1–G3）已完成**，阶段二（Wave G4）待后续演进线、`2026-12-21` 全链路审计修复总纲（Wave 1–4）与绿色便携包全部收口后执行。

## 1. 意图、定位与两阶段零干扰排期（已拍板 `2A`）

当前仓库文档（`docs/` 下 114 份 + 仓库根目录 12 份 `.md`）在经过多轮密集演进后积累了 5 类真实杂乱源：① `docs/plans/` 根目录滞留大量已完结或已停用历史计划（14 份中仅最近 3 份仍在推进）；② `docs/designs/` 与 `docs/specs/` 目录职责交叉；③ 审计器常年存在 41 条 `low` 告警（34 条 `version` 滞后、6 条断路径 `refpath`、1 条 `as_of`），且 `scripts/lib/docs-audit/version-freshness.js` 不识别 `as_of=` 导致每次代码改满 7 天即重新报警；④ PR #474 引入的 Loop Engineering 脚手架（9 个受跟踪文件）从未运行却占满根级入口；⑤ 存在全大写硬件文件名与 `docs/windows-web-spa/` 子系统特例目录。

### 1.1 两阶段排期与两份 `1206` 计划保护边界（已拍板 `2A`）

为彻底消除第 3 档重命名对 `2026-12-05` 手册 `M4` Allowlist（6 张卡直接锁定 `docs/windows-web-spa/` 路径）、已锁定安全规格 `docs/security/auth-model.md` 及两份 `2026-12-06` 计划的干扰，治理拆为严格隔离的两阶段：

- **阶段一（Waves G1–G3 · 紧接 `M2-3b` 之后、`M3`/`M4` 之前统一收口）**：
  - 依次执行 **Wave G1（Loop 方案 A 移除）→ Wave G2（第 1 档归档/清噪/`version-freshness.js` 治本/快捷导航）→ Wave G3（第 2 档 `specs/archive/` + `designs/specs` 语义收口 + `tooling/`）**；
  - 阶段一**零业务源码改动、零改动 `2026-12-05` 演进手册 `M4` 6 张 Allowlist、零改动两份 `2026-12-06` 计划、零改动 `docs/security/auth-model.md` 与 Web 单测**。
- **阶段二（Wave G4 · 排在 `M4` + `2026-12-06` 桌面助手 Phase 1 + [2026-12-21 全链路审计修复总纲](2026-12-21-audit-remediation-design.md)（Wave 1–4） + `2026-12-06` 绿色便携包全部落地之后）**：
  - 等全量演进代码主线落地后，再一次性执行 **Wave G4（第 3 档：`RK3288_*` kebab-case 化 + `docs/windows-web-spa/` 拆入 `docs/api/`、`docs/architecture/`、`docs/designs/`）**；
  - 在同一原子任务中同步更新全部强绑定契约脚本、Web 阻断单测、已批准的 `auth-model.md` 路径引用、源码注释与文档链接，**不打乱两份 `1206` 计划在执行期间的原有路径与任务顺序**。

---

## 2. 目标、非目标与反目标

### 2.1 目标（Goals）

1. **彻底清退零运行 Loop 脚手架（已拍板方案 A）**：安全删除 9 个 Loop 脚手架受跟踪文件，同时**保留并改写** `docs/safety.md` 的通用高风险路径拒绝清单与 MCP 权限边界，断绝 `docs/tooling/claude-code-permission-approval.md` 权威引用断链。
2. **活跃工作区瘦身与 7 天滞后复发治本（第 1 档 + `3A`）**：将 `docs/plans/` 根目录 12 份非活跃计划与 `docs/audits/` 根目录 4 份十月报告规范归档；在 `M2-3b` 收口或 Wave G2 起始清零全部 6 条旧服务路径 `refpath`；**升级 `scripts/lib/docs-audit/version-freshness.js` 识别 `DOCSYNC_DOC` 头部 `as_of=`**，将 `docs-sync-audit` 压至 `high=0, medium=0, low≈0` 且不再每 7 天被动全库复发；为 `docs/index.md` 顶部补充 ≤12 行高频直达导航。
3. **固化目录职责语义（第 2 档）**：新建 `docs/specs/archive/` 与 `docs/tooling/`，固化 `docs/designs/`（无日期长期活子系统设计）与 `docs/specs/`（带日期项目立项规格）的唯一边界；将两份随 PR #498 合并的 `2026-10-21-build-*` 设计规范归入 `docs/specs/archive/`；在索引中将历史调研附录分组收敛。
4. **深度命名与子系统目录标准化（第 3 档 · 阶段二）**：在全部演进计划落地后，原子化将 `docs/RK3288_CONSTRAINTS.md` / `docs/RK3288_OPTIMIZATION.md` 规范为 kebab-case，并将 `docs/windows-web-spa/` 拆解并入 `docs/api/`（`openapi.yaml`、`config.schema.json`）、`docs/architecture/` 与 `docs/designs/`，同步更新全量消费者。

### 2.2 非目标（Non-Goals）

- **不修改任何产品业务逻辑、算法或 C++/Java/TypeScript 生产运行时逻辑**（阶段一除极小幅改进审计器 `version-freshness.js` 外零代码改动；阶段二 Wave G4 仅更新契约测试/审计脚本路径常量及源码注释）。
- **不改写历史审计事实结论与 `CHANGELOG.md` 既有条目**：不修改 `docs/audits/archive/*` 的审计事实语义；**仅允许按已拍板 `1A` 对 `docs/audits/archive/*` 与 `docs/plans/archive/*` 中指向被删/被迁文件的 Markdown 链接做纯机械修链或脱链**；不篡改 `CHANGELOG.md` 第 79 行历史条目（按需在顶部追加移除说明）。
- **不放宽 `xref` 全仓强门禁**：维持 `scripts/docs-sync-audit.js` 对包括归档目录在内的所有受控 `.md` 执行 `high` 级断链阻断检查。
- **不删除用户级 `ralph-loop` 插件与 `.claude/CLAUDE.md`**：`ralph-loop` 独立于仓库脚手架；实测 `.claude/CLAUDE.md`（12 行）承担本地持久化记忆引导钩子，予以保留。
- **不纳入 `docs/copyright/` 与固定根入口**：`docs/copyright/` 已在 `.gitignore` 忽略、不入库且跳过审计（保持原样）；GitHub 与审计器固定的根入口（`README.md`、`DEVELOP.md`、`CREDITS.md`、`SECURITY.md`、`CHANGELOG.md`、`AGENTS.md`、`CLAUDE.md`、`docs/security/enablement-plan.md`、`docs/bsp/BSP_EVIDENCE_STATUS.md`）全部留在原位。

### 2.3 反目标（Anti-Goals · 治理红线）

- **严禁使用 `git revert e062b4b` 移除 Loop**：后续 PR 已修改相关文档，`revert` 会制造合并冲突并复活过期内容，必须采用独立正向删除/改写提交。
- **严禁阶段一破坏任何演进计划 Allowlist**：阶段一（G1–G3）严禁修改 `docs/plans/2026-12-05-vision-core-service-evolution-plan.md` `M4` Allowlist 路径、`docs/plans/archive/2026-12-06-assistant-terminal-phase1-plan.md` 任务路径、`docs/plans/2026-12-06-portable-bundle-plan.md`、`docs/security/auth-model.md` 或 Web 单测。
- **严禁孤立搬移 Wave G4 强消费路径文档**：未同步更新全部脚本、Web 单测、`auth-model.md`（在阶段二显式授权修订）与注释时，绝不提前 `git mv` `docs/RK3288_CONSTRAINTS.md` 或 `docs/windows-web-spa/` 内文件。
- **严禁触碰既有工作区 `M CLAUDE.md` 或漏更 `graphify update .`**。

---

## 3. 两阶段四波渐进治理架构（阶段一 G1–G3 · 阶段二 G4）

### 3.1 阶段一 · Wave G1：Loop Engineering 脚手架移除（已拍板方案 A + `1A`）

- **正向删除 9 个受跟踪文件**：`LOOP.md`、`loop-constraints.md`、`loop-budget.md`、`loop-run-log.md`、`STATE.md`、`daily-triage.md`、`loop-design-checklist.md`、`registry.yaml`、`.claude/agents/loop-verifier.md`。
- **保留并改写 `docs/safety.md`**：标题改为「Safety — 高风险路径与 MCP 权限」；保留 `Path Denylist` 与 `MCP Scopes`（维持 `docs/tooling/claude-code-permission-approval.md` 红线引用）；删除过期 `Sub-Agent Model Policy`、`Incident Response`、`Kill Switch`；第 20 行原 `loop-constraints.md` 链接改指 `AGENTS.md` 并更新 `as_of`。
- **同步联动修改活文档**：
  - `docs/index.md`：移除 Loop 固定文件与段落表述，agent 数量由 `5 份` 改为 `4 份` 删 `loop-verifier`；
  - `docs/DOC_STANDARD.md`：移除 `patterns/` 与根级 Loop 例外；
  - `docs/designs/assistant-terminal-vision.md`：§9.2 更正失实的“已在用时间驱动 loop”表述。
- **历史归档纯机械脱链（已拍板 `1A`）**：将 `docs/audits/archive/2026-10-18-documentation-remediation.md` 等归档中指向已删 Loop 文件的 Markdown 链接转换为行内代码（保留历史文字提及，消除 `xref` `high` 断链）。
- **本机非受控清理提示**：提示用户人工移除 `.gitignore` 忽略的本机 `.claude/skills/` 下 `loop-budget`、`loop-constraints`、`loop-triage` 目录，保留用户级 `ralph-loop` 插件。

### 3.2 阶段一 · Wave G2：第 1 档归档瘦身、`version-freshness.js` 治本（`3A`）与快捷导航

- **`docs/plans/` 瘦身**：将 12 份非活跃计划（`2026-10-13`、`2026-10-16`、`2026-10-17`×3、`2026-10-19`×2、`2026-10-21`、`2026-11-05`、`2026-12-01`、`2026-12-04`、`int8-quantization-plan.md`）统一设为 `status=snapshot` 并 `git mv` 至 `docs/plans/archive/`，并机械更新任何指向它们的跨文档链接（`1A`）。根目录只保留当前推进中的活跃路线（`2026-12-05`、`2026-12-06`×2 及本治理计划自身完结后归档）。
- **`docs/audits/` 瘦身**：将根下 4 份 10 月快照报告（`2026-10-17-rk3288-runtime-feedback.md` 与 3 份 `2026-10-19-*-result.md`）移入 `docs/audits/archive/` 并机械同步 `docs/audits/archive/2026-10-18-documentation-remediation.md` 等处对 `2026-10-17` 报告的相对链接（`1A`）。
- **6 条现存 `refpath` 清零**：清理 `2026-12-04`（归档并转为 `snapshot` 后免 `refpath`，亦可同步改写法）与 `2026-12-05` 计划中指向已迁删旧服务源码文件的 4 处旧路径（若 `M2-3b` 未顺手清理则在 G2 清零）。
- **升级 `scripts/lib/docs-audit/version-freshness.js` 治本 7 天滞后复发（已拍板 `3A`）**：
  - 使 `extractHeadUpdateTime` 同时识别 `DOCSYNC_DOC` 块内的 `as_of=YYYY-MM-DD` 作为有效基准/复核日期（与既有正文标签及 `git log` 兼容），并同步更新 `tests/scripts/docs-sync-audit.test.js` 单测覆盖；
  - 对内容仍准确的有效 `living` 指南/README/`.claude/CLAUDE.md`/`SECURITY.md` 核验后刷新 `as_of`，不再演进的历史文件改标 `snapshot`，从根本上杜绝后续 `M3`/`M4` 改代码满 7 天后全仓刷屏报错。
- **索引顶部高频导航**：在 `docs/index.md` 大表之前新增 ≤12 行「高频 5 分钟直达导航」（构建测试 / 3 条活跃演进路线 / 架构安全事实源 / 设备与便携验收）。

### 3.3 阶段一 · Wave G3：第 2 档目录语义收口（`designs/` vs `specs/` + `tooling/`）

- **在 `docs/DOC_STANDARD.md` 固化双目录唯一边界**：`docs/designs/` 仅放**无日期前缀的长期活子系统设计**；`docs/specs/` 仅放**带 `YYYY-MM-DD-` 前缀的项目立项规格**，项目合入后迁入新建的 `docs/specs/archive/`。
- **新建 `docs/specs/archive/` 并同步归档**：
  - 将 `docs/specs/` 中 5 份已落地历史规格（3 份 `2026-07-*` 与随 `#498` 合入的 2 份 `2026-10-20-test-suite-*`）移入 `docs/specs/archive/`（`status=snapshot`），保留尚未收口的 `2026-10-17-rtmp-hidden-preview-design.md` 与当前 `2026-12-05`/`2026-12-06` 现行规格；
  - 将原本错放在 `docs/designs/`、且原文明确声明已随 `#498` 合入的 `2026-10-21-build-coordination-design.md` 与 `2026-10-21-build-resource-coordination-design.md` 改标 `status=snapshot` 并一并归入 `docs/specs/archive/`（设计方决策：与同批 `#498` 归档规格保持同一生命周期，并同步机械更新 `docs/plans/archive/2026-10-21-build-coordination-plan.md` 等处相对链接）。
- **工具文档独立目录 `docs/tooling/`**：创建 `docs/tooling/`，将 `docs/tooling/claude-code-permission-approval.md` 迁入 `docs/tooling/`（保持裸文件名 `claude-code-permission-approval.md`），同步更新 `docs/safety.md`、`.claude/CLAUDE.md` 及 `docs/index.md`；在 `docs/index.md` 将 `docs/research/` 下的 `appendix-b.md` 至 `appendix-g.md` 折叠至「历史调研附录（2026-09-16 前置附表）」。

### 3.4 阶段二 · Wave G4：第 3 档深度命名与 `windows-web-spa/` 拆解（全演进线落地后执行）

本阶段严格排在 **`M4` + `2026-12-06` 桌面助手 Phase 1 + `2026-12-21` 全链路审计修复总纲（Wave 1–4） + `2026-12-06` 绿色便携包全部合入之后**，一次性原子完成以下两项：

1. **全大写硬件参考件 kebab-case 化**：
   - `docs/RK3288_CONSTRAINTS.md` → 迁为同目录 `rk3288-constraints.md`；
   - `docs/RK3288_OPTIMIZATION.md` → 迁为同目录 `rk3288-optimization.md`；
   - **原子联动全部消费方**：`scripts/docs-sync-audit.js`（路径、内容规则与告警前缀）、`scripts/lib/docs-audit/markdown-links.js`（L250 裸名短路规则同步更新）、`tests/scripts/docs-sync-audit-gate.test.js`、`tests/scripts/docs-sync-audit.test.js`、`docs/security/auth-model.md`（L236，经本阶段批准做纯路径同步）、服务源码头注释（`StreamSessionRunner.h` 等），以及全仓所有 `.md` 引用。
2. **`docs/windows-web-spa/` 拆解归位（回归按职责分目录）**：
   - 新建 `docs/api/`（仅存 `.yaml`/`.json` 机器契约，不受 `.md` 元数据/索引约束）：迁入 `openapi.yaml` 与 `config.schema.json`；
   - `architecture.md` 迁入 `docs/architecture/` 命名为 `web-spa-architecture.md`；
   - `feature_parity.md` 迁入 `docs/designs/` 命名为 `web-spa-feature-parity.md`；
   - 清空 `docs/windows-web-spa/` 并同步更新 `docs/DOC_STANDARD.md` §2 放置规则表；
   - **原子联动全部消费方**：`tests/scripts/config-contract.test.js`、`tests/scripts/openapi-mirror.test.js`、`scripts/testing/web-contract.cjs`、**`web/scripts/models-contract.test.mjs`**（CI `web` 阻断单测）、**已锁定安全规格 `docs/security/auth-model.md`**（L37，仅做批准后的纯路径同步，不改安全条款）、`.claude/agents/win.md`（L16）、`web/src/` 中 4 处源码注释（`ServerSettingsTab.tsx`、`AppStore.tsx`、`MainLayout.tsx`、`badge.ts`）、服务端 C++ 注释（`JsonEndpointHandlers.cpp`、`JsonSchemaValidator.cpp`、`WinConfig.h`、`WinConfig.cpp`、`WinJsonConfig.cpp` 迁移后的对应位置），以及全仓归档/现行文档链接（含纯机械更新 `2026-12-06-assistant-terminal-phase1-plan.md` 中对 `openapi.yaml` 的引用，**不改任何任务与代码设计**）。

---

## 4. 备选方案对比与已拍板结论（Approaches）

| 决策议题 | 采纳方案 | 备选 / 否决方案 |
|---|---|---|
| **总体排期拆分（`2A`）** | **两阶段拆分**：`M2-3b` 后先执行 G1–G3（0 源码改动、0 干扰 M4 与 1206 计划），全演进线落地后再执行 G4 | `M2-3b` 后强行一次做完 G1–G4（迫使重写 `2026-12-05` 手册 `M4` 6 张 Allowlist、破坏已锁定 `auth-model.md` 并搅动 Web 单测）。 |
| **历史归档断链（`1A`）** | **保持现有 `xref`（`high`）强度**：对约 10 份历史归档做纯机械修链/脱链 | **1B**：放宽 `markdown-links.js` 豁免归档文档 `xref` 检查（削弱全仓链接门禁）。 |
| **`version` 滞后治本（`3A`）** | 升级 `version-freshness.js` 支持识别 `DOCSYNC_DOC` `as_of=` + 单测加固 | **3B**：不改审计规则，接受每次改代码 7 天后全部 `living` 文档再次集体报滞后。 |
| **Loop 脚手架处置（方案 A）** | 正向删除 9 个受跟踪文件 + 保留改写 `docs/safety.md` + 同步清理本机 `loop-*` skills | **方案 B**：连 `safety.md` 一并删除并迁移规则到 `AGENTS.md`（改动面过大）。 |

---

## 5. 两阶段影响边界与无干扰矩阵

| 阶段 / 波次 | 业务与测试源码改动 | 审计/契约脚本改动 | 对 `2026-12-05` (`M4`) 与两份 `1206` 计划的影响 |
|---|---|---|---|
| **阶段一 · Wave G1**（Loop 方案 A） | 0 | 0 | **零改动** |
| **阶段一 · Wave G2**（第 1 档 + `3A`） | 0 | `version-freshness.js` + `docs-sync-audit*.test.js` | 仅清理 `2026-12-05` 中 4 处已失效旧 `src/win/src/` 路径反引号写法（清零 `refpath`）；**两份 1206 计划零改动** |
| **阶段一 · Wave G3**（第 2 档） | 0 | 0 | **零改动** |
| **阶段二 · Wave G4**（全演进落地后） | 仅源码注释中的路径 | `docs-sync-audit.js`、`markdown-links.js`、`docs-sync-audit*.test.js`、`config-contract.test.js`、`openapi-mirror.test.js`、`web-contract.cjs`、`web/scripts/models-contract.test.mjs` | 全演进线此时已落地，仅同步文档/归档/注解里的 `openapi.yaml`、`config.schema.json` 与 `rk3288-constraints.md` 路径，**任务历史内容不变** |

---

## 6. 交由实施阶段决定的事项（Left to the Builder）

- `docs/index.md` 顶部「高频 5 分钟直达导航」的排版方式（≤12 行）；
- `version-freshness.js` 识别 `DOCSYNC_DOC` `as_of=` 时的具体优先级与正则/日期解析实现细节；
- Wave G2 滞后 32–54 天 `living` 文档逐份核查后的 `as_of` 刷新与 `snapshot` 改标对照明细；
- 跨文档批量机械修链的一次性本地处理方式（不保留临时脚本入库）。

---

## 7. 分阶段验收标准与门禁

- **阶段一（G1–G3）完成门禁**：
  - `node scripts/docs-sync-audit.js`（含链接校验）：`high=0, medium=0`，`refpath=0`，`low` 较当前基线大幅收口至近 0 且 7 天内不因代码更新回弹；
  - `git grep -n -E "LOOP\.md|loop-constraints|loop-budget|loop-run-log|loop-verifier|loop-triage|loop-design-checklist|daily-triage|STATE\.md" -- .`（除 `CHANGELOG.md` 历史条目与 `tests/reports/` 历史快照外）：**0 命中**；
  - `node --test tests/scripts/docs-sync-audit.test.js tests/scripts/docs-sync-audit-gate.test.js tests/scripts/docs-sync-audit-selfcheck.test.js tests/scripts/security-policy-audit.test.js`：全部 PASS；
  - `graphify update .` 完成图谱刷新，`git diff --check` 无格式错误。
- **阶段二（G4）完成门禁**：
  - `git grep -n -E "windows-web-spa|RK3288_CONSTRAINTS|RK3288_OPTIMIZATION" -- .`（除历史 `CHANGELOG.md`、`tests/reports/` 与历史审计原文外，含 `web/src/`、`src/` 注释、`.claude/` 与脚本）：**活树 0 命中**；
  - `node scripts/docs-sync-audit.js`（含链接全检）：`high=0, medium=0`；
  - `node --test tests/scripts/docs-sync-audit.test.js tests/scripts/docs-sync-audit-gate.test.js tests/scripts/config-contract.test.js tests/scripts/openapi-mirror.test.js tests/scripts/security-policy-audit.test.js` 全部 PASS，且在 Windows PowerShell 运行 `pnpm -C web test` 全部 PASS（覆盖 `web/scripts/models-contract.test.mjs`）；
  - `graphify update .` 与 `git diff --check` 通过。

---

## 8. 已拍板关键决策归档

| 编号 | 决策议题 | 最终结论 | 决策归属 |
|---|---|---|---|
| D-DOC-1 | 合并范围 | 第 1 档、第 2 档、第 3 档与 Loop 清除合并为单一两阶段四波治理设计 | 用户拍板 |
| D-DOC-2 | 两阶段排期与零干扰（`2A`） | 阶段一（G1–G3）在 `M2-3b` 后先做（零源码与 Allowlist 干扰）；阶段二（G4）在 `M4`、两份 `1206` 与 `2026-12-21` 审计修复总纲（Wave 1–4）落地后再做 | 用户拍板 |
| D-DOC-3 | Loop 脚手架处置（方案 A） | 正向删除 9 个受跟踪文件 + 保留改写 `docs/safety.md` + 同步清理本机 `loop-*` skills | 用户拍板 |
| D-DOC-4 | 历史归档断链处理（`1A`） | 维持全仓 `xref`（`high`）强度不放宽，允许对受影响的约 10 份归档文件做纯机械修链/脱链 | 用户拍板 |
| D-DOC-5 | 7 天滞后告警治本（`3A`） | 升级 `scripts/lib/docs-audit/version-freshness.js` 识别 `DOCSYNC_DOC` `as_of=` 作为有效复核基准日并补单测 | 用户拍板 |
| D-DOC-6 | `2026-10-21-build-*` 归宿 | 两份设计均已随 PR #498 合并，统一改标 `snapshot` 并归入 `docs/specs/archive/`，同步修复归档计划链接 | 设计方决策 |
| D-DOC-7 | `.claude/CLAUDE.md` 与 `copyright/` | 保留 `.claude/CLAUDE.md`（12 行本地记忆钩子，刷新 `as_of`）与忽略目录 `docs/copyright/` | 设计方决策 |
| D-DOC-8 | `designs/` vs `specs/` 边界 | `designs/` 放无日期长期活子系统设计，`specs/` 放带日期立项规格（落地进 `specs/archive/`）；独立工具入 `docs/tooling/` | 设计方决策 |
| D-DOC-9 | Wave G4 消费方原子清单 | 阶段二统一同步 7 处脚本/契约单测（含 `web/scripts/models-contract.test.mjs`）、`docs/security/auth-model.md` 纯路径引用、`web/src/` 与 C++ 源码注释及 `.claude/agents/win.md` | 设计方决策 |
