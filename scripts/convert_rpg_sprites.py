#!/usr/bin/env python3
"""Convert your own pixel-art sheets into [ RPG ] SD art (Phase 4A).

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
Every .bin is "TMA1" + u16 w + u16 h (little-endian) + RGB565 LE pixels with
0xF81F (magenta) transparent. index.txt is merged: running the tool once per
sheet into the same --out accumulates ids (weapon numbers continue).

Layouts (--preset), each a starting point you can adjust with --exclude:
    weapons_scifi     purple background sampled from a corner, credit box
                      bottom-left and header rows skipped
    weapons_fantasy   green background, 6-column grid + bottom bonus block,
                      header text skipped
    weapons_compact   green background, bottom credit text and the large
                      non-weapon figure (bottom-right) skipped
    weapons_scrap     transparent or white background, 8-column grid
    npcs_town         cyan background, text labels and the bottom-right
                      credit box skipped; small birds become bird_00
    npcs_civilians    orange background with white grid borders (bordered
                      cells detected), bottom-left credit box skipped
    npcs_union        orange background with white grid, bottom-right credit
                      box skipped

Slicing:
    default / --auto  connected components on the foreground mask (pieces a
                      few px apart are merged), text-like strips (short, wide,
                      thin strokes) and anything inside an exclusion box are
                      dropped. Bordered presets cut the white grid first.
    --manifest M.json explicit boxes instead (no guessing):
        {"preset": "weapons_scifi",            # optional
         "items": [
           {"id": "wpn_00", "box": [x, y, w, h]},
           {"id": "proj_00", "box": [x, y, w, h]},
           {"id": "fx_exp_blue", "frames": [[x, y, w, h], ...]},
           {"id": "npc_medic", "frames": [[x, y, w, h], ...], "face": "left"}
         ]}
NPC rows: in auto mode each detected row of figures is one character (its
first three figures = idle, walk 0, walk 1; fewer repeat idle), named in the
preset's order (`--ids` overrides: comma list). Frames share one scale per
character and stand on the bottom edge. `--face left|right` records the art's
facing in index.txt (the firmware mirrors with MirrorFor).

Usage
    python3 scripts/convert_rpg_sprites.py sheet.png --preset npcs_union --out out_sd
    python3 scripts/convert_rpg_sprites.py sheet.png --preset weapons_scrap --out out_sd --preview p.png
    python3 scripts/convert_rpg_sprites.py sheet.png --manifest my_boxes.json --out out_sd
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

NPC_IDS = ("npc_medic", "npc_merchant", "npc_hazmat", "npc_agent", "npc_guard", "npc_elder", "npc_worker",
           "npc_citizen", "bird_00")

# Exclusion boxes are fractions of the sheet: (x0, y0, x1, y1).
PRESETS = {
    "weapons_scifi": {"kind": "weapons", "bg": "corner", "corner": "tl", "tol": 40,
                      "exclude": [(0.0, 0.0, 1.0, 0.08), (0.0, 0.84, 0.36, 1.0)]},
    "weapons_fantasy": {"kind": "weapons", "bg": "corner", "corner": "br", "tol": 40, "columns": 6,
                        "exclude": [(0.0, 0.0, 1.0, 0.08)]},
    "weapons_compact": {"kind": "weapons", "bg": "corner", "corner": "tl", "tol": 40,
                        "exclude": [(0.0, 0.9, 1.0, 1.0), (0.76, 0.55, 1.0, 0.9)]},
    "weapons_scrap": {"kind": "weapons", "bg": "white", "tol": 30, "columns": 8, "exclude": []},
    "npcs_town": {"kind": "npcs", "bg": "corner", "corner": "tl", "tol": 40,
                  "exclude": [(0.7, 0.88, 1.0, 1.0)],
                  "ids": ("npc_medic", "npc_merchant", "npc_worker", "npc_citizen", "npc_elder", "bird_00")},
    "npcs_civilians": {"kind": "npcs", "bg": "corner", "corner": "tl", "tol": 40, "borders": True,
                       "exclude": [(0.0, 0.88, 0.36, 1.0)],
                       "ids": ("npc_citizen", "npc_worker", "npc_elder", "npc_merchant", "npc_medic")},
    "npcs_union": {"kind": "npcs", "bg": "corner", "corner": "tl", "tol": 40, "borders": True,
                   "exclude": [(0.64, 0.88, 1.0, 1.0)],
                   "ids": ("npc_guard", "npc_agent", "npc_hazmat", "npc_worker")},
}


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


def sample_bg(w, h, px, corner):
    x = 1 if corner in ("tl", "bl") else w - 2
    y = 1 if corner in ("tl", "tr") else h - 2
    return px[y * w + x]


def background_mask(w, h, px, preset, extra_excl=()):
    """True where the pixel is background (or excluded)."""
    mode = preset.get("bg", "corner")
    tol = preset.get("tol", 40)
    bg = sample_bg(w, h, px, preset.get("corner", "tl")) if mode == "corner" else None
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
    for (fx0, fy0, fx1, fy1) in list(preset.get("exclude", ())) + list(extra_excl):
        x0, y0 = int(fx0 * w), int(fy0 * h)
        x1, y1 = int(round(fx1 * w)), int(round(fy1 * h))
        for y in range(max(0, y0), min(h, y1)):
            row = y * w
            for x in range(max(0, x0), min(w, x1)):
                mask[row + x] = True
    return mask


# ---------------------------------------------------------------- slicing

def white_lines(w, h, px, axis):
    """Indices of rows (axis 'y') or columns (axis 'x') that are >= 85 % near-white."""
    out = []
    if axis == "y":
        for y in range(h):
            n = sum(1 for x in range(w) if near_white(px[y * w + x]))
            if n >= 0.85 * w:
                out.append(y)
    else:
        for x in range(w):
            n = sum(1 for y in range(h) if near_white(px[y * w + x]))
            if n >= 0.85 * h:
                out.append(x)
    return out


def spans_between(lines, total):
    """Gaps between grid lines (cells), at least 6 px wide."""
    spans, start = [], 0
    for v in lines + [total]:
        if v - start >= 6:
            spans.append((start, v))
        start = v + 1
    return spans


def bordered_cells(w, h, px):
    rows = spans_between(white_lines(w, h, px, "y"), h)
    cols = spans_between(white_lines(w, h, px, "x"), w)
    return [(c0, r0, c1 - c0, r1 - r0) for (r0, r1) in rows for (c0, c1) in cols]


def components(w, h, mask, merge=2, region=None):
    """Bounding boxes (x, y, w, h, count) of 8-connected foreground pieces,
    then boxes closer than `merge` px are merged."""
    x0r, y0r, wr, hr = region if region else (0, 0, w, h)
    seen = bytearray(w * h)
    boxes = []
    for y in range(y0r, y0r + hr):
        for x in range(x0r, x0r + wr):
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
                bx0, bx1, by0, by1 = min(bx0, jx), max(bx1, jx), min(by0, jy), max(by1, jy)
                for dy in (-1, 0, 1):
                    yy = jy + dy
                    if yy < y0r or yy >= y0r + hr:
                        continue
                    for dx in (-1, 0, 1):
                        xx = jx + dx
                        if xx < x0r or xx >= x0r + wr:
                            continue
                        k = yy * w + xx
                        if not mask[k] and not seen[k]:
                            seen[k] = 1
                            stack.append(k)
            boxes.append([bx0, by0, bx1, by1, n])
    changed = True
    while changed:
        changed = False
        for a in range(len(boxes)):
            for b in range(a + 1, len(boxes)):
                A, B = boxes[a], boxes[b]
                if A[0] - merge <= B[2] and B[0] - merge <= A[2] and A[1] - merge <= B[3] and B[1] - merge <= A[3]:
                    boxes[a] = [min(A[0], B[0]), min(A[1], B[1]), max(A[2], B[2]), max(A[3], B[3]), A[4] + B[4]]
                    del boxes[b]
                    changed = True
                    break
            if changed:
                break
    return [(b[0], b[1], b[2] - b[0] + 1, b[3] - b[1] + 1, b[4]) for b in boxes]


def is_text(box):
    """Labels: short, wide strips of thin strokes; specks."""
    x, y, bw, bh, n = box
    if bw * bh <= 6:
        return True
    density = n / float(bw * bh)
    return bh <= 7 and bw >= 3 * bh and density < 0.5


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


def find_sprites(w, h, px, mask, preset):
    if preset.get("borders"):
        out = []
        for cell in bordered_cells(w, h, px):
            parts = [b for b in components(w, h, mask, merge=3, region=cell) if not is_text(b)]
            if parts:
                x0 = min(b[0] for b in parts)
                y0 = min(b[1] for b in parts)
                x1 = max(b[0] + b[2] for b in parts)
                y1 = max(b[1] + b[3] for b in parts)
                out.append((x0, y0, x1 - x0, y1 - y0, sum(b[4] for b in parts)))
        return out
    return [b for b in components(w, h, mask, merge=2) if not is_text(b)]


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


class Converter:
    def __init__(self, out_root, face="right"):
        self.root = os.path.join(out_root, "rpg_assets")
        self.index_path = os.path.join(self.root, "index.txt")
        self.entries = read_index(self.index_path)
        self.face = face
        self.written = []

    def _add(self, ident, rel, w, h, pixels, face=None):
        write_bin(os.path.join(self.root, rel), w, h, pixels)
        tail = (" " + face) if face else ""
        self.entries[ident] = rel + tail
        self.written.append((ident, rel, w, h))

    def weapon(self, sprite, ident=None):
        if ident is None:
            ident = "wpn_%02d" % next(next_number(self.entries, "wpn_", 24))
        bh, bw = len(sprite), len(sprite[0])
        up, down = scale_for(bw, bh, WEAPON - 2, WEAPON - 2)
        self._add(ident, "weapons/%s.bin" % ident, WEAPON, WEAPON, place(sprite, WEAPON, WEAPON, up, down))

    def projectile(self, sprite, ident=None):
        if ident is None:
            ident = "proj_%02d" % next(next_number(self.entries, "proj_", 16))
        bh, bw = len(sprite), len(sprite[0])
        up, down = scale_for(bw, bh, PROJ, PROJ)
        self._add(ident, "weapons/%s.bin" % ident, PROJ, PROJ, place(sprite, PROJ, PROJ, up, down))

    def explosion(self, frames, ident):
        cells = []
        for s in frames[:4]:
            up, down = scale_for(len(s[0]), len(s), FX, FX)
            cells.append(place(s, FX, FX, up, down))
        self._add(ident, "weapons/%s.bin" % ident, FX * len(cells), FX, strip(cells, FX, FX))

    def npc(self, frames, ident, face=None):
        frames = (frames + [frames[0]] * 3)[:3] if frames else []
        if not frames:
            return
        bw = max(len(f[0]) for f in frames)
        bh = max(len(f) for f in frames)
        up, down = scale_for(bw, bh, CELL, CELL)
        cells = [place(f, CELL, CELL, up, down, bottom=True) for f in frames]
        self._add(ident, "npcs/%s.bin" % ident, NPC_STRIP, CELL, strip(cells, CELL, CELL), face or self.face)

    def save_index(self):
        write_index(self.index_path, self.entries)


def convert_auto(w, h, px, preset, conv, ids=None, extra_excl=()):
    mask = background_mask(w, h, px, preset, extra_excl)
    boxes = find_sprites(w, h, px, mask, preset)
    if preset["kind"] == "weapons":
        fx = {"blue": [], "org": []}
        for row in order_rows(boxes):
            for b in row:
                s = crop(w, px, mask, b)
                bw, bh = b[2], b[3]
                hue = hue_class(s) if bw >= 26 and bh >= 26 and 0.7 <= bw / float(bh) <= 1.4 else None
                if hue and len(fx[hue]) < 4:
                    fx[hue].append(s)
                elif max(bw, bh) <= 12:
                    conv.projectile(s)
                else:
                    conv.weapon(s)
        for hue, frames in fx.items():
            if frames:
                conv.explosion(frames, "fx_exp_" + hue)
        return len(boxes)
    names = list(ids) if ids else list(preset.get("ids", NPC_IDS))
    rows = order_rows(boxes)
    for row, name in zip(rows, names):
        conv.npc([crop(w, px, mask, b) for b in row[:3]], name)
    return len(boxes)


def convert_manifest(w, h, px, preset, conv, manifest):
    mask = background_mask(w, h, px, preset)
    n = 0
    for item in manifest.get("items", []):
        ident = item["id"]
        if not re.match(r"^[a-z0-9_]+$", ident):
            raise SystemExit("bad id %r" % ident)
        frames = [crop(w, px, mask, tuple(b)) for b in item.get("frames", [item.get("box")]) if b]
        if not frames:
            continue
        n += len(frames)
        if ident.startswith("wpn_"):
            conv.weapon(frames[0], ident)
        elif ident.startswith("proj_"):
            conv.projectile(frames[0], ident)
        elif ident.startswith("fx_exp_"):
            conv.explosion(frames, ident)
        else:
            conv.npc(frames, ident, item.get("face"))
    return n


def preview(path, conv):
    from PIL import Image
    tiles = []
    for ident, rel, w, h in conv.written:
        with open(os.path.join(conv.root, rel), "rb") as f:
            data = f.read()[8:]
        px = struct.unpack("<%dH" % (w * h), data)
        im = Image.new("RGB", (w, h), (20, 20, 30))
        im.putdata([(20, 20, 30) if c == KEY else (((c >> 11) & 31) * 255 // 31, ((c >> 5) & 63) * 255 // 63,
                                                    (c & 31) * 255 // 31) for c in px])
        tiles.append(im.resize((w * 2, h * 2), Image.NEAREST))
    if not tiles:
        return
    width = 640
    x = y = row_h = 0
    pos = []
    for t in tiles:
        if x + t.width > width:
            x, y, row_h = 0, y + row_h + 4, 0
        pos.append((x, y))
        x += t.width + 4
        row_h = max(row_h, t.height)
    sheet = Image.new("RGB", (width, y + row_h), (10, 10, 16))
    for t, p in zip(tiles, pos):
        sheet.paste(t, p)
    sheet.save(path)


def parse_box(text):
    parts = [float(v) for v in text.split(",")]
    if len(parts) != 4:
        raise argparse.ArgumentTypeError("--exclude wants x0,y0,x1,y1 (fractions 0..1)")
    return tuple(parts)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("sheet")
    ap.add_argument("--preset", choices=sorted(PRESETS))
    ap.add_argument("--manifest")
    ap.add_argument("--auto", action="store_true", help="connected-component slicing (the default without --manifest)")
    ap.add_argument("--out", default="out_sd")
    ap.add_argument("--ids", help="NPC ids for the detected rows, comma separated")
    ap.add_argument("--face", choices=("left", "right"), default="right", help="facing of the NPC art")
    ap.add_argument("--exclude", type=parse_box, action="append", default=[], help="extra skip box x0,y0,x1,y1")
    ap.add_argument("--preview")
    args = ap.parse_args(argv)
    manifest = None
    if args.manifest:
        with open(args.manifest) as f:
            manifest = json.load(f)
    name = args.preset or (manifest or {}).get("preset")
    if name is None:
        ap.error("--preset (or a manifest with \"preset\") is required")
    preset = PRESETS[name]
    w, h, px = load(args.sheet)
    conv = Converter(args.out, args.face)
    if manifest is not None and not args.auto:
        n = convert_manifest(w, h, px, preset, conv, manifest)
    else:
        ids = [s.strip() for s in args.ids.split(",")] if args.ids else None
        n = convert_auto(w, h, px, preset, conv, ids, args.exclude)
    conv.save_index()
    print("%s: %d sprite(s) found, %d file(s) written to %s" % (args.sheet, n, len(conv.written), conv.root))
    if args.preview:
        preview(args.preview, conv)
    return 0


if __name__ == "__main__":
    sys.exit(main())
