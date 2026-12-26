<!-- DOCSYNC_DOC
type=plan
status=living
as_of=2026-12-21
-->

# 全链路审计修复 Wave 3 实施计划：Web 与 Android UI/UX 重做（面向弱执行模型 SOP 版）

> **For agentic workers:** REQUIRED SUB-SKILL: Use `superpowers:subagent-driven-development` (recommended, 每卡独立子代理实施 + 独立审校) or `superpowers:executing-plans` 按复选框（`- [ ]` → `- [x]`）逐卡推进。本手册兼容较弱执行模型 **`deepseekv4.1flash1017`**；开工前须先完整阅读 [项目 AI 助手协作指南](../../AGENTS.md)、[全链路审计修复总纲](../specs/2026-12-21-audit-remediation-design.md) §5.3 与本卡 Allowlist 全部已存在文件。
>
> **Goal:** 修复真实浏览器复现的 Web 启动页明暗主题对比度崩坏、侧栏折叠逐字换行、助手表单非法输入静默归零与缺防连点问题，并完成两套 Android 1920×1080 横屏锁定/解锁界面的 `Theme.VfAssistant` 视觉与交互重做，建立计算样式与布局资源回归契约。
>
> **Architecture:** Web 侧全部由 Ant Design `theme.useToken()` 驱动配色、受控 `collapsed` 状态驱动侧栏、`AssistantApi` 补齐契约单测并用 Cypress 断言真实计算样式；Android 侧新增轻量 `Theme.VfAssistant`（派生自深色 AppCompat NoActionBar，仅绑定两个助手 Activity）与配套资源文件，**严格保留既有源码守卫 View ID 与调用边界**。
>
> **Tech Stack:** React 18 / TypeScript / Ant Design / Vite / Vitest / Cypress（**仅 Windows PowerShell `pnpm 10.33.0`**）；Android XML / Java 11（Gradle Wrapper 9.0 `--no-daemon`，CI Java 21）。
>
> **Spec:** [全链路审计修复总纲](../specs/2026-12-21-audit-remediation-design.md)（前置：[Wave 2 守护与服务管理](2026-12-21-audit-remediation-wave2-plan.md)；下一波：[Wave 4 缺口接线与验收收口](2026-12-21-audit-remediation-wave4-plan.md)）。

---

## 0. 执行前置门禁与弱模型硬护栏

1. **跨波前置核验（开工前必做）**：启动前确认 Wave 1–2 已合入，并用 `read_file` 重新核对 `web/src/app/ui/MainLayout.tsx`（已含 Wave 2 `#/service` 菜单项）与 `src/java/com/example/rk3288_opencv/assistant/ui/AssistantLockActivity.java`、`AssistantHomeActivity.java`（已含 Wave 1 `AssistantLockController` 接线），以最新源码为准避免覆盖前波改动。
2. **单卡 Allowlist 死锁 + RED → GREEN + 两击熔断**：每次只做 1 张卡；先红后绿；同错连续 2 次未解决即停止上报。
3. **宿主环境铁律**：
   - Web 全部命令（`lint`/`test`/`build`/`bundle:check`/Cypress）必须在 **Windows PowerShell（`pnpm 10.33.0`）** 执行，严禁在 WSL 跑 `pnpm install`；
   - Gradle 始终 `--no-daemon`，单测加 `-PRK_SKIP_OPENCV=true`。
4. **现场与 Git 红线**：保留 `M CLAUDE.md` 不动；严禁 `git add -A`、`--no-verify`、`--amend`、`reset --hard`；每卡只出提交草案待确认；绝不把未连真机的截图验收写成已通过。
5. **文档门禁防错**：仓库 `.md` 严禁 `file://`、本机绝对路径或全角字符；未建新文件反引号内仅写裸文件名。

---

## 1. Global Constraints（Wave 3 全局红线）

