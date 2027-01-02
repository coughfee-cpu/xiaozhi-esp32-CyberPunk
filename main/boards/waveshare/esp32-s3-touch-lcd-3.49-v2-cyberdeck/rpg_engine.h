#ifndef CYBERDECK_RPG_ENGINE_H
#define CYBERDECK_RPG_ENGINE_H

#include <cstddef>
#include <cstdint>

#include "rpg_asset_paths.h"
#include "rpg_data.h"
#include "rpg_index.h"
#include "rpg_loot_types.h"
#include "rpg_progress.h"
#include "rpg_save.h"
#include "rpg_types.h"
#include "rpg_world_defs.h"

// [ RPG ] v2 side-scrolling platformer core (PR B). Pure C++ (no ESP-IDF /
// LVGL), deterministic for a seed, host-tested by test_cyberdeck_rpg.py.
//   - Update(ms) advances in fixed kStepMs steps (clamped to kMaxFrameMs):
//     walking, gravity, jump + double jump (job_tier >= 1), coyote time, jump
//     buffering, one-way platforms (DOWN + JUMP drops through), ladders and
//     ropes, an evade dash with i-frames, contact damage with knock-back.
//   - The world is rpg_world_defs.h: every spawn goes through CanSpawnMob() /
//     CanSpawnNpc(), so safe zones hold NPCs only and hunting maps mobs and
//     loot only. Mob slots respawn 4-8 s after a kill.
//   - Drops roll with rpg_loot_types.h (RollKillDrop, tier = the map's region),
//     bounce, then magnet to the player inside kMagnetPx or fly to them after
//     kLootSweepMs (only while the bag has room).
//   - Class advancement: Novice -> class (Lv 10, hub_city) -> tier 2 (Lv 30)
//     -> tier 3 (Lv 60), both in a safe zone. CanEquipItem() is the equip rule.
//   - Persistent progress is SaveData v3 (rpg_save.h). The engine never does
//     I/O: the glue (RpgGame) watches save_urgent() / save_routine() (routine
//     progress, kills / EXP / pickups / potions / steps, is written at most
//     every kRoutineSaveMs by SaveThrottle), the coin / affection counters
//     and the event queue.
namespace rpg {

// ------------------------------------------------------------ equip + hero
// What the equip rule and the hero renderer need to know about the player.
struct PlayerState {
    PlayerClass cls = PlayerClass::kNovice;
    uint8_t tier = 0;               // job_tier 0..3
    uint8_t level = 1;
    uint16_t weapon = kNoItem;      // equipped item key
    Facing facing = Facing::kRight;
    int attack_ms = 0;              // attack animation left (0: not attacking)
    int evade_ms = 0;
    bool walking = false;
    bool airborne = false;
    bool climbing = false;
    bool hurt = false;              // the hit flinch (first 250 ms of the hurt i-frames)
    uint32_t tick_ms = 0;           // world time (idle bob)
};

enum class EquipWhy : uint8_t { kOk = 0, kInvalid, kNoviceRarity, kWrongClass, kLevel, kJobTier };
// The equip rule. Consumables: always allowed (used, not worn). Weapons:
//   job_tier 0 (Novice): Common weapons of any class only;
//   job_tier >= 1: any rarity of the player's own class only.
EquipWhy CanEquipWhy(const PlayerState& p, v2::ItemId item);
inline bool CanEquipItem(const PlayerState& p, v2::ItemId item) { return CanEquipWhy(p, item) == EquipWhy::kOk; }
const char* EquipWhyText(EquipWhy why);
// PR D: the class rule above, then the weapon's level / job-tier lock
// (rpg_progress.h WeaponLockOf: Common Lv 1, Uncommon Lv 10 T1, Rare Lv 20 T1,
// Epic Lv 30 T2, Legendary Lv 45 T2, Mythic Lv 60 T3). Used when equipping;
// a weapon already in hand from an older save stays there.
EquipWhy EquipLockWhy(const PlayerState& p, v2::ItemId item);
// SALVAGE ALL (audit): Common / Uncommon weapons always, plus Rare weapons of
// another class once the character has one (job_tier >= 1). A Novice keeps
// its Rares for after advancing; Epic or better is never salvaged; the
// equipped weapon is not in the bag.
inline bool Salvageable(const PlayerState& p, v2::ItemId item) {
    if (!v2::ItemValid(item) || !v2::IsWeapon(item.cls)) return false;
    const v2::Rarity r = v2::RarityOfNum(item.num);
    if (r <= v2::Rarity::kUncommon) return true;
    return r == v2::Rarity::kRare && p.tier >= 1 && CanEquipWhy(p, item) == EquipWhy::kWrongClass;
}

// PR C draws the hero sprite and the equipped weapon from this. Paths are
// full SD paths (empty weapon path = unarmed). The anchor is the weapon grip
// in sprite pixels from the hero's bottom-centre, already mirrored when the
// hero faces left (so are the offsets); the swing angle is in the sprite's
// own (right-facing) space: the renderer mirrors the rotated weapon with it.
struct HeroRenderDesc {
    char hero_sprite_path[v2::kPathMax] = {};
    char weapon_sprite_path[v2::kPathMax] = {};
    uint16_t weapon_key = kNoItem;
    bool armed = false;
    bool facing_left = false;
    int16_t weapon_anchor_x = 0;
    int16_t weapon_anchor_y = 0;
    bool weapon_layer_behind = false;
    int16_t weapon_swing_deg = 0;
    int16_t weapon_offset_x = 0;
    int16_t weapon_offset_y = 0;
    bool attacking = false;
    uint8_t walk_frame = 0;         // 0 idle, 1..4 walk cycle
    // Audit fix: what the SD hero strip shows (index::HeroFrameFor picks the
    // frame for the strip's length): idle / walk / attack wind-up / strike / hurt.
    index::HeroAct hero_act = index::HeroAct::kIdle;
    uint8_t walk_step = 0;          // 0..3 while walking
    bool novice_look = true;        // level < 10 or tier 0: h_novice.bin, never a class sprite
};
HeroRenderDesc GetHeroRenderDesc(const PlayerState& p);

// Advancement: the tier the player can reach next and what blocks it.
enum class AdvanceWhy : uint8_t {
    kOk = 0, kMaxTier, kLevel, kNeedClass, kNotHub, kNotSafe, kBadClass, kCombat,
    kQuest,  // PR D: the class's advancement quest isn't done
    kStats,  // PR D: primary / secondary stat under rpg_progress.h kAdvanceReq
};
// PR D: everything CanAdvance checks, for the CLASS tab / NPC dialog checklist.
struct AdvanceChecklist {
    AdvanceWhy why = AdvanceWhy::kMaxTier;
    PlayerClass cls = PlayerClass::kNovice;
    int tier_next = 0;           // 0 = top tier reached
    int level = 1, level_need = 1;
    bool zone_ok = false;
    bool hub_only = false;       // tier 1: hub_city only
    Stat primary = Stat::kStr, secondary = Stat::kDex;
    int primary_val = 0, primary_need = 0;
    int secondary_val = 0, secondary_need = 0;  // need 0 = none
    int quest = -1;
    progress::QState quest_state = progress::QState::kLocked;
    int quest_prog = 0, quest_count = 0;
    bool combat = false;
};
const char* AdvanceWhyText(AdvanceWhy why);

// ------------------------------------------------------------ world layout
struct Platform {
    int16_t x0, x1;   // inclusive walkable span
    int16_t y;        // top surface (feet line)
    bool one_way;     // jump up through it, DOWN + JUMP drops through
};
struct Ladder {
    int16_t x;
    int16_t top;      // the platform surface it reaches
    int16_t bottom;   // the ground / lower surface
    bool rope;
};
struct SpawnSlot {
    int16_t x0, x1;   // patrol span
    uint8_t platform;
};
struct NpcSpot {
    int16_t x;
    uint8_t role;     // kNpcRoleTable index
};
struct Portal {
    int16_t x;
    int8_t dest;      // zone index, -1 none
};
constexpr int kMaxPlatforms = 6;
constexpr int kMaxLadders = 4;
constexpr int kMaxSpawns = 6;
constexpr int kMaxNpcSpots = 8;
constexpr int kMaxPortals = 2;
struct MapLayout {
    int zone = 0;
    int16_t width = 640;
    Platform plat[kMaxPlatforms] = {};  // plat[0] = the ground (solid)
    uint8_t n_plat = 0;
    Ladder ladder[kMaxLadders] = {};
    uint8_t n_ladder = 0;
    SpawnSlot spawn[kMaxSpawns] = {};   // hunting maps only
    uint8_t n_spawn = 0;
    NpcSpot npc[kMaxNpcSpots] = {};     // safe zones only
    uint8_t n_npc = 0;
    Portal portal[kMaxPortals] = {};    // [0] left end, [1] right end
};
// Deterministic geometry for a zone index (v2::kZoneDefs order).
void BuildLayout(int zone, MapLayout& out);

// ------------------------------------------------------------ entities
// Procedural animation offsets for PR C's renderer (never game state).
struct Anim {
    int8_t bob_y = 0;          // -2..0 idle breathing
    int8_t hop_y = 0;          // -8..0 jump / hop
    int8_t lunge_x = 0;        // -10..10 toward the target while attacking
    int8_t shake_x = 0;        // -3..3 while hit-flashing
    uint16_t hit_flash_ms = 0; // 0..kHitFlashMs
    uint8_t fade_alpha = 255;  // death fade 255..0
};
constexpr int kHitFlashMs = 180;

struct Mob {
    bool active = false;       // a spawn slot is in use on this map
    bool alive = false;
    uint8_t kind = 0;          // kMobTable[region - 1][kind]
    uint8_t level = 1;
    uint8_t slot = 0;          // MapLayout::spawn index
    Facing facing = Facing::kLeft;
    int x = 0;             // milli-px
    int16_t y = kGroundY;      // feet
    int hp = 0, max_hp = 1;
    int16_t atk = 1;
    uint16_t exp = 0;
    uint8_t coins = 0;
    int16_t attack_cd = 0;
    int16_t death_ms = 0;
    int respawn_ms = 0;    // counting down while dead
    Anim anim;
};
constexpr int kMaxMobs = kMaxSpawns;

// PR #73: ranged weapons (bow / gun / focus: reach >= kRangedReach) fire a
// real projectile from the hand; it flies, hits the first mob on its path
// (swept, so it never tunnels) and despawns on a hit, at its range or the map
// edge. A fixed pool: a shot fired with the pool full replaces the oldest.
constexpr int kRangedReach = 100;
constexpr int kMaxShots = 4;
constexpr int kShotSpeed = 480000;      // milli-px / s (~10 px per 20 ms step)
constexpr int kShotRangeExtra = 90;     // px flown past the weapon's reach
constexpr int kShotMuzzleX = 14;        // px ahead of the feet
constexpr int kShotHandY = 18;          // px above the feet
constexpr int kShotHitY = 24;           // same lane as Attack()
constexpr int kEvShotBit = 0x40;        // kHit / kCrit b: the hit came from a shot
struct Shot {
    bool on = false;
    int x = 0;            // milli-px (map)
    int16_t y = 0;        // feet line it was fired from (px)
    int8_t dir = 1;
    uint8_t wcls = 0;     // v2::ItemClass of the weapon (art)
    int16_t left = 0;     // px still to fly
    int16_t dmg = 1;
    bool crit = false;
    uint16_t serial = 0;  // oldest = smallest
};

// PR #73: movement diagnostics (UI frame on the RPG tab), reset on read.
struct MoveStats {
    uint16_t left_steps = 0, right_steps = 0;  // steps with LEFT / RIGHT held
    uint16_t turns = 0;                         // held direction flipped
    uint16_t vx_against = 0;                    // vx opposite to the held key (knockback / evade only)
    uint16_t screen_against = 0;                // hero moved on screen against the held key
    uint16_t carried_jumps = 0;                 // PR #75: arcs whose jump carry moved the hero with no key held
    // PR #74: steps with vx != 0 while no direction is held, by source.
    uint16_t idle_carry = 0;                    // jump carry (air only; PR #75: no ledge carry)
    uint16_t idle_knock = 0;                    // hit knock-back
    uint16_t idle_evade = 0;                    // EVADE dash
    uint16_t idle_other = 0;                    // none of the above: must stay 0
    uint16_t idle_tap = 0;                      // page ticks walking a short tap (kMinWalkMs, finger up)
    uint16_t knock_steps = 0;                   // knock-back steps (kept out of screen_against)
    int16_t last_idle_vx = 0;                   // vx of the last idle-motion step (mpx/s / 1000)
};

struct NpcActor {
    bool active = false;
    uint8_t role = 0;          // kNpcRoleTable index
    int16_t x = 0;
    int16_t y = kGroundY;
    Anim anim;
    int8_t npc_prompt_bob = 0; // -2..0 "!" bob while the player is in reach
};

struct Drop {
    bool active = false;
    uint16_t key = kNoItem;
    uint8_t state = 0;         // kDropBounce / kDropRest / kDropFly
    uint8_t bounces = 0;
    int x = 0, y = 0;      // milli-px (y = bottom)
    int vx = 0, vy = 0;
    int age_ms = 0;
    bool full_noted = false;
};
enum : uint8_t { kDropBounce = 0, kDropRest, kDropFly };
constexpr int kMaxDrops = 8;
constexpr int kEventQueue = 32;  // audit: 16 dropped events in a 120 ms catch-up step

struct Event {
    EventType type = EventType::kNone;
    int16_t a = 0;
    int16_t b = 0;
};

enum class UiRequest : uint8_t { kNone = 0, kGear, kZone, kJob, kStats, kQuest, kSkill };

// ------------------------------------------------------------ engine
class Engine {
public:
    Engine();

