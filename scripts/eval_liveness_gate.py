#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""M4-6 活体检测独立准入评测门禁（输入门禁）。

约定：
- 模型清单 JSON：{"input_size": 80, "models": [{"name": "...", "path": "...", "scale": 2.7}, ...]}
- 数据集：--dataset 指向含 real/ 与 spoof/ 子目录的根；或用 --real-dir/--spoof-dir 分别指定。

本脚本只校验输入是否具备评测前提，不执行推理、不计算 FAR/FRR 或延迟增量。
任何前提缺失（模型文件、real 类或 spoof 类样本）都打印 TEST_UNVERIFIED 并以非零码退出；
即使输入齐全也返回 TEST_UNVERIFIED，绝不从缺失数据或合成数据得出“通过”结论。
"""

import argparse
import json
import sys
from pathlib import Path

IMAGE_EXTS = {".jpg", ".jpeg", ".png", ".bmp"}
REQUIRED_MODEL_KEYS = ("name", "path", "scale")


def _count_images(root: Path) -> int:
    if root is None or not root.is_dir():
        return -1
    return sum(1 for p in root.iterdir() if p.is_file() and p.suffix.lower() in IMAGE_EXTS)


def _resolve_dirs(args):
    if args.dataset:
        base = Path(args.dataset)
        return base / "real", base / "spoof"
    real = Path(args.real_dir) if args.real_dir else None
    spoof = Path(args.spoof_dir) if args.spoof_dir else None
    return real, spoof


def _check_manifest(path):
    if not path:
        return ["missing model_manifest"]
    manifest = Path(path)
    if not manifest.is_file():
        return [f"model_manifest not found: {manifest}"]
    try:
        data = json.loads(manifest.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        return [f"model_manifest unreadable: {exc}"]
    models = data.get("models") if isinstance(data, dict) else None
    if not isinstance(models, list) or not models:
        return ["model_manifest has no non-empty models[]"]
    problems = []
    if data.get("input_size") not in (None, 80):
        problems.append(f"input_size must be 80, got {data.get('input_size')}")
    for index, model in enumerate(models):
        if not isinstance(model, dict) or any(key not in model for key in REQUIRED_MODEL_KEYS):
            problems.append(f"models[{index}] missing one of {REQUIRED_MODEL_KEYS}")
            continue
        model_path = Path(str(model["path"]))
        if not model_path.is_file() or model_path.stat().st_size == 0:
            problems.append(f"model file missing or empty: {model_path}")
    return problems


def main() -> int:
    parser = argparse.ArgumentParser(
        description="M4-6 liveness admission gate (input gate only; no accuracy evaluation yet)")
    parser.add_argument("--model-manifest", help="模型权重清单 JSON（MiniFASNet V2@2.7 + V1SE@4.0）")
    parser.add_argument("--dataset", help="评测集根目录，需含 real/ 与 spoof/ 子目录")
    parser.add_argument("--real-dir", help="真人（live）评测集目录")
    parser.add_argument("--spoof-dir", help="攻击（spoof）评测集目录")
    args = parser.parse_args()

    problems = _check_manifest(args.model_manifest)

    real_dir, spoof_dir = _resolve_dirs(args)
    real_count = _count_images(real_dir)
    spoof_count = _count_images(spoof_dir)
    if real_dir is None:
        problems.append("missing real dataset")
    elif real_count <= 0:
        problems.append(f"real dataset empty or unreadable: {real_dir}")
    if spoof_dir is None:
        problems.append("missing spoof dataset")
    elif spoof_count <= 0:
        problems.append(f"spoof dataset empty or unreadable: {spoof_dir}")

    if problems:
        print("TEST_UNVERIFIED: " + "; ".join(problems))
        print(f"NOTE: real_samples={max(real_count, 0)} spoof_samples={max(spoof_count, 0)}")
        print("NOTE: M4-6 gate only; no accuracy result is produced.")
        return 2

    print("TEST_UNVERIFIED: evaluation logic not implemented (M4-6 interface/gate scope)")
    print(f"NOTE: real_samples={real_count} spoof_samples={spoof_count}")
    print("NOTE: inputs present, but FAR/FRR and latency evaluation are intentionally absent.")
    return 3


if __name__ == "__main__":
    sys.exit(main())
