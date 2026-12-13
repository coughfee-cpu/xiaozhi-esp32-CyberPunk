#!/usr/bin/env python3
"""Generate default Cyberpunk pixel-art assets for the Cyberdeck [ TAMA ] tab.

Writes the microSD layout the firmware loads (see tama_art.h):

    <out>/tama/pet/pet_<egg>_<local:02>.bin   64 x 32  (walk frame 0 | frame 1)
    <out>/tama/wear/wear_01.bin .. wear_30.bin 32 x 32  wearable overlay
    <out>/tama/bg/bg_01.bin .. bg_10.bin       400 x 116 room backgrounds

Each .bin is "TMA1" + u16 width + u16 height (little-endian), then
width * height RGB565 pixels (little-endian). Magenta 0xF81F is transparent.

The firmware already draws procedural fallbacks when the card has no assets;
these files are richer versions (dithered skies, parallax, extra detail) and a
template for your own art: replace any .bin with a same-size image converted
by `--from-png` (needs Pillow).

Species names, shapes, features and colours are read from tama_data.h, so the
sheets always match the firmware's 24 characters + 2 eggs.

Usage:
    python3 tools/tama_assets.py --out /path/to/sdcard          # write all assets
    python3 tools/tama_assets.py --out build/sd --preview p.png  # + contact sheet (Pillow)
    python3 tools/tama_assets.py --from-png art.png --to bg_03.bin
"""

import argparse
import math
import os
import re
import struct
import sys

KEY = 0xF81F
SPRITE = 32
HAB_W, HAB_H = 400, 116
FLOOR_Y = 106
WEAR_ANCHOR = (16, 14, 7)  # must match tama::art::kWearAnchor

DATA_H = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "main", "boards", "waveshare",
                      "esp32-s3-touch-lcd-3.49-v2-cyberdeck", "tama_data.h")

WEAR_KINDS = ["visor", "cyber_ears", "halo", "scarf", "wings", "holo_badge", "crown", "headphones", "mask",
              "antenna"]
WEAR_COLORS = [0xFF2E97, 0x00F0FF, 0xFFD23F]


# ------------------------------------------------------------------ colour helpers

def rgb565(c):
    return (((c >> 16) & 0xF8) << 8) | (((c >> 8) & 0xFC) << 3) | ((c & 0xFF) >> 3)


def scale(c, pct):
    r = min(255, ((c >> 16) & 0xFF) * pct // 100)
    g = min(255, ((c >> 8) & 0xFF) * pct // 100)
    b = min(255, (c & 0xFF) * pct // 100)
    return (r << 16) | (g << 8) | b


def lerp(a, b, t):
    out = 0
    for sh in (16, 8, 0):
        x, y = (a >> sh) & 0xFF, (b >> sh) & 0xFF
        out |= int(x + (y - x) * t) << sh
    return out


BAYER = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]


class Canvas:
    """RGB888 canvas; None = transparent."""

    def __init__(self, w, h, fill=None):
        self.w, self.h = w, h
        self.px = [[fill] * w for _ in range(h)]

    def set(self, x, y, c):
        if 0 <= x < self.w and 0 <= y < self.h:
            self.px[y][x] = c

    def get(self, x, y):
        if 0 <= x < self.w and 0 <= y < self.h:
            return self.px[y][x]
        return None

    def rect(self, x0, y0, x1, y1, c):
        for y in range(max(0, y0), min(self.h - 1, y1) + 1):
            for x in range(max(0, x0), min(self.w - 1, x1) + 1):
                self.px[y][x] = c

    def ellipse(self, cx, cy, rx, ry, c, shade=True):
        for y in range(int(cy - ry - 1), int(cy + ry + 2)):
            for x in range(int(cx - rx - 1), int(cx + rx + 2)):
                dx, dy = (x + 0.5 - cx) / rx, (y + 0.5 - cy) / ry
                d = dx * dx + dy * dy
                if d > 1:
                    continue
                col = c
                if shade:
                    if dx * 0.55 + dy * 0.85 > 0.5:
                        col = scale(c, 62)
                    elif dx < -0.15 and dy < -0.25 and 0.08 < d < 0.45:
                        col = scale(c, 135)
                self.set(x, y, col)

    def tri(self, ax, ay, hw, by, c):
        hgt = max(1, by - ay)
        for y in range(ay, by + 1):
            half = hw * (y - ay) // hgt
            for x in range(ax - half, ax + half + 1):
                self.set(x, y, c)

    def line(self, x0, y0, x1, y1, c):
        n = max(abs(x1 - x0), abs(y1 - y0), 1)
        for i in range(n + 1):
            self.set(round(x0 + (x1 - x0) * i / n), round(y0 + (y1 - y0) * i / n), c)

    def ring(self, cx, cy, rx, ry, c):
        for i in range(72):
            a = i * 2 * math.pi / 72
            self.set(round(cx + rx * math.cos(a)), round(cy + ry * math.sin(a)), c)

    def vgradient(self, y0, y1, top, bottom, dither=True):
        for y in range(y0, y1 + 1):
            t = (y - y0) / max(1, y1 - y0)
            for x in range(self.w):
                tt = t + ((BAYER[y % 4][x % 4] - 7.5) / 16.0) * (1.0 / max(1, y1 - y0)) * 6 if dither else t
                self.px[y][x] = lerp(top, bottom, min(1.0, max(0.0, tt)))

    def outline(self, color=0x0A0A1A):
        marks = []
        for y in range(self.h):
            for x in range(self.w):
                if self.px[y][x] is None and any(
                        self.get(x + dx, y + dy) is not None for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1))):
                    marks.append((x, y))
        for x, y in marks:
            self.px[y][x] = color

    def to_rgb565(self):
        return [KEY if c is None else rgb565(c) for row in self.px for c in row]


