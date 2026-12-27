@echo off
chcp 65001 >nul
setlocal EnableExtensions

rem vf-launcher.bat -- Windows green portable bundle single entry launcher.
rem Calls vf_service_guard.exe in the same directory and forwards --portable / --data-dir.
rem Portable mode keeps all state inside the bundle data directory and never writes host profile dirs.

set "SCRIPT_DIR=%~dp0"
set "GUARD=%SCRIPT_DIR%vf_service_guard.exe"
set "DATA_DIR=%SCRIPT_DIR%data"
set "DEFAULT_PORT=8080"
set "CLI_TOKEN="
set "TOKEN_ARG_INVALID="
set "EXTRA="

if "%~1"=="" goto MENU

set "SUBCMD=%~1"
shift

:COLLECT_ARGS
if "%~1"=="" goto DISPATCH
set "ARG_ONE=%~1"
if /I "%ARG_ONE%"=="--token" goto COLLECT_TOKEN
if /I "%ARG_ONE:~0,8%"=="--token=" goto COLLECT_TOKEN_EQ
set "EXTRA=%EXTRA% %1"
shift
goto COLLECT_ARGS

:COLLECT_TOKEN
if "%~2"=="" goto TOKEN_NO_VALUE
set "CLI_TOKEN=%~2"
shift
shift
goto COLLECT_ARGS

:COLLECT_TOKEN_EQ
set "CLI_TOKEN=%ARG_ONE:~8%"
if not defined CLI_TOKEN goto TOKEN_NO_VALUE
shift
goto COLLECT_ARGS

:TOKEN_NO_VALUE
set "TOKEN_ARG_INVALID=1"
set "CLI_TOKEN="
shift
goto COLLECT_ARGS

:DISPATCH
if /I "%SUBCMD%"=="portable" goto CMD_PORTABLE
if /I "%SUBCMD%"=="system" goto CMD_SYSTEM
if /I "%SUBCMD%"=="lan" goto CMD_LAN
if /I "%SUBCMD%"=="health" goto CMD_HEALTH
if /I "%SUBCMD%"=="open" goto CMD_OPEN
if /I "%SUBCMD%"=="web" goto CMD_OPEN
if /I "%SUBCMD%"=="toolbox" goto CMD_TOOLBOX
if /I "%SUBCMD%"=="tools" goto CMD_TOOLBOX
if /I "%SUBCMD%"=="menu" goto MENU
if /I "%SUBCMD%"=="help" goto USAGE
if /I "%SUBCMD%"=="--help" goto USAGE
if /I "%SUBCMD%"=="-h" goto USAGE
echo 错误：未知子命令。请运行 vf-launcher.bat help 查看用法。
goto USAGE_FAIL

:USAGE
echo 用法: vf-launcher.bat [子命令] [参数...]
echo   portable [额外服务参数...]   便携模式启动，数据写入包内 data\
echo   system   [额外服务参数...]   系统目录模式启动，使用宿主机用户配置目录
echo   lan --token 值 [额外服务参数...]
echo                               局域网安全模式：--portable --host 0.0.0.0
echo                               缺少 --token 且未设置 VF_SERVICE_HTTP_AUTH_TOKEN 时拒绝启动
echo   health   [port]            探测 /api/v1/health 与 /api/v1/acceleration
echo   open     [port]            打开 Web 控制台
echo   toolbox                    桌面助手运维工具箱
exit /b 0

:USAGE_FAIL
echo 用法: vf-launcher.bat [子命令] [参数...]
exit /b 2

:REQUIRE_GUARD
if exist "%GUARD%" exit /b 0
echo 错误：未找到同目录的 vf_service_guard.exe，请确认已完整解压便携包。
exit /b 1

:SET_PORT_TOKENS
set "PORT_T1=%~1"
set "PORT_T2=%~2"
set "PORT_T3=%~3"
exit /b 0

