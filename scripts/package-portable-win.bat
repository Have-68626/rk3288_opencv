@echo off
chcp 65001 >nul
setlocal EnableExtensions

rem package-portable-win.bat -- Windows 绿色便携包一键打包入口。
rem 定位仓库根并转发 --platform windows --build 与额外参数到 scripts\package_portable.py。
rem 用法示例：
rem   scripts\package-portable-win.bat --out-dir cache\dist
rem   scripts\package-portable-win.bat --with-ncnn
rem 复用已有构建树时请直接调用：python scripts\package_portable.py --platform windows --from-build-dir <dir>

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
echo 错误：未找到可用的 python 或 py -3 命令，无法运行 package_portable.py。
exit /b 1

:RUN
%PY_CMD% "%ROOT%\scripts\package_portable.py" --platform windows --build %*
exit /b %ERRORLEVEL%
