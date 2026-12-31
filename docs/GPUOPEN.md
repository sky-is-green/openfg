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
  are ML effects distributed as Windows signed binaries/weights, not MIT
  source and not usable from a native Linux layer/scaler. FSR 4.1.2 upscaling
  supports RDNA2/3/4 on Windows, while FSR 4.0.2 frame generation requires
  Windows 11 and RDNA4. FSR Ray Regeneration and Radiance Caching are
  unrelated ML rendering effects.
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

## Orochi and general GPUOpen material

- **Orochi** (MIT, `GPUOpen-LibrariesAndSDKs/Orochi`) dynamically loads the
  HIP and CUDA driver APIs at runtime so one native binary can run on AMD or
  NVIDIA GPUs. It is a GPGPU/ROCm/CUDA helper, not a Vulkan library. OpenFG's
  layer and scaler are Vulkan-only, and `tools/scaler-lab` already uses
  PyTorch for its ROCm/CUDA training and evaluation paths, so Orochi is not
  needed in the runtime or current tooling. It could only become useful if a
  future native C++ training/benchmark tool needed one HIP/CUDA binary, at the
  cost of CUDA SDK includes and a second compute stack; park it until that
  need exists.
- **Guides and reference material** on GPUOpen (RDNA performance guide,
  machine-readable ISAs, Vulkan developer guides, Cauldron/Capsaicin samples,
  AMD Lab Notes and publications) are useful background for shader/kernel and
  pacing work, but are not runtime dependencies.
- **FSR SDK 2.4** adds Vulkan parity for FSR Upscaling 4.1.2 and FSR Frame
  Generation 4.0.2/3.1.6/3.1.7, but the ML FSR4 implementations remain
  Windows signed SDK binaries/limited source outside the native-Linux
  MIT/public-weights boundary. The useful design cues remain the documented
  model tiers, color/exposure contract, resource-query API and swapchain
  pacing split; see the audit below.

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
  — ML, Windows signed binary distribution; FSR 4.1.2 upscaling supports
  RDNA2/3/4, while FSR 4.0.2 frame generation requires Windows 11 and RDNA4
  and FSR 4.0.0 swapchain is RDNA4. Out of boundary and not a spatial scaler.
  **FSR Ray Regeneration / Radiance Caching** are separate rendering/ML
  denoising techniques, also out of scope.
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

### Linux and Vulkan portability

What is blocked by the OS/API versus what is simply missing inputs:

- **FSR 4 ML (upscaler and frame generation)** is not a Linux/Vulkan porting
  problem in the usual sense. Both effects have Vulkan support at feature
  parity on Windows (`amd_fidelityfx_upscaler_vk.dll` and
  `amd_fidelityfx_framegeneration_vk.dll` are Windows PE signed binaries in
  `Kits/FidelityFX/signedbin`), and RDNA2/RDNA3 use INT8 models on Windows.
  Native Linux OpenFG cannot load those DLLs; only a Windows game under
  Wine/Proton using its own FSR4 integration could. FSR 4.0.2 frame
  generation additionally requires Windows 11 and RX 9000 (RDNA4), so it
  would not run on the RX 7900 XT even on Windows. There is no Linux `.so`,
  no source and no public weights; reverse engineering or model extraction is
  outside this project's MIT/public-weights boundary. Learning from this
  suite has to come from public documentation/API behaviour, not porting code.
- **Driver-assisted frame pacing** (FSR 4.0.0 swapchain) is a Windows
  Adrenalin 26.10.1+ driver feature for RDNA4. There is no public Linux/RADV
  implementation to port; a Linux equivalent would be an independent pacing
  design in the layer/compositor (or Gamescope), not an AMD code port.
- **FSR 3.1.6 Frame Generation / Swapchain and FSR 3.1.6 Upscaling** are MIT
  source with Vulkan backends, so they are portable in principle. The SDK as
  shipped is Visual Studio/Windows-10-SDK only, its samples are Windows
  projects, and the host sources still contain Win32-isms (`CreateThread`,
  `CRITICAL_SECTION`, `QueryPerformanceCounter`, `wcscpy_s`/`wstring_convert`,
  DLL loading paths); the core effect shaders are HLSL and the source tree
  references generated shader-blob permutation tables rather than a Linux
  shader build path. A Linux port would need a CMake/POSIX wrapper and
  HLSL-to-SPIR-V (DXC on Linux) or GLSL porting. That is real but bounded;
  for OpenFG the blocker is still integration (depth/MVs/jitter for FG and
  temporal upscaling inputs for the upscaler), not Linux.
- **FSR Ray Regeneration and Radiance Caching** are DX12-only in the SDK
  (known-issues list) and signed ML binaries; unrelated to frame generation
  and not worth porting.
- **`FidelityFX-CLI`** is Windows/Direct3D 11; `scaler-gpu`/`scaler-lab`
  already replace its relevant EASU/CAS workflow on Linux, so no port needed.
