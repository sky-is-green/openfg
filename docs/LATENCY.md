# Latency

Frame generation has three different costs, and they should not be mixed:

1. **Generator cost** — copy, flow, interpolation and submit work inside the
   layer. This is the `overhead` field in the debug log (and `gpu avg` in
   `fg-lab`).
2. **Real-frame present latency** — time from the application's
   `vkQueuePresentKHR` to the presentation engine finishing the real frame.
   This is what `present_timing = true` measures with
   `VK_KHR_present_id`/`VK_KHR_present_wait`.
3. **Input-to-photon latency** — input sampling + simulation + render +
   present + scanout. A Vulkan layer cannot see the input side; that needs a
   hardware latency tester or a high-speed camera.

`present_timing` is opt-in because enabling present IDs can make the
compositor pace presents. It is a measurement mode, not a normal-play setting.
The layer now prefers `VK_EXT_present_timing` (with `VK_KHR_present_id2` and
`VK_KHR_calibrated_timestamps`) when supported, then `VK_KHR_present_wait2`,
then the legacy `VK_KHR_present_id`/`VK_KHR_present_wait` path. All are
transparently enabled by the layer only while `present_timing = true`;
`OPENFG_PRESENT_API=timing|wait2|legacy` forces one path for A/B tests.

Local probes on the RX 7900 XT / Wayland setup:
- **vkcube 640x360, Wayland, FIFO:** `VK_EXT_present_timing` exposes
  `IMAGE_FIRST_PIXEL_OUT` and measures p50 ~42.0 ms (p95 ~42.1 ms), matching
  `VK_KHR_present_wait2` (p50 ~42.4 ms) and legacy `present_wait` (p50
  ~42.4 ms). It also reports `refreshDuration = 6.058 ms` (165.08 Hz) and
  `refreshInterval = 0` (VRR unknown) on this compositor.
- **GravityMark 640x360, XWayland, FIFO:** the surface exposes only
  `QUEUE_OPERATIONS_END` and `REQUEST_DEQUEUED`; RADV's `REQUEST_DEQUEUED`
  timestamps did not convert to a valid time relative to submission (negative
  latency), so the layer rejects them and falls back to queue-operations-end
  (~3 ms p50, not display-complete). `wait2` matches legacy here: 16.66 vs
  16.67 ms p50. This is a stage-availability limitation of the current XWayland
  surface, not a timing failure; `wait2` remains the useful fallback there.
- Headless validation tests cover the present-timing configuration and the
  forced `wait2` path (`layer_headless_present_timing` and
  `layer_headless_present_timing_wait2`) with zero Khronos validation
  errors/warnings; the headless surface has no present-timing extension
  support, so it exercises the wait2 fallback. The `VK_EXT_present_timing`
  swapchain path itself was run on the real Wayland/XWayland surfaces in local
  vkcube/GravityMark sessions; its validation output introduced no new VUIDs
  beyond the layer's pre-existing API-1.0/backend-image diagnostics on vkcube.

## Measured example

SpongeBob S01E01, 512x384, 23.976 fps, mpv/gpu-next Vulkan, 165 Hz display.
Same clip and settings for every row; `p50` is the real frame's
submit→present-complete time.

| generator | app fps | presented fps | overhead | present p50 |
|---|---:|---:|---:|---:|
| off (baseline) | 24.0 | 24.0 | 0.00 ms | **41.98 ms** |
| 2x flow | 24.0 | 48.0 | 0.16 ms | **41.98 ms** |
| 2x blend | 24.0 | 48.0 | 0.14 ms | **41.98 ms** |
| 2x hold | 24.0 | 48.0 | 0.15 ms | **41.98 ms** |
| 4x flow | 24.0 | 96.0 | 0.27 ms | **41.98 ms** |

The same test at 60 fps shows the boundary:

