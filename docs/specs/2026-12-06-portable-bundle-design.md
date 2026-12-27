<!-- DOCSYNC_DOC
type=design
status=living
as_of=2026-12-21
-->

# Windows / Linux 绿色便携包本地构建与分发设计

> **实现状态声明**：本文是绿色便携包的设计事实源，不是实现记录。文中所述打包组装规则、便携数据目录模式、统一单入口启动器与本地一键脚本**均未实现、未验收**。

## 1. 意图与定位

本设计严格接续在 [个人桌面助手终端 Phase 1 实施计划](../plans/archive/2026-12-06-assistant-terminal-phase1-plan.md) 与 [全链路审计修复总纲](2026-12-21-audit-remediation-design.md) **Wave 2（`vf_service_guard.exe`）** 之后（前提为 M1–M4 服务中性化至 `vf_service` 命名空间、桌面助手 Phase 1 与审计修复 Wave 1–2 已落地），为 **Windows x64** 与 **Linux x86_64** 各补齐一套**绿色免安装便携分发包（`.zip` / `.tar.gz`）**的纯本地编译、组装、校验与分发能力。

- **解决什么问题**：目前三端中仅 Android 可通过 Gradle 直接产出开箱即装的 APK；Windows 与 Linux 本地服务均只能在开发机构建目录内就地运行（Windows 脱离构建树缺 OpenCV 分离 DLL 进程无法启动，Linux 缺少 `$ORIGIN/lib` 相对 RPATH 与资产安装规则），导致人工跨机验收与他人试用成本高。
- **定位边界**：**纯本地触发，不接入 CI**；让开发者或协作者在本地拉取源码、配置好 `OPENCV_ROOT` 后，只需一条命令即可完成编译（或复用已有构建目录）并产出解压即跑、零污染的便携验收包。
- **可执行名与命名空间口径（对齐上游 M2-3a）**：依据 [视觉识别核心与本地服务系统演进设计](2026-12-05-vision-core-service-evolution-design.md) §5.2，`vf_service` 仅作 C++ 命名空间与默认系统配置目录名；Windows 与 Linux 服务 CMake Target 及其产出可执行文件名仍保留为 **`win_local_service`（`win_local_service.exe`）** 与 **`linux_local_service`**，不改动已有 Target 命名、CI 脚本、`scripts/building/profiles.py` 与部署文档（设计方决策：仅归档压缩包文件名采用清晰产品前缀 `vf-service-...`）。

---

## 2. 目标、非目标与反目标

### 2.1 目标（Goals）

1. **精准剥离 OpenCV 开发文件的 CMake 组件组装**：在 `cmake/windows.cmake` 与 `cmake/linux.cmake`（及 M2-3 迁移后的对应服务 CMake 配置）中定义专属组件 `COMPONENT vf_portable`，使 `cmake --install --component vf_portable` 仅安装运行时必需产物，彻底绕开 `cmake/opencv.cmake` 中 `add_subdirectory("${OPENCV_ROOT}")` 带来的海量 OpenCV 头文件、`.lib` 与 `.cmake` 开发垃圾。
2. **默认便携零残留 + 可选系统目录双模式（已拍板选项 A）**：
   - 服务端支持 `--portable` / `--data-dir <path>`（及环境变量 `VF_SERVICE_DATA_DIR`），采用“**磁盘存相对路径、内存按双根解析**”契约将配置、密钥、加密人脸库、识别日志与助手数据收口在解压目录内的 `data/` 下——**验收完毕直接删除或搬移解压文件夹既零残留又不失效**；
   - 同步支持通过统一入口切换到系统默认配置目录模式（`%APPDATA%/vf_service` 或 `$XDG_CONFIG_HOME/vf_service`，保留 M2 对旧 `rk_wcfr` 的只读兼容回退）。
