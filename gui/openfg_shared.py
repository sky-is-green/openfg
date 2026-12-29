#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Shared paths and runtime-state helpers for the OpenFG GUI helpers.

The control file here is the same little key = value format read live by the
Vulkan layer (`src/control/control.cpp`).
"""

import json
import os
import re
import shlex
import shutil
import signal
import socket
import subprocess
import sys
import threading
import time
from pathlib import Path

STALE_MS = 8000
OSD_STALE_MS = 5000

DEFAULT_HOTKEYS = {
    "toggle_overlay": "Meta+Shift+O",
    "pause_generation": "Meta+Shift+G",
    "toggle_osd": "Meta+Shift+F",
}

HOTKEY_LABELS = {
    "toggle_overlay": "Toggle FPS overlay",
    "pause_generation": "Pause / resume generation",
    "toggle_osd": "Open / hide live OSD",
}

CONTROL_KEYS = (
    "attached",
    "overlay",
    "paused",
    "benchmark",
    "multiplier",
    "fill_fps",
    "target_fps",
    "max_presented_fps",
    "overlay_position",
    "overlay_margin",
    "overlay_opacity",
    "overlay_size",
    "overlay_font",
    "overlay_detail",
    "overlay_theme",
    "overlay_single_line",
    "overlay_items",
)

OVERLAY_POSITIONS = (
    "top-left", "top-center", "top-right",
    "middle-left", "middle-center", "middle-right",
    "bottom-left", "bottom-center", "bottom-right",
)
OVERLAY_FONTS = ("pixel", "compact")
OVERLAY_DETAILS = ("compact", "normal", "detailed")
OVERLAY_ITEMS = (
    "fps", "real_fps", "gen_fps", "frametime", "p99", "low1", "low01",
    "mode", "state", "fill", "gate", "overhead", "graph",
)


def themes_dir() -> Path:
    override = os.environ.get("OPENFG_THEMES_DIR")
    if override:
        return Path(override)
    base = Path(os.environ.get("XDG_CONFIG_HOME", Path.home() / ".config"))
    return base / "openfg" / "themes"


def _strip_theme_comment(line: str) -> str:
    quote = None
    escaped = False
    out = []
    for char in line:
        if quote:
            out.append(char)
            if escaped:
                escaped = False
            elif char == "\\":
                escaped = True
            elif char == quote:
                quote = None
        elif char in ("'", '"'):
            quote = char
            out.append(char)
        elif char == "#":
            break
        else:
            out.append(char)
    return "".join(out).strip()


def _parse_theme_quoted(value: str):
    """Parse one quoted theme string, matching the layer's parser."""
    if len(value) < 2 or value[0] not in "\"'" or value[-1] != value[0]:
        return None
    quote = value[0]
    result = []
    index = 1
    end = len(value) - 1
    while index < end:
        char = value[index]
        if quote == '"' and char == "\\":
            index += 1
            if index >= end:
                return None
            result.append(value[index])
        else:
            result.append(char)
        index += 1
    return "".join(result)


def parse_theme_file(path: Path) -> dict:
    """Parse the small user-theme format (name/background/text/graph).

    Returns an empty dict when the file is missing or invalid (unknown keys,
    bad colors, unquoted values or an unsupported section), matching the
    layer's ``parseOverlayTheme`` behaviour so the GUI preview falls back to
    the neutral palette exactly like the in-game overlay.
    """
    result = {}
    try:
        lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return {}
    for raw in lines:
        line = _strip_theme_comment(raw)
        if not line:
            continue
        if line.startswith("["):
            if line != "[theme]":
                return {}
            continue
        if "=" not in line:
            return {}
        key, value_text = (part.strip() for part in line.split("=", 1))
        value = _parse_theme_quoted(value_text)
        if value is None:
            return {}
        if key == "name":
            if not value:
                return {}
            result[key] = value
        elif key in ("background", "text", "graph"):
            if not re.fullmatch(r"#[0-9a-fA-F]{6}(?:[0-9a-fA-F]{2})?",
                                value):
                return {}
            result[key] = value
        else:
            return {}
    return result


def theme_path(theme_id: str) -> Path:
    """Resolve a theme id or explicit path the same way the layer does."""
    value = str(theme_id or "").strip()
    if "/" in value or "\\" in value or value.lower().endswith(".toml"):
        return Path(value).expanduser()
    return themes_dir() / f"{value}.toml"