| source | mode | app fps | presented fps | present p50 | present p95 |
|---:|---|---:|---:|---:|---:|
| 60 | off | 60.2 | 60.2 | 16.98 ms | 17.00 ms |
| 60 | 2x flow | 60.1 | 120.2 | 16.99 ms | 32.98 ms |
| 60 | 4x flow | 60.1 | 165.8 | 49.99 ms | 50.00 ms |

At 24 fps there are enough spare refresh slots that 2x and 4x added **no**
real-frame present latency; at 60 fps, 2x keeps the p50 but some frames hit
two intervals (p95 33 ms), and 4x wants 240 presents/s on a 165 Hz display, so
the real frame lands about three source intervals later (p50 50 ms).

The rule of thumb is **source rate × multiplier ≤ display refresh**. For
2x on 165 Hz that means a source cap around 82, not 120; for 4x it means
around 41. Dividing evenly matters too: 60 or 120 presented fps on 165 Hz is
2.75 or 1.375 refresh intervals, so frames alternate between two and three
vblanks. A 120 Hz display mode makes 60 and 120 presented fps exact.
`max_presented_fps = -1` derives that cap from the detected display
refresh automatically. `target_fps` remains a manual activation threshold;
when both are set, the stricter one wins. The UI calls it **Start below
(source)**; both values are source rates, and the presented rate is
`source × multiplier`. Above the effective threshold the
layer stays off, which is the efficiency feature, not a latency reduction.
For lower latency, raise the source rate (30→60, 60→120, or ~82→164 on
165 Hz) rather than raising the threshold; a higher threshold only decides
when generation engages.

### Experimental floor and latency governor

Two opt-in settings target overload and very slow scenes without changing the
default behavior:

- `min_source_fps = 24` (or another `1`–`240` value) keeps generation off while
  the measured source rate is below the floor. It stops generation immediately
  when the floor is crossed and returns through the normal gate when the source
  recovers; debug logs say `below min source floor`.
- `latency_governor = true` watches the fence from the previous generated
  frame. Each present where that fence is still busy counts as late; three
  late observations reduce the allowed generated-frame budget by one (2x drops
  to zero, 4x steps from three to two to one to zero), and 60 calm frames
  restore one step. The governor is a conservative backpressure heuristic for
  tuning; debug logs report `governor: level ...`.

Both are implemented and covered by unit/headless checks, but live cadence and
quality thresholds still need game testing across GPUs before any default
changes. See [CONFIG.md](CONFIG.md) for the keys and environment overrides.

A brief controlled GPU-stress check on Spyro (six parallel 720p `fg-lab`
processes with `latency_governor = true`) saturated the GPU enough that Spyro
dropped to ~1.4 app fps, then recovered to 60 → 120 after the load stopped.
The governor did **not** change level during that test: once the source frame
interval became hundreds of milliseconds, the generated fence still finished
before the next source present. The governor targets late generated work
relative to source cadence (for example a slow GPU or 4K/8K/high-multiplier
cases), not total GPU starvation of the game itself. That late-fence scenario
still needs a slower-device or heavier-workload live check.

Local virtual-source checks (vkcube, temporary source-rate throttle):
`min_source_fps = 24` stops generation at 15 fps (log `below min source
floor`, presented ~15.5 fps) and generates normally at 30 fps (30 → 90 fps at
3x). `max_presented_fps = -1` with 3x on a 165 Hz display (gate 55 fps)
starts after the 1 s dwell at 30 fps and stays off at 60 fps. These validate
the gate/floor paths outside the headless unit tests; real game-sourced
cadence remains the live confirmation.

### Experimental paced presentation

`OPENFG_PACED_PRESENT=1` enables the opt-in half-frame pacing prototype. All
GPU work still happens on the application's present call, while presentation
is paced by a per-swapchain worker thread. The target spacing is one
source-frame share (`frame interval / (generated frames + 1)`, clamped to
0.5–25 ms); `OPENFG_PACED_HOLD_MS` overrides the hold for experiments.

