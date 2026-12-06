"""契约 6：禁止核心层（src/cpp/）反向包含服务层（vf_service/）头文件。"""
from pathlib import Path
import sys

from testing.layer_deps import SCAN_ROOT, SUFFIXES, scan_file


def main():
    root = Path(__file__).resolve().parents[1]
    files = 0
    violations = 0
    for path in sorted((root / SCAN_ROOT).rglob('*')):
        if not path.is_file() or path.suffix.lower() not in SUFFIXES:
            continue
        files += 1
        for item in scan_file(path):
            print(f"{path.relative_to(root).as_posix()}:{item['line']} {item['text']}")
            violations += 1
    print(f'LAYER_DEPS_SCAN files={files} violations={violations} scope=core_no_rk_win_include')
    return 1 if violations else 0


if __name__ == '__main__':
    sys.stdout.reconfigure(encoding='utf-8')
    sys.stderr.reconfigure(encoding='utf-8')
    raise SystemExit(main())
