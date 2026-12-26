#!/usr/bin/env python3
"""Convert a projectile ("attack") icon sheet into TAMA battle shot frames.

Reads a sheet of icons drawn on flat light tiles separated by gaps (for example
11 columns x 4 rows of black pixel icons on light-gray tiles with white gaps),
finds the tiles by their colour, removes the tile background and writes each
icon as a 16 x 16 "TMA1" RGB565 frame:

    <out>/tama_sprites/fx/shot_00.bin ... shot_NN.bin   (row by row)

Copy <out>/tama_sprites/ to the root of the microSD card. The firmware uses
shot_00 for Stage I-II pets and shot_01..shot_43 for later stages (see the
board README); a species folder may also hold its own shot.bin (--single).
Dark pixels are tinted with the attacker's accent colour when drawn, so
monochrome icons show up on the dark arena.

Only convert art you have the rights to use. Nothing here is tied to a
particular sheet: tile colour, tile size, pitch and the icons' own pixel grid
are detected (override with --tile-color / --grid / --cells).

    python3 tools/convert_tama_fx.py attacks.png --out out_sd --preview fx.png
    python3 tools/convert_tama_fx.py attacks.png --show-grid
    python3 tools/convert_tama_fx.py attacks.png --single 5 --to out_sd/tama_sprites/egg3_14/shot.bin
"""

import argparse
import os
import struct
import sys
from collections import Counter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from convert_tama_sprites import KEY, Pixels, _regular_chain, _runs, rgb565, write_pack  # noqa: E402

SHOT = 16
MAX_SHOTS = 44


def _luma(p):
    return (p[0] * 299 + p[1] * 587 + p[2] * 114) // 1000


def _near(p, q, tol=24):
    return p[3] >= 128 and all(abs(p[i] - q[i]) <= tol for i in range(3))


def tile_color(px):
    """The most common light, grey-ish, non-white colour: the tiles."""
    counts = Counter()
    for row in px.rows:
        for p in row:
            if p[3] >= 128 and 120 <= _luma(p) <= 245 and max(p[:3]) - min(p[:3]) <= 40:
                counts[p[:3]] += 1
    if not counts:
        raise ValueError("no light tile colour found (use --tile-color)")
    return counts.most_common(1)[0][0] + (255,)


