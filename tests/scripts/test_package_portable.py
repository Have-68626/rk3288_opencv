"""P3-2: local portable bundle packager gates, packaging flow and one-click launchers regression.

All tests are deterministic: no real OpenCV rebuild, no real network, no real PIN/Token.
"""

import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest import mock
import zipfile

ROOT = Path(__file__).resolve().parents[2]
SCRIPTS = ROOT / "scripts"
PORTABLE_DIR = SCRIPTS / "portable"
PACKAGE_PY = SCRIPTS / "package_portable.py"
WIN_BAT = SCRIPTS / "package-portable-win.bat"
LINUX_SH = SCRIPTS / "package-portable-linux.sh"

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


def _make_pe32_plus(imports):
    """Build a minimal valid PE32+ image with the given imported DLL names."""
    data = bytearray(0x400)
    data[0:2] = b"MZ"
    e_lfanew = 0x80
    struct.pack_into("<I", data, 0x3C, e_lfanew)
    data[e_lfanew:e_lfanew + 4] = b"PE\0\0"
    coff = e_lfanew + 4
    struct.pack_into("<H", data, coff, 0x8664)  # AMD64
    struct.pack_into("<H", data, coff + 2, 1)  # NumberOfSections
    struct.pack_into("<H", data, coff + 16, 0xF0)  # SizeOfOptionalHeader
    struct.pack_into("<H", data, coff + 18, 0x22)
    opt = coff + 20
    struct.pack_into("<H", data, opt, 0x20B)  # PE32+
    struct.pack_into("<I", data, opt + 108, 16)  # NumberOfRvaAndSizes

    raw_off = 0x200
    raw_size = 0x200
    sec = opt + 0xF0
    data[sec:sec + 8] = b".idata\0\0"
    struct.pack_into("<I", data, sec + 8, raw_size)
    struct.pack_into("<I", data, sec + 12, 0x1000)
    struct.pack_into("<I", data, sec + 16, raw_size)
    struct.pack_into("<I", data, sec + 20, raw_off)

    desc_size = 20 * (len(imports) + 1)
    cur = raw_off + desc_size
    for index, name in enumerate(imports):
        encoded = name.encode("ascii") + b"\0"
        data[cur:cur + len(encoded)] = encoded
        rva = 0x1000 + (cur - raw_off)
        struct.pack_into("<I", data, raw_off + index * 20 + 12, rva)
        cur += len(encoded)
    # Import directory is data directory index 1.
    struct.pack_into("<I", data, opt + 112 + 8, 0x1000)
    struct.pack_into("<I", data, opt + 112 + 12, desc_size)
    return bytes(data)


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
    obj = _coff_object_with_drectve(directive)
    return b"!<arch>\n" + _ar_member("ncnn.o/", obj)


def _make_elf64_with_runpath(value, tag=29):
    """Build a minimal little-endian ELF64 x86_64 ET_DYN with one DT_RUNPATH/DT_RPATH entry."""
    dynstr = b"\x00" + value.encode("utf-8") + b"\x00"
    dynstr_off = 0x40
    dynamic_off = (dynstr_off + len(dynstr) + 7) & ~7
    dynamic = struct.pack("<qQ", tag, 1) + struct.pack("<qQ", 0, 0)
    shoff = (dynamic_off + len(dynamic) + 7) & ~7
    buf = bytearray(shoff + 3 * 64)
    buf[0:16] = b"\x7fELF\x02\x01\x01" + b"\x00" * 9
    struct.pack_into(
        "<HHIQQQIHHHHHH", buf, 16,
        3, 0x3E, 1, 0, 0, shoff, 0, 64, 56, 0, 64, 3, 0,
    )
    buf[dynstr_off:dynstr_off + len(dynstr)] = dynstr
    buf[dynamic_off:dynamic_off + len(dynamic)] = dynamic
    # Section 0 stays all zero. Section 1: SHT_STRTAB (.dynstr). Section 2: SHT_DYNAMIC linked to 1.
    struct.pack_into("<IIQQQQIIQQ", buf, shoff + 64, 0, 3, 2, 0, dynstr_off, len(dynstr), 0, 0, 1, 0)
    struct.pack_into(
        "<IIQQQQIIQQ", buf, shoff + 128, 0, 6, 3, 0, dynamic_off, len(dynamic), 1, 0, 8, 16,
    )
    return bytes(buf)


def _make_elf64_phdr_with_runpath(runpath=None, tag=29, needed=(), strtab_vaddr=None):
    """Build a sectionless little-endian ELF64 x86_64 ET_DYN using PT_LOAD/PT_DYNAMIC only."""
    dynstr = bytearray(b"\x00")
    needed_offsets = []
    for dep in needed:
        needed_offsets.append(len(dynstr))
        dynstr += dep.encode("utf-8") + b"\x00"
    runpath_offset = None
    if runpath is not None:
        runpath_offset = len(dynstr)
        dynstr += runpath.encode("utf-8") + b"\x00"
    phoff = 64
    phnum = 2
    dynstr_off = phoff + phnum * 56
    dynamic_off = (dynstr_off + len(dynstr) + 7) & ~7
    base_vaddr = 0x1000
    strtab_vaddr = base_vaddr + dynstr_off if strtab_vaddr is None else strtab_vaddr
    entries = [
        struct.pack("<qQ", 5, strtab_vaddr),  # DT_STRTAB
        struct.pack("<qQ", 10, len(dynstr)),  # DT_STRSZ
    ]
    for offset in needed_offsets:
        entries.append(struct.pack("<qQ", 1, offset))  # DT_NEEDED
    if runpath is not None:
        entries.append(struct.pack("<qQ", tag, runpath_offset))  # DT_RUNPATH/DT_RPATH
    entries.append(struct.pack("<qQ", 0, 0))  # DT_NULL
    dynamic = b"".join(entries)
    total_len = dynamic_off + len(dynamic)
    buf = bytearray(total_len)
    buf[0:16] = b"\x7fELF\x02\x01\x01" + b"\x00" * 9
    struct.pack_into(
        "<HHIQQQIHHHHHH", buf, 16,
        3, 0x3E, 1, 0, phoff, 0, 0, 64, 56, phnum, 0, 0, 0,
    )
    struct.pack_into(
        "<IIQQQQQQ", buf, phoff,
        1, 5, 0, base_vaddr, base_vaddr, total_len, total_len, 0x1000,  # PT_LOAD
    )
    struct.pack_into(
        "<IIQQQQQQ", buf, phoff + 56,
        2, 6, dynamic_off, base_vaddr + dynamic_off, base_vaddr + dynamic_off,
        len(dynamic), len(dynamic), 8,  # PT_DYNAMIC
    )
    buf[dynstr_off:dynstr_off + len(dynstr)] = dynstr
    buf[dynamic_off:dynamic_off + len(dynamic)] = dynamic
    return bytes(buf)


class _NamedReadelfRunner:
    def __init__(self, needed_by_name):
        self.needed_by_name = needed_by_name
        self.calls = []

    def __call__(self, cmd, cwd=None, env=None):
        self.calls.append((list(cmd), cwd, dict(env or {})))
        tool = Path(cmd[0]).name.lower()
        if tool.startswith("readelf"):
            name = Path(cmd[-1]).name
            needed = self.needed_by_name.get(name, [])
            out = "".join(
                f" 0x0000000000000001 (NEEDED)             Shared library: [{item}]\n"
                for item in needed
            )
            return 0, out, ""
        return 1, "", f"unexpected tool: {cmd[0]}"


class _FakeToolRunner:
    def __init__(self, readelf_stdout="", ldd_stdout="", readelf_rc=0, ldd_rc=0):
        self.readelf_stdout = readelf_stdout
        self.ldd_stdout = ldd_stdout
        self.readelf_rc = readelf_rc
        self.ldd_rc = ldd_rc
        self.calls = []

    def __call__(self, cmd, cwd=None, env=None):
        self.calls.append((list(cmd), cwd, dict(env or {})))
        tool = Path(cmd[0]).name.lower()
        if tool.startswith("readelf"):
            return self.readelf_rc, self.readelf_stdout, ""
        if tool.startswith("ldd"):
            return self.ldd_rc, self.ldd_stdout, ""
        return 1, "", f"unexpected tool: {cmd[0]}"


