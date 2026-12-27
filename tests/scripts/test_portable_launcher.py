"""P3-1: portable bundle unified launchers (Windows/Linux) and README templates regression."""

import os
from pathlib import Path
import http.server
import json
import re
import shutil
import socket
import subprocess
import tempfile
import threading
import unittest

ROOT = Path(__file__).resolve().parents[2]
PORTABLE_DIR = ROOT / "scripts" / "portable"
LAUNCHER_BAT = PORTABLE_DIR / "vf-launcher.bat"
LAUNCHER_SH = PORTABLE_DIR / "vf-launcher.sh"
README_PORTABLE = PORTABLE_DIR / "README-PORTABLE.txt"
MODELS_README = PORTABLE_DIR / "models_readme.txt"

LEGACY_SCRIPTS = ("start.bat", "start-system.bat", "check-health.bat")
MENU_MARKERS = ("[1]", "[2]", "[3]", "[4]", "[5]", "[6]")
WEIGHT_SUFFIXES = {
    ".onnx", ".pb", ".pbtxt", ".param", ".bin", ".caffemodel", ".tflite", ".pt", ".ncnn",
}

STUB_SERVICE = """#!/usr/bin/env bash
: > "$STUB_OUT.invoked"
: > "$STUB_OUT.argv"
for arg in "$@"; do
  printf '%s\\n' "$arg" >> "$STUB_OUT.argv"
done
if [ "${VF_SERVICE_HTTP_AUTH_TOKEN+x}" = "x" ]; then
  printf '%s' "$VF_SERVICE_HTTP_AUTH_TOKEN" > "$STUB_OUT.token"
else
  printf '__UNSET__' > "$STUB_OUT.token"
fi
exit 0
"""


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


def _decode_utf8(raw, label):
    try:
        return raw.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise AssertionError(f"{label} is not valid UTF-8: {exc}") from exc


def _bat_section(text, start_label, end_label):
    start = text.index(start_label) + len(start_label)
    end = text.index(end_label, start)
    return text[start:end]


class _TestHealthHandler(http.server.BaseHTTPRequestHandler):
    requested_paths = []
    fail_acceleration = False

    def do_GET(self):
        type(self).requested_paths.append(self.path)
        ok = self.path == "/api/v1/health"
        if self.path == "/api/v1/acceleration":
            ok = not type(self).fail_acceleration
        if ok:
            body = json.dumps({"path": self.path}).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        else:
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()

    def log_message(self, format, *args):
        pass


class PortableLauncherTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory(prefix="vf_launcher_test_")
        self.addCleanup(self._tmp.cleanup)
        self.tmp_path = Path(self._tmp.name)

    def _prepare_sh_package(self):
        self.assertTrue(LAUNCHER_SH.is_file(), "scripts/portable/vf-launcher.sh must exist")
        pkg = self.tmp_path / "pkg"
        pkg.mkdir()
        shutil.copyfile(LAUNCHER_SH, pkg / "vf-launcher.sh")
        (pkg / "vf-launcher.sh").chmod(0o755)
        service = pkg / "linux_local_service"
        service.write_bytes(STUB_SERVICE.encode("utf-8"))
        service.chmod(0o755)
        return pkg

    def _run_sh(self, pkg, args, stub_base=None, env_extra=None):
        bash = _find_git_bash()
        self.assertIsNotNone(bash, "Git Bash is required to execute vf-launcher.sh")
        if stub_base is None:
            stub_base = self.tmp_path / "stub"
        env = os.environ.copy()
        for key in (
            "VF_SERVICE_HTTP_AUTH_TOKEN",
            "RK_WCFR_HTTP_AUTH_TOKEN",
            "VF_SERVICE_DATA_DIR",
            "VF_SERVICE_CONFIG",
            "RK_WCFR_CONFIG",
        ):
            env.pop(key, None)
        if env_extra:
            env.update(env_extra)
        env["STUB_OUT"] = stub_base.as_posix()
        proc = subprocess.run(
            [bash, (pkg / "vf-launcher.sh").as_posix(), *args],
            cwd=str(pkg),
            env=env,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=30,
        )
        out = proc.stdout.decode("utf-8", errors="replace")
        err = proc.stderr.decode("utf-8", errors="replace")
        return proc.returncode, out, err, stub_base

    @staticmethod
    def _stub_invoked(stub_base):
        return Path(str(stub_base) + ".invoked").exists()

    @staticmethod
    def _stub_argv(stub_base):
        return Path(str(stub_base) + ".argv").read_text(encoding="utf-8").splitlines()

    @staticmethod
    def _stub_token(stub_base):
        return Path(str(stub_base) + ".token").read_text(encoding="utf-8")

    def _run_bat(self, pkg, args, env=None, input_bytes=None):
        bat_path = pkg / "vf-launcher.bat"
        kwargs = {}
        if input_bytes is None:
            kwargs["stdin"] = subprocess.DEVNULL
        else:
            kwargs["input"] = input_bytes
        proc = subprocess.run(
            ["cmd", "/d", "/c", str(bat_path), *args],
            cwd=str(pkg),
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=30,
            **kwargs,
        )
        output = proc.stdout.decode("utf-8", errors="replace") + proc.stderr.decode("utf-8", errors="replace")
        return proc.returncode, output

    def test_launcher_sh_lan_subcommand_fails_closed_without_token(self):
        pkg = self._prepare_sh_package()
        cases = (["lan"], ["lan", "--token"], ["lan", "--token", ""])
        for index, args in enumerate(cases):
            with self.subTest(args=args):
                stub_base = self.tmp_path / f"lan_fail_{index}"
                code, out, err, _ = self._run_sh(pkg, args, stub_base=stub_base)
                self.assertNotEqual(code, 0, "lan without token must exit non-zero")
                self.assertFalse(
                    self._stub_invoked(stub_base),
                    "service stub must not be started when lan token is missing",
                )
                self.assertIn("Token", out + err, "fail-closed message should mention Token")

    def test_launcher_sh_forwards_portable_and_extra_args_to_service_stub(self):
        pkg = self._prepare_sh_package()
        code, out, err, stub_base = self._run_sh(pkg, ["portable", "--port", "18080"])
        self.assertEqual(code, 0, f"portable failed: code={code} out={ascii(out)} err={ascii(err)}")
        self.assertTrue(self._stub_invoked(stub_base), "service stub was not invoked")
        self.assertEqual(
            self._stub_argv(stub_base),
            ["--portable", "--port", "18080"],
            "portable must forward --portable and extra args verbatim",
        )

    def test_launcher_sh_system_subcommand_does_not_force_portable(self):
        pkg = self._prepare_sh_package()
        code, out, err, stub_base = self._run_sh(pkg, ["system", "--port", "18081"])
        self.assertEqual(code, 0, f"system failed: code={code} out={ascii(out)} err={ascii(err)}")
        self.assertEqual(
            self._stub_argv(stub_base),
            ["--port", "18081"],
            "system must forward extra args without --portable",
        )

    def test_launcher_sh_lan_token_env_only_and_not_echoed(self):
        pkg = self._prepare_sh_package()
        token = "Test-Launcher-Token-9f3c"
        code, out, err, stub_base = self._run_sh(
            pkg, ["lan", "--token", token, "--port", "18090"], stub_base=self.tmp_path / "lan_cli"
        )
        self.assertEqual(code, 0, f"lan with token failed: code={code} err={ascii(err)}")
        self.assertEqual(
            self._stub_argv(stub_base),
            ["--portable", "--host", "0.0.0.0", "--port", "18090"],
            "lan must launch portable on 0.0.0.0 and drop --token from argv",
        )
        self.assertEqual(self._stub_token(stub_base), token, "token must be passed via env var")
        self.assertNotIn(token, out, "token must not be echoed to stdout")
        self.assertNotIn(token, err, "token must not be echoed to stderr")
        self.assertIn("18090", out, "lan hint should reflect the actual --port value")

        code, out, err, stub_base = self._run_sh(
            pkg,
            ["lan", "--port", "18091"],
            stub_base=self.tmp_path / "lan_env",
            env_extra={"VF_SERVICE_HTTP_AUTH_TOKEN": token},
        )
        self.assertEqual(code, 0, f"lan with env token failed: code={code} err={ascii(err)}")
        self.assertEqual(
            self._stub_argv(stub_base),
            ["--portable", "--host", "0.0.0.0", "--port", "18091"],
        )
        self.assertEqual(self._stub_token(stub_base), token)
        self.assertNotIn(token, out)
        self.assertNotIn(token, err)
        self.assertIn("18091", out, "lan hint should reflect the actual --port value")

    def test_launcher_sh_syntax_and_line_endings(self):
        self.assertTrue(LAUNCHER_SH.is_file(), "scripts/portable/vf-launcher.sh must exist")
        raw = LAUNCHER_SH.read_bytes()
        text = _decode_utf8(raw, "vf-launcher.sh")
        self.assertNotIn(b"\r", raw, "vf-launcher.sh must use LF line endings")
        self.assertTrue(raw.endswith(b"\n"), "vf-launcher.sh must end with a newline")
        self.assertTrue(text.startswith("#!/usr/bin/env bash"), "vf-launcher.sh must start with bash shebang")
        for marker in (
            "DEFAULT_PORT=8080",
            "linux_local_service",
            "portable",
            "system",
            "lan",
            "health",
            "VF_SERVICE_HTTP_AUTH_TOKEN",
            "/api/v1/health",
            "/api/v1/acceleration",
            "xdg-open",
            "assistant_pair_nodes.py",
            "assistant_adb_ops.py",
        ):
            self.assertIn(marker, text, f"vf-launcher.sh missing marker: {marker}")
        for menu_marker in MENU_MARKERS:
            self.assertIn(menu_marker, text, f"vf-launcher.sh missing menu entry: {menu_marker}")
        for sub in ("portable", "system", "lan", "health"):
            self.assertIn(f"{sub})", text, f"vf-launcher.sh missing subcommand dispatch: {sub}")
        self.assertNotIn("LOCALAPPDATA", text.upper(), "vf-launcher.sh must not touch LOCALAPPDATA")
        for legacy in LEGACY_SCRIPTS:
            self.assertNotIn(legacy, text, f"vf-launcher.sh must not reference legacy script: {legacy}")
            self.assertFalse((PORTABLE_DIR / legacy).exists(), f"legacy script must not exist: {legacy}")

        bash = _find_git_bash()
        self.assertIsNotNone(bash, "Git Bash is required for bash -n syntax check")
        proc = subprocess.run(
            [bash, "-n", LAUNCHER_SH.as_posix()],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=30,
        )
        self.assertEqual(
            proc.returncode,
            0,
            "bash -n failed: " + ascii(proc.stderr.decode("utf-8", errors="replace")),
        )
        if os.name != "nt":
            self.assertTrue(os.access(LAUNCHER_SH, os.X_OK), "vf-launcher.sh should be executable")

    def test_launcher_sh_interactive_menu_lists_six_options(self):
        pkg = self._prepare_sh_package()
        code, out, err, _ = self._run_sh(pkg, [])
        self.assertEqual(code, 0, f"menu without input failed: code={code} err={ascii(err)}")
        for menu_marker in MENU_MARKERS:
            self.assertIn(menu_marker, out, f"menu missing entry: {menu_marker}")

    def test_launcher_sh_health_probes_health_and_acceleration(self):
        pkg = self._prepare_sh_package()
        _TestHealthHandler.requested_paths = []
        _TestHealthHandler.fail_acceleration = False
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), _TestHealthHandler)
        port = server.server_address[1]
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            code, out, err, _ = self._run_sh(pkg, ["health", str(port)])
            self.assertEqual(code, 0, f"health failed: code={code} err={ascii(err)}")
            self.assertEqual(
                _TestHealthHandler.requested_paths,
                ["/api/v1/health", "/api/v1/acceleration"],
                "health must probe both health and acceleration endpoints",
            )
            self.assertIn("/api/v1/health", out)
            self.assertIn("/api/v1/acceleration", out)

            _TestHealthHandler.requested_paths = []
            code, out, err, _ = self._run_sh(pkg, ["health", "--port", str(port)])
            self.assertEqual(code, 0, f"health --port failed: code={code} err={ascii(err)}")
            self.assertEqual(
                _TestHealthHandler.requested_paths,
                ["/api/v1/health", "/api/v1/acceleration"],
            )

            _TestHealthHandler.requested_paths = []
            _TestHealthHandler.fail_acceleration = True
            code, out, err, _ = self._run_sh(pkg, ["health", str(port)])
            self.assertNotEqual(code, 0, "health must fail when acceleration endpoint fails")
            self.assertEqual(
                _TestHealthHandler.requested_paths,
                ["/api/v1/health", "/api/v1/acceleration"],
            )
        finally:
            server.shutdown()
            thread.join(timeout=5)
            server.server_close()

        for bad_args in (
            ["health", "abc"],
            ["health", "70000"],
            ["health", "--port"],
            ["health", "8080", "extra"],
        ):
            with self.subTest(args=bad_args):
                code, out, err, _ = self._run_sh(pkg, bad_args)
                self.assertEqual(code, 2, f"invalid health args must exit 2: {bad_args!r}")

        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
            sock.bind(("127.0.0.1", 0))
            closed_port = sock.getsockname()[1]
        code, out, err, _ = self._run_sh(pkg, ["health", str(closed_port)])
        self.assertNotEqual(code, 0, "health against a closed port must fail")

    def test_launcher_bat_utf8_crlf_chcp65001_and_menu_entries(self):
        self.assertTrue(LAUNCHER_BAT.is_file(), "scripts/portable/vf-launcher.bat must exist")
        raw = LAUNCHER_BAT.read_bytes()
        text = _decode_utf8(raw, "vf-launcher.bat")
        self.assertTrue(raw.endswith(b"\r\n"), "vf-launcher.bat must end with CRLF")
        parts = raw.split(b"\r\n")
        self.assertEqual(parts[-1], b"", "vf-launcher.bat must end with CRLF")
        for index, part in enumerate(parts[:-1]):
            self.assertNotIn(b"\n", part, f"bare LF on line {index + 1}")
            self.assertNotIn(b"\r", part, f"stray CR on line {index + 1}")
        lines = text.split("\r\n")
        self.assertEqual(lines[0].strip().lower(), "@echo off", "first line must be @echo off")
        self.assertTrue(
            any("chcp 65001" in line.lower() for line in lines[:5]),
            "chcp 65001 must appear in the launcher header",
        )
        for menu_marker in MENU_MARKERS:
            self.assertIn(menu_marker, text, f"vf-launcher.bat missing menu entry: {menu_marker}")
        for marker in (
            "vf_service_guard.exe",
            "%~dp0",
            "--portable --data-dir",
            "--host 0.0.0.0",
            "VF_SERVICE_HTTP_AUTH_TOKEN",
            "--token",
            "/api/v1/health",
            "/api/v1/acceleration",
            "assistant_pair_nodes.py",
            "assistant_adb_ops.py",
        ):
            self.assertIn(marker, text, f"vf-launcher.bat missing marker: {marker}")
        for exact_line in (
            'set "DEFAULT_PORT=8080"',
            'start "vf_service_guard" /min "%GUARD%" --portable --data-dir "%DATA_DIR%" -- --portable',
            '"%GUARD%" --portable --data-dir "%DATA_DIR%" -- --portable %EXTRA%',
            '"%GUARD%" --portable --data-dir "%DATA_DIR%" -- --portable --host 0.0.0.0 %EXTRA%',
            '"%GUARD%" -- %EXTRA%',
            'set "VF_SERVICE_HTTP_AUTH_TOKEN=%TOKEN%"',
        ):
            self.assertIn(exact_line, lines, f"vf-launcher.bat missing exact template line: {exact_line}")
        self.assertNotIn("APPDATA", text.upper(), "vf-launcher.bat must not touch host profile dirs")
        self.assertNotIn("LOCALAPPDATA", text.upper(), "vf-launcher.bat must not touch LOCALAPPDATA")
        for sub in ("portable", "system", "lan", "health"):
            dispatch = f'if /I "%SUBCMD%"=="{sub}" goto CMD_{sub.upper()}'
            self.assertIn(dispatch, text, f"vf-launcher.bat missing subcommand dispatch: {sub}")
        for line in lines:
            if line.startswith(":"):
                self.assertRegex(line, r"^:[A-Za-z0-9_]+$", "batch label must be ASCII English")
        lan_section = _bat_section(text, ":CMD_LAN", ":LAN_MISSING_TOKEN")
        self.assertIn(
            "if defined TOKEN_ARG_INVALID goto LAN_TOKEN_ARG_INVALID",
            lan_section,
            "lan subcommand must reject missing --token value before env fallback",
        )
        self.assertIn(
            "if not defined TOKEN goto LAN_MISSING_TOKEN",
            lan_section,
            "lan subcommand must reject missing token via fail-closed branch",
        )
        self.assertIn("call :REQUIRE_GUARD", lan_section)
        self.assertLess(
            lan_section.index("if not defined TOKEN goto LAN_MISSING_TOKEN"),
            lan_section.index("call :REQUIRE_GUARD"),
            "missing token check must run before REQUIRE_GUARD",
        )
        missing_section = text.split(":LAN_MISSING_TOKEN", 1)[1].splitlines()[:5]
        self.assertTrue(
            any(re.match(r"^exit /b [1-9]\d*\s*$", line) for line in missing_section),
            "LAN_MISSING_TOKEN branch must exit with a non-zero code",
        )
        invalid_section = text.split(":LAN_TOKEN_ARG_INVALID", 1)[1].splitlines()[:4]
        self.assertTrue(
            any(re.match(r"^exit /b [1-9]\d*\s*$", line) for line in invalid_section),
            "LAN_TOKEN_ARG_INVALID branch must exit with a non-zero code",
        )
        menu_3_section = _bat_section(text, ":MENU_3", ":MENU_4")
        self.assertIn("setlocal", menu_3_section, "menu [3] must isolate token environment changes")
        self.assertIn("endlocal", menu_3_section, "menu [3] must restore environment after lan exits")
        self.assertLess(menu_3_section.index("setlocal"), menu_3_section.index("set /p"))
        self.assertLess(menu_3_section.index("call :CMD_LAN"), menu_3_section.index("endlocal"))
        self.assertIsNone(
            re.search(r"(?im)^\s*echo[^\r\n]*(%TOKEN%|%CLI_TOKEN%|%VF_SERVICE_HTTP_AUTH_TOKEN%)", text),
            "vf-launcher.bat must not echo token",
        )
        self.assertIsNone(
            re.search(r"(?im)^\s*echo[^\r\n]*(%SUBCMD%|%TOOL_CHOICE%|%CHOICE%)", text),
            "vf-launcher.bat must not echo untrusted raw input",
        )
        for legacy in LEGACY_SCRIPTS:
            self.assertFalse((PORTABLE_DIR / legacy).exists(), f"legacy script must not exist: {legacy}")
            self.assertNotIn(legacy, text, f"vf-launcher.bat must not reference legacy script: {legacy}")

    def test_gitattributes_protects_portable_bat_crlf(self):
        git = shutil.which("git")
        if not git or not (ROOT / ".git").exists():
            self.skipTest("git repository metadata is unavailable")
        proc = subprocess.run(
            [git, "check-attr", "-a", "--", "scripts/portable/vf-launcher.bat"],
            cwd=str(ROOT),
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=30,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", errors="replace"))
        out = proc.stdout.decode("utf-8", errors="replace")
        self.assertIn("text: set", out, "vf-launcher.bat must be treated as text by git")
        self.assertIn("eol: crlf", out, "vf-launcher.bat must be checked out with CRLF")
        for rel, expected in (
            ("scripts/build_android.bat", "eol: crlf"),
            ("scripts/verify_opencv_host.bat", "eol: crlf"),
            ("scripts/bench_camera_adb.sh", "eol: lf"),
            ("scripts/assistant_pair_nodes.py", "eol: lf"),
        ):
            with self.subTest(path=rel):
                check = subprocess.run(
                    [git, "check-attr", "eol", "--", rel],
                    cwd=str(ROOT),
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    timeout=30,
                )
                self.assertEqual(check.returncode, 0)
                self.assertIn(expected, check.stdout.decode("utf-8", errors="replace"))

    @unittest.skipUnless(os.name == "nt", "cmd.exe is only available on Windows")
    def test_launcher_bat_lan_fails_closed_on_windows(self):
        self.assertTrue(LAUNCHER_BAT.is_file(), "scripts/portable/vf-launcher.bat must exist")
        pkg = self.tmp_path / "pkg_bat"
        pkg.mkdir()
        shutil.copyfile(LAUNCHER_BAT, pkg / "vf-launcher.bat")
        env = os.environ.copy()
        for key in ("VF_SERVICE_HTTP_AUTH_TOKEN", "RK_WCFR_HTTP_AUTH_TOKEN"):
            env.pop(key, None)

        code, output = self._run_bat(pkg, ["lan"], env=env)
        self.assertEqual(code, 2, "vf-launcher.bat lan without token must fail closed with rc=2")
        self.assertIn("Token", output, "fail-closed message should mention Token")
        self.assertNotIn("not recognized", output.lower(), "batch launcher must actually execute")
        self.assertNotIn("vf_service_guard.exe", output, "missing token must fail before touching guard")

        token = "TESTTOKENVALUE123"
        code, output = self._run_bat(pkg, ["lan", "--token", token], env=env)
        self.assertEqual(code, 1, "lan with token must fail with rc=1 when guard is missing")
        self.assertIn("vf_service_guard.exe", output, "missing guard message expected")
        self.assertNotIn(token, output, "vf-launcher.bat must not echo token")

        env_token = "ENVTOKENVALUE456"
        env_with_token = env.copy()
        env_with_token["VF_SERVICE_HTTP_AUTH_TOKEN"] = env_token
        code, output = self._run_bat(pkg, ["lan"], env=env_with_token)
        self.assertEqual(code, 1, "lan with env token must fail with rc=1 when guard is missing")
        self.assertIn("vf_service_guard.exe", output, "env token path should reach guard check")
        self.assertNotIn(env_token, output, "vf-launcher.bat must not echo env token")

        for args in (["lan", "--token"], ["lan", "--token="]):
            with self.subTest(args=args):
                code, output = self._run_bat(pkg, args, env=env_with_token)
                self.assertEqual(code, 2, "--token without value must fail closed even when env token is set")
                self.assertIn("Token", output)
                self.assertNotIn("vf_service_guard.exe", output, "invalid --token must not reach guard")
                self.assertNotIn(env_token, output, "vf-launcher.bat must not echo env token")

        code, output = self._run_bat(pkg, [], env=env, input_bytes=b"0\r\n")
        self.assertEqual(code, 0, "interactive menu exit 0 should succeed")
        for menu_marker in MENU_MARKERS:
            self.assertIn(menu_marker, output, f"menu missing entry: {menu_marker}")

    def test_readme_portable_and_models_templates_cover_distribution_warning(self):
        self.assertTrue(README_PORTABLE.is_file(), "scripts/portable/README-PORTABLE.txt must exist")
        self.assertTrue(MODELS_README.is_file(), "scripts/portable/models_readme.txt must exist")
        readme = _decode_utf8(README_PORTABLE.read_bytes(), "README-PORTABLE.txt")
        self.assertTrue("data/ 目录不允许外泄" in readme, "README must forbid leaking data/")
        self.assertTrue("切勿连同" in readme, "README must warn against distributing data/")
        self.assertTrue("DPAPI" in readme, "README must explain DPAPI binding")
        self.assertTrue("vf-launcher.bat" in readme and "vf-launcher.sh" in readme, "README must document both launchers")
        for sub in ("portable", "system", "lan", "health"):
            self.assertIn(sub, readme, f"README must document subcommand: {sub}")

        models = _decode_utf8(MODELS_README.read_bytes(), "models_readme.txt")
        self.assertTrue("models/" in models, "models README must point to models/")
        for name in ("arcface_w600k_r50.onnx", "opencv_face_detector_uint8.pb", "opencv_face_detector.pbtxt"):
            self.assertTrue(name in models, f"models README should mention {name}")
        self.assertTrue("不随包分发" in models, "models README must state weights are not shipped")

        self.assertTrue(PORTABLE_DIR.is_dir(), "scripts/portable must exist")
        for path in PORTABLE_DIR.rglob("*"):
            if path.is_file():
                self.assertNotIn(
                    path.suffix.lower(),
                    WEIGHT_SUFFIXES,
                    "template directory must not contain model weight files",
                )


if __name__ == "__main__":
    unittest.main()
