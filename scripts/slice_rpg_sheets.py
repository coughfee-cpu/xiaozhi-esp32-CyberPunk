#!/usr/bin/env python3
"""Slice your own RPG art sheets into the [ RPG ] v2 microSD layout.

Runs on a PC with Python 3.9+ and Pillow only (no numpy). Reads the raw JPG /
PNG sheets, writes RPGS v1 sprites, 640 x 150 RGB565 maps and index.txt into a
NEW output folder (nothing is overwritten unless you point --out at it):

    py slice_rpg_sheets.py --raw D:\\rpg_sprites\\raw --out D:\\rpg_assets_v2
    py slice_rpg_sheets.py --only hero,maps --preview       (PNG previews next to each .bin)
    py slice_rpg_sheets.py --only ui --kit D:/rpg_assets/ui/ui_02_panel_kit.jpg --out D:/rpg_assets_v2
                                                          (PR D UI kit -> <out>/ui/*.bin)

Then copy the output folder's contents to <card>/rpg_assets/. Converted art
stays on your card / PC: never commit sheets or .bin files to the repository.

Why the old exports looked blurry / speckled:
  * sprites were cut from ~750 x 1280 px JPEG cells straight down to 36 x 44
    with NEAREST sampling: every output pixel was one random source pixel,
    JPEG noise included;
  * background removal used a fixed +-30 tolerance on JPEG, leaving dark
    fringes and stray specks from neighbouring cells;
  * map strips (~2600 x 330) were stretched to 640 x 150 (1.6x taller) with
    LANCZOS.
This script instead: removes the background from the sheet's own border
colour, drops specks and neighbour fragments, median-filters the JPEG noise,
area-reduces, sharpens, then snaps every pixel to a small palette (no
dithering) so edges stay hard. Maps keep their aspect (centre crop) and are
area-reduced + sharpened, never stretched.

Output (firmware contract, docs/RPG_V2_ASSET_SPEC.md):
  hero/h_novice.bin, hero/h_<van|str|cip|gho>_<0..3>.bin   40 x 48, facing right
    (hero_strip_<novice|van|str|cip|gho>.png, 8 frames in a row, become 8-frame
    strips 384 x 48: 48 x 48 frames 0 idle, 1-4 walk, 5 wind-up, 6 strike, 7 hurt;
    one shared crop + scale + palette, feet on the bottom row, so nothing jitters)
  mobs/m_001.bin .. m_104.bin      36 x 36 (bosses 56 x 56), feet on the bottom row
  npcs/n_001.bin .. n_056.bin      32 x 48
  items/w_<cls>_001..100.bin, items/c_001..100.bin   24 x 24 (+ loot_manifest.json)
  maps/map_<r>_<n>.bin             640 x 150 raw RGB565 (192,000 bytes)
  maps/hub_city.bin, maps/camp_<n>.bin  from map_hub_city.png / map_camp_<n>.png,
                                   cropped so the walkway lands on the feet line y 112
  index.txt                        mob_<r>_<n> / npc_<role> / hub + camp map renames
"""

from __future__ import annotations

import argparse
import json
import struct
import sys
from collections import defaultdict
from pathlib import Path

try:
    from PIL import Image, ImageDraw, ImageChops, ImageFilter
except ImportError:  # pragma: no cover
    sys.exit("Pillow is required: py -m pip install pillow")

# ---------------------------------------------------------------- formats

MAGIC = b"RPGS"
VERSION = 1
MAP_W, MAP_H = 640, 150
SPRITE_MAX_W, SPRITE_MAX_H = 384, 128

# Firmware caps (rpg_index.h): hero <= 48 x 48, mobs <= 64 x 64, items 24 x 24,
# NPCs <= 32 x 48. The sizes below stay inside them.
HERO_SIZE = (40, 48)
HERO_FRAME = 48          # strip frames are square (the firmware's FramesOf = w / h)
HERO_STRIP_FRAMES = 8
FEET_Y = 112             # rpg kGroundY / art::kFeetY: where feet stand in the 150 px view
MOB_SIZE = (36, 36)
BOSS_SIZE = (56, 56)
NPC_SIZE = (32, 48)
ITEM_SIZE = (24, 24)


def rgb565(r: int, g: int, b: int) -> int:
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