- **Portable pieces already usable on Linux:** FSR1 EASU/RCAS, SPD, LPM
  (`ffx_lpm.h` is plain HLSL/GLSL header code), CAS, FFX optical flow and the
  FSR2/FSR3 shader headers are not Linux-blocked; only the Windows build
  glue/samples are.
- **AMD tools:** RGA supports Ubuntu 24.04 Linux, including offline Vulkan
  GLSL/SPIR-V compilation. RGP and RMV also support Ubuntu 24.04 Vulkan, but
  Radeon Developer Panel capture requires amdgpu-pro/AMDVLK-era drivers
  (25.10 or older); with newer RADV, use RADV's `MESA_VK_TRACE_*` capture and
  import the trace (not integrated with RDP). This is a tooling/driver
  caveat, not a reason to port them. `frame_latency_meter` and OCAT are
  Windows-only; FLM measures mouse-to-photon latency by generating mouse
  input, which conflicts with OpenFG's no-input-to-games rule, and would
  need a new Linux capture backend. Its methodology is useful, but a port is
  not a near-term win. AntiLag2, AGS, ADLX, display-library and AMF target
  Windows/driver ecosystems; Linux already has DRM/VA-API/PipeWire paths for
  what OpenFG needs.

### What the public FSR4 material suggests for OpenFG neural work

FSR4 is a temporal upscaler that uses engine depth/MVs/jitter/history, so it
is not directly comparable to the capture scaler or usable in an implicit
colour-only layer. The public docs/API still offer useful engineering cues:

- **Hardware-targeted quantized model tiers.** FSR4 documents Full FP8 for
  RDNA4, Full INT8 for RDNA2/RDNA3, and a separate lightweight INT8 model for
  constrained Ryzen iGPUs, selected automatically by hardware. OpenFG's v7
  hybrid currently has FP16/FP32 variants only; INT8 dot-product
  (`VK_KHR_shader_integer_dot_product` where available), cooperative-matrix
  experiments, and smaller quantized models for weaker GPUs are the natural
  direction. FSR4's published INT8 performance (about 3.07 ms for 4K on
  RX 7900 XTX, no sharpening) is not apples-to-apples with our sparse 6%
  1440p residual pass, but it shows how much headroom integer/quantized
  kernels can have over our FP16 tiled convolution.
- **Color/exposure discipline.** FSR4 requires linear input (or an explicit
  non-linear flag), supports auto exposure, and returns results in the input
  domain. Even for our SDR neural residual, exposure/luma-normalised inputs
  and a well-defined input/output colour contract are worth testing in the
  training lane.
- **Minimal inputs and resource queries.** FSR4 dropped the reactive and
  T&C mask requirements and lets callers query required versus optional
  resources. Our six-channel residual already keeps inputs lean; keep any new
  temporal signal optional and measurable rather than adding a G-buffer-sized
  input set we cannot obtain from capture.
- **Model selection/versioning is product design.** FSR4's automatic
  hardware model selection and quality ratios (NativeAA 1.0x through Ultra
  Performance 3.0x) mirror what our package contract should do for v7/x2-x3-x4
  and future lightweight variants. There is no source or weights to copy:
  architecture and training details remain AMD's; only the API/data contract
  and measurable strategy are public.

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

- **Radeon GPU Analyzer (RGA)** (MIT): Linux (Ubuntu 24.04) and Windows;
  offline Vulkan GLSL/SPIR-V compile and RDNA ISA/resource analysis. Good next
  tool for the v7 tiled-convolution and hybrid-composite kernels (register
  pressure, VGPR/SGPR usage, occupancy).
- **RenderDoc** (MIT): frame capture/debug of the layer and scaler; Linux
  supported.
- **Radeon Memory Visualizer** (MIT): Linux/Windows, Vulkan memory inspection
  with the RDP/AMDVLK-era or RADV trace caveat above; useful for layer/FFX
  allocations and any future inpainting pyramid.
- **GPU Performance API** (MIT): hardware counters where exposed on Linux.
- **GPU Reshape** (MIT per `License.md`): API instrumentation/validation.
- **Fossilize** (MIT): Vulkan pipeline serialization; not needed unless
  startup pipeline compilation becomes a measured problem.
- **Radeon GPU Profiler**: Linux/Windows with the RDP/AMDVLK-era capture
  caveat above; its repository has no licence text (treat as a separately
  licensed downloaded tool). **OCAT** and **frame_latency_meter** are Windows
  capture tools. They do not provide a Linux input-to-photon measurement path
  here.

`frame_latency_meter` is interesting methodologically (it measures mouse-to-
photon latency from captured frames), but its DXGI/AMF codecs are Windows
only. OpenFG stays with present-latency reporting and marks input-to-photon
latency as unmeasured until a Linux capture or hardware method is chosen.

## Present-timing probe (local RADV)

