# SPDX-License-Identifier: MIT
"""Expanded procedural scene families for the v5 synthetic scaler corpus.

Everything here is deterministic and generated from numpy/Pillow primitives
and the Pillow default font. No external images, fonts or game data are used.
The module exposes 56 named scene families split by family into train / val /
test sets, plus per-family low-resolution degradation profiles.

Rendering contract: each renderer takes (width, height, t, rng) at the high
resolution and returns (float RGB array in [0, 1], PIL 'L' mask or None).
"""

import colorsys
import math

import numpy as np
from PIL import Image, ImageDraw, ImageFont
from scipy.ndimage import gaussian_filter

RESAMPLE = getattr(Image, "Resampling", Image)
LANCZOS = RESAMPLE.LANCZOS
BOX = RESAMPLE.BOX
BILINEAR = RESAMPLE.BILINEAR
BICUBIC = RESAMPLE.BICUBIC
NEAREST = RESAMPLE.NEAREST

ALPHABET = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789#$%&@+-=/<>?![]{}()"
WORDS = [
    "OPENFG", "DISPLAY", "AUDIO", "VIDEO", "CONTROLS", "GENERAL",
    "SETTINGS", "LIBRARY", "STORE", "PROFILE", "RENDER", "QUALITY",
    "FILTER", "SHADER", "MISSION", "OBJECTIVE", "STATUS", "ENERGY",
    "SHIELD", "ARMOR", "HEALTH", "AMMO", "SCORE", "LEVEL", "SEARCH",
    "APPLY", "CANCEL", "CONFIRM", "BACK", "OPTION", "VALUE", "SELECT",
]

V5_TRAIN_SCENES = (
    # landscapes
    "meadow_dawn", "rocky_coast", "pine_ridge", "dusk_reflection",
    "town_square", "autumn_forest", "snow_peaks", "desert_mesa",
    "jungle_canopy", "canyon_river",
    # architecture / urban
    "facade_brick", "glass_tower", "industrial_pipes", "bridge_truss",
    "roof_tiles", "shelf_warehouse", "neon_street", "cathedral_glass",
    # foliage / rocks
    "leaf_cluster", "grass_strokes", "rock_scatter", "branch_twigs",
    # effects / water
    "smoke_plumes", "spark_shower", "rain_window", "water_ripples",
    # patterns / frequency
    "zone_plate", "checker_edges", "moire_grid", "voronoi_mosaic",
    "plasma_fractal",
    # ui / hud / text
    "ui_menu_dark", "ui_menu_light", "hud_status", "text_terminal",
    "glyph_atlas",
    # compression / aliasing
    "compressed_blocks", "ringing_edges", "noise_field", "scanlines_crt",
    "pixel_art_edges",
)
V5_VAL_SCENES = (
    "val_alpine_lake", "val_factory_pipes", "val_ui_settings",
    "val_sparks_smoke", "val_forest_canopy", "val_thin_railings",
    "val_plasma_cells",
)
V5_TEST_SCENES = (
    "test_terrain_valley", "test_architecture_arcade", "test_ui_console",
    "test_hud_combat", "test_foliage_fern", "test_water_caustics",
    "test_pattern_moire", "test_artifacts_video",
)
V5_SCENES = V5_TRAIN_SCENES + V5_VAL_SCENES + V5_TEST_SCENES
V5_SPLITS = {
    **{name: "train" for name in V5_TRAIN_SCENES},
    **{name: "val" for name in V5_VAL_SCENES},
    **{name: "test" for name in V5_TEST_SCENES},
}

# Degradation profile per family. The generator picks concrete low-res
# methods/artifact strengths per frame from the profile deterministically.
V5_PROFILES = {
    **{name: "mixed" for name in V5_TRAIN_SCENES},
    "facade_brick": "architecture",
    "glass_tower": "architecture",
    "industrial_pipes": "architecture",
    "bridge_truss": "architecture",
    "roof_tiles": "architecture",
    "shelf_warehouse": "architecture",
    "neon_street": "architecture",
    "cathedral_glass": "architecture",
    "leaf_cluster": "foliage",
    "grass_strokes": "foliage",
    "rock_scatter": "foliage",
    "branch_twigs": "foliage",
    "smoke_plumes": "effects",
    "spark_shower": "effects",
    "rain_window": "effects",
    "water_ripples": "effects",
    "zone_plate": "aliasing",
    "checker_edges": "aliasing",
    "moire_grid": "aliasing",
    "voronoi_mosaic": "mixed",
    "plasma_fractal": "mixed",
    "ui_menu_dark": "ui",
    "ui_menu_light": "ui",
    "hud_status": "ui",
    "text_terminal": "ui",
    "glyph_atlas": "ui",
    "compressed_blocks": "artifacts",
    "ringing_edges": "artifacts",
    "noise_field": "artifacts",
    "scanlines_crt": "artifacts",
    "pixel_art_edges": "aliasing",
    "val_alpine_lake": "mixed",
    "val_factory_pipes": "architecture",
    "val_ui_settings": "ui",
    "val_sparks_smoke": "effects",
    "val_forest_canopy": "foliage",
    "val_thin_railings": "architecture",
    "val_plasma_cells": "mixed",
    "test_terrain_valley": "mixed",
    "test_architecture_arcade": "architecture",
    "test_ui_console": "ui",
    "test_hud_combat": "ui",
    "test_foliage_fern": "foliage",
    "test_water_caustics": "effects",
    "test_pattern_moire": "aliasing",
    "test_artifacts_video": "artifacts",
}


# --------------------------------------------------------------------------
# Helpers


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


def fractal_noise(width, height, rng, octaves=5, base=3, gain=0.55):
    total = np.zeros((height, width), dtype=np.float32)
    norm = 0.0
    amp = 1.0
    cells = base
    for _ in range(octaves):
        total += amp * value_noise(width, height,
                                   max(2, int(cells)),
                                   max(2, int(cells * height / width)), rng)
        norm += amp
        amp *= gain
        cells *= 2
    return total / max(norm, 1e-6)


def hsv(h, s, v):
    r, g, b = colorsys.hsv_to_rgb(h % 1.0, max(0.0, min(1.0, s)),
                                   max(0.0, min(1.0, v)))
    return (int(round(r * 255)), int(round(g * 255)), int(round(b * 255)))


def jitter_hue(rng, h, amount=0.035):
    return (h + rng.uniform(-amount, amount)) % 1.0


def composite_overlay(image, overlay):
    return Image.alpha_composite(image.convert("RGBA"),
                                 overlay).convert("RGB")


def finish(image, width, height, rng, grain=0.015):
    arr = float_image(image)
    if grain > 0:
        n = value_noise(width, height, 64, 36, rng).astype(np.float32) - 0.5
        arr = np.clip(arr + n[..., None] * grain, 0.0, 1.0)
    return arr


def add_grain(arr, rng, sigma=0.012):
    if sigma <= 0:
        return arr
    noise = rng.normal(0.0, sigma, size=arr.shape).astype(np.float32)
    return np.clip(arr + noise, 0.0, 1.0)


def background_gradient(width, height, top_color, bottom_color):
    t = np.linspace(0.0, 1.0, height, dtype=np.float32)[:, None, None]
    top = np.asarray(top_color, dtype=np.float32)[None, None, :] / 255.0
    bottom = np.asarray(bottom_color, dtype=np.float32)[None, None, :] / 255.0
    return rgb_image(np.broadcast_to(top * (1.0 - t) + bottom * t,
                                     (height, width, 3)))


def draw_textbox(draw, mask, xy, text, size, fill, draw_mask=True,
                 anchor=None):
    font = load_font(size)
    if anchor is None:
        draw.text(xy, text, font=font, fill=fill)
    else:
        draw.text(xy, text, font=font, fill=fill, anchor=anchor)
    if draw_mask and mask is not None:
        mdraw = ImageDraw.Draw(mask)
        bbox = mdraw.textbbox(xy, text, font=font, anchor=anchor)
        mdraw.rectangle(bbox, fill=255)


def draw_leaf(draw, cx, cy, length, width_, angle, color, vein_color=None,
              outline=None):
    ca, sa = math.cos(angle), math.sin(angle)
    pts = []
    for u, v in ((0.0, 0.0), (0.25, -0.55), (0.62, -0.42),
                 (1.0, 0.0), (0.62, 0.42), (0.25, 0.55)):
        px = cx + ca * length * u - sa * width_ * v
        py = cy + sa * length * u + ca * width_ * v
        pts.append((px, py))
    draw.polygon(pts, fill=color, outline=outline)
    if vein_color is not None:
        ex, ey = cx + ca * length, cy + sa * length
        draw.line([(cx, cy), (ex, ey)], fill=vein_color,
                  width=max(1, int(length * 0.02)))


def cliff_palette(rng, dark=False):
    base = rng.uniform(0.0, 1.0)
    sat = rng.uniform(0.28, 0.62)
    if dark:
        return {
            "bg0": hsv(base, sat * 0.4, 0.10),
            "bg1": hsv(base + 0.05, sat * 0.45, 0.22),
            "rock": hsv(jitter_hue(rng, base + 0.55), sat, 0.42),
            "rock_l": hsv(jitter_hue(rng, base + 0.55), sat * 0.8, 0.62),
            "rock_d": hsv(jitter_hue(rng, base + 0.5), sat, 0.24),
            "accent": hsv(jitter_hue(rng, base + 0.85), 0.75, 0.92),
            "accent2": hsv(jitter_hue(rng, base + 0.12), 0.70, 0.88),
            "text": (230, 235, 242),
            "dim": (140, 150, 170),
        }
    return {
        "bg0": hsv(base, sat * 0.35, 0.86),
        "bg1": hsv(base + 0.06, sat * 0.55, 0.58),
        "rock": hsv(jitter_hue(rng, base + 0.55), sat, 0.52),
        "rock_l": hsv(jitter_hue(rng, base + 0.55), sat * 0.8, 0.76),
        "rock_d": hsv(jitter_hue(rng, base + 0.48), sat, 0.30),
        "accent": hsv(jitter_hue(rng, base + 0.85), 0.78, 0.92),
        "accent2": hsv(jitter_hue(rng, base + 0.12), 0.72, 0.85),
        "text": (22, 26, 34),
        "dim": (92, 102, 122),
    }


def sky_and_clouds(width, height, rng, top, bottom, cloud_color=None,
                   cloud_count=5, sun=True, sun_color=(255, 228, 170)):
    image = background_gradient(width, height, top, bottom)
    overlay = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    odraw = ImageDraw.Draw(overlay)
    if sun:
        sx = rng.uniform(0.08, 0.92) * width
        sy = rng.uniform(0.06, 0.38) * height
        r = rng.uniform(0.035, 0.075) * height
        for mul, alpha in ((3.2, 22), (2.0, 48), (1.0, 200)):
            odraw.ellipse([sx - r * mul, sy - r * mul,
                           sx + r * mul, sy + r * mul],
                          fill=tuple(sun_color) + (alpha,))
    cc = cloud_color or (245, 248, 252)
    for _ in range(cloud_count):
        cx = rng.uniform(0.02, 0.98) * width
        cy = rng.uniform(0.03, 0.40) * height
        cw = rng.uniform(0.08, 0.24) * width
        ch = rng.uniform(0.022, 0.06) * height
        alpha = int(rng.uniform(110, 215))
        for j in range(int(rng.integers(3, 7))):
            dx = (j - 2.5) * cw * 0.23
            dy = rng.uniform(-0.3, 0.3) * ch
            ew = cw * rng.uniform(0.4, 0.75)
            eh = ch * rng.uniform(0.5, 1.0)
            odraw.ellipse([cx + dx - ew, cy + dy - eh,
                           cx + dx + ew, cy + dy + eh],
                          fill=tuple(cc) + (alpha,))
    return composite_overlay(image, overlay)


def mountain_layer(draw, width, height, base_y, amplitude, peaks, rng,
                   color, snow_color=None, snow=True):
    xs = np.linspace(-0.03 * width, 1.03 * width, peaks * 2 + 2)
    pts = []
    for i, x in enumerate(xs):
        if i in (0, len(xs) - 1):
            y = base_y
        elif i % 2 == 1:
            y = base_y - amplitude * rng.uniform(0.60, 1.15)
        else:
            y = base_y - amplitude * rng.uniform(0.08, 0.35)
        pts.append((float(x + rng.uniform(-0.015, 0.015) * width),
                    float(y)))
    polygon = [(0.0, float(height))] + pts + [(float(width), float(height))]
    draw.polygon(polygon, fill=color,
                 outline=tuple(max(0, c - 40) for c in color))
    if snow and snow_color is not None:
        for i in range(1, len(pts) - 1, 2):
            x, y = pts[i]
            half = width * rng.uniform(0.025, 0.07)
            drop = amplitude * rng.uniform(0.3, 0.62)
            cap = [
                (x - half, y + drop),
                (x - half * 0.6, y + drop * 0.4),
                (x - half * 0.22, y + rng.uniform(0.03, 0.12) * height),
                (x, y - 0.01 * height),
                (x + half * 0.25, y + rng.uniform(0.05, 0.16) * height),
                (x + half * 0.6, y + drop * 0.5),
                (x + half, y + drop * 0.9),
                (x + half * 0.2, y + drop * 0.72),
                (x - half * 0.15, y + drop * 1.02),
                (x - half * 0.55, y + drop * 0.68),
            ]
            draw.polygon(cap, fill=snow_color)


def conifer(draw, x, base_y, tree_h, tree_w, colors, rng):
    s = tree_h / 100.0
    trunk_w = max(2.0, tree_w * 0.12)
    trunk_h = tree_h * 0.28
    draw.rectangle([x - trunk_w / 2, base_y - trunk_h,
                    x + trunk_w / 2, base_y], fill=colors["trunk"])
    layers = int(rng.integers(3, 6))
    for i in range(layers):
        frac = i / max(1, layers - 1)
        y_top = base_y - trunk_h - tree_h * (0.25 + 0.62 * (1 - frac))
        y_bot = base_y - trunk_h - tree_h * (0.06 + 0.42 * (1 - frac))
        half = tree_w * (0.16 + 0.40 * (1 - frac))
        tri = [(x, y_top), (x + half, y_bot), (x - half, y_bot)]
        draw.polygon(tri, fill=colors["light"] if i % 2 else colors["dark"],
                     outline=colors["outline"])


def boulder(draw, x, y, bw, bh, colors, rng):
    n = int(rng.integers(5, 8))
    angles = np.linspace(math.pi, 2.0 * math.pi, n)
    pts = []
    for a in angles:
        r = rng.uniform(0.78, 1.1)
        pts.append((x + math.cos(a) * bw * 0.5 * r,
                    y + math.sin(a) * bh * r))
    pts += [(x + bw * 0.5, y + bh * 0.42),
            (x + bw * 0.25, y + bh * 0.55),
            (x - bw * 0.18, y + bh * 0.50),
            (x - bw * 0.5, y + bh * 0.38)]
    draw.polygon(pts, fill=colors["rock"], outline=colors["outline"])
    draw.polygon([(x - bw * 0.34, y + bh * 0.18),
                  (x - bw * 0.10, y + bh * 0.04),
                  (x + bw * 0.22, y + bh * 0.08),
                  (x + bw * 0.36, y + bh * 0.25),
                  (x + bw * 0.04, y + bh * 0.36),
                  (x - bw * 0.22, y + bh * 0.30)], fill=colors["light"])
    draw.polygon([(x + bw * 0.18, y + bh * 0.30),
                  (x + bw * 0.5, y + bh * 0.36),
                  (x + bw * 0.5, y + bh * 0.58),
                  (x + bw * 0.28, y + bh * 0.60),
                  (x + bw * 0.08, y + bh * 0.46)], fill=colors["dark"])
    if rng.random() < 0.45:
        for _ in range(int(rng.integers(3, 9))):
            px = x + rng.uniform(-0.35, 0.35) * bw
            py = y + rng.uniform(0.05, 0.4) * bh
            r = rng.uniform(0.004, 0.018) * max(bw, bh)
            draw.ellipse([px - r, py - r, px + r, py + r],
                         fill=colors["moss"])


def grass_blades(draw, x0, x1, y0, y1, colors, rng, count, scale=1.0):
    for _ in range(count):
        x = rng.uniform(x0, x1)
        y = rng.uniform(y0, y1)
        length = rng.uniform(6.0, 26.0) * scale
        lean = rng.uniform(-0.7, 0.7) * length
        color = colors[int(rng.integers(len(colors)))]
        draw.line([(x, y), (x + lean, y - length)], fill=color,
                  width=max(1, int(round(rng.uniform(1.0, 2.8) * scale))))


def low_artifacts_compression(image, rng, strength=1.0, block=8):
    h, w = image.shape[:2]
    out = image.copy()
    # Vectorized block DC bias and averaging.
    bh, bw = h // block, w // block
    if bh > 0 and bw > 0:
        crop = out[:bh * block, :bw * block].reshape(bh, block, bw, block, 3)
        means = crop.mean(axis=(1, 3), keepdims=True)
        crop[:] = (1.0 - 0.25 * strength) * crop + \
            0.25 * strength * means
        bias = rng.uniform(-1.0, 1.0, size=(bh, 1, bw, 1, 3)).astype(
            np.float32)
        crop += 0.022 * strength * bias
    levels = max(3.0, 22.0 / max(0.3, strength))
    out = np.round(out * levels) / levels
    luma = out[..., 0] * 0.2126 + out[..., 1] * 0.7152 + out[..., 2] * 0.0722
    blurred = gaussian_filter(luma, sigma=1.1, mode="reflect").astype(
        np.float32)
    out += (luma - blurred)[..., None] * (0.32 * strength)
    out += rng.normal(0.0, 0.011 * strength, size=out.shape).astype(
        np.float32)
    return np.clip(out, 0.0, 1.0).astype(np.float32)


def choose_degradation(scene, seed, scale):
    """Deterministic low-frame degradation schedule for a v5 scene."""
    profile = V5_PROFILES.get(scene, "mixed")
    rng = np.random.default_rng((seed * 2654435761 + 12345) & 0xFFFFFFFF)
    specs = {
        "mixed": {
            "methods": ("lanczos", "box", "bilinear", "bicubic", "nearest"),
            "blur_p": 0.35, "noise_p": 0.35, "comp_p": 0.28,
            "ghost_p": 0.20, "blur": (0.25, 0.75), "noise": (0.004, 0.018),
            "comp": (0.35, 1.0), "ghost": (0.12, 0.32), "shift": (2, 7),
        },
        "architecture": {
            "methods": ("lanczos", "box", "bicubic", "bilinear"),
            "blur_p": 0.20, "noise_p": 0.25, "comp_p": 0.30,
            "ghost_p": 0.10, "blur": (0.2, 0.55), "noise": (0.003, 0.012),
            "comp": (0.3, 0.9), "ghost": (0.1, 0.25), "shift": (1, 4),
        },
        "foliage": {
            "methods": ("lanczos", "box", "bilinear"),
            "blur_p": 0.30, "noise_p": 0.30, "comp_p": 0.20,
            "ghost_p": 0.20, "blur": (0.25, 0.7), "noise": (0.004, 0.016),
            "comp": (0.3, 0.8), "ghost": (0.12, 0.3), "shift": (2, 6),
        },
        "effects": {
            "methods": ("lanczos", "box", "bilinear"),
            "blur_p": 0.25, "noise_p": 0.40, "comp_p": 0.22,
            "ghost_p": 0.15, "blur": (0.2, 0.6), "noise": (0.004, 0.02),
            "comp": (0.3, 0.8), "ghost": (0.1, 0.28), "shift": (2, 6),
        },
        "ui": {
            "methods": ("lanczos", "box", "bicubic"),
            "blur_p": 0.15, "noise_p": 0.20, "comp_p": 0.20,
            "ghost_p": 0.08, "blur": (0.15, 0.45), "noise": (0.002, 0.008),
            "comp": (0.25, 0.65), "ghost": (0.08, 0.2), "shift": (1, 3),
        },
        "artifacts": {
            "methods": ("lanczos", "box", "bilinear"),
            "blur_p": 0.25, "noise_p": 0.55, "comp_p": 0.80,
            "ghost_p": 0.10, "blur": (0.25, 0.75), "noise": (0.006, 0.025),
            "comp": (0.55, 1.45), "ghost": (0.1, 0.24), "shift": (2, 5),
        },
        "aliasing": {
            "methods": ("nearest", "bilinear", "box"),
            "blur_p": 0.10, "noise_p": 0.12, "comp_p": 0.15,
            "ghost_p": 0.05, "blur": (0.2, 0.5), "noise": (0.002, 0.008),
            "comp": (0.25, 0.6), "ghost": (0.08, 0.18), "shift": (1, 3),
        },
    }[profile]
    method = specs["methods"][int(rng.integers(len(specs["methods"])))]
    tags = [method]
    deg = {"method": method, "blur": 0.0, "noise": 0.0,
           "compression": 0.0, "block": 8, "ghost": 0.0,
           "ghost_dx": 0, "ghost_dy": 0, "profile": profile}
    if rng.random() < specs["blur_p"]:
        deg["blur"] = float(rng.uniform(*specs["blur"]))
        tags.append("blur")
    if rng.random() < specs["noise_p"]:
        deg["noise"] = float(rng.uniform(*specs["noise"]))
        tags.append("noise")
    if rng.random() < specs["comp_p"]:
        deg["compression"] = float(rng.uniform(*specs["comp"]))
        deg["block"] = int(rng.choice((8, 8, 16)))
        tags.append("compression")
    if rng.random() < specs["ghost_p"]:
        deg["ghost"] = float(rng.uniform(*specs["ghost"]))
        deg["ghost_dx"] = float(rng.uniform(*specs["shift"])) * \
            (1 if rng.random() < 0.5 else -1)
        deg["ghost_dy"] = float(rng.uniform(-3.0, 3.0))
        tags.append("taa")
    deg["tag"] = "+".join(tags)
    return deg


def make_low(high_img, scale, deg, seed, scale_ref=None):
    """Apply the deterministic low-resolution observation pipeline."""
    high_w, high_h = high_img.size
    low_w, low_h = high_w // scale, high_h // scale
    source = high_img
    if deg["ghost"] > 0:
        high_arr = float_image(high_img)
        shifted_img = high_img.transform(
            high_img.size, Image.AFFINE,
            (1, 0, deg["ghost_dx"], 0, 1, deg["ghost_dy"]),
            resample=BILINEAR)
        shifted = float_image(shifted_img)
        a = deg["ghost"]
        source = rgb_image((1.0 - a) * high_arr + a * shifted)
    method = {"lanczos": LANCZOS, "box": BOX, "bilinear": BILINEAR,
              "bicubic": BICUBIC, "nearest": NEAREST}[deg["method"]]
    low_img = source.resize((low_w, low_h), method)
    low = float_image(low_img)
    if deg["blur"] > 0:
        low = gaussian_filter(low, sigma=(deg["blur"], deg["blur"], 0.0),
                              mode="reflect").astype(np.float32)
    if deg["noise"] > 0:
        low = np.clip(low + np.random.default_rng(
            (seed + 991) & 0xFFFFFFFF).normal(
                0.0, deg["noise"], size=low.shape).astype(np.float32),
            0.0, 1.0).astype(np.float32)
    if deg["compression"] > 0:
        low = low_artifacts_compression(
            low, np.random.default_rng((seed + 7001) & 0xFFFFFFFF),
            strength=deg["compression"], block=deg["block"])
    return rgb_image(low)


# --------------------------------------------------------------------------
# Landscape families

