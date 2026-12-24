#!/usr/bin/env python3
"""Linux 服务冒烟（Task W1-3 / D-06）：真实启动 linux_local_service。

启动 -> GET /api/v1/health（匿名 200）-> 带 Admin Bearer 请求 GET /api/v1/assistant/policy（必须 200，
绝非 503）-> /ws/assistant 带合法 Upgrade/本机 Origin 到达握手层（未知节点 403 unknown_node，绝非
503 ws_assistant_unavailable）-> SIGTERM 优雅退出码 0 -> 日志脱敏（不得含临时 Admin Token、
合成 PSK 的 base64/hex 或 PIN 信封 salt/hash 原文），且 event_log.jsonl 含 app_start。

用法：python3 linux_service_smoke.py <二进制路径> [端口]
未给端口时自动选取空闲端口；显式端口被占用时以 77 退出（CTest 记为 SKIP，不当作通过）。
"""
import base64
import json
import os
import secrets
import signal
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

PLATFORM = "linux"
SKIP_RC = 77

# 合成测试密钥/盐/摘要（仅占位测试值，绝不用于真实配对）：
# 32 字节 0x42/0x43/0x44 作为三对 PSK；16 字节 0x11 作为 PIN 盐；32 字节 0x22 作为 PIN 摘要。
PSK_LAPTOP_NODE_A = bytes([0x42]) * 32
PSK_LAPTOP_NODE_B = bytes([0x43]) * 32
PSK_NODE_A_NODE_B = bytes([0x44]) * 32
PIN_SALT = bytes([0x11]) * 16
PIN_HASH = bytes([0x22]) * 32


def configure_stdio() -> None:
    """强制标准流 UTF-8，避免非 UTF-8 区域设置下输出中文/符号失败。"""
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except (AttributeError, ValueError, OSError):
            pass


def port_available(port: int) -> bool:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            s.bind(("127.0.0.1", port))
        except OSError:
            return False
    return True


def find_free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return int(s.getsockname()[1])


def build_config(tmp: Path, port: int) -> dict:
    """构造通过 config schema 的完整临时配置；日志目录必须落在临时目录内，避免污染宿主/仓库。"""
    return {
        "schemaVersion": 1,
        "camera": {
            "preferredDeviceId": "",
            "width": 640,
            "height": 480,
            "fps": 30,
            "flipX": False,
            "flipY": False,
        },
        "source": {
            "type": "camera",
            "uri": "",
            "loop": False,
            "readTimeoutMs": 3000,
            "reconnectMs": 1000,
        },
        "recognition": {
            "cascadePath": str(tmp / "assets" / "lbpcascade_frontalface.xml"),
            "databasePath": str(tmp / "storage" / "win_face_db.yml"),
            "arcFaceModelPath": str(tmp / "models" / "arcface_w600k_r50.onnx"),
            "arcFaceInputName": "",
            "arcFaceOutputName": "",
            "minFaceSizePx": 60,
            "identifyThreshold": 55,
            "identifyThresholdArcFace": 0.45,
            "enrollSamples": 12,
        },
        "inference": {"throttleMode": "auto", "intervalMs": 150},
        "dnn": {
            "enable": False,
            "modelPath": str(tmp / "storage" / "models" / "opencv_face_detector_uint8.pb"),
            "configPath": str(tmp / "storage" / "models" / "opencv_face_detector.pbtxt"),
            "inputWidth": 300,
            "inputHeight": 300,
            "scale": 1.0,
            "meanB": 104,
            "meanG": 177,
            "meanR": 123,
            "swapRB": False,
            "confThreshold": 0.5,
            "backend": 0,
            "target": 0,
        },
        "model": {
            "faceProfileDir": "",
            "detection": "yolo_face",
            "recognition": "arcface",
            "backend": "opencv_dnn",
            "detectorBackend": "opencv_dnn",
            "recognitionBackend": "opencv_dnn",
            "autoFallback": True,
            "int8Enabled": False,
        },
        "http": {"enable": True, "port": port},
        "poster": {
            "enable": False,
            "postUrl": "",
            "throttleMs": 100,
            "backoffMinMs": 200,
            "backoffMaxMs": 5000,
        },
        "log": {
            "logDir": str(tmp / "logs"),
            "maxFileBytes": 10 * 1024 * 1024,
            "maxRollFiles": 5,
        },
        "ui": {"windowWidth": 1280, "windowHeight": 800, "previewScaleMode": 0},
        "display": {
            "outputIndex": 0,
            "width": 0,
            "height": 0,
            "refreshNumerator": 0,
            "refreshDenominator": 1,
            "vsync": True,
            "swapchainBuffers": 2,
            "fullscreen": False,
            "allowSystemModeSwitch": False,
            "enableSRGB": True,
            "gamma": 2.2,
            "colorTempK": 6500,
            "aaSamples": 1,
            "anisoLevel": 1,
        },
        "acceleration": {
            "enableOpenCL": False,
            "enableLibyuv": False,
            "enableMpp": False,
            "enableQualcomm": False,
        },
    }


