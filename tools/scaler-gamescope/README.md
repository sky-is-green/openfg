# Gamescope scaler backend

This directory contains two related pieces:

1. `openfg-scaler` — a Gamescope wrapper (installed by CMake as
   `openfg-scaler-gamescope`) that works with stock Gamescope built-in
   FSR1/NIS/SGSR filters and with the patched Gamescope OpenFG filter.
2. `gamescope-3.17.4-openfg.patch` — a Gamescope 3.17.4 patch adding
   `--filter openfg`, which runs the OpenFG EASU/RCAS baseline, selective
   neural hybrid, full-frame `.ofg` v1 neural or an external upscaler plugin
   inside the Gamescope compositor.

The OpenFG library lives in the main repository as the CMake shared target
`openfg-gamescope-upscaler` (`libopenfg_gamescope_upscaler.so`). Gamescope
loads it lazily with `dlopen`, so a patched Gamescope still starts and falls
back to its built-in EASU/RCAS path when the library is unavailable. With the
library present, `--filter openfg` also works without model/gate files as the
OpenFG EASU/RCAS (or EASU-only) baseline.

OpenFG Control's Upscaler page now has a **Backend** selector:
`auto` (default), `gamescope`, or `standalone`. `auto` prefers Gamescope when
the wrapper, a patched Gamescope binary and `libopenfg_gamescope_upscaler.so`
are found and the selected filter is supported; otherwise it uses the
standalone PipeWire overlay. The same choice is `[scaler] backend` in
`conf.toml` and `scaler_backend` in the CLI editor.

## Build

Build the OpenFG integration library and the standalone scaler:

```sh
cmake -S . -B build -G Ninja
cmake --build build --target openfg-gamescope-upscaler openfg-scaler
```

Build patched Gamescope 3.17.4 in a separate tree:

```sh
git clone --depth 1 --branch 3.17.4 \
  --recurse-submodules --shallow-submodules \
  https://github.com/ValveSoftware/gamescope.git
cd gamescope
git apply /path/to/openfg/tools/scaler-gamescope/gamescope-3.17.4-openfg.patch
meson setup build -Dbuildtype=release -Dprefix="$HOME/.local"
ninja -C build src/gamescope src/gamescopectl
```

Gamescope also needs its normal build dependencies (Vulkan headers,
`wayland-protocols` >= 1.47 for wlroots 0.20, etc.). On systems where those
are not installed system-wide, point the compiler and pkg-config at local
headers/trees with `CPLUS_INCLUDE_PATH`, `C_INCLUDE_PATH` and
`PKG_CONFIG_PATH`.

Run either by installing the files or with explicit paths:

```sh
export OPENFG_GAMESCOPE_BIN="$PWD/gamescope/build/src/gamescope"
export OPENFG_GAMESCOPE_LIB="$PWD/openfg/build/libopenfg_gamescope_upscaler.so"
MODEL="$HOME/.local/share/openfg/models/openfg-spatial-2x-v7-residual-synthetic"

# Neural hybrid
tools/scaler-gamescope/openfg-scaler \
  --filter openfg \
  --render 1280x720 --output 2560x1440 \
  --openfg-model "$MODEL/model.ofg" \
  --openfg-gate "$MODEL/gate-synthetic-q0.json" \
  -- %command%

# EASU/RCAS baseline inside Gamescope (no model/gate needed)
tools/scaler-gamescope/openfg-scaler \
  --filter openfg --openfg-baseline \
  --render 1280x720 --output 1920x1080 \
  -- %command%

# Full-frame neural (.ofg v1 spatial model; exact model scale)
tools/scaler-gamescope/openfg-scaler \
  --filter neural --render 1280x720 --output 2560x1440 \
  --openfg-model /path/to/model-v1.ofg -- %command%

# External upscaler plugin (installed in the normal OpenFG plugin registry;
# pass OPENFG_PLUGINS_DIR to the wrapper/process for a custom plugin folder)
OPENFG_PLUGINS_DIR=/path/to/plugins \
tools/scaler-gamescope/openfg-scaler \
  --filter plugin:example.upscaler \
  --render 1280x720 --output 2560x1440 -- %command%
```

