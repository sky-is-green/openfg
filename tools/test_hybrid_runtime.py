#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Local GPU runtime checks for the --filter hybrid path.

Skips (exit 77) when the local game-derived model/gate or build is absent.

Checks:
- low-confidence fallback (min score 1.0) is bit-exact EASU+RCAS4;
- all tiles selected matches the full neural path (tiled seam parity);
- 25% budget only changes pixels inside selected tiles and leaves the rest
  bit-exact EASU;
- an OOD gate rejection is bit-exact EASU.
"""

import argparse
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path


def run(args):
    result = subprocess.run(args, capture_output=True, text=True)
    if result.returncode != 0:
        raise SystemExit(
            f"command failed: {' '.join(map(str, args))}\n"
            f"{result.stdout}{result.stderr}")
    return result.stdout


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path,
                        default=Path(__file__).resolve().parents[1])
    parser.add_argument("--models", type=Path)
    parser.add_argument("--binary", type=Path)
    args = parser.parse_args()

    root = args.root.resolve()
    models = (args.models or root.parent / "openfg-models").resolve()
    model = models / "spatial-2x-v1/model.ofg"
    gate = models / "gate-v1/gate-q0.json"
    binary = args.binary or root / "build/openfg-scaler"
    missing = [str(path) for path in (model, gate, binary)
               if not path.exists()]
    if missing:
        print("skip: local model/gate or scaler binary missing: " +
              ", ".join(missing))
        return 77

    try:
        import numpy as np
    except ImportError:
        print("skip: numpy is not available in this Python")
        return 77

    width, height = 2560, 1440
    common = [str(binary), "--headless", "--source", "test", "--static",
              "--input", "1280x720", "--output", "2560x1440", "--frames", "1"]

    with tempfile.TemporaryDirectory(prefix="openfg-hybrid-") as tmp:
        tmp = Path(tmp)
        easu_path = tmp / "easu.rgba"
        neural_path = tmp / "neural.rgba"
        none_path = tmp / "none.rgba"
        all_path = tmp / "all.rgba"
        quarter_path = tmp / "quarter.rgba"
        frame_reject_path = tmp / "frame-reject.rgba"
        frame_accept_path = tmp / "frame-accept.rgba"
        ood_reject_path = tmp / "ood-reject.rgba"
        ood_gate = tmp / "ood-gate.json"
        frame_gate = tmp / "frame-gate.json"
        gate_payload = json.loads(gate.read_text(encoding="utf-8"))
        ood_names = list(gate_payload["feature_names"])
        ood_count = len(ood_names)
        gate_payload["ood"] = {
            "kind": "mahalanobis",
            "feature_names": ood_names,
            "mean": [0.0] * ood_count,
            "scale": [1.0] * ood_count,
            "precision": [[1.0 if i == j else 0.0
                           for j in range(ood_count)]
                          for i in range(ood_count)],
            "frame_threshold": 0.0,
        }
        ood_gate.write_text(json.dumps(gate_payload))
        frame_gate.write_text(json.dumps({
            "name": "unit-frame",
            "feature_names": ["q0_mean", "q0_std", "q0_p10",
                              "q0_p50", "q0_p90", "q0_max"],
            "scaler_mean": [0, 0, 0, 0, 0, 0],
            "scaler_scale": [1, 1, 1, 1, 1, 1],
            "coef": [0, 0, 0, 0, 0, 0],
            "intercept": 0.0,
            "threshold": 0.6,
        }))

        run(common + ["--filter", "easu+rcas", "--sharpness", "4",
                      "--dump", str(easu_path)])
        run(common + ["--filter", "neural", "--model", str(model),
                      "--dump", str(neural_path)])
        out = run(common + ["--filter", "hybrid", "--motion-threshold", "0", "--tile-size", "128", "--model", str(model),
                            "--gate", str(gate), "--gate-min-score", "1.0",
                            "--tile-budget", "1.0", "--dump",
                            str(none_path)])
        if "0 neural frame(s)" not in out or "1 fallback(s)" not in out:
            print("FAIL: low-confidence fallback did not fall back")
            return 1
        out = run(common + ["--filter", "hybrid", "--motion-threshold", "0", "--tile-size", "128", "--model", str(model),
                            "--gate", str(gate), "--gate-min-score", "0",
                            "--tile-budget", "1.0", "--gate-smoothing", "1",
                            "--dump", str(all_path)])
        if "1 neural frame(s)" not in out or "60 tile(s) selected" not in out:
            print("FAIL: all-tile hybrid did not select 60 tiles")
            return 1
        out = run(common + ["--filter", "hybrid", "--motion-threshold", "0", "--tile-size", "128", "--model", str(model),
                            "--gate", str(gate), "--gate-min-score", "0",
                            "--tile-budget", "0.25", "--gate-smoothing", "1",
                            "--dump", str(quarter_path)])
        match = re.search(r"(\d+) tile\(s\) selected", out)
        if not match or match.group(1) != "15":
            print("FAIL: 25% budget did not select 15 tiles")
            return 1
        out = run(common + ["--filter", "hybrid", "--motion-threshold", "0", "--tile-size", "128", "--model", str(model),
                            "--gate", str(gate), "--gate-min-score", "0",
                            "--tile-budget", "1.0", "--gate-smoothing", "1",
                            "--frame-gate", str(frame_gate),
                            "--dump", str(frame_reject_path)])
        if "0 neural frame(s)" not in out or "1 fallback(s)" not in out:
            print("FAIL: frame gate rejection did not fall back")
            return 1
        out = run(common + ["--filter", "hybrid", "--motion-threshold", "0", "--tile-size", "128", "--model", str(model),
                            "--gate", str(gate), "--gate-min-score", "0",
                            "--tile-budget", "1.0", "--gate-smoothing", "1",
                            "--frame-gate", str(frame_gate),
                            "--frame-gate-threshold", "0.4",
                            "--dump", str(frame_accept_path)])
        if "1 neural frame(s)" not in out or "0 fallback(s)" not in out:
            print("FAIL: frame gate acceptance did not run neural")
            return 1
        out = run(common + ["--filter", "hybrid", "--motion-threshold", "0", "--tile-size", "128", "--model", str(model),
                            "--gate", str(ood_gate), "--gate-min-score", "0",
                            "--tile-budget", "1.0", "--gate-smoothing", "1",
                            "--dump", str(ood_reject_path)])
        if "0 neural frame(s)" not in out or "1 fallback(s)" not in out:
            print("FAIL: OOD gate rejection did not fall back")
            return 1

        def load(path):
            return np.fromfile(path, dtype=np.uint8).reshape(
                height, width, 4)[..., :3].astype(np.int16)

        easu = load(easu_path)
        neural = load(neural_path)
        none = load(none_path)
        all_tiles = load(all_path)
        quarter = load(quarter_path)
        frame_reject = load(frame_reject_path)
        frame_accept = load(frame_accept_path)
        ood_reject = load(ood_reject_path)

        ood_reject_diff = np.abs(ood_reject - easu)
        print("OOD-gate reject max diff vs EASU:", int(ood_reject_diff.max()))
        if ood_reject_diff.max() != 0:
            print("FAIL: OOD-gate rejection is not EASU")
            return 1

        frame_reject_diff = np.abs(frame_reject - easu)
        print("frame-gate reject max diff vs EASU:", int(frame_reject_diff.max()))
        if frame_reject_diff.max() != 0:
            print("FAIL: frame-gate rejection is not EASU")
            return 1
        frame_accept_diff = np.abs(frame_accept - neural)
        print("frame-gate accept vs neural: max",
              int(frame_accept_diff.max()))
        if frame_accept_diff.max() > 1:
            print("FAIL: frame-gate acceptance is not the hybrid/neural path")
            return 1

        fallback_diff = np.abs(none - easu)
        print("fallback max diff vs EASU:", int(fallback_diff.max()))
        if fallback_diff.max() != 0:
            print("FAIL: fallback output is not bit-exact EASU")
            return 1

        seam_diff = np.abs(all_tiles - neural)
        print("all-tiles vs full neural: max", int(seam_diff.max()),
              "mean", float(seam_diff.mean()))
        if seam_diff.max() > 1 or seam_diff.mean() > 0.05:
            print("FAIL: all-selected hybrid does not match full neural")
            return 1

        diff = np.abs(quarter - easu).max(axis=2)
        changed = diff > 0
        tiles = set()
        for ty in range((height + 255) // 256):
            for tx in range((width + 255) // 256):
                sub = changed[ty * 256:min((ty + 1) * 256, height),
                              tx * 256:min((tx + 1) * 256, width)]
                if sub.any():
                    tiles.add((tx, ty))
        print("25% budget changed tiles:", len(tiles),
              "changed pixels:", int(changed.sum()))
        if changed.sum() == 0 or len(tiles) > 15:
            print("FAIL: 25% budget changed pixels outside 15 tiles")
            return 1
        # Verify every tile not in the changed set is bit-exact EASU.
        for ty in range((height + 255) // 256):
            for tx in range((width + 255) // 256):
                if (tx, ty) in tiles:
                    continue
                sub = changed[ty * 256:min((ty + 1) * 256, height),
                              tx * 256:min((tx + 1) * 256, width)]
                if sub.any():
                    print("FAIL: change outside selected tile")
                    return 1
        print("PASS")
        return 0


if __name__ == "__main__":
    sys.exit(main())
