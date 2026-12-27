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
| `p99` | Rolling p99 real frame time |
| `low1`, `low01` | Rolling 1% and 0.1% low FPS |
| `mode` | Multiplier, generator/quality, pacing, cross-GPU, video-safe, VRR state |
| `state` | Generating/running/idle/paused |
| `fill` | Fill target (explicit, auto/display refresh, or off) |
| `gate` | Start-below threshold and max-presented cap |
| `overhead` | Layer present-path overhead in ms |
| `graph` | Recent real-frame-time sparkline below the text |

The `p99`, `low1` and `low01` values use the same rolling definitions as
benchmark mode: a 1% or 0.1% low is the average of the slowest 1%/0.1% real
frames converted to FPS, computed over the recent frame window. Before enough
samples exist the items show `--`. `graph` has no text segment; it reserves a
small sparkline area and stretches the newest frame intervals across it.

## User-made themes

OpenFG ships only the neutral default palette (black box, white text). Themes
are user files so anyone can share their own style without rebuilding OpenFG:

- Put a `.toml` file in `$XDG_CONFIG_HOME/openfg/themes/` (default
  `~/.config/openfg/themes/`) — or set `OPENFG_THEMES_DIR` to another folder.
- Select it by filename stem in `[overlay] theme = "my-theme"` or from the
  control panel's **Theme** list (use **Refresh** after adding files, or
  **Folder…** to open the directory).
- An explicit path or `~/...path.toml` also works in `theme`.

Example `~/.config/openfg/themes/my-theme.toml`:

```toml
# Display name shown in the control panel (optional).
name = "Night Shift"

# Colors are #RRGGBB or #RRGGBBAA (RRGGBBAA lets the box be more transparent
# than the text; the overlay's global opacity still applies on top).
background = "#0d1117cc"
text = "#f0f3f6ff"
graph = "#7ec699ff"
```

Only `name`, `background`, `text` and `graph` are recognized (optional
`[theme]` section is allowed). Missing keys keep the default value; invalid
files fall back to the default palette and log a warning. Live changes use the
control file fields `overlay_theme` and `overlay_single_line`; the control
panel's **Apply layout to active game** writes them for the current process.
Themes are read-only overlay styling and never touch the game or DRM state.

Queue fallback: if the application's present queue family lacks graphics
support, the overlay is skipped (normal presentation continues) and a debug
log line is written instead of attempting a render pass on that queue.