def list_overlay_themes() -> list[tuple[str, str]]:
    directory = themes_dir()
    found = []
    try:
        entries = sorted(directory.glob("*.toml"))
    except OSError:
        return []
    for entry in entries:
        if not entry.is_file():
            continue
        theme_id = entry.stem
        parsed = parse_theme_file(entry)
        found.append((theme_id, str(parsed.get("name") or theme_id)))
    return found


def state_dir() -> Path:
    """Shared host/container state directory.

    XDG_RUNTIME_DIR is private inside Steam/Proton containers, so status and
    control files must live in XDG_STATE_HOME (or ~/.local/state) instead.
    """
    state = os.environ.get("XDG_STATE_HOME")
    if state:
        return Path(state)
    return Path.home() / ".local" / "state"


def runtime_dir() -> Path:
    runtime = os.environ.get("XDG_RUNTIME_DIR")
    if runtime:
        return Path(runtime)
    return state_dir()


def status_path() -> Path:
    return state_dir() / "openfg" / "status.json"


def control_path() -> Path:
    override = os.environ.get("OPENFG_CONTROL")
    if override:
        return Path(override)
    return state_dir() / "openfg" / "control"


def config_path() -> Path:
    override = os.environ.get("OPENFG_CONFIG")
    if override:
        return Path(override)
    base = Path(os.environ.get("XDG_CONFIG_HOME", Path.home() / ".config"))
    return base / "openfg" / "conf.toml"


def profiles_dir() -> Path:
    override = os.environ.get("OPENFG_PROFILE_DIR")
    if override:
        return Path(override)
    base = Path(os.environ.get("XDG_CONFIG_HOME", Path.home() / ".config"))
    return base / "openfg" / "profiles"


def models_dir() -> Path:
    """Directory for downloaded public openfg-scaler model packages."""
    override = os.environ.get("OPENFG_MODELS_DIR")
    if override:
        return Path(override).expanduser()
    data = os.environ.get("XDG_DATA_HOME")
    base = Path(data).expanduser() if data else (
        Path.home() / ".local" / "share")
    return base / "openfg" / "models"


PLUGIN_KIND_DIRS = {
    "upscaler": "upscalers",
    "generator": "generators",
}
PLUGIN_ID_RE = re.compile(r"^[A-Za-z0-9._-]{1,96}$")


def plugins_dir() -> Path:
    """Directory for user-installed external framework plugins."""
    override = os.environ.get("OPENFG_PLUGINS_DIR")
    if override:
        return Path(override).expanduser()
    data = os.environ.get("XDG_DATA_HOME")
    base = Path(data).expanduser() if data else (
        Path.home() / ".local" / "share")
    return base / "openfg" / "plugins"


def _valid_plugin_id(value: str) -> bool:
    value = str(value or "")
    return bool(PLUGIN_ID_RE.fullmatch(value)) and value not in (".", "..")


