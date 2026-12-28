#ifndef CYBERDECK_MP3_PAGE_H
#define CYBERDECK_MP3_PAGE_H

#include <atomic>
#include <cstdint>

#include <lvgl.h>

#include "visualizer.h"

// [ MP3 ] tab (640 x 150 viewport):
//   cover 96x96 | title / artist / album / seek bar | visualizer 200x100
//   PREV  PLAY  NEXT  RPT                         VIZ [radio icon] [SD card icon]
// RADIO opens a list of the built-in stations (OnlineAudio); SD CARD leaves
// online mode for the microSD playlist (there is no DJ mode since PR #58).
// Streams show their source (RADIO / PODCAST / ONLINE), LIVE
// instead of a duration and BUFFERING while the network catches up.
// Build() and Tick() run in the LVGL task with the display lock held.
class Mp3Page {
public:
    // Any task (e.g. the self.music.control MCP tool): saves the visualizer
    // mode now and applies it on the page's next tick, so callers never
    // touch LVGL.
    static void RequestViz(int mode);
    void Build(lv_obj_t* page);
    void Tick(uint32_t dt_ms);

private:
    void RefreshInfo();
    void RefreshCover();
    void RefreshButtons();
    void CycleViz();
    void BuildRadioPanel(lv_obj_t* page);
    void ShowRadio(bool show);
    static std::atomic<int> pending_viz_;

    static void OnButton(lv_event_t* e);
    static void OnSeek(lv_event_t* e);
    static void OnVizClicked(lv_event_t* e);
    static void OnStation(lv_event_t* e);

    lv_obj_t* page_ = nullptr;
    lv_obj_t* cover_img_ = nullptr;
    lv_obj_t* track_label_ = nullptr;
    lv_obj_t* state_label_ = nullptr;
    lv_obj_t* title_label_ = nullptr;
    lv_obj_t* artist_label_ = nullptr;
    lv_obj_t* album_label_ = nullptr;
    lv_obj_t* seek_slider_ = nullptr;
    lv_obj_t* time_label_ = nullptr;
    lv_obj_t* play_btn_ = nullptr;
    lv_obj_t* repeat_btn_ = nullptr;
    lv_obj_t* viz_btn_ = nullptr;
    lv_obj_t* viz_img_ = nullptr;
    lv_obj_t* empty_panel_ = nullptr;
    lv_obj_t* empty_label_ = nullptr;
    lv_obj_t* radio_btn_ = nullptr;
    lv_obj_t* sd_btn_ = nullptr;
    lv_obj_t* radio_panel_ = nullptr;

    uint16_t* cover_buf_ = nullptr;
    uint16_t* viz_buf_ = nullptr;
    lv_image_dsc_t cover_dsc_ = {};
    lv_image_dsc_t viz_dsc_ = {};
    Visualizer viz_;
    Visualizer::Mode viz_mode_ = Visualizer::Mode::kDrive;
    static constexpr uint32_t kIdleVizMs = 1000;  // idle visualizer step (PR #60)
    uint32_t idle_viz_ms_ = kIdleVizMs;           // ms since the last idle step

    uint32_t seen_info_ = 0;
    uint32_t seen_cover_ = 0;
    int shown_state_ = -1;
    int shown_repeat_ = -1;
    bool shown_held_ = false;
    bool shown_buffering_ = false;
    bool shown_streaming_ = false;
    int shown_src_ = -1;  // source buttons: 0 SD active, 1 RADIO active
    // RADIO / SD CARD pixel icons (ui_icons.h), ARGB8888 24 x 24 in PSRAM:
    // [radio normal, radio active, sd normal, sd active].
    uint32_t* src_icon_px_ = nullptr;
    lv_image_dsc_t src_icon_dsc_[4] = {};
    lv_obj_t* radio_img_ = nullptr;
    lv_obj_t* sd_img_ = nullptr;
    void BuildSourceIcons();
    void UpdateSourceButtons(bool streaming);
    uint32_t shown_second_ = UINT32_MAX;
    bool seeking_ = false;
};

#endif  // CYBERDECK_MP3_PAGE_H
