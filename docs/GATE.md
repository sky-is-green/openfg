# EASU + selective neural hybrid

The companion scaler keeps EASU/RCAS as the full-screen baseline and runs the
2x neural model only on selected 128x128 low-resolution tiles. A Vulkan
31-feature gate scores every tile, a causal selector chooses a tile budget, and
a feathered composite seams the neural tiles into the EASU image.

The 31-feature pass is the same feature order as the training lane's reference
(`tools/scaler-lab/GATE.md` / `gate_common.FEATURE_NAMES`).

**Design intent:** EASU/RCAS stays the full-screen baseline. The neural model
is not meant to replace EASU everywhere; it is routed only to tiles where it
helps a lot. Full-neural vs EASU numbers are diagnostic, not the product
metric. The product metric is the hybrid: a gate that both selects beneficial
tiles and abstains on harmful ones. If neural loses on a tile/frame, the
correct hybrid result is EASU, not a neural regression.

## Inputs and outputs

- Low input: captured RGBA8/BGRA8 image (view already channel-swizzled to RGB).
- EASU input: the EASU/RCAS `RGBA32F` output image; the pass quantizes it to
  8-bit before luma to match the fixed test vector.
- Tile: 128x128 low-res / 256x256 high-res.
- Output: 31 floats per tile, row-major in `kGateFeatureNames` order, plus the
  portable logistic score from a gate JSON.
- Standalone inputs (`openfg-gate-test`): tightly packed RGBA8 low/EASU
  buffers uploaded once; the pass itself is the same cached implementation.

The two ratio features (`easu_grad_ratio`, `easu_hf_ratio`) and `mask_frac`
are not part of the 31-feature portable gate.

## Passes

1. `gate_fuse_low`: one shared-memory pass from the low image -> luma, Gaussian
   blur (sigma 1.0) + high frequency, 8x8 box local variance, Sobel/Laplacian,
   colour spread and saturation.
2. `gate_fuse_high`: one shared-memory pass from the EASU image -> quantized
   luma, Gaussian blur (sigma 1.5) + high frequency, Sobel/Laplacian.
3. `gate_bicubic_diff`: Catmull-Rom 2x luma comparison.
4. `gate_diff_grad`: Sobel gradient of the EASU-vs-bicubic difference.
5. `gate_reduce_stats`: per-tile means/variances/fractions/anisotropy with a
   parallel two-level workgroup reduction.
6. `gate_reduce_pct`: per-tile p10/p90 percentiles with two-stage 128-bin
   histograms; all six arrays are histogrammed together and the prefix scan is
   a parallel Hillis-Steele scan instead of a serial bin loop.

Pipelines, descriptor sets and intermediate buffers are created once per
extent in `GateFeaturePass` and reused every frame. The standalone
`extractGateFeatures` wrapper is a one-shot convenience around the same class.

The shader semantics follow `tools/scaler-lab/gate-cpp/gate_features.cpp`:
reflect borders for Sobel/Laplacian/Gaussian/box, clamp borders and normalized
weights for the Catmull-Rom comparison, population standard deviations and the
same 4-pixel sample grid for percentiles.

## Validation

Fixed test vector (`openfg-models/gate-v1/test-vector/`, game-derived local):

- Feature max abs error: `0.001754` (acceptance <= `0.002`)
- Feature mean abs error: `0.000085`
- C++ gate-q0 score delta: `0.001206` (acceptance <= `0.01`)

Full 720p C++ parity (60 tiles, HD2 frame, private local reference):

- Feature max abs error: `0.000244`
- Feature mean abs error: `1.84e-5`

## Try it

```sh
openfg-gate-test \
  --low ../openfg-models/gate-v1/test-vector/low.rgba \
  --easu ../openfg-models/gate-v1/test-vector/easu.rgba \
  --width 128 --height 128 --out-width 256 --out-height 256 \
  --tile 128 --repeat 100 --out /tmp/gate.csv

python3 tools/gate-compare.py --csv /tmp/gate.csv \
  --expected ../openfg-models/gate-v1/test-vector/expected.json \
  --gate ../openfg-models/gate-v1/gate-q0.json
```