def inspect_plugin_dir(
    directory: Path | str,
    expected_kind: str | None = None,
    require_dir_match: bool = True,
) -> dict:
    """Validate an openfg-plugin.json plugin folder and return metadata."""
    directory = Path(directory).expanduser()
    manifest = directory / "openfg-plugin.json"
    if not manifest.is_file():
        raise ValueError(f"missing {manifest}")
    try:
        data = json.loads(manifest.read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        raise ValueError(f"invalid plugin manifest {manifest}: {error}") from error
    if not isinstance(data, dict):
        raise ValueError("plugin manifest must be a JSON object")
    if data.get("format") != "openfg-plugin":
        raise ValueError('plugin format must be "openfg-plugin"')
    if data.get("manifest_version") != 1:
        raise ValueError("unsupported plugin manifest_version")
    plugin_id = str(data.get("id", ""))
    if not _valid_plugin_id(plugin_id):
        raise ValueError("invalid plugin id")
    if require_dir_match and directory.name != plugin_id:
        raise ValueError("plugin id must match its folder name")
    kind = str(data.get("kind", ""))
    if kind not in PLUGIN_KIND_DIRS:
        raise ValueError('plugin kind must be "upscaler" or "generator"')
    if expected_kind is not None and kind != expected_kind:
        raise ValueError(f"expected a {expected_kind} plugin, found {kind}")
    name = str(data.get("name", "")).strip()
    if not name:
        raise ValueError("plugin name must not be empty")
    if data.get("abi") != 1:
        raise ValueError("unsupported plugin abi")
    library_text = str(data.get("library", ""))
    if not library_text or Path(library_text).is_absolute():
        raise ValueError("plugin library must be a relative path")
    if ".." in Path(library_text).parts:
        raise ValueError("plugin library must stay inside the plugin folder")
    library = directory / library_text
    try:
        root_resolved = directory.resolve()
        library_resolved = library.resolve()
        library_resolved.relative_to(root_resolved)
    except (OSError, ValueError) as error:
        raise ValueError("plugin library must stay inside the plugin folder") from error
    if not library_resolved.is_file():
        raise ValueError(f"plugin library not found: {library}")
    scale = data.get("scale", 0)
    if isinstance(scale, bool) or not isinstance(scale, int) or (
            scale != 0 and not 2 <= scale <= 4):
        raise ValueError("plugin scale must be 0 or 2..4")
    hdr = data.get("hdr", False)
    if not isinstance(hdr, bool):
        raise ValueError("plugin hdr must be a boolean")
    return {
        "kind": kind,
        "id": plugin_id,
        "name": name,
        "version": str(data.get("plugin_version", "")),
        "license": str(data.get("license", "")),
        "description": str(data.get("description", "")),
        "abi": int(data.get("abi", 1)),
        "scale": scale,
        "hdr": hdr,
        "directory": directory,
        "manifest": manifest,
        "library": library_resolved,
    }


def discover_plugins(
    kind: str | None = None,
    errors: list[str] | None = None,
) -> list[dict]:
    """List installed valid plugins, optionally for one kind."""
    kinds = [kind] if kind else list(PLUGIN_KIND_DIRS)
    root = plugins_dir()
    found = []
    for plugin_kind in kinds:
        kind_dir = root / PLUGIN_KIND_DIRS[plugin_kind]
        try:
            entries = sorted(kind_dir.iterdir())
        except OSError:
            continue
        for entry in entries:
            if not entry.is_dir():
                continue
            manifest = entry / "openfg-plugin.json"
            if not manifest.is_file():
                continue
            try:
                found.append(inspect_plugin_dir(
                    entry, expected_kind=plugin_kind))
            except ValueError as error:
                if errors is not None:
                    errors.append(str(error))
    found.sort(key=lambda item: (item["kind"], item["id"].lower()))
    return found


def import_plugin(source: Path | str, overwrite: bool = False) -> dict:
    """Validate and copy a plugin folder into the user plugin directory."""
    source = Path(source).expanduser()
    info = inspect_plugin_dir(source, require_dir_match=False)
    if any(path.is_symlink() for path in source.rglob("*")):
        raise ValueError("plugin folders must not contain symlinks")
    target = plugins_dir() / PLUGIN_KIND_DIRS[info["kind"]] / info["id"]
    if target.exists() and not overwrite:
        raise FileExistsError(
            f"plugin '{info['id']}' is already installed at {target}")
    target.parent.mkdir(parents=True, exist_ok=True)
    temporary = target.parent / (info["id"] + f".tmp.{os.getpid()}")
    if temporary.exists():
        shutil.rmtree(temporary)
    try:
        shutil.copytree(source, temporary, symlinks=False)
        inspect_plugin_dir(
            temporary, expected_kind=info["kind"], require_dir_match=False)
        if target.exists():
            shutil.rmtree(target)
        os.replace(temporary, target)
    finally:
        if temporary.exists():
            shutil.rmtree(temporary, ignore_errors=True)
    return inspect_plugin_dir(target, expected_kind=info["kind"])


def remove_plugin(plugin_id: str, kind: str) -> None:
    if not _valid_plugin_id(plugin_id) or kind not in PLUGIN_KIND_DIRS:
        raise ValueError("invalid plugin id or kind")
    directory = plugins_dir() / PLUGIN_KIND_DIRS[kind] / plugin_id
    if directory.exists():
        shutil.rmtree(directory)


def import_model_package(source: Path | str, overwrite: bool = False) -> dict:
    """Validate and copy a model package folder into the models folder."""
    source = Path(source).expanduser()
    package = inspect_model_package(source)
    if package is None:
        raise ValueError(f"{source} has no model.ofg")
    if package.get("gate") is None:
        raise ValueError(
            f"{source} has no gate JSON (gate-synthetic-q0.json or gate.json)")
    if any(path.is_symlink() for path in source.rglob("*")):
        raise ValueError("model package folders must not contain symlinks")
    name = source.name
    if not re.fullmatch(r"[A-Za-z0-9._-]{1,96}", name) or name in (".", ".."):
        name = package.get("name", "")
    if not re.fullmatch(r"[A-Za-z0-9._-]{1,96}", name) or name in (".", ".."):
        raise ValueError("model package folder name is not a safe identifier")
    target = models_dir() / name
    if target.exists() and not overwrite:
        raise FileExistsError(
            f"model package '{name}' is already installed at {target}")
    target.parent.mkdir(parents=True, exist_ok=True)
    temporary = target.parent / (name + f".tmp.{os.getpid()}")
    if temporary.exists():
        shutil.rmtree(temporary)
    try:
        shutil.copytree(source, temporary, symlinks=False)
        if target.exists():
            shutil.rmtree(target)
        os.replace(temporary, target)
    finally:
        if temporary.exists():
            shutil.rmtree(temporary, ignore_errors=True)
    result = inspect_model_package(target)
    if result is None:
        raise ValueError("imported model package is invalid")
    return result


def _read_json_quiet(path: Path) -> dict:
    try:
        value = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError, TypeError):
        return {}
    return value if isinstance(value, dict) else {}


