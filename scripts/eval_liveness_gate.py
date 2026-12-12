#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""M4-6 活体检测独立准入评测门禁（骨架）。

本脚本只做输入门禁：缺模型权重清单或标注评测集时打印 TEST_UNVERIFIED 并以非零码退出。
FAR/FRR、延迟增量与许可核验报告属于后续评测逻辑，尚未实现（用户决定本期只做接口与契约），
因此即使输入齐全也不会产出任何"通过"结论，更不以合成数据冒充真人精度。
"""

import argparse
import sys
from pathlib import Path


def main() -> int:
    parser = argparse.ArgumentParser(
        description="M4-6 liveness admission gate (input gate only; no accuracy evaluation yet)")
    parser.add_argument("--model-manifest", help="模型权重清单（MiniFASNet V2@2.7 + V1SE@4.0）")
    parser.add_argument("--dataset", help="带标注的真/假人脸评测集目录")
    args = parser.parse_args()

    missing = []
    for name, value in (("model_manifest", args.model_manifest), ("dataset", args.dataset)):
        if not value or not Path(value).exists():
            missing.append(name)

    if missing:
        print("TEST_UNVERIFIED: missing " + ", ".join(missing))
        print("NOTE: M4-6 gate only; no accuracy result is produced.")
        return 2

    print("TEST_UNVERIFIED: evaluation logic not implemented (M4-6 interface/gate scope)")
    print("NOTE: inputs present, but FAR/FRR and latency evaluation are intentionally absent.")
    return 3


if __name__ == "__main__":
    sys.exit(main())
