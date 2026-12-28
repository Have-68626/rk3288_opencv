<!-- DOCSYNC_DOC
type=guide
status=living
as_of=2026-12-28
-->

# 辅助工具入口

工具按职责组织，既有通用/兼容命令保留根入口。构建命令统一见[构建与测试](../docs/guides/build-and-test.md)，模型身份见[模型消费者](../docs/guides/model-storage-and-consumers.md)。

| 位置 | 职责 |
|---|---|
| scripts根 | 仓库门禁、量化入口及已有Windows/设备验证命令；被CI固定调用的名称保留 |
| android/ | 设备状态、运行采样、离线证据与APK检查，说明见Android验证指南 |
| audit/ | 审计映射、评分、展示，具体边界见本目录README |
| testing/ | 套件目录、执行器、证据与原生/前后端契约适配；公开命令保留scripts根入口 |
| building/ | 固定构建配置、身份及独占发布装配；公开入口run-builds.py，复用testing执行器与互斥 |
| lib/ | 单次只读快照的I/O复用，不缓存清理操作的判定 |
| ffmpegkit/ | 固定来源的AAR重建链，具体阶段与消费边界见本目录README |
| src/cpp/tools/ | 需CMake编译的独立工具源码，包括ncnn_calibration_images |
| tests/fixtures/opencv/ | 不含媒体/身份数据的公共参数清单 |
| tests/scripts/ | 行为回归、命令替身和契约检查；原始运行日志不放此处 |
| scripts根（助手运维） | assistant_pair_nodes.py：一次性生成三对 32 字节 PSK 与 210,000 轮 PBKDF2 保底离线 PIN 信封，产出笔记本 0600 配置与机 A/B 导入包（产出物含密钥，禁止入 Git；明文保底 PIN 仅终端一次性展示）。assistant_adb_ops.py：verify 核验 `service.adb.tcp.port == 5555` 且目标 `:5555` 可达（fail-closed）；provision 通过前置核验后执行 `dpm set-device-owner` 与无障碍白名单开通；emergency-unlock 写入 `/data/local/tmp/vf_assistant_escape` 并广播退出 Kiosk。仅依赖 Python 标准库，回归见 `tests/scripts/test_assistant_ops_scripts.py` |
| scripts根（便携包打包） | package_portable.py：Windows/Linux 绿色便携包本地打包器（`--platform`、`--build` 或 `--from-build-dir`、`--preset`、`--with-ncnn`、`--out-dir`、`--skip-smoke`、`--dry-run`、`--verbose`），安装 `COMPONENT vf_portable` 并执行四道阻断门禁，输出 `cache/dist/vf-service-<win或linux>-x64-<ver>-<gitShort>` 归档与 `.sha256`；package-portable-win.bat / package-portable-linux.sh 为一键入口；启动器与说明模板来自 `scripts/portable/`。仅本地执行，不进 CI；跨机分发不得携带 `data/`，详见下文「绿色便携包本地打包」 |
| scripts根（开发向导） | dev-wizard.py：本地交互式环境体检与可选依赖引导向导（纯 Python 3 标准库、显式 UTF-8；无参数中文菜单 `[1]` 环境体检、`[2]` 编译静态 ncnn、`[3]` 模型导入与校验、`[4]` 可选工具、`[0]` 退出；子命令 doctor / build-ncnn / import-models / optional-tools，全部支持 `--dry-run`）；dev-wizard.bat / dev-wizard.sh 为双端快捷入口；纯本地不联网、执行前显式确认、不修改宿主机全局环境，详见下文「本地开发向导」 |

## 绿色便携包本地打包

`scripts/package_portable.py` 是纯 Python 3 标准库本地打包器，只在本机运行、不进 CI：