3. **统一单一启动入口与 Windows 守护衔接（选项 A）**：Windows 仅保留唯一入口 `vf-launcher.bat`（内部统一调用同目录 `vf_service_guard.exe` 并透传 `--portable` / `--data-dir`，守护自身 token 与日志收口在 `<dataDir>/guard/`），Linux 仅保留唯一入口 `vf-launcher.sh`（无 `.exe` 守护，继续直接管理 `linux_local_service`，Web 服务管理页对 Linux 端点优雅降级为 `503 service_guard_unavailable`），消除零散多脚本割裂感——无参数双击/直接运行弹出清晰中文菜单（默认便携启动并自动开浏览器），同时支持命令行子命令直达各服务模式。
4. **开箱即用内容与双端 `ncnn` 闭环**：包内包含主服务可执行体（Windows 另含同级 `vf_service_guard.exe`）、自编译 OpenCV 运行时库（Windows DLL / Linux 极简 `lib/libopencv_*.so*`）、生产 `webroot/`、`assets/lbpcascade_frontalface.xml`、年度节假日样例表 `holidays_sample.json`、助手运维脚本（`assistant_pair_nodes.py` 与 `assistant_adb_ops.py`）、空 `models/` 占位与导入说明、以及 `SHA256SUMS.txt`；同时打通 Windows / Linux 双端可选 `--with-ncnn` 构建开关（2A）。
5. **本地四道硬门禁校验**：打包脚本强制执行禁含人脸模型权重检查、禁含运行态/密钥残留检查、运行时动态库闭环检查（Windows PE 导入表 / Linux 严格基础系统库白名单与无构建树路径残留）以及解压前无头启动冒烟自检。
6. **交互式环境体检与可选依赖引导向导**：提供纯本地单入口向导 `dev-wizard.py`（配 `dev-wizard.bat` 与 `dev-wizard.sh`），一站串联环境体检、完整运行库（OpenCV / 严格 `/MT` 静态 `ncnn`）引导编译、用户自备模型导入校验与按需构建可选工具（FFmpegKit / 自定义打包参数），绝不私自联网下载非商用权重或未经确认改动宿主机全局环境。

### 2.2 非目标（Non-Goals）

- **不接入 CI**：不在 `.github/workflows/ci.yml` 或新增工作流中自动构建/上传便携包；本能力仅面向本地编译与分发。
- **不打包开发者 CLI 工具**：`vf_cli`（原 `rk3288_cli`）、`opencv_verify_cli`、`inference_bench_cli`、`win_face_eval_cli`、`win_face_bench_cli` 不纳入本轮主便携包，**作为独立便携打包候选归入后续开发计划待评估**。
- **不更改 Windows 静态 CRT `/MT` 策略**：继续沿用现有 `CMakeLists.txt` 中 MSVC `/MT` 静态运行库（无需目标机另装 VC++ Redistributable），不在本任务中切换 `/MD`；启用 `--with-ncnn` 时严格强制匹配 `/MT`。
- **不做安装向导或发行版专有包**：不制作 Windows MSI/NSIS 安装器，不制作 Linux AppImage / `.deb` / `.rpm` / Flatpak。
- **不绑定 Linux 外部多媒体动态库（已拍板方案 1A）**：Linux 极简便携包默认关闭宿主 `FFmpeg`、`GTK`、`Qt`、`TBB`、`VTK`、`GStreamer` 探测，仅打包自编译 OpenCV `.so` 并依赖目标机（Ubuntu 24.04+）基础系统库与 `libssl3`/`libcurl4`；暂不在该极简包中提供 Linux MP4/RTSP 视频解码。

### 2.3 反目标（Anti-Goals · 打包红线）

- **严禁将任何人脸模型权重打入便携包**：与 Android `checkApkFaceModels` 保持同一合规口径，严禁打包 `.param`、`.bin`、`.onnx`、`.pb`、`.pbtxt`、`.caffemodel`、`.tflite`、`.pt` 等模型权重文件（仅允许入库白名单 `app/src/main/assets/lbpcascade_frontalface.xml`），且打包脚本必须在构建后做显式硬拦截（不依赖配置期 `RK_COPY_DEV_MODELS` 开关侥幸规避）。
- **严禁将运行态目录、密钥或私有数据打入分发包**：严禁把 `data/`、`storage/`、`*.key`、`*.dpapi`、`config.json`、`*.yml`、`*.jsonl`、`*.csv` 封入压缩包（Windows DPAPI 密钥绑定原机与登录用户，跨机拷入既不可解密又存在隐私泄漏风险）。
- **严禁无 `NCNN_DIR` 时静默降级或私自联网拉取**：传 `--with-ncnn` 但未提供有效预编译 `NCNN_DIR` 时必须 fail-fast 报错退出，绝不静默退回 `NCNN=OFF` 骗过构建，也不触发 `FetchContent` 联网构建；Windows 侧发现预编译 `ncnn.lib` 含 `/MD` 时直接拒绝。
- **严禁静默漏 DLL / 残留构建树或宿主污染库**：Windows 缺失任意非系统运行时 DLL（含 OpenCV 延迟加载视频编解码 DLL）或 Linux `ldd` 出现 `not found`、构建树绝对路径或非白名单宿主多媒体库时，打包必须直接失败并清理半成品归档。
- **严禁向已迁出的旧目录写回文件**，所有输出归档统一落盘于 `cache/dist/`（受 `.gitignore` 保护，绝不污染 Git 工作区）。

---