LAND_THEMES = {
    "meadow_dawn": dict(h_sky=0.78, h_rock=0.72, h_grass=0.30, sat=0.55,
                        horizon=0.48, water=0.0, snow=0.25, trees=10,
                        ground="meadow"),
    "rocky_coast": dict(h_sky=0.55, h_rock=0.60, h_grass=0.36, sat=0.62,
                        horizon=0.44, water=0.50, snow=0.0, trees=3,
                        ground="coast"),
    "pine_ridge": dict(h_sky=0.60, h_rock=0.70, h_grass=0.36, sat=0.48,
                       horizon=0.42, water=0.0, snow=0.65, trees=28,
                       ground="forest"),
    "dusk_reflection": dict(h_sky=0.04, h_rock=0.88, h_grass=0.35, sat=0.68,
                            horizon=0.52, water=0.46, snow=0.0, trees=5,
                            ground="dusk"),
    "town_square": dict(h_sky=0.58, h_rock=0.08, h_grass=0.32, sat=0.48,
                        horizon=0.42, water=0.0, snow=0.15, trees=7,
                        ground="town"),
    "autumn_forest": dict(h_sky=0.55, h_rock=0.08, h_grass=0.10, sat=0.58,
                          horizon=0.36, water=0.0, snow=0.0, trees=14,
                          ground="autumn"),
    "snow_peaks": dict(h_sky=0.58, h_rock=0.58, h_grass=0.50, sat=0.28,
                       horizon=0.46, water=0.18, snow=0.85, trees=8,
                       ground="snow"),
    "desert_mesa": dict(h_sky=0.06, h_rock=0.05, h_grass=0.12, sat=0.55,
                        horizon=0.48, water=0.0, snow=0.0, trees=0,
                        ground="desert"),
    "jungle_canopy": dict(h_sky=0.50, h_rock=0.35, h_grass=0.33, sat=0.66,
                          horizon=0.38, water=0.15, snow=0.0, trees=16,
                          ground="jungle"),
    "canyon_river": dict(h_sky=0.08, h_rock=0.06, h_grass=0.28, sat=0.58,
                         horizon=0.34, water=0.28, snow=0.0, trees=4,
                         ground="canyon"),
    "val_alpine_lake": dict(h_sky=0.57, h_rock=0.60, h_grass=0.36, sat=0.38,
                            horizon=0.44, water=0.42, snow=0.75, trees=12,
                            ground="lake"),
    "test_terrain_valley": dict(h_sky=0.56, h_rock=0.64, h_grass=0.31,
                                sat=0.52, horizon=0.40, water=0.20,
                                snow=0.35, trees=16, ground="valley"),
}


def landscape(width, height, t, rng, kind):
    theme = LAND_THEMES[kind]
    s = height / 720.0
    base_h = theme["h_sky"]
    sat = theme["sat"]
    sky_top = hsv(jitter_hue(rng, base_h), sat * 0.8, 0.55)
    sky_bot = hsv(jitter_hue(rng, base_h + 0.08), sat * 0.5, 0.92)
    pal = {
        "sky_top": sky_top, "sky_bottom": sky_bot,
        "sun": hsv(jitter_hue(rng, 0.11), 0.55, 1.0),
        "cloud": hsv(jitter_hue(rng, base_h + 0.02), 0.18, 0.98),
        "mount_far": hsv(jitter_hue(rng, theme["h_rock"] + 0.06),
                         sat * 0.65, 0.48),
        "mount": hsv(jitter_hue(rng, theme["h_rock"]), sat * 0.75, 0.62),
        "mount_dark": hsv(jitter_hue(rng, theme["h_rock"] - 0.04),
                          sat * 0.8, 0.36),
        "snow": hsv(jitter_hue(rng, base_h + 0.02), 0.08, 0.98),
        "grass": hsv(jitter_hue(rng, theme["h_grass"]), sat * 0.72, 0.46),
        "grass_l": hsv(jitter_hue(rng, theme["h_grass"] - 0.04),
                       sat * 0.7, 0.66),
        "grass_d": hsv(jitter_hue(rng, theme["h_grass"] - 0.02),
                       sat * 0.75, 0.28),
        "rock": hsv(jitter_hue(rng, theme["h_rock"]), sat * 0.7, 0.62),
        "rock_l": hsv(jitter_hue(rng, theme["h_rock"] - 0.02),
                      sat * 0.6, 0.78),
        "rock_d": hsv(jitter_hue(rng, theme["h_rock"] + 0.03),
                      sat * 0.78, 0.38),
        "moss": hsv(jitter_hue(rng, theme["h_grass"] + 0.02),
                    sat * 0.75, 0.50),
        "water": hsv(jitter_hue(rng, base_h - 0.05), sat * 0.75, 0.54),
        "water_l": hsv(jitter_hue(rng, base_h + 0.02), sat * 0.45, 0.78),
        "trunk": hsv(jitter_hue(rng, 0.08), 0.45, 0.34),
        "outline": hsv(jitter_hue(rng, theme["h_rock"] + 0.55), 0.45, 0.14),
        "accent": hsv(jitter_hue(rng, theme["h_grass"] + 0.45), 0.75, 0.95),
        "wood": hsv(jitter_hue(rng, 0.08), 0.45, 0.48),
    }
    image = sky_and_clouds(width, height, rng, pal["sky_top"],
                           pal["sky_bottom"], pal["cloud"],
                           cloud_count=int(rng.integers(3, 9)),
                           sun=kind not in ("jungle_canopy",),
                           sun_color=pal["sun"])
    if kind == "snow_peaks":
        # Aurora ribbons in upper sky.
        arr = float_image(image)
        yy = np.linspace(0.0, 1.0, height, dtype=np.float32)[:, None]
        xx = np.linspace(0.0, 1.0, width, dtype=np.float32)[None, :]
        band = np.exp(-((yy - 0.22 - 0.05 * np.sin(xx * 14 + t * 3)) / 0.09) ** 2)
        curtain = 0.5 + 0.5 * np.sin(xx * 90 + 8 * np.sin(xx * 5 + t * 2))
        aurora = (band * (0.3 + 0.7 * curtain)).astype(np.float32)
        arr[..., 0] += 0.10 * aurora
        arr[..., 1] += 0.45 * aurora
        arr[..., 2] += 0.28 * aurora
        image = rgb_image(np.clip(arr, 0, 1))
    overlay = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    draw = ImageDraw.Draw(image)
    horizon = theme["horizon"] * height

    # Distant mountain ranges.
    snow_color = pal["snow"] if theme["snow"] > 0.1 else None
    amp_far = height * rng.uniform(0.16, 0.27)
    mountain_layer(draw, width, height, horizon, amp_far,
                   int(rng.integers(4, 8)), rng, pal["mount_far"],
                   snow_color, snow=(theme["snow"] > 0.45))
    mountain_layer(draw, width, height, horizon + 0.04 * height,
                   height * rng.uniform(0.10, 0.19),
                   int(rng.integers(3, 6)), rng, pal["mount"],
                   snow_color, snow=(theme["snow"] > 0.25))

    # Special mesa/canyon silhouette walls.
    if theme["ground"] in ("desert", "canyon"):
        for side in (0, 1):
            for layer in range(3):
                points = []
                x = -0.02 * width if side == 0 else 1.02 * width
                n = 7
                for i in range(n):
                    yy = horizon * 0.35 + (i / (n - 1)) * height * 0.75
                    xx = x + (1 if side == 0 else -1) * width * (
                        0.02 + 0.11 * layer + 0.05 * rng.random())
                    points.append((xx, yy))
                points += [(x, height), (x, horizon * 0.3)]
                col = [pal["mount_far"], pal["mount"], pal["rock"]][layer]
                draw.polygon(points, fill=col)
        for k in range(18):
            yy = horizon + rng.uniform(0.0, 0.4) * height
            x0 = 0 if rng.random() < 0.5 else width * rng.uniform(0.55, 0.85)
            x1 = width * rng.uniform(0.1, 0.3) if x0 == 0 else width
            draw.line([(x0, yy), (x1, yy + rng.uniform(-8, 8) * s)],
                      fill=pal["rock_d"], width=max(1, int(2 * s)))

    # Water plane.
    water_frac = theme["water"]
    water_y = horizon + height * (0.04 if water_frac > 0 else 0)
    if water_frac > 0:
        water_bottom = min(height, water_y + height * (0.18 + water_frac * 0.55))
        draw.rectangle([0, water_y, width, water_bottom], fill=pal["water"])
        # Reflection gradient overlay.
        ov = Image.new("RGBA", (width, height), (0, 0, 0, 0))
        od = ImageDraw.Draw(ov)
        od.rectangle([0, water_y, width, water_bottom],
                     fill=pal["sky_bottom"] + (40,))
        image = composite_overlay(image, ov)
        draw = ImageDraw.Draw(image)
        sun_x = rng.uniform(0.2, 0.8) * width
        for _ in range(int(rng.integers(90, 220))):
            frac = rng.uniform(0, 1) ** 1.3
            y = water_y + 0.06 * height + frac * (water_bottom - water_y - 0.06 * height)
            spread = width * (0.06 + 0.46 * frac)
            x = sun_x + rng.uniform(-1, 1) * spread
            length = rng.uniform(0.012, 0.075) * width * (0.5 + frac)
            col = pal["sun"] if rng.random() < 0.6 else pal["water_l"]
            draw.line([(x - length, y), (x + length, y)], fill=col,
                      width=max(1, int(round(rng.uniform(1, 3.2) * s))))
        # Lake/reeds/bank.
        if theme["ground"] in ("lake", "valley", "dusk"):
            bank_y = water_bottom - height * rng.uniform(0.0, 0.05)
            side = int(rng.integers(2))
            if side == 0:
                poly = [(0, height), (0, bank_y),
                        (width * 0.30, bank_y - 0.02 * height),
                        (width * 0.48, height)]
            else:
                poly = [(width, height), (width, bank_y),
                        (width * 0.70, bank_y - 0.02 * height),
                        (width * 0.52, height)]
            draw.polygon(poly, fill=pal["rock_d"], outline=pal["outline"])
            grass_blades(draw, width * 0.0 if side == 0 else width * 0.55,
                         width * 0.45 if side == 0 else width,
                         bank_y, height, [pal["grass"], pal["grass_l"],
                                          pal["grass_d"]], rng,
                         int(rng.integers(80, 180)), s)

    # Ground plane (meadow/forest/etc).
    ground_y = horizon + height * (0.06 if water_frac == 0 else
                                   min(0.45, 0.2 + water_frac * 0.3))
    if theme["ground"] not in ("coast",) or water_frac == 0:
        if theme["ground"] == "coast":
            # Cliffs left/right and sea already drawn.
            for side in (0, 1):
                x0 = 0 if side == 0 else width
                direction = 1 if side == 0 else -1
                poly = [(x0, height), (x0, height * 0.45),
                        (x0 + direction * width * 0.34, height * 0.56),
                        (x0 + direction * width * 0.44, height * 0.78),
                        (x0 + direction * width * 0.38, height)]
                draw.polygon(poly, fill=pal["rock"],
                             outline=pal["outline"])
                for _ in range(int(rng.integers(8, 16))):
                    px = x0 + direction * rng.uniform(0.02, 0.38) * width
                    py = rng.uniform(0.55, 0.95) * height
                    draw.line([(px, py), (px + direction * 0.03 * width,
                                          py + rng.uniform(0.02, 0.08) * height)],
                              fill=pal["rock_d"], width=max(1, int(2 * s)))
        elif theme["ground"] in ("snow", "desert"):
            base_col = pal["snow"] if theme["ground"] == "snow" else \
                hsv(jitter_hue(rng, 0.08), 0.55, 0.88)
            pts = [(0, height), (0, ground_y)]
            for i in range(1, 13):
                x = i / 12.0 * width
                y = ground_y + math.sin(i * 1.1 + rng.random()) * 0.035 * height
                pts.append((x, y))
            pts.append((width, height))
            draw.polygon(pts, fill=base_col)
            # Dune/snow contour lines.
            for _ in range(int(rng.integers(12, 32))):
                y = rng.uniform(ground_y + 0.04 * height, height)
                x = rng.uniform(-0.1, 0.8) * width
                L = rng.uniform(0.08, 0.35) * width
                col = pal["rock_d"] if theme["ground"] == "desert" else \
                    (190, 200, 215)
                draw.line([(x, y), (x + L, y + rng.uniform(-0.02, 0.02) * height)],
                          fill=col, width=max(1, int(round(rng.uniform(1, 3) * s))))
        elif theme["ground"] in ("meadow", "forest", "autumn", "town",
                                 "valley", "lake", "jungle"):
            pts = [(0, height), (0, ground_y)]
            for i in range(1, 14):
                x = i / 13.0 * width
                y = ground_y + math.sin(i * 1.2 + t * 1.5 + rng.random()) * \
                    0.03 * height
                pts.append((x, y))
            pts.append((width, height))
            if theme["ground"] == "jungle":
                col = pal["grass_d"]
            else:
                col = pal["grass"]
            draw.polygon(pts, fill=col)
            # Lighter/darker rolling patches.
            for _ in range(3):
                cy = rng.uniform(ground_y + 0.05 * height, height * 1.05)
                cx = rng.uniform(0.0, 1.0) * width
                rx = rng.uniform(0.25, 0.55) * width
                ry = rng.uniform(0.04, 0.11) * height
                fill = pal["grass_l"] if rng.random() < 0.5 else pal["grass_d"]
                draw.ellipse([cx - rx, cy - ry, cx + rx, cy + ry], fill=fill)
            if theme["ground"] == "town":
                # Cobblestone/path strip.
                path_y = ground_y + 0.16 * height
                draw.polygon([(0, height), (width * 0.25, path_y),
                              (width * 0.72, path_y), (width, height)],
                             fill=pal["rock_l"])
                for row in range(8):
                    yy = path_y + row * (height - path_y) / 8.0
                    for col in range(20):
                        xx = (col + (0.5 if row % 2 else 0)) * width / 20.0
                        draw.rectangle([xx, yy, xx + width / 26.0, yy + 3 * s],
                                       outline=pal["rock_d"])
            if theme["ground"] == "jungle":
                # Vines and large foreground leaves.
                for _ in range(int(rng.integers(40, 80))):
                    x = rng.uniform(0, width)
                    y = rng.uniform(ground_y - 0.05 * height, height)
                    L = rng.uniform(0.05, 0.13) * height
                    col = [pal["grass"], pal["grass_l"], pal["moss"],
                           pal["grass_d"]][int(rng.integers(4))]
                    draw_leaf(draw, x, y, L, L * rng.uniform(0.25, 0.42),
                              rng.uniform(0, 6.28), col,
                              vein_color=pal["grass_l"],
                              outline=pal["outline"] if rng.random() < 0.3 else None)

    # Trees (conifers or broadleaf clusters).
    tree_base = horizon + height * (0.05 if water_frac == 0 else 0.13)
    if theme["ground"] == "autumn":
        for _ in range(int(rng.integers(10, 18))):
            x = rng.uniform(0, width)
            base = rng.uniform(0.55, 0.85) * height
            th = height * rng.uniform(0.16, 0.36)
            tw = width * rng.uniform(0.012, 0.03)
            draw.polygon([(x - tw, base), (x + tw, base),
                          (x + tw * 0.4, base - th), (x - tw * 0.4, base - th)],
                         fill=pal["trunk"], outline=pal["outline"])
            # Branch strokes.
            for b in range(int(rng.integers(4, 9))):
                by = base - th * rng.uniform(0.35, 0.95)
                direction = 1 if rng.random() < 0.5 else -1
                draw.line([(x, by), (x + direction * rng.uniform(0.02, 0.06) * width,
                                     by - rng.uniform(0.02, 0.06) * height)],
                          fill=pal["trunk"], width=max(2, int(4 * s)))
            # Colored autumn canopy blobs.
            for _ in range(int(rng.integers(18, 40))):
                cx = x + rng.normal(0, 0.045) * width
                cy = base - th * rng.uniform(0.55, 1.12)
                r = rng.uniform(0.012, 0.038) * height
                col = [hsv(jitter_hue(rng, 0.06), 0.8, rng.uniform(0.55, 0.95)),
                       hsv(jitter_hue(rng, 0.10), 0.85, rng.uniform(0.5, 0.9)),
                       hsv(jitter_hue(rng, 0.01), 0.75, rng.uniform(0.5, 0.85))][
                    int(rng.integers(3))]
                draw.ellipse([cx - r, cy - r, cx + r, cy + r], fill=col)
            for _ in range(int(rng.integers(40, 90))):
                lx = rng.uniform(0, width)
                ly = rng.uniform(0.75, 1.0) * height
                draw.ellipse([lx - 2 * s, ly - 2 * s, lx + 2 * s, ly + 2 * s],
                             fill=hsv(jitter_hue(rng, 0.07), 0.8, 0.7))
    else:
        tree_count = theme["trees"]
        if theme["ground"] == "desert":
            tree_count = int(rng.integers(10, 28))
        for _ in range(tree_count):
            x = rng.uniform(-0.02, 1.02) * width
            if theme["ground"] == "desert":
                # Cactus silhouettes.
                bh = rng.uniform(0.05, 0.16) * height
                bw = bh * rng.uniform(0.12, 0.2)
                by = rng.uniform(0.62, 0.88) * height
                col = pal["grass_d"]
                draw.rounded_rectangle([x - bw / 2, by - bh, x + bw / 2, by],
                                       radius=bw / 2, fill=col)
                for side in (-1, 1):
                    if rng.random() < 0.7:
                        ay = by - bh * rng.uniform(0.35, 0.7)
                        draw.line([(x + side * bw / 2, ay),
                                   (x + side * bw * 1.6, ay - bh * 0.12),
                                   (x + side * bw * 1.6, ay - bh * 0.42)],
                                  fill=col, width=max(2, int(bw * 0.8)))
            else:
                th = height * rng.uniform(0.10, 0.27)
                tw = th * rng.uniform(0.34, 0.52)
                base = tree_base + rng.uniform(-0.03, 0.10) * height
                if theme["ground"] in ("jungle", "valley"):
                    # Broadleaf blobs instead of conifers.
                    trunk_w = tw * 0.07
                    draw.line([(x, base), (x, base - th * 0.6)],
                              fill=pal["trunk"], width=max(2, int(trunk_w)))
                    for _ in range(int(rng.integers(8, 18))):
                        r = th * rng.uniform(0.12, 0.32)
                        cx = x + rng.normal(0, tw * 0.3)
                        cy = base - th * rng.uniform(0.55, 1.05)
                        col = pal["grass_d"] if rng.random() < 0.4 else \
                            pal["grass"]
                        draw.ellipse([cx - r, cy - r, cx + r, cy + r],
                                     fill=col, outline=pal["outline"]
                                     if rng.random() < 0.25 else None)
                else:
                    colors = {"trunk": pal["trunk"], "light": pal["grass_l"],
                              "dark": pal["grass_d"], "outline": pal["outline"]}
                    conifer(draw, x, base, th, tw, colors, rng)

    # Town / village.
    if theme["ground"] == "town" or kind in ("test_terrain_valley",):
        count = int(rng.integers(5, 10))
        for i in range(count):
            x = (i + rng.uniform(0.1, 0.9)) / count * width
            bw = width * rng.uniform(0.055, 0.12)
            bh = height * rng.uniform(0.07, 0.16)
            base = horizon + height * rng.uniform(0.12, 0.2)
            wall = [pal["snow"], pal["rock_l"], pal["wood"]][int(rng.integers(3))]
            draw.rectangle([x - bw / 2, base - bh, x + bw / 2, base],
                           fill=wall, outline=pal["outline"],
                           width=max(1, int(2 * s)))
            roof_h = bh * rng.uniform(0.35, 0.6)
            draw.polygon([(x - bw * 0.62, base - bh),
                          (x, base - bh - roof_h),
                          (x + bw * 0.62, base - bh)],
                         fill=pal["rock_d"], outline=pal["outline"])
            for wy in range(2):
                for wx in range(3):
                    if rng.random() < 0.75:
                        px = x - bw * 0.32 + wx * bw * 0.32
                        py = base - bh * (0.28 + wy * 0.4)
                        ww = bw * 0.11
                        wh = bh * 0.14
                        draw.rectangle([px - ww, py - wh, px + ww, py + wh],
                                       fill=pal["sun"] if rng.random() < 0.5
                                       else (32, 38, 52))
            if rng.random() < 0.5:
                draw.line([(x + bw * 0.2, base - bh - roof_h * 0.5),
                           (x + bw * 0.2, base - bh - roof_h * 1.2)],
                          fill=pal["rock_d"], width=max(2, int(3 * s)))

    # Foreground details.
    if theme["trees"] > 0 and theme["ground"] not in ("desert",):
        grass_blades(draw, 0, width, ground_y + 0.08 * height, height,
                     [pal["grass"], pal["grass_l"], pal["grass_d"]], rng,
                     int(rng.integers(260, 650)), s)
    if theme["trees"] == 0 or theme["ground"] in ("desert", "snow", "coast"):
        boulder_count = int(rng.integers(3, 8))
        for _ in range(boulder_count):
            bw = width * rng.uniform(0.035, 0.11)
            bh = height * rng.uniform(0.04, 0.10)
            colors = {"rock": pal["rock"], "light": pal["rock_l"],
                      "dark": pal["rock_d"], "outline": pal["outline"],
                      "moss": pal["moss"]}
            boulder(draw, rng.uniform(0.02, 0.98) * width,
                    rng.uniform(0.72, 0.95) * height, bw, bh, colors, rng)
    if kind in ("meadow_dawn", "val_alpine_lake", "test_terrain_valley",
                "canyon_river"):
        for _ in range(int(rng.integers(20, 70))):
            x = rng.uniform(0, width)
            y = rng.uniform(ground_y + 0.08 * height, height)
            r = rng.uniform(1.5, 4.0) * s
            col = pal["accent"] if rng.random() < 0.55 else pal["snow"]
            draw.ellipse([x - r, y - r, x + r, y + r], fill=col)
    if theme["ground"] == "snow":
        for _ in range(int(rng.integers(60, 180))):
            x = rng.uniform(0, width)
            y = rng.uniform(0, height)
            r = rng.uniform(0.8, 2.6) * s
            draw.ellipse([x - r, y - r, x + r, y + r],
                         fill=(245, 248, 252) if rng.random() < 0.7 else
                         (210, 220, 232))
    # Birds / particles for life.
    if kind in ("rocky_coast", "dusk_reflection", "val_alpine_lake"):
        for _ in range(int(rng.integers(5, 14))):
            bx = rng.uniform(0.05, 0.95) * width
            by = rng.uniform(0.08, 0.4) * height
            wspan = rng.uniform(0.008, 0.02) * width
            draw.line([(bx - wspan, by), (bx, by - wspan * 0.4),
                       (bx + wspan, by)], fill=pal["outline"],
                      width=max(1, int(2 * s)))
    return finish(image, width, height, rng, grain=0.018), None


# --------------------------------------------------------------------------
# Architecture / urban families


