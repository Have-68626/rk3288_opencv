<!-- DOCSYNC_DOC
type=reference
status=living
as_of=2026-12-21
-->

# 文档索引

本索引覆盖仓库中的全部文档。**文档规范见 [DOC_STANDARD.md](DOC_STANDARD.md)**（元数据、放置规则、单一事实源、引用纪律）。

- 表内路径相对于本文件所在目录（`docs/`）；仓库根目录文件以 `../` 前缀标注。
- **状态**列取自各文档头部的 `DOCSYNC_DOC` 元数据块：`living` 长期有效 · `snapshot` 时点快照 · `frozen` 已冻结 · `placeholder` 占位。
- 新增文档后请同步登记本表——门禁会校验索引完整性。

## 高频 5 分钟直达

- 构建与测试：[guides/build-and-test.md](guides/build-and-test.md)、[构建约束](../AGENTS.md#essential-build-quirks)
- 活跃演进路线：[M1–M4 计划](plans/2026-12-05-vision-core-service-evolution-plan.md)、[审计修复总纲](specs/2026-12-21-audit-remediation-design.md)、[绿色便携包](plans/2026-12-06-portable-bundle-plan.md)、[文档治理](plans/2026-12-06-docs-governance-consolidation-plan.md)
- 架构与安全事实源：[ARCHITECTURE.md](architecture/ARCHITECTURE.md)、[auth-model.md](security/auth-model.md)、[safety.md](safety.md)
- 设备与便携验收：[rk3288-device-acceptance.md](guides/rk3288-device-acceptance.md)、[repository-storage-layout.md](guides/repository-storage-layout.md)

---

## 当前阅读路径

- **当前操作**：[构建与测试](guides/build-and-test.md)、[INT8量化](guides/int8-quantization.md)、[Android验证](guides/android-validation-tools.md)、[存储布局](guides/repository-storage-layout.md)。
- **目标设计**：architecture/designs保留架构边界；“未落地”与“未验收”不因代码接线或文档合并而解除。
- **历史证据**：plans中的snapshot、audits与research记录各自基线；当前状态优先沿接续链接查看，不拿旧测试数替代当前验收。
- **工具配置**：根助手镜像与角色入口保留路径；权限以 [AGENTS.md](../AGENTS.md) 为准。

## 规范与索引

| 文件 | 状态 | 说明 |
|---|---|---|
| `index.md` | living | 本文件 |
| `DOC_STANDARD.md` | living | 文档规范：元数据、放置、单一事实源、引用纪律 |

## 参考（长期有效）

| 文件 | 状态 | 说明 |
|---|---|---|
| `RK3288_CONSTRAINTS.md` | living | RK3288 目标设备画像与工程硬约束清单 |
| `RK3288_OPTIMIZATION.md` | living | RK3288 基准口径与优化方向（受控前提、判据阈值、降级阶梯、坑清单） |
| `capability-matrix.md` | living | 终端能力矩阵（产物、能力、限制） |

## architecture/

| 文件 | 状态 | 说明 |
|---|---|---|
| `architecture/ARCHITECTURE.md` | living | 5 条跨子系统架构契约（含合规总表——#1 的 4 类词法符号族已由 `check-raii-violations.py` 覆盖且 0 违规；`allocate/free`、`begin/end` 等族与 #2–#5 仍待推进） |
| `architecture/android-layer.md` | living | Android 层架构说明 |
| `architecture/cpp-engine.md` | living | C++ 核心引擎架构说明 |

## designs/

| 文件 | 状态 | 说明 |
|---|---|---|
| `designs/int8-quantization-design.md` | living | INT8 量化工具链架构设计 |
| `designs/personnel-enrollment-design.md` | living | 人员注册与权限系统顶层设计 |
| `designs/android-enrollment-design.md` | living | Android 端人员注册设计 |
| `designs/model-acquisition-import.md` | living | 模型获取与导入流程 |
| `designs/rk3288-fingerprint-integration-design.md` | living | RK3288 指纹/读卡外设接入设计（**未落地设计稿**，含未定论项） |
| `designs/assistant-terminal-vision.md` | living | 桌面助手终端产品愿景与关键决策（**未落地**：三节点拓扑、时间与顺序、设备锁、信息源离线分级、B站与微信桥） |
| `designs/linux-runtime-service.md` | living | Linux 运行时服务设计：范围、现状证据、9 项已定决策（0600+OpenSSL / XDG+UTF-8+libcurl / V4L2+SIGTERM）与 4a–4e 切分（**初版已落地**，真实摄像头／ARM 运行／systemd 实机未验收） |

## guides/

| 文件 | 状态 | 说明 |
|---|---|---|
| `guides/build-and-test.md` | living | 统一shell、构建目标/CTest筛选、E2E服务器与覆盖率前提 |
| `guides/build-coordination.md` | living | 固定构建配置、独占产品装配、分阶段验证与证据限制 |
| `guides/test-suite-coordination.md` | living | 本地七类套件选择、前置、串行互斥、退出码与可信汇总 |
| `guides/ci-local-mapping.md` | living | 本地套件/构建配置与 CI job 的对应、门禁差异与判读规则 |
| `guides/linux-service-deploy.md` | living | Linux 服务初版部署：构建安装、XDG/0600 配置、systemd 示例、验证与回滚（**未覆盖真机与 ARM 运行**） |
| `guides/int8-quantization.md` | living | 唯一输入配对、校准sidecar、预处理/几何与量化报告 |
| `guides/model-storage-and-consumers.md` | living | 模型父图、中间件、消费件与历史路径消费者导航 |
| `../app/README.md` | living | Android模块职责、真实测试源与构建入口 |
| `../scripts/README.md` | living | 辅助工具职责、规范构建/报告输出与Windows入口约定 |
| `guides/rk3288-device-acceptance.md` | living | RK3288 设备验收清单（人工执行） |
| `guides/android-validation-tools.md` | living | Android只读采样、离线流证据及APK/设备状态校验 |
| `guides/repository-storage-layout.md` | living | 本地工具、依赖、模型与证据布局及清理恢复边界 |
| `guides/audit-tools.md` | living | 显式输入的审查分派、区间评分与安全静态仪表盘 |
| `guides/windows-service/config.md` | living | Windows 服务配置格式、环境变量、加密与热重载 |
| `guides/windows-service/deploy_and_rollback.md` | living | Windows 服务部署与回滚指南 |
| `guides/windows-service/uat.md` | living | 用户验收测试场景清单 |
| `guides/windows-service/performance.md` | living | 性能验收口径与测量方法 |

## windows-web-spa/

| 文件 | 状态 | 说明 |
|---|---|---|
| `windows-web-spa/architecture.md` | living | 架构迁移说明（Win32 UI → 本地服务 + Web SPA） |
| `windows-web-spa/feature_parity.md` | living | Win32 旧 UI → Web SPA 功能对照清单 |
| `windows-web-spa/openapi.yaml` | — | REST API OpenAPI 规范（非 md，不在元数据要求内） |
| `windows-web-spa/config.schema.json` | — | Windows 配置 JSON Schema（非 md） |

## security/

| 文件 | 状态 | 说明 |
|---|---|---|
| `security/auth-model.md` | living | HTTP 认证模型（Bearer 令牌） |
| `security/face-db-encryption.md` | living | 人脸库加密（DPAPI + AES-256-GCM 版本化迁移） |
| `security/enablement-plan.md` | living | 安全能力启用计划与状态表（默认状态的唯一事实源） |
| `security/supply-chain-ledger.md` | living | 外部二进制来源账本（版本/许可证/摘要） |

## bsp/

| 文件 | 状态 | 说明 |
|---|---|---|
| `bsp/BSP_EVIDENCE_STATUS.md` | living | BSP 证据登记与合规结论（**不是**厂商 Release Note，仓库尚未保存该文件） |
| `bsp/kernel-config/README.md` | living | 内核配置说明 |
| `bsp/kernel-config/kernel.config` | — | 设备运行态内核配置快照（非 md） |
| `bsp/defconfig/rk3288_defconfig` | — | 内核基准配置（非 md） |

## 安全与流程

| 文件 | 状态 | 说明 |
|---|---|---|
| `safety.md` | living | 安全与高风险路径清单（人工授权合并检查引用） |

## tooling/

| 文件 | 状态 | 说明 |
|---|---|---|
| `tooling/claude-code-permission-approval.md` | living | 权限自动审批：弹窗规模实测、auto 模式诊断、`PermissionRequest` 官方规格、安全设计与验证方案 |

## plans/（当前待办）

| 文件 | 状态 | 说明 |
|---|---|---|
| `plans/2026-12-05-vision-core-service-evolution-plan.md` | living | 视觉识别核心与本地服务本体演进原子化执行手册（M1–M4：架构契约闭环、方案 A 内部 `vf` 中性化与后端插件化、SoA/SIMD 与共享 JPEG 提速、通用帧源/局域网强制鉴权/全端 CRUD/真后台隐藏预览，面向弱执行模型 SOP 版） |
| `plans/2026-12-21-audit-remediation-wave1-plan.md` | living | 全链路审计修复 Wave 1 实施计划（7 张原子卡：流作用域与 WS 安全、Store 原子写穿与 L1 能力配额、Win/Linux 共享入口 AssistantRuntime 装配与冒烟、运维脚本 ACL 与无障碍对齐、Android 进程级锁控制器/UTC+8/WS 并发加固，面向弱执行模型 SOP 版） |
| `plans/2026-12-21-audit-remediation-wave2-plan.md` | living | 全链路审计修复 Wave 2 实施计划（4 张原子卡：选项 A Windows 专属 `vf_service_guard` 便携隔离与具名事件优雅停止、安全内嵌管理页、共享 `/api/v1/service/*` 与 Linux 503 降级、Web 懒加载 `#/service` 页与 Cypress，面向弱执行模型 SOP 版） |
| `plans/2026-12-21-audit-remediation-wave3-plan.md` | living | 全链路审计修复 Wave 3 实施计划（4 张原子卡：Web 启动页明暗对比度与侧栏受控折叠、助手表单严格校验与 API 单测、Cypress 计算样式断言、Android `Theme.VfAssistant` 与 1920x1080 双态重做，面向弱执行模型 SOP 版） |
| `plans/2026-12-21-audit-remediation-wave4-plan.md` | living | 全链路审计修复 Wave 4 实施计划（5 张原子卡：Android 2A 人脸解锁事件桥、锁前 15s 在座复核、双机 P2P 导入与同步接线、RK3288 真机验收回填、文档事实/OpenAPI/台账与生成物空白收口，面向弱执行模型 SOP 版） |
| `plans/2026-12-06-portable-bundle-plan.md` | living | Windows / Linux 绿色便携包本地构建与分发实施计划（接续助手 Phase 1 与审计修复 Wave 1–2，不进 CI：3 波 6 张原子卡，覆盖便携双根路径、双端 COMPONENT vf_portable 与 2A ncnn、统一单入口启动器、四道硬门禁打包器、交互式体检引导向导 dev-wizard 与验收文档，面向弱执行模型 SOP 版） |
| `plans/2026-12-06-docs-governance-consolidation-plan.md` | living | 全仓文档治理收口与架构标准化实施计划（两阶段 6 张原子卡：M2-3b 后先做 G1 Loop 方案 A + G2 归档/version-freshness 治本/导航 + G3 语义收口；全演进线落地后做 G4 命名与契约目录标准化，面向弱执行模型 SOP 版） |

### 历史计划

已结束轮次与工具绑定的旧路径分列保留；历史测试数字不代替当前验收。

| 文件 | 状态 | 说明 |
|---|---|---|
| `plans/archive/2026-07-03-triple-refactor-plan.md` | snapshot | 三层重构实施计划 |
| `plans/archive/2026-07-04-governance-plan.md` | snapshot | 全项目治理实施计划 |
| `plans/archive/2026-07-06-architecture-governance-plan.md` | snapshot | 架构治理实施计划 |
| `plans/archive/2026-07-06-docs-compliance-plan.md` | snapshot | 文档合规推进计划 |
| `plans/archive/2026-07-18-win-ci-optimization-audit.md` | snapshot | Windows CI 优化审计 |
| `plans/archive/2026-07-18-win-ci-speedup.md` | snapshot | Windows CI 提速实施计划 |
| `plans/archive/2026-07-21-agent-guide-audit.md` | snapshot | 助手指南（AGENTS.md/CLAUDE.md）审计与镜像治理 |
| `plans/archive/2026-10-13-pr495-audit-remediation.md` | snapshot | PR #495 全量审计 62 项整改账本与验收边界 |
| `plans/archive/2026-10-13-pr495-review-fixes.md` | snapshot | PR #495 九项审查修复、回归与变异验证计划 |
| `plans/archive/2026-10-16-android-ncnn-build-remediation.md` | snapshot | Android ncnn 路径查找、消费方编译选项及双 ABI 编译/链接验证 |
| `plans/archive/2026-10-16-cypress-e2e-remediation.md` | snapshot | Cypress 启动恢复、34项 E2E、原覆盖率门槛与五组变异验证 |
| `plans/archive/2026-10-16-ffmpeg-kit-build.md` | snapshot | FFmpegKit x264/OpenSSL 双 ABI 自编译 AAR、来源与 APK 集成验证 |
| `plans/archive/2026-10-17-rtmp-lan-handoff.md` | snapshot | 双机推流实测结果、安全落点与接续命令 |
| `plans/archive/2026-10-17-rtmp-lan-validation.md` | snapshot | 双机局域网推流准备、候选APK与逐台设备验收边界 |
| `plans/archive/2026-10-17-cache-tools-integration.md` | snapshot | 缓存工具迁入方案；任务1–4工具与静态重建已实施，消费集成及原件退出保留边界 |
| `plans/archive/2026-10-17-cache-cleanup.md` | snapshot | A1合成夹具及A2编译缓存已清理；后续批次待确认 |
| `plans/archive/2026-10-18-temp-reuse-and-cleanup.md` | snapshot | 外部临时目录审计工具复用、证据保全与清理审批 |
| `plans/archive/2026-10-18-storage-reorganization.md` | snapshot | 瘦身报告复核、工具迁入、资产分类与清理；随 #496 合入 master |
| `plans/archive/2026-10-19-directory-optimization.md` | snapshot | R01—R06目录优化、独立全量重建及本地CI验收 |
| `plans/archive/2026-10-19-cyber-cricket-arena-benchmark-spec.md` | snapshot | 代码修复竞技靶场可行性、题目证据边界及裁判器验收草案 |
| `plans/archive/2026-10-20-test-suite-coordination-plan.md` | snapshot | 已批准套件统筹设计的 TDD 实施与实际验收；随 #498 合入 master |
| `plans/archive/2026-10-20-test-suite-hardening-plan.md` | snapshot | 统筹取消终态、复现信息与六组正式变异的第一批实施；随 #498 合入 master |
| `plans/archive/2026-10-21-build-coordination-plan.md` | snapshot | B01/B02实施结果、最终构建与测试报告位置及未验收边界 |
| `plans/archive/2026-10-21-test-suite-expansion-plan.md` | snapshot | R04—R09原生计数、CI证据、真实回环契约、规则与环境加固及资产预检边界 |
| `plans/archive/2026-11-05-linux-restoration.md` | snapshot | Linux 恢复阶段 1–3：三处修复、`unit-tests` 转阻断、`linux` 全量构建与 `linux-arm-cross` job 及验证边界；阶段 4 另行交付（见设计文档） |
| `plans/archive/2026-12-01-tech-debt-and-architecture-remediation-plan.md` | snapshot | 全仓技术债治理与架构重构实施计划（Stage 1–6：核心引擎、Android、Web SPA、Win/Linux 服务、工具链/CI 与文档治理专项 + 长期架构演进） |
| `plans/archive/2026-12-04-pr501-closure-and-post-stage6-evolution-plan.md` | snapshot | PR #501 合并前收口修复（Web E2E 回归 + 6 Important / 6 Minor）与 Post-Stage 6 后续演进任务执行手册（面向弱执行模型并行/串行编排） |
| `plans/archive/2026-12-06-assistant-terminal-phase1-plan.md` | snapshot | 个人桌面助手终端 Phase 1 实施计划（15 张任务卡实施记录；验收缺陷与遗留缺口转入 2026-12-21 审计修复总纲） |
| `plans/archive/2026-12-21-assistant-lock-unlock-escape-plan.md` | snapshot | 桌面助手锁屏 A 组修复实施计划（A-Fix-1/2/3 已提交，A-Fix-4 真机复测转入总纲 Wave 4） |
| `plans/archive/int8-quantization-plan.md` | snapshot | INT8 量化实现计划（任务级） |

## specs/

| 文件 | 状态 | 说明 |
|---|---|---|
| `specs/2026-12-05-vision-core-service-evolution-design.md` | living | 已定稿：视觉识别核心与本地服务本体演进设计（M1–M4：方案 A 内部 `vf` 中性化与兼容桥、1B 局域网强制鉴权、2A 真后台遮蔽文字、3A-2 Android `renameUserId`、3B-1 独立 `#/persons` 页） |
| `specs/2026-12-06-assistant-terminal-phase1-design.md` | living | 个人桌面助手终端 Phase 1 设计（路径 A 衔接 M1–M4：Android 隔离模块、无墙钟三节点加密 WS 与冲突副本同步、含传统黄历的 4 类基础信息流、高控自研锁屏含开机自启与双保底、大模型/工业视觉 L0–L2 能力接缝） |
| `specs/2026-12-06-portable-bundle-design.md` | living | Windows / Linux 绿色便携包本地构建与分发设计（接续助手 Phase 1，不进 CI：`COMPONENT vf_portable` 组装、默认便携 `data/` 双根解析、统一单入口启动器、Linux 1A 极简依赖、2A 双端 ncnn、四道硬门禁与交互式体检引导向导） |
| `specs/2026-12-06-docs-governance-consolidation-design.md` | living | 全仓文档治理收口与架构标准化设计（两阶段零干扰：M2-3b 后先执行 G1 Loop 方案 A + G2 归档/version-freshness 治本/导航 + G3 语义收口；全演进线落地后执行 G4 命名与契约目录标准化） |
| `specs/2026-12-21-audit-remediation-design.md` | living | 全链路审计修复总纲：Win 运行时/服务管理、Web/Android UI 重做、安全与数据修复、既有缺口与文档验收四波设计 |

### 历史规格（已合入，snapshot）

| 文件 | 状态 | 说明 |
|---|---|---|
| `specs/archive/2026-07-03-triple-refactor-design.md` | snapshot | 三层重构设计（Engine/FramePipeline/HttpFacesServer 值流管线） |
| `specs/archive/2026-07-04-governance-plan-design.md` | snapshot | 全项目治理计划设计 |
| `specs/archive/2026-07-06-architecture-governance-design.md` | snapshot | 架构治理设计（5 条契约的**目标**定义） |
| `specs/archive/2026-10-20-test-suite-coordination-design.md` | snapshot | 已批准的本地套件统筹设计：选择、前置、互斥、失败传播及可信汇总（随 #498 合入） |
| `specs/archive/2026-10-20-test-suite-hardening-design.md` | snapshot | 第一批统筹加固的终态、元数据白名单与变异判据（随 #498 合入） |
| `specs/archive/2026-10-21-build-coordination-design.md` | snapshot | 固定构建配置、产品依赖与独占发布的 B01/B02 设计（随 #498 合入） |
| `specs/archive/2026-10-21-build-resource-coordination-design.md` | snapshot | B04 资源预算、串行互斥、Job 计量与超限回收设计（随 #498 合入） |
| `specs/archive/2026-10-17-rtmp-hidden-preview-design.md` | snapshot | 实机推流隐藏预览设计与 M4-5 正式功能落地记录（剩余真机项由 1205 计划跟踪） |
| `specs/archive/2026-12-20-assistant-lock-unlock-escape-design.md` | snapshot | 桌面助手锁屏 A 组修复设计（已并入 2026-12-21 审计修复总纲） |

## audits/（历史归档）

保留原始基准、来源与失败边界；按日期查阅，不据旧报告推断当前实现。

| 文件 | 状态 | 说明 |
|---|---|---|
| `audits/archive/2026-10-17-rk3288-runtime-feedback.md` | snapshot | 双机推流实测、资源采样及开发改进反馈 |
| `audits/archive/2026-10-19-directory-optimization-result.md` | snapshot | R01—R06落地、规范重建、真实/桩通道与恢复证据 |
| `audits/archive/2026-10-19-post-rebuild-hygiene-result.md` | snapshot | 重建后旧编译输出清理、历史文档归档及资产保护与验证边界 |
| `audits/archive/2026-10-19-legacy-build-retirement-result.md` | snapshot | 三个旧构建根、历史缓存专批退出、必要输入迁置及重验边界 |
| `audits/archive/2026-09-15-documentation-audit.md` | snapshot | 全项目文档审计报告（门禁基准失效根因、真实错误清单、遗留问题） |
| `audits/archive/2026-10-17-cache-inventory.md` | snapshot | 本地缓存盘点、删除候选、保留与入库归档清单 |
| `audits/archive/2026-10-17-cache-cleanup-A.md` | snapshot | A1/A2实际删除清单、空间变化与执行后完整性核对 |
| `audits/archive/2026-10-17-repository-storage-slimming.md` | snapshot | 仓库大目录占用、可清理候选、复用与存放规范建议 |
| `audits/archive/2026-10-18-storage-reorganization-result.md` | snapshot | 存储整理执行、保全映射、FFmpegKit独立重建与合入边界 |
| `audits/archive/2026-10-18-temp-reuse-result.md` | snapshot | 外部临时目录复用、历史证据归档与删除边界 |
| `audits/archive/2026-10-18-auxiliary-tools-remediation.md` | snapshot | 辅助工具缺测判据、失败传播、脱敏及行为回归整改 |
| `audits/archive/2026-10-18-documentation-remediation.md` | snapshot | 文档十项修订、事实源收敛、历史轮次与退出验收 |
| `audits/archive/2026-10-19-directory-organization-audit.md` | snapshot | 目录职责、路径消费者、忽略目录分类及渐进整改顺序与验收 |
| `audits/archive/AUDIT_REPORT.md` | frozen | 全项目审计报告（2026-07-04，综合评分 2.9/5，38 项发现） |
| `audits/archive/AUDIT_RESULT.md` | frozen | 针对《重构洞察.txt》的逐条验证结果 |
| `audits/archive/GITHUB_SCAN_AUDIT.md` | frozen | GitHub 安全与质量扫描审计（CodeQL + Dependabot，2026-07-05） |
| `audits/archive/GOVERNANCE_VERIFICATION.md` | frozen | 架构治理落地验证报告（2026-07-05） |
| `audits/archive/GOVERNANCE_EXECUTION_AUDIT.md` | frozen | 治理执行审计（基准 master@4b4e0e2，2026-07-19） |
| `audits/archive/REMOTE_BRANCH_AUDIT.md` | frozen | 远程分支审计与清理记录（2026-07-06） |

## research/（时点快照）

拆分自 [DEVELOP.md](../DEVELOP.md) 附录（2026-07-05），DEVELOP.md 中仅保留指向这些文件的锚点。

| 文件 | 状态 | 说明 |
|---|---|---|
| `research/appendix-b.md`、`research/appendix-c.md`、`research/appendix-d.md`、`research/appendix-e.md`、`research/appendix-f.md`、`research/appendix-g.md` | snapshot | 历史调研附录（2026-09-16 前置附表，共 6 份；拆分自 DEVELOP.md 附录，DEVELOP.md 中仅保留锚点） |
| `research/opensource-benchmark-2026-09-16.md` | snapshot | 开源对标调研（核实版）：重复开发 / 独有 / 可借鉴三分类与行动建议 |
| `research/opensource-integration-feasibility-2026-09-16.md` | snapshot | 开源代码可集成性评估：四档可行性分级、语言适配矩阵、不建议清单、32 位移植代价 |
| `research/rk3288-device-capability-survey-2026-09-17.md` | snapshot | 目标机实测画像与视频管线能力：外设识别、硬解上限（1080p≈31fps / 720p≈55fps）、spacedesk 路径诊断 |

## 仓库根目录

| 文件 | 状态 | 说明 |
|---|---|---|
| `../README.md` | living | 项目简介与快速开始 |
| `../DEVELOP.md` | living | 系统架构、构建、测试、工作流规范 |
| `../CREDITS.md` | living | 完整依赖清单与模型台账 |
| `../SECURITY.md` | living | 安全策略与漏洞报告渠道 |
| `../CHANGELOG.md` | living | 变更记录（Keep a Changelog 格式） |
| `../AGENTS.md` | living | AI 协作规则事实源：任务权限、构建约束、模型/证据边界及 CI |
| `../CLAUDE.md` | living | Claude Code 简短入口；规则引用 AGENTS.md，共享事实块接受镜像校验 |
| `../.claude/CLAUDE.md` | living | Claude Code 子目录指南（graphify 触发 + 记忆系统指针） |
| `../cache/README.md` | living | `cache/` 落盘规范：可复用内容的唯一根目录、分类、删除代价与重建命令 |
| `../scripts/ffmpegkit/README.md` | living | FFmpegKit固定来源、离线原生/Java重建与AAR静态打包 |
| `../scripts/audit/README.md` | living | 审计工具入口、来源与回归命令 |

## 子系统说明（各自目录内）

| 文件 | 状态 | 说明 |
|---|---|---|
| `../web/README.md` | living | Web SPA 构建、测试与产物路径 |
| `../tests/fixtures/rtmp/README.md` | living | Android RTMP 合成边界行为测试、精准变异与验收范围 |
| `../src/service/third_party/civetweb/LEDGER.md` | living | CivetWeb 供应链台账 |
| `../deps/qualcomm_snpe/README.md` | — | 第三方依赖说明（**豁免**元数据要求） |
| `../deps/rk_mpp/README.md` | — | 第三方依赖说明（**豁免**元数据要求） |
| `../src/service/third_party/civetweb/LICENSE.md` | — | 第三方许可证（**豁免**元数据要求） |

## 工具配置（豁免元数据要求）

`.claude/agents/` 下的 4 份 agent 定义（`android.md`、`cpp.md`、`web.md`、`win.md`）是工具配置而非项目文档，不参与文档规范。

> **未入库的工作台账**：仓库根目录另有 `FULL_PROJECT_AUDIT_2026-07-22.md` 与
> `CLAUDECODE_DEEPSEEKV4FLASH_GOVERNANCE_TASKS_2026-07-22.md` 两份大型工作文档，
> 其文件头自述不进入版本控制，因此未被 git 跟踪、不受文档门禁约束，也不登记在本索引中。
