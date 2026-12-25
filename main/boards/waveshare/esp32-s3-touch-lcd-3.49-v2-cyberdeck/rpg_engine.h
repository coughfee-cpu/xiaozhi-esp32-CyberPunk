#ifndef CYBERDECK_RPG_ENGINE_H
#define CYBERDECK_RPG_ENGINE_H

#include <cstdint>

#include "rpg_data.h"
#include "rpg_save.h"
#include "rpg_types.h"

// [ RPG ] side-scrolling lane RPG simulation (Phase 4A lane, Phase 4B
// progression and living world). Pure C++ (no ESP-IDF /
// LVGL), deterministic for a seed, host-tested by test_cyberdeck_rpg.py.
//   - Update(ms) advances in fixed kStepMs steps (inputs are latched between
//     frames, so a frame with no step loses nothing).
//   - One flat lane per zone: the player walks (edge taps), things stand on
//     it (enemies, Metro Kiosk, NPCs, nodes, crates, a bird, the far exit).
//   - Combat auto-advances: enemies march in, the player auto-attacks every
//     kAutoAttackMs, ATK / SK1 / SK2 / DASH act at once. Every enemy strike
//     is announced kTelegraphMs ahead; DASH during that window dodges and
//     counter-crits. A knockout returns the player to Neon Alley with
//     nothing lost.
//   - Persistent progress is SaveData (rpg_save.h). The engine never does
//     I/O: the glue (RpgGame) watches save_wanted(), the coin / affection
//     counters and the event queue.
namespace rpg {

struct Actor {
    Thing thing;
    uint8_t sub;       // Foe / Npc / zone index for kiosks
    uint8_t state;     // enemies: FoeState; others: 1 = used this patrol
    uint8_t flags;     // kFlag*
    int16_t x;         // lane position (centre of the feet)
    int16_t timer;     // state timer (ms)
    int16_t hp, max_hp;
    int16_t atk;
    int16_t stun_ms;
    int16_t dot_ms;    // poison left
    int16_t dot_dmg;   // per second
    int16_t dot_acc;   // ms since the last poison tick
    int16_t hit_ms;    // flash after taking damage (render)
};

enum class FoeState : uint8_t { kIdle = 0, kMarch, kReady, kTelegraph, kRecover, kDead };
enum : uint8_t { kFlagElite = 1, kFlagBoss = 2, kFlagFled = 4, kFlagBounty = 8 };
// Thing::kNode sub: 0 scrap node (Scavenging), 1 herb planter (Bio-Botany).
// Thing::kBird sub: 0 / 1 ambient, 2 courier (tap: a Data-Snack).
constexpr uint8_t kNodeHerb = 1;
constexpr uint8_t kBirdCourier = 2;

struct Event {
    EventType type = EventType::kNone;
    int16_t a = 0;
    int16_t b = 0;
};

enum class UiRequest : uint8_t { kNone = 0, kZone, kJob, kGear, kHome, kSkill };

// A cooked dish waiting for the [ TAMA ] stock (RpgGame delivers it).
struct FoodGift {
    uint8_t snack;  // 0 meal, 1 snack
    uint8_t id;
};

class Engine {
public:
    Engine();

    // ---- persistence (the glue loads / saves; the engine only flags)
    void Load(const SaveData& s);
    const SaveData& save() const { return s_; }
    bool save_wanted() const { return save_wanted_; }
    void ClearSaveWanted() { save_wanted_ = false; }
    void Seed(uint32_t seed) { rng_ = seed != 0 ? seed : 0x9E3779B9u; }

    // ---- world inputs
    void Update(uint32_t ms);
    void Walk(int dir);              // edge tap / hold: one stride left (-1) or right (+1)
    void StopWalk();
    void TapLane(int world_x);       // NPC / kiosk / node / crate / enemy, walks there if far
    void Press(Input input);         // ATK / SK1 / SK2 / DASH (acts on the next step)
    // Metro: false (with a message) while the zone is locked.
    bool Travel(Zone zone);
    bool ZoneOpen(Zone zone) const;
    // Why a zone is locked ("Lv 8", "Beat Scrapyard Goliath"), "" when open.
    void LockReason(Zone zone, char* out, int size) const;

    // ---- drawer actions (GEAR / JOB): never during combat for JOB
    bool Equip(int slot);            // weapon / cyberware toggle
    bool UseSnack(int slot);         // Anya Data-Snack: +kSnackAffection (pending_affection)
    int SalvageAll();                // grey + green gear -> scrap + coins; returns items salvaged
    bool SetJob(Job job);
    bool SellScrap();                // Merchant: kScrapPerSale scrap -> kScrapSaleCoins

