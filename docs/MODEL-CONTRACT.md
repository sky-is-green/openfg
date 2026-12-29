# Model package contract

The app lane consumes a model package produced by the training lane. The
package is versioned, self-describing and contains a fixed test vector so the
runtime can be integrated before a model is wired into the compositor.

## Package layout

```text
model-package/
  model.onnx
  model.onnx.data          optional external weights
  config.json              or model-config.json
  testvector/              or test-vector/
    low.png  high.png  expected.png
    or input.npy  output.npy  expected.json
    (residual packages may also include easu.npy, easu_low.npy, residual.npy)
```

The v0 training packages use `model-config.json` and `test-vector/`.
`config.json` is the preferred public layout; the validator accepts both.
`tools/model-contract.py <package> --require-expected` validates the
configuration, ONNX files, hashes, scale and test-vector dimensions. The NPY
path is checked without requiring numpy.

## config.json

Required fields:

| Field | Value |
|---|---|
| `name` | Stable model name |
| `version` | Semver or date-based version |
| `scale` | `2`, `3` or `4` |
| `color_space` | `srgb` for v0 |
| `input` | Human-readable tensor description, must contain `NCHW` |
| `output` | Human-readable tensor description, must contain `NCHW` |
| `hdr` | `false` for v0 |
| `license` | Code/weight licence |

Optional fields:

| Field | Meaning |
|---|---|
| `tile` | `{ "supported": true, "min_size": N, "halo": N }` |
| `notes` | Free-form implementation notes |
| `training_data` | Short data statement, no game assets |
| `architecture` | Optional nested `{ kind, scale, channels, blocks }`; `kind` is `spatial` (default), `residual` (low-only residual) or `easu_residual` (6-channel low + EASU-low residual) |

## I/O contract

- Input: NCHW RGB, float, sRGB, range `[0, 1]`.
- Output: NCHW RGB, float, sRGB, range `[0, 1]` for spatial models.
- **Residual models (`architecture.kind = residual | easu_residual`):**
  ONNX input `low` is the same NCHW RGB low frame; `easu_residual` adds a
  second input `easu_low` (scale x scale box downsample of the quantized
  EASU+RCAS baseline).
  ONNX output `residual` is a signed high-resolution NCHW RGB residual, and the
  package contract is `final = clamp(EASU_baseline + max(residual, -0.01),
  0, 1)`. The residual lower clamp (`residual_min = -0.01`) is part of the
  deployment contract: the ONNX export wrapper and the runtime shuffle pass
  both apply it, and `config.json` records `output.residual_min`. Residual
  outputs are otherwise not clamped to `[0, 1]`; the runtime hybrid applies
  EASU and clamps the composite. Test vectors pin `easu.npy`, `easu_low.npy`
  (6-channel models), `residual.npy` (post-clamp ONNX output) and the
  composite `output.npy`.
- Output dimensions are exactly `input * scale`.
- The model must be fully convolutional; if tiling is not supported, 4K input
  may be split by the runtime with a suitable halo.
- HDR/10-bit is out of scope for v0. The runtime falls back to EASU/RCAS for
  HDR swapchains.
- The runtime owns colour conversion, alpha and presentation. The model only
  transforms RGB.

## Geometry

The runtime supports OFG model scales **2, 3 and 4** and requires
`output = input * scale` (the current public v7 family covers x2, x3 and x4):

- 720p -> 1440p is the intended 2x performance point.
- 1080p -> 4K is another 2x point; the 1440p display then downscales.
- Dedicated 3x/4x residual packages use the same contract with output and
  `output_channels = 3 * scale * scale`.
- 1080p -> 1440p is 1.33x, not an integer neural scale. It stays on EASU/RCAS
  model exists.

The scaler rejects a neural request whose output is not an integer 2x/3x/4x
matching the loaded model scale, rather
than silently resampling the model output.

## `.ofg` runtime file

The zero-copy Vulkan backend reads a single `model.ofg` file produced by
`tools/model-ofg.py`. It is little-endian and contains:

```text
offset 0   char[8]  "OFGNEUR1"
offset 8   u32      version = 1 (full image) or 2 (EASU-anchored residual)
offset 12  u32      scale = 2, 3 or 4
offset 16  u32      channels
offset 20  u32      blocks
offset 24  u32      input_channels = 3 (v1 or low-only v2) or 6 (v2 EASU)
offset 28  u32      output_channels = 3 * scale * scale
offset 32  float32[]  layer weights and biases
```

Layers are stored in this order: head, then `conv1, conv2` for each residual
block, then tail. Each layer is `out * in * 3 * 3` weights in ONNX order
`[out][in][3][3]`, followed by `out` bias values. The runtime requires
`scale` in 2..4, 3x3 kernels, pad 1, stride 1, `channels <= 64`, and the
PixelShuffle mapping `output[c, 2h+i, 2w+j] = tail[c*4 + i*2 + j, h, w]`.
The ONNX `DepthToSpace` must use `CRD` mode (the mode PyTorch exports);
`DCR` is rejected. Version 2 is consumed only by the hybrid path: input
channels 3 carry `low`, channels 6 append the scale x scale box-downsampled quantized
EASU+RCAS4 baseline; PixelShuffle produces a signed residual that the shuffle
pass adds to the quantized full-resolution EASU baseline before clamping.
Plain `--filter neural` rejects v2 files. A new architecture or scale needs a
new version/package, not a silent reinterpretation.

