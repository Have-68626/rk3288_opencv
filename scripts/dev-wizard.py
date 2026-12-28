#!/usr/bin/env python3
"""本地交互式环境体检与可选依赖引导向导（纯 Python 3 标准库）。

提供无参数中文交互菜单（[1] 环境体检 / [2] 编译静态 ncnn / [3] 模型导入与校验 /
[4] 可选工具 / [0] 退出）与子命令 `doctor` / `build-ncnn` / `import-models` /
`optional-tools`，全部支持 `--dry-run`。

安全边界：
- 纯本地：不访问网络、不自动下载源码或模型权重、不触发 FetchContent；
- 只读体检：doctor 不修改环境变量或系统设置、不安装依赖；
- 执行任何编译、文件写入、重建或打包前先打印完整命令/许可摘要并等待显式确认
  （或由用户传入明确的确认参数），且不修改宿主机全局环境变量；
- 复用 `package_portable.py` 的公共校验（find_msvcrt_linkage 等）与
  `verify_face_models.py` 的校验函数（sha256_hex / is_lfs_pointer / load_manifest_pins）。
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import os
from pathlib import Path, PurePosixPath
import posixpath
import re
import shutil
import subprocess
import sys
import tarfile
import zipfile

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import package_portable as pp  # noqa: E402  (只读复用公共函数与常量)

ROOT = getattr(pp, "ROOT", SCRIPT_DIR.parent)

MIN_CMAKE_VERSION = tuple(getattr(pp, "MIN_CMAKE_VERSION", (3, 21, 0)))
NODE_REQUIRED_MAJOR = 22
PNPM_REQUIRED_VERSION = "10.33.0"
JAVA_REQUIRED_MAJOR = 21
GRADLE_WRAPPER_REQUIRED = "9.0"
ANDROID_PLATFORM = "android-34"

READY = "READY"
MISSING = "MISSING"
FAIL = "FAIL"

MODEL_METADATA_NAMES = {
    "license", "license.txt", "notice", "notice.txt", "readme.txt",
}
FFMPEGKIT_NDK_REQUIRED = "25.2.9519653"
MAX_IMPORT_FILE_BYTES = 512 * 1024 * 1024
MAX_IMPORT_TOTAL_BYTES = 2 * 1024 * 1024 * 1024
MAX_IMPORT_ZIP_RATIO = 200
ZIP_RATIO_MIN_SIZE = 1024 * 1024
WINDOWS_RESERVED_NAMES = {
    "CON", "PRN", "AUX", "NUL",
    *(f"COM{index}" for index in range(1, 10)),
    *(f"LPT{index}" for index in range(1, 10)),
}

FFMPEGKIT_GPL_LINES = (
    "许可与 GPL 提示：",
    "  - FFmpegKit 6.0.LTS 重建将编译 FFmpeg 与 x264 等组件，x264 采用 GPL 许可（GPLv3），产物受 GPL 义务约束；",
    "  - 仅当你能遵守对应开源许可义务并已自行确认合规时才继续；",
    "  - 本向导不联网、不下载源码或权重，只使用你已准备的本地固定输入。",
)

OPENCV_GUIDANCE = (
    'PowerShell: $env:OPENCV_ROOT = "path/to/opencv-4.10.0"',
    'PowerShell: $env:OPENCV_CONTRIB_ROOT = "path/to/opencv_contrib-4.10.0"',
    "bash: export OPENCV_ROOT=/path/to/opencv-4.10.0",
    "bash: export OPENCV_CONTRIB_ROOT=/path/to/opencv_contrib-4.10.0",
    "详见 docs/guides/build-and-test.md（OpenCV 4.10.0 本地源码）",
)


class WizardError(RuntimeError):
    """向导可预期的参数、输入或安全检查错误。"""


def configure_stdio() -> None:
    """强制标准流按 UTF-8 输出，不依赖宿主区域编码（含 LC_ALL=C / PYTHONUTF8=0）。"""
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except (AttributeError, ValueError, OSError):
            pass


def _host_platform() -> str:
    return "windows" if os.name == "nt" else "linux"


def _resolve(root, value) -> Path:
    path = Path(str(value)).expanduser()
    return path if path.is_absolute() else (Path(root) / path)


def _display_path(root, path) -> str:
    p = Path(path)
    try:
        rel = p.resolve(strict=False).relative_to(Path(root).resolve(strict=False))
        return rel.as_posix() or "."
    except (ValueError, OSError):
        return p.as_posix()


def _format_command(cmd) -> str:
    parts = []
    for part in cmd:
        text = str(part)
        if any(ch.isspace() for ch in text) or '"' in text:
            parts.append('"' + text.replace('"', '\\"') + '"')
        else:
            parts.append(text)
    return " ".join(parts)


def _python_executable() -> str:
    return sys.executable or ("python" if os.name == "nt" else "python3")


def default_runner(cmd, cwd=None, env=None, timeout=60):
    """默认子进程运行器，返回 (returncode, stdout_text, stderr_text)。"""
    try:
        proc = subprocess.run(
            cmd,
            cwd=str(cwd) if cwd else None,
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=timeout,
        )
    except (OSError, subprocess.TimeoutExpired) as exc:
        return 127, "", str(exc)
    return (
        proc.returncode,
        proc.stdout.decode("utf-8", errors="replace"),
        proc.stderr.decode("utf-8", errors="replace"),
    )


def _load_verify_module(path=None):
    module_path = Path(path) if path else (SCRIPT_DIR / "verify_face_models.py")
    if not module_path.is_file():
        raise WizardError(f"缺少模型校验脚本: {module_path}")
    spec = importlib.util.spec_from_file_location("dev_wizard_verify_face_models", str(module_path))
    if spec is None or spec.loader is None:
        raise WizardError(f"无法加载模型校验脚本: {module_path}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def _ask(input_fn, output, prompt):
    output(prompt)
    reader = input_fn if input_fn is not None else input
    try:
        return reader()
    except (EOFError, StopIteration):
        return None
    except KeyboardInterrupt:
        return None


def _confirm(input_fn, output, prompt) -> bool:
    answer = _ask(input_fn, output, prompt)
    if answer is None:
        return False
    return str(answer).strip().lower() in ("y", "yes")


# ── doctor ────────────────────────────────────────────────────────────

class Check:
    __slots__ = ("key", "label", "status", "detail", "guidance")

    def __init__(self, key, label, status, detail, guidance=None):
        self.key = key
        self.label = label
        self.status = status
        self.detail = detail
        self.guidance = tuple(guidance or ())


def _parse_semver(text):
    match = re.search(r"(\d+)\.(\d+)(?:\.(\d+))?", text or "")
    if not match:
        return None
    parts = [int(part) for part in match.groups() if part is not None]
    while len(parts) < 3:
        parts.append(0)
    return tuple(parts)


def _check_cmake(env, runner):
    rc, out, err = runner(["cmake", "--version"], cwd=None, env=env, timeout=30)
    guidance = ("安装 CMake >= 3.21 并加入 PATH；详见 docs/guides/build-and-test.md",)
    if rc != 0:
        return Check("cmake", "CMake", MISSING, f"未找到 cmake（{err.strip() or 'command failed'}）", guidance)
    match = re.search(r"cmake version (\d+)\.(\d+)\.(\d+)", out)
    if not match:
        return Check("cmake", "CMake", FAIL, "无法解析 cmake --version 输出", guidance)
    version = tuple(int(part) for part in match.groups())
    version_text = ".".join(str(part) for part in version)
    if version < MIN_CMAKE_VERSION:
        required = ".".join(str(part) for part in MIN_CMAKE_VERSION[:2])
        return Check("cmake", "CMake", FAIL, f"{version_text} < 需要 >= {required}", guidance)
    required = ".".join(str(part) for part in MIN_CMAKE_VERSION[:2])
    return Check("cmake", "CMake", READY, f"{version_text} (>= {required})")


def _looks_like_vs2022_install(path: Path) -> bool:
    try:
        if not path.is_dir():
            return False
        if (path / "VC" / "Auxiliary" / "Build" / "vcvars64.bat").is_file():
            return True
        msvc = path / "VC" / "Tools" / "MSVC"
        if msvc.is_dir():
            return any(entry.is_dir() for entry in msvc.iterdir())
    except OSError:
        return False
    return False


def _check_compiler(platform, env, runner):
    if platform == "windows":
        guidance = (
            "安装 Visual Studio 2022（C++ 桌面工作负载）或在 VS2022 开发者提示符运行；详见 docs/guides/build-and-test.md",
        )
        vs_dir = str(env.get("VSINSTALLDIR", "") or "").strip()
        invalid_vs_reason = None
        if vs_dir:
            if _looks_like_vs2022_install(Path(vs_dir)):
                return Check("compiler", "Windows VS2022", READY, f"VSINSTALLDIR={vs_dir}")
            if Path(vs_dir).is_dir():
                invalid_vs_reason = (
                    f"VSINSTALLDIR 缺少 VS2022 基本结构（VC/Auxiliary/Build/vcvars64.bat 或 VC/Tools/MSVC）: {vs_dir}"
                )
            else:
                invalid_vs_reason = f"VSINSTALLDIR 目录不存在: {vs_dir}"
        vswhere_cmd = "vswhere"
        if not env.get("ProgramFiles(x86)") and not env.get("ProgramFiles"):
            found_vswhere = shutil.which("vswhere")
            if found_vswhere:
                vswhere_cmd = found_vswhere
        else:
            for base_key in ("ProgramFiles(x86)", "ProgramFiles"):
                base = str(env.get(base_key, "") or "").strip()
                if not base:
                    continue
                candidate = Path(base) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
                if candidate.is_file():
                    vswhere_cmd = str(candidate)
                    break
            else:
                found_vswhere = shutil.which("vswhere")
                if found_vswhere:
                    vswhere_cmd = found_vswhere
        rc, out, err = runner(
            [vswhere_cmd, "-latest", "-products", "*", "-version", "[17.0,19.0)", "-property", "installationPath"],
            cwd=None, env=env, timeout=30,
        )
        lines = [line.strip() for line in out.splitlines() if line.strip()]
        if rc == 0 and lines:
            return Check("compiler", "Windows VS2022", READY, f"VS2022 ({lines[0]})")
        if invalid_vs_reason:
            return Check(
                "compiler", "Windows VS2022", FAIL,
                f"{invalid_vs_reason}；且未通过 vswhere 检测到 VS2022", guidance,
            )
        return Check("compiler", "Windows VS2022", MISSING, "未检测到 VS2022（需要 Visual Studio 2022 C++ 工具链）", guidance)

    guidance = ("安装 GCC 13（例如 Ubuntu 24.04 的 gcc-13/g++-13）；详见 docs/guides/build-and-test.md",)
    rc, out, err = runner(["gcc", "--version"], cwd=None, env=env, timeout=30)
    if rc != 0:
        return Check("compiler", "Linux GCC 13", MISSING, f"未找到 gcc（{err.strip() or 'command failed'}）", guidance)
    version = _parse_semver(out)
    if not version:
        return Check("compiler", "Linux GCC 13", FAIL, "无法解析 gcc --version 输出", guidance)
    version_text = ".".join(str(part) for part in version)
    if version[0] < 13:
        return Check("compiler", "Linux GCC 13", FAIL, f"GCC {version_text} < 需要 GCC 13", guidance)
    return Check("compiler", "Linux GCC 13", READY, f"GCC {version_text}")


def _check_opencv(key, env):
    value = str(env.get(key, "") or "").strip()
    guidance = (f'设置 {key} 指向本地 OpenCV 4.10.0 源码目录',) + OPENCV_GUIDANCE
    if not value:
        return Check(key.lower(), key, MISSING, f"未设置 {key}", guidance)
    path = Path(value)
    if not path.is_dir():
        return Check(key.lower(), key, FAIL, f"目录不存在: {value}", guidance)
    return Check(key.lower(), key, READY, value)


def _check_ncnn(platform, env):
    guidance = (
        "运行 python scripts/dev-wizard.py build-ncnn --dry-run 查看本地 ncnn 静态编译计划",
        "Windows 必须传递 -DNCNN_BUILD_WITH_STATIC_CRT=ON -DNCNN_SHARED_LIB=OFF -DNCNN_INT8=ON",
        "详见 docs/guides/build-and-test.md",
    )
    value = str(env.get("NCNN_DIR", "") or "").strip()
    if not value:
        return Check("ncnn", "NCNN_DIR", MISSING, "未设置（可选；启用 ncnn 后端时需要）", guidance)
    base = Path(value)
    if not base.is_dir():
        return Check("ncnn", "NCNN_DIR", FAIL, f"目录不存在: {value}", guidance)
    config_path = None
    for candidate in (
        base / "ncnnConfig.cmake",
        base / "lib" / "cmake" / "ncnn" / "ncnnConfig.cmake",
    ):
        if candidate.is_file():
            config_path = candidate
            break
    if config_path is None and base.is_dir():
        for found in sorted(base.rglob("ncnnConfig.cmake"), key=lambda item: str(item)):
            if found.is_file():
                config_path = found
                break
    if config_path is None:
        return Check("ncnn", "NCNN_DIR", FAIL, f"未找到 ncnnConfig.cmake: {value}", guidance)

    if platform == "windows":
        candidates = []
        seen = set()

        def add_candidate(path):
            if not path.is_file():
                return
            key = os.path.normcase(os.path.abspath(str(path)))
            if key not in seen:
                seen.add(key)
                candidates.append(path)

        add_candidate(base / "ncnn.lib")
        add_candidate(base / "lib" / "ncnn.lib")
        for found in sorted(base.rglob("ncnn.lib"), key=lambda item: str(item)):
            add_candidate(found)
        if not candidates:
            return Check(
                "ncnn", "NCNN_DIR", FAIL,
                f"未找到 ncnn.lib（Windows 需校验静态 CRT /MT）: {value}", guidance,
            )
        findings = []
        for candidate in candidates:
            try:
                hits = pp.find_msvcrt_linkage(candidate.read_bytes())
            except OSError as exc:
                return Check("ncnn", "NCNN_DIR", FAIL, f"无法读取 ncnn.lib: {exc}", guidance)
            if hits:
                try:
                    label = candidate.relative_to(base).as_posix()
                except ValueError:
                    label = candidate.name
                findings.append(f"{label} ({', '.join(hits)})")
        if findings:
            detail = (
                "检测到 MSVCRT /MD 混链: " + "; ".join(findings)
                + "；禁止混链！请使用 -DNCNN_BUILD_WITH_STATIC_CRT=ON -DNCNN_SHARED_LIB=OFF -DNCNN_INT8=ON 重新编译"
            )
            return Check("ncnn", "NCNN_DIR", FAIL, detail, guidance)
        return Check(
            "ncnn", "NCNN_DIR", READY,
            f"{config_path}；ncnn.lib 静态 CRT /MT 校验通过（无 MSVCRT /MD 混链）",
        )
    return Check("ncnn", "NCNN_DIR", READY, str(config_path))


def _check_node(env, runner):
    guidance = ("安装 Node.js 22 并确保 node 在 PATH；详见 docs/guides/build-and-test.md",)
    rc, out, err = runner(["node", "--version"], cwd=None, env=env, timeout=30)
    if rc != 0:
        return Check("node", "Node 22", MISSING, f"未找到 node（{err.strip() or 'command failed'}）", guidance)
    match = re.search(r"v?(\d+)\.(\d+)\.(\d+)", out + "\n" + err)
    if not match:
        return Check("node", "Node 22", FAIL, "无法解析 node --version 输出", guidance)
    version_text = "v" + ".".join(match.groups())
    if int(match.group(1)) != NODE_REQUIRED_MAJOR:
        return Check("node", "Node 22", FAIL, f"{version_text}（需要 Node {NODE_REQUIRED_MAJOR}）", guidance)
    return Check("node", "Node 22", READY, version_text)


def _check_pnpm(env, runner):
    guidance = (f"安装 pnpm {PNPM_REQUIRED_VERSION} 并加入 PATH；详见 docs/guides/build-and-test.md",)
    rc, out, err = runner(["pnpm", "--version"], cwd=None, env=env, timeout=30)
    if rc != 0:
        return Check("pnpm", "pnpm", MISSING, f"未找到 pnpm（{err.strip() or 'command failed'}）", guidance)
    lines = [line.strip() for line in out.splitlines() if line.strip()]
    actual = lines[0] if lines else ""
    if actual == PNPM_REQUIRED_VERSION:
        return Check("pnpm", "pnpm", READY, actual)
    return Check(
        "pnpm", "pnpm", FAIL,
        f"{actual or '未知版本'}（需要 pnpm {PNPM_REQUIRED_VERSION}）", guidance,
    )


def _check_java(env, runner):
    guidance = ("安装 JDK 21 并确保 java 在 PATH；详见 docs/guides/build-and-test.md",)
    rc, out, err = runner(["java", "-version"], cwd=None, env=env, timeout=30)
    combined = out + "\n" + err
    if rc != 0:
        return Check("java", "Java 21", MISSING, f"未找到 java（{err.strip() or 'command failed'}）", guidance)
    match = re.search(r'version "?(\d+)(?:\.(\d+))?', combined)
    if not match:
        return Check("java", "Java 21", FAIL, "无法解析 java -version 输出", guidance)
    major = int(match.group(1))
    if major != JAVA_REQUIRED_MAJOR:
        return Check("java", "Java 21", FAIL, f"Java {major}（需要 Java {JAVA_REQUIRED_MAJOR}）", guidance)
    return Check("java", "Java 21", READY, f"Java {major}")


def _check_gradle(root):
    root = Path(root)
    props = root / "gradle" / "wrapper" / "gradle-wrapper.properties"
    launcher = (root / "gradlew").is_file() or (root / "gradlew.bat").is_file()
    guidance = (
        f"保留仓库 gradlew/gradlew.bat 与 gradle/wrapper/gradle-wrapper.properties（Gradle {GRADLE_WRAPPER_REQUIRED}）；详见 docs/guides/build-and-test.md",
    )
    if not props.is_file():
        return Check("gradle", "Gradle wrapper", MISSING, "缺少 gradle/wrapper/gradle-wrapper.properties", guidance)
    if not launcher:
        return Check("gradle", "Gradle wrapper", MISSING, "缺少 gradlew 或 gradlew.bat", guidance)
    try:
        text = props.read_text(encoding="utf-8", errors="replace")
    except OSError as exc:
        return Check("gradle", "Gradle wrapper", FAIL, f"无法读取 gradle-wrapper.properties: {exc}", guidance)
    match = re.search(r"gradle-([0-9][0-9A-Za-z.\-]*)-(?:bin|all)\.zip", text)
    if not match:
        return Check("gradle", "Gradle wrapper", FAIL, "无法解析 gradle-wrapper.properties 版本", guidance)
    version = match.group(1)
    if version != GRADLE_WRAPPER_REQUIRED:
        return Check(
            "gradle", "Gradle wrapper", FAIL,
            f"Gradle wrapper {version}（需要 {GRADLE_WRAPPER_REQUIRED}）", guidance,
        )
    return Check("gradle", "Gradle wrapper", READY, f"Gradle wrapper {version}")


def _check_android_sdk(env):
    guidance = (
        "设置 ANDROID_HOME（或 ANDROID_SDK_ROOT）指向 Android SDK（需 platforms/android-34）",
        "详见 docs/guides/build-and-test.md 与 AGENTS.md",
    )
    value = str(env.get("ANDROID_HOME", "") or "").strip() or str(env.get("ANDROID_SDK_ROOT", "") or "").strip()
    if not value:
        return Check("android_sdk", "Android SDK", MISSING, "未设置 ANDROID_HOME / ANDROID_SDK_ROOT", guidance)
    path = Path(value)
    if not path.is_dir():
        return Check("android_sdk", "Android SDK", FAIL, f"目录不存在: {value}", guidance)
    if not (path / "platforms" / ANDROID_PLATFORM).is_dir():
        return Check(
            "android_sdk", "Android SDK", FAIL,
            f"{value} 缺少 platforms/{ANDROID_PLATFORM}", guidance,
        )
    return Check("android_sdk", "Android SDK", READY, f"{value}（platforms/{ANDROID_PLATFORM} 就绪）")


def _read_ndk_version(path: Path) -> str:
    props = path / "source.properties"
    if props.is_file():
        try:
            for line in props.read_text(encoding="utf-8", errors="replace").splitlines():
                if "=" in line:
                    key, value = line.split("=", 1)
                    if key.strip().lower() == "pkg.revision" and value.strip():
                        return value.strip()
        except OSError:
            pass
    return path.name


def _check_android_ndk(env):
    guidance = (
        f"设置 ANDROID_NDK_HOME 指向 Android NDK（ffmpegkit 固定链路要求 {FFMPEGKIT_NDK_REQUIRED}）；详见 docs/guides/build-and-test.md",
    )
    value = str(env.get("ANDROID_NDK_HOME", "") or "").strip()
    if not value:
        sdk = str(env.get("ANDROID_HOME", "") or "").strip() or str(env.get("ANDROID_SDK_ROOT", "") or "").strip()
        if sdk:
            ndk_root = Path(sdk) / "ndk"
            if ndk_root.is_dir():
                versions = sorted(entry for entry in ndk_root.iterdir() if entry.is_dir())
                if versions:
                    value = str(versions[-1])
    if not value:
        return Check("android_ndk", "Android NDK", MISSING, "未设置 ANDROID_NDK_HOME", guidance)
    path = Path(value)
    if not path.is_dir():
        return Check("android_ndk", "Android NDK", FAIL, f"目录不存在: {value}", guidance)
    has_toolchain = (path / "build" / "cmake" / "android.toolchain.cmake").is_file()
    has_clang = False
    prebuilt = path / "toolchains" / "llvm" / "prebuilt"
    if prebuilt.is_dir():
        for entry in prebuilt.iterdir():
            bin_dir = entry / "bin"
            if bin_dir.is_dir() and any(bin_dir.glob("clang*")):
                has_clang = True
                break
    if not (has_toolchain or has_clang):
        return Check("android_ndk", "Android NDK", FAIL, f"{value} 缺少 NDK 工具链基本路径", guidance)
    version = _read_ndk_version(path)
    if version != FFMPEGKIT_NDK_REQUIRED:
        return Check(
            "android_ndk", "Android NDK", READY,
            f"{value}（版本 {version}；WARN: ffmpegkit 固定链路要求 NDK {FFMPEGKIT_NDK_REQUIRED}，"
            "当前版本不同，仅影响可选 FFmpegKit 重建，不阻断常规构建）",
        )
    return Check("android_ndk", "Android NDK", READY, f"{value}（版本 {version}）")


def _check_ffmpeg_aar(root):
    root = Path(root)
    aar = root / "app" / "libs" / "ffmpeg-kit.aar"
    guidance = (
        "按 scripts/ffmpegkit/README.md 固定链路本地重建，仅在显式确认 GPL 后执行：python scripts/dev-wizard.py optional-tools --ffmpegkit --yes-gpl --dry-run",
        "详见 docs/guides/build-and-test.md",
    )
    if not aar.is_file():
        return Check("ffmpegkit", "ffmpeg-kit.aar", MISSING, "缺少 app/libs/ffmpeg-kit.aar", guidance)
    try:
        size = aar.stat().st_size
    except OSError as exc:
        return Check("ffmpegkit", "ffmpeg-kit.aar", FAIL, f"无法读取 app/libs/ffmpeg-kit.aar: {exc}", guidance)
    if size <= 0:
        return Check("ffmpegkit", "ffmpeg-kit.aar", FAIL, "app/libs/ffmpeg-kit.aar 为空", guidance)
    return Check("ffmpegkit", "ffmpeg-kit.aar", READY, f"app/libs/ffmpeg-kit.aar ({size} bytes)")


def _strip_models_prefix(rel) -> str:
    text = str(rel).replace("\\", "/")
    if text.startswith("models/"):
        return text[len("models/"):]
    return text


def _load_pins_for_models(verify_mod, profile, models_dir):
    """复用 verify_face_models.load_manifest_pins；针对自定义 models 目录临时调整其 REPO。"""
    models_dir = Path(models_dir)
    if not hasattr(verify_mod, "load_manifest_pins"):
        return None
    if models_dir.name == "models":
        old_repo = getattr(verify_mod, "REPO", None)
        try:
            verify_mod.REPO = models_dir.resolve().parent
            return verify_mod.load_manifest_pins(profile)
        finally:
            verify_mod.REPO = old_repo
    manifest_path = models_dir / "android" / profile / "manifest.json"
    if not manifest_path.is_file():
        return None
    try:
        with open(manifest_path, "r", encoding="utf-8") as handle:
            data = json.load(handle)
    except (OSError, ValueError):
        return None
    if not isinstance(data, dict):
        return None
    entry_sha = getattr(verify_mod, "_entry_sha256", None)
    result = {}
    for section in ("detector", "embedder"):
        for key in ("param", "bin"):
            if entry_sha is not None:
                result[f"{section}.{key}"] = entry_sha(data, section, key)
            else:
                try:
                    value = data.get(section, {}).get(key, {}).get("sha256", "")
                except AttributeError:
                    value = ""
                result[f"{section}.{key}"] = value if isinstance(value, str) else ""
    return result


def _check_models(root, verify_mod):
    root = Path(root)
    models_dir = root / "models"
    guidance = (
        "将你已自行获取并确认许可的本地模型导入：python scripts/dev-wizard.py import-models --source <本地模型目录或压缩包>",
        "模型清单含 rk3288_light 与 arm64_accuracy 两个 profile；仅准备单一 profile 时其余 profile 会显示 MISSING，可按需补齐",
        "来源 manifest.json 不会自动复制或覆盖目标引脚；请人工维护 models/android/<profile>/manifest.json",
        "详见 docs/guides/build-and-test.md 与 scripts/README.md",
    )
    profiles = getattr(verify_mod, "PROFILES", {}) or {}
    checks = []
    for profile in sorted(profiles):
        files = profiles[profile]
        pins = _load_pins_for_models(verify_mod, profile, models_dir)
        missing_files = []
        failed = []
        present = []
        for key in sorted(files):
            rel = _strip_models_prefix(files[key])
            path = models_dir / rel
            present.append(rel)
            if not path.is_file():
                missing_files.append(rel)
                continue
            try:
                if path.stat().st_size == 0:
                    failed.append(f"{rel} 为空文件")
                    continue
                if verify_mod.is_lfs_pointer(str(path)):
                    failed.append(f"{rel} 为 Git LFS pointer")
                    continue
                if pins is None:
                    failed.append(
                        f"缺少 models/android/{profile}/manifest.json，无法核对 SHA-256 引脚"
                    )
                    continue
                pin = str(pins.get(key, "") or "")
                actual = verify_mod.sha256_hex(str(path))
                if not pin:
                    failed.append(f"{rel} 缺少 manifest 引脚")
                    continue
                if actual != pin:
                    failed.append(f"{rel} SHA-256 与 manifest 引脚不符")
            except OSError as exc:
                failed.append(f"{rel} 无法读取: {exc}")
        label = f"本地模型[{profile}]"
        if failed:
            checks.append(Check(f"models:{profile}", label, FAIL, "; ".join(failed), guidance))
        elif missing_files:
            detail = "缺失: " + ", ".join(f"models/{rel}" for rel in missing_files)
            ready_files = [rel for rel in present if rel not in missing_files]
            if ready_files:
                detail += "；已就绪: " + ", ".join(f"models/{rel}" for rel in ready_files)
            checks.append(Check(f"models:{profile}", label, MISSING, detail, guidance))
        else:
            detail = (
                f"{len(files)}/{len(files)} 文件就绪（SHA-256 引脚匹配）: "
                + ", ".join(f"models/{rel}" for rel in present)
            )
            checks.append(Check(f"models:{profile}", label, READY, detail))
    if not checks:
        checks.append(Check("models", "本地模型", MISSING, "verify_face_models.py 未定义 PROFILES", guidance))
    return checks


def collect_doctor_checks(root=ROOT, env=None, runner=None, platform=None, verify_module=None):
    root = Path(root)
    env = os.environ if env is None else env
    runner = runner or default_runner
    platform = platform or _host_platform()
    verify_mod = verify_module or _load_verify_module()
    checks = [
        _check_cmake(env, runner),
        _check_compiler(platform, env, runner),
        _check_opencv("OPENCV_ROOT", env),
        _check_opencv("OPENCV_CONTRIB_ROOT", env),
        _check_ncnn(platform, env),
        _check_node(env, runner),
        _check_pnpm(env, runner),
        _check_java(env, runner),
        _check_gradle(root),
        _check_android_sdk(env),
        _check_android_ndk(env),
        _check_ffmpeg_aar(root),
    ]
    checks.extend(_check_models(root, verify_mod))
    return checks


def _emit_check(item, output, color):
    line = f"[{item.status}] {item.label}: {item.detail}"
    if item.status == FAIL and color:
        line = f"\x1b[31m{line}\x1b[0m"
    output(line)
    if item.status != READY:
        for guide in item.guidance:
            output(f"        {guide}")


def run_doctor(
    platform=None,
    root=ROOT,
    env=None,
    runner=None,
    output=print,
    dry_run=False,
    verify_module=None,
    color=None,
):
    checks = collect_doctor_checks(root, env, runner, platform, verify_module)
    if color is None:
        try:
            color = bool(getattr(sys.stdout, "isatty", lambda: False)()) and not os.environ.get("NO_COLOR")
        except Exception:
            color = False
    output("=== 本地环境体检（doctor）" + (" [dry-run]" if dry_run else "") + " ===")
    output("只读检查：不访问网络、不修改环境变量/系统设置、不安装依赖。")
    for item in checks:
        _emit_check(item, output, color)
    ready = sum(1 for item in checks if item.status == READY)
    missing = sum(1 for item in checks if item.status == MISSING)
    failed = sum(1 for item in checks if item.status == FAIL)
    output("")
    output(f"汇总: READY={ready} MISSING={missing} FAIL={failed}")
    model_checks = [item for item in checks if item.key.startswith("models:")]
    if model_checks:
        model_ready = sum(1 for item in model_checks if item.status == READY)
        if 0 < model_ready < len(model_checks):
            output(
                f"本地模型状态: 部分就绪（{model_ready}/{len(model_checks)} profile）；"
                "未就绪/失败 profile 见上方指引，可按需补齐后重试 import-models。"
            )
    if missing or failed:
        output("体检未全部通过：请按上方缺项指引准备后重新运行 doctor。")
        return 1
    output("体检全部通过。")
    return 0


# ── build-ncnn ────────────────────────────────────────────────────────

def read_ncnn_pin(root=ROOT):
    """从 CMakeLists.txt 动态读取 ncnn 锁定仓库、提交与说明（不硬编码过时 tag）。"""
    cmake_lists = Path(root) / "CMakeLists.txt"
    if not cmake_lists.is_file():
        raise WizardError(f"缺少 CMakeLists.txt: {cmake_lists}")
    text = cmake_lists.read_text(encoding="utf-8", errors="replace")
    tag_match = re.search(r'set\s*\(\s*RK_NCNN_GIT_TAG\s+"([^"]+)"', text)
    repo_match = re.search(r'set\s*\(\s*RK_NCNN_GIT_REPOSITORY\s+"([^"]+)"', text)
    desc_match = re.search(
        r'set\s*\(\s*RK_NCNN_GIT_TAG\s+"[^"]+"\s+CACHE\s+STRING\s+"([^"]*)"', text
    )
    if not tag_match:
        raise WizardError("CMakeLists.txt 中未找到 RK_NCNN_GIT_TAG")
    if not repo_match:
        raise WizardError("CMakeLists.txt 中未找到 RK_NCNN_GIT_REPOSITORY")
    return repo_match.group(1), tag_match.group(1), (desc_match.group(1) if desc_match else "")


def _opencv_prereq_issues(env):
    issues = []
    for key in ("OPENCV_ROOT", "OPENCV_CONTRIB_ROOT"):
        value = str(env.get(key, "") or "").strip()
        if not value:
            issues.append(f"未设置 {key}")
        elif not Path(value).is_dir():
            issues.append(f"{key} 目录不存在: {value}")
    return issues


def _ncnn_commands(platform, source, build_dir, prefix):
    if platform == "windows":
        configure = [
            "cmake", "-S", str(source), "-B", str(build_dir),
            "-G", "Visual Studio 17 2022", "-A", "x64",
            "-DCMAKE_BUILD_TYPE=Release",
            f"-DCMAKE_INSTALL_PREFIX={prefix}",
            "-DNCNN_BUILD_WITH_STATIC_CRT=ON",
            "-DNCNN_SHARED_LIB=OFF",
            "-DNCNN_INT8=ON",
            "-DNCNN_BUILD_TOOLS=OFF",
            "-DNCNN_BUILD_EXAMPLES=OFF",
            "-DNCNN_BUILD_BENCHMARK=OFF",
            "-DNCNN_VULKAN=OFF",
        ]
        build = ["cmake", "--build", str(build_dir), "--config", "Release", "--target", "install"]
    else:
        configure = [
            "cmake", "-S", str(source), "-B", str(build_dir),
            "-G", "Ninja",
            "-DCMAKE_BUILD_TYPE=Release",
            f"-DCMAKE_INSTALL_PREFIX={prefix}",
            "-DNCNN_SHARED_LIB=OFF",
            "-DNCNN_INT8=ON",
            "-DNCNN_BUILD_TOOLS=OFF",
            "-DNCNN_BUILD_EXAMPLES=OFF",
            "-DNCNN_BUILD_BENCHMARK=OFF",
            "-DNCNN_VULKAN=OFF",
        ]
        build = ["cmake", "--build", str(build_dir), "--target", "install"]
    return [configure, build]


def _emit_ncnn_source_guidance(repo, tag, source, output):
    output("[提示] 未找到本地 ncnn 源码（不自动联网，不触发 FetchContent）。本地准备命令：")
    output(f"  git clone {repo} {source}")
    output(f"  git -C {source} checkout {tag}")
    output(f"  git -C {source} rev-parse HEAD   # 必须等于 {tag}")


def _emit_env_setup_hint(platform, prefix, output):
    output("编译安装后设置 NCNN_DIR（仅打印指引，不修改宿主机全局环境）：")
    if platform == "windows":
        output(f'  PowerShell: $env:NCNN_DIR = "{prefix}"')
    else:
        output(f'  bash: export NCNN_DIR="{prefix}"')
    output("  验证: python scripts/dev-wizard.py doctor --dry-run")


def _check_ncnn_source_head(source_path, tag, env, runner, output):
    """只读核对本地源码 HEAD 是否为 CMakeLists.txt 锁定提交；绝不自动 checkout。"""
    output(
        f"[引导] 只读核对源码提交（不自动 checkout）: git -C {source_path} rev-parse HEAD   # 预期 {tag}"
    )
    if not (source_path / ".git").exists():
        output("[WARN] 源码目录不是 git 仓库（缺少 .git），无法校验 HEAD 是否等于锁定提交；请手动确认源码版本。")
        return "warn"
    try:
        rc, out, err = runner(
            ["git", "-C", str(source_path), "rev-parse", "HEAD"],
            cwd=None, env=env, timeout=30,
        )
    except OSError as exc:
        output(f"[WARN] 无法调用本地 git 读取源码 HEAD（{exc}）；请手动核对 {tag}。")
        return "warn"
    lines = [line.strip() for line in out.splitlines() if line.strip()]
    head = lines[0] if lines else ""
    if rc != 0 or not re.fullmatch(r"[0-9a-fA-F]{40}", head):
        detail = err.strip() or head or "无法读取 HEAD"
        output(
            f"[WARN] 无法通过本地 git 读取源码 HEAD（{detail}）；"
            f"请手动执行 git -C {source_path} rev-parse HEAD 核对锁定提交 {tag}。"
        )
        return "warn"
    if head.lower() == str(tag).lower():
        output(f"[校验] 源码 HEAD={head} 与 CMakeLists.txt 锁定提交一致。")
        return "ok"
    output(
        f"[WARN] 源码 HEAD={head} 与 CMakeLists.txt 锁定提交 {tag} 不一致；"
        f"请手动执行 git -C {source_path} checkout {tag}（向导不会自动 checkout）。"
    )
    return "mismatch"


def run_build_ncnn(
    root=ROOT,
    platform=None,
    source=None,
    prefix=None,
    build_dir=None,
    dry_run=False,
    yes=False,
    input_fn=None,
    output=print,
    runner=None,
    env=None,
):
    root = Path(root)
    env = os.environ if env is None else env
    runner = runner or default_runner
    platform = platform or _host_platform()
    source_path = _resolve(root, source) if source else (root / "cache" / "deps" / "ncnn-src")
    prefix_path = _resolve(root, prefix) if prefix else (root / "cache" / "deps" / "ncnn")
    build_path = _resolve(root, build_dir) if build_dir else (prefix_path / "build")

    try:
        repo, tag, desc = read_ncnn_pin(root)
    except WizardError as exc:
        output(f"错误：{exc}")
        return 1

    output(f"=== 静态 ncnn 编译引导（平台: {platform}{'，dry-run' if dry_run else ''}） ===")
    output(f"[计划] 源码目录: {source_path}")
    output(f"[计划] 构建目录: {build_path}")
    output(f"[计划] 安装前缀: {prefix_path}")
    output(f"[计划] pin 来源: CMakeLists.txt RK_NCNN_GIT_TAG={tag}（{desc or '锁定提交'}）")
    output(f"[计划] pin 仓库: CMakeLists.txt RK_NCNN_GIT_REPOSITORY={repo}")
    if platform == "windows":
        output("[计划] Windows 强制静态 CRT 参数: -DNCNN_BUILD_WITH_STATIC_CRT=ON -DNCNN_SHARED_LIB=OFF -DNCNN_INT8=ON")
    else:
        output("[计划] 静态运行库参数: -DNCNN_SHARED_LIB=OFF -DNCNN_INT8=ON（Linux 不适用 Windows MSVC 静态 CRT 开关）")
    output("许可提示：ncnn 采用 BSD-3-Clause（以源码仓库 LICENSE 为准）；本向导不下载源码或模型权重，不修改宿主机全局环境变量。")

    source_ready = (source_path / "CMakeLists.txt").is_file()
    source_head_status = None
    if not source_ready:
        _emit_ncnn_source_guidance(repo, tag, source_path, output)
    else:
        source_head_status = _check_ncnn_source_head(source_path, tag, env, runner, output)

    issues = _opencv_prereq_issues(env)
    if issues:
        if dry_run:
            output("[提示] OpenCV 本地源码前提未满足（dry-run 继续打印计划，不自动联网下载）：")
        else:
            output("[错误] OpenCV 本地源码前提未满足（不自动联网下载）：")
        for issue in issues:
            output(f"  - {issue}")
        for line in OPENCV_GUIDANCE:
            output(f"  {line}")
        if not dry_run:
            return 1

    commands = _ncnn_commands(platform, source_path, build_path, prefix_path)
    for cmd in commands:
        marker = "[dry-run] " if dry_run else "[待执行] "
        output(marker + _format_command(cmd))
    _emit_env_setup_hint(platform, prefix_path, output)

    if dry_run:
        output("[dry-run] 未创建构建目录、未执行编译或安装、未修改环境变量。")
        return 0

    if not source_ready:
        output(f"[错误] ncnn 源码目录缺少 CMakeLists.txt: {source_path}；请按上方指引准备本地源码后重试。")
        return 1
    if source_head_status == "mismatch":
        output(
            f"[错误] 本地 ncnn 源码 HEAD 与 CMakeLists.txt 锁定提交 {tag} 不一致，拒绝继续编译；"
            "请手动 checkout 锁定提交后重试（向导不会自动 checkout）。"
        )
        return 1
    if not yes:
        if not _confirm(input_fn, output, "确认执行以上静态 ncnn 编译与安装命令? [y/N] "):
            output("已取消执行，未编译或写入任何文件。")
            return 1
    for cmd in commands:
        output("[执行] " + _format_command(cmd))
        rc, out, err = runner(cmd, cwd=str(root), env=env, timeout=7200)
        if out:
            output(out.rstrip())
        if err:
            output(err.rstrip())
        if rc != 0:
            output(f"[错误] ncnn 步骤失败 rc={rc}: {cmd[0]} {cmd[1] if len(cmd) > 1 else ''}".rstrip())
            return 1
    output("ncnn 编译安装完成；请按上方指引设置 NCNN_DIR 后运行 doctor 验证。")
    return 0


# ── import-models ─────────────────────────────────────────────────────

def _is_url(value: str) -> bool:
    text = str(value or "").strip()
    if re.match(r"^[A-Za-z][A-Za-z0-9+.-]*://", text):
        return True
    lowered = text.lower()
    return lowered.startswith(("http://", "https://", "ftp://"))


def _validate_windows_component(part: str, rel: str) -> None:
    if part != part.rstrip(" ."):
        raise WizardError(f"拒绝 Windows 尾随点/空格名称: {rel}")
    if any(ch in '<>:"|?*' or ord(ch) < 32 for ch in part):
        raise WizardError(f"拒绝 Windows 非法字符路径: {rel}")
    stem = part.split(".", 1)[0].upper()
    if stem in WINDOWS_RESERVED_NAMES:
        raise WizardError(f"拒绝 Windows 保留名: {rel}")


def _validate_archive_rel(name: str):
    if not isinstance(name, str):
        raise WizardError(f"拒绝非法成员名: {name!r}")
    if "\x00" in name:
        raise WizardError("拒绝包含 NUL 字节的路径")
    cleaned = name.replace("\\", "/")
    if cleaned.startswith("/") or re.match(r"^[A-Za-z]:", cleaned):
        raise WizardError(f"拒绝绝对路径: {name}")
    raw_parts = cleaned.split("/")
    if any(part == ".." for part in raw_parts):
        raise WizardError(f"拒绝路径穿越（..）成员: {name}")
    norm = posixpath.normpath(cleaned)
    if norm in ("", "."):
        return None
    if norm.startswith("../") or norm == ".." or norm.startswith("/") or re.match(r"^[A-Za-z]:", norm):
        raise WizardError(f"拒绝可疑归档成员: {name}")
    for part in norm.split("/"):
        if part:
            _validate_windows_component(part, name)
    return norm


def _is_metadata_rel(rel: str) -> bool:
    return PurePosixPath(rel).name.lower() in MODEL_METADATA_NAMES


def _is_manifest_rel(rel: str) -> bool:
    return PurePosixPath(rel).name.lower() == "manifest.json"


def _is_weight_rel(rel: str) -> bool:
    return PurePosixPath(rel).suffix.lower() in pp.WEIGHT_SUFFIXES


def _check_import_limits(rel: str, size: int, total_so_far: int) -> int:
    if size > MAX_IMPORT_FILE_BYTES:
        raise WizardError(
            f"拒绝超大文件/成员（{size} B 超过单文件上限 {MAX_IMPORT_FILE_BYTES} B）: {rel}"
        )
    new_total = total_so_far + size
    if new_total > MAX_IMPORT_TOTAL_BYTES:
        raise WizardError(
            f"拒绝导入总量超限（{new_total} B 超过总量上限 {MAX_IMPORT_TOTAL_BYTES} B）: {rel}"
        )
    return new_total


def _check_zip_ratio(rel: str, file_size: int, compress_size: int) -> None:
    if file_size > ZIP_RATIO_MIN_SIZE:
        if compress_size <= 0:
            raise WizardError(f"拒绝异常压缩比成员（压缩后为 0 B）: {rel}")
        ratio = file_size / compress_size
        if ratio > MAX_IMPORT_ZIP_RATIO:
            raise WizardError(
                f"拒绝异常压缩比成员（{ratio:.1f}x > {MAX_IMPORT_ZIP_RATIO}x）: {rel}"
            )


def _is_lfs_bytes(verify_mod, data: bytes) -> bool:
    marker = getattr(verify_mod, "LFS_MARKER", b"version https://git-lfs.github.com/spec/v1")
    return marker in data[:512]


def _validate_model_bytes(rel, data, verify_mod):
    if len(data) == 0:
        raise WizardError(f"拒绝空模型文件: {rel}")
    if _is_lfs_bytes(verify_mod, data):
        raise WizardError(f"拒绝 Git LFS pointer 模型文件: {rel}")


def _collect_import_entries(source_path: Path, verify_mod):
    entries = []
    skipped = []
    seen = set()
    total_size = 0

    def finalize():
        # 逐条剥离前导 models/，混合来源也不生成 models/models 嵌套。
        normalized = []
        normalized_seen = set()
        for rel, data in entries:
            new_rel = _strip_models_prefix(rel)
            key = new_rel.casefold()
            if key in normalized_seen:
                raise WizardError(f"拒绝规范化后重复或大小写冲突目标路径: {new_rel}")
            normalized_seen.add(key)
            normalized.append((new_rel, data))
        return normalized, skipped

    def add_entry(rel, data):
        key = rel.casefold()
        if key in seen:
            raise WizardError(f"拒绝重复或大小写冲突成员: {rel}")
        seen.add(key)
        entries.append((rel, data))

    if source_path.is_dir():
        for path in sorted(source_path.rglob("*")):
            if _is_link_path(path):
                rel = path.relative_to(source_path).as_posix()
                raise WizardError(f"拒绝符号链接/junction: {rel}")
            if not path.is_file():
                continue
            rel = _validate_archive_rel(path.relative_to(source_path).as_posix())
            if rel is None:
                continue
            try:
                size = path.stat().st_size
            except OSError as exc:
                raise WizardError(f"无法读取文件大小: {rel}: {exc}") from exc
            total_size = _check_import_limits(rel, size, total_size)
            if _is_manifest_rel(rel):
                skipped.append(rel)
                continue
            if _is_metadata_rel(rel):
                if size == 0:
                    skipped.append(rel)
                    continue
                add_entry(rel, path.read_bytes())
            elif _is_weight_rel(rel):
                if size == 0:
                    raise WizardError(f"拒绝空模型文件: {rel}")
                if verify_mod.is_lfs_pointer(str(path)):
                    raise WizardError(f"拒绝 Git LFS pointer 模型文件: {rel}")
                add_entry(rel, path.read_bytes())
            else:
                skipped.append(rel)
        return finalize()

    if zipfile.is_zipfile(source_path):
        try:
            with zipfile.ZipFile(source_path) as zf:
                for info in zf.infolist():
                    if info.is_dir():
                        continue
                    rel = _validate_archive_rel(info.filename)
                    if rel is None:
                        continue
                    mode = (info.external_attr >> 16) & 0o170000
                    if mode == 0o120000:
                        raise WizardError(f"拒绝符号链接归档成员: {info.filename}")
                    total_size = _check_import_limits(rel, info.file_size, total_size)
                    _check_zip_ratio(rel, info.file_size, info.compress_size)
                    if _is_manifest_rel(rel):
                        skipped.append(rel)
                        continue
                    if _is_metadata_rel(rel):
                        data = zf.read(info)
                        if len(data) == 0:
                            skipped.append(rel)
                            continue
                        add_entry(rel, data)
                    elif _is_weight_rel(rel):
                        data = zf.read(info)
                        _validate_model_bytes(rel, data, verify_mod)
                        add_entry(rel, data)
                    else:
                        skipped.append(rel)
        except zipfile.BadZipFile as exc:
            raise WizardError(f"无法读取 zip 压缩包: {exc}") from exc
        return finalize()

    if tarfile.is_tarfile(source_path):
        try:
            with tarfile.open(source_path, "r:*") as tf:
                for member in tf.getmembers():
                    if member.isdir():
                        continue
                    if member.issym() or member.islnk() or member.ischr() or member.isblk() or member.isfifo():
                        raise WizardError(f"拒绝符号链接/设备/硬链接归档成员: {member.name}")
                    if not member.isfile():
                        raise WizardError(f"拒绝非普通文件归档成员: {member.name}")
                    rel = _validate_archive_rel(member.name)
                    if rel is None:
                        continue
                    total_size = _check_import_limits(rel, member.size, total_size)
                    if _is_manifest_rel(rel):
                        skipped.append(rel)
                        continue
                    if _is_metadata_rel(rel):
                        handle = tf.extractfile(member)
                        data = handle.read() if handle is not None else b""
                        if len(data) == 0:
                            skipped.append(rel)
                            continue
                        add_entry(rel, data)
                    elif _is_weight_rel(rel):
                        handle = tf.extractfile(member)
                        data = handle.read() if handle is not None else b""
                        _validate_model_bytes(rel, data, verify_mod)
                        add_entry(rel, data)
                    else:
                        skipped.append(rel)
        except tarfile.TarError as exc:
            raise WizardError(f"无法读取 tar 压缩包: {exc}") from exc
        return finalize()

    raise WizardError("来源不是目录，也不是支持的 zip/tar 压缩包")


def _is_link_path(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
        is_junction = getattr(path, "is_junction", None)
        return bool(is_junction()) if callable(is_junction) else False
    except OSError:
        return False


def _path_within(child: Path, parent: Path) -> bool:
    try:
        child_real = os.path.normcase(os.path.realpath(str(child)))
        parent_real = os.path.normcase(os.path.realpath(str(parent)))
        return os.path.commonpath([child_real, parent_real]) == parent_real
    except (OSError, ValueError):
        return False


def _safe_join(target: Path, rel: str) -> Path:
    base = os.path.abspath(str(target))
    candidate = os.path.abspath(os.path.join(base, rel.replace("/", os.sep)))
    try:
        if os.path.commonpath([base, candidate]) != base:
            raise WizardError(f"拒绝逃逸出目标目录的路径: {rel}")
    except ValueError as exc:
        raise WizardError(f"拒绝跨盘符/非法目标路径: {rel}") from exc
    parts = [part for part in rel.replace("\\", "/").split("/") if part]
    cur = Path(base)
    for index, part in enumerate(parts):
        cur = cur / part
        if not (cur.exists() or _is_link_path(cur)):
            continue
        if _is_link_path(cur):
            if index == len(parts) - 1:
                raise WizardError(f"拒绝覆盖目标中已存在的符号链接/junction 文件: {rel}")
            try:
                resolved = cur.resolve(strict=True)
            except (OSError, RuntimeError) as exc:
                raise WizardError(f"拒绝无法解析的符号链接/junction: {rel}") from exc
            if not _path_within(resolved, Path(base)):
                raise WizardError(f"拒绝目标父链符号链接/junction 逃逸出目标目录: {rel}")
    return Path(candidate)


def verify_imported_models(models_dir, imported_rel, verify_mod, output=print) -> bool:
    """复用 verify_face_models 的校验函数核对导入文件完整性与 manifest 引脚。"""
    models_dir = Path(models_dir)
    ok = True
    output("[校验] 复用 scripts/verify_face_models.py 逻辑（sha256_hex / is_lfs_pointer / load_manifest_pins）...")
    for rel in imported_rel:
        path = models_dir / rel
        if not path.is_file():
            output(f"[VERIFY][FAIL] {rel}: 文件缺失")
            ok = False
            continue
        try:
            if path.stat().st_size == 0:
                output(f"[VERIFY][FAIL] {rel}: 空文件")
                ok = False
                continue
            if verify_mod.is_lfs_pointer(str(path)):
                output(f"[VERIFY][FAIL] {rel}: Git LFS pointer")
                ok = False
                continue
            digest = verify_mod.sha256_hex(str(path))
        except OSError as exc:
            output(f"[VERIFY][FAIL] {rel}: 无法读取 ({exc})")
            ok = False
            continue
        output(f"[VERIFY][PASS] {rel} sha256={digest}")

    profiles = getattr(verify_mod, "PROFILES", {}) or {}
    for profile in sorted(profiles):
        files = profiles[profile]
        target_map = {key: _strip_models_prefix(rel) for key, rel in files.items()}
        manifest_path = models_dir / "android" / profile / "manifest.json"
        existing = []
        for key, rel in target_map.items():
            path = models_dir / rel
            try:
                if path.is_file() and path.stat().st_size > 0 and not verify_mod.is_lfs_pointer(str(path)):
                    existing.append(key)
            except OSError:
                existing.append(key)
        if not existing and not manifest_path.is_file():
            continue
        pins = _load_pins_for_models(verify_mod, profile, models_dir)
        if pins is None:
            output(
                f"[VERIFY][WARN] {profile}: 未找到 models/android/{profile}/manifest.json，"
                "跳过引脚比对（仅做完整性校验）"
            )
            continue
        for key in sorted(files):
            target_rel = target_map[key]
            path = models_dir / target_rel
            pin = str(pins.get(key, "") or "")
            if not path.is_file() or path.stat().st_size == 0:
                output(f"[VERIFY][未导入] {profile} {key}: {target_rel}")
                continue
            try:
                if verify_mod.is_lfs_pointer(str(path)):
                    output(f"[VERIFY][FAIL] {profile} {key}: Git LFS pointer")
                    ok = False
                    continue
                actual = verify_mod.sha256_hex(str(path))
            except OSError as exc:
                output(f"[VERIFY][FAIL] {profile} {key}: 无法读取 ({exc})")
                ok = False
                continue
            if not pin:
                output(f"[VERIFY][FAIL] {profile} {key}: manifest 缺引脚")
                ok = False
                continue
            if actual != pin:
                output(f"[VERIFY][FAIL] {profile} {key}: SHA-256 与 manifest 引脚不符")
                ok = False
                continue
            output(f"[VERIFY][PASS] {profile} {key}: {target_rel} SHA-256 与 manifest 引脚匹配")
    output("校验结论: " + ("PASS" if ok else "FAIL"))
    return ok


def _emit_quantize_guidance(root, models_dir, output):
    checks = [
        ("scrfd", "scrfd_face_detect_ncnn"),
        ("arcface", "arcface_ncnn"),
        ("mobilefacenet", "mobilefacenet_ncnn"),
    ]
    emitted = []
    for model, rel_dir in checks:
        directory = Path(models_dir) / rel_dir
        if not directory.is_dir():
            continue
        params = sorted(directory.glob("*.param"))
        bins = sorted(directory.glob("*.bin"))
        if not params or not bins:
            continue
        emitted.append((model, directory, params))
    if not emitted:
        return
    calib_display = _display_path(root, Path(models_dir) / "calib_images")
    output_display = _display_path(root, Path(models_dir) / "int8")
    output("[量化引导] 以下命令需你确认后手动执行（向导不自动执行量化）：")
    for model, directory, params in emitted:
        fp32_display = _display_path(root, directory)
        output(
            f"  python scripts/quantize_ncnn_int8.py --model {model} "
            f"--fp32-dir {fp32_display} --calib-dir {calib_display} --output-dir {output_display}"
        )
        if len(params) > 1:
            output(f"    # 注意: {fp32_display} 含多组 .param/.bin，量化前请仅保留一组同名配对")


def _makedirs_tracked(parent: Path):
    created = []
    missing = []
    cur = Path(parent)
    while not cur.exists():
        missing.append(cur)
        if cur.parent == cur:
            break
        cur = cur.parent
    for directory in reversed(missing):
        directory.mkdir(exist_ok=True)
        created.append(directory)
    return created


def _rollback_import_ops(ops, created_dirs, output):
    rolled = []
    for op in reversed(ops):
        rel = op["rel"]
        dest = op["dest"]
        backup = op.get("backup")
        temp = op.get("temp")
        try:
            if backup is not None and backup.exists():
                os.replace(backup, dest)
                rolled.append(("恢复", rel))
            elif not op["existed"] and (dest.exists() or dest.is_symlink()):
                dest.unlink()
                rolled.append(("删除", rel))
            if temp is not None and temp.exists():
                temp.unlink()
        except OSError as exc:
            output(f"[回滚][WARN] {rel}: {exc}")
    for directory in sorted(created_dirs, key=lambda item: len(str(item)), reverse=True):
        try:
            directory.rmdir()
        except OSError:
            pass
    return rolled


def run_import_models(
    root=ROOT,
    source=None,
    target=None,
    dry_run=False,
    yes=False,
    input_fn=None,
    output=print,
    verify_module=None,
    runner=None,
):
    del runner  # 校验在进程内复用 verify_face_models 函数，不启动外部命令、不联网
    root = Path(root)
    output("=== 本地模型导入与校验引导（绝不联网下载） ===")
    if source is None or not str(source).strip():
        output("错误：必须通过 --source 提供本地模型目录或压缩包（不接受 URL，不自动下载）。")
        return 1
    source_text = str(source).strip()
    if _is_url(source_text):
        output(
            f"错误：拒绝 URL 来源: {source_text}；本向导绝不自动从外网下载模型权重，"
            "请自行获取并确认许可后使用本地目录或压缩包。"
        )
        return 1
    try:
        verify_mod = verify_module or _load_verify_module()
    except WizardError as exc:
        output(f"错误：{exc}")
        return 1
    source_path = Path(source_text).expanduser()
    if not source_path.is_absolute():
        root_candidate = root / source_path
        source_path = root_candidate if root_candidate.exists() else source_path
    if not source_path.exists():
        output(f"错误：本地模型来源不存在: {source_path}")
        return 1
    if target is None:
        target_path = root / "models"
    else:
        target_path = _resolve(root, target)

    try:
        entries, skipped = _collect_import_entries(source_path, verify_mod)
    except WizardError as exc:
        output(f"错误：{exc}")
        return 1
    if not entries:
        output(
            "错误：未找到可导入的模型文件（支持 .param/.bin/.onnx/.pb/.pbtxt/.caffemodel/.tflite/.pt "
            "及 manifest/license 文本）。"
        )
        return 1

    output(f"来源（本地）: {source_path}")
    output(f"目标 models 目录: {target_path}")
    output("许可确认：仅可导入你已自行获取并确认许可的本地模型；本向导绝不联网、不下载权重、不执行量化。")
    output(f"将导入 {len(entries)} 个文件:")
    for rel, data in entries:
        output(f"  + {rel} ({len(data)} B)")
    manifest_skipped = [rel for rel in skipped if _is_manifest_rel(rel)]
    other_skipped = [rel for rel in skipped if not _is_manifest_rel(rel)]
    if manifest_skipped:
        preview = ", ".join(manifest_skipped[:10])
        suffix = " ..." if len(manifest_skipped) > 10 else ""
        output(
            f"[WARN] 已跳过来源 manifest.json（不复制、不覆盖目标引脚）: {preview}{suffix}"
        )
        output(
            "       校验只以目标导入前已有 manifest 为基准；目标原本没有 manifest 时仅做完整性校验，"
            "来源 manifest 不会被当作校验基准。"
        )
    if other_skipped:
        preview = ", ".join(other_skipped[:10])
        suffix = " ..." if len(other_skipped) > 10 else ""
        output(f"已跳过 {len(other_skipped)} 个非模型文件: {preview}{suffix}")

    if dry_run:
        output(
            "[dry-run] 仅打印导入计划，不写入文件；正式导入后将调用 scripts/verify_face_models.py "
            "校验逻辑并打印量化引导。"
        )
        return 0

    if not yes:
        if not _confirm(input_fn, output, "确认复制以上文件到目标 models 目录? [y/N] "):
            output("已取消导入，未写入任何文件。")
            return 1

    ops = []
    created_dirs = []
    written = []
    try:
        for index, (rel, data) in enumerate(entries):
            dest = _safe_join(target_path, rel)
            if dest.exists() and dest.is_dir():
                raise WizardError(f"拒绝覆盖已存在目录: {rel}")
            created = _makedirs_tracked(dest.parent)
            created_dirs.extend(created)
            existed = dest.exists()
            temp = dest.parent / f".dev-wizard-tmp-{os.getpid()}-{index}-{dest.name}"
            backup = None
            op = {
                "rel": rel, "dest": dest, "existed": existed,
                "backup": None, "temp": temp,
            }
            try:
                with open(temp, "wb") as handle:
                    handle.write(data)
                if existed:
                    backup = dest.parent / f".dev-wizard-bak-{os.getpid()}-{index}-{dest.name}"
                    os.replace(dest, backup)
                    op["backup"] = backup
                os.replace(temp, dest)
            except OSError:
                if backup is not None and backup.exists():
                    try:
                        os.replace(backup, dest)
                    except OSError:
                        pass
                try:
                    if temp.exists():
                        temp.unlink()
                except OSError:
                    pass
                raise
            ops.append(op)
            written.append(rel)
    except (OSError, WizardError) as exc:
        rolled = _rollback_import_ops(ops, created_dirs, output)
        output(f"错误：写入失败: {exc}")
        rolled_text = ", ".join(f"{action}:{rel}" for action, rel in rolled) or "无已写文件"
        output(f"已回滚本次导入: {rolled_text}")
        return 1
    output(f"已复制 {len(written)} 个文件到 {target_path}；本次写入清单: {', '.join(written)}")

    ok = verify_imported_models(target_path, written, verify_mod=verify_mod, output=output)
    if not ok:
        rolled = _rollback_import_ops(ops, created_dirs, output)
        rolled_text = ", ".join(f"{action}:{rel}" for action, rel in rolled) or "无已写文件"
        output("模型校验未通过，已回滚本次导入（恢复旧文件/删除新文件）: " + rolled_text)
        output("请检查上述 FAIL 项后重新导入。")
        return 1
    for op in ops:
        backup = op.get("backup")
        if backup is not None and backup.exists():
            try:
                backup.unlink()
            except OSError:
                pass
    _emit_quantize_guidance(root, target_path, output)
    output("模型导入与校验完成（未执行量化，未联网）。")
    return 0


# ── optional-tools ────────────────────────────────────────────────────

def _cmd_path(root, path) -> str:
    return _display_path(root, path)


def _ffmpegkit_plan(root, platform, env, work_dir=None):
    root = Path(root)
    work = _resolve(root, work_dir) if work_dir else (root / "cache" / "builds" / "ffmpegkit-rebuild")
    prepare_output = work / "prepare"
    source_dir = prepare_output / "ffmpeg-kit-6.0.LTS"
    consumer_rules = source_dir / "android" / "ffmpeg-kit-android-lib" / "consumer-rules.pro"
    native_output = work / "native"
    java_output = work / "java"
    candidate_aar = work / "ffmpeg-kit.aar"
    bundle_report = work / "bundle-report.json"
    sm_dir = root / "cache" / "dependency-sources" / "smart-exception" / "0.2.1"
    smart_common = sm_dir / "smart-exception-common-0.2.1-sources.jar"
    smart_java = sm_dir / "smart-exception-java-0.2.1-sources.jar"
    smart_license = sm_dir / "LICENSE.txt"
    source_zip = root / "cache" / "ffmpeg-kit-6.0.LTS.zip"
    mirrors_name = "mirrors.windows.json" if platform == "windows" else "mirrors.wsl.json"
    mirrors_json = root / "cache" / "dependency-sources" / mirrors_name

    sdk_value = str(env.get("ANDROID_HOME", "") or "").strip() or str(env.get("ANDROID_SDK_ROOT", "") or "").strip()
    ndk_value = str(env.get("ANDROID_NDK_HOME", "") or "").strip()
    sdk_root = Path(sdk_value) if sdk_value else None
    ndk_root = Path(ndk_value) if ndk_value else None
    android_jar = (sdk_root / "platforms" / ANDROID_PLATFORM / "android.jar") if sdk_root else None
    android_jar_text = str(android_jar) if android_jar else f"<ANDROID_HOME>/platforms/{ANDROID_PLATFORM}/android.jar"
    sdk_text = str(sdk_root) if sdk_root else "<ANDROID_HOME>"
    ndk_text = str(ndk_root) if ndk_root else "<ANDROID_NDK_HOME>"

    javac_path = None
    java_home = str(env.get("JAVA_HOME", "") or "").strip()
    if java_home:
        for candidate in (
            Path(java_home) / "bin" / "javac.exe",
            Path(java_home) / "bin" / "javac",
        ):
            if candidate.is_file():
                javac_path = str(candidate)
                break
    if javac_path is None:
        path_entries = env.get("PATH") or env.get("Path")
        if path_entries:
            found = shutil.which("javac", path=str(path_entries))
            if found:
                javac_path = found
    javac_text = javac_path or "<JAVA_HOME>/bin/javac"
    py = _python_executable()

    commands = [
        [
            py, _cmd_path(root, root / "scripts" / "ffmpegkit" / "prepare-native.py"),
            "--source-zip", _cmd_path(root, source_zip),
            "--mirrors", _cmd_path(root, mirrors_json),
            "--output", _cmd_path(root, prepare_output),
            "--jobs", "6",
        ],
        [
            "bash", _cmd_path(root, root / "scripts" / "ffmpegkit" / "run-native.sh"),
            "--source-dir", _cmd_path(root, source_dir),
            "--sdk-root", sdk_text,
            "--ndk-root", ndk_text,
        ],
        [
            py, _cmd_path(root, root / "scripts" / "ffmpegkit" / "collect-native.py"),
            "--source-dir", _cmd_path(root, source_dir),
            "--ndk-root", ndk_text,
            "--output", _cmd_path(root, native_output),
        ],
        [
            py, _cmd_path(root, root / "scripts" / "ffmpegkit" / "build-java.py"),
            "--source-dir", _cmd_path(root, source_dir),
            "--common-sources", _cmd_path(root, smart_common),
            "--java-sources", _cmd_path(root, smart_java),
            "--android-jar", android_jar_text,
            "--javac", javac_text,
            "--output", _cmd_path(root, java_output),
        ],
        [
            py, _cmd_path(root, root / "scripts" / "ffmpegkit" / "bundle-aar.py"),
            "--native-libs", _cmd_path(root, native_output / "libs"),
            "--resources", _cmd_path(root, native_output / "res"),
            "--platform-libraries", _cmd_path(root, native_output / "platform-libraries.json"),
            "--classes-jar", _cmd_path(root, java_output / "classes.jar"),
            "--consumer-rules", _cmd_path(root, consumer_rules),
            "--licenses", _cmd_path(root, smart_license),
            "--output", _cmd_path(root, candidate_aar),
            "--report", _cmd_path(root, bundle_report),
        ],
    ]

    missing = []
    for name in (
        "prepare-native.py", "run-native.sh", "collect-native.py",
        "build-java.py", "bundle-aar.py",
    ):
        script = root / "scripts" / "ffmpegkit" / name
        if not script.is_file():
            missing.append(f"缺少 scripts/ffmpegkit/{name}")
    required_root_files = [
        source_zip,
        mirrors_json,
        smart_common,
        smart_java,
        smart_license,
    ]
    for path in required_root_files:
        if not path.is_file():
            missing.append(f"缺少 {_cmd_path(root, path)}（见 scripts/ffmpegkit/README.md 固定输入）")
    if sdk_root is None:
        missing.append("未设置 ANDROID_HOME/ANDROID_SDK_ROOT")
    elif not sdk_root.is_dir():
        missing.append(f"Android SDK 目录不存在: {sdk_root}")
    elif not android_jar.is_file():
        missing.append(f"缺少 Android 平台 jar: {android_jar}")
    if ndk_root is None:
        missing.append("未设置 ANDROID_NDK_HOME")
    elif not ndk_root.is_dir():
        missing.append(f"Android NDK 目录不存在: {ndk_root}")
    if javac_path is None:
        missing.append("未找到 javac（请设置 JAVA_HOME 指向 JDK 21）")
    for output_path in (prepare_output, native_output, java_output, candidate_aar, bundle_report):
        if output_path.exists():
            missing.append(
                f"输出路径已存在，拒绝覆盖旧证据: {_cmd_path(root, output_path)}"
                "（请更换 --work-dir 或清理后重试）"
            )
    return {
        "commands": commands,
        "missing": missing,
        "outputs": {"candidate_aar": _cmd_path(root, candidate_aar)},
    }


def build_ffmpegkit_plan(root, platform, env, work_dir=None):
    return _ffmpegkit_plan(root, platform, env, work_dir)


def build_package_command(root, platform, mode):
    script = _cmd_path(root, Path(root) / "scripts" / "package_portable.py")
    py = _python_executable()
    if mode == "normal":
        return (
            [py, script, "--platform", platform, "--build"],
            "普通便携版（经 package_portable.py 四道阻断门禁，默认输出 cache/dist）",
        )
    if mode == "ncnn":
        return (
            [py, script, "--platform", platform, "--build", "--with-ncnn"],
            "--with-ncnn 便携版（需有效 NCNN_DIR 且 Windows ncnn.lib 无 MSVCRT /MD 混链；四道阻断门禁不变）",
        )
    if mode == "host-ffmpeg":
        return (
            None,
            "保留宿主 FFmpeg 版仅用于本机自测说明：便携包固定走 1A 极简依赖（Linux 关闭宿主 FFmpeg），"
            "向导不提供绕过或弱化四道门禁的参数；本机自测请直接使用宿主构建树产物，"
            "需要便携分发时仍须执行普通或 --with-ncnn 便携打包并通过四道门禁。",
        )
    raise WizardError(f"不支持的打包模式: {mode}")


def _run_ffmpegkit_tool(root, platform, dry_run, yes_gpl, yes, input_fn, output, runner, env, work_dir):
    plan = _ffmpegkit_plan(root, platform, env, work_dir)
    output("=== FFmpegKit 6.0.LTS 本地重建引导（GPL 显式确认） ===")
    for line in FFMPEGKIT_GPL_LINES:
        output(line)
    output("将执行的固定链路命令（顺序见 scripts/ffmpegkit/README.md）：")
    for cmd in plan["commands"]:
        output("  " + _format_command(cmd))
    output(
        "说明：新候选 AAR 输出到 "
        + plan["outputs"]["candidate_aar"]
        + "，确认后再单独集成到 app/libs/ffmpeg-kit.aar；不自动覆盖旧证据或消费件。"
    )
    if not yes_gpl:
        if not _confirm(input_fn, output, "确认已理解上述 GPL 许可提示并继续? [y/N] "):
            output("未确认 GPL 许可：已取消，未执行任何 ffmpegkit 命令，未写入任何文件。")
            return 1
    if dry_run:
        output("[dry-run] 仅打印计划命令，未执行 ffmpegkit 链路、未写入任何文件。")
        return 0
    if plan["missing"]:
        output("[错误] FFmpegKit 固定输入不齐备，未执行任何命令：")
        for item in plan["missing"]:
            output("  - " + item)
        return 1
    if not yes:
        if not _confirm(input_fn, output, "确认执行以上 FFmpegKit 重建命令? [y/N] "):
            output("已取消执行，未触发任何 ffmpegkit 命令。")
            return 1
    for cmd in plan["commands"]:
        output("[执行] " + _format_command(cmd))
        rc, out, err = runner(cmd, cwd=str(root), env=env, timeout=7200)
        if out:
            output(out.rstrip())
        if err:
            output(err.rstrip())
        if rc != 0:
            script = cmd[1] if len(cmd) > 1 else cmd[0]
            output(f"[错误] FFmpegKit 步骤失败 rc={rc}: {script}")
            return 1
    output(
        "FFmpegKit 重建完成；候选 AAR: "
        + plan["outputs"]["candidate_aar"]
        + "；请核验摘要与设备验证后再单独集成到 app/libs/ffmpeg-kit.aar（未自动覆盖消费件）。"
    )
    return 0


def _run_package_tool(root, platform, mode, dry_run, yes, input_fn, output, runner, env):
    try:
        cmd, desc = build_package_command(root, platform, mode)
    except WizardError as exc:
        output(f"错误：{exc}")
        return 1
    output("=== 便携打包参数引导（package_portable.py） ===")
    output(f"模式: {mode}")
    output(desc)
    output(
        "许可摘要：便携包内为本仓库构建的软件与第三方组件，主要开源许可包括 OpenCV（Apache-2.0）"
        "与启用 ncnn 时的 ncnn（BSD-3-Clause）；完整第三方许可与再分发义务见 CREDITS.md。"
    )
    output("说明：打包器保持 P3-2 四道阻断门禁，不提供跳过冒烟或绕过门禁的参数；仅本地执行、不进 CI。")
    if cmd is None:
        output("未生成可执行打包命令（仅本机自测说明，不绕过四道门禁）。")
        return 0
    prefix = "[dry-run] 命令: " if dry_run else "将执行命令: "
    output(prefix + _format_command(cmd))
    if dry_run:
        output("[dry-run] 仅打印命令，未执行打包。")
        return 0
    if not yes:
        if not _confirm(input_fn, output, "确认执行以上便携打包命令? [y/N] "):
            output("已取消执行。")
            return 1
    output("[执行] " + _format_command(cmd))
    rc, out, err = runner(cmd, cwd=str(root), env=env, timeout=7200)
    if out:
        output(out.rstrip())
    if err:
        output(err.rstrip())
    if rc != 0:
        output(f"[错误] 便携打包失败 rc={rc}")
        return 1
    return 0


def run_optional_tools(
    root=ROOT,
    platform=None,
    ffmpegkit=False,
    package=None,
    dry_run=False,
    yes_gpl=False,
    yes=False,
    input_fn=None,
    output=print,
    runner=None,
    env=None,
    work_dir=None,
):
    root = Path(root)
    env = os.environ if env is None else env
    runner = runner or default_runner
    platform = platform or _host_platform()
    if ffmpegkit and package:
        output("错误：--ffmpegkit 与 --package 不能同时使用。")
        return 2
    if not ffmpegkit and not package:
        output(
            "请指定 optional-tools 子选项：--ffmpegkit 或 --package normal|ncnn|host-ffmpeg。"
        )
        return 2
    if ffmpegkit:
        return _run_ffmpegkit_tool(
            root, platform, dry_run, yes_gpl, yes, input_fn, output, runner, env, work_dir
        )
    return _run_package_tool(root, platform, package, dry_run, yes, input_fn, output, runner, env)


# ── 交互菜单与 CLI ────────────────────────────────────────────────────

def _menu_optional_tools(root, platform, dry_run, env, runner, input_fn, output):
    output("")
    output("--- 可选工具 ---")
    output("[1] FFmpegKit 重建（需显式确认 GPL 许可）")
    output("[2] 便携打包：普通便携版")
    output("[3] 便携打包：--with-ncnn 便携版")
    output("[4] 保留宿主 FFmpeg 版（仅本机自测说明）")
    output("[0] 返回")
    choice = _ask(input_fn, output, "请选择 [0-4]: ")
    if choice is None:
        return "eof"
    choice = choice.strip()
    if choice in ("", "0"):
        return "back"
    if choice == "1":
        run_optional_tools(
            root=root, platform=platform, ffmpegkit=True, package=None,
            dry_run=dry_run, yes_gpl=False, yes=False, input_fn=input_fn,
            output=output, runner=runner, env=env,
        )
    elif choice == "2":
        run_optional_tools(
            root=root, platform=platform, ffmpegkit=False, package="normal",
            dry_run=dry_run, yes_gpl=False, yes=False, input_fn=input_fn,
            output=output, runner=runner, env=env,
        )
    elif choice == "3":
        run_optional_tools(
            root=root, platform=platform, ffmpegkit=False, package="ncnn",
            dry_run=dry_run, yes_gpl=False, yes=False, input_fn=input_fn,
            output=output, runner=runner, env=env,
        )
    elif choice == "4":
        run_optional_tools(
            root=root, platform=platform, ffmpegkit=False, package="host-ffmpeg",
            dry_run=dry_run, yes_gpl=False, yes=False, input_fn=input_fn,
            output=output, runner=runner, env=env,
        )
    else:
        output("无效选择，请输入 0-4 之间的编号。")
    return "ok"


def run_menu(root=ROOT, platform=None, dry_run=False, env=None, runner=None, input_fn=None, output=print):
    root = Path(root)
    env = os.environ if env is None else env
    runner = runner or default_runner
    platform = platform or _host_platform()
    while True:
        output("")
        output("=== rk3288_opencv 本地开发向导 ===")
        if dry_run:
            output("（当前为 dry-run 模式：各动作只打印计划/命令）")
        output("[1] 环境体检")
        output("[2] 编译静态 ncnn")
        output("[3] 模型导入与校验")
        output("[4] 可选工具")
        output("[0] 退出")
        choice = _ask(input_fn, output, "请选择 [0-4]: ")
        if choice is None:
            output("未检测到交互输入（EOF），已退出向导。")
            return 0
        choice = choice.strip()
        if choice in ("", "0", "q", "quit", "exit"):
            return 0
        if choice == "1":
            run_doctor(
                platform=platform, root=root, env=env, runner=runner,
                output=output, dry_run=dry_run,
            )
        elif choice == "2":
            default_source = "cache/deps/ncnn-src"
            answer = _ask(input_fn, output, f"ncnn 本地源码目录 [默认 {default_source}]: ")
            if answer is None:
                output("未检测到交互输入（EOF），已退出向导。")
                return 0
            source_value = answer.strip() or default_source
            run_build_ncnn(
                root=root, platform=platform, source=_resolve(root, source_value),
                prefix=None, build_dir=None, dry_run=dry_run, yes=False,
                input_fn=input_fn, output=output, runner=runner, env=env,
            )
        elif choice == "3":
            source_answer = _ask(input_fn, output, "本地模型目录或压缩包路径（不接受 URL）: ")
            if source_answer is None:
                output("未检测到交互输入（EOF），已退出向导。")
                return 0
            if not source_answer.strip():
                output("未提供来源，返回菜单。")
                continue
            target_answer = _ask(input_fn, output, "目标 models 目录 [默认 models]: ")
            if target_answer is None:
                output("未检测到交互输入（EOF），已退出向导。")
                return 0
            target_value = target_answer.strip() or "models"
            run_import_models(
                root=root, source=source_answer.strip(), target=target_value,
                dry_run=dry_run, yes=False, input_fn=input_fn, output=output,
            )
        elif choice == "4":
            state = _menu_optional_tools(root, platform, dry_run, env, runner, input_fn, output)
            if state == "eof":
                output("未检测到交互输入（EOF），已退出向导。")
                return 0
        else:
            output("无效选择，请输入 0-4 之间的编号。")


def build_parser():
    parser = argparse.ArgumentParser(
        prog="dev-wizard.py",
        description="本地交互式环境体检与可选依赖引导向导（纯本地、不联网、不改宿主机全局环境）",
    )
    parser.add_argument(
        "--dry-run", dest="menu_dry_run", action="store_true",
        help="无参数交互菜单模式下的 dry-run：各动作只打印计划/命令",
    )
    sub = parser.add_subparsers(dest="command")

    p_doctor = sub.add_parser("doctor", help="环境体检（只读，不访问网络）")
    p_doctor.add_argument("--platform", choices=("windows", "linux"), default=None, help="检查平台（默认宿主平台）")
    p_doctor.add_argument("--dry-run", action="store_true", help="只读体检（无副作用，兼容统一 --dry-run 约定）")

    p_build = sub.add_parser("build-ncnn", help="引导本地编译安装静态 ncnn（严格 /MT）")
    p_build.add_argument("--platform", choices=("windows", "linux"), default=None, help="目标平台（默认宿主平台）")
    p_build.add_argument("--source", default=None, help="本地 ncnn 源码目录（默认 cache/deps/ncnn-src）")
    p_build.add_argument("--prefix", default=None, help="安装前缀（默认 cache/deps/ncnn）")
    p_build.add_argument("--build-dir", default=None, help="构建目录（默认 <prefix>/build）")
    p_build.add_argument("--dry-run", action="store_true", help="只打印计划与命令，不创建目录不编译")
    p_build.add_argument("--yes", action="store_true", help="显式确认执行编译与安装")

    p_import = sub.add_parser("import-models", help="导入本地模型并复用 verify_face_models 校验")
    p_import.add_argument("--source", required=True, help="本地模型目录或 zip/tar 压缩包（拒绝 URL）")
    p_import.add_argument("--target", default=None, help="目标 models 目录（默认仓库 models/）")
    p_import.add_argument("--dry-run", action="store_true", help="只打印导入计划，不写入文件")
    p_import.add_argument("--yes", action="store_true", help="显式确认复制文件")

    p_optional = sub.add_parser("optional-tools", help="可选工具：FFmpegKit（GPL 显式确认）或便携打包引导")
    p_optional.add_argument("--ffmpegkit", action="store_true", help="重建 FFmpegKit（需显式 --yes-gpl 或交互确认 GPL）")
    p_optional.add_argument("--package", choices=("normal", "ncnn", "host-ffmpeg"), default=None, help="便携打包模式引导")
    p_optional.add_argument("--platform", choices=("windows", "linux"), default=None, help="目标平台（默认宿主平台）")
    p_optional.add_argument("--dry-run", action="store_true", help="只打印计划与命令，不执行")
    p_optional.add_argument("--yes-gpl", action="store_true", help="显式确认理解 GPL 许可提示")
    p_optional.add_argument("--yes", action="store_true", help="显式确认执行（打包/已确认 GPL 后的重建）")
    p_optional.add_argument("--work-dir", default=None, help="FFmpegKit 重建中间输出目录（默认 cache/builds/ffmpegkit-rebuild）")
    return parser


def main(argv=None) -> int:
    configure_stdio()
    parser = build_parser()
    args = parser.parse_args(argv)
    dry_run = bool(getattr(args, "dry_run", False) or getattr(args, "menu_dry_run", False))
    if args.command is None:
        return run_menu(
            root=ROOT, platform=_host_platform(), dry_run=dry_run,
            env=os.environ, runner=default_runner, output=print,
        )
    try:
        if args.command == "doctor":
            return run_doctor(
                platform=args.platform or _host_platform(), root=ROOT,
                env=os.environ, runner=default_runner, output=print, dry_run=dry_run,
            )
        if args.command == "build-ncnn":
            return run_build_ncnn(
                root=ROOT, platform=args.platform or _host_platform(),
                source=args.source, prefix=args.prefix, build_dir=args.build_dir,
                dry_run=dry_run, yes=args.yes, output=print,
                runner=default_runner, env=os.environ,
            )
        if args.command == "import-models":
            return run_import_models(
                root=ROOT, source=args.source, target=args.target,
                dry_run=dry_run, yes=args.yes, output=print,
            )
        if args.command == "optional-tools":
            return run_optional_tools(
                root=ROOT, platform=args.platform or _host_platform(),
                ffmpegkit=args.ffmpegkit, package=args.package,
                dry_run=dry_run, yes_gpl=args.yes_gpl, yes=args.yes,
                output=print, runner=default_runner, env=os.environ,
                work_dir=args.work_dir,
            )
    except WizardError as exc:
        print(f"错误：{exc}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("已中断", file=sys.stderr)
        return 130
    return 2


if __name__ == "__main__":
    sys.exit(main())
