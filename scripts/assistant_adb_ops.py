#!/usr/bin/env python3
"""RK3288 助手设备 ADB 运维脚本（Task A2-4）。

- verify_adb_tcp_5555(runner, serial)：核验 service.adb.tcp.port == 5555 且目标 :5555 可达，
  未开启时 fail-closed 抛 AdbPrecheckError（拒绝继续激活开机自启锁屏）。
- provision_device_owner(runner, serial)：先跑 :5555 前置检查，通过后再执行
  dpm set-device-owner 与无障碍白名单开通命令。
- emergency_unlock(runner, serial)：写入 /data/local/tmp/vf_assistant_escape 逃生标记，
  随后广播退出 Kiosk（标记写入失败则不广播）。不依赖 :5555 前置检查，供最终脱困使用。
- import_node_config(runner, serial, local_config_path)：把 node_*_import.json 推送到设备，
  经 run-as 复制到应用私有 files/node_import.json（chmod 600），并在成功/失败路径都清理
  /data/local/tmp/vf_node_import.json；终端输出/异常绝不包含配置文件内容或 PSK/PIN 材料。

仅使用 Python 标准库；全部设备访问经可注入 runner 完成，便于离线行为回归。
"""
from __future__ import annotations

import argparse
import os
import re
import socket
import subprocess
import sys
from dataclasses import dataclass
from typing import Callable, Optional, Sequence

TCP_PORT = 5555
ESCAPE_MARKER_PATH = "/data/local/tmp/vf_assistant_escape"
NODE_IMPORT_REMOTE_TMP = "/data/local/tmp/vf_node_import.json"
NODE_IMPORT_APP_REL = "files/node_import.json"
NODE_IMPORT_MAX_BYTES = 64 * 1024
PACKAGE_NAME = "com.example.rk3288_opencv"
_SERIAL_RE = re.compile(r"^[A-Za-z0-9_.:-]+$")
_PACKAGE_RE = re.compile(r"^[A-Za-z][A-Za-z0-9_]*(\.[A-Za-z][A-Za-z0-9_]*)+$")
_REMOTE_TMP_RE = re.compile(r"^/data/local/tmp/[A-Za-z0-9_.-]+$")
_MAX_ARG_LENGTH = 128
DEVICE_ADMIN_COMPONENT = PACKAGE_NAME + "/.assistant.lock.AssistantDeviceAdminReceiver"
ACCESSIBILITY_COMPONENT = PACKAGE_NAME + "/.assistant.lock.AssistantLockAccessibilityService"
EXIT_KIOSK_ACTION = PACKAGE_NAME + ".assistant.action.EXIT_KIOSK"
ADB_TIMEOUT_SEC = 15


@dataclass
class CommandResult:
    returncode: int
    stdout: str
    stderr: str


class AdbOpsError(RuntimeError):
    """ADB 运维命令失败。"""


class AdbPrecheckError(AdbOpsError):
    """ADB :5555 前置检查未通过（fail-closed）。"""


def configure_stdio() -> None:
    """强制标准流以 UTF-8 输出，避免 ASCII 区域设置下中文输出触发编码异常。"""
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except (AttributeError, ValueError, OSError):
            pass


def default_runner(argv: Sequence[str]) -> CommandResult:
    try:
        proc = subprocess.run(
            list(argv),
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=ADB_TIMEOUT_SEC,
        )
        return CommandResult(proc.returncode, proc.stdout or "", proc.stderr or "")
    except FileNotFoundError as exc:
        return CommandResult(127, "", f"adb 不可用: {exc}")
    except subprocess.TimeoutExpired as exc:
        return CommandResult(124, "", f"adb 命令超时: {exc}")
    except OSError as exc:
        return CommandResult(126, "", f"adb 执行失败: {exc}")


def _default_tcp_probe(host: str, port: int) -> bool:
    try:
        with socket.create_connection((host, port), timeout=3):
            return True
    except OSError:
        return False


