<!-- DOCSYNC_DOC
type=plan
status=snapshot
as_of=2026-12-28
-->

# 全仓文档治理收口与架构标准化实施计划（两阶段 · 面向弱执行模型 SOP 版）

> **For agentic workers:** REQUIRED SUB-SKILL: Use `superpowers:subagent-driven-development` (recommended, 每卡独立子代理实施 + 独立审校) or `superpowers:executing-plans` 按复选框（`- [ ]` → `- [x]`）逐卡推进。本手册兼容较弱执行模型 **`deepseekv4.1flash1017`**（运行于 Claude Code Desktop / ccswitch / opencode go）按原子任务安全交付；开工前须先完整阅读 [项目 AI 助手协作指南](../../../AGENTS.md)、上游设计文档及本卡 Allowlist 全部文件。
>
> **Goal:** 按已批准的 [全仓文档治理收口与架构标准化设计](../../specs/2026-12-06-docs-governance-consolidation-design.md) 执行两阶段零干扰收口：在 `M2-3b` 合入后先执行**阶段一（Waves G1–G3）**——移除 9 个 Loop 脚手架文件并保留改写 `docs/safety.md`（方案 A + `1A` 归档机械脱链）、升级 `scripts/lib/docs-audit/version-freshness.js` 识别 `DOCSYNC_DOC` `as_of=`（`3A` 治本 7 天复发）、归档 12 份历史计划与 4 份十月审计报告并补充 `docs/index.md` 快捷导航、固化 `designs/` vs `specs/` 边界并建立 `docs/specs/archive/` 与 `docs/tooling/`；待 **`M4` + 两份 `2026-12-06` 计划 + `2026-12-21` 全链路审计修复总纲（Wave 1–4）全部合入后**再执行**阶段二（Wave G4）**——将全大写硬件参考文档 kebab-case 化并拆解 `docs/windows-web-spa/` 至 `docs/api/`、`docs/architecture/` 与 `docs/designs/`，同步更新全部契约单测、Web 单测、已批准的 `auth-model.md` 路径引用及源码注释，**全过程不打乱两份 `1206` 计划与 `2026-12-21` 审计修复总纲的任务与顺序**。
>
> **Architecture:** 严格将“纯文档与审计器规则整理（阶段一 G1–G3）”与“触发代码/Web/契约/已锁定文档路径变更（阶段二 G4）”剥离为两批。阶段一零业务代码修改、零触碰 `M4` Allowlist 与两份 `1206` 计划；阶段二在全量演进合入后一次性原子联动 7 处脚本/测试、源码注释及全仓链接。
>
> **Tech Stack:** Node.js 22（`docs-sync-audit` 审计器与 `node:test`）、Git（`git mv` / `git grep` / `git diff --check`）、Graphify（`graphify update .`）、Windows PowerShell `pnpm 10.33.0`（仅阶段二 `Task G4-2` 运行 `pnpm -C web test` 验 `web/scripts/models-contract.test.mjs`）。
>
> **Spec:** [全仓文档治理收口与架构标准化设计](../../specs/2026-12-06-docs-governance-consolidation-design.md)。

---

## 0. 两阶段执行门禁与弱模型硬护栏

1. **阶段一前置硬门禁（Waves G1–G3，缺一禁止开工）**：
   - 必须等待 [M1–M4 演进手册](../2026-12-05-vision-core-service-evolution-plan.md) 的 **`Task M2-3b`**（`src/win/` 迁至通用服务目录 `src/service/`、内部命名去 `rk` 化与文档图谱同步）已合入 `master` 后，才可启动 `Task G1-1`；
   - **阶段一绝对禁止触碰**：`2026-12-05` 手册 `M4` 6 张 Allowlist、[2026-12-06 桌面助手 Phase 1 计划](2026-12-06-assistant-terminal-phase1-plan.md)、[2026-12-06 绿色便携包计划](../2026-12-06-portable-bundle-plan.md)、`docs/security/auth-model.md` 及任何产品与 Web 源码。
2. **阶段二前置硬门禁（Wave G4，缺一禁止开工）**：
   - **严禁在 `M4`、`2026-12-06` 桌面助手 Phase 1、[2026-12-21 全链路审计修复总纲](../../specs/2026-12-21-audit-remediation-design.md)（Wave 1–4）与 `2026-12-06` 绿色便携包全部落地合入 `master` 前启动 `Task G4-1` / `Task G4-2`！**
   - 启动 `Task G4-1` 前须 `git log` 核实上述四线均已完结或本治理批次已获明确授权进入阶段二。