## 3. 备选方案对比与已拍板结论（Approaches）

| 决策议题 | 已拍板方案 | 被否决方案及原因 |
|---|---|---|
| **打包组装架构** | **方案 1**：CMake 专属组件 `COMPONENT vf_portable` 精准 `install()` + 跨平台统一 Python 打包与四道门禁校验脚本 + 单一启动入口 | **方案 2（纯 CPack）**：`cmake/opencv.cmake` 的 `add_subdirectory` 未带 `EXCLUDE_FROM_ALL`，全局 CPack 会被 OpenCV 头文件/`.lib`/cmake 文件严重污染，且难以优雅内嵌模型禁入与无头冒烟自检。<br>**方案 3（纯脚本手工拷贝）**：Windows 易漏深层 DLL 或误拷 Debug/测试 DLL；Linux 无 `$ORIGIN/lib` RPATH 需额外依赖 `patchelf` 或脆弱的 `LD_LIBRARY_PATH` 包装。 |
| **运行时数据目录** | **选项 A**：默认便携零残留（解压目录内 `data/`，双根相对路径落盘防移动失效），同时 via 同一入口切回系统默认目录 | **选项 B（仅系统默认目录）**：无法满足他人或测试机验收完一键删除零残留的需求。 |
| **启动入口形态** | **统一单入口启动器**（`vf-launcher.bat` / `vf-launcher.sh`）：Windows 经 `vf_service_guard.exe`（透传 `--portable`/`--data-dir`）启停服务，Linux 直启 `linux_local_service`；无参数弹中文交互菜单，带子命令可一键直达 | 分散 `start.bat`、`start-system.bat`、`check-health.bat` 多脚本会让软件显得零散简陋。 |
| **Linux OpenCV 外部依赖** | **方案 1A**：关闭宿主 `FFmpeg`/`GTK`/`Qt`/`TBB`/`GStreamer` 探测，门禁 3 采用严格基础系统库白名单，优先保证 V4L2 + 静图 + HTTP/WS 100% 跨干净机器即跑 | **方案 1B（带宿主 FFmpeg）**：需目标机预装或随包打入高复杂度 `libav*` 家族，破坏“极简干净机器解压即跑”边界。 |
| **`--with-ncnn` 范围与缺失处理** | **方案 2A + 严格报错**：补全 `cmake/linux.cmake` 条件链接 `${RK_NCNN_TARGET}`（默认 `RK_ENABLE_NCNN=OFF`），传入 `--with-ncnn` 必检查有效 `NCNN_DIR`（Win 校验 `/MT`），缺失立即报错 | **2B（仅 Win）** 导致双端能力割裂；**自动 `FetchContent`** 在无网或编译期会大幅拖慢本地打包且易绕过 `/MT` 校验。 |
| **Windows CRT** | **保持 `/MT` 静态运行库**（程序将微软 C/C++ 运行库静链入二进制，目标机免装 VC++ Redistributable） | 切换 `/MD` 会连带破坏既有 `/MT` 构建链路并增加目标机运行库安装门槛；留待未来引入预编译 `/MD` 生态时再行评估。 |

---

## 4. 便携包目录结构、统一启动器与双根路径契约

### 4.1 产物命名与内部布局

- 输出目录：`cache/dist/`（不入 Git）。
- 归档命名：
  - Windows：`vf-service-win-x64-<appVersion>-<gitShort>.zip` + `.sha256`
  - Linux：`vf-service-linux-x64-<appVersion>-<gitShort>.tar.gz` + `.sha256`

```text
vf-service-win-x64-<ver>/                 vf-service-linux-x64-<ver>/
├── win_local_service.exe                 ├── linux_local_service           (RPATH=$ORIGIN/lib)
├── vf_service_guard.exe (Windows 守护)   ├── lib/
├── opencv_core4100.dll (+ 全部必需 DLL)   │   └── libopencv_*.so.410*       (仅自编译 OpenCV + 软链)
├── webroot/                              ├── webroot/
├── assets/                               ├── assets/
│   └── lbpcascade_frontalface.xml        │   └── lbpcascade_frontalface.xml
├── config/                               ├── config/
│   └── holidays_sample.json              │   └── holidays_sample.json
├── models/                               ├── models/
│   └── README.txt (空目录占位+导入说明)    │   └── README.txt (空目录占位+导入说明)
├── tools/                                ├── tools/
│   ├── assistant_pair_nodes.py           │   ├── assistant_pair_nodes.py
│   └── assistant_adb_ops.py              │   └── assistant_adb_ops.py
├── vf-launcher.bat   (唯一用户启动入口)   ├── vf-launcher.sh                (唯一用户启动入口)
├── README-PORTABLE.txt                   ├── README-PORTABLE.txt
└── SHA256SUMS.txt                        └── SHA256SUMS.txt
```

