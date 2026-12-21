<!-- DOCSYNC_DOC
type=security
status=living
as_of=2026-12-21
-->

# HTTP 认证授权模型（S-SEC-B09-001）

> 规格状态：**已锁定**。本文档是 Windows 本地服务 REST API 认证授权的事实源；
> 正文跟随实现更新（元数据 `status=living`），但规格条款未经批准不得变更。
> 任何机制/边界变更必须先更新本文档并同步实现与测试。
> 治理回退：仅允许撤回本项 auth patch；认证模型冻结后不得在未重新冻结前继续扩展。

## 1. 背景与风险

Windows 本地服务（`win_local_service`，HttpFacesServer，Winsock）提供的 REST API
当前**全匿名**可达：

- `EndpointRegistry::dispatch`（`src/service/src/EndpointRegistry.cpp:9-24`）无鉴权；
- 注册点 `registerAllHttpApi`（`src/service/src/JsonEndpointHandlers.cpp`）中的写操作
  （PUT settings、POST actions）与流式端点（SSE/MJPEG，经
  `HttpFacesServer.cpp:758-759` StreamSessionRunner 旁路）均匿名可达；
  （该引用只到符号级、**不写行号**：`JsonEndpointHandlers.cpp` 的行数随本批 485→538 的改动
  持续漂移，写行号等于制造下一处失真；同一取舍见 `docs/designs/model-acquisition-import.md` §7。）
- 服务仅 bind `127.0.0.1`，但本机任意进程/用户仍可调用（包括浏览器访问已打开的
  前端页面后调用管理 API、恶意本机进程扫描、以及 DNS-rebinding 类绕过）。

写操作可：篡改配置（settings）、清空人脸库、注册/删除人脸、重载模型、轮换加密密钥、
打开隐私设置；流可暴露相机画面与人脸识别结果。均属需要授权的管理动作。

## 2. 认证机制（已冻结）

- **方案**：HTTP **Bearer Token**（`Authorization: Bearer <token>` 请求头）。
  遵循 RFC 6750 的 Bearer 用法。
- **Token 来源**：环境变量 **`RK_WCFR_HTTP_AUTH_TOKEN`**，在
  `HttpFacesServer::start()` 时读取一次并缓存。
  - **配置字段 `http.authToken` 本项不实现**，理由：`docs/windows-web-spa/config.schema.json`
    的 `http` 段为 `additionalProperties:false` 且仅含 `enable`/`port`，新增字段须同步
    schema + 序列化 + 脱敏回写 + 相关测试，超出本项允许路径（config.schema 不在
    `docs/security/` 安全规格路径内）。**此扩展登记为待办，交由 CONFIG 任务承接**。
    届时 token 读取优先级应保持"配置字段 > 环境变量"或显式覆盖，并同步本文档。
- **Token 保护要求**：
  - 日志、错误体、脱敏输出**不得**记录 token 明文（见 §6 脱敏纪律）；
  - 比较使用**恒定时间比较**（见 §4），防时序侧信道。

## 3. 授权边界（最小权限，已冻结）

### 3.1 匿名白名单（无需认证）

| 路径 | 原因 |
|---|---|
| 静态文件（非 `/api` 前缀，如 `/`、`/assets/*`、`/index.html`） | 前端资源，无敏感动作；写操作被 `handleStaticOrFallback` 以 405 拒绝 |
| `GET /api/v1/health` | 健康检查：**恒返回**服务名、端口、`status`（`starting` / `ok` / `degraded`）与 `availableFeatures`（可能为空数组），以及**启动期配置诊断**三字段（`configStatus` / `configWarning` / `configQuarantinedTo`，见下方小节）；**降级时另返回** `reasonCode` / `warning` / `degradedSince`，其中 `warning` 可能含文件系统路径（按本机可见对待） |
| `GET /api/v1/acceleration` | 只读状态：当前加速配置与活动后端摘要，不含密钥/凭据 |

> 判定函数：非 `/api` 前缀恒匿名；`/api` 下仅上述两个 GET 端点匿名。

#### 健康端点的启动期配置诊断（FACE-CONFIG-001，2026-09-23 追加；**本小节为规格条款变更**）

原文为「仅回显服务名与端口」。现追加三字段，动机见 `docs/guides/windows-service/config.md`：
配置装载失败需要一个**不依赖被拒那份配置**的可见通道。

