#ifndef CYBERDECK_TAMA_DATA_H
#define CYBERDECK_TAMA_DATA_H

#include <cstdint>

// Static content for the [ TAMA ] virtual pet: species, items, places, NPCs.
// Pure data (no ESP-IDF / LVGL), shared by the engine, the art generator and
// the UI.
namespace tama {

constexpr int kEggTypes = 2;           // 0 Neon Bio-Egg, 1 Chrome Core-Egg
constexpr int kLocalSpecies = 13;      // per egg: 0 egg, 1 baby, 2-4 teens, 5-12 adults
constexpr int kSpeciesTotal = kEggTypes * kLocalSpecies;
constexpr int kTeenFirst = 2;
constexpr int kAdultFirst = 5;
constexpr int kAdults = 8;

enum class Stage : uint8_t { kEgg = 0, kBaby, kTeen, kAdult };

inline Stage StageOf(int local) {
    return local == 0 ? Stage::kEgg
           : local == 1 ? Stage::kBaby
           : local < kAdultFirst ? Stage::kTeen
                                 : Stage::kAdult;
}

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

// Index = egg * kLocalSpecies + local.
inline constexpr SpeciesInfo kSpecies[kSpeciesTotal] = {
    // ---- Neon Bio-Egg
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
    // ---- Chrome Core-Egg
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

// Stage lengths in simulated minutes.
constexpr uint32_t kEggMinutes = 3;
constexpr uint32_t kBabyMinutes = 60;
constexpr uint32_t kTeenMinutes = 24 * 60;

// ---------------------------------------------------------------- food
// No pork or alcohol anywhere on the menu.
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
    {"Data-Dumplings", 18, 3, 0},
    {"Grid-Wrap", 15, 2, 1},
    {"Wagyu-Skewer", 45, 5, 2},
};
constexpr int kSnacks = 10;
inline constexpr FoodInfo kSnackTable[kSnacks] = {
    {"Neon-Boba", 15, 0, 1},
    {"Plasma-Donut", 25, 0, 2},
    {"Volt-Candy", 40, 0, 3},
    {"Matcha-Gel", 12, 0, 1},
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
inline constexpr Favorite kFavorites[kSpeciesTotal] = {
    // Neon Bio-Egg line
    {-1, -1}, {1, 4}, {4, 2}, {2, 5}, {8, 3}, {3, 6}, {5, 7}, {6, 8}, {9, 2}, {7, 9}, {6, 1}, {8, 0}, {0, 3},
    // Chrome Core-Egg line
    {-1, -1}, {0, 8}, {2, 7}, {1, 5}, {4, 0}, {9, 9}, {3, 3}, {9, 1}, {5, 6}, {8, 0}, {7, 4}, {6, 5}, {0, 2},
};
inline const Favorite& FavoriteOf(int egg, int local) { return kFavorites[egg * kLocalSpecies + local]; }

// ---------------------------------------------------------------- wearables
enum class WearKind : uint8_t {
    kVisor,
    kCyberEars,
    kHalo,
    kScarf,
    kWings,
    kHoloBadge,
    kCrown,
    kHeadphones,
    kMask,
    kAntenna,
};
constexpr int kWearKinds = 10;
constexpr int kWearables = 30;  // 10 kinds x 3 colours
inline constexpr const char* kWearKindNames[kWearKinds] = {
    "Visor", "Cyber-Ears", "Halo", "Scarf", "Wings", "Holo-Badge", "Crown", "Headphones", "Mask", "Antenna",
};
inline constexpr const char* kWearColorNames[3] = {"Neon", "Chrome", "Gold"};
inline constexpr uint32_t kWearColors[3] = {0xFF2E97, 0x00F0FF, 0xFFD23F};
inline WearKind WearKindOf(int index) { return static_cast<WearKind>(index / 3); }
inline uint32_t WearColorOf(int index) { return kWearColors[index % 3]; }
inline uint16_t WearPrice(int index) { return static_cast<uint16_t>(60 + (index / 3) * 15 + (index % 3) * 10); }

// ---------------------------------------------------------------- rooms
constexpr int kBackgrounds = 10;
inline constexpr const char* kBackgroundNames[kBackgrounds] = {
    "Neon Loft", "Rain Alley", "Synth Grid", "Akiba Night", "Chrome Lab",
    "Sky-Spire", "Sewer Glow", "Arcade", "Server Garden", "Blackwall",
};
inline uint16_t BackgroundPrice(int index) { return index == 0 ? 0 : static_cast<uint16_t>(80 + index * 20); }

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
constexpr uint32_t kStartCredits = 100;

}  // namespace tama

#endif  // CYBERDECK_TAMA_DATA_H