def inspect_model_package(directory: Path | str) -> dict | None:
    """Read model.ofg plus its gate/metadata from a package directory."""
    directory = Path(directory).expanduser()
    model = directory / "model.ofg"
    if not model.is_file():
        return None
    gate = None
    for name in ("gate-synthetic-q0.json", "gate.json"):
        candidate = directory / name
        if candidate.is_file():
            gate = candidate
            break
    if gate is None:
        gates = sorted(directory.glob("gate*.json"))
        if gates:
            gate = gates[0]
    metadata = _read_json_quiet(directory / "config.json")
    gate_data = _read_json_quiet(gate) if gate is not None else {}
    scale = None
    for source in (metadata, gate_data):
        value = source.get("scale")
        if isinstance(value, int) and not isinstance(value, bool) and \
                2 <= value <= 4:
            scale = value
            break
    return {
        "name": str(metadata.get("name") or directory.name),
        "directory": directory,
        "model": model,
        "gate": gate,
        "scale": scale,
        "version": str(metadata.get("version") or ""),
        "status": str(metadata.get("status") or ""),
        "license": str(metadata.get("license") or ""),
    }


def discover_model_packages() -> list[dict]:
    """List installed model packages under models_dir()."""
    root = models_dir()
    try:
        entries = sorted(root.iterdir())
    except OSError:
        return []
    packages = []
    for entry in entries:
        if not entry.is_dir():
            continue
        package = inspect_model_package(entry)
        if package is not None and package.get("gate") is not None:
            packages.append(package)
    packages.sort(key=lambda item: (
        item.get("scale") or 99, item["name"].lower()))
    return packages


def autostart_path() -> Path:
    base = Path(os.environ.get("XDG_CONFIG_HOME", Path.home() / ".config"))
    return base / "autostart" / "openfg-tray.desktop"


def osd_pid_path() -> Path:
    return runtime_dir() / "openfg" / "osd.pid"


def gui_socket_path() -> Path:
    return runtime_dir() / "openfg" / "gui.sock"


def read_status(path: Path | None = None):
    path = path or status_path()
    try:
        value = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    return value if isinstance(value, dict) else None


def status_is_stale(status, now_ms: int | None = None,
                    stale_ms: int = STALE_MS) -> bool:
    if not status:
        return True
    now_ms = now_ms if now_ms is not None else int(time.time() * 1000)
    try:
        updated = int(status.get("updated", 0))
    except (TypeError, ValueError):
        return True
    return now_ms - updated > stale_ms


