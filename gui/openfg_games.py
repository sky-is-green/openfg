#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Window picking, live attach and stored game list helpers for OpenFG.

The layer is loaded as an implicit Vulkan layer and prepared in standby.
The in-app window picker (KWin's queryWindowInfo on KDE Wayland) identifies
the clicked window's process; the layer then activates that process live
through the pid-scoped control file, with no restart and no manual .exe
entry. Games attached this way are remembered in a small JSON list so they
can be given per-game profiles later.
"""

import json
import os
import sys
import time
from pathlib import Path

from openfg_shared import (
    control_path,
    profiles_dir,
    read_control,
    status_is_stale,
    read_status,
    update_control,
)


def _basename(value: str) -> str:
    return value.replace("\\", "/").rsplit("/", 1)[-1]


def _read_cmdline(pid: int) -> list[str]:
    try:
        raw = Path(f"/proc/{pid}/cmdline").read_bytes()
    except OSError:
        return []
    return [part.decode("utf-8", "replace")
            for part in raw.split(b"\0") if part]


def _exe_basename(value: str) -> str:
    base = _basename(value.removesuffix(" (deleted)")).strip()
    if base.lower().endswith(".exe") and len(base) > 4:
        return base
    return ""


def resolve_process(pid: int) -> dict | None:
    """Best-effort game/application name for a process id.

    Mirrors the layer's process-name order: a Wine/Proton ``.exe`` from
    ``/proc/<pid>/exe``, cmdline or memory maps is preferred over the native
    loader name, so status and stored game names match the include list.
    """
    try:
        pid = int(pid)
    except (TypeError, ValueError):
        return None
    if pid <= 0:
        return None
    try:
        target = os.readlink(f"/proc/{pid}/exe")
    except OSError:
        target = ""
    exe_name = _exe_basename(target)
    if exe_name:
        return {"pid": pid, "process": exe_name, "path": target}
    args = _read_cmdline(pid)
    for arg in args:
        name = _exe_basename(arg)
        if name:
            return {"pid": pid, "process": name, "path": arg}
    host = _maps_exe(pid)
    if host:
        return {"pid": pid, "process": host[0], "path": host[1]}
    if target:
        base = _basename(target.removesuffix(" (deleted)")).strip()
        if base:
            return {"pid": pid, "process": base, "path": target}
    try:
        comm = Path(f"/proc/{pid}/comm").read_text(encoding="utf-8").strip()
    except OSError:
        comm = ""
    if comm:
        return {"pid": pid, "process": comm, "path": ""}
    for arg in args:
        base = _basename(arg).strip()
        if base:
            return {"pid": pid, "process": base, "path": arg}
    return None


def _maps_exe(pid: int) -> tuple[str, str] | None:
    try:
        with open(f"/proc/{pid}/maps", encoding="utf-8", errors="replace") as f:
            for line in f:
                if ".exe" not in line.lower():
                    continue
                fields = line.split(None, 5)
                if len(fields) < 6:
                    continue
                raw = fields[5].strip()
                if raw.endswith(" (deleted)"):
                    raw = raw[:-10]
                base = _basename(raw)
                if base.lower().endswith(".exe") and len(base) > 4:
                    return base, raw
    except OSError:
        pass
    return None


def _mentions_target(pid: int, target: str) -> bool:
    for arg in _read_cmdline(pid):
        if _basename(arg).lower() == target:
            return True
        if target in arg.lower():
            return True
    try:
        exe = os.readlink(f"/proc/{pid}/exe")
        if _basename(exe).lower() == target:
            return True
    except OSError:
        pass
    return False


_NON_GAME_PROCESSES = {
    "explorer.exe",
    "services.exe",
    "winedevice.exe",
    "plugplay.exe",
    "svchost.exe",
    "wineboot.exe",
    "conhost.exe",
    "rpcss.exe",
    "start.exe",
    "steam.exe",
    "steamwebhelper.exe",
    "gameoverlayui.exe",
    "reaper",
    "reaper.exe",
}


def _is_attachable_name(process: str) -> bool:
    lower = process.lower()
    if lower in _NON_GAME_PROCESSES:
        return False
    if lower == "python" or lower.startswith("python3"):
        return False
    if lower in ("wine", "wine64", "wine-preloader", "wine64-preloader",
                 "wineserver", "proton"):
        return False
    if lower.startswith("steamwebhelper"):
        return False
    if lower in ("openfg-gui", "openfg-osd", "openfg-tray"):
        return False
    return True


def _is_attachable_pid(pid: int) -> bool:
    if not _layer_loaded(pid):
        return False
    try:
        cmdline = Path(f"/proc/{pid}/cmdline").read_bytes()
    except OSError:
        return False
    return not any(helper in cmdline for helper in (
        b"openfg-gui", b"openfg-osd", b"openfg-tray", b"openfg_games"))


def find_running_pids(process: str) -> list[int]:
    """Pids with the OpenFG layer loaded whose process name matches."""
    target = _basename(process).lower()
    if not target:
        return []
    candidates = []
    for entry in os.listdir("/proc"):
        if not entry.isdigit():
            continue
        pid = int(entry)
        if pid == os.getpid():
            continue
        candidates.append(pid)
    results = []
    remaining = []
    # Fast pass: layer-loaded processes whose cmdline/native exe names it.
    for pid in candidates:
        if _mentions_target(pid, target) and _is_attachable_pid(pid):
            info = resolve_process(pid)
            if info and info["process"].lower() == target:
                results.append(pid)
            else:
                remaining.append(pid)
        else:
            remaining.append(pid)
    if results:
        return results
    # Slower pass: scanning maps catches Wine processes whose cmdline is a
    # loader rather than the .exe path.
    for pid in remaining:
        if not _is_attachable_pid(pid):
            continue
        info = resolve_process(pid)
        if info and info["process"].lower() == target:
            results.append(pid)
    return results


def _layer_loaded(pid: int) -> bool:
    try:
        with open(f"/proc/{pid}/maps", encoding="utf-8", errors="replace") as f:
            for line in f:
                if "libopenfg-layer.so" in line:
                    return True
    except OSError:
        pass
    return False


def process_has_layer(pid: int) -> bool:
    """True when the selected process has the OpenFG Vulkan layer mapped."""
    try:
        return _layer_loaded(int(pid))
    except (TypeError, ValueError):
        return False


_VIDEO_PLAYERS = {
    "mpv", "mpvnet", "vlc", "mplayer", "smplayer", "celluloid",
    "haruna", "totem", "kodi", "mpc-hc", "mpc-hc64", "potplayer",
    "mpc-be", "mpc-be64",
}


def is_video_process(process: str) -> bool:
    """True for common video-player process names the layer auto-detects."""
    base = _basename(process).strip().lower()
    if base.endswith(".exe"):
        base = base[:-4]
    return base in _VIDEO_PLAYERS


def list_attachable_processes() -> list[dict]:
    """Running processes with the OpenFG layer loaded (fallback picker)."""
    found = []
    seen = set()
    for entry in os.listdir("/proc"):
        if not entry.isdigit():
            continue
        pid = int(entry)
        if pid == os.getpid() or pid in seen:
            continue
        if not _is_attachable_pid(pid):
            continue
        info = resolve_process(pid)
        if not info or not _is_attachable_name(info["process"]):
            continue
        found.append(info)
        seen.add(pid)
    found.sort(key=lambda item: (item["process"].lower(), item["pid"]))
    return found


def kwin_available() -> bool:
    try:
        import dbus
        bus = dbus.SessionBus()
        return bool(bus.name_has_owner("org.kde.KWin"))
    except Exception:
        return False


def pick_window_kwin():
    """Ask KWin for a window the user clicks.

    Returns a dict, None when cancelled, or raises RuntimeError when the
    desktop does not provide the KWin queryWindowInfo interface.
    """
    try:
        import dbus
    except Exception as error:  # pragma: no cover - optional dependency
        raise RuntimeError(
            "KWin window picking needs python-dbus") from error
    bus = dbus.SessionBus()
    if not bus.name_has_owner("org.kde.KWin"):
        raise RuntimeError("KWin window picking is not available")
    obj = bus.get_object("org.kde.KWin", "/KWin")
    iface = dbus.Interface(obj, "org.kde.KWin")
    try:
        # Never let the D-Bus timeout expire while KWin is still waiting for
        # a click: an abandoned query leaves KWin's window selector active.
        info = iface.queryWindowInfo(timeout=7 * 24 * 60 * 60)
    except dbus.DBusException as error:
        name = error.get_dbus_name() or ""
        if "UserCancel" in name or "cancel" in str(error).lower():
            return None
        raise RuntimeError(str(error)) from error
    def value(key, default=""):
        try:
            return info.get(key, default)
        except Exception:
            return default
    pid = int(value("pid", 0))
    if pid <= 0:
        raise RuntimeError("the selected window has no process id")
    resolved = resolve_process(pid) or {}
    title = str(value("caption", "") or "")
    resource_class = str(value("resourceClass", "") or "")
    process = resolved.get("process") or resource_class or "unknown"
    return {
        "pid": pid,
        "process": process,
        "title": title,
        "resource_class": resource_class,
        "path": resolved.get("path", ""),
        "uuid": str(value("uuid", "") or ""),
        "width": int(value("width", 0) or 0),
        "height": int(value("height", 0) or 0),
        "layer_loaded": process_has_layer(pid),
    }


def games_path() -> Path:
    base = Path(os.environ.get("XDG_CONFIG_HOME", Path.home() / ".config"))
    return base / "openfg" / "games.json"


def load_games() -> list[dict]:
    path = games_path()
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return []
    games = data.get("games", []) if isinstance(data, dict) else []
    result = []
    seen = set()
    for item in games:
        if not isinstance(item, dict):
            continue
        process = _basename(str(item.get("process", ""))).strip()
        if not process:
            continue
        key = process.lower()
        if key in seen:
            continue
        seen.add(key)
        try:
            last_used = int(item.get("last_used", 0))
        except (TypeError, ValueError):
            last_used = 0
        result.append({
            "process": process,
            "title": str(item.get("title", "") or ""),
            "path": str(item.get("path", "") or ""),
            "last_used": last_used,
        })
    result.sort(key=lambda item: (-item["last_used"], item["process"].lower()))
    return result


def save_games(games: list[dict]) -> bool:
    path = games_path()
    try:
        path.parent.mkdir(parents=True, exist_ok=True)
        temporary = path.with_name(path.name + f".tmp.{os.getpid()}")
        temporary.write_text(
            json.dumps({"version": 1, "games": games}, indent=2) + "\n",
            encoding="utf-8")
        os.replace(temporary, path)
    except OSError:
        return False
    return True


def remember_game(process: str, title: str = "", path: str = "",
                  games: list[dict] | None = None) -> list[dict]:
    process = _basename(process).strip()
    if not process:
        return games if games is not None else load_games()
    current = list(games) if games is not None else load_games()
    found = None
    for item in current:
        if item["process"].lower() == process.lower():
            found = item
            break
    if found is None:
        found = {"process": process, "title": "", "path": "", "last_used": 0}
        current.append(found)
    if title:
        found["title"] = title
    if path:
        found["path"] = path
    found["last_used"] = int(time.time())
    current.sort(key=lambda item: (-item["last_used"], item["process"].lower()))
    save_games(current)
    return current


def remove_game(process: str) -> list[dict]:
    target = _basename(process).lower()
    current = [item for item in load_games()
               if item["process"].lower() != target]
    save_games(current)
    return current


def profile_path_for(process: str) -> Path:
    return profiles_dir() / f"{_basename(process)}.toml"


def has_profile(process: str) -> bool:
    return profile_path_for(process).is_file()


def control_snapshot():
    try:
        return control_path().read_text(encoding="utf-8")
    except OSError:
        return None


def restore_control_snapshot(text):
    path = control_path()
    try:
        if text is None:
            try:
                path.unlink()
            except FileNotFoundError:
                pass
            return True
        path.parent.mkdir(parents=True, exist_ok=True)
        temporary = path.with_name(path.name + f".tmp.{os.getpid()}")
        temporary.write_text(text, encoding="utf-8")
        os.replace(temporary, path)
        return True
    except OSError:
        return False


def attach_pid(pid: int, live_overrides: dict | None = None):
    """Attach live to pid. Returns (ok, previous_control_snapshot)."""
    snapshot = control_snapshot()
    updates = {"attached": True}
    if live_overrides:
        updates.update(live_overrides)
    ok = update_control(pid, updates)
    return ok, snapshot


def detach_pid(pid: int) -> bool:
    return update_control(pid, {"attached": False})


def status_for_pid(pid: int, stale_ms: int = 8000):
    status = read_status()
    if status_is_stale(status, stale_ms=stale_ms):
        return None
    try:
        if int(status.get("pid", 0)) != int(pid):
            return None
    except (TypeError, ValueError):
        return None
    return status


def main(argv: list[str]) -> int:
    if not argv:
        print("usage: openfg_games.py pick|list|resolve <pid>",
              file=sys.stderr)
        return 2
    command = argv[0]
    if command == "pick":
        try:
            info = pick_window_kwin()
        except Exception as error:
            print(json.dumps({"ok": False, "error": str(error)}))
            return 1
        if info is None:
            print(json.dumps({"ok": False, "cancelled": True}))
            return 0
        print(json.dumps({"ok": True, **info}))
        return 0
    if command == "list":
        print(json.dumps({"ok": True, "processes": list_attachable_processes()}))
        return 0
    if command == "resolve" and len(argv) == 2:
        try:
            info = resolve_process(int(argv[1]))
        except ValueError:
            info = None
        print(json.dumps({"ok": info is not None, "info": info}))
        return 0 if info else 1
    print("usage: openfg_games.py pick|list|resolve <pid>", file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
