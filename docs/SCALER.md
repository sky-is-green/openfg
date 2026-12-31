# Companion scaler design

Status: first slice implemented. The layer remains responsible for frame
generation and the activation gate; the scaler is a separate
capture/upscale/present app in the same repository.

Implemented in `openfg-scaler`:

- `CaptureSource` with a deterministic test pattern and a PipeWire ScreenCast
  source (monitor or window, DMA-BUF import with a shared-memory fallback).
  The source fixates the negotiated DRM modifier and, when a DRM render node
  with syncobj timeline support is available, negotiates
  `SPA_META_SyncTimeline` explicit sync (three data blocks: one DMA-BUF plane
  plus acquire/release syncobj fds) with a one-block fallback. `--no-dmabuf`
  forces the shared-memory path.
- FSR1 EASU with optional RCAS, reusing the embedded shaders and constants.
- SDL3 Vulkan swapchain presenter with aspect-fit letterboxing, windowed or
  fullscreen. `--monitor N` selects an SDL display index; fullscreen monitor
  selection works on X11 and Wayland, windowed positioning works on X11, and
  Wayland windowed placement remains compositor-controlled. In fullscreen
  PipeWire mode the window is non-focusable and click-through by default:
  Wayland gets an empty input region and X11 gets `WM_HINTS.input = False`
  plus an empty `ShapeInput` region, so the game keeps keyboard focus and
  mouse clicks pass through. `--no-click-through` disables this for debugging.
- Optional `--present-timing` using `VK_KHR_present_id` and
  `VK_KHR_present_wait` for capture-to-display latency.
- `--crop WxH+X+Y` for window decorations and monitor sub-rectangles.
- Headless presenter with an RGBA8 frame dump for deterministic tests.
- `--filter passthrough` for a native/A-B and latency reference.
- Optional `--filter neural` for a full-image 2x/3x/4x `.ofg` model, with an
  ncnn `.param` validation path.
- Optional external frameworks via `--filter plugin:<id>`: manifest-validated
  upscaler plugins using the portable RGBA8 C ABI (see
  [`PLUGINS.md`](PLUGINS.md)); model/gate paths and tuning values are passed
  as plugin options. Native built-in paths stay zero-copy.
- `--filter hybrid`: EASU+RCAS full-screen baseline plus selective neural
  refinement on a fine 16-pixel low-resolution tile grid. The active path uses
  motion scheduling, a tile-aligned DCT high-frequency detail detector,
  a shared-memory fine temporal-motion detector, relative-motion ranking with
  adjacency growth and persistence hysteresis, optional calibrated flicker
  suppression and a feathered composite; the
  legacy 31-feature logistic gate remains for `--motion-threshold 0` and
  optional OOD/frame-gate abstention (see [GATE.md](GATE.md)).
- `--preset balanced|quality|low-cost` (40/50/25% of candidate tiles) with a
  hard `--max-neural-area` cap (default 6%), `--tile-budget` override, motion
  schedule controls (`--motion-threshold`, `--heavy-pan-speed`,
  `--heavy-pan-frames`, `--settle-frames`, `--activity-ms`) and neural output
  tuning (`--sharpness`, `--detail-gain`, `--neural-sharpen`).
- `--flicker-weight F`: optional GravityMark-calibrated temporal flicker
  deadzone penalty (default off; tested value 8).
- Optional `--frame-gate PATH.json` frame-abstention model over tile-score
  statistics, with `--frame-gate-threshold F` override.
- A reusable cached Vulkan tile-gate pass (`openfg-gate-test` for standalone
  parity/benchmarks, `GateFeaturePass` inside the scaler).
- Portal restore-token persistence (`--forget-token` to clear it).
- Async pipeline: three-image PipeWire capture ring, pipelined DMA-BUF copies
  with a copy timeline semaphore and per-slot copy fences, held PipeWire
  buffers returned only after copy completion (and explicit release points
  signaled when negotiated), gate prepare on a compute queue with a timeline
  semaphore, EASU recorded in the main present command on the motion path, and
  a deferred previous-frame present fence wait. The shared-memory
  (`--no-dmabuf`) path remains synchronous.
- Diagnostic capture/replay helpers: `--record-input PATH` (PipeWire
  `--no-dmabuf` raw BGRA stream plus timestamp sidecar) and
  `--source-timestamps PATH` (file-source timestamp replay) for deterministic
  offline selection analysis.
- Frame/CPU timing summary, per-pass GPU timestamps, hybrid prepare/selection
  counts and optional progress output.