def active_pid(status=None, stale_ms: int = STALE_MS) -> int:
    if status is None:
        status = read_status()
    if status_is_stale(status, stale_ms=stale_ms):
        return 0
    try:
        pid = int(status.get("pid", 0))
    except (TypeError, ValueError):
        return 0
    return pid if pid > 0 else 0


def _parse_bool(text: str):
    value = text.strip().lower()
    if value in ("true", "1", "on", "yes"):
        return True
    if value in ("false", "0", "off", "no"):
        return False
    return None


def read_control(path: Path | None = None) -> dict:
    """Return the explicit runtime overrides (empty on missing/invalid)."""
    path = path or control_path()
    try:
        text = path.read_text(encoding="utf-8")
    except OSError:
        return {}
    state: dict = {}
    for raw in text.splitlines():
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        if "=" not in line:
            return {}
        key, value = (part.strip() for part in line.split("=", 1))
        if key == "pid":
            try:
                state["pid"] = int(value)
            except ValueError:
                return {}
        elif key in ("attached", "overlay", "paused", "benchmark",
                     "overlay_single_line"):
            parsed = _parse_bool(value)
            if parsed is None:
                return {}
            state[key] = parsed
        elif key in ("multiplier", "fill_fps", "target_fps",
                     "max_presented_fps"):
            try:
                state[key] = int(value)
            except ValueError:
                return {}
        elif key in ("overlay_position", "overlay_font", "overlay_detail",
                     "overlay_theme"):
            value = value.strip().strip("\"'")
            if not value or "\n" in value or "\r" in value:
                return {}
            state[key] = value
        elif key in ("overlay_margin", "overlay_opacity", "overlay_size"):
            try:
                parsed = int(value)
            except ValueError:
                return {}
            if key == "overlay_opacity" and not (0 <= parsed <= 100):
                return {}
            if key == "overlay_size" and not (0 <= parsed <= 4):
                return {}
            if key == "overlay_margin" and not (0 <= parsed <= 512):
                return {}
            state[key] = parsed
        elif key == "overlay_items":
            items = [part.strip().strip("\"'")
                     for part in value.split(",") if part.strip()]
            if not items:
                return {}
            state[key] = items
        # Unknown keys are ignored for forward compatibility.
    return state


def _serialize_control(state: dict) -> str:
    lines = [f"pid = {int(state.get('pid', 0))}"]
    if "attached" in state:
        lines.append(f"attached = {'true' if state['attached'] else 'false'}")
    if "overlay" in state:
        lines.append(f"overlay = {'true' if state['overlay'] else 'false'}")
    if "paused" in state:
        lines.append(f"paused = {'true' if state['paused'] else 'false'}")
    if "benchmark" in state:
        lines.append(
            f"benchmark = {'true' if state['benchmark'] else 'false'}")
    if "overlay_single_line" in state:
        lines.append(
            "overlay_single_line = "
            f"{'true' if state['overlay_single_line'] else 'false'}")
    for key in ("multiplier", "fill_fps", "target_fps",
                "max_presented_fps"):
        if key in state:
            lines.append(f"{key} = {int(state[key])}")
    for key in ("overlay_position", "overlay_font", "overlay_detail",
                "overlay_theme"):
        if key in state:
            lines.append(f"{key} = {str(state[key]).strip()}")
    for key in ("overlay_margin", "overlay_opacity", "overlay_size"):
        if key in state:
            lines.append(f"{key} = {int(state[key])}")
    if "overlay_items" in state:
        items = state["overlay_items"]
        if isinstance(items, str):
            items = [part.strip() for part in items.split(",") if part.strip()]
        lines.append("overlay_items = " + ",".join(str(i) for i in items))
    return "\n".join(lines) + "\n"


def update_control(pid: int, updates: dict, path: Path | None = None) -> bool:
    """Update runtime overrides for `pid`.

    When `pid` changes, old overrides are discarded so a new game does not
    inherit the previous session's live state.
    """
    path = path or control_path()
    state = read_control(path)
    if int(state.get("pid", 0)) != int(pid):
        state = {}
    state["pid"] = int(pid)
    for key, value in updates.items():
        if key not in CONTROL_KEYS:
            continue
        if value is None:
            state.pop(key, None)
        else:
            state[key] = value
    try:
        path.parent.mkdir(parents=True, exist_ok=True)
        temporary = path.with_name(path.name + f".tmp.{os.getpid()}")
        temporary.write_text(_serialize_control(state), encoding="utf-8")
        os.replace(temporary, path)
    except OSError:
        return False
    return True