`--gate gate.json` also appends the C++ portable score as a `gate` column.
For a full frame:

```sh
openfg-gate-test --low low.rgba --easu easu.rgba \
  --width 1280 --height 720 --out-width 2560 --out-height 1440 \
  --tile 128 --repeat 100 --out /tmp/gate.csv
```

## Performance

On the RX 7900 XT (720p low / 1440p EASU, 60 tiles):

| Path | GPU | Wall / iteration |
|---|---:|---:|
| Old one-shot pass (docs baseline) | ~11.5 ms | 16.6 ms |
| Cached + parallel percentile (before fusion) | 1.06 ms avg | 1.22 ms |
| Cached + parallel percentile + fused maps | **0.67-0.72 ms avg** | **0.83-0.96 ms** |

Final numbers are three 100-warm-iteration runs (0.718/0.669/0.680 ms GPU
average, 0.964/0.829/0.927 ms wall). Setup (pipelines and buffers) is ~4-6 ms once. Fixed-vector one-tile iterations are ~0.20 ms GPU / 0.27 ms wall.

## Runtime hybrid

`openfg-scaler --filter hybrid` wires the gate into the scaler:

- Loads the portable gate JSON (31 named features, scaler mean/scale, logistic
  coefficients, optional `min_score` and optional Mahalanobis OOD model) with a
  dependency-free JSON reader; feature names are mapped onto the canonical
  feature order.
- Runs EASU+RCAS and the gate pass in `prepare()`, reads the 31 features/tile,
  scores each tile, then selects a tile budget with `GateSelector`.
- `GateSelector` applies a causal moving average (`--gate-smoothing`, default
  3), previous-selection hysteresis (`--gate-hysteresis`, 0.02), a high-
  confidence score floor (`--gate-min-score`, default: the gate JSON's
  optional top-level `min_score` if present, otherwise 0.8), and resets history
  on a scene cut (`--gate-scene-cut`, 0.35 mean absolute score jump). An
  explicit `--gate-min-score` always overrides the JSON default. The v6
  residual candidate ships `"min_score": 0.0` because its residual refiner
  wins nearly every tile and the gate ranks gain magnitude rather than win
  probability.
- Optional `--frame-gate PATH.json` loads a six-feature logistic abstention
  model over the per-tile q0 score statistics (`q0_mean`, `q0_std`, `q0_p10`,
  `q0_p50`, `q0_p90`, `q0_max`). If the frame probability is below the
  threshold stored in the JSON (or `--frame-gate-threshold F`), the frame is
  left entirely on EASU/RCAS and the selector history is reset.
- Gate JSON may carry an optional `"ood"` object with feature-space
  mean/scale, a Mahalanobis precision matrix and `frame_threshold`. The runtime
  computes the distance for each tile and rejects the frame to EASU when the
  median tile distance exceeds the threshold. The v3 public gate uses this to
  abstain on strongly out-of-distribution dark UI content while keeping
  synthetic/game frames that resemble its training distribution.
- `NeuralTileRenderer` runs the same `.ofg` weights as the full neural path,
  but each convolution workgroup exits early when its 8x8 block is outside the
  selected tiles expanded by the remaining receptive-field halo. The full-frame
  prepare/shuffle passes remain; the output is exact full-neural within every
  selected tile.
- The feathered mask erodes the selected union by 16 low-res pixels, blurs it
  with sigma 4 at low resolution, and bilinearly upsamples it in the composite.
  Pixels outside selected tiles copy the EASU result bit-for-bit.
- Budget presets: `--preset balanced` = 40%, `quality` = 50%, `low-cost` = 25%;
  `--tile-budget 0..1` overrides the preset.

Fallback rules: unsupported output scale (not 2x), unsupported frame format
(SDR RGBA8/BGRA8 only), gate/model errors, a non-finite score, OOD-gate or
frame-gate abstention, no selected tiles (low confidence), or a neural
recording failure leave the EASU/RCAS baseline in place. The existing `passthrough`, `easu`,
`easu+rcas`, `neural` and `ncnn` paths are unchanged.

