#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate a deterministic synthetic scaler-lab dataset.

All pixels are generated procedurally in this file (or by the legacy
tools/testdata/gen_frames.py renderer) from numpy/Pillow primitives and the
Pillow default font. There are no third-party images, game assets or external
font files.

New scenes render their high-resolution target procedurally (text/glyphs, HUD
and masks, thin lines, hard edges, noise/compression-like artifacts,
particles/transparency, varied spatial frequencies) and produce the low input
as a consistent Lanczos downsample of that high frame, so every pixel in the
target is observable from the input. The legacy pan/occlude/zoom/static/ghost
scenes keep their 2x renderer and Lanczos low pairs. The noise and blocks
scenes add deterministic block/quantisation/ringing artifacts to the low input
only; the high target stays clean.

Scenes cover text/glyphs, HUD masks, thin lines, hard edges, noise and
compression-like artifacts, particles/transparency, varied spatial frequencies
and high contrast. The split is by scene name.

Example:

    python3 tools/scaler-lab/gen_synthetic.py \
      --out /tmp/openfg-synthetic-v2 --frames 16 --high 1280x720
"""

import argparse
import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont
from scipy.ndimage import gaussian_filter

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "testdata"))
from gen_frames import render as render_legacy  # noqa: E402

RESAMPLE = getattr(Image, "Resampling", Image)

# Scene -> split. The split is by scene, never by frame.
SPLITS = {
    "pan": "train",
    "occlude": "train",
    "zoom": "train",
    "text": "train",
    "hud": "train",
    "thin": "train",
    "hard": "train",
    "noise": "train",
    "particles": "train",
    "freq": "train",
    "static": "val",
    "glyph_grid": "val",
    "ghost": "test",
    "blocks": "test",
    # Gate-abstention training variants (optional via --gate-extra or --scenes).
    "blocks_mild": "train",
    "blocks_strong": "train",
    "stripes_artifacts": "train",
    "hard_b": "train",
    "noise_b": "train",
    "particles_b": "train",
    "freq_b": "train",
    "thin_b": "train",
    "glyph_grid_b": "train",
    "hud_b": "train",
    "text_b": "train",
}
LEGACY = {"pan", "occlude", "zoom", "static", "ghost"}
EXTRA_SCENES = (
    "blocks_mild", "blocks_strong", "stripes_artifacts", "hard_b", "noise_b",
    "particles_b", "freq_b", "thin_b", "glyph_grid_b", "hud_b", "text_b",
)
SCENES = (
    "pan", "occlude", "zoom", "text", "hud", "thin", "hard", "noise",
    "particles", "freq", "static", "glyph_grid", "ghost", "blocks",
)
ARTIFACT_STRENGTH = {
    "noise": 0.55,
    "blocks": 1.25,
    "blocks_mild": 0.5,
    "blocks_strong": 1.8,
    "stripes_artifacts": 1.0,
    "noise_b": 0.9,
}

ALPHABET = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789#$%&@+-=/<>?!"


def load_font(size):
    size = max(8, int(round(size)))
    try:
        return ImageFont.load_default(size=size)
    except TypeError:
        return ImageFont.load_default()


def rgb_image(array):
    data = np.rint(np.clip(array, 0.0, 1.0) * 255.0).astype(np.uint8)
    return Image.fromarray(data, mode="RGB")


def float_image(image):
    return np.asarray(image.convert("RGB"), dtype=np.float32) / 255.0


def value_noise(width, height, cells_x, cells_y, rng):
    grid = rng.random((cells_y + 2, cells_x + 2), dtype=np.float32)
    xs = np.linspace(0.0, float(cells_x), width, endpoint=False,
                     dtype=np.float32)
    ys = np.linspace(0.0, float(cells_y), height, endpoint=False,
                     dtype=np.float32)
    x0 = xs.astype(np.int32)
    y0 = ys.astype(np.int32)
    fx = (xs - x0)[None, :]
    fy = (ys - y0)[:, None]
    a = grid[y0][:, x0]
    b = grid[y0][:, x0 + 1]
    c = grid[y0 + 1][:, x0]
    d = grid[y0 + 1][:, x0 + 1]
    return (a * (1.0 - fx) + b * fx) * (1.0 - fy) + \
        (c * (1.0 - fx) + d * fx) * fy


def background(width, height, rng, dark=True):
    yy, xx = np.mgrid[0:height, 0:width].astype(np.float32)
    nx = xx / float(width)
    ny = yy / float(height)
    p = rng.uniform(0.0, 6.28, size=6)
    n1 = value_noise(width, height, 6, 4, rng)
    n2 = value_noise(width, height, 24, 14, rng)
    if dark:
        r = 0.10 + 0.18 * n1 + 0.10 * n2 + 0.05 * np.sin(6.28 * (nx + p[0]))
        g = 0.12 + 0.22 * n1 + 0.12 * n2 + 0.05 * np.sin(6.28 * (ny + p[1]))
        b = 0.18 + 0.28 * n1 + 0.16 * n2 + 0.07 * np.sin(
            6.28 * (0.7 * nx + 0.6 * ny + p[2]))
    else:
        r = 0.55 + 0.25 * n1 + 0.12 * n2 + 0.08 * np.sin(
            6.28 * (nx + p[0]))
        g = 0.55 + 0.22 * n1 + 0.12 * n2 + 0.08 * np.sin(
            6.28 * (ny + p[1]))
        b = 0.52 + 0.20 * n1 + 0.12 * n2 + 0.08 * np.sin(
            6.28 * (0.7 * nx + 0.6 * ny + p[2]))
    return np.clip(np.dstack([r, g, b]), 0.0, 1.0).astype(np.float32)


def add_text(image, mask, xy, text, size, fill, draw_mask=True):
    draw = ImageDraw.Draw(image)
    font = load_font(size)
    if draw_mask and mask is not None:
        mdraw = ImageDraw.Draw(mask)
        bbox = mdraw.textbbox(xy, text, font=font)
        mdraw.rectangle(bbox, fill=255)
    draw.text(xy, text, font=font, fill=fill)


def composite_overlay(image, overlay):
    base = image.convert("RGBA")
    result = Image.alpha_composite(base, overlay)
    return result.convert("RGB")


def scene_text(width, height, t, rng):
    image = rgb_image(background(width, height, rng, dark=False))
    mask = Image.new("L", (width, height), 0)
    draw = ImageDraw.Draw(image)
    overlay = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    odraw = ImageDraw.Draw(overlay)

    panel = [int(0.03 * width), int(0.04 * height),
             int(0.97 * width), int(0.96 * height)]
    odraw.rectangle(panel, fill=(8, 12, 20, 190))
    ImageDraw.Draw(mask).rectangle(panel, fill=255)

    lines = [
        ("OPENFG 2x  SYNTHETIC", 0.085, (255, 255, 255)),
        ("Glyphs: ABCDEFGHIJKLMNOPQRSTUVWXYZ", 0.050, (250, 230, 120)),
        ("0123456789 !?.,:;+-=%#$&@", 0.050, (120, 220, 255)),
        ("Mission 1287 / 1500   ammo 24-120", 0.036, (235, 235, 240)),
        ("thin | edges | 12345 | 67890 | [] {} <>", 0.030, (255, 170, 110)),
    ]
    y = 0.09
    for index, (text, ratio, color) in enumerate(lines):
        x = 0.06 + (0.01 * np.sin(t * 3.0 + index) if index == 1 else 0.0)
        add_text(image, mask, (int(x * width), int(y * height)), text,
                 ratio * height, color)
        y += ratio + 0.035

    # Glyph row at the bottom with multiple sizes and contrasting tiles.
    small = load_font(0.028 * height)
    chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
    cell = int(0.055 * width)
    y0 = int(0.72 * height)
    for index, ch in enumerate(chars):
        cx = int(0.05 * width) + (index % 18) * cell
        cy = y0 + (index // 18) * int(0.11 * height)
        odraw.rectangle([cx, cy, cx + max(1, cell - 4), cy + int(0.10 * height)],
                        fill=(30, 36, 50, 220) if index % 2 else
                        (70, 80, 95, 220))
        add_text(image, mask, (cx + int(cell * 0.25), cy),
                 ch, 0.07 * height,
                 (255, 255, 255) if index % 2 else (20, 20, 20),
                 draw_mask=True)
    image = composite_overlay(image, overlay)
    # Text was drawn before compositing the translucent panel overlay, so
    # re-draw the high-contrast lines on top to keep glyphs crisp.
    for index, (text, ratio, color) in enumerate(lines):
        x = 0.06 + (0.01 * np.sin(t * 3.0 + index) if index == 1 else 0.0)
        y = 0.09 + sum(lines[j][1] + 0.035 for j in range(index))
        add_text(image, None, (int(x * width), int(y * height)), text,
                 ratio * height, color, draw_mask=False)
    # Restore glyph tiles on top of the panel.
    for index, ch in enumerate(chars):
        cx = int(0.05 * width) + (index % 18) * cell
        cy = y0 + (index // 18) * int(0.11 * height)
        d = ImageDraw.Draw(image)
        d.rectangle([cx, cy, cx + max(1, cell - 4), cy + int(0.10 * height)],
                    fill=(30, 36, 50) if index % 2 else (70, 80, 95))
        add_text(image, None, (cx + int(cell * 0.25), cy), ch,
                 0.07 * height,
                 (255, 255, 255) if index % 2 else (20, 20, 20),
                 draw_mask=False)
    return float_image(image), mask


def scene_glyph_grid(width, height, t, rng, cols=10, rows=6):
    image = rgb_image(background(width, height, rng, dark=False))
    draw = ImageDraw.Draw(image)
    mask = Image.new("L", (width, height), 0)
    mdraw = ImageDraw.Draw(mask)
    cw, ch = width // cols, height // rows
    for row in range(rows):
        for col in range(cols):
            x0, y0 = col * cw, row * ch
            bright = ((row + col) % 3) != 0
            fill = (235, 235, 230) if bright else (18, 20, 26)
            draw.rectangle([x0, y0, x0 + cw - 1, y0 + ch - 1], fill=fill)
            mdraw.rectangle([x0, y0, x0 + cw - 1, y0 + ch - 1], fill=255)
            # A wave of highlighted cells moves with t.
            highlight = np.sin(t * 6.28 + row * 0.9 + col * 0.6)
            if highlight > 0.75:
                draw.rectangle([x0 + 4, y0 + 4, x0 + cw - 5, y0 + ch - 5],
                               outline=(255, 190, 60), width=max(2, height // 360))
            ch_text = ALPHABET[(row * cols + col + int(t * 9)) % len(ALPHABET)]
            size = min(cw, ch) * 0.62
            font = load_font(size)
            bbox = draw.textbbox((0, 0), ch_text, font=font)
            tx = x0 + (cw - (bbox[2] - bbox[0])) // 2 - bbox[0]
            ty = y0 + (ch - (bbox[3] - bbox[1])) // 2 - bbox[1]
            draw.text((tx, ty), ch_text, font=font,
                      fill=(10, 10, 14) if bright else (245, 245, 245))
            mdraw.rectangle([tx + bbox[0], ty + bbox[1],
                             tx + bbox[2], ty + bbox[3]], fill=255)
    # Fine separators.
    for col in range(1, cols):
        draw.line([(col * cw, 0), (col * cw, height)],
                  fill=(120, 120, 130), width=max(1, height // 360))
    for row in range(1, rows):
        draw.line([(0, row * ch), (width, row * ch)],
                  fill=(120, 120, 130), width=max(1, height // 360))
    return float_image(image), mask


def scene_hud(width, height, t, rng):
    # Background: soft moving gradient/noise, not HUD-like.
    image = rgb_image(background(width, height, rng, dark=True))
    overlay = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    odraw = ImageDraw.Draw(overlay)
    mask = Image.new("L", (width, height), 0)
    mdraw = ImageDraw.Draw(mask)
    s = height / 720.0
    lw = max(2, int(round(3 * s)))

    def panel(box, alpha=170):
        odraw.rectangle(box, fill=(6, 8, 12, alpha))
        mdraw.rectangle(box, fill=255)

    def label(xy, text, size, fill, mask_text=True):
        add_text(image, None, xy, text, size, fill, draw_mask=False)
        if mask_text:
            bbox = mdraw.textbbox(xy, text, font=load_font(size))
            mdraw.rectangle(bbox, fill=255)

    # Health bar, top-left.
    x0, y0 = int(0.03 * width), int(0.04 * height)
    w0, h0 = int(0.30 * width), int(0.06 * height)
    panel([x0, y0, x0 + w0, y0 + h0])
    fill_w = int((0.45 + 0.30 * np.sin(t * 2.4)) * (w0 - 12 * s))
    odraw.rectangle([x0 + 6 * s, y0 + 6 * s,
                     x0 + 6 * s + fill_w, y0 + h0 - 6 * s],
                    fill=(50, 190, 90, 240))
    mdraw.rectangle([x0 + 6 * s, y0 + 6 * s,
                     x0 + 6 * s + fill_w, y0 + h0 - 6 * s], fill=255)
    label((x0 + 10 * s, y0 - int(0.035 * height)), "HP 100", 0.033 * height,
          (240, 240, 240))

    # Minimap, top-right.
    mx, my = int(0.80 * width), int(0.05 * height)
    ms = int(0.16 * min(width, height))
    panel([mx, my, mx + ms, my + ms], alpha=190)
    mdraw.ellipse([mx + ms * 0.15, my + ms * 0.15,
                   mx + ms * 0.85, my + ms * 0.85], outline=255,
                  width=max(1, lw // 2))
    odraw.ellipse([mx + ms * 0.15, my + ms * 0.15,
                   mx + ms * 0.85, my + ms * 0.85],
                  outline=(220, 220, 225, 230), width=max(1, lw // 2))
    for i in range(6):
        angle = 0.5 + i * 1.1 + t * 1.5
        px = mx + ms * (0.5 + 0.30 * np.cos(angle))
        py = my + ms * (0.5 + 0.30 * np.sin(angle))
        odraw.ellipse([px - 2 * s, py - 2 * s, px + 2 * s, py + 2 * s],
                      fill=(255, 210, 70, 255))
        mdraw.rectangle([px - 2 * s, py - 2 * s, px + 2 * s, py + 2 * s],
                        fill=255)

    # Crosshair, centre.
    cx, cy = width // 2, height // 2
    for box in ([cx - 22 * s, cy - lw // 2, cx + 22 * s, cy + lw // 2],
                [cx - lw // 2, cy - 22 * s, cx + lw // 2, cy + 22 * s]):
        odraw.rectangle(box, fill=(250, 250, 250, 230))
        mdraw.rectangle(box, fill=255)

    # Subtitle panel, bottom-centre.
    sub = "Objective: reach the relay station before 1287 expires."
    font = load_font(0.032 * height)
    bbox = ImageDraw.Draw(image).textbbox((0, 0), sub, font=font)
    tw, th = bbox[2] - bbox[0], bbox[3] - bbox[1]
    sx0 = (width - tw) // 2 - int(0.02 * width)
    sy0 = int(0.86 * height)
    panel([sx0, sy0, sx0 + tw + int(0.04 * width), sy0 + th + int(0.03 * height)],
          alpha=180)
    label((sx0 + int(0.02 * width), sy0 + int(0.01 * height)), sub,
          0.032 * height, (245, 245, 245))

    # Ammo counter bottom-right and a floating damage number.
    label((int(0.83 * width), int(0.86 * height)), "24 / 120",
          0.05 * height, (250, 220, 140))
    dmg = "1287"
    dmg_y = int((0.36 - 0.10 * t) * height)
    label((int(0.56 * width), dmg_y), dmg, 0.06 * height,
          (255, 90, 70))
    image = composite_overlay(image, overlay)
    # Re-draw the solid labels over the overlay.
    label((x0 + 10 * s, y0 - int(0.035 * height)), "HP 100",
          0.033 * height, (240, 240, 240), mask_text=False)
    label((int(0.83 * width), int(0.86 * height)), "24 / 120",
          0.05 * height, (250, 220, 140), mask_text=False)
    label((int(0.56 * width), dmg_y), "1287", 0.06 * height,
          (255, 90, 70), mask_text=False)
    label((sx0 + int(0.02 * width), sy0 + int(0.01 * height)), sub,
          0.032 * height, (245, 245, 245), mask_text=False)
    return float_image(image), mask


def scene_thin(width, height, t, rng):
    image = rgb_image(background(width, height, rng, dark=True))
    draw = ImageDraw.Draw(image)
    lw = max(1, int(round(2.0 * height / 720.0)))
    phase = int(round(t * 80 * height / 720.0))
    colors = [(245, 245, 245), (250, 220, 80), (80, 210, 255), (20, 20, 24)]
    # A fence/grid of thin vertical and horizontal lines.
    for i, x in enumerate(range(0, width, max(8, int(34 * height / 720.0)))):
        xx = (x + phase) % width
        draw.line([(xx, 0), (xx, height)], fill=colors[i % 2],
                  width=lw)
    for i, y in enumerate(range(0, height, max(8, int(46 * height / 720.0)))):
        draw.line([(0, y), (width, y)], fill=colors[(i + 1) % 2],
                  width=lw)
    # Diagonals at several angles.
    for i in range(9):
        x = int((i / 8.0 + 0.03 * np.sin(t * 3 + i)) * width)
        draw.line([(x, 0), ((x + width // 3) % width, height)],
                  fill=colors[(i + 2) % len(colors)], width=lw)
    for i in range(7):
        y = int((i / 7.0) * height)
        draw.line([(0, y), (width, (y + height // 4) % height)],
                  fill=colors[(i + 3) % len(colors)], width=max(1, lw - 1))
    # Thin circles and a polygon outline.
    radius = int(0.18 * min(width, height))
    cx, cy = int(0.72 * width), int(0.52 * height)
    for i in range(5):
        draw.ellipse([cx - radius + i * radius // 4,
                      cy - radius + i * radius // 4,
                      cx + radius - i * radius // 4,
                      cy + radius - i * radius // 4],
                     outline=colors[i % 2], width=lw)
    draw.polygon([(0.05 * width, 0.72 * height),
                  (0.28 * width, 0.55 * height),
                  (0.40 * width, 0.85 * height)],
                 outline=(255, 255, 255), width=lw)
    # Pairs of closely spaced hairlines and small text-like marks.
    for i in range(8):
        x = int((0.08 + 0.11 * i) * width)
        draw.line([(x, int(0.1 * height)), (x + int(0.02 * width),
                                            int(0.26 * height))],
                  fill=(255, 140, 50), width=lw)
    return float_image(image), None


def scene_hard(width, height, t, rng):
    image = rgb_image(background(width, height, rng, dark=False))
    draw = ImageDraw.Draw(image)
    blocks = 8
    bw, bh = width // blocks, height // 6
    palette = [
        (250, 250, 250), (8, 8, 10), (240, 40, 40), (40, 220, 80),
        (40, 100, 250), (250, 220, 40), (240, 80, 200), (20, 200, 220),
    ]
    for row in range(6):
        for col in range(blocks):
            if (row + col) % 3 == 0:
                color = palette[(row * 3 + col + int(t * 4)) % len(palette)]
                draw.rectangle([col * bw, row * bh,
                                (col + 1) * bw, (row + 1) * bh], fill=color)
    # Sharp circles, diamonds and diagonal wedges at irrational positions.
    for i in range(8):
        cx = int((0.13 + 0.11 * i + 0.02 * np.sin(t * 4 + i)) * width)
        cy = int((0.2 + 0.1 * (i % 5)) * height)
        r = int((0.05 + 0.02 * (i % 3)) * height)
        color = palette[(i * 3 + 1) % len(palette)]
        if i % 2:
            draw.ellipse([cx - r, cy - r, cx + r, cy + r], fill=color,
                         outline=(255, 255, 255), width=max(1, height // 360))
        else:
            draw.polygon([(cx, cy - r), (cx + r, cy), (cx, cy + r),
                          (cx - r, cy)], fill=color)
    # High-contrast stripe wedge and hard-edged rings.
    for i in range(24):
        x = int((0.55 + 0.015 * i) * width)
        draw.line([(x, int(0.62 * height)),
                   (x + int(0.10 * width), int(0.98 * height))],
                  fill=(255, 255, 255) if i % 2 else (0, 0, 0),
                  width=max(2, width // 400))
    inset = max(2, int(0.018 * min(width, height)))
    for i in range(4):
        draw.rectangle([int(0.70 * width) + i * inset, int(0.08 * height) + i * inset,
                        int(0.94 * width) - i * inset, int(0.22 * height) - i * inset],
                       outline=(255, 255, 255) if i % 2 else (0, 0, 0),
                       width=max(2, height // 300))
    return float_image(image), None


def continuous_noise(width, height, rng, phase):
    yy, xx = np.mgrid[0:height, 0:width].astype(np.float32)
    nx = xx / float(width)
    ny = yy / float(height)
    field = np.zeros((height, width), dtype=np.float32)
    for i in range(22):
        fx = rng.uniform(2.0, 140.0)
        fy = rng.uniform(2.0, 140.0)
        a = rng.uniform(0.3, 1.0)
        p = rng.uniform(0.0, 6.28)
        field += a * np.sin(6.28 * (fx * nx + fy * ny + p + 0.03 * phase))
    field / np.sqrt(22.0)
    field = 0.5 + 0.28 * np.tanh(field)
    n1 = value_noise(width, height, 5, 3, rng)
    n2 = value_noise(width, height, 40, 22, rng)
    field = 0.55 * field + 0.30 * n1 + 0.15 * n2
    return np.clip(field, 0.0, 1.0)


def compression_like(image, rng, strength=1.0, block=8):
    """Deterministic block/quantisation/ringing artifacts for low inputs."""
    h, w = image.shape[:2]
    out = image.copy()
    # Block DC bias and mild quantisation.
    for by in range(0, h, block):
        for bx in range(0, w, block):
            patch = out[by:by + block, bx:bx + block]
            if patch.size == 0:
                continue
            mean = patch.mean(axis=(0, 1), keepdims=True)
            bias = rng.uniform(-1.0, 1.0, size=(1, 1, 3)).astype(np.float32)
            patch[:] = (1.0 - 0.28 * strength) * patch + \
                0.28 * strength * mean + 0.025 * strength * bias
    levels = max(3.0, 22.0 / max(0.3, strength))
    out = np.round(out * levels) / levels
    # Ringing/overshoot near strong edges: unsharp mask on luma.
    luma = out[..., 0] * 0.2126 + out[..., 1] * 0.7152 + out[..., 2] * 0.0722
    blurred = gaussian_filter(luma, sigma=1.2, mode="reflect").astype(np.float32)
    ring = (luma - blurred)[..., None] * (0.35 * strength)
    out = out + ring
    # Fine block-level noise.
    noise = rng.normal(0.0, 0.012 * strength, size=out.shape).astype(np.float32)
    out += noise
    return np.clip(out, 0.0, 1.0).astype(np.float32)


def scene_noise(width, height, t, rng, artifact=False):
    field = continuous_noise(width, height, rng, t)
    yy, xx = np.mgrid[0:height, 0:width].astype(np.float32)
    nx = xx / width
    ny = yy / height
    phase = 2.0 * np.pi * t
    r = 0.50 + 0.45 * (field - 0.5) + 0.18 * np.sin(
        2 * np.pi * (35 * nx + 18 * ny) + phase)
    g = 0.50 + 0.45 * (field - 0.5) + 0.18 * np.cos(
        2 * np.pi * (22 * nx - 40 * ny) + 0.7 * phase)
    b = 0.50 + 0.40 * (field - 0.5) + 0.18 * np.sin(
        2 * np.pi * (55 * nx * nx + 30 * ny) + 1.3 * phase)
    image = np.clip(np.dstack([r, g, b]), 0.0, 1.0).astype(np.float32)
    if artifact:
        # Test scene: clean high target, low inputs get stronger artifacts.
        return image, None
    return image, None


def scene_blocks(width, height, t, rng):
    yy, xx = np.mgrid[0:height, 0:width].astype(np.float32)
    nx = xx / width
    ny = yy / height
    cell = 0.08
    checker = (((np.floor(nx / cell) + np.floor(ny / cell)) % 2) * 2 - 1)
    stripe = np.where(np.sin(2 * np.pi * (nx * 18 + ny * 7 + t)) > 0, 1.0, -1.0)
    base = 0.5 + 0.30 * checker * (0.6 + 0.4 * np.sin(
        2 * np.pi * (nx * 3 - ny * 2 + t)))
    base = 0.5 * base + 0.35 * stripe
    n = continuous_noise(width, height, rng, t) - 0.5
    base = np.clip(0.5 + 0.8 * (base - 0.5) + 0.45 * n, 0.0, 1.0)
    image = np.dstack([base,
                       0.6 * base + 0.4 * (0.5 + 0.5 * np.sin(
                           2 * np.pi * (nx * 11 + ny * 13 + t))),
                       0.7 * base + 0.3 * (1.0 - base)]).astype(np.float32)
    return np.clip(image, 0.0, 1.0), None


def scene_particles(width, height, t, rng):
    image = rgb_image(background(width, height, rng, dark=True))
    overlay = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    draw = ImageDraw.Draw(overlay)
    s = height / 720.0
    # Smoke/translucent puffs.
    for i in range(55):
        x = (rng.uniform(0.02, 0.98) + 0.08 * np.sin(t * 2 + i * 0.7)) * width
        y = (rng.uniform(0.05, 0.95) + 0.10 * np.cos(t * 1.7 + i)) * height
        radius = rng.uniform(0.02, 0.12) * height
        alpha = int(rng.uniform(12, 55))
        color = tuple(int(v) for v in rng.integers(120, 245, size=3))
        draw.ellipse([x - radius, y - radius, x + radius, y + radius],
                     fill=color + (alpha,))
    # Bright sparks and thin streaks.
    for i in range(130):
        x = (rng.uniform(0.0, 1.0) + 0.04 * np.sin(t * 4 + i)) * width
        y = (rng.uniform(0.0, 1.0) + 0.05 * np.cos(t * 3 + i * 0.3)) * height
        r = max(1.0, rng.uniform(0.6, 3.0) * s)
        alpha = int(rng.uniform(150, 255))
        color = tuple(int(v) for v in rng.integers(170, 256, size=3))
        draw.ellipse([x - r, y - r, x + r, y + r], fill=color + (alpha,))
    for i in range(26):
        x = rng.uniform(0.0, 1.0) * width
        y = rng.uniform(0.0, 1.0) * height
        length = rng.uniform(0.03, 0.12) * height
        draw.line([(x, y), (x + 0.01 * width, y + length)],
                  fill=(210, 230, 255, int(rng.uniform(30, 90))),
                  width=max(1, int(2 * s)))
    # A few opaque dark silhouettes for edge contrast.
    for i in range(8):
        x = rng.uniform(0.1, 0.9) * width
        y = rng.uniform(0.1, 0.9) * height
        r = rng.uniform(0.02, 0.06) * height
        draw.ellipse([x - r, y - r, x + r, y + r], fill=(8, 8, 12, 255))
    image = composite_overlay(image, overlay)
    return float_image(image), None


def scene_freq(width, height, t, rng):
    yy, xx = np.mgrid[0:height, 0:width].astype(np.float32)
    nx = xx / width
    ny = yy / height
    p = rng.uniform(0.0, 6.28, size=8)
    phase = 2 * np.pi * t
    r = 0.5 + 0.22 * np.sin(2 * np.pi * (8 * nx + 2 * t) + p[0]) + \
        0.18 * np.sin(2 * np.pi * (26 * ny + 3 * nx) + p[1] + phase * 0.5)
    g = 0.5 + 0.22 * np.cos(2 * np.pi * (12 * ny - 5 * nx) + p[2]) + \
        0.18 * np.sin(2 * np.pi * (48 * nx + 10 * ny) + p[3] + phase)
    b = 0.5 + 0.25 * np.sin(2 * np.pi * (70 * nx * nx + 35 * ny * ny) +
                           p[4] + phase * 0.6) + \
        0.15 * np.cos(2 * np.pi * (90 * nx - 40 * ny) + p[5])
    # Zone plate / chirp in the centre.
    cx = nx - 0.5
    cy = ny - 0.5
    chirp = np.sin(2 * np.pi * (110 * (cx * cx + cy * cy)) + p[6] + phase)
    r = 0.5 + 0.35 * (r - 0.5) + 0.18 * chirp
    g = 0.5 + 0.35 * (g - 0.5) + 0.18 * np.sin(chirp * 1.3 + p[7])
    b = 0.5 + 0.35 * (b - 0.5) - 0.18 * chirp
    image = np.clip(np.dstack([r, g, b]), 0.0, 1.0).astype(np.float32)
    return image, None


def scene_stripes(width, height, t, rng):
    yy, xx = np.mgrid[0:height, 0:width].astype(np.float32)
    nx = xx / width
    ny = yy / height
    stripes = np.where(np.sin(2 * np.pi * (nx * 22 + ny * 9 + t * 0.5)) > 0,
                       1.0, 0.0)
    blocks = (((np.floor(nx * 9) + np.floor(ny * 5)) % 2) * 2 - 1)
    base = 0.55 * stripes + 0.45 * (0.5 + 0.5 * blocks)
    noise = continuous_noise(width, height, rng, t) - 0.5
    base = np.clip(0.5 + 0.9 * (base - 0.5) + 0.35 * noise, 0.0, 1.0)
    image = np.dstack([base, np.roll(base, 1, axis=1), 1.0 - base])
    return np.clip(image, 0.0, 1.0), None


NEW_RENDERERS = {
    "text": scene_text,
    "glyph_grid": scene_glyph_grid,
    "hud": scene_hud,
    "thin": scene_thin,
    "hard": scene_hard,
    "noise": lambda w, h, t, rng: scene_noise(w, h, t, rng),
    "blocks": scene_blocks,
    "particles": scene_particles,
    "freq": scene_freq,
    "blocks_mild": scene_blocks,
    "blocks_strong": scene_blocks,
    "stripes_artifacts": scene_stripes,
    "hard_b": scene_hard,
    "noise_b": scene_noise,
    "particles_b": scene_particles,
    "freq_b": scene_freq,
    "thin_b": scene_thin,
    "glyph_grid_b": lambda w, h, t, rng: scene_glyph_grid(
        w, h, t, rng, cols=8, rows=5),
    "hud_b": scene_hud,
    "text_b": scene_text,
}


def legacy_mask(scene, width, height, t):
    mask = Image.new("L", (width, height), 0)
    draw = ImageDraw.Draw(mask)
    sx, sy = width / 1280.0, height / 720.0
    # Static HUD text panel and health bar drawn by gen_frames.render.
    draw.rectangle([18 * sx, 18 * sy, 436 * sx, 64 * sy], fill=255)
    draw.rectangle([width - 264 * sx, height - 52 * sy,
                    width - 16 * sx, height - 18 * sy], fill=255)
    if scene == "ghost":
        x = (1040 + 40 * t) * sx
        y = (180 - 50 * t) * sy
        draw.rectangle([x - 8 * sx, y - 8 * sy,
                        x + 100 * sx, y + 36 * sy], fill=255)
    return mask


def render_frame(scene, t, width, height, seed):
    """Return (low_rgb, high_rgb, ui_mask_image_or_None) at width x height."""
    high_w, high_h = width, height
    low_w, low_h = max(1, width // 2), max(1, height // 2)
    if scene in LEGACY:
        rng = np.random.default_rng(seed)
        high = render_legacy(scene, t, high_w, high_h, rng)
        high_img = rgb_image(high)
        low_img = high_img.resize((low_w, low_h), RESAMPLE.LANCZOS)
        mask = legacy_mask(scene, high_w, high_h, t)
        return low_img, high_img, mask

    renderer = NEW_RENDERERS[scene]
    rng = np.random.default_rng(seed)
    high, mask = renderer(high_w, high_h, t, rng)
    high_img = rgb_image(high)
    # Low frames are consistent observations of the same high frame. For the
    # noise/compression scenes, deterministic block/ringing artifacts are
    # added to the low input while the high target stays clean.
    low_img = high_img.resize((low_w, low_h), RESAMPLE.LANCZOS)
    if scene in ARTIFACT_STRENGTH:
        low = float_image(low_img)
        low = compression_like(
            low, np.random.default_rng(seed + 7001),
            strength=ARTIFACT_STRENGTH[scene], block=8)
        low_img = rgb_image(low)
    return low_img, high_img, mask


def parse_size(value):
    try:
        width, height = value.lower().split("x", 1)
        width, height = int(width), int(height)
    except ValueError as error:
        raise argparse.ArgumentTypeError("expected WIDTHxHEIGHT") from error
    if width <= 0 or height <= 0 or width % 2 or height % 2:
        raise argparse.ArgumentTypeError(
            "dimensions must be positive and even")
    return width, height


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--frames", type=int, default=16,
                        help="Frames per scene.")
    parser.add_argument("--high", type=parse_size, default=(1280, 720),
                        help="High-resolution size, e.g. 1280x720.")
    parser.add_argument("--scale", type=int, choices=(2, 3, 4), default=2)
    parser.add_argument("--seed", type=int, default=1234)
    parser.add_argument("--scenes", default="",
                        help="Optional comma-separated subset of scenes.")
    parser.add_argument("--gate-extra", action="store_true",
                        help="Generate the gate-abstention training variants.")
    args = parser.parse_args()
    if args.frames < 1:
        raise SystemExit("--frames must be positive")
    if args.scale != 2:
        raise SystemExit(
            "the expanded synthetic generator currently supports --scale 2")
    high_w, high_h = args.high
    if high_w % args.scale or high_h % args.scale:
        raise SystemExit("--high dimensions must be divisible by --scale")
    scenes = EXTRA_SCENES if args.gate_extra else SCENES
    if args.scenes:
        requested = tuple(part.strip() for part in args.scenes.split(",")
                          if part.strip())
        missing = [name for name in requested if name not in SPLITS]
        if missing:
            raise SystemExit("unknown scene(s): " + ", ".join(missing))
        scenes = requested
    low_w, low_h = high_w // args.scale, high_h // args.scale

    high_root = args.out / "high"
    low_root = args.out / "low"
    mask_root = args.out / "masks"
    items = []
    for scene_index, scene in enumerate(scenes):
        split = SPLITS[scene]
        scene_high = high_root / "synthetic" / scene
        scene_low = low_root / "synthetic" / scene
        scene_mask = mask_root / "synthetic" / scene
        scene_high.mkdir(parents=True, exist_ok=True)
        scene_low.mkdir(parents=True, exist_ok=True)
        has_mask = False
        for frame in range(args.frames):
            t = 0.5 if args.frames == 1 else frame / (args.frames - 1)
            seed = args.seed + scene_index * 100003 + frame * 17
            low_img, high_img, mask = render_frame(
                scene, t, high_w, high_h, seed)
            name = f"{frame:04d}.png"
            high_path = scene_high / name
            low_path = scene_low / name
            high_img.save(high_path)
            low_img.save(low_path)
            item = {
                "name": f"synthetic/{scene}/{frame:04d}",
                "game": "synthetic-v2",
                "scene": scene,
                "split": split,
                "low": str(low_path.relative_to(args.out)),
                "high": str(high_path.relative_to(args.out)),
                "fps": 60,
                "hdr": False,
            }
            if mask is not None and mask.getbbox() is not None:
                scene_mask.mkdir(parents=True, exist_ok=True)
                mask_path = scene_mask / name
                mask.save(mask_path)
                item["ui_mask"] = str(mask_path.relative_to(args.out))
                has_mask = True
            items.append(item)
        print(f"{scene}: {args.frames} pair(s) [{split}]"
              + (" + mask" if has_mask else ""), flush=True)

    manifest = {
        "name": "synthetic-scaler-lab-v2",
        "license": "MIT (procedural generator and generated pixels)",
        "scale": 2,
        "high": f"{high_w}x{high_h}",
        "low": f"{low_w}x{low_h}",
        "items": items,
    }
    (args.out / "dataset.json").write_text(
        json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"{len(items)} pair(s), manifest {args.out / 'dataset.json'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