def clear_control(pid: int | None = None, path: Path | None = None) -> bool:
    """Remove runtime overrides (only if they target `pid` when given)."""
    path = path or control_path()
    if pid is not None:
        state = read_control(path)
        owner = int(state.get("pid", 0))
        if owner not in (0, int(pid)):
            return False
    try:
        path.unlink()
    except FileNotFoundError:
        pass
    except OSError:
        return False
    return True


def current_control_value(pid: int, key: str, status=None):
    """Effective value for toggles: runtime override, else layer status."""
    state = read_control()
    if int(state.get("pid", 0)) == int(pid) and key in state:
        return state[key]
    if status is None:
        status = read_status()
    if status and int(status.get("pid", 0)) == int(pid):
        mapping = {"overlay": "overlay", "paused": "paused"}
        field = mapping.get(key)
        if field and field in status:
            return bool(status[field])
        if key in status:
            return status[key]
    return None


def load_hotkeys(path: Path | None = None) -> dict:
    result = dict(DEFAULT_HOTKEYS)
    path = path or config_path()
    try:
        import tomllib
        data = tomllib.loads(path.read_text(encoding="utf-8"))
    except Exception:
        return result
    section = data.get("hotkeys")
    if isinstance(section, dict):
        for key in result:
            if key in section:
                result[key] = str(section[key])
    return result


def config_stamp(path: Path | None = None):
    path = path or config_path()
    try:
        info = path.stat()
    except OSError:
        return None
    return (info.st_mtime_ns, info.st_size)


_TRIGGER_KEYS = {
    "Space": "space",
    "Esc": "Escape",
    "Escape": "Escape",
    "Tab": "Tab",
    "Backtab": "ISO_Left_Tab",
    "Backspace": "BackSpace",
    "Return": "Return",
    "Enter": "Return",
    "Ins": "Insert",
    "Insert": "Insert",
    "Del": "Delete",
    "Delete": "Delete",
    "Home": "Home",
    "End": "End",
    "PgUp": "Prior",
    "PgDown": "Next",
    "Up": "Up",
    "Down": "Down",
    "Left": "Left",
    "Right": "Right",
    "Print": "Print",
    "Pause": "Pause",
    "Menu": "Menu",
    "CapsLock": "Caps_Lock",
    "NumLock": "Num_Lock",
    "ScrollLock": "Scroll_Lock",
}

_MODIFIERS = {
    "meta": "LOGO",
    "super": "LOGO",
    "logo": "LOGO",
    "win": "LOGO",
    "ctrl": "CTRL",
    "control": "CTRL",
    "alt": "ALT",
    "shift": "SHIFT",
    "num": "NUM",
}


def hotkey_to_trigger(sequence: str) -> str | None:
    """Convert Qt portable key sequence text to the shortcuts XDG trigger."""
    sequence = (sequence or "").strip()
    if not sequence:
        return None
    parts = [part.strip() for part in sequence.split("+") if part.strip()]
    if not parts:
        return None
    key = parts[-1]
    modifiers = []
    for part in parts[:-1]:
        modifier = _MODIFIERS.get(part.lower())
        if not modifier:
            return None
        if modifier not in modifiers:
            modifiers.append(modifier)
    if len(key) == 1 and key.isalpha():
        symbol = key.lower()
    elif len(key) == 1 and key.isdigit():
        symbol = key
    else:
        symbol = _TRIGGER_KEYS.get(key, key)
    if not re.fullmatch(r"[A-Za-z0-9_]+", symbol):
        return None
    return "+".join(modifiers + [symbol])


def osd_script() -> Path | None:
    candidate = Path(__file__).resolve().with_name("openfg-osd.py")
    return candidate if candidate.is_file() else None


def osd_launcher() -> list[str] | None:
    found = shutil.which("openfg-osd")
    if found:
        return [found]
    script = osd_script()
    if script:
        return [sys.executable, str(script)]
    return None


