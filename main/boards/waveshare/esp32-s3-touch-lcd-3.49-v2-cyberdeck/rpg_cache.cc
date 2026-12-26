#include "rpg_cache.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "asset_state.h"
#include "config.h"
#include "rpg_art.h"
#include "rpg_data.h"
#include "rpg_game.h"

#define TAG "RpgCache"

namespace {
constexpr const char* kRoot = SD_MOUNT_POINT "/rpg_assets";
constexpr uint32_t kLoaderStack = 4096;
constexpr UBaseType_t kLoaderPriority = 1;
}  // namespace

bool RpgCache::LoadImage(const char* path, Image& out, int max_w, int max_h, int need_w, int need_h) {
    FILE* f = fopen(path, "rb");
    if (f == nullptr) {
        return false;
    }
    uint8_t hdr[8];
    bool ok = fread(hdr, 1, 8, f) == 8 && memcmp(hdr, "TMA1", 4) == 0;
    const int w = hdr[4] | (hdr[5] << 8), h = hdr[6] | (hdr[7] << 8);
    ok = ok && w > 0 && h > 0 && w <= max_w && h <= max_h && (need_w == 0 || w == need_w) &&
         (need_h == 0 || h == need_h) && w % (need_w == 0 && need_h == rpg::art::kFxCell ? rpg::art::kFxCell : 1) == 0;
    uint16_t* px = nullptr;
    if (ok) {
        px = static_cast<uint16_t*>(heap_caps_malloc(static_cast<size_t>(w) * h * 2, MALLOC_CAP_SPIRAM));
        ok = px != nullptr && fread(px, 2, static_cast<size_t>(w) * h, f) == static_cast<size_t>(w) * h;
    }
    fclose(f);
    if (!ok) {
        heap_caps_free(px);
        ESP_LOGW(TAG, "Ignoring %s (not a valid TMA1 image of the expected size)", path);
        return false;
    }
    out.px = px;
    out.w = w;
    out.h = h;
    return true;
}

void RpgCache::StartPreload(bool sd_mounted) {
    if (started_) {
        return;
    }
    started_ = true;
    if (!sd_mounted) {
        // No card: every asset is missing at once (procedural art, no wait).
        RpgGame::GetInstance().SetAssetsLoaded(false);
        tier1_ms_ = tier2_ms_ = 0;
        ready_.store(true, std::memory_order_release);
        return;
    }
    if (xTaskCreate(
            [](void* arg) {
                static_cast<RpgCache*>(arg)->Load();
                vTaskDelete(nullptr);
            },
            "rpg_cache", kLoaderStack, this, kLoaderPriority, nullptr) != pdPASS) {
        ESP_LOGW(TAG, "No loader task: RPG uses the built-in art");
        ready_.store(true, std::memory_order_release);
    }
}

