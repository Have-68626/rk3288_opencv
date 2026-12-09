<!-- DOCSYNC_DOC
type=design
status=living
as_of=2026-12-09
-->

# Android 端人员注册设计（目标 vs 已落地）


**状态**: 部分落地。核心数据层与注册会话已实现并有单测覆盖；**注册 UI、冷启动恢复与逐帧特征源（#1）均已接线**——`NativeFaceBridge.startEnrollmentCapture` + `onEnrollmentFrame` 回调把逐帧 (embedding, box, landmarks, 质量指标) 喂进 8 样本会话。原「**缺 native 逐帧特征源**」这一 Blocker 的证据**已不成立**；但**真机闭环验收仍未做**（见 §3），故不得据此宣称注册闭环已在设备上可用。

**范围**: Android App（`src/java/com/example/rk3288_opencv/` 与 JNI `src/cpp/jni/native_face_bridge.cpp`）。

**与顶层设计的关系**: 本文只描述 **Android 现场端**的实现边界，不重述人员域、RBAC/ABAC、审计、双端同步等目标模型；那些内容以 `docs/designs/personnel-enrollment-design.md` 为准。顶层设计 §1.1 中“Android 加密模板存储工具”一行，本文给出截至当前的准确状态。

> 本文引用的代码位置一律用符号名，不用行号——行号会在下一次改动后失真（本文件此前即因行号漂移而整表失准）。

## 1. 目标 vs 已落地（总表）

| 能力 | 目标 | 状态 | 本地证据 / 边界 |
|---|---|---|---|
| 加密模板仓库 | 模板向量加密落盘、人员主数据与模板分离 | **已落地** | `AndroidEnrollmentRepository` + `FeatureTemplateEncryptedStore`（AndroidKeyStore + AES-GCM）；注册表 `face_registry_v1.dat` 只存元数据，不含向量 |
| 注册表落盘崩溃安全 | 中断不丢索引、可自愈 | **已落地（自愈有边界）** | `persistRegistry` 阶段替换 + `.tmp`/`.bak` 恢复；单行损坏跳过隔离（并使枚举不完整）；**A8 起自愈只剩 `remove` 一条路**（`add` 自身以枚举完整性为前置、不完整即拒，不再「顺带清除坏行」），边界见 §2.1「容错」第二条 |
| 八样本注册会话 | 采样门槛 + 姿态配额 + 均值模板 | **已落地（任务 17）** | `EnrollmentSession`：8 样本、正4/左2/右2，L2 归一均值模板 |
| 重复人保护 | 拒绝重复注册 | **已落地** | `EnrollmentSession` 与现有模板 cosine ≥ 0.55 判 `DUPLICATE_PERSON`；仓库侧 `DUPLICATE_USER`；判重前先过「枚举完整性」门（`ListResult.isEnumerationComplete()`） |
| 模板加解密落盘 | 由仓库闭环完成 | **已落地** | `AndroidEnrollmentRepository.add/remove/readTemplate/list/get` 接线加密存储 |
| JNI 管线桥 | Android 端能真实检测/识别 | **已落地（P1-2 修复）** | `NativeFaceBridge` 10 个 native 方法；`loadProfile` 仅校验/暂存，`activateRuntime` 决定 `effective` |
| 模型管理器 | 用户导入 ZIP、校验、原子启用 | **已落地** | `FaceModelManager.importZip`，详见 `docs/designs/model-acquisition-import.md` |
| 注册 UI 接线 | 把会话接到预览页/注册按钮 | **已接线（任务 18）** | `MainActivity.bindModelManagementUi` 绑定注册按钮 → `MainActivity.showFaceRegisterDialog` / `MainActivity.startEnrollment`；会话于 `MainActivity.startEnrollment` 内构造，完成时经 `AndroidEnrollmentRepository.add` 落盘 |
| 注册闭环（逐帧特征源） | 预览帧喂入 8 样本会话并完成采集 | **已接线（#1）；真机未验收** | `MainActivity.startNativeEnrollmentCapture`（调用 `NativeFaceBridge.startEnrollmentCapture`）→ native `onEnrollmentCaptureSample` → 回调 `MainActivity.onEnrollmentFrameFromNative` → `MainActivity.feedEnrollmentSample`；JNI 已暴露逐帧 embedding/几何/质量指标。⚠️ 开启失败（无 Engine / 模型未激活）或判重门不过时仍恒停在 0/8，详见 §3 |
| 冷启动恢复 | 重启后恢复已注册库/激活态 | **已落地（任务 18）** | `MainActivity.restoreActiveProfileOnStartup`（由 `MainActivity.onCreate` 调用）：先重建图库 → `replaceGallery`，再读 `active_profile` → `activate` 回放激活 |
| 低版本（API < 23）只读降级 | 只读预览 + 注册入口禁用 | **已落地** | 写操作返回 `UNSUPPORTED_PLATFORM`；`list/get` 读取放行 |
| 双端模板互通 | Android/Win 模板直通 | **未实现（研究项）** | 顶层设计 §8.7；当前不假设直通 |

