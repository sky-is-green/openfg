# SPDX-License-Identifier: MIT
"""Shared helpers for the EASU + neural tile-gate experiments.

The gate predicts where the v1 neural upscaler beats EASU+RCAS on a tile. The
label pipeline streams one low/high pair at a time so it never holds a whole
1440p dataset in memory.
"""

import shutil
import subprocess
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image
from scipy.ndimage import gaussian_filter, laplace, sobel, uniform_filter

import scaler_lab

LUMA = np.array([0.2126, 0.7152, 0.0722], dtype=np.float32)
FEATURE_NAMES = [
    "low_luma_mean", "low_luma_std", "low_luma_p10", "low_luma_p90",
    "low_grad_mean", "low_grad_std", "low_grad_p90", "low_edge_density",
    "low_lap_var", "low_hf_mean", "low_hf_p90",
    "low_local_std_mean", "low_local_std_std",
    "low_color_std_mean", "low_sat_mean", "low_sat_std",
    "low_dark_frac", "low_bright_frac", "low_grad_anisotropy",
    "easu_luma_mean", "easu_luma_std", "easu_grad_mean", "easu_grad_p90",
    "easu_lap_var", "easu_hf_mean", "easu_hf_p90",
    "easu_bicubic_diff_mean", "easu_bicubic_diff_p90",
    "easu_bicubic_diff_std", "easu_bicubic_grad_mean",
    "easu_clip_frac", "easu_grad_ratio", "easu_hf_ratio", "mask_frac",
]


def find_scaler_gpu(explicit=None):
    if explicit:
        path = Path(explicit)
        if path.is_file():
            return path
    repo = Path(__file__).resolve().parents[2]
    candidate = repo / "build" / "scaler-gpu"
    if candidate.is_file():
        return candidate
    found = shutil.which("scaler-gpu")
    return Path(found) if found else None


def run_easu(low, tool, sharpness=4.0, scale=2):
    """Run EASU+RCAS on one RGB float image through the Vulkan harness."""
    height, width = low.shape[:2]
    out_w, out_h = width * scale, height * scale
    rgba = np.rint(np.clip(low, 0.0, 1.0) * 255.0).astype(np.uint8)
    rgba = np.dstack([rgba, np.full((height, width), 255, dtype=np.uint8)])
    with tempfile.TemporaryDirectory(prefix="openfg-gate-") as directory:
        root = Path(directory)
        source = root / "low.rgba"
        target = root / "high.rgba"
        source.write_bytes(rgba.tobytes())
        command = [
            str(tool), "--input", str(source), "--output", str(target),
            "--width", str(width), "--height", str(height),
            "--out-width", str(out_w), "--out-height", str(out_h),
            "--filter", "easu+rcas", "--sharpness", str(sharpness),
            "--iterations", "1",
        ]
        result = subprocess.run(command, capture_output=True, text=True)
        if result.returncode != 0:
            raise SystemExit(
                f"scaler-gpu failed: {result.stdout}{result.stderr}")
        raw = np.frombuffer(target.read_bytes(), dtype=np.uint8)
        raw = raw.reshape(out_h, out_w, 4)
    return raw[..., :3].astype(np.float32) / 255.0


def _cubic_weight(distance, a=-0.5):
    distance = np.abs(distance)
    return np.where(
        distance <= 1.0,
        (a + 2.0) * distance ** 3 - (a + 3.0) * distance ** 2 + 1.0,
        np.where(distance < 2.0,
                 a * distance ** 3 - 5.0 * a * distance ** 2
                 + 8.0 * a * distance - 4.0 * a,
                 0.0)).astype(np.float32)


