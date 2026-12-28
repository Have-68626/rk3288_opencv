"""P3-3: dev-wizard environment doctor, ncnn build guidance, model import and optional tools regression.

All tests are deterministic: no real network, no real compile, no real FFmpegKit process,
no dependency on or modification of repository model binaries.
"""

import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import re
import shutil
import socket
import struct
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest import mock
import urllib.request
import zipfile

ROOT = Path(__file__).resolve().parents[2]
SCRIPTS = ROOT / "scripts"
DEV_WIZARD_PY = SCRIPTS / "dev-wizard.py"
DEV_WIZARD_BAT = SCRIPTS / "dev-wizard.bat"
DEV_WIZARD_SH = SCRIPTS / "dev-wizard.sh"
VERIFY_PY = SCRIPTS / "verify_face_models.py"

if str(SCRIPTS) not in sys.path:
    sys.path.insert(0, str(SCRIPTS))


def _decode_utf8(raw, label):
    try:
        return raw.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise AssertionError(f"{label} is not valid UTF-8: {exc}") from exc


def _find_git_bash():
    if os.name != "nt":
        return shutil.which("bash")
    candidates = []
    git = shutil.which("git")
    if git:
        git_path = Path(git)
        candidates.extend([
            git_path.parent / "bash.exe",
            git_path.parent.parent / "bin/bash.exe",
            git_path.parent.parent / "usr/bin/bash.exe",
            git_path.parent.parent.parent / "bin/bash.exe",
            git_path.parent.parent.parent / "usr/bin/bash.exe",
        ])
    which_bash = shutil.which("bash")
    if which_bash:
        candidates.append(Path(which_bash))
    return next((str(path) for path in candidates if path.is_file()), None)


def _forbidden_input():
    raise AssertionError("interactive input must not be requested in this scenario")


def _eof_input():
    raise EOFError


def _ar_member(name, payload):
    padded = payload if len(payload) % 2 == 0 else payload + b"\n"
    header = (
        f"{name:<16}{0:<12}{0:<6}{0:<6}{'644':<8}{len(payload):<10}`\n"
    ).encode("ascii")
    assert len(header) == 60
    return header + padded


def _coff_object_with_drectve(directive):
    drectve = directive.encode("ascii") if isinstance(directive, str) else directive
    coff_header = struct.pack("<HHIIIHH", 0x8664, 1, 0, 0, 0, 0, 0)
    section_header = (
        b".drectve".ljust(8, b"\0")
        + struct.pack("<IIIIIIHHI", len(drectve), 0, len(drectve), 60, 0, 0, 0, 0, 0x00100C00)
    )
    return coff_header + section_header + drectve


def _coff_archive(directive):
    return b"!<arch>\n" + _ar_member("ncnn.o/", _coff_object_with_drectve(directive))


class _FakeRunner:
    """Deterministic command runner: keyed by executable stem, records every call."""

    def __init__(self, responses=None, default=(127, "", "not found")):
        self.responses = responses or {}
        self.default = default
        self.calls = []

    def __call__(self, cmd, cwd=None, env=None, timeout=30):
        self.calls.append(list(cmd))
        key = Path(cmd[0]).name.lower()
        if key.endswith(".exe"):
            key = key[:-4]
        response = self.responses.get(key)
        if response is None:
            return self.default
        if callable(response):
            return response(list(cmd))
        return response


class _ForbiddenRunner:
    def __init__(self):
        self.calls = []

    def __call__(self, cmd, cwd=None, env=None, timeout=30):
        self.calls.append(list(cmd))
        raise AssertionError(f"runner must not be called: {cmd!r}")


