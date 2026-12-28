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

from model import RESIDUAL_MIN, ClampedScaler, build_configured_model


class ResidualExport(torch.nn.Module):
    """Wrap a low-only residual model so ONNX leaves use model.* names."""

    def __init__(self, model):
        super().__init__()
        self.model = model

    def forward(self, low):
        return self.model(low).clamp(min=RESIDUAL_MIN)


class EasuResidualExport(torch.nn.Module):
    """Wrap a 6-channel EASU-anchored residual model for ONNX export."""

    def __init__(self, model):
        super().__init__()
        self.model = model

    def forward(self, low, easu_low):
        return self.model(low, easu_low).clamp(min=RESIDUAL_MIN)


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
    kind = config.get("kind", "spatial")
    model = build_configured_model(config)
    model.load_state_dict(payload["model"])
    model.eval()
    residual = kind in ("residual", "easu_residual")
    if kind == "easu_residual":
        export_model = EasuResidualExport(model).eval()
        input_names = ["low", "easu_low"]
    elif kind == "residual":
        export_model = ResidualExport(model).eval()
        input_names = ["low"]
    else:
        export_model = ClampedScaler(model).eval()
        input_names = ["low"]
    output_name = "residual" if residual else "high"

    args.out.parent.mkdir(parents=True, exist_ok=True)
    dummy_low = torch.zeros(1, 3, args.height, args.width)
    dummy = ((dummy_low, torch.zeros_like(dummy_low))
             if kind == "easu_residual" else dummy_low)
    dynamic_axes = {
        "low": {0: "batch", 2: "height", 3: "width"},
        output_name: {0: "batch", 2: "height", 3: "width"},
    }
    if kind == "easu_residual":
        dynamic_axes["easu_low"] = {0: "batch", 2: "height", 3: "width"}
    torch.onnx.export(
        export_model, dummy, args.out,
        input_names=input_names, output_names=[output_name],
        opset_version=args.opset,
        dynamic_axes=dynamic_axes,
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
    if kind == "easu_residual":
        sample2 = torch.rand(1, 3, args.height, args.width)
        feeds = {"low": sample.numpy(), "easu_low": sample2.numpy()}
        with torch.inference_mode():
            expected = export_model(sample, sample2).numpy()
    else:
        feeds = {"low": sample.numpy()}
        with torch.inference_mode():
            expected = export_model(sample).numpy()
    actual = evaluator.run(None, feeds)[0]
    max_diff = float(np.abs(expected - actual).max())
    if max_diff > 1e-4:
        raise SystemExit(f"ONNX check failed: max diff {max_diff}")

    data_path = Path(str(args.out) + ".data")
    result = {
        "checkpoint": str(args.checkpoint),
        "model": config,
        "kind": kind,
        "output_clamp": not residual,
        "residual_output": residual,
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