### 4.2 统一单入口启动器契约（`vf-launcher.bat` / `vf-launcher.sh`）

包根目录**只提供一个用户可见入口**，兼顾小白双击好用与自动化 CLI 直达；底层按选项 A 分工：**Windows `vf-launcher.bat` 通过同目录 `vf_service_guard.exe` 拉起/停止/重启服务并透传 `--portable`/`--data-dir`（绝不写宿主机 `%LOCALAPPDATA%`）**，**Linux `vf-launcher.sh` 直接启动和管理 `linux_local_service`**（`/api/v1/service/*` 在 Linux 返回 `503 service_guard_unavailable`）：

1. **无参数启动（交互菜单模式，Windows 自动切 `chcp 65001` UTF-8）**：
   - `[1]` **便携模式启动（默认推荐）**：以 `--portable` 启动主服务（数据落入包内 `data/`），轮询 `/api/v1/health` 就绪后自动在默认浏览器打开 `http://127.0.0.1:<port>/`（Linux 无桌面环境则打印访问 URL）；
   - `[2]` **系统目录模式启动**：不传 `--portable`，沿用宿主机 `%APPDATA%/vf_service`（Win）或 `$XDG_CONFIG_HOME/vf_service`（Linux）供长期安装使用；
   - `[3]` **局域网安全模式启动（配合桌面助手）**：提示用户输入（或回车一键生成随机 32 字符）Bearer Token，设置 `VF_SERVICE_HTTP_AUTH_TOKEN` 后携带 `--portable --host 0.0.0.0` 启动，并在界面打印本机局域网接入提示（遵守 M4-2b 无 Token 拒绝非回环监听安全规则）；
   - `[4]` **服务健康检查**：探测本地 `/api/v1/health` 与 `/api/v1/acceleration` 并人类可读打印状态；
   - `[5]` **打开 Web 控制台**：直接打开 `http://127.0.0.1:<port>/`；
   - `[6]` **桌面助手运维工具箱**：进入二级菜单调用包内 `tools/` 下脚本（生成三节点 PSK 配对包、ADB `:5555` 前置检查/开通 Device Owner、紧急 ADB 逃生解锁）。
2. **带参数直达模式**：
   - `<launcher> portable [额外服务参数...]`（如 `--port 8090`）；
   - `<launcher> system [额外服务参数...]`；
   - `<launcher> lan --token <tok> [额外服务参数...]`（未传 `--token` 且未设环境变量时 fail-closed 退出）；
   - `<launcher> health [port]`。

### 4.3 便携数据目录路径与双根解析契约（设计方决策）

核对现行配置代码可知：普通模式下 `resolvePathFromExeDir` 会将全部相对路径解析为 `<exeDir>` 下的**绝对路径**并回写 `config.json`（且已有配置 roundtrip 单测依赖该回写）。若便携模式同样把绝对路径写死到磁盘，用户重命名目录或更换 U 盘盘符后会立即失效。因此确立如下**双根分治 + 原始/解析分离**契约：

1. **运行模式开关与优先级**：
   - 显式 CLI `--portable`（等价于 `--data-dir <exeDir>/data`）或 `--data-dir <dir>` 优先级最高，其次环境变量 `VF_SERVICE_DATA_DIR`；
   - 未启用上述三者时处于**系统目录模式**，100% 保持既有 `config.json` 绝对路径回写与 M2 只读回退行为（保证原有 roundtrip 单测零回归）。
2. **便携模式下的双根目录划分（禁止串读旧 `rk_wcfr`）**：
   - **只读资产与模型根 `<exeDir>`**：`cascadePath`（默认 `assets/lbpcascade_frontalface.xml`）、`arcFaceModelPath`（默认在 `models/` 下放 `arcface_w600k_r50.onnx`）、`dnn.modelPath` / `dnn.configPath`、`model.faceProfileDir`、静态 `webroot/` 与 `holidays_sample.json` 统一相对 **`<exeDir>`** 解析（便携模式下 DNN 模型默认优先指向 `<exeDir>/models/`，并兼容回退查找 `<exeDir>/storage/models/`，避免用户清理 `data/` 时误删手工导入的权重文件）；
   - **可写运行态根 `<dataDir>`**：配置文件与主密钥（`<dataDir>/config/config.json`、`config.key.dpapi` / 0600 `config.key`、`config.json.bak*`）、加密人脸库（`databasePath` 默认 `<dataDir>/storage/win_face_db.yml`）、日志目录（`logDir` 默认 `<dataDir>/storage/win_logs`）、桌面助手 Phase 1 存储与 L0/L1 Token 注册表（`<dataDir>/assistant/`），以及 **Windows 便携守护数据 `<dataDir>/guard/`（guard token 与守护日志）** 统一相对 **`<dataDir>`** 解析；
   - 便携模式下**严禁**回落读取宿主机系统目录 `%APPDATA%/rk_wcfr` 或 `~/.config/rk_wcfr`。
