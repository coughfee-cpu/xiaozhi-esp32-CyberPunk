#!/usr/bin/env python3
"""Convert a magenta-grid pixel-art sprite sheet into [ TAMA ] frame sets.

Generic, local tool: it knows nothing about any particular sheet. You supply
your own art (sheets you made or have the rights to use) plus a row map that
says which firmware species each sheet row becomes. Nothing it reads or
writes belongs in the repository.

Sheet layout it understands
    Cells separated by 1 px (or wider) grid lines of pure magenta #FF00FF,
    usually with a magenta margin around the grid that may hold text labels.
    One row per character, one column per pose. The grid is found
    automatically: the longest run of equally sized, equally spaced
    non-magenta cell columns, then the same for rows inside those columns.
    `--grid X,Y,CELL_W,CELL_H,PITCH_X,PITCH_Y,COLS,ROWS` overrides it.

Columns (poses), left to right by default
    idle_0 idle_1 eat_0 eat_1 sleep_0 sleep_1 refuse happy angry hurt_0 hurt_1
    attack, then optional sad (13 columns), cutin (14), sick_0 / sick_1
    (15-16) and angry_0 / angry_1 (17-18). A sick pet shows hurt_0 / hurt_1,
    else sick_0 / sick_1, else idle with a distress cue. In an enemy
    encounter (wild foe, fight intro, shot meter) the pet shows angry.bin,
    else angry_0 / angry_1, else idle, else attack.
    `--columns` gives another order (comma list of those names, or "skip").

Each cell: the background (white / near-white, transparent or magenta pixels
connected to the cell's border; enclosed whites such as eyes stay) becomes
transparent; every frame of a row is cropped to the row's common bounding box,
scaled by the largest integer factor that fits 32 x 32 (nearest neighbour;
shrunk to fit if larger), centred horizontally and stood on the bottom edge.
The firmware sprites face right. Hand-made vpet-style sheets usually face left,
so `--face left` is the default (frames are mirrored to face right); pass
`--face right` for a sheet that already faces right. Every folder also gets a
facing.txt ("right"): the firmware mirrors frame sets without one as facing
left (sets converted before facing.txt existed kept the sheet's direction).

Output (copy to the card root):
    <out>/tama_sprites/<species_id>/<pose>.bin
    "TMA1" + u16 32 + u16 32 (little-endian) + 32 x 32 RGB565 LE, 0xF81F
    transparent (same format as tools/tama_assets.py). species_id is
    egg<E>_<NN>: egg line 1..7, species slot 00..19 (see the board README).
    <out>/tama_sprites/<species_id>/pack.bin   (all of the above in one file,
    "TPK1" + u16 32 + u16 32 + u32 pose mask + frames [+ 16 x 16 shot]; the
    firmware reads it with one open instead of up to 19; --no-pack skips it,
    --repack DIR rewrites it for folders made by hand or by older versions)
Empty cells are skipped; any missing pose falls back to the idle frame (or
the built-in art) on the device.

Row map (`--map`): a text file, one "ROW SPECIES_ID" per line (ROW counts
from 0 among the detected cell rows; '#' starts a comment), e.g.
    0 egg3_01
    1 egg3_13
    2 egg3_02
or `--rows egg3_01,egg3_13,egg3_02,...` for consecutive rows.

Usage
    python3 tools/convert_tama_sprites.py sheet.png --show-grid
    python3 tools/convert_tama_sprites.py sheet.png --map rows.txt --out out_sd
    python3 tools/convert_tama_sprites.py sheet.png --rows egg5_01,egg5_13 --out out_sd --preview p.png
Needs Pillow to read PNG files (pip install pillow).
"""

import argparse
import os
import re
import struct
import sys

SPRITE = 32
KEY = 0xF81F
POSES = ["idle_0", "idle_1", "eat_0", "eat_1", "sleep_0", "sleep_1", "refuse", "happy", "angry", "hurt_0",
         "hurt_1", "attack", "sad", "cutin", "sick_0", "sick_1", "angry_0", "angry_1"]
