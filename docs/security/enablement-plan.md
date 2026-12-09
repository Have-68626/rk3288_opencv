<!-- DOCSYNC_DOC
type=security
status=living
as_of=2026-12-09
-->

# 最小启用方案（Security Enablement Plan）

> 治理任务 S-SEC-B10-007（SEC-16）产物。与 `SECURITY.md` 配套，回答：
> 哪些安全功能在默认配置下**开/关**，生产部署如何以最小步骤启用。
> 规格事实源：`docs/security/auth-model.md`、`docs/security/face-db-encryption.md`
> （均为冻结规格）；本清单的"当前状态"已对照 `src/service/src/HttpFacesServer.cpp`、
> `src/service/src/FaceDatabase.cpp` 源码核实（2026-08-11）。
> ⚠️ 其中「日志敏感字段脱敏」一行的**射程**已于 2026-09-24 复核并订正（原文只写「NativeLog 脱敏纪律」，
> 未说明它既不含 PII、也不覆盖另外三个直写的日志文件）；**其余各行仍为 2026-08-11 的口径，未重新核实**。

## 1. 默认开/关清单

| 安全功能 | 当前状态 | 是否可关闭 | 说明 |
|---|---|---|---|
| REST API 认证（Bearer token） | **关（默认）** | 是 | token 为空 → `requestAuthorized` 放行（兼容模式）；启用后除匿名白名单外一律 401 |
| CSRF 防护（写方法） | **开（无条件）** | 否 | `csrfCheckPasses` 对 POST/PUT/DELETE 恒校验；读方法恒放行；认证兼容模式下仍生效（纵深正交） |
| 人脸特征库加密（AES-256-GCM） | **开（无条件）** | 否 | `save()` 一律写加密容器；`load()` 自动迁移旧明文 YAML（本次迁移副本为 `<path>.pre-encrypt.pending`，回读验证通过后自动删除；历史 `<path>.pre-encrypt` 一旦存在会让迁移中止，见 `FaceDatabase::migratePlaintextToEncrypted`）。**密钥缺失不会自动换钥**：库已存在（非空）而密钥文件缺失 ⇒ `save` 受控失败；只有首次落盘（库不存在或为空）才新建密钥 |
| 日志敏感字段脱敏 | 开 | 否 | 两条**独立**的链：① `vflog::maskSensitiveData`（S-SEC-B07-001）按键白名单掩码 `password` / `token` / `secret` / `api_key` / `authorization` / `bearer` **以及 `personId` / `person_id`** 的**值**，全仓唯一调用点在 `NativeLog.cpp`；② `StructuredLogger` 的 A10 身份掩码 `maskIdentityForLog` 把 `recognition.csv` / `recognition.jsonl` 里的 personId 写成 `***`。⚠️ 两条链都**不经过** `EventLogger` 的 `event_log.jsonl`（该文件不含身份字段）。详见 `face-db-encryption.md` §7 |
| 日志 URI userinfo 脱敏 | 开 | 否 | `sanitizeUriForLog`（S-SEC-B07-002） |
| JNI/整数溢出防护（32 位 checked arithmetic） | 开 | 否 | S-SEC-B09-003 |
| CivetWeb TLS 证书校验 | 不适用 | — | 当前未编入；重新接入条件只在[CivetWeb账本](../../src/service/third_party/civetweb/LEDGER.md#tls适用性与重新接入要求)维护 |

**结论**：需要显式启用的仅**一项**——REST API 认证（设环境变量）。加密与 CSRF
均默认无条件生效，不可关闭。

## 2. 启用建议（生产部署最小清单）

1. **启用认证（唯一手动步骤）**：
   - 在服务启动环境设置强随机值 `VF_SERVICE_HTTP_AUTH_TOKEN`（旧名
     `RK_WCFR_HTTP_AUTH_TOKEN` 仍可回退；建议 ≥32 字符）。
   - **使用 `--host` 绑定非回环地址时该变量为强制前提**：为空则 `HttpFacesServer::start`
     拒绝启动，进程非零退出（M4-2b，见 `docs/security/auth-model.md` §3.6）。
   - 说明：配置字段 `http.authToken` 未实现（已登记待 CONFIG 任务，见
     `auth-model.md` §2），token 只从环境变量读取。
2. **验证加密与 CSRF 已生效**（无需配置）：
   - 加密：`tests/win/test_face_database_encryption.cpp`（新库无明文特征、旧库可迁移）。
   - CSRF：`tests/win/test_http_faces_server.cpp`（跨站 Origin / `Sec-Fetch-Site: cross-site`
     → 403；同源与无头客户端 → 200）。
3. **明文回滚点（仅历史情况）**：本次迁移的明文副本是 `<数据库路径>.pre-encrypt.pending`，
   回读验证通过后**自动删除**，无需人工清理。若目录中已存在历史 `<数据库路径>.pre-encrypt`，
   迁移会以 `HistoricalBackupPresent` **中止**（不覆写、不删除）——先人工确认该副本的去留，
   再重新触发迁移。
4. **密钥备份**：DPAPI 密钥丢失 = 识别库不可恢复；纳入运维备份策略。
5. **日志审计**：定期确认日志/错误体不含 token 与密钥明文（脱敏纪律）。

## 3. 验收说明（本任务边界）

- 本任务（SEC-16）**仅形成方案与本地文档**（`SECURITY.md`、
  `docs/security/enablement-plan.md`、`scripts/security-policy-audit.js`），
  **不触发任何远端功能**：不推送、不改 GitHub settings、不接入 CI。
- **远端验证需另行授权**：GitHub Actions 门禁接入、真实进程下的 401/403 行为、
  加密落盘抽查、`SECURITY.md` 在远端仓库可见性等，均须在获得授权后进行。
- 本地门禁演示：`node scripts/security-policy-audit.js --ci` → RED（缺文件，退出码 1）
  → 补 `SECURITY.md` 与本文档后 → GREEN（退出码 0）。
