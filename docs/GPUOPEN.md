# AMD GPUOpen suite audit

Snapshot: 2026-12-30. This covers the three GPUOpen GitHub organisations
(`GPUOpen-Effects`, 22 repositories; `GPUOpen-LibrariesAndSDKs`, 88; and
`GPUOpen-Tools`, 66) and separates what OpenFG already uses from what could
still be useful, what requires engine inputs OpenFG does not have, and what is
outside the MIT/public-weights boundary.

## Bottom line

- **Already integrated:** AMD FidelityFX Super Resolution 1.0 EASU/RCAS
  (`GPUOpen-Effects/FidelityFX-FSR`, MIT) in the companion scaler, and
  FidelityFX Optical Flow 1.1.2 plus its SPD downsampler
  (`GPUOpen-LibrariesAndSDKs/FidelityFX-SDK`, MIT) in the layer.
- **No newer optical flow:** SDK 2.4.0 ("Redstone") still ships the same
  optical-flow shaders as the v1.1.4 tree vendored here; only the copyright
  year differs upstream. SPD is also unchanged apart from the copyright year.
- **FSR 3.1.6 Frame Generation** is MIT source, including a Vulkan swapchain,
  and is the most substantial unused code in the suite. It is not a drop-in
  implicit-layer backend: it expects application motion vectors and depth
  (for disocclusion and priority), plus a swapchain integration. Its useful
  reusable ideas are the inpainting pyramid, depth/visibility-driven
  disocclusion handling, HUD/UI composition contract, and presentation
  pacing.
- **FSR 2.3.4 / FSR 3.1.6 Upscaling** are temporal upscalers that need
  render-resolution colour, depth, motion vectors, jitter and temporal
  history. They do not fit a window-capture spatial scaler and the implicit
  layer cannot see those render targets.
- **FSR 4.1.2 Upscaling, FSR 4.0.2 Frame Generation and FSR 4.0.0 Swapchain**
  are ML effects distributed as signed binaries/weights, not MIT source and
  not usable here. FSR Ray Regeneration and Radiance Caching are unrelated
  ML rendering effects.
- **Best small win found and landed:** the vendored FidelityFX optical-flow
  luma shader already supports PQ and scRGB decode. OpenFG previously
  hard-coded the LDR transfer function and `{1, 1}` luminance; it now passes
  the swapchain colour space and captured `VkHdrMetadataEXT` luminance to the
  FFX path. See [FFX.md](FFX.md).