3. **磁盘相对路径保活（迁目录/换盘符不失效）**：
   - 便携模式下，配置文件首次生成或 `PUT /api/v1/settings` 保存至磁盘时，对未超出各自根目录的相对路径**保持相对路径形式落盘**（内存中保留“已解析绝对路径”供运行时使用），确保移动整个绿色目录或更换 U 盘盘符后开箱即恢复。
4. **`--portable` 与 `--config` / `VF_SERVICE_CONFIG` 并用语义**：
   - 若用户在便携模式下仍显式传了 `--config <path>`（或设置 `VF_SERVICE_CONFIG` / `RK_WCFR_CONFIG`），则**仅 `config.json` 与其同级密钥 `config.key*`** 跟随 `configPath.parent_path()`（延续既有 `defaultKeyPath` 语义），其余未覆盖的可写目录（`storage/`、`assistant/`）依然落入 `<dataDir>`。
5. **分发警示**：`README-PORTABLE.txt` 明确提示仅分发压缩包或清理 `data/` 后的目录，**切勿连同已生成的 `data/` 复制给他人**（Windows DPAPI 密钥绑定本机用户，且含个人日志/底库）。

---

## 5. CMake `COMPONENT vf_portable` 精准组装设计

### 5.1 Windows（`cmake/windows.cmake` 及 M2 迁移后对应服务 CMake）

- `install(TARGETS win_local_service RUNTIME DESTINATION . COMPONENT vf_portable)`；
- `install(TARGETS vf_service_guard RUNTIME DESTINATION . COMPONENT vf_portable)`（及必要运行时 DLL，供 `vf-launcher.bat` 托管启停）；
- `install(FILES $<TARGET_RUNTIME_DLLS:win_local_service> DESTINATION . COMPONENT vf_portable)`（要求 CMake ≥ 3.21；`package_portable.py` 启动时显式校验 CMake 版本并在低版本时立即报错指引升级）；
- **OpenCV 延迟加载插件**：将构建树 `bin/Release/` 下可能存在的 `opencv_videoio_ffmpeg*.dll`（`LoadLibrary` 延迟加载插件，不出现在静态 PE 导入表）按 `OPTIONAL` 一并安装到 `.`（`COMPONENT vf_portable`）；
- 安装只读资产到对应子目录（同属 `COMPONENT vf_portable`）：生产 `webroot/`、`app/src/main/assets/lbpcascade_frontalface.xml`、`holidays_sample.json`、`assistant_pair_nodes.py` 与 `assistant_adb_ops.py`；
- **绝不安装 `models/`**：即使本地开启 `RK_COPY_DEV_MODELS=ON`，`COMPONENT vf_portable` 规则**严禁引用 `models/` 目录**。

### 5.2 Linux（`cmake/linux.cmake` 及 M2 迁移后对应服务 CMake）

- **相对 RPATH**：为 `linux_local_service` 设置 `INSTALL_RPATH "$ORIGIN/lib"` 与 `BUILD_WITH_INSTALL_RPATH FALSE`（构建目录原地测试保持原 `BUILD_RPATH` 不受影响，`cmake --install` 自动将 ELF `RPATH`/`RUNPATH` 改写为 `$ORIGIN/lib`）；
- **打通 `--with-ncnn` 条件接入（已拍板 2A）**：移除 `cmake/linux.cmake` 对 `RK_HAVE_NCNN=0` / `VF_HAVE_NCNN=0` 的硬编码，改用与 `cmake/windows.cmake` L479–L481 一致的 `RK_HAVE_NCNN=$<IF:$<BOOL:${RK_HAVE_NCNN}>,1,0> VF_HAVE_NCNN=$<IF:$<BOOL:${RK_HAVE_NCNN}>,1,0>`，并在 `RK_HAVE_NCNN AND RK_NCNN_TARGET` 为真时条件链接 `${RK_NCNN_TARGET}`（默认 `RK_ENABLE_NCNN=OFF`，不影响常规 Linux 构建与 CI）；
- **只收集构建树自编译 OpenCV 动态库**：通过 `install(TARGETS linux_local_service RUNTIME DESTINATION . COMPONENT vf_portable)` 安装可执行体与对称只读资产；打包脚本扫描构建树内的 `libopencv_*.so*`（含完整 SONAME 符号链接链）复制至 `lib/`，**严格排除**宿主系统库（`libc`、`libstdc++`、`libssl`、`libcrypto`、`libcurl`）。

