#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""PTY integration tests for the full-screen OpenFG terminal UI."""

import fcntl
import json
import os
import pty
import re
import select
import shutil
import struct
import subprocess
import sys
import tempfile
import termios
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


def clean_output(data: bytes) -> str:
    text = data.decode("utf-8", "replace")
    return re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", text)


class TuiPty:
    def __init__(self, env, cols=100, rows=30):
        self.master, slave = pty.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ,
                    struct.pack("HHHH", rows, cols, 0, 0))
        self.proc = subprocess.Popen(
            [sys.executable, str(UI)], stdin=slave, stdout=slave,
            stderr=slave, env=env, close_fds=True)
        os.close(slave)
        self.buffer = bytearray()

    def read(self, timeout=0.5):
        end = time.time() + timeout
        while time.time() < end:
            ready, _, _ = select.select(
                [self.master], [], [], max(0, end - time.time()))
            if not ready:
                break
            try:
                chunk = os.read(self.master, 65536)
            except OSError:
                break
            if not chunk:
                break
            self.buffer.extend(chunk)
        return bytes(self.buffer)

    def clean(self):
        return clean_output(bytes(self.buffer))

    def write(self, data):
        if isinstance(data, str):
            data = data.encode("utf-8")
        os.write(self.master, data)

    def click(self, x, y):
        self.write(f"\x1b[<0;{x};{y}M\x1b[<0;{x};{y}m".encode())

    def close(self):
        if self.proc.poll() is None:
            self.write("q")
            try:
                self.proc.wait(timeout=2)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
        try:
            os.close(self.master)
        except OSError:
            pass
        return self.proc.returncode


class TuiTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="openfg-tui-test-")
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
            'theme = "default"\n'
            'items = ["fps", "mode", "state"]\n',
            encoding="utf-8")
        (self.root / "config/openfg/themes/mine.toml").write_text(
            'name = "Mine"\nbackground = "#102030cc"\ntext = "#abcdef"\n'
            'graph = "#ff8800"\n', encoding="utf-8")
        self.env = os.environ.copy()
        self.env.update({
            "HOME": str(self.root / "home"),
            "XDG_CONFIG_HOME": str(self.root / "config"),
            "XDG_STATE_HOME": str(self.root / "state"),
            "XDG_RUNTIME_DIR": str(self.root / "runtime"),
            "PYTHONDONTWRITEBYTECODE": "1",
            "TERM": "xterm-256color",
            "LANG": "C.UTF-8",
            "COLORTERM": "truecolor",
        })
        self.env.pop("NO_COLOR", None)
        cli = find_repo_cli()
        if cli:
            self.env["OPENFG_CLI"] = str(cli)
        fake_probe = self.root / "fake-probe"
        fake_probe.write_text("#!/bin/sh\necho fake-probe\nexit 0\n",
                              encoding="utf-8")
        fake_probe.chmod(0o755)
        self.env["OPENFG_PROBE"] = str(fake_probe)

    def tearDown(self):
        self.temp.cleanup()

    def write_status(self, **overrides):
        status = {
            "pid": 5555, "process": "Demo.exe", "state": "generating",
            "updated": int(time.time() * 1000), "multiplier": 2,
            "app_fps": 60.0, "presented_fps": 120.0, "overhead_ms": 1.2,
            "overlay": True, "paused": False, "fill_fps": 0,
            "target_fps": 0, "max_presented_fps": 0, "generator": "ffx",
            "performance_mode": False, "vrr_capable": True,
            "vrr_enabled": True, "benchmark": True,
            "benchmark_samples": 100, "benchmark_p50_ms": 16.1,
            "benchmark_p95_ms": 17.5, "benchmark_p99_ms": 18.2,
            "benchmark_low1_fps": 55.0, "benchmark_low01_fps": 51.0,
            "benchmark_jitter_ms": 1.2, "benchmark_overhead_ms": 1.2,
            "benchmark_overhead_p95_ms": 1.4,
            "benchmark_csv": "/tmp/demo.csv",
            "benchmark_json": "/tmp/demo.json",
        }
        status.update(overrides)
        (self.root / "state/openfg/status.json").write_text(
            json.dumps(status), encoding="utf-8")

    def control_text(self):
        path = self.root / "state/openfg/control"
        return path.read_text() if path.exists() else ""

    def assert_readable_styles(self, raw: bytes):
        """No SGR style may paint light text on a white background."""
        text = raw.decode("utf-8", "replace")
        for params in re.findall(r"\x1b\[([0-9;]*)m", text):
            parts = params.split(";")
            fg = bg = None
            i = 0
            while i < len(parts):
                if (parts[i] in ("38", "48") and i + 4 < len(parts)
                        and parts[i + 1] == "2"):
                    rgb = tuple(int(x) for x in parts[i + 2:i + 5])
                    if parts[i] == "38":
                        fg = rgb
                    else:
                        bg = rgb
                    i += 5
                else:
                    i += 1
            if bg == (255, 255, 255):
                self.assertIn(fg, (None, (0, 0, 0)),
                              f"light text on white background: {params}")

    def test_dashboard_logo_mouse_config_edit(self):
        self.write_status()
        term = TuiPty(self.env, cols=100, rows=30)
        try:
            raw = term.read(1.2)
            self.assert_readable_styles(raw)
            text = clean_output(raw)
            self.assertIn("OpenFG", text)
            raw_text = raw.decode("utf-8", "replace")
            self.assertIn("FG", raw_text)
            # Inverted monochrome logo: black FG text on white block.
            self.assertIn("38;2;0;0;0;48;2;255;255;255", raw_text)
            # UI chrome is black/white/gray: every truecolor code emitted on
            # the dashboard must have equal RGB channels.
            for params in re.findall(r"\x1b\[([0-9;]*)m", raw_text):
                for r, g, b in re.findall(
                        r"(?:38|48);2;(\d+);(\d+);(\d+)", ";" + params):
                    self.assertTrue(r == g == b,
                                    f"non-monochrome color ({r},{g},{b})")
            self.assertIn("ACTIVE GAME", text)
            self.assertIn("QUICK CONTROLS", text)
            self.assertIn("BENCHMARK", text)
            self.assertIn("Demo.exe", text)
            self.assertIn("GENERATING", text)
            self.assertIn("Overlay ON", text)
            self.assertIn("Pause OFF", text)
            self.assertIn("Bench ON", text)
            self.assertIn("Cap off", text)

            # Mouse click on the Overlay toggle in Quick Controls.
            term.click(56, 5)
            time.sleep(0.2)
            term.read(0.4)
            self.assertIn("overlay = false", self.control_text())
            self.assertIn("Overlay OFF", term.clean())
            self.assertIn("overlay = false",
                          (self.root / "config/openfg/conf.toml").read_text())

            # Click the Config tab, then the multiplier field row.
            term.buffer.clear()
            term.click(24, 2)
            term.read(0.5)
            self.assertIn("CONFIG", term.clean())
            self.assertIn("Frame generation", term.clean())
            term.buffer.clear()
            term.click(45, 10)  # Multiplier field row in Frame generation
            term.read(0.4)
            self.assertIn("Edit Multiplier", term.clean())
            term.write("4\r")
            time.sleep(0.2)
            term.read(0.4)
            self.assertIn("Updated Multiplier", term.clean())
            # Click Save in the right panel.
            term.buffer.clear()
            term.click(32, 27)
            term.read(0.5)
            saved = (self.root / "config/openfg/conf.toml").read_text()
            self.assertIn("multiplier = 4", saved)

            # Help popup and keyboard tab navigation.
            term.buffer.clear()
            term.write("?")
            term.read(0.4)
            self.assertIn("OpenFG CLI UI — full-screen", term.clean())
            term.write("\x1b")
            term.read(0.2)
            term.write("\t")  # Config -> Overlay tab
            term.read(0.4)
            self.assertIn("OVERLAY LAYOUT", term.clean())
        finally:
            code = term.close()
        self.assertEqual(code, 0)

    def test_profiles_games_themes_bundle(self):
        term = TuiPty(self.env, cols=100, rows=30)
        try:
            term.read(0.8)
            # Profiles tab -> New button -> create profile.
            term.buffer.clear()
            term.write("5")
            term.read(0.4)
            self.assert_readable_styles(bytes(term.buffer))
            self.assertIn("PROFILES", term.clean())
            term.click(50, 24)
            term.read(0.4)
            self.assert_readable_styles(bytes(term.buffer))
            self.assertIn("New profile", term.clean())
            term.write("TestGame.exe\r")
            time.sleep(0.2)
            term.read(0.4)
            profile = (self.root / "config/openfg/profiles/"
                       "TestGame.exe.toml")
            self.assertTrue(profile.is_file())
            # Edit opens the profile in Config tab.
            term.buffer.clear()
            term.click(76, 24)
            term.read(0.4)
            self.assertIn("CONFIG — TestGame.exe.toml", term.clean())
            self.assertIn("Editing profile TestGame.exe", term.clean())

            # Games tab -> Add game form.
            term.buffer.clear()
            term.write("6")
            term.read(0.4)
            term.click(52, 26)
            term.read(0.4)
            self.assertIn("Add saved game", term.clean())
            term.write("Manual.exe\tManual Game\t/tmp/Manual.exe\r")
            time.sleep(0.2)
            term.read(0.4)
            games = json.loads(
                (self.root / "config/openfg/games.json").read_text())
            self.assertTrue(any(g["process"] == "Manual.exe"
                                for g in games["games"]))

            # Themes tab -> select Mine -> Use for config.
            term.buffer.clear()
            term.write("7")
            term.read(0.4)
            term.click(10, 6)  # "mine" row
            term.read(0.3)
            term.buffer.clear()
            term.click(55, 26)  # "Use for config"
            term.read(0.4)
            saved = (self.root / "config/openfg/conf.toml").read_text()
            self.assertIn('theme = "mine"', saved)

            # Bundle tab -> Preview -> Create bundle.
            (self.root / "state/openfg/layer.log").write_text(
                "[openfg] test log\n", encoding="utf-8")
            term.buffer.clear()
            term.write("8")
            term.read(0.4)
            self.assertIn("BUNDLE OPTIONS", term.clean())
            term.click(6, 27)  # Preview
            term.read(1.2)
            self.assertIn("Collected", term.clean())
            term.click(20, 27)  # Create bundle
            term.read(0.8)
            files = list((self.root / "state/openfg/support").glob("*.zip"))
            self.assertEqual(len(files), 1)
            with zipfile.ZipFile(files[0]) as archive:
                self.assertIn("manifest.json", archive.namelist())
        finally:
            code = term.close()
        self.assertEqual(code, 0)

    def test_live_controls_and_overlay_theme(self):
        self.write_status(multiplier=2)
        term = TuiPty(self.env, cols=100, rows=30)
        try:
            term.read(0.8)
            term.write("2")
            term.read(0.4)
            self.assertIn("RUNTIME CONTROLS", term.clean())
            # Click Fill target row -> input popup -> Esc cancels.
            term.click(10, 11)
            term.read(0.4)
            self.assertIn("Fill target", term.clean())
            term.write("\x1b")
            term.read(0.3)
            self.assertNotIn("fill_fps", self.control_text())
            # Click Multiplier row -> choice popup -> Down + Enter -> 3x.
            term.click(10, 10)
            term.read(0.4)
            self.assertIn("Multiplier", term.clean())
            term.write("\x1b[B\r")
            term.read(0.4)
            self.assertIn("multiplier = 3", self.control_text())
            # Click overlay Items row -> multiselect -> toggle fps off -> OK.
            term.click(60, 13)
            term.read(0.4)
            self.assertIn("Overlay items", term.clean())
            term.write(" \r")
            term.read(0.4)
            self.assertIn("overlay_items = mode,state", self.control_text())
            # Overlay tab: select Mine theme and save it to conf.toml.
            term.buffer.clear()
            term.write("4")
            term.read(0.4)
            self.assertIn("SAVED OVERLAY & THEMES", term.clean())
            term.click(60, 16)
            term.read(0.3)
            term.buffer.clear()
            term.click(55, 26)
            term.read(0.4)
            saved = (self.root / "config/openfg/conf.toml").read_text()
            self.assertIn('theme = "mine"', saved)
        finally:
            code = term.close()
        self.assertEqual(code, 0)

    def test_stale_status_controls_reflect_saved_changes(self):
        # A closed game leaves a stale status.json behind; the quick controls
        # must not keep displaying its old overlay/multiplier values.
        status_path = self.root / "state/openfg/status.json"
        status_path.write_text(json.dumps({
            "pid": 9999, "process": "OldGame.exe", "state": "generating",
            "updated": 1, "multiplier": 2, "overlay": True,
            "app_fps": 60.0, "presented_fps": 120.0, "overhead_ms": 1.0,
            "paused": False, "benchmark": False, "fill_fps": 0,
            "target_fps": 0, "max_presented_fps": 0, "generator": "ffx",
            "performance_mode": False,
        }), encoding="utf-8")
        conf = self.root / "config/openfg/conf.toml"
        term = TuiPty(self.env, cols=100, rows=30)
        try:
            term.read(0.8)
            self.assertIn("stale status", term.clean())
            self.assertIn("Overlay ON", term.clean())
            term.buffer.clear()
            term.click(56, 5)  # quick-control Overlay toggle
            term.read(0.5)
            text = term.clean()
            self.assertIn("Overlay OFF", text)
            self.assertNotIn("Overlay ON", text)
            self.assertIn("overlay = false", conf.read_text())
            self.assertFalse(
                (self.root / "state/openfg/control").exists())
            term.buffer.clear()
            term.click(59, 9)  # quick-control 3x multiplier chip
            term.read(0.5)
            text = term.clean()
            raw = bytes(term.buffer).decode("utf-8", "replace")
            self.assertIn("3x ffx", text)
            self.assertIn("48;2;255;255;255m 3x ", raw)
            self.assertNotIn("48;2;255;255;255m 2x ", raw)
            self.assertIn("multiplier = 3", conf.read_text())
        finally:
            code = term.close()
        self.assertEqual(code, 0)

    def test_settings_work_without_active_game(self):
        term = TuiPty(self.env, cols=100, rows=30)
        conf = self.root / "config/openfg/conf.toml"
        try:
            term.read(0.8)
            self.assertIn("no active game", term.clean())
            # Dashboard Overlay toggle saves to conf.toml without a game.
            term.click(56, 5)
            term.read(0.5)
            saved = conf.read_text()
            self.assertIn("overlay = false", saved)
            self.assertIn("saved to conf.toml", term.clean())
            self.assertFalse((self.root / "state/openfg/control").exists())

            # Live tab works without a game and persists changes.
            term.buffer.clear()
            term.write("2")
            term.read(0.4)
            self.assertIn("RUNTIME CONTROLS", term.clean())
            term.click(10, 11)  # Fill target row
            term.read(0.4)
            term.write("144\r")
            term.read(0.5)
            self.assertIn("fill_fps = 144", conf.read_text())
            term.click(10, 10)  # Multiplier row -> choice popup
            term.read(0.4)
            term.write("\x1b[B\r")  # 2x -> 3x
            term.read(0.5)
            self.assertIn("multiplier = 3", conf.read_text())
            term.click(10, 7)  # Overlay toggle
            term.read(0.4)
            self.assertIn("overlay = true", conf.read_text())
            term.click(10, 9)  # Benchmark toggle
            term.read(0.4)
            self.assertIn("benchmark = true", conf.read_text())
            # Pause is runtime-only: warn and don't invent a config key.
            term.buffer.clear()
            term.click(10, 8)
            term.read(0.4)
            self.assertIn("runtime-only", term.clean())
            self.assertNotIn("paused =", conf.read_text())

            # Overlay tab theme change saves to conf.toml with no game.
            term.buffer.clear()
            term.write("4")
            term.read(0.4)
            term.click(10, 13)  # Theme row in Overlay layout
            term.read(0.4)
            term.write("\x1b[B\r")  # default -> mine
            term.read(0.5)
            self.assertIn('theme = "mine"', conf.read_text())
        finally:
            code = term.close()
        self.assertEqual(code, 0)

    def test_small_window_compact_layouts(self):
        self.write_status()
        for cols, rows in ((60, 18), (40, 12)):
            with self.subTest(cols=cols, rows=rows):
                term = TuiPty(self.env, cols=cols, rows=rows)
                try:
                    term.read(0.9)
                    text = term.clean()
                    self.assertIn("DASHBOARD", text)
                    self.assertIn("Overlay", text)
                    # Every tab renders in compact mode without a warning or
                    # traceback and keeps its main panel visible.
                    for key, needle in (
                            ("2", "LIVE CONTROLS"),
                            ("3", "CONFIG —"),
                            ("4", "OVERLAY LAYOUT"),
                            ("5", "PROFILES"),
                            ("6", "SAVED GAMES"),
                            ("7", "USER THEMES"),
                            ("8", "BUNDLE"),
                    ):
                        term.buffer.clear()
                        term.write(key)
                        term.read(0.4)
                        screen = term.clean()
                        self.assertIn(needle, screen)
                        self.assertNotIn("Traceback", screen)
                        self.assertNotIn("Terminal is small", screen)
                finally:
                    code = term.close()
                self.assertEqual(code, 0)

    def test_switch_to_gui(self):
        bindir = self.root / "bin"
        bindir.mkdir()
        marker = self.root / "gui-launched"
        launcher = bindir / "openfg-gui"
        launcher.write_text(f"#!/bin/sh\ntouch '{marker}'\n",
                            encoding="utf-8")
        launcher.chmod(0o755)
        env = self.env.copy()
        env["PATH"] = f"{bindir}:{env.get('PATH', '')}"
        term = TuiPty(env, cols=100, rows=30)
        try:
            term.read(0.8)
            term.write("g")
            deadline = time.time() + 3
            while time.time() < deadline and not marker.exists():
                term.read(0.1)
            self.assertTrue(marker.exists())
            term.proc.wait(timeout=3)
        finally:
            term.close()
        self.assertEqual(term.proc.returncode, 0)


if __name__ == "__main__":
    unittest.main()
