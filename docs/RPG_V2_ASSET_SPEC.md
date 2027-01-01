# RPG v2 asset spec (PR A)

This is the microSD contract for the RPG v2 rewrite of the `[ RPG ]` tab on the
Waveshare ESP32-S3-Touch-LCD-3.49B V2 (640 x 172 panel, 640 x 150 view). PR A
adds only the contract: the binary formats, the SD layout, the world and loot
tables, a reference codec and host tests. Nothing in the running firmware uses
it yet, and the Phase 4 lane RPG keeps working until PR B replaces it.

| Part | File |
|------|------|
| RPGS v1 parser, map row streamer (pure C++ + stdio) | `main/boards/waveshare/esp32-s3-touch-lcd-3.49-v2-cyberdeck/rpg_sprite_bin.h/.cc` |
| SD root and folder names | `.../rpg_asset_paths.h` |
| World: regions, safe zones, hunting maps | `.../rpg_world_defs.h` |
| Loot: rarities, classes, drop weights, item paths | `.../rpg_loot_types.h` |
| Firmware compile check of the headers | `.../rpg_v2_contract.cc` |
| Python reference encoder / decoder | `scripts/rpg_v2_format.py` |
| Host tests | `scripts/tests/test_cyberdeck_rpg_v2.py` |

## Binary formats

All multi-byte values are little-endian. RGB565 is the plain 16-bit value
(`r5 g6 b5`, red in the top bits), stored low byte first.

### RPGS v1 sprite (mobs, NPCs, weapons, consumables)

| Offset | Size | Field |
|--------|------|-------|
| 0 | 4 | magic `"RPGS"` |
| 4 | 1 | version, `1` |
| 5 | 1 | flags, `0` (reserved: anything else is rejected) |
| 6 | 2 | width, 1..128 |
| 8 | 2 | height, 1..128 |
| 10 | `w * h * 2` | pixels, RGB565, row-major |
| 10 + `w * h * 2` | `ceil(w * h / 8)` | mask, 1 bit per pixel, 1 = opaque |

- **Mask:** pixel `i = y * w + x` is bit `0x80 >> (i & 7)` of byte `i >> 3`,
  so it is MSB first. The encoder writes the unused low bits of the last byte
  as 0.
- **Size:** a file is exactly `10 + w*h*2 + ceil(w*h/8)` bytes. The largest
  (128 x 128) is 34,826 bytes.
- **Rejected as errors (`BinError`), never crashes:**
  - bad magic, version or flags
  - a width or height of 0 or over 128
  - a truncated file, or bytes after the mask
  - null buffers, and buffers smaller than the header says
- **Loading:**
  - `ProbeSpriteFile()` reads and checks the header plus the file length, so
    the caller can size its (PSRAM) buffers.
  - `LoadSpriteFile()` streams the pixels and the mask into those buffers.
  - Nothing is allocated by the parser.

### Map backdrop (hunting maps and safe zones)

- Raw 640 x 150 RGB565, row-major, no header: exactly **192,000** bytes.
- `MapReader` opens the file once and checks the size. `ReadRow(y, out,
  width)` then seeks and reads one row (at most 640 pixels), so rendering never
  needs a 192 KB buffer. `ReadMapRow(path, y, out, width)` is the one-shot
  form.
- A missing file returns `kMissingFile`, and the UI draws a solid colour or
  gradient instead. A file of the wrong size returns `kTruncated` or
  `kTrailing`.

## SD layout

```
/sdcard/rpg_assets/
  mobs/    RPGS v1 mob sprites
  npcs/    RPGS v1 NPC sprites
  items/   RPGS v1 item icons
           w_van_001.bin .. w_van_100.bin   Vanguard weapons
           w_str_001.bin .. w_str_100.bin   Striker weapons
           w_cip_001.bin .. w_cip_100.bin   Cipher weapons
           w_gho_001.bin .. w_gho_100.bin   Ghost weapons
           c_001.bin     .. c_100.bin       consumables
           loot_manifest.json               optional metadata
  maps/    640 x 150 RGB565 backdrops
           map_1_1.bin .. map_6_3.bin       23 hunting maps
           hub_city.bin, camp_1.bin .. camp_6.bin   safe zones
  ui/      reserved for later PRs
```

