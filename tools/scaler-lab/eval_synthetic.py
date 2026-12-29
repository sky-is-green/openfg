#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Evaluate EASU+RCAS and residual checkpoints on a synthetic manifest split.

Reports the deployed composite metrics (PSNR, SSIM, LPIPS, DISTS) overall,
per scene family, and the worst frames, optionally comparing a second
checkpoint (e.g. the v6 x2 baseline). Uses the precomputed EASU references in
`<manifest dir>/easu` when present, otherwise runs `scaler-gpu` per frame.

Example:

    python3 tools/scaler-lab/eval_synthetic.py \
      --manifest ../openfg-datasets/synthetic-v5-2x-720p/dataset.json \
      --checkpoint ../openfg-runs/spatial-2x-v7-residual-synthetic/best.pt \
      --split test --limit-per-scene 32 \
      --scaler-gpu build/scaler-gpu \
      --out ../openfg-runs/spatial-2x-v7-residual-synthetic/synthetic-test.json
"""

import argparse
import json
import sys
import time
from collections import defaultdict
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import gate_common  # noqa: E402
import scaler_lab  # noqa: E402


def load_items(manifest_path, split, limit_per_scene, scenes=None,
               frame_indices=None):
    base, manifest = scaler_lab.load_manifest(manifest_path)
    scale = int(manifest.get("scale", 2))
    selected = [item for item in manifest["items"]
                if item.get("split") == split]
    if scenes:
        wanted = {name.strip() for name in scenes.split(",") if name.strip()}
        selected = [item for item in selected if item.get("scene") in wanted]
    if frame_indices:
        wanted = {int(part) for part in frame_indices.split(",")
                  if part.strip()}
        selected = [item for item in selected
                    if int(item.get("frame_index", -1)) in wanted]
    if limit_per_scene > 0:
        grouped = defaultdict(list)
        for item in selected:
            grouped[item.get("scene", "unknown")].append(item)
        limited = []
        for scene in sorted(grouped):
            entries = grouped[scene]
            if len(entries) <= limit_per_scene:
                limited.extend(entries)
                continue
            if limit_per_scene == 1:
                indexes = [len(entries) // 2]
            else:
                step = (len(entries) - 1) / (limit_per_scene - 1)
                indexes = sorted({round(i * step)
                                  for i in range(limit_per_scene)})
            limited.extend(entries[i] for i in indexes)
        selected = limited
    if not selected:
        raise SystemExit(f"no items for split {split!r}")
    return base, selected, scale


def summarize(rows, methods):
    summary = {}
    for method in methods:
        entries = [row["metrics"][method] for row in rows]
        summary[method] = {
            key: float(np.mean([entry[key] for entry in entries]))
            for key in ("psnr", "ssim", "lpips", "dists")
        }
        summary[method]["frames"] = len(entries)
    base = summary["easu"]
    for method in methods:
        if method == "easu":
            continue
        entry = summary[method]
        entry["psnr_delta_db"] = entry["psnr"] - base["psnr"]
        entry["ssim_delta"] = entry["ssim"] - base["ssim"]
        entry["lpips_rel"] = entry["lpips"] / base["lpips"] - 1.0 \
            if base["lpips"] else 0.0
        entry["dists_rel"] = entry["dists"] / base["dists"] - 1.0 \
            if base["dists"] else 0.0
    return summary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--easu-root", type=Path)
    parser.add_argument("--checkpoint", type=Path, required=True)
    parser.add_argument("--compare-checkpoint", type=Path)
    parser.add_argument("--compare-name", default="compare")
    parser.add_argument("--split", default="test")
    parser.add_argument("--scenes", default="")
    parser.add_argument("--frame-indices", default="",
                        help="Optional comma-separated item frame_index filter")
    parser.add_argument("--limit-per-scene", type=int, default=0)
    parser.add_argument("--scaler-gpu", type=Path)
    parser.add_argument("--sharpness", type=float, default=4.0)
    parser.add_argument("--device", default="auto")
    parser.add_argument("--skip-dists", action="store_true")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()

    base, items, scale = load_items(
        args.manifest, args.split, args.limit_per_scene, args.scenes,
        args.frame_indices)
    easu_root = args.easu_root or (args.manifest.parent / "easu")
    device = scaler_lab.resolve_device(args.device)
    model, config = scaler_lab.load_neural_model(
        args.checkpoint, device, fp16=device.type == "cuda")
    if int(config.get("scale", 0)) != scale:
        raise SystemExit(
            f"checkpoint scale {config.get('scale')} != manifest {scale}")
    compare_model = None
    if args.compare_checkpoint:
        compare_model, compare_config = scaler_lab.load_neural_model(
            args.compare_checkpoint, device, fp16=device.type == "cuda")
        if int(compare_config.get("scale", 0)) != scale:
            raise SystemExit("compare checkpoint scale mismatch")
    tool = None
    if args.scaler_gpu:
        tool = scaler_lab.find_scaler_gpu(args.scaler_gpu)
    lpips_model = gate_common.load_lpips(str(device), "alex")
    dists_model = None
    if not args.skip_dists:
        dists_model = gate_common.load_dists(str(device))

    methods = ["easu", "model"]
    if compare_model is not None:
        methods.append(args.compare_name)
    rows = []
    started = time.time()
    for index, item in enumerate(items):
        low = scaler_lab.load_image(base / item["low"])
        high = scaler_lab.load_image(base / item["high"])
        easu_path = easu_root / item["high"]
        if easu_path.is_file():
            easu = scaler_lab.load_image(easu_path)
        else:
            if tool is None:
                tool = gate_common.find_scaler_gpu(None)
            if tool is None:
                raise SystemExit(
                    "missing precomputed EASU reference and no scaler-gpu")
            easu = gate_common.run_easu(
                low, tool, args.sharpness, scale=scale)
        images = {
            "easu": easu,
            "model": scaler_lab.neural_upscale(
                model, low, scale, easu=easu),
        }
        if compare_model is not None:
            images[args.compare_name] = scaler_lab.neural_upscale(
                compare_model, low, scale, easu=easu)
        row = {"name": item["name"], "scene": item.get("scene", ""),
               "split": item.get("split", ""), "metrics": {}}
        for method, image in images.items():
            metrics = {
                "psnr": scaler_lab.psnr(high, image),
                "ssim": scaler_lab.ssim(high, image),
                "lpips": scaler_lab.compute_lpips(
                    lpips_model, high, image),
                "dists": (scaler_lab.compute_dists(
                    dists_model, high, image)
                    if dists_model is not None else float("nan")),
            }
            row["metrics"][method] = metrics
        rows.append(row)
        if (index + 1) % 16 == 0 or index + 1 == len(items):
            print(f"{index + 1}/{len(items)} frames "
                  f"({time.time() - started:.0f}s)", flush=True)

    summary = summarize(rows, methods)
    by_scene = defaultdict(list)
    for row in rows:
        by_scene[row["scene"]].append(row)
    scene_summary = {
        scene: summarize(scene_rows, methods)
        for scene, scene_rows in sorted(by_scene.items())
    }
    # Per-frame LPIPS relative change of the primary model vs EASU.
    for row in rows:
        base_lpips = row["metrics"]["easu"]["lpips"]
        row["lpips_rel"] = (
            row["metrics"]["model"]["lpips"] / base_lpips - 1.0
            if base_lpips else 0.0)
        if compare_model is not None:
            compare_lpips = row["metrics"][args.compare_name]["lpips"]
            row["model_vs_compare_lpips_rel"] = (
                row["metrics"]["model"]["lpips"] / compare_lpips - 1.0
                if compare_lpips else 0.0)
    worst = sorted(rows, key=lambda r: -r["lpips_rel"])[:12]
    output = {
        "manifest": str(args.manifest),
        "checkpoint": str(args.checkpoint),
        "compare_checkpoint": (str(args.compare_checkpoint)
                               if args.compare_checkpoint else None),
        "compare_name": args.compare_name,
        "split": args.split,
        "scale": scale,
        "frames": len(rows),
        "scenes": len(scene_summary),
        "summary": summary,
        "per_scene": scene_summary,
        "worst_lpips_frames": [
            {"name": row["name"], "scene": row["scene"],
             "lpips_rel": row["lpips_rel"],
             "lpips_model": row["metrics"]["model"]["lpips"],
             "lpips_easu": row["metrics"]["easu"]["lpips"]}
            for row in worst],
    }
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(output, indent=2) + "\n", encoding="utf-8")

    print(f"\nscale {scale}x split {args.split}: {len(rows)} frames, "
          f"{len(scene_summary)} scene families")
    print(f"{'method':<12} {'psnr':>8} {'ssim':>8} {'lpips':>9} "
          f"{'dists':>9} {'lpips%':>8} {'dists%':>8}")
    for method in methods:
        entry = summary[method]
        lp = entry.get("lpips_rel", 0.0) * 100.0
        ds = entry.get("dists_rel", 0.0) * 100.0
        print(f"{method:<12} {entry['psnr']:8.3f} {entry['ssim']:8.4f} "
              f"{entry['lpips']:9.5f} {entry['dists']:9.5f} "
              f"{lp:+7.2f}% {ds:+7.2f}%")
    print("\nper scene LPIPS vs EASU (model):")
    for scene, entry in scene_summary.items():
        m = entry["model"]
        print(f"  {scene:<28} {m['lpips']:9.5f}  "
              f"{m['lpips_rel'] * 100:+7.2f}%  "
              f"dists {m['dists_rel'] * 100:+7.2f}%  "
              f"psnr {m['psnr_delta_db']:+6.2f} dB  "
              f"ssim {m['ssim_delta']:+7.4f}")
    print(f"\nwrote {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
