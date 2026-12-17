# -*- coding: utf-8 -*-
"""M4-6 活体准入评测脚本的正反例回归：只验证输入门禁，不产出任何精度结论。"""

import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "scripts" / "eval_liveness_gate.py"


def run_gate(*args):
    return subprocess.run(
        [sys.executable, "-I", str(SCRIPT), *map(str, args)],
        capture_output=True,
        text=True,
    )


def make_images(directory: Path, count: int = 1) -> Path:
    directory.mkdir(parents=True, exist_ok=True)
    for index in range(count):
        (directory / f"img_{index}.jpg").write_bytes(b"stub")
    return directory


def make_manifest(tmp_path: Path, model_files_present: bool = True) -> Path:
    models = []
    for name, scale in (("MiniFASNetV2", 2.7), ("MiniFASNetV1SE", 4.0)):
        model_path = tmp_path / f"{name}.bin"
        if model_files_present:
            model_path.write_bytes(b"stub")
        models.append({"name": name, "path": str(model_path), "scale": scale})
    manifest = tmp_path / "manifest.json"
    manifest.write_text(
        json.dumps({"input_size": 80, "models": models}, ensure_ascii=False),
        encoding="utf-8",
    )
    return manifest


def test_no_inputs_refuses_with_unverified():
    result = run_gate()
    assert result.returncode == 2
    assert "TEST_UNVERIFIED" in result.stdout
    assert "model_manifest" in result.stdout
    assert "real dataset" in result.stdout
    assert "spoof dataset" in result.stdout


def test_real_only_dataset_refuses_missing_spoof(tmp_path):
    real = make_images(tmp_path / "real", 2)
    manifest = make_manifest(tmp_path)
    result = run_gate(
        "--model-manifest", manifest,
        "--real-dir", real,
        "--spoof-dir", tmp_path / "spoof-missing",
    )
    assert result.returncode == 2
    assert "spoof dataset" in result.stdout
    assert "real_samples=2" in result.stdout
    assert "spoof_samples=0" in result.stdout


def test_missing_model_files_refuses(tmp_path):
    real = make_images(tmp_path / "real", 1)
    spoof = make_images(tmp_path / "spoof", 1)
    manifest = make_manifest(tmp_path, model_files_present=False)
    result = run_gate(
        "--model-manifest", manifest,
        "--real-dir", real,
        "--spoof-dir", spoof,
    )
    assert result.returncode == 2
    assert "model file missing or empty" in result.stdout


def test_input_size_must_be_80(tmp_path):
    real = make_images(tmp_path / "real", 1)
    spoof = make_images(tmp_path / "spoof", 1)
    manifest = make_manifest(tmp_path)
    payload = json.loads(manifest.read_text(encoding="utf-8"))
    payload["input_size"] = 112
    manifest.write_text(json.dumps(payload), encoding="utf-8")
    result = run_gate(
        "--model-manifest", manifest,
        "--real-dir", real,
        "--spoof-dir", spoof,
    )
    assert result.returncode == 2
    assert "input_size must be 80" in result.stdout


def test_dataset_layout_with_all_inputs_still_unverified(tmp_path):
    dataset = tmp_path / "dataset"
    make_images(dataset / "real", 2)
    make_images(dataset / "spoof", 2)
    manifest = make_manifest(tmp_path)
    result = run_gate("--model-manifest", manifest, "--dataset", dataset)
    assert result.returncode == 3
    assert "evaluation logic not implemented" in result.stdout
    assert "real_samples=2" in result.stdout
    assert "spoof_samples=2" in result.stdout