- **不引入重型 UI 依赖**：Web 仅使用既有 Ant Design / `@ant-design/icons`；Android 仅使用既有 AppCompat 与 XML 资源/drawable。
- **首屏预算红线**：`pnpm -C web bundle:check` 首屏 eager JS 保持 `<= 700 KB`。
- **Android 源码守卫不可破坏**：重做布局与 `AssistantLockActivity.java` 必须保留 `tests/unit/java/com/example/rk3288_opencv/assistant/ui/AssistantUiPresenterTest.java` 与 `AssistantExitKioskReceiverTest.java` 守卫的关键 View ID 与调用边界（`btn_face_unlock`、`btn_pin_regular`、`btn_pin_emergency`、`et_pin`、`buildLockUiState`，且锁屏 Activity 严禁出现 `buildUnlockedCards` 或 `listTodos(`）。
- **2A 未接线前诚实禁用态**：在 Wave 4 `Task W4-1` 落地前，锁定态人脸解锁按钮必须保持禁用并显示「人脸解锁（待接入）」，严禁文案误导。
- **Theme 作用域隔离**：`Theme.VfAssistant` 仅绑定 `AssistantLockActivity` 与 `AssistantHomeActivity`，绝不改动 `MainActivity` 或全局应用主题。

---

## 2. Review Focus（5 类最高危失守边界，对应任务卡钉死）

1. **浅色主题下 `SplashPage` 错误态仍出现深色背景配黑字导致不可读** → 钉死于 **`Task W3-1` 与 `Task W3-3`**：单测与 Cypress 分别覆盖明/暗双主题的 loading 与 error 态，用真实计算样式计算文字/背景亮度对比度（目标 WCAG AA `>= 4.5:1`）。
2. **侧栏收起后品牌标题逐字竖排换行，或「桌面助手」与「概览」图标重复** → 钉死于 **`Task W3-1` 与 `Task W3-3`**：断言 `collapsedWidth={64}`、收起时品牌文字不可见改为居中图标、品牌区高度不异常膨胀，`home`/`assistant`/`service` 图标互不相同。
3. **策略表单输入非数字（如 `"abc"`）或空串时 `Number(...) || 0` 静默发 `0` 关闭自动回锁/归零人脸阈值，或 PIN 被 `.trim()` 改写** → 钉死于 **`Task W3-2`**：单测验证非法值/越界值阻止提交并呈现字段错误、PIN 含首尾空格原样提交且长度 `<6` 被拒。
4. **Cypress 重试测试因耦合 React `StrictMode` 双挂载导致假绿/抖动，或 `AssistantApi` URL/头未被真实断言** → 钉死于 **`Task W3-2` 与 `Task W3-3`**：新增 `AssistantApi.test.ts` 断言真实 URL/方法/`Authorization` 头/单次调用，重写 Cypress 重试断言脱离双挂载计数假设。
5. **Android 解锁态每秒刷新整表重建待办、重复写入天气/节假日造成视觉抖动，或重做布局打碎 `AssistantUiPresenterTest`** → 钉死于 **`Task W3-4`**：新增渲染节流与去重单测，全量跑通 `:app:testDebugUnitTest :app:lintDebug`。

---

## 3. 文件结构与 Wave 3 任务 DAG

```mermaid
flowchart TD
    PRE["前置: Wave 2 已合入并核验源码"] --> W3_1["W3-1: SplashPage Token对比度与 MainLayout 受控折叠"]
    PRE --> W3_2["W3-2: 助手管理表单严格校验/防连点/Token清除/API单测"]
    W3_1 --> W3_3["W3-3: Cypress 计算样式对比度/折叠断言与 webroot 构建"]
    W3_2 --> W3_3
    PRE --> W3_4["W3-4: Android Theme.VfAssistant 与 1920x1080 双态重做 (可并行)"]
```

---

## 4. Wave 3 原子任务卡

### Task W3-1: Web `SplashPage` 明暗主题 Token 对比度修复与 `MainLayout` 受控折叠重做

**Covers:** `W-01`、`W-02`

**Files (Allowlist):**
- Create: 在 `web/src/app/pages/__tests__/` 下新建 `SplashPage.test.tsx`
- Modify: `web/src/app/pages/SplashPage.tsx`、`web/src/app/ui/MainLayout.tsx`、`web/src/app/ui/__tests__/MainLayout.test.tsx`

**Interfaces:**
- Consumes: Ant Design `theme.useToken()`、`MainLayout` 既有 `home`/`preview`/`faces`/`persons`/`assistant`/`service`/`settings` 导航项（含 Wave 2 图标）
- Produces:
  - `SplashPage` 全部背景渐变、标题、正文、状态文字与 `Result` 组件均使用 `token`（`colorBgLayout`/`colorPrimaryBg`/`colorText`/`colorTextSecondary`），明暗主题各自自适应；
  - `MainLayout` 受控 `const [collapsed, setCollapsed] = useState(false)` + `<Sider collapsible collapsed={collapsed} onCollapse={setCollapsed} collapsedWidth={64}>`；收起时隐藏品牌标题/副标题文字改为居中紧凑图标（配 `aria-label` 与 `Tooltip`）；「桌面助手」改为独立图标 `DesktopOutlined`（与概览 `AppstoreOutlined` 和服务管理 `CloudServerOutlined` 互不重复）。

