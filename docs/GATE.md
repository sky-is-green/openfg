# EASU + selective neural hybrid

`openfg-scaler --filter hybrid` keeps EASU/RCAS as the full-screen baseline
and runs the neural residual model only on fine low-resolution tiles where it
adds worthwhile detail. The current production path combines a 16-pixel DCT
detail detector with a fine 16-pixel temporal-motion detector, region-growing
selection and temporal persistence on the fine grid. The older 31-feature
logistic gate remains available for the legacy `--motion-threshold 0` mode and
for optional OOD/frame-level abstention.

**Design intent:** EASU/RCAS stays the full-screen baseline. The neural model
is not meant to replace EASU everywhere; it is routed only to tiles where it
improves detail, and falls back to EASU on unsupported input, heavy motion or
missing detail. The product metric is the hybrid, not full-neural.

## Inputs and outputs

- Low input: captured RGBA8/BGRA8 image (view already channel-swizzled to RGB).
- EASU input: the EASU/RCAS `RGBA32F` output image; the feature pass quantizes
  it to 8-bit before luma when the legacy 31-feature gate is used.
- Fine grid: `16x16` low-resolution tiles by default (3,600 tiles at 720p,
  8,160 at 4K). `--tile-size` accepts 8..256 in multiples of 8.
- Motion grid: `64x64` low-resolution tiles (240 tiles at 720p).
- Output: `fineBuffer` one salience float per fine tile, `fineMotionBuffer`
  six floats per fine tile (raw mean absolute luma difference, 3x3-smoothed
  mean absolute luma difference, changed fractions above 2/255 and 4/255, and
  maximum raw and smoothed differences), `flickerBuffer` two floats per fine
  tile (peak/mean relative signed-HF temporal change), and `motionBuffer` six
  floats per motion tile (mean absolute luma difference, changed-pixel
  fraction, dx, dy, motion-compensated residual, reserved). The legacy
  31-feature buffer remains available for `--motion-threshold 0`.

## Active path (`--motion-threshold > 0`)

`prepare()` records the stage-1 attention passes in one submission and waits
once. When PipeWire capture and a compute-only queue family are available,
the prepare command is submitted on that compute queue with a timeline
semaphore that waits for the capture-copy value, extending the capture wait
overlap; EASU is then recorded in the main present command on the motion path
so it is off the synchronous prepare critical path. The active motion path
uses the lightweight `gate_luma` pass unless flicker or a debug CSV requires
`gate_fuse_low`:

1. `gate_luma` / `gate_fuse_low`: quantized luma from the low image; the fused
   path also builds Gaussian high-frequency, local variance, Sobel/Laplacian,
   colour spread/saturation and signed high-frequency maps for flicker/legacy
   features.
2. `gate_motion`: per 64px motion tile, full +/-8 px integer block-motion
   search on a 4x4 sample grid, changed-pixel fraction and motion-compensated
   luma residual. The previous luma map is double-buffered so workgroups do
   not race while reading neighbours. Global flow from moving tiles drives
   heavy-pan fallback; per-tile stats remain available in debug logs.
3. `gate_fine_motion`: per fine tile (16x16 default), raw luma difference and
   a 3x3-smoothed luma difference between current and previous frames,
   changed-pixel fractions above 2/255 and 4/255, and raw/smoothed peaks. The
   common 16px path stages an 18x18 luma patch in shared memory per workgroup
   so the 3x3 filter adds no global loads; larger fine tiles use the direct
   loop. Smoothing suppresses TAA/dither noise so subtle coherent movement is
   visible.
4. `gate_dct` (fine tile 16): separable 16x16 orthonormal DCT per fine tile,
   scoring the outer radial band `u^2 + v^2 >= 13^2` as
   `rms_hf * sqrt(hf_fraction)` (scaled for the host scoring domain). An
   offline CV/oracle study found this beats a simple max high-pass detector:
   on the 82-frame board oracle the DCT score captured 45.95% of positive
   neural MSE gain at the top 6% of tiles vs 42.01% for `hf1_max`, with fewer
   negative-gain tiles (10.87% vs 12.16%); on real GravityMark 1440p reference
   pairs it captured 34.65% vs 30.20% at 6% and 14.87% vs 11.36% at 2%.
   Non-16 fine tile sizes use `gate_fine` (max high-frequency fallback).
