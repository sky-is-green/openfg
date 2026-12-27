#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Local GPU parity check for the fixed gate feature vector.

Skips (exit 77) when the game-derived fixed vector or the build is absent, so
it is safe in CI without local artifacts. It checks:

- Vulkan feature max abs error <= 0.002 against expected.json;
- C++ portable gate score delta <= 0.01 against expected.json.
"""

import argparse
import csv
import json
import subprocess
import sys
import tempfile
from pathlib import Path

FEATURE_TOLERANCE = 0.002
SCORE_TOLERANCE = 0.01


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path,
                        default=Path(__file__).resolve().parents[1])
    parser.add_argument("--models", type=Path)
    parser.add_argument("--binary", type=Path)
    args = parser.parse_args()

    root = args.root.resolve()
    models = (args.models or root.parent / "openfg-models").resolve()
    vector = models / "gate-v1/test-vector"
    gate = models / "gate-v1/gate-q0.json"
    binary = args.binary or root / "build/openfg-gate-test"
    required = [vector / "low.rgba", vector / "easu.rgba",
                vector / "expected.json", gate, binary]
    missing = [str(path) for path in required if not path.exists()]
    if missing:
        print("skip: local gate vector or binary missing: " +
              ", ".join(missing))
        return 77

    expected = json.loads((vector / "expected.json").read_text(
        encoding="utf-8"))
    with tempfile.TemporaryDirectory(prefix="openfg-gate-vector-") as tmp:
        out = Path(tmp) / "gate.csv"
        result = subprocess.run([
            str(binary),
            "--low", str(vector / "low.rgba"),
            "--easu", str(vector / "easu.rgba"),
            "--width", "128", "--height", "128",
            "--out-width", "256", "--out-height", "256",
            "--tile", "128", "--repeat", "5",
            "--gate", str(gate), "--out", str(out),
        ], capture_output=True, text=True)
        print(result.stdout.strip())
        if result.returncode != 0:
            print(result.stderr, file=sys.stderr)
            return 1
        rows = list(csv.DictReader(out.open(newline="", encoding="utf-8")))
        if len(rows) != 1:
            print(f"FAIL: expected 1 tile, got {len(rows)}")
            return 1
        row = rows[0]
        names = expected["feature_names"]
        values = [float(row[name]) for name in names]
        reference = expected["features"]
        max_error = max(abs(a - b) for a, b in zip(values, reference))
        score = float(row["gate"])
        expected_score = expected["gate_scores"]["gate-q0"]
        delta = abs(score - expected_score)
        print(f"features max abs error {max_error:.8f}")
        print(f"gate-q0 score {score:.8f} vs {expected_score:.8f} "
              f"(delta {delta:.8f})")
        ok = (max_error <= FEATURE_TOLERANCE and
              delta <= SCORE_TOLERANCE)
        print("PASS" if ok else "FAIL")
        return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