- [x] **Step 1: 写失败测试（RED）**
  - `SplashPage.test.tsx`：在 `theme.defaultAlgorithm`（浅色）与 `theme.darkAlgorithm`（深色）下渲染 loading/error 态，断言不再硬编码 `#0b1220` 与固定白色文字 `rgba(255,255,255,0.92)`；
  - `MainLayout.test.tsx`：断言点击折叠按钮后品牌标题/副标题不再渲染、`collapsedWidth` 为 `64`、且 `home`/`assistant`/`service` 三个菜单项使用不同图标类名。
- [x] **Step 2: 运行测试确认变红（FAIL）**
  - Run（**Windows PowerShell**）：`pnpm -C web test`
- [x] **Step 3: 最小实现 `SplashPage.tsx` 与 `MainLayout.tsx`（GREEN）**
  - 按 Interfaces 改写两文件，保持既有路由跳转、徽标与 `DegradedBanner` 接线不变。
- [x] **Step 4: 验证全绿与提交草案（PASS）**
  - Run（**Windows PowerShell**）：`pnpm -C web lint && pnpm -C web test`
  - 输出提交草案：`fix(web): 使用主题 token 修复启动页对比度并重构侧栏受控折叠`。

---

### Task W3-2: Web 助手管理面板严格校验、防连点、Token 明文清除与 `AssistantApi` 契约单测

**Covers:** `W-03`、`W-05`、`W-06`、`W-07`（API 契约单测）

**Files (Allowlist):**
- Create: 在 `web/src/app/pages/__tests__/` 下新建 `AssistantApi.test.ts`
- Modify: `web/src/app/pages/AssistantPolicyPanel.tsx`、`web/src/app/pages/AssistantTodosPanel.tsx`、`web/src/app/pages/AssistantTokensPanel.tsx`、`web/src/app/pages/AssistantApi.ts`、`web/src/app/i18n/zh-CN.ts`、`web/src/app/i18n/en-US.ts`、`web/src/app/pages/__tests__/AssistantPage.test.tsx`

**Interfaces:**
- Consumes: `AssistantApi.ts` 既有导出函数
- Produces:
  - 策略表单严格校验：`autoLockIdleSec` 必须为 `1–86400` 整数，`faceLockThreshold` 必须为 `0–1` 有限浮点数；非法或空值时阻止请求并显示字段级错误提示（彻底移除 `Number(...) || 0`）；
  - 全部写操作（保存策略、更新 PIN、增删改待办、签发/吊销 Token）带 `busy` 状态禁用按钮防连点；
  - 待办删除失败改用独立 i18n key `assistant.todos.deleteFail`（中英双语同步新增）；
  - PIN 提交**严禁 `.trim()`**，校验字节长度 `6 <= len <= 64`；
  - Token 签发后的明文展示区提供显式「清除」按钮，并在刷新 Token 列表或组件卸载时自动清空明文状态。

- [x] **Step 1: 写失败测试（RED）**
  - `AssistantPage.test.tsx`：
    - `rejectsInvalidPolicyInputsWithoutSubmittingZero`（输入 `"abc"`、`""`、`0`、`86401`、阈值 `1.5` 均不发请求且显示字段错误）；
    - `preventsDuplicateSubmitWhileBusy`（mock 慢 Promise 连点两次仅发 1 次请求）；
    - `todoDeleteErrorUsesDeleteFailKey`（删除失败展示 `assistant.todos.deleteFail` 文案）；
    - `pinSubmitPreservesWhitespaceAndValidatesLength`（`" 123456 "` 原样发送；`"12345"` 被拒）；
    - `issuedTokenPlaintextClearedOnRefreshAndManualClear`；
  - `AssistantApi.test.ts`：stub `fetch` 校验每个助手 API 方法的精确 URL、HTTP method、`Authorization: Bearer ...` 请求头与单次调用行为。