- 平台与来源：`--platform windows` 或 `linux`；`--build` 使用 `CMakePresets.json` 预设重新配置并构建（Linux 自动净化 `PATH=/usr/bin:/bin:/usr/sbin:/sbin` 并附加 1A 极简 OpenCV 参数），`--from-build-dir <dir>` 复用现有构建树；`--preset` 覆盖预设；`--with-ncnn` 要求有效 `NCNN_DIR` 与 Windows `ncnn.lib` 无 MSVCRT `/MD` 混链，且不触发 FetchContent。
- 输出与选项：`--out-dir` 默认 `cache/dist`；`--skip-smoke` 跳过冒烟；`--dry-run` 仅打印命令与包名；`--verbose` 输出过程细节。产物名 `vf-service-<win|linux>-x64-<ver>-<gitShort>`，Windows 输出 `.zip`，Linux 输出 `.tar.gz`，并生成同名 `.sha256`。
- 模板来源：`scripts/portable/` 提供 `vf-launcher.bat`、`vf-launcher.sh`、`README-PORTABLE.txt` 与 `scripts/portable/models_readme.txt`（覆盖包内 models 目录的 `README.txt`）；双端只放入对应平台启动器。
- 四道阻断门禁：1) 禁止模型权重（仅放行 `assets/lbpcascade_frontalface.xml`）；2) 禁止 `data/`、`storage/`、`*.key`、`*.dpapi`、`config.json`、`*.yml`、`*.jsonl`、`*.csv`、`*.log`；3) Windows 用纯 Python 解析 `win_local_service.exe`、`vf_service_guard.exe` 及全部 `.dll` 的 PE32+ 导入表，Linux 用 `readelf -d` 检查 `$ORIGIN/lib` 与清空 `LD_LIBRARY_PATH` 的 `ldd` 白名单，并把构建树 `libopencv_*.so*` 复制到 `lib/`；4) 默认经 `vf-launcher` 在随机空闲端口拉起无头服务，校验 `/api/v1/health` 与 `/` 返回 200、便携配置为相对路径（Windows 另校验 guard 仅写入 staging `data/guard/`），优雅停止后彻底删除临时 `data/` 并复跑门禁 1 与门禁 2。
- 一键入口：Windows `scripts/package-portable-win.bat`（UTF-8/CRLF）、Linux `scripts/package-portable-linux.sh`（UTF-8/LF）。任一步失败会清理 staging 与半成品归档并以非零退出。
- 模型外部导入与分发：模型权重不随包分发，按包内 models 目录的 `README.txt` 手工放入解压目录的 `models/`（位于 `data/` 外）；仅分发压缩包或确认无运行态残留的目录，切勿分发包含 `data/`、密钥、日志、人脸底库或助手数据的目录。当前启动器与打包结果尚未跨干净目标机实测。

## 本地开发向导

`scripts/dev-wizard.py` 是纯 Python 3 标准库、显式 UTF-8 的本地开发向导，统一汇总环境体检、静态 ncnn 编译引导、本地模型导入校验与可选工具引导；只在本机运行、不进 CI，不访问网络、不自动下载源码或模型权重、不修改宿主机全局环境变量或系统设置。

