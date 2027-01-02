#!/usr/bin/env python3
"""Reference encoder / decoder for the RPG v2 microSD assets (PR A).

This is the Python side of the firmware contract in
main/boards/waveshare/esp32-s3-touch-lcd-3.49-v2-cyberdeck/rpg_sprite_bin.h,
rpg_world_defs.h and rpg_loot_types.h (spec: docs/RPG_V2_ASSET_SPEC.md). A
local sheet slicer can import it to write files the deck will accept; the host
tests use it to cross-check the C++ parser byte for byte.

  RPGS v1 sprite:  b"RPGS" u8 version=1 u8 flags=0 u16 w u16 h (little-endian)
                   + w*h RGB565 u16 LE + ceil(w*h/8) mask bytes (MSB first,
                   1 = opaque). 1 <= w <= 384, 1 <= h <= 128. Nothing after the mask.
  Map backdrop:    640 x 150 RGB565 u16 LE, row-major, exactly 192,000 bytes.

Only the standard library is needed. Converted files belong on the card
(/sdcard/rpg_assets/...), never in the repository.
"""

import os
import struct
import sys

SPRITE_MAGIC = b"RPGS"
SPRITE_VERSION = 1
SPRITE_HEADER = 10
SPRITE_MAX_DIM = 128   # height
SPRITE_MAX_W = 384     # PR C: hero strips, 8 frames of <= 48 px (folder caps: rpg_index.h)
MAP_W, MAP_H = 640, 150
MAP_BYTES = MAP_W * MAP_H * 2

ASSET_ROOT = "/sdcard/rpg_assets"
ITEM_PREFIX = {"vanguard": "w_van_", "striker": "w_str_", "cipher": "w_cip_", "ghost": "w_gho_",
               "consumable": "c_"}
ITEMS_PER_CLASS = 100
# PR B (rpg_index.h): hero / mob / npc sprite names.
HERO_FILES = (["h_novice.bin"] + ["h_%s_%d.bin" % (k, t) for k in ("van", "str", "cip", "gho") for t in range(4)])
NPC_KEYS = ("merchant", "blacksmith", "alchemist", "trainer", "elder", "storage", "guard", "gatekeeper", "medic",
            "merchant_r")
MOB_FILES = ["mob_%d_%d.bin" % (r, n) for r in range(1, 7) for n in range(1, 4)]
REGION_MAPS = (4, 4, 4, 4, 4, 3)  # hunting maps per region (23)
HUNT_MAP_IDS = ["map_%d_%d" % (r + 1, n + 1) for r, count in enumerate(REGION_MAPS) for n in range(count)]
SAFE_ZONE_IDS = ["hub_city"] + ["camp_%d" % (r + 1) for r in range(len(REGION_MAPS))]
# PR D (rpg_ui_kit.h kEntries): UI kit pieces under ui/, name -> max (w, h).
UI_KIT_CAPS = {
    "win_frame.bin": (120, 72), "grid_panel.bin": (86, 68), "steel_panel.bin": (62, 57),
    "mk_avail.bin": (12, 20), "mk_ready.bin": (14, 20),
    "ic_star.bin": (16, 16), "ic_coin.bin": (16, 16), "ic_pouch.bin": (16, 16),
    "fr_lock.bin": (34, 34), "fr_circuit.bin": (34, 34), "fr_gold.bin": (34, 34),
    "pf_anvil.bin": (34, 34), "pf_cauldron.bin": (34, 34), "pf_sprout.bin": (16, 16), "pf_dock.bin": (16, 16),
    "bar_hp.bin": (92, 20), "bar_mp.bin": (92, 20), "bar_xp.bin": (92, 20), "banner.bin": (58, 18),
    "btn_sword.bin": (24, 24), "btn_jump.bin": (24, 24), "btn_evade.bin": (24, 24), "btn_shield.bin": (24, 24),
    "btn_bag.bin": (24, 24), "btn_scroll.bin": (24, 24), "btn_heart.bin": (24, 24), "btn_potion.bin": (24, 24),
    "btn_gears.bin": (24, 24),
}


