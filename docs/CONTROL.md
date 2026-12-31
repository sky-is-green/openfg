# Control panel, CLI, OSD and live control

OpenFG ships a Qt control panel, a terminal UI/CLI, a translucent live OSD, a status tray, saved-game profiles and local support bundles. The layer reads persistent settings from `conf.toml` and process-specific live overrides from the control file described below.

`openfg-gui` edits the same file. Settings are grouped into pages selected
from the left sidebar: **Home** (enable frame generation, Games quick-attach
list and presets), **Frame generation** (GPU, generator including installed
generator plugins, multiplier, fill, activation gate and video profile),
**Upscaler** (companion scaler EASU/RCAS baseline, opt-in neural upscaling,
external frameworks and launch/check controls), **Overlay**, **Hotkeys & OSD**,
**Diagnostics** and **Plugins**. Home includes prominent **Pick game window…**
and **Upscale window…** buttons; the latter starts the separate companion
scaler using the current Upscaler settings. The controls run as a single
instance: reopening `openfg-gui`, the tray's **Open Control Panel**, or the
OSD's panel/pick buttons brings up the existing window instead of starting
another OpenFG process.

For UI work, `scripts/install-local.sh --dev` (or `scripts/install-gui.sh --dev`)
symlinks the installed GUI helpers to the repo copies; edits appear on the next
launch without reinstalling.

### Terminal UI (CLI)

`openfg-cli ui` (or the installed `openfg-cli-ui`) opens a btop-inspired
full-screen terminal UI in a clean black-and-white palette (white/gray on
black, with reverse-video emphasis for selection, focus and state; user theme
swatches/previews keep their actual colors). It has the OpenFG wordmark logo
(inverted `FG`), border panels, live gauges, and mouse-clickable tabs, toggle
chips, buttons, rows and popup editors (wheel scrolls lists; keyboard `Tab`/
arrows/`Enter`/`?`/`q` also work). The layout is responsive: below 80 columns
or 22 rows it switches to compact single-panel views (down to tiny ~40×12
terminals) instead of requiring a minimum window size. It controls the same
files and live channel as the GUI:

- **Dashboard**: active-game panel with state/FPS/VRR/gate/benchmark readouts,
  clickable quick controls (overlay, pause, benchmark, attach/detach, reset,
  multiplier, fill/target/cap), benchmark percentile bars, and config/library
  summary. Quick controls persist to `conf.toml` even with no active game and
  apply live when a game is running (pause/attach are runtime-only),
- **Live**: clickable runtime rows and live overlay layout, apply/reset layout,
- **Config**: sectioned editor (frame generation, overlay, gate/pacing/
  telemetry, video, hotkeys) with popup inputs/choice/multi-select editors,
  validation through `openfg-cli validate`, Save/Validate/Reload,
- **Overlay**: live layout plus saved overlay and clickable theme swatches with
  **Use theme** / **Validate**,
- **Profiles**: create/edit (opens profile in Config), templates, validate,
  export/import (`.openfg-profile.json` or raw TOML), delete,
- **Games**: saved-game list, add form, remove, per-game profile setup, and
  read-only Steam scan checklist with anti-cheat confirmation,
- **Themes**: color-swatch theme list and live preview panel with sample
  overlay/graph colors and validation,
- **Bundle**: clickable support-bundle options plus preview/create local ZIP.

The control panel footer has **Switch to CLI**: it opens the terminal UI in
Konsole/Alacritty/Kitty/Foot/GNOME Terminal/Xterm (or `$OPENFG_TERMINAL`) and
hides the control panel. Pick **Switch to OpenFG Control (GUI)** in the CLI
menu (or the header `⇄ GUI` button / `g` key) to show the existing control panel
again. `openfg-cli ui --plain` gives the simpler line-oriented menu for piped
use or terminals without mouse/full-screen support; `--no-clear` is available
for the line menu.

### Games, click-to-attach and profiles

The layer is loaded as an implicit Vulkan layer and prepared in standby, so a
running Vulkan application can be attached without restarting it. In the
control panel's **Games** section:

