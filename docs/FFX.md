# FidelityFX optical-flow backend

`generator = "ffx"` replaces openfg's per-pixel flow estimator with AMD's
FidelityFX Optical Flow. The rest of the pipeline is unchanged: openfg's
photo-consistency interpolation still turns the flow field into the generated
frame. It is the default generator. Devices that do not meet its subgroup or
storage-format requirements fall back to `flow` at backend creation and log
the reason.

## What is vendored

`src/openfg/shaders/ffx/` is FidelityFX Optical Flow 1.1.2 from the AMD
FidelityFX SDK v1.1.4 (commit `c6efa6bf7f2027b3ec94f28578bb5965eabb9e55`),
MIT-licensed. The original licence and the list of small driver-portability
edits are in `LICENSE.txt` and `NOTICE.md` in that directory. The host-side
pass sequencing, scene-change wiring, flow-to-pixel expansion and openfg
interpolation are this project's code.

FidelityFX is a block-based estimator: one motion vector per 8×8 block, with a
seven-level pyramid in quality mode and five levels at half resolution in
performance mode. openfg's own path uses a dense half-resolution field and a
full-resolution refinement pass.

## Generator choices

| Generator | What it is | Notes |
|---|---|---|
| `ffx` | AMD FidelityFX Optical Flow, 8×8 block field | Default. Fastest, includes the static-UI mask. Falls back to `flow` when unsupported. |
| `flow` | OpenFG's dense optical flow (hierarchical LK) | Compatibility path. Same static-UI mask as FFX, including reverse-flow modes. |
| `blend` | Linear A/B blend | Comparison baseline. |
| `hold` | Repeat the current frame | Comparison baseline. |
| `off` | Layer loaded, no generation | Latency baseline. |

For normal play, use `ffx`. `flow` is the fallback/alternative; `blend` and
`hold` are comparison baselines, and `off` is for timing. All backends use the
same photo-consistency interpolation and visibility weighting; FidelityFX
replaces only the per-pixel flow estimator.

## Quality and cost

1440p synthetic scenes, 100 `fg-lab` iterations, RX 7900 XT:

| backend | pan ms | pan dB | zoom dB | occlude dB | ghost dB | ghost excess |
|---|---:|---:|---:|---:|---:|---:|
| `flow` | 1.71 | 33.87 | 31.14 | 21.33 | 26.56 | **1.904** |
| `flow` performance | 0.99 | 33.84 | 31.23 | 21.32 | 26.57 | **1.901** |
| `ffx` | 0.90 | 33.17 | 31.94 | 21.18 | 26.59 | 1.922 |
| `ffx` performance | 0.48 | 33.00 | 31.80 | 21.17 | 26.55 | 1.951 |

FidelityFX is about 1.9–2.1× faster at the same setting. It leads on the
zoom scene (+0.8 dB) and static scene (+0.3 dB); the repaired OpenFG dense
flow now leads pan (+0.7 dB), occlusion (+0.15 dB) and ghost excess in both
modes. On ten 1440p GravityMark reference pairs (frames 2k-1 -> 2k+1 with
frame 2k as ground truth), the OpenFG flow path measures 22.39 dB with the
static-UI mask on (23.85 dB with `OPENFG_NO_UI_MASK=1`) against 21.95 dB for
FFX with the mask (23.12 dB masked off). After the static-UI mask fix below,
a fresh local 1440p GravityMark set measures 24.94 dB for masked flow (24.95
dB unmasked) and 24.48 dB for FFX. The dense path was changed to
normalized-luma LK regularisation and determinant scaling, border-safe LK
updates, and a stronger coarse block-match prior; those fixes also raised
the synthetic zoom scene from 28.49 to 31.14 dB at the same iteration count.

Both backends now include the static-UI mask described below. The two-pass
detector costs about 0.08 ms at 1440p in quality mode and 0.06 ms in
performance mode. On the synthetic scenes it costs the flow path about
0.11 dB on pan and 0.96 dB on static (FFX: 0.10 dB pan, 1.45 dB static); the
mask deliberately trades that for removing doubled HUD text. The mask can be
disabled on either backend with `OPENFG_NO_UI_MASK=1`.

