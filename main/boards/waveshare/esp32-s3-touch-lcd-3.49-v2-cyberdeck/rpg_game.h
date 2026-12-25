#ifndef CYBERDECK_RPG_GAME_H
#define CYBERDECK_RPG_GAME_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>

#include "rpg_engine.h"

struct cJSON;

// Thread-safe owner of the [ RPG ] lane game (Phase 4A).
//   - Run(): the page's LVGL timer advances / drives the engine under the
//     lock (input, Update, rendering). No I/O ever happens there.
//   - Phase 4B: Service() also feeds the clock (weather, RTC aging), the
//     owned TAMA furniture (Safehouse), COLOSSEUM trophies (prestige) and
//     delivers cooked dishes into TAMA FEED (Engine::GiveFood, no Earn).
//   - Service(): once a second from AnyaBehaviorManager's task. Pays the
//     engine's coins into the shared [ TAMA ] wallet (tama::earn::kRpg via
//     TamaGame::Do), returns Data-Snack affection for Anya, refreshes the
//     pet-care buff, feeds the pedometer (+10 Athletics XP per 100 steps,
//     last_rpg_steps: never paid twice) and writes NVS "rpg"/"save" only when
//     the engine asked (encounter end, zone change, equip / salvage, level,
//     boss, knockout, a step milestone), then asks SaveMirror for
//     /sdcard/save/rpg.sav.
//   - FlushNow(): PWR power-off / shutdown handler (try_lock, never blocks).
class RpgGame {
public:
    static RpgGame& GetInstance() {
        static RpgGame instance;
        return instance;
    }

    void Load();  // behavior task, after TamaGame::Load()
    // /sdcard/save/rpg.sav (SaveMirror, before Load): used only when NVS has no save.
    void SetSdFallback(const uint8_t* framed, size_t len);
    bool loaded() const { return loaded_flag_.load(); }

    // Runs `fn` with the engine under the lock (LVGL task: page timer and
    // button / drawer callbacks). Returns false before Load().
    bool Run(const std::function<void(rpg::Engine&)>& fn);
    // Returns Anya affection earned since the last call (Data-Snacks).
    int Service(uint32_t daily_steps, int32_t today);
    void FlushNow();
    rpg::SaveData Snapshot() const;

    // SD art present (RpgCache), for status.
    void SetAssetsLoaded(bool loaded) { assets_loaded_.store(loaded); }
    bool assets_loaded() const { return assets_loaded_.load(); }
    void SetAssetCounts(int hero, int enemy) {
        hero_assets_.store(hero);
        enemy_assets_.store(enemy);
    }
    // Phase 4B voice actions (self.rpg.action / claim_chests). Each returns a
    // short message; ok = false when refused. Never during an LVGL callback.
    bool Action(const char* action, const char* arg, char* msg, int size);

    // self.rpg.get_status (full) and the "rpg" field of self.cyberdeck.get_status.
    cJSON* StatusJson() const;
    cJSON* SummaryJson() const;

private:
    RpgGame() = default;
    bool SaveBlob(const rpg::SaveData& s);
    void AddCommon(cJSON* o, const rpg::Engine& e) const;

    mutable std::mutex mutex_;
    rpg::Engine engine_;
    bool loaded_ = false;
    std::atomic<bool> loaded_flag_{false};
    std::atomic<bool> assets_loaded_{false};
    rpg::SaveData* sd_fallback_ = nullptr;  // freed by Load()
    int unpaid_coins_ = 0;                  // TAMA not loaded yet: retried
    std::atomic<int> hero_assets_{0};
    std::atomic<int> enemy_assets_{0};
    std::atomic<int> credits_today_{0};     // earn::kRpg paid today (TAMA's counter)
};

#endif  // CYBERDECK_RPG_GAME_H
