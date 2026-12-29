# Testing openfg

openfg is early and the useful reports are the ones that say exactly what
hardware, driver and workload produced the result. This page is the checklist
to run before opening an issue. For contributing code, see
[CONTRIBUTING.md](../CONTRIBUTING.md).

## Before you start

- A Vulkan 1.2+ GPU. Run the probe first; it creates a real 64x64 backend
  context, so a failure there is the first useful error.
- Mesa/RADV or the NVIDIA/Intel driver as installed by your distro. Custom
  Vulkan layers can interact badly with other layers; test without
  `ENABLE_VK_LAYER_*` overrides if something looks wrong.
- A game or video player that presents through Vulkan. Do not stack openfg
  with DLSS Frame Generation, FSR Frame Generation or another interpolation
  layer.
- For video, mpv with `--vo=gpu-next --gpu-api=vulkan`. VLC 3 and players that
  only use OpenGL/VAAPI are not visible to a Vulkan layer.

## Build and install

```sh
git clone https://github.com/sky-is-green/openfg
cd openfg
scripts/install-local.sh
```

This builds with CMake/Ninja and installs under `~/.local`. It creates
`~/.config/openfg/conf.toml` if missing; frame generation stays disabled until
you set `enabled = true`. `scripts/uninstall-local.sh` removes the per-user
install.

Check the install:

```sh
~/.local/bin/openfg-gpu-probe
~/.local/bin/openfg-cli validate
```

## Minimal configuration

```toml
[openfg]
enabled = true
gpu = "auto"
cross_gpu = false
multiplier = 2
target_fps = 0
max_presented_fps = -1
pacing = "adaptive"
performance_mode = false
extra_swapchain_images = "auto"
debug = false

[video]
processes = []
multiplier = 4
target_fps = 0
performance_mode = false
safe = true
```

Wine/Proton games are matched by their `.exe` name and saved games (from
click-to-attach) auto-start when `enabled = true`; profiles are matched by
filename `<process>.toml`. `openfg-cli test your-game.exe` prints whether the
name matches a saved game or video profile, and `openfg-cli show` reports the
effective settings. Legacy `[processes] include/exclude` sections are accepted
and ignored.

## What to test

Run at least the modes that matter to you, and keep the workload identical
between them:

1. **Same GPU, 2x** — baseline. Compare frame rate and frame time with the
   layer disabled (`enabled = false` or `DISABLE_OPENFG=1`).
2. **Same GPU, 3x and 4x** — smoothness and added display delay.
3. **`max_presented_fps`** — set `-1` to cap at the detected display refresh.
   Generation starts off and enables only when source fps × multiplier drops
   below it; the startup log should print `display: ... @ ... Hz`. Use an
   explicit value if the sandbox hides `/dev/dri/card*`, or `OPENFG_REFRESH`
   to override the detected rate.
4. **`pacing`** — `adaptive` waits for the threshold dwell; `capped` assumes
   the game itself is limited to refresh / multiplier and starts generating
   immediately. For capped, set the game's FPS limit to about 82 fps for 2x or
   41 fps for 4x on 165 Hz. The layer should log
   `start generating (capped mode, first frame, ...)` and keep `generating yes`
   while the game stays at the cap.
5. **`performance_mode`** — compare quality and frame time; it uses
   half-resolution flow (narrower refine for `flow`, half-size pyramid for
   `ffx`). At 1440p: 1.71 → 0.99 ms with flow, 0.90 → 0.48 ms with FFX.
6. **Cross-GPU** — only with two GPUs from the same vendor/driver. Set
   `cross_gpu = true` and `gpu` to the second card's PCI address.
7. **Video** — the `[video]` profile with mpv (`--vo=gpu-next --gpu-api=vulkan`),
   including a scene cut. Common video players are auto-detected even with an
   empty games list (25 fps test source → ~100 presented at 4x, video-safe).
   Right-click a saved video entry to create/edit a video profile. Picking VLC
   3/OpenGL must reject the window immediately with a Vulkan-video explanation
   rather than attaching or crashing.
8. **10-bit/HDR** — if available, play a 10-bit/HDR file with mpv; the log
   should say `half-float interpolation path`.