Real-world reference points: Monster Hunter Wilds at 1440p maximum with FFX
ran at 75–98 application fps and presented 123–145 fps with ~1.2–1.5 ms layer
overhead over a 4-minute capture with no faults. Helldivers 2 measured 119 fps
cross-GPU (push transport) versus 134 fps same-GPU on the dual-card test
system; the opt-in pull transport is measured in [GPU-SUPPORT.md](GPU-SUPPORT.md). mpv/gpu-next
with 24 fps H.264 at 4x produced ~96 presented fps, and the scene-cut guard
moved a hard cut from 12.21 dB (blend) to 99 dB (current frame). Full
present-latency measurements and caveats are in [LATENCY.md](LATENCY.md).

## How it is wired

1. FidelityFX prepares an R8 luma image for each source layer.
2. Its luminance pyramid and scene-change detector run once per source pair.
3. The search, filter and scale passes produce `rg16i` block vectors at the
   flow resolution.
4. `ffx_flow_dense.comp` expands the block grid to a full-resolution RG16F
   field for openfg's interpolation pass. FidelityFX stores
   `previous = current + v`; openfg's interpolation expects the opposite sign,
   so the expansion negates it.
5. FidelityFX's scene-change detector keeps a short history across frames. The
   first comparison has no history, so its verdict is discarded and the first
   pair still gets flow. The history bit also feeds openfg's existing
   `videoSafe` fallback through `ffx_cut_score.comp`.

Performance mode first downsamples the colour frame to half resolution. There
are RGBA8 and RGBA16F variants, so 10-bit and HDR swapchains get the faster
path too.

The luma pass uses the swapchain colour space and the last
`VkHdrMetadataEXT` values when the application sets them: SDR and non-HDR
10-bit swapchains use FidelityFX's linear-SDR transfer, HDR10 PQ uses its PQ
decode with the metadata max luminance (default 1000 nits), and
`VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT` uses scRGB decode (default
0..1000 nits). HLG, Dolby Vision and the OpenFG dense-flow path still derive
luma from raw code values. Interpolation itself remains in code values, so
this improves HDR motion estimation rather than making the whole synthesis
linear-light.

## Static-UI mask

Frame generation warps the whole image, including the HUD. The text is
screen-locked while the background under it moves, so warping drags copies of
the glyphs into the surrounding background: the doubled-HUD ghost. A per-pixel
static-detail test only covers the glyph core; the anti-aliased halo around it
still takes the warped blend, and on a synthetic oracle built from real game
text the doubled copy survived every threshold and dilation shortcut tried
before this pass.

`ui_mask.comp` runs at 1/8 resolution. A sparse 4×4 grid at two-pixel spacing
first rejects empty blocks; surviving blocks get a dense 8×8 grid at one-pixel
spacing. A sample hits when the two source frames are close (`|A-B| < 0.012`),
the local luma gradient is real (`max(|Δx L|, |Δy L|) > 0.12`), and that
gradient is stable between the two frames (frame B has gradient > 0.04 and
the L1 gradient difference is < 0.08); a block is marked at four hits.
Pixel equality alone false-positived slowly moving detailed content: on a
local 1280x720 GravityMark capture 14.7% of the frame was masked and flow lost
about 1.0 dB, while the screen-locked "Quit" text was the only real static UI.
The gradient-consistency gate cuts the GravityMark mask to about 1.2% and
recovers 29.20 → 30.28 dB on the same 12 triples (unmasked reference 30.29 dB),
while the opaque/alpha HUD regressions are unchanged (`hud_bench` 95.6–96.4%,
`hud_alpha_bench` 91.1–94.7% at 720p and 91.3% at 1440p). The dense grid is the part that matters for game HUD
text: with alpha blending and a moving background, only part of an
anti-aliased glyph edge is unchanged between frames. The old 4×4 grid could
miss enough of those pixels in a thin glyph to leave it outside the mask,
especially at 1440p; the dense grid recovers about two points there.
`ui_mask_dilate.comp` then dilates the block mask by one texel. The
interpolation pass samples the final mask bilinearly at the output position
and at both warped source positions. Testing the source positions is what
covers fast pans: the ghost copy of a glyph sits wherever the warp read it
from, which can be further away than any fixed halo. Where the mask is set,
the pass uses the unwarped pair `mix(a0, b0, t)` instead of the flow-warped
samples. The text stays sharp and its ghost halo disappears; only the small
background band inside the masked halo is cross-faded instead of warped.