- **Next candidates, in order:** (1) experiment with FSR 3's inpainting
  pyramid for low-confidence/hole regions in our interpolation; (2) use
  FidelityFX LPM (and FSR1's SRTM/TEPD utilities) if the scaler gains an HDR
  path, keeping the neural path SDR-only; (3) use AMD's offline/profiling
  tools (RGA, RenderDoc, RMV, GPU PerfAPI, GPU Reshape) to optimise the v7
  neural convolution kernels. A full FSR3-FG backend only makes sense if a
  future integration can supply depth and motion vectors.

## Licence boundary

- `FidelityFX-SDK` 2.4.0's `docs/license.md` has a restrictive default
  (binary redistribution only, no reverse engineering) for files not listed,
  followed by an explicit list of source files under the MIT licence. All
  files under `Kits/FidelityFX/api`, `backend`, `framegeneration` and
  `upscalers` are in that MIT list and carry MIT headers. Check the list and
  file header before taking any other file from the SDK tree.
- FidelityFX 4 / FSR Redstone ML binaries (`Kits/FidelityFX/signedbin`) are
  signed distribution binaries, not source or public weights. They are
  outside the project boundary.
- The old `GPUOpen-Effects` repositories are generally MIT (FSR1, SPD, CAS,
  LPM, FSR2, Denoiser, SSSR, CACAO, ParallelSort, VariableShading, TressFX,
  FEMFX, GeometryFX, ShadowFX, DepthOfFieldFX, Hybrid-*; `pbrt-v4` is
  Apache-2.0; `FidelityFX-FSR2` has MIT text in `LICENSE.txt` despite the
  repository API not detecting it). `FidelityFX-LPM`'s MIT licence is in the
  `ffx_lpm.h` header/NOTICES because the repository's root has no SPDX
  metadata.
- New code or shader ports should keep the AMD copyright/licence notice in
  the file and in `THIRD_PARTY.md`, as with the existing FFX and FSR1 trees.
  No FSR4 binaries or game-derived weights belong in this repository.

## What OpenFG already uses

| AMD component | Source | Use |
|---|---|---|
| FSR 1.0 EASU + RCAS | `GPUOpen-Effects/FidelityFX-FSR` (MIT) | Companion scaler baseline; `src/openfg/shaders/fsr1/` and `scaler-gpu` |
| FidelityFX Optical Flow 1.1.2 | FidelityFX SDK v1.1.4 (MIT, commit `c6efa6bf...`) | Default layer flow backend; GLSL portability edits documented in `src/openfg/shaders/ffx/NOTICE.md` |
| FidelityFX SPD | inside the FFX optical-flow tree (MIT) | Luminance pyramid for FFX optical flow; identical to SDK 2.4.0 |

## GPUOpen-Effects (22 repositories)

| Repository | Licence | Verdict |
|---|---|---|
| `FidelityFX-FSR` | MIT | **In use.** FSR1 EASU/RCAS spatial upscaler and sharpener. |
| `FidelityFX-SPD` | MIT | **In use** indirectly via FFX optical flow. Standalone v2.0 supports 12 mips, arrays/cubes and sub-rectangles; no missing feature needed by OpenFG today. |
| `FidelityFX-CAS` | MIT | Standalone CAS; FSR1 RCAS already provides the robust contrast-adaptive sharpener. No need to add a second CAS. |
| `FidelityFX-LPM` | MIT (header/NOTICES) | Luma-preserving HDR tone/gamut mapper. Useful when adding an HDR display path to the scaler (PQ/Rec.2020 to display gamut), not needed for SDR neural upscaling. |
| `FidelityFX-FSR2` | MIT (`LICENSE.txt`) | FSR 2.2 temporal upscaler; requires depth, motion vectors, jitter and history. Not applicable to capture-based spatial scaling. |
| `FidelityFX-Denoiser` | MIT | Stochastic shadow denoiser; unrelated. |
| `FidelityFX-ParallelSort` | MIT | GPU sort; unrelated. |
| `FidelityFX-CACAO` | MIT | Ambient occlusion; unrelated. |
| `FidelityFX-SSSR` | MIT | Screen-space reflections; unrelated. |
| `FidelityFX-VariableShading` | MIT | Variable-rate shading helper; unrelated. |
| `DepthOfFieldFX` | MIT | DirectX 11 DoF; unrelated. |
| `GeometryFX` | MIT | DirectX 11 triangle filtering; unrelated. |
| `ShadowFX` | MIT | Shadow filter; unrelated. |
| `TressFX` | MIT | Hair/fur simulation; unrelated. |
| `FEMFX` | MIT | CPU finite-element physics; unrelated. |
| `Hybrid-Shadows` | MIT | Ray-traced shadow sample; unrelated. |
| `Hybrid-Stochastic-Reflections` | MIT | Ray-traced reflections sample; unrelated. |
| `pbrt-v4` | Apache-2.0 | Offline ray tracer fork; unrelated. |
| `FidelityFX` | MIT | Naming/branding assets and overview; no reusable runtime component. |
| `FidelityFX-CLI` | MIT | Windows/D3D11 command-line EASU/CAS image tool; `scaler-gpu`/`scaler-lab` cover the Linux test workflow. |
| `FidelityFX-FSR-Unity-URP` | MIT | Unity URP FSR1 integration; unrelated to a Vulkan layer/scaler. |
| `FidelityFX-FSR2-Unity-URP` | MIT | Unity URP FSR2 integration; unrelated. |

## FidelityFX SDK 2.4.0 ("Redstone")

The active suite lives in `GPUOpen-LibrariesAndSDKs/FidelityFX-SDK`; the
vendored v1.1.4 optical flow was already richer than what the old
`GPUOpen-Effects` repositories contain. Relevant techniques in 2.4.0:

- **FidelityFX Optical Flow 1.1.2** — unchanged shader algorithm from the
  vendored tree. The shader constants already expose SDR/PQ/scRGB luma
  transfer and min/max luminance; OpenFG now wires those from the swapchain
  and `VkHdrMetadataEXT`. The OpenFG dense-flow path remains code-value luma.
- **FSR 3.1.6 Frame Generation** — MIT source under
  `Kits/FidelityFX/framegeneration/fsr3`. The Vulkan path has a replacement
  `VkSwapchainKHR`/acquire/present API, UI composition callback and pacing
  thread; the frame-generation API expects application motion vectors and
  depth in `ffxDispatchDescFrameGenerationPrepareV2`. It estimates optical
  flow internally and combines it with the game vector field, depth
  disocclusion and a SPD-based inpainting pyramid. SDK memory estimates:
  124 MB at 1080p, 214 MB at 1440p, 457 MB at 4K, before swapchain overhead.
  The 3.1.7 swapchain source includes two extra CPU threads, a moving-average
  pacing heuristic with a safety margin and variance term, and a busy-wait
  presenter. Driver-assisted pacing in 4.0.0 is RDNA4 (RX 9000+) on Windows
  with Adrenalin 26.10.1+; not applicable to RADV/Linux RDNA3.
- **FSR 2.3.4 / FSR 3.1.6 Upscaling** — MIT temporal upscalers. They need
  render-resolution colour, depth, motion vectors, camera jitter and history,
  so neither the window-capture scaler nor an implicit colour-only layer can
  use them directly.
- **FSR 4.1.2 Upscaling / FSR 4.0.2 Frame Generation / FSR 4.0.0 Swapchain**
  — ML, signed binary distribution, RDNA4/driver-dependent; out of boundary
  and not a spatial scaler. **FSR Ray Regeneration / Radiance Caching** are
  separate rendering/ML denoising techniques, also out of scope.
- **FSR 1 EASU/RCAS** is still the applicable MIT spatial scaler; the
  copy inside the SDK is the same FSR1 family as the standalone repository.

### Why FSR3 frame generation is not a drop-in replacement

An implicit Vulkan layer only sees swapchain colour and present calls. It
cannot see the game's depth buffer, render-resolution motion vectors, jitter
or camera data. FSR3 FG's interpolation pass relies on the depth/MV path to
tell which side is disoccluded; supplying optical flow as "game motion
vectors" and a constant depth collapses the depth-based disocclusion test and
reduces the result to a flow warp plus inpainting only at the edges. The
smaller, reusable pieces are:

1. **Inpainting pyramid** (`ffx_frameinterpolation_compute_inpainting_pyramid`
   + `ffx_frameinterpolation_inpainting`): fills low-confidence disoccluded
   pixels from a weighted colour pyramid of valid pixels. OpenFG already has
   a photo-consistency confidence signal and a 3-layer output, so this can be
   prototyped as a post-interpolation pass without game depth/MVs. It needs a
   quality gate on the synthetic occlusion/ghost scenes before becoming a
   default.
2. **Static content/HUD handling**: FSR3 uses HUD-less colour plus a UI
   composition callback; OpenFG cannot see a HUD-less buffer, which is why
   its static-UI mask and unwarped-pair fallback are the right approach for
   an implicit layer. The FSR3 static-content factor is only useful when a
   HUD-less image exists.
3. **UI composition and pacing contract**: useful as a reference if OpenFG
   ever adds a game-side integration/plugin that can hand over depth, motion
   vectors or a UI texture. OpenFG deliberately does not block inside
   `vkQueuePresentKHR`, so FSR3's presenter-thread busy-wait design is not a
   direct transplant.

## GPUOpen-LibrariesAndSDKs: other relevant repositories

| Repository | Licence | Verdict |
|---|---|---|
| `FidelityFX-SDK` | MIT source files listed in `docs/license.md`; signed binaries separate | Active suite reviewed above. |
| `AMD-FSR-Unity` | MIT | Unity FSR integration; not relevant to the Vulkan layer/scaler. |
| `Cauldron`, `Capsaicin` | MIT | Rendering frameworks/samples, including the FSR SDK sample; useful reference for FSR3 API/UI/pacing integration, not runtime dependencies. |
| `AntiLag2-SDK` | No SPDX detected | Latency-reduction integration requiring game/driver support. OpenFG reports present latency; it does not claim input-to-photon latency. |
| `Framelock`, `FreesyncPremiumProSample` | MIT / no SPDX detected | Display/VRR pacing references; OpenFG already queries DRM VRR state read-only. |
| `display-library`, `ADLX`, `AGS_SDK` | MIT (where detected) | Windows/driver display and GPU service libraries; not used by the Linux layer. |
| `AMF` | No SPDX detected | Video encode/decode SDK; unrelated. |
| `VulkanMemoryAllocator`, `RenderPipelineShaders`, `Vulkan-Samples` | MIT / mirror | General-purpose helpers/samples; OpenFG already has its own small `vkutil` and does not need a dependency. |
| `MiniDXNN` | MIT | DX12 cooperative-vector MLP example; useful as a kernel/design reference only, not a Vulkan runtime. |
| `RadeonRays_SDK`, `HIPRT`, `HIPRTSDK`, `RadeonProRender*`, `DGF-SDK`, `SPIRV-Tools`, `Schola`, `Streaming-SDK`, `brotli_g_sdk`, `TAN`, etc. | mostly MIT/Apache-2.0 | Ray tracing, rendering, compression, streaming, audio and RL tooling; unrelated to frame generation or spatial scaling. |

## GPUOpen-Tools

Useful during optimisation/validation, not as runtime code:

- **Radeon GPU Analyzer (RGA)** (MIT): offline GLSL/SPIR-V compile and RDNA
  ISA/resource analysis. Good next tool for the v7 tiled-convolution and
  hybrid-composite kernels (register pressure, VGPR/SGPR usage, occupancy).
- **RenderDoc** (MIT): frame capture/debug of the layer and scaler.
- **Radeon Memory Visualizer** (MIT): inspect layer/FFX/scaler allocations
  (including the half-float HDR path and any future inpainting pyramid).
- **GPU Performance API** (MIT): hardware counters where exposed on Linux.
- **GPU Reshape** (MIT per `License.md`): API instrumentation/validation.
- **Fossilize** (MIT): Vulkan pipeline serialization; not needed unless
  startup pipeline compilation becomes a measured problem.
- **Radeon GPU Profiler / OCAT / frame_latency_meter**: RGP's repository has
  no licence text (treat as a separately licensed downloaded tool);
  `frame_latency_meter` and OCAT are Windows capture tools. They do not
  provide a Linux input-to-photon measurement path here.

`frame_latency_meter` is interesting methodologically (it measures mouse-to-
photon latency from captured frames), but its DXGI/AMF codecs are Windows
only. OpenFG stays with present-latency reporting and marks input-to-photon
latency as unmeasured until a Linux capture or hardware method is chosen.

## Suggested order of work

1. Keep HDR luma transfer plumbing for FFX; add a synthetic regression for
   PQ/scRGB luma output and validate on an HDR10 swapchain. Do not enable a
   neural HDR path: HDR/10-bit remains EASU/RCAS in the scaler, and layer
   interpolation stays code-value/luma-transfer only.
2. Prototype FSR3-inspired inpainting on the existing `flow`/`ffx` output
   (optional flag first), measure `fg-lab` occlusion/ghost and HUD benches,
   and keep it only if it improves both synthetic and real-game checks at
   acceptable cost. This does not require game MVs/depth.
3. For a future HDR scaler path, evaluate FidelityFX LPM plus FSR1's
   SRTM/TEPD utilities; keep FSR1 EASU/RCAS as the HDR fallback.
4. Use RGA/RenderDoc/RMV/GPU PerfAPI for the v7 neural kernel optimisation
   campaign before considering any larger ML frame-generation model.
5. Revisit a full FSR3 FG backend only if a game-integrated/plugin path can
   supply depth and motion vectors; do not use FSR4 signed binaries/weights.
