<!-- DOCSYNC_DOC
type=plan
status=living
as_of=2026-12-21
-->

# 全链路审计修复 Wave 2 实施计划：Windows 守护进程与 Web 服务管理（面向弱执行模型 SOP 版）

> **For agentic workers:** REQUIRED SUB-SKILL: Use `superpowers:subagent-driven-development` (recommended, 每卡独立子代理实施 + 独立审校) or `superpowers:executing-plans` 按复选框（`- [ ]` → `- [x]`）逐卡推进。本手册兼容较弱执行模型 **`deepseekv4.1flash1017`**；开工前须先完整阅读 [项目 AI 助手协作指南](../../AGENTS.md)、[全链路审计修复总纲](../specs/2026-12-21-audit-remediation-design.md) §5.2 与本卡 Allowlist 全部已存在文件。
>
> **Goal:** 按已拍板的 **选项 A** 新增 Windows 专属本地守护进程 `vf_service_guard.exe`（支持 `--portable`/`--data-dir` 零残留隔离、Job Object 防孤儿、具名退出事件优雅停止与不泄露持久 Token 的安全内嵌管理页），在共享服务中补齐 `/api/v1/service/*`（Linux 优雅降级 `503 service_guard_unavailable`），并在 Web SPA 新增懒加载 `#/service` 服务管理页，为后续 [绿色便携包计划](2026-12-06-portable-bundle-plan.md) 提供统一 Windows 守护底座。
>
> **Architecture:** `vf_service_guard.exe` 仅编入 `cmake/windows.cmake`，与 `win_local_service.exe` 同目录部署，通过 `127.0.0.1` 回环 HTTP 提供受持久 `X-VF-Guard-Token`（API）与内存短期会话 Token（内嵌页 `GET /`）保护的控制面；共享服务新增 `ServiceGuardClient`（非 Windows 返回 503）；Web SPA 经懒加载 `#/service` 路由消费 Admin `/api/v1/service/*` API。
>
> **Tech Stack:** C++17（MSVC VS2022 x64 `/MT`、Win32 Job Object/Named Event/ACL、GCC 13 Linux 兼容编译）、CMake ≥ 3.21、React/TypeScript/Ant Design/Vite/Vitest/Cypress（**仅 Windows PowerShell `pnpm 10.33.0`**）。
>
> **Spec:** [全链路审计修复总纲](../specs/2026-12-21-audit-remediation-design.md)（前置：[Wave 1 运行时与安全基线](2026-12-21-audit-remediation-wave1-plan.md)；衔接：[绿色便携包计划](2026-12-06-portable-bundle-plan.md)）。

---

## 0. 执行前置门禁与弱模型硬护栏

1. **跨波前置核验（开工前必做）**：启动 `Task W2-1` 前必须确认 [Wave 1 计划](2026-12-21-audit-remediation-wave1-plan.md) 已合入，并用 `git log` / `read_file` 重新核对 `src/service/app/win_local_service_main.cpp`、`src/service/include/vf_service/EndpointRegistry.h`、`src/service/include/vf_service/HttpFacesServer.h` 与 `web/src/app/ui/MainLayout.tsx` 的实际签名，**若与本卡预期签名有差异，以最新源码为准调整并先汇报**。
2. **单卡 Allowlist 死锁 + RED → GREEN + 两击熔断**：每次只执行 1 张卡；先看真实失败（RED）再最小实现（GREEN）；同错连续 2 次未解决即熔断停手并原样上报。
3. **宿主环境铁律**：
   - Web 命令（`install`/`lint`/`test`/`build`/`bundle:check`/Cypress）必须在 **Windows PowerShell（`pnpm 10.33.0`）** 执行，严禁在 WSL 跑 `pnpm install`；
   - WSL 构建 Linux 服务前必先 `export PATH=/usr/bin:/bin:/usr/sbin:/sbin`；
   - VS2022 构建与 CTest 必带 `--config Release` / `-C Release`。
