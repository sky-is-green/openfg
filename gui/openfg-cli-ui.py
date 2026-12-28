#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""OpenFG CLI UI - interactive terminal control panel.

This is the terminal counterpart to openfg Control. It edits the same
config/profile/games files and the same live runtime control file as the GUI
and OSD; it never injects input into a game and never uploads anything.
"""

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

import openfg_diagnostics
import openfg_games
import openfg_profiles
import openfg_steam
from openfg_config import default_config, load_config, save_config_to
from openfg_shared import (
    OVERLAY_DETAILS,
    OVERLAY_FONTS,
    OVERLAY_ITEMS,
    OVERLAY_POSITIONS,
    clear_control,
    config_path,
    control_path,
    current_control_value,
    launch_gui,
    list_overlay_themes,
    parse_theme_file,
    profiles_dir,
    read_control,
    read_status,
    state_dir,
    status_is_stale,
    status_path,
    theme_path,
    themes_dir,
    update_control,
)

APP_VERSION = "0.1.0-preview1"
COLOR = False
CLEAR = False
INTERACTIVE = False


class ExitUI(Exception):
    """EOF / quit request while reading input."""


def paint(code: str, text: str) -> str:
    return f"\033[{code}m{text}\033[0m" if COLOR else text


def bold(text: str) -> str:
    return paint("1", text)


def dim(text: str) -> str:
    return paint("2", text)


def heading(text: str) -> str:
    return paint("1;36", text)


def ok(text: str) -> str:
    return paint("32", text)


def warn(text: str) -> str:
    return paint("33", text)


def error_text(text: str) -> str:
    return paint("31", text)


def clear_screen() -> None:
    if CLEAR:
        sys.stdout.write("\033[2J\033[H")
        sys.stdout.flush()


def ask(prompt: str = "") -> str:
    try:
        return input(prompt)
    except EOFError as exc:
        raise ExitUI() from exc


def pause() -> None:
    if INTERACTIVE:
        ask("\nPress Enter to continue...")


def confirm(question: str, default: bool = True) -> bool:
    suffix = " [Y/n] " if default else " [y/N] "
    while True:
        answer = ask(question + suffix).strip().lower()
        if not answer:
            return default
        if answer in ("y", "yes", "on", "1"):
            return True
        if answer in ("n", "no", "off", "0"):
            return False
        print("Please answer y or n.")


def parse_bool(text: str):
    value = text.strip().lower()
    if value in ("on", "true", "1", "yes", "y"):
        return True
    if value in ("off", "false", "0", "no", "n"):
        return False
    return None


def find_cli():
    env = os.environ.get("OPENFG_CLI")
    if env and Path(env).is_file():
        return env
    repo = Path(__file__).resolve().parent.parent
    candidates = [
        repo / "build" / "openfg-cli",
        Path.home() / ".local" / "bin" / "openfg-cli",
        shutil.which("openfg-cli"),
    ]
    for candidate in candidates:
        if candidate and Path(candidate).is_file():
            return str(candidate)
    return None


def find_probe():
    env = os.environ.get("OPENFG_PROBE")
    if env and Path(env).is_file():
        return env
    repo = Path(__file__).resolve().parent.parent
    candidates = [
        repo / "build" / "openfg-gpu-probe",
        Path.home() / ".local" / "bin" / "openfg-gpu-probe",
        shutil.which("openfg-gpu-probe"),
    ]
    for candidate in candidates:
        if candidate and Path(candidate).is_file():
            return str(candidate)
    return None


def run_cli_validate(path: Path) -> tuple[bool, str]:
    cli = find_cli()
    if not cli:
        return True, "openfg-cli not found; saved without validation"
    try:
        proc = subprocess.run(
            [cli, "validate", str(path)], capture_output=True, text=True)
    except OSError as exc:
        return True, f"cannot run openfg-cli: {exc}"
    message = ((proc.stdout or "") + (proc.stderr or "")).strip()
    return proc.returncode == 0, message or f"exit code {proc.returncode}"


def validate_config_data(config: dict) -> tuple[bool, str]:
    try:
        with tempfile.TemporaryDirectory(prefix="openfg-cli-ui-") as temp:
            probe = Path(temp) / "conf.toml"
            save_config_to(probe, config)
            return run_cli_validate(probe)
    except (OSError, TypeError, ValueError, KeyError) as exc:
        return False, f"Cannot validate config: {exc}"


def active_status():
    status = read_status()
    if not status or status_is_stale(status):
        return None
    try:
        pid = int(status.get("pid", 0))
    except (TypeError, ValueError):
        pid = 0
    return status if pid > 0 else None


def target_pid() -> int:
    status = active_status()
    if status:
        return int(status.get("pid", 0))
    raw = ask("No fresh active game. Enter target PID (blank cancels): ")
    raw = raw.strip()
    if not raw.isdigit() or int(raw) <= 0:
        return 0
    return int(raw)


def format_fill(value) -> str:
    try:
        number = int(value)
    except (TypeError, ValueError):
        return str(value)
    if number < 0:
        return "-1 (auto display refresh)"
    if number == 0:
        return "0 (off)"
    return f"{number} fps"


def format_cap(value) -> str:
    try:
        number = int(value)
    except (TypeError, ValueError):
        return str(value)
    if number < 0:
        return "-1 (auto display refresh)"
    if number == 0:
        return "0 (off)"
    return f"{number} fps"


def status_summary() -> str:
    status = read_status()
    if not status:
        return "no active game"
    fresh = not status_is_stale(status)
    process = str(status.get("process") or "unknown")
    pid = status.get("pid", 0)
    if not fresh:
        return f"stale status for {process} (pid {pid})"
    state = str(status.get("state") or "idle")
    if status.get("paused") or state == "paused":
        state = "paused"
    return (f"{process} (pid {pid}) · {state} · "
            f"{float(status.get('app_fps', 0) or 0):.1f} -> "
            f"{float(status.get('presented_fps', 0) or 0):.1f} fps")


def print_header() -> None:
    print(bold("OpenFG CLI UI") + "  " + dim(APP_VERSION))
    print(dim(f"Config : {config_path()}"))
    print(dim(f"Themes : {themes_dir()}"))
    print(dim(f"Status : {status_summary()}"))
    print("=" * 72)


def overlay_saved_summary() -> None:
    config = load_config()
    print(bold("Saved overlay settings"))
    print(f"  enabled     : {'on' if config.get('overlay') else 'off'}")
    print(f"  position    : {config.get('overlay_position')}")
    print(f"  margin      : {config.get('overlay_margin')} px")
    print(f"  opacity     : {config.get('overlay_opacity')}%")
    print(f"  size        : {config.get('overlay_size')} (0 = auto)")
    print(f"  font        : {config.get('overlay_font')}")
    print(f"  detail      : {config.get('overlay_detail')}")
    print(f"  theme       : {config.get('overlay_theme', 'default')}")
    print(f"  single line : {'on' if config.get('overlay_single_line') else 'off'}")
    print("  items       : " +
          ", ".join(str(item) for item in config.get("overlay_items", [])))


def print_dashboard() -> bool:
    clear_screen()
    print_header()
    status = read_status()
    fresh = bool(status) and not status_is_stale(status)
    print()
    print(bold("Live layer status"))
    if not status:
        print(f"  no active game (no status at {status_path()})")
    else:
        process = status.get("process") or "unknown"
        state = status.get("state") or "idle"
        paused = bool(status.get("paused")) or state == "paused"
        suffix = " (stale)" if not fresh else ""
        print(f"  process  : {process} (pid {status.get('pid', 0)}){suffix}")
        print(f"  state    : {state}{' (paused)' if paused else ''}")
        print(f"  fps      : {float(status.get('app_fps', 0) or 0):.1f} app -> "
              f"{float(status.get('presented_fps', 0) or 0):.1f} presented "
              f"({float(status.get('overhead_ms', 0) or 0):.2f} ms overhead)")
        print(f"  mode     : {status.get('multiplier', 2)}x "
              f"{status.get('generator', 'ffx')}, "
              f"{'half-res' if status.get('performance_mode') else 'full-res'}, "
              f"fill {format_fill(status.get('fill_fps', 0))}, "
              f"target {status.get('target_fps', 0)} fps, "
              f"max presented {format_cap(status.get('max_presented_fps', 0))}")
        vrr = ("active" if status.get("vrr_enabled")
               else "capable" if status.get("vrr_capable") else "not capable")
        print(f"  VRR      : {vrr}")
        print(f"  overlay  : {'on' if status.get('overlay') else 'off'}")
        print(f"  benchmark: {'recording' if status.get('benchmark') else 'off'}")
        if status.get("benchmark"):
            print(f"    samples : {status.get('benchmark_samples', 0)} "
                  f"({float(status.get('benchmark_app_fps', 0) or 0):.1f} app -> "
                  f"{float(status.get('benchmark_presented_fps', 0) or 0):.1f} presented)")
            print(f"    frames  : p50 {float(status.get('benchmark_p50_ms', 0) or 0):.2f} / "
                  f"p95 {float(status.get('benchmark_p95_ms', 0) or 0):.2f} / "
                  f"p99 {float(status.get('benchmark_p99_ms', 0) or 0):.2f} ms")
            print(f"    lows    : 1% {float(status.get('benchmark_low1_fps', 0) or 0):.1f} / "
                  f"0.1% {float(status.get('benchmark_low01_fps', 0) or 0):.1f} fps, "
                  f"jitter {float(status.get('benchmark_jitter_ms', 0) or 0):.2f} ms")
            print(f"    overhead: {float(status.get('benchmark_overhead_ms', 0) or 0):.2f} ms "
                  f"(p95 {float(status.get('benchmark_overhead_p95_ms', 0) or 0):.2f} ms)")
            if status.get("benchmark_csv"):
                print(f"    CSV     : {status.get('benchmark_csv')}")
            if status.get("benchmark_json"):
                print(f"    summary : {status.get('benchmark_json')}")

    print()
    print(bold("Live overrides"))
    overrides = read_control()
    if not overrides:
        print("  none")
    else:
        for key, value in overrides.items():
            if key == "overlay_items" and isinstance(value, list):
                value = ",".join(str(item) for item in value)
            print(f"  {key} = {value}")

    print()
    print(bold("Configuration"))
    config = load_config()
    print(f"  file     : {config_path()} "
          f"({'found' if config_path().is_file() else 'missing, defaults'})")
    print(f"  enabled  : {'on' if config.get('enabled') else 'off'}, "
          f"{config.get('multiplier')}x {config.get('generator')}, "
          f"pacing {config.get('pacing')}, "
          f"fill {format_fill(config.get('fill_fps', 0))}, "
          f"target {config.get('target_fps', 0)} fps, "
          f"max presented {format_cap(config.get('max_presented_fps', 0))}")
    print(f"  overlay  : {'on' if config.get('overlay') else 'off'} at "
          f"{config.get('overlay_position')}, theme {config.get('overlay_theme', 'default')}, "
          f"items {', '.join(str(i) for i in config.get('overlay_items', []))}")
    print(f"  benchmark: {'on' if config.get('benchmark') else 'off'}, "
          f"debug {'on' if config.get('debug') else 'off'}, "
          f"present timing {'on' if config.get('present_timing') else 'off'}")
    games = openfg_games.load_games()
    profiles = sorted(profiles_dir().glob("*.toml")) if profiles_dir().is_dir() else []
    print(f"  saved games: {len(games)} · profiles: {len(profiles)} · "
          f"user themes: {len(list_overlay_themes())}")
    print()
    pause()
    return True


def _write_live(pid: int, updates: dict) -> bool:
    if update_control(pid, updates):
        print(ok("Updated live control for pid ") + str(pid) + ".")
        return True
    print(error_text(f"Cannot write {control_path()}."))
    return False


def _toggle_live(pid: int, key: str, label: str) -> None:
    status = read_status()
    current = current_control_value(pid, key, status)
    if current is None:
        current = bool(status.get(key, False)) if status else False
    value = not bool(current)
    if _write_live(pid, {key: value}):
        print(f"{label}: {'on' if value else 'off'}")


def _reset_live(pid: int, overlay_only: bool = False) -> None:
    current = read_control()
    attached = (int(current.get("pid", 0)) == pid and
                current.get("attached") is True)
    if overlay_only:
        keys = ("overlay_position", "overlay_margin", "overlay_opacity",
                "overlay_size", "overlay_font", "overlay_detail",
                "overlay_theme", "overlay_single_line", "overlay_items")
        if _write_live(pid, {key: None for key in keys}):
            print("Overlay layout overrides cleared.")
        return
    if attached:
        keys = ("overlay", "paused", "benchmark", "multiplier", "fill_fps",
                "target_fps", "max_presented_fps", "overlay_position",
                "overlay_margin", "overlay_opacity", "overlay_size",
                "overlay_font", "overlay_detail", "overlay_theme",
                "overlay_single_line", "overlay_items")
        updates = {"attached": True, **{key: None for key in keys}}
        if update_control(pid, updates):
            print(ok("Live overrides cleared; attachment kept."))
        return
    if clear_control(pid):
        print(ok("Live overrides cleared."))
    else:
        print(error_text("Cannot clear live overrides."))


def _prompt_int(label: str, minimum: int, maximum: int):
    raw = ask(f"{label} [{minimum}..{maximum}] (blank cancels): ").strip()
    if not raw:
        return None
    try:
        value = int(raw)
    except ValueError:
        print(error_text("Enter an integer."))
        return None
    if value < minimum or value > maximum:
        print(error_text(f"Value must be between {minimum} and {maximum}."))
        return None
    return value


def live_overlay_menu() -> None:
    while True:
        clear_screen()
        pid = target_pid()
        if not pid:
            pause()
            return
        print(bold(f"Live overlay layout for pid {pid}"))
        print("  1) Position")
        print("  2) Margin (0..512 px, 0 = auto)")
        print("  3) Opacity (0..100)")
        print("  4) Size (0 = auto, 1..4)")
        print("  5) Font (pixel, compact)")
        print("  6) Detail (compact, normal, detailed)")
        print("  7) Theme (name, path or default)")
        print("  8) Single-line mode (on/off)")
        print("  9) Items (comma-separated)")
        print("  0) Back")
        choice = ask("Choice: ").strip().lower()
        if choice in ("0", "q", "b", ""):
            return
        updates = None
        if choice == "1":
            raw = ask("Position [" + ", ".join(OVERLAY_POSITIONS) + "]: ").strip()
            if raw:
                if raw not in OVERLAY_POSITIONS:
                    print(error_text("Invalid position."))
                else:
                    updates = {"overlay_position": raw}
        elif choice == "2":
            value = _prompt_int("Margin", 0, 512)
            if value is not None:
                updates = {"overlay_margin": value}
        elif choice == "3":
            value = _prompt_int("Opacity", 0, 100)
            if value is not None:
                updates = {"overlay_opacity": value}
        elif choice == "4":
            value = _prompt_int("Size", 0, 4)
            if value is not None:
                updates = {"overlay_size": value}
        elif choice == "5":
            raw = ask("Font [pixel, compact]: ").strip()
            if raw:
                if raw not in OVERLAY_FONTS:
                    print(error_text("Invalid font."))
                else:
                    updates = {"overlay_font": raw}
        elif choice == "6":
            raw = ask("Detail [compact, normal, detailed]: ").strip()
            if raw:
                if raw not in OVERLAY_DETAILS:
                    print(error_text("Invalid detail."))
                else:
                    updates = {"overlay_detail": raw}
        elif choice == "7":
            print("Available themes: default, " +
                  ", ".join(theme_id for theme_id, _name
                            in list_overlay_themes()) or "none")
            raw = ask("Theme name/path: ").strip()
            if raw:
                if len(raw) > 256 or "\n" in raw or "\r" in raw:
                    print(error_text("Theme must be a single line (max 256)."))
                else:
                    updates = {"overlay_theme": raw}
        elif choice == "8":
            raw = ask("Single-line [on/off]: ").strip()
            parsed = parse_bool(raw)
            if parsed is None:
                print(error_text("Enter on or off."))
            else:
                updates = {"overlay_single_line": parsed}
        elif choice == "9":
            raw = ask("Items [" + ", ".join(OVERLAY_ITEMS) + "]: ").strip()
            if raw:
                items = [part.strip() for part in raw.split(",") if part.strip()]
                if not items:
                    print(error_text("Select at least one item."))
                elif any(item not in OVERLAY_ITEMS for item in items):
                    print(error_text("Unknown overlay item."))
                else:
                    updates = {"overlay_items": items}
        else:
            print(error_text("Unknown choice."))
        if updates:
            _write_live(pid, updates)
        pause()


def overlay_menu() -> None:
    while True:
        clear_screen()
        print_header()
        print()
        overlay_saved_summary()
        print(f"  themes folder: {themes_dir()}")
        user_themes = list_overlay_themes()
        if user_themes:
            print("  user themes  : " +
                  ", ".join(f"{tid} ({name})" for tid, name in user_themes))
        else:
            print("  user themes  : none (create .toml files in the themes folder)")
        print()
        print("  1) Edit saved overlay settings in conf.toml")
        print("  2) Edit live overlay layout for the active game")
        print("  3) Apply saved overlay layout live to the active game")
        print("  4) Reset live overlay layout overrides")
        print("  5) Manage / check user themes")
        print("  0) Back")
        choice = ask("Choice: ").strip().lower()
        if choice in ("0", "q", "b", ""):
            return
        if choice == "1":
            edit_config_group(config_path(), "Overlay layout and theme",
                              "overlay")
        elif choice == "2":
            live_overlay_menu()
        elif choice == "3":
            pid = target_pid()
            if not pid:
                pause()
                continue
            config = load_config()
            updates = {
                "overlay": bool(config.get("overlay")),
                "overlay_position": config.get("overlay_position"),
                "overlay_margin": int(config.get("overlay_margin", 0)),
                "overlay_opacity": int(config.get("overlay_opacity", 90)),
                "overlay_size": int(config.get("overlay_size", 0)),
                "overlay_font": config.get("overlay_font"),
                "overlay_detail": config.get("overlay_detail"),
                "overlay_theme": config.get("overlay_theme", "default"),
                "overlay_single_line": bool(
                    config.get("overlay_single_line", False)),
                "overlay_items": list(config.get("overlay_items", [])),
            }
            if _write_live(pid, updates):
                print("Applied saved overlay layout live. Save conf.toml to "
                      "keep it for future launches.")
            pause()
        elif choice == "4":
            pid = target_pid()
            if pid:
                _reset_live(pid, overlay_only=True)
            pause()
        elif choice == "5":
            themes_menu()
        else:
            print(error_text("Unknown choice."))
            pause()


def live_controls_menu() -> None:
    while True:
        clear_screen()
        print_header()
        print()
        print(bold("Live controls"))
        print("Targets the fresh active game; all changes are mirrored to the "
              "control file and apply without restarting.")
        print("  1) Attach (attached = true)")
        print("  2) Detach / stop frame generation (attached = false)")
        print("  3) Toggle FPS overlay")
        print("  4) Toggle pause / resume generation")
        print("  5) Toggle benchmark recording")
        print("  6) Set multiplier (2, 3 or 4)")
        print("  7) Set fill target (-1 auto, 0 off, 1..1000 fps)")
        print("  8) Set start-below source rate (0..1000 fps)")
        print("  9) Set max presented cap (-1 auto, 0 off, 20..1000 fps)")
        print(" 10) Overlay layout and theme")
        print(" 11) Reset all live overrides")
        print("  0) Back")
        choice = ask("Choice: ").strip().lower()
        if choice in ("0", "q", "b", ""):
            return
        if choice == "10":
            overlay_menu()
            continue
        pid = target_pid()
        if not pid:
            pause()
            continue
        if choice == "1":
            _write_live(pid, {"attached": True})
        elif choice == "2":
            _write_live(pid, {"attached": False})
        elif choice == "3":
            _toggle_live(pid, "overlay", "FPS overlay")
        elif choice == "4":
            _toggle_live(pid, "paused", "Pause generation")
        elif choice == "5":
            _toggle_live(pid, "benchmark", "Benchmark recording")
        elif choice == "6":
            raw = ask("Multiplier [2, 3, 4]: ").strip()
            if raw in ("2", "3", "4"):
                _write_live(pid, {"multiplier": int(raw)})
            elif raw:
                print(error_text("Multiplier must be 2, 3 or 4."))
        elif choice == "7":
            raw = ask("Fill target (-1 auto, 0 off, 1..1000) "
                      "(blank cancels): ").strip()
            if raw:
                try:
                    value = int(raw)
                except ValueError:
                    value = None
                if value is None or value < -1 or value > 1000:
                    print(error_text("Fill target must be -1, 0 or 1..1000."))
                else:
                    _write_live(pid, {"fill_fps": value})
        elif choice == "8":
            value = _prompt_int("Start-below source rate", 0, 1000)
            if value is not None:
                _write_live(pid, {"target_fps": value})
        elif choice == "9":
            raw = ask("Max presented (-1 auto, 0 off, 20..1000) "
                      "(blank cancels): ").strip()
            if raw:
                try:
                    value = int(raw)
                except ValueError:
                    value = None
                if value is None or not (value in (-1, 0) or 20 <= value <= 1000):
                    print(error_text(
                        "Max presented must be -1, 0 or 20..1000."))
                else:
                    _write_live(pid, {"max_presented_fps": value})
        elif choice == "11":
            _reset_live(pid)
        else:
            print(error_text("Unknown choice."))
        pause()


# ---- configuration / profile editor -------------------------------------

FIELD_LABELS = {
    "enabled": "Auto-start configured games",
    "gpu": "Frame-generation GPU",
    "cross_gpu": "Cross-GPU (DMA-BUF)",
    "multiplier": "Multiplier",
    "fill_fps": "Fill target",
    "overlay": "Show in-game overlay",
    "generator": "Generator",
    "performance_mode": "Performance mode",
    "extra_swapchain_images": "Extra swapchain images",
    "overlay_position": "Overlay position",
    "overlay_margin": "Overlay margin (0=auto)",
    "overlay_opacity": "Overlay opacity %",
    "overlay_size": "Overlay size (0=auto)",
    "overlay_font": "Overlay font",
    "overlay_detail": "Overlay detail",
    "overlay_theme": "Overlay theme",
    "overlay_single_line": "Single-line compact bar",
    "overlay_items": "Overlay items",
    "target_fps": "Start below source fps",
    "max_presented_fps": "Max presented fps",
    "pacing": "Pacing",
    "present_timing": "Present timing",
    "benchmark": "Benchmark mode",
    "benchmark_path": "Benchmark output prefix",
    "debug": "Debug logging",
    "video_processes": "Extra video player names",
    "video_multiplier": "Video multiplier",
    "video_target_fps": "Video target fps",
    "video_performance_mode": "Video performance mode",
    "video_safe": "Video scene-cut guard",
    "hotkey_toggle_overlay": "Hotkey: toggle overlay",
    "hotkey_pause_generation": "Hotkey: pause/resume",
    "hotkey_toggle_osd": "Hotkey: show/hide OSD",
}

GROUP_LABELS = {
    "frame": "Frame generation",
    "overlay": "Overlay layout and theme",
    "gate": "Activation gate, pacing and telemetry",
    "video": "Video profile",
    "hotkeys": "Global hotkeys",
}

GROUP_FIELDS = {
    "frame": [
        "enabled", "gpu", "cross_gpu", "multiplier", "fill_fps", "overlay",
        "generator", "performance_mode", "extra_swapchain_images",
    ],
    "overlay": [
        "overlay_position", "overlay_margin", "overlay_opacity",
        "overlay_size", "overlay_font", "overlay_detail", "overlay_theme",
        "overlay_single_line", "overlay_items",
    ],
    "gate": [
        "target_fps", "max_presented_fps", "pacing", "present_timing",
        "benchmark", "benchmark_path", "debug",
    ],
    "video": [
        "video_processes", "video_multiplier", "video_target_fps",
        "video_performance_mode", "video_safe",
    ],
    "hotkeys": [
        "hotkey_toggle_overlay", "hotkey_pause_generation",
        "hotkey_toggle_osd",
    ],
}

FIELD_HINTS = {
    "gpu": "auto, PCI address, device name or vendor:device",
    "multiplier": "2, 3 or 4",
    "fill_fps": "-1 = display refresh, 0 = off, 1..1000 fps",
    "generator": "ffx, flow, blend, hold or off",
    "extra_swapchain_images": "auto, always or never",
    "overlay_position": ", ".join(OVERLAY_POSITIONS),
    "overlay_margin": "0..512; 0 = auto",
    "overlay_opacity": "0..100",
    "overlay_size": "0 = auto, 1..4",
    "overlay_font": ", ".join(OVERLAY_FONTS),
    "overlay_detail": ", ".join(OVERLAY_DETAILS),
    "overlay_theme": "default, a theme id from the themes folder, or a path",
    "overlay_items": ", ".join(OVERLAY_ITEMS),
    "target_fps": "0 = off, or 20..1000 fps",
    "max_presented_fps": "-1 = display refresh, 0 = off, 20..1000 fps",
    "pacing": "adaptive or capped",
    "benchmark_path": "empty = automatic state benchmark folder",
    "video_processes": "comma-separated process names; '-' clears",
    "video_multiplier": "2, 3 or 4",
    "video_target_fps": "0 = always generate, or 20..1000 fps",
    "hotkey_toggle_overlay": "Qt key sequence (e.g. Meta+Shift+O); '-' clears",
    "hotkey_pause_generation": "Qt key sequence; '-' clears",
    "hotkey_toggle_osd": "Qt key sequence; '-' clears",
}


def format_field_value(key: str, value) -> str:
    if isinstance(value, bool):
        return "on" if value else "off"
    if isinstance(value, list):
        return ", ".join(str(item) for item in value) or "(none)"
    if key == "fill_fps":
        return format_fill(value)
    if key == "max_presented_fps":
        return format_cap(value)
    return str(value)


def parse_field_value(key: str, text: str, current):
    if isinstance(current, bool):
        value = parse_bool(text)
        if value is None:
            raise ValueError("enter on or off")
        return value
    if isinstance(current, list):
        if text == "-":
            return []
        return [part.strip() for part in text.split(",") if part.strip()]
    if isinstance(current, int):
        try:
            return int(text.strip())
        except ValueError as exc:
            raise ValueError("enter an integer") from exc
    return "" if text == "-" else text


def edit_group(config: dict, group: str) -> bool:
    changed = False
    fields = GROUP_FIELDS[group]
    while True:
        clear_screen()
        print(heading(GROUP_LABELS[group]))
        print(dim("Edit a field by number; blank input cancels a field. "
                  "'-' clears a string/list."))
        print()
        for index, key in enumerate(fields, 1):
            print(f"  {index:2}) {FIELD_LABELS[key]:<30} "
                  f"{format_field_value(key, config.get(key))}")
        print("   0) Back")
        choice = ask("Field: ").strip().lower()
        if choice in ("0", "q", "b", ""):
            return changed
        if not choice.isdigit() or not (1 <= int(choice) <= len(fields)):
            print(error_text("Unknown field."))
            pause()
            continue
        key = fields[int(choice) - 1]
        print()
        print(f"{bold(FIELD_LABELS[key])} = "
              f"{format_field_value(key, config.get(key))}")
        if key in FIELD_HINTS:
            print(dim(f"Hint: {FIELD_HINTS[key]}"))
        if key == "overlay_theme":
            print(dim("Available: default, " +
                      (", ".join(tid for tid, _name
                                 in list_overlay_themes()) or "no user themes")))
        text = ask("New value (blank cancels, '-' clears string/list): ").strip()
        if not text:
            continue
        candidate = dict(config)
        try:
            candidate[key] = parse_field_value(key, text, config.get(key))
        except ValueError as exc:
            print(error_text(f"Invalid value: {exc}"))
            pause()
            continue
        valid, message = validate_config_data(candidate)
        if not valid:
            print(error_text(message))
            pause()
            continue
        config.clear()
        config.update(candidate)
        changed = True
        print(ok("Updated (not saved yet)."))
        pause()


def edit_config_file(path: Path, title: str, group: str = "",
                     initial: dict | None = None) -> None:
    path = Path(path)
    try:
        config = dict(initial) if initial is not None else load_config(path)
    except Exception:
        config = default_config()
    if group:
        edit_config_group(path, title, group, initial=config)
        return
    dirty = False
    while True:
        clear_screen()
        print(heading(title))
        print(dim(f"File: {path} "
                  f"({'exists' if path.is_file() else 'new file'})"
                  f"{'  * unsaved changes *' if dirty else ''}"))
        print()
        print("  1) Frame generation")
        print("  2) Overlay layout and theme")
        print("  3) Activation gate, pacing and telemetry")
        print("  4) Video profile")
        print("  5) Global hotkeys")
        print("  s) Save")
        print("  r) Reload from disk")
        print("  v) Validate current values")
        print("  b) Back")
        choice = ask("Choice: ").strip().lower()
        if choice == "1":
            dirty = edit_group(config, "frame") or dirty
        elif choice == "2":
            dirty = edit_group(config, "overlay") or dirty
        elif choice == "3":
            dirty = edit_group(config, "gate") or dirty
        elif choice == "4":
            dirty = edit_group(config, "video") or dirty
        elif choice == "5":
            dirty = edit_group(config, "hotkeys") or dirty
        elif choice == "s":
            valid, message = validate_config_data(config)
            if not valid:
                print(error_text(message))
                pause()
                continue
            try:
                save_config_to(path, config)
            except OSError as exc:
                print(error_text(f"Cannot write {path}: {exc}"))
                pause()
                continue
            dirty = False
            print(ok(f"Saved {path}."))
            print("Changes apply to newly started applications; use live "
                  "controls for a running game.")
            pause()
        elif choice == "r":
            if dirty and not confirm("Discard unsaved changes and reload?",
                                     False):
                continue
            config = load_config(path)
            dirty = False
            print("Reloaded from disk.")
            pause()
        elif choice == "v":
            valid, message = validate_config_data(config)
            print((ok if valid else error_text)(message))
            pause()
        elif choice in ("b", "q", ""):
            if dirty and not confirm("Discard unsaved changes?", False):
                continue
            return
        else:
            print(error_text("Unknown choice."))
            pause()


def edit_config_group(path: Path, title: str, group: str,
                      initial: dict | None = None) -> None:
    """Open a single settings group and save when leaving it."""
    path = Path(path)
    config = dict(initial) if initial is not None else load_config(path)
    changed = edit_group(config, group)
    if not changed:
        return
    if not confirm("Save changes to this file?", True):
        return
    valid, message = validate_config_data(config)
    if not valid:
        print(error_text(message))
        pause()
        return
    try:
        save_config_to(path, config)
    except OSError as exc:
        print(error_text(f"Cannot write {path}: {exc}"))
        pause()
        return
    print(ok(f"Saved {path}."))
    pause()


def config_editor_menu() -> None:
    while True:
        clear_screen()
        print_header()
        print()
        print(bold("Configuration editor"))
        config = load_config()
        print(f"  enabled={'on' if config.get('enabled') else 'off'}  "
              f"{config.get('multiplier')}x {config.get('generator')}  "
              f"pacing={config.get('pacing')}  "
              f"fill={format_fill(config.get('fill_fps', 0))}  "
              f"cap={format_cap(config.get('max_presented_fps', 0))}")
        print(f"  overlay={'on' if config.get('overlay') else 'off'}  "
              f"theme={config.get('overlay_theme', 'default')}  "
              f"items={','.join(str(i) for i in config.get('overlay_items', []))}")
        print()
        print("  1) Edit frame generation settings")
        print("  2) Edit overlay layout and theme")
        print("  3) Edit activation gate, pacing and telemetry")
        print("  4) Edit video profile defaults")
        print("  5) Edit global hotkeys")
        print("  6) Open full editor")
        print("  0) Back")
        choice = ask("Choice: ").strip().lower()
        if choice in ("0", "q", "b", ""):
            return
        groups = {"1": "frame", "2": "overlay", "3": "gate",
                  "4": "video", "5": "hotkeys"}
        if choice in groups:
            edit_config_group(config_path(), "OpenFG configuration",
                              groups[choice])
        elif choice == "6":
            edit_config_file(config_path(), "OpenFG configuration")
        else:
            print(error_text("Unknown choice."))
            pause()


# ---- profiles -----------------------------------------------------------

def profile_files() -> list[Path]:
    directory = profiles_dir()
    if not directory.is_dir():
        return []
    try:
        return sorted(path for path in directory.glob("*.toml")
                      if path.is_file())
    except OSError:
        return []


def select_profile(prompt: str = "Profile number (blank cancels):"):
    files = profile_files()
    if not files:
        print("No profiles in " + str(profiles_dir()))
        return None
    for index, path in enumerate(files, 1):
        print(f"  {index:2}) {path.stem}")
    raw = ask(prompt).strip()
    if not raw.isdigit() or not (1 <= int(raw) <= len(files)):
        return None
    return files[int(raw) - 1]


def profiles_menu() -> None:
    while True:
        clear_screen()
        print(bold("Per-game profiles"))
        print(dim(f"Folder: {profiles_dir()}"))
        files = profile_files()
        if files:
            for index, path in enumerate(files, 1):
                try:
                    config = load_config(path)
                    summary = (f"{config.get('multiplier')}x "
                               f"{'on' if config.get('enabled') else 'off'}"
                               f"{', video' if config.get('video_processes') else ''}")
                except Exception:
                    summary = "invalid"
                print(f"  {index:2}) {path.stem:<32} {summary}")
        else:
            print("  (none)")
        print()
        print("  1) Edit a profile")
        print("  2) Create a profile from the current config")
        print("  3) Apply a template to a profile")
        print("  4) Delete a profile")
        print("  5) Validate all profiles")
        print("  6) Export a profile (.openfg-profile.json)")
        print("  7) Import a profile (.json or .toml)")
        print("  0) Back")
        choice = ask("Choice: ").strip().lower()
        if choice in ("0", "q", "b", ""):
            return
        if choice == "1":
            path = select_profile()
            if path:
                edit_config_file(path, f"Profile: {path.stem}")
        elif choice == "2":
            raw = ask("Process name (e.g. Game.exe): ").strip()
            if raw.lower().endswith(".toml"):
                raw = raw[:-5]
            if not raw or "/" in raw or "\\" in raw:
                if raw:
                    print(error_text("Process name must not contain slashes."))
                    pause()
                continue
            path = openfg_games.profile_path_for(raw)
            if path.exists() and not confirm(f"Profile {path.name} exists. "
                                             "Edit it?", True):
                continue
            config = load_config(path) if path.exists() else load_config()
            config = dict(config)
            if not path.exists():
                config["enabled"] = True
                valid, message = validate_config_data(config)
                if not valid:
                    print(error_text(message))
                    pause()
                    continue
                try:
                    save_config_to(path, config)
                except OSError as exc:
                    print(error_text(f"Cannot write {path}: {exc}"))
                    pause()
                    continue
                print(ok(f"Created profile at {path} from the current config."))
            edit_config_file(path, f"Profile: {raw}", initial=config)
        elif choice == "3":
            path = select_profile()
            if not path:
                continue
            for index, template in enumerate(
                    openfg_profiles.PROFILE_TEMPLATES, 1):
                print(f"  {index}) {template['label']} — "
                      f"{template['description']}")
            raw = ask("Template number (blank cancels): ").strip()
            if not raw.isdigit() or not (
                    1 <= int(raw) <= len(openfg_profiles.PROFILE_TEMPLATES)):
                continue
            template = openfg_profiles.PROFILE_TEMPLATES[int(raw) - 1]
            config = load_config(path)
            config.update(template["overrides"])
            config["video_processes"] = (
                [path.stem] if template["id"] == "video_4x" else [])
            valid, message = validate_config_data(config)
            if not valid:
                print(error_text(message))
                pause()
                continue
            try:
                save_config_to(path, config)
            except OSError as exc:
                print(error_text(f"Cannot write {path}: {exc}"))
            else:
                print(ok(f"Applied {template['label']} to {path.stem} "
                         "(overlay fields preserved)."))
            pause()
        elif choice == "4":
            path = select_profile()
            if path and confirm(f"Delete profile for {path.stem}?", False):
                try:
                    path.unlink()
                    print(ok("Profile deleted."))
                except OSError as exc:
                    print(error_text(f"Cannot delete: {exc}"))
                pause()
        elif choice == "5":
            files = profile_files()
            if not files:
                print("No profiles to validate.")
            for path in files:
                valid, message = run_cli_validate(path)
                print((ok if valid else error_text)(
                    f"{path.stem}: {'ok' if valid else message}"))
            pause()
        elif choice == "6":
            path = select_profile()
            if not path:
                continue
            config = load_config(path)
            valid, message = validate_config_data(config)
            if not valid:
                print(error_text(message))
                pause()
                continue
            suggested = (Path.home() /
                         openfg_profiles.profile_export_name(path.stem))
            raw = ask(f"Export path [{suggested}]: ").strip()
            target = Path(raw).expanduser() if raw else suggested
            if target.suffix.lower() != ".json":
                target = Path(str(target) + ".json")
            title = next((game.get("title", "")
                          for game in openfg_games.load_games()
                          if game["process"].lower() == path.stem.lower()), "")
            try:
                openfg_profiles.write_profile_export(
                    target, path.stem, title, config)
            except (OSError, ValueError) as exc:
                print(error_text(f"Cannot export: {exc}"))
            else:
                print(ok(f"Exported to {target}"))
            pause()
        elif choice == "7":
            raw = ask("Import file path (.json or .toml): ").strip()
            if not raw:
                continue
            source = Path(raw).expanduser()
            try:
                if source.suffix.lower() == ".toml":
                    valid, message = run_cli_validate(source)
                    if not valid:
                        raise ValueError(message)
                    process = source.stem.strip()
                    if not process or "/" in process or "\\" in process:
                        raise ValueError("invalid profile process name")
                    title = ""
                    config = load_config(source)
                else:
                    process, title, imported = (
                        openfg_profiles.read_profile_export(source))
                    config = default_config()
                    config.update(imported)
            except (OSError, ValueError, TypeError) as exc:
                print(error_text(f"Cannot import: {exc}"))
                pause()
                continue
            valid, message = validate_config_data(config)
            if not valid:
                print(error_text(message))
                pause()
                continue
            target = openfg_games.profile_path_for(process)
            if target.exists() and not confirm(
                    f"A profile for {process} already exists. Replace it?",
                    False):
                continue
            try:
                save_config_to(target, config)
            except OSError as exc:
                print(error_text(f"Cannot write {target}: {exc}"))
                pause()
                continue
            openfg_games.remember_game(process, title)
            print(ok(f"Imported profile for {process}; it applies at the next "
                     "game launch."))
            pause()
        else:
            print(error_text("Unknown choice."))
            pause()


# ---- saved games / Steam ------------------------------------------------

def games_menu() -> None:
    while True:
        clear_screen()
        print(bold("Saved games"))
        games = openfg_games.load_games()
        if games:
            for index, game in enumerate(games, 1):
                profile = "profile" if openfg_games.has_profile(
                    game["process"]) else "no profile"
                title = f" — {game['title']}" if game.get("title") else ""
                print(f"  {index:2}) {game['process']:<28}{title}  ({profile})")
        else:
            print("  (none)")
        print()
        print("  1) Add a game manually")
        print("  2) Remove a saved game")
        print("  3) Set up / edit profile for a saved game")
        print("  4) Scan Steam library (read-only)")
        print("  0) Back")
        choice = ask("Choice: ").strip().lower()
        if choice in ("0", "q", "b", ""):
            return
        if choice == "1":
            process = ask("Process name (e.g. Game.exe): ").strip()
            if not process:
                continue
            title = ask("Window title (optional): ").strip()
            path = ask("Executable path (optional): ").strip()
            openfg_games.remember_game(process, title, path)
            print(ok(f"Saved {process}."))
            pause()
        elif choice == "2":
            if not games:
                continue
            raw = ask("Number to remove (blank cancels): ").strip()
            if not raw.isdigit() or not (1 <= int(raw) <= len(games)):
                continue
            game = games[int(raw) - 1]
            if confirm(f"Remove {game['process']} from saved games?", False):
                openfg_games.remove_game(game["process"])
                print(ok("Removed from saved games."))
                pause()
        elif choice == "3":
            if not games:
                print("No saved games.")
                pause()
                continue
            raw = ask("Game number (blank cancels): ").strip()
            if not raw.isdigit() or not (1 <= int(raw) <= len(games)):
                continue
            game = games[int(raw) - 1]
            path = openfg_games.profile_path_for(game["process"])
            config = load_config(path) if path.exists() else load_config()
            config = dict(config)
            if not path.exists():
                config["enabled"] = True
                valid, message = validate_config_data(config)
                if not valid:
                    print(error_text(message))
                    pause()
                    continue
                try:
                    save_config_to(path, config)
                except OSError as exc:
                    print(error_text(f"Cannot write {path}: {exc}"))
                    pause()
                    continue
            edit_config_file(path, f"Profile: {game['process']}",
                             initial=config)
        elif choice == "4":
            print("Scanning Steam library manifests (read-only; no games are "
                  "launched or modified)...")
            try:
                entries = openfg_steam.discover_games(
                    [game["process"] for game in games])
            except Exception as exc:
                print(error_text(f"Steam scan failed: {exc}"))
                pause()
                continue
            if not entries:
                print("No installed Steam games with a likely .exe executable "
                      "were found (set OPENFG_STEAM_DIRS to override roots).")
                pause()
                continue
            for index, entry in enumerate(entries, 1):
                label = (f"{entry['title']} — {entry['process']} "
                         f"(app {entry['appid']})")
                if entry.get("already_saved"):
                    label += " [already saved]"
                if entry.get("anti_cheat"):
                    label += " [anti-cheat: " + ", ".join(
                        entry["anti_cheat"]) + "]"
                print(f"  {index:2}) {label}")
            raw = ask("Select games (e.g. 1,3 or 'a' for all new; "
                      "blank cancels): ").strip().lower()
            if not raw:
                continue
            selected = []
            if raw == "a":
                selected = [entry for entry in entries
                            if not entry.get("already_saved")]
            else:
                for part in raw.replace(" ", ",").split(","):
                    if part.isdigit() and 1 <= int(part) <= len(entries):
                        selected.append(entries[int(part) - 1])
            if not selected:
                continue
            anti_cheat = [entry for entry in selected
                          if entry.get("anti_cheat")]
            if anti_cheat:
                print(warn("Selected games contain common anti-cheat "
                           "components:"))
                for entry in anti_cheat:
                    print("  - " + entry["title"] + " (" +
                          ", ".join(entry["anti_cheat"]) + ")")
                if not confirm(
                        "OpenFG is a Vulkan layer and should not be used in "
                        "online/anti-cheat games. Add them to the saved list "
                        "anyway? Leave them disabled or use DISABLE_OPENFG=1.",
                        False):
                    continue
            for entry in selected:
                openfg_games.remember_game(
                    entry["process"], entry["title"], entry["exe_path"])
            print(ok(f"Added {len(selected)} Steam game(s) to the saved list."))
            pause()
        else:
            print(error_text("Unknown choice."))
            pause()


# ---- themes -------------------------------------------------------------

def check_theme(theme_id: str) -> None:
    cli = find_cli()
    if cli:
        try:
            proc = subprocess.run(
                [cli, "themes", "check", theme_id],
                capture_output=True, text=True)
        except OSError:
            proc = None
        if proc is not None:
            message = ((proc.stdout or "") + (proc.stderr or "")).strip()
            print((ok if proc.returncode == 0 else error_text)(message))
            return
    path = theme_path(theme_id)
    if not path.is_file():
        print(error_text(f"{path}: cannot open theme"))
        return
    parsed = parse_theme_file(path)
    if theme_id != "default" and not parsed:
        print(error_text(f"{path}: invalid theme file (layer would use the "
                         "default palette)"))
        return
    print(ok(f"Theme: {parsed.get('name', path.stem)}  "
             f"background={parsed.get('background', '#000000ff')} "
             f"text={parsed.get('text', '#ffffffff')} "
             f"graph={parsed.get('graph', '#ffffffff')}"))


def themes_menu() -> None:
    while True:
        clear_screen()
        print(bold("User overlay themes"))
        print(dim(f"Folder: {themes_dir()}"))
        print("  default  Default (neutral)")
        for theme_id, name in list_overlay_themes():
            path = themes_dir() / f"{theme_id}.toml"
            parsed = parse_theme_file(path)
            colors = ""
            if parsed:
                colors = (f"  bg={parsed.get('background', '#000000ff')} "
                          f"text={parsed.get('text', '#ffffffff')} "
                          f"graph={parsed.get('graph', '#ffffffff')}")
            else:
                colors = "  invalid (falls back to default palette)"
            print(f"  {theme_id:<8} {name}{colors}")
        print()
        print("  1) Refresh list")
        print("  2) Check a theme id or path")
        print("  0) Back")
        choice = ask("Choice: ").strip().lower()
        if choice in ("0", "q", "b", ""):
            return
        if choice == "1":
            continue
        if choice == "2":
            raw = ask("Theme id or file path: ").strip()
            if raw:
                check_theme(raw)
            pause()
        else:
            print(error_text("Unknown choice."))
            pause()


# ---- diagnostics support bundle ----------------------------------------

def overlay_diagnostic_text() -> str:
    config = load_config()
    theme_id = str(config.get("overlay_theme", "default") or "default")
    lines = [
        f"overlay_theme: {theme_id}",
        f"overlay_single_line: {config.get('overlay_single_line', False)}",
        f"overlay_position: {config.get('overlay_position', 'bottom-left')}",
        f"overlay_opacity: {config.get('overlay_opacity', 90)}",
        f"overlay_font: {config.get('overlay_font', 'pixel')}",
        f"overlay_detail: {config.get('overlay_detail', 'normal')}",
        "overlay_items: " + ", ".join(
            str(item) for item in config.get("overlay_items", [])),
    ]
    if theme_id != "default":
        path = theme_path(theme_id)
        if path.is_file():
            parsed = parse_theme_file(path)
            if parsed:
                lines.append(f"theme_path: {path}")
                for key in ("name", "background", "text", "graph"):
                    if key in parsed:
                        lines.append(f"theme_{key}: {parsed[key]}")
            else:
                lines.append(
                    "theme_status: invalid theme file (default palette)")
        else:
            lines.append("theme_status: file not found (default palette)")
    return "\n".join(lines) + "\n"


def diagnostics_menu() -> None:
    clear_screen()
    print(bold("Local diagnostics support bundle"))
    print("Nothing is uploaded. No captures, screenshots, videos, saves or "
          "raw benchmark CSV are included.")
    include_config = confirm("Include config, saved games and profiles?", True)
    include_logs = confirm("Include recent layer log?", True)
    include_benchmark = confirm("Include latest benchmark summary?", True)
    redact_private = confirm("Redact home paths, username and hostname?", True)
    redact_processes = confirm("Redact game/process names?", False)
    print("Collecting...")
    log_override = os.environ.get("OPENFG_LOG")
    layer_log = (Path(log_override) if log_override else
                 state_dir() / "openfg" / "layer.log")
    try:
        bundle = openfg_diagnostics.collect_bundle(
            app_version=APP_VERSION,
            include_config=include_config,
            include_logs=include_logs,
            include_benchmark=include_benchmark,
            redact_private=redact_private,
            redact_processes=redact_processes,
            config_path=config_path(),
            profiles_dir=profiles_dir(),
            games_path=openfg_games.games_path(),
            status_path=status_path(),
            control_path=control_path(),
            layer_log_path=layer_log,
            benchmark_dir=state_dir() / "openfg" / "benchmark",
            overlay_info=overlay_diagnostic_text(),
            cli_path=find_cli(),
            probe_path=find_probe())
    except Exception as exc:
        print(error_text(f"Cannot collect diagnostics bundle: {exc}"))
        pause()
        return
    print()
    print("Files to include:")
    for entry in bundle.files:
        print(f"  {entry.name:<36} {entry.size:>8} bytes")
    if bundle.missing:
        print("Missing optional files: " + ", ".join(bundle.missing))
    print()
    if not confirm("Create this bundle locally?", True):
        return
    support_dir = state_dir() / "openfg" / "support"
    output = openfg_diagnostics.default_bundle_path(support_dir)
    try:
        target = openfg_diagnostics.write_bundle(bundle, output)
    except (OSError, ValueError) as exc:
        print(error_text(f"Cannot create support bundle: {exc}"))
        pause()
        return
    print(ok(f"Created support bundle: {target}"))
    print("Review the files before sharing; nothing was uploaded.")
    pause()


def switch_to_gui() -> bool:
    if launch_gui():
        print("Opening OpenFG Control...")
        return True
    print(error_text("Cannot launch openfg-gui; install the GUI helpers "
                     "(scripts/install-gui.sh)."))
    pause()
    return False


def main_menu() -> None:
    while True:
        clear_screen()
        print_header()
        print()
        print("  1) Dashboard / live status")
        print("  2) Live controls")
        print("  3) Configuration editor")
        print("  4) Overlay layout and themes")
        print("  5) Profiles")
        print("  6) Saved games and Steam scan")
        print("  7) User themes")
        print("  8) Diagnostics support bundle")
        print("  9) Switch to OpenFG Control (GUI)")
        print("  0) Quit")
        try:
            choice = ask("Choice: ").strip().lower()
        except ExitUI:
            return
        if choice in ("0", "q", "quit", "exit"):
            return
        if choice == "1":
            print_dashboard()
        elif choice == "2":
            live_controls_menu()
        elif choice == "3":
            config_editor_menu()
        elif choice == "4":
            overlay_menu()
        elif choice == "5":
            profiles_menu()
        elif choice == "6":
            games_menu()
        elif choice == "7":
            themes_menu()
        elif choice == "8":
            diagnostics_menu()
        elif choice == "9":
            if switch_to_gui():
                return
        else:
            print(error_text("Unknown choice."))
            pause()


USAGE = """usage: openfg-cli ui [--plain] [--no-clear]

