# Making overlay themes

OpenFG ships only one neutral palette (a black box with white text). There is
no built-in theme gallery: a theme is just a small `.toml` file you can write,
edit and share. Nothing in a theme file can run code or affect the game.

## Where themes live

- Create a folder at `$XDG_CONFIG_HOME/openfg/themes/` (default
  `~/.config/openfg/themes/`).
- Each `*.toml` file in that folder is a theme. The **file name without
  `.toml`** is the theme id, for example `my-theme.toml` has id `my-theme`.
- Set `OPENFG_THEMES_DIR=/some/folder` to use a different folder for one
  process/session.
- You can also put an explicit path in `[overlay] theme`, including a
  `~/...` path.

OpenFG reads the themes folder with the same config directory as `conf.toml`.
In the control panel, **In-game overlay → Theme** lists available themes;
use **Refresh** after adding a file and **Folder…** to open the directory.
The preview box uses the theme's `background` and `text` colors immediately;
the `graph` color appears in the in-game frame-time line graph.

## File format

```toml
# Optional display name shown in the control panel; defaults to the file name.
name = "Night Shift"

# Colors are six or eight hex digits.
background = "#0d1117cc"
text = "#f0f3f6ff"
graph = "#7ec699ff"
```

The optional `[theme]` header is accepted if you prefer sections:

```toml
[theme]
name = "Night Shift"
background = "#0d1117cc"
text = "#f0f3f6ff"
graph = "#7ec699ff"
```

| Key | Default | Meaning |
|---|---|---|
| `name` | file name | Optional label in the control panel. |
| `background` | `#000000ff` | Panel background color and alpha. |
| `text` | `#ffffffff` | Overlay lettering color and alpha. |
| `graph` | `#ffffffff` | Frame-time line graph color and alpha. |

Missing keys keep their defaults. Unknown keys or bad colors make the file
invalid; OpenFG logs a warning and falls back to the neutral default palette.

### Color and alpha format

- `#RRGGBB` is an opaque color (alpha `ff`).
- `#RRGGBBAA` adds an alpha byte, where `00` is fully transparent and `ff` is
  opaque.
- The overlay's global `[overlay] opacity` (0–100%) multiplies the per-pixel
  alpha on top of these colors.

For example, `background = "#0d1117cc"` is a mostly-opaque dark blue-grey box
(about 80% alpha), while `background = "#00000000"` makes the box fully
transparent and leaves only the text/graph. `text = "#ffd166ff"` gives warm
amber lettering, and `graph = "#ff6b6bff"` gives a red error/spike line.

## Selecting a theme

1. Save the file in the themes folder.
2. In the control panel open **In-game overlay**, press **Refresh**, choose
   the theme in **Theme**, then use **Apply layout to active game** to apply
   it live or **Save** to persist it for future launches.
3. Or edit `conf.toml` directly:

   ```toml
   [overlay]
   theme = "my-theme"
   ```

A per-game profile can have its own `[overlay] theme`, so different games can
use different palettes. For live control from the OSD/control file the key is
`overlay_theme = my-theme`.

From a terminal, `openfg-cli themes` lists the default and user themes,
`openfg-cli themes path` prints the themes folder, and
`openfg-cli themes check my-theme` (or a file path) validates a theme with the
same parser and defaults the layer uses.

The layer reloads a theme when the selected theme changes or when the
application starts. If you edit a theme file while it is already selected,
reselect it (select another theme and back, or Apply live after changing the
selection) or restart the game to reload the new colors.

## Example: transparent box with a colored graph

```toml
name = "Minimal"
background = "#10151c00"
text = "#e6edf3ff"
graph = "#7ee787ff"
```

## Example: warm high-contrast theme

```toml
name = "Amber"
background = "#241a0bdd"
text = "#ffe2a8ff"
graph = "#ff8c42ff"
```

## Troubleshooting

- Check the layer log (`debug = true`, or stderr) for lines like
  `overlay theme: /path/to/theme.toml: cannot open theme; using the default
  palette`.
- Make sure values are quoted strings (`name = "My Theme"`), colors start with
  `#`, and only `name`, `background`, `text`, `graph` and the optional
  `[theme]` section are present.
- Theme files are user configuration; they are not installed with OpenFG and
  are not copied into profiles automatically beyond the selected theme id.