4. **现场与 Git 红线**：保留 `M CLAUDE.md` 不动；严禁 `git add -A`、`--no-verify`、`--amend`、`reset --hard`；每卡仅出提交草案待确认；绝不在日志/HTML/测试输出中打印持久 `X-VF-Guard-Token` 或 Admin Bearer Token。
5. **文档门禁防错**：仓库 `.md` 严禁 `file://`、本机绝对路径或全角字符；未建新文件反引号内仅写裸文件名。

---

## 1. Global Constraints（Wave 2 全局红线）

- **选项 A 平台边界**：`vf_service_guard.exe` 为 **Windows 专属 C++ 目标**，仅加入 `cmake/windows.cmake`；Linux `linux_local_service` 对 `/api/v1/service/*` 必须经平台编译隔离/空守护配置返回 `503 service_guard_unavailable`，绝不打断 Linux 构建与 `linux_service_smoke`。
- **便携零残留红线**：`vf_service_guard.exe` 从第一天起必须支持 `--portable` 与 `--data-dir <path>`；便携模式下持久 token 与守护日志全部收口到 `<dataDir>/guard/`，严禁写入宿主机 `%LOCALAPPDATA%`；非便携模式下落 `%LOCALAPPDATA%` 私有目录并收紧 ACL。
- **内嵌页不泄露主 Token**：`GET /` 内嵌极简管理页**绝不回显磁盘持久 `X-VF-Guard-Token`**；改用进程内存短期会话 token（或启动时控制台打印一次性回环会话链接换取），响应强制带 `Cache-Control: no-store`、`X-Frame-Options: DENY` 与 `Content-Security-Policy: frame-ancestors 'none'`。
- **Windows 优雅停止机制**：子进程以 `CREATE_NEW_PROCESS_GROUP` 启动，无 shell 拼接、固定拉起同目录 `win_local_service.exe`；采用 Win32 具名退出事件（Named Event）或专用内部关闭通道触发 `win_local_service.exe` 置退出标志收尾，超时后再 `TerminateProcess`。
- **RAII 与首屏预算门禁**：若守护源码放在 `src/service/`，须复用 `SocketGuard` 并对 `HANDLE`/Job Object 做 RAII 包装，确保 `python3 scripts/check-raii-violations.py` 维持 0 违规；Web 新增 `#/service` 必须懒加载，确保 `pnpm -C web bundle:check` 首屏 eager JS `<= 700 KB`。

---

## 2. Review Focus（5 类最高危失守边界，对应任务卡钉死）

1. **便携模式下 `vf_service_guard.exe` 仍向宿主机 `%LOCALAPPDATA%` 写入 token/日志，破坏便携包 B2 零残留** → 钉死于 **`Task W2-1`**：单测注入自定义 `--data-dir` 与伪造 `%LOCALAPPDATA%` 环境变量，断言所有写入均落在 `<dataDir>/guard/` 且伪造 `%LOCALAPPDATA%` 目录为空。
2. **未授权本机进程请求 `GET /` 内嵌页直接抓走持久 `X-VF-Guard-Token`，或跨站网页通过 POST 控制引擎启停** → 钉死于 **`Task W2-2`**：断言 `GET /` 响应体不含磁盘持久 token 原文、携带 `no-store`/`DENY`/`frame-ancestors 'none'`；无 token、错误 token 及跨站 `Origin`/`Sec-Fetch-Site: cross-site` 调用控制 API 均被拒绝（`401`/`403`）。
3. **守护退出留孤儿 `win_local_service.exe`，或人工点击 Stop 后退避循环把引擎又拉起来** → 钉死于 **`Task W2-1`**：桩子进程单测验证 Job Object `KILL_ON_JOB_CLOSE` 绑定成功、异常退出按 1s→2s→5s→10s→30s 退避重启、人工 Stop 触发具名退出事件且不再自动重启。
4. **共享服务新增 `/api/v1/service/*` 后破坏 WSL `linux_local_service` 编译或让非 Admin（L0/L1）调用启停接口** → 钉死于 **`Task W2-3`**：L0/L1 请求 `/api/v1/service/*` 必返回 `403`；WSL 必跑 `linux_local_service` 编译与 `linux_service_smoke` 并断言 `/api/v1/service/status` 返回 `503 service_guard_unavailable`。
5. **`#/service` 页被静态导入打爆 700KB 首屏预算，或停止/重启操作无二次确认导致误停机** → 钉死于 **`Task W2-4`**：`pnpm -C web bundle:check` 校验首屏 `<= 700 KB`；Vitest 与 Cypress 断言 Stop/Restart 必须弹窗二次确认后才发请求。

