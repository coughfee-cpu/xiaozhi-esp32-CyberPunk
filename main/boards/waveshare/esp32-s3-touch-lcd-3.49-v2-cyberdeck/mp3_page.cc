#include "mp3_page.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include <esp_heap_caps.h>

#include "cover_art.h"
#include "cyberdeck_settings.h"
#include "application.h"
#include "music_player.h"
#include "online_audio.h"
#include "stream_util.h"
#include "ui_icons.h"

namespace {

constexpr uint32_t kBg = 0x05060F;
constexpr uint32_t kPanel = 0x0B0F1E;
constexpr uint32_t kCyan = 0x00F0FF;
constexpr uint32_t kMagenta = 0xFF2E97;
constexpr uint32_t kYellow = 0xFFD23F;
constexpr uint32_t kText = 0xE8F7FF;
constexpr uint32_t kDim = 0x5A6A8A;
constexpr uint32_t kGreen = 0x39FF14;

constexpr int kVizX = 436;
constexpr int kVizY = 4;

enum ButtonId : intptr_t {
    kBtnPrev = 0, kBtnPlay, kBtnNext, kBtnRepeat, kBtnViz, kBtnRescan, kBtnRadio, kBtnSd, kBtnRadioClose
};

const char* const kRepeatNames[3] = {"RPT OFF", "RPT ALL", "RPT ONE"};

void NoScroll(lv_obj_t* obj) {
    lv_obj_set_scrollbar_mode(obj, LV_SCROLLBAR_MODE_OFF);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
}

lv_obj_t* Label(lv_obj_t* parent, const char* text, uint32_t color, int x, int y, int w,
                lv_label_long_mode_t mode) {
    lv_obj_t* l = lv_label_create(parent);
    lv_label_set_long_mode(l, mode);
    lv_obj_set_width(l, w);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_pos(l, x, y);
    return l;
}

lv_obj_t* Button(lv_obj_t* parent, const char* text, int x, int y, int w, int h, uint32_t color,
                 ButtonId id, lv_event_cb_t cb, void* user) {
    lv_obj_t* btn = lv_button_create(parent);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_style_radius(btn, 4, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(kPanel), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(btn, lv_color_hex(color), 0);
    lv_obj_set_style_border_width(btn, 2, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(color), LV_STATE_PRESSED);
    lv_obj_set_style_text_color(btn, lv_color_hex(color), 0);
    lv_obj_set_style_text_color(btn, lv_color_hex(kBg), LV_STATE_PRESSED);
    lv_obj_t* label = lv_label_create(btn);
    lv_label_set_text(label, text);
    lv_obj_center(label);
    lv_obj_set_user_data(btn, reinterpret_cast<void*>(id));
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user);
    return btn;
}

void SetButtonText(lv_obj_t* btn, const char* text) {
    if (btn == nullptr) {
        return;
    }
    lv_obj_t* label = lv_obj_get_child(btn, 0);
    if (label != nullptr) {
        lv_label_set_text(label, text);
    }
}

void InitDsc(lv_image_dsc_t& dsc, uint16_t* buf, int w, int h) {
    dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    dsc.header.w = w;
    dsc.header.h = h;
    dsc.header.stride = w * 2;
    dsc.data_size = w * h * 2;
    dsc.data = reinterpret_cast<const uint8_t*>(buf);
}

void FormatTime(char* out, size_t len, uint32_t ms) {
    uint32_t s = std::min<uint32_t>(ms / 1000, 99 * 60 + 59);  // mm:ss, capped at 99:59
    snprintf(out, len, "%02u:%02u", static_cast<unsigned>(s / 60), static_cast<unsigned>(s % 60));
}

}  // namespace

// ============================================================== build

