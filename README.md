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

**Status:** `v0.2.0` — the layer is core feature-complete and real-game tested
on RDNA3. It includes the FidelityFX default, static-UI mask, activation gate,
hidden-extra sRGB swapchains for native games such as Path of Exile 2,
click-to-attach saved games, per-game and video profiles, live runtime control,
a translucent OSD/tray, and a customizable in-game overlay with rich telemetry,
themes and a live GUI preview. The companion `openfg-scaler` has working
PipeWire/DMA-BUF capture, EASU/RCAS, opt-in residual neural hybrid, click-through
presentation and explicit sync; broader hardware validation and distribution
packages remain open. See the [technical white paper](docs/OPENFG-WHITEPAPER.md)
for the full design.

## Features

| Feature | Support |
|---|---|
| **Frame insertion** | 2x, 3x and 4x |
| **Backends** | FidelityFX optical flow (default), OpenFG flow, linear blend, hold, timing-only off |
| **GPUs** | Same-GPU (OpaqueFd) and same-vendor cross-GPU (DMA-BUF) |
| **Pacing and gate** | Adaptive or capped source, fractional fill target, activation threshold, refresh-aware presented cap, read-only VRR state |
| **Display** | 8-bit and 10-bit/HDR half-float swapchains; multiple swapchains per device; hidden extra images for sRGB swapchains |
| **Profiles and control** | Per-game TOML profiles, saved games, video profiles, live runtime control, Qt control panel, CLI/TUI, translucent OSD, global hotkeys and tray |
| **HUD** | Static-UI mask plus customizable translucent FPS overlay with `pixel`/`compact` fonts, detail levels, rich telemetry, graph, themes and live preview |
| **Companion scaler** | `openfg-scaler`: PipeWire ScreenCast capture, DMA-BUF explicit sync, EASU/RCAS, optional neural v7 residual hybrid, SDL3 presenter and click-through fullscreen overlay |
| **Plugins** | Manifest-validated external upscaler and frame-generator plugins |
| **Tooling** | `openfg-gpu-probe`, `fg-lab`, `scaler-gpu`, `scaler-lab`, model validator, benchmarks, log reports and support bundles |

## Quick start

Build and install for the current user with one command:

```sh
git clone https://github.com/sky-is-green/openfg
cd openfg
scripts/install-local.sh        # builds and installs under ~/.local
```

The installer checks build dependencies, reports optional features, builds and
installs the layer, CLI, probe, scaler, docs, GUI helpers and desktop entries,
creates `~/.config/openfg/conf.toml` if missing, and runs `openfg-cli validate`
and `openfg-gpu-probe`. It stages files and replaces them with atomic renames,
so reinstalling while a Vulkan app is running does not overwrite the mapped
`libopenfg-layer.so` in place. See [docs/BUILDING.md](docs/BUILDING.md) for
options, manual builds, Arch packaging and uninstall.