def _resolve_device_host(runner, serial: str) -> str:
    serial = (serial or "").strip()
    if ":" in serial:
        host = serial.rsplit(":", 1)[0]
        if host:
            return host
    result = runner(["adb", "-s", serial, "shell", "ip", "-4", "addr", "show", "wlan0"])
    if result.returncode == 0:
        for line in (result.stdout or "").splitlines():
            line = line.strip()
            if line.startswith("inet "):
                addr = line.split()[1].split("/")[0]
                if addr and not addr.startswith("127."):
                    return addr
    result2 = runner(["adb", "-s", serial, "shell", "getprop", "dhcp.wlan0.ipaddress"])
    addr = (result2.stdout or "").strip()
    if result2.returncode == 0 and addr and not addr.startswith("127."):
        return addr
    raise AdbPrecheckError(f"无法确定设备 {serial} 的局域网地址，拒绝继续")


def verify_adb_tcp_5555(
    runner: Callable[[Sequence[str]], CommandResult],
    serial: str,
    tcp_probe: Optional[Callable[[str, int], bool]] = None,
):
    """核验 TCP ADB 5555：getprop 为 5555 且目标端口可达；否则抛 AdbPrecheckError。"""
    if not serial or not str(serial).strip():
        raise AdbPrecheckError("serial 不能为空")
    result = runner(["adb", "-s", serial, "shell", "getprop", "service.adb.tcp.port"])
    if result.returncode != 0:
        raise AdbPrecheckError(
            f"读取 service.adb.tcp.port 失败（rc={result.returncode}）：{(result.stderr or '').strip()}"
        )
    port_text = (result.stdout or "").strip()
    if port_text != str(TCP_PORT):
        raise AdbPrecheckError(
            f"设备 TCP ADB 端口未开启（service.adb.tcp.port={port_text or '空'}，需要 {TCP_PORT}）；"
            "未开启网络调试逃生口时拒绝继续激活开机自启锁屏"
        )
    host = _resolve_device_host(runner, serial)
    probe = tcp_probe or _default_tcp_probe
    if not probe(host, TCP_PORT):
        raise AdbPrecheckError(f"目标 {host}:{TCP_PORT} 不可达；ADB 网络调试逃生口未生效，拒绝继续")
    return host


def _merge_accessibility_services(existing_raw: str) -> str:
    """合并既有无障碍服务列表：去空项、保序、追加本应用组件且不重复。"""
    text = (existing_raw or "").strip()
    if text in ("", "null", "None"):
        services = []
    else:
        services = [item for item in text.split(":") if item]
    if ACCESSIBILITY_COMPONENT not in services:
        services.append(ACCESSIBILITY_COMPONENT)
    return ":".join(services)


def provision_device_owner(
    runner: Callable[[Sequence[str]], CommandResult],
    serial: str,
    tcp_probe: Optional[Callable[[str, int], bool]] = None,
):
    """先跑 :5555 前置核验（fail-closed），通过后执行 Device Owner 与无障碍白名单开通命令。

    返回命令结果列表，依次包含 dpm 变更命令、读取既有 enabled_accessibility_services 的
    settings get 命令、合并写入该白名单的 settings put 命令，以及 accessibility_enabled put 命令。
    """
    host = verify_adb_tcp_5555(runner, serial, tcp_probe=tcp_probe)
    outputs = []

    def run_checked(cmd):
        result = runner(cmd)
        if result.returncode != 0:
            raise AdbOpsError(
                f"命令失败：{' '.join(cmd)}（rc={result.returncode}）：{(result.stderr or '').strip()}"
            )
        outputs.append(result)
        return result

    run_checked(["adb", "-s", serial, "shell", "dpm", "set-device-owner", DEVICE_ADMIN_COMPONENT])
    # 先读既有无障碍服务列表，避免覆盖用户已启用的服务；读取失败即 fail-closed。
    current = run_checked([
        "adb", "-s", serial, "shell", "settings", "get", "secure",
        "enabled_accessibility_services",
    ])
    merged = _merge_accessibility_services(current.stdout)
    run_checked([
        "adb", "-s", serial, "shell", "settings", "put", "secure",
        "enabled_accessibility_services", merged,
    ])
    run_checked(["adb", "-s", serial, "shell", "settings", "put", "secure", "accessibility_enabled", "1"])
    print(f"Device Owner 与无障碍白名单已开通（设备 {serial}，逃生口 {host}:{TCP_PORT} 已核验）")
    return outputs