1. Click **Pick game window…** and click the game window (Esc or right-click
   cancels). On KDE Wayland the picker uses KWin's window selection; other
   desktops fall back to a list of running Vulkan processes that have the layer
   loaded. Frame generation does not send keyboard or mouse input to the game.
2. If the selected process is a Vulkan application with the layer loaded, its
   frame generation starts live and the game is added to the saved list
   automatically (no manual `.exe` entry needed). Windows without the Vulkan
   layer are rejected immediately with an explanation; for example VLC 3 uses
   an OpenGL output and is not visible to the Vulkan layer.
3. **Stop frame generation** detaches live: the generator resets, the status
   file is removed, and the game continues with its native presentation.
4. Double-click a saved game to attach a running instance again. Right-click a
   saved entry to set up or edit its game/video profile, attach it, remove it
   from the list, or delete its profile.
5. Vulkan video players (mpv with `--vo=gpu-next --gpu-api=vulkan`, VLC with a
   Vulkan output, etc.) are detected automatically and use the **Video**
   profile defaults (4x, scene-cut guard). Picking/attaching one works the same
   way as a game; use **Set up video profile…** to customize it.

**Scan Steam library…** in the Games section offers optional read-only
Steam/Proton discovery: it reads Steam's `libraryfolders.vdf` and
`appmanifest_*.acf` files (default Steam folders, or `OPENFG_STEAM_DIRS`),
finds likely main `.exe` files in installed folders, and shows a checklist of
games to add to the saved list. Nothing is added until you select entries and
confirm; the scan never launches a game, sends input or edits Steam/game
files. Games with common anti-cheat files are flagged and need an explicit
anti-cheat warning confirmation — online/anti-cheat games should stay disabled
or always use `DISABLE_OPENFG=1`.

The saved list lives in `$XDG_CONFIG_HOME/openfg/games.json` (default
`~/.config/openfg/games.json`) and stores only the process name, window title,
path and last-used time; it contains no captures or game data. The master
switch **Auto-start configured games and profiles** maps to `enabled`: saved
games, detected video players and per-game profiles start automatically when
enabled, while live window attach works even when it is off. Per-game profiles
created from a saved game do not modify the base config.

The per-game profile editor includes a **Template** selector (Efficiency 2×,
Quality 4×, Performance 2×, Refresh fill 4×, Video 4×) and the full overlay
layout/theme fields, so each game can have its own overlay items, single-line
mode and user theme. Profiles can be exported as a small
`.openfg-profile.json` file from the profile editor, the saved-game context
menu or the **Profiles** dialog; **Profiles → Import…** imports a shared
profile (or a raw profile `.toml`), validates it, adds the game to the saved
list and asks before replacing an existing profile. Exported files contain
only the profile settings, not captures or logs.

The old manual application filter (`[processes] include/exclude`) was removed;
legacy config files containing it still load, the keys are ignored, and the
next control-panel save drops the section. A launch option that explicitly
sets `OPENFG_ENABLE` or `OPENFG_CONFIG` still forces activation for that
process.

`openfg-tray` is a small status indicator. It reads
`$XDG_STATE_HOME/openfg/status.json` (default
`~/.local/state/openfg/status.json`; the layer and host helpers share this
state directory because `XDG_RUNTIME_DIR` is private inside Proton containers)
and shows green while generating, amber while paused, blue while idle above
the gate, and gray when no game is active. Start it from the application menu
or run `openfg-tray`; the tray menu can enable **Start at login**, toggle the
live overlay/pause state, toggle benchmark recording, stop frame generation
(detach live), pick a game window, and open the live OSD.

![OpenFG Control](assets/openfg-control.png)

Presets:

- **Efficiency - 2x** — 2x only below the automatic refresh ÷ multiplier threshold; capped source, FFX. Turns the activation gate on with **Max presented FPS: Auto**.
- **Always 2x** — 2x on every real frame, full-resolution FFX. Turns the activation gate off (no threshold; the presented rate can exceed the display).
- **Always 2x · Fast** — 2x on every real frame, half-resolution flow, ~50% cheaper at 1440p.
- **Video · 4x** — 4x for detected Vulkan video players, with the cut guard.
- **Refresh fill · 4x** — fractional fill to the detected display refresh
  (average 1×–4× as the source rate allows), adaptive gate at the refresh.

