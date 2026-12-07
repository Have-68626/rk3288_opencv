"""契约 6：禁止核心层（src/cpp/）反向包含服务层（vf_service/）头文件；
并拦截 M2 已退役的内部 rk* 命名（含注释）回流。
"""
from pathlib import Path
import re

SCAN_ROOT = 'src/cpp'
SUFFIXES = ('.cc', '.cpp', '.cxx', '.h', '.hpp')
INCLUDE_RE = re.compile(r'^\s*#\s*include\s*[<"]vf_service/')

# M2-3b：内部命名已全部迁至 vf_*；这些旧标识符不得在任何生产/测试源码中回流。
RETIRED_IDENTIFIERS = ('rk_core', 'rk_win', 'rklog', 'rk_accel', 'rk_facebridge', 'rk_jni')
RETIRED_RE = re.compile(r'\b(' + '|'.join(RETIRED_IDENTIFIERS) + r')\b')
RETIRED_SCAN_ROOTS = ('src', 'tests')
RETIRED_SUFFIXES = SUFFIXES + ('.java',)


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


def scan_retired_identifiers(text):
    """按整词匹配已退役内部命名（注释也计入，确保 git grep 0 命中的口径）。"""
    violations = []
    for lineno, line in enumerate(text.splitlines(), 1):
        for m in RETIRED_RE.finditer(line):
            violations.append({'line': lineno, 'name': m.group(1), 'text': line.strip()})
    return violations
