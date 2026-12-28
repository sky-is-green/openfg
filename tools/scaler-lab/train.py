#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Train a small spatial upscaler on scaler-lab pairs.

This is a scaffold for local experiments, not a finished training recipe.
Optional `--lpips-weight` adds an LPIPS perceptual loss (AlexNet or VGG),
`--grad-weight` adds a thin-edge gradient difference loss, `--ffl-weight` adds
a focal frequency loss, and checkpoints are selected by combined validation
loss. Install the optional training
requirements first:

    python3 -m pip install -r tools/scaler-lab/requirements-train.txt

Example:

    python3 tools/scaler-lab/train.py \
      --manifest dataset/dataset.json \
      --train-split train --val-split val \
      --patch 128 --epochs 20 --out runs/spatial-2x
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
from torch import nn
from torch.utils.data import DataLoader

from dataset import PairDataset
from model import ClampedScaler, build_model


def charbonnier(prediction, target, epsilon=1e-3):
    return torch.sqrt((prediction - target) ** 2 + epsilon ** 2).mean()


def weighted_charbonnier(prediction, target, mask, hud_weight, epsilon=1e-3):
    error = torch.sqrt((prediction - target) ** 2 + epsilon ** 2)
    weight = 1.0 + hud_weight * mask
    return (error * weight).sum() / weight.sum().clamp_min(1.0)


def perceptual_loss(lpips_model, prediction, target):
    """LPIPS on clamped [0, 1] predictions, mapped to the [-1, 1] range."""
    pred = prediction.float().clamp(0.0, 1.0) * 2.0 - 1.0
    ref = target.float() * 2.0 - 1.0
    return lpips_model(pred, ref).mean()


def focal_frequency_loss(prediction, target, alpha=1.0, epsilon=1e-6):
    """Focal frequency loss: focus on hard-to-synthesize frequency bins."""
    pred = prediction.float()
    ref = target.float()
    spectrum = torch.fft.fft2(pred - ref, norm="ortho")
    magnitude = torch.abs(spectrum)
    weight = magnitude.detach() ** alpha
    weight = weight / (weight.mean(dim=(-2, -1), keepdim=True) + epsilon)
    return (weight * magnitude * magnitude).mean()


def gradient_loss(prediction, target, epsilon=1e-3):
    """Charbonnier loss on horizontal/vertical differences (thin edges)."""
    pred = prediction.float()
    ref = target.float()
    dx = (pred[..., :, 1:] - pred[..., :, :-1]) - \
        (ref[..., :, 1:] - ref[..., :, :-1])
    dy = (pred[..., :, 1:, :] - pred[..., :, :-1, :]) - \
        (ref[..., :, 1:, :] - ref[..., :, :-1, :])
    return (torch.sqrt(dx * dx + epsilon * epsilon).mean() +
            torch.sqrt(dy * dy + epsilon * epsilon).mean()) * 0.5


def seed_everything(seed, deterministic):
    random.seed(seed)
    np.random.seed(seed)
    torch.manual_seed(seed)
    if torch.cuda.is_available():
        torch.cuda.manual_seed_all(seed)
    if deterministic:
        torch.backends.cudnn.deterministic = True
        torch.backends.cudnn.benchmark = False
        torch.use_deterministic_algorithms(True, warn_only=True)


def psnr(prediction, target):
    mse = torch.mean((prediction.clamp(0.0, 1.0) - target) ** 2)
    if mse <= 0.0:
        return math.inf
    return (10.0 * torch.log10(1.0 / mse)).item()


