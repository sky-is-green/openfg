#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Evaluate EASU + gated neural tile refinement against full EASU/neural.

Streams test frames, runs EASU+RCAS and the v1 neural model, scores tiles with a
trained gate, selects a budget, and composes a feathered hybrid. Also computes
the oracle selection from true per-tile LPIPS deltas.

Example:

    python3 tools/scaler-lab/eval_hybrid.py \
      --manifest ~/Videos/openfg-dataset-v1/dataset.json \
      --checkpoint runs/spatial-2x-v1-20x3-hud8-40e/best.pt \
      --gate runs/gate-v1/gate.joblib \
      --scaler-gpu /tmp/opencode/v1-build/scaler-gpu \
      --split test --out runs/gate-v1/hybrid-test
"""

import argparse
import csv
import json
import math
from pathlib import Path

import joblib
import numpy as np
import torch
from scipy.ndimage import gaussian_filter

import gate_common
import scaler_lab


def compose(easu, neural, rects, selected, feather):
    if feather <= 0:
        mask = np.zeros(easu.shape[:2], dtype=np.float32)
        for index in selected:
            x, y, w, h = rects[index]
            mask[y * 2:y * 2 + h * 2, x * 2:x * 2 + w * 2] = 1.0
    else:
        mask = np.zeros(easu.shape[:2], dtype=np.float32)
        for index in selected:
            x, y, w, h = rects[index]
            mask[y * 2:y * 2 + h * 2, x * 2:x * 2 + w * 2] = 1.0
        mask = np.clip(gaussian_filter(mask, feather), 0.0, 1.0)
    alpha = mask[..., None]
    return easu * (1.0 - alpha) + neural * alpha


def load_gate(path, model_name):
    payload = joblib.load(path)
    if model_name not in payload:
        raise SystemExit(f"{path}: no {model_name} model")
    return payload, payload[model_name]


FRAME_FEATURES = ("q0_mean", "q0_std", "q0_p10", "q0_p50", "q0_p90", "q0_max")


def frame_gate_stats(scores):
    scores = np.asarray(scores, dtype=np.float64)
    ordered = np.sort(scores)
    count = len(scores)
    def pct(q):
        if count == 0:
            return 0.0
        return float(ordered[min(count - 1, int(q * (count - 1)))])
    return [float(scores.mean()), float(scores.std()), pct(0.10),
            pct(0.50), pct(0.90), float(scores.max())]


def load_ood_config(gate_json_path):
    gate = json.loads(gate_json_path.read_text(encoding="utf-8"))
    ood = gate.get("ood")
    if not ood:
        return None
    mean = np.asarray(ood["mean"], dtype=np.float64)
    scale = np.asarray(ood["scale"], dtype=np.float64)
    precision = np.asarray(ood["precision"], dtype=np.float64)
    count = len(ood["feature_names"])
    if (mean.shape != (count,) or scale.shape != (count,) or
            precision.shape != (count, count)):
        raise SystemExit("invalid OOD gate configuration")
    return {
        "feature_names": list(ood["feature_names"]),
        "mean": mean,
        "scale": scale,
        "precision": precision,
        "frame_threshold": float(ood.get("frame_threshold", 12.0)),
    }


def ood_distances(features, ood, feature_names):
    indices = [feature_names.index(name) for name in ood["feature_names"]]
    z = (np.asarray(features[:, indices], dtype=np.float64) -
         ood["mean"]) / ood["scale"]
    squared = np.einsum("ij,jk,ik->i", z, ood["precision"], z)
    return np.sqrt(np.maximum(squared, 0.0))


def frame_gate_probability(scores, frame_gate):
    names = frame_gate["feature_names"]
    if list(names) != list(FRAME_FEATURES):
        raise SystemExit("unsupported frame gate feature order")
    stats = frame_gate_stats(scores)
    logit = frame_gate["intercept"]
    for value, mean, scale, coef in zip(
            stats, frame_gate["scaler_mean"],
            frame_gate["scaler_scale"], frame_gate["coef"]):
        logit += (value - mean) / scale * coef
    return 1.0 / (1.0 + math.exp(-logit))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--checkpoint", type=Path, required=True)
    parser.add_argument("--gate", type=Path,
                        help="Handcrafted-feature gate checkpoint")
    parser.add_argument("--cnn", type=Path,
                        help="Tiny CNN gate checkpoint; overrides --gate")
    parser.add_argument("--frame-gate-json", type=Path,
                        help="Optional frame abstention gate JSON")
    parser.add_argument("--gate-json", type=Path,
                        help="Gate JSON to read optional OOD frame rejection config")
    parser.add_argument("--scaler-gpu", type=Path)
    parser.add_argument("--split", default="test")
    parser.add_argument("--limit", type=int, default=0)
    parser.add_argument("--limit-per-scene", type=int, default=0)
    parser.add_argument("--tile", type=int, default=128)
    parser.add_argument("--sharpness", type=float, default=4.0)
    parser.add_argument("--feather", type=float, default=8.0,
                        help="Gaussian feather sigma in high-res pixels")
    parser.add_argument("--crop", type=scaler_lab.parse_crop,
                        metavar="X,Y,W,H",
                        help="Score only this high-resolution crop")
    parser.add_argument("--budgets", default="0.10,0.25,0.40,0.50,0.75,1.0")
    parser.add_argument("--min-score", type=float, default=0.8,
                        help="Skip tiles below this gate probability "
                             "(runtime default: 0.8; pass 0 to disable)")
    parser.add_argument("--model", choices=("logistic", "classifier",
                                            "regressor"), default="logistic")
    parser.add_argument("--device", default="auto")
    parser.add_argument("--dists", action="store_true")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()

    tool = gate_common.find_scaler_gpu(args.scaler_gpu)
    if tool is None:
        raise SystemExit("cannot find scaler-gpu; pass --scaler-gpu")
    budgets = [float(part) for part in args.budgets.split(",")]
    device = scaler_lab.resolve_device(args.device)
    model, config = scaler_lab.load_neural_model(
        args.checkpoint, device, fp16=device.type == "cuda")
    scale = int(config["scale"])
    lpips_model = gate_common.load_lpips(str(device), "alex")
    cnn_model = None
    gate_model = None
    feature_index = None
    if args.cnn:
        from train_gate_cnn import GateCNN

        payload = torch.load(args.cnn, map_location="cpu",
                             weights_only=False)
        cnn_model = GateCNN().to(device).eval()
        cnn_model.load_state_dict(payload["model"])
        print(f"CNN gate {args.cnn}")
    elif args.gate:
        gate_payload, gate_model = load_gate(args.gate, args.model)
        gate_features = list(gate_payload["feature_names"])
        feature_index = [gate_common.FEATURE_NAMES.index(name)
                         for name in gate_features]
    else:
        raise SystemExit("pass --gate or --cnn")
    frame_gate = None
    if args.frame_gate_json:
        frame_gate = json.loads(args.frame_gate_json.read_text(
            encoding="utf-8"))
    ood = None
    if args.gate_json:
        ood = load_ood_config(args.gate_json)
        if ood is not None and feature_index is not None:
            missing = [name for name in ood["feature_names"]
                       if name not in gate_features]
            if missing:
                raise SystemExit("gate JSON lacks OOD feature " + missing[0])
    ood_rejected = 0
    dists_model = None
    if args.dists:
        from piq import DISTS
        dists_model = DISTS().to(scaler_lab.resolve_device("cpu")).eval()

    rows = []
    frames = 0
    rejected_frames = 0
    for base, item in gate_common.iter_items(
            args.manifest, (args.split,), args.limit,
            args.limit_per_scene):
        low = scaler_lab.load_image(base / item["low"])
        high = scaler_lab.load_image(base / item["high"])
        easu = gate_common.run_easu(low, tool, args.sharpness)
        neural = scaler_lab.neural_upscale(model, low, scale, easu=easu)
        rects = gate_common.tile_rects(
            low.shape[0], low.shape[1], args.tile)
        if cnn_model is not None:
            scores = gate_common.score_tiles_cnn(
                cnn_model, low, easu, rects, device, args.tile)
        else:
            maps = gate_common.frame_maps(low, easu, high)
            features = np.asarray(
                [gate_common.tile_features(maps, *rect) for rect in rects],
                dtype=np.float32)[:, feature_index]
            if args.model == "regressor":
                scores = gate_model.predict(features)
            else:
                scores = gate_model.predict_proba(features)[:, 1]

        reject_frame = False
        if frame_gate is not None:
            probability = frame_gate_probability(scores, frame_gate)
            reject_frame = probability < float(frame_gate.get("threshold", 0.5))
            rejected_frames += int(reject_frame)
        if ood is not None:
            distances = ood_distances(features, ood, gate_features)
            if float(np.median(distances)) > ood["frame_threshold"]:
                reject_frame = True
                ood_rejected += 1

        # Oracle needs true per-tile LPIPS.
        easu_patches, neural_patches, high_patches = [], [], []
        for x, y, w, h in rects:
            hx, hy, hw, hh = x * scale, y * scale, w * scale, h * scale
            easu_patches.append(easu[hy:hy + hh, hx:hx + hw])
            neural_patches.append(neural[hy:hy + hh, hx:hx + hw])
            high_patches.append(high[hy:hy + hh, hx:hx + hw])
        e_lpips = gate_common.lpips_patches(
            lpips_model, easu_patches, high_patches)
        n_lpips = gate_common.lpips_patches(
            lpips_model, neural_patches, high_patches)
        oracle_delta = e_lpips - n_lpips

        methods = {
            "easu": easu,
            "neural": neural,
        }
        for budget in budgets:
            if budget <= 0.0:
                methods[f"gate@{budget:.2f}"] = easu
                methods[f"oracle@{budget:.2f}"] = easu
                continue
            eligible = np.flatnonzero(scores >= args.min_score)
            if budget >= 1.0:
                use_neural = eligible.size > 0 and not reject_frame
                methods[f"gate@{budget:.2f}"] = neural if use_neural else easu
                methods[f"oracle@{budget:.2f}"] = neural
                continue
            count = max(1, int(round(len(rects) * budget)))
            gate_selected = eligible[np.argsort(-scores[eligible])[:count]]
            oracle_selected = np.argsort(-oracle_delta)[:count]
            methods[f"gate@{budget:.2f}"] = (
                easu if reject_frame or gate_selected.size == 0 else compose(
                    easu, neural, rects, gate_selected, args.feather))
            methods[f"oracle@{budget:.2f}"] = compose(
                easu, neural, rects, oracle_selected, args.feather)

        score_high = high
        score_methods = methods
        if args.crop:
            x, y, crop_w, crop_h = args.crop
            if x + crop_w > high.shape[1] or y + crop_h > high.shape[0]:
                raise SystemExit("--crop exceeds the frame")
            score_high = high[y:y + crop_h, x:x + crop_w]
            score_methods = {
                name: image[y:y + crop_h, x:x + crop_w]
                for name, image in methods.items()
            }
        for name, image in score_methods.items():
            value_lpips = scaler_lab.compute_lpips(
                lpips_model, score_high, image)
            row = {
                "frame": item["name"],
                "method": name,
                "psnr": scaler_lab.psnr(score_high, image),
                "ssim": scaler_lab.ssim(score_high, image),
                "lpips": value_lpips,
                "dists": "",
            }
            if dists_model is not None:
                row["dists"] = scaler_lab.compute_dists(
                    dists_model, score_high, image)
            rows.append(row)
        frames += 1
        if frames % 10 == 0:
            print(f"{frames} frame(s)", flush=True)

    if not rows:
        raise SystemExit("no frames evaluated")
    args.out.parent.mkdir(parents=True, exist_ok=True)
    with args.out.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.DictWriter(handle, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)

    groups = {}
    for row in rows:
        groups.setdefault(row["method"], []).append(row)
    summary = []
    for method, items in sorted(groups.items()):
        summary.append({
            "method": method,
            "frames": len(items),
            "psnr": sum(float(row["psnr"]) for row in items) / len(items),
            "ssim": sum(float(row["ssim"]) for row in items) / len(items),
            "lpips": sum(float(row["lpips"]) for row in items) / len(items),
            "dists": (sum(float(row["dists"]) for row in items
                          if row["dists"] != "") /
                      max(1, sum(1 for row in items if row["dists"] != ""))),
        })
    summary_path = args.out.with_name(args.out.stem + ".summary.csv")
    with summary_path.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.DictWriter(handle, fieldnames=list(summary[0]))
        writer.writeheader()
        writer.writerows(summary)

    if frame_gate is not None:
        print(f"frame gate rejected {rejected_frames}/{frames} frame(s)")
    if ood is not None:
        print(f"OOD gate rejected {ood_rejected}/{frames} frame(s)")

    base = next(row for row in summary if row["method"] == "easu")
    full = next(row for row in summary if row["method"] == "neural")
    print(f"\n{'method':<16} {'psnr':>8} {'ssim':>8} {'lpips':>8}")
    for row in summary:
        print(f"{row['method']:<16} {row['psnr']:>8.3f} "
              f"{row['ssim']:>8.4f} {row['lpips']:>8.5f}")
    print("\nbudget  gate-vs-easu  oracle-vs-easu  gate/oracle gain")
    for budget in budgets:
        if budget <= 0.0 or budget >= 1.0:
            continue
        gate = next(row for row in summary
                    if row["method"] == f"gate@{budget:.2f}")
        oracle = next(row for row in summary
                      if row["method"] == f"oracle@{budget:.2f}")
        denom = base["lpips"] - oracle["lpips"]
        captured = ((base["lpips"] - gate["lpips"]) / denom
                    if abs(denom) > 1e-9 else 0.0)
        print(f"{budget:>6.0%}  {base['lpips'] - gate['lpips']:>+12.5f}  "
              f"{base['lpips'] - oracle['lpips']:>+14.5f}  "
              f"{captured:>14.1%}")
    print(f"\nfull neural vs EASU: {base['lpips'] - full['lpips']:+.5f} LPIPS")
    print(f"wrote {args.out}")
    print(f"wrote {summary_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