- **Gamescope backend prototype (parked, developer-only; not installed by default):** `openfg-gamescope-upscaler` shared library
  (C ABI in `include/openfg/gamescope_upscaler.h`) runs the existing
  `HybridUpscaler`, full-frame `NeuralUpscaler`, `PluginUpscaler` or
  EASU/RCAS `EasuUpscaler` on Gamescope's borrowed Vulkan device with
  `VK_IMAGE_LAYOUT_GENERAL` images. `tools/scaler-gamescope/` contains the
  Gamescope 3.17.4 patch adding `--filter openfg` plus baseline
  (`--openfg-baseline`, `--openfg-easu-only`), full-frame neural
  (`--openfg-neural`), external plugin (`--openfg-plugin ID`) and tuning
  options. Hybrid selection is deferred cross-frame: the gate motion pass is
  recorded into the compositor command buffer and its results are consumed a
  frame later, so the compositor thread never waits on a gate fence (debug CSV
  `wait_ms = 0`). Hybrid and baseline use a 3-slot output-frame ring
  (`OPENFG_GAMESCOPE_RING`, default 3) with per-slot outputs, host buffers and
  descriptors; Gamescope waits only when a ring slot is still in flight.
  Preemptive upscaling is enabled for OpenFG, and Gamescope's
  `vulkan_screenshot()`/PipeWire stream path runs OpenFG too. Hybrid neural
  refinement requires an exact 2x/3x/4x model scale; other output ratios use
  the EASU/RCAS baseline inside OpenFG. Full-frame neural requires a v1
  spatial `.ofg` model at exact model scale; v2 residual models are rejected
  with a clear error (use hybrid). External plugins use the portable CPU RGBA8
  bridge (synchronous readback, host process and upload on the OpenFG queue).
  SDR RGBA8/BGRA8 input is supported; HDR/10-bit, YCbCr and
  library/model/gate/record errors fall back to Gamescope's built-in
  EASU/RCAS. `OPENFG_GAMESCOPE_DEFERRED_GATE=0` and
  `OPENFG_GAMESCOPE_RING=1` retain the synchronous single-slot/separate-queue
  paths for compatibility testing. OpenFG Control exposes a Backend selector
  (`auto` selects the standalone PipeWire overlay; `gamescope` explicitly
  selects this parked developer prototype) and supports hybrid, neural, plugin
  and baseline filters on both backends. See
  [`tools/scaler-gamescope/README.md`](../tools/scaler-gamescope/README.md).

Not in this slice: HDR/VRR in the standalone capture/present path, an
asynchronous shared-memory (`--no-dmabuf`) copy path, an asynchronous
Gamescope plugin bridge (the v1 CPU bridge is still synchronous), a
Vulkan-native plugin ABI, and further neural convolution kernel work (the
FP16/register-tiled v7 sparse runtime is now 2.74/1.23/1.29 ms GPU p50, still
above the PyTorch 6%-patch proxy). Explicit PipeWire sync is implemented for
the DMA-BUF path. Live Spyro/KWin Wayland validation is recorded below;
broader real-game validation and automated HUD/UI coverage still need more
captures.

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
  upscale/plugin_upscaler.*      external plugin:<id> RGBA8 bridge
  gate/gate_features.*           cached Vulkan 31-feature tile-gate pass
  gate/gate_model.*              portable gate JSON loader and dot product
  gate/gate_selector.*           causal budget/smoothing/hysteresis selector
  upscale/passthrough.hpp        native/A-B reference
  upscale/fsr1_constants.*       shared CPU-side constants
  present/presenter.hpp          presenter interface + factory
  present/pipeline.*             fullscreen present pass
  present/sdl_presenter.*        SDL3 swapchain presenter
  present/headless_presenter.*   offscreen presenter and dump
  gamescope/gamescope_upscaler.cpp  C ABI used by patched Gamescope
