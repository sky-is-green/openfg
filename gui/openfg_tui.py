#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""OpenFG full-screen terminal UI.

A btop-inspired, mouse-clickable terminal control panel for the OpenFG layer:
border panels, live status, clickable tabs/buttons/rows, popup editors and
scrollable lists. It is the interactive mode of ``openfg-cli ui``; the plain
line menu remains available with ``--plain`` or when piped.
"""

import functools
import locale
import os
import select
import shutil
import signal
import subprocess
import sys
import termios
import time
import tty
import unicodedata
from pathlib import Path

import openfg_diagnostics
import openfg_games
import openfg_profiles
import openfg_steam
from openfg_cli_common import (
    APP_VERSION,
    FIELD_CHOICES,
    FIELD_HINTS,
    FIELD_LABELS,
    GROUP_FIELDS,
    GROUP_LABELS,
    OVERLAY_DETAILS,
    OVERLAY_FONTS,
    OVERLAY_ITEMS,
    OVERLAY_POSITIONS,
    active_status,
    find_cli,
    find_probe,
    format_cap,
    format_field_value,
    format_fill,
    overlay_diagnostic_text,
    parse_bool,
    parse_field_value,
    parse_theme_file,
    profile_files,
    run_cli_validate,
    theme_check,
    validate_config_data,
)
from openfg_config import default_config, load_config, save_config_to
from openfg_shared import (
    clear_control,
    config_path,
    control_path,
    current_control_value,
    launch_gui,
    list_overlay_themes,
    profiles_dir,
    read_control,
    read_status,
    state_dir,
    status_is_stale,
    status_path,
    theme_path,
    themes_dir,
    update_control,
)

# ---- styles and canvas --------------------------------------------------

# Monochrome palette: black, white and a few grays for hierarchy. Emphasis
# comes from bold, underline and reverse-video blocks rather than color.
C_BG = (0, 0, 0)
C_PANEL = (0, 0, 0)
C_PANEL_HI = (26, 26, 26)
C_INPUT = (0, 0, 0)
C_BORDER = (128, 128, 128)
C_BORDER_DIM = (64, 64, 64)
C_TEXT = (238, 238, 238)
C_MUTED = (164, 164, 164)
C_DIM = (102, 102, 102)
C_ACCENT = (255, 255, 255)
C_ACCENT2 = (255, 255, 255)
C_GREEN = (255, 255, 255)
C_YELLOW = (255, 255, 255)
C_RED = (255, 255, 255)
C_BLUE = (255, 255, 255)
C_PURPLE = (220, 220, 220)
C_DARK = (0, 0, 0)
C_WHITE = (255, 255, 255)
C_FOCUS = (255, 255, 255)
C_SELECT = (40, 40, 40)
C_HEADER_BG = (18, 18, 18)
C_FOOTER_BG = (14, 14, 14)
C_LOGO_BG = C_WHITE

TRUECOLOR = True
UNICODE = True
ST = None


def _to256(rgb):
    r, g, b = rgb
    if r == g == b:
        if r < 8:
            return 16
        if r > 248:
            return 231
        return 232 + round((r - 8) / 247 * 24)
    return 16 + 36 * round(r / 255 * 5) + 6 * round(g / 255 * 5) + \
        round(b / 255 * 5)


@functools.lru_cache(maxsize=4096)
def sgr(fg=None, bg=None, bold=False, dim=False, underline=False,
        reverse=False):
    parts = []
    if bold:
        parts.append("1")
    if dim:
        parts.append("2")
    if underline:
        parts.append("4")
    if reverse:
        parts.append("7")
    if fg is not None:
        if TRUECOLOR:
            parts.append(f"38;2;{fg[0]};{fg[1]};{fg[2]}")
        else:
            parts.append(f"38;5;{_to256(fg)}")
    if bg is not None:
        if TRUECOLOR:
            parts.append(f"48;2;{bg[0]};{bg[1]};{bg[2]}")
        else:
            parts.append(f"48;5;{_to256(bg)}")
    return "\x1b[0" + (";" + ";".join(parts) if parts else "") + "m"


def init_styles():
    global ST
    from types import SimpleNamespace
    ST = SimpleNamespace(
        default=sgr(fg=C_TEXT, bg=C_BG),
        header=sgr(fg=C_WHITE, bg=C_HEADER_BG),
        header_muted=sgr(fg=C_MUTED, bg=C_HEADER_BG),
        header_accent=sgr(fg=C_WHITE, bg=C_HEADER_BG, bold=True),
        logo_open=sgr(fg=C_WHITE, bg=C_HEADER_BG, bold=True),
        logo_fg=sgr(fg=C_DARK, bg=C_LOGO_BG, bold=True),
        logo_sep=sgr(fg=C_BORDER, bg=C_HEADER_BG),
        tab_bar=sgr(fg=C_MUTED, bg=C_BG),
        tab=sgr(fg=C_MUTED, bg=C_BG),
        tab_active=sgr(fg=C_DARK, bg=C_WHITE, bold=True),
        tab_focus=sgr(fg=C_WHITE, bg=C_SELECT, bold=True),
        panel=sgr(fg=C_TEXT, bg=C_PANEL),
        panel_hi=sgr(fg=C_TEXT, bg=C_PANEL_HI),
        border=sgr(fg=C_BORDER, bg=C_PANEL),
        border_dim=sgr(fg=C_BORDER_DIM, bg=C_PANEL),
        border_accent=sgr(fg=C_WHITE, bg=C_PANEL, bold=True),
        title=sgr(fg=C_WHITE, bg=C_PANEL, bold=True),
        title_dim=sgr(fg=C_MUTED, bg=C_PANEL, bold=True),
        text=sgr(fg=C_TEXT, bg=C_PANEL),
        text_bold=sgr(fg=C_WHITE, bg=C_PANEL, bold=True),
        muted=sgr(fg=C_MUTED, bg=C_PANEL),
        dim=sgr(fg=C_DIM, bg=C_PANEL),
        accent=sgr(fg=C_WHITE, bg=C_PANEL, bold=True),
        green=sgr(fg=C_WHITE, bg=C_PANEL, bold=True),
        yellow=sgr(fg=C_WHITE, bg=C_PANEL, bold=True, underline=True),
        red=sgr(fg=C_WHITE, bg=C_PANEL, bold=True, underline=True),
        blue=sgr(fg=C_TEXT, bg=C_PANEL, bold=True),
        purple=sgr(fg=C_TEXT, bg=C_PANEL),
        bg_text=sgr(fg=C_TEXT, bg=C_BG),
        bg_muted=sgr(fg=C_MUTED, bg=C_BG),
        bg_accent=sgr(fg=C_WHITE, bg=C_BG, bold=True),
        bg_green=sgr(fg=C_DARK, bg=C_WHITE, bold=True),
        bg_yellow=sgr(fg=C_WHITE, bg=C_BG, bold=True, underline=True),
        bg_red=sgr(fg=C_DARK, bg=C_WHITE, bold=True),
        bg_dim=sgr(fg=C_DIM, bg=C_BG),
        button=sgr(fg=C_TEXT, bg=C_PANEL_HI, bold=True),
        button_focus=sgr(fg=C_DARK, bg=C_WHITE, bold=True, underline=True),
        button_focus_dim=sgr(fg=C_WHITE, bg=C_SELECT, bold=True,
                             underline=True),
        button_on=sgr(fg=C_DARK, bg=C_WHITE, bold=True),
        button_warn=sgr(fg=C_DARK, bg=C_WHITE, bold=True, underline=True),
        button_orange=sgr(fg=C_DARK, bg=C_WHITE, bold=True),
        button_off=sgr(fg=C_MUTED, bg=C_PANEL_HI),
        button_blue=sgr(fg=C_DARK, bg=C_WHITE, bold=True),
        row=sgr(fg=C_TEXT, bg=C_PANEL),
        row_focus=sgr(fg=C_DARK, bg=C_WHITE, bold=True),
        row_selected=sgr(fg=C_WHITE, bg=C_SELECT, bold=True),
        row_dim_focus=sgr(fg=C_DARK, bg=C_WHITE),
        footer=sgr(fg=C_TEXT, bg=C_FOOTER_BG),
        footer_muted=sgr(fg=C_MUTED, bg=C_FOOTER_BG),
        footer_hint=sgr(fg=C_DIM, bg=C_FOOTER_BG),
        footer_ok=sgr(fg=C_WHITE, bg=C_FOOTER_BG, bold=True),
        footer_err=sgr(fg=C_DARK, bg=C_WHITE, bold=True),
        footer_warn=sgr(fg=C_WHITE, bg=C_FOOTER_BG, bold=True,
                        underline=True),
        popup=sgr(fg=C_TEXT, bg=C_PANEL_HI),
        popup_border=sgr(fg=C_WHITE, bg=C_PANEL_HI, bold=True),
        popup_title=sgr(fg=C_WHITE, bg=C_PANEL_HI, bold=True),
        popup_muted=sgr(fg=C_MUTED, bg=C_PANEL_HI),
        popup_text=sgr(fg=C_TEXT, bg=C_PANEL_HI),
        popup_bold=sgr(fg=C_WHITE, bg=C_PANEL_HI, bold=True),
        popup_error=sgr(fg=C_WHITE, bg=C_PANEL_HI, bold=True,
                        underline=True),
        input=sgr(fg=C_WHITE, bg=C_INPUT),
        input_dim=sgr(fg=C_MUTED, bg=C_INPUT),
        input_sel=sgr(fg=C_DARK, bg=C_WHITE, bold=True),
        item_sel=sgr(fg=C_DARK, bg=C_WHITE, bold=True),
        item_focus=sgr(fg=C_DARK, bg=C_WHITE, bold=True),
        item=sgr(fg=C_TEXT, bg=C_PANEL_HI),
        item_muted=sgr(fg=C_MUTED, bg=C_PANEL_HI),
    )


def setup_environment():
    global TRUECOLOR, UNICODE
    force_256 = os.environ.get("OPENFG_256COLOR", "").lower() in (
        "1", "true", "yes")
    TRUECOLOR = not force_256 and os.environ.get(
        "NO_COLOR", "") == "" and sys.stdout.isatty()
    encoding = (getattr(sys.stdout, "encoding", "") or "").lower()
    unicode_ok = "utf" in encoding
    if not unicode_ok:
        try:
            unicode_ok = "utf" in (locale.getpreferredencoding(False) or "").lower()
        except Exception:
            unicode_ok = False
    UNICODE = unicode_ok and not os.environ.get("OPENFG_ASCII")
    init_styles()


def char_width(ch: str) -> int:
    if not ch:
        return 0
    if unicodedata.combining(ch):
        return 0
    if unicodedata.east_asian_width(ch) in ("W", "F"):
        return 2
    return 1


def text_width(text: str) -> int:
    return sum(char_width(ch) for ch in text)


def truncate(text: str, width: int) -> str:
    if width <= 0:
        return ""
    out = []
    used = 0
    for ch in str(text):
        cw = char_width(ch)
        if used + cw > width:
            break
        out.append(ch)
        used += cw
    return "".join(out)


def truncate_mid(text: str, width: int) -> str:
    text = str(text)
    if text_width(text) <= width:
        return text
    if width <= 1:
        return truncate(text, width)
    keep = max(1, width - 1)
    head = keep // 2
    tail = keep - head
    return truncate(text, head) + "…" + (
        _tail_width(text, tail) if UNICODE else _tail_width(text, tail))


def _tail_width(text, width):
    if width <= 0:
        return ""
    out = []
    used = 0
    for ch in reversed(text):
        cw = char_width(ch)
        if used + cw > width:
            break
        out.append(ch)
        used += cw
    return "".join(reversed(out))


def pad(text: str, width: int) -> str:
    text = truncate(text, width)
    return text + " " * max(0, width - text_width(text))


def wrap_text(text: str, width: int) -> list[str]:
    if width <= 2:
        return [truncate(text, max(1, width))]
    out = []
    for paragraph in str(text).splitlines() or [""]:
        line = ""
        for word in paragraph.split(" "):
            candidate = word if not line else line + " " + word
            if text_width(candidate) <= width:
                line = candidate
                continue
            if line:
                out.append(line)
            while text_width(word) > width:
                out.append(truncate(word, width))
                word = _tail_after_width(word, width)
            line = word
        out.append(line)
    return out


def _tail_after_width(text, width):
    used = 0
    idx = 0
    for idx, ch in enumerate(text):
        cw = char_width(ch)
        if used + cw > width:
            return text[idx:]
        used += cw
    return ""


def hex_rgb(value: str, default=(255, 255, 255)):
    if not isinstance(value, str):
        return default
    value = value.strip().lstrip("#")
    if len(value) not in (6, 8):
        return default
    try:
        r = int(value[0:2], 16)
        g = int(value[2:4], 16)
        b = int(value[4:6], 16)
        a = int(value[6:8], 16) / 255.0 if len(value) == 8 else 1.0
    except ValueError:
        return default
    return r, g, b, a


def blend(fg, bg, alpha):
    return tuple(int(round(f * alpha + b * (1.0 - alpha)))
                 for f, b in zip(fg, bg))


def theme_colors(parsed: dict, base=C_PANEL):
    background = hex_rgb(parsed.get("background", "#000000ff"),
                         (0, 0, 0, 1.0))
    text = hex_rgb(parsed.get("text", "#ffffffff"), (255, 255, 255, 1.0))
    graph = hex_rgb(parsed.get("graph", "#ffffffff"), (255, 255, 255, 1.0))
    bg = blend(background[:3], base, background[3])
    fg = blend(text[:3], bg, text[3])
    gr = blend(graph[:3], bg, graph[3])
    return bg, fg, gr


class Canvas:
    def __init__(self, width: int, height: int):
        self.w = max(1, width)
        self.h = max(1, height)
        self.chars = [[" "] * self.w for _ in range(self.h)]
        self.styles = [[ST.default] * self.w for _ in range(self.h)]
        self.clicks = []
        self.focus = []
        self.cursor = None

    def fill(self, x, y, w, h, style, ch=" "):
        x0 = max(0, x)
        y0 = max(0, y)
        x1 = min(self.w, x + w)
        y1 = min(self.h, y + h)
        if x1 <= x0 or y1 <= y0:
            return
        for yy in range(y0, y1):
            row_chars = self.chars[yy]
            row_styles = self.styles[yy]
            for xx in range(x0, x1):
                row_chars[xx] = ch
                row_styles[xx] = style

    def put(self, x, y, text, style=None, max_width=None):
        if y < 0 or y >= self.h or x >= self.w:
            return
        style = style if style is not None else ST.default
        limit = self.w if max_width is None else min(self.w, x + max_width)
        if limit <= 0:
            return
        col = x
        for ch in str(text):
            if ch == "\n":
                break
            cw = char_width(ch)
            if cw == 0:
                continue
            if col < 0:
                col += cw
                continue
            if col + cw > limit:
                break
            if cw == 2 and col + 1 >= limit:
                break
            self.chars[y][col] = ch
            self.styles[y][col] = style
            if cw == 2:
                self.chars[y][col + 1] = ""
                self.styles[y][col + 1] = style
            col += cw

    def put_right(self, x_end, y, text, style=None, max_width=None):
        width = text_width(str(text))
        x = x_end - width
        if max_width is not None and width > max_width:
            text = truncate_mid(text, max_width)
            width = text_width(text)
            x = x_end - width
        self.put(x, y, text, style)

    def box(self, x, y, w, h, title="", style=None, border=None,
            title_style=None):
        if w < 2 or h < 2:
            return x + 1, y + 1, max(0, w - 2), max(0, h - 2)
        style = style or ST.panel
        border = border or ST.border
        self.fill(x, y, w, h, style)
        if UNICODE:
            tl, tr, bl, br, hz, vt = "╭", "╮", "╰", "╯", "─", "│"
        else:
            tl = tr = bl = br = "+"
            hz, vt = "-", "|"
        self.put(x, y, tl, border)
        self.put(x + w - 1, y, tr, border)
        self.put(x, y + h - 1, bl, border)
        self.put(x + w - 1, y + h - 1, br, border)
        for i in range(1, w - 1):
            self.put(x + i, y, hz, border)
            self.put(x + i, y + h - 1, hz, border)
        for j in range(1, h - 1):
            self.put(x, y + j, vt, border)
            self.put(x + w - 1, y + j, vt, border)
        if title and w >= 6:
            label = f" {title} "
            if text_width(label) > w - 4:
                label = " " + truncate(title, w - 6) + " "
            self.put(x + 2, y, label, title_style or ST.title)
        return x + 1, y + 1, w - 2, h - 2

    def hline(self, x, y, w, style, ch="─"):
        self.fill(x, y, w, 1, style, ch)

    def add_click(self, x, y, w, h, action, focus_index=None):
        self.clicks.append((x, y, w, h, action, focus_index))

    def add_focus(self, action, on_focus=None):
        index = len(self.focus)
        self.focus.append((action, on_focus))
        return index

    def hit(self, x, y):
        for cx, cy, cw, ch, action, focus_index in reversed(self.clicks):
            if cx <= x < cx + cw and cy <= y < cy + ch:
                return action, focus_index
        return None, None


# ---- terminal/input -----------------------------------------------------

class Terminal:
    def __init__(self):
        self.fd = sys.stdin.fileno()
        self.saved = None
        self.resized = False
        self._old_winch = None

    def __enter__(self):
        self.saved = termios.tcgetattr(self.fd)
        tty.setraw(self.fd)
        try:
            self._old_winch = signal.signal(
                signal.SIGWINCH, self._on_winch)
        except Exception:
            self._old_winch = None
        out = sys.stdout
        out.write("\x1b[?1049h\x1b[?25l")
        # SGR mouse reporting (click + wheel), no focus/any-motion flood.
        out.write("\x1b[?1000h\x1b[?1006h")
        out.flush()
        return self

    def _on_winch(self, _signum, _frame):
        self.resized = True

    def __exit__(self, *_exc):
        try:
            sys.stdout.write(
                "\x1b[0m\x1b[?1000l\x1b[?1006l\x1b[?25h\x1b[?1049l")
            sys.stdout.flush()
        except Exception:
            pass
        try:
            if self._old_winch is not None:
                signal.signal(signal.SIGWINCH, self._old_winch)
        except Exception:
            pass
        if self.saved is not None:
            termios.tcsetattr(self.fd, termios.TCSADRAIN, self.saved)

    def size(self):
        try:
            size = os.get_terminal_size(self.fd)
            return max(1, size.columns), max(1, size.lines)
        except OSError:
            fallback = shutil.get_terminal_size((100, 30))
            return max(1, fallback.columns), max(1, fallback.lines)

    def show(self, canvas: Canvas):
        out = sys.stdout
        chunks = ["\x1b[?25l"]
        for y in range(canvas.h):
            chunks.append(f"\x1b[{y + 1};1H")
            last = None
            row_chars = canvas.chars[y]
            row_styles = canvas.styles[y]
            for x in range(canvas.w):
                style = row_styles[x]
                if style != last:
                    chunks.append("\x1b[0m")
                    chunks.append(style)
                    last = style
                ch = row_chars[x]
                if ch:
                    chunks.append(ch)
            chunks.append("\x1b[0m")
        if canvas.cursor is not None:
            cx, cy = canvas.cursor
            chunks.append(f"\x1b[{cy + 1};{cx + 1}H\x1b[?25h")
        out.write("".join(chunks))
        out.flush()


class InputReader:
    def __init__(self, fd):
        self.fd = fd
        self.buffer = b""

    def _parse_csi(self):
        buf = self.buffer
        if len(buf) < 2 or buf[0:1] != b"\x1b":
            return None, 0
        if buf[1:2] == b"[":
            i = 2
            while i < len(buf) and not (0x40 <= buf[i] <= 0x7E):
                i += 1
            if i >= len(buf):
                return None, 0
            final = chr(buf[i])
            body = buf[2:i].decode("ascii", "replace")
            consumed = i + 1
            if body.startswith("<") and final in "Mm":
                parts = body[1:].split(";")
                if len(parts) == 3:
                    try:
                        button, mx, my = (int(p) for p in parts)
                    except ValueError:
                        return ("none",), consumed
                    return ("mouse", button, mx - 1, my - 1,
                            final == "M"), consumed
                return ("none",), consumed
            if body.startswith("?"):
                return ("none",), consumed
            modifier = 1
            if ";" in body:
                pieces = body.split(";")
                if len(pieces) >= 2 and pieces[1].isdigit():
                    modifier = int(pieces[1])
            key = None
            if final == "A":
                key = "up"
            elif final == "B":
                key = "down"
            elif final == "C":
                key = "right"
            elif final == "D":
                key = "left"
            elif final == "H":
                key = "home"
            elif final == "F":
                key = "end"
            elif final == "Z":
                key = "shift_tab"
            elif final == "~":
                code = body.split(";")[0]
                key = {"1": "home", "7": "home", "4": "end", "8": "end",
                       "5": "pgup", "6": "pgdn", "3": "delete"}.get(code)
            if key is None:
                return ("none",), consumed
            if modifier in (2, 6) and key in ("up", "down"):
                # Shift/ctrl-arrow: ignore modifier for focus movement.
                pass
            return ("key", key), consumed
        if buf[1:2] == b"O":
            if len(buf) < 3:
                return None, 0
            final = chr(buf[2])
            key = {"A": "up", "B": "down", "C": "right", "D": "left",
                   "H": "home", "F": "end"}.get(final)
            if key:
                return ("key", key), 3
            return ("none",), 3
        # Alt+key: consume ESC plus the next byte as Esc for simplicity.
        return ("key", "esc"), 1

    def _parse(self):
        buf = self.buffer
        if not buf:
            return None, 0
        b0 = buf[0]
        if b0 == 0x1B:
            return self._parse_csi()
        if b0 in (10, 13):
            return ("key", "enter"), 1
        if b0 == 9:
            return ("key", "tab"), 1
        if b0 in (127, 8):
            return ("key", "backspace"), 1
        if b0 == 3:
            return ("key", "ctrl_c"), 1
        if b0 == 21:
            return ("key", "ctrl_u"), 1
        if b0 == 23:
            return ("key", "ctrl_w"), 1
        if b0 < 32:
            return ("none",), 1
        if b0 < 0x80:
            return ("char", chr(b0)), 1
        for n in (2, 3, 4):
            if len(buf) < n:
                return None, 0
            try:
                return ("char", buf[:n].decode("utf-8")), n
            except UnicodeDecodeError:
                continue
        return ("none",), 1

    def read_event(self, timeout=None):
        deadline = None if timeout is None else time.monotonic() + timeout
        while True:
            event, consumed = self._parse()
            if event is not None:
                self.buffer = self.buffer[consumed:]
                return event
            if self.buffer == b"\x1b":
                wait = 0.025
            elif deadline is not None:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    return ("timeout",)
                wait = remaining
            else:
                wait = None
            ready, _, _ = select.select([self.fd], [], [], wait)
            if ready:
                try:
                    chunk = os.read(self.fd, 4096)
                except OSError:
                    return ("eof",)
                if not chunk:
                    return ("eof",)
                self.buffer += chunk
                continue
            if self.buffer == b"\x1b":
                self.buffer = b""
                return ("key", "esc")
            if deadline is not None and time.monotonic() >= deadline:
                return ("timeout",)


# ---- main TUI application ----------------------------------------------

TABS = [
    ("dashboard", "Dashboard"),
    ("live", "Live"),
    ("config", "Config"),
    ("overlay", "Overlay"),
    ("profiles", "Profiles"),
    ("games", "Games"),
    ("themes", "Themes"),
    ("bundle", "Bundle"),
]

OVERLAY_LIVE_FIELDS = [
    ("overlay_position", "Position"),
    ("overlay_margin", "Margin"),
    ("overlay_opacity", "Opacity"),
    ("overlay_size", "Size"),
    ("overlay_font", "Font"),
    ("overlay_detail", "Detail"),
    ("overlay_theme", "Theme"),
    ("overlay_single_line", "Single line"),
    ("overlay_items", "Items"),
]


class TuiApp:
    def __init__(self, term: Terminal):
        self.term = term
        self.reader = InputReader(term.fd)
        self.running = True
        self.tab = "dashboard"
        self.focus = 0
        self.focus_items = []
        self.click_regions = []
        self.message = ""
        self.message_kind = "info"
        self.message_time = 0.0
        self.last_size = None
        self.external_sig = None
        self.compact = False
        self.footer_h = 2
        self.config_scroll = 0
        self.config_viewport = 9
        self.config_field_count = 9

        # config editor state
        self.config_target = config_path()
        self.config_kind = "main"
        self.config = load_config()
        self.config_dirty = False
        self.config_section = "frame"
        self.config_section_names = list(GROUP_FIELDS.keys())
        self.config_focus_section = 0

        # profiles
        self.profiles = profile_files()
        self.profile_selected = 0
        self.profile_scroll = 0
        self.profile_visible = 8

        # games
        self.games = openfg_games.load_games()
        self.game_selected = 0
        self.game_scroll = 0
        self.game_visible = 8

        # themes
        self.themes = []
        self.theme_selected = "default"
        self.theme_scroll = 0
        self.theme_visible = 8
        self.overlay_theme_selected = None

        # support bundle
        self.bundle_options = {
            "include_config": True,
            "include_logs": True,
            "include_benchmark": True,
            "redact_private": True,
            "redact_processes": False,
        }
        self.bundle = None
        self.bundle_path = None
        self.bundle_scroll = 0
        self.bundle_visible = 10

    # ---- utilities ----

    def set_message(self, text: str, kind: str = "info"):
        self.message = str(text)
        self.message_kind = kind
        self.message_time = time.time()

    def status(self):
        raw = read_status()
        fresh = bool(raw) and not status_is_stale(raw)
        return raw, fresh

    def main_config(self):
        if self.config_kind == "main":
            return self.config
        return load_config()

    def refresh_lists(self):
        self.profiles = profile_files()
        if self.profiles:
            self.profile_selected = max(
                0, min(self.profile_selected, len(self.profiles) - 1))
        else:
            self.profile_selected = 0
        self.games = openfg_games.load_games()
        if self.games:
            self.game_selected = max(
                0, min(self.game_selected, len(self.games) - 1))
        else:
            self.game_selected = 0
        self.themes = list_overlay_themes()

    def load_main_config_if_clean(self):
        if self.config_kind == "main" and not self.config_dirty:
            self.config = load_config()

    def switch_tab(self, name: str):
        if name not in [tab[0] for tab in TABS]:
            return
        self.tab = name
        self.focus = 0
        if name == "config":
            self.load_main_config_if_clean()
        elif name == "profiles":
            self.refresh_lists()
        elif name == "games":
            self.refresh_lists()
        elif name == "themes":
            self.refresh_lists()
            # keep selection valid
            names = ["default"] + [tid for tid, _n in self.themes]
            if self.theme_selected not in names:
                self.theme_selected = "default"
        elif name == "overlay":
            self.load_main_config_if_clean()

    def external_signature(self):
        def file_sig(path):
            try:
                info = path.stat()
                return (info.st_mtime_ns, info.st_size)
            except OSError:
                return None
        return (file_sig(status_path()), file_sig(control_path()),
                file_sig(config_path()))

    def on_scroll(self, delta: int):
        if self.tab == "profiles" and self.profiles:
            self.profile_selected = max(
                0, min(len(self.profiles) - 1,
                       self.profile_selected + delta))
        elif self.tab == "games" and self.games:
            self.game_selected = max(
                0, min(len(self.games) - 1,
                       self.game_selected + delta))
        elif self.tab == "themes":
            names = ["default"] + [tid for tid, _n in self.themes]
            cur = (names.index(self.theme_selected)
                   if self.theme_selected in names else 0)
            cur = max(0, min(len(names) - 1, cur + delta))
            self.theme_selected = names[cur]
        elif self.tab == "overlay":
            names = ["default"] + [tid for tid, _n in self.themes]
            if names:
                cur = (names.index(self.overlay_theme_selected)
                       if self.overlay_theme_selected in names else 0)
                cur = max(0, min(len(names) - 1, cur + delta))
                self.overlay_theme_selected = names[cur]
        elif self.tab == "bundle" and self.bundle:
            max_scroll = max(0, len(self.bundle.files) - self.bundle_visible)
            self.bundle_scroll = max(
                0, min(max_scroll, self.bundle_scroll + delta))
        elif self.tab == "config" and self.compact:
            max_scroll = max(0, self.config_field_count -
                             self.config_viewport)
            self.config_scroll = max(
                0, min(max_scroll, self.config_scroll + delta))

    # ---- drawing helpers ----

    def draw_logo(self, canvas: Canvas, x: int, y: int) -> int:
        canvas.put(x, y, "Open", ST.logo_open)
        x += 4
        canvas.put(x, y, "FG", ST.logo_fg)
        x += 2
        return x

    def add_button(self, canvas: Canvas, x: int, y: int, label: str,
                   action, *, active=False, kind="normal", width=None):
        text = f" {label} "
        if width is not None:
            text = pad(text, width)
        text = text[:max(3, text_width(text))]
        idx = canvas.add_focus(action)
        focused = idx == self.focus
        is_active = False
        if kind == "green":
            style = ST.button_on
            is_active = True
        elif kind == "yellow":
            style = ST.button_warn
            is_active = True
        elif kind == "orange":
            style = ST.button_orange
            is_active = True
        elif kind == "blue":
            style = ST.button_blue
            is_active = True
        elif active:
            style = ST.button_on
            is_active = True
        elif not active and kind == "off":
            style = ST.button_off
        else:
            style = ST.button
        if focused:
            style = ST.button_focus if is_active else ST.button_focus_dim
        canvas.put(x, y, pad(text, text_width(text)), style)
        canvas.add_click(x, y, text_width(text), 1, action, idx)
        return text_width(text), idx

    def draw_toggle_button(self, canvas, x, y, label, on, action,
                           active_kind="green"):
        text = f" {label} {'ON' if on else 'OFF'} "
        idx = canvas.add_focus(action)
        focused = idx == self.focus
        if on:
            style = (ST.button_warn if active_kind == "yellow"
                     else ST.button_orange if active_kind == "orange"
                     else ST.button_on)
        else:
            style = ST.button_off
        if focused:
            style = ST.button_focus if on else ST.button_focus_dim
        canvas.put(x, y, text, style)
        canvas.add_click(x, y, text_width(text), 1, action, idx)
        return text_width(text), idx

    def draw_row(self, canvas: Canvas, x: int, y: int, w: int, label: str,
                 value: str, action, *, selected=False, on_focus=None,
                 value_style=None, marker=True):
        idx = canvas.add_focus(action, on_focus)
        focused = idx == self.focus
        style = (ST.row_focus if focused else
                 ST.row_selected if selected else ST.row)
        canvas.fill(x, y, w, 1, style)
        prefix = "▸ " if focused and UNICODE else ("> " if focused else "  ")
        canvas.put(x, y, prefix, style)
        value_w = text_width(value)
        label_w = max(4, w - 3 - (value_w + 1 if value_w else 0))
        canvas.put(x + 2, y, truncate(label, label_w), style)
        vstyle = (value_style if value_style is not None and
                  not focused and not selected else style)
        canvas.put_right(x + w - 1, y, value, vstyle,
                         max_width=max(4, w - label_w - 3))
        canvas.add_click(x, y, w, 1, action, idx)
        return idx

    # ---- rendering ----

    def render(self) -> Canvas:
        width, height = self.term.size()
        canvas = Canvas(width, height)
        canvas.fill(0, 0, width, height, ST.default)
        self.compact = width < 80 or height < 22
        if height < 5 or width < 16:
            self.focus_items = []
            self.click_regions = []
            self.focus = 0
            return canvas
        self.draw_header(canvas, width)
        if height >= 2:
            self.draw_tabs(canvas, width)
        content_y = 3
        footer_h = 2 if height >= 14 else (1 if height >= 8 else 0)
        self.footer_h = footer_h
        content_h = max(1, height - content_y - footer_h)
        self.draw_content(canvas, 0, content_y, width, content_h)
        if footer_h:
            self.draw_footer(canvas, width, height, footer_h)
        self.focus_items = list(canvas.focus)
        self.click_regions = list(canvas.clicks)
        if self.focus_items:
            if self.focus >= len(self.focus_items):
                self.focus = len(self.focus_items) - 1
            if self.focus < 0:
                self.focus = 0
        else:
            self.focus = 0
        return canvas

    def draw_header(self, canvas: Canvas, width: int):
        canvas.fill(0, 0, width, 1, ST.header)
        draw_logo_end = self.draw_logo(canvas, 1, 0)
        x = draw_logo_end + 1
        # Right side: clickable switch-to-GUI button (kept clear of status).
        if UNICODE:
            label = " ⇄ GUI " if width >= 34 else "⇄"
        else:
            label = " <-> GUI " if width >= 38 else "G"
        bw = text_width(label)
        bx = max(x, width - bw - 1)
        if width >= 22:
            canvas.put(bx, 0, label, ST.button)
            canvas.add_click(bx, 0, bw, 1, self.switch_to_gui)
        else:
            bx = width
        avail = bx - 1 - x
        if avail <= 0:
            return

        def emit(text, style, max_w=None):
            nonlocal x, avail
            if avail <= 0:
                return
            limit = avail if max_w is None else min(avail, max_w)
            shown = truncate(text, limit)
            if not shown:
                return
            canvas.put(x, 0, shown, style)
            used = text_width(shown)
            x += used
            avail -= used

        def gap(count=1):
            nonlocal x, avail
            count = min(count, avail)
            if count > 0:
                canvas.put(x, 0, " " * count, ST.header)
                x += count
                avail -= count

        if width >= 72:
            emit(f"v{APP_VERSION}", ST.header_muted)
            gap(2)
            emit("│", ST.logo_sep)
            gap(1)
        status, fresh = self.status()
        if status and fresh:
            state = str(status.get("state") or "idle")
            if status.get("paused") or state == "paused":
                state = "paused"
            badge_style = (ST.bg_green if state == "generating"
                           else ST.bg_yellow if state == "paused"
                           else ST.bg_accent if state == "idle"
                           else ST.bg_muted)
            dot = "●" if UNICODE else "*"
            short = "GEN" if state == "generating" else (
                "PAUSE" if state == "paused" else "IDLE")
            if avail >= 24:
                emit(f"{dot} {state.upper()} ", badge_style)
            else:
                emit(f"{dot} {short} ", badge_style)
            gap(1)
            process = str(status.get("process") or "unknown")
            if width >= 52 and avail >= 10:
                emit(truncate(process, 18), ST.header)
                gap(1)
            app_fps = float(status.get("app_fps", 0) or 0)
            pres = float(status.get("presented_fps", 0) or 0)
            arrow = "→" if UNICODE else "->"
            emit(f"{app_fps:.0f}{arrow}{pres:.0f} fps", ST.header_accent)
            if avail >= 4 and (status.get("vrr_enabled") or
                               status.get("vrr_capable")):
                gap(1)
                emit("VRR", ST.header_muted)
        elif status and not fresh:
            emit(truncate("● stale status", avail), ST.bg_yellow)
        else:
            emit(truncate("○ no active game" if UNICODE
                          else "- no active game", avail), ST.header_muted)

    def draw_tabs(self, canvas: Canvas, width: int):
        canvas.fill(0, 1, width, 1, ST.default)
        if width >= 76:
            labels = [(tab_id, f" {label} ")
                      for tab_id, label in TABS]
        elif width >= 48:
            short = {"dashboard": "Dash", "live": "Live", "config": "Cfg",
                     "overlay": "Ovl", "profiles": "Prof",
                     "games": "Game", "themes": "Thm", "bundle": "Bdl"}
            labels = [(tab_id, f" {short[tab_id]} ")
                      for tab_id, _label in TABS]
        else:
            labels = [(tab_id, f"{idx}{label[0].upper()}")
                      for idx, (tab_id, label) in enumerate(TABS, 1)]
        x = 1
        for tab_id, text in labels:
            style = ST.tab_active if tab_id == self.tab else ST.tab
            if x + text_width(text) > width - 1:
                break
            canvas.put(x, 1, text, style)
            canvas.add_click(x, 1, text_width(text), 1,
                             lambda t=tab_id: self.switch_tab(t))
            x += text_width(text) + (1 if text.startswith(" ") else 1)
        # thin rule below tabs
        if self.term.size()[1] >= 3:
            canvas.fill(0, 2, width, 1, ST.default, "─" if UNICODE else "-")
            canvas.put(0, 2, "─" if UNICODE else "-", ST.border_accent)

    def draw_footer(self, canvas: Canvas, width: int, height: int,
                    footer_h: int = 2):
        if footer_h < 1:
            return
        msg_y = height - 2 if footer_h >= 2 else height - 1
        hint_y = height - 1
        canvas.fill(0, msg_y, width, 1, ST.footer)
        kind_style = {
            "ok": ST.footer_ok,
            "error": ST.footer_err,
            "warn": ST.footer_warn,
            "info": ST.footer,
        }.get(self.message_kind, ST.footer)
        marker = {"ok": "✓", "error": "✕", "warn": "!", "info": "●"}.get(
            self.message_kind, "●")
        if not UNICODE:
            marker = {"ok": "OK", "error": "ERR", "warn": "!",
                      "info": "*"}.get(self.message_kind, "*")
        if self.message:
            if footer_h == 1:
                # Single footer row: show the message in place of hints so
                # it remains visible on short terminals.
                canvas.fill(0, hint_y, width, 1, ST.footer)
                canvas.put(0, hint_y, " " * width, kind_style)
                canvas.put(1, hint_y, f"{marker} ", kind_style)
                canvas.put(3, hint_y,
                           truncate(self.message, max(0, width - 5)),
                           kind_style)
                return
            canvas.put(1, msg_y, f"{marker} ", kind_style)
            canvas.put(3, msg_y, truncate(self.message, max(0, width - 5)),
                       kind_style)
        elif footer_h >= 2:
            target = ("conf.toml" if self.config_kind == "main"
                      else f"profile {Path(self.config_target).stem}")
            if width >= 96:
                text = (f"OpenFG CLI UI  ·  {target}  ·  "
                        "mouse: click tabs, buttons, rows  ·  "
                        "wheel: scroll lists")
            elif width >= 56:
                text = f"OpenFG CLI UI  ·  {target}  ·  click items or use keys"
            else:
                text = f"OpenFG CLI UI · {target}"
            canvas.put(1, msg_y, truncate(text, max(0, width - 2)),
                       ST.footer_muted)
        if footer_h >= 2:
            canvas.fill(0, hint_y, width, 1, ST.footer)
        if width >= 96:
            hints = ("Tab/←→ Tabs   ↑↓ Select   Enter Activate   "
                     "PgUp/PgDn Scroll   g GUI   ? Help   q Quit")
        elif width >= 76:
            hints = ("Tab Tabs  ↑↓ Select  Enter Open  "
                     "PgUp/Dn Scroll  g GUI  ? Help  q Quit")
        elif width >= 52:
            hints = "Tab ↑↓ Enter  g GUI  ? Help  q Quit"
        else:
            hints = "Tab ↑↓ Enter  g ?  q"
        if not UNICODE:
            hints = hints.replace("←→", "Left/Right").replace("↑↓", "Up/Down")
        canvas.put(1, hint_y, truncate(hints, max(0, width - 2)),
                   ST.footer_hint)

    def draw_content(self, canvas: Canvas, x: int, y: int, w: int, h: int):
        if self.compact:
            self.draw_compact(canvas, y, w, h)
            return
        if self.tab == "dashboard":
            self.draw_dashboard(canvas, x, y, w, h)
        elif self.tab == "live":
            self.draw_live(canvas, x, y, w, h)
        elif self.tab == "config":
            self.draw_config(canvas, x, y, w, h)
        elif self.tab == "overlay":
            self.draw_overlay(canvas, x, y, w, h)
        elif self.tab == "profiles":
            self.draw_profiles(canvas, x, y, w, h)
        elif self.tab == "games":
            self.draw_games(canvas, x, y, w, h)
        elif self.tab == "themes":
            self.draw_themes(canvas, x, y, w, h)
        elif self.tab == "bundle":
            self.draw_bundle(canvas, x, y, w, h)

    # ---- compact (small terminal) layouts -----------------------------

    def flow_compact(self, canvas, lx, row, lw, max_y, items):
        bx = lx
        for item in items:
            if item[0] == "toggle":
                _, label, on, action, active_kind = item
                tw = text_width(f" {label} {'ON' if on else 'OFF'} ")
                if bx != lx and bx + tw > lx + lw:
                    row += 1
                    bx = lx
                if row > max_y:
                    break
                width_used, _ = self.draw_toggle_button(
                    canvas, bx, row, label, on, action, active_kind)
                bx += width_used + 1
            else:
                _, label, action, active, kind = item
                tw = text_width(f" {label} ")
                if bx != lx and bx + tw > lx + lw:
                    row += 1
                    bx = lx
                if row > max_y:
                    break
                width_used, _ = self.add_button(
                    canvas, bx, row, label, action, active=active, kind=kind)
                bx += width_used + 1
        if bx != lx and row <= max_y:
            row += 1
        return row

    def draw_compact(self, canvas: Canvas, y: int, w: int, h: int):
        if h < 2 or w < 4:
            return
        if self.tab == "dashboard":
            self.draw_dashboard_compact(canvas, y, w, h)
        elif self.tab == "live":
            self.draw_live_compact(canvas, y, w, h)
        elif self.tab == "config":
            self.draw_config_compact(canvas, y, w, h)
        elif self.tab == "overlay":
            self.draw_overlay_compact(canvas, y, w, h)
        elif self.tab == "profiles":
            self.draw_profiles_compact(canvas, y, w, h)
        elif self.tab == "games":
            self.draw_games_compact(canvas, y, w, h)
        elif self.tab == "themes":
            self.draw_themes_compact(canvas, y, w, h)
        elif self.tab == "bundle":
            self.draw_bundle_compact(canvas, y, w, h)

    def draw_dashboard_compact(self, canvas, y, w, h):
        lx, ly, lw, lh = canvas.box(1, y, w - 2, h, "DASHBOARD")
        if lh < 1:
            return
        max_y = ly + lh - 1
        status, fresh = self.status()
        config = load_config()
        row = ly
        active = bool(status and fresh)
        if active:
            state = str(status.get("state") or "idle")
            paused = bool(status.get("paused")) or state == "paused"
            if paused:
                state_text, badge = "● PAUSED", ST.yellow
            elif state == "generating":
                state_text, badge = "● GENERATING", ST.green
            else:
                state_text, badge = f"● {state.upper()}", ST.blue
            if not UNICODE:
                state_text = state_text.replace("●", "*")
            app_fps = float(status.get("app_fps", 0) or 0)
            pres = float(status.get("presented_fps", 0) or 0)
            arrow = "→" if UNICODE else "->"
            fps_text = f"{app_fps:.0f}{arrow}{pres:.0f} fps"
            if row <= max_y:
                shown_state = truncate(state_text, lw)
                canvas.put(lx, row, shown_state, badge)
                room = lw - text_width(shown_state) - 2
                if room >= text_width(fps_text):
                    canvas.put_right(lx + lw - 1, row, fps_text, ST.accent)
                row += 1
            if row <= max_y:
                process = str(status.get("process") or "unknown")
                left = f"{process} · pid {status.get('pid', 0)}"
                vrr = ("VRR" if (status.get("vrr_enabled") or
                                 status.get("vrr_capable")) else "")
                canvas.put(lx, row,
                           truncate(left, max(1, lw - len(vrr) - 1)),
                           ST.text)
                if vrr:
                    canvas.put_right(lx + lw - 1, row, vrr, ST.accent)
                row += 1
            if row <= max_y:
                gen = str(status.get("generator") or "ffx")
                perf = ("half-res" if status.get("performance_mode")
                        else "full-res")
                fill_num = int(status.get("fill_fps", 0) or 0)
                fill_text = ("auto" if fill_num < 0 else "off"
                             if fill_num == 0 else f"{fill_num}")
                cap_num = int(status.get("max_presented_fps", 0) or 0)
                cap_text = ("auto" if cap_num < 0 else "off"
                            if cap_num == 0 else f"{cap_num}")
                mode = (f"{int(status.get('multiplier', 2) or 2)}x {gen} "
                        f"{perf} fill {fill_text} cap {cap_text}")
                canvas.put(lx, row, truncate(mode, lw), ST.muted)
                row += 1
        else:
            canvas.put(lx, row, truncate("No active game attached", lw),
                       ST.text_bold)
            row += 1
            if row <= max_y:
                canvas.put(lx, row,
                           truncate(f"status: {status_path()}", lw), ST.dim)
                row += 1
        overlay_on = bool(self.dashboard_effective("overlay", status, config))
        pause_on = bool(self.dashboard_effective("paused", status, config))
        bench_on = bool(self.dashboard_effective("benchmark", status, config))
        mult = int(self.dashboard_effective("multiplier", status, config) or 2)
        fill = self.dashboard_effective("fill_fps", status, config)
        target = int(self.dashboard_effective("target_fps", status, config) or 0)
        cap = int(self.dashboard_effective("max_presented_fps", status,
                                           config) or 0)
        fill_label = ("Fill auto" if int(fill or 0) < 0
                      else f"Fill {int(fill)}" if int(fill or 0) > 0
                      else "Fill off")
        cap_label = ("Cap auto" if cap < 0 else "Cap off" if cap == 0
                     else f"Cap {cap}")
        items = [
            ("toggle", "Overlay", overlay_on,
             lambda: self.toggle_live_key("overlay"), "green"),
            ("toggle", "Pause", pause_on,
             lambda: self.toggle_live_key("paused"), "yellow"),
            ("toggle", "Bench", bench_on,
             lambda: self.toggle_live_key("benchmark"), "orange"),
            ("button", "Attach", lambda: self.attach_live(True), False,
             "normal"),
            ("button", "Detach", lambda: self.attach_live(False), False,
             "normal"),
            ("button", "Reset live", lambda: self.reset_live(), False,
             "normal"),
        ]
        for value in (2, 3, 4):
            items.append(("button", f"{value}x",
                          lambda v=value: self.set_multiplier(v),
                          value == mult, "normal" if value == mult else "off"))
        items.extend([
            ("button", fill_label, self._edit_live_fill, False, "normal"),
            ("button", f"Target {target}", self._edit_live_target, False,
             "normal"),
            ("button", cap_label, self._edit_live_cap, False, "normal"),
        ])
        row = self.flow_compact(canvas, lx, row, lw, max_y, items)
        if row <= max_y and active:
            recording = bench_on
            if recording:
                text = (f"bench {int(status.get('benchmark_samples', 0))} "
                        f"samples  p50 "
                        f"{float(status.get('benchmark_p50_ms', 0) or 0):.1f} "
                        f"p95 "
                        f"{float(status.get('benchmark_p95_ms', 0) or 0):.1f} ms")
            else:
                text = "benchmark off"
            canvas.put(lx, row, truncate(text, lw),
                       ST.yellow if recording else ST.dim)
            row += 1
        if row <= max_y:
            canvas.put(lx, row, truncate(
                f"conf {'on' if config.get('enabled') else 'off'} · "
                f"{config.get('multiplier')}x {config.get('generator')} · "
                f"overlay {config.get('overlay_theme', 'default')}", lw),
                ST.dim)

    def draw_live_compact(self, canvas, y, w, h):
        lx, ly, lw, lh = canvas.box(1, y, w - 2, h, "LIVE CONTROLS")
        if lh < 1:
            return
        max_y = ly + lh - 1
        status, fresh = self.status()
        active = bool(status and fresh)
        config = load_config()
        row = ly
        target = (f"pid {status.get('pid', 0)} · "
                  f"{status.get('process', 'unknown')}"
                  if active else "no active game")
        canvas.put(lx, row, truncate(target, lw),
                   ST.green if active else ST.yellow)
        row += 1
        rows = []
        overlay_on = bool(self.dashboard_effective("overlay", status, config))
        pause_on = bool(self.dashboard_effective("paused", status, config))
        bench_on = bool(self.dashboard_effective("benchmark", status, config))
        mult = int(self.dashboard_effective("multiplier", status, config) or 2)
        fill = self.dashboard_effective("fill_fps", status, config)
        target_fps = int(self.dashboard_effective("target_fps", status,
                                                  config) or 0)
        cap = int(self.dashboard_effective("max_presented_fps", status,
                                           config) or 0)
        def short_rate(value):
            number = int(value or 0)
            if number < 0:
                return "auto"
            if number == 0:
                return "off"
            return f"{number} fps"

        rows.extend([
            ("Overlay", "ON" if overlay_on else "OFF",
             lambda: self.toggle_live_key("overlay")),
            ("Pause generation", "PAUSED" if pause_on else "running",
             lambda: self.toggle_live_key("paused")),
            ("Benchmark", "RECORDING" if bench_on else "off",
             lambda: self.toggle_live_key("benchmark")),
            ("Multiplier", f"{mult}x", self.edit_live_multiplier),
            ("Fill target", short_rate(fill), self._edit_live_fill),
            ("Start below", f"{target_fps} fps", self._edit_live_target),
            ("Max presented", short_rate(cap), self._edit_live_cap),
        ])
        for label, value, action in rows:
            if row > max_y:
                break
            self.draw_row(canvas, lx, row, lw, label, value, action)
            row += 1
        if row <= max_y:
            self.flow_compact(
                canvas, lx, row, lw, max_y,
                [("button", "Attach", lambda: self.attach_live(True), False,
                  "normal"),
                 ("button", "Detach", lambda: self.attach_live(False), False,
                  "normal"),
                 ("button", "Reset live", lambda: self.reset_live(), False,
                  "normal")])
        elif row - 1 <= max_y and max_y >= ly:
            # Keep attach/detach visible on very short windows by replacing
            # the last static row with control buttons.
            pass

    def draw_config_compact(self, canvas, y, w, h):
        title = (f"CONFIG — {Path(self.config_target).name}"
                 + (" ● unsaved" if self.config_dirty else ""))
        lx, ly, lw, lh = canvas.box(
            1, y, w - 2, h, title,
            border=ST.border_accent if self.config_dirty else ST.border)
        if lh < 2 or lw < 4:
            return
        max_y = ly + lh - 1
        row = ly
        # Section chips
        sections = [("frame", "Frame"), ("overlay", "Overlay"),
                    ("gate", "Gate"), ("video", "Video"),
                    ("hotkeys", "Keys")]
        chips_y = row
        bx = lx
        for section, label in sections:
            text_label = label if lw >= 44 else label[0]
            text = f" {text_label} "
            if bx + text_width(text) > lx + lw:
                break
            action = lambda s=section: self.select_config_section(s)
            idx = canvas.add_focus(action)
            style = (ST.tab_active if section == self.config_section
                     else ST.button_focus_dim if idx == self.focus
                     else ST.button)
            canvas.put(bx, row, text, style)
            canvas.add_click(bx, row, text_width(text), 1, action, idx)
            bx += text_width(text) + 1
        if row <= max_y:
            row += 1
        button_y = max_y
        fields = GROUP_FIELDS[self.config_section]
        field_top = row
        viewport = max(0, button_y - field_top)
        self.config_field_count = len(fields)
        self.config_viewport = max(1, viewport)
        max_scroll = max(0, len(fields) - viewport)
        self.config_scroll = max(0, min(self.config_scroll, max_scroll))
        for offset in range(viewport):
            index = self.config_scroll + offset
            if index >= len(fields) or field_top + offset > button_y - 1:
                break
            key = fields[index]
            self.draw_row(
                canvas, lx, field_top + offset, lw,
                FIELD_LABELS.get(key, key),
                format_field_value(key, self.config.get(key)),
                lambda k=key: self.edit_config_field(k))
        if max_scroll > 0:
            indicator = (
                f"{self.config_scroll + 1}-"
                f"{min(len(fields), self.config_scroll + max(1, viewport))}"
                f"/{len(fields)}")
            if bx < lx + lw - text_width(indicator) - 1:
                canvas.put_right(lx + lw - 1, chips_y, indicator, ST.dim)
        if button_y >= ly:
            buttons = [
                ("Save", self.save_config_target),
                ("Check", self.validate_config_target),
                ("Load", self.reload_config_target),
            ]
            if self.config_kind == "profile":
                buttons.append(("Close", self.close_profile_editor))
            bx = lx
            for label, action in buttons:
                text_width_needed = text_width(f" {label} ")
                if bx + text_width_needed > lx + lw:
                    break
                width_used, _ = self.add_button(canvas, bx, button_y,
                                                label, action)
                bx += width_used + 1

    def draw_overlay_compact(self, canvas, y, w, h):
        lx, ly, lw, lh = canvas.box(1, y, w - 2, h, "OVERLAY LAYOUT")
        if lh < 1:
            return
        max_y = ly + lh - 1
        status, fresh = self.status()
        active = bool(status and fresh)
        config = load_config()
        self.themes = list_overlay_themes()
        row = ly
        button_y = max_y
        cols = 2 if lw >= 54 else 1
        cell_w = max(8, lw // cols)
        fields = OVERLAY_LIVE_FIELDS
        field_bottom = max(ly - 1, button_y - 1)
        for index, (key, label) in enumerate(fields):
            col = index % cols
            line = index // cols
            row_y = ly + line
            if row_y > field_bottom:
                break
            xx = lx + col * cell_w
            ww = (cell_w - 1 if cols == 2 and col == 0 else cell_w)
            value, is_override = self.live_effective_layout(key, status,
                                                            config)
            if key == "overlay_items" and isinstance(value, list):
                display = ", ".join(str(i) for i in value)
            elif key == "overlay_single_line":
                display = "ON" if value else "off"
            else:
                display = str(value)
            if is_override and active:
                display += " *"
            self.draw_row(
                canvas, xx, row_y, ww, label, display,
                lambda k=key: self.edit_live_overlay_field(k),
                value_style=ST.accent if is_override and active else None)
        if button_y >= ly:
            bx = lx
            labels = [("Apply saved", self.apply_saved_overlay_live),
                      ("Reset live", lambda: self.reset_live(overlay_only=True))]
            if lw < 34:
                labels = [("Apply", self.apply_saved_overlay_live),
                          ("Reset", lambda: self.reset_live(overlay_only=True))]
            for label, action in labels:
                if bx + text_width(f" {label} ") > lx + lw:
                    break
                width_used, _ = self.add_button(canvas, bx, button_y,
                                                label, action)
                bx += width_used + 1

    def draw_profiles_compact(self, canvas, y, w, h):
        lx, ly, lw, lh = canvas.box(1, y, w - 2, h, "PROFILES")
        if lh < 1:
            return
        max_y = ly + lh - 1
        self.profiles = profile_files()
        count = len(self.profiles)
        buttons = [
            ("New", self.new_profile),
            ("Edit", self.edit_profile),
            ("Template", self.template_profile),
            ("Validate", self.validate_profile),
            ("Export", self.export_profile),
            ("Import", self.import_profile),
            ("Delete", self.delete_profile),
        ]
        grid_rows = (len(buttons) + 1) // 2
        top_button_row = max(ly, max_y - grid_rows + 1)
        list_rows = max(0, top_button_row - ly)
        if count:
            self.profile_selected = max(0, min(self.profile_selected,
                                               count - 1))
        if list_rows > 0:
            self.profile_visible = list_rows
            if count:
                self.profile_scroll = max(
                    0, min(self.profile_scroll, max(0, count - list_rows)))
                if self.profile_selected < self.profile_scroll:
                    self.profile_scroll = self.profile_selected
                elif self.profile_selected >= self.profile_scroll + list_rows:
                    self.profile_scroll = self.profile_selected - list_rows + 1
            for offset in range(list_rows):
                idx = self.profile_scroll + offset
                if idx >= count:
                    break
                path = self.profiles[idx]
                try:
                    config = load_config(path)
                    info = (f"{config.get('multiplier')}x "
                            f"{'on' if config.get('enabled') else 'off'}")
                except Exception:
                    info = "invalid"
                selected = idx == self.profile_selected
                action = lambda i=idx: self.select_profile(i)
                self.draw_row(canvas, lx, ly + offset, lw, path.stem, info,
                              action, selected=selected, on_focus=action)
            if count > list_rows:
                canvas.put_right(
                    lx + lw - 1, ly + list_rows - 1,
                    f"{self.profile_scroll + 1}-"
                    f"{min(count, self.profile_scroll + list_rows)}/{count}",
                    ST.dim)
        else:
            self.profile_visible = 1
        # Action grid at the bottom
        cell_w = max(8, lw // 2)
        for i, (label, action) in enumerate(buttons):
            row_y = top_button_row + i // 2
            if row_y > max_y:
                break
            bx = lx + (i % 2) * cell_w
            if bx + text_width(f" {label} ") > lx + lw:
                continue
            self.add_button(canvas, bx, row_y, label, action)

    def draw_games_compact(self, canvas, y, w, h):
        lx, ly, lw, lh = canvas.box(1, y, w - 2, h, "SAVED GAMES")
        if lh < 1:
            return
        max_y = ly + lh - 1
        self.games = openfg_games.load_games()
        count = len(self.games)
        buttons = [
            ("Add game", self.add_game_form),
            ("Remove", self.remove_game),
            ("Profile", self.game_profile),
            ("Steam scan", self.steam_scan),
        ]
        top_button_row = max(ly, max_y - 1)
        list_rows = max(0, top_button_row - ly)
        if count:
            self.game_selected = max(0, min(self.game_selected, count - 1))
        if list_rows > 0:
            self.game_visible = list_rows
            if count:
                self.game_scroll = max(
                    0, min(self.game_scroll, max(0, count - list_rows)))
                if self.game_selected < self.game_scroll:
                    self.game_scroll = self.game_selected
                elif self.game_selected >= self.game_scroll + list_rows:
                    self.game_scroll = self.game_selected - list_rows + 1
            for offset in range(list_rows):
                idx = self.game_scroll + offset
                if idx >= count:
                    break
                game = self.games[idx]
                info = ("profile" if openfg_games.has_profile(
                    game["process"]) else "")
                selected = idx == self.game_selected
                action = lambda i=idx: self.select_game(i)
                title = game["process"] + (
                    f" · {game['title']}" if game.get("title") else "")
                self.draw_row(canvas, lx, ly + offset, lw, title, info,
                              action, selected=selected, on_focus=action)
            if count > list_rows:
                canvas.put_right(
                    lx + lw - 1, ly + list_rows - 1,
                    f"{self.game_scroll + 1}-"
                    f"{min(count, self.game_scroll + list_rows)}/{count}",
                    ST.dim)
        else:
            self.game_visible = 1
        cell_w = max(8, lw // 2)
        for i, (label, action) in enumerate(buttons):
            row_y = top_button_row + i // 2
            if row_y > max_y:
                break
            bx = lx + (i % 2) * cell_w
            if bx + text_width(f" {label} ") > lx + lw:
                continue
            self.add_button(canvas, bx, row_y, label, action)

    def draw_themes_compact(self, canvas, y, w, h):
        lx, ly, lw, lh = canvas.box(1, y, w - 2, h, "USER THEMES")
        if lh < 1:
            return
        max_y = ly + lh - 1
        self.themes = list_overlay_themes()
        entries = [("default", "Default (neutral)", None)]
        for tid, name in self.themes:
            entries.append((tid, name, themes_dir() / f"{tid}.toml"))
        button_y = max_y
        list_rows = max(0, max_y - ly)
        self.theme_visible = max(1, list_rows)
        names = [e[0] for e in entries]
        if self.theme_selected not in names:
            self.theme_selected = "default"
        sel_idx = names.index(self.theme_selected)
        count = len(entries)
        if list_rows > 0:
            self.theme_scroll = max(
                0, min(self.theme_scroll, max(0, count - list_rows)))
            if sel_idx < self.theme_scroll:
                self.theme_scroll = sel_idx
            elif sel_idx >= self.theme_scroll + list_rows:
                self.theme_scroll = sel_idx - list_rows + 1
        row = ly
        for idx in range(self.theme_scroll,
                         min(count, self.theme_scroll + max(1, list_rows))):
            if row > max_y - 1:
                break
            tid, name, path = entries[idx]
            parsed = (parse_theme_file(path) if path else
                      {"background": "#000000ff", "text": "#ffffffff",
                       "graph": "#ffffffff"})
            display = parsed if parsed else {
                "background": "#000000ff", "text": "#ffffffff",
                "graph": "#ffffffff"}
            bg, fg, gr = theme_colors(display, C_PANEL)
            selected = idx == sel_idx
            action = lambda t=tid: setattr(self, "theme_selected", t)
            idx_focus = canvas.add_focus(action)
            focused = idx_focus == self.focus
            style = (ST.row_focus if focused
                     else ST.row_selected if selected else ST.row)
            canvas.fill(lx, row, lw, 1, style)
            canvas.put(lx, row, "▸ " if focused else
                       ("● " if selected else "  "), style)
            swatch = "██" if UNICODE else "##"
            canvas.put(lx + 2, row, swatch,
                       sgr(fg=fg, bg=bg, bold=True))
            canvas.put(lx + 5, row,
                       truncate(f"{tid}  {name}", max(4, lw - 12)), style)
            if tid != "default" and not parsed:
                canvas.put_right(lx + lw - 1, row, "bad", ST.red)
            canvas.add_click(lx, row, lw, 1, action, idx_focus)
            row += 1
        if count > list_rows:
            canvas.put_right(
                lx + lw - 1, button_y - 1,
                f"{self.theme_scroll + 1}-"
                f"{min(count, self.theme_scroll + max(1, list_rows))}"
                f"/{count}", ST.dim)
        labels = [("Use theme", self.use_theme_saved),
                  ("Validate", self.validate_selected_theme)]
        if lw < 28:
            labels = [("Use", self.use_theme_saved),
                      ("Check", self.validate_selected_theme)]
        bx = lx
        for label, action in labels:
            if bx + text_width(f" {label} ") > lx + lw:
                break
            width_used, _ = self.add_button(canvas, bx, button_y, label,
                                            action)
            bx += width_used + 1

    def draw_bundle_compact(self, canvas, y, w, h):
        lx, ly, lw, lh = canvas.box(1, y, w - 2, h, "BUNDLE")
        if lh < 1:
            return
        max_y = ly + lh - 1
        row = ly
        button_y = max_y
        if lw < 42:
            options = [
                ("include_config", "Config, games, profiles"),
                ("include_logs", "Recent layer log"),
                ("include_benchmark", "Benchmark summary"),
                ("redact_private", "Redact paths/user/host"),
                ("redact_processes", "Redact process names"),
            ]
        else:
            options = [
                ("include_config", "Include config, games, profiles"),
                ("include_logs", "Include recent layer log"),
                ("include_benchmark", "Include latest benchmark summary"),
                ("redact_private", "Redact paths, user and hostname"),
                ("redact_processes", "Redact game/process names"),
            ]
        for key, label in options:
            if row > button_y - 1:
                break
            enabled = bool(self.bundle_options[key])
            action = lambda k=key: self.bundle_toggle(k)
            idx = canvas.add_focus(action)
            focused = idx == self.focus
            style = (ST.row_focus if focused
                     else ST.row_selected if enabled else ST.row)
            canvas.fill(lx, row, lw, 1, style)
            mark = "[x]" if enabled else "[ ]"
            canvas.put(lx, row, "▸ " if focused else "  ", style)
            canvas.put(lx + 2, row, mark, style)
            canvas.put(lx + 6, row, truncate(label, max(1, lw - 6)), style)
            canvas.add_click(lx, row, lw, 1, action, idx)
            row += 1
        if row <= button_y - 2:
            if self.bundle is None:
                canvas.put(lx, row,
                           truncate("Press Preview to collect a local, "
                                    "redacted snapshot.", lw), ST.muted)
            else:
                state_text = (f"{len(self.bundle.files)} files collected"
                              + ("; written" if self.bundle_path else ""))
                canvas.put(lx, row, truncate(state_text, lw), ST.accent)
                row += 1
                if row <= button_y - 1 and self.bundle.files:
                    canvas.put(lx, row,
                               truncate(self.bundle.files[0].name, lw),
                               ST.dim)
        bx = lx
        labels = [("Preview", self.preview_bundle),
                  ("Create bundle", self.create_bundle)]
        if lw < 34:
            labels = [("Preview", self.preview_bundle),
                      ("Create", self.create_bundle)]
        for label, action in labels:
            if bx + text_width(f" {label} ") > lx + lw:
                break
            width_used, _ = self.add_button(canvas, bx, button_y, label,
                                            action)
            bx += width_used + 1

    # ---- dashboard ----

    def dashboard_effective(self, key: str, status, config):
        if status and not status_is_stale(status):
            pid = int(status.get("pid", 0) or 0)
            ctl = read_control()
            if int(ctl.get("pid", 0)) == pid and key in ctl:
                return ctl[key]
            if key in status:
                return status[key]
        mapping = {
            "overlay": config.get("overlay"),
            "paused": False,
            "benchmark": config.get("benchmark"),
            "multiplier": config.get("multiplier"),
            "fill_fps": config.get("fill_fps"),
            "target_fps": config.get("target_fps"),
            "max_presented_fps": config.get("max_presented_fps"),
        }
        return mapping.get(key)

    def live_control_update(self, updates):
        """Write runtime-only control overrides for the active game."""
        status = active_status()
        self.refresh_lists()
        if not status:
            self.set_message("No fresh active game. Start one and attach it "
                             "from Games or OpenFG Control.", "warn")
            return False
        pid = int(status.get("pid", 0))
        if not update_control(pid, updates):
            self.set_message(f"Cannot write {control_path()}.", "error")
            return False
        self.set_message(f"Updated live control for pid {pid}.", "ok")
        self.external_sig = None
        return True

    def save_main_config_values(self, updates: dict):
        """Validate and save persistent settings to conf.toml."""
        config = load_config()
        candidate = dict(config)
        candidate.update(updates)
        valid, message = validate_config_data(candidate)
        if not valid:
            self.set_message(message, "error")
            return None
        try:
            save_config_to(config_path(), candidate)
        except OSError as exc:
            self.set_message(f"Cannot write {config_path()}: {exc}", "error")
            return None
        if self.config_kind == "main" and not self.config_dirty:
            self.config = candidate
        return candidate

    def update_setting(self, config_updates: dict, live_updates=None,
                       label: str = "Setting"):
        """Save a setting to the shared conf.toml and apply it live if able.

        Both the GUI and CLI read the same conf.toml, so persistent changes
        work without an active game and transfer to the GUI. When a game is
        running the same value is also written to the live control file.
        """
        candidate = self.save_main_config_values(config_updates)
        if candidate is None:
            return False
        status = active_status()
        live_text = ""
        if live_updates and status:
            pid = int(status.get("pid", 0))
            if update_control(pid, live_updates):
                live_text = f" and applied live to pid {pid}"
            else:
                self.set_message(
                    f"{label} saved to conf.toml, but live control could "
                    "not be written.", "warn")
                self.external_sig = None
                return True
        suffix = (" (applies on next launch)"
                  if not live_text and live_updates and not status else "")
        self.set_message(f"{label} saved to conf.toml{live_text}{suffix}.",
                         "ok")
        self.external_sig = None
        return True

    def toggle_live_key(self, key: str):
        status = active_status()
        config = load_config()
        if key in ("overlay", "benchmark"):
            if status:
                pid = int(status.get("pid", 0))
                current = current_control_value(pid, key, status)
                if current is None:
                    current = bool(status.get(key, False))
            else:
                current = bool(config.get(key, False))
            value = not bool(current)
            self.update_setting(
                {key: value}, {key: value} if status else None,
                "Overlay" if key == "overlay" else "Benchmark recording")
            return
        if key == "paused":
            if not status:
                self.set_message(
                    "Pause generation is runtime-only and needs an active "
                    "game.", "warn")
                return
            pid = int(status.get("pid", 0))
            current = current_control_value(pid, key, status)
            if current is None:
                current = bool(status.get(key, False))
            if update_control(pid, {"paused": not bool(current)}):
                self.set_message(
                    "Pause generation: "
                    f"{'on' if not bool(current) else 'off'}.", "ok")
                self.external_sig = None
            else:
                self.set_message("Cannot write live control.", "error")
            return
        self.live_control_update({key: not bool(config.get(key, False))})

    def set_multiplier(self, value: int):
        self.update_setting({"multiplier": int(value)},
                            {"multiplier": int(value)}, "Multiplier")

    def edit_live_multiplier(self):
        status = active_status()
        raw = None
        if status:
            raw = self.dashboard_effective("multiplier", status, load_config())
        else:
            raw = load_config().get("multiplier", 2)
        current = f"{int(raw)}x" if raw else None
        choice = self.run_choice("Multiplier",
                                 [(str(v), f"{v}x") for v in (2, 3, 4)],
                                 current=current[0] if current else None)
        if choice:
            self.set_multiplier(int(choice))

    def _edit_live_fill(self):
        status = active_status()
        if status:
            raw = self.dashboard_effective("fill_fps", status, load_config())
        else:
            raw = load_config().get("fill_fps", 0)
        chosen = self.run_input(
            "Fill target", "Presented fill rate",
            str(int(raw)) if raw is not None else "0",
            " -1 = auto display refresh, 0 = off, 1..1000 fps",
            validator=self._validate_int(-1, 1000))
        if chosen is not None:
            self.update_setting({"fill_fps": int(chosen)},
                                {"fill_fps": int(chosen)}, "Fill target")

    def _validate_int(self, minimum: int, maximum: int):
        def validator(text):
            try:
                value = int(text)
            except ValueError:
                return False, "Enter an integer."
            if value < minimum or value > maximum:
                return False, f"Must be between {minimum} and {maximum}."
            return True, ""
        return validator

    def _edit_live_target(self):
        status = active_status()
        if status:
            raw = self.dashboard_effective("target_fps", status, load_config())
        else:
            raw = load_config().get("target_fps", 0)
        chosen = self.run_input(
            "Start-below source rate", "Source FPS gate",
            str(int(raw)) if raw is not None else "0",
            " 0 = off; 20..1000 fps",
            validator=self._validate_target)
        if chosen is not None:
            self.update_setting({"target_fps": int(chosen)},
                                {"target_fps": int(chosen)}, "Start below")

    @staticmethod
    def _validate_target(text):
        try:
            value = int(text)
        except ValueError:
            return False, "Enter an integer."
        if not (value == 0 or 20 <= value <= 1000):
            return False, "Must be 0 or 20..1000."
        return True, ""

    def _edit_live_cap(self):
        status = active_status()
        if status:
            raw = self.dashboard_effective("max_presented_fps", status,
                                           load_config())
        else:
            raw = load_config().get("max_presented_fps", 0)
        chosen = self.run_input(
            "Max presented cap", "Presented FPS cap",
            str(int(raw)) if raw is not None else "0",
            " -1 = auto display refresh, 0 = off, 20..1000 fps",
            validator=lambda t: self._validate_cap(t))
        if chosen is not None:
            self.update_setting({"max_presented_fps": int(chosen)},
                                {"max_presented_fps": int(chosen)},
                                "Max presented cap")

    @staticmethod
    def _validate_cap(text):
        try:
            value = int(text)
        except ValueError:
            return False, "Enter an integer."
        if not (value in (-1, 0) or 20 <= value <= 1000):
            return False, "Must be -1, 0 or 20..1000."
        return True, ""

    def reset_live(self, overlay_only=False):
        status = active_status()
        if not status:
            self.set_message("No fresh active game.", "warn")
            return
        pid = int(status.get("pid", 0))
        if overlay_only:
            keys = ["overlay_position", "overlay_margin", "overlay_opacity",
                    "overlay_size", "overlay_font", "overlay_detail",
                    "overlay_theme", "overlay_single_line", "overlay_items"]
            if update_control(pid, {k: None for k in keys}):
                self.set_message("Live overlay layout overrides cleared.", "ok")
            else:
                self.set_message("Cannot update live control.", "error")
            return
        current = read_control()
        attached = (int(current.get("pid", 0)) == pid and
                    current.get("attached") is True)
        if attached:
            keys = ["overlay", "paused", "benchmark", "multiplier",
                    "fill_fps", "target_fps", "max_presented_fps",
                    "overlay_position", "overlay_margin", "overlay_opacity",
                    "overlay_size", "overlay_font", "overlay_detail",
                    "overlay_theme", "overlay_single_line", "overlay_items"]
            updates = {"attached": True, **{k: None for k in keys}}
            if update_control(pid, updates):
                self.set_message("Live overrides cleared; attachment kept.",
                                 "ok")
            else:
                self.set_message("Cannot update live control.", "error")
        else:
            if clear_control(pid):
                self.set_message("Live overrides cleared.", "ok")
            else:
                self.set_message("Cannot clear live overrides.", "error")

    def attach_live(self, attach: bool):
        status = active_status()
        if not status:
            self.set_message("No fresh active game to attach.", "warn")
            return
        pid = int(status.get("pid", 0))
        if update_control(pid, {"attached": attach}):
            self.set_message(
                f"{'Attached' if attach else 'Detached'} live pid {pid}.", "ok")
        else:
            self.set_message("Cannot write live control.", "error")

    def draw_dashboard(self, canvas: Canvas, x: int, y: int, w: int, h: int):
        status, fresh = self.status()
        config = load_config()
        usable = w - 2
        left_w = max(34, int(usable * 0.50))
        right_w = usable - left_w - 1
        left_x = 1
        right_x = left_x + left_w + 1
        top_h = max(9, int(h * 0.54))
        bottom_h = h - top_h
        if bottom_h < 4:
            top_h = h - 4
            bottom_h = 4

        # Active game panel
        ix, iy, iw, ih = canvas.box(
            left_x, y, left_w, top_h, "ACTIVE GAME",
            border=ST.border_accent if fresh else ST.border)
        if status and fresh:
            state = str(status.get("state") or "idle")
            paused = bool(status.get("paused")) or state == "paused"
            if paused:
                state_text, badge = "PAUSED", ST.yellow
            elif state == "generating":
                state_text, badge = "GENERATING", ST.green
            else:
                state_text, badge = state.upper(), ST.blue
            process = str(status.get("process") or "unknown")
            row = iy
            canvas.put(ix, row, "● " if UNICODE else "* ", badge)
            canvas.put(ix + 2, row, state_text, badge)
            canvas.put(ix + 15, row, truncate(process, max(4, iw - 24)),
                       ST.text_bold)
            canvas.put_right(ix + iw - 1, row,
                             f"pid {status.get('pid', 0)}", ST.muted)
            row += 1
            app_fps = float(status.get("app_fps", 0) or 0)
            pres = float(status.get("presented_fps", 0) or 0)
            arrow = "→" if UNICODE else "->"
            canvas.put(ix, row,
                       f"{app_fps:5.1f} {arrow} {pres:5.1f} fps", ST.accent)
            mult = float(self.dashboard_effective("multiplier", status,
                                                  config) or 2)
            ratio = 0.0
            if app_fps > 0 and mult > 1:
                ratio = max(0.0, min(1.0, pres / (app_fps * mult)))
            blocks = int(round(ratio * max(4, min(18, iw - 28))))
            if blocks:
                bar = ("█" * blocks if UNICODE else "#" * blocks)
                canvas.put_right(ix + iw - 1, row, bar, ST.green)
            row += 1
            overhead = float(status.get("overhead_ms", 0) or 0)
            vrr = ("VRR active" if status.get("vrr_enabled")
                   else "VRR capable" if status.get("vrr_capable")
                   else "VRR off")
            vrr_style = (ST.green if status.get("vrr_enabled")
                         else ST.yellow if status.get("vrr_capable")
                         else ST.muted)
            canvas.put(ix, row,
                       f"overhead {overhead:.2f} ms", ST.muted)
            canvas.put(ix + 20, row, vrr, vrr_style)
            row += 1
            gen = str(status.get("generator") or "ffx")
            perf = "half-res" if status.get("performance_mode") else "full-res"
            fill_num = int(status.get("fill_fps", 0) or 0)
            fill_text = ("auto" if fill_num < 0 else "off" if fill_num == 0
                         else f"{fill_num} fps")
            target = int(status.get("target_fps", 0) or 0)
            cap_num = int(status.get("max_presented_fps", 0) or 0)
            cap_text = ("auto" if cap_num < 0 else "off" if cap_num == 0
                        else f"{cap_num} fps")
            canvas.put(ix, row,
                       truncate(f"{int(mult)}x {gen} · {perf} · "
                                f"fill {fill_text}", iw), ST.text)
            row += 1
            canvas.put(ix, row,
                       truncate(f"start {target} fps · cap {cap_text}",
                                iw), ST.muted)
            row += 1
            overlay_on = bool(self.dashboard_effective("overlay", status,
                                                       config))
            bench_on = bool(self.dashboard_effective("benchmark", status,
                                                     config))
            canvas.put(ix, row, "Overlay ", ST.muted)
            canvas.put(ix + 8, row, "ON" if overlay_on else "OFF",
                       ST.green if overlay_on else ST.dim)
            canvas.put(ix + 16, row, "Benchmark ", ST.muted)
            canvas.put(ix + 26, row, "recording" if bench_on else "off",
                       ST.yellow if bench_on else ST.dim)
            row += 1
            if paused:
                canvas.put(ix, row, "Generation paused — presenting real "
                           "frames only", ST.yellow)
        else:
            canvas.put(ix, iy, "No active game attached", ST.text_bold)
            canvas.put(ix, iy + 1,
                       "Start a game and attach it from the Games tab or "
                       "OpenFG Control.", ST.muted)
            canvas.put(ix, iy + 2,
                       f"status: {truncate_mid(status_path(), iw)}", ST.dim)
            if status and not fresh:
                canvas.put(ix, iy + 3,
                           f"stale status: {status.get('process', 'unknown')} "
                           f"(pid {status.get('pid', 0)})", ST.yellow)
            row = iy + 5
            canvas.put(ix, row,
                       f"Config: {'autostart ON' if config.get('enabled') else 'autostart OFF'} · "
                       f"{config.get('multiplier')}x {config.get('generator')} · "
                       f"pacing {config.get('pacing')}", ST.muted)
            row += 1
            canvas.put(ix, row,
                       f"Overlay: {'on' if config.get('overlay') else 'off'} · "
                       f"{config.get('overlay_position')} · "
                       f"theme {config.get('overlay_theme', 'default')}",
                       ST.muted)

        # Quick controls panel
        rx, ry, rw, rh = canvas.box(
            right_x, y, right_w, top_h, "QUICK CONTROLS")
        status_val, fresh_val = self.status()
        active = bool(status_val and fresh_val)
        pid = int(status_val.get("pid", 0)) if active else 0
        overlay_on = bool(self.dashboard_effective("overlay", status_val,
                                                   config))
        pause_on = bool(self.dashboard_effective("paused", status_val,
                                                 config))
        bench_on = bool(self.dashboard_effective("benchmark", status_val,
                                                 config))
        row = ry
        bx = rx
        width_used, _ = self.draw_toggle_button(
            canvas, bx, row, "Overlay", overlay_on,
            lambda: self.toggle_live_key("overlay"))
        bx += width_used + 1
        width_used, _ = self.draw_toggle_button(
            canvas, bx, row, "Pause", pause_on,
            lambda: self.toggle_live_key("paused"), "yellow")
        bx += width_used + 1
        bench_width = text_width(" Bench OFF ")
        if bx + bench_width <= rx + rw:
            self.draw_toggle_button(
                canvas, bx, row, "Bench", bench_on,
                lambda: self.toggle_live_key("benchmark"), "orange")
        row += 1
        bx = rx
        width_used, _ = self.add_button(canvas, bx, row, "Attach",
                                         lambda: self.attach_live(True))
        bx += width_used + 1
        width_used, _ = self.add_button(canvas, bx, row, "Detach",
                                         lambda: self.attach_live(False))
        bx += width_used + 1
        if bx + 10 <= rx + rw:
            self.add_button(canvas, bx, row, "Reset live",
                            lambda: self.reset_live())
        row += 2
        if row < ry + rh:
            canvas.put(rx, row, "Multiplier", ST.muted)
            row += 1
        if row < ry + rh:
            bx = rx
            mult = int(self.dashboard_effective("multiplier", status_val,
                                                config) or 2)
            for value in (2, 3, 4):
                label = f"{value}x" if UNICODE else f"{value}x"
                idx = canvas.add_focus(
                    lambda v=value: self.set_multiplier(v))
                style = (ST.button_on if value == mult
                         else ST.button_off if not active
                         else ST.button)
                if idx == self.focus:
                    style = (ST.button_focus if value == mult
                             else ST.button_focus_dim)
                text = f" {label} "
                canvas.put(bx, row, text, style)
                canvas.add_click(
                    bx, row, text_width(text), 1,
                    lambda v=value: self.set_multiplier(v), idx)
                bx += text_width(text) + 1
            row += 1
        if row < ry + rh:
            bx = rx
            fill = self.dashboard_effective("fill_fps", status_val, config)
            fill_label = ("Fill auto" if int(fill or 0) < 0
                          else f"Fill {int(fill)}" if int(fill or 0) > 0
                          else "Fill off")
            width_used, _ = self.add_button(
                canvas, bx, row, fill_label, self._edit_live_fill)
            bx += width_used + 1
            target = int(self.dashboard_effective("target_fps", status_val,
                                                  config) or 0)
            width_used, _ = self.add_button(
                canvas, bx, row, f"Target {target}", self._edit_live_target)
            bx += width_used + 1
            if bx + 9 <= rx + rw:
                cap = int(self.dashboard_effective("max_presented_fps",
                                                   status_val, config) or 0)
                cap_label = ("Cap auto" if cap < 0 else "Cap off" if cap == 0
                             else f"Cap {cap}")
                self.add_button(canvas, bx, row, cap_label, self._edit_live_cap)
            row += 1
        if row + 1 < ry + rh:
            row += 1
            hint = ("Click a chip to toggle or edit. Changes save to conf.toml "
                    "and apply live when a game is active.")
            for line in wrap_text(hint, rw)[:max(1, ry + rh - row)]:
                canvas.put(rx, row, line, ST.dim)
                row += 1

        # Benchmark panel
        bx1, by1, bw1, bh1 = canvas.box(
            left_x, y + top_h, left_w, bottom_h, "BENCHMARK")
        raw = status if (status and fresh) else None
        recording = bool(self.dashboard_effective("benchmark", status,
                                                  config))
        row = by1
        if raw and recording:
            canvas.put(bx1, row, "● recording", ST.yellow)
            canvas.put_right(bx1 + bw1 - 1, row,
                             f"config {'on' if config.get('benchmark') else 'off'}",
                             ST.dim)
            row += 1
            app_b = float(raw.get("benchmark_app_fps", 0) or 0)
            pres_b = float(raw.get("benchmark_presented_fps", 0) or 0)
            arrow = "→" if UNICODE else "->"
            canvas.put(bx1, row,
                       f"{int(raw.get('benchmark_samples', 0))} samples  "
                       f"{app_b:.1f} {arrow} {pres_b:.1f} fps", ST.accent)
            row += 1
            for label, key in (("p50", "benchmark_p50_ms"),
                               ("p95", "benchmark_p95_ms"),
                               ("p99", "benchmark_p99_ms")):
                value = float(raw.get(key, 0) or 0)
                canvas.put(bx1, row, f"{label:<4} {value:6.2f} ms", ST.text)
                bar_w = max(4, bw1 - 18)
                filled = min(bar_w, int(value / 33.3 * bar_w))
                bar = "█" * filled + "░" * (bar_w - filled) if UNICODE \
                    else "#" * filled + "." * (bar_w - filled)
                canvas.put(bx1 + 15, row, bar, ST.green if label == "p50"
                           else ST.yellow if label == "p95" else ST.red)
                row += 1
            canvas.put(bx1, row, truncate(
                f"1% {float(raw.get('benchmark_low1_fps', 0) or 0):.1f}  "
                f"0.1% {float(raw.get('benchmark_low01_fps', 0) or 0):.1f}  "
                f"jitter {float(raw.get('benchmark_jitter_ms', 0) or 0):.2f} ms",
                bw1), ST.text)
            row += 1
            if row < by1 + bh1:
                csv = str(raw.get("benchmark_csv") or "")
                canvas.put(bx1, row,
                           truncate_mid("CSV: " + csv, bw1)
                           if csv else "CSV: pending", ST.dim)
        else:
            if raw and not recording:
                canvas.put(bx1, row, "● not recording", ST.muted)
            else:
                canvas.put(bx1, row, "○ not recording", ST.muted)
            canvas.put_right(bx1 + bw1 - 1, row,
                             f"config {'on' if config.get('benchmark') else 'off'}",
                             ST.dim)
            row += 1
            canvas.put(bx1, row,
                       truncate_mid("Output: " +
                                    (config.get("benchmark_path") or
                                     str(state_dir() / "openfg" / "benchmark")),
                                    bw1), ST.muted)
            row += 1
            # show the newest benchmark JSON on disk, if any
            bench_dir = state_dir() / "openfg" / "benchmark"
            latest = None
            try:
                candidates = [p for p in bench_dir.glob("*.json")
                              if p.is_file()]
                if candidates:
                    latest = max(candidates, key=lambda p: p.stat().st_mtime)
            except OSError:
                latest = None
            if latest:
                canvas.put(bx1, row, "Latest summary:", ST.muted)
                row += 1
                if row < by1 + bh1:
                    canvas.put(bx1, row,
                               truncate_mid(str(latest), bw1), ST.text)
            elif row < by1 + bh1:
                canvas.put(bx1, row,
                           "Toggle Benchmark or enable it in Config to "
                           "record telemetry.", ST.dim)

        # Config & library panel
        cx1, cy1, cw1, ch1 = canvas.box(
            right_x, y + top_h, right_w, bottom_h, "CONFIG & LIBRARY")
        row = cy1
        fill_cfg = int(config.get("fill_fps", 0) or 0)
        cap_cfg = int(config.get("max_presented_fps", 0) or 0)
        lines = [
            (f"Autostart {'ON' if config.get('enabled') else 'OFF'} · "
             f"{config.get('multiplier')}x {config.get('generator')} · "
             f"{config.get('pacing')}", ST.text),
            (f"Fill {'auto' if fill_cfg < 0 else 'off' if fill_cfg == 0 else str(fill_cfg)}"
             f" · target {config.get('target_fps', 0)} · "
             f"cap {'auto' if cap_cfg < 0 else 'off' if cap_cfg == 0 else str(cap_cfg)}",
             ST.muted),
            (f"Overlay {'on' if config.get('overlay') else 'off'} · "
             f"{config.get('overlay_position')} · "
             f"{config.get('overlay_theme', 'default')}"
             + (" · 1-line" if config.get("overlay_single_line") else ""),
             ST.muted),
            ("Items: " + ", ".join(str(i) for i in config.get(
                "overlay_items", [])), ST.dim),
            (f"Debug {'on' if config.get('debug') else 'off'} · "
             f"timing {'on' if config.get('present_timing') else 'off'} · "
             f"bench {'on' if config.get('benchmark') else 'off'}", ST.muted),
            (f"Games {len(openfg_games.load_games())} · "
             f"Profiles {len(profile_files())} · "
             f"Themes {len(list_overlay_themes())}", ST.accent),
            (f"Config: {truncate_mid(config_path(), cw1 - 8)}", ST.dim),
        ]
        for text, style in lines:
            if row >= cy1 + ch1:
                break
            canvas.put(cx1, row, truncate(text, cw1), style)
            row += 1

    # ---- live tab ----

    def live_effective_layout(self, key: str, status, config):
        if status and not status_is_stale(status):
            pid = int(status.get("pid", 0) or 0)
            ctl = read_control()
            if int(ctl.get("pid", 0)) == pid and key in ctl:
                return ctl[key], True
        mapping = {
            "overlay_position": config.get("overlay_position"),
            "overlay_margin": config.get("overlay_margin"),
            "overlay_opacity": config.get("overlay_opacity"),
            "overlay_size": config.get("overlay_size"),
            "overlay_font": config.get("overlay_font"),
            "overlay_detail": config.get("overlay_detail"),
            "overlay_theme": config.get("overlay_theme"),
            "overlay_single_line": config.get("overlay_single_line"),
            "overlay_items": config.get("overlay_items"),
        }
        return mapping.get(key), False

    def edit_live_overlay_field(self, key: str):
        status = active_status()
        config = load_config()
        value, _is_override = self.live_effective_layout(key, status, config)
        label = FIELD_LABELS.get(key, key)

        def commit(new_value):
            self.update_setting(
                {key: new_value},
                {key: new_value} if status else None,
                label)

        if key == "overlay_position":
            choice = self.run_choice("Overlay position",
                                     [(p, p) for p in OVERLAY_POSITIONS],
                                     current=value)
            if choice:
                commit(choice)
        elif key == "overlay_font":
            choice = self.run_choice("Overlay font",
                                     [(p, p) for p in OVERLAY_FONTS],
                                     current=value)
            if choice:
                commit(choice)
        elif key == "overlay_detail":
            choice = self.run_choice("Overlay detail",
                                     [(p, p) for p in OVERLAY_DETAILS],
                                     current=value)
            if choice:
                commit(choice)
        elif key == "overlay_theme":
            options = [("default", "Default (neutral)")]
            options += [(tid, f"{name} ({tid})")
                        for tid, name in list_overlay_themes()]
            options.append(("__custom__", "Custom name or path..."))
            choice = self.run_choice("Overlay theme", options,
                                     current=str(value))
            if choice == "__custom__":
                text = self.run_input("Overlay theme", "Theme name or path",
                                      str(value), " default, id or path")
                if text is not None:
                    commit(text)
            elif choice:
                commit(choice)
        elif key == "overlay_single_line":
            commit(not bool(value))
        elif key == "overlay_items":
            result = self.run_multiselect(
                "Overlay items", [(i, i) for i in OVERLAY_ITEMS],
                list(value or []))
            if result is not None:
                if result:
                    commit(result)
                else:
                    self.set_message("Select at least one overlay item.",
                                     "warn")
        elif key in ("overlay_margin", "overlay_opacity", "overlay_size"):
            limits = {"overlay_margin": (0, 512, "0..512 px (0 = auto)"),
                      "overlay_opacity": (0, 100, "0..100 %"),
                      "overlay_size": (0, 4, "0 = auto, 1..4")}
            lo, hi, hint = limits[key]
            chosen = self.run_input(
                label, label, str(int(value or 0)),
                " " + hint, validator=self._validate_int(lo, hi))
            if chosen is not None:
                commit(int(chosen))

    def apply_saved_overlay_live(self):
        status = active_status()
        if not status:
            self.set_message(
                "No active game; saved overlay settings are already in "
                "conf.toml and apply on the next launch.", "warn")
            return
        config = load_config()
        updates = {
            "overlay": bool(config.get("overlay")),
            "overlay_position": config.get("overlay_position"),
            "overlay_margin": int(config.get("overlay_margin", 0)),
            "overlay_opacity": int(config.get("overlay_opacity", 90)),
            "overlay_size": int(config.get("overlay_size", 0)),
            "overlay_font": config.get("overlay_font"),
            "overlay_detail": config.get("overlay_detail"),
            "overlay_theme": config.get("overlay_theme", "default"),
            "overlay_single_line": bool(config.get("overlay_single_line",
                                                   False)),
            "overlay_items": list(config.get("overlay_items", [])),
        }
        self.live_control_update(updates)

    def draw_live(self, canvas: Canvas, x: int, y: int, w: int, h: int):
        status, fresh = self.status()
        active = bool(status and fresh)
        config = load_config()
        usable = w - 2
        left_w = max(36, int(usable * 0.48))
        right_w = usable - left_w - 1
        left_x = 1
        right_x = left_x + left_w + 1

        lx, ly, lw, lh = canvas.box(
            left_x, y, left_w, h, "RUNTIME CONTROLS", border=ST.border)
        row = ly
        target = (f"pid {status.get('pid', 0)} · "
                  f"{status.get('process', 'unknown')}"
                  if active else "no active game")
        canvas.put(lx, row, truncate(target, lw), 
                   ST.green if active else ST.yellow)
        row += 1
        canvas.put(lx, row, "─" * lw if UNICODE else "-" * lw, ST.border_dim)
        row += 1

        def add_live_row(label, value, action, value_style=None):
            nonlocal row
            if row >= ly + lh:
                return
            self.draw_row(canvas, lx, row, lw, label, value, action,
                          value_style=value_style)
            row += 1

        overlay_on = bool(self.dashboard_effective("overlay", status, config))
        pause_on = bool(self.dashboard_effective("paused", status, config))
        bench_on = bool(self.dashboard_effective("benchmark", status, config))
        mult = int(self.dashboard_effective("multiplier", status, config) or 2)
        add_live_row("Overlay", "ON" if overlay_on else "OFF",
                     lambda: self.toggle_live_key("overlay"),
                     ST.green if overlay_on else ST.dim)
        add_live_row("Pause generation", "PAUSED" if pause_on else "running",
                     lambda: self.toggle_live_key("paused"),
                     ST.yellow if pause_on else ST.muted)
        add_live_row("Benchmark recording", "RECORDING" if bench_on else "off",
                     lambda: self.toggle_live_key("benchmark"),
                     ST.yellow if bench_on else ST.muted)
        add_live_row("Multiplier", f"{mult}x", self.edit_live_multiplier,
                     ST.accent)
        fill = self.dashboard_effective("fill_fps", status, config)
        add_live_row("Fill target", format_fill(fill or 0),
                     self._edit_live_fill, ST.accent)
        target_fps = int(self.dashboard_effective("target_fps", status,
                                                  config) or 0)
        add_live_row("Start below source", f"{target_fps} fps",
                     self._edit_live_target)
        cap = int(self.dashboard_effective("max_presented_fps", status,
                                           config) or 0)
        add_live_row("Max presented cap", format_cap(cap),
                     self._edit_live_cap)
        add_live_row("Attach live", "attached = true",
                     lambda: self.attach_live(True), ST.accent)
        add_live_row("Detach live", "attached = false",
                     lambda: self.attach_live(False), ST.yellow)
        add_live_row("Reset all live overrides", "clear",
                     lambda: self.reset_live())
        row += 1
        if row + 2 < ly + lh:
            hint = ("Click a row to edit; changes save to conf.toml and "
                    "apply live when a game is active. Pause/attach are "
                    "runtime-only and need an active game.")
            for line in wrap_text(hint, lw)[:3]:
                if row >= ly + lh:
                    break
                canvas.put(lx, row, line, ST.dim)
                row += 1

        # Overlay layout panel
        rx, ry, rw, rh = canvas.box(
            right_x, y, right_w, h, "OVERLAY LAYOUT (LIVE)")
        row = ry
        for key, label in OVERLAY_LIVE_FIELDS:
            if row >= ry + rh - 2:
                break
            value, is_override = self.live_effective_layout(key, status,
                                                            config)
            if key == "overlay_items" and isinstance(value, list):
                display = ", ".join(str(i) for i in value)
            elif key == "overlay_single_line":
                display = "ON" if value else "off"
            else:
                display = str(value)
            if is_override and active:
                display += " *"
            action = (lambda k=key: self.edit_live_overlay_field(k))
            self.draw_row(canvas, rx, row, rw, label, display, action,
                          value_style=ST.accent if is_override and active
                          else None)
            row += 1
        row += 1
        if row < ry + rh:
            bx = rx
            width_used, _ = self.add_button(canvas, bx, row,
                                             "Apply saved layout",
                                             self.apply_saved_overlay_live)
            bx += width_used + 1
            if bx + 13 <= rx + rw:
                self.add_button(canvas, bx, row, "Reset layout",
                                lambda: self.reset_live(overlay_only=True))
            row += 1
        if row < ry + rh:
            canvas.put(rx, row,
                       "* = live override; otherwise saved config value",
                       ST.dim)

    # ---- config tab ----

    def edit_config_field(self, key: str):
        config = self.config
        current = config.get(key)
        value = None
        if key in FIELD_CHOICES:
            choice = self.run_choice(
                f"Edit {FIELD_LABELS.get(key, key)}",
                [(v, v) for v in FIELD_CHOICES[key]],
                current=str(current))
            if choice is None:
                return
            value = choice
        elif isinstance(current, bool):
            choice = self.run_choice(
                f"Edit {FIELD_LABELS.get(key, key)}",
                [("on", "On"), ("off", "Off")],
                current="on" if current else "off")
            if choice is None:
                return
            value = choice == "on"
        elif key == "overlay_items":
            result = self.run_multiselect(
                "Overlay items", [(i, i) for i in OVERLAY_ITEMS],
                list(current or []))
            if result is None:
                return
            value = result
        elif key == "overlay_theme":
            options = [("default", "Default (neutral)")]
            options += [(tid, f"{name} ({tid})")
                        for tid, name in list_overlay_themes()]
            if current and current not in [v for v, _l in options]:
                options.append((str(current), f"{current} (current)"))
            options.append(("__custom__", "Custom name or path..."))
            choice = self.run_choice("Overlay theme", options,
                                     current=str(current or "default"))
            if choice is None:
                return
            if choice == "__custom__":
                text = self.run_input(
                    "Overlay theme", "Theme name or path",
                    str(current or "default"),
                    " default, a theme id from the themes folder, or a path")
                if text is None:
                    return
                value = text
            else:
                value = choice
        else:
            hint = FIELD_HINTS.get(key, "")
            display = str(current)
            if isinstance(current, list):
                display = ", ".join(str(i) for i in current)
            text = self.run_input(
                f"Edit {FIELD_LABELS.get(key, key)}",
                FIELD_LABELS.get(key, key), display, " " + hint)
            if text is None:
                return
            try:
                value = parse_field_value(key, text, current)
            except ValueError as exc:
                self.set_message(f"Invalid value: {exc}", "error")
                return
        candidate = dict(config)
        candidate[key] = value
        valid, message = validate_config_data(candidate)
        if not valid:
            self.set_message(message, "error")
            return
        config.clear()
        config.update(candidate)
        self.config_dirty = True
        self.set_message(f"Updated {FIELD_LABELS.get(key, key)} "
                         "(unsaved changes).", "ok")

    def save_config_target(self):
        valid, message = validate_config_data(self.config)
        if not valid:
            self.set_message(message, "error")
            return
        try:
            save_config_to(Path(self.config_target), self.config)
        except OSError as exc:
            self.set_message(f"Cannot write {self.config_target}: {exc}",
                             "error")
            return
        self.config_dirty = False
        self.set_message(f"Saved {self.config_target}.", "ok")

    def reload_config_target(self):
        if self.config_dirty:
            if not self.run_confirm(
                    "Reload", "Discard unsaved changes and reload from disk?",
                    default=False):
                return
        self.config = load_config(Path(self.config_target))
        self.config_dirty = False
        self.set_message("Reloaded from disk.", "info")

    def validate_config_target(self):
        valid, message = validate_config_data(self.config)
        self.set_message(message, "ok" if valid else "error")

    def close_profile_editor(self):
        if self.config_dirty:
            if not self.run_confirm(
                    "Close profile",
                    "Discard unsaved profile changes?", default=False):
                return
        self.config_target = config_path()
        self.config_kind = "main"
        self.config = load_config()
        self.config_dirty = False
        self.config_section = "frame"
        self.switch_tab("profiles")

    def draw_config(self, canvas: Canvas, x: int, y: int, w: int, h: int):
        usable = w - 2
        left_w = max(24, min(30, int(usable * 0.27)))
        right_w = usable - left_w - 1
        left_x = 1
        right_x = left_x + left_w + 1
        lx, ly, lw, lh = canvas.box(
            left_x, y, left_w, h, "SECTIONS")
        row = ly
        short_labels = {
            "frame": "Frame generation",
            "overlay": "Overlay & theme",
            "gate": "Gate & pacing",
            "video": "Video profile",
            "hotkeys": "Global hotkeys",
            "scaler": "Scaler / neural",
        }
        for idx, section in enumerate(self.config_section_names):
            if row >= ly + lh:
                break
            label = short_labels.get(section, GROUP_LABELS[section])
            selected = section == self.config_section
            self.draw_row(
                canvas, lx, row, lw, label, "",
                lambda s=section: self.select_config_section(s),
                selected=selected)
            if selected:
                # accent marker on selected section
                canvas.put(lx, row, "●" if UNICODE else "*", ST.accent)
            row += 1
        row += 1
        if row < ly + lh:
            canvas.put(lx, row,
                       f"{'Main config' if self.config_kind == 'main' else 'Profile'}",
                       ST.muted)
            row += 1
            if row < ly + lh:
                canvas.put(lx, row,
                           truncate_mid(self.config_target, lw), ST.dim)

        title = (f"CONFIG — {Path(self.config_target).name}"
                 + ("  ● unsaved" if self.config_dirty else ""))
        rx, ry, rw, rh = canvas.box(
            right_x, y, right_w, h, title,
            border=ST.border_accent if self.config_dirty else ST.border)
        row = ry
        if row < ry + rh:
            canvas.put(rx, row,
                       truncate_mid(str(self.config_target), rw), ST.dim)
            row += 1
            canvas.put(rx, row, "─" * rw if UNICODE else "-" * rw,
                       ST.border_dim)
            row += 1

        fields = GROUP_FIELDS[self.config_section]
        # Buttons row pinned near the bottom inside the panel.
        button_y = ry + rh - 1
        # Reserve space for buttons; fields fill above.
        field_rows = max(1, button_y - row)
        visible_fields = fields[:field_rows]
        for key in visible_fields:
            if row >= button_y:
                break
            label = FIELD_LABELS.get(key, key)
            display = format_field_value(key, self.config.get(key))
            self.draw_row(
                canvas, rx, row, rw, label, display,
                lambda k=key: self.edit_config_field(k))
            row += 1
        if len(fields) > len(visible_fields):
            canvas.put_right(rx + rw - 1, button_y - 1,
                             f"+{len(fields) - len(visible_fields)} more",
                             ST.dim)
        bx = rx
        width_used, _ = self.add_button(canvas, bx, button_y, "Save",
                                         self.save_config_target)
        bx += width_used + 1
        width_used, _ = self.add_button(canvas, bx, button_y, "Validate",
                                         self.validate_config_target)
        bx += width_used + 1
        if bx + 8 <= rx + rw:
            width_used, _ = self.add_button(canvas, bx, button_y, "Reload",
                                             self.reload_config_target)
            bx += width_used + 1
        if self.config_kind == "profile" and bx + 14 <= rx + rw:
            self.add_button(canvas, bx, button_y, "Close profile",
                            self.close_profile_editor)

    def select_config_section(self, section: str):
        if section not in GROUP_FIELDS:
            return
        self.config_section = section
        self.config_scroll = 0
        # After choosing a section, focus the first field next time if
        # desired; keep focus on section row for keyboard, click affordance.
        self.set_message(f"Section: {GROUP_LABELS[section]}", "info")

    # ---- overlay tab ----

    def set_theme_for_saved_config(self, theme_id: str):
        valid, message = theme_check(theme_id)
        if not valid and theme_id != "default":
            self.set_message(message, "error")
            return
        status = active_status()
        self.update_setting(
            {"overlay_theme": theme_id},
            {"overlay_theme": theme_id} if status else None,
            f"Overlay theme '{theme_id}'")

    def draw_overlay(self, canvas: Canvas, x: int, y: int, w: int, h: int):
        status, fresh = self.status()
        active = bool(status and fresh)
        config = load_config()
        self.themes = list_overlay_themes()
        usable = w - 2
        left_w = max(36, int(usable * 0.48))
        right_w = usable - left_w - 1
        left_x = 1
        right_x = left_x + left_w + 1

        lx, ly, lw, lh = canvas.box(
            left_x, y, left_w, h, "OVERLAY LAYOUT")
        row = ly
        target_text = (f"live: pid {status.get('pid', 0)} · changes save to "
                       "conf.toml" if active else
                       "no active game · edits save to conf.toml")
        canvas.put(lx, row, truncate(target_text, lw),
                   ST.green if active else ST.muted)
        row += 1
        canvas.put(lx, row, "─" * lw if UNICODE else "-" * lw, ST.border_dim)
        row += 1
        for key, label in OVERLAY_LIVE_FIELDS:
            if row >= ly + lh - 3:
                break
            value, is_override = self.live_effective_layout(key, status,
                                                            config)
            if key == "overlay_items" and isinstance(value, list):
                display = ", ".join(str(i) for i in value)
            elif key == "overlay_single_line":
                display = "ON" if value else "off"
            else:
                display = str(value)
            if is_override and active:
                display += " *"
            self.draw_row(
                canvas, lx, row, lw, label, display,
                lambda k=key: self.edit_live_overlay_field(k),
                value_style=ST.accent if is_override and active else None)
            row += 1
        row = ly + lh - 2
        bx = lx
        width_used, _ = self.add_button(canvas, bx, row, "Apply saved",
                                         self.apply_saved_overlay_live)
        bx += width_used + 1
        self.add_button(canvas, bx, row, "Reset live layout",
                        lambda: self.reset_live(overlay_only=True))
        canvas.put(lx, ly + lh - 1,
                   "* = live override; otherwise saved config value",
                   ST.dim)

        # Right panel: saved overlay summary + theme list
        rx, ry, rw, rh = canvas.box(
            right_x, y, right_w, h, "SAVED OVERLAY & THEMES")
        row = ry
        summary = [
            ("Enabled", "on" if config.get("overlay") else "off"),
            ("Position", str(config.get("overlay_position"))),
            ("Margin", f"{config.get('overlay_margin')} px"),
            ("Opacity", f"{config.get('overlay_opacity')}%"),
            ("Size", str(config.get("overlay_size"))),
            ("Font / detail", f"{config.get('overlay_font')} / "
             f"{config.get('overlay_detail')}"),
            ("Theme", str(config.get("overlay_theme", "default"))),
            ("Single line", "on" if config.get("overlay_single_line")
             else "off"),
            ("Items", ", ".join(str(i) for i in config.get(
                "overlay_items", []))),
        ]
        for label, value in summary:
            if row >= ry + 9:
                break
            canvas.put(rx, row, f"{label:<13}", ST.muted)
            canvas.put(rx + 14, row, truncate(value, rw - 14), ST.text)
            row += 1
        row += 1
        button_y = ry + rh - 2
        if row < button_y - 1:
            self.draw_theme_list(canvas, rx, row, rw,
                                 button_y - 1 - row,
                                 select_attr="overlay_theme_selected",
                                 show_header=False)
        bx = rx
        width_used, _ = self.add_button(
            canvas, bx, button_y, "Use theme",
            lambda: self.set_theme_for_saved_config(
                self.overlay_theme_selected or "default"))
        bx += width_used + 1
        width_used, _ = self.add_button(
            canvas, bx, button_y, "Validate",
            lambda: self._set_theme_message(
                self.overlay_theme_selected or "default"))
        bx += width_used + 1
        if bx + 12 <= rx + rw:
            self.add_button(canvas, bx, button_y, "Edit saved",
                            self.edit_saved_overlay)
        canvas.put(rx, ry + rh - 1,
                   truncate("Click a theme to select; Use theme saves it "
                            "to conf.toml.", rw), ST.dim)

    def draw_theme_list(self, canvas: Canvas, x: int, y: int, w: int,
                        height: int, select_attr: str, show_header=True):
        """Draw default + user themes with color swatches."""
        entries = [("default", "Default (neutral)",
                    "default", {}, None)]
        for tid, name in self.themes:
            path = themes_dir() / f"{tid}.toml"
            parsed = parse_theme_file(path)
            entries.append((tid, name, "user", parsed, path))
        selected = getattr(self, select_attr, "default")
        names = [entry[0] for entry in entries]
        if selected not in names:
            selected = "default"
            setattr(self, select_attr, selected)
        selected_index = names.index(selected)
        visible = max(1, height)
        # keep selected visible
        scroll = max(0, selected_index - visible + 1) if selected_index >= visible else 0
        if select_attr == "theme_selected":
            scroll = min(max(0, len(entries) - visible), self.theme_scroll)
            # adjust if selection outside view
            if selected_index < scroll:
                scroll = selected_index
                self.theme_scroll = scroll
            elif selected_index >= scroll + visible:
                scroll = selected_index - visible + 1
                self.theme_scroll = scroll
        else:
            # overlay panel keeps selected in a small window
            pass
        row = y
        for idx in range(scroll, min(len(entries), scroll + visible)):
            if row >= y + height:
                break
            tid, name, kind, parsed, path = entries[idx]
            if kind == "default" or not parsed:
                bg, fg, gr = theme_colors(
                    parsed if parsed else {"background": "#000000ff",
                                           "text": "#ffffffff",
                                           "graph": "#ffffffff"},
                    C_PANEL)
            else:
                bg, fg, gr = theme_colors(parsed, C_PANEL)
            swatch_style = sgr(fg=fg, bg=bg, bold=True)
            selected_row = tid == selected
            row_style = ST.row_selected if selected_row else ST.row
            action = lambda t=tid: setattr(self, select_attr, t)
            idx_focus = canvas.add_focus(action)
            focused = idx_focus == self.focus
            if focused:
                row_style = ST.row_focus
            canvas.fill(x, row, w, 1, row_style)
            marker = "▸ " if focused else ("● " if selected_row else "  ")
            canvas.put(x, row, marker, row_style)
            swatch = "██" if UNICODE else "##"
            canvas.put(x + 2, row, swatch, swatch_style)
            canvas.put(x + 5, row, truncate(f"{tid}  {name}",
                                            max(4, w - 22)), row_style)
            if kind == "user":
                if not parsed:
                    canvas.put_right(x + w - 1, row, "invalid", ST.red)
                else:
                    dot = "●" if UNICODE else "*"
                    graph_fg = C_DARK if focused else gr
                    canvas.put_right(x + w - 1, row, dot * 3,
                                     sgr(fg=graph_fg,
                                         bg=self.row_style_bg(selected_row,
                                                              focused)))
            else:
                canvas.put_right(x + w - 1, row, "built-in", ST.dim)
            canvas.add_click(x, row, w, 1, action, idx_focus)
            row += 1
        if len(entries) > visible:
            canvas.put_right(x + w - 1, y + height - 1,
                             f"{selected_index + 1}/{len(entries)}", ST.dim)

    # helper only used for graph swatch bg above
    def row_style_bg(self, selected, focused):
        return C_FOCUS if focused else C_SELECT if selected else C_PANEL

    def _set_theme_message(self, theme_id: str):
        valid, message = theme_check(theme_id)
        self.set_message(message, "ok" if valid else "error")

    def edit_saved_overlay(self):
        if self.config_kind == "profile":
            if self.config_dirty and not self.run_confirm(
                    "Edit config",
                    "Discard unsaved profile changes and edit the main "
                    "configuration?", default=False):
                return
            self.config_target = config_path()
            self.config_kind = "main"
            self.config = load_config()
            self.config_dirty = False
        self.config_section = "overlay"
        self.switch_tab("config")
        self.load_main_config_if_clean()

    # ---- profiles tab ----

    def select_profile(self, index: int):
        if not self.profiles:
            self.profile_selected = 0
            return
        self.profile_selected = max(0, min(index, len(self.profiles) - 1))

    def selected_profile(self):
        if not self.profiles:
            return None
        self.profile_selected = max(
            0, min(self.profile_selected, len(self.profiles) - 1))
        return self.profiles[self.profile_selected]

    def new_profile(self):
        raw = self.run_input("New profile", "Process name",
                             "", " e.g. Game.exe; profile is saved in "
                             + str(profiles_dir()))
        if not raw:
            return
        process = raw.strip()
        if process.lower().endswith(".toml"):
            process = process[:-5]
        if not process or "/" in process or "\\" in process:
            self.set_message("Process name must not contain slashes.",
                             "error")
            return
        path = openfg_games.profile_path_for(process)
        if path.exists() and not self.run_confirm(
                "New profile", f"Profile {path.name} exists. Overwrite?",
                default=False):
            return
        config = load_config()
        config["enabled"] = True
        valid, message = validate_config_data(config)
        if not valid:
            self.set_message(message, "error")
            return
        try:
            save_config_to(path, config)
        except OSError as exc:
            self.set_message(f"Cannot write {path}: {exc}", "error")
            return
        self.refresh_lists()
        for i, p in enumerate(self.profiles):
            if p == path:
                self.profile_selected = i
                break
        self.set_message(f"Created profile {path.name} from current config.",
                         "ok")

    def edit_profile(self):
        path = self.selected_profile()
        if not path:
            self.set_message("No profile selected.", "warn")
            return
        self.config_target = str(path)
        self.config_kind = "profile"
        self.config = load_config(path)
        self.config_dirty = False
        self.config_section = "frame"
        self.switch_tab("config")
        self.set_message(f"Editing profile {path.stem}; Save writes the "
                         "profile file.", "info")

    def template_profile(self):
        path = self.selected_profile()
        if not path:
            self.set_message("No profile selected.", "warn")
            return
        options = [(t["id"], t["label"], t["description"])
                   for t in openfg_profiles.PROFILE_TEMPLATES]
        choice = self.run_choice("Apply profile template", options)
        if not choice:
            return
        template = openfg_profiles.get_template(choice)
        if not template:
            return
        config = load_config(path)
        config.update(template["overrides"])
        config["video_processes"] = (
            [path.stem] if template["id"] == "video_4x" else [])
        valid, message = validate_config_data(config)
        if not valid:
            self.set_message(message, "error")
            return
        try:
            save_config_to(path, config)
        except OSError as exc:
            self.set_message(f"Cannot write {path}: {exc}", "error")
            return
        self.set_message(f"Applied {template['label']} to {path.stem} "
                         "(overlay preserved).", "ok")

    def validate_profile(self):
        path = self.selected_profile()
        if not path:
            self.set_message("No profile selected.", "warn")
            return
        valid, message = run_cli_validate(path)
        self.set_message(f"{path.stem}: {message}", "ok" if valid else "error")

    def delete_profile(self):
        path = self.selected_profile()
        if not path:
            self.set_message("No profile selected.", "warn")
            return
        if not self.run_confirm("Delete profile",
                                f"Delete profile for {path.stem}?",
                                default=False):
            return
        try:
            path.unlink()
        except OSError as exc:
            self.set_message(f"Cannot delete profile: {exc}", "error")
            return
        self.refresh_lists()
        self.profile_scroll = min(self.profile_scroll,
                                  max(0, len(self.profiles) - 1))
        self.set_message(f"Deleted profile {path.stem}.", "ok")

    def export_profile(self):
        path = self.selected_profile()
        if not path:
            self.set_message("No profile selected.", "warn")
            return
        config = load_config(path)
        valid, message = validate_config_data(config)
        if not valid:
            self.set_message(message, "error")
            return
        suggested = Path.home() / openfg_profiles.profile_export_name(
            path.stem)
        raw = self.run_input("Export profile", "Output path", str(suggested),
                             " .openfg-profile.json shareable file")
        if not raw:
            return
        target = Path(raw).expanduser()
        if target.suffix.lower() != ".json":
            target = Path(str(target) + ".json")
        title = next((g.get("title", "") for g in openfg_games.load_games()
                      if g["process"].lower() == path.stem.lower()), "")
        try:
            openfg_profiles.write_profile_export(
                target, path.stem, title, config)
        except (OSError, ValueError) as exc:
            self.set_message(f"Cannot export: {exc}", "error")
            return
        self.set_message(f"Exported profile to {target}.", "ok")

    def import_profile(self):
        raw = self.run_input("Import profile", "File path", "",
                             " .openfg-profile.json or raw profile .toml")
        if not raw:
            return
        source = Path(raw).expanduser()
        try:
            if source.suffix.lower() == ".toml":
                valid, message = run_cli_validate(source)
                if not valid:
                    raise ValueError(message)
                process = source.stem.strip()
                if not process or "/" in process or "\\" in process:
                    raise ValueError("invalid profile process name")
                title = ""
                config = load_config(source)
            else:
                process, title, imported = (
                    openfg_profiles.read_profile_export(source))
                config = default_config()
                config.update(imported)
        except (OSError, ValueError, TypeError) as exc:
            self.set_message(f"Cannot import: {exc}", "error")
            return
        valid, message = validate_config_data(config)
        if not valid:
            self.set_message(message, "error")
            return
        target = openfg_games.profile_path_for(process)
        if target.exists() and not self.run_confirm(
                "Import profile",
                f"A profile for {process} already exists. Replace it?",
                default=False):
            return
        try:
            save_config_to(target, config)
        except OSError as exc:
            self.set_message(f"Cannot write {target}: {exc}", "error")
            return
        openfg_games.remember_game(process, title)
        self.refresh_lists()
        for i, p in enumerate(self.profiles):
            if p == target:
                self.profile_selected = i
                break
        self.set_message(f"Imported profile for {process}.", "ok")

    def draw_profiles(self, canvas: Canvas, x: int, y: int, w: int, h: int):
        self.profiles = profile_files()
        usable = w - 2
        left_w = max(32, int(usable * 0.46))
        right_w = usable - left_w - 1
        left_x = 1
        right_x = left_x + left_w + 1

        lx, ly, lw, lh = canvas.box(left_x, y, left_w, h, "PROFILES")
        visible = max(1, lh - 1)
        self.profile_visible = visible
        count = len(self.profiles)
        if count:
            self.profile_selected = max(
                0, min(self.profile_selected, count - 1))
            max_scroll = max(0, count - visible)
            self.profile_scroll = max(
                0, min(self.profile_scroll, max_scroll))
            if self.profile_selected < self.profile_scroll:
                self.profile_scroll = self.profile_selected
            elif self.profile_selected >= self.profile_scroll + visible:
                self.profile_scroll = self.profile_selected - visible + 1
        else:
            self.profile_scroll = 0
        row = ly
        if not count:
            canvas.put(lx, row,
                       "No profiles yet. Use New or edit a saved game.",
                       ST.muted)
        for idx in range(self.profile_scroll,
                         min(count, self.profile_scroll + visible)):
            path = self.profiles[idx]
            try:
                config = load_config(path)
                info = (f"{config.get('multiplier')}x "
                        f"{'on' if config.get('enabled') else 'off'}"
                        f"{' · video' if config.get('video_processes') else ''}")
            except Exception:
                info = "invalid"
            selected = idx == self.profile_selected
            action = lambda i=idx: self.select_profile(i)
            self.draw_row(canvas, lx, row, lw, path.stem, info, action,
                          selected=selected, on_focus=action)
            row += 1
        if count > visible:
            canvas.put_right(lx + lw - 1, ly + lh - 1,
                             f"{self.profile_scroll + 1}-"
                             f"{min(count, self.profile_scroll + visible)}"
                             f"/{count}", ST.dim)

        path = self.selected_profile()
        rx, ry, rw, rh = canvas.box(right_x, y, right_w, h, "PROFILE")
        row = ry
        if path:
            try:
                config = load_config(path)
            except Exception:
                config = default_config()
            detail = [
                ("Process", path.stem),
                ("Path", truncate_mid(str(path), rw - 12)),
                ("Autostart", "on" if config.get("enabled") else "off"),
                ("Multiplier", f"{config.get('multiplier')}x "
                 f"{config.get('generator')}"),
                ("Fill", format_fill(config.get("fill_fps", 0))),
                ("Cap", format_cap(config.get("max_presented_fps", 0))),
                ("Overlay", f"{'on' if config.get('overlay') else 'off'} · "
                 f"{config.get('overlay_theme', 'default')}"),
                ("Items", ", ".join(str(i) for i in config.get(
                    "overlay_items", []))),
            ]
            for label, value in detail:
                if row >= ry + rh - 5:
                    break
                canvas.put(rx, row, f"{label:<11}", ST.muted)
                canvas.put(rx + 12, row, truncate(value, rw - 12), ST.text)
                row += 1
        else:
            canvas.put(rx, ry, "Select a profile to view details.", ST.muted)
        # Action buttons in a 2-column grid at the bottom (4 rows max).
        buttons = [
            ("New", self.new_profile),
            ("Edit", self.edit_profile),
            ("Template", self.template_profile),
            ("Validate", self.validate_profile),
            ("Export", self.export_profile),
            ("Import", self.import_profile),
            ("Delete", self.delete_profile),
        ]
        top_row = ry + rh - 4
        cell_w = max(12, rw // 2)
        for idx, (label, action) in enumerate(buttons):
            col = idx % 2
            row_y = top_row + idx // 2
            if row_y >= ry + rh:
                break
            bx = rx + col * cell_w
            self.add_button(canvas, bx, row_y, label, action)

    # ---- games tab ----

    def select_game(self, index: int):
        if not self.games:
            self.game_selected = 0
            return
        self.game_selected = max(0, min(index, len(self.games) - 1))

    def selected_game(self):
        if not self.games:
            return None
        self.game_selected = max(0, min(self.game_selected, len(self.games) - 1))
        return self.games[self.game_selected]

    def add_game_form(self):
        values = self.run_form(
            "Add saved game", [
                ("process", "Process name", "", "e.g. Game.exe"),
                ("title", "Window title", "", "optional display title"),
                ("path", "Executable path", "", "optional path"),
            ],
            " The name is saved in games.json; nothing is launched.")
        if not values:
            return
        process = values["process"].strip()
        if not process:
            self.set_message("Process name is required.", "error")
            return
        openfg_games.remember_game(process, values["title"].strip(),
                                   values["path"].strip())
        self.refresh_lists()
        self.set_message(f"Saved {process} to the games list.", "ok")

    def remove_game(self):
        game = self.selected_game()
        if not game:
            self.set_message("No saved game selected.", "warn")
            return
        if not self.run_confirm(
                "Remove game",
                f"Remove {game['process']} from saved games?", default=False):
            return
        openfg_games.remove_game(game["process"])
        self.refresh_lists()
        self.set_message(f"Removed {game['process']} from saved games.", "ok")

    def game_profile(self):
        game = self.selected_game()
        if not game:
            self.set_message("No saved game selected.", "warn")
            return
        path = openfg_games.profile_path_for(game["process"])
        if not path.exists():
            config = load_config()
            config = dict(config)
            config["enabled"] = True
            valid, message = validate_config_data(config)
            if not valid:
                self.set_message(message, "error")
                return
            try:
                save_config_to(path, config)
            except OSError as exc:
                self.set_message(f"Cannot write {path}: {exc}", "error")
                return
        self.config_target = str(path)
        self.config_kind = "profile"
        self.config = load_config(path)
        self.config_dirty = False
        self.config_section = "frame"
        self.switch_tab("config")
        self.set_message(f"Editing profile for {game['process']}.", "info")

    def steam_scan(self):
        self.set_message("Scanning Steam libraries read-only...", "info")
        self.render_and_show_once()
        try:
            entries = openfg_steam.discover_games(
                [g["process"] for g in self.games])
        except Exception as exc:
            self.set_message(f"Steam scan failed: {exc}", "error")
            return
        if not entries:
            self.set_message(
                "No installed Steam games with a likely .exe were found "
                "(set OPENFG_STEAM_DIRS to override).", "warn")
            return
        options = []
        by_id = {}
        for index, entry in enumerate(entries):
            label = (f"{entry['title']} — {entry['process']} "
                     f"(app {entry['appid']})")
            if entry.get("already_saved"):
                label += " [saved]"
            if entry.get("anti_cheat"):
                label += " [anti-cheat: " + ", ".join(
                    entry["anti_cheat"]) + "]"
            key = str(index)
            options.append((key, label))
            by_id[key] = entry
        selected = self.run_multiselect(
            "Steam library scan (read-only)", options, [],
            " Select games to add to the saved list; nothing is launched.")
        if not selected:
            return
        chosen = [by_id[key] for key in selected]
        anti_cheat = [e for e in chosen if e.get("anti_cheat")]
        if anti_cheat:
            names = ", ".join(e["title"] for e in anti_cheat)
            if not self.run_confirm(
                    "Anti-cheat warning",
                    f"Selected games contain common anti-cheat components: "
                    f"{names}. OpenFG is a Vulkan layer and should not be "
                    "used in online/anti-cheat games. Add them anyway? "
                    "Leave them disabled or use DISABLE_OPENFG=1.",
                    default=False):
                return
        for entry in chosen:
            openfg_games.remember_game(
                entry["process"], entry["title"], entry["exe_path"])
        self.refresh_lists()
        self.set_message(f"Added {len(chosen)} Steam game(s) to saved list.",
                         "ok")

    def draw_games(self, canvas: Canvas, x: int, y: int, w: int, h: int):
        self.games = openfg_games.load_games()
        usable = w - 2
        left_w = max(32, int(usable * 0.46))
        right_w = usable - left_w - 1
        left_x = 1
        right_x = left_x + left_w + 1

        lx, ly, lw, lh = canvas.box(left_x, y, left_w, h, "SAVED GAMES")
        visible = max(1, lh - 1)
        self.game_visible = visible
        count = len(self.games)
        if count:
            self.game_selected = max(0, min(self.game_selected, count - 1))
            max_scroll = max(0, count - visible)
            self.game_scroll = max(0, min(self.game_scroll, max_scroll))
            if self.game_selected < self.game_scroll:
                self.game_scroll = self.game_selected
            elif self.game_selected >= self.game_scroll + visible:
                self.game_scroll = self.game_selected - visible + 1
        else:
            self.game_scroll = 0
        row = ly
        if not count:
            canvas.put(lx, row,
                       "No saved games yet. Use Add or Steam scan, or pick a "
                       "window in OpenFG Control.", ST.muted)
        for idx in range(self.game_scroll,
                         min(count, self.game_scroll + visible)):
            game = self.games[idx]
            has_profile = openfg_games.has_profile(game["process"])
            info = "profile" if has_profile else ""
            selected = idx == self.game_selected
            action = lambda i=idx: self.select_game(i)
            title = f"{game['process']}" + (
                f" · {game['title']}" if game.get("title") else "")
            self.draw_row(canvas, lx, row, lw, title, info, action,
                          selected=selected, on_focus=action)
            row += 1
        if count > visible:
            canvas.put_right(lx + lw - 1, ly + lh - 1,
                             f"{self.game_scroll + 1}-"
                             f"{min(count, self.game_scroll + visible)}"
                             f"/{count}", ST.dim)

        game = self.selected_game()
        rx, ry, rw, rh = canvas.box(right_x, y, right_w, h, "GAME")
        row = ry
        if game:
            detail = [
                ("Process", game["process"]),
                ("Title", game.get("title", "") or "—"),
                ("Path", truncate_mid(game.get("path", "") or "—", rw - 12)),
                ("Last used", time.strftime(
                    "%Y-%m-%d %H:%M",
                    time.localtime(game.get("last_used", 0)))
                 if game.get("last_used") else "—"),
                ("Profile", "yes" if openfg_games.has_profile(
                    game["process"]) else "no"),
            ]
            for label, value in detail:
                if row >= ry + rh - 3:
                    break
                canvas.put(rx, row, f"{label:<10}", ST.muted)
                canvas.put(rx + 11, row, truncate(value, rw - 11), ST.text)
                row += 1
        else:
            canvas.put(rx, ry, "Select a game to view details.", ST.muted)
        buttons = [
            ("Add game", self.add_game_form),
            ("Remove", self.remove_game),
            ("Profile", self.game_profile),
            ("Steam scan", self.steam_scan),
        ]
        top_row = ry + rh - 2
        cell_w = max(12, rw // 2)
        for idx, (label, action) in enumerate(buttons):
            row_y = top_row + idx // 2
            if row_y >= ry + rh:
                break
            bx = rx + (idx % 2) * cell_w
            self.add_button(canvas, bx, row_y, label, action)

    # ---- themes tab ----

    def use_theme_saved(self):
        self.set_theme_for_saved_config(self.theme_selected)

    def validate_selected_theme(self):
        valid, message = theme_check(self.theme_selected)
        self.set_message(message, "ok" if valid else "error")

    def draw_themes(self, canvas: Canvas, x: int, y: int, w: int, h: int):
        self.themes = list_overlay_themes()
        usable = w - 2
        left_w = max(32, int(usable * 0.46))
        right_w = usable - left_w - 1
        left_x = 1
        right_x = left_x + left_w + 1

        lx, ly, lw, lh = canvas.box(left_x, y, left_w, h, "USER THEMES")
        entries = [("default", "Default (neutral)", None)]
        for tid, name in self.themes:
            entries.append((tid, name, themes_dir() / f"{tid}.toml"))
        visible = max(1, lh - 1)
        self.theme_visible = visible
        count = len(entries)
        names = [e[0] for e in entries]
        if self.theme_selected not in names:
            self.theme_selected = "default"
        sel_idx = names.index(self.theme_selected)
        max_scroll = max(0, count - visible)
        self.theme_scroll = max(0, min(self.theme_scroll, max_scroll))
        if sel_idx < self.theme_scroll:
            self.theme_scroll = sel_idx
        elif sel_idx >= self.theme_scroll + visible:
            self.theme_scroll = sel_idx - visible + 1
        row = ly
        for idx in range(self.theme_scroll,
                         min(count, self.theme_scroll + visible)):
            tid, name, path = entries[idx]
            parsed = parse_theme_file(path) if path else {
                "background": "#000000ff", "text": "#ffffffff",
                "graph": "#ffffffff"}
            if tid != "default" and not parsed:
                parsed_display = {"background": "#000000ff",
                                  "text": "#ffffffff",
                                  "graph": "#ffffffff"}
            else:
                parsed_display = parsed
            bg, fg, gr = theme_colors(parsed_display, C_PANEL)
            selected = idx == sel_idx
            action = lambda t=tid: setattr(self, "theme_selected", t)
            idx_focus = canvas.add_focus(action)
            focused = idx_focus == self.focus
            row_style = (ST.row_focus if focused
                         else ST.row_selected if selected else ST.row)
            canvas.fill(lx, row, lw, 1, row_style)
            marker = "▸ " if focused else ("● " if selected else "  ")
            canvas.put(lx, row, marker, row_style)
            swatch = "██" if UNICODE else "##"
            canvas.put(lx + 2, row, swatch, sgr(fg=bg, bg=fg, bold=True))
            canvas.put(lx + 5, row, truncate(f"{tid}  {name}", lw - 16),
                       row_style)
            if tid != "default" and not parsed:
                canvas.put_right(lx + lw - 1, row, "invalid", ST.red)
            else:
                canvas.put_right(lx + lw - 1, row, "ok", ST.green)
            canvas.add_click(lx, row, lw, 1, action, idx_focus)
            row += 1
        if count > visible:
            canvas.put_right(lx + lw - 1, ly + lh - 1,
                             f"{self.theme_scroll + 1}-"
                             f"{min(count, self.theme_scroll + visible)}"
                             f"/{count}", ST.dim)

        rx, ry, rw, rh = canvas.box(
            right_x, y, right_w, h, "THEME PREVIEW")
        tid = self.theme_selected
        path = None if tid == "default" else themes_dir() / f"{tid}.toml"
        parsed = ({"background": "#000000ff", "text": "#ffffffff",
                   "graph": "#ffffffff"} if tid == "default"
                  else parse_theme_file(path))
        valid = tid == "default" or bool(parsed)
        bg, fg, gr = theme_colors(parsed or {
            "background": "#000000ff", "text": "#ffffffff",
            "graph": "#ffffffff"}, C_PANEL)
        canvas.put(rx, ry, f"Theme: {tid}", ST.text_bold)
        canvas.put_right(rx + rw - 1, ry,
                         "valid" if valid else "invalid (fallback)",
                         ST.green if valid else ST.red)
        row = ry + 2
        if row + 5 < ry + rh:
            sample_bg = sgr(fg=fg, bg=bg)
            sample_box_x, sample_box_y = rx, row
            sample_w = min(rw, 48)
            sample_h = 6
            # sample overlay panel with real theme colors
            canvas.fill(sample_box_x, sample_box_y, sample_w, sample_h,
                        sample_bg)
            if UNICODE:
                canvas.put(sample_box_x, sample_box_y,
                           "╭" + "─" * (sample_w - 2) + "╮", sample_bg)
                for sy in range(1, sample_h - 1):
                    canvas.put(sample_box_x, sample_box_y + sy, "│",
                               sample_bg)
                    canvas.put(sample_box_x + sample_w - 1,
                               sample_box_y + sy, "│", sample_bg)
                canvas.put(sample_box_x, sample_box_y + sample_h - 1,
                           "╰" + "─" * (sample_w - 2) + "╯", sample_bg)
            else:
                canvas.put(sample_box_x, sample_box_y,
                           "+" + "-" * (sample_w - 2) + "+", sample_bg)
                for sy in range(1, sample_h - 1):
                    canvas.put(sample_box_x, sample_box_y + sy, "|",
                               sample_bg)
                    canvas.put(sample_box_x + sample_w - 1,
                               sample_box_y + sy, "|", sample_bg)
                canvas.put(sample_box_x, sample_box_y + sample_h - 1,
                           "+" + "-" * (sample_w - 2) + "+", sample_bg)
            canvas.put(sample_box_x + 2, sample_box_y + 1,
                       "60 real + 60 gen = 120 fps | 2x ffx | running",
                       sample_bg)
            canvas.put(sample_box_x + 2, sample_box_y + 2,
                       "p99 17.5 ms | 1% low 55.4 | VRR active",
                       sample_bg)
            graph_style = sgr(fg=gr, bg=bg)
            graph = "▁▂▃▄▅▆▇█▇▆▅▄▃▂▁▂▄▆█▆▄▂" if UNICODE else "_.-~^~-._"
            canvas.put(sample_box_x + 2, sample_box_y + 4,
                       truncate(graph, sample_w - 4), graph_style)
            row += sample_h + 1
        if row < ry + rh - 3:
            canvas.put(rx, row, "Colors", ST.muted)
            row += 1
            for label, col in (("background", bg), ("text", fg),
                               ("graph", gr)):
                canvas.put(rx, row, f"{label:<11}", ST.muted)
                sw = "██" if UNICODE else "##"
                canvas.put(rx + 12, row, sw, sgr(fg=col, bg=col))
                canvas.put(rx + 16, row,
                           "#%02x%02x%02x" % (col[0], col[1], col[2]),
                           ST.text)
                row += 1
            if not valid and row < ry + rh - 3:
                canvas.put(rx, row, "Invalid theme: the layer will fall "
                           "back to the default palette.", ST.red)
                row += 1
        by = ry + rh - 2
        bx = rx
        width_used, _ = self.add_button(canvas, bx, by, "Use for config",
                                         self.use_theme_saved)
        bx += width_used + 1
        if bx + 10 <= rx + rw:
            self.add_button(canvas, bx, by, "Validate",
                            self.validate_selected_theme)

    # ---- bundle tab ----

    def bundle_toggle(self, key: str):
        self.bundle_options[key] = not self.bundle_options[key]
        self.bundle = None
        self.bundle_path = None

    def collect_bundle(self):
        self.set_message("Collecting local diagnostics bundle...", "info")
        self.render_and_show_once()
        log_override = os.environ.get("OPENFG_LOG")
        layer_log = (Path(log_override) if log_override else
                     state_dir() / "openfg" / "layer.log")
        try:
            self.bundle = openfg_diagnostics.collect_bundle(
                app_version=APP_VERSION,
                config_path=config_path(),
                profiles_dir=profiles_dir(),
                games_path=openfg_games.games_path(),
                status_path=status_path(),
                control_path=control_path(),
                layer_log_path=layer_log,
                benchmark_dir=state_dir() / "openfg" / "benchmark",
                overlay_info=overlay_diagnostic_text(),
                cli_path=find_cli(),
                probe_path=find_probe(),
                **self.bundle_options)
        except Exception as exc:
            self.bundle = None
            self.set_message(f"Cannot collect diagnostics bundle: {exc}",
                             "error")
            return False
        self.bundle_path = None
        self.bundle_scroll = 0
        self.set_message(
            f"Collected {len(self.bundle.files)} files"
            + (f"; missing: {', '.join(self.bundle.missing)}"
               if self.bundle.missing else "") + ".", "ok")
        return True

    def preview_bundle(self):
        if self.collect_bundle():
            self.external_sig = None

    def create_bundle(self):
        if self.bundle is None and not self.collect_bundle():
            return
        support_dir = state_dir() / "openfg" / "support"
        output = openfg_diagnostics.default_bundle_path(support_dir)
        try:
            target = openfg_diagnostics.write_bundle(self.bundle, output)
        except (OSError, ValueError) as exc:
            self.set_message(f"Cannot create support bundle: {exc}", "error")
            return
        self.bundle_path = target
        self.set_message(f"Created local support bundle: {target}", "ok")

    def draw_bundle(self, canvas: Canvas, x: int, y: int, w: int, h: int):
        usable = w - 2
        left_w = max(34, int(usable * 0.44))
        right_w = usable - left_w - 1
        left_x = 1
        right_x = left_x + left_w + 1
        lx, ly, lw, lh = canvas.box(
            left_x, y, left_w, h, "BUNDLE OPTIONS")
        row = ly
        options = [
            ("include_config", "Include config, games and profiles"),
            ("include_logs", "Include recent layer log"),
            ("include_benchmark", "Include latest benchmark summary"),
            ("redact_private", "Redact home paths, user and hostname"),
            ("redact_processes", "Redact game/process names"),
        ]
        for key, label in options:
            if row >= ly + lh - 3:
                break
            enabled = bool(self.bundle_options[key])
            action = lambda k=key: self.bundle_toggle(k)
            idx = canvas.add_focus(action)
            focused = idx == self.focus
            style = ST.row_focus if focused else (
                ST.row_selected if enabled else ST.row)
            canvas.fill(lx, row, lw, 1, style)
            mark = "[x]" if enabled else "[ ]"
            canvas.put(lx, row, "▸ " if focused else "  ", style)
            canvas.put(lx + 2, row, mark,
                       ST.green if enabled and not focused else style)
            canvas.put(lx + 6, row, truncate(label, lw - 6), style)
            canvas.add_click(lx, row, lw, 1, action, idx)
            row += 1
        row += 1
        if row < ly + lh - 2:
            note = ("The bundle is created locally and never uploaded. "
                    "No captures, screenshots, videos, saves or raw CSV "
                    "are included.")
            for line in wrap_text(note, lw)[:ly + lh - 2 - row]:
                canvas.put(lx, row, line, ST.dim)
                row += 1
        bx = lx
        by = ly + lh - 1
        width_used, _ = self.add_button(canvas, bx, by, "Preview",
                                         self.preview_bundle)
        bx += width_used + 1
        self.add_button(canvas, bx, by, "Create bundle", self.create_bundle)

        rx, ry, rw, rh = canvas.box(
            right_x, y, right_w, h, "FILES")
        row = ry
        if self.bundle is None:
            canvas.put(rx, row, "Press Preview to collect the redacted "
                       "diagnostics snapshot.", ST.muted)
            row += 2
            canvas.put(rx, row, f"Output folder:", ST.muted)
            row += 1
            canvas.put(rx, row,
                       truncate_mid(str(state_dir() / "openfg" / "support"),
                                    rw), ST.text)
        else:
            if self.bundle_path:
                canvas.put(rx, row, "Create bundle:", ST.muted)
                row += 1
                canvas.put(rx, row,
                           truncate_mid(str(self.bundle_path), rw), ST.green)
                row += 1
            else:
                canvas.put(rx, row,
                           f"{len(self.bundle.files)} files collected, not "
                           "written yet.", ST.accent)
                row += 1
            if self.bundle.missing:
                canvas.put(rx, row,
                           "missing: " + ", ".join(self.bundle.missing),
                           ST.yellow)
                row += 1
            row += 1
            visible = max(1, ry + rh - row)
            self.bundle_visible = visible
            count = len(self.bundle.files)
            max_scroll = max(0, count - visible)
            self.bundle_scroll = max(0, min(self.bundle_scroll, max_scroll))
            for idx in range(self.bundle_scroll,
                             min(count, self.bundle_scroll + visible)):
                entry = self.bundle.files[idx]
                if row >= ry + rh:
                    break
                canvas.put(rx, row, "  " + truncate(entry.name, rw - 12),
                           ST.text)
                canvas.put_right(rx + rw - 1, row,
                                 f"{entry.size} B", ST.dim)
                row += 1
            if count > visible:
                canvas.put_right(rx + rw - 1, ry + rh - 1,
                                 f"{self.bundle_scroll + 1}-"
                                 f"{min(count, self.bundle_scroll + visible)}"
                                 f"/{count}", ST.dim)

    # ---- popup / modal machinery ----

    def _base_canvas(self):
        canvas = self.render()
        canvas.clicks.clear()
        canvas.focus.clear()
        return canvas

    def render_and_show_once(self):
        canvas = self.render()
        self.term.show(canvas)

    def _popup_box(self, canvas, title, width, height, base_style=None,
                   border=None):
        base_style = base_style or ST.popup
        border = border or ST.popup_border
        width = max(8, min(width, max(8, canvas.w - 2)))
        height = max(4, min(height, max(4, canvas.h - 2)))
        x = max(0, (canvas.w - width) // 2)
        y = max(0, (canvas.h - height) // 2)
        canvas.fill(x, y, width, height, base_style)
        ix, iy, iw, ih = canvas.box(
            x, y, width, height, title, style=base_style, border=border,
            title_style=ST.popup_title)
        return x, y, width, height, ix, iy, iw, ih

    def _popup_button(self, canvas, x, y, label, action, default=False):
        text = f" {label} "
        style = ST.button_on if default else ST.button
        canvas.put(x, y, text, style)
        canvas.add_click(x, y, text_width(text), 1, action)
        return text_width(text)

    def run_input(self, title: str, prompt: str, current: str = "",
                  hint: str = "", validator=None):
        text = str(current)
        cursor = len(text)
        select_all = bool(text)
        error = ""
        while True:
            canvas = self._base_canvas()
            hint_lines = wrap_text(hint.strip(), 62) if hint.strip() else []
            error_lines = wrap_text(error, 62) if error else []
            width = min(max(44, max(text_width(prompt), text_width(hint)) + 8),
                        canvas.w - 4)
            height = 9 + len(hint_lines) + len(error_lines)
            x, y, w, h, ix, iy, iw, ih = self._popup_box(
                canvas, title, width, height)
            canvas.put(ix, iy, prompt, ST.popup_bold)
            input_y = iy + 2
            input_x = ix
            input_w = iw
            canvas.fill(input_x, input_y, input_w, 1, ST.input)
            visible_text = text
            while text_width(visible_text) > input_w - 1:
                visible_text = visible_text[1:]
            # Keep cursor in view: show a window around the cursor when needed
            if text_width(text[:cursor]) >= input_w - 1:
                start = 0
                while start < cursor and text_width(
                        text[start:cursor]) > input_w - 2:
                    start += 1
                visible_text = text[start:]
                cursor_col = text_width(text[start:cursor])
            else:
                cursor_col = text_width(text[:cursor])
            canvas.put(input_x, input_y, truncate(visible_text, input_w),
                       ST.input_sel if select_all else ST.input)
            canvas.cursor = (input_x + min(cursor_col, input_w - 1),
                             input_y)
            row_y = input_y + 2
            for line in hint_lines:
                if row_y < iy + ih:
                    canvas.put(ix, row_y, line, ST.popup_muted)
                    row_y += 1
            if error_lines:
                if row_y < iy + ih:
                    canvas.put(ix, row_y, truncate(error_lines[0], iw),
                               ST.popup_error)
                    row_y += 1
            # buttons
            btn_y = iy + ih - 1
            ok_box = {}

            def accept():
                ok_box["result"] = True

            def cancel():
                ok_box["result"] = False

            total_w = (text_width(" OK ") + 1 + text_width(" Cancel "))
            bx = ix + iw - total_w
            self._popup_button(canvas, bx, btn_y, "OK", accept, default=True)
            self._popup_button(canvas, bx + text_width(" OK ") + 1, btn_y,
                               "Cancel", cancel)
            self.term.show(canvas)
            event = self.reader.read_event()
            if event == ("eof",) or event == ("key", "ctrl_c"):
                return None
            if event[0] == "mouse":
                _tag, button, mx, my, press = event
                if not press:
                    continue
                base_button = button & ~28
                if base_button in (64, 65):
                    continue
                action, _fi = canvas.hit(mx, my)
                if action:
                    action()
                    if "result" in ok_box:
                        if ok_box["result"]:
                            result = self._submit_input(text, validator, error)
                            if isinstance(result, tuple):
                                error = result[1]
                                continue
                            return result
                        return None
            elif event[0] == "key":
                key = event[1]
                if key == "esc":
                    return None
                if key == "enter":
                    result = self._submit_input(text, validator, error)
                    if isinstance(result, tuple):
                        error = result[1]
                        continue
                    return result
                if key == "backspace":
                    if select_all:
                        text = ""
                        cursor = 0
                        select_all = False
                    elif cursor > 0:
                        text = text[:cursor - 1] + text[cursor:]
                        cursor -= 1
                elif key == "delete":
                    if select_all:
                        text = ""
                        cursor = 0
                        select_all = False
                    elif cursor < len(text):
                        text = text[:cursor] + text[cursor + 1:]
                elif key == "left":
                    select_all = False
                    cursor = max(0, cursor - 1)
                elif key == "right":
                    select_all = False
                    cursor = min(len(text), cursor + 1)
                elif key == "home":
                    select_all = False
                    cursor = 0
                elif key == "end":
                    select_all = False
                    cursor = len(text)
                elif key == "ctrl_u":
                    text = ""
                    cursor = 0
                    select_all = False
                elif key == "ctrl_w":
                    select_all = False
                    while cursor > 0 and text[cursor - 1] == " ":
                        cursor -= 1
                    while cursor > 0 and text[cursor - 1] != " ":
                        cursor -= 1
                    text = text[:cursor] + text[cursor:]
                elif key == "tab":
                    pass
            elif event[0] == "char":
                ch = event[1]
                if ch >= " ":
                    if select_all:
                        text = ""
                        cursor = 0
                        select_all = False
                    text = text[:cursor] + ch + text[cursor:]
                    cursor += 1

    def _submit_input(self, text, validator, error):
        if validator is not None:
            ok, message = validator(text)
            if not ok:
                return (None, message or "Invalid value.")
        return text

    def run_choice(self, title: str, options, current=None, hint: str = ""):
        """options: list of (value, label) or (value, label, description)."""
        if not options:
            return None
        idx = 0
        if current is not None:
            for i, opt in enumerate(options):
                if str(opt[0]) == str(current):
                    idx = i
                    break
        scroll = 0
        while True:
            canvas = self._base_canvas()
            max_label = max(text_width(str(o[1])) for o in options)
            width = min(max(40, max_label + 10,
                            text_width(hint) + 8), canvas.w - 4)
            visible = min(len(options), max(4, canvas.h - 12))
            height = min(canvas.h - 4, visible + 7 + (1 if hint else 0))
            x, y, w, h, ix, iy, iw, ih = self._popup_box(canvas, title, width,
                                                         height)
            if idx < scroll:
                scroll = idx
            elif idx >= scroll + visible:
                scroll = idx - visible + 1
            scroll = max(0, min(scroll, max(0, len(options) - visible)))
            chosen = {"value": None, "done": False}

            def choose(value):
                chosen["value"] = value
                chosen["done"] = True

            list_y = iy
            for i in range(scroll, min(len(options), scroll + visible)):
                opt = options[i]
                label = str(opt[1])
                selected = i == idx
                action = lambda v=opt[0]: choose(v)
                style = ST.item_sel if selected else ST.item
                canvas.fill(ix, list_y, iw, 1, style)
                marker = "▸ " if i == idx else "  "
                canvas.put(ix, list_y, marker + truncate(label, iw - 2),
                           style)
                canvas.add_click(ix, list_y, iw, 1, action)
                list_y += 1
            # description of the highlighted item/hint
            desc = ""
            if len(options[idx]) >= 3 and options[idx][2]:
                desc = str(options[idx][2])
            if not desc and hint:
                desc = hint
            if desc:
                for line in wrap_text(desc.strip(), iw)[:1]:
                    canvas.put(ix, iy + ih - 2, truncate(line, iw),
                               ST.popup_muted)
            # cancel button
            def cancel():
                choose(None)

            total_w = text_width(" Select ") + 1 + text_width(" Cancel ")
            bx = ix + iw - total_w
            by = iy + ih - 1
            self._popup_button(canvas, bx, by, "Select",
                               lambda: choose(options[idx][0]), default=True)
            self._popup_button(canvas, bx + text_width(" Select ") + 1, by,
                               "Cancel", cancel)
            self.term.show(canvas)
            event = self.reader.read_event()
            if event == ("eof",):
                return None
            if event[0] == "mouse":
                _tag, button, mx, my, press = event
                if not press:
                    continue
                if button == 64:
                    idx = max(0, idx - 1)
                    continue
                if button == 65:
                    idx = min(len(options) - 1, idx + 1)
                    continue
                action, _fi = canvas.hit(mx, my)
                if action:
                    action()
                    if chosen["done"]:
                        return chosen["value"]
            elif event[0] == "key":
                key = event[1]
                if key in ("esc", "ctrl_c"):
                    return None
                if key == "up":
                    idx = (idx - 1) % len(options)
                elif key == "down":
                    idx = (idx + 1) % len(options)
                elif key == "pgup":
                    idx = max(0, idx - visible)
                elif key == "pgdn":
                    idx = min(len(options) - 1, idx + visible)
                elif key == "enter":
                    return options[idx][0]

    def run_multiselect(self, title: str, options, selected,
                        hint: str = ""):
        selected_set = {str(v) for v in selected}
        idx = 0
        scroll = 0
        while True:
            canvas = self._base_canvas()
            max_label = max(text_width(str(o[1])) for o in options) if options else 10
            width = min(max(46, max_label + 12,
                            text_width(hint) + 8), canvas.w - 4)
            visible = min(max(1, len(options)), max(4, canvas.h - 12))
            height = min(canvas.h - 4, visible + 8)
            x, y, w, h, ix, iy, iw, ih = self._popup_box(canvas, title, width,
                                                         height)
            if idx < scroll:
                scroll = idx
            elif idx >= scroll + visible:
                scroll = idx - visible + 1
            scroll = max(0, min(scroll, max(0, len(options) - visible)))
            result = {}

            def toggle(value):
                key = str(value)
                if key in selected_set:
                    selected_set.remove(key)
                else:
                    selected_set.add(key)

            def chosen_list():
                return [str(value) for value in [o[0] for o in options]
                        if str(value) in selected_set]

            def accept():
                result["ok"] = True

            def cancel():
                result["cancel"] = True

            list_y = iy
            for i in range(scroll, min(len(options), scroll + visible)):
                value, label = options[i][0], options[i][1]
                checked = str(value) in selected_set
                focused = i == idx
                style = ST.item_sel if focused else ST.item
                canvas.fill(ix, list_y, iw, 1, style)
                mark = "[x]" if checked else "[ ]"
                canvas.put(ix, list_y, ("▸ " if focused else "  ") + mark +
                           " " + truncate(str(label), iw - 7), style)
                canvas.add_click(
                    ix, list_y, iw, 1, lambda v=value: toggle(v))
                list_y += 1
            if hint:
                for line in wrap_text(hint.strip(), iw)[:1]:
                    canvas.put(ix, iy + ih - 2, truncate(line, iw),
                               ST.popup_muted)
            total_w = (text_width(" OK ") + 1 + text_width(" Cancel "))
            bx = ix + iw - total_w
            by = iy + ih - 1
            self._popup_button(canvas, bx, by, "OK", accept, default=True)
            self._popup_button(canvas, bx + text_width(" OK ") + 1, by,
                               "Cancel", cancel)
            self.term.show(canvas)
            event = self.reader.read_event()
            if event == ("eof",):
                return None
            if event[0] == "mouse":
                _tag, button, mx, my, press = event
                if not press:
                    continue
                base_button = button & ~28
                if base_button == 64:
                    idx = max(0, idx - 1)
                    continue
                if base_button == 65:
                    idx = min(len(options) - 1, idx + 1)
                    continue
                action, _fi = canvas.hit(mx, my)
                if action:
                    action()
                    if result.get("cancel"):
                        return None
                    if result.get("ok"):
                        return chosen_list()
            elif event[0] == "key":
                key = event[1]
                if key in ("esc", "ctrl_c"):
                    return None
                if key == "up":
                    idx = (idx - 1) % len(options) if options else 0
                elif key == "down":
                    idx = (idx + 1) % len(options) if options else 0
                elif key == "space":
                    if options:
                        toggle(options[idx][0])
                elif key == "enter":
                    return chosen_list()
            elif event[0] == "char":
                if event[1] == " " and options:
                    toggle(options[idx][0])

    def run_confirm(self, title: str, message: str, default: bool = True):
        while True:
            canvas = self._base_canvas()
            lines = wrap_text(message, min(64, canvas.w - 16))
            width = min(max(44, max(text_width(l) for l in lines) + 10),
                        canvas.w - 4)
            height = len(lines) + 7
            x, y, w, h, ix, iy, iw, ih = self._popup_box(
                canvas, title, width, height)
            row = iy
            for line in lines:
                canvas.put(ix, row, truncate(line, iw), ST.popup_text)
                row += 1
            result = {"value": None}
            by = iy + ih - 1
            total_w = (text_width(" Yes ") + 1 + text_width(" No "))
            bx = ix + iw - total_w
            self._popup_button(canvas, bx, by, "Yes",
                               lambda: result.update(value=True),
                               default=default)
            self._popup_button(canvas, bx + text_width(" Yes ") + 1, by,
                               "No", lambda: result.update(value=False),
                               default=not default)
            self.term.show(canvas)
            event = self.reader.read_event()
            if event == ("eof",):
                return None
            if event[0] == "mouse":
                _tag, button, mx, my, press = event
                if not press:
                    continue
                action, _fi = canvas.hit(mx, my)
                if action:
                    action()
                    if result["value"] is not None:
                        return result["value"]
            elif event[0] == "key":
                key = event[1]
                if key in ("esc", "ctrl_c"):
                    return False
                if key == "enter":
                    return default
            elif event[0] == "char":
                ch = event[1].lower()
                if ch == "y":
                    return True
                if ch == "n":
                    return False

    def run_form(self, title: str, fields, hint: str = ""):
        """fields: list of (key, label, initial, field_hint)."""
        values = {key: str(initial) for key, _label, initial, _h in fields}
        cursors = {key: len(values[key]) for key, *_ in fields}
        active = 0
        error = ""
        while True:
            canvas = self._base_canvas()
            width = min(max(52, max(text_width(f[1]) + 8 for f in fields) + 12),
                        canvas.w - 4)
            hint_lines = wrap_text(hint.strip(), width - 8) if hint.strip() else []
            height = len(fields) * 2 + 6 + len(hint_lines) + (1 if error else 0)
            x, y, w, h, ix, iy, iw, ih = self._popup_box(
                canvas, title, width, height)
            row = iy
            for i, (key, label, _initial, field_hint) in enumerate(fields):
                focused = i == active
                style = ST.popup_bold if focused else ST.popup_muted
                canvas.put(ix, row, ("▸ " if focused else "  ") + label,
                           style)
                row += 1
                canvas.fill(ix + 2, row, iw - 2, 1,
                            ST.input if focused else ST.input_dim)
                text = values[key]
                canvas.put(ix + 2, row, truncate(text, iw - 3), ST.input)
                if focused:
                    col = ix + 2 + min(text_width(text[:cursors[key]]),
                                       max(0, iw - 4))
                    canvas.cursor = (col, row)
                if focused and field_hint:
                    # small hint next to the field if room
                    canvas.put(ix + 2, row, truncate(text, iw - 3), ST.input)
                row += 1
            if hint_lines:
                for line in hint_lines:
                    canvas.put(ix, row, truncate(line, iw),
                               ST.popup_muted)
                    row += 1
            if error:
                canvas.put(ix, row, truncate(error, iw), ST.popup_error)
                row += 1
            result = {"value": None}

            def submit():
                result["value"] = dict(values)

            def cancel():
                result["value"] = None
                result["cancelled"] = True

            total_w = text_width(" OK ") + 1 + text_width(" Cancel ")
            bx = ix + iw - total_w
            by = iy + ih - 1
            self._popup_button(canvas, bx, by, "OK", submit, default=True)
            self._popup_button(canvas, bx + text_width(" OK ") + 1, by,
                               "Cancel", cancel)
            self.term.show(canvas)
            event = self.reader.read_event()
            if event == ("eof",):
                return None
            if event[0] == "mouse":
                _tag, button, mx, my, press = event
                if not press:
                    continue
                action, _fi = canvas.hit(mx, my)
                if action:
                    action()
                    if "cancelled" in result:
                        return None
                    if result["value"] is not None:
                        return result["value"]
                    continue
                # click a field row to focus it
                for i in range(len(fields)):
                    row_y = iy + i * 2 + 1
                    if my == row_y and ix <= mx < ix + iw:
                        active = i
                        break
            elif event[0] == "key":
                key = event[1]
                if key in ("esc", "ctrl_c"):
                    return None
                if key == "enter":
                    return dict(values)
                if key == "tab":
                    active = (active + 1) % len(fields)
                elif key == "shift_tab":
                    active = (active - 1) % len(fields)
                elif key == "up":
                    active = (active - 1) % len(fields)
                elif key == "down":
                    active = (active + 1) % len(fields)
                elif key == "backspace":
                    text = values[fields[active][0]]
                    cur = cursors[fields[active][0]]
                    if cur > 0:
                        values[fields[active][0]] = text[:cur - 1] + text[cur:]
                        cursors[fields[active][0]] = cur - 1
                elif key == "delete":
                    text = values[fields[active][0]]
                    cur = cursors[fields[active][0]]
                    if cur < len(text):
                        values[fields[active][0]] = text[:cur] + text[cur + 1:]
                elif key == "left":
                    cursors[fields[active][0]] = max(
                        0, cursors[fields[active][0]] - 1)
                elif key == "right":
                    text = values[fields[active][0]]
                    cursors[fields[active][0]] = min(
                        len(text), cursors[fields[active][0]] + 1)
                elif key == "home":
                    cursors[fields[active][0]] = 0
                elif key == "end":
                    cursors[fields[active][0]] = len(
                        values[fields[active][0]])
                elif key == "ctrl_u":
                    values[fields[active][0]] = ""
                    cursors[fields[active][0]] = 0
            elif event[0] == "char":
                ch = event[1]
                if ch >= " ":
                    key = fields[active][0]
                    text = values[key]
                    cur = cursors[key]
                    values[key] = text[:cur] + ch + text[cur:]
                    cursors[key] = cur + 1

    def run_help(self):
        lines = [
            "OpenFG CLI UI — full-screen terminal control panel",
            "",
            "Mouse: click tabs, buttons, rows, toggle chips and popup buttons;",
            "       wheel scrolls lists and popups.",
            "",
            "Keyboard:",
            "  Tab / Left/Right      switch tabs",
            "  1..8                  jump to Dashboard, Live, Config, Overlay,",
            "                        Profiles, Games, Themes, Bundle",
            "  Up/Down               move between buttons/rows",
            "  Enter / Space         activate focused button or row",
            "  PgUp/PgDn             scroll lists",
            "  g or 9                switch to OpenFG Control (GUI)",
            "  ?                     this help",
            "  q / Ctrl+C            quit",
            "",
            "The logo is the wordmark with FG inverted; all settings edit the",
            "same conf.toml/profiles/games/live control files as the GUI.",
        ]
        canvas = self._base_canvas()
        width = min(74, canvas.w - 4)
        height = min(len(lines) + 4, canvas.h - 2)
        x, y, w, h, ix, iy, iw, ih = self._popup_box(
            canvas, "Help", width, height)
        row = iy
        for line in lines[:ih - 2]:
            canvas.put(ix, row, truncate(line, iw),
                       ST.popup_bold if line.startswith("Keyboard") or
                       line.startswith("Mouse") else ST.popup_text)
            row += 1
        result = {"closed": True}
        bx = ix + iw - text_width(" Close ")
        self._popup_button(canvas, bx, iy + ih - 1, "Close",
                           lambda: result.update(closed=True), default=True)
        self.term.show(canvas)
        while True:
            event = self.reader.read_event()
            if event == ("eof",):
                return
            if event[0] in ("key", "mouse"):
                if event[0] == "mouse":
                    _t, button, mx, my, press = event
                    if not press:
                        continue
                    action, _fi = canvas.hit(mx, my)
                    if action:
                        return
                elif event[1] in ("esc", "enter", "q", "space", "ctrl_c"):
                    return

    def switch_to_gui(self):
        if launch_gui():
            self.set_message("Opening OpenFG Control (GUI)...", "ok")
            self.running = False
            return
        self.set_message(
            "Cannot launch openfg-gui; install the GUI helpers "
            "(scripts/install-local.sh).", "error")

    # ---- event handling ----

    def move_focus(self, delta: int):
        if not self.focus_items:
            return
        self.focus = (self.focus + delta) % len(self.focus_items)
        _action, on_focus = self.focus_items[self.focus]
        if on_focus is not None:
            on_focus()

    def activate_focus(self):
        if not self.focus_items:
            return
        action, _on_focus = self.focus_items[self.focus]
        action()

    def handle_key(self, key: str):
        if key == "ctrl_c":
            self.running = False
            return
        if key in ("up", "down"):
            self.move_focus(-1 if key == "up" else 1)
        elif key in ("tab", "right"):
            idx = [t[0] for t in TABS].index(self.tab)
            self.switch_tab(TABS[(idx + 1) % len(TABS)][0])
        elif key in ("shift_tab", "left"):
            idx = [t[0] for t in TABS].index(self.tab)
            self.switch_tab(TABS[(idx - 1) % len(TABS)][0])
        elif key in ("enter", "space"):
            self.activate_focus()
        elif key in ("pgup", "pgdn"):
            self.on_scroll(-6 if key == "pgup" else 6)
        elif key in ("home", "end"):
            if key == "home" and self.tab != "config":
                self.on_scroll(-999)
            elif key == "end" and self.tab != "config":
                self.on_scroll(999)
        elif key == "esc":
            pass
        elif key == "q":
            self.running = False
        elif key == "g":
            self.switch_to_gui()
        elif key == "?":
            self.run_help()
        elif len(key) == 1 and key in "12345678":
            self.switch_tab(TABS[int(key) - 1][0])
        elif len(key) == 1 and key == "9":
            self.switch_to_gui()
        elif key in ("f1", "f2", "f3", "f4", "f5"):
            pass

    def handle_char(self, ch: str):
        if ch == " ":
            self.activate_focus()
        elif ch == "q":
            self.running = False
        elif ch == "g":
            self.switch_to_gui()
        elif ch == "?":
            self.run_help()
        elif ch in "12345678":
            self.switch_tab(TABS[int(ch) - 1][0])
        elif ch == "9":
            self.switch_to_gui()
        elif ch in ("J",):
            self.on_scroll(1)
        elif ch in ("K",):
            self.on_scroll(-1)

    def handle_event(self, event):
        kind = event[0]
        if kind in ("none", "timeout"):
            return False
        if kind == "eof":
            self.running = False
            return False
        if kind == "key":
            self.handle_key(event[1])
            return True
        if kind == "char":
            self.handle_char(event[1])
            return True
        if kind == "mouse":
            _tag, button, mx, my, press = event
            base_button = button & ~28
            if not press:
                return False
            if base_button in (64, 65):
                self.on_scroll(-1 if base_button == 64 else 1)
                return True
            if base_button == 0:
                action, focus_idx = canvas_hit(self.click_regions, mx, my)
                if action:
                    if focus_idx is not None:
                        self.focus = focus_idx
                    action()
                    return True
        return False

    def run(self):
        self.external_sig = self.external_signature()
        dirty = True
        last_message = self.message
        while self.running:
            if self.term.resized:
                self.term.resized = False
                dirty = True
            if dirty:
                canvas = self.render()
                self.term.show(canvas)
                dirty = False
                self.external_sig = self.external_signature()
            timeout = 0.4
            event = self.reader.read_event(timeout=timeout)
            if event[0] == "timeout":
                sig = self.external_signature()
                if sig != self.external_sig:
                    self.external_sig = sig
                    dirty = True
                if (self.message and
                        time.time() - self.message_time > 10):
                    self.message = ""
                    dirty = True
                continue
            if event[0] in ("none",):
                continue
            changed = self.handle_event(event)
            if changed or self.running:
                dirty = True
        return 0


def canvas_hit(regions, x, y):
    for cx, cy, cw, ch, action, focus_index in reversed(regions):
        if cx <= x < cx + cw and cy <= y < cy + ch:
            return action, focus_index
    return None, None


USAGE = """usage: openfg-cli ui [--plain] [--no-clear]

OpenFG full-screen terminal UI (btop-inspired) with mouse-clickable tabs,
buttons and rows. Use --plain for the simple line menu.
"""


def main(argv=None) -> int:
    args = list(sys.argv[1:] if argv is None else argv)
    for arg in args:
        if arg in ("-h", "--help"):
            print(USAGE, end="")
            return 0
        if arg == "--version":
            print(f"openfg-cli-ui {APP_VERSION}")
            return 0
        if arg in ("--plain", "--no-clear"):
            continue
        print(f"error: unknown option '{arg}'", file=sys.stderr)
        return 2
    setup_environment()
    try:
        with Terminal() as term:
            app = TuiApp(term)
            return app.run()
    except KeyboardInterrupt:
        return 130


if __name__ == "__main__":
    sys.exit(main())