Or invoke patched Gamescope directly:

```sh
OPENFG_GAMESCOPE_LIB="$PWD/openfg/build/libopenfg_gamescope_upscaler.so" \
gamescope -w 1280 -h 720 -W 2560 -H 1440 -f -F openfg \
  --openfg-model "$MODEL/model.ofg" \
  --openfg-gate "$MODEL/gate-synthetic-q0.json" \
  --openfg-preset balanced --openfg-sharpness 4 \
  -- %command%

# The same modes are available as direct Gamescope options:
#   --openfg-neural --openfg-model /path/to/model-v1.ofg
#   --openfg-plugin ID [--openfg-model PATH] [--openfg-gate PATH]
```

`--openfg-model` and `--openfg-gate` can also be supplied through
`OPENFG_GAMESCOPE_MODEL` / `OPENFG_GAMESCOPE_GATE`. Debug logging uses
`OPENFG_GAMESCOPE_LOG=1` (per-frame hybrid/tile state), and optional
diagnostic CSVs use `OPENFG_GAMESCOPE_DEBUG_CSV`,
`OPENFG_GAMESCOPE_DEBUG_MOTION_CSV` and `OPENFG_GAMESCOPE_DEBUG_FINE_CSV`.
`OPENFG_GAMESCOPE_DEBUG_TILES=1` enables the scaler's debug tile overlay.

## Wrapper options

| Option | Meaning |
|---|---|
| `--render WxH` | Internal render size. Default `1280x720`. |
| `--output WxH` | Output size. Omit for the display's native size. |
| `--filter NAME` | `fsr`, `nis`, `sgsr`, `openfg`, `neural`, `plugin:<id>`, `linear`, `nearest` or `pixel`. `openfg` is the EASU/RCAS + hybrid filter; `neural` is full-frame `.ofg` v1; `plugin:<id>` selects an installed external upscaler plugin. |
| `--sharpness N` | Gamescope built-in sharpness, 0..20. |
| `--openfg-model PATH` | OpenFG `.ofg` model or package directory (hybrid, neural or plugin options). |
| `--openfg-gate PATH` | OpenFG gate JSON (hybrid or plugin options). |
| `--openfg-preset NAME` | `balanced`, `quality` or `low-cost`. |
| `--openfg-sharpness F` | OpenFG RCAS sharpness, 0..20 (default 4). |
| `--openfg-max-neural-area F` | Hard neural area cap, 0..1 (default 0.06). |
| `--openfg-detail-gain F` | Neural residual gain, 0..4 (default 1). |
| `--openfg-neural-sharpen F` | Masked neural unsharp, 0..4 (default 0). |
| `--openfg-flicker-weight F` | Flicker penalty weight (default 0). |
| `--openfg-tile-size N` | Fine neural tile size in pixels (default 16). |
| `--openfg-baseline` | OpenFG EASU/RCAS baseline without a model/gate. |
| `--openfg-easu-only` | OpenFG EASU baseline without RCAS. |
| `--windowed` | Windowed Gamescope output instead of fullscreen. |
| `--refresh HZ` | Nested refresh rate. |
| `--hdr` | Enable HDR output. |
| `--adaptive-sync` | Enable adaptive sync when available. |
| `--mangoapp` | Use Gamescope's MangoHud integration. |

## How the backend works

- The patched Gamescope registers `GamescopeUpscaleFilter::OPENFG` and a new
  composite shader (`cs_composite_openfg.comp`) that degammas, colour-manages,
  blends overlays and re-encodes the already upscaled OpenFG output.
