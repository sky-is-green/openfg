#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests for gui/openfg_profiles.py."""

import importlib.util
import json
import sys
import tempfile
import unittest
from pathlib import Path

PROFILES = Path(__file__).resolve().parent.parent / "gui" / "openfg_profiles.py"
spec = importlib.util.spec_from_file_location("openfg_profiles", PROFILES)
profiles = importlib.util.module_from_spec(spec)
spec.loader.exec_module(profiles)


class ProfileTest(unittest.TestCase):
    def test_templates(self):
        ids = [item["id"] for item in profiles.PROFILE_TEMPLATES]
        self.assertIn("efficiency_2x", ids)
        self.assertIn("refresh_fill_4x", ids)
        self.assertIn("video_4x", ids)
        self.assertEqual(
            profiles.template_overrides("refresh_fill_4x")["fill_fps"], -1)
        self.assertEqual(
            profiles.template_overrides("video_4x")["video_multiplier"], 4)
        self.assertEqual(profiles.template_overrides("unknown"), {})
        for item in profiles.PROFILE_TEMPLATES:
            self.assertTrue(item["label"])
            self.assertTrue(item["description"])

    def test_export_import_roundtrip(self):
        config = {
            "enabled": True,
            "multiplier": 3,
            "fill_fps": -1,
            "overlay_items": ["fps", "p99", "graph"],
            "overlay_theme": "mine",
            "overlay_single_line": True,
        }
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / profiles.profile_export_name("Game.exe")
            profiles.write_profile_export(path, "Game.exe", "My Game", config)
            self.assertTrue(path.is_file())
            data = json.loads(path.read_text(encoding="utf-8"))
            self.assertEqual(data["format"], profiles.PROFILE_FORMAT)
            self.assertEqual(data["version"], 1)
            self.assertEqual(data["process"], "Game.exe")
            process, title, loaded = profiles.read_profile_export(path)
            self.assertEqual(process, "Game.exe")
            self.assertEqual(title, "My Game")
            self.assertEqual(loaded, config)

    def test_import_rejects_bad_files(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "bad.json"
            path.write_text("[]", encoding="utf-8")
            with self.assertRaises(ValueError):
                profiles.read_profile_export(path)
            path.write_text(json.dumps({
                "format": "openfg-profile",
                "version": 99,
                "process": "Game.exe",
                "config": {},
            }), encoding="utf-8")
            with self.assertRaises(ValueError):
                profiles.read_profile_export(path)
            path.write_text(json.dumps({
                "format": "openfg-profile",
                "version": 1,
                "process": "../evil.exe",
                "config": {},
            }), encoding="utf-8")
            process, _title, _config = profiles.read_profile_export(path)
            self.assertEqual(process, "evil.exe")
            path.write_text(json.dumps({
                "format": "openfg-profile",
                "version": 1,
                "process": "Game.exe",
                "config": {"nested": {"bad": 1}},
            }), encoding="utf-8")
            with self.assertRaises(ValueError):
                profiles.read_profile_export(path)

    def test_profile_name(self):
        self.assertEqual(profiles.profile_export_name("C:\\game\\App.exe"),
                         "App.exe.openfg-profile.json")
        with self.assertRaises(ValueError):
            profiles.profile_export_name("")


if __name__ == "__main__":
    unittest.main()
