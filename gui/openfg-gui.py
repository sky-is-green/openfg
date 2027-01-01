#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""openfg control panel.

Edits ~/.config/openfg/conf.toml and can call openfg-cli to validate it. The
layer reads the file once per process, so changes apply to applications
started afterwards.
"""

import json
import os
import re
import shlex
import shutil
import socket
import subprocess
import sys
import tempfile
import textwrap
import time
from pathlib import Path

from PySide6 import QtCore, QtGui, QtWidgets

import openfg_diagnostics
import openfg_games
import openfg_profiles
import openfg_steam
from openfg_config import (
    default_config,
    load_config,
    save_config,
    save_config_to,
)
from openfg_scaler import (
    build_gamescope_args,
    build_scaler_args,
    effective_scaler_filter,
    gamescope_backend_status,
    gamescope_launch_env,
    gamescope_wrapper_path,
    parse_crop,
    parse_size,
    resolve_scaler_backend,
    run_scaler_check,
    scaler_model_details,
    scaler_path,
)
from openfg_shared import (
    build_overlay_preview,
    config_path,
    config_stamp,
    control_path as shared_control_path,
    discover_model_packages,
    discover_plugins,
    gui_socket_path,
    import_model_package,
    import_plugin,
    inspect_model_package,
    launch_terminal,
    list_overlay_themes,
    models_dir,
    parse_theme_file,
    plugins_dir,
    profiles_dir,
    read_status,
    send_gui_command,
    state_dir,
    status_is_stale,
    status_path as shared_status_path,
    theme_path,
    themes_dir,
    toggle_osd,
    update_control,
)

APP_NAME = "OpenFG Control"
VERSION = "0.2.0"

OVERLAY_ITEMS = (
    ("fps", "FPS summary",
     "Real + generated + total presented FPS, or one line per detail level"),
    ("real_fps", "Real FPS", "Application/real frame rate"),
    ("gen_fps", "Generated FPS", "Inserted/interpolated frame rate"),
    ("frametime", "Frame time", "Real frame interval in milliseconds"),
    ("p50", "p50 frame time", "Rolling median real frame time"),
    ("p95", "p95 frame time", "Rolling 95th-percentile real frame time"),
    ("p99", "p99 frame time", "Rolling 99th-percentile real frame time"),
    ("jitter", "Frame jitter", "Rolling frame-interval jitter in ms"),
    ("ratio", "Effective ratio",
     "Presented/app rate ratio and generated percentage"),
    ("low1", "1% low", "Rolling 1% low FPS"),
    ("low01", "0.1% low", "Rolling 0.1% low FPS"),
    ("mode", "Mode", "Multiplier, generator, quality, pacing and video-safe"),
    ("state", "State", "Generating, running/idle or paused"),
    ("fill", "Fill target", "Fill target FPS (or off)"),
    ("gate", "Activation gate", "Start-below and max-presented gate values"),
    ("overhead", "Layer overhead", "Layer present-path overhead in ms"),
    ("graph", "Frametime graph", "Recent frame-time line graph below the text"),
)

GENERATOR_BUILTINS = (
    ("ffx", "FidelityFX optical flow (default, fast)"),
    ("flow", "OpenFG optical flow (alternative; slower)"),
    ("blend", "Linear blend (testing baseline)"),
    ("hold", "Hold current frame (testing)"),
    ("off", "Off / timing only"),
)


def generator_items() -> list[tuple[str, str]]:
    items = [(label, value) for value, label in GENERATOR_BUILTINS]
    for plugin in discover_plugins("generator"):
        items.append((
            f"Plugin: {plugin['name']} ({plugin['id']})",
            "plugin:" + plugin["id"],
        ))
    return items


def find_plugin(kind: str, plugin_id: str):
    for plugin in discover_plugins(kind):
        if plugin["id"] == plugin_id:
            return plugin
    return None


def populate_generator_combo(combo: QtWidgets.QComboBox, selected: str) -> None:
    combo.blockSignals(True)
    combo.clear()
    for label, value in generator_items():
        combo.addItem(label, value)
    index = combo.findData(selected)
    if index < 0 and selected:
        combo.addItem(f"{selected} (not installed)", selected)
        index = combo.count() - 1
    combo.setCurrentIndex(index if index >= 0 else 0)
    combo.blockSignals(False)


OVERLAY_POSITIONS = (
    ("top-left", "Top left"),
    ("top-center", "Top center"),
    ("top-right", "Top right"),
    ("middle-left", "Middle left"),
    ("middle-center", "Center"),
    ("middle-right", "Middle right"),
    ("bottom-left", "Bottom left"),
    ("bottom-center", "Bottom center"),
    ("bottom-right", "Bottom right"),
)

APP_STYLE = """
QWidget {
    background-color: #12161b;
    color: #e6e8eb;
    font-size: 13px;
}
QMainWindow { background-color: #12161b; }
QFrame#footer { background-color: #0e1217; border-top: 1px solid #2b333d; }
QFrame#sidebar { background-color: #0e1217; border-right: 1px solid #2b333d; }
QScrollArea { border: none; background: transparent; }
QScrollArea > QWidget > QWidget { background: #12161b; }
QStackedWidget { background: #12161b; }
QListWidget {
    background-color: #0e1217;
    border: 1px solid #2b333d;
    border-radius: 5px;
    color: #e6e8eb;
    outline: 0;
}
QListWidget::item { padding: 5px 6px; border-radius: 4px; }
QListWidget::item:selected { background-color: #1d2630; color: #f2f4f7; }
QListWidget#nav { background: transparent; border: none; padding: 0; }
QListWidget#nav::item {
    padding: 9px 10px;
    margin: 1px 0;
    border-radius: 6px;
    color: #aab3bf;
}
QListWidget#nav::item:hover { background: #1a1f26; color: #e6e8eb; }
QListWidget#nav::item:selected {
    background: #1d2630;
    color: #f2f4f7;
    border: 1px solid #2e4359;
}
QGroupBox {
    background: transparent;
    border: none;
    margin-top: 9px;
    padding: 16px 12px 12px 12px;
    font-weight: 600;
}
QLabel { background: transparent; }
QCheckBox { background: transparent; spacing: 8px; }
QCheckBox::indicator {
    width: 16px; height: 16px;
    border: 1px solid #3a4350; border-radius: 4px;
    background: #0e1217;
}
QCheckBox::indicator:checked {
    background: #2ea043; border-color: #3fb950;
    image: url("__CHECK__");
}
QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox, QPlainTextEdit {
    background-color: #0e1217;
    border: 1px solid #2b333d;
    border-radius: 5px;
    padding: 5px 7px;
    selection-background-color: #2ea043;
    selection-color: #ffffff;
}
QSpinBox, QDoubleSpinBox { padding-right: 28px; }
QSpinBox::up-button, QDoubleSpinBox::up-button {
    subcontrol-origin: border;
    subcontrol-position: top right;
    width: 22px;
    border-left: 1px solid #2b333d;
    border-bottom: 1px solid #2b333d;
    border-top-right-radius: 5px;
    background: #161b22;
}
QSpinBox::down-button, QDoubleSpinBox::down-button {
    subcontrol-origin: border;
    subcontrol-position: bottom right;
    width: 22px;
    border-left: 1px solid #2b333d;
    border-top: 1px solid #2b333d;
    border-bottom-right-radius: 5px;
    background: #161b22;
}
QSpinBox::up-button:hover, QSpinBox::down-button:hover,
QDoubleSpinBox::up-button:hover, QDoubleSpinBox::down-button:hover {
    background: #232a33;
}
QSpinBox::up-arrow, QDoubleSpinBox::up-arrow {
    image: url("__UP__");
    width: 9px;
    height: 6px;
}
QSpinBox::down-arrow, QDoubleSpinBox::down-arrow {
    image: url("__DOWN__");
    width: 9px;
    height: 6px;
}
QLineEdit:focus, QComboBox:focus, QSpinBox:focus, QDoubleSpinBox:focus,
QPlainTextEdit:focus {
    border-color: #3fb950;
}
QLineEdit:disabled, QComboBox:disabled, QSpinBox:disabled,
QDoubleSpinBox:disabled, QPlainTextEdit:disabled {
    color: #6b7280;
    background-color: #151a20;
}
QComboBox::drop-down {
    subcontrol-origin: padding;
    subcontrol-position: center right;
    width: 26px;
    border: none;
}
QComboBox::down-arrow {
    image: url("__ARROW__");
    width: 14px;
    height: 9px;
}
QComboBox QAbstractItemView {
    background: #161b22;
    border: 1px solid #2b333d;
    selection-background-color: #2ea043;
    selection-color: #ffffff;
}
QPushButton {
    background-color: #232a33;
    border: 1px solid #323b47;
    border-radius: 5px;
    padding: 7px 12px;
}
QPushButton:hover { background-color: #2b3440; }
QPushButton:pressed { background-color: #1d242c; }
QPushButton:default { background-color: #2f7d4f; border-color: #3fb950; }
QPushButton:default:hover { background-color: #37945c; }
QToolTip {
    background-color: #1a1f26;
    color: #e6e8eb;
    border: 1px solid #3a4350;
    padding: 6px 8px;
}
QScrollBar:vertical { background: transparent; width: 10px; margin: 2px; }
QScrollBar::handle:vertical {
    background: #2b333d; border-radius: 5px; min-height: 30px;
}
QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }
"""


def app_style() -> str:
    assets = Path(__file__).resolve().parent
    return (APP_STYLE
            .replace("__ARROW__", (assets / "chevron-down.svg").as_posix())
            .replace("__UP__", (assets / "chevron-up.svg").as_posix())
            .replace("__DOWN__", (assets / "chevron-down.svg").as_posix())
            .replace("__CHECK__", (assets / "check.svg").as_posix()))


def short_path(path: Path) -> str:
    try:
        return "~/" + str(path.relative_to(Path.home()))
    except ValueError:
        return str(path)


def wrap_tooltip(text: str, width: int = 48) -> str:
    return textwrap.fill(" ".join(text.split()), width)


def repo_root() -> Path:
    return Path(__file__).resolve().parent.parent


def cli_path():
    candidates = [
        os.environ.get("OPENFG_CLI"),
        str(repo_root() / "build" / "openfg-cli"),
        str(Path.home() / ".local" / "bin" / "openfg-cli"),
        shutil.which("openfg-cli"),
    ]
    for candidate in candidates:
        if candidate and Path(candidate).is_file():
            return str(candidate)
    return None


def probe_path():
    candidates = [
        os.environ.get("OPENFG_PROBE"),
        str(repo_root() / "build" / "openfg-gpu-probe"),
        str(Path.home() / ".local" / "bin" / "openfg-gpu-probe"),
        shutil.which("openfg-gpu-probe"),
    ]
    for candidate in candidates:
        if candidate and Path(candidate).is_file():
            return str(candidate)
    return None


def vendor_name(vendor_id: str) -> str:
    names = {
        "1002": "AMD",
        "10de": "NVIDIA",
        "8086": "Intel",
        "13b5": "ARM",
        "5143": "Qualcomm",
        "106b": "Apple",
    }
    return names.get(vendor_id.lower(), f"0x{vendor_id}")


def connected_pci() -> set[str]:
    result = set()
    for card in Path("/sys/class/drm").glob("card[0-9]*"):
        device = card / "device"
        if not device.exists():
            continue
        try:
            pci = os.path.basename(os.readlink(device))
        except OSError:
            continue
        for status in card.glob("card*-*/status"):
            try:
                if status.read_text().strip() == "connected":
                    result.add(pci)
                    break
            except OSError:
                pass
    return result


def enumerate_gpus() -> list[dict]:
    """Parse Mesa's selectable-device list for name and PCI bus info."""
    try:
        proc = subprocess.run(
            ["vulkaninfo", "--summary"],
            capture_output=True,
            text=True,
            timeout=25,
            env={**os.environ, "MESA_VK_DEVICE_SELECT": "list"},
        )
        text = (proc.stdout or "") + "\n" + (proc.stderr or "")
    except Exception:
        return []

    displays = connected_pci()
    pattern = re.compile(
        r'GPU\s+(\d+):\s+([0-9a-fA-F]{4}:[0-9a-fA-F]{4})\s+"([^"]*)"\s+'
        r'(\S+)\s+GPU\s+([0-9a-fA-F:.]+)'
    )
    gpus = []
    for match in pattern.finditer(text):
        vendor_device = match.group(2)
        pci = match.group(5)
        gpus.append({
            "index": int(match.group(1)),
            "name": match.group(3),
            "vendor": vendor_name(vendor_device.split(":")[0]),
            "vendor_device": vendor_device,
            "pci": pci,
            "display": pci in displays,
        })
    if gpus:
        return gpus
    return enumerate_gpus_from_probe()


def enumerate_gpus_from_probe() -> list[dict]:
    """Fallback for systems without vulkaninfo."""
    probe = probe_path()
    if not probe:
        return []
    try:
        proc = subprocess.run(
            [probe], capture_output=True, text=True, timeout=60)
    except Exception:
        return []
    text = (proc.stdout or "") + "\n" + (proc.stderr or "")
    displays = connected_pci()
    gpus = []
    for block in re.split(r'^GPU\s+\d+\s*$', text, flags=re.MULTILINE):
        name = re.search(r'^\s*name\s+:\s*(.+?)\s*$', block, re.MULTILINE)
        pci = re.search(r'^\s*pci\s+:\s*([0-9a-fA-F:.]+)\s*$', block, re.MULTILINE)
        vendor_device = re.search(
            r'^\s*vendor:device\s+:\s*([0-9a-fA-F]{4}:[0-9a-fA-F]{4})',
            block, re.MULTILINE)
        if not (name and vendor_device):
            continue
        pci_text = pci.group(1) if pci else ""
        gpus.append({
            "index": len(gpus),
            "name": name.group(1),
            "vendor": vendor_name(vendor_device.group(1).split(":")[0]),
            "vendor_device": vendor_device.group(1),
            "pci": pci_text,
            "display": pci_text in displays,
        })
    return gpus

def gpu_label(gpu: dict) -> str:
    role = "display" if gpu["display"] else "no display"
    pci = gpu["pci"] or "no PCI info"
    return f'[{gpu["vendor"]}] {gpu["name"]}  ·  {pci}  ({role})'


def run_cli_validate(path: Path | None = None) -> tuple[bool, str]:
    cli = cli_path()
    if not cli:
        return True, "openfg-cli not found; saved without validation"
    proc = subprocess.run(
        [cli, "validate", str(path or config_path())],
        capture_output=True,
        text=True,
    )
    message = ((proc.stdout or "") + (proc.stderr or "")).strip()
    return proc.returncode == 0, message or f"exit code {proc.returncode}"


def hint(text: str) -> QtWidgets.QLabel:
    label = QtWidgets.QLabel(text)
    label.setWordWrap(True)
    label.setStyleSheet("color:#9aa0a6; font-size:11px;")
    return label


class WheelGuard(QtCore.QObject):
    """Ignore scroll-wheel changes on combo/spin/slider widgets without focus."""

    def eventFilter(self, obj, event):
        if event.type() == QtCore.QEvent.Wheel and isinstance(
                obj, (QtWidgets.QComboBox, QtWidgets.QAbstractSpinBox,
                      QtWidgets.QSlider)):
            if not obj.hasFocus():
                event.ignore()
                return True
        return False


def _set_combo_data(combo: QtWidgets.QComboBox, value) -> None:
    index = combo.findData(value)
    combo.setCurrentIndex(index if index >= 0 else 0)


class FillTargetRow(QtWidgets.QWidget):
    """Off / automatic display refresh / custom presented-rate fill target."""

    changed = QtCore.Signal()

    def __init__(self, value=0, parent=None):
        super().__init__(parent)
        self._loading = True
        layout = QtWidgets.QHBoxLayout(self)
        layout.setContentsMargins(0, 0, 0, 0)
        layout.setSpacing(6)
        self.mode = QtWidgets.QComboBox()
        self.mode.addItem("Off", 0)
        self.mode.addItem("Auto (detected display refresh)", -1)
        self.mode.addItem("Custom", 1)
        self.mode.setToolTip(
            "Off disables fractional fill. Auto targets the detected display "
            "refresh (up to the multiplier); Custom uses the presented rate "
            "beside it. The multiplier still bounds generated frames per real "
            "frame."
        )
        self.spin = QtWidgets.QSpinBox()
        self.spin.setRange(1, 1000)
        self.spin.setSingleStep(5)
        self.spin.setSuffix(" presented fps")
        screen = QtWidgets.QApplication.primaryScreen()
        refresh = screen.refreshRate() if screen else 0.0
        default = round(refresh) if 20 <= refresh <= 1000 else 165
        self.spin.setValue(default)
        layout.addWidget(self.mode, 1)
        layout.addWidget(self.spin)
        self.mode.currentIndexChanged.connect(self._mode_changed)
        self.spin.valueChanged.connect(self._spin_changed)
        self.setValue(value)
        self._loading = False
        self._sync_visible()

    def _sync_visible(self):
        self.spin.setVisible(self.mode.currentData() == 1)

    def _mode_changed(self):
        self._sync_visible()
        if not self._loading:
            self.changed.emit()

    def _spin_changed(self):
        if not self._loading:
            self.changed.emit()

    def value(self) -> int:
        mode = int(self.mode.currentData())
        return int(self.spin.value()) if mode == 1 else mode

    def setValue(self, value) -> None:
        previous = self._loading
        before = self.value()
        self._loading = True
        try:
            value = int(value)
            if value < 0:
                self.mode.setCurrentIndex(
                    max(0, self.mode.findData(-1)))
            elif value > 0:
                self.mode.setCurrentIndex(
                    max(0, self.mode.findData(1)))
                self.spin.setValue(min(1000, max(1, value)))
            else:
                self.mode.setCurrentIndex(
                    max(0, self.mode.findData(0)))
        finally:
            self._loading = previous
        self._sync_visible()
        if not previous and self.value() != before:
            self.changed.emit()


OVERLAY_PIXEL_GLYPHS = {
    '0': (14, 17, 19, 21, 25, 17, 14),
    '1': (4, 12, 4, 4, 4, 4, 14),
    '2': (14, 17, 1, 2, 4, 8, 31),
    '3': (31, 2, 4, 2, 1, 17, 14),
    '4': (2, 6, 10, 18, 31, 2, 2),
    '5': (31, 16, 30, 1, 1, 17, 14),
    '6': (6, 8, 16, 30, 17, 17, 14),
    '7': (31, 1, 2, 4, 8, 8, 8),
    '8': (14, 17, 17, 14, 17, 17, 14),
    '9': (14, 17, 17, 15, 1, 2, 12),
    '+': (0, 4, 4, 31, 4, 4, 0),
    '=': (0, 0, 31, 0, 31, 0, 0),
    'A': (14, 17, 17, 31, 17, 17, 17),
    'B': (30, 17, 17, 30, 17, 17, 30),
    'C': (14, 17, 16, 16, 16, 17, 14),
    'D': (30, 17, 17, 17, 17, 17, 30),
    'E': (31, 16, 16, 30, 16, 16, 31),
    'H': (17, 17, 17, 31, 17, 17, 17),
    'I': (14, 4, 4, 4, 4, 4, 14),
    'J': (7, 2, 2, 2, 2, 18, 12),
    'K': (17, 18, 20, 24, 20, 18, 17),
    'L': (16, 16, 16, 16, 16, 16, 31),
    'M': (17, 27, 21, 21, 17, 17, 17),
    'N': (17, 25, 21, 19, 17, 17, 17),
    'P': (30, 17, 17, 30, 16, 16, 16),
    'Q': (14, 17, 17, 17, 21, 18, 13),
    'R': (30, 17, 17, 30, 20, 18, 17),
    'S': (15, 16, 16, 14, 1, 1, 30),
    'T': (31, 4, 4, 4, 4, 4, 4),
    'U': (17, 17, 17, 17, 17, 17, 14),
    'V': (17, 17, 17, 17, 17, 10, 4),
    'W': (17, 17, 17, 21, 21, 21, 10),
    'X': (17, 17, 10, 4, 10, 17, 17),
    'Y': (17, 17, 10, 4, 4, 4, 4),
    'Z': (31, 1, 2, 4, 8, 16, 31),
    'O': (14, 17, 17, 17, 17, 17, 14),
    'F': (31, 16, 16, 30, 16, 16, 16),
    'G': (14, 17, 16, 23, 17, 17, 15),
    'a': (0, 0, 14, 1, 15, 17, 15),
    'b': (16, 16, 30, 17, 17, 17, 30),
    'c': (0, 0, 14, 16, 16, 16, 14),
    'd': (1, 1, 13, 19, 17, 19, 13),
    'e': (0, 0, 14, 17, 31, 16, 14),
    'f': (6, 9, 8, 28, 8, 8, 8),
    'g': (0, 0, 15, 17, 15, 1, 14),
    'h': (16, 16, 22, 25, 17, 17, 17),
    'i': (4, 0, 12, 4, 4, 4, 14),
    'j': (2, 0, 6, 2, 2, 18, 12),
    'k': (16, 16, 18, 20, 24, 20, 18),
    'l': (12, 4, 4, 4, 4, 4, 14),
    'm': (0, 0, 26, 21, 21, 21, 21),
    'n': (0, 0, 22, 25, 17, 17, 17),
    'o': (0, 0, 14, 17, 17, 17, 14),
    'p': (0, 0, 30, 17, 30, 16, 16),
    'q': (0, 0, 15, 17, 15, 1, 1),
    'r': (0, 0, 22, 25, 16, 16, 16),
    's': (0, 0, 15, 16, 14, 1, 30),
    't': (8, 8, 28, 8, 8, 9, 6),
    'u': (0, 0, 17, 17, 17, 19, 13),
    'v': (0, 0, 17, 17, 17, 10, 4),
    'w': (0, 0, 17, 17, 21, 21, 10),
    'x': (0, 0, 17, 10, 4, 10, 17),
    'y': (0, 0, 17, 17, 15, 1, 14),
    'z': (0, 0, 31, 2, 4, 8, 31),
    '.': (0, 0, 0, 0, 0, 6, 6),
    ':': (0, 6, 6, 0, 6, 6, 0),
    '-': (0, 0, 0, 31, 0, 0, 0),
    '/': (1, 1, 2, 4, 8, 16, 16),
    '(': (2, 4, 8, 8, 8, 4, 2),
    ')': (8, 4, 2, 2, 2, 4, 8),
    '%': (24, 25, 2, 4, 8, 19, 3),
    '|': (4, 4, 4, 4, 4, 4, 4),
}

OVERLAY_COMPACT_GLYPHS = {
    'A': (2, 5, 7, 5, 5), 'B': (6, 5, 6, 5, 6),
    'C': (3, 4, 4, 4, 3), 'D': (6, 5, 5, 5, 6),
    'E': (7, 4, 6, 4, 7), 'F': (7, 4, 6, 4, 4),
    'G': (3, 4, 5, 5, 3), 'H': (5, 5, 7, 5, 5),
    'I': (7, 2, 2, 2, 7), 'J': (1, 1, 1, 5, 2),
    'K': (5, 5, 6, 5, 5), 'L': (4, 4, 4, 4, 7),
    'M': (5, 7, 7, 5, 5), 'N': (5, 7, 5, 5, 5),
    'O': (2, 5, 5, 5, 2), 'P': (6, 5, 6, 4, 4),
    'Q': (2, 5, 5, 6, 3), 'R': (6, 5, 6, 5, 5),
    'S': (3, 4, 2, 1, 6), 'T': (7, 2, 2, 2, 2),
    'U': (5, 5, 5, 5, 7), 'V': (5, 5, 5, 5, 2),
    'W': (5, 5, 7, 7, 5), 'X': (5, 5, 2, 5, 5),
    'Y': (5, 5, 2, 2, 2), 'Z': (7, 1, 2, 4, 7),
    '0': (7, 5, 5, 5, 7), '1': (2, 6, 2, 2, 7),
    '2': (7, 1, 7, 4, 7), '3': (7, 1, 3, 1, 7),
    '4': (5, 5, 7, 1, 1), '5': (7, 4, 7, 1, 7),
    '6': (7, 4, 7, 5, 7), '7': (7, 1, 2, 2, 2),
    '8': (7, 5, 7, 5, 7), '9': (7, 5, 7, 1, 7),
    '.': (0, 0, 0, 0, 2), ':': (0, 2, 0, 2, 0),
    '+': (0, 2, 7, 2, 0), '-': (0, 0, 7, 0, 0),
    '=': (0, 7, 0, 7, 0), '/': (1, 1, 2, 4, 4),
    '(': (1, 2, 2, 2, 1), ')': (4, 2, 2, 2, 4),
    '%': (5, 1, 2, 4, 5), '|': (2, 2, 2, 2, 2),
}


class GroupBox(QtWidgets.QGroupBox):
    """Group box with the title embedded in the top border, TUI-style."""

    def paintEvent(self, _event) -> None:
        painter = QtGui.QPainter(self)
        painter.setRenderHint(QtGui.QPainter.Antialiasing, True)
        metrics = self.fontMetrics()
        top = max(9.0, metrics.height() / 2.0)
        rect = QtCore.QRectF(
            0.5, top + 0.5, max(1.0, self.width() - 1.0),
            max(1.0, self.height() - top - 1.0))
        panel = QtGui.QColor("#1a1f26")
        border = QtGui.QColor("#2b333d")
        path = QtGui.QPainterPath()
        path.addRoundedRect(rect, 8.0, 8.0)
        painter.fillPath(path, panel)
        pen = QtGui.QPen(border)
        pen.setWidthF(1.0)
        painter.setPen(pen)
        painter.setBrush(QtCore.Qt.NoBrush)
        painter.drawPath(path)

        title = self.title()
        if title:
            height = metrics.height()
            width = metrics.horizontalAdvance(title)
            x = 18.0
            y = top - height / 2.0
            gap = 6.0
            # Open a gap in the top border around the title. The top half of
            # the text sits over the page background and the bottom half over
            # the panel, so there is no boxed background around the title.
            painter.fillRect(
                QtCore.QRectF(x - gap, y, width + 2.0 * gap, height / 2.0),
                QtGui.QColor("#12161b"))
            painter.fillRect(
                QtCore.QRectF(x - gap, top, width + 2.0 * gap, height / 2.0),
                panel)
            painter.setPen(QtGui.QColor("#aab3bf"))
            painter.drawText(
                QtCore.QRectF(x, y, width + 2.0, height),
                QtCore.Qt.AlignVCenter | QtCore.Qt.AlignLeft, title)
        painter.end()


class OverlayPreview(QtWidgets.QWidget):
    """Mock game frame painting the selected overlay layout live."""

    def __init__(self, parent=None, minimum_height: int = 220):
        super().__init__(parent)
        self.model = None
        self.setMinimumHeight(minimum_height)
        self.setSizePolicy(QtWidgets.QSizePolicy.Expanding,
                           QtWidgets.QSizePolicy.Fixed)
        self.setToolTip(
            "Live preview of the overlay: position, margin, opacity, scale, "
            "font, detail, items, single-line mode, theme colors and graph.")

    def set_model(self, model: dict) -> None:
        self.model = model
        self.update()

    @staticmethod
    def _color(rgba, opacity: float) -> QtGui.QColor:
        alpha = int(round(rgba[3] * opacity))
        return QtGui.QColor(rgba[0], rgba[1], rgba[2],
                            max(0, min(255, alpha)))

    def paintEvent(self, _event) -> None:
        painter = QtGui.QPainter(self)
        painter.setRenderHint(QtGui.QPainter.Antialiasing, False)
        rect = self.rect()
        width = max(1, rect.width())
        height = max(1, rect.height())
        gradient = QtGui.QLinearGradient(0, 0, width, height)
        gradient.setColorAt(0.0, QtGui.QColor("#203040"))
        gradient.setColorAt(0.55, QtGui.QColor("#141d27"))
        gradient.setColorAt(1.0, QtGui.QColor("#0a0f14"))
        painter.fillRect(rect, gradient)
        # A simple high-contrast scene helps check opacity and panel contrast.
        painter.setPen(QtCore.Qt.NoPen)
        painter.setBrush(QtGui.QColor(255, 255, 255, 14))
        painter.drawEllipse(QtCore.QRectF(width * 0.08, height * 0.12,
                                          height * 0.55, height * 0.55))
        painter.setBrush(QtGui.QColor(120, 190, 255, 26))
        scene = QtGui.QPolygonF([
            QtCore.QPointF(0, height),
            QtCore.QPointF(0, height * 0.72),
            QtCore.QPointF(width * 0.28, height * 0.48),
            QtCore.QPointF(width * 0.52, height * 0.70),
            QtCore.QPointF(width * 0.78, height * 0.42),
            QtCore.QPointF(width, height * 0.68),
            QtCore.QPointF(width, height),
        ])
        painter.drawPolygon(scene)
        painter.setBrush(QtGui.QColor(0, 0, 0, 55))
        painter.drawRect(0, int(height * 0.86), width, height)
        painter.setPen(QtGui.QColor(255, 255, 255, 48))
        font = QtGui.QFont(self.font())
        font.setPointSize(9)
        painter.setFont(font)
        painter.drawText(10, 18, "Game frame preview")

        model = self.model
        if not model:
            painter.end()
            return
        lines = model["text"].split("\n") if model["text"] else []
        if not lines and not model["graph"]:
            painter.setPen(QtGui.QColor(230, 235, 240))
            painter.drawText(rect, QtCore.Qt.AlignCenter,
                             "No overlay items selected")
            painter.end()
            return

        scale = model["size"] or 2
        compact = model["font"] == "compact"
        glyph_width, glyph_height = (3, 5) if compact else (5, 7)
        columns = max((len(line) for line in lines), default=0)
        advance = (glyph_width + 1) * scale
        line_step = (glyph_height + 1) * scale
        text_inner_width = (
            (columns * (glyph_width + 1) - 1) * scale
            if columns > 0 else 0)
        text_inner_height = (
            (len(lines) * glyph_height + (len(lines) - 1)) * scale
            if lines else 0)
        graph = bool(model["graph"])
        graph_height = 12 * scale if graph else 0
        graph_width = max(text_inner_width, 60 * scale) if graph else 0
        inner_width = max(text_inner_width, graph_width)
        gap = 2 * scale if graph and text_inner_height > 0 else 0
        padding = 2 * scale
        panel_width = inner_width + 2 * padding
        panel_height = 2 * padding + text_inner_height + gap + graph_height
        if panel_width <= 0 or panel_height <= 0:
            painter.end()
            return

        # Shrink the panel uniformly when all items (or a long single line)
        # exceed the preview bounds, so the whole layout remains visible
        # instead of being clipped by the widget edge.
        fit = 1.0
        max_width = max(1.0, width - 8.0)
        max_height = max(1.0, height - 8.0)
        if panel_width > max_width:
            fit = min(fit, max_width / panel_width)
        if panel_height > max_height:
            fit = min(fit, max_height / panel_height)
        fit = max(0.01, fit)
        logical_width = max(1, int(width / fit))
        logical_height = max(1, int(height / fit))

        auto_margin = glyph_height * scale
        margin = model["margin"] if model["margin"] > 0 else auto_margin
        margin_x = min(margin, max(0, (logical_width - panel_width) // 2))
        margin_y = min(margin, max(0, (logical_height - panel_height) // 2))
        position = model["position"]
        x = margin_x
        y = margin_y
        if "center" in position:
            x = max(0, (logical_width - panel_width) // 2)
            if "middle" in position:
                y = max(0, (logical_height - panel_height) // 2)
            elif "bottom" in position:
                y = max(0, logical_height - panel_height - margin_y)
        else:
            if "right" in position:
                x = max(0, logical_width - panel_width - margin_x)
            if "middle" in position:
                y = max(0, (logical_height - panel_height) // 2)
            elif "bottom" in position:
                y = max(0, logical_height - panel_height - margin_y)

        opacity = model["opacity"] / 100.0
        theme = model["theme"]
        background = self._color(theme["background"], opacity)
        text_color = self._color(theme["text"], opacity)
        graph_color = self._color(theme["graph"], opacity)
        painter.save()
        painter.scale(fit, fit)
        painter.setPen(QtCore.Qt.NoPen)
        painter.setBrush(background)
        painter.drawRect(x, y, panel_width, panel_height)

        glyphs = (OVERLAY_COMPACT_GLYPHS if compact
                  else OVERLAY_PIXEL_GLYPHS)
        painter.setBrush(text_color)
        for line_index, line in enumerate(lines):
            for index, character in enumerate(line):
                if character == " ":
                    continue
                key = character.upper() if compact else character
                rows = glyphs.get(key)
                if rows is None:
                    continue
                origin_x = x + padding + index * advance
                origin_y = y + padding + line_index * line_step
                for row_index, bits in enumerate(rows):
                    for col in range(glyph_width):
                        if not (bits >> (glyph_width - 1 - col)) & 1:
                            continue
                        painter.drawRect(
                            origin_x + col * scale,
                            origin_y + row_index * scale,
                            scale, scale)
        if graph:
            graph_top = y + padding + text_inner_height + gap
            graph_columns = max(1, graph_width // scale)
            rows_count = 12
            history = model.get("history") or []
            sample_count = min(len(history), graph_columns)
            if sample_count > 0:
                first = len(history) - sample_count
                visible = history[first:]
                min_ms = min(visible)
                max_ms = max(visible)
                value_range = max_ms - min_ms
                first_column = graph_columns - sample_count
                pen = QtGui.QPen(graph_color)
                pen.setWidth(max(1, scale // 2))
                painter.setPen(pen)
                previous = None
                for index, value in enumerate(visible):
                    norm = ((value - min_ms) / value_range
                            if value_range > 0.001 else 0.0)
                    norm = max(0.0, min(1.0, norm))
                    row = int(round(norm * (rows_count - 1)))
                    point_x = (x + padding +
                               (first_column + index) * scale + scale // 2)
                    point_y = (graph_top +
                               (rows_count - 1 - row) * scale + scale // 2)
                    point = QtCore.QPoint(point_x, point_y)
                    if previous is None:
                        painter.drawPoint(point)
                    else:
                        painter.drawLine(previous, point)
                    previous = point
        painter.restore()
        painter.end()


class ProfileOverlayFields(QtWidgets.QWidget):
    """Compact overlay layout/theme editor embedded in the profile dialog."""

    def __init__(self, config: dict, parent=None):
        super().__init__(parent)
        layout = QtWidgets.QVBoxLayout(self)
        layout.setContentsMargins(0, 0, 0, 0)
        layout.setSpacing(6)
        form = QtWidgets.QFormLayout()
        form.setContentsMargins(0, 0, 0, 0)
        form.setFieldGrowthPolicy(QtWidgets.QFormLayout.ExpandingFieldsGrow)
        form.setVerticalSpacing(6)

        self.position = QtWidgets.QComboBox()
        for value, label in OVERLAY_POSITIONS:
            self.position.addItem(label, value)
        form.addRow("Position:", self.position)

        self.size = QtWidgets.QComboBox()
        self.size.addItem("Auto (frame height)", 0)
        for value in (1, 2, 3, 4):
            self.size.addItem(f"{value}x", value)
        form.addRow("Size:", self.size)

        self.margin = QtWidgets.QSpinBox()
        self.margin.setRange(0, 512)
        self.margin.setSpecialValueText("Auto")
        self.margin.setSuffix(" px")
        form.addRow("Margin:", self.margin)

        self.opacity = QtWidgets.QSpinBox()
        self.opacity.setRange(0, 100)
        self.opacity.setSingleStep(5)
        self.opacity.setSuffix(" %")
        form.addRow("Opacity:", self.opacity)

        self.font = QtWidgets.QComboBox()
        self.font.addItem("Pixel 5x7", "pixel")
        self.font.addItem("Compact 3x5 (uppercase)", "compact")
        form.addRow("Font:", self.font)

        self.detail = QtWidgets.QComboBox()
        self.detail.addItem("Compact", "compact")
        self.detail.addItem("Normal", "normal")
        self.detail.addItem("Detailed", "detailed")
        form.addRow("Detail:", self.detail)

        self.theme = QtWidgets.QComboBox()
        self.theme.addItem("Default (neutral)", "default")
        seen = {"default"}
        for theme_id, label in list_overlay_themes():
            self.theme.addItem(
                label if label == theme_id else f"{label} ({theme_id})",
                theme_id)
            seen.add(theme_id)
        form.addRow("Theme:", self.theme)

        self.single_line = QtWidgets.QCheckBox("Single-line compact bar")
        form.addRow("", self.single_line)
        layout.addLayout(form)

        layout.addWidget(QtWidgets.QLabel("Items:"))
        items_grid = QtWidgets.QGridLayout()
        items_grid.setHorizontalSpacing(14)
        items_grid.setVerticalSpacing(4)
        self.item_checks = {}
        for index, (item_id, label, tooltip) in enumerate(OVERLAY_ITEMS):
            check = QtWidgets.QCheckBox(label)
            check.setToolTip(tooltip)
            items_grid.addWidget(check, index // 3, index % 3)
            self.item_checks[item_id] = check
        layout.addLayout(items_grid)
        self.preview = OverlayPreview(self, minimum_height=180)
        layout.addWidget(self.preview)
        for combo in (self.position, self.size, self.font, self.detail,
                      self.theme):
            combo.currentIndexChanged.connect(self._update_preview)
        self.margin.valueChanged.connect(self._update_preview)
        self.opacity.valueChanged.connect(self._update_preview)
        self.single_line.toggled.connect(self._update_preview)
        for check in self.item_checks.values():
            check.toggled.connect(self._update_preview)
        self.set_values(config)

    def _update_preview(self):
        if hasattr(self, "preview"):
            self.preview.set_model(build_overlay_preview(self.values()))

    def set_values(self, config: dict):
        self.position.setCurrentIndex(max(0, self.position.findData(
            config.get("overlay_position", "bottom-left"))))
        self.size.setCurrentIndex(max(0, self.size.findData(
            config.get("overlay_size", 0))))
        self.margin.setValue(int(config.get("overlay_margin", 0) or 0))
        self.opacity.setValue(int(config.get("overlay_opacity", 90)))
        self.font.setCurrentIndex(max(0, self.font.findData(
            config.get("overlay_font", "pixel"))))
        self.detail.setCurrentIndex(max(0, self.detail.findData(
            config.get("overlay_detail", "normal"))))
        theme_id = str(config.get("overlay_theme", "default") or "default")
        if self.theme.findData(theme_id) < 0:
            self.theme.addItem(f"{theme_id} (not found)", theme_id)
        self.theme.setCurrentIndex(max(0, self.theme.findData(theme_id)))
        self.single_line.setChecked(
            bool(config.get("overlay_single_line", False)))
        selected = set(config.get("overlay_items", ["fps", "mode", "state"]))
        for item_id, check in self.item_checks.items():
            check.setChecked(item_id in selected)
        self._update_preview()

    def values(self) -> dict:
        items = [
            item_id for item_id, _label, _tip in OVERLAY_ITEMS
            if self.item_checks[item_id].isChecked()
        ]
        return {
            "overlay_position": self.position.currentData(),
            "overlay_margin": int(self.margin.value()),
            "overlay_opacity": int(self.opacity.value()),
            "overlay_size": int(self.size.currentData()),
            "overlay_font": self.font.currentData(),
            "overlay_detail": self.detail.currentData(),
            "overlay_theme": self.theme.currentData() or "default",
            "overlay_single_line": self.single_line.isChecked(),
            "overlay_items": items,
        }


class ProfileDialog(QtWidgets.QDialog):
    """Per-game profile editor opened from the stored games list."""

    def __init__(self, parent, game: dict, base_config: dict,
                 video_hint: bool = False):
        super().__init__(parent)
        self.game = game
        self.process = game["process"]
        self.profile_path = openfg_games.profile_path_for(self.process)
        existing = self.profile_path.is_file()
        if existing:
            config = load_config(self.profile_path)
        else:
            config = dict(base_config)
        self.base_config = dict(base_config)
        self.scaler_config = {
            key: value for key, value in config.items()
            if key.startswith("scaler_")}
        self.deleted = False

        self.setWindowTitle(f"Profile — {self.process}")
        self.resize(620, 900)
        outer_layout = QtWidgets.QVBoxLayout(self)
        outer_layout.setContentsMargins(12, 10, 12, 12)
        outer_layout.setSpacing(8)
        scroll = QtWidgets.QScrollArea()
        scroll.setWidgetResizable(True)
        scroll.setFrameShape(QtWidgets.QFrame.NoFrame)
        scroll.setHorizontalScrollBarPolicy(QtCore.Qt.ScrollBarAlwaysOff)
        content = QtWidgets.QWidget()
        layout = QtWidgets.QVBoxLayout(content)
        layout.setContentsMargins(4, 4, 4, 4)
        layout.setSpacing(10)
        scroll.setWidget(content)
        outer_layout.addWidget(scroll, 1)
        title = QtWidgets.QLabel(self.process)
        title.setStyleSheet("font-size:16px; font-weight:700; color:#f2f4f7;")
        layout.addWidget(title)
        if game.get("title"):
            subtitle = QtWidgets.QLabel(game["title"])
            subtitle.setStyleSheet("color:#9aa0a6; font-size:12px;")
            layout.addWidget(subtitle)
        layout.addWidget(hint(
            "A profile is a complete config for this game only. Enabled "
            "profiles start automatically when the game launches; saving "
            "changes applies on the next game start. Use video mode for a "
            "Vulkan video player."))

        template_row = QtWidgets.QHBoxLayout()
        template_row.addWidget(QtWidgets.QLabel("Template:"))
        self.template = QtWidgets.QComboBox()
        self.template.addItem("Custom / current settings", "")
        for item in openfg_profiles.PROFILE_TEMPLATES:
            self.template.addItem(item["label"], item["id"])
            index = self.template.count() - 1
            self.template.setItemData(
                index, item["description"], QtCore.Qt.ToolTipRole)
        self.template.setToolTip(
            "Apply a starting template. It only adjusts frame-generation "
            "settings and leaves the overlay layout/theme fields below alone.")
        self.template.currentIndexChanged.connect(self._template_changed)
        template_row.addWidget(self.template, 1)
        layout.addLayout(template_row)

        form = QtWidgets.QFormLayout()
        form.setFieldGrowthPolicy(QtWidgets.QFormLayout.ExpandingFieldsGrow)

        self.auto_enabled = QtWidgets.QCheckBox(
            "Start frame generation automatically for this game")
        self.auto_enabled.setChecked(bool(config.get("enabled", True)))
        form.addRow("", self.auto_enabled)

        self.multiplier = QtWidgets.QComboBox()
        for value in (2, 3, 4):
            self.multiplier.addItem(
                f"{value}x  ({value - 1} generated per real frame)", value)
        _set_combo_data(self.multiplier, config.get("multiplier", 2))
        form.addRow("Multiplier:", self.multiplier)

        self.fill_fps = FillTargetRow(config.get("fill_fps", 0))
        form.addRow("Fill target:", self.fill_fps)

        self.overlay = QtWidgets.QCheckBox("Show FPS overlay")
        self.overlay.setChecked(bool(config.get("overlay", False)))
        form.addRow("", self.overlay)

        self.generator = QtWidgets.QComboBox()
        populate_generator_combo(self.generator, config.get("generator", "ffx"))
        form.addRow("Generator:", self.generator)

        self.performance = QtWidgets.QCheckBox(
            "Performance mode (half-resolution flow)")
        self.performance.setChecked(bool(config.get("performance_mode", False)))
        form.addRow("", self.performance)

        self.extra_images = QtWidgets.QComboBox()
        for value, label in (
            ("auto", "Auto (skip sRGB swapchains)"),
            ("always", "Always add extra images"),
            ("never", "Never add extra images"),
        ):
            self.extra_images.addItem(label, value)
        _set_combo_data(self.extra_images,
                        config.get("extra_swapchain_images", "auto"))
        form.addRow("Extra swapchain images:", self.extra_images)

        self.video_mode = QtWidgets.QCheckBox(
            "Video player profile (video multiplier, target and scene-cut guard)")
        self.video_mode.setToolTip(
            "Apply the video profile to this process. Common players such as "
            "mpv and VLC with a Vulkan output are also detected automatically.")
        form.addRow("", self.video_mode)

        self.gate_enabled = QtWidgets.QCheckBox("Enable activation gate")
        self.gate_enabled.setStyleSheet("font-weight:600;")
        form.addRow("", self.gate_enabled)
        layout.addLayout(form)

        self.gate_panel = QtWidgets.QWidget()
        gate_form = QtWidgets.QFormLayout(self.gate_panel)
        gate_form.setContentsMargins(14, 2, 0, 2)
        gate_form.setFieldGrowthPolicy(
            QtWidgets.QFormLayout.ExpandingFieldsGrow)
        self.target_fps = QtWidgets.QSpinBox()
        self.target_fps.setRange(0, 1000)
        self.target_fps.setSingleStep(5)
        self.target_fps.setSpecialValueText("Auto")
        self.target_fps.setSuffix(" fps")
        self.target_fps.setToolTip(
            "Manual source-rate gate: generate only below this native fps. "
            "0 = auto/off.")
        gate_form.addRow("Start below (source):", self.target_fps)

        self.max_presented = QtWidgets.QComboBox()
        self.max_presented.addItem("Off", 0)
        self.max_presented.addItem("Auto (display refresh)", -1)
        self.max_presented.addItem("Custom", 1)
        self.max_presented_spin = QtWidgets.QSpinBox()
        self.max_presented_spin.setRange(20, 1000)
        self.max_presented_spin.setSingleStep(5)
        self.max_presented_spin.setSuffix(" presented fps")
        cap_row = QtWidgets.QHBoxLayout()
        cap_row.addWidget(self.max_presented, 1)
        cap_row.addWidget(self.max_presented_spin)
        gate_form.addRow("Max presented FPS:", cap_row)

        self.pacing = QtWidgets.QComboBox()
        self.pacing.addItem("Adaptive (wait for a sustained drop)", "adaptive")
        self.pacing.addItem("Capped source (start immediately)", "capped")
        _set_combo_data(self.pacing, config.get("pacing", "adaptive"))
        gate_form.addRow("Pacing:", self.pacing)
        layout.addWidget(self.gate_panel)

        cap = int(config.get("max_presented_fps", 0))
        if cap == -1:
            self.max_presented.setCurrentIndex(1)
        elif cap >= 20:
            self.max_presented.setCurrentIndex(2)
            self.max_presented_spin.setValue(cap)
        else:
            self.max_presented.setCurrentIndex(0)
        if not (20 <= self.max_presented_spin.value() <= 1000):
            self.max_presented_spin.setValue(165)
        self.target_fps.setValue(int(config.get("target_fps", 0)))
        self.max_presented_spin.setVisible(self.max_presented.currentData() == 1)
        self._gate_restore = None
        gate_on = (self.target_fps.value() != 0 or cap != 0 or
                   int(config.get("fill_fps", 0)) != 0)
        if gate_on:
            self._gate_restore = (
                self.target_fps.value(), self.max_presented.currentData(),
                self.max_presented_spin.value())
        self._loading_gate = True
        self.gate_enabled.setChecked(gate_on)
        self._loading_gate = False
        self.gate_panel.setVisible(gate_on)
        self.gate_enabled.toggled.connect(self._gate_toggled)
        self.max_presented.currentIndexChanged.connect(
            lambda: self.max_presented_spin.setVisible(
                self.max_presented.currentData() == 1))

        self.video_panel = QtWidgets.QWidget()
        video_form = QtWidgets.QFormLayout(self.video_panel)
        video_form.setContentsMargins(14, 2, 0, 2)
        video_form.setFieldGrowthPolicy(
            QtWidgets.QFormLayout.ExpandingFieldsGrow)
        self.video_multiplier = QtWidgets.QComboBox()
        for value in (2, 3, 4):
            self.video_multiplier.addItem(f"{value}x", value)
        _set_combo_data(self.video_multiplier,
                        config.get("video_multiplier", 4))
        video_form.addRow("Video multiplier:", self.video_multiplier)
        self.video_target_fps = QtWidgets.QSpinBox()
        self.video_target_fps.setRange(0, 1000)
        self.video_target_fps.setSingleStep(5)
        self.video_target_fps.setSpecialValueText("Always generate")
        self.video_target_fps.setSuffix(" fps")
        self.video_target_fps.setValue(int(config.get("video_target_fps", 0)))
        self.video_target_fps.setToolTip(
            "Video source-rate limit. 0 = always generate (recommended for 24 fps video).")
        video_form.addRow("Video target FPS:", self.video_target_fps)
        self.video_performance = QtWidgets.QCheckBox(
            "Video performance mode (half-resolution flow)")
        self.video_performance.setChecked(
            bool(config.get("video_performance_mode", False)))
        video_form.addRow("", self.video_performance)
        self.video_safe = QtWidgets.QCheckBox(
            "Scene-cut guard (show the current frame on a hard cut)")
        self.video_safe.setChecked(bool(config.get("video_safe", True)))
        video_form.addRow("", self.video_safe)
        layout.addWidget(self.video_panel)
        video_names = {
            str(v).replace("\\", "/").rsplit("/", 1)[-1].strip().lower()
            for v in config.get("video_processes", [])}
        video_on = (video_hint or openfg_games.is_video_process(self.process) or
                    self.process.lower() in video_names)
        self.video_mode.setChecked(video_on)
        self.video_panel.setVisible(video_on)
        self.video_mode.toggled.connect(self.video_panel.setVisible)

        overlay_group = GroupBox("Overlay layout and theme")
        overlay_group_layout = QtWidgets.QVBoxLayout(overlay_group)
        overlay_group_layout.addWidget(hint(
            "Per-game overlay layout, items and user-made theme. Theme files "
            "live in ~/.config/openfg/themes (see docs/THEMING.md)."))
        self.overlay_fields = ProfileOverlayFields(config)
        overlay_group_layout.addWidget(self.overlay_fields)
        layout.addWidget(overlay_group)

        self.debug = QtWidgets.QCheckBox("Debug logging")
        self.debug.setChecked(bool(config.get("debug", False)))
        layout.addWidget(self.debug)
        layout.addStretch(1)

        buttons = QtWidgets.QHBoxLayout()
        if existing:
            delete = QtWidgets.QPushButton("Delete profile")
            delete.setToolTip("Remove this game's profile file")
            delete.clicked.connect(self._delete)
            buttons.addWidget(delete)
        export = QtWidgets.QPushButton("Export…")
        export.setToolTip(
            "Export this profile as a small shareable .openfg-profile.json "
            "file. The exported file contains the profile settings only.")
        export.clicked.connect(self._export)
        buttons.addWidget(export)
        buttons.addStretch(1)
        cancel = QtWidgets.QPushButton("Cancel")
        cancel.clicked.connect(self.reject)
        save = QtWidgets.QPushButton("Save profile")
        save.setDefault(True)
        save.clicked.connect(self._save)
        buttons.addWidget(cancel)
        buttons.addWidget(save)
        outer_layout.addLayout(buttons)

    def _gate_toggled(self, checked):
        if self._loading_gate:
            return
        if checked:
            if self._gate_restore:
                target, mode, spin = self._gate_restore
                self.target_fps.setValue(target)
                self.max_presented.setCurrentIndex(
                    max(0, self.max_presented.findData(mode)))
                self.max_presented_spin.setValue(spin)
            else:
                self.target_fps.setValue(0)
                self.max_presented.setCurrentIndex(
                    self.max_presented.findData(-1))
            self.gate_panel.setVisible(True)
        else:
            self._gate_restore = (
                self.target_fps.value(), self.max_presented.currentData(),
                self.max_presented_spin.value())
            self.target_fps.setValue(0)
            self.max_presented.setCurrentIndex(
                self.max_presented.findData(0))
            self.gate_panel.setVisible(False)

    def _collect(self) -> dict:
        config = dict(self.base_config)
        config.update(self.scaler_config)
        config.update(self.overlay_fields.values())
        config["enabled"] = self.auto_enabled.isChecked()
        config["multiplier"] = int(self.multiplier.currentData())
        config["fill_fps"] = int(self.fill_fps.value())
        config["overlay"] = self.overlay.isChecked()
        config["generator"] = self.generator.currentData()
        config["performance_mode"] = self.performance.isChecked()
        config["extra_swapchain_images"] = self.extra_images.currentData()
        config["video_processes"] = (
            [self.process] if self.video_mode.isChecked() else [])
        config["video_multiplier"] = int(self.video_multiplier.currentData())
        config["video_target_fps"] = int(self.video_target_fps.value())
        config["video_performance_mode"] = self.video_performance.isChecked()
        config["video_safe"] = self.video_safe.isChecked()
        if self.gate_enabled.isChecked():
            config["target_fps"] = int(self.target_fps.value())
            mode = int(self.max_presented.currentData())
            config["max_presented_fps"] = (
                int(self.max_presented_spin.value()) if mode == 1 else mode)
        else:
            config["target_fps"] = 0
            config["max_presented_fps"] = 0
            config["fill_fps"] = 0
        config["pacing"] = self.pacing.currentData()
        config["debug"] = self.debug.isChecked()
        return config

    def _template_changed(self, index):
        template_id = self.template.currentData()
        if not template_id:
            return
        template = openfg_profiles.get_template(template_id)
        if not template:
            return
        config = self._collect()
        config.update(template["overrides"])
        if template_id == "video_4x":
            self.video_mode.setChecked(True)
            self.video_panel.setVisible(True)
        else:
            self.video_mode.setChecked(False)
            self.video_panel.setVisible(False)
        self.auto_enabled.setChecked(bool(config.get("enabled", True)))
        _set_combo_data(self.multiplier, config.get("multiplier", 2))
        self.fill_fps.setValue(int(config.get("fill_fps", 0)))
        populate_generator_combo(self.generator, config.get("generator", "ffx"))
        self.performance.setChecked(
            bool(config.get("performance_mode", False)))
        _set_combo_data(self.extra_images,
                        config.get("extra_swapchain_images", "auto"))
        if "video_multiplier" in template["overrides"]:
            _set_combo_data(self.video_multiplier,
                            config.get("video_multiplier", 4))
            self.video_target_fps.setValue(
                int(config.get("video_target_fps", 0)))
            self.video_performance.setChecked(
                bool(config.get("video_performance_mode", False)))
            self.video_safe.setChecked(bool(config.get("video_safe", True)))
        _set_combo_data(self.pacing, config.get("pacing", "adaptive"))
        target = int(config.get("target_fps", 0))
        cap = int(config.get("max_presented_fps", 0))
        fill = int(config.get("fill_fps", 0))
        gate_on = target != 0 or cap != 0 or fill != 0
        self._loading_gate = True
        self.gate_enabled.setChecked(gate_on)
        self._loading_gate = False
        self.target_fps.setValue(target)
        if cap == -1:
            self.max_presented.setCurrentIndex(
                max(0, self.max_presented.findData(-1)))
        elif cap >= 20:
            self.max_presented.setCurrentIndex(
                max(0, self.max_presented.findData(1)))
            self.max_presented_spin.setValue(cap)
        else:
            self.max_presented.setCurrentIndex(
                max(0, self.max_presented.findData(0)))
        self.max_presented_spin.setVisible(
            self.max_presented.currentData() == 1)
        self.gate_panel.setVisible(gate_on)
        self._gate_restore = (
            target, self.max_presented.currentData(),
            self.max_presented_spin.value()) if gate_on else None

    def _validate_config(self, config: dict) -> bool:
        if not config.get("overlay_items"):
            QtWidgets.QMessageBox.warning(
                self, "Profile", "Select at least one overlay item.")
            return False
        if config["target_fps"] != 0 and config["target_fps"] < 20:
            QtWidgets.QMessageBox.warning(
                self, "Profile", "Start below must be 0 (auto) or at least 20 fps.")
            return False
        if config["video_target_fps"] != 0 and config["video_target_fps"] < 20:
            QtWidgets.QMessageBox.warning(
                self, "Profile", "Video target FPS must be 0 or at least 20 fps.")
            return False
        try:
            with tempfile.TemporaryDirectory(prefix="openfg-profile-") as temp:
                probe = Path(temp) / "profile.toml"
                save_config_to(probe, config)
                ok, message = run_cli_validate(probe)
            if not ok:
                QtWidgets.QMessageBox.warning(self, "Profile", message)
                return False
        except (OSError, TypeError, ValueError, KeyError) as error:
            QtWidgets.QMessageBox.warning(
                self, "Profile", f"Cannot validate profile: {error}")
            return False
        return True

    def _export(self):
        config = self._collect()
        if not self._validate_config(config):
            return
        suggested = str(Path.home() /
                         openfg_profiles.profile_export_name(self.process))
        path_text, _ = QtWidgets.QFileDialog.getSaveFileName(
            self, "Export profile", suggested,
            "OpenFG profile (*.json);;All files (*)")
        if not path_text:
            return
        path = Path(path_text)
        if path.suffix.lower() != ".json":
            path = Path(str(path) + ".json")
        try:
            openfg_profiles.write_profile_export(
                path, self.process, self.game.get("title", ""), config)
        except (OSError, ValueError) as error:
            QtWidgets.QMessageBox.warning(
                self, "Export profile", f"Cannot export profile: {error}")
            return
        QtWidgets.QMessageBox.information(
            self, "Export profile", f"Exported profile to {short_path(path)}.")

    def _save(self):
        config = self._collect()
        if not self._validate_config(config):
            return
        try:
            directory = self.profile_path.parent
            directory.mkdir(parents=True, exist_ok=True)
            save_config_to(self.profile_path, config)
        except (OSError, TypeError, ValueError) as error:
            QtWidgets.QMessageBox.warning(
                self, "Profile", f"Cannot write {self.profile_path}: {error}")
            return
        self.accept()

    def _delete(self):
        answer = QtWidgets.QMessageBox.question(
            self, "Delete profile",
            f"Delete the profile for {self.process}?",
            QtWidgets.QMessageBox.Yes | QtWidgets.QMessageBox.No)
        if answer != QtWidgets.QMessageBox.Yes:
            return
        try:
            self.profile_path.unlink()
        except FileNotFoundError:
            pass
        except OSError as error:
            QtWidgets.QMessageBox.warning(
                self, "Profile", f"Cannot delete {self.profile_path}: {error}")
            return
        self.deleted = True
        self.accept()


class ScalerLaunchDialog(QtWidgets.QDialog):
    """Launch the standalone companion scaler with explicit current settings."""

    def __init__(self, parent, settings: dict):
        super().__init__(parent)
        self.settings = dict(settings)
        self.binary = scaler_path()
        self.launched_pid = None
        self.log_path = None
        self.launched_backend = "standalone"
        self.setWindowTitle("Launch openfg-scaler")
        self.resize(620, 560)
        layout = QtWidgets.QVBoxLayout(self)
        layout.setContentsMargins(16, 14, 16, 14)
        layout.setSpacing(8)
        layout.addWidget(hint(
            "Gamescope runs the game inside a nested Gamescope session and "
            "upscales in the compositor; enter the game command below. The "
            "standalone overlay captures a window through the desktop portal "
            "and presents a fullscreen click-through overlay; after Launch, "
            "choose the game window in the portal prompt. Settings below are "
            "passed explicitly from Control; use Save to keep them for "
            "future command-line launches."))
        self.mode_label = QtWidgets.QLabel("")
        self.mode_label.setWordWrap(True)
        self.mode_label.setStyleSheet(
            "color:#e6e8eb; background:#1a1f26; border:1px solid #2b333d; "
            "border-radius:6px; padding:7px 9px;")
        layout.addWidget(self.mode_label)

        form = QtWidgets.QFormLayout()
        form.setFieldGrowthPolicy(QtWidgets.QFormLayout.ExpandingFieldsGrow)
        self.backend = QtWidgets.QComboBox()
        for value, label in (
            ("auto", "Auto · Standalone overlay"),
            ("gamescope", "Gamescope compositor (developer prototype)"),
            ("standalone", "Standalone overlay · PipeWire"),
        ):
            self.backend.addItem(label, value)
        _set_combo_data(self.backend,
                        str(self.settings.get("scaler_backend", "auto")))
        self.backend.setToolTip(
            "Backend for this launch. Auto uses the standalone PipeWire "
            "overlay; Gamescope is a parked developer-only prototype that "
            "needs a patched Gamescope build.")
        form.addRow("Backend:", self.backend)

        self.game_command = QtWidgets.QLineEdit("")
        self.game_command.setPlaceholderText(
            "game executable and arguments, e.g. vkcube --width 1280 --height 720")
        self.game_command.setToolTip(
            "Command to run inside Gamescope (required for the Gamescope "
            "backend). For Steam launch options, put the wrapper before "
            "%command% instead: openfg-scaler-gamescope ... -- %command%")
        form.addRow("Game command:", self.game_command)

        self.source = QtWidgets.QComboBox()
        self.source.addItem("Game window · PipeWire portal", "window")
        self.source.addItem("Monitor · PipeWire portal", "monitor")
        self.source.addItem("Synthetic test pattern", "test")
        self.source.setToolTip(
            "Window capture asks the desktop portal which window to share; "
            "pick the game, not the scaler. Monitor capture uses the whole "
            "monitor; crop can cut out a game region.")
        form.addRow("Source:", self.source)

        self.input_size = QtWidgets.QLineEdit("1280x720")
        self.input_size.setPlaceholderText("1280x720")
        self.input_size.setToolTip(
            "Requested source size. With a window capture the source is the "
            "window content (or crop); the crop removes title bars/borders.")
        form.addRow("Input size:", self.input_size)

        self.crop = QtWidgets.QLineEdit("")
        self.crop.setPlaceholderText("optional, e.g. 640x350+0+28")
        self.crop.setToolTip(
            "Optional WxH+X+Y crop after capture. Leave empty to capture the "
            "whole selected window or monitor.")
        form.addRow("Crop:", self.crop)

        output_row = QtWidgets.QHBoxLayout()
        self.output_size = QtWidgets.QLineEdit("2560x1440")
        self.output_size.setPlaceholderText("source x model scale")
        self.output_size.setToolTip(
            "Explicit output size. It must equal source size times the model "
            "scale (2x/3x/4x) for neural hybrid; EASU accepts any ratio.")
        self.output_size.textEdited.connect(self._output_edited)
        output_row.addWidget(self.output_size, 1)
        self.auto_output_button = QtWidgets.QPushButton("Auto output")
        self.auto_output_button.setToolTip(
            "Recompute output as input size × model scale (or 2x baseline).")
        self.auto_output_button.clicked.connect(self._reset_output)
        output_row.addWidget(self.auto_output_button)
        form.addRow("Output size:", output_row)

        self.fullscreen = QtWidgets.QCheckBox(
            "Fullscreen click-through overlay (default)")
        self.fullscreen.setChecked(True)
        self.fullscreen.setToolTip(
            "Present fullscreen on the active display. PipeWire fullscreen "
            "windows are click-through on Wayland; using windowed mode keeps "
            "the window interactive and easier to stop.")
        form.addRow("", self.fullscreen)

        self.gpu = QtWidgets.QLineEdit("auto")
        self.gpu.setPlaceholderText("auto, PCI address or device name")
        self.gpu.setToolTip(
            "Vulkan GPU for the companion scaler (independent of the "
            "frame-generation GPU). Leave auto unless testing a specific GPU.")
        form.addRow("GPU:", self.gpu)
        layout.addLayout(form)

        self.binary_label = QtWidgets.QLabel("")
        self.binary_label.setWordWrap(True)
        self.binary_label.setStyleSheet("color:#9aa0a6; font-size:11px;")
        if self.binary:
            self.binary_label.setText(f"Executable: {short_path(Path(self.binary))}")
        else:
            self.binary_label.setText(
                "openfg-scaler was not found. Build or install OpenFG first.")
        layout.addWidget(self.binary_label)
        layout.addWidget(hint(
            "Check setup runs a short headless run on the synthetic pattern "
            "to validate the model, gate and Vulkan path on this PC. Launch "
            "runs fullscreen until stopped from the terminal, tray or process "
            "list; the click-through overlay does not capture Escape. Logs go "
            "to the OpenFG state folder."))

        buttons = QtWidgets.QHBoxLayout()
        self.check_button = QtWidgets.QPushButton("Check setup")
        self.check_button.setToolTip(
            "Test the selected baseline or neural path headlessly.")
        self.check_button.clicked.connect(self._check_setup)
        buttons.addWidget(self.check_button)
        buttons.addStretch(1)
        cancel = QtWidgets.QPushButton("Cancel")
        cancel.clicked.connect(self.reject)
        buttons.addWidget(cancel)
        self.launch_button = QtWidgets.QPushButton("Launch")
        self.launch_button.setDefault(True)
        self.launch_button.clicked.connect(self._launch)
        buttons.addWidget(self.launch_button)
        layout.addLayout(buttons)

        self.source.currentIndexChanged.connect(self._source_changed)
        self.backend.currentIndexChanged.connect(self._backend_changed)
        self.input_size.textChanged.connect(self._input_changed)
        self._output_manual = False
        self._scale = self._model_scale()
        self._sync_output()
        self._source_changed()
        self._backend_changed()

    def _current_settings(self) -> dict:
        settings = dict(self.settings)
        if hasattr(self, "backend"):
            settings["scaler_backend"] = self.backend.currentData()
        return settings

    def _backend_changed(self):
        settings = self._current_settings()
        backend = resolve_scaler_backend(settings)
        is_gamescope = backend == "gamescope"
        if hasattr(self, "game_command"):
            self.game_command.setEnabled(is_gamescope)
        if hasattr(self, "source"):
            self.source.setEnabled(not is_gamescope)
        if hasattr(self, "binary_label"):
            if is_gamescope:
                wrapper = gamescope_wrapper_path()
                if wrapper:
                    self.binary_label.setText(
                        f"Gamescope wrapper: {short_path(Path(wrapper))}")
                else:
                    self.binary_label.setText(
                        "Gamescope wrapper not found. Build/install "
                        "openfg-scaler-gamescope or set "
                        "OPENFG_GAMESCOPE_SCALER.")
            elif self.binary:
                self.binary_label.setText(
                    f"Executable: {short_path(Path(self.binary))}")
            else:
                self.binary_label.setText(
                    "openfg-scaler was not found. Build or install OpenFG "
                    "first.")
        self._source_changed()
        self._update_mode_label()

    def _model_scale(self) -> int:
        if not self.settings.get("scaler_neural_enabled"):
            return 2
        filter_value = str(
            self.settings.get("scaler_filter", "hybrid") or "hybrid")
        if filter_value.startswith("plugin:"):
            plugin = find_plugin("upscaler", filter_value[7:])
            scale = plugin.get("scale") if plugin else 0
            return scale if scale in (2, 3, 4) else 2
        details = scaler_model_details(
            str(self.settings.get("scaler_model", "")),
            str(self.settings.get("scaler_gate", "")))
        scale = details.get("scale")
        return scale if scale in (2, 3, 4) else 2

    def _update_mode_label(self):
        settings = self._current_settings()
        backend = resolve_scaler_backend(settings)
        backend_text = ("Gamescope compositor" if backend == "gamescope"
                        else "standalone PipeWire overlay")
        if settings.get("scaler_neural_enabled"):
            filter_value = str(
                settings.get("scaler_filter", "hybrid") or "hybrid")
            if filter_value.startswith("plugin:"):
                plugin = find_plugin("upscaler", filter_value[7:])
                if plugin:
                    self.mode_label.setText(
                        f"Backend: {backend_text} · Mode: plugin "
                        f"{plugin['name']} ({plugin['id']}) · external "
                        "framework (CPU RGBA8 bridge)")
                    self.mode_label.setStyleSheet(
                        "color:#e6e8eb; background:#1a1f26; "
                        "border:1px solid #2b333d; border-radius:6px; "
                        "padding:7px 9px;")
                else:
                    self.mode_label.setText(
                        "Backend: %s · Mode: external upscaler plugin "
                        "requested, but it is not installed. Import it in "
                        "Control or switch the opt-in off for EASU+RCAS."
                        % backend_text)
                    self.mode_label.setStyleSheet(
                        "color:#e06c75; background:#1a1f26; "
                        "border:1px solid #3a2b2d; border-radius:6px; "
                        "padding:7px 9px;")
                return
            details = scaler_model_details(
                str(settings.get("scaler_model", "")),
                str(settings.get("scaler_gate", "")))
            needs_gate = filter_value == "hybrid"
            if details["model_exists"] and (
                    not needs_gate or details["gate_exists"]):
                scale = details.get("scale")
                scale_text = f"{scale}x" if scale else "scale unknown"
                label = "neural hybrid" if needs_gate else "native spatial"
                self.mode_label.setText(
                    f"Backend: {backend_text} · Mode: {label} ({scale_text}) "
                    f"· {details['name'] or 'custom model'}")
                self.mode_label.setStyleSheet(
                    "color:#e6e8eb; background:#1a1f26; "
                    "border:1px solid #2b333d; border-radius:6px; "
                    "padding:7px 9px;")
            else:
                self.mode_label.setText(
                    f"Backend: {backend_text} · Mode: native neural requested, "
                    "but the model or gate file is missing. Choose a package "
                    "in Control or switch the opt-in off for EASU+RCAS.")
                self.mode_label.setStyleSheet(
                    "color:#e06c75; background:#1a1f26; "
                    "border:1px solid #3a2b2d; border-radius:6px; "
                    "padding:7px 9px;")
        else:
            filter_value = str(
                settings.get("scaler_filter", "easu+rcas") or "easu+rcas")
            if filter_value not in ("easu", "easu+rcas", "passthrough"):
                filter_value = "easu+rcas"
            label = {
                "easu+rcas": "EASU + RCAS baseline",
                "easu": "EASU-only baseline",
                "passthrough": "passthrough reference",
            }.get(filter_value, filter_value)
            self.mode_label.setText(
                f"Backend: {backend_text} · Mode: {label} · no neural model "
                "loaded (opt-in is off)")
            self.mode_label.setStyleSheet(
                "color:#e6e8eb; background:#1a1f26; "
                "border:1px solid #2b333d; border-radius:6px; "
                "padding:7px 9px;")

    def _output_edited(self, _text):
        self._output_manual = True

    def _reset_output(self):
        self._output_manual = False
        self._sync_output()

    def _sync_output(self):
        if self._output_manual:
            return
        try:
            width, height = parse_size(self.input_size.text(), "input size")
        except ValueError:
            return
        scale = self._model_scale()
        self.output_size.setText(f"{width * scale}x{height * scale}")

    def _input_changed(self, _text):
        self._sync_output()

    def _source_changed(self):
        settings = self._current_settings()
        gamescope = resolve_scaler_backend(settings) == "gamescope"
        is_test = self.source.currentData() == "test"
        pipewire = not is_test and not gamescope
        self.crop.setEnabled(pipewire)
        self.fullscreen.setEnabled(gamescope or not is_test)
        if is_test and not gamescope:
            self._output_manual = False
            self._sync_output()

    def _geometry(self):
        settings = self._current_settings()
        backend = resolve_scaler_backend(settings)
        if backend == "gamescope":
            ok, reason = gamescope_backend_status(settings)
            if not ok:
                raise ValueError(reason)
        input_w, input_h = parse_size(
            self.input_size.text(), "input size")
        input_size = f"{input_w}x{input_h}"
        output_w, output_h = parse_size(
            self.output_size.text(), "output size")
        output_size = f"{output_w}x{output_h}"
        crop = (parse_crop(self.crop.text())
                if backend != "gamescope" and
                self.source.currentData() != "test" else "")
        if settings.get("scaler_neural_enabled"):
            filter_value = str(
                settings.get("scaler_filter", "hybrid") or "hybrid")
            if filter_value.startswith("plugin:"):
                if find_plugin("upscaler", filter_value[7:]) is None:
                    raise ValueError(
                        "The selected upscaler plugin is not installed. "
                        "Import it in Control or disable the opt-in.")
                return input_size, output_size, crop
            details = scaler_model_details(
                str(settings.get("scaler_model", "")),
                str(settings.get("scaler_gate", "")))
            if not details["model_exists"]:
                raise ValueError(
                    "Neural upscaling is enabled, but the model file is "
                    "missing. Choose a package or disable the opt-in.")
            if filter_value == "hybrid" and not details["gate_exists"]:
                raise ValueError(
                    "Neural upscaling is enabled, but the gate file is "
                    "missing. Choose a package or disable the opt-in.")
            scale = details.get("scale")
            if scale in (2, 3, 4) and (output_w, output_h) != (
                    input_w * scale, input_h * scale):
                raise ValueError(
                    f"This model is {scale}x: output must be "
                    f"{input_w * scale}x{input_h * scale} for input "
                    f"{input_size}.")
        return input_size, output_size, crop

    def _check_setup(self):
        settings = self._current_settings()
        try:
            self._geometry()
        except ValueError as error:
            QtWidgets.QMessageBox.warning(self, "Check setup", str(error))
            return
        ok, text = run_scaler_check(settings)
        box = QtWidgets.QMessageBox(self)
        box.setWindowTitle("Scaler setup check")
        box.setIcon(QtWidgets.QMessageBox.Information if ok
                    else QtWidgets.QMessageBox.Warning)
        box.setText("Setup test passed." if ok else
                    "Setup test failed for this configuration.")
        box.setDetailedText(text)
        box.exec()

    def _launch(self):
        settings = self._current_settings()
        backend = resolve_scaler_backend(settings)
        try:
            input_size, output_size, crop = self._geometry()
        except ValueError as error:
            QtWidgets.QMessageBox.warning(self, "Launch scaler", str(error))
            return
        env = None
        if backend == "gamescope":
            executable = gamescope_wrapper_path()
            if not executable:
                QtWidgets.QMessageBox.warning(
                    self, "Launch scaler",
                    "Gamescope wrapper was not found. Build or install "
                    "openfg-scaler-gamescope first.")
                return
            command_text = self.game_command.text().strip()
            if not command_text:
                QtWidgets.QMessageBox.warning(
                    self, "Launch scaler",
                    "Enter the game command to run inside Gamescope, for "
                    "example: vkcube --width 1280 --height 720")
                return
            try:
                args = build_gamescope_args(
                    settings, input_size=input_size,
                    output_size=output_size,
                    fullscreen=self.fullscreen.isChecked(),
                    game_command=command_text)
            except ValueError as error:
                QtWidgets.QMessageBox.warning(
                    self, "Launch scaler", str(error))
                return
            env = gamescope_launch_env()
        else:
            executable = self.binary
            if not executable:
                QtWidgets.QMessageBox.warning(
                    self, "Launch scaler",
                    "openfg-scaler was not found. Build or install OpenFG "
                    "first.")
                return
            source = self.source.currentData()
            args = build_scaler_args(
                settings, source=source,
                capture="monitor" if source == "monitor" else "window",
                input_size=input_size, output_size=output_size, crop=crop,
                fullscreen=self.fullscreen.isChecked(), gpu=self.gpu.text(),
                test=False)
        log_path = state_dir() / "openfg" / "scaler.log"
        try:
            log_path.parent.mkdir(parents=True, exist_ok=True)
            with open(log_path, "a", encoding="utf-8") as log:
                log.write(f"\n--- start {time.strftime('%Y-%m-%d %H:%M:%S')} "
                          f"{shlex.join([executable, *args])} ---\n")
                proc = subprocess.Popen(
                    [executable, *args], stdin=subprocess.DEVNULL,
                    stdout=log, stderr=subprocess.STDOUT,
                    start_new_session=True, env=env)
        except OSError as error:
            QtWidgets.QMessageBox.warning(
                self, "Launch scaler",
                f"Cannot launch {executable}: {error}")
            return
        self.launched_pid = proc.pid
        self.log_path = log_path
        self.launched_backend = backend
        self.accept()


class SupportBundleDialog(QtWidgets.QDialog):
    """Preview collected diagnostics files before writing the local ZIP."""

    def __init__(self, parent, bundle, output_path: Path):
        super().__init__(parent)
        self.bundle = bundle
        self.output_path = Path(output_path)
        self.created_path = None
        self.setWindowTitle("Create support bundle")
        self.resize(940, 640)
        layout = QtWidgets.QVBoxLayout(self)
        layout.setContentsMargins(16, 14, 16, 14)
        layout.setSpacing(8)
        layout.addWidget(hint(
            "This bundle is created locally and is not uploaded anywhere. "
            "Review each file before creating it; share it only when you are "
            "comfortable with its contents. Adjust include/redaction options "
            "in the Benchmarking and logs section of the control panel."))
        splitter = QtWidgets.QSplitter(QtCore.Qt.Horizontal)
        self.file_list = QtWidgets.QListWidget()
        self.file_list.setMinimumWidth(250)
        self.preview = QtWidgets.QPlainTextEdit()
        self.preview.setReadOnly(True)
        self.preview.setLineWrapMode(QtWidgets.QPlainTextEdit.NoWrap)
        self.preview.setFont(QtGui.QFontDatabase.systemFont(
            QtGui.QFontDatabase.FixedFont))
        splitter.addWidget(self.file_list)
        splitter.addWidget(self.preview)
        splitter.setStretchFactor(1, 1)
        layout.addWidget(splitter, 1)
        for entry in bundle.files:
            item = QtWidgets.QListWidgetItem(
                f"{entry.name}  ({entry.size} bytes)")
            item.setToolTip(entry.name)
            self.file_list.addItem(item)
        self.file_list.currentRowChanged.connect(self._preview)
        layout.addWidget(QtWidgets.QLabel(
            f"Output: {short_path(self.output_path)}"))
        buttons = QtWidgets.QHBoxLayout()
        buttons.addStretch(1)
        cancel = QtWidgets.QPushButton("Cancel")
        cancel.clicked.connect(self.reject)
        create = QtWidgets.QPushButton("Create bundle")
        create.setDefault(True)
        create.clicked.connect(self._create)
        buttons.addWidget(cancel)
        buttons.addWidget(create)
        layout.addLayout(buttons)
        if bundle.files:
            self.file_list.setCurrentRow(0)

    def _preview(self, row: int):
        if row < 0 or row >= len(self.bundle.files):
            self.preview.setPlainText("")
            return
        text = self.bundle.files[row].text()
        if len(text) > 400_000:
            text = text[:400_000] + "\n… (preview truncated)\n"
        self.preview.setPlainText(text)

    def _create(self):
        try:
            target = openfg_diagnostics.write_bundle(
                self.bundle, self.output_path)
        except (OSError, ValueError) as error:
            QtWidgets.QMessageBox.warning(
                self, "Support bundle",
                f"Cannot create support bundle: {error}")
            return
        self.created_path = target
        QtWidgets.QMessageBox.information(
            self, "Support bundle",
            f"Created support bundle:\n{short_path(target)}\n\nIt is local "
            "only; share it manually if you want to report an issue.")
        self.accept()


class SteamScanDialog(QtWidgets.QDialog):
    """Read-only Steam library results; user picks games to add."""

    def __init__(self, parent, entries: list[dict]):
        super().__init__(parent)
        self.entries = entries
        self.selected = []
        self.setWindowTitle("Scan Steam library")
        self.resize(820, 560)
        layout = QtWidgets.QVBoxLayout(self)
        layout.setContentsMargins(16, 14, 16, 14)
        layout.setSpacing(8)
        layout.addWidget(hint(
            "Read-only scan of Steam library folders and appmanifest files. "
            "Nothing is added until you select games and press Add selected; "
            "OpenFG does not launch games or modify Steam/game files. Some "
            "online games with anti-cheat reject third-party Vulkan layers — "
            "use DISABLE_OPENFG=1 or leave those games unselected."))
        self.listing = QtWidgets.QListWidget()
        layout.addWidget(self.listing, 1)
        for entry in entries:
            label = f"{entry['title']}  ·  {entry['process']}  ·  app {entry['appid']}"
            if entry["anti_cheat"]:
                label += "  ·  anti-cheat: " + ", ".join(entry["anti_cheat"])
            if entry["already_saved"]:
                label += "  ·  already saved"
            item = QtWidgets.QListWidgetItem(label)
            item.setData(QtCore.Qt.UserRole, entry)
            flags = item.flags() | QtCore.Qt.ItemIsUserCheckable
            if entry["already_saved"]:
                flags &= ~QtCore.Qt.ItemIsUserCheckable
            else:
                item.setCheckState(QtCore.Qt.Unchecked)
            item.setFlags(flags)
            lines = [
                f"Executable: {entry['exe_path']}",
                f"Install folder: {entry['install_dir']}",
                f"Steam library: {entry['library']}",
            ]
            if len(entry["candidates"]) > 1:
                lines.append("Other executables: " +
                             ", ".join(entry["candidates"][1:]))
            if entry["anti_cheat"]:
                lines.append("Anti-cheat files detected: " +
                             ", ".join(entry["anti_cheat"]) +
                             " — online use may be blocked by anti-cheat.")
            item.setToolTip("\n".join(lines))
            self.listing.addItem(item)
        self.detail = hint("Select one or more games to add to the saved list.")
        layout.addWidget(self.detail)
        self.listing.currentItemChanged.connect(self._selection_changed)
        buttons = QtWidgets.QHBoxLayout()
        select_all = QtWidgets.QPushButton("Select all new")
        select_all.clicked.connect(self._select_all)
        clear = QtWidgets.QPushButton("Clear")
        clear.clicked.connect(self._clear)
        buttons.addWidget(select_all)
        buttons.addWidget(clear)
        buttons.addStretch(1)
        cancel = QtWidgets.QPushButton("Cancel")
        cancel.clicked.connect(self.reject)
        add = QtWidgets.QPushButton("Add selected")
        add.setDefault(True)
        add.clicked.connect(self._accept)
        buttons.addWidget(cancel)
        buttons.addWidget(add)
        layout.addLayout(buttons)

    def _selection_changed(self, current, _previous=None):
        if current is None:
            self.detail.setText(
                "Select one or more games to add to the saved list.")
            return
        entry = current.data(QtCore.Qt.UserRole)
        if not isinstance(entry, dict):
            return
        text = (f"{entry['title']}: {entry['process']}\n"
                f"{entry['exe_path']}")
        if entry["anti_cheat"]:
            text += ("\nAnti-cheat detected (" +
                     ", ".join(entry["anti_cheat"]) +
                     "): online/anti-cheat games should be left disabled "
                     "or run with DISABLE_OPENFG=1.")
        self.detail.setText(text)

    def _select_all(self):
        for index in range(self.listing.count()):
            item = self.listing.item(index)
            if item.flags() & QtCore.Qt.ItemIsUserCheckable:
                item.setCheckState(QtCore.Qt.Checked)

    def _clear(self):
        for index in range(self.listing.count()):
            item = self.listing.item(index)
            if item.flags() & QtCore.Qt.ItemIsUserCheckable:
                item.setCheckState(QtCore.Qt.Unchecked)

    def _accept(self):
        selected = []
        for index in range(self.listing.count()):
            item = self.listing.item(index)
            if (item.flags() & QtCore.Qt.ItemIsUserCheckable) and \
                    item.checkState() == QtCore.Qt.Checked:
                entry = item.data(QtCore.Qt.UserRole)
                if isinstance(entry, dict):
                    selected.append(entry)
        if not selected:
            QtWidgets.QMessageBox.information(
                self, "Scan Steam library",
                "Select at least one game to add to the saved list.")
            return
        self.selected = selected
        self.accept()


class MainWindow(QtWidgets.QMainWindow):
    def __init__(self):
        super().__init__()
        self.setWindowTitle(f"{APP_NAME} {VERSION}")
        self.resize(1100, 1000)
        self.gpus = enumerate_gpus()
        self.config = load_config()
        self._pick_proc = None
        self._pick_timer = QtCore.QTimer(self)
        self._pick_timer.setInterval(100)
        self._pick_timer.timeout.connect(self._poll_pick)
        self._attach_pending = None
        self._attach_timer = QtCore.QTimer(self)
        self._attach_timer.setInterval(150)
        self._attach_timer.timeout.connect(self._poll_attach)
        self._live_timer = QtCore.QTimer(self)
        self._live_timer.setInterval(500)
        self._live_timer.timeout.connect(self._refresh_live_status)
        self._last_status_key = None
        self.vrr_capable = False
        self.vrr_enabled = False

        outer = QtWidgets.QWidget()
        outer_layout = QtWidgets.QHBoxLayout(outer)
        outer_layout.setContentsMargins(0, 0, 0, 0)
        outer_layout.setSpacing(0)

        # Left topics sidebar
        sidebar = QtWidgets.QFrame()
        sidebar.setObjectName("sidebar")
        sidebar.setFixedWidth(216)
        sidebar_layout = QtWidgets.QVBoxLayout(sidebar)
        sidebar_layout.setContentsMargins(16, 18, 16, 14)
        sidebar_layout.setSpacing(12)
        outer_layout.addWidget(sidebar)

        titles = QtWidgets.QVBoxLayout()
        titles.setSpacing(0)
        title = QtWidgets.QLabel(
            'Open<span style="background-color:#ffffff; '
            'color:#000000;">&nbsp;FG&nbsp;</span>')
        title.setTextFormat(QtCore.Qt.RichText)
        title.setStyleSheet(
            "font-size:24px; font-weight:700; color:#f2f4f7;")
        subtitle = QtWidgets.QLabel("Frame generation for Vulkan")
        subtitle.setStyleSheet("color:#9aa0a6; font-size:12px;")
        titles.addWidget(title)
        titles.addWidget(subtitle)
        sidebar_layout.addLayout(titles)

        version = QtWidgets.QLabel(VERSION)
        version.setStyleSheet(
            "color:#9ecbff; background:#1d2630; border:1px solid #2e4359; "
            "border-radius:9px; padding:3px 9px; font-size:11px; "
            "font-weight:600;")
        sidebar_layout.addWidget(version, 0, QtCore.Qt.AlignLeft)

        path_label = QtWidgets.QLabel(
            f"Config: {short_path(config_path())}\n"
            "Changes apply to newly started apps; live gate/multiplier "
            "settings also sync to an active game.")
        path_label.setWordWrap(True)
        path_label.setToolTip(str(config_path()))
        path_label.setStyleSheet("color:#7f8790; font-size:11px;")

        nav_label = QtWidgets.QLabel("SETTINGS")
        nav_label.setStyleSheet(
            "color:#7f8790; font-size:10px; font-weight:700; "
            "letter-spacing:1px;")
        sidebar_layout.addWidget(nav_label)
        self.nav = QtWidgets.QListWidget()
        self.nav.setObjectName("nav")
        self.nav.setFrameShape(QtWidgets.QFrame.NoFrame)
        self.nav.setHorizontalScrollBarPolicy(QtCore.Qt.ScrollBarAlwaysOff)
        self.nav.setVerticalScrollBarPolicy(QtCore.Qt.ScrollBarAlwaysOff)
        self.nav.setSpacing(2)
        self.topics = (
            ("home", "Home"),
            ("frame", "Frame generation"),
            ("upscaler", "Upscaler"),
            ("overlay", "Overlay"),
            ("hotkeys", "Hotkeys & OSD"),
            ("diagnostics", "Diagnostics"),
            ("plugins", "Plugins"),
        )
        for key, label in self.topics:
            item = QtWidgets.QListWidgetItem(label)
            item.setData(QtCore.Qt.UserRole, key)
            self.nav.addItem(item)
        sidebar_layout.addWidget(self.nav, 1)
        sidebar_layout.addWidget(path_label)

        # Right content area: one scrollable page per topic
        right = QtWidgets.QWidget()
        right_layout = QtWidgets.QVBoxLayout(right)
        right_layout.setContentsMargins(0, 0, 0, 0)
        right_layout.setSpacing(0)
        outer_layout.addWidget(right, 1)

        self.pages = []
        self.page_layouts = {}
        self.page_stack = QtWidgets.QStackedWidget()

        def make_page(key, title_text, subtitle_text):
            scroll = QtWidgets.QScrollArea()
            scroll.setWidgetResizable(True)
            scroll.setFrameShape(QtWidgets.QFrame.NoFrame)
            scroll.setHorizontalScrollBarPolicy(QtCore.Qt.ScrollBarAlwaysOff)
            content = QtWidgets.QWidget()
            layout = QtWidgets.QVBoxLayout(content)
            layout.setContentsMargins(22, 18, 22, 20)
            layout.setSpacing(14)
            page_title = QtWidgets.QLabel(title_text)
            page_title.setStyleSheet(
                "font-size:20px; font-weight:700; color:#f2f4f7;")
            page_subtitle = QtWidgets.QLabel(subtitle_text)
            page_subtitle.setWordWrap(True)
            page_subtitle.setStyleSheet(
                "color:#9aa0a6; font-size:12px;")
            layout.addWidget(page_title)
            layout.addWidget(page_subtitle)
            scroll.setWidget(content)
            self.pages.append((key, scroll))
            self.page_layouts[key] = layout
            return layout

        home_page = make_page(
            "home", "Home",
            "Start frame generation, pick a game window and apply presets. "
            "Frame generation and companion upscaling are separate features.")
        frame_page = make_page(
            "frame", "Frame generation",
            "Frame-generation layer options: GPU, generator (including "
            "installed generator plugins), multiplier, fill, activation gate "
            "and video profile.")
        upscaler_page = make_page(
            "upscaler", "Upscaler",
            "Companion openfg-scaler settings: EASU/RCAS baseline, "
            "experimental neural upscaling, model packages and external "
            "frameworks. Use Launch scaler to start it on a game window.")
        overlay_page = make_page(
            "overlay", "Overlay",
            "In-game FPS overlay layout, items and theme.")
        hotkeys_page = make_page(
            "hotkeys", "Hotkeys & OSD",
            "Live OSD helper and global shortcut bindings.")
        diagnostics_page = make_page(
            "diagnostics", "Diagnostics",
            "Benchmark recording, logs and local support bundles.")
        plugins_page = make_page(
            "plugins", "Plugins",
            "External framework plugins and model-package imports.")

        for key, page_scroll in self.pages:
            self.page_stack.addWidget(page_scroll)
        right_layout.addWidget(self.page_stack, 1)

        footer = QtWidgets.QFrame()
        footer.setObjectName("footer")
        footer_layout = QtWidgets.QVBoxLayout(footer)
        footer_layout.setContentsMargins(18, 8, 18, 12)
        footer_layout.setSpacing(6)
        right_layout.addWidget(footer)
        self.setCentralWidget(outer)

        self.nav.currentRowChanged.connect(self._switch_page)
        self.nav.setCurrentRow(0)

        # Master switch
        self.enabled = QtWidgets.QCheckBox(
            "Enable frame generation (auto-start saved games and profiles)")
        self.enabled.setChecked(self.config["enabled"])
        self.enabled.setStyleSheet(
            "font-size:14px; font-weight:600; padding:2px 0;")
        self.enabled.setToolTip(
            "Saved games, automatically detected video players and per-game "
            "profiles start frame generation when they launch. Live window "
            "attach in Games works even when this is off.")
        home_page.addWidget(self.enabled)

        self.summary = QtWidgets.QLabel("")
        self.summary.setWordWrap(True)
        home_page.addWidget(self.summary)

        # Games picker and stored list
        games_group = GroupBox("Games")
        games_layout = QtWidgets.QVBoxLayout(games_group)
        games_layout.addWidget(hint(
            "Click Pick game window, then click the running game or Vulkan "
            "video window. Frame generation starts live for that process and "
            "the game is saved to this list automatically; no need to find "
            "its .exe. Saved games start automatically on later launches when "
            "With frame-generation auto-start enabled, saved entries start "
            "automatically next launch. Right-click a saved entry to set up "
            "its game or video profile, attach it again or remove it. Upscale "
            "window starts the separate companion upscaler for a captured "
            "window."))
        pick_row = QtWidgets.QHBoxLayout()
        pick_row.setSpacing(8)
        self.pick_game_button = QtWidgets.QPushButton("Pick game window…")
        self.pick_game_button.setMinimumHeight(34)
        self.pick_game_button.setToolTip(
            "Hide this window, click the game window (Esc cancels), and "
            "start frame generation for it without restarting the game.")
        self.pick_game_button.clicked.connect(self.pick_game_window)
        self.detach_button = QtWidgets.QPushButton("Stop frame generation")
        self.detach_button.setToolTip(
            "Detach live and return the active game to its native presentation")
        self.detach_button.clicked.connect(self.stop_attached_game)
        self.detach_button.setEnabled(False)
        pick_row.addWidget(self.pick_game_button)
        self.home_upscale_button = QtWidgets.QPushButton("Upscale window…")
        self.home_upscale_button.setMinimumHeight(34)
        self.home_upscale_button.setToolTip(
            "Start the companion openfg-scaler for a game window using the "
            "current Upscaler settings. Opens the capture dialog where you "
            "choose the window and geometry.")
        self.home_upscale_button.clicked.connect(self.open_scaler_launcher)
        pick_row.addWidget(self.home_upscale_button)
        self.scan_steam_button = QtWidgets.QPushButton("Scan Steam library…")
        self.scan_steam_button.setToolTip(
            "Read-only scan of installed Steam/Proton library manifests to "
            "suggest game process names for the saved list. Nothing is added "
            "without confirmation; online anti-cheat games should stay "
            "disabled or use DISABLE_OPENFG=1.")
        self.scan_steam_button.clicked.connect(self.scan_steam_library)
        pick_row.addWidget(self.scan_steam_button)
        pick_row.addWidget(self.detach_button)
        pick_row.addStretch(1)
        games_layout.addLayout(pick_row)

        self.game_status_label = QtWidgets.QLabel("No game attached.")
        self.game_status_label.setWordWrap(True)
        self.game_status_label.setStyleSheet(
            "color:#aab3bf; padding:7px 9px; background:#1a1f26; "
            "border:1px solid #2b333d; border-radius:6px; font-size:12px;")
        games_layout.addWidget(self.game_status_label)

        self.games_list = QtWidgets.QListWidget()
        self.games_list.setMinimumHeight(84)
        self.games_list.setMaximumHeight(170)
        self.games_list.setContextMenuPolicy(QtCore.Qt.CustomContextMenu)
        self.games_list.customContextMenuRequested.connect(
            self.show_game_context_menu)
        self.games_list.itemDoubleClicked.connect(self._game_double_clicked)
        self.games_list.setToolTip(
            "Saved games are added when you pick/attach a window. Right-click "
            "for its profile; double-click to attach a running game.")
        games_layout.addWidget(self.games_list)
        games_layout.addWidget(hint(
            "Stored games live in ~/.config/openfg/games.json. Per-game "
            "profiles are full configs in ~/.config/openfg/profiles/; a "
            "profile overrides the defaults when enabled at the next game "
            "launch."))
        home_page.addWidget(games_group)
        self.refresh_games_list()

        # Presets
        presets = GroupBox("Presets")
        preset_layout = QtWidgets.QGridLayout(presets)
        preset_layout.setHorizontalSpacing(8)
        preset_layout.setVerticalSpacing(8)

        def preset(text, tooltip, callback):
            button = QtWidgets.QPushButton(text)
            button.setMinimumHeight(30)
            button.setToolTip(tooltip)
            button.clicked.connect(callback)
            return button

        preset_layout.addWidget(preset(
            "Efficiency - 2x",
            "2x with the automatic refresh/2 threshold. Above ~82 fps on "
            "165 Hz, generation stays off; cap the game at ~82 for immediate "
            "start and the lowest added frame delay.",
            lambda: self._apply_preset("latency")), 0, 0)
        preset_layout.addWidget(preset(
            "Always 2x",
            "2x on every real frame, full-resolution FFX. No activation "
            "threshold; the presented rate can exceed the display.",
            lambda: self._apply_preset("quality")), 0, 1)
        preset_layout.addWidget(preset(
            "Always 2x · Fast",
            "2x on every real frame, half-resolution flow. About 50% faster "
            "at 1440p with slightly softer edges; it can exceed the display.",
            lambda: self._apply_preset("performance")), 1, 0)
        preset_layout.addWidget(preset(
            "Video · 4x",
            "4x for a Vulkan video player (mpv/gpu-next); adds mpv to the "
            "video profile and enables the cut guard.",
            lambda: self._apply_preset("video")), 1, 1)
        preset_layout.addWidget(preset(
            "Refresh fill · 4x",
            "Fractional pacing: fill to the detected display refresh (up to "
            "4x, averaging between 1x and 4x as the source rate allows), "
            "starting below the refresh in adaptive mode.",
            lambda: self._apply_preset("fill")), 2, 0, 1, 2)
        preset_layout.addWidget(hint(
            "Efficiency uses the display refresh / multiplier threshold. "
            "Refresh fill targets the display refresh with fractional frame "
            "insertion; Always 2x generates on every real frame, even above "
            "the display refresh. Nothing is written until Save."), 3, 0, 1, 2)
        home_page.addWidget(presets)

        # Frame generation settings
        settings = GroupBox("Frame generation")
        settings_layout = QtWidgets.QVBoxLayout(settings)
        form = QtWidgets.QFormLayout()
        form.setFieldGrowthPolicy(QtWidgets.QFormLayout.ExpandingFieldsGrow)

        self.gpu = QtWidgets.QComboBox()
        self.gpu.setEditable(True)
        self.gpu.addItem("Automatic (application's GPU / display card)", "auto")
        for gpu in self.gpus:
            self.gpu.addItem(gpu_label(gpu), gpu["pci"] or gpu["name"])
        self.gpu.setToolTip(
            "GPU that runs interpolation. Automatic uses the application's "
            "display GPU. Cross-GPU: pick the second card's PCI address."
        )
        self.gpu.setSizePolicy(
            QtWidgets.QSizePolicy.Expanding, QtWidgets.QSizePolicy.Fixed)
        self._select_gpu(self.config["gpu"])
        gpu_row = QtWidgets.QHBoxLayout()
        gpu_row.addWidget(self.gpu, 1)
        probe_button = QtWidgets.QPushButton("Probe…")
        probe_button.setToolTip(
            "Run openfg-gpu-probe and show this machine's backend "
            "capabilities.")
        probe_button.clicked.connect(self.run_gpu_probe)
        gpu_row.addWidget(probe_button)
        form.addRow("Frame-generation GPU:", gpu_row)

        self.cross_gpu = QtWidgets.QCheckBox("Generate on a second GPU (DMA-BUF)")
        self.cross_gpu.setChecked(self.config["cross_gpu"])
        self.cross_gpu.setToolTip(
            "Run interpolation on the selected GPU and share frames over "
            "DMA-BUF. Adds two copies and is usually slower than same-GPU."
        )
        self.cross_gpu.toggled.connect(self._cross_gpu_toggled)
        form.addRow("", self.cross_gpu)

        self.multiplier = QtWidgets.QComboBox()
        for value in (2, 3, 4):
            self.multiplier.addItem(
                f"{value}x  ({value - 1} generated frame"
                f"{'s' if value > 2 else ''} per real frame)", value)
        self.multiplier.setSizePolicy(
            QtWidgets.QSizePolicy.Expanding, QtWidgets.QSizePolicy.Fixed)
        index = self.multiplier.findData(self.config["multiplier"])
        self.multiplier.setCurrentIndex(index if index >= 0 else 0)
        self.multiplier.setToolTip(
            "2x inserts one frame and has the lowest delay. 3x/4x insert more "
            "frames before the real one and add display delay."
        )
        form.addRow("Multiplier:", self.multiplier)

        self.fill_fps = FillTargetRow(self.config["fill_fps"])
        self.fill_fps.setToolTip(
            "Fill generated frames to a presented rate (real + generated): "
            "Off, Auto (detected display refresh), or an explicit custom "
            "rate. This is fractional pacing bounded by the multiplier. Can "
            "also be changed live in the OSD."
        )
        form.addRow("Fill target:", self.fill_fps)

        self.generator = QtWidgets.QComboBox()
        populate_generator_combo(self.generator, self.config["generator"])
        self.generator.setSizePolicy(
            QtWidgets.QSizePolicy.Expanding, QtWidgets.QSizePolicy.Fixed)
        self.generator.setToolTip(
            "Use FidelityFX unless you are comparing generators. It includes "
            "the static-UI mask for HUD text; unsupported GPUs fall back to "
            "OpenFG flow. Blend and hold are testing baselines; off keeps the "
            "layer loaded for timing. Installed external generator plugins "
            "appear as Plugin entries (arbitrary native code; install only "
            "trusted plugins)."
        )
        form.addRow("Generator:", self.generator)

        self.performance = QtWidgets.QCheckBox(
            "Performance mode (faster, softer edges)")
        self.performance.setChecked(self.config["performance_mode"])
        self.performance.setToolTip(
            "Half-resolution flow: about 1.03 → 0.52 ms with FFX at 1440p. "
            "Quality stays within run-to-run noise."
        )
        form.addRow("", self.performance)

        self.swapchain_images = QtWidgets.QComboBox()
        for value, label in (
            ("auto", "Auto (skip sRGB swapchains)"),
            ("always", "Always add extra images"),
            ("never", "Never add extra images"),
        ):
            self.swapchain_images.addItem(label, value)
        self.swapchain_images.setSizePolicy(
            QtWidgets.QSizePolicy.Expanding, QtWidgets.QSizePolicy.Fixed)
        index = self.swapchain_images.findData(
            self.config["extra_swapchain_images"])
        self.swapchain_images.setCurrentIndex(index if index >= 0 else 0)
        self.swapchain_images.setToolTip(
            "Extra swapchain images give the layer more free images to "
            "acquire for 3x/4x and fill targets. Auto adds them to non-sRGB "
            "swapchains and leaves sRGB swapchains at the app's requested "
            "count (some native Vulkan games, such as Path of Exile 2, crash "
            "if the count changes). Always is the old behaviour; Never keeps "
            "the requested count everywhere."
        )
        form.addRow("Extra swapchain images:", self.swapchain_images)

        settings_layout.addLayout(form)
        settings_layout.addWidget(hint(
            "FFX falls back to OpenFG flow when the GPU lacks its requirements."))

        frame_page.addWidget(settings)

        # Companion scaler baseline (separate standalone app; no model needed)
        scaler_baseline = GroupBox(
            "Companion scaler baseline · EASU + RCAS")
        scaler_baseline_layout = QtWidgets.QVBoxLayout(scaler_baseline)
        scaler_baseline_layout.addWidget(hint(
            "openfg-scaler is the separate capture/upscale companion app; it "
            "does not affect the frame-generation layer. EASU + RCAS is the "
            "built-in, always-available baseline: no model or special GPU "
            "features are required."))
        baseline_form = QtWidgets.QFormLayout()
        baseline_form.setFieldGrowthPolicy(
            QtWidgets.QFormLayout.ExpandingFieldsGrow)
        self.scaler_backend = QtWidgets.QComboBox()
        for value, label in (
            ("auto", "Auto · Standalone overlay"),
            ("gamescope", "Gamescope compositor (developer prototype)"),
            ("standalone", "Standalone overlay · PipeWire"),
        ):
            self.scaler_backend.addItem(label, value)
        _set_combo_data(self.scaler_backend,
                        str(self.config.get("scaler_backend", "auto")))
        self.scaler_backend.setToolTip(
            "Where the upscaler runs. Auto uses the standalone PipeWire "
            "overlay, which captures the game window and presents a "
            "fullscreen click-through overlay. Gamescope is a parked "
            "developer-only prototype that requires a patched Gamescope "
            "build and launches the game inside its own session.")
        baseline_form.addRow("Backend:", self.scaler_backend)
        self.scaler_baseline_filter = QtWidgets.QComboBox()
        for value, label in (
            ("easu+rcas", "EASU + RCAS (recommended baseline)"),
            ("easu", "EASU only (no RCAS sharpening)"),
            ("passthrough", "Passthrough reference (no upscale)"),
        ):
            self.scaler_baseline_filter.addItem(label, value)
        configured_filter = str(self.config.get("scaler_filter", "easu+rcas"))
        if configured_filter not in ("easu", "easu+rcas", "passthrough"):
            configured_filter = "easu+rcas"
        _set_combo_data(self.scaler_baseline_filter, configured_filter)
        self.scaler_baseline_filter.setToolTip(
            "Filter used by openfg-scaler when the neural opt-in is off. "
            "Passthrough is a native/A-B reference and does not upscale.")
        baseline_form.addRow("Baseline filter:", self.scaler_baseline_filter)

        self.scaler_sharpness = QtWidgets.QDoubleSpinBox()
        self.scaler_sharpness.setRange(0.0, 20.0)
        self.scaler_sharpness.setDecimals(1)
        self.scaler_sharpness.setSingleStep(0.5)
        self.scaler_sharpness.setValue(
            float(self.config.get("scaler_sharpness", 4.0)))
        self.scaler_sharpness.setToolTip(
            "RCAS sharpness on the EASU baseline (0 = maximum sharpening, "
            "20 = softest; default 4). The same baseline runs under the "
            "neural hybrid.")
        baseline_form.addRow("RCAS sharpness:", self.scaler_sharpness)
        scaler_baseline_layout.addLayout(baseline_form)

        scaler_actions = QtWidgets.QHBoxLayout()
        self.scaler_test_button = QtWidgets.QPushButton("Check setup")
        self.scaler_test_button.setToolTip(
            "Run a short headless synthetic test of the selected baseline or "
            "neural path and report whether this PC can start it.")
        self.scaler_test_button.clicked.connect(self.check_scaler_setup)
        scaler_actions.addWidget(self.scaler_test_button)
        self.scaler_launch_button = QtWidgets.QPushButton(
            "Launch scaler…")
        self.scaler_launch_button.setToolTip(
            "Open the companion-scaler launch dialog with capture geometry "
            "and explicit current settings. The portal then asks which game "
            "window to capture.")
        self.scaler_launch_button.clicked.connect(
            self.open_scaler_launcher)
        scaler_actions.addWidget(self.scaler_launch_button)
        scaler_actions.addStretch(1)
        scaler_baseline_layout.addLayout(scaler_actions)
        scaler_baseline_layout.addWidget(hint(
            "Changes apply to newly launched openfg-scaler processes (and to "
            "the next launch from the button above). The layer and running "
            "games are not affected."))
        upscaler_page.addWidget(scaler_baseline)

        # Neural upscaling is a separate, explicit opt-in.
        neural_group = GroupBox(
            "Neural upscaling · experimental opt-in")
        neural_layout = QtWidgets.QVBoxLayout(neural_group)
        neural_layout.setSpacing(8)
        self.scaler_neural_enabled = QtWidgets.QCheckBox(
            "Enable neural / external upscaling (opt-in)")
        self.scaler_neural_enabled.setStyleSheet("font-weight:600;")
        self.scaler_neural_enabled.setChecked(bool(
            self.config.get("scaler_neural_enabled", False)))
        self.scaler_neural_enabled.setToolTip(
            "Off by default. When enabled, openfg-scaler runs the v7 "
            "EASU-anchored residual hybrid on selected 16 px tiles at "
            "2x/3x/4x. It requires a compatible Vulkan GPU and a downloaded "
            "public model package; no weights or game captures are bundled.")
        neural_layout.addWidget(self.scaler_neural_enabled)
        self.scaler_neural_off_hint = hint(
            "Off — openfg-scaler uses the EASU + RCAS baseline above and "
            "loads no neural model or weights. Enable this opt-in to choose "
            "a model package and tune the experimental neural path.")
        neural_layout.addWidget(self.scaler_neural_off_hint)

        self.scaler_neural_panel = QtWidgets.QWidget()
        neural_panel_layout = QtWidgets.QVBoxLayout(self.scaler_neural_panel)
        neural_panel_layout.setContentsMargins(12, 2, 0, 0)
        neural_panel_layout.setSpacing(8)
        neural_panel_layout.addWidget(hint(
            "Experimental and hardware-dependent: needs Vulkan features "
            "checked at launch plus a public model package (model.ofg and a "
            "matching gate JSON), or an installed external framework plugin. "
            "Missing or unsupported files refuse to start the opt-in path or "
            "fall back, leaving the EASU baseline intact. HDR/10-bit paths "
            "stay EASU/RCAS. Stored under [scaler] in conf.toml; restart "
            "openfg-scaler to apply."))

        framework_row = QtWidgets.QHBoxLayout()
        framework_row.addWidget(QtWidgets.QLabel("Framework:"))
        self.scaler_framework = QtWidgets.QComboBox()
        self.scaler_framework.setSizePolicy(
            QtWidgets.QSizePolicy.Expanding, QtWidgets.QSizePolicy.Fixed)
        self.scaler_framework.setToolTip(
            "Native OpenFG Vulkan frameworks keep the zero-copy fast path. "
            "Installed upscaler plugins are user-supplied native code run "
            "through the portable CPU RGBA8 bridge (framework/experiment "
            "path). Import plugins under External frameworks & plugins below.")
        framework_row.addWidget(self.scaler_framework, 1)
        neural_panel_layout.addLayout(framework_row)

        package_row = QtWidgets.QHBoxLayout()
        package_row.addWidget(QtWidgets.QLabel("Installed package:"))
        self.scaler_package = QtWidgets.QComboBox()
        self.scaler_package.setSizePolicy(
            QtWidgets.QSizePolicy.Expanding, QtWidgets.QSizePolicy.Fixed)
        self.scaler_package.setToolTip(
            "Model packages found in the OpenFG models folder "
            "(~/.local/share/openfg/models). Selecting one fills the model "
            "and gate paths below; use Custom to browse elsewhere.")
        package_row.addWidget(self.scaler_package, 1)
        import_models = QtWidgets.QPushButton("Import…")
        import_models.setToolTip(
            "Import a model package folder (model.ofg + gate JSON) into the "
            "OpenFG models folder. Existing packages are not overwritten "
            "without confirmation.")
        import_models.clicked.connect(self.import_scaler_model_package)
        package_row.addWidget(import_models)
        open_models = QtWidgets.QPushButton("Open folder")
        open_models.setToolTip(
            "Open the OpenFG models folder (place downloaded public model "
            "packages here as subfolders containing model.ofg and gate JSON).")
        open_models.clicked.connect(self.open_scaler_models_folder)
        package_row.addWidget(open_models)
        neural_panel_layout.addLayout(package_row)

        model_row = QtWidgets.QHBoxLayout()
        model_row.addWidget(QtWidgets.QLabel("Model (.ofg):"))
        self.scaler_model = QtWidgets.QLineEdit(
            str(self.config.get("scaler_model", "")))
        self.scaler_model.setCursorPosition(0)
        self.scaler_model.setPlaceholderText(
            "path/to/openfg-spatial-2x-v7-residual-synthetic/model.ofg")
        self.scaler_model.setToolTip(
            "Native OpenFG model file from a downloaded public package.")
        model_row.addWidget(self.scaler_model, 1)
        browse_model = QtWidgets.QPushButton("Browse…")
        browse_model.clicked.connect(self.browse_scaler_model)
        model_row.addWidget(browse_model)
        neural_panel_layout.addLayout(model_row)

        gate_row = QtWidgets.QHBoxLayout()
        gate_row.addWidget(QtWidgets.QLabel("Gate (.json):"))
        self.scaler_gate = QtWidgets.QLineEdit(
            str(self.config.get("scaler_gate", "")))
        self.scaler_gate.setCursorPosition(0)
        self.scaler_gate.setPlaceholderText(
            "path/to/.../gate-synthetic-q0.json")
        self.scaler_gate.setToolTip(
            "Tile gate JSON shipped with the matching model package; its "
            "scale must match the model.")
        gate_row.addWidget(self.scaler_gate, 1)
        browse_gate = QtWidgets.QPushButton("Browse…")
        browse_gate.clicked.connect(self.browse_scaler_gate)
        gate_row.addWidget(browse_gate)
        neural_panel_layout.addLayout(gate_row)

        self.scaler_model_status = QtWidgets.QLabel("")
        self.scaler_model_status.setWordWrap(True)
        self.scaler_model_status.setStyleSheet(
            "color:#9aa0a6; font-size:11px;")
        neural_panel_layout.addWidget(self.scaler_model_status)

        neural_form = QtWidgets.QFormLayout()
        neural_form.setFieldGrowthPolicy(
            QtWidgets.QFormLayout.ExpandingFieldsGrow)
        self.scaler_preset = QtWidgets.QComboBox()
        for value, label in (
            ("low-cost", "Low cost · 25% of candidate tiles"),
            ("balanced", "Balanced · 40% of candidate tiles (default)"),
            ("quality", "Quality · 50% of candidate tiles"),
        ):
            self.scaler_preset.addItem(label, value)
        _set_combo_data(self.scaler_preset,
                        self.config.get("scaler_preset", "balanced"))
        self.scaler_preset.setToolTip(
            "Controls how many moving/detailed candidate tiles may receive "
            "neural refinement before the hard area cap. Balanced is the "
            "validated default.")
        neural_form.addRow("Tile budget preset:", self.scaler_preset)

        self.scaler_max_neural_area = QtWidgets.QDoubleSpinBox()
        self.scaler_max_neural_area.setRange(0.0, 100.0)
        self.scaler_max_neural_area.setDecimals(1)
        self.scaler_max_neural_area.setSingleStep(0.5)
        self.scaler_max_neural_area.setSuffix(" %")
        self.scaler_max_neural_area.setValue(
            max(0.0, min(100.0, float(
                self.config.get("scaler_max_neural_area", 0.06)) * 100.0)))
        self.scaler_max_neural_area.setToolTip(
            "Hard cap on the fraction of the frame refined by the neural "
            "model (default 6%). Lower is faster and subtler; higher lets "
            "more tiles use neural detail.")
        neural_form.addRow("Max neural area:", self.scaler_max_neural_area)

        self.scaler_detail_gain = QtWidgets.QDoubleSpinBox()
        self.scaler_detail_gain.setRange(0.0, 4.0)
        self.scaler_detail_gain.setDecimals(2)
        self.scaler_detail_gain.setSingleStep(0.05)
        self.scaler_detail_gain.setValue(
            float(self.config.get("scaler_detail_gain", 1.0)))
        self.scaler_detail_gain.setToolTip(
            "Scales the predicted neural residual before blending (0..4; "
            "default 1.0). Higher values add more neural detail; 1.25 was a "
            "mild LPIPS improvement on GravityMark reference pairs.")
        neural_form.addRow("Detail gain:", self.scaler_detail_gain)

        self.scaler_neural_sharpen = QtWidgets.QDoubleSpinBox()
        self.scaler_neural_sharpen.setRange(0.0, 4.0)
        self.scaler_neural_sharpen.setDecimals(2)
        self.scaler_neural_sharpen.setSingleStep(0.05)
        self.scaler_neural_sharpen.setValue(
            float(self.config.get("scaler_neural_sharpen", 0.0)))
        self.scaler_neural_sharpen.setToolTip(
            "Masked 5-tap unsharp pass inside neural-blended tiles only "
            "(0..4; default 0 = off). 0.5 was a mild quality improvement; "
            "stronger values trade PSNR for crispness.")
        neural_form.addRow("Neural sharpen:", self.scaler_neural_sharpen)

        self.scaler_flicker_weight = QtWidgets.QDoubleSpinBox()
        self.scaler_flicker_weight.setRange(0.0, 100.0)
        self.scaler_flicker_weight.setDecimals(1)
        self.scaler_flicker_weight.setSingleStep(0.5)
        self.scaler_flicker_weight.setValue(
            max(0.0, float(self.config.get("scaler_flicker_weight", 0.0))))
        self.scaler_flicker_weight.setToolTip(
            "Optional temporal high-frequency flicker penalty weight "
            "(0 = off; GravityMark test value 8). Penalises only near-complete "
            "tile flips, leaving normal motion/detail mostly untouched.")
        neural_form.addRow("Flicker weight:", self.scaler_flicker_weight)

        self.scaler_tile_size = QtWidgets.QSpinBox()
        self.scaler_tile_size.setRange(8, 256)
        self.scaler_tile_size.setSingleStep(8)
        self.scaler_tile_size.setSuffix(" px")
        self.scaler_tile_size.setValue(
            max(8, min(256, int(self.config.get("scaler_tile_size", 16)))))
        self.scaler_tile_size.setToolTip(
            "Fine neural tile size in low-resolution pixels (multiple of 8, "
            "default 16; the fine DCT/motion path is tuned for 16).")
        neural_form.addRow("Tile size:", self.scaler_tile_size)
        neural_panel_layout.addLayout(neural_form)

        neural_buttons = QtWidgets.QHBoxLayout()
        reset_neural = QtWidgets.QPushButton("Reset neural defaults")
        reset_neural.setToolTip(
            "Reset preset/tuning controls to the validated neutral defaults; "
            "the model paths and opt-in stay as selected.")
        reset_neural.clicked.connect(self.reset_scaler_neural_defaults)
        neural_buttons.addWidget(reset_neural)
        neural_buttons.addStretch(1)
        neural_panel_layout.addLayout(neural_buttons)
        neural_layout.addWidget(self.scaler_neural_panel)
        upscaler_page.addWidget(neural_group)

        # External framework plugins and import management
        plugins_group = GroupBox("External frameworks and plugins")
        plugins_layout = QtWidgets.QVBoxLayout(plugins_group)
        plugins_layout.addWidget(hint(
            "Plugins are shared libraries implementing the documented OpenFG "
            "upscaler or frame-generator ABI. They run inside OpenFG with the "
            "same privileges and are not sandboxed; install only plugins you "
            "trust. No plugins or third-party weights are bundled. Upscaler "
            "plugins appear in Framework above; generator plugins appear in "
            "the Frame generation Generator list. Installed plugins and model "
            "packages stay local."))
        self.plugins_status = QtWidgets.QLabel("")
        self.plugins_status.setWordWrap(True)
        self.plugins_status.setStyleSheet(
            "color:#aab3bf; background:#1a1f26; border:1px solid #2b333d; "
            "border-radius:6px; padding:7px 9px; font-size:12px;")
        plugins_layout.addWidget(self.plugins_status)
        plugin_buttons = QtWidgets.QHBoxLayout()
        open_plugins = QtWidgets.QPushButton("Open plugins folder")
        open_plugins.setToolTip(
            "Open the user plugin folder "
            "(~/.local/share/openfg/plugins with upscalers/ and generators/).")
        open_plugins.clicked.connect(self.open_plugins_folder)
        plugin_buttons.addWidget(open_plugins)
        import_plugin_button = QtWidgets.QPushButton("Import plugin folder…")
        import_plugin_button.setToolTip(
            "Validate and copy a plugin folder (openfg-plugin.json + shared "
            "library) into the user plugin folder after a trust prompt.")
        import_plugin_button.clicked.connect(self.import_plugin_dialog)
        plugin_buttons.addWidget(import_plugin_button)
        refresh_plugins = QtWidgets.QPushButton("Refresh")
        refresh_plugins.setToolTip("Rescan installed plugins and model packages")
        refresh_plugins.clicked.connect(self.refresh_plugin_views)
        plugin_buttons.addWidget(refresh_plugins)
        plugin_buttons.addStretch(1)
        plugins_layout.addLayout(plugin_buttons)
        plugins_page.addWidget(plugins_group)

        self._scaler_packages = []
        self._refresh_scaler_packages(select_current=True)
        configured_filter = str(
            self.config.get("scaler_filter", "hybrid") or "hybrid")
        self._refresh_scaler_frameworks(configured_filter)
        self._refresh_plugin_status()
        self._scaler_neural_toggled(
            self.scaler_neural_enabled.isChecked())
        self.scaler_neural_enabled.toggled.connect(
            self._scaler_neural_toggled)
        self.scaler_framework.currentIndexChanged.connect(
            self._scaler_framework_changed)
        self.scaler_package.currentIndexChanged.connect(
            self._scaler_package_changed)
        self.scaler_model.textChanged.connect(
            self._update_scaler_model_status)
        self.scaler_gate.textChanged.connect(
            self._update_scaler_model_status)

        # In-game overlay customization
        overlay_group = GroupBox("In-game overlay")
        overlay_layout = QtWidgets.QVBoxLayout(overlay_group)
        overlay_layout.setSpacing(8)
        self.overlay = QtWidgets.QCheckBox(
            "Show the in-game FPS overlay bar")
        self.overlay.setChecked(self.config["overlay"])
        self.overlay.setStyleSheet("font-weight:600;")
        self.overlay.setToolTip(
            "Show the customizable overlay in the game. It can also be "
            "toggled live from the OSD, tray or global hotkey; layout "
            "changes apply when the game starts.")
        overlay_layout.addWidget(self.overlay)

        overlay_form = QtWidgets.QFormLayout()
        overlay_form.setFieldGrowthPolicy(
            QtWidgets.QFormLayout.ExpandingFieldsGrow)
        overlay_form.setVerticalSpacing(8)

        self.overlay_position = QtWidgets.QComboBox()
        for value, label in OVERLAY_POSITIONS:
            self.overlay_position.addItem(label, value)
        index = self.overlay_position.findData(self.config["overlay_position"])
        self.overlay_position.setCurrentIndex(index if index >= 0 else 0)
        self.overlay_position.setToolTip(
            "Anchor corner/edge of the overlay; the margin controls the "
            "distance from the chosen edges.")
        overlay_form.addRow("Position:", self.overlay_position)

        overlay_size_row = QtWidgets.QHBoxLayout()
        self.overlay_size = QtWidgets.QComboBox()
        self.overlay_size.addItem("Auto (frame height)", 0)
        for value in (1, 2, 3, 4):
            self.overlay_size.addItem(f"{value}x", value)
        index = self.overlay_size.findData(self.config["overlay_size"])
        self.overlay_size.setCurrentIndex(index if index >= 0 else 0)
        self.overlay_size.setToolTip(
            "Bitmap pixel scale. Auto keeps the old frame-height-based size.")
        overlay_size_row.addWidget(self.overlay_size, 1)

        self.overlay_margin = QtWidgets.QSpinBox()
        self.overlay_margin.setRange(0, 512)
        self.overlay_margin.setSpecialValueText("Auto")
        self.overlay_margin.setSuffix(" px")
        self.overlay_margin.setValue(self.config["overlay_margin"])
        self.overlay_margin.setToolTip(
            "Margin from the chosen edges. Auto scales with the text size.")
        overlay_size_row.addWidget(self.overlay_margin, 1)
        overlay_form.addRow("Size / margin:", overlay_size_row)

        self.overlay_opacity = QtWidgets.QSpinBox()
        self.overlay_opacity.setRange(0, 100)
        self.overlay_opacity.setSingleStep(5)
        self.overlay_opacity.setSuffix(" %")
        self.overlay_opacity.setValue(self.config["overlay_opacity"])
        self.overlay_opacity.setToolTip(
            "Whole overlay opacity (background and text), from transparent "
            "to fully opaque.")
        overlay_form.addRow("Opacity:", self.overlay_opacity)

        self.overlay_font = QtWidgets.QComboBox()
        self.overlay_font.addItem("Pixel 5x7", "pixel")
        self.overlay_font.addItem("Compact 3x5 (uppercase)", "compact")
        index = self.overlay_font.findData(self.config["overlay_font"])
        self.overlay_font.setCurrentIndex(index if index >= 0 else 0)
        self.overlay_font.setToolTip(
            "Built-in bitmap font used to draw the overlay.")
        overlay_form.addRow("Font:", self.overlay_font)

        self.overlay_detail = QtWidgets.QComboBox()
        self.overlay_detail.addItem("Compact", "compact")
        self.overlay_detail.addItem("Normal", "normal")
        self.overlay_detail.addItem("Detailed", "detailed")
        index = self.overlay_detail.findData(self.config["overlay_detail"])
        self.overlay_detail.setCurrentIndex(index if index >= 0 else 1)
        self.overlay_detail.setToolTip(
            "How much text each selected item prints.")
        overlay_form.addRow("Detail:", self.overlay_detail)

        theme_row = QtWidgets.QHBoxLayout()
        theme_row.setSpacing(6)
        self.overlay_theme = QtWidgets.QComboBox()
        self.overlay_theme.setToolTip(
            "User-made color theme from the OpenFG themes folder, or the "
            "neutral default palette. Theme files are simple TOML files; "
            "see docs/THEMING.md for the format.")
        theme_row.addWidget(self.overlay_theme, 1)
        refresh_themes = QtWidgets.QPushButton("Refresh")
        refresh_themes.setToolTip("Rescan the user themes folder")
        refresh_themes.clicked.connect(self.refresh_overlay_themes)
        themes_button = QtWidgets.QPushButton("Folder…")
        themes_button.setToolTip(
            "Open the user themes folder. Drop a .toml theme file there and "
            "press Refresh.")
        themes_button.clicked.connect(self.open_themes_folder)
        theme_row.addWidget(refresh_themes)
        theme_row.addWidget(themes_button)
        overlay_form.addRow("Theme:", theme_row)
        self.populate_overlay_themes(self.config.get("overlay_theme", "default"))

        self.overlay_single_line = QtWidgets.QCheckBox(
            "Single-line compact bar")
        self.overlay_single_line.setChecked(
            bool(self.config.get("overlay_single_line", False)))
        self.overlay_single_line.setToolTip(
            "Join the selected text items on one line with | separators "
            "instead of one line per item.")
        overlay_form.addRow("", self.overlay_single_line)
        overlay_layout.addLayout(overlay_form)

        overlay_layout.addWidget(hint(
            "Pick items in the order below. Text items stack one per line or "
            "join on one line; graph draws a frametime line. Fewer "
            "items make a smaller bar."))
        items_grid = QtWidgets.QGridLayout()
        items_grid.setHorizontalSpacing(14)
        items_grid.setVerticalSpacing(4)
        selected_items = set(self.config.get("overlay_items", []))
        self.overlay_item_checks = {}
        for index, (item_id, label, tooltip) in enumerate(OVERLAY_ITEMS):
            check = QtWidgets.QCheckBox(label)
            check.setChecked(item_id in selected_items)
            check.setToolTip(tooltip)
            items_grid.addWidget(check, index // 3, index % 3)
            self.overlay_item_checks[item_id] = check
        overlay_layout.addLayout(items_grid)
        self.overlay_preview = OverlayPreview()
        overlay_layout.addWidget(self.overlay_preview)
        self.overlay_preview_caption = hint("")
        overlay_layout.addWidget(self.overlay_preview_caption)
        overlay_actions = QtWidgets.QHBoxLayout()
        self.apply_overlay_button = QtWidgets.QPushButton(
            "Apply layout to active game")
        self.apply_overlay_button.setToolTip(
            "Write these overlay settings to the active game's live control "
            "file so position, opacity, size, font, detail, items and the "
            "overlay toggle update without restarting it. Save also keeps "
            "them in conf.toml for future launches.")
        self.apply_overlay_button.clicked.connect(self.apply_overlay_live)
        overlay_actions.addWidget(self.apply_overlay_button)
        self.overlay_compact_button = QtWidgets.QPushButton(
            "Compact one-line preset")
        self.overlay_compact_button.setToolTip(
            "Set single-line layout, compact detail, compact font, 2x size "
            "and FPS/frametime/overhead/1% low/p99 items.")
        self.overlay_compact_button.clicked.connect(
            self.apply_overlay_compact_preset)
        overlay_actions.addWidget(self.overlay_compact_button)
        overlay_actions.addStretch(1)
        overlay_layout.addLayout(overlay_actions)
        overlay_page.addWidget(overlay_group)

        for combo in (self.overlay_position, self.overlay_font,
                      self.overlay_detail, self.overlay_theme):
            combo.currentIndexChanged.connect(self._update_overlay_preview)
        self.overlay_size.currentIndexChanged.connect(
            self._update_overlay_preview)
        self.overlay_margin.valueChanged.connect(self._update_overlay_preview)
        self.overlay_opacity.valueChanged.connect(
            self._update_overlay_preview)
        self.overlay_single_line.toggled.connect(self._update_overlay_preview)
        for check in self.overlay_item_checks.values():
            check.toggled.connect(self._update_overlay_preview)
        self._update_overlay_preview()

        # Activation gate
        gate = GroupBox("Activation gate")
        gate_layout = QtWidgets.QVBoxLayout(gate)
        self.gate_enabled = QtWidgets.QCheckBox("Enable activation gate")
        self.gate_enabled.setStyleSheet(
            "font-size:14px; font-weight:600; padding:2px 0;")
        self.gate_enabled.setToolTip(
            "When on, generation starts only below the gate and these "
            "settings control it. When off, manual target, presented cap and "
            "fill thresholds are cleared, fill target is disabled, and "
            "generation runs on every real frame.")
        gate_layout.addWidget(self.gate_enabled)
        self.gate_panel = QtWidgets.QWidget()
        gate_panel_layout = QtWidgets.QVBoxLayout(self.gate_panel)
        gate_panel_layout.setContentsMargins(0, 0, 0, 0)
        gate_panel_layout.setSpacing(8)
        gate_form = QtWidgets.QFormLayout()
        gate_form.setFieldGrowthPolicy(QtWidgets.QFormLayout.ExpandingFieldsGrow)

        self.target_fps = QtWidgets.QSpinBox()
        self.target_fps.setRange(0, 1000)
        self.target_fps.setSingleStep(5)
        self.target_fps.setSpecialValueText("Auto")
        self.target_fps.setSuffix(" fps")
        self.target_fps.setSizePolicy(
            QtWidgets.QSizePolicy.Expanding, QtWidgets.QSizePolicy.Fixed)
        self.target_fps.setValue(self.config["target_fps"])
        self.target_fps.setToolTip(
            "Manual source-rate gate: generate only below this native rate. "
            "0 = no manual gate; the presented cap still applies. The "
            "effective gate is min(this, max presented / multiplier). On "
            "165 Hz with 2x, 82.5 source = 165 presented."
        )
        gate_form.addRow("Start below (source):", self.target_fps)

        self.max_presented = QtWidgets.QComboBox()
        self.max_presented.addItem("Off", 0)
        self.max_presented.addItem("Auto (detected display refresh)", -1)
        self.max_presented.addItem("Custom", 1)
        self.max_presented.setToolTip(
            "Presented-rate cap; also sets the automatic source gate = this / "
            "multiplier. Auto reads the display refresh; Off disables the "
            "gate. 165 presented with 2x = 82.5 source."
        )
        self.max_presented_spin = QtWidgets.QSpinBox()
        self.max_presented_spin.setRange(20, 1000)
        self.max_presented_spin.setSingleStep(5)
        self.max_presented_spin.setSuffix(" presented fps")
        screen = QtWidgets.QApplication.primaryScreen()
        refresh = screen.refreshRate() if screen else 0.0
        self.display_refresh = refresh
        self.max_presented_spin.setValue(
            round(refresh) if 20 <= refresh <= 1000 else 165)
        configured_cap = int(self.config["max_presented_fps"])
        if configured_cap == -1:
            self.max_presented.setCurrentIndex(1)
        elif configured_cap >= 20:
            self.max_presented.setCurrentIndex(2)
            self.max_presented_spin.setValue(configured_cap)
        else:
            self.max_presented.setCurrentIndex(0)
        cap_row = QtWidgets.QHBoxLayout()
        cap_row.addWidget(self.max_presented, 1)
        cap_row.addWidget(self.max_presented_spin)
        gate_form.addRow("Max presented FPS:", cap_row)
        self.max_presented_spin.setVisible(self.max_presented.currentData() == 1)

        self.pacing = QtWidgets.QComboBox()
        self.pacing.addItem("Adaptive (wait for a sustained drop)", "adaptive")
        self.pacing.addItem("Capped source (start immediately)", "capped")
        self.pacing.setSizePolicy(
            QtWidgets.QSizePolicy.Expanding, QtWidgets.QSizePolicy.Fixed)
        index = self.pacing.findData(self.config["pacing"])
        self.pacing.setCurrentIndex(index if index >= 0 else 0)
        self.pacing.setToolTip(
            "Adaptive waits for a sustained drop below the target. Capped "
            "starts immediately; cap the game yourself at the source gate."
        )
        gate_form.addRow("Pacing:", self.pacing)

        self.target_note = hint("")
        self.cadence_note = hint("")
        gate_panel_layout.addLayout(gate_form)
        gate_panel_layout.addWidget(self.target_note)
        gate_panel_layout.addWidget(self.cadence_note)
        gate_panel_layout.addWidget(hint(
            "Above the gate, generation is off; below it, generated frames "
            "are inserted. This controls efficiency, not input latency. "
            "2x adds the least display delay; 3x/4x add more."))
        gate_layout.addWidget(self.gate_panel)
        frame_page.addWidget(gate)

        self._gate_restore = None
        gate_on = (int(self.config["target_fps"]) != 0 or
                   int(self.config["max_presented_fps"]) != 0 or
                   int(self.config["fill_fps"]) != 0)
        if gate_on:
            self._gate_restore = (
                int(self.target_fps.value()),
                int(self.max_presented.currentData()),
                int(self.max_presented_spin.value()),
                int(self.fill_fps.value()))
        self._loading_gate = True
        self.gate_enabled.setChecked(gate_on)
        self._loading_gate = False
        self.gate_panel.setVisible(gate_on)
        self.fill_fps.setEnabled(gate_on)
        self.gate_enabled.toggled.connect(self._gate_toggled)

        # Video profile
        video = GroupBox("Video profile")
        video_layout = QtWidgets.QGridLayout(video)
        video_layout.addWidget(hint(
            "Vulkan video players (mpv --vo=gpu-next --gpu-api=vulkan, VLC "
            "with a Vulkan output, etc.) are detected automatically and use "
            "these defaults. A per-game profile can also select video mode."),
            0, 0, 1, 2)

        self.video_multiplier = QtWidgets.QComboBox()
        self.video_multiplier.setSizePolicy(
            QtWidgets.QSizePolicy.Expanding, QtWidgets.QSizePolicy.Fixed)
        for value in (2, 3, 4):
            self.video_multiplier.addItem(f"{value}x", value)
        index = self.video_multiplier.findData(self.config["video_multiplier"])
        self.video_multiplier.setCurrentIndex(index if index >= 0 else 2)
        video_layout.addWidget(QtWidgets.QLabel("Multiplier:"), 1, 0)
        video_layout.addWidget(self.video_multiplier, 1, 1)

        self.video_target_fps = QtWidgets.QSpinBox()
        self.video_target_fps.setSizePolicy(
            QtWidgets.QSizePolicy.Expanding, QtWidgets.QSizePolicy.Fixed)
        self.video_target_fps.setRange(0, 1000)
        self.video_target_fps.setSingleStep(5)
        self.video_target_fps.setSpecialValueText("Always generate")
        self.video_target_fps.setSuffix(" fps")
        self.video_target_fps.setValue(self.config["video_target_fps"])
        video_layout.addWidget(QtWidgets.QLabel("Target FPS:"), 2, 0)
        video_layout.addWidget(self.video_target_fps, 2, 1)

        self.video_performance = QtWidgets.QCheckBox(
            "Performance mode (half-resolution flow)")
        self.video_performance.setChecked(self.config["video_performance_mode"])
        video_layout.addWidget(self.video_performance, 3, 0, 1, 2)

        self.video_safe = QtWidgets.QCheckBox(
            "Scene-cut guard (show the current frame on a hard cut)")
        self.video_safe.setChecked(self.config["video_safe"])
        self.video_safe.setToolTip(
            "Detect unrelated frames and show the current one instead of "
            "blending across a hard cut. Small per-frame cost."
        )
        video_layout.addWidget(self.video_safe, 4, 0, 1, 2)
        video_layout.addWidget(hint(
            "Overrides the game multiplier, target and performance mode for "
            "detected video players. Requires a Vulkan-presenting player; "
            "VLC 3/OpenGL is not visible to the Vulkan layer."
        ), 5, 0, 1, 2)
        frame_page.addWidget(video)

        # Benchmarking and logs
        diagnostics = GroupBox("Benchmarking and logs")
        diagnostics_layout = QtWidgets.QVBoxLayout(diagnostics)
        self.debug = QtWidgets.QCheckBox(
            "Debug logging (per-frame layer log)")
        self.debug.setChecked(self.config["debug"])
        self.debug.setToolTip(
            "Write per-frame layer lines to the log. Set OPENFG_LOG to a "
            "file; otherwise stderr."
        )
        self.present_timing = QtWidgets.QCheckBox(
            "Present timing (benchmarking)")
        self.present_timing.setChecked(self.config["present_timing"])
        self.present_timing.setToolTip(
            "Record present-latency percentiles in the log. It can change "
            "compositor pacing; use for measurement runs only."
        )
        self.benchmark = QtWidgets.QCheckBox(
            "Benchmark mode (CSV + JSON telemetry)")
        self.benchmark.setChecked(self.config["benchmark"])
        self.benchmark.setToolTip(
            "Start benchmark recording automatically when the layer is "
            "active. Writes per-frame CSV samples and a JSON summary with "
            "p50/p95/p99 frame times, 1%/0.1% lows, jitter, overhead and "
            "per-mode buckets. Can also be toggled live for the active game."
        )
        benchmark_path_row = QtWidgets.QHBoxLayout()
        benchmark_path_row.addWidget(QtWidgets.QLabel("Output prefix:"))
        self.benchmark_path = QtWidgets.QLineEdit(
            str(self.config.get("benchmark_path", "")))
        self.benchmark_path.setPlaceholderText(
            "Auto: ~/.local/state/openfg/benchmark/")
        self.benchmark_path.setToolTip(
            "Optional path or prefix for the .csv/.json pair. Leave empty "
            "for a timestamped file under the OpenFG state directory."
        )
        benchmark_path_row.addWidget(self.benchmark_path, 1)
        benchmark_live_row = QtWidgets.QHBoxLayout()
        self.benchmark_live_button = QtWidgets.QPushButton(
            "Start live benchmark")
        self.benchmark_live_button.setToolTip(
            "Toggle benchmark recording for the active game without "
            "restarting it."
        )
        self.benchmark_live_button.setEnabled(False)
        self.benchmark_live_button.clicked.connect(
            self.toggle_live_benchmark)
        benchmark_live_row.addWidget(self.benchmark_live_button)
        benchmark_live_row.addStretch(1)
        diagnostics_layout.addWidget(self.debug)
        diagnostics_layout.addWidget(self.present_timing)
        diagnostics_layout.addWidget(self.benchmark)
        diagnostics_layout.addLayout(benchmark_path_row)
        diagnostics_layout.addLayout(benchmark_live_row)

        diagnostics_layout.addWidget(hint(
            "Support bundle: create a local ZIP for bug reports and community "
            "testing. Nothing is uploaded automatically; preview the files "
            "before creating it. No captures, screenshots, videos, saves or "
            "raw benchmark CSV are included."))
        bundle_grid = QtWidgets.QGridLayout()
        bundle_grid.setHorizontalSpacing(12)
        bundle_grid.setVerticalSpacing(4)
        self.diag_config = QtWidgets.QCheckBox(
            "Include config, saved games and profiles")
        self.diag_config.setChecked(True)
        self.diag_logs = QtWidgets.QCheckBox("Include recent layer log")
        self.diag_logs.setChecked(True)
        self.diag_benchmark = QtWidgets.QCheckBox(
            "Include latest benchmark summary")
        self.diag_benchmark.setChecked(True)
        self.diag_redact = QtWidgets.QCheckBox(
            "Redact home paths, username and hostname")
        self.diag_redact.setChecked(True)
        self.diag_redact_processes = QtWidgets.QCheckBox(
            "Redact game/process names")
        self.diag_redact_processes.setChecked(False)
        bundle_grid.addWidget(self.diag_config, 0, 0)
        bundle_grid.addWidget(self.diag_logs, 0, 1)
        bundle_grid.addWidget(self.diag_benchmark, 1, 0)
        bundle_grid.addWidget(self.diag_redact, 1, 1)
        bundle_grid.addWidget(self.diag_redact_processes, 2, 0, 1, 2)
        diagnostics_layout.addLayout(bundle_grid)
        bundle_actions = QtWidgets.QHBoxLayout()
        self.create_bundle_button = QtWidgets.QPushButton(
            "Create support bundle…")
        self.create_bundle_button.setToolTip(
            "Collect a redacted diagnostics snapshot, preview its files and "
            "create a local ZIP under the OpenFG state folder.")
        self.create_bundle_button.clicked.connect(self.create_support_bundle)
        bundle_actions.addWidget(self.create_bundle_button)
        self.open_bundle_folder_button = QtWidgets.QPushButton(
            "Open bundle folder")
        self.open_bundle_folder_button.setToolTip(
            "Open the folder where support bundles are saved.")
        self.open_bundle_folder_button.clicked.connect(
            self.open_support_bundle_folder)
        bundle_actions.addWidget(self.open_bundle_folder_button)
        bundle_actions.addStretch(1)
        diagnostics_layout.addLayout(bundle_actions)

        diagnostics_layout.addWidget(hint(
            "Present timing adds VK_KHR_present_id/present_wait and can "
            "change compositor pacing. Keep it separate from normal play. "
            "Benchmark files contain timings and process/display metadata only, "
            "no captured frames."))
        diagnostics_page.addWidget(diagnostics)

        # Live OSD and global hotkeys
        live = GroupBox("Live OSD and hotkeys")
        live_layout = QtWidgets.QVBoxLayout(live)
        live_layout.addWidget(hint(
            "OpenFG OSD is a small translucent always-on-top helper that "
            "toggles the overlay, pauses generation and changes the "
            "multiplier/fill/start-below live, without restarting the game. "
            "It is a separate window, not part of the game."))
        hotkey_form = QtWidgets.QFormLayout()
        hotkey_form.setFieldGrowthPolicy(
            QtWidgets.QFormLayout.ExpandingFieldsGrow)
        self.hotkey_edits = {}
        for key, label, tooltip in (
            ("hotkey_toggle_overlay", "Toggle overlay",
             "Show/hide the in-game FPS overlay"),
            ("hotkey_pause_generation", "Pause generation",
             "Pause/resume frame generation without restarting"),
            ("hotkey_toggle_osd", "Open / hide OSD",
             "Show or hide the live control OSD"),
        ):
            row = QtWidgets.QHBoxLayout()
            edit = QtWidgets.QKeySequenceEdit()
            edit.setKeySequence(QtGui.QKeySequence(self.config[key]))
            edit.setToolTip(tooltip + ". Click and press a shortcut; clear to disable.")
            edit.setSizePolicy(
                QtWidgets.QSizePolicy.Expanding, QtWidgets.QSizePolicy.Fixed)
            clear = QtWidgets.QPushButton("Clear")
            clear.setToolTip("Disable this shortcut")
            clear.clicked.connect(lambda checked=False, e=edit: e.clear())
            row.addWidget(edit, 1)
            row.addWidget(clear)
            hotkey_form.addRow(label + ":", row)
            self.hotkey_edits[key] = edit
        live_layout.addLayout(hotkey_form)
        live_layout.addWidget(hint(
            "Global shortcuts are registered by openfg-tray through the "
            "desktop GlobalShortcuts portal (KDE/GNOME Wayland). Leave a "
            "binding empty to disable it. Changes apply when the tray is "
            "running and reloads the saved config."))
        live_actions = QtWidgets.QHBoxLayout()
        osd_button = QtWidgets.QPushButton("Open live OSD")
        osd_button.setToolTip(
            "Show or hide the translucent live control window for the "
            "active game. When opened here it stays attached to this app.")
        osd_button.clicked.connect(lambda: toggle_osd(os.getpid()))
        live_actions.addWidget(osd_button)
        live_actions.addStretch(1)
        live_layout.addLayout(live_actions)
        hotkeys_page.addWidget(live)

        # Status and buttons
        self.status = QtWidgets.QLabel("")
        self.status.setWordWrap(True)
        footer_layout.addWidget(self.status)

        buttons = QtWidgets.QHBoxLayout()
        buttons.setSpacing(8)
        reload_button = QtWidgets.QPushButton("Revert")
        reload_button.setToolTip(
            "Discard unsaved changes and reload the config file from disk.")
        reload_button.clicked.connect(self.reload)
        validate_button = QtWidgets.QPushButton("Check")
        validate_button.setToolTip(
            "Check the current values without saving or applying them.")
        validate_button.clicked.connect(self.validate)
        show_button = QtWidgets.QPushButton("Show config")
        show_button.setToolTip(
            "Show the effective configuration as openfg-cli reads it.")
        show_button.clicked.connect(self.show_config)
        launch_button = QtWidgets.QPushButton("Launch options")
        launch_button.setToolTip(
            "Show copyable launch options for Steam and other launchers.")
        launch_button.clicked.connect(self.show_launch_options)
        profiles_button = QtWidgets.QPushButton("Profiles")
        profiles_button.setToolTip(
            "Save the current settings as a per-game profile.")
        profiles_button.clicked.connect(self.show_profiles)
        open_button = QtWidgets.QPushButton("Open folder")
        open_button.setToolTip("Open the folder containing conf.toml.")
        open_button.clicked.connect(self.open_config_folder)
        self.cli_button = QtWidgets.QPushButton("Switch to CLI")
        self.cli_button.setToolTip(
            "Open the interactive terminal control panel in a terminal "
            "window and hide this window. Use 'Switch to OpenFG Control "
            "(GUI)' in the CLI menu to return here.")
        self.cli_button.clicked.connect(self.switch_to_cli)
        save_button = QtWidgets.QPushButton("Save")
        save_button.setToolTip(
            "Write the config file, then validate the saved file.")
        save_button.setDefault(True)
        save_button.clicked.connect(self.save)
        buttons.addWidget(reload_button)
        buttons.addWidget(validate_button)
        buttons.addWidget(show_button)
        buttons.addWidget(launch_button)
        buttons.addWidget(profiles_button)
        buttons.addWidget(open_button)
        buttons.addWidget(self.cli_button)
        buttons.addStretch(1)
        buttons.addWidget(save_button)
        footer_layout.addLayout(buttons)

        for page_layout in self.page_layouts.values():
            page_layout.addStretch(1)
        self._wrap_tooltips()

        # Live state
        for signal in (
            self.enabled.toggled,
            self.cross_gpu.toggled,
            self.performance.toggled,
            self.generator.currentIndexChanged,
            self.pacing.currentIndexChanged,
            self.target_fps.valueChanged,
            self.max_presented_spin.valueChanged,
            self.multiplier.currentIndexChanged,
            self.fill_fps.changed,
            self.gpu.currentIndexChanged,
            self.gpu.editTextChanged,
            self.video_multiplier.currentIndexChanged,
            self.video_safe.toggled,
        ):
            signal.connect(self._update_summary)
        self.target_fps.valueChanged.connect(self._update_target_note)
        self.fill_fps.changed.connect(self._update_target_note)
        self.max_presented.currentIndexChanged.connect(self._update_cap_state)
        self.max_presented_spin.valueChanged.connect(self._update_target_note)
        self.multiplier.currentIndexChanged.connect(self._update_target_note)
        self.pacing.currentIndexChanged.connect(self._update_target_note)
        self._update_target_note()
        self._update_summary()
        self._config_stamp = config_stamp()
        self._config_conflict_stamp = None
        self._live_timer.start()
        self._refresh_live_status()

    def _switch_page(self, index: int) -> None:
        if not hasattr(self, "page_stack"):
            return
        if 0 <= index < self.page_stack.count():
            self.page_stack.setCurrentIndex(index)

    def _wrap_tooltips(self) -> None:
        for widget in self.findChildren(QtWidgets.QWidget):
            text = widget.toolTip()
            if text:
                widget.setToolTip(wrap_tooltip(text))

    def _refresh_scaler_frameworks(self, selected: str | None = None) -> None:
        if not hasattr(self, "scaler_framework"):
            return
        combo = self.scaler_framework
        if selected is None:
            selected = combo.currentData() if combo.count() else "hybrid"
        selected = str(selected or "hybrid")
        if selected not in ("hybrid", "neural") and not selected.startswith(
                "plugin:"):
            selected = "hybrid"
        combo.blockSignals(True)
        combo.clear()
        combo.addItem(
            "OpenFG native hybrid · EASU residual (.ofg v2)", "hybrid")
        combo.addItem(
            "OpenFG native spatial · .ofg v1 (legacy)", "neural")
        for plugin in discover_plugins("upscaler"):
            combo.addItem(
                f"Plugin: {plugin['name']} ({plugin['id']})",
                "plugin:" + plugin["id"])
        index = combo.findData(selected)
        if index < 0 and selected.startswith("plugin:"):
            combo.addItem(f"{selected} (not installed)", selected)
            index = combo.count() - 1
        combo.setCurrentIndex(index if index >= 0 else 0)
        combo.blockSignals(False)

    def _scaler_framework_changed(self, _index: int) -> None:
        self._update_scaler_model_status()

    def _refresh_plugin_status(self) -> None:
        if not hasattr(self, "plugins_status"):
            return
        upscalers = discover_plugins("upscaler")
        generators = discover_plugins("generator")
        parts = []
        if upscalers:
            parts.append("upscalers: " + ", ".join(
                f"{p['id']} ({p['name']})" for p in upscalers))
        if generators:
            parts.append("generators: " + ", ".join(
                f"{p['id']} ({p['name']})" for p in generators))
        summary = ("Installed plugins: " + " · ".join(parts)) if parts else (
            "No external plugins installed.")
        self.plugins_status.setText(
            f"{summary}\nFolders: {short_path(plugins_dir())} · "
            f"{len(upscalers)} upscaler, {len(generators)} generator plugin(s)")

    def refresh_plugin_views(self) -> None:
        self._refresh_scaler_packages(select_current=True)
        self._refresh_scaler_frameworks(
            self.scaler_framework.currentData() if hasattr(
                self, "scaler_framework") else None)
        if hasattr(self, "generator"):
            populate_generator_combo(
                self.generator, self.generator.currentData() or "ffx")
        self._refresh_plugin_status()
        self._update_scaler_model_status()

    def open_plugins_folder(self) -> None:
        directory = plugins_dir()
        try:
            for kind_dir in ("upscalers", "generators"):
                (directory / kind_dir).mkdir(parents=True, exist_ok=True)
        except OSError as error:
            self._set_status(f"Cannot create {directory}: {error}", True)
            return
        QtGui.QDesktopServices.openUrl(
            QtCore.QUrl.fromLocalFile(str(directory)))

    def import_plugin_dialog(self) -> None:
        source = QtWidgets.QFileDialog.getExistingDirectory(
            self, "Choose plugin folder", str(Path.home()))
        if not source:
            return
        answer = QtWidgets.QMessageBox.question(
            self, "Import plugin",
            "External plugins are native code that runs inside OpenFG with "
            "your user privileges and is not sandboxed. Only import plugins "
            "from sources you trust.\n\n"
            "The plugin folder is validated and copied into the local OpenFG "
            "plugins folder. Continue?",
            QtWidgets.QMessageBox.Yes | QtWidgets.QMessageBox.No,
            QtWidgets.QMessageBox.No)
        if answer != QtWidgets.QMessageBox.Yes:
            return
        try:
            try:
                info = import_plugin(Path(source), overwrite=False)
            except FileExistsError as error:
                replace = QtWidgets.QMessageBox.question(
                    self, "Replace plugin",
                    f"{error}\n\nReplace the installed plugin?",
                    QtWidgets.QMessageBox.Yes | QtWidgets.QMessageBox.No,
                    QtWidgets.QMessageBox.No)
                if replace != QtWidgets.QMessageBox.Yes:
                    return
                info = import_plugin(Path(source), overwrite=True)
        except (OSError, ValueError) as error:
            self._set_status(f"Cannot import plugin: {error}", True)
            return
        self.refresh_plugin_views()
        self._set_status(
            f"Imported {info['kind']} plugin '{info['id']}' "
            f"({info['name']}). Select it in the matching framework/generator "
            "list, then Save.")

    def import_scaler_model_package(self) -> None:
        source = QtWidgets.QFileDialog.getExistingDirectory(
            self, "Choose model package folder", str(Path.home()))
        if not source:
            return
        try:
            try:
                package = import_model_package(Path(source), overwrite=False)
            except FileExistsError as error:
                replace = QtWidgets.QMessageBox.question(
                    self, "Replace model package",
                    f"{error}\n\nReplace the installed model package?",
                    QtWidgets.QMessageBox.Yes | QtWidgets.QMessageBox.No,
                    QtWidgets.QMessageBox.No)
                if replace != QtWidgets.QMessageBox.Yes:
                    return
                package = import_model_package(Path(source), overwrite=True)
        except (OSError, ValueError) as error:
            self._set_status(f"Cannot import model package: {error}", True)
            return
        self._scaler_packages = discover_model_packages()
        self._refresh_scaler_packages(select_current=True)
        directory = str(package["directory"])
        index = self.scaler_package.findData(directory)
        if index >= 0:
            self.scaler_package.setCurrentIndex(index)
        self._update_scaler_model_status()
        self._set_status(
            f"Imported model package '{package['name']}' into "
            f"{short_path(package['directory'].parent)}. It is selected in "
            "Framework above.")

    def _scaler_neural_toggled(self, checked: bool) -> None:
        if not hasattr(self, "scaler_neural_panel"):
            return
        self.scaler_neural_panel.setVisible(bool(checked))
        self.scaler_neural_off_hint.setVisible(not checked)
        self.scaler_baseline_filter.setEnabled(not checked)
        self._update_scaler_model_status()

    def _refresh_scaler_packages(self, select_current: bool = False) -> None:
        if not hasattr(self, "scaler_package"):
            return
        self._scaler_packages = discover_model_packages()
        combo = self.scaler_package
        combo.blockSignals(True)
        combo.clear()
        if not self._scaler_packages:
            combo.addItem(
                "No packages in models folder — browse below", "")
        else:
            combo.addItem("Choose an installed package…", "")
            for package in self._scaler_packages:
                scale = package.get("scale")
                prefix = f"{scale}x · " if scale else ""
                combo.addItem(f"{prefix}{package['name']}",
                              str(package["directory"]))
        combo.addItem("Custom / browse below…", "__custom__")
        if select_current:
            model_text = self.scaler_model.text().strip()
            parent = (str(Path(model_text).expanduser().parent)
                      if model_text else "")
            index = combo.findData(parent) if parent else -1
            if index < 0:
                index = combo.findData("__custom__")
            combo.setCurrentIndex(max(0, index))
        combo.blockSignals(False)

    def _scaler_package_changed(self, _index: int) -> None:
        directory = self.scaler_package.currentData()
        if not directory or directory == "__custom__":
            return
        for package in self._scaler_packages:
            if str(package["directory"]) == directory:
                self.scaler_model.setText(str(package["model"]))
                self.scaler_model.setCursorPosition(0)
                if package.get("gate") is not None:
                    self.scaler_gate.setText(str(package["gate"]))
                    self.scaler_gate.setCursorPosition(0)
                break

    def _update_scaler_model_status(self, *_args) -> None:
        if not hasattr(self, "scaler_model_status"):
            return
        filter_value = (self.scaler_framework.currentData()
                        if hasattr(self, "scaler_framework") else "hybrid")
        filter_value = str(filter_value or "hybrid")
        if filter_value.startswith("plugin:"):
            plugin_id = filter_value[7:]
            plugin = find_plugin("upscaler", plugin_id)
            if plugin is None:
                text = (
                    f"Plugin '{plugin_id}' is not installed. Import it under "
                    "External frameworks & plugins or choose another "
                    "framework.")
                color = "#e06c75"
            else:
                details = []
                if plugin.get("version"):
                    details.append(f"v{plugin['version']}")
                if plugin.get("scale"):
                    details.append(f"{plugin['scale']}x")
                if plugin.get("license"):
                    details.append(plugin["license"])
                suffix = (" · " + " · ".join(details)) if details else ""
                text = (
                    f"Plugin: {plugin['name']} ({plugin_id}){suffix} — "
                    "external framework over the portable CPU RGBA8 bridge; "
                    "model/gate paths are passed as plugin options.")
                color = "#7ec699"
            self.scaler_model_status.setText(text)
            self.scaler_model_status.setStyleSheet(
                f"color:{color}; font-size:11px;")
            return
        needs_gate = filter_value == "hybrid"
        model_text = self.scaler_model.text().strip()
        gate_text = self.scaler_gate.text().strip()
        color = "#9aa0a6"
        if not model_text and not (needs_gate and gate_text):
            text = (
                "No model selected. Put downloaded public packages in "
                f"{short_path(models_dir())} (subfolders with model.ofg and "
                "gate JSON) or browse to the files.")
        elif not model_text or (needs_gate and not gate_text):
            missing = "model (.ofg)" if not model_text else "gate (.json)"
            text = f"Select the {missing} file to complete the package."
            color = "#e0b05a"
        else:
            details = scaler_model_details(model_text, gate_text)
            missing = []
            if not details["model_exists"]:
                missing.append(f"model {short_path(details['model'])}")
            if needs_gate and not details["gate_exists"]:
                missing.append(f"gate {short_path(details['gate'])}")
            if missing:
                text = "Missing file: " + " · ".join(missing)
                color = "#e06c75"
            else:
                parts = []
                scale = details.get("scale")
                if scale:
                    parts.append(f"Detected {scale}x package")
                if details.get("name"):
                    parts.append(details["name"])
                if details.get("version"):
                    parts.append(details["version"])
                size_kb = max(1, details["model"].stat().st_size // 1024)
                gate_suffix = (
                    f" · gate {details['gate'].name}"
                    if needs_gate and details.get("gate") else "")
                suffix = f"model {size_kb} KB{gate_suffix}"
                if parts:
                    text = " · ".join(parts) + " — " + suffix
                else:
                    text = f"Model found — {suffix}"
                if not scale:
                    text += (" · scale not reported in metadata; make sure "
                             "input/output match the model")
                    color = "#e0b05a"
                else:
                    color = "#7ec699"
        self.scaler_model_status.setText(text)
        self.scaler_model_status.setStyleSheet(
            f"color:{color}; font-size:11px;")

    def browse_scaler_model(self) -> None:
        start = models_dir()
        model_text = self.scaler_model.text().strip()
        if model_text:
            parent = Path(model_text).expanduser().parent
            if parent.is_dir():
                start = parent
        path, _ = QtWidgets.QFileDialog.getOpenFileName(
            self, "Choose neural model", str(start),
            "OpenFG neural model (*.ofg);;All files (*)")
        if not path:
            return
        self.scaler_model.setText(path)
        self.scaler_model.setCursorPosition(0)
        package = inspect_model_package(Path(path).parent)
        if (package is not None and package.get("gate") is not None and
                Path(path).name == "model.ofg"):
            self.scaler_gate.setText(str(package["gate"]))
            self.scaler_gate.setCursorPosition(0)
        self._refresh_scaler_packages(select_current=True)

    def browse_scaler_gate(self) -> None:
        start = models_dir()
        model_text = self.scaler_model.text().strip()
        if model_text:
            parent = Path(model_text).expanduser().parent
            if parent.is_dir():
                start = parent
        path, _ = QtWidgets.QFileDialog.getOpenFileName(
            self, "Choose tile gate", str(start),
            "Gate JSON (*.json);;All files (*)")
        if not path:
            return
        self.scaler_gate.setText(path)
        self.scaler_gate.setCursorPosition(0)

    def open_scaler_models_folder(self) -> None:
        directory = models_dir()
        try:
            directory.mkdir(parents=True, exist_ok=True)
        except OSError as error:
            self._set_status(
                f"Cannot create {directory}: {error}", True)
            return
        QtGui.QDesktopServices.openUrl(
            QtCore.QUrl.fromLocalFile(str(directory)))

    def reset_scaler_neural_defaults(self) -> None:
        _set_combo_data(self.scaler_preset, "balanced")
        self.scaler_max_neural_area.setValue(6.0)
        self.scaler_detail_gain.setValue(1.0)
        self.scaler_neural_sharpen.setValue(0.0)
        self.scaler_flicker_weight.setValue(0.0)
        self.scaler_tile_size.setValue(16)
        self._set_status(
            "Neural tuning reset to defaults. Use Save to keep them.")

    def _collect_scaler(self) -> dict:
        neural = self.scaler_neural_enabled.isChecked()
        return {
            "scaler_backend": self.scaler_backend.currentData(),
            "scaler_neural_enabled": neural,
            "scaler_filter": (
                self.scaler_framework.currentData() if neural
                else self.scaler_baseline_filter.currentData()),
            "scaler_preset": self.scaler_preset.currentData(),
            "scaler_tile_size": int(self.scaler_tile_size.value()),
            "scaler_sharpness": float(self.scaler_sharpness.value()),
            "scaler_detail_gain": float(self.scaler_detail_gain.value()),
            "scaler_neural_sharpen": float(
                self.scaler_neural_sharpen.value()),
            "scaler_flicker_weight": float(
                self.scaler_flicker_weight.value()),
            "scaler_max_neural_area": round(
                float(self.scaler_max_neural_area.value()) / 100.0, 6),
            "scaler_model": self.scaler_model.text().strip(),
            "scaler_gate": self.scaler_gate.text().strip(),
        }

    def _load_scaler_config(self) -> None:
        if not hasattr(self, "scaler_neural_enabled"):
            return
        c = self.config
        if hasattr(self, "scaler_backend"):
            _set_combo_data(self.scaler_backend,
                            str(c.get("scaler_backend", "auto")))
        configured_filter = str(c.get("scaler_filter", "easu+rcas"))
        baseline_filter = configured_filter
        if baseline_filter not in ("easu", "easu+rcas", "passthrough"):
            baseline_filter = "easu+rcas"
        _set_combo_data(self.scaler_baseline_filter, baseline_filter)
        framework_filter = configured_filter
        if (framework_filter not in ("hybrid", "neural") and
                not framework_filter.startswith("plugin:")):
            framework_filter = "hybrid"
        self._refresh_scaler_frameworks(framework_filter)
        self.scaler_sharpness.setValue(
            float(c.get("scaler_sharpness", 4.0)))
        self.scaler_neural_enabled.blockSignals(True)
        self.scaler_neural_enabled.setChecked(
            bool(c.get("scaler_neural_enabled", False)))
        self.scaler_neural_enabled.blockSignals(False)
        self.scaler_model.setText(str(c.get("scaler_model", "")))
        self.scaler_model.setCursorPosition(0)
        self.scaler_gate.setText(str(c.get("scaler_gate", "")))
        self.scaler_gate.setCursorPosition(0)
        _set_combo_data(self.scaler_preset,
                        c.get("scaler_preset", "balanced"))
        self.scaler_max_neural_area.setValue(max(0.0, min(100.0, float(
            c.get("scaler_max_neural_area", 0.06)) * 100.0)))
        self.scaler_detail_gain.setValue(
            float(c.get("scaler_detail_gain", 1.0)))
        self.scaler_neural_sharpen.setValue(
            float(c.get("scaler_neural_sharpen", 0.0)))
        self.scaler_flicker_weight.setValue(max(0.0, float(
            c.get("scaler_flicker_weight", 0.0))))
        self.scaler_tile_size.setValue(
            max(8, min(256, int(c.get("scaler_tile_size", 16)))))
        self._refresh_scaler_packages(select_current=True)
        self._refresh_plugin_status()
        self._scaler_neural_toggled(
            self.scaler_neural_enabled.isChecked())

    def check_scaler_setup(self) -> None:
        config = self._collect()
        if not self._validate_widgets(config):
            return
        QtWidgets.QApplication.setOverrideCursor(
            QtCore.Qt.CursorShape.WaitCursor)
        try:
            ok, text = run_scaler_check(config)
        finally:
            QtWidgets.QApplication.restoreOverrideCursor()
        box = QtWidgets.QMessageBox(self)
        box.setWindowTitle("Scaler setup check")
        box.setIcon(QtWidgets.QMessageBox.Information if ok
                    else QtWidgets.QMessageBox.Warning)
        filter_value = str(config.get("scaler_filter", ""))
        if not config.get("scaler_neural_enabled"):
            mode = "EASU + RCAS baseline"
        elif filter_value.startswith("plugin:"):
            mode = f"upscaler plugin {filter_value[7:]}"
        elif filter_value == "neural":
            mode = "native spatial .ofg"
        else:
            mode = "neural hybrid"
        backend = resolve_scaler_backend(config)
        backend_label = ("Gamescope compositor" if backend == "gamescope"
                         else "standalone overlay")
        box.setText(
            f"Setup test passed for {mode} ({backend_label})." if ok else
            f"Setup test failed for {mode} ({backend_label}).")
        box.setDetailedText(text)
        box.exec()

    def open_scaler_launcher(self) -> None:
        dialog = ScalerLaunchDialog(self, self._collect())
        if dialog.exec() != QtWidgets.QDialog.Accepted:
            return
        log_text = (short_path(dialog.log_path)
                    if dialog.log_path is not None else "scaler.log")
        if getattr(dialog, "launched_backend", "standalone") == "gamescope":
            self._set_status(
                f"Launched Gamescope scaler session (pid "
                f"{dialog.launched_pid}). Log: {log_text}")
        else:
            self._set_status(
                f"Launched openfg-scaler (pid {dialog.launched_pid}). Pick the "
                f"game window in the portal prompt. Log: {log_text}")

    def _gate_toggled(self, checked: bool) -> None:
        if self._loading_gate:
            return
        if checked:
            if self._gate_restore:
                target, mode, spin, fill = self._gate_restore
                self.target_fps.setValue(int(target))
                self.max_presented.setCurrentIndex(
                    max(0, self.max_presented.findData(mode)))
                self.max_presented_spin.setValue(int(spin))
                self.fill_fps.setValue(int(fill))
            else:
                self.target_fps.setValue(0)
                self.max_presented.setCurrentIndex(
                    self.max_presented.findData(-1))
            self._gate_restore = (
                int(self.target_fps.value()),
                int(self.max_presented.currentData()),
                int(self.max_presented_spin.value()),
                int(self.fill_fps.value()))
            self.gate_panel.setVisible(True)
            self.fill_fps.setEnabled(True)
        else:
            self._gate_restore = (
                int(self.target_fps.value()),
                int(self.max_presented.currentData()),
                int(self.max_presented_spin.value()),
                int(self.fill_fps.value()))
            self.target_fps.setValue(0)
            self.max_presented.setCurrentIndex(self.max_presented.findData(0))
            self.fill_fps.setValue(0)
            self.gate_panel.setVisible(False)
            self.fill_fps.setEnabled(False)
        self._update_target_note()
        self._update_summary()

    def _apply_gate(self, enabled: bool, target: int = 0,
                    max_mode: int | None = None,
                    max_spin: int | None = None) -> None:
        self._loading_gate = True
        self.gate_enabled.setChecked(bool(enabled))
        self._loading_gate = False
        if enabled:
            self.target_fps.setValue(int(target))
            if max_mode is not None:
                self.max_presented.setCurrentIndex(
                    max(0, self.max_presented.findData(max_mode)))
            if max_spin is not None:
                self.max_presented_spin.setValue(int(max_spin))
            self._gate_restore = (
                int(self.target_fps.value()),
                int(self.max_presented.currentData()),
                int(self.max_presented_spin.value()),
                int(self.fill_fps.value()))
            self.fill_fps.setEnabled(True)
        else:
            self._gate_restore = None
            self.target_fps.setValue(0)
            self.max_presented.setCurrentIndex(self.max_presented.findData(0))
            self.fill_fps.setValue(0)
            self.fill_fps.setEnabled(False)
        self.gate_panel.setVisible(bool(enabled))
        self._update_target_note()
        self._update_summary()

    # ---- games list, live attach and profiles ---------------------------

    def refresh_games_list(self) -> None:
        if not hasattr(self, "games_list"):
            return
        self.games_list.clear()
        for game in openfg_games.load_games():
            process = game["process"]
            profile = openfg_games.has_profile(process)
            label = process
            title = game.get("title", "")
            if title and title.lower() != process.lower():
                label = f"{title}  ·  {process}"
            if openfg_games.is_video_process(process):
                label += "   [video]"
            if profile:
                label += "   [profile]"
            item = QtWidgets.QListWidgetItem(label)
            item.setData(QtCore.Qt.UserRole, game)
            tip = process
            if game.get("path"):
                tip += f"\n{game['path']}"
            if profile:
                tip += ("\nProfile: " +
                        short_path(openfg_games.profile_path_for(process)))
            item.setToolTip(tip)
            self.games_list.addItem(item)
        self._games_stamp = self._games_file_stamp()

    @staticmethod
    def _games_file_stamp():
        try:
            info = openfg_games.games_path().stat()
        except OSError:
            return None
        return (info.st_mtime_ns, info.st_size)

    def scan_steam_library(self) -> None:
        existing = [game.get("process", "")
                    for game in openfg_games.load_games()]
        QtWidgets.QApplication.setOverrideCursor(QtCore.Qt.WaitCursor)
        try:
            entries = openfg_steam.discover_games(existing)
        except Exception as error:
            QtWidgets.QApplication.restoreOverrideCursor()
            self._set_status(f"Steam scan failed: {error}", True)
            return
        QtWidgets.QApplication.restoreOverrideCursor()
        if not entries:
            QtWidgets.QMessageBox.information(
                self, "Scan Steam library",
                "No installed Steam games with a likely .exe executable were "
                "found. The scan is read-only and uses standard Steam library "
                "folders (or OPENFG_STEAM_DIRS).")
            return
        dialog = SteamScanDialog(self, entries)
        if dialog.exec() != QtWidgets.QDialog.Accepted:
            return
        selected = dialog.selected
        anti_cheat = [entry for entry in selected if entry["anti_cheat"]]
        if anti_cheat:
            names = "\n".join(
                f"- {entry['title']} ({', '.join(entry['anti_cheat'])})"
                for entry in anti_cheat)
            answer = QtWidgets.QMessageBox.question(
                self, "Anti-cheat warning",
                "The selected games contain anti-cheat components:\n"
                f"{names}\n\nOpenFG is a Vulkan layer and should not be used "
                "in online/anti-cheat games. Leave those games disabled or "
                "launch them with DISABLE_OPENFG=1.\n\nAdd them to the saved "
                "list anyway?",
                QtWidgets.QMessageBox.Yes | QtWidgets.QMessageBox.No,
                QtWidgets.QMessageBox.No)
            if answer != QtWidgets.QMessageBox.Yes:
                return
        for entry in selected:
            openfg_games.remember_game(
                entry["process"], entry["title"], entry["exe_path"])
        self.refresh_games_list()
        self._set_status(
            f"Added {len(selected)} Steam game(s) to the saved list. "
            "Right-click an entry to set up a profile; online/anti-cheat "
            "games should stay disabled or use DISABLE_OPENFG=1.")

    def _game_double_clicked(self, item) -> None:
        game = item.data(QtCore.Qt.UserRole)
        if isinstance(game, dict):
            self.attach_stored_game(game)

    def show_game_context_menu(self, position) -> None:
        item = self.games_list.itemAt(position)
        if item is None:
            return
        game = item.data(QtCore.Qt.UserRole)
        if not isinstance(game, dict):
            return
        profile = openfg_games.has_profile(game["process"])
        menu = QtWidgets.QMenu(self)
        edit = menu.addAction("Set up profile…" if not profile else "Edit profile…")
        video_edit = None
        if not profile and not openfg_games.is_video_process(game["process"]):
            video_edit = menu.addAction("Set up video profile…")
        attach = menu.addAction("Attach running game")
        export = menu.addAction("Export profile…") if profile else None
        menu.addSeparator()
        remove = menu.addAction("Remove from list")
        delete = menu.addAction("Delete profile") if profile else None
        chosen = menu.exec(self.games_list.mapToGlobal(position))
        if chosen == edit:
            self.open_profile_editor(game)
        elif video_edit is not None and chosen == video_edit:
            self.open_profile_editor(game, video_hint=True)
        elif export is not None and chosen == export:
            self.export_profile_dialog(
                game["process"], game.get("title", ""))
        elif chosen == attach:
            self.attach_stored_game(game)
        elif chosen == remove:
            openfg_games.remove_game(game["process"])
            self.refresh_games_list()
            self._set_status(f"Removed {game['process']} from the games list.")
        elif delete is not None and chosen == delete:
            answer = QtWidgets.QMessageBox.question(
                self, "Delete profile",
                f"Delete the profile for {game['process']}?",
                QtWidgets.QMessageBox.Yes | QtWidgets.QMessageBox.No)
            if answer != QtWidgets.QMessageBox.Yes:
                return
            try:
                openfg_games.profile_path_for(game["process"]).unlink()
            except FileNotFoundError:
                pass
            except OSError as error:
                self._set_status(f"Cannot delete profile: {error}", True)
                return
            self.refresh_games_list()
            self._set_status(f"Deleted profile for {game['process']}.")

    def open_profile_editor(self, game: dict, video_hint: bool = False) -> None:
        dialog = ProfileDialog(self, game, self._collect(), video_hint=video_hint)
        dialog.exec()
        self.refresh_games_list()
        if dialog.deleted:
            self._set_status(f"Deleted profile for {game['process']}.")
        elif dialog.result() == QtWidgets.QDialog.Accepted:
            self._set_status(
                f"Saved profile for {game['process']}; it applies at the "
                "next game launch.")

    def _validate_profile_config(self, config: dict) -> tuple[bool, str]:
        if not config.get("overlay_items"):
            return False, "Select at least one overlay item."
        if int(config.get("target_fps", 0)) != 0 and \
                int(config.get("target_fps", 0)) < 20:
            return False, "Start below must be 0 (auto) or at least 20 fps."
        if int(config.get("video_target_fps", 0)) != 0 and \
                int(config.get("video_target_fps", 0)) < 20:
            return False, "Video target FPS must be 0 or at least 20 fps."
        try:
            with tempfile.TemporaryDirectory(prefix="openfg-profile-") as temp:
                probe = Path(temp) / "profile.toml"
                save_config_to(probe, config)
                ok, message = run_cli_validate(probe)
            return ok, message
        except (OSError, TypeError, ValueError, KeyError) as error:
            return False, f"Cannot validate profile: {error}"

    def export_profile_dialog(self, process: str, title: str = "",
                              config: dict | None = None,
                              parent=None) -> bool:
        owner = parent or self
        if config is None:
            path = openfg_games.profile_path_for(process)
            if not path.is_file():
                self._set_status(f"No profile for {process} to export.", True)
                return False
            config = load_config(path)
        ok, message = self._validate_profile_config(config)
        if not ok:
            self._set_status(message, True)
            return False
        suggested = str(Path.home() /
                         openfg_profiles.profile_export_name(process))
        path_text, _ = QtWidgets.QFileDialog.getSaveFileName(
            owner, "Export profile", suggested,
            "OpenFG profile (*.json);;All files (*)")
        if not path_text:
            return False
        target = Path(path_text)
        if target.suffix.lower() != ".json":
            target = Path(str(target) + ".json")
        try:
            openfg_profiles.write_profile_export(
                target, process, title, config)
        except (OSError, ValueError) as error:
            self._set_status(f"Cannot export profile: {error}", True)
            return False
        self._set_status(f"Exported profile to {short_path(target)}.")
        return True

    def import_profile_file(self, path: Path, parent=None) -> bool:
        owner = parent or self
        path = Path(path)
        try:
            if path.suffix.lower() == ".toml":
                import tomllib
                try:
                    tomllib.loads(path.read_text(encoding="utf-8"))
                except (OSError, ValueError) as error:
                    raise ValueError(f"invalid TOML: {error}") from error
                ok, message = run_cli_validate(path)
                if not ok:
                    raise ValueError(message)
                process = path.stem.strip()
                if not process or "/" in process or "\\" in process:
                    raise ValueError("invalid profile process name")
                title = ""
                config = load_config(path)
            else:
                process, title, imported = openfg_profiles.read_profile_export(
                    path)
                config = default_config()
                config.update(imported)
        except (OSError, ValueError, TypeError) as error:
            self._set_status(f"Cannot import profile: {error}", True)
            return False
        ok, message = self._validate_profile_config(config)
        if not ok:
            self._set_status(message, True)
            return False
        target = openfg_games.profile_path_for(process)
        if target.exists():
            answer = QtWidgets.QMessageBox.question(
                owner, "Import profile",
                f"A profile for {process} already exists. Replace it?",
                QtWidgets.QMessageBox.Yes | QtWidgets.QMessageBox.No)
            if answer != QtWidgets.QMessageBox.Yes:
                return False
        try:
            target.parent.mkdir(parents=True, exist_ok=True)
            save_config_to(target, config)
        except (OSError, TypeError, ValueError, KeyError) as error:
            self._set_status(f"Cannot write profile {target}: {error}", True)
            return False
        openfg_games.remember_game(process, title)
        self.refresh_games_list()
        self._set_status(
            f"Imported profile for {process} from {short_path(path)}; it "
            "applies at the next game launch.")
        return True

    def attach_stored_game(self, game: dict) -> None:
        if self._pick_proc is not None or self._attach_pending:
            return
        pids = openfg_games.find_running_pids(game["process"])
        if not pids:
            self._set_status(
                f"{game['process']} is not running. Start it first, or "
                "right-click the entry to set up its profile.", True)
            self._last_status_key = None
            self._refresh_live_status()
            return
        status = read_status()
        active_pid = 0
        if status and not status_is_stale(status):
            try:
                active_pid = int(status.get("pid", 0))
            except (TypeError, ValueError):
                active_pid = 0
        pid = active_pid if active_pid in pids else pids[0]
        self.start_attach(pid, game.get("title", ""), game["process"],
                          game.get("path", ""))

    def start_attach(self, pid: int, title: str, process_hint: str = "",
                     path_hint: str = "") -> None:
        if self._attach_pending is not None:
            return
        pid = int(pid)
        config = self._collect()
        ok, snapshot = openfg_games.attach_pid(
            pid, self._live_generation_overrides(config))
        if not ok:
            self._set_status(
                f"Cannot write {short_path(openfg_games.control_path())}.", True)
            self._last_status_key = None
            self._refresh_live_status()
            return
        self._attach_pending = {
            "pid": pid,
            "title": title or "",
            "process": process_hint or "",
            "path": path_hint or "",
            "snapshot": snapshot,
            "deadline": time.monotonic() + 3.5,
            "started_ms": int(time.time() * 1000),
        }
        self.pick_game_button.setEnabled(False)
        self.detach_button.setEnabled(False)
        name = process_hint or title or f"pid {pid}"
        self.game_status_label.setText(
            f"Attaching to {name} (pid {pid})…")
        self._attach_timer.start()

    def _poll_attach(self) -> None:
        pending = self._attach_pending
        if not pending:
            self._attach_timer.stop()
            return
        status = read_status()
        if status and not status_is_stale(status):
            try:
                same_pid = int(status.get("pid", 0)) == pending["pid"]
                updated = int(status.get("updated", 0))
            except (TypeError, ValueError):
                same_pid, updated = False, 0
            if same_pid and updated >= pending["started_ms"] - 1500:
                canonical = str(status.get("process") or
                                pending["process"] or "unknown")
                openfg_games.remember_game(
                    canonical, pending["title"], pending["path"])
                self._attach_pending = None
                self._attach_timer.stop()
                self.pick_game_button.setEnabled(True)
                self.refresh_games_list()
                self._last_status_key = None
                self._refresh_live_status()
                self._set_status(
                    f"Attached {canonical} (pid {pending['pid']}); frame "
                    "generation is live.")
                return
        if time.monotonic() > pending["deadline"]:
            self._attach_pending = None
            self._attach_timer.stop()
            self.pick_game_button.setEnabled(True)
            openfg_games.restore_control_snapshot(pending["snapshot"])
            name = (pending["process"] or pending["title"] or
                    f"pid {pending['pid']}")
            self._set_status(
                f"Could not attach to {name}. Use a Vulkan application with "
                "the OpenFG layer loaded (DISABLE_OPENFG=1 prevents it).",
                True)
            self._last_status_key = None
            self._refresh_live_status()

    def stop_attached_game(self) -> None:
        if self._attach_pending is not None:
            pending = self._attach_pending
            self._attach_pending = None
            self._attach_timer.stop()
            self.pick_game_button.setEnabled(True)
            openfg_games.restore_control_snapshot(pending["snapshot"])
            self._refresh_live_status()
            return
        status = read_status()
        if not status or status_is_stale(status):
            self._refresh_live_status()
            return
        try:
            pid = int(status.get("pid", 0))
        except (TypeError, ValueError):
            pid = 0
        if pid <= 0:
            return
        openfg_games.detach_pid(pid)
        process = status.get("process", "game")
        self._last_status_key = None
        self.game_status_label.setText(
            f"Stopped frame generation for {process} (pid {pid}).")
        self._set_status(
            "Detached live; the game continues with native presentation.")

    def _set_vrr_state(self, capable: bool, enabled: bool) -> None:
        capable = bool(capable)
        enabled = bool(enabled)
        if self.vrr_capable == capable and self.vrr_enabled == enabled:
            return
        self.vrr_capable = capable
        self.vrr_enabled = enabled
        if hasattr(self, "target_note"):
            self._update_cadence_note()

    def _has_unsaved_edits(self) -> bool:
        try:
            current = self._collect()
        except Exception:
            return True

        def normalize(config: dict):
            item = dict(config)
            item["overlay_items"] = tuple(
                sorted(str(value)
                       for value in item.get("overlay_items", [])))
            item["video_processes"] = tuple(
                str(value) for value in item.get("video_processes", []))
            return item

        return normalize(current) != normalize(self.config)

    def _refresh_config_from_disk(self) -> None:
        if not hasattr(self, "_config_stamp"):
            return
        stamp = config_stamp()
        if stamp == self._config_stamp:
            return
        if QtWidgets.QApplication.activeModalWidget() is not None:
            return
        if self._has_unsaved_edits():
            if self._config_conflict_stamp != stamp:
                self._config_conflict_stamp = stamp
                self._set_status(
                    "Configuration changed on disk; click Revert to load it.",
                    False)
            return
        self._config_stamp = stamp
        self._config_conflict_stamp = None
        self._load_config_from_disk()
        self.refresh_games_list()
        self._set_status(
            f"Configuration changed on disk; reloaded "
            f"{short_path(config_path())}.", False)

    def _refresh_live_status(self) -> None:
        if not hasattr(self, "game_status_label"):
            return
        self._refresh_config_from_disk()
        games_stamp = self._games_file_stamp()
        if games_stamp != getattr(self, "_games_stamp", None):
            self.refresh_games_list()
        if self._attach_pending is not None or self._pick_proc is not None:
            return
        status = read_status()
        if not status or status_is_stale(status):
            self.detach_button.setEnabled(False)
            if hasattr(self, "benchmark_live_button"):
                self.benchmark_live_button.setEnabled(False)
                self.benchmark_live_button.setText("Start live benchmark")
            self._set_vrr_state(False, False)
            if (self._last_status_key is not None or
                    self.game_status_label.text() != "No game attached."):
                self.game_status_label.setText("No game attached.")
            self._last_status_key = None
            return
        try:
            pid = int(status.get("pid", 0))
            app_fps = float(status.get("app_fps", 0.0) or 0.0)
            presented = float(status.get("presented_fps", 0.0) or 0.0)
            multiplier = int(status.get("multiplier", 2) or 2)
            benchmark = bool(status.get("benchmark", False))
            bench_p50 = float(status.get("benchmark_p50_ms", 0.0) or 0.0)
            bench_p95 = float(status.get("benchmark_p95_ms", 0.0) or 0.0)
            vrr_capable = bool(status.get("vrr_capable", False))
            vrr_enabled = bool(status.get("vrr_enabled", False))
        except (TypeError, ValueError):
            self.detach_button.setEnabled(False)
            return
        if pid <= 0:
            self.detach_button.setEnabled(False)
            return
        process = str(status.get("process", "unknown"))
        state = str(status.get("state", "idle"))
        key = (pid, process, state, round(app_fps, 1), round(presented, 1),
               multiplier, benchmark, round(bench_p50, 1),
               round(bench_p95, 1), vrr_capable, vrr_enabled)
        self.detach_button.setEnabled(True)
        if hasattr(self, "benchmark_live_button"):
            self.benchmark_live_button.setEnabled(True)
            self.benchmark_live_button.setText(
                "Stop live benchmark" if benchmark else "Start live benchmark")
        self._set_vrr_state(vrr_capable, vrr_enabled)
        if key == self._last_status_key:
            return
        self._last_status_key = key
        text = (
            f"Attached: {process} (pid {pid}) · {state} · {multiplier}x · "
            f"{app_fps:.1f} → {presented:.1f} fps")
        if vrr_enabled:
            text += " · VRR active"
        elif vrr_capable:
            text += " · VRR capable"
        if benchmark:
            text += (
                f" · benchmark p50 {bench_p50:.1f} / p95 {bench_p95:.1f} ms")
        self.game_status_label.setText(text)

    def handle_gui_command(self, command: str) -> None:
        if command == "pick":
            self.pick_game_window()
            return
        self.setWindowState(
            (self.windowState() & ~QtCore.Qt.WindowMinimized)
            | QtCore.Qt.WindowActive)
        self.show()
        self.raise_()
        self.activateWindow()

    def pick_game_window(self) -> None:
        if self._pick_proc is not None or self._attach_pending is not None:
            return
        if not openfg_games.kwin_available():
            self._fallback_pick(
                "KWin window picking is not available on this desktop")
            return
        script = Path(__file__).resolve().with_name("openfg_games.py")
        try:
            self._pick_proc = subprocess.Popen(
                [sys.executable, str(script), "pick"],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        except OSError as error:
            self._fallback_pick(f"Cannot start window picker: {error}")
            return
        self.pick_game_button.setText("Click the game window…")
        self.pick_game_button.setEnabled(False)
        self.detach_button.setEnabled(False)
        self.game_status_label.setText(
            "Click the game window to attach it (Esc cancels).")
        self.hide()
        self._pick_timer.start()

    def _poll_pick(self) -> None:
        proc = self._pick_proc
        if proc is None:
            self._pick_timer.stop()
            return
        if proc.poll() is None:
            return
        try:
            out, err = proc.communicate(timeout=1)
        except Exception:
            out, err = "", ""
        self._pick_proc = None
        self._pick_timer.stop()
        self.pick_game_button.setText("Pick game window…")
        self.show()
        self.raise_()
        self.activateWindow()
        data = None
        for line in reversed(out.splitlines()):
            line = line.strip()
            if line.startswith("{"):
                try:
                    data = json.loads(line)
                    break
                except ValueError:
                    pass
        if not data:
            self.pick_game_button.setEnabled(True)
            self._fallback_pick(
                f"Window picker failed: {err.strip() or 'no response'}")
            return
        if not data.get("ok"):
            self.pick_game_button.setEnabled(True)
            if data.get("cancelled"):
                self._set_status("Window pick cancelled.")
                self._last_status_key = None
                self._refresh_live_status()
            else:
                self._fallback_pick(data.get("error", "Window pick failed"))
            return
        self.pick_game_button.setEnabled(True)
        if data.get("layer_loaded") is False:
            name = data.get("process") or data.get("title") or (
                f"pid {data.get('pid', '?')}")
            self._set_status(
                f"{name} is not a Vulkan application with the OpenFG layer "
                "loaded. VLC 3/OpenGL is not visible to the Vulkan layer; "
                "video needs a Vulkan-presenting player such as mpv with "
                "--vo=gpu-next --gpu-api=vulkan.", True)
            self._last_status_key = None
            self._refresh_live_status()
            return
        self.start_attach(
            data["pid"], data.get("title", ""), data.get("process", ""),
            data.get("path", ""))

    def _fallback_pick(self, error: str) -> None:
        self.pick_game_button.setEnabled(True)
        processes = openfg_games.list_attachable_processes()
        if not processes:
            self._set_status(
                f"{error}. No running Vulkan applications with OpenFG loaded "
                "were found.", True)
            self._last_status_key = None
            self._refresh_live_status()
            return
        items = [f"{item['process']}  (pid {item['pid']})"
                 for item in processes]
        choice, ok = QtWidgets.QInputDialog.getItem(
            self, "Pick game window",
            f"{error}.\nChoose a running Vulkan application:",
            items, 0, False)
        if not ok or choice not in items:
            self._refresh_live_status()
            return
        item = processes[items.index(choice)]
        self.start_attach(
            item["pid"], item.get("process", ""), item.get("process", ""),
            item.get("path", ""))

    def _update_cap_state(self) -> None:
        self.max_presented_spin.setVisible(self.max_presented.currentData() == 1)
        self._update_target_note()
        self._update_summary()

    def _select_gpu(self, gpu: str) -> None:
        index = self.gpu.findData(gpu)
        if index >= 0:
            self.gpu.setCurrentIndex(index)
        else:
            self.gpu.setEditText(gpu)

    def _cross_gpu_toggled(self, checked: bool) -> None:
        if not checked:
            return
        if self.gpu.currentData() not in (None, "auto"):
            return
        # Prefer a card with no display attached.
        for gpu in self.gpus:
            if gpu["pci"] and not gpu["display"]:
                self._select_gpu(gpu["pci"])
                return
        for gpu in self.gpus:
            if gpu["pci"]:
                self._select_gpu(gpu["pci"])
                return

    def _apply_preset(self, name: str) -> None:
        self.enabled.setChecked(True)
        self.cross_gpu.setChecked(False)
        self.multiplier.setCurrentIndex(self.multiplier.findData(2))
        self.fill_fps.setValue(0)
        self.generator.setCurrentIndex(self.generator.findData("ffx"))
        self.pacing.setCurrentIndex(self.pacing.findData("adaptive"))
        if name == "fill":
            self.multiplier.setCurrentIndex(self.multiplier.findData(4))
            self.fill_fps.setValue(-1)
            self._apply_gate(True, target=0, max_mode=-1)
            self.performance.setChecked(False)
            self._set_status(
                "Preset applied: fractional fill targets the detected display "
                "refresh up to 4x. Press Save to write it.")
            self._update_summary()
            return
        if name == "video":
            self._apply_gate(False)
            self.performance.setChecked(False)
            self.video_multiplier.setCurrentIndex(
                self.video_multiplier.findData(4))
            self.video_target_fps.setValue(0)
            self.video_performance.setChecked(False)
            self.video_safe.setChecked(True)
            self._set_status(
                "Video profile set to 4x with the scene-cut guard for "
                "detected Vulkan video players.")
            self._update_summary()
            return
        if name == "latency":
            self._apply_gate(True, target=0, max_mode=-1)
            self.pacing.setCurrentIndex(self.pacing.findData("capped"))
            self.performance.setChecked(False)
        elif name == "quality":
            self._apply_gate(False)
            self.performance.setChecked(False)
        else:
            self._apply_gate(False)
            self.performance.setChecked(True)
        self._set_status("Preset applied. Press Save to write it.")
        self._update_summary()

    def _selected_gpu(self) -> str:
        data = self.gpu.currentData()
        gpu = str(data) if data not in (None, "") else self.gpu.currentText().strip()
        if gpu.lower().startswith("auto"):
            return "auto"
        return gpu or "auto"

    def _live_generation_overrides(self, config: dict) -> dict:
        return {
            "multiplier": int(config["multiplier"]),
            "fill_fps": int(config.get("fill_fps", 0)),
            "target_fps": int(config.get("target_fps", 0)),
            "max_presented_fps": int(config.get("max_presented_fps", 0)),
        }

    def _sync_live_generation(self, config: dict):
        status = read_status()
        if not status or status_is_stale(status):
            return None
        try:
            pid = int(status.get("pid", 0))
        except (TypeError, ValueError):
            return None
        if pid <= 0:
            return None
        if update_control(pid, self._live_generation_overrides(config)):
            return pid
        return None

    def _update_summary(self) -> None:
        if not self.enabled.isChecked():
            text = ("Frame-generation auto-start is off; Pick game window "
                    "still attaches a running game live.")
            color = "#9aa0a6"
        else:
            multiplier = int(self.multiplier.currentData())
            gpu = self._selected_gpu()
            gpu_text = "application GPU" if gpu == "auto" else gpu
            cross = "second GPU" if self.cross_gpu.isChecked() else "same GPU"
            pacing = self.pacing.currentData()
            pacing_text = "capped source" if pacing == "capped" else "adaptive"
            threshold = self._effective_threshold()
            fill_target = self._fill_target()
            if threshold <= 0:
                pacing_text = ""
            if fill_target > 0:
                target_text = (
                    f"fill {fill_target:.0f} presented "
                    f"(gate {threshold:.1f} source)")
            elif threshold <= 0:
                target_text = f"always generating ({multiplier}× source)"
            elif pacing == "capped":
                target_text = (
                    f"cap {threshold:.1f} source "
                    f"({threshold * multiplier:.0f} presented)")
            else:
                target_text = (
                    f"gate {threshold:.1f} source "
                    f"({threshold * multiplier:.0f} presented)")
            gen = str(self.generator.currentData())
            gen_text = {"ffx": "FFX", "flow": "OpenFG flow", "blend": "blend",
                        "hold": "hold", "off": "off"}.get(gen, gen)
            if gen in ("ffx", "flow"):
                quality = ("performance" if self.performance.isChecked()
                           else "quality")
                gen_text += f" {quality}"
            text = f"{multiplier}x · {cross} · {gpu_text} · "
            if pacing_text:
                text += f"{pacing_text} · "
            text += f"{target_text} · {gen_text}"
            color = "#7ec699"
        self.summary.setText(text)
        self.summary.setStyleSheet(
            f"font-size:12px; font-weight:600; color:{color}; "
            "padding:8px 10px; background:#1d2630; border:1px solid #2e4359; "
            "border-radius:6px;")

    def _cap_presented(self) -> float:
        if hasattr(self, "gate_enabled") and not self.gate_enabled.isChecked():
            return 0.0
        refresh = self.display_refresh if self.display_refresh >= 20 else 165.0
        cap = int(self.max_presented.currentData())
        if cap == -1:
            return refresh
        if cap == 1:
            return float(self.max_presented_spin.value())
        return 0.0

    def _fill_target(self) -> float:
        if hasattr(self, "gate_enabled") and not self.gate_enabled.isChecked():
            return 0.0
        raw = int(self.fill_fps.value())
        refresh = self.display_refresh if self.display_refresh >= 20 else 165.0
        if raw < 0:
            target = refresh
        elif raw > 0:
            target = float(raw)
        else:
            return 0.0
        cap = self._cap_presented()
        if cap > 0:
            target = min(target, cap)
        return target

    def _cap_threshold(self) -> float:
        cap = self._cap_presented()
        if cap <= 0:
            return 0.0
        multiplier = max(2, int(self.multiplier.currentData()))
        return cap / multiplier

    def _gate_target(self) -> tuple[float, str]:
        gate_on = not hasattr(self, "gate_enabled") or \
            self.gate_enabled.isChecked()
        target = int(self.target_fps.value()) if gate_on else 0
        fill = self._fill_target()
        auto = fill if fill > 0 else self._cap_threshold()
        if target > 0 and (auto <= 0 or target < auto):
            return float(target), "manual"
        if fill > 0:
            return fill, "fill"
        if auto > 0:
            return auto, "cap"
        return 0.0, "none"

    def _effective_threshold(self) -> float:
        """The source rate below which generation activates.

        The manual target and the automatic limit (the fractional fill target
        or the integer presented cap / multiplier) are both limits; the
        stricter one wins. 0 means no automatic threshold.
        """
        return self._gate_target()[0]

    def _update_cadence_note(self) -> None:
        if getattr(self, "vrr_enabled", False):
            self.cadence_note.setText(
                "Cadence: VRR active — the display follows the presented "
                "rate; fixed-refresh cadence warnings are off.")
            return
        refresh = self.display_refresh if self.display_refresh >= 20 else 0.0
        multiplier = max(2, int(self.multiplier.currentData()))
        threshold, mode = self._gate_target()
        fill = self._fill_target()
        if refresh <= 0:
            self.cadence_note.setText("")
            return
        if fill > 0:
            presented = fill
        elif threshold > 0:
            presented = threshold * multiplier
        else:
            self.cadence_note.setText("")
            return
        if presented > refresh * 1.01:
            self.cadence_note.setText(
                f"Cadence: {presented:.0f} presented fps exceeds "
                f"{refresh:.0f} Hz; frames will be dropped.")
            return
        ratio = refresh / presented
        nearest = round(ratio)
        if nearest >= 1 and abs(ratio - nearest) <= 0.02:
            self.cadence_note.setText(
                "Cadence: clean (1 display refresh per presented frame).")
        else:
            self.cadence_note.setText(
                f"Cadence: {ratio:.2f} display refreshes per presented "
                f"frame. {presented:.0f} fps on {refresh:.0f} Hz is uneven; "
                "use a display mode that divides evenly (120 Hz for "
                "60/120).")

    def _update_target_note(self) -> None:
        self._update_cadence_note()
        threshold, mode = self._gate_target()
        target = int(self.target_fps.value())
        cap_threshold = self._cap_threshold()
        multiplier = max(2, int(self.multiplier.currentData()))
        fill = self._fill_target()
        capped = self.pacing.currentData() == "capped"
        if fill > 0:
            factor = 1.03 if capped else 0.95
            start_factor = (factor if mode == "manual"
                            else (0.995 if capped else 0.99))
            stop_factor = 1.05 if mode == "manual" else 1.01
            start = threshold * start_factor
            stop = threshold * stop_factor
            if mode == "manual":
                self.target_note.setText(
                    f"Manual gate {target} source fps is stricter than the "
                    f"{fill:.0f} fps fill target; generation runs below "
                    f"{start:.1f} source and fills fractionally up to "
                    f"{fill:.0f} presented (max {multiplier}×).")
            elif capped:
                self.target_note.setText(
                    f"Starts immediately below {start:.1f} source; "
                    f"fractional fill targets {fill:.0f} presented fps "
                    f"(bounded by {multiplier}×), stops above {stop:.1f}.")
            else:
                self.target_note.setText(
                    f"Adaptive fractional fill targets {fill:.0f} presented "
                    f"fps; starts below {start:.1f} source after the "
                    f"dwell, stops above {stop:.1f}.")
            return
        if capped:
            if threshold > 0:
                self.target_note.setText(
                    f"Starts immediately. Cap the game at {threshold:.1f} "
                    f"source fps ({threshold * multiplier:.0f} presented); "
                    f"it turns off above {threshold * 1.05:.1f}.")
            else:
                self.target_note.setText(
                    "Starts immediately. No gate: every real frame is generated.")
            return
        if threshold <= 0:
            self.target_note.setText(
                "No gate: every real frame is generated. Presented is "
                f"{multiplier}× source and can exceed the display.")
        elif target <= 0:
            self.target_note.setText(
                f"Auto gate: {threshold:.1f} source fps "
                f"({threshold * multiplier:.0f} presented with {multiplier}x).")
        elif cap_threshold > 0 and target > cap_threshold:
            self.target_note.setText(
                f"Manual {target} is above the automatic {cap_threshold:.1f} "
                f"source gate; effective gate {cap_threshold:.1f} source "
                f"({cap_threshold * multiplier:.0f} presented). Turn the "
                f"presented cap off to use {target} "
                f"({target * multiplier:.0f} presented; it can exceed the "
                "display).")
        else:
            self.target_note.setText(
                f"Manual gate: {target} source fps "
                f"({target * multiplier:.0f} presented with {multiplier}x).")

    def _collect(self) -> dict:
        return {
            "enabled": self.enabled.isChecked(),
            "gpu": self._selected_gpu(),
            "cross_gpu": self.cross_gpu.isChecked(),
            "multiplier": int(self.multiplier.currentData()),
            "overlay": self.overlay.isChecked(),
            "overlay_position": self.overlay_position.currentData(),
            "overlay_margin": int(self.overlay_margin.value()),
            "overlay_opacity": int(self.overlay_opacity.value()),
            "overlay_size": int(self.overlay_size.currentData()),
            "overlay_font": self.overlay_font.currentData(),
            "overlay_detail": self.overlay_detail.currentData(),
            "overlay_theme": self.overlay_theme.currentData() or "default",
            "overlay_single_line": self.overlay_single_line.isChecked(),
            "overlay_items": [
                item_id for item_id, _label, _tip in OVERLAY_ITEMS
                if self.overlay_item_checks[item_id].isChecked()
            ],
            "extra_swapchain_images": self.swapchain_images.currentData(),
            "target_fps": (int(self.target_fps.value())
                           if self.gate_enabled.isChecked() else 0),
            "max_presented_fps": (
                (int(self.max_presented_spin.value())
                 if self.max_presented.currentData() == 1
                 else int(self.max_presented.currentData()))
                if self.gate_enabled.isChecked() else 0),
            "fill_fps": (int(self.fill_fps.value())
                         if self.gate_enabled.isChecked() else 0),
            "performance_mode": self.performance.isChecked(),
            "generator": self.generator.currentData(),
            "pacing": self.pacing.currentData(),
            "present_timing": self.present_timing.isChecked(),
            "benchmark": self.benchmark.isChecked(),
            "benchmark_path": self.benchmark_path.text().strip(),
            "debug": self.debug.isChecked(),
            "video_processes": list(self.config.get("video_processes", [])),
            "video_multiplier": int(self.video_multiplier.currentData()),
            "video_target_fps": int(self.video_target_fps.value()),
            "video_performance_mode": self.video_performance.isChecked(),
            "video_safe": self.video_safe.isChecked(),
            "hotkey_toggle_overlay": self._hotkey_text("hotkey_toggle_overlay"),
            "hotkey_pause_generation": self._hotkey_text("hotkey_pause_generation"),
            "hotkey_toggle_osd": self._hotkey_text("hotkey_toggle_osd"),
            **self._collect_scaler(),
        }

    def _hotkey_text(self, key: str) -> str:
        sequence = self.hotkey_edits[key].keySequence()
        mode = getattr(QtGui.QKeySequence, "SequenceFormat",
                       QtGui.QKeySequence)
        portable = getattr(mode, "PortableText", QtGui.QKeySequence.PortableText)
        return sequence.toString(portable)

    def _validate_widgets(self, config: dict) -> bool:
        if not config["overlay_items"]:
            self._set_status("Select at least one overlay item.", True)
            return False
        if any(c in config.get("benchmark_path", "") for c in "\r\n"):
            self._set_status(
                "Benchmark output path must be a single line.", True)
            return False
        if config["cross_gpu"] and config["gpu"] == "auto":
            self._set_status("Cross-GPU needs an explicit frame-generation GPU.", True)
            return False
        if config["target_fps"] != 0 and config["target_fps"] < 20:
            self._set_status("Target FPS must be 0 (always) or at least 20.", True)
            return False
        if config["video_target_fps"] != 0 and config["video_target_fps"] < 20:
            self._set_status("Video target FPS must be 0 (always) or at least 20.", True)
            return False
        if config.get("scaler_neural_enabled"):
            filter_value = str(
                config.get("scaler_filter", "hybrid") or "hybrid")
            if filter_value.startswith("plugin:"):
                if find_plugin("upscaler", filter_value[7:]) is None:
                    self._set_status(
                        f"Upscaler plugin '{filter_value[7:]}' is not "
                        "installed. Import it or choose another framework.",
                        True)
                    return False
            elif filter_value in ("hybrid", "neural"):
                details = scaler_model_details(
                    str(config.get("scaler_model", "")),
                    str(config.get("scaler_gate", "")))
                if not details["model_exists"]:
                    self._set_status(
                        "Neural upscaling needs an existing model file "
                        "(.ofg). Choose a package or disable the opt-in.",
                        True)
                    return False
                if filter_value == "hybrid" and not details["gate_exists"]:
                    self._set_status(
                        "Neural upscaling needs an existing gate JSON. "
                        "Choose a package or disable the opt-in.", True)
                    return False
        return True

    def populate_overlay_themes(self, selected="default") -> None:
        if not hasattr(self, "overlay_theme"):
            return
        self.overlay_theme.blockSignals(True)
        self.overlay_theme.clear()
        self.overlay_theme.addItem("Default (neutral)", "default")
        seen = {"default"}
        for theme_id, label in list_overlay_themes():
            text = label if label == theme_id else f"{label} ({theme_id})"
            self.overlay_theme.addItem(text, theme_id)
            seen.add(theme_id)
        selected = str(selected or "default")
        if selected not in seen:
            self.overlay_theme.addItem(f"{selected} (not found)", selected)
            seen.add(selected)
        index = self.overlay_theme.findData(selected)
        self.overlay_theme.setCurrentIndex(index if index >= 0 else 0)
        self.overlay_theme.blockSignals(False)

    def refresh_overlay_themes(self) -> None:
        selected = self.overlay_theme.currentData() or "default"
        self.populate_overlay_themes(selected)
        self._update_overlay_preview()

    def open_themes_folder(self) -> None:
        directory = themes_dir()
        try:
            directory.mkdir(parents=True, exist_ok=True)
        except OSError as error:
            self._set_status(f"Cannot create {directory}: {error}", True)
            return
        QtGui.QDesktopServices.openUrl(
            QtCore.QUrl.fromLocalFile(str(directory)))

    def apply_overlay_compact_preset(self) -> None:
        self.overlay_single_line.setChecked(True)
        _set_combo_data(self.overlay_detail, "compact")
        _set_combo_data(self.overlay_font, "compact")
        _set_combo_data(self.overlay_size, 2)
        compact_items = {"fps", "frametime", "overhead", "low1", "p99"}
        for item_id, check in self.overlay_item_checks.items():
            check.setChecked(item_id in compact_items)
        self._update_overlay_preview()
        self._set_status(
            "Compact one-line preset applied to the preview. Use Apply "
            "layout to active game and/or Save to keep it.")

    def _overlay_preview_config(self) -> dict:
        items = [
            item_id for item_id, _label, _tip in OVERLAY_ITEMS
            if self.overlay_item_checks[item_id].isChecked()
        ]
        return {
            "overlay_position": self.overlay_position.currentData()
                or "bottom-left",
            "overlay_margin": int(self.overlay_margin.value()),
            "overlay_opacity": int(self.overlay_opacity.value()),
            "overlay_size": int(self.overlay_size.currentData() or 0),
            "overlay_font": self.overlay_font.currentData() or "pixel",
            "overlay_detail": self.overlay_detail.currentData() or "normal",
            "overlay_theme": self.overlay_theme.currentData() or "default",
            "overlay_single_line": self.overlay_single_line.isChecked(),
            "overlay_items": items,
        }

    def _update_overlay_preview(self) -> None:
        if not hasattr(self, "overlay_preview"):
            return
        config = self._overlay_preview_config()
        model = build_overlay_preview(config)
        self.overlay_preview.set_model(model)
        if not hasattr(self, "overlay_preview_caption"):
            return
        selected = [
            label for item_id, label, _tip in OVERLAY_ITEMS
            if self.overlay_item_checks[item_id].isChecked()
        ]
        opacity = self.overlay_opacity.value()
        size = self.overlay_size.currentText()
        font = self.overlay_font.currentText()
        detail = self.overlay_detail.currentText()
        theme_text = self.overlay_theme.currentText()
        layout = ("single-line compact"
                  if self.overlay_single_line.isChecked() else "stacked")
        theme_note = ""
        theme_id = config["overlay_theme"]
        if theme_id != "default" and not parse_theme_file(theme_path(theme_id)):
            theme_note = " (not found/invalid; default palette)"
        if not selected:
            text = "No overlay items selected; choose at least one."
        else:
            text = (
                f"{self.overlay_position.currentText()} · {size} · "
                f"opacity {opacity}% · {font} · detail {detail.lower()} · "
                f"{layout} · theme {theme_text}{theme_note}\n"
                f"Items ({len(selected)}): {', '.join(selected)}")
        self.overlay_preview_caption.setText(text)

    def apply_overlay_live(self) -> None:
        status = read_status()
        if not status or status_is_stale(status):
            self._set_status("No active game to update the overlay layout.", True)
            return
        try:
            pid = int(status.get("pid", 0))
        except (TypeError, ValueError):
            pid = 0
        if pid <= 0:
            self._set_status("No active game to update the overlay layout.", True)
            return
        items = [
            item_id for item_id, _label, _tip in OVERLAY_ITEMS
            if self.overlay_item_checks[item_id].isChecked()
        ]
        if not items:
            self._set_status("Select at least one overlay item.", True)
            return
        updates = {
            "overlay": self.overlay.isChecked(),
            "overlay_position": self.overlay_position.currentData(),
            "overlay_margin": int(self.overlay_margin.value()),
            "overlay_opacity": int(self.overlay_opacity.value()),
            "overlay_size": int(self.overlay_size.currentData()),
            "overlay_font": self.overlay_font.currentData(),
            "overlay_detail": self.overlay_detail.currentData(),
            "overlay_theme": self.overlay_theme.currentData() or "default",
            "overlay_single_line": self.overlay_single_line.isChecked(),
            "overlay_items": items,
        }
        if not update_control(pid, updates):
            self._set_status(
                f"Cannot write {short_path(openfg_games.control_path())}.", True)
            return
        self._set_status(
            f"Applied overlay layout live to pid {pid}. Press Save to keep "
            "it for future launches.")

    def toggle_live_benchmark(self) -> None:
        status = read_status()
        if not status or status_is_stale(status):
            self._set_status("No active game to benchmark.", True)
            return
        try:
            pid = int(status.get("pid", 0))
        except (TypeError, ValueError):
            pid = 0
        if pid <= 0:
            self._set_status("No active game to benchmark.", True)
            return
        starting = not bool(status.get("benchmark", False))
        if not update_control(pid, {"benchmark": starting}):
            self._set_status(
                f"Cannot write {short_path(openfg_games.control_path())}.", True)
            return
        self._last_status_key = None
        if starting:
            self._set_status(
                f"Benchmark started for pid {pid}. Files are written under "
                "the OpenFG state benchmark folder (or your configured prefix).")
        else:
            self._set_status(
                f"Benchmark stopped for pid {pid}; the JSON summary and CSV "
                "are ready.")

    def _overlay_diagnostic_text(self) -> str:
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

    def create_support_bundle(self) -> None:
        support_dir = state_dir() / "openfg" / "support"
        output = openfg_diagnostics.default_bundle_path(support_dir)
        log_override = os.environ.get("OPENFG_LOG")
        layer_log = Path(log_override) if log_override else (
            state_dir() / "openfg" / "layer.log")
        try:
            bundle = openfg_diagnostics.collect_bundle(
                app_version=VERSION,
                include_config=self.diag_config.isChecked(),
                include_logs=self.diag_logs.isChecked(),
                include_benchmark=self.diag_benchmark.isChecked(),
                redact_private=self.diag_redact.isChecked(),
                redact_processes=self.diag_redact_processes.isChecked(),
                config_path=config_path(),
                profiles_dir=profiles_dir(),
                games_path=openfg_games.games_path(),
                status_path=shared_status_path(),
                control_path=shared_control_path(),
                layer_log_path=layer_log,
                benchmark_dir=state_dir() / "openfg" / "benchmark",
                overlay_info=self._overlay_diagnostic_text(),
                cli_path=cli_path(),
                probe_path=probe_path())
        except Exception as error:
            self._set_status(
                f"Cannot collect diagnostics bundle: {error}", True)
            return
        dialog = SupportBundleDialog(self, bundle, output)
        dialog.exec()
        if dialog.created_path:
            self._set_status(
                f"Created support bundle {short_path(dialog.created_path)}.")

    def switch_to_cli(self) -> None:
        cli = cli_path()
        if not cli:
            self._set_status(
                "openfg-cli not found; build or install it first.", True)
            return
        ok, detail = launch_terminal([cli, "ui"])
        if not ok:
            self._set_status(detail, True)
            return
        self._set_status(
            f"Opened OpenFG CLI UI in {detail}. Use its 'Switch to OpenFG "
            "Control (GUI)' menu entry to return here.")
        self.hide()

    def open_support_bundle_folder(self) -> None:
        directory = state_dir() / "openfg" / "support"
        try:
            directory.mkdir(parents=True, exist_ok=True)
        except OSError as error:
            self._set_status(f"Cannot create {directory}: {error}", True)
            return
        QtGui.QDesktopServices.openUrl(
            QtCore.QUrl.fromLocalFile(str(directory)))

    def _set_status(self, text: str, error: bool = False) -> None:
        color = "#e06c75" if error else "#7ec699"
        self.status.setStyleSheet(
            f"color:{color}; padding:7px 9px; background:#1a1f26; "
            "border:1px solid #2b333d; border-radius:6px;")
        self.status.setText(text)

    def save(self) -> None:
        config = self._collect()
        if not self._validate_widgets(config):
            return
        try:
            save_config(config)
        except OSError as error:
            self._set_status(f"Cannot write {config_path()}: {error}", True)
            return
        self.config = config
        self._config_stamp = config_stamp()
        self._config_conflict_stamp = None
        live_pid = self._sync_live_generation(config)
        ok, message = run_cli_validate()
        if ok:
            live_note = (f" Applied live to pid {live_pid}."
                         if live_pid else "")
            self._set_status(
                f"Saved {short_path(config_path())}. {message}{live_note}",
                False)
        else:
            self._set_status(message, True)

    def run_gpu_probe(self) -> None:
        probe = probe_path()
        if not probe:
            self._set_status(
                "openfg-gpu-probe not found; build or install it first.", True)
            return
        try:
            proc = subprocess.run(
                [probe], capture_output=True, text=True, timeout=60)
        except Exception as error:
            self._set_status(f"Cannot run {probe}: {error}", True)
            return
        text = (proc.stdout or "") + ("\n" + proc.stderr if proc.stderr else "")
        dialog = QtWidgets.QDialog(self)
        dialog.setWindowTitle("openfg GPU probe")
        dialog.resize(820, 520)
        layout = QtWidgets.QVBoxLayout(dialog)
        edit = QtWidgets.QPlainTextEdit(text)
        edit.setReadOnly(True)
        edit.setFont(QtGui.QFontDatabase.systemFont(
            QtGui.QFontDatabase.FixedFont))
        layout.addWidget(edit)
        buttons = QtWidgets.QDialogButtonBox(QtWidgets.QDialogButtonBox.Close)
        copy = QtWidgets.QPushButton("Copy")
        copy.clicked.connect(
            lambda: QtWidgets.QApplication.clipboard().setText(text))
        buttons.addButton(copy, QtWidgets.QDialogButtonBox.ActionRole)
        buttons.rejected.connect(dialog.reject)
        layout.addWidget(buttons)
        dialog.exec()

    def validate(self) -> None:
        config = self._collect()
        if not self._validate_widgets(config):
            return
        if not cli_path():
            self._set_status(
                "openfg-cli not found; cannot check the config.", True)
            return
        # Validate the current widgets against a temporary copy, so unsaved
        # edits are checked without touching the real config.
        try:
            with tempfile.TemporaryDirectory(prefix="openfg-gui-") as directory:
                path = Path(directory) / "conf.toml"
                save_config_to(path, config)
                ok, message = run_cli_validate(path)
        except OSError as error:
            self._set_status(f"Cannot validate: {error}", True)
            return
        self._set_status(message, not ok)

    def show_config(self) -> None:
        cli = cli_path()
        if not cli:
            self._set_status("openfg-cli not found; cannot show the effective config.", True)
            return
        proc = subprocess.run(
            [cli, "show"],
            capture_output=True,
            text=True,
        )
        text = ((proc.stdout or "") + (proc.stderr or "")).strip()
        dialog = QtWidgets.QDialog(self)
        dialog.setWindowTitle("Effective openfg configuration")
        dialog.resize(720, 520)
        layout = QtWidgets.QVBoxLayout(dialog)
        viewer = QtWidgets.QPlainTextEdit(text)
        viewer.setReadOnly(True)
        viewer.setLineWrapMode(QtWidgets.QPlainTextEdit.NoWrap)
        viewer.setFont(QtGui.QFontDatabase.systemFont(
            QtGui.QFontDatabase.FixedFont))
        layout.addWidget(viewer)
        close = QtWidgets.QPushButton("Close")
        close.clicked.connect(dialog.accept)
        row = QtWidgets.QHBoxLayout()
        row.addStretch(1)
        row.addWidget(close)
        layout.addLayout(row)
        dialog.exec()

    def show_launch_options(self) -> None:
        gpu = self._selected_gpu()
        cap = int(self.max_presented.currentData())
        if cap == 1:
            cap = int(self.max_presented_spin.value())
        args = [
            f"OPENFG_ENABLE={1 if self.enabled.isChecked() else 0}",
            f"OPENFG_GPU={shlex.quote(gpu)}",
            f"OPENFG_CROSS_GPU={1 if self.cross_gpu.isChecked() else 0}",
            f"OPENFG_MULTIPLIER={int(self.multiplier.currentData())}",
            f"OPENFG_FILL_FPS={int(self.fill_fps.value())}",
            f"OPENFG_OVERLAY={1 if self.overlay.isChecked() else 0}",
            f"OPENFG_EXTRA_SWAPCHAIN_IMAGES={self.swapchain_images.currentData()}",
            f"OPENFG_TARGET_FPS={int(self.target_fps.value())}",
            f"OPENFG_MAX_PRESENTED_FPS={cap}",
            f"OPENFG_PERFORMANCE_MODE={1 if self.performance.isChecked() else 0}",
            f"OPENFG_GENERATOR={self.generator.currentData()}",
            f"OPENFG_PACING={self.pacing.currentData()}",
            f"OPENFG_PRESENT_TIMING={1 if self.present_timing.isChecked() else 0}",
            f"OPENFG_BENCHMARK={1 if self.benchmark.isChecked() else 0}",
            f"OPENFG_DEBUG={1 if self.debug.isChecked() else 0}",
        ]
        benchmark_path = self.benchmark_path.text().strip()
        if benchmark_path:
            args.append(
                f"OPENFG_BENCHMARK_PATH={shlex.quote(benchmark_path)}")
        line = " ".join(args) + " %command%"
        text = f"""Generated from the current controls, not the saved file:

{line}

Steam: paste into Properties -> Launch Options.
Other launchers: prefix the variables to the command; %command% is Steam's
placeholder, so replace it with the game command.

Application filter was removed; saved games, profiles and video players are
config-file managed. Video profile defaults are config-file only. Overlay
layout (position, size, margin, opacity, font, detail and items) is in the
In-game overlay section.
To bypass the layer entirely for one run, use DISABLE_OPENFG=1.
If display detection fails, add OPENFG_REFRESH=165.
"""
        dialog = QtWidgets.QDialog(self)
        dialog.setWindowTitle("Launch options")
        dialog.resize(900, 520)
        layout = QtWidgets.QVBoxLayout(dialog)
        viewer = QtWidgets.QPlainTextEdit(text)
        viewer.setReadOnly(True)
        viewer.setLineWrapMode(QtWidgets.QPlainTextEdit.WidgetWidth)
        viewer.setFont(QtGui.QFontDatabase.systemFont(
            QtGui.QFontDatabase.FixedFont))
        layout.addWidget(viewer)
        row = QtWidgets.QHBoxLayout()
        copy = QtWidgets.QPushButton("Copy args")
        copy.setToolTip("Copy the generated arguments to the clipboard.")
        copy.clicked.connect(
            lambda: QtWidgets.QApplication.clipboard().setText(line))
        close = QtWidgets.QPushButton("Close")
        close.clicked.connect(dialog.accept)
        row.addWidget(copy)
        row.addStretch(1)
        row.addWidget(close)
        layout.addLayout(row)
        dialog.exec()

    def show_profiles(self) -> None:
        directory = profiles_dir()
        dialog = QtWidgets.QDialog(self)
        dialog.setWindowTitle("Per-game profiles")
        dialog.resize(640, 460)
        layout = QtWidgets.QVBoxLayout(dialog)
        layout.addWidget(hint(
            "A profile is a full config named after the game process. The "
            "layer uses <process>.toml when that process starts."))
        form = QtWidgets.QFormLayout()
        name = QtWidgets.QLineEdit()
        name.setPlaceholderText("Wonderlands.exe")
        form.addRow("Process name:", name)
        layout.addLayout(form)

        listing = QtWidgets.QListWidget()
        listing.setMinimumHeight(160)
        layout.addWidget(listing)

        def refresh():
            listing.clear()
            directory.mkdir(parents=True, exist_ok=True)
            for path in sorted(directory.glob("*.toml")):
                listing.addItem(path.stem)

        def choose(item):
            name.setText(item.text())

        listing.itemClicked.connect(choose)

        def save_profile():
            process = name.text().strip()
            if process.lower().endswith(".toml"):
                process = process[:-5]
            if not process or "/" in process or "\\" in process:
                QtWidgets.QMessageBox.warning(
                    dialog, "Profile", "Enter a process name without slashes.")
                return
            config = self._collect()
            config["enabled"] = True
            if not self._validate_widgets(config):
                return
            directory.mkdir(parents=True, exist_ok=True)
            path = directory / f"{process}.toml"
            try:
                with tempfile.TemporaryDirectory(prefix="openfg-profile-") as temp:
                    probe = Path(temp) / "conf.toml"
                    save_config_to(probe, config)
                    ok, message = run_cli_validate(probe)
                if not ok:
                    self._set_status(message, True)
                    return
                save_config_to(path, config)
            except OSError as error:
                self._set_status(f"Cannot write {path}: {error}", True)
                return
            self._set_status(f"Saved profile {short_path(path)}.")
            refresh()
            name.clear()

        def export_selected():
            item = listing.currentItem()
            if item is None:
                QtWidgets.QMessageBox.information(
                    dialog, "Export profile",
                    "Select a profile in the list first.")
                return
            process = item.text()
            games = openfg_games.load_games()
            title = next((game.get("title", "") for game in games
                          if game["process"].lower() == process.lower()), "")
            self.export_profile_dialog(process, title, parent=dialog)

        def import_profile():
            path_text, _ = QtWidgets.QFileDialog.getOpenFileName(
                dialog, "Import profile", str(Path.home()),
                "OpenFG profile (*.json *.toml);;All files (*)")
            if not path_text:
                return
            if self.import_profile_file(Path(path_text), parent=dialog):
                refresh()
                name.clear()
                QtWidgets.QMessageBox.information(
                    dialog, "Import profile",
                    "Profile imported; it applies to that game at the next "
                    "launch and was added to the saved games list.")

        actions = QtWidgets.QHBoxLayout()
        save = QtWidgets.QPushButton("Save current settings")
        save.setToolTip(
            "Save the control panel's current settings as a new per-game "
            "profile.")
        save.clicked.connect(save_profile)
        import_button = QtWidgets.QPushButton("Import…")
        import_button.setToolTip(
            "Import a shared .openfg-profile.json file (or a profile .toml).")
        import_button.clicked.connect(import_profile)
        export_button = QtWidgets.QPushButton("Export selected…")
        export_button.setToolTip(
            "Export the selected profile as a shareable file.")
        export_button.clicked.connect(export_selected)
        folder = QtWidgets.QPushButton("Open folder")
        folder.clicked.connect(lambda: QtGui.QDesktopServices.openUrl(
            QtCore.QUrl.fromLocalFile(str(directory))))
        close = QtWidgets.QPushButton("Close")
        close.clicked.connect(dialog.accept)
        actions.addWidget(save)
        actions.addWidget(import_button)
        actions.addWidget(export_button)
        actions.addWidget(folder)
        actions.addStretch(1)
        actions.addWidget(close)
        layout.addLayout(actions)
        refresh()
        dialog.exec()

    def open_config_folder(self) -> None:
        path = config_path()
        try:
            path.parent.mkdir(parents=True, exist_ok=True)
        except OSError as error:
            self._set_status(f"Cannot create {path.parent}: {error}", True)
            return
        QtGui.QDesktopServices.openUrl(
            QtCore.QUrl.fromLocalFile(str(path.parent)))

    def reload(self) -> None:
        self._load_config_from_disk()
        self._config_stamp = config_stamp()
        self._config_conflict_stamp = None
        self._set_status(f"Reverted to {short_path(config_path())}.")

    def _load_config_from_disk(self) -> None:
        self.config = load_config()
        self.enabled.setChecked(self.config["enabled"])
        self.cross_gpu.setChecked(self.config["cross_gpu"])
        self._select_gpu(self.config["gpu"])
        self.multiplier.setCurrentIndex(
            max(0, self.multiplier.findData(self.config["multiplier"])))
        self.fill_fps.setValue(self.config["fill_fps"])
        self.overlay.setChecked(self.config["overlay"])
        self.overlay_position.setCurrentIndex(max(
            0, self.overlay_position.findData(
                self.config["overlay_position"])))
        self.overlay_margin.setValue(self.config["overlay_margin"])
        self.overlay_opacity.setValue(self.config["overlay_opacity"])
        self.overlay_size.setCurrentIndex(max(
            0, self.overlay_size.findData(self.config["overlay_size"])))
        self.overlay_font.setCurrentIndex(max(
            0, self.overlay_font.findData(self.config["overlay_font"])))
        self.overlay_detail.setCurrentIndex(max(
            0, self.overlay_detail.findData(self.config["overlay_detail"])))
        self.populate_overlay_themes(self.config["overlay_theme"])
        self.overlay_single_line.setChecked(
            bool(self.config["overlay_single_line"]))
        selected_items = set(self.config["overlay_items"])
        for item_id, check in self.overlay_item_checks.items():
            check.setChecked(item_id in selected_items)
        self._update_overlay_preview()
        self.swapchain_images.setCurrentIndex(max(
            0, self.swapchain_images.findData(
                self.config["extra_swapchain_images"])))
        populate_generator_combo(self.generator, self.config["generator"])
        self.pacing.setCurrentIndex(
            max(0, self.pacing.findData(self.config["pacing"])))
        self.target_fps.setSizePolicy(
            QtWidgets.QSizePolicy.Expanding, QtWidgets.QSizePolicy.Fixed)
        self.target_fps.setValue(self.config["target_fps"])
        self.performance.setChecked(self.config["performance_mode"])
        self.present_timing.setChecked(self.config["present_timing"])
        self.benchmark.setChecked(self.config["benchmark"])
        self.benchmark_path.setText(self.config["benchmark_path"])
        self.debug.setChecked(self.config["debug"])
        self.max_presented_spin.setValue(
            self.config["max_presented_fps"]
            if self.config["max_presented_fps"] >= 20 else 165)
        if self.config["max_presented_fps"] == -1:
            self.max_presented.setCurrentIndex(1)
        elif self.config["max_presented_fps"] >= 20:
            self.max_presented.setCurrentIndex(2)
        else:
            self.max_presented.setCurrentIndex(0)
        gate_on = (int(self.config["target_fps"]) != 0 or
                   int(self.config["max_presented_fps"]) != 0 or
                   int(self.config["fill_fps"]) != 0)
        self._loading_gate = True
        self.gate_enabled.setChecked(gate_on)
        self._loading_gate = False
        self._gate_restore = (
            int(self.target_fps.value()),
            int(self.max_presented.currentData()),
            int(self.max_presented_spin.value()),
            int(self.fill_fps.value())) if gate_on else None
        self.gate_panel.setVisible(gate_on)
        self.fill_fps.setEnabled(gate_on)
        self.video_processes = list(self.config["video_processes"])
        self.video_multiplier.setCurrentIndex(
            max(0, self.video_multiplier.findData(
                self.config["video_multiplier"])))
        self.video_target_fps.setValue(self.config["video_target_fps"])
        self.video_performance.setChecked(
            self.config["video_performance_mode"])
        self.video_safe.setChecked(self.config["video_safe"])
        for key, edit in self.hotkey_edits.items():
            edit.setKeySequence(QtGui.QKeySequence(self.config[key]))
        self._load_scaler_config()
        self._update_cap_state()


class GuiServer(QtCore.QObject):
    """Single-instance command socket for the control panel.

    The tray and OSD forward Show/Pick commands here instead of launching a
    second OpenFG window.
    """

    def __init__(self, window: MainWindow):
        super().__init__(window)
        self.window = window
        self.path = gui_socket_path()
        self.sock = None
        self.notifier = None
        try:
            self.path.parent.mkdir(parents=True, exist_ok=True)
            self.path.unlink()
        except OSError:
            pass
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            sock.bind(str(self.path))
            sock.listen(8)
            sock.setblocking(False)
        except OSError:
            sock.close()
            return
        self.sock = sock
        self.notifier = QtCore.QSocketNotifier(
            sock.fileno(), QtCore.QSocketNotifier.Type.Read, self)
        self.notifier.activated.connect(self._on_ready)

    def _on_ready(self, *_args) -> None:
        while self.sock is not None:
            try:
                conn, _ = self.sock.accept()
            except (BlockingIOError, OSError):
                break
            conn.settimeout(0.25)
            data = b""
            try:
                while b"\n" not in data and len(data) < 4096:
                    chunk = conn.recv(256)
                    if not chunk:
                        break
                    data += chunk
            except OSError:
                pass
            for raw in data.decode("utf-8", "replace").splitlines():
                command = raw.strip()
                if command:
                    self.window.handle_gui_command(command)
            try:
                conn.sendall(b"ok\n")
            except OSError:
                pass
            try:
                conn.close()
            except OSError:
                pass

    def close(self) -> None:
        if self.notifier is not None:
            self.notifier.setEnabled(False)
            self.notifier = None
        if self.sock is not None:
            try:
                self.sock.close()
            except OSError:
                pass
            self.sock = None
        try:
            self.path.unlink()
        except OSError:
            pass


def main() -> int:
    pick_on_start = "--pick" in sys.argv[1:]
    if send_gui_command("pick" if pick_on_start else "show"):
        return 0
    if pick_on_start:
        sys.argv.remove("--pick")
    app = QtWidgets.QApplication(sys.argv)
    app.setStyle("Fusion")
    app.setStyleSheet(app_style())
    app.setApplicationName("openfg-gui")
    app.setApplicationDisplayName(APP_NAME)
    icon = QtGui.QIcon.fromTheme("openfg")
    if icon.isNull():
        icon_path = repo_root() / "gui" / "openfg.svg"
        if icon_path.is_file():
            icon = QtGui.QIcon(str(icon_path))
    app.setWindowIcon(icon)
    wheel_guard = WheelGuard(app)
    app.installEventFilter(wheel_guard)
    window = MainWindow()
    server = GuiServer(window)
    app.aboutToQuit.connect(server.close)
    for widget_type in (QtWidgets.QComboBox, QtWidgets.QAbstractSpinBox,
                        QtWidgets.QSlider):
        for widget in window.findChildren(widget_type):
            widget.setFocusPolicy(QtCore.Qt.StrongFocus)
    window.show()
    if pick_on_start:
        QtCore.QTimer.singleShot(200, window.pick_game_window)
    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