class FormatError(ValueError):
    pass


def rgb565(r, g, b):
    """8-bit RGB -> RGB565 value."""
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


def mask_bytes(w, h):
    return (w * h + 7) // 8


def sprite_size(w, h):
    return SPRITE_HEADER + w * h * 2 + mask_bytes(w, h)


def encode_sprite(w, h, pixels, opaque):
    """pixels: w*h RGB565 ints; opaque: w*h truthy values. Returns bytes."""
    if not (1 <= w <= SPRITE_MAX_W and 1 <= h <= SPRITE_MAX_DIM):
        raise FormatError("sprite size %dx%d outside 1..%d x 1..%d" % (w, h, SPRITE_MAX_W, SPRITE_MAX_DIM))
    n = w * h
    if len(pixels) != n or len(opaque) != n:
        raise FormatError("expected %d pixels and mask values" % n)
    mask = bytearray(mask_bytes(w, h))
    for i, on in enumerate(opaque):
        if on:
            mask[i >> 3] |= 0x80 >> (i & 7)
    return (SPRITE_MAGIC + struct.pack("<BBHH", SPRITE_VERSION, 0, w, h)
            + struct.pack("<%dH" % n, *[p & 0xFFFF for p in pixels]) + bytes(mask))


def decode_sprite(data):
    """bytes -> (w, h, pixels, opaque). Raises FormatError like the firmware."""
    if len(data) < SPRITE_HEADER:
        raise FormatError("truncated")
    if data[:4] != SPRITE_MAGIC:
        raise FormatError("bad magic")
    version, flags, w, h = struct.unpack_from("<BBHH", data, 4)
    if version != SPRITE_VERSION:
        raise FormatError("unsupported version")
    if flags != 0:
        raise FormatError("unsupported flags")
    if not (1 <= w <= SPRITE_MAX_W and 1 <= h <= SPRITE_MAX_DIM):
        raise FormatError("bad size")
    want = sprite_size(w, h)
    if len(data) < want:
        raise FormatError("truncated")
    if len(data) > want:
        raise FormatError("trailing bytes")
    n = w * h
    pixels = list(struct.unpack_from("<%dH" % n, data, SPRITE_HEADER))
    mask = data[SPRITE_HEADER + n * 2:]
    opaque = [bool(mask[i >> 3] & (0x80 >> (i & 7))) for i in range(n)]
    return w, h, pixels, opaque


def encode_map(pixels):
    """640*150 RGB565 ints (row-major) -> 192,000 bytes."""
    if len(pixels) != MAP_W * MAP_H:
        raise FormatError("a map is %d x %d pixels" % (MAP_W, MAP_H))
    return struct.pack("<%dH" % len(pixels), *[p & 0xFFFF for p in pixels])


def item_filename(cls, num):
    """('vanguard', 7) -> 'w_van_007.bin'."""
    if cls not in ITEM_PREFIX or not 1 <= num <= ITEMS_PER_CLASS:
        raise FormatError("no item %s %r" % (cls, num))
    return "%s%03d.bin" % (ITEM_PREFIX[cls], num)


def item_path(cls, num):
    return "%s/items/%s" % (ASSET_ROOT, item_filename(cls, num))


def map_path(zone_id):
    if zone_id not in HUNT_MAP_IDS and zone_id not in SAFE_ZONE_IDS:
        raise FormatError("unknown zone %s" % zone_id)
    return "%s/maps/%s.bin" % (ASSET_ROOT, zone_id)


def read_index(root):
    """index.txt renames -> set of paths under rpg_assets they point at."""
    targets = set()
    try:
        with open(os.path.join(root, "index.txt"), "r", encoding="utf-8-sig") as f:
            lines = f.read().splitlines()
    except OSError:
        return targets
    for line in lines:
        line = line.split("#", 1)[0].strip()
        if "=" not in line:
            continue
        value = line.split("=", 1)[1].split()
        if value:
            rel = value[0].replace("\\", "/")
            if rel.startswith("/sdcard/rpg_assets/"):
                rel = rel[len("/sdcard/rpg_assets/"):]
            targets.add(rel.lstrip("/"))
    return targets