def emergency_unlock(runner: Callable[[Sequence[str]], CommandResult], serial: str):
    """写入逃生标记并广播退出 Kiosk；标记写入失败则不广播。"""
    if not serial or not str(serial).strip():
        raise AdbOpsError("serial 不能为空")
    marker_cmd = ["adb", "-s", serial, "shell", f"echo escape > {ESCAPE_MARKER_PATH}"]
    marker = runner(marker_cmd)
    if marker.returncode != 0:
        raise AdbOpsError(
            f"写入逃生标记失败（rc={marker.returncode}）：{(marker.stderr or '').strip()}"
        )
    broadcast_cmd = [
        "adb", "-s", serial, "shell", "am", "broadcast", "-a", EXIT_KIOSK_ACTION,
        "--es", "reason", "emergency_unlock",
    ]
    broadcast = runner(broadcast_cmd)
    if broadcast.returncode != 0:
        raise AdbOpsError(
            f"广播退出 Kiosk 失败（rc={broadcast.returncode}）：{(broadcast.stderr or '').strip()}"
        )
    print(f"已写入逃生标记 {ESCAPE_MARKER_PATH} 并广播退出 Kiosk（设备 {serial}）")
    return True


def _validate_import_serial(serial: str) -> str:
    """serial 只作 adb 参数使用，仍限制字符集防止参数注入/空白截断。"""
    text = "" if serial is None else str(serial).strip()
    if not text or len(text) > _MAX_ARG_LENGTH or not _SERIAL_RE.match(text):
        raise AdbOpsError("serial 非法")
    return text


def _validate_import_package(package: str) -> str:
    """run-as 参数会经 adb shell 拼接进设备 shell，必须是严格 Android 包名。"""
    text = "" if package is None else str(package).strip()
    if not text or len(text) > _MAX_ARG_LENGTH or not _PACKAGE_RE.match(text):
        raise AdbOpsError("包名非法")
    return text


def _validate_import_remote_tmp(remote_tmp: str) -> str:
    """设备中转路径限制在 /data/local/tmp/ 下的单段安全文件名，禁止 .. 与多余斜杠。"""
    text = "" if remote_tmp is None else str(remote_tmp).strip()
    if (
        not text
        or len(text) > _MAX_ARG_LENGTH
        or not _REMOTE_TMP_RE.match(text)
        or ".." in text
    ):
        raise AdbOpsError("设备临时文件路径非法")
    return text


