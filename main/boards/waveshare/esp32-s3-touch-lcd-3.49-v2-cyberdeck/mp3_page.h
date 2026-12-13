#ifndef CYBERDECK_MP3_PAGE_H
#define CYBERDECK_MP3_PAGE_H

#include <atomic>
#include <cstdint>

#include <lvgl.h>

#include "lrc.h"
#include "visualizer.h"

// [ MP3 ] tab (640 x 150 viewport):
//   cover 96x96 | title / artist / synced lyric / next line / seek bar | visualizer 200x100
//   PREV  PLAY  NEXT  RPT                                              VIZ  RESCAN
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
    void RefreshLyrics(uint32_t elapsed_ms, uint32_t duration_ms);
    void RefreshButtons();
    void CycleViz();
    static std::atomic<int> pending_viz_;

    static void OnButton(lv_event_t* e);
    static void OnSeek(lv_event_t* e);
    static void OnVizClicked(lv_event_t* e);

    lv_obj_t* page_ = nullptr;
    lv_obj_t* cover_img_ = nullptr;
    lv_obj_t* track_label_ = nullptr;
    lv_obj_t* state_label_ = nullptr;
    lv_obj_t* title_label_ = nullptr;
    lv_obj_t* artist_label_ = nullptr;
    lv_obj_t* lyric_label_ = nullptr;
    lv_obj_t* next_lyric_label_ = nullptr;
    lv_obj_t* seek_slider_ = nullptr;
    lv_obj_t* time_label_ = nullptr;
    lv_obj_t* play_btn_ = nullptr;
    lv_obj_t* repeat_btn_ = nullptr;
    lv_obj_t* viz_btn_ = nullptr;
    lv_obj_t* viz_img_ = nullptr;
    lv_obj_t* empty_panel_ = nullptr;
    lv_obj_t* empty_label_ = nullptr;

    uint16_t* cover_buf_ = nullptr;
    uint16_t* viz_buf_ = nullptr;
    lv_image_dsc_t cover_dsc_ = {};
    lv_image_dsc_t viz_dsc_ = {};
    Visualizer viz_;
    Lyrics lyrics_;
    Visualizer::Mode viz_mode_ = Visualizer::Mode::kDrive;

    uint32_t seen_info_ = 0;
    uint32_t seen_cover_ = 0;
    uint32_t seen_lyrics_ = 0;
    int shown_line_ = -2;
    int shown_state_ = -1;
    int shown_repeat_ = -1;
    bool shown_held_ = false;
    uint32_t shown_second_ = UINT32_MAX;
    bool seeking_ = false;
};

#endif  // CYBERDECK_MP3_PAGE_H