:IS_VALID_PORT
set "PORT_CHECK=%~1"
if not defined PORT_CHECK exit /b 1
for /f "delims=0123456789" %%x in ("%PORT_CHECK%") do exit /b 1
set "PORT_NUM="
for /f "tokens=* delims=0" %%z in ("%PORT_CHECK%") do set "PORT_NUM=%%z"
if not defined PORT_NUM exit /b 1
if not "%PORT_NUM:~5%"=="" exit /b 1
if %PORT_NUM% LSS 1 exit /b 1
if %PORT_NUM% GTR 65535 exit /b 1
exit /b 0

:RESOLVE_PORT
set "PORT_VALUE="
set "PORT_T1="
set "PORT_T2="
set "PORT_T3="
if defined EXTRA for /f "tokens=1,2,3 delims= " %%a in ("%EXTRA%") do call :SET_PORT_TOKENS "%%a" "%%b" "%%c"
if not defined PORT_T1 goto RESOLVE_PORT_DEFAULT
if defined PORT_T3 goto RESOLVE_PORT_BAD
if /I "%PORT_T1%"=="--port" goto RESOLVE_PORT_FLAG
if defined PORT_T2 goto RESOLVE_PORT_BAD
set "PORT_CANDIDATE=%PORT_T1%"
if /I "%PORT_CANDIDATE:~0,7%"=="--port=" set "PORT_CANDIDATE=%PORT_CANDIDATE:~7%"
goto RESOLVE_PORT_VALIDATE

:RESOLVE_PORT_FLAG
if not defined PORT_T2 goto RESOLVE_PORT_BAD
set "PORT_CANDIDATE=%PORT_T2%"
goto RESOLVE_PORT_VALIDATE

:RESOLVE_PORT_VALIDATE
call :IS_VALID_PORT "%PORT_CANDIDATE%"
if errorlevel 1 goto RESOLVE_PORT_BAD
set "PORT_VALUE=%PORT_NUM%"
exit /b 0

:RESOLVE_PORT_DEFAULT
set "PORT_VALUE=%DEFAULT_PORT%"
exit /b 0

:RESOLVE_PORT_BAD
echo 错误：无效的端口参数，端口必须是 1-65535 的整数。
exit /b 2

:FIND_PORT_IN_EXTRA
set "HINT_PORT=%DEFAULT_PORT%"
if not defined EXTRA exit /b 0
call :SCAN_PORT_TOKENS %EXTRA%
exit /b 0

:SCAN_PORT_TOKENS
if "%~1"=="" exit /b 0
set "SCAN_ARG=%~1"
if /I "%SCAN_ARG%"=="--port" goto SCAN_PORT_NEXT_VALUE
if /I "%SCAN_ARG:~0,7%"=="--port=" goto SCAN_PORT_EQ
shift
goto SCAN_PORT_TOKENS

:SCAN_PORT_NEXT_VALUE
set "SCAN_CANDIDATE=%~2"
call :IS_VALID_PORT "%SCAN_CANDIDATE%"
if not errorlevel 1 set "HINT_PORT=%PORT_NUM%"
shift
shift
goto SCAN_PORT_TOKENS

:SCAN_PORT_EQ
set "SCAN_CANDIDATE=%SCAN_ARG:~7%"
call :IS_VALID_PORT "%SCAN_CANDIDATE%"
if not errorlevel 1 set "HINT_PORT=%PORT_NUM%"
shift
goto SCAN_PORT_TOKENS

:CMD_PORTABLE
call :REQUIRE_GUARD
if errorlevel 1 exit /b 1
"%GUARD%" --portable --data-dir "%DATA_DIR%" -- --portable %EXTRA%
exit /b %ERRORLEVEL%

:CMD_SYSTEM
call :REQUIRE_GUARD
if errorlevel 1 exit /b 1
set "VF_SERVICE_DATA_DIR="
"%GUARD%" -- %EXTRA%
exit /b %ERRORLEVEL%