3. **单卡 Allowlist 死锁 + RED → GREEN + 两击熔断**：每次只接 1 张卡；先读完 Allowlist 文件；先运行检查或失败单测记录红灯基线（RED）再最小修改并复验全绿（GREEN）；同错连续 2 次未过立即停止并原样上报。
4. **Git、宿主与敏感文件铁律**：
   - **严禁使用 `git revert e062b4b` 移除 Loop**，必须用独立正向删除与改写；
   - 保留既有未提交 `M CLAUDE.md`（若届时仍在工作区，改动前先向用户确认）；绝不修改或入库 `.gitignore` 中的 `docs/copyright/`；保留 `.claude/CLAUDE.md` 与用户级 `ralph-loop` 插件；
   - 阶段二 `Task G4-2` 运行 `pnpm -C web test` 必须在 **Windows PowerShell（`pnpm 10.33.0`）** 执行，严禁在 WSL 跑 `pnpm install`；
   - 严禁 `git add -A`、`--no-verify`、`--amend`、`reset --hard`；每波结束跑 `graphify update .`；获用户明确许可后方可 commit / push（仅 Squash and Merge）。
5. **文档门禁零告警纪律**：所有新建/改写 `.md` 严禁写入 `file://`、本机绝对路径或全角字母数字空格；未建目标文件路径在反引号中仅写裸文件名或纯目录名，确保每张卡收尾时 `node scripts/docs-sync-audit.js --skip-links` 均保持 `high=0, medium=0` 且零新增 `refpath`。

---

## 1. Global Constraints（全局治理约束）

- **1A 全仓 `xref` 强门禁不降级**：维持 `scripts/docs-sync-audit.js` 对包括归档目录在内的全部受控 `.md` 执行 `high` 级相对断链检查；对约 10 份历史归档文件仅做纯机械修链或脱链为行内代码，不篡改历史审计结论语义，不改写 `CHANGELOG.md` 既有历史条目。
- **3A `version-freshness.js` 兼容原则**：识别 `DOCSYNC_DOC` 块内 `as_of=YYYY-MM-DD` 时，必须保持既有中文标签（`最后更新`/`更新时间`/`更新日期`/`最后复核`/`last updated`）优先级不变，且严格校验年月日合法性。
- **固定路径不动清单**：保留 `README.md`、`DEVELOP.md`、`CREDITS.md`、`SECURITY.md`、`CHANGELOG.md`、`AGENTS.md`、`CLAUDE.md`、`docs/security/enablement-plan.md`、`docs/bsp/BSP_EVIDENCE_STATUS.md` 在原路径不变。
- **`docs/api/` 豁免边界**：`docs/api/` 仅存放 `.yaml`/`.json` 机器契约，不受 `.md` 元数据与索引规则约束（`openapi.yaml` 仍受 `tests/scripts/openapi-mirror.test.js` 与 `tests/scripts/config-contract.test.js` 强约束）。

---

## 2. Review Focus（5 类高危失守边界，对应任务卡验证钉死）

1. **删除 Loop 9 文件或搬移旧计划/审计报告后，归档目录残留旧相对链接触发 `xref` `high` 阻断** → 钉死于 **`Task G1-1`、`Task G2-2`、`Task G3-1`**：每张卡先用 `git grep` 找出全仓（含 `docs/audits/archive/*` 与 `docs/plans/archive/*`）所有相对引用，按 `1A` 做纯机械修链/脱链，最后以全量 `node scripts/docs-sync-audit.js`（不带 `--skip-links` 或核查全部 `xref`）断言 `high=0, medium=0`。
2. **误将阶段二 Wave G4 提前到 `M4` / 两份 `1206` 落地前执行，直接打碎 `M4` 6 张 Allowlist 与 1206 路径** → 钉死于 **`§0` 硬门禁与 `Task G4-1` 前置检查**：`G4-1` 第一步强制检查阶段二前置条件，不满足即中止上报。
3. **Wave G4 拆解 `docs/windows-web-spa/` 漏改 `web/scripts/models-contract.test.mjs` 挂掉 Web CI，或误改 `docs/security/auth-model.md` 安全条款** → 钉死于 **`Task G4-2`**：`G4-2` 必跑 Windows PowerShell `pnpm -C web test` 证实 `models-contract.test.mjs` 通过，并逐行检查 `git diff docs/security/auth-model.md` 仅允许两处文件路径字符串变更。
4. **`version-freshness.js` 适配 `as_of=` 时破坏原有中文日期标签优先级，或放行非法日期** → 钉死于 **`Task G2-1`**：在 `tests/scripts/docs-sync-audit.test.js` 新增单元测试钉死“既有中文标签优先 > `DOCSYNC_DOC` `as_of=` > `git log`”与非法 `as_of` 拒绝语义。
5. **误删 `.claude/CLAUDE.md`（本地记忆钩子）、误把 `docs/copyright/` 入库或漏执行 `graphify update .`** → 钉死于 **`Task G2-2`、`Task G3-1`、`Task G4-2`**：保留 `.claude/CLAUDE.md` 仅更新 `as_of`、`git status` 确认未跟踪忽略目录、每波收尾跑 `graphify update .`。