- **2x:** the single generated frame is presented inline and the worker defers
  the real frame by one share.
- **3x/4x:** the generated copies are submitted inline, then the generated
  frames and real frame are handed to the worker as one sequence; it presents
  the first immediately and holds one share between each subsequent present
  (three presents for 3x at ~5.56 ms spacing at 60 fps, four for 4x at
  ~4.17 ms).

The app and worker serialize all queue/swapchain host calls through a layer
mutex; the next present, `vkQueueWaitIdle`, `vkDeviceWaitIdle`, swapchain
destruction and device destruction drain or flush the worker before touching
swapchain state. The prototype only engages for a single swapchain with a
non-null generated frame, no present timing, and no enabled generator failure.
Common DXVK/Proton present chains are carried into the deferred call:
incremental-present regions are treated as full-frame damage hints, while
present IDs, per-present modes and present fences are copied, and `pResults`
is filled with success. Unknown `pNext` structures fall back to the inline
path and log a one-time `paced present fallback` diagnostic in debug mode.
Application `vkAcquireNextImageKHR`/`2` calls drain the worker while pacing is
enabled, so the app cannot over-acquire swapchain images while deferred
presents are still pending; this fixed the 3x hidden-swapchain validation VUID
in the headless test.

`layer_headless_paced`, `layer_headless_paced_3x` and
`layer_headless_paced_4x` run the headless Khronos-validation smoke tests with
`OPENFG_PACED_PRESENT=1`, short holds and 20 frames; all pass with zero
validation errors/warnings. This is a prototype, not a default pacing mode.
Debug logs show `experimental paced presentation enabled` and
`paced present: first deferred real frame, hold ... ms` when the worker is
actually used; common DXVK/Proton present chains are carried into the job and
unknown chains log `paced present fallback`.

Live Spyro at the 60 fps cap with `OPENFG_PRESENT_MODE=mailbox` and
`OPENFG_PACED_PRESENT=1`: the worker engaged with an 8.34 ms hold, held
60 → 120 fps at ~0.16–0.17 ms overhead with frame p50 ~16.66 ms and p95
~16.86–17.04 ms, and the tester reported visibly smoother motion, including
during fast camera movement. That run changed both the present mode and pacing
at once (the earlier Spyro MAILBOX launch was still IMMEDIATE before the
rewrite), so a MAILBOX-only A/B is still needed to isolate the worker's
contribution. Longer sessions/VRR/teardown tests remain before considering a
default change; 3x/4x have headless validation but still need live game
testing.

Local simulated-source cadence check (vkcube 640x360, `generator = "blend"`,
MAILBOX, a temporary source-rate throttle and present-call trace used only for
this experiment): with the source throttled to 30 fps, 2x/3x/4x unpaced
MAILBOX submits all frames of a source frame in a 0.01–0.09 ms burst, while
paced presentation spreads them to 16.7 / 11.2 / 8.4 ms median gaps (first to
last present span 16.7 / 22.4 / 25.2 ms). At 60 fps, 2x/4x paced gaps are
8.4 / 4.2 ms. App and presented rates matched the unpaced run in every case
(30 → 60/90/120 fps and 60 → 120/240 fps), confirming the paced holds follow
`source_interval / (generated + 1)` without changing throughput.

A 10 s paced 30 fps 3x run at 10 s completion held 30.0 → 90.1 fps with ~0.18 ms
overhead and frame p50 33.33 ms / p95 33.35 ms (no failures or teardown
issues). The same throttled setup also confirms the mailbox rationale at
60 fps 4x (240 presented fps > 165 Hz display): `present_mode = "keep"`
(FIFO) presented 165.8 fps with 64% generated frames while `"mailbox"`
presented 240.5 fps with 75% generated frames; app rate stayed 60.1 fps in
both. At 30 fps 3x (90 presented fps < 165 Hz), keep and mailbox both held
30.1 → 90.2 fps.

