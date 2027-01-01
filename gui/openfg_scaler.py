#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Helpers shared by the scaler part of openfg Control and its tests."""

import ctypes.util
import json
import os
import re
import shlex
import shutil
import struct
import subprocess
from pathlib import Path


def scaler_path():
    env = os.environ.get("OPENFG_SCALER")
    if env and Path(env).is_file():
        return env
    repo = Path(__file__).resolve().parent.parent
    candidates = [
        str(repo / "build" / "openfg-scaler"),
        str(Path.home() / ".local" / "bin" / "openfg-scaler"),
        shutil.which("openfg-scaler"),
    ]
    for candidate in candidates:
        if candidate and Path(candidate).is_file():
            return str(candidate)
    return None


def gamescope_wrapper_path():
    """Locate the Gamescope wrapper script (openfg-scaler-gamescope)."""
    env = os.environ.get("OPENFG_GAMESCOPE_SCALER")
    if env and Path(env).is_file():
        return str(Path(env))
    repo = Path(__file__).resolve().parent.parent
    candidates = [
        repo / "tools" / "scaler-gamescope" / "openfg-scaler",
        Path.home() / ".local" / "bin" / "openfg-scaler-gamescope",
        shutil.which("openfg-scaler-gamescope"),
    ]
    for candidate in candidates:
        if candidate and Path(candidate).is_file():
            return str(candidate)
    return None


def gamescope_binary():
    """Locate a Gamescope binary, preferring OPENFG_GAMESCOPE_BIN."""
    env = os.environ.get("OPENFG_GAMESCOPE_BIN")
    if env:
        path = Path(env)
        if path.is_file():
            return str(path)
        found = shutil.which(env)
        if found:
            return found
    return shutil.which("gamescope")


def gamescope_library_path():
    """Locate libopenfg_gamescope_upscaler for the patched Gamescope."""
    env = os.environ.get("OPENFG_GAMESCOPE_LIB")
    if env:
        return env
    repo = Path(__file__).resolve().parent.parent
    candidates = [
        repo / "build" / "libopenfg_gamescope_upscaler.so",
        Path.home() / ".local" / "lib" / "libopenfg_gamescope_upscaler.so",
        Path("/usr/local/lib/libopenfg_gamescope_upscaler.so"),
        Path("/usr/lib/libopenfg_gamescope_upscaler.so"),
    ]
    for candidate in candidates:
        if candidate.is_file():
            return str(candidate)
    found = ctypes.util.find_library("openfg_gamescope_upscaler")
    return found or None


_gamescope_help_cache: dict[tuple[str, float], str] = {}


def gamescope_supports_openfg(binary: str | None = None) -> bool:
    binary = binary or gamescope_binary()
    if not binary:
        return False
    try:
        mtime = Path(binary).stat().st_mtime
    except OSError:
        mtime = 0.0
    key = (str(binary), mtime)
    text = _gamescope_help_cache.get(key)
    if text is None:
        try:
            proc = subprocess.run(
                [binary, "--help"], capture_output=True, text=True,
                timeout=3)
            text = (proc.stdout or "") + "\n" + (proc.stderr or "")
        except (OSError, subprocess.SubprocessError):
            text = ""
        _gamescope_help_cache[key] = text
    return "--filter openfg" in text or "openfg" in text


def effective_scaler_filter(settings: dict) -> str:
    if settings.get("scaler_neural_enabled"):
        value = str(settings.get("scaler_filter", "hybrid") or "hybrid")
        if value in ("easu", "easu+rcas", "passthrough"):
            return value
        return value
    value = str(settings.get("scaler_filter", "easu+rcas") or "easu+rcas")
    return value if value in ("easu", "easu+rcas", "passthrough") else "easu+rcas"


GAMESCOPE_FILTERS = ("hybrid", "neural", "easu+rcas", "easu", "passthrough")


