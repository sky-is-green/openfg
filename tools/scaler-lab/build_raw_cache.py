#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build a local memmap cache for fast patch training/evaluation.

PNG decoding dominated epoch time for the 5k-pair expanded synthetic corpus.
This tool decodes the selected splits once into four file-backed uint8 arrays
mirroring the manifest order:

    high.raw  (N, H_high, W_high, 3)
    low.raw   (N, H_low,  W_low,  3)
    easu.raw  (N, H_high, W_high, 3)
    mask.raw  (N, H_high, W_high, 1)   zeros where ui_mask is absent

plus index.json metadata. The cache is local training infrastructure; it is
not part of model packages or the repository.

Example:

    python3 tools/scaler-lab/build_raw_cache.py \
      --manifest ../openfg-datasets/synthetic-v5-2x-720p/dataset.json \
      --easu-root ../openfg-datasets/synthetic-v5-2x-720p/easu \
      --out ../openfg-datasets/synthetic-v5-2x-720p/raw-cache \
      --splits train,val --workers 8
"""

import argparse
import json
import multiprocessing as mp
import os
import sys
import time
from pathlib import Path

import numpy as np
from PIL import Image

WORKER_FDS = {}
WORKER_ITEMS = []
WORKER_SHAPE = {}


def init_worker(items, paths, high_shape, low_shape):
    global WORKER_ITEMS, WORKER_SHAPE
    WORKER_ITEMS = items
    WORKER_SHAPE = {"high": high_shape, "low": low_shape}
    for name, path in paths.items():
        WORKER_FDS[name] = os.open(path, os.O_WRONLY)


def decode_rgb(path):
    with Image.open(path) as image:
        return np.asarray(image.convert("RGB"), dtype=np.uint8)


def work(index):
    item = WORKER_ITEMS[index]
    high = decode_rgb(item["_high"])
    low = decode_rgb(item["_low"])
    easu = decode_rgb(item["_easu"])
    high_h, high_w, _ = WORKER_SHAPE["high"]
    low_h, low_w, _ = WORKER_SHAPE["low"]
    if high.shape != (high_h, high_w, 3):
        raise RuntimeError(f"{item['name']}: high shape {high.shape}")
    if low.shape != (low_h, low_w, 3):
        raise RuntimeError(f"{item['name']}: low shape {low.shape}")
    if easu.shape != (high_h, high_w, 3):
        raise RuntimeError(f"{item['name']}: easu shape {easu.shape}")
    high_stride = high_h * high_w * 3
    low_stride = low_h * low_w * 3
    os.pwrite(WORKER_FDS["high"], high.tobytes(), index * high_stride)
    os.pwrite(WORKER_FDS["low"], low.tobytes(), index * low_stride)
    os.pwrite(WORKER_FDS["easu"], easu.tobytes(), index * high_stride)
    if item["_mask"]:
        with Image.open(item["_mask"]) as image:
            mask = np.asarray(image.convert("L"), dtype=np.uint8)
        if mask.shape != (high_h, high_w):
            raise RuntimeError(f"{item['name']}: mask shape {mask.shape}")
        os.pwrite(WORKER_FDS["mask"], mask.tobytes(), index * high_h * high_w)
    # Absent masks stay as zeroes from the pre-truncated sparse file.
    return index


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--easu-root", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--splits", default="train,val")
    parser.add_argument("--workers", type=int, default=8)
    parser.add_argument("--overwrite", action="store_true")
    args = parser.parse_args()

    manifest_path = args.manifest.resolve()
    base = manifest_path.parent
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    scale = int(manifest.get("scale", 2))
    if scale not in (2, 3, 4):
        raise SystemExit(f"unsupported scale {scale}")
    high_w, high_h = (int(v) for v in manifest["high"].split("x"))
    low_w, low_h = (int(v) for v in manifest.get(
        "low", f"{high_w // scale}x{high_h // scale}").split("x"))
    if high_w != low_w * scale or high_h != low_h * scale:
        raise SystemExit("manifest high/low dimensions do not match scale")
    easu_root = args.easu_root or (base / "easu")
    splits = {part.strip() for part in args.splits.split(",") if part.strip()}
    selected = [item for item in manifest["items"]
                if item.get("split", "") in splits]
    if not selected:
        raise SystemExit("no manifest items selected")
    out = args.out.resolve()
    index_path = out / "index.json"
    if index_path.is_file() and not args.overwrite:
        data = json.loads(index_path.read_text(encoding="utf-8"))
        if [it["name"] for it in data["items"]] == \
                [it["name"] for it in selected]:
            print(f"raw cache already exists: {index_path}")
            return 0
    out.mkdir(parents=True, exist_ok=True)
    count = len(selected)
    sizes = {
        "high": count * high_h * high_w * 3,
        "low": count * low_h * low_w * 3,
        "easu": count * high_h * high_w * 3,
        "mask": count * high_h * high_w,
    }
    paths = {}
    for name, size in sizes.items():
        path = out / f"{name}.raw"
        paths[name] = str(path)
        with path.open("wb") as handle:
            handle.truncate(size)
    for item in selected:
        easu_path = easu_root / item["high"]
        if not easu_path.is_file():
            raise SystemExit(f"missing EASU reference {easu_path}")
        item["_high"] = str(base / item["high"])
        item["_low"] = str(base / item["low"])
        item["_easu"] = str(easu_path)
        item["_mask"] = str(base / item["ui_mask"]) if item.get("ui_mask") \
            else None

    started = time.time()
    workers = max(1, min(args.workers, count))
    ctx = mp.get_context("fork")
    with ctx.Pool(workers, initializer=init_worker,
                  initargs=(selected, paths,
                            (high_h, high_w, 3), (low_h, low_w, 3))) as pool:
        done = 0
        for _ in pool.imap_unordered(work, range(count), chunksize=8):
            done += 1
            if done % 256 == 0 or done == count:
                elapsed = time.time() - started
                print(f"{done}/{count} cached, {elapsed:.1f}s "
                      f"({done / max(elapsed, 1e-6):.1f} img/s)", flush=True)
    meta = {
        "generator": "tools/scaler-lab/build_raw_cache.py",
        "manifest": manifest_path.name,
        "easu_root": str(easu_root),
        "scale": scale,
        "high": [high_h, high_w],
        "low": [low_h, low_w],
        "splits": sorted(splits),
        "items": [{
            "name": item["name"],
            "game": item.get("game", ""),
            "scene": item.get("scene", ""),
            "family": item.get("family", item.get("scene", "")),
            "split": item.get("split", ""),
            "has_mask": bool(item.get("ui_mask")),
            "ui_mask": bool(item.get("ui_mask")),
        } for item in selected],
        "bytes": sizes,
        "built_in_seconds": round(time.time() - started, 2),
    }
    index_path.write_text(json.dumps(meta, indent=2) + "\n",
                          encoding="utf-8")
    print(f"wrote {index_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
