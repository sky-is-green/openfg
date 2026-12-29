#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Convert a flat uint8 raw cache into a contiguous 128px tiled cache.

Flat memmap random crops touch one disk page per image row, which amplifies
I/O when the corpus exceeds page cache. This tool repacks each image into a
grid of overlapping 128px-low patches stored contiguously, so one training
sample is a handful of sequential tile reads. All local training-only cache.

Example:

    python3 tools/scaler-lab/tile_raw_cache.py \
      --flat ../openfg-datasets/synthetic-v5-2x-720p/raw-cache \
      --out ../openfg-datasets/synthetic-v5-2x-720p/raw-tiles --workers 6
"""

import argparse
import json
import multiprocessing as mp
import os
import time
from pathlib import Path

import numpy as np

G = {}


def init_worker(paths, in_shapes, out_shapes, starts_x, starts_y,
                has_mask, tile_low, tile_high, scale):
    G["paths"] = paths
    G["in_shapes"] = in_shapes
    G["out_shapes"] = out_shapes
    G["starts_x"] = starts_x
    G["starts_y"] = starts_y
    G["has_mask"] = has_mask
    G["tile_low"] = tile_low
    G["tile_high"] = tile_high
    G["scale"] = scale
    G["in"] = {}
    for key, path in paths["in"].items():
        G["in"][key] = np.memmap(path, dtype=np.uint8, mode="r",
                                 shape=in_shapes[key])
    G["out_fds"] = {}
    for key, path in paths["out"].items():
        G["out_fds"][key] = os.open(path, os.O_WRONLY)


def work(item_index):
    low = np.asarray(G["in"]["low"][item_index])
    high = np.asarray(G["in"]["high"][item_index])
    easu = np.asarray(G["in"]["easu"][item_index])
    mask = np.asarray(G["in"]["mask"][item_index])
    low_h, low_w = low.shape[:2]
    high_h, high_w = high.shape[:2]
    tile_low = G["tile_low"]
    tile_high = G["tile_high"]
    scale = G["scale"]
    starts_x = G["starts_x"]
    starts_y = G["starts_y"]
    tile_index = 0
    for sy in starts_y:
        for sx in starts_x:
            low_t = np.ascontiguousarray(
                low[sy:sy + tile_low, sx:sx + tile_low])
            hy, hx = sy * scale, sx * scale
            high_t = np.ascontiguousarray(
                high[hy:hy + tile_high, hx:hx + tile_high])
            easu_t = np.ascontiguousarray(
                easu[hy:hy + tile_high, hx:hx + tile_high])
            out_tile = item_index * len(starts_x) * len(starts_y) + tile_index
            tile_index += 1
            os.pwrite(G["out_fds"]["low"], low_t.tobytes(),
                      out_tile * tile_low * tile_low * 3)
            os.pwrite(G["out_fds"]["high"], high_t.tobytes(),
                      out_tile * tile_high * tile_high * 3)
            os.pwrite(G["out_fds"]["easu"], easu_t.tobytes(),
                      out_tile * tile_high * tile_high * 3)
            if G["has_mask"][item_index]:
                mask_t = np.ascontiguousarray(
                    mask[hy:hy + tile_high, hx:hx + tile_high])
                os.pwrite(G["out_fds"]["mask"], mask_t.tobytes(),
                          out_tile * tile_high * tile_high)
    return item_index


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--flat", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--workers", type=int, default=6)
    parser.add_argument("--tile-low", type=int, default=128)
    args = parser.parse_args()
    flat = args.flat.resolve()
    meta = json.loads((flat / "index.json").read_text())
    if meta.get("layout") == "tiled":
        print("already tiled")
        return 0
    items = meta["items"]
    count = len(items)
    scale = int(meta["scale"])
    low_h, low_w = meta["low"]
    high_h, high_w = meta["high"]
    tile_low = min(args.tile_low, low_w, low_h)
    tile_high = tile_low * scale
    cols = max(1, (low_w + tile_low - 1) // tile_low)
    rows = max(1, (low_h + tile_low - 1) // tile_low)
    starts_x = [min(c * tile_low, low_w - tile_low) for c in range(cols)]
    starts_y = [min(r * tile_low, low_h - tile_low) for r in range(rows)]
    tiles_per_item = cols * rows
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    in_shapes = {
        "high": (count, high_h, high_w, 3),
        "low": (count, low_h, low_w, 3),
        "easu": (count, high_h, high_w, 3),
        "mask": (count, high_h, high_w),
    }
    total_tiles = count * tiles_per_item
    out_shapes = {
        "low": (total_tiles, tile_low, tile_low, 3),
        "high": (total_tiles, tile_high, tile_high, 3),
        "easu": (total_tiles, tile_high, tile_high, 3),
        "mask": (total_tiles, tile_high, tile_high),
    }
    paths = {"in": {}, "out": {}}
    for key in ("low", "high", "easu", "mask"):
        paths["in"][key] = str(flat / f"{key}.raw")
        out_path = out / f"{key}_tiles.raw"
        paths["out"][key] = str(out_path)
        size = int(np.prod(out_shapes[key]))
        with open(out_path, "wb") as handle:
            handle.truncate(size)
    has_mask = [bool(item.get("has_mask", item.get("ui_mask")))
                for item in items]
    started = time.time()
    ctx = mp.get_context("fork")
    with ctx.Pool(max(1, min(args.workers, count)), initializer=init_worker,
                  initargs=(paths, in_shapes, out_shapes, starts_x, starts_y,
                            has_mask, tile_low, tile_high, scale)) as pool:
        done = 0
        for _ in pool.imap_unordered(work, range(count), chunksize=4):
            done += 1
            if done % 512 == 0 or done == count:
                elapsed = time.time() - started
                print(f"{done}/{count} items, {elapsed:.1f}s "
                      f"({done / max(elapsed, 1e-6):.1f} item/s)", flush=True)
    tiled_meta = dict(meta)
    tiled_meta.update({
        "layout": "tiled",
        "tile_low": tile_low,
        "tile_high": tile_high,
        "tile_cols": cols,
        "tile_rows": rows,
        "tile_starts_x": starts_x,
        "tile_starts_y": starts_y,
        "tiles_per_item": tiles_per_item,
        "files": {"low": "low_tiles.raw", "high": "high_tiles.raw",
                  "easu": "easu_tiles.raw", "mask": "mask_tiles.raw"},
        "bytes": {key: int(np.prod(shape) * np.dtype(np.uint8).itemsize)
                  for key, shape in out_shapes.items()},
        "source_flat": str(flat),
        "tile_built_in_seconds": round(time.time() - started, 2),
    })
    (out / "index.json").write_text(json.dumps(tiled_meta, indent=2) + "\n")
    print(f"wrote {out / 'index.json'} ({tiles_per_item} tiles/item)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