def bicubic_scale(image, scale=2):
    """Catmull-Rom scale upsample (scale 2/3/4), matching gate-cpp."""
    height, width = image.shape[:2]
    out_h, out_w = height * scale, width * scale
    sy = (np.arange(out_h, dtype=np.float32) + 0.5) / scale - 0.5
    sx = (np.arange(out_w, dtype=np.float32) + 0.5) / scale - 0.5
    y0 = np.floor(sy).astype(np.int32)
    x0 = np.floor(sx).astype(np.int32)
    offsets = np.arange(-1, 3, dtype=np.int32)
    wy = _cubic_weight(sy[:, None] - (y0[:, None] + offsets[None, :]))
    wx = _cubic_weight(sx[:, None] - (x0[:, None] + offsets[None, :]))
    wy /= wy.sum(axis=1, keepdims=True)
    wx /= wx.sum(axis=1, keepdims=True)
    yy = np.clip(y0[:, None] + offsets[None, :], 0, height - 1)
    xx = np.clip(x0[:, None] + offsets[None, :], 0, width - 1)
    output = np.zeros((out_h, out_w, 3), dtype=np.float32)
    for dy in range(4):
        for dx in range(4):
            weight = wy[:, dy, None] * wx[None, :, dx]
            output += weight[..., None] * image[yy[:, dy, None], xx[None, :, dx]]
    return output


def bicubic_2x(image):
    """Catmull-Rom 2x upsample, matching tools/scaler-lab/gate-cpp."""
    return bicubic_scale(image, 2)


def box_downsample(image, scale):
    """Mean over scale x scale blocks (matches runtime EASU downsample)."""
    height, width = image.shape[:2]
    out_h, out_w = height // scale, width // scale
    return image[:out_h * scale, :out_w * scale].reshape(
        out_h, scale, out_w, scale, -1).mean(axis=(1, 3))


def tile_rects(height, width, tile):
    rects = []
    for y in range(0, height, tile):
        for x in range(0, width, tile):
            rects.append((x, y, min(tile, width - x), min(tile, height - y)))
    return rects


def load_mask(path, width, height):
    with Image.open(path) as image:
        mask = image.convert("L")
        if mask.size != (width, height):
            mask = mask.resize((width, height), Image.Resampling.NEAREST)
        return np.asarray(mask, dtype=np.float32) / 255.0


def _pstats(values):
    sample = values[::4, ::4]
    return (
        float(values.mean()), float(values.std()),
        float(np.percentile(sample, 10)), float(np.percentile(sample, 90)),
    )


def frame_maps(low, easu, high, mask=None, scale=2):
    """Precompute full-frame maps once, then tile them cheaply."""
    low_luma = low @ LUMA
    high_luma = high @ LUMA
    easu_luma = easu @ LUMA
    low_gx = sobel(low_luma, axis=1)
    low_gy = sobel(low_luma, axis=0)
    low_grad = np.hypot(low_gx, low_gy)
    low_hf = np.abs(low_luma - gaussian_filter(low_luma, 1.0))
    low_local = uniform_filter(low_luma, 8)
    low_local_var = np.maximum(
        uniform_filter(low_luma * low_luma, 8) - low_local * low_local, 0.0)
    low_color = low.std(axis=2)
    low_max = low.max(axis=2)
    low_sat = np.where(low_max > 1e-4,
                       (low_max - low.min(axis=2)) / (low_max + 1e-4), 0.0)

    bicubic = bicubic_scale(low, scale)
    bicubic_luma = bicubic @ LUMA
    easu_gx = sobel(easu_luma, axis=1)
    easu_gy = sobel(easu_luma, axis=0)
    easu_grad = np.hypot(easu_gx, easu_gy)
    bicubic_grad = np.hypot(
        sobel(bicubic_luma, axis=1), sobel(bicubic_luma, axis=0))
    easu_hf = np.abs(easu_luma - gaussian_filter(easu_luma, 1.5))
    bicubic_hf = np.abs(bicubic_luma - gaussian_filter(bicubic_luma, 1.5))
    diff = np.abs(easu_luma - bicubic_luma)
    diff_grad = np.hypot(sobel(diff, axis=1), sobel(diff, axis=0))
    if mask is None:
        mask = np.zeros((high.shape[0], high.shape[1]), dtype=np.float32)
    return {
        "low_luma": low_luma, "low_grad": low_grad, "low_gx": low_gx,
        "low_gy": low_gy, "low_lap": laplace(low_luma),
        "low_hf": low_hf, "low_local_var": low_local_var,
        "low_color": low_color, "low_sat": low_sat,
        "easu_luma": easu_luma, "easu_grad": easu_grad,
        "easu_lap": laplace(easu_luma), "easu_hf": easu_hf,
        "bicubic_grad": bicubic_grad, "bicubic_hf": bicubic_hf,
        "diff": diff, "diff_grad": diff_grad, "mask": mask,
        "high_luma": high_luma,
    }


