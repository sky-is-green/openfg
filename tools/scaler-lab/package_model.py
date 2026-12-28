#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Package a trained scaler checkpoint as a public model package.

The package layout follows docs/MODEL-CONTRACT.md:

    package/
      config.json
      model.onnx
      model.onnx.data          (when exported externally)
      model.ofg                (Vulkan backend weights)
      test-vector/
        input.npy output.npy expected.json
        low.png high.png expected.png
      provenance.json
      model-card.md            (written by the caller or a follow-up step)

No game captures or game-trained checkpoints are used here; pass a
synthetic-only checkpoint and a synthetic test item.

Example:

    python3 tools/scaler-lab/package_model.py \
      --checkpoint ../openfg-runs/spatial-2x-v2-synthetic/best.pt \
      --manifest ../openfg-datasets/synthetic-v2-720p/dataset.json \
      --item synthetic/blocks/0000 \
      --out ../openfg-models/spatial-2x-v2-synthetic \
      --name openfg-spatial-2x-v2-synthetic --version 0.2.0-synthetic-v2
"""

import argparse
import hashlib
import json
import shutil
import subprocess
import sys
from pathlib import Path

import numpy as np
import torch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import gate_common  # noqa: E402
import scaler_lab  # noqa: E402
from export_onnx import main as export_onnx_main  # noqa: E402
from model import RESIDUAL_MIN, ClampedScaler, build_configured_model  # noqa: E402


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def save_rgb(path, image):
    from PIL import Image
    data = np.rint(np.clip(image, 0.0, 1.0) * 255.0).astype(np.uint8)
    Image.fromarray(data, mode="RGB").save(path)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--checkpoint", type=Path, required=True)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--item", required=True,
                        help="Manifest item name for the fixed test vector")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--name", required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument("--license", default="MIT")
    parser.add_argument("--data-statement", required=True)
    parser.add_argument("--training-note", default="")
    parser.add_argument("--scaler-gpu", type=Path,
                        help="scaler-gpu binary used to build EASU test vectors "
                             "for residual models")
    parser.add_argument("--gate-json", type=Path,
                        help="Optional portable gate JSON to bundle")
    parser.add_argument("--gate-metrics", type=Path,
                        help="Optional gate metrics JSON to bundle")
    parser.add_argument("--gate-config", type=Path,
                        help="Optional gate training config JSON to bundle")
    args = parser.parse_args()

    base, manifest = scaler_lab.load_manifest(args.manifest)
    item = next((entry for entry in manifest["items"]
                 if entry["name"] == args.item), None)
    if item is None:
        raise SystemExit(f"test item not found: {args.item}")

    payload = torch.load(
        args.checkpoint, map_location="cpu", weights_only=False)
    config = payload.get("config", {})
    model_config = config.get("model")
    if not model_config:
        raise SystemExit("checkpoint has no config.model")
    scale = int(model_config.get("scale", 0))
    if scale not in (2, 3, 4):
        raise SystemExit("checkpoint must contain a 2x/3x/4x model config")
    kind = model_config.get("kind", "spatial")
    if kind not in ("spatial", "residual", "easu_residual"):
        raise SystemExit(f"unsupported model kind {kind!r}")
    residual = kind in ("residual", "easu_residual")
    model = build_configured_model(model_config)
    model.load_state_dict(payload["model"])
    model.eval()
    clamped = None if residual else ClampedScaler(model).eval()

    out = args.out
    out.mkdir(parents=True, exist_ok=True)
    onnx_path = out / "model.onnx"

    # Export through the shared exporter so clamp/opset/external data match.
    argv = ["export_onnx.py", "--checkpoint", str(args.checkpoint),
            "--out", str(onnx_path)]
    old_argv = sys.argv
    sys.argv = argv
    try:
        export_onnx_main()
    finally:
        sys.argv = old_argv

    low = scaler_lab.load_image(base / item["low"])
    high = scaler_lab.load_image(base / item["high"])
    if high.shape[:2] != (low.shape[0] * scale, low.shape[1] * scale):
        raise SystemExit(f"test item does not match {scale}x")
    tensor = torch.from_numpy(np.ascontiguousarray(low)).permute(
        2, 0, 1).unsqueeze(0).float()
    easu = None
    residual_out = None
    if residual:
        tool = gate_common.find_scaler_gpu(args.scaler_gpu)
        if tool is None:
            raise SystemExit(
                "residual model packaging needs scaler-gpu; pass "
                "--scaler-gpu build/scaler-gpu")
        easu = gate_common.run_easu(low, tool, 4.0, scale=scale)
        easu_low_tensor = None
        if kind == "easu_residual":
            eh, ew = easu.shape[:2]
            if eh % scale or ew % scale:
                raise SystemExit(
                    f"EASU output {ew}x{eh} is not divisible by {scale}")
            easu_low = easu[:eh, :ew].reshape(
                eh // scale, scale, ew // scale, scale, 3).mean(axis=(1, 3))
            easu_low_tensor = torch.from_numpy(np.ascontiguousarray(
                easu_low)).permute(2, 0, 1).unsqueeze(0).float()
        with torch.inference_mode():
            if kind == "easu_residual":
                residual_out = model(tensor, easu_low_tensor)[0].permute(
                    1, 2, 0).numpy().astype(np.float32)
            else:
                residual_out = model(tensor)[0].permute(
                    1, 2, 0).numpy().astype(np.float32)
        residual_out = np.maximum(residual_out, RESIDUAL_MIN)
        output = np.clip(easu + residual_out, 0.0, 1.0).astype(np.float32)
    else:
        with torch.inference_mode():
            output = clamped(tensor).clamp(0.0, 1.0)[0].permute(
                1, 2, 0).numpy().astype(np.float32)

    vector = out / "test-vector"
    vector.mkdir(parents=True, exist_ok=True)
    input_npy = vector / "input.npy"
    output_npy = vector / "output.npy"
    np.save(input_npy, tensor.numpy().astype(np.float32))
    np.save(output_npy, output.transpose(2, 0, 1)[None].astype(np.float32))
    save_rgb(vector / "low.png", low)
    save_rgb(vector / "high.png", high)
    save_rgb(vector / "expected.png", output)
    expected = {
        "name": args.name,
        "version": args.version,
        "scale": scale,
        "item": item["name"],
        "input": {"file": "input.npy", "layout": "NCHW",
                  "shape": list(tensor.shape),
                  "sha256": sha256(input_npy)},
        "output": {"file": "output.npy", "layout": "NCHW",
                   "shape": [1, 3, high.shape[0], high.shape[1]],
                   "sha256": sha256(output_npy)},
        "reference": {"file": "high.png",
                      "note": "ground-truth high-resolution frame"},
        "expected": {"file": "expected.png",
                     "note": "clamped model output, 8-bit preview"},
        "tolerance": {"atol": 2e-3},
        "data_statement": args.data_statement,
    }
    vector_files = ["input.npy", "output.npy", "expected.json"]
    if residual:
        easu_npy = vector / "easu.npy"
        residual_npy = vector / "residual.npy"
        np.save(easu_npy, easu.transpose(2, 0, 1)[None].astype(np.float32))
        np.save(residual_npy,
                residual_out.transpose(2, 0, 1)[None].astype(np.float32))
        expected["kind"] = "residual"
        expected["composite"] = "clamp(easu + residual, 0, 1)"
        expected["easu"] = {"file": "easu.npy", "layout": "NCHW",
                           "shape": [1, 3, high.shape[0], high.shape[1]],
                           "note": "EASU+RCAS4 baseline for the low input",
                           "sha256": sha256(easu_npy)}
        expected["residual"] = {"file": "residual.npy", "layout": "NCHW",
                               "shape": [1, 3, high.shape[0], high.shape[1]],
                               "note": "raw model residual (ONNX output)",
                               "sha256": sha256(residual_npy)}
        if kind == "easu_residual":
            easu_low_npy = vector / "easu_low.npy"
            np.save(easu_low_npy, easu_low_tensor.numpy().astype(np.float32))
            expected["easu_low"] = {
                "file": "easu_low.npy", "layout": "NCHW",
                "shape": [1, 3, low.shape[0], low.shape[1]],
                "note": f"{scale}x {scale} box-downsampled EASU baseline "
                        "matching ONNX input",
                "sha256": sha256(easu_low_npy)}
            vector_files.append("easu_low.npy")
        expected["expected"]["note"] = (
            "clamp(easu + residual) preview, 8-bit")
        vector_files += ["easu.npy", "residual.npy"]
    (vector / "expected.json").write_text(
        json.dumps(expected, indent=2) + "\n", encoding="utf-8")
    if residual:
        vector_readme = (
            "# Fixed test vector\n\n"
            "- `input.npy`: NCHW float32 low input for the model.\n"
            "- `easu.npy`: NCHW float32 EASU+RCAS baseline for `input.npy`.\n"
            f"- `easu_low.npy`: NCHW float32 {scale}x{scale} box-downsampled "
            "EASU baseline for 6-channel models (when present).\n"
            "- `residual.npy`: NCHW float32 raw model output (ONNX).\n"
            "- `output.npy`: expected NCHW float32 final output "
            "`clamp(easu + residual)`.\n"
            "- `low.png`, `high.png`, `expected.png`: 8-bit previews.\n"
            "- `expected.json`: hashes, shapes and the data statement.\n\n"
            "The vector is synthetic and public-clean; verify the runtime "
            "against `output.npy` within atol 2e-3 and ONNX against "
            "`residual.npy`.\n")
    else:
        vector_readme = (
            "# Fixed test vector\n\n"
            "- `input.npy`: NCHW float32 low input for the model.\n"
            "- `output.npy`: expected NCHW float32 clamped model output.\n"
            "- `low.png`, `high.png`, `expected.png`: 8-bit previews.\n"
            "- `expected.json`: hashes, shapes and the data statement.\n\n"
            "The vector is synthetic and public-clean; verify a runtime against "
            "`output.npy` within atol 2e-3.\n")
    (vector / "README.md").write_text(vector_readme, encoding="utf-8")

    data = config.get("model", {})
    training_config = dict(config)
    for key in ("manifest", "easu_root"):
        if training_config.get(key):
            training_config[key] = Path(training_config[key]).name
    for key in ("init", "resume"):
        if training_config.get(key):
            training_config[key] = Path(training_config[key]).name
    architecture = {
        "kind": kind,
        "scale": scale,
        "channels": int(data.get("channels", 0)),
        "blocks": int(data.get("blocks", 0)),
        "parameters": int(sum(p.numel() for p in model.parameters())),
        "pixel_shuffle": True,
        "fully_convolutional": True,
        **({"residual_min": RESIDUAL_MIN} if residual else {}),
    }
    data_path = Path(str(onnx_path) + ".data")
    model_config_json = {
        "name": args.name,
        "version": args.version,
        "status": "synthetic/permissive-only public candidate",
        "license": args.license,
        "scale": scale,
        "color_space": "srgb",
        "hdr": False,
        "architecture": architecture,
        "input": {
            "name": "low", "layout": "NCHW", "dtype": "float32",
            "color_space": "sRGB", "range": [0.0, 1.0], "channels": 3,
            "dynamic_batch": True, "dynamic_height": True,
            "dynamic_width": True,
        },
        "output": ({
            "name": "residual", "layout": "NCHW", "dtype": "float32",
            "color_space": "sRGB", "range": [-1.0, 1.0], "channels": 3,
            "scale": scale, "dynamic_batch": True, "dynamic_height": True,
            "dynamic_width": True, "clamp": False, "anchor": "easu",
            "residual_min": RESIDUAL_MIN,
        } if residual else {
            "name": "high", "layout": "NCHW", "dtype": "float32",
            "color_space": "sRGB", "range": [0.0, 1.0], "channels": 3,
            "scale": scale, "dynamic_batch": True, "dynamic_height": True,
            "dynamic_width": True, "clamp": True,
        }),
        "onnx": {
            "opset": 17, "file": "model.onnx",
            "external_data": data_path.name if data_path.is_file() else None,
            "sha256": sha256(onnx_path),
            "external_data_sha256": (sha256(data_path)
                                     if data_path.is_file() else None),
            "output_clamp": not residual,
            "residual_output": residual,
        },
        "ofg": {
            "file": "model.ofg",
            "sha256": "",
            "format": ("OFGNEUR1 v2 residual over EASU "
                       f"({6 if kind == 'easu_residual' else 3} input channels, "
                       f"{scale}x)"
                       if residual else f"OFGNEUR1 v1 ({scale}x)"),
        },
        "tiling": {
            "safe": True, "halo_lowres": 16,
            "halo_highres": 16 * scale,
            "note": "Fully convolutional 3x3 network; selected tiles use "
                    "the full-frame receptive field in the runtime hybrid.",
        },
        "training": {
            "manifest": Path(args.manifest).name,
            "config": training_config,
            "note": args.training_note,
        },
        "data": {
            "kind": "deterministic procedurally generated synthetic scenes",
            "statement": args.data_statement,
            "game_assets": False,
            "captures_redistributed": False,
        },
        "test_vector": "test-vector/expected.json",
        "fallback": ("EASU/RCAS; HDR/10-bit and mismatched scales stay on "
                     "EASU/RCAS"),
    }
    (out / "config.json").write_text(
        json.dumps(model_config_json, indent=2) + "\n", encoding="utf-8")

    # Build the Vulkan weight file from the exported package.
    subprocess.run([sys.executable, str(Path(__file__).resolve().parents[1]
                                       / "model-ofg.py"), str(out)],
                   check=True)
    model_config_json["ofg"]["sha256"] = sha256(out / "model.ofg")
    extra_files = []
    if args.gate_json:
        gate_name = args.gate_json.name
        shutil.copy2(args.gate_json, out / gate_name)
        extra_files.append(gate_name)
        gate = json.loads(args.gate_json.read_text(encoding="utf-8"))
        gate_info = {
            "file": gate_name,
            "sha256": sha256(out / gate_name),
            "features": len(gate.get("feature_names", [])),
            "license": args.license,
            "note": "synthetic-only tile gate; no OOD/frame abstention bundled",
        }
        if "min_score" in gate:
            gate_info["min_score"] = gate["min_score"]
        for key, path in (("metrics", args.gate_metrics),
                          ("training", args.gate_config)):
            if not path:
                continue
            copied = out / path.name
            shutil.copy2(path, copied)
            extra_files.append(path.name)
            gate_info[key] = path.name
        model_config_json["gate"] = gate_info
    (out / "config.json").write_text(
        json.dumps(model_config_json, indent=2) + "\n", encoding="utf-8")

    files = ["model.onnx", "model.ofg", "config.json"]
    if data_path.is_file():
        files.append("model.onnx.data")
    files += extra_files
    split_counts = {}
    for entry in manifest["items"]:
        split = entry.get("split", "")
        split_counts[split] = split_counts.get(split, 0) + 1
    scene_families = sorted({entry.get("scene", "") for entry in
                             manifest["items"]})
    provenance = {
        "generator": str(Path(__file__).resolve().relative_to(
            Path(__file__).resolve().parents[2])),
        "checkpoint": args.checkpoint.name,
        "checkpoint_sha256": sha256(args.checkpoint),
        "manifest": Path(args.manifest).name,
        "manifest_sha256": sha256(args.manifest),
        "dataset": {
            "name": manifest.get("name", ""),
            "suite": manifest.get("suite", ""),
            "scale": scale,
            "high": manifest.get("high", ""),
            "low": manifest.get("low", ""),
            "seed": manifest.get("seed"),
            "frames_per_scene": manifest.get("frames_per_scene"),
            "scene_families": len(scene_families),
            "split_counts": split_counts,
            "license": manifest.get("license", ""),
            "generator": manifest.get("generator", ""),
        },
        "test_item": item["name"],
        "data_statement": args.data_statement,
        "license": args.license,
        "files": {name: sha256(out / name) for name in files},
        "test_vector": {
            name: sha256(vector / name)
            for name in vector_files
        },
    }
    (out / "provenance.json").write_text(
        json.dumps(provenance, indent=2) + "\n", encoding="utf-8")
    print(f"packaged {out}")
    print(json.dumps(provenance["files"], indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
