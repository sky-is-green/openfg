#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Export a trained checkpoint to ONNX opset 17 with external data.

Example:

    python3 tools/scaler-lab/export_onnx.py \
      --checkpoint runs/spatial-2x-v0/best.pt \
      --out runs/spatial-2x-v0/model.onnx
"""

import argparse
import json
import sys
from pathlib import Path

import numpy as np
import torch

from model import ClampedScaler, build_model


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--checkpoint", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--opset", type=int, default=17)
    parser.add_argument("--height", type=int, default=128,
                        help="Dummy input height for tracing")
    parser.add_argument("--width", type=int, default=128,
                        help="Dummy input width for tracing")
    args = parser.parse_args()

    payload = torch.load(
        args.checkpoint, map_location="cpu", weights_only=False)
    config = payload.get("config", {}).get("model")
    if not config:
        raise SystemExit("checkpoint has no config.model")
    model = build_model(**config)
    model.load_state_dict(payload["model"])
    model.eval()
    export_model = ClampedScaler(model).eval()

    args.out.parent.mkdir(parents=True, exist_ok=True)
    dummy = torch.zeros(1, 3, args.height, args.width)
    torch.onnx.export(
        export_model, dummy, args.out,
        input_names=["low"], output_names=["high"],
        opset_version=args.opset,
        dynamic_axes={
            "low": {0: "batch", 2: "height", 3: "width"},
            "high": {0: "batch", 2: "height", 3: "width"},
        },
        dynamo=False)

    import onnx

    data_path = Path(str(args.out) + ".data")
    if not data_path.is_file():
        full = onnx.load(str(args.out))
        onnx.save_model(
            full, str(args.out), save_as_external_data=True,
            all_tensors_to_one_file=True, location=data_path.name,
            size_threshold=0)
    exported = onnx.load(str(args.out), load_external_data=False)

    import onnx.reference

    evaluator = onnx.reference.ReferenceEvaluator(str(args.out))
    sample = torch.rand(1, 3, args.height, args.width)
    with torch.inference_mode():
        expected = export_model(sample).numpy()
    actual = evaluator.run(None, {"low": sample.numpy()})[0]
    max_diff = float(np.abs(expected - actual).max())
    if max_diff > 1e-4:
        raise SystemExit(f"ONNX check failed: max diff {max_diff}")

    data_path = Path(str(args.out) + ".data")
    result = {
        "checkpoint": str(args.checkpoint),
        "model": config,
        "output_clamp": True,
        "opset": [(opset.domain, opset.version)
                  for opset in exported.opset_import],
        "inputs": [value.name for value in exported.graph.input],
        "outputs": [value.name for value in exported.graph.output],
        "onnx_bytes": args.out.stat().st_size,
        "external_data": data_path.name if data_path.is_file() else None,
        "external_data_bytes": (data_path.stat().st_size
                                if data_path.is_file() else 0),
        "max_abs_diff": max_diff,
    }
    print(json.dumps(result, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
