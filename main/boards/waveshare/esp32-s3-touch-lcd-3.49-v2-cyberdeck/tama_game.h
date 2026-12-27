#ifndef CYBERDECK_TAMA_GAME_H
#define CYBERDECK_TAMA_GAME_H

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

#include "tama_engine.h"

struct cJSON;

// Thread-safe owner of the [ TAMA ] simulation.
//   - Tick(): once a second from AnyaBehaviorManager's task. Advances care
//     ticks from the PCF85063-backed system clock (replaying offline minutes)
//     or, before the clock is set, from uptime; converts steps to credits;
//     saves to NVS namespace "tama" (blob "pet") within a second of an action
//     or event, otherwise every 5 min while only time passed (lost minutes
//     are replayed from the saved epoch after a power cut). It runs whether
//     the screen is on, locked or asleep: only the habitat drawing pauses.
//   - FlushNow(): saves at once (PWR power-off, and a shutdown handler before
//     any esp_restart()), so the next boot replays from the exact last minute.
//   - Do(): runs a player action (UI, MCP) under the lock; the message and a
//     hop request reach the page through the event sequence number.
// The page and MCP tools read copies (Snapshot); nobody touches LVGL here.
class TamaGame {
public:
    static TamaGame& GetInstance() {
        static TamaGame instance;
        return instance;
    }

    void Load();
    // The microSD mirror's pet (SaveMirror, before Load()): Load() uses it only
    // when NVS has no valid pet (a full flash wiped NVS), then saves it to NVS.
    void SetSdFallback(const void* blob, size_t len);
    bool loaded() const { return loaded_flag_.load(); }
    void Tick(uint32_t daily_steps, int32_t today);
    void FlushNow();
    // Screen locked: the caller ticks once a minute and the periodic NVS save
    // stretches from 5 to 15 minutes (evolutions, visitors and power-off still
    // save at once).
    void SetLowPower(bool low_power) { low_power_ = low_power; }
    // Lift / shake (pick-up or DIZZY): may summon the Glitch-Phantom at night.
    void OnMotionEvent();

    tama::Result Do(const std::function<tama::Result(tama::Engine&)>& action);
    tama::PetState Snapshot() const;
    // Cheap reads for the [ RPG ] tab (Phase 4A): the shared wallet and the
    // pet's care quality (tama::Engine::good_care; false until loaded).
    uint32_t Credits() const;
    bool GoodCare() const;
    // [ RPG ] Phase 4B: one locked read for RpgGame::Service.
    struct RpgLink {
        bool loaded = false;
        bool good_care = false;
        uint16_t furniture = 0;  // owned FURN bits (HOME > FURN)
        int trophies = 0;        // COLOSSEUM trophy ids (RPG prestige)
        int earn_rpg = 0;        // today's earn::kRpg credits
    };
    RpgLink GetRpgLink() const;
    // Copy of the engine for read-only queries (alert(), species(), ...).
    tama::Engine EngineCopy() const;
    // Local date as yyyymmdd, 0 while the clock is unknown (festival rooms,
    // the daily shop shelf; PR #37).
    static int32_t Today();
    // evo_rules.txt from the SD card (TamaCache's loader task, once). The table
    // is built off the lock and published once: copies may keep pointing at it.
    tama::EvoParseReport LoadEvoRules(const char* text, size_t len);
    // battle_stats.txt / adventure.txt / colosseum.txt (any may be nullptr),
    // parsed off the lock and published once like the evo rules.
    void LoadBattleTables(const char* stats, size_t stats_len, const char* adventure, size_t adventure_len,
                          const char* colosseum, size_t colosseum_len);
    // names.txt (PR #52, cosmetic): parsed off the lock and published once like
    // the evo rules. NameOf() is safe from any task (the table never changes).
    tama::NamesReport LoadNames(const char* text, size_t len);
    const char* NameOf(int species_index) const;

