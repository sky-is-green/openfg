# GPU support

openfg is a Vulkan layer plus a Vulkan compute backend. The GPU support
question is therefore mostly a Vulkan feature question.

## Quick check

Build and run the probe on the target machine:

```sh
cmake --build build -j"$(nproc)"
./build/openfg-gpu-probe
```

It prints the device properties, the extensions and features the backend needs,
the interpolator's storage formats, and then **actually creates a 64x64 backend
context** for both modes:

```text
runtime same  : yes
runtime cross : yes
runtime hdr   : yes
runtime hdr x : yes
```

`--gpu` accepts the same forms as `fg-lab` and the layer config: a PCI address,
a device name, or `vendor:device`.

## Requirements

Same-GPU mode needs:

- Vulkan 1.2 or newer, and a compute queue.
- Timeline semaphores.
- `VK_KHR_synchronization2` (core in Vulkan 1.3).
- `VK_KHR_external_memory_fd` and `VK_KHR_external_semaphore_fd` with
  `OPAQUE_FD` import/export.
- `VK_FORMAT_R8_UNORM` and `VK_FORMAT_R16G16_SFLOAT` storage images.
- A storage/sampled/transfer-capable `VK_FORMAT_R8G8B8A8_UNORM`.
- For 10-bit/HDR: a storage/sampled/transfer-capable
  `VK_FORMAT_R16G16B16A16_SFLOAT`, plus external-memory export/import of it.

Cross-GPU mode additionally needs:

- `VK_EXT_external_memory_dma_buf`.
- Image export and import with `DMA_BUF` handles.
- The same timeline-semaphore protocol across both devices.

Pull transport (`OPENFG_CROSS_PULL=1`) allocates the shared DMA-BUF images on
the application/display device, so the application device also needs
`VK_KHR_external_memory_fd` export support (`vkGetMemoryFdKHR`) and
`VK_EXT_external_memory_dma_buf`; the generator device imports them. Both
devices need the same vendor/driver for the OpaqueFd timeline handoff.

The probe's format-query lines are advisory. Some RADV versions do not
advertise linear DMA-BUF images through
`vkGetPhysicalDeviceImageFormatProperties2` even though the exact
create/export path the backend uses works. The runtime line is authoritative.

## Status by GPU

| GPU | Same GPU | Cross GPU | Notes |
|---|---|---|---|
| AMD RDNA3 (RX 7000, RADV) | **tested** | **tested** | Push and pull transports validated on two RX 7900 XT cards, Mesa 26.3.3, kernel 7.4.0. |
| AMD RDNA2 (RX 6000, RADV) | expected | expected | Meets the same Vulkan requirements; run the probe. |
| AMD RDNA1 / Vega (RADV) | likely | likely | Older RADV; verify storage formats and DMA-BUF with the probe. |
| AMD Polaris / GCN | possible | unlikely | Vulkan 1.1/1.2 support varies; timeline and external memory features are the usual blockers. |
| NVIDIA Turing / Ampere / Ada (proprietary) | expected | expected for two NVIDIA cards | Same-GPU OpaqueFd and DMA-BUF are supported by the Linux driver; cross-GPU is untested. |
| NVIDIA + AMD mixed | expected | **unsupported** | DMA-BUF images can be shared, but timeline semaphores exported as `OPAQUE_FD` are driver-private. The current sync protocol cannot cross vendors. |
| Intel Arc / Gen12+ (ANV) | expected | expected for two Intel cards | Verify DMA-BUF and storage formats with the probe. |
| Mixed Intel/AMD or Intel/NVIDIA | expected | **unsupported** | Same cross-vendor semaphore limitation. |

“Expected” means the API requirements are present in the vendor driver but we
have not run it here. “Unsupported” means the current design has a hard
technical blocker, not just an untested path.

