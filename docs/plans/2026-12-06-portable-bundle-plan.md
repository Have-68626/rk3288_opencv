<!-- DOCSYNC_DOC
type=plan
status=living
as_of=2026-12-21
-->

# Windows / Linux 绿色便携包本地构建与分发实施计划（面向弱执行模型 SOP 版）

> **For agentic workers:** REQUIRED SUB-SKILL: Use `superpowers:subagent-driven-development` (recommended, 每卡独立子代理实施 + 独立审校) or `superpowers:executing-plans` 按复选框（`- [ ]` → `- [x]`）逐卡推进。本手册兼容较弱执行模型 **`deepseekv4.1flash1017`**（运行于 Claude Code Desktop / ccswitch / opencode go）按原子任务安全交付；开工前须先完整阅读 [项目 AI 助手协作指南](../../AGENTS.md)、上游设计文档及本卡 Allowlist 全部已存在文件。
>
> **Goal:** 严格接续在 [个人桌面助手终端 Phase 1 实施计划](archive/2026-12-06-assistant-terminal-phase1-plan.md) 与 [全链路审计修复总纲](../specs/2026-12-21-audit-remediation-design.md) **Wave 1–2（助手运行时装配与 Windows `vf_service_guard.exe`）** 之后（不接入 CI），为 Windows x64（`.zip`）与 Linux x86_64（`.tar.gz`）各落地一套纯本地可编译、组装、校验与分发的绿色便携包方案与配套本地环境体检引导向导：包含 `--portable` / `--data-dir` 双根相对路径契约（移动目录/换盘符不失效）、双端 `COMPONENT vf_portable` 精准安装（Windows 内置 `vf_service_guard.exe`）与 Linux 2A 条件接入 `ncnn`、统一单入口启动器（Windows `vf-launcher.bat` 调用 `vf_service_guard.exe` / Linux `vf-launcher.sh` 直启）、四道本地阻断门禁（禁含模型、禁含运行态/密钥、Windows PE32+ 导入表覆盖双 exe 与 Linux 1A 极简系统库白名单、便携无头冒烟自检后清零复检）、双端本地一键打包入口，以及交互式 `dev-wizard.py` 向导（体检、严格 `/MT` 静态 `ncnn` 编译引导、自备模型导入校验、FFmpegKit 按需构建引导）。
>
> **Architecture:** 复用既有 `CMakeLists.txt`、`cmake/windows.cmake`、`cmake/linux.cmake`（及 M2 迁移后的通用服务目录架构）并保持平台可执行名 `win_local_service.exe` / `linux_local_service`（B7，Windows 另含同级 `vf_service_guard.exe`）；服务端新增轻量双根路径解析器把只读模型/资产绑定 `<exeDir>`、把可写状态（含 `<dataDir>/guard/`）收口在 `<dataDir>` 且磁盘配置保持相对路径；CMake `COMPONENT vf_portable` 精准剥离 OpenCV 开发头文件/`.lib` 垃圾；外部仅新增零三方依赖的 Python 打包器 `package_portable.py` 与单一用户启动入口模板，将所有产物落盘于 `cache/dist/`。
>
> **Tech Stack:** C++17（MSVC VS2022 x64 `/MT` / GCC 13）、CMake ≥ 3.21 + Ninja / Presets、Python 3 标准库（显式 UTF-8，无第三方 pip 包）、Windows Batch（UTF-8/CRLF + `chcp 65001`）、POSIX Bash（LF）。
>
> **Spec:** [Windows / Linux 绿色便携包本地构建与分发设计](../specs/2026-12-06-portable-bundle-design.md)（前置衔接：[个人桌面助手终端 Phase 1 实施计划](archive/2026-12-06-assistant-terminal-phase1-plan.md)、[全链路审计修复总纲](../specs/2026-12-21-audit-remediation-design.md) Wave 1–2）。

---

## 0. 执行前置门禁与弱模型硬护栏

