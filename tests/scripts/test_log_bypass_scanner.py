"""生产日志旁路扫描器回归：词法边界、显式例外与全仓 0 违规。"""
from pathlib import Path
import subprocess
import sys

import pytest

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / 'scripts'))

from testing.log_bypass import is_allowed_path, scan  # noqa: E402


def reasons(source, path='src/cpp/src/Foo.cpp'):
    return [item['reason'] for item in scan(source, path)]


def test_bare_std_cerr_and_cout_are_detected():
    source = 'void f(){ std::cerr << "x"; std::cout << 1; }'
    assert sorted(reasons(source)) == ['std::cerr', 'std::cout']


def test_fprintf_stderr_detected_in_both_spellings():
    source = 'void f(){ fprintf(stderr, "x");\nstd::fprintf(stderr, "y"); }'
    assert reasons(source, 'src/service/src/Foo.cpp') == ['fprintf(stderr', 'fprintf(stderr']


def test_java_print_stack_trace_is_detected():
    source = 'class A { void f(){ try{} catch(Exception e){ e.printStackTrace(); } } }'
    assert reasons(source, 'src/java/A.java') == ['printStackTrace']


def test_comments_and_strings_are_not_false_positives():
    source = (
        '// std::cerr << 1;\n'
        '/* std::cout << 2; */\n'
        'const char* s = "std::cerr";\n'
        "char c = '\"';\n"
    )
    assert reasons(source) == []


def test_raw_string_is_not_false_positive():
    source = 'const char* s = R"tag(std::cout << 1;)tag";'
    assert reasons(source) == []


def test_java_text_block_is_not_false_positive():
    source = 'String s = """\nprintStackTrace(\n""";\n'
    assert reasons(source, 'src/java/A.java') == []


@pytest.mark.parametrize('path', [
    'src/cpp/main.cpp',
    'src/cpp/opencv_verify_cli.cpp',
    'src/cpp/cli/cmd_analyze.cpp',
    'src/cpp/tools/tool.cpp',
    'src/service/tools/win_face_eval_cli.cpp',
    'src/service/app/win_local_service_main.cpp',
    'src/cpp/src/NativeLog.cpp',
    'src/service/src/StructuredLogger.cpp',
])
def test_allowlisted_cli_and_log_sink_files_are_skipped(path):
    assert is_allowed_path(path)
    assert scan('std::cout << 1; std::cerr << 2;', path) == []


def test_marker_on_same_line_or_previous_line_allows():
    same = 'std::cerr << 1; // LOG_BYPASS_OK: reason'
    previous = '// LOG_BYPASS_OK: reason\nstd::cerr << 1;'
    blank_between = '// LOG_BYPASS_OK: reason\n\nstd::cerr << 1;'
    assert scan(same, 'src/service/src/Foo.cpp') == []
    assert scan(previous, 'src/service/src/Foo.cpp') == []
    assert scan(blank_between, 'src/service/src/Foo.cpp') == []


def test_marker_does_not_leak_to_next_unrelated_statement():
    source = '// LOG_BYPASS_OK: reason\nint x = 0;\nstd::cerr << x;'
    assert reasons(source, 'src/service/src/Foo.cpp') == ['std::cerr']


def test_repository_scan_is_clean():
    script = REPO_ROOT / 'scripts' / 'check-log-bypass.py'
    result = subprocess.run(
        [sys.executable, str(script)],
        cwd=REPO_ROOT,
        capture_output=True,
        text=True,
        encoding='utf-8',
        errors='replace',
    )
    assert result.returncode == 0, result.stdout + result.stderr
    assert 'violations=0' in result.stdout
