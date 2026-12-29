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
