<!-- DOCSYNC_DOC
type=guide
status=living
as_of=2026-12-28
-->

# 构建与测试

以下命令从仓库根目录执行。Android、Windows 与 Linux 均为开发目标；Linux 用 WSL 构建，见本页「Linux（WSL）」一节，CI 中由 `linux` job 覆盖全量 OpenCV 构建。依赖版本与来源见[CREDITS](../../CREDITS.md)，本页统一维护操作前提和命令。

新建独立CMake树放在 `cache/builds/`；已有树含绝对路径，不直接搬移。示例中的OpenCV路径须替换为本机源码目录，不能指向安装目录。

本地CMake预设名称保持default/windows/linux/android，新树分别进入cache/builds/core-ninja、windows-vs2022-x64、linux-gcc13、android-ninja-armeabi-v7a。批处理CLI独立树另以用途/ABI命名；已有树不直接移动。Android真实测试源目录见[模块入口](../../app/README.md)。

需要固定配置、隔离构建树及Web→Windows独占产品装配时，使用[本地构建统筹](build-coordination.md)。构建与verify分别出具报告，保留本页原生入口及现有验收门槛。

## C++核心快通道（PowerShell）

```powershell
cmake -S . -B cache/builds/core-tests -G Ninja -DRK_SKIP_OPENCV=ON
cmake --build cache/builds/core-tests --target core_unit_tests
ctest --test-dir cache/builds/core-tests -R '^core_unit_tests$' --output-on-failure
```

此处只验收已构建的核心测试，不表示完整推理或全部CI通过。

## Windows服务与选定测试（PowerShell）

