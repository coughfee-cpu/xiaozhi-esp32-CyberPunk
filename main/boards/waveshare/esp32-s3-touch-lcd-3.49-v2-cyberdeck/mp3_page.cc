#include "mp3_page.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include <esp_heap_caps.h>

#include "cover_art.h"
#include "cyberdeck_settings.h"
#include "application.h"
#include "music_player.h"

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

enum ButtonId : intptr_t { kBtnPrev = 0, kBtnPlay, kBtnNext, kBtnRepeat, kBtnViz, kBtnRescan };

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
    lyric_label_ = Label(page, "", kYellow, 114, 44, 316, LV_LABEL_LONG_SCROLL_CIRCULAR);
    next_lyric_label_ = Label(page, "", kDim, 114, 64, 316, LV_LABEL_LONG_DOT);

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
    viz_btn_ = Button(page, "VIZ", 436, 108, 98, 40, kMagenta, kBtnViz, OnButton, this);
    Button(page, "RESCAN", 538, 108, 98, 40, kDim, kBtnRescan, OnButton, this);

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
    lv_obj_center(empty_label_);
    lv_obj_add_flag(empty_panel_, LV_OBJ_FLAG_HIDDEN);

    RefreshButtons();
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
    if (player.lyrics_version() != seen_lyrics_) {
        seen_lyrics_ = player.lyrics_version();
        lyrics_ = player.GetLyrics();
        shown_line_ = -2;
    }
    const uint32_t elapsed = player.elapsed_ms();
    const uint32_t duration = player.duration_ms();
    RefreshLyrics(elapsed, duration);
    RefreshButtons();

    // Time + seek bar (once per second unless dragging).
    uint32_t second = elapsed / 1000;
    if (second != shown_second_ && !seeking_) {
        shown_second_ = second;
        char a[12], b[12], text[32];
        FormatTime(a, sizeof(a), elapsed);
        if (duration > 0) {
            FormatTime(b, sizeof(b), duration);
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
        }
        viz_.Render(viz_buf_, viz_mode_, level, bands, dt_ms);
        lv_obj_invalidate(viz_img_);
    }
}

void Mp3Page::RefreshInfo() {
    auto info = MusicPlayer::GetInstance().GetInfo();
    char buf[32];
    if (info.count > 0 && info.index >= 0) {
        snprintf(buf, sizeof(buf), "TRK %02d/%02d", info.index + 1, info.count);
    } else if (info.count > 0) {
        snprintf(buf, sizeof(buf), "%d TRACKS", info.count);
    } else {
        snprintf(buf, sizeof(buf), "TRK --/--");
    }
    lv_label_set_text(track_label_, buf);
    if (info.index >= 0) {
        lv_label_set_text(title_label_, info.title.empty() ? "UNKNOWN TRACK" : info.title.c_str());
        std::string sub = info.artist.empty() ? std::string("UNKNOWN ARTIST") : info.artist;
        if (!info.album.empty()) {
            sub += "  //  " + info.album;
        }
        lv_label_set_text(artist_label_, sub.c_str());
    } else {
        lv_label_set_text(title_label_, info.count > 0 ? "READY // TAP PLAY" : "");
        lv_label_set_text(artist_label_, "");
    }
    shown_line_ = -2;  // lyric note may have changed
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

void Mp3Page::RefreshLyrics(uint32_t elapsed_ms, uint32_t duration_ms) {
    int line = lyrics_.lines.empty() ? -3 : lyrics_.LineAt(elapsed_ms, duration_ms);
    if (line == shown_line_) {
        return;
    }
    shown_line_ = line;
    if (lyrics_.lines.empty()) {
        auto info = MusicPlayer::GetInstance().GetInfo();
        const char* note = "";
        if (info.index >= 0) {
            if (info.lyrics_note == "FETCHING") {
                note = "// SYNCING LYRICS FROM LRCLIB...";
            } else if (info.lyrics_note == "OFFLINE") {
                note = "// NO .LRC - WI-FI OFF";
            } else if (info.lyrics_note == "NO LYRICS") {
                note = "// NO LYRICS FOUND";
            }
        }
        lv_label_set_text(lyric_label_, note);
        lv_label_set_text(next_lyric_label_, "");
        return;
    }
    if (line < 0) {
        lv_label_set_text(lyric_label_, "...");
        lv_label_set_text(next_lyric_label_, lyrics_.lines[0].text.c_str());
        return;
    }
    const auto& cur = lyrics_.lines[line].text;
    lv_label_set_text(lyric_label_, cur.empty() ? "~" : cur.c_str());
    if (line + 1 < static_cast<int>(lyrics_.lines.size())) {
        lv_label_set_text(next_lyric_label_, lyrics_.lines[line + 1].text.c_str());
    } else {
        lv_label_set_text(next_lyric_label_, "");
    }
}

void Mp3Page::RefreshButtons() {
    auto& player = MusicPlayer::GetInstance();
    int state = static_cast<int>(player.state());
    int repeat = static_cast<int>(player.repeat());
    bool held = player.held();
    if (state != shown_state_ || held != shown_held_) {
        shown_state_ = state;
        shown_held_ = held;
        using S = MusicPlayer::State;
        auto s = static_cast<S>(state);
        SetButtonText(play_btn_, s == S::kPlaying ? "PAUSE" : "PLAY");
        const char* text = "STOP";
        uint32_t color = kDim;
        switch (s) {
            case S::kPlaying:
                text = held ? "HOLD: VOICE" : "> PLAYING";
                color = held ? kYellow : kGreen;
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

        bool empty = s == S::kNoCard || s == S::kEmpty || s == S::kScanning;
        if (empty) {
            lv_label_set_text(empty_label_,
                              s == S::kScanning ? "SCANNING MICROSD..."
                              : s == S::kNoCard ? "NO SD / ADD .MP3 TO /MUSIC\n\nInsert a FAT32 card, then tap RESCAN"
                                                : "NO SD / ADD .MP3 TO /MUSIC\n\nNo .mp3 / .wav found - tap RESCAN");
            lv_obj_remove_flag(empty_panel_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(empty_panel_, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (repeat != shown_repeat_) {
        shown_repeat_ = repeat;
        SetButtonText(repeat_btn_, kRepeatNames[std::clamp(repeat, 0, 2)]);
    }
    char viz[16];
    snprintf(viz, sizeof(viz), "VIZ %s", Visualizer::ModeName(viz_mode_));
    lv_obj_t* label = viz_btn_ != nullptr ? lv_obj_get_child(viz_btn_, 0) : nullptr;
    if (label != nullptr && strcmp(lv_label_get_text(label), viz) != 0) {
        lv_label_set_text(label, viz);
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
