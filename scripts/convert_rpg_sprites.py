#!/usr/bin/env python3
"""Convert your own pixel-art sheets into [ RPG ] SD art (Phase 4A / 4B).

Local-only tool, like tools/convert_tama_sprites.py: it knows layouts, not
any particular artist's sheet. Feed it sheets you made or have the rights to
use. Nothing it reads or writes belongs in the repository: only this script
(and, if you like, your manifest JSON) are committed. The firmware draws its
own procedural art whenever /sdcard/rpg_assets/ is missing or incomplete.

Output (copy <out>/rpg_assets to the card root):
    rpg_assets/index.txt              id=relative/path.bin [left|right]
    rpg_assets/weapons/wpn_NN.bin     24 x 24 weapon icons (NN 00..23)
    rpg_assets/weapons/proj_NN.bin    16 x 16 projectiles (00..15)
    rpg_assets/weapons/fx_exp_blue.bin, fx_exp_org.bin
                                      32 x 32 explosion frames side by side
    rpg_assets/npcs/<id>.bin          96 x 32: idle | walk 0 | walk 1, feet on
                                      the bottom row (npc_medic, npc_merchant,
                                      npc_hazmat, npc_agent, npc_guard,
                                      npc_elder, npc_worker, npc_citizen, bird_00)
    rpg_assets/hero/<id>.bin          n x 32 hero strip (n <= 11 poses), hero_00
                                      or hero_merc / hero_decker / hero_techie /
                                      hero_medtech / hero_scav (Phase 4B)
    rpg_assets/enemies/<id>.bin       96 x 32: idle | step | telegraph for
                                      enemy_00..enemy_05, boss_00, boss_01
Every .bin is "TMA1" + u16 w + u16 h (little-endian) + RGB565 LE pixels with
0xF81F (magenta) transparent. index.txt is merged: running the tool once per
sheet into the same --out accumulates ids (weapon numbers continue).

Layouts (--preset), each a starting point you can adjust with --exclude:
    weapons_scifi     purple background sampled from a corner, credit box
                      bottom-left and header rows skipped
    weapons_fantasy   green background, header text skipped
    weapons_compact   green background, bottom credit text and the large
                      non-weapon figure (bottom-right) skipped
    weapons_scrap     transparent, white or checkerboard background
    npcs_town         cyan background, text labels and the bottom-right
                      credit box skipped; small birds become bird_00
    npcs_civilians    orange background with white divider boxes, bottom-left
                      credit box skipped
    npcs_union        orange background with white divider boxes,
                      bottom-right credit box skipped
    heroes            (Phase 4B) any flat / transparent background: each row of
                      figures becomes one hero strip, up to 11 frames left to
                      right in pose order (idle 0-1, walk 0-3, attack 0-1,
                      dash 0-1, hurt) -> hero/hero_00.bin, or hero_<job>
                      with --ids hero_merc,hero_decker,...
    enemies           (Phase 4B) like NPCs: each row -> a 3-frame strip
                      (idle | step | telegraph) for enemy_00..enemy_05 (the six
                      archetypes) then boss_00 / boss_01 -> enemies/<id>.bin

Slicing (default / --auto):
    Connected components of the foreground (8-connected). Pieces are joined
    only when their PIXELS are close (--merge-gap N empty px between them,
    default 0, at most 3), never because their bounding boxes overlap, so
    diagonal icons packed 1-2 px apart stay separate. 1-2 px specks, text
    labels (rows of thin glyphs) and anything inside an exclusion box are
    dropped. A tiny piece inside a bigger piece's box (a sparkle) joins it;
    for NPCs a small piece just above / below a figure (a hat, a stray foot)
    joins that figure. A piece bigger than one sane sprite (> 192 px, or a
    quarter of the sheet) is a merged sheet: skipped with a warning unless
    --allow-large.
    Bordered presets: the white divider boxes are found first (each 4-
    connected non-white region is one box) and pieces never cross them. Inside
    a box the figures are split on empty columns (vertical projection valleys);
    a run that is still wide and made of several big pieces is split into
    those pieces. A box is never kept as one long strip.
    --grid WxH / --cols N: a uniform grid instead (tight icon sheets in neat
    columns): tile W x H (with --cols alone, square tiles of width
    (sheet - offset + gap) / N - gap), --gap px between tiles, --offset X,Y of
    the first tile, --margin px trimmed inside each tile; each tile's
    foreground box is one sprite, empty tiles are skipped.
    --manifest M.json: explicit boxes instead (no guessing):
        {"preset": "weapons_scifi",            # optional
         "items": [
           {"id": "wpn_00", "box": [x, y, w, h]},
           {"id": "proj_00", "box": [x, y, w, h]},
           {"id": "fx_exp_blue", "frames": [[x, y, w, h], ...]},
           {"id": "npc_medic", "frames": [[x, y, w, h], ...], "face": "left"}
         ]}
    --dump-manifest M.json writes exactly that JSON for what --auto found, so
    you can delete / adjust boxes and re-run with --manifest M.json.

NPC groups (--group): `row` = each row of figures is one character (the old
behaviour), `cell` = each divider box is one character, `auto` (default) =
cell when a bordered sheet has boxes with several figures, else row. A group
of up to 3 figures gives idle, walk 0, walk 1 (fewer repeat idle); a longer
walk strip of n frames gives frames 0, n/4 and 3n/4. Characters are named in
the preset's order (`--ids` overrides: comma list). Frames share one scale per
character and stand on the bottom edge. `--face left|right` records the art's
facing in index.txt (the firmware mirrors with MirrorFor).

Diagnostics: one line per written item (#n, id, source box(es), scale, output
fill size), warnings for wide NPC boxes (w > 3 h), huge boxes (likely a merged
sheet) and outputs under 6 px; outputs under 4 px are not written at all.
--debug-overlay boxes.png draws the numbered kept boxes (green), skipped
pieces (red: text, speck, large, noise; grey: unused NPC frames) and the
exclusion boxes (red) on the original sheet. --preview p.png shows every
output magnified (--zoom, default 4) on a dark checkerboard with its id.

Usage
    python3 scripts/convert_rpg_sprites.py sheet.png --preset npcs_union --out out_sd
    python3 scripts/convert_rpg_sprites.py sheet.png --preset weapons_scrap --out out_sd \\
        --preview p.png --debug-overlay boxes.png --dump-manifest boxes.json
    python3 scripts/convert_rpg_sprites.py sheet.png --preset weapons_scrap --grid 16x16 --gap 2 --out out_sd
    python3 scripts/convert_rpg_sprites.py sheet.png --manifest boxes.json --out out_sd
Needs Pillow (pip install pillow).
"""

