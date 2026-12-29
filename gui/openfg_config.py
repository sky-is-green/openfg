#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Config load/save helpers shared by openfg Control and the CLI UI."""

import json
from pathlib import Path

from openfg_shared import config_path, profiles_dir


def default_config() -> dict:
    return {
        "enabled": False,
        "gpu": "auto",
        "cross_gpu": False,
        "multiplier": 2,
        "fill_fps": 0,
        "overlay": False,
        "overlay_position": "bottom-left",
        "overlay_margin": 0,
        "overlay_opacity": 90,
        "overlay_size": 0,
        "overlay_font": "pixel",
        "overlay_detail": "normal",
        "overlay_theme": "default",
        "overlay_single_line": False,
        "overlay_items": ["fps", "mode", "state"],
        "extra_swapchain_images": "auto",
        "target_fps": 0,
        "max_presented_fps": 0,
        "performance_mode": False,
        "generator": "ffx",
        "pacing": "adaptive",
        "present_timing": False,
        "benchmark": False,
        "benchmark_path": "",
        "debug": False,
        "video_processes": [],
        "video_multiplier": 4,
        "video_target_fps": 0,
        "video_performance_mode": False,
        "video_safe": True,
        "hotkey_toggle_overlay": "Meta+Shift+O",
        "hotkey_pause_generation": "Meta+Shift+G",
        "hotkey_toggle_osd": "Meta+Shift+F",
    }


def load_config(path: Path | None = None) -> dict:
    config = default_config()
    path = Path(path) if path is not None else config_path()
    if not path.is_file():
        return config
    try:
        import tomllib
        with open(path, "rb") as handle:
            data = tomllib.load(handle)
    except Exception:
        return config
    section = data.get("openfg", {})
    if isinstance(section, dict):
        config["enabled"] = bool(section.get("enabled", config["enabled"]))
        config["gpu"] = str(section.get("gpu", config["gpu"]))
        config["cross_gpu"] = bool(section.get("cross_gpu", config["cross_gpu"]))
        for key in ("multiplier", "fill_fps", "target_fps",
                    "max_presented_fps"):
            try:
                config[key] = int(section.get(key, config[key]))
            except (TypeError, ValueError):
                pass
        config["overlay"] = bool(section.get("overlay", config["overlay"]))
        config["extra_swapchain_images"] = str(section.get(
            "extra_swapchain_images", config["extra_swapchain_images"]))
        config["performance_mode"] = bool(
            section.get("performance_mode", config["performance_mode"]))
        config["generator"] = str(section.get("generator", config["generator"]))
        config["pacing"] = str(section.get("pacing", config["pacing"]))
        config["present_timing"] = bool(
            section.get("present_timing", config["present_timing"]))
        config["benchmark"] = bool(
            section.get("benchmark", config["benchmark"]))
        config["benchmark_path"] = str(
            section.get("benchmark_path", config["benchmark_path"]))
        config["debug"] = bool(section.get("debug", config["debug"]))
    overlay = data.get("overlay", {})
    if isinstance(overlay, dict):
        if "position" in overlay:
            config["overlay_position"] = str(overlay["position"])
        if "font" in overlay:
            config["overlay_font"] = str(overlay["font"])
        if "detail" in overlay:
            config["overlay_detail"] = str(overlay["detail"])
        if "theme" in overlay:
            config["overlay_theme"] = str(overlay["theme"])
        config["overlay_single_line"] = bool(
            overlay.get("single_line", config["overlay_single_line"]))
        for key in ("margin", "opacity", "size"):
            try:
                config["overlay_" + key] = int(overlay.get(
                    key, config["overlay_" + key]))
            except (TypeError, ValueError):
                pass
        if "items" in overlay:
            items = overlay.get("items", [])
            if isinstance(items, str):
                items = [items]
            if isinstance(items, list):
                config["overlay_items"] = [
                    str(v) for v in items if str(v).strip()]
    video = data.get("video", {})
    if isinstance(video, dict):
        values = video.get("processes", [])
        if isinstance(values, str):
            values = [values]
        if isinstance(values, list):
            config["video_processes"] = [str(v) for v in values if str(v).strip()]
        for key in ("video_multiplier", "video_target_fps"):
            try:
                config[key] = int(video.get(key.removeprefix("video_"), config[key]))
            except (TypeError, ValueError):
                pass
        config["video_performance_mode"] = bool(
            video.get("performance_mode", config["video_performance_mode"]))
        config["video_safe"] = bool(video.get("safe", config["video_safe"]))
    hotkeys = data.get("hotkeys", {})
    if isinstance(hotkeys, dict):
        for key in ("toggle_overlay", "pause_generation", "toggle_osd"):
            config_key = "hotkey_" + key
            if key in hotkeys:
                config[config_key] = str(hotkeys[key])
    return config


def quote(value: str) -> str:
    return json.dumps(value, ensure_ascii=False)


def save_config_to(path: Path, config: dict) -> None:
    def array(values):
        return "[" + ", ".join(quote(v) for v in values) + "]"

    path.parent.mkdir(parents=True, exist_ok=True)
    text = f"""# openfg configuration
#
# Written by openfg Control. The layer reads this file once per process.

[openfg]
enabled = {'true' if config['enabled'] else 'false'}
gpu = {quote(config['gpu'])}
cross_gpu = {'true' if config['cross_gpu'] else 'false'}
multiplier = {config['multiplier']}
fill_fps = {config['fill_fps']}
overlay = {'true' if config['overlay'] else 'false'}
target_fps = {config['target_fps']}
max_presented_fps = {config['max_presented_fps']}
performance_mode = {'true' if config['performance_mode'] else 'false'}
generator = {quote(config['generator'])}
pacing = {quote(config['pacing'])}
extra_swapchain_images = {quote(config['extra_swapchain_images'])}
present_timing = {'true' if config['present_timing'] else 'false'}
benchmark = {'true' if config['benchmark'] else 'false'}
benchmark_path = {quote(config['benchmark_path'])}
debug = {'true' if config['debug'] else 'false'}

[overlay]
position = {quote(config['overlay_position'])}
margin = {config['overlay_margin']}
opacity = {config['overlay_opacity']}
size = {config['overlay_size']}
font = {quote(config['overlay_font'])}
detail = {quote(config['overlay_detail'])}
theme = {quote(config.get('overlay_theme', 'default'))}
single_line = {'true' if config.get('overlay_single_line', False) else 'false'}
items = {array(config['overlay_items'])}

[video]
processes = {array(config['video_processes'])}
multiplier = {config['video_multiplier']}
target_fps = {config['video_target_fps']}
performance_mode = {'true' if config['video_performance_mode'] else 'false'}
safe = {'true' if config['video_safe'] else 'false'}

[hotkeys]
toggle_overlay = {quote(config['hotkey_toggle_overlay'])}
pause_generation = {quote(config['hotkey_pause_generation'])}
toggle_osd = {quote(config['hotkey_toggle_osd'])}
"""
    path.write_text(text, encoding="utf-8")


def save_config(config: dict) -> None:
    save_config_to(config_path(), config)
