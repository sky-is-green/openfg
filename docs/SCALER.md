# Companion scaler design

Status: first slice implemented. The layer remains responsible for frame
generation and the activation gate; the scaler is a separate
capture/upscale/present app in the same repository.

Implemented in `openfg-scaler`:

- `CaptureSource` with a deterministic test pattern and a PipeWire ScreenCast
  source (monitor or window, DMA-BUF import with a shared-memory fallback).
  The source fixates the negotiated DRM modifier and announces a single
  buffer block; `--no-dmabuf` forces the shared-memory path.
- FSR1 EASU with optional RCAS, reusing the embedded shaders and constants.
- SDL3 Vulkan swapchain presenter with aspect-fit letterboxing, windowed or
  fullscreen. In fullscreen PipeWire mode the window is non-focusable and, on
  Wayland, has an empty input region so mouse clicks pass through to the game.
  `--no-click-through` disables this for debugging.
- Optional `--present-timing` using `VK_KHR_present_id` and
  `VK_KHR_present_wait` for capture-to-display latency.
- `--crop WxH+X+Y` for window decorations and monitor sub-rectangles.
- Headless presenter with an RGBA8 frame dump for deterministic tests.
- `--filter passthrough` for a native/A-B and latency reference.
- Optional `--filter neural` for a 2x `.ofg` model, with an ncnn `.param`
  validation path.
- `--filter hybrid`: EASU+RCAS full-screen baseline plus selective neural tiles
  selected by the Vulkan gate, with a portable gate-JSON loader, causal
  smoothing/hysteresis/scene-cut reset, 16-pixel low-res feather and EASU
  fallbacks (see [GATE.md](GATE.md)).
- `--preset balanced|quality|low-cost` (40/50/25% tiles) and `--tile-budget`.
- Optional `--frame-gate PATH.json` frame-abstention model over tile-score
  statistics, with `--frame-gate-threshold F` override.
- A reusable cached Vulkan tile-gate pass (`openfg-gate-test` for standalone
  parity/benchmarks, `GateFeaturePass` inside the scaler).
- Portal restore-token persistence (`--forget-token` to clear it).
- Frame/CPU timing summary, per-pass GPU timestamps, hybrid prepare/selection
  counts and optional progress output.

Not in this slice: HDR/VRR, integer scaling, explicit PipeWire sync, the
Gamescope capture backend and faster neural convolution kernels. Real-game
window/focus validation is still pending.

## Repository layout

The scaler is a **module and executable in this repository**, not a separate
project or repository. It shares `vkutil`, the configuration code, shader
embedding, CI, docs and releases with the layer.

```text
src/scaler/
  main.cpp
  scaler.hpp                     CaptureSource / Upscaler / Frame
  vulkan.hpp / vulkan.cpp        context and readback helpers
  capture/test_pattern.*         deterministic synthetic source
  capture/pipewire.*             portal + PipeWire DMA-BUF source
  upscale/easu.*                 FSR1 EASU + RCAS
  upscale/neural.*               neural facade and .ofg/ncnn selection
  upscale/neural_vulkan.*        zero-copy Vulkan 2x backend
  upscale/neural_tiled.*         selective workgroup neural backend
  upscale/hybrid.*               EASU + gate + neural + feather composite
  upscale/neural_ncnn.*          ncnn inference boundary
  upscale/neural_ncnn_backend.*  optional ncnn validation backend
  gate/gate_features.*           cached Vulkan 31-feature tile-gate pass
  gate/gate_model.*              portable gate JSON loader and dot product
  gate/gate_selector.*           causal budget/smoothing/hysteresis selector
  upscale/passthrough.hpp        native/A-B reference
  upscale/fsr1_constants.*       shared CPU-side constants
  present/presenter.hpp          presenter interface + factory
  present/pipeline.*             fullscreen present pass
  present/sdl_presenter.*        SDL3 swapchain presenter
  present/headless_presenter.*   offscreen presenter and dump
```

The CMake target is `openfg-scaler` and installs alongside `openfg-layer`,
`openfg-gui` and `openfg-tray`. PipeWire is an optional build dependency; the
core layer remains dependency-free. Gamescope remains an external compositor
that the scaler can launch or integrate with.

