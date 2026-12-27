视觉识别本地服务 · Windows / Linux 绿色便携包说明
=================================================

一、包内目录
------------
  vf-launcher.bat         Windows 唯一用户启动入口
  vf-launcher.sh          Linux 唯一用户启动入口
  win_local_service.exe   Windows 主服务可执行文件
  vf_service_guard.exe    Windows 守护进程（由 vf-launcher.bat 调用）
  linux_local_service     Linux 主服务可执行文件（由 vf-launcher.sh 直接启动）
  lib/                    Linux 自编译 OpenCV 运行时动态库
  webroot/                Web 控制台静态资源
  assets/                 lbpcascade_frontalface.xml 等只读资产
  config/                 holidays_sample.json 等只读样例配置
  models/                 空目录占位（自备模型放置说明见 models/README.txt）
  tools/                  assistant_pair_nodes.py、assistant_adb_ops.py
  data/                   便携模式可写运行态目录（仅在本机运行时生成）

二、快速开始
------------
Windows：双击 vf-launcher.bat，或在命令行运行：
  vf-launcher.bat portable [额外服务参数...]
  vf-launcher.bat system   [额外服务参数...]
  vf-launcher.bat lan --token <值> [额外服务参数...]
  vf-launcher.bat health   [port]

Linux：在终端运行：
  ./vf-launcher.sh portable [额外服务参数...]
  ./vf-launcher.sh system   [额外服务参数...]
  ./vf-launcher.sh lan --token <值> [额外服务参数...]
  ./vf-launcher.sh health   [port]

无参数运行会弹出中文交互菜单：
  [1] 便携模式启动（默认推荐，自动打开浏览器）
  [2] 系统目录模式启动
  [3] 局域网安全模式启动（配合桌面助手）
  [4] 服务健康检查
  [5] 打开 Web 控制台
  [6] 桌面助手运维工具箱

三、便携模式与数据目录
----------------------
- 便携模式（portable，或菜单 [1]）使用 --portable 启动，配置、密钥、加密人脸库、
  识别日志与桌面助手数据全部写入包内 data/ 目录；解压目录整体搬移或删除既零残留，
  不会写入宿主机的 %APPDATA% / %LOCALAPPDATA% / $XDG_CONFIG_HOME。
- 系统目录模式（system，或菜单 [2]）不传 --portable，沿用宿主机用户配置目录：
  Windows 为 %APPDATA%\vf_service，Linux 为 $XDG_CONFIG_HOME/vf_service
  （默认 ~/.config/vf_service），适合长期安装使用。
- 局域网安全模式（lan，或菜单 [3]）使用 --portable --host 0.0.0.0 启动，必须提供
  Bearer Token（--token 参数或环境变量 VF_SERVICE_HTTP_AUTH_TOKEN）；未提供 Token 时
  启动器会直接拒绝启动（fail-closed）。Token 只通过环境变量传给服务，不回显、不写日志。

四、重要分发警示（切勿违反）
----------------------------
- data/ 目录不允许外泄。
- 仅分发压缩包或清理 data/ 后的目录，切勿连同已生成的 data/ 复制给他人。
- Windows 便携模式密钥使用 DPAPI 绑定本机与当前登录用户，跨机拷入既无法解密，
  且 data/ 可能包含个人日志、加密人脸底库与助手数据，存在隐私泄漏风险。
- 重新分发前请确认包内没有 data/、storage/、模型权重以及任何 .key / .dpapi 文件。

五、模型文件
------------
本包不随包分发任何人脸模型权重文件。请按 models/README.txt 的说明，将你自行取得并
确认许可的模型放入 models/ 目录后使用。

六、健康检查与故障排查
----------------------
- health 子命令 / 菜单 [4] 探测：
    GET http://127.0.0.1:8080/api/v1/health
    GET http://127.0.0.1:8080/api/v1/acceleration
- 缺模型时健康检查可能返回 degraded，但 Web 控制台仍可正常打开。
- Linux 极简便携包暂不包含宿主 FFmpeg/GTK/Qt/GStreamer 支持，不提供本地 MP4/RTSP
  视频解码；V4L2 摄像头采集需将运行用户加入 video 组。
- 详细说明与许可信息见包内文档与仓库 CREDITS.md。