import argparse
import json
import os
import re
import struct
import sys

KEY = 0xF81F
WEAPON = 24
PROJ = 16
FX = 32
CELL = 32
NPC_STRIP = 96

SPECK_PX = 2        # pieces of <= this many pixels are noise
MAX_MERGE_GAP = 3
LARGE_SIDE = 192    # a single sprite is never this big: a merged sheet
LARGE_AREA = 0.25   # ... or covers this share of the sheet (and > 64 px)
MIN_FILL = 4        # outputs smaller than this (px) are not written
WARN_FILL = 6       # ... and smaller than this get a warning

HERO_POSES = 11
HERO_IDS = ("hero_00",)
ENEMY_IDS = ("enemy_00", "enemy_01", "enemy_02", "enemy_03", "enemy_04", "enemy_05", "boss_00", "boss_01")
NPC_IDS = ("npc_medic", "npc_merchant", "npc_hazmat", "npc_agent", "npc_guard", "npc_elder", "npc_worker",
           "npc_citizen", "bird_00")

# Exclusion boxes are fractions of the sheet: (x0, y0, x1, y1).
PRESETS = {
    "weapons_scifi": {"kind": "weapons", "bg": "corner", "corner": "tl", "tol": 40,
                      "exclude": [(0.0, 0.0, 1.0, 0.08), (0.0, 0.84, 0.36, 1.0)]},
    "weapons_fantasy": {"kind": "weapons", "bg": "corner", "corner": "br", "tol": 40,
                        "exclude": [(0.0, 0.0, 1.0, 0.08)]},
    "weapons_compact": {"kind": "weapons", "bg": "corner", "corner": "tl", "tol": 40,
                        "exclude": [(0.0, 0.9, 1.0, 1.0), (0.76, 0.55, 1.0, 0.9)]},
    "weapons_scrap": {"kind": "weapons", "bg": "white", "tol": 30, "exclude": []},
    "npcs_town": {"kind": "npcs", "bg": "corner", "corner": "tl", "tol": 40,
                  "exclude": [(0.7, 0.88, 1.0, 1.0)],
                  "ids": ("npc_medic", "npc_merchant", "npc_worker", "npc_citizen", "npc_elder", "bird_00")},
    "npcs_civilians": {"kind": "npcs", "bg": "corner", "corner": "tl", "tol": 40, "borders": True,
                       "exclude": [(0.0, 0.88, 0.36, 1.0)],
                       "ids": ("npc_citizen", "npc_worker", "npc_elder", "npc_merchant", "npc_medic")},
    "npcs_union": {"kind": "npcs", "bg": "corner", "corner": "tl", "tol": 40, "borders": True,
                   "exclude": [(0.64, 0.88, 1.0, 1.0)],
                   "ids": ("npc_guard", "npc_agent", "npc_hazmat", "npc_worker")},
    "heroes": {"kind": "heroes", "bg": "corner", "corner": "tl", "tol": 40, "exclude": [], "ids": HERO_IDS},
    "enemies": {"kind": "enemies", "bg": "corner", "corner": "tl", "tol": 40, "exclude": [], "ids": ENEMY_IDS},
}
FIGURE_KINDS = ("npcs", "heroes", "enemies")

DEFAULT_OPTS = {"merge_gap": None, "grid": None, "cols": None, "gap": 0, "offset": (0, 0), "margin": 0,
                "group": "auto", "allow_large": False}


# ---------------------------------------------------------------- pixels

def load(path):
    from PIL import Image  # local import: tests can feed pixel lists directly
    im = Image.open(path).convert("RGBA")
    w, h = im.size
    flat = getattr(im, "get_flattened_data", None)  # Pillow >= 12.1; getdata() before
    return w, h, list(flat() if flat else im.getdata())


def dist(a, b):
    return abs(a[0] - b[0]) + abs(a[1] - b[1]) + abs(a[2] - b[2])


def near_white(p):
    return p[3] >= 128 and p[0] >= 232 and p[1] >= 232 and p[2] >= 232


def neutral(p):
    return max(p[0], p[1], p[2]) - min(p[0], p[1], p[2]) <= 12


def sample_bg(w, h, px, corner):
    x = 1 if corner in ("tl", "bl") else w - 2
    y = 1 if corner in ("tl", "tr") else h - 2
    return px[y * w + x]


def checker_colors(w, h, px, corner="tl", size=12):
    """The two light neutral colours of a baked-in transparency checkerboard
    (the given corner first, then the others), or [] when there is none."""
    for c in [corner] + [k for k in ("tl", "tr", "bl", "br") if k != corner]:
        found = _checker_at(w, h, px, c, size)
        if found:
            return found
    return []


def _checker_at(w, h, px, corner, size):
    x0 = 0 if corner in ("tl", "bl") else max(0, w - size)
    y0 = 0 if corner in ("tl", "tr") else max(0, h - size)
    cols = []
    for y in range(y0, min(h, y0 + size)):
        for x in range(x0, min(w, x0 + size)):
            p = px[y * w + x]
            if p[3] < 128:
                return []
            if not any(dist(p, c) <= 12 for c in cols):
                cols.append(p)
                if len(cols) > 2:
                    return []
    if len(cols) == 2 and all(neutral(c) and min(c[:3]) >= 120 for c in cols) and dist(cols[0], cols[1]) >= 15:
        return cols
    return []