// One index.txt entry -> its PSRAM slot (no-op if the slot is filled).
void RpgCache::LoadEntry(const rpg::index::Entry& e) {
    Image* slot = nullptr;
    int need_w = 0, need_h = 0, max_w = 0;
    bool is_proj = false;
    int n;
    if ((n = rpg::index::Numbered(e.id, "wpn_", rpg::index::kMaxWeapons)) >= 0) {
        slot = &weapons_[n];
        need_w = need_h = max_w = rpg::art::kWeaponIcon;
    } else if ((n = rpg::index::Numbered(e.id, "proj_", rpg::index::kMaxProjectiles)) >= 0) {
        slot = &projectiles_[n];
        is_proj = true;
        need_w = need_h = max_w = rpg::art::kProjectile;
    } else if (strcmp(e.id, "fx_exp_blue") == 0 || strcmp(e.id, "fx_exp_org") == 0) {
        slot = &fx_[e.id[7] == 'b' ? 0 : 1];
        need_h = rpg::art::kFxCell;
        max_w = rpg::art::kFxCell * rpg::art::kFxFrames;
    } else if ((n = rpg::index::HeroAssetJob(e.id)) != -1) {
        slot = n == rpg::index::kHeroAll ? &hero_all_ : &heroes_[n];
        need_h = rpg::art::kCell;
        max_w = rpg::art::kCell * rpg::art::kHeroPoses;
        if (!slot->ok()) {
            char full[128];
            snprintf(full, sizeof(full), "%s/%.63s", kRoot, e.path);
            if (LoadImage(full, *slot, max_w, need_h, 0, need_h) && slot->w % rpg::art::kCell == 0) {
                slot->faces_left = e.facing == rpg::index::Facing::kLeft;
                files_++;
                hero_files_++;
            }
        }
        return;
    } else if ((n = rpg::index::EnemyAssetFoe(e.id)) >= 0) {
        slot = &enemies_[n];
        need_w = max_w = rpg::art::kNpcStripW;
        need_h = rpg::art::kCell;
        if (!slot->ok()) {
            char full[128];
            snprintf(full, sizeof(full), "%s/%.63s", kRoot, e.path);
            if (LoadImage(full, *slot, max_w, need_h, need_w, need_h)) {
                slot->faces_left = e.facing == rpg::index::Facing::kLeft;
                files_++;
                enemy_files_++;
            }
        }
        return;
    } else if (strcmp(e.id, "bird_00") == 0) {
        slot = &bird_;
        need_w = max_w = rpg::art::kNpcStripW;
        need_h = rpg::art::kCell;
    } else {
        for (int i = 0; i < rpg::kNpcKinds; i++) {
            if (strcmp(e.id, rpg::kNpcTable[i].asset) == 0 && !npcs_[i].ok()) {
                slot = &npcs_[i];
                need_w = max_w = rpg::art::kNpcStripW;
                need_h = rpg::art::kCell;
                break;
            }
        }
        // Several NPC kinds can share one asset id: fill every one.
        if (slot != nullptr) {
            char full[128];
            snprintf(full, sizeof(full), "%s/%.63s", kRoot, e.path);
            if (LoadImage(full, *slot, max_w, rpg::art::kCell, need_w, need_h)) {
                slot->faces_left = e.facing == rpg::index::Facing::kLeft;
                files_++;
                for (int i = 0; i < rpg::kNpcKinds; i++) {
                    if (&npcs_[i] != slot && strcmp(e.id, rpg::kNpcTable[i].asset) == 0) npcs_[i] = *slot;
                }
            }
            return;
        }
    }
    if (slot == nullptr || slot->ok()) {
        return;
    }
    char full[128];
    snprintf(full, sizeof(full), "%s/%.63s", kRoot, e.path);
    if (LoadImage(full, *slot, max_w, need_h != 0 ? need_h : max_w, need_w, need_h)) {
        // Projectiles are drawn pointing left unless the entry says right
        // (sprite_facing.h ProjectileFlip); other art keeps its tag.
        slot->faces_left = is_proj ? e.facing != rpg::index::Facing::kRight
                                  : e.facing == rpg::index::Facing::kLeft;
        files_++;
    }
}

// True for the entries the first RPG screen needs (asset_state.h Tier 1):
// the active job's hero strip (or hero_00) and the equipped weapon's icon.
bool RpgCache::IsTier1(const rpg::index::Entry& e, int job, int weapon) {
    const int hero = rpg::index::HeroAssetJob(e.id);
    if (hero != -1 && (hero == rpg::index::kHeroAll || hero == job)) {
        return true;
    }
    return weapon >= 0 && rpg::index::Numbered(e.id, "wpn_", rpg::index::kMaxWeapons) == weapon;
}

