#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Train an optional frame-level abstention gate for the hybrid.

The frame gate uses summary statistics of the tile gate's q0 scores
(`q0_mean`, `q0_std`, `q0_p10`, `q0_p50`, `q0_p90`, `q0_max`) to decide
whether the whole frame should stay on EASU/RCAS. It is intended to reject
frames where the neural model is net harmful (for example compression-like
artifact scenes) while accepting frames where the tile gate can find wins.

Training uses only the `train` split of the tile dataset; `val` and `test`
are reported per scene and never fitted. The output JSON is the portable
format consumed by `openfg-scaler --frame-gate PATH.json`.

Example:

    python3 tools/scaler-lab/train_frame_gate.py \\
      --tiles ../openfg-runs/spatial-2x-v2-synthetic/gate-tiles-v2.npz \\
      --gate-json ../openfg-models/spatial-2x-v2-synthetic/gate-synthetic-q0.json \\
      --out ../openfg-runs/spatial-2x-v2-synthetic/gate-frame-abstain.json
"""

import argparse
import json
from pathlib import Path

import numpy as np
from sklearn.linear_model import LogisticRegression
from sklearn.pipeline import make_pipeline
from sklearn.preprocessing import StandardScaler

FEATURES = ["q0_mean", "q0_std", "q0_p10", "q0_p50", "q0_p90", "q0_max"]


def tile_scores(features, all_names, gate):
    index = [all_names.index(name) for name in gate["feature_names"]]
    values = features[:, index].astype(np.float64)
    mean = np.asarray(gate["scaler_mean"], dtype=np.float64)
    scale = np.asarray(gate["scaler_scale"], dtype=np.float64)
    coef = np.asarray(gate["coef"], dtype=np.float64)
    logit = ((values - mean) / scale) @ coef + gate["intercept"]
    return 1.0 / (1.0 + np.exp(-logit))


def frame_features(scores):
    count = len(scores)
    mean = float(np.mean(scores))
    std = float(np.std(scores))
    ordered = np.sort(scores)
    def pct(q):
        if count == 0:
            return 0.0
        return float(ordered[min(count - 1, int(q * (count - 1)))])
    return [mean, std, pct(0.10), pct(0.50), pct(0.90), float(np.max(scores))]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tiles", type=Path, required=True)
    parser.add_argument("--gate-json", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--metrics", type=Path)
    parser.add_argument("--name", default="gate-frame-abstain-q0")
    parser.add_argument("--c", type=float, default=1.0)
    parser.add_argument("--threshold", type=float, default=0.25)
    parser.add_argument("--seed", type=int, default=1234)
    args = parser.parse_args()

    data = np.load(args.tiles, allow_pickle=False)
    info = json.loads(Path(str(args.tiles).replace(".npz", ".features.json"))
                      .read_text(encoding="utf-8"))
    all_names = info["features"]
    gate = json.loads(args.gate_json.read_text(encoding="utf-8"))
    scores = tile_scores(data["features"], all_names, gate)
    delta = data["lpips_easu"] - data["lpips_neural"]

    grouped = {}
    for index, name in enumerate(data["name"]):
        grouped.setdefault(str(name), []).append(index)
    rows = []
    for name in sorted(grouped):
        indices = np.asarray(grouped[name])
        frame_scores = scores[indices]
        frame_delta = float(np.mean(delta[indices]))
        rows.append({
            "name": name,
            "scene": str(data["scene"][indices[0]]),
            "split": str(data["split"][indices[0]]),
            "mean_delta": frame_delta,
            "label": int(frame_delta > 0.0),
            "features": frame_features(frame_scores),
        })
    x = np.asarray([row["features"] for row in rows], dtype=np.float64)
    y = np.asarray([row["label"] for row in rows], dtype=np.int8)
    split = np.asarray([row["split"] for row in rows])
    scene = np.asarray([row["scene"] for row in rows])
    delta_mean = np.asarray([row["mean_delta"] for row in rows])
    train = split == "train"
    if len(set(y[train])) < 2:
        raise SystemExit("frame gate training split has only one class")

    model = make_pipeline(
        StandardScaler(),
        LogisticRegression(C=args.c, max_iter=3000,
                           class_weight="balanced", random_state=args.seed))
    model.fit(x[train], y[train])
    probabilities = model.predict_proba(x)[:, 1]
    predicted = probabilities >= args.threshold

    report = {
        "name": args.name,
        "feature_names": FEATURES,
        "threshold": args.threshold,
        "frames": len(rows),
        "splits": {},
        "scenes": {},
    }
    for split_name in ("train", "val", "test"):
        mask = split == split_name
        if not mask.any():
            continue
        report["splits"][split_name] = {
            "frames": int(mask.sum()),
            "positive_frames": int(y[mask].sum()),
            "accept_rate": float(predicted[mask].mean()),
            "accuracy": float((predicted[mask] == y[mask]).mean()),
            "true_positive_rate": float(predicted[mask & (y == 1)].mean())
                if (mask & (y == 1)).any() else 0.0,
            "true_negative_rate": float((~predicted[mask & (y == 0)]).mean())
                if (mask & (y == 0)).any() else 0.0,
        }
    for scene_name in sorted(set(scene)):
        mask = scene == scene_name
        report["scenes"][scene_name] = {
            "split": str(split[mask][0]),
            "frames": int(mask.sum()),
            "positive_frames": int(y[mask].sum()),
            "accept_rate": float(predicted[mask].mean()),
            "mean_delta": float(delta_mean[mask].mean()),
        }

    scaler = model.named_steps["standardscaler"]
    logistic = model.named_steps["logisticregression"]
    payload = {
        "name": args.name,
        "kind": "frame_abstain",
        "feature_names": FEATURES,
        "scaler_mean": [float(v) for v in scaler.mean_],
        "scaler_scale": [float(v) for v in scaler.scale_],
        "coef": [float(v) for v in logistic.coef_[0]],
        "intercept": float(logistic.intercept_[0]),
        "threshold": float(args.threshold),
        "score": "sigmoid((x - mean) / scale dot coef + intercept)",
        "metrics": {
            "train_frames": int(train.sum()),
            "threshold": float(args.threshold),
            "target": "frame mean tile LPIPS delta > 0",
        },
    }
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(payload, indent=2) + "\n",
                        encoding="utf-8")
    metrics_path = args.metrics or args.out.with_name(
        args.out.stem + ".metrics.json")
    metrics_path.write_text(json.dumps(report, indent=2) + "\n",
                            encoding="utf-8")
    print(json.dumps(report, indent=2))
    print(f"wrote {args.out}")
    print(f"wrote {metrics_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