9. **Live OSD and control** — with the test game running, open
   `openfg-osd` or use the tray. Confirm the OSD background is translucent and
   stays above the game, drag it, change opacity, then without restarting:
   toggle **FPS overlay** (it appears/disappears steadily, including while
   paused), pause generation (app keeps presenting the real rate; status shows
   `paused`), pick 2x/3x/4x directly, change fill target and start below, and
   press **Reset live** to return to config values. Check that generator,
   performance mode and GPU remain marked restart-only. Scroll the wheel over
   an unfocused multiplier/fill/start-below control: its value must not change
   until the control is clicked/focused. Close the OSD with its **✕** button
   and verify the process exits and removes `osd.pid`; reopen it from the
   tray/hotkey/control panel. Press Esc to hide it, then use the same
   toggle/hotkey to show it again. Open the control panel, open the OSD from
   it, and click **Pick game** in the OSD: the existing control panel performs
   the picker (no second `openfg-gui` process appears), and closing the panel
   exits the OSD child. Run the same live changes
   from `openfg-cli control` with the status pid and verify `status.json`
   updates each second and the layer log (with `debug = true`) prints
   `control:` changes. With the FPS overlay on, verify it stays visible while
   the activation gate has generation idle and its real/generated counts do
   not blink to zero after a live multiplier change, pause/resume or gate
   stop/start. In the control panel's **In-game overlay** section, change
   position (all four corners at least), opacity (e.g. 50%), size, font
   (`pixel` and `compact`), detail (`compact`/`normal`/`detailed`) and the
   selected items (fewer vs. more lines), then click **Apply layout to active
   game**: the bar must move/resize/change without restarting the game and
   update live. **Reset live** in the OSD should return the layout to the
   saved config values. Save the config and relaunch the game to confirm the
   saved `[overlay]` layout persists; verify at least one item is required
   and invalid values are rejected by `openfg-cli validate`.
10. **Global hotkeys** — run `openfg-tray`, approve the desktop shortcut dialog
    on first registration (KDE/GNOME Wayland via the GlobalShortcuts portal),
    then test `Meta+Shift+O` (overlay), `Meta+Shift+G` (pause/resume) and
    `Meta+Shift+F` (OSD show/hide) while the game is focused. Remap one in the
    control panel, save, and verify the tray reloads the bindings; clear a
    binding to disable it. With no active game the overlay/pause hotkeys are
    no-ops. Never send input to the game from a test script; these are user
    key presses.
11. **Pause/resume first frame** — pause during motion, wait a few seconds,
    resume, and check there is no ghost frame interpolated across the pause
    gap (the layer resets the pair on resume).
12. **Swapchain image mode** — the default `extra_swapchain_images = "auto"`
    adds extra swapchain images to non-sRGB swapchains and leaves sRGB ones at
    the app's requested count. Verify a native sRGB title (Path of Exile 2 is
    the reference) starts and runs without crashing; try `"never"` if a game
    still crashes and `"always"` to compare 3x/4x/fill acquisition on a game
    that tolerates extra images.
13. **Dormant start, saved-game auto-start and live attach** — run a Vulkan
    game that is not yet saved/profile-matched (or with `enabled = false`).
    Confirm the game starts normally and no `status.json` is written while
    dormant. In the control panel's **Games** section click **Pick game
    window…** and click the game window (do not script input into the game;
    this is a user click). Confirm status appears with the right `.exe` name,
    generation starts (`generating` and nonzero app/presented fps), the game
    stays responsive, and the entry is added automatically to
    `~/.config/openfg/games.json`. Click **Stop frame generation**: status
    disappears while the game keeps running (passthrough), and `control`
    records `attached = false`. Double-click the saved entry or use **Attach
    running game** to attach it again without a restart. Relaunch the game
    with `enabled = true`: it should now auto-start from the saved list.
    This was validated with Path of Exile 2 (sRGB, dormant start: attaching
    reached ~164 app fps / ~327 presented at 2x without crashing) and with
    Monster Hunter Wilds (VKD3D).
