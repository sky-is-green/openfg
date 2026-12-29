#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""openfg-osd - translucent live controls for the active OpenFG game.

This is a normal always-on-top Qt helper window, separate from the Vulkan
layer. It never sends input to the game; it only edits the runtime control
file that the layer reads live.
"""

import os
import signal
import sys
import time
from pathlib import Path

from PySide6 import QtCore, QtGui, QtWidgets

from openfg_shared import (
    OSD_STALE_MS,
    clear_control,
    launch_gui,
    osd_pid_path,
    pid_alive,
    read_control,
    read_osd_pid,
    read_status,
    status_is_stale,
    update_control,
)

APP_NAME = "OpenFG OSD"
DEFAULT_OPACITY = 70


class WheelGuard(QtCore.QObject):
    """Do not let an unfocused combo/spin/slider steal scroll-wheel input."""

    def eventFilter(self, obj, event):
        if event.type() == QtCore.QEvent.Wheel and isinstance(
                obj, (QtWidgets.QComboBox, QtWidgets.QAbstractSpinBox,
                      QtWidgets.QSlider)):
            if not obj.hasFocus():
                event.ignore()
                return True
        return False


def _style(alpha: int) -> str:
    return f"""
QWidget {{
    color: #e6e8eb;
    font-size: 12px;
    background: transparent;
}}
QFrame#panel {{
    background-color: rgba(14, 18, 23, {alpha});
    border: 1px solid rgba(255, 255, 255, 42);
    border-radius: 14px;
}}
QLabel#title {{ font-size: 14px; font-weight: 700; color: #f6f8fa; }}
QLabel#status {{ color: #9aa6b2; font-size: 11px; }}
QLabel#fps {{ font-size: 20px; font-weight: 650; color: #f0f3f6; }}
QLabel#detail {{ color: #9aa6b2; font-size: 11px; }}
QLabel#note {{ color: #7f8b98; font-size: 10px; }}
QLabel#dot {{ font-size: 15px; }}
QCheckBox {{ spacing: 7px; padding: 2px 0; }}
QCheckBox::indicator {{
    width: 15px; height: 15px;
    border: 1px solid #4a5665; border-radius: 4px;
    background: rgba(7, 10, 14, 190);
}}
QCheckBox::indicator:checked {{
    background: #2ea043; border-color: #3fb950;
}}
QCheckBox:disabled {{ color: #5b6672; }}
QPushButton {{
    background-color: rgba(35, 42, 51, 210);
    border: 1px solid rgba(255, 255, 255, 42);
    border-radius: 5px;
    padding: 4px 9px;
}}
QPushButton:hover {{ background-color: rgba(48, 58, 70, 220); }}
QPushButton:pressed {{ background-color: rgba(25, 31, 38, 220); }}
QPushButton:checked {{
    background-color: #2f7d4f;
    border-color: #3fb950;
    color: #ffffff;
    font-weight: 600;
}}
QPushButton:disabled {{ color: #5b6672; border-color: rgba(255,255,255,20); }}
QPushButton#closeButton {{
    background: transparent; border: none;
    color: #9aa6b2; font-size: 14px; padding: 0 3px;
}}
QPushButton#closeButton:hover {{ color: #ffffff; }}
QSpinBox {{
    background-color: rgba(7, 10, 14, 190);
    border: 1px solid rgba(255, 255, 255, 42);
    border-radius: 5px;
    padding: 3px 6px;
    color: #e6e8eb;
}}
QSpinBox:disabled {{ color: #5b6672; }}
QSpinBox:focus {{ border-color: #3fb950; }}
QSlider::groove:horizontal {{
    height: 4px; background: rgba(255,255,255,35); border-radius: 2px;
}}
QSlider::handle:horizontal {{
    width: 10px; margin: -4px 0; border-radius: 5px; background: #9ecbff;
}}
QToolTip {{
    background-color: #1a1f26; color: #e6e8eb;
    border: 1px solid #3a4350; padding: 4px 6px;
}}
"""


class OsdWindow(QtWidgets.QWidget):
    def __init__(self):
        super().__init__(
            None,
            QtCore.Qt.FramelessWindowHint
            | QtCore.Qt.WindowStaysOnTopHint
            | QtCore.Qt.Tool,
        )
        self.setAttribute(QtCore.Qt.WA_TranslucentBackground, True)
        self.setWindowTitle("OpenFG OSD")
        self.settings = QtCore.QSettings("openfg", "osd")
        try:
            self.opacity_pct = max(25, min(100, int(
                self.settings.value("opacity", DEFAULT_OPACITY))))
        except (TypeError, ValueError):
            self.opacity_pct = DEFAULT_OPACITY

        self.active_pid = 0
        self.suppress_until = 0.0
        self._loading = False
        self.toggle_requested = False
        self.quit_requested = False

        self._build_ui()
        self._apply_opacity()
        self._restore_geometry()
        self._sync_status()

        self.sync_timer = QtCore.QTimer(self)
        self.sync_timer.timeout.connect(self._tick)
        self.sync_timer.start(200)

    def _build_ui(self):
        outer = QtWidgets.QVBoxLayout(self)
        outer.setContentsMargins(0, 0, 0, 0)
        self.panel = QtWidgets.QFrame(self)
        self.panel.setObjectName("panel")
        outer.addWidget(self.panel)
        layout = QtWidgets.QVBoxLayout(self.panel)
        layout.setContentsMargins(14, 9, 14, 11)
        layout.setSpacing(7)

        header = QtWidgets.QHBoxLayout()
        header.setSpacing(6)
        self.dot = QtWidgets.QLabel("●")
        self.dot.setObjectName("dot")
        title = QtWidgets.QLabel("OpenFG")
        title.setObjectName("title")
        self.process_label = QtWidgets.QLabel("no active game")
        self.process_label.setObjectName("status")
        for label in (self.dot, title, self.process_label):
            label.setAttribute(QtCore.Qt.WA_TransparentForMouseEvents, True)
        header.addWidget(self.dot)
        header.addWidget(title)
        header.addWidget(self.process_label, 1)
        self.close_button = QtWidgets.QPushButton("✕")
        self.close_button.setObjectName("closeButton")
        self.close_button.setToolTip("Close the OSD (Esc hides it; use the hotkey/tray to bring it back)")
        self.close_button.setFixedSize(20, 20)
        self.close_button.clicked.connect(self.close)
        header.addWidget(self.close_button)
        layout.addLayout(header)

        fps_row = QtWidgets.QHBoxLayout()
        self.fps_label = QtWidgets.QLabel("—")
        self.fps_label.setObjectName("fps")
        self.fps_label.setAttribute(QtCore.Qt.WA_TransparentForMouseEvents, True)
        self.state_label = QtWidgets.QLabel("OFFLINE")
        self.state_label.setAlignment(QtCore.Qt.AlignRight | QtCore.Qt.AlignVCenter)
        self.state_label.setAttribute(QtCore.Qt.WA_TransparentForMouseEvents, True)
        fps_row.addWidget(self.fps_label, 1)
        fps_row.addWidget(self.state_label)
        layout.addLayout(fps_row)

        self.detail_label = QtWidgets.QLabel("app → presented fps")
        self.detail_label.setObjectName("detail")
        self.detail_label.setAttribute(QtCore.Qt.WA_TransparentForMouseEvents, True)
        layout.addWidget(self.detail_label)

        toggles = QtWidgets.QHBoxLayout()
        toggles.setSpacing(14)
        self.overlay_check = QtWidgets.QCheckBox("FPS overlay")
        self.overlay_check.setToolTip("Show or hide the diagnostic overlay in the game")
        self.overlay_check.toggled.connect(self._on_overlay)
        self.pause_check = QtWidgets.QCheckBox("Pause generation")
        self.pause_check.setToolTip(
            "Pause or resume frame generation without restarting the game")
        self.pause_check.toggled.connect(self._on_pause)
        self.benchmark_check = QtWidgets.QCheckBox("Benchmark")
        self.benchmark_check.setToolTip(
            "Record per-frame CSV samples and a JSON summary for the active "
            "game without restarting it")
        self.benchmark_check.toggled.connect(self._on_benchmark)
        toggles.addWidget(self.overlay_check)
        toggles.addWidget(self.pause_check)
        toggles.addWidget(self.benchmark_check)
        toggles.addStretch(1)
        layout.addLayout(toggles)

        form = QtWidgets.QGridLayout()
        form.setHorizontalSpacing(10)
        form.setVerticalSpacing(6)
        form.setColumnStretch(1, 1)

        multiplier_label = QtWidgets.QLabel("Multiplier")
        multiplier_label.setToolTip("Generated frames per real frame")
        form.addWidget(multiplier_label, 0, 0)
        mult_row = QtWidgets.QHBoxLayout()
        mult_row.setSpacing(5)
        self.mult_group = QtWidgets.QButtonGroup(self)
        self.mult_group.setExclusive(True)
        self.mult_buttons = {}
        for value in (2, 3, 4):
            button = QtWidgets.QPushButton(f"{value}×")
            button.setCheckable(True)
            button.setFixedWidth(45)
            button.setToolTip(f"{value}x frame insertion")
            button.clicked.connect(
                lambda checked=False, v=value: self._on_multiplier(v))
            self.mult_group.addButton(button, value)
            self.mult_buttons[value] = button
            mult_row.addWidget(button)
        mult_row.addStretch(1)
        form.addLayout(mult_row, 0, 1)

        fill_row = QtWidgets.QHBoxLayout()
        fill_row.setSpacing(5)
        self.fill_mode = QtWidgets.QComboBox()
        self.fill_mode.addItem("Off", 0)
        self.fill_mode.addItem("Auto (refresh)", -1)
        self.fill_mode.addItem("Custom", 1)
        self.fill_mode.setToolTip(
            "Fill target: off, detected display refresh, or a custom "
            "presented rate. Fractional frames are bounded by the multiplier.")
        self.fill_mode.currentIndexChanged.connect(self._on_fill_mode)
        self.fill_spin = QtWidgets.QSpinBox()
        self.fill_spin.setRange(1, 1000)
        self.fill_spin.setSingleStep(5)
        self.fill_spin.setSuffix(" fps")
        self.fill_spin.setKeyboardTracking(False)
        self.fill_spin.setValue(165)
        self.fill_spin.setToolTip(
            "Custom presented frame rate (real + generated).")
        self.fill_spin.valueChanged.connect(self._on_fill)
        fill_row.addWidget(self.fill_mode, 1)
        fill_row.addWidget(self.fill_spin)
        form.addWidget(QtWidgets.QLabel("Fill target"), 1, 0)
        form.addLayout(fill_row, 1, 1)
        self._set_fill_value(0)

        self.target_spin = QtWidgets.QSpinBox()
        self.target_spin.setRange(0, 1000)
        self.target_spin.setSingleStep(5)
        self.target_spin.setSuffix(" fps")
        self.target_spin.setSpecialValueText("Off")
        self.target_spin.setKeyboardTracking(False)
        self.target_spin.setToolTip(
            "Manual start-below source rate: generate only below this native "
            "fps. 0 = off (the presented cap still applies).")
        self.target_spin.valueChanged.connect(self._on_target)
        form.addWidget(QtWidgets.QLabel("Start below"), 2, 0)
        form.addWidget(self.target_spin, 2, 1)

        cap_row = QtWidgets.QHBoxLayout()
        cap_row.setSpacing(5)
        self.cap_mode = QtWidgets.QComboBox()
        self.cap_mode.addItem("Off", 0)
        self.cap_mode.addItem("Auto (refresh)", -1)
        self.cap_mode.addItem("Custom", 1)
        self.cap_mode.setToolTip(
            "Presented-frame cap: off, detected display refresh, or a custom "
            "presented rate. Also sets the automatic source gate = cap / "
            "multiplier.")
        self.cap_mode.currentIndexChanged.connect(self._on_cap_mode)
        self.cap_spin = QtWidgets.QSpinBox()
        self.cap_spin.setRange(20, 1000)
        self.cap_spin.setSingleStep(5)
        self.cap_spin.setSuffix(" fps")
        self.cap_spin.setKeyboardTracking(False)
        self.cap_spin.setValue(165)
        self.cap_spin.setToolTip(
            "Custom presented-frame cap (20..1000 fps).")
        self.cap_spin.valueChanged.connect(self._on_cap)
        cap_row.addWidget(self.cap_mode, 1)
        cap_row.addWidget(self.cap_spin)
        form.addWidget(QtWidgets.QLabel("Max presented"), 3, 0)
        form.addLayout(cap_row, 3, 1)
        self._set_cap_value(0)
        layout.addLayout(form)

        self.note_label = QtWidgets.QLabel("")
        self.note_label.setObjectName("note")
        self.note_label.setWordWrap(True)
        layout.addWidget(self.note_label)

        footer = QtWidgets.QHBoxLayout()
        footer.setSpacing(6)
        self.reset_button = QtWidgets.QPushButton("Reset live")
        self.reset_button.setToolTip(
            "Drop the live overrides and return to the saved config values")
        self.reset_button.clicked.connect(self._on_reset)
        self.pick_button = QtWidgets.QPushButton("Pick game")
        self.pick_button.setToolTip(
            "Pick a running game window in the control panel to attach it live")
        self.pick_button.clicked.connect(lambda: launch_gui(["--pick"]))
        self.detach_button = QtWidgets.QPushButton("Detach")
        self.detach_button.setToolTip(
            "Stop frame generation for the active game and let it present "
            "natively")
        self.detach_button.setEnabled(False)
        self.detach_button.clicked.connect(self._on_detach)
        self.panel_button = QtWidgets.QPushButton("Control panel")
        self.panel_button.setToolTip("Open the full OpenFG control panel")
        self.panel_button.clicked.connect(launch_gui)
        opacity_label = QtWidgets.QLabel("Opacity")
        opacity_label.setObjectName("status")
        self.opacity_slider = QtWidgets.QSlider(QtCore.Qt.Horizontal)
        self.opacity_slider.setRange(25, 100)
        self.opacity_slider.setValue(self.opacity_pct)
        self.opacity_slider.setFixedWidth(64)
        self.opacity_slider.setToolTip("OSD background transparency")
        self.opacity_slider.valueChanged.connect(self._on_opacity)
        footer.addWidget(self.reset_button)
        footer.addWidget(self.pick_button)
        footer.addWidget(self.detach_button)
        footer.addWidget(self.panel_button)
        footer.addStretch(1)
        footer.addWidget(opacity_label)
        footer.addWidget(self.opacity_slider)
        layout.addLayout(footer)

        self._controls = (
            self.overlay_check,
            self.pause_check,
            self.benchmark_check,
            *self.mult_buttons.values(),
            self.fill_mode,
            self.fill_spin,
            self.target_spin,
            self.cap_mode,
            self.cap_spin,
            self.reset_button,
        )

    def _apply_opacity(self):
        alpha = int(round(255 * self.opacity_pct / 100.0))
        self.setStyleSheet(_style(alpha))
        self.settings.setValue("opacity", self.opacity_pct)

    def _on_opacity(self, value):
        self.opacity_pct = int(value)
        self._apply_opacity()

    def _restore_geometry(self):
        geometry = self.settings.value("geometry")
        if geometry is not None and self.restoreGeometry(geometry):
            return
        self.adjustSize()
        screen = QtWidgets.QApplication.primaryScreen()
        if not screen:
            return
        area = screen.availableGeometry()
        width = max(self.sizeHint().width(), 430)
        self.resize(width, self.sizeHint().height())
        self.move(area.right() - width - 28, area.top() + 72)

    def _save_geometry(self):
        self.settings.setValue("geometry", self.saveGeometry())

    def _tick(self):
        if self.toggle_requested:
            self.toggle_requested = False
            self.toggle_visible()
        if self.quit_requested:
            self.quit_requested = False
            QtWidgets.QApplication.quit()
            return
        self._sync_status()

    def toggle_visible(self):
        if self.isVisible():
            self._save_geometry()
            self.hide()
        else:
            self.show()
            self.raise_()
            self.activateWindow()

    def request_toggle(self):
        self.toggle_requested = True

    def request_quit(self):
        self.quit_requested = True

    def _tick_suppress(self):
        return time.monotonic() < self.suppress_until

    def _write(self, updates: dict):
        if self._loading or not self.active_pid:
            return False
        ok = update_control(self.active_pid, updates)
        if ok:
            self.suppress_until = time.monotonic() + 1.6
        return ok

    def _on_overlay(self, checked):
        if self._loading:
            return
        self._write({"overlay": bool(checked)})

    def _on_pause(self, checked):
        if self._loading:
            return
        self.pause_check.setText(
            "Resume generation" if checked else "Pause generation")
        self._write({"paused": bool(checked)})

    def _on_benchmark(self, checked):
        if self._loading:
            return
        self._write({"benchmark": bool(checked)})

    def _on_multiplier(self, value):
        if self._loading:
            return
        self._write({"multiplier": int(value)})

    def _fill_value(self):
        mode = int(self.fill_mode.currentData())
        return int(self.fill_spin.value()) if mode == 1 else mode

    def _set_fill_value(self, value):
        previous = self._loading
        self._loading = True
        try:
            value = int(value)
            if value < 0:
                self.fill_mode.setCurrentIndex(
                    max(0, self.fill_mode.findData(-1)))
            elif value > 0:
                self.fill_mode.setCurrentIndex(
                    max(0, self.fill_mode.findData(1)))
                self.fill_spin.setValue(min(1000, max(1, value)))
            else:
                self.fill_mode.setCurrentIndex(
                    max(0, self.fill_mode.findData(0)))
        finally:
            self._loading = previous
        self.fill_spin.setVisible(self.fill_mode.currentData() == 1)

    def _on_fill_mode(self):
        self.fill_spin.setVisible(self.fill_mode.currentData() == 1)
        if self._loading:
            return
        self._write({"fill_fps": self._fill_value()})

    def _on_fill(self, value):
        if self._loading:
            return
        self._write({"fill_fps": self._fill_value()})

    def _on_target(self, value):
        if self._loading:
            return
        self._write({"target_fps": int(value)})

    def _cap_value(self):
        mode = int(self.cap_mode.currentData())
        return int(self.cap_spin.value()) if mode == 1 else mode

    def _set_cap_value(self, value):
        previous = self._loading
        self._loading = True
        try:
            value = int(value)
            if value < 0:
                self.cap_mode.setCurrentIndex(
                    max(0, self.cap_mode.findData(-1)))
            elif value > 0:
                self.cap_mode.setCurrentIndex(
                    max(0, self.cap_mode.findData(1)))
                self.cap_spin.setValue(min(1000, max(20, value)))
            else:
                self.cap_mode.setCurrentIndex(
                    max(0, self.cap_mode.findData(0)))
        finally:
            self._loading = previous
        self.cap_spin.setVisible(self.cap_mode.currentData() == 1)

    def _on_cap_mode(self):
        self.cap_spin.setVisible(self.cap_mode.currentData() == 1)
        if self._loading:
            return
        self._write({"max_presented_fps": self._cap_value()})

    def _on_cap(self, value):
        if self._loading:
            return
        self._write({"max_presented_fps": self._cap_value()})

    def _on_detach(self):
        if self._loading or not self.active_pid:
            return
        if update_control(self.active_pid, {"attached": False}):
            self.suppress_until = time.monotonic() + 1.6
            self.detach_button.setEnabled(False)
            self.note_label.setText(
                "Detached; the game is presenting natively.")

    def _on_reset(self):
        if self._loading or not self.active_pid:
            return
        # Reset live tuning to the saved config, but keep a live attachment
        # alive; Stop frame generation (or attached = false) is the explicit
        # detach action.
        current = read_control()
        attached = (int(current.get("pid", 0)) == self.active_pid and
                    current.get("attached") is True)
        if attached:
            ok = update_control(self.active_pid, {
                "attached": True,
                "overlay": None,
                "paused": None,
                "benchmark": None,
                "multiplier": None,
                "fill_fps": None,
                "target_fps": None,
                "max_presented_fps": None,
                "overlay_position": None,
                "overlay_margin": None,
                "overlay_opacity": None,
                "overlay_size": None,
                "overlay_font": None,
                "overlay_detail": None,
                "overlay_theme": None,
                "overlay_single_line": None,
                "overlay_items": None,
            })
        else:
            ok = clear_control(self.active_pid)
        if not ok:
            return
        self.suppress_until = time.monotonic() + 2.0
        self.note_label.setText("Live overrides cleared; showing config values.")

    def _set_enabled_controls(self, enabled: bool):
        for widget in self._controls:
            widget.setEnabled(enabled)

    def _load_from_status(self, status: dict):
        self._loading = True
        try:
            overlay = bool(status.get("overlay", False))
            paused = bool(status.get("paused", False)) or \
                status.get("state") == "paused"
            self.overlay_check.setChecked(overlay)
            self.pause_check.setChecked(paused)
            self.pause_check.setText(
                "Resume generation" if paused else "Pause generation")
            self.benchmark_check.setChecked(
                bool(status.get("benchmark", False)))
            multiplier = int(status.get("multiplier", 2))
            for value, button in self.mult_buttons.items():
                button.setChecked(value == multiplier)
            if not self.fill_spin.hasFocus() and not self.fill_mode.hasFocus():
                self._set_fill_value(
                    int(round(status.get("fill_fps", 0))))
            if not self.target_spin.hasFocus():
                self.target_spin.setValue(int(status.get("target_fps", 0)))
            if not self.cap_spin.hasFocus() and not self.cap_mode.hasFocus():
                self._set_cap_value(
                    int(status.get("max_presented_fps", 0)))
        except (TypeError, ValueError):
            pass
        finally:
            self._loading = False

    def _update_readouts(self, status: dict | None, stale: bool):
        if stale or not status:
            self.fps_label.setText("—")
            self.state_label.setText("OFFLINE")
            self.state_label.setStyleSheet("color:#7f8b98; font-weight:600;")
            self.process_label.setText("no active game")
            self.detail_label.setText("app → presented fps")
            self.note_label.setText(
                "No attached game. Use Pick game in the control panel to "
                "start frame generation on a running window.")
            self.dot.setStyleSheet("color:#6b7280;")
            return

        process = str(status.get("process") or "unknown")
        app_fps = float(status.get("app_fps", 0.0) or 0.0)
        presented = float(status.get("presented_fps", 0.0) or 0.0)
        overhead = float(status.get("overhead_ms", 0.0) or 0.0)
        benchmark = bool(status.get("benchmark", False))
        bench_p50 = float(status.get("benchmark_p50_ms", 0.0) or 0.0)
        bench_p95 = float(status.get("benchmark_p95_ms", 0.0) or 0.0)
        bench_low1 = float(status.get("benchmark_low1_fps", 0.0) or 0.0)
        state = str(status.get("state") or "idle")
        paused = bool(status.get("paused")) or state == "paused"
        self.fps_label.setText(f"{app_fps:.1f} → {presented:.1f} fps")
        self.process_label.setText(process)
        if benchmark:
            self.detail_label.setText(
                f"{overhead:.2f} ms overhead · p50 {bench_p50:.1f} / "
                f"p95 {bench_p95:.1f} ms · 1% low {bench_low1:.1f}")
        else:
            self.detail_label.setText(
                f"app → presented  ·  {overhead:.2f} ms overhead")
        if paused:
            badge, color, dot = "PAUSED", "#e5c07b", "#d29922"
        elif state == "generating":
            badge, color, dot = "GENERATING", "#7ec699", "#2ea043"
        else:
            badge, color, dot = "IDLE", "#8ab4f8", "#3b6ea8"
        self.state_label.setText(badge)
        self.state_label.setStyleSheet(f"color:{color}; font-weight:700;")
        self.dot.setStyleSheet(f"color:{dot};")
        generator = str(status.get("generator") or "ffx")
        performance = bool(status.get("performance_mode"))
        cap = status.get("max_presented_fps", 0)
        cap_text = "auto" if int(cap) < 0 else ("off" if int(cap) == 0
                                               else f"{int(cap)} fps")
        fill = int(status.get("fill_fps", 0) or 0)
        fill_text = ("fill refresh" if fill < 0
                     else f"fill {fill}" if fill > 0 else "")
        vrr_text = ("VRR active" if status.get("vrr_enabled")
                    else "VRR capable" if status.get("vrr_capable") else "")
        note = (
            f"{generator} · {'half-res' if performance else 'full-res'} · "
            f"cap {cap_text}")
        if fill_text:
            note += f" · {fill_text}"
        if vrr_text:
            note += f" · {vrr_text}"
        note += " · generator/GPU need a restart"
        if benchmark:
            note += " · benchmark recording"
        self.note_label.setText(note)
        if benchmark:
            self.detail_label.setToolTip(
                f"CSV: {status.get('benchmark_csv', '')}\n"
                f"Summary: {status.get('benchmark_json', '')}")
        else:
            self.detail_label.setToolTip("")

    def _sync_status(self):
        status = read_status()
        stale = status_is_stale(status, stale_ms=OSD_STALE_MS)
        pid = 0
        if not stale and status:
            try:
                pid = int(status.get("pid", 0))
            except (TypeError, ValueError):
                pid = 0
        self._update_readouts(status, stale or pid <= 0)
        if stale or not status or pid <= 0:
            self.active_pid = 0
            self._set_enabled_controls(False)
            self.detach_button.setEnabled(False)
            return

        self._set_enabled_controls(True)
        self.detach_button.setEnabled(True)
        if pid != self.active_pid:
            self.active_pid = pid
            self.suppress_until = 0.0
            self._load_from_status(status)
        elif not self._tick_suppress():
            self._load_from_status(status)

    def mousePressEvent(self, event):
        if event.button() == QtCore.Qt.LeftButton:
            handle = self.windowHandle()
            if handle is not None and handle.startSystemMove():
                event.accept()
                return
            self._drag_offset = event.globalPosition().toPoint() - \
                self.frameGeometry().topLeft()
            event.accept()
            return
        super().mousePressEvent(event)

    def mouseMoveEvent(self, event):
        if event.buttons() & QtCore.Qt.LeftButton and \
                hasattr(self, "_drag_offset"):
            self.move(event.globalPosition().toPoint() - self._drag_offset)
            event.accept()
            return
        super().mouseMoveEvent(event)

    def mouseReleaseEvent(self, event):
        self._drag_offset = None
        super().mouseReleaseEvent(event)

    def keyPressEvent(self, event):
        if event.key() == QtCore.Qt.Key_Escape:
            self.toggle_visible()
            event.accept()
            return
        super().keyPressEvent(event)

    def hideEvent(self, event):
        self._save_geometry()
        super().hideEvent(event)

    def closeEvent(self, event):
        self._save_geometry()
        self.sync_timer.stop()
        # Explicitly quit: closing a Qt::Tool window can otherwise leave the
        # process (and its stale pid file / stopped timer) alive, so later
        # toggle requests could never reopen it.
        event.accept()
        QtWidgets.QApplication.quit()


def _write_pid_file():
    path = osd_pid_path()
    try:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(str(os.getpid()), encoding="utf-8")
    except OSError:
        pass
    return path


def _remove_pid_file(path: Path):
    try:
        if path.read_text(encoding="utf-8").strip() == str(os.getpid()):
            path.unlink()
    except OSError:
        pass


def main() -> int:
    existing = read_osd_pid()
    if existing and existing != os.getpid():
        try:
            os.kill(existing, signal.SIGUSR1)
        except OSError:
            pass
        return 0

    app = QtWidgets.QApplication(sys.argv)
    app.setApplicationName("openfg-osd")
    app.setApplicationDisplayName("OpenFG OSD")
    app.setQuitOnLastWindowClosed(True)
    wheel_guard = WheelGuard(app)
    app.installEventFilter(wheel_guard)
    icon_path = Path(__file__).resolve().with_name("openfg.svg")
    if icon_path.is_file():
        app.setWindowIcon(QtGui.QIcon(str(icon_path)))

    window = OsdWindow()

    def on_signal(signum, _frame):
        if signum == signal.SIGUSR1:
            window.request_toggle()
        else:
            window.request_quit()

    # Install handlers before publishing the pid file so an immediate toggle
    # from the tray/control panel cannot kill the process with SIGUSR1.
    signal.signal(signal.SIGUSR1, on_signal)
    signal.signal(signal.SIGTERM, on_signal)
    signal.signal(signal.SIGINT, on_signal)

    pid_path = _write_pid_file()
    app.aboutToQuit.connect(lambda: _remove_pid_file(pid_path))
    app.aboutToQuit.connect(window._save_geometry)

    try:
        parent_pid = int(os.environ.get("OPENFG_OSD_PARENT_PID", "0"))
    except ValueError:
        parent_pid = 0
    if parent_pid > 0:
        parent_timer = QtCore.QTimer(window)

        def check_parent():
            if not pid_alive(parent_pid):
                parent_timer.stop()
                window.request_quit()

        parent_timer.timeout.connect(check_parent)
        parent_timer.start(1000)
        window._parent_timer = parent_timer

    # Keep the interpreter responsive to signals while Qt's loop runs.
    signal_timer = QtCore.QTimer()
    signal_timer.timeout.connect(lambda: None)
    signal_timer.start(250)

    window.show()
    window.raise_()
    window.activateWindow()
    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
