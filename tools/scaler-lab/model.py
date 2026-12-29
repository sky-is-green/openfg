# SPDX-License-Identifier: MIT
"""Small spatial upscaling models for scaler-lab training."""

import torch
from torch import nn

# Residual refiner outputs are clamped to at least this value at deployment.
# Allowing small negative corrections keeps the residual contrast/sharpening
# gains while preventing black-crush artifacts on dark OOD scenes; see the
# v6 residual model card and runtime neural_shuffle.comp.
RESIDUAL_MIN = -0.01


class ResidualBlock(nn.Module):
    def __init__(self, channels):
        super().__init__()
        self.body = nn.Sequential(
            nn.Conv2d(channels, channels, 3, padding=1),
            nn.ReLU(inplace=True),
            nn.Conv2d(channels, channels, 3, padding=1),
        )

    def forward(self, x):
        return x + self.body(x)


class SpatialScaler(nn.Module):
    """Residual CNN with a pixel-shuffle head.

    This is deliberately small: the first target is real-time 1080p -> 1440p
    on a single RX 7900 XT, not a research-scale super-resolution network.
    """

    def __init__(self, scale=2, channels=48, blocks=6):
        super().__init__()
        if scale not in (2, 3, 4):
            raise ValueError("scale must be 2, 3 or 4")
        self.scale = scale
        self.head = nn.Conv2d(3, channels, 3, padding=1)
        self.body = nn.Sequential(*[ResidualBlock(channels) for _ in range(blocks)])
        self.tail = nn.Conv2d(channels, 3 * scale * scale, 3, padding=1)
        self.shuffle = nn.PixelShuffle(scale)

    def forward(self, x):
        x = self.head(x)
        x = self.body(x)
        x = self.tail(x)
        return self.shuffle(x)

    def config(self):
        return {
            "scale": self.scale,
            "channels": self.head.out_channels,
            "blocks": len(self.body),
        }


class ClampedScaler(nn.Module):
    """Inference wrapper that enforces the [0, 1] output contract."""

    def __init__(self, model):
        super().__init__()
        self.model = model

    def forward(self, x):
        return self.model(x).clamp(0.0, 1.0)


def build_model(scale=2, channels=48, blocks=6):
    return SpatialScaler(scale=scale, channels=channels, blocks=blocks)


class EasuResidualScaler(nn.Module):
    """Residual refiner anchored on an EASU baseline (scale 2/3/4).

    Inputs are the low-resolution frame and a scale x scale box-downsampled
    EASU output (6 channels total). The network predicts a high-resolution
    residual that is added to the full-resolution EASU image by the caller.
    The tail is zero-initialized so training starts from an exact EASU
    baseline.
    """

    def __init__(self, scale=2, channels=20, blocks=3):
        super().__init__()
        if scale not in (2, 3, 4):
            raise ValueError("scale must be 2, 3 or 4")
        self.scale = scale
        self.head = nn.Conv2d(6, channels, 3, padding=1)
        self.body = nn.Sequential(
            *[ResidualBlock(channels) for _ in range(blocks)])
        self.tail = nn.Conv2d(channels, 3 * scale * scale, 3, padding=1)
        self.shuffle = nn.PixelShuffle(scale)
        nn.init.zeros_(self.tail.weight)
        nn.init.zeros_(self.tail.bias)

    def forward(self, low, easu_low):
        x = torch.cat([low, easu_low], dim=1)
        x = self.head(x)
        x = self.body(x)
        x = self.tail(x)
        return self.shuffle(x)

    def config(self):
        return {
            "kind": "easu_residual",
            "scale": self.scale,
            "channels": self.head.out_channels,
            "blocks": len(self.body),
        }


class SpatialResidualScaler(nn.Module):
    """Low-only residual refiner anchored on an EASU baseline (2/3/4x).

    Takes the low-resolution RGB frame and predicts a high-resolution residual
    that the caller adds to the full-resolution EASU image and clamps to
    [0, 1]. The tail is zero-initialized so the untrained model is an exact
    EASU baseline and the network only learns corrections over EASU.
    """

    def __init__(self, scale=2, channels=20, blocks=3):
        super().__init__()
        if scale not in (2, 3, 4):
            raise ValueError("scale must be 2, 3 or 4")
        self.scale = scale
        self.head = nn.Conv2d(3, channels, 3, padding=1)
        self.body = nn.Sequential(
            *[ResidualBlock(channels) for _ in range(blocks)])
        self.tail = nn.Conv2d(channels, 3 * scale * scale, 3, padding=1)
        self.shuffle = nn.PixelShuffle(scale)
        nn.init.zeros_(self.tail.weight)
        nn.init.zeros_(self.tail.bias)

    def forward(self, low):
        x = self.head(low)
        x = self.body(x)
        x = self.tail(x)
        return self.shuffle(x)

    def config(self):
        return {
            "kind": "residual",
            "scale": self.scale,
            "channels": self.head.out_channels,
            "blocks": len(self.body),
        }


def build_residual_model(scale=2, channels=20, blocks=3):
    return EasuResidualScaler(scale=scale, channels=channels, blocks=blocks)


def build_configured_model(config):
    """Build a model from a checkpoint config, dispatching on an optional kind."""
    settings = dict(config)
    kind = settings.pop("kind", None)
    if kind == "residual":
        return SpatialResidualScaler(**settings)
    if kind == "easu_residual":
        return EasuResidualScaler(**settings)
    settings.pop("kind", None)
    return SpatialScaler(**settings)
