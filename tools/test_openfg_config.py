#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests for GUI config scaler/neural fields and scaler launch helpers."""

import json
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "gui"))

import openfg_config  # noqa: E402
import openfg_scaler  # noqa: E402
import openfg_shared  # noqa: E402


class ConfigScalerTest(unittest.TestCase):
    def test_defaults_opt_out_of_neural(self):
        config = openfg_config.default_config()
        self.assertEqual(config["scaler_backend"], "auto")
        self.assertFalse(config["scaler_neural_enabled"])
        self.assertEqual(config["scaler_filter"], "easu+rcas")
        self.assertEqual(config["scaler_preset"], "balanced")
        self.assertEqual(config["scaler_tile_size"], 16)
        self.assertAlmostEqual(config["scaler_sharpness"], 4.0)
        self.assertAlmostEqual(config["scaler_detail_gain"], 1.0)
        self.assertAlmostEqual(config["scaler_max_neural_area"], 0.06)

    def test_load_and_save_scaler_roundtrip(self):
        text = """[openfg]
enabled = true

[scaler]
backend = "gamescope"
neural_enabled = true
filter = "hybrid"
preset = "quality"
tile_size = 24
sharpness = 2.5
detail_gain = 1.25
neural_sharpen = 0.5
flicker_weight = 8.0
max_neural_area = 0.08
model = "/models/2x/model.ofg"
gate = "/models/2x/gate-synthetic-q0.json"
"""
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "conf.toml"
            path.write_text(text, encoding="utf-8")
            config = openfg_config.load_config(path)
            self.assertEqual(config["scaler_backend"], "gamescope")
            self.assertTrue(config["scaler_neural_enabled"])
            self.assertEqual(config["scaler_filter"], "hybrid")
            self.assertEqual(config["scaler_preset"], "quality")
            self.assertEqual(config["scaler_tile_size"], 24)
            self.assertEqual(config["scaler_sharpness"], 2.5)
            self.assertEqual(config["scaler_detail_gain"], 1.25)
            self.assertEqual(config["scaler_neural_sharpen"], 0.5)
            self.assertEqual(config["scaler_flicker_weight"], 8.0)
            self.assertEqual(config["scaler_max_neural_area"], 0.08)
            self.assertEqual(config["scaler_model"], "/models/2x/model.ofg")
            self.assertEqual(config["scaler_gate"],
                             "/models/2x/gate-synthetic-q0.json")

            other = Path(temp) / "copy.toml"
            openfg_config.save_config_to(other, config)
            import tomllib
            saved = tomllib.loads(other.read_text(encoding="utf-8"))
            scaler = saved["scaler"]
            self.assertEqual(scaler["backend"], "gamescope")
            self.assertTrue(scaler["neural_enabled"])
            self.assertEqual(scaler["filter"], "hybrid")
            self.assertEqual(scaler["preset"], "quality")
            self.assertEqual(scaler["tile_size"], 24)
            self.assertEqual(scaler["sharpness"], 2.5)
            self.assertEqual(scaler["detail_gain"], 1.25)
            self.assertEqual(scaler["neural_sharpen"], 0.5)
            self.assertEqual(scaler["flicker_weight"], 8.0)
            self.assertEqual(scaler["max_neural_area"], 0.08)
            self.assertEqual(scaler["model"], "/models/2x/model.ofg")
            self.assertEqual(scaler["gate"],
                             "/models/2x/gate-synthetic-q0.json")
            # Saving through the GUI config helper must not drop scaler keys.
            reloaded = openfg_config.load_config(other)
            self.assertEqual(reloaded["scaler_model"], "/models/2x/model.ofg")

    def test_legacy_config_without_opt_in_stays_baseline(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "conf.toml"
            path.write_text(
                "[scaler]\nfilter = \"hybrid\"\nmodel = \"/x/model.ofg\"\n"
                "gate = \"/x/gate.json\"\n", encoding="utf-8")
            config = openfg_config.load_config(path)
            self.assertFalse(config["scaler_neural_enabled"])
            self.assertEqual(config["scaler_filter"], "hybrid")


class ModelDiscoveryTest(unittest.TestCase):
    def test_discovers_packages_and_gate_scale(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            package = root / "openfg-spatial-3x"
            package.mkdir()
            (package / "model.ofg").write_bytes(b"model")
            (package / "gate-synthetic-q0.json").write_text(
                json.dumps({"scale": 3}), encoding="utf-8")
            second = root / "no-gate"
            second.mkdir()
            (second / "model.ofg").write_bytes(b"model")
            with mock.patch.dict(os.environ,
                                 {"OPENFG_MODELS_DIR": str(root)}):
                self.assertEqual(openfg_shared.models_dir(), root)
                packages = openfg_shared.discover_model_packages()
                self.assertEqual(len(packages), 1)
                self.assertEqual(packages[0]["name"], package.name)
                self.assertEqual(packages[0]["scale"], 3)
                self.assertEqual(packages[0]["gate"].name,
                                 "gate-synthetic-q0.json")


class PluginAndImportTest(unittest.TestCase):
    def test_plugin_discovery_import_and_removal(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            source = root / "source-folder"
            source.mkdir()
            (source / "libdemo.so").write_bytes(b"plugin")
            (source / "openfg-plugin.json").write_text(json.dumps({
                "format": "openfg-plugin",
                "manifest_version": 1,
                "id": "demo.upscaler",
                "name": "Demo upscaler",
                "plugin_version": "1.0.0",
                "kind": "upscaler",
                "abi": 1,
                "license": "MIT",
                "scale": 2,
                "hdr": False,
                "library": "libdemo.so",
            }), encoding="utf-8")
            plugins_root = root / "plugins"
            with mock.patch.dict(os.environ,
                                 {"OPENFG_PLUGINS_DIR": str(plugins_root)}):
                self.assertEqual(openfg_shared.discover_plugins("upscaler"),
                                 [])
                info = openfg_shared.import_plugin(source)
                self.assertEqual(info["id"], "demo.upscaler")
                self.assertEqual(info["scale"], 2)
                self.assertEqual(info["library"].name, "libdemo.so")
                self.assertEqual(
                    info["directory"],
                    plugins_root / "upscalers" / "demo.upscaler")
                listed = openfg_shared.discover_plugins("upscaler")
                self.assertEqual([item["id"] for item in listed],
                                 ["demo.upscaler"])
                with self.assertRaises(FileExistsError):
                    openfg_shared.import_plugin(source)
                replaced = openfg_shared.import_plugin(source, overwrite=True)
                self.assertEqual(replaced["id"], "demo.upscaler")
                openfg_shared.remove_plugin("demo.upscaler", "upscaler")
                self.assertEqual(openfg_shared.discover_plugins("upscaler"),
                                 [])

    def test_plugin_manifest_rejects_escaping_library(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            plugin = root / "bad.upscaler"
            plugin.mkdir()
            (root / "outside.so").write_bytes(b"x")
            (plugin / "openfg-plugin.json").write_text(json.dumps({
                "format": "openfg-plugin",
                "manifest_version": 1,
                "id": "bad.upscaler",
                "name": "Bad",
                "kind": "upscaler",
                "abi": 1,
                "library": "../outside.so",
            }), encoding="utf-8")
            with self.assertRaises(ValueError):
                openfg_shared.inspect_plugin_dir(plugin)

    def test_model_package_import(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            source = root / "source-model"
            source.mkdir()
            (source / "model.ofg").write_bytes(b"weights")
            (source / "gate-synthetic-q0.json").write_text(
                json.dumps({"scale": 2}), encoding="utf-8")
            (source / "config.json").write_text(
                json.dumps({"name": "demo-model", "scale": 2}),
                encoding="utf-8")
            models_root = root / "models"
            with mock.patch.dict(os.environ,
                                 {"OPENFG_MODELS_DIR": str(models_root)}):
                package = openfg_shared.import_model_package(source)
                self.assertTrue((package["directory"] / "model.ofg").is_file())
                listed = openfg_shared.discover_model_packages()
                self.assertEqual(len(listed), 1)
                self.assertEqual(listed[0]["scale"], 2)
                with self.assertRaises(FileExistsError):
                    openfg_shared.import_model_package(source)


class LiveGateControlTest(unittest.TestCase):
    def test_attach_pid_writes_gate_and_multiplier_overrides(self):
        import openfg_games
        with tempfile.TemporaryDirectory() as temp:
            env = {
                "XDG_STATE_HOME": temp,
                "OPENFG_CONTROL": "",
            }
            with mock.patch.dict(os.environ, env):
                os.environ.pop("OPENFG_CONTROL", None)
                ok, snapshot = openfg_games.attach_pid(5555, {
                    "multiplier": 3,
                    "fill_fps": 0,
                    "target_fps": 0,
                    "max_presented_fps": 0,
                })
                self.assertTrue(ok)
                self.assertIsNone(snapshot)
                state = openfg_shared.read_control()
                self.assertEqual(state["pid"], 5555)
                self.assertTrue(state["attached"])
                self.assertEqual(state["multiplier"], 3)
                self.assertEqual(state["fill_fps"], 0)
                self.assertEqual(state["target_fps"], 0)
                self.assertEqual(state["max_presented_fps"], 0)


class ScalerHelperTest(unittest.TestCase):
    def test_geometry_parsing(self):
        self.assertEqual(openfg_scaler.parse_size("640x350"), (640, 350))
        self.assertEqual(openfg_scaler.parse_crop(" 640x350+0+28 "),
                         "640x350+0+28")
        self.assertEqual(openfg_scaler.parse_crop(""), "")
        with self.assertRaises(ValueError):
            openfg_scaler.parse_size("640")
        with self.assertRaises(ValueError):
            openfg_scaler.parse_crop("640x350")

    def test_build_args_plugin(self):
        settings = {
            "scaler_neural_enabled": True,
            "scaler_filter": "plugin:demo.upscaler",
            "scaler_preset": "balanced",
            "scaler_tile_size": 16,
            "scaler_sharpness": 4.0,
            "scaler_detail_gain": 1.0,
            "scaler_neural_sharpen": 0.0,
            "scaler_flicker_weight": 0.0,
            "scaler_max_neural_area": 0.06,
            "scaler_model": "/tmp/demo.onnx",
            "scaler_gate": "",
        }
        args = openfg_scaler.build_scaler_args(
            settings, source="window", input_size="640x350",
            output_size="1280x700")
        self.assertIn("plugin:demo.upscaler", args)
        self.assertIn("--model", args)
        self.assertIn("/tmp/demo.onnx", args)
        self.assertNotIn("--gate", args)
        self.assertNotIn("--model", openfg_scaler.build_scaler_args(
            dict(settings, scaler_model=""), source="window",
            input_size="640x350", output_size="1280x700"))

    def test_build_args_neural_and_baseline(self):
        settings = {
            "scaler_neural_enabled": True,
            "scaler_filter": "hybrid",
            "scaler_preset": "quality",
            "scaler_tile_size": 16,
            "scaler_sharpness": 4.0,
            "scaler_detail_gain": 1.25,
            "scaler_neural_sharpen": 0.5,
            "scaler_flicker_weight": 0.0,
            "scaler_max_neural_area": 0.06,
            "scaler_model": "/models/2x/model.ofg",
            "scaler_gate": "/models/2x/gate.json",
        }
        args = openfg_scaler.build_scaler_args(
            settings, source="window", input_size="640x350",
            output_size="1280x700", crop="640x350+0+28",
            fullscreen=True, gpu="0000:07:00.0")
        for expected in ("--filter", "hybrid", "--model",
                         "/models/2x/model.ofg", "--gate",
                         "/models/2x/gate.json", "--preset", "quality",
                         "--detail-gain", "1.25", "--neural-sharpen", "0.5",
                         "--max-neural-area", "0.06", "--crop",
                         "640x350+0+28", "--fullscreen", "--gpu",
                         "0000:07:00.0"):
            self.assertIn(expected, args)
        baseline = dict(settings, scaler_neural_enabled=False,
                        scaler_filter="easu")
        args = openfg_scaler.build_scaler_args(
            baseline, source="monitor", input_size="1280x720",
            output_size="2560x1440", test=True)
        self.assertIn("--headless", args)
        self.assertIn("--frames", args)
        self.assertIn("12", args)
        self.assertNotIn("--model", args)
        self.assertNotIn("--fullscreen", args)
        self.assertIn("easu", args)
        self.assertIn("4", args)

    def test_gamescope_backend_selection_and_args(self):
        hybrid = {
            "scaler_backend": "auto",
            "scaler_neural_enabled": True,
            "scaler_filter": "hybrid",
            "scaler_preset": "quality",
            "scaler_tile_size": 16,
            "scaler_sharpness": 3.5,
            "scaler_detail_gain": 1.25,
            "scaler_neural_sharpen": 0.5,
            "scaler_flicker_weight": 8.0,
            "scaler_max_neural_area": 0.08,
            "scaler_model": "/models/2x/model.ofg",
            "scaler_gate": "/models/2x/gate.json",
        }
        with mock.patch.object(
                openfg_scaler, "gamescope_backend_status",
                return_value=(True, "ready")):
            # Auto always uses the standalone PipeWire overlay; the patched
            # Gamescope backend is a parked developer-only prototype.
            self.assertEqual(
                openfg_scaler.resolve_scaler_backend(hybrid), "standalone")
        with mock.patch.object(
                openfg_scaler, "gamescope_backend_status",
                return_value=(False, "missing gamescope")):
            self.assertEqual(
                openfg_scaler.resolve_scaler_backend(hybrid), "standalone")
            self.assertEqual(
                openfg_scaler.resolve_scaler_backend(
                    dict(hybrid, scaler_backend="standalone")),
                "standalone")
            self.assertEqual(
                openfg_scaler.resolve_scaler_backend(
                    dict(hybrid, scaler_backend="gamescope")),
                "gamescope")
        args = openfg_scaler.build_gamescope_args(
            hybrid, input_size="1280x720", output_size="2560x1440",
            game_command="vkcube --width 1280 --height 720")
        for expected in (
                "--render", "1280x720", "--output", "2560x1440",
                "--filter", "openfg", "--openfg-model",
                "/models/2x/model.ofg", "--openfg-gate",
                "/models/2x/gate.json", "--openfg-preset", "quality",
                "--openfg-sharpness", "3.5", "--openfg-max-neural-area",
                "0.08", "--openfg-detail-gain", "1.25",
                "--openfg-neural-sharpen", "0.5",
                "--openfg-flicker-weight", "8", "--openfg-tile-size",
                "16", "--", "vkcube"):
            self.assertIn(expected, args)
        baseline = dict(hybrid, scaler_neural_enabled=False,
                        scaler_filter="easu+rcas")
        args = openfg_scaler.build_gamescope_args(
            baseline, input_size="640x360", output_size="1280x720",
            fullscreen=False)
        self.assertIn("--openfg-baseline", args)
        self.assertIn("--windowed", args)
        self.assertIn("--openfg-sharpness", args)
        easu = dict(baseline, scaler_filter="easu")
        self.assertIn(
            "--openfg-easu-only",
            openfg_scaler.build_gamescope_args(easu))
        passthrough = dict(baseline, scaler_filter="passthrough")
        args = openfg_scaler.build_gamescope_args(passthrough)
        self.assertIn("linear", args)
        neural = dict(hybrid, scaler_filter="neural",
                      scaler_model="/models/v1/model.ofg")
        args = openfg_scaler.build_gamescope_args(
            neural, input_size="1280x720", output_size="2560x1440",
            game_command="vkcube")
        for expected in (
                "--filter", "neural", "--openfg-model",
                "/models/v1/model.ofg", "--", "vkcube"):
            self.assertIn(expected, args)
        self.assertNotIn("--openfg-gate", args)
        plugin = dict(hybrid, scaler_filter="plugin:demo",
                      scaler_model="", scaler_gate="")
        args = openfg_scaler.build_gamescope_args(plugin)
        for expected in (
                "--filter", "plugin:demo", "--openfg-preset", "quality",
                "--openfg-sharpness", "3.5", "--openfg-max-neural-area",
                "0.08", "--openfg-detail-gain", "1.25",
                "--openfg-neural-sharpen", "0.5",
                "--openfg-flicker-weight", "8", "--openfg-tile-size", "16"):
            self.assertIn(expected, args)
        self.assertNotIn("--openfg-model", args)
        with self.assertRaises(ValueError):
            openfg_scaler.build_gamescope_args(
                dict(hybrid, scaler_filter="not-a-filter"))

    def test_gamescope_status_checks_neural_model_and_plugin(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            model_v1 = root / "model-v1.ofg"
            model_v1.write_bytes(b"OFGNEUR1" + (1).to_bytes(4, "little"))
            model_v2 = root / "model-v2.ofg"
            model_v2.write_bytes(b"OFGNEUR1" + (2).to_bytes(4, "little"))
            gate = root / "gate.json"
            gate.write_text("{}", encoding="utf-8")
            base = {
                "scaler_backend": "auto",
                "scaler_neural_enabled": True,
                "scaler_filter": "neural",
                "scaler_model": str(model_v1),
                "scaler_gate": str(gate),
            }
            with mock.patch.object(
                    openfg_scaler, "gamescope_wrapper_path",
                    return_value="/tmp/wrapper"), \
                mock.patch.object(
                    openfg_scaler, "gamescope_binary",
                    return_value="/tmp/gamescope"), \
                mock.patch.object(
                    openfg_scaler, "gamescope_supports_openfg",
                    return_value=True), \
                mock.patch.object(
                    openfg_scaler, "gamescope_library_path",
                    return_value="/tmp/lib.so"), \
                mock.patch.object(
                    openfg_scaler, "scaler_plugin_exists",
                    return_value=True):
                ok, _ = openfg_scaler.gamescope_backend_status(base)
                self.assertTrue(ok)
                ok, message = openfg_scaler.gamescope_backend_status(
                    dict(base, scaler_model=str(model_v2)))
                self.assertFalse(ok)
                self.assertIn("residual", message)
                ok, message = openfg_scaler.gamescope_backend_status(
                    dict(base, scaler_filter="plugin:demo"))
                self.assertTrue(ok)
                with mock.patch.object(
                        openfg_scaler, "scaler_plugin_exists",
                        return_value=False):
                    ok, message = openfg_scaler.gamescope_backend_status(
                        dict(base, scaler_filter="plugin:demo"))
                    self.assertFalse(ok)
                    self.assertIn("not installed", message)
                ok, message = openfg_scaler.gamescope_backend_status(
                    dict(base, scaler_filter="bogus"))
                self.assertFalse(ok)
                self.assertIn("does not support", message)


if __name__ == "__main__":
    unittest.main()