- `configStatus`（**恒出现**）：`ok` / `degraded` / `rejected` / `unknown`。`rejected` = 既有 `config.json`
  存在但无法装载（不可读 / JSON 解析失败 / schema 校验被拒），服务以默认值启动；`degraded` = 装载完成但
  本次启动存在告警（默认配置写盘失败 / 序列化未通过 schema 等，即 `initWarning` 非空）；`ok` = 正常装载
  且无告警；`unknown` = 诊断通道缺失（`ctx.settings` 为空，无法判定配置状态，仅内部测试路径可达）。
  判据优先级：`unknown` > `rejected` > `degraded` > `ok`。
- `configWarning`（**仅本次启动有告警时出现**）：服务端告警原文。
- `configQuarantinedTo`（**仅发生隔离时出现**）：被改名另存的坏配置**文件名**（非全路径）。

边界（据此仍维持 §3.1 的最小权限口径）：

- 默认仍**仅监听 `127.0.0.1`**；显式 `--host` 非回环绑定见 §3.6（强制 Bearer Token 硬前提），
- 新增字段**不回读被拒的那份配置**——只读 `initialize` 写入的三个内存标志，故配置不可信时它依然有效
  （这正是「独立可见通道」的含义）；
- ⚠️ `configWarning` 是服务端原文，**可能含文件系统路径**，故本端点内容应按**本机可见**对待；
- 已按本文件 §1 的冻结流程同步实现与测试（`WinJsonConfig` 的三个诊断访问器 +
  `JsonEndpointHandlers::handleGetHealth`；用例 `HttpFacesAuth.HealthExposesConfigStatusOk`、
  `HttpFacesAuth.HealthExposesDegradedConfigStatus`、`HttpFacesAuth.HealthExposesRejectedConfigStatus`
  与 `HttpFacesAuth.AnonymousWhitelistRemainsPublic`——后者以 `store=nullptr` 断言
  `configStatus:"unknown"`，补齐四态证据）。
- ⚠️ `configStatus` 取值集合的历次扩张：`ok` / `rejected` → 增 `unknown`（诊断通道缺失）→ 增 `degraded`
  （装载完成但本次启动有告警）。其中 `unknown` 为**事后同步**（`handleGetHealth` 先行改为「settings 为空时
  置 `unknown`、不再回落 `ok`」，本小节随后回填）；`degraded` 为**事前改文档**——本轮先在 §3.1 定稿四态
  取值与判据，再据此改 `JsonEndpointHandlers::handleGetHealth` 并补用例
  `HttpFacesAuth.HealthExposesDegradedConfigStatus`。

### 3.2 需认证（启用认证后全部需有效 token）

- **所有写操作**：`PUT /api/v1/settings`、`PUT /api/v1/camera/flip`、
  `POST /api/v1/models/reload`、`POST /api/v1/actions/*`（enroll / db/clear /
  crypto/rotate / privacy/open）。
- **管理类读操作**：`GET /api/v1/models`、`GET /api/v1/settings`（含路径/配置，
  虽脱敏仍属内部信息）、`GET /api/v1/cameras`、`GET /api/faces`、
  `GET /api/v1/faces`（**当前帧**人脸快照；不含 personId 等身份字段，但暴露在场人员人脸，仍属隐私敏感）、`GET /api/v1/preview.jpg`（相机画面）。
- **人员图库 CRUD（M4-3a）**：`GET /api/v1/persons`、`DELETE /api/v1/persons/{id}`、
  `PATCH /api/v1/persons/{id}` —— 人员身份与图库变更，必须认证；`PATCH` 与其它写方法
  同等经过 CSRF 校验。
- **流式端点**（SSE / MJPEG）：`/api/faces/stream`、`/api/v1/faces/stream`、
  `/api/v1/preview.mjpeg` —— 流暴露相机画面与人脸结果，必须认证。
- **OpenAPI 文档**：`/api/v1/openapi`、`/openapi.json` —— 管理面文档，一并纳入认证
  （不属白名单；若前端需匿名拉取，属后续授权细分，须先更新本文档）。

> 授权规则一句话：**启用认证后，除 §3.1 白名单外的一切 `/api` 请求（含流）必须携带
> 有效 Bearer token**。读写统一收口，最小权限且无遗漏路径。

