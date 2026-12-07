"""契约 6：禁止核心层（src/cpp/）反向包含服务层（vf_service/）头文件；
并拦截 M2 已退役的内部 rk* 命名回流。
"""
from pathlib import Path
import sys

from testing.layer_deps import (
    RETIRED_SCAN_ROOTS,
    RETIRED_SUFFIXES,
    SCAN_ROOT,
    SUFFIXES,
    scan_file,
    scan_retired_identifiers,
)

RETIRED_NAMES = "rk_core,rk_win,rklog,rk_accel,rk_facebridge,rk_jni"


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

    retired_files = 0
    retired = 0
    for scan_root in RETIRED_SCAN_ROOTS:
        for path in sorted((root / scan_root).rglob('*')):
            if not path.is_file() or path.suffix.lower() not in RETIRED_SUFFIXES:
                continue
            retired_files += 1
            try:
                text = path.read_text(encoding='utf-8-sig')
            except (OSError, UnicodeDecodeError):
                continue
            for item in scan_retired_identifiers(text):
                print(f"{path.relative_to(root).as_posix()}:{item['line']} "
                      f"retired identifier '{item['name']}'")
                retired += 1
    print(f'RETIRED_NAMES_SCAN files={retired_files} violations={retired} '
          f'identifiers={RETIRED_NAMES}')
    return 1 if (violations or retired) else 0


if __name__ == '__main__':
    sys.stdout.reconfigure(encoding='utf-8')
    sys.stderr.reconfigure(encoding='utf-8')
    raise SystemExit(main())
