#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Local GPU regression checks for the v7 x2/x3/x4 residual hybrid family.

Skips (exit 77) when the local v7 packages or scaler binary are absent.
Checks package test-vector parity for all three scales, gate scale mismatch
rejection, scale-aware gated selection, and bit-exact EASU outside selected
fine tiles.
"""

import argparse
import csv
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path


def run(args, expect_ok=True):
    result = subprocess.run(args, capture_output=True, text=True)
    if expect_ok and result.returncode != 0:
        raise SystemExit(
            f"command failed: {' '.join(map(str, args))}\n"
            f"{result.stdout}{result.stderr}")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path,
                        default=Path(__file__).resolve().parents[1])
    parser.add_argument("--models", type=Path)
    parser.add_argument("--binary", type=Path)
    args = parser.parse_args()

    root = args.root.resolve()
    models = (args.models or root.parent / "openfg-models").resolve()
    binary = args.binary or root / "build/openfg-scaler"
    packages = {}
    missing = []
    for scale in (2, 3, 4):
        package = models / (
            f"openfg-spatial-{scale}x-v7-residual-synthetic")
        for path in (package / "model.ofg",
                     package / "gate-synthetic-q0.json",
                     package / "test-vector" / "low.png",
                     package / "test-vector" / "expected.png",
                     package / "test-vector" / "expected.json"):
            if not path.exists():
                missing.append(str(path))
        packages[scale] = package
    if missing or not binary.exists():
        if not binary.exists():
            missing.append(str(binary))
        print("skip: local v7 package or scaler binary missing: " +
              ", ".join(missing[:4]))
        return 77
    try:
        import numpy as np
        from PIL import Image
    except ImportError:
        print("skip: numpy/Pillow are not available in this Python")
        return 77

    with tempfile.TemporaryDirectory(prefix="openfg-hybrid-v7-") as tmp:
        tmp = Path(tmp)
        # 1. Fixed package vectors: gate-selected all tiles must reproduce
        # each package's expected composite within 8-bit rounding.
        for scale in (2, 3, 4):
            package = packages[scale]
            vector = package / "test-vector"
            expected = json.loads(
                (vector / "expected.json").read_text(encoding="utf-8"))
            h, w = expected["input"]["shape"][2:4]
            ow, oh = w * scale, h * scale
            low = np.asarray(Image.open(vector / "low.png").convert("RGB"),
                             dtype=np.uint8)
            if low.shape != (h, w, 3):
                print(f"FAIL: x{scale} low.png shape {low.shape}")
                return 1
            seq = tmp / f"vector-{scale}.rgba"
            seq.write_bytes(np.dstack(
                [low, np.full((h, w), 255, dtype=np.uint8)]).tobytes())
            out = tmp / f"vector-out-{scale}.rgba"
            result = run([
                str(binary), "--headless", "--source", "file",
                "--source-file", str(seq), "--input", f"{w}x{h}",
                "--output", f"{ow}x{oh}", "--filter", "hybrid",
                "--model", str(package / "model.ofg"),
                "--gate", str(package / "gate-synthetic-q0.json"),
                "--motion-threshold", "0", "--tile-size", "128",
                "--tile-budget", "1.0", "--gate-smoothing", "1",
                "--gate-min-score", "0", "--frames", "1", "--stats", "0",
                "--dump", str(out)])
            if "0 neural frame(s)" in result.stdout:
                print(f"FAIL: x{scale} test vector fell back to EASU")
                return 1
            got = np.fromfile(out, dtype=np.uint8).reshape(
                oh, ow, 4)[..., :3].astype(np.int16)
            ref = np.asarray(Image.open(vector / "expected.png").convert(
                "RGB"), dtype=np.uint8).astype(np.int16)
            diff = np.abs(got - ref)
            print(f"x{scale} test-vector max diff {int(diff.max())} "
                  f"mean {float(diff.mean()):.5f}")
            if diff.max() > 2 or diff.mean() > 0.05:
                print(f"FAIL: x{scale} runtime output differs from package")
                return 1

        # 2. Gate scale mismatch must be rejected.
        bad = run([
            str(binary), "--headless", "--source", "file",
            "--source-file", str(tmp / "vector-2.rgba"),
            "--input", "640x360", "--output", "1280x720",
            "--filter", "hybrid",
            "--model", str(packages[2] / "model.ofg"),
            "--gate", str(packages[3] / "gate-synthetic-q0.json"),
            "--frames", "1", "--stats", "0"], expect_ok=False)
        if bad.returncode == 0 or "does not match neural model scale" not \
                in (bad.stdout + bad.stderr):
            print("FAIL: mismatched gate/model scale was accepted")
            return 1
        print("gate scale mismatch rejected")

        # 3. Sparse fine-tile selection + bit-exact EASU outside selected
        # tiles for every multiplier.
        height, width = 360, 640
        yy, xx = np.mgrid[0:height, 0:width]
        base = np.empty((height, width, 4), dtype=np.uint8)
        base[..., 0] = ((xx * 3 + yy) % 251).astype(np.uint8)
        base[..., 1] = (((xx // 7) % 2) * 180 + (yy % 64) * 2).astype(np.uint8)
        base[..., 2] = ((np.sin(xx * 0.21) * np.cos(yy * 0.17) + 1) * 110).astype(np.uint8)
        base[..., 3] = 255
        frames = [np.roll(base, i, axis=1) for i in range(8)]
        seq = tmp / "pan.rgba"
        seq.write_bytes(b"".join(f.tobytes() for f in frames))
        for scale in (2, 3, 4):
            package = packages[scale]
            ow, oh = width * scale, height * scale
            common = [str(binary), "--headless", "--source", "file",
                      "--source-file", str(seq), "--input", f"{width}x{height}",
                      "--output", f"{ow}x{oh}", "--frames", "8",
                      "--stats", "0"]
            easu_path = tmp / f"easu-{scale}.rgba"
            out_path = tmp / f"hybrid-{scale}.rgba"
            fine_path = tmp / f"fine-{scale}.csv"
            run(common + ["--filter", "easu+rcas", "--sharpness", "4",
                          "--dump", str(easu_path)])
            result = run(common + [
                "--filter", "hybrid", "--preset", "balanced",
                "--model", str(package / "model.ofg"),
                "--gate", str(package / "gate-synthetic-q0.json"),
                "--debug-fine-csv", str(fine_path), "--dump", str(out_path)])
            match = re.search(r"hybrid: (\d+) neural frame", result.stdout)
            if not match or int(match.group(1)) == 0:
                print(f"FAIL: x{scale} sparse hybrid did not run")
                return 1
            selected = set()
            with fine_path.open(newline="", encoding="utf-8") as handle:
                for row in csv.DictReader(handle):
                    if int(row["frame"]) == 7 and row["selected"] == "1":
                        selected.add(int(row["tile"]))
            total_tiles = ((width + 15) // 16) * ((height + 15) // 16)
            if not selected or len(selected) >= total_tiles:
                print(f"FAIL: x{scale} selection was empty or unbounded "
                      f"({len(selected)}/{total_tiles})")
                return 1
            mask = np.zeros((height, width), dtype=bool)
            tiles_x = width // 16
            for tile in selected:
                ty, tx = divmod(tile, tiles_x)
                mask[ty * 16:(ty + 1) * 16,
                     tx * 16:(tx + 1) * 16] = True
            mask_high = np.repeat(np.repeat(mask, scale, axis=0),
                                  scale, axis=1)
            easu = np.fromfile(easu_path, dtype=np.uint8).reshape(
                oh, ow, 4)[..., :3].astype(np.int16)
            hybrid = np.fromfile(out_path, dtype=np.uint8).reshape(
                oh, ow, 4)[..., :3].astype(np.int16)
            diff = np.abs(hybrid - easu).max(axis=2)
            if diff[~mask_high].max() != 0:
                print(f"FAIL: x{scale} changed pixels outside selected tiles")
                return 1
            if diff[mask_high].max() == 0:
                print(f"FAIL: x{scale} selected tiles did not change pixels")
                return 1
            print(f"x{scale} sparse selection {len(selected)}/{total_tiles} "
                  f"tiles, output {ow}x{oh}, EASU bit-exact outside")
        print("PASS")
        return 0


if __name__ == "__main__":
    sys.exit(main())