NUMBERED_MOBS = {"m_%03d.bin" % n for n in range(1, len(MOB_FILES) + 1)}
NUMBERED_NPCS = {"n_%03d.bin" % n for n in range(1, len(NPC_KEYS) + 1)}


def check_tree(root, notes=None):
    """Validate every file under an rpg_assets/ copy. Returns (ok, problems);
    valid files no name or index.txt line reaches go to `notes` (unused art)."""
    ok, problems = 0, []
    linked = read_index(root)
    for dirpath, _dirs, files in os.walk(root):
        for name in sorted(files):
            if not name.endswith(".bin"):
                continue
            path = os.path.join(dirpath, name)
            rel = os.path.relpath(path, root).replace(os.sep, "/")
            with open(path, "rb") as f:
                data = f.read()
            try:
                if rel.startswith("maps/"):
                    if len(data) == MAP_BYTES + SPRITE_HEADER + mask_bytes(MAP_W, MAP_H):
                        w, h = struct.unpack_from("<HH", data, 6)
                        if data[:6] != SPRITE_MAGIC + bytes([SPRITE_VERSION, 0]) or (w, h) != (MAP_W, MAP_H):
                            raise FormatError("an RPGS map must be %dx%d" % (MAP_W, MAP_H))
                    elif len(data) != MAP_BYTES:
                        raise FormatError("a map must be exactly %d bytes" % MAP_BYTES)
                    if name[:-4] not in HUNT_MAP_IDS and name[:-4] not in SAFE_ZONE_IDS \
                            and rel not in linked and notes is not None:
                        notes.append("%s: not a zone id and no index.txt line uses it" % rel)
                elif rel.startswith("ui/"):
                    # PR D: the UI kit. Over its cap = the firmware rejects it
                    # (fallback drawing); an unknown name is spare art.
                    w, h, _px, _op = decode_sprite(data)
                    cap = UI_KIT_CAPS.get(name)
                    if cap is None:
                        if notes is not None:
                            notes.append("%s: not a UI kit name (rpg_ui_kit.h), never loaded" % rel)
                    elif w > cap[0] or h > cap[1]:
                        raise FormatError("UI kit piece %dx%d over its %dx%d cap" % (w, h, cap[0], cap[1]))
                else:
                    decode_sprite(data)
                    known = ((rel.startswith("hero/") and name in HERO_FILES) or
                             (rel.startswith("mobs/") and (name in MOB_FILES or name in NUMBERED_MOBS)) or
                             (rel.startswith("npcs/") and (name[4:-4] in NPC_KEYS or name in NUMBERED_NPCS)) or
                             rel.startswith("items/") or rel.startswith("ui/") or rel in linked)
                    if not known:
                        if rel.startswith(("mobs/", "npcs/")) and notes is not None:
                            notes.append("%s: unused (no index.txt line points at it)" % rel)
                        elif not rel.startswith(("mobs/", "npcs/")):
                            raise FormatError("valid RPGS, but the firmware never loads this name")
                ok += 1
            except FormatError as e:
                problems.append("%s: %s" % (rel, e))
    return ok, problems


def main(argv):
    if len(argv) != 3 or argv[1] != "check":
        print("usage: python3 scripts/rpg_v2_format.py check <path/to/rpg_assets>")
        return 2
    notes = []
    ok, problems = check_tree(argv[2], notes)
    for p in problems:
        print("BAD  " + p)
    if notes:
        print("note: %d valid file(s) nothing loads (spare art), e.g. %s" % (len(notes), notes[0]))
    print("%d file(s) ok, %d problem(s)" % (ok, len(problems)))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