### Live layer observations

Real-game runs on the 165 Hz / RX 7900 XT / Wayland setup on 2026-12-31:

- **Spyro, uncapped (~219 app fps):** the layer tried to insert 2x frames
  but its zero-timeout swapchain acquire found no spare image, so generated
  frames stayed at 0% and presented stayed ~219 fps at ~0.07 ms overhead. The
  user reported uncapped play felt much snappier than the 60 fps cap.
- **Spyro, 60 fps cap:** 60.0 app → 120.0 presented, 50% generated, ~0.17 ms
  overhead. The user reported it still felt like 60 fps in responsiveness.
  Frame generation smooths the displayed motion; it does not shorten the
  game's input/render loop.
- **Path of Exile 2, sRGB hidden swapchains:** stable through repeated
  swapchain recreation. At ~164 app fps, IMMEDIATE presented ~206–214 fps
  while the opt-in MAILBOX override presented ~222–224 fps, both at ~0.13 ms
  overhead. At a 60 fps cap it held 60.0 → 120.0 with 50% generated; the
  loading screen stayed at 2x from ~30 fps (59 presented).

For latency-sensitive play, native uncapped fps above the display refresh is
still preferable. Setting `max_presented_fps = -1` (or enabling the activation
gate) keeps generation off above `refresh / multiplier` (82.5 fps at 165 Hz on
2x), while still generating when a GPU-bound scene drops below it.

### Activation gate controls

| Display | 2x | 3x | 4x |
|---:|---:|---:|---:|
| 165 Hz | 82.5 fps | 55 fps | 41.25 fps |
| 144 Hz | 72 fps | 48 fps | 36 fps |
| 120 Hz | 60 fps | 40 fps | 30 fps |

- Leave **Start below** at *Auto* to use the automatic threshold from **Max
  presented FPS**.
- Set **Start below** to a lower rate to keep generation off at lower frame
  rates and save more GPU.
- Set **Max presented FPS** to a custom value if display refresh detection is
  wrong or you want a different presented cap.
- Turn **Max presented FPS** off to use **Start below** alone; this allows a
  threshold above refresh ÷ multiplier, which can exceed the display and add
  delay.
- Turn off **Activation gate** (or use the **Always 2x** / **Always 2x · Fast**
  preset) to generate on every real frame even above the display refresh.

The control panel also reports display cadence. For the cleanest motion, the
presented rate should divide the refresh evenly: 60 and 120 fps on 120 Hz are
exact, while 60/120 on 165 Hz alternate between two and three (or one and two)
refresh intervals. VRR state detection is read-only: the layer never writes DRM
properties or changes pacing policy automatically. See [CONFIG.md](CONFIG.md)
for `max_presented_fps`, `target_fps`, `fill_fps` and `pacing`.

## Pacing modes

`pacing = "adaptive"` is the default. It uses the measured-rate threshold and
a one-second dwell in both directions. `pacing = "capped"` assumes the
application itself is capped at `refresh / multiplier`. It starts generating
on the first frame below the target, with only the over-refresh stop as a
safety. A variable-rate 30↔90 fps test with a 60 fps target measured:

| event | adaptive | capped |
|---|---:|---:|
| below threshold → start decision | 1000 ms | immediate |
| first generated frame after start | 7 ms first, 2 ms restart | 7 ms first, 2 ms restart |
| source change → first generated frame | ~1.1 s | ~0.1–0.2 s (EMA detection) |
| above threshold → stop decision | 1000 ms | 1000 ms safety |
| source change → generation stops | ~1.17 s | ~1.17 s |
| 0.5 s excursions | cancelled both directions | dips start at once; spikes ignored by the safety stop |

In a 60 fps capped pipeline (2×, target 60), the first generated frame arrived
**6.8 ms after the first present**, with presented fps at 120.2 and no safety
stop. That is the clean-pipeline case: the app cap supplies the pacing, so the
layer does not need to wait for a threshold dwell. In capped mode a very short
startup interval can be ignored for the first 200 ms to avoid a spurious
over-refresh stop.