The two-pass detector costs about 0.06 ms at 1440p in performance mode and
0.08 ms in quality mode. It is deliberately conservative — false positives
freeze moving background — and the synthetic scenes stay within noise of the
numbers above. Set `OPENFG_NO_UI_MASK=1` to disable it for A/B testing.

The mask is wired into both backends (FFX and the OpenFG flow path) and
occupies its own storage binding so reverse-flow consistency modes keep it
active. Known limits:

- UI that moves or fades between the two source frames is not detected and
  still goes through the flow blend.
- Very fast pans can move a glyph further than the dilation halo; the glyph is
  covered but the outermost ghost fringe may remain.
- The background inside the masked halo is cross-faded rather than
  motion-compensated. Keeping the halo tight is what makes that trade
  invisible in practice.
- Alpha-blended text with a very large background change can still leave a
  faint fringe when fewer than four pixels in a block are unchanged. The
  dense grid reduces this; it does not eliminate it.

`tools/hud_bench.py` is the opaque-text regression test: a 48-pixel pan with
static text (ghost 24 pixels out, beyond the fixed halo) must lose at least
half of its halo edge energy with the mask enabled, without losing full-frame
PSNR. `tools/hud_alpha_bench.py` is the alpha-blended version: 75% text
opacity over the same pan. Current results: **95.6%** opaque reduction,
**94.7%** alpha reduction at 720p and **91.3%** at 1440p.

## Try it

```sh
# Synthetic comparison
python3 tools/bench.py --gpu auto --iterations 100 --generator ffx
python3 tools/ghost_bench.py --scene ghost --generator ffx
python3 tools/ghost_bench.py --scene ghost --generator ffx --performance
python3 tools/hud_bench.py --gpu auto
python3 tools/hud_alpha_bench.py --gpu auto
python3 tools/hud_alpha_bench.py --gpu auto \
    --width 2560 --height 1440 --font-size 40 --text-x 1120 --text-y 140

# Experimental FSR3-style inpainting A/B (off by default)
OPENFG_INPAINT=1 python3 tools/ghost_bench.py --scene ghost --generator ffx
OPENFG_INPAINT=1 python3 tools/bench.py --generator ffx --iterations 30

# Real game
#   ~/.config/openfg/conf.toml
#   [openfg]
#   enabled = true
#   generator = "ffx"
```

The backend is selected per process; do not run it together with `afmf-linux`
or `lsfg-vk` on the same swapchain.

### Search-kernel experiments

Two opt-in environment knobs exercise the MIT-era `afmf-linux` search
optimizations that are already vendored under `src/openfg/shaders/ffx/`:

```sh
# Static-block search early-out: 0 = off (default), 16 = suggested start,
# 128 is too aggressive for our synthetic static scene
OPENFG_STATIC_BLOCK_SAD=16 ./build/fg-lab ... --generator ffx

# Packed int16 SAD on devices with shaderInt16 (the backend enables it when
# the knob is truthy and the physical device supports it)
OPENFG_SAD_INT16=1 ./build/fg-lab ... --generator ffx
```

On local 1280x720 GravityMark triples (8 pairs), both knobs are lossless:
quality-mode FFX stays at 29.923 dB / 3.467 ghost excess and drops from
0.505 to 0.407 ms (-19%); performance-mode FFX goes from 0.303 to 0.271 ms
with 28.904 → 28.905 dB and 4.050 ghost excess unchanged. On the same triples
`flow` performance is 30.26 dB / 3.115 ghost at 0.540 ms and
`flow` performance + multi-hyp is 30.39 dB / 2.826 ghost at 0.602 ms, versus
28.90 dB / 4.050 ghost at 0.303 ms for FFX performance and 29.92 dB /
3.467 ghost at 0.505 ms for FFX quality.

1280x720 synthetic `fg-lab`, 100 iterations, RX 7900 XT, ffx quality mode:

