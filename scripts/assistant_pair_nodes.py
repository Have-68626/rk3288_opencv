#!/usr/bin/env python3
"""三节点离线配对脚本（Task A2-4）。

一次性生成三对 32 字节预共享密钥（K_laptop_A / K_laptop_B / K_A_B）与高复杂度
最终保底离线 PIN 的 PBKDF2-HMAC-SHA256（210,000 轮）信封，输出：
  - laptop_assistant_pairing.json  笔记本配置（含三对 PSK 与保底 PIN 信封，权限 0600）
  - node_a_import.json / node_b_import.json  机 A/B 导入包（各含两对 PSK 与保底 PIN 信封）

明文保底 PIN 仅在终端一次性展示并提示离线抄录保管，绝不写入任何文件。
输出文件包含密钥，禁止提交到 Git。仅使用 Python 标准库。
"""
from __future__ import annotations

import argparse
import base64
import getpass
import hashlib
import json
import os
import secrets
import subprocess
import sys
import tempfile
from pathlib import Path

PBKDF2_ITERATIONS = 210000
PIN_ALPHABET = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"
NODE_PAIRS = ("laptop-node_a", "laptop-node_b", "node_a-node_b")


def configure_stdio() -> None:
    """强制标准流以 UTF-8 输出，避免 ASCII 区域设置下中文输出触发编码异常。"""
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except (AttributeError, ValueError, OSError):
            pass


def generate_psks() -> dict:
    return {name: secrets.token_bytes(32) for name in NODE_PAIRS}


def generate_emergency_pin() -> str:
    groups = ["".join(secrets.choice(PIN_ALPHABET) for _ in range(4)) for _ in range(4)]
    return "-".join(groups)


def derive_pin_envelope(
    pin: str, version: int = 1, iterations: int = PBKDF2_ITERATIONS, is_emergency: bool = True
) -> dict:
    if not pin:
        raise ValueError("PIN 不能为空")
    if iterations < PBKDF2_ITERATIONS:
        raise ValueError(f"iterations 不得低于 {PBKDF2_ITERATIONS}")
    salt = secrets.token_bytes(16)
    digest = hashlib.pbkdf2_hmac("sha256", pin.encode("utf-8"), salt, iterations, dklen=32)
    return {
        "version": int(version),
        "kdf": "pbkdf2-hmac-sha256",
        "iterations": int(iterations),
        "saltB64": base64.b64encode(salt).decode("ascii"),
        "hashB64": base64.b64encode(digest).decode("ascii"),
        "isEmergency": bool(is_emergency),
    }


def _b64(data: bytes) -> str:
    return base64.b64encode(data).decode("ascii")


def build_artifacts(psks: dict, emergency_envelope: dict, version: int = 1) -> dict:
    laptop = {
        "version": int(version),
        "serverId": "laptop",
        "nodes": ["laptop", "node_a", "node_b"],
        "psk": {name: _b64(psks[name]) for name in NODE_PAIRS},
        "emergencyPin": emergency_envelope,
    }
    node_a = {
        "version": int(version),
        "node_id": "node_a",
        "peerPsks": {
            "laptop": _b64(psks["laptop-node_a"]),
            "node_b": _b64(psks["node_a-node_b"]),
        },
        "emergencyPin": emergency_envelope,
    }
    node_b = {
        "version": int(version),
        "node_id": "node_b",
        "peerPsks": {
            "laptop": _b64(psks["laptop-node_b"]),
            "node_a": _b64(psks["node_a-node_b"]),
        },
        "emergencyPin": emergency_envelope,
    }
    return {
        "laptop_assistant_pairing.json": laptop,
        "node_a_import.json": node_a,
        "node_b_import.json": node_b,
    }


def _is_windows() -> bool:
    return os.name == "nt"


