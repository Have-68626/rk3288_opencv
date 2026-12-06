"""契约 6 层依赖扫描回归：注释不误报、真实 include 必报、全仓 0 违规。"""
from pathlib import Path
import subprocess
import sys

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / 'scripts'))

from testing.layer_deps import scan_text  # noqa: E402


def test_plain_include_is_detected():
    src = '#include "vf_service/FaceDetector.h"\n#include <vf_service/LbphEmbedder.h>\n'
    assert [v['line'] for v in scan_text(src)] == [1, 2]


def test_commented_include_is_not_reported():
    src = '// #include "vf_service/FaceDetector.h"\n/* #include <vf_service/LbphEmbedder.h> */\n'
    assert scan_text(src) == []


def test_non_rk_win_include_is_not_reported():
    src = '#include "FaceDetector.h"\n#include <opencv2/core.hpp>\n'
    assert scan_text(src) == []


def test_repository_scan_is_clean():
    script = REPO_ROOT / 'scripts' / 'check-layer-deps.py'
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