### 3.3 默认行为（未配置 token）

`RK_WCFR_HTTP_AUTH_TOKEN` 为空/未设置 → **认证未启用（兼容模式）**，行为与修复前
一致（匿名可达），保证既有部署与 Web SPA 不回归。

- 此模式为**记录在案的残余风险**：本机仍可匿名调用管理 API。
- 生产部署应设置 token 以启用保护；本文档即"启用说明"。
- 测试按"未配置=放行、配置后=强制"双态覆盖（见 §5）。

### 3.4 未认证/认证失败响应（已冻结）

- 状态码：**401**。
- 响应体与既有错误格式一致：`{"ok":false,"error":{"code":"unauthorized",
  "message":"需要有效的认证令牌"}}`（含既有安全响应头 X-Content-Type-Options 等）。
- **不发送 `WWW-Authenticate` 头**：避免暴露 token 机制/触发无谓认证握手循环；
  401 + JSON 错误体已足以指示客户端补 token。若将来需要标准协商，先更新本文档。

### 3.5 跨站请求伪造（CSRF）防护（S-SEC-B09-004，已冻结）

> 本项（SEC-07）在认证收口之上叠加 CSRF 校验，属**认证之外的第二道纵深**。
> 机制与边界冻结于此；变更须先更新本文档并同步实现与测试。

**背景**：服务仅 bind `127.0.0.1`，本机浏览器访问已打开的管理页面后，可能被恶意
网页诱导发出**跨站请求**（表单 POST / 脚本 img / fetch）到 `127.0.0.1:8080`。
Bearer token 只阻止"无凭据"请求，无法阻止"浏览器自动携带凭据+发起的跨站写"——
故对写方法须独立校验请求来源。

**Host 前置门禁**：认证通过后，对所有方法验证唯一的 Host 头。默认回环绑定仅接受
`127.0.0.1`、`localhost`、`[::1]`（大小写不敏感，可带 1–65535 的数字端口）；非回环绑定按
§3.6 的绑定感知规则判定。缺失、重复、非法端口或不在允许集合内均返回 403，不分发静态资源、
API 或流。DNS rebinding 可让浏览器仍报告同站来源，因此读取也必须经过这道门禁。

**来源判定函数**：`HttpFacesServer::csrfCheckPasses`（`src/service/src/HttpFacesServer.cpp`），
在 Host 门禁通过后，仅对**写方法（POST/PUT/DELETE）**生效；读方法与 GET 放行。

决策树（按序判定，命中即返回）：

| # | 条件 | 结果 |
|---|---|---|
| 1 | 非写方法（GET/HEAD 等） | **放行** |
| 2 | `Sec-Fetch-Site: cross-site` | **拒绝（403）** |
| 3 | `Sec-Fetch-Site` 存在但非 cross-site（same-origin/same-site/none） | **放行** |
| 4 | `Origin` 缺失 → **放行**；空值 → **拒绝（403）**（curl/API 客户端/旧浏览器写：缺失放行；空 Origin 同 `"null"` 属无源上下文，按 §5 原则拒绝） |
| 5 | `Origin` 为字面量 `"null"` | **拒绝（403）**（沙箱 iframe / data: 等无源上下文） |
| 6 | `Origin` 的 host 为 `127.0.0.1`/`localhost`/`::1`（http/https，任意端口） | **放行** |
| 7 | 其余一切 `Origin` | **拒绝（403）** |

要点与残余风险：

- `Sec-Fetch-Site` 由浏览器设置、**不可被 JS 伪造**，是比 Origin 更强的现代信号；
  缺失时回退 Origin（旧浏览器兼容）。
- 请求 Host 与来源 host 均**精确匹配**（非子串）：`localhost.evil.com`、
  `127.0.0.1.evil.com` 不命中白名单；请求 Host 独立校验阻止 DNS rebinding。
- 忽略端口：本机回环任意端口均同机，且兼容 Vite 开发代理（浏览器源为
  `localhost:<devPort>`）。
- 两头部均缺失 → 放行：保证 curl / API 客户端 / 旧浏览器写不被破坏（与 §3.3
  兼容模式一致的残余风险：无法区分"旧浏览器跨站写"与"本机非浏览器客户端"）。
