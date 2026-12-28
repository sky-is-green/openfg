#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Evaluate EASU, full-neural and hybrid gate candidates on a local board.

The board manifest is a standard scaler-lab-style dataset manifest with an
optional per-item `category` field. Game-derived frames and manifests stay
local; this tool never copies image data.

Example:

    python3 tools/scaler-lab/eval_board.py \
      --manifest ../openfg-runs/validation-board/dataset.json \
      --checkpoint ../openfg-runs/spatial-2x-v3-synthetic/best.pt \
      --gate ../openfg-runs/spatial-2x-v3-synthetic/gate-synthetic-v3.joblib \
      --gate-json ../openfg-models/spatial-2x-v3-synthetic/gate-synthetic-q0.json \
      --min-score 0.8 --budget 0.40 \
      --out-prefix ../openfg-runs/validation-board/v3
"""

import argparse
import csv
import json
import sys
import time
from collections import defaultdict
from pathlib import Path

import joblib
import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import gate_common  # noqa: E402
import scaler_lab  # noqa: E402
from eval_hybrid import (  # noqa: E402
    compose,
    frame_gate_probability,
    load_ood_config,
    ood_distances,
)


def load_items(path):
    path = Path(path)
    data = json.loads(path.read_text(encoding="utf-8"))
    base = path.parent
    items = []
    for item in data["items"]:
        low = Path(item["low"])
        high = Path(item["high"])
        if not low.is_absolute():
            low = base / low
        if not high.is_absolute():
            high = base / high
        items.append({
            "name": item["name"],
            "category": item.get("category") or item.get("scene") or
            item.get("game") or "unknown",
            "low": low,
            "high": high,
        })
    return items


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--checkpoint", type=Path, required=True)
    parser.add_argument("--gate", type=Path, required=True,
                        help="Joblib gate containing logistic/feature_names")
    parser.add_argument("--gate-json", type=Path,
                        help="Gate JSON for optional OOD config")
    parser.add_argument("--frame-gate-json", type=Path)
    parser.add_argument("--frame-gate-threshold", type=float)
    parser.add_argument("--min-score", type=float, default=0.8)
    parser.add_argument("--budget", type=float, default=0.40)
    parser.add_argument("--feather", type=float, default=8.0)
    parser.add_argument("--scaler-gpu", type=Path)
    parser.add_argument("--out-prefix", type=Path, required=True)
    parser.add_argument("--limit-per-category", type=int, default=0)
    args = parser.parse_args()

    items = load_items(args.manifest)
    if args.limit_per_category > 0:
        grouped = defaultdict(list)
        for item in items:
            grouped[item["category"]].append(item)
        items = [it for cat in sorted(grouped)
                 for it in grouped[cat][:args.limit_per_category]]

    tool = gate_common.find_scaler_gpu(args.scaler_gpu)
    if tool is None:
        raise SystemExit("cannot find scaler-gpu; pass --scaler-gpu")
    device = scaler_lab.resolve_device("auto")
    model, _ = scaler_lab.load_neural_model(
        args.checkpoint, device, fp16=device.type == "cuda")
    lpips_model = gate_common.load_lpips(str(device), "alex")
    from piq import DISTS
    dists_model = DISTS().to(scaler_lab.resolve_device("cpu")).eval()

    gate_payload = joblib.load(args.gate)
    gate_model = gate_payload["logistic"]
    gate_features = list(gate_payload["feature_names"])
    feature_index = [gate_common.FEATURE_NAMES.index(name)
                     for name in gate_features]
    ood = load_ood_config(args.gate_json) if args.gate_json else None
    if ood is not None:
        missing = [name for name in ood["feature_names"]
                   if name not in gate_features]
        if missing:
            raise SystemExit("gate lacks OOD feature " + missing[0])
    frame_gate = None
    if args.frame_gate_json:
        frame_gate = json.loads(
            args.frame_gate_json.read_text(encoding="utf-8"))
        if args.frame_gate_threshold is not None:
            frame_gate["threshold"] = args.frame_gate_threshold

    rows = []
    started = time.time()
    for index, item in enumerate(items):
        low = scaler_lab.load_image(item["low"])
        high = scaler_lab.load_image(item["high"])
        easu = gate_common.run_easu(low, tool, 4.0)
        neural = scaler_lab.neural_upscale(model, low, 2, easu=easu)
        rects = gate_common.tile_rects(low.shape[0], low.shape[1], 128)
        maps = gate_common.frame_maps(low, easu, high)
        features_all = np.asarray(
            [gate_common.tile_features(maps, *r) for r in rects],
            dtype=np.float32)
        features = features_all[:, feature_index]
        scores = gate_model.predict_proba(features)[:, 1]

        ood_reject = False
        if ood is not None:
            distances = ood_distances(features, ood, gate_features)
            ood_reject = float(np.median(distances)) > ood["frame_threshold"]
        frame_reject = False
        if frame_gate is not None:
            probability = frame_gate_probability(scores, frame_gate)
            frame_reject = probability < float(frame_gate.get("threshold", 0.5))

        eligible = np.flatnonzero(scores >= args.min_score)
        count = max(1, int(round(len(rects) * args.budget)))
        selected = eligible[np.argsort(-scores[eligible])[:count]]
        if selected.size == 0:
            hybrid = easu
        else:
            hybrid = compose(easu, neural, rects, selected, args.feather)
        methods = {
            "easu": (easu, 0, False),
            "neural": (neural, 0, False),
            "hybrid": (hybrid, int(selected.size), False),
        }
        if ood is not None:
            methods["hybrid-ood"] = (
                easu if ood_reject else hybrid, 0 if ood_reject else
                int(selected.size), ood_reject)
        if frame_gate is not None:
            methods["hybrid-ood-frame"] = (
                easu if (ood_reject or frame_reject) else hybrid,
                0 if (ood_reject or frame_reject) else int(selected.size),
                ood_reject or frame_reject)
        for method, (image, selected_count, rejected) in methods.items():
            rows.append({
                "category": item["category"],
                "frame": item["name"],
                "method": method,
                "psnr": scaler_lab.psnr(high, image),
                "ssim": scaler_lab.ssim(high, image),
                "lpips": scaler_lab.compute_lpips(lpips_model, high, image),
                "dists": scaler_lab.compute_dists(dists_model, high, image),
                "selected_tiles": selected_count,
                "rejected": int(rejected),
            })
        if (index + 1) % 10 == 0 or index + 1 == len(items):
            print(f"{index + 1}/{len(items)} frames "
                  f"({time.time() - started:.0f}s)", flush=True)

    args.out_prefix.parent.mkdir(parents=True, exist_ok=True)
    csv_path = Path(str(args.out_prefix) + ".csv")
    with csv_path.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.DictWriter(handle, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)

    by_category = defaultdict(list)
    for row in rows:
        by_category[row["category"]].append(row)
    summary = {}
    for category, group in sorted(by_category.items()):
        methods = sorted(set(row["method"] for row in group))
        baseline = {row["frame"]: row for row in group
                    if row["method"] == "easu"}
        summary[category] = {}
        for method in methods:
            entries = [row for row in group if row["method"] == method]
            lpips = np.array([row["lpips"] for row in entries])
            dists = np.array([row["dists"] for row in entries])
            ssim = np.array([row["ssim"] for row in entries])
            psnr = np.array([row["psnr"] for row in entries])
            base_lpips = np.array([baseline[row["frame"]]["lpips"]
                                   for row in entries])
            excess = lpips / base_lpips - 1.0
            summary[category][method] = {
                "frames": len(entries),
                "psnr": float(psnr.mean()),
                "ssim": float(ssim.mean()),
                "lpips": float(lpips.mean()),
                "dists": float(dists.mean()),
                "lpips_rel_vs_easu": float(lpips.mean() /
                    np.mean(base_lpips) - 1.0),
                "dists_rel_vs_easu": float(dists.mean() /
                    np.mean([baseline[row["frame"]]["dists"]
                             for row in entries]) - 1.0),
                "frames_lpips_gt_1pct_easu": float(
                    (excess > 0.01).mean()),
                "frames_lpips_gt_5pct_easu": float(
                    (excess > 0.05).mean()),
                "max_lpips_excess_rel": float(excess.max()),
                "selected_tiles_avg": float(np.mean(
                    [row["selected_tiles"] for row in entries])),
                "reject_rate": float(np.mean(
                    [row["rejected"] for row in entries])),
            }
    summary_path = Path(str(args.out_prefix) + ".summary.json")
    summary_path.write_text(json.dumps(summary, indent=2) + "\n",
                            encoding="utf-8")

    for category, methods in summary.items():
        print(f"\n=== {category} ===")
        print(f"{'method':18s} {'psnr':>8s} {'ssim':>8s} {'lpips':>9s} "
              f"{'dists':>9s} {'lpips%':>8s} {'>1%':>6s} {'reject':>7s}")
        for method, values in methods.items():
            print(f"{method:18s} {values['psnr']:8.3f} "
                  f"{values['ssim']:8.4f} {values['lpips']:9.5f} "
                  f"{values['dists']:9.5f} "
                  f"{values['lpips_rel_vs_easu']*100:+7.2f}% "
                  f"{values['frames_lpips_gt_1pct_easu']*100:5.1f}% "
                  f"{values['reject_rate']*100:6.1f}%")
    print(f"\nwrote {csv_path}\nwrote {summary_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