## Build and run

```sh
cmake -S . -B build -G Ninja
cmake --build build --target openfg-scaler

# Deterministic test pattern in a window.
./build/openfg-scaler --source test --windowed \
  --input 1280x720 --output 2560x1440

# Headless self-test with a raw RGBA8 dump.
./build/openfg-scaler --headless --source test --static \
  --input 640x360 --output 1280x720 --frames 1 \
  --dump /tmp/scale-out.rgba --dump-input /tmp/scale-in.rgba

# Capture the selected window through the desktop portal. Crop the KDE title
# bar so the source is exactly 1280x720. The fullscreen PipeWire overlay is
# click-through by default; use --no-click-through while debugging.
./build/openfg-scaler --source pipewire --capture window \
  --input 1280x720 --crop 1280x720+0+28 \
  --output 2560x1440 --fullscreen --present-timing
```

The SDL3 presenter is built when `sdl3` is available through pkg-config.
PipeWire capture is built when `libpipewire-0.3` and `dbus-1` are available;
Wayland (`wayland-client`) enables the mouse click-through input region.
The native `.ofg` neural path needs only Vulkan. ncnn is optional and enables
the `.param` validation path. The test-pattern/headless path needs only Vulkan.

`--input` is the requested capture size and the test-pattern size. The portal
may negotiate a different size (a monitor stream is usually the monitor's
native size), so the upscaler adapts to the first frame's actual extent.
`--output` is the upscaled size; the presenter letterboxes it when the window
aspect differs. `--crop` applies after the portal negotiates the source size,
so use the reported size from the first run if the crop is rejected.
`--present-timing` waits for the display and reports capture-to-display
latency. It is a **diagnostic mode**: the display wait serializes the loop and
reduces throughput, so leave it off for normal use. `--no-dmabuf` copies
through shared memory instead of importing a DMA-BUF; it is slower but useful
for diagnosing driver or modifier issues.

### Source resolution and modes

These are performance modes, not quality modes:

- **Performance:** 1080p -> 1440p (1.33x). Significantly sharper than 720p and
  playable, but still a spatial upscale.
- **Ultra performance:** 720p -> 1440p. A 4x pixel increase; visibly soft and
  noisy on high-detail content such as GravityMark's asteroid field.

Spatial upscaling cannot recover missing detail, so neither mode matches a
native 1440p render. A **quality** mode means native resolution or a
neural/higher-quality upscaler; the EASU path is not a quality mode and the
v0 neural proxy is not yet a shipping quality backend.

`--filter passthrough` is a diagnostic reference: it presents the captured
frame without EASU/RCAS. Use an output equal to the capture size for a native
comparison, or a larger output to isolate the presenter's linear scaling and
the capture/present overhead.

RCAS sharpness defaults to 4 (0 is maximum sharpening, 20 is minimum). Lower
values crisp edges but amplify noise and halos; higher values are cleaner and
softer. `--filter easu` disables RCAS entirely for the cleanest edges.

## Goal

Run a game at a lower internal resolution, upscale it to the display, and
present it fullscreen with predictable latency. EASU and the v0 neural spatial
upscaler are implemented; a capture-based temporal approximation remains a
research branch.

## Non-goals

- No injection into the game.
- No engine-data temporal upscaling until a game/engine partner provides
  motion vectors, depth and jitter.
- No game assets in the repository or public model releases.

## Pipeline

```text
CaptureSource -> Upscaler -> Presenter
```

A frame carries:

- image and extent
- format and color space
- HDR metadata, if any
- capture timestamp
- sequence number

The pipeline should be usable without the OpenFG layer. When the layer is
active, it runs at the game's internal resolution and the scaler upscales the
already-generated output.

## Capture backends

The capture backend is the only part that differs between the Gamescope and
PipeWire modes.

### Gamescope-style (recommended core, not implemented)