    // ---- persistence (the glue loads / saves; the engine only flags)
    void Load(const SaveData& s);
    const SaveData& save() const { return s_; }
    // Urgent: defeat, zone change, advancement, stats, equip, gifts, salvage
    // (written on the next service tick). Routine: kills, level-ups, pickups,
    // potions, steps (written at most every kRoutineSaveMs).
    bool save_urgent() const { return save_wanted_; }
    bool save_routine() const { return save_routine_; }
    bool save_wanted() const { return save_wanted_ || save_routine_; }
    // PR D.1: an urgent save that must not wait for the drawer debounce
    // (knock-out, zone change, class advancement, quest turn-in).
    bool save_immediate() const { return save_immediate_; }
    void ClearSaveWanted() {
        save_wanted_ = false;
        save_routine_ = false;
        save_immediate_ = false;
    }
    void Seed(uint32_t seed) { rng_ = seed != 0 ? seed : 0x9E3779B9u; }

    // ---- inputs (page)
    void Update(uint32_t ms);
    void SetHold(uint8_t bits) { hold_ = bits; }
    uint8_t hold() const { return hold_; }
    void PressButton(Press p) { presses_ = static_cast<uint8_t>(presses_ | (1u << static_cast<int>(p))); }

    // ---- world travel (ZONE drawer, portals, MCP)
    // From a safe zone: any zone whose min_lvl the player has reached. From a
    // hunting map: only back to the region's camp (recall) or hub_city.
    bool CanTravel(int zone, char* why = nullptr, size_t size = 0) const;
    bool Travel(int zone);
    int zone() const { return zone_; }
    const v2::MapZoneDef& zone_def() const { return v2::kZoneDefs[zone_]; }
    bool in_safe_zone() const { return zone_def().is_safe_zone; }
    const MapLayout& layout() const { return map_; }