```sh
openfg-gui                      # or: openfg-cli ui (terminal UI)
openfg-cli doctor               # check install, config, layer manifest and profile paths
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

The layer is installed implicitly, so every Vulkan process loads it in standby.
With `enabled = true`, saved games in `games.json`, detected video players and
per-game profiles start automatically; for any other running Vulkan window use
**Pick game window…** in `openfg-gui`, or set `OPENFG_ENABLE=1` in a launch
option. Use `DISABLE_OPENFG=1` to bypass the layer for one process.

## Using OpenFG

- **Control panel, terminal UI, live OSD, hotkeys and saved games:**
  [docs/CONTROL.md](docs/CONTROL.md). Start with `openfg-gui` or
  `openfg-cli ui`; `openfg-osd` and `openfg-tray` provide live controls.
- **In-game overlay and themes:** [docs/OVERLAY.md](docs/OVERLAY.md) for
  layout, items, graph, presets and the live preview; see
  [docs/THEMING.md](docs/THEMING.md) for user-made color themes.
- **Configuration reference:** [docs/CONFIG.md](docs/CONFIG.md) lists every
  layer, overlay, video and scaler setting, environment overrides, launch
  options and per-game profiles.
- **Pacing, activation gate and latency:** [docs/LATENCY.md](docs/LATENCY.md)
  explains the efficiency threshold, fractional fill, VRR state detection,
  measured latency and generator cost.
- **Backends and HUD mask:** [docs/FFX.md](docs/FFX.md) covers FidelityFX
  optical flow, the static-UI mask and measured quality/performance.
- **GPU support:** [docs/GPU-SUPPORT.md](docs/GPU-SUPPORT.md) lists Vulkan
  requirements, vendor status and the mixed-vendor cross-GPU limitation.
- **Video:** [docs/VIDEO.md](docs/VIDEO.md) covers Vulkan video players,
  scene-cut behavior and remaining video limits.
- **Companion scaler, neural upscaling and plugins:**
  [docs/SCALER.md](docs/SCALER.md), [docs/GATE.md](docs/GATE.md) and
  [docs/PLUGINS.md](docs/PLUGINS.md). Neural upscaling is an explicit opt-in;
  no model weights or captures are bundled.
- **Testing, benchmarks and reports:** [docs/TESTING.md](docs/TESTING.md),
  [docs/BENCHMARK.md](docs/BENCHMARK.md) and
  [docs/REPORTING.md](docs/REPORTING.md). A quick check is:

  ```sh
  ctest --test-dir build --output-on-failure
  openfg-cli doctor
  ```

## How it works

1. The layer hooks instance/device/swapchain/present and leaves the application
   untouched.
2. Two real frames are copied to the compute backend, which estimates optical
   flow and renders intermediate frames at `t=0.5` (`0.25/0.5/0.75` for 4x).
3. Generated frames are presented before the current real frame. Static HUD
   text is detected and copied from an unwarped source so it cannot double.
4. Anything unsupported falls back to passthrough. Hidden extra images on sRGB
   swapchains keep application-visible image counts and indices unchanged.

The full architecture, synchronization protocol and evaluation are in the
[technical white paper](docs/OPENFG-WHITEPAPER.md).

## Limitations

- OpenFG is a Vulkan layer and only sees Vulkan-presenting applications.
  VLC 3/OpenGL and similar non-Vulkan players cannot be hooked.
- The static-UI mask covers screen-locked text; moving or animated UI and
  moving subtitles can still ghost.
- Mixed-vendor cross-GPU is unsupported. RDNA3 is validated; NVIDIA, Intel and
  RDNA1/RDNA2 are expected to work but need hardware validation.
- The present queue and blit commands must share a queue family, and extra
  swapchain images are acquired with a zero timeout; no spare image means a
  frame is shown without interpolation.
- Overlay fonts are built-in bitmap `pixel`/`compact` faces; custom TTF fonts
  are not implemented. Live layout changes use **Apply layout to active game**;
  hand edits to `conf.toml` apply on the next game launch.
- The OSD is a normal Qt window and can be hidden by an exclusive-fullscreen
  bypass. Global hotkeys need the tray and desktop portal clients.
- Neural upscaling is experimental and opt-in; public v7 packages are
  synthetic/permissive candidates, not real-game quality claims. The scaler
  capture path does not yet support HDR or VRR, and input-to-photon latency is
  not measured.
- The layer's backend Vulkan device/instance is intentionally leaked at process
  exit because destroying it while the application device has imports can hang
  RADV; per-swapchain resources are still destroyed.

See the linked topic docs for detailed caveats and test procedures.

## Roadmap

The full working checklist is in [docs/ROADMAP.md](docs/ROADMAP.md). The main
open near-term items are an isolated Vulkan validation-layer smoke pass, legacy
saved-game/profile migration, additional overlay extras (TTF fonts, item
ordering/per-item detail, optional GPU/CPU metrics), auto-tuning the gate and
multiplier, reducing start/stop churn and HDR/VRR-aware pacing, compatibility
profiles, broader GPU/HDR/multi-monitor validation, and AUR/release packaging.
Recent 0.2.0 work includes the hidden sRGB swapchain pacing fix, richer overlay
telemetry and live preview, `openfg-cli doctor`, the version bump and atomic
local installation.

## Documentation

| Document | Contents |
|---|---|
| [docs/OPENFG-WHITEPAPER.md](docs/OPENFG-WHITEPAPER.md) | Full design, implementation and evaluation |
| [docs/CONTROL.md](docs/CONTROL.md) | Control panel, CLI/TUI, OSD, hotkeys, saved games and support bundles |
| [docs/CONFIG.md](docs/CONFIG.md) | Complete config reference, profiles, environment and launch options |
| [docs/OVERLAY.md](docs/OVERLAY.md) | Overlay layout, items, graph, live preview and themes |
| [docs/THEMING.md](docs/THEMING.md) | Authoring user overlay themes |
| [docs/LATENCY.md](docs/LATENCY.md) | Activation gate, pacing, fractional fill, VRR and latency |
| [docs/FFX.md](docs/FFX.md) | FidelityFX backend, static-UI mask and measurements |
| [docs/GPU-SUPPORT.md](docs/GPU-SUPPORT.md) | Vulkan requirements, vendor matrix and cross-GPU limitation |
| [docs/VIDEO.md](docs/VIDEO.md) | Vulkan video setup, scene-cut guard and video limits |
| [docs/SCALER.md](docs/SCALER.md) | Companion scaler architecture, capture, neural hybrid and validation |
| [docs/GATE.md](docs/GATE.md) | Tile gate and neural selection details |
| [docs/PLUGINS.md](docs/PLUGINS.md) | External upscaler and generator plugin ABI |
| [docs/TESTING.md](docs/TESTING.md) | Install checks, test matrix and reporting checklist |
| [docs/BENCHMARK.md](docs/BENCHMARK.md) | Live benchmark/telemetry mode and CSV/JSON fields |
| [docs/REPORTING.md](docs/REPORTING.md) | Layer-log metrics and `openfg-report` |
| [docs/BUILDING.md](docs/BUILDING.md) | Build dependencies, install, uninstall and packaging |
| [docs/ROADMAP.md](docs/ROADMAP.md) | Full implemented/open checklist and research items |
| [docs/GPUOPEN.md](docs/GPUOPEN.md) | AMD GPUOpen suite audit and integration candidates |
| [docs/VISION-RESEARCH.md](docs/VISION-RESEARCH.md) | Own-flow/FX, DLSS5/JEPA/RIFE and licensing review |
| [docs/MODEL-CONTRACT.md](docs/MODEL-CONTRACT.md) | Neural model package and test-vector contract |
| [tools/scaler-lab/DATASET.md](tools/scaler-lab/DATASET.md) | scaler-lab dataset schema and capture protocol |
| [CONTRIBUTING.md](CONTRIBUTING.md) | Build/test workflow, licensing rules and pull-request checklist |

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) for the build and test commands,
licensing rules and pull-request checklist. Bug reports and hardware test
reports are welcome via issues; [docs/TESTING.md](docs/TESTING.md) has the
layer reporting checklist.

## License

MIT. See [LICENSE](LICENSE) and [THIRD_PARTY.md](THIRD_PARTY.md). FidelityFX
Optical Flow is AMD MIT-licensed code; keep the notices under
`share/licenses/openfg/ffx/` when redistributing binaries.
