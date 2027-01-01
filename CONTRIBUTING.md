# Contributing to OpenFG

OpenFG is an MIT-licensed Vulkan frame-generation layer and companion scaler
for Linux. Contributions are welcome from people working on the layer, the
scaler, the tools, documentation, or real-game testing.

## Before you start

- Small bug fixes, docs corrections and test additions can go straight to a
  pull request.
- For a new feature or behaviour change, open an issue first so the approach
  can be agreed. The layer affects every Vulkan application on a user's
  machine; unexpected blocking, swapchain assumptions or default changes are
  hard to undo once released.
- Read the relevant document before changing it:
  - [docs/TESTING.md](docs/TESTING.md) for layer runtime checks and reporting
  - [docs/SCALER.md](docs/SCALER.md) and [docs/FFX.md](docs/FFX.md) for the
    companion scaler and FidelityFX backend
  - [THIRD_PARTY.md](THIRD_PARTY.md) for what is vendored and why
- Never send keyboard or mouse input to a game on someone else's behalf while
  testing. Run the game yourself, or ask the contributor/tester to play.

## Development setup

### Requirements

- C++20 compiler, CMake 3.20+, Ninja
- `glslc` (shaderc) and `glslangValidator` (glslang)
- Python 3 for shader embedding and the Python tools
- Vulkan headers are vendored; no system Vulkan-Headers package is required
- Optional dependencies for the full scaler/presenter are detected with
  pkg-config: SDL3, `libpipewire-0.3`, `dbus-1`, `wayland-client`, and ncnn
  for the optional `.param` neural validation path

### Build

CI builds both GCC and Clang with `-Werror`. A local release build:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS=-Werror
cmake --build build -j"$(nproc)"
```

For the other compiler:

```sh
cmake -S . -B build-clang -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_CXX_FLAGS=-Werror
cmake --build build-clang -j"$(nproc)"
```

### Tests and checks

```sh
ctest --test-dir build --output-on-failure
VK_LAYER_PATH=/path/to/vulkan/explicit_layer.d \
  ctest --test-dir build -R layer_headless --output-on-failure
./build/openfg-cli validate
./build/openfg-cli test mpv game.exe
python3 -m py_compile gui/*.py tools/*.py tools/scaler-lab/*.py
git diff --check
```

CI runs the build, `ctest`, CLI smoke tests and Python syntax checks. It does
not have SDL3, PipeWire, Wayland, ncnn or a GPU, so runtime changes still need
local testing. The `layer_headless_*` tests run on a real GPU with
`VK_EXT_headless_surface` and automatically load the Khronos validation layer
when it is installed.

### Runtime testing

For a layer change, test a real Vulkan application or game — not only the
synthetic tools. For example:

```sh
# Baseline without the layer
DISABLE_OPENFG=1 <game>

# Layer enabled with an isolated log; use your own test profile
OPENFG_CONFIG=/tmp/openfg-test.toml OPENFG_ENABLE=1 \
  OPENFG_GENERATOR=ffx OPENFG_OVERLAY=1 \
  OPENFG_LOG=/tmp/openfg-layer.log <game>
```

Test the modes your change affects. If you change one option, also check it
combined with the options that interact with it (for example fill-fps,
non-blocking present, the activation gate, and the overlay). For live control
changes, test the OSD/CLI without restarting the game (overlay, pause/resume,
multiplier, fill target, start below) and the global hotkeys through
`openfg-tray` when they are available.

For a companion scaler change, at least run the headless test path:

```sh
./build/openfg-scaler --headless --source test --static \
  --input 640x360 --output 1280x720 --frames 1 \
  --dump /tmp/scale-out.rgba
```

If your change touches PipeWire capture, SDL3 presentation, click-through or
the optional neural backend, build with those dependencies and test the real
path. Do not commit a test install over the user's layer: restore the previous
`~/.local/lib/libopenfg-layer.so` or use an isolated prefix after testing.

Record the practical details in the pull request: GPU, Vulkan driver/version,
application or game, resolution, mode/options, and whether the result was
measured with the layer or scaler. A short log excerpt or screenshot of the
overlay is more useful than "it works". Keep game footage local.

## Coding guidelines

- Match the style of the surrounding code. C++20 is used throughout; keep
  changes focused and avoid unrelated reformatting.
- New source, shader and Python files must carry the MIT SPDX header:
  - C++/shader: `/* SPDX-License-Identifier: MIT */`
  - Python/shell: `# SPDX-License-Identifier: MIT`
