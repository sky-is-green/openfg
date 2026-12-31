<img src="docs/assets/openfg-logo.svg" alt="OpenFG" width="196" height="52">

[![build](https://github.com/sky-is-green/openfg/actions/workflows/build.yml/badge.svg)](https://github.com/sky-is-green/openfg/actions/workflows/build.yml)
[![license: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

OpenFG is open frame generation for Linux: an implicit Vulkan layer that
inserts 2x, 3x or 4x interpolated frames into any Vulkan application — games,
emulators and Vulkan video players — without modifying the app.

The default backend is AMD's MIT-licensed FidelityFX Optical Flow, with an
automatic fallback to OpenFG's original optical-flow pipeline. A static-UI
mask keeps HUD text sharp on generated frames.

> The vendored FidelityFX shaders and their notices are under
> `src/openfg/shaders/ffx/`; see [THIRD_PARTY.md](THIRD_PARTY.md).

**Status:** `v0.2.0` — the layer is core feature-complete and
real-game tested on RDNA3. Current `main` has the FidelityFX default, dense
static-UI mask, activation gate, hidden-extra sRGB swapchains for native games
such as Path of Exile 2, click-to-attach saved games, per-game and video
profiles, live runtime control, a translucent OSD/tray and a customizable
in-game FPS overlay with rich telemetry, graph, themes and a live GUI preview.
The companion `openfg-scaler` has a working PipeWire/DMA-BUF capture, EASU/RCAS,
selective-neural hybrid gate and click-through preview, validated on Spyro/KWin
Wayland; broader GPU validation and distribution packages remain open. Read
the [technical white paper](docs/OPENFG-WHITEPAPER.md) for the full design.

## Features

| Feature | Support |
|---|---|
| **Frame insertion** | 2x, 3x and 4x |
| **Backends** | FidelityFX optical flow (default), original OpenFG flow, linear blend, hold, timing-only off |
| **GPUs** | Same-GPU (OpaqueFd) and same-vendor cross-GPU (DMA-BUF) |
| **Pacing** | Adaptive or capped source; fractional fill target (explicit or detected display refresh) bounded by the multiplier; target FPS; refresh-aware presented-frame cap |
| **Activation gate** | Starts below display refresh ÷ multiplier (82.5 fps for 2x on 165 Hz); no generator work above it |
| **Profiles and status** | Per-game TOML profiles, a status tray with autostart, live status JSON, and a saved-games list built from click-to-window attachment |
| **Display** | 8-bit and 10-bit/HDR half-float swapchains; multiple swapchains per device; read-only DRM VRR-capable/enabled state in status, benchmark metadata and UI |
| **Content** | Saved games list, automatic video-player detection, per-game profiles and video profile with scene-cut guard |
| **HUD** | Static-UI mask removes doubled HUD text on generated frames; customizable translucent FPS overlay (position, items, detail, opacity, scale, built-in fonts) |
| **Controls** | TOML config, `OPENFG_*` overrides, CLI, Qt control panel, translucent live OSD, global hotkeys, live runtime control, profile templates/export/import, read-only Steam/Proton library discovery and local redacted support bundles |
| **Benchmark/telemetry** | Live p50/p95/p99, 1%/0.1% lows, jitter, overhead and per-mode buckets; per-frame CSV and JSON summary with partial checkpoints |
| **Companion scaler** | `openfg-scaler`: PipeWire ScreenCast window/monitor capture over DMA-BUF with pipelined copies and explicit sync, EASU/RCAS, optional, opt-in v7 EASU-anchored residual hybrid at x2/x3/x4 on a fine 16px grid (fine temporal-motion scheduling, DCT detail attention, region-growing selection, tuning controls), SDL3 fullscreen presenter with X11/Wayland click-through and `--monitor` selection, headless dump; parked developer-only patched-Gamescope prototype (`--filter openfg`, 3-slot output ring, deferred hybrid gate, screenshot/PipeWire stream integration, neural/plugin modes; not installed by default) |
| **Tooling** | `fg-lab`, `scaler-lab`, `scaler-gpu`, model-contract validator, synthetic benchmarks, HUD regression, log reports, GPU probe |
| **Plugins** | Manifest-validated external framework plugins: upscaler ABI (portable CPU RGBA8 bridge, selectable as `plugin:<id>`) and in-process frame-generator ABI (external-memory/timeline backend, `generator = "plugin:<id>"`), with Control/CLI import, validation and docs |

## Quick start

Build and install for the current user with one command:

```sh
git clone https://github.com/sky-is-green/openfg
cd openfg
scripts/install-local.sh        # builds and installs under ~/.local
```

The installer stages files and replaces them with atomic renames, so
reinstalling while a Vulkan app is running does not overwrite the mapped
`libopenfg-layer.so` in place; running apps keep the old mapping until they
restart and new apps load the new build.

The installer checks the build dependencies, reports which optional features
are available (SDL3, PipeWire, Wayland, X11, libdrm, PySide6), builds and
installs the layer, CLI, probe, scaler, docs, GUI helpers and desktop entries,
creates `~/.config/openfg/conf.toml` if missing, and runs `openfg-cli validate`
and `openfg-gpu-probe`. Use `--no-gui` to skip GUI files, `--dev` to symlink the
GUI helpers to this checkout for UI work, or `--prefix DIR` to install
elsewhere. `scripts/install-gui.sh` remains available for GUI-only installs.

```sh
openfg-gui                      # or: openfg-cli ui (terminal UI)
openfg-cli doctor               # check install, config, layer manifest and profiles
openfg-cli show
```

A minimal config:

```toml
[openfg]
enabled = true
generator = "ffx"
gpu = "auto"
cross_gpu = false
multiplier = 2
```

Then launch the game. The layer is installed implicitly, so every Vulkan
process loads it in standby. With `enabled = true`, saved games in
`games.json`, detected video players and per-game profiles start automatically;
for any other running Vulkan window use **Pick game window…** in `openfg-gui`,
or set `OPENFG_ENABLE=1` in a launch option. Use `DISABLE_OPENFG=1` to bypass
the layer for one process.

## Control panel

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

![OpenFG Control](docs/assets/openfg-control.png)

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
  [docs/THEMING.md](docs/THEMING.md) for the full authoring guide, examples
  and troubleshooting (and [docs/OVERLAY.md](docs/OVERLAY.md) for layout).

**Apply layout to active game** writes the settings (including theme and
single-line layout) to the live control file, so position, opacity, size,
font, detail, theme, items and the overlay toggle update without restarting
the game. **Save** persists them under `[overlay]` in `conf.toml` for future
launches; new profiles copy the base layout, while existing profiles keep
their own `[overlay]` settings. If the application's present queue family has
no graphics support, the overlay is skipped safely instead of attempting an
unsupported render pass.

![OpenFG overlay customization](docs/assets/openfg-overlay.png)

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
[docs/BENCHMARK.md](docs/BENCHMARK.md).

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
folder. `openfg-cli --version` prints the version.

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

## Efficiency threshold

OpenFG only generates when the game is below the activation threshold. The
automatic threshold is **display refresh ÷ multiplier**:

| Display | 2x | 3x | 4x |
|---:|---:|---:|---:|
| 165 Hz | 82.5 fps | 55 fps | 41.25 fps |
| 144 Hz | 72 fps | 48 fps | 36 fps |
| 120 Hz | 60 fps | 40 fps | 30 fps |

The threshold is a **source** rate. With 2x, 82.5 source = 165 presented;
120 source would be 240 presented, beyond a 165 Hz display. The UI labels it
**Start below (source)**.

Above that rate (with a small hysteresis band) the layer turns off: no
generated frames, no generator work and no added display delay. That is what
makes uncapped gameplay quiet, and it is the efficiency feature the UI exposes
as **Start below**.

- Leave **Start below** at *Auto* to use the automatic threshold from
  **Max presented FPS**.
- Set **Start below** to a lower rate to keep generation off at lower frame
  rates and save more GPU.
- Set **Max presented FPS** to a custom value if the display refresh is wrong
  or you intentionally want a different presented cap.
- Turn **Max presented FPS** off to use **Start below** alone. That allows a
  threshold above refresh ÷ multiplier, which can exceed the display and add
  delay.

To disable the gate entirely, turn off **Activation gate** in the panel (or use
the **Always 2x** / **Always 2x · Fast** preset). That sets **Max presented
FPS: Off** and **Start below: Auto/0**, so the layer generates on every real
frame, even when the presented rate exceeds the display.

The panel also reports the display cadence. For the cleanest motion, the
presented rate should divide the refresh evenly: 60 and 120 fps on a 120 Hz
mode are exact, while 60/120 on 165 Hz alternate between two and three (or one
and two) refresh intervals and look uneven.

### Fractional fill and refresh lock

**Fill target** adds fractional pacing on top of the multiplier. Set it to
**Auto (detected display refresh)** (`fill_fps = -1` in the config or
`openfg-cli control fill-fps -1`) to fill toward the display refresh with an
average insertion rate between 1× and the maximum multiplier. For example, a
60 fps source on 165 Hz with a 4× cap averages 2.75× presented frames (165 fps)
using a balanced fractional cadence instead of jumping between 2× and 3×; a
90 fps source averages about 1.83×. Explicit values such as `fill_fps = 120`
work the same way toward that presented target.

The effective fill target is clamped by **Max presented FPS** when both are
set, and the multiplier remains the upper bound on frames inserted before each
real frame. When a fill target is active, the activation gate uses it as the
source threshold (with a tight 1% adaptive hysteresis band, or immediate start
in capped mode); **Start below** still applies if it is stricter. A skipped
interpolation pair or failed swapchain acquire carries a bounded amount of
deferred credit forward, while stalls reset the accumulator instead of
bursting. The control panel's **Refresh fill · 4x** preset sets this up for a
high-refresh display.

### VRR state detection (read-only)

When the kernel/DRM exposes `vrr_capable` on the selected connector and
`VRR_ENABLED` on its CRTC, the layer reads those properties alongside the
display refresh and reports `vrr_capable`/`vrr_enabled` in `status.json`,
benchmark metadata, the OSD, the control panel's live status and the overlay's
detailed mode line. When VRR is enabled, the control panel suppresses its
fixed-refresh cadence warning because the display follows the presented rate
instead.

This is observation only: OpenFG never writes DRM properties or changes VRR
state (the compositor owns that), and it does not automatically change pacing.
The state is read at swapchain creation and refreshed read-only about every two
seconds, so compositor Automatic VRR activation on fullscreen is picked up
without relaunching. It silently falls back to unknown/disabled in sandboxes
where DRM is inaccessible.

This is an efficiency control, not an input-latency reduction. For lower
latency, use the highest source rate that still leaves room for 2x (for
example 60→120 or about 82→164 on 165 Hz), and prefer 2x over 3x/4x.

## Companion scaler (preview)

`openfg-scaler` is the in-repo capture/upscale/present module. It is not
required by the frame-generation layer and shares the same CMake project,
`vkutil`, shader embedding and releases.

```sh
cmake -S . -B build -G Ninja
cmake --build build --target openfg-scaler

# Synthetic window: 1280x720 -> 2560x1440, EASU + RCAS.
./build/openfg-scaler --source test --windowed \
  --input 1280x720 --output 2560x1440

# PipeWire window capture. The portal asks once; the restore token is
# remembered for later runs. Select the game window, not the scaler.
./build/openfg-scaler --source pipewire --capture window \
  --input 1920x1080 --crop 1920x1080+0+28 \
  --output 2560x1440 --fullscreen --sharpness 4

# Native/A-B reference: no EASU, present the captured frame directly.
./build/openfg-scaler --source pipewire --capture window \
  --input 1920x1080 --crop 1920x1080+0+28 \
  --output 1920x1080 --filter passthrough
```

Modes are deliberately labelled by cost, not by quality:

| Mode | Source -> output | Notes |
|---|---|---|
| **Performance** | 1080p -> 1440p | EASU + RCAS; playable, but not a native-quality image |
| **Ultra performance** | 720p -> 1440p | 4x pixel increase; visibly soft/noisy on high-detail scenes |
| **Native reference** | source = output, `--filter passthrough` | No spatial upscale; for A/B and latency |
| **Quality** | native 1440p or neural | Native is not a scaler mode; the v7 x2/x3/x4 residual hybrid is a synthetic/permissive candidate, not a universal shipping model |

The PipeWire path requests DMA-BUF, fixates the negotiated DRM modifier,
announces a single buffer block, caches imported images and falls back to
shared memory with `--no-dmabuf`. The portal selection is stored in
`$XDG_STATE_HOME/openfg/portal-<capture>-token` (mode 0600); use
`--forget-token` to prompt again.

Fullscreen PipeWire mode is a non-focusable Wayland overlay with an empty
input region, so mouse clicks pass through and the game keeps focus.
`--no-click-through` restores a normal interactive window. On X11 the mouse
region is not available. Escape cannot close a click-through overlay; stop the
process from the terminal/tray.

Measured on the RX 7900 XT with GravityMark 1.89 as a 1080p window, upscaled to
2560x1440:

- 600 frames in 9.96 s: **60.25 fps**.
- Acquire **0.03 ms** p50, submit **0.48 ms** p50.
- Capture-to-present **0.71 ms** p50.
- EASU+RCAS **0.29 ms** p50; present pass **0.10 ms** p50. The standalone
  `scaler-gpu` harness reports a larger end-to-end EASU+RCAS figure because it
  times a different sequence; compare within each harness.
- `--present-timing` adds a display wait and drops the same run to 55.2 fps;
  it is a measurement mode, not a normal-play setting.

The current EASU result matches `scaler-gpu` within 1 LSB on the self-test
vector. 1080p is the performance option; 720p is ultra performance. Neither is
a quality mode. Native 1440p remains the reference; the v7 EASU-anchored
residual hybrid is the current neural candidate at x2/x3/x4. See
[docs/SCALER.md](docs/SCALER.md) for interfaces, validation and the remaining
real-game/VRR/HDR work.

### Neural 2x v0 (optional)

The training lane's first package is a 20-channel, 3-block residual CNN with a
PixelShuffle 2x head and 24,452 parameters. On the held-out Wilds proxy set it
beats Lanczos on LPIPS (`0.1168` vs `0.1340`) and DISTS (`0.01114` vs
`0.01141`), with PSNR/SSIM at parity. The HUD/text crop also wins LPIPS/DISTS,
but its SSIM is slightly below Lanczos (`0.9331` vs `0.9345`).

EASU remains a strong baseline. On the same 340 pairs, EASU+RCAS at maximum
sharpening has LPIPS `0.0657` but PSNR/SSIM `31.627`/`0.9163`, versus the
neural `33.455`/`0.9517` and Lanczos `33.432`/`0.9515`. On the 40-pair
default-sharpness subset, EASU is `0.1118` LPIPS / `32.277` PSNR / `0.9375`
SSIM, EASU+RCAS at 4 is `0.1094` / `32.280` / `0.9377`, and the neural model
is `0.1250` / `32.788` / `0.9453`. The neural model's defensible claim is
"beats Lanczos on LPIPS/DISTS at PSNR/SSIM parity", not "beats EASU". The
sharpening/fidelity trade-off needs real-game judgement.

The v1 weights are **local-only** because they were trained on game footage.
The current public synthetic/permissive-only candidate is
`../openfg-models/spatial-2x-v3-synthetic/` (20x3, 0.3.0-synthetic-v3), trained
on procedural scenes including stylized scenes with LPIPS perceptual loss and
shipped with portable synthetic tile/frame gates; it is an
integration/pretraining candidate with honest synthetic-only limits, not a
real-game quality claim. The v2 synthetic package remains alongside it for
comparison. The model is 2x:

- 720p -> 1440p is the intended performance point.
- 1080p -> 4K is 2x.
- 1080p -> 1440p is 1.33x and remains an EASU path; the runtime rejects it.

The default runtime is a zero-copy Vulkan backend. Convert the package once:

```sh
python3 tools/model-ofg.py /path/to/model-package
openfg-scaler --source pipewire --capture window --filter neural \
  --model /path/to/model-package/model.ofg \
  --input 1280x720 --crop 1280x720+0+28 \
  --output 2560x1440 --fullscreen
```

The backend records the convolution and PixelShuffle passes in the same
command buffer as presentation; no frame data leaves the GPU. On the RX 7900
XT it measured **7.0 ms p50 / 8.8 ms p95** of GPU compute at
720p -> 1440p (about 109 fps headless), and 15.3 ms p50 at 1080p -> 4K. The
output matched the training model to 1 LSB on the deterministic test pattern.
The training lane's PyTorch/MIOpen proxy is 2.29 ms; the tiled hybrid
convolution path now uses FP16 weight storage, 2x1 pixel pairs and register
tiling, bringing GravityMark x2/x3/x4 to 2.74/1.23/1.29 ms GPU p50 (see below).

The optional ncnn backend remains available for validation with a `.param`
model, but it reads the frame back through CPU memory and measured about
32 ms p50 at 720p -> 1440p. It is not the production path.

### Neural v7 EASU-anchored residual hybrid (x2/x3/x4 candidate)

The current neural family is three matched synthetic/permissive v7 residual
packages (48 channels, 5 residual blocks; 215,676 / 222,171 / 231,264
parameters at 2/3/4x):

| scale | package | Hugging Face |
|---:|---|---|
| 2x | `openfg-spatial-2x-v7-residual-synthetic` | <https://huggingface.co/SkyIsNotGreen/openfg-spatial-2x-v7-residual-synthetic> |
| 3x | `openfg-spatial-3x-v7-residual-synthetic` | <https://huggingface.co/SkyIsNotGreen/openfg-spatial-3x-v7-residual-synthetic> |
| 4x | `openfg-spatial-4x-v7-residual-synthetic` | <https://huggingface.co/SkyIsNotGreen/openfg-spatial-4x-v7-residual-synthetic> |

Each model takes six input channels (low RGB plus the scale x scale
box-downsampled quantized EASU+RCAS4 baseline) and predicts a PixelShuffle
scale-matched signed residual, clamped from below at -0.01 and added to the
live EASU baseline. Residual models are consumed through `--filter hybrid`
(plain `--filter neural` rejects v2 residual `.ofg` files). Held-out
synthetic-v5 test results (256 frames, 8 families):

| scale | model | PSNR | SSIM | LPIPS | DISTS |
|---:|---|---:|---:|---:|---:|
| 2x | EASU+RCAS4 | 27.380 | 0.8942 | 0.18157 | 0.11158 |
| 2x | **v7** | **28.575** | **0.9250** | **0.11066** | **0.08661** |
| 3x | EASU+RCAS4 | 27.206 | 0.8925 | 0.23437 | 0.11834 |
| 3x | **v7** | **28.325** | **0.9195** | **0.14751** | **0.09497** |
| 4x | EASU+RCAS4 | 25.867 | 0.8617 | 0.28300 | 0.13766 |
| 4x | **v7** | **26.719** | **0.8869** | **0.18298** | **0.11615** |

Per-multiplier synthetic demo strips (public package test-vector frame;
EASU / v7 hybrid / native high-resolution reference, using the same crop
region in every panel; the model receives only the low-resolution input):
[2x](docs/assets/neural-v7/x2.jpg), [3x](docs/assets/neural-v7/x3.jpg),
[4x](docs/assets/neural-v7/x4.jpg).

Sparse runtime on the local 40-frame GravityMark validation sequence (balanced
preset, RX 7900 XT, 0000:07:00.0) with the fine-motion attention pass:
x2 GPU p50 **2.87 ms** / prepare 0.44 ms / 245 fps; x3 **1.21 ms** / 0.19 ms
/ 606 fps; x4 **1.30 ms** / 0.18 ms / 550 fps. The gate prepare runs on a
compute queue with a timeline semaphore so it overlaps the capture wait, the
capture copy uses a three-image ring, EASU is recorded in the main present
command on the motion path, and the presenter defers its previous-frame fence
wait. The tiled convolution kernel packs weights for vec4 loads, computes 2x1
pixel pairs across six z slices (8 output channels per thread), and uses FP16
weight storage and packed FP16 accumulation where `shaderFloat16` and
`storageBuffer16BitAccess` are available, falling back to an FP32 variant
otherwise (4.40/1.89/1.92 ms before the pipeline overlap work). Output differs
from the FP32 path by at most 1 LSB on the package test vectors (max 2 LSB on
GravityMark frame 39; PSNR unchanged). It remains above the PyTorch 0.75-0.82
ms 6%-patch reference; further options include progressive halo narrowing,
Winograd, or cooperative-matrix kernels. Full-model GravityMark and synthetic
metrics plus provenance are in each package model card.

`--filter hybrid` keeps EASU+RCAS as the full-screen baseline and runs the
residual model only on a fine **16-pixel low-resolution tile grid** (3,600
tiles at 720p, 8,160 at 4K):

```sh
openfg-scaler --source pipewire --capture window \
  --filter hybrid --preset balanced \
  --model /path/to/model.ofg --gate /path/to/gate-q0.json \
  --input 1280x720 --crop 1280x720+0+28 \
  --output 2560x1440 --fullscreen
```

Attention and scheduling on the active path (`--motion-threshold > 0`):

- a 64px motion grid runs full +/-8 px block matching, changed-fraction and
  motion-compensated residual stats, and supplies global flow for sustained
  heavy-pan fallback at 4.5 px/frame;
- per-16px-tile `gate_fine_motion` measures raw and 3x3-smoothed luma changes
  between frames (shared-memory blur path), changed-pixel fractions and peaks;
  a median-relative threshold (clamped 0.4-2.0 luma/255) arms per-fine-tile
  activity for 120 ms and waits settle frames, detecting subtle movement that
  the coarse 64px changed-fraction gate misses;
- per-fine-tile **DCT high-frequency detail salience** (outer radial band
  `u^2 + v^2 >= 13^2`, `rms_hf * sqrt(hf_fraction)`) is multiplied by a
  relative-motion boost (median-normalized motion strength, clamped 0..8x),
  by `6x` previous-selection hysteresis, and by an optional GravityMark
  calibrated flicker penalty (`--flicker-weight 0` by default; `0.96`
  deadzone; weight `8` tested);
- selection starts from eligible fine seeds plus previously selected tiles,
  then region-grows with a `2.0` adjacency bonus into neighbouring tiles
  (including non-seed neighbours) so masks stay coherent and halo/GPU cost
  stays bounded; the composite blends only selected fine tiles with an inward
  feather, and pixels outside selected tiles copy EASU bit-for-bit.

The legacy 31-feature logistic gate, OOD/frame abstention, smoothing and
scene-cut logic remain available for `--motion-threshold 0 --tile-size 128`
and fixed-vector tests. See [docs/GATE.md](docs/GATE.md) for pass details and
the full oracle/CV study.

Neural output tuning (CLI, neutral defaults preserve the validated look):

| Flag | Default | Effect |
|---|---:|---|
| `--sharpness F` | `4` | EASU baseline RCAS sharpness (`0..20`, `0` = max) |
| `--detail-gain F` | `1.0` | Scales neural residual before alpha blending (`0..4`) |
| `--neural-sharpen F` | `0.0` | Masked 5-tap unsharp inside the neural blend (`0..4`) |
| `--flicker-weight F` | `0` | Temporal HF flicker deadzone penalty (`0` = off) |
| `--preset balanced\|quality\|low-cost` | `balanced` | Candidate tile fraction 40/50/25% |
| `--max-neural-area F` | `0.06` | Hard cap on neural-refined area fraction |
| `--tile-budget F` | preset | Explicit candidate fraction override |

On GravityMark 2560x1440 reference pairs, `--detail-gain 1.25` improved LPIPS
by about 0.0005 at a small PSNR cost (`-0.02 dB`), and `--neural-sharpen 0.5`
improved LPIPS by about 0.0008 with slightly better SSIM at roughly
+0.02-0.03 ms GPU p50; defaults remain off. `--debug-tiles` (green selected,
yellow active/moving, dark inactive) and `--debug-csv`,
`--debug-motion-csv`, `--debug-fine-csv` provide diagnostics.

Live validation on Spyro (RX 7900 XT): x2 1280x720 -> 2560x1440 earlier
hit **164.9 fps** matching the 165 Hz source; after the fine-motion and
stability work, a 144 Hz-display pass hit its **143.9 fps** cap with prepare
p50 0.44 ms and GPU p50 3.13 ms. x3 (640x350 -> 1920x1050) and x4
(640x350 -> 2560x1400) passes on the 2560x1440 display were user-reviewed as
artifact- and flicker-free after the selection persistence fix; x4 matched
its 165 Hz source when both game and scaler were on DP-1. A 144 Hz x3/x4 menu
diagnostic confirmed static-item flicker collapsed after adding persistent
previous-selection candidates. The remaining menu "gem jump" was traced to
whole-source-pixel animation steps at 640x350 amplified by 3x/4x scaling (a
spatial upscaler cannot synthesize intermediate temporal positions). Residual
history was prototyped and rejected on real GravityMark pairs (it worsened
PSNR/SSIM/LPIPS) and removed.

The current v7 family covers integer scales 2x, 3x and 4x (for example
720p -> 1440p, 360p -> 1080p, 360p -> 1440p); fractional ratios such as
1080p -> 1440p remain EASU/RCAS. The gate JSON now carries its matching
`scale` and the legacy 31-feature gate feature pass is scale-aware; the
active fine-grid DCT path is scale-parametric through the residual model.
The earlier GravityMark two-stage x3/x4 prototype lost to direct EASU on LPIPS
at 2-4x GPU cost and is not used; dedicated v7 x3/x4 models replace it. See
[docs/SCALER.md](docs/SCALER.md) and the neural section of
[docs/OPENFG-WHITEPAPER.md](docs/OPENFG-WHITEPAPER.md).

### Opt-in, model packages and GUI controls

The EASU + RCAS path is the safe default. Neural upscaling is a separate,
explicit opt-in and is ignored unless `[scaler] neural_enabled = true` in
`conf.toml` (or a caller passes `--filter neural|hybrid` explicitly with its
model/gate). Existing configs that only set `filter = "hybrid"` now fall back
to EASU + RCAS with a warning, so people who do not want neural work, or whose
GPU cannot run it, never load a model accidentally. No weights or captures are
bundled; download the public packages from Hugging Face and place each package
directory under `~/.local/share/openfg/models/` (override with
`OPENFG_MODELS_DIR`).

`openfg Control` exposes two separate groups:

- **Companion scaler baseline · EASU + RCAS**: backend (`auto` uses the
  standalone PipeWire overlay; `gamescope` explicitly selects the parked
  developer prototype), baseline filter (`easu+rcas`, `easu` or `passthrough`)
  and RCAS sharpness; always available without a model. **Check setup** validates the selected backend
  (standalone headless synthetic test, or Gamescope prerequisites/log) and
  **Launch scaler…** opens a capture-geometry dialog. The standalone backend
  captures a PipeWire game window or monitor; the Gamescope backend takes a
  game command and launches it inside Gamescope. Logs go to
  `$XDG_STATE_HOME/openfg/scaler.log`.
- **Neural upscaling · experimental opt-in**: the opt-in checkbox, installed
  package selector (also browsing model.ofg/gate JSON directly), detected
  scale/package status, preset, max neural area, detail gain, neural sharpen,
  flicker weight and tile size. Unchecked hides the neural controls and keeps
  `filter = "easu+rcas"` with `neural_enabled = false` on Save. The terminal
  CLI UI exposes the same keys under its Companion scaler / neural upscaling
  group.

Hover tooltips explain each tuning knob. The validated defaults stay neutral
(`balanced`, 6% max area, detail gain 1.0, sharpen 0); on GravityMark,
`detail_gain` 1.25 and `neural_sharpen` 0.5 are reasonable values to try.
Settings are stored under `[scaler]` in `conf.toml` and apply to newly started
`openfg-scaler` processes; CLI flags override config values.

### External frameworks and plugins

The app can load user-installed frameworks through a manifest-validated plugin
interface, so model work can be iterated outside the OpenFG tree:

- **Upscaler plugins** use the portable RGBA8 C ABI in
  [`include/openfg/upscaler_plugin.h`](include/openfg/upscaler_plugin.h) and
  select as `--filter plugin:<id>` / `Framework: Plugin …` in Control, both in
  the standalone overlay and in patched Gamescope. `model` and `gate` are
  passed in the options JSON for framework-specific weights or settings. A
  complete MIT example lives in
  [`examples/example.upscaler/`](examples/example.upscaler/upscaler.c).
- **Generator plugins** use
  [`include/openfg/generator_plugin.h`](include/openfg/generator_plugin.h) and
  select as `openfg.generator = "plugin:<id>"`. They own a Vulkan device and
  export the same source/destination images and timeline semaphore as the
  built-in backend; missing/broken plugins fall back to passthrough.
- OpenFG Control has a **Plugins** page with **Open plugins folder**,
  **Import plugin folder…**, **Refresh**, and model package **Import…** on the
  Upscaler page. Plugins and model packages are validated and copied
  locally; existing installs require confirmation to replace.
- `openfg-cli plugins list|validate|install PATH|path` manages the same
  folders. See [`docs/PLUGINS.md`](docs/PLUGINS.md) for the manifest schema,
  ABIs, examples and security/licence notes.

Plugins are arbitrary native code and are not sandboxed; only install trusted
plugins. Third-party weights/code are not bundled. Projects such as
MFG-SUPER-MOTION (PolyForm Strict, some game-trained weights) can be studied
for ideas or adapted independently by a user who has the rights, but their
code/shader/weights are not copied or redistributed here.

### Legacy EASU + selective neural hybrid (31-feature gate)

The earlier gate path uses 128x128 low-res tiles, the cached 31-feature
`GateFeaturePass` over low and EASU images, a portable logistic gate JSON plus
optional OOD/frame-abstention models, and causal smoothing/hysteresis/scene-cut
selection. It remains available through `--motion-threshold 0 --tile-size 128`
for compatibility and validation; see [docs/GATE.md](docs/GATE.md).

## How it works

1. The layer hooks instance/device/swapchain/present.
2. Two real frames are copied to the compute backend, which estimates optical
   flow and renders the intermediate frame at `t=0.5` (`0.25/0.5/0.75` for 4x).
3. Interpolated frames are presented before the current real frame. Static HUD
   text is detected and copied from an unwarped source, so it cannot double.
4. Anything unsupported falls back to passthrough: separate present queue
   families, no free swapchain image, or missing Vulkan features.

## Configuration

The layer reads `$XDG_CONFIG_HOME/openfg/conf.toml`, falling back to
`~/.config/openfg/conf.toml`. `OPENFG_CONFIG` overrides the path.

### Per-game profiles

The layer also looks for a profile named after the current process in
`$XDG_CONFIG_HOME/openfg/profiles/<process>.toml` (default
`~/.config/openfg/profiles/`). If a profile exists, it is used instead of the
base config for that process. `OPENFG_CONFIG` still wins over profiles;
`OPENFG_PROFILE_DIR` overrides the profile directory.

The control panel's **Games** list creates profiles for stored `.exe` entries:
right-click a saved game and choose **Set up profile…** (or **Edit profile…**)
to open the per-game editor. It copies the current settings, sets `enabled =
true`, and writes `<process>.toml`; profiles are matched by filename, so no
include list is needed. **Set up video profile…** (or the video-mode checkbox
in the editor) selects the video multiplier, target and scene-cut guard for
that process. Use **Delete profile** in the editor or context menu to remove
it. The **Profiles** button also opens the manual profile list and saves the
current settings under a process name you enter. A profile is a complete
config, not a partial override, so copy the settings you want it to use.

| Key | Default | Meaning |
|---|---|---|
| `enabled` | `false` | Master auto-start switch for saved games, detected video players and profiles. Live attach still works when off. |
| `gpu` | `"auto"` | Interpolation GPU: `auto`, PCI address, device name or `vendor:device`. |
| `cross_gpu` | `false` | Run on `gpu` and share frames with the display GPU over DMA-BUF. |
| `multiplier` | `2` | Generated frames per real frame: 2, 3 or 4. |
| `fill_fps` | `0` | Fractional fill target: `0` = off, `-1` = detected display refresh, or explicit `1`–`1000` presented fps. Clamped by `max_presented_fps`; the multiplier still bounds frames per real frame. Live via OSD/control. |
| `overlay` | `false` | Show the customizable in-game FPS overlay. Live via OSD/tray/hotkey/control. |
| `[overlay] position` | `"bottom-left"` | Overlay anchor: top/middle/bottom × left/center/right. |
| `[overlay] margin` | `0` | Margin in pixels; `0` = automatic from text size. |
| `[overlay] opacity` | `90` | Whole-overlay opacity, 0–100%. |
| `[overlay] size` | `0` | Bitmap scale `1`–`4`; `0` = automatic from frame height. |
| `[overlay] font` | `"pixel"` | Built-in bitmap font: `pixel` (5×7) or `compact` (3×5 uppercase). |
| `[overlay] detail` | `"normal"` | Item wording: `compact`, `normal` or `detailed`. |
| `[overlay] theme` | `"default"` | Neutral default palette, a user theme id from the themes folder, or a theme file path. See [docs/THEMING.md](docs/THEMING.md). |
| `[overlay] single_line` | `false` | Join selected text items on one line with `|` separators. |
| `[overlay] items` | `["fps","mode","state"]` | Lines to show, from `fps`, `real_fps`, `gen_fps`, `frametime`, `p50`, `p95`, `p99`, `jitter`, `ratio`, `low1`, `low01`, `mode`, `state`, `fill`, `gate`, `overhead`, `graph`. |
| `generator` | `"ffx"` | `ffx`, `flow`, `blend`, `hold`, `off` or `plugin:<id>` (installed external generator). |
| `performance_mode` | `false` | Half-resolution flow: cheaper, slightly softer edges. |
| `pacing` | `"adaptive"` | `adaptive` waits for a sustained drop; `capped` starts immediately. |
| `extra_swapchain_images` | `"auto"` | Extra swapchain images for 3x/4x/fill. `auto` adds visible extra images on non-sRGB swapchains and hidden extra images on sRGB swapchains (the app-visible count and acquire indices stay unchanged, fixing native games such as Path of Exile 2); `always` exposes extra images on every swapchain; `never` leaves the app's count everywhere. |
| `target_fps` | `0` | Manual source-rate threshold. `0` = no manual threshold; the presented cap still applies. The effective threshold is `min(target_fps, max_presented_fps / multiplier)`. Live via OSD/control. |
| `max_presented_fps` | `0` | Presented-frame cap; clamps a fill target, otherwise sets the automatic activation threshold = cap / multiplier. `-1` = detected display refresh; `0` = off. Live via control. |
| `present_timing` | `false` | Present-id/wait latency instrumentation. |
| `benchmark` | `false` | Record per-frame CSV samples and a JSON summary while the layer is active. Live via OSD/GUI/control. |
| `benchmark_path` | `""` | Benchmark path/prefix; empty = timestamped files under `$XDG_STATE_HOME/openfg/benchmark/`. |
| `debug` | `false` | Per-frame logging to stderr. |
| `[scaler] backend` | `"auto"` | `auto` uses the standalone PipeWire overlay. `gamescope` explicitly selects the parked developer-only patched-Gamescope prototype (requires an optional developer build); `standalone` is the same as `auto`. Gamescope supports hybrid, EASU/RCAS baselines, full-frame `neural` (`.ofg` v1 exact scale) and `plugin:<id>`; the standalone overlay also supports the same filters. |
| `[scaler] neural_enabled` | `false` | Explicit opt-in for neural/hybrid scaler modes; off keeps EASU + RCAS baseline. |
| `[scaler] filter` | `"easu+rcas"` | Companion scaler filter: `easu+rcas`, `easu`, `passthrough`, opt-in `hybrid`/`neural`, or `plugin:<id>` (external upscaler). |
| `[scaler] preset` | `"balanced"` | Neural tile budget: `low-cost` (25%), `balanced` (40%) or `quality` (50%). |
| `[scaler] sharpness` | `4.0` | RCAS sharpness on the EASU baseline (`0..20`, `0` = maximum). |
| `[scaler] detail_gain` | `1.0` | Neural residual gain before blending (`0..4`). |
| `[scaler] neural_sharpen` | `0.0` | Masked unsharp inside neural tiles only (`0..4`; `0` = off). |
| `[scaler] flicker_weight` | `0.0` | Optional temporal flicker penalty (`0` = off). |
| `[scaler] max_neural_area` | `0.06` | Fraction of frame tiles allowed neural refinement (`0..1`). |
| `[scaler] tile_size` | `16` | Neural tile size in low-res pixels (multiple of 8 in `8..256`). |
| `[scaler] model` | `""` | Path to `model.ofg` from a downloaded public package. |
| `[scaler] gate` | `""` | Path to the matching gate JSON. |
| `[hotkeys] toggle_overlay` | `"Meta+Shift+O"` | Global overlay toggle registered by `openfg-tray`; empty disables. |
| `[hotkeys] pause_generation` | `"Meta+Shift+G"` | Global pause/resume shortcut. |
| `[hotkeys] toggle_osd` | `"Meta+Shift+F"` | Global OSD show/hide shortcut. |
| `[video] processes` | `[]` | Extra video-player process names; common players (mpv, VLC with Vulkan, etc.) are auto-detected. A per-game profile can also select video mode. |
| `[video] multiplier` | `4` | Video multiplier. |
| `[video] target_fps` | `0` | Video source-rate cap. `0` = always. |
| `[video] performance_mode` | `false` | Use half-resolution flow for video. |
| `[video] safe` | `true` | Scene-cut guard: show the current frame on a hard cut. |

Environment overrides: `OPENFG_ENABLE`, `OPENFG_GPU`, `OPENFG_CROSS_GPU`,
`OPENFG_MULTIPLIER`, `OPENFG_FILL_FPS`, `OPENFG_TARGET_FPS`, `OPENFG_MAX_PRESENTED_FPS`,
`OPENFG_PERFORMANCE_MODE`, `OPENFG_GENERATOR`, `OPENFG_PACING`,
`OPENFG_EXTRA_SWAPCHAIN_IMAGES`, `OPENFG_PRESENT_TIMING`, `OPENFG_BENCHMARK`,
`OPENFG_BENCHMARK_PATH`, `OPENFG_DEBUG`, `OPENFG_REFRESH`,
`OPENFG_NO_UI_MASK` and `OPENFG_OVERLAY`.

### Launch options

The layer reads the config file automatically. For Steam, paste overrides into
**Properties → Launch Options**; `%command%` is replaced by Steam. For other
launchers, prefix the same variables to the command.

```bash
# Disable OpenFG for one run
DISABLE_OPENFG=1 %command%

# Force enable even if the config says enabled = false
OPENFG_ENABLE=1 %command%

# Use another config file
OPENFG_CONFIG=/path/to/another-conf.toml %command%

# Cap presented frames; with 2x the source gate is 30 fps
OPENFG_MAX_PRESENTED_FPS=60 %command%

# Set a manual source gate
OPENFG_TARGET_FPS=120 %command%

# Fill the frame rate up to the display's refresh rate (here a 144 Hz display),
# generating at most the multiplier's frames per real one
OPENFG_FILL_FPS=144 %command%

# Fractional refresh lock: fill to the detected display refresh up to the
# multiplier (for example 60 fps -> 165 Hz at an average 2.75x with 4x)
OPENFG_FILL_FPS=-1 %command%

# Show real and generated frames per second over the game
OPENFG_OVERLAY=1 %command%

# Write the layer log to a file
OPENFG_LOG=/path/to/openfg.log %command%

# Pin the generator and pacing
OPENFG_GENERATOR=ffx OPENFG_PACING=capped %command%

# Record benchmark CSV/JSON to an explicit prefix
OPENFG_BENCHMARK=1 OPENFG_BENCHMARK_PATH=/tmp/openfg-bench/run %command%

# Force debug logging
OPENFG_DEBUG=1 %command%
```

The control panel's **Launch options** button generates one line from the
current controls, including the generator and pacing, and copies it with one
click.

`DISABLE_OPENFG=1` wins over everything. If display detection fails, add
`OPENFG_REFRESH=165`. Startup settings (GPU, generator, performance mode,
swapchain options and scaler config) are read when the application starts;
saving the live generation settings (multiplier, fill target, activation gate
targets/cap and overlay options) also syncs them to an active game and the
layer re-reads those fields from `conf.toml` for running processes. The control
panel has the same examples behind **Launch options**.

### Pacing, HDR and cross-GPU

- **Pacing.** `max_presented_fps = -1` is the low-latency setting: it stops
  generation when `source fps × multiplier` would exceed the detected display
  refresh. The layer reads the active DRM mode; set `OPENFG_REFRESH` if the
  sandbox hides `/dev/dri/card*`.
- **Multiplier.** 2x has the lowest added delay. Generated frames are shown
  before the current real frame, so 3x/4x add more display delay.
- **Cross-GPU.** Same-vendor only. It removes work from the render card but
  adds two DMA-BUF copies and cross-device semaphore round-trips; it was
  slower than same-GPU in Helldivers 2 (119 vs 134 fps).
- **HDR.** 10-bit and HDR swapchains use the RGBA16F path. FidelityFX optical
  flow decodes HDR10 PQ and scRGB luma using the swapchain colour space and
  `VkHdrMetadataEXT` when present, but interpolation/thresholds remain in code
  values, not linear light.

## Backends

| Generator | What it is | Notes |
|---|---|---|
| `ffx` | AMD FidelityFX Optical Flow, 8×8 block field | Default. Fastest, includes the static-UI mask. Falls back to `flow` when unsupported. |
| `flow` | OpenFG's dense optical flow (hierarchical LK) | Compatibility path. Same static-UI mask as FFX; reverse-flow modes do not use it. |
| `blend` | Linear A/B blend | Comparison baseline. |
| `hold` | Repeat the current frame | Comparison baseline. |
| `off` | Layer loaded, no generation | Latency baseline. |

For normal play, use `ffx`. `flow` is the fallback/alternative; `blend` and
`hold` are comparison baselines, and `off` is for timing.

All backends use the same photo-consistency interpolation and visibility
weighting. FidelityFX replaces only the per-pixel flow estimator. See
[docs/FFX.md](docs/FFX.md) for the pass sequence, measurements and licensing.

## Performance

Synthetic 1440p scenes, 100 `fg-lab` iterations, RX 7900 XT:

| Backend | Pan ms | Pan dB | Zoom dB | Occlude dB | Ghost dB | Ghost excess |
|---|---:|---:|---:|---:|---:|---:|
| `flow` | 1.71 | 33.87 | 31.14 | 21.33 | 26.56 | **1.904** |
| `flow` performance | 0.99 | 33.84 | 31.23 | 21.32 | 26.57 | **1.901** |
| `ffx` | 0.90 | 33.17 | 31.94 | 21.18 | 26.59 | 1.922 |
| `ffx` performance | 0.48 | 33.00 | 31.80 | 21.17 | 26.55 | 1.951 |

Both timings include the static-UI mask. FFX is about 1.9–2.1× faster and
still leads on zoom (+0.8 dB) and static (+0.3 dB) scenes; the repaired dense
flow now leads on pan (+0.7 dB), occlusion (+0.15 dB) and ghost excess. The
flow path uses normalized-luma LK regularisation/determinant scaling and
out-of-bounds border handling; see [docs/FFX.md](docs/FFX.md) for the exact
change and the GravityMark reference-pair results.

Real-world reference points:

- Monster Hunter Wilds, 1440p max, FFX: 75–98 app fps → 123–145 presented fps,
  ~1.2–1.5 ms layer overhead, 4-minute capture with no faults.
- Helldivers 2: cross-GPU 119 fps vs same-GPU 134 fps.
- mpv/gpu-next, 24 fps H.264 at 4x: ~96 presented fps. Scene-cut guard moved
  a hard cut from 12.21 dB (blend) to 99 dB (current frame).
- Present-latency measurements and caveats: [docs/LATENCY.md](docs/LATENCY.md).

## Roadmap

Near term (layer and control panel):

- [x] Per-game profiles: process-named full configs, GUI save dialog.
- [x] Status tray: atomic layer status JSON, generating/idle/stale icon and
      autostart.
- [x] Live runtime control, translucent OSD, tray overlay/pause actions and
      user-assignable GlobalShortcuts portal hotkeys.
- [x] Click-to-window live attach, automatic saved-games list and right-click
      per-game/video profile setup; activation gate on/off toggle.
- [x] Removed the manual `[processes]` application filter; auto-start is now
      driven by saved games, detected video players and profiles.
- [x] Automatic video-player detection, video profile defaults and per-game
      video mode; non-Vulkan windows are rejected with a clear message.
- [x] Customizable in-game overlay bar: position, margin, opacity, scale,
      built-in fonts, detail level and selectable items with live apply;
      stable idle/restart rendering.
- [x] Single-instance control panel with OSD child/command routing and clean
      OSD close/reopen lifecycle.
- [x] Overlay hardening: graphics-queue fallback and automated layout,
      theme parsing and rendering tests.
- [ ] Vulkan validation-layer smoke pass (layer not installed in the current
      environment).
- [x] CLI runtime parity: attach/detach and overlay layout/theme commands in
      `openfg-cli control`.
- [x] Profile templates, overlay layout/theme fields in the profile editor
      and shareable profile export/import (`.openfg-profile.json`).
- [x] Local diagnostics/support bundle with file preview, optional
      config/log/benchmark inclusion, redaction options and SHA-256 manifest.
- [x] Optional read-only Steam/Proton library scan for saved-game process
      discovery with confirmation-only adds and anti-cheat warnings.
- [ ] Saved-game/profile polish: migrate legacy include-list entries (or
      offer automatic profile creation).
- [x] Overlay extras: single-line compact bar/preset, user-made theme files,
      frametime graph and p50/p95/p99/jitter/ratio/1%/0.1% low telemetry
      items; dynamic visual preview in the control panel and profile editor.
- [ ] More overlay extras: custom TTF fonts, item ordering/per-item detail
      and optional GPU/CPU metrics.
- [x] Benchmark/telemetry mode: live p50/p95/p99, 1%/0.1% lows, jitter,
      overhead, per-mode buckets, CSV/JSON export and partial checkpoints.
- [x] Fractional adaptive pacing: auto display-refresh fill target, clamped
      fractional fill, fill-aware gate with hysteresis, bounded deferred
      credit and a Refresh fill preset.
- [x] Read-only DRM VRR capability/enabled detection in status, benchmark
      metadata and UI; fixed-refresh cadence hint is suppressed under VRR.
- [ ] Auto-tune the gate and multiplier from display refresh and frame time.
- [ ] Reduce start/stop churn and improve frame pacing.
- [ ] HDR and automatic VRR-aware pacing policies.
- [ ] Compatibility profiles: community-tested per-game recommendations.

Packaging and QA:

- [x] Add `scripts/uninstall-local.sh` (preserves user data by default,
      `--purge` removes config/state/runtime data).
- [ ] Validate on NVIDIA, Intel and RDNA1/RDNA2; HDR/10-bit swapchains,
      multi-monitor, Wayland/X11 and separate present queue families.
- [x] `openfg-cli doctor` installation/config/layer/profile/status check and
      `0.2.0` version bump.
- [ ] Publish AUR and Flatpak packages; verify `packaging/PKGBUILD` in a clean
      chroot/container.

Companion scaler:

- [x] PipeWire ScreenCast capture (window/monitor), DMA-BUF import,
      shared-memory fallback, restore-token persistence.
- [x] FSR1 EASU/RCAS and SDL3 windowed/fullscreen presentation.
- [x] Headless capture/present, RGBA dump and GPU pass timestamps.
- [x] Click-through, non-focusable Wayland and X11 overlay, plus fullscreen
      `--monitor` selection (X11 and Wayland).
- [x] Native `--filter passthrough` reference.
- [x] Real-game window validation and focus/keyboard/click-through check
      (user-verified on Spyro/KWin Wayland; 164.8 fps over 197 s); broader
      capture-overhead comparisons remain.
- [x] Gamescope-style nested-compositor backend prototype (parked,
      developer-only, not installed by default): Gamescope 3.17.4 patch
      (`tools/scaler-gamescope/gamescope-3.17.4-openfg.patch`) and
      `libopenfg_gamescope_upscaler.so` adding `--filter openfg` with the
      OpenFG hybrid upscaler, EASU/RCAS baselines (any output ratio),
      full-frame `.ofg` v1 neural upscaling, external `plugin:<id>` support
      over the CPU RGBA8 bridge, tuning options, dedicated queue, preemptive
      upscaling, deferred cross-frame hybrid gate selection, an output-image
      ring, screenshot/PipeWire stream integration and explicit Control/CLI
      Backend selection (`auto` uses the standalone overlay). The
      stock-Gamescope Vulkan-layer spatial upscaler was assessed in
      `docs/SCALER.md` and is not a drop-in solution today; asynchronous plugin
      scheduling and an upstreamable generic Gamescope hook remain follow-up
      work.
- [x] Pipelined DMA-BUF capture with explicit `SPA_DATA_SyncObj` timeline
      acquire/release synchronization (with fallback).
- [ ] Configurable aspect policy and further integer-scale polish.
- [ ] HDR and VRR in the capture/present path.
- [x] ~~Neural spatial v0 runtime: zero-copy Vulkan backend, optional ncnn
  validation path.~~
- [x] Vulkan 31-feature tile-gate pass, cached and optimized to 0.67-0.72 ms GPU
  at 720p/60 tiles; validated against the fixed vector and the 60-tile C++
  reference.
- [x] Runtime hybrid: legacy 31-feature gate path plus current fine-grid
  v7 x2/x3/x4 residual hybrid (16px tiles, DCT detail attention, motion/heavy-pan
  scheduling, optional flicker deadzone, `--detail-gain`/`--neural-sharpen`
  tuning and EASU bit-exact fallbacks); validated on live Spyro and
  GravityMark sequences.
- [x] FP16 packed-weight, 2x1-pixel register-tiled direct-convolution kernel
  for the tiled hybrid (GravityMark x2/x3/x4 GPU p50 2.74/1.23/1.29 ms;
  FP32 fallback 4.40/1.89/1.92 ms), with further kernels (progressive halo,
  Winograd/cooperative matrix) and a model plugin API (external upscaler and
  frame-generator plugin ABIs now available; see [docs/PLUGINS.md](docs/PLUGINS.md))
  remaining iterations.
- [ ] Real-capture v1 model and broader game evaluation.
- [ ] Measure capture-to-present latency against native and Lossless Scaling.
- [ ] Capture/display path for non-Vulkan video players such as VLC 3, or a
      player-plugin integration with PTS-aware cadence.

Research:

> The neural frame-generation/training lane is parked for now; these items
> remain listed for later rather than active near-term work.

- [ ] Neural frame generation: small flow/interpolation model vs FFX flow.
- [ ] Capture-based temporal approximation: recurrent upscaler with estimated
      flow and history, without engine motion vectors or depth.
- [ ] Training pipeline: local high-fps captures, held-out-game evaluation and
      synthetic data.
- [ ] Compare upscale -> frame-gen against frame-gen -> upscale for quality and
      latency.
- [ ] Publish models, training code and evaluation scripts on Hugging Face.

Benchmarks:

- [x] Offline `scaler-lab` v0: synthetic/real pairs, nearest/bilinear/bicubic/
      Lanczos, PSNR/SSIM and CSV reports.
- [x] FSR1 EASU/RCAS baseline in `scaler-gpu` (Vulkan; ~0.14 ms EASU,
      ~1.4 ms EASU+RCAS at 1440p).
- [x] EASU/RCAS backends in `scaler-lab` via `--backend` and `--scaler-gpu`.
- [x] `openfg-scaler` capture-to-present and per-pass GPU timestamps.
- [x] Neural backend in `scaler-lab`; public synthetic 2x candidate packaging
  and portable gate under `openfg-models/`.
- [ ] Real-game neural quality evaluation of the public synthetic candidate.
- [ ] LPIPS/DISTS/VMAF, temporal metrics and HUD-region crops.
- [ ] Real-game window capture matrix and capture-overhead study.

Needs engine integration:

- [ ] True temporal upscaler with motion vectors, depth, jitter and masks.

A layer cannot reliably obtain motion vectors and depth from VKD3D without
game cooperation. Heuristic buffer detection or injection is fragile and can
trip anti-cheat, so the engine-data path is parked until a game or engine
partner wants the integration. The capture-based approximation is a separate
research item with a lower ceiling.

## HUD ghosting

Frame interpolation warps the whole image, including screen-locked HUD text.
The static-UI mask detects high-contrast detail that is identical in both
source frames, dilates the block mask, and samples it at the output and at both
warped source positions. Over that area the interpolator uses the unwarped
frame pair, so text stays sharp and its ghost halo disappears.

The detector uses a sparse prefilter followed by a dense 8x8 grid. The dense
grid is what catches alpha-blended HUD text: with a moving background, only
part of an anti-aliased glyph edge is unchanged between frames, and a sparse
grid can miss every unchanged pixel in a thin glyph.

The mask covers static text on both the `ffx` and `flow` backends. Moving or
animated UI can still ghost; the experimental reverse-flow modes
(`OPENFG_BIDIRECTIONAL`, `OPENFG_OCCLUSION`) keep the legacy per-pixel guard.
Disable the mask for A/B testing with `OPENFG_NO_UI_MASK=1`. Regression tests:
`tools/hud_bench.py` (opaque text) and `tools/hud_alpha_bench.py` (75% text
opacity); both accept `--generator flow|ffx`.

## GPU support

| Setup | Requirements | Status |
|---|---|---|
| **Same-GPU** | Vulkan 1.2+, compute queue, timeline semaphores, `VK_KHR_synchronization2`, external memory/semaphore FD (OpaqueFd), R8_UNORM/R16G16_SFLOAT storage | RDNA3 tested. RDNA2/RDNA1, NVIDIA Turing+ and Intel Arc are expected; run the probe. |
| **Cross-GPU** | The above plus DMA-BUF export, both cards on the same vendor driver | Dual RX 7900 XT tested. Mixed AMD/NVIDIA/Intel is unsupported. |
| **FidelityFX** | Compute subgroups (basic/arithmetic/quad), R8_UINT/R16G16_SINT/R32_UINT-atomic storage | Default on capable GPUs; otherwise logs and falls back to `flow`. |

`openfg-gpu-probe` creates real 64×64 same-GPU and cross-GPU contexts and is
authoritative:

```sh
openfg-gpu-probe
```

See [docs/GPU-SUPPORT.md](docs/GPU-SUPPORT.md) for the vendor matrix and the
mixed-vendor semaphore limitation.

## Video

Use a Vulkan-presenting player with video profile defaults:

```toml
[video]
processes = []   # optional extra player names; common players auto-detect
multiplier = 4
target_fps = 0
performance_mode = false
safe = true
```

```sh
mpv --no-config --vo=gpu-next --gpu-api=vulkan --gpu-context=waylandvk \
    --hwdec=auto-safe /path/to/video.mkv
```

mpv and other common Vulkan video players are detected automatically and use
the video profile; saved video entries can also get a per-game video profile
from the Games context menu. VLC 3 uses OpenGL and cannot be hooked by the
Vulkan layer (a Vulkan-output player is required).

4x is the useful video setting: 24 fps becomes ~96 presented fps before display
pacing. `max_presented_fps = -1` leaves 50/60 fps material native instead of
multiplying it past the display refresh.

Known video limits: no PTS-aware cadence, HDR10 PQ is interpolated in code
values, and moving subtitles can ghost. See [docs/VIDEO.md](docs/VIDEO.md).

## Testing and benchmarks

```sh
ctest --test-dir build --output-on-failure

# Generate the 1440p synthetic scenes once; the raw files are not committed.
python3 tools/testdata/gen_frames.py --width 2560 --height 1440

python3 tools/bench.py --gpu auto --iterations 100 --generator ffx
python3 tools/ghost_bench.py --scene ghost --generator ffx
python3 tools/hud_bench.py --gpu auto
python3 tools/hud_alpha_bench.py --gpu auto
python3 tools/tile_bench.py --width 2560 --height 1440

# Summarise one or more layer logs
python3 tools/openfg-report.py raw/*.log --detail

# Live benchmark mode (or set benchmark = true / OPENFG_BENCHMARK=1)
openfg-cli control benchmark on
# CSV and JSON are written to $XDG_STATE_HOME/openfg/benchmark/
# or the configured benchmark_path; see docs/BENCHMARK.md
```

Scaler checks:

```sh
# Headless self-test and dump (test pattern, no portal)
./build/openfg-scaler --headless --source test --static \
  --input 640x360 --output 1280x720 --frames 1 \
  --dump /tmp/scale-out.rgba --dump-input /tmp/scale-in.rgba

# Window capture (portal; select the game, not the scaler)
./build/openfg-scaler --source pipewire --capture window \
  --input 1920x1080 --crop 1920x1080+0+28 \
  --output 2560x1440 --fullscreen --sharpness 4

# Forget the saved portal permission
rm -f ~/.local/state/openfg/portal-window-token
# (--forget-token also clears it at the start of the next capture)
```

The standalone `scaler-gpu` harness runs FSR1 EASU/RCAS on raw RGBA and reports
GPU time:

```sh
./build/scaler-gpu --input low.rgba --output high.rgba \
  --width 1280 --height 720 --out-width 2560 --out-height 1440 \
  --filter easu+rcas --iterations 10
```

The interpolation harness (`fg-lab`) takes two raw RGBA frames and reports
PSNR and GPU time:

```sh
./build/fg-lab --a A.rgba --b B.rgba --gt GT.rgba --out out.rgba \
  --width 2560 --height 1440 --t 0.5 --gpu auto
```

The benchmark and plotting scripts need `numpy`, `Pillow`, `scipy` and
`matplotlib` (`python3 -m pip install -r tools/requirements.txt`). They
default to `flow` so old comparisons stay comparable; pass `--generator ffx`
for the shipped default.

`hud_bench.py` builds a 48-pixel pan with static text and requires at least a
50% reduction in halo ghost energy with the mask enabled. Current run: 95.6%
reduction, +2.61 dB. `hud_alpha_bench.py` repeats it with 75% text opacity:
94.7% at 720p and 91.3% at 1440p.

Layer configuration options, expected output and the reporting checklist are
in [docs/TESTING.md](docs/TESTING.md). CI builds with clang and gcc
(`-Werror`) on Ubuntu 24.04, with the optional SDL3/PipeWire/Wayland
dependencies absent, runs the config/status/control tests, smoke-tests the CLI
and checks the Python syntax. The full capture/present path is tested locally on
Wayland.

## Build and install

Requirements: C++20 compiler, CMake 3.20+, Ninja, `glslc` (shaderc),
`glslangValidator` (glslang), Vulkan headers (vendored) and Python 3 for
shader embedding. The scaler's optional dependencies are SDL3 (window
presenter), `libpipewire-0.3` + `dbus-1` (capture), `wayland-client`
(mouse click-through) and `ncnn` (optional neural validation backend); a build
without them is headless/test-pattern only. The native `.ofg` neural path
needs only Vulkan; ncnn is required only for `.param` models.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"

# per-user, no root; builds, installs and runs the basic checks
scripts/install-local.sh
# skip GUI files/desktop entries:
scripts/install-local.sh --no-gui
# custom prefix or build directory:
scripts/install-local.sh --prefix "$HOME/.local" --build-dir build

# remove the per-user install (keeps config/state; --purge removes them too)
scripts/uninstall-local.sh
# scripts/uninstall-local.sh --purge

# or system-wide
sudo cmake --install build --prefix /usr/local
```

The build produces:

- `libopenfg-layer.so` and the implicit-layer manifest
- `openfg-cli`, `openfg-gpu-probe`, `fg-lab`, `scaler-gpu`
- `openfg-scaler` (headless without SDL3/PipeWire; full capture/present with
  them)
- optional `openfg-gui`, `openfg-tray` and `openfg-osd` (PySide6; global
  shortcuts also use `python-dbus` and `python-gobject` when available)

Arch/CachyOS users can build `packaging/PKGBUILD` with `makepkg -si`; the
package installs the layer, tools, scaler, GUI helpers and desktop entries via
CMake. AUR and Flatpak packages are not published yet.

## Limitations

- The static-UI mask covers only screen-locked text (on both `ffx` and
  default `flow`); moving or animated UI can still ghost.
- Mixed-vendor cross-GPU is unsupported; the timeline-semaphore handoff uses
  driver-private `OPAQUE_FD` handles.
- Video is limited to Vulkan-presenting players. PTS-aware cadence, linear-light
  HDR and moving-subtitle masking are still open.
- The present queue and blit commands must share a queue family. Separate
  present queue families fall back to passthrough.
- Extra swapchain images are requested for non-sRGB swapchains by default
  (`extra_swapchain_images = "auto"`). On sRGB swapchains the layer reserves
  hidden extra images and keeps `vkGetSwapchainImagesKHR` and
  `vkAcquireNextImageKHR` at the application's requested visible count and
  indices, so native Vulkan games such as Path of Exile 2 do not see their
  swapchain count change while 3x/4x and fill still have spare images. Hidden
  images need timeline semaphores and a present queue; if unavailable the
  layer falls back to the app's image count. Set
  `extra_swapchain_images = "always"` to expose extra images directly, or
  `"never"` to leave the application's count everywhere.
- Extra swapchain images are acquired with a zero timeout; a frame is shown
  without interpolation when no image is free. This avoids blocking the
  application's event loop on Wayland.
- RDNA2/RDNA1, NVIDIA and Intel are expected to meet the Vulkan requirements
  but have not been validated on real hardware here.
- The companion scaler has no real-game window validation yet. PipeWire
  window capture adds compositor overhead; 1080p is a performance mode, not a
  quality mode, and 720p is visibly soft on high-detail content.
- Click-through and non-focusable overlay behavior are implemented on both
  Wayland and X11; Wayland click-through and game focus were verified by the
  user in a live Spyro session, while X11 was verified via the input-shape
  inspection.
- The scaler supports pipelined DMA-BUF capture with explicit
  `SPA_DATA_SyncObj` timeline acquire/release sync (with fallback) and
  `--monitor` fullscreen selection, but does not support HDR/VRR yet.
- The native neural v0 runtime is ~7 ms p50 at 720p -> 1440p, still about 3x
  the PyTorch/MIOpen proxy, and 1080p -> 4K is ~15 ms (below 60 fps). The
  EASU + selective-neural hybrid measured ~4.7 ms p50 total at a 40% tile
  budget on the test pattern. The proxy v1 weights are local-only, the model
  is 2x, and HUD SSIM is slightly below Lanczos. The public synthetic candidate
  is for integration and pretraining evidence, not a real-game quality claim;
  its optional frame abstention gate is also synthetic-only and unvalidated on
  real games. The ncnn `.param` path is validation-only.
- Input-to-photon latency is not measured; only present latency and generator
  cost are.
- Live runtime control is per active process via
  `$XDG_STATE_HOME/openfg/control` (default `~/.local/state/openfg/control`);
  generator, performance mode, GPU selection and HUD-mask toggles still need a
  restart. Global hotkeys require `openfg-tray` with the GlobalShortcuts
  portal and python-dbus/python-gobject; the OSD is a normal Qt window, so a
  compositor with an exclusive fullscreen bypass may hide it until the game
  is borderless/fullscreen-windowed.
- Overlay fonts are the built-in bitmap `pixel` and `compact` faces; loading
  arbitrary TTF fonts is not implemented. Live layout overrides are applied by
  the control panel's **Apply layout to active game** button; editing
  `conf.toml` by hand applies on the next game launch.
- Click-to-window picking uses KWin's `queryWindowInfo` on KDE Wayland; other
  desktops fall back to a list of running Vulkan processes with the layer
  loaded. Selected windows that do not have the layer loaded are rejected
  immediately; non-Vulkan apps such as VLC 3/OpenGL cannot be captured by a
  Vulkan layer (use mpv `--vo=gpu-next --gpu-api=vulkan` for video). A window
  picker left waiting blocks KWin window selection until the user clicks or
  cancels with Esc/right click.
- The backend's Vulkan device/instance is intentionally leaked at process exit:
  destroying it while the application device still has imports can hang RADV.
  Per-swapchain resources are still destroyed.

## Documentation

| Document | Contents |
|---|---|
| [docs/OPENFG-WHITEPAPER.md](docs/OPENFG-WHITEPAPER.md) | Full design and implementation paper |
| [docs/FFX.md](docs/FFX.md) | FidelityFX backend, static-UI mask, measurements, licensing |
| [docs/GPUOPEN.md](docs/GPUOPEN.md) | AMD GPUOpen suite audit, licences and integration candidates |
| [docs/VISION-RESEARCH.md](docs/VISION-RESEARCH.md) | Own-flow/FX review, DLSS5/JEPA/RIFE options and licensing |
| [docs/GPU-SUPPORT.md](docs/GPU-SUPPORT.md) | Vulkan requirements, vendor matrix, cross-GPU limitation |
| [docs/LATENCY.md](docs/LATENCY.md) | Pacing modes, measured latency, generator cost |
| [docs/TESTING.md](docs/TESTING.md) | Install checks, test matrix, reporting checklist |
| [CONTRIBUTING.md](CONTRIBUTING.md) | Build/test workflow, licensing rules and pull-request checklist |
| [docs/VIDEO.md](docs/VIDEO.md) | mpv setup, scene-cut guard, video limitations |
| [docs/OVERLAY.md](docs/OVERLAY.md) | Overlay layout, items, single-line preset and user themes |
| [docs/THEMING.md](docs/THEMING.md) | Authoring guide for user-made overlay themes |
| [docs/REPORTING.md](docs/REPORTING.md) | Layer-log metrics and `openfg-report` |
| [docs/BENCHMARK.md](docs/BENCHMARK.md) | Live benchmark/telemetry mode, CSV/JSON fields and methodology |
| [docs/MODEL-CONTRACT.md](docs/MODEL-CONTRACT.md) | Neural model package and fixed test-vector contract |
| [docs/SCALER.md](docs/SCALER.md) | Companion scaler architecture, capture backends, upscaler interfaces |
| [tools/scaler-lab/DATASET.md](tools/scaler-lab/DATASET.md) | scaler-lab dataset schema and capture protocol |

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) for the build and test commands,
licensing rules and the pull-request checklist. Bug reports and hardware test
reports are welcome via issues; [docs/TESTING.md](docs/TESTING.md) has the
layer reporting checklist.

## License

MIT. See [LICENSE](LICENSE) and [THIRD_PARTY.md](THIRD_PARTY.md). FidelityFX
Optical Flow is AMD MIT-licensed code; keep the notices under
`share/licenses/openfg/ffx/` when redistributing binaries.
