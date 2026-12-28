<!-- DOCSYNC_DOC
type=guide
status=living
as_of=2026-12-28
-->

# Linux 服务部署（初版）

本页描述 `linux_local_service` 的构建、配置与部署方式。**当前为初版**：已完成构建、健康接口与 SIGTERM 退出验证；真实摄像头、systemd 实机、ARM 运行均未验收。设计见 [Linux 运行时服务设计](../designs/linux-runtime-service.md)。

## 前提

- Ubuntu 24.04（GCC 13）、OpenCV 4.10 源码（`OPENCV_ROOT` / `OPENCV_CONTRIB_ROOT`）、`libssl-dev`、`libcurl4-openssl-dev`。
- 安装位置建议 `/opt/rk_wcfr/`（二进制 + `webroot/`），配置文件放运行账号的 XDG 目录。
- 服务默认只绑定 `127.0.0.1`；M4-2b 起可用 `--host <addr>` 绑定非回环地址，但必须同时设置
  `VF_SERVICE_HTTP_AUTH_TOKEN`（为空则拒绝启动），并自行评估暴露面与防火墙策略。
- **摄像头权限**：V4L2 采集节点（`/dev/video*`）通常属 `video` 组。服务 unit 已用 `SupplementaryGroups=video` 附加该组；
  部署前仍建议核验运行账号可见的采集节点：`sudo -u rk-wcfr ls -l /dev/video*`（或在 unit 生效后看
  `journalctl -u rk-wcfr` 的枚举结果）。容器/最小发行版可能没有 `video` 组，此时需按实际设备节点属主调整。
- **格式列表口径**：只报告内核可枚举的格式——离散尺寸/帧率逐项列出，步进/连续类型取边界值；
  `VIDIOC_G_FMT`/`VIDIOC_G_PARM` 也失败且无可用格式的节点会被跳过，不再伪造 `0x0@30`。
  因此实际列表可能比旧版本短，属预期行为。

## 构建与安装

```bash
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
export OPENCV_ROOT=/path/to/opencv-4.10.0
export OPENCV_CONTRIB_ROOT=/path/to/opencv_contrib-4.10.0
cmake --preset linux
cmake --build --preset linux -j "$(nproc)" --target linux_local_service
sudo install -d /opt/rk_wcfr
sudo cp cache/builds/linux-gcc13/bin/linux_local_service /opt/rk_wcfr/
sudo cp -r cache/builds/linux-gcc13/bin/webroot /opt/rk_wcfr/
```

模型与底库不放包内：按[模型存储与消费](model-storage-and-consumers.md)在配置里显式指向外部目录；缺模型时服务以 `degraded` 状态运行，健康接口返回原因码。

## 配置与密钥

- 配置路径：`RK_WCFR_CONFIG`（显式指定）→ `$XDG_CONFIG_HOME/rk_wcfr/config.json` → `~/.config/rk_wcfr/config.json`。格式与 Windows 共用同一 JSON Schema。
- 密钥：同目录 `config.key`，**权限 0600**（启动时创建；`stat -c '%a' config.key` 应为 `600`）。Linux 没有 DPAPI 等价物：同机同账号的其他进程可读取该密钥，这是与 Windows 的威胁差异。
- 配置正文（`config.json`）本身为 0644，其中敏感字段（`poster.postUrl`）在落盘时用 AES-256-GCM 加密，AAD 与 Windows 一致并计入 tag（2026-11-05 起）。Windows 旧版本写入的密文（AAD 未认证）在读取时按空 AAD 回退解密，下次保存自动升级；跨平台互通由 `tests/cpp/test_crypto_vectors.cpp` 的固定向量回归覆盖。

## systemd

示例 unit（`docs/guides/linux-service/rk-wcfr.service`）：

```ini
[Unit]
Description=rk_wcfr face recognition service
After=network-online.target
Wants=network-online.target

[Service]
Type=simple
User=rk-wcfr
Group=rk-wcfr
# Task 5a：V4L2 采集节点通常属 video 组；不依赖把 video 写进账号主组，由 systemd 附加。
SupplementaryGroups=video
ExecStart=/opt/rk_wcfr/linux_local_service
Environment=XDG_CONFIG_HOME=/var/lib/rk-wcfr/.config
Environment=HOME=/var/lib/rk-wcfr
Restart=on-failure
RestartSec=3
# 服务自行处理 SIGTERM：停止时先等待进程退出码 0
TimeoutStopSec=15
NoNewPrivileges=true
PrivateTmp=true
ProtectSystem=strict
ProtectHome=read-only
ReadWritePaths=/var/lib/rk-wcfr

[Install]
WantedBy=multi-user.target
```

```bash
sudo install -m 0644 docs/guides/linux-service/rk-wcfr.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now rk-wcfr.service
curl -s http://127.0.0.1:8080/api/v1/health
```

## 验证与回滚

- 冒烟：`curl -s -o /dev/null -w '%{http_code}' http://127.0.0.1:8080/api/v1/health` 期望 `200`；`systemctl stop rk-wcfr` 应在 `TimeoutStopSec` 内退出（SIGTERM → 退出码 0）。
- 日志：`journalctl -u rk-wcfr -f`；文件日志位置见配置 `log.logDir`。
- 回滚：保留上一版二进制与 `webroot/`；配置与密钥**不要**跨机器复制（Linux 密钥按文件权限保护，复制后属主与权限必须重建）。

