#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Local diagnostics/support bundle collection for openfg Control."""

import getpass
import hashlib
import json
import os
import platform
import re
import socket
import subprocess
import sys
import time
import zipfile
from dataclasses import dataclass, field
from pathlib import Path

BUNDLE_FORMAT = "openfg-support-bundle"
BUNDLE_VERSION = 1


@dataclass
class BundleFile:
    name: str
    data: bytes

    @property
    def size(self) -> int:
        return len(self.data)

    def text(self) -> str:
        return self.data.decode("utf-8", errors="replace")


@dataclass
class DiagnosticBundle:
    app_version: str
    created: float
    options: dict = field(default_factory=dict)
    files: list[BundleFile] = field(default_factory=list)
    missing: list[str] = field(default_factory=list)


def _tail_text(path: Path, max_bytes: int = 256 * 1024,
               max_lines: int = 600) -> str:
    try:
        with open(path, "rb") as handle:
            handle.seek(0, os.SEEK_END)
            size = handle.tell()
            start = max(0, size - max_bytes)
            handle.seek(start)
            raw = handle.read()
    except OSError:
        raise
    text = raw.decode("utf-8", errors="replace")
    lines = text.splitlines()
    if start > 0 and lines:
        lines = lines[1:]  # first line is likely partial after seeking
    truncated = start > 0 or len(lines) > max_lines
    if len(lines) > max_lines:
        lines = lines[-max_lines:]
    prefix = (
        f"# layer log excerpt: last {len(lines)} lines"
        + (" (truncated)" if truncated else "") + "\n"
    )
    return prefix + "\n".join(lines) + ("\n" if lines else "")


def _run_command(executable: str | None, args: list[str],
                 timeout: float = 20.0) -> str:
    if not executable:
        return "(not available: executable not found)"
    try:
        result = subprocess.run(
            [executable, *args], capture_output=True, text=True,
            timeout=timeout, errors="replace")
    except (OSError, subprocess.SubprocessError) as error:
        return f"(failed: {error})"
    output = (result.stdout or "") + (result.stderr or "")
    output = output.strip()
    if result.returncode != 0:
        return f"(exit {result.returncode})\n{output}"
    return output or "(no output)"


def _make_private_redactor(home, username, hostname):
    replacements = []
    if home:
        home_text = str(Path(home))
        replacements.append((home_text.rstrip("/") + "/", "~/"))
        replacements.append((home_text, "~"))
    replacements.sort(key=lambda item: -len(item[0]))

    user_pattern = None
    if username and len(username) >= 2:
        user_pattern = re.compile(
            r"(?<![A-Za-z0-9_.-])" + re.escape(username) +
            r"(?![A-Za-z0-9_.-])")
    host_pattern = None
    if hostname and len(hostname) >= 2:
        host_pattern = re.compile(
            r"(?<![A-Za-z0-9_.-])" + re.escape(hostname) +
            r"(?![A-Za-z0-9_.-])")

    def redact(text: str) -> str:
        for needle, replacement in replacements:
            if needle:
                text = text.replace(needle, replacement)
        if user_pattern is not None:
            text = user_pattern.sub("<user>", text)
        if host_pattern is not None:
            text = host_pattern.sub("<host>", text)
        return text

    return redact


def _make_process_redactor(replacements: list[tuple[str, str]]):
    mapping = {}
    for needle, replacement in replacements:
        if len(needle) < 2:
            continue
        mapping.setdefault(needle.lower(), replacement)
    if not mapping:
        return lambda text: text
    ordered = sorted(mapping, key=len, reverse=True)
    pattern = re.compile(
        r"(?<![A-Za-z0-9_.-])(?:"
        + "|".join(re.escape(item) for item in ordered)
        + r")(?![A-Za-z0-9_.-])",
        re.IGNORECASE)

    def redact(text: str) -> str:
        return pattern.sub(
            lambda match: mapping.get(match.group(0).lower(), match.group(0)),
            text)

    return redact


