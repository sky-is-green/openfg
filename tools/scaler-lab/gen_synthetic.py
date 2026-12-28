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
and high contrast. `--stylized` optionally adds seven procedural
stylized/natural training scenes (meadow, rocks, forest, dusk, town, foliage
and stylized HUD); `--ui` adds dark/light UI menu scenes and a thin-motion
scene (20 training scenes total with both flags). The split is by scene name.

Example:

    python3 tools/scaler-lab/gen_synthetic.py \
      --out /tmp/openfg-synthetic-v2 --frames 16 --high 1280x720
"""

import argparse
import colorsys
import json
import math
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont
from scipy.ndimage import gaussian_filter

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "testdata"))
from gen_frames import render as render_legacy  # noqa: E402

sys.path.insert(0, str(Path(__file__).resolve().parent))
import synthetic_v5  # noqa: E402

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
    # Procedural stylized/natural training scenes (optional via --stylized).
    "stylized_meadow": "train",
    "stylized_rocks": "train",
    "stylized_forest": "train",
    "stylized_dusk": "train",
    "stylized_town": "train",
    "stylized_foliage": "train",
    "stylized_hud": "train",
    # UI/thin-motion v4 training scenes (optional via --ui).
    "ui_dark": "train",
    "ui_light": "train",
    "thin_motion": "train",
    # Hard procedural vector-glyph UI scenes (optional via --scenes).
    "hard_ui_dark": "train",
    "hard_ui_neon": "train",
}
SPLITS.update(synthetic_v5.V5_SPLITS)
V5_SCENES = synthetic_v5.V5_SCENES
V5_RENDERERS = synthetic_v5.RENDERERS

LEGACY = {"pan", "occlude", "zoom", "static", "ghost"}
EXTRA_SCENES = (
    "blocks_mild", "blocks_strong", "stripes_artifacts", "hard_b", "noise_b",
    "particles_b", "freq_b", "thin_b", "glyph_grid_b", "hud_b", "text_b",
)
STYLIZED_SCENES = (
    "stylized_meadow", "stylized_rocks", "stylized_forest", "stylized_dusk",
    "stylized_town", "stylized_foliage", "stylized_hud",
)
UI_SCENES = ("ui_dark", "ui_light", "thin_motion")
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



def _hsv_rgb(h, s, v):
    r, g, b = colorsys.hsv_to_rgb(h % 1.0, max(0.0, min(1.0, s)),
                                   max(0.0, min(1.0, v)))
    return (int(round(r * 255)), int(round(g * 255)), int(round(b * 255)))


def _stylized_palette(rng):
    themes = [
        # purple/pink alpine, greens, snow
        (0.78, 0.72, 0.30, 0.55),
        # teal/cyan coast, warm rocks
        (0.52, 0.55, 0.16, 0.62),
        # sunset orange/purple, dark green
        (0.04, 0.80, 0.32, 0.48),
        # green forest, earth/stone
        (0.33, 0.45, 0.22, 0.42),
        # cool blue dusk, violet rocks
        (0.62, 0.78, 0.26, 0.50),
    ]
    base = themes[int(rng.integers(len(themes)))]
    jitter = lambda x: (x + rng.uniform(-0.045, 0.045)) % 1.0
    h_sky, h_rock, h_grass, sat = base
    return {
        "sky_top": _hsv_rgb(jitter(h_sky), sat * 0.85, 0.52),
        "sky_bottom": _hsv_rgb(jitter(h_sky + 0.10), sat * 0.55, 0.92),
        "sun": _hsv_rgb(jitter(0.11), 0.48, 1.0),
        "cloud": _hsv_rgb(jitter(h_sky + 0.03), 0.22, 0.98),
        "mount_far": _hsv_rgb(jitter(h_rock + 0.08), sat * 0.7, 0.46),
        "mount": _hsv_rgb(jitter(h_rock), sat * 0.8, 0.62),
        "mount_dark": _hsv_rgb(jitter(h_rock - 0.04), sat * 0.85, 0.38),
        "snow": _hsv_rgb(jitter(h_sky + 0.02), 0.08, 0.98),
        "tree": _hsv_rgb(jitter(h_grass + 0.03), 0.62, 0.33),
        "tree_light": _hsv_rgb(jitter(h_grass - 0.03), 0.58, 0.46),
        "leaf": _hsv_rgb(jitter(h_grass), 0.62, 0.52),
        "leaf_bright": _hsv_rgb(jitter(h_grass - 0.06), 0.62, 0.72),
        "grass": _hsv_rgb(jitter(h_grass), 0.58, 0.44),
        "grass_dark": _hsv_rgb(jitter(h_grass - 0.03), 0.62, 0.28),
        "grass_light": _hsv_rgb(jitter(h_grass + 0.04), 0.52, 0.68),
        "rock": _hsv_rgb(jitter(h_rock), sat * 0.74, 0.62),
        "rock_light": _hsv_rgb(jitter(h_rock - 0.02), sat * 0.62, 0.78),
        "rock_dark": _hsv_rgb(jitter(h_rock + 0.04), sat * 0.8, 0.40),
        "outline": _hsv_rgb(jitter(h_rock + 0.55), 0.45, 0.14),
        "accent": _hsv_rgb(jitter(h_grass + 0.45), 0.72, 0.95),
        "water": _hsv_rgb(jitter(h_sky - 0.06), sat * 0.8, 0.58),
        "wood": _hsv_rgb(jitter(0.08), 0.42, 0.52),
        "roof": _hsv_rgb(jitter(h_rock + 0.20), sat * 0.72, 0.52),
    }


def _sky_image(width, height, palette):
    yy = np.linspace(0.0, 1.0, height, dtype=np.float32)[:, None, None]
    top = np.asarray(palette["sky_top"], dtype=np.float32)[None, None, :]
    bottom = np.asarray(palette["sky_bottom"], dtype=np.float32)[None, None, :]
    image = np.broadcast_to(top * (1.0 - yy) + bottom * yy,
                            (height, width, 3)).astype(np.float32)
    return rgb_image(image / 255.0)


def _mountain_range(draw, width, height, base_y, amplitude, peaks,
                    rng, palette, color, snow=True, outline=True,
                    snow_scale=1.0):
    xs = np.linspace(-0.03 * width, 1.03 * width, peaks * 2 + 2)
    pts = []
    for i, x in enumerate(xs):
        if i in (0, len(xs) - 1):
            y = base_y
        elif i % 2 == 1:
            y = base_y - amplitude * rng.uniform(0.65, 1.15)
        else:
            y = base_y - amplitude * rng.uniform(0.10, 0.35)
        x += rng.uniform(-0.015, 0.015) * width
        pts.append((float(x), float(y)))
    polygon = [(0.0, float(height))] + pts + [(float(width), float(height))]
    draw.polygon(polygon, fill=color,
                 outline=palette["outline"] if outline else None)
    if snow:
        s = height / 720.0 * snow_scale
        for i in range(1, len(pts) - 1, 2):
            x, y = pts[i]
            half = width * rng.uniform(0.035, 0.075)
            drop = amplitude * rng.uniform(0.35, 0.68)
            cap = [
                (x - half, y + drop),
                (x - half * 0.65, y + drop * 0.42),
                (x - half * 0.25, y + rng.uniform(0.03, 0.12) * height),
                (x, y - 0.01 * height),
                (x + half * 0.22, y + rng.uniform(0.05, 0.16) * height),
                (x + half * 0.58, y + drop * 0.50),
                (x + half, y + drop * 0.9),
                (x + half * 0.25, y + drop * 0.72),
                (x - half * 0.10, y + drop * 1.05),
                (x - half * 0.55, y + drop * 0.70),
            ]
            draw.polygon(cap, fill=palette["snow"])
        # A few dark facet lines on the mountain body.
        for i in range(1, len(pts) - 1, 2):
            x, y = pts[i]
            if rng.random() < 0.7:
                draw.line([(x, y), (x + rng.uniform(-0.05, 0.05) * width,
                                    base_y + rng.uniform(0.0, 0.08) * height)],
                          fill=palette["mount_dark"],
                          width=max(1, int(2 * s)))


def _conifer(draw, x, base_y, tree_h, tree_w, palette, rng, outline=True):
    s = tree_h / 100.0
    trunk_w = max(2.0, tree_w * 0.12)
    trunk_h = tree_h * 0.28
    draw.rectangle([x - trunk_w / 2, base_y - trunk_h,
                    x + trunk_w / 2, base_y], fill=palette["wood"])
    layers = int(rng.integers(3, 5))
    for i in range(layers):
        frac = i / max(1, layers - 1)
        y_top = base_y - trunk_h - tree_h * (0.26 + 0.62 * (1.0 - frac))
        y_bot = base_y - trunk_h - tree_h * (0.08 + 0.42 * (1.0 - frac))
        half = tree_w * (0.18 + 0.38 * (1.0 - frac))
        color = palette["tree_light"] if i % 2 else palette["tree"]
        tri = [(x, y_top), (x + half, y_bot), (x - half, y_bot)]
        draw.polygon(tri, fill=color,
                     outline=palette["outline"] if outline else None)
        if rng.random() < 0.35:
            draw.line([(x, y_top), (x - half * 0.35, y_bot)],
                      fill=palette["tree_light"], width=1)


def _boulder(draw, x, y, bw, bh, palette, rng, outline=True):
    n = int(rng.integers(5, 8))
    angles = np.linspace(math.pi, 2.0 * math.pi, n)
    pts = []
    for a in angles:
        r = rng.uniform(0.78, 1.10)
        pts.append((x + math.cos(a) * bw * 0.5 * r,
                    y + math.sin(a) * bh * r))
    pts += [(x + bw * 0.5, y + bh * 0.42),
            (x + bw * 0.25, y + bh * 0.55),
            (x - bw * 0.18, y + bh * 0.50),
            (x - bw * 0.5, y + bh * 0.38)]
    draw.polygon(pts, fill=palette["rock"],
                 outline=palette["outline"] if outline else None)
    # Light top facet + dark side facet.
    top = [(x - bw * 0.36, y + bh * 0.20),
           (x - bw * 0.12, y + bh * 0.04),
           (x + bw * 0.20, y + bh * 0.08),
           (x + bw * 0.38, y + bh * 0.26),
           (x + bw * 0.05, y + bh * 0.38),
           (x - bw * 0.20, y + bh * 0.33)]
    draw.polygon(top, fill=palette["rock_light"])
    if rng.random() < 0.6:
        snow = [(x - bw * 0.28, y + bh * 0.13),
                (x - bw * 0.05, y + bh * 0.0),
                (x + bw * 0.23, y + bh * 0.10),
                (x + bw * 0.10, y + bh * 0.22),
                (x - bw * 0.15, y + bh * 0.24)]
        draw.polygon(snow, fill=palette["snow"])
    side = [(x + bw * 0.18, y + bh * 0.30),
            (x + bw * 0.5, y + bh * 0.36),
            (x + bw * 0.5, y + bh * 0.58),
            (x + bw * 0.28, y + bh * 0.60),
            (x + bw * 0.10, y + bh * 0.48)]
    draw.polygon(side, fill=palette["rock_dark"])


def _grass_blades(draw, width, y0, y1, palette, rng, count, scale):
    colors = [palette["grass"], palette["grass_dark"],
              palette["grass_light"], palette["leaf"]]
    for _ in range(count):
        x = rng.uniform(0.0, width)
        y = rng.uniform(y0, y1)
        length = rng.uniform(7.0, 24.0) * scale
        lean = rng.uniform(-0.65, 0.65) * length
        color = colors[int(rng.integers(len(colors)))]
        draw.line([(x, y), (x + lean, y - length)], fill=color,
                  width=max(1, int(round(rng.uniform(1.0, 2.6) * scale))))


def _clouds(overlay_draw, width, height, palette, rng, count=5):
    for _ in range(count):
        cx = rng.uniform(0.05, 0.95) * width
        cy = rng.uniform(0.04, 0.36) * height
        cw = rng.uniform(0.10, 0.24) * width
        ch = rng.uniform(0.025, 0.06) * height
        alpha = int(rng.uniform(145, 225))
        col = palette["cloud"] + (alpha,)
        for j in range(int(rng.integers(3, 6))):
            dx = (j - 2) * cw * 0.24
            dy = rng.uniform(-0.25, 0.25) * ch
            ew = cw * rng.uniform(0.42, 0.72)
            eh = ch * rng.uniform(0.55, 0.95)
            overlay_draw.ellipse([cx + dx - ew, cy + dy - eh,
                                  cx + dx + ew, cy + dy + eh], fill=col)


def _finish_stylized(image, width, height, rng, grain=0.025):
    arr = float_image(image)
    if grain > 0:
        n = value_noise(width, height, 48, 27, rng).astype(np.float32) - 0.5
        arr = np.clip(arr + n[..., None] * grain, 0.0, 1.0)
    return arr


def scene_stylized_meadow(width, height, t, rng):
    pal = _stylized_palette(rng)
    image = _sky_image(width, height, pal)
    s = height / 720.0
    lw = max(1, int(round(2.0 * s)))
    overlay = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    odraw = ImageDraw.Draw(overlay)
    # Sun/haze.
    sun_x = rng.uniform(0.10, 0.90) * width
    sun_y = rng.uniform(0.10, 0.32) * height
    sun_r = rng.uniform(0.045, 0.085) * height
    odraw.ellipse([sun_x - sun_r * 2.2, sun_y - sun_r * 2.2,
                   sun_x + sun_r * 2.2, sun_y + sun_r * 2.2],
                  fill=pal["sun"] + (28,))
    odraw.ellipse([sun_x - sun_r, sun_y - sun_r,
                   sun_x + sun_r, sun_y + sun_r], fill=pal["sun"] + (230,))
    _clouds(odraw, width, height, pal, rng, int(rng.integers(4, 8)))
    image = composite_overlay(image, overlay)
    draw = ImageDraw.Draw(image)
    horizon = rng.uniform(0.42, 0.56) * height
    _mountain_range(draw, width, height, horizon, height * rng.uniform(0.16, 0.25),
                    int(rng.integers(4, 7)), rng, pal, pal["mount_far"],
                    snow=True, snow_scale=0.8)
    _mountain_range(draw, width, height, horizon + height * 0.05,
                    height * rng.uniform(0.10, 0.17), int(rng.integers(3, 6)),
                    rng, pal, pal["mount"], snow=(rng.random() < 0.4))
    # Midground tree line.
    tree_base = horizon + height * rng.uniform(0.05, 0.10)
    for i in range(int(rng.integers(8, 16))):
        x = rng.uniform(0.0, 1.0) * width
        th = height * rng.uniform(0.10, 0.24)
        tw = th * rng.uniform(0.32, 0.50)
        _conifer(draw, x, tree_base + rng.uniform(-0.02, 0.03) * height,
                 th, tw, pal, rng, outline=(rng.random() < 0.7))
    # Rolling grass/ground.
    ground_top = height * rng.uniform(0.60, 0.68)
    pts = [(0, height), (0, ground_top)]
    for i in range(1, 9):
        x = i / 8.0 * width
        y = ground_top + math.sin(i * 1.3 + t * 2 + rng.random() * 0.2) * height * 0.035
        pts.append((x, y))
    pts.append((width, height))
    draw.polygon(pts, fill=pal["grass"])
    # Rolling lighter patch and stone path/foreground.
    mid = tall = height * rng.uniform(0.72, 0.80)
    draw.ellipse([-0.15 * width, mid, 0.65 * width, height * 1.25],
                 fill=pal["grass_dark"])
    draw.ellipse([0.55 * width, mid + 0.03 * height, 1.25 * width,
                  height * 1.35], fill=pal["grass_light"])
    # Stylized path/ledge.
    if rng.random() < 0.75:
        px = rng.uniform(0.0, 0.5) * width
        path = [(px, height), (px + width * 0.34, height),
                (px + width * 0.50, height * 0.72),
                (px + width * 0.37, height * 0.68),
                (px + width * 0.18, height * 0.80)]
        draw.polygon(path, fill=pal["rock_light"],
                     outline=pal["outline"])
    # Foreground boulders and foliage.
    for i in range(int(rng.integers(2, 6))):
        bw = width * rng.uniform(0.06, 0.16)
        bh = height * rng.uniform(0.06, 0.14)
        _boulder(draw, rng.uniform(0.02, 0.98) * width,
                 rng.uniform(0.72, 0.92) * height, bw, bh, pal, rng)
    _grass_blades(draw, width, height * 0.68, height * 0.98, pal, rng,
                  int(rng.integers(450, 800)), s)
    # Small flowers/accent dots.
    for _ in range(int(rng.integers(25, 90))):
        x = rng.uniform(0.0, 1.0) * width
        y = rng.uniform(0.68, 0.98) * height
        r = rng.uniform(1.5, 4.0) * s
        col = pal["accent"] if rng.random() < 0.6 else pal["snow"]
        draw.ellipse([x - r, y - r, x + r, y + r], fill=col)
    out = _finish_stylized(image, width, height, rng)
    return out, None


def scene_stylized_rocks(width, height, t, rng):
    pal = _stylized_palette(rng)
    image = _sky_image(width, height, pal)
    s = height / 720.0
    overlay = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    _clouds(ImageDraw.Draw(overlay), width, height, pal, rng, 3)
    image = composite_overlay(image, overlay)
    draw = ImageDraw.Draw(image)
    # Cliff/rock wall layers.
    for layer, (ybase, count, scale) in enumerate([
        (0.42, 7, 0.28), (0.56, 6, 0.36), (0.72, 5, 0.46),
    ]):
        for i in range(count):
            x = (i + 0.5 + rng.uniform(-0.25, 0.25)) / count * width
            bw = width * rng.uniform(0.16, 0.30) * (scale / 0.30)
            bh = height * rng.uniform(0.18, 0.34) * (scale / 0.30)
            _boulder(draw, x, ybase * height + rng.uniform(-0.08, 0.12) * height,
                     bw, bh, pal, rng, outline=(layer != 0 or rng.random() < 0.5))
            # Color variant by re-tinting overlay not needed; varied geometry helps.
    # Moss / ivy hanging.
    for i in range(int(rng.integers(4, 9))):
        x = rng.uniform(0.0, 1.0) * width
        y0 = rng.uniform(0.15, 0.55) * height
        segs = int(rng.integers(2, 5))
        for j in range(segs):
            y1 = y0 + (j + 1) * rng.uniform(0.04, 0.08) * height
            dx = rng.uniform(-0.03, 0.03) * width
            draw.line([(x, y0), (x + dx, y1)], fill=pal["grass_dark"],
                      width=max(2, int(4 * s)))
            x += dx
            y0 = y1
        for j in range(8):
            x2 = x + rng.uniform(-0.025, 0.025) * width
            y2 = y0 - rng.uniform(0.0, 0.10) * height
            r = rng.uniform(4, 11) * s
            draw.ellipse([x2 - r, y2 - r, x2 + r, y2 + r],
                         fill=pal["leaf"] if j % 2 else pal["leaf_bright"])
    # Foreground ledge and grass.
    ledge = rng.uniform(0.78, 0.86) * height
    draw.polygon([(0, height), (0, ledge), (width * 0.18, ledge - 0.04 * height),
                  (width * 0.55, ledge + 0.035 * height),
                  (width * 0.82, ledge - 0.03 * height), (width, ledge),
                  (width, height)], fill=pal["grass_dark"])
    _grass_blades(draw, width, ledge, height, pal, rng,
                  int(rng.integers(350, 600)), s)
    for _ in range(int(rng.integers(10, 35))):
        x = rng.uniform(0, width); y = rng.uniform(ledge, height)
        r = rng.uniform(2, 5) * s
        draw.ellipse([x - r, y - r, x + r, y + r],
                     fill=pal["accent"] if rng.random() < 0.5 else pal["snow"])
    return _finish_stylized(image, width, height, rng), None


def scene_stylized_forest(width, height, t, rng):
    pal = _stylized_palette(rng)
    yy = np.linspace(0.0, 1.0, height, dtype=np.float32)[:, None, None]
    top = np.asarray(pal["sky_top"], dtype=np.float32)[None, None, :]
    bottom = np.asarray(pal["tree"], dtype=np.float32)[None, None, :]
    image = rgb_image(np.broadcast_to(top * (1 - yy) * 0.7 + bottom * yy * 0.9,
                                      (height, width, 3)) / 255.0)
    draw = ImageDraw.Draw(image)
    s = height / 720.0
    # Light shafts from upper left/right.
    overlay = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    odraw = ImageDraw.Draw(overlay)
    for i in range(int(rng.integers(2, 5))):
        x = rng.uniform(0.05, 0.95) * width
        w = rng.uniform(0.05, 0.16) * width
        odraw.polygon([(x, 0), (x + w, 0), (x + w * 2.8 + 0.1 * width, height),
                       (x + w * 1.2, height)], fill=pal["sun"] + (18,))
    image = composite_overlay(image, overlay)
    draw = ImageDraw.Draw(image)
    # Background canopy.
    for _ in range(int(rng.integers(30, 55))):
        x = rng.uniform(-0.1, 1.1) * width
        y = rng.uniform(-0.05, 0.35) * height
        r = rng.uniform(0.05, 0.15) * height
        col = pal["tree"] if rng.random() < 0.55 else pal["leaf"]
        draw.ellipse([x - r * 1.5, y - r, x + r * 1.5, y + r], fill=col)
    # Trunks at depth.
    for i in range(int(rng.integers(8, 16))):
        x = rng.uniform(0.0, 1.0) * width
        tw = width * rng.uniform(0.014, 0.045)
        col = pal["wood"] if rng.random() < 0.5 else pal["rock_dark"]
        draw.polygon([(x - tw * 0.5, 0), (x + tw * 0.5, 0),
                      (x + tw * 0.7, height), (x - tw * 0.7, height)],
                     fill=col, outline=pal["outline"])
        # Branches.
        for _ in range(int(rng.integers(2, 5))):
            by = rng.uniform(0.15, 0.65) * height
            side = -1 if rng.random() < 0.5 else 1
            draw.line([(x, by), (x + side * rng.uniform(0.06, 0.16) * width,
                                 by - rng.uniform(0.02, 0.10) * height)],
                      fill=col, width=max(2, int(tw * 0.35)))
    # Midground ferns/leaves.
    for _ in range(int(rng.integers(35, 70))):
        x = rng.uniform(0, width); y = rng.uniform(0.45, 0.9) * height
        rx = rng.uniform(0.025, 0.075) * width
        ry = rng.uniform(0.02, 0.055) * height
        col = [pal["leaf"], pal["leaf_bright"], pal["grass_light"]][int(rng.integers(3))]
        for k in range(int(rng.integers(3, 6))):
            ox = (k - 2) * rx * 0.45
            draw.ellipse([x + ox - rx, y - ry * 0.5 + rng.uniform(-3, 3),
                          x + ox + rx, y + ry], fill=col,
                         outline=pal["outline"] if rng.random() < 0.35 else None)
    # Forest floor.
    floor_y = rng.uniform(0.76, 0.86) * height
    draw.rectangle([0, floor_y, width, height], fill=pal["grass_dark"])
    draw.ellipse([-0.2 * width, floor_y - 0.04 * height, 1.2 * width,
                  height * 1.15], fill=pal["grass"])
    _grass_blades(draw, width, floor_y, height, pal, rng,
                  int(rng.integers(500, 850)), s)
    # Bright specks / firefly accents.
    for _ in range(int(rng.integers(12, 40))):
        x = rng.uniform(0, width); y = rng.uniform(0.35, 0.92) * height
        r = rng.uniform(1.5, 4.0) * s
        draw.ellipse([x - r, y - r, x + r, y + r], fill=pal["accent"])
    return _finish_stylized(image, width, height, rng), None


def scene_stylized_dusk(width, height, t, rng):
    pal = _stylized_palette(rng)
    # Warm/dusk palette override partially.
    image = _sky_image(width, height, pal)
    s = height / 720.0
    horizon = rng.uniform(0.46, 0.58) * height
    overlay = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    odraw = ImageDraw.Draw(overlay)
    sun_x = rng.uniform(0.25, 0.75) * width
    sun_y = horizon - rng.uniform(0.03, 0.12) * height
    sun_r = rng.uniform(0.06, 0.10) * height
    odraw.ellipse([sun_x - sun_r * 2.8, sun_y - sun_r * 2.8,
                   sun_x + sun_r * 2.8, sun_y + sun_r * 2.8],
                  fill=pal["sun"] + (24,))
    odraw.ellipse([sun_x - sun_r, sun_y - sun_r * 0.9,
                   sun_x + sun_r, sun_y + sun_r * 0.9],
                  fill=pal["sun"] + (240,))
    _clouds(odraw, width, height, pal, rng, int(rng.integers(3, 6)))
    image = composite_overlay(image, overlay)
    draw = ImageDraw.Draw(image)
    # Distant islands/mountains.
    _mountain_range(draw, width, height, horizon, height * rng.uniform(0.10, 0.18),
                    int(rng.integers(3, 6)), rng, pal, pal["mount_dark"],
                    snow=False)
    # Water below horizon.
    water = [(0, horizon), (width, horizon), (width, height), (0, height)]
    draw.polygon(water, fill=pal["water"])
    # Reflection stripes and sparkles.
    for _ in range(int(rng.integers(70, 140))):
        y = horizon + rng.uniform(0.0, 1.0) ** 1.4 * (height - horizon)
        x = sun_x + rng.uniform(-1, 1) * width * (0.03 + 0.35 * (y - horizon) / height)
        L = rng.uniform(0.01, 0.08) * width
        col = pal["sun"] if rng.random() < 0.55 else pal["cloud"]
        draw.line([(x - L, y), (x + L, y)], fill=col,
                  width=max(1, int(round(rng.uniform(1, 3) * s))))
    for _ in range(int(rng.integers(30, 80))):
        x = rng.uniform(0, width); y = rng.uniform(horizon, height)
        r = rng.uniform(1, 3.5) * s
        draw.ellipse([x - r, y - r, x + r, y + r],
                     fill=pal["snow"] if rng.random() < 0.6 else pal["sun"])
    # Foreground silhouette/boat/bank.
    bank_y = rng.uniform(0.82, 0.92) * height
    side = 0 if rng.random() < 0.5 else 1
    if side == 0:
        bank = [(0, height), (0, bank_y + 0.05 * height),
                (width * 0.35, bank_y), (width * 0.52, height)]
    else:
        bank = [(width, height), (width, bank_y + 0.05 * height),
                (width * 0.65, bank_y), (width * 0.48, height)]
    draw.polygon(bank, fill=pal["rock_dark"], outline=pal["outline"])
    _grass_blades(draw, width * 0.5 if side == 0 else width * 0.5,
                  bank_y - 0.02 * height, bank_y + 0.12 * height, pal, rng,
                  int(rng.integers(90, 200)), s)
    # Small silhouette boat/ruin in distance.
    if rng.random() < 0.7:
        bx = rng.uniform(0.18, 0.82) * width
        by = horizon + rng.uniform(0.04, 0.12) * height
        draw.polygon([(bx - 0.06 * width, by), (bx + 0.06 * width, by),
                      (bx + 0.035 * width, by + 0.025 * height),
                      (bx - 0.035 * width, by + 0.025 * height)],
                     fill=pal["outline"])
        draw.line([(bx, by), (bx + 0.01 * width, by - 0.11 * height)],
                  fill=pal["outline"], width=max(2, int(3 * s)))
        draw.polygon([(bx + 0.01 * width, by - 0.11 * height),
                      (bx + 0.07 * width, by - 0.05 * height),
                      (bx + 0.01 * width, by - 0.03 * height)],
                     fill=pal["snow"])
    return _finish_stylized(image, width, height, rng), None


def scene_stylized_town(width, height, t, rng):
    pal = _stylized_palette(rng)
    image = _sky_image(width, height, pal)
    s = height / 720.0
    overlay = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    _clouds(ImageDraw.Draw(overlay), width, height, pal, rng, 4)
    image = composite_overlay(image, overlay)
    draw = ImageDraw.Draw(image)
    horizon = rng.uniform(0.50, 0.60) * height
    _mountain_range(draw, width, height, horizon, height * rng.uniform(0.11, 0.20),
                    int(rng.integers(3, 6)), rng, pal, pal["mount_far"],
                    snow=False)
    # Cobblestone ground.
    ground_y = rng.uniform(0.68, 0.76) * height
    draw.rectangle([0, ground_y, width, height], fill=pal["rock_dark"])
    for row in range(10):
        y = ground_y + row * (height - ground_y) / 10.0
        for col in range(18):
            x = (col + (0.5 if row % 2 else 0)) * width / 18.0
            rw = width / 24.0
            rh = (height - ground_y) / 20.0
            colr = pal["rock"] if (row + col) % 3 else pal["rock_light"]
            draw.rounded_rectangle([x, y, x + rw, y + rh], radius=2 * s,
                                   fill=colr, outline=pal["outline"])
    # Houses across midground.
    count = int(rng.integers(4, 8))
    for i in range(count):
        x = (i + 0.5) / count * width + rng.uniform(-0.04, 0.04) * width
        bw = width * rng.uniform(0.10, 0.19)
        bh = height * rng.uniform(0.16, 0.27)
        base = ground_y + rng.uniform(-0.02, 0.03) * height
        wall = [pal["snow"], pal["rock_light"], pal["wood"], pal["leaf_bright"]][int(rng.integers(4))]
        draw.rectangle([x - bw / 2, base - bh, x + bw / 2, base],
                       fill=wall, outline=pal["outline"], width=max(1, int(2 * s)))
        roof_h = bh * rng.uniform(0.35, 0.55)
        roof = [(x - bw * 0.60, base - bh), (x, base - bh - roof_h),
                (x + bw * 0.60, base - bh)]
        draw.polygon(roof, fill=pal["roof"], outline=pal["outline"])
        # Door and windows.
        dw = bw * 0.18; dh = bh * 0.38
        dx = x + rng.uniform(-0.18, 0.18) * bw
        draw.rectangle([dx - dw / 2, base - dh, dx + dw / 2, base],
                       fill=pal["wood"], outline=pal["outline"])
        for wy in (base - bh * 0.72, base - bh * 0.45):
            for wx in (x - bw * 0.24, x + bw * 0.24):
                if rng.random() < 0.8:
                    ww = bw * 0.14; wh = bh * 0.14
                    draw.rectangle([wx - ww, wy - wh, wx + ww, wy + wh],
                                   fill=pal["accent"] if rng.random() < 0.4 else pal["sky_top"],
                                   outline=pal["outline"])
        # Chimney and smoke optional.
        if rng.random() < 0.6:
            cx = x + rng.uniform(-0.3, 0.3) * bw
            draw.rectangle([cx - bw * 0.04, base - bh - roof_h * 0.9,
                            cx + bw * 0.04, base - bh - roof_h * 0.45],
                           fill=pal["rock_dark"], outline=pal["outline"])
    # Tree/lamp/foliage foreground.
    for i in range(int(rng.integers(2, 5))):
        x = rng.uniform(0.05, 0.95) * width
        th = height * rng.uniform(0.14, 0.28)
        _conifer(draw, x, ground_y + 0.03 * height, th, th * 0.4, pal, rng)
    _grass_blades(draw, width, ground_y, height, pal, rng,
                  int(rng.integers(180, 360)), s)
    return _finish_stylized(image, width, height, rng), None


def scene_stylized_foliage(width, height, t, rng):
    pal = _stylized_palette(rng)
    s = height / 720.0
    base = np.zeros((height, width, 3), dtype=np.float32)
    base[:] = np.asarray(pal["grass_dark"], dtype=np.float32) / 255.0
    image = rgb_image(base)
    draw = ImageDraw.Draw(image)
    # Large background leaves.
    def leaf(cx, cy, length, width_, angle, color, outline=False):
        ca, sa = math.cos(angle), math.sin(angle)
        pts = []
        for u, v in ((0.0, 0.0), (0.3, -0.55), (0.7, -0.35),
                     (1.0, 0.0), (0.7, 0.35), (0.3, 0.55)):
            px = cx + ca * length * u - sa * width_ * v
            py = cy + sa * length * u + ca * width_ * v
            pts.append((px, py))
        draw.polygon(pts, fill=color,
                     outline=pal["outline"] if outline else None)
        # Mid vein.
        ex, ey = cx + ca * length, cy + sa * length
        draw.line([(cx, cy), (ex, ey)], fill=pal["grass_light"],
                  width=max(1, int(2 * s)))
    colors = [pal["leaf"], pal["leaf_bright"], pal["grass"], pal["tree_light"]]
    for i in range(int(rng.integers(90, 160))):
        x = rng.uniform(-0.05, 1.05) * width
        y = rng.uniform(-0.08, 1.08) * height
        length = rng.uniform(0.05, 0.19) * height
        width_ = length * rng.uniform(0.20, 0.38)
        angle = rng.uniform(0, 2 * math.pi)
        leaf(x, y, length, width_, angle, colors[int(rng.integers(len(colors)))],
             outline=(rng.random() < 0.45))
    # Bright small foreground grass and droplets.
    _grass_blades(draw, width, height * 0.55, height * 1.02, pal, rng,
                  int(rng.integers(220, 420)), s)
    for _ in range(int(rng.integers(25, 70))):
        x = rng.uniform(0, width); y = rng.uniform(0, height)
        r = rng.uniform(1.5, 4.5) * s
        draw.ellipse([x - r, y - r, x + r, y + r],
                     fill=pal["accent"] if rng.random() < 0.4 else pal["snow"])
    return _finish_stylized(image, width, height, rng), None


def _stylized_hud_overlay(image, width, height, t):
    overlay = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    odraw = ImageDraw.Draw(overlay)
    mask = Image.new("L", (width, height), 0)
    mdraw = ImageDraw.Draw(mask)
    s = height / 720.0
    lw = max(2, int(round(3 * s)))

    def panel(box, alpha=170):
        odraw.rectangle(box, fill=(6, 8, 14, alpha))
        mdraw.rectangle(box, fill=255)

    def text(xy, value, size, fill):
        draw = ImageDraw.Draw(image)
        draw.text(xy, value, font=load_font(size), fill=fill)
        bbox = mdraw.textbbox(xy, value, font=load_font(size))
        mdraw.rectangle(bbox, fill=255)

    x0, y0 = int(0.035 * width), int(0.055 * height)
    w0, h0 = int(0.26 * width), int(0.045 * height)
    panel([x0, y0, x0 + w0, y0 + h0])
    fill_w = int((0.55 + 0.25 * math.sin(t * 2.2)) * (w0 - 8 * s))
    odraw.rectangle([x0 + 4 * s, y0 + 4 * s, x0 + 4 * s + fill_w,
                     y0 + h0 - 4 * s], fill=(66, 205, 116, 240))
    mdraw.rectangle([x0 + 4 * s, y0 + 4 * s, x0 + 4 * s + fill_w,
                     y0 + h0 - 4 * s], fill=255)
    # Minimap.
    mx, my = int(0.83 * width), int(0.055 * height)
    ms = int(0.15 * min(width, height))
    panel([mx, my, mx + ms, my + ms], alpha=185)
    odraw.ellipse([mx + ms * 0.14, my + ms * 0.14, mx + ms * 0.86,
                   my + ms * 0.86], outline=(235, 235, 240, 230), width=lw)
    mdraw.ellipse([mx + ms * 0.14, my + ms * 0.14, mx + ms * 0.86,
                   my + ms * 0.86], outline=255, width=max(1, lw // 2))
    for i in range(5):
        a = i * 1.3 + t * 1.2
        px = mx + ms * (0.5 + 0.27 * math.cos(a))
        py = my + ms * (0.5 + 0.27 * math.sin(a))
        odraw.ellipse([px - 2 * s, py - 2 * s, px + 2 * s, py + 2 * s],
                      fill=(255, 214, 90, 255))
        mdraw.rectangle([px - 2 * s, py - 2 * s, px + 2 * s, py + 2 * s],
                        fill=255)
    # Score / subtitle.
    text((int(0.045 * width), int(0.81 * height)), "GEMS 1287",
         0.042 * height, (255, 235, 150))
    panel([int(0.04 * width), int(0.86 * height),
           int(0.54 * width), int(0.94 * height)], alpha=155)
    text((int(0.055 * width), int(0.875 * height)),
         "Objective: reach the portal", 0.035 * height, (245, 245, 250))
    # Health text over panel.
    text((x0 + 8 * s, y0 - int(0.032 * height)), "HP 100", 0.03 * height,
         (235, 240, 250))
    return composite_overlay(image, overlay), mask


def scene_stylized_hud(width, height, t, rng):
    high, _ = scene_stylized_meadow(width, height, t, rng)
    image = rgb_image(high)
    image, mask = _stylized_hud_overlay(image, width, height, t)
    return _finish_stylized(image, width, height, rng), mask



def _ui_colors(dark, rng):
    if dark:
        accent = [tuple(int(v) for v in rng.integers(80, 256, size=3))
                  for _ in range(4)]
        return {
            "bg": (8, 10, 16), "bg2": (14, 18, 28),
            "panel": (18, 21, 30), "panel2": (24, 27, 38),
            "border": (48, 54, 70), "text": (222, 226, 236),
            "dim": (128, 138, 160), "accent": accent,
            "track": (45, 50, 66), "button": (30, 34, 46),
        }
    accent = [(38, 105, 210), (30, 145, 110), (190, 80, 40),
              (125, 68, 190)]
    rng.shuffle(accent)
    return {
        "bg": (232, 234, 240), "bg2": (218, 222, 232),
        "panel": (245, 246, 250), "panel2": (228, 232, 241),
        "border": (176, 184, 202), "text": (28, 32, 44),
        "dim": (95, 104, 125), "accent": accent,
        "track": (196, 204, 220), "button": (225, 229, 239),
    }


def _draw_ui_text(image, mask, xy, text, size, fill, mask_items=True):
    draw = ImageDraw.Draw(image)
    font = load_font(size)
    draw.text(xy, text, font=font, fill=fill)
    if mask is not None and mask_items:
        mdraw = ImageDraw.Draw(mask)
        bbox = mdraw.textbbox(xy, text, font=font)
        mdraw.rectangle(bbox, fill=255)


def scene_ui(width, height, t, rng, dark=True):
    pal = _ui_colors(dark, rng)
    yy = np.linspace(0.0, 1.0, height, dtype=np.float32)[:, None, None]
    top = np.asarray(pal["bg"], dtype=np.float32)[None, None, :]
    bot = np.asarray(pal["bg2"], dtype=np.float32)[None, None, :]
    base = np.broadcast_to(top * (1 - yy) + bot * yy,
                           (height, width, 3)).copy()
    # Subtle vignette and procedural grain.
    gy, gx = np.mgrid[0:height, 0:width].astype(np.float32)
    nx = (gx / width - 0.5) * 2.0
    ny = (gy / height - 0.5) * 2.0
    vig = np.clip(1.0 - 0.22 * (nx * nx + ny * ny), 0.55, 1.0)
    noise = (value_noise(width, height, 48, 27, rng) - 0.5) * 0.045
    base = np.clip(base * vig[..., None] + noise[..., None] * 255.0, 0.0,
                   255.0)
    image = rgb_image(base / 255.0)
    draw = ImageDraw.Draw(image)
    mask = Image.new("L", (width, height), 0)
    mdraw = ImageDraw.Draw(mask)
    s = height / 720.0
    f = lambda ratio: load_font(ratio * height)
    outline_w = max(1, int(round(1.5 * s)))

    def panel(box, fill=None, outline=True, mask_panel=True):
        fill = fill or pal["panel"]
        draw.rectangle(box, fill=fill,
                       outline=pal["border"] if outline else None,
                       width=outline_w)
        if mask_panel:
            mdraw.rectangle(box, outline=255, width=max(1, outline_w))

    # Top navigation bar with many small labels.
    nav_y = int(0.035 * height)
    nav = ["GENERAL", "DISPLAY", "AUDIO", "CONTROLS", "VIDEO", "INTERFACE"]
    nf = f(0.020)
    x = int(0.045 * width)
    for i, label in enumerate(nav):
        active = (i == (int(rng.integers(len(nav))) if t < 0.5 else
                        (i + 1) % len(nav)))
        col = pal["accent"][0] if active else pal["dim"]
        _draw_ui_text(image, mask, (x, nav_y), label, 0.020 * height, col)
        if active:
            draw.rectangle([x, nav_y + int(0.030 * height),
                            x + int(0.085 * width),
                            nav_y + int(0.033 * height)],
                           fill=pal["accent"][0])
        x += int(0.095 * width)
    draw.line([(0, int(0.078 * height)), (width, int(0.078 * height))],
              fill=pal["border"], width=outline_w)

    # Sidebar list with small boxes.
    side = [int(0.03 * width), int(0.10 * height),
            int(0.27 * width), int(0.88 * height)]
    panel(side)
    for row in range(9):
        y0 = side[1] + int(0.035 * height) + row * int(0.065 * height)
        selected = row == int((t * 3 + rng.integers(0, 2)) % 9)
        box = [side[0] + int(0.018 * width), y0,
               side[2] - int(0.018 * width), y0 + int(0.050 * height)]
        draw.rectangle(box, fill=pal["panel2"] if selected else pal["panel"],
                       outline=pal["accent"][0] if selected else pal["border"],
                       width=outline_w)
        _draw_ui_text(image, mask, (box[0] + int(0.012 * width),
                                   box[1] + int(0.012 * height)),
                      f"Option {row + 1:02d}", 0.020 * height,
                      pal["text"] if selected else pal["dim"])
        if selected:
            mdraw.rectangle(box, outline=255, width=max(1, outline_w))

    # Main settings rows: tiny labels, values, sliders and toggles.
    main_x0 = int(0.32 * width)
    main_x1 = int(0.69 * width)
    table = [main_x0, int(0.11 * height), main_x1, int(0.74 * height)]
    panel(table)
    rows = 10
    for row in range(rows):
        y0 = table[1] + int(0.025 * height) + row * int(0.058 * height)
        draw.line([(main_x0, y0 + int(0.045 * height)),
                   (main_x1, y0 + int(0.045 * height))],
                  fill=pal["border"], width=max(1, int(s)))
        label = ["Display Mode", "Resolution", "Quality", "VSync", "HDR",
                 "Framerate", "Anti-Aliasing", "Texture Detail", "Effects",
                 "Window Mode"][row]
        _draw_ui_text(image, mask, (main_x0 + int(0.018 * width), y0),
                      label, 0.021 * height, pal["text"])
        if row in (0, 1, 2, 9):
            val = ["Windowed", "1280 x 720", "High", "Borderless"][
                (row + int(rng.integers(0, 3))) % 4]
            _draw_ui_text(image, mask,
                          (main_x1 - int(0.13 * width), y0), val,
                          0.021 * height, pal["accent"][1])
        elif row in (3, 4, 8):
            # Toggle switch.
            tw = int(0.036 * width)
            tx = main_x1 - tw - int(0.025 * width)
            ty = y0 + int(0.004 * height)
            on = (row + int(t > 0.33)) % 2 == 0
            draw.rounded_rectangle(
                [tx, ty, tx + tw, ty + int(0.022 * height)],
                radius=int(0.011 * height),
                fill=pal["accent"][1] if on else pal["track"],
                outline=pal["border"], width=outline_w)
            cx = tx + tw - int(0.011 * height) if on else tx + int(0.011 * height)
            cy = ty + int(0.011 * height)
            r = int(0.009 * height)
            draw.ellipse([cx - r, cy - r, cx + r, cy + r],
                         fill=pal["text"])
            mdraw.rectangle([tx, ty, tx + tw, ty + int(0.022 * height)],
                            outline=255, width=max(1, outline_w))
        else:
            # Slider track/fill/knob.
            sx0 = main_x1 - int(0.25 * width)
            sx1 = main_x1 - int(0.025 * width)
            sy = y0 + int(0.012 * height)
            frac = 0.25 + 0.5 * ((row * 0.17 + 0.2 * np.sin(t * 2.2 + row)) % 1.0)
            draw.line([(sx0, sy), (sx1, sy)], fill=pal["track"],
                      width=max(2, int(3 * s)))
            fillx = int(sx0 + (sx1 - sx0) * frac)
            draw.line([(sx0, sy), (fillx, sy)], fill=pal["accent"][0],
                      width=max(2, int(3 * s)))
            draw.ellipse([fillx - int(4 * s), sy - int(4 * s),
                          fillx + int(4 * s), sy + int(4 * s)],
                         fill=pal["text"], outline=pal["border"])
            mdraw.rectangle([sx0, sy - int(4 * s), sx1, sy + int(4 * s)],
                            fill=255)

    # Right-side preview / info panel with bold frames and tiny values.
    right = [int(0.73 * width), int(0.11 * height),
             int(0.97 * width), int(0.74 * height)]
    panel(right)
    _draw_ui_text(image, mask, (right[0] + int(0.018 * width),
                               right[1] + int(0.022 * height)),
                  "PREVIEW / STATUS", 0.021 * height, pal["dim"])
    for i in range(4):
        bx = right[0] + int(0.025 * width)
        by = right[1] + int(0.085 * height) + i * int(0.145 * height)
        bw = int(0.16 * width); bh = int(0.085 * height)
        draw.rectangle([bx, by, bx + bw, by + bh],
                       fill=pal["panel2"], outline=pal["border"],
                       width=outline_w)
        for j in range(3):
            yy2 = by + int(0.022 * height) + j * int(0.022 * height)
            draw.line([(bx + int(0.015 * width), yy2),
                       (bx + int((0.05 + 0.03 * j) * width), yy2)],
                      fill=pal["accent"][(i + j) % 4],
                      width=max(1, int(1.5 * s)))
    # Bottom action buttons.
    bx0 = int(0.73 * width)
    by0 = int(0.82 * height)
    for i, label in enumerate(("APPLY", "CANCEL")):
        box = [bx0 + i * int(0.12 * width), by0,
               bx0 + i * int(0.12 * width) + int(0.105 * width),
               by0 + int(0.070 * height)]
        panel(box, fill=pal["button"])
        _draw_ui_text(image, mask, (box[0] + int(0.022 * width),
                                   box[1] + int(0.018 * height)), label,
                      0.023 * height,
                      pal["accent"][0] if i == 0 else pal["dim"])

    # Centered modal with a title, short text, and two buttons.
    if rng.random() < 0.85:
        mw = int(0.34 * width); mh = int(0.25 * height)
        mx = int((width - mw) * 0.5 + 0.02 * width)
        my = int((height - mh) * 0.46 + 0.02 * height * np.sin(t * 1.5))
        panel([mx, my, mx + mw, my + mh], fill=pal["panel2"])
        _draw_ui_text(image, mask, (mx + int(0.025 * width),
                                   my + int(0.022 * height)),
                      "Apply Changes?", 0.027 * height, pal["text"])
        _draw_ui_text(image, mask, (mx + int(0.025 * width),
                                   my + int(0.070 * height)),
                      "Some settings will reload.", 0.018 * height,
                      pal["dim"])
        bw = int(0.085 * width); bh = int(0.038 * height)
        for i, label in enumerate(("APPLY", "CANCEL")):
            bx = mx + int(0.045 * width) + i * int(0.115 * width)
            byy = my + mh - bh - int(0.035 * height)
            draw.rectangle([bx, byy, bx + bw, byy + bh],
                           fill=pal["button"],
                           outline=pal["accent"][0] if i == 0 else pal["border"],
                           width=outline_w)
            _draw_ui_text(image, mask, (bx + int(0.014 * width),
                                       byy + int(0.010 * height)), label,
                          0.020 * height,
                          pal["text"] if i == 0 else pal["dim"])
    # Footer hints.
    _draw_ui_text(image, mask, (int(0.04 * width), int(0.93 * height)),
                  "ESC  Back     ENTER  Select     TAB  Next", 0.020 * height,
                  pal["dim"])
    return _finish_stylized(image, width, height, rng, grain=0.0), mask


def scene_ui_dark(width, height, t, rng):
    return scene_ui(width, height, t, rng, dark=True)


def scene_ui_light(width, height, t, rng):
    return scene_ui(width, height, t, rng, dark=False)


def scene_thin_motion(width, height, t, rng):
    pal = _stylized_palette(rng)
    s = height / 720.0
    image = _sky_image(width, height, pal)
    overlay = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    draw = ImageDraw.Draw(overlay)
    # Background textured wall strips for contrast.
    for i in range(14):
        x = int((i / 13.0 + 0.02 * np.sin(t * 2 + i)) * width)
        draw.rectangle([x - 6 * s, 0, x + 6 * s, height],
                       fill=pal["mount"] + (80,))
    # Moving thin fences/wires/grass-like strands at multiple depths.
    phases = [rng.uniform(0, 6.28) for _ in range(10)]
    for layer in range(5):
        alpha = int(70 + layer * 42)
        col = (pal["snow"] if layer % 2 == 0 else pal["outline"]) + (alpha,)
        lw = max(1, int(round((1.0 + 0.55 * layer) * s)))
        amp = (8 + 12 * layer) * s
        for strand in range(int(rng.integers(9, 16))):
            x0 = rng.uniform(-0.05, 1.05) * width
            phase = phases[(layer + strand) % len(phases)]
            points = []
            for j in range(15):
                u = j / 14.0
                x = x0 + u * width * (0.25 + 0.12 * layer) + \
                    0.12 * width * np.sin(t * 2.5 + phase)
                y = height * (0.18 + 0.75 * u) + \
                    amp * np.sin(6.0 * u + phase + t * 4.0) * (0.4 + 0.5 * u)
                points.append((x, y))
            # Slight motion ghost trail.
            ghost = pal["snow"] + (max(18, alpha // 4),)
            draw.line([(px - 4 * s, py) for px, py in points],
                      fill=ghost, width=lw)
            draw.line(points, fill=col, width=lw)
    # Sharp foreground strands and tiny bright knots.
    for i in range(int(rng.integers(70, 130))):
        x = rng.uniform(0, 1) * width
        y = rng.uniform(0.25, 1.0) * height
        length = rng.uniform(0.05, 0.18) * height
        lean = rng.uniform(-0.08, 0.08) * width + 0.04 * width * np.sin(t * 3 + i)
        col = [pal["grass_light"], pal["snow"], pal["accent"], pal["leaf_bright"]][i % 4]
        draw.line([(x, y), (x + lean, y - length)],
                  fill=col + (220,), width=max(1, int(round(rng.uniform(1, 2.5) * s))))
    for _ in range(int(rng.integers(35, 85))):
        x = rng.uniform(0, width); y = rng.uniform(0, height)
        r = rng.uniform(1.5, 4.0) * s
        col = pal["accent"] if rng.random() < 0.5 else pal["snow"]
        draw.ellipse([x - r, y - r, x + r, y + r], fill=col + (230,))
    image = composite_overlay(image, overlay)
    # Slight forward motion blur / softened haze only on the moving overlay
    # effect is represented by the ghost strokes; base stays crisp.
    return np.clip(float_image(image) * 1.05, 0.0, 1.0), None



def _vector_glyph(draw, x, y, w, h, rng, color, width=2):
    """A random glyph-like vector stroke pattern (no font dependency)."""
    kind = int(rng.integers(5))
    if kind == 0:
        # angular polyline glyph
        pts = [(x, y + h * rng.uniform(0, 1))]
        for i in range(1, 5):
            pts.append((x + w * i / 4.0,
                        y + h * rng.choice([0.0, 0.25, 0.5, 0.75, 1.0])))
        draw.line(pts, fill=color, width=width)
    elif kind == 1:
        # box/bracket glyph
        draw.rectangle([x, y, x + w, y + h], outline=color, width=width)
        draw.line([(x + w * 0.25, y + h * 0.5),
                   (x + w * 0.75, y + h * 0.5)], fill=color, width=width)
    elif kind == 2:
        # circular glyph with slash
        draw.ellipse([x, y, x + w, y + h], outline=color, width=width)
        draw.line([(x + w * 0.15, y + h * 0.85),
                   (x + w * 0.85, y + h * 0.15)], fill=color, width=width)
    elif kind == 3:
        # double horizontal bars + dot
        draw.line([(x, y + h * 0.25), (x + w, y + h * 0.25)],
                  fill=color, width=width)
        draw.line([(x, y + h * 0.70), (x + w, y + h * 0.70)],
                  fill=color, width=width)
        draw.ellipse([x + w * 0.42, y + h * 0.40,
                      x + w * 0.58, y + h * 0.56], fill=color)
    else:
        # zig-zag stroke
        pts = [(x + w * i / 5.0,
                y + h * (0.5 + 0.45 * (1 if i % 2 else -1)))
               for i in range(6)]
        draw.line(pts, fill=color, width=width)


def scene_hard_ui(width, height, t, rng, neon=True):
    pal = _ui_colors(True, rng)
    yy = np.linspace(0.0, 1.0, height, dtype=np.float32)[:, None, None]
    top = np.asarray((5, 6, 10), dtype=np.float32)[None, None, :]
    bot = np.asarray((12, 13, 22), dtype=np.float32)[None, None, :]
    base = np.broadcast_to(top * (1 - yy) + bot * yy,
                           (height, width, 3)).copy()
    gy, gx = np.mgrid[0:height, 0:width].astype(np.float32)
    nx = (gx / width - 0.5) * 2.0
    ny = (gy / height - 0.5) * 2.0
    base *= np.clip(1.0 - 0.25 * (nx * nx + ny * ny), 0.5, 1.0)[..., None]
    base += (value_noise(width, height, 64, 36, rng)[..., None] - 0.5) * 3.0
    image = rgb_image(np.clip(base, 0, 255) / 255.0)
    glow = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    gdraw = ImageDraw.Draw(glow)
    mask = Image.new("L", (width, height), 0)
    mdraw = ImageDraw.Draw(mask)
    s = height / 720.0
    lw = max(1, int(round(1.5 * s)))
    accent = [(0, 230, 255), (255, 55, 55), (255, 190, 50),
              (210, 80, 255)] if neon else [(200, 210, 230), (150, 200, 255)]
    rng.shuffle(accent)
    # Screen-space scanlines and subtle chromatic edge lines.
    for y in range(0, height, max(3, int(4 * s))):
        gdraw.line([(0, y), (width, y)], fill=(0, 0, 0, 28), width=1)
    # Panels / borders.
    panels = []
    if rng.random() < 0.8:
        panels.append((int(0.06 * width), int(0.12 * height),
                       int(0.60 * width), int(0.72 * height)))
    if rng.random() < 0.7:
        panels.append((int(0.64 * width), int(0.16 * height),
                       int(0.94 * width), int(0.62 * height)))
    if not panels:
        panels.append((int(0.10 * width), int(0.12 * height),
                       int(0.88 * width), int(0.80 * height)))
    for (x0, y0, x1, y1) in panels:
        gdraw.rectangle([x0, y0, x1, y1], outline=accent[0] + (150,),
                        width=max(2, int(2 * s)))
        gdraw.rectangle([x0, y0, x1, y1], outline=accent[1] + (50,),
                        width=max(1, int(1 * s)))
        gdraw.line([(x0, y0 + int(0.06 * height)),
                    (x1, y0 + int(0.06 * height))],
                   fill=accent[0] + (110,), width=lw)
        mdraw.rectangle([x0, y0, x1, y1], outline=255, width=lw)
    # Vector glyph rows: repeated and unique small shapes + neon glow.
    for pindex, (x0, y0, x1, y1) in enumerate(panels):
        rows = int(rng.integers(4, 7))
        for row in range(rows):
            gy0 = y0 + int((0.12 + 0.13 * row) * (y1 - y0))
            gh = max(5.0, 0.045 * height)
            gx0 = x0 + int(0.06 * (x1 - x0))
            count = int(rng.integers(5, 10))
            cell = (x1 - x0) * 0.82 / count
            for c in range(count):
                gx_ = gx0 + c * cell
                if rng.random() < 0.25:
                    continue
                col = accent[(row + c + int(rng.integers(0, 2))) % len(accent)]
                ww = gh * rng.uniform(0.45, 0.85)
                gdraw_w = max(1, int(round((1.0 + 0.8 * rng.random()) * s)))
                # glow layer strokes first, then crisp strokes on image.
                _vector_glyph(gdraw, gx_, gy0, ww, gh, rng,
                              col + (180,), width=gdraw_w + int(2 * s))
                _vector_glyph(ImageDraw.Draw(image), gx_, gy0, ww, gh, rng,
                              col, width=lw)
                mdraw.rectangle([gx_, gy0, gx_ + ww, gy0 + gh], fill=255)
                # tiny tick/bracket next to some glyphs
                if rng.random() < 0.35:
                    gdraw.line([(gx_ + ww + 2 * s, gy0),
                                (gx_ + ww + 2 * s, gy0 + gh)],
                               fill=accent[2] + (160,), width=lw)
    # Tiny built-in-font labels at multiple sizes with outline/glow.
    font_sizes = [max(7, int(0.012 * height)),
                  max(8, int(0.016 * height)),
                  max(10, int(0.020 * height))]
    for i in range(int(rng.integers(10, 20))):
        text = rng.choice(["DISPLAY", "AUDIO", "VIDEO", "APPLY", "CANCEL",
                           "SETTINGS", "SCENE 01", "1280x720", "FILTER",
                           "AUTO", "ON", "OFF", "PREVIEW"])
        size = int(rng.choice(font_sizes))
        xx = int(rng.uniform(0.06, 0.86) * width)
        yy_ = int(rng.uniform(0.08, 0.88) * height)
        color = accent[i % len(accent)]
        font = load_font(size)
        gdraw.text((xx, yy_), text, font=font, fill=color + (150,))
        ImageDraw.Draw(image).text((xx, yy_), text, font=font, fill=color)
        mdraw.rectangle([xx, yy_, xx + size * len(text) * 0.62,
                         yy_ + size * 1.15], fill=255)
    # Glow overlay composited additively-ish via alpha; plus thin scanline.
    image = composite_overlay(image, glow)
    draw = ImageDraw.Draw(image)
    # Sparse bright tiny dots and single-pixel rules.
    for _ in range(int(rng.integers(20, 60))):
        x = rng.uniform(0, width); y = rng.uniform(0, height)
        r = max(1.0, rng.uniform(0.8, 2.2) * s)
        draw.ellipse([x - r, y - r, x + r, y + r],
                     fill=accent[int(rng.integers(len(accent)))])
    # Slight animated scanline highlight / moving glint.
    gy = int(((t * 0.8) % 1.0) * height)
    overlay = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    od = ImageDraw.Draw(overlay)
    od.line([(0, gy), (width, gy)], fill=accent[0] + (55,),
            width=max(1, int(2 * s)))
    image = composite_overlay(image, overlay)
    out = _finish_stylized(image, width, height, rng, grain=0.012)
    return out, mask


def scene_hard_ui_dark(width, height, t, rng):
    return scene_hard_ui(width, height, t, rng, neon=True)


def scene_hard_ui_neon(width, height, t, rng):
    return scene_hard_ui(width, height, t, rng, neon=True)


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
    "stylized_meadow": scene_stylized_meadow,
    "stylized_rocks": scene_stylized_rocks,
    "stylized_forest": scene_stylized_forest,
    "stylized_dusk": scene_stylized_dusk,
    "stylized_town": scene_stylized_town,
    "stylized_foliage": scene_stylized_foliage,
    "stylized_hud": scene_stylized_hud,
    "ui_dark": scene_ui_dark,
    "ui_light": scene_ui_light,
    "thin_motion": scene_thin_motion,
    "hard_ui_dark": scene_hard_ui_dark,
    "hard_ui_neon": scene_hard_ui_neon,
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


def render_frame(scene, t, width, height, seed, scale=2, return_meta=False):
    """Return (low_rgb, high_rgb, ui_mask_or_None[, meta]) at width x height."""
    high_w, high_h = width, height
    if high_w % scale or high_h % scale:
        raise ValueError("high dimensions must be divisible by scale")
    low_w, low_h = max(1, high_w // scale), max(1, high_h // scale)
    if scene in LEGACY:
        rng = np.random.default_rng(seed)
        high = render_legacy(scene, t, high_w, high_h, rng)
        high_img = rgb_image(high)
        mask = legacy_mask(scene, high_w, high_h, t)
        deg = {
            "method": "lanczos", "profile": "legacy", "blur": 0.0,
            "noise": 0.0, "compression": 0.0, "block": 8,
            "ghost": 0.0, "ghost_dx": 0, "ghost_dy": 0, "tag": "lanczos",
        }
        low_img = high_img.resize((low_w, low_h), RESAMPLE.LANCZOS)
        if scene in ARTIFACT_STRENGTH:
            low = float_image(low_img)
            low = compression_like(
                low, np.random.default_rng(seed + 7001),
                strength=ARTIFACT_STRENGTH[scene], block=8)
            low_img = rgb_image(low)
            deg["compression"] = ARTIFACT_STRENGTH[scene]
            deg["tag"] = "lanczos+compression"
        result = (low_img, high_img, mask)
        return result + (deg,) if return_meta else result

    if scene in V5_RENDERERS:
        rng = np.random.default_rng(seed)
        high, mask = synthetic_v5.render_scene(scene, high_w, high_h, t, rng)
        high_img = rgb_image(high)
        deg = synthetic_v5.choose_degradation(scene, seed, scale)
        low_img = synthetic_v5.make_low(high_img, scale, deg, seed)
        result = (low_img, high_img, mask)
        return result + (deg,) if return_meta else result

    renderer = NEW_RENDERERS[scene]
    rng = np.random.default_rng(seed)
    high, mask = renderer(high_w, high_h, t, rng)
    high_img = rgb_image(high)
    # Low frames are consistent observations of the same high frame. For the
    # noise/compression scenes, deterministic block/ringing artifacts are
    # added to the low input while the high target stays clean.
    low_img = high_img.resize((low_w, low_h), RESAMPLE.LANCZOS)
    deg = {
        "method": "lanczos", "profile": "legacy", "blur": 0.0,
        "noise": 0.0, "compression": 0.0, "block": 8,
        "ghost": 0.0, "ghost_dx": 0, "ghost_dy": 0, "tag": "lanczos",
    }
    if scene in ARTIFACT_STRENGTH:
        low = float_image(low_img)
        low = compression_like(
            low, np.random.default_rng(seed + 7001),
            strength=ARTIFACT_STRENGTH[scene], block=8)
        low_img = rgb_image(low)
        deg["compression"] = ARTIFACT_STRENGTH[scene]
        deg["tag"] = "lanczos+compression"
    result = (low_img, high_img, mask)
    return result + (deg,) if return_meta else result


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
    parser.add_argument("--suite", choices=("v4", "v5"), default="v4",
                        help="v4 legacy scenes or the expanded v5 corpus.")
    parser.add_argument("--scenes", default="",
                        help="Optional comma-separated subset of scenes.")
    parser.add_argument("--gate-extra", action="store_true",
                        help="Generate the gate-abstention training variants.")
    parser.add_argument("--stylized", action="store_true",
                        help="Include the procedural stylized training scenes.")
    parser.add_argument("--ui", action="store_true",
                        help="Include UI menu and thin-motion training scenes.")
    parser.add_argument("--shard-index", type=int, default=0,
                        help="Optional scene shard index for parallel runs.")
    parser.add_argument("--shard-count", type=int, default=1,
                        help="Optional number of scene shards.")
    parser.add_argument("--merge-manifests", type=Path, nargs="*",
                        help="Merge pre-generated shard manifests into --out "
                             "without rendering (for parallel generation).")
    args = parser.parse_args()
    if args.frames < 1:
        raise SystemExit("--frames must be positive")
    if args.scale not in (2, 3, 4):
        raise SystemExit("--scale must be 2, 3 or 4")
    high_w, high_h = args.high
    if high_w % args.scale or high_h % args.scale:
        raise SystemExit("--high dimensions must be divisible by --scale")
    if args.shard_count < 1 or not 0 <= args.shard_index < args.shard_count:
        raise SystemExit("--shard-index must be in [0, --shard-count)")
    low_w, low_h = high_w // args.scale, high_h // args.scale

    if args.merge_manifests:
        merged = []
        base_info = None
        for shard_path in args.merge_manifests:
            shard = json.loads(shard_path.read_text(encoding="utf-8"))
            if base_info is None:
                base_info = {key: value for key, value in shard.items()
                             if key != "items"}
            merged.extend(shard["items"])
        merged.sort(key=lambda item: item["name"])
        manifest = dict(base_info or {})
        manifest["items"] = merged
        manifest["scene_count"] = len(
            {item.get("scene", "") for item in merged})
        args.out.mkdir(parents=True, exist_ok=True)
        (args.out / "dataset.json").write_text(
            json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        print(f"merged {len(merged)} pair(s) into {args.out / 'dataset.json'}")
        return 0

    if args.suite == "v5":
        scenes = V5_SCENES
    else:
        scenes = EXTRA_SCENES if args.gate_extra else SCENES
        if args.stylized:
            scenes = tuple(scenes) + STYLIZED_SCENES
        if args.ui:
            scenes = tuple(scenes) + UI_SCENES
    if args.scenes:
        requested = tuple(part.strip() for part in args.scenes.split(",")
                          if part.strip())
        missing = [name for name in requested if name not in SPLITS]
        if missing:
            raise SystemExit("unknown scene(s): " + ", ".join(missing))
        scenes = requested
    scenes = tuple(scene for index, scene in enumerate(scenes)
                   if index % args.shard_count == args.shard_index)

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
            if args.suite == "v5":
                # Seed from the global suite index so sharded runs are
                # identical to an unsharded run, and mix in the scene name so
                # degradation schedules differ across families.
                global_index = V5_SCENES.index(scene)
                seed = args.seed + global_index * 100003 + frame * 17 + \
                    sum(ord(c) for c in scene) * 7919
            else:
                seed = args.seed + scene_index * 100003 + frame * 17
            low_img, high_img, mask, meta = render_frame(
                scene, t, high_w, high_h, seed, scale=args.scale,
                return_meta=True)
            name = f"{frame:04d}.png"
            high_path = scene_high / name
            low_path = scene_low / name
            high_img.save(high_path, compress_level=1)
            low_img.save(low_path, compress_level=1)
            item = {
                "name": f"synthetic/{scene}/{frame:04d}",
                "game": f"synthetic-v{args.scale}",
                "scene": scene,
                "family": scene,
                "split": split,
                "low": str(low_path.relative_to(args.out)),
                "high": str(high_path.relative_to(args.out)),
                "fps": 60,
                "hdr": False,
                "low_method": meta["method"],
                "degrade": meta["tag"],
            }
            if mask is not None and mask.getbbox() is not None:
                scene_mask.mkdir(parents=True, exist_ok=True)
                mask_path = scene_mask / name
                mask.save(mask_path, compress_level=1)
                item["ui_mask"] = str(mask_path.relative_to(args.out))
                has_mask = True
            items.append(item)
        print(f"{scene}: {args.frames} pair(s) [{split}]"
              + (" + mask" if has_mask else ""), flush=True)

    manifest = {
        "name": ("synthetic-scaler-lab-v5" if args.suite == "v5" else
                 "synthetic-scaler-lab-v4" if args.ui and args.stylized else
                 "synthetic-scaler-lab-v3" if args.stylized else
                 "synthetic-scaler-lab-v2"),
        "suite": args.suite,
        "license": "MIT (procedural generator and generated pixels)",
        "generator": "tools/scaler-lab/gen_synthetic.py",
        "scale": args.scale,
        "high": f"{high_w}x{high_h}",
        "low": f"{low_w}x{low_h}",
        "seed": args.seed,
        "frames_per_scene": args.frames,
        "scene_count": len(scenes),
        "data_statement": (
            "Deterministic procedural synthetic frames rendered from "
            "numpy/Pillow primitives and the Pillow default font; no game "
            "captures, external images or external fonts."),
        "items": items,
    }
    args.out.mkdir(parents=True, exist_ok=True)
    manifest_name = "dataset.json" if args.shard_count == 1 else (
        f"dataset.shard-{args.shard_index:02d}-of-{args.shard_count:02d}.json")
    manifest_path = args.out / manifest_name
    manifest_path.write_text(
        json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"{len(items)} pair(s), manifest {manifest_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