---

## 6. 统一本地打包编排与四道硬门禁

### 6.1 统一入口 `package_portable.py`（纯 Python 3 标准库，显式 UTF-8）

位于 `scripts/` 目录，支持两类工作流：

- **一键编译并打包**：在仓库根通过 Python 调用 `package_portable.py`（参数如 `--platform windows|linux --build [--preset ...] [--with-ncnn] [--out-dir cache/dist]`）
  - 自动检查 `OPENCV_ROOT` / `OPENCV_CONTRIB_ROOT`（Linux/WSL 下自动净化 `PATH=/usr/bin:/bin:/usr/sbin:/sbin` 避免误抓 Windows Anaconda 包）；
  - **Linux 1A 固定裁剪参数**：Linux `--build` 自动追加 `-DWITH_FFMPEG=OFF -DWITH_GTK=OFF -DWITH_QT=OFF -DWITH_TBB=OFF -DWITH_VTK=OFF -DWITH_GSTREAMER=OFF -DBUILD_JPEG=ON -DBUILD_PNG=ON -DBUILD_ZLIB=ON -DBUILD_WEBP=ON`；
  - **`--with-ncnn` Fail-Fast 强校验（2A）**：必须检测到有效 `NCNN_DIR`（Windows 侧额外检查 `ncnn.lib` 与 `/MT` 静态 CRT 一致，且传入 `-DRK_ENABLE_NCNN=ON`），**未设置或目录无效时直接非零报错退出，绝不静默跳过或触发 `FetchContent`**。
- **复用已有构建树秒打包**：传入 `--from-build-dir <build_dir>`，直接执行 `cmake --install <build_dir> --component vf_portable --prefix <staging>` 组装文件；若检测到该构建树采用静态编译 OpenCV（如 `scripts/building/profiles.py` 的 `windows-product` 设置 `BUILD_SHARED_LIBS=OFF`，即 0 个 OpenCV 共享库），**合法放行**并在摘要中打印 `OpenCV=static (0 bundled libs)`（设计方决策）。

同时在 `scripts/` 目录提供双端无记忆本地一键快捷入口：`package-portable-win.bat`（UTF-8/CRLF）与 `package-portable-linux.sh`，内部直接透传调用 `package_portable.py --build`。

### 6.2 封包前四道强制阻断门禁

任一门禁失败立即非零退出并清理半成品压缩包：

1. **门禁 1 · 禁含人脸模型权重**：递归扫描 staging 全目录，拦截任何 `.param`、`.bin`、`.onnx`、`.pb`、`.pbtxt`、`.caffemodel`、`.tflite`、`.pt` 文件（白名单仅放行 `assets/lbpcascade_frontalface.xml`）。
2. **门禁 2 · 禁含运行态与密钥残留**：拦截任何 `data/`、`storage/` 目录或 `*.key`、`*.dpapi`、`config.json`、`*.yml`、`*.jsonl`、`*.csv`、`*.log` 文件。
3. **门禁 3 · 动态库闭环、零构建树泄露与系统库白名单**：
   - **Windows**：纯 Python 解析 staging 内 `win_local_service.exe`、**`vf_service_guard.exe`** 与包内全部 `.dll` 的 PE32+ Import Table，核对所有非 Windows 系统 DLL（排除内置系统 DLL 白名单如 `KERNEL32.dll`、`WS2_32.dll`、`MFPLAT.dll`、`BCRYPT.dll`、`CRYPT32.dll`、`WINHTTP.dll`、`API-MS-WIN-*` 等）全部存在于包根目录（静态 OpenCV 构建树自动 0 外部 OpenCV DLL 通过）；
   - **Linux**：核查 `readelf -d linux_local_service` 包含 `$ORIGIN/lib`；清空 `LD_LIBRARY_PATH` 后运行 `ldd linux_local_service`，拦截任何 `not found` 行、任何指向 `cache/builds/` 或源码树的路径，**以及任何未列入基础系统库白名单的宿主路径**（仅放行来自 `/lib*` 或 `/usr/lib*` 的基础系统库 `libc`/`libm`/`libpthread`/`libdl`/`librt`/`libstdc++`/`libgcc_s`/`ld-linux*`、`libssl.so.3`/`libcrypto.so.3`/`libcurl.so.4` 及其系统基础传递依赖，**严禁 `libav*`/`libgtk*`/`libtbb*`/`libopenjp2*` 混入**）。