1. **严格顺序与前置门禁（开工前必查）**：本计划位于 2026-12-06 桌面助手 Phase 1 计划与 [全链路审计修复总纲](../specs/2026-12-21-audit-remediation-design.md) **Wave 1–2** 之后启动。启动 `Task P1-1` 前必须核实：① M1–M4（`M2-3` 服务目录迁移、`M4-2a` CLI 参数解析、`M4-2b` 非回环 `--host` 强制鉴权）已合入；② 助手 Phase 1 的 `holidays_sample.json`、`assistant_pair_nodes.py`、`assistant_adb_ops.py`、`AssistantStore` 与 `ScopedTokenRegistry` 已落地；③ 审计修复 **Wave 1（`AssistantRuntime` 装配）与 Wave 2（Windows `vf_service_guard.exe` 含 `--portable`/`--data-dir` 支持）** 已落地；④ **严禁修改 `.github/workflows/ci.yml` 或新增任何 CI 工作流**，严禁向已迁出的旧 `src/win/` 目录新建或写回文件。
2. **单卡 Allowlist 死锁 + RED → GREEN 铁律**：每次只执行 1 张任务卡；改代码前必须读完本卡 Allowlist 全部已存在文件；严格执行先写失败测试（观察真实 FAIL）→ 最小实现 → 全套复验（观察真实 PASS），禁止私加跳过或放宽断言。
3. **两击熔断**：同一编译、链接或测试错误连续修改 2 次未解决即停止编辑，原样汇报失败命令、关键报错与 `git diff --stat`。
4. **宿主环境铁律**：WSL 下跑 CMake/CTest 前必先 `export PATH=/usr/bin:/bin:/usr/sbin:/sbin`；构建目录统一置于 `cache/builds/`；VS2022 构建与 CTest 必须带 `--config Release` / `-C Release`；跑服务单元测试前设独立 `TEMP`/`TMP`；Python 文件读写与标准流显式使用 UTF-8，并在 `LC_ALL=C PYTHONUTF8=0` 下通过回归测试。
5. **现场与 Git 红线**：保留既有 `M CLAUDE.md` 及无关未提交文件不动；严禁 `git add -A`、`--no-verify`、`--amend`、`reset --hard`；每卡只输出 Conventional Commits 提交草案，获用户明确许可后才能 commit / push，合入 `master` 仅允许 Squash and Merge。
6. **文档门禁防错**：仓库 `.md` 内严禁 `file://`、本机绝对路径或全角字母数字空格；尚未落盘的新文件在反引号内只写裸文件名，确保 `node scripts/docs-sync-audit.js --skip-links` 维持 `high=0, medium=0` 且 `refpath` 零新增。

---

## 1. Global Constraints（全局工程红线）

- **B7 命名对齐**：服务 Target 与产物二进制保留 `win_local_service`（`win_local_service.exe`）与 `linux_local_service`（`vf_service` 仅作 C++ 命名空间与系统默认配置目录名）；归档压缩包命名为 `vf-service-<win|linux>-x64-<appVersion>-<gitShort>.<zip|tar.gz>`。
- **Windows CRT 与依赖策略**：保持 MSVC `/MT` 静态运行库，不切换 `/MD`；不打包开发者 CLI 工具（`vf_cli` / `opencv_verify_cli` / `inference_bench_cli` / `win_face_eval_cli` / `win_face_bench_cli` 归入后续独立评估计划）；不接入 CI。
- **禁含敏感与模型红线**：便携包内严禁打入 `.param`/`.bin`/`.onnx`/`.pb`/`.pbtxt`/`.caffemodel`/`.tflite`/`.pt` 模型权重（白名单仅 `app/src/main/assets/lbpcascade_frontalface.xml`），严禁打入 `data/`、`storage/`、`*.key`、`*.dpapi`、`config.json`、`*.yml`、`*.jsonl`、`*.csv`、`*.log`（Windows DPAPI 密钥跨机不可解密）。
- **Linux 1A 极简外部依赖与 2A 双端 `ncnn`**：Linux 本地打包构建强制传 `-DWITH_FFMPEG=OFF -DWITH_GTK=OFF -DWITH_QT=OFF -DWITH_TBB=OFF -DWITH_VTK=OFF -DWITH_GSTREAMER=OFF -DBUILD_JPEG=ON -DBUILD_PNG=ON -DBUILD_ZLIB=ON -DBUILD_WEBP=ON`，门禁 3 严控基础系统库白名单；`cmake/linux.cmake` 补条件接入 `${RK_NCNN_TARGET}`（默认 `RK_ENABLE_NCNN=OFF`），启用 `--with-ncnn` 时缺少有效 `NCNN_DIR`（或 Windows 混链 `/MD`）立即 fail-fast 报错退出，严禁静默降级或自动 `FetchContent`。
- **B9 静态 OpenCV 兼容**：`--from-build-dir` 指向 `BUILD_SHARED_LIBS=OFF` 静态 OpenCV 构建树时合法放行 0 个打包共享库并标注 `OpenCV=static (0 bundled libs)`。
- **诚实验收口径**：本机单测与 staging 冒烟通过不等于干净目标机实测验收通过；跨机实测结果须在人工验收时单独留证。

---

## 2. Review Focus（5 类高危失守边界，对应任务卡测试钉死）