class PackagePortableTests(unittest.TestCase):
    def setUp(self):
        try:
            import package_portable
        except ImportError as exc:
            self.fail(f"scripts/package_portable.py is missing or not importable: {exc}")
        self.pp = package_portable
        self._tmp = tempfile.TemporaryDirectory(prefix="vf_pkg_test_")
        self.addCleanup(self._tmp.cleanup)
        self.tmp_path = Path(self._tmp.name)

    def _staging(self, name="stage"):
        path = self.tmp_path / name
        path.mkdir(parents=True, exist_ok=True)
        return path

    def test_gate1_blocks_model_weights_and_allows_cascade_xml(self):
        staging = self._staging("gate1")
        allowed = [
            "assets/lbpcascade_frontalface.xml",
            "models/README.txt",
            "webroot/index.html",
        ]
        for rel in allowed:
            path = staging / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("ok\n", encoding="utf-8")
        weights = [
            "models/arcface_w600k_r50.onnx",
            "models/opencv_face_detector_uint8.pb",
            "models/opencv_face_detector.pbtxt",
            "models/det.param",
            "models/det.BIN",
            "models/foo.caffemodel",
            "models/bar.tflite",
            "models/baz.pt",
            "sub/model.ONNX",
        ]
        for rel in weights:
            path = staging / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"\x00")
        violations = self.pp.check_gate1_model_weights(staging)
        self.assertTrue(violations, "weight files must be rejected")
        for rel in weights:
            self.assertTrue(
                any(rel.lower() in item.lower() for item in violations),
                f"missing gate1 violation for {rel}: {violations}",
            )
        for rel in allowed:
            self.assertFalse(
                any(rel.lower() in item.lower() for item in violations),
                f"allowed file must not be flagged: {rel}: {violations}",
            )
        for rel in weights:
            (staging / rel).unlink()
        self.assertEqual(self.pp.check_gate1_model_weights(staging), [])

    def test_gate2_blocks_data_dir_dpapi_key_and_runtime_logs(self):
        staging = self._staging("gate2")
        (staging / "data").mkdir()
        (staging / "storage" / "nested").mkdir(parents=True)
        (staging / "config").mkdir(parents=True)
        (staging / "webroot").mkdir(parents=True)
        (staging / "logs").mkdir(parents=True)
        blocked = [
            "config/config.json",
            "config/config.key",
            "config/config.key.dpapi",
            "storage/win_face_db.yml",
            "webroot/state.dpapi",
            "logs/event.log",
            "logs/app.jsonl",
            "logs/report.csv",
            "logs/other.yml",
            "data/guard/guard_token.txt",
            "data/config/config.json",
        ]
        for rel in blocked:
            path = staging / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("x\n", encoding="utf-8")
        allowed = [
            "config/holidays_sample.json",
            "config/settings.yaml",
            "models/README.txt",
            "webroot/index.html",
        ]
        for rel in allowed:
            path = staging / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("ok\n", encoding="utf-8")

        violations = self.pp.check_gate2_runtime_state(staging)
        joined = "\n".join(violations).lower()
        for needle in ("data/", "storage/", "config/config.json", ".key", ".dpapi",
                       ".yml", ".jsonl", ".csv", ".log"):
            self.assertIn(needle, joined, f"gate2 should report {needle}: {violations}")
        for rel in allowed:
            self.assertNotIn(rel.lower(), joined, f"allowed file must not be flagged: {rel}")

        clean = self._staging("gate2_clean")
        (clean / "config").mkdir()
        (clean / "config" / "holidays_sample.json").write_text("{}", encoding="utf-8")
        self.assertEqual(self.pp.check_gate2_runtime_state(clean), [])

        empty_data = self._staging("gate2_empty_data")
        (empty_data / "data").mkdir()
        self.assertTrue(self.pp.check_gate2_runtime_state(empty_data),
                        "empty data/ directory must still be rejected")

    def test_gate3_windows_pe32_parser_flags_missing_opencv_dll_and_allows_static_opencv(self):
        exe_bytes = _make_pe32_plus(["KERNEL32.dll", "api-ms-win-crt-runtime-l1-1-0.dll", "opencv_core4100.dll"])
        guard_bytes = _make_pe32_plus(["KERNEL32.dll", "ADVAPI32.dll", "BCRYPT.dll"])
        self.assertEqual(
            self.pp.parse_pe32_plus_imports(exe_bytes),
            ["KERNEL32.dll", "api-ms-win-crt-runtime-l1-1-0.dll", "opencv_core4100.dll"],
        )
        self.assertEqual(self.pp.parse_pe32_plus_imports(guard_bytes), ["KERNEL32.dll", "ADVAPI32.dll", "BCRYPT.dll"])
        with self.assertRaises(self.pp.PackageError):
            self.pp.parse_pe32_plus_imports(b"not-a-pe")

        staging = self._staging("gate3_win_missing")
        (staging / "win_local_service.exe").write_bytes(exe_bytes)
        (staging / "vf_service_guard.exe").write_bytes(guard_bytes)
        violations = self.pp.check_gate3_windows(staging)
        joined = "\n".join(violations).lower()
        self.assertIn("opencv_core4100.dll", joined)
        self.assertTrue(any("win_local_service.exe" in item for item in violations), violations)

        dll_bytes = _make_pe32_plus(["KERNEL32.dll", "USER32.dll"])
        (staging / "opencv_core4100.dll").write_bytes(dll_bytes)
        self.assertEqual(self.pp.check_gate3_windows(staging), [])

        # Case-insensitive DLL lookup against the staged root.
        upper = self._staging("gate3_win_upper")
        (upper / "win_local_service.exe").write_bytes(exe_bytes)
        (upper / "vf_service_guard.exe").write_bytes(guard_bytes)
        (upper / "OPENCV_CORE4100.DLL").write_bytes(dll_bytes)
        self.assertEqual(self.pp.check_gate3_windows(upper), [])

        # A non-system dependency of a packaged DLL must also be staged at root.
        bad_dll = _make_pe32_plus(["KERNEL32.dll", "opencv_dnn4100.dll"])
        (staging / "opencv_core4100.dll").write_bytes(bad_dll)
        violations = self.pp.check_gate3_windows(staging)
        self.assertTrue(any("opencv_dnn4100.dll" in item for item in violations), violations)

        # Static OpenCV: both exes import only system DLLs, no OpenCV DLLs present.
        static = self._staging("gate3_win_static")
        (static / "win_local_service.exe").write_bytes(_make_pe32_plus(["KERNEL32.dll"]))
        (static / "vf_service_guard.exe").write_bytes(_make_pe32_plus(["KERNEL32.dll"]))
        self.assertEqual(self.pp.check_gate3_windows(static), [])

        # Required executables must exist.
        empty = self._staging("gate3_win_empty")
        self.assertTrue(self.pp.check_gate3_windows(empty))

        # Corrupt executable should be reported as a violation, not crash.
        corrupt = self._staging("gate3_win_corrupt")
        (corrupt / "win_local_service.exe").write_bytes(b"MZ" + b"\x00" * 16)
        (corrupt / "vf_service_guard.exe").write_bytes(guard_bytes)
        self.assertTrue(self.pp.check_gate3_windows(corrupt))

    def test_gate3_linux_ldd_whitelist_blocks_ffmpeg_gtk_and_build_tree_leak(self):
        staging_posix = "/tmp/vf-stage"
        legal = "\n".join([
            "linux-vdso.so.1 (0x00007ffd1a2b3000)",
            f"libopencv_core.so.410 => {staging_posix}/lib/libopencv_core.so.410 (0x0000790012345000)",
            "libcurl.so.4 => /lib/x86_64-linux-gnu/libcurl.so.4 (0x0000790012346000)",
            "libssl.so.3 => /lib/x86_64-linux-gnu/libssl.so.3 (0x0000790012347000)",
            "libcrypto.so.3 => /lib/x86_64-linux-gnu/libcrypto.so.3 (0x0000790012348000)",
            "libstdc++.so.6 => /lib/x86_64-linux-gnu/libstdc++.so.6 (0x0000790012349000)",
            "libm.so.6 => /lib/x86_64-linux-gnu/libm.so.6 (0x000079001234a000)",
            "libgcc_s.so.1 => /lib/x86_64-linux-gnu/libgcc_s.so.1 (0x000079001234b000)",
            "libc.so.6 => /lib/x86_64-linux-gnu/libc.so.6 (0x000079001234c000)",
            "libz.so.1 => /lib/x86_64-linux-gnu/libz.so.1 (0x000079001234d000)",
            "/lib64/ld-linux-x86-64.so.2 (0x000079001234e000)",
        ])
        self.assertEqual(self.pp.parse_ldd_output(legal, staging_posix, root="/repo"), [])

        bad_cases = [
            ("ffmpeg", "libavcodec.so.60 => /lib/x86_64-linux-gnu/libavcodec.so.60 (0x1)"),
            ("gtk", "libgtk-3.so.0 => /lib/x86_64-linux-gnu/libgtk-3.so.0 (0x1)"),
            ("openjp2", "libopenjp2.so.7 => /lib/x86_64-linux-gnu/libopenjp2.so.7 (0x1)"),
            ("tbb", "libtbb.so.12 => /lib/x86_64-linux-gnu/libtbb.so.12 (0x1)"),
            ("builds_leak", "libopencv_core.so.410 => /repo/cache/builds/linux-gcc13/opencv/lib/libopencv_core.so.410 (0x1)"),
            ("source_tree_leak", "libopencv_core.so.410 => /repo/some/where/libopencv_core.so.410 (0x1)"),
            ("not_found", "libavutil.so.60 => not found"),
            ("non_whitelisted", "libweird.so.1 => /lib/x86_64-linux-gnu/libweird.so.1 (0x1)"),
            ("bad_staged_lib", f"libavformat.so.60 => {staging_posix}/lib/libavformat.so.60 (0x1)"),
        ]
        for label, line in bad_cases:
            with self.subTest(case=label):
                violations = self.pp.parse_ldd_output(line, staging_posix, root="/repo")
                self.assertTrue(violations, f"expected violation for {label}: {line}")

        # Integration through check_gate3_linux with an injected tool runner.
        staging = self._staging("gate3_linux")
        (staging / "linux_local_service").write_bytes(b"\x7fELF")
        readelf_ok = " 0x000000000000001d (RUNPATH)            Library runpath: [$ORIGIN/lib]\n"
        staging_as_posix = staging.as_posix()
        ldd_ok = "\n".join([
            "linux-vdso.so.1 (0x00007ffd1a2b3000)",
            f"libopencv_core.so.410 => {staging_as_posix}/lib/libopencv_core.so.410 (0x0000790012345000)",
            "libssl.so.3 => /lib/x86_64-linux-gnu/libssl.so.3 (0x0000790012347000)",
            "libc.so.6 => /lib/x86_64-linux-gnu/libc.so.6 (0x000079001234c000)",
            "/lib64/ld-linux-x86-64.so.2 (0x000079001234e000)",
        ])
        runner = _FakeToolRunner(readelf_stdout=readelf_ok, ldd_stdout=ldd_ok)
        self.assertEqual(self.pp.check_gate3_linux(staging, runner=runner, root=ROOT), [])
        ldd_call = next(call for call in runner.calls if Path(call[0][0]).name.lower().startswith("ldd"))
        self.assertNotIn("LD_LIBRARY_PATH", ldd_call[2])
        self.assertNotIn("LD_PRELOAD", ldd_call[2])
        self.assertEqual(ldd_call[2].get("LC_ALL"), "C")
        self.assertEqual(ldd_call[2].get("LANG"), "C")
        self.assertEqual(ldd_call[2].get("PATH"), "/usr/bin:/bin:/usr/sbin:/sbin")
        self.assertEqual(Path(ldd_call[1]).resolve(), staging.resolve())

        runpath_ok = " 0x000000000000001d (RUNPATH)            Library runpath: [$ORIGIN/lib]\n"
        self.assertEqual(self.pp.check_linux_binary_runpath(runpath_ok, "/repo"), [])
        runpath_ok_trailing_empty = (
            " 0x000000000000001d (RUNPATH)            Library runpath: [$ORIGIN/lib:]\n"
        )
        self.assertEqual(self.pp.check_linux_binary_runpath(runpath_ok_trailing_empty, "/repo"), [])
        for label, output in (
            ("lib64", " 0x000000000000001d (RUNPATH) Library runpath: [$ORIGIN/lib64]\n"),
            (
                "build_tree",
                " 0x000000000000001d (RUNPATH) Library runpath: "
                "[$ORIGIN/lib:/repo/cache/builds/linux-gcc13/opencv/lib:]\n",
            ),
            (
                "source_tree",
                " 0x000000000000001d (RPATH) Library rpath: [$ORIGIN/lib:/repo/other]\n",
            ),
            ("missing", " 0x000000000000001d (RUNPATH) Library runpath: [/usr/lib]\n"),
            (
                "extra_opt_token",
                " 0x000000000000001d (RUNPATH) Library runpath: [$ORIGIN/lib:/opt/foo]\n",
            ),
            (
                "extra_origin_parent",
                " 0x000000000000001d (RUNPATH) Library runpath: [$ORIGIN/lib:$ORIGIN/..]\n",
            ),
            (
                "extra_lib64_mixed",
                " 0x000000000000001d (RUNPATH) Library runpath: [$ORIGIN/lib:$ORIGIN/lib64]\n",
            ),
            (
                "extra_usr_lib_mixed",
                " 0x000000000000001d (RUNPATH) Library runpath: [$ORIGIN/lib:/usr/lib]\n",
            ),
            ("no_tag", " 0x0000000000000001 (NEEDED) Shared library: [libc.so.6]\n"),
        ):
            with self.subTest(runpath_case=label):
                self.assertTrue(
                    self.pp.check_linux_binary_runpath(output, "/repo"),
                    f"expected RUNPATH/RPATH violation for {label}",
                )

        # Missing $ORIGIN/lib RUNPATH must fail.
        runner_no_runpath = _FakeToolRunner(
            readelf_stdout=" 0x000000000000001d (RUNPATH) Library runpath: [/usr/lib]\n",
            ldd_stdout=ldd_ok,
        )
        violations = self.pp.check_gate3_linux(staging, runner=runner_no_runpath, root=ROOT)
        self.assertTrue(any("$ORIGIN/lib" in item or "RUNPATH" in item for item in violations), violations)

        # ldd leak inside staging is rejected even with a clean RUNPATH.
        runner_leak = _FakeToolRunner(
            readelf_stdout=readelf_ok,
            ldd_stdout=ldd_ok + "\nlibavcodec.so.60 => /lib/x86_64-linux-gnu/libavcodec.so.60 (0x1)\n",
        )
        violations = self.pp.check_gate3_linux(staging, runner=runner_leak, root=ROOT)
        self.assertTrue(any("libavcodec" in item.lower() for item in violations), violations)

    def test_with_ncnn_fails_fast_when_dir_missing_or_msvcrt_detected(self):
        good_directive = ' /FAILIFMISMATCH:"RuntimeLibrary=MT_StaticRelease" /DEFAULTLIB:"libcpmt" '
        bad_directive = ' /FAILIFMISMATCH:"RuntimeLibrary=MD_DynamicRelease" /DEFAULTLIB:"MSVCRT" '
        good_archive = _coff_archive(good_directive)
        bad_archive = _coff_archive(bad_directive)
        self.assertEqual(self.pp.find_msvcrt_linkage(good_archive), [])
        self.assertTrue(self.pp.find_msvcrt_linkage(bad_archive))

        with self.assertRaises(self.pp.PackageError):
            self.pp.validate_ncnn_dir(None, "windows")
        with self.assertRaises(self.pp.PackageError):
            self.pp.validate_ncnn_dir(str(self.tmp_path / "missing-ncnn"), "windows")

        no_config = self.tmp_path / "ncnn_no_config"
        no_config.mkdir()
        with self.assertRaises(self.pp.PackageError):
            self.pp.validate_ncnn_dir(str(no_config), "windows")

        good_dir = self.tmp_path / "ncnn_good"
        (good_dir / "lib" / "cmake" / "ncnn").mkdir(parents=True)
        (good_dir / "lib" / "cmake" / "ncnn" / "ncnnConfig.cmake").write_text(
            "set(ncnn_FOUND TRUE)\n", encoding="utf-8"
        )
        (good_dir / "lib" / "cmake" / "ncnn" / "ncnn.cmake").write_text(
            "add_library(ncnn STATIC IMPORTED)\n", encoding="utf-8"
        )
        (good_dir / "lib" / "ncnn.lib").write_bytes(good_archive)
        ncnn_root, config_path, lib_path = self.pp.validate_ncnn_dir(str(good_dir), "windows")
        self.assertEqual(Path(ncnn_root).resolve(), good_dir.resolve())
        self.assertTrue(Path(config_path).is_file())
        self.assertTrue(Path(lib_path).is_file())

        bad_dir = self.tmp_path / "ncnn_bad"
        (bad_dir / "lib" / "cmake" / "ncnn").mkdir(parents=True)
        (bad_dir / "lib" / "cmake" / "ncnn" / "ncnnConfig.cmake").write_text(
            "set(ncnn_FOUND TRUE)\nadd_library(ncnn STATIC IMPORTED)\n", encoding="utf-8"
        )
        (bad_dir / "lib" / "ncnn.lib").write_bytes(bad_archive)
        with self.assertRaises(self.pp.PackageError) as ctx:
            self.pp.validate_ncnn_dir(str(bad_dir), "windows")
        self.assertIn("MSVCRT", str(ctx.exception))

        multi_bad = self.tmp_path / "ncnn_multi_bad"
        (multi_bad / "lib" / "cmake" / "ncnn").mkdir(parents=True)
        (multi_bad / "lib" / "cmake" / "ncnn" / "ncnnConfig.cmake").write_text(
            "set(ncnn_FOUND TRUE)\nadd_library(ncnn STATIC IMPORTED)\n", encoding="utf-8"
        )
        (multi_bad / "lib" / "ncnn.lib").write_bytes(good_archive)
        (multi_bad / "extra").mkdir()
        (multi_bad / "extra" / "ncnn.lib").write_bytes(bad_archive)
        with self.assertRaises(self.pp.PackageError) as ctx:
            self.pp.validate_ncnn_dir(str(multi_bad), "windows")
        self.assertIn("MSVCRT", str(ctx.exception))

        env = os.environ.copy()
        env["NCNN_DIR"] = str(good_dir)
        build_dir = self.tmp_path / "fake_build_off"
        build_dir.mkdir()
        (build_dir / "CMakeCache.txt").write_text(
            "CMAKE_BUILD_TYPE:STRING=Release\nRK_ENABLE_NCNN:BOOL=OFF\n", encoding="utf-8"
        )
        proc = subprocess.run(
            [sys.executable, str(PACKAGE_PY), "--platform", "windows",
             "--from-build-dir", str(build_dir), "--with-ncnn", "--dry-run"],
            cwd=str(ROOT), env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60,
        )
        self.assertNotEqual(proc.returncode, 0, "from-build-dir without RK_ENABLE_NCNN=ON must fail fast")
        combined = (proc.stdout + proc.stderr).decode("utf-8", "replace")
        self.assertIn("RK_ENABLE_NCNN", combined)

        build_env = os.environ.copy()
        build_env["NCNN_DIR"] = str(good_dir)
        proc = subprocess.run(
            [sys.executable, str(PACKAGE_PY), "--platform", "windows",
             "--build", "--with-ncnn", "--dry-run"],
            cwd=str(ROOT), env=build_env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
        out = proc.stdout.decode("utf-8", "replace")
        self.assertIn("-DRK_ENABLE_NCNN=ON", out)
        self.assertIn("-DRK_NCNN_FETCHCONTENT=OFF", out)

        missing_env = os.environ.copy()
        missing_env.pop("NCNN_DIR", None)
        proc = subprocess.run(
            [sys.executable, str(PACKAGE_PY), "--platform", "windows",
             "--from-build-dir", str(build_dir), "--with-ncnn", "--dry-run"],
            cwd=str(ROOT), env=missing_env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60,
        )
        self.assertNotEqual(proc.returncode, 0, "missing NCNN_DIR must fail fast")
        combined = (proc.stdout + proc.stderr).decode("utf-8", "replace")
        self.assertIn("NCNN_DIR", combined)

        good_cmake_dir = good_dir / "lib" / "cmake" / "ncnn"
        build_on = self.tmp_path / "fake_build_on"
        build_on.mkdir()
        (build_on / "CMakeCache.txt").write_text(
            "CMAKE_BUILD_TYPE:STRING=Release\n"
            "RK_ENABLE_NCNN:BOOL=ON\n"
            f"ncnn_DIR:UNINITIALIZED={good_cmake_dir}\n"
            f"NCNN_DIR:UNINITIALIZED={good_dir}\n",
            encoding="utf-8",
        )
        proc = subprocess.run(
            [sys.executable, str(PACKAGE_PY), "--platform", "windows",
             "--from-build-dir", str(build_on), "--with-ncnn", "--dry-run"],
            cwd=str(ROOT), env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))

        proc = subprocess.run(
            [sys.executable, str(PACKAGE_PY), "--platform", "windows",
             "--from-build-dir", str(build_on), "--dry-run"],
            cwd=str(ROOT), env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60,
        )
        self.assertNotEqual(proc.returncode, 0, "cached RK_ENABLE_NCNN=ON without --with-ncnn must fail closed")
        combined = (proc.stdout + proc.stderr).decode("utf-8", "replace")
        self.assertIn("--with-ncnn", combined)

        outside_cmake = self.tmp_path / "other_ncnn" / "lib" / "cmake" / "ncnn"
        outside_cmake.mkdir(parents=True)
        invalid_caches = (
            ("missing_ncnn_dir", "RK_ENABLE_NCNN:BOOL=ON\n"),
            ("notfound_ncnn_dir", "RK_ENABLE_NCNN:BOOL=ON\nncnn_DIR:UNINITIALIZED=ncnn_DIR-NOTFOUND\n"),
            ("outside_ncnn_dir", f"RK_ENABLE_NCNN:BOOL=ON\nncnn_DIR:UNINITIALIZED={outside_cmake}\n"),
        )
        for label, cache_text in invalid_caches:
            with self.subTest(cache_case=label):
                bad_build = self.tmp_path / f"fake_build_{label}"
                bad_build.mkdir()
                (bad_build / "CMakeCache.txt").write_text(
                    "CMAKE_BUILD_TYPE:STRING=Release\n" + cache_text, encoding="utf-8"
                )
                proc = subprocess.run(
                    [sys.executable, str(PACKAGE_PY), "--platform", "windows",
                     "--from-build-dir", str(bad_build), "--with-ncnn", "--dry-run"],
                    cwd=str(ROOT), env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60,
                )
                self.assertNotEqual(proc.returncode, 0, f"{label} must fail fast")
                combined = (proc.stdout + proc.stderr).decode("utf-8", "replace")
                self.assertIn("ncnn_DIR", combined)

    def test_ncnn_config_requires_target_and_release_import_selection(self):
        good_archive = _coff_archive(
            ' /FAILIFMISMATCH:"RuntimeLibrary=MT_StaticRelease" /DEFAULTLIB:"libcpmt" '
        )
        bad_archive = _coff_archive(
            ' /FAILIFMISMATCH:"RuntimeLibrary=MD_DynamicRelease" /DEFAULTLIB:"MSVCRT" '
        )

        def make_tree(name, release_bytes=None, debug_bytes=None, declaration=True, target=True):
            root = self.tmp_path / name
            cmake_dir = root / "lib" / "cmake" / "ncnn"
            cmake_dir.mkdir(parents=True)
            (root / "lib").mkdir(parents=True, exist_ok=True)
            if release_bytes is not None:
                (root / "lib" / "ncnn.lib").write_bytes(release_bytes)
            if debug_bytes is not None:
                (root / "debug" / "lib").mkdir(parents=True)
                (root / "debug" / "lib" / "ncnn.lib").write_bytes(debug_bytes)
            config = "set(ncnn_FOUND TRUE)\n"
            if target:
                config += 'include("${CMAKE_CURRENT_LIST_DIR}/ncnn.cmake")\n'
                (cmake_dir / "ncnn.cmake").write_text(
                    'get_filename_component(_IMPORT_PREFIX "${CMAKE_CURRENT_LIST_FILE}" PATH)\n'
                    'get_filename_component(_IMPORT_PREFIX "${_IMPORT_PREFIX}" PATH)\n'
                    'get_filename_component(_IMPORT_PREFIX "${_IMPORT_PREFIX}" PATH)\n'
                    "add_library(ncnn STATIC IMPORTED)\n",
                    encoding="utf-8",
                )
            (cmake_dir / "ncnnConfig.cmake").write_text(config, encoding="utf-8")
            if declaration:
                (cmake_dir / "ncnn-release.cmake").write_text(
                    "set_target_properties(ncnn PROPERTIES\n"
                    '  IMPORTED_LOCATION_RELEASE "${_IMPORT_PREFIX}/lib/ncnn.lib"\n'
                    '  IMPORTED_LOCATION_DEBUG "${_IMPORT_PREFIX}/debug/lib/ncnn.lib"\n'
                    ")\n",
                    encoding="utf-8",
                )
            return root

        missing_target = make_tree("ncnn_missing_target", release_bytes=good_archive, target=False)
        with self.assertRaises(self.pp.PackageError) as ctx:
            self.pp.validate_ncnn_dir(str(missing_target), "windows")
        self.assertIn("ncnn", str(ctx.exception))

        namespace_target = self.tmp_path / "ncnn_namespace_target"
        namespace_cmake = namespace_target / "lib" / "cmake" / "ncnn"
        namespace_cmake.mkdir(parents=True)
        (namespace_target / "lib" / "ncnn.lib").parent.mkdir(parents=True, exist_ok=True)
        (namespace_target / "lib" / "ncnn.lib").write_bytes(good_archive)
        (namespace_cmake / "ncnnConfig.cmake").write_text(
            "set(ncnn_FOUND TRUE)\nadd_library(ncnn::ncnn INTERFACE IMPORTED)\n",
            encoding="utf-8",
        )
        self.pp.validate_ncnn_dir(str(namespace_target), "windows")

        release_mt_debug_mdd = make_tree(
            "ncnn_release_mt_debug_mdd",
            release_bytes=good_archive,
            debug_bytes=bad_archive,
            declaration=True,
        )
        _root, _config, selected_lib = self.pp.validate_ncnn_dir(str(release_mt_debug_mdd), "windows")
        self.assertEqual(
            Path(selected_lib).resolve(), (release_mt_debug_mdd / "lib" / "ncnn.lib").resolve()
        )

        release_md = make_tree(
            "ncnn_release_md",
            release_bytes=bad_archive,
            debug_bytes=good_archive,
            declaration=True,
        )
        with self.assertRaises(self.pp.PackageError) as ctx:
            self.pp.validate_ncnn_dir(str(release_md), "windows")
        self.assertIn("MSVCRT", str(ctx.exception))

        no_declaration_bad = make_tree(
            "ncnn_no_declaration_bad",
            release_bytes=good_archive,
            debug_bytes=bad_archive,
            declaration=False,
        )
        with self.assertRaises(self.pp.PackageError) as ctx:
            self.pp.validate_ncnn_dir(str(no_declaration_bad), "windows")
        self.assertIn("MSVCRT", str(ctx.exception))

    def test_smoke_cleanup_removes_temp_data_before_archive(self):
        staging = self._staging("finalize")
        (staging / "assets").mkdir()
        (staging / "assets" / "lbpcascade_frontalface.xml").write_text("<xml/>", encoding="utf-8")
        (staging / "webroot").mkdir()
        (staging / "webroot" / "index.html").write_text("<html></html>", encoding="utf-8")
        (staging / "win_local_service.exe").write_bytes(b"fake-exe")
        (staging / "vf_service_guard.exe").write_bytes(b"fake-guard")
        (staging / "vf-launcher.bat").write_bytes(b"@echo off\r\n")
        (staging / "README-PORTABLE.txt").write_text("readme\n", encoding="utf-8")
        (staging / "models").mkdir()
        (staging / "models" / "README.txt").write_text("models\n", encoding="utf-8")

        def fake_smoke(path):
            (path / "data" / "config").mkdir(parents=True)
            (path / "data" / "config" / "config.json").write_text(
                json.dumps({
                    "recognition": {"cascadePath": "assets/lbpcascade_frontalface.xml",
                                    "databasePath": "storage/win_face_db.yml",
                                    "arcFaceModelPath": "models/arcface_w600k_r50.onnx"},
                    "dnn": {"modelPath": "models/opencv_face_detector_uint8.pb",
                            "configPath": "models/opencv_face_detector.pbtxt"},
                    "log": {"logDir": "storage/win_logs"},
                }),
                encoding="utf-8",
            )
            (path / "data" / "config" / "config.key.dpapi").write_bytes(b"not-a-real-key")
            (path / "data" / "guard").mkdir(parents=True)
            (path / "data" / "guard" / "guard_token.txt").write_text("placeholder\n", encoding="utf-8")
            (path / "data" / "guard" / "engine.log").write_text("line\n", encoding="utf-8")
            (path / "data" / "storage" / "win_logs").mkdir(parents=True)
            (path / "data" / "storage" / "win_logs" / "recognition.log").write_text("x\n", encoding="utf-8")

        pkgname = "vf-service-win-x64-v0.1beta1-deadbee"
        out_dir = self.tmp_path / "dist"
        out_dir.mkdir()
        old_zip = out_dir / f"{pkgname}.zip"
        old_sha = out_dir / f"{pkgname}.zip.sha256"
        old_zip.write_bytes(b"previous-valid-archive-placeholder")
        old_sha.write_text("previous\n", encoding="utf-8")
        archive, sha_file = self.pp.finalize_package(
            staging, "windows", pkgname, out_dir, smoke=True, smoke_func=fake_smoke
        )
        self.assertFalse((staging / "data").exists(), "temporary data/ must be deleted before archive")
        self.assertEqual(archive, out_dir / f"{pkgname}.zip")
        self.assertEqual(sha_file, out_dir / f"{pkgname}.zip.sha256")
        self.assertTrue(archive.is_file())
        self.assertTrue(sha_file.is_file())

        with zipfile.ZipFile(archive) as zf:
            names = zf.namelist()
            self.assertTrue(all(name.startswith(pkgname + "/") for name in names), names)
            relative = sorted(name[len(pkgname) + 1:] for name in names if not name.endswith("/"))
            for rel in relative:
                lower = rel.lower()
                self.assertNotIn("/data/", "/" + lower, f"data leaked into archive: {rel}")
                self.assertFalse(lower.startswith("data/"), f"data leaked into archive: {rel}")
                self.assertNotIn("storage", lower.split("/"), f"storage leaked into archive: {rel}")
                self.assertNotIn("/storage/", "/" + lower)
                self.assertFalse(lower.endswith((".key", ".dpapi", ".log", ".jsonl", ".csv", ".yml")))
                self.assertNotEqual(lower.split("/")[-1], "config.json")
            self.assertIn("SHA256SUMS.txt", relative)
            sums_text = zf.read(f"{pkgname}/SHA256SUMS.txt").decode("utf-8")
            entries = {}
            for line in sums_text.splitlines():
                self.assertRegex(line, r"^[0-9a-f]{64}  .+$")
                digest, rel = line.split("  ", 1)
                entries[rel] = digest
            self.assertEqual(sorted(entries), [rel for rel in relative if rel != "SHA256SUMS.txt"])
            for rel, digest in entries.items():
                actual = hashlib.sha256(zf.read(f"{pkgname}/{rel}")).hexdigest()
                self.assertEqual(digest, actual, f"SHA256SUMS mismatch for {rel}")

        archive_digest = hashlib.sha256(archive.read_bytes()).hexdigest()
        self.assertEqual(sha_file.read_text(encoding="utf-8"), f"{archive_digest}  {archive.name}\n")

        # Failure path: partial archive/sha must be cleaned, data removed.
        staging2 = self._staging("finalize_fail")
        (staging2 / "keep.txt").write_text("keep\n", encoding="utf-8")

        def failing_smoke(path):
            (path / "data").mkdir()
            (path / "data" / "x.log").write_text("x\n", encoding="utf-8")
            raise self.pp.PackageError("simulated smoke failure")

        out2 = self.tmp_path / "dist_fail"
        with self.assertRaises(self.pp.PackageError):
            self.pp.finalize_package(staging2, "windows", pkgname, out2, smoke=True, smoke_func=failing_smoke)
        self.assertFalse((staging2 / "data").exists(), "data/ must be cleaned on smoke failure")
        self.assertFalse((out2 / f"{pkgname}.zip").exists())
        self.assertFalse((out2 / f"{pkgname}.zip.sha256").exists())

        # Pre-existing final artifacts must survive failed runs untouched.
        staging3 = self._staging("finalize_fail_existing")
        (staging3 / "keep.txt").write_text("keep\n", encoding="utf-8")
        out3 = self.tmp_path / "dist_fail_existing"
        out3.mkdir()
        dummy_zip = out3 / f"{pkgname}.zip"
        dummy_sha = out3 / f"{pkgname}.zip.sha256"
        original_archive = b"prior-good-archive-bytes"
        original_sha = b"prior-good-sha\r\n"
        dummy_zip.write_bytes(original_archive)
        dummy_sha.write_bytes(original_sha)
        with self.assertRaises(self.pp.PackageError):
            self.pp.finalize_package(staging3, "windows", pkgname, out3, smoke=True, smoke_func=failing_smoke)
        self.assertEqual(dummy_zip.read_bytes(), original_archive)
        self.assertEqual(dummy_sha.read_bytes(), original_sha)
        self.assertEqual(
            sorted(path.name for path in out3.iterdir()),
            [f"{pkgname}.zip", f"{pkgname}.zip.sha256"],
        )

        # KeyboardInterrupt during archive creation must only drop this run's temp files.
        staging_ki = self._staging("finalize_ki")
        (staging_ki / "linux_local_service").write_bytes(b"\x7fELF")
        out_ki = self.tmp_path / "dist_ki"
        out_ki.mkdir()
        ki_pkg = "vf-service-linux-x64-v0.1beta1-deadbee"
        ki_archive = out_ki / f"{ki_pkg}.tar.gz"
        ki_sha = out_ki / f"{ki_pkg}.tar.gz.sha256"
        ki_archive.write_bytes(b"prior-linux-archive")
        ki_sha.write_bytes(b"prior-linux-sha\n")
        with mock.patch.object(self.pp.tarfile, "open", side_effect=KeyboardInterrupt):
            with self.assertRaises(KeyboardInterrupt):
                self.pp.finalize_package(staging_ki, "linux", ki_pkg, out_ki, smoke=False)
        self.assertEqual(ki_archive.read_bytes(), b"prior-linux-archive")
        self.assertEqual(ki_sha.read_bytes(), b"prior-linux-sha\n")
        self.assertEqual(
            sorted(path.name for path in out_ki.iterdir()),
            [f"{ki_pkg}.tar.gz", f"{ki_pkg}.tar.gz.sha256"],
        )

    def test_create_archive_rolls_back_paired_outputs_on_second_replace_failure(self):
        staging = self._staging("archive_pair_rollback")
        (staging / "keep.txt").write_text("keep\n", encoding="utf-8")
        pkgname = "vf-service-win-x64-v0.1beta1-deadbee"

        def flaky_second_replace():
            real_replace = os.replace
            calls = {"count": 0}

            def wrapper(src, dst):
                calls["count"] += 1
                if calls["count"] == 2:
                    raise OSError("simulated second replace failure")
                return real_replace(src, dst)

            return wrapper, calls

        out_dir = self.tmp_path / "dist_pair_existing"
        out_dir.mkdir()
        archive = out_dir / f"{pkgname}.zip"
        sha_file = out_dir / f"{pkgname}.zip.sha256"
        old_archive = b"old-paired-archive-bytes"
        old_sha = b"old-paired-sha-bytes\n"
        archive.write_bytes(old_archive)
        sha_file.write_bytes(old_sha)
        wrapper, calls = flaky_second_replace()
        with mock.patch.object(self.pp.os, "replace", side_effect=wrapper):
            with self.assertRaises(OSError):
                self.pp.create_archive(staging, "windows", pkgname, out_dir)
        self.assertGreaterEqual(calls["count"], 3, "rollback must restore the old archive")
        self.assertEqual(archive.read_bytes(), old_archive)
        self.assertEqual(sha_file.read_bytes(), old_sha)
        self.assertEqual(
            sorted(path.name for path in out_dir.iterdir()),
            [f"{pkgname}.zip", f"{pkgname}.zip.sha256"],
            "no temp or backup files may remain",
        )

        out_empty = self.tmp_path / "dist_pair_empty"
        out_empty.mkdir()
        wrapper2, calls2 = flaky_second_replace()
        with mock.patch.object(self.pp.os, "replace", side_effect=wrapper2):
            with self.assertRaises(OSError):
                self.pp.create_archive(staging, "windows", pkgname, out_empty)
        self.assertEqual(calls2["count"], 2)
        self.assertEqual(
            list(out_empty.iterdir()),
            [],
            "failed pairing with no prior artifacts must not leave half-products",
        )

    def test_finalize_package_reruns_gate1_after_cleanup(self):
        pkgname = "vf-service-win-x64-v0.1beta1-deadbee"
        staging = self._staging("gate1_after_smoke")
        (staging / "models").mkdir()
        (staging / "models" / "README.txt").write_text("models\n", encoding="utf-8")

        def smoke_with_weight(path):
            (path / "data" / "config").mkdir(parents=True)
            (path / "data" / "config" / "config.json").write_text("{}", encoding="utf-8")
            (path / "models").mkdir(exist_ok=True)
            (path / "models" / "evil.onnx").write_bytes(b"weight")

        out_dir = self.tmp_path / "dist_gate1"
        with self.assertRaises(self.pp.PackageError) as ctx:
            self.pp.finalize_package(
                staging, "windows", pkgname, out_dir, smoke=True, smoke_func=smoke_with_weight
            )
        self.assertIn("门禁1", str(ctx.exception))
        self.assertFalse((staging / "data").exists())
        self.assertFalse((out_dir / f"{pkgname}.zip").exists())
        self.assertFalse((out_dir / f"{pkgname}.zip.sha256").exists())

        # --skip-smoke path also re-checks gate 1 after cleanup.
        staging_skip = self._staging("gate1_skip_smoke")
        (staging_skip / "models").mkdir()
        (staging_skip / "models" / "evil.pb").write_bytes(b"weight")
        out_skip = self.tmp_path / "dist_gate1_skip"
        with self.assertRaises(self.pp.PackageError) as ctx:
            self.pp.finalize_package(staging_skip, "windows", pkgname, out_skip, smoke=False)
        self.assertIn("门禁1", str(ctx.exception))
        self.assertFalse((out_skip / f"{pkgname}.zip").exists())
        self.assertFalse((out_skip / f"{pkgname}.zip.sha256").exists())

    def test_cli_failure_preserves_existing_archive_and_sha(self):
        pkgname = self.pp.compute_package_name(
            "linux", self.pp.read_app_build_id(self.pp.ROOT), self.pp.git_short_head(self.pp.ROOT)
        )
        out_dir = self.tmp_path / "cli_existing"
        out_dir.mkdir()
        archive = out_dir / f"{pkgname}.tar.gz"
        sha_file = out_dir / f"{pkgname}.tar.gz.sha256"
        archive.write_bytes(b"old-archive-bytes")
        sha_file.write_bytes(b"old-sha-bytes")

        proc = subprocess.run(
            [sys.executable, str(PACKAGE_PY), "--platform", "linux",
             "--from-build-dir", str(self.tmp_path / "missing-build"), "--out-dir", str(out_dir)],
            cwd=str(ROOT), stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60,
        )
        self.assertNotEqual(proc.returncode, 0)
        self.assertEqual(archive.read_bytes(), b"old-archive-bytes")
        self.assertEqual(sha_file.read_bytes(), b"old-sha-bytes")
        self.assertEqual(
            sorted(path.name for path in out_dir.iterdir()),
            [f"{pkgname}.tar.gz", f"{pkgname}.tar.gz.sha256"],
        )

        env = os.environ.copy()
        env.pop("OPENCV_ROOT", None)
        proc = subprocess.run(
            [sys.executable, str(PACKAGE_PY), "--platform", "linux", "--build",
             "--dry-run", "--out-dir", str(out_dir)],
            cwd=str(ROOT), env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60,
        )
        self.assertNotEqual(proc.returncode, 0)
        self.assertEqual(archive.read_bytes(), b"old-archive-bytes")
        self.assertEqual(sha_file.read_bytes(), b"old-sha-bytes")

    def test_utf8_output_under_ascii_locale(self):
        env = os.environ.copy()
        env["LC_ALL"] = "C"
        env["LANG"] = "C"
        env["PYTHONUTF8"] = "0"
        env.pop("PYTHONIOENCODING", None)
        proc = subprocess.run(
            [sys.executable, str(PACKAGE_PY), "--help"],
            cwd=str(ROOT), env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
        stdout = proc.stdout.decode("utf-8")
        stderr = proc.stderr.decode("utf-8")
        self.assertIn("--platform", stdout)
        self.assertNotIn("Traceback", stderr)

        fake_build = self.tmp_path / "ascii_build"
        fake_build.mkdir()
        (fake_build / "CMakeCache.txt").write_text("BUILD_SHARED_LIBS:BOOL=ON\n", encoding="utf-8")
        proc = subprocess.run(
            [sys.executable, str(PACKAGE_PY), "--platform", "linux",
             "--from-build-dir", str(fake_build), "--dry-run"],
            cwd=str(ROOT), env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
        stdout = proc.stdout.decode("utf-8")
        self.assertIn("vf-service-linux-x64-", stdout)
        self.assertNotIn("Traceback", stdout)

    def test_linux_build_dry_run_includes_1a_flags_and_sanitized_path(self):
        opencv_root = self.tmp_path / "opencv"
        contrib_root = self.tmp_path / "opencv_contrib"
        opencv_root.mkdir()
        contrib_root.mkdir()
        env = os.environ.copy()
        env["OPENCV_ROOT"] = str(opencv_root)
        env["OPENCV_CONTRIB_ROOT"] = str(contrib_root)
        proc = subprocess.run(
            [sys.executable, str(PACKAGE_PY), "--platform", "linux", "--build", "--dry-run"],
            cwd=str(ROOT), env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
        out = proc.stdout.decode("utf-8")
        for flag in (
            "-DWITH_FFMPEG=OFF", "-DWITH_GTK=OFF", "-DWITH_QT=OFF", "-DWITH_TBB=OFF",
            "-DWITH_VTK=OFF", "-DWITH_GSTREAMER=OFF", "-DBUILD_JPEG=ON", "-DBUILD_PNG=ON",
            "-DBUILD_ZLIB=ON", "-DBUILD_WEBP=ON",
        ):
            self.assertIn(flag, out, f"missing 1A flag in dry-run output: {flag}")
        self.assertIn("/usr/bin:/bin:/usr/sbin:/sbin", out)
        self.assertIn("cmake --preset", out.replace("'", "").replace('"', ""))
        self.assertIn("-DRK_ENABLE_NCNN=OFF", out)
        self.assertIn("-DRK_NCNN_FETCHCONTENT=OFF", out)

        missing_env = os.environ.copy()
        missing_env.pop("OPENCV_ROOT", None)
        proc = subprocess.run(
            [sys.executable, str(PACKAGE_PY), "--platform", "linux", "--build", "--dry-run"],
            cwd=str(ROOT), env=missing_env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60,
        )
        self.assertNotEqual(proc.returncode, 0, "missing OPENCV_ROOT must fail")

    def test_linux_clean_env_is_used_for_cmake_version(self):
        polluted = os.environ.copy()
        polluted["PATH"] = "/opt/anaconda/bin:/usr/bin:/bin"
        polluted["LD_LIBRARY_PATH"] = "/mnt/d/anaconda/lib"
        polluted["LD_PRELOAD"] = "/tmp/preload.so"
        clean = self.pp._linux_clean_env(polluted)
        self.assertEqual(clean["PATH"], "/usr/bin:/bin:/usr/sbin:/sbin")
        self.assertNotIn("LD_LIBRARY_PATH", clean)
        self.assertNotIn("LD_PRELOAD", clean)

        captured = {}

        def fake_run(cmd, **kwargs):
            captured["cmd"] = cmd
            captured["env"] = kwargs.get("env")
            return subprocess.CompletedProcess(cmd, 0, b"cmake version 3.28.3\n", b"")

        with mock.patch.object(self.pp.subprocess, "run", side_effect=fake_run):
            version = self.pp.get_cmake_version(clean)
        self.assertEqual(version, (3, 28, 3))
        self.assertEqual(captured["cmd"], ["cmake", "--version"])
        self.assertIs(captured["env"], clean)
        self.assertEqual(captured["env"]["PATH"], "/usr/bin:/bin:/usr/sbin:/sbin")

        gate_env = self.pp._gate_tool_env()
        self.assertEqual(gate_env["LC_ALL"], "C")
        self.assertEqual(gate_env["LANG"], "C")
        self.assertEqual(gate_env["PATH"], "/usr/bin:/bin:/usr/sbin:/sbin")
        self.assertNotIn("LD_LIBRARY_PATH", gate_env)

    def test_portable_config_relative_paths_validation(self):
        staging = self._staging("cfg")
        good = {
            "recognition": {
                "cascadePath": "assets/lbpcascade_frontalface.xml",
                "databasePath": "storage/win_face_db.yml",
                "arcFaceModelPath": "models/arcface_w600k_r50.onnx",
            },
            "dnn": {
                "modelPath": "models/opencv_face_detector_uint8.pb",
                "configPath": "models/opencv_face_detector.pbtxt",
            },
            "log": {"logDir": "storage/win_logs"},
            "model": {"faceProfileDir": "models/profiles"},
        }
        self.assertEqual(self.pp.check_portable_config_paths(good, staging, "windows"), [])
        self.assertEqual(self.pp.check_portable_config_paths(good, staging, "linux"), [])

        bad = json.loads(json.dumps(good))
        bad["recognition"]["cascadePath"] = "C:\\temp\\cascade.xml"
        bad["log"]["logDir"] = "/tmp/logs"
        bad["model"]["faceProfileDir"] = "D:\\profiles"
        violations = self.pp.check_portable_config_paths(bad, staging, "windows")
        self.assertEqual(len(violations), 3, violations)
        self.assertTrue(any("faceProfileDir" in item for item in violations))
        bad_linux = json.loads(json.dumps(good))
        bad_linux["dnn"]["modelPath"] = "/opt/models/det.pb"
        self.assertEqual(len(self.pp.check_portable_config_paths(bad_linux, staging, "linux")), 1)

        for platform, escape_value in (("windows", "..\\profiles"), ("linux", "../profiles")):
            with self.subTest(platform=platform):
                escaped = json.loads(json.dumps(good))
                escaped["model"]["faceProfileDir"] = escape_value
                violations = self.pp.check_portable_config_paths(escaped, staging, platform)
                self.assertTrue(any("faceProfileDir" in item for item in violations), violations)

    def test_one_click_scripts_encoding_line_endings_and_markers(self):
        self.assertTrue(WIN_BAT.is_file(), "scripts/package-portable-win.bat must exist")
        raw = WIN_BAT.read_bytes()
        self.assertFalse(raw.startswith(b"\xef\xbb\xbf"), "bat must be UTF-8 without BOM")
        text = _decode_utf8(raw, "package-portable-win.bat")
        self.assertTrue(raw.endswith(b"\r\n"), "bat must end with CRLF")
        parts = raw.split(b"\r\n")
        self.assertEqual(parts[-1], b"")
        for index, part in enumerate(parts[:-1]):
            self.assertNotIn(b"\n", part, f"bare LF on line {index + 1}")
            self.assertNotIn(b"\r", part, f"stray CR on line {index + 1}")
        lines = text.split("\r\n")
        self.assertEqual(lines[0].strip().lower(), "@echo off")
        self.assertTrue(any("chcp 65001" in line.lower() for line in lines[:5]))
        for marker in ("%~dp0", "package_portable.py", "--platform windows --build", "%*",
                       "exit /b %ERRORLEVEL%", "py -3", '-c "import sys"'):
            self.assertIn(marker, text, f"bat missing marker: {marker}")
        self.assertNotRegex(text.lower(), r"(?m)^\s*pause\b", "bat must not block on pause")
        for line in lines:
            if line.startswith(":"):
                self.assertRegex(line, r"^:[A-Za-z0-9_]+$", "batch label must be ASCII English")

        self.assertTrue(LINUX_SH.is_file(), "scripts/package-portable-linux.sh must exist")
        raw_sh = LINUX_SH.read_bytes()
        self.assertFalse(raw_sh.startswith(b"\xef\xbb\xbf"), "sh must be UTF-8 without BOM")
        text_sh = _decode_utf8(raw_sh, "package-portable-linux.sh")
        self.assertNotIn(b"\r", raw_sh, "sh must use LF line endings")
        self.assertTrue(raw_sh.endswith(b"\n"))
        self.assertTrue(text_sh.startswith("#!/usr/bin/env bash"))
        for marker in ("set -euo pipefail", "package_portable.py", "--platform linux --build", '"$@"'):
            self.assertIn(marker, text_sh, f"sh missing marker: {marker}")
        bash = _find_git_bash()
        if not bash:
            self.fail("bash is required for bash -n syntax check")
        proc = subprocess.run(
            [bash, "-n", LINUX_SH.as_posix()],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=30,
        )
        self.assertEqual(proc.returncode, 0,
                         "bash -n failed: " + proc.stderr.decode("utf-8", "replace"))
        if os.name != "nt":
            self.assertTrue(os.access(LINUX_SH, os.X_OK), "package-portable-linux.sh must be executable")

    def test_linux_static_opencv_skip_prints_marker(self):
        staging = self._staging("static")
        (staging / "linux_local_service").write_bytes(b"\x7fELF")
        for index, value in enumerate(("OFF", "FALSE", "false", "0", "NO", "N")):
            with self.subTest(value=value):
                build_dir = self.tmp_path / f"static_build_{index}"
                build_dir.mkdir()
                (build_dir / "CMakeCache.txt").write_text(
                    f"BUILD_SHARED_LIBS:BOOL={value}\n", encoding="utf-8"
                )
                buf = io.StringIO()
                with contextlib.redirect_stdout(buf):
                    count = self.pp.collect_linux_opencv_libs(staging, build_dir, runner=_FakeToolRunner())
                self.assertEqual(count, 0)
                self.assertIn("OpenCV=static (0 bundled libs)", buf.getvalue())

    def test_tar_gz_archive_layout(self):
        staging = self._staging("tarstage")
        (staging / "linux_local_service").write_bytes(b"\x7fELF")
        (staging / "vf-launcher.sh").write_bytes(b"#!/usr/bin/env bash\n")
        (staging / "vf-launcher.sh").chmod(0o755)
        (staging / "SHA256SUMS.txt").write_text("", encoding="utf-8")
        pkgname = "vf-service-linux-x64-v0.1beta1-deadbee"
        out_dir = self.tmp_path / "dist_tar"
        out_dir.mkdir()
        archive, sha_file = self.pp.create_archive(staging, "linux", pkgname, out_dir)
        self.assertEqual(archive, out_dir / f"{pkgname}.tar.gz")
        self.assertTrue(archive.is_file())
        self.assertTrue(sha_file.is_file())
        self.assertEqual(
            sorted(path.name for path in out_dir.iterdir()),
            [f"{pkgname}.tar.gz", f"{pkgname}.tar.gz.sha256"],
        )
        with tarfile.open(archive, "r:gz") as tf:
            names = tf.getnames()
            self.assertTrue(all(name == pkgname or name.startswith(pkgname + "/") for name in names), names)
            self.assertIn(f"{pkgname}/vf-launcher.sh", names)
            member = tf.getmember(f"{pkgname}/vf-launcher.sh")
            if os.name != "nt":
                self.assertEqual(member.mode & 0o111, 0o111)
        digest = hashlib.sha256(archive.read_bytes()).hexdigest()
        self.assertEqual(sha_file.read_text(encoding="utf-8"), f"{digest}  {archive.name}\n")

    def test_elf64_runpath_patch_rewrites_in_place_and_rejects_bad_inputs(self):
        runpath = "/repo/cache/builds/linux-gcc13/opencv/lib:"
        original = _make_elf64_with_runpath(runpath)
        patched = self.pp.patch_elf64_runpath_bytes(original)
        self.assertEqual(len(patched), len(original))
        start = 0x40 + 1
        old_total = len(runpath) + 1
        replacement = b"$ORIGIN"
        self.assertEqual(patched[start:start + len(replacement)], replacement)
        self.assertEqual(
            patched[start + len(replacement):start + old_total],
            b"\x00" * (old_total - len(replacement)),
        )
        self.assertEqual(patched[:start], original[:start])
        self.assertEqual(patched[start + old_total:], original[start + old_total:])

        rpath_patched = self.pp.patch_elf64_runpath_bytes(_make_elf64_with_runpath("::::::::::::::", tag=15))
        self.assertIn(b"$ORIGIN\x00", rpath_patched)
        self.assertNotIn(b"::::", rpath_patched)

        with self.assertRaises(self.pp.PackageError):
            self.pp.patch_elf64_runpath_bytes(_make_elf64_with_runpath("abc"))
        with self.assertRaises(self.pp.PackageError):
            self.pp.patch_elf64_runpath_bytes(b"not-an-elf")
        bad_class = bytearray(original)
        bad_class[4] = 1
        with self.assertRaises(self.pp.PackageError):
            self.pp.patch_elf64_runpath_bytes(bytes(bad_class))
        bad_machine = bytearray(original)
        struct.pack_into("<H", bad_machine, 18, 0x14C)
        with self.assertRaises(self.pp.PackageError):
            self.pp.patch_elf64_runpath_bytes(bytes(bad_machine))

    def test_elf64_runpath_patch_supports_sectionless_program_headers(self):
        runpath = "/repo/cache/builds/linux-gcc13/opencv/lib:"
        original = _make_elf64_phdr_with_runpath(runpath=runpath, needed=("libc.so.6",))
        self.assertEqual(struct.unpack_from("<Q", original, 40)[0], 0)  # e_shoff
        self.assertEqual(struct.unpack_from("<H", original, 60)[0], 0)  # e_shnum
        patched = self.pp.patch_elf64_runpath_bytes(original)
        self.assertEqual(len(patched), len(original))
        self.assertIn(b"$ORIGIN\x00", patched)
        self.assertNotIn(b"/repo/cache/builds", patched)
        self.assertEqual(self.pp.patch_elf64_runpath_bytes(patched), patched, "patch must be idempotent")

        rpath_original = _make_elf64_phdr_with_runpath(runpath="::::::::::::::", tag=15)
        rpath_patched = self.pp.patch_elf64_runpath_bytes(rpath_original)
        self.assertIn(b"$ORIGIN\x00", rpath_patched)
        self.assertEqual(len(rpath_patched), len(rpath_original))

        system_only = _make_elf64_phdr_with_runpath(
            runpath=None, needed=("libc.so.6", "libm.so.6")
        )
        self.assertEqual(self.pp.patch_elf64_runpath_bytes(system_only), system_only)

        opencv_dep = _make_elf64_phdr_with_runpath(
            runpath=None, needed=("libopencv_core.so.410", "libc.so.6")
        )
        with self.assertRaises(self.pp.PackageError) as ctx:
            self.pp.patch_elf64_runpath_bytes(opencv_dep)
        message = str(ctx.exception)
        self.assertIn("libopencv", message)
        self.assertIn("RUNPATH", message)
        self.assertIn("合成", message)

        with self.assertRaises(self.pp.PackageError):
            self.pp.patch_elf64_runpath_bytes(_make_elf64_phdr_with_runpath(runpath="abc"))

        unmapped_strtab = _make_elf64_phdr_with_runpath(runpath=runpath, strtab_vaddr=0xDEADBEEF)
        with self.assertRaises(self.pp.PackageError):
            self.pp.patch_elf64_runpath_bytes(unmapped_strtab)

        bad_phoff = bytearray(original)
        struct.pack_into("<Q", bad_phoff, 32, len(original) + 0x100)
        with self.assertRaises(self.pp.PackageError):
            self.pp.patch_elf64_runpath_bytes(bytes(bad_phoff))

    def _make_shared_lib_tree(self, name):
        build_dir = self.tmp_path / f"shared_build_{name}"
        lib_dir = build_dir / "opencv" / "lib"
        lib_dir.mkdir(parents=True)
        (build_dir / "CMakeCache.txt").write_text("BUILD_SHARED_LIBS:BOOL=ON\n", encoding="utf-8")
        return build_dir, lib_dir

    def test_collect_linux_shared_opencv_preserves_symlinks_and_patches_runpath(self):
        build_dir, lib_dir = self._make_shared_lib_tree("ok")

        def add_module(base, runpath):
            real = lib_dir / f"{base}.so.4.10.0"
            real.write_bytes(_make_elf64_with_runpath(runpath))
            if os.name != "nt":
                real.chmod(0o755)
            os.symlink(f"{base}.so.4.10.0", lib_dir / f"{base}.so.410")
            os.symlink(f"{base}.so.410", lib_dir / f"{base}.so")
            return real

        core_real = add_module("libopencv_core", "/repo/cache/builds/linux-gcc13/opencv/lib:")
        img_real = add_module("libopencv_imgproc", "::::::::::::::")
        core_original = core_real.read_bytes()
        staging = self._staging("shared_stage")
        (staging / "linux_local_service").write_bytes(b"\x7fELF")
        runner = _NamedReadelfRunner({
            "linux_local_service": ["libopencv_core.so.410"],
            "libopencv_core.so.410": ["libopencv_imgproc.so.410", "libc.so.6"],
            "libopencv_imgproc.so.410": ["libc.so.6"],
        })
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            count = self.pp.collect_linux_opencv_libs(staging, build_dir, runner=runner)
        self.assertEqual(count, 6)
        self.assertIn("OpenCV=shared (6 bundled libs)", buf.getvalue())
        dest = staging / "lib"
        self.assertEqual(os.readlink(dest / "libopencv_core.so"), "libopencv_core.so.410")
        self.assertEqual(os.readlink(dest / "libopencv_core.so.410"), "libopencv_core.so.4.10.0")
        self.assertEqual(os.readlink(dest / "libopencv_imgproc.so"), "libopencv_imgproc.so.410")
        core_copy = (dest / "libopencv_core.so.4.10.0").read_bytes()
        self.assertEqual(len(core_copy), len(core_original))
        self.assertIn(b"$ORIGIN\x00", core_copy)
        self.assertNotIn(b"/repo/cache/builds", core_copy)
        self.assertEqual(core_real.read_bytes(), core_original, "build tree must never be modified")
        self.assertIn(b"/repo/cache/builds/linux-gcc13/opencv/lib:", core_real.read_bytes())
        img_copy = (dest / "libopencv_imgproc.so.4.10.0").read_bytes()
        self.assertIn(b"$ORIGIN\x00", img_copy)
        self.assertNotIn(b"::::", img_copy)
        self.assertNotIn(b"$ORIGIN", img_real.read_bytes())
        if os.name != "nt":
            self.assertTrue(os.access(dest / "libopencv_core.so.4.10.0", os.X_OK))

    def test_collect_linux_shared_opencv_rejects_bad_symlinks_and_non_elf(self):
        cases = []

        def absolute_link(lib_dir, build_dir):
            real = lib_dir / "libopencv_core.so.4.10.0"
            real.write_bytes(_make_elf64_with_runpath("/repo/build:"))
            os.symlink(str(real.resolve()), lib_dir / "libopencv_core.so.410")

        def escaping_link(lib_dir, build_dir):
            outside = build_dir / "outside.so.4.10.0"
            outside.write_bytes(_make_elf64_with_runpath("/repo/build:"))
            os.symlink("../outside.so.4.10.0", lib_dir / "libopencv_core.so.410")

        def missing_link(lib_dir, build_dir):
            os.symlink("missing.so.4.10.0", lib_dir / "libopencv_core.so.410")

        def non_elf(lib_dir, build_dir):
            (lib_dir / "libopencv_core.so.410").write_bytes(b"not-an-elf-library")

        cases = [
            ("absolute", absolute_link, "绝对"),
            ("escape", escaping_link, "逃逸"),
            ("missing", missing_link, "缺失"),
            ("non_elf", non_elf, "ELF"),
        ]
        for name, setup, expected in cases:
            with self.subTest(case=name):
                build_dir, lib_dir = self._make_shared_lib_tree(f"bad_{name}")
                setup(lib_dir, build_dir)
                staging = self._staging(f"bad_shared_stage_{name}")
                (staging / "linux_local_service").write_bytes(b"\x7fELF")
                runner = _NamedReadelfRunner({
                    "linux_local_service": ["libopencv_core.so.410"],
                    "libopencv_core.so.410": [],
                })
                with self.assertRaises(self.pp.PackageError) as ctx:
                    with contextlib.redirect_stdout(io.StringIO()):
                        self.pp.collect_linux_opencv_libs(staging, build_dir, runner=runner)
                self.assertIn(expected, str(ctx.exception))

    def test_smoke_env_and_host_snapshot_helpers(self):
        required = {
            "VF_SERVICE_DNN_MODEL", "RK_WCFR_DNN_MODEL",
            "VF_SERVICE_DNN_CONFIG", "RK_WCFR_DNN_CONFIG",
            "VF_SERVICE_HTTP_PORT", "RK_WCFR_HTTP_PORT",
            "VF_SERVICE_POST_URL", "RK_WCFR_POST_URL",
        }
        self.assertTrue(required.issubset(set(self.pp.SMOKE_ENV_KEYS_TO_CLEAR)))

        appdata = self.tmp_path / "appdata_host"
        localappdata = self.tmp_path / "localappdata_host"
        appdata.mkdir()
        localappdata.mkdir()
        with mock.patch.dict(
            os.environ, {"APPDATA": str(appdata), "LOCALAPPDATA": str(localappdata)}, clear=False
        ):
            snap1 = self.pp._snapshot_host_state()
            (appdata / "vf_service").mkdir()
            snap2 = self.pp._snapshot_host_state()
            self.assertNotEqual(snap1, snap2)
            (appdata / "vf_service" / "config.json").write_text("{}", encoding="utf-8")
            snap3 = self.pp._snapshot_host_state()
            self.assertNotEqual(snap2, snap3)
            (localappdata / "vf_service" / "guard").mkdir(parents=True)
            snap4 = self.pp._snapshot_host_state()
            self.assertNotEqual(snap3, snap4)
            (appdata / "rk_wcfr").mkdir()
            snap5 = self.pp._snapshot_host_state()
            self.assertNotEqual(snap4, snap5)


if __name__ == "__main__":
    unittest.main()
