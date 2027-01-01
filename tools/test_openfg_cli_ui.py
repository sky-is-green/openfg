#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Integration tests for gui/openfg-cli-ui.py (piped, non-interactive mode)."""

import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
UI = REPO / "gui" / "openfg-cli-ui.py"


def find_repo_cli():
    for candidate in (
            REPO / "build" / "openfg-cli",
            Path.home() / ".local" / "bin" / "openfg-cli",
    ):
        if candidate.is_file():
            return candidate
    return None


class CliUiTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="openfg-cli-ui-test-")
        self.root = Path(self.temp.name)
        for name in ("home", "config/openfg/profiles",
                     "config/openfg/themes", "state/openfg/benchmark",
                     "runtime"):
            (self.root / name).mkdir(parents=True, exist_ok=True)
        (self.root / "config/openfg/conf.toml").write_text(
            "[openfg]\n"
            "enabled = true\n"
            "multiplier = 2\n"
            "overlay = true\n"
            "\n[overlay]\n"
            'position = "bottom-left"\n'
            'theme = "mine"\n'
            'items = ["fps", "mode", "state"]\n',
            encoding="utf-8")
        self.env = os.environ.copy()
        self.env.update({
            "HOME": str(self.root / "home"),
            "XDG_CONFIG_HOME": str(self.root / "config"),
            "XDG_STATE_HOME": str(self.root / "state"),
            "XDG_RUNTIME_DIR": str(self.root / "runtime"),
            "PYTHONDONTWRITEBYTECODE": "1",
        })
        cli = find_repo_cli()
        if cli:
            self.env["OPENFG_CLI"] = str(cli)
        else:
            self.env.pop("OPENFG_CLI", None)
        fake_probe = self.root / "fake-probe"
        fake_probe.write_text("#!/bin/sh\necho fake-probe-ok\nexit 0\n",
                              encoding="utf-8")
        fake_probe.chmod(0o755)
        self.env["OPENFG_PROBE"] = str(fake_probe)
        self.has_cli = bool(cli)

    def tearDown(self):
        self.temp.cleanup()

    def run_ui(self, lines, extra_env=None):
        env = self.env.copy()
        if extra_env:
            env.update(extra_env)
        proc = subprocess.run(
            [sys.executable, str(UI), "--plain"],
            input="\n".join(lines) + "\n",
            text=True, capture_output=True, env=env, timeout=30)
        self.assertEqual(proc.returncode, 0,
                         f"stderr:\n{proc.stderr}\nstdout:\n{proc.stdout}")
        return proc.stdout

    def write_theme(self, name, text):
        path = self.root / "config/openfg/themes" / f"{name}.toml"
        path.write_text(text, encoding="utf-8")
        return path

    def write_status(self, **overrides):
        status = {
            "pid": 5555, "process": "Demo.exe", "state": "generating",
            "updated": int(time.time() * 1000), "multiplier": 2,
            "app_fps": 60.0, "presented_fps": 120.0, "overhead_ms": 1.2,
            "overlay": True, "paused": False, "fill_fps": 0,
            "target_fps": 0, "max_presented_fps": 0, "generator": "ffx",
            "performance_mode": False, "vrr_capable": True,
            "vrr_enabled": True, "benchmark": False,
        }
        status.update(overrides)
        path = self.root / "state/openfg/status.json"
        path.write_text(json.dumps(status), encoding="utf-8")
        return path

    def control_path(self):
        return self.root / "state/openfg/control"

    def test_version_help_and_dashboard(self):
        env = self.env.copy()
        version = subprocess.run(
            [sys.executable, str(UI), "--version"], text=True,
            capture_output=True, env=env, check=True)
        self.assertIn("openfg-cli-ui 0.2.0", version.stdout)
        help_text = subprocess.run(
            [sys.executable, str(UI), "--help"], text=True,
            capture_output=True, env=env, check=True)
        self.assertIn("openfg-cli ui", help_text.stdout)
        output = self.run_ui(["1", "0"])
        self.assertIn("Live layer status", output)
        self.assertIn("no active game", output)
        self.assertIn(str(self.root / "config/openfg/conf.toml"), output)
        self.assertIn("saved games: 0", output)
        self.write_status()
        output = self.run_ui(["1", "0"])
        self.assertIn("Demo.exe (pid 5555)", output)
        self.assertIn("VRR", output)
        self.assertIn("active", output)

    def test_cli_doctor(self):
        if not self.has_cli:
            self.skipTest("openfg-cli not built")
        env = self.env.copy()
        proc = subprocess.run(
            [env["OPENFG_CLI"], "doctor"], text=True,
            capture_output=True, env=env, timeout=30)
        self.assertEqual(proc.returncode, 0,
                         f"stderr:\n{proc.stderr}\nstdout:\n{proc.stdout}")
        self.assertIn("doctor: ok", proc.stdout)
        self.assertIn("config", proc.stdout)
        self.assertIn("layer manifest", proc.stdout)
        proc = subprocess.run(
            [env["OPENFG_CLI"], "doctor", "--json"], text=True,
            capture_output=True, env=env, timeout=30)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        data = json.loads(proc.stdout)
        self.assertEqual(data["version"], "0.2.0")
        self.assertTrue(data["ok"])
        names = {item["name"] for item in data["checks"]}
        self.assertIn("config", names)
        self.assertIn("layer manifest", names)
        self.assertIn("saved games", names)

    def test_config_editor(self):
        self.write_theme(
            "mine", 'name = "Mine"\nbackground = "#102030"\n')
        output = self.run_ui([
            "3", "1", "4", "4", "0", "y",
            "2", "7", "mine", "0", "y",
            "0", "0",
        ])
        self.assertIn("Saved", output)
        import tomllib
        data = tomllib.loads(
            (self.root / "config/openfg/conf.toml").read_text())
        self.assertEqual(data["openfg"]["multiplier"], 4)
        self.assertEqual(data["overlay"]["theme"], "mine")
        self.assertEqual(data["overlay"]["items"], ["fps", "mode", "state"])
        self.assertTrue(data["openfg"]["enabled"])
        if self.has_cli:
            output = self.run_ui(["3", "1", "4", "9", "0", "0", "0"])
            self.assertIn("multiplier must be 2, 3 or 4", output)
            data = tomllib.loads(
                (self.root / "config/openfg/conf.toml").read_text())
            self.assertEqual(data["openfg"]["multiplier"], 4)

    def test_scaler_opt_in_config_group(self):
        output = self.run_ui([
            "3", "6",
            "1", "on",
            "7", "3.5",
            "8", "1.25",
            "12", "gamescope",
            "0", "y",
            "0", "0",
        ])
        self.assertIn("Companion scaler / neural upscaling", output)
        self.assertIn("Saved", output)
        import tomllib
        data = tomllib.loads(
            (self.root / "config/openfg/conf.toml").read_text())
        scaler = data["scaler"]
        self.assertEqual(scaler["backend"], "gamescope")
        self.assertTrue(scaler["neural_enabled"])
        self.assertEqual(scaler["sharpness"], 3.5)
        self.assertEqual(scaler["detail_gain"], 1.25)
        self.assertEqual(scaler["filter"], "easu+rcas")
        self.assertFalse(scaler["model"])

    def test_live_controls_and_reset(self):
        self.write_status()
        output = self.run_ui([
            "2",
            "3",  # toggle overlay (on -> off)
            "4",  # pause on
            "5",  # benchmark on
            "6", "3",  # multiplier 3
            "7", "144",  # fill 144
            "8", "80",  # target 80
            "9", "120",  # cap 120
            "1",  # attach
            "0", "0",
        ])
        self.assertIn("Updated live control", output)
        self.assertIn("FPS overlay: off", output)
        self.assertIn("Benchmark recording: on", output)
        control = self.control_path().read_text()
        for expected in ("pid = 5555", "overlay = false", "paused = true",
                         "benchmark = true", "multiplier = 3",
                         "fill_fps = 144", "target_fps = 80",
                         "max_presented_fps = 120", "attached = true"):
            self.assertIn(expected, control)
        # Reset keeps an explicit attached=true and clears live tuning.
        self.write_status()
        output = self.run_ui(["2", "11", "0", "0"])
        self.assertIn("Live overrides cleared", output)
        reset = self.control_path().read_text()
        self.assertIn("pid = 5555", reset)
        self.assertIn("attached = true", reset)
        self.assertNotIn("multiplier", reset)
        # Detach writes attached=false.
        self.write_status()
        self.run_ui(["2", "2", "0", "0"])
        self.assertIn("attached = false", self.control_path().read_text())

    def test_settings_without_active_game(self):
        output = self.run_ui([
            "2",
            "3",  # overlay on -> off (saved)
            "6", "3",  # multiplier 3
            "7", "144",  # fill 144
            "9", "120",  # cap 120
            "4",  # pause is runtime-only
            "5",  # benchmark off -> on (saved)
            "0", "0",
        ])
        self.assertIn("saved to conf.toml", output)
        self.assertIn("runtime-only", output)
        self.assertFalse(
            (self.root / "state/openfg/control").exists())
        import tomllib
        data = tomllib.loads(
            (self.root / "config/openfg/conf.toml").read_text())
        self.assertFalse(data["openfg"]["overlay"])
        self.assertEqual(data["openfg"]["multiplier"], 3)
        self.assertEqual(data["openfg"]["fill_fps"], 144)
        self.assertEqual(data["openfg"]["max_presented_fps"], 120)
        self.assertTrue(data["openfg"]["benchmark"])

    def test_overlay_menu_and_live_apply(self):
        self.write_theme(
            "mine",
            'name = "Mine"\nbackground = "#102030cc"\ntext = "#abcdef"\n'
            'graph = "#ff8800"\n')
        self.write_status()
        export = self.root / "exported.openfg-profile.json"
        output = self.run_ui([
            "4", "3",  # apply saved overlay layout live
            "4",  # reset live overlay layout
            "5", "2", "mine", "2", "broken", "0", "0", "0",
        ])
        self.assertIn("Applied saved overlay layout live", output)
        self.assertIn("Overlay layout overrides cleared", output)
        self.assertIn("ok: Mine", output)
        self.assertIn("cannot open theme", output)
        control = self.control_path().read_text()
        self.assertIn("pid = 5555", control)
        self.assertIn("overlay = true", control)
        self.assertNotIn("overlay_theme", control)

    def test_profiles_flow(self):
        export = self.root / "exported.openfg-profile.json"
        output = self.run_ui([
            "5",
            "2", "TestGame.exe", "b",  # create from current config
            "3", "1", "4",  # refresh fill template
            "6", "1", str(export),  # export
            "7", str(export), "y",  # import with overwrite prompt
            "5",  # validate all
            "0", "0",
        ])
        profile = self.root / "config/openfg/profiles/TestGame.exe.toml"
        self.assertIn("Created profile", output)
        self.assertIn("Exported to", output)
        self.assertIn("Imported profile", output)
        self.assertIn("TestGame.exe: ok", output)
        self.assertTrue(profile.is_file())
        import tomllib
        data = tomllib.loads(profile.read_text())
        self.assertTrue(data["openfg"]["enabled"])
        self.assertEqual(data["openfg"]["multiplier"], 4)
        self.assertEqual(data["openfg"]["fill_fps"], -1)
        self.assertEqual(data["openfg"]["max_presented_fps"], -1)
        self.assertEqual(data["overlay"]["theme"], "mine")
        payload = json.loads(export.read_text())
        self.assertEqual(payload["format"], "openfg-profile")
        games = json.loads(
            (self.root / "config/openfg/games.json").read_text())
        self.assertTrue(any(game["process"] == "TestGame.exe"
                            for game in games["games"]))

    def test_games_and_steam(self):
        steam = self.root / "steam"
        game_dir = steam / "steamapps/common/SteamGame"
        game_dir.mkdir(parents=True)
        (steam / "steamapps/libraryfolders.vdf").write_text(
            f'"libraryfolders" {{ "0" {{ "path" "{steam}" }} }}\n')
        (steam / "steamapps/appmanifest_321.acf").write_text(
            '"AppState" { "appid" "321" "name" "Steam Game" '
            '"StateFlags" "4" "installdir" "SteamGame" }\n')
        (game_dir / "SteamGame.exe").write_bytes(b"MZ" + b"\0" * 100000)
        ac_dir = steam / "steamapps/common/AcGame"
        (ac_dir / "EasyAntiCheat").mkdir(parents=True)
        (ac_dir / "AcGame.exe").write_bytes(b"MZ" + b"\0" * 100000)
        (steam / "steamapps/appmanifest_322.acf").write_text(
            '"AppState" { "appid" "322" "name" "AC Game" '
            '"StateFlags" "4" "installdir" "AcGame" }\n')
        output = self.run_ui([
            "6", "4", "a", "y",
            "1", "Manual.exe", "Manual Game", "/tmp/Manual.exe",
            "0", "0",
        ], extra_env={"OPENFG_STEAM_DIRS": str(steam)})
        self.assertIn("Steam Game", output)
        self.assertIn("AC Game", output)
        self.assertIn("anti-cheat", output)
        self.assertIn("Added 2 Steam game", output)
        self.assertIn("Saved Manual.exe", output)
        games = json.loads(
            (self.root / "config/openfg/games.json").read_text())
        names = {game["process"] for game in games["games"]}
        self.assertEqual(names, {"SteamGame.exe", "AcGame.exe",
                                 "Manual.exe"})
        manual = next(g for g in games["games"]
                      if g["process"] == "Manual.exe")
        self.assertEqual(manual["title"], "Manual Game")

    def test_themes_and_diagnostics(self):
        self.write_theme(
            "mine",
            'name = "Mine"\nbackground = "#102030cc"\ntext = "#abcdef"\n')
        self.write_theme("bad", 'name = "Bad"\nunknown = 1\n')
        output = self.run_ui(["7", "2", "mine", "2", "bad", "0", "0"])
        self.assertIn("ok: Mine", output)
        self.assertIn("error:", output)
        self.assertIn("invalid (falls back to default palette)", output)

        self.write_status()
        (self.root / "state/openfg/control").write_text(
            "pid = 5555\noverlay = true\n")
        (self.root / "state/openfg/layer.log").write_text(
            "[00:00] display: DP-1 test\n")
        (self.root / "state/openfg/benchmark/latest.json").write_text(
            '{"complete": true}\n')
        output = self.run_ui([
            "8", "y", "y", "y", "y", "n", "y", "0",
        ])
        self.assertIn("Created support bundle", output)
        bundles = sorted(
            (self.root / "state/openfg/support").glob("*.zip"))
        self.assertEqual(len(bundles), 1)
        with zipfile.ZipFile(bundles[0]) as archive:
            names = set(archive.namelist())
            for expected in ("README.txt", "manifest.json",
                             "environment.txt", "status.json", "control",
                             "config/conf.toml", "logs/layer.log",
                             "benchmark/latest-summary.json", "overlay.txt"):
                self.assertIn(expected, names)
            manifest = json.loads(archive.read("manifest.json"))
            self.assertEqual(manifest["options"]["redact_processes"], False)
            self.assertEqual(manifest["options"]["redact_private"], True)

    def test_switch_to_gui(self):
        bindir = self.root / "bin"
        bindir.mkdir()
        marker = self.root / "gui-launched"
        launcher = bindir / "openfg-gui"
        launcher.write_text(
            f"#!/bin/sh\ntouch '{marker}'\n", encoding="utf-8")
        launcher.chmod(0o755)
        output = self.run_ui(
            ["9"], extra_env={"PATH": f"{bindir}:{self.env.get('PATH', '')}"})
        self.assertIn("Opening OpenFG Control", output)
        deadline = time.time() + 2
        while time.time() < deadline and not marker.exists():
            time.sleep(0.05)
        self.assertTrue(marker.exists())


if __name__ == "__main__":
    unittest.main()