- The game runs inside a nested compositor at a lower internal resolution.
- The capture source is the compositor's composed output texture.
- Input, present, VRR and HDR stay inside the compositor.
- Integration options: fork/patch Gamescope and add an upscale pass, or build a
  small compositor around the same model. Verify the license and maintenance
  cost before forking.
- This is the recommended core because it solves the hard capture, input and
  display problems in one place.
- A prototype wrapper lives in
  [`tools/scaler-gamescope/`](../tools/scaler-gamescope/README.md). It uses
  Gamescope's built-in FSR/NIS/SGSR to validate the workflow before the
  custom pass is wired in.

### PipeWire (implemented drop-in)

- Capture a game window through xdg-desktop-portal/KDE screencast.
- Import DMA-BUF into Vulkan, upscale, present in a fullscreen borderless
  window.
- Keep the game focused and make the overlay click-through (empty input
  region).
- Risks: portal permission prompts, window selection, HDR metadata, VRR,
  compositor latency and input-focus edge cases.
- The upscaler and presenter must not change when this backend is added.
- `src/scaler/capture/pipewire.cpp` implements the production source:
  portal session, monitor/window selection, DMA-BUF import and a
  shared-memory fallback. It supersedes the GStreamer probe in
  `tools/scaler-pipewire/`.
- The selected monitor/window is remembered with a portal restore token in
  `$XDG_STATE_HOME/openfg/portal-<capture>-token` (default
  `~/.local/state/openfg/`, mode `0600`). The token is single-use and is
  refreshed after every successful start. `--forget-token` deletes the saved
  token so the portal prompts again.
- Click-through is Wayland-only for mouse input. On X11 the window is still
  non-focusable but does not pass clicks through. Because the overlay never
  takes keyboard focus, Escape cannot close it; stop the process from the
  terminal until an OSD/tray control exists.
- Still missing: real-game input/focus validation and waiting on
  `SPA_DATA_SyncObj` for explicit synchronization.
- The scaler window is created hidden and shown only after capture starts, so
  it does not appear in the portal's window picker.

## Interfaces

```cpp
struct Frame {
    vk::Image image;
    vk::ImageView view;
    vk::Extent2D extent;
    vk::Format format;
    uint64_t sequence;
    uint64_t timestampNs;
};

class CaptureSource {
public:
    virtual bool start(std::string& error) = 0;
    virtual bool next(Frame& frame, std::string& error) = 0;
    virtual void stop() = 0;
    virtual std::string description() const = 0;
};

class Upscaler {
public:
    virtual void resize(vk::Extent2D input, vk::Extent2D output) = 0;
    virtual void record(vk::CommandBuffer command,
                        vk::ImageView input,
                        vk::Extent2D inputExtent) = 0;
    virtual vk::ImageView view() const = 0;
    virtual vk::Extent2D outputExtent() const = 0;
};

class Presenter { /* acquire, record, submit, pollEvents, saveFrame */ };
```

The capture source owns its image. The source leaves a frame in
`VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL`; the upscaler writes an RGBA32F
image and leaves it in the same layout for the presenter. The presenter owns
the swapchain (or offscreen image), window, fences and semaphores.

The production PipeWire source uses a three-image ring. The main thread copies
an imported DMA-BUF into a ring image, waits for the copy fence, then returns
the buffer to PipeWire. This keeps buffer ownership and synchronization
explicit and avoids doing Vulkan work on the PipeWire data thread.

## Upscalers

### Spatial baseline

- FSR1 EASU + RCAS-style sharpening, or an equivalent edge-adaptive spatial
  filter. The standalone baseline is in
  [`tools/scaler-gpu/`](../tools/scaler-gpu/README.md).
- Integer scaling and aspect-ratio handling.
- 8-bit sRGB first; 10-bit/HDR after the format path is stable.

### Neural spatial

- Small residual CNN or U-Net, FP16.
- Target under ~3 ms at 1080p -> 1440p on the RX 7900 XT.
- Inference via IREE/SPIR-V or NCNN Vulkan; no mandatory system dependency.
- Model format versioned; a plugin API is a later step.

### Temporal approximation