```

The CMake targets are `openfg-scaler` and the optional developer-only shared
`openfg-gamescope-upscaler` (`libopenfg_gamescope_upscaler.so`, built with
`-DOPENFG_BUILD_GAMESCOPE_PROTOTYPE=ON` and not installed); `openfg-scaler`
installs alongside `openfg-layer`, `openfg-gui` and `openfg-tray`. The
Gamescope patch and wrapper live under `tools/scaler-gamescope/`. PipeWire is
an optional build dependency; the core layer remains dependency-free.
Gamescope remains an external compositor that the developer wrapper can
launch; the patched Gamescope build loads the OpenFG library lazily and falls
back to its built-in EASU/RCAS if the library or model package is unavailable.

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
PipeWire capture is built when `libpipewire-0.3` and `dbus-1` are available.
Wayland (`wayland-client`) enables the Wayland click-through input region and
X11 (`x11`, `xext`) enables the X11 input shape; `libdrm` enables DRM syncobj
timeline explicit sync. Without `libdrm`, DMA-BUF capture still works with
the one-block implicit-sync layout. The native `.ofg` neural path needs only
Vulkan. ncnn is optional and enables the `.param` validation path. The
test-pattern/headless path needs only Vulkan.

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
v7 x2/x3/x4 residual hybrid is a synthetic/permissive candidate, not a universal shipping
model.

`--filter passthrough` is a diagnostic reference: it presents the captured
frame without EASU/RCAS. Use an output equal to the capture size for a native
comparison, or a larger output to isolate the presenter's linear scaling and
the capture/present overhead.

RCAS sharpness defaults to 4 (0 is maximum sharpening, 20 is minimum). Lower
values crisp edges but amplify noise and halos; higher values are cleaner and
softer. `--filter easu` disables RCAS entirely for the cleanest edges.

## Goal

Run a game at a lower internal resolution, upscale it to the display, and
present it fullscreen with predictable latency. EASU, the v0 full-neural
spatial path and the v7 x2/x3/x4 EASU-anchored residual hybrid are implemented;
a trained capture-based temporal model remains a research branch.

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

## Capture and compositor backends

The capture backend is the main part that differs between the Gamescope and
PipeWire modes; the Gamescope integration additionally moves the upscale pass
inside the compositor.

### Gamescope-style (implemented prototype, Gamescope 3.17.4 patch)

- The game runs inside a nested Gamescope session at a lower internal
  resolution.
- Gamescope handles input, present, VRR and HDR; the OpenFG filter uses
  Gamescope's already-imported game texture instead of an external capture.
- `gamescope-3.17.4-openfg.patch` adds `GamescopeUpscaleFilter::OPENFG`, a
  composite shader (`cs_composite_openfg.comp`), CLI options
  (`--openfg-model`, `--openfg-gate`, `--openfg-preset`,
  `--openfg-sharpness`) and lazy `dlopen` integration with
  `libopenfg_gamescope_upscaler.so`.
- The OpenFG shared library borrows Gamescope's `VkInstance`, physical
  device, logical device and queues, uses `VK_IMAGE_LAYOUT_GENERAL` throughout
  to share command buffers with the compositor, and records the same
  `HybridUpscaler` / `NeuralUpscaler` / `PluginUpscaler` / `EasuUpscaler`
  pass into Gamescope's composite command buffer. The result is wrapped as a
  borrowed `CVulkanTexture` for the OpenFG composite shader with no extra copy
  for the Vulkan-native modes. Gamescope requests a second queue in its
  compute family for OpenFG gate preparation and plugin readback/upload;
  `CVulkanCmdBuffer` and the compositor output ring are untouched.
- Supported path: SDR RGBA8/BGRA8 input (UNORM or sRGB views normalised to raw
  sRGB sampling). Hybrid neural refinement runs at exact 2x/3x/4x model scales
  and falls back to EASU/RCAS inside OpenFG at fractional ratios; full-frame
  neural runs a v1 spatial `.ofg` model at exact scale (output `RGBA8_UNORM`);
  baseline mode (`--openfg-baseline`/`--openfg-easu-only`) runs EASU/RCAS
  without a model (output `RGBA32F`). External `plugin:<id>` uses the portable
  CPU RGBA8 bridge: Gamescope passes the input image and acquire timeline; the
  plugin library waits on the OpenFG queue, reads back RGBA8, runs process()
  on the host, uploads the RGBA8 output and keeps it in `GENERAL` layout for
  the composite shader. The ABI reports the output format so Gamescope wraps
  the borrowed texture correctly. HDR/10-bit, YCbCr, unsupported formats and
  library/model/gate/plugin/record errors fall back to Gamescope's built-in
  EASU/RCAS.
- Preemptive upscaling is enabled for `OPENFG` commits with the commit
  acquire point carried into the prepare wait. Hybrid/baseline replace the
  previous single output image with a configurable frame ring (default 3
  slots): `EasuUpscaler`, `NeuralTileRenderer` and `MaskRenderer` each ring
  their per-frame output images, host-written buffers (active/indirect/mask),
  and descriptor sets, while heavy neural planes/weights stay shared and are
  ordered by compute barriers. The compositor tracks one completion sequence
  per slot and only waits if a slot is reused while still in flight; hybrid
  gate results are deferred one frame via a gate recorded into the same
  compositor command, read once the completion counter confirms it finished.
  Gamescope's `vulkan_screenshot()` path, including PipeWire stream output and
  all-real-layers screenshots, runs the OpenFG composite too; screenshots skip
  recording a new gate pass so they cannot perturb the game frame schedule.
- This backend is a parked developer-only prototype and is not installed by
  default; the standalone PipeWire overlay is the primary no-patch product
  path. Stock Gamescope remains usable with its built-in FSR/NIS/SGSR filters
  through the wrapper. OpenFG Control's Backend choice is stored as
  `[scaler] backend = "auto" | "gamescope" | "standalone"`; `auto` selects
  the standalone overlay and `gamescope` explicitly selects this prototype.
- Remaining prototype limits: hybrid gate selection is one frame deferred and
  its CPU scoring pass still runs on the compositor thread after the previous
  gate command completes (no fence wait); the v1 plugin bridge remains a
  synchronous readback/process/upload path on the paint/commit thread; external
  plugins run inference on the CPU through the portable RGBA8 bridge; the
  library mapping is not `dlclose`d on exit; the integration is not yet
  upstreamed as a generic Gamescope hook. The local patch is self-contained
  and does not require a Gamescope PR to use.
- Build, wrapper options, tuning flags and validation details are in
  [`tools/scaler-gamescope/`](../tools/scaler-gamescope/README.md). The
  wrapper's stock-Gamescope path uses Gamescope's built-in FSR/NIS/SGSR to
  validate the render-scale workflow.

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
- Click-through is implemented on both Wayland (empty `wl_surface` input
  region) and X11 (`WM_HINTS.input = False` plus an empty `ShapeInput`
  region). `--click-through` forces it for any source/mode; fullscreen
  PipeWire enables it by default and `--no-click-through` keeps the window
  focusable. Because the overlay is non-focusable and input-empty, Escape is
  not delivered to it; stop the process from the terminal/tray until an OSD
  control exists.
- `--monitor N` selects SDL display index `N`. Fullscreen monitor selection is
  verified on X11 and Wayland; windowed X11 positions the window on the target
  display, while Wayland windowed placement is controlled by the compositor
  (clients cannot position xdg-toplevel windows).
- Explicit sync: when `SPA_META_SyncTimeline` and the release feature are
  negotiated, the acquire syncobj timeline point is waited via libdrm before
  the DMA-BUF copy is submitted, and the release point is signaled after the
  copy fence completes and before the buffer is queued back. The copy itself
  is pipelined: a per-frame copy timeline semaphore and per-slot fences let the
  main loop return a `Frame` immediately, and the upscaler/presenter waits on
  the copy timeline at GPU submission. Ring slots wait for their previous copy
  fence before reuse; buffers without explicit sync still use the one-block
  layout. Acquire waiting is currently CPU-side because Vulkan has no standard
  DRM syncobj timeline import; the copy/present pipeline itself is GPU-timelined.
  The DRM syncobj timeline wait uses an absolute `CLOCK_MONOTONIC` deadline.
- Live validation (KWin 6.8.4 Wayland/XWayland, RX 7900 XT, Spyro window at
  2560x1440): the portal restored the window capture, the producer negotiated
  the three-block SyncTimeline layout (`planes=3`, two syncobj fds), acquire
  and release points on KWin's shared syncobj timeline worked, headless capture
  ran 60 frames at ~161 fps, and a fullscreen click-through overlay on DP-1 ran
  300 frames at ~163 fps (EASU+RCAS GPU p50 ~0.25 ms). A longer interactive
  session ran 32,529 frames over 197 s at 164.8 fps; the user verified that
  mouse input passed through the empty Wayland input region and keyboard focus
  stayed with Spyro. `--present-timing` completed 120 frames at ~58 fps with
  capture-to-display p50 ~42 ms; that mode serializes the loop and is
  diagnostic only.
- Still missing: non-KWin portal producers and an automated PipeWire test
  without a portal picker.
- The scaler window is created hidden and shown only after capture starts, so
  it does not appear in the portal's window picker.

### Stock Gamescope without patching: Vulkan-layer feasibility

The only no-patch route into stock Gamescope is a Vulkan layer, so it only
covers Vulkan applications (native Vulkan, DXVK and vkd3d-proton; OpenGL/GLES
games are not covered unless they go through Zink). This is a feasibility
assessment, not an implemented path.

What stock Gamescope exposes to a Vulkan game is the implicit
`VK_LAYER_FROG_gamescope_wsi` layer (enabled with `ENABLE_GAMESCOPE_WSI=1`).
It hooks surface capabilities, `CreateSwapchainKHR` and `QueuePresentKHR`,
creates a Wayland surface plus a `gamescope_swapchain_factory_v2` protocol
object, and lets Mesa's Wayland WSI allocate and commit the swapchain images.
`GetPhysicalDeviceSurfaceCapabilitiesKHR` reports the game window extent as
`currentExtent`. On the X11 bypass path, `QueuePresentKHR` compares the cached
window rect against the swapchain extent and returns `VK_ERROR_OUT_OF_DATE_KHR`
when they differ (unless the Gamescope force-extent flag is set); the native
Wayland path relies on the Wayland surface commit and Gamescope protocol
feedback.

A spatial-upscaler layer would therefore need to:

1. Report the lower render extent to the game while creating a larger
   output-resolution swapchain/present buffer, or wrap/replace the Gamescope
   WSI presentation path.
2. Intercept `QueuePresentKHR`, run the OpenFG upscale from the game-rendered
   region into the output image, and forward synchronized present semaphores
   to the downstream WSI layer. Because the source and output overlap in the
   same swapchain image, this needs a temporary image and an extra copy or
   pass.
3. Coexist with `VK_LAYER_FROG_gamescope_wsi` (implicit-layer ordering is
   fragile) or disable it and reimplement its `gamescope_swapchain` protocol
   interaction, feedback, present timing and X11-bypass behavior.
4. Obtain the output resolution/scale (for example an explicit user setting)
   and keep HDR/10-bit out of scope.

The main blockers are not the upscaler shader: they are the Gamescope WSI
extent/window check on the X11 bypass path, ownership of presentation by
Mesa's Wayland WSI plus the Gamescope protocol, layer ordering with the
implicit Gamescope WSI layer, and the extra copy/synchronization for
in-place upscaling. A stock-Gamescope layer is therefore not a drop-in
solution today. A realistic prototype would either wrap/replace the Gamescope
WSI layer for Vulkan apps (still no Gamescope binary patch, but a separate
layer with a large maintenance surface) or upstream a small generic
compositor upscaler hook. Until then, the standalone PipeWire overlay is the
primary no-patch product path, and the patched Gamescope prototype stays
parked as developer-only.

## Interfaces

```cpp
struct Frame {
    vk::Image image;
    vk::ImageView view;
    vk::Extent2D extent;
    vk::Format format;
    uint64_t sequence;
    uint64_t timestampNs;
    vk::Semaphore readySemaphore;  // optional capture-copy timeline
    uint64_t readyValue;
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

The production PipeWire source uses a three-image ring. For DMA-BUF frames the
main thread submits a GPU copy into the next ring slot and returns a `Frame`
carrying `readySemaphore`/`readyValue`; the upscaler/presenter submit waits on
that timeline semaphore. The PipeWire buffer stays checked out until the
slot's copy fence completes, then its release point is signaled (when
negotiated) and the buffer is queued back. The shared-memory path copies
through staging and waits synchronously. This keeps buffer ownership and
synchronization explicit and avoids doing Vulkan work on the PipeWire data
thread.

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
- Model format versioned; external upscaler frameworks can use the portable
  `plugin:<id>` C ABI in [`PLUGINS.md`](PLUGINS.md) (slow CPU RGBA8 bridge for
  framework iteration; built-in Vulkan hybrid remains the fast path).