def architecture(width, height, t, rng, kind):
    s = height / 720.0
    lw = max(1, int(round(1.5 * s)))
    if kind in ("industrial_pipes", "val_factory_pipes"):
        dark = kind == "industrial_pipes"
        pal = cliff_palette(rng, dark=dark)
        if dark:
            image = background_gradient(width, height, (14, 20, 28),
                                        (36, 46, 58))
        else:
            image = sky_and_clouds(
                width, height, rng, hsv(rng.uniform(0.02, 0.12), 0.55, 0.55),
                hsv(rng.uniform(0.90, 1.0), 0.45, 0.95),
                cloud_count=5, sun=True, sun_color=(255, 196, 120))
        draw = ImageDraw.Draw(image)
        # Ground / floor.
        ground_y = height * rng.uniform(0.76, 0.86)
        draw.rectangle([0, ground_y, width, height], fill=pal["bg0"])
        # Distant tanks / silos.
        for i in range(int(rng.integers(2, 5))):
            cx = (i + 0.5) / 4 * width + rng.uniform(-0.05, 0.05) * width
            tw = width * rng.uniform(0.12, 0.22)
            th = height * rng.uniform(0.28, 0.5)
            draw.rectangle([cx - tw / 2, ground_y - th, cx + tw / 2, ground_y],
                           fill=pal["rock_d"], outline=pal["rock_l"],
                           width=lw)
            draw.ellipse([cx - tw / 2, ground_y - th - tw * 0.18,
                          cx + tw / 2, ground_y - th + tw * 0.18],
                         fill=pal["rock"], outline=pal["rock_l"], width=lw)
            for row in range(int(rng.integers(3, 7))):
                yy = ground_y - th + row * th / 6.0
                draw.line([(cx - tw / 2, yy), (cx + tw / 2, yy)],
                          fill=pal["rock_l"], width=max(1, int(1.5 * s)))
        # Pipe racks: horizontal/vertical colored pipes with highlight edges.
        pipe_colors = [hsv(jitter_hue(rng, h), rng.uniform(0.35, 0.75),
                           rng.uniform(0.4, 0.82))
                       for h in (0.02, 0.08, 0.55, 0.32, 0.95)]
        for _ in range(int(rng.integers(14, 26))):
            horizontal = rng.random() < 0.65
            col = pipe_colors[int(rng.integers(len(pipe_colors)))]
            thick = max(2.0, rng.uniform(3.0, 14.0) * s)
            if horizontal:
                y = rng.uniform(0.18, 0.86) * height
                x0 = rng.uniform(-0.05, 0.5) * width
                x1 = x0 + rng.uniform(0.25, 1.1) * width
                draw.line([(x0, y), (x1, y)], fill=col, width=int(thick))
                draw.line([(x0, y - thick * 0.25), (x1, y - thick * 0.25)],
                          fill=tuple(min(255, int(c * 1.45)) for c in col),
                          width=max(1, int(thick * 0.22)))
                draw.line([(x0, y + thick * 0.28), (x1, y + thick * 0.28)],
                          fill=tuple(int(c * 0.5) for c in col),
                          width=max(1, int(thick * 0.22)))
                # Flange rings.
                for fx in np.linspace(x0, x1, int(rng.integers(2, 6))):
                    fr = thick * 0.75
                    draw.rectangle([fx - fr * 0.3, y - fr, fx + fr * 0.3,
                                    y + fr], fill=pal["rock_l"],
                                   outline=pal["rock_d"])
            else:
                x = rng.uniform(0.05, 0.95) * width
                y0 = rng.uniform(0.1, 0.5) * height
                y1 = y0 + rng.uniform(0.2, 0.7) * height
                draw.line([(x, y0), (x, y1)], fill=col, width=int(thick))
                draw.line([(x - thick * 0.25, y0), (x - thick * 0.25, y1)],
                          fill=tuple(min(255, int(c * 1.45)) for c in col),
                          width=max(1, int(thick * 0.22)))
        # Valves / gauges / ladders / warning signs.
        for _ in range(int(rng.integers(8, 20))):
            cx = rng.uniform(0.05, 0.95) * width
            cy = rng.uniform(0.15, 0.8) * height
            r = rng.uniform(4.0, 12.0) * s
            draw.ellipse([cx - r, cy - r, cx + r, cy + r],
                         outline=pal["accent"], width=max(2, int(2 * s)))
            draw.line([(cx - r, cy), (cx + r, cy)], fill=pal["accent"],
                      width=max(1, int(1.5 * s)))
            draw.line([(cx, cy - r), (cx, cy + r)], fill=pal["accent"],
                      width=max(1, int(1.5 * s)))
        for _ in range(int(rng.integers(2, 5))):
            lx = rng.uniform(0.05, 0.9) * width
            ly0 = rng.uniform(0.25, 0.55) * height
            lh = rng.uniform(0.2, 0.45) * height
            lw_ = rng.uniform(10, 22) * s
            for side in (-1, 1):
                draw.line([(lx + side * lw_ / 2, ly0),
                           (lx + side * lw_ / 2, ly0 + lh)],
                          fill=pal["rock_l"], width=max(2, int(2.5 * s)))
            for rr in range(int(lh / max(8 * s, 4))):
                yy = ly0 + rr * max(8 * s, 4)
                draw.line([(lx - lw_ / 2, yy), (lx + lw_ / 2, yy)],
                          fill=pal["rock"], width=max(1, int(1.5 * s)))
        # Steam puffs.
        overlay = Image.new("RGBA", (width, height), (0, 0, 0, 0))
        od = ImageDraw.Draw(overlay)
        for _ in range(int(rng.integers(3, 8))):
            cx = rng.uniform(0.05, 0.95) * width
            cy = rng.uniform(0.2, 0.7) * height
            for j in range(8):
                r = rng.uniform(0.02, 0.08) * height
                ox = cx + rng.uniform(-0.06, 0.06) * width + j * 0.01 * width
                oy = cy - j * 0.025 * height
                od.ellipse([ox - r, oy - r, ox + r, oy + r],
                           fill=(210, 220, 230, int(rng.uniform(12, 36))))
        image = composite_overlay(image, overlay)
        draw = ImageDraw.Draw(image)
        # Warning signs / small labels.
        mask = Image.new("L", (width, height), 0)
        for i in range(int(rng.integers(2, 6))):
            sx = rng.uniform(0.05, 0.85) * width
            sy = rng.uniform(0.2, 0.8) * height
            sw = rng.uniform(0.05, 0.11) * width
            sh = sw * 0.55
            draw.rectangle([sx, sy, sx + sw, sy + sh],
                           fill=pal["accent2"], outline=(20, 20, 20), width=lw)
            draw_textbox(draw, mask, (sx + sw * 0.1, sy + sh * 0.2),
                         rng.choice(["CAUTION", "DANGER", "VALVE 12", "P-04",
                                     "HIGH PRESSURE"]),
                         sh * 0.42, (18, 18, 18))
        return finish(image, width, height, rng, grain=0.02), mask

    if kind in ("facade_brick", "glass_tower", "cathedral_glass"):
        base_h = {"facade_brick": 0.06, "glass_tower": 0.56,
                  "cathedral_glass": 0.08}[kind]
        pal = cliff_palette(rng, dark=False)
        pal["wall"] = hsv(jitter_hue(rng, base_h), 0.42, 0.52)
        pal["wall_l"] = hsv(jitter_hue(rng, base_h), 0.35, 0.72)
        pal["wall_d"] = hsv(jitter_hue(rng, base_h), 0.45, 0.3)
        pal["glass"] = hsv(jitter_hue(rng, 0.56), 0.55, 0.62)
        pal["glass_l"] = hsv(jitter_hue(rng, 0.52), 0.35, 0.88)
        image = background_gradient(width, height, pal["sky_top"] if "sky_top" in pal else (130, 170, 215),
                                    (225, 235, 245))
        draw = ImageDraw.Draw(image)
        if kind == "glass_tower":
            # Skyline silhouettes + glass tower grid.
            for i in range(int(rng.integers(3, 7))):
                bx = (i + 0.5) / 6.5 * width + rng.uniform(-0.04, 0.04) * width
                bw = width * rng.uniform(0.1, 0.2)
                bh = height * rng.uniform(0.25, 0.65)
                draw.rectangle([bx - bw / 2, height - bh, bx + bw / 2, height],
                               fill=hsv(jitter_hue(rng, 0.58), 0.25, 0.38))
                for wy in range(int(bh / (0.035 * height))):
                    for wx in range(int(bw / (0.03 * width))):
                        if rng.random() < 0.25:
                            px = bx - bw / 2 + wx * 0.03 * width
                            py = height - bh + wy * 0.035 * height
                            draw.rectangle([px, py, px + 0.016 * width,
                                            py + 0.015 * height],
                                           fill=(230, 215, 160))
            tx0 = width * rng.uniform(0.12, 0.22)
            tx1 = width * rng.uniform(0.66, 0.88)
            ty0 = 0
            ty1 = height * rng.uniform(0.78, 0.94)
            cols = int(rng.integers(12, 20))
            rows = int(rng.integers(18, 28))
            cw = (tx1 - tx0) / cols
            rh = (ty1 - ty0) / rows
            for r in range(rows):
                for c in range(cols):
                    x0 = tx0 + c * cw
                    y0 = ty0 + r * rh
                    shade = 0.55 + 0.35 * math.sin(
                        (c / cols) * 4.0 + (r / rows) * 2.4 + t * 1.5)
                    refl = 0.25 * math.sin((c + r) * 0.7 + rng.uniform(-0.2, 0.2))
                    col = hsv(jitter_hue(rng, 0.55 + 0.05 * math.sin(c * 0.4)),
                              0.42 + 0.2 * shade, 0.40 + 0.35 * shade + refl)
                    if rng.random() < 0.08:
                        col = (250, 224, 150)
                    draw.rectangle([x0 + 1, y0 + 1, x0 + cw - 1, y0 + rh - 1],
                                   fill=col)
            for c in range(cols + 1):
                x = tx0 + c * cw
                draw.line([(x, ty0), (x, ty1)], fill=pal["glass_l"],
                          width=max(1, int(2 * s)))
            for r in range(rows + 1):
                y = ty0 + r * rh
                draw.line([(tx0, y), (tx1, y)], fill=pal["glass_l"],
                          width=max(1, int(1.5 * s)))
            # Street level and lamps.
            draw.rectangle([0, ty1, width, height], fill=(36, 42, 52))
            for _ in range(int(rng.integers(4, 9))):
                lx = rng.uniform(0.02, 0.98) * width
                draw.line([(lx, ty1), (lx, height * 0.86)], fill=(70, 78, 90),
                          width=max(2, int(3 * s)))
                draw.ellipse([lx - 5 * s, height * 0.84, lx + 5 * s,
                              height * 0.87], fill=(255, 226, 150))
            return finish(image, width, height, rng, grain=0.015), None

        if kind == "cathedral_glass":
            # Stone wall with tall arched stained-glass windows.
            draw.rectangle([0, 0, width, height], fill=pal["wall_d"])
            for col in range(int(rng.integers(3, 5))):
                x0 = width * (0.06 + col * 0.22)
                x1 = x0 + width * 0.17
                y0 = height * 0.10
                y1 = height * 0.72
                arch_h = (x1 - x0) * 0.5
                draw.rectangle([x0 - 14 * s, y0, x1 + 14 * s, height],
                               fill=pal["wall"])
                draw.rectangle([x0, y0, x1, y1], fill=(34, 38, 52))
                # Stained glass mosaic.
                cells_x, cells_y = 8, 20
                for r in range(cells_y):
                    for c in range(cells_x):
                        if r < 3:
                            # rounded top approximate.
                            cx_r = abs(c - (cells_x - 1) / 2.0)
                            if cx_r > (r + 0.5) * 0.9 + 1.0:
                                continue
                        gx0 = x0 + c * (x1 - x0) / cells_x
                        gy0 = y0 + r * (y1 - y0) / cells_y
                        col = hsv(jitter_hue(rng, rng.random()), 0.72,
                                  0.55 + 0.35 * rng.random())
                        draw.polygon([
                            (gx0 + 1, gy0 + 1),
                            (gx0 + (x1 - x0) / cells_x * 0.5, gy0 + 2),
                            (gx0 + (x1 - x0) / cells_x - 1, gy0 + 1),
                            (gx0 + (x1 - x0) / cells_x - 2,
                             gy0 + (y1 - y0) / cells_y - 1),
                            (gx0 + 2, gy0 + (y1 - y0) / cells_y - 2),
                        ], fill=col)
                # Tracery: vertical mullions + arches.
                mid = (x0 + x1) / 2
                draw.line([(mid, y0 + arch_h * 0.4), (mid, y1)],
                          fill=(22, 24, 32), width=max(2, int(4 * s)))
                for k in (0.25, 0.5, 0.75):
                    yy = y0 + (y1 - y0) * k
                    draw.line([(x0, yy), (x1, yy)], fill=(22, 24, 32),
                              width=max(1, int(2 * s)))
                draw.arc([x0, y0 - arch_h * 0.3, x1, y0 + arch_h * 1.3],
                         180, 360, fill=(22, 24, 32), width=max(2, int(4 * s)))
            # Light beams and floor tiles.
            overlay = Image.new("RGBA", (width, height), (0, 0, 0, 0))
            od = ImageDraw.Draw(overlay)
            for _ in range(4):
                bx = rng.uniform(0.1, 0.9) * width
                od.polygon([(bx, height * 0.25), (bx + 80 * s, height * 0.25),
                            (bx + 220 * s, height), (bx - 40 * s, height)],
                           fill=(255, 235, 190, 14))
            image = composite_overlay(image, overlay)
            draw = ImageDraw.Draw(image)
            for row in range(6):
                y = height * 0.8 + row * height * 0.035
                draw.line([(0, y), (width, y)], fill=pal["wall_l"],
                          width=max(1, int(1.5 * s)))
            return finish(image, width, height, rng, grain=0.018), None

        # Brick facade.
        base_x0 = width * rng.uniform(0.02, 0.08)
        base_x1 = width * rng.uniform(0.92, 0.98)
        brick = pal["wall"]
        for row in range(int(height / (14 * s)) + 2):
            y0 = row * 14 * s
            offset = (row % 2) * 18 * s
            for col in range(int(width / (36 * s)) + 3):
                x0 = col * 36 * s - offset
                colr = hsv(jitter_hue(rng, base_h, 0.02), 0.40,
                           0.42 + 0.18 * rng.random())
                draw.rectangle([x0, y0, x0 + 34 * s, y0 + 12 * s],
                               fill=colr, outline=pal["wall_d"], width=1)
        # Windows and balconies.
        rows = int(rng.integers(3, 6))
        cols = int(rng.integers(4, 7))
        for r in range(rows):
            for c in range(cols):
                wx0 = width * (0.12 + c * 0.17)
                wy0 = height * (0.12 + r * 0.17)
                ww = width * 0.10
                wh = height * 0.12
                draw.rectangle([wx0 - 6 * s, wy0 - 6 * s, wx0 + ww + 6 * s,
                                wy0 + wh + 6 * s], fill=pal["rock_l"],
                               outline=pal["wall_d"], width=lw)
                draw.rectangle([wx0, wy0, wx0 + ww, wy0 + wh],
                               fill=pal["glass"])
                # Glass reflection diagonal bands.
                for k in range(3):
                    x = wx0 + rng.uniform(0, ww)
                    draw.line([(x, wy0), (x + ww * 0.3, wy0 + wh)],
                              fill=pal["glass_l"],
                              width=max(1, int(2 * s)))
                if rng.random() < 0.45:
                    draw.rectangle([wx0 - 8 * s, wy0 + wh * 0.35,
                                    wx0 + ww + 8 * s, wy0 + wh * 0.45],
                                   fill=(28, 30, 36))
                    for b in range(8):
                        bx = wx0 - 8 * s + b * (ww + 16 * s) / 7
                        draw.line([(bx, wy0 + wh * 0.38),
                                   (bx, wy0 + wh + 10 * s)],
                                  fill=(28, 30, 36), width=max(1, int(1.5 * s)))
                for mx in (0.33, 0.66):
                    draw.line([(wx0 + ww * mx, wy0),
                               (wx0 + ww * mx, wy0 + wh)],
                              fill=pal["wall_l"], width=max(1, int(2 * s)))
                draw.line([(wx0, wy0 + wh * 0.5),
                           (wx0 + ww, wy0 + wh * 0.5)],
                          fill=pal["wall_l"], width=max(1, int(2 * s)))
        # Drainpipes, cables and ivy.
        for _ in range(3):
            px = rng.uniform(0.08, 0.92) * width
            draw.line([(px, 0), (px, height)], fill=pal["rock_d"],
                      width=max(3, int(5 * s)))
            for yy in range(int(height / (0.12 * height))):
                draw.rectangle([px - 5 * s, yy * 0.12 * height,
                                px + 5 * s, yy * 0.12 * height + 4 * s],
                               fill=pal["rock_l"])
        for _ in range(int(rng.integers(2, 5))):
            y0 = rng.uniform(0.08, 0.6) * height
            pts = [(x, y0 + math.sin(x * 0.01) * 12 * s)
                   for x in np.linspace(0, width, 14)]
            draw.line(pts, fill=(26, 26, 30), width=max(1, int(1.5 * s)))
        for _ in range(int(rng.integers(20, 60))):
            cx = rng.uniform(0.05, 0.95) * width
            cy = rng.uniform(0.05, 0.85) * height
            r = rng.uniform(4, 10) * s
            draw.ellipse([cx - r, cy - r * 0.7, cx + r, cy + r * 0.7],
                         fill=hsv(0.33, 0.62, rng.uniform(0.32, 0.55)))
        return finish(image, width, height, rng, grain=0.018), None

    if kind in ("bridge_truss",):
        pal = cliff_palette(rng, dark=False)
        image = sky_and_clouds(width, height, rng, (120, 170, 225),
                               (225, 238, 248), cloud_count=5)
        draw = ImageDraw.Draw(image)
        water_y = height * 0.68
        draw.rectangle([0, water_y, width, height], fill=(46, 92, 128))
        for _ in range(140):
            y = rng.uniform(water_y, height)
            x = rng.uniform(-0.05, 1.0) * width
            L = rng.uniform(0.02, 0.12) * width
            draw.line([(x, y), (x + L, y)], fill=(120, 170, 200),
                      width=max(1, int(2 * s)))
        deck_y = height * 0.48
        steel = hsv(jitter_hue(rng, 0.02), 0.55, 0.46)
        steel_l = hsv(jitter_hue(rng, 0.02), 0.45, 0.68)
        steel_d = hsv(jitter_hue(rng, 0.02), 0.55, 0.24)
        x0, x1 = -0.02 * width, 1.02 * width
        draw.rectangle([x0, deck_y, x1, deck_y + 30 * s], fill=steel,
                       outline=steel_d, width=lw)
        draw.rectangle([x0, deck_y - 6 * s, x1, deck_y + 4 * s],
                       fill=steel_l)
        top_y = deck_y - height * rng.uniform(0.16, 0.24)
        panels = 12
        for i in range(panels):
            xa = x0 + (x1 - x0) * i / panels
            xb = x0 + (x1 - x0) * (i + 1) / panels
            # Vertical posts.
            draw.line([(xa, deck_y), (xa, top_y)], fill=steel,
                      width=max(3, int(6 * s)))
            draw.line([(xa - 1 * s, deck_y), (xa - 1 * s, top_y)],
                      fill=steel_l, width=max(1, int(1.5 * s)))
            # Diagonals.
            if i % 2 == 0:
                draw.line([(xa, top_y), (xb, deck_y)], fill=steel,
                          width=max(2, int(4 * s)))
            else:
                draw.line([(xa, deck_y), (xb, top_y)], fill=steel,
                          width=max(2, int(4 * s)))
            draw.line([(xa, top_y), (xb, top_y)], fill=steel_l,
                      width=max(3, int(5 * s)))
            # Gusset plates/rivets.
            for gx, gy in ((xa, deck_y), (xa, top_y)):
                for rr in range(4):
                    draw.ellipse([gx - 4 * s + rr * 1.5 * s,
                                  gy - 4 * s, gx - 1 * s + rr * 1.5 * s,
                                  gy - 1 * s], fill=steel_l)
        # Railing and cables.
        for i in range(60):
            x = x0 + (x1 - x0) * i / 59
            draw.line([(x, deck_y - 6 * s), (x, deck_y - 22 * s)],
                      fill=steel_d, width=max(1, int(1.5 * s)))
        draw.line([(x0, deck_y - 22 * s), (x1, deck_y - 22 * s)],
                  fill=steel_d, width=max(2, int(2.5 * s)))
        for k in range(3):
            y0 = top_y - 0.04 * height
            pts = [(x, y0 + math.sin(x / width * 3.14) * 20 * s)
                   for x in np.linspace(x0, x1, 24)]
            draw.line(pts, fill=(40, 44, 52), width=max(2, int(3 * s)))
        # Bridge piers and reflections.
        for px in (0.18 * width, 0.82 * width):
            draw.rectangle([px - 18 * s, deck_y + 30 * s, px + 18 * s, height],
                           fill=pal["rock_d"])
            for yy in range(6):
                draw.line([(px - 18 * s, deck_y + (40 + yy * 22) * s),
                           (px + 18 * s, deck_y + (40 + yy * 22) * s)],
                          fill=pal["rock"])
        return finish(image, width, height, rng, grain=0.018), None

    if kind in ("roof_tiles",):
        pal = cliff_palette(rng, dark=False)
        pal["wall"] = hsv(jitter_hue(rng, 0.06), 0.42, 0.5)
        pal["wall_d"] = hsv(jitter_hue(rng, 0.06), 0.45, 0.28)
        image = sky_and_clouds(width, height, rng, (120, 175, 230),
                               (230, 240, 250), cloud_count=4)
        draw = ImageDraw.Draw(image)
        # Two angled roof planes meeting at a ridge.
        ridge_x, ridge_y = width * rng.uniform(0.42, 0.58), height * 0.08
        eigth = height
        left = [(0, height * 0.38), (ridge_x, ridge_y),
                (width * 0.5, height * 0.65), (0, height)]
        right = [(ridge_x, ridge_y), (width, height * 0.30),
                 (width, height), (width * 0.5, height * 0.65)]
        roof_base = hsv(jitter_hue(rng, 0.03), 0.58, 0.42)
        draw.polygon(left, fill=roof_base)
        draw.polygon(right, fill=tuple(int(c * 0.8) for c in roof_base))
        # Tile rows on each plane.
        for side, quad in ((0, left), (1, right)):
            rows = 22
            for r in range(rows):
                frac = r / rows
                y = height * (0.18 + 0.80 * frac)
                # Horizontal row line clipped roughly to plane width.
                if side == 0:
                    xa = ridge_x * (1 - frac) + 0 * frac
                    xb = ridge_x * (1 - frac) + width * 0.5 * frac
                else:
                    xa = ridge_x + (width - ridge_x) * frac
                    xb = ridge_x + (width * 0.5 - ridge_x) * frac
                draw.line([(xa, y), (xb, y)],
                          fill=tuple(int(c * 0.55) for c in roof_base),
                          width=max(1, int(2.5 * s)))
                tiles = 26
                for c in range(tiles):
                    u = (c + (0.5 if r % 2 else 0)) / tiles
                    tx = xa + (xb - xa) * u
                    ty = y
                    tw = abs(xb - xa) / tiles * 0.9
                    th = height / rows * 0.88
                    col = hsv(jitter_hue(rng, 0.04, 0.025), 0.55,
                              0.36 + 0.22 * rng.random())
                    draw.pieslice([tx - tw / 2, ty - th / 2,
                                   tx + tw / 2, ty + th * 1.4],
                                  0, 180, fill=col,
                                  outline=tuple(int(c * 0.55) for c in col))
        # Ridge cap.
        draw.line([(ridge_x, ridge_y), (width * 0.5, height * 0.65)],
                  fill=pal["rock_l"], width=max(4, int(8 * s)))
        # Chimney, antenna, skylight.
        cx = width * rng.uniform(0.15, 0.35)
        cy = height * rng.uniform(0.45, 0.62)
        cw, ch = width * 0.07, height * 0.22
        draw.rectangle([cx - cw / 2, cy - ch, cx + cw / 2, cy],
                       fill=pal["wall"], outline=pal["wall_d"],
                       width=max(1, int(2 * s)))
        for row in range(6):
            for col in range(4):
                bx = cx - cw / 2 + col * cw / 4
                by = cy - ch + row * ch / 6
                draw.rectangle([bx + 1, by + 1, bx + cw / 4 - 1,
                                by + ch / 6 - 1],
                               outline=pal["wall_d"])
        draw.rectangle([cx - cw * 0.62, cy - ch - 10 * s,
                        cx + cw * 0.62, cy - ch + 4 * s],
                       fill=pal["rock_l"], outline=pal["wall_d"])
        ax = width * rng.uniform(0.62, 0.85)
        ay = height * rng.uniform(0.35, 0.55)
        draw.line([(ax, ay), (ax, ay - height * 0.28)], fill=(36, 40, 48),
                  width=max(2, int(3 * s)))
        for k in range(5):
            yy = ay - height * 0.28 + k * height * 0.05
            ww = (12 - k * 2) * s
            draw.line([(ax - ww, yy), (ax + ww, yy)], fill=(36, 40, 48),
                      width=max(1, int(2 * s)))
        # Skylight.
        sx = width * rng.uniform(0.55, 0.75)
        sy = height * rng.uniform(0.6, 0.78)
        sw, sh = width * 0.10, height * 0.08
        draw.polygon([(sx, sy), (sx + sw, sy - sh * 0.4),
                      (sx + sw * 0.8, sy + sh), (sx - sw * 0.15, sy + sh * 0.8)],
                     fill=(150, 190, 220), outline=pal["rock_l"],
                     width=max(2, int(3 * s)))
        draw.line([(sx + sw * 0.45, sy - sh * 0.2),
                   (sx + sw * 0.35, sy + sh * 0.9)], fill=pal["rock_l"],
                  width=max(1, int(2 * s)))
        return finish(image, width, height, rng, grain=0.018), None

    if kind in ("shelf_warehouse",):
        pal = cliff_palette(rng, dark=True)
        image = background_gradient(width, height, (22, 26, 34), (46, 52, 62))
        draw = ImageDraw.Draw(image)
        # Ceiling light strips and floor perspective lines.
        for _ in range(int(rng.integers(3, 7))):
            lx = rng.uniform(0.05, 0.8) * width
            draw.rectangle([lx, height * 0.04, lx + width * 0.14,
                            height * 0.065], fill=(235, 240, 245))
        for k in range(9):
            yy = height * 0.78 + k * height * 0.03
            draw.line([(0, yy), (width, yy)], fill=(70, 76, 88),
                      width=max(1, int(1.5 * s)))
        # Shelving uprights + beams.
        bays = int(rng.integers(3, 5))
        for bay in range(bays):
            x0 = width * (0.04 + bay * 0.31)
            x1 = x0 + width * 0.27
            for side_x in (x0, x1):
                draw.rectangle([side_x - 6 * s, height * 0.10,
                                side_x + 6 * s, height * 0.86],
                               fill=(62, 70, 82),
                               outline=(98, 108, 124), width=lw)
            for shelf in range(5):
                y = height * (0.18 + shelf * 0.15)
                draw.rectangle([x0, y, x1, y + 9 * s], fill=(92, 100, 116),
                               outline=(140, 148, 162), width=1)
                # Boxes on shelf.
                nboxes = int(rng.integers(4, 8))
                for b in range(nboxes):
                    bw = (x1 - x0) / nboxes * rng.uniform(0.75, 0.95)
                    bh = height * rng.uniform(0.07, 0.13)
                    bx = x0 + b * (x1 - x0) / nboxes + rng.uniform(0, 4) * s
                    by = y - bh
                    col = hsv(jitter_hue(rng, rng.choice((0.06, 0.58, 0.28,
                                                          0.0, 0.12))),
                              0.42, rng.uniform(0.38, 0.68))
                    draw.rectangle([bx, by, bx + bw, y], fill=col,
                                   outline=(24, 26, 30), width=lw)
                    # Tape / label / barcode.
                    draw.line([(bx, by + bh * 0.2), (bx + bw, by + bh * 0.2)],
                              fill=(210, 200, 170), width=max(1, int(2 * s)))
                    lw_ = bw * rng.uniform(0.3, 0.5)
                    lh_ = bh * 0.25
                    lx_ = bx + rng.uniform(0.1, 0.4) * bw
                    ly_ = by + bh * 0.45
                    draw.rectangle([lx_, ly_, lx_ + lw_, ly_ + lh_],
                                   fill=(235, 235, 230))
                    for bar in range(int(lw_ / max(1, 2 * s))):
                        if rng.random() < 0.6:
                            draw.line([(lx_ + bar * 2 * s, ly_),
                                       (lx_ + bar * 2 * s, ly_ + lh_)],
                                      fill=(20, 20, 24), width=1)
        # Cart silhouette and warning floor marks.
        draw.polygon([(width * 0.42, height * 0.9), (width * 0.62, height * 0.9),
                      (width * 0.58, height * 0.82), (width * 0.46, height * 0.82)],
                     fill=(20, 22, 26))
        for wx in (0.48, 0.58):
            draw.ellipse([wx * width - 8 * s, height * 0.9 - 4 * s,
                          wx * width + 8 * s, height * 0.9 + 12 * s],
                         fill=(12, 12, 14), outline=(90, 94, 100))
        mask = Image.new("L", (width, height), 0)
        for i in range(int(rng.integers(4, 10))):
            sx = rng.uniform(0.05, 0.85) * width
            sy = rng.uniform(0.16, 0.82) * height
            sw, sh = 52 * s, 26 * s
            draw.rectangle([sx, sy, sx + sw, sy + sh], fill=(240, 235, 205),
                           outline=(28, 28, 30))
            draw_textbox(draw, mask, (sx + 4 * s, sy + 4 * s),
                         rng.choice(["A-104", "BOX 12", "FRAGILE", "QTY 24",
                                     "LOT 4421"]), 11 * s, (20, 20, 22))
        return finish(image, width, height, rng, grain=0.022), mask

    if kind in ("neon_street",):
        pal = cliff_palette(rng, dark=True)
        image = background_gradient(width, height, (10, 10, 20), (26, 18, 34))
        draw = ImageDraw.Draw(image)
        glow = Image.new("RGBA", (width, height), (0, 0, 0, 0))
        gd = ImageDraw.Draw(glow)
        mask = Image.new("L", (width, height), 0)
        neon_cols = [(255, 60, 130), (60, 235, 255), (255, 205, 65),
                     (150, 80, 255), (70, 255, 140)]
        rng.shuffle(neon_cols)
        # Building walls and windows.
        for side in (0, 1):
            x0 = 0 if side == 0 else width * 0.68
            x1 = width * 0.32 if side == 0 else width
            draw.rectangle([x0, 0, x1, height], fill=(18, 18, 28))
            for row in range(10):
                for col in range(5):
                    wx = x0 + 12 * s + col * (x1 - x0) / 5.4
                    wy = 20 * s + row * height / 11.0
                    draw.rectangle([wx, wy, wx + (x1 - x0) / 8.5,
                                    wy + height / 18.0],
                                   fill=(36, 34, 48),
                                   outline=(70, 66, 88), width=lw)
                    if rng.random() < 0.25:
                        draw.rectangle([wx + 2, wy + 2,
                                        wx + (x1 - x0) / 8.5 - 2,
                                        wy + height / 18.0 - 2],
                                       fill=(235, 214, 160))
        # Wet street with reflections.
        street_y = height * 0.64
        draw.rectangle([0, street_y, width, height], fill=(14, 14, 24))
        for _ in range(int(rng.integers(30, 70))):
            x = rng.uniform(0, 1) * width
            L = rng.uniform(0.03, 0.18) * height
            col = neon_cols[int(rng.integers(len(neon_cols)))]
            draw.line([(x, street_y + 10 * s), (x + rng.uniform(-8, 8) * s,
                                               street_y + L)],
                      fill=tuple(int(c * 0.45) for c in col),
                      width=max(2, int(rng.uniform(2, 5) * s)))
        # Neon signs: frames, text, tubes, glow.
        for i in range(int(rng.integers(5, 10))):
            col = neon_cols[i % len(neon_cols)]
            sx = rng.uniform(0.04, 0.72) * width
            sy = rng.uniform(0.06, 0.6) * height
            sw = rng.uniform(0.10, 0.24) * width
            sh = rng.uniform(0.06, 0.14) * height
            draw.rectangle([sx, sy, sx + sw, sy + sh], fill=(14, 12, 20),
                           outline=col, width=max(2, int(3 * s)))
            gd.rectangle([sx - 3 * s, sy - 3 * s, sx + sw + 3 * s,
                          sy + sh + 3 * s], outline=col + (120,),
                          width=max(4, int(8 * s)))
            word = rng.choice(["OPEN", "NEON", "ARCADE", "24H", "RAMEN",
                               "HOTEL", "SYNTH", "BAR", "CYBER"])
            draw_textbox(draw, mask, (sx + sw * 0.08, sy + sh * 0.18), word,
                         sh * 0.55, col)
            gd.text((sx + sw * 0.08, sy + sh * 0.18), word,
                    font=load_font(sh * 0.55), fill=col + (100,))
        # Hanging cables, AC units, steam, rain.
        for _ in range(int(rng.integers(3, 7))):
            y0 = rng.uniform(0.05, 0.4) * height
            pts = []
            for k in range(16):
                x = k / 15.0 * width
                pts.append((x, y0 + math.sin(k * 0.8 + rng.random()) * 22 * s))
            draw.line(pts, fill=(10, 10, 14), width=max(1, int(2 * s)))
        for _ in range(60):
            x = rng.uniform(0, width)
            y = rng.uniform(0, height)
            draw.line([(x, y), (x - 2 * s, y + 14 * s)],
                      fill=(150, 170, 205), width=max(1, int(1 * s)))
        image = composite_overlay(image, glow)
        draw = ImageDraw.Draw(image)
        # Bright core stroke over glow.
        for i in range(int(rng.integers(4, 8))):
            col = neon_cols[i % len(neon_cols)]
            cx = rng.uniform(0.1, 0.9) * width
            cy = rng.uniform(0.1, 0.55) * height
            L = rng.uniform(0.05, 0.16) * width
            draw.line([(cx, cy), (cx + L, cy + rng.uniform(-10, 10) * s)],
                      fill=tuple(min(255, c + 60) for c in col),
                      width=max(2, int(3 * s)))
        return finish(image, width, height, rng, grain=0.022), mask

    # val_thin_railings / test_architecture_arcade
    pal = cliff_palette(rng, dark=False)
    image = sky_and_clouds(width, height, rng, (128, 176, 228),
                           (232, 240, 248), cloud_count=4)
    if kind == "val_thin_railings":
        draw = ImageDraw.Draw(image)
        # Distant mountains + sea.
        mountain_layer(draw, width, height, height * 0.42,
                       height * 0.16, 5, rng, pal["rock_d"],
                       snow_color=(238, 242, 248), snow=True)
        draw.rectangle([0, height * 0.44, width, height * 0.62],
                       fill=(68, 124, 162))
        for _ in range(80):
            y = rng.uniform(0.45, 0.61) * height
            x = rng.uniform(0, 1) * width
            draw.line([(x, y), (x + rng.uniform(0.02, 0.08) * width, y)],
                      fill=(160, 200, 222), width=max(1, int(2 * s)))
        # Boardwalk deck planks in perspective.
        deck_y = height * 0.62
        draw.polygon([(0, height), (width * 0.14, deck_y),
                      (width * 0.86, deck_y), (width, height)],
                     fill=pal["rock"])
        for k in range(16):
            f = k / 15.0
            y = deck_y + f * (height - deck_y)
            draw.line([(width * (0.14 - 0.14 * f), y),
                       (width * (0.86 + 0.14 * f), y)],
                      fill=pal["rock_d"], width=max(1, int(2 * s)))
        for k in range(9):
            x = width * (0.14 + 0.72 * k / 8.0)
            draw.line([(x, deck_y), (x + (x - width * 0.5) * 0.65, height)],
                      fill=pal["rock_d"], width=max(1, int(1.5 * s)))
        # Intricate metal railings: posts, top rail, bars, scroll arcs.
        rail_top = height * 0.47
        rail_mid = height * 0.545
        iron = (26, 32, 40)
        iron_l = (92, 104, 118)
        draw.rectangle([0, rail_top, width, rail_top + 7 * s], fill=iron,
                       outline=iron_l, width=lw)
        draw.rectangle([0, rail_mid, width, rail_mid + 4 * s], fill=iron,
                       outline=iron_l, width=lw)
        posts = 14
        for i in range(posts + 1):
            x = width * i / posts
            draw.rectangle([x - 5 * s, rail_top - 30 * s, x + 5 * s,
                            height * 0.72], fill=iron, outline=iron_l,
                           width=lw)
            draw.ellipse([x - 9 * s, rail_top - 40 * s, x + 9 * s,
                          rail_top - 22 * s], fill=iron, outline=iron_l,
                         width=lw)
            if i < posts:
                # Thin vertical bars and decorative scrollwork between posts.
                xa, xb = x, width * (i + 1) / posts
                for j in range(1, 9):
                    bx = xa + (xb - xa) * j / 9.0
                    draw.line([(bx, rail_top + 7 * s), (bx, rail_mid)],
                              fill=iron, width=max(1, int(1.5 * s)))
                    draw.line([(bx, rail_mid + 4 * s), (bx, height * 0.65)],
                              fill=iron, width=max(1, int(1.2 * s)))
                for cx in (xa + (xb - xa) * 0.33, xa + (xb - xa) * 0.66):
                    draw.arc([cx - 12 * s, rail_top + 8 * s,
                              cx + 12 * s, rail_top + 32 * s],
                             0, 300, fill=iron, width=max(1, int(2 * s)))
        # Foreground grass and flowers.
        grass_blades(draw, 0, width, height * 0.78, height,
                     [(52, 98, 48), (78, 130, 60), (34, 70, 38)], rng, 260, s)
        return finish(image, width, height, rng, grain=0.016), None

    # test_architecture_arcade
    draw = ImageDraw.Draw(image)
    mask = Image.new("L", (width, height), 0)
    stone = hsv(jitter_hue(rng, 0.09), 0.28, 0.64)
    stone_l = hsv(jitter_hue(rng, 0.09), 0.2, 0.84)
    stone_d = hsv(jitter_hue(rng, 0.09), 0.32, 0.34)
    draw.rectangle([0, height * 0.52, width, height], fill=stone_d)
    # Arcade wall with arches + columns.
    arcs = int(rng.integers(4, 7))
    col_w = width * 0.052
    for i in range(arcs + 1):
        cx = width * (0.02 + 0.96 * i / arcs)
        draw.rectangle([cx - col_w / 2, height * 0.12, cx + col_w / 2,
                        height * 0.78], fill=stone, outline=stone_d, width=lw)
        for fx in (-0.28, -0.1, 0.1, 0.28):
            draw.line([(cx + fx * col_w, height * 0.16),
                       (cx + fx * col_w, height * 0.76)],
                      fill=stone_d, width=max(1, int(2 * s)))
        draw.rectangle([cx - col_w * 0.75, height * 0.1,
                        cx + col_w * 0.75, height * 0.14], fill=stone_l,
                       outline=stone_d, width=lw)
        draw.rectangle([cx - col_w * 0.8, height * 0.74,
                        cx + col_w * 0.8, height * 0.79], fill=stone_l,
                       outline=stone_d, width=lw)
        if i < arcs:
            xa = cx
            xb = width * (0.02 + 0.96 * (i + 1) / arcs)
            # Arch shadow opening and trim.
            draw.rectangle([xa + col_w / 2, height * 0.28,
                            xb - col_w / 2, height * 0.72],
                           fill=(24, 28, 38))
            arch_box = [xa + col_w / 2, height * 0.15,
                        xb - col_w / 2, height * 0.45]
            draw.arc(arch_box, 180, 360, fill=stone, width=max(6, int(12 * s)))
            # Hanging lamp and railing inside arch.
            lx = (xa + xb) / 2
            draw.line([(lx, height * 0.16), (lx, height * 0.28)],
                      fill=(30, 30, 34), width=max(1, int(2 * s)))
            draw.ellipse([lx - 11 * s, height * 0.28, lx + 11 * s,
                          height * 0.28 + 22 * s], fill=(255, 222, 140),
                         outline=(80, 70, 50))
            rail_y = height * 0.55
            for k in range(12):
                rx = xa + col_w / 2 + (xb - xa - col_w) * k / 11.0
                draw.line([(rx, rail_y), (rx, height * 0.72)],
                          fill=(34, 38, 44), width=max(1, int(1.5 * s)))
            draw.line([(xa + col_w / 2, rail_y), (xb - col_w / 2, rail_y)],
                      fill=(34, 38, 44), width=max(2, int(3 * s)))
            # Shop sign.
            sx0 = xa + col_w
            sx1 = xb - col_w
            sy0 = height * 0.34
            sy1 = height * 0.43
            draw.rectangle([sx0, sy0, sx1, sy1],
                           fill=hsv(jitter_hue(rng, rng.random()), 0.65, 0.5),
                           outline=(245, 225, 170), width=max(2, int(3 * s)))
            word = rng.choice(["CAFE", "BOOKS", "ARCADE", "MARKET", "BISTRO"])
            draw_textbox(draw, mask, ((sx0 + sx1) / 2, (sy0 + sy1) / 2), word,
                         (sy1 - sy0) * 0.55, (250, 240, 210), anchor="mm")
    # Tiled floor in perspective with planters and benches.
    fy0 = height * 0.72
    for row in range(7):
        f = row / 6.0
        yy = fy0 + f * (height - fy0)
        draw.line([(0, yy), (width, yy)], fill=stone_l,
                  width=max(1, int(1.5 * s)))
    for k in range(15):
        x = width * k / 14.0
        draw.line([(x, fy0), (x + (x - width / 2) * 0.5, height)],
                  fill=stone_d, width=max(1, int(1.2 * s)))
    for _ in range(int(rng.integers(2, 5))):
        px = rng.uniform(0.05, 0.9) * width
        py = height * rng.uniform(0.82, 0.94)
        r = height * rng.uniform(0.05, 0.09)
        draw.rectangle([px - r * 0.6, py - r, px + r * 0.6, py],
                       fill=hsv(0.06, 0.45, 0.38), outline=stone_d)
        for _ in range(int(rng.integers(12, 30))):
            lx = px + rng.normal(0, r * 0.28)
            ly = py - r + rng.normal(0, r * 0.45)
            lr = r * rng.uniform(0.18, 0.38)
            draw.ellipse([lx - lr, ly - lr, lx + lr, ly + lr],
                         fill=hsv(jitter_hue(rng, 0.32), 0.62,
                                  rng.uniform(0.3, 0.55)))
    return finish(image, width, height, rng, grain=0.016), mask