- Recurrent model with estimated flow, warped history and a confidence gate.
- Reset on scene cuts; protect HUD/text; fall back to spatial on low
  confidence.
- Not a replacement for engine-data temporal upscaling.

## Neural 2x backend (v0)

The first training-lane package is a 20-channel, 3-residual-block CNN with a
PixelShuffle 2x head and 24,452 parameters. It is SDR sRGB, fully
convolutional, and clamped to `[0,1]`. The v1 proxy weights are local-only
because they were trained on game footage. The current public synthetic-only
candidate and portable gates live under
`../openfg-models/spatial-2x-v3-synthetic/` (`0.3.0-synthetic-v3`, 20x3,
procedural stylized scenes + LPIPS loss); see its model card for synthetic
metrics and limits. It is an integration/pretraining candidate, not a real-game
claim.

The quality evidence on the held-out Wilds proxy set is:
LPIPS `0.1168` vs Lanczos `0.1340`, DISTS `0.01114` vs `0.01141`,
PSNR/SSIM at parity. The HUD/text crop also wins LPIPS/DISTS, but its SSIM is
slightly below Lanczos (`0.9331` vs `0.9345`). See the model card for the
data caveats (compressed h264, two games, mostly static scenes, approximate
HUD masks).

EASU remains a strong baseline. On the same 340 pairs, EASU+RCAS at maximum
sharpening has LPIPS `0.0657` but PSNR/SSIM `31.627`/`0.9163`, versus the
neural `33.455`/`0.9517` and Lanczos `33.432`/`0.9515`. On the 40-pair
default-sharpness subset the numbers are EASU `0.1118` LPIPS / `32.277` PSNR
/ `0.9375` SSIM, EASU+RCAS at 4 `0.1094` / `32.280` / `0.9377`, and the
neural model `0.1250` / `32.788` / `0.9453`. EASU wins the perceptual LPIPS
metric, while the neural model wins PSNR/SSIM; this is a sharpening/fidelity
trade-off that needs real-game judgement. The model's defensible claim is
"beats Lanczos on LPIPS/DISTS with PSNR/SSIM parity", not "beats EASU".

The default runtime is a zero-copy Vulkan backend built into the scaler. The
converter writes a single `model.ofg` file with float32 weights and a fixed
header; the runtime records prepare, convolution, residual and PixelShuffle
passes in the same command buffer as presentation. No frame data is read back.

```sh
python3 tools/model-ofg.py /path/to/model-package
openfg-scaler --source pipewire --capture window --filter neural \
  --model /path/to/model-package/model.ofg \
  --input 1280x720 --crop 1280x720+0+28 \
  --output 2560x1440 --fullscreen
```

The v0 model is 2x, so the runtime rejects 1080p -> 1440p (1.33x); use EASU
for that path, or 720p -> 1440p / 1080p -> 4K for the model. The native path
measured **7.0 ms p50 / 8.8 ms p95** of GPU compute at 720p -> 1440p on the RX
7900 XT (about 109 fps headless) and 15.3 ms p50 at 1080p -> 4K. The output
matches the training model to 1 LSB on the deterministic test pattern. The
training lane's PyTorch/MIOpen proxy is 2.29 ms, so the direct-convolution
kernel still has about 3x headroom to recover (FP16 and register tiling are
the next steps).

The optional ncnn path uses `tools/model-ncnn.py` and a `.param` model. It
reads the frame back through CPU memory and measured about **32 ms p50** at
720p -> 1440p; it is a validation backend, not the production path.

### EASU + selective neural hybrid

EASU/RCAS remains the full-screen baseline; the neural model is not an EASU
replacement and is never evaluated as the product metric on its own. It is
routed only to tiles where the gate expects a meaningful win, and the gate is
supposed to abstain on harmful tiles (leaving EASU in place). Full-neural
numbers are diagnostic only.

`--filter hybrid` runs the neural model only on gate-selected tiles:

```sh
openfg-scaler --source pipewire --capture window \
  --filter hybrid --preset balanced \
  --model /path/to/model.ofg --gate /path/to/gate-q0.json \
  --input 1280x720 --crop 1280x720+0+28 \
  --output 2560x1440 --fullscreen
```

