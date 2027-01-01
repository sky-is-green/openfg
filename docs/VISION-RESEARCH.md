# Learned frame-generation options and FX-suite review

Status: exploratory notes from December 2026. Nothing in this document adds a
new model or changes the project's MIT-only, public-weights boundary. Raw game
captures used for the local comparisons stay outside the repository.

## Own optical flow (landed)

The dense `flow` backend had three scale bugs in its Lucas-Kanade geometry:
`imageLoad` returns normalized 0..1 luma, but block-match, LK regularisation
and the determinant floor were tuned like 0..255 byte costs. The fixes are:

- block-match prior `0.024 |d|^2`, border candidates left unpenalised;
- LK regularisation `1e-5 + 0.02 trace` and determinant floor `1e-12`;
- LK keeps the coarse prior when the warped sample falls outside the next
  frame, instead of sampling clamped border texels;
- the existing static-UI mask now runs on the default flow path as well as
  FFX (reverse-flow experiment modes keep the legacy per-pixel guard).

Result at 1440p, 100 `fg-lab` iterations, RX 7900 XT (both backends include
the static-UI mask):

| backend | pan ms | pan dB | zoom dB | occlude dB | static dB | ghost excess |
|---|---:|---:|---:|---:|---:|---:|
| flow | 1.71 | 33.87 | 31.14 | 21.33 | 45.43 | 1.904 |
| flow performance | 0.99 | 33.84 | 31.23 | 21.32 | 45.59 | 1.901 |
| ffx | 0.90 | 33.17 | 31.94 | 21.18 | 45.71 | 1.922 |
| ffx performance | 0.48 | 33.00 | 31.80 | 21.17 | 45.48 | 1.951 |

Ten 1440p GravityMark reference-frame triples (local raw captures, not
committed) gave 22.39 dB for masked flow vs 21.95 dB for masked FFX; with the
mask disabled, flow was 23.85 dB vs 23.12 dB. Those captures led to the
static-UI mask gradient-consistency fix (Dec 2026 local recheck): on a new
1440p GravityMark set masked flow is 24.94 dB against 24.95 dB unmasked, and
on twelve 720p triples the masked flow score recovered from 29.20 to
30.28 dB. A full-resolution LK pass added after the FFX block-to-dense
expansion was prototyped and rejected: it gave at most +0.03 dB on pan for
+0.35–0.40 ms, so it was removed.

## FidelityFX suite

The vendored optical flow is 1.1.2 from SDK v1.1.4. Checking SDK v2.4.0
(`v2.4.0`, 2026-10-28), the optical-flow shader headers are identical to
v1.1.4 except for the copyright year; there is no newer upstream algorithm to
port. FSR 3.1.6 Frame Generation remains MIT source but expects game-provided
motion vectors, depth and a swapchain integration, so it is a possible future
layer backend when an engine provides those inputs, not a capture-scaler
replacement. FSR 4.1.2 is a signed binary outside the MIT boundary. FSR1
EASU/RCAS remains the appropriate MIT spatial upscaler.

## DLSS 5 neural-rendering reverse engineering on Hugging Face

- `inarikami/dlss5-nr-reverse-engineering` (code/docs only; README says no
  licence chosen yet) reconstructs a 71-block Swin/ViT encoder-decoder from
  static analysis of NVIDIA's `nvngx_dlssnr.dll` 310.8.0.0. It reports a
  ~154M-parameter one-step pixel-space model (FP8/FP16) with temporal history
  (`dlssnr_prev_output`, RGBA16F), a learned temporal blend gate, noise/style/
  tone/structure inputs and separate UI/UI-alpha/UI-correction streams. It
  explicitly has no full forward pass, no UI composition parity and no
  training recipe; NVIDIA's weights remain NVIDIA's property.
- `taowen/dlss5-onnx` runs a 145.8M-parameter static 256x256 reconstruction
  derived from that proprietary DLL weight package. Its own README reports
  161.5 ms/image FP16 and 176.5 ms/image INT8 on a Radeon 890M and says it
  does not reproduce temporal/rendering integration. `alpindale/open-dlss5-nr`
  is a 148 MB `safetensors` file under OpenMDW-1.1 with a "Coming soon" card;
  its provenance is the same reverse-engineered NVIDIA weight payload.

Conclusion: these are useful **architecture** references (deterministic
single-step residual output, explicit temporal gate and UI streams, learned
history blending), but they cannot be shipped here: no clean MIT/permissive
weights, derived proprietary payloads, and no temporal/real-time path. Any
future temporal neural frame generator should be trained on permissive data
and packaged like the spatial models, with code and weights in separate repos.

