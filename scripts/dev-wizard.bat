@echo off
chcp 65001 >nul
setlocal EnableExtensions

rem dev-wizard.bat -- 本地开发向导 Windows 快捷入口。
rem 从脚本位置定位仓库根并转发全部参数到 scripts\dev-wizard.py。
rem 用法示例：
rem   scripts\dev-wizard.bat --help
rem   scripts\dev-wizard.bat doctor --dry-run
rem   scripts\dev-wizard.bat build-ncnn --dry-run

set "SCRIPT_DIR=%~dp0"
for %%I in ("%SCRIPT_DIR%..") do set "ROOT=%%~fI"

set "PY_CMD="
where python >nul 2>nul
if errorlevel 1 goto TRY_PY
python -c "import sys" >nul 2>nul
if not errorlevel 1 set "PY_CMD=python"
if defined PY_CMD goto RUN
:TRY_PY
where py >nul 2>nul
if errorlevel 1 goto NO_PY
py -3 -c "import sys" >nul 2>nul
if not errorlevel 1 set "PY_CMD=py -3"
if defined PY_CMD goto RUN
:NO_PY
echo 错误：未找到可用的 python 或 py -3 命令，无法运行 dev-wizard.py。
exit /b 1

:RUN
%PY_CMD% "%ROOT%\scripts\dev-wizard.py" %*
exit /b %ERRORLEVEL%