def build_pairing() -> dict:
    """合成配对文件（与 scripts/assistant_pair_nodes.py 结构一致，密钥全为固定占位字节）。"""
    return {
        "version": 1,
        "serverId": "laptop",
        "nodes": ["laptop", "node_a", "node_b"],
        "psk": {
            "laptop-node_a": base64.b64encode(PSK_LAPTOP_NODE_A).decode("ascii"),
            "laptop-node_b": base64.b64encode(PSK_LAPTOP_NODE_B).decode("ascii"),
            "node_a-node_b": base64.b64encode(PSK_NODE_A_NODE_B).decode("ascii"),
        },
        "emergencyPin": {
            "version": 1,
            "kdf": "pbkdf2-hmac-sha256",
            "iterations": 210000,
            "saltB64": base64.b64encode(PIN_SALT).decode("ascii"),
            "hashB64": base64.b64encode(PIN_HASH).decode("ascii"),
            "isEmergency": True,
        },
    }


def build_child_env(tmp: Path, admin_token: str) -> dict:
    env = dict(os.environ)
    env["PATH"] = "/usr/bin:/bin:/usr/sbin:/sbin"
    env["XDG_CONFIG_HOME"] = str(tmp)
    env["HOME"] = str(tmp)
    env["VF_SERVICE_HTTP_AUTH_TOKEN"] = admin_token
    for key in (
        "RK_WCFR_HTTP_AUTH_TOKEN",
        "RK_WCFR_CONFIG",
        "VF_SERVICE_CONFIG",
        "VF_ASSISTANT_WEATHER_LAT",
        "VF_ASSISTANT_WEATHER_LON",
        "VF_ASSISTANT_WEATHER_CITY",
    ):
        env.pop(key, None)
    return env


def wait_health(port: int, proc: subprocess.Popen, deadline_s: float = 20.0):
    url = f"http://127.0.0.1:{port}/api/v1/health"
    end = time.monotonic() + deadline_s
    last = None
    while time.monotonic() < end:
        if proc.poll() is not None:
            raise RuntimeError(f"service exited early rc={proc.returncode}")
        try:
            with urllib.request.urlopen(url, timeout=2) as resp:
                if resp.status == 200:
                    body = resp.read().decode("utf-8", "replace")
                    return json.loads(body)
        except Exception as exc:  # 启动期连接失败属预期，继续轮询
            last = exc
        time.sleep(0.2)
    raise RuntimeError(f"health 未在 {deadline_s}s 内就绪: {last}")


def fetch_with_bearer(port: int, path: str, token: str, timeout: float = 5.0):
    req = urllib.request.Request(
        f"http://127.0.0.1:{port}{path}",
        headers={"Authorization": f"Bearer {token}"},
    )
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.status, resp.read().decode("utf-8", "replace")
    except urllib.error.HTTPError as exc:
        return exc.code, exc.read().decode("utf-8", "replace")