# --------------------------------------------------------------------------
# Foliage / rocks families


def foliage(width, height, t, rng, kind):
    s = height / 720.0
    if kind in ("leaf_cluster", "val_forest_canopy"):
        dark = kind == "leaf_cluster"
        if dark:
            pal = cliff_palette(rng, dark=True)
            image = background_gradient(width, height, (18, 48, 32),
                                        (8, 24, 18))
            arr = float_image(image) * 0.75
            noise = fractal_noise(width, height, rng, octaves=4, base=6)
            arr += (noise[..., None] - 0.5) * 0.12
            image = rgb_image(np.clip(arr, 0, 1))
            draw = ImageDraw.Draw(image)
            for _ in range(int(rng.integers(110, 200))):
                cx = rng.uniform(-0.05, 1.05) * width
                cy = rng.uniform(-0.05, 1.05) * height
                L = rng.uniform(0.05, 0.20) * height
                ww = L * rng.uniform(0.22, 0.42)
                col = hsv(jitter_hue(rng, rng.uniform(0.27, 0.42)),
                          0.55, rng.uniform(0.28, 0.72))
                draw_leaf(draw, cx, cy, L, ww,
                          rng.uniform(0, 6.28), col,
                          vein_color=hsv(0.30, 0.35, min(1.0,
                                                         0.72 + rng.random() * 0.2)),
                          outline=hsv(0.33, 0.6, 0.12)
                          if rng.random() < 0.35 else None)
            # Stems and dew drops.
            for _ in range(int(rng.integers(6, 16))):
                x0 = rng.uniform(0, 1) * width
                y0 = rng.uniform(0, 1) * height
                pts = [(x0 + math.sin(k * 0.5) * 10 * s,
                        y0 + k * 12 * s) for k in range(12)]
                draw.line(pts, fill=hsv(0.28, 0.55, 0.28),
                          width=max(1, int(2 * s)))
            for _ in range(int(rng.integers(20, 60))):
                x = rng.uniform(0, width)
                y = rng.uniform(0, height)
                r = rng.uniform(1.5, 4.5) * s
                draw.ellipse([x - r, y - r, x + r * 0.8, y + r],
                             fill=(220, 240, 235))
                draw.ellipse([x - r * 0.4, y - r * 0.4, x + r * 0.2,
                              y + r * 0.2], fill=(255, 255, 255))
            return finish(image, width, height, rng, grain=0.015), None
        # val_forest_canopy: looking up through canopy with sky gaps and rays.
        pal = cliff_palette(rng, dark=False)
        image = background_gradient(width, height, (120, 190, 235),
                                    (220, 242, 250))
        overlay = Image.new("RGBA", (width, height), (0, 0, 0, 0))
        od = ImageDraw.Draw(overlay)
        # Sky gaps and rays.
        for _ in range(int(rng.integers(4, 9))):
            cx = rng.uniform(0.05, 0.95) * width
            cy = rng.uniform(0.03, 0.35) * height
            for mul, alpha in ((0.16, 60), (0.10, 110)):
                od.ellipse([cx - mul * height, cy - mul * height * 0.6,
                            cx + mul * height, cy + mul * height * 0.6],
                           fill=(255, 252, 230, alpha))
        for _ in range(int(rng.integers(3, 7))):
            x0 = rng.uniform(0.1, 0.9) * width
            od.polygon([(x0, 0), (x0 + 60 * s, 0),
                        (x0 + rng.uniform(-0.1, 0.2) * width, height),
                        (x0 + rng.uniform(-0.2, 0.1) * width, height)],
                       fill=(255, 248, 210, 16))
        image = composite_overlay(image, overlay)
        draw = ImageDraw.Draw(image)
        # Trunks reaching up from edges.
        for _ in range(int(rng.integers(6, 12))):
            x0 = rng.choice([0, width]) + rng.uniform(-0.08, 0.08) * width
            x1 = width * 0.5 + rng.uniform(-0.42, 0.42) * width
            y1 = height * rng.uniform(0.25, 0.85)
            w0 = rng.uniform(0.02, 0.06) * width
            w1 = w0 * 0.35
            draw.polygon([(x0 - w0 / 2, height), (x0 + w0 / 2, height),
                          (x1 + w1 / 2, y1), (x1 - w1 / 2, y1)],
                         fill=hsv(jitter_hue(rng, 0.08), 0.5, 0.25),
                         outline=(20, 16, 12))
            for k in range(5):
                yy = height - (height - y1) * (k + 0.5) / 5
                xx = x0 + (x1 - x0) * (k + 0.5) / 5
                draw.line([(xx - w0 * 0.2, yy), (xx + w0 * 0.2, yy + 6 * s)],
                          fill=(70, 54, 40), width=max(1, int(2 * s)))
        # Dense canopy leaves with depth/size variation.
        for layer in range(4):
            count = 55 - layer * 8
            for _ in range(count):
                cx = rng.uniform(-0.05, 1.05) * width
                cy = rng.uniform(-0.05, 1.05) * height
                L = rng.uniform(0.04, 0.12) * height * (1.25 - layer * 0.12)
                ww = L * rng.uniform(0.25, 0.5)
                col = hsv(jitter_hue(rng, rng.uniform(0.26, 0.40)),
                          0.55 + 0.12 * layer,
                          rng.uniform(0.26, 0.58) + layer * 0.04)
                draw_leaf(draw, cx, cy, L, ww,
                          rng.uniform(0, 6.28), col,
                          vein_color=hsv(0.30, 0.3, 0.7),
                          outline=(20, 34, 20) if rng.random() < 0.3 else None)
        # Floating motes.
        for _ in range(int(rng.integers(40, 110))):
            x = rng.uniform(0, width)
            y = rng.uniform(0, height)
            r = rng.uniform(1.0, 3.2) * s
            draw.ellipse([x - r, y - r, x + r, y + r],
                         fill=(250, 250, 220))
        return finish(image, width, height, rng, grain=0.018), None

    if kind == "grass_strokes":
        # Soft blurred field background + thousands of blades.
        pal = cliff_palette(rng, dark=False)
        image = background_gradient(width, height, (150, 190, 120),
                                    (44, 88, 44))
        arr = float_image(image)
        noise = fractal_noise(width, height, rng, octaves=4, base=5)
        arr = np.clip(arr * (0.75 + 0.5 * noise[..., None]), 0, 1)
        image = rgb_image(gaussian_filter(arr, sigma=(2.5, 2.5, 0)))
        draw = ImageDraw.Draw(image)
        cols = [hsv(jitter_hue(rng, 0.28, 0.06), rng.uniform(0.4, 0.72),
                    rng.uniform(0.24, 0.78)) for _ in range(10)]
        for depth in range(5):
            count = int((600 + depth * 220) * (width * height) /
                        (1280 * 720))
            scale = (0.55 + depth * 0.22) * s
            for _ in range(count):
                x = rng.uniform(0, width)
                y = rng.uniform(height * (0.35 + 0.13 * depth), height * 1.02)
                length = rng.uniform(14, 55) * scale
                lean = rng.uniform(-0.55, 0.55) * length
                col = cols[int(rng.integers(len(cols)))]
                draw.line([(x, y), (x + lean, y - length)], fill=col,
                          width=max(1, int(round(rng.uniform(1.0, 3.5) * scale))))
                if rng.random() < 0.06:
                    r = rng.uniform(2, 5) * scale
                    draw.ellipse([x + lean - r, y - length - r * 1.5,
                                  x + lean + r, y - length + r * 0.5],
                                 fill=hsv(jitter_hue(rng, 0.13), 0.75, 0.85))
        for _ in range(int(rng.integers(12, 34))):
            x = rng.uniform(0, width)
            y = rng.uniform(0, height * 0.55)
            r = rng.uniform(6, 22) * s
            draw.ellipse([x - r, y - r, x + r, y + r],
                         fill=(250, 246, 210), outline=(230, 215, 160))
        return finish(image, width, height, rng, grain=0.022), None

    if kind == "rock_scatter":
        pal = cliff_palette(rng, dark=False)
        image = background_gradient(width, height, (190, 196, 200),
                                    (132, 120, 104))
        draw = ImageDraw.Draw(image)
        # Ground texture strata.
        arr = float_image(image)
        n = fractal_noise(width, height, rng, octaves=5, base=5)
        arr = np.clip(arr * (0.7 + 0.5 * n[..., None]), 0, 1)
        image = rgb_image(arr)
        draw = ImageDraw.Draw(image)
        for _ in range(int(rng.integers(30, 70))):
            bw = width * rng.uniform(0.03, 0.16)
            bh = height * rng.uniform(0.03, 0.13)
            cx = rng.uniform(0.0, 1.0) * width
            cy = rng.uniform(0.45, 1.0) * height
            base_h = rng.uniform(0.0, 1.0)
            colors = {
                "rock": hsv(base_h, rng.uniform(0.12, 0.35),
                            rng.uniform(0.36, 0.62)),
                "light": hsv(base_h, 0.14, rng.uniform(0.6, 0.82)),
                "dark": hsv(base_h, 0.28, rng.uniform(0.2, 0.36)),
                "outline": (32, 30, 30),
                "moss": hsv(jitter_hue(rng, 0.27), 0.5, 0.42),
            }
            boulder(draw, cx, cy, bw, bh, colors, rng)
        # Dry grass tufts and pebbles.
        for _ in range(int(rng.integers(120, 260))):
            x = rng.uniform(0, width)
            y = rng.uniform(height * 0.45, height)
            bx = rng.uniform(0.3, 0.8) * height * 0.04
            draw.line([(x, y), (x + rng.uniform(-1, 1) * bx,
                                y - rng.uniform(0.5, 1.4) * bx)],
                      fill=hsv(jitter_hue(rng, 0.13), 0.45, 0.55),
                      width=max(1, int(1.5 * s)))
        for _ in range(int(rng.integers(80, 200))):
            x = rng.uniform(0, width)
            y = rng.uniform(height * 0.4, height)
            r = rng.uniform(1.0, 4.5) * s
            draw.ellipse([x - r * 1.4, y - r, x + r * 1.4, y + r],
                         fill=hsv(rng.uniform(0, 1), 0.15,
                                  rng.uniform(0.3, 0.7)),
                         outline=(40, 38, 34))
        return finish(image, width, height, rng, grain=0.02), None

    # branch_twigs
    pal = cliff_palette(rng, dark=False)
    image = background_gradient(width, height, (140, 195, 240),
                                (235, 245, 252))
    overlay = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    od = ImageDraw.Draw(overlay)
    for _ in range(5):
        cx, cy = rng.uniform(0, 1) * width, rng.uniform(0.05, 0.4) * height
        for j in range(4):
            r = rng.uniform(0.04, 0.11) * height
            od.ellipse([cx + j * r - r * 1.4, cy + rng.uniform(-r, r) * 0.3,
                        cx + j * r + r * 1.4, cy + r],
                       fill=(255, 255, 255, 120))
    image = composite_overlay(image, overlay)
    draw = ImageDraw.Draw(image)
    bark = (52, 38, 28)
    bark_l = (104, 78, 54)

    def branch(x, y, angle, length, width_, depth):
        if depth <= 0 or length < 5 * s:
            return
        x1 = x + math.cos(angle) * length
        y1 = y + math.sin(angle) * length
        draw.line([(x, y), (x1, y1)], fill=bark,
                  width=max(1, int(width_)))
        if width_ > 2 * s:
            draw.line([(x + 1 * s, y), (x1 + 1 * s, y1)], fill=bark_l,
                      width=max(1, int(width_ * 0.25)))
        n = int(rng.integers(2, 4))
        for _ in range(n):
            da = rng.uniform(-0.75, 0.75)
            branch(x1, y1, angle + da, length * rng.uniform(0.55, 0.82),
                   width_ * rng.uniform(0.55, 0.72), depth - 1)
        if rng.random() < 0.45 and depth <= 3:
            for _ in range(int(rng.integers(2, 6))):
                lx = x1 + rng.uniform(-12, 12) * s
                ly = y1 + rng.uniform(-12, 12) * s
                L = rng.uniform(0.012, 0.03) * height
                col = hsv(jitter_hue(rng, 0.28), 0.62, rng.uniform(0.34, 0.62))
                draw_leaf(draw, lx, ly, L, L * 0.42,
                          rng.uniform(0, 6.28), col,
                          vein_color=hsv(0.3, 0.3, 0.75))
        if rng.random() < 0.12:
            r = rng.uniform(2.5, 5.5) * s
            draw.ellipse([x1 - r, y1 - r, x1 + r, y1 + r],
                         fill=(196, 44, 48), outline=(120, 20, 26))

    # Main trunks/branches from lower corners and edges.
    for _ in range(int(rng.integers(2, 5))):
        side = int(rng.integers(2))
        x0 = 0 if side == 0 else width
        y0 = height * rng.uniform(0.45, 0.85)
        angle = (rng.uniform(-0.6, 0.2) if side == 0
                 else math.pi + rng.uniform(-0.2, 0.6))
        branch(x0, y0, angle, width * rng.uniform(0.16, 0.28),
               rng.uniform(10, 22) * s, 5)
    return finish(image, width, height, rng, grain=0.016), None