### Optional frame abstention gate

The public package ships `gate-frame-abstain.json`, a six-feature logistic
model over the tile-gate score statistics. It was trained on the expanded
procedural synthetic corpus for v3 (21 v3 scenes plus 11 gate-abstention
variants generated with `gen_synthetic.py --gate-extra`: 32 scenes, 512
frames, 7,680 tiles), using only that corpus's train split; the target is frame
mean tile LPIPS delta > 0. At the packaged threshold 0.25, val (`glyph_grid`,
`static`) is accepted 32/32 (accuracy 1.0), test is accepted 21/32 (accuracy
0.75; `ghost` 16/16, `blocks` 5/16), and train-split accuracy is 0.991. On the
v3 model many `blocks` frames are net LPIPS wins too, so the default tile-gate
`--gate-min-score 0.8` floor is the primary synthetic blocks safeguard (all
`blocks` tiles score at most 0.52 and are skipped); the frame gate remains an
optional extra abstention aid.

The frame gate is synthetic-only and optional. Threshold 0.25 was chosen to
avoid over-rejecting real game frames on the private local runtime check while
preserving synthetic separation; even so, it can reject useful frames on other
games. Keep it opt-in and validate it per game before using it in a real
capture path.

Measured on the deterministic 1280x720 -> 2560x1440 test pattern (60 frames,
RX 7900 XT, headless, zero selected-tile confidence floor):

| Mode | prepare p50 | GPU record p50 | Total p50 |
|---|---:|---:|---:|
| EASU+RCAS4 | — | 0.32 ms | 0.32 ms |
| Full neural | — | 7.80 ms | 7.80 ms |
| Hybrid 10% (6 tiles) | 1.26 ms | 2.25 ms | 3.51 ms |
| Hybrid 25% (15 tiles) | 1.27 ms | 2.73 ms | 4.00 ms |
| Hybrid 40% (24 tiles) | 1.23 ms | 3.45 ms | 4.68 ms |
| Hybrid 50% (30 tiles) | 1.23 ms | 4.28 ms | 5.51 ms |

`prepare` is wall time around EASU + gate + CPU readback/selection; `GPU record`
is the neural tile pass plus mask/composite in the present command buffer.

## Tests

- `tests/gate_unit_test.cpp`: portable JSON loader/scorer, selector
  budget/smoothing/hysteresis/scene-cut/low-confidence checks, optional OOD
  parsing/distance and frame-gate model parsing/scoring (always built).
- `tools/test_gate_vector.py`: local GPU fixed-vector parity; skips when the
  game-derived vector is absent.
- `tools/test_hybrid_runtime.py`: local GPU runtime checks: fallback is
  bit-exact EASU, all-tile hybrid matches full neural, 25% budget leaves
  unselected tiles bit-exact EASU, frame-gate rejection is bit-exact EASU and
  acceptance matches the neural/hybrid path; skips when local model/gate is
  absent.

Known gate caveat: the v3 tile gate is trained on 7,680 expanded synthetic
tiles (test AUROC `0.828`, Spearman `0.693`, tile win-rate `0.858`). Its default
`--gate-min-score 0.8` floor skips low-confidence tiles and all held-out
synthetic `blocks` tiles (scores `0.14-0.52`); synthetic test gate @40% reaches
`0.20643` LPIPS vs EASU `0.23517`, and val gate @40% reaches `0.15355` vs EASU
`0.20434`. On private local game-content checks v3 improved LPIPS over EASU on
two capture sets but still regressed on a third high-sharpness benchmark-style
capture; PSNR/SSIM trade-offs remain and the local game-trained v1 gate remains
better on game footage. The synthetic gate is not a universal real-game gate;
mixed game-like data or a gate trained on game data is still needed for a
stronger real-game gate. The runtime floor, optional frame gate and fallback
path already exist to support it.

The v1 gate model, local gate labels and `spatial-2x-v1` weights are
game-derived and stay local. The code is MIT.