def probe_ws_upgrade(port: int):
    """发送带合法 Upgrade 头与本机 Origin 的 /ws/assistant 请求，读取状态行与响应头体。"""
    nonce_hex = secrets.token_hex(16)
    request_text = (
        f"GET /ws/assistant?node_id=smoke_probe&client_nonce={nonce_hex} HTTP/1.1\r\n"
        f"Host: 127.0.0.1:{port}\r\n"
        f"Origin: http://127.0.0.1:{port}\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Version: 13\r\n"
        "\r\n"
    )
    sock = socket.create_connection(("127.0.0.1", port), timeout=5)
    sock.settimeout(5)
    buf = b""
    try:
        sock.sendall(request_text.encode("ascii"))
        while b"\r\n\r\n" not in buf and len(buf) < 65536:
            try:
                chunk = sock.recv(4096)
            except socket.timeout:
                break
            if not chunk:
                break
            buf += chunk
    finally:
        sock.close()
    text = buf.decode("utf-8", "replace")
    status_line = text.split("\r\n", 1)[0] if text else ""
    return status_line, text


def stop_gracefully(proc: subprocess.Popen):
    if proc.poll() is not None:
        return proc.returncode
    proc.send_signal(signal.SIGTERM)
    try:
        return proc.wait(timeout=20)
    except subprocess.TimeoutExpired:
        proc.kill()
        try:
            proc.wait(timeout=10)
        except Exception:
            pass
        return None


def wait_store_contains_holiday(tmp: Path, timeout_s: float = 5.0) -> bool:
    """等待后台刷新把公开节假日卡片写入存储（首次刷新在启动后立即执行）。"""
    store = tmp / "assistant_store.json"
    end = time.monotonic() + timeout_s
    while time.monotonic() < end:
        try:
            if store.exists() and "holiday:today" in store.read_text(encoding="utf-8", errors="replace"):
                return True
        except OSError:
            pass
        time.sleep(0.1)
    return False


def collect_logs(tmp: Path) -> str:
    """收集 <tmp>/logs 下全部文本文件与子进程 stdout/stderr，用于脱敏扫描。"""
    parts = []
    out_log = tmp / "service.out.log"
    if out_log.exists():
        parts.append(out_log.read_text(encoding="utf-8", errors="replace"))
    logs_dir = tmp / "logs"
    if logs_dir.is_dir():
        for path in sorted(logs_dir.rglob("*")):
            if not path.is_file():
                continue
            try:
                parts.append(path.read_text(encoding="utf-8", errors="replace"))
            except OSError:
                pass
    return "\n".join(parts)


