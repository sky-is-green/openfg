# Benchmark/telemetry mode

Benchmark mode records live frame-generation telemetry while the OpenFG layer
is active, without enabling the debug log. It streams one row per real
application frame to CSV and writes a JSON summary with per-mode buckets. The
built-in overlay/OSD and `status.json` expose a rolling window for live
monitoring.

It is independent of the generator: it records generating, paused, idle and
`generator = "off"` passthrough segments, so you can compare layer-on and
layer-off runs in one place.

## Enable

Configuration (`[openfg]`):

```toml
benchmark = true
# Optional path/prefix. Empty = automatic timestamped files under
# $XDG_STATE_HOME/openfg/benchmark/.
benchmark_path = ""
```

Environment overrides for one run:

```sh
OPENFG_BENCHMARK=1 OPENFG_BENCHMARK_PATH=/tmp/openfg-bench/run vkmark ...
```

Live toggles (no game restart):

- the **Benchmark** checkbox in the OSD,
- **Start/Stop live benchmark** in the control panel's *Benchmarking and logs*
  section,
- `openfg-cli control benchmark on|off` or `openfg-cli control
  toggle-benchmark`.

Benchmark files are written only while the layer is active (a saved game,
video player, profile, `OPENFG_ENABLE=1` or live attach). A live benchmark
stop, detach or final device teardown closes the CSV and writes the complete
JSON summary. Swapchain recreation and live setting changes (multiplier,
pause/resume, overlay layout) keep the same recording run.

With an empty `benchmark_path`, files are
`$XDG_STATE_HOME/openfg/benchmark/benchmark-<pid>-<epoch>.csv` and `.json`.
A non-empty value is a prefix (`run` -> `run.csv` + `run.json`); a `.csv` or
`.json` suffix selects the pair explicitly. An explicit path is replaced when
a new run starts.

Optional present latency: enable `present_timing = true` for the run. It adds
`VK_KHR_present_id`/`present_wait` and can change compositor pacing, so keep
it off for normal play and use identical settings when comparing rows. The
benchmark records the completed present-latency samples it observes.

## Outputs

### CSV

One row per real frame after the first time-base frame:

```text
elapsed_ms,app_frame_ms,out_frame_ms,generated,overhead_ms,source_ms,generate_ms,copy_ms,present_ms,last_present_latency_ms,generating,multiplier,fill_fps,mode
```

- `app_frame_ms`: interval between successive real application presents.
- `out_frame_ms`: derived effective output interval,
  `app_frame_ms / (1 + generated)`. It is not a measured display cadence.
- `generated`: inserted frames presented for that real frame.
- `overhead_ms`: wall time spent inside the layer present call for that real
  frame.
- `source_ms`/`generate_ms`/`copy_ms`/`present_ms`: generation-path breakdown;
  blank when the frame took the idle/passthrough path.
- `last_present_latency_ms`: latest completed present-latency sample, blank
  until available (requires `present_timing`).
- `generating`: `1`/`0`; `mode` is `idle` or `generating Nx` (with
  ` fill <fps>` for an explicit fill target or ` fill auto` when
  `fill_fps = -1` targets the detected display refresh).

### JSON summary

The final JSON (`"complete": true`) contains session metadata (`pid`,
`process`, display/refresh, `vrr_capable`/`vrr_enabled`, swapchain size,
generator, mode flags), total
frame/generated/presented counts, `overall` statistics and `modes` buckets
keyed by mode label (`idle`, `generating 2x`, etc.). Each statistics object
contains:

- `app_fps`, `presented_fps`, `generated_pct`, `duration_s`
- `frame_ms`: `min`, `mean`, `p50`, `p95`, `p99`, `p999`, `max` of real
  application frame intervals
- `out_frame_ms`: derived effective output interval `p50`/`p95`/`p99`
- `jitter_ms`: mean absolute difference between consecutive frame intervals
- `low_1pct_fps` / `low_0p1pct_fps`: average of the slowest 1% / 0.1% real
  frames converted to fps (the standard “1% low”/“0.1% low” definition)
- `generated_per_frame`: `mean`, `min`, `max`
- `overhead_ms`: `mean`, `p50`, `p95`, `p99`
- `present_latency_ms`: `samples`, `p50`, `p95`, `p99`
- `path_ms`: `samples`, means and generate p50/p95

While recording, a partial checkpoint is written every 5 seconds and the CSV
is flushed. Checkpoints have `"complete": false`, `"checkpoint": true` and a
`rolling` statistics object covering the last 600 samples, so a crash still
leaves a valid summary alongside the raw CSV.

## Live metrics

While recording, `status.json` includes `benchmark` plus rolling values:

- `benchmark_p50_ms`, `benchmark_p95_ms`, `benchmark_p99_ms`
- `benchmark_low1_fps`, `benchmark_low01_fps`, `benchmark_jitter_ms`
- `benchmark_overhead_ms` (mean), `benchmark_overhead_p95_ms`
- `benchmark_app_fps`, `benchmark_presented_fps`
- `benchmark_csv`, `benchmark_json`, `benchmark_samples`

The OSD shows p50/p95 and the 1% low while recording; the control panel
shows the live p50/p95 beside the attached game.

## Example

```sh
# Reproducible baseline: layer active, no generation.
cat >/tmp/openfg-bench.toml <<'EOF'
[openfg]
enabled = true
generator = "off"
benchmark = true
benchmark_path = "/tmp/openfg-bench/passthrough"
EOF
OPENFG_CONFIG=/tmp/openfg-bench.toml vkmark -b cube:duration=8 \
  -s 2560x1440 --present-mode immediate

# Same run with FFX 2x.
sed -i 's/generator = "off"/generator = "ffx"/; s/passthrough/ffx2x/' \
  /tmp/openfg-bench.toml
OPENFG_CONFIG=/tmp/openfg-bench.toml vkmark -b cube:duration=8 \
  -s 2560x1440 --present-mode immediate

python3 -c 'import json,sys; d=json.load(open(sys.argv[1]));
print(d["overall"]["app_fps"], d["overall"]["presented_fps"],
      d["overall"]["frame_ms"]["p95"])' /tmp/openfg-bench/ffx2x.json
```

## Caveats

- Benchmark intervals include menus, loading screens and stalls. Use a fixed
  scene, avoid captures with menus, or compare per-mode buckets for the
  in-game segment; mode changes automatically start a new bucket.
- `out_frame_ms` and presented fps are derived from real intervals and
  inserted counts, not measured compositor refresh timing. Use present latency
  and an external display/VRR check when display pacing is the question.
- `overhead_ms` is wall time in the layer's `vkQueuePresentKHR` call; it
  includes any fence wait the layer performs for that frame. The path
  breakdown only covers frames that ran the generation path.
- The CSV/JSON store timing numbers plus process/display/resolution metadata
  only; no pixels, input or game content are captured. Still review files
  before sharing them publicly, like logs.
