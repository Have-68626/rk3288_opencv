#!/usr/bin/env python3
"""Windows/Linux 绿色便携包本地打包器（纯 Python 3 标准库）。

流程：可选 cmake preset 构建/复用构建树 -> 安装 COMPONENT vf_portable 到 staging
-> 覆盖启动器/说明/模型占位模板 -> Linux 收集 libopencv_*.so* -> 四道阻断门禁
-> 删除临时 data/ 并复跑门禁 2 -> SHA256SUMS.txt -> .zip/.tar.gz + .sha256。

所有文本显式 UTF-8；不访问网络、不触发 FetchContent、不打印任何 Token/会话链接。
"""

from __future__ import annotations

import argparse
import fnmatch
import hashlib
import json
import os
from pathlib import Path
import posixpath
import re
import secrets
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.error
import urllib.request
import zipfile
from typing import Callable, Optional

ROOT = Path(__file__).resolve().parents[1]
PORTABLE_TEMPLATE_DIR = ROOT / "scripts" / "portable"
MIN_CMAKE_VERSION = (3, 21, 0)
CREATE_NEW_PROCESS_GROUP = 0x00000200

WEIGHT_SUFFIXES = {
    ".param", ".bin", ".onnx", ".pb", ".pbtxt", ".caffemodel", ".tflite", ".pt",
}
ALLOWED_WEIGHT_ASSET = "assets/lbpcascade_frontalface.xml"
FORBIDDEN_DIR_NAMES = {"data", "storage"}
FORBIDDEN_FILE_SUFFIXES = {".key", ".dpapi", ".yml", ".jsonl", ".csv", ".log"}
FORBIDDEN_EXACT_FILENAMES = {"config.json"}

LINUX_REQUIRED_CMAKE_FLAGS = [
    "-DWITH_FFMPEG=OFF",
    "-DWITH_GTK=OFF",
    "-DWITH_QT=OFF",
    "-DWITH_TBB=OFF",
    "-DWITH_VTK=OFF",
    "-DWITH_GSTREAMER=OFF",
    "-DBUILD_JPEG=ON",
    "-DBUILD_PNG=ON",
    "-DBUILD_ZLIB=ON",
    "-DBUILD_WEBP=ON",
]
# 1A 极简依赖补充：避免 libopenjp2 进包与目标机依赖 libtiff/OpenEXR/libdc1394/libgphoto2。
LINUX_EXTRA_CMAKE_FLAGS = [
    "-DWITH_TIFF=OFF",
    "-DWITH_OPENJPEG=OFF",
    "-DWITH_OPENEXR=OFF",
    "-DWITH_1394=OFF",
    "-DWITH_GPHOTO2=OFF",
]
LINUX_SANITIZED_PATH = "/usr/bin:/bin:/usr/sbin:/sbin"

WINDOWS_SYSTEM_DLLS = {
    "kernel32.dll", "user32.dll", "advapi32.dll", "shell32.dll", "shlwapi.dll",
    "gdi32.dll", "comdlg32.dll", "ole32.dll", "oleaut32.dll", "ws2_32.dll",
    "mf.dll", "mfplat.dll", "mfreadwrite.dll", "bcrypt.dll", "crypt32.dll",
    "secur32.dll", "winhttp.dll", "d3d11.dll", "dxgi.dll", "msvcrt.dll",
    "ntdll.dll", "rpcrt4.dll", "psapi.dll", "version.dll", "winmm.dll",
    "imm32.dll", "uxtheme.dll", "dwmapi.dll", "setupapi.dll", "cfgmgr32.dll",
    "iphlpapi.dll", "dnsapi.dll", "credui.dll", "wintrust.dll", "ncrypt.dll",
    "userenv.dll", "wsock32.dll", "mswsock.dll", "oleacc.dll", "comctl32.dll",
    "wtsapi32.dll", "dbghelp.dll", "winspool.drv", "avrt.dll", "mfcore.dll",
    "mfevr.dll", "mfuuid.dll", "propsys.dll", "powrprof.dll", "ucrtbase.dll",
}
WINDOWS_SYSTEM_DLL_PREFIXES = ("api-ms-win-", "ext-ms-win-")

LINUX_FORBIDDEN_LIB_PREFIXES = ("libav", "libgtk", "libtbb", "libopenjp2")
LINUX_SYSTEM_LIB_PATTERNS = [
    "libc.so*", "libm.so*", "libpthread.so*", "libdl.so*", "librt.so*",
    "libstdc++.so*", "libgcc_s.so*", "ld-linux*",
    "libssl.so.3*", "libcrypto.so.3*", "libcurl.so.4*",
    "libnghttp2.so*", "libidn2.so*", "librtmp.so*", "libssh.so*", "libssh2.so*",
    "libpsl.so*", "libgssapi_krb5.so*", "libldap.so*", "liblber.so*",
    "libzstd.so*", "libbrotli*.so*", "libunistring.so*", "libgnutls.so*",
    "libhogweed.so*", "libnettle.so*", "libgmp.so*", "libkrb5*.so*",
    "libk5crypto.so*", "libcom_err.so*", "libsasl2.so*", "libz.so*",
    "liblzma.so*", "libresolv.so*", "libnsl.so*", "libtirpc.so*",
    "libp11-kit.so*", "libffi.so*", "libtasn1.so*", "libgcrypt.so*",
    "libkeyutils.so*", "libcap.so*", "libselinux.so*", "libpcre*.so*",
    "libsystemd.so*", "libsharpyuv.so*", "libatomic.so*",
]

SMOKE_ENV_KEYS_TO_CLEAR = (
    "VF_SERVICE_DATA_DIR", "VF_SERVICE_CONFIG", "RK_WCFR_CONFIG",
    "VF_SERVICE_HTTP_AUTH_TOKEN", "RK_WCFR_HTTP_AUTH_TOKEN",
    "VF_SERVICE_DNN_MODEL", "RK_WCFR_DNN_MODEL",
    "VF_SERVICE_DNN_CONFIG", "RK_WCFR_DNN_CONFIG",
    "VF_SERVICE_HTTP_PORT", "RK_WCFR_HTTP_PORT",
    "VF_SERVICE_POST_URL", "RK_WCFR_POST_URL",
    "VF_ASSISTANT_WEATHER_LAT", "VF_ASSISTANT_WEATHER_LON", "VF_ASSISTANT_WEATHER_CITY",
)
CMAKE_FALSE_VALUES = {"", "0", "OFF", "NO", "FALSE", "N", "IGNORE", "NOTFOUND"}


class PackageError(RuntimeError):
    """打包流程可预期失败（参数、门禁、依赖或工具错误）。"""


def configure_stdio() -> None:
    """强制标准流按 UTF-8 输出，不依赖宿主区域编码。"""
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except (AttributeError, ValueError, OSError):
            pass


def _decode_output(value) -> str:
    if isinstance(value, bytes):
        return value.decode("utf-8", errors="replace")
    return value or ""


def _resolve_path(value: str) -> Path:
    path = Path(value)
    return path if path.is_absolute() else (ROOT / path)


def _linux_clean_env(base: Optional[dict] = None) -> dict[str, str]:
    """Linux 子进程统一净化环境：固定标准 PATH 并清除动态库注入变量。"""
    env = dict(os.environ if base is None else base)
    env["PATH"] = LINUX_SANITIZED_PATH
    env.pop("LD_LIBRARY_PATH", None)
    env.pop("LD_PRELOAD", None)
    return env


def cmake_is_true(value: Optional[str]) -> bool:
    if value is None:
        return False
    return value.strip().upper() not in CMAKE_FALSE_VALUES


def _posix_norm(value) -> str:
    return posixpath.normpath(str(value).replace("\\", "/"))


def _sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


# ── 版本、预设与构建前置 ───────────────────────────────────────────────

def get_cmake_version(env=None) -> tuple[int, int, int]:
    try:
        proc = subprocess.run(
            ["cmake", "--version"],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            env=env,
            timeout=30,
        )
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise PackageError(f"未找到可用的 cmake：{exc}") from exc
    output = _decode_output(proc.stdout)
    match = re.search(r"cmake version (\d+)\.(\d+)\.(\d+)", output)
    if proc.returncode != 0 or not match:
        raise PackageError("无法解析 cmake --version 输出")
    return tuple(int(part) for part in match.groups())  # type: ignore[return-value]


def read_app_build_id(root: Path = ROOT) -> str:
    cmake_lists = Path(root) / "CMakeLists.txt"
    if not cmake_lists.is_file():
        raise PackageError(f"缺少 CMakeLists.txt: {cmake_lists}")
    text = cmake_lists.read_text(encoding="utf-8")
    match = re.search(r'set\s*\(\s*APP_BUILD_ID\s+"([^"]+)"\s*\)', text)
    if not match:
        raise PackageError("CMakeLists.txt 中未找到 APP_BUILD_ID")
    return match.group(1)


def git_short_head(root: Path = ROOT, env=None) -> str:
    try:
        proc = subprocess.run(
            ["git", "-C", str(root), "rev-parse", "--short", "HEAD"],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            env=env,
            timeout=30,
        )
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise PackageError(f"无法调用 git 读取 HEAD：{exc}") from exc
    short = _decode_output(proc.stdout).strip()
    if proc.returncode != 0 or not re.fullmatch(r"[0-9a-fA-F]{4,40}", short):
        raise PackageError("无法通过 git rev-parse --short HEAD 获取提交号")
    return short