Controls:

- `--preset balanced|quality|low-cost`: 40% / 50% / 25% of tiles.
- `--tile-budget N`: explicit fraction 0..1, overrides the preset.
- `--gate-smoothing N`, `--gate-hysteresis F`, `--gate-min-score F` (default:
  the gate JSON's optional `min_score`, otherwise 0.8), `--gate-scene-cut F`:
  causal selection and fallback tuning.
- `--frame-gate PATH.json`, `--frame-gate-threshold F`: optional frame-level
  abstention over `q0_mean/std/p10/p50/p90/max`; the JSON threshold is the
  default (0.25 in the public package), and the CLI flag overrides it.
- Gate JSON may also carry an optional Mahalanobis `ood` model; the runtime
  rejects a frame to EASU when median tile OOD distance exceeds its
  `frame_threshold` (12.0 in the v3 public package).

Each frame, `prepare()` records EASU+RCAS, runs the cached gate feature pass on
the live low/EASU images, reads the 31 features per tile, scores them with the
portable logistic gate and selects the budget. `record()` then runs the neural
backend only on selected tile workgroups (the convolution skips every 8x8
block outside the selected tiles expanded by the remaining receptive-field
halo), builds an inward 16-pixel feathered mask, and composites the neural
tiles into an `RGBA32F` output. Unselected pixels copy EASU exactly.

Residual models (`OFGNEUR1` v2, `architecture.kind = residual` or
`easu_residual`) are supported only through the hybrid path. Their input is
`low` RGB plus (for 6-channel `easu_residual`) the 2x2 box-downsampled
quantized EASU baseline; the PixelShuffle output is a signed residual clamped
to a lower bound of `-0.01` and added to the live EASU baseline inside the
shuffle pass before clamping, so unselected pixels still copy EASU exactly.
Plain `--filter neural` rejects v2 residual files; the optional ncnn validation
backend is not wired for them.

Fallbacks: unsupported output scale, unsupported frame format (SDR RGBA8/BGRA8
only), gate/model errors, non-finite scores, OOD-gate or frame-gate abstention,
no selected tiles or a neural record failure leave the EASU/RCAS baseline in
place. The existing `passthrough`, `easu`, `easu+rcas` and v1 `neural` paths
are unchanged.

Measured on the RX 7900 XT with the deterministic 1280x720 -> 2560x1440 test
pattern (60 headless frames, zero confidence floor so budgets are full):

| Mode | prepare p50 | GPU record p50 | Total p50 |
|---|---:|---:|---:|
| EASU+RCAS4 | -- | 0.32 ms | 0.32 ms |
| Full neural | -- | 7.80 ms | 7.80 ms |
| Hybrid 10% | 1.26 ms | 2.25 ms | 3.51 ms |
| Hybrid 25% | 1.27 ms | 2.73 ms | 4.00 ms |
| Hybrid 40% | 1.23 ms | 3.45 ms | 4.68 ms |
| Hybrid 50% | 1.23 ms | 4.28 ms | 5.51 ms |

`prepare` includes the EASU and gate submit/wait and CPU selection; `GPU
record` is the selected neural tiles plus mask/composite.

Measured for the v6 6-channel EASU-anchored residual candidate on the same
deterministic pattern (60 headless frames, hybrid balanced 40%, gate JSON
`min_score: 0.0`, `--gate-smoothing 3`): `prepare p50 1.31 ms`, `GPU record
p50 4.60 ms`, total about `5.91 ms` p50 (repeat runs 5.6-5.9 ms); all 60 frames
ran neural with 24/60 tiles selected. This stays under the 7 ms hybrid target despite the 6-channel
head and baseline sampling. See [GATE.md](GATE.md) for the gate pass timings
and the local runtime tests.

## Presentation

- Fullscreen Vulkan swapchain.
- VRR and HDR where the compositor/display supports them.
- `VK_KHR_present_wait` for present latency where available.
- Internal timestamps for capture, upscale and present; report p50/p95/p99 and
  dropped/duplicated frames.
- A capture-to-present budget of roughly two frames is the first target.

## Frame generation order

Two options to measure:

1. `game -> layer FG -> capture -> upscale -> present` (upscale after FG).
2. `game -> capture -> upscale -> FG -> present` (FG at display resolution).

The first is cheaper and keeps the existing layer; the second can preserve more
detail but needs FG at display resolution. Do not choose by intuition; compare
quality, latency and GPU cost.

## Validation ladder

Use a deterministic Vulkan workload before a real game:

1. **`vkcube` smoke** — already installed. Run it under Gamescope at the
   target render size and confirm scaling, input and present behavior.
2. **GravityMark** — modern Vulkan benchmark with rasterization, mesh shader
   and ray-tracing modes, a CLI and regular updates. Run it at native 1440p
   and at 1280x720 -> 1440p through Gamescope FSR/NIS; compare frame time,
   GPU load and power. `vkmark` is older and only useful as a legacy
   comparison.
3. **Quality frames** — capture native and scaled output from the benchmark,
   then run the same frames through `scaler-gpu` EASU/RCAS and the neural
   model. Use `scaler-lab` for PSNR/SSIM/LPIPS and visual review.
4. **Real games** — final compatibility, HUD, particles, transparency and
   anti-cheat validation.

`vkcube` is a smoke test, not a performance benchmark. A benchmark scene also
does not replace game validation; it just removes the game from the early
plumbing loop. Basemark GPU is a second modern option but its free version
requires an internet connection and uploads results, so GravityMark is the
better local automation target.

GravityMark's free evaluation licence is for testing, not commercial
demonstration. Do not publish its footage without permission; use it for
internal validation and keep the public video on your own game captures or a
permissively licensed benchmark.

## Validation

- The test pattern at 640x360 -> 1280x720 with EASU+RCAS matches
  `scaler-gpu` within 1 LSB per channel on the same input frame.
- The headless test pattern runs at ~510 fps for that size on the RX 7900 XT;
  this measures the pipeline, not a game.
- The PipeWire path was validated on KDE Plasma/Wayland with a DP-1
  2560x1440 monitor stream: `BGRA`, linear DMA-BUF, one plane plus a sync
  object, imported into Vulkan and upscaled/presented. Captured test frames
  were deleted after checking the dimensions and pixel range.
- At 1280x720 -> 2560x1440, the GPU pass timings on the RX 7900 XT are
  ~0.32 ms p50 for EASU+RCAS and ~0.10 ms p50 for the present pass (test
  pattern, headless, timestamps around each pass).
- With `--present-timing` off, the 1080p GravityMark run is 60.25 fps over
  600 frames; acquire is 0.03 ms p50 and submit is 0.48 ms p50. Capture-to-
  present is 0.71 ms p50. The present-timing diagnostic adds a 16.2 ms display
  wait per frame and drops the same run to 55.2 fps.
- GravityMark 1.89 was used as the artificial game window: 1280x720 client
  area (1280x748 including the KDE title bar), cropped to 1280x720 and
  upscaled to 2560x1440 fullscreen. 240 frames took 3.96 s (60.58 fps);
  CPU time was 18.16 ms p50, and capture-to-display latency was 9.71 ms p50
  and 21.77 ms p95. The source ran at 60 Hz vsync, so the idle source interval
  is 16.7 ms. GravityMark is evaluation/testing-only; no footage was retained
  or published.
- Window capture uses the same portal/PipeWire code with `types = 2`; the
  window is selected in the portal dialog.

## Milestones

1. ~~PipeWire capture + EASU/RCAS + windowed/fullscreen present~~ (first
   slice; Gamescope capture is still a separate backend).
2. Integer scaling, aspect ratio, sharpness, present timing.
3. HDR and VRR.
4. Neural spatial backend behind the same interface.
5. ~~PipeWire capture backend behind the same interface.~~
6. Upscale/FG ordering study.

## Licensing

MIT-compatible code only. FidelityFX FSR1/EASU/RCAS code is MIT; verify model
and dataset licenses before shipping weights. No NVIDIA DLSS code/weights and
no Lossless Scaling assets.
