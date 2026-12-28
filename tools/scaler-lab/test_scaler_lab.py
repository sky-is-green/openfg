#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Unit tests for the scaler-lab metrics and resize helpers."""

import argparse
import json
import math
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
import scaler_lab  # noqa: E402


class MetricsTest(unittest.TestCase):
    def test_psnr_identical(self):
        image = np.zeros((8, 8, 3), dtype=np.float32)
        self.assertTrue(math.isinf(scaler_lab.psnr(image, image)))

    def test_psnr_known_mse(self):
        reference = np.zeros((8, 8, 3), dtype=np.float32)
        test = np.full((8, 8, 3), 0.1, dtype=np.float32)
        # MSE = 0.01, so PSNR = 20 dB.
        self.assertAlmostEqual(scaler_lab.psnr(reference, test), 20.0, places=5)

    def test_ssim_identical(self):
        rng = np.random.default_rng(7)
        image = rng.random((32, 32, 3), dtype=np.float32)
        self.assertAlmostEqual(scaler_lab.ssim(image, image), 1.0, places=5)

    def test_ssim_degrades(self):
        rng = np.random.default_rng(7)
        image = rng.random((32, 32, 3), dtype=np.float32)
        noisy = np.clip(image + 0.1 * rng.standard_normal(image.shape), 0, 1)
        self.assertLess(scaler_lab.ssim(image, noisy), 0.99)

    def test_resize_shape(self):
        image = np.zeros((16, 24, 3), dtype=np.float32)
        out = scaler_lab.resize(image, (48, 32), "lanczos")
        self.assertEqual(out.shape, (32, 48, 3))

    def test_resize_identity(self):
        image = np.full((8, 8, 3), 0.25, dtype=np.float32)
        out = scaler_lab.resize(image, (8, 8), "lanczos")
        np.testing.assert_allclose(out, image, atol=1e-6)

    def test_summarize(self):
        rows = [
            {"game": "a", "split": "test", "psnr": "30.0", "ssim": "0.9",
             "lpips": "0.1"},
            {"game": "a", "split": "test", "psnr": "20.0", "ssim": "0.7",
             "lpips": "0.3"},
            {"game": "b", "split": "test", "psnr": "inf", "ssim": "1.0",
             "lpips": ""},
        ]
        summary = scaler_lab.summarize(rows)
        self.assertEqual(len(summary), 2)
        first = summary[0]
        self.assertEqual(first["game"], "a")
        self.assertEqual(first["pairs"], 2)
        self.assertAlmostEqual(float(first["psnr"]), 25.0)
        self.assertAlmostEqual(float(first["ssim"]), 0.8)
        self.assertAlmostEqual(float(first["lpips"]), 0.2)

    def test_manifest_pairs(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "high").mkdir()
            (root / "low").mkdir()
            Image.new("RGB", (16, 16), (200, 20, 20)).save(root / "high" / "a.png")
            Image.new("RGB", (8, 8), (20, 200, 20)).save(root / "low" / "a.png")
            (root / "dataset.json").write_text(json.dumps({
                "scale": 2,
                "items": [{
                    "name": "game/scene/0001",
                    "game": "game",
                    "scene": "scene",
                    "split": "test",
                    "low": "low/a.png",
                    "high": "high/a.png",
                }],
            }), encoding="utf-8")
            args = argparse.Namespace(
                manifest=root / "dataset.json", split="test", limit=0)
            pairs = scaler_lab.manifest_pairs(args)
            self.assertEqual(len(pairs), 1)
            self.assertEqual(pairs[0]["game"], "game")
            self.assertEqual(pairs[0]["split"], "test")
            self.assertAlmostEqual(pairs[0]["scale"], 2.0)