### Temporal approximation

- Recurrent model with estimated flow, warped history and a confidence gate.
- Reset on scene cuts; protect HUD/text; fall back to spatial on low
  confidence.
- Not a replacement for engine-data temporal upscaling.

## Neural spatial upscaling

### Runtime and model generations

The first training-lane package (`v0`/`v1` proxy) is a 20-channel,
3-residual-block CNN with a PixelShuffle 2x head and 24,452 parameters;
`spatial-2x-v3-synthetic` is the public synthetic-only candidate for that
architecture. Plain `--filter neural` runs these non-residual models on the
full frame through the zero-copy Vulkan backend. The full-frame path measured
7.0 ms p50 / 8.8 ms p95 GPU at 720p -> 1440p and 15.3 ms p50 at 1080p -> 4K on
the RX 7900 XT in earlier tests; the optional ncnn `.param` path is a
CPU-readback validation backend (~32 ms p50) and is not the production path.

The current hybrid backend uses the **v7 EASU-anchored residual family**
(48 channels, 5 residual blocks, 6 input channels; 215,676 / 222,171 / 231,264
parameters at 2/3/4x; synthetic/permissive packages):

- 2x: <https://huggingface.co/SkyIsNotGreen/openfg-spatial-2x-v7-residual-synthetic>
- 3x: <https://huggingface.co/SkyIsNotGreen/openfg-spatial-3x-v7-residual-synthetic>
- 4x: <https://huggingface.co/SkyIsNotGreen/openfg-spatial-4x-v7-residual-synthetic>