The **Activation gate** section has an on/off checkbox. Turning it off hides
the gate controls and sets `target_fps = 0` and `max_presented_fps = 0` (always
generate on every real frame). Turning it on restores the last values, or
defaults to **Max presented FPS: Auto** if there are none.

### In-game overlay layout

The **In-game overlay** section customizes the diagnostic bar RivaTuner-style:

- **Position**: nine anchors (top/middle/bottom × left/center/right), with an
  automatic or explicit pixel **margin**.
- **Opacity**: 0–100% applied to both the box and text through alpha blending,
  so the game remains visible behind the bar.
- **Size**: `Auto` (frame-height based) or `1x`–`4x` bitmap scale.
- **Font**: built-in `pixel` (5×7) or `compact` (3×5 uppercase) bitmap fonts.
- **Detail**: `compact`, `normal` or `detailed` wording for every item.
- **Items**: pick any number of lines from `fps` (summary), `real_fps`,
  `gen_fps`, `frametime`, `p50`, `p95`, `p99`, `jitter`, `ratio`, `low1`,
  `low01`, `mode`, `state`, `fill`, `gate`, `overhead` and `graph`. Without
  `graph` each selected item prints on its own line, so fewer items make a
  smaller bar. `graph` draws a recent frame-time line graph; `p50`/`p95`/`p99`,
  `jitter`, `ratio`, `low1` and `low01` show rolling telemetry with the same
  definitions as benchmark mode.
- **Live preview**: the overlay section and per-game profile editor paint a
  mock game frame that updates immediately for position, margin, opacity, size,
  font, detail, selected items, single-line mode, theme colors and the graph
  line.
- **Single-line compact bar**: join the selected text items on one line with
  `|` separators. The **Compact one-line preset** button sets single-line,
  compact detail/font, 2x size and a compact FPS/frametime/overhead/1% low/p99
  selection in one click.
- **Themes**: OpenFG ships only a neutral default palette; add your own
  `~/.config/openfg/themes/<name>.toml` with `background`, `text` and `graph`
  colors and pick it in the **Theme** list. See
  [THEMING.md](THEMING.md) for the full authoring guide, examples
  and troubleshooting (and [OVERLAY.md](OVERLAY.md) for layout).

**Apply layout to active game** writes the settings (including theme and
single-line layout) to the live control file, so position, opacity, size,
font, detail, theme, items and the overlay toggle update without restarting
the game. **Save** persists them under `[overlay]` in `conf.toml` for future
launches; new profiles copy the base layout, while existing profiles keep
their own `[overlay]` settings. If the application's present queue family has
no graphics support, the overlay is skipped safely instead of attempting an
unsupported render pass.

![OpenFG overlay customization](assets/openfg-overlay.png)

Nothing is written until **Save**. Config changes apply to applications started
afterwards. Use the live OSD and runtime control below to change the overlay,
pause, multiplier, fill target, start-below gate and presented cap without
restarting a game.

## Live OSD and global hotkeys

`openfg-osd` is a small translucent always-on-top Qt helper window, separate
from the Vulkan layer. It never sends input to the game; it only writes the
runtime control file that the layer reads live. Open it from the tray, with
the OSD hotkey, the control panel's **Open live OSD** button, or directly:

```sh
openfg-osd
```

For the active game it can, without restarting:

- toggle the in-game FPS overlay (`overlay`),
- pause/resume frame generation (`paused`),
- pick 2x, 3x or 4x directly (`multiplier`),
- set the fill target (`fill_fps`), manual start-below source rate
  (`target_fps`) and max presented cap (`max_presented_fps`),
- start/stop benchmark recording with live p50/p95 and 1% low readouts,
- detach live with **Detach** so the game returns to native presentation,
- reset live overrides back to the saved config,
- adjust its own background transparency.

The OSD displays the current app/presented fps, state, generator,
performance mode and presented cap. Generator, performance mode, GPU and
cross-GPU are restart-only and are marked accordingly. Pausing keeps
presenting real frames; resuming resets the generated pair so it never
interpolates from a frame from before the pause. While the overlay is enabled,
the layer waits for its fence instead of skipping frames, so the OSD toggle
does not make the overlay flash.