def gamescope_filter_supported(filter_value: str) -> bool:
    if filter_value in GAMESCOPE_FILTERS:
        return True
    return (filter_value.startswith("plugin:") and
            bool(re.fullmatch(r"[A-Za-z0-9._-]+", filter_value[7:])))


def scaler_plugin_exists(plugin_id: str) -> bool:
    try:
        from openfg_shared import discover_plugins
        return any(plugin["id"] == plugin_id
                   for plugin in discover_plugins("upscaler"))
    except Exception:
        return False


def gamescope_backend_status(settings: dict | None = None) -> tuple[bool, str]:
    """Return whether the patched Gamescope backend can be used."""
    wrapper = gamescope_wrapper_path()
    if not wrapper:
        return False, ("Gamescope wrapper not found (build/install "
                       "openfg-scaler-gamescope or set OPENFG_GAMESCOPE_SCALER).")
    binary = gamescope_binary()
    if not binary:
        return False, "gamescope binary not found (set OPENFG_GAMESCOPE_BIN)."
    if not gamescope_supports_openfg(binary):
        return False, (f"{binary} lacks the OpenFG --filter openfg patch "
                       "(set OPENFG_GAMESCOPE_BIN to patched Gamescope).")
    library = gamescope_library_path()
    if not library:
        return False, ("libopenfg_gamescope_upscaler.so not found (build "
                       "openfg-gamescope-upscaler or set OPENFG_GAMESCOPE_LIB).")
    if settings is not None:
        filter_value = effective_scaler_filter(settings)
        if not gamescope_filter_supported(filter_value):
            return False, (
                f"Gamescope backend does not support filter '{filter_value}'.")
        if filter_value in ("hybrid", "neural"):
            details = scaler_model_details(
                str(settings.get("scaler_model", "")),
                str(settings.get("scaler_gate", "")))
            if not details["model_exists"]:
                return False, (
                    f"OpenFG {filter_value} on Gamescope needs an existing "
                    "model file.")
            if filter_value == "hybrid" and not details["gate_exists"]:
                return False, ("OpenFG hybrid on Gamescope needs an existing "
                               "model and gate file.")
            if filter_value == "neural" and details.get("residual"):
                return False, (
                    "Full-frame neural on Gamescope needs a v1 spatial .ofg "
                    "model; this is a v2 residual model, so use hybrid.")
        elif filter_value.startswith("plugin:"):
            plugin_id = filter_value[7:]
            if not scaler_plugin_exists(plugin_id):
                return False, (
                    f"Upscaler plugin '{plugin_id}' is not installed; import "
                    "it in Control or use the standalone overlay.")
    return True, f"Gamescope backend ready ({Path(wrapper).name})."


def resolve_scaler_backend(settings: dict) -> str:
    """Resolve auto/gamescope/standalone to the backend to launch.

    The standalone PipeWire overlay is the product path. The patched
    Gamescope compositor backend is a parked developer-only prototype and is
    only selected when explicitly requested.
    """
    requested = str(
        settings.get("scaler_backend", "auto") or "auto").strip().lower()
    if requested == "gamescope":
        return "gamescope"
    return "standalone"


def gamescope_launch_env() -> dict:
    env = os.environ.copy()
    library = gamescope_library_path()
    if library:
        env.setdefault("OPENFG_GAMESCOPE_LIB", str(library))
    binary = gamescope_binary()
    if binary:
        env.setdefault("OPENFG_GAMESCOPE_BIN", str(binary))
    return env