The capped mode is intended for a game-side FPS limit at the source cap. It
removes the one-second startup wait and gives a steady generated cadence. The
adaptive mode remains the right choice when the application is uncapped and
the layer has to decide from the measured rate.

### Fractional fill and refresh lock

`fill_fps` turns pacing into a fractional presented-rate target:

- `0` = off (the legacy integer cap/gate behavior above),
- `-1` = detected display refresh,
- `1`–`1000` = explicit presented fps target.

The effective fill target is `min(fill target, max_presented_fps)` when both
are set (with `max_presented_fps = -1` resolving to display refresh). The
multiplier remains the hard cap on frames inserted before each real frame, so
a target above `source × multiplier` is simply bounded by the multiplier.

Each real frame's elapsed interval is converted into generated frames with a
fractional accumulator: `owed += elapsed × target − 1`, the integer part is
emitted up to the multiplier cap, and the remainder carries to the next
frame. On a 60 fps source with a 165 fps target and a 4× cap the accumulator
emits an average 1.75 generated frames per real frame (2.75× total, 165 fps)
in a balanced pattern rather than only integer 2×/3× steps. A 90 fps source
averages 1.83× at the same target. Credit is non-negative (a source slower
than the target cannot bank negative debt) and bounded to one frame; a
skipped interpolation pair or a failed swapchain acquire returns bounded
credit for deferred catch-up, while an interval over 0.5 s resets the
accumulator instead of bursting after a stall.

When a fill target is active it also becomes the source activation threshold,
because insertion is useful while source fps is below the presented target.
Adaptive pacing starts after the 1 s dwell below `0.99 × target` and stops
after 1 s above `1.01 × target`; capped pacing starts immediately below
`0.995 × target`. A manual `target_fps` below the fill target remains the
stricter gate (and keeps its 5% hysteresis band). With no fill target, the
legacy `max_presented_fps / multiplier` gate and tolerances are unchanged.

Example on 165 Hz, `fill_fps = -1`, 4×:

| source fps | average generated/real | average multiplier | presented fps |
|---:|---:|---:|---:|
| 60 | 1.75 | 2.75× | 165 |
| 90 | 0.83 | 1.83× | 165 |
| 120 | 0.38 | 1.38× | 165 |
| 164 | idle (within 1% gate band) | 1× | 164 |

With a 2× multiplier, 90 fps still reaches 165 (1.83× is below 2×), while
60 fps is bounded to 120 (2×). The control panel exposes this as **Fill
target: Auto (detected display refresh)** and the **Refresh fill · 4x**
preset; `openfg-cli control fill-fps -1` changes it live.

The cap is observable directly. On the same 165 Hz display:

| source | mode | cap | app fps | presented fps | present p50 |
|---:|---|---:|---:|---:|---:|
| 90 | 2x flow | auto (165) | 90.2 | 90.2 | **10.99 ms** |
| 90 | 2x flow | `OPENFG_REFRESH=200` | 90.2 | 165.2 | **33.01 ms** |
| 60 | 4x flow | auto (165) | 60.2 | 60.2 | **16.99 ms** |
| 30 | off | — | 30.2 | 30.2 | **33.00 ms** |
| 30 | 2x flow | auto (60) | 30.2 | 60.0 | **33.00 ms** |

The first row is the intended low-latency behavior: 90 × 2 = 180 presents/s
would not fit in 165 Hz, so the layer leaves the game native. The second row
shows what happens without the cap — the real frame lands two refresh
intervals later. The 60 fps 4x row wants 240 presents/s and is likewise left
native. `OPENFG_REFRESH` is also the fallback for sandboxes where the DRM card
nodes are hidden.

