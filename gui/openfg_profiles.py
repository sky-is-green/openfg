#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Profile templates and shareable export/import helpers for openfg Control."""

import json
import os
from pathlib import Path

PROFILE_FORMAT = "openfg-profile"
PROFILE_VERSION = 1
PROFILE_SUFFIX = ".openfg-profile.json"

# Each template only touches frame-generation settings; overlay layout/theme
# and other profile fields are preserved from the current dialog values.
PROFILE_TEMPLATES = (
    {
        "id": "efficiency_2x",
        "label": "Efficiency · 2×",
        "description": (
            "2x below the automatic refresh/2 gate, capped source, FFX "
            "quality. The low-overhead default for high-refresh displays."),
        "overrides": {
            "enabled": True,
            "multiplier": 2,
            "fill_fps": 0,
            "generator": "ffx",
            "performance_mode": False,
            "extra_swapchain_images": "auto",
            "target_fps": 0,
            "max_presented_fps": -1,
            "pacing": "capped",
        },
    },
    {
        "id": "quality_4x",
        "label": "Quality · 4×",
        "description": (
            "Always generate 4x with full-resolution FFX. Highest quality "
            "and delay; the presented rate can exceed the display."),
        "overrides": {
            "enabled": True,
            "multiplier": 4,
            "fill_fps": 0,
            "generator": "ffx",
            "performance_mode": False,
            "extra_swapchain_images": "auto",
            "target_fps": 0,
            "max_presented_fps": 0,
            "pacing": "adaptive",
        },
    },
    {
        "id": "performance_2x",
        "label": "Performance · 2×",
        "description": (
            "Always generate 2x with half-resolution flow: cheaper and "
            "softer edges, good when the GPU is busy."),
        "overrides": {
            "enabled": True,
            "multiplier": 2,
            "fill_fps": 0,
            "generator": "ffx",
            "performance_mode": True,
            "extra_swapchain_images": "auto",
            "target_fps": 0,
            "max_presented_fps": 0,
            "pacing": "adaptive",
        },
    },
    {
        "id": "refresh_fill_4x",
        "label": "Refresh fill · 4×",
        "description": (
            "Fractional pacing toward the detected display refresh (up to "
            "4x with a fractional average), adaptive gate at the refresh."),
        "overrides": {
            "enabled": True,
            "multiplier": 4,
            "fill_fps": -1,
            "generator": "ffx",
            "performance_mode": False,
            "extra_swapchain_images": "auto",
            "target_fps": 0,
            "max_presented_fps": -1,
            "pacing": "adaptive",
        },
    },
    {
        "id": "video_4x",
        "label": "Video player · 4×",
        "description": (
            "4x for a Vulkan video player (mpv/gpu-next, VLC Vulkan) with "
            "the scene-cut guard. Enables video mode in this profile."),
        "overrides": {
            "enabled": True,
            "multiplier": 2,
            "fill_fps": 0,
            "generator": "ffx",
            "performance_mode": False,
            "extra_swapchain_images": "auto",
            "target_fps": 0,
            "max_presented_fps": 0,
            "pacing": "adaptive",
            "video_multiplier": 4,
            "video_target_fps": 0,
            "video_performance_mode": False,
            "video_safe": True,
        },
    },
)

_TEMPLATES_BY_ID = {item["id"]: item for item in PROFILE_TEMPLATES}


def get_template(template_id: str):
    return _TEMPLATES_BY_ID.get(template_id)


def template_overrides(template_id: str) -> dict:
    template = get_template(template_id)
    return dict(template["overrides"]) if template else {}


def _safe_process(value: str) -> str:
    process = str(value or "").replace("\\", "/").rsplit("/", 1)[-1].strip()
    if not process or process in (".", "..") or "\n" in process or "\r" in process:
        raise ValueError("invalid process name")
    return process


def profile_export_name(process: str) -> str:
    process = _safe_process(process)
    return process + PROFILE_SUFFIX


def export_payload(process: str, title: str, config: dict) -> dict:
    process = _safe_process(process)
    if not isinstance(config, dict):
        raise ValueError("profile config must be an object")
    return {
        "format": PROFILE_FORMAT,
        "version": PROFILE_VERSION,
        "process": process,
        "title": str(title or ""),
        "config": dict(config),
    }


def write_profile_export(path: Path | str, process: str, title: str,
                         config: dict) -> None:
    path = Path(path)
    payload = export_payload(process, title, config)
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_name(path.name + f".tmp.{os.getpid()}")
    temporary.write_text(json.dumps(payload, indent=2) + "\n",
                         encoding="utf-8")
    os.replace(temporary, path)


def read_profile_export(path: Path | str):
    """Return (process, title, config) from a shared profile JSON file."""
    data = json.loads(Path(path).read_text(encoding="utf-8"))
    if not isinstance(data, dict):
        raise ValueError("profile file must contain a JSON object")
    if data.get("format") != PROFILE_FORMAT:
        raise ValueError("not an OpenFG profile export")
    try:
        version = int(data.get("version", 0))
    except (TypeError, ValueError) as error:
        raise ValueError("invalid profile version") from error
    if version != PROFILE_VERSION:
        raise ValueError(f"unsupported profile version {version}")
    process = _safe_process(data.get("process", ""))
    raw_config = data.get("config")
    if not isinstance(raw_config, dict):
        raise ValueError("profile config must be an object")
    # Keep JSON scalar/list types that the GUI config understands; reject
    # nested objects so a malformed import fails clearly.
    config = {}
    for key, value in raw_config.items():
        if not isinstance(key, str):
            raise ValueError("profile config keys must be strings")
        if isinstance(value, (dict, list)):
            if not isinstance(value, list) or not all(
                    isinstance(item, str) for item in value):
                raise ValueError(f"invalid value for {key}")
        elif not isinstance(value, (str, int, float, bool, type(None))):
            raise ValueError(f"invalid value for {key}")
        config[key] = value
    title = data.get("title", "")
    if not isinstance(title, str):
        title = str(title)
    return process, title, config