- **Everything is optional.** An empty or missing `/sdcard/rpg_assets/` just
  means procedural art and plain backdrops.
- **Old assets can stay on the card.** Phase 4's loader only reads files that
  `index.txt` lists, and it checks each one for the `TMA1` magic. New RPGS
  files in the same `npcs/` folder are never misread. Phase 4's parallax strips
  stay at `/sdcard/maps/zone_N.bin`, a different folder from v2's
  `/sdcard/rpg_assets/maps/`.
- **Converted files stay off the repository.** `.gitignore` blocks
  `rpg_assets/`, `*.bin`, `*.rpgs`, `loot_manifest.json`, and the slicer
  folders `rpg_sheets/`, `sprite_dumps/` and `slice_out/`. A host test fails if
  any such path is tracked.

## World: safe zones vs hunting grounds

**The rule: NPCs and mobs never share a map.**

| Kind | Zones | NPCs | Mobs / loot |
|------|-------|------|-------------|
| Safe zone (`is_safe_zone`) | `hub_city` Neon Crossroads: Merchant, Blacksmith, Alchemist, Class Trainer, Quest Elder, Storage, Guard | yes | no |
| Safe zone | `camp_1` .. `camp_6`, one per region: Fast-Travel Gate, Field Medic / Inn, Region Merchant | yes | no |
| Hunting ground | `map_1_1` .. `map_6_3` (23) | no | yes |

- Each `MapZoneDef` holds `id`, `name`, `region_id`, `is_safe_zone`,
  `min_lvl`, `max_lvl`, `backdrop_path`, `allow_mobs`, `allow_npcs` and
  `npc_roles`.
- `CanSpawnMob(zone)` and `CanSpawnNpc(zone)` are the only spawn gates later
  PRs may use.
- `LootTierOf(zone)` is the region (1..6) on a hunting map and 0 in a safe
  zone.
- A `static_assert` (`detail::WorldValid()`) rejects the build if the table
  breaks the rule. It also catches duplicate ids, a path that isn't
  `maps/<id>.bin`, and a level range outside its region.

Regions and hunting maps:

| Region | Levels | Maps |
|--------|--------|------|
| 1 Starter Valley & Neon Outskirts | 1-15 | map_1_1 Outskirts Lane, map_1_2 Pigeon Rooftops, map_1_3 Scrapyard Gate, map_1_4 Lower Drainway |
| 2 Whispering Moss Canopy | 12-30 | map_2_1 Whispering Woods, map_2_2 Hollow Canopy, map_2_3 Deep Root Tunnels, map_2_4 Ancient Great-Tree |
| 3 Sandport Badlands & Rust Ruins | 28-50 | map_3_1 Red-Rock Canyon, map_3_2 Solar Array Wasteland, map_3_3 Buried Obelisk, map_3_4 Ancient Forge Ruins |
| 4 Frostgate Cyber-Glacier | 48-72 | map_4_1 Icicle Bridge, map_4_2 Frozen Spire, map_4_3 Cryo-Vault Deep, map_4_4 Glacier Summit |
| 5 Sunken Sewers & Cyber-Lab | 70-90 | map_5_1 Toxic Drainage, map_5_2 Abyssal Sluice, map_5_3 Main Reactor Core, map_5_4 Void Command Center |
| 6 Cloudspire Sky Sanctuary | 88-120 | map_6_1 Starlight Steps, map_6_2 Clockwork Hall, map_6_3 Citadel Apex |

Each map has its own overlapping slice of its region's range (see
`kZoneDefs`). Every level from 1 to 120 has at least one hunting map, and a
test checks this.

## Loot

- **Classes:** Vanguard, Striker, Cipher, Ghost (100 weapons each) and
  Consumable (100). `ItemKey()` packs an item into 0..499 for saves.
