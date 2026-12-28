#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Local GPU regression checks for the fine-grid v6 residual hybrid path.

Skips (exit 77) when the local v6 model package or scaler binary is absent.
Checks DCT motion-gated selection, EASU bit-exactness outside selected tiles,
detail-gain / neural-sharpen compositing, and [scaler] config precedence.
"""

import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path


def run(args, env=None, expect_ok=True):
    result = subprocess.run(args, capture_output=True, text=True, env=env)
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
    package = models / "spatial-2x-v6-residual-synthetic"
    model = package / "model.ofg"
    gate = package / "gate-synthetic-q0.json"
    binary = args.binary or root / "build/openfg-scaler"
    missing = [str(p) for p in (model, gate, binary) if not p.exists()]
    if missing:
        print("skip: local v6 model/gate or scaler binary missing: " +
              ", ".join(missing))
        return 77
    try:
        import numpy as np
    except ImportError:
        print("skip: numpy is not available in this Python")
        return 77

    # Deterministic panning high-frequency pattern: 8 frames, 1 px/frame.
    height, width = 720, 1280
    yy, xx = np.mgrid[0:height, 0:width]
    base = np.empty((height, width, 4), dtype=np.uint8)
    base[..., 0] = ((xx * 3 + yy) % 251).astype(np.uint8)
    base[..., 1] = (((xx // 7) % 2) * 180 + (yy % 64) * 2).astype(np.uint8)
    base[..., 2] = ((np.sin(xx * 0.21) * np.cos(yy * 0.17) + 1) * 110).astype(np.uint8)
    base[..., 3] = 255
    frames = [np.roll(base, i, axis=1) for i in range(8)]

    with tempfile.TemporaryDirectory(prefix="openfg-hybrid-v6-") as tmp:
        tmp = Path(tmp)
        seq = tmp / "pan.rgba"
        seq.write_bytes(b"".join(f.tobytes() for f in frames))
        common = [str(binary), "--headless", "--source", "file",
                  "--source-file", str(seq), "--input", "1280x720",
                  "--output", "2560x1440", "--frames", str(len(frames)),
                  "--stats", "0"]
        hyb = common + ["--filter", "hybrid", "--preset", "balanced",
                        "--model", str(model), "--gate", str(gate)]

        easu_path = tmp / "easu.rgba"
        base_path = tmp / "base.rgba"
        gain_path = tmp / "gain.rgba"
        sharp_path = tmp / "sharp.rgba"
        cfg_path = tmp / "config.rgba"
        csv_path = tmp / "frames.csv"
        fine_path = tmp / "fine.csv"

        run(common + ["--filter", "easu+rcas", "--sharpness", "4",
                      "--dump", str(easu_path)])
        run(hyb + ["--debug-csv", str(csv_path),
                   "--debug-fine-csv", str(fine_path),
                   "--dump", str(base_path)])
        run(hyb + ["--detail-gain", "1.25", "--dump", str(gain_path)])
        run(hyb + ["--neural-sharpen", "0.5", "--dump", str(sharp_path)])

        import csv
        last_frame = len(frames) - 1
        selected = set()
        with fine_path.open() as handle:
            for row in csv.DictReader(handle):
                if int(row["frame"]) == last_frame and row["selected"] == "1":
                    selected.add(int(row["tile"]))
        if not selected:
            print("FAIL: adversarial pan selected no fine tiles")
            return 1
        if len(selected) >= 3600:
            print("FAIL: fine-tile budget was not bounded")
            return 1
        sel_low = np.zeros((height, width), dtype=bool)
        tiles_x = width // 16
        for tile in selected:
            ty, tx = divmod(tile, tiles_x)
            sel_low[ty * 16:(ty + 1) * 16, tx * 16:(tx + 1) * 16] = True
        sel_hi = np.repeat(np.repeat(sel_low, 2, axis=0), 2, axis=1)

        def load(path):
            return np.fromfile(path, dtype=np.uint8).reshape(
                height * 2, width * 2, 4)[..., :3].astype(np.int16)
        easu = load(easu_path)
        base_img = load(base_path)
        gain_img = load(gain_path)
        sharp_img = load(sharp_path)
        diff = np.abs(base_img - easu).max(axis=2)
        if diff.max() == 0:
            print("FAIL: hybrid selected tiles did not change pixels")
            return 1
        if diff[~sel_hi].max() != 0:
            print("FAIL: hybrid changed pixels outside selected fine tiles")
            return 1
        for name, img in (("detail-gain", gain_img), ("neural-sharpen", sharp_img)):
            d = np.abs(img - base_img).max(axis=2)
            if d.max() == 0:
                print(f"FAIL: {name} had no effect inside selected tiles")
                return 1
            d_easu = np.abs(img - easu).max(axis=2)
            if d_easu[~sel_hi].max() != 0:
                print(f"FAIL: {name} changed pixels outside selected tiles")
                return 1

        # [scaler] config defaults + CLI override precedence.
        conf = tmp / "conf.toml"
        conf.write_text(
            '[openfg]\nenabled = false\n\n[scaler]\n'
            'filter = "hybrid"\npreset = "balanced"\n'
            f'model = "{model}"\ngate = "{gate}"\n'
            'detail_gain = 1.25\nneural_sharpen = 0.5\n',
            encoding="utf-8")
        env = os.environ.copy()
        env["OPENFG_CONFIG"] = str(conf)
        out = run([str(binary), "--headless", "--source", "file",
                   "--source-file", str(seq), "--input", "1280x720",
                   "--output", "2560x1440", "--frames", str(len(frames)),
                   "--stats", "0", "--dump", str(cfg_path)], env=env).stdout
        if "filter: hybrid" not in out:
            print("FAIL: config did not select hybrid")
            return 1
        expected = run(hyb + ["--detail-gain", "1.25", "--neural-sharpen", "0.5",
                              "--dump", str(tmp / "expected.rgba")])
        if np.abs(load(cfg_path) - load(tmp / "expected.rgba")).max() != 0:
            print("FAIL: config hybrid output differed from explicit flags")
            return 1
        out = run([str(binary), "--headless", "--source", "file",
                   "--source-file", str(seq), "--input", "1280x720",
                   "--output", "2560x1440", "--frames", str(len(frames)),
                   "--filter", "easu+rcas", "--stats", "0",
                   "--dump", str(tmp / "override.rgba")], env=env).stdout
        if "filter: easu+rcas" not in out:
            print("FAIL: CLI --filter did not override config")
            return 1
        if np.abs(load(tmp / "override.rgba") - easu).max() != 0:
            print("FAIL: config-overridden EASU output differed from baseline")
            return 1
        bad = run(common + ["--filter", "easu+rcas", "--detail-gain", "1.25"],
                  expect_ok=False)
        if bad.returncode == 0:
            print("FAIL: --detail-gain was accepted without hybrid")
            return 1
        print("PASS")
        return 0


if __name__ == "__main__":
    sys.exit(main())