    // ---- class advancement (Class Trainer / JOB drawer / MCP)
    AdvanceWhy CanAdvance(PlayerClass choice) const;  // choice only matters for tier 1
    bool Advance(PlayerClass choice);
    const char* title() const { return ClassOf(cls()).titles[s_.job_tier]; }
    PlayerClass cls() const { return static_cast<PlayerClass>(s_.player_class); }
    int tier() const { return s_.job_tier; }
    bool double_jump_unlocked() const { return s_.job_tier >= kDoubleJumpTier; }

    // ---- stats (STATS drawer)
    bool AddStat(Stat st);   // spends 1 AP
    int stat(Stat st) const; // base + tier bonus on the class's main stat
    int base_stat(Stat st) const;

    // ---- PR D progression (CLASS / STATS / SKILL / QUEST drawer, MCP)
    AdvanceChecklist Checklist(PlayerClass choice) const;
    progress::Block progress() const { return progress::Get(s_); }
    progress::Who who() const { return progress::Who{s_.level, s_.player_class, s_.job_tier}; }
    progress::QState QuestState(int q) const { return progress::StateOf(progress(), who(), q); }
    int QuestProgress(int q) const { return q >= 0 && q < progress::kQuestCount ? progress::ProgressOf(progress(), q) : 0; }
    bool AcceptQuest(int q);     // in the giver's zone, a free slot (4)
    bool TurnInQuest(int q);     // ready, in the giver's zone: rewards
    bool AbandonQuest(int q);    // progress lost, the quest is available again
    void TrackQuest(int q);      // -1 untracks
    int tracked_quest() const;   // -1 none
    int active_quests() const;
    progress::Marker NpcMarker(int role) const {
        return progress::MarkerFor(progress(), who(), role, zone_);
    }
    int talk_role() const { return talk_role_; }  // last NPC talked to (kNpcRoleTable), -1 none
    progress::LearnWhy CanLearnSkill(int node) const;
    bool LearnSkill(int node);   // 1 SP = +1 rank
    bool EquipSkill(int node);   // an active node the SKILL button fires
    int ResetSkills();           // every learned rank back as SP (free)
    int SkillRank(int node) const { return progress::EffectiveRank(progress(), cls(), s_.job_tier, node); }
    int active_skill_node() const { return progress::ActiveNode(progress(), cls(), s_.job_tier); }
    SkillInfo active_skill() const { return progress::SkillAt(progress(), cls(), s_.job_tier, active_skill_node()); }
    int respec_cost() const { return progress().respecs == 0 ? 0 : progress::kRespecScrap; }
    int ap_spent() const;
    bool ResetAp();              // stats back to base, AP refunded (first free, then scrap)

