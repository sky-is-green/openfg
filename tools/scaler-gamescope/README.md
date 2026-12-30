# Gamescope scaler backend

This directory now contains two related pieces:

1. `openfg-scaler` — a small Gamescope wrapper that works with stock Gamescope
   (built-in FSR1/NIS/SGSR) and with the patched Gamescope OpenFG filter.
2. `gamescope-3.17.4-openfg.patch` — a Gamescope 3.17.4 patch adding
   `--filter openfg`, which runs the OpenFG EASU/RCAS + selective neural
   hybrid pass inside the Gamescope compositor.

The OpenFG library lives in the main repository as the CMake shared target
`openfg-gamescope-upscaler` (`libopenfg_gamescope_upscaler.so`). Gamescope
loads it lazily with `dlopen`, so a patched Gamescope still starts and falls
back to its built-in EASU/RCAS path when the library or model package is not
installed.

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

tools/scaler-gamescope/openfg-scaler \
  --filter openfg \
  --render 1280x720 --output 2560x1440 \
  --openfg-model "$MODEL/model.ofg" \
  --openfg-gate "$MODEL/gate-synthetic-q0.json" \
  -- %command%
```

Or invoke patched Gamescope directly:

```sh
OPENFG_GAMESCOPE_LIB="$PWD/openfg/build/libopenfg_gamescope_upscaler.so" \
gamescope -w 1280 -h 720 -W 2560 -H 1440 -f -F openfg \
  --openfg-model "$MODEL/model.ofg" \
  --openfg-gate "$MODEL/gate-synthetic-q0.json" \
  --openfg-preset balanced --openfg-sharpness 4 \
  -- %command%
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
| `--filter NAME` | `fsr`, `nis`, `sgsr`, `openfg`, `linear`, `nearest` or `pixel`. |
| `--sharpness N` | Gamescope built-in sharpness, 0..20. |
| `--openfg-model PATH` | OpenFG `.ofg` model or package directory. |
| `--openfg-gate PATH` | OpenFG gate JSON. |
| `--openfg-preset NAME` | `balanced`, `quality` or `low-cost`. |
| `--openfg-sharpness F` | OpenFG RCAS sharpness, 0..20 (default 4). |
| `--refresh HZ` | Nested refresh rate. |
| `--hdr` | Enable HDR output. |
| `--adaptive-sync` | Enable adaptive sync when available. |
| `--mangoapp` | Use Gamescope's MangoHud integration. |

## How the backend works

- The patched Gamescope registers `GamescopeUpscaleFilter::OPENFG` and a new
  composite shader (`cs_composite_openfg.comp`) that degammas, colour-manages,
  blends overlays and re-encodes the already upscaled OpenFG output.
- At composite time Gamescope calls the OpenFG C ABI (`openfg_gamescope_*`)
  with its own `VkInstance`, physical device, logical device and queue. The
  OpenFG runtime uses a borrowed device handle, keeps every image in
  `VK_IMAGE_LAYOUT_GENERAL` (matching Gamescope), and runs the same
  `HybridUpscaler` (EASU/RCAS baseline plus sparse v7 residual neural
  refinement) as `openfg-scaler`.
- The OpenFG output is a `VK_FORMAT_R32G32B32A32_SFLOAT` image wrapped as a
  borrowed `CVulkanTexture`; no copy or CPU readback occurs in the composite.
- The Gamescope patch also enables `storageBuffer16BitAccess` when the device
  supports it and passes Gamescope's FP16 flags to OpenFG, so the hybrid
  runtime uses its packed half-weight convolution path on capable GPUs (FP32
  fallback otherwise).
- The gate/selection stage still needs a CPU readback for tile selection.
  In this prototype it submits on Gamescope's compositor queue and waits for
  the gate fence, so composition is serialized with the gate pass. Preemptive
  upscaling is disabled for `OPENFG` commits; normal compositing applies the
  filter. A future revision can move gate preparation to an asynchronous
  queue with a small output-image ring.
- Fallbacks are explicit: SDR RGBA8/BGRA8 layers with exact 2x/3x/4x output
  use OpenFG; HDR/10-bit (scRGB/PQ), YCbCr, fractional output ratios,
  unsupported formats, missing library/model/gate or gate/record errors fall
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
- Removing the model/gate options or library falls back to Gamescope's
  EASU/RCAS path with a clear log message and no crash.
- `vkcube` 300-frame FIFO smoke at 1280x720 -> 2560x1440 took 1.99 s with
  `--filter openfg` versus 1.99 s with `--filter fsr` in nested Wayland
  (~150 fps including startup, so this is only a no-regression smoke, not a
  real-game benchmark; Gate prepare still waits synchronously).

This is a prototype, not yet wired into the Control GUI config or upstream
Gamescope. Its C ABI, patch scope and output ring are candidates for a
cleaner upstreamable generic upscaler hook later.

## Caveats

- Only exact integer output scales matching the model (2x/3x/4x) activate
  OpenFG; fractional ratios such as 1080p -> 1440p stay on EASU/RCAS.
- HDR/10-bit and YCbCr inputs stay on Gamescope's built-in EASU/RCAS.
- The OpenFG library is loaded with `dlopen` and its state lives for the
  process lifetime; Gamescope does not unload it.
- The Gate prepare path is synchronous and preemptive upscaling is disabled
  for OpenFG in this prototype, so frame-pacing and latency measurement on
  real games remains to be done.
- PipeWire streaming screenshots in Gamescope do not yet route through the
  OpenFG filter.
- Gamescope's built-in `--reshade-effect` path is unrelated; OpenFG is a
  first-class filter, not a ReShade effect.
- Model weights and game captures must not be committed. Use public model
  packages; do not retain or publish game-derived test frames.
- GravityMark's free evaluation licence is for testing, not commercial
  demonstration; get permission before publishing its footage. Close
  benchmark windows explicitly and make sure Gamescope exits.
