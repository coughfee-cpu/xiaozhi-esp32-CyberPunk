# RPG v2 asset spec (PR A, wired in PR B)

This is the microSD contract for the RPG v2 rewrite of the `[ RPG ]` tab on the
Waveshare ESP32-S3-Touch-LCD-3.49B V2 (640 x 172 panel, 640 x 150 view). PR A
added the contract: the binary formats, the SD layout, the world and loot
tables, a reference codec and host tests. PR B wires it into the firmware: the
v2 engine (`rpg_engine.*`) spawns and drops through these tables, and
`RpgCache` loads RPGS sprites and maps from the card into a bounded PSRAM
cache.

| Part | File |
|------|------|
| RPGS v1 parser, map row streamer (pure C++ + stdio) | `main/boards/waveshare/esp32-s3-touch-lcd-3.49-v2-cyberdeck/rpg_sprite_bin.h/.cc` |
| SD root and folder names | `.../rpg_asset_paths.h` |
| World: regions, safe zones, hunting maps | `.../rpg_world_defs.h` |
| Loot: rarities, classes, drop weights, item paths | `.../rpg_loot_types.h` |
| Engine: spawns, loot, classes, hero render descriptor (PR B) | `.../rpg_engine.h/.cc`, `.../rpg_data.h` |
| SD file names for heroes, mobs, NPCs (PR B) | `.../rpg_index.h` |
| Bounded sprite cache core (pure) + device loader (PR B) | `.../rpg_sprite_cache.h`, `.../rpg_cache.h/.cc` |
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
| 6 | 2 | width, 1..384 (PR C: hero strips of 8 frames x 48 px) |
| 8 | 2 | height, 1..128 |
| 10 | `w * h * 2` | pixels, RGB565, row-major |
| 10 + `w * h * 2` | `ceil(w * h / 8)` | mask, 1 bit per pixel, 1 = opaque |

- **Mask:** pixel `i = y * w + x` is bit `0x80 >> (i & 7)` of byte `i >> 3`,
  so it is MSB first. The encoder writes the unused low bits of the last byte
  as 0.
- **Size:** a file is exactly `10 + w*h*2 + ceil(w*h/8)` bytes. The largest
  (384 x 128) is 104,458 bytes.
- **Rejected as errors (`BinError`), never crashes:**
  - bad magic, version or flags
  - a width of 0 or over 384, a height of 0 or over 128
  - a truncated file, or bytes after the mask
  - null buffers, and buffers smaller than the header says
- **Loading:**
  - `ProbeSpriteFile()` reads and checks the header plus the file length, so
    the caller can size its (PSRAM) buffers.
  - `LoadSpriteFile()` streams the pixels and the mask into those buffers.
  - Nothing is allocated by the parser.

### Map backdrop (hunting maps and safe zones)

- Raw 640 x 150 RGB565, row-major, no header: exactly **192,000** bytes. An RPGS
  v1 file of exactly 640 x 150 (204,010 bytes) is also accepted; its mask is
  ignored (maps are opaque).
- `MapReader` opens the file once and checks the size. `ReadRow(y, out,
  width)` then seeks and reads one row (at most 640 pixels), so rendering never
  needs a 192 KB buffer. `ReadMapRow(path, y, out, width)` is the one-shot
  form.
- A missing file returns `kMissingFile`, and the UI draws the procedural
  backdrop after at most 300 ms of dark view. A file of the wrong size returns
  `kTruncated` or `kTrailing`. The log line says which:
  `UI diag: RPG map hub_city missing (tried maps/hub_city.bin) -> procedural backdrop`, or
  `... bad: 191,040 bytes (needs 192,000 raw or 204,010 RPGS)`.

### Size caps per folder (PR C)

`rpg_index.h` `SpriteCapOk` checks every header before `RpgCache` allocates; a file over its
cap is treated as missing (procedural art):

