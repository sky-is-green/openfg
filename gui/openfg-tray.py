#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""OpenFG status tray.

Reads the status file written by the layer, exposes live overlay/pause
toggles, opens the translucent control OSD, and registers global shortcuts
through the XDG GlobalShortcuts portal when python-dbus/GLib is available.
"""

import queue
import shutil
import sys
import threading
import time
import uuid
from pathlib import Path

from PySide6 import QtCore, QtGui, QtWidgets

from openfg_shared import (
    STALE_MS,
    autostart_path,
    config_stamp,
    current_control_value,
    hotkey_to_trigger,
    launch_gui,
    load_hotkeys,
    read_status,
    status_is_stale,
    status_path,
    toggle_osd,
    update_control,
)

try:
    import dbus
    import dbus.mainloop.glib
    from gi.repository import GLib
    HOTKEYS_AVAILABLE = True
except Exception:  # optional dependency: python-dbus + python-gobject
    dbus = None
    GLib = None
    HOTKEYS_AVAILABLE = False

APP_NAME = "OpenFG Status"
PORTAL_SERVICE = "org.freedesktop.portal.Desktop"
PORTAL_PATH = "/org/freedesktop/portal/desktop"
PORTAL_IFACE = "org.freedesktop.portal.GlobalShortcuts"

HOTKEY_ACTIONS = {
    "toggle_overlay": ("toggle-overlay", "Toggle the OpenFG FPS overlay"),
    "pause_generation": ("pause-generation", "Pause or resume OpenFG generation"),
    "toggle_osd": ("toggle-osd", "Open or hide the OpenFG live OSD"),
}


class GlobalShortcuts(QtCore.QObject):
    """GlobalShortcuts portal client.

    dbus-python and GLib run in a small worker thread; commands and events
    cross between threads through queues, and Qt signals are emitted on the
    main thread from a timer.
    """

    activated = QtCore.Signal(str)
    status = QtCore.Signal(str)

    def __init__(self, parent=None):
        super().__init__(parent)
        self._commands = queue.Queue()
        self._events = queue.Queue()
        self._available = HOTKEYS_AVAILABLE
        self._thread = None
        if self._available:
            self._thread = threading.Thread(
                target=self._worker, name="openfg-shortcuts", daemon=True)
            self._thread.start()
        self._event_timer = QtCore.QTimer(self)
        self._event_timer.timeout.connect(self._drain_events)
        self._event_timer.start(50)

    def available(self) -> bool:
        return self._available

    def _event(self, kind: str, payload: str):
        self._events.put((kind, payload))

    def _drain_events(self):
        while True:
            try:
                kind, payload = self._events.get_nowait()
            except queue.Empty:
                break
            if kind == "activated":
                self.activated.emit(payload)
            elif kind == "status":
                self.status.emit(payload)

    def start(self, bindings: dict):
        if not self._available:
            self.status.emit(
                "Global shortcuts unavailable (install python-dbus/python-gobject)")
            return
        shortcuts = []
        for config_key in ("toggle_overlay", "pause_generation", "toggle_osd"):
            sequence = (bindings.get(config_key) or "").strip()
            if not sequence:
                continue
            trigger = hotkey_to_trigger(sequence)
            if not trigger:
                print(
                    f"openfg-tray: ignoring invalid hotkey '{sequence}' "
                    f"for {config_key}", file=sys.stderr)
                continue
            action_id, description = HOTKEY_ACTIONS[config_key]
            shortcuts.append((action_id, description, trigger))
        self._commands.put(("start", shortcuts))

    def close(self):
        if self._available:
            self._commands.put(("close", None))

    def _worker(self):
        state = {
            "bus": None,
            "iface": None,
            "sender": "",
            "session": None,
            "session_match": None,
            "pending": {},
            "generation": 0,
            "loop": None,
        }
        try:
            dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
            state["bus"] = dbus.SessionBus()
            state["iface"] = dbus.Interface(
                state["bus"].get_object(PORTAL_SERVICE, PORTAL_PATH),
                PORTAL_IFACE)
            state["sender"] = state["bus"].get_unique_name() \
                .lstrip(":").replace(".", "_")
            state["loop"] = GLib.MainLoop()
            GLib.timeout_add(40, self._poll_commands, state)
            state["loop"].run()
        except Exception as error:
            self._event("status", f"Global shortcuts unavailable: {error}")

    def _poll_commands(self, state) -> bool:
        while True:
            try:
                command, payload = self._commands.get_nowait()
            except queue.Empty:
                break
            if command == "start":
                self._start_worker(state, payload)
            elif command == "close":
                self._close_session(state)
                if state["loop"] is not None:
                    state["loop"].quit()
                return False
        return True

    def _request_path(self, state, token: str) -> str:
        return (f"/org/freedesktop/portal/desktop/request/"
                f"{state['sender']}/{token}")

    def _session_path(self, state, token: str) -> str:
        return (f"/org/freedesktop/portal/desktop/session/"
                f"{state['sender']}/{token}")

    def _close_request(self, state, path: str):
        try:
            request = state["bus"].get_object(PORTAL_SERVICE, path)
            request.Close(
                dbus_interface="org.freedesktop.portal.Request",
                reply_handler=lambda *_: None,
                error_handler=lambda *_: None,
                timeout=1)
        except Exception:
            pass

    def _close_session(self, state):
        state["generation"] += 1
        for path, info in list(state["pending"].items()):
            match = info.get("match")
            if match is not None:
                try:
                    match.remove()
                except Exception:
                    pass
            self._close_request(state, path)
        state["pending"].clear()
        if state["session_match"] is not None:
            try:
                state["session_match"].remove()
            except Exception:
                pass
            state["session_match"] = None
        if state["session"]:
            try:
                session = state["bus"].get_object(
                    PORTAL_SERVICE, state["session"])
                session.Close(
                    dbus_interface="org.freedesktop.portal.Session",
                    reply_handler=lambda *_: None,
                    error_handler=lambda *_: None,
                    timeout=1)
            except Exception:
                pass
        state["session"] = None

    def _add_response_match(self, state, path: str, generation: int, kind: str,
                            extra):
        def on_response(response, results):
            info = state["pending"].pop(path, None)
            if info is not None and info.get("match") is not None:
                try:
                    info["match"].remove()
                except Exception:
                    pass
            if generation != state["generation"]:
                return
            self._on_response(state, generation, kind, extra, response, results)

        match = state["bus"].add_signal_receiver(
            on_response,
            signal_name="Response",
            dbus_interface="org.freedesktop.portal.Request",
            path=path,
        )
        state["pending"][path] = {"match": match}

    def _start_worker(self, state, shortcuts):
        self._close_session(state)
        generation = state["generation"]
        session_token = "sess" + uuid.uuid4().hex[:12]
        request_token = "req" + uuid.uuid4().hex[:12]
        request_path = self._request_path(state, request_token)
        session_path = self._session_path(state, session_token)
        self._add_response_match(
            state, request_path, generation, "create",
            {"session_path": session_path, "shortcuts": shortcuts})

        def on_error(error):
            info = state["pending"].pop(request_path, None)
            if info is not None and info.get("match") is not None:
                try:
                    info["match"].remove()
                except Exception:
                    pass
            if generation == state["generation"]:
                self._event("status", f"Global shortcuts failed: {error}")

        try:
            state["iface"].CreateSession(
                {
                    "handle_token": request_token,
                    "session_handle_token": session_token,
                },
                reply_handler=lambda *_: None,
                error_handler=on_error,
            )
        except Exception as error:
            self._event("status", f"Global shortcuts failed: {error}")

    def _on_response(self, state, generation, kind, extra, response, results):
        if kind == "create":
            if int(response) != 0:
                self._event("status", "Global shortcuts session was cancelled")
                self._close_session(state)
                return
            session = extra["session_path"]
            try:
                from_response = str(results.get("session_handle", ""))
                if from_response:
                    session = from_response
            except Exception:
                pass
            state["session"] = session

            def on_activated(session_handle, shortcut_id, timestamp, options):
                if generation == state["generation"]:
                    self._event("activated", str(shortcut_id))

            state["session_match"] = state["bus"].add_signal_receiver(
                on_activated,
                signal_name="Activated",
                dbus_interface=PORTAL_IFACE,
                path=session,
            )
            shortcuts = extra["shortcuts"]
            if not shortcuts:
                self._event("status", "No global shortcuts enabled")
                self._close_session(state)
                return
            bind_token = "bind" + uuid.uuid4().hex[:12]
            bind_path = self._request_path(state, bind_token)
            self._add_response_match(
                state, bind_path, generation, "bind", {})
            wrapped = [
                (dbus.String(action_id), {
                    dbus.String("description"): dbus.String(description),
                    dbus.String("preferred_trigger"): dbus.String(trigger),
                })
                for action_id, description, trigger in shortcuts
            ]

            def on_error(error):
                info = state["pending"].pop(bind_path, None)
                if info is not None and info.get("match") is not None:
                    try:
                        info["match"].remove()
                    except Exception:
                        pass
                if generation == state["generation"]:
                    self._event("status",
                                f"Global shortcut binding failed: {error}")
                    self._close_session(state)

            try:
                state["iface"].BindShortcuts(
                    dbus.ObjectPath(session),
                    wrapped,
                    "",
                    {"handle_token": bind_token},
                    reply_handler=lambda *_: None,
                    error_handler=on_error,
                )
            except Exception as error:
                self._event("status", f"Global shortcut binding failed: {error}")
                self._close_session(state)
        elif kind == "bind":
            if int(response) == 0:
                self._event("status", "Global shortcuts active")
            else:
                self._event("status", "Global shortcuts were not accepted")
                self._close_session(state)


class Tray(QtCore.QObject):
    def __init__(self, app):
        super().__init__()
        self.app = app
        self.path = status_path()
        self.status_data = None
        self.active_pid = 0
        self.suppress_until = 0.0
        self.tray = QtWidgets.QSystemTrayIcon(self.icon("#6b7280"), app)
        self.tray.setToolTip("OpenFG: no active game")
        self.menu = QtWidgets.QMenu()
        self.overlay_action = self.menu.addAction("FPS overlay")
        self.overlay_action.setCheckable(True)
        self.overlay_action.setToolTip(
            "Show or hide the diagnostic overlay in the active game")
        self.overlay_action.toggled.connect(self.toggle_overlay)
        self.pause_action = self.menu.addAction("Pause generation")
        self.pause_action.setCheckable(True)
        self.pause_action.setToolTip(
            "Pause or resume generation without restarting the game")
        self.pause_action.toggled.connect(self.toggle_pause)
        self.benchmark_action = self.menu.addAction("Record benchmark")
        self.benchmark_action.setCheckable(True)
        self.benchmark_action.setToolTip(
            "Toggle per-frame CSV/JSON benchmark recording for the active "
            "game without restarting it")
        self.benchmark_action.toggled.connect(self.toggle_benchmark)
        self.menu.addAction("Toggle live OSD", toggle_osd)
        self.menu.addAction("Pick game window…", lambda: launch_gui(["--pick"]))
        self.stop_action = self.menu.addAction("Stop frame generation")
        self.stop_action.setToolTip(
            "Detach live and let the active game present natively")
        self.stop_action.triggered.connect(self.stop_generation)
        self.menu.addSeparator()
        self.menu.addAction("Open Control Panel", launch_gui)
        self.menu.addAction("Open status folder", self.open_folder)
        self.autostart = self.menu.addAction("Start at login")
        self.autostart.setCheckable(True)
        self.autostart.setChecked(autostart_path().exists())
        self.autostart.toggled.connect(self.toggle_autostart)
        self.menu.addSeparator()
        self.menu.addAction("Quit", app.quit)
        self.tray.setContextMenu(self.menu)
        self.tray.activated.connect(self.activated)

        self.portal = GlobalShortcuts(self)
        self.portal.activated.connect(self.on_shortcut)
        self.portal.status.connect(self.on_hotkey_status)
        self.hotkeys = load_hotkeys()
        self.hotkey_stamp = config_stamp()
        QtCore.QTimer.singleShot(400, self.register_hotkeys)

        self.timer = QtCore.QTimer(self)
        self.timer.timeout.connect(self.refresh)
        self.timer.start(1000)
        self.refresh()
        self.tray.show()

    def shutdown(self):
        self.portal.close()
        self.tray.hide()

    def register_hotkeys(self):
        self.portal.start(self.hotkeys)

    def on_hotkey_status(self, message: str):
        lower = message.lower()
        if "unavailable" in lower or "failed" in lower or \
                "not accepted" in lower or "cancelled" in lower:
            print(f"openfg-tray: {message}", file=sys.stderr)

    def icon(self, color):
        pixmap = QtGui.QPixmap(64, 64)
        pixmap.fill(QtCore.Qt.transparent)
        painter = QtGui.QPainter(pixmap)
        painter.setRenderHint(QtGui.QPainter.Antialiasing)
        painter.setBrush(QtGui.QColor(color))
        painter.setPen(QtCore.Qt.NoPen)
        painter.drawEllipse(4, 4, 56, 56)
        painter.setPen(QtGui.QColor("#ffffff"))
        font = painter.font()
        font.setBold(True)
        font.setPixelSize(26)
        painter.setFont(font)
        painter.drawText(pixmap.rect(), QtCore.Qt.AlignCenter, "FG")
        painter.end()
        return QtGui.QIcon(pixmap)

    def _set_action_checked(self, action, checked: bool):
        action.blockSignals(True)
        action.setChecked(checked)
        action.blockSignals(False)

    def _sync_hotkeys(self):
        stamp = config_stamp()
        if stamp == self.hotkey_stamp:
            return
        self.hotkey_stamp = stamp
        updated = load_hotkeys()
        if updated != self.hotkeys:
            self.hotkeys = updated
            self.register_hotkeys()

    def refresh(self):
        self._sync_hotkeys()
        self.status_data = read_status(self.path)
        fresh = self.status_data and not status_is_stale(
            self.status_data, stale_ms=STALE_MS)
        if not fresh:
            self.active_pid = 0
            self.tray.setIcon(self.icon("#6b7280"))
            self.tray.setToolTip("OpenFG: no active game")
            self.overlay_action.setEnabled(False)
            self.pause_action.setEnabled(False)
            self.benchmark_action.setEnabled(False)
            self.stop_action.setEnabled(False)
            return

        try:
            self.active_pid = int(self.status_data.get("pid", 0))
        except (TypeError, ValueError):
            self.active_pid = 0
        state = str(self.status_data.get("state", "idle"))
        paused = bool(self.status_data.get("paused")) or state == "paused"
        generating = state == "generating"
        overlay = bool(self.status_data.get("overlay"))
        benchmark = bool(self.status_data.get("benchmark"))
        if generating:
            color = "#2ea043"
        elif paused:
            color = "#d29922"
        else:
            color = "#3b6ea8"
        self.tray.setIcon(self.icon(color))
        process = self.status_data.get("process", "unknown")
        app_fps = float(self.status_data.get("app_fps", 0.0) or 0.0)
        presented = float(self.status_data.get("presented_fps", 0.0) or 0.0)
        overhead = float(self.status_data.get("overhead_ms", 0.0) or 0.0)
        state_text = "paused" if paused else (
            "generating" if generating else "idle")
        tooltip = (
            f"OpenFG: {state_text}\n{process}\n"
            f"{app_fps:.1f} -> {presented:.1f} fps  ·  {overhead:.2f} ms\n"
            f"overlay {'on' if overlay else 'off'}")
        if self.status_data.get("vrr_enabled"):
            tooltip += "\nVRR active"
        elif self.status_data.get("vrr_capable"):
            tooltip += "\nVRR capable"
        if benchmark:
            tooltip += "\nbenchmark recording"
        self.tray.setToolTip(tooltip)
        self.overlay_action.setEnabled(self.active_pid > 0)
        self.pause_action.setEnabled(self.active_pid > 0)
        self.benchmark_action.setEnabled(self.active_pid > 0)
        self.stop_action.setEnabled(self.active_pid > 0)
        if time.monotonic() >= self.suppress_until:
            self._set_action_checked(self.overlay_action, overlay)
            self._set_action_checked(self.pause_action, paused)
            self._set_action_checked(self.benchmark_action, benchmark)

    def activated(self, reason):
        if reason == QtWidgets.QSystemTrayIcon.Trigger:
            launch_gui()

    def _write_live(self, updates: dict) -> bool:
        pid = self.active_pid
        if pid <= 0:
            return False
        if not update_control(pid, updates):
            return False
        self.suppress_until = time.monotonic() + 1.6
        return True

    def toggle_overlay(self, checked):
        if self.active_pid <= 0:
            return
        self._write_live({"overlay": bool(checked)})

    def toggle_pause(self, checked):
        if self.active_pid <= 0:
            return
        self._write_live({"paused": bool(checked)})

    def toggle_benchmark(self, checked):
        if self.active_pid <= 0:
            return
        self._write_live({"benchmark": bool(checked)})

    def stop_generation(self, _checked=False):
        pid = self.active_pid
        if pid <= 0:
            return
        if update_control(pid, {"attached": False}):
            self.suppress_until = time.monotonic() + 1.6
            self.stop_action.setEnabled(False)

    def toggle_live(self, key: str):
        status = read_status(self.path)
        pid = self.active_pid
        if pid <= 0 or not status:
            return
        current = current_control_value(pid, key, status)
        if current is None:
            current = bool(status.get(key, False))
        value = not bool(current)
        if not self._write_live({key: value}):
            return
        if key == "overlay":
            self._set_action_checked(self.overlay_action, value)
        elif key == "paused":
            self._set_action_checked(self.pause_action, value)

    def on_shortcut(self, shortcut_id: str):
        if shortcut_id == "toggle-osd":
            toggle_osd()
        elif shortcut_id == "toggle-overlay":
            self.toggle_live("overlay")
        elif shortcut_id == "pause-generation":
            self.toggle_live("paused")

    def open_folder(self):
        path = status_path().parent
        path.mkdir(parents=True, exist_ok=True)
        QtGui.QDesktopServices.openUrl(
            QtCore.QUrl.fromLocalFile(str(path)))

    def toggle_autostart(self, enabled):
        path = autostart_path()
        if enabled:
            path.parent.mkdir(parents=True, exist_ok=True)
            launcher = shutil.which("openfg-tray")
            command = launcher or f"{sys.executable} {Path(__file__).resolve()}"
            path.write_text(
                "[Desktop Entry]\n"
                "Type=Application\n"
                f"Name={APP_NAME}\n"
                f"Exec={command}\n"
                "Icon=openfg\n"
                "Terminal=false\n"
                "X-GNOME-Autostart-enabled=true\n",
                encoding="utf-8")
        else:
            try:
                path.unlink()
            except FileNotFoundError:
                pass


def main() -> int:
    app = QtWidgets.QApplication(sys.argv)
    app.setApplicationName("openfg-tray")
    app.setApplicationDisplayName(APP_NAME)
    app.setDesktopFileName("openfg-tray")
    app.setQuitOnLastWindowClosed(False)
    if not QtWidgets.QSystemTrayIcon.isSystemTrayAvailable():
        print("openfg-tray: no system tray available", file=sys.stderr)
        return 1
    icon_path = Path(__file__).resolve().with_name("openfg.svg")
    if icon_path.is_file():
        app.setWindowIcon(QtGui.QIcon(str(icon_path)))
    tray = Tray(app)
    app.aboutToQuit.connect(tray.shutdown)
    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
