# Roadmap

This is the working checklist for OpenFG. Checked items are implemented and tested where noted; unchecked items remain open. Hardware validation and research items are tracked separately below.

Near term (layer and control panel):

- [x] Per-game profiles: process-named full configs, GUI save dialog.
- [x] Status tray: atomic layer status JSON, generating/idle/stale icon and
      autostart.
- [x] Live runtime control, translucent OSD, tray overlay/pause actions and
      user-assignable GlobalShortcuts portal hotkeys.
- [x] Click-to-window live attach, automatic saved-games list and right-click
      per-game/video profile setup; activation gate on/off toggle.
- [x] Removed the manual `[processes]` application filter; auto-start is now
      driven by saved games, detected video players and profiles.
- [x] Automatic video-player detection, video profile defaults and per-game
      video mode; non-Vulkan windows are rejected with a clear message.
- [x] Customizable in-game overlay bar: position, margin, opacity, scale,
      built-in fonts, detail level and selectable items with live apply;
      stable idle/restart rendering.
- [x] Single-instance control panel with OSD child/command routing and clean
      OSD close/reopen lifecycle.
- [x] Overlay hardening: graphics-queue fallback and automated layout,
      theme parsing and rendering tests.
- [x] Vulkan validation-layer smoke pass. `layer_headless_srgb` and
      `layer_headless_unorm` run animated `VK_EXT_headless_surface` swapchains
      with Khronos validation below the layer and fail on validation errors.
      Layer-created command buffers and queues are stamped through the loader
      callback, imported images start in `UNDEFINED` layout, and generated
      present semaphores are indexed by the generated swapchain image.
- [x] CLI runtime parity: attach/detach and overlay layout/theme commands in
      `openfg-cli control`.
- [x] Profile templates, overlay layout/theme fields in the profile editor
      and shareable profile export/import (`.openfg-profile.json`).
- [x] Local diagnostics/support bundle with file preview, optional
      config/log/benchmark inclusion, redaction options and SHA-256 manifest.
- [x] Optional read-only Steam/Proton library scan for saved-game process
      discovery with confirmation-only adds and anti-cheat warnings.
- [ ] Saved-game/profile polish: migrate legacy include-list entries (or
      offer automatic profile creation).
- [x] Overlay extras: single-line compact bar/preset, user-made theme files,
      frametime graph and p50/p95/p99/jitter/ratio/1%/0.1% low telemetry
      items; dynamic visual preview in the control panel and profile editor.
- [ ] More overlay extras: custom TTF fonts, item ordering/per-item detail
      and optional GPU/CPU metrics.
- [x] Benchmark/telemetry mode: live p50/p95/p99, 1%/0.1% lows, jitter,
      overhead, per-mode buckets, CSV/JSON export and partial checkpoints.
- [x] Fractional adaptive pacing: auto display-refresh fill target, clamped
      fractional fill, fill-aware gate with hysteresis, bounded deferred
      credit and a Refresh fill preset.
- [x] Hidden extra images for sRGB swapchains keep `vkGetSwapchainImagesKHR`
      at the application-visible count and route hidden acquire indices into
      the layer's spare-image pool, avoiding Path of Exile 2's
      swapchain-count crash while keeping steady generated frames.
- [x] Read-only DRM VRR capability/enabled detection in status, benchmark
      metadata and UI; fixed-refresh cadence hint is suppressed under VRR.
- [x] Opt-in present-mode experiment (`present_mode = "mailbox"` rewrites
      FIFO/FIFO_RELAXED/IMMEDIATE to MAILBOX when supported; headless-tested).
      Throttled local vkcube at 60 fps 4x (240 > 165 serial fps): keep/FIFO
      presented 165.8 fps (64% generated) vs mailbox 240.5 fps (75%); live
      game cadence comparison still pending.
- [x] Present-timing backend prototype: transparently prefers
      `VK_EXT_present_timing` + `VK_KHR_present_id2`/`calibrated_timestamps`,
      falls back to `VK_KHR_present_wait2` and legacy `present_wait`, logs
      refresh/VRR and per-stage samples, and adds `OPENFG_PRESENT_API` A/B.
      Local vkcube timing/wait2/legacy p50 ~42 ms; GravityMark XWayland exposes
      only queue-end/request-dequeued stages (RADV request-dequeued timestamp
      rejected) and wait2 matches legacy 16.66 ms. Headless validation covers
      both timing and wait2 paths.