class ResidualModelTest(unittest.TestCase):
    def test_zero_initialized_residual_output(self):
        import torch
        from model import build_residual_model

        for scale in (2, 3, 4):
            model = build_residual_model(
                scale=scale, channels=8, blocks=1).eval()
            low = torch.rand(1, 3, 12, 16)
            easu_low = torch.rand(1, 3, 12, 16)
            with torch.no_grad():
                residual = model(low, easu_low)
            self.assertEqual(tuple(residual.shape),
                             (1, 3, 12 * scale, 16 * scale))
            self.assertEqual(float(residual.abs().max()), 0.0)
            self.assertEqual(model.config()["kind"], "easu_residual")
            self.assertEqual(model.config()["scale"], scale)

    def test_low_only_residual_model_config(self):
        import torch
        from model import build_configured_model

        model = build_configured_model({
            "kind": "residual", "scale": 2, "channels": 8, "blocks": 1,
        }).eval()
        with torch.no_grad():
            residual = model(torch.rand(1, 3, 10, 12))
        self.assertEqual(tuple(residual.shape), (1, 3, 20, 24))
        self.assertEqual(float(residual.abs().max()), 0.0)
        self.assertEqual(model.config()["kind"], "residual")

    def test_residual_tiling_matches_full_pass(self):
        import torch
        from model import build_residual_model

        torch.manual_seed(3)
        model = build_residual_model(scale=2, channels=8, blocks=1).eval()
        with torch.no_grad():
            model.tail.weight.normal_(0.0, 0.02)
        low = np.random.default_rng(1).random(
            (48, 56, 3), dtype=np.float32)
        easu = np.random.default_rng(2).random(
            (96, 112, 3), dtype=np.float32)
        full = scaler_lab.neural_upscale(model, low, 2, easu=easu)
        tiled = scaler_lab.neural_upscale(
            model, low, 2, tile=40, halo=4, easu=easu)
        self.assertEqual(full.shape, (96, 112, 3))
        self.assertLess(float(np.abs(full - tiled).max()), 2e-5)