def evaluate(model, loader, device, amp, lpips_model=None, lpips_weight=0.0,
             grad_weight=0.0, ffl_weight=0.0):
    model.eval()
    total_loss = 0.0
    total_psnr = 0.0
    total_lpips = 0.0
    count = 0
    with torch.no_grad():
        for low, high in loader:
            low = low.to(device, non_blocking=True)
            high = high.to(device, non_blocking=True)
            with torch.amp.autocast("cuda", enabled=amp):
                prediction = model(low)
                base_loss = charbonnier(prediction, high)
            loss = base_loss.float()
            lpips_value = 0.0
            if lpips_model is not None:
                lpips_loss = perceptual_loss(lpips_model, prediction, high)
                lpips_value = lpips_loss.item()
                loss = loss + lpips_weight * lpips_loss.float()
            if grad_weight > 0.0:
                loss = loss + grad_weight * gradient_loss(
                    prediction, high)
            if ffl_weight > 0.0:
                loss = loss + ffl_weight * focal_frequency_loss(
                    prediction, high)
            total_loss += loss.item() * low.shape[0]
            total_psnr += psnr(prediction.float(), high) * low.shape[0]
            total_lpips += lpips_value * low.shape[0]
            count += low.shape[0]
    if count == 0:
        return 0.0, 0.0, 0.0
    return total_loss / count, total_psnr / count, total_lpips / count


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--train-split", default="train")
    parser.add_argument("--val-split", default="val")
    parser.add_argument("--scale", type=int, choices=(2, 3, 4))
    parser.add_argument("--patch", type=int, default=128)
    parser.add_argument("--batch-size", type=int, default=8)
    parser.add_argument("--epochs", type=int, default=20)
    parser.add_argument("--lr", type=float, default=2e-4)
    parser.add_argument("--channels", type=int, default=48)
    parser.add_argument("--blocks", type=int, default=6)
    parser.add_argument("--workers", type=int, default=4)
    parser.add_argument("--samples-per-image", type=int, default=1,
                        help="Random crops per training image per epoch")
    parser.add_argument("--hud-weight", type=float, default=0.0,
                        help="Extra loss weight on ui_mask pixels (0 = off)")
    parser.add_argument("--lpips-weight", type=float, default=0.0,
                        help="LPIPS perceptual loss weight (0 = off)")
    parser.add_argument("--lpips-net", choices=("alex", "vgg"),
                        default="alex")
    parser.add_argument("--grad-weight", type=float, default=0.0,
                        help="Gradient-difference loss weight for thin edges")
    parser.add_argument("--ffl-weight", type=float, default=0.0,
                        help="Focal frequency loss weight")
    parser.add_argument("--ffl-alpha", type=float, default=1.0,
                        help="Focal frequency loss alpha")
    parser.add_argument("--limit-train", type=int, default=0)
    parser.add_argument("--limit-val", type=int, default=0)
    parser.add_argument("--seed", type=int, default=1234)
    parser.add_argument("--deterministic", action="store_true",
                        help="Request deterministic kernels (slower)")
    parser.add_argument("--device", default="auto")
    parser.add_argument("--no-amp", action="store_true")
    parser.add_argument("--resume", type=Path)
    parser.add_argument("--init", type=Path,
                        help="Initialize model weights only (no optimizer state)")
    parser.add_argument("--onnx", type=Path)
    parser.add_argument("--out", type=Path, default=Path("runs/spatial-2x"))
    args = parser.parse_args()

    seed_everything(args.seed, args.deterministic)

    if args.device == "auto":
        device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    else:
        device = torch.device(args.device)
    amp = device.type == "cuda" and not args.no_amp
    lpips_model = None
    if args.lpips_weight > 0.0:
        import lpips
        lpips_model = lpips.LPIPS(net=args.lpips_net).to(device).eval()
        for parameter in lpips_model.parameters():
            parameter.requires_grad_(False)
        print(f"perceptual loss: LPIPS-{args.lpips_net} "
              f"weight {args.lpips_weight}")

    train_set = PairDataset(
        args.manifest, split=args.train_split, scale=args.scale,
        patch=args.patch, augment=True, limit=args.limit_train,
        repeat=args.samples_per_image,
        return_mask=args.hud_weight > 0.0)
    val_set = PairDataset(
        args.manifest, split=args.val_split, scale=args.scale,
        patch=args.patch, augment=False, limit=args.limit_val)
    scale = args.scale or train_set.scale
    if args.hud_weight > 0.0:
        print(f"hud loss weight {args.hud_weight}, "
              f"{train_set.masks_available}/{len(train_set.items)} train "
              "items have ui_mask")
        if train_set.masks_available == 0:
            print("warning: no ui_mask in the train split; --hud-weight has "
                  "no effect")

    def seed_worker(worker_id):
        worker_seed = args.seed + worker_id
        random.seed(worker_seed)
        np.random.seed(worker_seed)
        torch.manual_seed(worker_seed)

    loader_generator = torch.Generator()
    loader_generator.manual_seed(args.seed)
    train_loader = DataLoader(
        train_set, batch_size=args.batch_size, shuffle=True,
        num_workers=args.workers, pin_memory=device.type == "cuda",
        drop_last=True, generator=loader_generator,
        worker_init_fn=seed_worker)
    val_loader = DataLoader(
        val_set, batch_size=args.batch_size, shuffle=False,
        num_workers=args.workers, pin_memory=device.type == "cuda",
        worker_init_fn=seed_worker)

    model = build_model(scale=scale, channels=args.channels,
                        blocks=args.blocks).to(device)
    if args.init:
        if args.resume:
            raise SystemExit("--init and --resume are mutually exclusive")
        payload = torch.load(
            args.init, map_location="cpu", weights_only=False)
        model.load_state_dict(payload["model"])
        print(f"initialized model weights from {args.init}")
    optimizer = torch.optim.AdamW(model.parameters(), lr=args.lr)
    scheduler = torch.optim.lr_scheduler.CosineAnnealingLR(
        optimizer, T_max=max(1, args.epochs))
    grad_scaler = torch.amp.GradScaler("cuda", enabled=amp)

    start_epoch = 0
    best_psnr = 0.0
    best_loss = math.inf
    best_lpips = 0.0
    best_epoch = 0
    selection_metric = "val_loss" if (
        args.lpips_weight > 0.0 or args.grad_weight > 0.0 or
        args.ffl_weight > 0.0) else "val_psnr"
    if args.resume:
        checkpoint = torch.load(
            args.resume, map_location="cpu", weights_only=False)
        model.load_state_dict(checkpoint["model"])
        optimizer.load_state_dict(checkpoint["optimizer"])
        if "scheduler" in checkpoint:
            scheduler.load_state_dict(checkpoint["scheduler"])
        start_epoch = int(checkpoint.get("epoch", 0))
        best_psnr = float(checkpoint.get("best_psnr", 0.0))
        best_loss = float(checkpoint.get("best_loss", math.inf))
        best_lpips = float(checkpoint.get("best_lpips", 0.0))
        best_epoch = int(checkpoint.get("best_epoch", 0))

    args.out.mkdir(parents=True, exist_ok=True)
    config = {
        "manifest": str(args.manifest),
        "train_split": args.train_split,
        "val_split": args.val_split,
        "scale": scale,
        "patch": args.patch,
        "batch_size": args.batch_size,
        "epochs": args.epochs,
        "lr": args.lr,
        "channels": args.channels,
        "blocks": args.blocks,
        "seed": args.seed,
        "samples_per_image": args.samples_per_image,
        "hud_weight": args.hud_weight,
        "lpips_weight": args.lpips_weight,
        "lpips_net": args.lpips_net,
        "grad_weight": args.grad_weight,
        "ffl_weight": args.ffl_weight,
        "ffl_alpha": args.ffl_alpha,
        "selection": selection_metric,
        "workers": args.workers,
        "device": str(device),
        "amp": amp,
        "deterministic": args.deterministic,
        "limit_train": args.limit_train,
        "limit_val": args.limit_val,
        "resume": str(args.resume) if args.resume else None,
        "init": str(args.init) if args.init else None,
        "torch": torch.__version__,
        "hip": getattr(torch.version, "hip", None),
        "python": platform.python_version(),
        "model": model.config(),
    }
    (args.out / "config.json").write_text(
        json.dumps(config, indent=2) + "\n", encoding="utf-8")
    history_path = args.out / "history.csv"
    history_new = not history_path.exists()
    history = history_path.open("a", newline="", encoding="utf-8")
    writer = csv.writer(history)
    if history_new:
        writer.writerow(["epoch", "train_loss", "val_loss", "val_psnr",
                         "val_lpips", "seconds"])

    print(f"device {device}, amp {amp}, scale {scale}, "
          f"train {len(train_set)}, val {len(val_set)}")
    for epoch in range(start_epoch, args.epochs):
        started = time.perf_counter()
        model.train()
        total_loss = 0.0
        count = 0
        for batch in train_loader:
            if args.hud_weight > 0.0:
                low, high, hud_mask = batch
                hud_mask = hud_mask.to(device, non_blocking=True)
            else:
                low, high = batch
                hud_mask = None
            low = low.to(device, non_blocking=True)
            high = high.to(device, non_blocking=True)
            optimizer.zero_grad(set_to_none=True)
            with torch.amp.autocast("cuda", enabled=amp):
                prediction = model(low)
                if hud_mask is not None:
                    base_loss = weighted_charbonnier(
                        prediction, high, hud_mask, args.hud_weight)
                else:
                    base_loss = charbonnier(prediction, high)
            loss = base_loss.float()
            if lpips_model is not None:
                loss = loss + args.lpips_weight * \
                    perceptual_loss(lpips_model, prediction, high).float()
            if args.grad_weight > 0.0:
                loss = loss + args.grad_weight * gradient_loss(
                    prediction, high)
            if args.ffl_weight > 0.0:
                loss = loss + args.ffl_weight * focal_frequency_loss(
                    prediction, high, args.ffl_alpha)
            grad_scaler.scale(loss).backward()
            grad_scaler.step(optimizer)
            grad_scaler.update()
            total_loss += loss.item() * low.shape[0]
            count += low.shape[0]
        scheduler.step()
        train_loss = total_loss / max(1, count)
        val_loss, val_psnr, val_lpips = evaluate(
            model, val_loader, device, amp, lpips_model, args.lpips_weight,
            args.grad_weight, args.ffl_weight)
        elapsed = time.perf_counter() - started
        writer.writerow([epoch + 1, f"{train_loss:.6f}", f"{val_loss:.6f}",
                         f"{val_psnr:.4f}", f"{val_lpips:.5f}",
                         f"{elapsed:.2f}"])
        history.flush()
        print(f"epoch {epoch + 1}/{args.epochs} "
              f"train {train_loss:.5f} val {val_loss:.5f} "
              f"psnr {val_psnr:.3f} dB lpips {val_lpips:.4f} {elapsed:.1f}s")

        if selection_metric == "val_loss":
            improved = val_loss < best_loss
        else:
            improved = val_psnr > best_psnr
        if improved:
            best_psnr = val_psnr
            best_loss = val_loss
            best_lpips = val_lpips
            best_epoch = epoch + 1
        checkpoint = {
            "model": model.state_dict(),
            "optimizer": optimizer.state_dict(),
            "scheduler": scheduler.state_dict(),
            "epoch": epoch + 1,
            "best_psnr": best_psnr,
            "best_loss": best_loss,
            "best_lpips": best_lpips,
            "best_epoch": best_epoch,
            "config": config,
        }
        torch.save(checkpoint, args.out / "last.pt")
        if improved:
            torch.save(checkpoint, args.out / "best.pt")

    history.close()
    summary = {
        "best_psnr": best_psnr,
        "best_loss": best_loss,
        "best_lpips": best_lpips,
        "best_epoch": best_epoch,
        "selection": selection_metric,
        "epochs": args.epochs,
        "config": config,
    }
    (args.out / "summary.json").write_text(
        json.dumps(summary, indent=2) + "\n", encoding="utf-8")

    if args.onnx:
        checkpoint = torch.load(
            args.out / "best.pt", map_location="cpu", weights_only=False)
        model.load_state_dict(checkpoint["model"])
        model.to("cpu").eval()
        export_model = ClampedScaler(model).eval()
        dummy = torch.zeros(1, 3, args.patch, args.patch)
        args.onnx.parent.mkdir(parents=True, exist_ok=True)
        torch.onnx.export(
            export_model, dummy, args.onnx,
            input_names=["low"], output_names=["high"],
            opset_version=17,
            dynamic_axes={
                "low": {0: "batch", 2: "height", 3: "width"},
                "high": {0: "batch", 2: "height", 3: "width"},
            })
        print(f"exported {args.onnx}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