- [x] Opt-in minimum-source-fps floor and fence-driven latency governor
      experiment (unit and headless tested; local virtual-source floor/gate
      checks pass; late-fence governor tuning pending slower GPU/workload).
- [x] Opt-in FSR3-style inpainting experiment (`OPENFG_INPAINT=1`): synthetic
      occlusion gains and headless validation pass; live Spyro at 60 fps is
      stable with no obvious artifacts, but the visible benefit is subtle, so
      it remains off by default and needs occlusion-heavy game comparisons.
- [x] Opt-in multi-hypothesis flow selection experiment
      (`OPENFG_FLOW_MULTIHYP=1`): +0.13 dB on doubled-motion pan, +0.14-0.16 dB
      on pan/ghost, ~+0.07 ms; local GravityMark triples show a consistent
      ~10-11% reduction in edge-ghost excess at 2x/3x and 720p/1440p for
      ~+0.25 ms at 1440p; headless-validated for `flow` and `ffx`, off by
      default pending live camera-pan A/B.
- [x] GravityMark residual-ghost sweep: repeated full-res LK, solver
      iteration/radius/smooth sweeps, fixed-point flow lookup, blend/confidence
      thresholds, full-res median/smooth passes and inpaint tuning gave no
      further ghosting win over multi-hyp. Inpainting + multi-hyp lowers ghost
      excess further at a PSNR/scratch cost; larger candidate sets add little
      for more cost; remains opt-in.
- [x] Opt-in wide-motion flow search (`OPENFG_FLOW_WIDE=1`): wider 2-stage
      block match, ±512 px flow clamp and out-of-bounds source selection;
      160 px synthetic pan improves 17.55 → 23.19 dB and standard pan 28.65 →
      28.92 dB at ~+0.10 ms. Headless-validated (quality + performance); live
      Spyro at 30 fps looked slightly worse with wide than without, and
      GravityMark camera motion showed no gain, so it stays off by default.
- [x] Static-UI mask false-positive fix: added gradient consistency (and flow
      mode decoupling from reverse flow via a storage binding). On local
      GravityMark triples this cuts the mask from 14.7% to ~1.2% of the frame
      and recovers 29.20 → 30.28 dB at 720p (1440p now matches unmasked within
      0.01 dB), while `hud_bench`/`hud_alpha_bench` still pass (95.6%/94.7% at
      720p, 91.3% at 1440p).
- [x] Low-fps multiplier experiment on Spyro at 30 fps: FFX 3x ghosts on camera
      pans (paced and unpaced, half/full-res); full-res `flow` 3x improves it
      substantially but leaves residual pan ghosting; inpainting/occlusion
      modes add little; 2x flow is much cleaner, showing the 30 fps source pair
      itself is the limit. 3x/4x at 30 fps remains experimental.
- [x] Opt-in FFX search experiments: static-block early-out (`16` is lossless
      on synthetic scenes, `128` is too aggressive) and packed int16 SAD
      (`OPENFG_SAD_INT16=1`, no PSNR change, ~20% faster at 720p synthetic).
      On local GravityMark triples both are lossless and quality-mode FFX is
      19% faster (0.505 → 0.407 ms), performance mode 0.303 → 0.271 ms.
      Defaults remain off pending real-game A/B and broader hardware checks.
- [ ] Auto-tune the gate and multiplier from display refresh and frame time.
- [x] Opt-in worker-thread half-frame paced presentation prototype
      (`OPENFG_PACED_PRESENT=1`): 2x defers the real-frame present by half a
      source-frame share; 3x/4x hand the generated+real present sequence to
      the worker with one share between each present. Carries common
      DXVK/Proton present chains, drains on app acquire, and passes headless
      Khronos validation for 2x/3x/4x. Live Spyro at 60 fps with MAILBOX
      reported visibly smoother motion including fast camera movement. A local
      throttled-vkcube trace confirms unpaced MAILBOX bursts all frames per
      source frame (0.01–0.09 ms) while paced spreads 30 fps 2x/3x/4x to
      16.7/11.2/8.4 ms gaps (and 60 fps 2x/4x to 8.4/4.2 ms) at equal app and
      presented rates. Default remains inline pending an isolated live
      MAILBOX-only A/B, longer sessions and VRR/teardown validation.
