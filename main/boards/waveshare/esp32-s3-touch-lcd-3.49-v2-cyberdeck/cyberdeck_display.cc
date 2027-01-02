#include "cyberdeck_display.h"
#include "screen_policy.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstdio>
#include <cstring>

#include <esp_heap_caps.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_log.h>
#include <esp_lvgl_port.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "anya_behavior.h"
#include "application.h"
#include "assets/lang_config.h"
#include "audio_codec.h"
#include "codecs/box_audio_codec.h"
#include "cyberdeck_backlight.h"
#include "cyberdeck_power.h"
#include "battery_monitor.h"
#include "board.h"
#include "config.h"
#include "cyberdeck_settings.h"
#include "hub_art.h"
#include "hub_layout.h"
#include "hub_ribbon.h"
#include "lvgl_theme.h"
#include "music_player.h"
#include "rpg_cache.h"
#include "rpg_game.h"
#include "save_mirror.h"
#include "tama_game.h"
#include "sd_voice.h"
#include "audio_guard.h"
#include "cyberdeck_audio_codec.h"
#include "sfx_player.h"
#include "frame_policy.h"

#define TAG "CyberdeckDisplay"

namespace {
// Neon palette
constexpr uint32_t kColorBg = 0x05060F;
constexpr uint32_t kColorPanel = 0x0B0F1E;
constexpr uint32_t kColorCyan = 0x00F0FF;
constexpr uint32_t kColorMagenta = 0xFF2E97;
constexpr uint32_t kColorYellow = 0xFFD23F;
constexpr uint32_t kColorAmber = 0xFF9F1C;
constexpr uint32_t kColorText = 0xE8F7FF;
static_assert(hub::kRibbonTextColor == kColorText && hub::kRibbonAlertColor == kColorYellow, "ribbon label colours");
constexpr uint32_t kColorDim = 0x5A6A8A;
constexpr uint32_t kColorRed = 0xFF3B3B;
constexpr uint32_t kColorGreen = 0x39FF14;
constexpr uint32_t kColorBarSeam = 0x100F1A;  // PR #65 top bar: bottom seam
constexpr uint32_t kColorBarDim = 0xA49EC8;   // PR #65 top bar: secondary text (steps)
constexpr uint32_t kMp3TickMs = 66;  // MP3 page + visualizer: 15 FPS
constexpr int64_t kVolumePreviewUs = 66 * 1000;  // live volume while dragging: <= 15 Hz

constexpr int kTabWidth = 58;
constexpr int kTouchMin = 44;  // minimum touch hitbox

const char* const kTabNames[CyberdeckDisplay::kTabCount] = {"ANYA", "TAMA", "RPG", "MP3", "SET"};
const char* const kTimeoutNames[4] = {"15s", "30s", "60s", "NEVER"};

// Panel flush state (one panel per board)
constexpr int kFlushRows = LVGL_FLUSH_CHUNK_ROWS;
constexpr int kFlushChunks = DISPLAY_HEIGHT / kFlushRows;  // 20
static_assert(DISPLAY_HEIGHT % kFlushRows == 0, "chunks must tile the panel");
static_assert(DISPLAY_LANDSCAPE_ROTATION == LV_DISPLAY_ROTATION_90,
              "RotateChunk() implements the 90 degree landscape mapping only");
SemaphoreHandle_t g_chunk_free_sem = nullptr;  // counting: free DMA buffers (2)
SemaphoreHandle_t g_frame_done_sem = nullptr;  // flush task -> LVGL wait callback
uint16_t* g_dma_buf[2] = {};                   // internal, DMA-capable
TaskHandle_t g_flush_task = nullptr;
std::atomic<const uint16_t*> g_flush_frame{nullptr};
std::atomic<uint32_t> g_frames_flushed{0};  // every full frame handed to the panel
// PR #49 frame timing. The two windows (diag, and since the last UI tick) are
// LVGL-task only: refresh start, flush callback, flush wait, touch reads and
// timer callbacks all run there. The flush task (core 0) reports via atomics.
framepolicy::FrameWindow g_frame_win;
framepolicy::FrameWindow g_tick_win;
int64_t g_refr_start_us = 0;
// PR #76 render spike diag (LVGL task only): invalidations since the last
// render started (the next frame's dirty set), the set the current render
// draws, and the last render >= kRenderSpikeUs (start / end, dirty set).
framepolicy::DirtyUnion g_dirty_pending;
framepolicy::DirtyUnion g_dirty_frame;
struct RenderSpike {
    bool pending = false;
    uint32_t us = 0;
    int64_t start_us = 0, end_us = 0;
    framepolicy::DirtyUnion dirty;
} g_render_spike;
int64_t g_last_touch_us = 0;
std::atomic<uint32_t> g_flush_count{0};
std::atomic<uint32_t> g_flush_sum_us{0};  // < 72 min of flushing per window
std::atomic<uint32_t> g_flush_max_us{0};
std::atomic<uint32_t> g_flush_tick_max_us{0};

void AtomicMax(std::atomic<uint32_t>& a, uint32_t v) {
    uint32_t cur = a.load(std::memory_order_relaxed);
    while (v > cur && !a.compare_exchange_weak(cur, v, std::memory_order_relaxed)) {
    }
}
esp_lcd_panel_handle_t g_flush_panel = nullptr;

// Panel power (screen lock). The mutex serialises frames and panel commands:
// a command never goes out while a frame's DMA chunks are still queued.
esp_lcd_panel_io_handle_t g_panel_io = nullptr;
SemaphoreHandle_t g_panel_mutex = nullptr;
std::atomic<int64_t> g_panel_ready_us{0};     // earliest frame after SLPOUT
std::atomic<bool> g_disp_on_pending{false};   // DISPON after the first fresh frame
#if LCD_SLEEP_ON_LOCK
int64_t g_panel_slept_us = 0;                 // last SLPIN (SLPOUT must wait 120 ms)
#endif

// Wake: the backlight comes back only once the first fresh frame is in panel
// RAM (set by ExitSleepLocked, applied by the flush task under g_panel_mutex),
// so the stale image from before the lock never shows. -1 = nothing pending.
CyberdeckBacklight* g_backlight = nullptr;
std::atomic<int> g_wake_level{-1};
std::atomic<int64_t> g_wake_deadline_us{0};  // CheckWakeBacklight fallback if no frame comes
std::atomic<int64_t> g_wake_start_us{0};     // ExitSleepLocked, for the first-frame latency log
std::atomic<int64_t> g_wake_frame_us{0};     // the wake frame reached the panel (flush task)
// Boot: the saved brightness, applied after the first boot frame (or by the
// fallback timer). Separate from the wake path. -1 = nothing pending.
std::atomic<int> g_boot_level{-1};
esp_timer_handle_t g_boot_backlight_timer = nullptr;

void ApplyBootBacklight(const char* how) {
    int level = g_boot_level.exchange(-1);
    if (level >= 0 && g_backlight != nullptr) {
        ESP_LOGI("CyberdeckDisplay", "Boot backlight %d%% (%s)", level, how);
        g_backlight->SetLevel(static_cast<uint8_t>(level));  // non-blocking fade
    }
}
constexpr uint8_t kLcdCmdSlpIn = 0x10;
constexpr uint8_t kLcdCmdSlpOut = 0x11;
constexpr uint8_t kLcdCmdDispOff = 0x28;
constexpr uint8_t kLcdCmdDispOn = 0x29;

// AXS15231B over QSPI: opcode 0x02, the DCS command in bits 15..8 (as the
// esp_lcd_axs15231b driver's tx_param does).
void PanelCommand(uint8_t cmd) {
    if (g_panel_io == nullptr) {
        return;
    }
    int lcd_cmd = static_cast<int>((0x02u << 24) | (static_cast<uint32_t>(cmd) << 8));
    esp_err_t err = esp_lcd_panel_io_tx_param(g_panel_io, lcd_cmd, nullptr, 0);
    if (err != ESP_OK) {
        ESP_LOGW("CyberdeckDisplay", "LCD command 0x%02X failed: %s", cmd, esp_err_to_name(err));
    }
}

// Panel rows [y0, y0 + kFlushRows) of the native 172 x 640 portrait panel from
// the 640 x 172 landscape frame, byte-swapped for the panel. LVGL's 90 degree
// rotation maps logical (x, y) to panel (y, 639 - x), so these rows are logical
// columns [640 - y0 - kFlushRows, 640 - y0). Two logical rows are done at once:
// their pixels are neighbours in a panel row, so each store writes 2 pixels
// (one aligned uint32_t) into the internal DMA buffer. The inner loop reads 32
// consecutive pixels (one 64-byte PSRAM cache line) from each of the two rows.
static_assert(CYBERDECK_UI_HEIGHT % 2 == 0 && DISPLAY_WIDTH % 2 == 0, "paired pixel stores");
void RotateChunk(const uint16_t* frame, uint16_t* dst, int y0) {
    const int x0 = CYBERDECK_UI_WIDTH - y0 - kFlushRows;
    uint32_t* out_base = reinterpret_cast<uint32_t*>(dst);
    constexpr int kWordsPerRow = DISPLAY_WIDTH / 2;
    for (int y = 0; y < CYBERDECK_UI_HEIGHT; y += 2) {
        const uint16_t* a = frame + y * CYBERDECK_UI_WIDTH + x0;  // logical row y
        const uint16_t* b = a + CYBERDECK_UI_WIDTH;               // logical row y + 1
        uint32_t* out = out_base + (kFlushRows - 1) * kWordsPerRow + y / 2;
        for (int k = 0; k < kFlushRows; k++) {
            uint32_t va = a[k];
            uint32_t vb = b[k];
            va = ((va >> 8) | (va << 8)) & 0xFFFFu;  // panel wants big-endian RGB565
            vb = ((vb >> 8) | (vb << 8)) & 0xFFFFu;
            *out = va | (vb << 16);  // little-endian: pixel y first, then y + 1
            out -= kWordsPerRow;
        }
    }
}

// Sends one whole frame. Never writes to `frame`: it is LVGL's draw buffer.
void SendFrame(const uint16_t* frame) {
    for (int i = 0; i < kFlushChunks; i++) {
        xSemaphoreTake(g_chunk_free_sem, portMAX_DELAY);
        uint16_t* dst = g_dma_buf[i & 1];
        const int y0 = i * kFlushRows;
        RotateChunk(frame, dst, y0);
        if (esp_lcd_panel_draw_bitmap(g_flush_panel, 0, y0, DISPLAY_WIDTH, y0 + kFlushRows, dst) !=
            ESP_OK) {
            xSemaphoreGive(g_chunk_free_sem);  // no completion callback will come
        }
    }
    // Both buffers back = both transfers done.
    xSemaphoreTake(g_chunk_free_sem, portMAX_DELAY);
    xSemaphoreTake(g_chunk_free_sem, portMAX_DELAY);
    xSemaphoreGive(g_chunk_free_sem);
    xSemaphoreGive(g_chunk_free_sem);
}

// One frame with the panel-power bookkeeping: waits out the SLPOUT settle time
// and turns the display on once the first fresh frame is in panel RAM.
void SendFrameGuarded(const uint16_t* frame) {
    if (g_panel_mutex != nullptr) {
        xSemaphoreTake(g_panel_mutex, portMAX_DELAY);
    }
    int64_t wait_us = g_panel_ready_us.load() - esp_timer_get_time();
    if (wait_us > 0) {
        vTaskDelay(std::max<TickType_t>(1, pdMS_TO_TICKS((wait_us + 999) / 1000)));
    }
    SendFrame(frame);
    if (g_disp_on_pending.exchange(false)) {
        PanelCommand(kLcdCmdDispOn);
    }
    if (int level = g_wake_level.exchange(-1); level >= 0 && g_backlight != nullptr) {
        g_backlight->SetLevel(static_cast<uint8_t>(level));  // non-blocking fade (esp_timer)
        g_wake_frame_us = esp_timer_get_time();               // logged by CheckWakeBacklight
    }
    ApplyBootBacklight("first frame");
    if (g_panel_mutex != nullptr) {
        xSemaphoreGive(g_panel_mutex);
    }
}

// Screen lock: DISPOFF + SLPIN. Wake: SLPOUT now, the frame waits 20 ms, then
// DISPON follows the first fresh frame (so the old image never flashes up).
void PanelSetSleep(bool sleep) {
#if LCD_SLEEP_ON_LOCK
    if (g_panel_io == nullptr || g_panel_mutex == nullptr) {
        return;
    }
    xSemaphoreTake(g_panel_mutex, portMAX_DELAY);  // waits for a frame in flight
    if (sleep) {
        g_disp_on_pending = false;
        PanelCommand(kLcdCmdDispOff);
        PanelCommand(kLcdCmdSlpIn);
        g_panel_slept_us = esp_timer_get_time();
    } else {
        int64_t since_us = esp_timer_get_time() - g_panel_slept_us;
        if (since_us < 120 * 1000) {  // DCS: 120 ms between SLPIN and SLPOUT
            vTaskDelay(std::max<TickType_t>(1, pdMS_TO_TICKS((120 * 1000 - since_us) / 1000 + 1)));
        }
        PanelCommand(kLcdCmdSlpOut);
        g_panel_ready_us = esp_timer_get_time() + LCD_SLPOUT_DELAY_MS * 1000LL;
        g_disp_on_pending = true;
    }
    xSemaphoreGive(g_panel_mutex);
#else
    (void)sleep;
#endif
}

uint32_t LvglTickMs() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }

void SetTouchReadPeriod(uint32_t ms) {
    for (lv_indev_t* indev = lv_indev_get_next(nullptr); indev != nullptr;
         indev = lv_indev_get_next(indev)) {
        if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER) {
            if (lv_timer_t* read = lv_indev_get_read_timer(indev); read != nullptr) {
                lv_timer_set_period(read, ms);
            }
        }
    }
}

// Deep standby: stop / restart the pointer read timer itself.
void SetTouchReadPaused(bool paused) {
    for (lv_indev_t* indev = lv_indev_get_next(nullptr); indev != nullptr;
         indev = lv_indev_get_next(indev)) {
        if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER) {
            if (lv_timer_t* read = lv_indev_get_read_timer(indev); read != nullptr) {
                if (paused) {
                    lv_timer_pause(read);
                } else {
                    lv_timer_resume(read);
                }
            }
        }
    }
}

void FlushTask(void*) {
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        const uint16_t* frame = g_flush_frame.load(std::memory_order_acquire);
        if (frame != nullptr) {
            const int64_t t0 = esp_timer_get_time();
            SendFrameGuarded(frame);
            const uint32_t us = static_cast<uint32_t>(esp_timer_get_time() - t0);
            g_flush_count.fetch_add(1, std::memory_order_relaxed);
            g_flush_sum_us.fetch_add(us, std::memory_order_relaxed);
            AtomicMax(g_flush_max_us, us);
            AtomicMax(g_flush_tick_max_us, us);
        }
        xSemaphoreGive(g_frame_done_sem);
    }
}

// 9 x 8 heart particle (ARGB8888)
constexpr int kHeartW = 9;
constexpr int kHeartH = 8;
uint32_t g_heart_pixels[kHeartW * kHeartH];
lv_image_dsc_t g_heart_dsc = {};

void InitHeartImage() {
    static const char* rows[kHeartH] = {
        ".XX...XX.", "XXXX.XXXX", "XXXXXXXXX", "XXXXXXXXX",
        ".XXXXXXX.", "..XXXXX..", "...XXX...", "....X....",
    };
    for (int y = 0; y < kHeartH; y++) {
        for (int x = 0; x < kHeartW; x++) {
            g_heart_pixels[y * kHeartW + x] = rows[y][x] == 'X' ? (0xFF000000 | kColorMagenta) : 0;
        }
    }
    g_heart_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    g_heart_dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
    g_heart_dsc.header.w = kHeartW;
    g_heart_dsc.header.h = kHeartH;
    g_heart_dsc.header.stride = kHeartW * 4;
    g_heart_dsc.data_size = sizeof(g_heart_pixels);
    g_heart_dsc.data = reinterpret_cast<const uint8_t*>(g_heart_pixels);
}