1. **移动绿色文件夹或更换 U 盘盘符（`D:\` → `E:\`）后路径失效，或串读/污染宿主机旧 `%APPDATA%/rk_wcfr` 与 `%LOCALAPPDATA%`** → 钉死于 **`Task P1-1` 与 `Task P3-2`**：单测断言便携模式下保存的 `config.json` 仅含相对路径、模拟文件夹迁移至新路径后二次加载全部指向新目录，宿主机存在旧 `rk_wcfr` 配置时不回落读取，且 Windows `vf_service_guard.exe` 便携模式下 token/日志全部落在 `<dataDir>/guard/` 不写入 `%LOCALAPPDATA%`。
2. **门禁 4 无头冒烟产生的临时 `data/`（含 `data/guard/`）、`config.key.dpapi` 或本地 `models/` 权重漏进最终压缩包** → 钉死于 **`Task P3-2`**：模拟 staging 目录混入模型文件、冒烟 `data/`、`data/guard/`、`*.dpapi` 与 `*.jsonl` 时，打包器在删除冒烟 `data/` 后仍复跑门禁 1/2 且一旦命中任何禁用文件即非零中止并清理半成品归档。
3. **打包机装有宿主 `libavcodec`/`libgtk-3`/`libopenjp2` 导致 Linux 便携包在干净 Ubuntu 启动缺库崩溃** → 钉死于 **`Task P3-2`**：单测喂入模拟 `ldd` 含 `libavcodec.so.60`、`libgtk-3.so.0`、`cache/builds/...` 或 `not found` 输出时门禁 3 必判失败；Linux `--build` 命令行必显式包含全部 1A `-DWITH_*=OFF` 裁剪参数。
4. **`--with-ncnn` 缺 `NCNN_DIR` 被静默跳过，或 Windows 混链 `/MD` `ncnn.lib` 造成目标机崩溃或缺失运行库** → 钉死于 **`Task P2-2` 与 `Task P3-2`**：`Task P2-2` 验证默认 `RK_ENABLE_NCNN=OFF` 与开启时条件链接 `${RK_NCNN_TARGET}`；`Task P3-2` 单测断言 `--with-ncnn` 缺失 `NCNN_DIR` 或含 `/MD`（`DEFAULTLIB:MSVCRT`）标志时 fail-fast 报错退出。
5. **`vf-launcher.bat` 局域网模式无 Token 误放行或中文乱码，或 `cmake --install` 混入海量 OpenCV 开发头文件/`.lib`** → 钉死于 **`Task P2-1`、`Task P2-2`、`Task P3-1`**：验证 `cmake --install --component vf_portable` 产物树 0 头文件、0 `.lib`、0 `.cmake`；单测断言 `lan` 子命令缺 `--token` 拒绝启动且 `.bat` 含 `chcp 65001` + CRLF、`.sh` 含 LF + `bash -n` 通过。

---

## 3. 文件结构与 Wave DAG

```mermaid
flowchart TD
    PRE["前置门禁: M1-M4 + 助手 Phase 1 + 审计修复 Wave 1-2 (vf_service_guard)"] --> P1_1["P1-1: 服务 --portable/--data-dir 与双根相对路径契约 (B8)"]
    PRE --> P2_1["P2-1: Windows COMPONENT vf_portable (含 vf_service_guard.exe)"]
    PRE --> P2_2["P2-2: Linux COMPONENT vf_portable + $ORIGIN/lib + 2A ncnn"]
    PRE --> P3_1["P3-1: 统一启动器 (Win 经 guard / Linux 直启) + 说明模板"]

    P1_1 --> P3_2["P3-2: package_portable.py + 四道硬门禁 (含双 exe PE32+) + 部署指南"]
    P2_1 --> P3_2
    P2_2 --> P3_2
    P3_1 --> P3_2
    P3_2 --> P3_3["P3-3: 交互式体检与可选依赖引导向导 dev-wizard"]