The model takes six input channels — low-resolution RGB plus the scale x scale
box-downsampled quantized EASU baseline — and outputs a PixelShuffle
scale-matched signed residual clamped below at `-0.01`, added to the live
EASU baseline. Because the residual is anchored to EASU, unselected pixels
copy the EASU result bit-for-bit. The runtime loader and tiled/composite path
accept scale 2/3/4 residual models, channels up to 64 (v7 uses 48), and the
scale-aware gate JSON contract; residual models are accepted only by
`--filter hybrid`.

Synthetic demo strips from the public package test vectors (EASU / v7 hybrid /
native high-resolution reference, with an identical crop region across panels;
the runtime sees only the low-resolution input): [2x](assets/neural-v7/x2.jpg),
[3x](assets/neural-v7/x3.jpg), [4x](assets/neural-v7/x4.jpg).

The sparse runtime's active-block halo is derived from network depth (12
convolution layers for 5 residual blocks need a 2-block/16px low-res halo,
versus 1 block for the 3-block v6 network). Scale-aware gate features match
the training reference within 1.6e-4 across scales 2/3/4. With the fine-motion
attention and async pipeline work, local 40-frame GravityMark validation
(balanced preset, RX 7900 XT, 0000:07:00.0) measures x2 GPU p50 **2.87 ms** /
prepare 0.44 ms / 245 fps; x3 **1.21 ms** / 0.19 ms / 606 fps; x4 **1.30 ms**
/ 0.18 ms / 550 fps (earlier FP16-only build 2.74 / 1.23 / 1.29 ms; EASU
baseline 0.20 / 0.09 / 0.26 ms; pre-optimization baseline 6.50 / 2.89 /
2.91 ms). The tiled convolution
kernel packs weights for vec4 loads, computes 2x1 pixel pairs over six z
slices, and uses FP16 weight storage/packed FP16 accumulation when
`shaderFloat16` and `storageBuffer16BitAccess` are available; otherwise it
uses the FP32 fallback (4.40 / 1.89 / 1.92 ms). The training reference
6%-patch PyTorch latency is 0.82 / 0.75 / 0.75 ms, so further kernel work
(progressive halo, Winograd, cooperative matrix) remains; see
[OPENFG-WHITEPAPER.md](OPENFG-WHITEPAPER.md) and the model cards for
full-model metrics.

### Fine-grid hybrid attention

EASU/RCAS remains the full-screen baseline. On the active motion path
(`--motion-threshold > 0`) gate preparation runs on a dedicated compute queue
with a timeline semaphore when available, overlapping the next capture wait;
EASU is recorded in the main present submission, while the gate stage samples
only the low-resolution frame. The host reads per-tile data for causal
selection (see [GATE.md](GATE.md) for pass details):

- fine grid: 16x16 low-resolution tiles (3,600 at 720p, 8,160 at 4K);
- coarse motion grid: 64x64 low-resolution tiles with full +/-8 px integer
  block search, changed-fraction/residual telemetry and direction-coherent
  heavy-pan fallback at 4.5 px/frame;
- fine motion detector (`gate_fine_motion`): per-16px-tile raw and 3x3-smoothed
  luma differences (`gate_luma` fast path or `gate_fuse_low` when flicker or
  debug is requested), changed fractions (>2/255, >4/255) and peak changes.
  The 3x3 smoothed field is shared-memory staged on the common 16px path; a
  frame-median-relative threshold (clamped to 0.4-2.0 luma/255) arms each fine
  tile for `--activity-ms` (120 ms) and requires `--settle-frames` before it
  becomes eligible, so subtle coherent motion is detected despite TAA/dither
  noise;
- detail salience: separable 16x16 DCT outer radial band (`u^2+v^2 >= 13^2`)
  scored as `rms_hf * sqrt(hf_fraction)`;
- candidate score: `max(0, salience)` times optional flicker deadzone penalty
  times a relative-motion boost `1 + 0.30 * (rel_motion - 1)` (rel_motion is
  motion strength over the frame median, clamped 0..8) times `6x`
  previous-selection hysteresis;