The 30 fps/60 Hz rows are the exact-boundary case, measured on the same
165 Hz panel with `OPENFG_REFRESH=60` rather than a physical 60 Hz mode. The
cap is `60 / 2 = 30 fps`, so the layer starts generating when the source is
at the cap (0.5% measurement tolerance) instead of requiring the manual
`target_fps`'s 5% headroom. 2x doubles the presented rate from 30 to 60 fps
without adding real-frame present latency: the p50 stays at 33 ms. This is
the main reason the presented cap is preferable to a hand-computed
`target_fps`.

The detected refresh is the active CRTC mode of the display card. If the
swapchain extent matches a mode, that connector wins; otherwise the
highest-refresh active connector is used. On a mixed-refresh multi-monitor
setup, a windowed game can therefore be capped for the faster display; set an
explicit `max_presented_fps` in that case.

When DRM exposes the connector property `vrr_capable` and the CRTC property
`VRR_ENABLED`, the layer records both read-only alongside the refresh in
status, benchmark metadata, the OSD, the control panel and detailed overlay
mode. If VRR is enabled, the control panel suppresses its fixed-refresh
cadence warning. This does not change pacing, and the layer never writes DRM
properties; properties are unavailable in sandboxes without DRM access.

With a concurrent GPU load, 4x at 24 fps also slipped to a p50 of ~83 ms.
Measure at the actual game rate and load.

## Generator compute cost

vkmark cube, 2560x1440, immediate, GPU otherwise idle. The absolute app rate
is present-bound; the useful number is the layer work per real frame. The
performance-mode rows are the 3×3 refinement build; absolute fps varies with
background load.

| generator | mult | app fps | presented fps | layer work |
|---|---:|---:|---:|---:|
| off | — | 22,789 | 22,789 | 0.00 ms |
| hold | 2x | 4,028 | 8,057 | 0.19 ms |
| blend | 2x | 2,803 | 5,607 | 0.27 ms |
| flow | 2x | 1,082 | 2,164 | 0.86 ms |
| flow performance | 2x | 1,440 | 2,880 | **0.63 ms** |
| hold | 4x | 1,404 | 5,615 | 0.62 ms |
| blend | 4x | 1,192 | 4,767 | 0.96 ms |
| flow | 4x | 790 | 3,156 | 1.20 ms |
| flow performance | 4x | 914 | 3,652 | **1.03 ms** |

## Generator quality and cost

1440p synthetic scenes, `fg-lab` GPU time and PSNR:

| generator | pan ms | pan dB | ghost dB | what it is |
|---|---:|---:|---:|---|
| flow | 1.71 | 33.87 | 26.56 | 5×5 refinement |
| flow performance | 0.99 | 33.84 | 26.57 | half-res flow + 3×3 refine |
| ffx | 0.90 | 33.17 | 26.59 | FidelityFX 8×8 block flow |
| ffx performance | 0.48 | 33.00 | 26.55 | FidelityFX half-size flow |
| blend | 0.02 | 20.81 | 22.53 | linear A/B blend |
| hold | 0.02 | 18.86 | 20.57 | repeat the current frame |

The FidelityFX path is about 1.9–2.1× faster than openfg flow at the same
setting and leads zoom/static; the repaired dense flow leads pan (33.87 vs
33.17 dB), occlusion (21.33 vs 21.18 dB) and ghost excess (1.904 vs 1.922
quality, 1.901 vs 1.951 performance). Both timings include the static-UI
mask. Blend and hold are comparison baselines, not shipping modes.

## Reproducing

```toml
[openfg]
enabled = true
generator = "flow"          # this run used flow; ffx is now the default
pacing = "adaptive"         # adaptive or capped
max_presented_fps = -1      # detected display refresh; 0 = off
present_timing = true
debug = true
```

The layer logs the detected mode once, for example:

```text
[openfg] display: DP-1 2560x1440 @ 165.08 Hz
```

Run the same fixed scene for each generator and read
`~/.local/state/openfg/layer.log`:

