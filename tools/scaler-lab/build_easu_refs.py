#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build EASU+RCAS reference PNGs for a scaler-lab manifest at any scale.

Every low-resolution PNG in the manifest is run through the app-lane
`scaler-gpu` EASU+RCAS harness with the manifest's scale (2/3/4) and written
under `<out>/<item.high>` so training can look up `easu_root / item["high"]`.

The batch mode of scaler-gpu reuses one Vulkan device/pipeline across images.
Chunks are processed in temporary directories, optionally in parallel worker
processes, and encoded to PNGs.

Example:

    python3 tools/scaler-lab/build_easu_refs.py \
      --manifest ../openfg-datasets/synthetic-v5-2x-720p/dataset.json \
      --out ../openfg-datasets/synthetic-v5-2x-720p/easu \
      --scaler-gpu build/scaler-gpu --parallel 4
"""

import argparse
import concurrent.futures
import hashlib
import json
import subprocess
import sys
import tempfile
import time
from pathlib import Path

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
import scaler_lab  # noqa: E402


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def run_chunk(job):
    """Process one chunk of (low, high, target) tuples in a worker process."""
    items, tool, sharpness, out_root, scale = job
    out_root = Path(out_root)
    started = time.time()
    with tempfile.TemporaryDirectory(
            prefix="openfg-easu-chunk-", dir=str(out_root.parent)) as tmp:
        tmp_path = Path(tmp)
        batch = []
        meta = []
        geometry = None
        for index, (low_path, high_path, target) in enumerate(items):
            with Image.open(low_path) as low_img:
                low_rgba = low_img.convert("RGBA")
                lw, lh = low_rgba.size
                low_bytes = low_rgba.tobytes()
            with Image.open(high_path) as high_img:
                hw, hh = high_img.size
            if hw != lw * scale or hh != lh * scale:
                raise RuntimeError(
                    f"{low_path}: low {lw}x{lh} high {hw}x{hh} "
                    f"does not match scale {scale}")
            if geometry is None:
                geometry = (lw, lh, hw, hh)
            elif geometry != (lw, lh, hw, hh):
                raise RuntimeError("mixed resolutions within one chunk")
            raw_in = tmp_path / f"{index:05d}.in.rgba"
            raw_out = tmp_path / f"{index:05d}.out.rgba"
            raw_in.write_bytes(low_bytes)
            batch.append((raw_in, raw_out))
            meta.append((raw_out, Path(target), hw, hh))
        lw, lh, hw, hh = geometry
        batch_list = tmp_path / "jobs.txt"
        batch_list.write_text(
            "\n".join(f"{src} {dst}" for src, dst in batch) + "\n",
            encoding="utf-8")
        command = [
            str(tool), "--batch-list", str(batch_list),
            "--width", str(lw), "--height", str(lh),
            "--out-width", str(hw), "--out-height", str(hh),
            "--filter", "easu+rcas", "--sharpness", f"{sharpness:g}",
            "--iterations", "1",
        ]
        result = subprocess.run(command, capture_output=True, text=True)
        if result.returncode != 0:
            raise RuntimeError(
                "scaler-gpu failed:\n" + result.stdout + result.stderr)
        for raw_out, target, tw, th in meta:
            raw = Path(raw_out).read_bytes()
            arr = np.frombuffer(raw, dtype=np.uint8).reshape(
                th, tw, 4)[..., :3]
            target.parent.mkdir(parents=True, exist_ok=True)
            Image.fromarray(arr).save(target, compress_level=1)
    return len(items), time.time() - started


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--scaler-gpu", type=Path)
    parser.add_argument("--sharpness", type=float, default=4.0)
    parser.add_argument("--splits", default="train,val,test")
    parser.add_argument("--chunk-size", type=int, default=128)
    parser.add_argument("--parallel", type=int, default=1,
                        help="Parallel chunk worker processes")
    parser.add_argument("--force", action="store_true")
    args = parser.parse_args()

    manifest_path = args.manifest.resolve()
    base, manifest = scaler_lab.load_manifest(manifest_path)
    scale = int(manifest.get("scale", 2))
    if scale not in (2, 3, 4):
        raise SystemExit(f"unsupported scale {scale}")
    tool = scaler_lab.find_scaler_gpu(args.scaler_gpu)
    if tool is None:
        raise SystemExit("cannot find scaler-gpu; pass --scaler-gpu")
    out_root = (args.out or (base / "easu")).resolve()
    splits = {part.strip() for part in args.splits.split(",") if part.strip()}
    items = [item for item in manifest["items"]
             if item.get("split", "") in splits]

    pending = []
    for item in items:
        target = out_root / item["high"]
        if args.force or not target.is_file():
            pending.append((base / item["low"], base / item["high"], target))
    total = len(items)
    print(f"{len(pending)}/{total} item(s) need EASU refs "
          f"(scale {scale}, sharpness {args.sharpness})", flush=True)
    if not pending:
        return 0

    chunks = [pending[i:i + args.chunk_size]
              for i in range(0, len(pending), args.chunk_size)]
    jobs = [(chunk, tool, args.sharpness, out_root, scale) for chunk in chunks]
    started = time.time()
    done = 0
    parallel = max(1, min(args.parallel, len(jobs)))
    if parallel == 1:
        for job in jobs:
            count, elapsed = run_chunk(job)
            done += count
            print(f"{done}/{len(pending)} EASU refs, "
                  f"{time.time() - started:.1f}s", flush=True)
    else:
        with concurrent.futures.ProcessPoolExecutor(
                max_workers=parallel) as pool:
            futures = [pool.submit(run_chunk, job) for job in jobs]
            for future in concurrent.futures.as_completed(futures):
                count, _ = future.result()
                done += count
                print(f"{done}/{len(pending)} EASU refs, "
                      f"{time.time() - started:.1f}s", flush=True)

    info = {
        "generator": "tools/scaler-lab/build_easu_refs.py",
        "filter": "easu+rcas",
        "sharpness": args.sharpness,
        "scale": scale,
        "splits": sorted(splits),
        "items": total,
        "built": len(pending),
        "scaler_gpu_sha256": sha256(tool),
        "manifest_sha256": sha256(manifest_path),
    }
    (out_root / "easu-info.json").write_text(
        json.dumps(info, indent=2) + "\n", encoding="utf-8")
    print(f"wrote {out_root / 'easu-info.json'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