- 拒绝响应：**403**，错误码 `cross_site_forbidden`，不发送 CORS 头、不回显请求中的
  Origin/token（脱敏纪律 §6）。
- 校验顺序：位于认证收口**之后**（§4 注入点同一处），先 401 后 403；未配置 token
  的兼容模式下 CSRF 校验**仍然生效**（认证与 CSRF 正交，纵深不因兼容模式而关闭）。

## 3.6 非回环绑定与强制认证（M4-2b，2026-12-09 规格变更）

> 本节为**已冻结条款的显式扩展**：默认回环行为（§2–§5）不变；只有显式非回环绑定才进入本规则。

**默认与开关**：默认 `bindHost=127.0.0.1`，与既有回环行为逐条一致。`win_local_service --host <addr>`
显式绑定非回环地址（含通配 `0.0.0.0` / `::`）。绑定地址只来自 CLI（配置文件 `http` 段无 host 字段），
进程期内固定；热重载仅改端口，沿用同一 `bindHost`。

**强制认证硬前提**：`bindHost` 非回环（非 `127.0.0.1` / `localhost` / `::1`）时，
`VF_SERVICE_HTTP_AUTH_TOKEN`（回退 `RK_WCFR_HTTP_AUTH_TOKEN`）必须非空。

- 为空时 `HttpFacesServer::start` **直接返回 `false`**，不创建/绑定监听 socket；
- 写一条脱敏事件 `http_start_refused`（含 bind 地址与原因码，**绝不包含 token**）；
- 入口进程以非零退出码结束；
- 未配置 token 的回环兼容模式（§3.3）不受影响。

**Host 权威校验（`isAllowedAuthority`）**：认证之后、CSRF 之前，覆盖所有方法，仍要求唯一 Host 头：

| `bindHost` | 允许的请求 Host（大小写不敏感，可带 1–65535 数字端口） |
|---|---|
| 回环 `127.0.0.1` / `localhost` / `::1` | 仅回环名称（与 §3.5 现行一致） |
| 具体非回环 IP（如 `192.168.1.5` / `2001:db8::1`） | 回环名称 + **精确等于该 bind IP** |
| 通配 `0.0.0.0` / `::` | 任一**语法合法**的 hostname / IPv4 / `[IPv6]`；仍拒绝缺失、重复、畸形或非法端口 |

**CSRF Origin 绑定感知**：写方法仍先拒绝 `Sec-Fetch-Site: cross-site`。无该头时，Origin 判定在 §3.5
决策树上扩展：

- 回环 Origin（`127.0.0.1` / `localhost` / `::1`，任意端口）恒放行（本机页面）；
- Origin host 精确等于 `bindHost` 放行（指定 IP 下的同源页面）；
- 通配绑定时，仅 Origin host 与本次请求 Host 相同（同源）才放行；
- 其余 Origin 一律 403；Origin 缺失仍按 §3.5 放行（curl/API 客户端）。

**残余风险（如实登记）**：非回环绑定必须有 token，故未认证的局域网访问不可达；有 token 时，
DNS rebinding 仍可能让浏览器报告同站来源，但无 token 无法访问敏感 API/流，匿名面仅静态资源与
`/api/v1/health`、`/api/v1/acceleration` 两个只读状态端点。通配绑定的 Host 集合因此放宽为
「语法合法即可」，该放宽不适用于默认回环绑定。

**明文传输边界（2026-12-21 补充）**：服务端未启用 TLS，非回环绑定的 HTTP 流量在链路上为明文；
Bearer Token 与助手 PIN 信封等敏感字段经明文 HTTP 传输时存在链路窃听风险。该风险属当前部署边界
（不得宣称已加密）；在受信局域网外使用时须由外部 TLS 终止（隧道或反向代理）保护，该项不在本规格
实现范围内。

**测试契约（`tests/win/test_http_faces_server.cpp`，§5 同步登记）**：无 token 非回环启动拒绝；
有 token 非回环启动后敏感端点仍 401、health 匿名 200；指定 IP 绑定伪造 Host 403、绑定 IP Host 通过；
默认回环无 token 兼容行为不变。

## 4. 实现要求（最小实现）

- **注入点**：`HttpFacesServer::handleClient`，位于请求解析之后、
  **StreamSessionRunner 旁路与 `handleRequest` 分发之前** —— 单一收口同时覆盖
  `EndpointRegistry` 路由与流旁路，避免"注册表已锁但流漏放行"。