| Folder | Cap | Frames |
|--------|-----|--------|
| `hero/` | 48 x 48 per frame, <= 384 x 48 | up to 8 square frames (see Hero strips) |
| `mobs/` | 64 x 64 per frame, <= 192 x 64 | up to 3 (idle, step, attack) |
| `items/` | 24 x 24 | 1 (the weapon swing turns it to 4 angles on the deck) |
| `npcs/` | 32 wide x 48 tall | 1 |

Worst case per map (RGB565 in the cache, the mask only keys transparency): hero + weapon + 3 mob
strips = ~109 KB, hero + weapon + 10 NPCs = ~67 KB; both are static-asserted under 200 KB inside the
320 KB sprite cache. Map art: the view's ground (hero feet) line is **y 112**; the controls are drawn
over the band below it and at the sides, so keep detail in y 0..111.

## SD layout

```
/sdcard/rpg_assets/
  index.txt  optional renames (below)
  hero/    RPGS v1 hero strips (n square frames side by side) or one frame
           h_novice.bin                     every character below Lv 10
           h_van_1.bin .. h_van_3.bin       Vanguard / Ironclad / Aegis Lord
           h_str_1.bin .. h_str_3.bin       Striker / Deadeye / Storm Ranger
           h_cip_1.bin .. h_cip_3.bin       Cipher / Arcanist / Grand Oracle
           h_gho_1.bin .. h_gho_3.bin       Ghost / Nightblade / Phantom Reaper
           h_<cls>_0.bin                    fallback for that class (Lv 10+)
           facing.txt                       optional: left | right (default right)
  mobs/    mob_<region 1-6>_<1-3>.bin, or numbered m_001.bin .. m_NNN.bin
           (m_NNN = (region - 1) x 3 + slot) and any name through index.txt
  npcs/    npc_<role>.bin (merchant, blacksmith, alchemist, trainer, elder,
           storage, guard, gatekeeper, medic, merchant_r), or numbered
           n_001.bin .. n_010.bin in that order, or any name through index.txt
  items/   RPGS v1 item icons
           w_van_001.bin .. w_van_100.bin   Vanguard weapons
           w_str_001.bin .. w_str_100.bin   Striker weapons
           w_cip_001.bin .. w_cip_100.bin   Cipher weapons
           w_gho_001.bin .. w_gho_100.bin   Ghost weapons
           c_001.bin     .. c_100.bin       consumables
           loot_manifest.json               optional metadata
  maps/    640 x 150 RGB565 backdrops
           map_1_1.bin .. map_6_3.bin       23 hunting maps
           hub_city.bin, camp_1.bin .. camp_6.bin   safe zones (the game starts in hub_city)
  ui/      reserved for later PRs
```

**Lookup order for one image:** the `index.txt` rename, then the canonical
name above, then the numbered name. Every miss, oversized or corrupt file is
logged once with the names tried:
`UI diag: RPG asset missing: mobs/mob_1_1.bin (tried mobs/mob_1_1.bin, mobs/m_001.bin) -> built-in art`,
`UI diag: RPG asset too big: mobs/m_099.bin: 384x96 = 4 frames of 96x96, mobs max 3 frame(s) of 64x64`,
`UI diag: RPG asset bad: hero/h_novice.bin (kTruncated): RPGS 48x48, 110 bytes (expected 4906)`.
On the RPG tab the `UI frame` line ends with `rpg art N ok M missing B bad, map <result>, index <n>`.

### index.txt

```
# comment
mob_1_1=mobs/m_013.bin left      # canonical key = path under rpg_assets [left|right]
npc_merchant=npcs/n_001.bin
hub_city=maps/map_1_1.bin         # a safe zone without its own art
```

Keys may include their folder and `.bin` (`mobs/mob_1_1.bin=...`); a value may
start with `/sdcard/rpg_assets/`; `..` is refused; later lines win; a UTF-8 BOM
and CR line ends are fine; up to 160 entries, 16 KB. Phase 4 lines
(`wpn_NN=...`) do nothing.

### Facing