---

## 3. 文件结构与 Wave 2 任务 DAG

```mermaid
flowchart TD
    PRE["前置: Wave 1 已合入并核验签名"] --> W2_1["W2-1: vf_service_guard 进程托管/便携隔离/具名事件优雅停止"]
    W2_1 --> W2_2["W2-2: 守护回环控制 API 与安全内嵌管理页"]
    W2_2 --> W2_3["W2-3: 共享服务 /api/v1/service/* + Linux 503 + OpenAPI"]
    W2_3 --> W2_4["W2-4: Web 懒加载 #/service 服务管理页与 Cypress E2E"]
```

---

## 4. Wave 2 原子任务卡

### Task W2-1: Windows 专属守护进程 `vf_service_guard.exe` 进程托管、便携隔离与优雅停止

**Covers:** `W-04`（守护底座）、选项 A 便携隔离契约

**Files (Allowlist):**
- Create: 在 `src/service/guard/` 下新建 `ServiceGuardCore.h`、`ServiceGuardCore.cpp`、`vf_service_guard_main.cpp`，在 `tests/win/` 下新建 `test_service_guard.cpp`
- Modify: `src/service/app/win_local_service_main.cpp`（Windows `#ifdef _WIN32` 下监听可选 `--guard-stop-event <name>` 或内部具名退出事件，置 `g_running = false`）、`cmake/windows.cmake`（新增 `vf_service_guard` target 与将 `test_service_guard.cpp` 注册进 `win_unit_tests`；**严禁改动 `cmake/linux.cmake` 新增守护目标**）

**Interfaces:**
- Consumes: Win32 `CreateProcessW`、`CreateJobObjectW`、`CreateEventW`、`CreateMutexW`（均用 RAII `ScopedWinHandle` 包装）
- Produces:
  - `struct GuardConfig { std::filesystem::path exeDir; std::filesystem::path dataDir; bool portableMode = false; std::vector<std::string> engineArgs; std::uint16_t guardPort = 0; };`
  - `GuardPaths resolveGuardPaths(const GuardConfig& cfg)`（便携模式下 token/日志严格位于 `<dataDir>/guard/`；非便携模式落 `%LOCALAPPDATA%/vf_service/guard/` 并 `icacls` 收紧 ACL）；
  - `class ServiceGuardCore`：`startEngine()`、`stopEngine(timeoutMs)`（触发具名退出事件，超时再 `TerminateProcess`）、`restartEngine()`、`snapshot()`（PID、端口、版本、运行时长、最近退出原因、健康状态）、`tailLogs(maxLines)`；
  - 异常退出按单调时钟 `1s → 2s → 5s → 10s → 30s` 退避重启；人工 `stopEngine` 后标志抑制自动重启；单实例命名互斥量防多开。

- [x] **Step 1: 写失败测试（RED）**
  - 在 `tests/win/` 下新建 `test_service_guard.cpp` 写入核心用例：
    - `GuardPortableModeIsolatesTokenAndLogsUnderDataDir`（指定 `--data-dir` 并设伪造 `%LOCALAPPDATA%`，断言 token 与日志全在 `<dataDir>/guard/` 且伪造 `%LOCALAPPDATA%` 无任何新文件）；
    - `GuardBackoffScheduleMatchesSpec`（用假单调时钟验证 5 次异常退出依次返回 1s/2s/5s/10s/30s）；
    - `GuardManualStopSuppressesAutoRestartAndUsesNamedEvent`（桩子进程监听具名事件优雅退出后，断言退出码 0 且不自动重启）；
    - `GuardHardStopFallsBackToTerminateOnTimeout`（模拟忽略退出事件的桩子进程，超时后被终止并回收）。
- [x] **Step 2: 运行测试确认变红（FAIL）**
  - Run（Windows VS2022 Release）：`cmake --preset windows && cmake --build --preset windows --config Release --target win_unit_tests`
