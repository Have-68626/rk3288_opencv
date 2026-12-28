#!/usr/bin/env bash
# package-portable-linux.sh -- Linux 绿色便携包一键打包入口。
# 定位仓库根并转发 --platform linux --build 与全部参数到 scripts/package_portable.py。
# 复用已有构建树时请直接调用：
#   python3 scripts/package_portable.py --platform linux --from-build-dir cache/builds/linux-gcc13
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

if command -v python3 >/dev/null 2>&1 && python3 -c "import sys" >/dev/null 2>&1; then
  PY="python3"
elif command -v python >/dev/null 2>&1; then
  PY="python"
else
  printf '错误：未找到 python3 或 python，无法运行 package_portable.py。\n' >&2
  exit 1
fi

exec "$PY" "$ROOT/scripts/package_portable.py" --platform linux --build "$@"