- [x] Opt-in cross-GPU pull transport (`OPENFG_CROSS_PULL=1`): the layer
      allocates the shared DMA-BUF images on the application GPU and the
      generator imports them, copies to/from its local images on its own
      queue, and signals the timeline after each copy-out. Local `fg-cross-lab`
      measurements on two RX 7900 XT cards cut application-GPU copy work from
      2.38 to 0.15 ms per real frame at 1440p RGBA8 2x (8.88 to 0.72 ms at
      1440p RGBA16F 4x), with second-card pair cycles of 1.17–11.96 ms across
      720p/1440p, 2x/4x and flow/FFX; pull output is byte-identical to push
      and validated in throttled `vkcube` at 60→120 fps (2x) and 30→120 fps
      (4x, 10-bit path). Setup sweep: generator system-memory allocation
      regresses the full cycle 3.50→9.21 ms; DRM-modifier shared images cut
      push transport 2.45→2.14 ms but not the full cycle; copy vs blit and
      GPU role swap are neutral. On the enabled Radeon 610M iGPU (Ryzen 7
      7800X3D), FFX performance is viable at 720p/1080p as generator
      (dGPU→iGPU pull 4.53/9.86 ms per real pair at 2x; 1080p pull output
      byte-identical; flow is much slower), and offloading generation from an
      iGPU application to a dGPU cuts 720p 2x from 3.97 to 1.26/1.64 ms
      push/pull. Layer init/present checked in both iGPU directions. Default
      remains push pending real-game A/B; mixed-vendor sync still needs a
      sync_file handshake.
- [ ] Reduce start/stop churn and improve frame pacing further; asynchronous
      GPU-work offload and broader live pacing measurements remain open.
- [ ] HDR and automatic VRR-aware pacing policies.
- [ ] Compatibility profiles: community-tested per-game recommendations.

Packaging and QA:

- [x] Add `scripts/uninstall-local.sh` (preserves user data by default,
      `--purge` removes config/state/runtime data).
- [ ] Validate on NVIDIA, Intel and RDNA1/RDNA2; HDR/10-bit swapchains,
      multi-monitor, Wayland/X11 and separate present queue families.
- [x] `openfg-cli doctor` installation/config/layer/profile/status check and
      `0.2.0` version bump.
- [x] Local installer stages files and atomically replaces the installed
      library, so reinstall/running Vulkan apps cannot be crashed by an
      in-place overwrite of the mapped `libopenfg-layer.so`.
- [ ] Publish AUR and Flatpak packages; verify `packaging/PKGBUILD` in a clean
      chroot/container.

Companion scaler:

- [x] PipeWire ScreenCast capture (window/monitor), DMA-BUF import,
      shared-memory fallback, restore-token persistence.
- [x] FSR1 EASU/RCAS and SDL3 windowed/fullscreen presentation.
- [x] Headless capture/present, RGBA dump and GPU pass timestamps.
- [x] Click-through, non-focusable Wayland and X11 overlay, plus fullscreen
      `--monitor` selection (X11 and Wayland).
- [x] Native `--filter passthrough` reference.
- [x] Real-game window validation and focus/keyboard/click-through check
      (user-verified on Spyro/KWin Wayland; 164.8 fps over 197 s); broader
      capture-overhead comparisons remain.