- [x] **Step 3: 最小实现 `ServiceGuardCore`、`vf_service_guard_main` 与具名停止事件监听（GREEN）**
  - 固定拉起同目录 `win_local_service.exe`（严禁 shell 拼接），创建 `CREATE_NEW_PROCESS_GROUP` 并挂入带 `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` 的 Job Object；
  - 重定向子进程 stdout/stderr 到受限滚动脱敏日志文件；全部 Win32 `HANDLE` 走 RAII 包装类。
- [x] **Step 4: 验证全绿与提交草案（PASS）**
  - Run（Windows VS2022 Release）：`cmake --build --preset windows --config Release --target vf_service_guard win_local_service win_unit_tests && ctest --preset windows -C Release -R "win_unit_tests" --output-on-failure && python3 scripts/check-raii-violations.py && python3 scripts/check-layer-deps.py`
  - 输出提交草案：`feat(windows): 新增支持便携隔离与优雅停止的 vf_service_guard 守护进程`。

---

### Task W2-2: 守护回环控制 HTTP API 与安全内嵌管理页

**Covers:** `W-04`（守护 HTTP 控制面）、内嵌页安全约束

**Files (Allowlist):**
- Create: 在 `src/service/guard/` 下新建 `ServiceGuardHttp.h`、`ServiceGuardHttp.cpp`
- Modify: `vf_service_guard_main.cpp`（启动回环 HTTP 服务；与 W2-1 串联）、`cmake/windows.cmake`、`test_service_guard.cpp`

**Interfaces:**
- Consumes: `ServiceGuardCore`（`Task W2-1`）、`vf_service::net::SocketGuard`、`HttpFacesServer` 中的常量时间比较与回环 Host/Origin 校验逻辑
- Produces:
  - 强制仅绑定 `127.0.0.1`（传入非回环地址直接启动失败）；
  - 控制 API（全量常量时间校验 `X-VF-Guard-Token`；写操作另校验 `Host`/`Origin`/`Sec-Fetch-Site`）：`GET /api/guard/status`、`POST /api/guard/engine/start`、`POST /api/guard/engine/stop`、`POST /api/guard/engine/restart`、`GET /api/guard/logs?tail=N`；
  - `GET /` 内嵌极简管理页：仅接受进程内存短期会话 token（启动时通过控制台打印一次性回环会话链接 `?session=<short>` 换取同源会话），**绝不在 HTML/JS 中嵌入磁盘持久 `X-VF-Guard-Token`**；响应强制带 `Cache-Control: no-store`、`X-Frame-Options: DENY`、`Content-Security-Policy: frame-ancestors 'none'`。

- [x] **Step 1: 写失败测试（RED）**
  - 在 `test_service_guard.cpp` 补充：
    - `GuardHttpRejectsNonLoopbackBind`；
    - `GuardHttpRejectsMissingOrInvalidTokenAndCrossSiteWrites`（`401` / `403`）；
    - `GuardHttpEmbeddedPageNeverLeaksPersistentTokenAndSetsSecurityHeaders`（校验 `GET /` 响应体不含磁盘持久 token 且存在 3 项安全头）；
    - `GuardHttpControlLifecycleWithStubEngine`（验证 status/start/stop/restart/logs 全通）。
- [x] **Step 2: 运行测试确认变红（FAIL）**
  - Run（Windows VS2022 Release）：`ctest --preset windows -C Release -R "win_unit_tests" --output-on-failure`
- [x] **Step 3: 最小实现 `ServiceGuardHttp` 并接入 `vf_service_guard_main`（GREEN）**
  - 全部 socket 复用 RAII `SocketGuard`，日志输出前做敏感字段脱敏，限制 `tail` 上限（如 `1000` 行）。
- [x] **Step 4: 验证全绿与提交草案（PASS）**
  - Run（Windows VS2022 Release）：`cmake --build --preset windows --config Release --target vf_service_guard win_unit_tests && ctest --preset windows -C Release -R "win_unit_tests" --output-on-failure && python3 scripts/check-raii-violations.py`
  - 输出提交草案：`feat(windows): 为 vf_service_guard 新增回环控制 API 与安全内嵌管理页`。