The OSD's **✕** close button (or a window-manager close) exits the helper
cleanly and removes its pid file, so the tray, the `Meta+Shift+F` hotkey or the
control panel's **Open live OSD** button can reopen it later. **Esc** only
hides the window; the same hotkey/tray toggle shows it again. The OSD's **Pick
game** button routes to the existing control panel's window picker instead of
starting another OpenFG process. An OSD opened from the control panel is a
child of that app and exits with it. Scrolling the wheel over an unfocused
combo box, spin box or slider is ignored so scrolling the control panel/OSD
cannot change a value by accident; click or focus the control first.

The in-game FPS overlay stays visible while generation is idle, and its rate
window and text survive generator restarts (live multiplier changes,
pause/resume, stopping/starting at the activation gate) instead of blinking
back to zero. The overlay-only path is fenced so it cannot overwrite its text
buffer or reuse its command buffer while the GPU is still reading it.

The layer still starts with the saved TOML config; raw runtime overrides from
the OSD/tray/`openfg-cli control` are stored for the active process in
`$XDG_STATE_HOME/openfg/control` (default `~/.local/state/openfg/control`;
shared between the host and Steam/Proton containers) and do not edit
`conf.toml`. A new game process starts from its config again.

Persistent settings are shared by the GUI and both CLI UI modes in the same
files: `conf.toml` (main settings), `profiles/*.toml`, `games.json` and the
themes folder. The interactive CLI UI's quick/live-style controls (overlay
toggle, benchmark toggle, multiplier, fill/target/cap, overlay layout/theme/
items) validate and save directly to `conf.toml` even when no game is running,
and additionally apply live when a game is active. Only genuinely live
actions — pause, attach/detach and resetting live overrides — require an
active game. The control panel watches `conf.toml` and automatically reloads
changes made by the CLI or by hand when it has no unsaved edits; if you have
unsaved control-panel edits it shows a "click Revert" notice instead of
overwriting them. Game/profile/theme lists are re-read when the panel opens or
the games list changes.

The control file also accepts `attached = true|false` for a pid:
`true` activates generation for that process live even when `enabled` is false
or the process is not saved/video-matched; `false` detaches it even when a
config or profile would auto-start; omitting the key falls back to the config.
Detach resets the generator and clears the status file. Overlay layout
overrides (`overlay_position`, `overlay_margin`, `overlay_opacity`,
`overlay_size`, `overlay_font`, `overlay_detail`, `overlay_theme`,
`overlay_single_line`, `overlay_items`) use the same
file; `openfg-cli control show` prints them and **Reset live** in the OSD
clears them back to the saved config layout. `benchmark = true|false` starts
or stops the structured benchmark recorder; see
[BENCHMARK.md](BENCHMARK.md).

`openfg-cli control` exposes the same channel for scripts and desktop shortcut
fallbacks:

```sh
openfg-cli control show
openfg-cli control attach
openfg-cli control detach
openfg-cli control overlay on
openfg-cli control pause on
openfg-cli control multiplier 2
openfg-cli control fill-fps 165
openfg-cli control fill-fps -1
openfg-cli control target-fps 82
openfg-cli control max-presented-fps -1
openfg-cli control benchmark on
openfg-cli control overlay-position top-right
openfg-cli control overlay-margin 12
openfg-cli control overlay-opacity 75
openfg-cli control overlay-size 2
openfg-cli control overlay-font compact
openfg-cli control overlay-detail detailed
openfg-cli control overlay-theme mine
openfg-cli control overlay-single-line on
openfg-cli control overlay-items fps,p99,low1,graph
openfg-cli control overlay-reset
openfg-cli control toggle-overlay
openfg-cli control reset
```

Without `--pid`, commands target the fresh process in `status.json`; pass
`--pid PID` to select a specific game.

