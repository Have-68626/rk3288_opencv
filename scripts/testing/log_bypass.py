"""生产目录日志旁路词法扫描：拦截绕过 vflog / AppLog / StructuredLogger 的裸输出调用。

词法边界（如实登记）：注释与字符串/字符字面量先剔除；不展开宏、不追踪别名、不做控制流分析，
因此「通过别名函数或包装宏间接输出」不在判据内。

允许两类显式例外：
  1. 文件级 allowlist：CLI/工具入口以标准流为对外输出面，日志实现本体是汇点；
  2. 行级注释标记 LOG_BYPASS_OK（同一行或上一非空行），必须写明原因。
"""
from pathlib import Path
import re

CPP_SUFFIXES = ('.cc', '.cpp', '.cxx', '.h', '.hpp', '.inl', '.mm')
JAVA_SUFFIXES = ('.java',)

# 文件级允许：CLI/工具入口与日志实现本体（见模块 doc）。
ALLOWED_PREFIXES = (
    'src/cpp/cli/',
    'src/cpp/tools/',
    'src/service/tools/',
)
ALLOWED_FILES = {
    'src/cpp/main.cpp',
    'src/cpp/opencv_verify_cli.cpp',
    'src/service/app/win_local_service_main.cpp',
    # 日志实现本体：非 Android 宿主把日志行写到 stdout（logcat 之外唯一输出面）。
    'src/cpp/src/NativeLog.cpp',
    # 日志实现本体：stderr 是写盘失败/重开失败的尽力而为可见面。
    'src/service/src/StructuredLogger.cpp',
}

MARKER = 'LOG_BYPASS_OK'

CPP_PATTERNS = (
    ('std::cerr', re.compile(r'\bstd::cerr\b')),
    ('std::cout', re.compile(r'\bstd::cout\b')),
    ('fprintf(stderr', re.compile(r'\b(?:std::)?fprintf\s*\(\s*stderr\b')),
)
JAVA_PATTERNS = (
    ('printStackTrace', re.compile(r'\.\s*printStackTrace\s*\(')),
)


def normalize_rel(path):
    return str(path).replace('\\', '/').lstrip('./')


def is_allowed_path(path):
    rel = normalize_rel(path)
    if rel in ALLOWED_FILES:
        return True
    return any(rel.startswith(prefix) for prefix in ALLOWED_PREFIXES)


def _blank(out, start, end):
    for k in range(start, end):
        if out[k] != '\n':
            out[k] = ' '


def strip_cpp_comments_and_strings(text):
    """把 C++ 注释与字符串/字符字面量替换为空格，保留换行以维持行号。"""
    out = list(text)
    i = 0
    n = len(text)
    while i < n:
        c = text[i]
        if c == '/' and i + 1 < n:
            if text[i + 1] == '/':
                j = text.find('\n', i + 2)
                j = n if j < 0 else j
                _blank(out, i, j)
                i = j
                continue
            if text[i + 1] == '*':
                j = text.find('*/', i + 2)
                j = n if j < 0 else j + 2
                _blank(out, i, j)
                i = j
                continue
        # 原始字符串 R"tag(...)tag"：前缀必须不是标识符的一部分，避免把 BAR" 误判为原始串。
        if (
            c == 'R'
            and i + 1 < n
            and text[i + 1] == '"'
            and (i == 0 or not (text[i - 1].isalnum() or text[i - 1] == '_'))
        ):
            paren = text.find('(', i + 2)
            if paren >= 0 and paren - (i + 2) <= 16:
                delim = text[i + 2:paren]
                term = ')' + delim + '"'
                j = text.find(term, paren + 1)
                j = n if j < 0 else j + len(term)
                _blank(out, i, j)
                i = j
                continue
        if c in ('"', "'"):
            quote = c
            j = i + 1
            while j < n:
                if text[j] == '\\':
                    j += 2
                    continue
                if text[j] == quote:
                    j += 1
                    break
                j += 1
            _blank(out, i, min(j, n))
            i = j
            continue
        i += 1
    return ''.join(out)


def strip_java_comments_and_strings(text):
    """把 Java 注释与字符串/字符/文本块替换为空格，保留换行以维持行号。"""
    out = list(text)
    i = 0
    n = len(text)
    while i < n:
        c = text[i]
        if c == '/' and i + 1 < n:
            if text[i + 1] == '/':
                j = text.find('\n', i + 2)
                j = n if j < 0 else j
                _blank(out, i, j)
                i = j
                continue
            if text[i + 1] == '*':
                j = text.find('*/', i + 2)
                j = n if j < 0 else j + 2
                _blank(out, i, j)
                i = j
                continue
        if c == '"' and text.startswith('"""', i):
            j = text.find('"""', i + 3)
            j = n if j < 0 else j + 3
            _blank(out, i, j)
            i = j
            continue
        if c in ('"', "'"):
            quote = c
            j = i + 1
            while j < n:
                if text[j] == '\\':
                    j += 2
                    continue
                if text[j] == quote:
                    j += 1
                    break
                j += 1
            _blank(out, i, min(j, n))
            i = j
            continue
        i += 1
    return ''.join(out)


def _has_marker(lines, lineno):
    """标记可写在同一行或上一非空行（均为原始文本，注释尚未剔除）。"""
    idx = lineno - 1
    if 0 <= idx < len(lines) and MARKER in lines[idx]:
        return True
    j = idx - 1
    while j >= 0 and not lines[j].strip():
        j -= 1
    return j >= 0 and MARKER in lines[j]


def scan(text, path=''):
    rel = normalize_rel(path)
    if rel and is_allowed_path(rel):
        return []
    suffix = Path(rel).suffix.lower()
    if suffix in JAVA_SUFFIXES:
        stripped = strip_java_comments_and_strings(text)
        patterns = JAVA_PATTERNS
    elif suffix in CPP_SUFFIXES:
        stripped = strip_cpp_comments_and_strings(text)
        patterns = CPP_PATTERNS
    else:
        return []
    original = text.splitlines()
    violations = []
    for lineno, line in enumerate(stripped.splitlines(), 1):
        for reason, regex in patterns:
            if regex.search(line) and not _has_marker(original, lineno):
                violations.append({
                    'line': lineno,
                    'reason': reason,
                    'text': original[lineno - 1].strip()[:200] if lineno <= len(original) else '',
                })
    return violations