def build_gamescope_args(
    settings: dict,
    *,
    input_size: str = "1280x720",
    output_size: str = "2560x1440",
    fullscreen: bool = True,
    game_command: str | list[str] | None = None,
) -> list[str]:
    """Build wrapper args (without the wrapper executable) for Gamescope."""
    filter_value = effective_scaler_filter(settings)
    if not gamescope_filter_supported(filter_value):
        raise ValueError(
            f"Gamescope backend does not support filter '{filter_value}'")
    args = ["--render", input_size, "--output", output_size]
    if not fullscreen:
        args.append("--windowed")
    sharpness = _format_number(settings.get("scaler_sharpness", 4.0), 4.0)
    if filter_value == "hybrid":
        model = str(settings.get("scaler_model", "")).strip()
        gate = str(settings.get("scaler_gate", "")).strip()
        if not model or not gate:
            raise ValueError(
                "OpenFG hybrid on Gamescope needs model and gate files.")
        args += [
            "--filter", "openfg",
            "--openfg-model", model,
            "--openfg-gate", gate,
            "--openfg-preset", str(
                settings.get("scaler_preset", "balanced")),
            "--openfg-sharpness", sharpness,
            "--openfg-tile-size", str(
                int(settings.get("scaler_tile_size", 16))),
            "--openfg-max-neural-area", _format_number(
                settings.get("scaler_max_neural_area", 0.06), 0.06),
            "--openfg-detail-gain", _format_number(
                settings.get("scaler_detail_gain", 1.0), 1.0),
            "--openfg-neural-sharpen", _format_number(
                settings.get("scaler_neural_sharpen", 0.0), 0.0),
            "--openfg-flicker-weight", _format_number(
                settings.get("scaler_flicker_weight", 0.0), 0.0),
        ]
    elif filter_value == "neural":
        model = str(settings.get("scaler_model", "")).strip()
        if not model:
            raise ValueError(
                "OpenFG neural on Gamescope needs a model file.")
        args += [
            "--filter", "neural",
            "--openfg-model", model,
        ]
    elif filter_value.startswith("plugin:"):
        args += [
            "--filter", filter_value,
            "--openfg-preset", str(
                settings.get("scaler_preset", "balanced")),
            "--openfg-sharpness", sharpness,
            "--openfg-tile-size", str(
                int(settings.get("scaler_tile_size", 16))),
            "--openfg-max-neural-area", _format_number(
                settings.get("scaler_max_neural_area", 0.06), 0.06),
            "--openfg-detail-gain", _format_number(
                settings.get("scaler_detail_gain", 1.0), 1.0),
            "--openfg-neural-sharpen", _format_number(
                settings.get("scaler_neural_sharpen", 0.0), 0.0),
            "--openfg-flicker-weight", _format_number(
                settings.get("scaler_flicker_weight", 0.0), 0.0),
        ]
        model = str(settings.get("scaler_model", "")).strip()
        gate = str(settings.get("scaler_gate", "")).strip()
        if model:
            args += ["--openfg-model", model]
        if gate:
            args += ["--openfg-gate", gate]
    elif filter_value == "easu":
        args += ["--filter", "openfg", "--openfg-easu-only",
                 "--openfg-sharpness", sharpness]
    elif filter_value == "easu+rcas":
        args += ["--filter", "openfg", "--openfg-baseline",
                 "--openfg-sharpness", sharpness]
    else:
        args += ["--filter", "linear"]
    if game_command:
        if isinstance(game_command, str):
            command = shlex.split(game_command)
        else:
            command = [str(part) for part in game_command]
        if command:
            args += ["--", *command]
    return args


def _read_json_dict(path: Path) -> dict:
    try:
        value = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError, TypeError):
        return {}
    return value if isinstance(value, dict) else {}


