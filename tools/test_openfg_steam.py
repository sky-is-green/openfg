#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests for gui/openfg_steam.py."""

import importlib.util
import os
import tempfile
import unittest
from pathlib import Path
from unittest import mock

STEAM = Path(__file__).resolve().parent.parent / "gui" / "openfg_steam.py"
spec = importlib.util.spec_from_file_location("openfg_steam", STEAM)
steam = importlib.util.module_from_spec(spec)
spec.loader.exec_module(steam)


def write_manifest(path: Path, appid: str, name: str, installdir: str,
                   flags: str = "4"):
    path.write_text(f'''"AppState"
{{
    "appid" "{appid}"
    "name" "{name}"
    "StateFlags" "{flags}"
    "installdir" "{installdir}"
}}
''', encoding="utf-8")


def make_file(path: Path, size: int):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(b"MZ" + b"\0" * max(0, size - 2))


class SteamTest(unittest.TestCase):
    def make_library(self, root: Path):
        library = root / "SteamLibrary"
        root_steamapps = root / "steamapps"
        lib_steamapps = library / "steamapps"
        root_steamapps.mkdir(parents=True)
        lib_steamapps.mkdir(parents=True)
        (root_steamapps / "libraryfolders.vdf").write_text(f'''"libraryfolders"
{{
    "0"
    {{
        "path" "{root}"
    }}
    "1"
    {{
        "path" "{library}"
    }}
}}
''', encoding="utf-8")

        write_manifest(root_steamapps / "appmanifest_100.acf", "100",
                       "Test Game", "TestGame")
        game_dir = root_steamapps / "common" / "TestGame"
        make_file(game_dir / "TestGame.exe", 100_000)
        make_file(game_dir / "Launcher.exe", 20_000)
        make_file(game_dir / "UnityCrashHandler64.exe", 200_000)
        make_file(game_dir / "Unins000.exe", 300_000)
        write_manifest(root_steamapps / "appmanifest_101.acf", "101",
                       "Not Installed", "MissingGame", flags="2")
        (root_steamapps / "common" / "MissingGame").mkdir()
        make_file(root_steamapps / "common" / "MissingGame" / "Missing.exe",
                  50_000)

        write_manifest(lib_steamapps / "appmanifest_200.acf", "200",
                       "Other Game", "OtherGame")
        other_dir = lib_steamapps / "common" / "OtherGame"
        make_file(other_dir / "OtherGame.exe", 50_000)
        (other_dir / "EasyAntiCheat").mkdir()
        (other_dir / "EasyAntiCheat" / "EasyAntiCheat.exe").write_bytes(b"x")
        return root, library

    def test_parse_vdf(self):
        tree = steam.parse_vdf('''"root"
{
    "key" "value"
    "nested"
    {
        "a" "1"
        "b" "two words"
    }
}
''')
        self.assertEqual(tree["root"]["key"], "value")
        self.assertEqual(tree["root"]["nested"]["b"], "two words")

    def test_library_and_discovery(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp) / "Steam"
            root, library = self.make_library(root)
            libraries = steam.library_paths([root])
            self.assertIn(root.resolve(), libraries)
            self.assertIn(library.resolve(), libraries)

            games = steam.discover_games(roots=[root])
            self.assertEqual(len(games), 2)
            by_process = {item["process"]: item for item in games}
            self.assertIn("TestGame.exe", by_process)
            self.assertNotIn("UnityCrashHandler64.exe", by_process)
            self.assertNotIn("Unins000.exe", by_process)
            self.assertNotIn("Missing.exe", by_process)
            test_game = by_process["TestGame.exe"]
            self.assertEqual(test_game["appid"], 100)
            self.assertEqual(test_game["title"], "Test Game")
            self.assertEqual(test_game["anti_cheat"], [])
            self.assertTrue(test_game["exe_path"].endswith("TestGame.exe"))

            other = by_process["OtherGame.exe"]
            self.assertEqual(other["title"], "Other Game")
            self.assertEqual(other["anti_cheat"], ["EasyAntiCheat"])
            self.assertFalse(other["already_saved"])

            saved = steam.discover_games(
                existing_processes=["C:\\games\\OtherGame.exe"],
                roots=[root])
            other_saved = next(item for item in saved
                               if item["process"] == "OtherGame.exe")
            self.assertTrue(other_saved["already_saved"])

    def test_steam_roots_override(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp) / "Steam"
            self.make_library(root)
            with mock.patch.dict(os.environ,
                                 {"OPENFG_STEAM_DIRS": os.pathsep.join(
                                     [str(root), str(root / "SteamLibrary")])}):
                roots = steam.steam_roots()
                self.assertEqual(len(roots), 2)
                self.assertEqual(len(steam.discover_games()), 2)


if __name__ == "__main__":
    unittest.main()
