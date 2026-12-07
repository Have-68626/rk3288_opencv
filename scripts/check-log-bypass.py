#!/usr/bin/env python3
"""检查生产目录内绕过 vflog / AppLog / StructuredLogger 的裸输出调用；仅词法判据。"""
from pathlib import Path
import subprocess
import sys

from audit._common import Parser
from testing.log_bypass import scan

SCAN_ROOTS = ('src/cpp/', 'src/service/', 'src/java/')
SKIP_PREFIXES = ('src/service/third_party/',)
SUFFIXES = ('.cc', '.cpp', '.cxx', '.h', '.hpp', '.inl', '.mm', '.java')


def main():
    parser = Parser(description=__doc__)
    parser.add_argument('--changed', action='store_true')
    parser.add_argument('--base', default='HEAD')
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    if args.changed:
        commands = [
            ['git', 'diff', '--name-only', '-z', args.base, '--'],
            ['git', 'ls-files', '--others', '--exclude-standard', '-z'],
        ]
    else:
        commands = [['git', 'ls-files', '-z']]
    names = set()
    for command in commands:
        names.update(subprocess.check_output(command, cwd=root).decode('utf-8').strip('\0').split('\0'))
    violations = 0
    count = 0
    for name in sorted(names):
        rel = name.replace('\\', '/')
        if not rel.startswith(SCAN_ROOTS) or rel.startswith(SKIP_PREFIXES):
            continue
        path = root / rel
        if path.suffix.lower() not in SUFFIXES or not path.exists():
            continue
        if path.resolve() != path.absolute() or not path.is_file():
            raise ValueError('UNSAFE_SOURCE_PATH')
        count += 1
        for item in scan(path.read_text(encoding='utf-8-sig'), rel):
            print(f"{rel}:{item['line']} {item['reason']}")
            violations += 1
    print(f'LOG_BYPASS_SCAN files={count} violations={violations} '
          'scope=std_cerr+std_cout+fprintf_stderr+java_printStackTrace')
    return 1 if violations else 0


if __name__ == '__main__':
    sys.stdout.reconfigure(encoding='utf-8')
    sys.stderr.reconfigure(encoding='utf-8')
    raise SystemExit(main())