- **Rarities:** Common, Uncommon, Rare, Epic, Legendary, Mythic.
- **Number bands** are the same in every class, so a file name gives the
  rarity:

  | Numbers | Rarity |
  |---------|--------|
  | 001-030 | Common |
  | 031-055 | Uncommon |
  | 056-075 | Rare |
  | 076-088 | Epic |
  | 089-096 | Legendary |
  | 097-100 | Mythic |

- **Drop weights** (out of 10,000) per tier, where tier = hunting region:

  | Tier | Common | Uncommon | Rare | Epic | Legendary | Mythic |
  |------|--------|----------|------|------|-----------|--------|
  | 1 | 7000 | 2400 | 500 | 90 | 10 | 0 |
  | 2 | 6000 | 2800 | 900 | 250 | 45 | 5 |
  | 3 | 5000 | 3000 | 1400 | 480 | 105 | 15 |
  | 4 | 4000 | 3100 | 1900 | 760 | 210 | 30 |
  | 5 | 3000 | 3100 | 2400 | 1100 | 340 | 60 |
  | 6 | 2200 | 2900 | 2800 | 1500 | 480 | 120 |

  Every row sums to 10,000. The Rare-or-better share never falls as the tier
  rises, and Common never rises. A `static_assert` checks both.
- **Consumable share** per drop: 45 % in tier 1, falling to 34 % in tier 6.
- **Rolling:** `RollDrop(tier, weapon_class, rng)` takes any callable that
  returns a `uint32_t`, or the built-in xorshift `LootRng`. It rolls
  consumable or weapon, then the rarity, then a number uniform in that
  rarity's band. Tests inject fixed sequences.
- **Paths:**
  - `ItemRelPath()` gives `items/w_van_007.bin`.
  - `ItemPath()` gives `/sdcard/rpg_assets/items/w_van_007.bin`.
  - Both write into a caller buffer (`kPathMax` 64 always fits) and allocate
    nothing.

## Overwrite roadmap

The owner authorised replacing the Phase 4 lane RPG (CLAUDE.md rules 33-34). PR
A only adds the contract above; the running tab is unchanged.

- **PR B (core combat and loot overwrite):**
  - Replace `rpg_types.h`, `rpg_data.h` (5 zones, jobs, foes, the 5-tier loot
    table) and `rpg_engine.*` with a v2 engine: the 4 classes, the 6 rarities,
    mobs spawned only through `CanSpawnMob()`, drops through `RollDrop()`.
  - Bump `rpg_save.*` to a v3 blob. It must still migrate v1 and v2 saves, in
    NVS and in `/sdcard/save/rpg.sav`, because rule 3 keeps the namespace and
    keys.
  - Replace the old asset path, `rpg_index.h` plus `rpg_cache.*` (TMA1 sheets
    and `index.txt`), with RPGS loading through `ProbeSpriteFile()` /
    `LoadSpriteFile()` into PSRAM. Remove `scripts/convert_rpg_sprites.py` once
    the local slicer writes RPGS.
  - Remove `rpg_v2_contract.cc`, because the engine then includes the headers.
- **PR C (23 hunting maps and safe-zone travel):**
  - Replace the lane backdrop in `rpg_render.*` / `rpg_art.*` with `MapReader`
    row streaming, and fall back to a gradient when a map is missing.
  - Add the hub, the 6 camps with their NPC rosters (`npc_roles`, NPCs only
    through `CanSpawnNpc()`), the fast-travel gates and level gating by
    `min_lvl`.
- **PR D (equipment and consumable UI):**
  - Replace the `rpg_page.*` drawer (GEAR / ZONE / JOB / SKILL / HOME) with
    the v2 equipment and consumable screens: item icons from `items/`,
    rarity colours, and `loot_manifest.json` names if present.
  - Update the MCP `self.rpg.*` tools to match.

Until each PR lands, the matching Phase 4 code and its rules stay in force:
- the shared TAMA wallet (`earn::kRpg`, daily cap 250);
- no NVS or SD I/O in LVGL callbacks;
- original names only, halal food;
- no converted art in git.
