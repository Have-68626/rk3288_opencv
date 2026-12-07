"""契约 6 层依赖扫描回归：注释不误报、真实 include 必报、全仓 0 违规。"""
from pathlib import Path
import subprocess
import sys

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / 'scripts'))

from testing.layer_deps import scan_retired_identifiers, scan_text  # noqa: E402


def test_plain_include_is_detected():
    src = '#include "vf_service/FaceDetector.h"\n#include <vf_service/LbphEmbedder.h>\n'
    assert [v['line'] for v in scan_text(src)] == [1, 2]


def test_commented_include_is_not_reported():
    src = '// #include "vf_service/FaceDetector.h"\n/* #include <vf_service/LbphEmbedder.h> */\n'
    assert scan_text(src) == []


def test_non_rk_win_include_is_not_reported():
    src = '#include "FaceDetector.h"\n#include <opencv2/core.hpp>\n'
    assert scan_text(src) == []


def test_retired_alias_declaration_is_detected():
    # 夹具运行时拼装旧名，避免仓库级 `git grep` 命中测试文件本身。
    src = 'namespace ' + 'rk_' + 'core = vf_core;\n'
    assert [v['name'] for v in scan_retired_identifiers(src)] == ['rk_' + 'core']


def test_retired_qualified_uses_are_detected():
    src = ('void f() { ' + 'rk_' + 'win::net::close(fd); ' + 'rk' + 'log::logInfo(); '
           + 'rk_' + 'accel::x(); }\n')
    names = [v['name'] for v in scan_retired_identifiers(src)]
    assert names == ['rk_' + 'win', 'rk' + 'log', 'rk_' + 'accel']


def test_retired_comment_mention_is_detected():
    # 口径与 Produces 的 git grep 一致：注释里的旧名也必须清零。
    src = '// ' + 'rk_' + 'jni 兼容桥\n'
    assert scan_retired_identifiers(src)[0]['name'] == 'rk_' + 'jni'


def test_word_boundaries_and_external_names_are_allowed():
    src = 'rk_win32 rk_coreish my_rklog rk_wcfr rk_facebridge2\n'
    assert scan_retired_identifiers(src) == []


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