def scaler_model_details(model_text: str, gate_text: str) -> dict:
    """Inspect selected model/gate files for the GUI status line."""
    model = Path(model_text.strip()).expanduser() if model_text.strip() else None
    gate = Path(gate_text.strip()).expanduser() if gate_text.strip() else None
    metadata = (_read_json_dict(model.parent / "config.json")
                if model is not None else {})
    gate_data = _read_json_dict(gate) if gate is not None else {}
    scale = None
    for source in (metadata, gate_data):
        value = source.get("scale")
        if isinstance(value, int) and not isinstance(value, bool) and \
                2 <= value <= 4:
            scale = value
            break
    residual = None
    if model is not None and model.is_file():
        try:
            with model.open("rb") as handle:
                header = handle.read(12)
            if len(header) >= 12 and header[:8] == b"OFGNEUR1":
                residual = struct.unpack("<I", header[8:12])[0] == 2
        except OSError:
            pass
    architecture = metadata.get("architecture")
    kind = (architecture.get("kind")
            if isinstance(architecture, dict) else "")
    return {
        "model": model,
        "gate": gate,
        "model_exists": bool(model and model.is_file()),
        "gate_exists": bool(gate and gate.is_file()),
        "scale": scale,
        "residual": residual,
        "kind": str(kind or ""),
        "name": str(metadata.get("name") or
                    (model.parent.name if model else "")),
        "version": str(metadata.get("version") or ""),
    }


def parse_size(text: str, label: str = "size") -> tuple[int, int]:
    match = re.fullmatch(r"\s*(\d+)\s*[xX]\s*(\d+)\s*", text or "")
    if not match:
        raise ValueError(f"{label} must be WIDTHxHEIGHT, for example 1280x720")
    width, height = int(match.group(1)), int(match.group(2))
    if not (1 <= width <= 16384 and 1 <= height <= 16384):
        raise ValueError(f"{label} dimensions must be 1..16384")
    return width, height


def parse_crop(text: str) -> str:
    value = (text or "").strip()
    if not value:
        return ""
    match = re.fullmatch(
        r"\s*(\d+)\s*[xX]\s*(\d+)\s*\+\s*(\d+)\s*\+\s*(\d+)\s*",
        value)
    if not match:
        raise ValueError(
            "crop must be WIDTHxHEIGHT+X+Y, for example 1280x720+0+28")
    return f"{int(match.group(1))}x{int(match.group(2))}+" \
        f"{int(match.group(3))}+{int(match.group(4))}"


def _format_number(value, default: float) -> str:
    try:
        return f"{float(value):g}"
    except (TypeError, ValueError):
        return f"{default:g}"


def build_scaler_args(settings: dict, *, source: str = "pipewire",
                      capture: str = "window", input_size: str = "1280x720",
                      output_size: str = "2560x1440", crop: str = "",
                      fullscreen: bool = True, gpu: str = "auto",
                      test: bool = False) -> list[str]:
    """Build explicit openfg-scaler flags from the current Control values."""
    args: list[str] = []
    if test:
        args += ["--headless", "--source", "test", "--frames", "12"]
    elif source == "test":
        args += ["--source", "test"]
    else:
        args += ["--source", "pipewire", "--capture",
                 capture if source != "monitor" else "monitor"]
        if crop:
            args += ["--crop", crop]
    args += ["--input", input_size, "--output", output_size]
    if not test:
        args.append("--fullscreen" if fullscreen else "--windowed")
    if gpu and gpu.strip() and gpu.strip().lower() != "auto":
        args += ["--gpu", gpu.strip()]
    sharpness = _format_number(settings.get("scaler_sharpness", 4.0), 4.0)
    if settings.get("scaler_neural_enabled"):
        filter_value = str(
            settings.get("scaler_filter", "hybrid") or "hybrid")
        if filter_value == "hybrid":
            args += ["--filter", "hybrid",
                     "--model", str(settings.get("scaler_model", "")).strip(),
                     "--gate", str(settings.get("scaler_gate", "")).strip()]
        elif filter_value == "neural":
            args += ["--filter", "neural",
                     "--model", str(settings.get("scaler_model", "")).strip()]
        elif filter_value.startswith("plugin:"):
            args += ["--filter", filter_value]
            model = str(settings.get("scaler_model", "")).strip()
            gate = str(settings.get("scaler_gate", "")).strip()
            if model:
                args += ["--model", model]
            if gate:
                args += ["--gate", gate]
        else:
            # A baseline filter selected while opt-in is on (for example a
            # hand-edited config): keep it explicit and safe.
            if filter_value not in ("easu+rcas", "easu", "passthrough"):
                filter_value = "easu+rcas"
            return args + ["--filter", filter_value, "--sharpness", sharpness]
        if filter_value != "neural":
            args += [
                "--preset", str(settings.get("scaler_preset", "balanced")),
                "--tile-size", str(int(settings.get("scaler_tile_size", 16))),
                "--sharpness", sharpness,
                "--detail-gain", _format_number(
                    settings.get("scaler_detail_gain", 1.0), 1.0),
                "--neural-sharpen", _format_number(
                    settings.get("scaler_neural_sharpen", 0.0), 0.0),
                "--flicker-weight", _format_number(
                    settings.get("scaler_flicker_weight", 0.0), 0.0),
                "--max-neural-area", _format_number(
                    settings.get("scaler_max_neural_area", 0.06), 0.06)]
        else:
            args += ["--sharpness", sharpness]
    else:
        filter_value = str(
            settings.get("scaler_filter", "easu+rcas") or "easu+rcas")
        if filter_value not in ("easu", "easu+rcas", "passthrough"):
            filter_value = "easu+rcas"
        args += ["--filter", filter_value, "--sharpness", sharpness]
    return args