- selection: eligible fine seeds plus previously selected tiles are grown
  greedily with a `2.0` adjacency bonus into neighbouring tiles (including
  non-seed neighbours with valid salience), keeping blobs coherent and
  expanded halo blocks bounded; budget is `--preset`/`--tile-budget` of
  eligible seeds capped by `--max-neural-area` (6%). Previous-selected tiles
  stay eligible candidates, which removes static-item flicker on repeated
  near-static frames.

`record()` executes the residual model only on selected tiles using sparse
8x8-block active lists and composites active blocks into a pre-filled EASU
image; pixels outside selected fine tiles remain bit-exact EASU. The legacy
31-feature logistic gate and its cached `GateFeaturePass` remain available
through `--motion-threshold 0 --tile-size 128`, fixed-vector tests and optional
`--frame-gate`/OOD abstention. `--debug-tiles` visualizes selected tiles
(green), active/moving tiles (yellow) and inactive areas; `--debug-csv`,
`--debug-motion-csv`, `--debug-fine-csv` (including fine-motion metrics) and
`--record-input`/`--source-timestamps` provide diagnostics/replay.

### Tuning options

The validated defaults stay neutral; all options are available as
`openfg-scaler --filter hybrid` CLI flags:

| Option | Default | Meaning |
|---|---:|---|
| `--sharpness F` | `4` | RCAS sharpness on the EASU baseline (`0..20`, `0` = max) |
| `--detail-gain F` | `1.0` | Scales the neural residual before alpha blending (`0..4`) |
| `--neural-sharpen F` | `0.0` | Masked 5-tap cross unsharp inside the neural blend (`0..4`) |
| `--flicker-weight F` | `0` | Temporal HF flicker deadzone penalty (`0` = off; GravityMark test value `8`) |
| `--preset ...` / `--tile-budget F` | `balanced` / preset | Candidate tile fraction |
| `--max-neural-area F` | `0.06` | Hard cap on neural-refined area fraction |
| `--motion-threshold`, `--heavy-pan-speed`, `--heavy-pan-frames`, `--settle-frames`, `--activity-ms` | see `--help` | Motion scheduling |

On GravityMark 2560x1440 reference pairs, `--detail-gain 1.25` improved LPIPS
by about 0.0005 at a small PSNR cost (`-0.02 dB`), and `--neural-sharpen 0.5`
improved LPIPS by about 0.0008 with slightly better SSIM at ~+0.02-0.03 ms GPU
p50. Higher sharpen values (1.0-2.0) traded PSNR more heavily; defaults remain
off until tuned per preference.

`openfg-scaler` loads `[scaler]` defaults from the OpenFG config file
(`$OPENFG_CONFIG`, else `$XDG_CONFIG_HOME/openfg/conf.toml`) with
`CLI > config > preset/default` precedence. Supported keys:
`backend`, `neural_enabled`, `filter`, `preset`, `tile_size`, `sharpness`,
`detail_gain`, `neural_sharpen`, `flicker_weight`, `max_neural_area`, `model`,
and `gate`. `backend` is `auto` (standalone PipeWire overlay), `gamescope`
(parked developer prototype), or `standalone` for Control/CLI launches; the
standalone `openfg-scaler` process itself always runs its own pipeline. Config-sourced
hybrid model/gate/tuning values are cleared or reset when CLI flags override
`--filter` to a non-hybrid path; explicit CLI tuning flags on a non-hybrid
filter still error.

**Opt-in separation.** EASU+RCAS is the safe baseline. Neural upscaling is
experimental and requires `neural_enabled = true` before a config-sourced
`filter = "neural"` or `"hybrid"` is used. Without the opt-in, `openfg-scaler`
prints a warning and runs EASU+RCAS; an explicit command-line `--filter
neural|hybrid` still works (for power users/tests) and can reuse stored
model/gate paths. This keeps people who do not want neural work, or whose GPU
lacks the needed features, on the baseline. No model weights or game captures
are bundled.

`openfg Control`'s **Upscaler** page now separates the baseline and neural
controls into two groups: **Companion scaler baseline · EASU + RCAS** (backend
selector `auto`/`gamescope`/`standalone`, baseline filter and RCAS sharpness)
and **Neural upscaling · experimental opt-in** (opt-in checkbox, package
selector scanning `~/.local/share/openfg/models` or `OPENFG_MODELS_DIR`,
model/gate browse, detected scale/package status, preset, max neural area,
detail gain, neural sharpen, flicker weight and tile size). "Check setup"
validates the selected backend (short headless synthetic test for standalone,
or wrapper/patched-Gamescope/library/model prerequisites for Gamescope);
"Launch scaler…" opens a geometry dialog. The standalone path takes a
PipeWire game window or monitor, input/crop/output sizes, fullscreen and
optional GPU and starts `openfg-scaler`; the Gamescope path adds a **Game
command** field and launches `openfg-scaler-gamescope` with the explicit
current settings. Logs go to `$XDG_STATE_HOME/openfg/scaler.log`. The plain
and TUI CLI config editors expose the same keys (including `scaler_backend`)
in a Companion scaler / neural upscaling group. GUI saves write all `[scaler]`
keys, and profiles preserve them. Tray controls do not configure the scaler.

### Integer scales x2 / x3 / x4