| variant | pan | zoom | occlude | static | ghost |
|---|---:|---:|---:|---:|---:|
| baseline | 0.449 ms / 28.213 dB | 0.445 / 29.745 | 0.444 / 15.365 | 0.453 / 39.845 | 0.444 / 21.387 |
| `OPENFG_SAD_INT16=1` | 0.355 / 28.213 | 0.352 / 29.745 | 0.352 / 15.365 | 0.362 / 39.845 | 0.354 / 21.387 |
| `OPENFG_STATIC_BLOCK_SAD=16` | 0.328 / 28.213 | 0.451 / 29.747 | 0.335 / 15.365 | 0.271 / 39.845 | 0.355 / 21.387 |
| both | 0.279 / 28.213 | 0.359 / 29.747 | 0.286 / 15.365 | 0.251 / 39.845 | 0.298 / 21.387 |

The packed SAD changes no pixel on these scenes. A static-block threshold of
32 starts losing quality (0.17 dB on `static`), and 128 loses 4.48 dB there,
so keep the conservative threshold and collect real-game A/B results before
changing any default. `layer_headless_ffx_fast` runs both knobs together under
the validation smoke test.

## Experimental FSR3-style inpainting

`OPENFG_INPAINT=1` enables an opt-in post-interpolation pass inspired by FSR3
Frame Generation's weighted inpainting pyramid (MIT source). It is not enabled
by default and currently only allocates its scratch images when the variable is
set.

The interpolation pass emits a per-pixel hole weight in the destination alpha:
the photo-consistency confidence (`max(confA, confB)`) is low **and** the two
warped estimates disagree (`length(ca - cb)` is high). The disagreement gate
is essential: low confidence alone marks moving textured detail during pans
and zooms, and smoothing that detail costs several dB. Warped samples outside
the frame are treated as invalid. Static-UI-masked, cut-guard and static-detail
pixels are excluded from inpainting; alpha is restored to 1.0 by the final
pass.

A three-layer RGBA16F scratch pyramid (8 mips) stores premultiplied colour and
validity coverage. A seed pass copies the interpolated output into mip 0,
downsample passes build the weighted coverage pyramid, and an apply pass fills
holes from the finer-to-coarser coverage-weighted average before blending with
the original by the hole weight. At 1440p the three-layer RGBA16F scratch is
about 118 MB (about 265 MB at 4K).

Tuning variables, in thousandths: `OPENFG_INPAINT_LO` (default `80`),
`OPENFG_INPAINT_HI` (`450`) and `OPENFG_INPAINT_EC` (`300`). The first two
shape the confidence ramp; `EC` is the warped-sample disagreement threshold.
They are experimental controls for A/B sweeps, not stable configuration keys.

Measured on the RX 7900 XT, 30 `fg-lab` iterations (2560x1440; base → inpaint):

| Backend | Scene | Base dB | Inpaint dB | Base ms | Inpaint ms |
|---|---|---:|---:|---:|---:|
| `flow` quality | pan | 33.872 | 33.852 (-0.02) | 2.19 | 2.37 |
| `flow` quality | zoom | 31.142 | 31.275 (+0.13) | 2.16 | 2.35 |
| `flow` quality | occlude | 21.333 | 21.947 (+0.61) | 2.18 | 2.37 |
| `flow` quality | static | 45.431 | 45.541 (+0.11) | 0.71 | 0.85 |
| `flow` quality | ghost | 26.561 | 26.578 (+0.02) | 2.18 | 2.38 |
| `ffx` quality | pan | 33.168 | 33.258 (+0.09) | 1.27 | 1.46 |
| `ffx` quality | zoom | 31.940 | 31.851 (-0.09) | 1.26 | 1.45 |
| `ffx` quality | occlude | 21.184 | 22.031 (+0.85) | 1.26 | 1.46 |
| `ffx` quality | static | 45.710 | 45.915 (+0.20) | 1.30 | 1.49 |
| `ffx` quality | ghost | 26.593 | 26.688 (+0.09) | 1.27 | 1.46 |