4. **门禁 4 · 便携模式离线无头冒烟自检（默认开启，支持 `--skip-smoke`）**：
   - 在 staging 目录通过统一启动入口的 `portable` 子命令（随机空闲端口）启动主服务 → 校验 `GET /api/v1/health` 返回 `200` 且 `GET /` 返回 `200`（含前端 HTML）→ 校验 `data/config/config.json` 创建在 staging `data/` 内、磁盘内路径为相对路径且未污染宿主机系统目录 → 发送优雅停止信号确认退出码 `0` → **彻底删除临时 `data/` 并复核门禁 2** → 生成 `SHA256SUMS.txt` 并压缩封包输出至 `cache/dist/`。

### 6.3 本地交互式环境体检与可选依赖引导向导（`dev-wizard.py`）

针对新环境搭建时“需要哪些工具、Windows 静态 `/MT` 怎么编 `ncnn`、模型放在哪、FFmpegKit 何时重建”分散在不同文档与工具链的问题，在 `scripts/` 目录新增纯 Python 3 标准库（显式 UTF-8）总控向导 `dev-wizard.py` 及双端入口 `dev-wizard.bat`（UTF-8/CRLF）/ `dev-wizard.sh`（UTF-8/LF），薄胶水复用仓库既有 `scripts/run-builds.py`、`scripts/verify_face_models.py`、`scripts/quantize_ncnn_int8.py`、`scripts/ffmpegkit/README.md` 与 `package_portable.py`：

- **交互菜单与子命令双形态**（支持无参数交互菜单与 `doctor` / `build-ncnn` / `import-models` / `optional-tools` 子命令，均支持 `--dry-run` 仅打印命令不落地执行）：
  1. **`[1] 环境体检（Doctor）`**：扫描并列表打印 CMake（校验 ≥ 3.21）、VS2022 / GCC 13、`OPENCV_ROOT` / `OPENCV_CONTRIB_ROOT`、`NCNN_DIR`（Windows 侧额外检测是否含 `/MD` 混链风险）、Node 22 / `pnpm 10.33.0`、Java 21 / Gradle、Android SDK / NDK、`app/libs/` 下 `ffmpeg-kit.aar` 及本地模型就绪状态；缺项直接输出可复制准备命令或指南位置；
  2. **`[2] 引导编译完整运行库（OpenCV / 静态 ncnn）`**：引导校验或从本地源码配置构建 OpenCV 4.10；并支持按 `CMakeLists.txt` 锁定的官方 `ncnn` 提交（`20260113`）编译严格静态运行库至 `cache/deps/ncnn/`（Windows 强制传递 `-DNCNN_BUILD_WITH_STATIC_CRT=ON -DNCNN_SHARED_LIB=OFF -DNCNN_INT8=ON`），编完自动打印可复用的 `NCNN_DIR` 环境变量配置；
  3. **`[3] 模型导入与校验引导`**：仅消费用户**已自行获取并确认许可**的本地模型目录或压缩包（**绝不自动从外网下载非商用权重**），按指引写入本机 `models/` 或已解压便携包的 `models/` 目录，随后自动调用 `scripts/verify_face_models.py` 校验完整性与哈希，并按需引导调用 `scripts/quantize_ncnn_int8.py`；
  4. **`[4] 可选工具按需构建`**：① 在显式展示 GPL 许可提示并获用户确认后，引导调用 `scripts/ffmpegkit/` 工具链重建 `ffmpeg-kit.aar`；② 引导调用 `package_portable.py` 选择普通便携版、`--with-ncnn` 便携版或（仅限本机自测用的）保留宿主 FFmpeg 版打包参数。
- **硬安全红线**：向导在执行任何编译、文件写入或重建动作前**必须先打印完整待执行命令与许可摘要并等待用户显式确认**（或由用户带确认参数执行），严禁未经确认改动宿主机全局环境变量、系统软件或下载受限权重。

---

## 7. 交由实施阶段决定的事项（Left to the Builder）

- Windows PE32+ 导入表解析的纯 Python 最小实现细节（零第三方 `pefile` 依赖）与内置 Windows 系统 DLL 白名单维护；
- `vf-launcher.bat` / `vf-launcher.sh` 的菜单交互排版、端口探测与无头环境浏览器打开兜底；
- 版本号 `<appVersion>` 读取源（沿用 `CMakeLists.txt` 的 `APP_BUILD_ID`）与 `.staging` 临时目录清理策略；
- Windows 预编译 `ncnn.lib` 静态 `/MT` 校验具体方式（如检查 CMakeCache / COFF `.drectve` `DEFAULTLIB:LIBCMT`）；
- `package_portable.py` 的 `--dry-run` / `--verbose` 辅助参数细节。

