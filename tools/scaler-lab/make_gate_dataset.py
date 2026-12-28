#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the per-tile EASU-vs-neural benefit dataset for the refinement gate.

For every low/high pair:
  * run EASU+RCAS through the app-lane scaler-gpu binary,
  * run the v1 neural checkpoint,
  * split the result into 128x128 low-res tiles (256x256 high-res),
  * store handcrafted features, LPIPS/PSNR labels and metadata.

The pipeline is streaming: only one frame is resident at a time. This avoids
the full-dataset memory blow-up in scaler_lab.py's eager manifest loader.

Example:

    python3 tools/scaler-lab/make_gate_dataset.py \
      --manifest ~/Videos/openfg-dataset-v1/dataset.json \
      --checkpoint runs/spatial-2x-v1-20x3-hud8-40e/best.pt \
      --scaler-gpu /tmp/opencode/v1-build/scaler-gpu \
      --out runs/gate-v1/tiles.npz
"""

import argparse
import json
import time
from pathlib import Path

import numpy as np

import gate_common
import scaler_lab


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--checkpoint", type=Path, required=True)
    parser.add_argument("--scaler-gpu", type=Path,
                        help="Path to the app-lane scaler-gpu binary")
    parser.add_argument("--easu-root", type=Path,
                        help="Precomputed EASU references (default "
                             "<manifest dir>/easu); computed via scaler-gpu "
                             "when missing")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--tile", type=int, default=128,
                        help="Low-res tile size (high-res is scale x)")
    parser.add_argument("--splits", default="train,val,test")
    parser.add_argument("--limit-per-split", type=int, default=0)
    parser.add_argument("--limit-per-scene", type=int, default=0,
                        help="Evenly sample at most N frames per scene")
    parser.add_argument("--sharpness", type=float, default=4.0)
    parser.add_argument("--device", default="auto")
    parser.add_argument("--batch-size", type=int, default=16)
    parser.add_argument("--lpips-net", choices=("alex", "vgg"), default="alex")
    parser.add_argument("--save-images", type=Path,
                        help="Optional NPZ with 128x128 low/EASU tile images")
    args = parser.parse_args()

    tool = gate_common.find_scaler_gpu(args.scaler_gpu)
    easu_root = None
    if args.easu_root:
        easu_root = args.easu_root
    else:
        candidate = args.manifest.parent / "easu"
        if candidate.is_dir():
            easu_root = candidate
    splits = tuple(part.strip() for part in args.splits.split(",")
                   if part.strip())
    device = scaler_lab.resolve_device(args.device)
    model, model_config = scaler_lab.load_neural_model(
        args.checkpoint, device, fp16=device.type == "cuda")
    scale = int(model_config["scale"])
    lpips_model = gate_common.load_lpips(str(device), args.lpips_net)

    features = []
    lpips_easu = []
    lpips_neural = []
    psnr_easu = []
    psnr_neural = []
    games = []
    scenes = []
    split_values = []
    names = []
    tile_x = []
    tile_y = []
    tile_w = []
    tile_h = []
    low_images = []
    easu_images = []
    started = time.perf_counter()
    frame_count = 0
    base = None
    for base, item in gate_common.iter_items(
            args.manifest, splits, args.limit_per_split,
            args.limit_per_scene):
        low = scaler_lab.load_image(base / item["low"])
        high = scaler_lab.load_image(base / item["high"])
        easu_path = (easu_root / item["high"]) if easu_root else None
        if easu_path is not None and easu_path.is_file():
            easu = scaler_lab.load_image(easu_path)
        else:
            if tool is None:
                raise SystemExit(
                    "missing precomputed EASU reference and no scaler-gpu")
            easu = gate_common.run_easu(
                low, tool, args.sharpness, scale=scale)
        if easu.shape[:2] != high.shape[:2]:
            raise SystemExit(
                f"{item['name']}: EASU {easu.shape[:2]} != "
                f"high {high.shape[:2]}")
        neural = scaler_lab.neural_upscale(model, low, scale, easu=easu)
        mask = None
        if item.get("ui_mask"):
            mask = gate_common.load_mask(
                base / item["ui_mask"], high.shape[1], high.shape[0])
        maps = gate_common.frame_maps(low, easu, high, mask, scale=scale)
        rects = gate_common.tile_rects(
            low.shape[0], low.shape[1], args.tile)
        easu_patches = []
        neural_patches = []
        high_patches = []
        frame_features = []
        for x, y, w, h in rects:
            hx, hy, hw, hh = x * scale, y * scale, w * scale, h * scale
            easu_patches.append(easu[hy:hy + hh, hx:hx + hw])
            neural_patches.append(neural[hy:hy + hh, hx:hx + hw])
            high_patches.append(high[hy:hy + hh, hx:hx + hw])
            frame_features.append(
                gate_common.tile_features(maps, x, y, w, h, scale=scale))
        e_lpips = gate_common.lpips_patches(
            lpips_model, easu_patches, high_patches, args.batch_size)
        n_lpips = gate_common.lpips_patches(
            lpips_model, neural_patches, high_patches, args.batch_size)
        for index, (x, y, w, h) in enumerate(rects):
            if args.save_images:
                low_patch = low[y:y + h, x:x + w]
                easu_patch = easu_patches[index]
                easu_small = easu_patch.reshape(
                    h, scale, w, scale, 3).mean(axis=(1, 3))
                size = args.tile

                def pad_tile(image):
                    pad_h = max(0, size - image.shape[0])
                    pad_w = max(0, size - image.shape[1])
                    return np.pad(image, ((0, pad_h), (0, pad_w), (0, 0)),
                                  mode="edge")

                low_images.append(
                    np.rint(np.clip(pad_tile(low_patch), 0, 1) * 255.0)
                    .astype(np.uint8))
                easu_images.append(
                    np.rint(np.clip(pad_tile(easu_small), 0, 1) * 255.0)
                    .astype(np.uint8))
            features.append(frame_features[index])
            lpips_easu.append(float(e_lpips[index]))
            lpips_neural.append(float(n_lpips[index]))
            e_psnr = scaler_lab.psnr(high_patches[index],
                                     easu_patches[index])
            n_psnr = scaler_lab.psnr(high_patches[index],
                                     neural_patches[index])
            psnr_easu.append(100.0 if not np.isfinite(e_psnr) else e_psnr)
            psnr_neural.append(
                100.0 if not np.isfinite(n_psnr) else n_psnr)
            games.append(item.get("game", ""))
            scenes.append(item.get("scene", ""))
            split_values.append(item.get("split", ""))
            names.append(item["name"])
            tile_x.append(x)
            tile_y.append(y)
            tile_w.append(w)
            tile_h.append(h)
        frame_count += 1
        if frame_count % 25 == 0:
            elapsed = time.perf_counter() - started
            print(f"{frame_count} frame(s), {len(features)} tiles, "
                  f"{elapsed:.1f}s", flush=True)

    if not features:
        raise SystemExit("no tiles produced")
    output = {
        "features": np.asarray(features, dtype=np.float32),
        "lpips_easu": np.asarray(lpips_easu, dtype=np.float32),
        "lpips_neural": np.asarray(lpips_neural, dtype=np.float32),
        "psnr_easu": np.asarray(psnr_easu, dtype=np.float32),
        "psnr_neural": np.asarray(psnr_neural, dtype=np.float32),
        "game": np.asarray(games, dtype="U64"),
        "scene": np.asarray(scenes, dtype="U64"),
        "split": np.asarray(split_values, dtype="U16"),
        "name": np.asarray(names, dtype="U128"),
        "tile_x": np.asarray(tile_x, dtype=np.int16),
        "tile_y": np.asarray(tile_y, dtype=np.int16),
        "tile_w": np.asarray(tile_w, dtype=np.int16),
        "tile_h": np.asarray(tile_h, dtype=np.int16),
        "tile_size": np.asarray(args.tile, dtype=np.int16),
    }
    args.out.parent.mkdir(parents=True, exist_ok=True)
    np.savez_compressed(args.out, **output)
    if args.save_images:
        np.savez_compressed(
            args.save_images,
            low=np.stack(low_images),
            easu=np.stack(easu_images),
        )
        print(f"wrote {args.save_images}")
    (args.out.with_name(args.out.stem + ".features.json")).write_text(
        json.dumps({
            "features": gate_common.FEATURE_NAMES,
            "tile_size_lowres": args.tile,
            "tile_size_highres": args.tile * scale,
            "scale": scale,
            "sharpness": args.sharpness,
            "checkpoint": str(args.checkpoint),
            "frames": frame_count,
            "tiles": len(features),
            "splits": list(splits),
        }, indent=2) + "\n", encoding="utf-8")
    print(f"{len(features)} tiles from {frame_count} frames in "
          f"{time.perf_counter() - started:.1f}s")
    print(f"wrote {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