The v7 family provides dedicated integer-scale models 2x (720p -> 1440p,
1080p -> 4K), 3x (360p -> 1080p) and 4x (360p -> 1440p); fractional ratios
such as 1080p -> 1440p remain EASU/RCAS. The hybrid runtime supports scales
2/3/4 through the loader, tiled prepare/shuffle, mask/composite mapping and
gate feature slicing, with the gate JSON's embedded `scale` checked against
the model. EASU+RCAS itself supports generic output ratios via `--scale 1..4`
/ `--output WxH`. Measured EASU+RCAS GPU p50 on the deterministic test pattern
(RX 7900 XT, headless, 60 frames):

| Source -> output | Ratio | EASU+RCAS GPU p50 |
|---|---:|---:|
| 1280x720 -> 2560x1440 | 2x | 0.351 ms |
| 1280x720 -> 3840x2160 | 3x | 0.661 ms |
| 1280x720 -> 5120x2880 | 4x | 1.225 ms |
| 1920x1080 -> 3840x2160 | 2x | 0.661 ms |

x3/x4 two-stage prototype benchmark (GravityMark default-camera frames
19/29/39; source 640x360, 1440p high reference; x3 reference downsampled to
1080p):

| Path | PSNR | SSIM | LPIPS | GPU p50 (stages) |
|---|---:|---:|---:|---:|
| x2 EASU 720p -> 1440p | 27.89 | 0.9568 | 0.0991 | 0.33 ms |
| x2 hybrid 720p -> 1440p | **28.07** | **0.9581** | **0.0949** | 0.24 prep + 0.46 ms |
| x3 direct EASU 360p -> 1080p | 22.98 | 0.8726 | **0.2222** | 0.16 ms |
| x3 two-stage EASU | 22.96 | 0.8734 | 0.2286 | ~0.28 ms |
| x3 two-stage hybrid | **23.02** | **0.8747** | 0.2263 | 0.24 prep + ~0.62 ms |
| x4 direct EASU 360p -> 1440p | 22.59 | 0.8508 | **0.2799** | 0.28 ms |
| x4 two-stage EASU | 22.61 | 0.8538 | 0.2833 | ~0.61 ms |
| x4 two-stage hybrid | **22.69** | **0.8549** | 0.2821 | 0.24 prep + ~0.79 ms |

Two-stage hybrid gave small PSNR/SSIM gains at x3/x4 but lost to direct EASU
on LPIPS and cost roughly 2-4x the GPU work, so it is not used. Dedicated v7
3x/4x residual packages replace it; EASU/RCAS remains the full-screen baseline
and HDR/unsupported-ratio fallback.

Runtime sparse hybrid quality on GravityMark frames 19/29/39 (balanced, 6%
area cap; full model metrics are in the package model cards):

| Scale / output | Method | PSNR | SSIM | LPIPS | DISTS |
|---|---|---:|---:|---:|---:|
| 2x 720p -> 1440p | EASU | 27.893 | 0.95679 | 0.09909 | 0.03021 |
| 2x 720p -> 1440p | sparse v7 (fine motion) | **28.161** | **0.95930** | **0.09474** | 0.0276 (pre-change) |
| 3x 360p -> 1080p | EASU | 22.975 | 0.87261 | 0.22219 | 0.10417 |
| 3x 360p -> 1080p | sparse v7 (fine motion) | **23.045** | **0.87630** | **0.21595** | 0.10097 (pre-change) |
| 4x 360p -> 1440p | EASU | 22.586 | 0.85085 | 0.27990 | 0.11820 |
| 4x 360p -> 1440p | sparse v7 (fine motion) | **22.682** | **0.85428** | **0.27399** | 0.11510 (pre-change) |

### Validation and measured results

- The v6 residual hybrid passed the earlier 82-frame local validation board
  targets with the legacy 40% gate (macro LPIPS improvement across boost
  categories, DISTS improvements, bounded PSNR/SSIM drops). The newer fine-grid
  DCT attention path has separate GravityMark reference-pair and live-game
  validation below; a full board LPIPS re-run with the DCT path is pending.
- `tools/test_hybrid_v6.py` (local, skip 77 without the v6 package) checks
  motion-gated DCT selection, bit-exact EASU outside selected tiles,
  detail-gain/neural-sharpen isolation, `[scaler]` config/CLI precedence, and
  scale-3/4 hybrid/full-neural execution with synthetic constant-output
  models. `tools/test_openfg_config.py` covers GUI config scaler round-trips,
  opt-in defaults, model-package discovery and launch-argument construction;
  `tools/test_openfg_cli_ui.py` covers the CLI scaler config group.
- `tools/test_hybrid_v7.py` (local, skip 77 without the three v7 packages)
  checks package test-vector parity for x2/x3/x4 (max 1 LSB), gate/model scale
  mismatch rejection, sparse selection, and bit-exact EASU outside selected
  tiles for every multiplier.
- GravityMark real-content checks: DCT detail detector captured 34.65% of
  positive neural gain at 6% vs 30.20% for the prior `hf1_max` detector on 12
  real 1440p-reference frames; calibrated flicker weight 8 preserved 99.8% of
  stationary and 99.7% of moving-camera selections while suppressing 99.9% of
  synthetic flicker-patch tiles.