> 口径提醒：上表“已落地”指代码与单测层面成立，**不等于**已在真机完成注册/重启/识别/删除闭环；真机验收见 `docs/guides/rk3288-device-acceptance.md`。

## 2. 已落地设计

### 2.1 加密模板仓库 `AndroidEnrollmentRepository`（任务 16）

当前生产由 `MainActivity.routeGalleryForActiveProfile` 选择空间，注册仓库和显示名使用同一 `templateSpaceId`，以 `AndroidEnrollmentRepository.templateSpaceDir` 为路径事实源：

| 空间 | 模板目录 | 显示名目录 |
|---|---|---|
| 空ID，旧版兼容 | `files/face_templates/` | `files/face_names/` |
| 非空64位小写十六进制ID | `files/face_templates/spaces/<id>/` | `files/face_names/spaces/<id>/` |

模型切换先切到相应空间，再恢复/替换图库；空ID只兼容旧目录，不代表不同模型可共用模板。不得跨空间复制旧模板或自动搬库；预处理变更（包括MobileFaceNet旧mean=0）须在新非空空间重新登记，迁移边界见[供应链账本](../security/supply-chain-ledger.md#f32mobilefacenet-指定父链与迁移)。备份、删除与恢复以选定空间为单位，不能只处理默认根目录。

下列文件名相对于所选模板目录；`forDefaultGallery` 仅表示旧默认作用域：

- `face_registry_v1.dat` —— gallery 级单表注册表，记录**元数据**：`hex(userId) mv sv templateFileSize templateFileSha256Hex createdAtMs`，**不含任何生物特征向量**。
  **格式（A8 起为 FREG2）**：首行魔数 `FREG2`、第二行 `COUNT N`、其后 N 行六字段记录、末行 `END N`（空表真实内容为 `FREG2\nCOUNT 0\nEND 0\n`）。旧版 `FREG1`（仅魔数 + 若干六字段行，**无**条目数与结束标记）仍**读取兼容**、不自动判重，下次写入即升级为 FREG2。文件名沿用 `face_registry_v1.dat`，**版本以首行魔数区分**；首行既非 `FREG1` 也非 `FREG2` 判 `CORRUPTED`。六列仍为**位置式、列名不落盘**。
  ⚠️ 第 4/5 列的字段原名 `ciphertextSize`/`ciphertextSha256Hex` 名实不符：实际存的是**整个加密模板文件**（envelope 全量 = 头 64B + 密文 + tag）的字节数与 SHA-256，**不是**纯密文段。该改名**已实施**——`AndroidEnrollmentRepository.Entry` 字段及读点（含 `MainActivity` 的**展示读点**，只读 `e.templateFileSize`、不读摘要列）均已改用现名 `templateFileSize`/`templateFileSha256Hex`，且**不需要数据迁移**（注册表是**位置式六列文本、列名不落盘**）。字段语义以 `AndroidEnrollmentRepository.Entry` 的注释为准。
- `u_<sha256(userId)>.bin` —— 每人加密模板，由 `FeatureTemplateEncryptedStore` 以 AndroidKeyStore + AES-GCM 落盘。

关键设计取舍：

- **模板加密、注册表明文**：敏感的是向量；模板文件名是 userId 的 SHA-256，没有注册表无法反推，因此索引必须依赖一张表；低版本无 Keystore AES-GCM 时，明文注册表仍能支撑“只读预览”。
- **userId 用 hex 可逆编码而非哈希（明文档化取舍）**：为在低版本展示人员标识；若后续要求不可逆，需放弃 `list` 展示或改为单向派生，不能只改编码一处。**该取舍仍然成立**——见下一条的保护边界。
- **显示名加密（任务 B，2026-09-16）**：显示名**不再**以明文存于 SharedPreferences，改由 `PersonDisplayNameStore` 加密存于所选显示名目录下的 `n_<sha256(personId)>.enc`（空ID默认根与非空空间目录见上表）（KeyStore AES-GCM，**独立密钥** `person_name_aes_gcm_v1` + **独立 AAD 域**，与模板文件互不可换用）。**三者各自的边界**：注册表 `face_registry_v1.dat` 只存 userId 等元数据、**不含显示名**；显示名加密存于上述目录；模板向量加密存于上表所选模板目录。⚠️ `userId` 仍是可逆编码，故**不得**宣称「人员 PII 全部加密」。
- **显示名生命周期（任务 B）**：采集期**仅存内存**；**注册提交（`add` 落盘）成功后即加密写入**，与图库替换结果**解耦**——图库替换失败**不回滚**显示名，否则「模板已落盘但图库替换失败」的人会永久丢失显示名（A1 审计 P3-3 修正）。因此取消/失败**不会留下残留**（此前是先写 SharedPreferences 再采集，取消/失败都不清理）。旧明文键经一次性迁移清除，顺序为「加密 → **验证密文可读** → 删原值」，失败保留原值待重试。API<23 或密钥不可用时返回 `UNSUPPORTED_PLATFORM` / `KEYSTORE_ERROR`，**绝不回落明文**，UI 降级显示 personId。密钥刻意**不设** `setUserAuthenticationRequired(true)`：设了则只能在「已设置安全锁屏」的设备上生成，且锁屏变更会令其不可逆失效。
- **人员重命名（M4-3b）**：`AndroidEnrollmentRepository.renameUserId(oldUserId, newUserId)` 在目录锁内先校验注册表枚举完整性（与 `add` 同口径）与目标不冲突，模板以旧 AAD（`sha256(oldUserId)||mv||sv`）解密后按新 AAD 重加密写入 `u_<sha256(newUserId)>.bin` 并**回读校验**，随后原子持久化更新后的 FREG2 条目，成功后才删除旧模板；任一步失败回滚新写入的孤儿密文并保留原条目/原模板，明文缓冲在 `finally` 清零。`PersonDisplayNameStore.rename` 同理按 `NAM0||sha256(personId)` 重加密显示名、回读校验后清理旧 `.enc` 与 `.bak`。**严禁对 `.bin`/`.enc` 做文件系统裸改名**——AAD 绑定旧 id，裸改名会使新身份永久无法解密。UI 入口在人员管理弹窗「重命名人员…」，成功后调用 `refreshGalleryFromRepository` 重建运行中图库。
- **显示名文件的摘要暴露（如实记录，不做安全表演）**：显示名文件的**文件名与 AAD 都明文含 `sha256(personId)`**，理论上可对低熵 personId（姓名/工号）做字典反查。但**真正的短板是注册表本身**——`face_registry_v1.dat` 用**可逆 hex** 存 userId，能读到显示名文件的攻击者必然也能读到注册表，从中直接还原 personId。故给文件名加盐**不构成实质改进**（盐只能与数据同处一地）。**真正的修复路径**是让注册表不再存可逆 userId，改存不可逆随机 id——而任务 B 引入的加密显示名存储恰好使这条路可行（人可读标签已不再依赖 userId）。属**独立设计变更**，未在本批实施。
- **降级与旧数据（API<23）**：AndroidKeyStore 的 **AES/HMAC 支持自 API 23 起**（更早版本只提供 RSA/EC），故本项目在 API 21–22 上**无法直接复用现有 AES-GCM 方案**。
  ⚠️ **但不得据此断言「这些设备没有密钥保护、且没有替代方案」**：Android Keystore provider **自 API 18 即存在**，硬件保护程度取决于设备与算法；`androidx.security:security-crypto` 的 `MasterKey` 被弃用**本身**也不能证明所有替代路径都不安全——例如「用 Keystore 中的 RSA 密钥包裹随机 AES 密钥」在 API 18+ 即具备可行性。
  **准确表述（本项目的立场）**：**本项目尚未实现并验证**适用于 API 21–22 的替代加密方案，因此**不启用**该 API 级别的显示名加密持久化，也**不回落到新增明文**；UI 使用 `personId`。
- **历史明文键：默认保留 + 用户确认后清除（已决策）**：**不在启动、升级或迁移失败时自动删除**。检测到历史键时提示「本设备仍保留未加密的历史显示名，当前不用于展示，可手动清除」；清除需**二次确认**（明确「显示名不可恢复，人员 ID 和模板不受影响」）；**仅删除显示名对应键，禁止清空整个 SharedPreferences**；`commit()` 落盘成功后才提示完成。
  理由：保留是**避免未经同意丢失数据**，**不是**低估历史 PII 风险——而是把它当作**兼容旧数据的明确例外**。**只要历史键存在，就不得宣称「设备上已无明文 PII」**；「注册功能在 API<23 不可用」也不能替代对其他写入路径的检查（已核查：全仓除 `PersonDisplayNameStore.save`（加密）外，**无其他显示名写入路径**）。
- **并发**：按规范化 `scopeDir` 路径共享静态锁，串行化同目录多实例的 `add/remove/readTemplate/list/get`。
- **容错**：单行损坏（或 `END` 后多余记录、重复 userId）跳过并计数（`skippedLineCount`），状态码仍为 `OK`；仅文件头损坏（首行魔数既非 `FREG1` 也非 `FREG2`）或整体不可读才判 `CORRUPTED`/`IO_ERROR`。⚠️ 被跳过的坏行使枚举**不完整**（`ListResult.complete=false`）。**A8 起 `add` 不再是自愈路径**：它**自身**以枚举完整性为前置，注册表不完整即返回 `CORRUPTED`、不写任何字节；`persistRegistry` 仍只序列化**传进去的**条目（坏行不在其中），故**自愈只剩一次成功的 `remove`**（重写注册表、顺带清除坏行并升级为 FREG2）。
  ⚠️ **自愈边界（如实；A8 更新）**：注册路径的判重门（`EnrollmentSession.fromRepository` → `ListResult.isEnumerationComplete()`）在枚举**不完整**时对**每一帧**样本返回 `REPO_UNAVAILABLE` —— 不完整不只指「有坏行」：FREG2 缺 `COUNT`/`END`、数据行数与 `COUNT` 不符、有重复 userId、`END` 后有多余记录、整表被截断，或枚举取自**不可自动采用的副本**（旧版 FREG1 副本、或截断/损坏的 FREG2 副本，仅只读查看）—— **任一**都使 `isEnumerationComplete()` 为 false。（注：旧版 **FREG1 主文件**在无坏行时仍判完整、可继续注册并在下一次写入升级为 FREG2；但 FREG1 无 `COUNT`/`END`，行边界截断无法被察觉，属残余风险。）会话因而永远集不满 8 样本 ⇒ 经 UI 的 `add` **不可达**；且 A8 起 `add` **自身**也以完整性为前置而拒绝，**`add` 这条自愈路已完全切断**。`remove` 的 UI 入口（`MainActivity.showPersonManagementDialog`）按 `list().entries` 列条目：注册表**没有任何可解析条目**（全部行损坏、或 FREG2 被截断到读不出条目）时 `entries` 为空 ⇒ 列表里**没有任何可删条目**。**但该死角已有应用内恢复出口**：`MainActivity.promptRegistryRecovery`（经 `confirmQuarantineRegistry` 二次确认 → `quarantineRegistry`）调用仓库层 `AndroidEnrollmentRepository.quarantineCorruptRegistry()`，把当前注册表工件（`dst`/`.bak`/`.tmp` 三者凡存在者）**改名旁置**为 `<原名>.corrupt.<ts>`（**绝不删除**、原字节完整保留）并新建空的 FREG2 表，结果回传旁置文件的**绝对路径**供事后手工取回。⚠️ 须区分「**有出口**」与「**自动修复**」：该入口只在注册表「**没有任何可用条目**」时触发 —— `status != OK`（头损坏 `CORRUPTED` / 整体不可读 `IO_ERROR`），或 `entries` 为空且枚举不完整（全新安装的空表 `complete==true`，故**不**被误判为损坏）；仍有可解析条目时返回 `INVALID_ARGUMENT`。旁置**不还原**任何损坏条目（新表为空），只能经该入口或 `remove`（有可删条目时）推进。
  ⚠️ 判据「枚举是否完整」＝ `ListResult.isEnumerationComplete()`（即 `status==OK && complete`）。⚠️ 另：它仍**不足以**完全支撑「可安全用作判重依据」——从副本（`.tmp`/`.bak`）恢复时，只要该副本自身是一条**自洽的完整 FREG2**（`COUNT`/`END` 一致）即被采用并置 `complete=true`，而**不校验它是否新于最近一次成功的写入**。`loadRegistry` 已**优先**采用未消费的 `.tmp`（严格新于 `.bak`），故这条残余窗口需要 `.tmp` **缺失/不可用**才会落到较旧的 `.bak`，此时可能恢复出**缺最近新增行**的枚举而判据仍为 true。该残余边界由 `AndroidEnrollmentRepositoryTest.enumerationCompletenessIsIndependentOfAuthoritative` 的覆盖声明登记（其 javadoc 自述 `isEnumerationComplete()` 不覆盖 `.bak` 恢复路径的缺行）。
  ⚠️ **`complete` 的语义边界（如实登记）**：`complete==true` 只证「**文件内自洽、未截断/未缺行**」，**不证**「**等于已注册全集**」。FREG2 **无校验和**，`COUNT`/`END` 皆为**自声明**值——任一自洽的 `FREG2 / COUNT N / N 行六字段记录 / END N` 都通过完整性校验，即便磁盘上另有未被写入该文件的模板（构造性反例：手写 `COUNT 2` + 2 行 + `END 2` 全过校验，而第三人模板仍可能存在）。故完整性门拒的是**结构不完整**，**非**真实性/全集证明；不得据此宣称「已注册人员集合完整」。
- **崩溃恢复（P1-3）**：`persistRegistry` 采「tmp 落盘+fsync → dst→bak → tmp→dst → 清理 bak」；主文件**缺失或不可解析**时，`loadRegistry` 按「先未消费的 `.tmp`、后 `.bak`」**分两轮**读副本：**第一轮**取首个**完整 FREG2**副本**采用**（主文件**缺失**时把它改名就位；A8 起**旧版 FREG1 或截断/损坏的 FREG2 副本一律不采用**），**第二轮**无完整 FREG2 副本时取首个**可解析**副本**只读查看**（不提升、`complete=false`、不参与判重）。主文件**存在**（即便头损坏 / 不可读）时一律**只读**副本、绝不改名覆盖（POSIX `rename(2)` 会静默覆盖同名目标 ⇒ 覆盖即销毁主文件原字节，违背「不可解析的工件仍应保留、改名不删」）。`persistRegistry` 阶段 1「恢复基线」同样**只提升完整 FREG2 备份**，否则返回 `IO_ERROR`（不消费、保留原件）。
  ⚠️ **头损坏（`CORRUPTED`）也纳入自愈**（2026-09-29 放宽了此前「回退只含 `IO_ERROR`、不含 `CORRUPTED`」的范围；A8 起仅当健康副本本身是**完整 FREG2** 时才自愈/提升，旧版或不完整副本一律只读、不提升）：头损坏 + 健康 `.bak`/`.tmp` 并存时先自愈读回，避免 `quarantineCorruptRegistry` 判定「无可用条目」而把健康副本也一并旁置、清空活性库。范围由 `AndroidEnrollmentRepositoryTest.corruptHeaderRecoversFromUsableBackupWithoutOverwritingMain`（只读、不覆盖主文件字节）与 `RegistryQuarantineRecoveryTest.corruptMainWithUsableBackupSelfHealsInsteadOfQuarantiningBackup`（不旁置健康副本）钉住。
- **API < 23**：`add/remove/readTemplate` 返回 `UNSUPPORTED_PLATFORM`；`list/get` 放行用于只读预览。

### 2.2 八样本注册会话 `EnrollmentSession`（任务 17）

状态机：`IDLE --start()--> COLLECTING --第 8 个样本被接受--> COMPLETED`，任意态可 `cancel()/reset()`；`reset()` 回 `IDLE`。

- **内存与隐私**：不接收、不保存任何图像像素；样本只含调用方测好的数值指标与 512 维 embedding。集满即求均值、L2 归一，只保留一个均值模板；取消/复位清零；本类不调用日志接口。
- **采样门槛（按检查顺序）**：单确认脸（`faceCount==1`）→ 检测置信度 ≥ 0.5 → 面积占比 ≥ 10% → Laplacian 方差 ≥ 80 → 灰度均值 ∈ [50, 205] → 灰度标准差 ≥ 25 → 姿态可判定 → 姿态配额（正4/左2/右2）→ 与已收样本 cosine ≥ 0.75（否则视为不同人/异常帧）→ **现有模板快照必须可读且枚举完整**（读取失败，或**枚举不完整** —— 注册表有被跳过并隔离的坏行 / FREG2 缺 `COUNT`/`END` / 行数与 `COUNT` 不符 / 有重复 userId / `END` 后有多余记录 / 被截断 / 取自不可自动采用的旧版 FREG1 或不完整副本 —— ⇒ `REPO_UNAVAILABLE` 直接拒绝，**绝不按“库中无重复”放行**）→ 与现有模板 cosine ≥ 0.55 判重复人员。
  ⚠️ 该门拒绝的是**每一帧**（失败标记在 `start()` 的快照阶段即落定），故只要注册表枚举不完整（有坏行、或取自不可自动采用的旧版/不完整副本、或被截断/缺尾的 FREG2 等），整场采集恒停在 0/8；其可用性后果见 §2.1「自愈边界」。另：判据 `isEnumerationComplete()` **不覆盖** `.bak` 恢复路径的缺行（见 §2.1「容错」末条）。
- **常量**：`EMBEDDING_DIM=512`、`TARGET_SAMPLES=8`、`QUOTA_FRONT/LEFT/RIGHT=4/2/2`、`MIN_DET_SCORE=0.5`、`MIN_AREA_RATIO=0.10`、`MIN_LAPLACIAN_VARIANCE=80`、`MIN_GRAY_MEAN=50`、`MAX_GRAY_MEAN=205`、`MIN_GRAY_STD=25`、`MIN_SAMPLE_COSINE=0.75`、`DUPLICATE_TEMPLATE_COSINE=0.55`、`POSE_YAW_THRESHOLD=0.15`。
- **阈值来源**：Laplacian/灰度/面积占比/cosine/L2 归一复用 `ImageMetrics` 静态实现；姿态默认由关键点偏航代理分类（`ImageMetrics.classifyPose`），调用方可直接给 `Pose`。

### 2.3 JNI 管线桥 `NativeFaceBridge`

运行时动态注册（`registerFaceBridgeMethods`），类 `com/example/rk3288_opencv/NativeFaceBridge`，共 **10** 个 native 方法（下表 8 个 + #1 注册采集的 2 个逐帧 API）：

| 方法 | 作用 | 生产调用方 |
|---|---|---|
| `loadProfile(manifestJson, currentAbi)` | 仅校验 manifest 格式/ABI 并暂存（`validated:true`，**不代表生效**） | `FaceModelManager.loadProfile` |
| `activateRuntime(manifestJson, baseDir, currentAbi, galleryDir)` | 绑定实时管线；Engine 未创建时暂存为 pending，创建后补激活 | `FaceModelManager.activateRuntime` |
| `replaceGallery(personIds, embeddings)` | 替换内存图库 | `MainActivity.refreshGalleryFromRepository` |
| `startEnrollmentCapture(embeddingBuffer)` | #1 开启逐帧注册采集：注册回调并复用调用方传入的 direct buffer | `MainActivity.startNativeEnrollmentCapture` |
| `stopEnrollmentCapture()` | #1 关闭采集并清除回调（幂等） | `MainActivity.stopNativeEnrollmentCapture` |
| `beginEnrollment(personId, embedding)` | 登记注册意图 | 暂无 |
| `cancelEnrollment()` | 取消注册 | 暂无 |
| `getEnrollmentStatus()` | 查询注册状态 | 暂无 |
| `takeEnrollmentTemplate()` | 取走模板字节（取走即清零） | 暂无 |
| `getRuntimeStatus()` | 运行时状态 JSON：`profileValidated`/`profileLoaded`/`profileId`/`embeddingDim`/`galleryLoaded`/`galleryCount`/`galleryDim`/`enrollmentState`/`effective`/`reason` | `FaceModelManager.getRuntimeStatus`、`MainActivity` |

> 非 native 的 JNI **回调**（Java 侧 `private static`，不入上表）：`onEnrollmentFrame(ByteBuffer, float[])` 由 `startEnrollmentCapture` 缓存的 `GetStaticMethodID` 回调，生产实现是 `MainActivity.onEnrollmentFrameFromNative`（监听器于 `MainActivity.startNativeEnrollmentCapture` 内注册）。
>
> 注册类 JNI 方法现状：`beginEnrollment`/`cancelEnrollment`/`getEnrollmentStatus`/`takeEnrollmentTemplate` **仍无生产调用方**（属实）。但注册闭环**已不再缺逐帧特征源**——#1 的 `startEnrollmentCapture`/`stopEnrollmentCapture` + `onEnrollmentFrame` 回调即逐帧入口（见 §3）；Java 侧完成注册仍走 `EnrollmentSession.meanTemplateLe()` + 仓库 `add`，不经过这 4 个 native 方法。`MainActivity.cancelEnrollmentInternal` 是会话侧取消，非 `cancelEnrollment` JNI 调用。

语义要点：

- `loadProfile`/`activateRuntime` 复用同一套严格 `FaceRuntimeManifest::parseV1` 校验（schemaVersion==1、ABI、路径、SHA-256 格式）。
- 是否“已就绪”只看 `effective` 与 `reason`；`profileLoaded` 仅为旧消费方保留的同值别名，语义等于 `profileValidated`。
- 尚无模型/未跑帧时 `reason` 缺省为 `missing_model`，UI 不再误报就绪。
- **已知限制：加速器 JSON 死路径（非缺陷）**。`getRuntimeStatus()`（`src/cpp/jni/bridge_runtime.cpp` 的 `bridge_getRuntimeStatus`）**只输出上表列出的顶层键，从不输出 `accelerators`，也不输出任何 cap 对象**。Java 侧 `MainActivity.JsonText.capObject` 虽实现了「优先 `accelerators.<cap>`、回退顶层 `<cap>`」的取值，但该 `accelerators` 分支在现行生产数据上**恒返回 null**，`jsonGetCapString`/`jsonGetCapBool` 一律回落到默认值 ⇒ `buildRuntimeCapabilityText()` 的 per-cap 字段（`compiled`/`installed`/`requested`/`effective`/`reason`/`evidence`）当前取不到值。这是**已知限制而非缺陷**：该结构是为 native 后续暴露该形态而预留的**前向兼容**路径，**不是**已生效的生产路径（Java 单测 `MainActivityJsonTextTest.capObjectReturnsNullOnCurrentProductionJsonShape` 固定了这一现状）。

### 2.4 模型管理器 `FaceModelManager`

APK 不内置模型，用户经 SAF 导入 ZIP；校验链、ZIP 契约与原子启用细节见 `docs/designs/model-acquisition-import.md`。

### 2.5 代码结构拆分（Phase E2-3，2026-12-05）

为降低 `AndroidEnrollmentRepository`（原 1637 行）的职责密度，按「公共门面不动、文件格式与文件系统细节外移」拆出两个包内可见协作者：

- `EnrollmentRegistryCodec` —— 注册表文本格式（FREG1/FREG2）解析、`.tmp`/`.bak` sidecar 恢复与原子落盘（tmp + fsync → dst→bak → tmp→dst）。仓库保留目录锁、平台门禁、模板加解密与全部结果文案，`loadRegistry`/`persistRegistry` 仅委托；恢复顺序、状态码、`complete`/`authoritative` 判据与错误文案逐字未变。
- `EnrollmentOrphanQuarantine` —— 孤儿模板的直属文件扫描、恢复目录与唯一目标名；平台/注册表权威性门禁与文案仍由仓库负责。`uniqueOrphanTarget` 保留为 `@VisibleForTesting` 委托方法，既有测试调用点不变。

公共 API、`templateSpaceId` 目录隔离、`FeatureTemplateEncryptedStore` 加密落盘与 `readTemplate` 明文回调均未改动；`AndroidEnrollmentRepositoryTest`、`RegistryQuarantineRecoveryTest`、`OrphanTemplateRecoveryTest` 与 `FeaturePlaintextCopyZeroingStructureTest` 原样作为行为与安全网。新增 `EnrollmentRegistryCodecTest` 直接钉住编解码、FREG1 兼容、sidecar 提升/只读与截断判据。

**`JsonText` 的处置（评估后不替换）**：`JsonText` 是仅 327 行的扁平 JSON 字段扫描器（非通用解析器），生产调用集中在 `MainActivity` 与 `EnrollmentAndModelUiController`。不切换 `org.json` 的原因：① Android 的 `org.json` 在本地 JVM 单测中无实现，切换需新增 `testImplementation` 依赖并带来供应链审查；② 现有宽容扫描语义（畸形/截断 JSON、重复键、缺失与 `false` 的区分）已被 `MainActivityJsonTextTest` 钉住，换实现会改变边界行为。若后续确有替换需求，应先建立 `JsonText` 与 `org.json` 的等价性测试矩阵，再另立卡实施。

## 3. 未落地（任务 18 及以后）

- **注册闭环的逐帧特征源（#1，已接线；真机未验收）**：注册 UI 已接线——`EnrollmentSession` 由 `MainActivity.startEnrollment` 构造，采样进度/拒绝原因由对话框轮询展示，完成时经 `AndroidEnrollmentRepository.add` 加密落盘并 `replaceGallery` 刷新运行中图库。逐帧特征源也已接线：`MainActivity.startNativeEnrollmentCapture` 调 `NativeFaceBridge.startEnrollmentCapture` → native `onEnrollmentCaptureSample` → 回调 `MainActivity.onEnrollmentFrameFromNative` → `MainActivity.feedEnrollmentSample`。因此原文「JNI 未暴露逐帧 embedding / `feedEnrollmentSample` 无生产调用方 / 会话恒停在 0/8」**均不再成立**，不再作为 Blocker 证据。
  ⚠️ **仍未落地的部分（如实）**：(a) **真机闭环验收未做**——本机/CI 只能证明接线与结构，不能证明 RK3288 上能真实采满 8 样本（真机验收见 `docs/guides/rk3288-device-acceptance.md`）；(b) 采集开启失败时（无 Engine、模型未激活、native 未接通）`startEnrollmentCapture` 返回非 ok，本类只记日志并断开监听器，进度区停在 0/8；(c) 注册表枚举不完整（含坏行、不可自动采用的旧版/不完整副本、被截断的 FREG2 等）时判重门拒收每一帧（见 §2.1 自愈边界）。故当前表述应为「**接线完成、真机闭环未验收**」，既不得宣称闭环已在设备上可用，也不得再称其因缺特征源而不可用。`NativeFaceBridge.beginEnrollment`/`cancelEnrollment`/`getEnrollmentStatus`/`takeEnrollmentTemplate` 4 个注册类原生方法**仍无生产调用方**（属实）。
- **冷启动恢复**：已落地——`MainActivity.restoreActiveProfileOnStartup`（由 `MainActivity.onCreate` 调用）先由加密仓库重建内存图库并 `replaceGallery`，再读取 `active_profile` 回放 `activate`；后台执行、失败不阻塞启动，reason 如实展示。
- **注册表损坏时的 UI 恢复出口（2026-09-29 已提供）**：A8 起 `add` **自身**即以枚举完整性为前置（不完整即拒），故 `add` 自愈已**完全切断**（`EnrollmentSession` 另对每一帧返回 `REPO_UNAVAILABLE`），而「没有任何可解析条目」时人员列表为空、没有可删条目。该死角现已提供**非破坏性**的应用内出口：`MainActivity.promptRegistryRecovery` → `confirmQuarantineRegistry`（二次确认）→ `quarantineRegistry` 调仓库层 `quarantineCorruptRegistry()`，**改名旁置 + 新建空表**（**绝不删除**、回传绝对路径）。须如实区分：解决的是「**有出口**」而非「**自动修复**」——空表不含任何已注册人员，旁置文件仅供手工取回；仅当注册表「没有任何可用条目」（`status != OK`，即头损坏 / 整体不可读；或 `entries` 为空且枚举不完整）时触发，仍有可解析条目时返回 `INVALID_ARGUMENT`（宜走 `remove` 逐个自愈）。
- **身份证件/人员域扩展**：人员域对象、权限、审计、双端同步均未实现（顶层设计目标项）。

Android 端的注册能力当前应表述为“**数据层与会话可用、注册 UI 与逐帧特征源均已接线，但真机闭环尚未验收**”；同时须带上两条限定：① 注册表枚举不完整（含坏行、不可自动采用的旧版/不完整副本、被截断的 FREG2 等）时注册会被判重门拒绝（该死角已有应用内恢复出口 `MainActivity.promptRegistryRecovery`「改名旁置 + 建空表」，**绝不删除**，2026-09-29 落地）；② 从 `.bak` 恢复后枚举可能缺行，判重保证不完整。

## 4. 安全与隐私约束（已落地部分）

- 不存照片、不存原始帧；`EnrollmentSession` 不接触像素，仓库只落加密模板与元数据。
- 模板密文与注册表元数据分离；注册表不含向量。
- Keystore 密钥不可用/损坏时受控失败，不新建密钥强行解密。
- 错误消息只含状态码语义与相对文件名，不含模型/模板内容。
- API < 23 只读降级，写操作显式 `UNSUPPORTED_PLATFORM`。

## 5. 待确认 / 风险

- 注册表 userId 可逆编码（hex）是刻意取舍，若合规升级要求标识不可逆，需同步改造 `list` 展示策略。
- 模板双端互通仍为研究项，Android 与 Windows 模板不假设可直认。
- **注册表损坏时的 UI 恢复出口（2026-09-29 已提供）**：见 §2.1 自愈边界与 §3；`MainActivity.promptRegistryRecovery`（二次确认后调仓库层 `quarantineCorruptRegistry()`）提供「改名旁置 + 建空表」出口（**绝不删除**、回传绝对路径），只解决「**有出口**」、不还原损坏条目。
- **判重保证不完整**：`ListResult.isEnumerationComplete()` 对**副本恢复**路径不校验新旧 —— `adoptCompleteFreg2` 只要副本自身是**自洽的完整 FREG2** 即置 `complete=true`（`loadRegistry` 已优先采用未消费的 `.tmp`，故须 `.tmp` 缺失/不可用才会落到较旧的 `.bak`）⇒ 理论上仍可能恢复出**缺最近新增行**的枚举而判据为 true。修法需要「比对备份与主文件的时间戳/条目数」或改用不可逆随机 id，未在本批实施。
- ⚠️ **待核（源码内口径分歧）**：`ListResult.isEnumerationComplete()` 的 javadoc 自述「**旧版 FREG1 一律不置 true**」，但 `parseRegistryV1Legacy` 对**无坏行的 FREG1 主文件**置 `complete=(skippedLineCount==0)`，且用例 `AndroidEnrollmentRepositoryTest.legacyFreg1MainIsReadableAndUpgradesToFreg2` 亦断言其 `isEnumerationComplete()` 为 **true**（即放行升级为 FREG2）。本文按**可执行行为**记述（旧版主文件可判完整、旧版**副本**不被采信）；该 javadoc 措辞与实现不符，待源码侧统一。
- 低版本只读模式下注册入口的门禁已在 `MainActivity.startEnrollment`（判据 `AndroidEnrollmentRepository.isEnrollmentEnabled`）实现：点击后返回 `unsupportedReason()` 的受控失败；如要求进入前即置灰按钮，仍待 UI 层补充。