void StylePlain(lv_obj_t* obj, uint32_t bg, lv_opa_t opa = LV_OPA_COVER) {
    lv_obj_set_style_radius(obj, 0, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(obj, opa, 0);
    lv_obj_set_scrollbar_mode(obj, LV_SCROLLBAR_MODE_OFF);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
}

constexpr const char* kIdleSubtitle = "Hi~ I'm Anya / 小雯. Say \"Hi 小雯\" or \"Anya\"!";

lv_obj_t* MakeLabel(lv_obj_t* parent, const char* text, uint32_t color) {
    lv_obj_t* label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    return label;
}

lv_obj_t* MakeNeonButton(lv_obj_t* parent, const char* text, int w, int h, uint32_t color) {
    lv_obj_t* btn = lv_button_create(parent);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_style_radius(btn, 4, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(kColorPanel), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(btn, lv_color_hex(color), 0);
    lv_obj_set_style_border_width(btn, 2, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(color), LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(btn, lv_color_hex(color), LV_STATE_CHECKED);
    lv_obj_set_style_text_color(btn, lv_color_hex(color), 0);
    lv_obj_set_style_text_color(btn, lv_color_hex(kColorBg), LV_STATE_PRESSED);
    lv_obj_set_style_text_color(btn, lv_color_hex(kColorBg), LV_STATE_CHECKED);
    lv_obj_set_style_pad_all(btn, 0, 0);
    if (h < kTouchMin) {
        lv_obj_set_ext_click_area(btn, (kTouchMin - h + 1) / 2);
    }
    lv_obj_t* label = lv_label_create(btn);
    lv_label_set_text(label, text);
    lv_obj_center(label);
    return btn;
}

void StyleBar(lv_obj_t* bar, uint32_t color) {
    lv_obj_set_style_radius(bar, 2, 0);
    lv_obj_set_style_radius(bar, 2, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(bar, lv_color_hex(0x1C2340), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(bar, lv_color_hex(color), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_INDICATOR);
}

void StyleSlider(lv_obj_t* slider, uint32_t color) {
    StyleBar(slider, color);
    lv_obj_set_style_bg_color(slider, lv_color_hex(kColorText), LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, 6, LV_PART_KNOB);
    lv_obj_set_ext_click_area(slider, 16);
}

void StyleSwitch(lv_obj_t* sw) {
    lv_obj_set_size(sw, 64, 30);
    lv_obj_set_style_bg_color(sw, lv_color_hex(0x1C2340), 0);
    // C++20+ deprecates mixing enum types in '|': combine as lv_style_selector_t.
    lv_obj_set_style_bg_color(sw, lv_color_hex(kColorMagenta),
                              static_cast<lv_style_selector_t>(LV_PART_INDICATOR) |
                                  static_cast<lv_style_selector_t>(LV_STATE_CHECKED));
    lv_obj_set_style_bg_color(sw, lv_color_hex(kColorText), LV_PART_KNOB);
    lv_obj_set_ext_click_area(sw, 8);
}

}  // namespace

// ============================================================== panel flush

bool CyberdeckDisplay::FlushReadyCallback(esp_lcd_panel_io_handle_t panel_io,
                                          esp_lcd_panel_io_event_data_t* edata, void* user_ctx) {
    BaseType_t woken = pdFALSE;
    if (g_chunk_free_sem != nullptr) {
        xSemaphoreGiveFromISR(g_chunk_free_sem, &woken);
    }
    return woken == pdTRUE;
}

// FULL render mode (the panel takes whole frames only). With two frame buffers
// the flush task sends this frame while LVGL renders the next one into the other
// buffer; FlushWaitCallback() blocks (instead of LVGL's busy-wait) until it is
// done. DIRECT mode was tried and rejected: LVGL 9.5 leaves stale scrollbar
// pixels there (it does not always invalidate them), i.e. trails on lists.
void CyberdeckDisplay::FlushCallback(lv_display_t* drv, const lv_area_t* area, uint8_t* color_map) {
    (void)area;
    if (g_flush_panel == nullptr || g_dma_buf[0] == nullptr || g_dma_buf[1] == nullptr ||
        !lv_display_flush_is_last(drv)) {
        lv_display_flush_ready(drv);
        return;
    }
    const uint16_t* frame = reinterpret_cast<const uint16_t*>(color_map);
    g_frames_flushed.fetch_add(1, std::memory_order_relaxed);  // PR #48 UI diag fps
    if (g_refr_start_us > 0) {  // PR #49: layout + render of this frame
        const uint32_t us = static_cast<uint32_t>(esp_timer_get_time() - g_refr_start_us);
        g_frame_win.render.Add(us);
        g_tick_win.render.Add(us);
        if (us >= framepolicy::kRenderSpikeUs && !g_render_spike.pending) {  // PR #76
            g_render_spike.pending = true;
            g_render_spike.us = us;
            g_render_spike.start_us = g_refr_start_us;
            g_render_spike.end_us = g_refr_start_us + us;
            g_render_spike.dirty = g_dirty_frame;
        }
        g_refr_start_us = 0;
    }
    if (g_flush_task != nullptr && lv_display_is_double_buffered(drv)) {
        g_flush_frame.store(frame, std::memory_order_release);
        xTaskNotifyGive(g_flush_task);  // flush_ready comes via FlushWaitCallback
        return;
    }
    SendFrameGuarded(frame);  // single buffer: LVGL must not draw until the frame is out
    lv_display_flush_ready(drv);
}

void CyberdeckDisplay::FlushWaitCallback(lv_display_t* drv) {
    (void)drv;
    const int64_t t0 = esp_timer_get_time();
    xSemaphoreTake(g_frame_done_sem, portMAX_DELAY);
    const uint32_t us = static_cast<uint32_t>(esp_timer_get_time() - t0);
    g_frame_win.wait.Add(us);  // LVGL blocked on the previous frame's send
    g_tick_win.wait.Add(us);
}

// REFR_START -> (render, flush callback) -> REFR_READY. A refresh with nothing
// dirty never reaches the flush callback: REFR_READY drops its start time.
void CyberdeckDisplay::OnRefrStart(lv_event_t* e) {
    const bool start = lv_event_get_code(e) == LV_EVENT_REFR_START;
    g_refr_start_us = start ? esp_timer_get_time() : 0;
    if (start) {  // PR #76: this render draws what was invalidated before it
        g_dirty_frame = g_dirty_pending;
        g_dirty_pending.Clear();
    }
}

// PR #76: every lv_inv_area outside a render (the ones LVGL sends while
// rendering are its own area splitting, not new dirt).
// PR D.1: in FULL render mode LVGL 9.3's lv_inv_area returns before it sends
// LV_EVENT_INVALIDATE_AREA (lv_refr.c: the whole screen is marked and only
// LV_EVENT_REFR_REQUEST goes out), so the spike line read "dirty 0 area(s)
// union 0x0". REFR_REQUEST is counted too: in FULL mode each one is the whole
// screen (framepolicy::DirtyUnion::AddFullScreen).
void CyberdeckDisplay::OnInvalidateArea(lv_event_t* e) {
    if (g_refr_start_us > 0) return;
    if (lv_event_get_code(e) == LV_EVENT_REFR_REQUEST) {
        // This board always renders FULL (rule 16: lv_display_set_render_mode below).
        lv_display_t* d = static_cast<lv_display_t*>(lv_event_get_current_target(e));
        if (d != nullptr) {
            g_dirty_pending.AddFullScreen(lv_display_get_horizontal_resolution(d),
                                          lv_display_get_vertical_resolution(d));
        }
        return;
    }
    const lv_area_t* a = static_cast<const lv_area_t*>(lv_event_get_param(e));
    if (a != nullptr) g_dirty_pending.Add(a->x1, a->y1, a->x2, a->y2);
}

void CyberdeckDisplay::NoteTouchRead() {
    const int64_t now = esp_timer_get_time();
    if (g_last_touch_us > 0) {
        const uint32_t ms = static_cast<uint32_t>((now - g_last_touch_us) / 1000);
        if (ms < 1000) {  // a paused read timer (lock) is not input lag
            g_frame_win.AddTouchGap(ms);
            g_tick_win.AddTouchGap(ms);
        }
    }
    g_last_touch_us = now;
}

void CyberdeckDisplay::NoteTimer(framepolicy::TimerId id, int64_t start_us) {
    const uint32_t us = static_cast<uint32_t>(esp_timer_get_time() - start_us);
    g_frame_win.AddTimer(id, us);
    g_tick_win.AddTimer(id, us);
}

// ============================================================== construction

CyberdeckDisplay::CyberdeckDisplay(esp_lcd_panel_io_handle_t panel_io,
                                   esp_lcd_panel_handle_t panel, CyberdeckBacklight* backlight,
                                   BatteryMonitor* battery, CyberdeckHooks hooks)
    : LcdDisplay(panel_io, panel, DISPLAY_WIDTH, DISPLAY_HEIGHT),
      backlight_(backlight),
      battery_(battery),
      hooks_(std::move(hooks)) {
    lv_init();
    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    port_cfg.task_priority = LVGL_TASK_PRIORITY;
    port_cfg.task_affinity = LVGL_TASK_CORE;
    port_cfg.timer_period_ms = LVGL_TICK_PERIOD_MS;
    port_cfg.task_stack = LVGL_PORT_TASK_STACK;
    lvgl_port_init(&port_cfg);

    g_flush_panel = panel_;
    g_panel_io = panel_io_;
    g_backlight = backlight_;
    g_panel_mutex = xSemaphoreCreateMutex();
    g_chunk_free_sem = xSemaphoreCreateCounting(2, 2);
    g_frame_done_sem = xSemaphoreCreateBinary();
    for (auto& buf : g_dma_buf) {
        buf = static_cast<uint16_t*>(
            heap_caps_malloc(LVGL_DMA_BUFF_LEN, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    }
    auto* frame1 = heap_caps_aligned_alloc(64, LVGL_FRAME_BUFF_LEN, MALLOC_CAP_SPIRAM);
    auto* frame2 = heap_caps_aligned_alloc(64, LVGL_FRAME_BUFF_LEN, MALLOC_CAP_SPIRAM);
    if (g_chunk_free_sem == nullptr || g_frame_done_sem == nullptr || g_dma_buf[0] == nullptr ||
        g_dma_buf[1] == nullptr || frame1 == nullptr) {
        ESP_LOGE(TAG, "Failed to allocate display buffers");
        g_flush_panel = nullptr;
        return;
    }
    if (panel_ == nullptr) {
        ESP_LOGE(TAG, "No LCD panel: display disabled");
        return;
    }
    if (frame2 != nullptr &&
        xTaskCreatePinnedToCore(FlushTask, "lcd_flush", LVGL_FLUSH_TASK_STACK, nullptr,
                                LVGL_FLUSH_TASK_PRIORITY, &g_flush_task, LVGL_FLUSH_TASK_CORE) != pdPASS) {
        g_flush_task = nullptr;
    }
    if (g_flush_task == nullptr && frame2 != nullptr) {
        heap_caps_free(frame2);  // no async flush: one buffer, synchronous sends
        frame2 = nullptr;
    }
    if (frame2 == nullptr) {
        ESP_LOGW(TAG, "Single frame buffer: synchronous panel flush");
    }

    lvgl_port_lock(0);
    display_ = lv_display_create(DISPLAY_WIDTH, DISPLAY_HEIGHT);
    if (display_ == nullptr) {
        lvgl_port_unlock();
        ESP_LOGE(TAG, "lv_display_create failed");
        return;
    }
    // Tick from esp_timer_get_time(): the port's 5 ms tick esp_timer is stopped
    // while the screen is locked (it would wake the chip 200 times a second).
    lv_tick_set_cb(LvglTickMs);
    lv_display_set_flush_cb(display_, FlushCallback);
    lv_display_set_flush_wait_cb(display_, FlushWaitCallback);
    lv_display_set_user_data(display_, panel_);
    lv_display_set_rotation(display_, DISPLAY_LANDSCAPE_ROTATION);
    // Landscape-shaped draw buffers (lv_display_set_buffers() would size them
    // for the unrotated 172 x 640 panel).
    lv_draw_buf_init(&draw_bufs_[0], CYBERDECK_UI_WIDTH, CYBERDECK_UI_HEIGHT, LV_COLOR_FORMAT_RGB565,
                     CYBERDECK_UI_WIDTH * 2, frame1, LVGL_FRAME_BUFF_LEN);
    if (frame2 != nullptr) {
        lv_draw_buf_init(&draw_bufs_[1], CYBERDECK_UI_WIDTH, CYBERDECK_UI_HEIGHT,
                         LV_COLOR_FORMAT_RGB565, CYBERDECK_UI_WIDTH * 2, frame2, LVGL_FRAME_BUFF_LEN);
    }
    lv_display_set_draw_buffers(display_, &draw_bufs_[0], frame2 != nullptr ? &draw_bufs_[1] : nullptr);
    lv_display_set_render_mode(display_, LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_add_event_cb(display_, OnRefrStart, LV_EVENT_REFR_START, nullptr);  // PR #49 render timing
    lv_display_add_event_cb(display_, OnRefrStart, LV_EVENT_REFR_READY, nullptr);
    lv_display_add_event_cb(display_, OnInvalidateArea, LV_EVENT_INVALIDATE_AREA, nullptr);  // PR #76
    lv_display_add_event_cb(display_, OnInvalidateArea, LV_EVENT_REFR_REQUEST, nullptr);  // PR D.1 (FULL mode)
    if (lv_timer_t* refr = lv_display_get_refr_timer(display_); refr != nullptr) {
        lv_timer_set_period(refr, LVGL_REFRESH_PERIOD_MS);
    }
    lvgl_port_unlock();

    esp_lcd_panel_io_callbacks_t cbs = {};
    cbs.on_color_trans_done = FlushReadyCallback;
    esp_lcd_panel_io_register_event_callbacks(panel_io_, &cbs, display_);

    // The UI sees the rotated, landscape resolution.
    width_ = CYBERDECK_UI_WIDTH;
    height_ = CYBERDECK_UI_HEIGHT;
    InitHeartImage();
}

CyberdeckDisplay::~CyberdeckDisplay() {
    if (ui_timer_ != nullptr) {
        lv_timer_delete(ui_timer_);
    }
    if (sleep_timer_ != nullptr) {
        lv_timer_delete(sleep_timer_);
    }
    if (mp3_timer_ != nullptr) {
        lv_timer_delete(mp3_timer_);
    }
    if (tama_timer_ != nullptr) {
        lv_timer_delete(tama_timer_);
    }
    if (rpg_timer_ != nullptr) {
        lv_timer_delete(rpg_timer_);
    }
}

// ============================================================== layout

void CyberdeckDisplay::SetupUI() {
    if (setup_ui_called_) {
        return;
    }
    Display::SetupUI();
    if (display_ == nullptr) {
        ESP_LOGE(TAG, "SetupUI skipped: no LVGL display");
        return;
    }
    DisplayLockGuard lock(this);

    auto theme = static_cast<LvglTheme*>(current_theme_);
    auto screen = lv_screen_active();
    if (screen == nullptr) {
        return;
    }
    if (theme != nullptr && theme->text_font() != nullptr) {
        lv_obj_set_style_text_font(screen, theme->text_font()->font(), 0);
    }
    lv_obj_set_style_bg_color(screen, lv_color_hex(kColorBg), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(screen, lv_color_hex(kColorText), 0);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

    // Viewport pages first so the status bar's enlarged tab hitboxes win.
    container_ = lv_obj_create(screen);
    StylePlain(container_, kColorBg);
    lv_obj_set_size(container_, CYBERDECK_UI_WIDTH, CYBERDECK_VIEW_HEIGHT);
    lv_obj_set_pos(container_, 0, CYBERDECK_STATUS_HEIGHT);
    for (int i = 0; i < kTabCount; i++) {
        pages_[i] = lv_obj_create(container_);
        StylePlain(pages_[i], kColorBg);
        lv_obj_set_size(pages_[i], CYBERDECK_UI_WIDTH, CYBERDECK_VIEW_HEIGHT);
        lv_obj_set_pos(pages_[i], 0, 0);
        lv_obj_add_flag(pages_[i], LV_OBJ_FLAG_HIDDEN);
    }
#if CYBERDECK_HUB_UI
    hub_page_ = lv_obj_create(container_);
    StylePlain(hub_page_, kColorBg);
    lv_obj_set_size(hub_page_, CYBERDECK_UI_WIDTH, CYBERDECK_VIEW_HEIGHT);
    lv_obj_set_pos(hub_page_, 0, 0);
    lv_obj_add_flag(hub_page_, LV_OBJ_FLAG_HIDDEN);
    BuildHubPage(hub_page_);
#endif
    BuildAnyaPage(pages_[kTabAnya]);
    tama_page_.Build(pages_[kTabTama]);
    tama_page_.SetScrollHook([this]() {
        UpdateTamaTimerLocked();
        RefreshUiBusyLocked();  // top-bar updates wait from the first scroll frame
    });
    tama_page_.SetSfx([](TamaPage::Sfx sfx) {
        // Only when the speaker is free: idle, starting or pairing (no server
        // needed: cyberdeck::StateAllowsSfx), no music or SD clip, DND off.
        auto& app = Application::GetInstance();
        auto& music = MusicPlayer::GetInstance();
        bool music_audible = music.state() == MusicPlayer::State::kPlaying && !music.held();
        if (!cyberdeck::StateAllowsSfx(app.GetDeviceState()) || music_audible ||
            SdVoice::GetInstance().IsPlaying() || CyberdeckSettings::GetInstance().Get().dnd) {
            return;
        }
        // Taps and hits at most every TAMA_SFX_MIN_GAP_MS (a fast row of
        // presses / shots must not queue a burst); alerts and results always.
        static int64_t last_us = 0;
        const int64_t now = esp_timer_get_time();
        const bool minor = sfx == TamaPage::Sfx::kPet || sfx == TamaPage::Sfx::kButton || sfx == TamaPage::Sfx::kHit;
        if (minor && now - last_us < static_cast<int64_t>(TAMA_SFX_MIN_GAP_MS) * 1000) {
            return;
        }
        last_us = now;
        SfxPlayer::Sound sound = SfxPlayer::kPopup;
        switch (sfx) {
            case TamaPage::Sfx::kAlert:
                sound = SfxPlayer::kExclamation;
                break;
            case TamaPage::Sfx::kHit:
            case TamaPage::Sfx::kLose:
            case TamaPage::Sfx::kFlush:  // the WC flush's rush of water
                sound = SfxPlayer::kVibration;
                break;
            case TamaPage::Sfx::kWin:
            case TamaPage::Sfx::kSparkle:  // the flush's sparkle finish
                sound = SfxPlayer::kSuccess;
                break;
            default:
                break;
        }
        // PR #48: queued for the sfx task (400 ms TTL), never the main task
        // or the codec from this LVGL callback.
        SfxPlayer::GetInstance().Post(sound);
    });
    rpg_page_.Build(pages_[kTabRpg]);
    rpg_page_.SetSfx([](RpgPage::Sfx sfx) {
        // Same gate as TAMA: speaker free (idle / starting / pairing, never a
        // voice session or the wake word's listening), no music, no SD clip,
        // DND off; the global volume applies (Application::PlaySound).
        auto& app = Application::GetInstance();
        auto& music = MusicPlayer::GetInstance();
        bool music_audible = music.state() == MusicPlayer::State::kPlaying && !music.held();
        if (!cyberdeck::StateAllowsSfx(app.GetDeviceState()) || music_audible ||
            SdVoice::GetInstance().IsPlaying() || CyberdeckSettings::GetInstance().Get().dnd) {
            return;
        }
        static int64_t last_us = 0;
        const int64_t now = esp_timer_get_time();
        const bool minor = sfx == RpgPage::Sfx::kButton || sfx == RpgPage::Sfx::kHit;
        if (minor && now - last_us < static_cast<int64_t>(TAMA_SFX_MIN_GAP_MS) * 1000) {
            return;
        }
        last_us = now;
        SfxPlayer::Sound sound = SfxPlayer::kPopup;
        switch (sfx) {
            case RpgPage::Sfx::kCrit:
            case RpgPage::Sfx::kCounter:
            case RpgPage::Sfx::kDodge:
                sound = SfxPlayer::kExclamation;
                break;
            case RpgPage::Sfx::kHurt:
            case RpgPage::Sfx::kDefeat:
                sound = SfxPlayer::kVibration;
                break;
            case RpgPage::Sfx::kLoot:
            case RpgPage::Sfx::kLevel:
            case RpgPage::Sfx::kChest:
            case RpgPage::Sfx::kPromote:
                sound = SfxPlayer::kSuccess;
                break;
            case RpgPage::Sfx::kWorld:  // a world event chime
                sound = SfxPlayer::kExclamation;
                break;
            default:
                break;
        }
        SfxPlayer::GetInstance().Post(sound);  // PR #48: sfx task, 400 ms TTL
    });
    mp3_page_.Build(pages_[kTabMp3]);
    BuildSetPage(pages_[kTabSet]);

    BuildStatusBar(screen);

    if (theme != nullptr && theme->text_font() != nullptr) {
        lv_obj_set_style_text_font(lv_layer_top(), theme->text_font()->font(), 0);
    }

    // Sleep wake-catcher: swallows the first touch after the screen dims.
    wake_catcher_ = lv_obj_create(lv_layer_top());
    StylePlain(wake_catcher_, 0x000000, LV_OPA_TRANSP);
    lv_obj_set_size(wake_catcher_, CYBERDECK_UI_WIDTH, CYBERDECK_UI_HEIGHT);
    lv_obj_add_flag(wake_catcher_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(wake_catcher_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(wake_catcher_, OnWakeCatcherPressed, LV_EVENT_ALL, this);

#if CYBERDECK_HUB_UI
    ShowTab(kTabHub);  // PR #64: boot on the CITY HUB
#else
    ShowTab(kTabAnya);
#endif
    RefreshSettingsWidgets();

    ui_timer_ = lv_timer_create([](lv_timer_t* t) {
        const int64_t t0 = esp_timer_get_time();
        static_cast<CyberdeckDisplay*>(lv_timer_get_user_data(t))->OnUiTick();
        NoteTimer(framepolicy::TimerId::kUi, t0);
    }, 100, this);
    sleep_timer_ = lv_timer_create([](lv_timer_t* t) {
        const int64_t t0 = esp_timer_get_time();
        static_cast<CyberdeckDisplay*>(lv_timer_get_user_data(t))->OnSleepCheck();
        NoteTimer(framepolicy::TimerId::kSleep, t0);
    }, 500, this);
    // MP3 page + visualizer: capped at 15 FPS, and paused unless the MP3 tab is
    // visible with the screen awake, so rendering never competes with the
    // music decoder for PSRAM bandwidth when nobody can see it.
    mp3_timer_ = lv_timer_create([](lv_timer_t* t) {
        const int64_t t0 = esp_timer_get_time();
        static_cast<CyberdeckDisplay*>(lv_timer_get_user_data(t))->OnMp3Tick();
        NoteTimer(framepolicy::TimerId::kMp3, t0);
    }, kMp3TickMs, this);
    // TAMA habitat: 8 FPS pixel animation, same pause rule as the MP3 page.
    tama_timer_ = lv_timer_create([](lv_timer_t* t) {
        const int64_t t0 = esp_timer_get_time();
        static_cast<CyberdeckDisplay*>(lv_timer_get_user_data(t))->OnTamaTick();
        NoteTimer(framepolicy::TimerId::kTama, t0);
    }, TamaPage::kTickMs, this);
    // RPG lane: 25 FPS, same pause rule.
    rpg_timer_ = lv_timer_create([](lv_timer_t* t) {
        const int64_t t0 = esp_timer_get_time();
        static_cast<CyberdeckDisplay*>(lv_timer_get_user_data(t))->OnRpgTick();
        NoteTimer(framepolicy::TimerId::kRpg, t0);
    }, RpgPage::kTickMs, this);
    rpg_page_.SetTimer(rpg_timer_);  // PR #75: a lift composes at once
    UpdateMp3TimerLocked();
}

void CyberdeckDisplay::BuildStatusBar(lv_obj_t* screen) {
    auto theme = static_cast<LvglTheme*>(current_theme_);
    const lv_font_t* icon_font =
        (theme != nullptr && theme->icon_font() != nullptr) ? theme->icon_font()->font() : nullptr;

    top_bar_ = lv_obj_create(screen);
#if CYBERDECK_HUB_UI
    // PR #65: dark slate-purple bar with a 1 px darker seam instead of the cyan
    // line, so the bar reads as part of the city scene under it.
    StylePlain(top_bar_, hub::kBarColor);
#else
    StylePlain(top_bar_, 0x0A0D1C);
#endif
    lv_obj_set_size(top_bar_, CYBERDECK_UI_WIDTH, CYBERDECK_STATUS_HEIGHT);
    lv_obj_set_pos(top_bar_, 0, 0);
    lv_obj_set_style_border_side(top_bar_, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_color(top_bar_, lv_color_hex(CYBERDECK_HUB_UI ? kColorBarSeam : kColorCyan), 0);
    lv_obj_set_style_border_width(top_bar_, 1, 0);
    lv_obj_add_flag(top_bar_, LV_OBJ_FLAG_OVERFLOW_VISIBLE);

#if !CYBERDECK_HUB_UI
    for (int i = 0; i < kTabCount; i++) {
        lv_obj_t* btn = lv_button_create(top_bar_);
        lv_obj_set_size(btn, kTabWidth, CYBERDECK_STATUS_HEIGHT - 2);
        lv_obj_set_pos(btn, 2 + i * (kTabWidth + 2), 0);
        lv_obj_set_style_radius(btn, 0, 0);
        lv_obj_set_style_shadow_width(btn, 0, 0);
        lv_obj_set_style_pad_all(btn, 0, 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_color(btn, lv_color_hex(kColorMagenta), LV_STATE_CHECKED);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, LV_STATE_CHECKED);
        lv_obj_set_style_text_color(btn, lv_color_hex(kColorCyan), 0);
        lv_obj_set_style_text_color(btn, lv_color_hex(kColorBg), LV_STATE_CHECKED);
        // 20 px tall visually; ~48 px tall and 62 px wide to the finger. The
        // status bar is created after the pages, so it wins the overlap.
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_ext_click_area(btn, (kTouchMin - (CYBERDECK_STATUS_HEIGHT - 2)) / 2 + 2);
        lv_obj_t* label = lv_label_create(btn);
        lv_label_set_text(label, kTabNames[i]);
        lv_obj_center(label);
        lv_obj_set_user_data(btn, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        lv_obj_add_event_cb(btn, OnTabClicked, LV_EVENT_CLICKED, this);
        tab_buttons_[i] = btn;
    }
#endif

    lv_obj_t* right = lv_obj_create(top_bar_);
    StylePlain(right, 0, LV_OPA_TRANSP);
    lv_obj_set_size(right, LV_SIZE_CONTENT, CYBERDECK_STATUS_HEIGHT - 1);
    lv_obj_set_flex_flow(right, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(right, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    // Same order as always (DND, Wi-Fi, BT, mute, battery, temperature, clock,
    // steps); PR #65 evens the gaps and lifts the dim labels off the bar.
    lv_obj_set_style_pad_column(right, CYBERDECK_HUB_UI ? 6 : 5, 0);
    lv_obj_set_style_pad_right(right, CYBERDECK_HUB_UI ? 6 : 4, 0);
    lv_obj_align(right, LV_ALIGN_RIGHT_MID, 0, 0);

    dnd_badge_ = MakeLabel(right, "DND", kColorBg);
    lv_obj_set_style_bg_color(dnd_badge_, lv_color_hex(kColorMagenta), 0);
    lv_obj_set_style_bg_opa(dnd_badge_, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(dnd_badge_, 3, 0);
    lv_obj_add_flag(dnd_badge_, LV_OBJ_FLAG_HIDDEN);

    network_label_ = MakeLabel(right, "", kColorCyan);
    bt_label_ = MakeLabel(right, "BT", kColorCyan);
    lv_obj_add_flag(bt_label_, LV_OBJ_FLAG_HIDDEN);
    mute_label_ = MakeLabel(right, "", kColorDim);
    battery_label_ = MakeLabel(right, "", kColorGreen);
    if (icon_font != nullptr) {
        lv_obj_set_style_text_font(network_label_, icon_font, 0);
        lv_obj_set_style_text_font(mute_label_, icon_font, 0);
        lv_obj_set_style_text_font(battery_label_, icon_font, 0);
    }
    // Board temperature replaces the battery % (the ANYA tab's card shows it).
    temp_label_ = MakeLabel(right, "--C", kColorText);
    {
        const lv_font_t* font = lv_obj_get_style_text_font(temp_label_, LV_PART_MAIN);
        lv_font_glyph_dsc_t dsc;
        degree_glyph_ = font != nullptr && lv_font_get_glyph_dsc(font, &dsc, 0x00B0, 0);
    }

    // Clock / device status share one fixed slot so the bar never reflows.
    lv_obj_t* status_slot = lv_obj_create(right);
    StylePlain(status_slot, 0, LV_OPA_TRANSP);
    lv_obj_set_size(status_slot, 104, CYBERDECK_STATUS_HEIGHT - 2);
    status_label_ = MakeLabel(status_slot, Lang::Strings::INITIALIZING, kColorYellow);
    lv_obj_set_width(status_label_, 104);
    lv_label_set_long_mode(status_label_, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(status_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(status_label_);
    notification_label_ = MakeLabel(status_slot, "", kColorMagenta);
    lv_obj_set_width(notification_label_, 104);
    lv_label_set_long_mode(notification_label_, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(notification_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(notification_label_);
    lv_obj_add_flag(notification_label_, LV_OBJ_FLAG_HIDDEN);

    // Steps: QMI8658 pedometer (AnyaBehaviorManager), daily, saved in NVS.
    steps_label_ = MakeLabel(right, "0 stp", CYBERDECK_HUB_UI ? kColorBarDim : kColorDim);
#if CYBERDECK_HUB_UI
    BuildHubBackButton();  // last child of the bar: hit-tested before the pages
#endif
}

void CyberdeckDisplay::BuildAnyaPage(lv_obj_t* page) {
    // Left 140 x 150: portrait
    portrait_panel_ = lv_obj_create(page);
    StylePlain(portrait_panel_, kColorPanel);
    lv_obj_set_size(portrait_panel_, 140, CYBERDECK_VIEW_HEIGHT);
    lv_obj_set_pos(portrait_panel_, 0, 0);
    lv_obj_add_flag(portrait_panel_, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_t* sprite = sprite_.Create(portrait_panel_);
    lv_obj_align(sprite, LV_ALIGN_TOP_MID, 0, 2);
    lv_obj_add_flag(sprite, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(sprite, OnPortraitEvent, LV_EVENT_ALL, this);

    focus_badge_ = MakeLabel(portrait_panel_, "Shh... Master is focusing", kColorBg);
    lv_obj_set_width(focus_badge_, 136);
    lv_label_set_long_mode(focus_badge_, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_bg_color(focus_badge_, lv_color_hex(kColorYellow), 0);
    lv_obj_set_style_bg_opa(focus_badge_, LV_OPA_COVER, 0);
    lv_obj_align(focus_badge_, LV_ALIGN_BOTTOM_MID, 0, -1);
    lv_obj_add_flag(focus_badge_, LV_OBJ_FLAG_HIDDEN);

    // Right 500 x 150: neon HUD
    lv_obj_t* hud = lv_obj_create(page);
    StylePlain(hud, kColorPanel);
    lv_obj_set_size(hud, 496, CYBERDECK_VIEW_HEIGHT - 4);
    lv_obj_set_pos(hud, 142, 2);
    lv_obj_set_style_border_color(hud, lv_color_hex(kColorCyan), 0);
    anya_hud_ = hud;
    lv_obj_set_style_border_width(hud, 1, 0);
    lv_obj_set_style_radius(hud, 4, 0);

    affection_label_ = MakeLabel(hud, "AFF 50", kColorMagenta);
    lv_obj_set_pos(affection_label_, 6, 2);
    affection_bar_ = lv_bar_create(hud);
    lv_obj_set_size(affection_bar_, 100, 8);
    lv_obj_set_pos(affection_bar_, 66, 8);
    lv_bar_set_range(affection_bar_, 0, 100);
    StyleBar(affection_bar_, kColorMagenta);

    // Mood: a crisp outlined badge (the old boredom bar next to it is gone).
    mood_label_ = MakeLabel(hud, "HAPPY", kColorYellow);
    lv_obj_set_width(mood_label_, 118);
    // A long name ("DISAPPOINTED") glides slowly back and forth with pauses at
    // each end (PR #32: the default circular scroll was jittery and fast).
    lv_label_set_long_mode(mood_label_, LV_LABEL_LONG_SCROLL);
    lv_obj_set_style_anim_duration(mood_label_, lv_anim_speed_clamped(MOOD_SCROLL_PX_PER_S, 1500, 20000), 0);
    lv_obj_set_style_text_align(mood_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_border_color(mood_label_, lv_color_hex(kColorYellow), 0);
    lv_obj_set_style_border_width(mood_label_, 1, 0);
    lv_obj_set_style_radius(mood_label_, 3, 0);
    lv_obj_set_style_pad_hor(mood_label_, 4, 0);
    lv_obj_set_style_bg_color(mood_label_, lv_color_hex(kColorBg), 0);
    lv_obj_set_style_bg_opa(mood_label_, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_ver(mood_label_, 0, 0);
    // Header row height from the real font: the badge (text + 1 px border top
    // and bottom) must end above the subtitle box, or long replies run under it.
    const lv_font_t* hud_font = lv_obj_get_style_text_font(mood_label_, LV_PART_MAIN);
    const int line_h = hud_font != nullptr ? lv_font_get_line_height(hud_font) : 16;
    // Height follows the text (never shorter than it: a fixed height made the
    // label scroll vertically too). badge_h is its laid-out height.
    lv_obj_set_height(mood_label_, LV_SIZE_CONTENT);
    lv_obj_set_pos(mood_label_, 176, 1);
    lv_obj_update_layout(mood_label_);
    const int badge_h = std::max<int>(line_h + 2, lv_obj_get_height(mood_label_));

    anya_status_label_ = MakeLabel(hud, "", kColorCyan);
    lv_obj_set_width(anya_status_label_, 184);
    lv_label_set_long_mode(anya_status_label_, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(anya_status_label_, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_pos(anya_status_label_, 304, 2);

    // Streaming subtitles: a wrapped label in a 482 x ~70 box that fills the
    // space down to TALK / battery (3-4 lines). Text that doesn't fit scrolls
    // up by itself (AutoScrollSubtitle) and can be dragged.
    chat_scroll_ = lv_obj_create(hud);
    lv_obj_remove_style_all(chat_scroll_);
    // Starts 4 px under the header badge, ends 3 px above TALK (y 98).
    const int chat_y = std::max(24, 1 + badge_h + 4);
    lv_obj_set_pos(chat_scroll_, 6, chat_y);
    lv_obj_set_size(chat_scroll_, 482, 95 - chat_y);
    lv_obj_set_scroll_dir(chat_scroll_, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(chat_scroll_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_remove_flag(chat_scroll_, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_remove_flag(chat_scroll_, LV_OBJ_FLAG_SCROLL_CHAIN);
    chat_message_label_ = MakeLabel(chat_scroll_, kIdleSubtitle, kColorText);
    lv_obj_set_width(chat_message_label_, 482);
    lv_label_set_long_mode(chat_message_label_, LV_LABEL_LONG_WRAP);
    lv_obj_remove_flag(chat_message_label_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(chat_message_label_, 0, 0);
    lv_obj_set_style_text_line_space(chat_message_label_, 1, 0);

    // TALK spans the bottom-left action area up to the battery card.
    lv_obj_t* talk = MakeNeonButton(hud, "TALK", 224, kTouchMin, kColorCyan);
    lv_obj_set_pos(talk, 6, 98);
    lv_obj_add_event_cb(talk, OnTalkClicked, LV_EVENT_CLICKED, this);

    lv_obj_t* chip = MakeNeonButton(hud, "", 250, kTouchMin, kColorGreen);
    lv_obj_set_pos(chip, 238, 98);
    battery_chip_label_ = lv_obj_get_child(chip, 0);
    lv_obj_add_event_cb(chip, OnBatteryChipClicked, LV_EVENT_CLICKED, this);
}

void CyberdeckDisplay::BuildSetPage(lv_obj_t* page) {
    // Row 1: brightness + volume sliders
    brightness_label_ = MakeLabel(page, "BRIGHT", kColorCyan);
    lv_obj_set_pos(brightness_label_, 8, 8);
    brightness_slider_ = lv_slider_create(page);
    lv_obj_set_size(brightness_slider_, 190, 10);
    lv_obj_set_pos(brightness_slider_, 104, 14);
    lv_slider_set_range(brightness_slider_, 10, 100);
    StyleSlider(brightness_slider_, kColorCyan);
    lv_obj_add_event_cb(brightness_slider_, OnBrightnessEvent, LV_EVENT_ALL, this);

    volume_label_ = MakeLabel(page, "VOL", kColorMagenta);
    lv_obj_set_pos(volume_label_, 326, 8);
    volume_slider_ = lv_slider_create(page);
    lv_obj_set_size(volume_slider_, 190, 10);
    lv_obj_set_pos(volume_slider_, 422, 14);
    lv_slider_set_range(volume_slider_, 0, 100);
    StyleSlider(volume_slider_, kColorMagenta);
    lv_obj_add_event_cb(volume_slider_, OnVolumeEvent, LV_EVENT_ALL, this);

    // Row 2: screen timeout + battery readout
    lv_obj_t* sleep_label = MakeLabel(page, "SLEEP", kColorYellow);
    lv_obj_set_pos(sleep_label, 8, 54);
    for (int i = 0; i < 4; i++) {
        lv_obj_t* btn = MakeNeonButton(page, kTimeoutNames[i], 66, 40, kColorYellow);
        lv_obj_set_pos(btn, 70 + i * 72, 44);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CHECKABLE);
        lv_obj_set_user_data(btn, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        lv_obj_add_event_cb(btn, OnTimeoutClicked, LV_EVENT_CLICKED, this);
        timeout_buttons_[i] = btn;
    }
    set_battery_label_ = MakeLabel(page, "", kColorGreen);
    lv_obj_set_pos(set_battery_label_, 370, 54);

    // Row 3: radios, work mode and the wake word while locked. Each switch sits
    // right after its label (measured), so the four fit across 640 px.
    struct SwitchDef {
        const char* label;
        lv_obj_t** target;
    } defs[] = {
        {"WI-FI", &wifi_switch_},
        {"BLE", &bt_switch_},
        {"WORK/DND", &dnd_switch_},
        {"LOCK VOICE WAKE", &lock_voice_switch_},
    };
    int x = 8;
    for (auto& d : defs) {
        lv_obj_t* l = MakeLabel(page, d.label, kColorText);
        lv_obj_set_pos(l, x, 106);
        lv_obj_update_layout(l);
        x += lv_obj_get_width(l) + 6;
        lv_obj_t* sw = lv_switch_create(page);
        StyleSwitch(sw);
        lv_obj_set_pos(sw, x, 100);
        lv_obj_add_event_cb(sw, OnSwitchChanged, LV_EVENT_VALUE_CHANGED, this);
        *d.target = sw;
        x += 64 + 10;
    }
}

void CyberdeckDisplay::RefreshSettingsWidgets() {
    if (brightness_slider_ == nullptr || volume_slider_ == nullptr || brightness_label_ == nullptr ||
        volume_label_ == nullptr || wifi_switch_ == nullptr || bt_switch_ == nullptr ||
        dnd_switch_ == nullptr || lock_voice_switch_ == nullptr || dnd_badge_ == nullptr ||
        focus_badge_ == nullptr ||
        bt_label_ == nullptr) {
        return;
    }
    auto cfg = CyberdeckSettings::GetInstance().Get();
    char buf[24];
    lv_slider_set_value(brightness_slider_, cfg.brightness, LV_ANIM_OFF);
    snprintf(buf, sizeof(buf), "BRIGHT %ld%%", static_cast<long>(cfg.brightness));
    lv_label_set_text(brightness_label_, buf);
    // The codec owns the live volume (MCP tools may change it too).
    auto codec = Board::GetInstance().GetAudioCodec();
    int volume = codec != nullptr ? codec->output_volume() : static_cast<int>(cfg.volume);
    lv_slider_set_value(volume_slider_, volume, LV_ANIM_OFF);
    snprintf(buf, sizeof(buf), "VOL %d%%", volume);
    lv_label_set_text(volume_label_, buf);
    for (int i = 0; i < 4; i++) {
        if (timeout_buttons_[i] == nullptr) {
            continue;
        }
        if (CyberdeckSettings::kTimeoutChoices[i] == cfg.screen_timeout_s) {
            lv_obj_add_state(timeout_buttons_[i], LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(timeout_buttons_[i], LV_STATE_CHECKED);
        }
    }
    auto set_switch = [](lv_obj_t* sw, bool on) {
        if (on) {
            lv_obj_add_state(sw, LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(sw, LV_STATE_CHECKED);
        }
    };
    set_switch(wifi_switch_, cfg.wifi_enabled);
    set_switch(bt_switch_, cfg.bt_enabled);
    set_switch(dnd_switch_, cfg.dnd);
    set_switch(lock_voice_switch_, cfg.lock_voice_wake);
    if (cfg.dnd) {
        lv_obj_remove_flag(dnd_badge_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(focus_badge_, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(dnd_badge_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(focus_badge_, LV_OBJ_FLAG_HIDDEN);
    }
    if (cfg.bt_enabled) {
        lv_obj_remove_flag(bt_label_, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(bt_label_, LV_OBJ_FLAG_HIDDEN);
    }
}

void CyberdeckDisplay::ShowTab(Tab tab) {
    DisplayLockGuard lock(this);
    if (tab > kTabHub || pages_[0] == nullptr || (tab == kTabHub && hub_page_ == nullptr)) {
        return;
    }
    const bool changed = active_tab_ != tab;
    active_tab_ = tab;
    if (tab == kTabAnya) {
        ui_ticks_ = (ui_ticks_ / 10) * 10 + 9;  // PR #48: fresh portrait + HUD on the next tick
    }
    for (int i = 0; i < kTabCount; i++) {
        if (pages_[i] == nullptr) {
            continue;
        }
        if (i == tab) {
            lv_obj_remove_flag(pages_[i], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(pages_[i], LV_OBJ_FLAG_HIDDEN);
        }
        if (tab_buttons_[i] != nullptr) {
            if (i == tab) {
                lv_obj_add_state(tab_buttons_[i], LV_STATE_CHECKED);
            } else {
                lv_obj_remove_state(tab_buttons_[i], LV_STATE_CHECKED);
            }
        }
    }
    if (hub_page_ != nullptr) {
        // PR #64: the hub or one view, cut in one frame (no slide / fade:
        // each animation frame would be a full 640 x 172 render + flush).
        const bool hub = tab == kTabHub;
        if (hub) {
            lv_obj_remove_flag(hub_page_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(hub_page_, LV_OBJ_FLAG_HIDDEN);
        }
        if (hub_title_ != nullptr) {
            if (hub) {
                lv_obj_remove_flag(hub_title_, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(hub_title_, LV_OBJ_FLAG_HIDDEN);
            }
        }
        if (hub_back_ != nullptr) {
            if (hub) {
                lv_obj_add_flag(hub_back_, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_remove_flag(hub_back_, LV_OBJ_FLAG_HIDDEN);
                lv_label_set_text(hub_view_title_, TabName(tab));
            }
        }
        hub_back_h_ = -1;  // re-size the back hitbox for this view
        UpdateHubBackLocked(false);
    }
    UpdateMp3TimerLocked();
    if (changed) {
        LogUiDiag("tab");
    }
}

// PR #48: one line per tab switch (and every 30 s awake) with what decides UI
// lag and SFX: render rate, UI tick lateness, internal SRAM, device state, the
// codec, the SFX queue, input pacing. Formatted here (cheap), printed on the
// main task (console writes on the LVGL task held up frames, PR #47).
// Audit fix: on the RPG tab, how the SD art went: loaded, missing under every
// name, rejected (header / size cap), the map and the index.txt renames. Each
// failure also has its own "UI diag: RPG asset|map ..." line from RpgCache.
static std::string __attribute__((noinline)) RpgArtDiag(RpgPage& page) {
    const RpgCache& rc = RpgCache::GetInstance();
    char buf[448];
    int n = snprintf(buf, sizeof(buf), ", rpg art %d ok %d missing %d bad, map %s, index %d", rc.loaded(),
                     rc.missing(), rc.rejected(), rc.map_text(), rc.aliases());
    // PR #72: stage times of the page tick + recovered lost releases.
    if (n > 0 && static_cast<size_t>(n) < sizeof(buf)) n += page.profile().Format(buf + n, sizeof(buf) - n);
    if (n > 0 && static_cast<size_t>(n) < sizeof(buf)) n += snprintf(buf + n, sizeof(buf) - n, ", lost releases %d fresh %d", page.stuck_releases(), page.fresh_releases());
    // PR #73: movement counters since the last line (screen-against must stay
    // 0: the hero never slides against the held key; vx-against = knockback).
    const rpg::MoveStats m = page.TakeMoveStats();
    if (n > 0 && static_cast<size_t>(n) < sizeof(buf)) {
        n += snprintf(buf + n, sizeof(buf) - n, ", move L %u R %u turns %u against vx %u screen %u, carried jumps %u",
                      unsigned(m.left_steps), unsigned(m.right_steps), unsigned(m.turns), unsigned(m.vx_against),
                      unsigned(m.screen_against), unsigned(m.carried_jumps));
    }
    // PR #74: steps moving with no direction held, by source (other must
    // stay 0), and knock-back steps (no longer counted as screen-against).
    if (n > 0 && static_cast<size_t>(n) < sizeof(buf)) {
        snprintf(buf + n, sizeof(buf) - n, ", no-dir vx carry %u knock %u evade %u tap %u other %u, knock %u",
                 unsigned(m.idle_carry), unsigned(m.idle_knock), unsigned(m.idle_evade), unsigned(m.idle_tap),
                 unsigned(m.idle_other), unsigned(m.knock_steps));
    }
    return std::string(buf);
}

void CyberdeckDisplay::LogUiDiag(const char* reason) {
    const int64_t now = esp_timer_get_time();
    const uint32_t frames = g_frames_flushed.load(std::memory_order_relaxed);
    audioguard::UiDiag d;
    d.reason = reason;
    d.tab = TabName(active_tab_);
    if (diag_window_us_ > 0) {
        d.fps_x10 = audioguard::FpsX10(frames - diag_frames_, static_cast<uint32_t>((now - diag_window_us_) / 1000));
    }
    diag_window_us_ = now;
    diag_frames_ = frames;
    d.max_tick_gap_ms = tick_gap_.TakeMax();
    d.free_sram = static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    d.min_sram = static_cast<uint32_t>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    d.free_psram = static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    d.largest_psram = static_cast<uint32_t>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));  // PR C
    auto& app = Application::GetInstance();
    d.device_state = DeviceStateMachine::GetStateName(app.GetDeviceState());
    auto* codec = static_cast<CyberdeckAudioCodec*>(Board::GetInstance().GetAudioCodec());
    if (codec != nullptr) {
        d.i2s_in_open = codec->input_enabled();
        d.i2s_out_open = codec->output_enabled();
        d.input_throttled = codec->input_throttled();
        d.input_errors = codec->input_errors();
    }
    auto& sfx = SfxPlayer::GetInstance();
    d.sfx_queued = sfx.queued();
    d.sfx_played = sfx.played();
    d.sfx_dropped = sfx.dropped();
    d.sfx_expired = sfx.expired();  // PR #58: why sounds were dropped + the worst delay
    d.sfx_full = sfx.full();
    d.sfx_blocked = sfx.blocked();
    d.sfx_worst_delay_ms = sfx.TakeWorstDelayMs();
    d.habitat_skipped = tama_page_.habitat_skipped();
    d.afe_behind = app.GetAudioService().AfeBehindSeconds();  // PR #53
    char line[448];
    audioguard::FormatUiDiag(line, sizeof(line), d);
    std::string text(line);
    // PR #49: where the frame time goes (LVGL render / panel flush / flush
    // wait / touch read interval / slowest timer callback) + the wake word.
    const uint32_t flushes = g_flush_count.exchange(0, std::memory_order_relaxed);
    g_frame_win.flush.count = flushes;
    g_frame_win.flush.sum_us = g_flush_sum_us.exchange(0, std::memory_order_relaxed);
    g_frame_win.flush.max_us = g_flush_max_us.exchange(0, std::memory_order_relaxed);
    char frame[192];
    framepolicy::FormatFrameWindow(frame, sizeof(frame), g_frame_win);
    g_frame_win.Clear();
    char why[32];
    char tail[320];
    // PR #54: the idle habitat / lane redraw at ~2 fps right now. PR #55:
    // "off (<reason>)" on TAMA / RPG (fight, parked, menu, touch, anim),
    // "n/a" on the other tabs.
    char redraw[24];
    if (active_tab_ == kTabTama || active_tab_ == kTabRpg) {
        const framepolicy::IdleBlock b = active_tab_ == kTabTama ? tama_idle_block_ : rpg_page_.idle_block();
        if (b == framepolicy::IdleBlock::kNone) {
            snprintf(redraw, sizeof(redraw), "on");
        } else {
            snprintf(redraw, sizeof(redraw), "off (%s)", framepolicy::IdleBlockText(b));
        }
    } else {
        snprintf(redraw, sizeof(redraw), "n/a");
    }
    snprintf(tail, sizeof(tail), "UI frame (%s): %s, wake word %s, redraw idle %s", reason, frame,
             framepolicy::ParkText(CyberdeckPower::GetInstance().park_reasons(), why, sizeof(why)), redraw);
    std::string frame_text(tail);
    if (active_tab_ == kTabRpg) frame_text += RpgArtDiag(rpg_page_);  // audit fix; PR #72 stage times
    app.Schedule([text, frame_text]() {
        ESP_LOGI(TAG, "%s", text.c_str());
        char tasks[360];
        CyberdeckPower::GetInstance().AwakeTaskLine(tasks, sizeof(tasks), 3, 5);  // main task; PR #58: + top 5 core 0
        ESP_LOGI(TAG, "%s | %s", frame_text.c_str(), tasks);
    });
}

// PR #49: one line for a stalled UI tick, with what the LVGL task did since
// the previous tick (own frame: OnUiTick stays small).
__attribute__((noinline)) void CyberdeckDisplay::LogUiSpike(uint32_t gap) {
    auto& app = Application::GetInstance();
    g_tick_win.flush.max_us = g_flush_tick_max_us.load(std::memory_order_relaxed);
    g_tick_win.flush.count = g_tick_win.flush.max_us > 0 ? 1 : 0;
    g_tick_win.flush.sum_us = g_tick_win.flush.max_us;
    char frame[192];
    framepolicy::FormatFrameWindow(frame, sizeof(frame), g_tick_win);
    char head[96];
    char why[32];
    snprintf(head, sizeof(head), "UI spike: tick gap %lu ms (%s, wake word %s)",
             static_cast<unsigned long>(gap), TabName(active_tab_),
             framepolicy::ParkText(CyberdeckPower::GetInstance().park_reasons(), why, sizeof(why)));
    std::string text = std::string(head) + ": " + frame;
    app.Schedule([text]() {
        char tasks[200];
        CyberdeckPower::GetInstance().AwakeTaskLine(tasks, sizeof(tasks), 3);
        ESP_LOGW(TAG, "%s | %s", text.c_str(), tasks);
    });
}

// PR #76: one line for a single render >= 50 ms (at most one per 2 s): what
// was dirty for that frame, RPG effects, the fight flag and the flash / SD
// writes around it (save_mirror.h NoteFlashWrite / writing).
__attribute__((noinline)) void CyberdeckDisplay::LogRenderSpike() {
    auto& mirror = SaveMirror::GetInstance();
    const RenderSpike& r = g_render_spike;
    char nvs[80];
    framepolicy::DescribeWrite(nvs, sizeof(nvs), mirror.flash_tag(), mirror.flash_start_us(), mirror.flash_end_us(),
                               r.start_us, r.end_us, false);
    char sd[80];
    framepolicy::DescribeWrite(sd, sizeof(sd), "mirror", mirror.sd_start_us(), mirror.sd_end_us(), r.start_us,
                               r.end_us, mirror.writing());
    // D.2: how long the rebuild itself took (widgets + layout + canvas, in the
    // page tick before this render) and taps that skipped it.
    const bool built = active_tab_ == kTabRpg && rpg_page_.TakeDrawerBuilt();
    char build[48] = "";
    if (active_tab_ == kTabRpg) {
        const int skips = rpg_page_.TakeDrawerSkips();
        if (built) {
            snprintf(build, sizeof(build), " (build %d ms, %d skipped)", rpg_page_.drawer_build_ms(), skips);
        } else if (skips > 0) {
            snprintf(build, sizeof(build), " (%d skipped)", skips);
        }
    }
    char line[384];
    snprintf(line, sizeof(line),
             "UI render spike: %lu ms (%s), dirty %d %s union %ldx%ld, rpg fx %d particles %d, drawer %s%s, "
             "fight %s, nvs %s, sd %s",
             static_cast<unsigned long>(r.us / 1000), TabName(active_tab_), r.dirty.count,
             r.dirty.full ? "request(s) (FULL mode: whole screen)" : "area(s)", static_cast<long>(r.dirty.w()),
             static_cast<long>(r.dirty.h()),
             active_tab_ == kTabRpg ? rpg_page_.fx_live() : 0, active_tab_ == kTabRpg ? rpg_page_.particles_live() : 0,
             active_tab_ != kTabRpg ? "-" : built ? "rebuilt" : rpg_page_.drawer_open() ? "idle" : "closed", build,
             mirror.combat() ? "yes" : "no", nvs, sd);
    std::string text(line);
    Application::GetInstance().Schedule([text]() { ESP_LOGW(TAG, "%s", text.c_str()); });
}

// A fresh diag window (lock / wake): the locked time is neither a tick gap
// nor a low frame rate (PR #48 printed "tick gap 19810 ms" after a lock).
void CyberdeckDisplay::ResetUiDiagWindow() {
    tick_gap_.Reset();
    tick_gap_.TakeMax();
    g_tick_win.Clear();
    g_frame_win.Clear();
    g_last_touch_us = 0;
    diag_window_us_ = esp_timer_get_time();
    diag_frames_ = g_frames_flushed.load(std::memory_order_relaxed);
}

void CyberdeckDisplay::UpdateGameRealtime() {
    const bool on = !asleep_ && framepolicy::GameRealtime(active_tab_ == kTabTama, tama_page_.fight_on_screen(),
                                                          active_tab_ == kTabRpg, rpg_page_.in_combat());
    CyberdeckPower::GetInstance().SetGameRealtime(on);
    SaveMirror::GetInstance().SetCombat(on);  // PR #76: routine flash / SD writes wait
    UpdateHubBackLocked(on);  // PR #64: a live fight keeps the back hitbox in the bar
    // PR #59: taps on a game tab (or one of its sounds) rest the wake word so
    // the sound plays and the frames send without core 0 at 100 %.
    const bool game_tab = !asleep_ && (active_tab_ == kTabTama || active_tab_ == kTabRpg);
    CyberdeckPower::GetInstance().SetTapping(framepolicy::TapInteraction(
        game_tab, game_tab ? lv_display_get_inactive_time(display_) : UINT32_MAX,
        SfxPlayer::GetInstance().active(esp_timer_get_time())));
}

// A finger is on the screen, or something is scrolling (drag or throw).
bool CyberdeckDisplay::RefreshUiBusyLocked() {
    bool busy = tama_page_.scrolling();
    for (lv_indev_t* i = lv_indev_get_next(nullptr); i != nullptr && !busy; i = lv_indev_get_next(i)) {
        if (lv_indev_get_type(i) != LV_INDEV_TYPE_POINTER) {
            continue;
        }
        busy = lv_indev_get_state(i) == LV_INDEV_STATE_PRESSED || lv_indev_get_scroll_obj(i) != nullptr;
    }
    ui_busy_.store(busy);
    return busy;
}

void CyberdeckDisplay::UpdateTamaTimerLocked() {
    if (tama_timer_ == nullptr) {
        return;
    }
    // Also paused while a TAMA sub-menu list scrolls: the frames go to the list.
    bool run = !asleep_ && active_tab_ == kTabTama && !tama_page_.scrolling();
    if (run == tama_timer_running_) {
        return;
    }
    tama_timer_running_ = run;
    if (run) {
        lv_timer_resume(tama_timer_);
        lv_timer_ready(tama_timer_);
    } else {
        lv_timer_pause(tama_timer_);
    }
}

void CyberdeckDisplay::UpdateRpgTimerLocked() {
    if (rpg_timer_ == nullptr) {
        return;
    }
    bool run = !asleep_ && active_tab_ == kTabRpg;
    if (run == rpg_timer_running_) {
        return;
    }
    rpg_timer_running_ = run;
    if (run) {
        rpg_page_.OnShown();
        lv_timer_resume(rpg_timer_);
        lv_timer_ready(rpg_timer_);
    } else {
        lv_timer_pause(rpg_timer_);
    }
}

void CyberdeckDisplay::UpdateMp3TimerLocked() {
    UpdateTamaTimerLocked();
    UpdateRpgTimerLocked();
    if (mp3_timer_ == nullptr) {
        return;
    }
    last_mp3_tick_us_ = 0;
    if (!asleep_ && active_tab_ == kTabMp3) {
        lv_timer_resume(mp3_timer_);
        lv_timer_ready(mp3_timer_);  // first frame right away
    } else {
        lv_timer_pause(mp3_timer_);
    }
}

// ============================================================== status bar

void CyberdeckDisplay::UpdateBatteryWidgets() {
    if (battery_ == nullptr) {
        return;
    }
    auto r = battery_->Get();
    char buf[48];
    if (r.percent < 0) {
        return;
    }
    // Top bar: icon only (the icon font draws the level / bolt glyph); red
    // when low, yellow while charging. The % is on the ANYA card and SET tab.
    bool low = r.percent < BATTERY_LOW_PERCENT && !r.charging;
    uint32_t color = low ? kColorRed : (r.charging ? kColorYellow : kColorGreen);
    if (battery_label_ != nullptr) {
        lv_obj_set_style_text_color(battery_label_, lv_color_hex(color), 0);
    }
    last_low_battery_ = low;

    if (battery_chip_label_ != nullptr) {
        if (battery_chip_detailed_) {
            snprintf(buf, sizeof(buf), "%d.%02d V  %d%%%s", r.millivolts / 1000,
                     (r.millivolts % 1000) / 10, r.percent, r.charging ? "  CHG" : "");
        } else {
            snprintf(buf, sizeof(buf), "BATTERY %d%%%s", r.percent, r.charging ? " CHG" : "");
        }
        lv_label_set_text(battery_chip_label_, buf);
    }
    if (set_battery_label_ != nullptr) {
        snprintf(buf, sizeof(buf), "Li-Po %d.%02d V / %d%%%s", r.millivolts / 1000,
                 (r.millivolts % 1000) / 10, r.percent, r.charging ? " CHG" : "");
        lv_label_set_text(set_battery_label_, buf);
    }
}

void CyberdeckDisplay::UpdateTempAndSteps() {
    auto& behavior = AnyaBehaviorManager::GetInstance();
    char buf[24];
    int32_t temp = behavior.temperature_deci_c();
    if (temp_label_ != nullptr && temp != shown_temp_) {
        shown_temp_ = temp;
        if (temp == AnyaBehaviorManager::kNoTemp) {
            lv_label_set_text(temp_label_, degree_glyph_ ? "--\u00B0C" : "--C");
            lv_obj_set_style_text_color(temp_label_, lv_color_hex(kColorDim), 0);
        } else {
            int whole = (temp >= 0 ? temp + 5 : temp - 5) / 10;  // round to 1 degree
            snprintf(buf, sizeof(buf), degree_glyph_ ? "%d\u00B0C" : "%dC", static_cast<int>(whole));
            lv_label_set_text(temp_label_, buf);
            // Amber above 55 C, red above 65 C.
            uint32_t color = temp > 650 ? kColorRed : (temp > 550 ? kColorAmber : kColorText);
            lv_obj_set_style_text_color(temp_label_, lv_color_hex(color), 0);
        }
    }
    int steps = behavior.daily_steps();
    if (steps_label_ != nullptr && steps != shown_steps_) {
        shown_steps_ = steps;
        snprintf(buf, sizeof(buf), "%d stp", steps);
        lv_label_set_text(steps_label_, buf);
        lv_obj_set_style_text_color(steps_label_, lv_color_hex(steps > 0 ? kColorText : kColorDim), 0);
    }
}

// Called by Application (main task) about once a second. While a finger is down
// or a list scrolls, the clock / battery refresh waits: OnUiTick() replays it on
// the main task as soon as the interaction ends, so no frame of a drag is spent
// on the top bar.
void CyberdeckDisplay::UpdateStatusBar(bool update_all) {
    // Deferred while touching / scrolling, and while locked (nothing is drawn):
    // the first UI tick after that catches up.
    if (ui_busy_.load() || asleep_.load()) {
        if (update_all) {
            status_deferred_all_.store(true);
        }
        status_deferred_.store(true);
        return;
    }
    LvglDisplay::UpdateStatusBar(update_all);
    DisplayLockGuard lock(this);
    UpdateBatteryWidgets();
}

// ============================================================== Display overrides

bool CyberdeckDisplay::SetEmotion(const char* emotion) {
    // XiaoZhi emotions drive Anya's mood/face (angry, sad/crying, confused/
    // thinking/curious, surprised, happy, ...); "neutral" keeps the current one.
    AnyaBehaviorManager::GetInstance().OnEmotion(emotion);
    return true;
}

void CyberdeckDisplay::SetChatMessage(const char* role, const char* content) {
    DisplayLockGuard lock(this);
    if (chat_message_label_ == nullptr || content == nullptr) {
        return;
    }
    bool is_system = role != nullptr && strcmp(role, "system") == 0;
    if (content[0] == '\0') {
        // Application::DismissAlert() clears an alert with an empty system line.
        // Other empty lines keep the last subtitle on screen.
        if (is_system && system_message_shown_) {
            SetSubtitle(kIdleSubtitle, kColorText);
            system_message_shown_ = false;
        }
        return;
    }
    if (role != nullptr && strcmp(role, "user") == 0) {
        std::string text = std::string("> ") + content;
        SetSubtitle(text.c_str(), kColorCyan);
        system_message_shown_ = false;
    } else if (is_system) {
        SetSubtitle(content, kColorYellow);
        system_message_shown_ = true;
    } else {
        SetSubtitle(content, kColorText);
        system_message_shown_ = false;
        if (role != nullptr && strcmp(role, "assistant") == 0) {
            // Lip-sync fallback window, in case the state flips before audio ends.
            int64_t ms = std::min<int64_t>(8000, 400 + 70 * static_cast<int64_t>(strlen(content)));
            speech_until_us_ = esp_timer_get_time() + ms * 1000;
        }
    }
}

// One subtitle at a time: replaces the text and colour in place, resets the
// scroll, and redraws the whole subtitle box so no earlier line can show through.
void CyberdeckDisplay::SetSubtitle(const char* text, uint32_t color) {
    if (chat_message_label_ == nullptr) {
        return;
    }
    lv_label_set_text(chat_message_label_, text);
    lv_obj_set_style_text_color(chat_message_label_, lv_color_hex(color), 0);
    AutoScrollSubtitle();
}

namespace {
void SubtitleScrollCb(void* var, int32_t y) {
    lv_obj_scroll_to_y(static_cast<lv_obj_t*>(var), y, LV_ANIM_OFF);
}
}  // namespace

// Long replies: show the first lines, then glide to the end (about 12 px/s,
// SUBTITLE_SCROLL_MS_PER_PX; PR #32 halved the old 25 px/s, which read as
// jittery steps) so the newest words stay readable without touching the screen.
void CyberdeckDisplay::AutoScrollSubtitle() {
    lv_obj_t* box = chat_scroll_;
    if (box == nullptr) {
        return;
    }
    lv_anim_delete(box, SubtitleScrollCb);
    lv_obj_update_layout(box);
    lv_obj_scroll_to_y(box, 0, LV_ANIM_OFF);
    int32_t overflow = lv_obj_get_height(chat_message_label_) - lv_obj_get_content_height(box);
    if (overflow > 0) {
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, box);
        lv_anim_set_exec_cb(&a, SubtitleScrollCb);
        lv_anim_set_values(&a, 0, overflow);
        lv_anim_set_delay(&a, SUBTITLE_SCROLL_DELAY_MS);
        lv_anim_set_duration(&a, static_cast<uint32_t>(std::min<int32_t>(overflow * SUBTITLE_SCROLL_MS_PER_PX,
                                                                         SUBTITLE_SCROLL_MAX_MS)));
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_start(&a);
    }
    lv_obj_invalidate(box);
}

void CyberdeckDisplay::ShowNotification(const char* notification, int duration_ms) {
    // The base class swaps the top-bar status and notification labels; make sure
    // neither is left drawn under the other in the shared status slot.
    LcdDisplay::ShowNotification(notification,
                                 cyberdeck::NotificationMs(notification, Lang::Strings::CONNECTED_TO, duration_ms));
    DisplayLockGuard lock(this);
    if (status_label_ != nullptr && notification_label_ != nullptr) {
        lv_obj_add_flag(status_label_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(notification_label_);
        lv_obj_invalidate(lv_obj_get_parent(notification_label_));
    }
}

void CyberdeckDisplay::SetStatus(const char* status) {
    // PR #51: an idle status update (the clock / standby text) must not cut an
    // active notification. The first clock refresh after a wake (the minute
    // changed while locked) hid the wake banner within ~100 ms. The new text
    // waits under the banner; the notification timer shows it when the banner
    // ends. Any other state (connecting, listening, speaking, ...) still
    // replaces the banner at once, as before.
    const bool banner = notification_timer_ != nullptr && esp_timer_is_active(notification_timer_) &&
                        Application::GetInstance().GetDeviceState() == kDeviceStateIdle;
    LcdDisplay::SetStatus(status);
    DisplayLockGuard lock(this);
    if (status_label_ != nullptr && notification_label_ != nullptr) {
        if (banner) {
            lv_obj_add_flag(status_label_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(notification_label_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(notification_label_);
        } else {
            lv_obj_add_flag(notification_label_, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_invalidate(lv_obj_get_parent(status_label_));
    }
}

void CyberdeckDisplay::RemoveChatMessage(const char* role, const char* content) {
    (void)role;
    DisplayLockGuard lock(this);
    if (chat_message_label_ != nullptr && content != nullptr &&
        strcmp(lv_label_get_text(chat_message_label_), content) == 0) {
        lv_label_set_text(chat_message_label_, "");
        AutoScrollSubtitle();
    }
}

void CyberdeckDisplay::ClearChatMessages() {
    DisplayLockGuard lock(this);
    if (chat_message_label_ != nullptr) {
        lv_label_set_text(chat_message_label_, "");
        AutoScrollSubtitle();
    }
}

void CyberdeckDisplay::SetTheme(Theme* theme) {
    // The Cyberdeck palette is fixed; the theme only supplies fonts.
    Display::SetTheme(theme);
    ApplyThemeFonts();
}

// LVGL styles hold raw lv_font_t pointers. When the assets partition installs
// a new text font, LvglDisplay::SetTextFont() calls SetTheme() and then frees
// the previous font object, so every style that named the old font must be
// re-pointed here. Missing this left the screen drawing with a freed font and
// crashed in lv_draw_label (PC 0x00000000) on the first redraw after assets
// loaded, e.g. the Wi-Fi setup prompt.
void CyberdeckDisplay::ApplyThemeFonts() {
    auto theme = static_cast<LvglTheme*>(current_theme_);
    if (theme == nullptr || display_ == nullptr || !setup_ui_called_) {
        return;
    }
    DisplayLockGuard lock(this);
    auto text = theme->text_font();
    auto icon = theme->icon_font();
    const lv_font_t* text_font = text != nullptr ? text->font() : nullptr;
    const lv_font_t* icon_font = icon != nullptr ? icon->font() : nullptr;
    lv_obj_t* screen = lv_screen_active();
    if (screen != nullptr && text_font != nullptr) {
        lv_obj_set_style_text_font(screen, text_font, 0);
    }
    lv_obj_t* top = lv_layer_top();
    if (top != nullptr && text_font != nullptr) {
        lv_obj_set_style_text_font(top, text_font, 0);
    }
    if (icon_font != nullptr) {
        for (lv_obj_t* label : {network_label_, mute_label_, battery_label_}) {
            if (label != nullptr) {
                lv_obj_set_style_text_font(label, icon_font, 0);
            }
        }
    }
}

void CyberdeckDisplay::SetHideSubtitle(bool hide) { hide_subtitle_ = hide; }

void CyberdeckDisplay::SetPreviewImage(std::unique_ptr<LvglImage> image) { (void)image; }

void CyberdeckDisplay::SetPowerSaveMode(bool on) { (void)on; }

// ============================================================== helpers (thread-safe)

void CyberdeckDisplay::SetUserBrightness(int percent) {
    CyberdeckSettings::GetInstance().SetBrightness(percent);  // clamps 10..100, NVS
    DisplayLockGuard lock(this);
    if (backlight_ != nullptr && !asleep_) {
        g_wake_level = -1;  // the new level wins over a wake still waiting for its frame
        backlight_->SetLevel(static_cast<uint8_t>(CyberdeckSettings::GetInstance().Get().brightness));
    }
    if (setup_ui_called_) {
        RefreshSettingsWidgets();
    }
}

void CyberdeckDisplay::ShowReaction(const char* text) {
    DisplayLockGuard lock(this);  // also called from the behavior task (dizzy)
    snprintf(reaction_text_, sizeof(reaction_text_), "%s", text != nullptr ? text : "");
    reaction_until_us_ = esp_timer_get_time() + 3 * 1000000LL;
    ui_ticks_ = (ui_ticks_ / 10) * 10 + 9;  // refresh the HUD on the next tick
}

void CyberdeckDisplay::ShowAnyaLine(const char* text) {
    SetChatMessage("assistant", text);
}

void CyberdeckDisplay::StartBootBacklight() {
    {
        DisplayLockGuard lock(this);
        asleep_ = false;  // explicit: boot is always unlocked
        ESP_LOGI(TAG, "Display boot: unlocked, LVGL + flush task running");
        if (display_ != nullptr) {
            lv_display_trigger_activity(display_);  // the auto-timeout starts now
        }
    }
    int level = static_cast<int>(
        std::clamp<int32_t>(CyberdeckSettings::GetInstance().Get().brightness, 10, 100));
    g_boot_level = level;
    // Fallback independent of LVGL: light the panel even if no frame comes.
    esp_timer_create_args_t args = {};
    args.callback = [](void*) { ApplyBootBacklight("fallback timer, no frame yet"); };
    args.dispatch_method = ESP_TIMER_TASK;
    args.name = "boot_bl";
    if (g_boot_backlight_timer == nullptr &&
        esp_timer_create(&args, &g_boot_backlight_timer) != ESP_OK) {
        g_boot_backlight_timer = nullptr;
    }
    if (g_boot_backlight_timer == nullptr ||
        esp_timer_start_once(g_boot_backlight_timer, LCD_BOOT_BACKLIGHT_MS * 1000ULL) != ESP_OK) {
        ApplyBootBacklight("no fallback timer");  // never leave it dark
    }
}

void CyberdeckDisplay::WakeScreen(const char* source) {
    bool woke = false;
    {
        DisplayLockGuard lock(this);
        if (display_ == nullptr) {
            return;
        }
        lv_display_trigger_activity(display_);
        if (asleep_) {
            ExitSleepLocked(source);
            if (wake_catcher_ != nullptr) {
                lv_obj_add_flag(wake_catcher_, LV_OBJ_FLAG_HIDDEN);
            }
            woke = true;
        }
    }
    // Called from another task (PWR timer, behavior task): the LVGL task may
    // be asleep for up to esp_lvgl_port's task_max_sleep_ms (500 ms) when no
    // LVGL timer is due (deep standby pauses the touch read). Wake it now so
    // the fresh frame renders at once (PR #46 log: "Wake: no frame yet" 430 ms
    // after a PWR wake from deep standby, then the stale panel image lit up).
    if (woke) {
        lvgl_port_task_wake(LVGL_PORT_EVENT_USER, nullptr);
    }
}

void CyberdeckDisplay::NudgeScreen() {
    DisplayLockGuard lock(this);
    if (display_ != nullptr && !asleep_) {
        lv_display_trigger_activity(display_);  // restart the auto-timeout only
    }
}

void CyberdeckDisplay::LockScreen() {
    DisplayLockGuard lock(this);
    if (display_ == nullptr || asleep_) {
        return;
    }
    EnterSleep("pwr");
}

void CyberdeckDisplay::ShowHearts() {
    DisplayLockGuard lock(this);
    if (portrait_panel_ == nullptr) {
        return;
    }
    for (int i = 0; i < 5; i++) {
        lv_obj_t* heart = lv_image_create(portrait_panel_);
        lv_image_set_src(heart, &g_heart_dsc);
        lv_image_set_scale(heart, 512);  // 2x
        int x = 20 + static_cast<int>(esp_random() % 100);
        lv_obj_set_pos(heart, x, 100);

        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, heart);
        lv_anim_set_values(&a, 100, 10);
        lv_anim_set_duration(&a, 900);
        lv_anim_set_delay(&a, i * 120);
        lv_anim_set_exec_cb(&a, [](void* obj, int32_t v) { lv_obj_set_y(static_cast<lv_obj_t*>(obj), v); });
        lv_anim_start(&a);

        lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
        lv_anim_set_exec_cb(&a, [](void* obj, int32_t v) {
            lv_obj_set_style_opa(static_cast<lv_obj_t*>(obj), static_cast<lv_opa_t>(v), 0);
        });
        lv_anim_start(&a);
        lv_obj_delete_delayed(heart, 900 + i * 120 + 50);
    }
}

void CyberdeckDisplay::PlayHenshinAnimation() {
    if (display_ == nullptr || !setup_ui_called_) {
        return;
    }
    ShowTab(kTabAnya);
    DisplayLockGuard lock(this);

    lv_obj_t* overlay = lv_obj_create(lv_layer_top());
    StylePlain(overlay, 0x000000, LV_OPA_80);
    lv_obj_set_size(overlay, CYBERDECK_UI_WIDTH, CYBERDECK_UI_HEIGHT);
    lv_obj_add_flag(overlay, LV_OBJ_FLAG_CLICKABLE);  // swallow touches meanwhile

    // Energy rings
    const uint32_t ring_colors[3] = {kColorCyan, kColorMagenta, kColorYellow};
    for (int i = 0; i < 3; i++) {
        lv_obj_t* ring = lv_obj_create(overlay);
        StylePlain(ring, 0, LV_OPA_TRANSP);
        lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(ring, 4, 0);
        lv_obj_set_style_border_color(ring, lv_color_hex(ring_colors[i]), 0);
        lv_obj_set_size(ring, 10, 10);
        lv_obj_align(ring, LV_ALIGN_CENTER, 0, 0);

        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, ring);
        lv_anim_set_values(&a, 10, 720);
        lv_anim_set_duration(&a, 1100);
        lv_anim_set_delay(&a, 150 + i * 220);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_set_exec_cb(&a, [](void* obj, int32_t v) { lv_obj_set_size(static_cast<lv_obj_t*>(obj), v, v); });
        lv_anim_start(&a);

        lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
        lv_anim_set_exec_cb(&a, [](void* obj, int32_t v) {
            lv_obj_set_style_opa(static_cast<lv_obj_t*>(obj), static_cast<lv_opa_t>(v), 0);
        });
        lv_anim_start(&a);
    }

    // Bold neon "HENSHIN!" typography
    lv_obj_t* title = MakeLabel(overlay, "HENSHIN!", kColorYellow);
    lv_obj_set_style_text_letter_space(title, 3, 0);
    lv_obj_set_style_bg_color(title, lv_color_hex(kColorMagenta), 0);
    lv_obj_set_style_bg_opa(title, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(title, 6, 0);
    lv_obj_center(title);
    lv_obj_update_layout(title);
    lv_obj_set_style_transform_pivot_x(title, lv_obj_get_width(title) / 2, 0);
    lv_obj_set_style_transform_pivot_y(title, lv_obj_get_height(title) / 2, 0);
    {
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, title);
        lv_anim_set_values(&a, 64, 768);  // 0.25x -> 3x
        lv_anim_set_duration(&a, 450);
        lv_anim_set_path_cb(&a, lv_anim_path_overshoot);
        lv_anim_set_exec_cb(&a, [](void* obj, int32_t v) {
            lv_obj_set_style_transform_scale(static_cast<lv_obj_t*>(obj), v, 0);
        });
        lv_anim_start(&a);
    }

    // White flash on top
    lv_obj_t* flash = lv_obj_create(overlay);
    StylePlain(flash, 0xFFFFFF, LV_OPA_COVER);
    lv_obj_set_size(flash, CYBERDECK_UI_WIDTH, CYBERDECK_UI_HEIGHT);
    {
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, flash);
        lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
        lv_anim_set_duration(&a, 350);
        lv_anim_set_exec_cb(&a, [](void* obj, int32_t v) {
            lv_obj_set_style_bg_opa(static_cast<lv_obj_t*>(obj), static_cast<lv_opa_t>(v), 0);
        });
        lv_anim_start(&a);
    }

    lv_obj_delete_delayed(overlay, 2400);
}

// ============================================================== timers (LVGL task)

void CyberdeckDisplay::OnUiTick() {
    auto& behavior = AnyaBehaviorManager::GetInstance();
    auto& app = Application::GetInstance();
    auto cfg = CyberdeckSettings::GetInstance().Get();
    int64_t now = esp_timer_get_time();
    ui_ticks_++;
    CheckWakeBacklight();
    UpdateGameRealtime();  // PR #59: a tap parks the wake word within one UI tick
    UpdateTamaPeriod();  // PR #54: a touch ends the 2 FPS idle habitat at once
    // PR #48: how late the 100 ms UI tick runs (LVGL starved by the CPU).
    // PR #49: only between two awake ticks, plus a spike line (>= 150 ms,
    // at most one per 2 s) with what the LVGL task did since the last tick.
    if (asleep_) {
        tick_gap_.Reset();
        g_tick_win.Clear();
    } else {
        const uint32_t gap = tick_gap_.OnTick(now / 1000);
        if (spike_.Allow(gap, now / 1000)) {
            LogUiSpike(gap);
        }
        if (g_render_spike.pending) {  // PR #76
            if (render_spike_.Allow(g_render_spike.us, now / 1000)) LogRenderSpike();
            g_render_spike.pending = false;
        }
        g_tick_win.Clear();
        g_flush_tick_max_us.store(0, std::memory_order_relaxed);
    }

    if (asleep_) {
        ui_busy_.store(false);  // no touch reaches the UI while asleep
        return;  // nothing visible to animate
    }
    // Background telemetry waits while the user is touching / scrolling.
    const bool busy = RefreshUiBusyLocked();
    if (ui_ticks_ % 10 == 0) {
        temp_steps_due_ = true;  // 1 s: the values change every 2 s at most
    }
    if (temp_steps_due_ && !busy) {
        temp_steps_due_ = false;
        UpdateTempAndSteps();
    }
    if (!busy && status_deferred_.exchange(false)) {
        bool all = status_deferred_all_.exchange(false);
        Application::GetInstance().Schedule([this, all]() { UpdateStatusBar(all); });
    }
    if (active_tab_ == kTabTama) {
        tama_page_.PollScroll();  // resumes the habitat if a SCROLL_END was missed
    }
    // Safehouse theme (RPG HOME): the placed back piece tints the ANYA HUD frame.
    if (ui_ticks_ % 20 == 0 && active_tab_ == kTabAnya && anya_hud_ != nullptr && !busy) {
        uint32_t accent = 0;
        RpgGame::GetInstance().Run([&](rpg::Engine& eng) { accent = eng.safehouse_accent(); });
        if (accent != anya_accent_) {
            anya_accent_ = accent;
            lv_obj_set_style_border_color(anya_hud_, lv_color_hex(accent != 0 ? accent : kColorCyan), 0);
        }
    }
    // The TAMA tab label blinks red while the pet needs care (seen from any tab).
    if (ui_ticks_ % 5 == 0 && hub_page_ != nullptr) {
        UpdateHubAlertLocked(TamaPage::AlertActive());  // static "!" (no blink frames)
    }
    if (ui_ticks_ % 5 == 0 && tab_buttons_[kTabTama] != nullptr) {
        bool blink = TamaPage::AlertActive() && (ui_ticks_ / 5) % 2 == 0;
        if (blink != tama_tab_alert_) {
            tama_tab_alert_ = blink;
            lv_obj_set_style_text_color(tab_buttons_[kTabTama], lv_color_hex(blink ? kColorRed : kColorCyan), 0);
        }
    }
    if (ui_ticks_ % 300 == 0) {
        LogUiDiag("periodic");  // every 30 s awake
    }

    // PR #48: the portrait and the ANYA HUD only work while their tab shows
    // (a hidden page never redraws, but composing the sprite at 10 Hz and the
    // HUD labels still cost the LVGL task). The battery icon is global.
    if (!audioguard::AnyaWorkDue(active_tab_ == kTabAnya, asleep_)) {
        anya_skipped_ticks_++;
        if (ui_ticks_ % 10 == 0) {
            UpdateBatteryWidgets();
        }
        return;
    }

    AnyaSprite::Frame frame;
    frame.pose = behavior.henshin_active() ? AnyaSprite::Pose::kHenshin
                 : cfg.dnd                 ? AnyaSprite::Pose::kWorking
                                           : AnyaSprite::Pose::kNormal;

    // Blinking
    if (now >= next_blink_us_) {
        blink_until_us_ = now + 150000;
        next_blink_us_ = now + (2500 + esp_random() % 3500) * 1000LL;
    }
    using Mood = AnyaBehaviorManager::Mood;
    auto mood = behavior.mood();
    switch (mood) {
        case Mood::kShy:
            frame.eyes = AnyaSprite::Eyes::kHappy;
            break;
        case Mood::kBored:
            frame.eyes = AnyaSprite::Eyes::kFlat;
            break;
        case Mood::kSleepy:
            frame.eyes = ((ui_ticks_ / 20) % 4 == 0) ? AnyaSprite::Eyes::kOpen : AnyaSprite::Eyes::kClosed;
            break;
        case Mood::kAngry:
            frame.eyes = AnyaSprite::Eyes::kAngry;
            frame.decor = AnyaSprite::Decor::kVein;
            frame.mouth = 3;
            break;
        case Mood::kSad:
            frame.eyes = AnyaSprite::Eyes::kSad;
            frame.decor = AnyaSprite::Decor::kTear;
            frame.mouth = 3;
            break;
        case Mood::kDisappointed:
            frame.eyes = AnyaSprite::Eyes::kFlat;
            frame.decor = AnyaSprite::Decor::kSweat;
            frame.mouth = 3;
            break;
        case Mood::kCurious:
            frame.eyes = AnyaSprite::Eyes::kCurious;
            frame.decor = AnyaSprite::Decor::kQuestion;
            frame.tilt = 1;
            frame.mouth = 1;  // little "o"
            frame.phase = static_cast<uint8_t>((ui_ticks_ / 4) % 2);  // "?" twinkle
            break;
        case Mood::kDizzy: {
            // Spinning @_@ eyes, stars circling, head wobbling side to side.
            static const int8_t kWobble[] = {0, 1, 2, 2, 1, 0, -1, -2, -2, -1};
            frame.eyes = AnyaSprite::Eyes::kSpiral;
            frame.decor = AnyaSprite::Decor::kStars;
            frame.mouth = 4;
            frame.phase = static_cast<uint8_t>(ui_ticks_ % 8);
            frame.offset_x = kWobble[ui_ticks_ % sizeof(kWobble)];
            frame.tilt = static_cast<int8_t>(kWobble[(ui_ticks_ + 3) % sizeof(kWobble)] / 2);
            break;
        }
        default:
            break;
    }
    const bool dizzy = mood == Mood::kDizzy;
    if (now < blink_until_us_ && !dizzy && mood != Mood::kAngry) {
        frame.eyes = AnyaSprite::Eyes::kClosed;
    }

    // Idle fidgets / restless sway
    auto stage = behavior.idle_stage();
    if (dizzy) {
        // the wobble above owns the offsets
    } else if (stage == AnyaBehaviorManager::IdleStage::kRestless) {
        frame.offset_x = ((ui_ticks_ / 3) % 4 == 0) ? 1 : ((ui_ticks_ / 3) % 4 == 2 ? -1 : 0);
        if ((ui_ticks_ % 80) < 10 && frame.decor == AnyaSprite::Decor::kNone) {
            frame.eyes = AnyaSprite::Eyes::kSad;  // sigh
        }
    } else if (stage == AnyaBehaviorManager::IdleStage::kHappy && !cfg.dnd) {
        frame.offset_y = ((ui_ticks_ / 8) % 2) ? -1 : 0;  // humming bob
    }

    // Lip-sync with XiaoZhi TTS (speaking state) and offline clips.
    auto state = app.GetDeviceState();
    bool speaking = state == kDeviceStateSpeaking || SdVoice::GetInstance().IsPlaying() ||
                    now < speech_until_us_;
    if (speaking && state != kDeviceStateListening && !dizzy) {
        static const uint8_t kPattern[] = {0, 1, 2, 1, 2, 2, 1, 0, 1, 2};
        frame.mouth = kPattern[(ui_ticks_ + (esp_random() & 1)) % sizeof(kPattern)];
    } else if (frame.mouth != 0) {
        // expression mouth (frown / wavy) set above
    } else if (mood == AnyaBehaviorManager::Mood::kSurprised) {
        frame.mouth = 2;  // little "o!"
    } else if (frame.eyes == AnyaSprite::Eyes::kHappy) {
        frame.mouth = 1;
    }
    sprite_.Render(frame);

    if (ui_ticks_ % 10 != 0) {
        return;
    }

    // 1 Hz HUD refresh
    if (affection_bar_ == nullptr || affection_label_ == nullptr || anya_status_label_ == nullptr) {
        return;
    }
    char buf[48];
    int affection = behavior.affection();
    lv_bar_set_value(affection_bar_, affection, LV_ANIM_ON);
    snprintf(buf, sizeof(buf), "AFF %d", affection);
    lv_label_set_text(affection_label_, buf);

    if (mood_label_ != nullptr) {
        // Same order as AnyaBehaviorManager::Mood.
        static const uint32_t kMoodColors[] = {
            kColorGreen,  kColorCyan, kColorMagenta, kColorYellow, kColorYellow, kColorDim,
            kColorRed,    kColorCyan, kColorDim,     kColorYellow, kColorMagenta,
        };
        static_assert(sizeof(kMoodColors) / sizeof(kMoodColors[0]) ==
                          AnyaBehaviorManager::kMoodCount,
                      "one colour per mood");
        const char* name = AnyaBehaviorManager::MoodName(mood);
        // Calm cadence: the badge holds each mood at least MOOD_BADGE_DWELL_MS
        // (quick flips, e.g. listening -> speaking -> happy, settle first).
        if (strcmp(lv_label_get_text(mood_label_), name) != 0 &&
            now - mood_changed_us_ >= static_cast<int64_t>(MOOD_BADGE_DWELL_MS) * 1000) {
            mood_changed_us_ = now;
            lv_label_set_text(mood_label_, name);
            lv_color_t color =
                lv_color_hex(kMoodColors[static_cast<int>(mood) % AnyaBehaviorManager::kMoodCount]);
            lv_obj_set_style_text_color(mood_label_, color, 0);
            lv_obj_set_style_border_color(mood_label_, color, 0);
        }
    }

    const char* line = "~ humming happily ~";
    if (now < reaction_until_us_) {
        line = reaction_text_;
    } else if (mood == AnyaBehaviorManager::Mood::kDizzy) {
        line = "Whoa, my head is spinning~!";
    } else if (cfg.dnd) {
        line = "WORK MODE - shh";
    } else if (state == kDeviceStateListening) {
        line = "Listening...";
    } else if (state == kDeviceStateSpeaking) {
        line = "Talking~";
    } else if (mood == AnyaBehaviorManager::Mood::kAngry) {
        line = "Hmph! *puffs cheeks*";
    } else if (mood == AnyaBehaviorManager::Mood::kSad) {
        line = "*sniff*... so sad...";
    } else if (mood == AnyaBehaviorManager::Mood::kDisappointed) {
        line = "...seriously, Master?";
    } else if (mood == AnyaBehaviorManager::Mood::kCurious) {
        line = "Hmm? What's that~?";
    } else if (mood == AnyaBehaviorManager::Mood::kShy) {
        line = "e-eh?! *blushes*";
    } else if (mood == AnyaBehaviorManager::Mood::kSurprised) {
        line = "Whoa?!";
    } else if (mood == AnyaBehaviorManager::Mood::kSleepy) {
        line = "zzz... so sleepy";
    } else if (stage == AnyaBehaviorManager::IdleStage::kRestless) {
        line = "*taps the glass* so bored...";
    } else if (mood == AnyaBehaviorManager::Mood::kBored) {
        line = "Hmm... play with me?";
    } else if (!behavior.IsOnline()) {
        line = "OFFLINE MODE";
    }
    if (strcmp(lv_label_get_text(anya_status_label_), line) != 0) {
        lv_label_set_text(anya_status_label_, line);
    }
    UpdateBatteryWidgets();
}

void CyberdeckDisplay::OnMp3Tick() {
    if (asleep_ || active_tab_ != kTabMp3) {
        last_mp3_tick_us_ = 0;
        return;
    }
    int64_t now = esp_timer_get_time();
    int64_t dt_us = last_mp3_tick_us_ > 0 ? now - last_mp3_tick_us_ : kMp3TickMs * 1000;
    last_mp3_tick_us_ = now;
    mp3_page_.Tick(static_cast<uint32_t>(std::clamp<int64_t>(dt_us / 1000, 1, 200)));
}

void CyberdeckDisplay::OnTamaTick() {
    if (asleep_ || active_tab_ != kTabTama) {
        return;
    }
    tama_page_.Tick();
    UpdateGameRealtime();  // PR #49: the fight on screen parks the wake word
    UpdateTamaPeriod();
}

// PR #54 / #55: the wake word really listens (running, not parked by the board).
bool CyberdeckDisplay::WakeWordListening() const {
    return Application::GetInstance().GetAudioService().IsWakeWordRunning() &&
           !CyberdeckPower::GetInstance().mic_parked();
}

// 25 FPS while a battle / training gauge sweeps, 8 FPS otherwise, 2 FPS for
// the idle habitat while the wake word listens (PR #54). Also run from the
// 100 ms UI tick. PR #55: only a habitat press counts as activity (5 s of
// 8 FPS); a row / icon tap runs one tick at once and keeps the period, and
// the reason the throttle is off is kept for `UI frame`.
void CyberdeckDisplay::UpdateTamaPeriod() {
    if (tama_timer_ == nullptr || asleep_ || active_tab_ != kTabTama) {
        return;
    }
    const bool listening = WakeWordListening();
    const uint32_t since = lv_tick_elaps(tama_page_.scene_touch_ms());
    tama_page_.SetCalm(framepolicy::Calm(listening, false, since));
    tama_idle_block_ = framepolicy::IdleBlockOf(listening, false, since, tama_page_.fight_on_screen(),
                                                tama_page_.anim_busy());
    tama_idle_redraw_ = tama_idle_block_ == framepolicy::IdleBlock::kNone;
    tama_page_.SetIdleRedraw(tama_idle_redraw_);
    const uint32_t period = tama_page_.period_ms();
    bool ready = tama_page_.TakeTickNow();
    if (period != tama_period_ms_) {
        ready = ready || period < tama_period_ms_;  // e.g. a habitat touch: no wait for the slow tick
        tama_period_ms_ = period;
        lv_timer_set_period(tama_timer_, period);
    }
    if (ready) {
        lv_timer_ready(tama_timer_);
    }
}

void CyberdeckDisplay::OnRpgTick() {
    if (asleep_ || active_tab_ != kTabRpg) {
        return;
    }
    // The shared wallet: a cheap read under TamaGame's own lock (never the RPG lock).
    static int64_t last_wallet_us = 0;
    const int64_t now = esp_timer_get_time();
    if (now - last_wallet_us > 500 * 1000) {
        last_wallet_us = now;
        rpg_page_.SetWallet(TamaGame::GetInstance().Credits());
    }
    rpg_page_.SetIdleInputs(WakeWordListening(), lv_tick_elaps(rpg_page_.scene_touch_ms()));  // PR #54/#55
    rpg_page_.Tick();
    UpdateGameRealtime();  // PR #49: lane combat parks the wake word
}

// Wake backlight: normally the flush task lights it with the first fresh frame
// (SendFrameGuarded). Runs from the 100 ms UI tick (and the sleep check): logs
// that frame's latency, and lights the panel anyway if no frame came within
// LOCK_WAKE_BACKLIGHT_MS (+ the SLPOUT settle with LCD_SLEEP_ON_LOCK 1).
void CyberdeckDisplay::CheckWakeBacklight() {
    if (const int64_t frame = g_wake_frame_us.exchange(0); frame > 0) {
        ESP_LOGI(TAG, "Wake: first frame %lld ms after wake, backlight on",
                 static_cast<long long>((frame - g_wake_start_us.load()) / 1000));
    }
    if (int level = g_wake_level.load(); level >= 0 && !asleep_ &&
        esp_timer_get_time() >= g_wake_deadline_us.load() + (LCD_SLEEP_ON_LOCK ? LCD_SLPOUT_DELAY_MS * 1000LL : 0) &&
        backlight_ != nullptr &&
        g_wake_level.compare_exchange_strong(level, -1)) {
        ESP_LOGW(TAG, "Wake: no frame %lld ms after wake, backlight on anyway",
                 static_cast<long long>((esp_timer_get_time() - g_wake_start_us.load()) / 1000));
        backlight_->SetLevel(static_cast<uint8_t>(level));
    }
}

void CyberdeckDisplay::OnSleepCheck() {
    if (display_ == nullptr) {
        return;
    }
    CheckWakeBacklight();
    UpdateGameRealtime();  // a tab switch / lock ends the game park (500 ms)
    // Deep standby (CyberdeckPower, lock_power.h): after a long quiet lock the
    // touch read timer stops (no more 12.5 Hz I2C polls); PWR still wakes.
    // Back to the locked 80 ms poll if audio starts (e.g. LOCK VOICE WAKE).
    if (asleep_) {
        const bool stop = CyberdeckPower::GetInstance().touch_should_stop();
        if (stop != touch_paused_) {
            touch_paused_ = stop;
            SetTouchReadPaused(stop);
            unlock_tap_.Reset();
        }
    }
    auto& app = Application::GetInstance();

    // PR #75 (rule 63): the codec owns the live volume. A committed change from
    // anywhere (SET slider, SD restore, the assistant's set_volume tool) bumps
    // its generation; the cfg copy (SD mirror) and the SET slider follow here,
    // so the slider never shows a stale value and nothing else scales it.
    SyncVolumeFromCodec();

    // Settings restored from the microSD mirror (SaveMirror) after an NVS wipe:
    // apply the brightness (unless locked: the wake fade uses the new level)
    // and refresh the SET tab widgets.
    if (reapply_settings_.exchange(false)) {
        const int level = static_cast<int>(CyberdeckSettings::GetInstance().Get().brightness);
        if (g_boot_level.load() >= 0) {
            g_boot_level.store(level);  // still waiting for the first frame
        } else if (g_wake_level.load() >= 0) {
            g_wake_level.store(level);
        } else if (!asleep_ && backlight_ != nullptr) {
            backlight_->SetLevel(static_cast<uint8_t>(level));
        }
        if (setup_ui_called_) {
            RefreshSettingsWidgets();
        }
    }

    // The built-in MCP tool self.screen.set_brightness drives the backlight
    // directly; adopt its level as the saved user brightness (clamped to the
    // 10-100 % slider range, so the 40 % duty floor still applies).
    uint8_t external = 0;
    if (backlight_ != nullptr && backlight_->TakeExternalLevel(external)) {
        ESP_LOGI(TAG, "Brightness %d%% set by the assistant; saving it", static_cast<int>(external));
        CyberdeckSettings::GetInstance().SetBrightness(external);
        if (asleep_) {
            ExitSleepLocked("assistant brightness");
            if (wake_catcher_ != nullptr) {
                lv_obj_add_flag(wake_catcher_, LV_OBJ_FLAG_HIDDEN);
            }
            lv_display_trigger_activity(display_);
        } else {
            g_wake_level = -1;
            backlight_->SetLevel(
                static_cast<uint8_t>(CyberdeckSettings::GetInstance().Get().brightness));
        }
        if (setup_ui_called_) {
            RefreshSettingsWidgets();
        }
    }

    auto cfg = CyberdeckSettings::GetInstance().Get();

    // The wake word (entering listening / speaking) wakes a locked screen when
    // LOCK VOICE WAKE is on (otherwise the wake word is off while locked).
    // Only on entry, so a PWR lock during a reply isn't undone at once.
    auto state = app.GetDeviceState();
    bool in_chat = state == kDeviceStateListening || state == kDeviceStateSpeaking;
    bool entered_chat = in_chat && !was_in_chat_;
    was_in_chat_ = in_chat;
    if (asleep_ && entered_chat && cfg.lock_voice_wake) {
        ExitSleepLocked("voice");
        if (wake_catcher_ != nullptr) {
            lv_obj_add_flag(wake_catcher_, LV_OBJ_FLAG_HIDDEN);
        }
        lv_display_trigger_activity(display_);
    }
    // Keep the screen awake while a voice session, an OTA or an offline clip
    // is active (doesn't wake a locked screen: only the inactivity timer is
    // reset). Starting / Wi-Fi pairing / activating never hold it: the
    // auto-lock runs before Wi-Fi is set up too.
    if (cyberdeck::StateHoldsScreenAwake(state) || SdVoice::GetInstance().IsPlaying()) {
        if (!asleep_) {
            lv_display_trigger_activity(display_);
        }
    }

    uint32_t inactive_ms = lv_display_get_inactive_time(display_);
    if (!asleep_ && inactive_ms < 600) {
        AnyaBehaviorManager::GetInstance().NotifyInteraction();
    }
    if (!asleep_ && cfg.screen_timeout_s > 0 &&
        inactive_ms >= static_cast<uint32_t>(cfg.screen_timeout_s) * 1000u) {
        EnterSleep("auto");
    }
    // PM locks (audio / music / voice) and the wake-word parking.
    CyberdeckPower::GetInstance().Update();
}

// Screen lock (LVGL lock held): backlight off, LVGL rendering, animations, the
// UI tick and the port's 5 ms tick timer stopped, touch polled at 12.5 Hz for
// the double-tap unlock, then the PM locks drop (CyberdeckPower). The panel
// controller stays on (LCD_SLEEP_ON_LOCK 0): SLPIN broke its charge pump, and
// it also powers the touch digitizer the double tap needs.
void CyberdeckDisplay::EnterSleep(const char* reason) {
    ESP_LOGI(TAG, "Screen lock (%s): backlight off%s", reason,
             LCD_SLEEP_ON_LOCK ? ", panel asleep" : "");
    asleep_ = true;
    unlock_tap_.Reset();
    ResetUiDiagWindow();
    UpdateMp3TimerLocked();
    if (wake_catcher_ != nullptr) {
        lv_obj_remove_flag(wake_catcher_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(wake_catcher_);
    }
    // Cancel a wake that is still waiting for its frame; holding the panel mutex
    // means a frame in flight can't turn the backlight back on after this.
    if (g_panel_mutex != nullptr) {
        xSemaphoreTake(g_panel_mutex, portMAX_DELAY);
    }
    g_wake_level = -1;
    g_boot_level = -1;
    if (g_panel_mutex != nullptr) {
        xSemaphoreGive(g_panel_mutex);
    }
    if (backlight_ != nullptr) {
        backlight_->SetLevel(0);  // screen off; the saved user brightness is untouched
    }
    if (ui_timer_ != nullptr) {
        lv_timer_pause(ui_timer_);
    }
    if (lv_timer_t* anim = lv_anim_get_timer(); anim != nullptr) {
        lv_timer_pause(anim);  // e.g. scrolling labels would tick every frame
    }
    if (display_ != nullptr) {
        if (lv_timer_t* refr = lv_display_get_refr_timer(display_); refr != nullptr) {
            lv_timer_pause(refr);  // no frames while locked
        }
    }
    unlock_tap_.Reset();
    CyberdeckPower::GetInstance().SetTouchLocked(true);  // touch read: locked pass-through
    SetTouchReadPeriod(LOCK_TOUCH_READ_MS);
    // Stop the 5 ms tick esp_timer; LVGL keeps time through lv_tick_set_cb.
    if (lvgl_port_stop() == ESP_OK) {
        lv_timer_enable(true);  // lvgl_port_stop() also disabled every LVGL timer
    }
    PanelSetSleep(true);  // waits for a frame still being sent
    if (sleep_timer_ != nullptr) {
        lv_timer_set_period(sleep_timer_, LOCK_SLEEP_CHECK_MS);  // fewer core 1 wake-ups while locked
    }
    CyberdeckPower::GetInstance().SetScreenAwake(false, reason);
}

// Wake (LVGL lock held): full clock first, then the panel (SLPOUT only with
// LCD_SLEEP_ON_LOCK), LVGL resumes and redraws the whole screen, and the flush
// task fades the backlight back to the saved brightness right after that fresh
// frame is in panel RAM (OnSleepCheck lights it after 300 ms if none came).
void CyberdeckDisplay::ExitSleepLocked(const char* source) {
    g_wake_start_us = esp_timer_get_time();
    CyberdeckPower::GetInstance().SetScreenAwake(true, source);
    CyberdeckPower::GetInstance().SetTouchLocked(false);  // UI ghost filter back on (reset)
    asleep_ = false;
    unlock_tap_.Reset();
    ResetUiDiagWindow();  // PR #49: the lock is not a tick gap
    lvgl_port_resume();
    PanelSetSleep(false);
    if (touch_paused_) {
        touch_paused_ = false;
        SetTouchReadPaused(false);  // out of deep standby
    }
    SetTouchReadPeriod(LVGL_TOUCH_READ_MS);
    if (lv_timer_t* anim = lv_anim_get_timer(); anim != nullptr) {
        lv_timer_resume(anim);
    }
    if (ui_timer_ != nullptr) {
        lv_timer_resume(ui_timer_);
    }
    if (display_ != nullptr) {
        if (lv_screen_active() != nullptr) {
            lv_obj_invalidate(lv_screen_active());
        }
        if (lv_timer_t* refr = lv_display_get_refr_timer(display_); refr != nullptr) {
            lv_timer_resume(refr);
            lv_timer_ready(refr);
        }
    }
    if (sleep_timer_ != nullptr) {
        lv_timer_set_period(sleep_timer_, 500);
    }
    UpdateMp3TimerLocked();
    // Always the saved user brightness, never a fixed level.
    g_wake_deadline_us = esp_timer_get_time() + LOCK_WAKE_BACKLIGHT_MS * 1000LL;
    g_wake_level = CyberdeckSettings::GetInstance().Get().brightness;
    AnyaBehaviorManager::GetInstance().NotifyInteraction();
}

// ============================================================== event callbacks (LVGL task)

void CyberdeckDisplay::OnWakeCatcherPressed(lv_event_t* e) {
    auto self = static_cast<CyberdeckDisplay*>(lv_event_get_user_data(e));
    lv_event_code_t code = lv_event_get_code(e);
    if (self == nullptr) {
        return;
    }
    if (self->asleep_ && (code == LV_EVENT_PRESSED || code == LV_EVENT_RELEASED ||
                          code == LV_EVENT_PRESS_LOST)) {
        // Double tap to unlock: a tap counts on release; two taps released
        // within 500 ms, pressed <= 45 px apart (lock_gesture.h, with a 50 ms
        // bounce filter). A single tap (pocket, a brush of the glass) does nothing.
        lv_point_t point = {0, 0};
        if (lv_indev_t* indev = lv_indev_active(); indev != nullptr) {
            lv_indev_get_point(indev, &point);
        }
        int64_t now = esp_timer_get_time();
        if (code == LV_EVENT_PRESSED) {
            self->unlock_tap_.Down(now, point.x, point.y);
            return;
        }
        const auto result = self->unlock_tap_.Up(now);
        if (result == DoubleTapDetector::kNone) {
            // Why this release didn't count (bounce merge, held too long, ...).
            ESP_LOGI(TAG, "Lock: tap rejected (%s)", DoubleTapDetector::WhyName(self->unlock_tap_.why()));
        }
        switch (result) {
            case DoubleTapDetector::kFirstTap:
                ESP_LOGI(TAG, "Lock: first tap at (%d, %d) (%s)", static_cast<int>(point.x),
                         static_cast<int>(point.y), DoubleTapDetector::WhyName(self->unlock_tap_.why()));
                break;
            case DoubleTapDetector::kDoubleTap:
                ESP_LOGI(TAG, "Lock: second tap at (%d, %d): unlock", static_cast<int>(point.x),
                         static_cast<int>(point.y));
                self->ExitSleepLocked("double tap");
                if (self->wake_catcher_ != nullptr) {
                    // The finger is already up: neither tap reached the UI.
                    lv_obj_add_flag(self->wake_catcher_, LV_OBJ_FLAG_HIDDEN);
                }
                break;
            default:
                break;
        }
    } else if ((code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) && !self->asleep_ &&
               self->wake_catcher_ != nullptr) {
        // Hide only after the unlocking tap is released: neither tap reaches the UI.
        lv_obj_add_flag(self->wake_catcher_, LV_OBJ_FLAG_HIDDEN);
    }
}

void CyberdeckDisplay::OnTabClicked(lv_event_t* e) {
    auto self = static_cast<CyberdeckDisplay*>(lv_event_get_user_data(e));
    auto btn = static_cast<lv_obj_t*>(lv_event_get_target(e));
    if (self == nullptr || btn == nullptr) {
        return;
    }
    auto tab = static_cast<Tab>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(btn)));
    self->ShowTab(tab);
}

const char* CyberdeckDisplay::TabName(Tab tab) {
    return tab < kTabCount ? kTabNames[tab] : "HUB";
}

// PR #64 CITY HUB: the 640 x 150 city picture (expanded once into PSRAM)
// under five building hitboxes. No timer, no animation, no hash: an idle hub
// sends no frames; a tap is one press frame + the view cut.
void CyberdeckDisplay::BuildHubPage(lv_obj_t* page) {
    static const uint32_t kGlow[hub::kBuildings] = {kColorCyan, kColorYellow, kColorRed, kColorMagenta,
                                                   kColorAmber};
    hub_px_ = static_cast<uint16_t*>(heap_caps_malloc(hub::kFrameBytes, MALLOC_CAP_SPIRAM));
    if (hub_px_ != nullptr) {
        hub::ExpandArt(hub::kArtIndex, hub::kArtPalette, hub_px_, hub::kArtPixels);
        hub_dsc_.header.magic = LV_IMAGE_HEADER_MAGIC;
        hub_dsc_.header.cf = LV_COLOR_FORMAT_RGB565;
        hub_dsc_.header.w = hub::kArtW;
        hub_dsc_.header.h = hub::kArtH;
        hub_dsc_.header.stride = hub::kArtW * 2;
        hub_dsc_.data_size = hub::kFrameBytes;
        hub_dsc_.data = reinterpret_cast<const uint8_t*>(hub_px_);
        lv_obj_t* img = lv_image_create(page);
        lv_image_set_src(img, &hub_dsc_);
        lv_obj_set_pos(img, 0, 0);
        lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
        ESP_LOGI(TAG, "City hub: %u x %u art in PSRAM (%u bytes)", static_cast<unsigned>(hub::kArtW),
                 static_cast<unsigned>(hub::kArtH), static_cast<unsigned>(hub::kFrameBytes));
    } else {
        ESP_LOGW(TAG, "City hub: no PSRAM for the art, plain building tiles");
    }
    for (int i = 0; i < hub::kBuildings; i++) {
        const hub::Rect r = hub::BuildingRect(i);
        lv_obj_t* b = lv_obj_create(page);
        lv_obj_remove_style_all(b);
        lv_obj_set_pos(b, r.x, r.y);
        lv_obj_set_size(b, r.w, r.h);
        lv_obj_set_style_radius(b, 4, 0);
        lv_obj_set_style_border_color(b, lv_color_hex(kGlow[i]), 0);
        lv_obj_set_style_border_width(b, hub_px_ != nullptr ? 0 : 1, 0);  // tiles without art
        lv_obj_set_style_border_width(b, 2, LV_STATE_PRESSED);            // glow frame on press
        lv_obj_set_style_anim_duration(b, 0, 0);
        lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(b, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICK_FOCUSABLE |
                                                         LV_OBJ_FLAG_GESTURE_BUBBLE | LV_OBJ_FLAG_SCROLL_CHAIN));
        lv_obj_set_ext_click_area(b, 0);
        lv_obj_set_user_data(b, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        lv_obj_add_event_cb(b, OnHubBuildingClicked, LV_EVENT_CLICKED, this);
        if (hub_px_ == nullptr) {
            lv_obj_t* l = MakeLabel(b, kTabNames[i], kGlow[i]);
            lv_obj_center(l);
        }
    }
    // TAMA needs care: a static red "!" over the pet house (was a blinking tab label).
    const hub::Rect t = hub::BuildingRect(kTabTama);
    hub_alert_ = MakeLabel(page, "!", kColorBg);
    lv_obj_set_style_bg_color(hub_alert_, lv_color_hex(kColorRed), 0);
    lv_obj_set_style_bg_opa(hub_alert_, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(hub_alert_, 3, 0);
    lv_obj_set_style_pad_hor(hub_alert_, 5, 0);
    lv_obj_set_pos(hub_alert_, t.x + t.w - 22, t.y + 4);
    lv_obj_remove_flag(hub_alert_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(hub_alert_, LV_OBJ_FLAG_HIDDEN);
}

// "< HUB": the sign sits inside the top bar (the old tab slot, nothing drawn
// over a page); its transparent hitbox reaches hub::BackDepth() px into the
// view below the bar (hub_layout.h).
// The ribbon picture (hub_ribbon.h) is a const RGB565 table in flash, shared by
// the hub banner and the back sign: no RAM, nothing drawn at boot.

// A red ribbon with a centred white label (PR #65), at the sign's old spot.
// D.2: the ribbon's label is baked into its pixels (hub_ribbon.h, flash), so
// it always sits inside the red body; no LVGL label can overflow onto the tails.
void CyberdeckDisplay::InitRibbonDsc(lv_image_dsc_t* dsc, const uint16_t* px) {
    dsc->header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc->header.cf = LV_COLOR_FORMAT_RGB565;
    dsc->header.w = hub::kRibbonW;
    dsc->header.h = hub::kRibbonH;
    dsc->header.stride = hub::kRibbonW * 2;
    dsc->data_size = sizeof(hub::kRibbonPx);
    dsc->data = reinterpret_cast<const uint8_t*>(px);
}

lv_obj_t* CyberdeckDisplay::MakeRibbon(lv_obj_t* parent, const lv_image_dsc_t* dsc) {
    lv_obj_t* img = lv_image_create(parent);
    lv_image_set_src(img, dsc);
    lv_obj_set_pos(img, hub::kBackSignX, hub::kBackSignY);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
    return img;
}

void CyberdeckDisplay::BuildHubBackButton() {
    static_assert(hub::kRibbonW == hub::kBackSignW && hub::kRibbonH == hub::kBackSignH, "ribbon = sign size");
    InitRibbonDsc(&ribbon_hub_dsc_, hub::kRibbonHubPx.data());
    InitRibbonDsc(&ribbon_back_dsc_, hub::kRibbonBackPx.data());
    InitRibbonDsc(&ribbon_alert_dsc_, hub::kRibbonBackAlertPx.data());
    hub_title_ = MakeRibbon(top_bar_, &ribbon_hub_dsc_);  // hub only: a banner, not a button

    hub_back_ = lv_obj_create(top_bar_);
    lv_obj_remove_style_all(hub_back_);
    lv_obj_set_pos(hub_back_, 0, 0);
    lv_obj_set_size(hub_back_, hub::kBackHitW, hub::kBarH);
    lv_obj_add_flag(hub_back_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(hub_back_, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_remove_flag(hub_back_, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICK_FOCUSABLE |
                                                             LV_OBJ_FLAG_GESTURE_BUBBLE | LV_OBJ_FLAG_SCROLL_CHAIN));
    lv_obj_add_event_cb(hub_back_, OnHubBackClicked, LV_EVENT_CLICKED, this);

    // The same ribbon, "< HUB": the 76 px hitbox (hub_layout.h) is unchanged.
    hub_back_sign_ = MakeRibbon(hub_back_, &ribbon_back_dsc_);

    hub_view_title_ = MakeLabel(top_bar_, "", kColorYellow);
    lv_obj_set_pos(hub_view_title_, hub::kTitleX, 3);
    lv_obj_add_flag(hub_view_title_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(hub_back_, LV_OBJ_FLAG_HIDDEN);
}

void CyberdeckDisplay::UpdateHubBackLocked(bool game_live) {
    if (hub_back_ == nullptr) {
        return;
    }
    const bool hub = active_tab_ == kTabHub;
    if (hub_view_title_ != nullptr) {
        if (hub) {
            lv_obj_add_flag(hub_view_title_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(hub_view_title_, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (hub) {
        return;
    }
    const int h = hub::BackHit(active_tab_, game_live).h;
    if (h != hub_back_h_) {  // only on a change: a resize invalidates (one frame)
        hub_back_h_ = h;
        lv_obj_set_height(hub_back_, h);
    }
}

void CyberdeckDisplay::UpdateHubAlertLocked(bool alert) {
    if (hub_alert_ == nullptr || alert == hub_alert_on_) {
        return;
    }
    hub_alert_on_ = alert;
    if (alert) {
        lv_obj_remove_flag(hub_alert_, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(hub_alert_, LV_OBJ_FLAG_HIDDEN);
    }
    // Seen from the other views too: the ribbon's label turns yellow (the
    // ribbon itself is already red): the baked yellow-label copy.
    if (hub_back_sign_ != nullptr) {
        lv_image_set_src(hub_back_sign_, alert ? &ribbon_alert_dsc_ : &ribbon_back_dsc_);
    }
}

void CyberdeckDisplay::OnHubBuildingClicked(lv_event_t* e) {
    auto self = static_cast<CyberdeckDisplay*>(lv_event_get_user_data(e));
    auto obj = static_cast<lv_obj_t*>(lv_event_get_target(e));
    if (self == nullptr || obj == nullptr) {
        return;
    }
    auto tab = static_cast<Tab>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(obj)));
    self->ShowTab(tab);
}

void CyberdeckDisplay::OnHubBackClicked(lv_event_t* e) {
    auto self = static_cast<CyberdeckDisplay*>(lv_event_get_user_data(e));
    if (self != nullptr) {
        self->ShowTab(kTabHub);
    }
}

void CyberdeckDisplay::OnPortraitEvent(lv_event_t* e) {
    auto self = static_cast<CyberdeckDisplay*>(lv_event_get_user_data(e));
    auto& behavior = AnyaBehaviorManager::GetInstance();
    if (self == nullptr) {
        return;
    }
    switch (lv_event_get_code(e)) {
        case LV_EVENT_CLICKED:  // headpat: +1 affection
            if (behavior.OnHeadpat()) {
                self->ShowHearts();
                self->SetEmotion("happy");
                self->ShowReaction("*happy wiggle* +1 AFF");
            }
            break;
        case LV_EVENT_LONG_PRESSED:
            behavior.PlayHenshin();
            break;
        default:
            break;
    }
}

void CyberdeckDisplay::OnTalkClicked(lv_event_t* e) {
    (void)e;
    auto& behavior = AnyaBehaviorManager::GetInstance();
    behavior.NotifyInteraction();
    if (behavior.IsOnline()) {
        Application::GetInstance().ToggleChatState();
    } else {
        behavior.HandleOfflineCommand("hello");
    }
}

void CyberdeckDisplay::OnBatteryChipClicked(lv_event_t* e) {
    auto self = static_cast<CyberdeckDisplay*>(lv_event_get_user_data(e));
    if (self == nullptr) {
        return;
    }
    self->battery_chip_detailed_ = !self->battery_chip_detailed_;
    self->UpdateBatteryWidgets();
}

void CyberdeckDisplay::OnBrightnessEvent(lv_event_t* e) {
    auto self = static_cast<CyberdeckDisplay*>(lv_event_get_user_data(e));
    if (self == nullptr || self->brightness_slider_ == nullptr) {
        return;
    }
    lv_event_code_t code = lv_event_get_code(e);
    int32_t value = lv_slider_get_value(self->brightness_slider_);
    if (code == LV_EVENT_VALUE_CHANGED) {
        if (self->backlight_ != nullptr && !self->asleep_) {
            self->backlight_->SetLevel(static_cast<uint8_t>(value));  // live preview
        }
        char buf[24];
        snprintf(buf, sizeof(buf), "BRIGHT %ld%%", static_cast<long>(value));
        lv_label_set_text(self->brightness_label_, buf);
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        CyberdeckSettings::GetInstance().SetBrightness(value);  // NVS
    }
}

void CyberdeckDisplay::OnVolumeEvent(lv_event_t* e) {
    auto self = static_cast<CyberdeckDisplay*>(lv_event_get_user_data(e));
    if (self == nullptr || self->volume_slider_ == nullptr) {
        return;
    }
    lv_event_code_t code = lv_event_get_code(e);
    int32_t value = lv_slider_get_value(self->volume_slider_);
    if (code == LV_EVENT_VALUE_CHANGED) {
        char buf[24];
        snprintf(buf, sizeof(buf), "VOL %ld%%", static_cast<long>(value));
        lv_label_set_text(self->volume_label_, buf);  // the label follows at once
        // Live preview, at most 15 Hz (the ES8311 is an I2C write).
        int64_t now = esp_timer_get_time();
        if (now - self->last_volume_preview_us_ >= kVolumePreviewUs) {
            self->last_volume_preview_us_ = now;
            self->QueueVolume(value, false);
        }
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        // ES8311 master volume: TTS, offline clips, RPG SFX and MP3 all share it.
        self->QueueVolume(value, true);
        CyberdeckSettings::GetInstance().SetVolume(value);  // debounced NVS write
    }
}

// The ES8311 write (I2C) and the codec's own NVS save run on the main loop, never
// in the LVGL task. A burst of requests coalesces into one write of the newest value.
void CyberdeckDisplay::QueueVolume(int value, bool commit) {
    pending_volume_.store(value);
    if (commit) {
        pending_volume_commit_.store(true);
    }
    if (volume_apply_queued_.exchange(true)) {
        return;  // the queued task will pick the newest value up
    }
    Application::GetInstance().Schedule([this]() {
        volume_apply_queued_.store(false);
        int v = pending_volume_.load();
        bool save = pending_volume_commit_.exchange(false);
        // This board's codec is CyberdeckAudioCodec, a BoxAudioCodec.
        auto codec = static_cast<CyberdeckAudioCodec*>(Board::GetInstance().GetAudioCodec());
        if (codec == nullptr) {
            return;
        }
        if (save) {
            codec->SetOutputVolumeFor(v, "SET slider");  // also saves "audio/output_volume"
        } else {
            codec->ApplyOutputVolume(v);
        }
    });
}

void CyberdeckDisplay::SyncVolumeFromCodec() {
    auto codec = static_cast<CyberdeckAudioCodec*>(Board::GetInstance().GetAudioCodec());
    if (codec == nullptr) {
        return;
    }
    const uint32_t gen = codec->volume_gen();
    const int live = codec->output_volume();
    auto& settings = CyberdeckSettings::GetInstance();
    const int copy = static_cast<int>(settings.Get().volume);
    if (gen == volume_gen_seen_ && copy == live) {
        return;
    }
    volume_gen_seen_ = gen;
    if (copy != live) {
        ESP_LOGI(TAG, "Volume copy for the SD mirror: %d -> %d (follows the codec)", copy, live);
        settings.SetVolume(live);  // memory only; the debounced NVS flush writes it
    }
    if (setup_ui_called_) {
        RefreshSettingsWidgets();
    }
}

void CyberdeckDisplay::OnTimeoutClicked(lv_event_t* e) {
    auto self = static_cast<CyberdeckDisplay*>(lv_event_get_user_data(e));
    auto btn = static_cast<lv_obj_t*>(lv_event_get_target(e));
    if (self == nullptr || btn == nullptr) {
        return;
    }
    int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(btn)));
    if (index < 0 || index >= 4) {
        return;
    }
    CyberdeckSettings::GetInstance().SetScreenTimeout(CyberdeckSettings::kTimeoutChoices[index]);
    self->RefreshSettingsWidgets();
}

void CyberdeckDisplay::OnSwitchChanged(lv_event_t* e) {
    auto self = static_cast<CyberdeckDisplay*>(lv_event_get_user_data(e));
    auto sw = static_cast<lv_obj_t*>(lv_event_get_target(e));
    if (self == nullptr || sw == nullptr) {
        return;
    }
    bool on = lv_obj_has_state(sw, LV_STATE_CHECKED);
    auto& settings = CyberdeckSettings::GetInstance();
    if (sw == self->wifi_switch_) {
        settings.SetWifiEnabled(on);
        if (self->hooks_.on_wifi_toggle) {
            self->hooks_.on_wifi_toggle(on);
        }
    } else if (sw == self->bt_switch_) {
        settings.SetBtEnabled(on);
        if (self->hooks_.on_bt_toggle) {
            self->hooks_.on_bt_toggle(on);
        }
    } else if (sw == self->dnd_switch_) {
        settings.SetDnd(on);
        AnyaBehaviorManager::GetInstance().OnDndChanged(on);
    } else if (sw == self->lock_voice_switch_) {
        settings.SetLockVoiceWake(on);  // applies at the next lock
    }
    self->RefreshSettingsWidgets();
}