- New shaders belong under `src/openfg/shaders/` and are embedded by the
  existing CMake pipeline. Do not commit compiled `.spv` files or generated
  build output.
- Reuse `src/vkutil` and the existing runtime/layer loading wrappers. Device
  functions in the layer must be loaded through the layer's function table,
  not linked directly, and optional functions must be checked for null.
- Keep the layer's pass-through path intact. Unsupported devices, swapchain
  formats, queue families or missing extensions should fall back to the
  original present path without breaking the application.
- New configuration fields and `OPENFG_*` environment overrides must be
  documented in `README.md`, validated, and covered by a test when possible.
  Validate old configs and keep defaults backward compatible.
- For scaler changes, keep `--headless --source test` working without SDL3,
  PipeWire or Wayland, and guard optional features with their build defines.
- Performance claims need a before/after measurement with the same workload,
  resolution, driver and settings. Report app fps, presented fps, generated
  percentage or overhead as appropriate; do not compare a layer-only number
  with a full capture-path number.
- Tests and benchmarks must be deterministic or document their setup. Keep
  generated test data out of the repository.

## Licensing and provenance

OpenFG is MIT-only. New code and assets must be compatible with that:

- No proprietary, signed-binary or non-MIT model weights or libraries. In
  particular, do not add NVIDIA DLSS code/weights, Lossless Scaling/lsfg-vk
  assets, FSR4 signed binaries/model terms, or game-derived model weights.
- Vendored third-party code needs a compatible licence, its notices preserved,
  and an entry in `THIRD_PARTY.md`. Prefer existing system dependencies for
  optional features instead of vendoring.
- If a contribution was developed inside another project, confirm that you
  have the right to contribute it under OpenFG's MIT licence and note the
  provenance in the PR. The new files still need the MIT SPDX header.
- No game captures, checkpoints, game-derived weights, private logs, personal
  configs or screenshots containing game footage in the repository. Keep those
  local; the synthetic test data and generated outputs are ignored by git.

## Pull request checklist

Copy this checklist into the PR description. Mark items that do not apply as
N/A and explain any testing that was not possible.

- [ ] The change is focused and has no unrelated commits or generated files.
- [ ] GCC and/or CI build passes with `-Werror` (ideally both GCC and Clang).
- [ ] `ctest --test-dir build --output-on-failure` passes.
- [ ] `openfg-cli validate` and the CLI smoke tests pass.
- [ ] Python syntax check passes (`tools/`, `gui/`, `tools/scaler-lab/`).
- [ ] Layer changes were tested on a real Vulkan application or game, and the
      GPU/driver/app/resolution/mode are stated in the PR.
- [ ] Scaler changes were tested through the headless path and, if relevant,
      the real capture/presentation path with optional dependencies built.
- [ ] Interactions with related options were checked (for example overlay +
      fill-fps + non-blocking present, gate/pacing changes, 8-bit/10-bit
      swapchains, multiple swapchains, fallback paths).
- [ ] New or changed configuration and `OPENFG_*` overrides are documented and
      tested.
- [ ] Documentation is updated (`README.md`, `docs/`, `THIRD_PARTY.md` as
      applicable).
- [ ] New files have the MIT SPDX header; no incompatible licence or
      third-party asset was added.
- [ ] No game captures, game-derived weights/checkpoints, private logs,
      personal configs or build artifacts are included.
- [ ] No test layer install, temporary debug default or test profile is left
      installed on the machine.
- [ ] `git diff --check` passes.

## Pull request style

- Branch from `main` and rebase or merge `main` before asking for review.
- Write commit subjects in the imperative mood, for example
  `layer: keep the overlay steady when a frame is skipped`.
- Explain what changed and why in the PR description. Include test commands or
  log excerpts and any known limitations.
- Runtime evidence from a real game is much stronger than synthetic-only
  numbers, but state exactly what was tested. Games and hardware vary.
- Small follow-up commits on the PR branch are fine. Maintainers may push a
  small fix directly to the PR branch when “Allow edits by maintainers” is
  enabled; they will say so in the PR.
- CI may require approval for a first-time contributor's workflow run. That is
  a repository setting, not a comment on the change.

## Reporting issues

Use [docs/TESTING.md](docs/TESTING.md) for the layer test matrix and reporting
details. Include the OpenFG version/commit, GPU and driver, application or
game, resolution, relevant config/overrides and a short layer log excerpt
(`OPENFG_LOG`) where possible. Report whether the issue happens with the layer
disabled, with the specific option toggled, and on which backend/generator.