- [x] **Step 2: 运行测试确认变红（FAIL）**
  - Run（**Windows PowerShell**）：`pnpm -C web test`
- [x] **Step 3: 最小实现（GREEN）**
  - 逐文件更新 3 个面板、`zh-CN.ts` 与 `en-US.ts`（确保中英键集合完全对称，通过 `i18n.test.ts`）。
- [x] **Step 4: 验证全绿与提交草案（PASS）**
  - Run（**Windows PowerShell**）：`pnpm -C web lint && pnpm -C web test`
  - 输出提交草案：`fix(web): 强化助手表单校验与防连点并补齐 AssistantApi 契约单测`。

---

### Task W3-3: Web Cypress 计算样式/对比度/折叠宽度断言与 `webroot` 构建验证

**Covers:** `W-01`、`W-02`、`W-07`（Cypress 重试用例去耦合）、`D-06`（真实浏览器视觉验证）

**Files (Allowlist):**
- Modify: `web/cypress/e2e/app.cy.ts`、`web/cypress/e2e/assistant.cy.ts`、`src/service/app/webroot/`（Windows PowerShell `pnpm -C web build` 生成物）

**Interfaces:**
- Consumes: `Task W3-1` 与 `Task W3-2` 的 UI 行为
- Produces: 可在真实浏览器验证明暗主题对比度、侧栏 64px 折叠不换行及无 `StrictMode` 脆弱耦合的 Cypress 用例，以及更新后的生产 `webroot/`。

- [x] **Step 1: 编写/调整 Cypress 断言（RED）**
  - 在 `web/cypress/e2e/app.cy.ts` 新增：
    - 浅色与深色主题下 `SplashPage` loading 态与 error 态 `Result` 标题/正文与背景的 WCAG 相对亮度对比度计算断言（`>= 4.5`）；
    - `MainLayout` 折叠后断言 `aside` 宽度约 `64px`、品牌容器无文字溢出/异常换行。
  - 在 `web/cypress/e2e/assistant.cy.ts` 消除重试断言对 React `StrictMode` 双挂载次数的耦合，改为基于交互触发后请求语义判定。
- [x] **Step 2: 运行构建与 E2E（GREEN / PASS）**
  - Run（**Windows PowerShell `pnpm 10.33.0`**）：`pnpm -C web lint && pnpm -C web test && pnpm -C web build && pnpm -C web bundle:check`（确认首屏 eager `<= 700 KB`）
  - Run（**Windows PowerShell**）：运行 Cypress 全量 E2E（记录真实通过/失败/跳过数，非阻断项如实汇报）
  - 核对 `git diff --stat -- src/service/app/webroot/`，仅随本次前端变更更新。
  - 输出提交草案：`test(web): 补充启动页对比度与侧栏折叠 Cypress 断言并更新 webroot`。

---

### Task W3-4: Android `Theme.VfAssistant` 资源体系与锁定/解锁双态 1920×1080 横屏 UI 重做

**Covers:** `A-12`、`E-01`（UI 禁用态）

**Files (Allowlist):**
- Create: 在 `app/src/main/res/values/` 下新建 `colors.xml`、`dimens.xml`、`styles.xml`，在 `app/src/main/res/drawable/` 下新建卡片与主/次/危险按钮圆角背景 drawable（如 `bg_assistant_card.xml`、`bg_assistant_btn_primary.xml`、`bg_assistant_btn_secondary.xml`、`bg_assistant_btn_danger.xml`）
- Modify: `app/src/main/AndroidManifest.xml`（**仅**为 `AssistantLockActivity` 与 `AssistantHomeActivity` 添加 `android:theme="@style/Theme.VfAssistant"`，严禁改 receiver/service/权限）、`app/src/main/res/values/strings.xml`、`app/src/main/res/layout/activity_assistant_lock.xml`、`app/src/main/res/layout/activity_assistant_home.xml`、`src/java/com/example/rk3288_opencv/assistant/ui/AssistantLockActivity.java`、`src/java/com/example/rk3288_opencv/assistant/ui/AssistantHomeActivity.java`、`src/java/com/example/rk3288_opencv/assistant/ui/AssistantUiPresenter.java`、`tests/unit/java/com/example/rk3288_opencv/assistant/ui/AssistantUiPresenterTest.java`、`docs/guides/rk3288-device-acceptance.md`（追加明暗/校准双态逐屏截图检查项）