EGGS = 7
LOCALS = 20
SPECIES_RE = re.compile(r"^egg([1-7])_(\d\d)$")


class Pixels:
    """Minimal RGBA image: rows of (r, g, b, a) tuples."""

    def __init__(self, width, height, rows):
        self.width, self.height, self.rows = width, height, rows

    @staticmethod
    def from_pil(img):
        img = img.convert("RGBA")
        w, h = img.size
        data = list(img.get_flattened_data() if hasattr(img, "get_flattened_data") else img.getdata())
        return Pixels(w, h, [data[y * w:(y + 1) * w] for y in range(h)])

    def get(self, x, y):
        return self.rows[y][x]


def is_magenta(p):
    r, g, b, a = p
    return a >= 128 and r >= 200 and g <= 70 and b >= 200


def is_background(p):
    r, g, b, a = p
    return a < 128 or is_magenta(p) or (r >= 235 and g >= 235 and b >= 235)


# ------------------------------------------------------------------ grid detection

def _runs(profile):
    """[(start, length)] of consecutive True entries."""
    out, start = [], None
    for i, v in enumerate(profile + [False]):
        if v and start is None:
            start = i
        elif not v and start is not None:
            out.append((start, i - start))
            start = None
    return out


def _regular_chain(runs, min_count=2):
    """Longest chain of runs with the same length and the same pitch.

    Returns (first_start, cell, pitch, count) or None."""
    best = None
    for i in range(len(runs)):
        for j in range(i + 1, len(runs)):
            cell = runs[i][1]
            if runs[j][1] != cell:
                continue
            pitch = runs[j][0] - runs[i][0]
            if pitch <= cell:
                continue
            count, pos, k = 1, runs[i][0], i + 1
            while True:
                pos += pitch
                match = next((r for r in runs[k:] if r[0] == pos and r[1] == cell), None)
                if match is None:
                    break
                count += 1
                k = runs.index(match) + 1
            # Prefer more cells, then bigger cells (text glyphs are small).
            key = (count, cell)
            if count >= min_count and (best is None or key > (best[3], best[1])):
                best = (runs[i][0], cell, pitch, count)
        if best is not None and best[3] >= len(runs) - i:
            break
    return best


