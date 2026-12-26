## Summary

<!-- What changed and why? -->

## Testing

- GPU / driver:
- Vulkan application or game / scaler path:
- Resolution / mode / options:
- Commands or log excerpts:
- Not tested:

## Checklist

- [ ] The change is focused and has no unrelated commits or generated files.
- [ ] Build passes with `-Werror` (GCC/Clang or CI).
- [ ] `ctest --test-dir build --output-on-failure` passes.
- [ ] CLI smoke tests and Python syntax checks pass.
- [ ] Runtime-tested the affected paths and recorded the details above.
- [ ] Checked interactions with related options (overlay/fill-fps/non-blocking,
      pacing/gate, 8-bit/10-bit, multiple swapchains, fallback paths).
- [ ] Configuration and `OPENFG_*` documentation updated where needed.
- [ ] New files have the MIT SPDX header; no incompatible licence/assets added.
- [ ] No game captures, game-derived weights/checkpoints, private logs or
      personal configs included.
- [ ] No temporary test install, test profile or debug default left behind.
- [ ] `git diff --check` passes.

See [CONTRIBUTING.md](../CONTRIBUTING.md) for the full guide.