def excl_rects(w, h, preset, extra_excl=()):
    """Exclusion boxes in pixels (x, y, w, h)."""
    out = []
    for (fx0, fy0, fx1, fy1) in list(preset.get("exclude", ())) + list(extra_excl):
        x0, y0 = max(0, int(fx0 * w)), max(0, int(fy0 * h))
        x1, y1 = min(w, int(round(fx1 * w))), min(h, int(round(fy1 * h)))
        if x1 > x0 and y1 > y0:
            out.append((x0, y0, x1 - x0, y1 - y0))
    return out


def background_mask(w, h, px, preset, extra_excl=()):
    """True where the pixel is background (or excluded). Alpha < 128 (soft
    shadows included) is background; so is a baked-in checkerboard."""
    mode = preset.get("bg", "corner")
    tol = preset.get("tol", 40)
    corner = preset.get("corner", "tl")
    bg = sample_bg(w, h, px, corner) if mode == "corner" else None
    checker = checker_colors(w, h, px, corner if mode == "corner" else "tl")
    borders = preset.get("borders", False)
    mask = [False] * (w * h)
    for i, p in enumerate(px):
        if p[3] < 128:
            mask[i] = True
        elif mode == "white" and near_white(p):
            mask[i] = True
        elif bg is not None and dist(p, bg) <= tol:
            mask[i] = True
        elif borders and near_white(p):
            mask[i] = True
        elif checker and (dist(p, checker[0]) <= 12 or dist(p, checker[1]) <= 12):
            mask[i] = True
    for (x0, y0, rw, rh) in excl_rects(w, h, preset, extra_excl):
        for y in range(y0, y0 + rh):
            row = y * w
            for x in range(x0, x0 + rw):
                mask[row + x] = True
    return mask


# ---------------------------------------------------------------- slicing

def bordered_cells(w, h, px, min_side=6):
    """Divider boxes: each 4-connected region of non-white pixels is one box
    (x, y, w, h), sorted row by row. Boxes inside another box (a sprite's
    white outline enclosing its fill) are dropped."""
    white = bytearray(1 if near_white(p) else 0 for p in px)
    seen = bytearray(w * h)
    found = []
    for start in range(w * h):
        if white[start] or seen[start]:
            continue
        seen[start] = 1
        stack = [start]
        y0, x0 = divmod(start, w)
        x1, y1 = x0, y0
        while stack:
            j = stack.pop()
            jy, jx = divmod(j, w)
            if jx < x0:
                x0 = jx
            elif jx > x1:
                x1 = jx
            if jy > y1:
                y1 = jy
            for k in ((j - 1) if jx > 0 else -1, (j + 1) if jx < w - 1 else -1, j - w, j + w):
                if 0 <= k < w * h and not white[k] and not seen[k]:
                    seen[k] = 1
                    stack.append(k)
        if x1 - x0 + 1 >= min_side and y1 - y0 + 1 >= min_side:
            found.append((x0, y0, x1 - x0 + 1, y1 - y0 + 1))
    cells = [c for c in found
             if not any(o is not c and o[0] <= c[0] and o[1] <= c[1] and c[0] + c[2] <= o[0] + o[2]
                        and c[1] + c[3] <= o[1] + o[3] and o[2] * o[3] > c[2] * c[3] for o in found)]
    return [c[:4] for row in order_rows([c + (0,) for c in cells]) for c in row]


def components(w, h, mask, merge=0, region=None):
    """Bounding boxes (x, y, w, h, count) of 8-connected foreground pieces.
    merge=N also joins pixels with up to N background px between them. This
    is pixel distance: boxes that only overlap are never merged."""
    r = 1 + max(0, min(MAX_MERGE_GAP, int(merge)))
    offs = [(dx, dy) for dy in range(-r, r + 1) for dx in range(-r, r + 1) if dx or dy]
    x0r, y0r, wr, hr = region if region else (0, 0, w, h)
    xe, ye = x0r + wr, y0r + hr
    seen = bytearray(w * h)
    boxes = []
    for y in range(y0r, ye):
        for x in range(x0r, xe):
            i = y * w + x
            if mask[i] or seen[i]:
                continue
            stack = [i]
            seen[i] = 1
            bx0 = bx1 = x
            by0 = by1 = y
            n = 0
            while stack:
                j = stack.pop()
                n += 1
                jy, jx = divmod(j, w)
                if jx < bx0:
                    bx0 = jx
                elif jx > bx1:
                    bx1 = jx
                if jy < by0:
                    by0 = jy
                elif jy > by1:
                    by1 = jy
                for dx, dy in offs:
                    xx, yy = jx + dx, jy + dy
                    if x0r <= xx < xe and y0r <= yy < ye:
                        k = yy * w + xx
                        if not mask[k] and not seen[k]:
                            seen[k] = 1
                            stack.append(k)
            boxes.append((bx0, by0, bx1 - bx0 + 1, by1 - by0 + 1, n))
    return boxes


def union(boxes):
    x0 = min(b[0] for b in boxes)
    y0 = min(b[1] for b in boxes)
    x1 = max(b[0] + b[2] for b in boxes)
    y1 = max(b[1] + b[3] for b in boxes)
    return (x0, y0, x1 - x0, y1 - y0, sum(b[4] for b in boxes))


def is_text(box, max_h=7):
    """Labels: short, wide strips of thin strokes; specks."""
    x, y, bw, bh, n = box
    if bw * bh <= 6:
        return True
    density = n / float(bw * bh)
    return bh <= max_h and bw >= 3 * bh and density < 0.5


def split_text(boxes):
    """(kept, text): single text-like pieces, and lines of >= 3 small glyphs
    (each <= 8 px tall, <= 3 px apart) whose union reads as text."""
    small = [i for i, b in enumerate(boxes) if b[3] <= 8]
    parent = {i: i for i in small}

    def find(i):
        while parent[i] != i:
            parent[i] = parent[parent[i]]
            i = parent[i]
        return i

    for a in range(len(small)):
        A = boxes[small[a]]
        for b in range(a + 1, len(small)):
            B = boxes[small[b]]
            gap = max(B[0] - (A[0] + A[2]), A[0] - (B[0] + B[2]))
            overlap = min(A[1] + A[3], B[1] + B[3]) - max(A[1], B[1])
            if gap <= 3 and overlap >= min(A[3], B[3]) / 2.0:
                parent[find(small[a])] = find(small[b])
    groups = {}
    for i in small:
        groups.setdefault(find(i), []).append(i)
    text = set()
    for members in groups.values():
        if len(members) >= 3 and is_text(union([boxes[i] for i in members]), max_h=8):
            text.update(members)
    for i, b in enumerate(boxes):
        if is_text(b):
            text.add(i)
    return [b for i, b in enumerate(boxes) if i not in text], [b for i, b in enumerate(boxes) if i in text]


