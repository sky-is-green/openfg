#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Shared data/validation helpers for the OpenFG CLI UI (plain and TUI)."""

import os
import shutil
import subprocess
import tempfile
from pathlib import Path

from openfg_config import default_config, load_config, save_config_to
from openfg_shared import (
    OVERLAY_DETAILS,
    discover_plugins,
    OVERLAY_FONTS,
    OVERLAY_ITEMS,
    OVERLAY_POSITIONS,
    parse_theme_file,
    profiles_dir,
    read_status,
    status_is_stale,
    theme_path,
)

APP_VERSION = "0.2.0"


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


def parse_bool(text: str):
    value = text.strip().lower()
    if value in ("on", "true", "1", "yes", "y"):
        return True
    if value in ("off", "false", "0", "no", "n"):
        return False
    return None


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


def active_status():
    status = read_status()
    if not status or status_is_stale(status):
        return None
    try:
        pid = int(status.get("pid", 0))
    except (TypeError, ValueError):
        pid = 0
    return status if pid > 0 else None


def profile_files() -> list[Path]:
    directory = profiles_dir()
    if not directory.is_dir():
        return []
    try:
        return sorted(path for path in directory.glob("*.toml")
                      if path.is_file())
    except OSError:
        return []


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
    "present_mode": "Present mode policy",
    "min_source_fps": "Minimum source fps floor",
    "latency_governor": "Adaptive latency governor",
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
    "scaler_backend": "Scaler backend",
    "scaler_neural_enabled": "Enable neural upscaling (opt-in)",
    "scaler_filter": "Scaler filter",
    "scaler_preset": "Neural tile preset",
    "scaler_tile_size": "Neural tile size (px)",
    "scaler_sharpness": "Baseline RCAS sharpness",
    "scaler_detail_gain": "Neural detail gain",
    "scaler_neural_sharpen": "Neural sharpening",
    "scaler_flicker_weight": "Flicker penalty weight",
    "scaler_max_neural_area": "Max neural area (0..1)",
    "scaler_model": "Model file (.ofg)",
    "scaler_gate": "Gate file (.json)",
}

GROUP_LABELS = {
    "frame": "Frame generation",
    "overlay": "Overlay layout and theme",
    "gate": "Activation gate, pacing and telemetry",
    "video": "Video profile",
    "hotkeys": "Global hotkeys",
    "scaler": "Companion scaler / neural upscaling",
}

GROUP_FIELDS = {
    "frame": [
        "enabled", "gpu", "cross_gpu", "multiplier", "fill_fps", "overlay",
        "generator", "performance_mode", "extra_swapchain_images",
        "present_mode", "min_source_fps", "latency_governor",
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
    "scaler": [
        "scaler_neural_enabled", "scaler_filter", "scaler_model",
        "scaler_gate", "scaler_preset", "scaler_tile_size",
        "scaler_sharpness", "scaler_detail_gain",
        "scaler_neural_sharpen", "scaler_flicker_weight",
        "scaler_max_neural_area", "scaler_backend",
    ],
}

FIELD_HINTS = {
    "gpu": "auto, PCI address, device name or vendor:device",
    "multiplier": "2, 3 or 4",
    "fill_fps": "-1 = display refresh, 0 = off, 1..1000 fps",
    "generator": "ffx, flow, blend, hold, off or plugin:<id>",
    "extra_swapchain_images": "auto, always or never",
    "present_mode": "keep or mailbox (FIFO -> MAILBOX opt-in experiment)",
    "min_source_fps": "0 = off, or 1..240 source fps",
    "latency_governor": "on/off; reduce generated frames on late fences",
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
    "scaler_backend": "auto, gamescope or standalone",
    "scaler_filter": "easu+rcas, easu, passthrough, hybrid, neural or plugin:<id>",
    "scaler_preset": "low-cost, balanced or quality",
    "scaler_tile_size": "multiple of 8 in 8..256 (default 16)",
    "scaler_sharpness": "0..20; EASU/RCAS baseline sharpness",
    "scaler_detail_gain": "0..4; scales neural residual (default 1)",
    "scaler_neural_sharpen": "0..4; masked neural unsharp (default 0)",
    "scaler_flicker_weight": "0 = off, or non-negative penalty weight",
    "scaler_max_neural_area": "0..1 fraction of tiles (default 0.06)",
    "scaler_model": "path to model.ofg from a downloaded package",
    "scaler_gate": "path to the matching gate JSON",
}

FIELD_CHOICES = {
    "generator": ["ffx", "flow", "blend", "hold", "off"],
    "extra_swapchain_images": ["auto", "always", "never"],
    "present_mode": ["keep", "mailbox"],
    "overlay_position": list(OVERLAY_POSITIONS),
    "overlay_font": list(OVERLAY_FONTS),
    "overlay_detail": list(OVERLAY_DETAILS),
    "pacing": ["adaptive", "capped"],
    "scaler_backend": ["auto", "gamescope", "standalone"],
    "scaler_filter": [
        "easu+rcas", "easu", "passthrough", "hybrid", "neural",
    ],
    "scaler_preset": ["low-cost", "balanced", "quality"],
}

for _plugin in discover_plugins("upscaler"):
    _value = "plugin:" + _plugin["id"]
    if _value not in FIELD_CHOICES["scaler_filter"]:
        FIELD_CHOICES["scaler_filter"].append(_value)
for _plugin in discover_plugins("generator"):
    _value = "plugin:" + _plugin["id"]
    if _value not in FIELD_CHOICES["generator"]:
        FIELD_CHOICES["generator"].append(_value)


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
    if isinstance(current, float):
        try:
            return float(text.strip())
        except ValueError as exc:
            raise ValueError("enter a number") from exc
    return "" if text == "-" else text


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


def theme_check(theme_id: str) -> tuple[bool, str]:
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
            return proc.returncode == 0, message
    if theme_id == "default":
        return True, (
            "ok: default (background #000000ff, text #ffffffff, "
            "graph #ffffffff)")
    path = theme_path(theme_id)
    if not path.is_file():
        return False, f"{path}: cannot open theme"
    parsed = parse_theme_file(path)
    if not parsed:
        return False, (
            f"{path}: invalid theme file (layer would use the default "
            "palette)")
    return True, (
        f"ok: {parsed.get('name', path.stem)} (background "
        f"{parsed.get('background', '#000000ff')}, text "
        f"{parsed.get('text', '#ffffffff')}, graph "
        f"{parsed.get('graph', '#ffffffff')})")