Open the interactive terminal control panel for OpenFG. It edits the same
conf.toml, profiles, games, themes and live control file as openfg Control,
and its menu has a 'Switch to OpenFG Control (GUI)' action.

  --plain     disable ANSI colors
  --no-clear  do not clear the terminal between screens
  --version   print the CLI UI version
  --help      show this help
"""


def main(argv=None) -> int:
    global COLOR, CLEAR, INTERACTIVE
    args = list(sys.argv[1:] if argv is None else argv)
    plain = False
    no_clear = False
    for arg in args:
        if arg in ("-h", "--help"):
            print(USAGE, end="")
            return 0
        if arg == "--version":
            print(f"openfg-cli-ui {APP_VERSION}")
            return 0
        if arg == "--plain":
            plain = True
        elif arg == "--no-clear":
            no_clear = True
        else:
            print(f"error: unknown option '{arg}'", file=sys.stderr)
            print(USAGE, file=sys.stderr, end="")
            return 2
    COLOR = (not plain and sys.stdout.isatty() and
             not os.environ.get("NO_COLOR"))
    CLEAR = (sys.stdout.isatty() and not no_clear and
             not os.environ.get("OPENFG_CLI_UI_NO_CLEAR"))
    INTERACTIVE = sys.stdin.isatty() and sys.stdout.isatty()
    try:
        main_menu()
    except KeyboardInterrupt:
        print("\nCancelled.")
        return 130
    except ExitUI:
        return 0
    return 0


if __name__ == "__main__":
    sys.exit(main())