def read_osd_pid() -> int:
    try:
        pid = int(osd_pid_path().read_text(encoding="utf-8").strip())
    except (OSError, ValueError):
        return 0
    if pid <= 0:
        return 0
    try:
        cmdline = Path(f"/proc/{pid}/cmdline").read_bytes()
    except OSError:
        return 0
    if b"openfg-osd" not in cmdline:
        return 0
    return pid


def pid_alive(pid: int) -> bool:
    try:
        stat = Path(f"/proc/{pid}/stat").read_text(
            encoding="utf-8", errors="replace")
    except OSError:
        return False
    marker = stat.rfind(")")
    if marker < 0 or marker + 2 >= len(stat):
        return False
    return stat[marker + 2] not in ("Z", "X")


def _reap_later(proc: subprocess.Popen) -> None:
    """Reap a fire-and-forget helper so it does not linger as a zombie."""
    threading.Thread(target=proc.wait, name="openfg-reaper", daemon=True).start()


def launch_osd(parent_pid: int | None = None) -> bool:
    command = osd_launcher()
    if not command:
        return False
    env = os.environ.copy()
    if parent_pid:
        env["OPENFG_OSD_PARENT_PID"] = str(int(parent_pid))
    else:
        env.pop("OPENFG_OSD_PARENT_PID", None)
    try:
        proc = subprocess.Popen(
            command, start_new_session=True, stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env)
    except OSError:
        return False
    _reap_later(proc)
    return True


def toggle_osd(parent_pid: int | None = None) -> bool:
    pid = read_osd_pid()
    if pid:
        try:
            os.kill(pid, signal.SIGUSR1)
            return True
        except OSError:
            pass
    return launch_osd(parent_pid=parent_pid)


def send_gui_command(command: str, timeout: float = 0.75) -> bool:
    """Deliver a command to the running control panel, if there is one."""
    command = (command or "").strip()
    if not command:
        return False
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    sock.settimeout(timeout)
    try:
        sock.connect(str(gui_socket_path()))
        sock.sendall((command + "\n").encode("utf-8"))
        reply = sock.recv(16)
        return reply.startswith(b"ok")
    except OSError:
        return False
    finally:
        try:
            sock.close()
        except OSError:
            pass


def terminal_command(args: list[str]):
    """Return (terminal_name, argv) that runs `args` in a terminal window."""
    command_args = list(args)
    override = os.environ.get("OPENFG_TERMINAL")
    if override:
        return "OPENFG_TERMINAL", shlex.split(override) + command_args
    candidates = [
        ("konsole", ["konsole", "--new-tab", "-e", *command_args]),
        ("alacritty", ["alacritty", "--title", "OpenFG CLI",
                       "-e", *command_args]),
        ("kitty", ["kitty", "--title", "OpenFG CLI", *command_args]),
        ("foot", ["foot", *command_args]),
        ("gnome-terminal", ["gnome-terminal", "--title=OpenFG CLI",
                            "--", *command_args]),
        ("xterm", ["xterm", "-T", "OpenFG CLI", "-e", *command_args]),
        ("xdg-terminal-exec", ["xdg-terminal-exec", *command_args]),
    ]
    for name, command in candidates:
        if shutil.which(name):
            return name, command
    return None


def launch_terminal(args: list[str]) -> tuple[bool, str]:
    """Open `args` in a terminal window, detached from this process."""
    found = terminal_command(args)
    if not found:
        return False, (
            "No terminal emulator found (install konsole, alacritty, kitty, "
            "foot, gnome-terminal or xterm, or set OPENFG_TERMINAL).")
    name, command = found
    try:
        proc = subprocess.Popen(
            command, start_new_session=True, stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    except OSError as error:
        return False, f"Cannot launch {name}: {error}"
    _reap_later(proc)
    return True, name


def launch_gui(args: list[str] | None = None) -> bool:
    args = list(args or [])
    command = "pick" if "--pick" in args else "show"
    if send_gui_command(command):
        return True
    found = shutil.which("openfg-gui")
    if found:
        command_line = [found]
    else:
        script = Path(__file__).resolve().with_name("openfg-gui.py")
        if not script.is_file():
            return False
        command_line = [sys.executable, str(script)]
    if args:
        command_line.extend(args)
    try:
        proc = subprocess.Popen(
            command_line, start_new_session=True, stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    except OSError:
        return False
    _reap_later(proc)
    return True