def _gather_process_names(raw_status: str | None, raw_games: str | None,
                          profile_stems: list[str]) -> list[tuple[str, str]]:
    names: list[tuple[str, str]] = []
    if raw_status:
        try:
            status = json.loads(raw_status)
            process = status.get("process")
            if isinstance(process, str) and process:
                names.append((process, "<process>"))
        except (ValueError, TypeError):
            pass
    if raw_games:
        try:
            games = json.loads(raw_games)
            items = games.get("games", []) if isinstance(games, dict) else []
            for item in items:
                if not isinstance(item, dict):
                    continue
                process = item.get("process")
                if isinstance(process, str) and process:
                    names.append((process, "<process>"))
                title = item.get("title")
                if isinstance(title, str) and title:
                    names.append((title, "<game-title>"))
        except (ValueError, TypeError):
            pass
    for stem in profile_stems:
        if stem:
            names.append((stem, "<process>"))
    # Deduplicate by normalized needle, keeping the first replacement.
    seen = set()
    unique = []
    for needle, replacement in sorted(names, key=lambda item: -len(item[0])):
        key = needle.lower()
        if key in seen:
            continue
        seen.add(key)
        unique.append((needle, replacement))
    return unique


def collect_bundle(
    *,
    app_version: str = "unknown",
    include_config: bool = True,
    include_logs: bool = True,
    include_benchmark: bool = True,
    redact_private: bool = True,
    redact_processes: bool = False,
    config_path: Path,
    profiles_dir: Path,
    games_path: Path,
    status_path: Path,
    control_path: Path,
    layer_log_path: Path,
    benchmark_dir: Path,
    overlay_info: str = "",
    cli_path: str | None = None,
    probe_path: str | None = None,
    run_commands: bool = True,
    home: Path | str | None = None,
    username: str | None = None,
    hostname: str | None = None,
    now: float | None = None,
) -> DiagnosticBundle:
    """Collect a local support bundle without uploading anything."""
    created = time.time() if now is None else float(now)
    home_path = Path.home() if home is None else Path(home)
    user_name = getpass.getuser() if username is None else username
    host_name = socket.gethostname() if hostname is None else hostname

    raw_entries: list[tuple[str, str, bool]] = []
    missing: list[str] = []

    def read_path(path: Path, label: str, logical: str,
                  tail: bool = False) -> str | None:
        try:
            text = _tail_text(path) if tail else path.read_text(
                encoding="utf-8", errors="replace")
        except OSError:
            missing.append(label)
            return None
        raw_entries.append((logical, text, False))
        return text

    status_text = read_path(status_path, "status.json", "status.json")
    read_path(control_path, "control file", "control")

    raw_games = None
    profile_stems: list[str] = []
    profile_texts: list[tuple[str, str]] = []
    if include_config:
        read_path(config_path, "config/conf.toml", "config/conf.toml")
        raw_games = read_path(games_path, "config/games.json",
                              "config/games.json")
        try:
            profile_paths = sorted(
                path for path in Path(profiles_dir).glob("*.toml")
                if path.is_file())
        except OSError:
            profile_paths = []
        if not Path(profiles_dir).is_dir():
            missing.append("config/profiles")
        for path in profile_paths:
            try:
                profile_texts.append(
                    (path.stem, path.read_text(encoding="utf-8",
                                               errors="replace")))
                profile_stems.append(path.stem)
            except OSError:
                missing.append(f"config/profiles/{path.name}")

    if include_logs:
        read_path(layer_log_path, "logs/layer.log", "logs/layer.log",
                  tail=True)

    if include_benchmark:
        latest = None
        try:
            candidates = [
                path for path in Path(benchmark_dir).glob("*.json")
                if path.is_file()
            ]
            if candidates:
                latest = max(candidates, key=lambda path: path.stat().st_mtime)
        except OSError:
            latest = None
        if latest is not None:
            read_path(latest, "benchmark/latest-summary.json",
                      "benchmark/latest-summary.json")
        else:
            missing.append("benchmark/latest-summary.json")

    if overlay_info:
        raw_entries.append(("overlay.txt", overlay_info, False))

    environment_lines = [
        f"OpenFG version: {app_version}",
        f"Generated: {time.strftime('%Y-%m-%d %H:%M:%S %Z', time.localtime(created))}",
        f"Platform: {platform.platform()}",
        f"Kernel: {platform.release()}",
        f"Machine: {platform.machine()}",
        f"Hostname: {host_name}",
        f"User: {user_name}",
        f"Python: {sys.version.split()[0]}",
        f"Session: {os.environ.get('XDG_SESSION_TYPE', 'unknown')}",
        f"Desktop: {os.environ.get('XDG_CURRENT_DESKTOP', 'unknown')}",
        f"Wayland: {os.environ.get('WAYLAND_DISPLAY', '')}",
        f"Display: {os.environ.get('DISPLAY', '')}",
        "",
        "## openfg-gpu-probe",
        _run_command(probe_path, [], timeout=25).strip() if run_commands
        else "(commands disabled)",
        "",
        "## openfg-cli validate",
        _run_command(cli_path, ["validate", str(config_path)]).strip()
        if run_commands else "(commands disabled)",
        "",
        "## openfg-cli show",
        _run_command(cli_path, ["show", str(config_path)]).strip()
        if run_commands else "(commands disabled)",
        "",
    ]
    raw_entries.insert(0, ("environment.txt",
                           "\n".join(environment_lines), False))

    process_names = _gather_process_names(
        status_text, raw_games, profile_stems)
    private_redact = _make_private_redactor(home_path, user_name, host_name)
    process_redact = _make_process_redactor(process_names)

    def redact(text: str) -> str:
        if redact_private:
            text = private_redact(text)
        if redact_processes:
            text = process_redact(text)
        return text

    entries: list[BundleFile] = []
    for name, text, _is_profile in raw_entries:
        entries.append(BundleFile(name, redact(text).encode("utf-8")))
    if include_config:
        for index, (stem, text) in enumerate(profile_texts, start=1):
            name = (f"config/profiles/profile-{index:02d}.toml"
                    if redact_processes
                    else f"config/profiles/{stem}.toml")
            entries.append(BundleFile(name, redact(text).encode("utf-8")))

    options = {
        "include_config": bool(include_config),
        "include_logs": bool(include_logs),
        "include_benchmark": bool(include_benchmark),
        "redact_private": bool(redact_private),
        "redact_processes": bool(redact_processes),
    }
    created_text = time.strftime("%Y-%m-%d %H:%M:%S %Z",
                                 time.localtime(created))
    readme = [
        "OpenFG support bundle",
        "======================",
        "",
        f"Created: {created_text}",
        f"OpenFG version: {app_version}",
        "",
        "This archive was generated locally by OpenFG Control. It was not",
        "uploaded anywhere; review the files before sharing it in an issue",
        "or support thread.",
        "",
        "Included options:",
        f"- config/profiles: {'yes' if include_config else 'no'}",
        f"- recent layer log: {'yes' if include_logs else 'no'}",
        f"- latest benchmark summary: {'yes' if include_benchmark else 'no'}",
        f"- redact home paths/usernames: {'yes' if redact_private else 'no'}",
        f"- redact game/process names: {'yes' if redact_processes else 'no'}",
        "",
        "No game captures, screenshots, videos, saves, raw benchmark CSV or",
        "input events are included. Missing optional files are listed in",
        "manifest.json.",
        "",
        "Files:",
    ]
    for entry in entries:
        readme.append(f"- {entry.name} ({entry.size} bytes)")
    readme_bytes = ("\n".join(readme) + "\n").encode("utf-8")
    entries.insert(0, BundleFile("README.txt", readme_bytes))

    manifest_files = []
    for entry in entries:
        manifest_files.append({
            "path": entry.name,
            "size": entry.size,
            "sha256": hashlib.sha256(entry.data).hexdigest(),
        })
    manifest = {
        "format": BUNDLE_FORMAT,
        "version": BUNDLE_VERSION,
        "created": created_text,
        "created_unix": created,
        "app_version": app_version,
        "options": options,
        "missing": sorted(set(missing)),
        "files": manifest_files,
    }
    entries.append(BundleFile(
        "manifest.json",
        (json.dumps(manifest, indent=2) + "\n").encode("utf-8")))
    return DiagnosticBundle(
        app_version=app_version,
        created=created,
        options=options,
        files=entries,
        missing=sorted(set(missing)))


def default_bundle_path(support_dir: Path, now: float | None = None) -> Path:
    directory = Path(support_dir)
    stamp = time.strftime("%Y%m%d-%H%M%S",
                          time.localtime(time.time() if now is None else now))
    candidate = directory / f"openfg-support-{stamp}.zip"
    counter = 1
    while candidate.exists():
        candidate = directory / f"openfg-support-{stamp}-{counter}.zip"
        counter += 1
    return candidate


def write_bundle(bundle: DiagnosticBundle, path: Path | str) -> Path:
    target = Path(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    temporary = target.with_name(target.name + f".tmp.{os.getpid()}")
    try:
        with zipfile.ZipFile(temporary, "w",
                             compression=zipfile.ZIP_DEFLATED) as archive:
            for entry in bundle.files:
                archive.writestr(entry.name, entry.data)
        os.replace(temporary, target)
    except Exception:
        try:
            temporary.unlink()
        except OSError:
            pass
        raise
    return target