14. **Saved games, profiles and gate toggle** — right-click a saved game and
    choose **Set up profile…**: verify a full `profiles/<process>.toml` is
    written with `enabled = true` and no `[processes]` include/exclude,
    edit it again, and delete it from the editor/context menu. **Set up video
    profile…** should write video mode (`video.processes`, multiplier, target,
    safe) into that profile. Toggle **Activation
    gate** off: the gate controls hide and saving writes `target_fps = 0` and
    `max_presented_fps = 0`. Toggle it back on: the previous target/cap values
    are restored (or it defaults to **Max presented FPS: Auto**). Verify the
    **Efficiency - 2x** preset turns the gate on and the **Always 2x** presets
    turn it off. Reload/reopen the panel and confirm the saved gate state
    persists. Save once with a legacy `[processes]` section in the config and
    confirm the section is dropped; confirm custom `[overlay]` settings are
    written by the GUI and preserved when editing/creating profiles.

## Synthetic present benchmark

`vkmark` is a quick, deterministic check that frames are actually being
inserted. Install it (`sudo pacman -S vkmark`) and run:

```sh
vkmark -b cube:duration=8 -s 2560x1440 --present-mode immediate
```

With `debug = true`, the layer log reports app fps, presented fps (real plus
generated), overhead and the generation state. Reference RX 7900 XT numbers:

| mode | app fps | presented fps | overhead |
|---|---:|---:|---:|
| off | 22,708 | 22,708 | — |
| 2x | 1,149 | 2,306 | 0.85 ms |
| 2x performance | 1,264 | 2,536 | 0.74 ms |
| 3x | 970 | 2,883 | 1.00 ms |
| 4x | 815 | 3,265 | 1.16 ms |

The absolute app rate is present-bound at this resolution; use a real game for
frame-time impact. The value of the table is that presented/app is 2.00, 2.97
and 4.01, so the inserted frames reach the compositor.

## Tile-mask early-out

Generate the 1440p scenes once; the raw RGBA files are large and are not
committed:

```sh
python3 tools/testdata/gen_frames.py --width 2560 --height 1440
```

`tools/tile_bench.py` measures the static-tile skip on the 1440p scenes:

```sh
python3 tools/tile_bench.py --width 2560 --height 1440
```

```text
scene        off ms    on ms  speedup   off dB    on dB
pan           ~1.6     ~1.7     ~1.0x    33.87    33.87
zoom          ~1.5     ~1.7     ~0.9x    31.14    31.14
occlude       ~1.5     ~1.5     ~1.0x    21.33    21.33
static        ~1.5      0.48    ~3.1x    45.43    45.43
```

Moving scenes are within GPU-clock noise (single-digit milliseconds on a
shared desktop GPU); the static scene skips whole 16×16 tiles and is the real
early-out win. The PSNR values include the static-UI mask added to the flow
path in December 2026.

## Generator and latency matrix

For a method comparison, set `debug = true` and `present_timing = true`, then
run the same scene with:

```toml
# Pick one per run.
generator = "off"    # layer loaded, no generation: latency baseline
# generator = "hold"   # repeat the current frame
# generator = "blend"  # linear A/B blend, no flow
# generator = "ffx"    # AMD FidelityFX optical flow (default, faster)
# generator = "flow"   # openfg optical flow (also the FFX fallback)
```

`present_timing` enables `VK_KHR_present_id`/`present_wait`; the debug log adds
real-frame present latency p50/p95/p99. It can make the compositor pace
presents, so use a fixed scene and identical settings for every row. The log’s
`app fps`, `presented fps`, `overhead` and `present latency` lines are the
matrix.

For the generator itself without the layer, `fg-lab` accepts
`--generator flow|ffx|blend|hold`; combine it with `tools/bench.py --generator`
and `tools/ghost_bench.py --generator` for quality and GPU time. `ffx` is the
FidelityFX optical-flow backend and is the one to compare against `flow` on
real games; it is the shipped default. `tools/hud_bench.py` is the targeted
regression test for the static-UI mask that removes doubled HUD text on
generated frames.

