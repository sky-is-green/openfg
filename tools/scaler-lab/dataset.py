# SPDX-License-Identifier: MIT
"""Pair datasets for scaler-lab training."""

import random
from pathlib import Path

import numpy as np
import torch
from PIL import Image
from torch.utils.data import Dataset

import scaler_lab


def load_mask(path, width, height):
    """Load an 8-bit HUD/UI mask as float [0, 1] at high resolution."""
    with Image.open(path) as image:
        mask = image.convert("L")
        if mask.size != (width, height):
            mask = mask.resize((width, height), Image.Resampling.NEAREST)
        return np.asarray(mask, dtype=np.float32) / 255.0


class PairDataset(Dataset):
    """Low/high image pairs from a scaler-lab manifest.

    The high-resolution image must be exactly ``scale`` times the low image.
    If it is not, the low image is resized with Lanczos so the pair remains
    aligned. Patches are cropped in the low-resolution grid and the same
    region is taken from the high-resolution image. Optional ``ui_mask``
    images are cropped to the same high-resolution patch.
    """

    def __init__(self, manifest, split="train", scale=None, patch=128,
                 augment=True, limit=0, repeat=1, return_mask=False):
        base, data = scaler_lab.load_manifest(Path(manifest))
        self.base = base
        self.manifest_scale = int(data.get("scale", scale or 2))
        self.scale = int(scale or self.manifest_scale)
        if self.scale not in (2, 3, 4):
            raise ValueError("scale must be 2, 3 or 4")
        if int(repeat) < 1:
            raise ValueError("repeat must be at least 1")
        self.patch = int(patch)
        self.augment = augment
        self.repeat = int(repeat)
        self.return_mask = return_mask
        self.items = [
            item for item in data["items"]
            if split == "all" or item.get("split", "") == split
        ]
        if limit > 0:
            self.items = self.items[:limit]
        if not self.items:
            raise ValueError(f"no items for split {split!r}")
        self.masks_available = sum(
            1 for item in self.items if item.get("ui_mask"))

    def __len__(self):
        return len(self.items) * self.repeat

    def __getitem__(self, index):
        item = self.items[index % len(self.items)]
        high = scaler_lab.load_image(self.base / item["high"])
        low = scaler_lab.load_image(self.base / item["low"])
        high_h, high_w = high.shape[:2]
        if high_w % self.scale or high_h % self.scale:
            raise ValueError(
                f"{item['name']}: high resolution {high_w}x{high_h} is not "
                f"divisible by {self.scale}")
        expected = (high_w // self.scale, high_h // self.scale)
        if (low.shape[1], low.shape[0]) != expected:
            low = scaler_lab.resize(low, expected, "lanczos")

        patch = min(self.patch, low.shape[1], low.shape[0])
        if patch < 8:
            raise ValueError(f"{item['name']}: image is too small for a patch")
        if self.augment:
            x = random.randint(0, low.shape[1] - patch)
            y = random.randint(0, low.shape[0] - patch)
        else:
            x = max(0, (low.shape[1] - patch) // 2)
            y = max(0, (low.shape[0] - patch) // 2)

        low_patch = low[y:y + patch, x:x + patch]
        high_patch = high[y * self.scale:(y + patch) * self.scale,
                          x * self.scale:(x + patch) * self.scale]
        mask_patch = None
        if self.return_mask:
            if item.get("ui_mask"):
                mask = load_mask(self.base / item["ui_mask"], high_w, high_h)
            else:
                mask = np.zeros((high_h, high_w), dtype=np.float32)
            mask_patch = mask[y * self.scale:(y + patch) * self.scale,
                              x * self.scale:(x + patch) * self.scale]

        if self.augment:
            flip_x = random.random() < 0.5
            flip_y = random.random() < 0.5
            transpose = random.random() < 0.5
            if flip_x:
                low_patch = low_patch[:, ::-1]
                high_patch = high_patch[:, ::-1]
                if mask_patch is not None:
                    mask_patch = mask_patch[:, ::-1]
            if flip_y:
                low_patch = low_patch[::-1]
                high_patch = high_patch[::-1]
                if mask_patch is not None:
                    mask_patch = mask_patch[::-1]
            if transpose:
                low_patch = np.transpose(low_patch, (1, 0, 2))
                high_patch = np.transpose(high_patch, (1, 0, 2))
                if mask_patch is not None:
                    mask_patch = np.transpose(mask_patch, (1, 0))

        low_patch = np.ascontiguousarray(low_patch)
        high_patch = np.ascontiguousarray(high_patch)
        result = (
            torch.from_numpy(low_patch).permute(2, 0, 1).float(),
            torch.from_numpy(high_patch).permute(2, 0, 1).float(),
        )
        if mask_patch is None:
            return result
        mask_patch = np.ascontiguousarray(mask_patch)
        return result + (torch.from_numpy(mask_patch).unsqueeze(0).float(),)