def tile_features(maps, x, y, w, h, scale=2):
    """Feature vector for one low-res tile (high-res slice is scale x)."""
    lx, ly = x, y
    hx, hy, hw, hh = x * scale, y * scale, w * scale, h * scale
    low_luma = maps["low_luma"][ly:ly + h, lx:lx + w]
    low_grad = maps["low_grad"][ly:ly + h, lx:lx + w]
    low_gx = maps["low_gx"][ly:ly + h, lx:lx + w]
    low_gy = maps["low_gy"][ly:ly + h, lx:lx + w]
    low_lap = maps["low_lap"][ly:ly + h, lx:lx + w]
    low_hf = maps["low_hf"][ly:ly + h, lx:lx + w]
    low_local = maps["low_local_var"][ly:ly + h, lx:lx + w]
    low_color = maps["low_color"][ly:ly + h, lx:lx + w]
    low_sat = maps["low_sat"][ly:ly + h, lx:lx + w]
    easu_luma = maps["easu_luma"][hy:hy + hh, hx:hx + hw]
    easu_grad = maps["easu_grad"][hy:hy + hh, hx:hx + hw]
    easu_lap = maps["easu_lap"][hy:hy + hh, hx:hx + hw]
    easu_hf = maps["easu_hf"][hy:hy + hh, hx:hx + hw]
    bicubic_grad = maps["bicubic_grad"][hy:hy + hh, hx:hx + hw]
    bicubic_hf = maps["bicubic_hf"][hy:hy + hh, hx:hx + hw]
    diff = maps["diff"][hy:hy + hh, hx:hx + hw]
    diff_grad = maps["diff_grad"][hy:hy + hh, hx:hx + hw]
    mask = maps["mask"][hy:hy + hh, hx:hx + hw]

    low_mean, low_std, low_p10, low_p90 = _pstats(low_luma)
    grad_mean, grad_std, _, grad_p90 = _pstats(low_grad)
    _, _, _, hf_p90 = _pstats(low_hf)
    local_mean, local_std, _, _ = _pstats(low_local)
    color_mean, _, _, _ = _pstats(low_color)
    sat_mean, sat_std, _, _ = _pstats(low_sat)
    easu_mean, easu_std, _, _ = _pstats(easu_luma)
    egrad_mean, _, _, egrad_p90 = _pstats(easu_grad)
    _, _, _, ehf_p90 = _pstats(easu_hf)
    dmean, _, _, dp90 = _pstats(diff)
    diff_std = float(diff.std())
    dgrad_mean, _, _, _ = _pstats(diff_grad)
    bgrad_mean = float(bicubic_grad.mean())
    bhf_mean = float(bicubic_hf.mean())
    return [
        low_mean, low_std, low_p10, low_p90,
        grad_mean, grad_std, grad_p90, float((low_grad > 0.1).mean()),
        float(low_lap.var()), float(low_hf.mean()), hf_p90,
        local_mean, local_std, color_mean, sat_mean, sat_std,
        float((low_luma < 0.1).mean()), float((low_luma > 0.9).mean()),
        float(np.abs(low_gx).mean() / (np.abs(low_gy).mean() + 1e-6)),
        easu_mean, easu_std, egrad_mean, egrad_p90,
        float(easu_lap.var()), float(easu_hf.mean()), ehf_p90,
        dmean, dp90, diff_std, dgrad_mean,
        float((easu_luma <= 0.001).mean() + (easu_luma >= 0.999).mean()),
        egrad_mean / (bgrad_mean + 1e-6),
        float(easu_hf.mean()) / (bhf_mean + 1e-6),
        float(mask.mean()),
    ]