The performance-mode 1440p deltas are similar: occlude gains +0.66 dB
(`flow`) and +0.86 dB (`ffx`) while the pass costs about 0.15–0.21 ms.
At 720p `ghost_bench.py` ghost excess drops from 6.484 to 5.831 (`flow`) and
6.631 to 5.493 (`ffx`), with full/edge/moving PSNR all improving slightly.
`hud_bench.py` and `hud_alpha_bench.py` still PASS with the static-UI mask on
(mask-on ghost excess unchanged), and the HDR/RGBA16F path works and also
gains on occlude.

Revalidation on the `test` branch at 720p (100 iterations) also improved all
five synthetic scenes: `flow` occlude +0.62 dB and `ffx` occlude +0.68 dB at
about +0.05 ms per frame.

Live A/B on Spyro at the 60 fps cap (165 Hz, RX 7900 XT, Wayland): the pass
was stable at 60.0 → 120.0 with ~0.17–0.18 ms steady overhead and no obvious
artifacts, but the tester could not clearly see a difference in normal play.
Given the localized synthetic gains, the extra ~118 MB scratch at 1440p and
the small frame cost, it stays opt-in (`OPENFG_INPAINT=1`) and off by default
pending a clearer real-game benefit.

## Experimental multi-hypothesis flow selection

`OPENFG_FLOW_MULTIHYP=1` is an opt-in interpolation experiment for large
source-frame motion. The interpolation shader tests the local flow vector plus
its eight flow-map neighbours and uses the candidate whose warped pair best
matches the two source frames at the output position. This targets
foreground/background motion boundaries where the flow map blends two motions
into a ghosted vector; it does not change the flow solver itself.

At 1280x720 (20 `fg-lab` iterations, quality mode):

| Backend | Scene | Base dB | Multi-hyp dB | Base ms | Multi-hyp ms |
|---|---|---:|---:|---:|---:|
| `flow` | pan | 28.651 | 28.790 (+0.14) | 0.82 | 0.89 |
| `flow` | zoom | 29.282 | 29.254 (-0.03) | 0.82 | 0.89 |
| `flow` | occlude | 15.376 | 15.397 (+0.02) | 0.82 | 0.89 |
| `flow` | static | 38.751 | 38.873 (+0.12) | 0.82 | 0.89 |
| `flow` | ghost | 21.442 | 21.606 (+0.16) | 0.82 | 0.89 |
| `flow` | doubled-motion pan | 25.843 / 25.903 | 25.974 / 26.030 (+0.13) | 0.82 | 0.89 |
| `ffx` | pan | 28.213 | 28.282 (+0.07) | 0.44 | 0.50 |
| `ffx` | ghost | 21.387 | 21.488 (+0.10) | 0.44 | 0.50 |
| `ffx` | doubled-motion pan | 25.721 / 25.966 | 25.783 / 26.025 (+0.06) | 0.44 | 0.50 |

`layer_headless_multihyp_ffx` and `layer_headless_multihyp_flow` run the
Khronos-validation smoke test with the flag. The full-frame dB gain is
modest, but the edge-ghost metric on real content improves more consistently.
On local 1280x720 GravityMark triples (frames 2k-1 -> 2k+1, 2k ground truth):
2x ghost excess 2.583 -> 2.318 (-10.3%), 3x (t=1/3, 2/3 over three-frame
spacing) 3.120 -> 2.787 (-10.7%), and frame PSNR 30.28 -> 30.40 dB. On ten
2560x1362 GravityMark triples: 2x ghost excess 5.690 -> 5.053 (-11.2%) for
24.945 vs 24.939 dB. The cost is ~+0.07 ms at 720p and ~+0.25 ms at 1440p
for `flow` (+0.22 ms for `ffx` at 1440p), so it remains opt-in pending a
clean live A/B.

On local 1280x720 GravityMark 4x triples (spacing four frames, target frames
at t=1/4, 1/2 and 3/4), multi-hyp reduces edge ghost excess from 3.757 to
3.306 (-12.0%) and frame PSNR from 28.94 to 29.00 dB; per-time ghost values
are 3.65/3.24 (t=1/4), 3.89/3.37 (t=1/2) and 3.74/3.30 (t=3/4). Combining
inpainting brings ghost excess to 3.232 with PSNR 28.91 dB.

