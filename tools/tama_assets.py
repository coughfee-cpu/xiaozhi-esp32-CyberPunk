#!/usr/bin/env python3
"""Generate default Cyberpunk pixel-art assets for the Cyberdeck [ TAMA ] tab.

Writes the microSD layout the firmware loads (see tama_art.h):

    <out>/tama/pet/pet_<egg>_<local:02>.bin   64 x 32  (walk frame 0 | frame 1)
    <out>/tama/wear/wear_01.bin .. wear_30.bin 32 x 32  wearable overlay
    <out>/tama/bg/bg_01.bin .. bg_10.bin       400 x 116 room backgrounds
    <out>/tama/food/meal_01..10.bin, snack_01..10.bin  20 x 20 food icons

Each .bin is "TMA1" + u16 width + u16 height (little-endian), then
width * height RGB565 pixels (little-endian). Magenta 0xF81F is transparent.

The firmware already draws procedural fallbacks when the card has no assets;
these files are richer versions (dithered skies, parallax, extra detail) and a
template for your own art: replace any .bin with a same-size image converted
by `--from-png` (needs Pillow).

Species names, shapes, features and colours are read from tama_data.h, and the
food icons from the op table in tama_art.cc, so the sheets always match the
firmware's 133 characters + 7 eggs and its 20-item menu. The chibi pet drawing
code is a line-by-line port of tama_art.cc.

Usage:
    python3 tools/tama_assets.py --out /path/to/sdcard          # write all assets
    python3 tools/tama_assets.py --out build/sd --preview tools/tama_preview.png  # + contact sheet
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

BOARD_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "main", "boards", "waveshare",
                         "esp32-s3-touch-lcd-3.49-v2-cyberdeck")
DATA_H = os.path.join(BOARD_DIR, "tama_data.h")
ART_CC = os.path.join(BOARD_DIR, "tama_art.cc")  # food icon op table
FOOD = 20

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

    def outline(self, color=0x0D0A1A):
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

EGGS = 7     # tama_data.h kEggTypes
LOCALS = 20  # tama_data.h kLocalSpecies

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
    if len(out) != EGGS * LOCALS:
        sys.exit("expected %d species in %s, found %d" % (EGGS * LOCALS, path, len(out)))
    return out


# ------------------------------------------------------------------ chibi kit
# Line-by-line port of the chibi code in tama_art.cc (Toon, DrawFace,
# ChibiBody, DrawPet): keep the two in step. scripts/tests/test_cyberdeck_tama.py
# compares this output with the firmware's renderer pixel by pixel.

INK = 0x0D0A1A
CHEEK = 0xFF7AB0
SHADE_TO = 0x2A1050
SCREEN = 0x14122A


def lerp256(a, b, t):
    """C++ Lerp(a, b, t/256) with the same integer truncation."""
    out = 0
    for sh in (16, 8, 0):
        x, y = (a >> sh) & 0xFF, (b >> sh) & 0xFF
        out |= (x + int((y - x) * t / 256)) << sh
    return out


def shadow(c):
    return lerp256(c, SHADE_TO, 80)


def light(c):
    return lerp256(c, 0xFFFFFF, 120)


def lround(v):
    return int(math.floor(v + 0.5)) if v >= 0 else -int(math.floor(-v + 0.5))


def toon(c, cx, cy, rx, ry, col):
    base, dark, lt = col, shadow(col), light(col)
    for y in range(int(cy - ry - 1), int(cy + ry + 1) + 1):
        for x in range(int(cx - rx - 1), int(cx + rx + 1) + 1):
            dx, dy = (x + 0.5 - cx) / rx, (y + 0.5 - cy) / ry
            if dx * dx + dy * dy > 1.0:
                continue
            p = base
            hx, hy = dx + 0.42, dy + 0.48
            if dy + dx * 0.3 > 0.52:
                p = dark
            elif hx * hx + hy * hy < 0.06:
                p = lt
            c.set(x, y, p)


def flat(c, cx, cy, rx, ry, col):
    for y in range(int(cy - ry - 1), int(cy + ry + 1) + 1):
        for x in range(int(cx - rx - 1), int(cx + rx + 1) + 1):
            dx, dy = (x + 0.5 - cx) / rx, (y + 0.5 - cy) / ry
            if dx * dx + dy * dy <= 1.0:
                c.set(x, y, col)


def bline(c, x0, y0, x1, y1, col):
    """Bresenham, as Canvas::Line in tama_art.cc."""
    dx, dy = abs(x1 - x0), -abs(y1 - y0)
    sx, sy = (1 if x0 < x1 else -1), (1 if y0 < y1 else -1)
    err = dx + dy
    while True:
        c.set(x0, y0, col)
        if x0 == x1 and y0 == y1:
            break
        e2 = 2 * err
        if e2 >= dy:
            err += dy
            x0 += sx
        if e2 <= dx:
            err += dx
            y0 += sy


def draw_face(c, hx, hy, eye, acc, body, visor=False, led=False, sick=False, muzzle=False, beak=False,
              fangs=False, cheeks=True, mouth=True):
    if muzzle:
        flat(c, hx, hy + 3.0, 3.5, 2.2, light(body))
    if sick:
        for ex in (hx - 4, hx + 2):
            c.set(ex, hy - 1, INK)
            c.set(ex + 1, hy, INK)
            c.set(ex, hy + 1, INK)
    elif visor:
        c.rect(hx - 8, hy - 1, hx + 7, hy + 1, SCREEN)
        for ex in (hx - 4, hx + 2):
            c.rect(ex, hy - 1, ex + 1, hy, eye)
            c.set(ex, hy + 1, shadow(eye))
            c.set(ex + 1, hy + 1, shadow(eye))
        c.set(hx - 7, hy - 1, 0xFFFFFF)
    else:
        for ex in (hx - 4, hx + 2):
            c.rect(ex, hy - 1, ex + 1, hy + 1, eye)
            if led:
                c.set(ex + 1, hy - 1, light(eye))
            else:
                c.set(ex + 1, hy + 1, lerp256(eye, acc, 150))
            c.set(ex, hy - 1, 0xFFFFFF)
    if cheeks and not sick:
        c.rect(hx - 7, hy + 2, hx - 6, hy + 2, CHEEK)
        c.rect(hx + 5, hy + 2, hx + 6, hy + 2, CHEEK)
    m = eye if led else INK
    if beak:
        c.rect(hx - 1, hy + 2, hx, hy + 3, acc)
        c.set(hx - 1, hy + 4, shadow(acc))
        c.set(hx, hy + 4, shadow(acc))
        return
    if muzzle:
        c.rect(hx - 1, hy + 2, hx, hy + 2, INK)
    if not mouth:
        return
    if sick:
        for x, y in ((hx - 2, hy + 4), (hx - 1, hy + 3), (hx, hy + 4), (hx + 1, hy + 3)):
            c.set(x, y, m)
        return
    for x, y in ((hx - 2, hy + 3), (hx - 1, hy + 4), (hx, hy + 4), (hx + 1, hy + 3)):
        c.set(x, y, m)
    if fangs:
        c.set(hx - 2, hy + 4, 0xFFFFFF)
        c.set(hx + 1, hy + 4, 0xFFFFFF)


def chibi_body(c, hx, body, belly, frame, rx=7.0):
    cx = float(hx)
    toon(c, cx - 7.0, 29.5 - frame, 2.5, 2.0, shadow(body))
    toon(c, cx + 7.0 - 1.0, 29.5, 2.5, 2.0, shadow(body))
    toon(c, cx, 25.0, rx, 4.6, body)
    flat(c, cx, 26.0, rx - 3.0, 2.6, belly)
    toon(c, cx - rx - 1.0, 24.5, 2.0, 2.0, body)
    toon(c, cx + rx, 24.5, 2.0, 2.0, body)


def bolt(c, x, y, col):
    c.set(x + 1, y, col)
    c.set(x, y + 1, col)
    c.rect(x, y + 2, x + 2, y + 2, col)
    c.set(x + 1, y + 3, col)
    c.set(x, y + 4, col)


ANCHORS = {"Egg": (16, 15, 7), "Blob": (16, 21, 9), "Cube": (16, 15, 8), "Serpent": (16, 13, 8),
           "Worm": (19, 14, 8)}  # everything else: the standard chibi head (16, 14, 8)


def anchor(shape):
    return ANCHORS.get(shape, (16, 14, 8))


# ------------------------------------------------------------------ pets

def draw_pet(sp, egg, frame, sick=False):
    c = Canvas(SPRITE, SPRITE)
    f, body, acc, eye = sp["feats"], sp["body"], sp["accent"], sp["eye"]
    shape = sp["shape"]
    if sick:
        body = lerp256(body, 0x88A060, 110)
    bob = frame & 1
    hx, hy0, _ = anchor(shape)
    hy = hy0 + bob
    belly = light(body)
    face = dict(hx=hx, hy=hy, eye=eye, acc=acc, body=body, visor="Visor" in f, sick=sick)
    has_face, draw_head = True, True
    head_rx, head_ry = 10.0, 8.0

    if "Wings" in f:
        wc = lerp256(acc, 0xFFFFFF, 90) if shape == "Mantis" else acc
        wy = (20.0 if shape == "Knight" else 22.0) - bob * 2
        toon(c, 5.5, wy, 5.0, 3.5, wc)
        toon(c, 26.5, wy, 5.0, 3.5, wc)
        for i in range(3):
            c.set(2 + i * 2, int(wy) + 2, shadow(wc))
            c.set(29 - i * 2, int(wy) + 2, shadow(wc))
    if "Tail" in f:
        if "FoxEars" in f:
            toon(c, 5.5, 21.0 - bob, 4.0, 5.5, body)
            toon(c, 4.5, 16.5 - bob, 2.5, 2.0, acc)
        elif "CatEars" in f:
            bline(c, 9, 26, 4, 21 - bob, body)
            bline(c, 10, 26, 5, 21 - bob, body)
            c.rect(4, 18 - bob, 5, 20 - bob, acc)
        else:
            toon(c, 7.5, 24.0 - bob, 2.5, 2.5, acc if shape == "Bot" else body)
    if "Mane" in f:
        toon(c, float(hx), hy + 4.0, 12.0, 6.0, acc)
    if "CatEars" in f:
        c.tri(hx - 7, hy - 12, 3, hy - 5, body)
        c.tri(hx + 6, hy - 12, 3, hy - 5, body)
        c.tri(hx - 7, hy - 10, 1, hy - 6, acc)
        c.tri(hx + 6, hy - 10, 1, hy - 6, acc)
    if "FoxEars" in f:
        c.tri(hx - 7, hy - 14, 3, hy - 5, body)
        c.tri(hx + 6, hy - 14, 3, hy - 5, body)
        c.tri(hx - 7, hy - 14, 1, hy - 12, acc)
        c.tri(hx + 6, hy - 14, 1, hy - 12, acc)
        c.tri(hx - 7, hy - 10, 1, hy - 7, belly)
        c.tri(hx + 6, hy - 10, 1, hy - 7, belly)
    if "BearEars" in f:
        toon(c, hx - 7.0, hy - 6.5, 3.0, 3.0, body)
        toon(c, hx + 7.0, hy - 6.5, 3.0, 3.0, body)
        flat(c, hx - 7.0, hy - 6.5, 1.5, 1.5, acc)
        flat(c, hx + 7.0, hy - 6.5, 1.5, 1.5, acc)
    if "Horns" in f:
        c.tri(hx - 6, hy - 13, 1, hy - 6, acc)
        c.tri(hx + 5, hy - 13, 1, hy - 6, acc)

    if shape == "Egg":
        wob = 1 if frame else 0
        toon(c, 16.0 + wob, 18.0, 10.0, 12.5, body)
        if egg == 0:
            for x in range(7, 25):
                y = 17 + ((x // 2) & 1)
                c.set(x + wob, y, acc)
                c.set(x + wob, y + 1, acc)
            for x, y in ((11, 11), (20, 9), (13, 24), (21, 23)):
                flat(c, float(x + wob), float(y), 1.6, 1.6, 0x39FF14)
        else:
            c.rect(7 + wob, 14, 24 + wob, 15, acc)
            c.rect(7 + wob, 21, 24 + wob, 21, shadow(acc))
            for x in (9, 13, 18, 22):
                c.set(x + wob, 18, 0xFFD600)
        if frame:
            glow = light(acc)
            pts = ((8, 11), (11, 8), (14, 12), (17, 7), (20, 11), (23, 9))
            for i in range(5):
                bline(c, pts[i][0] + wob, pts[i][1], pts[i + 1][0] + wob, pts[i + 1][1], glow)
            for x, y in pts:
                c.set(x + wob, y - 1, acc)
        has_face = draw_head = False
    elif shape == "Blob":
        rx, ry = (13.0, 9.0) if bob else (12.0, 9.5)
        toon(c, 16.0, 31.5 - ry, rx, ry, body)
        if "Drip" in f:
            c.rect(7, 26, 8, 30 + bob, body)
            c.rect(23, 27, 24, 31 - bob, body)
            c.set(7, 31 - bob, acc)
            c.set(24, 30 + bob, acc)
        else:
            c.rect(15, 8 - bob, 16, 9 - bob, acc)
            c.set(15, 8 - bob, 0xFFFFFF)
        c.rect(9, 16 + bob, 10, 16 + bob, 0xFFFFFF)
        face["hy"] = 22 + bob
        draw_head = False
    elif shape == "Quad":
        pug = "FloppyEars" in f
        chibi_body(c, hx, body, belly, bob, 8.0 if pug else 7.0)
        face["muzzle"] = True
        if pug:
            face["body"] = shadow(shadow(body))
    elif shape == "Bot":
        toon(c, 10.0, 29.5, 2.5, 2.0, 0x404858)
        toon(c, 22.0, 29.5, 2.5, 2.0, 0x404858)
        toon(c, 16.0, 25.0, 6.5, 4.5, shadow(body))
        c.rect(15, 24, 16, 25, light(acc) if bob else acc)
        toon(c, 8.5, 24.5, 2.0, 2.0, body)
        toon(c, 23.5, 24.5, 2.0, 2.0, body)
        head_ry = 8.5
    elif shape == "Bird":
        toon(c, 16.0, 25.0, 7.0, 5.0, body)
        flat(c, 16.0, 26.0, 4.0, 3.0, belly)
        c.rect(12, 29, 13, 31, acc)
        c.rect(18, 29, 19, 31, acc)
        toon(c, 8.0, 24.0 - bob, 2.5, 4.0, shadow(body))
        toon(c, 24.0, 24.0 - bob, 2.5, 4.0, shadow(body))
        if not face["visor"]:
            c.tri(hx - 7, hy - 11, 2, hy - 5, body)
            c.tri(hx + 6, hy - 11, 2, hy - 5, body)
        face["beak"] = "Beak" in f
    elif shape == "Knight":
        armor = shadow(body)
        toon(c, 12.5, 29.5, 2.5, 2.0, 0x404858)
        toon(c, 19.5, 29.5 - bob, 2.5, 2.0, 0x404858)
        toon(c, 16.0, 25.0, 7.0, 4.6, body)
        c.rect(14, 23, 17, 26, armor)
        c.rect(15, 24, 16, 25, acc)
        toon(c, 8.0, 24.5, 2.2, 2.2, armor)
        toon(c, 24.0, 24.5, 2.2, 2.2, armor)
        if "Horns" in f and face["visor"]:
            c.rect(23, 21, 27, 27, acc)
            c.rect(24, 22, 26, 26, shadow(acc))
            c.rect(25, 23, 25, 25, 0xFFFFFF)
        if "Wings" in f:
            c.rect(15, hy - 11, 16, hy - 7, acc)
        face["fangs"] = "Horns" in f and not face["visor"]
    elif shape == "Serpent":
        toon(c, 16.0, 27.5, 10.0, 3.5, body)
        toon(c, 16.0, 23.0 + bob * 0.5, 7.5, 3.0, shadow(body))
        for x in range(11, 21, 3):
            c.set(x, 28, acc)
        c.tri(27, 24, 1, 27, body)
        head_rx, head_ry = 10.5, 7.5
    elif shape == "Sphere":
        flat(c, 16.0, 30.5, 5.0, 1.3, 0x202030)
        for i in range(64):
            a = i * 6.2831853 / 64.0
            if math.sin(a) < 0:
                c.set(lround(16 + 14.0 * math.cos(a)), lround(hy + 4.0 + 3.5 * math.sin(a)), shadow(acc))
        for y in range(hy - 2, hy + 10):
            s = acc if ((y - hy) & 2) else 0xFFD600
            c.rect(5, y, 7, y, s)
            c.rect(24, y, 26, y, s)
    elif shape == "Ape":
        chibi_body(c, hx, body, belly, bob, 9.0)
        toon(c, 5.0, 26.0, 3.2, 3.0, shadow(body))
        toon(c, 27.0, 26.0, 3.2, 3.0, shadow(body))
        c.rect(15, 24, 16, 25, acc)
        face["muzzle"] = not face["visor"]
        head_rx = 9.5
    elif shape == "Mantis":
        toon(c, 16.0, 25.0, 5.0, 4.5, body)
        for lx in (12, 19):
            bline(c, lx, 28, lx - 2 + (4 if lx > 16 else 0), 31, shadow(body))
        bline(c, 11, 24, 6, 18 - bob, acc)
        bline(c, 6, 18 - bob, 7, 24, acc)
        bline(c, 20, 24, 25, 18 - bob, acc)
        bline(c, 25, 18 - bob, 24, 24, acc)
        head_rx, head_ry = 9.5, 7.5
    elif shape == "Worm":
        for i in range(3):
            sx, sy = 4.5 + i * 4.5, 26.5 - (1.0 if ((i + frame) & 1) else 0.0)
            toon(c, sx, sy, 3.5, 3.5, acc if i % 2 else body)
            c.set(int(sx), 30, shadow(body))
        toon(c, 19.0, 26.5, 5.0, 4.0, body)
        head_rx = 9.0
    elif shape == "Crt":
        toon(c, 12.5, 29.5, 2.5, 2.0, shadow(body))
        toon(c, 19.5, 29.5 - bob, 2.5, 2.0, shadow(body))
        c.rect(13, 22, 18, 24, 0x404858)
        toon(c, 16.0, 26.0, 6.0, 3.2, body)
        top = hy - 8
        c.rect(6, top, 25, top + 15, body)
        c.rect(6, top, 25, top, light(body))
        c.rect(23, top + 1, 25, top + 15, shadow(body))
        c.rect(8, top + 2, 21, top + 13, SCREEN)
        for y in range(top + 3, top + 13, 2):
            c.rect(8, y, 21, y, 0x1C2A30)
        c.set(24, top + 4, acc)
        c.set(24, top + 7, 0xFF2E97)
        for x, y in ((6, top), (25, top), (6, top + 15), (25, top + 15)):
            c.set(x, y, None)
        face["hx"] = 15
        face["led"] = True
        draw_head = False
    elif shape == "Cube":
        c.rect(10, 30, 12, 31, shadow(body))
        c.rect(19, 30 - bob, 21, 31 - bob, shadow(body))
        c.rect(8, 11, 23, 29, body)
        for x in range(10, 22, 4):
            c.rect(x, 12, x, 28, shadow(body))
        c.rect(21, 11, 23, 29, shadow(body))
        lid = 8 - bob
        c.rect(6, lid, 25, lid + 2, light(body))
        c.rect(14, lid - 2, 17, lid - 1, shadow(body))
        c.rect(8, 13, 20, 19, body)
        face["hy"] = 16
        draw_head = False

    if draw_head:
        toon(c, float(hx), float(hy), head_rx, head_ry, body)
        if shape == "Bot":
            c.rect(hx - 8, hy - 3, hx + 7, hy + 5, SCREEN)
            for x, y in ((hx - 8, hy - 3), (hx + 7, hy - 3), (hx - 8, hy + 5), (hx + 7, hy + 5)):
                c.set(x, y, body)
            face["led"] = True
        if shape == "Ape" and not sick:
            c.rect(hx - 6, hy - 3, hx + 5, hy - 3, shadow(body))
        if shape == "Serpent":
            c.rect(hx - 1, hy + 5, hx, hy + 5, 0xFF2E97)
            c.set(hx - 2, hy + 6, 0xFF2E97)
            c.set(hx + 1, hy + 6, 0xFF2E97)

    if "FloppyEars" in f:
        ec = acc if shape == "Bot" else shadow(shadow(body))
        toon(c, hx - 10.0, hy + 0.5, 2.6, 5.0, ec)
        toon(c, hx + 10.0, hy + 0.5, 2.6, 5.0, ec)
    if "Headset" in f:
        band = 0x404858
        for x in range(hx - 9, hx + 9):
            t = (x + 0.5 - hx) / 10.5
            y = hy - lround(9.0 * math.sqrt(max(0.0, 1.0 - t * t)))
            c.set(x, y, band)
        c.rect(hx - 11, hy - 2, hx - 9, hy + 2, acc)
        c.rect(hx + 8, hy - 2, hx + 10, hy + 2, acc)
        bline(c, hx - 10, hy + 3, hx - 6, hy + 6, band)
        c.set(hx - 5, hy + 6, 0x39FF14)
    if "Antenna" in f:
        twin = shape in ("Worm", "Mantis", "Crt")
        tip = light(acc) if bob else acc
        base = hy - 8 if shape == "Crt" else hy - 7
        if twin:
            bline(c, hx - 3, base, hx - 6, base - 5, 0x404858)
            bline(c, hx + 2, base, hx + 5, base - 5, 0x404858)
            c.rect(hx - 7, base - 7, hx - 6, base - 6, tip)
            c.rect(hx + 5, base - 7, hx + 6, base - 6, tip)
        else:
            bline(c, hx, base, hx + 3, base - 5, 0x404858)
            c.rect(hx + 3, base - 7, hx + 4, base - 6, tip)
    if "Spikes" in f:
        top = 13 if shape == "Blob" else (8 - bob if shape == "Cube" else hy - 7)
        for x in (hx - 5, hx - 1, hx, hx + 4):
            c.tri(x, top - 5, 1, top, acc)
    if "Bolt" in f:
        bolt(c, hx - 1, hy - 7, acc)
    if has_face:
        draw_face(c, **face)
    if "Rust" in f:
        for x, y in ((9, 22), (20, 25), (12, 27), (22, 14), (7, 9)):
            if c.get(x, y) is not None:
                c.set(x, y, 0x8A4A20)
            if c.get(x + 1, y) is not None:
                c.set(x + 1, y, 0x8A4A20)
    c.outline(INK)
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


# ------------------------------------------------------------------ food icons

def load_food_ops(path):
    """The kFoodArt table in tama_art.cc: one op per line, kOpEnd between icons."""
    text = open(path, encoding="utf-8").read()
    block = text[text.index("kFoodArt[] = {"):]
    block = block[:block.index("};")]
    pat = re.compile(r"\{kOp(\w+), (0x[0-9A-Fa-f]+|0), (-?\d+), (-?\d+), (-?\d+), (-?\d+)\}")
    icons, cur = [], []
    for m in pat.finditer(block):
        op = m.group(1)
        if op == "End":
            icons.append(cur)
            cur = []
        else:
            cur.append((op, int(m.group(2), 16), *(int(m.group(i)) for i in range(3, 7))))
    if len(icons) != 20:
        sys.exit("expected 20 food icons in %s, found %d" % (path, len(icons)))
    return icons


def draw_food(ops):
    c = Canvas(FOOD, FOOD)
    for op, col, a, b, cc, d in ops:
        if op == "Toon":
            toon(c, a / 2.0, b / 2.0, cc / 2.0, d / 2.0, col)
        elif op == "Flat":
            flat(c, a / 2.0, b / 2.0, cc / 2.0, d / 2.0, col)
        elif op == "Hole":
            cx, cy, rx, ry = a / 2.0, b / 2.0, cc / 2.0, d / 2.0
            for y in range(FOOD):
                for x in range(FOOD):
                    dx, dy = (x + 0.5 - cx) / rx, (y + 0.5 - cy) / ry
                    if dx * dx + dy * dy <= 1.0:
                        c.set(x, y, None)
        elif op == "Rect":
            c.rect(a, b, cc, d, col)
        elif op == "Line":
            bline(c, a, b, cc, d, col)
        elif op == "Px":
            c.set(a, b, col)
        elif op == "Tri":
            if d >= b:
                c.tri(a, b, cc, d, col)
            else:  # pointing down
                hgt = max(1, b - d)
                for y in range(d, b + 1):
                    half = cc * (b - y) // hgt
                    c.rect(a - half, y, a + half, y, col)
    c.outline(INK)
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


def preview(path, pets, wears, bgs, foods, wear_base):
    try:
        from PIL import Image
    except ImportError:
        print("(no Pillow: skipping --preview)")
        return
    off = 340  # 140 pets take 12 rows of 36 px
    sheet = Image.new("RGB", (820, 1040 + off), (5, 6, 15))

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
    for n, w in enumerate(wears):  # each wearable on a sample chibi
        x0, y0 = 4 + (n % 15) * 54, 120 + off + (n // 15) * 54
        paste(wear_base, x0, y0, 1)
        paste(w, x0, y0, 1)
    for n, bg in enumerate(bgs):
        paste(bg, (n % 2) * 410, 240 + off + (n // 2) * 120, 1)
    for n, fd in enumerate(foods):
        paste(fd, 4 + (n % 10) * 50, 850 + off + (n // 10) * 46, 2)
    sheet.save(path)
    print("preview:", path)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", help="SD card root (writes <out>/tama/...)")
    ap.add_argument("--data", default=DATA_H, help="path to tama_data.h")
    ap.add_argument("--art", default=ART_CC, help="path to tama_art.cc (food icon table)")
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
        egg, local = divmod(idx, LOCALS)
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
    foods = []
    for i, ops in enumerate(load_food_ops(args.art)):
        fd = draw_food(ops)
        foods.append(fd)
        name = "meal_%02d.bin" % (i + 1) if i < 10 else "snack_%02d.bin" % (i - 9)
        write_bin(os.path.join(root, "food", name), FOOD, FOOD, fd.to_rgb565())
    print("wrote %d pet sheets, %d wearables, %d backgrounds, %d food icons under %s" %
          (len(pets), len(wears), len(bgs), len(foods), root))
    if args.preview:
        # Wearables are drawn around WEAR_ANCHOR, the standard chibi head: preview them on Micro-Bot.
        preview(args.preview, pets, wears, bgs, foods, pets[LOCALS + 1][0])


if __name__ == "__main__":
    main()