def main() -> int:
    configure_stdio()
    if len(sys.argv) < 2:
        print("usage: linux_service_smoke.py <binary> [port]", file=sys.stderr)
        return 2
    binary = str(Path(sys.argv[1]).resolve())
    if len(sys.argv) > 2:
        port = int(sys.argv[2])
        if not port_available(port):
            print(f"PORT_BUSY {port}", file=sys.stderr)
            return SKIP_RC
    else:
        port = find_free_port()

    admin_token = "smoke-admin-" + secrets.token_hex(8)
    with tempfile.TemporaryDirectory(prefix="rk-svc-smoke-") as tmp_str:
        tmp = Path(tmp_str)
        config_path = tmp / "config.json"
        config_path.write_text(
            json.dumps(build_config(tmp, port), ensure_ascii=False, indent=2), encoding="utf-8"
        )
        (tmp / "laptop_assistant_pairing.json").write_text(
            json.dumps(build_pairing(), ensure_ascii=False, indent=2), encoding="utf-8"
        )
        env = build_child_env(tmp, admin_token)
        out_path = tmp / "service.out.log"
        out_file = out_path.open("wb")
        proc = None
        try:
            proc = subprocess.Popen(
                [binary, "--config", str(config_path), "--port", str(port), "--headless"],
                env=env,
                stdout=out_file,
                stderr=subprocess.STDOUT,
            )
            try:
                try:
                    health = wait_health(port, proc)
                except Exception as exc:
                    print(f"HEALTH_FAILED {exc}", file=sys.stderr)
                    return 1
            finally:
                out_file.flush()
            data = health.get("data", {}) if isinstance(health, dict) else {}
            status = data.get("status")
            if not isinstance(health, dict) or health.get("ok") is not True or status not in ("ok", "degraded"):
                print(f"BAD_HEALTH ok={health.get('ok') if isinstance(health, dict) else None} status={status}",
                      file=sys.stderr)
                return 1

            policy_status, policy_body = fetch_with_bearer(port, "/api/v1/assistant/policy", admin_token)
            if policy_status != 200:
                print(f"POLICY_STATUS={policy_status} body={policy_body[:240]}", file=sys.stderr)
                return 1
            try:
                policy_doc = json.loads(policy_body)
            except Exception:
                policy_doc = None
            if not isinstance(policy_doc, dict) or policy_doc.get("ok") is not True:
                print("POLICY_BAD_BODY", file=sys.stderr)
                return 1

            # Task W2-3（W-04/D-06）：Linux 无守护进程，服务管理端点必须降级为
            # 503 service_guard_unavailable（既非 404 也不得 200），保证跨平台契约一致。
            svc_status, svc_body = fetch_with_bearer(port, "/api/v1/service/status", admin_token)
            try:
                svc_doc = json.loads(svc_body)
            except Exception:
                svc_doc = None
            svc_code = None
            if isinstance(svc_doc, dict):
                svc_err = svc_doc.get("error")
                if isinstance(svc_err, dict):
                    svc_code = svc_err.get("code")
            if svc_status != 503 or svc_code != "service_guard_unavailable":
                print(
                    f"SERVICE_STATUS_UNEXPECTED status={svc_status} code={svc_code}",
                    file=sys.stderr,
                )
                return 1

            ws_status_line, ws_text = probe_ws_upgrade(port)
            if "503" in ws_status_line or "ws_assistant_unavailable" in ws_text:
                print(f"WS_UNAVAILABLE status_line={ws_status_line!r} body={ws_text[:240]}", file=sys.stderr)
                return 1
            ws_parts = ws_status_line.split()
            if len(ws_parts) < 2 or ws_parts[1] != "403" or "unknown_node" not in ws_text:
                print(f"WS_BAD_RESPONSE status_line={ws_status_line!r} body={ws_text[:240]}", file=sys.stderr)
                return 1

            if not wait_store_contains_holiday(tmp):
                print("HOLIDAY_CARD_MISSING", file=sys.stderr)
                return 1

            rc = stop_gracefully(proc)
            out_file.flush()
            out_file.close()
            if rc != 0:
                print(f"BAD_EXIT {rc}", file=sys.stderr)
                return 1

            event_log = tmp / "logs" / "event_log.jsonl"
            if not event_log.exists():
                print("EVENT_LOG_MISSING", file=sys.stderr)
                return 1
            event_text = event_log.read_text(encoding="utf-8", errors="replace")
            if '"app_start"' not in event_text and "app_start" not in event_text:
                print("APP_START_EVENT_MISSING", file=sys.stderr)
                return 1
            for bad_event in (
                "assistant_store_init_failed",
                "assistant_tokens_init_failed",
                "assistant_pairing_invalid",
                "assistant_pairing_missing",
                "assistant_holiday_load_failed",
            ):
                if bad_event in event_text:
                    print(f"ASSISTANT_INIT_EVENT_UNEXPECTED {bad_event}", file=sys.stderr)
                    return 1

            logs = collect_logs(tmp)
            forbidden = [admin_token]
            for raw in (PSK_LAPTOP_NODE_A, PSK_LAPTOP_NODE_B, PSK_NODE_A_NODE_B):
                forbidden.append(base64.b64encode(raw).decode("ascii"))
                forbidden.append(raw.hex())
            forbidden.append(base64.b64encode(PIN_SALT).decode("ascii"))
            forbidden.append(base64.b64encode(PIN_HASH).decode("ascii"))
            for secret in forbidden:
                if secret and secret in logs:
                    print("SECRET_LEAKED_IN_LOGS", file=sys.stderr)
                    return 1

            print(f"{PLATFORM}_service_smoke OK status={status} exit={rc}")
            return 0
        finally:
            if not out_file.closed:
                out_file.flush()
                out_file.close()
            if proc is not None and proc.poll() is None:
                proc.kill()
                try:
                    proc.wait(timeout=10)
                except Exception:
                    pass


if __name__ == "__main__":
    sys.exit(main())