class DevWizardTests(unittest.TestCase):
    def setUp(self):
        if not DEV_WIZARD_PY.is_file():
            self.fail("scripts/dev-wizard.py is missing")
        spec = importlib.util.spec_from_file_location("dev_wizard_under_test", str(DEV_WIZARD_PY))
        self.assertIsNotNone(spec)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        self.wiz = module
        self._tmp = tempfile.TemporaryDirectory(prefix="vf_dev_wizard_test_")
        self.addCleanup(self._tmp.cleanup)
        self.tmp_path = Path(self._tmp.name)

    # ── helpers ──────────────────────────────────────────────────────

    def _load_real_verify_module(self, repo_root=None):
        self.assertTrue(VERIFY_PY.is_file(), "scripts/verify_face_models.py is missing")
        spec = importlib.util.spec_from_file_location(
            "dev_wizard_verify_fixture",
            str(VERIFY_PY),
        )
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        if repo_root is not None:
            module.REPO = Path(repo_root)
        return module

    @staticmethod
    def _manifest_payload(profile, pins):
        return {
            "schemaVersion": 1,
            "profileId": profile,
            "detector": {
                "param": {"path": "scrfd.param", "sha256": pins.get("detector.param", "")},
                "bin": {"path": "scrfd.bin", "sha256": pins.get("detector.bin", "")},
            },
            "embedder": {
                "param": {"path": "arcface.param", "sha256": pins.get("embedder.param", "")},
                "bin": {"path": "arcface.bin", "sha256": pins.get("embedder.bin", "")},
            },
        }

    def _write_model_profile_files(self, root, profile_files):
        """Write model files under root/models and matching manifest pins.

        profile_files: {profile: {manifest_pin_key: path_under_models}}
        """
        models = root / "models"
        for profile, mapping in profile_files.items():
            pins = {}
            for pin_key, rel in mapping.items():
                path = models / rel
                path.parent.mkdir(parents=True, exist_ok=True)
                data = (f"{profile}:{pin_key}:{rel}").encode("utf-8")
                path.write_bytes(data)
                pins[pin_key] = hashlib.sha256(data).hexdigest()
            manifest_dir = models / "android" / profile
            manifest_dir.mkdir(parents=True, exist_ok=True)
            (manifest_dir / "manifest.json").write_text(
                json.dumps(self._manifest_payload(profile, pins), ensure_ascii=False, indent=2),
                encoding="utf-8",
            )

    def _make_ready_doctor_fixture(self):
        root = self.tmp_path / "ready_root"
        root.mkdir()
        opencv = self.tmp_path / "opencv-4.10.0"
        opencv.mkdir()
        contrib = self.tmp_path / "opencv_contrib-4.10.0"
        contrib.mkdir()
        vs_dir = self.tmp_path / "vs2022"
        vs_dir.mkdir()
        vcvars = vs_dir / "VC" / "Auxiliary" / "Build"
        vcvars.mkdir(parents=True)
        (vcvars / "vcvars64.bat").write_text("@echo off\r\n", encoding="utf-8")
        ncnn = self.tmp_path / "ncnn"
        (ncnn / "lib" / "cmake" / "ncnn").mkdir(parents=True)
        (ncnn / "lib" / "cmake" / "ncnn" / "ncnnConfig.cmake").write_text("# ncnn\n", encoding="utf-8")
        (ncnn / "lib" / "ncnn.lib").write_bytes(_coff_archive("/DEFAULTLIB:LIBCMT"))
        sdk = self.tmp_path / "android-sdk"
        (sdk / "platforms" / "android-34").mkdir(parents=True)
        ndk = self.tmp_path / "android-ndk"
        (ndk / "build" / "cmake").mkdir(parents=True)
        (ndk / "build" / "cmake" / "android.toolchain.cmake").write_text("# toolchain\n", encoding="utf-8")
        (ndk / "source.properties").write_text("Pkg.Revision=27.0.12077973\n", encoding="utf-8")
        (root / "app" / "libs").mkdir(parents=True)
        (root / "app" / "libs" / "ffmpeg-kit.aar").write_bytes(b"aar-bytes")
        wrapper = root / "gradle" / "wrapper"
        wrapper.mkdir(parents=True)
        (wrapper / "gradle-wrapper.properties").write_text(
            "distributionBase=GRADLE_USER_HOME\n"
            "distributionUrl=https\\://services.gradle.org/distributions/gradle-9.0-bin.zip\n",
            encoding="utf-8",
        )
        (root / "gradlew").write_text("#!/bin/sh\n", encoding="utf-8")
        (root / "gradlew.bat").write_text("@echo off\r\n", encoding="utf-8")
        self._write_model_profile_files(
            root,
            {
                "rk3288_light": {
                    "detector.param": "scrfd_face_detect_ncnn/scrfd_500m_kps-opt2.param",
                    "detector.bin": "scrfd_face_detect_ncnn/scrfd_500m_kps-opt2.bin",
                    "embedder.param": "arcface_int8_ncnn/arcface_int8.param",
                    "embedder.bin": "arcface_int8_ncnn/arcface_int8.bin",
                },
                "arm64_accuracy": {
                    "detector.param": "scrfd_face_detect_ncnn/scrfd_2.5g_kps-opt2.param",
                    "detector.bin": "scrfd_face_detect_ncnn/scrfd_2.5g_kps-opt2.bin",
                    "embedder.param": "arcface_ncnn/arcface.param",
                    "embedder.bin": "arcface_ncnn/arcface.bin",
                },
            },
        )
        env = {
            "OPENCV_ROOT": str(opencv),
            "OPENCV_CONTRIB_ROOT": str(contrib),
            "NCNN_DIR": str(ncnn),
            "ANDROID_HOME": str(sdk),
            "ANDROID_NDK_HOME": str(ndk),
            "VSINSTALLDIR": str(vs_dir),
        }
        runner = _FakeRunner(
            {
                "cmake": (0, "cmake version 3.28.3\n", ""),
                "node": (0, "v22.11.0\n", ""),
                "pnpm": (0, "10.33.0\n", ""),
                "java": (0, "", 'openjdk version "21.0.5" 2024-10-15\n'),
            }
        )
        return root, env, runner

    def _import_call(
        self,
        source,
        target,
        root=None,
        verify_mod=None,
        dry_run=True,
        yes=True,
        input_fn=_forbidden_input,
        output=None,
        runner=None,
    ):
        root = self.tmp_path if root is None else root
        verify_mod = self._load_real_verify_module(root) if verify_mod is None else verify_mod
        out = [] if output is None else output
        runner = _ForbiddenRunner() if runner is None else runner
        code = self.wiz.run_import_models(
            root=root,
            source=str(source),
            target=str(target),
            dry_run=dry_run,
            yes=yes,
            input_fn=input_fn,
            output=out.append,
            verify_module=verify_mod,
            runner=runner,
        )
        return code, out

    # ── required contract tests ──────────────────────────────────────

    def test_doctor_reports_ready_and_missing_items_without_network(self):
        verify_mod = self._load_real_verify_module()
        root, env, runner = self._make_ready_doctor_fixture()
        out = []
        with mock.patch.object(socket, "socket", side_effect=AssertionError("network forbidden")), \
                mock.patch.object(socket, "create_connection", side_effect=AssertionError("network forbidden")):
            code = self.wiz.run_doctor(
                platform="windows",
                root=root,
                env=env,
                runner=runner,
                output=out.append,
                verify_module=verify_mod,
            )
        text = "\n".join(out)
        self.assertEqual(code, 0, f"ready doctor should exit 0:\n{text}")
        for marker in (
            "CMake", "3.28.3", "VS2022", "OPENCV_ROOT", "OPENCV_CONTRIB_ROOT",
            "NCNN_DIR", "Node", "v22", "pnpm", "10.33.0", "Java", "21",
            "Gradle", "9.0", "Android", "android-34", "NDK", "ffmpeg-kit.aar",
            "rk3288_light", "arm64_accuracy", "arcface_int8_ncnn",
            "arcface_ncnn", "scrfd_face_detect_ncnn",
        ):
            self.assertIn(marker, text, f"doctor output missing ready marker: {marker}")
        self.assertIn("[READY]", text)
        self.assertNotIn("[MISSING]", text)
        self.assertNotIn("[FAIL]", text)

        empty_root = self.tmp_path / "empty_root"
        empty_root.mkdir()
        out_missing = []
        missing_runner = _FakeRunner({})
        with mock.patch.object(socket, "socket", side_effect=AssertionError("network forbidden")), \
                mock.patch.object(socket, "create_connection", side_effect=AssertionError("network forbidden")):
            code = self.wiz.run_doctor(
                platform="windows",
                root=empty_root,
                env={},
                runner=missing_runner,
                output=out_missing.append,
                verify_module=verify_mod,
            )
        missing_text = "\n".join(out_missing)
        self.assertEqual(code, 1, f"missing doctor should exit 1:\n{missing_text}")
        self.assertIn("[MISSING]", missing_text)
        for marker in ("CMake", "VS2022", "OPENCV_ROOT", "NCNN_DIR", "Node", "pnpm",
                       "Java", "Gradle", "Android", "NDK", "ffmpeg-kit.aar"):
            self.assertIn(marker, missing_text, f"doctor missing output should mention: {marker}")
        for guidance in (
            "docs/guides/build-and-test.md",
            "build-ncnn",
            "scripts/ffmpegkit/README.md",
            "import-models",
        ):
            self.assertIn(guidance, missing_text, f"missing item guidance absent: {guidance}")

    def test_doctor_detects_msvcrt_mismatch_in_windows_ncnn(self):
        verify_mod = self._load_real_verify_module()
        root = self.tmp_path / "msvcrt_root"
        root.mkdir()
        ncnn = root / "ncnn"
        (ncnn / "lib" / "cmake" / "ncnn").mkdir(parents=True)
        (ncnn / "lib" / "cmake" / "ncnn" / "ncnnConfig.cmake").write_text("# ncnn\n", encoding="utf-8")
        (ncnn / "lib" / "ncnn.lib").write_bytes(_coff_archive("/DEFAULTLIB:MSVCRT"))
        out = []
        runner = _FakeRunner({})
        with mock.patch.object(
            self.wiz.pp, "find_msvcrt_linkage", wraps=self.wiz.pp.find_msvcrt_linkage
        ) as spy:
            code = self.wiz.run_doctor(
                platform="windows",
                root=root,
                env={"NCNN_DIR": str(ncnn)},
                runner=runner,
                output=out.append,
                verify_module=verify_mod,
            )
        text = "\n".join(out)
        self.assertEqual(code, 1, f"MSVCRT mismatch must fail doctor:\n{text}")
        self.assertGreaterEqual(spy.call_count, 1, "doctor must reuse package_portable.find_msvcrt_linkage")
        self.assertIn("FAIL", text)
        self.assertIn("NCNN", text)
        self.assertIn("ncnn.lib", text)
        self.assertIn("MSVCRT", text)
        self.assertIn("/MD", text)
        self.assertIn("禁止混链", text)

    def test_build_ncnn_dry_run_enforces_static_crt_and_pinned_tag(self):
        cmake_text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
        tag_match = re.search(r'set\s*\(\s*RK_NCNN_GIT_TAG\s+"([^"]+)"', cmake_text)
        repo_match = re.search(r'set\s*\(\s*RK_NCNN_GIT_REPOSITORY\s+"([^"]+)"', cmake_text)
        self.assertIsNotNone(tag_match, "CMakeLists.txt must define RK_NCNN_GIT_TAG")
        self.assertIsNotNone(repo_match, "CMakeLists.txt must define RK_NCNN_GIT_REPOSITORY")
        expected_tag = tag_match.group(1)
        expected_repo = repo_match.group(1)
        self.assertRegex(expected_tag, r"^[0-9a-f]{40}$")

        source = self.tmp_path / "cache" / "deps" / "ncnn-src"
        prefix = self.tmp_path / "cache" / "deps" / "ncnn"
        build_dir = prefix / "build"
        out = []
        runner = _FakeRunner(default=(0, "", ""))
        code = self.wiz.run_build_ncnn(
            root=ROOT,
            platform="windows",
            source=str(source),
            prefix=str(prefix),
            build_dir=str(build_dir),
            dry_run=True,
            yes=False,
            input_fn=_forbidden_input,
            output=out.append,
            runner=runner,
            env={},
        )
        text = "\n".join(out)
        self.assertEqual(code, 0, f"build-ncnn dry-run failed:\n{text}")
        self.assertIn("-DNCNN_BUILD_WITH_STATIC_CRT=ON -DNCNN_SHARED_LIB=OFF -DNCNN_INT8=ON", text)
        self.assertIn(expected_tag, text)
        self.assertIn(expected_repo, text)
        self.assertIn("CMakeLists.txt", text)
        self.assertIn("NCNN_DIR", text)
        self.assertIn("dry-run", text)
        self.assertIn("git clone", text)
        self.assertIn("checkout", text)
        self.assertFalse(prefix.exists(), "dry-run must not create prefix/build directories")
        self.assertFalse(source.exists(), "dry-run must not create/clone source directory")
        self.assertEqual(runner.calls, [], "dry-run must not execute commands")

    def test_import_models_never_downloads_and_invokes_verify_script(self):
        tmp_root = self.tmp_path / "import_root"
        tmp_root.mkdir()
        source_dir = self.tmp_path / "local_models"
        model_dir = source_dir / "arcface_ncnn"
        model_dir.mkdir(parents=True)
        param_bytes = b"7767517\narcface-param\n"
        bin_bytes = b"\x00\x01arcface-weights"
        (model_dir / "arcface.param").write_bytes(param_bytes)
        (model_dir / "arcface.bin").write_bytes(bin_bytes)
        target = tmp_root / "models"
        manifest_dir = target / "android" / "arm64_accuracy"
        manifest_dir.mkdir(parents=True)
        manifest = self._manifest_payload(
            "arm64_accuracy",
            {
                "detector.param": "0" * 64,
                "detector.bin": "0" * 64,
                "embedder.param": hashlib.sha256(param_bytes).hexdigest(),
                "embedder.bin": hashlib.sha256(bin_bytes).hexdigest(),
            },
        )
        (manifest_dir / "manifest.json").write_text(
            json.dumps(manifest, ensure_ascii=False, indent=2), encoding="utf-8"
        )
        verify_mod = self._load_real_verify_module(tmp_root)

        out = []
        with mock.patch.object(socket, "socket", side_effect=AssertionError("network forbidden")), \
                mock.patch.object(socket, "create_connection", side_effect=AssertionError("network forbidden")), \
                mock.patch.object(urllib.request, "urlopen", side_effect=AssertionError("network forbidden")):
            with mock.patch.object(verify_mod, "sha256_hex", wraps=verify_mod.sha256_hex) as m_sha, \
                    mock.patch.object(verify_mod, "is_lfs_pointer", wraps=verify_mod.is_lfs_pointer) as m_lfs, \
                    mock.patch.object(verify_mod, "load_manifest_pins", wraps=verify_mod.load_manifest_pins) as m_pins:
                code = self.wiz.run_import_models(
                    root=tmp_root,
                    source=str(source_dir),
                    target=str(target),
                    dry_run=False,
                    yes=True,
                    input_fn=_forbidden_input,
                    output=out.append,
                    verify_module=verify_mod,
                    runner=_ForbiddenRunner(),
                )
            text = "\n".join(out)
            self.assertEqual(code, 0, f"local import failed:\n{text}")
            self.assertEqual((target / "arcface_ncnn" / "arcface.param").read_bytes(), param_bytes)
            self.assertEqual((target / "arcface_ncnn" / "arcface.bin").read_bytes(), bin_bytes)
            self.assertGreaterEqual(m_sha.call_count, 2, "verify sha256_hex must be reused")
            self.assertGreaterEqual(m_lfs.call_count, 1, "verify is_lfs_pointer must be reused")
            self.assertGreaterEqual(m_pins.call_count, 1, "verify load_manifest_pins must be reused")
            self.assertIn("verify_face_models.py", text)
            self.assertIn("PASS", text)
            self.assertIn("quantize_ncnn_int8.py", text)
            self.assertIn("--model arcface", text)

            url_out = []
            url_target = tmp_root / "models_url"
            code = self.wiz.run_import_models(
                root=tmp_root,
                source="https://example.invalid/models.zip",
                target=str(url_target),
                dry_run=True,
                yes=True,
                input_fn=_forbidden_input,
                output=url_out.append,
                verify_module=verify_mod,
                runner=_ForbiddenRunner(),
            )
            url_text = "\n".join(url_out)
            self.assertNotEqual(code, 0, "URL source must be rejected")
            self.assertIn("URL", url_text)
            self.assertIn("下载", url_text)
            self.assertFalse(url_target.exists(), "URL rejection must not create target directory")

    def test_optional_tools_requires_explicit_gpl_confirmation_before_ffmpegkit(self):
        root = self.tmp_path / "tool_root"
        root.mkdir()
        out_refuse = []
        runner_refuse = _FakeRunner(default=(0, "", ""))
        code = self.wiz.run_optional_tools(
            root=root,
            platform="windows",
            ffmpegkit=True,
            package=None,
            dry_run=False,
            yes_gpl=False,
            yes=False,
            input_fn=lambda: "n",
            output=out_refuse.append,
            runner=runner_refuse,
            env={},
        )
        text_refuse = "\n".join(out_refuse)
        self.assertNotEqual(code, 0, "interactive refusal must exit non-zero")
        self.assertEqual(runner_refuse.calls, [], "refused GPL flow must not call runner")
        self.assertIn("GPL", text_refuse)
        self.assertIn("许可", text_refuse)

        out_eof = []
        runner_eof = _FakeRunner(default=(0, "", ""))
        code = self.wiz.run_optional_tools(
            root=root,
            platform="windows",
            ffmpegkit=True,
            package=None,
            dry_run=True,
            yes_gpl=False,
            yes=False,
            input_fn=_eof_input,
            output=out_eof.append,
            runner=runner_eof,
            env={},
        )
        self.assertNotEqual(code, 0, "EOF without --yes-gpl must exit non-zero")
        self.assertEqual(runner_eof.calls, [])
        self.assertIn("GPL", "\n".join(out_eof))

        out_dry = []
        runner_dry = _FakeRunner(default=(0, "", ""))
        code = self.wiz.run_optional_tools(
            root=root,
            platform="windows",
            ffmpegkit=True,
            package=None,
            dry_run=True,
            yes_gpl=True,
            yes=False,
            input_fn=_forbidden_input,
            output=out_dry.append,
            runner=runner_dry,
            env={},
        )
        text_dry = "\n".join(out_dry)
        self.assertEqual(code, 0, f"yes-gpl dry-run failed:\n{text_dry}")
        self.assertEqual(runner_dry.calls, [], "dry-run must not execute ffmpegkit commands")
        for marker in (
            "prepare-native.py", "run-native.sh", "collect-native.py",
            "build-java.py", "bundle-aar.py", "ffmpeg-kit-6.0.LTS.zip", "GPL",
        ):
            self.assertIn(marker, text_dry)
        self.assertFalse((root / "cache" / "builds").exists(), "dry-run must not create output dirs")

        # Positive path with fully isolated fixture root + stub runner.
        tool_root = self.tmp_path / "ffmpeg_fixture"
        self._make_ffmpeg_fixture(tool_root)
        env = {
            "ANDROID_HOME": str(tool_root / "sdk"),
            "ANDROID_NDK_HOME": str(tool_root / "ndk"),
            "JAVA_HOME": str(tool_root / "jdk"),
        }
        out_ok = []
        runner_ok = _FakeRunner(default=(0, "ok\n", ""))
        code = self.wiz.run_optional_tools(
            root=tool_root,
            platform="windows",
            ffmpegkit=True,
            package=None,
            dry_run=False,
            yes_gpl=True,
            yes=True,
            input_fn=_forbidden_input,
            output=out_ok.append,
            runner=runner_ok,
            env=env,
        )
        text_ok = "\n".join(out_ok)
        self.assertEqual(code, 0, f"confirmed ffmpegkit stub run failed:\n{text_ok}")
        self.assertEqual(len(runner_ok.calls), 5, "five fixed ffmpegkit chain steps expected")
        joined = " ".join(" ".join(call) for call in runner_ok.calls)
        for marker in (
            "prepare-native.py", "run-native.sh", "collect-native.py",
            "build-java.py", "bundle-aar.py",
        ):
            self.assertIn(marker, joined)

        # Execution confirmation is separate from --yes-gpl.
        out_decline = []
        runner_decline = _FakeRunner(default=(0, "", ""))
        code = self.wiz.run_optional_tools(
            root=tool_root,
            platform="windows",
            ffmpegkit=True,
            package=None,
            dry_run=False,
            yes_gpl=True,
            yes=False,
            input_fn=lambda: "n",
            output=out_decline.append,
            runner=runner_decline,
            env=env,
        )
        self.assertNotEqual(code, 0, "declined execution must exit non-zero")
        self.assertEqual(runner_decline.calls, [])

    def test_wizard_utf8_output_under_ascii_locale(self):
        env = os.environ.copy()
        env["LC_ALL"] = "C"
        env["LANG"] = "C"
        env["PYTHONUTF8"] = "0"
        env.pop("PYTHONIOENCODING", None)

        proc = subprocess.run(
            [sys.executable, str(DEV_WIZARD_PY), "--help"],
            cwd=str(ROOT),
            env=env,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=60,
        )
        out = _decode_utf8(proc.stdout, "dev-wizard --help stdout")
        err = _decode_utf8(proc.stderr, "dev-wizard --help stderr")
        self.assertEqual(proc.returncode, 0, f"--help failed: {err}")
        for marker in ("doctor", "build-ncnn", "import-models", "optional-tools"):
            self.assertIn(marker, out)
        self.assertTrue("环境体检" in out or "向导" in out, "help output must keep Chinese UTF-8 text")

        proc = subprocess.run(
            [sys.executable, str(DEV_WIZARD_PY)],
            cwd=str(ROOT),
            env=env,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=60,
        )
        out = _decode_utf8(proc.stdout, "dev-wizard menu stdout")
        err = _decode_utf8(proc.stderr, "dev-wizard menu stderr")
        self.assertEqual(proc.returncode, 0, f"EOF menu must exit cleanly: {err}")
        for marker in ("[1]", "[2]", "[3]", "[4]", "[0]", "环境体检", "编译静态 ncnn",
                       "模型导入与校验", "可选工具"):
            self.assertIn(marker, out)

        proc = subprocess.run(
            [
                sys.executable, str(DEV_WIZARD_PY), "build-ncnn", "--dry-run",
                "--platform", "windows",
                "--source", str(self.tmp_path / "no-such-ncnn-src"),
                "--prefix", str(self.tmp_path / "no-such-ncnn-prefix"),
            ],
            cwd=str(ROOT),
            env=env,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=60,
        )
        out = _decode_utf8(proc.stdout, "dev-wizard build-ncnn stdout")
        err = _decode_utf8(proc.stderr, "dev-wizard build-ncnn stderr")
        self.assertEqual(proc.returncode, 0, f"build-ncnn dry-run failed: {err}")
        self.assertIn("-DNCNN_BUILD_WITH_STATIC_CRT=ON -DNCNN_SHARED_LIB=OFF -DNCNN_INT8=ON", out)
        self.assertFalse((self.tmp_path / "no-such-ncnn-prefix").exists())

        self.assertTrue(DEV_WIZARD_BAT.is_file(), "scripts/dev-wizard.bat must exist")
        bat_raw = DEV_WIZARD_BAT.read_bytes()
        self.assertFalse(bat_raw.startswith(b"\xef\xbb\xbf"), "dev-wizard.bat must be UTF-8 without BOM")
        bat_text = _decode_utf8(bat_raw, "dev-wizard.bat")
        self.assertTrue(bat_raw.endswith(b"\r\n"), "dev-wizard.bat must end with CRLF")
        bat_parts = bat_raw.split(b"\r\n")
        self.assertEqual(bat_parts[-1], b"", "dev-wizard.bat must end with CRLF")
        for index, part in enumerate(bat_parts[:-1]):
            self.assertNotIn(b"\n", part, f"bare LF on dev-wizard.bat line {index + 1}")
            self.assertNotIn(b"\r", part, f"stray CR on dev-wizard.bat line {index + 1}")
        bat_lines = bat_text.split("\r\n")
        self.assertEqual(bat_lines[0].strip().lower(), "@echo off")
        self.assertTrue(any("chcp 65001" in line.lower() for line in bat_lines[:5]))
        for marker in (
            "%~dp0", "scripts\\dev-wizard.py", "%*", "exit /b %ERRORLEVEL%",
            'python -c "import sys"', "py -3",
        ):
            self.assertIn(marker, bat_text, f"dev-wizard.bat missing marker: {marker}")
        self.assertIsNone(
            re.search(r"(?im)^\s*pause\b", bat_text),
            "dev-wizard.bat must not block automation with pause",
        )

        self.assertTrue(DEV_WIZARD_SH.is_file(), "scripts/dev-wizard.sh must exist")
        sh_raw = DEV_WIZARD_SH.read_bytes()
        sh_text = _decode_utf8(sh_raw, "dev-wizard.sh")
        self.assertNotIn(b"\r", sh_raw, "dev-wizard.sh must use LF line endings")
        self.assertTrue(sh_raw.endswith(b"\n"), "dev-wizard.sh must end with newline")
        self.assertTrue(sh_text.startswith("#!/usr/bin/env bash"))
        for marker in (
            "set -euo pipefail", "python3", "python", "dev-wizard.py",
            '"$@"', "exec ",
        ):
            self.assertIn(marker, sh_text, f"dev-wizard.sh missing marker: {marker}")
        bash = _find_git_bash()
        self.assertIsNotNone(bash, "Git Bash is required for bash -n syntax check")
        proc = subprocess.run(
            [bash, "-n", DEV_WIZARD_SH.as_posix()],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=30,
        )
        self.assertEqual(
            proc.returncode, 0,
            "bash -n failed: " + ascii(proc.stderr.decode("utf-8", errors="replace")),
        )
        if os.name != "nt":
            self.assertTrue(os.access(DEV_WIZARD_SH, os.X_OK), "dev-wizard.sh should be executable")

    # ── additional deterministic behavior tests ──────────────────────

    def _make_ffmpeg_fixture(self, root):
        (root / "scripts" / "ffmpegkit").mkdir(parents=True)
        for name in (
            "prepare-native.py", "run-native.sh", "collect-native.py",
            "build-java.py", "bundle-aar.py",
        ):
            (root / "scripts" / "ffmpegkit" / name).write_text("# stub\n", encoding="utf-8")
        (root / "cache" / "dependency-sources" / "smart-exception" / "0.2.1").mkdir(parents=True)
        (root / "cache" / "ffmpeg-kit-6.0.LTS.zip").write_bytes(b"zip-stub")
        deps = root / "cache" / "dependency-sources"
        (deps / "mirrors.windows.json").write_text("{}\n", encoding="utf-8")
        (deps / "mirrors.wsl.json").write_text("{}\n", encoding="utf-8")
        smart = deps / "smart-exception" / "0.2.1"
        (smart / "smart-exception-common-0.2.1-sources.jar").write_bytes(b"jar")
        (smart / "smart-exception-java-0.2.1-sources.jar").write_bytes(b"jar")
        (smart / "LICENSE.txt").write_text("license\n", encoding="utf-8")
        (root / "sdk" / "platforms" / "android-34").mkdir(parents=True)
        (root / "sdk" / "platforms" / "android-34" / "android.jar").write_bytes(b"jar")
        (root / "ndk").mkdir(parents=True)
        (root / "jdk" / "bin").mkdir(parents=True)
        javac = root / "jdk" / "bin" / ("javac.exe" if os.name == "nt" else "javac")
        javac.write_text("# javac stub\n", encoding="utf-8")

    def test_import_models_rejects_traversal_lfs_and_empty_files(self):
        verify_mod = self._load_real_verify_module(self.tmp_path)
        evil_zip = self.tmp_path / "evil.zip"
        with zipfile.ZipFile(evil_zip, "w") as zf:
            zf.writestr("../evil.param", b"evil")
        out = []
        target = self.tmp_path / "traversal_target"
        code = self.wiz.run_import_models(
            root=self.tmp_path,
            source=str(evil_zip),
            target=str(target),
            dry_run=True,
            yes=True,
            input_fn=_forbidden_input,
            output=out.append,
            verify_module=verify_mod,
            runner=_ForbiddenRunner(),
        )
        text = "\n".join(out)
        self.assertNotEqual(code, 0, "path traversal archive must be rejected")
        self.assertTrue("拒绝" in text or "路径穿越" in text, text)
        self.assertFalse((self.tmp_path / "evil.param").exists())
        self.assertFalse(target.exists())

        lfs_dir = self.tmp_path / "lfs_source"
        lfs_dir.mkdir()
        (lfs_dir / "bad.bin").write_bytes(
            b"version https://git-lfs.github.com/spec/v1\noid sha256:abc\nsize 12\n"
        )
        out_lfs = []
        code = self.wiz.run_import_models(
            root=self.tmp_path,
            source=str(lfs_dir),
            target=str(self.tmp_path / "lfs_target"),
            dry_run=True,
            yes=True,
            input_fn=_forbidden_input,
            output=out_lfs.append,
            verify_module=verify_mod,
            runner=_ForbiddenRunner(),
        )
        self.assertNotEqual(code, 0, "LFS pointer must be rejected")
        self.assertIn("LFS", "\n".join(out_lfs))

        empty_dir = self.tmp_path / "empty_source"
        empty_dir.mkdir()
        (empty_dir / "empty.param").write_bytes(b"")
        out_empty = []
        code = self.wiz.run_import_models(
            root=self.tmp_path,
            source=str(empty_dir),
            target=str(self.tmp_path / "empty_target"),
            dry_run=True,
            yes=True,
            input_fn=_forbidden_input,
            output=out_empty.append,
            verify_module=verify_mod,
            runner=_ForbiddenRunner(),
        )
        self.assertNotEqual(code, 0, "empty model file must be rejected")
        self.assertIn("空", "\n".join(out_empty))

    def test_import_models_dry_run_and_confirm_refusal_do_not_write(self):
        verify_mod = self._load_real_verify_module(self.tmp_path)
        source = self.tmp_path / "plain_source"
        source.mkdir()
        (source / "model.onnx").write_bytes(b"tiny-onnx-bytes")
        target = self.tmp_path / "dry_target"
        out = []
        code = self.wiz.run_import_models(
            root=self.tmp_path,
            source=str(source),
            target=str(target),
            dry_run=True,
            yes=False,
            input_fn=_forbidden_input,
            output=out.append,
            verify_module=verify_mod,
            runner=_ForbiddenRunner(),
        )
        text = "\n".join(out)
        self.assertEqual(code, 0, text)
        self.assertIn("dry-run", text)
        self.assertIn("model.onnx", text)
        self.assertFalse(target.exists(), "dry-run must not create target/models files")

        refuse_target = self.tmp_path / "refuse_target"
        out_refuse = []
        code = self.wiz.run_import_models(
            root=self.tmp_path,
            source=str(source),
            target=str(refuse_target),
            dry_run=False,
            yes=False,
            input_fn=lambda: "n",
            output=out_refuse.append,
            verify_module=verify_mod,
            runner=_ForbiddenRunner(),
        )
        self.assertNotEqual(code, 0)
        self.assertIn("取消", "\n".join(out_refuse))
        self.assertFalse(refuse_target.exists(), "refused import must not write files")

    def test_import_models_accepts_local_zip_and_writes_under_target(self):
        verify_mod = self._load_real_verify_module(self.tmp_path)
        archive = self.tmp_path / "models.zip"
        with zipfile.ZipFile(archive, "w") as zf:
            zf.writestr("arcface_ncnn/arcface.param", b"param-bytes")
            zf.writestr("arcface_ncnn/arcface.bin", b"bin-bytes")
            zf.writestr("arcface_ncnn/LICENSE.txt", b"license-bytes")
            zf.writestr("arcface_ncnn/notes.log", b"ignored")
        target = self.tmp_path / "zip_target" / "models"
        out = []
        code = self.wiz.run_import_models(
            root=self.tmp_path,
            source=str(archive),
            target=str(target),
            dry_run=False,
            yes=True,
            input_fn=_forbidden_input,
            output=out.append,
            verify_module=verify_mod,
            runner=_ForbiddenRunner(),
        )
        text = "\n".join(out)
        self.assertEqual(code, 0, text)
        self.assertEqual((target / "arcface_ncnn" / "arcface.param").read_bytes(), b"param-bytes")
        self.assertEqual((target / "arcface_ncnn" / "arcface.bin").read_bytes(), b"bin-bytes")
        self.assertEqual((target / "arcface_ncnn" / "LICENSE.txt").read_bytes(), b"license-bytes")
        self.assertFalse((target / "arcface_ncnn" / "notes.log").exists())

    def test_import_models_strips_common_models_prefix_from_archive(self):
        verify_mod = self._load_real_verify_module(self.tmp_path)
        archive = self.tmp_path / "models_prefixed.zip"
        with zipfile.ZipFile(archive, "w") as zf:
            zf.writestr("models/arcface_ncnn/arcface.param", b"param-bytes")
            zf.writestr("models/arcface_ncnn/arcface.bin", b"bin-bytes")
        target = self.tmp_path / "prefixed_target" / "models"
        code = self.wiz.run_import_models(
            root=self.tmp_path,
            source=str(archive),
            target=str(target),
            dry_run=False,
            yes=True,
            input_fn=_forbidden_input,
            output=lambda _line: None,
            verify_module=verify_mod,
            runner=_ForbiddenRunner(),
        )
        self.assertEqual(code, 0)
        self.assertTrue((target / "arcface_ncnn" / "arcface.param").is_file())
        self.assertFalse((target / "models").exists())

    def test_optional_tools_package_guidance_never_bypasses_gates(self):
        root = self.tmp_path / "pkg_root"
        root.mkdir()
        for mode, marker in (
            ("normal", "--platform windows --build"),
            ("ncnn", "--with-ncnn"),
        ):
            with self.subTest(mode=mode):
                out = []
                runner = _FakeRunner(default=(0, "", ""))
                code = self.wiz.run_optional_tools(
                    root=root,
                    platform="windows",
                    ffmpegkit=False,
                    package=mode,
                    dry_run=True,
                    yes_gpl=False,
                    yes=False,
                    input_fn=_forbidden_input,
                    output=out.append,
                    runner=runner,
                    env={},
                )
                text = "\n".join(out)
                self.assertEqual(code, 0, text)
                self.assertIn("package_portable.py", text)
                self.assertIn(marker, text)
                self.assertIn("许可摘要", text)
                self.assertIn("Apache-2.0", text)
                self.assertIn("BSD-3-Clause", text)
                self.assertIn("CREDITS.md", text)
                self.assertNotIn("--skip-smoke", text)
                self.assertEqual(runner.calls, [])

        out_host = []
        code = self.wiz.run_optional_tools(
            root=root,
            platform="windows",
            ffmpegkit=False,
            package="host-ffmpeg",
            dry_run=True,
            yes_gpl=False,
            yes=False,
            input_fn=_forbidden_input,
            output=out_host.append,
            runner=_FakeRunner(default=(0, "", "")),
            env={},
        )
        text_host = "\n".join(out_host)
        self.assertEqual(code, 0, text_host)
        self.assertIn("宿主 FFmpeg", text_host)
        self.assertIn("四道门禁", text_host)

        out_exec = []
        runner_exec = _FakeRunner(default=(0, "packaged\n", ""))
        code = self.wiz.run_optional_tools(
            root=root,
            platform="windows",
            ffmpegkit=False,
            package="normal",
            dry_run=False,
            yes_gpl=False,
            yes=True,
            input_fn=_forbidden_input,
            output=out_exec.append,
            runner=runner_exec,
            env={},
        )
        self.assertEqual(code, 0, "\n".join(out_exec))
        self.assertEqual(len(runner_exec.calls), 1)
        joined = " ".join(runner_exec.calls[0])
        self.assertIn("package_portable.py", joined)
        self.assertIn("--build", joined)
        self.assertNotIn("--skip-smoke", joined)

    def test_interactive_menu_handles_invalid_choice_and_eof_cleanly(self):
        out = []
        responses = iter(["9", "0"])
        code = self.wiz.run_menu(
            root=self.tmp_path,
            platform="windows",
            dry_run=True,
            env={},
            runner=_FakeRunner({}),
            input_fn=lambda: next(responses),
            output=out.append,
        )
        text = "\n".join(out)
        self.assertEqual(code, 0, text)
        for marker in ("[1]", "[2]", "[3]", "[4]", "[0]"):
            self.assertIn(marker, text)
        self.assertTrue("无效" in text or "0-4" in text, text)

        out_eof = []
        code = self.wiz.run_menu(
            root=self.tmp_path,
            platform="windows",
            dry_run=True,
            env={},
            runner=_FakeRunner({}),
            input_fn=_eof_input,
            output=out_eof.append,
        )
        self.assertEqual(code, 0, "EOF at menu prompt must exit cleanly")

    def test_build_ncnn_reads_pin_dynamically_from_custom_root(self):
        custom_root = self.tmp_path / "custom_repo"
        custom_root.mkdir()
        custom_tag = "0123456789abcdef0123456789abcdef01234567"
        custom_repo = "https://example.invalid/custom-ncnn.git"
        (custom_root / "CMakeLists.txt").write_text(
            'set(RK_NCNN_GIT_REPOSITORY "%s" CACHE STRING "repo")\n'
            'set(RK_NCNN_GIT_TAG "%s" CACHE STRING "ncnn custom")\n' % (custom_repo, custom_tag),
            encoding="utf-8",
        )
        out = []
        code = self.wiz.run_build_ncnn(
            root=custom_root,
            platform="windows",
            source=str(self.tmp_path / "cust-src"),
            prefix=str(self.tmp_path / "cust-prefix"),
            build_dir=str(self.tmp_path / "cust-prefix" / "build"),
            dry_run=True,
            yes=False,
            input_fn=_forbidden_input,
            output=out.append,
            runner=_ForbiddenRunner(),
            env={},
        )
        text = "\n".join(out)
        self.assertEqual(code, 0, text)
        self.assertIn(custom_tag, text)
        self.assertIn(custom_repo, text)

    def test_sh_entry_forwards_help(self):
        bash = _find_git_bash()
        if not bash:
            self.skipTest("bash is unavailable")
        env = os.environ.copy()
        env["LC_ALL"] = "C"
        env["LANG"] = "C"
        env["PYTHONUTF8"] = "0"
        env.pop("PYTHONIOENCODING", None)
        proc = subprocess.run(
            [bash, DEV_WIZARD_SH.as_posix(), "--help"],
            cwd=str(ROOT),
            env=env,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=60,
        )
        out = _decode_utf8(proc.stdout, "dev-wizard.sh --help stdout")
        err = _decode_utf8(proc.stderr, "dev-wizard.sh --help stderr")
        self.assertEqual(proc.returncode, 0, f"sh wrapper failed: {err}")
        for marker in ("doctor", "build-ncnn", "import-models", "optional-tools"):
            self.assertIn(marker, out)


    def test_import_models_does_not_overwrite_existing_manifest_with_source_manifest(self):
        tmp_root = self.tmp_path / "manifest_fixture"
        tmp_root.mkdir()
        target = tmp_root / "models"
        manifest_dir = target / "android" / "arm64_accuracy"
        manifest_dir.mkdir(parents=True)
        existing_manifest_path = manifest_dir / "manifest.json"
        existing = self._manifest_payload(
            "arm64_accuracy",
            {
                "detector.param": "1" * 64,
                "detector.bin": "2" * 64,
                "embedder.param": "a" * 64,
                "embedder.bin": "b" * 64,
            },
        )
        existing_manifest_path.write_text(
            json.dumps(existing, ensure_ascii=False, indent=2), encoding="utf-8"
        )
        original_manifest_bytes = existing_manifest_path.read_bytes()

        source = self.tmp_path / "source_with_manifest"
        (source / "arcface_ncnn").mkdir(parents=True)
        param = b"param-self-consistent"
        bin_data = b"bin-self-consistent"
        (source / "arcface_ncnn" / "arcface.param").write_bytes(param)
        (source / "arcface_ncnn" / "arcface.bin").write_bytes(bin_data)
        source_manifest_dir = source / "android" / "arm64_accuracy"
        source_manifest_dir.mkdir(parents=True)
        source_manifest = self._manifest_payload(
            "arm64_accuracy",
            {
                "detector.param": "0" * 64,
                "detector.bin": "0" * 64,
                "embedder.param": hashlib.sha256(param).hexdigest(),
                "embedder.bin": hashlib.sha256(bin_data).hexdigest(),
            },
        )
        (source_manifest_dir / "manifest.json").write_text(
            json.dumps(source_manifest, ensure_ascii=False, indent=2), encoding="utf-8"
        )

        verify_mod = self._load_real_verify_module(tmp_root)
        code, out = self._import_call(
            source, target, root=tmp_root, verify_mod=verify_mod, dry_run=False, yes=True
        )
        text = "\n".join(out)
        self.assertNotEqual(code, 0, text)
        self.assertEqual(
            existing_manifest_path.read_bytes(),
            original_manifest_bytes,
            "target manifest must remain byte-identical",
        )
        self.assertIn("[WARN]", text)
        self.assertIn("manifest.json", text)
        self.assertIn("[VERIFY][FAIL]", text)
        self.assertNotIn("校验结论: PASS", text)
        self.assertFalse((target / "arcface_ncnn" / "arcface.param").exists())
        self.assertFalse((target / "arcface_ncnn" / "arcface.bin").exists())
        self.assertIn("回滚", text)

        no_manifest_target = tmp_root / "no_manifest_models"
        code2, out2 = self._import_call(
            source,
            no_manifest_target,
            root=tmp_root,
            verify_mod=verify_mod,
            dry_run=False,
            yes=True,
        )
        text2 = "\n".join(out2)
        self.assertEqual(code2, 0, text2)
        self.assertFalse(
            (no_manifest_target / "android" / "arm64_accuracy" / "manifest.json").exists()
        )
        self.assertIn("仅做完整性校验", text2)
        self.assertNotIn("SHA-256 与 manifest 引脚匹配", text2)

    def test_import_models_rolls_back_on_verify_failure_and_write_error(self):
        verify_mod = self._load_real_verify_module(self.tmp_path)
        root = self.tmp_path / "rollback_verify"
        target = root / "models"
        (target / "arcface_ncnn").mkdir(parents=True)
        existing_param = target / "arcface_ncnn" / "arcface.param"
        existing_param.write_bytes(b"old-param-content")
        manifest_dir = target / "android" / "arm64_accuracy"
        manifest_dir.mkdir(parents=True)
        manifest = self._manifest_payload(
            "arm64_accuracy",
            {
                "detector.param": "0" * 64,
                "detector.bin": "0" * 64,
                "embedder.param": "f" * 64,
                "embedder.bin": "f" * 64,
            },
        )
        (manifest_dir / "manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
        source = self.tmp_path / "rollback_source"
        (source / "arcface_ncnn").mkdir(parents=True)
        (source / "arcface_ncnn" / "arcface.param").write_bytes(b"new-param-content")
        (source / "arcface_ncnn" / "arcface.bin").write_bytes(b"new-bin-content")

        code, out = self._import_call(
            source, target, root=root, verify_mod=verify_mod, dry_run=False, yes=True
        )
        text = "\n".join(out)
        self.assertNotEqual(code, 0, text)
        self.assertEqual(existing_param.read_bytes(), b"old-param-content")
        self.assertFalse((target / "arcface_ncnn" / "arcface.bin").exists())
        self.assertEqual(list(target.rglob(".dev-wizard-*")), [])
        self.assertIn("恢复:arcface_ncnn/arcface.param", text)
        self.assertIn("删除:arcface_ncnn/arcface.bin", text)
        self.assertIn("已复制 2 个文件", text)

        write_root = self.tmp_path / "rollback_write"
        write_source = self.tmp_path / "write_source"
        (write_source / "pair").mkdir(parents=True)
        (write_source / "pair" / "a.param").write_bytes(b"aaaa")
        (write_source / "pair" / "a.bin").write_bytes(b"bbbb")
        real_replace = os.replace
        calls = {"count": 0}

        def flaky_replace(src, dst):
            calls["count"] += 1
            if calls["count"] == 2:
                raise OSError("simulated disk full")
            return real_replace(src, dst)

        out_write = []
        with mock.patch.object(self.wiz.os, "replace", side_effect=flaky_replace):
            code_w, _ = self._import_call(
                write_source,
                write_root / "models",
                root=write_root,
                verify_mod=verify_mod,
                dry_run=False,
                yes=True,
                output=out_write,
            )
        text_w = "\n".join(out_write)
        self.assertNotEqual(code_w, 0, text_w)
        self.assertIn("写入失败", text_w)
        self.assertIn("回滚", text_w)
        self.assertFalse((write_root / "models").exists())

    def test_import_models_enforces_size_total_and_zip_ratio_limits(self):
        verify_mod = self._load_real_verify_module(self.tmp_path)
        big_dir = self.tmp_path / "limit_size"
        big_dir.mkdir()
        (big_dir / "too_big.param").write_bytes(b"x" * 32)
        out = []
        with mock.patch.object(self.wiz, "MAX_IMPORT_FILE_BYTES", 16):
            code, _ = self._import_call(
                big_dir, self.tmp_path / "limit_size_target", verify_mod=verify_mod,
                dry_run=True, output=out,
            )
        text = "\n".join(out)
        self.assertNotEqual(code, 0, text)
        self.assertTrue("超大" in text or "上限" in text, text)
        self.assertFalse((self.tmp_path / "limit_size_target").exists())

        total_dir = self.tmp_path / "limit_total"
        total_dir.mkdir()
        (total_dir / "a.param").write_bytes(b"12345678")
        (total_dir / "b.bin").write_bytes(b"12345678")
        out2 = []
        with mock.patch.object(self.wiz, "MAX_IMPORT_TOTAL_BYTES", 10):
            code2, _ = self._import_call(
                total_dir, self.tmp_path / "limit_total_target", verify_mod=verify_mod,
                dry_run=True, output=out2,
            )
        text2 = "\n".join(out2)
        self.assertNotEqual(code2, 0, text2)
        self.assertIn("总量", text2)
        self.assertFalse((self.tmp_path / "limit_total_target").exists())

        ratio_zip = self.tmp_path / "ratio.zip"
        with zipfile.ZipFile(ratio_zip, "w", compression=zipfile.ZIP_DEFLATED) as zf:
            zf.writestr("bomb.param", b"\x00" * 4096)
        out3 = []
        with mock.patch.object(self.wiz, "MAX_IMPORT_ZIP_RATIO", 10), \
                mock.patch.object(self.wiz, "ZIP_RATIO_MIN_SIZE", 1024):
            code3, _ = self._import_call(
                ratio_zip, self.tmp_path / "ratio_target", verify_mod=verify_mod,
                dry_run=True, output=out3,
            )
        text3 = "\n".join(out3)
        self.assertNotEqual(code3, 0, text3)
        self.assertIn("压缩比", text3)
        self.assertFalse((self.tmp_path / "ratio_target").exists())

    def test_import_models_strips_models_prefix_in_mixed_source(self):
        verify_mod = self._load_real_verify_module(self.tmp_path)
        source = self.tmp_path / "mixed_source"
        model_dir = source / "models" / "arcface_ncnn"
        model_dir.mkdir(parents=True)
        (model_dir / "arcface.param").write_bytes(b"p")
        (model_dir / "arcface.bin").write_bytes(b"b")
        (source / "LICENSE.txt").write_text("license", encoding="utf-8")
        target = self.tmp_path / "mixed_target" / "models"
        code, out = self._import_call(
            source, target, verify_mod=verify_mod, dry_run=False, yes=True
        )
        text = "\n".join(out)
        self.assertEqual(code, 0, text)
        self.assertTrue((target / "arcface_ncnn" / "arcface.param").is_file())
        self.assertTrue((target / "LICENSE.txt").is_file())
        self.assertFalse((target / "models").exists())

    def test_build_ncnn_verifies_local_source_head_readonly(self):
        custom_root = self.tmp_path / "head_repo"
        custom_root.mkdir()
        tag = "c" * 40
        repo = "https://example.invalid/ncnn.git"
        (custom_root / "CMakeLists.txt").write_text(
            'set(RK_NCNN_GIT_REPOSITORY "%s" CACHE STRING "repo")\n'
            'set(RK_NCNN_GIT_TAG "%s" CACHE STRING "ncnn head test")\n' % (repo, tag),
            encoding="utf-8",
        )
        source = self.tmp_path / "head_src"
        (source / ".git").mkdir(parents=True)
        (source / "CMakeLists.txt").write_text("# ncnn\n", encoding="utf-8")
        prefix = self.tmp_path / "head_prefix"
        opencv = self.tmp_path / "head_opencv"
        opencv.mkdir()
        contrib = self.tmp_path / "head_contrib"
        contrib.mkdir()
        env = {"OPENCV_ROOT": str(opencv), "OPENCV_CONTRIB_ROOT": str(contrib)}

        runner_ok = _FakeRunner({"git": (0, tag + "\n", "")})
        out = []
        code = self.wiz.run_build_ncnn(
            root=custom_root, platform="windows", source=str(source), prefix=str(prefix),
            build_dir=str(prefix / "build"), dry_run=True, yes=False,
            input_fn=_forbidden_input, output=out.append, runner=runner_ok, env=env,
        )
        text = "\n".join(out)
        self.assertEqual(code, 0, text)
        self.assertIn("rev-parse HEAD", text)
        self.assertIn("锁定提交一致", text)
        self.assertEqual(len(runner_ok.calls), 1)
        self.assertEqual(runner_ok.calls[0][:3], ["git", "-C", str(source)])

        other = "d" * 40
        runner_bad = _FakeRunner({"git": (0, other + "\n", "")})
        out_bad = []
        code_bad = self.wiz.run_build_ncnn(
            root=custom_root, platform="windows", source=str(source), prefix=str(prefix),
            build_dir=str(prefix / "build"), dry_run=True, yes=False,
            input_fn=_forbidden_input, output=out_bad.append, runner=runner_bad, env=env,
        )
        text_bad = "\n".join(out_bad)
        self.assertEqual(code_bad, 0, text_bad)
        self.assertIn("不一致", text_bad)
        self.assertIn(other, text_bad)
        self.assertIn(tag, text_bad)
        self.assertIn("不会自动 checkout", text_bad)
        self.assertEqual(len(runner_bad.calls), 1)

        runner_bad_real = _FakeRunner({"git": (0, other + "\n", "")})
        out_bad_real = []
        code_bad_real = self.wiz.run_build_ncnn(
            root=custom_root, platform="windows", source=str(source), prefix=str(prefix),
            build_dir=str(prefix / "build"), dry_run=False, yes=True,
            input_fn=_forbidden_input, output=out_bad_real.append,
            runner=runner_bad_real, env=env,
        )
        text_bad_real = "\n".join(out_bad_real)
        self.assertNotEqual(code_bad_real, 0, text_bad_real)
        self.assertIn("拒绝继续", text_bad_real)
        self.assertEqual(len(runner_bad_real.calls), 1)
        self.assertEqual(runner_bad_real.calls[0][0], "git")

        nongit_source = self.tmp_path / "nongit_src"
        nongit_source.mkdir()
        (nongit_source / "CMakeLists.txt").write_text("# ncnn\n", encoding="utf-8")
        out_nongit = []
        code_nongit = self.wiz.run_build_ncnn(
            root=custom_root, platform="windows", source=str(nongit_source),
            prefix=str(prefix), build_dir=str(prefix / "build"), dry_run=True,
            yes=False, input_fn=_forbidden_input, output=out_nongit.append,
            runner=_ForbiddenRunner(), env=env,
        )
        text_nongit = "\n".join(out_nongit)
        self.assertEqual(code_nongit, 0, text_nongit)
        self.assertIn("不是 git 仓库", text_nongit)
        self.assertIn("WARN", text_nongit)

    def test_doctor_validates_vsinstalldir_structure_and_vswhere_fallback(self):
        verify_mod = self._load_real_verify_module()
        root = self.tmp_path / "vs_root"
        root.mkdir()
        fake_vs = self.tmp_path / "fake_vs"
        fake_vs.mkdir()
        pf86 = self.tmp_path / "pf86"
        installer = pf86 / "Microsoft Visual Studio" / "Installer"
        installer.mkdir(parents=True)
        (installer / "vswhere.exe").write_bytes(b"")
        env = {"VSINSTALLDIR": str(fake_vs), "ProgramFiles(x86)": str(pf86)}

        runner = _FakeRunner({"vswhere": (0, "D:\\RealVS\\2022\\Community\n", "")})
        out = []
        self.wiz.run_doctor(
            platform="windows", root=root, env=env, runner=runner,
            output=out.append, verify_module=verify_mod,
        )
        text = "\n".join(out)
        self.assertIn("[READY] Windows VS2022: VS2022 (D:\\RealVS\\2022\\Community)", text)
        self.assertNotIn("[FAIL] Windows VS2022", text)

        out2 = []
        self.wiz.run_doctor(
            platform="windows", root=root, env=env, runner=_FakeRunner({}),
            output=out2.append, verify_module=verify_mod,
        )
        text2 = "\n".join(out2)
        self.assertIn("[FAIL] Windows VS2022", text2)
        self.assertIn("基本结构", text2)
        self.assertIn("VSINSTALLDIR", text2)

    def test_doctor_ndk_version_and_partial_model_profiles(self):
        verify_mod = self._load_real_verify_module()
        ndk_warn = self.tmp_path / "ndk" / "27.0.12077973"
        (ndk_warn / "build" / "cmake").mkdir(parents=True)
        (ndk_warn / "build" / "cmake" / "android.toolchain.cmake").write_text("#\n", encoding="utf-8")
        (ndk_warn / "source.properties").write_text(
            "Pkg.Revision=27.0.12077973\n", encoding="utf-8"
        )
        check = self.wiz._check_android_ndk({"ANDROID_NDK_HOME": str(ndk_warn)})
        self.assertEqual(check.status, self.wiz.READY)
        self.assertIn("27.0.12077973", check.detail)
        self.assertIn("25.2.9519653", check.detail)
        self.assertIn("WARN", check.detail)

        sdk = self.tmp_path / "sdk_with_ndk"
        ndk_match = sdk / "ndk" / "25.2.9519653"
        (ndk_match / "build" / "cmake").mkdir(parents=True)
        (ndk_match / "build" / "cmake" / "android.toolchain.cmake").write_text("#\n", encoding="utf-8")
        (ndk_match / "source.properties").write_text(
            "Pkg.Revision=25.2.9519653\n", encoding="utf-8"
        )
        check2 = self.wiz._check_android_ndk({"ANDROID_HOME": str(sdk)})
        self.assertEqual(check2.status, self.wiz.READY)
        self.assertIn("25.2.9519653", check2.detail)
        self.assertNotIn("WARN", check2.detail)

        root = self.tmp_path / "partial_root"
        root.mkdir()
        self._write_model_profile_files(
            root,
            {
                "rk3288_light": {
                    "detector.param": "scrfd_face_detect_ncnn/scrfd_500m_kps-opt2.param",
                    "detector.bin": "scrfd_face_detect_ncnn/scrfd_500m_kps-opt2.bin",
                    "embedder.param": "arcface_int8_ncnn/arcface_int8.param",
                    "embedder.bin": "arcface_int8_ncnn/arcface_int8.bin",
                },
            },
        )
        out = []
        code = self.wiz.run_doctor(
            platform="windows", root=root, env={}, runner=_FakeRunner({}),
            output=out.append, verify_module=verify_mod,
        )
        text = "\n".join(out)
        self.assertEqual(code, 1, text)
        self.assertIn("[READY] 本地模型[rk3288_light]", text)
        self.assertIn("[MISSING] 本地模型[arm64_accuracy]", text)
        self.assertIn("部分就绪", text)
        self.assertIn("1/2", text)

    def test_doctor_linux_gcc13_branch(self):
        verify_mod = self._load_real_verify_module()
        root, env, runner = self._make_ready_doctor_fixture()
        runner.responses["gcc"] = (0, "gcc (Ubuntu 13.3.0-6ubuntu2~24.04) 13.3.0\n", "")
        out = []
        code = self.wiz.run_doctor(
            platform="linux", root=root, env=env, runner=runner,
            output=out.append, verify_module=verify_mod,
        )
        text = "\n".join(out)
        self.assertEqual(code, 0, text)
        self.assertIn("[READY] Linux GCC 13: GCC 13.3.0", text)
        self.assertNotIn("VS2022", text)

        old_gcc = self.wiz._check_compiler(
            "linux", {}, _FakeRunner({"gcc": (0, "gcc (Ubuntu 12.3.0-1ubuntu1~22.04) 12.3.0\n", "")})
        )
        self.assertEqual(old_gcc.status, self.wiz.FAIL)
        self.assertIn("需要 GCC 13", old_gcc.detail)

    def test_import_models_rejects_reserved_names_case_collisions_and_target_symlink_escape(self):
        verify_mod = self._load_real_verify_module(self.tmp_path)
        for index, (member, expected) in enumerate((
            ("CON.param", "保留名"),
            ("COM1.bin", "保留名"),
            ("bad:stream.param", "非法字符"),
        )):
            archive = self.tmp_path / f"reserved_{index}.zip"
            with zipfile.ZipFile(archive, "w") as zf:
                zf.writestr(member, b"x")
            out = []
            code, _ = self._import_call(
                archive, self.tmp_path / f"reserved_target_{index}",
                verify_mod=verify_mod, dry_run=True, output=out,
            )
            text = "\n".join(out)
            self.assertNotEqual(code, 0, f"{member}: {text}")
            self.assertIn(expected, text)

        case_archive = self.tmp_path / "case_collision.zip"
        with zipfile.ZipFile(case_archive, "w") as zf:
            zf.writestr("A.param", b"1")
            zf.writestr("a.param", b"2")
        out_case = []
        code_case, _ = self._import_call(
            case_archive, self.tmp_path / "case_target",
            verify_mod=verify_mod, dry_run=True, output=out_case,
        )
        text_case = "\n".join(out_case)
        self.assertNotEqual(code_case, 0, text_case)
        self.assertTrue("大小写" in text_case or "重复" in text_case, text_case)

        norm_archive = self.tmp_path / "normalized_duplicate.zip"
        with zipfile.ZipFile(norm_archive, "w") as zf:
            zf.writestr("models/x.param", b"1")
            zf.writestr("x.param", b"2")
        out_norm = []
        code_norm, _ = self._import_call(
            norm_archive, self.tmp_path / "norm_target",
            verify_mod=verify_mod, dry_run=True, output=out_norm,
        )
        text_norm = "\n".join(out_norm)
        self.assertNotEqual(code_norm, 0, text_norm)
        self.assertIn("重复", text_norm)

        tmp_root = self.tmp_path / "symlink_target_root"
        target = tmp_root / "models"
        target.mkdir(parents=True)
        outside = self.tmp_path / "outside_target"
        outside.mkdir()
        link = target / "escape"
        try:
            os.symlink(str(outside), str(link), target_is_directory=True)
        except (OSError, NotImplementedError) as exc:
            self.skipTest(f"symlink creation unavailable: {exc}")
        source = self.tmp_path / "symlink_source"
        (source / "escape").mkdir(parents=True)
        (source / "escape" / "evil.param").write_bytes(b"evil")
        out_symlink = []
        code_symlink, _ = self._import_call(
            source, target, root=tmp_root, verify_mod=verify_mod,
            dry_run=False, yes=True, output=out_symlink,
        )
        text_symlink = "\n".join(out_symlink)
        self.assertNotEqual(code_symlink, 0, text_symlink)
        self.assertTrue("符号链接" in text_symlink or "逃逸" in text_symlink, text_symlink)
        self.assertFalse((outside / "evil.param").exists())
        self.assertFalse((link / "evil.param").exists())

    def test_import_models_rejects_zip_symlink_and_tar_traversal_links_devices(self):
        verify_mod = self._load_real_verify_module(self.tmp_path)
        link_zip = self.tmp_path / "symlink.zip"
        with zipfile.ZipFile(link_zip, "w") as zf:
            info = zipfile.ZipInfo("link.param")
            info.external_attr = 0o120777 << 16
            zf.writestr(info, "/etc/passwd")
        out_zip = []
        code_zip, _ = self._import_call(
            link_zip, self.tmp_path / "link_zip_target",
            verify_mod=verify_mod, dry_run=True, output=out_zip,
        )
        text_zip = "\n".join(out_zip)
        self.assertNotEqual(code_zip, 0, text_zip)
        self.assertIn("符号链接", text_zip)

        traversal_tar = self.tmp_path / "traversal.tar"
        with tarfile.open(traversal_tar, "w") as tf:
            info = tarfile.TarInfo("../evil.param")
            data = b"evil"
            info.size = len(data)
            tf.addfile(info, io.BytesIO(data))
        out_tar = []
        code_tar, _ = self._import_call(
            traversal_tar, self.tmp_path / "tar_target",
            verify_mod=verify_mod, dry_run=True, output=out_tar,
        )
        text_tar = "\n".join(out_tar)
        self.assertNotEqual(code_tar, 0, text_tar)
        self.assertIn("路径穿越", text_tar)

        symlink_tar = self.tmp_path / "symlink.tar"
        with tarfile.open(symlink_tar, "w") as tf:
            info = tarfile.TarInfo("link.param")
            info.type = tarfile.SYMTYPE
            info.linkname = "/etc/passwd"
            tf.addfile(info)
        out_tar_link = []
        code_tar_link, _ = self._import_call(
            symlink_tar, self.tmp_path / "tar_link_target",
            verify_mod=verify_mod, dry_run=True, output=out_tar_link,
        )
        text_tar_link = "\n".join(out_tar_link)
        self.assertNotEqual(code_tar_link, 0, text_tar_link)
        self.assertIn("符号链接", text_tar_link)

        device_tar = self.tmp_path / "device.tar"
        with tarfile.open(device_tar, "w") as tf:
            info = tarfile.TarInfo("dev.param")
            info.type = tarfile.CHRTYPE
            info.devmajor = 1
            info.devminor = 3
            tf.addfile(info)
        out_tar_dev = []
        code_tar_dev, _ = self._import_call(
            device_tar, self.tmp_path / "tar_dev_target",
            verify_mod=verify_mod, dry_run=True, output=out_tar_dev,
        )
        text_tar_dev = "\n".join(out_tar_dev)
        self.assertNotEqual(code_tar_dev, 0, text_tar_dev)
        self.assertTrue("设备" in text_tar_dev or "符号链接" in text_tar_dev, text_tar_dev)


if __name__ == "__main__":
    unittest.main()
