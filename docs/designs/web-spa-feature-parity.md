<!-- DOCSYNC_DOC
type=design
status=living
as_of=2026-12-28
-->

﻿# 功能对照清单（Win32 UI → 浏览器 SPA）



本清单用于保证新方案覆盖旧版 Win32 客户端全部功能点，并作为验收与迁移跟踪依据。旧版 Win32 客户端及其 target 已于 Task 4a-2 下线，本表保留为历史迁移对照。

状态口径：“已迁移”表示后端路由和对应 SPA 交互已接线，不表示已完成真机 UAT、性能验收或所有异步动作的最终结果确认。

| 功能点 | 旧入口（Win32） | 新入口（Web） | 后端 API | 状态 | 备注/差异 |
|---|---|---|---|---|---|
| 启动/退出服务 | 旧版 Win32 窗口（已下线） | 运行 `win_local_service.exe` + 浏览器访问 | `GET /api/v1/health` | 已迁移 | 旧版为 Win32 窗口（已随 Task 4a-2 下线）；新版为本地服务进程 |
| 服务启停管理 | 无（随旧窗口启停） | 服务管理页（计划 W2-4） | `GET /api/v1/service/status`、`POST /api/v1/service/start` / `stop` / `restart` | 后端已迁移（W2-3） | Admin 作用域（L0/L1 返回 403）；Windows 经 `ServiceGuardClient` 携带 `X-VF-Guard-Token` 转调 `vf_service_guard` 回环控制 API；Linux 与未配置/不可达统一返回 `503 service_guard_unavailable`（Linux 由启动器直接管理）；服务侧从 `VF_SERVICE_GUARD_PORT` + `VF_SERVICE_GUARD_TOKEN_FILE` 读取配置，守护注入该环境变量的衔接待便携包计划补齐 |
| 健康检查 | 无单独入口 | 顶部状态区 | `GET /api/v1/health` | 已迁移 | 仅监听 127.0.0.1 |
| OpenAPI 文档 | 无单独入口 | 直接访问接口 URL | `GET /api/v1/openapi` | 后端已迁移 | 另保留 `/openapi.json` 兼容；当前 SPA 未提供专用链接 |
| 基础设置：主题 | 无（跟随系统/无） | 设置页 → 基础设置 |（浏览器本地） | 已迁移 | 存储于浏览器本地偏好；不写入后端配置 |
| 基础设置：语言 | 无 | 设置页 → 基础设置 |（浏览器本地） | 已迁移（M4-4：全站中英双语） | zh-CN / en-US；导航、页面标题与主要操作文案随 `prefs.language` 切换；英文词典按需动态加载（不进入首屏主包） |
| 基础设置：启动页 | 无 | 设置页 → 基础设置 |（浏览器本地） | 已迁移 | 影响 SPA 启动时跳转 |
| 高级设置：API 超时/日志级别/缓存策略 | 无 | 设置页 → 高级设置 |（浏览器本地） | 已迁移 | 其中 API 超时/缓存策略作用于前端请求 |
| 后端设置：配置读取（脱敏） | 读取 INI | 设置页 → 后端设置（查看） | `GET /api/v1/settings` | 已迁移 | 敏感字段脱敏输出 |
| 后端设置：配置写入（热生效） | 通过按钮“应用显示/应用相机”等写 INI | 设置页 → 后端设置（保存） | `PUT /api/v1/settings` | 已迁移 | 写入到 `%APPDATA%\\rk_wcfr\\config.json` 并热重载 |
| 相机选择/切换 | 相机下拉 + “应用相机”按钮 | 预览页 → 摄像头设备 | `GET /api/v1/cameras` + `PUT /api/v1/settings` | 已迁移 | 通过写入 `camera.preferredDeviceId` 与采集规格触发后端应用 |
| 分辨率/FPS 切换与能力校验 | 分辨率/帧率下拉 + “应用相机” | 预览页 → 分辨率/FPS | `GET /api/v1/cameras` + `PUT /api/v1/settings` | 已迁移 | 后端保留“失败回滚/错误原因”口径 |
| 翻转 X/Y | 复选框 | 预览页 → 翻转 X/Y | `PUT /api/v1/camera/flip` | 已迁移 | 运行时生效（当前未持久化到配置） |
| 人脸识别结果 JSON | 无独立页（在日志/叠加绘制体现） | 结果页（顶栏「人脸结果」，`#/faces`） | `GET /api/faces` / `GET /api/faces/stream` | 已迁移 | SSE 另兼容 `/api/v1/faces/stream`；OpenAPI 已描述 `/api/faces`、`/api/v1/faces` 及其 stream 变体 |
| 人员图库管理（列表/删除/重命名） | 无 | 人员库页（顶栏「人员库」，`#/persons`） | `GET /api/v1/persons`、`DELETE/PATCH /api/v1/persons/{id}` | 已迁移（M4-3c） | 展示 personId / 样本数 / 更新时间；删除需二次确认；重命名冲突（409）提示且保留列表；与「人脸结果」当前帧快照物理隔离 |
| 预览画面 | 预览子窗口（D3D11） | 预览页 | `GET /api/v1/preview.mjpeg` / `GET /api/v1/preview.jpg` | 已迁移 | 通过 MJPEG 输出预览（浏览器直接显示）；服务端 `--headless` 模式下禁用叠加绘制与 JPEG 缓存，上述两预览端点返回 `503 headless_no_preview`（Web 端友好文案待后续收口） |
| 注册（Enroll personId） | personId 输入框 + “注册”按钮 | 预览页 → 注册 personId | `POST /api/v1/actions/enroll` | 已迁移 | API 成功只表示注册请求已受理，实际采样在帧管线异步完成 |
| 清空人脸库 | “清空库”按钮 | 预览页 → 清空库 | `POST /api/v1/actions/db/clear` | 已迁移 | API 成功只表示清库命令已受理 |
| 模型状态与重载 | 无独立统一入口 | 设置页 → 模型状态 | `GET /api/v1/models` / `POST /api/v1/models/reload` | 已迁移 | 显示已配置、已加载、缺失或失败状态 |
| 打开隐私设置 | “隐私设置”按钮 | 预览页 → 打开隐私设置 | `POST /api/v1/actions/privacy/open` | 已迁移 | |
| 运行稳定性/Soak/性能报告 | 命令行参数 + 最小化运行 |（不需要 UI） |（保留 CLI） | 已迁移 | M4-2a：`win_local_service` 的 `main()` 支持 `--config/--port/--source/--headless` 等参数（CLI > 环境变量 > config.json）；`--host` 的绑定鉴权在 M4-2b 生效，`--headless` 预览禁用闭环在 M4-10 生效（预览端点返回 `503 headless_no_preview`，`/api/v1/faces` 与 SSE 不受影响），`--webroot` 仅解析待接线。Soak/性能仍由独立 CLI（如 `inference_bench_cli`）承担 |