def import_node_config(
    runner: Callable[[Sequence[str]], CommandResult],
    serial: str,
    local_config_path: str,
    remote_tmp: str = NODE_IMPORT_REMOTE_TMP,
    package: str = PACKAGE_NAME,
):
    """把本地节点导入包经 ADB 写入应用私有 files/node_import.json 并清理设备临时文件。

    - 本地文件只做存在性与大小检查，不读取/打印内容；
    - 步骤：push 到 remote_tmp → run-as mkdir files → run-as cp → run-as chmod 600 → 清理；
    - 无论成功或失败，只要尝试过 push 就执行 rm -f remote_tmp；
    - 输出与异常只含通用中文状态与返回码，绝不包含 stdout/stderr 原文、PSK/PIN/信封字段。
    """
    serial = _validate_import_serial(serial)
    package = _validate_import_package(package)
    remote_tmp = _validate_import_remote_tmp(remote_tmp)
    config_path = str(local_config_path or "").strip()
    if not config_path:
        raise AdbOpsError("本地节点配置文件路径不能为空")
    try:
        info = os.stat(config_path)
    except OSError:
        raise AdbOpsError("本地节点配置文件不存在") from None
    if not os.path.isfile(config_path):
        raise AdbOpsError("本地节点配置文件不可用")
    if info.st_size <= 0 or info.st_size > NODE_IMPORT_MAX_BYTES:
        raise AdbOpsError("本地节点配置文件大小非法")

    push_cmd = ["adb", "-s", serial, "push", config_path, remote_tmp]
    cleanup_cmd = ["adb", "-s", serial, "shell", "rm", "-f", remote_tmp]
    steps = (
        ("创建应用私有目录", ["adb", "-s", serial, "shell", "run-as", package, "mkdir", "-p", "files"]),
        ("复制节点配置", ["adb", "-s", serial, "shell", "run-as", package, "cp", remote_tmp,
                          NODE_IMPORT_APP_REL]),
        ("收紧配置权限", ["adb", "-s", serial, "shell", "run-as", package, "chmod", "600",
                          NODE_IMPORT_APP_REL]),
    )

    push_attempted = False
    pending_error = None
    cleanup_rc = 0
    try:
        push_attempted = True
        result = runner(push_cmd)
        if result.returncode != 0:
            raise AdbOpsError(f"推送节点配置到设备失败（rc={result.returncode}）")
        for step_name, cmd in steps:
            step_result = runner(cmd)
            if step_result.returncode != 0:
                raise AdbOpsError(f"{step_name}失败（rc={step_result.returncode}）")
    except Exception as exc:  # noqa: BLE001 - 统一转入清理后再抛出通用错误
        pending_error = exc
    finally:
        if push_attempted:
            try:
                cleanup_rc = runner(cleanup_cmd).returncode
            except Exception:  # noqa: BLE001 - 清理异常按失败处理但不泄露内容
                cleanup_rc = -1

    if pending_error is not None:
        if isinstance(pending_error, AdbOpsError):
            if cleanup_rc != 0:
                raise AdbOpsError(
                    f"{pending_error}；设备临时文件清理失败（rc={cleanup_rc}）"
                ) from None
            raise pending_error
        if cleanup_rc != 0:
            raise AdbOpsError(f"节点配置导入失败；设备临时文件清理失败（rc={cleanup_rc}）") from None
        raise AdbOpsError("节点配置导入失败（内部错误）") from None
    if cleanup_rc != 0:
        raise AdbOpsError(
            f"设备临时文件清理失败（rc={cleanup_rc}），请手动删除 {remote_tmp}"
        )
    print(f"节点配置已导入设备 {serial}（临时文件已清理）")
    return True


def main(argv=None) -> int:
    configure_stdio()
    parser = argparse.ArgumentParser(
        description="RK3288 助手设备 ADB :5555 前置核验、Device Owner 开通、紧急逃生与节点配置导入"
    )
    parser.add_argument("--adb", default="adb", help="adb 可执行文件路径（默认 adb）")
    sub = parser.add_subparsers(dest="command", required=True)
    for name, help_text in (
        ("verify", "仅核验 :5555 已开启且可达（fail-closed）"),
        ("provision", "核验 :5555 通过后开通 Device Owner 与无障碍白名单"),
        ("emergency-unlock", "写入逃生标记并广播退出 Kiosk"),
        ("import-node-config", "导入节点配对配置并在写入后立即清理设备临时文件"),
    ):
        sub_parser = sub.add_parser(name, help=help_text)
        sub_parser.add_argument("--serial", required=True, help="adb 设备序列号（如 192.168.5.2:5555）")
        if name == "import-node-config":
            sub_parser.add_argument("--config", required=True, help="本地 node_*_import.json 路径")
            sub_parser.add_argument(
                "--package", default=PACKAGE_NAME, help="目标应用包名（默认 com.example.rk3288_opencv）"
            )
    args = parser.parse_args(argv)

    def runner(cmd):
        return default_runner([args.adb] + list(cmd)[1:])

    try:
        if args.command == "verify":
            host = verify_adb_tcp_5555(runner, args.serial)
            print(f"通过：{host}:{TCP_PORT} 已开启且可达（service.adb.tcp.port={TCP_PORT}）")
        elif args.command == "provision":
            provision_device_owner(runner, args.serial)
        elif args.command == "import-node-config":
            import_node_config(runner, args.serial, args.config, package=args.package)
        else:
            emergency_unlock(runner, args.serial)
    except AdbOpsError as exc:
        print(f"错误：{exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