The runtime allocates three device-local activation planes, uploads the weight
buffer once and records prepare, convolution, residual-add, PixelShuffle and
residual-over-EASU passes in the presenter command buffer. No activation data
is read back to the CPU. The optional ncnn `.param` path remains available for
v1 full-image validation only.

## Test vector

- `low.png` / `input.npy`: exact input frame at the render resolution.
- `high.png` / `output.npy`: reference frame at the display resolution.
- `expected.png` or `output.npy`: model output (composite for residual
  models). When present, it must match the high-resolution dimensions.
  `expected.json` may provide SHA-256 hashes and the reference tolerance.
- Residual packages also pin `easu.npy` (EASU+RCAS baseline), optional
  `easu_low.npy` (box-downsampled auxiliary input), and `residual.npy` (raw
  ONNX residual).
- `input.npy` and `output.npy` are NCHW float32. PNGs are 8-bit previews and
  are not the exact float test data.

The fixed vector is a contract, not a benchmark. A model must reproduce its
own expected output (within tolerance) before the app lane wires it in.

## Runtime integration

1. Load `config.json`/`model-config.json`; reject unsupported scale, HDR or
   colour space.
2. Convert the ONNX package to `model.ofg` with `tools/model-ofg.py`.
3. Run `openfg-scaler --filter neural --model <package>/model.ofg` for v1
   spatial packages, or `--filter hybrid --gate <gate.json> --model
   <package>/model.ofg` for v2 residual packages. The Vulkan backend samples
   the captured frame, records the convolution and PixelShuffle passes, and
   leaves the result in a sampled image (the hybrid shuffle pass adds the live
   EASU baseline for v2 residual models).
4. Present on the swapchain. No CPU readback or upload is involved.
5. On any error or unsupported format, fall back to EASU/RCAS or passthrough.

The optional ncnn backend consumes a `.param` model produced by
`tools/model-ncnn.py`; it reads the frame back through CPU memory and is a
validation path, not the production runtime. The model package and weights
stay local unless their licence explicitly allows redistribution.

Other model runtimes/frameworks can be tested without converting to `.ofg`
through an external upscaler plugin (`--filter plugin:<id>`); the plugin
receives `model` and `gate` in its options JSON and runs behind a portable
RGBA8 CPU bridge. See [`PLUGINS.md`](PLUGINS.md). Model packages can be
imported through OpenFG Control or copied into `~/.local/share/openfg/models`.

## Distribution and hosting

Code and model weights live in separate repositories on purpose. The GitHub
repository holds the MIT code, Vulkan runtime, training/evaluation tools,
documentation and release history; a Hugging Face model repository holds the
immutable model package (`model.ofg`, ONNX files, `config.json`,
`provenance.json`, fixed test vectors and the model card). This keeps large
binary/test-vector artifacts out of the code clone, lets model visibility and
versioning/discussion follow Hugging Face conventions, and lets one runtime
support multiple independently versioned model packages.

The two sides must cross-link and pin the relationship instead of duplicating
it:

- the model card and README link to the GitHub source, runtime docs and
  compatible code branch/release;
- the GitHub docs link to the Hugging Face model repository and state the
  package version/contract (`OFGNEUR1` v2 residual over EASU, SDR integer
  scale 2/3/4 hybrid);
- `config.json` / `provenance.json` carry the package version, data statement,
  licenses and file hashes; the app/runtime pins the contract version it
  accepts rather than silently guessing;
- a public model package must be synthetic/permissive or otherwise
  redistributable; game captures and game-derived checkpoints stay out of both
  repositories.

The current v7 public packages are:

- 2x: <https://huggingface.co/SkyIsNotGreen/openfg-spatial-2x-v7-residual-synthetic>
- 3x: <https://huggingface.co/SkyIsNotGreen/openfg-spatial-3x-v7-residual-synthetic>
- 4x: <https://huggingface.co/SkyIsNotGreen/openfg-spatial-4x-v7-residual-synthetic>

The earlier v6 2x package remains at
<https://huggingface.co/SkyIsNotGreen/openfg-spatial-2x-v6-residual-synthetic>
(code and runtime docs: <https://github.com/sky-is-green/openfg>). Gate JSON
files carry an optional top-level `scale` (2/3/4; legacy files default to 2)
which the runtime checks against the loaded model scale.

## Acceptance

- `tools/model-contract.py --require-expected` passes.
- Runtime test vector matches the expected output. The CPU/ONNX contract
  tolerance is `atol=2e-3`. The zero-copy Vulkan path matched the training
  model to 1 LSB on the deterministic test pattern (mean absolute difference
  `4.7e-5` in RGBA8). The ncnn FP16 path measured max `6.0e-3`, mean
  `3.7e-4`, p99 `1.8e-3` against the ONNX output. Record the actual backend
  delta in the model card.
- The model card documents training data, limitations and licence.
- Latency and VRAM are measured on the target GPU.
- No game captures or checkpoints are committed to the repository.

## Versioning

A model package is immutable once published. Changes to scale, colour space,
normalization or tiling require a new package version. The app should refuse
an unknown major contract version rather than guessing.