void Mp3Page::Build(lv_obj_t* page) {
    if (page == nullptr) {
        return;
    }
    page_ = page;
    cover_buf_ = static_cast<uint16_t*>(heap_caps_malloc(
        cover_art::kSize * cover_art::kSize * sizeof(uint16_t), MALLOC_CAP_SPIRAM));
    viz_buf_ = static_cast<uint16_t*>(heap_caps_calloc(
        Visualizer::kWidth * Visualizer::kHeight, sizeof(uint16_t), MALLOC_CAP_SPIRAM));
    viz_mode_ = static_cast<Visualizer::Mode>(
        std::clamp<int32_t>(CyberdeckSettings::GetInstance().Get().mp3_viz, 0,
                            static_cast<int32_t>(Visualizer::Mode::kCount) - 1));

    // Cover frame (left)
    lv_obj_t* frame = lv_obj_create(page);
    lv_obj_set_pos(frame, 6, 4);
    lv_obj_set_size(frame, cover_art::kSize + 4, cover_art::kSize + 4);
    lv_obj_set_style_radius(frame, 2, 0);
    lv_obj_set_style_pad_all(frame, 0, 0);
    lv_obj_set_style_bg_color(frame, lv_color_hex(kPanel), 0);
    lv_obj_set_style_border_color(frame, lv_color_hex(kMagenta), 0);
    lv_obj_set_style_border_width(frame, 2, 0);
    lv_obj_set_style_shadow_color(frame, lv_color_hex(kMagenta), 0);
    lv_obj_set_style_shadow_width(frame, 8, 0);
    lv_obj_set_style_shadow_opa(frame, LV_OPA_50, 0);
    NoScroll(frame);
    if (cover_buf_ != nullptr) {
        cover_art::DrawCassette(cover_buf_);
        InitDsc(cover_dsc_, cover_buf_, cover_art::kSize, cover_art::kSize);
        cover_img_ = lv_image_create(frame);
        lv_image_set_src(cover_img_, &cover_dsc_);
        lv_obj_center(cover_img_);
    }
    track_label_ = Label(page, "TRK --/--", kCyan, 6, 108, 104, LV_LABEL_LONG_CLIP);
    state_label_ = Label(page, "STOP", kDim, 6, 128, 104, LV_LABEL_LONG_CLIP);

    // Track info (centre)
    title_label_ = Label(page, "", kCyan, 114, 2, 316, LV_LABEL_LONG_SCROLL_CIRCULAR);
    artist_label_ = Label(page, "", kMagenta, 114, 22, 316, LV_LABEL_LONG_DOT);
    album_label_ = Label(page, "", kDim, 114, 44, 316, LV_LABEL_LONG_DOT);

    seek_slider_ = lv_slider_create(page);
    lv_obj_set_pos(seek_slider_, 118, 90);
    lv_obj_set_size(seek_slider_, 196, 8);
    lv_slider_set_range(seek_slider_, 0, 1000);
    lv_obj_set_style_radius(seek_slider_, 2, 0);
    lv_obj_set_style_radius(seek_slider_, 2, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(seek_slider_, lv_color_hex(0x1C2340), 0);
    lv_obj_set_style_bg_opa(seek_slider_, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(seek_slider_, lv_color_hex(kCyan), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(seek_slider_, lv_color_hex(kText), LV_PART_KNOB);
    lv_obj_set_style_pad_all(seek_slider_, 4, LV_PART_KNOB);
    lv_obj_set_ext_click_area(seek_slider_, 14);
    lv_obj_add_event_cb(seek_slider_, OnSeek, LV_EVENT_ALL, this);
    time_label_ = Label(page, "00:00 / 00:00", kText, 322, 82, 110, LV_LABEL_LONG_CLIP);

    // Transport row
    Button(page, "PREV", 114, 104, 70, 44, kCyan, kBtnPrev, OnButton, this);
    play_btn_ = Button(page, "PLAY", 188, 104, 88, 44, kGreen, kBtnPlay, OnButton, this);
    Button(page, "NEXT", 280, 104, 70, 44, kCyan, kBtnNext, OnButton, this);
    repeat_btn_ = Button(page, kRepeatNames[0], 354, 104, 78, 44, kYellow, kBtnRepeat, OnButton, this);

    // Visualizer (right)
    lv_obj_t* viz_frame = lv_obj_create(page);
    lv_obj_set_pos(viz_frame, kVizX - 2, kVizY - 2);
    lv_obj_set_size(viz_frame, Visualizer::kWidth + 4, Visualizer::kHeight + 4);
    lv_obj_set_style_radius(viz_frame, 2, 0);
    lv_obj_set_style_pad_all(viz_frame, 0, 0);
    lv_obj_set_style_bg_color(viz_frame, lv_color_hex(kBg), 0);
    lv_obj_set_style_border_color(viz_frame, lv_color_hex(kCyan), 0);
    lv_obj_set_style_border_width(viz_frame, 2, 0);
    NoScroll(viz_frame);
    lv_obj_add_flag(viz_frame, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(viz_frame, OnVizClicked, LV_EVENT_CLICKED, this);
    if (viz_buf_ != nullptr) {
        InitDsc(viz_dsc_, viz_buf_, Visualizer::kWidth, Visualizer::kHeight);
        viz_img_ = lv_image_create(viz_frame);
        lv_image_set_src(viz_img_, &viz_dsc_);
        lv_obj_center(viz_img_);
        lv_obj_remove_flag(viz_img_, LV_OBJ_FLAG_CLICKABLE);
    }
    viz_btn_ = Button(page, "DRIVE", 434, 106, 76, 44, kMagenta, kBtnViz, OnButton, this);
    // Source toggles as padded icon buttons (24 px pixel icons in 60 x 44):
    // RADIO opens the station list; SD CARD leaves online mode (radio / podcast
    // / music API) for the microSD playlist. The active source is a filled
    // tile. (PR #58: Radio DJ Host Mode was removed.)
    BuildSourceIcons();
    radio_btn_ = Button(page, src_icon_px_ != nullptr ? "" : "RADIO", 514, 106, 60, 44, kCyan, kBtnRadio,
                        OnButton, this);
    sd_btn_ = Button(page, src_icon_px_ != nullptr ? "" : "SD", 578, 106, 60, 44, kGreen, kBtnSd, OnButton,
                     this);
    if (src_icon_px_ != nullptr) {
        radio_img_ = lv_image_create(radio_btn_);
        lv_image_set_src(radio_img_, &src_icon_dsc_[0]);
        lv_obj_remove_flag(radio_img_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_center(radio_img_);
        sd_img_ = lv_image_create(sd_btn_);
        lv_image_set_src(sd_img_, &src_icon_dsc_[2]);
        lv_obj_remove_flag(sd_img_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_center(sd_img_);
    }

    // "No SD / no music" overlay over the info + transport area.
    empty_panel_ = lv_obj_create(page);
    lv_obj_set_pos(empty_panel_, 112, 0);
    lv_obj_set_size(empty_panel_, 322, 150);
    lv_obj_set_style_radius(empty_panel_, 4, 0);
    lv_obj_set_style_bg_color(empty_panel_, lv_color_hex(kPanel), 0);
    lv_obj_set_style_bg_opa(empty_panel_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(empty_panel_, lv_color_hex(kMagenta), 0);
    lv_obj_set_style_border_width(empty_panel_, 2, 0);
    NoScroll(empty_panel_);
    empty_label_ = lv_label_create(empty_panel_);
    lv_obj_set_width(empty_label_, 300);
    lv_label_set_long_mode(empty_label_, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(empty_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(empty_label_, lv_color_hex(kMagenta), 0);
    lv_label_set_text(empty_label_, "NO SD / ADD .MP3 TO /MUSIC");
    lv_obj_align(empty_label_, LV_ALIGN_TOP_MID, 0, 14);
    Button(empty_panel_, "RESCAN", 112, 96, 96, 44, kCyan, kBtnRescan, OnButton, this);
    lv_obj_add_flag(empty_panel_, LV_OBJ_FLAG_HIDDEN);

    BuildRadioPanel(page);
    RefreshButtons();
}

void Mp3Page::BuildRadioPanel(lv_obj_t* page) {
    // Covers the info + visualizer area; the transport row stays usable.
    radio_panel_ = lv_obj_create(page);
    lv_obj_set_pos(radio_panel_, 112, 0);
    lv_obj_set_size(radio_panel_, 526, 104);
    lv_obj_set_style_radius(radio_panel_, 3, 0);
    lv_obj_set_style_pad_all(radio_panel_, 0, 0);
    lv_obj_set_style_bg_color(radio_panel_, lv_color_hex(kBg), 0);
    lv_obj_set_style_bg_opa(radio_panel_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(radio_panel_, lv_color_hex(kCyan), 0);
    lv_obj_set_style_border_width(radio_panel_, 1, 0);
    lv_obj_set_style_shadow_width(radio_panel_, 0, 0);
    NoScroll(radio_panel_);

    lv_obj_t* head = Label(radio_panel_, "// RADIO  tap a station  (or ask Anya)", kCyan, 6, 4, 380,
                           LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_color(head, lv_color_hex(kCyan), 0);
    Button(radio_panel_, "CLOSE", 446, 2, 74, 30, kMagenta, kBtnRadioClose, OnButton, this);

    // The station list: plain opaque rows (rule 16) that hand drags to the list.
    lv_obj_t* list = lv_obj_create(radio_panel_);
    lv_obj_remove_style_all(list);
    lv_obj_set_pos(list, 2, 34);
    lv_obj_set_size(list, 520, 68);
    lv_obj_set_style_bg_color(list, lv_color_hex(kBg), 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_row(list, 2, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_column(list, 2, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_remove_flag(list, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_ACTIVE);
    for (int i = 0; i < stream_util::kStationCount; i++) {
        const auto& st = stream_util::kStations[i];
        lv_obj_t* row = lv_obj_create(list);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, 258, 44);
        lv_obj_set_style_bg_color(row, lv_color_hex(kPanel), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(0x1C2340), 0);
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(kCyan), LV_STATE_PRESSED);
        lv_obj_set_style_radius(row, 3, 0);
        lv_obj_set_style_anim_duration(row, 0, 0);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICK_FOCUSABLE);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(row, LV_OBJ_FLAG_SCROLL_CHAIN);
        lv_obj_add_flag(row, LV_OBJ_FLAG_GESTURE_BUBBLE);
        lv_obj_set_user_data(row, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        lv_obj_add_event_cb(row, OnStation, LV_EVENT_CLICKED, this);
        lv_obj_t* name = Label(row, st.name, kText, 6, 4, 246, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_color(name, lv_color_hex(kText), LV_STATE_PRESSED);
        char sub[64];
        snprintf(sub, sizeof(sub), "%s // %s", st.region, st.genre);
        Label(row, sub, kDim, 6, 24, 246, LV_LABEL_LONG_DOT);
    }
    lv_obj_add_flag(radio_panel_, LV_OBJ_FLAG_HIDDEN);
}

void Mp3Page::ShowRadio(bool show) {
    if (radio_panel_ == nullptr) {
        return;
    }
    if (show) {
        lv_obj_remove_flag(radio_panel_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(radio_panel_);
    } else {
        lv_obj_add_flag(radio_panel_, LV_OBJ_FLAG_HIDDEN);
    }
    UpdateSourceButtons(MusicPlayer::GetInstance().streaming());
}

// ============================================================== refresh

std::atomic<int> Mp3Page::pending_viz_{-1};

void Mp3Page::RequestViz(int mode) {
    if (mode < 0 || mode >= static_cast<int>(Visualizer::Mode::kCount)) {
        return;
    }
    CyberdeckSettings::GetInstance().SetMp3Viz(mode);
    pending_viz_ = mode;
}

void Mp3Page::Tick(uint32_t dt_ms) {
    if (page_ == nullptr) {
        return;
    }
    if (int viz = pending_viz_.exchange(-1); viz >= 0) {
        viz_mode_ = static_cast<Visualizer::Mode>(viz);
        RefreshButtons();
    }
    auto& player = MusicPlayer::GetInstance();
    if (player.info_version() != seen_info_) {
        seen_info_ = player.info_version();
        RefreshInfo();
    }
    if (player.cover_version() != seen_cover_) {
        seen_cover_ = player.cover_version();
        RefreshCover();
    }
    const uint32_t elapsed = player.elapsed_ms();
    const uint32_t duration = player.duration_ms();
    RefreshButtons();

    // Time + seek bar (once per second unless dragging).
    uint32_t second = elapsed / 1000;
    if (second != shown_second_ && !seeking_) {
        shown_second_ = second;
        char a[12], b[12], text[32];
        FormatTime(a, sizeof(a), elapsed);
        if (duration > 0) {
            FormatTime(b, sizeof(b), duration);
        } else if (player.streaming() && player.stream_live()) {
            strcpy(b, "LIVE");
        } else {
            strcpy(b, "--:--");
        }
        snprintf(text, sizeof(text), "%s / %s", a, b);
        lv_label_set_text(time_label_, text);
        int pm = duration > 0 ? static_cast<int>(static_cast<uint64_t>(elapsed) * 1000 / duration) : 0;
        lv_slider_set_value(seek_slider_, std::clamp(pm, 0, 1000), LV_ANIM_OFF);
    }

    // Visualizer
    if (viz_buf_ != nullptr && viz_img_ != nullptr) {
        uint8_t bands[MusicPlayer::kBands];
        player.GetBands(bands);
        bool live = player.state() == MusicPlayer::State::kPlaying && !player.held();
        uint8_t level = live ? player.level() : 0;
        if (!live) {
            memset(bands, 0, sizeof(bands));
            // PR #60: nothing audible: the idle visualizer steps once a second
            // instead of 15 full-screen redraws a second (FULL render), so the
            // core 0 flush leaves room for a reply's audio to drain.
            idle_viz_ms_ += dt_ms;
            if (idle_viz_ms_ < kIdleVizMs) {
                return;
            }
            dt_ms = idle_viz_ms_;
        }
        idle_viz_ms_ = 0;
        viz_.Render(viz_buf_, viz_mode_, level, bands, dt_ms);
        lv_obj_invalidate(viz_img_);
    }
}

void Mp3Page::RefreshInfo() {
    auto info = MusicPlayer::GetInstance().GetInfo();
    char buf[32];
    if (!info.source.empty()) {
        snprintf(buf, sizeof(buf), "%s", info.source.c_str());
    } else if (info.count > 0 && info.index >= 0) {
        snprintf(buf, sizeof(buf), "TRK %02d/%02d", info.index + 1, info.count);
    } else if (info.count > 0) {
        snprintf(buf, sizeof(buf), "%d TRACKS", info.count);
    } else {
        snprintf(buf, sizeof(buf), "TRK --/--");
    }
    lv_label_set_text(track_label_, buf);
    if (!info.error.empty() && info.source.empty() && info.index < 0) {
        lv_label_set_text(title_label_, "STREAM ERROR");
        lv_label_set_text(artist_label_, info.error.c_str());
        lv_label_set_text(album_label_, "");
    } else if (info.index >= 0 || !info.source.empty()) {
        lv_label_set_text(title_label_, info.title.empty() ? "UNKNOWN TRACK" : info.title.c_str());
        lv_label_set_text(artist_label_,
                          info.artist.empty() ? "UNKNOWN ARTIST" : info.artist.c_str());
        std::string album = info.album.empty() ? std::string() : "// " + info.album;
        lv_label_set_text(album_label_, album.c_str());
    } else {
        lv_label_set_text(title_label_, info.count > 0 ? "READY // TAP PLAY" : "");
        lv_label_set_text(artist_label_, "");
        lv_label_set_text(album_label_, "");
    }
}

void Mp3Page::RefreshCover() {
    if (cover_buf_ == nullptr || cover_img_ == nullptr) {
        return;
    }
    if (!MusicPlayer::GetInstance().CopyCover(cover_buf_)) {
        cover_art::DrawCassette(cover_buf_);
    }
    lv_obj_invalidate(cover_img_);
}

void Mp3Page::RefreshButtons() {
    auto& player = MusicPlayer::GetInstance();
    int state = static_cast<int>(player.state());
    int repeat = static_cast<int>(player.repeat());
    bool held = player.held();
    bool buffering = player.buffering();
    bool streaming = player.streaming();
    if (state != shown_state_ || held != shown_held_ || buffering != shown_buffering_ ||
        streaming != shown_streaming_) {
        shown_state_ = state;
        shown_held_ = held;
        shown_buffering_ = buffering;
        shown_streaming_ = streaming;
        using S = MusicPlayer::State;
        auto s = static_cast<S>(state);
        SetButtonText(play_btn_, s == S::kPlaying ? "PAUSE" : "PLAY");
        const char* text = "STOP";
        uint32_t color = kDim;
        switch (s) {
            case S::kPlaying:
                text = held ? "HOLD: VOICE" : buffering ? "BUFFERING" : "> PLAYING";
                color = held || buffering ? kYellow : kGreen;
                break;
            case S::kPaused:
                text = "|| PAUSED";
                color = kYellow;
                break;
            case S::kScanning:
                text = "SCANNING...";
                color = kCyan;
                break;
            default:
                break;
        }
        lv_label_set_text(state_label_, text);
        lv_obj_set_style_text_color(state_label_, lv_color_hex(color), 0);

        // An online stream needs no card: the overlay only covers SD playback.
        bool empty = !streaming && (s == S::kNoCard || s == S::kEmpty || s == S::kScanning);
        if (empty) {
            lv_label_set_text(empty_label_,
                              s == S::kScanning ? "SCANNING MICROSD..."
                              : s == S::kNoCard ? "NO SD / ADD .MP3 TO /MUSIC\n\nInsert a FAT32 card, then tap RESCAN"
                                                : "NO SD / ADD .MP3 TO /MUSIC\n\nNo .mp3 / .wav found - tap RESCAN");
            lv_obj_remove_flag(empty_panel_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(empty_panel_, LV_OBJ_FLAG_HIDDEN);
        }
        // Streams can't seek; hide the bar (its knob would also peek out
        // from under the overlays).
        if (empty || streaming) {
            lv_obj_add_flag(seek_slider_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(seek_slider_, LV_OBJ_FLAG_HIDDEN);
        }
    }
    UpdateSourceButtons(streaming);
    if (repeat != shown_repeat_) {
        shown_repeat_ = repeat;
        SetButtonText(repeat_btn_, kRepeatNames[std::clamp(repeat, 0, 2)]);
    }
    char viz[16];
    snprintf(viz, sizeof(viz), "%s", Visualizer::ModeName(viz_mode_));
    lv_obj_t* label = viz_btn_ != nullptr ? lv_obj_get_child(viz_btn_, 0) : nullptr;
    if (label != nullptr && strcmp(lv_label_get_text(label), viz) != 0) {
        lv_label_set_text(label, viz);
    }
}

void Mp3Page::BuildSourceIcons() {
    constexpr int kScale = 2;
    constexpr int kSide = ui_icons::kGrid * kScale;
    constexpr size_t kPx = static_cast<size_t>(kSide) * kSide;
    src_icon_px_ = static_cast<uint32_t*>(heap_caps_calloc(kPx * 4, 4, MALLOC_CAP_SPIRAM));
    if (src_icon_px_ == nullptr) {
        return;  // text buttons instead
    }
    const ui_icons::Icon icons[4] = {ui_icons::kRadio, ui_icons::kRadio, ui_icons::kSdCard, ui_icons::kSdCard};
    const uint32_t inks[4] = {kCyan, kBg, kGreen, kBg};
    for (int i = 0; i < 4; i++) {
        uint32_t* px = src_icon_px_ + kPx * i;
        ui_icons::RenderIcon(icons[i], px, kScale, inks[i]);
        lv_image_dsc_t& d = src_icon_dsc_[i];
        d.header.magic = LV_IMAGE_HEADER_MAGIC;
        d.header.cf = LV_COLOR_FORMAT_ARGB8888;
        d.header.w = kSide;
        d.header.h = kSide;
        d.header.stride = kSide * 4;
        d.data_size = kPx * 4;
        d.data = reinterpret_cast<const uint8_t*>(px);
    }
}

// The active source is a filled tile with a dark icon: RADIO while a stream
// plays or the station list is open, else SD CARD.
void Mp3Page::UpdateSourceButtons(bool streaming) {
    if (radio_btn_ == nullptr || sd_btn_ == nullptr) {
        return;
    }
    const bool radio_open = radio_panel_ != nullptr && !lv_obj_has_flag(radio_panel_, LV_OBJ_FLAG_HIDDEN);
    const int src = streaming || radio_open ? 1 : 0;
    if (src == shown_src_) {
        return;
    }
    shown_src_ = src;
    lv_obj_set_style_bg_color(radio_btn_, lv_color_hex(src == 1 ? kCyan : kPanel), 0);
    lv_obj_set_style_bg_color(sd_btn_, lv_color_hex(src == 0 ? kGreen : kPanel), 0);
    lv_obj_set_style_text_color(radio_btn_, lv_color_hex(src == 1 ? kBg : kCyan), 0);
    lv_obj_set_style_text_color(sd_btn_, lv_color_hex(src == 0 ? kBg : kGreen), 0);
    if (radio_img_ != nullptr) {
        lv_image_set_src(radio_img_, &src_icon_dsc_[src == 1 ? 1 : 0]);
    }
    if (sd_img_ != nullptr) {
        lv_image_set_src(sd_img_, &src_icon_dsc_[src == 0 ? 3 : 2]);
    }
}

void Mp3Page::CycleViz() {
    int next = (static_cast<int>(viz_mode_) + 1) % static_cast<int>(Visualizer::Mode::kCount);
    viz_mode_ = static_cast<Visualizer::Mode>(next);
    CyberdeckSettings::GetInstance().SetMp3Viz(next);
    RefreshButtons();
}

// ============================================================== events

void Mp3Page::OnButton(lv_event_t* e) {
    auto* self = static_cast<Mp3Page*>(lv_event_get_user_data(e));
    auto* btn = static_cast<lv_obj_t*>(lv_event_get_target(e));
    if (self == nullptr || btn == nullptr) {
        return;
    }
    auto& player = MusicPlayer::GetInstance();
    switch (reinterpret_cast<intptr_t>(lv_obj_get_user_data(btn))) {
        case kBtnPrev:
            player.Prev();
            break;
        case kBtnPlay:
            if (player.state() != MusicPlayer::State::kPlaying) {
                // Starting music during a chat: hand the speaker over now
                // instead of waiting for the session to time out to standby.
                Application::GetInstance().EndConversationNow();
            }
            player.TogglePlay();
            break;
        case kBtnNext:
            player.Next();
            break;
        case kBtnRepeat: {
            int next = (static_cast<int>(player.repeat()) + 1) % 3;
            player.SetRepeat(static_cast<MusicPlayer::Repeat>(next));
            self->RefreshButtons();
            break;
        }
        case kBtnViz:
            self->CycleViz();
            break;
        case kBtnRescan:
            player.Rescan();
            break;
        case kBtnRadio:
            self->ShowRadio(lv_obj_has_flag(self->radio_panel_, LV_OBJ_FLAG_HIDDEN));
            break;
        case kBtnRadioClose:
            self->ShowRadio(false);
            break;
        case kBtnSd:
            // Back to the microSD playlist: stops the stream, clears the
            // online queue and rescans the card (OnlineAudio / MusicPlayer
            // tasks do the work; this only queues it).
            self->ShowRadio(false);
            OnlineAudio::GetInstance().ExitToSd();
            break;
        default:
            break;
    }
}

void Mp3Page::OnVizClicked(lv_event_t* e) {
    auto* self = static_cast<Mp3Page*>(lv_event_get_user_data(e));
    if (self != nullptr) {
        self->CycleViz();
    }
}

void Mp3Page::OnStation(lv_event_t* e) {
    auto* self = static_cast<Mp3Page*>(lv_event_get_user_data(e));
    auto* row = static_cast<lv_obj_t*>(lv_event_get_current_target(e));
    if (self == nullptr || row == nullptr) {
        return;
    }
    int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(row)));
    // Starting radio during a chat: hand the speaker over now (like PLAY).
    Application::GetInstance().EndConversationNow();
    OnlineAudio::GetInstance().PlayStationAsync(index);
    self->ShowRadio(false);
}

void Mp3Page::OnSeek(lv_event_t* e) {
    auto* self = static_cast<Mp3Page*>(lv_event_get_user_data(e));
    if (self == nullptr || self->seek_slider_ == nullptr) {
        return;
    }
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        self->seeking_ = true;
    } else if (code == LV_EVENT_VALUE_CHANGED && self->seeking_) {
        // Preview the target time while dragging.
        uint32_t duration = MusicPlayer::GetInstance().duration_ms();
        int pm = lv_slider_get_value(self->seek_slider_);
        char a[12], b[12], text[32];
        FormatTime(a, sizeof(a), static_cast<uint32_t>(static_cast<uint64_t>(duration) * pm / 1000));
        FormatTime(b, sizeof(b), duration);
        snprintf(text, sizeof(text), "%s / %s", a, b);
        lv_label_set_text(self->time_label_, text);
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (self->seeking_) {
            self->seeking_ = false;
            self->shown_second_ = UINT32_MAX;
            MusicPlayer::GetInstance().SeekPermille(lv_slider_get_value(self->seek_slider_));
        }
    }
}