Local neural actions: `tools/test_hybrid_v7.py` validates the three v7
x2/x3/x4 packages against their fixed test vectors (within 1 LSB), rejects a
gate/model scale mismatch, and checks sparse selection plus bit-exact EASU
outside selected fine tiles for every multiplier. `tools/test_hybrid_v6.py`
keeps the earlier v6/legacy scale-generalization regression coverage.

## What to report

Open an issue with:

```text
GPU(s) and PCI addresses:
Driver / Mesa version:
Kernel:
Desktop / compositor:
Game or video + Proton version:
Resolution and refresh rate:
openfg-gpu-probe output:
openfg-cli show output:
```

and:

- The test: multiplier, `fill_fps`, `target_fps`, `max_presented_fps`,
  `pacing`, `performance_mode`, cross-GPU, overlay and live-OSD control
  changes (including pause/resume and hotkeys).
- Live-attach results: `games.json` contents (process names/titles/paths
  only), profile filenames, and whether click-to-window picking worked on
  your desktop/compositor (KWin Wayland uses window picking; others fall back
  to a process list).
- Frame rate and frame time with the layer on and off.
- `OPENFG_DEBUG=1 your-game 2>openfg.log` (or the player's command) and the
  first 40 lines around startup plus any error lines.
- A screenshot or short clip if there is ghosting, tearing, a seam, a bad
  cut, or a crash. Note the timestamp and what was on screen.

## Known limitations

- Static HUD text is covered by the static-UI mask on both backends. Moving
  or animated UI can still ghost; the experimental reverse-flow modes do not
  use the mask. Ghosting is the acceptance gate; report it with the scene.
- RDNA2, RDNA1/Vega, NVIDIA and Intel are expected to meet the Vulkan
  requirements but have not been validated on real hardware here.
- Mixed-vendor cross-GPU (AMD + NVIDIA, Intel + AMD) is unsupported: the
  current timeline-semaphore handoff uses driver-private `OPAQUE_FD` handles.
- Video is limited to Vulkan-presenting players. VLC 3/OpenGL has no Vulkan
  presentation path and is rejected by the picker with an explanation. 10-bit
  and HDR swapchains
  use the half-float path; HDR10 PQ is interpolated in code values, not
  linear light. Test HDR with an HDR display and an HDR file. PTS-aware
  cadence is not implemented; scene cuts are guarded by `safe = true`.
- Multiple swapchains on one device are supported (state is keyed by
  swapchain). A present queue that is not graphics/transfer-capable is still
  untested; report the application if it breaks that assumption.

## Privacy

The probe and logs contain GPU names, PCI addresses, driver versions and
process names. Remove anything you do not want public before pasting them into
an issue.

## Companion scaler

The scaler has a deterministic test path that does not need a portal or a
game:

```sh
./build/openfg-scaler --headless --source test --static \
  --input 640x360 --output 1280x720 --frames 1 \
  --dump /tmp/scale-out.rgba --dump-input /tmp/scale-in.rgba

# Compare the output with the standalone FSR1 harness
./build/scaler-gpu --input /tmp/scale-in.rgba --output /tmp/ref.rgba \
  --width 640 --height 360 --out-width 1280 --out-height 720 \
  --filter easu+rcas --iterations 1
```

The test-pattern output should match `scaler-gpu` within 1 LSB per channel on
the same input. The headless path writes raw RGBA only when `--dump` or
`--dump-input` is explicitly set; delete those files after inspection.

PipeWire capture needs a portal prompt the first time:

```sh
./build/openfg-scaler --source pipewire --capture window \
  --input 1920x1080 --crop 1920x1080+0+28 \
  --output 2560x1440 --fullscreen --sharpness 4
```

Select the game window, not the scaler. The selection is saved in
`$XDG_STATE_HOME/openfg/portal-<capture>-token` (mode 0600); the next run
restores it without a dialog. Use `--forget-token` to clear it. While
debugging, add `--windowed --no-click-through`; the fullscreen PipeWire
overlay is click-through by default and cannot be closed with Escape.

Use `--filter passthrough` with `--output` equal to the capture size for a
native reference, and `--present-timing` only for a latency measurement run,
because it serializes the loop and lowers throughput.

Do not commit game captures, portal frames or raw dumps. The scaler is a
screen-capture tool: only run the capture tests when you intend to grant the
permission, and delete any dumps after checking them.

## Neural model package

Validate a training package before wiring it in:

```sh
python3 tools/model-contract.py /path/to/model-package --require-expected
```

The validator accepts the public `config.json`/`testvector/` layout and the
v0 `model-config.json`/`test-vector/` layout, including PNG or NPY test
vectors. The current v0 package is a **2x** model: 720p -> 1440p is the
intended point; 1080p -> 1440p is 1.33x and must stay on EASU; 1080p -> 4K is
the other 2x point.

Convert the package to the zero-copy Vulkan weight file:

```sh
python3 tools/model-ofg.py /path/to/model-package

openfg-scaler --headless --source test --filter neural \
  --model /path/to/model-package/model.ofg \
  --input 1280x720 --output 2560x1440 --frames 3
```

The native Vulkan backend records prepare, convolution, residual and
PixelShuffle passes in the presenter command buffer. It measured 7.0 ms p50
at 720p -> 1440p and matches the training model to 1 LSB on the deterministic
test pattern.

The optional ncnn validation path is still available for `.param` models:

```sh
python3 tools/model-ncnn.py /path/to/model-package \
  --onnx2ncnn /path/to/onnx2ncnn \
  --ncnnoptimize /path/to/ncnnoptimize \
  --out-dir /tmp/model-ncnn

openfg-scaler --headless --source test --filter neural \
  --model /tmp/model-ncnn/model-opt.param \
  --input 1280x720 --output 2560x1440 --frames 3
```

It reads the frame back through CPU memory and is not the production path.
Do not commit model weights trained on game footage; keep the package and
captures local unless the model card explicitly permits redistribution.

## Hybrid runtime checklist (user-driven)

The deterministic test pattern validates plumbing and parity; a real-game pass
still has to be run by the user with the game already running. The scaler never
sends input to the game.

1. Offline/runtime checks (no game):

```sh
# Local GPU fixed-vector and hybrid checks; skip cleanly without local artifacts.
python3 tools/test_gate_vector.py
python3 tools/test_hybrid_runtime.py

# On the test pattern: fallback must match EASU, all-tile hybrid must match
# full neural, and a 25% budget must only change the selected tiles.
openfg-scaler --headless --source test --static \
  --input 1280x720 --output 2560x1440 --filter hybrid \
  --preset balanced --model /path/to/model.ofg \
  --gate /path/to/gate-q0.json --frames 60
```

2. Real game via PipeWire (user starts the game, then selects its window):

```sh
openfg-scaler --source pipewire --capture window \
  --input 1280x720 --crop 1280x720+0+28 \
  --output 2560x1440 --fullscreen \
  --filter hybrid --preset balanced \
  --model /path/to/model.ofg --gate /path/to/gate-q0.json \
  [--frame-gate /path/to/gate-frame-abstain.json]
```

3. Check:
   - `hybrid prepare` and `hybrid: N neural frame(s), M fallback(s), X tile(s)
     selected` appear and selection averages near the requested budget (40% =
     24 of 60 tiles at 720p).
   - Compare `--filter easu+rcas --sharpness 4`, `--filter hybrid` and
     `--filter neural --model ...` on the same scene/settings. The hybrid should
     beat EASU on HUD/text and motion-heavy scenes without the full-neural
     text/artifact regressions; a low-confidence frame must fall back to EASU.
   - Check tile boundaries for seams and watch `--gate-smoothing 3`/`5` for
     selection churn. Try `--preset low-cost`, `--preset quality` and
     `--gate-min-score 0.8` (the default; lower it to select more tiles).
   - If the gate still selects harmful tiles, raise `--gate-min-score` toward
     0.9 or report the scene so the gate training data can be extended; the
     fallback is always safe EASU.
   - Try the optional `--frame-gate` too: rejected frames should show as
     `fallback(s)` with no neural tiles, and the whole frame should match EASU.
     Its packaged threshold is 0.25; the public frame gate is synthetic-trained,
     so treat rejection on real games as a trade-off and compare with and
     without it.
