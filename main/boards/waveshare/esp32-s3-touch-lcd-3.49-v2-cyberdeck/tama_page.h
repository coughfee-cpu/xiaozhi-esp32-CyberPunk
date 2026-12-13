#ifndef CYBERDECK_TAMA_PAGE_H
#define CYBERDECK_TAMA_PAGE_H

#include <cstdint>
#include <functional>

#include <lvgl.h>

#include "tama_art.h"
#include "tama_engine.h"

// [ TAMA ] tab (640 x 150 viewport):
//   habitat 400 x 116 (room, roaming pet + wearable, poop, alerts) | screen panel 232 x 150
//   [STAT][FEED][ WC ][ ! ][EXPL][ITEM][LOVE][CARE]   (400 x 32 icon bar)
// The habitat is composited in software into a PSRAM RGB565 buffer at 8 FPS
// (game logic stays in TamaGame's one-minute ticks; this is only animation).
// Build() and Tick() run in the LVGL task with the display lock held.
class TamaPage {
public:
    static constexpr uint32_t kTickMs = 125;  // 8 FPS pixel-art animation

    void Build(lv_obj_t* page);
    void Tick();
    // Short cheerful sound for a pet tap; the owner decides whether audio is
    // free (device idle, no music / clip, DND off). Called in the LVGL task.
    void SetChirp(std::function<void()> chirp) { chirp_ = std::move(chirp); }
    // Status-bar hint for the TAMA tab: the pet needs care (cheap, any task).
    static bool AlertActive();

private:
    enum class Motion : uint8_t { kIdle, kWalk, kHop };

    void BuildIconBar(lv_obj_t* page);
    void ShowScreen(tama::Screen screen);
    void RebuildPanel();
    void BuildStatus();
    void BuildFeed();
    void BuildToilet();
    void BuildAlert();
    void BuildExplore();
    void BuildItem();
    void BuildLove();
    void BuildCare();
    void BuildEggChoice();
    lv_obj_t* AddText(const char* text, uint32_t color);
    // `icon`: food icon index (tama::kFoodIcons) shown at the left, -1 none.
    lv_obj_t* AddButton(const char* text, uint32_t color, uint8_t action, int arg, bool enabled = true,
                        int icon = -1);
    lv_obj_t* AddBar(const char* label, int value, int max, uint32_t color);
    uint32_t PanelSignature() const;

    void LoadAssets();
    void UpdateRoaming();
    void Render();
    void ShowLog(const char* text, bool ok);
    const char* Money() const { return yen_glyph_ ? "\xC2\xA5" : "CR "; }

    static void OnIconClicked(lv_event_t* e);
    static void OnRowClicked(lv_event_t* e);
    static void OnHabitatPressed(lv_event_t* e);
    void SpawnHearts(int count);

    lv_obj_t* page_ = nullptr;
    lv_obj_t* habitat_img_ = nullptr;
    lv_obj_t* log_label_ = nullptr;
    lv_obj_t* alert_label_ = nullptr;
    lv_obj_t* credits_label_ = nullptr;
    lv_obj_t* panel_title_ = nullptr;
    lv_obj_t* panel_list_ = nullptr;
    lv_obj_t* icons_[static_cast<int>(tama::Screen::kCount)] = {};
    lv_image_dsc_t habitat_dsc_ = {};

    // PSRAM buffers
    uint16_t* frame_ = nullptr;      // 400 x 116 composited frame
    uint16_t* room_ = nullptr;       // 400 x 116 background cache
    uint16_t* pet_[2] = {};          // 32 x 32 frames
    uint16_t* wear_ = nullptr;       // 32 x 32 overlay
    uint16_t* scratch_ = nullptr;    // 32 x 32 (white flash / egg choice)
    uint16_t* poop_[2] = {};         // 12 x 12
    uint16_t* sick_icon_ = nullptr;  // 10 x 10
    uint16_t* heart_icon_ = nullptr; // 10 x 10
    uint16_t* food_ = nullptr;       // kFoodIcons x 20 x 20 (kKey transparent, habitat)
    uint8_t* food_ui_ = nullptr;     // kFoodIcons x RGB565A8 copies for the menu rows
    lv_image_dsc_t food_dsc_[tama::kFoodIcons] = {};

    tama::PetState st_ = {};
    tama::Screen screen_ = tama::Screen::kStatus;
    bool item_shop_ = true;          // ITEM screen: shop / bag
    bool yen_glyph_ = false;
    uint32_t panel_sig_ = 0;
    bool panel_dirty_ = true;
    uint32_t seen_event_ = 0;
    uint32_t seen_daycare_ = 0;
    uint32_t log_until_tick_ = 0;

    // Loaded asset keys (-1: none yet)
    int asset_species_ = -1;
    int asset_wear_ = -2;
    int asset_bg_ = -1;
    bool asset_accent_ = false;
    bool asset_sick_ = false;
    bool wear_from_sd_ = false;

    // Animation (render-side only)
    uint32_t ticks_ = 0;
    Motion motion_ = Motion::kIdle;
    float pet_x_ = 168.0f;
    float target_x_ = 168.0f;
    bool face_left_ = false;
    int motion_ticks_ = 10;
    int hop_ticks_ = 0;
    int flash_ticks_ = 0;
    bool big_hop_ = false;           // favourite food: higher jumps
    int eat_icon_ = -1;              // food shown next to the pet
    int eat_ticks_ = 0;
    struct Heart {
        int16_t x, y;                // habitat pixels
        int8_t ttl;                  // ticks left (0: free)
        int8_t drift;
    };
    Heart hearts_[6] = {};
    uint32_t rng_ = 0x1234567u;
    std::function<void()> chirp_;
};

#endif  // CYBERDECK_TAMA_PAGE_H