Larger candidate sets on the same 720p GravityMark 2x triples reduce ghost
excess a little further at higher cost: 13 candidates 2.276 / 0.96 ms,
21 candidates 2.244 / 1.03 ms, 25 candidates 2.242 / 1.07 ms (vs 9
candidates 2.318 / 0.92 ms and default 2.583 / 0.85 ms). The 9-candidate set
is the best quality-per-cost point so far. Changing the candidate cost to
sum/max/luma or adding a centre-flow penalty did not beat the current
`min(ea, eb) + 0.25 * |ca-cb|` cost; `OPENFG_INPAINT=1` combined with
multi-hyp lowers GravityMark ghost excess further (720p 2x 2.293, 3x 2.752,
1440p 4.775) but loses 0.05-0.13 dB PSNR and adds the inpainting scratch
cost, so it remains off.

## Experimental wide-motion flow search

`OPENFG_FLOW_WIDE=1` extends the built-in `flow` backend for fast camera
motion. The existing coarse block match has a strong quadratic distance prior
and a ±128 px flow clamp, so content moving more than ~100 px between source
frames falls back toward the local prior. The experimental path keeps the
strict local winner, then searches a wider ±16 level-4 grid (2-pixel steps,
±256 full-resolution pixels) with no prior and only accepts a distant match
when its raw SAD is below 35% of the local winner's. It also raises the flow
clamp to ±512 px and, when one warp side is outside the source frame, selects
the valid side instead of blending a clamped edge texel.

At 1280x720 (20 `fg-lab` iterations, quality mode, `flow` backend):

| Scene | Default dB | Multi-hyp dB | Wide dB | Wide + multi-hyp dB |
|---|---:|---:|---:|---:|
| doubled-motion pan t=1/3 | 25.843 | 25.974 | 25.912 | 26.064 |
| doubled-motion pan t=2/3 | 25.903 | 26.030 | 25.806 | 25.956 |
| pan | 28.651 | 28.790 | 28.922 | 29.083 |
| zoom | 29.282 | 29.254 | 29.341 | 29.341 |
| occlude | 15.376 | 15.397 | 15.374 | 15.397 |
| static | 38.751 | 38.873 | 38.759 | 38.880 |
| ghost | 21.442 | 21.606 | 21.449 | 21.613 |
| 160 px pan (stress) | 17.550 | 17.627 | 23.194 | 23.320 |

The wide path costs about +0.10 ms at 720p (0.82 → 0.92 ms) and is a no-op for
`ffx`. It targets large camera pans at low source frame rates, so it remains
opt-in (`OPENFG_FLOW_WIDE=1`) pending live A/B. `layer_headless_flow_wide` and
`layer_headless_flow_wide_perf` run Khronos validation with the flag in both
quality and performance modes.

## GravityMark residual-ghost sweep (negative results)

Several local flow/interpolation changes were tried against the GravityMark
triples to target the remaining silhouette ghosting. None beat the default
or `OPENFG_FLOW_MULTIHYP=1` enough to keep, so they were not added:

- Refining the full-resolution flow repeatedly (2-6 LK iterations or a 5x5
  window) lowered frame PSNR and raised ghost excess; more half-resolution
  refine iterations/radius or different smoothing radii were neutral or worse.
- Sampling the flow map at the solved A-source coordinate (fixed-point warp
  lookup) raised full-frame PSNR by about +0.15 dB but increased edge-ghost
  excess; combining it with multi-hyp negated the multi-hyp ghost gain.
- Widening/narrowing the visibility ratio clamp, changing photo-consistency
  thresholds, changing the blend denominators or increasing static-detail
  copy threshold did not improve ghost excess; the static threshold hurt.
- Adding a full-resolution median and/or guided smooth pass after
  `refine_full` raised PSNR slightly with multi-hyp but increased ghost
  excess.
- Tuning inpainting thresholds on multi-hyp lowered ghost excess only with a
  matching PSNR loss; defaults are still the best compromise if it is used.
- Coarser/finer block-match search (radius 4-6 vs 8) produced identical
  GravityMark output faster on these low-motion triples, but radius 8 is kept
  for fast-pan capture range. Two refinement iterations were ~19% faster with
  essentially unchanged GravityMark quality, but were not made default
  without a synthetic/large-motion check.