**Interfaces:**
- Consumes: Wave 1 的 `AssistantLockController`、既有 `AssistantUiPresenter`
- Produces:
  - 仅绑定两个助手 Activity 的深色 `Theme.VfAssistant`（32dp 外边距、12/16dp 间距、触控按钮高度 `>= 64dp`）；
  - **锁定态**：左时间与状态卡 + 右今日黄历卡 + 统一空态天气/节假日卡；未校准时仅展示一条统一主提示「时间待校准 · 黄历暂停翻日」（保留必要 View ID 避免四处重复）；底部解锁面板保留 `btn_face_unlock`（2A 未接线时禁用并写「人脸解锁（待接入）」）、`et_pin`（`textPassword|textNoSuggestions`、`maxLength="64"`、`maxLines="1"`、`imeOptions="actionDone|flagNoExtractUi"`）、`btn_pin_regular`、`btn_pin_emergency` 与结果提示；
  - **解锁态**：左栏卡片流（修复 `A-12` 消除天气/节假日同时写入 brief 与 extension 重复）+ 右栏待办卡片（可见编辑/删除按钮 + 底部新增行；不再每秒整表重建待办或重算黄历）+ 底栏主次分区（一键锁屏为主按钮；「切后台/原桌面」使用明确 `Intent.ACTION_MAIN` + `CATEGORY_HOME`；同步状态改为徽标/详情而非仅 Toast）。

- [x] **Step 1: 写失败测试（RED）**
  - 在 `AssistantUiPresenterTest.java` 补充：
    - `unlockedCardProjectionDoesNotDuplicateWeatherOrHolidayInExtensions`；
    - `lockActivityKeepsGuardedIdsAndNoUnlockedCalls`（继续严格守护 `btn_face_unlock`、`btn_pin_regular`、`btn_pin_emergency`、`buildLockUiState` 且不含 `buildUnlockedCards`/`listTodos(`）；
    - `homeActivityUsesExplicitHomeIntentAndDiffsTodoRender`（验证仅在待办列表变更时重建子视图，仅在跨分钟/日期或状态变化时重算黄历）；
    - 布局 XML 静态断言：`activity_assistant_lock.xml` 中 `et_pin` 保留密文单行与 `flagNoExtractUi`、无硬编码字号/重复主提示。
- [x] **Step 2: 运行测试确认变红（FAIL）**
  - Run: `./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest --tests "com.example.rk3288_opencv.assistant.ui.AssistantUiPresenterTest"`
- [x] **Step 3: 创建资源体系并重做两套布局与渲染逻辑（GREEN）**
  - 创建 `colors.xml`/`dimens.xml`/`styles.xml` 与按钮/卡片 drawable；全量抽取硬编码文案进 `strings.xml`；仅在 `AndroidManifest.xml` 中给两个 Activity 绑定 `Theme.VfAssistant`；更新 `AssistantLockActivity.java`、`AssistantHomeActivity.java`、`AssistantUiPresenter.java`；在 `docs/guides/rk3288-device-acceptance.md` 登记双态明暗/校准逐屏截图检查表（暂标待真机验收）。
- [x] **Step 4: 验证全绿与提交草案（PASS）**
  - Run: `./gradlew --no-daemon -PRK_SKIP_OPENCV=true :app:testDebugUnitTest :app:lintDebug` 与 `node --test tests/scripts/android-boundary-contract.test.js`
  - 输出提交草案：`feat(android): 新增 Theme.VfAssistant 并重做 1920x1080 锁定/解锁双态界面`。

---

## 5. Wave 3 交付自检 Checklist

- [ ] `Task W3-1` 至 `W3-4` 全部完成，零触碰 `CLAUDE.md`、`src/cpp/` 与非助手 Activity 主题；
- [ ] Windows PowerShell `pnpm 10.33.0` 跑通 `lint`/`test`/`build`/`bundle:check`（首屏 `<= 700 KB`）与 Cypress；
- [ ] Gradle `:app:testDebugUnitTest :app:lintDebug` 与 `android-boundary-contract.test.js` 全绿；
- [ ] `node scripts/docs-sync-audit.js --skip-links` 保持 `high=0, medium=0`；
- [ ] 诚实声明：Android 双态真实屏幕截图验收需待在线 RK3288（归属 Wave 4 `Task W4-4`）。