    // ---- bag / gear (GEAR drawer)
    PlayerState player_state() const;
    EquipWhy CanEquipSlot(int slot) const;
    bool Equip(int slot);    // weapon: swap into the hand; consumable: use it
    bool Unequip();          // the hand's weapon back into the bag
    bool UseItem(int slot);  // consumable: HP / MP
    // PR C quick bar: the bag slot of the HP (mp = false) or MP potion to drink
    // first (the lowest rarity, saving the strong ones), -1 none; and how many.
    int QuickPotion(bool mp) const;
    int PotionCount(bool mp) const;
    bool GiveAnya(int slot); // consumable: +kGiftAffection (pending_affection)
    int SalvageAll();        // Salvageable() bag weapons -> scrap + coins
    int AddItem(uint16_t key, int count = 1);  // slot, or -1 when the bag is full
    bool bag_has_room(uint16_t key) const;
    int bag_used() const;
    bool Rest();             // safe zones: HP / MP full

    // ---- outside world
    void SetCareBuff(bool on) { care_buff_ = on; }
    bool care_buff() const { return care_buff_; }
    // Pedometer: +10 Athletics XP per 100 steps of today's count, paid once
    // (last_rpg_steps), restarting when `day` changes. Returns the XP added.
    int FeedSteps(uint32_t daily_steps, int day);
    int TakePendingCoins();
    void NoteCoinsPaid(int n) { s_.coins_earned += static_cast<uint32_t>(n > 0 ? n : 0); }
    int TakePendingAffection();
    int evade_cooldown_max() const;  // PR D: kEvadeCooldownMs minus the evade passives
    bool TakeEvent(Event& out);
    UiRequest TakeUiRequest();