```

---

## 4. Wave P1：服务侧便携双根路径与 CLI 契约

### Task P1-1: 服务端 `--portable` / `--data-dir` 与双根相对路径解析器（B8）

**Files (Allowlist):**
- Modify: `src/service/app/win_local_service_main.cpp`、`src/service/include/vf_service/ServiceCliArgs.h`、`src/service/src/ServiceCliArgs.cpp`、`src/service/include/vf_service/WinConfig.h`、`src/service/src/WinConfig.cpp`、`src/service/include/vf_service/WinJsonConfig.h`、`src/service/src/WinJsonConfig.cpp`、`src/service/src/ConfigValidator.cpp`、Wave 1 落地的 `AssistantRuntime` 路径注入入口（`AssistantStore` / `ScopedTokenRegistry` 构造路径绑定）、`cmake/windows.cmake`、`cmake/linux.cmake`
- Test: 服务测试目录新建 `test_portable_paths.cpp`（注册进服务测试目标），并回归既有配置测试

**Interfaces:**
- Consumes: `M4-2a` 的 `vf_service::ServiceCliOptions`（`src/service/include/vf_service/ServiceCliArgs.h`）与 `M2-3` 迁移后的 `vf_service` 配置路径解析函数
- Produces:
  - `struct ServicePathRoots { std::filesystem::path exeDir; std::filesystem::path dataDir; bool portableMode = false; std::optional<std::filesystem::path> explicitConfigPath; };`
  - `ServicePathRoots resolveServicePathRoots(const ServiceCliOptions& args, const std::filesystem::path& exeDir)`（优先级：`--data-dir <p>` / `--portable` → `VF_SERVICE_DATA_DIR` → 非便携系统默认）
  - 配置路径解析规则：
    - **便携模式**：磁盘 `config.json` 保留相对路径；内存运行态中只读模型/资产（`cascadePath`、`arcFaceModelPath`、`dnn.modelPath`、`dnn.configPath`、`faceProfileDir`）按 `exeDir` 解析（便携模式下默认 DNN 查找 `<exeDir>/models/`，不存在则兼容查 `<exeDir>/storage/models/`），可写运行态（`databasePath`、`logDir`、`assistant/`，以及 Windows 守护状态 `<dataDir>/guard/`）按 `dataDir` 解析；严禁回落宿主机 `rk_wcfr`；若同时传了 `--config`/`VF_SERVICE_CONFIG`，仅覆盖 `config.json` 与同级 `config.key*`
    - **系统模式**：100% 保持既有绝对路径解析与回写逻辑不变

- [x] **Step 1: 写失败测试（RED）**
  - 在 `test_portable_paths.cpp` 写入 5 条核心用例：
    - `PortableModeIsolatesAllWritesUnderDataDirAndIgnoresLegacyHostConfig`（在模拟环境变量存在旧 `rk_wcfr/config.json` 时启用 `--portable`，断言不读取旧配置且全量配置/密钥/数据库/日志/助手存储落入 `<dataDir>`）；
    - `PortableConfigPersistsRelativePathsAndSurvivesDirectoryMove`（便携模式保存后再将整个临时目录重命名至新路径二次加载，断言磁盘 JSON 仅存相对路径且新进程内存中全解析至新目录）；
    - `PortableModeKeepsModelsUnderExeDirAndWritableStateUnderDataDir`（传 `--data-dir <独立数据目录>` 时，验证 `cascadePath`/`arcFaceModelPath`/`dnn`/`faceProfileDir` 走 `exeDir`，`databasePath`/`logDir`/`assistant` 走 `dataDir`）；
    - `PortableWithExplicitConfigOverridesOnlyConfigAndKeyPath`（并存 `--portable --config <custom/cfg.json>` 时验证 `cfg.json` 与同级 `config.key*` 跟随 `custom/`，其余可写状态仍在 `dataDir`）；
    - `SystemModePreservesExistingAbsolutePathRoundtrip`（不传 `--portable`/`--data-dir` 时验证既有绝对路径回写不变）。
- [x] **Step 2: 运行测试确认变红（FAIL）**
  - WSL（先净化 PATH）或 VS2022 Release 运行服务单测，观察新用例失败。
- [x] **Step 3: 最小实现双根路径解析与 CLI 参数扩展**
  - 新增 `--portable`、`--data-dir <path>` 与环境变量 `VF_SERVICE_DATA_DIR` 解析；确保 `databasePath`、`logDir` 与 `assistant/`（`AssistantStore` / `ScopedTokenRegistry`）从 `ServicePathRoots` 获取数据根目录。
- [x] **Step 4: 验证全绿（PASS）与提交草案**
  - 运行 WSL 与 Windows 服务全套单元测试（确保既有配置 roundtrip 用例全绿）及 RAII / 层依赖检查；输出提交草案 `feat(service): 新增 --portable/--data-dir 双根相对路径解析支持`。

---

## 5. Wave P2：双端 CMake `COMPONENT vf_portable` 精准组装与 2A `ncnn`

### Task P2-1: Windows `COMPONENT vf_portable` 精准安装规则（`win_local_service` + `vf_service_guard`）

**Files (Allowlist):**
- Modify: `cmake/windows.cmake`（或 M2-3 迁移后对应的 Windows 服务安装规则所在 CMake 文件）

**Interfaces:**
- Consumes: `win_local_service` 目标、`vf_service_guard` 目标（审计修复 Wave 2）、`webroot/`、`app/src/main/assets/lbpcascade_frontalface.xml`、`holidays_sample.json`、`assistant_pair_nodes.py`、`assistant_adb_ops.py`
- Produces: `cmake --install <win_build_dir> --config Release --component vf_portable --prefix <staging>` 可精准产出运行所需的最小闭环文件树（同时含 `win_local_service.exe` 与 `vf_service_guard.exe`，0 OpenCV 头文件/`.lib`/`.cmake`、0 模型权重）。

- [x] **Step 1: 制定安装验证断言脚本（RED）**
  - 在 VS2022 Release 构建目录下执行 `cmake --install <win_build_dir> --config Release --component vf_portable --prefix cache/dist/.red-check-win`，当前因缺失 `COMPONENT vf_portable` 运行时 DLL、`vf_service_guard.exe` 与资产规则应缺少 DLL、守护 exe、资产、`holidays_sample.json` 与 `tools/` 脚本（FAIL）。
- [x] **Step 2: 实现 Windows `COMPONENT vf_portable` 安装规则**
  - 为 `win_local_service` 与 `vf_service_guard` 添加 `install(TARGETS win_local_service vf_service_guard RUNTIME DESTINATION . COMPONENT vf_portable)` 与 `install(FILES $<TARGET_RUNTIME_DLLS:win_local_service> DESTINATION . COMPONENT vf_portable)`（若 `vf_service_guard` 有额外非系统运行库 DLL 一并安装）；
  - 对可能存在的延迟加载 `opencv_videoio_ffmpeg*.dll` 添加构建期按 `OPTIONAL` 安装至 `.`（`COMPONENT vf_portable`）；
  - 将生产 `webroot/` 安装至 `webroot`、`app/src/main/assets/lbpcascade_frontalface.xml` 安装至 `assets`、`holidays_sample.json` 安装至 `config`、`assistant_pair_nodes.py` 与 `assistant_adb_ops.py` 安装至 `tools`（全部标 `COMPONENT vf_portable`）；
  - 创建空目录占位说明写入 `models` 下的 `README.txt`；严禁任何规则引用仓库 `models/` 目录。
- [x] **Step 3: 实测安装输出并清理临时目录（PASS）**
  - VS2022 Release 构建 `win_local_service` 与 `vf_service_guard` 并执行 `cmake --install ... --component vf_portable --prefix <tmp>`，核实存在 `win_local_service.exe`、`vf_service_guard.exe`、`opencv_core*.dll`、`webroot/`、`assets/` 下级联 XML、`config` 目录下的 `holidays_sample.json`、`tools/`，且含 **0 个 `.h`/`.hpp`/`.lib`/`.cmake`/模型权重文件**，随后删除 `<tmp>`；
  - 输出提交草案 `build(windows): 新增 COMPONENT vf_portable 绿色便携包安装规则`。

---

### Task P2-2: Linux `COMPONENT vf_portable`、`$ORIGIN/lib` 相对 RPATH 与 2A 条件接入 `ncnn`

**Files (Allowlist):**
- Modify: `cmake/linux.cmake`（或 M2-3 迁移后对应的 Linux 服务 CMake 文件；确认不影响 `linux-arm-cross`）

**Interfaces:**
- Consumes: `linux_local_service` 目标、`${RK_NCNN_TARGET}`（来自 `cmake/opencv.cmake` 2A 条件查找结果）
- Produces: `linux_local_service`（含 `INSTALL_RPATH "$ORIGIN/lib"`、`BUILD_WITH_INSTALL_RPATH FALSE`，且随 `RK_ENABLE_NCNN` 条件开启/关闭 ncnn）与对称的 `COMPONENT vf_portable` 安装文件树。

- [x] **Step 1: 记录现状缺口（RED）**
  - 检查当前 `cmake/linux.cmake` 硬编码关闭 `ncnn`、无 `$ORIGIN/lib` 设定且无 `COMPONENT vf_portable` 安装规则；运行 `cmake --install <linux_build_dir> --component vf_portable --prefix cache/dist/.red-check-linux` 无法导出 `linux_local_service`（FAIL）。
- [x] **Step 2: 更新 `cmake/linux.cmake` 实现 RPATH、2A ncnn 条件接入与组件安装**
  - 移除硬编码 `RK_HAVE_NCNN=0` / `VF_HAVE_NCNN=0`，改为与 `cmake/windows.cmake` L479–L481 一致的 `RK_HAVE_NCNN=$<IF:$<BOOL:${RK_HAVE_NCNN}>,1,0> VF_HAVE_NCNN=$<IF:$<BOOL:${RK_HAVE_NCNN}>,1,0>`，并在 `RK_HAVE_NCNN AND RK_NCNN_TARGET` 为真时链接 `${RK_NCNN_TARGET}`（默认 `RK_ENABLE_NCNN=OFF`，常规构建与 CI 行为不变）；
  - 为 `linux_local_service` 设置 `INSTALL_RPATH "$ORIGIN/lib"` 与 `BUILD_WITH_INSTALL_RPATH FALSE`；
  - 对称注册 `COMPONENT vf_portable` 安装规则：安装 `linux_local_service` 到 `.`、生产 `webroot/`、级联 XML 到 `assets`、`holidays_sample.json` 到 `config`、助手运维脚本到 `tools`、`README.txt` 占位到 `models/`。
- [x] **Step 3: WSL 净化 PATH 构建与 RPATH 验证（PASS）**
  - Run: `export PATH=/usr/bin:/bin:/usr/sbin:/sbin && cmake --preset linux && cmake --build --preset linux -j "$(nproc)" --target linux_local_service && cmake --install cache/builds/linux-gcc13 --component vf_portable --prefix cache/dist/.verify-linux && readelf -d cache/dist/.verify-linux/linux_local_service | grep -F '$ORIGIN/lib' && ctest --preset linux -R 'linux_service_smoke' --output-on-failure`
  - 清理临时 `.verify-linux` 目录；输出提交草案 `build(linux): 新增 vf_portable 安装规则、$ORIGIN RPATH 与条件接入 ncnn`。

---

## 6. Wave P3：统一单入口启动器、四道硬门禁打包器与验收文档

### Task P3-1: 统一单入口启动器（`vf-launcher.bat` / `vf-launcher.sh`）与便携说明模板

**Files (Allowlist):**
- Create: 在 `scripts/` 的便携模板子目录新建 `vf-launcher.bat`（UTF-8 + CRLF）、`vf-launcher.sh`（UTF-8 + LF）、`README-PORTABLE.txt`、模型目录占位说明 `models_readme.txt`；在 `tests/scripts/` 下新建 `test_portable_launcher.py`

**Interfaces:**
- Consumes: `win_local_service.exe`、`vf_service_guard.exe`（Windows，审计修复 Wave 2） / `linux_local_service`（Linux，`Task P1-1`）、`tools/` 下的 `assistant_pair_nodes.py` 与 `assistant_adb_ops.py`
- Produces: 包根唯一用户启动入口（`vf-launcher.bat` / `vf-launcher.sh`）：Windows `vf-launcher.bat` 调用同目录 `vf_service_guard.exe` 并透传 `--portable`/`--data-dir`（不污染 `%LOCALAPPDATA%`），Linux `vf-launcher.sh` 直接启动和管理 `linux_local_service`。两者均支持无参数中文交互菜单（`[1]` 便携模式+自动开浏览器、`[2]` 系统目录、`[3]` 局域网安全模式、`[4]` 健康检查、`[5]` 打开 Web、`[6]` 桌面助手工具箱）与 CLI 子命令直达（`portable`/`system`/`lan`/`health`）。

- [x] **Step 1: 写失败测试（RED）**
  - 在 `test_portable_launcher.py` 写入自动化测试：
    - `test_launcher_sh_lan_subcommand_fails_closed_without_token`（运行 `bash vf-launcher.sh lan` 在无 `--token` 且无环境变量时返回非零且绝不启动服务）；
    - `test_launcher_sh_forwards_portable_and_extra_args_to_service_stub`（构造替身可执行文件验证 `portable --port 18080` 准确透传 `--portable --port 18080`）；
    - `test_launcher_sh_syntax_and_line_endings`（校验 `bash -n` 通过、LF 行尾与 `data/` 不允许外泄文案）；
    - `test_launcher_bat_utf8_crlf_chcp65001_and_menu_entries`（校验 `.bat` 为 UTF-8 + CRLF、首部含 `chcp 65001`、覆盖 `[1]`–`[6]`、`portable` 模式调用同目录 `vf_service_guard.exe` 透传 `--portable`/`--data-dir` 与 `lan` 缺 Token 拒启分支，且不存在 `start.bat`/`start-system.bat`/`check-health.bat` 零散设计）。
- [x] **Step 2: 运行测试确认变红（FAIL）**
  - `python3 -m unittest discover -s tests/scripts -p "test_portable_launcher*"`
- [x] **Step 3: 最小实现双端统一启动器与说明模板**
  - Windows `.bat` 严格存为 CRLF，使用英文标签与 UTF-8 菜单提示配合 `chcp 65001`，避免中文括号在 CMD 块语法中出错；Linux `.sh` 严格 LF、设置可执行权限并与 `.bat` 菜单项与子命令 100% 对称。
- [x] **Step 4: 验证全绿（PASS）与提交草案**
  - `python3 -m unittest discover -s tests/scripts -p "test_portable_launcher*"` 全绿；输出提交草案 `feat(scripts): 新增 Windows/Linux 统一单入口启动器模板与说明`。

---

### Task P3-2: 统一本地打包器 `package_portable.py`（四道硬门禁）、一键快捷入口与部署文档更新

**Files (Allowlist):**
- Create: `scripts/` 下新建 `package_portable.py`、`package-portable-win.bat`（UTF-8/CRLF）、`package-portable-linux.sh`（UTF-8/LF）；`tests/scripts/` 下新建 `test_package_portable.py`
- Modify: `scripts/README.md`、`docs/guides/windows-service/deploy_and_rollback.md`、`docs/guides/linux-service-deploy.md`、`docs/guides/build-and-test.md`（**严禁修改 `.github/workflows/ci.yml`**）

**Interfaces:**
- Consumes: `Task P1-1`、`Task P2-1`、`Task P2-2`、`Task P3-1` 全部组件
- Produces:
  - `package_portable.py` 核心参数与门禁流水线：
    - `--platform windows|linux`、`--build | --from-build-dir <dir>`、`--preset`、`--with-ncnn`、`--out-dir cache/dist`、`--skip-smoke`、`--dry-run`、`--verbose`；
    - 校验 CMake 版本 ≥ 3.21；读取 `CMakeLists.txt` `APP_BUILD_ID` 与 `git rev-parse --short HEAD` 生成包名 `vf-service-<win|linux>-x64-<ver>-<gitShort>`；
    - `--build` 在 Linux 下自动净化 `PATH=/usr/bin:/bin:/usr/sbin:/sbin` 并强制传 `-DWITH_FFMPEG=OFF -DWITH_GTK=OFF -DWITH_QT=OFF -DWITH_TBB=OFF -DWITH_VTK=OFF -DWITH_GSTREAMER=OFF -DBUILD_JPEG=ON -DBUILD_PNG=ON -DBUILD_ZLIB=ON -DBUILD_WEBP=ON`；
    - `--with-ncnn` 强制校验 `NCNN_DIR` 存在且含 `ncnnConfig.cmake`（构建传 `-DRK_ENABLE_NCNN=ON`；Windows 额外用纯 Python 扫描 `ncnn.lib` COFF `.drectve` 或构建缓存校验禁止 `MSVCRT` `/MD` 混链，不通过立即 fail-fast 报错，绝不触发 `FetchContent`）；
    - Linux 安装后扫描构建树实际依赖的 `libopencv_*.so*`（含完整 SONAME 软链）复制至 `<staging>/lib/`；若 `BUILD_SHARED_LIBS=OFF`（静态 OpenCV）则合法跳过并打印 `OpenCV=static (0 bundled libs)`；
    - 写入 `vf-launcher`、`README-PORTABLE.txt` 及 `models` 占位 `README.txt` 后按序跑完**四道阻断门禁**：
      1. 禁含模型权重扫描（仅放行 `assets/lbpcascade_frontalface.xml`）；
      2. 禁含 `data/`/`storage/`/`*.key`/`*.dpapi`/`config.json`/`*.yml`/`*.jsonl`/`*.csv`/`*.log`；
      3. Windows 纯 Python 解析 `win_local_service.exe`、**`vf_service_guard.exe`** 及包内全部 `.dll` 的 PE32+ 导入表校验非内置系统 DLL 全在包根；Linux 跑 `readelf -d`（确认 `$ORIGIN/lib`）与清空 `LD_LIBRARY_PATH` 跑 `ldd`（仅放行 `<staging>/lib/` 及基础系统库白名单+`libssl.so.3`/`libcurl.so.4`，严禁 `not found`、`cache/builds/`、`libav*`、`libgtk*`、`libtbb*`、`libopenjp2*`）；
      4. 默认通过 `vf-launcher` `portable` 在随机空闲端口拉起无头服务，校验 `/api/v1/health` 200 与 `/` 200 及 `data/config/config.json` 落入 staging `data/`（含相对路径；Windows 另校验 `vf_service_guard.exe` 仅将 token/日志落入 staging `data/guard/`，不污染宿主机 `%LOCALAPPDATA%`），优雅停止后**彻底删除临时 `data/` 并复跑门禁 2** → 写入 `SHA256SUMS.txt` → 打包为 `.zip` / `.tar.gz` + `.sha256`（任一步失败删除半成品包非零退出）。

- [x] **Step 1: 写失败测试（RED）**
  - 在 `test_package_portable.py` 写入确定性单测（零耗时、不重编译 OpenCV）：
    - `test_gate1_blocks_model_weights_and_allows_cascade_xml`；
    - `test_gate2_blocks_data_dir_dpapi_key_and_runtime_logs`；
    - `test_gate3_windows_pe32_parser_flags_missing_opencv_dll_and_allows_static_opencv`（用合成 PE32+ 导入表字节流测试）；
    - `test_gate3_linux_ldd_whitelist_blocks_ffmpeg_gtk_and_build_tree_leak`（用模拟 `ldd` 输出覆盖 `libavcodec.so`、`libgtk-3.so`、`cache/builds/...`、`not found` 与合法 `libopencv_*` + `libssl.so.3`）；
    - `test_with_ncnn_fails_fast_when_dir_missing_or_msvcrt_detected`；
    - `test_smoke_cleanup_removes_temp_data_before_archive`（模拟服务生成 `data/config/config.json` 后验证最终归档零 `data/` 残留与 `SHA256SUMS.txt` 校验匹配）；
    - `test_utf8_output_under_ascii_locale`（强制 `LC_ALL=C PYTHONUTF8=0` 无异常）。
- [x] **Step 2: 运行测试确认变红（FAIL）**
  - `python3 -m unittest discover -s tests/scripts -p "test_package_portable*"`
- [x] **Step 3: 实现 `package_portable.py`、双端一键脚本并更新操作指南文档**
  - 实现纯 Python 3 打包与门禁引擎（UTF-8 读写）；
  - 编写 `package-portable-win.bat`（UTF-8/CRLF）与 `package-portable-linux.sh`（UTF-8/LF）；
  - 在 `scripts/README.md`、`docs/guides/windows-service/deploy_and_rollback.md`、`docs/guides/linux-service-deploy.md`、`docs/guides/build-and-test.md` 补充本地绿色便携包构建、启动器使用、模型外部导入位置与跨机不含 `data/` 分发警示。
- [x] **Step 4: 本机全链路验证与提交草案（PASS）**
  - 跑脚本单测：`python3 -m unittest discover -s tests/scripts -p "test_package_portable*"` + `python3 -m unittest discover -s tests/scripts -p "test_portable_launcher*"`；
  - 在 WSL（净化 PATH）使用 `--from-build-dir cache/builds/linux-gcc13` 实测打出一份真 `linux` 便携包（带 4 道门禁全过 + 冒烟通过），再在干净临时目录解压跑 `bash vf-launcher.sh health` / `portable` 实测冒烟；
  - 在 Windows PowerShell 使用 `--from-build-dir cache/builds/windows-vs2022-x64` 实测打出一份真 `windows` 便携包（含 `win_local_service.exe` 与 `vf_service_guard.exe`），再在干净临时目录解压跑无头启动校验并确认未向 `%LOCALAPPDATA%` 写入 guard 文件；
  - 跑文档与静态门禁：`node scripts/docs-sync-audit.js --skip-links`（必为 `high=0, medium=0`）、`python3 scripts/check-raii-violations.py`、`python3 scripts/check-layer-deps.py`；
  - 输出提交草案 `feat(packaging,service): 新增 Windows/Linux 本地绿色便携包打包器与四道门禁`。

---

### Task P3-3: 本地交互式环境体检与可选运行库/模型/FFmpeg 引导向导（`dev-wizard.py`）

**Files (Allowlist):**
- Create: `scripts/` 下新建 `dev-wizard.py`（纯 Python 3 标准库，显式 UTF-8）、`dev-wizard.bat`（UTF-8/CRLF）、`dev-wizard.sh`（UTF-8/LF）；`tests/scripts/` 下新建 `test_dev_wizard.py`
- Modify: `scripts/README.md`、`docs/guides/build-and-test.md`（补充统一向导入口说明）

**Interfaces:**
- Consumes: `package_portable.py`（`Task P3-2`）、`scripts/run-builds.py`、`scripts/verify_face_models.py`、`scripts/quantize_ncnn_int8.py`、`scripts/ffmpegkit/README.md` 与 `CMakeLists.txt` 锁定 `ncnn` tag
- Produces: 统一向导脚本 `dev-wizard.py`（支持无参数交互菜单与 `doctor` / `build-ncnn` / `import-models` / `optional-tools` 子命令，全流程支持 `--dry-run`）与双端快捷入口 `dev-wizard.bat` / `dev-wizard.sh`

- [x] **Step 1: 写失败测试（RED）**
  - 在 `test_dev_wizard.py` 写入 6 条确定性测试：
    - `test_doctor_reports_ready_and_missing_items_without_network`（注入模拟环境变量与工具探测桩，校验准确识别 CMake/OpenCV/NCNN/Node/pnpm/Java/NDK/模型状态与缺项指引）；
    - `test_doctor_detects_msvcrt_mismatch_in_windows_ncnn`（构造含 `DEFAULTLIB:MSVCRT` 的模拟库特征，校验明确标红提示禁止混链）；
    - `test_build_ncnn_dry_run_enforces_static_crt_and_pinned_tag`（校验 Windows `build-ncnn --dry-run` 输出包含 `-DNCNN_BUILD_WITH_STATIC_CRT=ON -DNCNN_SHARED_LIB=OFF -DNCNN_INT8=ON` 与 `CMakeLists.txt` 锁定提交）；
    - `test_import_models_never_downloads_and_invokes_verify_script`（提供临时本地模型文件校验复制至目标 `models/` 后调用校验逻辑，绝不触发网络请求）；
    - `test_optional_tools_requires_explicit_gpl_confirmation_before_ffmpegkit`（非 `--yes-gpl` 或交互拒绝时绝不触发 `ffmpegkit` 重建链）；
    - `test_wizard_utf8_output_under_ascii_locale`（强制 `LC_ALL=C PYTHONUTF8=0` 通过）与 `.bat` CRLF / `.sh` `bash -n` 校验。
- [x] **Step 2: 运行测试确认变红（FAIL）**
  - `python3 -m unittest discover -s tests/scripts -p "test_dev_wizard*"`
- [x] **Step 3: 最小实现 `dev-wizard.py`、`dev-wizard.bat`/`dev-wizard.sh` 并更新 `scripts/README.md` 与 `docs/guides/build-and-test.md`**
  - 复用 `package_portable.py` 的 `/MT` 检查与 `scripts/verify_face_models.py` 逻辑，不重复造轮子；所有写/编译动作默认打印命令、等待用户确认后再执行。
- [x] **Step 4: 验证全绿（PASS）与提交草案**
  - Run: `python3 -m unittest discover -s tests/scripts -p "test_dev_wizard*"` + `node scripts/docs-sync-audit.js --skip-links`；
  - 输出提交草案 `feat(scripts): 新增本地交互式环境体检与可选依赖引导向导`。

---

## 7. 交付自检 Checklist

- [x] 前置 `M1–M4`、助手 Phase 1 与审计修复 Wave 1–2（含 `vf_service_guard.exe`）全部就位，`.github/workflows/ci.yml` 零改动；
- [x] 6 张原子卡（`P1-1`、`P2-1`、`P2-2`、`P3-1`、`P3-2`、`P3-3`）按 RED → GREEN 全部完成并勾选；
- [x] 5 条 Review Focus 边界均已由对应单测钉死通过；
- [ ] Windows 与 Linux 各自从真实构建目录产出至少 1 份通过全部四道门禁与 `SHA256SUMS.txt` 校验的 `.zip` / `.tar.gz` 便携包并在干净临时解压目录启动冒烟通过，`dev-wizard.py doctor` 与向导回归全绿；
- [x] `docs-sync-audit` 保持 `high=0, medium=0` 与零新增 `refpath`，真实边界（仅本地不进 CI、Linux 1A 不含宿主 FFmpeg、尚未跨干净他机实测）如实记录。

> **2026-12-28 P3-3 收尾记录**：Windows/Linux 双端真包与干净临时解压冒烟已通过，向导回归 24/24 全绿；本机 `dev-wizard.py doctor` 如实检出 Node 26、Java 25、pnpm 缺失及 NCNN_DIR 指向 /MD 预编译安装（项目固定前提为 Node 22、Java 21、pnpm 10.33.0、/MT ncnn），故第 4 项保持未勾选，不以环境差异伪造“doctor 全绿”；其余 1–3、5 项已勾选。
