#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Export a trained gate checkpoint as portable scaler/coefficient JSON.

The JSON is what the C++ reference and the Vulkan compute port consume; it is
the artifact the app lane implements. `gate_score()` below is the canonical
Python evaluation of that JSON.

Example:

    python3 tools/scaler-lab/export_gate_json.py \
      --checkpoint runs/gate-v1/gate-q0.joblib \
      --out runs/gate-v1/gate-q0.json
"""

import argparse
import json
from pathlib import Path

import joblib


def gate_score_json(gate, values):
    """Evaluate the portable logistic gate on a feature vector/dict."""
    import numpy as np

    if isinstance(values, dict):
        values = [values[name] for name in gate["feature_names"]]
    x = np.asarray(values, dtype=np.float64)
    mean = np.asarray(gate["scaler_mean"], dtype=np.float64)
    scale = np.asarray(gate["scaler_scale"], dtype=np.float64)
    coef = np.asarray(gate["coef"], dtype=np.float64)
    return float(1.0 / (1.0 + np.exp(-float(((x - mean) / scale) @ coef
                                          + gate["intercept"]))))


def export(checkpoint, name=None):
    payload = joblib.load(checkpoint)
    if "logistic" not in payload:
        raise SystemExit(f"{checkpoint}: no logistic model")
    model = payload["logistic"]
    scaler = model.named_steps["standardscaler"]
    logistic = model.named_steps["logisticregression"]
    return {
        "name": name or Path(checkpoint).stem,
        "feature_names": list(payload["feature_names"]),
        "scaler_mean": [float(value) for value in scaler.mean_],
        "scaler_scale": [float(value) for value in scaler.scale_],
        "coef": [float(value) for value in logistic.coef_[0]],
        "intercept": float(logistic.intercept_[0]),
        "target_quantile": float(payload["target_quantile"]),
        "target_threshold": float(payload["target_threshold"]),
        "score": "sigmoid((x - mean) / scale dot coef + intercept)",
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--checkpoint", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--name", help="Override the JSON name field")
    args = parser.parse_args()
    data = export(args.checkpoint, args.name)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
    print(f"wrote {args.out} ({len(data['feature_names'])} features)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