---

### Task W2-3: 共享服务 `/api/v1/service/*`、`ServiceGuardClient`、Linux 503 降级与 OpenAPI 同步

**Covers:** `W-04`（服务端管理 API）、`D-06`（Linux 编译与冒烟护栏）

**Files (Allowlist):**
- Create: 在 `src/service/include/vf_service/` 下新建 `ServiceGuardClient.h`、`ServiceManageHandlers.h`，在 `src/service/src/` 下新建 `ServiceGuardClient.cpp`、`ServiceManageHandlers.cpp`
- Modify: `src/service/include/vf_service/EndpointRegistry.h`、`src/service/include/vf_service/HttpFacesServer.h`、`src/service/src/HttpFacesServer.cpp`、`src/service/app/win_local_service_main.cpp`、`cmake/windows.cmake`、`cmake/linux.cmake`、`docs/windows-web-spa/openapi.yaml`、`docs/windows-web-spa/feature_parity.md`、`tests/win/test_http_faces_server.cpp`、`tests/scripts/linux_service_smoke.py`

**Interfaces:**
- Consumes: `EndpointRegistry`、`Task W2-2` 守护控制 HTTP 契约
- Produces:
  - `EndpointContext` 新增 `ServiceGuardClient* serviceGuardClient = nullptr;`；
  - `HttpFacesServer` 新增 `setServiceGuardClient(ServiceGuardClient*)`；
  - Admin 作用域路由（L0/L1 返回 `403`）：`GET /api/v1/service/status`、`POST /api/v1/service/start`、`POST /api/v1/service/stop`、`POST /api/v1/service/restart`；
  - Windows 连接守护失败或未配置，以及 **Linux 全部平台**均返回 `503` 错误码 `service_guard_unavailable`（绝不崩或挂起）。

- [x] **Step 1: 写失败测试（RED）**
  - `tests/win/test_http_faces_server.cpp`：
    - `ServiceManageEndpointsRequireAdminScope`（L0/L1 请求 4 个端点全 `403`）；
    - `ServiceManageReturns503WhenGuardUnavailable`（空客户端或不可达端口返回 `503` `service_guard_unavailable`）；
    - `ServiceManageForwardsWithGuardTokenOnWindows`（指向回环桩 HTTP 校验携带 `X-VF-Guard-Token`）。
  - `tests/scripts/linux_service_smoke.py`：断言带 Admin Token 请求 `GET /api/v1/service/status` 返回 `503` 且错误码为 `service_guard_unavailable`。
- [x] **Step 2: 运行测试确认变红（FAIL）**
  - Run（WSL 净化 PATH / Windows VS2022）：观察新用例 FAIL（404）。
- [x] **Step 3: 实现 `ServiceGuardClient`、`ServiceManageHandlers` 并双端接线 + 同步 OpenAPI（GREEN）**
  - 两个新 `.cpp` 同步加入 `cmake/windows.cmake` 与 `cmake/linux.cmake`（Linux 侧 `ServiceGuardClient` 仅提供空桩/不可用返回，不链接 Win32 API）；
  - 更新 `docs/windows-web-spa/openapi.yaml` 登记 4 个端点与 `503 service_guard_unavailable` 响应，更新 `docs/windows-web-spa/feature_parity.md` 服务启停行。
- [x] **Step 4: 验证全绿与提交草案（PASS）**
  - Run（Windows VS2022 Release）：`cmake --build --preset windows --config Release --target win_local_service vf_service_guard win_unit_tests && ctest --preset windows -C Release -R "win_unit_tests" --output-on-failure`
  - Run（WSL，净化 PATH）：`export PATH=/usr/bin:/bin:/usr/sbin:/sbin && cmake --preset linux && cmake --build --preset linux -j "$(nproc)" --target linux_local_service && ctest --preset linux -R "linux_service_smoke" --output-on-failure`
  - Run: `node --test tests/scripts/openapi-mirror.test.js tests/scripts/config-contract.test.js && python3 scripts/check-raii-violations.py && python3 scripts/check-layer-deps.py`
  - 输出提交草案：`feat(service,api): 新增 Admin 服务管理端点与 Linux 503 降级并同步 OpenAPI`。