---

## 8. 风险、平台前提与后续计划路由

### 8.1 平台前提与验收边界

- **Windows 目标机前提**：Windows 10/11 x64（因沿用 `/MT` 无需另装 VC++ 运行库；摄像头采集需开启系统相机隐私权限；缺模型时健康检查报 `degraded` 且 Web 控制台可正常打开）。
- **Linux 目标机前提**：与构建机同代或更新的 x86_64 发行版（基准 Ubuntu 24.04+，需系统已带 `libssl3`/`libcurl4`；用 V4L2 摄像头须将运行用户加入 `video` 组；1A 方案下暂不依赖宿主 FFmpeg，Linux 便携包暂不支持本地 MP4/RTSP 视频流）。
- **诚实验收口径**：单测与本机 staging 冒烟通过**不等于**跨机（另一台干净无开发环境的 Windows / Linux 机器）验收通过；跨机实测需在人工验收单单独记录目标机系统版本、硬件状态与实际观测结果。

### 8.2 后续待评估计划路由

- **CLI 工具独立便携打包（待评估）**：待主服务便携包跑稳后，另行评估是否将 `vf_cli`、`opencv_verify_cli`、`inference_bench_cli` 等工具打包为独立绿色工具包（复用同一 `COMPONENT vf_portable` 或独立 CLI 组件与 `package_portable.py` 底座）。

---

## 9. 已拍板关键决策归档

| 编号 | 决策议题 | 最终结论 | 决策归属 |
|---|---|---|---|
| B1 | 打包组装架构 | **方案 1**：CMake `COMPONENT vf_portable` 精准 `install()` + 统一 Python 打包器及四道门禁 + 本地一键入口 | 用户拍板 |
| B2 | 运行时数据目录模式 | **选项 A**：默认便携零残留（包内 `data/`），支持切换至系统默认配置目录 | 用户拍板 |
| B3 | 服务启动入口形态 | **统一单入口启动器**（`vf-launcher.bat` / `vf-launcher.sh`）：支持双击交互菜单与 CLI 子命令直达 | 用户拍板 |
| B4 | Linux OpenCV 外部依赖 | **方案 1A**：关闭宿主 `FFmpeg`/`GTK`/`Qt`/`TBB`/`GStreamer` 探测，门禁 3 严控基础系统库白名单 | 用户拍板 |
| B5 | `--with-ncnn` 范围与缺失行为 | **方案 2A + 严格报错**：`cmake/linux.cmake` 补条件接入 `${RK_NCNN_TARGET}`（默认 `RK_ENABLE_NCNN=OFF`），启用时缺失预编译 `NCNN_DIR` 直接报错退出（Win 校验 `/MT`） | 用户拍板 |
| B6 | 便携包范围与 CI 边界 | 不接入 CI；开发者 CLI 独立打包归入后续待评估计划；保持 Windows `/MT` 不切 `/MD` | 用户拍板 |
| B7 | 可执行体与 Target 命名对齐 | 对齐上游 M2-3a 保留 `win_local_service` / `linux_local_service`（`vf_service` 仅作命名空间与系统配置目录名） | 设计方决策 |
| B8 | 便携双根解析与相对路径保活 | 便携模式下 `config.json` 落盘保留相对路径、内存按 `<exeDir>`（资产/模型）与 `<dataDir>`（可写运行态）双根解析，移动目录不失效；并存 `--config` 仅覆盖配置及同目录 `.key*` | 设计方决策 |
| B9 | 静态 OpenCV 构建树兼容 | `--from-build-dir` 遇到 `BUILD_SHARED_LIBS=OFF` 静态 OpenCV 时门禁 3 合法放行 0 个打包 OpenCV 共享库 | 设计方决策 |
| B10 | 可选依赖与工具编译引导 | 在 `scripts/` 新增纯本地交互式向导 `dev-wizard.py`（配 `.bat`/`.sh` 单入口），覆盖体检、`/MT` 静态 `ncnn` 引导编译、自备模型导入校验与显式 GPL 确认的 FFmpegKit 构建 | 用户拍板 |
| B11 | 便携包与 `vf_service_guard` 衔接 | **选项 A**：`vf_service_guard.exe` 仅面向 Windows 且支持 `--portable`/`--data-dir`（token/日志落入 `<dataDir>/guard/` 保持零残留）；Windows 便携包内置 `vf_service_guard.exe` 并由 `vf-launcher.bat` 调用；Linux 便携包保持 `vf-launcher.sh` 直接管理 `linux_local_service`（`/api/v1/service/*` 返回 `503 service_guard_unavailable`） | 用户拍板 |
