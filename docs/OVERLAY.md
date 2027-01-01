# In-game overlay

The OpenFG layer draws an optional diagnostic overlay directly over the game
swapchain. It is configured in `[overlay]` in `conf.toml`, can be toggled live
from the OSD/tray/hotkey/control file, and layout changes can be applied to an
active game from the control panel.

## Layout

```toml
[overlay]
position = "bottom-left"   # top/middle/bottom + left/center/right
margin = 0                 # pixels; 0 = automatic from text size
opacity = 90               # whole panel opacity 0..100
size = 0                   # 0 = automatic, or 1..4 bitmap scale
font = "pixel"             # "pixel" (5x7) or "compact" (3x5 uppercase)
detail = "normal"          # "compact", "normal" or "detailed"
theme = "default"          # user theme id/path; default = neutral black/white
single_line = false        # join text items with " | " instead of stacking
items = ["fps", "mode", "state"]
```

Each selected item contributes one text line in stacked mode, or one segment
in **single-line compact** mode. The **Compact one-line preset** in the control
panel sets single-line layout, compact detail/font, 2x size and
`fps,frametime,overhead,low1,p99`.

## Items

| Item | Shows |
|---|---|
| `fps` | Real + generated = total FPS summary |
| `real_fps`, `gen_fps` | Real or generated frame rate |
| `frametime` | Current real frame interval in ms |
| `p50`, `p95`, `p99` | Rolling median, p95 and p99 real frame time |
| `jitter` | Mean absolute change between recent real frame intervals |
| `ratio` | Effective presented/app ratio and generated percentage |
| `low1`, `low01` | Rolling 1% and 0.1% low FPS |
| `mode` | Multiplier, generator/quality, pacing, cross-GPU, video-safe, VRR state |
| `state` | Generating/running/idle/paused |
| `fill` | Fill target (explicit, auto/display refresh, or off) |
| `gate` | Start-below threshold and max-presented cap |
| `overhead` | Layer present-path overhead in ms |
| `graph` | Recent real-frame-time line graph below the text |

The `p50`/`p95`/`p99`, `jitter`, `ratio`, `low1` and `low01` values use the
same rolling definitions as benchmark mode: a 1% or 0.1% low is the average of
the slowest 1%/0.1% real frames converted to FPS, computed over the recent
frame window. Before enough samples exist the percentile/jitter/low items show
`--`. `graph` has no text segment; it reserves a small area for a thin line
graph, auto-scaled between the shortest and longest frame in the visible
window (flat timings sit on the baseline; longer frames climb upward) with no
dot markers over the line.

The control panel's **In-game overlay** section and the per-game profile
editor both include a live visual preview. It paints a mock game frame with
the selected font, scale, anchor, margin, opacity, item list, detail wording,
single-line layout, theme palette and graph line, and updates immediately as
any control changes.

## User-made themes

OpenFG ships only the neutral default palette (black box, white text). Themes
are user files so anyone can share their own style without rebuilding OpenFG.
Put a `.toml` file in `$XDG_CONFIG_HOME/openfg/themes/` (default
`~/.config/openfg/themes/`) or set `OPENFG_THEMES_DIR`, then pick it in the
control panel's **Theme** list or `[overlay] theme = "my-theme"`. The full
guide, examples and troubleshooting are in [THEMING.md](THEMING.md).

Live changes use the control file fields `overlay_theme` and
`overlay_single_line`; the control panel's **Apply layout to active game**
writes them for the current process. Theme files can also be inspected from
the CLI: `openfg-cli themes` lists available themes, `openfg-cli themes path`
prints the folder and `openfg-cli themes check ID_OR_PATH` validates one.
Themes are read-only overlay styling and never touch the game or DRM state.

Queue fallback: if the application's present queue family lacks graphics
support, the overlay is skipped (normal presentation continues) and a debug
log line is written instead of attempting a render pass on that queue.

## Limits

- Fonts are the built-in bitmap `pixel` (5×7) and `compact` (3×5 uppercase)
  faces; loading arbitrary TTF fonts is not implemented.
- Live layout overrides are applied by the control panel's **Apply layout to
  active game** button (or the runtime control file); editing `conf.toml` by
  hand applies on the next game launch.
