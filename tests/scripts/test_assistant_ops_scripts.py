"""A2-4：三节点离线配对脚本与 ADB :5555 前置检查/逃生运维脚本行为回归。"""

import base64
import contextlib
import getpass
import hashlib
import importlib
import io
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import sys
import tempfile
import types
import unittest
from unittest import mock
from xml.etree import ElementTree

ROOT = Path(__file__).resolve().parents[2]
SCRIPTS = ROOT / "scripts"
if str(SCRIPTS) not in sys.path:
    sys.path.insert(0, str(SCRIPTS))

import assistant_pair_nodes  # noqa: E402
import assistant_adb_ops  # noqa: E402

PIN_PATTERN = re.compile(r"[A-Z2-9]{4}(?:-[A-Z2-9]{4}){3}")


def _result(returncode=0, stdout="", stderr=""):
    return types.SimpleNamespace(returncode=returncode, stdout=stdout, stderr=stderr)


class FakeRunner:
    def __init__(self, handler):
        self.calls = []
        self._handler = handler

    def __call__(self, argv):
        self.calls.append(list(argv))
        return self._handler(list(argv))

    def joined_calls(self):
        return [" ".join(c) for c in self.calls]


class PairNodesScriptTests(unittest.TestCase):
    def test_pair_nodes_generates_distinct_psks_and_valid_emergency_pin_kdf(self):
        with tempfile.TemporaryDirectory() as td:
            out_dir = Path(td)
            proc = subprocess.run(
                [sys.executable, str(SCRIPTS / "assistant_pair_nodes.py"), "--out-dir", str(out_dir)],
                capture_output=True, timeout=60,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
            stdout = proc.stdout.decode("utf-8", "replace")
            match = PIN_PATTERN.search(stdout)
            self.assertIsNotNone(match, f"标准输出应一次性展示保底 PIN: {stdout}")
            emergency_pin = match.group(0)
            self.assertIn("离线", stdout)
            self.assertTrue(("抄录" in stdout) or ("保管" in stdout))

            laptop_path = out_dir / "laptop_assistant_pairing.json"
            node_a_path = out_dir / "node_a_import.json"
            node_b_path = out_dir / "node_b_import.json"
            for path in (laptop_path, node_a_path, node_b_path):
                self.assertTrue(path.is_file(), f"缺少输出文件 {path}")
                self.assertNotIn(emergency_pin, path.read_text(encoding="utf-8"))
                if os.name != "nt":
                    self.assertEqual(stat.S_IMODE(path.stat().st_mode), 0o600)

            laptop = json.loads(laptop_path.read_text(encoding="utf-8"))
            node_a = json.loads(node_a_path.read_text(encoding="utf-8"))
            node_b = json.loads(node_b_path.read_text(encoding="utf-8"))

            psks = laptop["psk"]
            self.assertEqual(set(psks.keys()), {"laptop-node_a", "laptop-node_b", "node_a-node_b"})
            decoded = {}
            for name, value in psks.items():
                raw = base64.b64decode(value)
                self.assertEqual(len(raw), 32, name)
                decoded[name] = raw
            self.assertEqual(len(set(decoded.values())), 3, "三对 PSK 必须两两不同")

            # 设备导入包只携带与本机相关的两对 PSK，并与笔记本配置一致。
            self.assertEqual(node_a["node_id"], "node_a")
            self.assertEqual(base64.b64decode(node_a["peerPsks"]["laptop"]), decoded["laptop-node_a"])
            self.assertEqual(base64.b64decode(node_a["peerPsks"]["node_b"]), decoded["node_a-node_b"])
            self.assertEqual(node_b["node_id"], "node_b")
            self.assertEqual(base64.b64decode(node_b["peerPsks"]["laptop"]), decoded["laptop-node_b"])
            self.assertEqual(base64.b64decode(node_b["peerPsks"]["node_a"]), decoded["node_a-node_b"])

            # 保底 PIN KDF 信封：210,000 轮 PBKDF2-HMAC-SHA256 且与明文一致；三份文件一致。
            for doc in (laptop, node_a, node_b):
                envelope = doc["emergencyPin"]
                self.assertEqual(envelope["version"], 1)
                self.assertEqual(envelope["kdf"], "pbkdf2-hmac-sha256")
                self.assertEqual(envelope["iterations"], 210000)
                self.assertTrue(envelope["isEmergency"])
                salt = base64.b64decode(envelope["saltB64"])
                digest = base64.b64decode(envelope["hashB64"])
                self.assertEqual(len(salt), 16)
                self.assertEqual(len(digest), 32)
                recomputed = hashlib.pbkdf2_hmac(
                    "sha256", emergency_pin.encode("utf-8"), salt, 210000, dklen=32
                )
                self.assertEqual(recomputed, digest)
                self.assertEqual(envelope, laptop["emergencyPin"])

            # 默认拒绝覆盖既有配对文件（避免误轮换导致设备失联）。
            second = subprocess.run(
                [sys.executable, str(SCRIPTS / "assistant_pair_nodes.py"), "--out-dir", str(out_dir)],
                capture_output=True, timeout=60,
            )
            self.assertNotEqual(second.returncode, 0)

    def test_pair_nodes_force_replaces_atomically_and_invokes_icacls_on_windows(self):
        artifacts = {
            "laptop_assistant_pairing.json": {"k": "new-laptop"},
            "node_a_import.json": {"k": "new-a"},
            "node_b_import.json": {"k": "new-b"},
        }
        username = os.environ.get("USERNAME") or getpass.getuser()
        with tempfile.TemporaryDirectory() as td:
            out_dir = Path(td)
            for name in artifacts:
                (out_dir / name).write_text('{"old": true}\n', encoding="utf-8")

            icacls_calls = []

            def fake_run(argv, *args, **kwargs):
                icacls_calls.append(list(argv))
                return types.SimpleNamespace(returncode=0, stdout="", stderr="")

            with mock.patch.object(assistant_pair_nodes, "_is_windows", return_value=True), \
                    mock.patch.object(assistant_pair_nodes.subprocess, "run", side_effect=fake_run):
                written = assistant_pair_nodes.write_artifacts(out_dir, artifacts, force=True)

            self.assertEqual([p.name for p in written], list(artifacts))
            for name, payload in artifacts.items():
                self.assertEqual(json.loads((out_dir / name).read_text(encoding="utf-8")), payload)
            self.assertEqual(len(icacls_calls), len(artifacts), "每个生成文件都应调用 icacls 收紧 ACL")
            for call in icacls_calls:
                self.assertEqual(Path(call[0]).name.lower(), "icacls")
                self.assertIn("/inheritance:r", call)
                self.assertIn("/grant:r", call)
                self.assertIn(f"{username}:F", call)
                self.assertEqual(Path(call[1]).resolve().parent, out_dir.resolve())
            self.assertEqual(list(out_dir.glob(".pairing-*.tmp")), [], "不得残留临时文件")
            self.assertEqual({p.name for p in out_dir.iterdir()}, set(artifacts))

            # icacls 异常中断：原目标文件必须全部保持原样，且临时文件清理干净。
            for name in artifacts:
                (out_dir / name).write_text('{"old": true}\n', encoding="utf-8")
            attempts = []

            def failing_run(argv, *args, **kwargs):
                attempts.append(list(argv))
                if len(attempts) == 2:
                    return types.SimpleNamespace(returncode=1, stdout="", stderr="access denied")
                return types.SimpleNamespace(returncode=0, stdout="", stderr="")

            with mock.patch.object(assistant_pair_nodes, "_is_windows", return_value=True), \
                    mock.patch.object(assistant_pair_nodes.subprocess, "run", side_effect=failing_run):
                with self.assertRaises(RuntimeError):
                    assistant_pair_nodes.write_artifacts(out_dir, artifacts, force=True)

            for name in artifacts:
                self.assertEqual(
                    json.loads((out_dir / name).read_text(encoding="utf-8")),
                    {"old": True},
                    f"ACL 阶段失败不得改动原文件 {name}",
                )
            self.assertEqual(list(out_dir.glob(".pairing-*.tmp")), [], "异常路径不得残留临时文件")


class AdbOpsScriptTests(unittest.TestCase):
    def test_provision_fails_closed_when_adb_tcp_5555_disabled(self):
        runner = FakeRunner(lambda argv: _result(0, "0\n") if "getprop" in argv else _result(0))
        with self.assertRaises(assistant_adb_ops.AdbPrecheckError):
            assistant_adb_ops.verify_adb_tcp_5555(runner, "fixture-serial")
        with self.assertRaises(assistant_adb_ops.AdbPrecheckError):
            assistant_adb_ops.provision_device_owner(runner, "fixture-serial")
        for call in runner.joined_calls():
            self.assertNotIn("dpm", call, "前置检查失败后不得执行任何变更命令")
            self.assertNotIn("accessibility", call, "前置检查失败后不得开通无障碍")
            self.assertNotIn("device_owner", call)

        # 端口可达性失败同样 fail-closed。
        runner_ok_prop = FakeRunner(lambda argv: _result(0, "5555\n") if "getprop" in argv else _result(0))
        with self.assertRaises(assistant_adb_ops.AdbPrecheckError):
            assistant_adb_ops.provision_device_owner(
                runner_ok_prop, "192.168.5.2:5555", tcp_probe=lambda host, port: False
            )
        self.assertFalse(any("dpm" in c for c in runner_ok_prop.joined_calls()))

        # 正向路径：getprop=5555 → TCP 探测成功 → 依次执行 dpm 与无障碍白名单命令。
        probed = []
        runner_ok = FakeRunner(lambda argv: _result(0, "5555\n") if "getprop" in argv else _result(0))
        assistant_adb_ops.provision_device_owner(
            runner_ok, "192.168.5.2:5555",
            tcp_probe=lambda host, port: (probed.append((host, port)) or True),
        )
        self.assertEqual(probed, [("192.168.5.2", 5555)])
        calls = runner_ok.joined_calls()
        getprop_idx = next(i for i, c in enumerate(calls) if "getprop" in c)
        dpm_idx = next(i for i, c in enumerate(calls) if "dpm set-device-owner" in c)
        a11y_idx = next(
            i for i, c in enumerate(calls)
            if "settings put secure enabled_accessibility_services" in c
        )
        self.assertLess(getprop_idx, dpm_idx)
        self.assertLess(dpm_idx, a11y_idx)
        self.assertIn(assistant_adb_ops.DEVICE_ADMIN_COMPONENT, calls[dpm_idx])
        self.assertIn(assistant_adb_ops.ACCESSIBILITY_COMPONENT, calls[a11y_idx])

    def test_accessibility_component_matches_android_manifest(self):
        manifest = ROOT / "app" / "src" / "main" / "AndroidManifest.xml"
        ns = "{http://schemas.android.com/apk/res/android}"
        root = ElementTree.parse(manifest).getroot()
        package = root.get("package")
        self.assertTrue(package, "AndroidManifest 根节点必须声明 package")
        services = []
        for service in root.findall(".//service"):
            if service.get(ns + "permission") != "android.permission.BIND_ACCESSIBILITY_SERVICE":
                continue
            actions = [
                action.get(ns + "name")
                for action in service.findall("intent-filter/action")
            ]
            if "android.accessibilityservice.AccessibilityService" in actions:
                services.append(service.get(ns + "name"))
        self.assertEqual(len(services), 1, f"应恰有一个无障碍服务声明: {services}")
        name = services[0]
        if name.startswith(package + "."):
            component = package + "/" + name[len(package) + 1:]
        else:
            component = package + "/" + name
        self.assertEqual(
            component,
            "com.example.rk3288_opencv/.assistant.lock.AssistantLockAccessibilityService",
        )
        self.assertEqual(assistant_adb_ops.ACCESSIBILITY_COMPONENT, component)

    def test_provision_appends_accessibility_service_without_overwriting_existing(self):
        state = {"value": "com.other/.Svc"}

        def handler(argv):
            if "getprop" in argv:
                return _result(0, "5555\n")
            if "enabled_accessibility_services" in argv and "get" in argv:
                return _result(0, state["value"] + "\n")
            if "enabled_accessibility_services" in argv and "put" in argv:
                idx = argv.index("enabled_accessibility_services")
                state["value"] = argv[idx + 1]
                return _result(0)
            return _result(0)

        def put_values(r):
            values = []
            for call in r.calls:
                if "put" in call and "enabled_accessibility_services" in call:
                    values.append(call[call.index("enabled_accessibility_services") + 1])
            return values

        expected = "com.other/.Svc:" + assistant_adb_ops.ACCESSIBILITY_COMPONENT

        def quiet_provision(r):
            with contextlib.redirect_stdout(io.StringIO()):
                assistant_adb_ops.provision_device_owner(
                    r, "192.168.5.2:5555", tcp_probe=lambda host, port: True
                )

        runner = FakeRunner(handler)
        quiet_provision(runner)
        self.assertEqual(put_values(runner), [expected])
        joined = runner.joined_calls()
        get_idx = next(
            i for i, c in enumerate(joined)
            if "settings get secure enabled_accessibility_services" in c
        )
        put_idx = next(
            i for i, c in enumerate(joined)
            if "settings put secure enabled_accessibility_services" in c
        )
        self.assertLess(get_idx, put_idx, "必须先读取既有无障碍服务集合再写入合并值")

        # 重复执行：设备已有合并值，不得产生重复组件。
        runner2 = FakeRunner(handler)
        quiet_provision(runner2)
        self.assertEqual(put_values(runner2), [expected])

        # 空值 / "null" / "None" 视为无既有服务。
        for raw in ("", "null", "None"):
            state["value"] = raw
            r = FakeRunner(handler)
            quiet_provision(r)
            self.assertEqual(put_values(r), [assistant_adb_ops.ACCESSIBILITY_COMPONENT])

        # 读取既有列表失败必须 fail-closed：不得写入覆盖。
        def failing_get(argv):
            if "getprop" in argv:
                return _result(0, "5555\n")
            if "enabled_accessibility_services" in argv and "get" in argv:
                return _result(1, "", "denied")
            return _result(0)

        runner_fail = FakeRunner(failing_get)
        with self.assertRaises(assistant_adb_ops.AdbOpsError):
            quiet_provision(runner_fail)
        self.assertFalse(
            any("put" in c and "enabled_accessibility_services" in c for c in runner_fail.calls),
            "读取既有无障碍列表失败时不得执行 put 覆盖",
        )

    def test_emergency_unlock_writes_escape_marker_and_clears_lock(self):
        runner = FakeRunner(lambda argv: _result(0))
        assistant_adb_ops.emergency_unlock(runner, "fixture-serial")
        calls = runner.joined_calls()
        marker_idx = next(i for i, c in enumerate(calls) if "/data/local/tmp/vf_assistant_escape" in c)
        broadcast_idx = next(i for i, c in enumerate(calls) if "am broadcast" in c)
        self.assertLess(marker_idx, broadcast_idx, "必须先写逃生标记再广播退出 Kiosk")
        self.assertIn(assistant_adb_ops.EXIT_KIOSK_ACTION, calls[broadcast_idx])
        self.assertTrue(all("fixture-serial" in c for c in calls))

        # 写标记失败：不得继续广播，直接抛错。
        def failing_marker(argv):
            if "/data/local/tmp/vf_assistant_escape" in " ".join(argv):
                return _result(1, "", "permission denied")
            return _result(0)

        failing = FakeRunner(failing_marker)
        with self.assertRaises(assistant_adb_ops.AdbOpsError):
            assistant_adb_ops.emergency_unlock(failing, "fixture-serial")
        self.assertFalse(any("am broadcast" in c for c in failing.joined_calls()))

    def test_import_node_config_never_logs_secrets_and_cleans_temp_file(self):
        """W4-3：import-node-config 成功/失败路径都清理设备临时文件，且输出零密钥泄露。"""
        psk_laptop = base64.b64encode(bytes(range(32))).decode("ascii")
        psk_peer = base64.b64encode(bytes(range(32, 64))).decode("ascii")
        salt_b64 = base64.b64encode(bytes(range(16))).decode("ascii")
        hash_b64 = base64.b64encode(bytes(range(16, 48))).decode("ascii")
        secret_markers = [psk_laptop, psk_peer, salt_b64, hash_b64, "SECRET-PIN-MARKER"]
        payload = {
            "version": 1,
            "node_id": "node_a",
            "peerPsks": {"laptop": psk_laptop, "node_b": psk_peer},
            "emergencyPin": {
                "version": 1,
                "kdf": "pbkdf2-hmac-sha256",
                "iterations": 210000,
                "saltB64": salt_b64,
                "hashB64": hash_b64,
                "isEmergency": True,
            },
            "anchor_utc_ms": 1797518400000,
        }
        remote_tmp = "/data/local/tmp/vf_node_import.json"

        def assert_no_secret(text, context_label):
            for marker in secret_markers:
                self.assertNotIn(marker, text, f"{context_label} 泄露敏感标记")
            self.assertNotIn("SECRET-PIN-MARKER", text, f"{context_label} 泄露敏感标记")

        with tempfile.TemporaryDirectory() as td:
            config_path = Path(td) / "node_a_import.json"
            config_path.write_text(json.dumps(payload), encoding="utf-8")

            # 成功路径：FakeRunner 的 stdout/stderr 故意带上全部敏感标记，验证脚本绝不转发原文。
            secret_stdout = "out " + " ".join(secret_markers)
            secret_stderr = "err " + " ".join(secret_markers)
            runner = FakeRunner(lambda argv: _result(0, secret_stdout, secret_stderr))
            out = io.StringIO()
            err = io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                result = assistant_adb_ops.import_node_config(
                    runner, "fixture-serial", str(config_path)
                )
            self.assertTrue(result)
            combined = out.getvalue() + "\n" + err.getvalue()
            assert_no_secret(combined, "成功输出")
            # 真实断言：FakeRunner 返回的原始 stdout/stderr 整串不得被转发到脚本输出/错误。
            self.assertNotIn(secret_stdout, combined)
            self.assertNotIn(secret_stderr, combined)
            self.assertIn("节点配置已导入设备 fixture-serial", out.getvalue())
            self.assertIn("fixture-serial", out.getvalue())

            calls = runner.calls
            joined = runner.joined_calls()
            push_idx = next(
                i for i, call in enumerate(calls)
                if "push" in call and str(config_path) in call and remote_tmp in call
            )
            mkdir_idx = next(
                i for i, c in enumerate(joined)
                if "run-as" in c and "mkdir" in c and "files" in c
            )
            cp_idx = next(
                i for i, c in enumerate(joined)
                if "run-as" in c and "cp" in c
                and remote_tmp in c and "files/node_import.json" in c
            )
            chmod_idx = next(
                i for i, c in enumerate(joined)
                if "run-as" in c and "chmod" in c and "files/node_import.json" in c
            )
            cleanup_idx = next(
                i for i, c in enumerate(joined)
                if "rm" in c and "-f" in c and remote_tmp in c
            )
            self.assertLess(push_idx, mkdir_idx)
            self.assertLess(mkdir_idx, cp_idx)
            self.assertLess(cp_idx, chmod_idx)
            self.assertLess(chmod_idx, cleanup_idx, "清理必须发生在导入之后")
            self.assertTrue(
                all(call[0] == "adb" and call[1] == "-s" and call[2] == "fixture-serial"
                    for call in calls),
                f"所有命令都必须绑定目标设备 serial: {calls}",
            )

            # 失败路径：run-as cp 失败仍必须清理设备临时文件，且异常/输出零泄露。
            def failing_cp(argv):
                if "cp" in argv and any("files/node_import.json" in arg for arg in argv):
                    return _result(1, secret_stdout, secret_stderr)
                return _result(0, secret_stdout, secret_stderr)

            failing_runner = FakeRunner(failing_cp)
            out2 = io.StringIO()
            err2 = io.StringIO()
            with self.assertRaises(assistant_adb_ops.AdbOpsError) as ctx:
                with contextlib.redirect_stdout(out2), contextlib.redirect_stderr(err2):
                    assistant_adb_ops.import_node_config(
                        failing_runner, "fixture-serial", str(config_path)
                    )
            failure_text = out2.getvalue() + "\n" + err2.getvalue() + "\n" + str(ctx.exception)
            assert_no_secret(failure_text, "失败路径")
            self.assertTrue(
                any(
                    "rm" in call and "-f" in call and remote_tmp in call
                    for call in failing_runner.calls
                ),
                f"失败路径必须清理设备临时文件: {failing_runner.calls}",
            )

            # 本地配置文件不存在：fail-closed 且不执行任何设备命令。
            missing_runner = FakeRunner(lambda argv: _result(0))
            with self.assertRaises(assistant_adb_ops.AdbOpsError) as missing_ctx:
                with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                    assistant_adb_ops.import_node_config(
                        missing_runner, "fixture-serial", str(Path(td) / "missing.json")
                    )
            self.assertEqual(missing_runner.calls, [])
            assert_no_secret(str(missing_ctx.exception), "缺失本地文件错误")

    def test_import_node_config_rejects_unsafe_arguments_and_handles_failures(self):
        """I-1/M-11：非法 serial/package/remote_tmp 不调用 adb；各步骤失败与清理失败均零泄露。"""
        psk = base64.b64encode(bytes(range(32))).decode("ascii")
        salt = base64.b64encode(bytes(range(16))).decode("ascii")
        digest = base64.b64encode(bytes(range(48, 80))).decode("ascii")
        markers = [psk, salt, digest, "SECRET-PIN-MARKER"]
        payload = {
            "version": 1,
            "node_id": "node_a",
            "peerPsks": {"laptop": psk, "node_b": psk},
            "emergencyPin": {
                "version": 1,
                "kdf": "pbkdf2-hmac-sha256",
                "iterations": 210000,
                "saltB64": salt,
                "hashB64": digest,
                "isEmergency": True,
            },
        }

        def assert_clean(text, label):
            for marker in markers:
                self.assertNotIn(marker, text, f"{label} 泄露敏感标记")

        with tempfile.TemporaryDirectory() as td:
            config_path = Path(td) / "node_a_import.json"
            config_path.write_text(json.dumps(payload), encoding="utf-8")

            # 非法 serial / package / remote_tmp：立即拒绝且不调用任何 adb 命令。
            invalid_cases = [
                {"serial": "bad serial;id"},
                {"serial": ""},
                {"package": "com.evil;rm -rf /"},
                {"package": "single"},
                {"package": "com..evil"},
                {"remote_tmp": "/data/local/tmp/../etc/passwd"},
                {"remote_tmp": "/data/local/tmp/a/b"},
                {"remote_tmp": "/sdcard/vf_node_import.json"},
                {"remote_tmp": "/data/local/tmp/evil;rm"},
            ]
            for overrides in invalid_cases:
                runner = FakeRunner(lambda argv: _result(0))
                kwargs = {"package": assistant_adb_ops.PACKAGE_NAME}
                kwargs.update(overrides)
                with self.assertRaises(assistant_adb_ops.AdbOpsError) as ctx:
                    with contextlib.redirect_stdout(io.StringIO()), \
                            contextlib.redirect_stderr(io.StringIO()):
                        assistant_adb_ops.import_node_config(
                            runner, kwargs.get("serial", "fixture-serial"),
                            str(config_path),
                            remote_tmp=kwargs.get("remote_tmp", "/data/local/tmp/vf_node_import.json"),
                            package=kwargs["package"],
                        )
                self.assertEqual(runner.calls, [], f"非法参数不得调用 adb: {overrides}")
                message = str(ctx.exception)
                self.assertNotIn("rm -rf", message)
                self.assertNotIn("passwd", message)
                assert_clean(message, f"非法参数错误 {overrides}")

            # 合法自定义包名应正常在 run-as 命令中使用。
            custom_runner = FakeRunner(lambda argv: _result(0))
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                self.assertTrue(assistant_adb_ops.import_node_config(
                    custom_runner, "192.168.5.2:5555", str(config_path),
                    package="com.example.alt_app",
                ))
            self.assertTrue(all("192.168.5.2:5555" in call for call in custom_runner.calls))
            self.assertTrue(any(
                "run-as" in call and "com.example.alt_app" in call
                for call in custom_runner.joined_calls()
            ))

            # 空文件 / 超限文件：不调用 adb。
            empty = Path(td) / "empty.json"
            empty.write_bytes(b"")
            runner_empty = FakeRunner(lambda argv: _result(0))
            with self.assertRaises(assistant_adb_ops.AdbOpsError):
                assistant_adb_ops.import_node_config(
                    runner_empty, "fixture-serial", str(empty),
                    package=assistant_adb_ops.PACKAGE_NAME,
                )
            self.assertEqual(runner_empty.calls, [])

            oversized = Path(td) / "oversized.json"
            oversized.write_bytes(b"a" * (assistant_adb_ops.NODE_IMPORT_MAX_BYTES + 1))
            runner_big = FakeRunner(lambda argv: _result(0))
            with self.assertRaises(assistant_adb_ops.AdbOpsError):
                assistant_adb_ops.import_node_config(
                    runner_big, "fixture-serial", str(oversized),
                    package=assistant_adb_ops.PACKAGE_NAME,
                )
            self.assertEqual(runner_big.calls, [])

            # 各步骤失败（push / mkdir / chmod）与清理失败：仍报通用错、仍执行清理、零泄露。
            for failing_step in ("push", "mkdir", "chmod"):
                leaky = "leak " + " ".join(markers)

                def handler(argv, failing=failing_step):
                    if failing == "push" and "push" in argv:
                        return _result(1, leaky, leaky)
                    if failing == "mkdir" and "mkdir" in argv:
                        return _result(1, leaky, leaky)
                    if failing == "chmod" and "chmod" in argv:
                        return _result(1, leaky, leaky)
                    return _result(0, leaky, leaky)

                step_runner = FakeRunner(handler)
                out = io.StringIO()
                err = io.StringIO()
                with self.assertRaises(assistant_adb_ops.AdbOpsError) as ctx:
                    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                        assistant_adb_ops.import_node_config(
                            step_runner, "fixture-serial", str(config_path),
                            package=assistant_adb_ops.PACKAGE_NAME,
                        )
                text = out.getvalue() + "\n" + err.getvalue() + "\n" + str(ctx.exception)
                assert_clean(text, f"{failing_step} 失败")
                self.assertNotIn("leak", text)
                cleanup_calls = [
                    c for c in step_runner.calls
                    if "rm" in c and "-f" in c and "/data/local/tmp/vf_node_import.json" in c
                ]
                self.assertEqual(len(cleanup_calls), 1, f"{failing_step} 失败路径必须清理临时文件")

            # 清理失败：成功路径也必须报错（带 rc）且零泄露。
            def cleanup_fail(argv):
                leaky = "leak " + " ".join(markers)
                if "rm" in argv and "-f" in argv:
                    return _result(1, leaky, leaky)
                return _result(0, leaky, leaky)

            cleanup_runner = FakeRunner(cleanup_fail)
            out = io.StringIO()
            err = io.StringIO()
            with self.assertRaises(assistant_adb_ops.AdbOpsError) as ctx:
                with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                    assistant_adb_ops.import_node_config(
                        cleanup_runner, "fixture-serial", str(config_path),
                        package=assistant_adb_ops.PACKAGE_NAME,
                    )
            text = out.getvalue() + "\n" + err.getvalue() + "\n" + str(ctx.exception)
            assert_clean(text, "清理失败")
            self.assertNotIn("leak", text)
            self.assertIn("清理失败", str(ctx.exception))

    def test_import_node_config_cli_success_and_failure_never_leak(self):
        """CLI 子命令 import-node-config：成功 rc=0 清理临时文件；缺文件 rc=1 不泄露。"""
        psk = base64.b64encode(bytes(range(64, 96))).decode("ascii")
        payload = {
            "version": 1,
            "node_id": "node_b",
            "peerPsks": {"laptop": psk, "node_a": psk},
            "emergencyPin": {
                "version": 1,
                "kdf": "pbkdf2-hmac-sha256",
                "iterations": 210000,
                "saltB64": base64.b64encode(bytes(range(8))).decode("ascii"),
                "hashB64": base64.b64encode(bytes(range(32))).decode("ascii"),
                "isEmergency": True,
            },
        }
        with tempfile.TemporaryDirectory() as td:
            config_path = Path(td) / "node_b_import.json"
            config_path.write_text(json.dumps(payload), encoding="utf-8")
            seen = []

            def fake_default_runner(argv):
                seen.append(list(argv))
                return _result(0, "hidden-stdout", "hidden-stderr")

            out = io.StringIO()
            err = io.StringIO()
            with mock.patch.object(assistant_adb_ops, "default_runner", side_effect=fake_default_runner):
                with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                    rc = assistant_adb_ops.main([
                        "import-node-config", "--serial", "fixture-serial",
                        "--config", str(config_path),
                    ])
            self.assertEqual(rc, 0, err.getvalue())
            combined = out.getvalue() + "\n" + err.getvalue()
            self.assertNotIn(psk, combined)
            self.assertNotIn("hidden-stdout", combined)
            self.assertNotIn("hidden-stderr", combined)
            self.assertTrue(any("rm" in c and "-f" in c for c in seen))

            out2 = io.StringIO()
            err2 = io.StringIO()
            with contextlib.redirect_stdout(out2), contextlib.redirect_stderr(err2):
                rc2 = assistant_adb_ops.main([
                    "import-node-config", "--serial", "fixture-serial",
                    "--config", str(Path(td) / "does-not-exist.json"),
                ])
            self.assertEqual(rc2, 1)
            self.assertNotIn(psk, out2.getvalue() + err2.getvalue())

    def test_scripts_handle_chinese_output_under_ascii_locale(self):
        env = os.environ.copy()
        env.update(PYTHONUTF8="0", LC_ALL="C", LANG="C", PYTHONIOENCODING="ascii")
        with tempfile.TemporaryDirectory() as td:
            pair = subprocess.run(
                [sys.executable, str(SCRIPTS / "assistant_pair_nodes.py"), "--out-dir", td],
                capture_output=True, env=env, timeout=60,
            )
            out = pair.stdout.decode("utf-8", "replace")
            err = pair.stderr.decode("utf-8", "replace")
            self.assertEqual(pair.returncode, 0, err)
            self.assertNotIn("UnicodeEncodeError", err)
            self.assertIn("PIN", out)
            self.assertIsNotNone(PIN_PATTERN.search(out))

            help_proc = subprocess.run(
                [sys.executable, str(SCRIPTS / "assistant_adb_ops.py"), "--help"],
                capture_output=True, env=env, timeout=30,
            )
            help_out = help_proc.stdout.decode("utf-8", "replace")
            help_err = help_proc.stderr.decode("utf-8", "replace")
            self.assertEqual(help_proc.returncode, 0, help_err)
            self.assertNotIn("UnicodeEncodeError", help_err)
            self.assertIn("5555", help_out)

    def test_gitignore_ignores_pairing_artifacts(self):
        lines = {
            line.strip()
            for line in (ROOT / ".gitignore").read_text(encoding="utf-8").splitlines()
            if line.strip() and not line.strip().startswith("#")
        }
        for name in ("laptop_assistant_pairing.json", "node_a_import.json", "node_b_import.json"):
            self.assertIn(name, lines, f".gitignore 必须忽略配对产物 {name}")


if __name__ == "__main__":
    unittest.main()