def absorb_fragments(boxes, stacked):
    """Join tiny pieces lying inside a bigger piece's box (sparkles, gems)
    and, with `stacked` (NPCs), small pieces just above / below a figure
    (<= 2 px away, mostly within its columns): a hat, a stray foot."""
    boxes = list(boxes)
    changed = True
    while changed:
        changed = False
        for si in sorted(range(len(boxes)), key=lambda i: boxes[i][4]):
            s = boxes[si]
            best, best_gap = None, None
            for hi, H in enumerate(boxes):
                if hi == si or H[4] <= s[4]:
                    continue
                inside = (H[0] <= s[0] and H[1] <= s[1] and s[0] + s[2] <= H[0] + H[2]
                          and s[1] + s[3] <= H[1] + H[3])
                if inside and s[4] <= max(6, H[4] // 20):
                    best = hi
                    break
                if not stacked or s[4] >= 0.35 * H[4]:
                    continue
                cols = min(s[0] + s[2], H[0] + H[2]) - max(s[0], H[0])
                vgap = max(H[1] - (s[1] + s[3]), s[1] - (H[1] + H[3]))
                if cols >= 0.5 * s[2] and 0 <= vgap <= 2 and (best_gap is None or vgap < best_gap):
                    best, best_gap = hi, vgap
            if best is not None:
                boxes[best] = union([boxes[best], s])
                del boxes[si]
                changed = True
                break
    return boxes


def too_large(box, w, h):
    bw, bh = box[2], box[3]
    return max(bw, bh) > LARGE_SIDE or (bw * bh > LARGE_AREA * w * h and max(bw, bh) > 64)


def order_rows(boxes, tol=None):
    """Group boxes into rows (by vertical centre), each row sorted by x."""
    rows = []
    for b in sorted(boxes, key=lambda b: b[1] + b[3] / 2.0):
        cy = b[1] + b[3] / 2.0
        t = tol if tol is not None else max(6, b[3] // 2)
        for r in rows:
            if abs(r["cy"] - cy) <= t:
                r["items"].append(b)
                r["cy"] = sum(i[1] + i[3] / 2.0 for i in r["items"]) / len(r["items"])
                break
        else:
            rows.append({"cy": cy, "items": [b]})
    rows.sort(key=lambda r: r["cy"])
    return [sorted(r["items"], key=lambda b: b[0]) for r in rows]


def grid_boxes(w, h, mask, tile_w, tile_h, gap=0, offset=(0, 0), margin=0, cols=None):
    """One box per non-empty tile of a uniform grid: the tile's foreground
    box, in reading order (a list of rows)."""
    rows = []
    ox, oy = offset
    y = oy
    while tile_w > 0 and tile_h > 0 and y + tile_h <= h:
        row = []
        x, c = ox, 0
        while x + tile_w <= w and (cols is None or c < cols):
            x0, y0 = x + margin, y + margin
            x1, y1 = x + tile_w - margin, y + tile_h - margin
            bx0 = by0 = 1 << 30
            bx1 = by1 = -1
            n = 0
            for yy in range(y0, y1):
                base = yy * w
                for xx in range(x0, x1):
                    if not mask[base + xx]:
                        n += 1
                        bx0, bx1 = min(bx0, xx), max(bx1, xx)
                        by0, by1 = min(by0, yy), max(by1, yy)
            if n > SPECK_PX:
                row.append((bx0, by0, bx1 - bx0 + 1, by1 - by0 + 1, n))
            x += tile_w + gap
            c += 1
        if row:
            rows.append(row)
        y += tile_h + gap
    return rows


def cell_figures(w, h, mask, cell, merge, skipped):
    """Figures inside one divider box: pieces clustered by shared columns
    (vertical projection valleys split them), never the whole strip."""
    parts = components(w, h, mask, merge, region=cell)
    skipped.extend((b, "speck") for b in parts if b[4] <= SPECK_PX)
    parts = [b for b in parts if b[4] > SPECK_PX]
    parts, text = split_text(parts)
    skipped.extend((b, "text") for b in text)
    clusters = []
    for b in sorted(parts, key=lambda b: b[0]):
        if clusters and b[0] < clusters[-1]["x1"]:
            clusters[-1]["parts"].append(b)
            clusters[-1]["x1"] = max(clusters[-1]["x1"], b[0] + b[2])
        else:
            clusters.append({"x1": b[0] + b[2], "parts": [b]})
    figs = []
    for cl in clusters:
        u = union(cl["parts"])
        big = [p for p in cl["parts"] if p[4] >= 0.25 * u[4]]
        if u[2] > 1.5 * u[3] and len(big) >= 2:
            # Frames whose columns overlap: keep the big pieces apart and give
            # each small piece to the nearest one.
            groups = [[p] for p in big]
            for p in cl["parts"]:
                if p in big:
                    continue
                cx = p[0] + p[2] / 2.0
                k = min(range(len(big)), key=lambda i: abs(big[i][0] + big[i][2] / 2.0 - cx))
                groups[k].append(p)
            figs.extend(union(g) for g in groups)
        else:
            figs.append(u)
    if figs:
        top = max(f[4] for f in figs)
        skipped.extend((f, "noise") for f in figs if f[4] < 0.1 * top)
        figs = [f for f in figs if f[4] >= 0.1 * top]
    return sorted(figs, key=lambda b: b[0])


def find_sprites(w, h, px, mask, preset, opts=None, skipped=None):
    """Sprite groups: rows (weapons) or characters (NPCs), each a list of
    boxes (x, y, w, h, count) in reading order. `skipped` collects
    (box, reason) for the debug overlay."""
    opts = dict(DEFAULT_OPTS, **(opts or {}))
    skipped = skipped if skipped is not None else []
    merge = opts["merge_gap"] if opts["merge_gap"] is not None else preset.get("merge_gap", 0)
    npcs = preset["kind"] in FIGURE_KINDS
    if opts["grid"] or opts["cols"]:
        tw, th = opts["grid"] or (None, None)
        if tw is None:
            tw = (w - opts["offset"][0] + opts["gap"]) // opts["cols"] - opts["gap"]
            th = tw
        rows = grid_boxes(w, h, mask, tw, th, opts["gap"], opts["offset"], opts["margin"], opts["cols"])
        return [[b] for row in rows for b in row] if npcs and opts["group"] == "cell" else rows

    def sane(boxes):
        keep = []
        for b in boxes:
            if too_large(b, w, h) and not opts["allow_large"]:
                skipped.append((b, "large"))
            else:
                keep.append(b)
        return keep

    if preset.get("borders"):
        per_cell = [f for f in (sane(cell_figures(w, h, mask, c, merge, skipped)) for c in bordered_cells(w, h, px))
                    if f]
        group = opts["group"]
        if group == "auto":
            group = "cell" if any(len(c) >= 2 for c in per_cell) else "row"
        if group == "cell":
            return per_cell
        return order_rows([f for c in per_cell for f in c])
    boxes = components(w, h, mask, merge)
    skipped.extend((b, "speck") for b in boxes if b[4] <= SPECK_PX)
    boxes = [b for b in boxes if b[4] > SPECK_PX]
    boxes, text = split_text(boxes)
    skipped.extend((b, "text") for b in text)
    rows = order_rows(sane(absorb_fragments(boxes, stacked=npcs)))
    return [[b] for row in rows for b in row] if npcs and opts["group"] == "cell" else rows


def pick_frames(figs):
    """idle, walk 0, walk 1 from a character's figures."""
    n = len(figs)
    if n <= 3:
        return list(figs)
    return [figs[0], figs[n // 4], figs[(3 * n) // 4]]


# ---------------------------------------------------------------- output

def rgb565(p):
    return ((p[0] & 0xF8) << 8) | ((p[1] & 0xFC) << 3) | (p[2] >> 3)


def crop(w, px, mask, box):
    x0, y0, bw, bh = box[:4]
    out = []
    for y in range(y0, y0 + bh):
        row = []
        for x in range(x0, x0 + bw):
            i = y * w + x
            row.append(None if mask[i] else px[i])
        out.append(row)
    return out


def scale_for(bw, bh, size_w, size_h):
    """Largest integer upscale that fits, else a shrink factor (nearest)."""
    if bw <= size_w and bh <= size_h:
        return max(1, min(size_w // bw, size_h // bh)), 1
    d = max((bw + size_w - 1) // size_w, (bh + size_h - 1) // size_h)
    return 1, d


def place(sprite, size_w, size_h, up, down, bottom=False):
    """Scale (nearest) and centre a cropped sprite in a size_w x size_h cell."""
    bh = len(sprite)
    bw = len(sprite[0]) if bh else 0
    sw, sh = (bw * up) // down, (bh * up) // down
    ox = (size_w - sw) // 2
    oy = size_h - sh if bottom else (size_h - sh) // 2
    cell = [KEY] * (size_w * size_h)
    for y in range(sh):
        for x in range(sw):
            p = sprite[(y * down) // up][(x * down) // up]
            if p is None:
                continue
            c = rgb565(p)
            if c == KEY:
                c = 0xF81E  # never the colour key
            cell[(oy + y) * size_w + ox + x] = c
    return cell


def write_bin(path, w, h, pixels):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(b"TMA1" + struct.pack("<HH", w, h))
        f.write(struct.pack("<%dH" % len(pixels), *pixels))


def strip(cells, cell_w, cell_h):
    """Concatenate cells side by side into one row-major strip."""
    out = []
    for y in range(cell_h):
        for c in cells:
            out.extend(c[y * cell_w:(y + 1) * cell_w])
    return out


def read_index(path):
    entries = {}
    if os.path.exists(path):
        with open(path) as f:
            for line in f:
                line = line.strip()
                if not line or line.startswith("#") or "=" not in line:
                    continue
                k, v = line.split("=", 1)
                entries[k.strip()] = v.strip()
    return entries


def write_index(path, entries):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write("# [ RPG ] SD art index (scripts/convert_rpg_sprites.py)\n")
        for k in sorted(entries):
            f.write("%s=%s\n" % (k, entries[k]))


def next_number(entries, prefix, limit):
    used = {int(m.group(1)) for k in entries for m in [re.match(prefix + r"(\d\d)$", k)] if m}
    for n in range(limit):
        if n not in used:
            yield n


def hue_class(sprite):
    """'blue', 'org' or None: the dominant warm / cool colour of a sprite."""
    blue = org = total = 0
    for row in sprite:
        for p in row:
            if p is None:
                continue
            total += 1
            r, g, b = p[0], p[1], p[2]
            if b > r + 40 and b >= g - 20:
                blue += 1
            elif r > b + 60 and r >= g:
                org += 1
    if total == 0:
        return None
    if blue > total * 0.45:
        return "blue"
    if org > total * 0.45:
        return "org"
    return None


def box_text(b):
    return "(%d, %d, %d, %d)" % tuple(b[:4])


class Converter:
    """Writes .bin files + index.txt. Every written item is logged, recorded
    for --dump-manifest (`items`) and for the debug overlay (`kept`)."""

    def __init__(self, out_root, face="right", proj_face="left"):
        self.root = os.path.join(out_root, "rpg_assets")
        self.index_path = os.path.join(self.root, "index.txt")
        self.entries = read_index(self.index_path)
        self.face = face
        # Projectiles are drawn pointing left by default; the firmware mirrors
        # one only when it flies right (sprite_facing.h ProjectileFlip).
        self.proj_face = proj_face
        self.written = []   # (id, rel, w, h)
        self.items = []     # manifest items
        self.kept = []      # (box, number)
        self.skipped = []   # (box, reason)
        self.log = []
        self.warnings = []

    def _warn(self, ident, text):
        self.warnings.append("warning: %s: %s" % (ident, text))

    def _add(self, ident, rel, w, h, pixels, boxes, item, scale, fill, face=None):
        write_bin(os.path.join(self.root, rel), w, h, pixels)
        tail = (" " + face) if face else ""
        self.entries[ident] = rel + tail
        self.written.append((ident, rel, w, h))
        number = len(self.written)
        self.items.append(item)
        self.kept.extend((b, number) for b in boxes)
        up, down = scale
        self.log.append("#%-3d %-13s %s  scale %s  fill %dx%d in %dx%d" % (
            number, ident, " ".join(box_text(b) for b in boxes), ("x%d" % up) if down == 1 else ("1/%d" % down),
            fill[0], fill[1], w, h))
        for b in boxes:
            if too_large(b, 1 << 30, 1 << 30):
                self._warn(ident, "source box %s is huge for one sprite (a merged sheet?)" % box_text(b))

    def _fits(self, ident, boxes, sw, sh, need_h=False):
        """False (and logged) when the output would collapse to garbage."""
        if min(sw, sh) < 1 or max(sw, sh) < MIN_FILL or (need_h and sh < MIN_FILL):
            self.log.append("skip %-13s %s  output %dx%d px is unusable" % (
                ident or "?", " ".join(box_text(b) for b in boxes), sw, sh))
            self.skipped.extend((b, "tiny") for b in boxes)
            return False
        if max(sw, sh) < WARN_FILL or (need_h and sh < WARN_FILL):
            self._warn(ident or "?", "output is only %dx%d px" % (sw, sh))
        return True

    def weapon(self, sprite, ident=None, box=None):
        bh, bw = len(sprite), len(sprite[0])
        box = box or (0, 0, bw, bh)
        up, down = scale_for(bw, bh, WEAPON - 2, WEAPON - 2)
        sw, sh = bw * up // down, bh * up // down
        if not self._fits(ident, [box], sw, sh):
            return False
        if ident is None:
            ident = "wpn_%02d" % next(next_number(self.entries, "wpn_", 24))
        self._add(ident, "weapons/%s.bin" % ident, WEAPON, WEAPON, place(sprite, WEAPON, WEAPON, up, down),
                  [box], {"id": ident, "box": list(box[:4])}, (up, down), (sw, sh))
        return True

    def projectile(self, sprite, ident=None, box=None):
        bh, bw = len(sprite), len(sprite[0])
        box = box or (0, 0, bw, bh)
        up, down = scale_for(bw, bh, PROJ, PROJ)
        sw, sh = bw * up // down, bh * up // down
        if not self._fits(ident, [box], sw, sh):
            return False
        if ident is None:
            ident = "proj_%02d" % next(next_number(self.entries, "proj_", 16))
        self._add(ident, "weapons/%s.bin" % ident, PROJ, PROJ, place(sprite, PROJ, PROJ, up, down),
                  [box], {"id": ident, "box": list(box[:4])}, (up, down), (sw, sh), self.proj_face)
        return True

    def explosion(self, frames, ident, boxes=None):
        frames = frames[:4]
        boxes = (boxes or [(0, 0, len(s[0]), len(s)) for s in frames])[:4]
        cells = []
        fill = (0, 0)
        scale = (1, 1)
        for s in frames:
            up, down = scale_for(len(s[0]), len(s), FX, FX)
            fill = max(fill, (len(s[0]) * up // down, len(s) * up // down))
            scale = (up, down)
            cells.append(place(s, FX, FX, up, down))
        if not cells or not self._fits(ident, boxes, fill[0], fill[1]):
            return False
        self._add(ident, "weapons/%s.bin" % ident, FX * len(cells), FX, strip(cells, FX, FX), boxes,
                  {"id": ident, "frames": [list(b[:4]) for b in boxes]}, scale, fill)
        return True

    def hero(self, frames, ident, boxes=None):
        """Hero strip: up to HERO_POSES 32 x 32 frames (one shared scale, feet
        on the bottom row) -> hero/<id>.bin."""
        frames = frames[:HERO_POSES]
        if not frames:
            return False
        boxes = (boxes or [(0, 0, len(f[0]), len(f)) for f in frames])[:HERO_POSES]
        bw = max(len(f[0]) for f in frames)
        bh = max(len(f) for f in frames)
        up, down = scale_for(bw, bh, CELL, CELL)
        sw, sh = bw * up // down, bh * up // down
        if not self._fits(ident, boxes, sw, sh, need_h=True):
            return False
        cells = [place(f, CELL, CELL, up, down, bottom=True) for f in frames]
        self._add(ident, "hero/%s.bin" % ident, CELL * len(cells), CELL, strip(cells, CELL, CELL), boxes,
                  {"id": ident, "frames": [list(b[:4]) for b in boxes]}, (up, down), (sw, sh), self.face)
        return True

    def npc(self, frames, ident, face=None, boxes=None, folder="npcs"):
        if not frames:
            return False
        boxes = boxes or [(0, 0, len(f[0]), len(f)) for f in frames]
        for b in boxes:
            if b[2] > 3 * b[3]:
                self._warn(ident, "frame box %s is %d x wider than tall (a whole row strip?)" % (
                    box_text(b), b[2] // max(1, b[3])))
        frames = (frames + [frames[0]] * 3)[:3]
        bw = max(len(f[0]) for f in frames)
        bh = max(len(f) for f in frames)
        up, down = scale_for(bw, bh, CELL, CELL)
        sw, sh = bw * up // down, bh * up // down
        if not self._fits(ident, boxes, sw, sh, need_h=True):
            return False
        cells = [place(f, CELL, CELL, up, down, bottom=True) for f in frames]
        item = {"id": ident, "frames": [list(b[:4]) for b in boxes]}
        if face:
            item["face"] = face
        self._add(ident, "%s/%s.bin" % (folder, ident), NPC_STRIP, CELL, strip(cells, CELL, CELL), boxes, item, (up, down),
                  (sw, sh), face or self.face)
        return True

    def save_index(self):
        write_index(self.index_path, self.entries)


def convert_auto(w, h, px, preset, conv, ids=None, extra_excl=(), opts=None):
    mask = background_mask(w, h, px, preset, extra_excl)
    groups = find_sprites(w, h, px, mask, preset, opts, conv.skipped)
    found = sum(len(g) for g in groups)
    if preset["kind"] == "weapons":
        fx = {"blue": [], "org": []}
        for row in groups:
            for b in row:
                s = crop(w, px, mask, b)
                bw, bh = b[2], b[3]
                hue = hue_class(s) if bw >= 26 and bh >= 26 and 0.7 <= bw / float(bh) <= 1.4 else None
                if hue and len(fx[hue]) < 4:
                    fx[hue].append((s, b))
                elif max(bw, bh) <= 12:
                    conv.projectile(s, None, b)
                else:
                    conv.weapon(s, None, b)
        for hue, frames in fx.items():
            if frames:
                conv.explosion([f[0] for f in frames], "fx_exp_" + hue, [f[1] for f in frames])
        return found
    names = list(ids) if ids else list(preset.get("ids", NPC_IDS))
    for i, figs in enumerate(groups):
        if i >= len(names):
            conv.skipped.extend((b, "unused") for b in figs)
            continue
        if preset["kind"] == "heroes":
            chosen = list(figs)[:HERO_POSES]
            conv.skipped.extend((b, "unused") for b in figs if b not in chosen)
            conv.hero([crop(w, px, mask, b) for b in chosen], names[i], boxes=chosen)
            continue
        chosen = pick_frames(figs)
        conv.skipped.extend((b, "unused") for b in figs if b not in chosen)
        conv.npc([crop(w, px, mask, b) for b in chosen], names[i], boxes=chosen,
                 folder="enemies" if preset["kind"] == "enemies" else "npcs")
    return found


def convert_manifest(w, h, px, preset, conv, manifest):
    mask = background_mask(w, h, px, preset)
    n = 0
    for item in manifest.get("items", []):
        ident = item["id"]
        if not re.match(r"^[a-z0-9_]+$", ident):
            raise SystemExit("bad id %r" % ident)
        boxes = [tuple(int(v) for v in b) for b in item.get("frames", [item.get("box")]) if b]
        boxes = [b for b in boxes if b[2] > 0 and b[3] > 0 and b[0] >= 0 and b[1] >= 0
                 and b[0] + b[2] <= w and b[1] + b[3] <= h]
        if not boxes:
            conv.log.append("skip %-13s no valid box inside the %dx%d sheet" % (ident, w, h))
            continue
        frames = [crop(w, px, mask, b) for b in boxes]
        n += len(frames)
        if ident.startswith("wpn_"):
            conv.weapon(frames[0], ident, boxes[0])
        elif ident.startswith("proj_"):
            conv.projectile(frames[0], ident, boxes[0])
        elif ident.startswith("fx_exp_"):
            conv.explosion(frames, ident, boxes)
        elif ident.startswith("hero_"):
            conv.hero(frames, ident, boxes)
        elif ident.startswith("enemy_") or ident.startswith("boss_"):
            conv.npc(frames, ident, item.get("face"), boxes, folder="enemies")
        else:
            conv.npc(frames, ident, item.get("face"), boxes)
    return n


def dump_manifest(path, conv, preset_name):
    with open(path, "w") as f:
        json.dump({"preset": preset_name, "items": conv.items}, f, indent=1)
        f.write("\n")


# ---------------------------------------------------------------- previews

def _checker(w, h, a=(22, 22, 30), b=(34, 34, 46), sq=8):
    from PIL import Image
    im = Image.new("RGB", (w, h), a)
    px = im.load()
    for y in range(h):
        for x in range(w):
            if ((x // sq) + (y // sq)) & 1:
                px[x, y] = b
    return im


def _rgb(c):
    return (((c >> 11) & 31) * 255 // 31, ((c >> 5) & 63) * 255 // 63, (c & 31) * 255 // 31)


def preview(path, conv, zoom=4, max_width=1024):
    """Every written .bin magnified on a dark checkerboard, labelled with its
    id; rows packed tight (no empty strip to the right)."""
    from PIL import Image, ImageDraw
    blocks = []
    for ident, rel, w, h in conv.written:
        with open(os.path.join(conv.root, rel), "rb") as f:
            data = f.read()[8:]
        px = struct.unpack("<%dH" % (w * h), data)
        tile = _checker(w * zoom, h * zoom, sq=2 * zoom)
        art = Image.new("RGBA", (w, h))
        art.putdata([(0, 0, 0, 0) if c == KEY else _rgb(c) + (255,) for c in px])
        art = art.resize((w * zoom, h * zoom), Image.NEAREST)
        tile.paste(art, (0, 0), art)
        label_w = int(ImageDraw.Draw(tile).textlength(ident)) + 2
        blocks.append((ident, tile, max(tile.width, label_w), tile.height + 12))
    if not blocks:
        return
    pad = 6
    limit = max(max_width, max(b[2] for b in blocks) + 2 * pad)
    x = y = pad
    row_h = right = 0
    pos = []
    for _, _, bw, bh in blocks:
        if x > pad and x + bw + pad > limit:
            x, y, row_h = pad, y + row_h + pad, 0
        pos.append((x, y))
        x += bw + pad
        right = max(right, x)
        row_h = max(row_h, bh)
    sheet = Image.new("RGB", (right, y + row_h + pad), (10, 10, 16))
    draw = ImageDraw.Draw(sheet)
    for (ident, tile, _, _), (bx, by) in zip(blocks, pos):
        draw.text((bx, by), ident, fill=(120, 240, 255))
        sheet.paste(tile, (bx, by + 12))
    sheet.save(path)


def debug_overlay(path, w, h, px, conv, rects):
    """The original sheet with numbered kept boxes (green), skipped pieces
    (red; unused NPC frames grey) and exclusion boxes (red)."""
    from PIL import Image, ImageDraw
    s = 2 if max(w, h) <= 1200 else 1
    art = Image.new("RGBA", (w, h))
    art.putdata([tuple(p) for p in px])
    base = _checker(w, h, a=(200, 200, 200), b=(230, 230, 230), sq=8)
    base.paste(art, (0, 0), art)
    base = base.resize((w * s, h * s), Image.NEAREST)
    draw = ImageDraw.Draw(base)

    def rect(b, colour):
        draw.rectangle([b[0] * s, b[1] * s, (b[0] + b[2]) * s - 1, (b[1] + b[3]) * s - 1], outline=colour)

    for r in rects:
        rect(r, (255, 40, 40))
        x0, y0, x1, y1 = r[0] * s, r[1] * s, (r[0] + r[2]) * s - 1, (r[1] + r[3]) * s - 1
        draw.line([x0, y0, x1, y1], fill=(255, 40, 40))  # crossed out: excluded
        draw.line([x0, y1, x1, y0], fill=(255, 40, 40))
    for b, reason in conv.skipped:
        rect(b, (150, 150, 150) if reason == "unused" else (255, 60, 60))
        draw.text((b[0] * s + 1, (b[1] + b[3]) * s), reason[0], fill=(255, 60, 60))
    for b, number in conv.kept:
        rect(b, (0, 220, 90))
        draw.text((b[0] * s + 1, b[1] * s + 1), str(number), fill=(0, 255, 120))
    base.save(path)


# ---------------------------------------------------------------- CLI

def parse_box(text):
    parts = [float(v) for v in text.split(",")]
    if len(parts) != 4:
        raise argparse.ArgumentTypeError("--exclude wants x0,y0,x1,y1 (fractions 0..1)")
    return tuple(parts)


def parse_size(text):
    m = re.match(r"^(\d+)[xX](\d+)$", text)
    if not m or int(m.group(1)) <= 0 or int(m.group(2)) <= 0:
        raise argparse.ArgumentTypeError("--grid wants WxH, e.g. 16x16")
    return int(m.group(1)), int(m.group(2))


def parse_xy(text):
    m = re.match(r"^(\d+),(\d+)$", text)
    if not m:
        raise argparse.ArgumentTypeError("--offset wants X,Y")
    return int(m.group(1)), int(m.group(2))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("sheet")
    ap.add_argument("--preset", choices=sorted(PRESETS))
    ap.add_argument("--manifest", help="explicit boxes (JSON) instead of auto slicing")
    ap.add_argument("--auto", action="store_true", help="auto slicing (the default without --manifest)")
    ap.add_argument("--out", default="out_sd")
    ap.add_argument("--ids", help="NPC ids for the detected characters, comma separated")
    ap.add_argument("--face", choices=("left", "right"), default="right", help="facing of the NPC art")
    ap.add_argument("--proj-face", choices=("left", "right"), default="left",
                    help="which way the projectile art points (default left, written to index.txt)")
    ap.add_argument("--exclude", type=parse_box, action="append", default=[], help="extra skip box x0,y0,x1,y1")
    ap.add_argument("--merge-gap", type=int, default=None,
                    help="join pieces up to N empty px apart (default 0; 1 only for broken-up sprites; max 3)")
    ap.add_argument("--grid", type=parse_size, help="uniform grid tiles WxH instead of connected components")
    ap.add_argument("--cols", type=int, help="uniform grid with N columns (square tiles unless --grid)")
    ap.add_argument("--gap", type=int, default=0, help="grid: px between tiles")
    ap.add_argument("--offset", type=parse_xy, default=(0, 0), help="grid: X,Y of the first tile")
    ap.add_argument("--margin", type=int, default=0, help="grid: px trimmed inside each tile")
    ap.add_argument("--group", choices=("auto", "row", "cell"), default="auto",
                    help="NPCs: one character per row of figures or per divider box")
    ap.add_argument("--allow-large", action="store_true", help="keep pieces bigger than one sane sprite")
    ap.add_argument("--preview", help="PNG of every output, magnified and labelled")
    ap.add_argument("--zoom", type=int, default=4, help="preview magnification (default 4)")
    ap.add_argument("--debug-overlay", help="PNG of the sheet with numbered kept / skipped boxes")
    ap.add_argument("--dump-manifest", help="write the boxes used as a manifest JSON")
    args = ap.parse_args(argv)
    if args.merge_gap is not None and not 0 <= args.merge_gap <= MAX_MERGE_GAP:
        ap.error("--merge-gap must be 0..%d" % MAX_MERGE_GAP)
    if args.cols is not None and args.cols <= 0:
        ap.error("--cols must be positive")
    manifest = None
    if args.manifest:
        with open(args.manifest) as f:
            manifest = json.load(f)
    name = args.preset or (manifest or {}).get("preset")
    if name is None:
        ap.error("--preset (or a manifest with \"preset\") is required")
    if name not in PRESETS:
        ap.error("unknown preset %r" % name)
    preset = PRESETS[name]
    w, h, px = load(args.sheet)
    conv = Converter(args.out, args.face, args.proj_face)
    if manifest is not None and not args.auto:
        n = convert_manifest(w, h, px, preset, conv, manifest)
    else:
        ids = [s.strip() for s in args.ids.split(",")] if args.ids else None
        opts = {"merge_gap": args.merge_gap, "grid": args.grid, "cols": args.cols, "gap": args.gap,
                "offset": args.offset, "margin": args.margin, "group": args.group,
                "allow_large": args.allow_large}
        n = convert_auto(w, h, px, preset, conv, ids, args.exclude, opts)
    conv.save_index()
    for line in conv.log:
        print(line)
    large = [b for b, r in conv.skipped if r == "large"]
    for b in large:
        print("warning: skipped %s: bigger than one sprite (merged sheet?); --allow-large keeps it" % box_text(b))
    for line in conv.warnings:
        print(line)
    print("%s: %d sprite(s) found, %d file(s) written to %s" % (args.sheet, n, len(conv.written), conv.root))
    if args.preview:
        preview(args.preview, conv, max(1, args.zoom))
    if args.debug_overlay:
        rects = [] if (manifest is not None and not args.auto) else excl_rects(w, h, preset, args.exclude)
        debug_overlay(args.debug_overlay, w, h, px, conv, rects)
    if args.dump_manifest:
        dump_manifest(args.dump_manifest, conv, name)
    return 0


if __name__ == "__main__":
    sys.exit(main())