---

## 3. 两阶段 DAG 与衔接总览

```mermaid
flowchart TD
    M23B["阶段一前置: M2-3b 已合入 master"] --> G1_1["G1-1: 移除 9 个 Loop 脚手架 + 保留改写 safety.md (方案A+1A)"]
    G1_1 --> G2_1["G2-1: 升级 version-freshness.js 识别 as_of (3A 治本)"]
    G2_1 --> G2_2["G2-2: 归档 12 份计划 + 4 份审计 + 清 refpath/low + 快捷导航"]
    G2_2 --> G3_1["G3-1: 固化 designs/specs 边界 + specs/archive + tooling 目录"]

    G3_1 --> NEXT["交还演进主线: M3/M4 -> 助手 Phase 1 -> 2026-12-21 审计修复 Wave 1-4 -> 2026-12-06 便携包"]
    NEXT --> G4_1["G4-1: RK3288_* kebab-case 化 + 审计器与单测原子同步"]
    G4_1 --> G4_2["G4-2: 拆解 windows-web-spa 至 api/architecture/designs + 本计划归档"]
```

---

## 4. 阶段一任务卡（`M2-3b` 后立刻执行，Waves G1–G3）

### Task G1-1: 正向移除 9 个 Loop 脚手架文件 + 保留改写 `docs/safety.md`（方案 A + `1A`）

**Files (Allowlist):**
- Remove: `LOOP.md`、`loop-constraints.md`、`loop-budget.md`、`loop-run-log.md`、`STATE.md`、`daily-triage.md`、`loop-design-checklist.md`、`registry.yaml`、`.claude/agents/loop-verifier.md`
- Modify: `docs/safety.md`、`docs/index.md`、`docs/DOC_STANDARD.md`、`docs/designs/assistant-terminal-vision.md`、`docs/tooling/claude-code-permission-approval.md`（迁入后的新路径）、受影响的 `docs/audits/archive/*`（如 `docs/audits/archive/2026-10-18-documentation-remediation.md` 等，按 `git grep` 实际命中清单执行 `1A` 纯机械脱链）

**Interfaces:**
- Consumes: `docs/specs/2026-12-06-docs-governance-consolidation-design.md` §3.1
- Produces: 仓库活树 0 Loop 脚手架引用；保留改写后的 `docs/safety.md`（标题「Safety — 高风险路径与 MCP 权限」，继续作为 `docs/tooling/claude-code-permission-approval.md` 红线权威引用）。

- [x] **Step 1: 全仓盘点 Loop 引用与归档链断点（RED 基线）**
  - Run: `git grep -n -E "LOOP\.md|loop-constraints|loop-budget|loop-run-log|loop-verifier|loop-triage|loop-design-checklist|daily-triage|STATE\.md|patterns/registry" -- .`
  - Expected: 确认完整命中列表（区分历史 `CHANGELOG.md`/`tests/reports/` 与须同步修链/脱链的 `docs/` 文件）；核实无任何 `.github/`、`scripts/` 或 `tests/` 代码依赖上述 9 文件。
- [x] **Step 2: 执行正向删除、改写 `docs/safety.md` 与 `1A` 机械脱链（GREEN）**
  - `git rm` 上述 9 个文件；
  - 改写 `docs/safety.md`：更新标题与 `as_of`，保留 `Path Denylist` 与 `MCP Scopes`，删除 `Sub-Agent Model Policy`、`Incident Response`、`Kill Switch`，第 20 行原 `loop-constraints.md` 链接改指 `AGENTS.md`；
  - 更新 `docs/index.md`（移除 Loop 固定文件说明与「loop 与流程」条目，agent 说明 `5 份` 改为 `4 份` 删 `loop-verifier`）、`docs/DOC_STANDARD.md`（移除 `patterns/` 与根级 Loop 例外）、`docs/designs/assistant-terminal-vision.md`（§9.2 更正失实的“已在用时间驱动 loop”陈述）；
  - 按 `1A` 对 `docs/audits/archive/*` 中指向已删 Loop 文件的 Markdown 链接脱链为行内代码（保留历史文字提及、不改历史结论）。
