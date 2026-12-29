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
committed) give 22.39 dB for masked flow vs 21.95 dB for masked FFX; with the
mask disabled, flow is 23.85 dB vs 23.12 dB. A full-resolution LK pass added
after the FFX block-to-dense expansion was prototyped and rejected: it gave
at most +0.03 dB on pan for +0.35–0.40 ms, so it was removed.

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

## RIFE offline comparison (MIT)

`TensorForger/RIFE-safetensors` (12.2 MB weights, MIT, PyTorch CPU, fp32) was
tested locally on GravityMark reference-frame triples from the same local raw
captures (never committed). On five 720p triples RIFE measures **26.73 dB**
against 23.11 dB for masked flow and 22.34 dB for masked FFX; on three 1440p
triples it measures **25.43 dB** against 21.96 dB for flow and 21.30 dB for
FFX on the same pairs. That is a large quality ceiling (+3.5 dB PSNR over
flow), confirming that a learned bidirectional flow-plus-mask model is worth
evaluating further.

The CPU timings are not a runtime estimate: 1.75 s per 720p frame and 8.25 s
per 1440p frame in unoptimised PyTorch on CPU. RIFE 4.25 Lite and the MIT
`nihui/rife-ncnn-vulkan` port exist, so the next step is a GPU/ncnn latency
benchmark (including fp16 and 720p/1440p) to see whether it fits a 2x/3x/4x
frame-generation budget or is only an offline teacher/video-quality mode.
It is not integrated into the layer or repository.

## Permissive Hugging Face candidates

| model | licence | size / cost | fit here |
|---|---|---|---|
| RIFE 4.25 (`mlx-community/RIFE-4.25`, `TensorForger/RIFE-safetensors`, `litert-community/RIFE-4.25-Lite`; MIT) | MIT | ~12–24 MB | Best candidate for an offline learned frame-interpolation baseline/teacher; ncnn/Vulkan ports (e.g. `nihui/rife-ncnn-vulkan`, MIT) exist, but runtime would be milliseconds, not the sub-millisecond FFX/flow path |
| MEMFOF (BSD-3, 303 MB), RAFT-small ExecuTorch (BSD-3, 10 MB), DeepMind optical-flow perceiver (Apache-2.0, 164 MB) | permissive | 10–300 MB | Offline flow-quality comparison or distillation teacher; not currently viable at 1440p x 165 Hz in raw Vulkan compute |
| `facebook/vjepa2-vitl-fpc64-256` / `vitg` | MIT / Apache-2.0 | 1.3 GB / 4.1 GB weights, 64-frame 256p encoder | Semantic video encoder, not a pixel generator/interpolator; useful as a temporal-perceptual evaluator or scene-change/cut classifier, not as a real-time frame synthesizer |
| `lerobot/VLA-JEPA-Pretrain` (Apache-2.0), `RainBowLuoCS/Gamer` (Apache-2.0) | Apache-2.0 | multi-GB VLA policies | Could drive GravityMark/synthetic harness automation or offline experiment selection; **not** real-game input, which remains user-driven by project rule |

Suggested next experiments, in order:

1. Run the MIT `rife-ncnn-vulkan` / RIFE Lite path on the GPU against the
   GravityMark reference pairs and synthetic scenes; the CPU probe already
   shows a +3.5 dB quality ceiling, so latency is the deciding factor. Use it
   as a teacher or offline quality mode if it cannot fit the real-time budget.
2. If a learned flow/frame generator is trained, keep the current shader flow
   as the fallback and package weights separately with provenance, exactly
   like the spatial `.ofg` models.
3. Use V-JEPA2 only as an optional offline evaluator if semantic temporal
   consistency is needed; do not put its multi-GB weights in the runtime.
4. Do not incorporate DLSS 5 reverse-engineered weights or binaries; borrow
   only clean-room ideas (temporal gating, explicit UI conditioning).