:CMD_LAN
if defined TOKEN_ARG_INVALID goto LAN_TOKEN_ARG_INVALID
set "TOKEN=%CLI_TOKEN%"
if defined TOKEN goto LAN_TOKEN_OK
if defined VF_SERVICE_HTTP_AUTH_TOKEN set "TOKEN=%VF_SERVICE_HTTP_AUTH_TOKEN%"
:LAN_TOKEN_OK
if not defined TOKEN goto LAN_MISSING_TOKEN
call :REQUIRE_GUARD
if errorlevel 1 exit /b 1
set "VF_SERVICE_HTTP_AUTH_TOKEN=%TOKEN%"
call :FIND_PORT_IN_EXTRA
echo 局域网安全模式：监听 0.0.0.0，实际端口 %HINT_PORT%（默认 8080）；Token 仅通过环境变量传递，不回显也不写入日志。
echo 局域网接入提示：请在桌面助手中配置本机局域网 IP 与同一 Bearer Token 后再连接。
"%GUARD%" --portable --data-dir "%DATA_DIR%" -- --portable --host 0.0.0.0 %EXTRA%
exit /b %ERRORLEVEL%

:LAN_MISSING_TOKEN
echo 错误：局域网安全模式必须提供 Bearer Token，请使用 --token 参数或设置环境变量 VF_SERVICE_HTTP_AUTH_TOKEN，已拒绝启动。
exit /b 2

:LAN_TOKEN_ARG_INVALID
echo 错误：--token 缺少 Bearer Token 参数值，已拒绝启动。
exit /b 2

:CMD_HEALTH
call :RESOLVE_PORT
if errorlevel 1 exit /b 2
where curl >nul 2>nul
if errorlevel 1 goto HEALTH_NO_CURL
echo 正在探测 http://127.0.0.1:%PORT_VALUE%/api/v1/health
curl -fsS --max-time 3 "http://127.0.0.1:%PORT_VALUE%/api/v1/health"
if errorlevel 1 goto HEALTH_FAIL
echo.
echo 正在探测 http://127.0.0.1:%PORT_VALUE%/api/v1/acceleration
curl -fsS --max-time 3 "http://127.0.0.1:%PORT_VALUE%/api/v1/acceleration"
if errorlevel 1 goto HEALTH_FAIL
echo.
echo 健康检查通过。
exit /b 0

:HEALTH_NO_CURL
echo 错误：未找到 curl，无法探测健康检查端点，请确认系统已提供 curl。
exit /b 1

:HEALTH_FAIL
echo 健康检查失败：无法访问本地服务端口 %PORT_VALUE%。
exit /b 1

:CMD_OPEN
call :RESOLVE_PORT
if errorlevel 1 exit /b 2
start "" "http://127.0.0.1:%PORT_VALUE%/"
echo 已打开 Web 控制台：http://127.0.0.1:%PORT_VALUE%/
exit /b 0

:CMD_TOOLBOX
set "PY_CMD="
where python >nul 2>nul
if not errorlevel 1 set "PY_CMD=python"
if defined PY_CMD goto TOOLBOX_INIT
where py >nul 2>nul
if not errorlevel 1 set "PY_CMD=py -3"
if not defined PY_CMD goto TOOLBOX_NO_PYTHON
:TOOLBOX_INIT
set "TOOLS_DIR=%SCRIPT_DIR%tools"
set "PAIR_PY=%TOOLS_DIR%\assistant_pair_nodes.py"
set "ADBOPS_PY=%TOOLS_DIR%\assistant_adb_ops.py"

