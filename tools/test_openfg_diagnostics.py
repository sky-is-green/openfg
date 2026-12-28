#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests for gui/openfg_diagnostics.py."""

import hashlib
import importlib.util
import json
import tempfile
import unittest
import zipfile
from pathlib import Path

DIAG = Path(__file__).resolve().parent.parent / "gui" / "openfg_diagnostics.py"
spec = importlib.util.spec_from_file_location("openfg_diagnostics", DIAG)
diagnostics = importlib.util.module_from_spec(spec)
spec.loader.exec_module(diagnostics)


class DiagnosticsTest(unittest.TestCase):
    def make_tree(self, root: Path):
        config_dir = root / "config"
        profiles = config_dir / "profiles"
        state = root / "state"
        benchmark = state / "benchmark"
        profiles.mkdir(parents=True)
        benchmark.mkdir(parents=True)
        conf = config_dir / "conf.toml"
        conf.write_text("[openfg]\nenabled = true\n", encoding="utf-8")
        games = config_dir / "games.json"
        games.write_text(json.dumps({
            "version": 1,
            "games": [{
                "process": "TestGame.exe",
                "title": "Test Game",
                "path": "/home/tester/Games/TestGame.exe",
                "last_used": 1,
            }],
        }), encoding="utf-8")
        profile = profiles / "TestGame.exe.toml"
        profile.write_text(
            'video_processes = ["TestGame.exe"]\n'
            'benchmark_path = "/home/tester/bench"\n', encoding="utf-8")
        status = state / "status.json"
        status.write_text(json.dumps({
            "pid": 42, "process": "TestGame.exe",
            "state": "generating", "updated": 1,
        }), encoding="utf-8")
        control = state / "control"
        control.write_text("pid = 42\noverlay = true\n", encoding="utf-8")
        log = state / "layer.log"
        log.write_text(
            "[00:00:00] process TestGame.exe on /home/tester/game\n"
            "[00:00:01] host hostbox hello\n", encoding="utf-8")
        (benchmark / "old.json").write_text('{"old": true}\n',
                                            encoding="utf-8")
        (benchmark / "latest.json").write_text('{"latest": true}\n',
                                               encoding="utf-8")
        # Make sure old.json is older than latest.json.
        import os
        os.utime(benchmark / "old.json", (1, 1))
        os.utime(benchmark / "latest.json", (2, 2))
        return {
            "config_path": conf,
            "profiles_dir": profiles,
            "games_path": games,
            "status_path": status,
            "control_path": control,
            "layer_log_path": log,
            "benchmark_dir": benchmark,
        }

    def collect(self, paths, **kwargs):
        options = dict(
            app_version="0.1-test",
            config_path=paths["config_path"],
            profiles_dir=paths["profiles_dir"],
            games_path=paths["games_path"],
            status_path=paths["status_path"],
            control_path=paths["control_path"],
            layer_log_path=paths["layer_log_path"],
            benchmark_dir=paths["benchmark_dir"],
            overlay_info="overlay_theme: mine\n",
            run_commands=False,
            home="/home/tester",
            username="tester",
            hostname="hostbox",
            now=1700000000,
        )
        options.update(kwargs)
        return diagnostics.collect_bundle(**options)

    def test_collect_redaction_and_manifest(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            bundle = self.collect(self.make_tree(root),
                                  redact_private=True,
                                  redact_processes=True)
            by_name = {entry.name: entry.text() for entry in bundle.files}
            self.assertIn("README.txt", by_name)
            self.assertIn("manifest.json", by_name)
            self.assertIn("environment.txt", by_name)
            self.assertIn("status.json", by_name)
            self.assertIn("control", by_name)
            self.assertIn("config/conf.toml", by_name)
            self.assertIn("config/games.json", by_name)
            self.assertIn("config/profiles/profile-01.toml", by_name)
            self.assertNotIn("config/profiles/TestGame.exe.toml", by_name)
            self.assertIn("logs/layer.log", by_name)
            self.assertIn("benchmark/latest-summary.json", by_name)
            self.assertIn("overlay.txt", by_name)
            self.assertNotIn("TestGame.exe", "".join(by_name.values()))
            self.assertNotIn("Test Game", "".join(by_name.values()))
            self.assertNotIn("/home/tester", "".join(by_name.values()))
            self.assertNotIn("hostbox", "".join(by_name.values()))
            self.assertIn("<process>", by_name["status.json"])
            self.assertIn("<game-title>", by_name["config/games.json"])
            self.assertIn("~", by_name["config/games.json"])
            self.assertIn("<user>", by_name["environment.txt"])
            self.assertIn("<host>", by_name["environment.txt"])
            self.assertIn("<process>", by_name["config/profiles/profile-01.toml"])
            self.assertIn('{"latest": true}', by_name["benchmark/latest-summary.json"])
            self.assertEqual(bundle.missing, [])
            manifest = json.loads(by_name["manifest.json"])
            self.assertEqual(manifest["format"],
                             diagnostics.BUNDLE_FORMAT)
            self.assertEqual(manifest["version"], diagnostics.BUNDLE_VERSION)
            self.assertEqual(manifest["options"]["redact_processes"], True)
            self.assertEqual(manifest["options"]["redact_private"], True)
            files = {item["path"]: item for item in manifest["files"]}
            self.assertIn("README.txt", files)
            for entry in bundle.files:
                if entry.name == "manifest.json":
                    continue
                self.assertEqual(files[entry.name]["size"], entry.size)
                self.assertEqual(
                    files[entry.name]["sha256"],
                    hashlib.sha256(entry.data).hexdigest())

    def test_options_and_missing(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            paths = self.make_tree(root)
            paths["layer_log_path"].unlink()
            bundle = self.collect(
                paths, include_config=False, include_logs=True,
                include_benchmark=False, redact_private=False,
                redact_processes=False, overlay_info="")
            names = [entry.name for entry in bundle.files]
            self.assertNotIn("config/conf.toml", names)
            self.assertNotIn("config/games.json", names)
            self.assertNotIn("benchmark/latest-summary.json", names)
            self.assertIn("status.json", names)
            self.assertNotIn("overlay.txt", names)
            self.assertNotIn("overlay.txt", bundle.missing)
            self.assertIn("logs/layer.log", bundle.missing)
            self.assertEqual(bundle.missing, ["logs/layer.log"])
            status = next(e for e in bundle.files if e.name == "status.json")
            self.assertIn("TestGame.exe", status.text())

    def test_write_bundle_and_default_path(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            bundle = self.collect(self.make_tree(root))
            first = diagnostics.default_bundle_path(root / "support",
                                                    now=1700000000)
            self.assertTrue(first.name.startswith("openfg-support-"))
            self.assertTrue(first.name.endswith(".zip"))
            target = diagnostics.write_bundle(bundle, first)
            self.assertEqual(target, first)
            with zipfile.ZipFile(target) as archive:
                names = set(archive.namelist())
                self.assertIn("README.txt", names)
                self.assertIn("manifest.json", names)
                self.assertEqual(
                    archive.read("manifest.json").decode("utf-8"),
                    next(e for e in bundle.files
                         if e.name == "manifest.json").text())
            second = diagnostics.default_bundle_path(root / "support",
                                                     now=1700000000)
            self.assertNotEqual(first, second)
            self.assertIn("-1.zip", second.name)


if __name__ == "__main__":
    unittest.main()