The deck draws a sprite mirrored when the way it should face differs from the
way the art faces. Art is assumed to face **right** (hero, mobs, NPCs; items
point right too). Override per file with `left` / `right` after the
`index.txt` entry, or per folder with `hero/facing.txt`, `mobs/facing.txt`,
`npcs/facing.txt` (one word). The hero body and the weapon overlay use the same
rule, so they always turn together.

**Weapon icons** point **up-right** (handle bottom-left, tip top-right), the way
the weapon sheets draw them. The deck turns the icon to 4 angles (-45 up, 0 as
drawn, +45 level, +90 down) and puts the icon's **handle** (about 7 px left and
7 px down from its centre, turned with it) on the hero's hand: the class
anchor scaled to the hero's height, or, for an 8-frame strip, the hand of the
frame on screen (idle at the hip, wind-up raised, strike thrust forward). Guns
and bows aim level (+45). Facing left mirrors the whole thing around the feet.
(Before PR #72 item icons defaulted to "faces left", which flipped every weapon
backwards.)

### Hero strips

Frames are square and laid side by side (w = n x h, n <= 8, h <= 48):

| Frame | Pose |
|-------|------|
| 0 | idle |
| 1-4 | walk cycle |
| 5 | attack wind-up |
| 6 | attack strike |
| 7 | hurt |

Shorter strips still work: 1 frame = that frame always (the deck adds a 1 px
lean on the wind-up and a 3 px lunge on the strike so attacks still read);
2-5 frames = idle + walk, and the attack uses frame 1; no frame 7 = the hurt
pose uses the strike. Draw the hero **without** a weapon in hand: the deck
draws the equipped weapon from `items/` over the hand (a baked-in weapon shows
twice). Feet on the bottom row.

`slice_rpg_sheets.py` turns `hero_strip_<novice|van|str|cip|gho>.png` (8 poses
in a row, facing right) into `h_novice.bin` / `h_<cls>_0.bin` strips of
384 x 48 (8 frames of 48 x 48): one crop box, scale and palette for all 8
frames, the lowest foot on the bottom row, content inside 40 x 48 centred, so
the body never jitters or changes size between frames.

**Class looks start at Lv 10.** Below Lv 10 every character uses
`h_novice.bin` (even after advancing); from Lv 10 with a class, `h_<cls>_<tier>`
then `h_<cls>_0`.

### Slicing your own sheets

`scripts/slice_rpg_sheets.py` (Python 3.9+, Pillow only) turns the raw sheets
(`hero_<cls>_tiers.jpg`, `mobs_0N_*.jpg`, `npcs_0N_*.jpg`, `weapons_<cls>_0N.jpg`,
`items_con_0N.jpg`, `maps_0N_*.jpg`) into this tree plus an `index.txt`:

```
py scripts\slice_rpg_sheets.py --raw D:\rpg_sprites\raw --out D:\rpg_assets_v2 --preview
```

It removes the background from each cell's border colour, drops specks and
fragments of neighbouring cells, median-filters JPEG noise, area-reduces,
sharpens and snaps to a small palette (no dithering), with feet on the bottom
row. Output sizes: hero 40 x 48, mobs 36 x 36 (bosses 56 x 56), NPCs 32 x 48,
items 24 x 24, maps 640 x 150 cropped to the aspect (`--map-fit stretch` keeps
the whole strip, squashed). Left-facing mobs are mirrored to face right. Copy
the output folder's contents to `<card>/rpg_assets/`.

Safe zones with a panorama of their own (`map_hub_city.png`,
`map_camp_1.png` .. `map_camp_4.png`) become `maps/hub_city.bin` /
`maps/camp_<n>.bin`: the largest 640:150 window that puts the walkway (a
per-map row, `SAFE_MAPS` in the script) on the feet line **y 112**, centred,
never stretched. `index.txt` then points those zones at their own files;
zones without art (`camp_5`, `camp_6`) keep a hunting-map rename.

While an indexed map streams in the view stays dark (the file was found: up to
1.5 s on a stalled card, normally ~0.1 s); it falls back to the built-in
backdrop at once only if the file is missing or bad, or there is no card. The
saved zone's map loads with Tier 1 and any wanted map goes before mobs / NPCs.