- 校验顺序：认证未启用 → 放行；匿名白名单路径 → 放行；其余提取
  `Authorization: Bearer <token>`（scheme 大小写不敏感，token 按原文）→
  **恒定时间比较**：
  ```cpp
  // 长度不同直接不等（长度本身属可接受的信息泄漏）；同长时逐字节 XOR 归并，
  // 不提前退出，避免基于首个差异字节的时序侧信道。
  if (a.size() != b.size()) return false;
  unsigned char diff = 0;
  for (std::size_t i = 0; i < a.size(); ++i)
      diff |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]);
  return diff == 0;
  ```
- 相等 → 放行；不等/缺失 → 401（§3.4）。
- 认证失败不执行任何 handler（写操作零副作用）。

## 5. 测试契约（对应测试文件：`tests/win/test_http_faces_server.cpp`）

| 用例 | 前置 | 请求 | 期望 |
|---|---|---|---|
| 未认证写可达（exploit/兼容） | 无 token | `PUT /api/v1/settings` 无 Authorization | 200（修复前后恒成立，记录残余风险） |
| 未认证写拒绝（RED→GREEN） | token=test 值 | `PUT /api/v1/settings` 无 Authorization | **401** |
| 未认证动作拒绝 | token=test 值 | `POST /api/v1/actions/enroll` 无 Authorization | **401** |
| 错误 token 拒绝 | token=test 值 | `GET /api/v1/models` Bearer wrong | **401** |
| 有效 token 通过 | token=test 值 | `GET /api/v1/models` Bearer test 值 | **200** |
| 白名单仍匿名 | token=test 值 | `GET /api/v1/health`、`/api/v1/acceleration` 无 Authorization | **200** |
| 流需认证 | token=test 值 | `GET /api/v1/faces/stream` 无 Authorization | **401** |
| 认证逻辑单测 | token=test 值 | 认证解析矩阵（有效/错误/缺失/白名单/未启用，经 HTTP 请求） | 见用例断言 |
| 跨站 Origin 写拒绝（RED→GREEN） | token=test 值 | `PUT /api/v1/settings` Bearer 有效 + `Origin: https://evil.example` | **403** |
| 跨站表单 POST 拒绝 | token=test 值 | `POST /api/v1/actions/enroll` Bearer 有效 + `Origin: https://evil.example`（表单类型） | **403** |
| Sec-Fetch-Site 跨站拒绝 | token=test 值 | `PUT /api/v1/settings` Bearer 有效 + `Sec-Fetch-Site: cross-site` | **403** |
| 同源写放行 | token=test 值 | `PUT /api/v1/settings` Bearer 有效 + `Origin: http://127.0.0.1:*` 或 `http://localhost:*` | **200** |
| 同源 + Sec-Fetch-Site 放行 | token=test 值 | `PUT /api/v1/settings` Bearer 有效 + `Origin: http://127.0.0.1:8080` + `Sec-Fetch-Site: same-origin` | **200** |
| 无头客户端写放行 | token=test 值 | `PUT /api/v1/settings` Bearer 有效，无 Origin/Sec-Fetch-Site | **200** |
| DNS rebinding 拒绝 | 未启用认证 | 非回环 Host，即便带 same-site/same-origin 来源信号 | 所有路由 **403**，写操作无副作用 |
| 本机 Host 保持兼容 | 未启用认证 | 回环名称、可选合法端口 | health **200** |
| Host 非法或歧义 | 未启用认证 | 缺失、重复、非数字/越界端口、欺骗性后缀 | **403** |
| 非回环无 token 拒绝启动（M4-2b） | 未配置 token | `start(..., bindHost="0.0.0.0")` | **false**；不创建监听 socket；事件 `http_start_refused` 不含 token |
| 非回环有 token 强制认证（M4-2b） | token=test 值 | bind `0.0.0.0`：无 token 请求 settings / health | settings **401**；health **200** |
| 指定 IP Host 白名单（M4-2b） | token=test 值 | bind 本机非回环 IP：Host `evil.example` / Host 绑定 IP | **403** / **200** |
| 默认回环兼容不变（M4-2b） | 无 token | bind `127.0.0.1`：`PUT /api/v1/settings` | **200**（§3.3 残余风险不变） |