`openfg-cli status` shows the live layer status (state, fps, mode, fill/cap,
VRR, overlay and benchmark rolling stats with CSV/JSON paths); add `--json` to
print the raw `status.json` for scripts. `openfg-cli test <name>...` reports
saved-game, video and per-game profile matches (and flags an invalid profile),
`openfg-cli themes` lists user overlay themes, `openfg-cli themes check
ID_OR_PATH` validates one, and `openfg-cli themes path` prints the themes
folder. `openfg-cli doctor [--json]` checks the config, installed layer
library/manifest, saved games, profiles, themes, live status and optional
helpers without creating a Vulkan device. `openfg-cli --version` prints the
version.

Global shortcuts are registered by `openfg-tray` through the desktop
**GlobalShortcuts portal** (KDE Plasma and GNOME on Wayland; fall back to the
tray menu or `openfg-cli control` elsewhere). Defaults:

| Action | Default | Config key (`[hotkeys]`) |
|---|---|---|
| Toggle FPS overlay | `Meta+Shift+O` | `toggle_overlay` |
| Pause/resume generation | `Meta+Shift+G` | `pause_generation` |
| Open/hide live OSD | `Meta+Shift+F` | `toggle_osd` |

Edit the bindings in the control panel's **Live OSD and hotkeys** section or
in `conf.toml`; an empty binding disables that action. The tray reloads the
bindings when the config is saved. The first binding on a desktop may show a
shortcut-approval dialog; `python-dbus` and `python-gobject` are optional
dependencies for the portal client (for example `python-dbus` and
`python-gobject` on Arch, `python3-dbus` and `python3-gi` on Debian). If they
or the portal are unavailable, the tray menu and OSD still work and the
reason is printed to stderr.

## Diagnostics and support bundles

The **Benchmarking and logs** section of the control panel can create a local
support bundle for bug reports and community testing. Nothing is uploaded
automatically: OpenFG collects the files, shows a preview dialog with each
file's text, and writes a ZIP only after **Create bundle** is pressed. The ZIP
is saved under `$XDG_STATE_HOME/openfg/support/` (default
`~/.local/state/openfg/support/`); **Open bundle folder** opens that folder.

By default the bundle contains:

- OpenFG version, OS/kernel/session summary, `openfg-gpu-probe` output and
  `openfg-cli show`/`validate` output,
- `status.json`, the live control override file and overlay/theme summary,
- `config/conf.toml`, saved games list and per-game profiles (optional),
- the last part of the layer log (optional, bounded excerpt),
- the newest benchmark JSON summary (optional; raw CSV is never included).

Checkboxes choose what to include and control redaction: home paths,
username and hostname are replaced by `~`/`<user>`/`<host>` by default;
game/process names can optionally be replaced by `<process>`/`<game-title>`
(profile filenames are anonymized too). Captures, screenshots, video, saves
and input events are never included. `README.txt` and `manifest.json` inside
the ZIP record the options, file sizes and SHA-256 hashes, and list any
optional file that was unavailable.

## Limits and behavior notes

- Live runtime control is per active process via
  `$XDG_STATE_HOME/openfg/control` (default
  `~/.local/state/openfg/control`); it does not edit `conf.toml`. Generator,
  performance mode, GPU selection and HUD-mask toggles still need a restart.
- Global hotkeys require `openfg-tray` with the GlobalShortcuts portal and
  optional `python-dbus`/`python-gobject`; without them the tray menu and OSD
  still work. The OSD is a normal Qt window, so a compositor with an exclusive
  fullscreen bypass may hide it until the game is borderless or
  fullscreen-windowed.
- Live overlay layout overrides are applied by the control panel's **Apply
  layout to active game** button; editing `conf.toml` by hand applies on the
  next game launch. The overlay uses built-in bitmap fonts only.
- Click-to-window picking uses KWin's `queryWindowInfo` on KDE Wayland; other
  desktops fall back to a list of running Vulkan processes with the layer
  loaded. Selected windows without the layer are rejected immediately;
  non-Vulkan apps such as VLC 3/OpenGL cannot be captured by a Vulkan layer
  (use mpv `--vo=gpu-next --gpu-api=vulkan` for video). A window picker left
  waiting blocks KWin window selection until the user clicks or cancels with
  Esc/right click.
- With no active game the overlay/pause hotkeys are no-ops; pause, attach/detach
  and resetting live overrides are runtime-only. Quick settings still save to
  `conf.toml` and apply live when a game is active.