- Live Spyro validation: x2 1280x720 -> 2560x1440 earlier matched the 165 Hz
  source at 164.9 fps; the post-fine-motion pass on the 144 Hz monitor hit its
  143.9 fps cap (prepare p50 0.44 ms, GPU p50 3.13 ms). x3 (640x350 ->
  1920x1050) and x4 (640x350 -> 2560x1400) were user-validated artifact- and
  flicker-free after the selection persistence fix; x4 ran at 165 fps when
  game and scaler were both on DP-1. A 144 Hz x3/x4 menu diagnostic showed
  selection churn collapsing after persistent previous-selection candidates.
  The apparent bobbing-gem "jump" was confirmed as source-pixel quantization
  at 640x350 amplified by 3x/4x spatial scaling, not a selection artifact.
- Residual history (motion-compensated previous residual blending) was
  prototyped and rejected: on real GravityMark reference pairs it worsened
  PSNR/SSIM/LPIPS; the code was removed to keep the active path simple.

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
- Gamescope prototype (patched Gamescope 3.17.4, nested Wayland backend,
  RADV 26.3.3 / RX 7900 XT, v7 2x model):
  - `vkcube` 1280x720 -> 2560x1440 ran with OpenFG hybrid selection active
    (216 of 3600 16px tiles at the 6% cap).
  - A static 1280x720 test frame upscaled to a 2560x1440 full-composition
    screenshot matched standalone `openfg-scaler --filter hybrid` EASU/RCAS
    output within 1 LSB (PSNR 60.84 dB, max diff 1; 5.35% of pixels differ by
    1 LSB from Gamescope's output/colour rounding).
  - Alternating two 1280x720 frames reported `hybrid=1 selected=216`; its
    screenshot matched the matching hybrid reference frame at PSNR 48.35 dB
    versus 13.10 dB for the other frame and 47.21 dB for EASU-only. The
    remaining difference is localized to tile-selection history differences.
    With the deferred gate + 3-slot ring active, a slow alternating run matched
    the matching hybrid reference at 48.25 dB versus 13.10 dB for the wrong
    frame; debug CSV reported `wait_ms = 0` (max selection CPU ~0.52 ms).
    Sync fallbacks (`RING=1, DEFERRED_GATE=0` and ring 3 with deferred gate
    off) also matched (48.35 / 48.27 dB).
  - Missing model/gate uses the OpenFG EASU/RCAS baseline and matched
    standalone EASU/RCAS within 1 LSB; a missing library falls back to
    Gamescope's built-in EASU/RCAS with a clear log message and no crash.
  - All-real-layers (type 2) screenshot through `vulkan_screenshot()` also
    matched standalone EASU/RCAS within 1 LSB; a fractional 1920x1080 ->
    2560x1440 run logged the hybrid EASU/RCAS scale fallback and rendered
    normally.
  - Full-frame neural with a synthetic v1 2x `.ofg` model matched standalone
    `openfg-scaler --filter neural` pixel-for-pixel (mean 0, max diff 0) at
    1280x720 -> 2560x1440; a v2 residual model was rejected with
    `residual .ofg models require --filter hybrid` and fell back safely.
  - The example `plugin:example.upscaler` plugin through Gamescope matched
    standalone `openfg-scaler --filter plugin:example.upscaler` and 2x
    nearest-neighbour output pixel-for-pixel (mean 0, max diff 0); the host
    readback/process/upload bridge is synchronous and for compatibility rather
    than high-refresh use.
  - Gamescope enables `storageBuffer16BitAccess` when supported so OpenFG
    uses its packed FP16 weight path (the initial FP32-only prototype dropped
    the same 300-frame FIFO smoke from ~150 to ~80 fps). With FP16 and the
    earlier dedicated-queue/preemptive update, `vkcube` 300-frame FIFO at
    1280x720 -> 2560x1440 measured ~2.16 s versus ~1.98 s FSR. With the
    deferred gate + 3-slot ring it now measures ~2.00 s
    (1.993/2.000/2.006 s) versus ~1.99 s FSR (1.996/1.989/1.995 s) — parity
    in this artificial smoke, not a real-game benchmark.
  - A fractional 1920x1080 -> 2560x1440 `vkcube` run logged
    `fallback=unsupported output scale or tile count` on every frame and
    rendered normally. Missing model/gate, missing plugin, missing library
    and v2 neural residual fallback all logged clear errors and produced valid
    frames; baseline ring and type-2 all-real-layers screenshots matched
    standalone EASU/RCAS within 1 LSB.

## Milestones

1. ~~PipeWire capture + EASU/RCAS + windowed/fullscreen present~~ (first
   slice).
2. Integer scaling, aspect ratio, sharpness, present timing.
3. HDR and VRR.
4. Neural spatial backend behind the same interface.
5. ~~PipeWire capture backend behind the same interface.~~
6. Upscale/FG ordering study.
7. ~~Gamescope-style backend prototype (3.17.4 patch, C ABI shared library,
   `--filter openfg` with EASU/RCAS baseline, full-frame neural, plugin
   bridge, dedicated queue, preemptive upscaling, deferred cross-frame hybrid
   gate selection, output-image ring, screenshot/PipeWire stream integration
   and Backend selector).~~ Asynchronous plugin scheduling, a Vulkan-native
   plugin ABI and an upstreamable generic hook remain follow-up work; the
   local patch needs no Gamescope PR to use.

## Licensing

MIT-compatible code only. FidelityFX FSR1/EASU/RCAS code is MIT; verify model
and dataset licenses before shipping weights. No NVIDIA DLSS code/weights and
no Lossless Scaling assets.