## RIFE GPU benchmark (ncnn Vulkan, MIT)

Built the MIT `nihui/rife-ncnn-vulkan` tree (with its ncnn/glslang submodules)
locally in `/tmp` and instrumented only the local copy to time
`RIFE::process` around the Vulkan inference. No binaries or weights are
committed. The bundled `rife-v4.6` model was run on one Radeon RX 7900 XT
(`-g 1`, `-j 1:1:1`, fp16 ncnn path).

Same five local GravityMark reference-frame triples for every row (masked
backends use their default settings):

| method | 720p mean PSNR | 1440p mean PSNR | GPU process time |
|---|---:|---:|---:|
| OpenFG `flow` (UI mask on) | 23.11 dB | 22.35 dB | 1.71 ms at 1440p quality (0.99 ms performance) |
| OpenFG `flow`, `OPENFG_NO_UI_MASK=1` | 24.85 dB | 24.03 dB | same |
| FFX (UI mask on) | 22.34 dB | 21.81 dB | 0.90 ms at 1440p quality (0.48 ms performance) |
| RIFE v4.6 ncnn Vulkan | **25.64 dB** | **25.38 dB** | **12.7–13.3 ms (720p), 37.0–37.2 ms (1440p)** |
| RIFE 4.25 PyTorch CPU (earlier check) | 26.73 dB (5 pairs) | 25.43 dB (3 pairs) | 1.75 s (720p) / 8.25 s (1440p) |

On five 1440p synthetic scenes the same ncnn v4.6 model is mixed:
pan 33.60 dB, zoom 32.57 dB, occlude 20.25 dB, static 49.90 dB, ghost
26.34 dB — better than masked flow on zoom (+1.43 dB) and static (+4.47 dB),
but worse on pan (-0.27 dB), occlusion (-1.08 dB) and ghost (-0.22 dB). The
bundled `rife-v4` model was lower quality in the same test (24.22 dB at 720p,
24.55 dB at 1440p); `rife-v4.6` is the better comparison.

The quality ceiling on real GravityMark pairs is real, but even over unmasked
flow RIFE's margin is about +0.8 dB at 720p and +1.35 dB at 1440p, and its
13 ms / 37 ms Vulkan latency is ~10–25× the shader flow path. At 1440p a 60 fps
source needs 60 generated frames/s, which alone would consume ~2.2 GPU-seconds
per second at 37 ms/frame; it cannot fit an adaptive game frame-generation
mode on this GPU. At 720p/low-fps video it might fit a video-only quality mode
(24 generated frames/s × 13 ms ≈ 0.31 GPU load), but that would need an
optional ncnn backend, the UI mask/cut guard integrated around it, and a
separate latency/product decision. For now the useful role is an **offline
teacher/reference** for GravityMark/synthetic pairs and for diagnosing where
hand-written flow plus interpolation still loses to learned bidirectional flow
and mask blending.

## Permissive Hugging Face candidates

| model | licence | size / cost | fit here |
|---|---|---|---|
| RIFE 4.25 (`mlx-community/RIFE-4.25`, `TensorForger/RIFE-safetensors`, `litert-community/RIFE-4.25-Lite`; MIT) | MIT | ~12–24 MB | Best candidate for an offline learned frame-interpolation baseline/teacher; ncnn/Vulkan ports (e.g. `nihui/rife-ncnn-vulkan`, MIT) exist, but runtime would be milliseconds, not the sub-millisecond FFX/flow path |
| MEMFOF (BSD-3, 303 MB), RAFT-small ExecuTorch (BSD-3, 10 MB), DeepMind optical-flow perceiver (Apache-2.0, 164 MB) | permissive | 10–300 MB | Offline flow-quality comparison or distillation teacher; not currently viable at 1440p x 165 Hz in raw Vulkan compute |
| `facebook/vjepa2-vitl-fpc64-256` / `vitg` | MIT / Apache-2.0 | 1.3 GB / 4.1 GB weights, 64-frame 256p encoder | Semantic video encoder, not a pixel generator/interpolator; useful as a temporal-perceptual evaluator or scene-change/cut classifier, not as a real-time frame synthesizer |
| `lerobot/VLA-JEPA-Pretrain` (Apache-2.0), `RainBowLuoCS/Gamer` (Apache-2.0) | Apache-2.0 | multi-GB VLA policies | Could drive GravityMark/synthetic harness automation or offline experiment selection; **not** real-game input, which remains user-driven by project rule |