```text
[openfg] perf: app 24.0 fps, presented 48.0 fps, overhead 0.16 ms, generating yes
[openfg] path: source 0.05 ms, generate 0.07 ms, copies 0.00 ms, present 0.01 ms (301 frames)
[openfg] present latency: p50 41.98 ms, p95 42.01 ms, p99 42.02 ms (120 samples)
```

The `path` line splits the layer work into source copy, generator submission,
generated-frame copies and the final present. At 60 fps it is about 0.13 ms
total; at a synthetic 1,400 fps the `source` segment includes waiting for the
previous generated copy, which is present backpressure rather than CPU cost.

For the layer-free generator numbers, use
`fg-lab --generator flow|ffx|blend|hold`, `tools/bench.py --generator ...` and
`tools/ghost_bench.py --generator ...`.

Some applications create a device where the present-id features are not
advertised (vkmark did here). The layer logs `present timing: unsupported` and
still reports app/presented fps, but not the present latency percentiles.

## What this does not measure

- Input-to-photon latency. It needs an external marker/camera or a hardware
  latency analyzer.
- GPU execution time separately from CPU submit time in the layer. `fg-lab`
  gives the clean GPU number; the layer's `overhead` includes present/copy
  submission.

## Companion scaler

The companion scaler has a different timing model: it is not generating
frames, only capturing, upscaling and re-presenting the source. Measure it in
two modes.

**Normal mode** (`--present-timing` off) is the play path. A 600-frame
GravityMark 1080p window, cropped to 1920x1080 and upscaled to 2560x1440,
measured on the RX 7900 XT:

| Segment | p50 |
|---|---:|
| Capture wait | 17.56 ms |
| Acquire | 0.03 ms |
| Submit | 0.48 ms |
| Capture-to-present | 0.71 ms |
| EASU+RCAS GPU pass | 0.29 ms |
| Present GPU pass | 0.10 ms |

The run completed 600 frames in 9.96 s (**60.25 fps**). The capture wait and
source interval dominate; the scaler's own path is sub-millisecond. A 60 fps
source on a 165 Hz display still has an uneven 2/3-refresh cadence; VRR or a
matching display mode is the future fix. A deeper present pipeline is not
justified while the source/capture path is the limiter.

**Diagnostic mode** (`--present-timing` on) waits for `vkWaitForPresentKHR`
and adds about 16.2 ms per frame; the same 1080p run drops to 55.2 fps. This
is useful for capture-to-display latency but should not be enabled for normal
play. It needs `VK_KHR_present_id` and `VK_KHR_present_wait`.

The 720p -> 1440p ultra-performance mode is about 60 fps on the same source
but visibly softer; 1080p is the performance mode. Neither is a quality mode.

## Neural 2x backend (v0)

The training lane's proxy model is 2.29 ms p50 / 2.37 ms p95 GPU-only at
720p -> 1440p (170 MB peak) and 5.12 ms p50 at 1080p -> 4K (380 MB) on the
RX 7900 XT. Those are PyTorch/MIOpen numbers, not the scaler runtime.

The zero-copy Vulkan backend records all passes in the presenter command
buffer. The GPU timestamps measured **7.0 ms p50 / 8.8 ms p95** at
720p -> 1440p (about 109 fps headless) and **15.3 ms p50** at 1080p -> 4K
(about 48 fps) on the same GPU. The output matched the training model to
1 LSB on the deterministic test pattern (mean absolute difference 4.7e-5).
This is roughly 3x slower than the MIOpen proxy because the current kernel is
a direct FP32 convolution with small workgroups, not a tuned GEMM. FP16 and
register tiling are the next performance steps; 1080p -> 4K is not yet a
60 fps path.

The optional ncnn validation backend transfers the frame through CPU memory.
It measured about 32 ms p50 at 720p -> 1440p, so it remains validation-only.
Do not compare the 2.29 ms PyTorch proxy with either runtime path as if they
were the same measurement.
