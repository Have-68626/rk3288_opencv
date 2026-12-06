"""契约 6：禁止核心层（src/cpp/）反向包含服务层（vf_service/）头文件。"""
from pathlib import Path
import re

SCAN_ROOT = 'src/cpp'
SUFFIXES = ('.cc', '.cpp', '.cxx', '.h', '.hpp')
INCLUDE_RE = re.compile(r'^\s*#\s*include\s*[<"]vf_service/')


def strip_comments(text):
    """把 /* ... */ 与 // 行注释替换为空格，保留换行以维持行号。"""
    out = list(text)
    i = 0
    n = len(text)
    while i < n:
        if text.startswith('/*', i):
            j = text.find('*/', i + 2)
            j = n if j < 0 else j + 2
            for k in range(i, j):
                if out[k] != '\n':
                    out[k] = ' '
            i = j
            continue
        if text.startswith('//', i):
            j = text.find('\n', i + 2)
            j = n if j < 0 else j
            for k in range(i, j):
                if out[k] != '\n':
                    out[k] = ' '
            i = j
            continue
        i += 1
    return ''.join(out)


def scan_text(text):
    violations = []
    for lineno, line in enumerate(strip_comments(text).splitlines(), 1):
        if INCLUDE_RE.match(line):
            violations.append({'line': lineno, 'text': line.strip()})
    return violations


def scan_file(path):
    return scan_text(Path(path).read_text(encoding='utf-8-sig'))