def _restrict_windows_acl(path: Path) -> None:
    """Windows 下用 icacls 移除继承并仅授予当前用户完全控制；失败即抛错。"""
    try:
        username = os.environ.get("USERNAME") or getpass.getuser()
        argv = ["icacls", str(path), "/inheritance:r", "/grant:r", f"{username}:F"]
        proc = subprocess.run(
            argv,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=15,
        )
    except (OSError, KeyError, subprocess.SubprocessError) as exc:
        raise RuntimeError(f"icacls 收紧 ACL 失败（{path}）：{exc}") from exc
    if proc.returncode != 0:
        raise RuntimeError(
            f"icacls 收紧 ACL 失败（{path}，rc={proc.returncode}）：{(proc.stderr or '').strip()}"
        )


def _secure_permissions(path: Path) -> None:
    if _is_windows():
        _restrict_windows_acl(path)
    else:
        os.chmod(str(path), 0o600)


def write_artifacts(out_dir: Path, artifacts: dict, force: bool = False) -> list:
    out_dir.mkdir(parents=True, exist_ok=True)
    targets = [out_dir / name for name in artifacts]
    existing = [p for p in targets if p.exists()]
    if existing and not force:
        raise FileExistsError(
            "输出文件已存在（避免误轮换导致设备失联）：" + "、".join(p.name for p in existing)
        )
    # 两阶段提交：先全部落到同目录临时文件并收窄权限，再原子替换目标，避免半成品或宽权限残留。
    staged = []
    try:
        for name, payload in artifacts.items():
            target = out_dir / name
            text = json.dumps(payload, ensure_ascii=False, indent=2) + "\n"
            fd, tmp_str = tempfile.mkstemp(prefix=".pairing-", suffix=".tmp", dir=str(out_dir))
            tmp = Path(tmp_str)
            staged.append((tmp, target))
            try:
                handle = os.fdopen(fd, "w", encoding="utf-8")
            except Exception:
                # fdopen 失败时 fd 尚未交给文件对象，需显式关闭避免描述符泄漏。
                try:
                    os.close(fd)
                except OSError:
                    pass
                raise
            with handle:
                handle.write(text)
            _secure_permissions(tmp)
        for tmp, target in staged:
            os.replace(str(tmp), str(target))
    except Exception:
        for tmp, _ in staged:
            try:
                os.unlink(str(tmp))
            except OSError:
                pass
        raise
    return targets


def main(argv=None) -> int:
    configure_stdio()
    parser = argparse.ArgumentParser(description="三节点离线配对：生成 3 对 PSK 与最终保底离线 PIN KDF 信封")
    parser.add_argument("--out-dir", required=True, help="输出目录（请仅存于受保护的本机路径，产出物禁止入 Git）")
    parser.add_argument("--version", type=int, default=1, help="配对文件格式版本（默认 1）")
    parser.add_argument("--pin-version", type=int, default=1, help="保底 PIN 信封版本号（默认 1）")
    parser.add_argument(
        "--iterations", type=int, default=PBKDF2_ITERATIONS,
        help=f"PBKDF2 迭代轮数（硬底线 {PBKDF2_ITERATIONS}）",
    )
    parser.add_argument("--force", action="store_true", help="覆盖已存在的输出文件（谨慎使用）")
    args = parser.parse_args(argv)
    if args.iterations < PBKDF2_ITERATIONS:
        parser.error(f"iterations 不得低于 {PBKDF2_ITERATIONS}")

    out_dir = Path(args.out_dir)
    psks = generate_psks()
    emergency_pin = generate_emergency_pin()
    envelope = derive_pin_envelope(
        emergency_pin, version=args.pin_version, iterations=args.iterations, is_emergency=True
    )
    artifacts = build_artifacts(psks, envelope, version=args.version)
    try:
        written = write_artifacts(out_dir, artifacts, force=args.force)
    except FileExistsError as exc:
        print(f"错误：{exc}；如确需轮换请显式追加 --force", file=sys.stderr)
        return 2

    print("三节点离线配对已生成（文件内含 PSK 与 PIN 信封，禁止提交到 Git）：")
    for path in written:
        print(f"  - {path}")
    print("最终保底离线 PIN（仅本次显示，请立即离线抄录保管，之后不会再次显示）：")
    print(f"  PIN: {emergency_pin}")
    print("保底 PIN 信封已写入三份文件；明文 PIN 不落盘。")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