- [x] **Step 3: 验证全绿、刷新图谱与提交草案（PASS）**
  - Run:
    - `git grep -n -E "LOOP\.md|loop-constraints|loop-budget|loop-run-log|loop-verifier|loop-triage|loop-design-checklist|daily-triage|STATE\.md|patterns/registry" -- .`（除 `CHANGELOG.md` 历史记录与 `tests/reports/` 历史报告外应为 **0 命中**）；
    - `node scripts/docs-sync-audit.js --skip-links`（`high=0, medium=0`）；
    - `node --test tests/scripts/docs-sync-audit.test.js tests/scripts/docs-sync-audit-gate.test.js tests/scripts/security-policy-audit.test.js`；
    - `graphify update .`、`git diff --check`。
  - 附给用户的本机提示：提醒人工移除被 `.gitignore` 忽略的本机 `.claude/skills/` 下 `loop-budget`、`loop-constraints`、`loop-triage` 目录（保留用户级 `ralph-loop` 插件）。
  - 输出提交草案：`chore(loop): 移除 Loop Engineering 脚手架并改写 safety.md`。

---

### Task G2-1: 升级 `scripts/lib/docs-audit/version-freshness.js` 识别 `DOCSYNC_DOC` `as_of=`（`3A` 治本）

**Files (Allowlist):**
- Modify: `scripts/lib/docs-audit/version-freshness.js`
- Test: `tests/scripts/docs-sync-audit.test.js`

**Interfaces:**
- Consumes: `scripts/lib/docs-audit/version-freshness.js` 既有 `extractHeadUpdateTime(md)` 函数
- Produces: `extractHeadUpdateTime(md)` 支持从头部 60 行内 `DOCSYNC_DOC` 元数据注释块提取 `as_of=YYYY-MM-DD` 的 UTC 基准时间戳（优先级排在显式中文标签与 `last updated` 之后，且严格校验 `YYYY-MM-DD` 合法年月日）。

- [x] **Step 1: 写失败测试（RED）**
  - 在 `tests/scripts/docs-sync-audit.test.js` 新增两条单测：
    - `extractHeadUpdateTimeRecognizesDocSyncAsOf`（仅含 `DOCSYNC_DOC` 元数据 `as_of=2026-12-06` 且无中文更新标签的文档返回 `Date.UTC(2026, 11, 6) / 1000`）；
    - `extractHeadUpdateTimePreservesChineseDateLabelAndRejectsInvalidAsOf`（同时存在中文 `更新日期: 2026-12-05` 与 `as_of=2026-12-01` 时仍优先取 `2026-12-05`；非法日期如 `as_of=2026-13-45` 或正文中的 `as_of=` 返回 `null`）。
- [x] **Step 2: 运行测试确认变红（FAIL）**
  - Run: `node --test tests/scripts/docs-sync-audit.test.js`
  - Expected: 新用例 FAIL（`extractHeadUpdateTime` 返回 `null`）。
- [x] **Step 3: 最小实现 `extractHeadUpdateTime` 支持 `DOCSYNC_DOC` `as_of=`**
  - 仅在解析出顶部 60 行 `DOCSYNC_DOC` HTML 注释块且中文/英文标签均未命中时，读取 `as_of\s*=\s*(\d{4}-\d{2}-\d{2})` 并校验为真实日历日期后返回 UTC 秒时间戳。
- [x] **Step 4: 验证全绿与提交草案（PASS）**
  - Run: `node --test tests/scripts/docs-sync-audit.test.js tests/scripts/docs-sync-audit-gate.test.js tests/scripts/docs-sync-audit-selfcheck.test.js`
  - 输出提交草案：`feat(docs-audit): 支持 version-freshness 识别 DOCSYNC_DOC as_of 基准日`。

---

### Task G2-2: `docs/plans/` 与 `docs/audits/` 瘦身归档、清零 `refpath`/滞后告警与索引快捷导航

