#!/usr/bin/env bash
# dev-wizard.sh -- 本地开发向导 Linux/WSL 快捷入口。
# 从脚本位置定位仓库根并转发全部参数到 scripts/dev-wizard.py。
# 用法示例：
#   bash scripts/dev-wizard.sh --help
#   bash scripts/dev-wizard.sh doctor --dry-run
#   bash scripts/dev-wizard.sh build-ncnn --dry-run
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

if command -v python3 >/dev/null 2>&1 && python3 -c "import sys" >/dev/null 2>&1; then
  PY="python3"
elif command -v python >/dev/null 2>&1 && python -c "import sys" >/dev/null 2>&1; then
  PY="python"
else
  printf '错误：未找到 python3 或 python，无法运行 dev-wizard.py。\n' >&2
  exit 1
fi

exec "$PY" "$ROOT/scripts/dev-wizard.py" "$@"