---

### Task W2-4: Web SPA 懒加载 `#/service`「服务管理」页与 Cypress 端到端测试

**Covers:** `W-04`（Web 服务管理控制面）

**Files (Allowlist):**
- Create: 在 `web/src/app/pages/` 下新建 `ServiceApi.ts`、`ServicePage.tsx`，在 `web/src/app/pages/__tests__/` 下新建 `ServicePage.test.tsx`，在 `web/cypress/e2e/` 下新建 `service.cy.ts`
- Modify: `web/src/App.tsx`、`web/src/app/ui/MainLayout.tsx`、`web/src/app/i18n/zh-CN.ts`、`web/src/app/i18n/en-US.ts`、`src/service/app/webroot/`（Windows PowerShell `pnpm -C web build` 产物）

**Interfaces:**
- Consumes: `Task W2-3` 的 `/api/v1/service/status|start|stop|restart` Admin API、`useAppStore`（复用既有鉴权与主题）
- Produces:
  - 独立懒加载路由 `#/service`（侧栏使用与概览/助手不同的图标如 `CloudServerOutlined`，中英双语 i18n）；
  - 展示守护/引擎状态（PID、端口、版本、运行时长、最近退出原因、健康状态）；
  - 提供启动、重启（二次确认）、停止（二次确认）按钮，含 `busy` 防连点与 `503 service_guard_unavailable` 清晰提示（指引使用 Windows 守护或查看 Linux 部署文档）。

- [x] **Step 1: 写失败测试（RED）**
  - 在 `ServicePage.test.tsx` 写入断言：渲染状态字段、`stop`/`restart` 未点二次确认绝不发 POST、确认后仅发 1 次带正确 `Authorization` 头的请求、`503 service_guard_unavailable` 显示可读错误与禁用态；
  - 在 `service.cy.ts` 覆盖侧栏进入 `#/service`、状态展示、二次确认停止与 503 降级场景。
- [x] **Step 2: 运行测试确认变红（FAIL）**
  - Run（**Windows PowerShell**）：`pnpm -C web test`
- [x] **Step 3: 实现 `ServiceApi`、`ServicePage` 并接入路由/侧栏/i18n（GREEN）**
  - 在 `web/src/App.tsx` 以 `lazy(...)` 注册 `/service` 路由；在 `web/src/app/ui/MainLayout.tsx` 新增 `service` 菜单项与 `CloudServerOutlined` 图标；中英双语补全 `nav.service` 与 `service.*` 词条。
- [x] **Step 4: 验证全绿、构建 `webroot` 与提交草案（PASS）**
  - Run（**Windows PowerShell `pnpm 10.33.0`**）：`pnpm -C web lint && pnpm -C web test && pnpm -C web build && pnpm -C web bundle:check`（确认首屏 eager `<= 700 KB`）
  - Run（**Windows PowerShell**）：Cypress 定向跑 `service.cy.ts`（记录真实结果）
  - 输出提交草案：`feat(web): 新增懒加载服务管理页 #/service 与 E2E 测试`。

---

## 5. Wave 2 交付自检 Checklist

- [x] `Task W2-1` 至 `W2-4` 全部完成，零触碰 `CLAUDE.md` 与 `cmake/linux.cmake` 守护目标；
- [x] Windows 真实 `vf_service_guard.exe` + `win_local_service.exe` 冒烟验证 `--portable` 下零写入 `%LOCALAPPDATA%`、`GET /` 不泄露持久 token 且含 3 项安全头、具名退出事件优雅停止有效；
- [x] WSL `linux_local_service` 编译与 `linux_service_smoke` 通过（`/api/v1/service/status` 返回 `503 service_guard_unavailable`）；
- [x] `python3 scripts/check-raii-violations.py`（0 违规）、OpenAPI 镜像单测、Windows PowerShell `pnpm` 四件套 + Cypress `#/service` 全绿；
- [x] 可正式交接至 [Wave 3 UI 重做](2026-12-21-audit-remediation-wave3-plan.md) 与后续 [绿色便携包计划](2026-12-06-portable-bundle-plan.md)。