def write_bin(path, w, h, pixels):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(b"TMA1" + struct.pack("<HH", w, h))
        f.write(struct.pack("<%dH" % len(pixels), *pixels))


# ------------------------------------------------------------------ species table

FEATURES = ["CatEars", "FoxEars", "Horns", "Antenna", "Wings", "Tail", "Visor", "Spikes", "Mane", "Beak",
            "Bolt", "Drip", "Rust", "Pattern"]


def load_species(path):
    text = open(path, encoding="utf-8").read()
    block = text[text.index("kSpecies[kSpeciesTotal]"):]
    block = block[:block.index("};")]
    pat = re.compile(r'\{"([^"]+)",\s*Shape::k(\w+),\s*([^,]+),\s*0x([0-9A-Fa-f]+),\s*0x([0-9A-Fa-f]+),\s*'
                     r'0x([0-9A-Fa-f]+)\}')
    out = []
    for m in pat.finditer(block):
        feats = set(re.findall(r"kFeat(\w+)", m.group(3)))
        out.append(dict(name=m.group(1), shape=m.group(2), feats=feats, body=int(m.group(4), 16),
                        accent=int(m.group(5), 16), eye=int(m.group(6), 16)))
    if len(out) != 26:
        sys.exit("expected 26 species in %s, found %d" % (path, len(out)))
    return out


ANCHORS = {"Egg": (16, 15, 7), "Blob": (16, 20, 8), "Bot": (16, 14, 8), "Quad": (21, 14, 6),
           "Bird": (16, 12, 7), "Cube": (16, 15, 7), "Knight": (16, 8, 5), "Serpent": (22, 11, 5),
           "Sphere": (16, 14, 8), "Ape": (16, 9, 6), "Mantis": (18, 9, 4)}


# ------------------------------------------------------------------ pets