**Files (Allowlist):**
- Move (`git mv` + 改标 `status=snapshot`):
  - `docs/plans/` 下 12 份非活跃文件移入 `docs/plans/archive/`：`2026-10-13-pr495-audit-remediation.md`、`2026-10-16-ffmpeg-kit-build.md`、`2026-10-17-cache-cleanup.md`、`2026-10-17-cache-tools-integration.md`、`2026-10-17-rtmp-lan-validation.md`、`2026-10-19-cyber-cricket-arena-benchmark-spec.md`、`2026-10-19-directory-optimization.md`、`2026-10-21-test-suite-expansion-plan.md`、`2026-11-05-linux-restoration.md`、`2026-12-01-tech-debt-and-architecture-remediation-plan.md`、`2026-12-04-pr501-closure-and-post-stage6-evolution-plan.md`、`int8-quantization-plan.md`
  - `docs/audits/` 下 4 份十月报告移入 `docs/audits/archive/`：`2026-10-17-rk3288-runtime-feedback.md`、`2026-10-19-directory-optimization-result.md`、`2026-10-19-post-rebuild-hygiene-result.md`、`2026-10-19-legacy-build-retirement-result.md`
- Modify: `docs/index.md`（更新归档路径并在顶部大表前新增 ≤12 行高频直达导航）、`docs/plans/2026-12-05-vision-core-service-evolution-plan.md`（若尚存旧 `src/win/src/` 断路径 `refpath` 则同步改写为裸文件名或迁后路径，**严禁改任何任务范围/顺序**）、全仓受移动影响相对链接（含 `1A` 归档文档如 `docs/audits/archive/2026-10-18-documentation-remediation.md` 等）、经逐份内容复核后确属现行有效的 `living` 文档刷新 `as_of`（含 `.claude/CLAUDE.md`、`SECURITY.md`、各子目录 `README.md` 与 `docs/guides/*`；若发现 `CLAUDE.md` 仍有未提交外部改动，先向用户单独确认）

**Interfaces:**
- Consumes: `Task G2-1` 的 `as_of=` 新鲜度支持
- Produces: 干净的 `docs/plans/`（只留活跃路线）与 `docs/audits/` 根区、`high=0, medium=0, refpath=0, low≈0`，及 `docs/index.md` 顶部 5 分钟直达导航。

- [x] **Step 1: 记录归档前断链与告警基线（RED）**
  - Run: `node scripts/docs-sync-audit.js --skip-links` 与 `git grep -n -E "2026-10-13-pr495|2026-10-16-ffmpeg|2026-10-17-|2026-10-19-|2026-10-21-test-suite|2026-11-05-linux|2026-12-01-tech|2026-12-04-pr501|int8-quantization-plan" -- docs/ README.md DEVELOP.md AGENTS.md scripts/`
  - Expected: 列出需在移动后同步的相对链接清单与当前剩余滞后文档清单。
- [x] **Step 2: 执行批量归档、机械修链、刷新核验 `as_of` 与补充顶部导航（GREEN）**
  - 执行 `git mv` 并将 12 份归档计划标为 `status=snapshot`，确保 `docs/plans/` 根只余活跃演进计划；
  - 机械同步全部受移动影响的 Markdown 相对路径（包括 `1A` 归档文档）；
  - 清零残余 `refpath`，逐项核验现行 `living` 文档内容有效性后刷新 `as_of`（不改历史内容），对已时点固结的历史档案准确改标 `snapshot`；确认绝未触碰 `.gitignore` 中的 `docs/copyright/` 与无关 `M CLAUDE.md`；
  - 在 `docs/index.md` 顶部新增 ≤12 行「高频 5 分钟直达导航」。
- [x] **Step 3: 门禁验证、刷新图谱与提交草案（PASS）**
  - Run: `node scripts/docs-sync-audit.js`（含链接校验，确认 `high=0, medium=0, refpath=0`、`low` 压降至近 0）、`node --test tests/scripts/docs-sync-audit*.test.js`、`graphify update .`、`git diff --check`。
  - 输出提交草案：`docs(governance): 归档历史计划与审计报告并补充索引快捷导航`。

---

### Task G3-1: 固化 `designs/` vs `specs/` 边界、新建 `docs/specs/archive/` 与 `docs/tooling/`

**Files (Allowlist):**
- Move (`git mv` + 改标 `status=snapshot`):
  - `docs/specs/` 中 5 份已合入规格移入 `docs/specs/archive/`：`2026-07-03-triple-refactor-design.md`、`2026-07-04-governance-plan-design.md`、`2026-07-06-architecture-governance-design.md`、`2026-10-20-test-suite-coordination-design.md`、`2026-10-20-test-suite-hardening-design.md`
  - `docs/designs/` 中随 PR #498 已合并的 2 份构建统筹设计改标 `snapshot` 并一并移入 `docs/specs/archive/`：`2026-10-21-build-coordination-design.md`、`2026-10-21-build-resource-coordination-design.md`
  - `claude-code-permission-approval.md` 移入 `docs/tooling/`（保持裸文件名 `claude-code-permission-approval.md`，迁移后全仓引用指向 `docs/tooling/`）