:TOOLBOX_LOOP
cls >nul 2>nul
echo.
echo ===== 桌面助手运维工具箱 =====
echo   [1] 生成三节点 PSK 配对包
echo   [2] ADB :5555 前置检查
echo   [3] 开通 Device Owner
echo   [4] 紧急 ADB 逃生解锁
echo   [5] 导入节点配置
echo   [0] 返回主菜单
echo.
set "TOOL_CHOICE="
set /p "TOOL_CHOICE=请选择: "
if "%TOOL_CHOICE%"=="0" exit /b 0
if "%TOOL_CHOICE%"=="1" goto TOOL_PAIR
if "%TOOL_CHOICE%"=="2" goto TOOL_VERIFY
if "%TOOL_CHOICE%"=="3" goto TOOL_PROVISION
if "%TOOL_CHOICE%"=="4" goto TOOL_EMERGENCY
if "%TOOL_CHOICE%"=="5" goto TOOL_IMPORT
echo 无效选项，请重新输入。
goto TOOLBOX_PAUSE

:TOOL_PAIR
if not exist "%PAIR_PY%" goto TOOL_MISSING_PAIR
set "OUT_DIR="
set /p "OUT_DIR=配对包输出目录，直接回车使用 %DATA_DIR%\assistant\pairing: "
if not defined OUT_DIR set "OUT_DIR=%DATA_DIR%\assistant\pairing"
if not exist "%OUT_DIR%" mkdir "%OUT_DIR%"
%PY_CMD% "%PAIR_PY%" --out-dir "%OUT_DIR%"
goto TOOLBOX_PAUSE

:TOOL_VERIFY
if not exist "%ADBOPS_PY%" goto TOOL_MISSING_ADBOPS
call :PROMPT_SERIAL
if not defined SERIAL goto TOOLBOX_PAUSE
%PY_CMD% "%ADBOPS_PY%" verify --serial "%SERIAL%"
goto TOOLBOX_PAUSE

:TOOL_PROVISION
if not exist "%ADBOPS_PY%" goto TOOL_MISSING_ADBOPS
call :PROMPT_SERIAL
if not defined SERIAL goto TOOLBOX_PAUSE
%PY_CMD% "%ADBOPS_PY%" provision --serial "%SERIAL%"
goto TOOLBOX_PAUSE

:TOOL_EMERGENCY
if not exist "%ADBOPS_PY%" goto TOOL_MISSING_ADBOPS
call :PROMPT_SERIAL
if not defined SERIAL goto TOOLBOX_PAUSE
%PY_CMD% "%ADBOPS_PY%" emergency-unlock --serial "%SERIAL%"
goto TOOLBOX_PAUSE

:TOOL_IMPORT
if not exist "%ADBOPS_PY%" goto TOOL_MISSING_ADBOPS
call :PROMPT_SERIAL
if not defined SERIAL goto TOOLBOX_PAUSE
set "IMPORT_CFG="
set /p "IMPORT_CFG=请输入本地 node_import.json 路径: "
if not defined IMPORT_CFG goto TOOL_NEED_CONFIG
%PY_CMD% "%ADBOPS_PY%" import-node-config --serial "%SERIAL%" --config "%IMPORT_CFG%"
goto TOOLBOX_PAUSE

:TOOL_NEED_CONFIG
echo 错误：配置文件路径不能为空。
goto TOOLBOX_PAUSE

:PROMPT_SERIAL
set "SERIAL="
set /p "SERIAL=请输入 ADB 设备序列号，例如 192.168.5.2:5555: "
if not defined SERIAL echo 错误：设备序列号不能为空。
exit /b 0

:TOOL_MISSING_PAIR
echo 错误：未找到 %PAIR_PY%，请确认包内 tools\ 目录完整。
goto TOOLBOX_PAUSE

:TOOL_MISSING_ADBOPS
echo 错误：未找到 %ADBOPS_PY%，请确认包内 tools\ 目录完整。
goto TOOLBOX_PAUSE

:TOOLBOX_NO_PYTHON
echo 错误：未找到 python 或 py 命令，无法运行桌面助手运维工具箱。
exit /b 1