- 双端快捷入口：Windows `scripts/dev-wizard.bat`（UTF-8/CRLF，`@echo off` + `chcp 65001`，探活 `python`/`py -3` 后转发全部参数并以原退出码退出、不 `pause` 阻塞）；Linux/WSL `scripts/dev-wizard.sh`（UTF-8/LF，`set -euo pipefail`，探测 `python3`/`python` 后 `exec` 转发）。两者均从脚本位置定位仓库根。
- 交互菜单：无参数运行打印中文菜单 `[1] 环境体检`、`[2] 编译静态 ncnn`、`[3] 模型导入与校验`、`[4] 可选工具`、`[0] 退出`；交互输入 EOF 时干净退出不挂起；`--dry-run` 在菜单动作中同样只打印计划；子命令与菜单调用同一核心函数。
- `doctor`（`--dry-run` 兼容只读体检）：逐项列出 CMake（>= 3.21）、Windows VS2022（`VSINSTALLDIR` 需含 `VC/Auxiliary/Build/vcvars64.bat` 或 `VC/Tools/MSVC` 结构，否则回落 `vswhere`）或 Linux GCC 13、`OPENCV_ROOT`/`OPENCV_CONTRIB_ROOT`、`NCNN_DIR`（含 `ncnnConfig.cmake`；Windows 复用 `package_portable.py` 的 `find_msvcrt_linkage` 扫描 `ncnn.lib` 的 COFF `.drectve`，检测到 MSVCRT 或 `/MD` 时标红 FAIL 并提示禁止混链）、Node 22、pnpm 10.33.0、Java 21、Gradle wrapper 9.0、Android SDK（`platforms/android-34`）/NDK（读取 `source.properties` 或目录名显示版本，与 ffmpegkit 固定要求 25.2.9519653 不同时给出 WARN 提示但不阻断常规构建）、`app/libs/ffmpeg-kit.aar` 及本地模型状态（按 `verify_face_models.py` 的 profile 复用模型清单与 SHA-256 引脚；仅部分 profile 就绪时在汇总明确提示）；缺项输出可复制的准备命令或指南位置（如 `docs/guides/build-and-test.md`、`scripts/ffmpegkit/README.md`）；全部 READY 退出 0，有缺项或 FAIL 退出 1。doctor 不联网、不安装依赖、不改环境。
- `build-ncnn`（`--platform windows|linux`、`--source <dir>`、`--prefix <dir>`、`--build-dir <dir>`、`--yes`、`--dry-run`）：动态读取 `CMakeLists.txt` 的 `RK_NCNN_GIT_TAG` 与 `RK_NCNN_GIT_REPOSITORY`（不硬编码过时 tag）；默认源码 `cache/deps/ncnn-src`、安装前缀 `cache/deps/ncnn`、构建目录 `cache/deps/ncnn/build`；Windows 强制传递 `-DNCNN_BUILD_WITH_STATIC_CRT=ON -DNCNN_SHARED_LIB=OFF -DNCNN_INT8=ON` 并关闭非必要组件；校验 `OPENCV_ROOT`/`OPENCV_CONTRIB_ROOT` 本地源码前提，缺失时打印本地 clone/checkout 锁定提交指引，绝不触发 FetchContent 或联网拉取；源码存在时打印 `git -C <source> rev-parse HEAD` 指引并只读校验 HEAD 是否等于锁定提交（不一致时 dry-run WARN、真实执行拒绝继续；绝不自动 checkout；无 git/非仓库时 WARN）；真实执行前打印完整命令与许可摘要并需显式确认（或 `--yes`），完成后仅打印 `NCNN_DIR` 环境变量设置命令而不改宿主机环境。
- `import-models`（`--source <本地目录或压缩包>`、`--target <models 目录>`、`--yes`、`--dry-run`）：只消费用户自行获取并确认许可的本地模型；遇到 URL（http/https/ftp）直接拒绝并提示自行获取，绝不联网；压缩包校验路径穿越、绝对路径与符号链接/设备/硬链接成员，校验单文件/总量上限与 zip 异常压缩比，拒绝 Windows 保留名（如 CON/COM1）及大小写冲突/规范化后重复路径，仅复制权重后缀（`.param`/`.bin`/`.onnx`/`.pb`/`.pbtxt`/`.caffemodel`/`.tflite`/`.pt`）与必要 license/notice 文本，拒绝 LFS pointer 与空模型文件；来源 `manifest.json` 一律跳过并 WARN，不复制、不覆盖目标引脚，校验仅以目标导入前已有 manifest 为基准（目标原本无 manifest 时明确 WARN 仅做完整性校验）；逐条剥离前导 `models/` 前缀避免嵌套；写入采用临时文件与备份，写入失败或校验 FAIL 自动回滚（恢复旧文件/删除新文件与本次新建空目录）并列出回滚清单；复制前打印清单并需显式确认（或 `--yes`）；复制后复用 `scripts/verify_face_models.py` 的 `sha256_hex`、`is_lfs_pointer`、`load_manifest_pins` 核对完整性、LFS 状态与 manifest 引脚，并仅打印 `scripts/quantize_ncnn_int8.py` 量化引导命令，不自动量化；目标目录内已存在符号链接/junction 逃逸成员拒绝写入。
- `optional-tools`（`--ffmpegkit [--yes-gpl] [--yes]` 或 `--package normal|ncnn|host-ffmpeg`，均支持 `--dry-run`）：FFmpegKit 引导复用 `scripts/ffmpegkit/README.md` 固定链路（prepare-native.py → run-native.sh → collect-native.py → build-java.py → bundle-aar.py），先打印 GPL/许可摘要与完整命令，必须 `--yes-gpl` 或交互确认 GPL 才继续，未确认或拒绝时零进程零写入；真实执行还需显式执行确认（或 `--yes`），候选 AAR 落 `cache/builds/` 下、不覆盖消费件。便携打包引导调用 `scripts/package_portable.py --platform <host> --build`（普通便携版）或追加 `--with-ncnn`（便携 ncnn 版），确认前同样打印许可摘要（OpenCV Apache-2.0 / ncnn BSD-3-Clause，详见 `CREDITS.md`）并保持 P3-2 四道阻断门禁、不提供绕过参数；保留宿主 FFmpeg 版仅提供本机自测说明，不进入便携包。
- 硬安全红线：任何编译、文件写入、重建或打包前必须先打印完整命令与许可摘要并取得显式确认（或显式确认参数）；不自动下载受限权重、不访问外网、不改宿主机全局环境变量或系统软件。