- Modify: `docs/DOC_STANDARD.md`（§2 固化 `designs/` 无日期长期活设计 vs `specs/` 带日期立项规格与 `specs/archive/` 及 `tooling/`）、`docs/index.md`（更新分节并将 `docs/research/` 下 `appendix-b.md` 至 `appendix-g.md` 折叠进「历史调研附录」）、全仓受移动影响的相对路径（含 `docs/safety.md`、`.claude/CLAUDE.md` 与 `docs/plans/archive/2026-10-21-build-coordination-plan.md`）

**Interfaces:**
- Consumes: `Task G2-2` 清理后的目录树
- Produces: 清晰的 `docs/designs/`（无日期长期活子系统设计）、`docs/specs/`（现行立项规格 + `specs/archive/`）与 `docs/tooling/` 目录边界。

- [x] **Step 1: 盘点拟迁移 8 份文档的全仓引用清单（RED）**
  - Run: `git grep -n -E "2026-07-0[346]-|2026-10-20-test-suite-|2026-10-21-build-.*design|claude-code-permission-approval" -- docs/ README.md DEVELOP.md AGENTS.md .claude/`
- [x] **Step 2: 执行目录迁移、语义固化与机械修链（GREEN）**
  - 执行 `git mv` 迁移 7 份历史规格至 `docs/specs/archive/`（改标 `snapshot`）与 1 份工具指南至 `docs/tooling/`；
  - 保留尚未完全收口的 `2026-10-17-rtmp-hidden-preview-design.md` 及 2026-12-05/06 现行立项规格在 `docs/specs/` 根下（前者已于 2026-12-21 归档至 `docs/specs/archive/`）；
  - 同步更新 `docs/DOC_STANDARD.md`、`docs/index.md` 及 Step 1 盘点到的全部相对路径（含 `docs/plans/archive/2026-10-21-build-coordination-plan.md`）。
- [x] **Step 3: 门禁验证、刷新图谱与提交草案（PASS）**
  - Run: `node scripts/docs-sync-audit.js`（`high=0, medium=0, refpath=0`）、`node --test tests/scripts/docs-sync-audit*.test.js`、`graphify update .`、`git diff --check`。
  - 输出提交草案：`docs(governance): 固化 designs/specs 归档边界并收拢 tooling 文档`。

---

## 5. 阶段二任务卡（全演进线 `M4` + `1206` + `2026-12-21` 审计修复落地后执行，Wave G4）

> **阶段二隔离警告**：阶段一完成后立即停手，把主线交还给 `M3`/`M4` → `2026-12-06` 桌面助手 Phase 1 → [2026-12-21 全链路审计修复总纲](../../specs/2026-12-21-audit-remediation-design.md)（Wave 1–4） → `2026-12-06` 绿色便携包实施计划。**仅当上述全部计划合入 `master` 后，才允许启动下方 `Task G4-1` 与 `Task G4-2`。**

### Task G4-1: 硬件参考文档 kebab-case 化（`RK3288_*` + 审计器、单测与注释原子同步）

**Files (Allowlist):**
- Move (`git mv`): `docs/` 下 `RK3288_CONSTRAINTS.md` → `docs/` 下 `rk3288-constraints.md`；`docs/` 下 `RK3288_OPTIMIZATION.md` → `docs/` 下 `rk3288-optimization.md`
- Modify: `scripts/docs-sync-audit.js`、`scripts/lib/docs-audit/markdown-links.js`、`tests/scripts/docs-sync-audit.test.js`、`tests/scripts/docs-sync-audit-gate.test.js`、`docs/security/auth-model.md`（L236 **仅纯路径同步，严禁改动任何安全条款**）、服务源码头注释（迁移后服务目录 `StreamSessionRunner.h` 等命中行）、`docs/DOC_STANDARD.md`、`docs/index.md`、`AGENTS.md`、`README.md`、`DEVELOP.md` 及全仓 `.md` 命中文件

**Interfaces:**
- Consumes: 阶段一已收口的目录树 + 全部已落地 `M4` / `1206` 代码与文档
- Produces: 全仓硬件参考文件统一使用 kebab-case 命名（`rk3288-constraints.md` / `rk3288-optimization.md`），且 `docs-sync-audit` 与单测全量对齐新文件名。