    // ---- loot (public for tests)
    // One kill's drop roll: the item key, or -1 for no drop.
    int RollKillDrop();
    void CompactConsumables();
    void SpawnDrop(uint16_t key, int x, int y);

    // ---- read-only view (page / status / render)
    int player_x() const { return px_ / 1000; }
    int player_y() const { return py_ / 1000; }
    int vx() const { return vx_; }
    int vy() const { return vy_; }
    Facing facing() const { return facing_; }
    // PR #72: the view's left edge in map px, eased toward CameraTarget() a
    // little every step (turning used to jump the whole view 128 px, which
    // read as the hero lurching the wrong way).
    // PR #73: a dead-zone camera (the hero stays between kCamWinL and
    // kCamWinR on screen; the view moves only as far as the hero pushes it),
    // so the world never scrolls against the way the hero walks.
    int camera_x() const { return cam_mpx_ / 1000; }
    int CameraTarget() const;
    const Shot& shot(int i) const { return shots_[i]; }
    int shots_active() const;
    bool ranged_weapon() const { return reach() >= kRangedReach; }
    int air_carry() const { return air_carry_; }   // -1 / 0 / +1
    MoveStats TakeMoveStats() {
        const MoveStats m = move_;
        move_ = MoveStats{};
        return m;
    }
    bool on_ground() const { return on_ground_; }
    bool climbing() const { return climbing_; }
    int standing_platform() const { return on_ground_ ? plat_ : -1; }
    int hp() const { return hp_; }
    int mp() const { return mp_; }
    int max_hp() const;
    int max_mp() const;
    int atk() const;
    int defense() const;
    int crit_pct() const;
    int reach() const;
    int level() const { return s_.level; }
    bool in_combat() const;          // a living mob near the player
    int evade_ms() const { return evade_ms_; }
    int evade_cooldown() const { return evade_cd_; }
    int hurt_iframes() const { return hurt_ms_; }
    bool knocked() const { return hurt_ms_ > kHurtIframeMs - kKnockMs && !knock_cut_; }  // PR #75
    // PR #76: x of the living mob touching the hero closest to it (the hit's
    // push-back goes away from that one), else `fallback`; knock direction.
    int NearestTouchingMobX(int fallback) const;
    int knock_dir() const { return knock_dir_; }
    int attack_anim_ms() const { return attack_anim_; }
    int attack_cooldown() const { return attack_cd_; }
    int skill_cooldown() const { return skill_cd_; }
    bool walking() const { return on_ground_ && (hold_ & (kHoldLeft | kHoldRight)) != 0; }
    const Anim& hero_anim() const { return anim_; }
    const Mob& mob(int i) const { return mobs_[i]; }
    const NpcActor& npc(int i) const { return npcs_[i]; }
    const Drop& drop(int i) const { return drops_[i]; }
    int mobs_alive() const;
    int npcs_active() const;
    int drops_active() const;
    uint32_t tick_ms() const { return tick_ms_; }
    const char* message() const { return msg_; }
    uint32_t message_seq() const { return msg_seq_; }
    int near_npc() const;            // NPC in talk reach, -1 none
    int near_portal() const;         // portal in reach, -1 none
    // Phase 4 ANYA HUD accent hook (the Safehouse is gone): the class colour
    // once advanced, 0 for a Novice.
    uint32_t safehouse_accent() const { return s_.job_tier > 0 ? ClassOf(cls()).color : 0; }

private:
    void Step();
    void QuestFeed(progress::QEvent e, int a = 0, int b = 0, int n = 1);
    void EnterZone(int zone, int spawn_x);
    void SpawnMob(int slot);
    void StepPlayer(uint8_t presses);
    void StepMobs();
    void StepDrops();
    void StepAnims();
    void Attack(int mult_pct, int range, bool aoe, bool skill);
    bool MobInReach(int dir, int range) const;
    void FireShot();
    void StepShots();
    void DamageMob(int i, int dmg, bool crit, bool shot = false);
    void KillMob(int i);
    void HurtPlayer(int dmg, int from_x);
    void Interact();
    void Defeat();
    void GainExp(int exp);
    void Push(EventType type, int a = 0, int b = 0);
    void Say(const char* fmt, ...);
    uint32_t Rand();
    int RandRange(int lo, int hi);  // inclusive
    int SurfaceBelow(int x, int y_from, int y_to, bool skip_one_way) const;  // platform index, -1
    bool Supports(int plat, int x) const;

