# Configuration reference

The layer reads `$XDG_CONFIG_HOME/openfg/conf.toml` (default `~/.config/openfg/conf.toml`). `OPENFG_CONFIG` overrides the path. See [OVERLAY.md](OVERLAY.md) for overlay layout/items and [THEMING.md](THEMING.md) for themes.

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
| `[overlay] theme` | `"default"` | Neutral default palette, a user theme id from the themes folder, or a theme file path. See [THEMING.md](THEMING.md). |
| `[overlay] single_line` | `false` | Join selected text items on one line with `|` separators. |
| `[overlay] items` | `["fps","mode","state"]` | Lines to show, from `fps`, `real_fps`, `gen_fps`, `frametime`, `p50`, `p95`, `p99`, `jitter`, `ratio`, `low1`, `low01`, `mode`, `state`, `fill`, `gate`, `overhead`, `graph`. |
| `generator` | `"ffx"` | `ffx`, `flow`, `blend`, `hold`, `off` or `plugin:<id>` (installed external generator). |
| `performance_mode` | `false` | Half-resolution flow: cheaper, slightly softer edges. |
| `pacing` | `"adaptive"` | `adaptive` waits for a sustained drop; `capped` starts immediately. |
| `extra_swapchain_images` | `"auto"` | Extra swapchain images for 3x/4x/fill. `auto` adds visible extra images on non-sRGB swapchains and hidden extra images on sRGB swapchains (the app-visible count and acquire indices stay unchanged, fixing native games such as Path of Exile 2); `always` exposes extra images on every swapchain; `never` leaves the app's count everywhere. |
| `present_mode` | `"keep"` | `keep` leaves the application's swapchain present mode untouched. `mailbox` replaces FIFO, FIFO_RELAXED or IMMEDIATE with MAILBOX when the surface supports it; opt-in experiment for doubled-present throttling and cadence, measure tearing/latency and VRR behavior before relying on it. |
| `min_source_fps` | `0` | Minimum source fps floor: generation stops and stays off below this measured source rate (`0` = off, `1`–`240`). Useful for loading screens and heavily GPU-bound scenes. |
| `latency_governor` | `false` | Opt-in adaptive throttle: after three late generated-frame fences it reduces inserted frames (down to zero for 2x), then restores one step after 60 calm frames. Off while live behavior is tuned. |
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
`OPENFG_EXTRA_SWAPCHAIN_IMAGES`, `OPENFG_PRESENT_MODE`,
`OPENFG_MIN_SOURCE_FPS`, `OPENFG_LATENCY_GOVERNOR`, `OPENFG_PRESENT_TIMING`,
`OPENFG_BENCHMARK`, `OPENFG_BENCHMARK_PATH`, `OPENFG_DEBUG`, `OPENFG_REFRESH`,
`OPENFG_NO_UI_MASK`, `OPENFG_STATIC_BLOCK_SAD`, `OPENFG_SAD_INT16`,
`OPENFG_INPAINT`, `OPENFG_INPAINT_LO`, `OPENFG_INPAINT_HI`,
`OPENFG_INPAINT_EC`, `OPENFG_FLOW_MULTIHYP`, `OPENFG_FLOW_WIDE`,
`OPENFG_PACED_PRESENT`, `OPENFG_PACED_HOLD_MS`, `OPENFG_PRESENT_API`
(`timing`/`wait2`/`legacy` with `present_timing = true`),
`OPENFG_CROSS_PULL` (pull DMA-BUF transport with `cross_gpu = true`;
see [GPU-SUPPORT.md](GPU-SUPPORT.md)) and `OPENFG_OVERLAY`.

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

# Cross-GPU pull transport: second card pulls frames and copies on its queue
OPENFG_CROSS_GPU=1 OPENFG_GPU=0000:07:00.0 OPENFG_CROSS_PULL=1 %command%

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
- **Cross-GPU.** Same-vendor only. Push transport (default) copies on the
  render/display card and was slower than same-GPU in Helldivers 2 (119 vs
  134 fps). Pull transport (`OPENFG_CROSS_PULL=1`) moves both DMA-BUF copies
  to the second card's queue and cuts render-card copy work from 2.38 to
  0.15 ms at 1440p RGBA8 2x (8.88 to 0.72 ms at 1440p RGBA16F 4x); see
  [GPU-SUPPORT.md](GPU-SUPPORT.md) for measurements and iGPU caveats.
- **HDR.** 10-bit and HDR swapchains use the RGBA16F path. FidelityFX optical
  flow decodes HDR10 PQ and scRGB luma using the swapchain colour space and
  `VkHdrMetadataEXT` when present, but interpolation/thresholds remain in code
  values, not linear light.

## Runtime and swapchain limits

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
- `present_mode = "mailbox"` is an opt-in experiment: FIFO throttles inserted
  presents to one per refresh interval, while MAILBOX keeps the latest image.
  For explicit experiments it also replaces FIFO_RELAXED and IMMEDIATE, and is
  skipped when MAILBOX is not offered. It changes the mode the application
  requested. Keep the default `"keep"` unless comparing cadence, tearing,
  latency and VRR behavior on the target compositor.
- `min_source_fps` disables generation below the configured source rate and
  re-enables it through the normal activation gate/hysteresis when the rate
  recovers. `latency_governor` watches the fence of the previous generated
  frame: three late observations remove one inserted frame step (to zero at
  2x), and 60 calm frames restore one step. Both are off by default while
  real-game tuning is collected; debug logs report floor stops and governor
  level changes.
- The present queue and the layer's blit commands must share a queue family;
  separate present queue families fall back to passthrough.
- The backend's Vulkan device/instance is intentionally leaked at process exit:
  destroying it while the application device still has imports can hang RADV.
  Per-swapchain resources are still destroyed.
- The static-UI mask keeps static HUD text sharp on both `ffx` and default
  `flow`; moving or animated UI can still ghost. See [FFX.md](FFX.md) for the
  mask design and limits.
- HDR/10-bit swapchains use the RGBA16F path and FFX decodes HDR10 PQ/scRGB
  luma for motion estimation; interpolation and thresholds still operate in
  code values rather than linear light. See [FFX.md](FFX.md) and
  [LATENCY.md](LATENCY.md).