5. `gate_flicker` (optional): motion-compensated signed-HF temporal
   derivative normalized as `abs(hf - hf_prev) /
   (abs(hf) + abs(hf_prev) + 0.03)`. `--flicker-weight F` applies a deadzone
   penalty only above 0.96 (`excess = (peak - 0.96) / 0.04`, multiplier
   `max(0.02, 1 - F * excess)`); default is 0 (off). Skipped unless the weight
   is non-zero or a debug CSV is open.

Host `prepare()` then schedules attention:

- Fine-motion activity: compute `strength = smoothed_mean + 0.05 *
  smoothed_peak`, smoothed over 3 frames. The noise floor is the per-frame
  median strength; a fine tile is moving when `strength >= clamp(1.5 *
  median, 0.0004, 0.002)`. Moving fine tiles are armed for `--activity-ms`
  (default 120 ms) and need `--settle-frames` before becoming eligible. This
  catches subtle movement that the coarse 64px changed-fraction gate misses.
- Heavy pan: the median motion flow of coarse moving tiles is compared
  against `--heavy-pan-speed` (default 4.5 px/frame) for
  `--heavy-pan-frames` (default 3) coherent frames; while heavy, the frame
  falls back to EASU and history resets. Alternating/direction-reversing
  motion resets the run, so shake is not mistaken for a sustained pan.
- Candidate seeds are eligible fine tiles with finite DCT salience. Score =
  `max(0, salience) + 1e-6`, times the flicker penalty, times a relative
  motion multiplier `1 + 0.30 * (min(8, strength / max(median, 0.0002)) - 1)`,
  times `6x` previous-selection hysteresis.
- Selection: initial heap contains seed tiles plus previously selected tiles
  with positive rank; tiles are popped greedily, and each selected tile adds a
  `2.0` adjacency bonus to in-bounds neighbours with positive rank (including
  non-seed neighbours), so selected regions grow as coherent blobs and fill
  around moving edges. Keeping previously selected tiles as persistent
  candidates prevents static menu/UI items from blinking as nearby motion
  seeds change. Budget is `--preset balanced|quality|low-cost` tile fraction
  40/50/25% of eligible seeds (`--tile-budget` overrides), capped by
  `--max-neural-area` (default 0.06 = 6% of fine tiles, 216 tiles at 720p)
  and by seed count.

`record()` runs the sparse tiled neural backend only on selected fine tiles
(further sparse inside the convolution via per-8x8-block active lists), builds
the feathered low-resolution mask, and composites only active 8x8 blocks into
the RGBA32F output that was pre-filled from EASU. Pixels outside selected tiles
copy EASU bit-for-bit. The active composite supports:

- `--detail-gain F` (default 1.0, range 0..4): scales the neural residual
  `EASU + alpha * F * (neural - EASU)` before blending.
- `--neural-sharpen F` (default 0.0, range 0..4): optional 5-tap cross unsharp
  mask applied inside the feathered neural region after detail gain; EASU-only
  pixels are untouched.
- `--sharpness F` (default 4, range 0..20): existing RCAS sharpness on the
  EASU baseline before neural compositing.

Defaults for these options and the hybrid filter/model/gate paths can be set in
the `[scaler]` section of `conf.toml`; CLI flags override config values. Neural
modes are opt-in: set `neural_enabled = true` as well, otherwise a configured
`filter = "hybrid"` falls back to EASU+RCAS with a warning. The GUI and CLI UI
expose the opt-in and tuning keys separately from the EASU baseline.

