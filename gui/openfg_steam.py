#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Read-only Steam/Proton library discovery for openfg Control.

Scans Steam library folders and appmanifest files to suggest game process
names for the saved-games list. It never launches games, modifies game files,
or changes Steam configuration.
"""

import os
from pathlib import Path

_SKIP_DIRS = {
    "_commonredist", "commonredist", "redist", "redistributable",
    "redistributables", "support", "directx", "dotnet", "vcredist",
    "__installer", "installers", "easyanticheat", "battleye",
    "crashreportclient", "crashpad", "directx_redist",
}

_EXCLUDE_EXE_PREFIXES = (
    "unitycrashhandler", "unins", "vc_redist", "vcredist", "dxsetup",
    "dxwebsetup", "dotnet", "easyanticheat", "battleye", "beservice",
    "start_protected_game", "crashreport", "crashhandler", "gameoverlayui",
    "steamerrorreporter", "oalinst", "ue4prereqsetup", "ueprereqsetup",
    "setup", "installer", "update", "launcher_installer",
)

_MAX_SCAN_ENTRIES = 6000
_MAX_DEPTH = 4


def _tokenize_vdf(text: str):
    i = 0
    n = len(text)
    while i < n:
        c = text[i]
        if c.isspace():
            i += 1
            continue
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            newline = text.find("\n", i + 2)
            i = n if newline < 0 else newline + 1
            continue
        if c in "{}":
            yield c
            i += 1
            continue
        if c == '"':
            i += 1
            value = []
            while i < n:
                c = text[i]
                if c == '"':
                    i += 1
                    break
                if c == "\\" and i + 1 < n:
                    escaped = text[i + 1]
                    mapping = {
                        "n": "\n", "t": "\t", "\\": "\\", '"': '"',
                    }
                    value.append(mapping.get(escaped, escaped))
                    i += 2
                    continue
                value.append(c)
                i += 1
            yield "".join(value)
            continue
        start = i
        while i < n and not text[i].isspace() and text[i] not in "{}":
            i += 1
        yield text[start:i]


def parse_vdf(text: str) -> dict:
    """Parse Steam KeyValues text into nested dictionaries."""
    root: dict = {}
    stack = [root]
    pending_key = None
    for token in _tokenize_vdf(text):
        if token == "{":
            if pending_key is None:
                pending_key = "_"
            child: dict = {}
            stack[-1][pending_key] = child
            stack.append(child)
            pending_key = None
        elif token == "}":
            if len(stack) > 1:
                stack.pop()
            pending_key = None
        elif pending_key is None:
            pending_key = token
        else:
            stack[-1][pending_key] = token
            pending_key = None
    return root


def _get_ci(mapping, key: str, default=None):
    if not isinstance(mapping, dict):
        return default
    if key in mapping:
        return mapping[key]
    lower = key.lower()
    for candidate, value in mapping.items():
        if str(candidate).lower() == lower:
            return value
    return default


def steam_roots() -> list[Path]:
    """Candidate Steam installation roots on this machine."""
    override = os.environ.get("OPENFG_STEAM_DIRS")
    if override:
        values = [Path(part.strip()).expanduser()
                  for part in override.split(os.pathsep) if part.strip()]
    else:
        home = Path.home()
        xdg_data = Path(os.environ.get("XDG_DATA_HOME", home / ".local/share"))
        values = [
            Path(os.environ.get("STEAM_DIR", "")).expanduser()
            if os.environ.get("STEAM_DIR") else None,
            home / ".steam" / "steam",
            home / ".steam" / "root",
            home / ".local" / "share" / "Steam",
            xdg_data / "Steam",
            home / ".var" / "app" / "com.valvesoftware.Steam" /
            ".local" / "share" / "Steam",
            home / ".var" / "app" / "com.valvesoftware.Steam" /
            ".steam" / "steam",
        ]
    result = []
    seen = set()
    for path in values:
        if path is None:
            continue
        try:
            resolved = path.resolve()
        except OSError:
            continue
        key = str(resolved)
        if key in seen or not resolved.is_dir():
            continue
        seen.add(key)
        result.append(resolved)
    return result


def library_paths(roots: list[Path] | None = None) -> list[Path]:
    """Return Steam library folders discovered from roots/libraryfolders.vdf."""
    root_paths = steam_roots() if roots is None else [
        Path(root).expanduser() for root in roots]
    libraries = []
    seen = set()

    def add(path: Path):
        try:
            resolved = path.resolve()
        except OSError:
            return
        key = str(resolved)
        if key in seen:
            return
        seen.add(key)
        if resolved.is_dir():
            libraries.append(resolved)

    for root in root_paths:
        root = Path(root)
        if not root.is_dir():
            continue
        vdf_candidates = [
            root / "steamapps" / "libraryfolders.vdf",
            root / "libraryfolders.vdf",
        ]
        for vdf in vdf_candidates:
            if not vdf.is_file():
                continue
            try:
                tree = parse_vdf(vdf.read_text(
                    encoding="utf-8", errors="replace"))
            except OSError:
                continue
            folders = _get_ci(tree, "libraryfolders", tree)
            if isinstance(folders, dict):
                for value in folders.values():
                    if isinstance(value, str):
                        if "/" in value or "\\" in value:
                            add(Path(value))
                    elif isinstance(value, dict):
                        path_value = _get_ci(value, "path")
                        if isinstance(path_value, str):
                            add(Path(path_value))
            break
        # A root can itself be a library folder (even without a VDF file).
        add(root)
    return libraries


def _manifest_apps(library: Path):
    steamapps = library / "steamapps"
    if not steamapps.is_dir():
        return
    try:
        manifests = sorted(steamapps.glob("appmanifest_*.acf"))
    except OSError:
        return
    for manifest in manifests:
        try:
            tree = parse_vdf(manifest.read_text(
                encoding="utf-8", errors="replace"))
        except OSError:
            continue
        state = _get_ci(tree, "AppState", tree)
        if not isinstance(state, dict):
            continue
        flags_text = _get_ci(state, "StateFlags")
        if flags_text is not None:
            try:
                if not (int(str(flags_text)) & 4):
                    continue
            except ValueError:
                pass
        installdir = _get_ci(state, "installdir")
        name = _get_ci(state, "name")
        appid = _get_ci(state, "appid")
        if not isinstance(installdir, str) or not installdir:
            continue
        if not isinstance(name, str) or not name:
            name = installdir
        try:
            appid = int(str(appid)) if appid is not None else 0
        except ValueError:
            appid = 0
        install_path = steamapps / "common" / installdir
        if not install_path.is_dir():
            continue
        yield {
            "appid": appid,
            "title": name,
            "install_dir": install_path,
            "library": library,
        }


def _excluded_exe(name: str) -> bool:
    lower = name.lower()
    if not lower.endswith(".exe"):
        return True
    return lower.startswith(_EXCLUDE_EXE_PREFIXES)


def find_executable_candidates(install_dir: Path):
    """Find likely main .exe candidates, sorted largest-first."""
    install_dir = Path(install_dir)
    candidates = []
    stack = [(install_dir, 0)]
    seen_entries = 0
    while stack and seen_entries < _MAX_SCAN_ENTRIES:
        directory, depth = stack.pop()
        try:
            entries = list(os.scandir(directory))
        except OSError:
            continue
        for entry in entries:
            seen_entries += 1
            if seen_entries >= _MAX_SCAN_ENTRIES:
                break
            try:
                is_dir = entry.is_dir(follow_symlinks=False)
                is_file = entry.is_file(follow_symlinks=False)
            except OSError:
                continue
            if is_dir:
                if depth < _MAX_DEPTH and \
                        entry.name.lower() not in _SKIP_DIRS:
                    stack.append((Path(entry.path), depth + 1))
            elif is_file and not _excluded_exe(entry.name):
                try:
                    size = entry.stat(follow_symlinks=False).st_size
                except OSError:
                    size = 0
                if size < 4096:
                    continue
                candidates.append({
                    "name": entry.name,
                    "path": Path(entry.path),
                    "size": size,
                    "depth": depth,
                })
    candidates.sort(key=lambda item: (
        -item["size"], item["depth"], item["name"].lower()))
    return candidates[:12]


def detect_anti_cheat(install_dir: Path) -> list[str]:
    """Best-effort marker scan for common anti-cheat helpers."""
    markers = []
    seen = set()
    stack = [(Path(install_dir), 0)]
    inspected = 0
    while stack and inspected < 400 and len(markers) < 3:
        directory, depth = stack.pop()
        try:
            entries = list(os.scandir(directory))
        except OSError:
            continue
        for entry in entries:
            inspected += 1
            if inspected >= 400:
                break
            lower = entry.name.lower()
            marker = None
            if "easyanticheat" in lower or lower == "start_protected_game.exe":
                marker = "EasyAntiCheat"
            elif "battleye" in lower or lower == "beservice.exe":
                marker = "BattlEye"
            elif "vanguard" in lower or lower == "vgc.exe":
                marker = "Vanguard"
            elif "gameguard" in lower or "nprotect" in lower:
                marker = "GameGuard"
            elif "denuvo" in lower:
                marker = "Denuvo"
            if marker and marker not in seen:
                seen.add(marker)
                markers.append(marker)
            try:
                if entry.is_dir(follow_symlinks=False) and depth < 1:
                    stack.append((Path(entry.path), depth + 1))
            except OSError:
                pass
    return markers


def _existing_set(existing_processes) -> set[str]:
    result = set()
    for process in existing_processes or []:
        base = str(process).replace("\\", "/").rsplit("/", 1)[-1].strip()
        if base:
            result.add(base.lower())
    return result


def discover_games(existing_processes=None, roots=None) -> list[dict]:
    """Return Steam games with a likely process executable.

    Read-only: parses manifests and stats files under installed game folders;
    it does not launch anything or edit Steam/game files.
    """
    existing = _existing_set(existing_processes)
    found = []
    seen_apps = set()
    for library in library_paths(roots):
        for app in _manifest_apps(library):
            key = (app["appid"], str(app["install_dir"]))
            if key in seen_apps:
                continue
            seen_apps.add(key)
            candidates = find_executable_candidates(app["install_dir"])
            if not candidates:
                continue
            best = candidates[0]
            anti_cheat = detect_anti_cheat(app["install_dir"])
            found.append({
                "appid": app["appid"],
                "title": app["title"],
                "process": best["name"],
                "exe_path": str(best["path"]),
                "install_dir": str(app["install_dir"]),
                "library": str(app["library"]),
                "candidates": [item["name"] for item in candidates],
                "anti_cheat": anti_cheat,
                "already_saved": best["name"].lower() in existing,
                "source": "steam",
            })
    found.sort(key=lambda item: (item["title"].lower(), item["process"].lower()))
    return found