    // Last message shown to the player; `seq` changes whenever it does.
    struct Event {
        uint32_t seq = 0;
        bool hop = false;
        bool ok = false;
        bool celebrate = false;  // favourite food
        int8_t food_icon = -1;   // what was just eaten (see tama::Result)
        int8_t flush = 0;        // poop piles just flushed (WC animation, PR #37)
        char msg[64] = {};
    };
    Event LastEvent() const;
    uint32_t event_seq() const { return event_seq_; }

    // self.tama.get_status payload (ownership passes to the caller / MCP).
    cJSON* StatusJson() const;
    // self.tama.care: feed_food, feed_snack, clean_poop, clean_room, play,
    // daycare_on, daycare_off, explore, lights_off, lights_on, wake. Returns the
    // result message.
    tama::Result Care(const std::string& action);
    // Voice control (self.tama.care): the same actions plus pet and mate, with
    // an optional `item`: a meal / snack name for feed_*, a destination for
    // explore, a partner for mate.
    tama::Result Care(const std::string& action, const std::string& item);
    // self.tama.select_egg: egg_1..egg_7 or a name word ("neon_bio", "plasma"). `restart` replaces a
    // living pet with a new egg (generation 1, credits and items reset).
    tama::Result SelectEgg(const std::string& egg, bool restart);
    // self.tama.shop_equip: action buy / equip / unequip; category food,
    // snack, wear, room (guessed from the item when empty); item by name or a
    // 1-based index.
    tama::Result ShopEquip(const std::string& action, const std::string& category,
                           const std::string& item, int index);
    // self.tama.shop_equip action "list": prices and what is owned.
    cJSON* ShopJson(const std::string& category) const;
    // self.tama.train: one training session (counts as 2/3 hits). A wild
    // encounter is fought at once with automatic gauge stops when `fight`.
    tama::Result Train(bool fight);
    // self.tama.battle_wild: fight the waiting wild foe (or a new one).
    tama::Result BattleWild();
    // self.tama.colosseum: run a whole cup (rookie / champion / ultimate /
    // mega_masters) with automatic gauge stops; a loss ends it.
    tama::Result Colosseum(const std::string& cup);
    // self.tama.adventure: run Area 1..7 (all waves, automatic meters).
    tama::Result Adventure(int area);

    // Tap on the pet in the habitat: +1 happiness at most once per
    // kPetCooldownUs; taps inside the cooldown only show affection.
    tama::Result PetTap();
    static constexpr int64_t kPetCooldownUs = 18LL * 1000 * 1000;

private:
    TamaGame() = default;
    void SaveLocked();
    // Offline replay from the RTC; a long one is reported (log + MCP).
    void CatchUpLocked(time_t now);
    void PublishLocked(const tama::Result& r);
    static void AddBattleJson(cJSON* root, const tama::Engine& e);
    // Date / clock / festival / room line in the serial log (PR #39).
    void LogSeasonLocked(int32_t today) const;

    mutable std::mutex mutex_;
    tama::Engine engine_;
    const tama::EvoRules* evo_rules_ = nullptr;  // never freed once published
    const tama::BattleTables* battle_tables_ = nullptr;  // never freed once published
    std::atomic<const tama::SpeciesNames*> names_{nullptr};  // never freed once published
    bool loaded_ = false;
    std::atomic<bool> loaded_flag_{false};  // loaded_ for other tasks (SaveMirror)
    tama::PetState* sd_fallback_ = nullptr;  // PSRAM copy, freed by Load()
    size_t sd_fallback_len_ = 0;
    bool dirty_ = false;
    bool save_now_ = false;
    int64_t last_save_us_ = 0;
    int64_t last_uptime_tick_us_ = 0;
    int64_t last_pet_grant_us_ = 0;
    tama::CatchUpReport offline_ = {};  // the last catch-up of >= kReportMinutes
    Event event_;
    std::atomic<uint32_t> event_seq_{0};
    std::atomic<bool> low_power_{false};
    int32_t logged_day_ = -1;  // the date LogSeasonLocked last reported (-1: none yet)
};

#endif  // CYBERDECK_TAMA_GAME_H