## Low-frame-rate live observations

Spyro at a 30 fps source cap was used to test 3x/4x quality:

- **3x with FFX** (performance and full-resolution) showed significant
  camera-pan ghosting; it remained with paced presentation disabled, so the
  new pacing sequence was not the cause.
- **3x with full-resolution `flow`** reduced the ghosting significantly, but
  camera pans still showed residual ghosting.
- **`OPENFG_INPAINT=1`** made no material difference to that pan ghosting.
- **2x with full-resolution `flow`** at 30 fps was much cleaner and left only
  barely detectable pan ghosting, so the 30 fps source-pair motion itself is
  the limiting factor and 3x amplifies it.

On a doubled-motion synthetic pan, the existing variants only moved PSNR by
about 0.1 dB: occlusion/bidirectional +0.10–0.15 dB for +0.2–0.5 ms, and
inpainting +0.09–0.10 dB for +0.03 ms. That is not enough to justify enabling
them for this case. For now, 2x at 60 fps (or native high fps) remains the
quality recommendation; 3x/4x at a 30 fps source is an experimental
quality/latency trade-off rather than a clean default.

A later live A/B at 30 fps with the opt-in `OPENFG_FLOW_WIDE=1` and
`OPENFG_FLOW_MULTIHYP=1` flags still showed ghosting on both settings; the
tester found `wide` slightly worse than without it, so wide motion remains
off by default and is not recommended for camera-heavy 30 fps play. Local
GravityMark triples confirmed that `OPENFG_FLOW_WIDE=1` adds no gain on
ordinary camera motion (30.266 vs 30.275 dB at 720p); `multihyp` adds
+0.13 dB at 720p (30.40 dB) and is neutral at 1440p. On ten 1440p GravityMark
triples the corrected static-UI mask gives flow 24.94 dB, matching the
unmasked reference 24.95 dB; `ffx` is 24.48 dB.

## Licensing

The project remains MIT. FidelityFX OF is AMD MIT code and is not clean-room
openfg code. If you redistribute a binary, keep the notices under
`share/licenses/openfg/ffx/` (installed by CMake) and `THIRD_PARTY.md`.

Related work: [`afmf-linux`](https://github.com/serialexperimentslainnnn/afmf-linux)
is a separate colour-only Vulkan frame-generation layer. Releases up to 1.3.2
were MIT and its optical-flow portability edits informed this tree (see
`NOTICE.md`). Releases from 2.1.0 onward are **GPL-3.0-only**; treat those as a
read-only reference for architecture, pacing and test ideas and do not copy
their code or shaders into this MIT tree.

## FidelityFX SDK 2.4.0 review

The current SDK is 2.4.0 ("Redstone") and includes more than the 1.1.4 tree
vendored here. The relevant pieces and why they are not a drop-in replacement:

- **FSR 3.1.6 Frame Generation** is MIT source with a Vulkan swapchain and a
  frame-generation API. It expects game-provided motion vectors and depth and
  a swapchain integration; it is a candidate for a future layer backend, not
  for the capture scaler. The SDK's 1440p frame-generation memory estimate is
  214 MB.
- **FSR 4.1.2 Upscaling** is an ML upscaler distributed as a **signed binary**
  and requires motion vectors, depth and camera jitter. It is not MIT source
  or MIT weights, so it is outside this project's MIT-only/no-proprietary
  boundary. It is also a temporal upscaler, not a spatial scaler for the
  capture path.
- **FSR 1 EASU/RCAS** and **FidelityFX Optical Flow 1.1.2** remain the
  applicable MIT pieces. The scaler uses FSR1; the layer uses optical flow.
- The optical-flow shader sources in SDK 2.4.0 are unchanged from v1.1.4 apart
  from the copyright year; there is no newer upstream optical-flow algorithm
  to port. Any further flow gains have to come from our own dense expansion,
  refinement or frame synthesis.

The useful reference material is the FSR3 frame-generation swapchain's pacing
and UI-composition design, not its model or binary distribution. See
[GPUOPEN.md](GPUOPEN.md) for the wider GPUOpen organisation audit and
integration candidates.