def lpips_patches(model, a_patches, b_patches, batch_size=16):
    """LPIPS for a list of matching HWC float patches."""
    import torch

    device = next(model.parameters()).device
    output = np.zeros(len(a_patches), dtype=np.float32)
    groups = {}
    for index, (a, b) in enumerate(zip(a_patches, b_patches)):
        groups.setdefault(a.shape, []).append(index)
    for shape, indices in groups.items():
        for start in range(0, len(indices), batch_size):
            chunk = indices[start:start + batch_size]
            a = np.stack([a_patches[i] for i in chunk])
            b = np.stack([b_patches[i] for i in chunk])
            a = torch.from_numpy(a).permute(0, 3, 1, 2).to(device)
            b = torch.from_numpy(b).permute(0, 3, 1, 2).to(device)
            with torch.no_grad():
                values = model(a * 2.0 - 1.0, b * 2.0 - 1.0)
            output[chunk] = values.flatten().float().cpu().numpy()
    return output


def score_tiles_cnn(model, low, easu, rects, device, tile=128, scale=2):
    """Score tiles with the tiny CNN gate (low + box-downsampled EASU)."""
    import torch

    patches = []
    for x, y, w, h in rects:
        low_patch = low[y:y + h, x:x + w]
        easu_patch = easu[y * scale:y * scale + h * scale,
                          x * scale:x * scale + w * scale]
        easu_small = easu_patch.reshape(
            h, scale, w, scale, 3).mean(axis=(1, 3))
        pad_h = max(0, tile - low_patch.shape[0])
        pad_w = max(0, tile - low_patch.shape[1])
        low_patch = np.pad(low_patch, ((0, pad_h), (0, pad_w), (0, 0)),
                           mode="edge")
        easu_small = np.pad(easu_small, ((0, pad_h), (0, pad_w), (0, 0)),
                            mode="edge")
        patches.append(np.concatenate([low_patch, easu_small], axis=2))
    tensor = torch.from_numpy(np.stack(patches))
    tensor = tensor.permute(0, 3, 1, 2).float().to(device) / 255.0
    model.eval()
    with torch.no_grad():
        scores = model(tensor).float().cpu().numpy()
    return scores


def load_dists(device_name="auto"):
    """Load piq DISTS with a clamp fix for ROCm L2Pool negative rounding."""
    from piq import DISTS
    import piq.perceptual as perceptual

    pool_globals = perceptual.L2Pool2d.forward.__globals__
    hann_filter = pool_globals["hann_filter"]

    def patched_forward(self, x):
        if self.kernel is None:
            self.kernel = hann_filter(self.kernel_size).repeat(
                (x.size(1), 1, 1, 1)).to(x)
        out = torch.nn.functional.conv2d(
            x ** 2, self.kernel, stride=self.stride, padding=self.padding,
            groups=x.shape[1])
        return (out.clamp_min(0.0) + self.EPS).sqrt()

    import torch
    perceptual.L2Pool2d.forward = patched_forward
    device = scaler_lab.resolve_device(device_name)
    return DISTS().to(device).eval()


def load_lpips(device_name="cuda", net="alex"):
    import lpips
    import torch

    model = lpips.LPIPS(net=net)
    device = scaler_lab.resolve_device(device_name)
    return model.to(device).eval()


def iter_items(manifest, splits, limit_per_split=0, limit_per_scene=0):
    base, data = scaler_lab.load_manifest(Path(manifest))
    selected = [item for item in data["items"]
                if item.get("split", "") in splits]
    if limit_per_scene > 0:
        grouped = {}
        for item in selected:
            key = (item.get("split", ""), item.get("game", ""),
                   item.get("scene", ""))
            grouped.setdefault(key, []).append(item)
        sampled = []
        for key in sorted(grouped):
            items = grouped[key]
            if len(items) <= limit_per_scene:
                sampled.extend(items)
                continue
            step = (len(items) - 1) / (limit_per_scene - 1)
            indexes = sorted({round(index * step)
                              for index in range(limit_per_scene)})
            sampled.extend(items[index] for index in indexes)
        selected = sampled
    if limit_per_split > 0:
        counts = {split: 0 for split in splits}
        limited = []
        for item in selected:
            split = item.get("split", "")
            if counts[split] >= limit_per_split:
                continue
            counts[split] += 1
            limited.append(item)
        selected = limited
    for item in selected:
        yield base, item