def run_scaler_check(settings: dict, timeout: int = 40) -> tuple[bool, str]:
    """Run a short headless test of the selected scaler path on this PC."""
    if resolve_scaler_backend(settings) == "gamescope":
        ok, text = gamescope_backend_status(settings)
        if not ok:
            return False, text
        details = scaler_model_details(
            str(settings.get("scaler_model", "")),
            str(settings.get("scaler_gate", "")))
        lines = [text]
        filter_value = effective_scaler_filter(settings)
        if filter_value in ("hybrid", "neural"):
            lines.append(
                f"model: {details['model']} ({details['name'] or 'custom'}, "
                f"{details['scale'] or '?'}x)")
        if filter_value == "hybrid":
            lines.append(f"gate: {details['gate']}")
        elif filter_value.startswith("plugin:"):
            lines.append(f"plugin: {filter_value[7:]}")
        lines.append("Launch with a game command inside Gamescope; "
                     "check setup validates the backend prerequisites only.")
        return True, "\n".join(lines)
    binary = scaler_path()
    if not binary:
        return False, ("openfg-scaler was not found. Build or install the "
                       "companion scaler first.")
    filter_value = (
        str(settings.get("scaler_filter", "hybrid") or "hybrid")
        if settings.get("scaler_neural_enabled") else "")
    scale = None
    if filter_value.startswith("plugin:"):
        try:
            from openfg_shared import discover_plugins
            for plugin in discover_plugins("upscaler"):
                if plugin["id"] == filter_value[7:]:
                    scale = plugin.get("scale") or None
                    break
        except Exception:
            scale = None
    else:
        details = scaler_model_details(
            str(settings.get("scaler_model", "")),
            str(settings.get("scaler_gate", "")))
        scale = details.get("scale")
    if scale not in (2, 3, 4):
        scale = 2
    input_size = "320x180"
    output_size = f"{320 * scale}x{180 * scale}"
    args = build_scaler_args(settings, source="test", input_size=input_size,
                             output_size=output_size, test=True)
    try:
        proc = subprocess.run(
            [binary, *args], capture_output=True, text=True,
            timeout=timeout)
    except subprocess.TimeoutExpired:
        return False, "Scaler setup test timed out."
    except OSError as error:
        return False, f"Cannot run {binary}: {error}"
    output = ((proc.stdout or "") + ("\n" + proc.stderr
                                     if proc.stderr else "")).strip()
    if proc.returncode == 0:
        lines = [line for line in output.splitlines() if line.strip()]
        summary = "\n".join(lines[-6:])
        return True, summary or "Scaler test completed."
    lines = [line for line in output.splitlines() if line.strip()]
    detail = "\n".join(lines[-12:]) or f"exit code {proc.returncode}"
    return False, detail