def encode_rpgs(img: Image.Image) -> bytes:
    """RGBA image -> RPGS v1 bytes (alpha >= 128 = opaque)."""
    img = img.convert("RGBA")
    w, h = img.size
    if not (1 <= w <= SPRITE_MAX_W and 1 <= h <= SPRITE_MAX_H):
        raise ValueError(f"sprite {w}x{h} outside 1..{SPRITE_MAX_W} x 1..{SPRITE_MAX_H}")
    raw = img.tobytes()
    out = bytearray(struct.pack("<4sBBHH", MAGIC, VERSION, 0, w, h))
    mask = bytearray((w * h + 7) // 8)
    for i in range(w * h):
        r, g, b, a = raw[4 * i:4 * i + 4]
        if a >= 128:
            out += struct.pack("<H", rgb565(r, g, b))
            mask[i >> 3] |= 0x80 >> (i & 7)
        else:
            out += b"\x00\x00"
    return bytes(out) + bytes(mask)


def encode_map(img: Image.Image) -> bytes:
    img = img.convert("RGB")
    if img.size != (MAP_W, MAP_H):
        raise ValueError(f"map must be {MAP_W}x{MAP_H}, got {img.size}")
    raw = img.tobytes()
    return b"".join(struct.pack("<H", rgb565(*raw[i:i + 3])) for i in range(0, len(raw), 3))


# ---------------------------------------------------------------- sprite cleanup


def border_color(img: Image.Image) -> tuple[int, int, int]:
    """Median colour of the image's 4 px border (the sheet background)."""
    rgb = img.convert("RGB")
    w, h = rgb.size
    samples = []
    for x in range(0, w, max(1, w // 64)):
        for y in (0, 1, 2, 3, h - 4, h - 3, h - 2, h - 1):
            samples.append(rgb.getpixel((x, max(0, min(h - 1, y)))))
    for y in range(0, h, max(1, h // 64)):
        for x in (0, 1, 2, 3, w - 4, w - 3, w - 2, w - 1):
            samples.append(rgb.getpixel((max(0, min(w - 1, x)), y)))
    return tuple(sorted(c[i] for c in samples)[len(samples) // 2] for i in range(3))


def foreground_mask(img: Image.Image, bg: tuple[int, int, int], tol: int) -> Image.Image:
    """L mask: 255 where the pixel differs from bg by more than tol in any channel,
    opened / closed to drop JPEG specks and fill pinholes."""
    rgb = img.convert("RGB")
    diff = ImageChops.difference(rgb, Image.new("RGB", rgb.size, bg))
    r, g, b = diff.split()
    m = ImageChops.lighter(ImageChops.lighter(r, g), b).point(lambda v: 255 if v > tol else 0)
    m = m.filter(ImageFilter.MinFilter(3)).filter(ImageFilter.MaxFilter(3))  # open: specks
    m = m.filter(ImageFilter.MaxFilter(3)).filter(ImageFilter.MinFilter(3))  # close: pinholes
    return m


def border_noise(img: Image.Image, bg: tuple[int, int, int]) -> int:
    """95th percentile of the border pixels' largest channel distance from bg:
    how much the sheet background itself varies (PNG gradient / JPEG noise)."""
    rgb = img.convert("RGB")
    w, h = rgb.size
    d = []
    for x in range(0, w, max(1, w // 96)):
        for y in (0, 1, 2, h - 3, h - 2, h - 1):
            c = rgb.getpixel((x, max(0, min(h - 1, y))))
            d.append(max(abs(c[i] - bg[i]) for i in range(3)))
    for y in range(0, h, max(1, h // 96)):
        for x in (0, 1, 2, w - 3, w - 2, w - 1):
            c = rgb.getpixel((max(0, min(w - 1, x)), y))
            d.append(max(abs(c[i] - bg[i]) for i in range(3)))
    d.sort()
    return d[(len(d) * 95) // 100]


def hero_tol(img: Image.Image, bg: tuple[int, int, int], tol: int) -> int:
    """D.2: the hero key's tolerance = the background's own noise + 6, never
    above --tol. The dark slate hero sheets put hair, trousers and boots 12-30
    levels from the background, so the global --tol 26 keyed them out; they
    reach the cell edge, so solid_subject couldn't fill them (see-through hero)."""
    return max(6, min(tol, border_noise(img, bg) + 6))


def hero_mask(img: Image.Image, bg: tuple[int, int, int], tol: int) -> Image.Image:
    """D.2: foreground mask for hero art: a tight background key (hero_tol); in
    the bottom 14 % of the figure, the sheet's drop shadow (a darker shade of
    the background, 30-100 % of its brightness) is background too. Only the
    feet band: dark armour / trousers higher up sit on the same colour line.
    Opened / closed like foreground_mask."""
    rgb = img.convert("RGB")
    w, h = rgb.size
    t = hero_tol(rgb, bg, tol)
    st = max(4, t // 2 + 1)
    bb = bg[0] * bg[0] + bg[1] * bg[1] + bg[2] * bg[2] or 1
    raw = rgb.tobytes()
    data = list(zip(raw[0::3], raw[1::3], raw[2::3]))
    fg = bytearray(255 if max(abs(r - bg[0]), abs(g - bg[1]), abs(b - bg[2])) > t else 0 for r, g, b in data)
    box = Image.frombytes("L", (w, h), bytes(fg)).getbbox()
    if box is not None:
        band = box[3] - max(1, ((box[3] - box[1]) * 14) // 100)
        for y in range(max(0, band), box[3]):
            row = y * w
            for x in range(w):
                i = row + x
                if not fg[i]:
                    continue
                r, g, b = data[i]
                k = (r * bg[0] + g * bg[1] + b * bg[2]) / bb
                if 0.3 <= k <= 1.0 and max(abs(r - k * bg[0]), abs(g - k * bg[1]), abs(b - k * bg[2])) <= st:
                    fg[i] = 0   # drop shadow
    m = Image.frombytes("L", (w, h), bytes(fg))
    m = m.filter(ImageFilter.MinFilter(3)).filter(ImageFilter.MaxFilter(3))
    m = m.filter(ImageFilter.MaxFilter(3)).filter(ImageFilter.MinFilter(3))
    return m


def solid_subject(mask: Image.Image) -> Image.Image:
    """PR D.1: only the EXTERIOR background is transparent. foreground_mask keys
    every pixel near the sheet colour, so dark clothing / shading inside the
    outline (navy coats on a navy sheet) punched see-through holes into the body
    (the washed-out hero). Every transparent area that doesn't reach the cell
    border is filled back in: a big dark coat is exactly such an area, so there
    is no size limit (a true enclosed gap shows the sheet colour instead)."""
    if mask.getbbox() is None:
        return mask
    w, h = mask.size
    work = mask.point(lambda v: 0 if v else 255)  # 255 = transparent
    for x in range(w):
        for y in (0, h - 1):
            if work.getpixel((x, y)) == 255:
                ImageDraw.floodfill(work, (x, y), 128, thresh=0)
    for y in range(h):
        for x in (0, w - 1):
            if work.getpixel((x, y)) == 255:
                ImageDraw.floodfill(work, (x, y), 128, thresh=0)
    # work: 128 exterior, 255 enclosed, 0 subject -> opaque unless exterior
    return work.point(lambda v: 0 if v == 128 else 255)


def components(mask: Image.Image, step: int) -> list[tuple[int, tuple[int, int, int, int]]]:
    """Connected components of a mask sampled every `step` px: (area, bbox in full px)."""
    w, h = mask.size
    gw, gh = (w + step - 1) // step, (h + step - 1) // step
    small = mask.resize((gw, gh), Image.Resampling.BOX).point(lambda v: 255 if v >= 64 else 0)
    px = small.load()
    seen = bytearray(gw * gh)
    out = []
    for sy in range(gh):
        for sx in range(gw):
            if px[sx, sy] == 0 or seen[sy * gw + sx]:
                continue
            stack = [(sx, sy)]
            seen[sy * gw + sx] = 1
            area, x0, y0, x1, y1 = 0, sx, sy, sx, sy
            while stack:
                x, y = stack.pop()
                area += 1
                x0, y0, x1, y1 = min(x0, x), min(y0, y), max(x1, x), max(y1, y)
                for nx, ny in ((x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1), (x + 1, y + 1), (x - 1, y - 1),
                               (x + 1, y - 1), (x - 1, y + 1)):
                    if 0 <= nx < gw and 0 <= ny < gh and px[nx, ny] and not seen[ny * gw + nx]:
                        seen[ny * gw + nx] = 1
                        stack.append((nx, ny))
            out.append((area, (x0 * step, y0 * step, min(w, (x1 + 1) * step), min(h, (y1 + 1) * step))))
    return out


def keep_main_subject(mask: Image.Image) -> Image.Image:
    """Drop specks and fragments of neighbouring cells: keep components that are
    >= 4 % of the largest one and don't just graze the cell edge."""
    w, h = mask.size
    step = max(1, min(w, h) // 160)
    comps = components(mask, step)
    if not comps:
        return mask
    biggest = max(a for a, _ in comps)
    keep = Image.new("L", mask.size, 0)
    for area, (x0, y0, x1, y1) in comps:
        edge = x0 <= step or y0 <= step or x1 >= w - step or y1 >= h - step
        if area >= biggest * 0.04 and not (edge and area < biggest * 0.25):
            keep.paste(255, (x0, y0, x1, y1))
    return ImageChops.multiply(mask, keep)


def crisp_fit(img: Image.Image, mask: Image.Image, box: tuple[int, int], colors: int = 40,
              anchor: str = "bottom", alpha_cut: int = 110, solid: bool = False) -> Image.Image:
    """Crop to the mask, fit inside box (aspect kept), crisp pixel-art reduce:
    median 3 (JPEG noise) -> area reduce -> unsharp -> palette snap (no dither).
    anchor 'bottom' puts the feet on the last row (heroes, mobs, NPCs)."""
    bbox = mask.getbbox()
    if bbox is None:
        return Image.new("RGBA", box, (0, 0, 0, 0))
    rgb = img.convert("RGB").crop(bbox).filter(ImageFilter.MedianFilter(3))
    m = mask.crop(bbox)
    tw, th = box
    scale = min(tw / rgb.width, th / rgb.height)
    nw, nh = max(1, round(rgb.width * scale)), max(1, round(rgb.height * scale))
    # Bleed the subject's colours into the background before reducing so edge
    # pixels don't average with the sheet background (dark halos).
    bled = rgb.copy()
    halo = m.filter(ImageFilter.MaxFilter(5))
    bled.paste(rgb.filter(ImageFilter.MaxFilter(5)), (0, 0), ImageChops.subtract(halo, m))
    small = bled.resize((nw, nh), Image.Resampling.BOX)
    small = small.filter(ImageFilter.UnsharpMask(radius=1, percent=90, threshold=1))
    alpha = m.resize((nw, nh), Image.Resampling.BOX).point(lambda v: 255 if v >= alpha_cut else 0)
    if solid:  # PR D.1: gaps the reduce closed up are filled too (no enclosed holes)
        alpha = solid_subject(alpha)
    if colors > 0:
        pal = small.quantize(colors=colors, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
        small = pal.convert("RGB")
    out = Image.new("RGBA", box, (0, 0, 0, 0))
    x = (tw - nw) // 2
    y = th - nh if anchor == "bottom" else (th - nh) // 2
    sprite = small.convert("RGBA")
    sprite.putalpha(alpha)
    out.paste(sprite, (x, y), sprite)
    return out


def slice_cell(cell: Image.Image, box: tuple[int, int], tol: int, colors: int, anchor: str,
               solid: bool = False) -> Image.Image:
    bg = border_color(cell)
    if solid:  # heroes: tight key (D.2) + every pixel inside the outline kept (D.1)
        mask = solid_subject(keep_main_subject(hero_mask(cell, bg, tol)))
    else:
        mask = keep_main_subject(foreground_mask(cell, bg, tol))
    return crisp_fit(cell, mask, box, colors, anchor, solid=solid)


def grid_cells(sheet: Image.Image, cols: int, rows: int, inset: float = 0.0):
    cw, ch = sheet.width / cols, sheet.height / rows
    for r in range(rows):
        for c in range(cols):
            ix, iy = cw * inset, ch * inset
            yield r, c, sheet.crop((int(c * cw + ix), int(r * ch + iy), int((c + 1) * cw - ix),
                                    int((r + 1) * ch - iy)))


def slice_strip(sheet: Image.Image, frames: int, tol: int, colors: int = 48,
                content: tuple[int, int] = HERO_SIZE, frame: int = HERO_FRAME) -> Image.Image:
    """A horizontal N-frame animation strip -> RGBA (frame * N) x frame.
    Every frame uses the SAME crop box (the union of all subjects), scale and
    palette, and the lowest foot of any frame sits on the bottom row, so the
    body doesn't jitter or change size between frames; content fits
    `content` (40 x 48) centred in each square frame."""
    cw = sheet.width / frames
    cells = [sheet.crop((round(i * cw), 0, round((i + 1) * cw), sheet.height)) for i in range(frames)]
    masks = [solid_subject(keep_main_subject(hero_mask(c, border_color(c), tol))) for c in cells]
    boxes = [m.getbbox() for m in masks if m.getbbox() is not None]
    out = Image.new("RGBA", (frame * frames, frame), (0, 0, 0, 0))
    if not boxes:
        return out
    u = (min(b[0] for b in boxes), min(b[1] for b in boxes), max(b[2] for b in boxes), max(b[3] for b in boxes))
    uw, uh = u[2] - u[0], u[3] - u[1]
    scale = min(content[0] / uw, content[1] / uh)
    nw, nh = max(1, round(uw * scale)), max(1, round(uh * scale))
    rgb_row = Image.new("RGB", (nw * frames, nh))
    alpha_row = Image.new("L", (nw * frames, nh), 0)
    for i, (cell, m) in enumerate(zip(cells, masks)):
        rgb = cell.convert("RGB").crop(u).filter(ImageFilter.MedianFilter(3))
        mm = m.crop(u)
        bled = rgb.copy()
        halo = mm.filter(ImageFilter.MaxFilter(5))
        bled.paste(rgb.filter(ImageFilter.MaxFilter(5)), (0, 0), ImageChops.subtract(halo, mm))
        small = bled.resize((nw, nh), Image.Resampling.BOX).filter(
            ImageFilter.UnsharpMask(radius=1, percent=90, threshold=1))
        rgb_row.paste(small, (i * nw, 0))
        # PR D.1: fill again after the reduce: thin gaps that were open at full
        # size (arm / torso) close up at 48 px and would be enclosed holes.
        alpha_row.paste(solid_subject(mm.resize((nw, nh), Image.Resampling.BOX).point(lambda v: 255 if v >= 110 else 0)),
                        (i * nw, 0))
    if colors > 0:  # one palette for the whole strip: frames never change colour
        rgb_row = rgb_row.quantize(colors=colors, method=Image.Quantize.MEDIANCUT,
                                   dither=Image.Dither.NONE).convert("RGB")
    row = rgb_row.convert("RGBA")
    row.putalpha(alpha_row)
    x0, y0 = (frame - nw) // 2, frame - nh
    for i in range(frames):
        f = row.crop((i * nw, 0, (i + 1) * nw, nh))
        out.paste(f, (i * frame + x0, y0), f)
    return out


# ---------------------------------------------------------------- maps


def find_strips(sheet: Image.Image, expected: int) -> list[tuple[int, int]]:
    """Rows of the framed panorama strips (bright bands between dark gaps)."""
    g = sheet.convert("L")
    w, h = g.size
    means = [sum(g.getpixel((x, y)) for x in range(w // 8, w - w // 8, 8)) / len(range(w // 8, w - w // 8, 8))
             for y in range(h)]
    lo = sorted(means)[h // 10]
    thresh = lo + (max(means) - lo) * 0.25
    bands, start = [], None
    for y, v in enumerate(means + [0]):
        if v > thresh and start is None:
            start = y
        elif v <= thresh and start is not None:
            if y - start > h / (expected * 3):
                bands.append((start, y))
            start = None
    if len(bands) != expected:
        step = h / expected
        bands = [(int(i * step), int((i + 1) * step)) for i in range(expected)]
    return bands


def fit_map(strip: Image.Image, mode: str = "crop", focus: float = 0.5) -> Image.Image:
    """Strip -> 640 x 150 without distortion. 'crop': the widest 640:150 window
    (horizontal position `focus` 0..1); 'stretch': the old behaviour."""
    rgb = strip.convert("RGB")
    if mode == "stretch":
        out = rgb.resize((MAP_W, MAP_H), Image.Resampling.LANCZOS)
    else:
        want_w = round(rgb.height * MAP_W / MAP_H)
        if want_w <= rgb.width:
            x0 = round((rgb.width - want_w) * min(1.0, max(0.0, focus)))
            rgb = rgb.crop((x0, 0, x0 + want_w, rgb.height))
        else:  # taller than 640:150: crop height, keep the bottom (the ground)
            want_h = round(rgb.width * MAP_H / MAP_W)
            rgb = rgb.crop((0, rgb.height - want_h, rgb.width, rgb.height))
        out = rgb.filter(ImageFilter.MedianFilter(3)).resize((MAP_W, MAP_H), Image.Resampling.BOX)
    return out.filter(ImageFilter.UnsharpMask(radius=1, percent=70, threshold=2))


def fit_ground(img: Image.Image, ground: float, feet_y: int = FEET_Y) -> Image.Image:
    """A safe-zone panorama -> 640 x 150 with the walkway (source row
    `ground` x height) on the view's feet line, no stretching: the largest
    640:150 window that puts that row at feet_y, centred horizontally."""
    rgb = img.convert("RGB")
    W, H = rgb.size
    k = feet_y / MAP_H
    g = ground * H
    h = min(g / k, (H - g) / (1 - k), W * MAP_H / MAP_W)
    t = g - k * h
    w = h * MAP_W / MAP_H
    x0 = (W - w) / 2
    box = (round(x0), round(t), round(x0 + w), round(t + h))
    out = rgb.crop(box).filter(ImageFilter.MedianFilter(3)).resize((MAP_W, MAP_H), Image.Resampling.BOX)
    return out.filter(ImageFilter.UnsharpMask(radius=1, percent=70, threshold=2))


# ---------------------------------------------------------------- sheet tables

# (file, cols, rows, first number, boss numbers)
MOB_SHEETS = [
    ("mobs_01_starter.jpg", 5, 4, 1, ()),
    ("mobs_02_forest.jpg", 5, 4, 21, ()),
    ("mobs_03_desert.jpg", 5, 4, 41, ()),
    ("mobs_04_glacier.jpg", 5, 4, 61, ()),
    ("mobs_05_lab_boss.jpg", 6, 4, 81, (99, 100, 101, 102, 103, 104)),
]
NPC_SHEETS = [
    ("npcs_01_hub.jpg", 5, 4, 1),
    ("npcs_02_village.jpg", 6, 3, 21),
    ("npcs_03_frontier.jpg", 6, 3, 39),
]
# Mobs drawn facing LEFT in the sheets: mirrored on export so every mob the
# firmware uses faces right (its default; index.txt can still tag others).
MOBS_FACING_LEFT = {5, 13, 23, 24, 46, 64, 92, 96}

# The 18 mob slots (rpg_data.h kMobTable, region x 3) -> sheet numbers.
MOB_SLOTS = {
    "mob_1_1": 13,   # Alley Rat-Bot      <- rat
    "mob_1_2": 5,    # Pigeon Drone       <- pigeon
    "mob_1_3": 3,    # Scrap Crawler      <- gear robot
    "mob_2_1": 27,   # Moss Sprite        <- leaf fox
    "mob_2_2": 24,   # Bark Beetle        <- beetle
    "mob_2_3": 23,   # Vine Stalker       <- vine serpent
    "mob_3_1": 46,   # Dust Scorpion      <- scorpion
    "mob_3_2": 49,   # Rust Golem         <- rust golem
    "mob_3_3": 45,   # Sand Wisp          <- dust devil
    "mob_4_1": 64,   # Frost Drone        <- ice drone
    "mob_4_2": 73,   # Ice Shell          <- ice crab
    "mob_4_3": 79,   # Cryo Specter       <- frost specter
    "mob_5_1": 81,   # Sludge Crawler     <- toxic slime
    "mob_5_2": 92,   # Lab Sentinel       <- combat android
    "mob_5_3": 96,   # Void Spark         <- void mantis
    "mob_6_1": 103,  # Sky Sentinel       <- seraph (boss art)
    "mob_6_2": 102,  # Clockwork Knight   <- golden knight (boss art)
    "mob_6_3": 72,   # Star Wisp          <- crystal wisp
}
# NPC roles (rpg_data.h kNpcRoleTable keys) -> sheet numbers. n_033 (the
# innkeeper with a tankard) is never used: no alcohol in the game.
NPC_SLOTS = {
    "npc_merchant": 1, "npc_blacksmith": 2, "npc_alchemist": 4, "npc_trainer": 15, "npc_elder": 56,
    "npc_storage": 8, "npc_guard": 18, "npc_gatekeeper": 9, "npc_medic": 51, "npc_merchant_r": 36,
}
NPC_EXCLUDED = {33}
# Safe zones have no sheet of their own yet: they reuse a hunting map.
MAP_ALIASES = {"hub_city": "map_1_1", "camp_1": "map_1_1", "camp_2": "map_2_1", "camp_3": "map_3_1",
               "camp_4": "map_4_1", "camp_5": "map_5_1", "camp_6": "map_6_1"}

HERO_SHEETS = [
    ("hero_van_tiers.jpg", "van"), ("hero_str_tiers.jpg", "str"),
    ("hero_cip_tiers.jpg", "cip"), ("hero_gho_tiers.jpg", "gho"),
]
NOVICE_FROM = "h_van_0"   # h_novice.bin = the Vanguard sheet's first (plain) figure
# 8-frame weaponless strips (facing right); each replaces the single-frame
# sprite of the same name. Tiers 1-3 keep the tier sheets' figures.
HERO_STRIPS = [
    ("hero_strip_novice.png", "h_novice"), ("hero_strip_van.png", "h_van_0"), ("hero_strip_str.png", "h_str_0"),
    ("hero_strip_cip.png", "h_cip_0"), ("hero_strip_gho.png", "h_gho_0"),
]
# Dedicated safe-zone panoramas: (file, zone id, walkway row as a fraction of
# the source height, measured on the art: the middle of the walkable band).
SAFE_MAPS = [
    ("map_hub_city.png", "hub_city", 0.84), ("map_camp_1.png", "camp_1", 0.85),
    ("map_camp_2.png", "camp_2", 0.86), ("map_camp_3.png", "camp_3", 0.84), ("map_camp_4.png", "camp_4", 0.85),
]

MAP_SHEETS = [
    ("maps_01_starter.jpg", ["map_1_1", "map_1_2", "map_1_3", "map_1_4"]),
    ("maps_02_forest.jpg", ["map_2_1", "map_2_2", "map_2_3", "map_2_4"]),
    ("maps_03_desert.jpg", ["map_3_1", "map_3_2", "map_3_3", "map_3_4"]),
    ("maps_04_glacier.jpg", ["map_4_1", "map_4_2", "map_4_3", "map_4_4"]),
    ("maps_05_sewers.jpg", ["map_5_1", "map_5_2", "map_5_3", "map_5_4"]),
    ("maps_06_sky.jpg", ["map_6_1", "map_6_2", "map_6_3"]),
]

TIER_ORDER = {"common": 0, "uncommon": 1, "rare": 2, "epic": 3, "legendary": 4, "mythic": 5}
RARITY_RANGES = [(1, 30, "common"), (31, 55, "uncommon"), (56, 75, "rare"), (76, 88, "epic"),
                 (89, 96, "legendary"), (97, 100, "mythic")]   # rpg_loot_types.h bands
ITEM_SHEETS = []
for _cls in ("van", "str", "cip", "gho"):
    ITEM_SHEETS += [
        (f"weapons_{_cls}_01.jpg", 6, 5, f"w_{_cls}_", ["common", "common", "uncommon", "uncommon", "rare"]),
        (f"weapons_{_cls}_02.jpg", 6, 5, f"w_{_cls}_", ["epic", "epic", "legendary", "legendary", "mythic"]),
        (f"weapons_{_cls}_03.jpg", 5, 4, f"w_{_cls}_", ["uncommon", "uncommon", "rare", "rare"]),
        (f"weapons_{_cls}_04.jpg", 5, 4, f"w_{_cls}_", ["epic", "epic", "legendary", "mythic"]),
    ]
ITEM_SHEETS += [
    ("items_con_01.jpg", 6, 5, "c_", ["common", "common", "uncommon", "uncommon", "rare"]),
    ("items_con_02.jpg", 6, 5, "c_", ["common", "uncommon", "rare", "epic", "epic"]),
    ("items_con_03.jpg", 5, 4, "c_", ["common", "uncommon", "uncommon", "rare"]),
    ("items_con_04.jpg", 5, 4, "c_", ["uncommon", "rare", "epic", "legendary"]),
]


# ---------------------------------------------------------------- PR D UI kit
# The user's own 1248 x 832 panel-kit sheet (dark navy background). Each entry:
# (file, source box (x0, y0, x1, y1), output w x h, mode). "element" keys the
# navy background by flood fill from the crop border (dark pixels enclosed by
# the art stay opaque); "icon" takes the centre of a round button (62 %) and
# keys its face colour the same way, leaving the glyph. Names and sizes match
# rpg_ui_kit.h kEntries (a host test checks), all inside RPGS v1's 384 x 128.
UI_KIT_SHEET = "ui_02_panel_kit.jpg"
UI_KIT = [
    ("ui/win_frame.bin", (50, 48, 532, 336), (160, 96), "element"),
    ("ui/grid_panel.bin", (568, 62, 912, 334), (86, 68), "element"),
    ("ui/steel_panel.bin", (950, 62, 1198, 290), (62, 57), "element"),
    ("ui/mk_avail.bin", (976, 332, 1020, 422), (12, 20), "element"),
    ("ui/mk_ready.bin", (1042, 330, 1106, 422), (14, 20), "element"),
    ("ui/ic_star.bin", (1124, 342, 1198, 414), (16, 16), "element"),
    ("ui/ic_coin.bin", (1046, 446, 1102, 506), (16, 16), "element"),
    ("ui/ic_pouch.bin", (1128, 438, 1192, 512), (16, 16), "element"),
    ("ui/fr_lock.bin", (52, 378, 190, 516), (34, 34), "element"),
    ("ui/fr_circuit.bin", (210, 370, 366, 524), (34, 34), "element"),
    ("ui/fr_gold.bin", (380, 370, 536, 524), (34, 34), "element"),
    ("ui/pf_anvil.bin", (570, 378, 706, 514), (34, 34), "element"),
    ("ui/pf_cauldron.bin", (722, 378, 858, 516), (34, 34), "element"),
    ("ui/pf_sprout.bin", (872, 378, 936, 442), (16, 16), "element"),
    ("ui/pf_dock.bin", (872, 450, 936, 514), (16, 16), "element"),
    ("ui/bar_hp.bin", (50, 554, 418, 632), (92, 20), "element"),
    ("ui/bar_mp.bin", (52, 646, 416, 712), (92, 20), "element"),
    ("ui/bar_xp.bin", (50, 730, 418, 784), (92, 20), "element"),
    ("ui/banner.bin", (444, 568, 676, 640), (58, 18), "element"),
    ("ui/btn_sword.bin", (708, 552, 812, 660), (24, 24), "icon"),
    ("ui/btn_jump.bin", (834, 552, 942, 660), (24, 24), "icon"),
    ("ui/btn_evade.bin", (962, 552, 1068, 660), (24, 24), "icon"),
    ("ui/btn_shield.bin", (1088, 552, 1196, 660), (24, 24), "icon"),
    ("ui/btn_bag.bin", (580, 680, 686, 788), (24, 24), "icon"),
    ("ui/btn_scroll.bin", (708, 680, 814, 788), (24, 24), "icon"),
    ("ui/btn_heart.bin", (834, 680, 942, 788), (24, 24), "icon"),
    ("ui/btn_potion.bin", (962, 680, 1070, 788), (24, 24), "icon"),
    ("ui/btn_gears.bin", (1088, 680, 1196, 788), (24, 24), "icon"),
]


def edge_keyed_mask(crop: Image.Image, tol: int, erode: bool = True) -> Image.Image:
    """L mask of a UI element: 0 = the background connected to the crop border
    (flood fill from every border pixel within `tol` of the border colour), 255
    = the art, including dark areas the art encloses (no see-through holes).
    The sheet's navy is flat, so a tight `tol` keeps dark stone / slate art
    that touches it opaque; `erode` drops the 1 px JPEG halo (icons)."""
    rgb = crop.convert("RGB").filter(ImageFilter.MedianFilter(3))  # JPEG blocks
    bg = border_color(rgb)
    diff = ImageChops.difference(rgb, Image.new("RGB", rgb.size, bg))
    r, g, b = diff.split()
    fg = ImageChops.lighter(ImageChops.lighter(r, g), b).point(lambda v: 255 if v > tol else 0)
    w, h = fg.size
    work = fg.copy()
    for x in range(w):
        for y in (0, h - 1):
            if work.getpixel((x, y)) == 0:
                ImageDraw.floodfill(work, (x, y), 128, thresh=0)
    for y in range(h):
        for x in (0, w - 1):
            if work.getpixel((x, y)) == 0:
                ImageDraw.floodfill(work, (x, y), 128, thresh=0)
    mask = work.point(lambda v: 0 if v == 128 else 255)
    return mask.filter(ImageFilter.MinFilter(3)) if erode else mask


def despeckle(spr: Image.Image, min_neighbours: int = 2) -> Image.Image:
    """Clear opaque pixels with fewer than `min_neighbours` opaque 8-neighbours
    (JPEG specks left around a glyph after keying)."""
    a = spr.getchannel("A").load()
    w, h = spr.size
    drop = []
    for y in range(h):
        for x in range(w):
            if a[x, y] == 0:
                continue
            n = sum(1 for dx in (-1, 0, 1) for dy in (-1, 0, 1)
                    if (dx or dy) and 0 <= x + dx < w and 0 <= y + dy < h and a[x + dx, y + dy] > 0)
            if n < min_neighbours:
                drop.append((x, y))
    for x, y in drop:
        spr.putpixel((x, y), (0, 0, 0, 0))
    return spr


def slice_ui(sheet: Image.Image, box: tuple[int, int, int, int], size: tuple[int, int], mode: str,
             tol: int) -> Image.Image:
    x0, y0, x1, y1 = box
    if mode == "icon":  # the glyph inside a round button: its centre, face keyed
        cx, cy, r = (x0 + x1) // 2, (y0 + y1) // 2, int(min(x1 - x0, y1 - y0) * 0.31)
        x0, y0, x1, y1 = cx - r, cy - r, cx + r, cy + r
        crop = sheet.crop((x0, y0, x1, y1))
        mask = edge_keyed_mask(crop, tol, erode=True)
        return despeckle(crisp_fit(crop, mask, size, colors=32, anchor="centre"))
    # Frames, panels, bars, markers: tight key on the flat navy, keep thin trim.
    crop = sheet.crop((max(0, x0 - 2), max(0, y0 - 2), min(sheet.width, x1 + 2), min(sheet.height, y1 + 2)))
    mask = edge_keyed_mask(crop, min(tol, 16), erode=False)
    return crisp_fit(crop, mask, size, colors=48, anchor="centre", alpha_cut=72)


def rarity_for(n: int) -> str:
    for lo, hi, name in RARITY_RANGES:
        if lo <= n <= hi:
            return name
    raise ValueError(n)


def index_txt(own_maps: set[str] | None = None) -> str:
    """own_maps: safe zones that got a map file of their own (no rename)."""
    own_maps = own_maps or set()
    lines = ["# [ RPG ] v2 renames (written by slice_rpg_sheets.py).",
             "# <canonical name>=<path under rpg_assets> [left|right]",
             "# Mobs: rpg_data.h kMobTable region x 3. Edit the numbers to swap art."]
    lines += [f"{k}=mobs/m_{v:03d}.bin" for k, v in MOB_SLOTS.items()]
    lines += ["# NPC roles (kNpcRoleTable keys)."]
    lines += [f"{k}=npcs/n_{v:03d}.bin" for k, v in NPC_SLOTS.items()]
    lines += ["# Safe zones without art of their own reuse a hunting map."]
    lines += [f"{k}=maps/{v}.bin" for k, v in MAP_ALIASES.items() if k not in own_maps]
    if own_maps:
        lines += ["# Safe zones with their own panorama load maps/<zone>.bin directly."]
        lines += [f"{k}=maps/{k}.bin" for k in sorted(own_maps)]
    return "\n".join(lines) + "\n"


# ---------------------------------------------------------------- exporters


class Exporter:
    def __init__(self, raw: Path, out: Path, preview: bool, tol: int, report):
        self.raw, self.out, self.preview, self.tol, self.report = raw, out, preview, tol, report
        # Safe zones with a panorama of their own (present in --raw), known even
        # when maps aren't re-exported this run.
        self.own_maps = {zone for f, zone, _ in SAFE_MAPS if (raw / f).is_file()}

    def sheet(self, name: str) -> Image.Image | None:
        p = self.raw / name
        if not p.is_file():
            self.report(f"[SKIP] {name}: not in {self.raw}")
            return None
        return Image.open(p).convert("RGB")

    def save(self, rel: str, img: Image.Image, data: bytes) -> None:
        dst = self.out / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(data)
        if self.preview:
            big = img.resize((img.width * 4, img.height * 4), Image.Resampling.NEAREST) if img.height <= 64 else img
            big.save(dst.with_name(dst.stem + "_preview.png"))

    def heroes(self) -> int:
        n = 0
        for fname, cls in HERO_SHEETS:
            sheet = self.sheet(fname)
            if sheet is None:
                continue
            for i, (_, _, cell) in enumerate(grid_cells(sheet, 4, 1)):
                spr = slice_cell(cell, HERO_SIZE, self.tol, 40, "bottom", solid=True)
                data = encode_rpgs(spr)
                self.save(f"hero/h_{cls}_{i}.bin", spr, data)
                if f"h_{cls}_{i}" == NOVICE_FROM:
                    self.save("hero/h_novice.bin", spr, data)
                    n += 1
                n += 1
        self.report(f"[OK] hero: {n} sprites {HERO_SIZE[0]}x{HERO_SIZE[1]}, 1 frame each (facing right)")
        strips = 0
        for fname, name in HERO_STRIPS:
            p = self.raw / fname
            if not p.is_file():
                continue
            spr = slice_strip(Image.open(p).convert("RGB"), HERO_STRIP_FRAMES, self.tol)
            self.save(f"hero/{name}.bin", spr, encode_rpgs(spr))
            strips += 1
        if strips:
            self.report(f"[OK] hero strips: {strips} x {HERO_STRIP_FRAMES} frames of {HERO_FRAME}x{HERO_FRAME} "
                        f"(0 idle, 1-4 walk, 5 wind-up, 6 strike, 7 hurt)")
        return n + strips

    def mobs(self) -> int:
        n = 0
        for fname, cols, rows, first, bosses in MOB_SHEETS:
            sheet = self.sheet(fname)
            if sheet is None:
                continue
            for k, (_, _, cell) in enumerate(grid_cells(sheet, cols, rows)):
                num = first + k
                box = BOSS_SIZE if num in bosses else MOB_SIZE
                spr = slice_cell(cell, box, self.tol, 32, "bottom")
                if num in MOBS_FACING_LEFT:
                    spr = spr.transpose(Image.Transpose.FLIP_LEFT_RIGHT)
                self.save(f"mobs/m_{num:03d}.bin", spr, encode_rpgs(spr))
                n += 1
        self.report(f"[OK] mobs: {n} sprites ({MOB_SIZE[0]} px, bosses {BOSS_SIZE[0]} px)")
        return n

    def npcs(self) -> int:
        n = 0
        for fname, cols, rows, first in NPC_SHEETS:
            sheet = self.sheet(fname)
            if sheet is None:
                continue
            for k, (_, _, cell) in enumerate(grid_cells(sheet, cols, rows)):
                spr = slice_cell(cell, NPC_SIZE, self.tol, 32, "bottom")
                self.save(f"npcs/n_{first + k:03d}.bin", spr, encode_rpgs(spr))
                n += 1
        self.report(f"[OK] npcs: {n} sprites {NPC_SIZE[0]}x{NPC_SIZE[1]}")
        return n

    def items(self) -> int:
        buckets = defaultdict(list)
        for fname, cols, rows, prefix, tiers in ITEM_SHEETS:
            sheet = self.sheet(fname)
            if sheet is None:
                continue
            for r, c, cell in grid_cells(sheet, cols, rows):
                tier = tiers[r] if r < len(tiers) else "common"
                spr = slice_cell(cell, ITEM_SIZE, self.tol, 24, "centre")
                buckets[prefix].append((TIER_ORDER[tier], fname, r, c, spr))
        manifest, n = [], 0
        for prefix, entries in buckets.items():
            entries.sort(key=lambda e: e[:4])
            if len(entries) != 100:
                self.report(f"[WARN] {prefix}*: {len(entries)} sprites (the firmware expects 100)")
            for num, (_, fname, r, c, spr) in enumerate(entries[:100], start=1):
                name = f"{prefix}{num:03d}"
                self.save(f"items/{name}.bin", spr, encode_rpgs(spr))
                manifest.append({"id": name, "file": f"items/{name}.bin", "rarity": rarity_for(num),
                                 "source": f"{fname} r{r}c{c}"})
                n += 1
        if manifest:
            p = self.out / "items" / "loot_manifest.json"
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(json.dumps(manifest, indent=1), encoding="utf-8")
        self.report(f"[OK] items: {n} icons 24x24")
        return n

    def maps(self, mode: str) -> int:
        n = 0
        for fname, ids in MAP_SHEETS:
            sheet = self.sheet(fname)
            if sheet is None:
                continue
            for mid, (y0, y1) in zip(ids, find_strips(sheet, len(ids))):
                # Trim the strip's rounded frame (a few px inside the band).
                pad = max(4, (y1 - y0) // 40)
                strip = sheet.crop((pad * 2, y0 + pad, sheet.width - pad * 2, y1 - pad))
                img = fit_map(strip, mode)
                self.save(f"maps/{mid}.bin", img, encode_map(img))
                n += 1
        for fname, zone, ground in SAFE_MAPS:
            p = self.raw / fname
            if not p.is_file():
                continue
            img = fit_ground(Image.open(p), ground)
            self.save(f"maps/{zone}.bin", img, encode_map(img))
            self.own_maps.add(zone)
            n += 1
        self.report(f"[OK] maps: {n} x 640x150 RGB565 ({mode}); safe zones of their own: "
                    f"{', '.join(sorted(self.own_maps)) or 'none'} (feet line y {FEET_Y})")
        return n

    def ui_kit(self, kit: Path) -> int:
        """PR D: the panel-kit sheet -> ui/*.bin (rpg_ui_kit.h names and caps)."""
        if not kit.is_file():
            self.report(f"[SKIP] ui: no kit sheet at {kit}")
            return 0
        sheet = Image.open(kit).convert("RGB")
        if sheet.size != (1248, 832):
            self.report(f"[WARN] ui: {kit.name} is {sheet.size[0]}x{sheet.size[1]}, the boxes are for 1248x832")
        n = 0
        for rel, box, size, mode in UI_KIT:
            spr = slice_ui(sheet, box, size, mode, max(self.tol, 30))
            self.save(rel, spr, encode_rpgs(spr))
            n += 1
        self.report(f"[OK] ui: {n} kit pieces (window 9-slice, quest markers, skill frames, button icons)")
        return n

    def index(self) -> None:
        self.out.mkdir(parents=True, exist_ok=True)
        (self.out / "index.txt").write_text(index_txt(self.own_maps), encoding="utf-8")
        self.report("[OK] index.txt: mob / npc / safe-zone map renames")


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--raw", default=r"D:\rpg_sprites\raw", help="folder with the raw sheets")
    ap.add_argument("--out", default=r"D:\rpg_assets_v2", help="output folder (copy its contents to <card>/rpg_assets)")
    ap.add_argument("--only", default="hero,mobs,npcs,items,maps,index",
                    help="comma list of hero,mobs,npcs,items,maps,index,ui (ui: PR D kit, not in the default)")
    ap.add_argument("--kit", default=None,
                    help=f"the UI kit sheet (default: <raw>/{UI_KIT_SHEET}, else <out>/ui/{UI_KIT_SHEET})")
    ap.add_argument("--preview", action="store_true", help="also write <name>_preview.png (4x for sprites)")
    ap.add_argument("--tol", type=int, default=26, help="background colour tolerance (default 26)")
    ap.add_argument("--map-fit", choices=("crop", "stretch"), default="crop")
    a = ap.parse_args(argv)
    ex = Exporter(Path(a.raw), Path(a.out), a.preview, a.tol, print)
    want = {s.strip() for s in a.only.split(",") if s.strip()}
    if "hero" in want:
        ex.heroes()
    if "mobs" in want:
        ex.mobs()
    if "npcs" in want:
        ex.npcs()
    if "items" in want:
        ex.items()
    if "maps" in want:
        ex.maps(a.map_fit)
    if "index" in want:
        ex.index()
    if "ui" in want:
        kit = Path(a.kit) if a.kit else Path(a.raw) / UI_KIT_SHEET
        if not a.kit and not kit.is_file():
            kit = Path(a.out) / "ui" / UI_KIT_SHEET
        ex.ui_kit(kit)
    print(f"Done: {Path(a.out)}  ->  copy its contents to <card>/rpg_assets/")
    return 0


if __name__ == "__main__":
    sys.exit(main())