    SaveData s_;
    MapLayout map_;
    int zone_ = 0;
    Mob mobs_[kMaxMobs];
    NpcActor npcs_[kMaxNpcSpots];
    Drop drops_[kMaxDrops];
    // Player (runtime; persistent state lives in s_).
    int px_ = 0, py_ = kGroundY * 1000;
    int vx_ = 0, vy_ = 0;
    Facing facing_ = Facing::kRight;
    bool on_ground_ = true;
    int plat_ = 0;
    bool climbing_ = false;
    int ladder_ = -1;
    bool double_used_ = false;
    int coyote_ms_ = 0;
    int jump_buf_ms_ = 0;
    int drop_ms_ = 0;
    int evade_ms_ = 0;
    int evade_cd_ = 0;
    int hurt_ms_ = 0;
    int knock_dir_ = 0;
    bool knock_cut_ = false;    // PR #75: EVADE / a held direction ended the push-back early
    bool carry_used_ = false;   // PR #75: this arc's carry already counted in carried_jumps
    int attack_cd_ = 0;
    int attack_buf_ms_ = 0;  // PR C: ATTACK pressed during the cooldown (kAttackBufferMs)
    int attack_anim_ = 0;
    int skill_cd_ = 0;
    int hp_ = 1;
    int mp_ = 1;
    int regen_acc_ = 0;
    Anim anim_;
    uint8_t hold_ = 0;
    uint8_t presses_ = 0;
    int acc_ms_ = 0;
    int cam_mpx_ = 0;   // PR #72 / #73: camera (milli-px)
    Shot shots_[kMaxShots];
    uint16_t shot_serial_ = 0;
    int last_dir_ = 0;          // PR #73: last held horizontal direction
    int since_dir_ms_ = 100000; // ms since it was released
    int air_carry_ = 0;         // direction kept through this jump
    int prev_sx_ = -100000;     // hero screen x last step (diagnostics)
    bool forced_move_ = false;  // PR #74: this step's vx came from knock-back / EVADE
    MoveStats move_;
    void StepCamera(bool snap);
    uint32_t tick_ms_ = 0;
    bool care_buff_ = false;
    bool save_wanted_ = false;    // urgent
    bool save_routine_ = false;   // throttled (SaveThrottle)
    bool save_immediate_ = false; // PR D.1: urgent and never debounced
    int pending_coins_ = 0;
    int talk_role_ = -1;          // PR D: the NPC the last Interact() talked to
    int pending_affection_ = 0;
    UiRequest ui_request_ = UiRequest::kNone;
    Event events_[kEventQueue];
    int ev_head_ = 0, ev_count_ = 0;
    char msg_[64] = {};
    uint32_t msg_seq_ = 0;
    uint32_t rng_ = 0x2545F491u;
};

// Display names (status / drawer): "Vanguard Blade #007", "Rice Ball".
const char* ItemName(uint16_t key, char* out, size_t size);
// The zone index of an id ("map_1_2"), -1 when unknown.
int ZoneIndex(const char* id);

}  // namespace rpg

#endif  // CYBERDECK_RPG_ENGINE_H