- At composite time Gamescope calls the OpenFG C ABI (`openfg_gamescope_*`,
  ABI version 2) with its own `VkInstance`, physical device, logical device,
  queues, input image/view and acquire timeline. The OpenFG runtime uses a
  borrowed device handle, keeps every image in `VK_IMAGE_LAYOUT_GENERAL`
  (matching Gamescope), and selects one of four modes:
  - `hybrid` (`--filter openfg` with model + gate): EASU/RCAS baseline plus
    sparse v7 residual neural refinement;
  - `baseline` (`--openfg-baseline` / `--openfg-easu-only`): EASU/RCAS or
    EASU without a model;
  - `neural` (`--filter neural` / `--openfg-neural`): full-frame
    `NeuralUpscaler` with a `.ofg` v1 spatial model at exact model scale;
  - `plugin` (`--filter plugin:<id>` / `--openfg-plugin ID`): external
    `PluginUpscaler` through the portable CPU RGBA8 bridge.
- The OpenFG output is wrapped as a borrowed `CVulkanTexture` using the format
  reported by the C ABI: `VK_FORMAT_R32G32B32A32_SFLOAT` for hybrid/baseline
  and `VK_FORMAT_R8G8B8A8_UNORM` for full-frame neural/plugin output. Hybrid,
  baseline and neural have no copy or CPU readback in the composite; the v1
  plugin bridge does a CPU readback/process/upload per frame.
- The Gamescope patch also enables `storageBuffer16BitAccess` when the device
  supports it and passes Gamescope's FP16 flags to OpenFG, so the hybrid
  runtime uses its packed half-weight convolution path on capable GPUs (FP32
  fallback otherwise).
- Gate preparation and plugin readback/upload use a second queue from the
  compositor's own queue family when the device exposes one, so they are not
  serialized behind compositing submissions. Preemptive upscaling is enabled
  for `OPENFG` commits; the commit acquire point is passed to the prepare
  wait, and a previous OpenFG composite sequence is tracked so the single
  reusable output image is not overwritten while still in flight. The
  gate/selection stage and the v1 plugin bridge still need a CPU readback, so
  the compositor thread waits for the fence before recording that frame; fully
  asynchronous cross-frame selection remains a future refinement.
- Screenshot and PipeWire stream capture through Gamescope's
  `vulkan_screenshot()` path now run the OpenFG filter too; full-composition
  and all-real-layers screenshots and the Gamescope PipeWire stream use the
  same OpenFG composite. Base-plane-only screenshots at render resolution
  remain the native game render by design.
- Baseline filters are supported inside Gamescope: `--openfg-baseline` maps
  `easu+rcas`, `--openfg-easu-only` maps `easu`, and no model/gate is needed;
  `passthrough` maps to Gamescope's `linear`. Hybrid mode accepts any output
  resolution: exact 2x/3x/4x model scales run the neural residual refinement,
  while other ratios automatically use the EASU/RCAS baseline inside the same
  pass.
- Full-frame neural accepts only v1 spatial `.ofg` files; a v2 residual model
  is rejected with `residual .ofg models require --filter hybrid` and falls
  back to Gamescope's built-in EASU/RCAS (use hybrid for residual models).
  Plugins are resolved through the normal OpenFG registry
  (`OPENFG_PLUGINS_DIR`, `$XDG_DATA_HOME/openfg/plugins` or
  `~/.local/share/openfg/plugins`) and receive the tuning/model/gate options
  in their JSON options blob.
- Fallbacks are explicit: SDR RGBA8/BGRA8 layers (UNORM or sRGB views
  normalised to raw sRGB sampling) use OpenFG; HDR/10-bit (scRGB/PQ), YCbCr,
  unsupported formats, missing library or model/gate/plugin/record errors fall
  back to Gamescope's built-in EASU/RCAS path. The filter never silently
  changes the neural/10-bit policy: HDR stays EASU/RCAS.

## Validation

Smoke and deterministic checks on this workstation (RADV 26.3.3, RX 7900 XT,
Gamescope 3.17.4 patched, nested Wayland backend, v7 2x synthetic residual
model):

- `vkcube` 1280x720 under Gamescope `--filter openfg` reports OpenFG hybrid
  frames active (216 selected of 3600 16px tiles, 6% area cap) and presents
  normally.
