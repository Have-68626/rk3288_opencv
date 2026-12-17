"""A2-4：三节点离线配对脚本与 ADB :5555 前置检查/逃生运维脚本行为回归。"""

import base64
import hashlib
import importlib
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
        a11y_idx = next(i for i, c in enumerate(calls) if "enabled_accessibility_services" in c)
        self.assertLess(getprop_idx, dpm_idx)
        self.assertLess(dpm_idx, a11y_idx)
        self.assertIn(assistant_adb_ops.DEVICE_ADMIN_COMPONENT, calls[dpm_idx])
        self.assertIn(assistant_adb_ops.ACCESSIBILITY_COMPONENT, calls[a11y_idx])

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


if __name__ == "__main__":
    unittest.main()