- [x] Gamescope-style nested-compositor backend prototype (parked,
      developer-only, not installed by default): Gamescope 3.17.4 patch
      (`tools/scaler-gamescope/gamescope-3.17.4-openfg.patch`) and
      `libopenfg_gamescope_upscaler.so` adding `--filter openfg` with the
      OpenFG hybrid upscaler, EASU/RCAS baselines (any output ratio),
      full-frame `.ofg` v1 neural upscaling, external `plugin:<id>` support
      over the CPU RGBA8 bridge, tuning options, dedicated queue, preemptive
      upscaling, deferred cross-frame hybrid gate selection, an output-image
      ring, screenshot/PipeWire stream integration and explicit Control/CLI
      Backend selection (`auto` uses the standalone overlay). The
      stock-Gamescope Vulkan-layer spatial upscaler was assessed in
      `docs/SCALER.md` and is not a drop-in solution today; asynchronous plugin
      scheduling and an upstreamable generic Gamescope hook remain follow-up
      work.
- [x] Pipelined DMA-BUF capture with explicit `SPA_DATA_SyncObj` timeline
      acquire/release synchronization (with fallback).
- [ ] Configurable aspect policy and further integer-scale polish.
- [ ] HDR and VRR in the capture/present path.
- [x] ~~Neural spatial v0 runtime: zero-copy Vulkan backend, optional ncnn
  validation path.~~
- [x] Vulkan 31-feature tile-gate pass, cached and optimized to 0.67-0.72 ms GPU
  at 720p/60 tiles; validated against the fixed vector and the 60-tile C++
  reference.
- [x] Runtime hybrid: legacy 31-feature gate path plus current fine-grid
  v7 x2/x3/x4 residual hybrid (16px tiles, DCT detail attention, motion/heavy-pan
  scheduling, optional flicker deadzone, `--detail-gain`/`--neural-sharpen`
  tuning and EASU bit-exact fallbacks); validated on live Spyro and
  GravityMark sequences.
- [x] FP16 packed-weight, 2x1-pixel register-tiled direct-convolution kernel
  for the tiled hybrid (GravityMark x2/x3/x4 GPU p50 2.74/1.23/1.29 ms;
  FP32 fallback 4.40/1.89/1.92 ms), with further kernels (progressive halo,
  Winograd/cooperative matrix) and a model plugin API (external upscaler and
  frame-generator plugin ABIs now available; see [PLUGINS.md](PLUGINS.md))
  remaining iterations.
- [ ] Real-capture v1 model and broader game evaluation.
- [ ] Measure capture-to-present latency against native and Lossless Scaling.
- [ ] Capture/display path for non-Vulkan video players such as VLC 3, or a
      player-plugin integration with PTS-aware cadence.

Research:

> The neural frame-generation/training lane is parked for now; these items
> remain listed for later rather than active near-term work.

- [ ] Neural frame generation: small flow/interpolation model vs FFX flow.
- [ ] Capture-based temporal approximation: recurrent upscaler with estimated
      flow and history, without engine motion vectors or depth.
- [ ] Training pipeline: local high-fps captures, held-out-game evaluation and
      synthetic data.
- [ ] Compare upscale -> frame-gen against frame-gen -> upscale for quality and
      latency.
- [ ] Publish models, training code and evaluation scripts on Hugging Face.

Benchmarks:

- [x] Offline `scaler-lab` v0: synthetic/real pairs, nearest/bilinear/bicubic/
      Lanczos, PSNR/SSIM and CSV reports.
- [x] FSR1 EASU/RCAS baseline in `scaler-gpu` (Vulkan; ~0.14 ms EASU,
      ~1.4 ms EASU+RCAS at 1440p).
- [x] EASU/RCAS backends in `scaler-lab` via `--backend` and `--scaler-gpu`.
- [x] `openfg-scaler` capture-to-present and per-pass GPU timestamps.
- [x] Neural backend in `scaler-lab`; public synthetic 2x candidate packaging
  and portable gate under `openfg-models/`.
- [ ] Real-game neural quality evaluation of the public synthetic candidate.
- [ ] LPIPS/DISTS/VMAF, temporal metrics and HUD-region crops.
- [ ] Real-game window capture matrix and capture-overhead study.

Needs engine integration:

- [ ] True temporal upscaler with motion vectors, depth, jitter and masks.

A layer cannot reliably obtain motion vectors and depth from VKD3D without
game cooperation. Heuristic buffer detection or injection is fragile and can
trip anti-cheat, so the engine-data path is parked until a game or engine
partner wants the integration. The capture-based approximation is a separate
research item with a lower ceiling.