:TOOLBOX_PAUSE
echo.
pause
goto TOOLBOX_LOOP

:MENU
cls >nul 2>nul
echo.
echo ==================================================
echo   视觉识别本地服务 便携包启动器（Windows）
echo ==================================================
echo   [1] 便携模式启动（默认推荐，自动打开浏览器）
echo   [2] 系统目录模式启动
echo   [3] 局域网安全模式启动（配合桌面助手）
echo   [4] 服务健康检查
echo   [5] 打开 Web 控制台
echo   [6] 桌面助手运维工具箱
echo   [0] 退出
echo.
set "CHOICE="
set /p "CHOICE=请输入选项编号: "
if "%CHOICE%"=="0" goto MENU_EXIT
if "%CHOICE%"=="1" goto MENU_1
if "%CHOICE%"=="2" goto MENU_2
if "%CHOICE%"=="3" goto MENU_3
if "%CHOICE%"=="4" goto MENU_4
if "%CHOICE%"=="5" goto MENU_5
if "%CHOICE%"=="6" goto MENU_6
echo 无效选项，请重新输入。
goto MENU_PAUSE

:MENU_EXIT
exit /b 0

:MENU_1
call :REQUIRE_GUARD
if errorlevel 1 goto MENU_PAUSE
echo 正在以便携模式启动服务...
start "vf_service_guard" /min "%GUARD%" --portable --data-dir "%DATA_DIR%" -- --portable
call :WAIT_HEALTH "%DEFAULT_PORT%"
if errorlevel 1 goto MENU_1_TIMEOUT
start "" "http://127.0.0.1:%DEFAULT_PORT%/"
echo 已打开 Web 控制台：http://127.0.0.1:%DEFAULT_PORT%/
goto MENU_PAUSE

:MENU_1_TIMEOUT
echo 警告：服务未在预期时间内就绪，请稍后手动打开 http://127.0.0.1:%DEFAULT_PORT%/
goto MENU_PAUSE

:MENU_2
call :REQUIRE_GUARD
if errorlevel 1 goto MENU_PAUSE
echo 正在以系统目录模式启动服务...
set "VF_SERVICE_DATA_DIR="
"%GUARD%" -- %EXTRA%
goto MENU_PAUSE

:MENU_3
setlocal
set "TOKEN="
set /p "TOKEN=请输入 Bearer Token（输入内容会显示在屏幕），直接回车自动生成 32 字符随机 Token: "
if defined TOKEN goto MENU_3_GO
for /f "usebackq delims=" %%i in (`powershell -NoProfile -Command "[guid]::NewGuid().ToString('N')" 2^>nul`) do set "TOKEN=%%i"
if defined TOKEN echo 已生成随机 32 字符 Token，仅通过环境变量传递给服务，不回显也不写日志。
:MENU_3_GO
if not defined TOKEN goto LAN_MISSING_TOKEN
set "CLI_TOKEN=%TOKEN%"
call :CMD_LAN
endlocal
goto MENU_PAUSE

:MENU_4
call :CMD_HEALTH
goto MENU_PAUSE

:MENU_5
call :CMD_OPEN
goto MENU_PAUSE

:MENU_6
call :CMD_TOOLBOX
goto MENU_PAUSE

:MENU_PAUSE
echo.
pause
goto MENU

:WAIT_HEALTH
set "WAIT_PORT=%~1"
if not defined WAIT_PORT set "WAIT_PORT=%DEFAULT_PORT%"
set "WAIT_COUNT=0"
:WAIT_HEALTH_LOOP
curl -fsS --max-time 1 "http://127.0.0.1:%WAIT_PORT%/api/v1/health" >nul 2>nul
if not errorlevel 1 exit /b 0
set /a WAIT_COUNT+=1
if %WAIT_COUNT% GEQ 20 exit /b 1
ping -n 2 127.0.0.1 >nul
goto WAIT_HEALTH_LOOP