The default `generator = "ffx"` backend additionally needs compute subgroups
with basic, arithmetic and quad operations, plus storage images for R8_UINT,
R16G16_SINT and R32_UINT atomics. `openfg-gpu-probe` prints the `ffx` line; the
layer logs the reason and falls back to `flow` when the device does not meet
those requirements.

## Why mixed-vendor cross-GPU does not work

Cross-GPU currently exports the backend's timeline semaphore as
`VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT` and imports it into the
application's device. Opaque FD handles are meaningful to the driver that
created them; on Linux they are not a portable cross-vendor semaphore ABI.

`SYNC_FD` is the portable Linux fence handle, but it is a one-shot binary fence,
not a timeline semaphore. Supporting mixed vendors would need a different
synchronization design — for example a `sync_file`/DRM-syncobj protocol with
binary semaphores and an explicit per-frame handoff — rather than the current
timeline-based path.

Same-GPU mode uses OpaqueFd too, but both devices are created by the same
driver, so that path is fine.

## Cross-GPU transports and measurements

`cross_gpu = true` has two transports. **Push** is the default: the backend
allocates the DMA-BUF source/destination images on the generator GPU and the
application GPU copies the swapchain image into them (and each generated frame
back out) on the application's queue. **Pull** is opt-in with
`OPENFG_CROSS_PULL=1`: the layer allocates the shared DMA-BUF images in the
application GPU's VRAM and exports them, while the generator imports them and
performs the DMA-BUF copies to/from its own local images on its queue around
interpolation. The display GPU then only does fast local VRAM copies.

`fg-cross-lab` measures both transports and the same-GPU baseline without a
swapchain. `--transport push|pull` selects the transport; `--mode full|transport`
runs generation or only the copies; `--tiling linear|modifier`,
`--memory device|system|cached`, `--copy blit|copy`, `--force-cross`,
`--format rgba8|rgba16f`, `--generator`, `--performance` and `--multiplier`
cover the setup matrix. It also prints GPU timestamps for the source and
destination copies and can write the last generated frame.

Measured on two Radeon RX 7900 XT cards (RADV/Mesa 26.3.3, kernel 7.4.0,
PCIe 4.0 x16 per card with large BAR and `pcie_p2p=Y`; display on
`0000:03:00.0`, generator on `0000:07:00.0`, 165 Hz display). GPU0 copies are
`source + (multiplier-1) * destination` per real frame; cycle is the time per
real pair including generation, transport and cross-device semaphore
handoff (30 frames after 5 warmup, `fg-cross-lab`):

| case | GPU0 copies push → pull (ms) | cycle same / push / pull (ms) |
|---|---|---|
| 720p RGBA8 2x ffx perf | 0.558 → 0.042 | 0.38 / 1.26 / 1.17 |
| 720p RGBA8 4x ffx perf | 1.133 → 0.090 | 0.48 / 1.86 / 2.30 |
| 1440p RGBA8 2x ffx perf | 2.378 → 0.151 | 0.92 / 3.50 / 3.62 |
| 1440p RGBA8 2x flow quality | 2.381 → 0.152 | 2.49 / 5.46 / 4.83 |
| 1440p RGBA8 4x flow quality | 4.622 → 0.366 | 2.73 / 7.77 / 8.17 |
| 1440p RGBA16F 2x ffx perf | 4.455 → 0.351 | 0.97 / 5.63 / 6.25 |
| 1440p RGBA16F 4x ffx perf | 8.884 → 0.722 | 1.49 / 10.03 / 11.96 |

Push adds 0.56–8.88 ms of copy work per real frame to the display GPU's queue;
pull cuts that to 0.04–0.72 ms of local copies and moves the PCIe copies plus
generation to the second card. Pull's pair cycle is 1.17–11.96 ms on the
second RX 7900 XT, enough for 165 Hz at 2x and 4x (for 1440p RGBA16F 4x,
11.96 ms/pair is about 84 pairs/s, versus 41 pairs/s needed at 165 Hz). The
trade is higher total cross-GPU cycle latency, so pull helps a GPU-bound
display card but does not lower absolute latency.