void RpgCache::Load() {
    const int64_t t0 = esp_timer_get_time();
    // index.txt is read ONCE into PSRAM; both tiers walk this list (no second
    // pass over the card, no directory scans).
    char path[128];
    snprintf(path, sizeof(path), "%s/index.txt", kRoot);
    constexpr int kMaxEntries = 160;
    auto* entries = static_cast<rpg::index::Entry*>(
        heap_caps_calloc(kMaxEntries, sizeof(rpg::index::Entry), MALLOC_CAP_SPIRAM));
    int count = 0;
    if (FILE* idx = fopen(path, "r"); idx != nullptr) {
        char line[128];
        while (entries != nullptr && count < kMaxEntries && fgets(line, sizeof(line), idx) != nullptr) {
            if (rpg::index::ParseLine(line, entries[count])) count++;
        }
        fclose(idx);
    }
    // ---- Tier 1: wait (at most kTier1CapMs) for the save, then the hero
    // strip of the active job + the equipped weapon icon.
    int job = -1, weapon = -1;
    for (int waited = 0;; waited += assets::kTier1PollMs) {
        const assets::Tier1 step = assets::Tier1Step(RpgGame::GetInstance().loaded(), waited);
        if (step == assets::Tier1::kWait) {
            vTaskDelay(std::max<TickType_t>(1, pdMS_TO_TICKS(assets::kTier1PollMs)));
            continue;
        }
        if (step == assets::Tier1::kGo) {
            const rpg::SaveData sv = RpgGame::GetInstance().Snapshot();
            job = sv.job;
            weapon = sv.weapon != rpg::kEmpty && sv.weapon < rpg::kInvSlots ? sv.inv[sv.weapon].kind : -1;
        }
        break;
    }
    for (int i = 0; i < count; i++) {
        if (IsTier1(entries[i], job, weapon)) LoadEntry(entries[i]);
    }
    tier1_ms_ = static_cast<int>((esp_timer_get_time() - t0) / 1000);
    // ---- Tier 2: everything else.
    for (int i = 0; i < count; i++) {
        if (!IsTier1(entries[i], job, weapon)) LoadEntry(entries[i]);
    }
    heap_caps_free(entries);

    for (int z = 0; z < rpg::kZones; z++) {
        snprintf(path, sizeof(path), "%s/maps/zone_%d.bin", SD_MOUNT_POINT, z + 1);
        if (LoadImage(path, maps_[z], 1024, rpg::art::kMapH, 0, rpg::art::kMapH)) {
            files_++;
        }
    }
    tier2_ms_ = static_cast<int>((esp_timer_get_time() - t0) / 1000);
    ESP_LOGI(TAG, "RPG art: %d SD file(s) in PSRAM%s, Tier 1 in %d ms, all in %d ms", files_,
             files_ == 0 ? " (built-in art)" : "", tier1_ms_, tier2_ms_);
    for (int j = 0; j < rpg::kJobs; j++) {
        if (!heroes_[j].ok() && hero_all_.ok()) heroes_[j] = hero_all_;  // hero_00 covers the rest
    }
    ESP_LOGI(TAG, "RPG hero strips: %d, enemy strips: %d", hero_files_, enemy_files_);
    RpgGame::GetInstance().SetAssetsLoaded(files_ > 0);
    RpgGame::GetInstance().SetAssetCounts(hero_files_, enemy_files_);
    ready_.store(true, std::memory_order_release);
}

const RpgCache::Image& RpgCache::weapon(int kind) const {
    return kind >= 0 && kind < rpg::index::kMaxWeapons ? weapons_[kind] : empty_;
}
const RpgCache::Image& RpgCache::projectile(int kind) const {
    return kind >= 0 && kind < rpg::index::kMaxProjectiles ? projectiles_[kind] : empty_;
}
const RpgCache::Image& RpgCache::explosion(bool blue) const { return fx_[blue ? 0 : 1]; }
const RpgCache::Image& RpgCache::npc(int npc) const {
    return npc >= 0 && npc < rpg::kNpcKinds ? npcs_[npc] : empty_;
}
const RpgCache::Image& RpgCache::bird() const { return bird_; }
const RpgCache::Image& RpgCache::hero(int job) const { return job >= 0 && job < rpg::kJobs ? heroes_[job] : empty_; }
const RpgCache::Image& RpgCache::enemy(int foe) const {
    return foe >= 0 && foe < rpg::kFoeKinds ? enemies_[foe] : empty_;
}
const RpgCache::Image& RpgCache::map(int zone) const {
    return zone >= 0 && zone < rpg::kZones ? maps_[zone] : empty_;
}