- A static 1280x720 X11 test frame upscaled to a 2560x1440 full-composition
  screenshot matched standalone `openfg-scaler --filter hybrid` EASU/RCAS
  output within **1 LSB** (PSNR 60.84 dB, max diff 1; 5.35% of pixels differ
  by 1 LSB from Gamescope's output/colour path rounding).
- Alternating two 1280x720 frames (`occlude_1280x720_a/b.rgba`) reported
  `hybrid=1 selected=216` in Gamescope; the screenshot matched the matching
  hybrid reference frame much better (PSNR 48.35 dB) than the other frame
  (13.10 dB) or EASU-only output (47.21 dB). The remaining difference is
  localized to tile-selection history differences, not colour/orientation.
- Removing the model/gate options runs the OpenFG EASU/RCAS baseline and
  matched standalone EASU/RCAS within 1 LSB; removing the library falls back
  to Gamescope's built-in EASU/RCAS with a clear log message and no crash.
- All-real-layers (type 2) screenshot through `vulkan_screenshot()` also
  matched standalone EASU/RCAS within 1 LSB.
- Full-frame neural with a synthetic v1 2x `.ofg` model matched standalone
  `openfg-scaler --filter neural` pixel-for-pixel (mean 0, max diff 0) at
  1280x720 -> 2560x1440; selecting the v7 v2 residual model for neural logged
  `residual .ofg models require --filter hybrid` and fell back safely.
- The example `plugin:example.upscaler` plugin through Gamescope matched
  standalone `openfg-scaler --filter plugin:example.upscaler` and 2x
  nearest-neighbour output pixel-for-pixel (mean 0, max diff 0). The host
  readback/process/upload bridge is synchronous and intended for compatibility
  and framework prototyping, not high-refresh use.
- A fractional 1920x1080 -> 2560x1440 run logged the hybrid EASU/RCAS scale
  fallback and rendered normally.
- `vkcube` 300-frame FIFO smoke at 1280x720 -> 2560x1440 took ~1.99 s with
  FP16 OpenFG and FSR (the earlier FP32-only prototype dropped to ~80 fps);
  after the dedicated-queue/preemptive update a repeat measured ~2.16 s
  versus ~1.98 s FSR (~9% slower in this artificial smoke, not a real-game
  benchmark; gate readback still waits synchronously).

This is a local 3.17.4 patch plus the OpenFG adapter; it does not require a
Gamescope PR or maintainer implementation to use. The C ABI, patch scope and
output ring remain candidates for a cleaner upstreamable generic hook later.

## Caveats

- Full-frame `neural` needs a v1 spatial `.ofg` model and exact model output
  scale; v2 residual models are hybrid-only. Full-frame neural is much heavier
  than the sparse hybrid and can limit high-refresh use.
- External `plugin:<id>` support in Gamescope uses the portable v1 CPU RGBA8
  bridge: per-frame Vulkan readback, host `process()` and upload run
  synchronously on the paint/commit thread (GPU work on the dedicated queue),
  so it is a compatibility/prototyping path rather than a zero-copy fast path.
  A Vulkan-native plugin ABI v2 remains future work.
- HDR/10-bit and YCbCr inputs stay on Gamescope's built-in EASU/RCAS.
- The gate/selection CPU readback is still a synchronous fence wait on the
  paint/commit thread even though its GPU work runs on a dedicated queue;
  fully asynchronous cross-frame selection and an output-image ring remain
  follow-up work.
- The OpenFG library is loaded with `dlopen`; Gamescope calls its cleanup
  hook on exit, but the loaded library mapping itself is not unloaded.
- Frame-pacing and latency measurement on real games remains to be done.
- Gamescope's built-in `--reshade-effect` path is unrelated; OpenFG is a
  first-class filter, not a ReShade effect.
- Model weights and game captures must not be committed. Use public model
  packages; do not retain or publish game-derived test frames.
- GravityMark's free evaluation licence is for testing, not commercial
  demonstration; get permission before publishing its footage. Close
  benchmark windows explicitly and make sure Gamescope exits.