- [x] **Step 1: 阶段二前置核验与全仓引用盘点（RED）**
  - 核实 `M4`、两份 `1206` 计划与 `2026-12-21` 全链路审计修复总纲（Wave 1–4）已完结；
  - Run: `git grep -n -E "RK3288_CONSTRAINTS|RK3288_OPTIMIZATION" -- .`
  - Expected: 生成精确命中清单（含脚本、单测、C++ 注释、`auth-model.md` 与文档）。
- [x] **Step 2: 更新单测预期并观察未改名/未改脚本前变红（RED）**
  - 先更新 `tests/scripts/docs-sync-audit-gate.test.js` 与 `tests/scripts/docs-sync-audit.test.js` 中的新文件名断言，运行 `node --test tests/scripts/docs-sync-audit.test.js tests/scripts/docs-sync-audit-gate.test.js` 观察 FAIL。
- [x] **Step 3: 原子重命名与全消费方同步（GREEN）**
  - 执行 `git mv` 将两份全大写参考文件改名为 `rk3288-constraints.md` 与 `rk3288-optimization.md`；
  - 同步改写 `scripts/docs-sync-audit.js`（约束文件检测与内容告警）、`scripts/lib/docs-audit/markdown-links.js`（L250 裸名解析映射为 `rk3288-constraints.md`）、`docs/security/auth-model.md`（仅改路径引用）、源码注释及全仓 `.md` 引用，更新两份文档 `as_of`。
- [x] **Step 4: 验证全绿、刷新图谱与提交草案（PASS）**
  - Run:
    - `git grep -n -E "RK3288_CONSTRAINTS|RK3288_OPTIMIZATION" -- .`（除历史 `CHANGELOG.md`、`tests/reports/` 与历史审计原文外，活树与 `scripts/`/`tests/`/`src/`/`docs/` **0 命中**）；
    - `node --test tests/scripts/docs-sync-audit.test.js tests/scripts/docs-sync-audit-gate.test.js tests/scripts/docs-sync-audit-selfcheck.test.js`；
    - `node scripts/docs-sync-audit.js`（`high=0, medium=0`）；
    - `graphify update .`、`git diff --check`。
  - 输出提交草案：`docs(governance): 规范化硬件约束与优化文档为 kebab-case 并同步审计器`。

---

### Task G4-2: 拆解 `docs/windows-web-spa/` 归位职责目录（原子联动契约与 Web 单测 + 收尾归档本计划）

**Files (Allowlist):**
- Move (`git mv`):
  - `docs/windows-web-spa/openapi.yaml`、`docs/windows-web-spa/config.schema.json` → 迁入 `docs/api/`（保持原文件名 `openapi.yaml`、`config.schema.json`）
  - `docs/windows-web-spa/architecture.md` → 迁入 `docs/architecture/` 命名为 `web-spa-architecture.md`
  - `docs/windows-web-spa/feature_parity.md` → 迁入 `docs/designs/` 命名为 `web-spa-feature-parity.md`
  - 随后将本治理计划 `docs/plans/2026-12-06-docs-governance-consolidation-plan.md` 改标 `status=snapshot` 并移入 `docs/plans/archive/`
- Modify: `tests/scripts/config-contract.test.js`、`tests/scripts/openapi-mirror.test.js`、`scripts/testing/web-contract.cjs`、`web/scripts/models-contract.test.mjs`、`docs/security/auth-model.md`（L37 **仅纯路径同步，严禁改动安全条款**）、`.claude/agents/win.md`（L16）、`web/src/` 下 4 处源码注释（`ServerSettingsTab.tsx`、`AppStore.tsx`、`MainLayout.tsx`、`badge.ts`）、迁移后服务目录源码注释（`JsonEndpointHandlers.cpp`、`JsonSchemaValidator.cpp`、`WinConfig.h`、`WinConfig.cpp`、`WinJsonConfig.cpp` 对应文件）、`docs/DOC_STANDARD.md`（§2 放置表移除 `docs/windows-web-spa/` 并登记 `docs/api/`、`docs/specs/archive/` 与 `docs/tooling/`）、`docs/index.md`、`AGENTS.md`、`DEVELOP.md`、`README.md` 及全仓 `.md`（含助手 Phase 1 文档中对 `openapi.yaml` 的路径引用）

**Interfaces:**
- Consumes: `Task G4-1` 完成状态
- Produces: 彻底消除 `docs/windows-web-spa/` 子系统特例目录；全部契约与 Web 单测指向 `docs/api/` 真实契约文件且全绿。