## 6. 脱敏纪律

- token 仅存在于环境变量与进程内存；不写入日志、错误体、脱敏配置输出。
- 401 响应体不回显请求头中的 token。
- 测试使用非敏感占位 token（如 `test-secret-token`），且测试进程内设置/清除环境变量
  不污染其他用例。

## 7. 验收与回退

- 验收（认证）：未认证拒绝（401）、最小权限通过（白名单匿名 + 有效 token 通过）；既有测试
  适配后不删改语义（注册表层测试因认证在 handleClient 收口而天然不受影响）。
- 验收（CSRF，SEC-07）：跨站 Origin / `Sec-Fetch-Site: cross-site` 的**已认证写请求**拒绝
  （403）；合法同源写、curl/API 客户端（无 Origin/Sec-Fetch-Site）写通过（200）；认证与
  CSRF 判定顺序为 401 先于 403，兼容模式（无 token）下 CSRF 仍生效。
- 验收（非回环绑定，M4-2b）：无 token 非回环启动拒绝且进程非零退出；有 token 时敏感端点仍 401、
  白名单仍匿名；指定 IP 绑定只放行回环与该 IP 的 Host；通配绑定要求唯一合法 Host；默认回环
  无 token 兼容行为不变。
- 回退：仅撤回本项认证 patch 即恢复原行为；**认证模型冻结后不得在不重冻结的前提下
  继续扩展**（如加角色/加配置字段）。CSRF 为独立补丁（SEC-07），可单独回退而不影响 §2-§4。

## 8. 流会话配额（S-SEC-B09-005，已冻结）

> 本项在认证/CSRF 收口之上，为流式端点（SSE/MJPEG）叠加**每会话资源配额**，
> 防止单个/多个流会话消耗无界 CPU / 字节 / 时长。机制与边界冻结于此。

**背景**：全局 `ConnectionQuota=64`（HttpFacesServer，`src/service/src/HttpFacesServer.cpp`）
只限制**并发连接数**，不限制单个流会话的**持续消耗**：
- MJPEG 可被恶意客户端迫使按源帧率（30+ fps）连续 JPEG 编码（CPU 无界）；
- SSE/MJPEG 会话可被**无限期持有**（线程占用，且与全局配额争夺全部 64 个连接槽位）。

**预算依据（产品）**：
- **MJPEG FPS 预算 = 20fps**（帧间最小间隔 50ms）。依据 `docs/RK3288_CONSTRAINTS.md`
  §1.3/§1.6：相机输入 720p@15-30fps；预览通道人眼 ≥15fps 已平滑，20fps 把每流
  JPEG 编码 CPU 封顶（720p q80 ≈ 20ms/帧 → 20fps ≈ 单核 40%），恶意客户端无法
  迫使服务端按源帧率编码。
- **单会话字节配额 = 8GiB（回退硬顶）**。依据：20fps × 720p（q80 约 100-250KB/帧）
  ≈ 2-5MB/s，8GiB 对应连续预览 30-60 分钟，远超正常预览会话；仅拦截失控/被劫持
  会话无限产出。
- **会话时长 = 30 分钟（超时终止）**。独立于全局 ConnectionQuota 的流级时长限制：
  SSE（EventSource）断线自动重连，30 分钟刷新无缝；MJPEG `<img>` 无自动重连，
  正常连续预览短于该值，超过后需用户刷新（预览页已有"刷新预览"兜底）。
- 三者共同约束：单会话总产出 ≤ 字节配额、每流编码速率 ≤ FPS 预算、会话存活 ≤
  时长配额 —— 64 连接攻击下**总工作有界**（连接数 × 每流预算）。

**实现位置**：`src/service/include/vf_service/StreamSessionRunner.h`（`StreamLimits` 结构，
生产默认值带 WHY 注释）与 `src/service/src/StreamSessionRunner.cpp`（`writeRaw` 字节记账、
`sessionExpired` 时长判定、`runSse`/`runMjpeg` 循环内超时检查、`runMjpeg` FPS 节流）。
HttpFacesServer 构造 runner 时使用默认预算，无需改接线（配额完全内聚于 StreamSessionRunner）。

**测试契约**（`tests/win/test_http_faces_server.cpp` 的 `HttpFacesStreamQuota.*`，
直接驱动 StreamSessionRunner + 本机回环 socket 对，注入极小配额保证确定性）：