    // ---- Phase 4B: promotions (MENU > JOB, Fixer Mama-V; level, gear and bag kept)
    int tier() const { return s_.job_tier[s_.job] > 0 ? s_.job_tier[s_.job] - 1 : 0; }  // 0..2
    int tier_of(Job j) const;
    const char* job_title() const { return kJobTable[s_.job].tiers[tier()]; }
    // True when the current job can advance; else `why` says what is missing.
    bool CanPromote(char* why = nullptr, int size = 0) const;
    bool Promote();
    void SetPrestige(int trophies) { prestige_ = trophies < 0 ? 0 : trophies > kPrestigeMax ? kPrestigeMax : trophies; }
    int prestige_atk() const { return tier() >= 1 ? prestige_ : 0; }
    Skill SkillOf(int i) const;      // the job's skill, scaled by the tier
    void SkillName(int i, char* out, int size) const;

    // ---- life skills
    uint32_t life_xp(LifeSkill k) const;
    int life_level(LifeSkill k) const { return LifeLevel(life_xp(k)); }
    LifeSkill train_slot() const { return static_cast<LifeSkill>(s_.train_slot); }
    bool SetTrainSlot(LifeSkill k);  // any skill but Athletics (it trains from steps anyway)
    int dash_cooldown_max() const;   // kDashCooldownMs minus the Athletics trim
    // Cooking (Neon Alley: Ramen Stall / Safehouse): herbs + scrap -> a TAMA FEED dish.
    bool CanCook(int recipe, char* why = nullptr, int size = 0) const;
    bool Cook(int recipe);
    bool TakeFoodGift(FoodGift& out);
    // Crafting / Tech-Modding on a bag slot: weapon +1 (scrap), cyberware +1
    // (chips), blueprint -> a Safehouse plan. Cost < 0: not possible.
    int CraftCost(int slot, bool* uses_chips = nullptr) const;
    bool Craft(int slot);

    // ---- clock: weather (deterministic) and RTC aging
    // `date` yyyymmdd (0: unknown), `minute` of the local day, `epoch` the
    // RTC time (0 or < kMinValidEpoch: not synced, aging waits).
    void SetClock(int32_t date, int minute, uint32_t epoch);
    Weather weather() const { return weather_; }
    AgeStage age_stage() const { return AgeStageFor(age_days()); }
    uint32_t age_days() const { return s_.age_s / 86400u; }
    bool clock_synced() const { return clock_synced_; }
    int32_t date() const { return date_; }

    // ---- world events (timers run only inside Update: RPG tab shown, screen awake)
    WorldEvent active_event() const { return event_ms_ > 0 ? event_ : WorldEvent::kNone; }
    int event_ms_left() const { return event_ms_; }
    int next_event_ms() const { return event_cd_; }
    void ForceEvent(WorldEvent ev);  // tests / debugging

    // ---- daily step chests (1k / 3k / 5k), from FeedSteps' count
    uint8_t chests_ready() const;    // bit i: kChestSteps[i] reached, not claimed today
    int chests_ready_count() const;
    int ClaimChests();               // rewards (materials, XP, items; never coins); returns how many

    // ---- Safehouse (rpg.sav): 3 FURN spots from TAMA-owned furniture + built plans
    void SetOwnedFurniture(uint16_t bits) { tama_furn_ = bits; }
    uint16_t furniture_available() const { return static_cast<uint16_t>(tama_furn_ | s_.plans); }
    bool PlaceSafehouse(int spot, int piece);  // piece kNoPiece clears the spot
    int NextSafehousePiece(int spot) const;    // cycle helper for the drawer
    int safehouse_pieces() const;
    bool Rest();                     // Neon Alley: full HP + rest buff (kRestBuffMs)
    int rest_buff_ms() const { return rest_ms_; }
    int rest_atk() const;
    uint32_t safehouse_accent() const;  // theme colour (FURN colour of the back piece), 0: none

    // ---- outside world
    void SetCareBuff(bool on) { care_buff_ = on; }
    bool care_buff() const { return care_buff_; }
    // Pedometer: +10 Athletics XP per 100 steps of today's count, paid once
    // (last_rpg_steps), restarting when `day` changes. Returns the XP added.
    int FeedSteps(uint32_t daily_steps, int32_t day);
    int TakePendingCoins();          // credits for the shared wallet (earn::kRpg)
    void NoteCoinsPaid(int n) { s_.coins_earned += static_cast<uint32_t>(n > 0 ? n : 0); }
    int TakePendingAffection();      // Anya affection from Data-Snacks
    bool TakeEvent(Event& out);
    UiRequest TakeUiRequest();

    // ---- loot rules (public for tests)
    // Rarity from a 0..9999 roll with the plain or the buffed weights.
    static Rarity RarityFromRoll(int roll, bool buffed);
    // One kill / crate roll (elite: counts toward the pity, always drops).
    // Returns the inventory slot, -1 for scrap, -2 for no drop.
    int RollLoot(bool elite, bool guaranteed);
    int AddItem(const Item& item);   // slot, or -1 when the bag is full (salvaged to scrap)