前提：VS2022 x64工具链、OpenCV源码及opencv_contrib源码。ncnn默认关闭；需要它时另指定 `RK_ENABLE_NCNN=ON` 和匹配静态CRT的安装，见[构建怪异项](../../AGENTS.md#essential-build-quirks)。

```powershell
cmake -S . -B cache/builds/windows-tests -G 'Visual Studio 17 2022' -A x64 `
  -DOPENCV_ROOT='path/to/opencv' -DOPENCV_CONTRIB_ROOT='path/to/opencv_contrib'
cmake --build cache/builds/windows-tests --config Release --target win_local_service
```

上述仅构建服务。运行测试前须构建对应可执行文件，不能随即执行未筛选的全体CTest：

```powershell
cmake --build cache/builds/windows-tests --config Release --target core_unit_tests win_unit_tests face_infer_unit_tests win_face_database_perf
ctest --test-dir cache/builds/windows-tests -C Release `
  -R '^(core_unit_tests|win_unit_tests|face_infer_unit_tests|win_face_database_perf)$' --output-on-failure
```

这是选定四个测试目标，非全量CI。其他目标或独立ncnn精度测试须先构建，再用相应CTest名称筛选；精度缺输入的跳过不等于精度通过。框架与跳过说明见[DEVELOP](../../DEVELOP.md#43-测试框架)。

本机原生程序若在系统临时目录写入时返回Windows错误码5，应先核验目录访问权限。可在独立测试进程内将TEMP/TMP指向本次cache/reports下的可写临时目录，并给pytest显式传入--basetemp；不改系统环境或目录ACL。CTest与Python回归分别使用独立临时目录，保留原失败记录后完整复跑，不能跳过工具行为用例。

<a id="linux-wsl"></a>
## Linux（WSL）

前提：WSL2 Ubuntu 24.04（GCC 13、CMake ≥3.28、Ninja），以及 OpenCV 与 opencv_contrib 源码目录（版本与 CI 一致，4.10.0）。构建树放仓库内 `cache/builds/linux-gcc13`。

```bash
# WSL 默认继承 Windows PATH；不净化时 CMake 会把 Anaconda 的 Windows 版 OpenJPEG/tiff 当成依赖
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
export OPENCV_ROOT=/mnt/d/ProgramData/OpenCV/opencv-4.10.0
export OPENCV_CONTRIB_ROOT=/mnt/d/ProgramData/OpenCV/opencv_contrib-4.10.0
cmake --preset linux
cmake --build --preset linux -j "$(nproc)" --target \
  core_unit_tests core_gtest_tests face_infer_unit_tests \
  vf_cli opencv_verify_cli inference_bench_cli
ctest --preset linux -R 'unit_tests|core_gtest_tests|engine_run_reentry_behavior' --output-on-failure
```

只跑核心快通道（不带 OpenCV，约两分钟）：

```bash
cmake -S . -B cache/builds/linux-core -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DRK_SKIP_OPENCV=ON -DRK_BUILD_CORE_UNIT_TESTS=ON
cmake --build cache/builds/linux-core --target core_unit_tests -j "$(nproc)"
ctest --test-dir cache/builds/linux-core -R '^core_unit_tests$' --output-on-failure
```

注意：

- Ninja 单配置必须显式 `CMAKE_BUILD_TYPE`（`linux` 预设已设 Release）；缺省时 OpenCV 自带的 libjpeg-turbo 在 configure 阶段报 `string no output variable specified`。
- GitHub 网络抖动时 FetchContent 拉 googletest 会连续失败；可先克隆 `release-1.12.1` 到 `cache/deps/googletest`，再加 `-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=<该目录>`。
- 若仍解析到 Windows 侧包，先删除 `CMakeCache.txt` 重配；需要确定性时可加 `-DWITH_TIFF=OFF -DWITH_OPENJPEG=OFF`（本用途不需要这两个编码）。
- `scripts/run-builds.py` 的各配置以 Windows 宿主为前提，不覆盖 Linux；Linux 以本节命令为准。

ARM 交叉编译（只编不跑，工具链文件在 `cmake/toolchains/`；本机需先安装 `g++-arm-linux-gnueabihf` 与 `g++-aarch64-linux-gnu`）：

```bash
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
export OPENCV_ROOT=/mnt/d/ProgramData/OpenCV/opencv-4.10.0
export OPENCV_CONTRIB_ROOT=/mnt/d/ProgramData/OpenCV/opencv_contrib-4.10.0
for a in armhf aarch64; do
  cmake -S . -B "cache/builds/linux-$a-cross" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$PWD/cmake/toolchains/linux-$a.cmake" \
    -DCMAKE_BUILD_TYPE=Release -DOPENCV_ROOT="$OPENCV_ROOT" \
    -DOPENCV_CONTRIB_ROOT="$OPENCV_CONTRIB_ROOT"
  cmake --build "cache/builds/linux-$a-cross" -j "$(nproc)" --target \
    core_unit_tests core_gtest_tests face_infer_unit_tests \
    vf_cli opencv_verify_cli inference_bench_cli
  file "cache/builds/linux-$a-cross/bin/vf_cli"   # 确认确为目标架构
done
```

交叉编译通过只证明可在该架构编译，不证明运行、性能或 RK3288 真机可用。

Linux 运行时服务（阶段 4 初版；需要 `libssl-dev` 与 `libcurl4-openssl-dev`）：

```bash
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
export OPENCV_ROOT=/mnt/d/ProgramData/OpenCV/opencv-4.10.0
export OPENCV_CONTRIB_ROOT=/mnt/d/ProgramData/OpenCV/opencv_contrib-4.10.0
cmake --preset linux
cmake --build --preset linux -j "$(nproc)" --target linux_local_service
# 冒烟：默认绑定 127.0.0.1:8080，配置走 XDG（$XDG_CONFIG_HOME/rk_wcfr 或 ~/.config/rk_wcfr）
RK_WCFR_CONFIG=/tmp/rk-wcfr/config.json ./cache/builds/linux-gcc13/bin/linux_local_service &
curl -s -o /dev/null -w '%{http_code}\n' http://127.0.0.1:8080/api/v1/health   # 期望 200
kill -TERM %1
```

缺模型资产时健康接口返回 `degraded` 属预期；密钥文件在 Linux 上以 0600 权限保存（无 DPAPI 等价物），密文格式与 Windows 逐字节互通——跨平台一致性由 `tests/cpp/test_crypto_vectors.cpp` 的固定 nonce 向量回归保证，该用例随 `core_gtest_tests` 在 `linux` job 的 CTest 过滤内运行；Windows 旧版本写入的密文（AAD 未计入 tag）在读取时按空 AAD 回退解密，下次保存自动以新语义重写。

## 绿色便携包本地打包

便携包打包器 `scripts/package_portable.py` 仅本地运行、不进 CI，工具参数与门禁细节见 [scripts/README](../../scripts/README.md)。打包器会安装 `COMPONENT vf_portable`、覆盖模板并执行四道阻断门禁（模型权重、运行态/密钥/日志、Windows PE32+ 或 Linux `readelf`/`ldd` 依赖、随机端口冒烟与临时 `data/` 清理复查），产物写入 `cache/dist`：Windows 为 `.zip`、Linux 为 `.tar.gz`，均附带 `.sha256`。`--dry-run` 只打印命令与包名；`--with-ncnn` 要求有效 `NCNN_DIR` 且不触发 FetchContent。

Windows（PowerShell，可复用已有构建树）：

```powershell
python scripts/package_portable.py --platform windows --from-build-dir cache/builds/windows-tests
python scripts/package_portable.py --platform windows --build
.\scripts\package-portable-win.bat
```

Linux（WSL；`--build` 会自动净化 `PATH=/usr/bin:/bin:/usr/sbin:/sbin` 并附加 1A 极简 OpenCV 参数）：

```bash
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
export OPENCV_ROOT=/path/to/opencv-4.10.0
export OPENCV_CONTRIB_ROOT=/path/to/opencv_contrib-4.10.0
python3 scripts/package_portable.py --platform linux --from-build-dir cache/builds/linux-gcc13
python3 scripts/package_portable.py --platform linux --build
bash scripts/package-portable-linux.sh
```

解压后使用包内唯一入口启动并体检（Linux 用 `vf-launcher.sh`，Windows 用 `vf-launcher.bat`）：

```bash
./vf-launcher.sh portable --port 8080
./vf-launcher.sh health 8080
```

便携模式数据只写入包内 `data/`；模型权重不随包分发，须按包内 models 目录的 `README.txt` 手工放入解压目录的 `models/`。仅分发压缩包或确认无运行态残留的目录，切勿分发包含 `data/`、密钥或日志的目录。当前便携流程尚未跨干净目标机实测。

## 本地开发向导（dev-wizard）

新环境搭建可用 `scripts/dev-wizard.py`（纯 Python 3 标准库、显式 UTF-8）统一体检与引导；它只在本机运行、不进 CI，不访问网络、不自动下载源码或受限模型权重、不修改宿主机全局环境变量或系统设置。双端快捷入口为 `scripts/dev-wizard.bat`（UTF-8/CRLF）与 `scripts/dev-wizard.sh`（UTF-8/LF），均转发全部参数与原退出码。详细参数与边界见 [scripts/README](../../scripts/README.md)。

无参数运行打印中文菜单：

```powershell
python scripts/dev-wizard.py
# [1] 环境体检  [2] 编译静态 ncnn  [3] 模型导入与校验  [4] 可选工具  [0] 退出
```

等价子命令（全部支持 `--dry-run`，只打印计划/命令、不写文件、不编译、不执行副作用）：

```powershell
# 环境体检：不联网、不改环境；全部就绪退出 0，有缺项/FAIL 退出 1
python scripts/dev-wizard.py doctor --dry-run

# 静态 ncnn 编译引导：动态读取 CMakeLists.txt 的 RK_NCNN_GIT_TAG / RK_NCNN_GIT_REPOSITORY
python scripts/dev-wizard.py build-ncnn --platform windows --dry-run

# 本地模型导入与校验（拒绝 URL；仅本地目录或压缩包）
python scripts/dev-wizard.py import-models --source <本地模型目录或压缩包> --target models --dry-run

# 可选工具：FFmpegKit 需显式 GPL 确认；便携打包参数引导不绕过四道门禁
python scripts/dev-wizard.py optional-tools --ffmpegkit --yes-gpl --dry-run
python scripts/dev-wizard.py optional-tools --package normal --dry-run
python scripts/dev-wizard.py optional-tools --package ncnn --dry-run
```

- `doctor`：检查 CMake（>= 3.21）、Windows VS2022（`VSINSTALLDIR` 需具 VS2022 基本结构，否则回落 `vswhere`）或 Linux GCC 13、`OPENCV_ROOT`/`OPENCV_CONTRIB_ROOT`、`NCNN_DIR`（含 `ncnnConfig.cmake`；Windows 额外扫描 `ncnn.lib` 的 COFF `.drectve`，检测到 MSVCRT 或 `/MD` 时标红 FAIL 并提示禁止混链）、Node 22、pnpm 10.33.0、Java 21、Gradle wrapper 9.0、Android SDK（`platforms/android-34`）/NDK（显示版本，与 ffmpegkit 固定 25.2.9519653 不同时给出 WARN 提示但不阻断常规构建）、`app/libs/ffmpeg-kit.aar` 与本地模型状态（仅部分 profile 就绪时在汇总提示）；缺项给出可复制准备命令或指南位置。
- `build-ncnn`：默认源码 `cache/deps/ncnn-src`、安装前缀 `cache/deps/ncnn`、构建目录 `cache/deps/ncnn/build`；Windows 强制传递 `-DNCNN_BUILD_WITH_STATIC_CRT=ON -DNCNN_SHARED_LIB=OFF -DNCNN_INT8=ON`；缺失本地源码时只打印 clone/checkout 锁定提交指引，不触发 FetchContent；源码存在时只读核对 HEAD 是否等于锁定提交（不一致时 dry-run WARN、真实执行拒绝继续，绝不自动 checkout；非 git 仓库 WARN）；真实编译须打印完整命令并显式确认（或 `--yes`），完成后仅打印 `NCNN_DIR` 设置命令。
- `import-models`：仅消费用户自行获取并确认许可的本地目录或压缩包，拒绝 URL、路径穿越/符号链接/设备/硬链接成员、Windows 保留名、大小写冲突、单文件/总量超限与 zip 异常压缩比、LFS pointer 与空模型文件；来源 `manifest.json` 跳过并 WARN，不覆盖目标引脚，校验仅以目标导入前已有 manifest 为基准（目标无 manifest 时明确 WARN 仅做完整性校验）；写入失败或校验 FAIL 自动回滚并列出清单；复制前打印文件清单并需显式确认（或 `--yes`）；复制后复用 `scripts/verify_face_models.py` 校验完整性、LFS 状态与 manifest SHA-256 引脚，并只打印 `scripts/quantize_ncnn_int8.py` 量化引导命令，不自动量化。
- `optional-tools`：FFmpegKit 链路按 [FFmpegKit 离线重建工具](../../scripts/ffmpegkit/README.md) 固定步骤执行，先展示 GPL/许可摘要与完整命令，必须 `--yes-gpl` 或交互确认 GPL 才继续；便携打包引导对应 `scripts/package_portable.py --platform <host> --build` 或追加 `--with-ncnn`，确认前打印许可摘要（OpenCV Apache-2.0 / ncnn BSD-3-Clause，详见 `CREDITS.md`）并保持四道阻断门禁不变；保留宿主 FFmpeg 版仅作本机自测说明，不进入便携包。

## Android

PowerShell：

```powershell
.\gradlew.bat --no-daemon :app:assembleDebug :app:testDebugUnitTest :app:lintDebug
```

POSIX宿主（仅作为Android构建宿主）：

```bash
./gradlew --no-daemon :app:assembleDebug :app:testDebugUnitTest :app:lintDebug
```

真实后端需要正确的OpenCV/ncnn安装及双ABI配置。显式mock构建 `-PRK_SKIP_OPENCV=true` 只用于对应桩测试，不证明真实识别可用。Java、NDK及ABI约束见[助手指南](../../AGENTS.md#essential-build-quirks)。

跨平台共享NCNN_DIR时，Android构建须在当前进程将其指向含armeabi-v7a和arm64-v8a的Android SDK根，而非Windows的x64 SDK。Gradle依据两个ABI目录是否存在选择RK_ENABLE_NCNN；路径不匹配会关闭ncnn，assembleDebug成功不能证明启用。验收须核对两ABI的CMakeCache及native-lib编译定义，并将APK的.text摘要绑定到对应构建产物。不覆写系统环境变量。

## Web单测与构建

```powershell
pnpm -C web install --frozen-lockfile
pnpm -C web lint
pnpm -C web test
pnpm -C web build
```

产物在 `src/service/app/webroot/`，受Git跟踪。依赖安装不等于Cypress二进制可用；先确认本机已有与锁文件匹配的Cypress缓存，不擅自清理旧缓存。

## Cypress E2E与覆盖率

Windows完整驱动会准备带插桩的Vite、等待就绪、运行E2E及覆盖率报告，并清理自己的作业：

```powershell
pwsh -NoProfile -File scripts/run-web-e2e.ps1
```

手动运行须分两个终端；普通E2E也需要预先启动服务器。以下PowerShell示例提供插桩代码，API由现有Cypress用例隔离，不是真实后端验收。

终端一，从仓库根进入Web目录：

```powershell
Set-Location web
$env:CYPRESS_COVERAGE = '1'
node node_modules/vite/bin/vite.js --host 127.0.0.1 --port 5173 --strictPort
```

终端二，从仓库根执行：

```powershell
$env:CYPRESS_BASE_URL = 'http://127.0.0.1:5173'
pnpm -C web e2e:run:coverage
if ($LASTEXITCODE -ne 0) { throw 'E2E失败，停止覆盖率验收' }
pnpm -C web coverage:report
if ($LASTEXITCODE -ne 0) { throw '覆盖率未达到现有门槛' }
```

`e2e:run` 只调用Cypress；`e2e:run:coverage` 负责子进程环境隔离、旧计数归档及执行，不启动Vite，也不代替单独的覆盖率门槛检查。服务器端须在启动前设置插桩变量；仅给Cypress设置变量无效。当前插件默认只插桩serve；`vite build`/`pnpm preview` 不能替代上述覆盖率服务器，preview默认端口也不同。

手动终止服务器后，在各自终端清除本次设置的变量。不要停止用户原有服务或覆写系统环境变量。一次E2E通过不代替Windows真实API或设备验收。

## 本地门禁与验收边界

文档修改运行 `node scripts/docs-sync-audit.js --skip-links` 与 `git diff --check`。完整CI的job与非门禁边界见[CI说明](../../AGENTS.md#ci-pipeline)；本页的选定命令不能冒充全量CI。


需要串行协调多个套件并汇总新鲜证据时，使用[本地测试统筹](test-suite-coordination.md)。先list/plan确认前置，再明确run范围；统筹结果不替代远端CI或真机验收。
