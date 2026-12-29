#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Train an EASU-anchored residual refiner at scale 2, 3 or 4.

The default `residual` architecture takes only the low-resolution frame and
predicts a high-resolution residual added to the EASU baseline; the
`easu_residual` architecture also takes a scale x scale box-downsampled EASU
image (6 channels total). EASU+RCAS high-resolution references must be
precomputed under a directory mirroring the manifest's high paths (default:
`<manifest dir>/easu`).

Training optimizes the deployed composite directly:

    residual = clamp(model(low, easu_low), min=-0.01)
    output = clamp(easu_high + residual, 0, 1)

The model is fully convolutional, so one scale-aware dataset serves 2x/3x/4x
models; the manifest `scale` (or `--scale`) determines cropping, EASU box
downsampling and the PixelShuffle head.
"""

import argparse
import csv
import json
import math
import platform
import random
import time
from collections import OrderedDict
from pathlib import Path

import numpy as np
import torch
from PIL import Image
from torch.utils.data import DataLoader, Dataset

from model import RESIDUAL_MIN, build_configured_model

SUPPORTED_SCALES = (2, 3, 4)


def charbonnier(prediction, target, epsilon=1e-3):
    return torch.sqrt((prediction - target) ** 2 + epsilon ** 2).mean()


def weighted_charbonnier(prediction, target, mask, hud_weight, epsilon=1e-3):
    error = torch.sqrt((prediction - target) ** 2 + epsilon ** 2)
    weight = 1.0 + hud_weight * mask
    return (error * weight).sum() / weight.sum().clamp_min(1.0)


def gradient_loss(prediction, target, epsilon=1e-3):
    pred = prediction.float()
    ref = target.float()
    dx = (pred[..., :, 1:] - pred[..., :, :-1]) - \
        (ref[..., :, 1:] - ref[..., :, :-1])
    dy = (pred[..., 1:, :] - pred[..., :-1, :]) - \
        (ref[..., 1:, :] - ref[..., :-1, :])
    return (torch.sqrt(dx * dx + epsilon * epsilon).mean() +
            torch.sqrt(dy * dy + epsilon * epsilon).mean()) * 0.5


def focal_frequency_loss(prediction, target, alpha=1.0, epsilon=1e-6):
    pred = prediction.float()
    ref = target.float()
    fp = torch.fft.rfft2(pred, norm="ortho")
    fr = torch.fft.rfft2(ref, norm="ortho")
    diff = fp - fr
    magnitude = torch.abs(diff).pow(2)
    weight = magnitude.detach() ** alpha
    weight = weight / (weight.mean(dim=(-2, -1), keepdim=True) + epsilon)
    return (weight * magnitude).mean()


def perceptual_loss(model, prediction, target):
    pred = prediction.float().clamp(0.0, 1.0) * 2.0 - 1.0
    ref = target.float() * 2.0 - 1.0
    return model(pred, ref).mean()


def predict_with_residual(model, low, easu_low, easu_high, arch):
    residual = model(low) if arch == "residual" else model(low, easu_low)
    residual = torch.clamp(residual, min=RESIDUAL_MIN)
    return torch.clamp(easu_high + residual, 0.0, 1.0), residual


def predict(model, low, easu_low, easu_high, arch):
    """Deployed residual composite used for training and evaluation."""
    return predict_with_residual(model, low, easu_low, easu_high, arch)[0]


class ResidualPairs(Dataset):
    """Scale-aware low/high/EASU patch dataset with a small worker cache.

    Images are loaded lazily and cached per worker so the expanded corpus does
    not have to fit in RAM. Dataset indices map `repeat` consecutive samples
    to the same image, which keeps cache hits high for random crops.
    """

    def __init__(self, manifest, easu_root, split, patch=128, augment=True,
                 repeat=1, return_mask=True, scale=None, cache_size=32,
                 per_scene_limit=0, raw_cache=None, include_regex="",
                 exclude_regex=""):
        self.manifest_path = Path(manifest)
        self.base = self.manifest_path.parent
        self.manifest = json.loads(self.manifest_path.read_text())
        self.easu_root = Path(easu_root)
        self.raw_cache = Path(raw_cache) if raw_cache else None
        self.raw = None
        if self.raw_cache is not None:
            meta = json.loads(
                (self.raw_cache / "index.json").read_text())
            manifest_scale = int(self.manifest.get("scale", 2))
            if scale is not None and int(scale) != manifest_scale:
                raise ValueError(
                    f"--scale {scale} does not match manifest scale "
                    f"{manifest_scale}")
            self.scale = int(meta["scale"])
            if self.scale != manifest_scale:
                raise ValueError("raw cache scale does not match manifest")
            self.items = [dict(item) for item in meta["items"]
                          if item.get("split") == split]
            self.raw_indices = [i for i, item in enumerate(meta["items"])
                                if item.get("split") == split]
        else:
            self.items = [it for it in self.manifest["items"]
                          if it.get("split") == split]
            manifest_scale = int(self.manifest.get("scale", 2))
            if scale is not None and int(scale) != manifest_scale:
                raise ValueError(
                    f"--scale {scale} does not match manifest scale "
                    f"{manifest_scale}")
            self.scale = manifest_scale
        if not self.items:
            raise ValueError(f"no items for split {split!r}")
        if self.scale not in SUPPORTED_SCALES:
            raise ValueError(f"unsupported scale {self.scale}")
        if include_regex or exclude_regex:
            import re
            manifest_by_name = {it["name"]: it
                                for it in self.manifest["items"]}
            keep = []
            for pos, item in enumerate(self.items):
                src = manifest_by_name.get(item["name"], {})
                tag = f"{src.get('low_method', '')}|{src.get('degrade', '')}"
                if include_regex and not re.search(include_regex, tag):
                    continue
                if exclude_regex and re.search(exclude_regex, tag):
                    continue
                keep.append(pos)
            if not keep:
                raise ValueError("include/exclude filter removed all items")
            self.items = [self.items[i] for i in keep]
            if self.raw_cache is not None:
                self.raw_indices = [self.raw_indices[i] for i in keep]
        if per_scene_limit > 0:
            grouped = OrderedDict()
            for pos, item in enumerate(self.items):
                key = (item.get("game", ""), item.get("scene", ""))
                grouped.setdefault(key, []).append(pos)
            keep = []
            for key in sorted(grouped):
                positions = grouped[key]
                if len(positions) <= per_scene_limit:
                    keep.extend(positions)
                    continue
                if per_scene_limit == 1:
                    indexes = [len(positions) // 2]
                else:
                    step = (len(positions) - 1) / (per_scene_limit - 1)
                    indexes = sorted({round(i * step)
                                      for i in range(per_scene_limit)})
                keep.extend(positions[i] for i in indexes)
            self.items = [self.items[i] for i in keep]
            if self.raw_cache is not None:
                self.raw_indices = [self.raw_indices[i] for i in keep]
        self.patch = int(patch)
        self.augment = augment
        self.repeat = int(repeat)
        self.return_mask = return_mask
        self.cache_size = max(1, int(cache_size))
        self.cache = OrderedDict()
        self._mms = {}
        self.tiled = False
        self.tile_count = 0
        self.tile_cols = 0
        self.tile_rows = 0
        self.tile_low = 0
        self.tile_high = 0
        if self.raw_cache is not None:
            meta = json.loads(
                (self.raw_cache / "index.json").read_text())
            count = len(meta["items"])
            high_h, high_w = meta["high"]
            low_h, low_w = meta["low"]
            self.tiled = meta.get("layout") == "tiled"
            if self.tiled:
                self.tile_low = int(meta["tile_low"])
                self.tile_high = int(meta["tile_high"])
                self.tile_cols = int(meta["tile_cols"])
                self.tile_rows = int(meta["tile_rows"])
                self.tile_count = int(meta["tiles_per_item"])
                if self.patch != self.tile_low:
                    raise ValueError(
                        f"--patch {self.patch} must equal cached tile size "
                        f"{self.tile_low} for a tiled raw cache")
                total = count * self.tile_count
                files = meta.get("files", {
                    "low": "low_tiles.raw", "high": "high_tiles.raw",
                    "easu": "easu_tiles.raw", "mask": "mask_tiles.raw"})
                self.raw = {
                    "high": np.memmap(
                        self.raw_cache / files["high"], dtype=np.uint8,
                        mode="r",
                        shape=(total, self.tile_high, self.tile_high, 3)),
                    "low": np.memmap(
                        self.raw_cache / files["low"], dtype=np.uint8,
                        mode="r",
                        shape=(total, self.tile_low, self.tile_low, 3)),
                    "easu": np.memmap(
                        self.raw_cache / files["easu"], dtype=np.uint8,
                        mode="r",
                        shape=(total, self.tile_high, self.tile_high, 3)),
                    "mask": np.memmap(
                        self.raw_cache / files["mask"], dtype=np.uint8,
                        mode="r",
                        shape=(total, self.tile_high, self.tile_high)),
                }
            else:
                self.raw = {
                    "high": np.memmap(
                        self.raw_cache / "high.raw", dtype=np.uint8, mode="r",
                        shape=(count, high_h, high_w, 3)),
                    "low": np.memmap(
                        self.raw_cache / "low.raw", dtype=np.uint8, mode="r",
                        shape=(count, low_h, low_w, 3)),
                    "easu": np.memmap(
                        self.raw_cache / "easu.raw", dtype=np.uint8, mode="r",
                        shape=(count, high_h, high_w, 3)),
                    "mask": np.memmap(
                        self.raw_cache / "mask.raw", dtype=np.uint8, mode="r",
                        shape=(count, high_h, high_w)),
                }

    def __len__(self):
        return len(self.items) * self.repeat

    def _load(self, index):
        if index in self.cache:
            value = self.cache.pop(index)
            self.cache[index] = value
            return value
        item = self.items[index]
        with Image.open(self.base / item["low"]) as image:
            low = np.asarray(image.convert("RGB"), dtype=np.uint8)
        with Image.open(self.base / item["high"]) as image:
            high = np.asarray(image.convert("RGB"), dtype=np.uint8)
        with Image.open(self.easu_root / item["high"]) as image:
            easu = np.asarray(image.convert("RGB"), dtype=np.uint8)
        mask = None
        if self.return_mask and item.get("ui_mask"):
            with Image.open(self.base / item["ui_mask"]) as image:
                mask = np.asarray(image.convert("L"), dtype=np.uint8)
        value = (low, high, easu, mask)
        self.cache[index] = value
        if len(self.cache) > self.cache_size:
            self.cache.popitem(last=False)
        return value

    def __getitem__(self, index):
        item_index = index // self.repeat
        item = self.items[item_index]
        scale = self.scale
        if self.raw is not None:
            ci = self.raw_indices[item_index]
            if self.tiled:
                base = ci * self.tile_count
                if self.augment:
                    tile_index = random.randrange(self.tile_count)
                else:
                    tile_index = ((self.tile_rows // 2) * self.tile_cols +
                                  self.tile_cols // 2)
                ti = base + tile_index
                low_u8 = self.raw["low"][ti]
                high_u8 = self.raw["high"][ti]
                easu_u8 = self.raw["easu"][ti]
                mask_u8 = self.raw["mask"][ti]
                p = self.tile_low
                hp = self.tile_high
                if high_u8.shape != (hp, hp, 3) or                         easu_u8.shape != (hp, hp, 3) or                         low_u8.shape != (p, p, 3):
                    raise ValueError(
                        f"{item['name']}: tiled cache shape mismatch")
                low_patch = low_u8.astype(np.float32) / 255.0
                high_patch = high_u8.astype(np.float32) / 255.0
                easu_patch = easu_u8.astype(np.float32) / 255.0
                easu_low = easu_patch.reshape(
                    p, scale, p, scale, 3).mean(axis=(1, 3))
                if self.return_mask and item.get("has_mask", True):
                    mask_patch = mask_u8.astype(np.float32) / 255.0
                else:
                    mask_patch = np.zeros((hp, hp), dtype=np.float32)
            else:
                low_u8 = self.raw["low"][ci]
                high_u8 = self.raw["high"][ci]
                easu_u8 = self.raw["easu"][ci]
                mask_u8 = self.raw["mask"][ci]
                if high_u8.shape[:2] != (low_u8.shape[0] * scale,
                                         low_u8.shape[1] * scale):
                    raise ValueError(
                        f"{item['name']}: high/low shape mismatch for scale "
                        f"{scale}")
                if easu_u8.shape != high_u8.shape:
                    raise ValueError(
                        f"{item['name']}: EASU reference shape mismatch")
                h, w = low_u8.shape[:2]
                p = min(self.patch, w, h)
                if self.augment:
                    x = random.randint(0, w - p)
                    y = random.randint(0, h - p)
                else:
                    x = max(0, (w - p) // 2)
                    y = max(0, (h - p) // 2)
                low_patch = low_u8[y:y + p, x:x + p].astype(
                    np.float32) / 255.0
                hx, hy, hp = x * scale, y * scale, p * scale
                high_patch = high_u8[hy:hy + hp, hx:hx + hp].astype(
                    np.float32) / 255.0
                easu_patch = easu_u8[hy:hy + hp, hx:hx + hp].astype(
                    np.float32) / 255.0
                easu_low = easu_patch.reshape(
                    p, scale, p, scale, 3).mean(axis=(1, 3))
                if self.return_mask and item.get("has_mask", True):
                    mask_patch = mask_u8[hy:hy + hp, hx:hx + hp].astype(
                        np.float32) / 255.0
                else:
                    mask_patch = np.zeros((hp, hp), dtype=np.float32)
        else:
            low_u8, high_u8, easu_u8, mask_u8 = self._load(item_index)
            if high_u8.shape[:2] != (low_u8.shape[0] * scale,
                                     low_u8.shape[1] * scale):
                raise ValueError(
                    f"{item['name']}: high/easu shape does not match "
                    f"low*{scale}")
            if easu_u8.shape != high_u8.shape:
                raise ValueError(
                    f"{item['name']}: EASU reference shape mismatch")
            high = high_u8.astype(np.float32) / 255.0
            low = low_u8.astype(np.float32) / 255.0
            easu_high = easu_u8.astype(np.float32) / 255.0
            h, w = low.shape[:2]
            p = min(self.patch, w, h)
            if self.augment:
                x = random.randint(0, w - p)
                y = random.randint(0, h - p)
            else:
                x = max(0, (w - p) // 2)
                y = max(0, (h - p) // 2)
            low_patch = low[y:y + p, x:x + p]
            hx, hy, hp = x * scale, y * scale, p * scale
            high_patch = high[hy:hy + hp, hx:hx + hp]
            easu_patch = easu_high[hy:hy + hp, hx:hx + hp]
            easu_low = easu_patch.reshape(
                p, scale, p, scale, 3).mean(axis=(1, 3))
            if mask_u8 is not None:
                mask_patch = mask_u8[hy:hy + hp, hx:hx + hp].astype(
                    np.float32) / 255.0
            else:
                mask_patch = np.zeros((hp, hp), dtype=np.float32)
        if self.augment:
            flip_x = random.random() < 0.5
            flip_y = random.random() < 0.5
            transpose = random.random() < 0.5
            if flip_x:
                low_patch = low_patch[:, ::-1]
                high_patch = high_patch[:, ::-1]
                easu_low = easu_low[:, ::-1]
                easu_patch = easu_patch[:, ::-1]
                mask_patch = mask_patch[:, ::-1]
            if flip_y:
                low_patch = low_patch[::-1]
                high_patch = high_patch[::-1]
                easu_low = easu_low[::-1]
                easu_patch = easu_patch[::-1]
                mask_patch = mask_patch[::-1]
            if transpose:
                low_patch = np.transpose(low_patch, (1, 0, 2))
                high_patch = np.transpose(high_patch, (1, 0, 2))
                easu_low = np.transpose(easu_low, (1, 0, 2))
                easu_patch = np.transpose(easu_patch, (1, 0, 2))
                mask_patch = np.transpose(mask_patch, (1, 0))

        def image_tensor(a):
            return torch.from_numpy(
                np.ascontiguousarray(a)).permute(2, 0, 1).float()

        mask_tensor = torch.from_numpy(
            np.ascontiguousarray(mask_patch)).unsqueeze(0).float()
        return (image_tensor(low_patch), image_tensor(easu_low),
                image_tensor(easu_patch), image_tensor(high_patch),
                mask_tensor)


def evaluate(model, loader, device, amp, lpips_model, lpips_weight,
             hud_weight, grad_weight, ffl_weight, arch,
             residual_l1_weight=0.0, residual_l2_weight=0.0):
    model.eval()
    total_loss = 0.0
    total_psnr = 0.0
    total_lpips = 0.0
    count = 0
    with torch.no_grad():
        for low, easu_low, easu_high, high, mask in loader:
            low, easu_low = low.to(device), easu_low.to(device)
            easu_high, high = easu_high.to(device), high.to(device)
            mask = mask.to(device)
            with torch.amp.autocast("cuda", enabled=amp):
                prediction, residual = predict_with_residual(
                    model, low, easu_low, easu_high, arch)
                base = weighted_charbonnier(prediction, high, mask, hud_weight)
            loss = base.float()
            if residual_l1_weight > 0:
                loss = loss + residual_l1_weight * residual.float().abs().mean()
            if residual_l2_weight > 0:
                loss = loss + residual_l2_weight * (
                    residual.float() ** 2).mean()
            lp = perceptual_loss(lpips_model, prediction, high) \
                if lpips_weight > 0 else torch.zeros((), device=device)
            loss = loss + lpips_weight * lp
            if grad_weight > 0:
                loss = loss + grad_weight * gradient_loss(prediction, high)
            if ffl_weight > 0:
                loss = loss + ffl_weight * focal_frequency_loss(
                    prediction, high)
            mse = torch.mean((prediction - high) ** 2)
            p = math.inf if mse <= 0 else (10.0 * torch.log10(
                1.0 / mse)).item()
            total_loss += loss.item() * low.shape[0]
            total_psnr += (100.0 if not math.isfinite(p) else p) * low.shape[0]
            total_lpips += lp.item() * low.shape[0]
            count += low.shape[0]
    return (total_loss / count, total_psnr / count,
            total_lpips / count)


class Ema:
    """Simple exponential moving average of floating model tensors."""

    def __init__(self, model, decay):
        self.decay = float(decay)
        self.step = 0
        self.shadow = {name: value.detach().clone().float()
                       for name, value in model.state_dict().items()}

    @torch.no_grad()
    def update(self, model):
        self.step += 1
        effective = min(self.decay, (1.0 + self.step) / (10.0 + self.step))
        for name, value in model.state_dict().items():
            if not value.is_floating_point():
                continue
            self.shadow[name].mul_(effective).add_(
                value.detach().float(), alpha=1.0 - effective)

    def copy_to(self, model):
        target = model.state_dict()
        for name, value in self.shadow.items():
            if name in target:
                target[name].copy_(value.to(target[name].dtype))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--easu-root", type=Path,
                        help="EASU reference root (default <manifest>/easu)")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--scale", type=int, choices=SUPPORTED_SCALES)
    parser.add_argument("--patch", type=int, default=128)
    parser.add_argument("--batch-size", type=int, default=8)
    parser.add_argument("--epochs", type=int, default=80)
    parser.add_argument("--lr", type=float, default=2e-4)
    parser.add_argument("--channels", type=int, default=48)
    parser.add_argument("--blocks", type=int, default=5)
    parser.add_argument("--workers", type=int, default=4)
    parser.add_argument("--samples-per-image", type=int, default=1)
    parser.add_argument("--val-per-scene", type=int, default=16)
    parser.add_argument("--cache-items", type=int, default=16)
    parser.add_argument("--raw-cache", type=Path,
                        help="Optional raw memmap cache built by "
                             "build_raw_cache.py")
    parser.add_argument("--include-regex", default="",
                        help="Only train on items whose 'method|degrade' "
                             "tag matches this regex")
    parser.add_argument("--exclude-regex", default="",
                        help="Skip items whose 'method|degrade' tag matches "
                             "this regex")
    parser.add_argument("--hud-weight", type=float, default=16.0)
    parser.add_argument("--arch", choices=("residual", "easu_residual"),
                        default="residual")
    parser.add_argument("--lpips-weight", type=float, default=0.10)
    parser.add_argument("--grad-weight", type=float, default=0.5)
    parser.add_argument("--ffl-weight", type=float, default=0.0)
    parser.add_argument("--ema-decay", type=float, default=0.999)
    parser.add_argument("--residual-l1-weight", type=float, default=0.0,
                        help="L1 penalty on the deployed clamped residual")
    parser.add_argument("--residual-l2-weight", type=float, default=0.0,
                        help="L2 penalty on the deployed clamped residual")
    parser.add_argument("--init", type=Path,
                        help="Initialize model weights from a checkpoint")
    parser.add_argument("--seed", type=int, default=1234)
    parser.add_argument("--device", default="cuda")
    parser.add_argument("--max-seconds", type=float, default=0.0,
                        help="Stop after this many seconds (0 = no limit)")
    args = parser.parse_args()

    manifest = json.loads(args.manifest.read_text())
    manifest_scale = int(manifest.get("scale", 2))
    if args.scale is not None and args.scale != manifest_scale:
        raise SystemExit(
            f"--scale {args.scale} does not match manifest scale "
            f"{manifest_scale}")
    scale = manifest_scale
    if scale not in SUPPORTED_SCALES:
        raise SystemExit(f"unsupported manifest scale {scale}")
    easu_root = args.easu_root or (args.manifest.parent / "easu")
    if not easu_root.is_dir():
        raise SystemExit(f"missing EASU reference root {easu_root}")
    random.seed(args.seed)
    np.random.seed(args.seed)
    torch.manual_seed(args.seed)
    if torch.cuda.is_available():
        torch.cuda.manual_seed_all(args.seed)
    device = torch.device(args.device)
    amp = device.type == "cuda"
    train_set = ResidualPairs(
        args.manifest, easu_root, "train", args.patch, True,
        args.samples_per_image, scale=scale,
        cache_size=args.cache_items, raw_cache=args.raw_cache,
        include_regex=args.include_regex,
        exclude_regex=args.exclude_regex)
    val_set = ResidualPairs(
        args.manifest, easu_root, "val", args.patch, False, 1,
        scale=scale, cache_size=args.cache_items,
        per_scene_limit=args.val_per_scene, raw_cache=args.raw_cache)
    print(f"scale {scale}x: {len(train_set.items)} train images "
          f"({len(train_set)} patches/epoch), {len(val_set.items)} val "
          f"images, patch {args.patch}->{args.patch * scale}", flush=True)

    def seed_worker(worker_id):
        worker_seed = args.seed + worker_id
        random.seed(worker_seed)
        np.random.seed(worker_seed)
        torch.manual_seed(worker_seed)

    gen = torch.Generator()
    gen.manual_seed(args.seed)
    train_loader = DataLoader(
        train_set, batch_size=args.batch_size, shuffle=True,
        num_workers=args.workers, pin_memory=True, drop_last=True,
        generator=gen, worker_init_fn=seed_worker)
    val_loader = DataLoader(
        val_set, batch_size=args.batch_size, shuffle=False,
        num_workers=args.workers, pin_memory=True,
        worker_init_fn=seed_worker)
    model_config = {"kind": args.arch, "scale": scale,
                    "channels": args.channels, "blocks": args.blocks}
    model = build_configured_model(model_config).to(device)
    if args.init:
        init_payload = torch.load(
            args.init, map_location="cpu", weights_only=False)
        init_config = init_payload.get("config", {}).get("model")
        if init_config != model_config:
            raise SystemExit(
                f"--init model config {init_config} != {model_config}")
        model.load_state_dict(init_payload["model"])
        print(f"initialized from {args.init}", flush=True)
    lpips_model = None
    if args.lpips_weight > 0:
        import lpips
        lpips_model = lpips.LPIPS(net="alex").to(device).eval()
        for parameter in lpips_model.parameters():
            parameter.requires_grad_(False)
    ema = Ema(model, args.ema_decay) if args.ema_decay > 0 else None
    optimizer = torch.optim.AdamW(model.parameters(), lr=args.lr)
    scheduler = torch.optim.lr_scheduler.CosineAnnealingLR(
        optimizer, T_max=max(1, args.epochs))
    scaler = torch.amp.GradScaler("cuda", enabled=amp)
    args.out.mkdir(parents=True, exist_ok=True)
    config = {
        "manifest": str(args.manifest), "easu_root": str(easu_root),
        "raw_cache": str(args.raw_cache) if args.raw_cache else None,
        "include_regex": args.include_regex,
        "exclude_regex": args.exclude_regex,
        "scale": scale, "patch": args.patch,
        "batch_size": args.batch_size, "epochs": args.epochs,
        "lr": args.lr, "channels": args.channels, "blocks": args.blocks,
        "samples_per_image": args.samples_per_image,
        "val_per_scene": args.val_per_scene, "hud_weight": args.hud_weight,
        "lpips_weight": args.lpips_weight, "grad_weight": args.grad_weight,
        "ffl_weight": args.ffl_weight, "ema_decay": args.ema_decay,
        "residual_l1_weight": args.residual_l1_weight,
        "residual_l2_weight": args.residual_l2_weight,
        "init": str(args.init) if args.init else None,
        "seed": args.seed, "amp": amp, "model": model.config(),
        "torch": torch.__version__,
        "hip": getattr(torch.version, "hip", None),
        "python": platform.python_version(),
    }
    (args.out / "config.json").write_text(
        json.dumps(config, indent=2) + "\n")
    history_path = args.out / "history.csv"
    history = history_path.open("w", newline="")
    writer = csv.writer(history)
    writer.writerow(["epoch", "train_loss", "val_loss", "val_psnr",
                     "val_lpips", "ema_val_loss", "ema_val_psnr",
                     "ema_val_lpips", "seconds", "lr"])
    best_loss = math.inf
    best_epoch = 0
    best_source = ""
    started_all = time.time()
    finished_epochs = 0
    for epoch in range(args.epochs):
        if args.max_seconds > 0 and \
                time.time() - started_all >= args.max_seconds:
            print(f"stopping early at epoch {epoch + 1} (time limit)",
                  flush=True)
            break
        started = time.perf_counter()
        model.train()
        total = 0.0
        count = 0
        for low, easu_low, easu_high, high, mask in train_loader:
            low, easu_low = low.to(device), easu_low.to(device)
            easu_high, high = easu_high.to(device), high.to(device)
            mask = mask.to(device)
            optimizer.zero_grad(set_to_none=True)
            with torch.amp.autocast("cuda", enabled=amp):
                prediction, residual = predict_with_residual(
                    model, low, easu_low, easu_high, args.arch)
                base = weighted_charbonnier(prediction, high, mask,
                                            args.hud_weight)
            loss = base.float()
            if args.residual_l1_weight > 0:
                loss = loss + args.residual_l1_weight * \
                    residual.float().abs().mean()
            if args.residual_l2_weight > 0:
                loss = loss + args.residual_l2_weight * \
                    (residual.float() ** 2).mean()
            if args.lpips_weight > 0:
                loss = loss + args.lpips_weight * perceptual_loss(
                    lpips_model, prediction, high)
            if args.grad_weight > 0:
                loss = loss + args.grad_weight * gradient_loss(
                    prediction, high)
            if args.ffl_weight > 0:
                loss = loss + args.ffl_weight * focal_frequency_loss(
                    prediction, high)
            scaler.scale(loss).backward()
            scaler.step(optimizer)
            scaler.update()
            if ema is not None:
                ema.update(model)
            total += loss.item() * low.shape[0]
            count += low.shape[0]
        scheduler.step()
        train_loss = total / max(1, count)
        val_loss, val_psnr, val_lpips = evaluate(
            model, val_loader, device, amp, lpips_model, args.lpips_weight,
            args.hud_weight, args.grad_weight, args.ffl_weight, args.arch,
            args.residual_l1_weight, args.residual_l2_weight)
        ema_metrics = (math.nan, math.nan, math.nan)
        if ema is not None:
            ema_model = build_configured_model(model_config).to(device)
            ema.copy_to(ema_model)
            ema_metrics = evaluate(
                ema_model, val_loader, device, amp, lpips_model,
                args.lpips_weight, args.hud_weight, args.grad_weight,
                args.ffl_weight, args.arch,
                args.residual_l1_weight, args.residual_l2_weight)
            del ema_model
        elapsed = time.perf_counter() - started
        finished_epochs = epoch + 1
        writer.writerow([
            epoch + 1, f"{train_loss:.6f}", f"{val_loss:.6f}",
            f"{val_psnr:.4f}", f"{val_lpips:.5f}",
            "" if ema is None else f"{ema_metrics[0]:.6f}",
            "" if ema is None else f"{ema_metrics[1]:.4f}",
            "" if ema is None else f"{ema_metrics[2]:.5f}",
            f"{elapsed:.2f}", f"{scheduler.get_last_lr()[0]:.6g}"])
        history.flush()
        print(f"epoch {epoch + 1}/{args.epochs} train {train_loss:.5f} "
              f"val {val_loss:.5f} psnr {val_psnr:.3f} "
              f"lpips {val_lpips:.4f} "
              + ("" if ema is None else
                 f"ema {ema_metrics[0]:.5f}/{ema_metrics[1]:.3f}/"
                 f"{ema_metrics[2]:.4f} ")
              + f"{elapsed:.1f}s", flush=True)
        # Select the best weights among raw and EMA validation loss.
        source = "raw"
        candidate_loss = val_loss
        if ema is not None and ema_metrics[0] < candidate_loss:
            source = "ema"
            candidate_loss = ema_metrics[0]
        if candidate_loss < best_loss:
            best_loss = candidate_loss
            best_epoch = epoch + 1
            best_source = source
            state = model.state_dict()
            if source == "ema":
                state = {name: value.to(
                    model.state_dict()[name].dtype)
                    for name, value in ema.shadow.items()}
            checkpoint = {
                "model": state, "optimizer": optimizer.state_dict(),
                "scheduler": scheduler.state_dict(), "epoch": epoch + 1,
                "best_loss": best_loss, "best_epoch": best_epoch,
                "best_source": best_source,
                "best_psnr": val_psnr if source == "raw" else
                ema_metrics[1],
                "best_lpips": val_lpips if source == "raw" else
                ema_metrics[2],
                "config": config,
            }
            torch.save(checkpoint, args.out / "best.pt")
        last_checkpoint = {
            "model": model.state_dict(),
            "optimizer": optimizer.state_dict(),
            "scheduler": scheduler.state_dict(), "epoch": epoch + 1,
            "best_loss": best_loss, "best_epoch": best_epoch,
            "best_source": best_source,
            "config": config,
        }
        torch.save(last_checkpoint, args.out / "last.pt")
        if ema is not None:
            torch.save({
                "model": {name: value.to(model.state_dict()[name].dtype)
                          for name, value in ema.shadow.items()},
                "epoch": epoch + 1, "config": config,
                "ema_decay": args.ema_decay,
            }, args.out / "ema.pt")
    history.close()
    (args.out / "summary.json").write_text(json.dumps({
        "best_loss": best_loss, "best_epoch": best_epoch,
        "best_source": best_source, "epochs": args.epochs,
        "finished_epochs": finished_epochs,
        "seconds": time.time() - started_all, "config": config}, indent=2)
        + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