| 用例 | 注入预算 | 期望（判别） |
|---|---|---|
| MjpegFpsThrottle | fps=10（100ms 间隔） | 1.5s 窗口内帧数 ≤ 20（超预算写入被节流）且 ≥ 3（正常流可用） |
| MjpegByteQuotaTerminatesSession | 4KiB 字节配额 | 会话自行终止（不再依赖 running=false），写出 ≤ 配额+余量，仍收到 HTTP 200 头 |
| SseDurationTerminatesSession | 250ms 时长 | SSE 会话 3s 内自行断开，断开前已收到 200 / text/event-stream 头 |

**回退**：仅撤回本项 StreamSessionRunner 配额 patch 即恢复原行为（流无节流/无超时）。
配额默认值变更须先更新本文档（同 §2 口径：先更新规格再同步实现与测试）。

## 9. 多级作用域 Token 与 `/ws/assistant` 边界（A1-1，2026-12-17 规格变更）

> 本节为已冻结认证模型的显式扩展（先改规格、后改实现与测试）；§2–§8 的回环默认行为逐条不变。
> 上游设计见 `docs/specs/2026-12-06-assistant-terminal-phase1-design.md` §5.2 与 §8.1（D9）。

### 9.1 作用域枚举

`AuthScope`（`vf_service`）取值：`Anonymous`、`Admin`、`L0Read`、`L1Write`、`WsPskOnly`。
`EndpointDef::requiredScope` 默认 `AuthScope::Admin`；现有管理端点保持默认，匿名白名单端点
（`/api/v1/health`、`/api/v1/acceleration`）显式标注 `Anonymous`。

### 9.2 凭据与作用域 Token 注册表

- **Admin**：既有环境变量 `VF_SERVICE_HTTP_AUTH_TOKEN`（回退 `RK_WCFR_HTTP_AUTH_TOKEN`），
  为最高级别凭据，放行 `Admin` / `L0Read` / `L1Write` 三类端点。
- **L0Read / L1Write**：由 `ScopedTokenRegistry` 按消费方独立签发、即时吊销；Token 明文仅在
  `issueToken` 返回一次，注册表与落盘文件只保存 **SHA-256 摘要**，鉴权使用恒定时间比较；
  `listTokens()` 仅返回 `tokenId` / `scope` / `label` / `revoked`，永不返回明文；
  `load()` / `saveAtomic()` 原子读写，Linux 落盘权限 `0600`（Windows 由用户配置目录权限约束）。
- 授权矩阵：`L0Read` 仅放行 `L0Read` 端点；`L1Write` 仅放行 `L1Write` 端点；二者访问
  `Admin` 端点（如 `PUT /api/v1/settings`、`DELETE /api/v1/persons/{id}`）一律返回 **403**；
  认证失败或缺失仍为 401（先 401 后 403）。

### 9.3 `/ws/assistant` 豁免与 PSK 独立鉴权

`/ws/assistant` 显式豁免外层 HTTP 全局 Admin Bearer Token 校验：未携带 HTTP Bearer 的升级请求
进入 WebSocket 握手处理器，而不被外层 HTTP 鉴权截断；该端点在升级后必须完成双向 PSK 挑战-响应
认证（Design §5.2），认证通过前拒绝任何业务帧。严禁向 RK3288 分发笔记本全局 Admin Token。
未安装 WS 握手处理器时返回 503（`ws_assistant_unavailable`），不落回静态文件或匿名 API。

### 9.4 测试契约（`tests/win/test_http_faces_server.cpp`、`tests/win/test_assistant_ws.cpp`）