A standalone Vulkan/SDL3 probe (`/tmp/opencode/present_probe.cpp`, temporary)
tested `VK_EXT_present_timing` with `VK_KHR_present_id2`,
`VK_KHR_present_wait2`, `VK_KHR_swapchain_maintenance1` and the present-timing
swapchain flags on Mesa RADV 26.3.3 (RX 7900 XT, DP-1 2560x1440 @ 165 Hz, KDE
Wayland session). `DISABLE_OPENFG=1` was set so OpenFG's layer did not modify
the probe swapchain. A 320x180 window was presented at FIFO with a clear
colour, waiting on `vkWaitForPresent2KHR` each frame for deterministic
measurement.

Device capabilities were all present: `VK_EXT_present_timing` (features
`presentTiming`, `presentAtAbsoluteTime`, `presentAtRelativeTime`),
`VK_KHR_present_id2`, `VK_KHR_present_wait2`,
`VK_KHR_swapchain_maintenance1`, `VK_KHR_calibrated_timestamps`,
`VK_EXT_hdr_metadata`, `VK_EXT_physical_device_drm`,
`VK_KHR_shader_integer_dot_product` and `VK_KHR_cooperative_matrix`.

Surface capabilities and measured behaviour:

| Surface | presentTiming | abs | rel | stages | refresh props | result |
|---|---:|---:|---:|---|---|---|
| Wayland (KWin) | yes | no | no | `queue_end`, `first_pixel_out` | 6.058 ms duration, interval 0 | feedback only; `first_pixel_out` intervals were 6.058 ms (165 Hz). Target-time scheduling unavailable on this surface. |
| X11/XWayland | yes | no | yes | `queue_end`, `dequeued` | 6.061 ms duration, interval 0 | relative target scheduling works: 3 ms / 6 ms targets produced ~6.0 ms intervals; 12 ms produced ~12.1–12.4 ms intervals. |

Observations for the layer design:

- Only `VK_TIME_DOMAIN_PRESENT_STAGE_LOCAL_EXT` was offered (no
  `VK_TIME_DOMAIN_SWAPCHAIN_LOCAL_EXT`). Stage timestamps are stage-local, so
  calibrate them to CPU time with `vkGetCalibratedTimestampsKHR` plus
  `VkSwapchainCalibratedTimestampInfoEXT`; do not compare raw times between
  stages. The probe did not implement calibration.
- `refreshInterval` was 0 on both surfaces: present timing supplied the
  current `refreshDuration` (matching 165 Hz) but not a fixed-vs-VRR
  indication. Keep DRM/EDID read-only VRR detection as the fallback for now.
- The Wayland surface in this session does not expose target-time scheduling
  (`presentAtRelativeTimeSupported = false`), consistent with needing
  compositor support for `wp_commit_timing_v1` + `wp_fifo_v1` (or Gamescope).
  X11/XWayland exposes relative scheduling and actually paced to the
  requested refresh multiples.
- `VK_KHR_present_id2` + `vkWaitForPresent2KHR` worked with timing feedback;
  the swapchain needed the present-timing/id2/wait2 create flags. The timing
  results queue was sized to 64 and drained each frame. The probe waited for
  each present for determinism; the real layer must not block inside
  `vkQueuePresentKHR`.
- OpenFG's current `VK_KHR_present_id/present_wait` path can be extended with
  an optional `VK_EXT_present_timing` branch: attach stage queries, query
  refresh/timing properties, and issue relative target times on surfaces that
  advertise them. Keep the current fallback and DRM path for Wayland/KWin and
  other drivers.

`openfg-gpu-probe` now reports the relevant device extensions/features in its
`wsi`, `present-timing` and `neural` lines.

## Suggested order of work

1. Keep HDR luma transfer plumbing for FFX; add a synthetic regression for
   PQ/scRGB luma output and validate on an HDR10 swapchain. Do not enable a
   neural HDR path: HDR/10-bit remains EASU/RCAS in the scaler, and layer
   interpolation stays code-value/luma-transfer only.
2. FSR3-inspired inpainting prototype is implemented behind
   `OPENFG_INPAINT=1` (see [FFX.md](FFX.md)): it builds a weighted
   coverage colour pyramid and fills low-confidence/high-disagreement holes.
   Synthetic 1440p occlude gains +0.61/+0.85 dB (`flow`/`ffx`) for ~0.2 ms;
   ghost excess and HUD benches improve or hold. Live Spyro at 60 fps showed
   no obvious artifacts but a subtle difference, so it remains opt-in/off by
   default while more occlusion-heavy real-game comparisons are collected.
3. For a future HDR scaler path, evaluate FidelityFX LPM plus FSR1's
   SRTM/TEPD utilities; keep FSR1 EASU/RCAS as the HDR fallback.
4. Use RGA/RenderDoc/RMV/GPU PerfAPI for the v7 neural kernel optimisation
   campaign before considering any larger ML frame-generation model.
5. Revisit a full FSR3 FG backend only if a game-integrated/plugin path can
   supply depth and motion vectors; do not use FSR4 signed binaries/weights.