def compute_package_name(platform: str, app_build_id: str, git_short: str) -> str:
    tag = {"windows": "win", "linux": "linux"}.get(platform)
    if tag is None:
        raise PackageError(f"不支持的平台: {platform}")
    return f"vf-service-{tag}-x64-{app_build_id}-{git_short}"


def resolve_preset_binary_dir(root: Path, preset: str) -> Path:
    presets_path = Path(root) / "CMakePresets.json"
    if not presets_path.is_file():
        raise PackageError(f"缺少 CMakePresets.json: {presets_path}")
    try:
        data = json.loads(presets_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise PackageError(f"无法解析 CMakePresets.json: {exc}") from exc
    configure_entry = next(
        (item for item in data.get("configurePresets", []) if item.get("name") == preset),
        None,
    )
    if configure_entry is None:
        raise PackageError(f"CMakePresets.json 中不存在配置预设: {preset}")
    build_entry = next(
        (item for item in data.get("buildPresets", []) if item.get("name") == preset),
        None,
    )
    if build_entry is None:
        raise PackageError(f"CMakePresets.json 中不存在构建预设: {preset}")
    binary_dir = configure_entry.get("binaryDir")
    if not binary_dir:
        raise PackageError(f"预设 {preset} 未定义 binaryDir")
    resolved = str(binary_dir).replace("${sourceDir}", Path(root).as_posix())
    return Path(resolved)


def check_linux_opencv_env(env) -> None:
    for key in ("OPENCV_ROOT", "OPENCV_CONTRIB_ROOT"):
        value = str(env.get(key, "") or "").strip()
        if not value:
            raise PackageError(f"Linux --build 需要设置环境变量 {key}")
        if not Path(value).is_dir():
            raise PackageError(f"环境变量 {key} 指向的目录不存在: {value}")


# ── ncnn 校验（禁止 MSVCRT /MD 混链，杜绝 FetchContent）────────────────

def _coff_section_drectve_texts(payload: bytes) -> list[str]:
    if len(payload) < 20:
        return []
    machine, num_sections = struct.unpack_from("<HH", payload, 0)
    if machine not in (0x14C, 0x8664) or num_sections == 0 or num_sections > 4096:
        return []
    if len(payload) < 20 + 40 * num_sections:
        return []
    texts = []
    for index in range(num_sections):
        section = 20 + index * 40
        raw_name = payload[section:section + 8].rstrip(b"\x00")
        name = raw_name.decode("ascii", "replace")
        size_raw = struct.unpack_from("<I", payload, section + 16)[0]
        ptr_raw = struct.unpack_from("<I", payload, section + 20)[0]
        if name == ".drectve" and ptr_raw + size_raw <= len(payload):
            texts.append(payload[ptr_raw:ptr_raw + size_raw].decode("latin1", "replace"))
    return texts


def _extract_coff_drectve_texts(data: bytes) -> list[str]:
    texts: list[str] = []
    if data.startswith(b"!<arch>\n"):
        offset = 8
        while offset + 60 <= len(data):
            header = data[offset:offset + 60]
            try:
                size = int(header[48:58].decode("ascii").strip())
            except (UnicodeDecodeError, ValueError):
                break
            if size < 0:
                break
            payload = data[offset + 60:offset + 60 + size]
            offset += 60 + size + (size & 1)
            member_name = header[:16].decode("latin1").strip()
            if member_name in ("/", "//", "__.SYMDEF", "__.SYMDEF SORTED"):
                continue
            texts.extend(_coff_section_drectve_texts(payload))
        return texts
    texts.extend(_coff_section_drectve_texts(data))
    return texts


def find_msvcrt_linkage(data: bytes) -> list[str]:
    """扫描 COFF `.drectve` 中是否声明 MSVCRT /MD 动态 CRT（与 /MT 静态 CRT 冲突）。"""
    texts = _extract_coff_drectve_texts(data)
    hits: set[str] = set()
    if not texts:
        lowered = data.lower()
        if b"msvcrt" in lowered:
            hits.add("MSVCRT")
        if b"runtimelibrary=md" in lowered:
            hits.add("/MD")
        return sorted(hits)
    for text in texts:
        lowered = text.lower()
        if "msvcrt" in lowered:
            hits.add("MSVCRT")
        if "runtimelibrary=md" in lowered or re.search(r"(?:^|\s)/md[d]?(?=\s|$)", lowered):
            hits.add("/MD")
    return sorted(hits)


_NCNN_TARGET_ADD_RE = re.compile(
    r"\badd_library\s*\(\s*ncnn(?:\s*::\s*ncnn)?(?=\s|\))", re.IGNORECASE
)
_NCNN_TARGET_NAMESPACE_RE = re.compile(r"\bncnn\s*::\s*ncnn\b", re.IGNORECASE)
_IMPORTED_LOCATION_RELEASE_RE = re.compile(
    r"\bIMPORTED_LOCATION_RELEASE\s+(?:\"([^\"]+)\"|([^\s\)]+))", re.IGNORECASE
)
_IMPORTED_LOCATION_RE = re.compile(
    r"\bIMPORTED_LOCATION\s+(?:\"([^\"]+)\"|([^\s\)]+))", re.IGNORECASE
)
_IMPORT_PREFIX_COMPONENT_RE = re.compile(
    r"get_filename_component\s*\(\s*_IMPORT_PREFIX\b[^)]*\bPATH\s*\)", re.IGNORECASE
)


def _read_ncnn_cmake_files(config_path: Path) -> list[tuple[Path, str]]:
    config_dir = config_path.parent
    files: list[tuple[Path, str]] = []
    try:
        candidates = sorted(config_dir.rglob("*.cmake"), key=lambda item: str(item))
        for path in candidates:
            if not path.is_file():
                continue
            files.append((path, path.read_text(encoding="utf-8", errors="replace")))
    except OSError as exc:
        raise PackageError(f"读取 ncnn CMake 配置失败: {config_dir}: {exc}") from exc
    return files


def _cmake_defines_ncnn_target(text: str) -> bool:
    return bool(_NCNN_TARGET_ADD_RE.search(text) or _NCNN_TARGET_NAMESPACE_RE.search(text))


def _resolve_cmake_import_path(
    raw: str,
    source_file: Path,
    config_dir: Path,
    base: Path,
    cmake_files: list[tuple[Path, str]],
) -> Optional[Path]:
    value = raw.strip()
    if len(value) >= 2 and value[0] == '"' and value[-1] == '"':
        value = value[1:-1]
    value = value.replace("\\", "/")
    file_dir = Path(source_file).resolve().parent
    config_dir = Path(config_dir).resolve()
    base = Path(base).resolve()
    for variable, replacement in (
        ("${CMAKE_CURRENT_LIST_DIR}", str(file_dir)),
        ("${CMAKE_CURRENT_SOURCE_DIR}", str(file_dir)),
    ):
        value = value.replace(variable, replacement)

    prefix_candidates: list[Path] = []
    component_count = 0
    for _path, text in cmake_files:
        component_count += len(_IMPORT_PREFIX_COMPONENT_RE.findall(text))
    if component_count > 0:
        prefix = file_dir
        for _ in range(component_count):
            prefix = prefix.parent
        prefix_candidates.append(prefix)
    prefix_candidates.extend([base, config_dir, *config_dir.parents])
    unique_prefixes: list[Path] = []
    seen: set[str] = set()
    for prefix in prefix_candidates:
        key = os.path.normcase(os.path.abspath(str(prefix)))
        if key not in seen:
            seen.add(key)
            unique_prefixes.append(prefix)

    if "${_IMPORT_PREFIX}" in value:
        built: list[Path] = []
        for prefix in unique_prefixes:
            expanded = value.replace("${_IMPORT_PREFIX}", str(prefix))
            if "${" in expanded:
                continue
            candidate = Path(expanded)
            if not candidate.is_absolute():
                candidate = prefix / candidate
            built.append(candidate.resolve())
        for candidate in built:
            if candidate.is_file():
                return candidate
        return built[0] if built else None
    if "${" in value:
        return None
    candidate = Path(value)
    if candidate.is_absolute():
        return candidate.resolve()
    for root in (file_dir, base, config_dir):
        possible = root / candidate
        if possible.is_file():
            return possible.resolve()
    return (file_dir / candidate).resolve()


def _find_ncnn_release_lib(
    cmake_files: list[tuple[Path, str]],
    config_path: Path,
    base: Path,
) -> tuple[bool, Optional[Path]]:
    for pattern in (_IMPORTED_LOCATION_RELEASE_RE, _IMPORTED_LOCATION_RE):
        for source_file, text in cmake_files:
            for match in pattern.finditer(text):
                raw = match.group(1) or match.group(2) or ""
                if "ncnn.lib" not in raw.replace("\\", "/").lower():
                    continue
                resolved = _resolve_cmake_import_path(
                    raw, source_file, config_path.parent, base, cmake_files
                )
                return True, resolved
    return False, None


def validate_ncnn_dir(ncnn_dir: Optional[str], platform: str):
    """校验 NCNN_DIR：目录存在、配置定义 ncnn 目标；Windows 另校验实际链接 ncnn.lib 无 MSVCRT 混链。"""
    if not ncnn_dir or not str(ncnn_dir).strip():
        raise PackageError("--with-ncnn 需要设置有效的 NCNN_DIR 环境变量（当前缺失）")
    base = Path(ncnn_dir)
    if not base.is_dir():
        raise PackageError(f"NCNN_DIR 目录不存在: {ncnn_dir}")
    config_path = None
    for candidate in (
        base / "ncnnConfig.cmake",
        base / "lib" / "cmake" / "ncnn" / "ncnnConfig.cmake",
    ):
        if candidate.is_file():
            config_path = candidate
            break
    if config_path is None:
        for found in base.rglob("ncnnConfig.cmake"):
            if found.is_file():
                config_path = found
                break
    if config_path is None:
        raise PackageError(f"NCNN_DIR 下未找到 ncnnConfig.cmake: {ncnn_dir}")
    cmake_files = _read_ncnn_cmake_files(config_path)
    if not any(_cmake_defines_ncnn_target(text) for _path, text in cmake_files):
        raise PackageError(
            f"ncnn CMake 配置未定义 ncnn 或 ncnn::ncnn 目标: {config_path.parent}"
        )

    lib_candidates: list[Path] = []
    seen_libs: set[str] = set()

    def add_candidate(path: Path) -> None:
        if not path.is_file():
            return
        key = os.path.normcase(os.path.abspath(str(path)))
        if key not in seen_libs:
            seen_libs.add(key)
            lib_candidates.append(path)

    add_candidate(base / "ncnn.lib")
    add_candidate(base / "lib" / "ncnn.lib")
    for found in sorted(base.rglob("ncnn.lib"), key=lambda item: str(item)):
        add_candidate(found)
    lib_candidates.sort(key=lambda item: str(item))
    selected_lib = lib_candidates[0] if lib_candidates else None
    if platform == "windows":
        if not lib_candidates:
            raise PackageError(f"NCNN_DIR 下未找到 ncnn.lib（Windows 需校验静态 CRT 一致性）: {ncnn_dir}")
        declared_release, release_lib = _find_ncnn_release_lib(cmake_files, config_path, base)
        scan_candidates = lib_candidates
        if declared_release and release_lib is not None:
            if not release_lib.is_file():
                raise PackageError(f"ncnn 配置声明的 Release 导入库不存在: {release_lib}")
            scan_candidates = [release_lib]
            selected_lib = release_lib
        for candidate in scan_candidates:
            hits = find_msvcrt_linkage(candidate.read_bytes())
            if hits:
                try:
                    label = candidate.relative_to(base).as_posix()
                except ValueError:
                    label = candidate.name
                raise PackageError(
                    f"ncnn.lib 检测到 MSVCRT /MD 混链，与项目静态 CRT /MT 不匹配: {label}（{', '.join(hits)}）"
                )
    return base, config_path, selected_lib


def _read_cmake_cache(build_dir: Path) -> dict[str, str]:
    cache = Path(build_dir) / "CMakeCache.txt"
    if not cache.is_file():
        raise PackageError(f"构建树缺少 CMakeCache.txt: {build_dir}")
    values: dict[str, str] = {}
    for line in cache.read_text(encoding="utf-8", errors="replace").splitlines():
        match = re.match(r"^([A-Za-z0-9_.-]+)(?::[A-Za-z0-9_]+)?=(.*)$", line)
        if match:
            values[match.group(1)] = match.group(2).strip()
    return values


def _path_within(child: Path, parent: Path) -> bool:
    try:
        child_abs = os.path.normcase(os.path.abspath(str(Path(child).resolve(strict=False))))
        parent_abs = os.path.normcase(os.path.abspath(str(Path(parent).resolve(strict=False))))
        return os.path.commonpath([child_abs, parent_abs]) == parent_abs
    except (OSError, ValueError):
        return False


def validate_ncnn_build_cache(build_dir: Path, expect_enabled: bool, ncnn_root: Optional[Path] = None) -> None:
    """校验构建树 CMakeCache：防旧缓存残留 ON 或 find_package 静默降级。"""
    cache = _read_cmake_cache(Path(build_dir))
    enabled = cmake_is_true(cache.get("RK_ENABLE_NCNN"))
    if not expect_enabled:
        if enabled:
            raise PackageError(
                "构建树 CMakeCache.txt 中 RK_ENABLE_NCNN 已启用，但本次未传 --with-ncnn；"
                "请显式追加 --with-ncnn 并设置有效 NCNN_DIR，或改用关闭 ncnn 的构建树"
            )
        return
    if not enabled:
        raise PackageError(
            "构建树 CMakeCache.txt 中 RK_ENABLE_NCNN 未启用（需要 RK_ENABLE_NCNN:BOOL=ON），拒绝静默降级"
        )
    cache_ncnn_dir = (cache.get("ncnn_DIR") or "").strip()
    if not cache_ncnn_dir or "notfound" in cache_ncnn_dir.lower():
        raise PackageError("构建树 CMakeCache.txt 中 ncnn_DIR 缺失或为 NOTFOUND，ncnn 未被实际找到")
    cached_path = Path(cache_ncnn_dir)
    if not cached_path.is_dir():
        raise PackageError(f"构建树 CMakeCache.txt 中 ncnn_DIR 目录不存在: {cache_ncnn_dir}")
    if ncnn_root is not None and not _path_within(cached_path, Path(ncnn_root)):
        raise PackageError(
            f"构建树 CMakeCache.txt 中 ncnn_DIR={cache_ncnn_dir} 不在本次 NCNN_DIR={ncnn_root} 内"
        )


# ── PE32+ 解析与门禁 3（Windows）────────────────────────────────────

def parse_pe32_plus_imports(data: bytes) -> list[str]:
    if len(data) < 0x40 or data[:2] != b"MZ":
        raise PackageError("缺少 MZ 头")
    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    if e_lfanew + 24 > len(data) or data[e_lfanew:e_lfanew + 4] != b"PE\0\0":
        raise PackageError("缺少 PE 签名")
    coff = e_lfanew + 4
    machine, num_sections = struct.unpack_from("<HH", data, coff)
    if machine != 0x8664:
        raise PackageError(f"非 PE32+ 机器类型: 0x{machine:04x}")
    size_optional = struct.unpack_from("<H", data, coff + 16)[0]
    optional = coff + 20
    if size_optional < 112 or optional + size_optional > len(data):
        raise PackageError("PE32+ 可选头越界")
    magic = struct.unpack_from("<H", data, optional)[0]
    if magic != 0x20B:
        raise PackageError(f"非 PE32+ 可选头 magic: 0x{magic:04x}")
    num_rva = struct.unpack_from("<I", data, optional + 108)[0]
    import_rva = 0
    import_size = 0
    if num_rva > 1:
        if size_optional < 128:
            raise PackageError("PE32+ 数据目录越界")
        import_rva, import_size = struct.unpack_from("<II", data, optional + 112 + 8)

    section_table = optional + size_optional
    if section_table + num_sections * 40 > len(data):
        raise PackageError("节表越界")
    sections = []
    for index in range(num_sections):
        offset = section_table + index * 40
        virtual_size, virtual_addr, raw_size, raw_ptr = struct.unpack_from(
            "<IIII", data, offset + 8
        )
        sections.append((virtual_addr, max(virtual_size, raw_size), raw_ptr, raw_size))

    def rva_to_offset(rva: int) -> int:
        for virtual_addr, span, raw_ptr, raw_size in sections:
            if virtual_addr <= rva < virtual_addr + span:
                delta = rva - virtual_addr
                if delta >= raw_size:
                    raise PackageError(f"RVA 0x{rva:x} 指向未映射数据")
                file_offset = raw_ptr + delta
                if file_offset >= len(data):
                    raise PackageError(f"RVA 0x{rva:x} 超出文件范围")
                return file_offset
        raise PackageError(f"无法映射 RVA 0x{rva:x}")

    def read_cstr(rva: int, max_len: int = 512) -> str:
        start = rva_to_offset(rva)
        end = data.find(b"\x00", start, min(len(data), start + max_len))
        if end < 0:
            raise PackageError("导入 DLL 名称未终止或过长")
        raw = data[start:end]
        try:
            return raw.decode("ascii")
        except UnicodeDecodeError:
            return raw.decode("latin1")

    if import_rva == 0 or import_size == 0:
        return []
    offset = rva_to_offset(import_rva)
    imports: list[str] = []
    count = 0
    while True:
        if offset + 20 > len(data):
            raise PackageError("导入描述符越界")
        descriptor = data[offset:offset + 20]
        if descriptor == b"\x00" * 20:
            break
        count += 1
        if count > 4096:
            raise PackageError("导入描述符数量异常")
        name_rva = struct.unpack_from("<I", descriptor, 12)[0]
        if name_rva == 0:
            raise PackageError("导入描述符缺少 DLL 名称")
        imports.append(read_cstr(name_rva))
        offset += 20
    return imports


def check_gate3_windows(staging: Path) -> list[str]:
    staging = Path(staging)
    violations: list[str] = []
    root_entries: dict[str, Path] = {}
    if staging.is_dir():
        for entry in staging.iterdir():
            if entry.is_file():
                root_entries[entry.name.lower()] = entry
    targets: list[tuple[str, Path]] = []
    for exe_name in ("win_local_service.exe", "vf_service_guard.exe"):
        path = root_entries.get(exe_name.lower())
        if path is None:
            violations.append(f"缺少必需可执行文件: {exe_name}")
        else:
            targets.append((exe_name, path))
    for root, dirs, files in os.walk(staging):
        dirs.sort()
        files.sort()
        for name in files:
            if name.lower().endswith(".dll"):
                path = Path(root) / name
                rel = path.relative_to(staging).as_posix()
                targets.append((rel, path))
    for label, path in targets:
        try:
            data = path.read_bytes()
            imports = parse_pe32_plus_imports(data)
        except (OSError, PackageError) as exc:
            violations.append(f"{label}: 无法解析 PE32+ 导入表（{exc}）")
            continue
        for dll in imports:
            lowered = dll.lower()
            if lowered in WINDOWS_SYSTEM_DLLS or lowered.startswith(WINDOWS_SYSTEM_DLL_PREFIXES):
                continue
            if lowered not in root_entries:
                violations.append(f"{label}: 缺少包根依赖 DLL {dll}")
    return sorted(set(violations))


# ── 门禁 1 / 2 ───────────────────────────────────────────────────────

def check_gate1_model_weights(staging: Path) -> list[str]:
    staging = Path(staging)
    if not staging.is_dir():
        return [f"staging 目录不存在: {staging}"]
    violations = []
    for root, dirs, files in os.walk(staging):
        dirs.sort()
        files.sort()
        for name in files:
            path = Path(root) / name
            rel = path.relative_to(staging).as_posix()
            if rel.lower() == ALLOWED_WEIGHT_ASSET:
                continue
            if path.suffix.lower() in WEIGHT_SUFFIXES:
                violations.append(rel)
    return sorted(set(violations))


def check_gate2_runtime_state(staging: Path) -> list[str]:
    staging = Path(staging)
    if not staging.is_dir():
        return [f"staging 目录不存在: {staging}"]
    violations = []
    for root, dirs, files in os.walk(staging):
        dirs.sort()
        files.sort()
        root_path = Path(root)
        for name in dirs:
            if name.lower() in FORBIDDEN_DIR_NAMES:
                rel = (root_path / name).relative_to(staging).as_posix()
                violations.append(rel + "/")
        for name in files:
            path = root_path / name
            rel = path.relative_to(staging).as_posix()
            parts = [part.lower() for part in rel.split("/")]
            lowered = name.lower()
            if any(part in FORBIDDEN_DIR_NAMES for part in parts[:-1]):
                violations.append(rel)
            elif (
                lowered in FORBIDDEN_EXACT_FILENAMES
                or lowered in FORBIDDEN_DIR_NAMES
                or path.suffix.lower() in FORBIDDEN_FILE_SUFFIXES
            ):
                violations.append(rel)
    return sorted(set(violations))


# ── 门禁 3（Linux）────────────────────────────────────────────────────

def _find_tool(name: str) -> str:
    if os.name != "nt":
        for candidate in (f"/usr/bin/{name}", f"/bin/{name}", f"/usr/sbin/{name}"):
            if os.path.isfile(candidate) and os.access(candidate, os.X_OK):
                return candidate
        found = shutil.which(name, path=LINUX_SANITIZED_PATH)
        if found:
            return found
    return shutil.which(name) or name


def _gate_tool_env() -> dict[str, str]:
    env = _linux_clean_env()
    env["LC_ALL"] = "C"
    env["LANG"] = "C"
    return env


def _default_runner(cmd, cwd=None, env=None, timeout=180):
    try:
        proc = subprocess.run(
            cmd,
            cwd=str(cwd) if cwd else None,
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=timeout,
        )
        return (
            proc.returncode,
            proc.stdout.decode("utf-8", errors="replace"),
            proc.stderr.decode("utf-8", errors="replace"),
        )
    except (OSError, subprocess.TimeoutExpired) as exc:
        return 127, "", str(exc)


def _is_whitelisted_linux_lib(basename: str) -> bool:
    lowered = basename.lower()
    return any(fnmatch.fnmatchcase(lowered, pattern) for pattern in LINUX_SYSTEM_LIB_PATTERNS)


def _check_linux_lib_entry(libname: str, raw_path: str, staging_low: str, root_low: str) -> list[str]:
    path_norm = _posix_norm(raw_path)
    path_low = path_norm.lower()
    basename_low = posixpath.basename(path_norm).lower()
    lib_low = libname.lower()
    for prefix in LINUX_FORBIDDEN_LIB_PREFIXES:
        if basename_low.startswith(prefix) or lib_low.startswith(prefix):
            return [f"禁止的库依赖: {libname} -> {raw_path}"]

    staging_lib_prefix = staging_low.rstrip("/") + "/lib/"
    staging_prefix = staging_low.rstrip("/") + "/"
    if path_low.startswith(staging_lib_prefix):
        if basename_low.startswith("libopencv_"):
            return []
        return [f"staging lib 下存在非 OpenCV 库: {libname} -> {raw_path}"]
    if path_low.startswith(staging_prefix) or path_low == staging_low:
        return [f"依赖解析到 staging 非 lib 路径: {libname} -> {raw_path}"]

    if "/cache/builds/" in path_low or path_low.startswith("cache/builds/"):
        return [f"依赖泄漏到构建树: {libname} -> {raw_path}"]
    if root_low and (path_low == root_low or path_low.startswith(root_low.rstrip("/") + "/")):
        return [f"依赖泄漏到源码树: {libname} -> {raw_path}"]

    host_prefixes = ("/lib/", "/lib64/", "/usr/lib/", "/usr/lib64/")
    if not path_low.startswith(host_prefixes):
        return [f"依赖不在系统库目录或 staging/lib: {libname} -> {raw_path}"]
    if not _is_whitelisted_linux_lib(basename_low):
        return [f"非白名单系统库: {libname} -> {raw_path}"]
    return []


def parse_ldd_output(text: str, staging, root=None) -> list[str]:
    staging_low = _posix_norm(staging).lower()
    root_low = _posix_norm(root).lower() if root is not None else ""
    violations: list[str] = []
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        if line.startswith("linux-vdso.so") or line.startswith("linux-gate.so"):
            continue
        if "=>" in line:
            left, right = line.split("=>", 1)
            libname = left.strip()
            rest = right.strip()
            if rest.startswith("not found") or "not found" in rest:
                violations.append(f"ldd 未找到依赖: {libname}")
                continue
            raw_path = rest.split(" (", 1)[0].strip()
            if not raw_path:
                violations.append(f"ldd 行缺少解析路径: {line}")
                continue
        else:
            raw_path = line.split(" (", 1)[0].strip()
            libname = posixpath.basename(raw_path.replace("\\", "/"))
            if not raw_path or not raw_path.startswith("/"):
                continue
        violations.extend(_check_linux_lib_entry(libname, raw_path, staging_low, root_low))
    return violations


def check_linux_binary_runpath(readelf_output: str, root=None) -> list[str]:
    root_low = _posix_norm(root).lower() if root is not None else ""
    violations: list[str] = []
    found_tag = False
    for line in readelf_output.splitlines():
        if "(RUNPATH)" not in line and "(RPATH)" not in line:
            continue
        found_tag = True
        match = re.search(r"\[([^\]]*)\]", line)
        if not match:
            violations.append("RUNPATH/RPATH 行缺少方括号列表")
            continue
        content = match.group(1)
        tokens = [token.strip() for token in content.split(":") if token.strip()]
        if "$ORIGIN/lib" not in tokens:
            violations.append(f"RUNPATH/RPATH 未精确包含 $ORIGIN/lib: [{content}]")
        invalid_tokens = [token for token in tokens if token != "$ORIGIN/lib"]
        if invalid_tokens:
            violations.append(
                f"RUNPATH/RPATH 含 $ORIGIN/lib 之外的路径: [{content}]"
            )
        for token in tokens:
            norm = _posix_norm(token).lower()
            if "cache/builds" in norm or (
                root_low and (norm == root_low or norm.startswith(root_low.rstrip("/") + "/"))
            ):
                violations.append(f"RUNPATH/RPATH 含有构建树或源码树路径: [{content}]")
                break
    if not found_tag:
        violations.append("linux_local_service 缺少 RUNPATH/RPATH ($ORIGIN/lib)")
    return violations


def check_gate3_linux(staging: Path, runner=None, root=None) -> list[str]:
    staging = Path(staging)
    runner = runner or _default_runner
    root = ROOT if root is None else root
    binary = staging / "linux_local_service"
    if not binary.is_file():
        return ["缺少必需可执行文件: linux_local_service"]
    violations: list[str] = []
    env = _gate_tool_env()
    readelf = _find_tool("readelf")
    rc, out, _err = runner([readelf, "-d", str(binary)], str(staging), env)
    if rc != 0:
        violations.append(f"readelf -d 执行失败 rc={rc}")
    else:
        violations.extend(check_linux_binary_runpath(out, root))
    ldd = _find_tool("ldd")
    rc, out, _err = runner([ldd, str(binary)], str(staging), env)
    if rc != 0:
        violations.append(f"ldd 执行失败 rc={rc}")
    violations.extend(parse_ldd_output(out, staging, root))
    return violations


# ── Linux OpenCV 运行时库收集 ────────────────────────────────────────

def find_opencv_lib_dir(build_dir: Path) -> Path:
    build_dir = Path(build_dir)
    for candidate in (build_dir / "opencv" / "lib", build_dir / "lib"):
        if candidate.is_dir():
            try:
                if any(entry.name.startswith("libopencv_") for entry in candidate.iterdir()):
                    return candidate
            except OSError:
                continue
    for root, dirs, files in os.walk(build_dir):
        dirs[:] = sorted(d for d in dirs if d not in ("CMakeFiles", ".git", "_deps"))
        if any(name.startswith("libopencv_core") and ".so" in name for name in files):
            return Path(root)
    raise PackageError(f"未在构建树中找到 libopencv_*.so*: {build_dir}")


def _readelf_needed(runner, env, binary: Path) -> list[str]:
    readelf = _find_tool("readelf")
    rc, out, _err = runner([readelf, "-d", str(binary)], None, env)
    if rc != 0:
        raise PackageError(f"readelf -d 执行失败（rc={rc}）: {binary.name}")
    return re.findall(r"\(NEEDED\)\s+Shared library:\s+\[([^\]]+)\]", out)


def _validate_elf64_x86_64_header(data: bytes) -> None:
    if len(data) < 64 or data[:4] != b"\x7fELF":
        raise PackageError("非 ELF64 文件（缺少 ELF 魔数或头部过短）")
    if data[4] != 2 or data[5] != 1:
        raise PackageError("非 ELF64 小端文件（EI_CLASS/EI_DATA 不匹配）")
    _e_type, e_machine = struct.unpack_from("<HH", data, 16)
    if e_machine != 0x3E:
        raise PackageError(f"非 x86_64 ELF64 文件（e_machine=0x{e_machine:x}）")


def _elf_vaddr_to_file_offset(loads, vaddr: int, size: int, file_size: int) -> Optional[int]:
    for seg_vaddr, seg_filesz, seg_offset in loads:
        if seg_vaddr <= vaddr and vaddr - seg_vaddr + size <= seg_filesz:
            offset = seg_offset + (vaddr - seg_vaddr)
            if offset + size <= file_size:
                return offset
            return None
    return None


def _elf_dynstr_bounds(
    data: bytes,
    strtab_offset: Optional[int],
    strsz: Optional[int],
    value: int,
    label: str,
):
    if strtab_offset is None or strsz is None:
        raise PackageError(f"ELF64 动态字符串表缺失（{label}）")
    if value >= strsz:
        raise PackageError(f"{label} 偏移越界")
    start = strtab_offset + value
    end = data.find(b"\x00", start, strtab_offset + strsz)
    if end < 0:
        raise PackageError(f"{label} 字符串未终止")
    return start, end


def _patch_elf64_runpath_via_phdr(data: bytes) -> Optional[bytes]:
    e_phoff = struct.unpack_from("<Q", data, 32)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, 54)
    if e_phoff == 0 or e_phnum == 0:
        return None
    if e_phentsize < 56:
        raise PackageError("ELF64 程序头表项大小无效")
    if e_phoff + e_phentsize * e_phnum > len(data):
        raise PackageError("ELF64 程序头表越界")
    loads: list[tuple[int, int, int]] = []
    dynamics: list[tuple[int, int]] = []
    for index in range(e_phnum):
        offset = e_phoff + index * e_phentsize
        p_type, _flags, p_offset, p_vaddr, _paddr, p_filesz, _memsz, _align = struct.unpack_from(
            "<IIQQQQQQ", data, offset
        )
        if p_type == 0:
            continue
        if p_offset + p_filesz > len(data):
            raise PackageError("ELF64 程序段数据越界")
        if p_type == 1:  # PT_LOAD
            loads.append((p_vaddr, p_filesz, p_offset))
        elif p_type == 2:  # PT_DYNAMIC
            if p_filesz == 0:
                raise PackageError("ELF64 PT_DYNAMIC 段大小无效")
            dynamics.append((p_offset, p_filesz))
    if not dynamics:
        return None
    if not loads:
        raise PackageError("ELF64 缺少 PT_LOAD 段，无法映射动态字符串表")

    patched_data = bytearray(data)
    patched = False
    any_runpath_tag = False
    needed_deps: list[str] = []
    for dyn_offset, dyn_size in dynamics:
        entries: list[tuple[int, int]] = []
        for index in range(dyn_size // 16):
            entry_offset = dyn_offset + index * 16
            if entry_offset + 16 > dyn_offset + dyn_size or entry_offset + 16 > len(data):
                raise PackageError("PT_DYNAMIC 条目越界")
            tag, value = struct.unpack_from("<qQ", data, entry_offset)
            if tag == 0:
                break
            entries.append((tag, value))
        string_tag_present = any(tag in (1, 15, 29) for tag, _value in entries)
        strtab_vaddr = None
        strsz = None
        for tag, value in entries:
            if tag == 5:  # DT_STRTAB
                strtab_vaddr = value
            elif tag == 10:  # DT_STRSZ
                strsz = value
        strtab_offset = None
        if string_tag_present:
            if strtab_vaddr is None or strsz is None or strsz == 0:
                raise PackageError("ELF64 动态段缺少有效的 DT_STRTAB/DT_STRSZ")
            strtab_offset = _elf_vaddr_to_file_offset(loads, strtab_vaddr, strsz, len(data))
            if strtab_offset is None:
                raise PackageError("ELF64 DT_STRTAB 未映射到 PT_LOAD 文件范围")
        for tag, value in entries:
            if tag == 1:  # DT_NEEDED
                start, end = _elf_dynstr_bounds(
                    data, strtab_offset, strsz, value, "DT_NEEDED 字符串"
                )
                needed_deps.append(data[start:end].decode("latin1"))
            elif tag in (15, 29):  # DT_RPATH / DT_RUNPATH
                any_runpath_tag = True
                start, end = _elf_dynstr_bounds(
                    data, strtab_offset, strsz, value, "DT_RUNPATH/DT_RPATH"
                )
                old_size = end - start + 1
                replacement = b"$ORIGIN"
                if old_size < len(replacement) + 1:
                    raise PackageError("DT_RUNPATH/DT_RPATH 字符串过短，无法原地补丁为 $ORIGIN")
                patched_data[start:end + 1] = replacement + b"\x00" * (old_size - len(replacement))
                patched = True
    if not any_runpath_tag:
        opencv_deps = [dep for dep in needed_deps if dep.startswith("libopencv_")]
        if opencv_deps:
            raise PackageError(
                f"ELF64 库缺少 DT_RUNPATH/DT_RPATH 且 NEEDED 依赖 {opencv_deps[0]}，"
                "无法原地合成 $ORIGIN RUNPATH"
            )
        return bytes(data)
    return bytes(patched_data) if patched else bytes(data)


def _patch_elf64_runpath_via_shdr(data: bytes) -> bytes:
    e_shoff = struct.unpack_from("<Q", data, 40)[0]
    e_shentsize, e_shnum, _e_shstrndx = struct.unpack_from("<HHH", data, 58)
    if e_shoff == 0 or e_shnum == 0 or e_shentsize < 64:
        raise PackageError("ELF64 缺少有效节表")
    if e_shoff + e_shentsize * e_shnum > len(data):
        raise PackageError("ELF64 节表越界")
    sections = []
    for index in range(e_shnum):
        offset = e_shoff + index * e_shentsize
        sh_name, sh_type = struct.unpack_from("<II", data, offset)
        sh_flags, sh_addr, sh_offset, sh_size = struct.unpack_from("<QQQQ", data, offset + 8)
        sh_link, sh_info = struct.unpack_from("<II", data, offset + 40)
        sh_addralign, sh_entsize = struct.unpack_from("<QQ", data, offset + 48)
        if sh_type not in (0, 8) and sh_offset + sh_size > len(data):
            raise PackageError("ELF64 节数据越界")
        sections.append((sh_type, sh_offset, sh_size, sh_link))
    dynamic_sections = [section for section in sections if section[0] == 6]
    if not dynamic_sections:
        raise PackageError("ELF64 缺少 SHT_DYNAMIC 节")
    patched_data = bytearray(data)
    patched = False
    any_runpath_tag = False
    needed_deps: list[str] = []
    for _sh_type, dyn_offset, dyn_size, str_index in dynamic_sections:
        if str_index >= len(sections):
            raise PackageError("SHT_DYNAMIC 的 sh_link 越界")
        str_type, str_offset, str_size, _str_link = sections[str_index]
        if str_type != 3 or str_offset + str_size > len(data):
            raise PackageError("SHT_DYNAMIC 链接的字符串表无效")
        entries: list[tuple[int, int]] = []
        for index in range(dyn_size // 16):
            entry_offset = dyn_offset + index * 16
            if entry_offset + 16 > len(data):
                raise PackageError("SHT_DYNAMIC 条目越界")
            tag, value = struct.unpack_from("<qQ", data, entry_offset)
            if tag == 0:
                break
            entries.append((tag, value))
        for tag, value in entries:
            if tag == 1:  # DT_NEEDED
                start, end = _elf_dynstr_bounds(
                    data, str_offset, str_size, value, "DT_NEEDED 字符串"
                )
                needed_deps.append(data[start:end].decode("latin1"))
            elif tag in (15, 29):  # DT_RPATH / DT_RUNPATH
                any_runpath_tag = True
                start, end = _elf_dynstr_bounds(
                    data, str_offset, str_size, value, "DT_RUNPATH/DT_RPATH"
                )
                old_size = end - start + 1
                replacement = b"$ORIGIN"
                if old_size < len(replacement) + 1:
                    raise PackageError("DT_RUNPATH/DT_RPATH 字符串过短，无法原地补丁为 $ORIGIN")
                patched_data[start:end + 1] = replacement + b"\x00" * (old_size - len(replacement))
                patched = True
    if not any_runpath_tag:
        opencv_deps = [dep for dep in needed_deps if dep.startswith("libopencv_")]
        if opencv_deps:
            raise PackageError(
                f"ELF64 库缺少 DT_RUNPATH/DT_RPATH 且 NEEDED 依赖 {opencv_deps[0]}，"
                "无法原地合成 $ORIGIN RUNPATH"
            )
        return bytes(data)
    return bytes(patched_data) if patched else bytes(data)


def patch_elf64_runpath_bytes(data: bytes) -> bytes:
    """把 ELF64 x86_64 共享库中现存 DT_RUNPATH/DT_RPATH 原地改写为 $ORIGIN 并零填充。

    优先解析程序头（PT_LOAD/PT_DYNAMIC）以支持剥离节表的库，无程序头时回退节表；
    无 RUNPATH/RPATH 且 NEEDED 不含 libopencv_* 时原样返回，含 libopencv_* 时 fail-safe 报错。
    """
    _validate_elf64_x86_64_header(data)
    phdr_result = _patch_elf64_runpath_via_phdr(data)
    if phdr_result is not None:
        return phdr_result
    return _patch_elf64_runpath_via_shdr(data)


def patch_elf64_runpath_file(path: Path) -> bool:
    original = Path(path).read_bytes()
    patched = patch_elf64_runpath_bytes(original)
    if patched != original:
        Path(path).write_bytes(patched)
        return True
    return False


def _validate_relative_symlink(source: Path, lib_dir: Path) -> str:
    try:
        target = os.readlink(source)
    except OSError as exc:
        raise PackageError(f"无法读取软链目标: {source.name}: {exc}") from exc
    if (
        target.startswith("/")
        or target.startswith("\\")
        or os.path.isabs(target)
        or re.match(r"^[A-Za-z]:", target)
    ):
        raise PackageError(f"拒绝绝对软链目标: {source.name} -> {target}")
    normalized = posixpath.normpath(target.replace("\\", "/"))
    if normalized in (".", "..") or normalized.startswith("../"):
        raise PackageError(f"拒绝逃逸出 lib 目录的软链: {source.name} -> {target}")
    candidate = lib_dir / normalized
    if not (candidate.exists() or candidate.is_symlink()):
        raise PackageError(f"软链目标缺失: {source.name} -> {target}")
    try:
        lib_root = lib_dir.resolve(strict=True)
        resolved = candidate.resolve(strict=True)
    except (OSError, RuntimeError) as exc:
        raise PackageError(f"软链目标缺失或循环: {source.name} -> {target}") from exc
    if resolved != lib_root and lib_root not in resolved.parents:
        raise PackageError(f"软链目标逃逸出 lib 目录: {source.name} -> {target}")
    return target


def collect_linux_opencv_libs(staging: Path, build_dir: Path, runner=None) -> int:
    staging = Path(staging)
    build_dir = Path(build_dir)
    runner = runner or _default_runner
    cache = _read_cmake_cache(build_dir)
    if not cmake_is_true(cache.get("BUILD_SHARED_LIBS", "OFF")):
        print("OpenCV=static (0 bundled libs)")
        return 0
    binary = staging / "linux_local_service"
    if not binary.is_file():
        raise PackageError("staging 缺少 linux_local_service，无法扫描 OpenCV 依赖")
    lib_dir = find_opencv_lib_dir(build_dir)
    entries = {entry.name: entry for entry in lib_dir.iterdir()}
    env = _gate_tool_env()
    initial = [
        name for name in _readelf_needed(runner, env, binary)
        if name.startswith("libopencv_") and ".so" in name
    ]
    selected_bases: list[str] = []
    seen: set[str] = set()
    queue = list(initial)
    while queue:
        name = queue.pop(0)
        if name in seen:
            continue
        seen.add(name)
        if name not in entries:
            raise PackageError(f"构建树 lib 目录缺少被依赖的 OpenCV 库: {name}（{lib_dir}）")
        base = name.split(".so", 1)[0]
        if base not in selected_bases:
            selected_bases.append(base)
        for needed in _readelf_needed(runner, env, entries[name]):
            if needed.startswith("libopencv_") and ".so" in needed and needed not in seen:
                queue.append(needed)
    dest_dir = staging / "lib"
    dest_dir.mkdir(parents=True, exist_ok=True)
    count = 0
    for base in selected_bases:
        for entry_name, source in sorted(entries.items()):
            if entry_name == base + ".so" or entry_name.startswith(base + ".so."):
                dest = dest_dir / entry_name
                if dest.exists() or dest.is_symlink():
                    dest.unlink()
                if source.is_symlink():
                    target = _validate_relative_symlink(source, lib_dir)
                    os.symlink(target, dest)
                else:
                    shutil.copy2(source, dest)
                    patch_elf64_runpath_file(dest)
                count += 1
    if count == 0:
        print("OpenCV=0 bundled libs")
    else:
        print(f"OpenCV=shared ({count} bundled libs)")
    return count


# ── 模板、配置校验与冒烟 ─────────────────────────────────────────────

def stage_templates(staging: Path, platform: str, root: Path = ROOT) -> list[Path]:
    staging = Path(staging)
    template_dir = Path(root) / "scripts" / "portable"
    launcher_name = "vf-launcher.bat" if platform == "windows" else "vf-launcher.sh"
    sources = {
        launcher_name: template_dir / launcher_name,
        "README-PORTABLE.txt": template_dir / "README-PORTABLE.txt",
        "models/README.txt": template_dir / "models_readme.txt",
    }
    for target_rel, source in sources.items():
        if not source.is_file():
            raise PackageError(f"缺少便携模板: {source}")
    other_launcher = "vf-launcher.sh" if platform == "windows" else "vf-launcher.bat"
    other_path = staging / other_launcher
    if other_path.exists() or other_path.is_symlink():
        other_path.unlink()
    written: list[Path] = []
    for target_rel, source in sources.items():
        target = staging / target_rel
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, target)
        written.append(target)
    if platform == "linux":
        os.chmod(staging / launcher_name, 0o755)
    return written


def check_portable_config_paths(config: dict, staging: Path, platform: str) -> list[str]:
    violations: list[str] = []
    fields = (
        ("recognition", "cascadePath"),
        ("recognition", "databasePath"),
        ("recognition", "arcFaceModelPath"),
        ("dnn", "modelPath"),
        ("dnn", "configPath"),
        ("log", "logDir"),
        ("model", "faceProfileDir"),
    )
    for section_name, key in fields:
        section = config.get(section_name)
        if not isinstance(section, dict):
            continue
        value = section.get(key)
        if not isinstance(value, str) or not value.strip():
            continue
        if platform == "windows":
            is_absolute = bool(re.match(r"^[A-Za-z]:", value)) or value.startswith("\\") or value.startswith("/")
        else:
            is_absolute = value.startswith("/")
        if is_absolute:
            violations.append(f"{section_name}.{key} 不是相对路径: {value}")
            continue
        normalized = posixpath.normpath(value.replace("\\", "/"))
        if normalized == ".." or normalized.startswith("../"):
            violations.append(f"{section_name}.{key} 逃逸出包目录: {value}")
    return violations


def find_free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


def _http_get(port: int, path: str, timeout: float = 3.0):
    url = f"http://127.0.0.1:{port}{path}"
    try:
        with urllib.request.urlopen(url, timeout=timeout) as resp:
            headers = {key.lower(): value for key, value in resp.headers.items()}
            return resp.status, headers, resp.read(65536)
    except urllib.error.HTTPError as exc:
        headers = {key.lower(): value for key, value in (exc.headers or {}).items()}
        try:
            body = exc.read(65536)
        except Exception:
            body = b""
        return exc.code, headers, body


def _snapshot_host_state():
    targets = []
    localappdata = os.environ.get("LOCALAPPDATA")
    appdata = os.environ.get("APPDATA")
    if localappdata:
        targets.append(("localappdata/vf_service", Path(localappdata) / "vf_service"))
    if appdata:
        targets.append(("appdata/vf_service", Path(appdata) / "vf_service"))
        targets.append(("appdata/rk_wcfr", Path(appdata) / "rk_wcfr"))
    items = []
    for label, root in targets:
        if not root.exists():
            items.append((label, "<missing>", 0, 0, True))
            continue
        try:
            root_stat = root.lstat()
            items.append((label, "<root>", root_stat.st_size, root_stat.st_mtime_ns, True))
        except OSError:
            items.append((label, "<root>", 0, 0, True))
        for root_dir, dirs, files in os.walk(root):
            dirs.sort()
            files.sort()
            base = Path(root_dir)
            for name in list(dirs) + list(files):
                path = base / name
                try:
                    stat_result = path.lstat()
                    rel = path.relative_to(root).as_posix()
                except (OSError, ValueError):
                    continue
                items.append((label, rel, stat_result.st_size, stat_result.st_mtime_ns, path.is_dir()))
    return tuple(sorted(items))


def _force_kill_process_tree(proc: subprocess.Popen, platform: str) -> None:
    try:
        if platform == "windows":
            subprocess.run(
                ["taskkill", "/F", "/T", "/PID", str(proc.pid)],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                timeout=15,
            )
        else:
            try:
                os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
            except OSError:
                proc.kill()
    except Exception:
        try:
            proc.kill()
        except Exception:
            pass
    try:
        proc.wait(timeout=10)
    except Exception:
        pass


def _stop_smoke_process(proc: subprocess.Popen, platform: str) -> Optional[int]:
    if proc.poll() is not None:
        return proc.returncode
    if platform == "windows":
        try:
            proc.send_signal(signal.CTRL_BREAK_EVENT)
        except Exception:
            try:
                import ctypes
                ctypes.windll.kernel32.GenerateConsoleCtrlEvent(1, proc.pid)
            except Exception:
                pass
        timeout = 20
    else:
        try:
            proc.send_signal(signal.SIGTERM)
        except OSError:
            pass
        timeout = 15
    try:
        return proc.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        _force_kill_process_tree(proc, platform)
        return None


def remove_data_dir(staging: Path) -> None:
    data = Path(staging) / "data"
    if data.is_symlink() or data.is_file():
        data.unlink()
    elif data.is_dir():
        shutil.rmtree(data)


def run_portable_smoke(staging: Path, platform: str, verbose: bool = False, timeout_s: float = 30.0) -> None:
    staging = Path(staging)
    port = find_free_port()
    data_dir = staging / "data"
    env = _linux_clean_env() if platform == "linux" else dict(os.environ)
    for key in SMOKE_ENV_KEYS_TO_CLEAR:
        env.pop(key, None)
    if platform == "windows":
        launcher = staging / "vf-launcher.bat"
        if not launcher.is_file():
            raise PackageError("staging 缺少 vf-launcher.bat，无法执行冒烟")
        cmd = ["cmd", "/d", "/c", str(launcher.resolve()), "portable", "--port", str(port)]
        popen_kwargs = {
            "stdin": subprocess.DEVNULL,
            "stdout": subprocess.DEVNULL,
            "stderr": subprocess.DEVNULL,
            "creationflags": CREATE_NEW_PROCESS_GROUP,
        }
    else:
        launcher = staging / "vf-launcher.sh"
        if not launcher.is_file():
            raise PackageError("staging 缺少 vf-launcher.sh，无法执行冒烟")
        cmd = ["bash", str(launcher), "portable", "--port", str(port)]
        popen_kwargs = {
            "stdin": subprocess.DEVNULL,
            "stdout": subprocess.DEVNULL,
            "stderr": subprocess.DEVNULL,
            "start_new_session": True,
        }
    before_host = _snapshot_host_state() if platform == "windows" else None
    proc = None
    try:
        try:
            proc = subprocess.Popen(cmd, cwd=str(staging), env=env, **popen_kwargs)
        except OSError as exc:
            raise PackageError(f"无法启动便携服务冒烟进程: {exc}") from exc
        deadline = time.monotonic() + timeout_s
        healthy = False
        while time.monotonic() < deadline:
            if proc.poll() is not None:
                raise PackageError(f"便携服务冒烟进程提前退出 rc={proc.returncode}")
            try:
                status, _headers, _body = _http_get(port, "/api/v1/health", timeout=2.0)
                if status == 200:
                    healthy = True
                    break
            except Exception:
                pass
            time.sleep(0.25)
        if not healthy:
            raise PackageError(f"冒烟 /api/v1/health 未在 {timeout_s:.0f}s 内返回 200（端口 {port}）")
        try:
            status, headers, body = _http_get(port, "/", timeout=5.0)
        except Exception as exc:
            raise PackageError(f"冒烟 GET / 请求失败: {type(exc).__name__}") from exc
        if status != 200:
            raise PackageError(f"冒烟 GET / 返回 {status}（期望 200）")
        text_head = body[:4096].decode("utf-8", "replace").lower()
        content_type = headers.get("content-type", "").lower()
        if not ("<html" in text_head or "<!doctype" in text_head or "text/html" in content_type):
            raise PackageError("冒烟 GET / 响应不是 HTML")

        config_file = data_dir / "config" / "config.json"
        if not config_file.is_file():
            raise PackageError("冒烟未在 staging data/config/config.json 生成配置")
        try:
            config = json.loads(config_file.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError, UnicodeError) as exc:
            raise PackageError(f"冒烟生成的 config.json 无法解析: {type(exc).__name__}") from exc
        violations = check_portable_config_paths(config, staging, platform)
        if violations:
            raise PackageError("冒烟配置路径校验失败: " + "; ".join(violations))
        if platform == "windows":
            token_file = data_dir / "guard" / "guard_token.txt"
            log_file = data_dir / "guard" / "engine.log"
            if not token_file.is_file():
                raise PackageError("冒烟未生成 data/guard/guard_token.txt")
            if not log_file.is_file():
                raise PackageError("冒烟未生成 data/guard/engine.log")
            after_host = _snapshot_host_state()
            if after_host != before_host:
                raise PackageError("冒烟发现宿主机 %APPDATA%/%LOCALAPPDATA% 用户状态目录发生变化")
        if verbose:
            print("冒烟健康检查与配置校验通过，开始优雅停止...")
        return_code = _stop_smoke_process(proc, platform)
        if return_code != 0:
            raise PackageError(f"便携服务优雅停止失败 rc={return_code}")
        proc = None
    finally:
        if proc is not None and proc.poll() is None:
            _force_kill_process_tree(proc, platform)
        remove_data_dir(staging)


# ── 校验和与归档 ─────────────────────────────────────────────────────

def _iter_package_files(staging: Path):
    for root, dirs, files in os.walk(staging):
        dirs.sort()
        files.sort()
        root_path = Path(root)
        for name in files:
            path = root_path / name
            yield path.relative_to(staging).as_posix(), path


def write_sha256sums(staging: Path) -> Path:
    staging = Path(staging)
    sums_path = staging / "SHA256SUMS.txt"
    lines = []
    for rel, path in sorted(_iter_package_files(staging), key=lambda item: item[0]):
        if rel == "SHA256SUMS.txt":
            continue
        lines.append(f"{_sha256_file(path)}  {rel}\n")
    sums_path.write_text("".join(lines), encoding="utf-8", newline="\n")
    return sums_path


def _archive_paths(out_dir: Path, platform: str, pkgname: str):
    if platform == "windows":
        archive = out_dir / f"{pkgname}.zip"
    else:
        archive = out_dir / f"{pkgname}.tar.gz"
    return archive, Path(str(archive) + ".sha256")


def create_archive(staging: Path, platform: str, pkgname: str, out_dir: Path):
    staging = Path(staging)
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    archive, sha_file = _archive_paths(out_dir, platform, pkgname)
    token = f"{os.getpid()}-{secrets.token_hex(6)}"
    archive_tmp = out_dir / f".{archive.name}.{token}.tmp"
    sha_tmp = out_dir / f".{sha_file.name}.{token}.tmp"
    archive_bak = out_dir / f".{archive.name}.{token}.bak"
    sha_bak = out_dir / f".{sha_file.name}.{token}.bak"
    cleanup_paths: list[Path] = [archive_tmp, sha_tmp]
    try:
        if platform == "windows":
            with zipfile.ZipFile(archive_tmp, "w", compression=zipfile.ZIP_DEFLATED) as zf:
                for rel, path in sorted(_iter_package_files(staging), key=lambda item: item[0]):
                    zf.write(path, f"{pkgname}/{rel}")
        else:
            entries: list[tuple[str, Path]] = []
            for root, dirs, files in os.walk(staging):
                dirs.sort()
                files.sort()
                root_path = Path(root)
                for name in dirs:
                    path = root_path / name
                    entries.append((path.relative_to(staging).as_posix(), path))
                for name in files:
                    path = root_path / name
                    entries.append((path.relative_to(staging).as_posix(), path))
            with tarfile.open(archive_tmp, "w:gz") as tar:
                for rel, path in sorted(entries, key=lambda item: item[0]):
                    tar.add(path, arcname=f"{pkgname}/{rel}", recursive=False)
        sha_text = f"{_sha256_file(archive_tmp)}  {archive.name}\n"
        sha_tmp.write_text(sha_text, encoding="utf-8", newline="\n")
        if not archive_tmp.is_file() or archive_tmp.stat().st_size <= 0:
            raise PackageError(f"临时归档文件校验失败: {archive_tmp.name}")
        if not sha_tmp.is_file() or sha_tmp.read_text(encoding="utf-8") != sha_text:
            raise PackageError(f"临时校验和文件校验失败: {sha_tmp.name}")

        backups: dict[Path, Path] = {}
        for target, backup in ((archive, archive_bak), (sha_file, sha_bak)):
            if target.exists() or target.is_symlink():
                cleanup_paths.append(backup)
                shutil.copy2(target, backup)
                backups[target] = backup

        published: list[Path] = []
        try:
            os.replace(archive_tmp, archive)
            published.append(archive)
            os.replace(sha_tmp, sha_file)
            published.append(sha_file)
        except BaseException:
            for target in reversed(published):
                backup = backups.get(target)
                try:
                    if backup is not None:
                        try:
                            os.replace(backup, target)
                        except OSError:
                            shutil.copy2(backup, target)
                            backup.unlink()
                    elif target.exists() or target.is_symlink():
                        target.unlink()
                except OSError:
                    if backup is not None and backup.exists() and backup in cleanup_paths:
                        cleanup_paths.remove(backup)
            raise
    finally:
        for path in cleanup_paths:
            try:
                if path.exists() or path.is_symlink():
                    path.unlink()
            except OSError:
                pass
    return archive, sha_file


def finalize_package(
    staging: Path,
    platform: str,
    pkgname: str,
    out_dir: Path,
    smoke: bool = True,
    smoke_func: Optional[Callable[[Path], None]] = None,
    verbose: bool = False,
):
    staging = Path(staging)
    if smoke:
        if smoke_func is None:
            def smoke_func(stage: Path) -> None:
                run_portable_smoke(stage, platform, verbose=verbose)

        try:
            smoke_func(staging)
        finally:
            remove_data_dir(staging)
    else:
        remove_data_dir(staging)
    violations = check_gate1_model_weights(staging)
    if violations:
        raise PackageError("门禁1（清理后复查模型权重）未通过: " + ", ".join(violations[:20]))
    violations = check_gate2_runtime_state(staging)
    if violations:
        raise PackageError("门禁2（清理后复查运行态/密钥/日志）未通过: " + ", ".join(violations[:20]))
    write_sha256sums(staging)
    return create_archive(staging, platform, pkgname, out_dir)


# ── CLI 流程 ─────────────────────────────────────────────────────────

def _enforce_gate(name: str, violations: list[str]) -> None:
    if violations:
        raise PackageError(f"{name}未通过: " + ", ".join(violations[:20]))


def _run_passthrough(cmd: list[str], cwd: Path, env=None) -> None:
    try:
        proc = subprocess.run(cmd, cwd=str(cwd), env=env)
    except OSError as exc:
        raise PackageError(f"无法执行命令 {cmd[0]}: {exc}") from exc
    if proc.returncode != 0:
        raise PackageError(f"命令失败 (rc={proc.returncode}): {' '.join(cmd[:3])}")


def run_pipeline(args) -> int:
    platform = args.platform
    linux_env = _linux_clean_env() if platform == "linux" else None
    cmake_version = get_cmake_version(linux_env)
    if cmake_version < MIN_CMAKE_VERSION:
        raise PackageError(
            f"CMake 版本过低: {'.'.join(map(str, cmake_version))}，需要 >= {'.'.join(map(str, MIN_CMAKE_VERSION))}"
        )
    app_build_id = read_app_build_id(ROOT)
    git_short = git_short_head(ROOT, linux_env)
    pkgname = compute_package_name(platform, app_build_id, git_short)
    out_dir = _resolve_path(args.out_dir)
    preset = args.preset or ("windows" if platform == "windows" else "linux")

    ncnn_info = None
    if args.with_ncnn:
        ncnn_info = validate_ncnn_dir(os.environ.get("NCNN_DIR"), platform)

    staging: Optional[Path] = None

    try:
        if args.build:
            build_dir = resolve_preset_binary_dir(ROOT, preset)
            if platform == "linux":
                check_linux_opencv_env(os.environ)
            configure_cmd = ["cmake", "--preset", preset]
            if platform == "linux":
                configure_cmd.extend(LINUX_REQUIRED_CMAKE_FLAGS)
                configure_cmd.extend(LINUX_EXTRA_CMAKE_FLAGS)
            if ncnn_info is not None:
                configure_cmd.extend([
                    "-DRK_ENABLE_NCNN=ON",
                    "-DRK_NCNN_FETCHCONTENT=OFF",
                    f"-DNCNN_DIR={ncnn_info[0]}",
                ])
            else:
                configure_cmd.extend(["-DRK_ENABLE_NCNN=OFF", "-DRK_NCNN_FETCHCONTENT=OFF"])
            targets = (
                ["win_local_service", "vf_service_guard"]
                if platform == "windows"
                else ["linux_local_service"]
            )
            build_cmd = ["cmake", "--build", "--preset", preset, "--target", *targets]
            if args.dry_run:
                print(f"平台: {platform}")
                print(f"包名: {pkgname}")
                print(f"构建树: {build_dir}")
                print(f"输出目录: {out_dir}")
                if platform == "linux":
                    print(f"构建环境: PATH={LINUX_SANITIZED_PATH}")
                print("[dry-run] " + " ".join(configure_cmd))
                print("[dry-run] " + " ".join(build_cmd))
                print(
                    "[dry-run] cmake --install "
                    + str(build_dir)
                    + " --config Release --component vf_portable --prefix <staging>"
                )
                return 0
            print(f"配置与构建便携服务（preset={preset}）...")
            _run_passthrough(configure_cmd, ROOT, linux_env)
            validate_ncnn_build_cache(
                build_dir,
                expect_enabled=bool(args.with_ncnn),
                ncnn_root=ncnn_info[0] if ncnn_info is not None else None,
            )
            _run_passthrough(build_cmd, ROOT, linux_env)
        else:
            build_dir = _resolve_path(args.from_build_dir)
            if not build_dir.is_dir():
                raise PackageError(f"构建目录不存在: {build_dir}")
            if not (build_dir / "CMakeCache.txt").is_file():
                raise PackageError(f"构建目录缺少 CMakeCache.txt: {build_dir}")
            validate_ncnn_build_cache(
                build_dir,
                expect_enabled=bool(args.with_ncnn),
                ncnn_root=ncnn_info[0] if ncnn_info is not None else None,
            )
            install_preview = (
                f"cmake --install {build_dir} --config Release --component vf_portable --prefix <staging>"
            )
            if args.dry_run:
                print(f"平台: {platform}")
                print(f"包名: {pkgname}")
                print(f"复用构建树: {build_dir}")
                print(f"输出目录: {out_dir}")
                print("[dry-run] 跳过构建，直接复用现有构建树")
                print("[dry-run] " + install_preview)
                return 0

        out_dir.mkdir(parents=True, exist_ok=True)
        staging = Path(tempfile.mkdtemp(prefix=f".staging-{pkgname}-", dir=str(out_dir)))
        install_cmd = [
            "cmake", "--install", str(build_dir), "--config", "Release",
            "--component", "vf_portable", "--prefix", str(staging),
        ]
        print("安装 COMPONENT vf_portable 到 staging...")
        _run_passthrough(install_cmd, ROOT, linux_env)
        stage_templates(staging, platform, ROOT)
        if platform == "linux":
            collect_linux_opencv_libs(staging, build_dir)

        _enforce_gate("门禁1（禁含模型权重）", check_gate1_model_weights(staging))
        _enforce_gate("门禁2（禁含运行态/密钥文件）", check_gate2_runtime_state(staging))
        if platform == "windows":
            _enforce_gate("门禁3（Windows PE32+ 导入依赖）", check_gate3_windows(staging))
        else:
            _enforce_gate("门禁3（Linux readelf/ldd 依赖）", check_gate3_linux(staging, root=ROOT))

        if args.skip_smoke:
            print("已按 --skip-smoke 跳过门禁4 冒烟")
        else:
            print("执行门禁4 冒烟（随机端口 /api/v1/health、/ 与 data/ 契约）...")
        archive_path, sha_path = finalize_package(
            staging, platform, pkgname, out_dir,
            smoke=not args.skip_smoke, verbose=args.verbose,
        )
        print(f"便携包已生成: {archive_path}")
        print(f"校验文件: {sha_path}")
        return 0
    finally:
        if staging is not None and staging.exists():
            shutil.rmtree(staging, ignore_errors=True)


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="package_portable.py",
        description="Windows/Linux 绿色便携包本地打包器（四道硬门禁；缺省输出到 cache/dist）",
    )
    parser.add_argument(
        "--platform", required=True, choices=("windows", "linux"),
        help="目标平台：windows 或 linux",
    )
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument(
        "--build", action="store_true",
        help="通过 cmake --preset 重新配置并构建便携目标后打包",
    )
    source.add_argument(
        "--from-build-dir", metavar="DIR",
        help="复用现有构建树（不重新构建），相对路径按仓库根解析",
    )
    parser.add_argument(
        "--preset", help="CMake 预设名（默认 windows/linux 对应预设）",
    )
    parser.add_argument(
        "--with-ncnn", action="store_true",
        help="启用 ncnn 后端；要求有效 NCNN_DIR 且 Windows ncnn.lib 无 MSVCRT /MD 混链",
    )
    parser.add_argument(
        "--out-dir", default="cache/dist",
        help="输出目录（默认 cache/dist；相对路径按仓库根解析）",
    )
    parser.add_argument(
        "--skip-smoke", action="store_true",
        help="跳过第四道冒烟门禁（默认启用）",
    )
    parser.add_argument(
        "--dry-run", action="store_true",
        help="只打印将执行的命令与包名，不创建 staging 或归档",
    )
    parser.add_argument(
        "--verbose", action="store_true",
        help="输出更多过程信息",
    )
    return parser


def main(argv=None) -> int:
    configure_stdio()
    parser = build_arg_parser()
    args = parser.parse_args(argv)
    try:
        return run_pipeline(args)
    except PackageError as exc:
        print(f"错误：{exc}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("错误：已中断", file=sys.stderr)
        return 130


if __name__ == "__main__":
    sys.exit(main())