## Windows批处理约定

三个构建/验证入口从脚本位置定位仓库，CMake显式使用-S/-B，源码与输出不依赖调用终端的当前目录。脚本以UTF-8和CRLF保存；根 `.gitattributes` 现有规则覆盖 `scripts/*.bat` 与 `scripts/portable/*.bat`，新增的 `package-portable-win.bat` 位于 `scripts/` 根，由现有规则保护，无需修改 `.gitattributes`。

- build_android.bat：独立Android验证CLI树cache/builds/android-opencv-ninja-armeabi-v7a；不是Gradle APK入口。
- verify_opencv_host.bat：Host CLI树cache/builds/windows-opencv-vs2022-x64，报告cache/reports/opencv-host；检查真实退出码后再检查SUMMARY标记。
- verify_faces_test_set01.bat：共用上述Host CLI树，默认报告cache/reports/test-set01；显式相对输入/输出路径仍相对调用终端，默认路径相对仓库。
- verify_face_models.py：独立模型身份校验，默认报告cache/reports/face-models，可显式指定--report。
- package-portable-win.bat：绿色便携包一键入口，从脚本位置定位仓库根并转发 `--platform windows --build` 与额外参数到 `package_portable.py`；复用已有构建树时直接调用 `package_portable.py --from-build-dir`。
- dev-wizard.bat：本地开发向导一键入口，从脚本位置定位仓库根并转发全部参数到 `scripts/dev-wizard.py`；不携带 pause 阻塞自动化。

真实图像验证需操作者准备并授权数据；本轮自动回归仅使用合成命令/图片夹具，不读取现有私有图片或识别日志。工具输出不自动入库，也不以忽略规则推定可以删除。

固定可复用产物目录不代表跨工具链兼容：更换生成器、ABI、CRT或后端须使用新的构建树，不能直接搬旧CMake目录。新源码、回归和发现说明入库；旧缓存原件按来源/消费者退出条件单独处理。


## 本地测试统筹

构建调度使用`run-builds.py`，输入、固定配置、分阶段退出码与产物复核见[本地构建统筹](../docs/guides/build-coordination.md)；不改变下述七类测试套件。

统一调度入口为 `scripts/run-test-suites.py`，支持list/plan/run和明确套件选择；使用说明、环境参数、互斥、退出码及证据边界见[测试统筹](../docs/guides/test-suite-coordination.md)。不会安装依赖、访问设备或将跳过/旧报告签署为通过；原有独立脚本继续有效。

`scripts/check-test-suite-mutations.py`在隔离副本执行固定六组行为变异，先验证未修改基线，外层清理自有进程；只有当前JUnit中的真实断言失败才计检出。参数、退出码与本次报告位置同见[测试统筹](../docs/guides/test-suite-coordination.md#验证统筹器自身)，不依赖cache中的旧驱动。

其他入口：run-native-tests.py采集原生混合框架；check-web-contract.py验证隔离本机真实前后端；record-ci-result.py归档CI原始码与新鲜JUnit/LCOV；check-raii-violations.py及兼容sh检查两个Android锁族的词法边界；check-validation-inputs.py仅作显式离线资产预检，齐备也退出77，不签署真人精度或设备验收。详细限制与参数见上述指南。