Suggested next experiments, in order:

1. Keep RIFE v4.6 ncnn as an offline teacher/reference; do not add it to the
   runtime on current latency (37 ms at 1440p vs 1.7 ms for flow). If a
   video-only 720p quality mode is ever wanted, scope it as an optional ncnn
   feature with UI-mask/cut-guard integration and its own latency gate.
2. Use RIFE outputs or dumped flows on GravityMark pairs to study the remaining
   masked-flow gap (temporal/bidirectional blending and occlusion handling),
   and feed any synthetic-teacher data into a clean learned flow/frame model
   only if it improves both real and synthetic metrics.
3. If a learned flow/frame generator is trained, keep the current shader flow
   as the fallback and package weights separately with provenance, exactly
   like the spatial `.ofg` models.
4. Use V-JEPA2 only as an optional offline evaluator if semantic temporal
   consistency is needed; do not put its multi-GB weights in the runtime.
5. Do not incorporate DLSS 5 reverse-engineered weights or binaries; borrow
   only clean-room ideas (temporal gating, explicit UI conditioning).

## Own neural rendering: feasibility review

After reviewing AMDNR/OptiScaler and the MIT `lmxxf` / `MochiNR` runtimes, a
DLSS-5-NR-style renderer is not a viable next model for OpenFG under the
current MIT/public-weights, capture-only scope:

- **No render inputs.** OpenFG captures finished SDR RGBA frames. It has no
  albedo, normal, depth, exposure, engine motion vectors or material IDs; its
  own and FFX flow, block-motion gate, and static-UI mask are the only temporal
  signals. A DLSS-5-NR-class model expects G-buffer/render-feature inputs and
  engine history; with color-only input, "NR" would either be a refinement or
  denoise filter, or would have to hallucinate lighting and materials.
- **Weights are not redistributable.** The MIT `lmxxf` and `MochiNR` projects
  reimplement the network runtime, but their model weights are NVIDIA's
  `nvngx_dlssnr.dll` payloads extracted from a user's own DLL, not public
  weights (and the main Mochi path needs RDNA4 FP8; AMDNR is Windows-only).
  They are useful kernel/architecture references only, consistent with the
  earlier DLSS 5 notes above.
- **Latency budget is tight.** The v7 sparse spatial hybrid is now
  2.74/1.23/1.29 ms GPU p50 at x2/x3/x4 on local GravityMark sequences after
  the FP16 tiled-convolution work, alongside frame generation and capture.
  A dense output-resolution neural pass at 1440p/4K would be several
  milliseconds unless foveated/sparse or very small; the training corpus
  (`synthetic-v5`) is also single-frame, with no temporal sequences or flow
  ground truth yet.

Realistic options, in increasing ambition:

1. **Do nothing model-side yet.** The current hybrid already provides learned
   spatial reconstruction. Finish live-game validation of v7 before adding
   another model family or runtime pass.
2. **Flow-guided temporal residual stabilization/denoise.** A small network
   that takes the current low-res frame, flow-warped history (FFX or own flow),
   the spatial hybrid residual/baseline, and the UI/HUD mask, and predicts a
   conservative temporal blend or denoise residual. This is the most credible
   "own NR-lite" experiment: it can reuse the tiled/sparse runtime, has a
   clear synthetic training path (add moving procedural sequences + flow
   ground truth to the generator), and can borrow clean-room ideas from the
   DLSS 5 literature (history gate, explicit UI conditioning). It would still
   need temporal-consistency/flicker losses, rigorous occlusion guards and
   several milliseconds of budget at 1440p; prototype it in the training lane
   first, not in the runtime.
3. **Output-resolution detail synthesis or relighting.** A single-frame
   post-upscale CNN at 1440p/4K is expensive for the same reason and its gains
   are mostly perceptual; without render features it risks text/HUD
   hallucination and temporal shimmer. Low priority.
4. **Learned frame synthesis.** The RIFE measurements above show that a
   full-quality learned interpolator costs 13 ms at 720p / 37 ms at 1440p on
   RX 7900 XT, so this is not a real-time companion-scaler feature until a
   much smaller model or a video-only mode is specified.

Recommendation: do not start a DLSS-5-style neural renderer. If temporal work
is pursued after v7 live-game validation, start with option 2 as an offline
training-lane prototype on synthetic sequences and measure it against the
existing flow + spatial hybrid before touching the runtime. AMDNR/MochiNR
remain clean-room kernel references (e.g. packed/FP16 matrix kernels), not
model or weight sources.