def fern_family(width, height, t, rng):
    # test_foliage_fern
    s = height / 720.0
    image = background_gradient(width, height, (24, 54, 34), (10, 26, 18))
    arr = float_image(image)
    n = fractal_noise(width, height, rng, octaves=5, base=6)
    arr = np.clip(arr * (0.6 + 0.8 * n[..., None]), 0, 1)
    image = rgb_image(gaussian_filter(arr, sigma=(2.0, 2.0, 0)))
    draw = ImageDraw.Draw(image)
    # Background blurred leaves for depth.
    for _ in range(int(rng.integers(20, 50))):
        cx = rng.uniform(0, width)
        cy = rng.uniform(0, height)
        L = rng.uniform(0.08, 0.20) * height
        col = hsv(jitter_hue(rng, 0.31, 0.05), 0.45, rng.uniform(0.18, 0.34))
        draw_leaf(draw, cx, cy, L, L * 0.35, rng.uniform(0, 6.28), col,
                  vein_color=hsv(0.3, 0.4, 0.4))
    # Fern fronds.
    for _ in range(int(rng.integers(5, 10))):
        x0 = rng.uniform(0.1, 0.9) * width
        y0 = height * rng.uniform(0.86, 1.02)
        angle = -math.pi / 2 + rng.uniform(-0.8, 0.8)
        length = height * rng.uniform(0.45, 0.9)
        curve = rng.uniform(-0.7, 0.7)
        col = hsv(jitter_hue(rng, 0.29, 0.06), 0.62,
                  rng.uniform(0.34, 0.62))
        col_l = hsv(jitter_hue(rng, 0.27, 0.05), 0.55,
                    rng.uniform(0.52, 0.76))
        pts = []
        for k in range(41):
            u = k / 40.0
            a = angle + curve * u
            px = x0 + math.cos(a) * length * u
            py = y0 + math.sin(a) * length * u
            pts.append((px, py))
        draw.line(pts, fill=hsv(0.28, 0.5, 0.32),
                  width=max(1, int(3 * s)))
        for k in range(2, 39, 2):
            u = k / 40.0
            px, py = pts[k]
            tx, ty = pts[k + 1]
            dx, dy = tx - px, ty - py
            norm = math.hypot(dx, dy) + 1e-6
            nx, ny = -dy / norm, dx / norm
            lobe = length * 0.16 * math.sin(math.pi * u) + 4 * s
            for side in (-1, 1):
                ex = px + side * nx * lobe + dx * 0.5
                ey = py + side * ny * lobe + dy * 0.5
                mx = px + side * nx * lobe * 0.55 + dx * 0.3
                my = py + side * ny * lobe * 0.55 + dy * 0.3
                draw.polygon([(px, py), (mx, my + 2 * s), (ex, ey),
                              (mx, my - 2 * s)],
                             fill=col if (k // 2) % 2 else col_l,
                             outline=(16, 36, 20) if rng.random() < 0.25
                             else None)
                # Tiny vein line.
                draw.line([(px, py), (ex, ey)],
                          fill=hsv(0.3, 0.35, 0.78),
                          width=max(1, int(1 * s)))
    # Mossy rocks and foreground leaves.
    for _ in range(int(rng.integers(2, 6))):
        bw = width * rng.uniform(0.08, 0.2)
        bh = height * rng.uniform(0.06, 0.14)
        colors = {"rock": (72, 78, 68), "light": (112, 120, 104),
                  "dark": (38, 44, 38), "outline": (20, 22, 20),
                  "moss": (54, 104, 50)}
        boulder(draw, rng.uniform(0.05, 0.95) * width,
                rng.uniform(0.82, 0.98) * height, bw, bh, colors, rng)
    return finish(image, width, height, rng, grain=0.022), None


# --------------------------------------------------------------------------
# Effects / water families


def effects(width, height, t, rng, kind):
    s = height / 720.0
    if kind in ("smoke_plumes", "val_sparks_smoke"):
        dark = cliff_palette(rng, dark=True)
        bg_top = (10, 12, 20) if kind == "smoke_plumes" else (14, 10, 16)
        bg_bot = (28, 26, 38) if kind == "smoke_plumes" else (42, 24, 22)
        image = background_gradient(width, height, bg_top, bg_bot)
        overlay = Image.new("RGBA", (width, height), (0, 0, 0, 0))
        od = ImageDraw.Draw(overlay)
        # Backlight glow.
        gx = rng.uniform(0.2, 0.8) * width
        gy = rng.uniform(0.45, 0.8) * height
        for mul, alpha in ((0.5, 18), (0.28, 36), (0.12, 70)):
            r = height * mul
            col = (255, 130, 60) if kind == "val_sparks_smoke" else \
                (120, 160, 220)
            od.ellipse([gx - r, gy - r * 0.8, gx + r, gy + r * 0.8],
                       fill=col + (alpha,))
        # Smoke plumes: rising clustered puffs.
        plumes = int(rng.integers(3, 7))
        for p in range(plumes):
            bx = rng.uniform(0.08, 0.92) * width
            by = height * rng.uniform(0.72, 1.0)
            lean = rng.uniform(-0.25, 0.25) * width
            color = [hsv(jitter_hue(rng, h), 0.25, v) for h, v in
                     ((0.58, 0.65), (0.08, 0.82), (0.78, 0.6))][p % 3]
            for k in range(int(rng.integers(55, 110))):
                u = k / 100.0
                cx = bx + lean * u + rng.normal(0, (0.015 + 0.07 * u)) * width
                cy = by - u * height * rng.uniform(0.55, 0.95)
                r = (0.02 + 0.13 * u) * height * rng.uniform(0.45, 1.0)
                alpha = int((1 - u * 0.75) * rng.uniform(14, 48))
                od.ellipse([cx - r, cy - r * 0.85, cx + r, cy + r * 0.85],
                           fill=tuple(int(c) for c in color) + (alpha,))
                if rng.random() < 0.25:
                    od.ellipse([cx - r * 0.6, cy - r * 0.55,
                                cx + r * 0.5, cy + r * 0.4],
                               fill=(255, 245, 230, int(alpha * 0.5)))
        # Sparks/embers.
        sparks = 420 if kind == "val_sparks_smoke" else 120
        for _ in range(int(sparks * (width * height) / (1280 * 720))):
            x = rng.uniform(0, width)
            y = rng.uniform(0, height)
            dx = rng.uniform(-0.02, 0.02) * width
            dy = -rng.uniform(0.015, 0.12) * height
            col = [hsv(0.08, 0.9, 1.0), hsv(0.03, 0.85, 0.95),
                   hsv(0.13, 0.7, 1.0)][int(rng.integers(3))]
            draw_overlay_line = ImageDraw.Draw(overlay)
            draw_overlay_line.line([(x, y), (x + dx, y + dy)],
                                   fill=col + (int(rng.uniform(120, 255)),),
                                   width=max(1, int(rng.uniform(1, 2.6) * s)))
            if rng.random() < 0.3:
                r = rng.uniform(1.5, 5) * s
                draw_overlay_line.ellipse([x - r, y - r, x + r, y + r],
                                          fill=col + (220,))
        image = composite_overlay(image, overlay)
        draw = ImageDraw.Draw(image)
        if kind == "val_sparks_smoke":
            # Dark foreground structure silhouette.
            draw.polygon([(0, height), (0, height * 0.78),
                          (width * 0.2, height * 0.72),
                          (width * 0.42, height * 0.8),
                          (width * 0.65, height * 0.74),
                          (width, height * 0.84), (width, height)],
                         fill=(8, 8, 12))
            for _ in range(int(rng.integers(6, 14))):
                x = rng.uniform(0.05, 0.95) * width
                y = rng.uniform(0.76, 0.86) * height
                r = rng.uniform(2, 5) * s
                draw.ellipse([x - r, y - r, x + r, y + r],
                             fill=(255, 150, 60))
        return finish(image, width, height, rng, grain=0.025), None

    if kind == "spark_shower":
        image = background_gradient(width, height, (4, 4, 10), (18, 10, 18))
        overlay = Image.new("RGBA", (width, height), (0, 0, 0, 0))
        od = ImageDraw.Draw(overlay)
        # Glow bursts from top/bottom.
        for _ in range(3):
            cx = rng.uniform(0.1, 0.9) * width
            cy = rng.uniform(0.2, 0.9) * height
            for mul, alpha in ((0.35, 12), (0.18, 26)):
                r = height * mul
                od.ellipse([cx - r, cy - r, cx + r, cy + r],
                           fill=(255, 150, 60, alpha))
        n = int(rng.integers(240, 420))
        for _ in range(n):
            x0 = rng.uniform(0.1, 0.9) * width
            y0 = rng.uniform(0.15, 0.95) * height
            angle = rng.uniform(-math.pi, math.pi)
            length = rng.uniform(0.01, 0.10) * height
            col = [hsv(0.03, 0.9, 1.0), hsv(0.08, 0.85, 1.0),
                   hsv(0.13, 0.75, 1.0), hsv(0.0, 0.75, 1.0)][
                int(rng.integers(4))]
            x1 = x0 + math.cos(angle) * length
            y1 = y0 + math.sin(angle) * length
            w = max(1, int(round(rng.uniform(1.0, 3.0) * s)))
            od.line([(x0, y0), (x1, y1)], fill=col + (230,), width=w)
            r = rng.uniform(1.0, 4.5) * s
            od.ellipse([x1 - r, y1 - r, x1 + r, y1 + r],
                       fill=col + (255,))
            if rng.random() < 0.25:
                r2 = r * 3.5
                od.ellipse([x1 - r2, y1 - r2, x1 + r2, y1 + r2],
                           fill=col + (50,))
        image = composite_overlay(image, overlay)
        return finish(image, width, height, rng, grain=0.018), None

    if kind == "rain_window":
        image = background_gradient(width, height, (10, 14, 30), (26, 20, 48))
        overlay = Image.new("RGBA", (width, height), (0, 0, 0, 0))
        od = ImageDraw.Draw(overlay)
        # Blurred city bokeh.
        for _ in range(int(rng.integers(40, 90))):
            cx = rng.uniform(0, width)
            cy = rng.uniform(0.2, 0.9) * height
            r = rng.uniform(0.02, 0.09) * height
            col = [hsv(h, 0.7, 0.9) for h in (0.55, 0.05, 0.12, 0.32, 0.82)][
                int(rng.integers(5))]
            alpha = int(rng.uniform(18, 52))
            od.ellipse([cx - r, cy - r, cx + r, cy + r],
                       fill=col + (alpha,))
        for _ in range(int(rng.integers(15, 35))):
            cx = rng.uniform(0, width)
            cy = rng.uniform(0.1, 0.8) * height
            r = rng.uniform(0.012, 0.04) * height
            col = (255, 230, 170) if rng.random() < 0.6 else (150, 220, 255)
            alpha = int(rng.uniform(120, 230))
            for mul in (1.0, 1.7):
                od.ellipse([cx - r * mul, cy - r * mul,
                            cx + r * mul, cy + r * mul],
                           fill=col + (alpha // (2 if mul > 1 else 1),))
        # Window frame/mullions.
        draw = ImageDraw.Draw(image)
        frame = (34, 38, 46)
        draw.rectangle([0, 0, width, height * 0.045], fill=frame)
        draw.rectangle([0, height * 0.955, width, height], fill=frame)
        draw.line([(width * 0.5, 0), (width * 0.5, height)], fill=frame,
                  width=max(4, int(10 * s)))
        draw.line([(0, height * 0.5), (width, height * 0.5)], fill=frame,
                  width=max(3, int(7 * s)))
        # Raindrops with lens refraction: body + highlight + dark rim.
        for _ in range(int(rng.integers(140, 320))):
            cx = rng.uniform(0, width)
            cy = rng.uniform(0, height)
            rx = rng.uniform(2.0, 7.0) * s
            ry = rx * rng.uniform(1.1, 2.2)
            col = (170, 205, 240)
            od = ImageDraw.Draw(overlay)
            od.ellipse([cx - rx, cy - ry, cx + rx, cy + ry],
                       fill=col + (110,))
            od.ellipse([cx - rx * 0.45, cy - ry * 0.55,
                        cx + rx * 0.15, cy - ry * 0.05],
                       fill=(255, 255, 255, 200))
        # Rain streaks/trickles.
        for _ in range(int(rng.integers(18, 45))):
            x = rng.uniform(0, width)
            y0 = rng.uniform(0, height * 0.7)
            y1 = y0 + rng.uniform(0.08, 0.35) * height
            pts = [(x + math.sin(yy * 0.05) * 6 * s, yy)
                   for yy in np.linspace(y0, y1, 12)]
            od = ImageDraw.Draw(overlay)
            od.line(pts, fill=(190, 220, 250, 90),
                    width=max(1, int(2 * s)))
            od.line([(px + 2 * s, py) for px, py in pts],
                    fill=(255, 255, 255, 150), width=max(1, int(1 * s)))
        image = composite_overlay(image, overlay)
        return finish(image, width, height, rng, grain=0.02), None

    # water_ripples / test_water_caustics
    yy, xx = np.mgrid[0:height, 0:width].astype(np.float32)
    nx = xx / width
    ny = yy / height
    if kind == "water_ripples":
        phase = 2.0 * np.pi * t
        field = np.zeros((height, width), dtype=np.float32)
        for _ in range(7):
            cx, cy = rng.uniform(0, 1), rng.uniform(0, 1)
            fx, fy = rng.uniform(8, 38), rng.uniform(8, 38)
            field += np.sin(2 * np.pi * (fx * (nx - cx) ** 2 +
                                         fy * (ny - cy) ** 2) + phase)
            field += 0.6 * np.sin(2 * np.pi * (fy * nx - fx * ny) + phase * 0.7)
        field /= 7.0
        rgb = np.zeros((height, width, 3), dtype=np.float32)
        base = 0.35 + 0.25 * field
        rip = np.clip(np.abs(np.sin(field * 7.0)), 0, 1) ** 5
        rgb[..., 0] = 0.06 + 0.15 * base + 0.55 * rip
        rgb[..., 1] = 0.18 + 0.42 * base + 0.60 * rip
        rgb[..., 2] = 0.30 + 0.45 * base + 0.45 * rip
        image = rgb_image(np.clip(rgb, 0, 1))
        draw = ImageDraw.Draw(image)
        for _ in range(int(rng.integers(60, 160))):
            x = rng.uniform(0, width)
            y = rng.uniform(0, height)
            r = rng.uniform(1, 3.5) * s
            draw.ellipse([x - r, y - r * 0.6, x + r, y + r * 0.6],
                         fill=(230, 245, 255))
        return finish(image, width, height, rng, grain=0.016), None

    # test_water_caustics: bright caustic network over tiled pool.
    phase = 2.0 * np.pi * t
    warp_x = nx + 0.06 * np.sin(2 * np.pi * (3 * ny + 0.25 * t))
    warp_y = ny + 0.06 * np.cos(2 * np.pi * (3 * nx + 0.25 * t))
    c1 = np.abs(np.sin(2 * np.pi * (5.0 * warp_x + 2.5 * warp_y) + phase))
    c2 = np.abs(np.sin(2 * np.pi * (4.2 * warp_x - 3.7 * warp_y) + phase * 1.3))
    c3 = np.abs(np.sin(2 * np.pi * (7.0 * warp_x * warp_x +
                                    6.0 * warp_y * warp_y) + phase * 0.8))
    caustic = np.clip((c1 ** 7 * c2 ** 5 + c2 ** 7 * c3 ** 5) * 4.5, 0, 1)
    # Subtle pool tile grid.
    gx = np.abs(((nx * 6.0) % 1.0) - 0.5)
    gy = np.abs(((ny * 6.0) % 1.0) - 0.5)
    tile = np.clip(1.0 - 18.0 * np.minimum(gx, gy), 0, 1) * 0.25
    rgb = np.zeros((height, width, 3), dtype=np.float32)
    rgb[..., 0] = 0.05 + 0.12 * tile + 0.85 * caustic
    rgb[..., 1] = 0.35 + 0.30 * tile + 0.60 * caustic
    rgb[..., 2] = 0.42 + 0.28 * tile + 0.50 * caustic
    image = rgb_image(np.clip(rgb, 0, 1))
    draw = ImageDraw.Draw(image)
    for _ in range(int(rng.integers(8, 22))):
        cx = rng.uniform(0, 1) * width
        cy = rng.uniform(0, 1) * height
        L = rng.uniform(0.02, 0.06) * height
        col = hsv(jitter_hue(rng, rng.choice((0.12, 0.32, 0.92))),
                  0.7, 0.85)
        draw_leaf(draw, cx, cy, L, L * 0.38, rng.uniform(0, 6.28), col,
                  vein_color=(240, 245, 230))
    return finish(image, width, height, rng, grain=0.016), None


# --------------------------------------------------------------------------
# Patterns / frequency families


def patterns(width, height, t, rng, kind):
    s = height / 720.0
    yy, xx = np.mgrid[0:height, 0:width].astype(np.float32)
    nx = xx / width
    ny = yy / height
    phase = 2.0 * np.pi * t

    if kind in ("zone_plate",):
        cx = rng.uniform(0.3, 0.7)
        cy = rng.uniform(0.3, 0.7)
        dx, dy = nx - cx, ny - cy
        r2 = dx * dx * (width / height) ** 2 + dy * dy
        k = rng.uniform(120.0, 240.0)
        rgb = np.zeros((height, width, 3), dtype=np.float32)
        for c, off in enumerate((0.0, 0.004, -0.004)):
            rgb[..., c] = 0.5 + 0.5 * np.sin(k * r2 + off * k +
                                              phase * (0.3 + 0.1 * c))
        # Border ticks and diagonal chirp bands.
        r = np.sqrt(r2)
        rgb += 0.15 * (np.sin(2 * np.pi * (60 * nx + 45 * ny)) > 0.9)[..., None]
        rgb *= (0.75 + 0.25 * np.cos(2 * np.pi * 3 * ny))[..., None]
        image = rgb_image(np.clip(rgb, 0, 1))
        draw = ImageDraw.Draw(image)
        for i in range(int(rng.integers(8, 16))):
            x = width * rng.uniform(0.02, 0.98)
            draw.line([(x, 0), (x, height * rng.uniform(0.02, 0.08))],
                      fill=(250, 250, 250), width=max(1, int(2 * s)))
            y = height * rng.uniform(0.02, 0.98)
            draw.line([(0, y), (width * rng.uniform(0.02, 0.08), y)],
                      fill=(15, 15, 15), width=max(1, int(2 * s)))
        return finish(image, width, height, rng, grain=0.012), None

    if kind == "checker_edges":
        # Two rotated/perspective checker fields with thin grid + discs.
        rgb = np.zeros((height, width, 3), dtype=np.float32)
        c1 = (((np.floor(nx * 18) + np.floor(ny * 10)) % 2) * 2 - 1)
        c2 = (((np.floor((nx + ny) * 14) + np.floor((nx - ny) * 14)) % 2) * 2 - 1)
        mask_split = (nx + ny * 0.4) > 0.82
        chk = np.where(mask_split, c2, c1)
        rgb[..., 0] = 0.5 + 0.45 * chk
        rgb[..., 1] = 0.5 - 0.35 * chk
        rgb[..., 2] = 0.45 + 0.25 * np.sin(2 * np.pi * (nx * 2 + ny * 1.5))
        # Thin grid lines.
        g = (np.abs(((nx * 36) % 1.0) - 0.5) < 0.02) | \
            (np.abs(((ny * 20) % 1.0) - 0.5) < 0.035)
        rgb[g] = (0.95, 0.2, 0.2)
        image = rgb_image(np.clip(rgb, 0, 1))
        draw = ImageDraw.Draw(image)
        for _ in range(int(rng.integers(6, 12))):
            cx = rng.uniform(0.1, 0.9) * width
            cy = rng.uniform(0.1, 0.9) * height
            r = rng.uniform(0.05, 0.18) * height
            draw.ellipse([cx - r, cy - r, cx + r, cy + r],
                         outline=(250, 250, 250), width=max(2, int(3 * s)))
            draw.ellipse([cx - r * 0.55, cy - r * 0.55, cx + r * 0.55,
                          cy + r * 0.55], outline=(10, 10, 10),
                         width=max(1, int(2 * s)))
        return finish(image, width, height, rng, grain=0.012), None

    if kind == "moire_grid":
        a = rng.uniform(0, 3.14)
        rgb = np.zeros((height, width, 3), dtype=np.float32)
        u = nx * math.cos(a) + ny * math.sin(a)
        v = -nx * math.sin(a) + ny * math.cos(a)
        g1 = 0.5 + 0.5 * np.sign(np.sin(2 * np.pi * 70 * u))
        g2 = 0.5 + 0.5 * np.sign(np.sin(2 * np.pi * 74 * (u * 0.9 + v * 0.3)))
        rings = 0.5 + 0.5 * np.sign(np.sin(2 * np.pi * 32 * np.sqrt(
            (nx - 0.5) ** 2 + (ny - 0.5) ** 2)))
        rgb[..., 0] = 0.1 + 0.85 * g1 * rings
        rgb[..., 1] = 0.15 + 0.7 * g2 * (1 - rings * 0.4)
        rgb[..., 2] = 0.25 + 0.65 * np.abs(g1 - g2)
        rgb *= (0.7 + 0.3 * np.sin(2 * np.pi * (3 * nx + 2 * ny + 0.1 * t)))[..., None]
        image = rgb_image(np.clip(rgb, 0, 1))
        draw = ImageDraw.Draw(image)
        for _ in range(int(rng.integers(8, 20))):
            x = rng.uniform(0, 1) * width
            y = rng.uniform(0, 1) * height
            draw.line([(x, y), (x + rng.uniform(-0.06, 0.06) * width,
                                y + rng.uniform(-0.06, 0.06) * height)],
                      fill=(255, 240, 120), width=max(1, int(2 * s)))
        return finish(image, width, height, rng, grain=0.012), None

    if kind in ("voronoi_mosaic", "val_plasma_cells"):
        n = int(rng.integers(18, 34))
        sx = rng.uniform(0, 1, n).astype(np.float32)
        sy = rng.uniform(0, 1, n).astype(np.float32)
        aspect = width / height
        d1 = np.full((height, width), 1e9, dtype=np.float32)
        d2 = np.full((height, width), 1e9, dtype=np.float32)
        idx = np.zeros((height, width), dtype=np.int32)
        for i in range(n):
            dx = (nx - sx[i]) * aspect
            dy = ny - sy[i]
            d = dx * dx + dy * dy
            closer = d < d1
            d2 = np.where(closer, d1, np.minimum(d2, d))
            idx = np.where(closer, i, idx)
            d1 = np.where(closer, d, d1)
        border = np.exp(-((np.sqrt(d2) - np.sqrt(d1)) / 0.006) ** 2)
        rng_colors = rng.random((n, 3)).astype(np.float32)
        base = rng_colors[idx]
        shade = 0.6 + 0.4 * np.clip(1 - np.sqrt(d1) * 4.5, 0, 1)
        rgb = base * shade[..., None]
        if kind == "val_plasma_cells":
            plasma = 0.5 + 0.5 * np.sin(2 * np.pi * (3 * nx + 2 * ny + 0.2 * t))
            rgb = 0.55 * rgb + 0.45 * np.dstack(
                [plasma, np.roll(plasma, 80, axis=1), 1 - plasma])
            border = np.maximum(border, 0.5 * np.exp(-(
                (np.sqrt(d2) - np.sqrt(d1)) / 0.035) ** 2))
        rgb = rgb * (1 - 0.85 * border[..., None]) + \
            0.95 * border[..., None]
        rgb = np.clip(rgb, 0, 1)
        image = rgb_image(rgb)
        draw = ImageDraw.Draw(image)
        for _ in range(int(rng.integers(20, 60))):
            x = rng.uniform(0, width)
            y = rng.uniform(0, height)
            r = rng.uniform(1, 3) * s
            draw.ellipse([x - r, y - r, x + r, y + r], fill=(250, 250, 250))
        return finish(image, width, height, rng, grain=0.014), None

    if kind in ("plasma_fractal",):
        f = fractal_noise(width, height, rng, octaves=6, base=4)
        g = fractal_noise(width, height, rng, octaves=5, base=6)
        a = 0.5 + 0.3 * np.sin(2 * np.pi * (2.2 * nx + 1.7 * ny + f * 1.5) + 0.2 * t)
        b = 0.5 + 0.3 * np.cos(2 * np.pi * (1.3 * nx - 2.4 * ny + g * 1.8) - 0.15 * t)
        c = 0.5 + 0.35 * np.sin(2 * np.pi * (f * 2.0 + g * 1.2)) * \
            np.cos(2 * np.pi * (nx * 3 - ny * 2))
        rgb = np.dstack([a, b, c])
        rgb = np.clip(0.25 + 1.35 * rgb, 0, 1)
        # High-frequency contour lines.
        contour = np.exp(-((np.sin(2 * np.pi * (f * 9.0 + 0.1 * t))) ** 2) * 28)
        rgb = rgb * (1 - 0.35 * contour[..., None]) + \
            0.5 * contour[..., None] * np.array([0.9, 0.9, 1.0], dtype=np.float32)
        image = rgb_image(np.clip(rgb, 0, 1))
        draw = ImageDraw.Draw(image)
        for _ in range(int(rng.integers(10, 30))):
            x = rng.uniform(0, width)
            y = rng.uniform(0, height)
            L = rng.uniform(0.01, 0.04) * height
            draw.line([(x, y), (x + L, y - L * 0.6)],
                      fill=(250, 248, 230), width=max(1, int(2 * s)))
        return finish(image, width, height, rng, grain=0.016), None

    # test_pattern_moire
    cx, cy = nx - 0.5, ny - 0.5
    r = np.sqrt((cx * width / height) ** 2 + cy ** 2)
    ang = np.arctan2(cy, cx * width / height)
    spokes = 0.5 + 0.5 * np.sign(np.sin(ang * 48 + 0.2 * t))
    rings = 0.5 + 0.5 * np.sign(np.sin(r * 260))
    grid = 0.5 + 0.5 * np.sign(np.sin(2 * np.pi * 60 * nx) *
                               np.sin(2 * np.pi * 60 * ny))
    chirp = 0.5 + 0.5 * np.sin(180 * r * r + 0.5 * t)
    rgb = np.zeros((height, width, 3), dtype=np.float32)
    rgb[..., 0] = 0.15 + 0.75 * spokes * (0.4 + 0.6 * rings)
    rgb[..., 1] = 0.12 + 0.7 * rings * grid
    rgb[..., 2] = 0.18 + 0.75 * chirp * (0.35 + 0.65 * spokes)
    rgb = np.clip(rgb, 0, 1)
    image = rgb_image(rgb)
    draw = ImageDraw.Draw(image)
    for k in range(12):
        x = width * k / 12.0
        draw.line([(x, 0), (x, height * 0.03)], fill=(255, 255, 255),
                  width=max(1, int(2 * s)))
        draw.line([(x, height * 0.97), (x, height)], fill=(10, 10, 10),
                  width=max(1, int(2 * s)))
    return finish(image, width, height, rng, grain=0.012), None


# --------------------------------------------------------------------------
# UI / HUD / text families


def _ui_palette(rng, dark=True, accent_hue=None):
    base = rng.uniform(0, 1)
    if dark:
        accent = [hsv(jitter_hue(rng, base + i * 0.23 + 0.08), 0.75, 0.95)
                  for i in range(4)]
        return {
            "dark": True,
            "bg0": hsv(jitter_hue(rng, base), 0.45, 0.06),
            "bg1": hsv(jitter_hue(rng, base + 0.05), 0.42, 0.13),
            "panel": hsv(jitter_hue(rng, base + 0.02), 0.34, 0.14),
            "panel2": hsv(jitter_hue(rng, base + 0.03), 0.30, 0.21),
            "border": hsv(jitter_hue(rng, base + 0.02), 0.22, 0.38),
            "text": (232, 236, 244),
            "dim": (146, 156, 178),
            "button": hsv(jitter_hue(rng, base + 0.03), 0.28, 0.25),
            "track": hsv(jitter_hue(rng, base + 0.02), 0.25, 0.32),
            "accent": accent,
            "good": (72, 210, 110),
            "warn": (255, 194, 70),
            "bad": (255, 84, 78),
        }
    accent = [hsv(jitter_hue(rng, base + i * 0.21 + 0.55), 0.62, 0.78)
              for i in range(4)]
    return {
        "dark": False,
        "bg0": hsv(jitter_hue(rng, base), 0.12, 0.92),
        "bg1": hsv(jitter_hue(rng, base + 0.04), 0.16, 0.82),
        "panel": hsv(jitter_hue(rng, base + 0.02), 0.06, 0.97),
        "panel2": hsv(jitter_hue(rng, base + 0.03), 0.12, 0.90),
        "border": hsv(jitter_hue(rng, base + 0.02), 0.18, 0.72),
        "text": (26, 30, 42),
        "dim": (96, 106, 128),
        "button": hsv(jitter_hue(rng, base + 0.02), 0.12, 0.88),
        "track": hsv(jitter_hue(rng, base + 0.02), 0.18, 0.78),
        "accent": accent,
        "good": (32, 150, 86),
        "warn": (196, 128, 20),
        "bad": (196, 52, 48),
    }


def _ui_panel(draw, mask, box, pal, fill=None, outline=True, mask_panel=True,
              width=2):
    fill = fill or pal["panel"]
    draw.rectangle(box, fill=fill,
                   outline=pal["border"] if outline else None,
                   width=max(1, int(width)))
    if mask_panel and mask is not None:
        ImageDraw.Draw(mask).rectangle(box, outline=255,
                                       width=max(1, int(width)))


def _ui_text(draw, mask, xy, text, size, fill, anchor=None, mask_text=True):
    font = load_font(size)
    draw.text(xy, text, font=font, fill=fill, anchor=anchor)
    if mask_text and mask is not None:
        ImageDraw.Draw(mask).text(xy, text, font=font, fill=255, anchor=anchor)


def _ui_thumbnail(draw, mask, box, rng):
    x0, y0, x1, y1 = box
    w, h = x1 - x0, y1 - y0
    base_h = rng.uniform(0, 1)
    top = hsv(base_h, 0.55, 0.55)
    bot = hsv(base_h + 0.15, 0.5, 0.88)
    draw.rectangle(box, fill=top)
    n = 8
    for i in range(n):
        f = (i + 1) / n
        y = y0 + h * (1 - f)
        col = hsv(jitter_hue(rng, base_h + 0.05 * i), 0.45, 0.35 + 0.5 * f)
        draw.rectangle([x0, y, x1, y + h / n + 1], fill=col)
    # Hills/structures and sun.
    sun_r = min(w, h) * rng.uniform(0.07, 0.14)
    sx = x0 + w * rng.uniform(0.15, 0.85)
    sy = y0 + h * rng.uniform(0.15, 0.45)
    draw.ellipse([sx - sun_r, sy - sun_r, sx + sun_r, sy + sun_r],
                 fill=(255, 235, 180))
    pts = [(x0, y1)]
    for k in range(7):
        px = x0 + w * k / 6.0
        py = y0 + h * (0.55 + 0.25 * math.sin(k * 1.3 + rng.random() * 2))
        pts.append((px, py))
    pts.append((x1, y1))
    draw.polygon(pts, fill=hsv(jitter_hue(rng, base_h + 0.4), 0.45, 0.28))
    if rng.random() < 0.6:
        bx = x0 + w * rng.uniform(0.2, 0.8)
        bw = w * rng.uniform(0.08, 0.16)
        bh = h * rng.uniform(0.2, 0.45)
        draw.rectangle([bx, y1 - bh, bx + bw, y1],
                       fill=hsv(jitter_hue(rng, base_h + 0.55), 0.35, 0.22))
        for wy in range(3):
            for wx in range(2):
                if rng.random() < 0.6:
                    draw.rectangle([bx + bw * (0.15 + wx * 0.45),
                                    y1 - bh + bh * (0.12 + wy * 0.26),
                                    bx + bw * (0.35 + wx * 0.45),
                                    y1 - bh + bh * (0.26 + wy * 0.26)],
                                   fill=(250, 220, 140))


def _ui_background(width, height, pal, rng):
    image = background_gradient(width, height, pal["bg0"], pal["bg1"])
    arr = float_image(image)
    gy, gx = np.mgrid[0:height, 0:width].astype(np.float32)
    nx = (gx / width - 0.5) * 2
    ny = (gy / height - 0.5) * 2
    vig = np.clip(1.0 - 0.18 * (nx * nx + ny * ny), 0.65, 1.0)
    n = (value_noise(width, height, 64, 36, rng) - 0.5) * 0.02
    arr = np.clip(arr * vig[..., None] + n[..., None], 0, 1)
    return rgb_image(arr)


def ui_scene(width, height, t, rng, kind):
    s = height / 720.0
    lw = max(1, int(round(1.5 * s)))

    if kind == "text_terminal":
        pal = _ui_palette(rng, dark=True)
        image = _ui_background(width, height, pal, rng)
        draw = ImageDraw.Draw(image)
        mask = Image.new("L", (width, height), 0)
        # Terminal window.
        wx0, wy0 = width * 0.05, height * 0.06
        wx1, wy1 = width * 0.95, height * 0.94
        _ui_panel(draw, mask, [wx0, wy0, wx1, wy1], pal, fill=(9, 11, 16))
        # Title bar and tabs.
        draw.rectangle([wx0, wy0, wx1, wy0 + height * 0.055],
                       fill=pal["panel2"], outline=pal["border"], width=lw)
        for i, tab in enumerate(("bash", "logs", "build", "monitor")):
            x = wx0 + width * (0.02 + i * 0.11)
            _ui_text(draw, mask, (x, wy0 + height * 0.014), tab,
                     height * 0.022, pal["text"] if i == 0 else pal["dim"])
        # Side tree.
        side_x1 = wx0 + width * 0.17
        draw.line([(side_x1, wy0 + height * 0.055),
                   (side_x1, wy1)], fill=pal["border"], width=lw)
        tree = ["/home/user/project", "  src/", "    main.cpp", "    scaler.cpp",
                "    shaders/", "    tools/", "  data/", "    manifest.json",
                "  build/", "  README.md"]
        for i, item in enumerate(tree):
            _ui_text(draw, mask,
                     (wx0 + width * 0.015, wy0 + height * (0.085 + i * 0.038)),
                     item, height * 0.019,
                     pal["accent"][i % 4] if item.strip().endswith("/")
                     else pal["dim"] if i % 3 == 0 else pal["text"])
        # Main terminal lines.
        tx0 = side_x1 + width * 0.018
        line_h = height * 0.032
        y = wy0 + height * 0.085
        line_no = 0
        while y < wy1 - height * 0.04:
            line_no += 1
            _ui_text(draw, mask, (side_x1 + width * 0.01, y),
                     f"{line_no:3d}", height * 0.017, pal["border"],
                     mask_text=False)
            mode = int(rng.integers(0, 5))
            if mode == 0:
                text = "[  12.4 ms] INFO  renderer: frame " + \
                    str(int(rng.integers(100, 9999))) + \
                    " upscale=hybrid tiles=" + str(int(rng.integers(20, 360)))
                col = pal["text"]
            elif mode == 1:
                text = "$ cmake --build build --target openfg-scaler -- -j " + \
                    str(int(rng.integers(4, 17)))
                col = pal["good"]
            elif mode == 2:
                text = "0x" + "".join(f"{int(rng.integers(0, 256)):02x}"
                                      for _ in range(14)) + \
                    "  " + "".join(rng.choice(list(ALPHABET))
                                   for _ in range(24))
                col = pal["dim"]
            elif mode == 3:
                text = "[WARN] cache entry stale: shader_" + \
                    str(int(rng.integers(1, 90))) + ".spv"
                col = pal["warn"]
            else:
                text = rng.choice(WORDS) + ": " + \
                    " / ".join(rng.choice(WORDS) for _ in range(3)) + \
                    "  " + str(int(rng.integers(0, 1000))) + "%"
                col = pal["accent"][int(rng.integers(4))]
            _ui_text(draw, mask, (tx0, y), text[:110], height * 0.019,
                     col)
            y += line_h
        # Cursor and status bar.
        draw.rectangle([tx0, y - line_h + height * 0.012, tx0 + width * 0.012,
                        y - line_h + height * 0.034], fill=pal["good"])
        draw.rectangle([wx0, wy1 - height * 0.035, wx1, wy1],
                       fill=pal["panel2"], outline=pal["border"], width=lw)
        _ui_text(draw, mask, (wx0 + width * 0.02, wy1 - height * 0.028),
                 "UTF-8   LF   C++20   line 87, col 24", height * 0.017,
                 pal["dim"])
        # Scanline overlay.
        arr = float_image(image)
        arr[::max(2, int(3 * s))] *= 0.92
        return finish(rgb_image(arr), width, height, rng, grain=0.01), mask

    if kind == "glyph_atlas":
        dark = rng.random() < 0.6
        pal = _ui_palette(rng, dark=dark)
        image = _ui_background(width, height, pal, rng)
        draw = ImageDraw.Draw(image)
        mask = Image.new("L", (width, height), 0)
        cols = int(rng.integers(10, 15))
        rows = int(rng.integers(6, 9))
        cw = width / cols
        ch = height / rows
        chars = ALPHABET + "abcdefghijklmnopqrstuvwxyz"
        for r in range(rows):
            for c in range(cols):
                x0, y0 = c * cw, r * ch
                light = ((r + c + int(t * 2)) % 3) == 0
                fill = (232, 236, 242) if light else hsv(
                    jitter_hue(rng, 0.6), 0.25, 0.14)
                draw.rectangle([x0 + 2, y0 + 2, x0 + cw - 3, y0 + ch - 3],
                               fill=fill, outline=pal["border"], width=lw)
                ImageDraw.Draw(mask).rectangle(
                    [x0 + 2, y0 + 2, x0 + cw - 3, y0 + ch - 3], fill=255)
                if rng.random() < 0.15:
                    continue
                fg = (20, 24, 32) if light else pal["text"]
                if rng.random() < 0.35:
                    fg = pal["accent"][int(rng.integers(4))] if not light \
                        else pal["accent"][int(rng.integers(4))]
                glyph = chars[int(rng.integers(len(chars)))]
                size = ch * rng.uniform(0.45, 0.72)
                _ui_text(draw, mask, (x0 + cw / 2, y0 + ch * 0.45), glyph,
                         size, fg, anchor="mm")
                _ui_text(draw, mask, (x0 + cw * 0.18, y0 + ch * 0.78),
                         rng.choice(["U+%04X" % int(rng.integers(0x20, 0x2FF)),
                                     str(int(rng.integers(10, 99))),
                                     rng.choice(WORDS)[:4]]),
                         ch * 0.13, pal["dim"] if not light else (70, 80, 96),
                         mask_text=False)
                # Vector icon variant in some cells.
                if rng.random() < 0.25:
                    _vector_glyph(draw, x0 + cw * 0.25, y0 + ch * 0.18,
                                  cw * 0.5, ch * 0.42, rng, fg,
                                  width=max(1, int(2 * s)))
        return finish(image, width, height, rng, grain=0.012), mask

    if kind in ("ui_menu_dark", "ui_menu_light", "val_ui_settings"):
        dark = kind != "ui_menu_light"
        pal = _ui_palette(rng, dark=dark)
        image = _ui_background(width, height, pal, rng)
        draw = ImageDraw.Draw(image)
        mask = Image.new("L", (width, height), 0)
        # Top bar.
        bar_h = height * 0.075
        draw.rectangle([0, 0, width, bar_h], fill=pal["panel2"],
                       outline=pal["border"], width=lw)
        _ui_text(draw, mask, (width * 0.03, bar_h * 0.28),
                 rng.choice(["OPENFG", "SETTINGS", "GAME LIBRARY", "OPTIONS"]),
                 height * 0.032, pal["text"])
        tabs = ["GENERAL", "DISPLAY", "VIDEO", "AUDIO", "CONTROLS", "ABOUT"]
        x = width * 0.23
        for i, tab in enumerate(tabs):
            active = i == int(t * 2 + rng.integers(0, 2)) % len(tabs)
            _ui_text(draw, mask, (x, bar_h * 0.3), tab, height * 0.021,
                     pal["accent"][0] if active else pal["dim"])
            if active:
                draw.rectangle([x, bar_h - 4 * s, x + width * 0.075,
                                bar_h], fill=pal["accent"][0])
            x += width * 0.085
        if kind == "val_ui_settings":
            # Left icon rail + two-column settings tree + preview monitor.
            rail_w = width * 0.075
            draw.rectangle([0, bar_h, rail_w, height], fill=pal["panel"],
                           outline=pal["border"], width=lw)
            for i in range(7):
                cy = bar_h + height * (0.07 + i * 0.11)
                cx = rail_w / 2
                r = height * 0.026
                draw.ellipse([cx - r, cy - r, cx + r, cy + r],
                             fill=pal["panel2"],
                             outline=pal["accent"][i % 4] if i == 2
                             else pal["border"], width=lw)
                _vector_glyph(draw, cx - r * 0.55, cy - r * 0.55,
                              r * 1.1, r * 1.1, rng,
                              pal["accent"][i % 4] if i == 2 else pal["dim"],
                              width=max(1, int(2 * s)))
            # Main tree panel.
            px0, py0 = rail_w + width * 0.025, bar_h + height * 0.05
            px1, py1 = width * 0.59, height * 0.80
            _ui_panel(draw, mask, [px0, py0, px1, py1], pal)
            _ui_text(draw, mask, (px0 + width * 0.02, py0 + height * 0.02),
                     "DISPLAY / RENDER", height * 0.026, pal["text"])
            rows = 11
            for row in range(rows):
                ry = py0 + height * (0.075 + row * 0.058)
                if row % 4 == 0:
                    _ui_text(draw, mask, (px0 + width * 0.025, ry),
                             ["RENDERER", "PERFORMANCE", "HDR / COLOR",
                              "OVERLAY"][row // 3 % 4],
                             height * 0.019, pal["dim"])
                else:
                    label = rng.choice([
                        "Upscaler", "Preset", "Tile Size", "Sharpness",
                        "Detail Gain", "Neural Sharpen", "VSync",
                        "Frame Limit", "VSync Queue", "Vignette",
                    ])
                    _ui_text(draw, mask, (px0 + width * 0.04, ry), label,
                             height * 0.020, pal["text"])
                    if row % 5 == 1:
                        _ui_text(draw, mask, (px1 - width * 0.14, ry),
                                 rng.choice(["HYBRID", "EASU", "AUTO",
                                             "BALANCED", "QUALITY"]),
                                 height * 0.020, pal["accent"][1])
                    elif row % 5 == 2:
                        sx0, sx1 = px1 - width * 0.22, px1 - width * 0.025
                        sy = ry + height * 0.014
                        draw.line([(sx0, sy), (sx1, sy)], fill=pal["track"],
                                  width=max(2, int(4 * s)))
                        frac = rng.uniform(0.2, 0.85)
                        draw.line([(sx0, sy), (sx0 + (sx1 - sx0) * frac, sy)],
                                  fill=pal["accent"][0],
                                  width=max(2, int(4 * s)))
                        draw.ellipse([sx0 + (sx1 - sx0) * frac - 4 * s,
                                      sy - 4 * s,
                                      sx0 + (sx1 - sx0) * frac + 4 * s,
                                      sy + 4 * s], fill=pal["text"])
                        ImageDraw.Draw(mask).rectangle(
                            [sx0, sy - 5 * s, sx1, sy + 5 * s], fill=255)
                    elif row % 5 == 3:
                        tw = width * 0.035
                        tx = px1 - tw - width * 0.03
                        ty = ry - height * 0.002
                        on = rng.random() < 0.55
                        draw.rounded_rectangle(
                            [tx, ty, tx + tw, ty + height * 0.028],
                            radius=int(height * 0.014),
                            fill=pal["accent"][1] if on else pal["track"],
                            outline=pal["border"], width=lw)
                        cx = tx + tw - height * 0.014 if on else \
                            tx + height * 0.014
                        cy = ty + height * 0.014
                        r = height * 0.011
                        draw.ellipse([cx - r, cy - r, cx + r, cy + r],
                                     fill=pal["text"])
                        ImageDraw.Draw(mask).rectangle(
                            [tx, ty, tx + tw, ty + height * 0.028], fill=255)
            # Right preview panel.
            rx0, ry0 = width * 0.62, bar_h + height * 0.05
            rx1, ry1 = width * 0.96, height * 0.80
            _ui_panel(draw, mask, [rx0, ry0, rx1, ry1], pal)
            _ui_text(draw, mask, (rx0 + width * 0.02, ry0 + height * 0.02),
                     "PREVIEW", height * 0.024, pal["text"])
            _ui_thumbnail(draw, mask,
                          [rx0 + width * 0.025, ry0 + height * 0.065,
                           rx1 - width * 0.025, ry0 + height * 0.34], rng)
            for i in range(6):
                yy = ry0 + height * (0.40 + i * 0.048)
                _ui_text(draw, mask, (rx0 + width * 0.025, yy),
                         rng.choice(WORDS) + " " + str(int(rng.integers(0, 999))),
                         height * 0.018,
                         pal["dim"] if i % 2 else pal["text"])
                draw.line([(rx0 + width * 0.025, yy + height * 0.034),
                           (rx1 - width * 0.025, yy + height * 0.034)],
                          fill=pal["border"], width=1)
        else:
            # ui_menu_dark / ui_menu_light: sidebar + card/list content.
            side_x = width * 0.22
            draw.rectangle([0, bar_h, side_x, height], fill=pal["panel"],
                           outline=pal["border"], width=lw)
            for row in range(11):
                ry = bar_h + height * (0.05 + row * 0.07)
                sel = row == int((t * 3 + rng.integers(0, 2)) % 11)
                box = [width * 0.015, ry, side_x - width * 0.015,
                       ry + height * 0.052]
                draw.rectangle(box,
                               fill=pal["panel2"] if sel else pal["panel"],
                               outline=pal["accent"][0] if sel
                               else pal["border"], width=lw)
                label = ["Home", "Library", "Store", "Downloads", "Settings",
                         "Themes", "Profiles", "Videos", "Screenshots",
                         "Network", "About"][row]
                _ui_text(draw, mask, (box[0] + width * 0.025, ry + height * 0.015),
                         label, height * 0.021,
                         pal["text"] if sel else pal["dim"])
                if sel:
                    ImageDraw.Draw(mask).rectangle(box, outline=255, width=lw)
            # Main content: header + card grid or settings rows.
            cx0 = side_x + width * 0.03
            if kind == "ui_menu_light":
                _ui_text(draw, mask, (cx0, bar_h + height * 0.035),
                         rng.choice(["All Games", "Installed", "Recently Played"]),
                         height * 0.034, pal["text"])
                # Search box.
                sb = [width * 0.62, bar_h + height * 0.032,
                      width * 0.95, bar_h + height * 0.075]
                _ui_panel(draw, mask, sb, pal, fill=pal["panel"], width=lw)
                _ui_text(draw, mask, (sb[0] + width * 0.012, sb[1] + height * 0.011),
                         "Search library", height * 0.019, pal["dim"])
                cards = 6
                for i in range(cards):
                    col, row = i % 3, i // 3
                    x0 = cx0 + col * width * 0.235
                    y0 = bar_h + height * (0.12 + row * 0.44)
                    cw, ch = width * 0.21, height * 0.39
                    _ui_panel(draw, mask, [x0, y0, x0 + cw, y0 + ch], pal,
                              fill=pal["panel"], width=lw)
                    _ui_thumbnail(draw, mask,
                                  [x0 + cw * 0.04, y0 + ch * 0.05,
                                   x0 + cw * 0.96, y0 + ch * 0.62], rng)
                    _ui_text(draw, mask, (x0 + cw * 0.05, y0 + ch * 0.67),
                             rng.choice(WORDS) + " " + str(int(rng.integers(1, 9))),
                             height * 0.022, pal["text"])
                    _ui_text(draw, mask, (x0 + cw * 0.05, y0 + ch * 0.76),
                             rng.choice(["Played 12h", "Ready", "Update 1.2 GB",
                                         "Installed"]),
                             height * 0.016, pal["dim"])
                    # Progress bar.
                    pb_y = y0 + ch * 0.88
                    draw.rectangle([x0 + cw * 0.05, pb_y,
                                    x0 + cw * 0.95, pb_y + height * 0.014],
                                   fill=pal["track"])
                    frac = rng.uniform(0.15, 1.0)
                    draw.rectangle([x0 + cw * 0.05, pb_y,
                                    x0 + cw * 0.05 + cw * 0.9 * frac, pb_y +
                                    height * 0.014],
                                   fill=pal["accent"][i % 4])
            else:
                _ui_text(draw, mask, (cx0, bar_h + height * 0.035),
                         "DISPLAY", height * 0.034, pal["text"])
                px0, py0 = cx0, bar_h + height * 0.095
                px1, py1 = width * 0.70, height * 0.84
                _ui_panel(draw, mask, [px0, py0, px1, py1], pal, width=lw)
                labels = ["Display Mode", "Resolution", "Frame Rate",
                          "Quality Preset", "Upscaler", "Sharpness",
                          "Render Scale", "V-Sync", "HDR", "Motion Blur"]
                for row, label in enumerate(labels):
                    ry = py0 + height * (0.035 + row * 0.067)
                    draw.line([(px0 + width * 0.02, ry + height * 0.045),
                               (px1 - width * 0.02, ry + height * 0.045)],
                              fill=pal["border"], width=1)
                    _ui_text(draw, mask, (px0 + width * 0.025, ry), label,
                             height * 0.022, pal["text"])
                    if row in (3, 4):
                        val = ("QUALITY" if row == 3 else "HYBRID") \
                            if row == 3 or rng.random() < 0.5 else "BALANCED"
                        _ui_text(draw, mask, (px1 - width * 0.14, ry), val,
                                 height * 0.021, pal["accent"][1])
                    elif row in (7, 8):
                        tw = width * 0.04
                        tx = px1 - tw - width * 0.025
                        ty = ry
                        on = rng.random() < 0.6
                        draw.rounded_rectangle(
                            [tx, ty, tx + tw, ty + height * 0.027],
                            radius=int(height * 0.013),
                            fill=pal["accent"][1] if on else pal["track"],
                            outline=pal["border"], width=lw)
                        cx = tx + tw - height * 0.013 if on else \
                            tx + height * 0.013
                        cy = ty + height * 0.0135
                        r = height * 0.0105
                        draw.ellipse([cx - r, cy - r, cx + r, cy + r],
                                     fill=pal["text"])
                        ImageDraw.Draw(mask).rectangle(
                            [tx, ty, tx + tw, ty + height * 0.027], fill=255)
                    elif row in (5, 6):
                        sx0, sx1 = px1 - width * 0.24, px1 - width * 0.025
                        sy = ry + height * 0.014
                        draw.line([(sx0, sy), (sx1, sy)], fill=pal["track"],
                                  width=max(2, int(4 * s)))
                        frac = rng.uniform(0.2, 0.85)
                        draw.ellipse([sx0 + (sx1 - sx0) * frac - 4 * s,
                                      sy - 4 * s,
                                      sx0 + (sx1 - sx0) * frac + 4 * s,
                                      sy + 4 * s], fill=pal["text"])
                        ImageDraw.Draw(mask).rectangle(
                            [sx0, sy - 5 * s, sx1, sy + 5 * s], fill=255)
                    else:
                        _ui_text(draw, mask, (px1 - width * 0.15, ry),
                                 rng.choice(["WINDOWED", "2560 x 1440",
                                             "144 Hz", "Borderless"]),
                                 height * 0.020, pal["dim"])
                # Right info/preview card.
                rx0 = width * 0.73
                _ui_panel(draw, mask, [rx0, bar_h + height * 0.095,
                                       width * 0.97, height * 0.84], pal)
                _ui_thumbnail(draw, mask,
                              [rx0 + width * 0.02, bar_h + height * 0.13,
                               width * 0.95, bar_h + height * 0.37], rng)
                for i in range(8):
                    _ui_text(draw, mask, (rx0 + width * 0.025,
                                          bar_h + height * (0.43 + i * 0.045)),
                             rng.choice(WORDS) + ": " +
                             rng.choice(["ON", "OFF", "AUTO", "10.5 ms", "24"]),
                             height * 0.018,
                             pal["text"] if i % 2 == 0 else pal["dim"])
            # Bottom action buttons.
            by = height * 0.89
            for i, (label, col) in enumerate((("APPLY", pal["accent"][0]),
                                              ("CANCEL", pal["dim"]))):
                bx = width * (0.74 + i * 0.125)
                _ui_panel(draw, mask, [bx, by, bx + width * 0.11,
                                       by + height * 0.055], pal,
                          fill=pal["button"], width=lw)
                _ui_text(draw, mask, (bx + width * 0.055,
                                      by + height * 0.016), label,
                         height * 0.022, col, anchor="mm")
        # Optional toast notification.
        if rng.random() < 0.5:
            tw, th = width * 0.23, height * 0.07
            tx = width * 0.72
            ty = height * 0.82
            _ui_panel(draw, mask, [tx, ty, tx + tw, ty + th], pal,
                      fill=pal["panel2"], width=lw)
            _ui_text(draw, mask, (tx + tw * 0.06, ty + th * 0.22),
                     rng.choice(["Settings saved", "Update available",
                                 "Profile loaded"]), height * 0.019,
                     pal["text"])
        return finish(image, width, height, rng, grain=0.010), mask

    if kind in ("hud_status", "test_hud_combat"):
        # Gameplay-like backdrop: terrain silhouettes + particles, then HUD.
        dark_scene = rng.random() < 0.5
        if dark_scene:
            image = background_gradient(width, height, (20, 34, 64),
                                        (120, 84, 70))
        else:
            image = background_gradient(width, height, (120, 175, 225),
                                        (220, 232, 238))
        draw = ImageDraw.Draw(image)
        # Mountain silhouettes.
        for layer, (ybase, tone) in enumerate(((0.58, 0.72), (0.66, 0.48))):
            pts = [(0, height), (0, height * ybase)]
            for k in range(1, 14):
                x = width * k / 13.0
                y = height * (ybase - 0.08 * math.sin(k * 1.1 + layer) -
                              0.05 * rng.random())
                pts.append((x, y))
            pts.append((width, height))
            draw.polygon(pts, fill=hsv(jitter_hue(rng, 0.60), 0.25,
                                       tone * 0.6))
        # Ground and abstract midground shapes.
        draw.rectangle([0, height * 0.72, width, height],
                       fill=hsv(jitter_hue(rng, 0.08), 0.35, 0.28))
        for _ in range(int(rng.integers(10, 26))):
            x = rng.uniform(0.05, 0.95) * width
            y = rng.uniform(0.58, 0.78) * height
            r = rng.uniform(0.01, 0.04) * height
            draw.ellipse([x - r, y - r * 1.5, x + r, y + r],
                         fill=hsv(jitter_hue(rng, rng.random()), 0.5, 0.35))
        # Muzzle/particle effects in combat HUD.
        overlay = Image.new("RGBA", (width, height), (0, 0, 0, 0))
        od = ImageDraw.Draw(overlay)
        if kind == "test_hud_combat":
            for _ in range(120):
                px = rng.uniform(0.3, 0.8) * width
                py = rng.uniform(0.3, 0.7) * height
                col = [hsv(0.08, 0.9, 1.0), hsv(0.02, 0.9, 1.0),
                       hsv(0.55, 0.8, 1.0)][int(rng.integers(3))]
                r = rng.uniform(1, 4) * s
                od.ellipse([px - r, py - r, px + r, py + r],
                           fill=col + (180,))
        image = composite_overlay(image, overlay)
        draw = ImageDraw.Draw(image)
        mask = Image.new("L", (width, height), 0)
        pal = _ui_palette(rng, dark=True)
        pal["panel"] = (10, 12, 18)
        pal["panel2"] = (20, 24, 34)
        pal["border"] = (120, 132, 154)
        # Top compass strip.
        cy0 = height * 0.025
        draw.rectangle([width * 0.34, cy0, width * 0.66, cy0 + height * 0.035],
                       fill=(10, 12, 18), outline=(90, 100, 120), width=lw)
        for k in range(17):
            cx = width * (0.35 + 0.30 * k / 16.0)
            hh = height * (0.015 if k % 4 else 0.025)
            draw.line([(cx, cy0 + height * 0.035 - hh),
                       (cx, cy0 + height * 0.035)], fill=(230, 235, 240),
                      width=lw)
            if k % 4 == 0:
                _ui_text(draw, mask, (cx, cy0 + height * 0.002),
                         "NESW"[k // 4 % 4], height * 0.018,
                         (230, 235, 240), anchor="ma", mask_text=False)
        # Minimap top-right.
        ms = height * 0.22
        mx0, my0 = width * 0.98 - ms, height * 0.05
        _ui_panel(draw, mask, [mx0, my0, mx0 + ms, my0 + ms], pal,
                  fill=(14, 22, 28), width=2)
        for _ in range(12):
            x0 = mx0 + rng.uniform(0.05, 0.95) * ms
            y0 = my0 + rng.uniform(0.05, 0.95) * ms
            r = rng.uniform(2, 8) * s
            draw.ellipse([x0 - r, y0 - r, x0 + r, y0 + r],
                         fill=hsv(0.32, 0.45, rng.uniform(0.25, 0.55)))
        for _ in range(12):
            x0 = mx0 + rng.uniform(0.05, 0.95) * ms
            y0 = my0 + rng.uniform(0.05, 0.95) * ms
            r = rng.uniform(2, 5) * s
            draw.ellipse([x0 - r, y0 - r, x0 + r, y0 + r],
                         fill=pal["bad"] if rng.random() < 0.4 else
                         pal["good"])
        draw.polygon([(mx0 + ms * 0.5, my0 + ms * 0.45),
                      (mx0 + ms * 0.42, my0 + ms * 0.62),
                      (mx0 + ms * 0.58, my0 + ms * 0.62)],
                     fill=pal["accent"][0])
        # Crosshair & hit marker.
        cx, cy = width * 0.5, height * 0.5
        for dx, dy in ((0, 1), (0, -1), (1, 0), (-1, 0)):
            draw.line([(cx + dx * 10 * s, cy + dy * 10 * s),
                       (cx + dx * 28 * s, cy + dy * 28 * s)],
                      fill=(245, 250, 245), width=max(1, int(2 * s)))
        draw.ellipse([cx - 3 * s, cy - 3 * s, cx + 3 * s, cy + 3 * s],
                     fill=(255, 90, 70))
        if kind == "test_hud_combat":
            for k in range(4):
                a = math.pi / 4 + k * math.pi / 2
                draw.line([(cx + math.cos(a) * 12 * s,
                            cy + math.sin(a) * 12 * s),
                           (cx + math.cos(a) * 26 * s,
                            cy + math.sin(a) * 26 * s)],
                          fill=pal["bad"], width=max(2, int(3 * s)))
        # Health/armor bars bottom-left.
        bx0, by0 = width * 0.03, height * 0.84
        for i, (label, col) in enumerate((("HEALTH", pal["good"]),
                                          ("ARMOR", pal["accent"][0]))):
            y = by0 + i * height * 0.075
            _ui_text(draw, mask, (bx0, y - height * 0.032), label,
                     height * 0.02, (235, 240, 245))
            draw.rectangle([bx0, y, bx0 + width * 0.21, y + height * 0.038],
                           fill=(14, 16, 22), outline=(180, 190, 200),
                           width=lw)
            frac = rng.uniform(0.35, 0.95)
            draw.rectangle([bx0 + 3 * s, y + 3 * s,
                            bx0 + 3 * s + (width * 0.21 - 6 * s) * frac,
                            y + height * 0.038 - 3 * s], fill=col)
            _ui_text(draw, mask, (bx0 + width * 0.215, y),
                     str(int(frac * 100)), height * 0.023,
                     (240, 244, 248))
        # Ammo/weapon bottom-right.
        ax0, ay0 = width * 0.78, height * 0.83
        _ui_panel(draw, mask, [ax0 - width * 0.02, ay0 - height * 0.04,
                               width * 0.98, height * 0.95], pal, width=2)
        _ui_text(draw, mask, (ax0, ay0), str(int(rng.integers(12, 60))),
                 height * 0.085, (250, 250, 250))
        _ui_text(draw, mask, (ax0 + width * 0.09, ay0 + height * 0.04),
                 "/ " + str(int(rng.integers(80, 400))), height * 0.036,
                 (200, 208, 220))
        _ui_text(draw, mask, (ax0, ay0 + height * 0.078),
                 rng.choice(["RIFLE", "CARBINE", "SMG", "PISTOL"]),
                 height * 0.022, (220, 228, 238))
        for k in range(5):
            draw.rectangle([ax0 + k * width * 0.014, ay0 + height * 0.055,
                            ax0 + k * width * 0.014 + width * 0.008,
                            ay0 + height * 0.07],
                           fill=pal["warn"] if k < 3 else (60, 64, 72))
        # Objective, kill feed, subtitles, damage numbers.
        if kind == "hud_status":
            _ui_text(draw, mask, (width * 0.04, height * 0.04),
                     "OBJECTIVE", height * 0.02, pal["warn"])
            _ui_text(draw, mask, (width * 0.04, height * 0.07),
                     "Reach the relay station", height * 0.024,
                     (240, 244, 248))
            for i in range(4):
                _ui_text(draw, mask, (width * 0.04, height * (0.14 + i * 0.032)),
                         "ALLY  eliminated  ENEMY " + str(int(rng.integers(10, 90))),
                         height * 0.018, (220, 226, 232))
            _ui_panel(draw, mask, [width * 0.26, height * 0.84,
                                   width * 0.74, height * 0.92], pal,
                      fill=(10, 12, 18), width=2)
            _ui_text(draw, mask, (width * 0.5, height * 0.855),
                     "\"Hold the bridge until extraction arrives.\"",
                     height * 0.026, (245, 245, 248), anchor="ma")
        else:
            # Combat HUD extra elements.
            _ui_text(draw, mask, (width * 0.03, height * 0.05),
                     "SCORE  " + str(int(rng.integers(1200, 9800))),
                     height * 0.034, (250, 232, 160))
            _ui_text(draw, mask, (width * 0.03, height * 0.095),
                     "WAVE " + str(int(rng.integers(1, 9))) +
                     " / TARGETS " + str(int(rng.integers(2, 20))),
                     height * 0.022, (230, 236, 242))
            for i in range(5):
                yy = height * (0.15 + i * 0.031)
                _ui_text(draw, mask, (width * 0.03, yy),
                         rng.choice(["P1", "P2", "P3", "P4"]) + "  " +
                         rng.choice(["HEADSHOT", "ASSIST", "OBJECTIVE",
                                     "DOUBLE KILL", "CAPTURE"]) + "  " +
                         str(int(rng.integers(50, 999))),
                         height * 0.018,
                         [pal["warn"], pal["good"], pal["accent"][0],
                          pal["bad"]][i % 4])
            for _ in range(7):
                x = rng.uniform(0.25, 0.75) * width
                y = rng.uniform(0.2, 0.75) * height
                _ui_text(draw, mask, (x, y),
                         "-" + str(int(rng.integers(12, 240))),
                         height * rng.uniform(0.022, 0.04), (255, 220, 90))
            _ui_panel(draw, mask, [width * 0.28, height * 0.84,
                                   width * 0.72, height * 0.92], pal,
                      fill=(10, 12, 18), width=2)
            _ui_text(draw, mask, (width * 0.5, height * 0.855),
                     "\"Squad two, push the south entrance now!\"",
                     height * 0.026, (245, 245, 248), anchor="ma")
            for k in range(4):
                cx = width * (0.30 + k * 0.045)
                cy = height * 0.75
                r = height * 0.022
                draw.ellipse([cx - r, cy - r, cx + r, cy + r],
                             outline=(230, 236, 242), width=max(2, int(3 * s)))
                draw.arc([cx - r, cy - r, cx + r, cy + r], -90,
                         -90 + 360 * rng.uniform(0.2, 1.0),
                         fill=pal["accent"][k % 4], width=max(2, int(3 * s)))
                _ui_text(draw, mask, (cx, cy), str(k + 1), height * 0.022,
                         (240, 244, 248), anchor="mm")
        return finish(image, width, height, rng, grain=0.012), mask

    if kind == "test_ui_console":
        pal = _ui_palette(rng, dark=False)
        image = _ui_background(width, height, pal, rng)
        draw = ImageDraw.Draw(image)
        mask = Image.new("L", (width, height), 0)
        bar_h = height * 0.075
        draw.rectangle([0, 0, width, bar_h], fill=pal["panel2"],
                       outline=pal["border"], width=lw)
        _ui_text(draw, mask, (width * 0.025, bar_h * 0.25), "OPENFG CONSOLE",
                 height * 0.032, pal["text"])
        # Side library list.
        side_w = width * 0.24
        _ui_panel(draw, mask, [0, bar_h, side_w, height], pal,
                  fill=pal["panel"], width=lw)
        _ui_text(draw, mask, (width * 0.02, bar_h + height * 0.025),
                 "LIBRARY", height * 0.020, pal["dim"])
        for i in range(12):
            yy = bar_h + height * (0.065 + i * 0.068)
            selected = i == 2
            if selected:
                draw.rectangle([width * 0.01, yy - height * 0.008,
                                side_w - width * 0.01,
                                yy + height * 0.042],
                               fill=pal["panel2"],
                               outline=pal["accent"][0], width=lw)
            _ui_thumbnail(draw, mask,
                          [width * 0.02, yy, width * 0.07, yy + height * 0.035],
                          rng)
            _ui_text(draw, mask, (width * 0.082, yy),
                     rng.choice(WORDS) + " " + str(int(rng.integers(1, 70))),
                     height * 0.020, pal["text"] if selected else pal["dim"])
            _ui_text(draw, mask, (width * 0.082, yy + height * 0.022),
                     rng.choice(["12.4 GB", "Ready", "45%", "v2.1"]),
                     height * 0.014, pal["dim"])
        # Main area: header, featured banner, card grid.
        mx0 = side_w + width * 0.03
        _ui_text(draw, mask, (mx0, bar_h + height * 0.03),
                 rng.choice(["Featured", "Discover", "Continue Playing"]),
                 height * 0.032, pal["text"])
        _ui_panel(draw, mask, [mx0, bar_h + height * 0.085,
                               width * 0.97, bar_h + height * 0.36], pal)
        _ui_thumbnail(draw, mask,
                      [mx0 + width * 0.012, bar_h + height * 0.10,
                       width * 0.60, bar_h + height * 0.345], rng)
        _ui_text(draw, mask, (width * 0.63, bar_h + height * 0.12),
                 rng.choice(WORDS) + ": " + rng.choice(WORDS),
                 height * 0.030, pal["text"])
        for k in range(4):
            _ui_text(draw, mask,
                     (width * 0.63, bar_h + height * (0.17 + k * 0.032)),
                     rng.choice(["4.8 / 5", "Action / Co-op", "1.2M players",
                                 "Updated today", "Synthetic demo"]),
                     height * 0.019, pal["dim"])
        _ui_panel(draw, mask, [width * 0.63, bar_h + height * 0.30,
                               width * 0.70, bar_h + height * 0.345], pal,
                  fill=pal["accent"][0], width=lw)
        _ui_text(draw, mask, (width * 0.665, bar_h + height * 0.312),
                 "PLAY", height * 0.022, (250, 250, 250), anchor="mm")
        cards = 8
        for i in range(cards):
            col, row = i % 4, i // 4
            x0 = mx0 + col * width * 0.177
            y0 = bar_h + height * (0.40 + row * 0.27)
            cw, ch = width * 0.16, height * 0.235
            _ui_panel(draw, mask, [x0, y0, x0 + cw, y0 + ch], pal, width=lw)
            _ui_thumbnail(draw, mask,
                          [x0 + cw * 0.05, y0 + ch * 0.06,
                           x0 + cw * 0.95, y0 + ch * 0.58], rng)
            _ui_text(draw, mask, (x0 + cw * 0.06, y0 + ch * 0.63),
                     rng.choice(WORDS), height * 0.021, pal["text"])
            _ui_text(draw, mask, (x0 + cw * 0.06, y0 + ch * 0.75),
                     rng.choice(["New", "50% off", "Free", "Demo"]),
                     height * 0.016, pal["accent"][i % 4])
            draw.rectangle([x0 + cw * 0.06, y0 + ch * 0.87,
                            x0 + cw * 0.94, y0 + ch * 0.94],
                           fill=pal["track"])
            frac = rng.uniform(0.1, 1.0)
            draw.rectangle([x0 + cw * 0.06, y0 + ch * 0.87,
                            x0 + cw * (0.06 + 0.88 * frac), y0 + ch * 0.94],
                           fill=pal["accent"][(i + 1) % 4])
        # Footer status.
        draw.rectangle([side_w, height * 0.94, width, height],
                       fill=pal["panel2"], outline=pal["border"], width=lw)
        _ui_text(draw, mask, (side_w + width * 0.02, height * 0.95),
                 "Downloads: 1 active   Network: online   Storage: 412 GB free",
                 height * 0.017, pal["dim"])
        return finish(image, width, height, rng, grain=0.010), mask

    # default fallback (should not be reached)
    raise ValueError(f"unknown ui scene {kind!r}")


def _vector_glyph(draw, x, y, w, h, rng, color, width=2):
    kind = int(rng.integers(5))
    if kind == 0:
        pts = [(x, y + h * rng.uniform(0, 1))]
        for i in range(1, 5):
            pts.append((x + w * i / 4.0,
                        y + h * rng.choice([0.0, 0.25, 0.5, 0.75, 1.0])))
        draw.line(pts, fill=color, width=width)
    elif kind == 1:
        draw.rectangle([x, y, x + w, y + h], outline=color, width=width)
        draw.line([(x + w * 0.25, y + h * 0.5),
                   (x + w * 0.75, y + h * 0.5)], fill=color, width=width)
    elif kind == 2:
        draw.ellipse([x, y, x + w, y + h], outline=color, width=width)
        draw.line([(x + w * 0.15, y + h * 0.85),
                   (x + w * 0.85, y + h * 0.15)], fill=color, width=width)
    elif kind == 3:
        draw.line([(x, y + h * 0.25), (x + w, y + h * 0.25)],
                  fill=color, width=width)
        draw.line([(x, y + h * 0.70), (x + w, y + h * 0.70)],
                  fill=color, width=width)
        draw.ellipse([x + w * 0.42, y + h * 0.40,
                      x + w * 0.58, y + h * 0.56], fill=color)
    else:
        pts = [(x + w * i / 5.0,
                y + h * (0.5 + 0.45 * (1 if i % 2 else -1)))
               for i in range(6)]
        draw.line(pts, fill=color, width=width)


# --------------------------------------------------------------------------
# Compression / aliasing families


def artifacts(width, height, t, rng, kind):
    s = height / 720.0
    if kind == "compressed_blocks":
        # Clean high-detail geometric/photo-like composition.
        pal = _ui_palette(rng, dark=False)
        image = background_gradient(width, height, pal["bg0"], pal["bg1"])
        draw = ImageDraw.Draw(image)
        for _ in range(int(rng.integers(14, 28))):
            x0 = rng.uniform(-0.1, 1.0) * width
            y0 = rng.uniform(-0.1, 1.0) * height
            ww = rng.uniform(0.05, 0.3) * width
            hh = rng.uniform(0.04, 0.26) * height
            col = hsv(jitter_hue(rng, rng.random()), rng.uniform(0.3, 0.85),
                      rng.uniform(0.4, 0.95))
            if rng.random() < 0.5:
                draw.rectangle([x0, y0, x0 + ww, y0 + hh], fill=col,
                               outline=(20, 20, 24), width=max(1, int(2 * s)))
            else:
                draw.ellipse([x0, y0, x0 + ww, y0 + hh], fill=col,
                             outline=(20, 20, 24), width=max(1, int(2 * s)))
            for k in range(3):
                yy = y0 + hh * rng.uniform(0.15, 0.85)
                draw.line([(x0 + ww * 0.08, yy),
                           (x0 + ww * rng.uniform(0.4, 0.92), yy)],
                          fill=(250, 250, 250), width=max(1, int(1.5 * s)))
        # Gradient bands and tiny vector glyphs.
        for k in range(7):
            y = height * k / 7.0
            for x0 in range(0, int(width / 20), 2):
                col = hsv(jitter_hue(rng, k / 7.0 + x0 * 0.002), 0.5, 0.7)
                draw.rectangle([x0 * 20, y, (x0 + 2) * 20, y + height / 7.0],
                               fill=col)
        for _ in range(int(rng.integers(30, 70))):
            _vector_glyph(draw, rng.uniform(0, 1) * width,
                          rng.uniform(0, 1) * height,
                          rng.uniform(8, 30) * s, rng.uniform(8, 30) * s,
                          rng, (250, 250, 250) if rng.random() < 0.5 else
                          (18, 18, 22), width=max(1, int(2 * s)))
        return finish(image, width, height, rng, grain=0.012), None

    if kind == "ringing_edges":
        # High-contrast crisp shapes and text over smooth gradients.
        image = background_gradient(width, height, (40, 46, 58), (180, 196, 214))
        draw = ImageDraw.Draw(image)
        for _ in range(int(rng.integers(8, 18))):
            cx = rng.uniform(0.05, 0.95) * width
            cy = rng.uniform(0.05, 0.95) * height
            r = rng.uniform(0.04, 0.18) * height
            for k in range(int(rng.integers(3, 8))):
                rr = r * (1 - k * 0.16)
                draw.ellipse([cx - rr, cy - rr, cx + rr, cy + rr],
                             outline=(250, 250, 250) if k % 2 else (12, 12, 14),
                             width=max(2, int(3 * s)))
        for _ in range(int(rng.integers(4, 10))):
            x0 = rng.uniform(0.02, 0.8) * width
            y0 = rng.uniform(0.05, 0.9) * height
            ww = rng.uniform(0.06, 0.25) * width
            hh = rng.uniform(0.02, 0.12) * height
            draw.rectangle([x0, y0, x0 + ww, y0 + hh],
                           fill=(248, 248, 248) if rng.random() < 0.5
                           else (10, 10, 12))
        for _ in range(int(rng.integers(8, 16))):
            _ui_text(draw, None, (rng.uniform(0.02, 0.8) * width,
                                  rng.uniform(0.02, 0.9) * height),
                     rng.choice(WORDS) + " " + rng.choice(WORDS),
                     height * rng.uniform(0.025, 0.07),
                     (250, 250, 250) if rng.random() < 0.5 else (12, 12, 14))
        # Fine checker patches.
        for _ in range(3):
            x0, y0 = rng.uniform(0.05, 0.7) * width, rng.uniform(0.05, 0.7) * height
            cw, ch = width * 0.22, height * 0.22
            cell = max(4, int(8 * s))
            for yy in range(0, int(ch), cell):
                for xx in range(0, int(cw), cell):
                    if ((xx // cell + yy // cell) % 2) == 0:
                        draw.rectangle([x0 + xx, y0 + yy, x0 + xx + cell,
                                        y0 + yy + cell], fill=(248, 248, 248))
        return finish(image, width, height, rng, grain=0.012), None

    if kind == "noise_field":
        # Smooth colorful gradients + fine stars/organic detail.
        arr = np.zeros((height, width, 3), dtype=np.float32)
        f1 = fractal_noise(width, height, rng, octaves=5, base=3)
        f2 = fractal_noise(width, height, rng, octaves=5, base=4)
        yy = np.linspace(0, 1, height, dtype=np.float32)[:, None]
        xx = np.linspace(0, 1, width, dtype=np.float32)[None, :]
        hh = rng.uniform(0, 1)
        arr[..., 0] = 0.35 + 0.45 * np.sin(2 * np.pi * (hh + f1 * 1.4 + xx * 0.2))
        arr[..., 1] = 0.30 + 0.45 * np.sin(2 * np.pi * (hh + 0.33 + f2 * 1.5 + yy * 0.3))
        arr[..., 2] = 0.35 + 0.40 * np.cos(2 * np.pi * (hh + 0.66 + f1 * 0.8 - xx * 0.2))
        arr = np.clip(arr, 0, 1)
        image = rgb_image(arr)
        draw = ImageDraw.Draw(image)
        for _ in range(int(rng.integers(30, 120))):
            x = rng.uniform(0, width)
            y = rng.uniform(0, height)
            r = rng.uniform(0.8, 3.5) * s
            draw.ellipse([x - r, y - r, x + r, y + r],
                         fill=(245, 248, 255) if rng.random() < 0.7
                         else (24, 28, 38))
        for _ in range(int(rng.integers(4, 10))):
            cx = rng.uniform(0, 1) * width
            cy = rng.uniform(0, 1) * height
            r = rng.uniform(0.02, 0.08) * height
            draw.ellipse([cx - r, cy - r, cx + r, cy + r],
                         outline=(240, 242, 250), width=max(1, int(2 * s)))
        return finish(image, width, height, rng, grain=0.018), None

    if kind == "scanlines_crt":
        # Retro terminal/game UI with fine lines and sprites.
        image = background_gradient(width, height, (8, 14, 20), (16, 34, 38))
        draw = ImageDraw.Draw(image)
        arr = float_image(image)
        arr[::max(2, int(3 * s))] *= 0.72
        image = rgb_image(arr)
        draw = ImageDraw.Draw(image)
        mask = Image.new("L", (width, height), 0)
        green = (120, 255, 170)
        amber = (255, 190, 80)
        crt_pal = _ui_palette(rng, dark=True)
        crt_pal["panel"] = (10, 25, 24)
        crt_pal["border"] = green
        _ui_panel(draw, mask, [width * 0.06, height * 0.08,
                               width * 0.94, height * 0.92], crt_pal,
                  outline=green, width=max(2, int(3 * s)))
        _ui_text(draw, mask, (width * 0.09, height * 0.11),
                 "SYSTEM READY  //  RENDER MODE", height * 0.032, green)
        for row in range(11):
            yy = height * (0.19 + row * 0.055)
            _ui_text(draw, mask, (width * 0.09, yy),
                     f"{row:02d}> " + "".join(
                         rng.choice(list(ALPHABET)) for _ in range(46)),
                     height * 0.023, amber if row % 3 == 0 else green)
            draw.line([(width * 0.09, yy + height * 0.04),
                       (width * 0.91, yy + height * 0.04)],
                      fill=(30, 66, 54), width=1)
        # Sprite-like shapes and gauges.
        for _ in range(int(rng.integers(5, 12))):
            x = rng.uniform(0.12, 0.8) * width
            y = rng.uniform(0.2, 0.8) * height
            sz = rng.uniform(0.03, 0.08) * height
            col = [green, amber, (255, 90, 90), (120, 190, 255)][
                int(rng.integers(4))]
            if rng.random() < 0.5:
                draw.rectangle([x, y, x + sz, y + sz],
                               outline=col, width=max(2, int(2 * s)))
            else:
                draw.polygon([(x, y + sz), (x + sz / 2, y),
                              (x + sz, y + sz)], outline=col,
                             fill=tuple(int(c * 0.25) for c in col),
                             width=max(2, int(2 * s)))
        return finish(image, width, height, rng, grain=0.018), mask

    if kind == "pixel_art_edges":
        # Crisp pixel-art-like scene with 1px-ish outlines.
        pal = _ui_palette(rng, dark=False)
        block = max(3, int(4 * s))
        gw, gh = max(8, width // block), max(8, height // block)
        image = background_gradient(width, height, (120, 190, 235),
                                    (230, 242, 248))
        draw = ImageDraw.Draw(image)
        # Draw at coarse grid, then map coords.
        def crect(x0, y0, x1, y1, fill, outline=None):
            draw.rectangle([x0 * block, y0 * block, (x1 + 1) * block - 1,
                            (y1 + 1) * block - 1], fill=fill,
                           outline=outline, width=max(1, int(2 * s)))

        def cpoly(pts, fill, outline=None):
            coords = [(px * block, py * block) for px, py in pts]
            draw.polygon(coords, fill=fill, outline=outline)

        # Sky sun + clouds.
        sx, sy = int(gw * rng.uniform(0.15, 0.85)), int(gh * 0.2)
        crect(sx - 4, sy - 4, sx + 4, sy + 4, (255, 240, 180))
        for _ in range(4):
            cx, cy = int(rng.uniform(0.05, 0.95) * gw), int(rng.uniform(0.08, 0.35) * gh)
            crect(cx - 6, cy - 2, cx + 6, cy + 2, (250, 252, 255))
        # Mountains/hills.
        for layer in range(3):
            pts = [(0, gh)]
            for k in range(0, 13):
                x = k / 12.0 * (gw - 1)
                y = gh * (0.45 + layer * 0.12) - \
                    rng.uniform(0.02, 0.15) * gh
                pts.append((x, y))
            pts.append((gw - 1, gh))
            cpoly(pts, hsv(jitter_hue(rng, 0.30 + layer * 0.02), 0.55,
                           0.42 - layer * 0.07),
                  outline=(20, 30, 24))
        # Ground and pixel trees.
        crect(0, int(gh * 0.72), gw - 1, gh - 1, (70, 132, 66),
              outline=(24, 48, 26))
        for _ in range(int(rng.integers(5, 12))):
            tx = int(rng.uniform(0.03, 0.97) * gw)
            ty = int(rng.uniform(0.58, 0.82) * gh)
            th = int(rng.uniform(0.12, 0.28) * gh)
            tw = max(2, th // 3)
            crect(tx - 1, ty, tx, ty + th // 3, (92, 66, 42),
                  outline=(40, 28, 20))
            cpoly([(tx - tw, ty), (tx, ty - th), (tx + tw, ty)],
                  (44, 104, 54), outline=(18, 44, 24))
        # Pixel hero sprite / castle.
        hx, hy = int(gw * rng.uniform(0.3, 0.7)), int(gh * 0.78)
        crect(hx - 2, hy - 10, hx + 2, hy, (200, 60, 60),
              outline=(50, 16, 20))
        crect(hx - 3, hy - 14, hx + 3, hy - 10, (240, 200, 150),
              outline=(50, 30, 20))
        # Floating coins/platforms.
        for _ in range(int(rng.integers(4, 10))):
            cx, cy = int(rng.uniform(0.05, 0.95) * gw), int(rng.uniform(0.2, 0.7) * gh)
            crect(cx, cy, cx + 2, cy + 1, (250, 210, 70),
                  outline=(120, 80, 20))
        return finish(image, width, height, rng, grain=0.012), None

    # test_artifacts_video
    pal = _ui_palette(rng, dark=rng.random() < 0.6)
    image = _ui_background(width, height, pal, rng)
    draw = ImageDraw.Draw(image)
    # Gameplay-ish background with terrain + particles.
    for _ in range(int(rng.integers(4, 10))):
        x0 = rng.uniform(-0.1, 0.8) * width
        y0 = rng.uniform(0.35, 0.8) * height
        ww = rng.uniform(0.15, 0.5) * width
        hh = rng.uniform(0.08, 0.25) * height
        draw.polygon([(x0, y0 + hh), (x0 + ww * 0.5, y0),
                      (x0 + ww, y0 + hh)],
                     fill=hsv(jitter_hue(rng, rng.random()), 0.45, 0.45),
                     outline=(16, 18, 22))
    for _ in range(int(rng.integers(20, 60))):
        x = rng.uniform(0, width)
        y = rng.uniform(0, height)
        r = rng.uniform(1, 6) * s
        draw.ellipse([x - r, y - r, x + r, y + r],
                     fill=hsv(jitter_hue(rng, 0.08), 0.85, 0.95))
    mask = Image.new("L", (width, height), 0)
    # HUD/text overlay with sharp thin elements.
    _ui_text(draw, mask, (width * 0.04, height * 0.04),
             rng.choice(["OBJECTIVE: ESCORT", "SCORE 128740",
                         "WAVE 07 / 12", "RENDER: HYBRID"]),
             height * 0.036, (248, 248, 248))
    _ui_panel(draw, mask, [width * 0.03, height * 0.82,
                           width * 0.40, height * 0.94], pal, width=2)
    for i in range(3):
        _ui_text(draw, mask, (width * 0.045, height * (0.84 + i * 0.03)),
                 rng.choice(WORDS) + "  " + str(int(rng.integers(0, 999))),
                 height * 0.020, (240, 244, 248))
    for _ in range(int(rng.integers(30, 90))):
        x = rng.uniform(0, width)
        y = rng.uniform(0, height)
        L = rng.uniform(0.01, 0.06) * height
        draw.line([(x, y), (x + L, y - L * rng.uniform(0.2, 1.0))],
                  fill=(250, 250, 250), width=max(1, int(1.5 * s)))
    return finish(image, width, height, rng, grain=0.015), mask


# --------------------------------------------------------------------------
# Registry

RENDERERS = {
    **{name: (lambda w, h, t, r, n=name: landscape(w, h, t, r, n))
       for name in LAND_THEMES},
    **{name: (lambda w, h, t, r, n=name: architecture(w, h, t, r, n))
       for name in (
           "facade_brick", "glass_tower", "industrial_pipes", "bridge_truss",
           "roof_tiles", "shelf_warehouse", "neon_street", "cathedral_glass",
           "val_factory_pipes", "val_thin_railings",
           "test_architecture_arcade")},
    **{name: (lambda w, h, t, r, n=name: foliage(w, h, t, r, n))
       for name in ("leaf_cluster", "val_forest_canopy", "grass_strokes",
                    "rock_scatter", "branch_twigs")},
    "test_foliage_fern": fern_family,
    **{name: (lambda w, h, t, r, n=name: effects(w, h, t, r, n))
       for name in ("smoke_plumes", "val_sparks_smoke", "spark_shower",
                    "rain_window", "water_ripples", "test_water_caustics")},
    **{name: (lambda w, h, t, r, n=name: patterns(w, h, t, r, n))
       for name in ("zone_plate", "checker_edges", "moire_grid",
                    "voronoi_mosaic", "val_plasma_cells", "plasma_fractal",
                    "test_pattern_moire")},
    **{name: (lambda w, h, t, r, n=name: ui_scene(w, h, t, r, n))
       for name in ("ui_menu_dark", "ui_menu_light", "text_terminal",
                    "glyph_atlas", "hud_status", "val_ui_settings",
                    "test_ui_console", "test_hud_combat")},
    **{name: (lambda w, h, t, r, n=name: artifacts(w, h, t, r, n))
       for name in ("compressed_blocks", "ringing_edges", "noise_field",
                    "scanlines_crt", "pixel_art_edges",
                    "test_artifacts_video")},
}

assert set(RENDERERS) == set(V5_SCENES), (
    sorted(set(V5_SCENES) - set(RENDERERS)),
    sorted(set(RENDERERS) - set(V5_SCENES)))


def render_scene(scene, width, height, t, rng):
    if scene not in RENDERERS:
        raise KeyError(scene)
    return RENDERERS[scene](width, height, t, rng)
