#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests for gui/openfg_shared.py theme/control helpers."""

import importlib.util
import os
import tempfile
import unittest
from pathlib import Path
from unittest import mock

SHARED = Path(__file__).resolve().parent.parent / "gui" / "openfg_shared.py"
spec = importlib.util.spec_from_file_location("openfg_shared", SHARED)
shared = importlib.util.module_from_spec(spec)
spec.loader.exec_module(shared)


class SharedTest(unittest.TestCase):
    def test_theme_parser_valid(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "theme.toml"
            path.write_text(
                "# comment\n"
                "[theme]\n"
                'name = "Night Shift"\n'
                'background = "#0d1117cc"\n'
                "text = '#f0f3f6'\n"
                'graph = "#7ec699ff" # trailing comment\n',
                encoding="utf-8")
            parsed = shared.parse_theme_file(path)
            self.assertEqual(parsed, {
                "name": "Night Shift",
                "background": "#0d1117cc",
                "text": "#f0f3f6",
                "graph": "#7ec699ff",
            })
            self.assertEqual(shared.parse_theme_file(Path(temp) / "missing"),
                             {})

    def test_theme_parser_rejects_invalid(self):
        cases = {
            "unknown key": 'name = "Mine"\nunknown = "x"\n',
            "unknown section": '[other]\nname = "Mine"\n',
            "unquoted value": "name = Mine\n",
            "bad color": 'background = "#12345"\n',
            "bad hex": 'text = "#gggggg"\n',
            "empty name": 'name = ""\n',
            "trailing escape": 'name = "Mine\\"\n',
            "missing equals": "name Mine\n",
        }
        with tempfile.TemporaryDirectory() as temp:
            for label, text in cases.items():
                path = Path(temp) / f"{label.replace(' ', '-')}.toml"
                path.write_text(text, encoding="utf-8")
                self.assertEqual(shared.parse_theme_file(path), {}, label)

    def test_theme_listing_and_path(self):
        with tempfile.TemporaryDirectory() as temp:
            directory = Path(temp) / "themes"
            directory.mkdir()
            (directory / "mine.toml").write_text(
                'name = "Mine"\nbackground = "#102030"\n', encoding="utf-8")
            (directory / "broken.toml").write_text(
                'name = "Broken"\nnope = 1\n', encoding="utf-8")
            with mock.patch.dict(os.environ,
                                 {"OPENFG_THEMES_DIR": str(directory)}):
                self.assertEqual(shared.themes_dir(), directory)
                self.assertEqual(shared.list_overlay_themes(), [
                    ("broken", "broken"),
                    ("mine", "Mine"),
                ])
                self.assertEqual(shared.theme_path("mine"),
                                 directory / "mine.toml")
                self.assertEqual(shared.theme_path("my-theme.toml"),
                                 Path("my-theme.toml"))
                self.assertEqual(shared.theme_path("/tmp/a/b.toml"),
                                 Path("/tmp/a/b.toml"))

    def test_overlay_preview_matches_formatter(self):
        config = {
            "overlay_items": ["fps", "mode", "state"],
            "overlay_detail": "normal",
            "overlay_font": "pixel",
            "overlay_position": "top-right",
            "overlay_margin": 12,
            "overlay_opacity": 75,
            "overlay_size": 3,
            "overlay_single_line": False,
            "overlay_theme": "default",
            "multiplier": 2,
            "generator": "ffx",
            "performance_mode": False,
            "pacing": "adaptive",
            "cross_gpu": False,
            "video_safe": True,
            "target_fps": 0,
            "max_presented_fps": 0,
            "fill_fps": 0,
        }
        model = shared.build_overlay_preview(config)
        self.assertEqual(model["lines"], [
            "60 real + 60 gen = 120", "2x ffx", "running"])
        self.assertEqual(model["text"], "\n".join(model["lines"]))
        self.assertFalse(model["graph"])
        self.assertEqual(model["position"], "top-right")
        self.assertEqual(model["margin"], 12)
        self.assertEqual(model["opacity"], 75)
        self.assertEqual(model["size"], 3)
        self.assertEqual(model["theme"]["background"], (0, 0, 0, 255))
        self.assertEqual(model["theme"]["text"], (255, 255, 255, 255))

        config["overlay_single_line"] = True
        config["overlay_detail"] = "compact"
        model = shared.build_overlay_preview(config)
        self.assertEqual(model["text"], "OpenFG 120 fps | 2x | run")

    def test_overlay_preview_rich_items_and_graph(self):
        config = {
            "overlay_items": [
                "p50", "p95", "jitter", "ratio", "low1", "low01", "mode",
                "gate", "fill", "overhead", "graph"],
            "overlay_detail": "detailed",
            "overlay_font": "compact",
            "overlay_position": "middle-center",
            "overlay_margin": 0,
            "overlay_opacity": 100,
            "overlay_size": 0,
            "overlay_single_line": True,
            "overlay_theme": "default",
            "multiplier": 4,
            "generator": "ffx",
            "performance_mode": True,
            "pacing": "capped",
            "cross_gpu": True,
            "video_safe": False,
            "target_fps": 80,
            "max_presented_fps": -1,
            "fill_fps": -1,
        }
        model = shared.build_overlay_preview(config)
        self.assertTrue(model["graph"])
        self.assertIn("frame p50 16.4 ms", model["text"])
        self.assertIn("frame p95 17.8 ms", model["text"])
        self.assertIn("frame jitter 0.62 ms", model["text"])
        self.assertIn("effective 4.00x (75% generated)", model["text"])
        self.assertIn("1% low 52 fps", model["text"])
        self.assertIn("0.1% low 41 fps", model["text"])
        self.assertIn("4x ffx / performance / capped / cross-GPU", model["text"])
        self.assertIn("VRR capable", model["text"])
        self.assertIn("fill target auto (refresh)", model["text"])
        self.assertIn("start below 80 fps / max presented auto",
                      model["text"])
        self.assertIn("layer overhead 0.18 ms", model["text"])
        self.assertIn(" | ", model["text"])
        self.assertTrue(model["history"])
        # Graph has no text segment.
        model = shared.build_overlay_preview({
            "overlay_items": ["graph"], "overlay_detail": "normal"})
        self.assertEqual(model["lines"], [])
        self.assertEqual(model["text"], "")
        self.assertTrue(model["graph"])
        model = shared.build_overlay_preview({
            "overlay_items": [], "overlay_detail": "normal"})
        self.assertEqual(model["text"], "")
        self.assertFalse(model["graph"])

    def test_overlay_preview_theme_and_invalid_values(self):
        with tempfile.TemporaryDirectory() as temp:
            directory = Path(temp) / "themes"
            directory.mkdir()
            (directory / "mine.toml").write_text(
                'name = "Mine"\nbackground = "#10203080"\n'
                'text = "#aabbcc"\ngraph = "#11223344"\n',
                encoding="utf-8")
            (directory / "broken.toml").write_text(
                'background = "#12345"\n', encoding="utf-8")
            with mock.patch.dict(os.environ,
                                 {"OPENFG_THEMES_DIR": str(directory)}):
                self.assertEqual(
                    shared.overlay_theme_colors("mine"),
                    {"background": (16, 32, 48, 128),
                     "text": (170, 187, 204, 255),
                     "graph": (17, 34, 51, 68)})
                self.assertEqual(
                    shared.overlay_theme_colors("broken")["background"],
                    (0, 0, 0, 255))
                model = shared.build_overlay_preview({
                    "overlay_items": ["fps"],
                    "overlay_theme": "mine",
                    "overlay_position": "bogus",
                    "overlay_size": 99,
                    "overlay_margin": 9999,
                    "overlay_opacity": 500,
                    "overlay_font": "bogus",
                    "overlay_detail": "bogus",
                })
                self.assertEqual(model["position"], "bottom-left")
                self.assertEqual(model["size"], 0)
                self.assertEqual(model["margin"], 512)
                self.assertEqual(model["opacity"], 100)
                self.assertEqual(model["font"], "pixel")
                self.assertEqual(model["detail"], "normal")
                self.assertEqual(model["theme"]["graph"], (17, 34, 51, 68))

    def test_control_roundtrip(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "control"
            updates = {
                "attached": True,
                "overlay": False,
                "paused": True,
                "benchmark": True,
                "multiplier": 3,
                "fill_fps": -1,
                "target_fps": 80,
                "max_presented_fps": -1,
                "overlay_position": "top-right",
                "overlay_margin": 10,
                "overlay_opacity": 60,
                "overlay_size": 2,
                "overlay_font": "compact",
                "overlay_detail": "detailed",
                "overlay_theme": "my theme",
                "overlay_single_line": True,
                "overlay_items": ["fps", "p99", "graph"],
            }
            self.assertTrue(shared.update_control(123, updates, path))
            state = shared.read_control(path)
            self.assertEqual(state["pid"], 123)
            for key, value in updates.items():
                self.assertEqual(state[key], value, key)
            # Unset keys clear their overrides; switching pid starts clean.
            self.assertTrue(shared.update_control(123, {"paused": None}, path))
            self.assertNotIn("paused", shared.read_control(path))
            self.assertTrue(shared.update_control(456, {"overlay": True}, path))
            state = shared.read_control(path)
            self.assertEqual(state, {"pid": 456, "overlay": True})
            self.assertFalse(shared.clear_control(123, path))
            self.assertTrue(shared.clear_control(456, path))
            self.assertEqual(shared.read_control(path), {})

    def test_terminal_command(self):
        with mock.patch.dict(os.environ,
                             {"OPENFG_TERMINAL": "myterm -x"}):
            self.assertEqual(
                shared.terminal_command(["openfg-cli", "ui"]),
                ("OPENFG_TERMINAL",
                 ["myterm", "-x", "openfg-cli", "ui"]))
        with mock.patch.dict(os.environ, {}, clear=False):
            os.environ.pop("OPENFG_TERMINAL", None)

            def which(name):
                return "/usr/bin/alacritty" if name == "alacritty" else None

            with mock.patch.object(shared.shutil, "which", side_effect=which):
                name, command = shared.terminal_command(["openfg-cli", "ui"])
                self.assertEqual(name, "alacritty")
                self.assertEqual(command[:3],
                                 ["alacritty", "--title", "OpenFG CLI"])
                self.assertIn("ui", command)
            with mock.patch.object(shared.shutil, "which", return_value=None):
                self.assertIsNone(shared.terminal_command(["x"]))
                ok, message = shared.launch_terminal(["x"])
                self.assertFalse(ok)
                self.assertIn("No terminal emulator", message)


if __name__ == "__main__":
    unittest.main()
