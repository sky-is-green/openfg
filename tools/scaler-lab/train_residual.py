#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Train an EASU-anchored residual refiner on synthetic low/high pairs.

The default `residual` architecture takes only the low-resolution frame and
predicts a high-resolution residual added to the EASU baseline; the legacy
`easu_residual` architecture also takes a box-downsampled EASU image (6
channels). EASU high-resolution references must be precomputed under a
mirrored directory (e.g. `synthetic-v3-easu/high/...`).
"""

import argparse
import csv
import json
import math
import platform
import random
import time
from pathlib import Path

import numpy as np
import torch
from PIL import Image
from torch.utils.data import DataLoader, Dataset

from model import build_configured_model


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
    dy = (pred[..., :, 1:, :] - pred[..., :, :-1, :]) - \
        (ref[..., :, 1:, :] - ref[..., :, :-1, :])
    return (torch.sqrt(dx * dx + epsilon * epsilon).mean() +
            torch.sqrt(dy * dy + epsilon * epsilon).mean()) * 0.5


def perceptual_loss(model, prediction, target):
    pred = prediction.float().clamp(0.0, 1.0) * 2.0 - 1.0
    ref = target.float() * 2.0 - 1.0
    return model(pred, ref).mean()


class ResidualPairs(Dataset):
    def __init__(self, manifest, easu_root, split, patch=128, augment=True,
                 repeat=1, return_mask=True):
        self.base = Path(manifest).parent
        self.manifest = json.loads(Path(manifest).read_text())
        self.easu_root = Path(easu_root)
        self.items = [it for it in self.manifest["items"]
                      if it.get("split") == split]
        if not self.items:
            raise ValueError(f"no items for split {split!r}")
        self.patch = int(patch)
        self.augment = augment
        self.repeat = int(repeat)
        self.return_mask = return_mask
        # Preload uint8 frames once in the parent so forked workers share them.
        self.rgb = {}
        self.masks = {}
        for item in self.items:
            for key in ("high", "low"):
                path = str(self.base / item[key])
                if path not in self.rgb:
                    self.rgb[path] = np.asarray(
                        Image.open(path).convert("RGB"), dtype=np.uint8)
            easu_path = str(self.easu_root / item["high"])
            if easu_path not in self.rgb:
                self.rgb[easu_path] = np.asarray(
                    Image.open(easu_path).convert("RGB"), dtype=np.uint8)
            if item.get("ui_mask"):
                mask_path = str(self.base / item["ui_mask"])
                if mask_path not in self.masks:
                    self.masks[mask_path] = np.asarray(
                        Image.open(mask_path).convert("L"), dtype=np.uint8)

    def __len__(self):
        return len(self.items) * self.repeat

    def __getitem__(self, index):
        item = self.items[index % len(self.items)]
        high_path = str(self.base / item["high"])
        low_path = str(self.base / item["low"])
        easu_path = str(self.easu_root / item["high"])
        high = self.rgb[high_path].astype(np.float32) / 255.0
        low = self.rgb[low_path].astype(np.float32) / 255.0
        easu_high = self.rgb[easu_path].astype(np.float32) / 255.0
        h, w = low.shape[:2]
        p = min(self.patch, w, h)
        if self.augment:
            x = random.randint(0, w - p)
            y = random.randint(0, h - p)
        else:
            x = max(0, (w - p) // 2)
            y = max(0, (h - p) // 2)
        low_patch = low[y:y + p, x:x + p]
        high_patch = high[y * 2:(y + p) * 2, x * 2:(x + p) * 2]
        easu_patch = easu_high[y * 2:(y + p) * 2, x * 2:(x + p) * 2]
        easu_low = easu_patch.reshape(p, 2, p, 2, 3).mean(axis=(1, 3))
        mask = np.zeros((p * 2, p * 2), dtype=np.float32)
        if item.get("ui_mask"):
            mask = self.masks[str(self.base / item["ui_mask"])][
                y * 2:(y + p) * 2, x * 2:(x + p) * 2].astype(np.float32) / 255.0
        if self.augment:
            flip_x = random.random() < 0.5
            flip_y = random.random() < 0.5
            transpose = random.random() < 0.5
            if flip_x:
                low_patch = low_patch[:, ::-1]
                high_patch = high_patch[:, ::-1]
                easu_low = easu_low[:, ::-1]
                easu_patch = easu_patch[:, ::-1]
                mask = mask[:, ::-1]
            if flip_y:
                low_patch = low_patch[::-1]
                high_patch = high_patch[::-1]
                easu_low = easu_low[::-1]
                easu_patch = easu_patch[::-1]
                mask = mask[::-1]
            if transpose:
                low_patch = np.transpose(low_patch, (1, 0, 2))
                high_patch = np.transpose(high_patch, (1, 0, 2))
                easu_low = np.transpose(easu_low, (1, 0, 2))
                easu_patch = np.transpose(easu_patch, (1, 0, 2))
                mask = np.transpose(mask, (1, 0))
        def t(a):
            return torch.from_numpy(np.ascontiguousarray(a)) \
                .permute(2, 0, 1).float() if a.ndim == 3 else \
                torch.from_numpy(np.ascontiguousarray(a)).unsqueeze(0).float()
        return t(low_patch), t(easu_low), t(easu_patch), t(high_patch), t(mask)


def predict(model, low, easu_low, easu_high, arch):
    residual = model(low) if arch == "residual" else model(low, easu_low)
    return easu_high + residual


def evaluate(model, loader, device, amp, lpips_model, lpips_weight,
             hud_weight, grad_weight, arch):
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
                prediction = predict(model, low, easu_low, easu_high, arch)
                base = weighted_charbonnier(prediction, high, mask, hud_weight)
            loss = base.float()
            lp = perceptual_loss(lpips_model, prediction, high)
            loss = loss + lpips_weight * lp
            if grad_weight > 0:
                loss = loss + grad_weight * gradient_loss(prediction, high)
            mse = torch.mean((prediction.clamp(0, 1) - high) ** 2)
            p = math.inf if mse <= 0 else (10.0 * torch.log10(1.0 / mse)).item()
            total_loss += loss.item() * low.shape[0]
            total_psnr += p * low.shape[0]
            total_lpips += lp.item() * low.shape[0]
            count += low.shape[0]
    return total_loss / count, total_psnr / count, total_lpips / count


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--easu-root", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--patch", type=int, default=128)
    parser.add_argument("--batch-size", type=int, default=8)
    parser.add_argument("--epochs", type=int, default=60)
    parser.add_argument("--lr", type=float, default=2e-4)
    parser.add_argument("--channels", type=int, default=20)
    parser.add_argument("--blocks", type=int, default=3)
    parser.add_argument("--workers", type=int, default=4)
    parser.add_argument("--samples-per-image", type=int, default=4)
    parser.add_argument("--hud-weight", type=float, default=16.0)
    parser.add_argument("--arch", choices=("residual", "easu_residual"),
                        default="residual")
    parser.add_argument("--lpips-weight", type=float, default=0.10)
    parser.add_argument("--grad-weight", type=float, default=0.5)
    parser.add_argument("--seed", type=int, default=1234)
    parser.add_argument("--device", default="cuda")
    args = parser.parse_args()

    random.seed(args.seed); np.random.seed(args.seed); torch.manual_seed(args.seed)
    if torch.cuda.is_available():
        torch.cuda.manual_seed_all(args.seed)
    device = torch.device(args.device)
    amp = device.type == "cuda"
    train_set = ResidualPairs(args.manifest, args.easu_root, "train",
                              args.patch, True, args.samples_per_image)
    val_set = ResidualPairs(args.manifest, args.easu_root, "val",
                            args.patch, False)
    def seed_worker(worker_id):
        worker_seed = args.seed + worker_id
        random.seed(worker_seed); np.random.seed(worker_seed); torch.manual_seed(worker_seed)
    gen = torch.Generator(); gen.manual_seed(args.seed)
    train_loader = DataLoader(train_set, batch_size=args.batch_size,
                              shuffle=True, num_workers=args.workers,
                              pin_memory=True, drop_last=True,
                              generator=gen, worker_init_fn=seed_worker)
    val_loader = DataLoader(val_set, batch_size=args.batch_size,
                            shuffle=False, num_workers=args.workers,
                            pin_memory=True, worker_init_fn=seed_worker)
    model_config = {"kind": args.arch, "scale": 2, "channels": args.channels,
                    "blocks": args.blocks}
    model = build_configured_model(model_config).to(device)
    import lpips
    lpips_model = lpips.LPIPS(net="alex").to(device).eval()
    for parameter in lpips_model.parameters():
        parameter.requires_grad_(False)
    optimizer = torch.optim.AdamW(model.parameters(), lr=args.lr)
    scheduler = torch.optim.lr_scheduler.CosineAnnealingLR(
        optimizer, T_max=max(1, args.epochs))
    scaler = torch.amp.GradScaler("cuda", enabled=amp)
    args.out.mkdir(parents=True, exist_ok=True)
    config = {
        "manifest": str(args.manifest), "easu_root": str(args.easu_root),
        "patch": args.patch, "batch_size": args.batch_size,
        "epochs": args.epochs, "lr": args.lr, "channels": args.channels,
        "blocks": args.blocks, "samples_per_image": args.samples_per_image,
        "hud_weight": args.hud_weight, "lpips_weight": args.lpips_weight,
        "grad_weight": args.grad_weight, "seed": args.seed, "amp": amp,
        "model": model.config(),
        "torch": torch.__version__,
        "hip": getattr(torch.version, "hip", None),
        "python": platform.python_version(),
    }
    (args.out / "config.json").write_text(json.dumps(config, indent=2) + "\n")
    history_path = args.out / "history.csv"
    history = history_path.open("w", newline="")
    writer = csv.writer(history)
    writer.writerow(["epoch", "train_loss", "val_loss", "val_psnr",
                     "val_lpips", "seconds"])
    best_loss = math.inf; best_epoch = 0
    for epoch in range(args.epochs):
        started = time.perf_counter(); model.train(); total = 0.0; count = 0
        for low, easu_low, easu_high, high, mask in train_loader:
            low, easu_low = low.to(device), easu_low.to(device)
            easu_high, high = easu_high.to(device), high.to(device)
            mask = mask.to(device)
            optimizer.zero_grad(set_to_none=True)
            with torch.amp.autocast("cuda", enabled=amp):
                prediction = predict(model, low, easu_low, easu_high,
                                     args.arch)
                base = weighted_charbonnier(prediction, high, mask,
                                            args.hud_weight)
            loss = base.float()
            loss = loss + args.lpips_weight * perceptual_loss(
                lpips_model, prediction, high)
            if args.grad_weight > 0:
                loss = loss + args.grad_weight * gradient_loss(
                    prediction, high)
            scaler.scale(loss).backward()
            scaler.step(optimizer); scaler.update()
            total += loss.item() * low.shape[0]; count += low.shape[0]
        scheduler.step()
        train_loss = total / max(1, count)
        val_loss, val_psnr, val_lpips = evaluate(
            model, val_loader, device, amp, lpips_model, args.lpips_weight,
            args.hud_weight, args.grad_weight, args.arch)
        elapsed = time.perf_counter() - started
        writer.writerow([epoch + 1, f"{train_loss:.6f}", f"{val_loss:.6f}",
                         f"{val_psnr:.4f}", f"{val_lpips:.5f}",
                         f"{elapsed:.2f}"])
        history.flush()
        print(f"epoch {epoch + 1}/{args.epochs} train {train_loss:.5f} "
              f"val {val_loss:.5f} psnr {val_psnr:.3f} "
              f"lpips {val_lpips:.4f} {elapsed:.1f}s", flush=True)
        improved = val_loss < best_loss
        if improved:
            best_loss = val_loss; best_epoch = epoch + 1
        ckpt = {"model": model.state_dict(), "optimizer": optimizer.state_dict(),
                "scheduler": scheduler.state_dict(), "epoch": epoch + 1,
                "best_loss": best_loss, "best_epoch": best_epoch,
                "best_psnr": val_psnr, "best_lpips": val_lpips,
                "config": config}
        torch.save(ckpt, args.out / "last.pt")
        if improved:
            torch.save(ckpt, args.out / "best.pt")
    history.close()
    (args.out / "summary.json").write_text(json.dumps({
        "best_loss": best_loss, "best_epoch": best_epoch,
        "epochs": args.epochs, "config": config}, indent=2) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