### UI kit (PR D)

`ui/` holds 28 RPGS pieces sliced from your own panel-kit sheet
(`ui_02_panel_kit.jpg`, 1248 x 832, flat navy background):

```
py scripts\slice_rpg_sheets.py --only ui --kit D:\rpg_assets\ui\ui_02_panel_kit.jpg --out D:\rpg_assets_v2 --preview
py scripts\rpg_v2_format.py check D:\rpg_assets_v2
```

| File | Size (max) | Used for |
| --- | --- | --- |
| `win_frame.bin` | 160 x 96 | drawer window (9-slice: 16 px corners, crest drawn once) |
| `grid_panel.bin`, `steel_panel.bin` | 86 x 68, 62 x 57 | sliced for later screens |
| `mk_avail.bin` / `mk_ready.bin` | 12 x 20 / 14 x 20 | gold `!` / cyan `?` over quest NPCs |
| `ic_star.bin`, `ic_coin.bin`, `ic_pouch.bin` | 16 x 16 | sliced for later screens |
| `fr_lock.bin` / `fr_gold.bin` / `fr_circuit.bin` | 34 x 34 | skill rows: locked / learned / on the SKILL button |
| `bar_hp.bin`, `bar_mp.bin`, `bar_xp.bin`, `banner.bin` | 92 x 20, 58 x 18 | sliced for later screens |
| `btn_sword` / `btn_jump` / `btn_evade` / `btn_potion` / `btn_bag` | 24 x 24 | ATTACK / JUMP / EVADE / HP / MENU icons (only where they fit the skin) |
| `btn_shield`, `btn_scroll`, `btn_heart`, `btn_gears` | 24 x 24 | sliced for later screens |
| `pf_anvil`, `pf_cauldron`, `pf_sprout`, `pf_dock` | 34 / 16 px | reserved for a later PR: sliced, never loaded |

Frames / panels / bars are keyed by a flood fill from the crop border with a
tight tolerance (dark art the navy touches stays opaque, thin gold trim is
kept); button glyphs take the centre 62 % of the round button, key its face
away and drop lone JPEG specks. The firmware loads the 11 pieces it draws once into PSRAM after
Tier 1 (~46 KB, cap 96 KB for all 28, outside the 320 KB sprite cache, never evicted). A missing
or oversized piece is logged (`UI diag: RPG ui kit ...`) and drawn the built-in
way; the checker rejects a piece over its cap.

- **Everything is optional.** An empty or missing `/sdcard/rpg_assets/` just
  means procedural art and plain backdrops.
- **Old assets can stay on the card.** Phase 4 TMA1 sheets (`weapons/`,
  `enemies/`, `hero_NN.bin`, `npcs/bird_00.bin`) and `/sdcard/maps/zone_N.bin`
  strips are ignored (a TMA1 file at a v2 name is logged as bad and drawn
  procedurally).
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

- **Drops** (audit balance, after PR B): 35 % of kills drop something (45 % with
  the pet-care buff). A drop is a consumable (55 %), scrap (20 %, straight into
  the pouch: 1-4 by region) or a weapon (25 %), so about 8.75 % of kills give a
  weapon (`kDropSplit`).
- **Weapon rarity** (out of 10,000) per tier, where tier = hunting region:

  | Tier | Common | Uncommon | Rare | Epic | Legendary | Mythic |
  |------|--------|----------|------|------|-----------|--------|
  | 1 | 8400 | 1450 | 140 | 10 | 0 | 0 |
  | 2 | 7600 | 2000 | 350 | 50 | 0 | 0 |
  | 3 | 6800 | 2400 | 650 | 140 | 10 | 0 |
  | 4 | 6000 | 2700 | 1000 | 270 | 28 | 2 |
  | 5 | 5200 | 3000 | 1350 | 380 | 60 | 10 |
  | 6 | 4500 | 3100 | 1700 | 560 | 115 | 25 |

  At 12 kills a minute that is a Rare about every 15 min in region 3, an Epic
  about every 35 min in region 4, a Legendary about every 1.4 h and a Mythic
  about every 6.3 h in region 6 (~60 % of weapon drops are the player's own
  class once classed).