Other setup measurements at 1440p RGBA8 2x FFX performance:

- **Generator allocation:** `--memory system` or `cached` puts the exported
  images in the system/GTT heap; the generator then reads and writes them over
  PCIe during shaders, raising the full cycle from 3.50 to 9.21 ms. Keep the
  generator's images device-local. On the peer device, imported linear
  DMA-BUF images report memory type 2 (host/system) in both transports;
  measured copy bandwidth is about 12–13 GB/s each direction (14.7 MB frame
  copy in 1.12–1.26 ms).
- **Tiling:** exporting a single-plane DRM format modifier
  (`0x200000028a01f04` on RADV, `--tiling modifier`) cuts push transport-only
  time from 2.45 to 2.14 ms (source 1.26 → 0.97 ms, destination 1.11 →
  1.05 ms), but the generator gap grows and the full push cycle stays about
  3.50 ms. Linear stays the default.
- **Copy method:** `vkCmdCopyImage` and `vkCmdBlitImage` are effectively
  identical for cross-GPU copies (2.45 ms transport-only).
- **Role swap:** placing the generator on the display card and vice versa is
  symmetric within noise (push 3.38 vs 3.50 ms; pull 3.50 vs 3.62 ms).

The layer was checked with a throttled virtual source (`vkcube`): pull logged
`cross-GPU (pull)` and presented 60 → 120 fps at 720p and 1440p 2x and
30 → 120 fps at 1440p 4x (10-bit RGBA16F path, 75% generated) with no layer
errors. `fg-cross-lab` pull output is byte-identical to push and same-GPU
output; CTest `cross_lab_pull` checks this on one device with
`--force-cross`.

Local test command:

```sh
./build/fg-cross-lab --local-gpu 0000:03:00.0 --gen-gpu 0000:07:00.0 \
  -w 2560 -h 1440 --format rgba8 --multiplier 2 \
  --generator ffx --performance --transport pull

OPENFG_CROSS_GPU=1 OPENFG_GPU=0000:07:00.0 OPENFG_CROSS_PULL=1 your-game
```

**iGPU note.** This test machine has only the two discrete RX 7900 XT cards
(the Ryzen integrated GPU is not exposed), so an iGPU could not be measured.
Pull should work with an AMD iGPU + AMD dGPU on the same driver (it is the
same DMA-BUF/OpaqueFd-timeline protocol), and `fg-cross-lab` can measure any
pair of devices by PCI address. Mixed Intel + AMD cross-GPU still fails the
OpaqueFd timeline requirement, and an iGPU must have enough compute and PCIe
bandwidth to keep up with the chosen resolution, multiplier and performance
mode. Use `--memory system`/`--tiling modifier`/role-swap runs on that
hardware before enabling pull in a game.

## Memory and performance notes

- The probe creates tiny images. Cross-GPU needs free VRAM for the source and
  destination images (three destination layers for 4x). If the target GPU is
  already full, allocations may fall back to GTT/system memory and the
  backend becomes much slower. Check `mem_info_vram_used` on the target card.
- The default push transport remains slower than same-GPU in games: it was
  119 vs 134 measured fps in Helldivers 2. Pull is the opt-in alternative
  that removes the cross-bus copy work from the render/display GPU; it still
  needs live-game validation before becoming a default.
- The layer only sees Vulkan applications. See [VIDEO.md](VIDEO.md) for the
  video-player implications.

## What to send if a GPU fails

Please include:

```sh
./build/openfg-gpu-probe --gpu <your-gpu>
vulkaninfo --summary
```

and the layer's startup lines (`OPENFG_DEBUG=1`). The probe goes through the
same `openfg::Instance` / `openfg::Context` / `exportFds` path as the layer, so
a runtime failure there is the useful error to report.
