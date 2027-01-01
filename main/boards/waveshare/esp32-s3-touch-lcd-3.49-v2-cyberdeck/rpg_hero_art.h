#ifndef CYBERDECK_RPG_HERO_ART_H
#define CYBERDECK_RPG_HERO_ART_H

#include <cstdint>

#include "rpg_art_looks.h"

// [ RPG ] hero pixel art (Phase 4B). Hand-drawn indexed-palette bitmaps, pure
// constexpr data (no ESP-IDF / LVGL), composed by rpg::art::DrawHeroPose()
// into a 32 x 32 RGB565 cell that the lane draws at an integer 2x.
//
//   - 24 px wide art, placed at x 4 of the cell, feet on row 31.
//   - upper body (head, gear, torso) 22 rows per job + shared leg frames
//     (10 rows) per pose; the front arm and the held weapon are drawn on a
//     per-pose anchor, the 1 px #0E101A outline is added around the result.
//   - every material has a 3-tone ramp (light / mid / shadow) plus an
//     emissive pair; the outline is never part of the strings (no double
//     outline), 'o' marks interior seams only.
//   - all art faces right; the lane mirrors with tama::MirrorFor.
//
// Palette characters (index into HeroPalette::c):
//   .  transparent        o  seam (#0E101A)
//   S s z  skin           A a q  primary (armor / hood / vest / coat / scarf)
//   B b r  secondary      M m n  metal / hair
//   E e    emissive       W      white
namespace rpg::art {

constexpr int kHeroArtW = 24;
constexpr int kHeroUpperH = 22;
constexpr int kHeroLegsH = 10;
constexpr int kHeroArtX = 4;           // art x inside the 32 px cell
constexpr uint32_t kHeroOutline = 0x0E101A;

enum class HeroPose : uint8_t {
    kIdle0 = 0, kIdle1, kWalk0, kWalk1, kWalk2, kWalk3, kAttack0, kAttack1, kDash0, kDash1, kHurt, kCount
};
constexpr int kHeroPoses = static_cast<int>(HeroPose::kCount);

enum : uint8_t {
    kPxClear = 0, kPxSeam, kPxSkinHi, kPxSkin, kPxSkinLo, kPxPriHi, kPxPri, kPxPriLo,
    kPxSecHi, kPxSec, kPxSecLo, kPxMetHi, kPxMet, kPxMetLo, kPxGlow, kPxGlowLo, kPxWhite, kPxColors
};

constexpr uint8_t HeroIndex(char c) {
    switch (c) {
        case 'o': return kPxSeam;
        case 'S': return kPxSkinHi;
        case 's': return kPxSkin;
        case 'z': return kPxSkinLo;
        case 'A': return kPxPriHi;
        case 'a': return kPxPri;
        case 'q': return kPxPriLo;
        case 'B': return kPxSecHi;
        case 'b': return kPxSec;
        case 'r': return kPxSecLo;
        case 'M': return kPxMetHi;
        case 'm': return kPxMet;
        case 'n': return kPxMetLo;
        case 'E': return kPxGlow;
        case 'e': return kPxGlowLo;
        case 'W': return kPxWhite;
        default: return kPxClear;
    }
}

struct HeroPalette {
    uint32_t c[kPxColors];
};

// Per job: [clear, seam, skin x3, primary x3, secondary x3, metal x3, glow x2, white].
inline constexpr HeroPalette kHeroPalette[kJobs] = {
    // Merc: gunmetal helmet, crimson pauldrons, slate undersuit, amber visor.
    {{0, kHeroOutline, 0xF0C8A0, 0xD8A47C, 0xA87858, 0xF04A5E, 0xB0182E, 0x640C1E, 0x5A6078, 0x343A50, 0x1C2032,
      0xD0D8E4, 0x8A94A8, 0x4A5266, 0xFFB428, 0xC8601A, 0xFFFFFF}},
    // Decker: violet hood, charcoal trench coat, twin cyan lenses.
    {{0, kHeroOutline, 0xE8C098, 0xC89870, 0x986848, 0x9A6AE0, 0x5E3CA8, 0x34206A, 0x4A5A6C, 0x2C3846, 0x161E28,
      0xB0BCCC, 0x6A7688, 0x3A4252, 0x2AF4FF, 0x0090B0, 0xFFFFFF}},
    // Techie: orange vest, olive work clothes, steel goggles and pack.
    {{0, kHeroOutline, 0xD8A880, 0xB88660, 0x8A5E40, 0xFFA048, 0xE06A14, 0x8A3A0A, 0x76765A, 0x4E4E38, 0x2E2E20,
      0xD8E0E8, 0x8A96A8, 0x4A5466, 0xFFE848, 0xC8A010, 0xFFFFFF}},
    // Medtech: white coat, teal sash, silver-blue hair, teal visor + cross.
    {{0, kHeroOutline, 0xF0D0B0, 0xD4AC8A, 0xA88064, 0xF6FCFF, 0xC4D6E4, 0x7A90A6, 0x4AE0D0, 0x1EA89A, 0x0E6A62,
      0xA8D4FF, 0x5A8CD0, 0x34507A, 0x3AFFC8, 0x1EB08A, 0xFFFFFF}},
    // Scav: rust scarf, khaki poncho, respirator, green canister pack.
    {{0, kHeroOutline, 0xC89870, 0xA87850, 0x7A5434, 0xE06A30, 0xA03C18, 0x5E200C, 0xA2925E, 0x6E6038, 0x423A20,
      0xB8BCB4, 0x7A7E74, 0x464A42, 0x9AFF48, 0x4AA81A, 0xFFFFFF}},
};

// Head + gear + torso, 22 rows x 24 columns each.
inline constexpr const char* kHeroUpper[kJobs][kHeroUpperH] = {
    {   // Merc
        "........mMMMMm..........",
        ".......mMMMMMMMm........",
        "......mMMmmmmmMMm.......",
        "......mMmmmmmmmmMm......",
        "......nmmmmmooooooo.....",
        "......nmmmmoEEEEEEe.....",
        "......nnmmmoeeeeeeo.....",
        "......nnnmmmooooooo.....",
        ".......nnnnSSSSSSs......",
        "........nnnszzzzs.......",
        "..........nrrrr.........",
        "...qAAAAAarbbbrAAAAAq...",
        "..qAAaaaaarbBbbraaaaAq..",
        "..qaaaaaqqbBbbbbqqaaaq..",
        "...qqqqqqaAAAaaqqqqqq...",
        ".........aAaaaaaaq......",
        ".........aaaaaaaqq......",
        ".........qaaaaaqqq......",
        ".........nMmmMmmmn......",
        ".........rbbbbbbbr......",
        ".........rbbbbbbrr......",
        ".........rrbbbbrrr......",
    },
    {   // Decker
        "........qAAAAq..........",
        ".......qAAAAAAAq........",
        "......qAAaaaaaAAq.......",
        ".....qAAaaaaaaaaAq......",
        ".....qAaaSSSSSSSaq......",
        ".....qaaSoEEoEEoSq......",
        ".....qaaSoeeoeeoq.......",
        ".....qqaSsssssszq.......",
        "......qqasszzzzq........",
        ".......qqqnnnnq.........",
        "........qrBBBBBr........",
        "......rBBBbbbbbBBr......",
        ".....rBBbbbbbbbbbBr.....",
        ".....rBbbbbbbbbbbbr.....",
        ".....rbbbbbbbbbbbbr.....",
        "......rbbbbbbbbbbr......",
        "......rbbnmmmnbbbr......",
        "......rbbbbbbbbbbr......",
        "......rbbbbbbbbbrr......",
        "......rbbbbbbbbbrr......",
        "......rbbbr..rbbbr......",
        "......rrbr....rbrr......",
    },
    {   // Techie
        "....E...rrrrrr..........",
        "....n..rrrrrrrrr........",
        "....n.rrMMMMMMMMr.......",
        "....n.rMEEmMEEmMm.......",
        "....n.rmeemmeemmn.......",
        "....n.rSSSSSSSSSs.......",
        "....n.rSSSSSSoSSs.......",
        "....n.rsSSSSSSSss.......",
        "....n..ssssszzzs........",
        "....n...zzsssz..........",
        "...MMm...bBBBb..........",
        "..MMmmnAAbBBbAAa........",
        "..MmmmnAAAbbAAAaq.......",
        "..MEemnAaAbbAaaaq.......",
        "..Mmmmnaaabbaaaaq.......",
        "..MEemnaaabbaaaqq.......",
        "..nmmmnaaabbaaaqq.......",
        "..nnnnnnMmmmmmmn........",
        "......rbbbbbbbbbr.......",
        "......rbbBbbbbbbr.......",
        ".......rbbbbbbbr........",
        ".......rrbbbbbrr........",
    },
    {   // Medtech
        "........MMMMMM..........",
        ".......MMMMMMMMm........",
        "......MMmmmmmmmMm.......",
        "......MmSSSSSSSmm.......",
        "......mSSSSSSSSSm.......",
        "......mSSoEEEEEEE.......",
        "......mSSseeeeeee.......",
        "......mmsSSSSSzss.......",
        ".......mssszzzzs........",
        "........qzsssszq........",
        ".......qAAbBBbAAq.......",
        "......qAAAbBBbAAAq......",
        ".....qAAAaabbaAAAAq.....",
        ".....qAaaaabbaaEaaq.....",
        ".....qAaaaabbaEEEaq.....",
        ".....qaaaaabbaaEaaq.....",
        ".....qaaBBBBBBBBaaq.....",
        ".....qaaaaaaaaaaaaq.....",
        ".....qAaaaaaaaaaaqq.....",
        ".....qaaaaaqaaaaaqq.....",
        ".....qaaaaq.qaaaaqq.....",
        ".....qqaaq...qaaqq......",
    },
    {   // Scav
        "........rrrrr...........",
        ".......rbbbbbr..........",
        "......rbbbbbbbr.........",
        "......rbbSSSSSSb........",
        "......rbSSSSoSSs........",
        "......rbSSSSSSSs........",
        "......rbMMMMMMMM........",
        "......rbmmEmmnEm........",
        ".....qAAnmmmmmnn........",
        "....qAAAAAAAAAAq........",
        "..MMqaaaaAAAAaaaq.......",
        "..MEeqqaaaaaaqqbB.......",
        "..MEebBBBBBBBBBbbB......",
        "..MEebBbbbbbbbbbbbr.....",
        "..mmnbbbbbbbbbbbbbr.....",
        "..MEerbbbbbbbbbbbbbr....",
        "..mEenrbbbbbbbbbbbbr....",
        "..nnn.rrbbbbbbbbbbrr....",
        "......rrrbbbbbbbbrrr....",
        ".......qq.rrrrrrr.qq....",
        ".......rbbbbbbbbr.......",
        ".......rbbbbbbbrr.......",
    },
};

// Shared legs (pants b / r, boots M m n), 10 rows x 24 columns.
enum class HeroLegs : uint8_t { kStand = 0, kStride, kPassBack, kStride2, kPassFront, kLunge, kDash, kStagger, kCount };
constexpr int kHeroLegFrames = static_cast<int>(HeroLegs::kCount);

inline constexpr const char* kHeroLegArt[kHeroLegFrames][kHeroLegsH] = {
    {   // stand
        "........bbbbbbbr........",
        "........bbbr.bbr........",
        "........bbbr.bbr........",
        "........bbr..bbr........",
        "........bbr..bbr........",
        "........bbr..bbr........",
        "........nmn..nmn........",
        "........mmn..mmn........",
        ".......Mmmn..Mmmnn......",
        ".......nnnn..nnnnn......",
    },
    {   // stride (front leg ahead)
        "........bbbbbbbr........",
        ".......bbbr.bbbr........",
        "......bbbr...bbbr.......",
        "......bbr.....bbr.......",
        ".....bbr......bbbr......",
        ".....bbr.......bbr......",
        "....nmn........nmn......",
        "....mmn........mmn......",
        "...Mmmn........Mmmnn....",
        "...nnnn........nnnnn....",
    },
    {   // passing, back leg lifted
        "........bbbbbbbr........",
        "........bbbbbbbr........",
        ".......bbbr.bbr.........",
        "......bbbr..bbr.........",
        "......nmmn..bbr.........",
        "......nnnn..bbr.........",
        "............nmn.........",
        "............mmn.........",
        "...........Mmmnn........",
        "...........nnnnn........",
    },
    {   // stride, the other leg ahead (back leg in shadow)
        "........bbbbbbbr........",
        ".......rbbr.bbbb........",
        "......rbr....bbbr.......",
        "......rbr.....bbbr......",
        ".....rbr.......bbr......",
        ".....rbr.......bbr......",
        "....nnn........nmn......",
        "....nnn........mmn......",
        "...nnnn........Mmmnn....",
        "...nnnn........nnnnn....",
    },
    {   // passing, front knee raised
        "........bbbbbbbr........",
        "........bbbbbbbr........",
        "........bbr.bbbbr.......",
        "........bbr...bbbr......",
        "........bbr...nmmn......",
        "........bbr...nnnn......",
        "........nmn.............",
        "........mmn.............",
        ".......Mmmnn............",
        ".......nnnnn............",
    },
    {   // lunge (attack)
        "........bbbbbbbr........",
        ".......bbbr..bbbr.......",
        "......bbbr....bbbr......",
        ".....bbbr......bbr......",
        ".....bbr........bbr.....",
        "....bbr.........bbr.....",
        "....nmn..........nmn....",
        "...nmmn..........mmn....",
        "..Mmmn..........Mmmnn...",
        "..nnnn..........nnnnn...",
    },
    {   // dash sprint
        "........bbbbbbbr........",
        "........bbbbbbbbr.......",
        ".......bbbbbbbbbbr......",
        ".....bbbbr....bbbr......",
        "...bbbbr.......bbr......",
        "..nnbr..........bbr.....",
        "..nnn...........nmn.....",
        "................mmn.....",
        "...............Mmmnn....",
        "...............nnnnn....",
    },
    {   // stagger (hurt)
        "........bbbbbbbr........",
        ".......bbbr.bbbr........",
        "......bbbr..bbr.........",
        "......bbr...bbr.........",
        ".....bbr....bbr.........",
        ".....bbr....bbr.........",
        "....nmn.....nmn.........",
        "....mmn.....mmn.........",
        "...Mmmn....Mmmnn........",
        "...nnnn....nnnnn........",
    },
};

// Per pose: legs frame, upper body offset, front hand anchor (art coords,
// relative to the job's shoulder kHeroShoulder), weapon angle.
enum class HeldAngle : uint8_t { kDown = 0, kUp, kForward, kBack };
struct PoseInfo {
    HeroLegs legs;
    int8_t dx, dy;        // upper body offset
    int8_t hand_dx, hand_dy;
    HeldAngle held;
};
inline constexpr PoseInfo kPoseInfo[kHeroPoses] = {
    {HeroLegs::kStand, 0, 0, 0, 7, HeldAngle::kDown},        // idle 0
    {HeroLegs::kStand, 0, 1, 0, 7, HeldAngle::kDown},        // idle 1 (breath)
    {HeroLegs::kStride, 0, 0, 1, 7, HeldAngle::kDown},       // walk 0
    {HeroLegs::kPassBack, 0, -1, 0, 6, HeldAngle::kDown},    // walk 1
    {HeroLegs::kStride2, 0, 0, -1, 7, HeldAngle::kDown},     // walk 2
    {HeroLegs::kPassFront, 0, -1, 0, 6, HeldAngle::kDown},   // walk 3
    {HeroLegs::kLunge, -1, 0, -3, -3, HeldAngle::kUp},       // attack 0: wind-up
    {HeroLegs::kLunge, 2, 1, 5, 1, HeldAngle::kForward},     // attack 1: strike
    {HeroLegs::kDash, 2, 1, -3, 4, HeldAngle::kBack},        // dash 0
    {HeroLegs::kDash, 3, 1, -4, 5, HeldAngle::kBack},        // dash 1
    {HeroLegs::kStagger, -2, 0, 1, -4, HeldAngle::kUp},      // hurt
};

// Front shoulder (art coords) and sleeve colours per job.
struct ShoulderInfo {
    int8_t x, y;
    uint8_t sleeve_hi, sleeve, sleeve_lo;  // palette indices
};
inline constexpr ShoulderInfo kHeroShoulder[kJobs] = {
    {18, 13, kPxPriHi, kPxPri, kPxPriLo},  // Merc: crimson armour sleeve
    {16, 12, kPxSecHi, kPxSec, kPxSecLo},  // Decker: coat sleeve
    {15, 12, kPxSkinHi, kPxSkin, kPxSkinLo},  // Techie: rolled sleeves
    {16, 12, kPxPriHi, kPxPri, kPxPriLo},  // Medtech: coat sleeve
    {16, 12, kPxSecHi, kPxSec, kPxSecLo},  // Scav: poncho
};

// Job default weapon kind when nothing is equipped (rpg_data.h kWeaponNames).
inline constexpr uint8_t kHeroDefaultWeapon[kJobs] = {2, 3, 5, 0, 7};

}  // namespace rpg::art

#endif  // CYBERDECK_RPG_HERO_ART_H