def _cells(magenta_profile):
    """True for columns (or rows) inside cells. A grid line is magenta along
    (most of) the grid; a cell column only where it crosses the other lines,
    so anything under half the busiest line's count is a cell. Cells may be
    white or transparent: only the magenta lines matter."""
    peak = max(magenta_profile) if magenta_profile else 0
    return [v < peak // 2 for v in magenta_profile] if peak else [False] * len(magenta_profile)


def _trim(runs, total):
    """Drop runs touching the image edge (margins, not cells)."""
    return [r for r in runs if r[0] > 0 and r[0] + r[1] < total]


def detect_grid(px):
    """(x0, y0, cell_w, cell_h, pitch_x, pitch_y, cols, rows) of the cell grid."""
    cols_profile = [sum(is_magenta(px.get(x, y)) for y in range(px.height)) for x in range(px.width)]
    col = _regular_chain(_trim(_runs(_cells(cols_profile)), px.width))
    if col is None:
        raise ValueError("no regular magenta grid columns found (use --grid)")
    x0, cw, pxp, ncols = col
    x1 = x0 + pxp * (ncols - 1) + cw
    # Rows: only inside the grid's columns (labels in the margin don't count).
    rows_profile = [sum(is_magenta(px.get(x, y)) for x in range(x0 - 1, min(px.width, x1 + 1)))
                    for y in range(px.height)]
    row = _regular_chain(_trim(_runs(_cells(rows_profile)), px.height))
    if row is None:
        raise ValueError("no regular magenta grid rows found (use --grid)")
    y0, ch, pyp, nrows = row
    return x0, y0, cw, ch, pxp, pyp, ncols, nrows


# ------------------------------------------------------------------ cells

def cell_pixels(px, grid, col, row):
    x0, y0, cw, ch, pxp, pyp, _, _ = grid
    ox, oy = x0 + col * pxp, y0 + row * pyp
    return [[px.get(ox + x, oy + y) for x in range(cw)] for y in range(ch)]


def key_background(cell):
    """Copy of `cell` with border-connected background set to None."""
    h, w = len(cell), len(cell[0])
    out = [list(r) for r in cell]
    stack = [(x, y) for x in range(w) for y in (0, h - 1)] + [(x, y) for y in range(h) for x in (0, w - 1)]
    seen = set()
    while stack:
        x, y = stack.pop()
        if (x, y) in seen or not (0 <= x < w and 0 <= y < h):
            continue
        seen.add((x, y))
        if out[y][x] is None or not is_background(out[y][x]):
            continue
        out[y][x] = None
        stack += [(x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1)]
    # Stray magenta / transparent pixels inside are background too.
    for y in range(h):
        for x in range(w):
            p = out[y][x]
            if p is not None and (p[3] < 128 or is_magenta(p)):
                out[y][x] = None
    return out


def bbox(cell):
    xs = [x for row in cell for x, p in enumerate(row) if p is not None]
    ys = [y for y, row in enumerate(cell) if any(p is not None for p in row)]
    if not xs:
        return None
    return min(xs), min(ys), max(xs) + 1, max(ys) + 1


def rgb565(p):
    r, g, b = p[0], p[1], p[2]
    v = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
    return 0xF81E if v == KEY else v  # never collide with the colour key


def fit(cells, face_left=False):
    """Crop a row's frames to their common box, scale and place them in 32 x 32.

    `cells`: keyed cells (None = transparent), all the same size, empty ones
    allowed as None. Returns a list of 32*32 RGB565 lists (None for empty)."""
    boxes = [bbox(c) for c in cells if c is not None]
    boxes = [b for b in boxes if b is not None]
    if not boxes:
        return [None] * len(cells)
    bx0, by0 = min(b[0] for b in boxes), min(b[1] for b in boxes)
    bx1, by1 = max(b[2] for b in boxes), max(b[3] for b in boxes)
    w, h = bx1 - bx0, by1 - by0
    k = SPRITE // max(w, h)
    scale = float(k) if k >= 1 else SPRITE / float(max(w, h))
    out_w, out_h = max(1, int(w * scale)), max(1, int(h * scale))
    left, top = (SPRITE - out_w) // 2, SPRITE - out_h
    frames = []
    for c in cells:
        if c is None or bbox(c) is None:
            frames.append(None)
            continue
        img = [KEY] * (SPRITE * SPRITE)
        for oy in range(out_h):
            sy = by0 + min(h - 1, int(oy / scale))
            for ox in range(out_w):
                sx = bx0 + min(w - 1, int(ox / scale))
                if face_left:
                    sx = bx0 + (w - 1) - (sx - bx0)
                p = c[sy][sx]
                if p is not None:
                    img[(top + oy) * SPRITE + left + ox] = rgb565(p)
        frames.append(img)
    return frames


def write_bin(path, pixels):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(b"TMA1" + struct.pack("<HH", SPRITE, SPRITE))
        f.write(struct.pack("<%dH" % len(pixels), *pixels))


def parse_map(text):
    """'ROW SPECIES_ID' lines -> {row: species_id}."""
    out = {}
    for n, line in enumerate(text.splitlines(), 1):
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        parts = line.replace(",", " ").split()
        if len(parts) != 2 or not parts[0].isdigit():
            raise ValueError("map line %d: expected 'ROW SPECIES_ID', got %r" % (n, line))
        out[int(parts[0])] = check_species(parts[1])
    return out


def check_species(sid):
    m = SPECIES_RE.match(sid)
    if not m or int(m.group(2)) >= LOCALS:
        raise ValueError("bad species id %r (egg1_00 .. egg7_19)" % sid)
    return sid


def convert(px, grid, row_map, columns, out_root, face_left=False, pack=True):
    """Write every mapped row. Returns {species_id: [pose, ...]} written."""
    written = {}
    ncols, nrows = grid[6], grid[7]
    for row, sid in sorted(row_map.items()):
        if row >= nrows:
            raise ValueError("row %d is past the %d detected rows" % (row, nrows))
        cells, names = [], []
        for col in range(min(ncols, len(columns))):
            if columns[col] == "skip":
                continue
            cells.append(key_background(cell_pixels(px, grid, col, row)))
            names.append(columns[col])
        frames = fit(cells, face_left)
        for name, img in zip(names, frames):
            if img is None:
                continue
            write_bin(os.path.join(out_root, "tama_sprites", sid, name + ".bin"), img)
            written.setdefault(sid, []).append(name)
        if sid in written:
            write_facing(os.path.join(out_root, "tama_sprites", sid))
            if pack:
                write_pack(os.path.join(out_root, "tama_sprites", sid))
    return written


PACK_SHOT_BIT = 1 << 31
SHOT = 16


def _read_tma1(path, w, h):
    """Pixels of a w x h TMA1 file, or None."""
    try:
        with open(path, "rb") as f:
            data = f.read()
    except OSError:
        return None
    if len(data) != 8 + w * h * 2 or data[:4] != b"TMA1" or struct.unpack("<HH", data[4:8]) != (w, h):
        return None
    return data[8:]


def write_pack(folder):
    """pack.bin: every <pose>.bin (+ shot.bin) of a frame-set folder in one
    file, so the firmware opens one file instead of up to 19 (FAT32 walks the
    directory on every open). Layout: "TPK1" u16 32 u16 32 u32 mask, then
    the frames of the set bits in pose order, then a 16 x 16 shot (bit 31).
    The loose files stay; the firmware prefers pack.bin. Returns the mask."""
    mask = 0
    payload = b""
    for i, name in enumerate(POSES):
        img = _read_tma1(os.path.join(folder, name + ".bin"), SPRITE, SPRITE)
        if img is not None:
            mask |= 1 << i
            payload += img
    if not mask & 1:
        return 0  # no idle_0: no frame set (the firmware needs it)
    shot = _read_tma1(os.path.join(folder, "shot.bin"), SHOT, SHOT)
    if shot is not None:
        mask |= PACK_SHOT_BIT
        payload += shot
    with open(os.path.join(folder, "pack.bin"), "wb") as f:
        f.write(b"TPK1" + struct.pack("<HHI", SPRITE, SPRITE, mask) + payload)
    return mask


def write_facing(folder):
    """Frames written by fit() always face right; tell the firmware so."""
    with open(os.path.join(folder, "facing.txt"), "w", encoding="ascii") as f:
        f.write("right\n")


def default_columns(ncols):
    return POSES[:max(12, min(ncols, len(POSES)))]


def preview(path, out_root, written):
    from PIL import Image
    sheet = Image.new("RGB", (len(POSES) * 34 + 2, max(1, len(written)) * 34 + 2), (5, 6, 15))
    for r, sid in enumerate(sorted(written)):
        for c, name in enumerate(POSES):
            f = os.path.join(out_root, "tama_sprites", sid, name + ".bin")
            if not os.path.exists(f):
                continue
            raw = open(f, "rb").read()[8:]
            vals = struct.unpack("<%dH" % (SPRITE * SPRITE), raw)
            for i, v in enumerate(vals):
                if v != KEY:
                    rgb = ((v >> 11) << 3, ((v >> 5) & 63) << 2, (v & 31) << 3)
                    sheet.putpixel((2 + c * 34 + i % SPRITE, 2 + r * 34 + i // SPRITE), rgb)
    sheet.save(path)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("sheet", nargs="?", help="PNG sprite sheet (your own art)")
    ap.add_argument("--out", help="SD card root: writes <out>/tama_sprites/...")
    ap.add_argument("--map", help="row map file: 'ROW SPECIES_ID' per line")
    ap.add_argument("--rows", help="comma list of species ids for rows 0, 1, 2, ...")
    ap.add_argument("--first-row", type=int, default=0, help="with --rows: start at this detected row")
    ap.add_argument("--columns", help="comma list of pose names per column ('skip' to ignore one)")
    ap.add_argument("--grid", help="X,Y,CELL_W,CELL_H,PITCH_X,PITCH_Y,COLS,ROWS (skip auto-detection)")
    ap.add_argument("--face", choices=["left", "right"], default="left",
                    help="direction the sheet faces (default left: frames are mirrored to face right)")
    ap.add_argument("--show-grid", action="store_true", help="print the detected grid and exit")
    ap.add_argument("--preview", help="also write a PNG of the converted frames")
    ap.add_argument("--no-pack", action="store_true",
                    help="do not write pack.bin (one file per frame set, faster to load; default on)")
    ap.add_argument("--repack", metavar="TAMA_SPRITES_DIR",
                    help="only (re)write pack.bin in every frame-set folder under this directory and exit")
    args = ap.parse_args()
    if args.repack:
        n = 0
        for name in sorted(os.listdir(args.repack)):
            folder = os.path.join(args.repack, name)
            if os.path.isdir(folder) and SPECIES_RE.match(name) and write_pack(folder):
                n += 1
        print("wrote pack.bin in %d frame-set folders" % n)
        return
    if not args.sheet:
        ap.error("a sheet PNG is required (or --repack DIR)")

    try:
        from PIL import Image
    except ImportError:
        sys.exit("Pillow is needed to read PNG files: pip install pillow")
    px = Pixels.from_pil(Image.open(args.sheet))
    if args.grid:
        vals = [int(v) for v in args.grid.split(",")]
        if len(vals) != 8:
            sys.exit("--grid needs 8 numbers")
        grid = tuple(vals)
    else:
        try:
            grid = detect_grid(px)
        except ValueError as e:
            sys.exit(str(e))
    x0, y0, cw, ch, pxp, pyp, ncols, nrows = grid
    print("grid: origin (%d, %d), cells %dx%d, pitch %dx%d, %d columns x %d rows" % grid)
    columns = [c.strip() for c in args.columns.split(",")] if args.columns else default_columns(ncols)
    for c in columns:
        if c != "skip" and c not in POSES:
            sys.exit("unknown pose %r (one of %s, or skip)" % (c, ", ".join(POSES)))
    if args.show_grid:
        print("columns: " + " ".join(columns[:ncols]))
        for r in range(nrows):
            print("row %2d at y=%d" % (r, y0 + r * pyp))
        return
    if not args.out:
        ap.error("--out is required (or --show-grid)")
    try:
        if args.map:
            row_map = parse_map(open(args.map, encoding="utf-8").read())
        elif args.rows:
            ids = [check_species(s.strip()) for s in args.rows.split(",") if s.strip()]
            row_map = {args.first_row + i: sid for i, sid in enumerate(ids)}
        else:
            ap.error("give --map or --rows (which species each row becomes)")
        written = convert(px, grid, row_map, columns, args.out, args.face == "left", not args.no_pack)
    except ValueError as e:
        sys.exit(str(e))
    for sid in sorted(written):
        print("%s: %s" % (sid, " ".join(written[sid])))
    print("wrote %d frame sets under %s" % (len(written), os.path.join(args.out, "tama_sprites")))
    if args.preview:
        preview(args.preview, args.out, written)
        print("preview:", args.preview)


if __name__ == "__main__":
    main()