class SyntheticGeneratorTest(unittest.TestCase):
    def test_new_scene_layout_and_masks(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            subprocess.run([
                sys.executable,
                str(Path(__file__).resolve().parent / "gen_synthetic.py"),
                "--out", str(root), "--frames", "1", "--high", "640x360",
                "--scenes", "text,blocks,ghost",
            ], check=True, capture_output=True, text=True)
            manifest = json.loads((root / "dataset.json").read_text(
                encoding="utf-8"))
            items = {item["scene"]: item for item in manifest["items"]}
            self.assertEqual(set(items), {"text", "blocks", "ghost"})
            self.assertEqual(manifest["scale"], 2)
            high = Image.open(root / items["text"]["high"])
            low = Image.open(root / items["text"]["low"])
            self.assertEqual(high.size, (640, 360))
            self.assertEqual(low.size, (320, 180))
            self.assertIn("ui_mask", items["text"])
            self.assertIn("ui_mask", items["ghost"])
            self.assertNotIn("ui_mask", items["blocks"])
            mask = Image.open(root / items["text"]["ui_mask"]).convert("L")
            self.assertEqual(mask.size, (640, 360))
            self.assertIsNotNone(mask.getbbox())

    def test_stylized_scenes(self):
        scenes = ("stylized_meadow", "stylized_rocks", "stylized_forest",
                  "stylized_dusk", "stylized_town", "stylized_foliage",
                  "stylized_hud")
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            subprocess.run([
                sys.executable,
                str(Path(__file__).resolve().parent / "gen_synthetic.py"),
                "--out", str(root), "--frames", "1", "--high", "320x180",
                "--scenes", ",".join(scenes),
            ], check=True, capture_output=True, text=True)
            manifest = json.loads((root / "dataset.json").read_text(
                encoding="utf-8"))
            items = {item["scene"]: item for item in manifest["items"]}
            self.assertEqual(set(items), set(scenes))
            for scene in scenes:
                high = Image.open(root / items[scene]["high"])
                low = Image.open(root / items[scene]["low"])
                self.assertEqual(high.size, (320, 180))
                self.assertEqual(low.size, (160, 90))
                pixels = np.asarray(high.convert("RGB"), dtype=np.float32)
                self.assertGreater(float(pixels.std()), 5.0)
            self.assertIn("ui_mask", items["stylized_hud"])
            self.assertNotIn("ui_mask", items["stylized_meadow"])

    def test_ui_and_thin_scenes(self):
        scenes = ("ui_dark", "ui_light", "thin_motion", "hard_ui_dark",
                  "hard_ui_neon")
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            subprocess.run([
                sys.executable,
                str(Path(__file__).resolve().parent / "gen_synthetic.py"),
                "--out", str(root), "--frames", "1", "--high", "320x180",
                "--scenes", ",".join(scenes),
            ], check=True, capture_output=True, text=True)
            manifest = json.loads((root / "dataset.json").read_text(
                encoding="utf-8"))
            items = {item["scene"]: item for item in manifest["items"]}
            self.assertEqual(set(items), set(scenes))
            for scene in scenes:
                high = Image.open(root / items[scene]["high"])
                self.assertEqual(high.size, (320, 180))
                pixels = np.asarray(high.convert("RGB"), dtype=np.float32)
                self.assertGreater(float(pixels.std()), 5.0)
            self.assertIn("ui_mask", items["ui_dark"])
            self.assertIn("ui_mask", items["ui_light"])
            self.assertIn("ui_mask", items["hard_ui_dark"])
            self.assertIn("ui_mask", items["hard_ui_neon"])
            self.assertNotIn("ui_mask", items["thin_motion"])


class ScalePipelineTest(unittest.TestCase):
    def test_synthetic_v5_scale3_and_4(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for scale, high in ((3, "480x270"), (4, "640x360")):
                out = root / f"s{scale}"
                subprocess.run([
                    sys.executable,
                    str(Path(__file__).resolve().parent / "gen_synthetic.py"),
                    "--out", str(out), "--suite", "v5",
                    "--scenes", "meadow_dawn,val_alpine_lake,test_hud_combat",
                    "--frames", "1", "--high", high, "--scale", str(scale),
                    "--seed", "7",
                ], check=True, capture_output=True, text=True)
                manifest = json.loads(
                    (out / "dataset.json").read_text(encoding="utf-8"))
                self.assertEqual(manifest["scale"], scale)
                self.assertEqual(len(manifest["items"]), 3)
                splits = {item["scene"]: item["split"]
                          for item in manifest["items"]}
                self.assertEqual(splits["meadow_dawn"], "train")
                self.assertEqual(splits["val_alpine_lake"], "val")
                self.assertEqual(splits["test_hud_combat"], "test")
                for item in manifest["items"]:
                    with Image.open(out / item["high"]) as high_img:
                        hw, hh = high_img.size
                    with Image.open(out / item["low"]) as low_img:
                        lw, lh = low_img.size
                    self.assertEqual((hw, hh), (lw * scale, lh * scale))
                    self.assertEqual((hw, hh), tuple(
                        int(v) for v in manifest["high"].split("x")))
                    self.assertIn("low_method", item)
                    self.assertIn("degrade", item)
                    if "ui_mask" in item:
                        with Image.open(out / item["ui_mask"]) as mask:
                            self.assertEqual(mask.size, (hw, hh))

    def test_gate_feature_scales(self):
        import gate_common
        image = np.random.default_rng(1).random(
            (24, 32, 3), dtype=np.float32)
        for scale in (2, 3, 4):
            up = gate_common.bicubic_scale(image, scale)
            self.assertEqual(up.shape, (24 * scale, 32 * scale, 3))
            down = gate_common.box_downsample(up, scale)
            self.assertEqual(down.shape, image.shape)

    def test_model_contract_v6_package(self):
        package = (Path(__file__).resolve().parents[3] /
                   "openfg-models" / "spatial-2x-v6-residual-synthetic")
        if not package.is_dir():
            self.skipTest("v6 local package mirror not present")
        result = subprocess.run([
            sys.executable,
            str(Path(__file__).resolve().parents[1] / "model-contract.py"),
            str(package), "--require-expected",
        ], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