    // ---- read-only view (page / status)
    int player_x() const { return px_milli_ / 1000; }
    bool facing_left() const { return facing_left_; }
    bool walking() const { return walk_target_ != player_x(); }
    int lane_length() const { return kZoneTable[s_.zone].length; }
    Zone zone() const { return static_cast<Zone>(s_.zone); }
    Job job() const { return static_cast<Job>(s_.job); }
    int hp() const { return hp_; }
    int max_hp() const;
    int atk() const;
    int crit_pct() const;
    int level() const { return s_.level; }
    bool in_combat() const { return in_combat_; }
    int dash_ms() const { return dash_ms_; }       // > 0 during the dash's i-frames
    int dash_cooldown() const { return dash_cd_; }
    int hurt_anim_ms() const { return hurt_anim_; }
    int weapon_kind() const { return s_.weapon == kEmpty ? -1 : s_.inv[s_.weapon].kind; }
    int weapon_rarity() const { return s_.weapon == kEmpty ? 0 : s_.inv[s_.weapon].rarity; }
    int attack_anim_ms() const { return attack_anim_; }
    int skill_cooldown(int i) const { return i >= 0 && i < 2 ? skill_cd_[i] : 0; }
    int skill_cooldown_max(int i) const;
    int turret_ms() const { return turret_ms_; }
    const Actor& thing(int i) const { return things_[i]; }
    int things() const { return kMaxThings; }
    int foe_level() const;
    int pity_left() const { return kRelicPity - s_.pity; }
    const char* message() const { return msg_; }
    uint32_t message_seq() const { return msg_seq_; }
    // Any enemy in its telegraph (for the page's warning bar) and how far in.
    int telegraph_slot() const;

private:
    void Step();
    void EnterZone(Zone zone, bool announce);
    void SpawnPatrol();
    int AddThing(Thing t, uint8_t sub, int x);
    void StepPlayer();
    void StepFoes();
    void Attack(int mult_pct, int hits, bool aoe, int stun_ms, int dot_pct, int dot_ms);
    void UseSkill(int i);
    void Dash();
    void DamageFoe(int slot, int dmg, bool crit, EventType type);
    void KillFoe(int slot);
    void HurtPlayer(int dmg);
    void Interact(int slot);
    int NearestFoe(int max_dist) const;  // engaged enemy in reach, -1 none
    bool FoeBlocks(int dir, int* stop_x) const;
    void GainExp(int exp);
    void CheckUnlocks();
    void Push(EventType type, int a = 0, int b = 0);
    void Say(const char* fmt, ...);
    uint32_t Rand();
    int RandRange(int lo, int hi);  // inclusive
    void AddLifeXp(LifeSkill k, int xp);
    int ExpBonusPct() const;
    void StepWorld();
    void StartEvent(WorldEvent ev);
    int SpawnAhead(Thing t, uint8_t sub);
    void AgeTo(uint32_t epoch);

    SaveData s_;
    Actor things_[kMaxThings];
    int32_t px_milli_ = 0;
    int walk_target_ = 0;
    bool facing_left_ = false;
    int hp_ = 1;
    int acc_ms_ = 0;
    int auto_ms_ = 0;
    int attack_cd_ = 0;
    int attack_anim_ = 0;
    int dash_ms_ = 0;
    int dash_cd_ = 0;
    int skill_cd_[2] = {0, 0};
    int crit_buff_ms_ = 0;
    int turret_ms_ = 0;
    int turret_acc_ = 0;
    int pending_tap_ = -1;
    uint8_t inputs_ = 0;  // latched Input bits
    bool in_combat_ = false;
    bool defeated_ = false;
    bool care_buff_ = false;
    bool save_wanted_ = false;
    int pending_coins_ = 0;
    int pending_affection_ = 0;
    UiRequest ui_request_ = UiRequest::kNone;
    Event events_[16];
    int ev_head_ = 0, ev_count_ = 0;
    char msg_[64] = {};
    uint32_t msg_seq_ = 0;
    uint32_t rng_ = 0x2545F491u;
    int kato_tip_ = 0;
    // Phase 4B (runtime only; persistent state lives in s_).
    int hurt_anim_ = 0;
    int prestige_ = 0;
    uint16_t tama_furn_ = 0;
    int rest_ms_ = 0;
    Weather weather_ = Weather::kClear;
    int32_t date_ = 0;
    bool clock_synced_ = false;
    WorldEvent event_ = WorldEvent::kNone;
    int event_ms_ = 0;
    int event_cd_ = kEventFirstMs;
    int32_t festival_day_ = 0;  // festival crossover shown on this date already
    FoodGift food_[8];
    int food_count_ = 0;
};

// Display names (status / drawer).
const char* ItemName(const Item& it, char* out, int size);

}  // namespace rpg

#endif  // CYBERDECK_RPG_ENGINE_H