def detect_tiles(px, tile):
    """(x0, y0, tile_w, tile_h, pitch_x, pitch_y, cols, rows) of the tile grid.

    Columns / rows are those holding tile-coloured pixels; ink inside a tile
    lowers its count but other tiles in the same column keep it lit."""
    def chain(profile):
        peak = max(profile) if profile else 0
        if not peak:
            return None
        runs = _runs([v > peak // 8 for v in profile])
        best = _regular_chain(runs)
        if best is None and runs:  # a single row / column of tiles
            start, length = max(runs, key=lambda r: r[1])
            best = (start, length, length + 1, 1)
        return best

    cols = [sum(_near(px.get(x, y), tile) for y in range(px.height)) for x in range(px.width)]
    c = chain(cols)
    if c is None:
        raise ValueError("no regular tile columns found (use --grid)")
    x0, tw, pxp, ncols = c
    x1 = x0 + pxp * (ncols - 1) + tw
    rows = [sum(_near(px.get(x, y), tile) for x in range(x0, x1)) for y in range(px.height)]
    r = chain(rows)
    if r is None:
        raise ValueError("no regular tile rows found (use --grid)")
    y0, th, pyp, nrows = r
    return x0, y0, tw, th, pxp, pyp, ncols, nrows


def tile_ink(px, grid, col, row, tile):
    """Tile pixels with the tile colour and white keyed out (None)."""
    x0, y0, tw, th, pxp, pyp = grid[:6]
    ox, oy = x0 + col * pxp, y0 + row * pyp
    out = []
    for y in range(th):
        line = []
        for x in range(tw):
            p = px.get(ox + x, oy + y)
            keep = p[3] >= 128 and not _near(p, tile) and _luma(p) < 240
            line.append(p if keep else None)
        out.append(line)
    return out


def _sample(cell, n):
    """n x n nearest samples taken at block centres."""
    th, tw = len(cell), len(cell[0])
    return [[cell[min(th - 1, int((j + 0.5) * th / n))][min(tw - 1, int((i + 0.5) * tw / n))]
             for i in range(n)] for j in range(n)]


def _agreement(cell, n):
    """Share of tile pixels equal (ink / no ink) to their block's centre sample."""
    th, tw = len(cell), len(cell[0])
    s = _sample(cell, n)
    same = total = 0
    for y in range(th):
        for x in range(tw):
            total += 1
            by, bx = min(n - 1, int((y + 0.5) * n / th)), min(n - 1, int((x + 0.5) * n / tw))  # pixel centre
            same += (cell[y][x] is None) == (s[by][bx] is None)
    return same / float(total)


def icon_cells(cells):
    """The icons' own pixel grid (cells per tile side), shared by the sheet.

    Smallest n whose block sampling reproduces the tiles almost exactly; pixel
    art scaled by a non-integer factor (blocks of 4 and 5 px) still fits."""
    inked = [c for c in cells if any(p is not None for line in c for p in line)]
    if not inked:
        return SHOT
    side = min(len(inked[0]), len(inked[0][0]))
    for n in range(4, min(side, 64) + 1):
        if min(_agreement(c, n) for c in inked) >= 0.97:
            return n
    return min(side, SHOT)


def to_shot(cell, n):
    """16 x 16 RGB565 list: the tile at its native grid, scaled up by an
    integer factor and centred (or sampled down when the grid is finer)."""
    if n <= SHOT:
        grid = _sample(cell, n)
        k = SHOT // n
        size = n * k
    else:
        grid = _sample(cell, SHOT)
        k, size, n = 1, SHOT, SHOT
    off = (SHOT - size) // 2
    img = [KEY] * (SHOT * SHOT)
    for y in range(size):
        for x in range(size):
            p = grid[y // k][x // k]
            if p is not None:
                img[(off + y) * SHOT + off + x] = rgb565(p)
    return img


def write_shot(path, pixels):
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with open(path, "wb") as f:
        f.write(b"TMA1" + struct.pack("<HH", SHOT, SHOT))
        f.write(struct.pack("<%dH" % len(pixels), *pixels))


def convert(px, out_root, grid=None, tile=None, cells_n=None, limit=MAX_SHOTS):
    """Writes shot_00.. under <out_root>/tama_sprites/fx/. Returns the paths."""
    tile = tile or tile_color(px)
    grid = grid or detect_tiles(px, tile)
    ncols, nrows = grid[6], grid[7]
    cells = [tile_ink(px, grid, c, r, tile) for r in range(nrows) for c in range(ncols)][:limit]
    n = cells_n or icon_cells(cells)
    paths = []
    for i, cell in enumerate(cells):
        path = os.path.join(out_root, "tama_sprites", "fx", "shot_%02d.bin" % i)
        write_shot(path, to_shot(cell, n))
        paths.append(path)
    return paths, grid, n


def preview(path, files):
    from PIL import Image
    cols = 11
    rows = (len(files) + cols - 1) // cols
    sheet = Image.new("RGB", (cols * 36 + 4, rows * 36 + 4), (20, 22, 40))
    for i, f in enumerate(files):
        vals = struct.unpack("<%dH" % (SHOT * SHOT), open(f, "rb").read()[8:])
        for j, v in enumerate(vals):
            if v == KEY:
                continue
            # Drawn like the firmware: dark ink in an accent colour, 2x.
            rgb = ((v >> 11) << 3, ((v >> 5) & 63) << 2, (v & 31) << 3)
            if _luma(rgb + (255,)) < 96:
                rgb = (0, 240, 255)
            x, y = 4 + (i % cols) * 36 + (j % SHOT) * 2, 4 + (i // cols) * 36 + (j // SHOT) * 2
            for d in ((0, 0), (1, 0), (0, 1), (1, 1)):
                sheet.putpixel((x + d[0], y + d[1]), rgb)
    sheet.save(path)


def _parse_ints(text, n, what):
    vals = [int(v) for v in text.split(",")]
    if len(vals) != n:
        raise SystemExit("%s needs %d comma-separated numbers" % (what, n))
    return vals


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("sheet", help="PNG icon sheet (your own art)")
    ap.add_argument("--out", help="SD card root: writes <out>/tama_sprites/fx/shot_NN.bin")
    ap.add_argument("--grid", help="X,Y,TILE_W,TILE_H,PITCH_X,PITCH_Y,COLS,ROWS (skip auto-detection)")
    ap.add_argument("--tile-color", help="R,G,B of the tiles (default: detected)")
    ap.add_argument("--cells", type=int, help="pixels per icon side in the source art (default: detected)")
    ap.add_argument("--single", type=int, help="convert only this tile (0-based, row by row) ...")
    ap.add_argument("--to", help="... into this file (e.g. <out>/tama_sprites/egg3_14/shot.bin)")
    ap.add_argument("--show-grid", action="store_true", help="print the detected grid and exit")
    ap.add_argument("--preview", help="write a PNG preview of the converted shots")
    args = ap.parse_args()

    try:
        from PIL import Image
    except ImportError:
        raise SystemExit("Pillow is required: pip install pillow")
    px = Pixels.from_pil(Image.open(args.sheet))
    tile = tuple(_parse_ints(args.tile_color, 3, "--tile-color")) + (255,) if args.tile_color else tile_color(px)
    grid = tuple(_parse_ints(args.grid, 8, "--grid")) if args.grid else detect_tiles(px, tile)
    x0, y0, tw, th, pxp, pyp, ncols, nrows = grid
    print("tiles: colour #%02X%02X%02X, origin (%d, %d), %dx%d, pitch %dx%d, %d columns x %d rows = %d icons"
          % (tile[0], tile[1], tile[2], x0, y0, tw, th, pxp, pyp, ncols, nrows, ncols * nrows))
    if args.show_grid:
        cells = [tile_ink(px, grid, c, r, tile) for r in range(nrows) for c in range(ncols)]
        print("icon pixel grid: %d x %d" % ((args.cells or icon_cells(cells),) * 2))
        return
    if args.single is not None:
        if not args.to:
            raise SystemExit("--single needs --to")
        cells = [tile_ink(px, grid, c, r, tile) for r in range(nrows) for c in range(ncols)]
        if not 0 <= args.single < len(cells):
            raise SystemExit("--single: tile 0..%d" % (len(cells) - 1))
        write_shot(args.to, to_shot(cells[args.single], args.cells or icon_cells(cells)))
        print("wrote %s" % args.to)
        folder = os.path.dirname(os.path.abspath(args.to))
        if os.path.basename(args.to) == "shot.bin" and os.path.exists(os.path.join(folder, "pack.bin")):
            write_pack(folder)  # keep the frame-set pack in step with the new shot
            print("updated %s" % os.path.join(folder, "pack.bin"))
        return
    if not args.out:
        raise SystemExit("--out is required (or --show-grid / --single)")
    if ncols * nrows > MAX_SHOTS:
        print("note: %d icons found; the firmware uses the first %d" % (ncols * nrows, MAX_SHOTS))
    files, _, n = convert(px, args.out, grid, tile, args.cells)
    print("icon pixel grid %dx%d -> %d shots under %s" % (n, n, len(files),
                                                         os.path.join(args.out, "tama_sprites", "fx")))
    if args.preview:
        preview(args.preview, files)
        print("preview: %s" % args.preview)


if __name__ == "__main__":
    main()