- [x] **Step 1: 全仓引用盘点并先行观察旧路径失效（RED）**
  - Run: `git grep -n "windows-web-spa" -- .`
  - Expected: 确认完整命中列表（对照 Allowlist 核查是否有演进期间新增引用）。
- [x] **Step 2: 原子拆迁 `docs/windows-web-spa/` 与同步全部消费方（GREEN）**
  - 新建 `docs/api/` 并 `git mv` 上述 4 份文件（清空并删除 `docs/windows-web-spa/` 目录）；
  - 同步更新 `tests/scripts/config-contract.test.js`、`tests/scripts/openapi-mirror.test.js`、`scripts/testing/web-contract.cjs`、`web/scripts/models-contract.test.mjs`、`docs/security/auth-model.md`（仅改 L37 路径，核查 `git diff docs/security/auth-model.md`）、`.claude/agents/win.md`、`web/src/` 4 处注释、服务端 C++ 注释、`docs/DOC_STANDARD.md`、`docs/index.md` 与其余 `.md` 相对路径；
  - 将本治理计划自身改标 `status=snapshot` 并 `git mv` 入 `docs/plans/archive/`，同步更新 `docs/index.md` 的计划位置。
- [x] **Step 3: 跨端门禁总验收、刷新图谱与提交草案（PASS）**
  - Run（WSL/Linux）:
    - `git grep -n "windows-web-spa" -- .`（除 `CHANGELOG.md` 历史记录、`tests/reports/` 与历史审计原文外，活树与源码/脚本/测试 **0 命中**）；
    - `node --test tests/scripts/config-contract.test.js tests/scripts/openapi-mirror.test.js tests/scripts/docs-sync-audit*.test.js tests/scripts/security-policy-audit.test.js`；
    - `node scripts/docs-sync-audit.js`（含链接全检，`high=0, medium=0, refpath=0`）；
    - `graphify update .`、`git diff --check`。
  - Run（**Windows PowerShell**）: `pnpm -C web test`（确保 `web/scripts/models-contract.test.mjs` 与全量 Vitest PASS）。
  - 输出提交草案：`docs(governance): 拆解 windows-web-spa 归位职责目录并同步契约单测`。

---

## 6. 交付自检 Checklist

- **阶段一（`M2-3b` 后）收口**：
  - [x] `Task G1-1`、`G2-1`、`G2-2`、`G3-1` 全部完成且 `docs/plans/` 根仅保留活跃演进计划；
  - [x] 阶段一零业务源码、`M4` Allowlist、两份 `1206` 计划与 `auth-model.md` 修改；
  - [x] `version-freshness.js` 已支持 `DOCSYNC_DOC` `as_of=` 且单测全绿，`docs-sync-audit` 达到 `high=0, medium=0, refpath=0`。
- **阶段二（全演进线落地后）收口**：
  - [x] `Task G4-1` 与 `G4-2` 完成，活树 `RK3288_CONSTRAINTS` / `RK3288_OPTIMIZATION` / `windows-web-spa` **0 命中**；
  - [x] Node 全套契约/审计单测 + Windows PowerShell `pnpm -C web test` + `docs-sync-audit` + `graphify update .` 全绿；
  - [x] 本治理计划自身已标 `snapshot` 并归入 `docs/plans/archive/`。

> **2026-12-28 Wave G4 验收实测记录**：
> - 活树源码、脚本、测试与契约路径中旧名 0 命中；旧名仅保留在 `CHANGELOG.md` 历史条目、历史审计原文、归档快照及治理设计/计划的迁移对照叙述中（非活链接）。
> - Node 契约与文档审计 6 个测试文件 113/113 通过；Windows PowerShell `pnpm -C web test` 20 个测试文件 / 220 tests 通过。
> - 全量 `node scripts/docs-sync-audit.js`：退出码 0，`high=0, medium=0, refpath=0`；最终 `low=45` 为既有 `version` 36 条、`asof` 2 条（含保留 `as_of=2026-12-21` 的 `docs/security/auth-model.md` 仅路径同步 1 条）与受限网络导致的外部链接不可验证 7 条（另一次运行外部链接不可验证 65 条，随网络波动）。
> - `graphify update .` 退出码 0（18665 nodes / 44235 edges / 1216 communities）；`git diff --check` 无错误。
> - `docs/security/auth-model.md` 累计 diff 仅含两处路径字符串（`docs/api/config.schema.json` 与 `docs/rk3288-constraints.md`），未改动任何安全条款。