- `ScopedTokenRegistry.IssueAuthenticateAndRevoke`：签发、恒定时间鉴权、列表不含明文、吊销立即生效、`saveAtomic`/`load` 往返与错误 token 拒绝。
- `HttpFacesAuth.L0AndL1TokensForbiddenOnAdminEndpoints`：L0/L1 Token 请求 `PUT /api/v1/settings` 与 `DELETE /api/v1/persons/u1` 返回 403 JSON 错误体。
- `HttpFacesAuth.WsAssistantExemptFromAdminBearerToken`：配置全局 Admin Token 时，未带 HTTP Bearer 的 `/ws/assistant` 升级请求进入 WS 握手处理器，普通 `/api/v1/settings` 仍 401。
- `HttpFacesAuth.StreamEndpointsRejectL0AndL1Tokens`：L0/L1 Token 访问 `/api/faces/stream`、`/api/v1/faces/stream`、`/api/v1/preview.mjpeg` 全部返回 403 JSON 错误体（`code=forbidden`）。
- `HttpFacesAuth.WsAssistantRejectsCrossSiteOriginAndSecFetchSite`：`Sec-Fetch-Site: cross-site` 或非法/非本机 `Origin` 的 `/ws/assistant` 升级返回 403 `cross_site_forbidden`、不回 101、不调用 WS 处理器；合法回环 `Origin` 仍进入处理器。
- `AssistantWs.WsHandshakeUsesJsonLiteAndRejectsUnmaskedClientFrame`：畸形 JSON、`handshake_auth` 仅出现在嵌套对象中的载荷、未掩码客户端帧均被拒且不发送 `handshake_ok`。
- `AssistantWs.WsPreAuthConcurrencyLimitEnforced`：超出预认证配额返回 429 `too_many_pending_handshakes`（不发送 101）；释放名额后新连接可正常升级。
- `AssistantWs.WsHubConcurrentCloseAndSendSafe`：并发关闭与发送无崩溃、不写已关闭 fd，关闭后 `sendEncryptedToNode` 返回 false。

### 9.5 流式端点作用域、`/ws/assistant` 来源校验与预认证配额（2026-12-21 规格变更）

> 2026-12-21 全链路审计修复（R-02、R-03、R-04、R-15、R-16、R-17、D-05）先更新规格再同步实现与测试；
> §2–§9.4 的既有边界逐条不变。

- **流式端点统一要求 `Admin`**：`/api/faces/stream`、`/api/v1/faces/stream`、`/api/v1/preview.mjpeg`
  在 `HttpFacesServer::handleClient` 的 `stream::isStreamRequest(...)` 分支入口统一校验
  `callerScope == AuthScope::Admin`；`L0Read` / `L1Write` Token 访问一律返回 **403** JSON 错误体
  （`code=forbidden`），不进入 `StreamSessionRunner`。未配置 token 的兼容模式按 §3.3 仍以 `Admin`
  作用域放行，行为不变。
- **`/ws/assistant` 升级前来源校验**：在调用 WS 处理器之前复用 §3.5 / §3.6 判据：`Sec-Fetch-Site`
  存在时仅 `cross-site`（大小写不敏感）拒绝、其余放行；`Sec-Fetch-Site` 缺失时才校验 `Origin`——
  缺失放行（curl/非浏览器客户端），空值或 `null` 拒绝，host 非法拒绝，回环 Origin 放行，非回环绑定
  按绑定模式判定（回环绑定拒绝非回环 Origin；通配绑定要求与请求 Host 同源；指定 IP 绑定要求等于
  bindHost）。拒绝统一返回 **403** `cross_site_forbidden`，绝不回 101、不调用 WS 处理器。
- **预认证并发配额与短超时**：`AssistantWsHub::handleUpgrade` 在发送 `101` 之前占用预认证名额，
  上限 `kMaxPendingHandshakes = 8`（已进入 `handleUpgrade` 且尚未完成 `handshake_auth` 校验的
  连接数）；超限直接返回 **429** `too_many_pending_handshakes`，不发送 101。名额经 RAII 守卫在握手
  成功或任何退出路径立即释放，已认证长连接不占该配额；预认证读 `handshake_auth` 帧沿用
  `allowTimeoutRetry=false`（受 socket 5s 读超时约束，超时即断开，不重试）。握手帧改用 `JsonLite`
  严格解析：必须是 JSON 对象、`type` 为字符串且严格等于 `handshake_auth`、`client_mac` 为字符串；
  解析失败、类型不符或缺字段按握手失败断开且不发送 `handshake_ok`；未掩码客户端帧保持拒绝。
- **L1 `allow_public_lockscreen` 能力位**：L1 Token 增加 `allow_public_lockscreen` 能力位，签发默认
  `false`，仅 `Admin` 可授予；公开锁屏卡片必须由 `Admin` 或具备该能力位且来源允许的 Token 签发。
  该条款由 W1-2 实现，本节先登记规格。