## 绿色便携包（Linux 1A 极简构建）

便携包仅在本机打包、不进 CI；工具与门禁说明见 [scripts/README](../../scripts/README.md)。

- 构建前提：Ubuntu 24.04（GCC 13）、CMake >= 3.21、Ninja、OpenSSL 与 libcurl 开发包，并导出 `OPENCV_ROOT`（源码根）与 `OPENCV_CONTRIB_ROOT`。Linux `--build` 会自动把子进程 `PATH` 净化为 `/usr/bin:/bin:/usr/sbin:/sbin`，并附加 1A 极简 OpenCV 参数：`WITH_FFMPEG/GTK/QT/TBB/VTK/GSTREAMER=OFF`、`BUILD_JPEG/PNG/ZLIB/WEBP=ON`，同时关闭 TIFF/OpenJPEG/OpenEXR/libdc1394/libgphoto2，避免把宿主 FFmpeg/GTK/TBB/OpenJPEG 带入包内。
- 打包命令（在 WSL 或 Linux 仓库根执行）：

```bash
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
export OPENCV_ROOT=/path/to/opencv-4.10.0
export OPENCV_CONTRIB_ROOT=/path/to/opencv_contrib-4.10.0
# 重新配置并构建后打包，或复用已有构建树
python3 scripts/package_portable.py --platform linux --build
python3 scripts/package_portable.py --platform linux --from-build-dir cache/builds/linux-gcc13
# 一键入口（等价于 --build）
bash scripts/package-portable-linux.sh
```

需要 ncnn 时设置有效的 `NCNN_DIR`（含 `ncnnConfig.cmake`）并追加 `--with-ncnn`；`--dry-run` 只打印命令与包名。产物默认写入 `cache/dist/vf-service-linux-x64-<ver>-<gitShort>.tar.gz` 与同名 `.sha256`。

- 包内布局：`linux_local_service`、`lib/`（由打包器从构建树复制实际依赖的 `libopencv_*.so*` 及 SONAME 软链，并用纯 Python 原地把复制后共享库的 `DT_RUNPATH`/`DT_RPATH` 改写为 `$ORIGIN` 零填充；若 `BUILD_SHARED_LIBS=OFF` 则合法跳过并打印 `OpenCV=static (0 bundled libs)`）、`vf-launcher.sh`、`README-PORTABLE.txt`、`webroot/`、`assets/`、`config/`、`tools/`、models 目录的 `README.txt`（源 `scripts/portable/models_readme.txt`）。
- 已知边界：OpenCV/IPPICV 可能在非 RUNPATH 数据段内嵌构建期路径字符串（如 `libopencv_core.so` 中的 IPPICV 路径），打包器只改写 `DT_RUNPATH`/`DT_RPATH`，不会自动改写这类数据段字符串；该残留不影响 `readelf -d`/`ldd` 门禁与运行，若要求归档零构建路径字符串，需单独评估 OpenCV/IPPICV 重建参数或 strip/scrub 流程。
- 门禁：禁止模型权重；禁止 `data/`、`storage/`、`*.key`、`*.dpapi`、`config.json`、`*.yml`、`*.jsonl`、`*.csv`、`*.log`；`readelf -d` 校验 `$ORIGIN/lib` 且清空 `LD_LIBRARY_PATH` 的 `ldd` 仅允许 staging `lib/` 内 `libopencv_*` 与系统基础库白名单（含 `libssl.so.3`、`libcurl.so.4`），严禁 `not found`、构建树泄漏与 `libav*`/`libgtk*`/`libtbb*`/`libopenjp2*`；默认随机端口冒烟校验 `/api/v1/health`、`/` 与 `data/config/config.json` 相对路径，优雅停止后删除临时 `data/` 并复跑门禁 1 与门禁 2。
- 解压与启动：

```bash
tar -xzf vf-service-linux-x64-<ver>-<gitShort>.tar.gz
cd vf-service-linux-x64-<ver>-<gitShort>
bash vf-launcher.sh portable --port 8080
bash vf-launcher.sh health 8080
```

- 模型外部导入：包内不随包分发任何权重；按包内 models 目录的 `README.txt` 将自行取得并确认许可的模型放入解压目录的 `models/`（该目录位于 `data/` 之外）。
- 目标机前提：Ubuntu 24.04+ 或同等基础库（glibc、libstdc++、libgcc_s、`libssl3`、`libcurl4` 及其系统传递依赖）；不需要目标机安装 FFmpeg/GTK/Qt/TBB/OpenJPEG，也不使用系统 OpenCV。当前便携流程尚未跨干净目标机实测。
- 分发警示：仅分发 `.tar.gz` 压缩包或确认无运行态残留的目录；**切勿分发包含 `data/`、密钥（`config.key`）、日志、人脸底库或助手数据的目录**。

## 未覆盖

真实摄像头采集、ARM 实机运行、TLS 终止、多实例与文件锁均未验证；不要把本页当作运行验收证据。
设备枚举已按 `VIDIOC_QUERYCAP` 过滤非采集节点并枚举格式/帧率，但**未在实机**核对过具体设备的枚举结果。
