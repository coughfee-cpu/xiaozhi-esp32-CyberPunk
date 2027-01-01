#ifndef CYBERDECK_TAMA_DATA_H
#define CYBERDECK_TAMA_DATA_H

#include <cstdint>

// Static content for the [ TAMA ] virtual pet: species, items, places, NPCs.
// Pure data (no ESP-IDF / LVGL), shared by the engine, the art generator and
// the UI.
namespace tama {

// 7 egg lines ("egg_1".."egg_7"), 20 species slots each. Slots 0-12 of every
// line keep the original layout (0 egg, 1 baby, 2-4 teens, 5-12 adults), so
// saves and SD art from before the Stage I-VI upgrade still match; the new
// stages were appended as slots 13-19.
constexpr int kEggTypes = 7;
constexpr int kLocalSpecies = 20;
constexpr int kSpeciesTotal = kEggTypes * kLocalSpecies;
constexpr int kLegacyLocals = 13;      // slots that existed before the upgrade
constexpr int kTeenFirst = 2;          // Stage III: slots 2-4
constexpr int kAdultFirst = 5;         // Stage IV: slots 5-12
constexpr int kAdults = 8;
constexpr int kSlotBaby2 = 13;         // Stage II
constexpr int kPerfectFirst = 14;      // Stage V: slots 14-16
constexpr int kUltimateFirst = 17;     // Stage VI: slots 17-18
constexpr int kSlotSuper = 19;         // Super Ultimate

// Stage I = kBaby, II = kBaby2, III = kTeen (child), IV = kAdult, V = kPerfect,
// VI = kUltimate, then kSuper. Ordered: "stage >= Stage::kAdult" = IV or later.
enum class Stage : uint8_t { kEgg = 0, kBaby, kBaby2, kTeen, kAdult, kPerfect, kUltimate, kSuper };
constexpr int kStages = 8;

inline Stage StageOf(int local) {
    if (local <= 0) return Stage::kEgg;
    if (local == 1) return Stage::kBaby;
    if (local < kAdultFirst) return Stage::kTeen;
    if (local < kSlotBaby2) return Stage::kAdult;
    if (local == kSlotBaby2) return Stage::kBaby2;
    if (local < kUltimateFirst) return Stage::kPerfect;
    if (local < kSlotSuper) return Stage::kUltimate;
    return Stage::kSuper;
}
inline bool IsBabyStage(Stage s) { return s == Stage::kBaby || s == Stage::kBaby2; }
inline bool AtLeast(Stage s, Stage min) { return static_cast<uint8_t>(s) >= static_cast<uint8_t>(min); }
// "I".."VI", "Egg", "Super".
inline const char* StageRoman(Stage s) {
    static constexpr const char* kNames[kStages] = {"Egg", "I", "II", "III", "IV", "V", "VI", "Super"};
    return kNames[static_cast<int>(s)];
}

// Egg lines, in order: species id prefix "egg_1".."egg_7" (see the README table).
inline constexpr const char* kEggNames[kEggTypes] = {
    "Neon Bio-Egg", "Chrome Core-Egg", "Plasma Ember-Egg", "Tide Circuit-Egg",
    "Glitch Void-Egg", "Solar Prism-Egg", "Omega Holo-Egg",
};

// Procedural body plans (tama_art.cc draws each one at 32 x 32).
enum class Shape : uint8_t {
    kEgg,
    kBlob,       // slime / grub
    kBot,        // small round robot
    kQuad,       // four-legged animal (fox, cat, wolf, lynx, pug)
    kBird,       // owl / tengu
    kCube,       // boxy robot
    kKnight,     // humanoid armour
    kSerpent,    // viper
    kSphere,     // floating orb
    kApe,        // big gorilla bot
    kMantis,     // insectoid
    kWorm,       // segmented caterpillar
    kCrt,        // retro CRT monitor buddy
};

// Feature bits layered on the shape.
enum Feature : uint32_t {
    kFeatCatEars = 1 << 0,
    kFeatFoxEars = 1 << 1,
    kFeatHorns = 1 << 2,
    kFeatAntenna = 1 << 3,
    kFeatWings = 1 << 4,
    kFeatTail = 1 << 5,
    kFeatVisor = 1 << 6,     // one wide eye band instead of two eyes
    kFeatSpikes = 1 << 7,
    kFeatMane = 1 << 8,
    kFeatBeak = 1 << 9,
    kFeatBolt = 1 << 10,     // lightning mark on the body
    kFeatDrip = 1 << 11,     // slime drips
    kFeatRust = 1 << 12,     // rust patches
    kFeatPattern = 1 << 13,  // spots (bio) / bands (chrome) on eggs
    kFeatFloppyEars = 1 << 14,
    kFeatBearEars = 1 << 15,
    kFeatHeadset = 1 << 16,
};

struct SpeciesInfo {
    const char* name;
    Shape shape;
    uint32_t features;
    uint32_t body;    // 0xRRGGBB
    uint32_t accent;
    uint32_t eye;
};

// Index = egg * kLocalSpecies + local. Slot layout of every line (kSlot*):
//   0 egg | 1 Stage I | 13 Stage II | 2-4 Stage III | 5-12 Stage IV | 14-16 Stage V
//   17-18 Stage VI | 19 Super Ultimate
// Slots 0-12 of the first two lines are the original 13 characters, unchanged
// (save files and /sdcard/tama/pet/ art keep working); 13-19 were appended.
// Keep one entry per line: tools/tama_assets.py parses this table.
inline constexpr SpeciesInfo kSpecies[kSpeciesTotal] = {
    // ---- egg_1: Neon Bio-Egg
    {"Neon Bio-Egg", Shape::kEgg, kFeatPattern, 0x39FF88, 0xFF2E97, 0x101020},
    {"Bit-Slime", Shape::kBlob, 0, 0x5CFFA8, 0x00F5FF, 0x0D0A1A},
    {"Volt-Kit", Shape::kQuad, kFeatFoxEars | kFeatTail | kFeatBolt, 0xFFC23F, 0x00F5FF, 0x0D0A1A},
    {"Byte-Pug", Shape::kQuad, kFeatFloppyEars | kFeatTail | kFeatHeadset, 0xE0A060, 0xFF2E97, 0x0D0A1A},
    {"Static-Grub", Shape::kWorm, kFeatAntenna, 0x9A8BFF, 0x39FF14, 0x0D0A1A},
    {"Kitsune-Prime", Shape::kQuad, kFeatFoxEars | kFeatTail | kFeatMane, 0xFF7A1C, 0xFFF0C0, 0x00F5FF},
    {"Neko-Runner", Shape::kQuad, kFeatCatEars | kFeatTail | kFeatVisor, 0x3A4A8E, 0xFF2E97, 0x00F5FF},
    {"Oni-Striker", Shape::kKnight, kFeatHorns | kFeatSpikes, 0xE0404A, 0xFFD600, 0x0D0A1A},
    {"Raijin-Wolf", Shape::kQuad, kFeatFoxEars | kFeatTail | kFeatBolt | kFeatMane, 0x6AB8FF, 0xFFD600, 0x0D0A1A},
    {"Cyber-Tengu", Shape::kBird, kFeatWings | kFeatBeak | kFeatVisor, 0x3A3A58, 0xFF2E97, 0xFFD600},
    {"Plasma-Lynx", Shape::kQuad, kFeatCatEars | kFeatTail | kFeatSpikes, 0xC060FF, 0x39FF14, 0x0D0A1A},
    {"Viper-Byte", Shape::kSerpent, kFeatHorns, 0x30D070, 0xFF2E97, 0x0D0A1A},
    {"Sludge-Byte", Shape::kBlob, kFeatDrip | kFeatSpikes, 0x8A9A30, 0xC060FF, 0x0D0A1A},
    {"Glow-Larva", Shape::kWorm, kFeatAntenna, 0x7CFFB8, 0xFF2E97, 0x0D0A1A},
    {"Kitsune-Nova", Shape::kQuad, kFeatFoxEars | kFeatTail | kFeatMane | kFeatWings, 0xFF9A3C, 0x00F5FF, 0xFFF0C0},
    {"Oni-Warlord", Shape::kKnight, kFeatHorns | kFeatSpikes | kFeatMane, 0xB02030, 0xFFD600, 0xFFD600},
    {"Hydra-Byte", Shape::kSerpent, kFeatHorns | kFeatSpikes | kFeatDrip, 0x20A060, 0xC060FF, 0xFF2E97},
    {"Raijin-Emperor", Shape::kQuad, kFeatFoxEars | kFeatTail | kFeatBolt | kFeatMane | kFeatWings, 0x3A8CFF, 0xFFD600, 0xFFFFFF},
    {"Neon-Leviathan", Shape::kSerpent, kFeatHorns | kFeatWings | kFeatBolt, 0x00C8B0, 0xFF2E97, 0xFFD600},
    {"Omni-Kitsune", Shape::kQuad, kFeatFoxEars | kFeatTail | kFeatMane | kFeatWings | kFeatBolt, 0xFFF0C0, 0xFF2E97, 0x00F5FF},
    // ---- egg_2: Chrome Core-Egg
    {"Chrome Core-Egg", Shape::kEgg, kFeatPattern, 0xC8D4E8, 0x00F5FF, 0x101020},
    {"Micro-Bot", Shape::kBot, kFeatAntenna, 0xC8D4E8, 0x00F5FF, 0x00F5FF},
    {"Drone-Pup", Shape::kBot, kFeatFloppyEars | kFeatTail | kFeatVisor, 0x90A0B8, 0xFF2E97, 0x00F5FF},
    {"Servo-Cub", Shape::kBot, kFeatBearEars, 0xB0B8C8, 0xFFD600, 0xFFD600},
    {"Rust-Cube", Shape::kCrt, kFeatAntenna, 0xC08050, 0x39FF14, 0x39FF14},
    {"Valkyrie-X", Shape::kKnight, kFeatWings | kFeatVisor, 0xE8F0FF, 0x00F5FF, 0x00F5FF},
    {"Chrono-Owl", Shape::kBird, kFeatWings | kFeatBeak, 0x9A7A50, 0xFFD600, 0x0D0A1A},
    {"Rex-Blaster", Shape::kQuad, kFeatSpikes | kFeatTail | kFeatVisor, 0x50B060, 0xFF2E97, 0xFFD600},
    {"Aegis-Knight", Shape::kKnight, kFeatHorns | kFeatVisor, 0x6070B0, 0xFFD600, 0x00F5FF},
    {"Neon-Mantis", Shape::kMantis, kFeatAntenna | kFeatWings, 0x50FF90, 0xFF2E97, 0x0D0A1A},
    {"Orbit-Sphinx", Shape::kSphere, kFeatWings | kFeatVisor, 0xE0C050, 0x00F5FF, 0x00F5FF},
    {"Giga-Gorilla", Shape::kApe, kFeatVisor | kFeatSpikes, 0x505868, 0xFF7A1C, 0xFF2E97},
    {"Scrap-Can", Shape::kCube, kFeatRust | kFeatAntenna, 0x8A8270, 0xC08050, 0x0D0A1A},
    {"Bolt-Bug", Shape::kMantis, kFeatAntenna, 0xA8B8D0, 0x00F5FF, 0x00F5FF},
    {"Valkyrie-Zero", Shape::kKnight, kFeatWings | kFeatVisor | kFeatHorns, 0xF0F8FF, 0xFF2E97, 0x00F5FF},
    {"Titan-Gorilla", Shape::kApe, kFeatVisor | kFeatSpikes | kFeatBolt, 0x384050, 0xFFD600, 0x00F5FF},
    {"Owl-Oracle", Shape::kBird, kFeatWings | kFeatBeak | kFeatVisor, 0x7A6040, 0x00F5FF, 0xFFD600},
    {"Aegis-Paladin", Shape::kKnight, kFeatHorns | kFeatVisor | kFeatWings | kFeatMane, 0x4050A0, 0xFFD23F, 0xFFFFFF},
    {"Orbit-Colossus", Shape::kSphere, kFeatWings | kFeatVisor | kFeatSpikes, 0xD0A030, 0xFF2E97, 0x00F5FF},
    {"Mecha-Seraph", Shape::kKnight, kFeatWings | kFeatVisor | kFeatBolt | kFeatHorns, 0xFFFFFF, 0xFFD600, 0xFF2E97},
    // ---- egg_3: Plasma Ember-Egg
    {"Plasma Ember-Egg", Shape::kEgg, kFeatPattern, 0xFF7A1C, 0xFFD600, 0x101020},
    {"Ember-Mote", Shape::kBlob, 0, 0xFF9A50, 0xFFD600, 0x0D0A1A},
    {"Flare-Pup", Shape::kQuad, kFeatFloppyEars | kFeatTail, 0xFF7A1C, 0xFFD600, 0x0D0A1A},
    {"Cinder-Bot", Shape::kBot, kFeatAntenna, 0xC05030, 0xFF9F1C, 0xFFD600},
    {"Soot-Grub", Shape::kWorm, kFeatSpikes, 0x705040, 0xFF5A1C, 0x0D0A1A},
    {"Blaze-Lynx", Shape::kQuad, kFeatCatEars | kFeatTail | kFeatSpikes, 0xFF5A1C, 0xFFD600, 0x0D0A1A},
    {"Magma-Ape", Shape::kApe, kFeatSpikes, 0x8A3020, 0xFF9F1C, 0xFFD600},
    {"Pyro-Tengu", Shape::kBird, kFeatWings | kFeatBeak, 0xD04020, 0xFFD600, 0x0D0A1A},
    {"Furnace-Can", Shape::kCube, kFeatRust | kFeatAntenna, 0x904830, 0xFF7A1C, 0xFFD600},
    {"Ash-Viper", Shape::kSerpent, kFeatHorns, 0x504040, 0xFF3B3B, 0xFFD600},
    {"Kiln-Knight", Shape::kKnight, kFeatHorns | kFeatVisor, 0xA04030, 0xFFD600, 0xFF9F1C},
    {"Spark-Mantis", Shape::kMantis, kFeatAntenna | kFeatWings, 0xFFB040, 0xFF2E97, 0x0D0A1A},
    {"Smog-Slime", Shape::kBlob, kFeatDrip, 0x6A6A50, 0xFF7A1C, 0x0D0A1A},
    {"Ember-Kit", Shape::kQuad, kFeatFoxEars, 0xFFA860, 0xFF3B3B, 0x0D0A1A},
    {"Inferno-Wolf", Shape::kQuad, kFeatFoxEars | kFeatTail | kFeatMane | kFeatBolt, 0xE03010, 0xFFD600, 0xFFD600},
    {"Phoenix-Drive", Shape::kBird, kFeatWings | kFeatBeak | kFeatMane, 0xFF6A20, 0xFFF0C0, 0x00F5FF},
    {"Volcano-Golem", Shape::kApe, kFeatSpikes | kFeatRust, 0x602818, 0xFF5A1C, 0xFFD600},
    {"Solar-Dragoon", Shape::kSerpent, kFeatHorns | kFeatWings | kFeatSpikes, 0xFF8A20, 0xFFD600, 0x00F5FF},
    {"Pyre-Sovereign", Shape::kKnight, kFeatHorns | kFeatWings | kFeatMane, 0xC02010, 0xFFD600, 0xFFFFFF},
    {"Nova-Phoenix", Shape::kBird, kFeatWings | kFeatBeak | kFeatMane | kFeatBolt, 0xFFE070, 0xFF3B3B, 0x00F5FF},
    // ---- egg_4: Tide Circuit-Egg
    {"Tide Circuit-Egg", Shape::kEgg, kFeatPattern, 0x2A8CFF, 0x00F5FF, 0x101020},
    {"Drip-Drop", Shape::kBlob, 0, 0x5AB0FF, 0x00F5FF, 0x0D0A1A},
    {"Bubble-Bot", Shape::kBot, kFeatAntenna, 0x80C8FF, 0xFF2E97, 0x00F5FF},
    {"Reef-Pup", Shape::kQuad, kFeatFloppyEars | kFeatTail, 0x3A9AD0, 0xFFD600, 0x0D0A1A},
    {"Kelp-Worm", Shape::kWorm, kFeatAntenna, 0x2AA080, 0x39FF14, 0x0D0A1A},
    {"Surf-Lynx", Shape::kQuad, kFeatCatEars | kFeatTail, 0x2A70C0, 0x00F5FF, 0xFFD600},
    {"Coral-Knight", Shape::kKnight, kFeatHorns, 0xFF7A9A, 0x00F5FF, 0x0D0A1A},
    {"Hydro-Owl", Shape::kBird, kFeatWings | kFeatBeak, 0x3A5A9A, 0x00F5FF, 0xFFD600},
    {"Eel-Byte", Shape::kSerpent, kFeatBolt, 0x205080, 0xFFD600, 0xFFD600},
    {"Abyss-Orb", Shape::kSphere, kFeatVisor, 0x1A2A5A, 0x00F5FF, 0x00F5FF},
    {"Tank-Crab", Shape::kCube, kFeatSpikes, 0xD05040, 0x00F5FF, 0x0D0A1A},
    {"Mist-Mantis", Shape::kMantis, kFeatWings, 0x90C0E0, 0xFF2E97, 0x0D0A1A},
    {"Bilge-Slime", Shape::kBlob, kFeatDrip | kFeatRust, 0x507060, 0x00F5FF, 0x0D0A1A},
    {"Ripple-Kit", Shape::kQuad, kFeatCatEars, 0x70B8F0, 0x00F5FF, 0x0D0A1A},
    {"Tsunami-Wolf", Shape::kQuad, kFeatFoxEars | kFeatTail | kFeatMane, 0x1A60D0, 0xFFFFFF, 0x00F5FF},
    {"Kraken-Core", Shape::kSphere, kFeatSpikes | kFeatVisor, 0x402A70, 0x00F5FF, 0xFF2E97},
    {"Leviathan-Mk2", Shape::kSerpent, kFeatHorns | kFeatSpikes, 0x1A4A80, 0x39FF14, 0xFFD600},
    {"Trident-Paladin", Shape::kKnight, kFeatHorns | kFeatVisor | kFeatWings, 0x2A80E0, 0xFFD600, 0x00F5FF},
    {"Deep-Sea-Titan", Shape::kApe, kFeatVisor | kFeatSpikes, 0x1A3050, 0x00F5FF, 0x00F5FF},
    {"Ocean-Seraph", Shape::kBird, kFeatWings | kFeatBeak | kFeatMane | kFeatVisor, 0xA0E8FF, 0xFFD600, 0xFF2E97},
    // ---- egg_5: Glitch Void-Egg
    {"Glitch Void-Egg", Shape::kEgg, kFeatPattern, 0x5A3A9A, 0xFF2E97, 0x101020},
    {"Null-Blip", Shape::kBlob, 0, 0x8A6AD0, 0xFF2E97, 0x0D0A1A},
    {"Hex-Imp", Shape::kKnight, kFeatHorns, 0x6A4AB0, 0x39FF14, 0xFFD600},
    {"Static-Bat", Shape::kBird, kFeatWings, 0x4A3A6A, 0xFF2E97, 0xFF3B3B},
    {"Bug-Crawler", Shape::kMantis, kFeatAntenna, 0x5A7A3A, 0xC060FF, 0x0D0A1A},
    {"Shade-Cat", Shape::kQuad, kFeatCatEars | kFeatTail | kFeatVisor, 0x2A1A4A, 0xC060FF, 0x39FF14},
    {"Wraith-Knight", Shape::kKnight, kFeatHorns | kFeatVisor | kFeatSpikes, 0x3A2A5A, 0xFF3B3B, 0xFF3B3B},
    {"Virus-Viper", Shape::kSerpent, kFeatHorns | kFeatSpikes, 0x6A2A8A, 0x39FF14, 0xFFD600},
    {"Trojan-Cube", Shape::kCube, kFeatVisor | kFeatAntenna, 0x4A4A5A, 0xFF2E97, 0xFF3B3B},
    {"Grim-Owl", Shape::kBird, kFeatWings | kFeatBeak | kFeatHorns, 0x2A2A3A, 0xC060FF, 0xFFD600},
    {"Daemon-Ape", Shape::kApe, kFeatHorns | kFeatSpikes, 0x4A1A3A, 0xFF3B3B, 0xFFD600},
    {"Phase-Orb", Shape::kSphere, kFeatVisor | kFeatWings, 0x7A4AD0, 0x00F5FF, 0xFF2E97},
    {"Glitch-Ooze", Shape::kBlob, kFeatDrip | kFeatSpikes, 0x5A4A7A, 0x39FF14, 0x0D0A1A},
    {"Bit-Wisp", Shape::kSphere, kFeatAntenna, 0xB090FF, 0xFF2E97, 0x0D0A1A},
    {"Nightmare-Lynx", Shape::kQuad, kFeatCatEars | kFeatTail | kFeatSpikes | kFeatMane, 0x2A0A3A, 0xFF2E97, 0xFF3B3B},
    {"Rootkit-Lord", Shape::kKnight, kFeatHorns | kFeatVisor | kFeatWings, 0x1A1A2A, 0x39FF14, 0x39FF14},
    {"Worm-Hydra", Shape::kWorm, kFeatHorns | kFeatSpikes, 0x5A2A6A, 0xFF3B3B, 0xFFD600},
    {"Blackout-Dragon", Shape::kSerpent, kFeatHorns | kFeatWings | kFeatSpikes, 0x0A0A1A, 0xC060FF, 0xFF3B3B},
    {"Abyss-Emperor", Shape::kKnight, kFeatHorns | kFeatWings | kFeatMane | kFeatVisor, 0x2A1A3A, 0xFF2E97, 0xFFD600},
    {"Zero-Day", Shape::kSphere, kFeatWings | kFeatSpikes | kFeatVisor | kFeatBolt, 0x101018, 0xFF3B3B, 0x00F5FF},
    // ---- egg_6: Solar Prism-Egg
    {"Solar Prism-Egg", Shape::kEgg, kFeatPattern, 0xFFE070, 0xFFFFFF, 0x101020},
    {"Sun-Speck", Shape::kBlob, 0, 0xFFE890, 0xFF7A1C, 0x0D0A1A},
    {"Halo-Bot", Shape::kBot, kFeatAntenna, 0xF0E0A0, 0xFFD600, 0x00F5FF},
    {"Lumi-Pup", Shape::kQuad, kFeatFloppyEars | kFeatTail, 0xFFF0C0, 0xFF7A1C, 0x0D0A1A},
    {"Prism-Moth", Shape::kMantis, kFeatWings, 0xE0C0FF, 0xFFD600, 0x0D0A1A},
    {"Sun-Lion", Shape::kQuad, kFeatCatEars | kFeatTail | kFeatMane, 0xFFC040, 0xFF7A1C, 0x0D0A1A},
    {"Angel-Knight", Shape::kKnight, kFeatWings | kFeatVisor, 0xFFFFFF, 0xFFD600, 0x00F5FF},
    {"Dawn-Hawk", Shape::kBird, kFeatWings | kFeatBeak, 0xFFB060, 0xFFFFFF, 0x0D0A1A},
    {"Mirror-Cube", Shape::kCube, kFeatVisor, 0xD0E0F0, 0xFFD600, 0x00F5FF},
    {"Star-Orb", Shape::kSphere, kFeatWings, 0xFFF080, 0xFF2E97, 0x0D0A1A},
    {"Gilded-Ape", Shape::kApe, kFeatVisor, 0xC0A040, 0xFFFFFF, 0x00F5FF},
    {"Beam-Serpent", Shape::kSerpent, kFeatBolt, 0xFFE0A0, 0x00F5FF, 0x0D0A1A},
    {"Wax-Blob", Shape::kBlob, kFeatDrip, 0xE0D0A0, 0xFF7A1C, 0x0D0A1A},
    {"Glim-Kit", Shape::kQuad, kFeatFoxEars, 0xFFF4B0, 0xFFD600, 0x0D0A1A},
    {"Radiant-Lion", Shape::kQuad, kFeatCatEars | kFeatTail | kFeatMane | kFeatWings, 0xFFD040, 0xFFFFFF, 0x00F5FF},
    {"Seraph-Guard", Shape::kKnight, kFeatWings | kFeatVisor | kFeatHorns, 0xFFF8E0, 0xFFD600, 0x00F5FF},
    {"Aurora-Moth", Shape::kMantis, kFeatWings | kFeatAntenna | kFeatBolt, 0xC0A0FF, 0x00F5FF, 0xFFD600},
    {"Corona-Sphinx", Shape::kSphere, kFeatWings | kFeatVisor | kFeatMane, 0xFFD000, 0xFF7A1C, 0x00F5FF},
    {"Zenith-Archon", Shape::kKnight, kFeatWings | kFeatVisor | kFeatMane, 0xFFFFFF, 0xFF7A1C, 0xFFD600},
    {"Prism-Sovereign", Shape::kBird, kFeatWings | kFeatBeak | kFeatMane | kFeatVisor, 0xFFFFFF, 0xFF2E97, 0x00F5FF},
    // ---- egg_7: Omega Holo-Egg
    {"Omega Holo-Egg", Shape::kEgg, kFeatPattern, 0xC0FFFF, 0xFF2E97, 0x101020},
    {"Holo-Bit", Shape::kBlob, 0, 0xA0FFF0, 0xFF2E97, 0x0D0A1A},
    {"Pixel-Fox", Shape::kQuad, kFeatFoxEars | kFeatTail, 0x60F0E0, 0xFF2E97, 0x0D0A1A},
    {"Synth-Bot", Shape::kBot, kFeatAntenna | kFeatHeadset, 0xB0B0FF, 0x39FF14, 0x00F5FF},
    {"Cassette-CRT", Shape::kCrt, kFeatAntenna, 0x8080A0, 0xFF2E97, 0x39FF14},
    {"Arcade-Knight", Shape::kKnight, kFeatVisor | kFeatSpikes, 0x40D0C0, 0xFF2E97, 0xFFD600},
    {"Vapor-Cat", Shape::kQuad, kFeatCatEars | kFeatTail | kFeatHeadset, 0xFF90E0, 0x00F5FF, 0x0D0A1A},
    {"Holo-Tengu", Shape::kBird, kFeatWings | kFeatBeak | kFeatVisor, 0x60A0FF, 0xFF2E97, 0xFFD600},
    {"Laser-Viper", Shape::kSerpent, kFeatBolt | kFeatHorns, 0x40FF90, 0xFF2E97, 0xFFD600},
    {"Disco-Orb", Shape::kSphere, kFeatSpikes, 0xE0E0FF, 0xFF2E97, 0x00F5FF},
    {"Synth-Ape", Shape::kApe, kFeatVisor | kFeatHeadset, 0x6040A0, 0x00F5FF, 0x39FF14},
    {"Neon-Locust", Shape::kMantis, kFeatAntenna | kFeatWings, 0x39FF14, 0xFF2E97, 0x0D0A1A},
    {"Lag-Slime", Shape::kBlob, kFeatDrip | kFeatAntenna, 0x80A0C0, 0xFF2E97, 0x0D0A1A},
    {"Glitch-Kit", Shape::kQuad, kFeatCatEars | kFeatVisor, 0x90F0FF, 0xFF2E97, 0x0D0A1A},
    {"Chroma-Wolf", Shape::kQuad, kFeatFoxEars | kFeatTail | kFeatMane | kFeatVisor, 0x40C0FF, 0xFF2E97, 0xFFD600},
    {"Mega-Arcade", Shape::kCube, kFeatVisor | kFeatAntenna | kFeatBolt, 0x3030A0, 0x39FF14, 0xFF2E97},
    {"Hologram-Hydra", Shape::kSerpent, kFeatHorns | kFeatWings, 0xA0FFFF, 0xC060FF, 0xFF2E97},
    {"Synthwave-Titan", Shape::kKnight, kFeatHorns | kFeatWings | kFeatVisor, 0xFF2E97, 0x00F5FF, 0xFFD600},
    {"Vector-Dragon", Shape::kSerpent, kFeatHorns | kFeatWings | kFeatSpikes | kFeatBolt, 0x00F5FF, 0xFF2E97, 0xFFD600},
    {"Omega-Glitch", Shape::kKnight, kFeatHorns | kFeatWings | kFeatVisor | kFeatBolt | kFeatMane, 0xFFFFFF, 0xFF2E97, 0x00F5FF},
};

inline const SpeciesInfo& Species(int egg, int local) {
    return kSpecies[egg * kLocalSpecies + local];
}

// Teen branch from care mistakes (CM) during the baby stage.
inline int TeenFor(int baby_cm) { return kTeenFirst + (baby_cm == 0 ? 0 : baby_cm <= 2 ? 1 : 2); }

// Adult branch: [teen 0..2][good care][active]. Good care = CM <= 2 during the
// teen stage; active = >= kActiveSteps QMI8658 steps during the teen stage.
// Every adult (5..12) is reachable.
constexpr int kGoodCareMaxCm = 2;
constexpr uint32_t kActiveSteps = 3000;
inline constexpr uint8_t kAdultBranch[3][2][2] = {
    //            bad care        good care
    //         {lazy, active},  {lazy, active}
    /* teen0 */ {{10, 8}, {6, 5}},
    /* teen1 */ {{11, 9}, {6, 7}},
    /* teen2 */ {{12, 10}, {11, 8}},
};

inline int AdultFor(int teen_local, int teen_cm, uint32_t teen_steps) {
    int t = teen_local - kTeenFirst;
    if (t < 0 || t > 2) {
        t = 0;
    }
    return kAdultBranch[t][teen_cm <= kGoodCareMaxCm ? 1 : 0][teen_steps >= kActiveSteps ? 1 : 0];
}

// ---------------------------------------------------------------- Stage I-VI
// Care score for the branch choices: care mistakes, plus every 3 overfeeds
// (feeding a full pet) and every 2 sleep disturbances (waking it to play).
inline int CareScore(int cm, int overfeeds, int disturb) { return cm + overfeeds / 3 + disturb / 2; }

// Battle record -> chance that a due evolution from Stage IV up happens:
// win ratio >= 80 % guaranteed, 60-79 % 50 %, 40-59 % 25 %, < 40 % none.
inline int WinRatioPercent(uint32_t wins, uint32_t battles) {
    return battles == 0 ? 0 : static_cast<int>(wins * 100u / battles);
}
inline int WinChancePercent(uint32_t wins, uint32_t battles) {
    const int r = WinRatioPercent(wins, battles);
    return battles == 0 ? 0 : r >= 80 ? 100 : r >= 60 ? 50 : r >= 40 ? 25 : 0;
}
constexpr uint16_t kBattlesForPerfect = 10;   // IV -> V: battles fought in Stage IV
constexpr uint16_t kBattlesForUltimate = 15;  // V -> VI
constexpr uint16_t kBattlesForSuper = 20;     // VI -> Super (+ a Mega Masters trophy)
constexpr uint32_t kEvoRetryMinutes = 12 * 60;  // after a failed evolution roll
constexpr int kActiveTrainings = 12;          // "trained" for the IV branch
constexpr int kEliteTrainings = 20;           // "trained" for the V branch
constexpr int kMaxEffort = 4;                 // effort hearts

inline int PerfectFor(int score, int trainings) {
    const bool good = score <= 2, trained = trainings >= kActiveTrainings;
    return kPerfectFirst + (good && trained ? 0 : (good || trained) ? 1 : 2);
}
inline int UltimateFor(int score, int trainings) {
    return score <= 2 && trainings >= kEliteTrainings ? kUltimateFirst : kUltimateFirst + 1;
}

// Slots of one stage inside a line.
inline void StageSlots(Stage s, int& first, int& count) {
    switch (s) {
        case Stage::kEgg: first = 0; count = 1; return;
        case Stage::kBaby: first = 1; count = 1; return;
        case Stage::kBaby2: first = kSlotBaby2; count = 1; return;
        case Stage::kTeen: first = kTeenFirst; count = 3; return;
        case Stage::kAdult: first = kAdultFirst; count = kAdults; return;
        case Stage::kPerfect: first = kPerfectFirst; count = 3; return;
        case Stage::kUltimate: first = kUltimateFirst; count = 2; return;
        default: first = kSlotSuper; count = 1; return;
    }
}

// ---------------------------------------------------------- retired slots
// PR #65: egg1_04 / egg2_04 (Stage III) and egg1_12 / egg2_12 (Stage IV) left the
// roster. Their kSpecies rows stay (the table layout, save slot numbers and
// tools/tama_assets.py parsing are fixed), but nothing evolves into, meets,
// fights beside or picks them: every branch, random pick, SD table row and old
// save maps to the nearest live slot of the same stage in the same line.
constexpr int kRetiredSlots = 4;
constexpr bool SlotRetired(int egg, int local) {
    return (egg == 0 || egg == 1) && (local == kTeenFirst + 2 || local == kAdultFirst + kAdults - 1);
}
constexpr int LiveLocal(int egg, int local) {
    return !SlotRetired(egg, local) ? local : local == kTeenFirst + 2 ? kTeenFirst + 1 : kAdultFirst + kAdults - 2;
}
constexpr int LiveSpecies(int index) {
    return index < 0 || index >= kSpeciesTotal
               ? index
               : (index / kLocalSpecies) * kLocalSpecies + LiveLocal(index / kLocalSpecies, index % kLocalSpecies);
}
constexpr int kSpeciesLive = kSpeciesTotal - kRetiredSlots;
static_assert(!SlotRetired(0, LiveLocal(0, 4)) && !SlotRetired(1, LiveLocal(1, 12)), "live replacement");

// The pick-th (mod the live count) live slot of stage `s` in line `egg`.
inline int LiveSlotOfStage(int egg, Stage s, uint32_t pick) {
    int first = 0, count = 1;
    StageSlots(s, first, count);
    int live = 0;
    for (int i = 0; i < count; i++) live += SlotRetired(egg, first + i) ? 0 : 1;
    int n = static_cast<int>(pick % static_cast<uint32_t>(live));
    for (int i = 0; i < count; i++) {
        if (SlotRetired(egg, first + i)) continue;
        if (n-- == 0) return first + i;
    }
    return first;
}
inline int LiveCountOfStage(int egg, Stage s) {
    int first = 0, count = 1;
    StageSlots(s, first, count);
    int live = 0;
    for (int i = 0; i < count; i++) live += SlotRetired(egg, first + i) ? 0 : 1;
    return live;
}

// Battle attributes: Vaccine beats Virus, Virus beats Data, Data beats Vaccine.
// Stages I-II are Free (no advantage either way).
enum class Attr : uint8_t { kVaccine = 0, kData, kVirus, kFree };
inline Attr AttrOf(int egg, int local) {
    const Stage s = StageOf(local);
    return s == Stage::kEgg || IsBabyStage(s) ? Attr::kFree : static_cast<Attr>((egg * 5 + local) % 3);
}
inline const char* AttrName(Attr a) {
    static constexpr const char* kNames[4] = {"Vaccine", "Data", "Virus", "Free"};
    return kNames[static_cast<int>(a)];
}
// +1 when `a` has the advantage over `b`, -1 when `b` has it, else 0.
inline int Advantage(Attr a, Attr b) {
    if (a == Attr::kFree || b == Attr::kFree || a == b) return 0;
    const bool a_wins = (a == Attr::kVaccine && b == Attr::kVirus) || (a == Attr::kVirus && b == Attr::kData) ||
                        (a == Attr::kData && b == Attr::kVaccine);
    return a_wins ? 1 : -1;
}

// Battle projectiles: optional SD frames /sdcard/tama_sprites/fx/shot_00..43.bin
// (16 x 16, tools/convert_tama_fx.py). Stage I-II always blow shot 0 (the
// bubble); Stage III+ get one of shots 1..43 from the species slot. A species
// folder's own shot.bin overrides this (TamaCache::shot).
constexpr int kShots = 44;
constexpr int kShotSize = 16;
// Every TAMA shot sheet (fx/shot_NN.bin, <species>/shot.bin) is drawn pointing
// LEFT; the page mirrors it only when it flies right (sprite_facing.h).
constexpr bool kShotArtFacesLeft = true;
inline int ShotFor(int egg, int local) {
    if (!AtLeast(StageOf(local), Stage::kTeen)) return 0;
    return (egg * 5 + local) % (kShots - 1) + 1;
}

// Colosseum cups: escalating rounds; a loss ends the run.
struct CupInfo {
    const char* name;
    Stage min_stage;
    uint8_t rounds;
    Stage foes[4];
    uint16_t credits;
    int8_t furn;   // furniture piece unlocked on the first win, -1 none
    int8_t furn2;
    int8_t bg;     // room unlocked on the first win, -1 none
};
constexpr int kCups = 4;
constexpr int kMaxCupRounds = 4;
inline constexpr CupInfo kCupTable[kCups] = {
    {"Rookie Cup", Stage::kBaby2, 3, {Stage::kTeen, Stage::kTeen, Stage::kAdult, Stage::kAdult}, 150, 6, -1, -1},
    {"Champion Cup", Stage::kAdult, 3, {Stage::kAdult, Stage::kAdult, Stage::kPerfect, Stage::kPerfect}, 300, -1, -1, 7},
    {"Ultimate Cup", Stage::kPerfect, 4, {Stage::kAdult, Stage::kPerfect, Stage::kPerfect, Stage::kUltimate}, 500, 9, -1, -1},
    {"Mega Masters", Stage::kUltimate, 4, {Stage::kPerfect, Stage::kUltimate, Stage::kUltimate, Stage::kSuper}, 1000, 11, -1, 9},
};
constexpr int kCupMegaMasters = 3;

// Stage lengths in simulated minutes.
constexpr uint32_t kEggMinutes = 3;
constexpr uint32_t kBabyMinutes = 60;
constexpr uint32_t kBaby2Minutes = 6 * 60;
constexpr uint32_t kTeenMinutes = 24 * 60;
constexpr uint32_t kAdultMinutes = 36 * 60;
constexpr uint32_t kPerfectMinutes = 48 * 60;
constexpr uint32_t kUltimateMinutes = 72 * 60;
// Minutes a stage lasts before the next evolution check (0 = final stage).
inline uint32_t StageMinutes(Stage s) {
    switch (s) {
        case Stage::kEgg: return kEggMinutes;
        case Stage::kBaby: return kBabyMinutes;
        case Stage::kBaby2: return kBaby2Minutes;
        case Stage::kTeen: return kTeenMinutes;
        case Stage::kAdult: return kAdultMinutes;
        case Stage::kPerfect: return kPerfectMinutes;
        case Stage::kUltimate: return kUltimateMinutes;
        default: return 0;
    }
}

// ---------------------------------------------------------------- food
// No pork, gelatin or alcohol anywhere on the menu (PR #37: Matcha-Gel became
// Matcha-Agar; dumplings and katsu are chicken).
struct FoodInfo {
    const char* name;
    uint16_t price;   // credits; 0 = free / unlimited
    uint8_t hunger;   // restored
    uint8_t happy;    // restored
};
constexpr int kFoods = 10;
inline constexpr FoodInfo kFoodTable[kFoods] = {
    {"Cyber-Ration", 0, 1, 0},
    {"Synth-Noodles", 10, 2, 0},
    {"Byte-Burger", 20, 3, 0},
    {"Nano-Bento", 35, 5, 1},
    {"Tempura-Chips", 12, 2, 0},
    {"Katsu-Don", 28, 4, 0},  // chicken
    {"Plasma-Curry", 30, 4, 1},
    {"Data-Dumplings", 18, 3, 0},  // chicken
    {"Grid-Wrap", 15, 2, 1},
    {"Wagyu-Skewer", 45, 5, 2},
};
constexpr int kSnacks = 10;
inline constexpr FoodInfo kSnackTable[kSnacks] = {
    {"Neon-Boba", 15, 0, 1},
    {"Plasma-Donut", 25, 0, 2},
    {"Volt-Candy", 40, 0, 3},
    {"Matcha-Agar", 12, 0, 1},  // agar: plant-based
    {"Holo-Mochi", 22, 0, 2},
    {"Byte-Pudding", 20, 0, 2},
    {"Cyber-Taiyaki", 26, 0, 2},
    {"Pixel-Ice", 18, 0, 1},
    {"Spark-Cookie", 10, 0, 1},
    {"Yuzu-Fizz", 30, 0, 2},
};
// Food icons: index 0..kFoods-1 = meals, kFoods.. = snacks.
constexpr int kFoodIcons = kFoods + kSnacks;

// Favourite meal / snack per species (-1 for eggs). Feeding one gives an extra
// happiness heart and a celebration jump.
struct Favorite {
    int8_t meal;
    int8_t snack;
};
inline constexpr Favorite kLegacyFavorites[kEggTypes > 1 ? 2 * kLegacyLocals : 0] = {
    // Neon Bio-Egg line
    {-1, -1}, {1, 4}, {4, 2}, {2, 5}, {8, 3}, {3, 6}, {5, 7}, {6, 8}, {9, 2}, {7, 9}, {6, 1}, {8, 0}, {0, 3},
    // Chrome Core-Egg line
    {-1, -1}, {0, 8}, {2, 7}, {1, 5}, {4, 0}, {9, 9}, {3, 3}, {9, 1}, {5, 6}, {8, 0}, {7, 4}, {6, 5}, {0, 2},
};
// Legacy characters keep their hand-picked favourites; the rest use a fixed formula.
inline Favorite FavoriteOf(int egg, int local) {
    if (local <= 0) return {-1, -1};
    if (egg < 2 && local < kLegacyLocals) return kLegacyFavorites[egg * kLegacyLocals + local];
    return {static_cast<int8_t>((egg * 7 + local * 3) % 10), static_cast<int8_t>((egg * 3 + local * 7 + 1) % 10)};
}

// ---------------------------------------------------------------- legacy wearables
// PR #42: the 30 head wearables (10 kinds x 3 colours) are gone. Their ids
// 0..29 and the `wear_owned` bits only matter for loading an old save, which
// maps each owned kind onto an everyday furniture piece (LegacyWearFurniture).
constexpr int kWearKinds = 10;
constexpr int kWearables = 30;  // legacy id range; furniture ids start here

// ---------------------------------------------------------------- rooms
constexpr int kBackgrounds = 10;
inline constexpr const char* kBackgroundNames[kBackgrounds] = {
    "Neon Loft", "Rain Alley", "Synth Grid", "Akiba Night", "Chrome Lab",
    "Sky-Spire", "Sewer Glow", "Arcade", "Server Garden", "Dead-Grid",
};
inline uint16_t BackgroundPrice(int index) { return index == 0 ? 0 : static_cast<uint16_t>(80 + index * 20); }

// ---------------------------------------------------------------- PR #37 catalog
// More meals and snacks, supplements, accessories and festival rooms. The
// original 10 + 10 foods and 10 rooms keep their indices (save
// layout, SD art file numbers); the new ones are appended after them and
// reuse an existing food icon each.
constexpr int kExtraMeals = 8;
inline constexpr FoodInfo kExtraMealTable[kExtraMeals] = {
    {"Chicken Rice", 22, 4, 0},
    {"Cheese Bento", 32, 4, 1},
    {"Fried Noodles", 16, 3, 0},
    {"Grilled Fish", 38, 5, 1},
    {"Egg Toast", 10, 2, 0},
    {"Veggie Pasta", 24, 3, 1},
    {"Curry Puff Bowl", 26, 4, 0},
    {"Nasi Lemak", 30, 4, 1},
};
inline constexpr uint8_t kExtraMealIcon[kExtraMeals] = {5, 3, 1, 9, 8, 1, 6, 3};
constexpr int kMeals = kFoods + kExtraMeals;  // FEED / SHOP meal ids 0..kMeals-1
inline const FoodInfo& MealInfo(int i) { return i < kFoods ? kFoodTable[i] : kExtraMealTable[i - kFoods]; }
inline int MealIcon(int i) { return i < kFoods ? i : kExtraMealIcon[i - kFoods]; }

constexpr int kExtraSnacks = 6;
inline constexpr FoodInfo kExtraSnackTable[kExtraSnacks] = {
    {"Waffle", 16, 0, 1},
    {"Cupcake", 20, 0, 2},
    {"Apple Pie", 24, 0, 2},
    {"Popcorn", 12, 0, 1},
    {"Kuih Lapis", 18, 0, 2},
    {"Mooncake", 28, 0, 2},
};
inline constexpr uint8_t kExtraSnackIcon[kExtraSnacks] = {6, 5, 1, 2, 4, 8};  // + kFoods
constexpr int kAllSnacks = kSnacks + kExtraSnacks;  // snack ids 0..kAllSnacks-1
inline const FoodInfo& SnackInfo(int i) { return i < kSnacks ? kSnackTable[i] : kExtraSnackTable[i - kSnacks]; }
inline int SnackIcon(int i) { return kFoods + (i < kSnacks ? i : kExtraSnackIcon[i - kSnacks]); }

// Supplements: bought in the SHOP, used from FEED > SUPP (awake pets only).
enum class SuppEffect : uint8_t { kVitamin, kStamina, kElectrolyte, kStrength, kProtein, kBalm };
struct SuppInfo {
    const char* name;
    uint16_t price;
    SuppEffect effect;
    const char* hint;  // shop row
    uint8_t icon;      // food icon index
};
constexpr int kSupps = 6;
inline constexpr SuppInfo kSuppTable[kSupps] = {
    {"Vitamin Drop", 25, SuppEffect::kVitamin, "+1 HUN +1 HAP", kFoods + 2},
    {"Stamina Tea", 40, SuppEffect::kStamina, "+2 DP", kFoods + 3},
    {"Electrolyte Drink", 30, SuppEffect::kElectrolyte, "+1 DP +1 HAP", kFoods + 9},
    {"Strength Tonic", 45, SuppEffect::kStrength, "+1 STR", kFoods + 0},
    {"Protein Bite", 35, SuppEffect::kProtein, "+1 EFF +1g", kFoods + 8},
    {"Herbal Balm", 60, SuppEffect::kBalm, "cures sick", kFoods + 4},
};

// Festival rooms (tama_season.h order): room ids kBackgrounds..kRooms-1, drawn
// procedurally only (no /sdcard/tama/ file). bg_owned has exactly 16 bits.
constexpr int kFestivalRooms = 6;
constexpr int kRooms = kBackgrounds + kFestivalRooms;
static_assert(kRooms <= 16, "bg_owned is a uint16_t");
inline constexpr const char* kFestivalRoomNames[kFestivalRooms] = {
    "Xmas Tree Loft", "New Year Skyline", "Lantern Street", "Raya Kampung", "Pumpkin Arcade", "Diya Courtyard",
};
inline const char* RoomName(int i) {
    return i >= kBackgrounds && i < kRooms ? kFestivalRoomNames[i - kBackgrounds]
                                           : kBackgroundNames[i >= 0 && i < kBackgrounds ? i : 0];
}
inline uint16_t RoomPrice(int i) { return i >= kBackgrounds ? 150 : BackgroundPrice(i); }
// festival 1..6 (season::Festival) <-> room id
inline int FestivalRoom(int festival) { return festival >= 1 && festival <= kFestivalRooms ? kBackgrounds + festival - 1 : -1; }

// House furniture (PR #42; replaces the PR #37 head accessories). One piece
// stands in the room at a time, behind the pet. Storage reuses the accessory
// slots so a v8 save keeps its size: piece k is bit k of `acc_owned`, and the
// placed piece is `wear_equipped` = kWearables + k (-1 none). Pieces 0..8 are
// the old accessory slots (a bought Santa Hat is now the Mini Fireplace, ...),
// 9..11 are new. Seasonal pieces 0..5 follow season::Festival 1..6.
enum class FurnKind : uint8_t {
    kFireplace, kBalloonStand, kLanternStand, kPelitaStand, kPumpkinLamp, kDiyaRack,
    kArcade, kPlant, kBeanbag, kRetroTv, kFloorLamp, kBookshelf,
};
constexpr int kFurniture = 12;
constexpr int kSeasonalFurniture = 6;
constexpr int kFurnIdEnd = kWearables + kFurniture;  // wear_equipped range end
static_assert(kFurnIdEnd < 127, "wear_equipped is an int8_t");
static_assert(kFurniture <= 16, "acc_owned is a uint16_t");
struct FurnInfo {
    const char* name;
    uint16_t price;
    uint32_t color;    // main colour (tile hint)
    uint8_t festival;  // 0 everyday, else the season::Festival it is featured for
};
inline constexpr FurnInfo kFurnTable[kFurniture] = {
    {"Mini Fireplace", 90, 0xE8283C, 1},
    {"Party Balloon Stand", 70, 0xFF2E97, 2},
    {"Lantern Stand", 75, 0xE8283C, 3},
    {"Pelita Lamp Stand", 75, 0xFFB000, 4},
    {"Pumpkin Lamp", 70, 0xFF8A1C, 5},
    {"Diya Lamp Rack", 75, 0xFF9A1C, 6},
    {"Mini Arcade", 120, 0x00F0FF, 0},
    {"Potted Plant", 45, 0x39FF88, 0},
    {"Beanbag Cushion", 60, 0xC040FF, 0},
    {"Retro TV", 95, 0xFFD23F, 0},
    {"Floor Lamp", 55, 0xFFF0C0, 0},
    {"Bookshelf", 85, 0x8A5A2A, 0},
};
inline bool IsFurniturePiece(int piece) { return piece >= 0 && piece < kFurniture; }
inline const char* FurnName(int piece) { return IsFurniturePiece(piece) ? kFurnTable[piece].name : "?"; }
inline uint16_t FurnPrice(int piece) { return IsFurniturePiece(piece) ? kFurnTable[piece].price : 0; }
// festival 1..6 -> its seasonal piece, else -1
inline int FestivalFurniture(int festival) {
    for (int k = 0; k < kFurniture; k++) {
        if (kFurnTable[k].festival == festival && festival != 0) return k;
    }
    return -1;
}
// Old save: legacy wearable id 0..29 -> the everyday piece its kind becomes.
inline int LegacyWearFurniture(int wear) {
    return wear >= 0 && wear < kWearables ? kSeasonalFurniture + (wear / 3) % (kFurniture - kSeasonalFurniture) : -1;
}
// Stored `wear_equipped` <-> piece.
inline int FurnFromStored(int stored) { return stored >= kWearables && stored < kFurnIdEnd ? stored - kWearables : -1; }
inline int8_t FurnToStored(int piece) { return static_cast<int8_t>(IsFurniturePiece(piece) ? kWearables + piece : -1); }

// ---------------------------------------------------------------- exploration
constexpr int kDestinations = 5;
inline constexpr const char* kDestinationNames[kDestinations] = {
    "Neon Alley", "Akiba Grid", "Chrome Docks", "Sky-Spire", "Undercity Sewer",
};
// 10 exploration adults (2 per destination) + 2 hidden event characters.
constexpr int kNpcs = 12;
constexpr int kExploreNpcs = 10;
constexpr int kNpcGlitchPhantom = 10;  // late-night (22:00-04:00) lift / shake
constexpr int kNpcSolarKitsune = 11;   // 3,000+ daily steps
struct NpcInfo {
    const char* name;
    uint32_t accent;  // trait colour passed to the next generation when mating
};
inline constexpr NpcInfo kNpcTable[kNpcs] = {
    {"Byte-Neko", 0xFF2E97},    {"Ramen-Bot", 0xFF7A1C},     // Neon Alley
    {"Holo-Idol", 0xC040FF},    {"Pixel-Mage", 0x8A7BFF},    // Akiba Grid
    {"Harbor-Mech", 0x5AA8FF},  {"Shark-Punk", 0x00F0FF},    // Chrome Docks
    {"Aether-Seraph", 0xFFF0C0}, {"Cloud-Samurai", 0xE0E8F8}, // Sky-Spire
    {"Rat-Hacker", 0x6A7A20},   {"Slime-King", 0x39FF88},    // Undercity Sewer
    {"Glitch-Phantom", 0xFF3B3B}, {"Solar-Kitsune", 0xFFD23F},
};
constexpr int kMaxHearts = 5;

// ---------------------------------------------------------------- care rules
constexpr int kMaxStat = 5;   // hunger / happiness 0..5
constexpr int kMaxPoop = 4;
constexpr int kAlertLow = 1;  // alert when hunger or happiness <= 1 ...
constexpr int kAlertPoop = 2; // ... or poop >= 2
constexpr uint32_t kStepsPerCredit = 50;
constexpr uint32_t kCleanRoomPrice = 20;
constexpr uint32_t kMedicinePrice = kCleanRoomPrice;  // PR #59: MEDICINE replaced DEEP CLEAN, same price
constexpr uint32_t kStartCredits = 100;

}  // namespace tama

#endif  // CYBERDECK_TAMA_DATA_H