def draw_pet(sp, egg, frame):
    c = Canvas(SPRITE, SPRITE)
    f, body, acc = sp["feats"], sp["body"], sp["accent"]
    dark = scale(body, 55)
    bob = frame & 1
    hx, hy, hr = ANCHORS[sp["shape"]]
    hy += bob
    face, face_dx = True, 0
    shape = sp["shape"]

    if "Wings" in f:
        wy = 15 if shape == "Knight" else hy + 4
        c.ellipse(7, wy - bob * 2, 6, 4, acc)
        c.ellipse(25, wy - bob * 2, 6, 4, scale(acc, 80))
        for i in range(3):  # feather lines
            c.set(3 + i * 2, wy - bob * 2 + 1, scale(acc, 140))
    if "Tail" in f:
        c.ellipse(4 if shape == "Quad" else 6, 18 - bob, 3, 5, acc if "FoxEars" in f else body)
    if "Mane" in f:
        c.ellipse(hx - 2, hy, hr + 3, hr + 2, acc)

    if shape == "Egg":
        w = frame
        c.ellipse(16 + w, 18, 10, 12.5, body)
        if egg == 0:
            for x, y in ((11, 12), (19, 10), (14, 22), (21, 19), (9, 19)):
                c.ellipse(x + w, y, 2, 2, acc, False)
        else:
            c.rect(7 + w, 16, 25 + w, 17, acc)
            c.rect(8 + w, 22, 24 + w, 22, scale(acc, 65))
            c.set(12 + w, 16, 0xFFFFFF)
        c.set(12 + w, 9, 0xFFFFFF)
        face = False
    elif shape == "Blob":
        rx, ry = (12.5, 8.0) if bob else (11.0, 9.5)
        c.ellipse(16, 31.5 - ry, rx, ry, body)
        if "Drip" in f:
            c.rect(8, 27, 9, 30, acc)
            c.rect(22, 26, 23, 30, acc)
        hy = int(31.5 - ry) - 1
    elif shape == "Bot":
        c.rect(10, 22 + bob, 22, 28, dark)
        c.rect(12, 23 + bob, 20, 27, scale(body, 85))
        c.set(16, 25 + bob, acc)
        c.rect(11, 29, 13, 31 - bob, dark)
        c.rect(19, 29, 21, 30 + bob, dark)
        c.ellipse(16, hy, 9, 8, body)
    elif shape == "Quad":
        c.ellipse(13, 21 + bob, 9, 6, body)
        l0 = bob
        l1 = 1 - l0
        for x, l in ((6, l0), (10, l1), (16, l0), (19, l1)):
            c.rect(x, 25, x + 1, 30 + l, dark)
        c.ellipse(hx, hy, 7, 6, body)
        c.ellipse(hx + 5, hy + 3, 3, 2, scale(body, 115), False)
        c.set(hx + 7, hy + 2, 0x101020)
        face_dx = 1
    elif shape == "Bird":
        c.ellipse(16, 20 + bob, 8, 9, body)
        c.ellipse(16, 23 + bob, 5, 5, scale(body, 140), False)
        c.rect(12, 29, 13, 31, acc)
        c.rect(19, 29, 20, 31, acc)
        c.ellipse(16, hy, 7, 6, body)
    elif shape == "Cube":
        c.rect(7, 9 + bob, 25, 28, scale(body, 80))
        c.rect(8, 10 + bob, 24, 27, body)
        c.rect(8, 10 + bob, 24, 11 + bob, scale(body, 130))
        c.rect(22, 12 + bob, 24, 27, dark)
        c.rect(10, 29, 13, 31, dark)
        c.rect(19, 29, 22, 31, dark)
        c.rect(11, 21 + bob, 21, 22 + bob, 0x101020)
        for x in range(12, 21, 2):
            c.set(x, 21 + bob, scale(acc, 70))
    elif shape == "Knight":
        c.rect(10, 14 + bob, 22, 24, body)
        c.rect(19, 14 + bob, 22, 24, dark)
        c.rect(12, 16 + bob, 20, 18 + bob, acc)
        c.rect(7, 15 + bob, 9, 23, dark)
        c.rect(23, 15 + bob, 25, 23, dark)
        c.rect(11, 25, 14, 31 - bob, dark)
        c.rect(18, 25, 21, 30 + bob, dark)
        c.ellipse(16, hy, 6, 6, body)
    elif shape == "Serpent":
        for i in range(9):
            t = i / 8.0
            c.ellipse(5 + t * 15, 26 - t * 10 + math.sin(t * 7 + bob * 1.2) * 3, 4, 3.5,
                      body if i % 2 else scale(body, 85))
        c.ellipse(hx, hy, 6, 5, body)
        c.set(hx + 6, hy + 2, 0xFF2E97)
        c.set(hx + 7, hy + 3, 0xFF2E97)
        face_dx = 1
    elif shape == "Sphere":
        hy = 14 - bob
        c.ellipse(16, hy, 9, 9, body)
        c.ring(16, hy + 2, 14, 3.5, acc)
        c.ellipse(16, 30, 5, 1.5, 0x202030, False)
    elif shape == "Ape":
        c.ellipse(16, 20 + bob, 12, 9, body)
        c.rect(3, 17 + bob, 7, 30, dark)
        c.rect(25, 17 + bob, 29, 30, dark)
        c.rect(10, 27, 14, 31, dark)
        c.rect(18, 27, 22, 31, dark)
        c.ellipse(16, 21 + bob, 6, 5, scale(body, 150), False)
        c.ellipse(16, hy, 7, 6, body)
    elif shape == "Mantis":
        c.ellipse(13, 21 + bob, 8, 4, body)
        c.ellipse(18, 16 + bob, 3, 5, body)
        c.line(20, 15 + bob, 26, 12 - bob, acc)
        c.line(26, 12 - bob, 25, 18, acc)
        c.line(19, 17 + bob, 24, 16, scale(acc, 65))
        for lx in (9, 13, 17):
            c.line(lx, 24 + bob, lx - 2 + bob, 31, dark)
        c.ellipse(hx, hy, 5, 4, body)

    top = hy - hr
    if "CatEars" in f:
        for ex in (hx - hr + 2, hx + hr - 2):
            c.tri(ex, top - 3, 2, top + 2, body)
            c.set(ex, top, acc)
    if "FoxEars" in f:
        for ex in (hx - hr + 2, hx + hr - 2):
            c.tri(ex, top - 5, 2, top + 2, body)
            c.tri(ex, top - 5, 1, top - 3, acc)
    if "Horns" in f:
        for ex in (hx - hr + 1, hx + hr - 1):
            c.tri(ex, top - 4, 1, top + 1, acc)
    if "Antenna" in f:
        c.line(hx, top, hx + 2, top - 5, dark)
        c.rect(hx + 2, top - 7 + bob, hx + 3, top - 6 + bob, acc)
    if "Spikes" in f:
        for i in (-1, 0, 1):
            c.tri(hx + i * 3 - 1, top - 3, 1, top, acc)
    if "Beak" in f:
        bx = hx + (0 if shape == "Bird" else 3)
        c.rect(bx - 1, hy + 2, bx + 1, hy + 3, acc)
        c.set(bx, hy + 4, scale(acc, 65))
    if "Bolt" in f:
        bx, by = (11 if shape == "Quad" else 15), 18 + bob
        c.line(bx, by, bx + 2, by + 2, acc)
        c.line(bx + 2, by + 2, bx, by + 3, acc)
        c.line(bx, by + 3, bx + 2, by + 5, acc)
    if "Rust" in f:
        for x, y in ((10, 14), (20, 24), (12, 26), (23, 17)):
            c.set(x, y + bob, 0x8A4A20)
            c.set(x + 1, y + bob, 0x8A4A20)
    if face:
        ey = hy - 1
        if "Visor" in f:
            c.rect(hx - hr + 1 + face_dx, ey, hx + hr - 1 + face_dx, ey + 1, sp["eye"])
            c.set(hx - hr + 2 + face_dx, ey, 0xFFFFFF)
        else:
            for ex in (hx - hr // 2 + face_dx, hx + hr // 2 + face_dx):
                c.rect(ex - 1, ey - 1, ex, ey + 1, sp["eye"])
                c.set(ex - 1, ey - 1, 0xFFFFFF)
        if "Beak" not in f and shape != "Cube":
            c.set(hx + face_dx, hy + hr // 2 + 1, scale(body, 40))
            c.set(hx - 3 + face_dx, hy + 1, 0xFF7AB0)  # blush
            c.set(hx + 3 + face_dx, hy + 1, 0xFF7AB0)
    c.outline()
    return c


# ------------------------------------------------------------------ wearables

def draw_wear(index):
    c = Canvas(SPRITE, SPRITE)
    hx, hy, hr = WEAR_ANCHOR
    col = WEAR_COLORS[index % 3]
    k, kd, kl = col, scale(col, 60), scale(col, 150)
    top = hy - hr
    kind = WEAR_KINDS[index // 3]
    if kind == "visor":
        c.rect(hx - hr, hy - 2, hx + hr, hy, k)
        c.rect(hx - hr + 1, hy - 2, hx - hr + 3, hy - 2, 0xFFFFFF)
        c.rect(hx - hr, hy, hx + hr, hy, kd)
    elif kind == "cyber_ears":
        for ex in (hx - hr + 1, hx + hr - 1):
            c.tri(ex, top - 6, 2, top + 1, kd)
            c.tri(ex, top - 4, 1, top, k)
    elif kind == "halo":
        c.ring(hx, top - 4, hr, 1.6, k)
        c.ring(hx, top - 4, hr - 1, 1.0, kl)
    elif kind == "scarf":
        c.rect(hx - hr + 1, hy + hr - 1, hx + hr - 1, hy + hr + 1, k)
        c.rect(hx - hr + 1, hy + hr + 2, hx - hr + 3, hy + hr + 6, kd)
        for x in range(hx - hr + 2, hx + hr - 1, 3):
            c.set(x, hy + hr, kl)
    elif kind == "wings":
        c.tri(hx - hr - 3, hy + 1, 3, hy + 7, k)
        c.tri(hx + hr + 3, hy + 1, 3, hy + 7, k)
        c.set(hx - hr - 3, hy + 4, kl)
        c.set(hx + hr + 3, hy + 4, kl)
    elif kind == "holo_badge":
        bx, by = hx - 3, min(28, hy + hr + 4)
        c.tri(bx, by - 2, 2, by, k)
        c.rect(bx - 1, by + 1, bx + 1, by + 1, kd)
        c.set(bx, by - 1, 0xFFFFFF)
    elif kind == "crown":
        c.rect(hx - 4, top - 2, hx + 4, top, k)
        for x in (hx - 4, hx, hx + 4):
            c.tri(x, top - 5, 1, top - 2, k)
        c.set(hx, top - 1, 0xFF2E97)
    elif kind == "headphones":
        for x in range(hx - hr, hx + hr + 1):
            dx = x - hx
            c.set(x, top - 1 + dx * dx // (hr + 3) - hr // 3, kd)
        c.rect(hx - hr - 2, hy - 2, hx - hr, hy + 2, k)
        c.rect(hx + hr, hy - 2, hx + hr + 2, hy + 2, k)
    elif kind == "mask":
        c.rect(hx - hr + 1, hy + 1, hx + hr - 1, hy + hr - 1, kd)
        c.rect(hx - 2, hy + 2, hx + 2, hy + 2, k)
    elif kind == "antenna":
        c.line(hx - 3, top, hx - 5, top - 6, kd)
        c.line(hx + 3, top, hx + 5, top - 6, kd)
        c.rect(hx - 6, top - 8, hx - 5, top - 7, k)
        c.rect(hx + 5, top - 8, hx + 6, top - 7, k)
    c.outline()
    return c


# ------------------------------------------------------------------ backgrounds

class Rng:
    def __init__(self, seed):
        self.s = seed & 0xFFFFFFFF

    def __call__(self, n):
        self.s = (self.s * 1664525 + 1013904223) & 0xFFFFFFFF
        return (self.s >> 8) % n if n else 0


def skyline(c, r, base, min_h, max_h, body, win, density):
    x = -r(10)
    while x < c.w:
        bw, bh = 14 + r(26), min_h + r(max_h - min_h + 1)
        c.rect(x, base - bh, x + bw - 1, base, body)
        c.rect(x, base - bh, x, base, scale(body, 140))  # rim light
        if r(3) == 0:
            c.rect(x + bw // 2, base - bh - 6, x + bw // 2, base - bh, body)
            c.set(x + bw // 2, base - bh - 7, 0xFF3B3B)
        for wy in range(base - bh + 3, base - 3, 4):
            for wx in range(x + 2, x + bw - 2, 4):
                if r(100) < density:
                    c.rect(wx, wy, wx + 1, wy + 1, win if r(4) else 0xFF2E97)
        x += bw + r(4)


def neon_sign(c, x, y, w, h, col):
    c.rect(x - 2, y - 2, x + w + 1, y + h + 1, scale(col, 25))  # glow
    c.rect(x - 1, y - 1, x + w, y + h, scale(col, 40))
    c.rect(x, y, x + w - 1, y + h - 1, scale(col, 15))
    for (a, b, d, e) in ((x, y, x + w - 1, y), (x, y + h - 1, x + w - 1, y + h - 1), (x, y, x, y + h - 1),
                         (x + w - 1, y, x + w - 1, y + h - 1)):
        c.rect(a, b, d, e, col)
    for i in range(x + 3, x + w - 3, 3):
        c.rect(i, y + 3, i + 1, y + h - 4, scale(col, 130))


def floor(c, col, line, grid):
    c.vgradient(FLOOR_Y, c.h - 1, col, scale(col, 50))
    c.rect(0, FLOOR_Y, c.w - 1, FLOOR_Y, line)
    if grid:
        cx = c.w // 2
        for i in range(-12, 13):
            c.line(cx + i * 8, FLOOR_Y, cx + i * 40, c.h - 1, scale(line, 55))
        y, step = FLOOR_Y + 3, 2
        while y < c.h:
            c.rect(0, y, c.w - 1, y, scale(line, 45))
            y += step
            step += 1


def stars(c, r, n, ymax, col):
    for _ in range(n):
        c.set(r(c.w), r(ymax), col if r(3) == 0 else scale(col, 60))


def draw_bg(i):
    c = Canvas(HAB_W, HAB_H, 0)
    r = Rng(0xC0FFEE + i * 7919)
    if i == 0:  # Neon Loft
        c.vgradient(0, FLOOR_Y, 0x10082A, 0x40184A)
        skyline(c, r, 80, 12, 50, 0x0A0A1E, 0x00F0FF, 25)
        wall = 0x22123A
        for box in ((0, 0, 19, FLOOR_Y), (151, 0, c.w - 1, FLOOR_Y), (0, 0, c.w - 1, 13), (0, 81, c.w - 1, FLOOR_Y)):
            c.rect(*box, wall)
        for y in range(14, FLOOR_Y, 6):  # wallpaper stripes
            for x in range(152, c.w, 12):
                c.set(x, y, 0x2E1A4A)
        c.rect(84, 14, 85, 80, 0x3A2A5A)
        c.rect(20, 47, 150, 47, 0x3A2A5A)
        neon_sign(c, 200, 20, 90, 22, 0xFF2E97)
        neon_sign(c, 300, 52, 60, 16, 0x00F0FF)
        c.rect(320, 80, 380, FLOOR_Y - 1, 0x2E1E4A)
        c.rect(320, 76, 330, FLOOR_Y - 1, 0x3A2A5A)
        c.ellipse(355, 84, 6, 4, 0xFF2E97, False)  # cushion
        floor(c, 0x2A1A3A, 0xFF2E97, False)
    elif i == 1:  # Rain Alley
        c.vgradient(0, FLOOR_Y, 0x060A18, 0x101A30)
        skyline(c, r, FLOOR_Y - 20, 30, 70, 0x080C18, 0x5A7AAA, 10)  # far layer
        skyline(c, r, FLOOR_Y, 40, 95, 0x0C1222, 0xFFD23F, 18)
        neon_sign(c, 40, 30, 30, 50, 0xFF2E97)
        neon_sign(c, 310, 20, 26, 44, 0x39FF88)
        floor(c, 0x0C1426, 0x00F0FF, False)
        for _ in range(180):
            x, y = r(c.w), r(c.h)
            c.line(x, y, x - 1, y + 4, 0x5A7AAA)
        for _ in range(6):
            x = r(c.w - 40)
            y = FLOOR_Y + 4 + r(5)
            c.rect(x, y, x + 30, y + 1, 0x2A4A7A)
    elif i == 2:  # Synth Grid
        c.vgradient(0, FLOOR_Y, 0x14002A, 0xFF4A7A)
        stars(c, r, 70, 50, 0xFFFFFF)
        for y in range(-26, 27):
            yy = 70 + y
            if yy > FLOOR_Y or (y > 0 and y % 6 < 2):
                continue
            half = int(math.sqrt(26 * 26 - y * y))
            c.rect(c.w // 2 - half, yy, c.w // 2 + half, yy, lerp(0xFFD23F, 0xFF2E97, (y + 26) / 52))
        for x in range(0, c.w, 3):  # mountains
            h = int(10 + 8 * math.sin(x * 0.05) + 5 * math.sin(x * 0.13))
            c.rect(x, FLOOR_Y - h, x + 2, FLOOR_Y - 1, 0x2A0A3A)
        floor(c, 0x1A0030, 0xFF2E97, True)
    elif i == 3:  # Akiba Night
        c.vgradient(0, FLOOR_Y, 0x0A0418, 0x1A0A2A)
        skyline(c, r, FLOOR_Y, 50, 100, 0x14102A, 0xFFF0C0, 30)
        cols = [0xFF2E97, 0x00F0FF, 0xFFD23F, 0x39FF88, 0xC040FF]
        for k in range(9):
            neon_sign(c, 8 + k * 44, 10 + r(50), 10 + r(14), 20 + r(26), cols[k % 5])
        floor(c, 0x1A1028, 0xFFD23F, False)
    elif i == 4:  # Chrome Lab
        c.vgradient(0, FLOOR_Y, 0x1A2630, 0x2A3A44)
        for x in range(0, c.w, 50):
            c.rect(x, 0, x + 1, FLOOR_Y, 0x0E161C)
            c.rect(x + 8, 12, x + 40, 36, 0x0A1A22)
            y0 = 14 + r(16)
            c.rect(x + 10, y0, x + 38, y0 + 2, 0x39FF88)
        for k in range(3):
            x = 60 + k * 120
            c.rect(x, 44, x + 18, 96, 0x0A2A3A)
            c.rect(x + 2, 60, x + 16, 96, 0x00A0C0)
            c.rect(x + 4, 62, x + 5, 94, 0x80F8FF)
            for b in range(4):
                c.set(x + 6 + r(8), 64 + r(30), 0xE0FFFF)  # bubbles
        floor(c, 0x3A4A54, 0x00F0FF, True)
    elif i == 5:  # Sky-Spire
        c.vgradient(0, FLOOR_Y, 0x2A5AAA, 0xF0A0C0)
        for _ in range(7):
            x, y = r(c.w), 20 + r(50)
            c.ellipse(x, y, 22, 5, 0xFFF0F8, False)
            c.ellipse(x + 10, y - 3, 12, 5, 0xFFFFFF, False)
        for k in range(5):
            x = 30 + k * 80
            c.tri(x, 50 + r(20), 6, FLOOR_Y, 0x5A6A9A)
            c.set(x, 52, 0xFFD23F)
        floor(c, 0xE0E8F8, 0xFFD23F, False)
    elif i == 6:  # Sewer Glow
        c.vgradient(0, FLOOR_Y, 0x101810, 0x182418)
        for y in range(0, FLOOR_Y, 8):
            for x in range((y // 8 % 2) * 10, c.w, 20):
                c.rect(x, y, x + 18, y + 6, 0x1E2A1E if r(4) else 0x263426)
        for x in range(30, c.w, 110):
            c.rect(x, 0, x + 10, 70, 0x3A4A3A)
            c.rect(x + 3, 70, x + 6, 70 + r(20), 0x39FF88)
        floor(c, 0x1A3A1A, 0x39FF88, False)
        c.rect(0, c.h - 5, c.w - 1, c.h - 1, 0x2AC060)
    elif i == 7:  # Arcade
        c.vgradient(0, FLOOR_Y, 0x0A0614, 0x140A24)
        cols = [0xFF2E97, 0x00F0FF, 0xFFD23F, 0x39FF88]
        for k in range(6):
            x = 10 + k * 66
            col = cols[k % 4]
            c.rect(x, 30, x + 44, FLOOR_Y - 1, 0x1A1430)
            c.rect(x + 6, 38, x + 38, 64, scale(col, 45))
            for _ in range(8):
                c.set(x + 8 + r(28), 40 + r(22), col)
            c.rect(x, 24, x + 44, 29, col)
            c.rect(x + 10, 72, x + 14, 76, 0xFF3B3B)
            c.rect(x + 26, 72, x + 34, 74, 0xE8F7FF)
        floor(c, 0x1A0A2A, 0xC040FF, True)
    elif i == 8:  # Server Garden
        c.vgradient(0, FLOOR_Y, 0x061410, 0x0C201A)
        for x in range(8, c.w, 56):
            c.rect(x, 8, x + 30, FLOOR_Y - 1, 0x10201C)
            for y in range(12, FLOOR_Y - 4, 6):
                c.rect(x + 3, y, x + 27, y + 3, 0x0A1612)
                c.set(x + 5, y + 1, 0x39FF88 if r(3) else 0xFFD23F)
                c.set(x + 8, y + 1, 0x00F0FF if r(2) else 0x0A1612)
            for k in range(4):
                c.line(x + 31 + k, 10, x + 33 + k * 3, 90 - k * 10, 0x2A8A3A)
                c.set(x + 33 + k * 3, 90 - k * 10, 0xFF7AB0)  # blossoms
        floor(c, 0x1A2A1A, 0x39FF88, False)
    else:  # Blackwall
        c.vgradient(0, FLOOR_Y, 0x000000, 0x2A0008)
        for _ in range(40):
            y, x = r(FLOOR_Y), r(c.w)
            c.rect(x, y, x + 10 + r(60), y + r(2), 0xFF1A2A if r(3) else 0x00F0FF)
        for _ in range(300):
            c.set(r(c.w), r(FLOOR_Y), 0x5A0010)
        floor(c, 0x1A0006, 0xFF1A2A, True)
    return c


# ------------------------------------------------------------------ main

def from_png(src, dst):
    try:
        from PIL import Image
    except ImportError:
        sys.exit("--from-png needs Pillow: pip install pillow")
    im = Image.open(src).convert("RGBA")
    w, h = im.size
    px = []
    for y in range(h):
        for x in range(w):
            r, g, b, a = im.getpixel((x, y))
            px.append(KEY if a < 128 else rgb565((r << 16) | (g << 8) | b))
    write_bin(dst, w, h, px)
    print("wrote %s (%dx%d)" % (dst, w, h))


def preview(path, pets, wears, bgs):
    try:
        from PIL import Image
    except ImportError:
        print("(no Pillow: skipping --preview)")
        return
    sheet = Image.new("RGB", (820, 1000), (5, 6, 15))

    def paste(canvas, x0, y0, s):
        for y in range(canvas.h):
            for x in range(canvas.w):
                c = canvas.px[y][x]
                if c is not None:
                    for dy in range(s):
                        for dx in range(s):
                            sheet.putpixel((x0 + x * s + dx, y0 + y * s + dy), (c >> 16, (c >> 8) & 255, c & 255))

    for n, (a, b) in enumerate(pets):
        paste(a, 4 + (n % 12) * 68, 4 + (n // 12) * 36, 1)
        paste(b, 38 + (n % 12) * 68, 4 + (n // 12) * 36, 1)
    for n, w in enumerate(wears):
        paste(w, 4 + (n % 15) * 54, 120 + (n // 15) * 54, 1)
    for n, bg in enumerate(bgs):
        paste(bg, (n % 2) * 410, 240 + (n // 2) * 120, 1)
    sheet.save(path)
    print("preview:", path)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", help="SD card root (writes <out>/tama/...)")
    ap.add_argument("--data", default=DATA_H, help="path to tama_data.h")
    ap.add_argument("--preview", help="also write a PNG contact sheet (needs Pillow)")
    ap.add_argument("--from-png", help="convert one PNG (alpha = transparent) to a .bin")
    ap.add_argument("--to", help="output .bin for --from-png")
    args = ap.parse_args()

    if args.from_png:
        if not args.to:
            sys.exit("--from-png needs --to")
        from_png(args.from_png, args.to)
        return
    if not args.out:
        ap.error("--out is required")

    species = load_species(args.data)
    root = os.path.join(args.out, "tama")
    pets = []
    for idx, sp in enumerate(species):
        egg, local = divmod(idx, 13)
        f0, f1 = draw_pet(sp, egg, 0), draw_pet(sp, egg, 1)
        pets.append((f0, f1))
        a, b = f0.to_rgb565(), f1.to_rgb565()
        sheet = []
        for y in range(SPRITE):
            sheet += a[y * SPRITE:(y + 1) * SPRITE] + b[y * SPRITE:(y + 1) * SPRITE]
        write_bin(os.path.join(root, "pet", "pet_%d_%02d.bin" % (egg, local)), SPRITE * 2, SPRITE, sheet)
    wears = []
    for i in range(30):
        w = draw_wear(i)
        wears.append(w)
        write_bin(os.path.join(root, "wear", "wear_%02d.bin" % (i + 1)), SPRITE, SPRITE, w.to_rgb565())
    bgs = []
    for i in range(10):
        bg = draw_bg(i)
        bgs.append(bg)
        write_bin(os.path.join(root, "bg", "bg_%02d.bin" % (i + 1)), HAB_W, HAB_H, bg.to_rgb565())
    print("wrote %d pet sheets, %d wearables, %d backgrounds under %s" % (len(pets), len(wears), len(bgs), root))
    if args.preview:
        preview(args.preview, pets, wears, bgs)


if __name__ == "__main__":
    main()