GravityMark reference-pair tuning showed `detail-gain 1.25` improves LPIPS by
about `0.0005` at a small PSNR cost (`-0.02 dB`), and `neural-sharpen 0.5`
improves LPIPS by about `0.0008` while slightly improving SSIM, with roughly
+0.02-0.03 ms GPU p50 at 1440p. Defaults remain neutral (`1.0 / 0.0`).

## Legacy 31-feature gate (`--motion-threshold 0`)

The original gate path is kept for compatibility, unit/vector tests and
optional OOD/frame-level abstention:

1. `gate_fuse_low` and `gate_fuse_high`: low and EASU luma/feature maps.
2. `gate_bicubic_diff` and `gate_diff_grad`: scale-aware Catmull-Rom comparison (2x/3x/4x).
3. `gate_reduce_stats` and `gate_reduce_pct`: 31 per-tile features
   (means/variances/fractions/anisotropy and p10/p90 histograms).
4. Portable logistic gate JSON scoring, optional Mahalanobis `ood` config,
   optional `--frame-gate PATH.json` abstention over q0 score statistics, and
   `GateSelector` causal smoothing/hysteresis/scene-cut reset.

Legacy mode requires `--tile-size 128` and uses the cached `GateFeaturePass`
for 128px tiles. The gate JSON carries an optional `scale` field (default 2
for legacy files); the runtime rejects a gate/model scale mismatch. Gate
feature parity against the training reference is within 1.6e-4 for scales
2/3/4. The fixed test vector remains in
`openfg-models/gate-v1/test-vector/` (game-derived, local only). The high-res
feature stage is skipped in the active motion path unless OOD/frame-gate
checks are enabled.

## Fallbacks and limits

- Unsupported output scale (model scale must match output/input and be 2, 3
  or 4), unsupported
  frame format (SDR RGBA8/BGRA8 only), no eligible/active detail tiles, heavy
  pan, missing neural budget, model/gate errors or record failure leave the
  EASU/RCAS baseline in place.
- Optional OOD/frame-gate rejection is bit-exact EASU and resets selection
  history.
- The v7 x2/x3/x4 residual models are trained on synthetic/permissive data;
  there is no bundled universal OOD/frame abstention. Keep the legacy gate's optional
  `min_score`/frame-gate settings opt-in and validate per game.
- Residual history was prototyped and rejected: on 40 real GravityMark paired
  frames, motion-compensated residual blending with integer 64px flow
  consistently worsened PSNR/SSIM/LPIPS; it was removed rather than kept as
  dead complexity.
- HDR/10-bit remains on EASU/RCAS fallback.

## Validation and measurements

Runtime checks (`tools/test_gate_vector.py`, `tools/test_hybrid_runtime.py`)
cover fixed-vector parity, OOD/frame-gate fallback, bit-exact EASU fallback and
sparse budget isolation.

Live Spyro 1280x720 -> 2560x1440 (RX 7900 XT, 46,976 frames over 310 s, clean
non-debug pass):

| Metric | Value |
|---|---:|
| Rate | **151.5 fps** (EASU baseline ~143.8 fps) |
| Hybrid prepare | 1.95 ms p50 |
| GPU upscale | 0.84 ms p50 |
| Neural frames | 84.3% |
| Selected tiles | 129.9 / 3,600 avg |
| Fallbacks | heavy pan 5.7%, no settled active 10.0% |

A 98 s debug pass (14,139 frames, 143.5 fps) showed active/moving attention
placement on detailed areas and heavy-pan suppression; the clean pass was
reviewed by the user with no seams, ghosting, shimmer or HUD issues reported.

GravityMark 1.89 was also used as an independent benchmark-content check:
real 720p sequences for motion/flicker/fallback behavior and 2560x1440
reference frames for tile-gain oracle evaluation. The calibrated flicker cue
at weight `8` suppressed 99.9% of an injected synthetic flicker patch's
selected tiles (`68.8 -> 7.6` per frame) while keeping 99.8% of stationary and
99.7% of moving-camera GravityMark selections identical.