- **Consumable rarity:** tiers 1-3 `6000 / 3000 / 800 / 200 / 0 / 0`; tier 4
  `5000 / 3200 / 1300 / 400 / 90 / 10`; tier 5 `4500 / 3300 / 1500 / 530 / 150 /
  20`; tier 6 `4000 / 3300 / 1800 / 650 / 220 / 30`.
- Every row sums to 10,000; the Rare-or-better share never falls as the tier
  rises and Common never rises; Legendary weapons start at tier 3, Mythic at
  tier 4, consumables stop at Epic below tier 4. A `static_assert` checks all
  of it.
- **Consumables stack:** one canonical number per rarity and type (HP: 001,
  031, 056, 076, 089, 097; MP: 003, 033, 057, 078, 090, 099). Any consumable key
  maps onto it (`CanonicalItem`), so only these 12 `items/c_NNN.bin` files are
  ever shown. Older bags are merged on load.
- **Rolling:** `RollKillDrop(tier, weapon_class, rng)` (also `RollWeapon`,
  `RollConsumable`) takes any callable that returns a `uint32_t`, or the
  built-in xorshift `LootRng`: the drop kind, then the rarity, then a number
  uniform in that rarity's band (weapons) or the canonical number
  (consumables). Tests inject fixed sequences.
- **Paths:**
  - `ItemRelPath()` gives `items/w_van_007.bin`.
  - `ItemPath()` gives `/sdcard/rpg_assets/items/w_van_007.bin`.
  - Both write into a caller buffer (`kPathMax` 64 always fits) and allocate
    nothing.

## Overwrite roadmap

The owner authorised replacing the Phase 4 lane RPG (CLAUDE.md rules 33-34). PR
A only adds the contract above; the running tab is unchanged.

- **PR B (core engine, save v3, classes) — done:**
  - `rpg_types.h`, `rpg_data.h` and `rpg_engine.*` are the v2 engine: fixed
    20 ms platformer physics (gravity, coyote time, jump buffer, double jump,
    one-way ledges, ladders / ropes), EVADE (0.35 s i-frames, 1.8 s
    cooldown), mobs only through `CanSpawnMob()` (4-8 s respawn per slot),
    NPCs only through `CanSpawnNpc()`, drops through `RollKillDrop()` with the
    map's `LootTierOf()` tier, a 72 px loot magnet and a 2 s sweep.
  - Novice + 4 classes x 3 tiers (Lv 10 hub / Lv 30 hub or camp / Lv 60 safe
    zone). `CanEquipItem()`: a Novice equips Common weapons of any class and
    all consumables; tier 1+ equips every rarity of its own class.
    `GetHeroRenderDesc()` gives the hero / weapon paths, the per class / tier
    hand anchor (mirrored with the facing), layer, swing and offsets.
  - `rpg_save.*` is v3 (320 bytes). v1 / v2 blobs (NVS and `rpg.sav`)
    migrate to a Novice in `hub_city`, keeping level, EXP, HP, coins, kills,
    steps and the mappable items.
  - `rpg_index.h` / `rpg_cache.*` load RPGS files through
    `ProbeSpriteFile()` / `LoadSpriteFile()` into a 320 KB LRU PSRAM cache and
    stream maps row by row into one 192,000-byte PSRAM buffer; `index.txt` and
    TMA1 sheets are gone. `scripts/convert_rpg_sprites.py` is a deprecation
    stub; `scripts/rpg_v2_format.py check <dir>` validates a card folder.
  - `rpg_v2_contract.cc` is removed (the engine and cache include the
    headers).
  - `rpg_render.*` / `rpg_art.*` and `rpg_page.*` / the `self.rpg.*` tools
    got minimal adapters only.
- **PR C (23 hunting maps and safe-zone travel):**
  - Build the map scenes around the `MapReader` backdrop (PR B already streams
    it into the far layer, procedural art when it is missing).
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
