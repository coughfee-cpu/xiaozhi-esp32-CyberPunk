# CLAUDE.md — Cyberdeck Anya (小雯) AI + Tamagotchi + Side-Scrolling Cyberpunk RPG

## 0. Implementation Status & Do-Not-Regress Rules (read first after every compaction)

Board code lives in `main/boards/waveshare/esp32-s3-touch-lcd-3.49-v2-cyberdeck/` (its
`README.md` has the user-facing details). CI: `.github/workflows/build.yml` builds only this
board (`zh-CN`, custom wake words, threshold 30) and uploads `merged-binary.bin` + ELF. Develop on
the session's `claude/*` branch, open a PR to `main`, and watch CI until green.

### 0.1 Hardware reference (as implemented)
- **Display:** `AXS15231B` QSPI panel (40 MHz), driven as `640 × 172` landscape (portrait
  panel, software-rotated, LVGL FULL render, two PSRAM frame buffers + an `lcd_flush` task; see
  rule 16). Touch is the same chip over I2C `0x3B`, read directly (no `esp_lcd_touch`) at
  100 Hz; the coordinate mapping follows Waveshare's V2 demo.
- **Audio:** `ES8311` speaker DAC + `ES7210` mics through `BoxAudioCodec` (duplex, TDM, device
  AEC reference channel on). Output 24 kHz mono. No PA enable pin (`AUDIO_CODEC_PA_PIN` NC).
  `CyberdeckAudioCodec` cold-resets the ES8311 (`REG00 = 0x1F`, ≥ 10 ms, `0x00`) before
  `BoxAudioCodec` configures it: `esp_restart()` doesn't reset the chip, and stale clock / DAC
  state made the speaker crackle after a soft reboot. Each output enable writes one DMA ring
  (60 ms) of silence first and clears the high-pass / limiter state.
- **Sensor I2C:** `PCF85063` RTC, `QMI8658` IMU (accel ±4 g + gyro ±512 dps, ~117 Hz ODR, polled
  at 20 Hz; die temperature for the top bar), `TCA9554` IO expander (driven by `Tca9554Latch`, never reset; see rule 20). EXIO6 is the
  power latch; EXIO5 resets both the LCD and touch.
- **microSD:** **1-bit SDMMC** on `CLK=GPIO41`, `CMD=GPIO39`, `D0=GPIO40`. `GPIO38` (the old
  SPI CS) is never configured, which fixed the `gpio: conflict found for GPIO[38]` warning.
  Mounted at `/sdcard`, `max_files = 8`.
- **Battery:** `GPIO4` (ADC1) with a ×3 divider.
- **Buttons:** `GPIO16` `PWR` (active low, pull-up): a short press (< 800 ms) toggles screen
  lock / wake (wake on press-down, lock on a debounced release), and a 2 s hold
  (`PWR_LONG_PRESS_MS`) drops the EXIO6 latch and shuts down (battery only; USB-C powers the
  board directly). Driven by `PwrHoldTracker` sampling the pin (rule 21), not by the driver's
  press-up / long-press / click events.
  `GPIO0` `BOOT`. Both buttons use iot_button power-save mode (GPIO interrupt + light-sleep
  wakeup, no 5 ms polling timer); see rule 17.
- **Memory:** 8 MB OPI PSRAM. Large buffers (the two 220 KB LVGL frames, cover art,
  visualizer, MP3 I/O, the `TamaCache` SD art, the 128 KB network stream `ByteRing`) and the
  music / decoder / `net_audio` / `online_audio` task stacks live in PSRAM. Internal SRAM
  holds only the two 11 KB QSPI DMA chunk buffers for the display.

### 0.2 Solved gotchas — do NOT regress
1. **No duplicate `self.screen.set_brightness`.** `McpServer::AddCommonTools()` already
   registers it whenever `GetBacklight()` is non-null. A second registration makes the server
   reject the whole tool list (`Duplicate tool names` → `ERROR` on screen). The display adopts
   the level that tool sets (`CyberdeckBacklight::TakeExternalLevel()`), saves it, and keeps the
   floor.
2. **Backlight floor.** The panel's LED driver shuts off below ~35 % duty, so the UI's
   `10–100 %` maps to `40–100 %` duty (`BACKLIGHT_MIN_DUTY_PERCENT 40`). `0 %` is used only for
   screen sleep, and sleep never overwrites the user's level.
3. **NVS persistence** is in namespace **`cyberdeck_cfg`** (not `"cyberdeck"`):
   - keys: `brightness` (default 75), `volume`, `timeout_s`, `wifi_on`, `bt_on`, `dnd`,
     `affection`, `mp3_repeat`, `mp3_viz`, `steps`, `steps_day` (yyyymmdd),
     `lock_voice` (LOCK VOICE WAKE, default off), `game_voice` (GAME VOICE WAKE, default off,
     PR #49; MCP only, not in the SD mirror)
   - the `[ TAMA ]` pet is a separate namespace **`tama`**, one versioned blob `pet`
     (`tama::PetState`, `kSaveMagic` "TMA1", `kSaveVersion` 8)
   - **microSD mirror** (PR #31, `save_mirror.*` + pure `save_format.*`): `/sdcard/save/
     settings.txt` (key=value + `crc=`) and `/sdcard/save/tama.sav` ("TMSV" + length +
     CRC-32 + the `PetState` blob). NVS stays primary. `RestoreAndStart()` runs in
     `LateInitialize()` right after the SD mount and **before** `AnyaBehaviorManager::Start`
     (which loads the pet + affection): settings only if `cyberdeck_cfg` didn't exist
     (`nvs_was_empty()`), the pet / RPG character when NVS has none **or only a brand-new
     one while the card holds progress** (`save_guard::PickSave`, rule 55;
     `TamaGame::SetSdFallback`, then saved to NVS). Writes go through the `save_mirror` task (core 0, prio 1): settings
     after each NVS flush, the pet after each NVS save but at most once a minute; never
     the blank engine before `TamaGame::loaded()`; `.tmp` + rename. PWR power-off calls
     `SaveMirror::FlushNow()` after `TamaGame::FlushNow()`.
   - the `[ RPG ]` save (RPG v2 PR B, rule 56) is its own namespace **`rpg`**,
     one blob `save` (`rpg::SaveData`, magic "RPG1", `rpg::kSaveVersion` 3, 320 bytes; the frozen
     Phase 4 blobs `legacy::SaveDataV1` 184 bytes and `SaveDataV2` 256 bytes migrate on load to a
     Novice in `hub_city`), mirrored to
     `/sdcard/save/rpg.sav` ("RPSV" frame, same CRC format). Restored from the card when NVS has
     none or only a brand-new Lv 1 Novice while the card holds progress (rule 55;
     `RpgGame::SetSdFallback`). Never inside `tama.sav`.
   - NVS keys are persistent API: do not rename them without a migration
4. **Ghost speech triggers:**
   - `ES7210` mic gain is `24 dB` (`AUDIO_INPUT_GAIN_DB`), not the 30 dB default.
   - There is a `350 ms` post-speaker echo-tail guard (`AUDIO_ECHO_TAIL_GUARD_MS`, via
     `AudioService::SetEchoTailGuardMs`).
   - The wake-word threshold is 30, set by `build.py --custom-wake-word-threshold`. Wake-word
     options must not go in board `config.json`; a unit test enforces this.
5. **`HENSHIN!` button stays removed** from the ANYA tab. The animation remains, triggered by a
   long press on the portrait or on the BOOT button.
6. **Battery estimate:**
   - each poll reads a 32-sample burst and takes a trimmed mean, then an EMA (α 0.15)
   - multi-point Li-Po curve: 4200 = 100 %, 4060 = 90, 3950 = 75, 3820 = 50, 3700 = 25,
     3550 = 10, 3250 = 0 %
   - the shown % moves at most 1 per poll
   - `⚡` comes from a sustained voltage rise, because the board has no VBUS / charger-status pin
7. **Startup order:** background tasks start only in `LateInitialize()`, after the UI and
   audio exist. Starting them in the board constructor caused the old 2-second boot loop.
   Hardware init must log errors instead of `ESP_ERROR_CHECK`-aborting.
8. **Compiler:** the build is `-Werror` with C++23:
   - cast `LV_PART_* | LV_STATE_*` to `lv_style_selector_t`
   - size `snprintf` buffers for the worst case (`-Wformat-truncation`)
   - `-Werror=frame-larger-than=1536`
   - no exceptions: MCP tools return error strings instead of throwing
9. **Audio arbitration:** anything that writes PCM straight to the codec (`SdVoice`,
   `MusicPlayer`) must:
   - yield while XiaoZhi is connecting / listening / speaking
   - call `AudioService::NotifyExternalOutput()`, so the 15 s power timer doesn't cut the
     speaker
10. **MP3 pipeline:**
    - Keep decoding off the I2S path: the decoder task (core 1, prio 6, PSRAM stack) fills a
      64 KB PSRAM `PcmRing`, and the writer task (core 1, prio 7, internal stack) drains it into
      the codec.
    - A single task doing read + decode + write stuttered: I2S DMA holds only ~60 ms.
    - Wake-word inference is paused while music is audible, via `Application::Schedule`, and
      restored on pause or stop.
    - Level and bands are atomics computed by the writer. The visualizer runs on its own 66 ms
      (15 FPS) LVGL timer, which is paused (`lv_timer_pause`) unless the MP3 tab is shown and
      the screen is awake (`UpdateMp3TimerLocked()`).
    - Never take the LVGL lock from audio tasks.
    - `PcmRing` is lock-free (SPSC atomics). The two tasks wake each other with task
      notifications instead of polling.
11. **Never sleep for less than one tick.** The tick is 100 Hz, so `pdMS_TO_TICKS(5)` is 0, and
    `vTaskDelay(0)` only yields to equal or higher priority. The writer's 5 ms underrun wait
    became a busy loop that starved the lower-priority decoder on the same core, and PLAY froze
    the device (fixed after `308ea98`). Use `Ticks(ms)` in `music_player.cc` (at least 1 tick).
    The writer's real-time guard measures written audio against wall-clock time since the
    stream started. Never measure it per write: that drifted and slept longer than the
    60 ms DMA, which caused dropouts.
12. **Speaker gain and limiter.** The board uses `CyberdeckAudioCodec`, a `BoxAudioCodec` with
    `pa_voltage = 3.3`, plus a 150 Hz 1st-order high-pass and then a peak limiter in
    `OutputData()`. The high-pass removes sub-bass the small speaker rattles / rasps on.
    - The stock 5.0 V made esp_codec_dev add +3.6 dB of ES8311 DAC gain, and loud TTS clipped.
    - The limiter ceiling is ~80 % of full scale.
    - Volume curve has a -3 dB ceiling: 70 % = -6 dB, 85 % = -4.5 dB, 100 % = -3 dB.
    - Keep the codec at 24 kHz. The ES7210 shares the TDM clock (AEC, wake word), so the music
      player resamples instead of changing the codec rate.
13. **Half duplex.** Device AEC means realtime listening, so the mic stays open while Anya
    speaks. `AudioService::SetMuteInputDuringPlayback(true)` feeds silence to the voice pipeline
    while the speaker plays and for the 350 ms tail after it. Without it, speaker leak caused
    false barge-in mid-sentence.
14. **Music vs. voice session.**
    - `Application::EndConversationAfterSpeech()` (MCP `self.music.play` / resume / next /
      prev) lets the confirmation TTS finish, then closes the session instead of reopening
      listening.
    - `EndConversationNow()` (the PLAY button) aborts the reply and goes idle at once.
    - The music player holds while the device isn't idle, so ending the session is what
      starts the music.
15. **TAMA pet architecture** (`tama_*`):
    - `tama_engine.*` + `tama_data.h` + `tama_art.*` + `tama_battle.*` + `tama_evo_rules.*` +
      `tama_tables.*` + `tama_vs_flow.*` + `tama_voice.*` (voice
      name matching for meals, snacks, furniture, rooms, places, NPCs, eggs, cups) are pure C++
      (no ESP-IDF / LVGL) and are host-tested by `scripts/tests/test_cyberdeck_tama.py`. Keep
      them that way.
    - Voice control (PR #24): `self.tama.care` (`action` + optional `item`: a meal / snack /
      place / partner name), `self.tama.select_egg` (`egg`, `restart` must be true to drop a
      living pet), `self.tama.shop_equip` (`list` / `buy` / `equip` / `unequip` on `room`,
      `wear`, `food`, `snack`; `item` is a name or a 1-based number). They all go through
      `TamaGame`, never the page. `get_status` adds `evolution`, `inventory`, `relationships`.
    - The simulation advances only in one-minute ticks (`TickMinute(minute_of_day)`, -1 when
      the clock is unknown); offline time is replayed from the saved RTC epoch by `CatchUpTo`
      (cap 7 days), minute by minute in order with each minute's local time of day, so bedtimes,
      decay and evolutions land as if the deck had stayed on. Rendering never changes game state.
    - The sim runs from `AnyaBehaviorManager`'s task whether the screen is on, locked or asleep;
      only the habitat timer pauses. `TamaGame::FlushNow()` saves (with the epoch caught up to
      now) on the 2 s PWR power-off and from an `esp_register_shutdown_handler` (`try_lock`: it
      must never block a restart).
    - **Sleep cycle** (`SleepWindowFor`): baby 20:00-07:00 + one 30 min nap after 60 min awake
      (a baby evolves only after its nap), teen 21:00-07:30, adult 22:00-08:00, night-owl adults
      (Neko-Runner, Viper-Byte, Chrono-Owl) 23:30-09:00. `PetState::sleep` is awake / night /
      nap. Night + lights off, or a nap = `resting()`: hunger / happiness / poop / dirty / neglect
      timers freeze. Night + lights on = `bedtime()`: alert, decay continues, one care mistake
      after `kLightsOnGraceMinutes` (once a night). Day care turns the lights off at bedtime.
      Morning turns the lights back on. Evolutions wait until awake. Feed / snack / play /
      explore / mate fail while asleep; cleaning works; `Pet()` returns ok without a hop.
      Sleep art (`CloseEyes`, `DrawBed`, `DrawZzzIcon`, `NightTint`) is render-side only, so
      `tools/tama_assets.py` has no port of it.
    - `CatchUpTo(..., CatchUpReport*)`: catch-ups of >= 10 min are logged on the habitat and
      kept for `self.tama.get_status.offline_catch_up`.
    - `TamaGame` owns the engine behind a mutex. It is ticked once a second from
      `AnyaBehaviorManager::TickSecond` (steps → credits) and saves NVS from that task. Actions
      go through `TamaGame::Do()`. It never touches LVGL.
    - `PetState` is saved as a raw blob: any layout change must bump `kSaveVersion` (an old
      blob then starts a new egg instead of loading garbage).
    - `TamaPage` composites the 400 × 116 habitat into PSRAM at 8 FPS. Its LVGL timer is paused
      unless the TAMA tab is shown and the screen is awake (`UpdateMp3TimerLocked()`, which
      handles both page timers). Don't rebuild the panel inside a panel button's own click.
    - `tools/tama_assets.py` parses the `kSpecies` table in `tama_data.h`: keep one
      `{"Name", Shape::kX, features, 0xBODY, 0xACCENT, 0xEYE}` entry per line (140 rows:
      7 lines x 20 slots). It
      also parses the food icon op table `kFoodArt` in `tama_art.cc` (one op per
      line), and its chibi `draw_pet` is a line-by-line port of `DrawPet`: change
      both together. A unit test checks the SD output is pixel-identical.
    - Backgrounds (10 rooms) must stay unchanged. No head wearables / accessories since PR #42
      (rule 32): the old ids are mapped to house furniture on load.
    - Save v2 (`kSaveVersion 2`): 10 meals + 10 snacks. `PetStateT<foods, snacks>`
      describes the frozen v1 / v2 layouts; `Engine::Load` migrates v1 (copy fields, never
      memcpy across the 8-byte `last_epoch`, whose padding differs).
    - Save v3 (`kSaveVersion 3`): `struct PetState : PetStateV2` adds the sleep fields after
      the POD base, so a v2 blob is exactly the base (`Load` dispatches on the blob size).
      Add future fields the same way (a new struct deriving from the previous one), never
      inside `PetStateT`.
    - Save v4 (`kSaveVersion 4`): the v3 struct is frozen as `PetStateV3`; `struct PetState :
      PetStateV3` adds the Stage I-VI / battle fields (rule 22). `Load` copies an older blob's
      bytes, then `InitV4()` sets every v4 field: never set v4 defaults before the copy (the
      compiler may put the first v4 fields in the v3 base's tail padding).
    - Save v5 (`kSaveVersion 5`, PR #35): the v4 struct is frozen as `PetStateV4`; `struct
      PetState : PetStateV4` adds `dp`, `areas_cleared`, `adv_area` / `adv_wave`,
      `trophy_bits`, `reserved7` (rule 25). Same rule: copy, then `InitV5()` (full DP, legacy
      per-cup trophies become trophy-id bits). The SD mirror goes through the same `Load`.
    - Save v6 (`kSaveVersion 6`, PR #37): the v5 struct is frozen as `PetStateV5`; `struct
      PetState : PetStateV5` adds `bg_auto`, `acc_owned`, `meal_inv2[8]`, `snack_inv2[6]`,
      `supp_inv[6]` (rule 27). Copy, then `InitV6()` (AUTO on only if the room was the
      default one). `Load` clamps an unowned furniture piece / room back to none / room 0 (rule 32).
    - Save v7 (`kSaveVersion 7`, PR #38): the v6 struct is frozen as `PetStateV6`; `struct
      PetState : PetStateV6` adds `earn_day`, `earn_today[earn::kSources]`, `earn_total`,
      `step_ms_paid`, `reserved10[3]` (rule 28). Copy, then `InitV7()` (counters 0,
      `step_ms_paid` = today's steps / 500, so an update never pays today's milestones twice).
    - Save v8 (`kSaveVersion 8`, PR #41): the v7 struct is frozen as `PetStateV7`
      (`earn_today[earn::kV7Sources]`, 9 sources, byte for byte as PR #40 wrote it); `struct
      PetState : PetStateV7` adds `earn_explore` (the `earn::kExplore` counter, so the v7
      array never grows), `outing`, `outing_dest`, `outing_steps`, `outing_min`,
      `reserved11` (rule 31). `explore_cd` is reused as the trip's minutes left. Copy, then
      `InitV8()` (no trip; an old cooldown is dropped). NVS and the SD `tama.sav` both go
      through `Load`; a test loads a v7-sized blob both ways with zero field loss. PR #42 keeps
      v8: the accessory / wearable fields now hold furniture (rule 32).
    - **WAKE** (PR #31): `Engine::WakeUp()` always adds 1 to the stage's `disturb` (the
      evo_rules counter; no cooldown for an explicit WAKE), sets awake; at night lights on +
      `wake_left = kWokenMinutes` 30 (then it falls asleep again); a cut nap sets `napped`.
      `wake_left` reuses the old `reserved4` bytes (uint16 + uint16 `reserved5`), so no
      save version bump. UI: the habitat light button (bulb / moon / amber sun) and
      `WAKE UP` rows; voice `self.tama.care action=wake`.
    - **Icon bar** (PR #31): pixel icons from `ui_icons.h` (pure, 12 x 12, host-tested),
      rendered once per (icon, colour) into PSRAM ARGB8888 (`TamaPage::IconDsc`, 24 x 24).
      Icon order = `tama::Screen`. No text labels (fallback only without PSRAM).
      Since PR #33: 42 x 34 tiles at y 116, 1 px ext click (44 px columns meet, never
      overlap), no gesture bubble / scroll chain (rule 24).
    - Tap-to-pet: `TamaGame::PetTap()` (18 s happiness cooldown); the page always
      hops + shows a heart, and the chirp callback is set by `CyberdeckDisplay`
      (idle, no music / clip, DND off).
16. **UI performance rules** (`config.h` "UI cadence"; host-tested flush, see PRs #18 / #19):
    - **LVGL tick 5 ms** (`LVGL_TICK_PERIOD_MS`, esp_lvgl_port `timer_period_ms`). The old
      50 ms tick quantized every LVGL timer (touch reads, refresh) to 50 ms: that was most of
      the input lag. Display refresh timer 10 ms, touch read timer 10 ms (100 Hz).
    - Touch scroll physics: `scroll_limit 3`, `scroll_throw 11` on the touch indev (longer
      flick coasting on the 172 px height).
    - LVGL task: priority 3, pinned to core 1 (above `anya_behavior` 2 / `battery_poll` 1,
      below `audio_output` 4 and the music tasks 6 / 7; `audio_input` + AFE are on core 0).
    - **Flush pipeline:** FULL render into two 640 × 172 PSRAM frames (`lv_draw_buf_init`
      with landscape shape: `lv_display_set_buffers()` would size them for the unrotated
      172 × 640 panel). `FlushCallback` hands the frame to the `lcd_flush` task (**core 0**,
      `LVGL_FLUSH_TASK_CORE`, priority 4, so rotating / sending frame N runs in parallel with
      LVGL rendering frame N + 1 on core 1) and returns; `FlushWaitCallback` blocks on a semaphore (no busy-wait).
      The task rotates + byte-swaps 32-row chunks straight into two internal DMA buffers
      (ping-pong, a counting semaphore of 2 fed by `on_color_trans_done`). `RotateChunk` handles
      two source rows per pass and writes paired `uint32_t` stores (2 pixels per store). Never
      swap or write LVGL's buffer in place.
    - **Do not use DIRECT render mode:** LVGL 9.5 leaves stale scrollbar pixels there (a
      host test showed it). The panel needs whole frames anyway (RAMWR at row 0, then RAMWRC).
    - QSPI stays at 40 MHz (Waveshare's V2 demo / stock board value; ~11 ms per frame).
    - **No flash or SD I/O in LVGL callbacks:**
      - `CyberdeckSettings` setters only update memory; NVS is written 500 ms after the last
        change, in one commit, on the esp_timer task (`FlushNow()` on PWR power-off and from
        an `esp_register_shutdown_handler` before any `esp_restart()`). ANYA affection goes
        through `SetAffection()` the same way.
      - The volume slider updates its label at once, previews at most 15 Hz and applies the
        ES8311 write on the main loop (`QueueVolume` → `BoxAudioCodec::ApplyOutputVolume`, no
        NVS); release commits via `SetOutputVolume`.
      - `TamaCache` loads all optional `/sdcard/tama/` art (pets, rooms, food; no `wear/` since PR #42)
        into PSRAM in a background task after the SD mount; `TamaPage` only `memcpy`s from it
        (procedural art until it is ready, then it swaps). `TamaPage::Build()` runs before
        the SD card is mounted, so it must never read the card itself.
    - The TAMA habitat timer is paused while a sub-menu list scrolls (`LV_EVENT_SCROLL_BEGIN`
      → `SCROLL_END`, with `PollScroll()` as a safety net), via `UpdateTamaTimerLocked()`.
    - **TAMA list rows** (`FastRow()` in `tama_page.cc`): no theme style
      (`lv_obj_remove_style_all`), opaque `kBg` fill, 1 px border, radius 3, no shadow /
      outline, `anim_duration 0`. Rows drop `CLICK_FOCUSABLE` / `SCROLL_ON_FOCUS` /
      `SCROLLABLE` and keep `SCROLL_CHAIN` + `GESTURE_BUBBLE`, so a drag that starts on a row
      scrolls the list. The pressed state changes only border + text colour (no fill change).
      Bars and their segments are not clickable. The list has no `SCROLL_ELASTIC`.
    - Menu food icons are pre-composited onto `kBg` as plain `LV_COLOR_FORMAT_RGB565` (no
      colour key, no alpha, no scaling), so LVGL blits them with plain copies.
    - **Deferred top bar:** while a finger is down or anything scrolls (`ui_busy_`, set by
      `RefreshUiBusyLocked()` from the UI tick and the TAMA scroll hook), `UpdateStatusBar`
      only sets `status_deferred_`, and the 1 s temperature / step refresh waits. Both run
      on the first UI tick after the finger lifts. The same deferral applies while the screen
      is locked.
17. **Screen-lock power** (`config.h` "Screen lock power", `cyberdeck_power.*`, PR #21):
    - **Auto-lock runs in every state** (PR #31): only `cyberdeck::StateHoldsScreenAwake()`
      (`screen_policy.h`, host-tested: connecting / listening / speaking / upgrading) or an
      SD clip resets the inactivity timer. Starting, Wi-Fi configuring (pairing),
      activating and errors must not, or the screen never locks before Wi-Fi is set up.
    - **Intentional wakes only:** PWR press, a **double tap**, or the wake word **only with
      LOCK VOICE WAKE on**. Double tap (`DoubleTapDetector` in `lock_gesture.h`, host-tested,
      PR #22): a tap counts **on release**; the second tap's release within
      `LOCK_DOUBLE_TAP_MS` 500 ms of the first's, press points ≤ `LOCK_DOUBLE_TAP_PX` 45 px
      apart (LVGL landscape coordinates for both, so no rotation mismatch); a re-press within
      `LOCK_TAP_DEBOUNCE_MS` 50 ms of a release is the same touch (a one-sample dropout of the
      controller can't split one tap into two or eat the second); a touch held longer than
      `LOCK_TAP_MAX_HOLD_MS` 800 ms isn't a tap. Both taps are swallowed by `wake_catcher_`.
      The serial log shows `Lock: first tap at (x, y)` / `Lock: second tap ... unlock`. A single tap does nothing. Pick-up never wakes or
      reacts while locked (its HAPPY / +1 AFF / greeting only run when awake). Automatic
      events (low battery, `[IDLE_BORED]`, dizzy, listening) call `NudgeScreen()`, which only
      restarts an awake screen's timeout; idle escalation doesn't run while locked.
    - **Never put the AXS15231B to sleep: `LCD_SLEEP_ON_LOCK` stays 0.** PR #21's
      `DISPOFF` + `SLPIN` on lock broke the panel's charge pump: a PWR wake showed a
      distorted image that faded to black until a reboot. The same chip runs the touch
      digitizer, so it also stopped the double tap. Lock only turns the backlight off;
      the controller keeps its state and draws nothing because LVGL sends no frames.
    - **Lock (`EnterSleep`, LVGL lock held):** cancel a pending wake backlight (under
      `g_panel_mutex`) → backlight 0 → pause the UI tick, LVGL's anim timer and the display
      refresh timer → touch read 80 ms (`LOCK_TOUCH_READ_MS`, 12.5 Hz; rule 20) →
      `lvgl_port_stop()` + `lv_timer_enable(true)` (stops the port's 5 ms tick esp_timer;
      LVGL time comes from `lv_tick_set_cb(esp_timer_get_time)`, set at construction) →
      `CyberdeckPower::SetScreenAwake(false)`. No flush-task work happens while locked (no
      frames).
    - **Wake (`ExitSleepLocked`):** PM awake lock first → `lvgl_port_resume()` → timers
      resume and the whole screen is invalidated → the flush task sends that fresh frame and
      only then turns the backlight back on (`g_wake_level`, applied in `SendFrameGuarded`
      under `g_panel_mutex`), fading to the saved brightness. If no frame arrives within
      `LOCK_WAKE_BACKLIGHT_MS` 300 ms, `OnSleepCheck` lights it anyway. Brightness changes
      during that window cancel the pending level. (The `SLPOUT` / `DISPON` path is only
      compiled with `LCD_SLEEP_ON_LOCK 1`.)
    - **esp_pm:** `CONFIG_PM_ENABLE` + `CONFIG_FREERTOS_USE_TICKLESS_IDLE` (board
      `config.json`), DFS 240..40 MHz with automatic light sleep, configured in
      `LateInitialize()`. Locks: `deck_awake` (CPU_FREQ_MAX) while the screen is awake,
      released 1 s after locking (after the backlight fade, whose LEDC PWM runs from APB);
      `deck_audio` (CPU_FREQ_MAX + NO_LIGHT_SLEEP) while music is audible, an SD clip plays,
      a voice session runs (connecting / listening / speaking) or the wake word runs locked.
      `MusicPlayer`'s writer calls `CyberdeckPower::Update()` when audibility changes;
      everything else is re-evaluated every 500 ms from `OnSleepCheck`. MP3 keeps full
      quality while locked; panel, backlight and VIZ stay off.
    - **LOCK VOICE WAKE** (SET tab, `lock_voice`, default **off**): off + locked + idle →
      the wake word is "parked" (`EnableWakeWordDetection(false)` on the main task), then
      `AudioService::PowerDownIdleAudio()` closes the ES7210 and ES8311 at once (rule 20). Waking
      restores it (unless music is audible: `MusicPlayer` keeps its own pause and skips its
      restore while parked). On: the wake word and ES7210 keep running and Wi-Fi uses
      `MIN_MODEM` (`CyberdeckBoard::SetPowerSaveLevel` maps the app's idle `LOW_POWER`);
      otherwise idle is `MAX_MODEM`.
    - **Locked background work:** `anya_behavior` loops at 1 Hz (`LOCK_TICK_MS`, PR #47; was
      2 Hz); the QMI8658 runs accel-only at 31.25 Hz into its FIFO, drained every 3 s
      (`LOCK_FIFO_DRAIN_MS`) into a `StepDetector` (rules 20, 36). If the FIFO can't be set up, the software `StepDetector`
      keeps polling at 20 Hz (accel only). No temperature reads.
      TAMA ticks once a minute and saves every 15 min (`TamaGame::SetLowPower`); evolutions
      and power-off still save at once.
18. **Boot screen and voice sessions** (PR #23, from the PR #22 device test: black screen after
    a flash / boot with audio working; the session dropping to idle right after the wake
    greeting):
    - **Boot display:** the screen always starts unlocked (`StartBootBacklight()` sets
      `asleep_ = false` and restarts the auto-timeout). The backlight comes on with the
      saved brightness (clamped 10..100 %, so never 0; the 40 % duty floor applies) right
      after the **first boot frame** reaches the panel (`g_boot_level`, applied in
      `SendFrameGuarded`), or after `LCD_BOOT_BACKLIGHT_MS` 1.5 s from an esp_timer if no
      frame came. It never uses the lock-wake path (`g_wake_level`). LVGL's tick, refresh
      timer and the core 0 flush task run from startup; only `EnterSleep` stops them.
    - **Panel init:** EXIO5 hardware reset (stock timing) → `esp_lcd_panel_reset()`
      (SWRESET + 120 ms: after `esp_restart()` / a reflash the panel keeps its power) →
      `esp_lcd_panel_init()` (SLPOUT 150 ms, DISPON 100 ms). Errors are logged, not fatal.
    - **PWR glitches:** a press-down counts only if GPIO16 reads low; a lone release (e.g.
      from the power-save GPIO wakeup at boot) never locks. Since PR #27 the driver's
      press-up isn't used at all (rule 21).
    - **Wi-Fi during a voice session:** `CyberdeckBoard::SetPowerSaveLevel` forces
      `PERFORMANCE` (`WIFI_PS_NONE`) while the state is connecting / listening / speaking
      and the audio channel is open, whatever is asked. Modem sleep dropped uplink audio
      and the MQTT+UDP probe's pongs, and the server closed the session. The application
      sets `PERFORMANCE` before opening the channel (wake word or TALK) and `LOW_POWER`
      once it closes (then MIN_MODEM locked with LOCK VOICE WAKE, else MAX_MODEM).
    - **Every return to idle is logged with its reason:** `Application::GoIdle(reason)`
      (`<state> -> idle: <reason>`) is the only place that sets idle in `application.cc`
      (a unit test checks this).
    - **Early-close reopen:** if the channel closes while **listening** within 6 s of
      entering one of the first two listening turns after a wake word (the greeting's
      follow-up), and the session wasn't ended on purpose (TALK, StopListening, local
      media) or by an error, it is reopened **once** (`TryReopenAfterEarlyClose`,
      listening → connecting is allowed for this) and listening continues; the log says
      `Channel closed N ms into listening turn T: reopening`. A close while speaking is
      never reopened (the server may be ending the conversation).
    - The 350 ms echo-tail guard, half-duplex mute and 24 dB mic gain are unchanged: the
      ES7210 keeps running through the greeting (realtime listening with device AEC).
19. **Online audio** (PR #24; `stream_util.*`, `net_stream.*`, `online_audio.*`; DJ mode removed in PR #58):
    - Streams use the SD pipeline (decoder core 1 prio 6 → `PcmRing` → writer core 1 prio 7,
      24 kHz, high-pass + limiter, voice-chat holds). The network is on **core 0**: the
      `net_audio` fetch task (prio 4) fills a 128 KB PSRAM SPSC `ByteRing`, and the
      `online_audio` lookup worker (prio 2) runs searches. Neither ever takes the LVGL lock;
      MCP tools and UI buttons only queue work and return.
    - Formats: MP3 and AAC / AAC+ ADTS (`esp_audio_codec`), chunked or not, `.m3u` / `.pls`,
      redirects, ICY metadata. No HLS, MP4 / M4A, Ogg or FLAC.
    - `stream_util.*` (URL / ICY / playlist / RSS / JSON pick / music-API URL builders, the
      station table) is pure C++, host-tested by `test_cyberdeck_stream.py`
      (which also fails on any `lrclib` reference). Keep it that way.
    - No music API is built in: the user sets it (`self.audio.set_music_api` or
      `/sdcard/music_api.txt`), stored in `cyberdeck_cfg` as `music_api`, `music_api_t`,
      `music_src`. The SET tab has no editor for it.
    - **No DJ mode (PR #58):** `self.audio.start_dj_session` / `stop_dj_session`, the
      `[DJ_*]` cues, `DjCue` / `DjPrompt`, the DJ "next" branch and `get_status.mp3.dj_mode`
      are gone. `MusicPlayer::ArmVoiceGate` / `ShouldHold` stay (unused gate, untouched).
      The `online_audio` worker blocks on its queue (no 1 s DJ poll).
    - **Music tool routing (PR #58):** `self.music.play` is the default for "play music /
      播放音乐" (its description says so); `self.audio.play_music` is only for an explicit
      "stream online" and, with no Music API configured, plays the microSD library
      (`PlaySdMusic(query, 0, any_track=true)`: a matching track, else resume / the first
      track, `source: microsd`). Before, it returned an error and the assistant gave up.
    - MCP registration is split into `noinline` functions (`RegisterMusicTools`,
      `RegisterTamaTools` / `RegisterTamaShopTools`, `RegisterAudioTools`): each big
      `PropertyList` set needs its own frame under `-Werror=frame-larger-than=1536`.
    - ANYA tab (same PR): the boredom bar is gone; mood is a bordered badge; the subtitle is a
      482 px `LONG_WRAP` label in a scroll container that auto-scrolls when it overflows.
      Since PR #31 the mood badge's height is the font line height + 2 and the subtitle box
      starts 4 px under it (`chat_y`), ending above TALK: never overlap the header again.
    - **Stream fixes (PR #26, from the PR #24 device test: some stations broke up):**
      - **Wi-Fi PS_NONE while a stream plays:** `CyberdeckPower::Update()` sets
        `net_streaming()` (streaming + state playing, voice-chat holds included) and
        re-applies the idle level on every change; `CyberdeckBoard::SetPowerSaveLevel` then
        forces `PERFORMANCE`, like a voice session. Pausing or stopping restores the idle
        level (MAX_MODEM, or MIN_MODEM locked with LOCK VOICE WAKE).
      - **Buffering:** 128 KB `ByteRing` (`kStreamRingBytes`); decoding starts after 24 KB
        for live radio too (`kLivePrebuffer`, was 16 KB) and again after an underrun.
      - **Light streams:** Radio Browser searches ask for `bitrateMax=128` first (uncapped
        only if nothing playable comes back; `hidebroken=true` drops failed checks), and
        `PickRadioBrowser()` ranks <= 128 kbit/s, then unknown, then higher bitrates before
        votes. The 21 presets are all <= 128 kbit/s: Nightride FM / Chillsynth (320 only),
        KCRW (192+), Hit FM (no playable stream) and "Era" (matched another station) were
        replaced. A unit test fails on a Nightride preset or a table that isn't 21 rows.
      - **MP3 tab:** no DJ button; its slot is **SD CARD**
        (`OnlineAudio::ExitToSd()`): stops the stream (`MusicPlayer::ExitStream`,
        `kExitStream` → `CloseTrack` + `Scan`), clears the online queue and bumps `epoch_`,
        so lookups queued or in flight never start a stream afterwards (`Cancelled()` in
        `Handle` / `PlayItem`). The SD playlist is left stopped. Since PR #31 RADIO and SD
        CARD are 60 x 44 icon buttons (`ui_icons::kRadio` / `kSdCard`); the active source
        is filled (`UpdateSourceButtons`: RADIO while streaming or the list is open, else
        SD). Before PR #31 SD CARD was lit while a
        stream plays.

20. **Battery fixes** (PR #25, from a 6 h locked drain test on battery, Wi-Fi off, LOCK VOICE
    WAKE off: ~70 mA; RESET on battery powered the board off; 0 steps while locked):
    - **Power latch:** the stock `esp_io_expander_tca9554` driver "resets" the chip on
      create (direction register 0xFF = all inputs). The TCA9554 isn't reset by the RESET
      button or `esp_restart()`, so EXIO6 was still holding the power, and that write
      released it. `Tca9554Latch` (`tca9554_latch.*`, pure `PlanBoot()` host-tested) is the
      board's first step after the I2C bus: it reads the live output / direction registers,
      writes the output latch (EXIO5/6/7 high, EXIO1 low) **before** the direction, and only
      ever adds output bits. Never use `esp_io_expander_new_i2c_tca9554` /
      `esp_io_expander_reset` on this board (a unit test checks).
    - **Audio while locked:** an enabled I2S channel holds the I2S driver's PM lock (no
      light sleep). The ES7210 / ES8311 used to close only after AudioService's 15 s timers;
      now `CyberdeckPower::Update()` calls `AudioService::PowerDownIdleAudio()` (main task)
      once the wake word is parked and nothing plays: closing both codec devices powers
      them down and disables both I2S channels.
    - **PM diagnostics:** `CyberdeckPower` logs a state line plus `esp_pm_dump_locks()` 3 s,
      20 s and 60 s after each lock (3 / 10 / 60 / 600 s since PR #50, rule 39). Expected locked + idle: `deck_awake` / `deck_audio`
      free, mic and speaker closed, no I2S lock.
    - **Touch while locked:** 80 ms (`LOCK_TOUCH_READ_MS`, 12.5 Hz) so the idle gaps are
      longer than tickless idle's 30 ms entry threshold. A touch shorter than 80 ms may be
      missed; a host test checks normal double taps unlock at every poll phase. No touch
      INT GPIO is used.
    - **Locked steps:** the chip's own pedometer (CTRL9 0x0D) stayed at 0 on the device, so
      it is gone. `Qmi8658::EnterLowPower()` puts the accelerometer alone into the
      128-sample FIFO (stream mode), and `AnyaBehaviorManager::DrainStepFifo()` reads it
      (`CTRL9` 0x05 request, chunked reads of `FIFO_DATA`) and feeds every sample to a
      `StepDetector`. PR #25: 62.5 Hz (16 ms) drained every second; **since PR #47: 31.25 Hz
      (32 ms, CTRL2 0x18) drained every 3 s, low-pass alpha 0.65** (rule 36). A 10 Hz poll would
      miss most steps (the detector needs >= 20 Hz samples; a host test checks >= 95 % at
      62.5 Hz).

21. **PWR hold state machine** (PR #27, from the PR #26 device test: holding PWR locked the
    screen mid-hold; a 2 s hold sometimes reset the board instead of powering off):
    - `PwrHoldTracker` (`pwr_hold.h`, pure C++, host-tested by `test_cyberdeck_pwr.py`).
      iot_button only delivers press-down (pin must read low); that starts a 20 ms
      (`PWR_SAMPLE_MS`) esp_timer that samples GPIO16 until the press ends. **Never go back
      to `OnPressUp` / `OnLongPress`:** in power-save (interrupt) mode a contact bounce
      during a hold produced a press-up, which locked and restarted the long-press timing.
    - A release counts only after 60 ms (`PWR_RELEASE_DEBOUNCE_MS`) of continuous "high";
      shorter gaps are glitches and the press keeps its start time. The hold length is
      measured to the first high sample. **< 800 ms (`PWR_CLICK_MAX_MS`) → lock** (or
      nothing if this press woke the screen); longer → nothing.
    - 1.2 s (`PWR_HOLD_CUE_MS`) with the screen awake → `"Hold to power off..."`
      notification. 2 s still held → `StartPowerOff()`: `shutting_down_` (atomic, every
      later PWR event ignored), then a `pwr_off` task (6 KB stack, not the timer / button
      callback): EXIO1 (backlight enable) low + backlight 0 → `CyberdeckSettings::FlushNow()`
      → `TamaGame::FlushNow()` → `g_pwr_off_magic` (RTC no-init) → EXIO6 driven low every
      20 ms until PWR has been released for 3 s (`PWR_OFF_GRACE_MS`). The held button
      itself powers the board, so it only switches off on release; still running after the
      grace = USB-C: EXIO6 / backlight restored, PWR re-armed.
    - **Boot during a power-off:** a reset while the rail decays (brown-out) used to boot and
      re-latch EXIO6. `InitializeTca9554()` checks `g_pwr_off_magic` + GPIO16 low (pull-up
      set first): then `Tca9554Latch` starts with EXIO6 low and the same release loop runs.
      Power loss clears the magic, so a normal power-on press is unaffected.
    - Arming is unchanged: the press that switched the board on must be released (60 ms
      debounce) before PWR can lock or power off.

22. **TAMA Stages I-VI, training, battles, stadium, SD pose frames** (PR #28):
    - **Original characters only.** No names, rosters, evolution charts or art from any
      commercial virtual-pet / monster franchise in the repository, and no third-party sprite
      sheets committed. Mechanics are genre-level. `tools/convert_tama_sprites.py` is generic
      (auto-detected magenta grid + a user row map); users convert their own art locally.
    - **Species layout:** `kEggTypes 7` (`kEggNames`, ids `egg1`..`egg7`), `kLocalSpecies 20`.
      Slots 0-12 keep the old layout (0 egg, 1 Stage I, 2-4 Stage III, 5-12 Stage IV) so old
      saves and old `/sdcard/tama/pet/pet_<egg>_<nn>.bin` stay valid; appended: 13 Stage II,
      14-16 Stage V, 17-18 Stage VI, 19 Super. Lines 0-1 slots 0-12 are the original 26
      characters (unchanged rows). `Stage` is ordered (`kEgg, kBaby, kBaby2, kTeen, kAdult,
      kPerfect, kUltimate, kSuper`): use `AtLeast(stage, Stage::kAdult)`, never `== kAdult`,
      for "adult or later" (explore, mate).
    - **Evolution** (`Engine::NextLocal` / `TryEvolve`, durations `StageMinutes`): I -> II ->
      III by `TeenFor(CareScore)` -> IV by `AdultFor(score, active)` (active = 3,000 steps or
      12 trainings) -> V `PerfectFor` -> VI `UltimateFor` -> Super. `CareScore = cm +
      overfeeds/3 + disturb/2` (overfeed: feeding a full pet; disturbance: an action refused
      because it sleeps, at most every 10 min). From IV: needs 10 / 15 / 20 battles in the
      stage (VI also a Mega Masters trophy), then `WinChancePercent` on the lifetime record
      (>= 80 % 100, 60-79 50, 40-59 25, else 0); a failed roll sets `evo_wait` 12 h. Babies
      (I and II) use the baby decay rates and the 20:00-07:00 bedtime; only Stage I naps.
    - **Battle resolver** `tama_battle.*`: replaced by the attribute / accuracy model in
      PR #35 (rule 25). Deterministic xorshift (seeded by the caller); `AutoResolve` /
      `AutoGauge` for voice battles.
    - **Engine API:** `Train(hits)` (no cooldown since PR #33, rule 24; >= 2 hits = effort heart, max 4; Stage
      III+ may set `pending_foe`: 15 % + steps_today/200, max 50 %), `WildFoe()`,
      `CanBattle()`, `RecordBattle(foe, won, kind)` (XP, credits, Field Guide bits, cup
      progress / rewards), `StartCup` / `QuitCup` / `cup_foe` (cup foes stored in the save),
      `minutes_to_next_stage`, `evolution_gate`. Cups (`kCupTable`): Rookie II+ (III+ before
      PR #36) 3 rounds,
      Champion IV+ 3, Ultimate V+ 4, Mega Masters VI+ 4; rewards 150 / 300 / 500 / 1000 CR
      + furniture Mini Arcade / room 7 / Retro TV / room 9 + Bookshelf (PR #42; were wearables).
    - **Page:** 9th icon `VS` (icons 44 px). Training / battles are render-side state in
      `TamaPage` (gauge, projectiles, flashes, dodges, damage digits, HP pips drawn into the
      habitat frame); the result goes through `TamaGame::Do(RecordBattle / Train)`. While one
      runs the page timer is 40 ms (`period_ms()`, re-timed by `CyberdeckDisplay::OnTamaTick`),
      else 125 ms. Pre-checks use a throwaway `EngineCopy()`. A battle never rebuilds the
      panel inside a row's click (`panel_dirty_`).
    - **SD pose frames:** `/sdcard/tama_sprites/<egg<E>_<NN>>/<pose>.bin` (18 poses since PR #39, 32 x 32
      TMA1). `TamaCache::RequestSprites(slot, species)` (slot 0 pet, 1 foe) loads them on a
      short-lived background task (atomics `sprite_want_` / `sprite_have_`, -2 while
      writing); `sprite()` returns nullptr until loaded. Requests before the SD mount are
      served at the end of the preload. Missing poses fall back to idle, then to the built-in
      art. Since PR #37 (rule 27) sick / injured pets use their SD frames too, picked by
      `pose::PickPetPose` (`sprite_pose.h`): `hurt_0` / `hurt_1` → optional `sick_0` /
      `sick_1` → idle + distress tint / wobble → built-in art only with no SD frames.
    - **Battle projectiles** (PR #29): optional `/sdcard/tama_sprites/fx/shot_00..43.bin`
      (16 x 16, `kShots 44`, `kShotSize 16`) are cached with the preload; a species folder's
      `shot.bin` is loaded with its frame set (slot 0 / 1). `TamaCache::shot(slot, species)`
      returns the override, else `fx/shot_<ShotFor(egg, local)>` (Stage I-II: 0, the bubble;
      III+: `(egg * 5 + local) % 43 + 1`, pure, host-tested), else nullptr: the procedural orb.
      `TintShot` paints dark pixels in the attacker's accent (CRITICAL: 3x, white / pink
      flicker); the foe's shot is mirrored. `tools/convert_tama_fx.py` (tile-colour grid
      detection, native icon grid, exact integer upscale) makes the set from the user's own
      sheet. No icon sheet is committed.
    - **SD evolution rules** (PR #30): optional `/sdcard/tama_sprites/evo_rules.txt`, CSV
      `egg(1-7),from_local,to_local,min_cm,max_cm,min_train,max_train,min_overfeed,max_overfeed,
      min_disturb,max_disturb,min_battles` (-1 = no limit; `#` comments). `tama_evo_rules.*`
      (pure, host-tested) parses it; `TamaCache::LoadEvoRules()` reads it once in the preload
      and `TamaGame::LoadEvoRules()` publishes an immutable `EvoRules` table (never freed:
      `EngineCopy()` copies keep the pointer). `Engine::matched_rule()` = first rule for
      (egg, local) whose per-stage `stage_cm` / `trainings` / `overfeeds` / `disturb` limits hold
      and `stage_battles >= (min_battles >= 0 ? min_battles : DefaultBattles(stage))`. A match
      picks `NextLocal` and replaces the battle gate (VI still needs the Mega Masters trophy;
      the win-ratio roll is unchanged); no match = the built-in `TeenFor` / `AdultFor` /
      `PerfectFor` / `UltimateFor`. `to_local` must be a later stage (no loops). No save change.
    - **Voice:** `self.tama.train` (`fight`), `self.tama.battle_wild`, `self.tama.colosseum`
      (`cup`), registered in `RegisterTamaBattleTools` (noinline). `select_egg` takes
      `egg_1`..`egg_7` or a name word. `get_status` adds `species_id`, `stage_number`,
      `attribute`, `cm`, `trainings`, `effort`, `battles`, `wins`, `win_ratio`, `xp`,
      `encounters`, `trophies`, `field_guide` (built in the noinline `AddBattleJson`).

23. **Device fixes (PR #32)**, from the PR #31 device test:
    - **ANYA mood badge:** `LV_LABEL_LONG_SCROLL` (back and forth with end pauses) at
      `MOOD_SCROLL_PX_PER_S` 14, height `LV_SIZE_CONTENT` (`badge_h` is its laid-out height,
      never shorter than the text, so no vertical scroll), and each mood is held at least
      `MOOD_BADGE_DWELL_MS` 1.5 s (`mood_changed_us_`). Subtitle glide: 2.5 s delay, 80 ms/px
      (`SUBTITLE_SCROLL_*`, ease in-out); it was 1.8 s / 40 ms/px.
    - **Wi-Fi OFF** (`ApplyWifi(false)`): stop `connect_timer_` (its timeout opened the portal),
      `StopConfigAp()` if pairing, `in_config_mode_ = false`, `StopStation()`, notification.
      ON: `TryWifiConnect()` (reconnect, or the portal again with no saved SSID).
      `CyberdeckBoard::GetNetworkStateIcon()` returns `""` (no icon) while Wi-Fi is off in
      [ SET ] or the network never started.
    - **SD frame-set facing** (`sprite_facing.h`, pure, host-tested): each
      `/sdcard/tama_sprites/<id>/facing.txt` (`left` / `right`), else the root
      `facing.txt`, else **left** (pre-PR #32 conversions kept the sheet's direction, and
      vpet sheets face left). `TamaCache::sprite_faces_left(slot, species)`; `PetFrame` /
      `FoeFrame` set `pet_art_left_` / `foe_art_left_` (built-in art = right / front). Blits
      use `MirrorFor(want_left, art_left)`: habitat `face_left_` (the food side), battle pet
      right, foe left. Sleep frames are unchanged. The converter's `--face`
      default is now `left` and it writes `facing.txt` = `right` into every folder.
    - **TAMA sounds:** `TamaPage::SetSfx(std::function<void(Sfx)>)` (`kPet`, `kButton`,
      `kAlert` on the `!` rising edge, `kHit`, `kWin`, `kLose`) replaced the tap-only chirp.
      `CyberdeckDisplay` plays them when `cyberdeck::StateAllowsSfx()` (`screen_policy.h`:
      idle, **starting, Wi-Fi configuring, activating** (PR #58); not voice sessions,
      notifying, upgrading, errors), no music / SD clip, DND off; pop / exclamation / vibration /
      success OGGs via the `SfxPlayer` queue (PR #48, rule 37; was `Application::Schedule(PlaySound)`); taps / buttons / hits at most every
      `TAMA_SFX_MIN_GAP_MS` 150 ms. The old gate was `state == idle`, so nothing played before
      Wi-Fi was set up.

24. **TAMA training + touch fixes (PR #33)**, from the PR #32 device test:
    - **Classic training:** `Engine::Train` has no cooldown, fatigue or hunger limit; it
      needs only awake (`Awake`, a poke at a sleeper still counts a disturbance), Stage II+
      (`AtLeast(stage, kBaby2)`) and not sick. Each session: `trainings` / `trainings_total`
      +1, weight -`kTrainWeightLoss` 2 g floored at `MinWeight(stage)` (5 / 5 / 10 / 15 / 20 /
      30 / 40 / 50 g); >= 2 hits: effort +1 and strength +1 (max 4 each). Meals +1 g, snacks
      +2 g (max 99); evolution raises weight to the new stage's minimum. **No save bump:**
      `strength` is the old `train_cd` byte (0 / 1) and `weight` + `reserved6` replace the
      zeroed `uint16_t reserved5`; `Load` clamps both (old saves load at `MinWeight`).
      `get_status` adds `strength`, `weight_g`; STAT and the TRAIN row show them.
    - **Touch filter** (`touch_filter.h`, pure, `test_cyberdeck_touch.py`): the AXS15231B read
      callback decodes through `TouchFilter`: (0, 0) / out-of-range points, garbage counts and
      failed reads are glitches (state held; 3 in a row release); a new press needs two
      samples within 40 px (+10 ms at the 10 ms poll); a single-sample jump > 160 px is held
      until confirmed. Cause: a lone ghost (0, 0) frame landed on the ANYA tab, and a failed
      read released + re-pressed a finger. **All of this is for the unlocked UI only
      (PR #34):** while locked (`CyberdeckPower::touch_locked()`, set in `EnterSleep` before
      the 80 ms poll, cleared first in `ExitSleepLocked`; not guessed from the poll gap)
      `Decode(..., locked)` / `Step(..., locked)` pass through like the pre-PR #33 read: a
      failed read / bad count releases at once, counts 1..4 press at once (clamped, (0, 0)
      included), no confirm or jump hold, and any lock change resets the filter. PR #33's
      glitch hold kept a lifted finger down ~240 ms at 80 ms, merged tap 2 into tap 1 and
      broke the double-tap unlock. Logs: `Touch(locked): press / release`, `Lock: tap
      rejected (<reason>)` (`DoubleTapDetector::why()` / `WhyName`).
    - **TRAIN gate (PR #34):** Stage I (`kBaby`, slot 1) is the only hatched stage that can't
      train (`kBaby2` = Stage II, slot 13, can). The refusal says `Stage I (Baby I): TRAIN
      unlocks at Stage II in <h>h<mm>m`; the row shows `AT STAGE II`. Weight floors are
      Egg / I 5 g, II 10 g, III 15 g, ...; training only clamps at them.
    - **TAMA icon bar / panel:** icons are 42 x 34 at y 116 (page bottom) with a 1 px ext
      click area: the 44 px columns meet but never overlap (the old 6 px area overlapped the
      next tile, which LVGL hit first). Icons, the page and `panel_list_` drop
      `GESTURE_BUBBLE` / `SCROLL_CHAIN` (rows keep theirs, rule 16), icons keep `PRESS_LOCK`.
      `ShowScreen` updates the icons at once and rebuilds the panel via `lv_async_call`
      (`rebuild_queued_`), and `AddButton` measures its info text with `lv_text_get_size`
      instead of `lv_obj_update_layout` (a whole-screen layout per row). FULL render mode
      still redraws whole frames, so the saving is CPU work in the click, not pixels.

25. **TAMA battle engine (PR #35, "PR A of 2": engine, SD tables, save; the shot-meter,
    ADVENTURE and COLOSSEUM screens are PR B, PR #36, rule 26):**
    - **Original mechanics only:** no franchise names, rosters or tables in the repo (a
      host test greps the TAMA sources for banned words). Users bring their own CSVs.
    - **Model** (`tama_battle.*`, pure): `EffectivePower` = base (4..238) + 4 per strength
      heart (max +16), base only at weight 99 or 0 hunger hearts. Attribute advantage
      (Vaccine > Virus > Data > Vaccine; Free neutral) adds +32 to the attacker for that
      shot. Hit % = att / (att + def), clamped 15..85: **power never changes damage.**
      Shot meter 1..100 (`ShotOf`): 1-49 SINGLE (1 HP since PR #40, was 2), 50-84 DOUBLE
      (one roll, 2 HP since PR #41; PR #40 rolled each shot for 1 HP), 85-100 CRITICAL
      (4 HP, `crit` flag for the PR #29 flicker); `kHitDamage` 1 / `kDoubleDamage` 2 /
      `kCritDamage` 4, player and foe alike (rule 30). The
      page's gauge index is meter - 1 (`kStrikeFrom` 49, `kCriticalFrom` 84).
      - **1v1** `Battle`: 10 HP each, max 6 rounds, player first, the foe only if alive,
        0 HP ends it; then `Decide` (HP, power, coin). The foe fires at its table
        `ai_meter` +-20.
      - **2v2** `TagBattle`: one 30 HP pool per team; pet (meter 1) -> foe 1, CPU ally
        (meter 2) -> foe 2, then foe 1 -> pet, foe 2 -> ally; 6 rounds; one match =
        one `RecordBattle` (one battle).
      - Voice / auto battles use `kNeutralMeter` 50. On the page the player's meter comes
        from the tap-to-lock shot meter (rule 26).
    - **Stats:** `Engine::stats_of(egg, local)` = `battle_stats.txt` row, else
      `StageBasePower` (4 / 8 / 16 / 40 / 80 / 130 / 180 / 238) + Free. Foes and the CPU ally
      (`tag_ally()`: same slot, next egg line) fight at base + 2 strength hearts.
    - **Costs:** SPAR, wild fights, cup rounds and adventure waves (`BattleKind::kAdventure`)
      cost 1 DP (`kMaxDp` 10; refilled on falling asleep / a nap, +1 per snack), -4 g
      floored at `MinWeight`, and a 15 % injury (`sick = 1`, DEEP CLEAN cures; an injury
      ends a cup / adventure run). `CanBattle` refuses at 0 DP or injured with a hint.
      **TRAIN costs no DP, never injures and never touches the battle record.**
    - **Adventure:** Areas 1-7 x 3 waves (wave 3 a boss), sequential unlock
      (`AreaUnlocked`), `areas_cleared` bits, `area_7_cleared()`. `HighestArea` feeds
      `EvoStats::areas` for the optional 13th `evo_rules.txt` column `min_area` (12-column
      files parse exactly as before).
    - **Cups:** `kCupsAll` 6 (0-3 the 1v1 `kCupTable` cups, 4-5 the 2v2 Tag Cup / Tag
      Masters; on the COLOSSEUM screen since PR #36). `colosseum.txt` (or `BuiltinCupRound`) gives each
      round's foes, meters and trophy id; `trophy_bits` holds ids 1..16, `has_trophy(4)`
      (Mega Masters) gates Super Ultimate; `trophies[]` per-cup counts stay for old saves.
    - **SD tables** (`tama_tables.*`, pure): `battle_stats.txt`, `adventure.txt`,
      `colosseum.txt` in `/sdcard/tama_sprites/`, same parser rules as `evo_rules.txt`
      (comments, blanks, header, bad lines counted + first line logged), capped at 160 / 64 /
      64 rows and 64 KB per file. `TamaCache::LoadBattleTables()` reads them after
      `LoadEvoRules()` in the preload; `TamaGame::LoadBattleTables()` parses off the lock and
      publishes one immutable `BattleTables` (never freed; `EngineCopy()` keeps the pointer).
    - **Status / UI:** `get_status` adds `attr`, `base_power`, `effective_power`, `dp`,
      `max_dp`, `battle_stats`, `areas_cleared`, `areas_cleared_bits`, `area_7_cleared`,
      `trophy_ids`, `adventure`; STAT shows `<attr> PWR <n>  DP <d>/10` and `AREA n/7`. New
      voice tool `self.tama.adventure` (`area`); `self.tama.colosseum` takes `tag` /
      `tag_masters`.

26. **TAMA VS screens (PR #36, "PR B of 2"): shot meter, ADVENTURE, COLOSSEUM.**
    - **`tama_vs_flow.*`** (pure, host-tested): `Meter` (1..100, 3 points per 40 ms tick,
      `kMeterTimeoutMs` 4 s then it locks itself at `kTimeoutMeter` 40 = SINGLE: never
      wait for input), `PlanRound` / `PlanTag` / `PlanTrain` (one `PlayVolley` per fired
      volley: SINGLE 1 projectile, DOUBLE 2 staggered by `kStaggerTicks` 5, CRITICAL 1 with
      the PR #29 white / hot-pink flicker), `Flow` (idle / prompt / intro / meter / playback
      / result / banner), `GateMessage`, `AreaBadgeOf`.
    - **`Flow` drives everything from the page timer** (`TickBattle` -> `Update(40)`): no
      delays or waits in LVGL callbacks. A tag round locks meter 1 (pet) then meter 2
      (ally). After a won wave / round `EndBattle(next)` goes to the **prompt** (FIGHT /
      EXIT, never times out; a habitat tap = FIGHT); an area clear or a cup win shows the
      **banner** (flag / trophy, Mega Masters gold + pink). Leaving the VS screen during a
      prompt or the pet falling asleep stops the flow but keeps the run in the engine
      (`adv_area` / `cup_active`): CONTINUE (`kActVsResume`) re-opens its prompt.
    - **VS menu: exactly 4 entries** TRAIN / SPAR / ADVENTURE / COLOSSEUM (no STADIUM, no
      separate FIGHT row: a pending wild foe takes the SPAR slot as `WILD <name>!`). Rows
      stay tappable; a refusal is shown with `ShowLog`, never silent. Egg / Stage I rows
      read `AT STAGE II`.
    - **Battles open at Stage II like TRAIN:** `Engine::CanBattle(r, vs::Entry)` uses
      `vs::GateMessage` (stage -> hunger -> injury -> DP; TRAIN ignores DP / hunger), the
      Rookie Cup is Stage II+, `WildFoe` floors at Stage II for a Stage II pet (III
      otherwise). `AdventureFoeOf` / `CupRoundOf` are public (the prompt shows the boss).
    - **2v2 rendering:** ally x 14, pet 84, foe 1 `kHabW - 84 - 64`, foe 2 `kHabW - 14 - 64`;
      one 30 HP pool bar per team (`DrawPool`, 4 px / HP); the ally and foe 2 use built-in /
      `/sdcard/tama/` art (`foe2_` / `ally_` PSRAM frames); only the pet and foe 1 have SD
      pose sets and shots. Facing: `DrawActor` mirrors with `MirrorFor(!mine, art_left)`
      (PR #32 rule kept). SFX gating is unchanged (`StateAllowsSfx`, pre-pairing too).
    - **Fight only on the VS screen (PR #37):** `fight_shown()` = flow active **and**
      `screen_ == kBattle`. Off-screen the fight pauses (meter, volleys, 4 s timeout),
      except result / banner, which finish; a prompt reached off-screen stops the flow
      (the run stays in the engine: CONTINUE). Before, the meter and HP bars kept drawing
      over STAT (the pink / cyan bars).
    - **Panel:** `fight_shown()` owns the panel and habitat; `VsView` (menu / adventure /
      colosseum) is part of `PanelSignature`. Rebuilds still go through `panel_dirty_`,
      never inside the clicked row (rule 24).
    - **Nothing covers the meter:** `UpdateOverlays()` (every Tick, before rendering) clears
      the log line while a meter sweeps (meter 1 and meter 2), keeps it at `kFightLogY`
      (below the meter frame, its time bar and the HP bars; `static_assert`ed) during a
      fight, and hides the credits / `!` labels (they sat over the meter's value). The
      labels are not clickable, so a tap anywhere on the habitat reaches the meter.

27. **TAMA polish (PR #37):** sick SD art, WC flush, festival rooms, grouped daily SHOP,
    seasonal accessories, save v6. Original content only (no franchise names, host-grepped).
    - **Sick / injured art:** the old code skipped SD art whenever `sick` (`PetFrame`,
      `LoadAssets`, `RenderSleeper`), so `hurt_*` frames were only seen in battles. Now
      `pose::PickPetPose(have, want, phase, sick)` (pure, host-tested): sick = `hurt_0` /
      `hurt_1` alternating (one alone stays) → `sick_0` / `sick_1` (new optional poses 15-16,
      `TamaCache::kSick0/1`, converter `POSES`) → SD idle with `distress` (`art::SickTint`
      + 1 px shiver) → -1 = built-in `DrawPet(sick)`. `/sdcard/tama/pet` art is kept when
      sick (distress cue). Facing keeps `MirrorFor(face_left_, pet_art_left_)`. The skull
      floats outside the 64 px sprite box (`SkullX`), clear of accessories.
    - **WC flush:** `CleanPoop` / `CleanRoom` set `Result::flush` = piles (poop is already 0);
      `TamaGame::Event::flush` → `FlushAnim` (`tama_flush.h`, pure): rise 4 / sweep 12 /
      sparkle 6 page ticks (~2.75 s), stepped in `Tick()`, no waits. Piles ride the crest off
      the right edge (`PileX`). SFX `kFlush` (vibration OGG) at start, `kSparkle` (success)
      when it drains, same `StateAllowsSfx` / music / clip / DND gate. DEEP CLEAN still cures.
    - **Festivals** (`tama_season.*`, pure): Christmas Dec 15-31, New Year Jan 1-7,
      Halloween Oct 20-31, Lunar New Year (2026-2030 table, -5 / +14 days; Jan 21-Feb 15
      outside it), Hari Raya (table, -2 / +14), Deepavali (table, +-3). Overlaps: nearest
      main day, ties to the lower enum. Date 0 (no clock) = none. Rooms 10-15
      (`kFestivalRooms`, `kRooms 16`) are procedural (`art::DrawFestival` once into `room_`,
      `art::FestivalOverlay` each frame: snow / twinkle, fireworks, lanterns, pelita, bats,
      diyas). `bg_auto`: AUTO shows today's festival room, else `bg_equipped`
      (`Engine::ShownRoom`); equipping or buying a room turns AUTO off; HOME > BG > AUTO
      turns it back on. The 10 original rooms are unchanged.
    - **SHOP** (`tama_shop.*`, pure): 5 tabs BG / FOOD / SNACK / SUPP / ACC (44 x 30 px,
      rebuilt via `panel_dirty_`), <= 5 items per tab per day by a seeded shuffle of the day
      number (no clock: pet age in days), no NVS write. The festival room / accessory is
      featured in slot 0 with a `SEASON` badge (Santa Hat Dec 15-31) and sold only in its
      window. Owned rooms / wearables leave the shelf; HOME > BG / ACC (PR #40, was the
      OWNED view) equips them any time (ACC: NONE + owned, one worn at a time). Voice `shop_equip buy` needs the item on
      today's shelf. Menu: 18 meals, 16 snacks (8 + 6 new), 6 supplements (`UseSupp`:
      Vitamin, Stamina +2 DP, Electrolyte, Strength, Protein, Balm cures), no pork /
      gelatin / alcohol (a host test greps; Matcha-Gel is now Matcha-Agar).
    - **Accessories (replaced by furniture in PR #42, rule 32):** wear ids 30-38 (`acc_owned` bits): Santa
      Hat, Party Hat, Red Lantern Pin, Songkok, Witch Hat, Marigold Garland (seasonal), and
      Sunglasses, Mini Crown, Bow. `art::DrawAccessory` at the head anchor: species anchor for
      built-in art, `art::HeadAnchorOf` (top rows of the frame) for SD frames, so they bob
      and mirror with the sprite. All head-overlay code is gone since PR #42.
    - **Status:** `get_status` adds `accessory`, `room` (shown), `room_mode` auto / manual,
      `seasonal_theme`; `shop_equip list` returns the five shelves + owned ids.

28. **TAMA coins, icon shop, body language (PR #38).** Original content only (host-grepped).
    - **Every credit goes through `Engine::Earn(source, amount)`** (`tama_earn.h`, pure:
      sources, `kDailyCap`, payout formulas). It is the only `s_.credits +=` in the engine (a
      test counts it); purchases subtract directly. Daily caps reset when the day key
      `shop::SeedDay(today_, age_min)` changes; `today_` is set by `TamaGame::Tick` from
      `Today()` (`Engine::SetToday`, not saved). Caps: step bonus 100, TRAIN 150, WC 40;
      battles are DP-limited. Payouts: TRAIN 2 / 3 hits 10 / 15 (no DP, injury or record);
      SPAR / wild base (5 + 5 x foe stage, loss 1) + 15 win bonus or 3 consolation;
      adventure wave 8 + 2a, final wave 50a + boss 20 + 10a + first clear 60a once (Area 7
      + 500); cup round 10 + 10c, champion purse + Mega Masters 400 / Tag 150 / Tag Masters
      300; WC 3 per pile + cure 15; steps keep 1 per 50 and add 10 per 500 (`step_ms_paid`
      marks paid milestones, even past the cap); evolving 20 x stage number. Messages end
      with `+N CR` (`AppendCoins`). `get_status.earnings`: `today` per source,
      `daily_caps`, `today_total`, `lifetime_total` (`AddEarnJson`, noinline).
    - **Coin cue:** `TamaPage::UpdateCoinCue()` watches the credits snapshot (any source),
      floats `+¥N` 16 px up over 1.5 s under the wallet, right edge at `kHabW - 44` (left of
      the light button). Gains during `fight_shown()` are held until the fight leaves the
      screen (never over the meter / HP bars). Not shown for a fresh / restored save.
    - **Icon shop:** 5 category tabs (`ui_icons::kShopBg/Food/Snack/Supp/Acc`, 44 x 34 like
      the icon bar, 44 px columns), a grid of 44 x 46 tiles (5 per row; the shelf is one
      row, FEED / HOME wrap): art + price / count, SEASON magenta dot, equipped yellow
      border, selected white border. (PR #40 removed the cart / bag view icons and the owned
      dot: rule 30.) A tile tap only selects (`kActShopSel`, arg id + 8, `panel_dirty_`);
      the action button (`kActShopGo` -> `ShopGoAction`) names the item and does BUY / SET /
      EAT / USE / EQUIP / TAKE OFF. `shop::ItemIconOf` (pure) maps every id to its art:
      foods / supplements the food icons, rooms a 36 x 24 nearest-sampled thumbnail, ACC
      the wearable / accessory over `art::UnderlayHead` (24 x 24, centred). Thumbnails are
      drawn once into PSRAM (`ThumbDsc`, `scratch_` as the 32 x 32 work buffer, room art
      from `TamaCache` or procedural), RGB565 on kBg, never read from the card in a callback.
    - **Refuse shake** (`anim::RefuseShake`, `tama_anim.h`, pure): 8 x 200 ms facing
      segments (4 left-right flips, 1.6 s), starting away, ending on the original facing.
      SD `refuse` pose else idle; the flip (and accessory) is `MirrorFor(shake facing,
      pet_art_left_)`, the PR #32 `MirrorFor(face_left_, ...)` stays the default.
    - **Edge patrol** (`anim::EdgePatrol`): idle at `kRoamMin` / `kRoamMax` while awake,
      healthy, not eating / hopping / flushing / refusing / fighting: turn 250 ms, attack
      375, gap 250, attack 375 (SD `attack` frame + 4 px lunge toward the wall), then roam
      back inward; re-armed only after 24 px inside. Since PR #39 every arrival attacks
      (`kAttackPercent` 100) and `anim::RoamPicker` picks the walks (rule 29).
      Silent, no counters, no projectile / flash.
    - Both animations run on elapsed page-timer ms; a fight, sleep, a WC flush or a > 1 s
      gap between ticks (tab hidden, screen locked) cancels them.

29. **Patrol, shot meter, Christmas room, angry pose (PR #39).** Original content only.
    - **Edge patrol cadence:** `anim::RoamPicker` (pure, `tama_anim.h`): every 2nd walk
      (`kWallEvery`) ends at a wall, the first the farther one, then strictly alternating
      left / right; the walks between cross >= 1/3 of the room. `EdgePatrol::kAttackPercent`
      (100) is the one constant for the attack rate on arrival; a skipped arrival disarms
      like a finished one (no re-roll at the wall). PR #38 guards unchanged.
    - **Shot meter bands:** the cutoffs stay 1-49 SINGLE (1 shot), 50-84 DOUBLE (2
      staggered shots), 85-100 CRITICAL (1 big 4 HP flickering shot, the only best attack);
      since PR #41 SINGLE 1 HP, DOUBLE one 2 HP roll, CRITICAL 4 HP (rule 30).
      The gauge draws each band from `vs::ZoneAtPx` / `vs::ZoneStartPx` and the marker at
      `vs::MarkerPx` (pure, `tama_vs_flow.h`: the marker is always in its outcome's band,
      host-tested for every meter). Bands: green / cyan / hot pink (dim when locked), a
      divider with white ticks at each cutoff, HP pips inside (PR #41: 1 / 2 / 4). Cause of the
      mismatch: the SINGLE band was near-black (`0x2A3048`), so cyan DOUBLE read as the
      first bar. The 4 s timeout locks at 40 = SINGLE.
    - **Christmas room:** the date path was right (`Today()` = `tm_mon + 1`, Dec 25 ->
      Christmas, year guard 2025, UTC+8 already in the system time from the server offset /
      RTC). Causes found: lights-off nights tint the room to ~30 % (the tree vanished; now
      `FestivalOverlay` is drawn again after `NightTint` in `RenderSleeper`), the wallet
      could cover the star (tree moved to `kTreeX` 250), and a room bought / equipped by
      hand turns AUTO off with no hint (BG shelf now says so, the AUTO tile (HOME > BG) has the
      SEASON dot and names today's festival room). `InitV6` already gives default-room
      saves AUTO. `get_status` adds `date` (`season::FormatDate`, "unknown" with no clock),
      `time_synced`, `active_season`; the serial log prints `Clock: date ... festival ...
      room ... (AUTO / manual)` on the first tick after load and on every date change.
    - **Angry pose:** `angry.bin` was already loaded (`kAngry`) but only drawn for a lost
      battle. Poses 17-18 `angry_0` / `angry_1` added (`kSpriteFrames` 18, converter
      `POSES`). `pose::PickPetPose(want = kAngry)`: `angry.bin` -> `angry_0/1` -> SD idle ->
      SD attack -> built-in; sick still picks hurt first. Pet and foe 1 (`FoeFrame` uses
      the same chain); the 2v2 ally / foe 2 keep built-in art. **When it shows changed in
      PR #40 (rule 30):** only the one-time encounter beat; PR #39's angry standoff (shot
      meter, prompts, the habitat pet while a `WILD` foe waited) is gone.

30. **FEED / HOME / SHOP split, 1-1-4 damage, classic encounter flow (PR #40).** Original
    content only (host-grepped), save v7 unchanged.
    - **FEED** (`Screen::kFeed`): an icon grid of what the pet can eat, 3 tabs FOOD /
      SNACK / SUPP (`shop::kFeedTab`, the SHOP's `kShopFood/Snack/Supp` icons, 44 x 34,
      44 px columns). `shop::FeedItems` (pure): the free basics (price 0: Cyber-Ration)
      then every item with count > 0, id order; never unowned or 0-count items. Tiles show
      `FREE` or `xN`; a tap only selects, the action button names the item (`<3` for a
      favourite) and EATs / USEs it (`kActFeed` / `kActSnack` / `kActUseSupp`, disabled
      asleep). Empty SNACK / SUPP: a hint to the SHOP. Engine effects unchanged (meal +1 g,
      snack +2 g, supplements, full / sick refusals -> refuse shake). `Engine::stock()`.
    - **HOME** (`Screen::kCare`, house icon): tabs BG / FURN (PR #42, was ACC) / ANYA CARE
      (`shop::HomeTab`, `kShopBg` / `kShopFurn` / `kCare`). `shop::HomeItems`: BG = AUTO
      (`kHomeAuto` -2, SEASON dot on festival days) + owned rooms (SET, AUTO = TURN ON);
      FURN = NONE (`kHomeNone` -1) + owned furniture (PLACE / REMOVE; rule 32).
      Yellow border = in use, white = selected. ANYA CARE = the old day-care panel
      (DAY CARE toggle, lights), unchanged. The page starts on the ANYA CARE tab.
    - **SHOP** (ITEM screen): for sale only. No OWNED view (`item_shop_`, `kActItemMode`,
      `BuildOwned`, `kSlotOwned` are gone), the wallet is in the title. `shop::ShelfFor`
      never lists an owned room / FURN piece, the featured festival item included, so a buy
      frees its slot (still <= 5 a day); an all-owned BG / FURN tab says so. Consumables
      always restock (5 a day). Tabs (`kActShopCat` / `kActFeedTab` / `kActHomeTab`) and
      selections only set `panel_dirty_` (rule 24); `shop_sel_` resets on a screen change.
      `GridView` / `GridCat()` pick the grid's category from the screen.
    - **Damage (PR #41: 1 / 2 / 4):** every volley is ONE hit roll. SINGLE 1 HP, DOUBLE
      2 HP (`battle::kDoubleDamage`; two projectiles on screen, both land or both miss, the
      2 HP apply once with the first), CRITICAL 4 HP; a miss is 0. `battle::HitDamage(zone)`
      is the table for the player and every foe / ally (`Fire`, `Battle`, `TagBattle`,
      `PlanRound` / `PlanTag` `PlayVolley::damage`) in SPAR / wild, ADVENTURE and COLOSSEUM
      1v1 / 2v2. PR #40 rolled each DOUBLE shot separately (1 HP each), so 1 HP was
      possible: that was the design, not an HP-math bug. Accuracy, the 4 s timeout (40 =
      SINGLE = 1 HP), TRAIN (0 DP, no record) and wild costs are unchanged. Gauge pips:
      1 / 2 / 4 in a row (one per HP).
    - **Encounter flow** (classic v-pet): `vs::EncounterBeat` (pure, `tama_vs_flow.h`):
      `Meet(EncounterKey(run_serial_, mode, step, foe))` in `SetupFight`; the beat is live
      only during that fight's intro (`kIntroMs` 800) and only for a newly met opponent
      (`run_serial_` bumps on a fresh fight / run, not on CONTINUE; step = area / cup x 8 +
      wave / round). `pose::BattleWant(hit, attacking, result, banner, won_side, encounter,
      anim)`: hurt on a hit, attack while its own shot flies (each DOUBLE shot, the
      CRITICAL), happy for the winning side / hurt for the defeated one, angry for the
      beat, else idle_0 / idle_1 (shot meter, standby, prompts, the other side's volley).
      No habitat angry hold for a waiting `WILD` foe. Facing (`MirrorFor`)
      unchanged; all transitions are page-timer driven.

31. **EXPLORE outings (PR #41).** Original content only (host-grepped), save v8 (rule 3).
    - **Gate:** Stage II+ (`kBaby2`, like TRAIN / SPAR / ADVENTURE / COLOSSEUM); Egg /
      Stage I show `AT STAGE II` + the time to the next stage. Sick / injured, starving or
      asleep pets are refused with a message (the page's refuse shake; hurt_0/1 stays).
    - **Trip** (`tama_outing.h`, pure): departure costs 1 hunger heart only (no DP, weight,
      injury or battle record). Back after `kOutingMinutes` 20 (`explore_cd`, ticked by
      `TickMinute`, so the RTC catch-up replays it) **or** `kOutingSteps` 300 steps walked
      since departure (`FeedSteps`), whichever first. Then `kBack` waits for CLAIM (no
      timer, no sleep / disturbance interaction: claiming never wakes or counts a disturb).
      CANCEL (away only) refunds the heart, no find. EXPLORE again = progress / claim.
      A reboot keeps place, minutes and steps (in the save).
    - **Claim** (`outing::Outcome`): wild foe first (`WildPercent` = 12 + steps_today/200 +
      trip steps/100, max 35 %, only with no foe waiting) → `pending_foe` + Field Guide,
      fought from SPAR's `WILD <name>!` slot with every battle rule (DP, -4 g, injury,
      record, earnings, encounter beat); else NPC heart (35 %), coins (30 %), item (35 %).
    - **Coins:** `earn::kExplore` (appended, its own `earn_explore` counter), 5-40 CR a
      find, daily cap 80 (`kExploreDailyCapValue`); a capped find becomes an item. Messages
      end with `+N CR`; `get_status.earnings` lists `explore`.
    - **Items:** PR #37 catalogue: meals 1..17 (never the free ration), all 16 snacks, the
      6 supplements (land in FEED), or an unowned furniture piece (PR #42; 1/6: everyday ones, or
      today's festival one; owned never drops again; lands in HOME > FURN).
    - **UI:** 5 icon place tiles (`ui_icons::kPlace*`, 44 x 34, 44 px columns, select then
      GO, rebuilt via `panel_dirty_`), GO names the place (`-1 HUN`, stays tappable when
      blocked so the refusal shows). Away: a card with the place icon, `MM:SS left` (+ a
      cyan bar, interpolated between minute ticks) and `n / 300 steps` (+ a green bar),
      updated from `Tick()` without rebuilding; CANCEL. Back: CLAIM. Habitat badge: a map
      pin + progress strip at (`kHabW - 27`, 67) under the light button, cyan away / blinking
      green back, never during `fight_shown()`.
    - **Voice / status:** `self.tama.care action=explore` (item = place, `status`, `claim`,
      `cancel`) and `action=explore_cancel`; `get_status.outing` (state, place,
      minutes_left, steps, progress_percent, explore coins today / cap).

32. **House furniture replaces head accessories; LOVE fixes (PR #42).** Original content only
    (host-grepped, halal), **save v8 unchanged** (same size, NVS and SD `tama.sav`).
    - **No head overlays in any state:** `DrawWear`, `DrawAccessory`, `UnderlayHead`,
      `HeadAnchorOf`, `kWearAnchor`, the wearable tables, `TamaCache` wear loading and
      `tools/tama_assets.py`'s `wear/` output are gone (a test greps every board source).
    - **Catalogue** (`tama_data.h`, `FurnKind`, `kFurnTable`, `kFurniture` 12): 6 seasonal
      pieces in festival order (Mini Fireplace Christmas, Party Balloon Stand New Year, Lantern
      Stand Lunar New Year, Pelita Lamp Stand Hari Raya, Pumpkin Lamp Halloween, Diya Lamp
      Rack Deepavali; `FestivalFurniture(f)` = f - 1) + 6 everyday (Mini Arcade, Potted Plant,
      Beanbag Cushion, Retro TV, Floor Lamp, Bookshelf).
    - **Storage:** piece k = `acc_owned` bit k; placed = `wear_equipped` = `kWearables` (30)
      + k, -1 = none (`FurnToStored` / `FurnFromStored`). `Engine::MigrateFurniture` (every
      `Load`, idempotent): owned legacy wearable w -> piece `LegacyWearFurniture(w)` = 6 +
      (w / 3) % 6 (everyday), a worn one is placed; PR #37 accessory k -> piece k (same
      festival order); `wear_owned` = 0; bits >= 12 dropped; an unowned / invalid placed piece
      -> none. Cup unlocks: Rookie Mini Arcade, Ultimate Retro TV, Mega Masters Bookshelf.
    - **Render stack:** room -> festival overlay -> `DrawFurnitureLayer()` (32 x 26 drawn 2x at
      `art::kFurnX` 118, feet on `kFloorY`: clear of the bed 24-104, the tree 220-280, the
      light button / map pin column and the wallet) -> poop -> pet -> effects. Lights off:
      `NightTint` then `RelightFurniture()` repaints the piece's glow pixels (flames, bulbs,
      screens; `art::DrawFurniture`'s `glow` buffer) only where the frame still shows the
      tinted furniture pixel, so the pet / poop in front stay on top. `RenderBattle` never
      draws furniture (no bleed onto VS); sub-screens are LVGL panels.
    - **SHOP > FURN** (`shop::Category::kFurn`, tab icon `ui_icons::kShopFurn`, an armchair):
      for sale only, <= 5 unowned pieces a day, today's festival piece featured first with the
      SEASON dot, "All furniture is yours" when nothing is left. Tile prices use
      `TileMoney()` (no "CR " prefix without the yen glyph, so 3-digit prices fit 44 px).
      `BuyFurniture` buys + places; an owned piece toggles for free.
    - **HOME > FURN** (`shop::HomeTab::kFurn`): NONE + owned pieces, yellow border = placed,
      white = selected, PLACE / REMOVE (`kActPlaceFurn`). HOME still opens on ANYA CARE.
    - **EXPLORE** item finds award unowned furniture only (everyday, or today's festival
      piece), "(HOME > FURN)".
    - **Status / voice / logs:** `get_status` `furniture` + `furniture_id` (`accessory` kept,
      same name), `inventory.furniture` (`wearables` ""), `shop_equip list` `furniture_today` /
      `owned_furniture`; `shop_equip` category `furn` / `furniture` / `decor` (old `wear` /
      `acc` / `accessory` still accepted), `tama_voice::MatchFurniture`; the `Clock:` serial
      line adds `furniture <name> (<id>)`.
    - **LOVE:** `Mate` refuses while asleep, sick / injured, away exploring or back with an
      unclaimed find (message + the refuse shake), keeps the placed furniture, zeroes only the
      partner's hearts, sets `choosing_egg`: `RebuildPanel` shows the egg picker on every
      screen but SHOP right away. RELATIONS rows: 22 px `FastRow`, full name (`LONG_CLIP`,
      never "...") + 5 pixel heart pips (`LoveHeart`, RGB565), hidden characters in yellow,
      unmet rows `???  <place / 22-04h lift / 3,000 steps/day>` (not clickable). A tap selects
      (`kActLoveSel`, `panel_dirty_`, rule 24); the bottom bar names the friend: `MATE
      <name>` (enabled adult + 5/5, else `n/5` + a hint) and is scrolled into view.

33. **[ RPG ] lane vertical slice (Phase 4A). Superseded by rule 56 (RPG v2 PR B):** the
    engine, save, cache and asset parts below are history; the shared wallet, the page timer /
    SFX gate, no I/O in LVGL callbacks, the franchise / halal greps and "never commit art" still
    hold. Original names only (a host test greps the repo
    for franchise terms built from fragments); RPG consumables are halal (also grepped).
    - **Pure C++, host-tested** (`test_cyberdeck_rpg.py`): `rpg_types.h`, `rpg_data.h` (zones,
      jobs, foes, NPCs, loot tables), `rpg_engine.*` (fixed 20 ms step, `Update(ms)` clamps a
      stall to 250 ms; inputs are latched bits consumed by the next step), `rpg_save.*`,
      `rpg_art.*` (procedural pixel art), `rpg_render.*` (`ComposeLane`, effects, 3 x 5 font),
      `rpg_index.h` (SD `index.txt` parser). Keep them free of ESP-IDF / LVGL.
    - **Combat:** enemies march inside 240 px, stop 44 px away, wait `ready_ms`, then
      **telegraph 1.2 s** (`kTelegraphMs`, red `!` + bar) before the strike. DASH (450 ms
      i-frames, 1.5 s cooldown) during a telegraph = counter-crit 250 % ATK + 600 ms stun; a
      skill stun cancels the telegraph. Engaged = auto-attack every 900 ms. 0 HP = knocked out:
      Neon Alley, full HP, nothing lost (`defeats` +1).
    - **Zones / Metro:** `ZoneOpen` = level >= `min_level` and the gate boss beaten
      (`needs_boss`); `Travel` refuses mid-fight. The lane end starts a new patrol.
    - **Loot:** `kRarityWeight` 6500 / 2200 / 900 / 320 / 80 (1/10000), `kRarityWeightBuffed`
      with the care buff; `kRelicPity` 50 elite kills; elites / bosses always drop, others 35 %;
      a full bag turns the drop into scrap. `SalvageAll` = grey + green weapons / cyberware,
      not equipped. Data-Snacks: +15 ANYA affection through `RpgGame::Service`.
    - **Shared wallet:** every RPG credit goes through `TamaGame::Do(e.Earn(earn::kRpg, n))`
      (daily cap 250, `PetState::earn_rpg` = the old v8 `reserved11`: **tama.sav stays v8, same
      size**; a test checks the offset). The Do lambda returns an empty `Result`, so a kill never
      forces a TAMA NVS write. Coins earned before the pet loads wait in `unpaid_coins_`.
    - **Glue:** `RpgGame` (mutex, singleton) loads in `AnyaBehaviorManager::Start` after
      `TamaGame`, is serviced from `TickSecond` on the slow tick (steps → Athletics XP, care
      buff from `TamaGame::GoodCare()` read outside the RPG lock, coins, affection), and saves
      NVS + requests the SD mirror only on `save_wanted()` (zone change, level, boss, equip,
      salvage, encounter end, knock-out), never per frame. `FlushNow()` (try_lock) on PWR
      power-off and from a shutdown handler.
    - **Page** (`rpg_page.*`): 430 x 150 lane image over a PSRAM frame + 210 px panel (HUD,
      MENU, 4 buttons 100 x 44, 2 px gaps). Its LVGL timer (`RpgPage::kTickMs` 40 ms) runs only
      while the RPG tab is shown and the screen is awake (`UpdateRpgTimerLocked()`, called from
      `UpdateMp3TimerLocked()`). The drawer is rebuilt from `Tick()` via `dirty_`, never inside
      the tapped row; it pauses the simulation. No NVS / SD in LVGL callbacks: art comes from
      `RpgCache` (PSRAM, background task after the SD mount) or the procedural pool. SFX use the
      TAMA gate (`StateAllowsSfx`, music, SD clip, DND, 150 ms gap).
    - **SD assets** (optional, `/sdcard/rpg_assets/` from `scripts/convert_rpg_sprites.py`, run
      locally on the user's own sheets; **never commit sheets or `.bin` output**): `index.txt`
      (`id=path [left|right]`), `weapons/wpn_NN.bin` 24 x 24, `weapons/proj_NN.bin` 16 x 16,
      `weapons/fx_exp_blue|org.bin` (32 px frames), `npcs/<id>.bin` 3 x 32 x 32 frames (feet on the
      bottom row), `npcs/bird_00.bin`; `/sdcard/maps/zone_N.bin` (h 96) replaces the far layer.
      Missing files fall back to procedural art.
    - **MCP:** `self.cyberdeck.get_status.rpg` (summary) and `self.rpg.get_status`
      (registered in the noinline `RegisterRpgTools`); voice actions since Phase 4B (rule 34).

34. **[ RPG ] Phase 4B. Superseded by rule 56** (tiers, life skills, weather, events, aging,
    chests, Safehouse and cooking are gone; the procedural hero art in `rpg_hero_art.h` is reused)
    (hero art, progression, living world, Safehouse). Original names only,
    halal food (both host-grepped); no ripped PNGs or converted `.bin` files committed.
    - **Hero art** (`rpg_hero_art.h`, pure constexpr): per job a 24 x 22 indexed upper body
      (`kHeroUpper`, chars `.oSszAaqBbrMmnEeW` -> `kHeroPalette`), 8 leg bitmaps, `kPoseInfo`
      (legs, bob, hand anchor, held angle) for 11 `HeroPose`s: idle 0-1, walk 0-3, attack 0-1,
      dash 0-1, hurt. `art::DrawHeroPose(out, job, tier, pose, weapon_kind, rarity)` composes cape
      (Tier 3) -> legs -> body -> trim (Tier 2+) / core (Tier 3) -> arm + weapon (rarity tint) ->
      1 px `kHeroOutline` -> strike FX (smear / muzzle flash). `DrawHero` is a shim. The pool
      holds 11 pose cells (`render::kProceduralPixels`); `render::PickHeroPose` (hurt > dash >
      attack > walk > idle) is pure and tested; dash draws two after-images. A host test checks
      every job x tier x pose: non-empty, bounded (guard pixels), >= 75 % of edge pixels inked,
      >= 8 colours, 4 distinct walk frames, T1 != T3, distinct job silhouettes.
    - **Promotions:** `Engine::Promote()` at `kTierLevel` 10 / 25 (`CanPromote(why)`, not in
      combat): `job_tier[job]`++, HP refilled, `EventType::kPromote`, save; level, gear and bag are
      untouched, each job keeps its tier. `kTierHp/Atk/Crit`, `SkillOf(i)` scales mult / heal / dot
      / stun by `kTierSkillMultPct` and the cooldown by `kTierSkillCdPct` (names + `+` / `++`).
      Trophy prestige: `SetPrestige(TamaGame trophy count)`, +1 ATK each up to `kPrestigeMax` 4,
      from Tier 2 on (never a lock).
    - **Life skills:** `LifeSkill` x 6, Lv 1-50 (`LifeLevel`: level n needs 25 (n-1)^2 XP).
      Athletics = the v1 `athletics_xp` (100 steps = +10 XP; DASH -10 ms per level, max -300);
      the others in `life_xp[5]`. The training slot (`train_slot`, never Athletics) gets +5 XP per
      100 steps. Youth age +25 % life XP. Herb planters (`Thing::kNode` sub `kNodeHerb`) in combat
      zones feed Bio-Botany; scrap nodes / crates Scavenging; drone / specter / Warden kills drop
      chips (Tech/Modding). `Craft(slot)`: weapon +1 (scrap), cyberware +1 (chips), cap
      `kRarityPower + 10`; a blueprint -> `plans` bit (12 scrap).
    - **Cooking:** `kRecipeTable` (7 dishes, existing TAMA meal / snack ids, never the free
      ration), Neon Alley only, herbs + scrap -> `FoodGift` queue; `RpgGame::Service` delivers it
      with `tama::Engine::GiveFood` inside `TamaGame::Do` (FEED stock +1, never `Earn`).
    - **Weather:** `WeatherAt(date, minute)` (pure hash, 3 h blocks, 45 / 25 / 15 / 15 %; date 0 =
      Clear). Neon Rain +10 drop %, Acid Smog +15 % EXP and foes at 3/4 speed, Data Storm skills
      recharge 25 % faster and foes +10 % ATK. Lane tint `render::WeatherOverlay` + a corner tag.
    - **World events** (`StepWorld`, inside `Update` only, so they pause with the tab hidden or
      the screen locked, and never count down mid-fight): first after 90 s, then 150-210 s;
      merchant sale (60 s, double scrap CR), supply drop crate, courier bird (sub `kBirdCourier`,
      doesn't flee, tap = a Data-Snack), Overload Rogue bounty (elite, `kFlagBounty`, +25 CR,
      never in the hub), festival crossover (once per `tama::season` festival day, 60 s, +20 % EXP).
      `EventType::kWorld` -> `RpgPage::Sfx::kWorld` through the TAMA SFX gate.
    - **Aging:** `SetClock(date, minute, epoch)` from `Service`; only an epoch >= `kMinValidEpoch`
      ages (`age_s` += min(gap, 7 days)); a clock going back only resets `age_epoch`. Youth / Prime
      7 d / Veteran 30 d / Chromed Legend 90 d (`kAge*` perks). No permadeath.
    - **Step chests:** `chest_day` + `chest_bits` in rpg.sav, reset when `FeedSteps`' day changes;
      ready = today's paid steps >= 1k / 3k / 5k and not claimed. `ClaimChests()`: materials + EXP;
      Mil-Spec+ item (30 % snack); Prototype+ item, Relic 5 % (8 % with the care buff), 25 %
      blueprint. **Never coins** (TAMA keeps every step coin). Badge: a non-clickable 14 px dot
      inside MENU (the 100 x 44 buttons are unchanged) + a dot on the SKILL tab.
    - **Safehouse:** `safehouse[3]` piece ids (-1 empty) from `furniture_available()` = TAMA-owned
      FURN bits (`TamaGame::GetRpgLink()`, read before the RPG lock) | built `plans` (blueprints
      map to the same 12-piece `kFurnTable`, `kBlueprintFurn`). Drawn with `tama::art::
      DrawFurniture` at 2x around the Neon Alley door (NPCs moved right). `Rest()`: Neon Alley, HP
      full + `kRestAtkPerPiece` x pieces + 1 ATK for 3 min. `safehouse_accent()` (back piece colour)
      tints the ANYA HUD border (`CyberdeckDisplay::anya_hud_`, polled every 2 s on the ANYA tab).
    - **Save v2:** `struct SaveData : SaveDataV1` (frozen, 184 bytes) + `life_xp[5]`, `age_s`,
      `age_epoch`, `chest_day`, `herbs`, `chips`, `plans`, `chest_bits`, `train_slot`,
      `safehouse[3]`, `chests_total`, `reserved2[28]` = 256 bytes, no padding. `ParseSave`
      dispatches on the length: v1 -> copy the base, `InitV2()`; v2 -> clamp. NVS and the SD
      frame go through the same `ParseSave`; a test migrates a v1 blob both ways with every field
      kept. `tama.sav` stays v8 (`GiveFood` / `furniture_bits` / `trophy_count` add no fields).
    - **Page:** drawer tabs GEAR / ZONE / JOB / SKILL / HOME (70 px each + the 46 px X); JOB =
      PROMOTE row + tier titles; SKILL = chests, materials, life skills (tap = training slot),
      recipes; HOME = 3 spot rows (tap cycles owned pieces), REST; GEAR adds CRAFT next to EQUIP.
      Hero art is rebuilt when job / tier / weapon / rarity change, Safehouse art when the placed
      pieces change; all from `Tick()`, rebuilds via `dirty_`.
    - **SD art:** `rpg_assets/hero/hero_00.bin` or `hero_<merc|decker|techie|medtech|scav>.bin`
      (n x 32 strip, n <= 11, `HeroPose` order), `enemies/enemy_00..05.bin`, `boss_00/01.bin`
      (96 x 32: idle | step | telegraph); `rpg_index::HeroAssetJob` / `EnemyAssetFoe` (pure,
      tested); loaded by `RpgCache` into PSRAM, counts in status. Converter presets `heroes` /
      `enemies` (PR #44 slicing kept; index.txt merged).
    - **MCP:** `self.rpg.claim_chests` (`RegisterRpgChestTool`) and `self.rpg.action` (`action` =
      travel / rest / salvage / promote / cook, `arg`; `RegisterRpgActionTool`), each noinline, via
      `RpgGame::Action` (RPG lock only). Status adds tier, age_stage, weather, active_event,
      chests_ready, life_skills, safehouse_slots, assets {hero, enemy}, credits_today "n/250".

35. **Zero sprite flash, projectile facing, locked drain (PR #46).** Saves unchanged (tama.sav
    v8, rpg.sav v2).
    - **Load states** (`asset_state.h`, pure, host-tested): `kUnloaded` / `kLoading` / `kReady` /
      `kMissing` per SD item; `assets::Decide(state, have_previous)`: ready = SD art, missing =
      built-in / procedural art, otherwise **hold** the previous SD frame of that actor or draw
      **nothing**. Never draw the built-in art while an item may still load (that was the flash:
      the page drew built-in art until `TamaCache::ready()`, then swapped).
      - `TamaCache`: `pet_state(species)`, `background_state(i)`, `sprite_state(slot, species)`
        (atomics). `ScanIndex()` lists `/sdcard/tama/pet`, `/tama/bg` and `/tama_sprites` once
        (readdir), so absent files are `kMissing` at once (no per-file fopen probes); no card =
        everything `kMissing` immediately (`StartPreload(false)`). `pet()` / `background()`
        return art per item as soon as it is ready (not after the whole preload).
      - `TamaPage`: `PetFrame` returns the SD frame (copied into `held_`), `held_` while the
        set loads, nullptr (habitat skips the pet; `RenderSleeper` waits) or the built-in art
        only when confirmed missing. `FoeFrame` / 2v2 extras draw nothing until settled; an SD
        room keeps the previous / dark room while loading; festival rooms are procedural.
        `RenderBattle` re-runs `LoadFoe` each frame (cheap once loaded).
      - `RpgPage::Tick` holds a dark `LOADING` lane until `RpgCache::ready()` (procedural art
        only for what the card doesn't have).
    - **Two tiers** (`kTier1CapMs` 1500, `kTier1PollMs` 20, `Tier1Step`, `kPreloadOrder`):
      Tier 1 waits for `TamaGame::loaded()` / `RpgGame::loaded()` (never longer than 1.5 s),
      then loads the active pet's frame set + `/sdcard/tama/pet` sheet, the active job's hero
      strip (or `hero_00`) and the equipped weapon icon; Tier 2 = everything else (rooms, food,
      shots, other sheets, evo rules / tables, NPCs, enemies, maps). `RpgCache` reads
      `index.txt` **once** into a PSRAM list both tiers walk. Encounter warm-up: `WarmFoe()`
      (VS screen shown) requests slot 1 for the waiting wild foe / adventure foe / cup foe.
      Sheets are read whole (one fread) into PSRAM, then split. Log: `Tier 1 in N ms`.
    - **pack.bin** (optional, `tools/convert_tama_sprites.py` writes it by default, `--no-pack`
      skips, `--repack DIR` rebuilds): `"TPK1"` u16 32 u16 32 u32 mask + frames in pose order
      (+ a 16 x 16 shot, bit 31); one fopen instead of up to 19. `ParsePackHeader` is pure; the
      loose `.bin` files stay supported, pack wins. `convert_tama_fx.py --single` refreshes an
      existing pack's shot.
    - **Projectile facing** (`sprite_facing.h`): every projectile sheet natively points
      **left** (`tama::kShotArtFacesLeft`); `ProjectileFlip(art_faces_left, dx)` =
      `MirrorFor(dx < 0, art_faces_left)`: left art flips only when it travels right. RPG
      `proj_NN` entries are left unless tagged `right` in `index.txt`
      (`ProjectileArtFacesLeft`); the converter writes ` left` (`--proj-face`). The procedural
      RPG shot faces right (unchanged). Fighter facing (`MirrorFor(!mine, art_left)`, PR #32)
      was already right: before PR #46 the TAMA page mirrored only the foe's shot, so with
      left art **both** shots flew backwards.
    - **Locked power** (`lock_power.h`, pure: `PlanLock` / `PlanWake` step order,
      `DeepStandby`, `Es7210Healthy`, `FormatBatteryLine`, `EstimateMilliAmps`):
      - lock: backlight 0 (the 40 % duty floor is for the lit screen only) -> LVGL timers
        paused -> touch 80 ms -> [panel sleep with the toggle] -> awake PM lock released after
        the fade -> radio check (Wi-Fi OFF in [ SET ] = `esp_wifi` stopped; BT not compiled) ->
        codecs closed (no PA pin; `PowerDownIdleAudio`) -> IMU FIFO -> **EXIO1 (backlight
        enable) low** (`LOCK_BACKLIGHT_ENABLE_OFF` 1, after the awake lock is gone).
      - wake: awake lock -> EXIO1 high -> [SLPOUT + `LCD_SLPOUT_DELAY_MS` 150 settle] -> touch
        100 Hz -> LVGL resumes -> fresh frame -> [DISPON] -> backlight fade -> ES7210 chip id
        read-back (`CyberdeckAudioCodec::EnableInput`, 0x3D / 0x3E = 0x72 / 0x10; one close /
        reopen if wrong) -> IMU normal.
      - **Deep standby:** locked `LOCK_DEEP_STANDBY_S` 300 s with no audio (music, clip, voice,
        locked wake word) -> the touch read timer stops (`touch_should_stop()` ->
        `SetTouchReadPaused` in `OnSleepCheck`); PWR wakes. The double tap works for the first
        5 minutes of a lock; `LCD_SLEEP_ON_LOCK 1` stops touch at once (same chip).
      - **Diagnostics:** `Power lock|locked|wake:` lines (battery mV / %, wifi, ble, i2s in /
        out, imu mode, bl duty + enable, lcd, touch, PM locks) at lock, with the 3 / 20 / 60 s
        `esp_pm_dump_locks` dumps (task context only) and at wake; `Battery lock: ...` /
        `Battery wake: ... (-13 mV, -1 % in 312 s)` + `Locked drain estimate: ~N mA`;
        `self.cyberdeck.get_status.power`. Board probes via `CyberdeckPower::SetProbes`.
      - `skip_unhandled_events` on the periodic RTC sync esp_timer (PR #47: also `pwr_hold`).
      - **FIFO step clock:** `FifoClock` (`motion_detect.h`) timestamps each FIFO burst by
        sample count (contiguous 16 ms steps, resync on overflow / drift), so burst reads count
        exactly what continuous polling counts (host-tested with jittered bursts).
    - **`LCD_SLEEP_ON_LOCK` stays 0** (rule 17). It is now the documented rollback / experiment
      toggle: with 1 the wake runs SLPOUT -> 150 ms -> frame -> DISPON -> backlight, and touch
      stops while locked. Only flip it after a hardware test shows a clean wake.

36. **Locked PM blockers (PR #47)**, from the PR #46 on-device `Lock stats:` / `esp_pm_dump_locks`
    log (Wi-Fi off, BLE not compiled, `deck_awake` / `deck_audio` free, SD / I2C / display locks
    0, mic + speaker closed, yet two `i2s_driver` APB_FREQ_MAX locks Active = 1 and
    `rtos1` CPU_FREQ_MAX = 1). Saves unchanged (tama.sav v8, rpg.sav v2). Pure parts in
    `lock_power.h`, host-tested by `test_cyberdeck_lock_pm.py`.
    - **`i2s_driver` locks:** esp_codec_dev only disables the I2S channels it enabled itself:
      `BoxAudioCodec::CreateDuplexChannels` enables TX + RX at creation, opening the input
      re-enables TX (duplex clock master), a device that was never opened returns early from
      close, and duplex disables are deferred (`pending`). So a channel outlived both devices
      (`lockpwr::I2sChannels` models it). `CyberdeckAudioCodec` now calls
      `ForceI2sOffIfIdleLocked()` whenever a device closes and **both** are closed: RX then TX
      `i2s_channel_disable` (the "not enabled" error is silenced; ESP_OK means it was still on and
      a warning names it). Order = PA / DAC mute (esp_codec_dev close; no PA pin) -> devices
      closed -> both channels off (`PlanLock`: `kPaMute` -> `kI2sStop` -> `kCodecStandby` ->
      `kI2sVerify`). Locked + closed but unverified (a never-opened device): `CyberdeckPower`
      schedules `EnsureI2sIdle()` on the main task once per lock. Enable / disable are serialised
      by `power_mutex_`. The next `EnableInput` / `EnableOutput` reopens through esp_codec_dev
      (`kI2sReopen` before `kCodecCheck`): 24 kHz, the 150 Hz high-pass / limiter reset and the
      ES7210 chip-id check are unchanged. Logs / status: `i2s ... channels running | off
      (verified) | unverified`, `power.i2s_channels`.
    - **`rtos1` audit:** `esp_pm_dump_locks` lists the core that runs the dump as `rtosN Active =
      1`; PR #46 dumped from `CyberdeckPower::Update()` on the LVGL task (core 1), so that line was
      the dump itself. Every lock / wake / dump log now runs on the main task
      (`Application::Schedule`, `ScheduleDump`) and says `dump on core N`. `LogTaskAudit`
      compares FreeRTOS run-time counters (`uxTaskGetSystemState`, `xTaskGetCoreID`) since the
      lock: top 10 tasks (name, core, state, ms, %) + each core's busy share (1000 - IDLEn), at
      3 / 20 / 60 s and at deep-standby entry (`RankTaskDeltas` / `CoreBusyPerMille`, wrap-safe,
      new tasks count from 0). Core 1 polling slowed while locked: the LVGL sleep-check timer
      runs at 1 s (`LOCK_SLEEP_CHECK_MS`, back to 500 ms on wake); the behavior loop 1 Hz.
    - **PM config:** `esp_pm_configure()` is logged once at boot with its result (ESP_OK too),
      min / max MHz, light sleep, tickless idle and `CONFIG_FREERTOS_IDLE_TIME_BEFORE_SLEEP`,
      then `esp_pm_get_configuration()`. Periodic esp_timers: `rtc_sync`, `pwr_hold`,
      AudioService's power timer and the backlight fade have `skip_unhandled_events = true`
      (the stock one-shot display timers don't need it).
    - **Wake snapshot:** `SetScreenAwake(true, source)` captures `WakeSnapshot` (lock_start_ms,
      wake_ms, lock_source `pwr` / `auto`, wake source, `deep_standby=1/0`,
      `deep_standby_entered_ms`, `touch_poll_hz` 0 / 12, bl duty, EXIO1 low / high) **before**
      it raises EXIO1 or clears the touch stop. Why PR #46's `Power wake` said `touch 100 Hz,
      enable high`: it was printed after the restore. A second `Power wake (restored)` line
      follows.
    - **Wake latency:** in deep standby (touch read paused) no LVGL timer is due, so the
      esp_lvgl_port task slept up to `task_max_sleep_ms` 500 ms after a PWR wake from another
      task: that was PR #46's `Wake: no frame yet` at 430 ms (the stale panel image then lit).
      `WakeScreen()` now calls `lvgl_port_task_wake(LVGL_PORT_EVENT_USER)` after releasing the
      LVGL lock; `CheckWakeBacklight()` (100 ms UI tick + sleep check) logs `Wake: first frame N
      ms after wake`; the 300 ms fallback stays.
    - **Locked IMU:** 31.25 Hz accel-only (aODR 0b1000) into the 128-sample FIFO (4.1 s), drained
      every 3 s by the 1 Hz loop (PR #46: 62.5 Hz, 1 s, 2 Hz): 1/3 of the FIFO reads, half the
      loop wakeups. `FifoDrainSafe(32, 128, 3000, 1000)` is `static_assert`ed (drain + one loop of
      jitter < FIFO). The locked `StepDetector(kLockStepAlpha 0.65)` uses a time-equivalent
      low-pass (0.5 per 16 ms ~ 0.75 per 32 ms; 0.65 keeps sway / noise out). Host test: 15 gaits
      (1.4-2.8 Hz) count exactly the 62.5 Hz / 1 s baseline, bursts <= 110 samples, no counts
      standing / swaying, a lost burst never double-counts.
    - **Battery lines:** `BatteryMonitor` keeps the unsmoothed burst (`raw_millivolts`).
      `Battery lock: <mv> (raw) <pct> [curve] usb <yes/no>, lock_start_ms ... by <source>` and
      `Battery wake: ... | lock ... | +-mV (raw +-), +-% shown, +-% curve in N s`, then
      `Locked drain estimate: ~N mA` **only** if `EstimateDrain` says ok: no USB / charging flag
      at either end, raw mV not up >= 20, lock >= 15 min, shown % and curve % deltas within 3,
      a real curve drop (else `none (<reason>)`). Why +1 % for +66 mV: the shown % is
      slew-limited (1 % per 5 s poll, and on USB it only rises 1 % per 30 s, never drops), so it
      lags the curve; the curve % is logged beside it. PR #46's "982 s, -8 % for -3 mV" was the
      slew-limited % catching up after an earlier (auto) lock edge; lock / wake ms + source are
      logged now. **USB-skew caveat:** USB-C raises the cell voltage and keeps the chip awake
      (USB-Serial-JTAG), so locked mA is only meaningful on battery.
    - `LCD_SLEEP_ON_LOCK` stays 0; A/B test = flip that one line in `config.h`, rebuild, lock
      >= 15 min on battery each way and compare the `Locked drain estimate` lines.

37. **Wi-Fi / Anya-connected lag, IDLE0 watchdog, AFE(FEED) overflow, late SFX (PR #48)**, from
    the PR #47 device log (lock / wake verified; then with Wi-Fi + the MultiNet wake word:
    `AFE(FEED) full` x 20, `task_wdt` IDLE0 with `audio_input` on core 0 / `taskLVGL` on core 1,
    TAMA laggy and its sounds silent until the ANYA tab, `i2s_channel_disable ... not been
    enabled yet` on reopen, free SRAM ~51 KB). Saves unchanged (tama.sav v8, rpg.sav v2). Pure
    parts in `audio_guard.h`, host-tested by `test_cyberdeck_audio_guard.py` (incl. a model of
    esp_codec_dev 1.6's I2S_IF).
    - **Root cause:** the wake word opens the input first, so esp_codec_dev configures TX (the
      duplex clock master) from the TDM record format. The first TAMA sound opened the output
      while TDM RX streamed, and esp_codec_dev disabled + re-slotted TX under the running RX
      (`extended slot bits from 32 to 64`, 467516); RX then misbehaved and
      `BoxAudioCodec::Read` returned the sample count even for a failed read, so `audio_input`
      (prio 8, core 0) spun and fed the AFE faster than real time -> AFE(FEED) full -> IDLE0
      starved. Separately the AFE task (MultiNet runs inline, prio 3 = LVGL) and `opus_codec`
      (prio 2, decodes every SFX) lost the CPU to TAMA's 8 FPS full-frame redraws: SFX were
      `Schedule`d, demuxed, then sat undecoded until the static ANYA tab freed the CPU and
      played late in a burst. Offline the app stays in `starting` (no MultiNet), so none of it
      showed without Wi-Fi.
    - **Duplex plans** (`audioguard::PlanOpenInput / PlanOpenOutput / PlanCloseInput /
      PlanCloseOutput`, run by `CyberdeckAudioCodec::RunPlanLocked` under `power_mutex_`): TX is
      always configured before RX; `kEnsureTx` / `kEnsureRx` enable a channel PR #47 forced off
      right before esp_codec_dev's open disables it (`i2s_common` logging silenced only for that
      call: no more "not been enabled yet"); **while the screen is awake the output is opened
      with the input and its close is deferred** (`SetKeepOutputWithInput`, set by
      `CyberdeckPower::SetScreenAwake` via `Probes::keep_output`, true at boot), so a sound never
      reconfigures TX mid-stream and SFX need no codec open. An output opened while the input
      runs (keep off: locked with LOCK VOICE WAKE) closes the input, opens the output, reopens
      the input. Locked: keep is off, both devices close, `kForceOff` = PR #47
      `ForceI2sOffIfIdleLocked` (RX then TX): both `i2s_driver` locks still go to 0. TX idles on
      `auto_clear_after_cb` silence. High-pass / limiter reset + the 60 ms DMA silence on every
      output open and the ES7210 chip-id check are unchanged.
    - **Read guard:** `BoxAudioCodec::Read` (shared code, now `protected`) returns 0 when the
      input is closed or `esp_codec_dev_read` fails. `CyberdeckAudioCodec::Read` sleeps >= 1
      tick on a failed read (`InputPacer::OnError`, 10 ms) and paces reads that run ahead of the
      wall clock by more than 120 ms back to real time (max 50 ms per read, a > 1 s stall
      resyncs; warning at most every 10 s). Real-time reads never sleep (host-tested).
    - **Priorities** (`audioguard::kPrioBoosts`, applied by `CyberdeckBoard::ApplyAudioPriorities`
      from a 2 s `audio_prio` esp_timer until both tasks exist, then stopped): `audio_afe` 3 -> 5,
      `opus_codec` 2 -> 4; between LVGL (3) / lcd_flush (4) and `audio_input` (8),
      `static_assert`ed against `config.h`. audio_input / audio_output / music tasks unchanged.
    - **SFX** (`sfx_player.*`): the TAMA / RPG `SetSfx` lambdas keep their early gate (rule 23)
      and the 150 ms gap, then only `SfxPlayer::Post()` (mutex + task notify, never the codec,
      the main task or a wait). The `sfx` task (PSRAM stack, prio 4) re-checks
      `StateAllowsSfx` / music / SD clip / DND at play time, waits only while the previous sound
      is still playing (`IsPlaybackIdle`, 20 ms polls), drops anything older than
      `kSfxTtlUs` 400 ms (PR #58: only before the task first handles it; waiting behind a
      sound, `kSfxWaitCapUs` 1.2 s), coalesces the same sound, a full queue (4) drops its
      oldest; then `Application::PlaySound`. Counters `queued / played / dropped` (PR #58:
      + `expired / full / blocked`, worst delay).
    - **Less UI work:** the ANYA portrait + 1 Hz HUD only run with the ANYA tab shown
      (`AnyaWorkDue`; showing it forces a refresh; the battery icon / SET label still update
      every 1 s). `TamaPage::Tick` and `RpgPage::Tick` hash their frame (`HashFrame`, FNV over
      pixel pairs) and skip `lv_obj_invalidate` for an identical one (`RedrawGate`): with FULL
      render any invalidation redraws + rotates + sends the whole 640 x 172 screen.
    - **Diagnostics:** `UI diag (tab|periodic): tab, fps (frames flushed), tick gap (worst UI
      tick interval), sram free / min, psram KB, state, i2s in / out, sfx queued / played /
      dropped, input throttled / errors, habitat skipped`, on every tab switch and every 30 s
      awake, printed via `Application::Schedule` (formatted on LVGL, `char line[320]`).
    - **SD clips:** `/sdcard/voice` is listed once at mount (`SdVoice::ScanClips`);
      `PlayVoice` checks the list (`ClipMatches`, case-insensitive `_master` / `_coughfee` /
      plain `.wav`) and queues the event name; the file is resolved on the `sd_voice` task (no
      SD `stat` from the LVGL portrait long press). A missing optional clip (e.g. `henshin`) is
      one INFO line per event, not a warning per press. Still no HENSHIN! button (rule 5).
    - **SRAM:** the `sd_voice` (8 KB) and new `sfx` (4 KB) stacks are in PSRAM (TCBs internal);
      both only read the card / write PCM, never flash. Other internal buffers (QSPI DMA chunks,
      audio_input / writer stacks, the AFE's static stack) stay internal on purpose.

38. **UI frame rate, wake word parking, offline MQTT (PR #49)**, from the PR #48 device logs
    (Wi-Fi on: ANYA 8.0 fps / tick gap 130 ms, TAMA 8.3-9.1 fps / 199-319 ms; Wi-Fi off: TAMA
    11.8 fps / 148 ms, 8.2 fps / 309 ms in a battle; habitat skipped ~5 %; sfx 72 played / 0
    dropped; offline the wake word stayed on and MQTT looped `getaddrinfo() 202` -> "Failed to
    resolve MQTT host" 7 s -> "DNS resolution failed" 7 s -> an alert; the first diag after a
    wake said `tick gap 19810 ms` for a 19773 ms lock). Saves unchanged (tama.sav v8, rpg.sav
    v2). Pure parts in `frame_policy.h`, host-tested by `test_cyberdeck_frame_policy.py`.
    - **What "fps" means:** frames flushed. The idle habitat is 8 FPS by design (125 ms page
      timer), battles / RPG 25 FPS (40 ms); the UI tick is 100 ms, so a ~100-130 ms tick gap
      is normal. The real loss: audio tasks preempting LVGL (prio 3) on core 1, MultiNet
      running offline, and fights stepping once per page tick (a third of real time at 8 fps).
    - **Cores / priorities** (`framepolicy::kTaskPlan`, `PlanKeepsLvglFree()` static_asserted):
      `audio_afe` (5, MultiNet inline), `opus_codec` (4), `audio_output` (4) and `sfx` (4) are
      created **pinned to core 0** (`AUDIO_HEAVY_TASK_CORE` in `main/audio/audio_task_cores.h`,
      0 only for this board; IDF affinity is fixed at creation). taskLVGL stays on core 1;
      `lcd_flush` (core 0) **6** (was 4: above the AFE, below `audio_input` 8). Wi-Fi / lwIP /
      MQTT / TLS stay on core 0. `ApplyAudioPriorities` logs each task's core.
    - **Wake word parking** (`ParkReasons` / `DecidePark`): locked (LOCK VOICE WAKE off, rule
      17), **offline** (Wi-Fi off in [ SET ] or no IP: nothing could answer) and **game** (a
      TAMA fight on the VS screen, or RPG lane combat with the drawer closed; `GameRealtime`,
      fed by `CyberdeckDisplay::UpdateGameRealtime()` from the TAMA / RPG ticks and the sleep
      check). Park / restore only in idle (never connecting / listening / speaking); restore
      waits for music (MusicPlayer keeps its own pause). Parking stops inference only: the
      codec is untouched while awake. `game_voice` on (`self.cyberdeck.set_game_voice_wake`,
      noinline `RegisterGameVoiceTool`; no SET switch, the row has no room) keeps it running
      mid-fight. TALK works either way. Log: `Wake word parked (offline game): no MultiNet
      inference, codec untouched` / `Wake word restored`; status `power.park_reasons`.
    - **Output kept open while awake** (`PlanCloseOutput`): deferred whenever `keep_output`,
      also with the mic closed (parked), so SFX never open the codec; locked = PR #47's full
      release (both devices closed, `kForceOff`). **Silence fast path:** a buffer of zeros
      with the high-pass + limiter at rest (`at_rest()`, |y| < 16) skips both filters
      (`framepolicy::AllZero`, `HighPass150::Settle()`).
    - **MQTT gate:** `MqttProtocol::NetworkReady()` (non-Wi-Fi boards: true; else the STA
      netif up with an IP). The reconnect timer returns at once offline (one log: `No network:
      MQTT reconnect paused until Wi-Fi connects`); `StartMqttClient` fails fast without DNS
      (an alert only for an explicit open: TALK / wake word). `Protocol::OnNetworkUp()` (from
      `Application::HandleNetworkConnectedEvent`) restarts it at once when idle.
    - **Time-based fights:** `TamaPage::Tick` runs `TickBattle()` (one 40 ms `Flow::Update`)
      `battle_clock_.Advance(lv_tick_get())` times (`FixedStepClock`, 40 ms steps, <= 250 ms
      catch-up, reset when no fight runs), then renders once: the meter sweep, volleys and the
      4 s timeout keep real time at 8 or 25 fps. Taps still lock the meter at once. The RPG
      engine already took elapsed ms (PR #43).
    - **Diagnostics:** the tick-gap tracker resets on lock and on wake (`ResetUiDiagWindow`),
      so a lock is never a gap. A second line follows each `UI diag`: `UI frame (tab|periodic):
      render a/max ms, flush a/max, wait a/max, touch gap N ms, slowest cb <timer> N ms, wake
      word <reasons> | cpu0 x% cpu1 y% | top 3 tasks (name cN pP z%)` (render = REFR_START ->
      flush callback; flush = rotate + QSPI on the flush task; wait = FlushWaitCallback; the
      task line from `CyberdeckPower::AwakeTaskLine` on the main task). A tick gap >= 150 ms
      prints `UI spike: tick gap N ms (<tab>, wake word ...)` with the same fields since the
      previous tick (at most one per 2 s).

39. **Locked speaker amp + light-sleep proof (PR #50)**, from the PR #49 overnight lock on battery
    (Wi-Fi off, LOCK VOICE WAKE off: 83 % -> 74 % in 2 h 45 m, ~30-37 mA, the same as before
    PR #49). The audit found the codecs + I2S already closed at lock (rules 20 / 36), PM + tickless
    idle active (the CI `FREERTOS_USE_TICKLESS_IDLE ... not visible` note is the bootloader
    sub-build, which has no esp_pm), the panel controller on by design (rule 17), and **TCA9554
    EXIO7 high forever**: Waveshare's V2 demo names it `EXAMPLE_EXIO_PIN_NS_MODE`, the speaker
    amplifier's control pin (`AUDIO_CODEC_PA_PIN` is NC). Saves unchanged (tama.sav v8, rpg.sav v2).
    Pure parts in `audio_guard.h` / `lock_power.h`, host-tested by `test_cyberdeck_lock_amp.py`.
    - **Amp gate** (`audioguard::AmpGate`, `CyberdeckAudioCodec::RunPlanLocked`): `kOpenOutput` =
      DAC open -> EXIO7 high (only if it was low) -> `kAmpSettleMs` 20 -> the 60 ms DMA silence ->
      audio; `kCloseOutput` = EXIO7 low -> DAC close. A real close only happens with
      `keep_output` off (locked, `PlanCloseOutput`); awake closes stay deferred and the amp stays
      on (instant TAMA / UI sounds). Locked MP3 / a lock-voice reply open the output, so the amp
      comes back before their audio. Boot: high (Tca9554Latch, `EXIO_AUX`). The pin goes through
      `SetExio(EXIO_AUX)` -> `Tca9554Latch::Set` (read-modify-write, now under a mutex; EXIO6
      never touched) and is logged with a readback: `Speaker amp: EXIO7 low (locked, speaker
      closed), readback out 0x.. pin low`. Status `power.speaker_amp`, dumps `amp ...`.
    - **On-device polarity check:** MCP `self.cyberdeck.speaker_amp_test` (noinline
      `RegisterAmpTestTool`) holds EXIO7 low for 6 s with the output open, then restores it
      (esp_timer -> main task; `AmpGate::test_low`). Its own spoken reply is the test: silent =
      low shuts the amp down; audible = report it (then the gate must be reverted).
    - **Light-sleep counter:** `CONFIG_PM_LIGHT_SLEEP_CALLBACKS=y` (board `config.json`),
      `esp_pm_light_sleep_register_cbs` with an **exit callback only**
      (`OnLightSleepExit`, IRAM, body `g_sleep.Add(slept_us); return ESP_OK;`): `SleepAccum` in
      DRAM, 32-bit math (no libgcc call), no allocation / lock / logging. `SleepMark` at lock;
      the dumps and the wake print `light sleep N.N % (k entries, slept of wall)`; boot logs
      `Light sleep counter: on`.
    - **Dumps:** 3 / **10** / 60 / **600** s after lock (was 3 / 20 / 60), each with the sleep
      share, the amp state and the step FIFO line: `steps +N, fifo drains D (expected ~E),
      samples S, max batch B/128, max gap G ms, full F, late L` (`FifoStats` from
      `AnyaBehaviorManager::DrainStepFifo`, under `lock_stats_mutex_`; `full` / `late` must stay 0:
      a drain that found the FIFO full or came after its 4.1 s depth). The loop stays 1 Hz /
      3 s drains, accel only (rule 36).
    - **Last lock summary** (`lockpwr::LockSummary`, sealed with a check word) in
      `RTC_NOINIT_ATTR` words: kept across `esp_restart`, invalid after a power cut. Written on
      every wake (`BuildWakeSummary`, noinline), shown as `get_status.power.last_lock` (seconds,
      raw mV delta, curve % delta, estimated mA or -1, light-sleep per mille or -1, steps), and
      for locks >= 10 min (`kLockNoticeMinSecs`) as a 5 s notification on wake: `Locked 2h45m:
      -9% (-120 mV), ~33 mA, sleep 97.4%, +412 steps`. No SET row, no SD file.
    - Unchanged: `LCD_SLEEP_ON_LOCK` 0 (the panel sleep A/B test is separate), PR #49 cores /
      priorities / wake word parking / MQTT gate / diagnostics, PR #47 I2S release.

40. **Light sleep blocker, wake banner, offline MQTT, wake phrases (PR #51)**, from the PR #50 / #49
    COM3 log (`light sleep 0.0 % (0 entries)` on every lock; `sleep_cpu_configure ... Failed to
    enable CPU power down`; banner and `power.last_lock` missing; esp-mqtt retrying every 15 s
    with Wi-Fi off; `MN_COMMAND: invalid command` for `hi xiao wen` / `hi a ni ya`; `xiao wen`
    detected 70 ms after `Wake word parked (locked)` opened a session). Saves unchanged
    (tama.sav v8, rpg.sav v2). Host-tested by `test_cyberdeck_light_sleep.py`.
    - **`music_out` idle wait:** the MP3 writer (core 1, prio 7) polled every 20 ms while
      stopped (`ulTaskNotifyTake(.., Ticks(20))`), so FreeRTOS never saw the 30 ms idle tickless
      light sleep needs (`CONFIG_FREERTOS_IDLE_TIME_BEFORE_SLEEP` 3 ticks). Stopped / paused it
      now blocks with `portMAX_DELAY`; `Handle()` ends with `WakeWriter()` (every command) and
      `OpenTrack()` wakes it (next / repeat from `OnTrackEnd`); the 20 ms poll
      (`kHoldPollMs`) stays only while playing + held for voice. Never add a periodic wake
      shorter than 30 ms to a task that runs while locked.
    - **Sleep counter:** `SleepAccum::attempts` counts every exit-callback call (IDF calls it
      with 0 for a skipped / too-short sleep); dumps print `attempts N, slept M`. The callback
      body is unchanged (`g_sleep.Add(slept_us)`, DRAM counters only).
    - **sdkconfig (board `config.json`, checked by CI):** `CONFIG_USJ_NO_AUTO_LS_ON_CONNECTION=y`
      (a NO_LIGHT_SLEEP lock `usb_serial_jtag` while a PC host sends USB frames: the tick hook
      releases it within ~3 ms of unplugging, no reboot; a wall charger sends no frames, so it
      sleeps), `CONFIG_PM_POWER_DOWN_CPU_IN_LIGHT_SLEEP=n` (its retention buffer failed to
      allocate from ~50 KB SRAM; IDF ignored the error). **Light sleep is measured on battery
      only**; on COM3 the chip stays awake and logs.
    - **Battery USB:** `usb = usb_serial_jtag_is_connected() || voltage guess`; the charge offset
      applies from the first reading on USB (a reboot on USB showed 98 %); lines say `usb yes
      (host)` / `usb yes (voltage)` / `no` (`lockpwr::UsbSourceOf` / `UsbTextOf`), status
      `power.usb`.
    - **Wake banner:** `CyberdeckDisplay::SetStatus` keeps an active notification while idle
      (the first clock `SetStatus("HH:MM")` after a wake hid it within ~100 ms); other states
      still replace it. Every wake logs `Wake banner: shown (...)` or `skipped (lock under 10
      min | no lock mark)` (`lockpwr::WakeBannerSkip`). `get_status` logs
      `get_status: power.last_lock {...}` and its MCP description names `power.last_lock`;
      `last_lock.step_buffer_drains` uses the old `LockSummary::reserved` word (same 28 bytes).
    - **MQTT offline:** esp-mqtt's own auto-reconnect kept trying while the client existed. When
      the disconnect callback or the reconnect timer sees no network, `ScheduleDropOffline()`
      runs `DropClientOffline()` on the main task (idle only; else re-checked by the timer):
      `mqtt_.reset()`, `retry_paused_`, one log. `SendText` is null-safe; TALK offline still
      fails fast in `StartMqttClient(true)` (one error, no DNS); `OnNetworkUp()` creates a new
      client with fresh callbacks.
    - **Wake word:** phrases are pinyin syllables only: `hai xiao wen,xiao wen,hai a ni ya,a ni
      ya` (§1). `Board::ShouldIgnoreWakeWord()` (default false; cyberdeck: `mic_parked() &&
      park_reasons() != 0`, set when the park is decided) makes
      `Application::HandleWakeWordDetectedEvent` drop a detection in idle (`Wake word ignored:
      parked by the board`). Voice sessions, TALK and the park / restore policy are unchanged.
    - **FEED chirp:** `FeedChirps(action, ok)` in `tama_page.cc`: a successful EAT / SNACK / USE
      plays `Sfx::kSparkle` through the unchanged gate (rule 23); refusals keep the shake.
    - Unchanged: EXIO7 amp gate, EXIO6, step FIFO (31.25 Hz / 3 s), `LCD_SLEEP_ON_LOCK` 0, PR #49
      cores / priorities (`music_out` stays on core 1), device AEC, PR #50 diagnostics.

41. **Local names.txt, shot2.bin, SD hygiene (PR #52).** Cosmetic only; saves unchanged
    (tama.sav v8, rpg.sav v2), no NVS / SET change. The repo holds placeholders only
    (`egg1_01`, `CustomName`, `shot2.bin`): personal names and art stay on the card.
    - **`/sdcard/tama_sprites/names.txt`** (`tama_names.h`, pure, header-only,
      `test_cyberdeck_tama_names.py`): `egg<E>_<NN>=CustomName` (E 1..7, NN two digits
      00..19), split on the first `=`, spaces / tabs / CR trimmed, `#` comments and blank lines
      ignored; a name is 1..23 bytes with no control characters; later lines for the same id
      win; bad lines counted, the first logged. Max 140 entries (one per slot), 8 KB file
      (bigger = ignored). `TamaCache::LoadNames()` reads it once right after `LoadEvoRules()`;
      `TamaGame::LoadNames()` parses off the lock and publishes one immutable `SpeciesNames`
      (never freed; `EngineCopy()` keeps the pointer; `names_` is atomic for other tasks).
    - **Display only:** `Engine::NameOf(index)` / `display_name()` (custom, else built-in)
      feed every engine message, `get_status` (`species`, `wild_foe_waiting`,
      `offline_catch_up`, `custom_rule_next`) and the page labels (`TamaGame::NameOf`). Rules
      read `SpeciesInfo::name`: **`Nocturnal()` keeps the built-in name**, so renaming never
      moves a bedtime (host-tested by swapping names). Nothing is stored: the save keeps slot
      numbers, edits apply at the next boot, a missing / bad file = built-in names. Boot logs
      and messages before the Tier 2 preload finishes use the built-in names; `get_status`
      sends custom names to the voice server.
    - **`shot2.bin`** (optional, loose, 16 x 16 TMA1, `<card>/tama_sprites/egg<E>_<NN>/`):
      loaded beside `shot.bin` by `LoadSprites` for slot 0 (pet) / 1 (foe 1), +512 B PSRAM per
      slot; `pack.bin` / TPK1 unchanged. `vs::UsesShotB(v, k, have_b)` (pure): a DOUBLE's 2nd
      projectile (k 1) uses B; SINGLE / CRITICAL / a DOUBLE's 1st use A (`shot()`: the folder's
      `shot.bin` / pack shot, else `fx/shot_<ShotFor>`); no B = A twice (the old behaviour).
      Same tint, facing (`ProjectileFlip`) and timing; no extra per-frame work.
    - **`.gitignore`:** `out_sd/`, `sdcard/`, `sd_staging/`, `tama_sprites/`, `rpg_assets/`,
      `names.txt`, `evo_rules.txt`, `battle_stats.txt`, `adventure.txt`, `colosseum.txt`,
      `*.sav` (plus the old `*.bin`); a host test fails if any such path is tracked. Already
      tracked repo images (`tools/tama_preview.png`, `docs/v1/*`) stay tracked.

42. **Core 0 overload diagnostics, locked step cadence, `last_lock` clarity (PR #53)**, from the
    PR #51 COM3 log: with Wi-Fi + the MultiNet wake word, core 0 hit 100 % on TAMA / RPG / SET
    (`audio_input` 47-50 %, `audio_afe` 40-43 %, `lcd_flush` c0 p6), then `AFE(FEED)` warnings
    and three `IDLE0` task_wdt; FEED chirps sat "2 queued, 0 played"; battery locks drained the
    step FIFO every ~3.33 s; `last_lock` showed `estimated_ma: -1` and opposite-sign deltas.
    Saves unchanged (tama.sav v8, rpg.sav v2, NVS untouched). Host-tested by
    `test_cyberdeck_core0_diag.py`.
    - **`audio_afe` stays on core 0 (p5).** IDF v6.1's Xtensa port pins any task to the core
      it is running on at its first FPU / PIE instruction (`portasm.S`
      `_frxt_coproc_exc_hook`: "CP operations are incompatible with unpinned tasks"), and
      esp-sr's AFE / MultiNet use both. `tskNO_AFFINITY` would land it on one random core per
      boot, never spread across both (that is also what "no affinity" did before PR #49). The
      core 0 placement / UI-load decision is separate; never assume an unpinned DSP task
      migrates.
    - **Why core 0 saturates:** the ESP32-S3's 32 KB data cache is shared by both cores; TAMA /
      RPG full-frame redraws (LVGL core 1 writes 220 KB, `lcd_flush` core 0 reads it back,
      habitat composite + hash) evict the AEC / MultiNet PSRAM data
      (`AFE_MEMORY_ALLOC_MORE_PSRAM`), so `audio_input` (AEC runs in `feed()`) slows from ~33 %
      to ~50 % with no extra work. Core 0 was already at 99-100 % before the first warning;
      the warning spam (~100 lines/s from the p8 task) then kept it there.
    - **AFE warnings:** `esp_log_level_set(AFE_LOG_TAG "AFE", ESP_LOG_ERROR)` in
      `LateInitialize()` (errors still print; tag from the log line format, esp-sr itself is not
      patched). **`afe_behind N`** in `UI diag` = 1 s windows in which the AFE task fetched under
      90 % of real time while audio kept being fed (`main/audio/engines/afe_rate_meter.h`, pure;
      `AfeAudioEngine` feeds it, `AudioEngine::AfeBehindSeconds()` default 0; a feed gap > 200 ms
      or a reset restarts the window, so a paused mic never counts).
    - **SFX:** `SfxPlayer::Post()`, `queued()` and `dropped()` call `SfxQueue::ExpireAll()`, so a
      starved `sfx` task shows its sounds as dropped at once instead of "queued" forever. Why
      USE did not raise the count: the queue coalesces per sound (`kPopup` row tap + `kSuccess`
      chirp were both pending). Dedup, the 400 ms TTL and `StateAllowsSfx` are unchanged; the
      chirp is silent only while core 0 starves `sfx` / `opus_codec` / `audio_output` (all p4).
    - **Locked loop:** a fixed 1000 ms period (`xTaskDelayUntil`) anchored at the first locked
      pass (`lock_wake_valid_` reset in `SetLowPower(true)`); a pass ending a whole period late
      re-bases at now (`lockpwr::LockLoopLate`), never back-to-back catch-up passes. Drains land
      every 3.0 s (was `work + vTaskDelay(1000)` = ~1.11 s per pass on battery, ~3.33 s per
      drain, one slow pass from the FIFO's 4096 ms). 1 Hz loop, 3 s drain, 31.25 Hz accel-only
      FIFO unchanged.
    - **`power.last_lock`:** `LockSummary` is 40 bytes, magic `LK53` (RTC RAM only; an older
      summary is dropped once). New: `ema_mv_delta` (smoothed mV, the source of
      `curve_percent_delta`; `raw_mv_delta` is one unsmoothed burst), `usb_at_lock` /
      `usb_at_wake`, `fifo_full`, `fifo_late`, `max_gap_ms`. `estimated_ma` /
      `light_sleep_permille` are `null` with `estimated_ma_reason` (`too_short`, `usb`,
      `rising`, `disagree`, `no_drop`, `unknown`) / `light_sleep_reason` instead of -1
      (`PackMa` keeps the reason as a negative code). The `get_status` description explains
      them. Both deltas stay signed wake - lock; battery constants are unchanged.

43. **Idle TAMA / RPG redraws at ~2 fps while the wake word listens (PR #54)**, the core 0 fix
    chosen after rule 42 (not moving `audio_afe` or `lcd_flush` to core 1, not `tskNO_AFFINITY`).
    Saves unchanged (tama.sav v8, rpg.sav v2). Host-tested by `test_cyberdeck_idle_redraw.py`.
    - **When:** `framepolicy::IdleRedraw` = `IsWakeWordRunning() && !mic_parked()` and
      `lv_display_get_inactive_time() >= kTouchHoldMs` (5 s) and nothing animating. A parked wake
      word (offline, locked, TAMA fights, RPG combat, music) keeps today's rates.
    - **TAMA:** `TamaPage::period_ms(idle)` = `framepolicy::TamaPeriodMs`: fight 40 ms
      (unchanged, `battle_clock_` untouched), idle 500 ms, else 125 ms. `anim_busy()` (hop,
      evolution flash, eating, hearts, WC flush, refuse shake, wall attack, coin cue) keeps 125 ms.
      `CyberdeckDisplay::UpdateTamaPeriod()` runs from the TAMA tick and the 100 ms UI tick and
      calls `lv_timer_ready` when the rate goes up, so a touch brings 8 fps back within one UI
      tick (menu rebuilds happen in the page tick, rule 24). The `!` / outing-pin blinks use
      `framepolicy::BlinkOn(lv_tick_get())` (1 s rhythm at any rate); battle blinks unchanged.
    - **RPG:** the engine still steps every 40 ms tick (`ms` clamp 120 unchanged, so the world
      keeps real time); only compose + invalidate are thinned to every 12th tick
      (`framepolicy::ComposeThrottle`) when allowed and no combat, not walking, no held edge, no
      effects (`FxList::Busy()`), drawer closed. Leaving idle composes on the next tick.
    - **Diagnostics:** `UI frame` adds `redraw idle on|off` (the active TAMA / RPG tab).

44. **Menu taps refresh once; only scene touches count (PR #55)**, from the PR #54 board log
    (TAMA never reached `redraw idle on` while browsing menus: cpu0 96-100 %, one IDLE0 watchdog
    with `lcd_flush` running, `afe_behind` 1 -> 10, FEED chirps dropped; RPG snapped back to
    25 fps after drawer use). Saves unchanged (tama.sav v8, rpg.sav v2). Host-tested by
    `test_cyberdeck_tap_redraw.py`.
    - **Scene touch, not any touch:** the 5 s full-rate hold starts only from a habitat press
      (`TamaPage::scene_touch_ms()`, set in `OnHabitatPressed`, meter taps included) or a lane
      press / ATK / SK / DASH (`RpgPage::scene_touch_ms()`), never from
      `lv_display_get_inactive_time()`. Rows, icons, the light button, MENU and drawer rows set
      `tick_now_` (TAMA: `TakeTickNow()` -> `lv_timer_ready`, one tick for the panel rebuild /
      action, the period unchanged; RPG: closing the drawer `ComposeThrottle::Kick()`s one
      compose).
    - **Calm** (`framepolicy::Calm`: wake word listening, no scene touch for 5 s): the cosmetic
      wall patrol doesn't start (`!calm_`), so it can't hold 8 fps by itself. User-started
      animations (eating, hop, hearts, WC flush, head shake, coin cue, evolution flash) still
      keep 125 ms for their 1.5-3 s. `flash_ticks_` now counts down in `Tick()`, not
      `Render()` (a pet asleep / away / loading its art skipped the draw and the flash never
      ran out).
    - **Reason:** `framepolicy::IdleBlockOf` (fight > parked > menu > touch > anim > none);
      `UI frame` prints `redraw idle on`, `off (fight|parked|menu|touch|anim)` on TAMA / RPG,
      `n/a` elsewhere.
    - Unchanged: offline / parked rates (8 / 25 fps), fights 40 ms + `battle_clock_`, the RPG
      engine's 40 ms steps, core pinning, every rule 43 value.

45. **Light-sleep pins + fresh-boot speaker amp (PR #56)**, from the T3 throwaway build (never
    merged): unplugged, Wi-Fi off, ~92 % light sleep, every pad isolated (PR #53) = ~54 mA,
    no isolation (T3) = ~23 mA. Saves unchanged (tama.sav v8, rpg.sav v2). Host-tested by
    `test_cyberdeck_sleep_gpio.py`.
    - **Cause:** `ESP_SLEEP_GPIO_RESET_WORKAROUND` (S3 default y, selects `PM_SLP_DISABLE_GPIO`
      with tickless idle) isolates **every** pad in light sleep (output off, input off, no pull;
      IDF `sleep_gpio.c` `esp_sleep_config_gpio_isolate` + `esp_sleep_enable_gpio_switch`). Only
      `gpio_wakeup_enable()` pins are exempt (PWR / BOOT, iot_button power save). The panel's
      QSPI lines (CS too), the I2S clocks into the closed codecs and the SD lines floated.
    - **Fix:** both options stay at their defaults (unused pins stay isolated); `kSleepKeepPins`
      in `cyberdeck_board.cc` gets `gpio_sleep_sel_dis()` once at the end of `LateInitialize()`
      (`KeepDrivenPinsInSleep`): LCD 9-14, backlight 42, I2S MCLK 7 / BCLK 15 / WS 46 / DOUT
      45, SD CLK 41 / CMD 39 / D0 40 (internal pull-ups kept), I2C 47 / 48 and 17 / 18. Isolated
      on purpose: I2S DIN 6 (input facing the closed ES7210), battery ADC 4, TCA9554 INT 8
      (unused), every unused pin; 0 / 16 are wake pins. A `static_assert` keeps DIN / ADC / INT /
      buttons out of the list. Never call `gpio_wakeup_disable` / `gpio_sleep_sel_en` on these
      pins (that turns the switch back on). Boot log: `Sleep GPIO: 18 driven / bus pins ...` +
      `gpio_dump_io_configuration` (`SleepSelEn: 0`). IDF's own `sleep_gpio` lines are early
      logs, printed before the USB console reconnects (not in COM3 logs).
    - **TCA9554 / EXIO6 / EXIO7:** the expander holds its own output latch; this PR adds no
      expander write except the T1 amp drop below (through the existing `SetExio` path).
    - **T1** (confirmed on the PR #54 board: a lock right after boot, before any sound, left
      `speaker amp on`): a speaker output never opened has no `kCloseOutput` step.
      `CyberdeckAudioCodec::EnsureI2sIdle()` (run once per lock on the main task) now also drops
      EXIO7 when both devices are closed and `keep_output` is off:
      `Speaker amp: EXIO7 low (locked, speaker never opened)`. The next open raises it, 20 ms
      settle, 60 ms silence (rule 39 unchanged).
    - Unchanged: `LCD_SLEEP_ON_LOCK` 0 (a separate A/B PR may follow once PR #56's floor is
      measured), the 3.13 s drain drift (`pm_step_tick`), "Encode queue is full" silence drops.

46. **TAMA SFX delivery, no DJ mode, SD music routing (PR #58)**, from the PR #55 board log
    (FEED chirps dropped, sfx `25 -> 28 played, 37 -> 42 dropped`, silent TAMA while
    `activating`) and the "play music" requests that hit `self.audio.play_music` with no Music
    API. Saves unchanged (tama.sav v8, rpg.sav v2, NVS untouched). Host-tested by
    `test_cyberdeck_sfx_music.py`.
    - **One sound per FEED tap:** `ClickMayChirp(action)` (EAT / SNACK / USE and the grid's
      action button `kActShopGo`) defers the click until the engine answers: success =
      `FeedChirps` -> `kSparkle` only; refusal / BUY / SET / an empty selection = the click.
      Cause: the click (`popup.ogg` 480 ms) went first and the chirp waited behind it until
      the 400 ms TTL dropped it. Every other row keeps its immediate click.
    - **Two TTLs** (`audioguard::SfxItem::waiting`, `SfxTtlOf`): 400 ms (`kSfxTtlUs`) until
      the sfx task first handles a sound; when it finds the speaker busy (`SfxBlock::kBusy`)
      it marks every queued sound `waiting` (`SfxQueue::MarkWaiting`) and they may wait up
      to `kSfxWaitCapUs` 1.2 s from their post. Never played later than that; coalescing,
      the queue of 4 and the gate order are unchanged.
    - **Diag:** `UI diag` prints `sfx N queued P played D dropped (expired E full F blocked B)
      worst W ms` (worst post-to-play delay since the previous diag, `TakeWorstDelayMs`);
      `char line[448]`. `UI frame` appends ` | core0: <top 5 core 0 tasks>`
      (`AwakeTaskLine(.., 3, 5)`, `char tasks[360]` on the main task).
    - **SFX while activating:** `StateAllowsSfx` adds `kDeviceStateActivating` (rule 23);
      the sfx task still waits for a busy speaker, so an activation read-out isn't cut.
    - **DJ removal / music routing:** rule 19. Remove the `[DJ_*]` line from the xiaozhi.me
      role prompt after flashing.
    - Unchanged: `music_out` / `MusicPlayer` (rule 10, byte for byte), the 150 ms minor-sound
      gap, `kSfxQueueLen` 4, core pinning (rule 38), EXIO6 / EXIO7, PR #56 sleep pins.

47. **Tap park, Wi-Fi OFF -> ON, MEDICINE, return to egg (PR #59)**, from the PR #58 board use
    (TAMA actions silent except TRAIN / SPAR / ADVENTURE / COLOSSEUM, laggy TAMA icon taps with
    Wi-Fi, voice slow after Wi-Fi OFF -> ON). Saves unchanged (tama.sav **v8**, same size; rpg.sav
    v2; NVS keys untouched). Host-tested by `test_cyberdeck_pr59.py`.
    - **Root cause (silent SFX + tap lag):** with Wi-Fi + MultiNet, core 0 is ~100 %
      (`audio_input` p8 with AEC in feed, `audio_afe` p5 always runnable while behind,
      `lcd_flush` p6), so the p4 `sfx` / `opus_codec` / `audio_output` tasks starve and sounds
      expire (400 ms / 1.2 s). Fights were fine because they park the wake word (`kParkGame`):
      no AFE feed. **Fix: `framepolicy::kParkTap`** (`TapInteraction`): on the TAMA / RPG tab
      while a touch was < `kTapParkMs` 3 s ago, or a TAMA / RPG sound was posted / played
      < `kSfxActiveMs` 1.5 s ago (`SfxPlayer::active`), MultiNet is parked through the existing
      idle-only park (rule 38; `CyberdeckPower::SetTapping`, fed by `UpdateGameRealtime()` from
      the 100 ms UI tick). Restores after the quiet window. GAME VOICE WAKE (`game_voice`) keeps
      it listening; TALK works; locked = the lock reason. Pinning / priorities unchanged (no
      `tskNO_AFFINITY` task, `audio_afe` stays on core 0, rule 42). `UI frame` shows `wake word
      tap`, status `power.tapping`.
    - **Wi-Fi OFF -> ON:** SET Wi-Fi OFF stops the station; its Disconnected event now calls
      `Protocol::OnNetworkDown()` (`Application::HandleNetworkDisconnectedEvent`). MQTT drops the
      client in idle without asking `NetworkReady()` (the STA may still report its IP; mid-session
      the reconnect timer drops it after). Before, the client survived on a dead socket and
      `OnNetworkUp()` returned early (`retry_paused_` false), so voice waited for a timeout or the
      60 s retry. `OnNetworkUp()` reconnects when paused **or** no live client. Offline TALK still
      fails fast (PR #49), the PR #51 offline pause is unchanged.
    - **C1:** `CyberdeckDisplay::ShowNotification` caps a `Lang::Strings::CONNECTED_TO`
      notification at `cyberdeck::kConnectedNoticeMs` 4 s (`NotificationMs`, prefix match only;
      the app asked 30 s, and rule 40 kept it over the clock). The 5 s wake banner and every other
      alert keep their duration.
    - **C2 (配网模式 retry):** a `pair_retry` esp_timer (`kPairingRetryS` 180 s,
      `skip_unhandled_events`) schedules `PairingRetryTick()` on the main task: only when
      `in_config_mode_` + `IsConfigMode()`, Wi-Fi ON in [ SET ], a saved network and **no phone on
      the hotspot** (`esp_wifi_ap_get_sta_list`; `PairingRetryDue`). It sets
      `WifiBoard::quiet_config_reentry_` and `StopConfigAp()` -> `TryWifiConnect()`; a failed try
      re-enters pairing without the alert / sound; success = HandleNetworkConnectedEvent ->
      activating -> idle. `ApplyWifi(false)` stops the timer.
    - **MEDICINE** (was DEEP CLEAN, `Engine::Medicine()`, `CleanRoom()` = alias): only cures
      (sick / injured), `kMedicinePrice` 20 CR + the capped `kCurePay`, no poop flush, no HAP
      bonus; healthy = `Not sick!` at no cost (the button stays tappable). CLEAN POOP unchanged.
      MCP `care action=medicine` (`clean_room` still accepted). All "DEEP CLEAN" hints say MEDICINE.
    - **names.txt:** a UTF-8 BOM is skipped (`NamesReport::had_bom`), a missing file logs `names.txt:
      none at ... using the built-in names` once. Still display-only; `Nocturnal()` keeps the
      built-in name (rule 41).
    - **Return to egg** (`tama_life.h`, pure): awake minutes only (resting / asleep never count),
      never away exploring. `PassCause`: untreated sickness for `kSickPassMinutes` 720 awake
      minutes (`sick_awake_min`, reset by any cure) = sickness; else `NeglectScore` = counted care
      mistakes + min(sick episodes / 2, 6) + min(injuries / 2 + defeats / 10, 6) >= `kPassScore`
      20 = neglect (`kExtraCap`: battling or sickness alone never kills; >= 8 care mistakes).
      `PassAway`: `passed` = cause, `choosing_egg`, run / outing / foe cleared, an event (saved at
      once). The page shows **FAREWELL** (name, stage, GEN, age, care mistakes, cause, SAY GOODBYE)
      on every screen + a gravestone in the habitat; `Farewell()` -> the egg picker (MCP `care
      action=farewell`; `select_egg` also works). `ChooseEgg` clears the pet counters; credits,
      trophies, Field Guide, inventory, rooms, furniture and NPC hearts stay. `get_status.life`.
    - **Save fields (v8, no bump):** `cm_base` (old v3 `reserved`), `sick_awake_min` (old
      `reserved7`), `sick_episodes` (old `reserved8`), `injuries` / `passed` / `life_flags` (old
      `reserved10[3]`); every writer zeroed them, so old saves read 0. `Load`: no `kLifeArmed` =
      a pre-PR #59 pet, `cm_base` = its current `total_cm` (an update never kills a pet); a
      `passed` without `choosing_egg` is cleared.

48. **TAMA shots for every attacker, online music routing, SD music hold, HE-AAC radio, Huaiji
    (PR #60)**, from the PR #59 board use. Saves unchanged (tama.sav v8, rpg.sav v2, NVS keys
    untouched, no SD files added). Host-tested by `test_cyberdeck_pr60.py`.
    - **Shots:** `TamaCache` has 4 sprite slots: 0 pet / 1 foe 1 (frame sets + shots, as before)
      and the shot-only `kSlotAlly` 2 / `kSlotFoe2` 3 (no frame buffer, `pack.bin` frames
      skipped with `fseek`, `sprite_state` = missing). Shot A = the pack shot, else loose
      `shot.bin`, else **`shot1.bin`** (same art, the name that pairs with `shot2.bin`); B =
      `shot2.bin`. `RenderBattle` takes `vs::ShotSlotOf(v.from)` for every volley (SPAR / wild,
      ADVENTURE, COLOSSEUM 1v1 / 2v2); `WarmTagShots()` requests slots 2 / 3 with the 2v2
      line-up. Fallback unchanged: fx/shot_<ShotFor>, then the procedural orb. Facing
      (`ProjectileFlip`), tint, timing and `UsesShotB` unchanged.
    - **Online music:** there was never an on-device online library: before PR #24 "play online
      music" reached the voice server's own music service. `self.audio.play_music` is now
      registered **only when a Music API is configured at boot** (`play_music_registered_`;
      `set_music_api` says it takes effect after a restart; a new `/sdcard/music_api.txt` too).
      PR #58's blanket microSD fallback is gone. `self.music.play` = the microSD `/music/`
      library, its description excludes ONLINE requests. DJ mode stays removed.
    - **HOLD: VOICE:** on "tts stop" the app goes idle while the reply's last audio still drains
      (`IsPlaybackIdle()`); the restored MultiNet + the MP3 tab's 15 fps visualizer redraws
      saturated core 0, the p4 opus / audio_output tasks never drained, and the player held until
      the static ANYA tab freed the CPU. Now the writer's `SuppressWakeWord` also covers
      "held while idle", the idle visualizer steps once a second (`Mp3Page::kIdleVizMs`), and an
      idle drain hold is capped at `kDrainHoldCapUs` 6 s (one warning). Voice sessions still hold
      uncapped; the writer's wait contract (rule 10 / PR #51) is unchanged.
    - **HE-AAC radio** (988 FM, Hitz, Fly FM, ICRT are AAC+ on Radio Browser): the decoder's
      reported rate / channels could be the ADTS core rate / mono while it wrote SBR / PS PCM, so
      streams played at half speed an octave low and the slow drain stuttered.
      `stream_util::FindAdts` + `AacOutputShape` (pure) derive the real shape from the frame
      timing (1024 x blocks samples per channel per core-rate frame); a correction is logged
      once per stream (`AAC: decoder reports ... frame timing says ...`). Codec stays 24 kHz mono.
      **Superseded by the PR #61 shape lock (rule 49):** that guess read stereo as mono.
    - **Huaiji FM** (replaced by UFM 100.3 in PR #61): its URL (`lhttp.qingting.fm`) was kept; a live
      stream whose HTTPS connect fails retries once over plain HTTP
      (`stream_util::PlainHttpFallback`), and the audio connect timeout is 10 s
      (`kAudioOpenTimeoutMs`, was 6 s). No new stations, list size unchanged (21).

49. **HE-AAC radio shape lock, Huaiji replaced (PR #61)**, from the PR #60 COM3 log on 988 FM /
    Hitz (`AAC: decoder reports 0 Hz x1, frame timing says 44100 Hz x1 (core 22050 Hz)`, scary /
    ghastly sound + stutter while cpu0 sat at ~20 % and Wi-Fi was PS_NONE). Saves unchanged
    (tama.sav v8, rpg.sav v2, NVS untouched). Host-tested by `test_cyberdeck_pr61.py`.
    - **Root cause:** the board's `esp_aac_dec` fills neither `sample_rate` nor `channel` in
      `esp_audio_dec_info_t` (0 / 0; the "x1" was `max(ch, 1)`). 988 FM (checked live: HE-AAC v1,
      ADTS core 22050 Hz, **stereo** header, ffmpeg: 44.1 kHz stereo) decodes on the board to 2048
      values per frame = stereo at 22.05 kHz with SBR not applied. PR #60 tried the "reported"
      channel count (the fake 1) first and played interleaved L / R as mono at 44.1 kHz.
    - **`AacOutputShape`:** 0 = not reported (then the ADTS channel count first), and only a rate
      of core or 2 x core (SBR) is accepted. A stereo header + 2048 values = stereo at the core
      rate: decoders output the header's channel count, never a downmix.
    - **`AacShapeLock`** (`stream_util.h`, pure, one per stream in `MusicPlayer::aac_shape_`,
      reset in `OpenStream`): a consistent decoder report wins and is kept for the frames it
      reports nothing on; else the frame timing. Locks after `kLockFrames` 8 identical frames; a
      locked shape changes only after `kChangeFrames` 24 identical different ones (short / core-only
      frames never flip the rate or rebuild the resampler).
    - **Log:** once per stream after the lock: `AAC: PCM <rate> Hz x<ch>, <n> values (<bytes>
      bytes) per frame; ADTS core <rate> Hz x<ch>, <b> block(s); decoder reports <r> Hz x<c>; SBR
      yes/no, PS yes/no`; `Stream buffered (..., underruns N)` counts re-buffers since the stream
      opened. Codec stays 24 kHz mono; the resampler and the `music_out` wait contract (rule 10 /
      PR #51) are unchanged. No HE-AAC station has a plain MP3 / AAC-LC URL on Radio Browser, so
      988 FM / Hitz / Fly FM / ICRT keep their lookups (they play the AAC core, so no SBR highs).
    - **Huaiji -> UFM 100.3:** `https://playerservices.streamtheworld.com/api/livestream-redirect/
      UFM_1003_SC` (Singapore, Chinese pop). Checked: 302 to a `*.live.streamtheworld.com` edge,
      HTTP 200 `audio/mpeg`, MP3 96 kbit/s 44.1 kHz stereo, decodes cleanly; Radio Browser checks
      OK. Same 21-station list, region Singapore. The PR #60 plain-HTTP retry stays (generic).

50. **Calm plain-MP3 stations, stream freeze guard (PR #62)**, from the PR #61 board test (UFM 100.3
    clean; 988 FM / Hitz / Fly FM still stuttering; Hitz / Fly FM froze the deck). Saves unchanged
    (tama.sav v8, rpg.sav v2, NVS untouched). Host-tested by `test_cyberdeck_pr62.py`.
    - **Stations:** the HE-AAC presets 988 FM, Hitz, Fly FM and ICRT (all AAC / AAC+ on Radio
      Browser, revma / streamtheworld AAC mounts) are gone. New "Calm / sad / soothing" group, each
      checked live (one HTTP/1.1 200, `audio/mpeg`, MP3 128 kbit/s 44.1 kHz stereo, ~0.8 MB decoded
      with 0 errors, the board's User-Agent): **Mandopop Love Songs** and **Cantopop Love Songs**
      (`drive.uber.radio/uber/lrmandopop|lrcantopop/icecast.audio`), SomaFM **Lush** (mellow female
      vocals) and **Folk Forward** (acoustic), `http://ice1.somafm.com/...-128-mp3` like the other
      SomaFM presets. UFM 100.3 unchanged; still 21 rows, all <= 128 kbit/s (PR #26). Rejected:
      YES 933 / LOVE 97.2 MP3 mounts (geo-blocked: 302 to a placeholder clip outside Singapore),
      88.3JIA (FLV-wrapped), 192 kbit/s Chinese-classics streams (PR #26 cap).
    - **Freeze cause:** the stream decoder (`music_dec`, core 1, prio 6) outranks LVGL (3) and only
      blocks when the PCM ring is full, buffering or stopped. An AAC+ stream it decodes slower than
      real time (or one that yields no PCM) never fills the ring, so the task never blocks: LVGL and
      IDLE1 starve (frozen UI) while the audio underruns (stutter). Fetch-side waits (redirects,
      10 s timeouts) run on core 0 and only delay.
    - **`stream_util::DecodeGuard`** (pure): while streaming, `PlayerTask` sleeps one tick
      (`vTaskDelay(Ticks(10))`, rule 11) after `kYieldAfterUs` 50 ms of back-to-back decode passes;
      `OnPump(now, busy_us, audio_us)` (busy = time inside `PumpAudio`, audio = PCM it produced via
      `Output`) returns `kTooSlow` after 2 x 4 s windows at >= 70 % busy and < 90 % real-time
      audio, `kNoAudio` after 8 s and 200 decode calls with no PCM; `StreamGate` stops a stream
      with no audio body 20 s after opening (`OpenExpired`). A fault logs `Stream guard: <reason>
      (N yields)`, sets the stream error and drains -> `OnTrackEnd` -> stopped (or the online
      queue's next item). Network starvation is a wait (no decode calls) and never counts; SD files
      are untouched. The writer (`music_out`) and its wait contract (rule 10 / PR #51), core pinning
      and priorities are unchanged.

51. **Wi-Fi OFF crash with a radio socket open (PR #63)**, from a COM3 log on the PR #61 build
    (stop the radio, SET, Wi-Fi OFF -> `Guru Meditation ... Core 0 panic'ed (InstrFetchProhibited)`,
    PC 0, right after `MQTT: Network down` / `Wake word parked (offline)`). Saves unchanged
    (tama.sav v8, rpg.sav v2, NVS untouched). Host-tested by `test_cyberdeck_pr63.py`.
    - **Decoded backtrace** (CI ELF `a30db0e56...`, commit `92c5884`): the `net_audio` fetch task,
      `FetchTask -> RunStream -> esp_http_client_read -> esp_tls_conn_read -> mbedtls_ssl_read ->
      lwip_recv_tcp -> pbuf_free -> esp_pbuf_free -> 0x0`. Not MQTT and not the wake word park.
    - **Cause:** esp-wifi-connect's `WifiStation::Stop()` calls `esp_netif_destroy_default_wifi()`.
      A stopped / paused live stream keeps reading until its loop sees `stop`, so its socket still
      held received Wi-Fi RX buffers (custom pbufs pointing at the netif); freeing one afterwards
      called the destroyed netif's free hook (NULL).
    - **Fix:** `ApplyWifi(false)` stops the station only after `NetworkSocketsClosed()`: the first
      call runs `net::BeginNetworkOff()` (no new `Conn::Open`, `HttpGet` and every `RunStream` loop
      end after their current read, a stream fails with `Wi-Fi off` so the player stops) and
      `Application::PrepareNetworkDown()` (`protocol_->OnNetworkDown()`: the MQTT client closes
      while the netif still exists). `net::Busy()` = any open `esp_http_client` (`g_open_conns`,
      counted in `Conn::Open` / `Close`) or a running fetch job; while busy the `net_off` esp_timer
      re-runs `ApplyWifi(false)` on the main task every `kNetOffPollMs` 50 ms (never blocks the
      main loop), giving up after `kNetOffWaitMs` 12 s (`stream_util::NetOffStepOf`, pure; longer
      than the 10 s audio read timeout). Wi-Fi ON cancels a pending OFF (`net::EndNetworkOff()`).
      Logs: `Wi-Fi off: network sockets closed (N ms), stopping the station` (or the 12 s warning).
    - Never call `StopStation()` / destroy a netif while an HTTP, TLS or MQTT socket may still be
      open. Core pinning, priorities, the PR #59 / #51 MQTT drops and the PR #62 guard are unchanged.

52. **CITY HUB replaces the top-bar tabs (PR #64)**, for mistaps: the 58 x 20 px tabs had a 14 px
    ext click area on every side, so neighbours overlapped by 26 px (the right one won) and the top
    14 px of every page went to a tab. Saves, NVS, SET rows, tasks, cores and priorities unchanged.
    Host-tested by `test_cyberdeck_hub.py`.
    - **Hub** (`hub_layout.h`, pure): `kTabHub` (= `kTabCount`, not a page, so every `active_tab_ ==
      kTabX` check reads false and all page timers pause) shows one 640 x 150 city picture with five
      124 x 142 building hitboxes (`BuildingRect`: x 2 / 130 / 258 / 386 / 514, page y 4-146, 4 px
      gaps, ext click 0, no overlap), Tab order ANYA, TAMA, RPG, MP3, SET. Boot opens the hub;
      lock / wake keeps the view; HENSHIN and music still open their views.
    - **Back:** a `< HUB` sign inside the top bar (x 2-70, the old tab slot; nothing drawn over a
      page) + the view title. Its transparent hitbox (last child of the bar) is 76 px wide and
      reaches `BackDepth()` into the page: ANYA / MP3 / SET 28, TAMA 28, RPG 12; **0 while
      `GameRealtime`** (a TAMA fight on the VS screen / RPG combat), so meter and lane taps never
      leave the game. Each corner holds no tappable control; resized only when the depth changes.
    - **Art** (`hub_art.h`, `hub_art_data.cc` from `tools/hub_art.py`): 8-bit palette indices +
      256 RGB565 colours in flash (~96 KB), expanded once at `SetupUI` into a 192,000-byte PSRAM
      frame (no PSRAM = plain bordered building tiles with labels). Only art the user owns goes in;
      the source picture isn't committed.
    - **Zero idle cost:** no `lv_timer`, no animation, no frame hash; an idle hub sends no frames.
      A tap = the press frame (2 px glow border) + the view cut (no slide / fade: in FULL render
      mode every animation frame is a whole render + a ~24 ms core 0 flush). TAMA's alert is a
      static red `!` over the pet house (and a red back sign) instead of the 0.5 s tab blink.
    - Diag / status: `UI diag` / `UI spike` say `HUB` (`TabName`), `get_status.active_tab` `HUB`.
      `CYBERDECK_HUB_UI 0` in `config.h` rebuilds the old tab bar (rollback switch).

53. **Ribbon top bar, tuned hub art, four retired TAMA slots (PR #65)**, from a photo of PR #64 on
    the board (washed-out, soft city art; plain cyan "CITY HUB" text + cyan divider). Saves unchanged
    (tama.sav **v8**, same size; rpg.sav v2; NVS untouched). Host-tested by `test_cyberdeck_pr65.py`.
    - **Top bar (hub UI):** `hub::kBarColor` 0x1D1B2C slate purple, a 1 px 0x100F1A seam instead of
      the cyan line, steps in 0xA49EC8, 6 px gaps; indicator order unchanged (DND, Wi-Fi, BT, mute,
      battery, temperature, clock, steps). `CYBERDECK_HUB_UI 0` keeps the old bar.
    - **Ribbon** (`hub_ribbon.h`, pure, constexpr): a 68 x 20 red swallowtail ribbon (body, highlight
      / shade rows, tails 4 px lower with a 3 px notch, fold edge + fold pixels, 1 px dark outline)
      computed at compile time into `kRibbonPx` (RGB565 in flash .rodata, drawn on the bar colour: no
      alpha, no RAM, no boot work). `MakeRibbon()` shows it with a centred label: "HUB" on the hub (a
      banner, not a button), "< HUB" as the back sign (same 68 x 20 spot, the 76 px hitbox and
      `BackDepth` unchanged). TAMA alert = yellow back-sign label (the ribbon is already red).
    - **Art** (`tools/hub_art.py`): PR #64's asset was an exact copy of the source (same mean
      brightness, byte order and palette fine), so the paleness is the IPS panel lifting shadows /
      midtones; its crop (2000 x 450 -> 640 x 150) was also 4 % squeezed across. Now the crop must be
      640:150 within 0.5 % (`--allow-stretch` to override); the committed art uses `--crop
      40,50,1960,500` (exactly 3x), box filter, black point 16, gamma 1.2, contrast 1.12, saturation
      1.22, unsharp 60 %, then median cut 256 colours, no dither. All pre-baked: same 96 KB flash +
      192,000-byte PSRAM frame, zero frames idle, a tap = press frame + cut.
    - **Retired slots** (`tama_data.h`): egg1_04 / egg2_04 (Stage III) and egg1_12 / egg2_12
      (Stage IV). Their `kSpecies` rows stay (140-row layout, slot numbers, tools). `SlotRetired`,
      `LiveLocal` (04 -> 03, 12 -> 11: the nearest live slot of the same stage), `LiveSpecies`,
      `LiveSlotOfStage`, `kSpeciesLive` 136. Applied to `NextLocal` (built-in branches and SD
      `evo_rules.txt` targets), `RandomOfStage` / `WildFoe`, the built-in adventure / cup picks
      (`PickOfStage` skips them), SD `adventure.txt` / `colosseum.txt` rows (`AdventureFoeOf` /
      `CupRoundOf`), `tag_ally`, `MarkGuide`, the Field Guide total and `custom_rule_next`.
      `Engine::MigrateRetired` (every `Load`, NVS and SD, idempotent) moves the pet, a waiting wild
      foe and Field Guide seen / beaten bits to the live slot; nothing else changes.

54. **RPG v2 asset contract (PR A of the RPG v2 rewrite)**. The owner authorised overwriting the Phase 4
    lane RPG (rules 33-34) over PRs A-D; PR A only adds the contract, so the running tab, saves
    (rpg.sav v2, tama.sav v8) and NVS are unchanged. Spec: `docs/RPG_V2_ASSET_SPEC.md`. Host-tested
    by `test_cyberdeck_rpg_v2.py`.
    - **Pure, no heap** (`namespace rpg::v2`; no ESP-IDF / LVGL; a test greps): `rpg_sprite_bin.*`
      (RPGS v1: "RPGS" u8 1 u8 0 u16 w u16 h LE, w*h RGB565 LE, ceil(w*h/8) MSB-first mask, 1 =
      opaque; 1..128 px; exact length, else `BinError` kBadMagic / kBadVersion / kBadFlags /
      kBadSize / kTruncated / kTrailing / kBufferSmall / kMissingFile; `ProbeSpriteFile` ->
      caller-sized buffers -> `LoadSpriteFile`), the 640 x 150 RGB565 map streamer (`MapReader` /
      `ReadMapRow`: exactly 192,000 bytes, one row per read, never a 192 KB buffer),
      `rpg_asset_paths.h` (`/sdcard/rpg_assets/` mobs / npcs / items / maps / ui), `rpg_world_defs.h`,
      `rpg_loot_types.h`. `rpg_v2_contract.cc` only compiles the headers into the firmware
      (removed by PR B). `scripts/rpg_v2_format.py` is the Python reference codec.
    - **Safe zones vs hunting grounds:** `hub_city` + `camp_1..6` = NPCs only (no mobs, no loot);
      `map_1_1` .. `map_6_3` (23) = mobs + loot only. `detail::WorldValid()` is `static_assert`ed;
      spawn code must go through `CanSpawnMob()` / `CanSpawnNpc()`; `LootTierOf()` = region or 0.
    - **Loot:** 6 rarities, 4 weapon classes + consumables x 100 (`w_van_` / `w_str_` / `w_cip_` /
      `w_gho_` / `c_` + 3 digits), number bands 1-30 / 31-55 / 56-75 / 76-88 / 89-96 / 97-100 by
      rarity, per-tier weights out of 10,000 (`static_assert`: rows sum, Rare+ never falls),
      injectable RNG, paths into caller buffers. (Weights / rolling replaced by rule 57.)
    - Old assets coexist: the Phase 4 loader reads only `index.txt` entries with the TMA1 magic, and
      its strips stay at `/sdcard/maps/zone_N.bin`. `.gitignore` adds `*.rpgs`,
      `loot_manifest.json`, `rpg_sheets/`, `sprite_dumps/`, `slice_out/` (plus `rpg_assets/`,
      `*.bin`); never commit converted art.

55. **Save guard after a full flash (save-mirror hardening)**, from a PR #66 board flash at `0x0`
    (NVS erased; the log then showed `Loaded GEN 1 (egg choice)` / `Loaded: Lv 1 Merc` from NVS
    and `... mirrored to /sdcard/save/...`). Saves unchanged (tama.sav v8, rpg.sav v2, NVS keys
    untouched). Host-tested by `test_cyberdeck_save_guard.py`.
    - **Mechanism:** `merged-binary.bin` fills `0x9000..0x1FFFF` with `0xFF` (NVS erased). The old
      rule used the card only when NVS had **no** save, so a boot without the card (or with the
      card failing to mount) saved a new egg / Lv 1 character to NVS, and the next boot with the
      card loaded that and mirrored it over the card. Settings restore only when NVS is empty, so
      they stayed at defaults too. Wi-Fi was never mirrored.
    - **`save_guard.h`** (pure): `Have` = none / fresh / progress per copy, `PickSave(nvs, sd)`:
      NVS progress > card progress > NVS fresh > card fresh > new. `IsFreshPet` = GEN 1 at the egg
      choice with nothing bought, won or stocked (wallet, NPC hearts / met bits and the clock are
      passive: steps and the RPG pay in while the egg waits); `IsFreshRpg` = Lv 1, no EXP / kills /
      patrols / coins / materials / items / promotions / chests (aging and step XP are passive).
      `TamaGame::Load` / `RpgGame::Load` apply it (the card copy is loaded into the engine to
      classify it, then NVS is reloaded if it wins); a card restore is written back to NVS.
    - **`save_file_io.*`** (stdio + POSIX, host-tested on real files): `ReadValid` takes the first
      copy that passes the caller's CRC / format check: `<name>`, a leftover `.tmp`, then `.bak`;
      `WriteReplace` = `.tmp` + fsync, then with `keep_bak` the old file becomes `.bak` (FAT: unlink
      the old `.bak`, rename; a failed rename deletes the old file as before). `SaveMirror` keeps a
      `.bak` on the **first** replace of each file per boot (`bak_settings_` / `bak_tama_` /
      `bak_rpg_`), so `.bak` is the file as the boot found it. Max read 4 KB + header (heap).
    - **Flashing:** updates use the `..._app_0x20000` artifact (`xiaozhi.bin`) at `0x20000`
      (never touches NVS; `erase_region 0xd000 0x2000` if an OTA left `ota_1` selected); it doesn't
      update the `assets` partition. Root `README.md` documents both.
    - Unchanged: the mirror cadence (pet <= 1 / min, RPG per NVS save, settings after each flush),
      `FlushNow` on PWR power-off, no write before `loaded()`, settings restore only into an empty
      `cyberdeck_cfg`.

56. **RPG v2 PR B: core engine, save v3, per-class 3-tier advancement, equipped weapon
    contract.** Overwrites the Phase 4 lane RPG (rules 33-34) under the owner's PR A authorisation
    (rule 54). tama.sav stays **v8**; NVS keys, hardware, power, audio, display and pinning are
    untouched. Host-tested by `test_cyberdeck_rpg.py` (C++ behaviour + wiring) and
    `test_cyberdeck_save_guard.py`.
    - **Pure, host-tested:** `rpg_types.h`, `rpg_data.h`, `rpg_engine.*`, `rpg_save.*`,
      `rpg_index.h`, `rpg_sprite_cache.h`, `rpg_render.*`, `rpg_art.*`, `rpg_art_looks.h` (the old
      art enums, namespace `rpg::look`). No ESP-IDF / LVGL / `fopen` (a test greps).
    - **Classes:** Novice (tier 0, every new / migrated character) + Vanguard STR, Striker DEX,
      Cipher INT, Ghost LUK with titles per `kClassTable[c].titles[0..3]` (Vanguard / Ironclad /
      Aegis Lord, Striker / Deadeye / Storm Ranger, Cipher / Arcanist / Grand Oracle, Ghost /
      Nightblade / Phantom Reaper). `CanAdvance` / `Advance`: tier 1 Lv >= 10 in `hub_city` only
      (picks the class, unlocks the double jump), tier 2 Lv >= 30 in hub or a camp, tier 3 Lv >=
      60 in any safe zone; never a class change after tier 1. `CanEquipItem(player, item)`: a
      Novice equips Common (001-030) weapons of any class + every consumable; tier >= 1 equips any
      rarity of its own class only (advancing unequips an other-class weapon into the bag).
    - **`GetHeroRenderDesc(PlayerState)`** (pure): `hero_sprite_path` (`hero/h_novice.bin`,
      candidates `h_van_0` / `h_str_0` / `h_cip_0` / `h_gho_0` via `index::HeroCandidate`;
      `h_<cls>_<1..3>`), `weapon_sprite_path` (`items/w_<cls>_<001..100>.bin`, empty unarmed),
      `weapon_anchor_x/y` from `kClassTable[c].anchor[tier]` (x mirrored facing left),
      `weapon_layer_behind`, `weapon_swing_deg`, `weapon_offset_x/y`; recomputed from the live
      state, so it changes on the equip tick.
    - **Engine:** fixed 20 ms step (`Update(ms)` clamps to `kMaxFrameMs`), milli-px, gravity, jump
      buffer + coyote time, double jump (tier >= 1), one-way ledges (DOWN + JUMP drops through; it
      wins over grabbing a ladder), ladders / ropes. EVADE `kEvadeIframeMs` 350 / cooldown
      `kEvadeCooldownMs` 1800 (a press mid-evade doesn't restart it). Mobs only in
      `Engine::SpawnMob` behind `v2::CanSpawnMob` (levels inside the map's band), NPCs only in
      `EnterZone` behind `v2::CanSpawnNpc` (one per `npc_roles` bit); respawn 4000-8000 ms per slot.
      Drops (rule 57): `v2::RollKillDrop(LootTierOf(zone), class, rng)` at `kDropPct` 35; bounce, then a 72 px
      magnet or the 2.0 s sweep if the bag has room (a full bag leaves it with one `kBagFull`).
      Bounded `Anim` fields (`bob_y`, `hop_y`, `lunge_x`, `hit_flash_ms`, `shake_x`, `fade_alpha`,
      `npc_prompt_bob`). A knock-out goes to the region camp. Per level 5 AP / 1 SP.
    - **Save v3** (`rpg_save.*`, 320 bytes): `player_class`, `job_tier`, `ap`, `sp`, `str` / `dex` /
      `intel` / `luk`, `map_id[12]` (unknown -> `hub_city`), equipped `weapon` key, 40 `InvSlot
      {key, count, flags}` stacks (consumables up to 99, weapons 1), `reserved[80]`. `ParseSave`
      dispatches on (version, length) and checks the header size: v1 / 184 and v2 / 256 migrate
      (level, EXP, HP, coins, kills, defeats, gifts, steps kept; legacy weapons -> a class by kind
      and a number inside their rarity band, Data-Snacks -> `c_001..003`, the rest -> scrap; an
      equipped non-Common goes to the bag; AP = 5 per past level), v3 / 320 clamps. NVS and the SD
      frame share it. `save_guard::IsFreshRpg` = Lv 1 Novice with no EXP / kills / defeats / coins /
      gifts / drops / scrap / AP / SP / stat points / weapon / items (steps, HP, facing and the map
      are passive). Rule 55's `PickSave`, `.tmp` / `.bak` and one-generation `.bak` are unchanged.
    - **Assets** (`docs/RPG_V2_ASSET_SPEC.md`): `RpgCache` (device) = a pure `cache::SlotTable` (32
      slots, 320 KB budget, LRU, a 500 ms keep window, priority first) + one loader task:
      `ProbeSpriteFile` -> PSRAM buffers -> `LoadSpriteFile`, transparency keyed by `ApplyMask`;
      maps stream row by row (`MapReader`) into one 192,000-byte PSRAM buffer. Missing / corrupt =
      procedural art. The page composes under `RpgCache::Hold()`, then the `RpgGame` lock (the loader
      never takes the game lock while holding the cache lock). `index.txt` / TMA1 are gone;
      `scripts/convert_rpg_sprites.py` is a stub, `scripts/rpg_v2_format.py check <dir>` validates a
      card. `rpg_v2_contract.cc` is removed.
    - **Adapters only (PR C / PR D redo them):** `rpg_render.*` composes platforms, ladders,
      portals, NPCs, mobs, drops and the hero + weapon; `rpg_page.*` keeps the 100 x 44 buttons
      (ATK / JUMP / SKILL / EVADE), the 40 ms timer, the idle compose throttle, the TAMA SFX gate and
      the drawer (GEAR / ZONE / JOB / STATS) rebuilt from `Tick()`; `self.rpg.action` = travel /
      rest / salvage / advance, `self.rpg.claim_chests` answers "retired in RPG v2";
      `safehouse_accent()` stays as a shim (class colour from tier 1) for the untouched display.

57. **RPG v2 audit fixes + balance (before PR C).** From the read-only audit of PR A + PR B.
    rpg.sav stays **v3, 320 bytes** (no field added); tama.sav v8, NVS keys, hardware, power, audio,
    display, `rpg_render.*` / `rpg_art.*` untouched. Host-tested by `test_cyberdeck_rpg.py`
    (`TestBalance`, `TestBagAndSaves`, `TestResolve`) and `test_cyberdeck_rpg_v2.py`.
    - **No dangling sprite pointers:** the page used to keep the previous image's pixel pointer
      while a new one loaded, but the cache may free any slot untouched for 500 ms (drawer open,
      tab hidden, the old region's mobs after a zone change): freed PSRAM was drawn (garbage, not a
      crash). Now `FillSdArt` fetches every SD image again each compose under `RpgCache::Hold()`
      through `SpriteHeld` -> `SlotTable::Resolve`: the page keeps only the PATH drawn last
      (`held_*`); while the wanted path loads, the held one is drawn only if `Peek` finds it still
      ready (and touches it), else nothing / procedural. Mob / NPC holds are dropped on a zone
      change. Never keep a `RpgCache::Image` across frames.
    - **Save throttle:** the engine flags urgent saves (`save_wanted_`: defeat, zone change,
      advancement, stat points, equip, gifts, salvage) and routine ones (`save_routine_`: kills,
      level-ups, pickups, potions, steps). `RpgGame::Service` writes urgent ones on the next
      tick and routine ones at most every `kRoutineSaveMs` 30 s (`rpg::SaveThrottle`, pure);
      `FlushNow` (PWR power-off / shutdown) bypasses it. Rule 55's restore order and `.tmp` /
      `.bak` rotation are unchanged.
    - **Event queue** `kEventQueue` 32 (was 16: a 120 ms catch-up step could drop FX / SFX events).
    - **EXP table:** `ExpToNext(L)` = `balance::kExpToNext[L]` from `rpg_balance_tables.h`,
      GENERATED by `scripts/rpg_balance.py` (`--check` in the host test; `--table` prints it):
      planned kills per level (Lv 1-9: 3 -> 25; 10-29: 60 x 1.05^(L-10); 30-59: 180 x 1.045^(L-30);
      60-119: 700 x 1.04^(L-60)) x the best mob EXP for that level. 119 strictly rising entries,
      0 at Lv 120 (`static_assert`; `ParseSave` sets EXP 0 at the cap). At ~12 kills / min: Lv 10
      ~11 min, Lv 30 ~3 h, Lv 60 ~18 h, Lv 120 ~250 h. Existing saves keep their level (EXP
      clamped below the next level).
    - **Mobs follow their level** (`rpg_data.h`, pure): `MobHp` = 3 x `ExpectedAtk(level)` (all
      AP in the main stat, `ExpectedWeaponPower` 0 under Lv 5, then 6 + L/2), `MobAtk` = ~7 % of
      `ExpectedMaxHp` + `ExpectedDefense` (rounded), `MobExp` = region base 8 / 20 / 40 / 70 /
      110 / 160, +5 % per level above the region's lowest level (max +100 %), each x the mob's
      `pct` (90 / 100 / 110, replacing the old fixed hp / atk / exp columns). Host test: 2-4 hits
      and 5.5-8.5 % of max HP per hit at every level. Steps stay Athletics HP only (+50 cap).
    - **Drops** (`rpg_loot_types.h`, PR A contract updated): `kDropPct` 35 (+10 with the care
      buff), then `kDropSplit` 55 % consumable / 20 % scrap (`ScrapPerDrop` 1-4 straight into the
      pouch, `EventType::kScrap`) / 25 % weapon. Separate per-tier `kWeaponWeights` (Legendary from
      tier 3, Mythic 2 / 10 / 25 in tiers 4-6) and `kConsumableWeights` (Epic max below tier 4);
      `RollKillDrop` / `RollWeapon` / `RollConsumable` replace `RollDrop` / `kConsumableShare`.
    - **Stacking:** consumables map to one canonical number per rarity and HP / MP type
      (`ConsumableNum`, `CanonicalItem`: HP 001 / 031 / 056 / 076 / 089 / 097, MP 003 / 033 / 057 /
      078 / 090 / 099); `AddItem` canonicalises, `Engine::Load` merges an older bag
      (`CompactConsumables`, counts kept, same layout).
    - **SALVAGE ALL:** `Salvageable()` = Common / Uncommon weapons, plus Rare weapons of another
      class once classed (job_tier >= 1); a Novice keeps its Rares; Epic+ never. The RPG's 250 CR /
      day cap (`kRpgDailyCapValue`) is untouched; there is still no RPG shop.

58. **RPG v2 PR C: full-width renderer, drawn touch controls, weapon swing overlay.** rpg.sav stays
    **v3, 320 bytes**; tama.sav v8, NVS keys, hardware, power, audio, pinning and the display driver
    untouched. Host-tested by `test_cyberdeck_rpg.py` (`TestControls`, `TestSwingAndFx`,
    `TestFeel`, `test_pr_c_view_wiring`) and `test_cyberdeck_rpg_v2.py`.
    - **One 640 x 150 view** (`art::kLaneW` 640, was 430 + a 210 px LVGL panel): the page is one
      PSRAM RGB565 image; `render::ComposeLane` draws the world, then `render::ComposeHud` draws
      the controls / bars / corners into the same frame (no LVGL widgets on the view but the
      message label and the drawer). The feet line is **y 112** (`kGroundY`, `art::kFeetY`; was
      134), so the HUD band sits under the hero. Jumping off a high ledge can briefly leave the top.
    - **Controls** (`rpg_controls.h`, pure, `static_assert(detail::LayoutValid())`): every hit box
      >= 44 x 44, inside the view, no overlaps, clear of the `< HUB` corner (rule 52's 76 x 12),
      skins inside hit boxes. D-pad `{0,52,124,98}` (keys 28 px, dead zone 8, dominant axis,
      horizontal wins ties), quick bar SKILL / HP / MP / MENU `(226 + 46i, 100, 46, 50)` (skins 34
      px), JUMP `{412,60,76,90}`, EVADE `{488,60,76,90}`, ATTACK `{564,60,76,90}` (round skins 42 /
      42 / 52). Icons go through `InnerOf` (round = inscribed square, square = minus border 2) + 2 px
      pad and `FitIcon` (integer nearest-neighbour scale, else a centred clip, never squeezed);
      quick-bar micro text keeps its own bottom 8 px (`SlotIconArea` / `SlotTextArea`).
    - **Single touch** (`controls::Mapper`): the panel reports one point, so no two-finger combos.
      Press-down fires JUMP / EVADE / ATTACK / SKILL / the scene (interact); the D-pad is captured
      (the direction follows the thumb past the pad); UP presses interact once; a DOWN tap < 250 ms
      = `Press::kDrop` (drop through a one-way ledge; a held DOWN climbs); a held ATTACK re-arms its
      press every tick; potions / MENU act on release inside (slide off = cancel); a tapped skin
      stays lit `kFlashMs` 140. The page feeds it from `LV_EVENT_PRESSED / PRESSING / RELEASED /
      PRESS_LOST` and sends `hold()` / `TakePresses()` to the engine after each event and every
      tick; the drawer opening `Cancel()`s it (the only pause gate). Scene touches (rule 44) = any
      control press but MENU.
    - **Engine feel:** an ATTACK press is buffered 200 ms (`kAttackBufferMs`) through the cooldown;
      no target on the facing side -> a mob in reach behind turns the hero around; a swing that hits
      nothing (or any swing in a safe zone) pushes `EventType::kMiss` (swish particles), so no tap
      is silent. `QuickPotion(mp)` / `PotionCount(mp)` feed the HP / MP slots.
    - **Weapon overlay:** `RebuildHero` draws empty hands (`art::kNoWeapon`); the equipped weapon
      is `render::WeaponSwing`: 4 fixed angles (-45 / 0 / 45 / 90, `SwingFrameOf` nearest)
      inverse-rotated once per `SwingKey` (item, source procedural / SD, w, h) into the page's own
      4,608-byte PSRAM buffer, inside `FillSdArt` under `RpgCache::Hold()`; unarmed = `Clear()`,
      hidden the same frame. `PlaceWeapon` = feet + anchor (hero bottom-centre; the old
      `feet_y - anchor_y` sign bug is fixed) + integer offsets, mirrored facing left, behind / in
      front per `weapon_layer_behind`. No per-pixel rotation in the frame loop, no cache pointer kept.
    - **Caps:** mobs 6, ground loot 8 (the oldest replaced), `FxList::kMax` 12, `ParticleList::kMax`
      16 (oldest by emission serial replaced). SD sprite caps by folder (`rpg_index.h`
      `SpriteCapOk`, checked in `RpgCache::LoadSlot` before allocating; over = missing): hero <= 8
      frames of 48 x 48, mobs <= 3 of 64 x 64, items 24 x 24, NPCs 32 x 48; worst case per map
      static-asserted <= 200 KB (`kMapSpriteBudget`) inside the 320 KB cache. RPGS v1 width limit
      384 (`kSpriteMaxW`, C++ + `scripts/rpg_v2_format.py`), height still 128.
    - **Map fade** (`render::MapFade`): while the zone's SD map streams in, a dark view for at most
      `kHoldMaxMs` 300, then the procedural backdrop; a map that arrives after a dark hold fades in
      over 120 ms (`Darken`); a ready map shows at once; a missing one never waits. An SD map is drawn
      opaque (no lane clear, no colour key).
    - **Frame loop:** zero SD reads and zero heap allocation (the swing buffer is allocated once in
      `Build`). Idle throttle (rule 43 / 44), `RedrawGate`, the SFX gate and the engine's 40 ms steps
      are unchanged; a held control, a pressed-skin echo, FX or a fade-in keep full rate.
    - **Diag:** `UI diag` adds `psram N KB (largest M KB)` (`heap_caps_get_largest_free_block`).

59. **RPG v2 SD asset fixes (PR C follow-up)**, from the user's card audit (mobs / NPCs named
    `m_NNN` / `n_NNN` never loaded, the hero faced the wrong way and never animated an attack, no
    `hub_city` / camp maps, blurry slices). Saves / NVS / hardware untouched. Host-tested by
    `test_cyberdeck_rpg_assets.py`. Spec: `docs/RPG_V2_ASSET_SPEC.md` (SD layout, index.txt, facing).
    - **Names** (`rpg_index.h`, pure): `FileCandidate` = `index.txt` alias -> canonical
      (`mob_<r>_<n>`, `npc_<role>`) -> numbered (`mobs/m_%03d` = (r-1) x 3 + n, `npcs/n_%03d` = role
      + 1). `RpgCache::LoadIndex()` reads `/sdcard/rpg_assets/index.txt` once (<= 16 KB, <= 160
      entries, PSRAM, loader task) before Tier 1; maps look up the alias too (`hub_city=maps/...`).
    - **Facing:** hero / mob / NPC art faces **right** by default (items too); `left` / `right`
      after an index entry or `<folder>/facing.txt` overrides. `Image::faces_left` defaults to false
      (it was true, so right-facing art mirrored opposite to the weapon). The body keeps
      `MirrorFor(facing_left, faces_left)`; never assume left-native RPG art again.
    - **Hero frames** (`HeroFrameFor`, `HeroAct` in `HeroRenderDesc`): 0 idle, 1-4 walk, 5 wind-up,
      6 strike, 7 hurt (`PlayerState::hurt` = the first 250 ms of the hurt i-frames); short strips
      fall back (attack -> frame 1, hurt -> strike); <= 5 frames get `HeroNudgeFor` (-1 px lean,
      +3 px / -1 px lunge). The weapon swing (rule 58) is unchanged.
    - **Lv 10 look:** `NoviceLook` = tier 0, Novice or level < `kTierLevel[1]`: only
      `hero/h_novice.bin` (the old `h_<cls>_0` Novice fallbacks are gone); Lv 10+ `h_<cls>_<tier>`
      then `h_<cls>_0`.
    - **Maps:** raw 192,000 bytes or RPGS-framed 640 x 150 (204,010; mask ignored).
    - **Diag:** `UI diag: RPG asset missing | too big | bad ...` (names tried, `DescribeCap`,
      `DescribeBinFile`), `UI diag: RPG map <zone> loaded | missing | bad`, and `UI frame` on the
      RPG tab ends with `rpg art N ok M missing B bad, map ..., index N` (noinline helper, tail
      buffer unchanged).
    - **`scripts/slice_rpg_sheets.py`** (Pillow only, runs on the user's PC): border-colour
      background, speck / neighbour removal, median + area reduce + unsharp + palette snap, feet on
      the bottom row, maps cropped to 640:150 (no stretch), `index.txt` with the mob / NPC picks
      (never the tankard innkeeper `n_033`). Outputs stay off the repository.

60. **RPG v2 board fixes (PR #72)**, from the PR #71 COM3 log (art loading fine; map flash, LEFT
    "moving right", dropped ATTACK taps, backwards weapon, render 24-30 ms / `slowest cb rpg` 21-35
    ms / touch gap 70-83 ms). rpg.sav v3, tama.sav v8, NVS keys, hardware, power, audio, pinning and
    the control layout (rule 58) untouched. Host-tested by `test_cyberdeck_pr72.py`.
    - **Map flash:** the map loaded after every mob / NPC sprite, so the 300 ms dark hold ran out
      and the procedural backdrop showed first. Now the saved zone's map is Tier 1, a wanted map
      loads before every non-priority sprite, and `RpgCache::MapFound()` (file opened, rows
      streaming) keeps `MapFade` dark up to `kHoldFoundMaxMs` 1500; missing / bad / no card = the
      built-in backdrop at once (unchanged). `RpgCache::busy()` (Tier 1 or a map stream) makes
      `SaveMirror::Task` wait in 50 ms polls, at most `save_guard::kDeferCapMs` 2 s (`DeferMs`,
      pure); `FlushNow` (power-off) never waits.
    - **"LEFT moves right":** `CameraX` jumped 128 px on every turn (look-ahead 2/5 vs 3/5 of the
      view), so the hero and world lurched right in one frame. The engine now eases the camera
      (`Engine::StepCamera`, 1/6 of the gap per 20 ms step, never slower than the hero walks, snapped
      on `EnterZone`); `camera_x()` feeds the renderer. Input: `OnShown` cancels a press left over
      from another view, `ReleaseIfLifted` releases the mapper when LVGL's pointer reads released
      (a lost RELEASED; counted as `lost releases` in `UI frame`), and a LEFT / RIGHT tap shorter
      than `kMinWalkMs` 60 still walks that long (`Mapper::HoldAt`).
    - **ATTACK taps:** a tap early in the 420 ms cooldown expired with the 200 ms buffer; now
      `attack_buf_ms_ = max(kAttackBufferMs, attack_cd_ + step)`. A press + release between two
      engine steps was already latched (`TakePresses` after `Up`; host-tested).
    - **Weapon:** `index::DefaultFacesLeft(kItem)` was true, so the swing builder flipped the
      up-right icons backwards; items now default right (`kOther` stays left). The swing frame's
      grip (`kGripX/Y` -7, +7 from the centre, turned per frame by `GripOf`) lands on the hand;
      anchors scale with the drawn hero height (`PlaceWeapon(..., hero_h)`, 32 px authored); 8-frame
      strips use `kStripHand[frame]` (measured on the weaponless strips: idle (8,-20), strike
      (18,-28)) via `StripHand` / `PlaceWeaponAtHand`. Guns / bows aim level at `kRangedLevelDeg` 45.
    - **Frame cost:** the 192 KB frame hash is skipped while anything animates (walking, hold,
      attack, pressed skin, FX, fade, combat: the frame changes anyway); `rpg_profile.h`
      `TickProfile` adds ` rpg ms upd a/m lane a/m hud a/m hash a/m (hash skip n/ticks), lost
      releases N` to `UI frame` on the RPG tab (averages / worst since the previous line).
    - **Slicer:** `HERO_STRIPS` (`hero_strip_<novice|van|str|cip|gho>.png` -> 384 x 48, 8 frames of
      48 x 48, shared crop / scale / palette, feet on row 47) and `SAFE_MAPS` (`map_hub_city.png`,
      `map_camp_1..4.png` -> `maps/<zone>.bin`, walkway row per map on y 112 via `fit_ground`, no
      stretch); `index.txt` points those zones at their own files, `camp_5` / `camp_6` keep the
      hunting-map rename.

61. **RPG v2 ranged shots, dead-zone camera, jump carry (PR #73)**, from the PR #72 board log (art
    9 ok / 0 missing, `lost releases 0`, yet LEFT still "kept going right"; bows / guns only swung;
    no running jumps on the single-touch panel; `rpg ms lane 7.9 hud 2.5 hash 2.6`). rpg.sav v3,
    tama.sav v8, NVS keys, hardware, power, audio, pinning, the control layout (rule 58) and the
    FX / particle caps (12 / 16) untouched. Host-tested by `test_cyberdeck_pr73.py`.
    - **"LEFT keeps going right" (supersedes rule 60's eased camera):** the look-ahead target moved
      128 px on every turn and PR #72 panned toward it ~10x faster than the hero walks, so after a
      LEFT press the world scrolled right and the hero slid right on screen for ~0.4 s while walking
      left. Now a **dead-zone camera** (`kCamWinL` 240 / `kCamWinR` 400 screen px): the view moves
      only as far as the hero pushes past the window, never against the walk; a new map centres the
      hero. Melee and ranged auto-turn (a mob behind) never run while LEFT / RIGHT is held.
      `MoveStats` (engine, reset on read) -> `UI frame` `move L a R b turns t against vx v screen s,
      carried jumps c`: `screen` must stay 0, `vx` counts knockback only.
    - **Ranged weapons** (weapon reach >= `kRangedReach` 100: Striker bows / guns, Cipher foci) fire
      a real projectile (`Engine::FireShot`): muzzle 14 px ahead, 18 px up, `kShotSpeed` 480 px/s,
      range = reach + 90 px, fixed pool `kMaxShots` 4 (full = the oldest replaced), swept hit test
      per step (never tunnels), damage rolled at the shot, applied on impact (`DamageMob(..., shot)`,
      `kEvShotBit` in the event's b), despawn on a hit / range / map edge. `EventType::kShot` = a
      muzzle-flash FX (kind 6) + 3 sparks and a click; shots are drawn from engine state (class
      projectile art, `ProjectileFlip`, a short trail). Skills stay hitscan with the old cosmetic
      shot. Melee is unchanged.
    - **Jump carry:** a ground jump keeps the held direction, or one released at most
      `kJumpCarryMs` 220 ms before it, for the whole arc (`air_carry_`, air control 85 %); the
      other key in the air takes over; landing ends it; walking off a ledge carries too.
      **Slide-to-jump** (`Mapper`): a D-pad thumb sliding onto JUMP presses it once per entry, and a
      LEFT / RIGHT walk keeps its direction past the pad's right edge (inside the pad, and above /
      below / left of it, the direction still follows the thumb).
    - **Frame cost:** the hash runs only in the idle throttle or after `kHashAfterStillTicks` 25 (1 s)
      still ticks (`NeedHash(idle_redraw, still_ticks)`), never during play; `Blit` has a scale-1
      fast path (clip once per blit, no per-pixel bounds / scale loops; host-checked pixel-identical).

62. **RPG v2 no-direction drift, NPC fallback, hash back-off (PR #74)**, from the PR #73 board log
    (`against vx 14 screen 14`, hero moving with no direction held, the Gatekeeper on the built-in
    figure, `hash skip 307/591` while parked). rpg.sav v3, tama.sav v8, NVS keys, hardware, power,
    audio, pinning, the control layout (rule 58) and the caps (12 FX / 16 particles / 4 shots)
    untouched. Host-tested by `test_cyberdeck_pr74.py`.
    - **Carry latch:** a hit's knock-back hops the hero (airborne ~200 ms), and PR #73 copied any key
      held in the air into `air_carry_`, so lifting the finger after a knock-back kept it sliding
      (often back into the mob). Now only a jump's take-off (held / just-released key) or walking off a
      ledge sets the carry; a key held in the air steers only while held (the other way cancels the
      carry); `HurtPlayer` and grabbing a ladder clear it. Landing still ends it.
    - **Counters:** knock-back / EVADE steps no longer count as `screen` against (`knock N` instead);
      every step with vx != 0 and no direction held is counted by source: `no-dir vx carry / knock /
      evade / tap (the 60 ms short-tap walk, page side) / other` in `UI frame` (`other` must stay 0),
      and `RPG move: vx N px/s with no direction held (source ...)` is logged (at most every 2 s) for
      anything but a carry.
    - **NPC art:** the slicer's alias `npc_gatekeeper=npcs/n_009.bin` resolves first (host test parses
      `index_txt()`; n_033 never used). An NPC whose file may still load draws nothing
      (`LaneAssets::npc_wait`, rule 35: no built-in flash on entering a camp); a confirmed missing /
      rejected file logs `UI diag: RPG asset npc_<key> (<name>) -> built-in NPC art` once per role per
      zone (`RpgCache::StateOf`, no touch).
    - **Hash:** PR #73's still path (>= 25 still ticks, wake word parked) hashed every tick while mobs /
      NPC bobs kept changing the frame. `profile::HashPolicy` backs off 25 ticks after 3 changed
      frames in a row outside the idle throttle; unchanged frames keep skipping flushes. `UI frame`
      adds `same N` (hashes that saved a flush).

63. **RPG v2 release, stun, volume (PR #75)**, from the PR #74 board log (`no-dir vx carry 11` with
    `carried jumps 0`, a direction that felt held after the lift, chain hits from mobs, SET volume
    70 % -> 63 % seen after Wi-Fi OFF). rpg.sav v3, tama.sav v8, NVS keys, hardware, power, audio
    pinning, the control layout (rule 58) and `LCD_SLEEP_ON_LOCK` 0 untouched. Host-tested by
    `test_cyberdeck_pr75.py`.
    - **No ledge carry (supersedes that part of rules 61 / 62):** walking off a ledge used to copy the
      held key into `air_carry_`, so a lift mid-fall kept sliding to the landing (the `carry 11`; PR
      #74 counted `carried_jumps` only for grace jumps). Only a jump's take-off carries now;
      `carried_jumps` counts each arc whose carry moved the hero with no key held (`carry_used_`).
    - **Lift reaches the engine first:** while a D-pad direction is held, `ReleaseIfLifted` calls
      `lv_indev_read` right before the engine step (a lift during a 45 ms render / 140 ms tick gap is
      applied before the catch-up steps; `UI frame` `lost releases N fresh M`), and the lift calls
      `lv_timer_ready` on the page timer (`SetTimer`), so the unlit D-pad and the stopped hero show on
      the next LVGL pass instead of the next 40 ms tick.
    - **No chain stun:** i-frames stay 800 ms with the 60 ms blink. The 150 ms push-back (`kKnockMs`)
      ends early when LEFT / RIGHT is held for `kKnockSteerMs` 80 or EVADE is pressed (`knock_cut_`;
      EVADE keeps the i-frames); every mob's `attack_cd` is raised to the blink + `kPostHitGraceMs`
      300 on a hit, so no second contact hit lands within 1.1 s (two mobs can't hit back to back).
    - **Volume single source:** the codec's `output_volume` (NVS `audio/output_volume`) is the live
      value; `cyberdeck_cfg/volume` is only its SD-mirror copy. `CyberdeckAudioCodec::SetOutputVolume`
      logs `Volume changed: old -> new (reason)` (SET slider, SD settings restore, else the assistant's
      `self.audio_speaker.set_volume`) and bumps `volume_gen()`; `SyncVolumeFromCodec()` (sleep check)
      copies it to cfg and refreshes the SET slider (`volume_book.h`, pure). The Wi-Fi / offline path
      writes no volume (host-checked): the SET slider used to keep a stale value after the assistant
      changed the volume (70 x 0.9 = 63) until the Wi-Fi switch refreshed the page.
    - Offline boot stays in `starting` (§0.4): it is a quiet state like idle in `CyberdeckPower`
      (codecs closed, no PM lock, no MQTT / DNS), so it holds nothing while locked.

64. **RPG v2 lighter knock-back, no save writes under a fight (PR #76)**, from the PR #75 board log
    (`knock 27-30` per fight window; `render 67.3-85.4 ms`, tick gap 201-210 ms while `rpg ms lane 7.5/11
    hud 2.6/4` stayed fast, right before a SaveMirror write). rpg.sav v3, tama.sav v8, NVS keys, the lock
    shutdown sequence, `LCD_SLEEP_ON_LOCK` 0, pinning and the control layout untouched. Host-tested by
    `test_cyberdeck_pr76.py`.
    - **Knock-back:** `kKnockback` 90 px/s (was 140), `kKnockMs` 110 (was 150), hit hop `kKnockHopVy`
      100 px/s (was 150), away from the nearest mob touching the hero (`Engine::NearestTouchingMobX`;
      straight on top = back from the facing). Kept: 800 ms blinking i-frames, the 80 ms hold-to-break-out
      (`kKnockSteerMs` < `kKnockMs`), the instant EVADE cancel, every mob waiting the blink + 300 ms.
    - **Render spike cause:** the RPG routine save ran mid-fight. An NVS commit pauses the flash cache on
      both cores, so LVGL's render on core 1 stalled (the SaveMirror write was the card copy of that save).
      FULL render mode redraws the whole frame for any invalidation, so dirty-rect size was not the cost.
    - **Saves under a fight:** `SaveMirror::SetCombat` (= GameRealtime: RPG lane combat with the drawer
      closed, a TAMA fight on the VS screen). While on: RPG routine saves wait until the last write is
      `kCombatRoutineMs` 120 s old (`SaveThrottle::Due(..., combat)`), the TAMA periodic save and the steps
      save up to `save_guard::kCombatHoldCapMs` 120 s (`RoutineSaveHeld`), mirror writes up to
      `kCombatDeferCapMs` 10 s (`CombatDeferMs`, beside PR #72's `DeferMs`). Urgent saves (defeat, zone,
      equip, advancement, TAMA `save_now_`) and every `FlushNow` (PWR power-off, shutdown) never wait.
    - **Diag:** `UI render spike: N ms (<tab>), dirty K area(s) union WxH, rpg fx F particles P, fight
      yes|no, nvs <rpg|tama|settings|steps> during render | N ms before (took M ms) | none, sd mirror ...`
      for one render >= 50 ms (`framepolicy::RenderSpikeGate`, at most one per 2 s; dirty set from
      `LV_EVENT_INVALIDATE_AREA` outside renders; NVS commits marked with `SaveMirror::NoteFlashWrite`),
      logged from the main task.

65. **RPG v2 stuck walk after a map change / slide-out, hero strip pick (PR #77)**, from the PR #76 board
    log (hero sometimes kept walking on Pigeon Rooftops `map_1_2`; the hero looked wrong under the weapon
    overlay). rpg.sav v3, tama.sav v8, NVS keys, the control layout (rule 58), PR #76 combat / save values,
    the lock shutdown sequence and `LCD_SLEEP_ON_LOCK` 0 untouched. Host-tested by `test_cyberdeck_pr77.py`.
    - **Map change:** `EnterZone` cleared only the jump carry; the page never cancelled the touch, so a thumb
      held through a portal (UP) and the dark map load kept walking on the new map, and the old released
      direction could feed a jump carry. Now `EnterZone` drops `hold_`, `last_dir_` / `since_dir_ms_` and
      the push-back, and `RpgPage::Tick` cancels the mapper on the `kZone` event (lift and press again).
    - **Slide-out (supersedes that part of rule 61):** past the pad's right edge a LEFT / RIGHT walk is kept
      only up to `controls::kSlideLaneEndX` (= EVADE's x 488: the quick bar and JUMP are on the way, so
      slide-to-jump still works); a thumb on EVADE / ATTACK stops the hero (still captured, no EVADE /
      ATTACK fired) until it is back on the pad. Slide-to-turn inside the pad unchanged. The `fresh`
      pre-step read releases through the mapper, so the pad skin and the engine hold clear together.
    - **`RPG hold:`** (at most every 2 s): `<why>: dpad_dir, raw x y pressed|released, lane x y, held ms,
      zone id (name)` for a slide-out past the pad, a hold across a map change, or one held > 1.5 s
      (`kLongHoldMs`). The jump carry after a lift (`no-dir vx carry`, 220 ms grace) is by design.
    - **Hero strip:** class tier files `h_<cls>_<1..3>` are single frames from the tier sheets (weapon
      possibly painted in); at Lv 10+ they were picked before the weaponless 8-frame `h_<cls>_0` strip, so
      the hero froze on one frame under the overlay. `index::PickHeroCandidate` prefers a full strip
      (`kHeroStripFrames` 8), a single frame only when no candidate is a strip; a candidate still loading
      is held (never a single-frame flash). Below Lv 10 only `h_novice.bin` (unchanged).
    - **`UI diag: RPG hero: strip <file> <n> frames <h>x<h> (motion strip) | single WxH (tier art ...) |
      missing -> built-in hero, Lv N <title> tier T (novice look), weapon <key> <items/...> | none, overlay
      ok (sd icon) | ok (built-in icon) | skipped (unarmed)`**, once per change (strip, frames, weapon,
      overlay), never while loading.

66. **RPG v2 PR D: advancement quests, stat gates, skill tree, 48 tier weapons, quest log, UI kit.**
    rpg.sav stays **v3, 320 bytes** (the 80-byte `reserved` block holds the new state); tama.sav v8, NVS
    keys, hardware, power, audio, pinning, the lock sequence, `LCD_SLEEP_ON_LOCK` 0 and every control
    rect of rule 58 untouched. Host-tested by `test_cyberdeck_pr_d.py` (+ `test_cyberdeck_rpg.py`).
    - **Save:** `progress::Block` (`rpg_progress.h`, pure, exactly 80 bytes, memcpy `Get` / `Put`):
      done bits (48), 4 active quests + progress, tracked, skill ranks (8), the SKILL-button node,
      AP-reset count, repeatable turn-ins. Old saves read all zero = nothing done; `Engine::Load` clamps
      it (`ClampBlock`); `save_guard::IsFreshRpg` counts it as progress (rule 55). A PR B character
      past a tier counts that tier's class quests as done (`StateOf`).
    - **Advancement** (`CanAdvance`, in order): level (10 / 30 / 60), place (tier 1 hub only, tiers 2-3
      any safe zone), the class quest done, then `kAdvanceReq` on `stat()` (tier bonus included):
      T1 primary 20, T2 primary 50 + secondary 20, T3 primary 100 + secondary 35 (secondary: Vanguard
      DEX, Striker STR, Cipher LUK, Ghost DEX). AP = 5 / level from Lv 2, base 4: each tier needs
      <= 40 % of the AP earned by its level (`static_assert`: 16 / 45, 52 / 145, 102 / 295 AP).
      `Checklist()` feeds the CLASS tab (level, place, stats with a jump to STATS, quest state).
      **AP reset** (`ResetAp`): every spent point back, first free, then 50 scrap; not in combat.
    - **Weapons:** the 600 item numbers map to 48 kinds (4 classes x 6 rarity tiers x archetype A / B =
      lower / upper half of the rarity band; `WeaponInfoOf`, `WeaponName` e.g. "Neon Maul"): level
      1 / 10 / 20 / 30 / 45 / 60, job tier 0 / 1 / 1 / 2 / 2 / 3, A scales the secondary stat 20 + 4 x
      tier %, B the main stat 10 + 3 x tier %. Ranged = reach >= 100 (Striker 240 px, Cipher 210 px,
      rule 61's shots). `EquipLockWhy` adds kJobTier then kLevel on top of the class rule; Load keeps an
      already-equipped weapon (grandfathered). GEAR shows ATK / scaling / range or the lock in red.
    - **Skills:** Novice 2 nodes, each class 6 (A1 = the PR B class skill, innate; P1, A2, P2, A3, P3 over
      tiers 1-3) with prerequisites, level / tier locks, 5 ranks (+15 % each), MP / cooldown, passives
      (HP / MP / ATK %, crit, DEF, skill / evade cooldown, cut capped at 40 %). 1 SP / level;
      `LearnSkill` / `EquipSkill` / `ResetSkills` (free). The SKILL button fires the equipped active node.
    - **Quests** (`kQuests`, constexpr, 48): 12 class (T1 trainer @ hub Lv 8, T2 gatekeeper @ camp_3
      Lv 28, T3 gatekeeper @ camp_4 Lv 58), 6 guide, 10 story (chained), 10 hunts, 4 bounties, 6 daily
      medic patrols (repeatable). Goals: kill a mob kind / in a zone / in a region, reach a zone, spend
      AP, learn a skill, equip, pick up, scrap. `detail::CatalogValid()` `static_assert`s every giver
      stands in its safe zone, kill zones spawn mobs, prereqs point back. No `n_033`, no future-PR
      mechanics (host-grepped). Engine hooks feed progress (`QuestFeed`, cheap: 4 slots); accept / turn
      in / abandon / learn / AP spend / advance are **urgent saves**; kills stay routine (rule 64).
      Rewards: EXP (% of the level's curve), scrap, consumables, coins through the shared wallet
      (`earn::kRpg`, daily cap unchanged).
    - **UI:** NPC markers (gold `!` available, cyan `?` ready, grey `...` in progress; kit art if
      loaded); a quest tracker pill `kQuestHit {232, 0, 176, 44}` (between the `< HUB` corner and the
      HP / MP bars, >= 44 px, `LayoutValid` still `static_assert`ed) opens the QUEST tab on release;
      drawer tabs CLASS / STATS / SKILL / QUEST / GEAR / ZONE (94 px each). The drawer still pauses the
      engine and cancels held input; Tick doesn't compose while it is open, so the dimmed view + 9-slice
      window are drawn **once per opening** (`backdrop_done_`).
    - **UI kit** (`rpg_ui_kit.h`, 28 names + caps; `scripts/slice_rpg_sheets.py --only ui`, checker
      `UI_KIT_CAPS`): `RpgCache::LoadUiKit()` loads the 11 drawn pieces once after Tier 1 into their own
      PSRAM buffers (~46 KB; all 28 <= 96 KB `static_assert`ed), outside the 320 KB sprite cache, never
      evicted, published by `ui_done_`; unwired pieces (panels, bars, banner, coin / pouch / star, 4 tab
      icons, the 4 reserved later-PR tiles) are sliced but never loaded. Missing / oversized = the
      built-in drawing (`UI diag: RPG ui kit N loaded, M missing, R rejected`). Host timing: lane + HUD
      with the pill, markers and kit icons within run-to-run noise of PR C; the window draw (~1.8 lane
      frames) only on opening the drawer.

67. **RPG v2 PR D.1: drawer canvas, GEAR grid with SD item sprites, SKILL bind fix, 24 kit pieces,
    drawer save debounce** (from the PR #78 board photos at Lv 10 / `map_1_3` and its COM3 log).
    rpg.sav **v3, 320 bytes**, tama.sav v8, NVS keys, hardware, power, audio, pinning, the lock sequence,
    `LCD_SLEEP_ON_LOCK` 0 and every control rect of rule 58 untouched. Host-tested by
    `test_cyberdeck_pr_d1.py`.
    - **Hero washed out:** asset side. The slicer keyed every pixel of the sheet's border colour, so
      enclosed body areas of the same colour became transparent. `slice_rpg_sheets.solid_subject` fills
      every enclosed hole of the subject mask (strips and tier cells), at full size and again on the final
      48 px alpha (the 6x reduce closes thin arm / torso gaps into new enclosed holes). `UI diag: RPG hero` adds
      `alpha 1-bit mask, f0 opaque N px, holes H` (`cache::FrameAlpha`; `(re-slice)` above 8). The
      renderer (key blit, 800 ms blink, strip pick) was already right.
    - **SKILL:** `progress::BindStateOf` (passive / learn first / set / equipped), `CanUnbind`,
      `BindLabel`. `Engine::EquipSkill` names every refusal (the innate skill's button was dim and a re-bind
      said nothing: "dead"); EQUIPPED on a hand-bound node unbinds back to the innate skill. 2 x 2 pages of
      290 x 40 cells (`rpg_drawer_layout.h`, `static_assert`ed: nothing clipped) + a 48 px pager.
    - **Drawer canvas:** every fixed piece of chrome (kit window cached once in `win_px_` 192,000 B PSRAM,
      steel buttons / tabs / cards, grid + slots, banners, tab icons, item sprites, kit frames) is drawn
      into `frame_` by `ComposeDrawerCanvas` once per rebuild (tab / page / selection) and again only
      while an item sprite is still loading (every 5th tick). LVGL widgets are transparent hit areas +
      labels (rows: 1 px border, no radius / fill). An idle drawer sends no frames.
    - **GEAR:** `drawer::SortBag` (rarity descending), 4 x 3 kit slots (36 px = the grid panel's cell
      at 2x), 12 a page + pager, the real `items/w_<cls>_<NNN>.bin` via `RpgCache::Sprite` under `Hold()`
      (built-in icon only for a confirmed missing file, nothing while loading), 2x sprite on the steel
      detail card, EQUIP / USE / UNEQUIP, GIVE ANYA, SALVAGE. `UI diag: RPG items: N from SD, M built-in`.
    - **Kit:** 24 of 28 pieces wired (`uikit::kWiredCount`, the 4 `pf_*` stay); `BuildHudKit` box-scales
      once into `hud_px_` (16,384 px = 32 KB PSRAM): quick-bar icons (gears, potion, blue potion, bag),
      the bars at 92 x 10 (full + darkened copies, `DrawKitBar` splits at `BarFillColumn`), tab icons,
      coin / pouch / star. Banner: drawer titles, the GEAR card, and LEVEL UP / CLASS ADVANCED / QUEST
      COMPLETE over the view for 1.8 s.
    - **Render spikes:** `UI render spike` read `dirty 0 area(s)` because LVGL 9.x in FULL render mode
      returns from `lv_inv_area` before `LV_EVENT_INVALIDATE_AREA`; `LV_EVENT_REFR_REQUEST` is counted as
      whole-screen requests, and the line adds `drawer rebuilt | idle | closed`.
    - **Save debounce** (`rpg::DrawerSaveGate`, `kDrawerIdleMs` 2500): urgent saves from drawer taps wait
      until 2.5 s after the last drawer action; closing the drawer flushes; `save_immediate()` (knock-out,
      zone change, advancement, quest turn-in) and `FlushNow` never wait.
    - **`RPG hold:` underflow:** the pre-step panel read stamps a press after the tick's `now`;
      `controls::Since` clamps a start ahead of now to 0 (wrap-safe).

68. **RPG v2 D.2: hero sheet key, SKILL slot feedback, baked `< HUB` label, drawer rebuild skip** (from
    the PR #80 board photos on `map_1_1` at Lv 11 and its COM3 log). rpg.sav **v3, 320 bytes**, tama.sav v8,
    NVS keys, hardware, power, audio, pinning, the lock sequence, `LCD_SLEEP_ON_LOCK` 0 and every control rect
    of rule 58 untouched. Host-tested by `test_cyberdeck_pr_d2.py`.
    - **Hero see-through:** asset side again. The save was a Lv 11 Novice, so `h_novice.bin` loaded (rule 59).
      The hero sheets sit on a dark slate background (~34, 41, 49, noise <= 3), and `--tol 26` keyed the dark
      hair, trousers and boots (12-30 levels away). Those gaps reach the cell edge, so D.1's `solid_subject`
      (enclosed holes only) couldn't close them, and `hero_alpha.py` correctly read 0 enclosed holes. Hero strips
      and tier cells now use `hero_mask`: tolerance `hero_tol` = border noise + 6 (>= 6, <= `--tol`), and the
      sheet's drop shadow (a darker shade of the background) is keyed only in the bottom 14 % of the figure.
      Mobs / NPCs / items keep `foreground_mask`. The firmware draw path (key blit, mirror, 800 ms blink) was
      already right. The card needs a hero re-slice.
    - **SKILL slot:** presses did reach the engine (`Mapper` press-down -> `Press::kSkill`), but a tap during
      the cooldown was ignored and a cast with no mob in reach showed only the attack's swish. Now
      `SkillTapOf` (pure): cast = MP spent + `EventType::kSkill` a `kSkillEvCast` (an energy burst in front of
      the hero, magenta sparks, `Sfx::kCounter`, "<name>!"), never `kMiss`; recharging = `kSkillEvWait` +
      "<name> ready in N.Ns" + a floating WAIT; short of MP = `kSkillEvNoMp` + "<name> needs N MP" + NO MP. The
      slot shows `N.NS` while recharging, else the MP cost. Slot rect, the D-pad slide-to-JUMP and the
      EVADE / ATTACK park rule are unchanged.
    - **`< HUB` over the ribbon:** the ribbon's label was an LVGL label in the board font, taller than the
      15 px body and wider than its 56 px, with overflow visible, so it spilled onto the tails. `hub_ribbon.h`
      bakes the label into the pixels at compile time (3 x 5 glyphs at 2x + a 1 px shadow, `static_assert`ed
      inside the body): `kRibbonHubPx`, `kRibbonBackPx`, `kRibbonBackAlertPx` (the yellow TAMA alert copy,
      swapped with `lv_image_set_src`). 8 KB flash, no RAM. The 76 px hitbox and `BackDepth` are unchanged.
    - **Drawer spikes:** every drawer tap cleared and recreated ~50 widgets; each sent a FULL-mode refresh
      request (431-486). Tick now rebuilds only when `drawer::DrawerSignature` (page view + HP / MP / wallet /
      level / ATK / class / tier + the SaveData bytes) changes; opening always builds. `RebuildDrawer` builds
      with the drawer hidden (no requests), shows it once, runs `lv_obj_update_layout` in the tick, then
      composes the canvas. `UI render spike` adds `(build N ms, M skipped)`.

### 0.3 Roadmap status
- **Phase 1 — Complete, verified on hardware (PRs #1–#8).**
  - Launcher: 5-tab shell, top bar, battery.
  - `[ SET ]` tab: timeout, brightness floor, volume curve, Wi-Fi/BLE/DND.
  - `[ ANYA ]` tab: sprite, lip-sync, live AFF / mood, touch petting.
  - Behavior: `QMI8658` pick-up and shake → `DIZZY`; expressions ANGRY / SAD / DISAPPOINTED /
    CURIOUS; `set_affinity` / `set_mood` MCP tools.
- **Phase 2 — MP3 tab complete in code (PR #9 merged, CI green); on-device check pending.**
  - Player: SD scan of `/sdcard/music` + root, MP3/WAV decode, resampling, voice-chat hold and
    resume.
  - UI: repeat `OFF / ALL / ONE`, visualizers `DRIVE` / `MATRIX` / `CITY`.
  - Metadata: ID3v2/v1 + `APIC` / `cover.jpg` cover art, filename fallback.
  - Lyrics: **removed** (PR #14). No LRCLIB client, `.lrc` parser or lyric lines; the player
    makes no network calls.
  - Files: `music_player.*`, `pcm_ring.h`, `mp3_page.*`, `visualizer.*`, `id3_reader.*`,
    `cover_art.*`.
  - Follow-up: decoder/writer split for stutter-free playback, plus "Artist - Title" fallback
    from the filename or title tag.
  - Follow-up: fixed the PLAY freeze (see §0.2 rule 11). Added voice-control MCP tools
    `self.music.list_tracks`, `self.music.play` (`query` or 1-based `index`) and
    `self.music.control` (pause / resume / stop / next / prev / repeat_* / viz_*).
  - Pedometer (PR #14): `StepDetector` in `motion_detect.h` on the 20 Hz |a| (peak > 1.12 g,
    back below 1.04 g, peak ≤ 1.8 g, 250–2000 ms apart, counted once 4 in a row; > 2.2 g
    shakes void the walk). Daily count in NVS (`steps` / `steps_day`, saved every 25 steps or
    a minute after the last one), reset on a new RTC day; top bar + `get_status.daily_steps`.
  - Top bar (PR #14): board temperature (QMI8658 die, every 2 s; amber > 55 °C, red > 65 °C)
    replaces the battery % (the icon stays; the % is on the ANYA card and SET tab).
  - Pick-up (PR #14): `PickupDetector` in `motion_detect.h`. Resting ≥ 2 s (0.95–1.05 g,
    gyro < 15 dps), then within 600 ms a 1.15–1.95 g peak with gyro > 40 dps or > 20° tilt and
    no > 2.2 g sample. 15 s cooldown, cleared when it rests flat again. Reaction: wake screen,
    HAPPY 4 s, +1 AFF and a `[PICKED_UP]` greeting / `picked_up` clip (each at most once a
    minute; the greeting only when idle, no music or clip playing, DND off).
  - **§8 Phase 2 save file:** replaced by the PR #31 microSD mirror (`/sdcard/save/settings.txt`
    + `tama.sav`); a single `cyberdeck.sav` with RPG state is still for Phase 4.
- **Phase 3 — Complete in code (PR #16); on-device check pending.**
  - `[ TAMA ]` virtual pet: 2 eggs (Neon Bio / Chrome Core), each Egg → Baby → 3 Teens (care
    mistakes) → 8 Adults (care mistakes + QMI8658 steps), 24 hatched characters.
  - Habitat: procedural pixel art (sprites, 30 wearables, 10 rooms), roaming with direction
    flip, 2-frame walk / idle, hops, poop, sick icon, evolution flash, blinking `!`.
  - 8 screens: STAT, FEED, WC, ! (alert), EXPL (adults: 5 places, 10 NPCs), ITEM (shop / bag),
    LOVE (12 relationships incl. Glitch-Phantom and Solar-Kitsune, MATE → GEN + 1), CARE
    (ANYA DAY CARE, offline).
  - Offline aging from the PCF85063 RTC, credits from steps, NVS namespace `tama`.
  - Optional SD art in `/sdcard/tama/` from `tools/tama_assets.py`, else procedural fallbacks.
  - MCP: `self.tama.get_status`, `self.tama.care`; `get_status` has a `tama` object.
  - Files: `tama_data.h`, `tama_engine.*`, `tama_art.*`, `tama_game.*`, `tama_page.*`.
  - Follow-up: tap-to-pet (+1 HAP, 18 s cooldown), 10 meals + 10 snacks with pixel
    icons (`/sdcard/tama/food/`), a favourite meal + snack per character (bonus
    heart + big jump), chibi redesign of all 24 characters + eggs (save v2).
- **UI performance pass (PR #18):** 5 ms LVGL tick, 100 Hz touch, tuned scroll physics,
  double-buffered async panel flush, debounced NVS, off-thread volume, `TamaCache`, habitat
  paused while lists scroll (§0.2 rule 16). On-device check pending.
- **Scroll fluidity pass (PR #19):** opaque `FastRow` TAMA rows that hand drags to the
  list, `scroll_limit 3` / `throw 11`, no elastic, RGB565 menu icons, top bar deferred
  during touch / scroll, flush task on core 0 with paired-pixel rotation. On-device check
  pending.
- **TAMA sleep cycle + offline growth (PR #20):** RTC bedtimes per stage, baby nap, LIGHTS
  ON / OFF (WC, CARE, `!`), bed + Zzz + night palette, decay paused with the lights off,
  lights-on care mistake, ordered offline replay with local time + catch-up summary, save on
  PWR power-off / reboot, `self.tama.care lights_off/lights_on`, save v3. On-device check
  pending.
- **Screen-lock power pass (PR #21):** LVGL paused while locked, double-tap
  / PWR unlock (no pick-up wake), esp_pm DFS + automatic light sleep with awake / audio PM
  locks, LOCK VOICE WAKE toggle (ES7210 + wake word off while locked by default), QMI8658
  hardware pedometer while locked, TAMA 60 s ticks + 15 min saves locked, buttons in
  power-save mode (§0.2 rule 17). On-device check pending (battery drain while locked).
- **Lock fixes (PR #22), from the PR #21 device test:** panel sleep removed
  (`LCD_SLEEP_ON_LOCK 0`; SLPIN broke the charge pump and the touch), wake backlight only
  after the first fresh frame, double tap counted on release with a 50 ms bounce filter,
  500 ms / 45 px, touch polled at 35 ms while locked (80 ms since PR #25), tap logs. On-device check pending.
- **Boot screen + voice-session fixes (PR #23), from the PR #22 device test:** boot
  backlight after the first frame (1.5 s fallback, never 0, never tied to the lock state),
  SWRESET in the panel init, lone PWR releases ignored, Wi-Fi PS off for the whole voice
  session, idle reasons logged, one reopen when the server closes the channel early after
  the wake greeting (§0.2 rule 18). On-device check pending.
- **ANYA layout + TAMA voice + online audio (PR #24):** mood badge, wrapping auto-scrolling
  subtitles, full `self.tama.*` voice control (eggs, named food, shop / equip, explore, mate),
  internet radio (curated + Radio Browser), iTunes podcasts, a user-configured music API,
  RADIO / DJ buttons on the MP3 tab and Radio DJ Host Mode (§0.2 rule 19). On-device check
  pending.
- **Stream fixes (PR #26), from the PR #24 device test:** Wi-Fi PS_NONE while a stream
  plays, 24 KB pre-buffer for live radio, <= 128 kbit/s Radio Browser picks and presets,
  SD CARD button replaces DJ (DJ mode voice-only; it stops a live stream first)
  (§0.2 rule 19). On-device check pending.
- **Battery fixes (PR #25), from the PR #24 device test:** RESET on battery no longer
  powers off (`Tca9554Latch`), codecs + I2S closed at once when locked and idle, PM lock
  dump on lock, 80 ms locked touch poll, locked steps from the QMI8658 FIFO (§0.2 rule 20).
  On-device check pending (locked current, RESET, locked steps).
- **PWR button fixes (PR #27), from the PR #26 device test:** sampled + debounced PWR hold
  state machine: lock only on a release < 800 ms, never mid-hold; "Hold to power off..." at
  1.2 s; power-off at 2 s while held (saves first, EXIO6 held low until release, no
  re-latch after a brown-out reset) (§0.2 rule 21). On-device check pending.
- **TAMA Stages I-VI + battles (PR #28):** 7 original egg lines x 20 forms (Egg, I-VI,
  Super), evolution by care score / training / steps, then battle count + win ratio;
  timing-gauge battles with the attribute triangle, TRAIN with wild encounters, SPAR,
  4 Stadium cups with trophies and unlocks, Field Guide, save v4 (v1-v3 migrate),
  optional SD pose frame sets + `tools/convert_tama_sprites.py`, voice tools `train` /
  `battle_wild` / `colosseum` (§0.2 rule 22). On-device check pending.
- **TAMA battle projectiles (PR #29):** optional SD shot icons (`fx/shot_00..43`, per-species
  `shot.bin`), stage-aware choice, accent tint, mirrored foe shots, CRITICAL flash,
  `tools/convert_tama_fx.py` (§0.2 rule 22). On-device check pending.
- **TAMA SD evolution rules (PR #30):** optional `/sdcard/tama_sprites/evo_rules.txt` per-egg
  branch rules on separate per-stage counters (cm, trainings, overfeeds, disturbances,
  battles), first match wins, `min_battles` overrides the stage requirement, built-in
  branches as the fallback (§0.2 rule 22). On-device check pending.
- **Device fixes (PR #31), from the PR #30 device test:** microSD mirror of the settings
  and the pet (restored after a full flash wiped NVS), auto-lock while starting / pairing,
  TAMA WAKE (+1 disturbance) with a habitat light / WAKE button, pixel-icon TAMA bar,
  ANYA mood badge no longer over the subtitles, RADIO / SD CARD icon buttons with an
  active-source highlight. On-device check pending.
- **Device fixes (PR #32), from the PR #31 device test:** calmer ANYA mood badge and
  subtitle glide, Wi-Fi OFF stops pairing / reconnects and hides the icon (ON resumes),
  SD frame sets mirrored to face the food / foe (`facing.txt`), TAMA sounds for taps,
  buttons, alerts and battles that also play while starting / pairing (§0.2 rule 23).
  On-device check pending.
- **TAMA training + touch fixes (PR #33), from the PR #32 device test:** no-cooldown classic
  training (Stage II+, awake, healthy) with weight / strength / effort, ghost-touch filter
  (no stray ANYA tab presses), non-overlapping TAMA icon hitboxes, lighter sub-view
  switches (§0.2 rule 24). On-device check pending.
- **Lock tap + TRAIN gate fixes (PR #34), from the PR #33 device test:** locked touches
  bypass the ghost filter again (double-tap unlock restored; locked press / release and
  tap-reject logs), Stage I TRAIN refusal / row name Stage II as the unlock (§0.2 rule 24).
  On-device check pending.
- **TAMA battle engine, PR A of 2 (PR #35):** attribute / accuracy battles (power -> hit
  odds, fixed 2 / 4 HP damage, SINGLE / DOUBLE / CRITICAL meter buckets), 1v1 (10 HP, 6
  rounds) and 2v2 tag (30 HP pools), DP / -4 g / 15 % injury per battle, adventure Areas
  1-7, trophy ids, optional `battle_stats.txt` / `adventure.txt` / `colosseum.txt` and an
  evo_rules `min_area` column, save v5 (§0.2 rule 25). On-device check pending.
- **TAMA VS screens, PR B of 2 (PR #36):** 4-entry VS menu (TRAIN / SPAR / ADVENTURE /
  COLOSSEUM), tap-to-lock 1-100 shot meter with a 4 s timeout, meter 1 + meter 2 in tag
  rounds, staggered DOUBLE shots, ADVENTURE area list with lock / clear badges and wave
  prompts, COLOSSEUM 1v1 / 2v2 cups with trophy badges, 30 HP team pools and banners,
  battles from Stage II (§0.2 rule 26). On-device check pending.
- **TAMA polish (PR #37):** sick / injured pets keep their SD art (hurt_0/1 → sick_0/1 →
  idle + distress → built-in), fights only render on the VS screen, timer-driven WC flush,
  6 procedural festival rooms with AUTO, grouped daily SHOP (5 tabs x 5, SEASON items),
  supplements, 9 head accessories, save v6 (§0.2 rule 27). On-device check pending.
- **TAMA coins + icon shop (PR #38):** capped daily payouts for TRAIN, SPAR, ADVENTURE
  (waves, bosses, first clears), COLOSSEUM (rounds, purses), WC, 500-step milestones and
  evolutions with a `+¥` cue and a `get_status.earnings` breakdown, pixel-icon shop tabs,
  icon item grid with select-then-act, refuse head shake, wall patrol attack, save v7
  (§0.2 rule 28). On-device check pending.
- **Patrol, meter, Christmas, angry (PR #39):** wall patrol every other walk, shot meter
  bands drawn from the outcome cutoffs (visible SINGLE band, dividers, shot-count marks),
  festival lights through the night tint, tree clear of the wallet, AUTO hints, date /
  clock / season in `get_status` and the serial log, `angry.bin` in enemy encounters
  (§0.2 rule 29). On-device check pending.
- **FEED / HOME / SHOP + 1-1-4 damage (PR #40):** FEED icon grid of free + stocked
  consumables (FOOD / SNACK / SUPP tabs), HOME tabs for owned rooms / accessories + ANYA
  CARE, SHOP for items on sale only (owned gear leaves the shelf), shot-meter damage
  1 / 1 + 1 / 4 HP for both sides, `angry.bin` once per new opponent (classic flow: idle,
  attack on a shot, hurt / happy) (§0.2 rule 30). On-device check pending.
- **EXPLORE outings + 1-2-4 damage (PR #41):** EXPLORE from Stage II as a 20 min / 300-step
  trip (-1 hunger, CLAIM / CANCEL, live MM:SS + step bars, habitat map pin), finds = NPC
  hearts, capped `kExplore` coins, current meals / snacks / supplements / unowned
  accessories or a wild foe for SPAR, save v8; shot-meter DOUBLE is one roll for 2 HP
  (§0.2 rules 30-31). On-device check pending.
- **House furniture + LOVE fixes (PR #42):** head accessories / wearables replaced by 12
  placeable furniture pieces (6 seasonal, 6 everyday) behind the pet with night glow, SHOP /
  HOME FURN tabs, EXPLORE furniture finds, old ids mapped in save v8; MATE guards (sick,
  outing), egg picker right after mating, RELATIONS rows with full names and heart pips
  (§0.2 rule 32). On-device check pending.
- **Phase 4A — RPG lane vertical slice (PR #43, converter fix PR #44):** the `[ RPG ]` tab: 5 zones with Metro gates,
  2 bosses + a mini-boss, 6 telegraphed archetypes, DASH counters, 5 Tier 1 jobs with 2 skills,
  5-tier loot + Relic pity + SALVAGE ALL, Anya Data-Snacks, shared TAMA wallet (`earn::kRpg`),
  pet-care buff, step Athletics XP, `rpg` NVS + `/sdcard/save/rpg.sav`, optional SD art from
  `scripts/convert_rpg_sprites.py` (§0.2 rule 33, §6). On-device check pending.
- **Phase 4B — Complete in code (PR #45); on-device check pending:** hand-pixelled heroes for
  the 5 jobs (11 poses, tier trims / capes, rarity-tinted weapons), Tier 2 / 3 promotions with
  trophy prestige, 6 life skills + halal cooking into TAMA FEED + crafting, deterministic weather
  and world events, RTC aging, daily step chests, a 3-spot Safehouse of TAMA FURN pieces with REST
  and an ANYA accent, optional SD hero / enemy strips + converter presets, `self.rpg.claim_chests`
  / `self.rpg.action`, rpg.sav v2 (§0.2 rule 34). **Phase 4 is complete in code.**

- **Sprite flash, projectile facing, locked drain (PR #46):** SD load states + Tier 1 preload
  (no built-in art before SD art), optional `pack.bin` frame sets, left-native projectiles
  pointing at their targets (TAMA 1v1 / 2v2 / ADVENTURE / COLOSSEUM, RPG), lock / wake power
  diagnostics + mA estimate + MCP `power`, EXIO1 off while locked, deep standby touch stop,
  ES7210 read-back, burst-accurate FIFO step clock (§0.2 rule 35). On-device check pending
  (live locked mA, deep standby, EXIO1, Tier 1 timing, pack loading, ES7210 check).
- **Locked PM blockers (PR #47), from the PR #46 device log:** both `i2s_driver` locks
  released once the codecs close (forced RX + TX disable, verified per lock), lock dumps on the
  main task with a per-task / per-core CPU audit, `esp_pm_configure` result logged, a wake
  snapshot taken before the restore, the LVGL task woken at once on wake (no 430 ms fallback),
  31.25 Hz / 3 s locked step FIFO with a 1 Hz loop, raw mV + USB flag in the battery lines and
  no mA figure for short / USB / inconsistent locks (§0.2 rule 36). On-device check pending.
- **Audio / UI fixes (PR #48), from the PR #47 device log:** TX-before-RX duplex plans with the
  output kept open while awake (no TX re-slot under the running mic, no reopen errors), a
  failing / runaway `audio_input` read sleeps instead of spinning (no AFE(FEED) overflow /
  IDLE0 watchdog), AFE + Opus decoder above LVGL, TAMA / RPG SFX through a non-blocking queue
  with a 400 ms TTL, hidden ANYA work and unchanged habitat / lane frames skipped, `UI diag`
  lines, SD clip index (henshin logged once) (§0.2 rule 37). On-device check pending.
- **UI frame rate + offline MQTT (PR #49), from the PR #48 device logs:** audio tasks pinned
  to core 0 (LVGL alone on core 1 above its own work), panel flush priority 6, wake word
  parked offline and during real-time TAMA / RPG fights (idle only; `game_voice` MCP toggle),
  speaker kept open while awake with a silence fast path, no MQTT reconnect / DNS without an
  IP (resumes on connect), fights stepped by elapsed time, tick gaps reset on wake, `UI frame`
  / `UI spike` lines with render / flush / wait / touch / timer / per-task CPU (§0.2 rule 38).
  On-device check pending.

- **Locked speaker amp + light-sleep proof (PR #50), from the PR #49 overnight lock (~33 mA):**
  TCA9554 EXIO7 (the speaker amp) low only while locked with the speaker closed, raised before
  any audio after a DAC open, `self.cyberdeck.speaker_amp_test` polarity check, a light-sleep
  counter (esp_pm exit callback), lock dumps at 3 / 10 / 60 / 600 s with sleep share + step FIFO
  drain counters, and a last-lock summary (RTC RAM, `get_status.power.last_lock`, wake notice
  for locks >= 10 min) (§0.2 rule 39). On-device check pending.

- **Light sleep, banner, offline MQTT, wake phrases (PR #51), from the PR #50 COM3 log:**
  the MP3 writer's 20 ms idle poll removed (the light-sleep blocker), `attempts / slept`
  counters, `USJ_NO_AUTO_LS_ON_CONNECTION` + no CPU power-down, real USB-host battery flag,
  wake banner kept over the clock + shown / skipped logs, `power.last_lock` logged and named
  in `get_status`, the offline MQTT client stopped, `hai` wake phrases, late parked
  detections dropped, FEED chirp (§0.2 rule 40). On-device check pending.

- **Local names + mixed shots (PR #52):** optional cosmetic `/sdcard/tama_sprites/names.txt`
  (`egg<E>_<NN>=CustomName`, display only, bedtimes keep the built-in names), optional per-slot
  `shot2.bin` for a DOUBLE's second projectile, `.gitignore` for local SD overrides + a
  tracked-path test (§0.2 rule 41). On-device check pending.

- **Core 0 diagnostics + locked cadence (PR #53), from the PR #51 COM3 log:** AFE warning spam
  muted to errors with an `afe_behind` UI diag counter, SFX stale entries expire on post, the
  locked step loop on a fixed 1 s period (3.0 s drains), and a clearer `power.last_lock` (null +
  reason, smoothed mV delta, USB at lock / wake, FIFO health). `audio_afe` stays on core 0 (IDF
  pins a task on its first FPU use); the core 0 load itself is still open (§0.2 rule 42).
  On-device check pending.

- **Idle redraw throttle (PR #54):** the idle TAMA habitat and RPG lane redraw at ~2 fps while
  the wake word listens and nobody touches the screen (8 / 25 fps again on touch, animations,
  fights, combat or a parked wake word) (§0.2 rule 43). Board log: RPG idle 4.9 fps / cpu0 80 %;
  TAMA menus stayed at 8 fps (fixed in PR #55).

- **Tap redraw fix (PR #55):** TAMA menu taps and the RPG drawer refresh once instead of starting
  5 s of full-rate redraws, no wall patrol while calm, a stuck evolution flash fixed, and
  `redraw idle off (<reason>)` in `UI frame` (§0.2 rule 44). On-device check pending.

- **Light-sleep pins + T1 amp (PR #56), from the T3 test build (~54 -> ~23 mA locked):** the
  driven / bus pins (LCD, backlight, I2S out, SD, I2C) keep their awake pad state in light sleep
  while unused pins stay isolated, and EXIO7 drops on a lock even when the speaker was never
  opened since boot (§0.2 rule 45). On-device check pending (target: T3's ~23 mA).

- **TAMA SFX + music routing (PR #58):** a FEED tap plays one sound (the chirp on success),
  sounds waiting behind a playing sound get 1.2 s, TAMA / RPG sounds also while activating,
  `UI diag` sfx split + worst delay, top 5 core 0 tasks in `UI frame`; Radio DJ Host Mode
  removed; "play music" goes to the microSD player and `self.audio.play_music` falls back to
  the card without a Music API (§0.2 rules 19, 23, 46). On-device check pending.

- **Tap park, Wi-Fi OFF -> ON, MEDICINE, return to egg (PR #59):** TAMA / RPG taps and sounds rest
  the wake word for a few seconds so their sounds and taps get core 0, the MQTT client is rebuilt
  right after Wi-Fi comes back, `Connected to ...` lasts 4 s, pairing mode retries the saved
  network when no phone is on the hotspot, MEDICINE replaces DEEP CLEAN, names.txt skips a BOM,
  and a neglected / long-sick pet returns to an egg after a farewell (§0.2 rule 47). On-device
  check pending.

- **Shots, music routing, hold, radio (PR #60):** 2v2 allies / second foes fire their own
  shot1 / shot2 art too and `shot1.bin` counts as shot A, online song requests go back to the voice
  server when no Music API is set, SD music starts after Anya's reply on the MP3 tab, HE-AAC radio
  plays at normal speed, and HTTPS radio retries once over HTTP (§0.2 rule 48). On-device check
  pending.

- **HE-AAC shape lock + UFM (PR #61), from the PR #60 COM3 log:** AAC+ radio decodes as the
  ADTS header's stereo at the core rate (PR #60 read it as mono at 44.1 kHz: the ghastly sound),
  one locked shape per stream with a once-per-stream shape line and an underrun count, and
  Huaiji is replaced by UFM 100.3 (plain MP3 96 kbit/s, verified) (§0.2 rule 49). On-device
  check pending.

- **Calm stations + freeze guard (PR #62), from the PR #61 board test:** the stuttering / freezing
  HE-AAC presets (988 FM, Hitz, Fly FM, ICRT) are replaced by four verified plain-MP3 calm / ballad
  stations (Mandopop / Cantopop love songs, SomaFM Lush / Folk Forward), and a stream the decoder
  can't keep up with yields core 1 and stops cleanly instead of freezing the deck (§0.2 rule 50).
  On-device check pending.

- **Wi-Fi OFF crash fix (PR #63), from a COM3 panic log:** Wi-Fi OFF no longer destroys the
  station while a radio / lookup / MQTT socket is open (the decoded `InstrFetchProhibited` PC 0
  in `net_audio`); sockets close first, then the station stops (§0.2 rule 51). On-device check
  pending.

- **CITY HUB (PR #64):** the five top-bar tabs (which mistapped) are replaced by a pixel city hub:
  five big building hitboxes (124 x 142 px) open ANYA / TAMA / RPG / MP3 / SET, and each view
  has a `< HUB` sign in the top bar with a forgiving hitbox (inside the bar during fights);
  static, zero frames while idle (§0.2 rule 52). On-device check pending.

- **Ribbon bar + hub art + roster (PR #65):** slate-purple top bar with a red pixel ribbon `HUB`
  banner / `< HUB` back sign, tuned (darker, sharper, unstretched) city art, and TAMA slots
  egg1_04 / egg1_12 / egg2_04 / egg2_12 retired with a save migration (§0.2 rule 53). On-device
  check pending.

- **RPG v2 asset contract (PR A):** RPGS v1 sprite + 640 x 150 map formats with a no-heap SD
  loader, the 23-map / 7-safe-zone world (NPCs and mobs never share a map), the 6-rarity loot
  tables and item paths, a Python reference codec and `docs/RPG_V2_ASSET_SPEC.md` (§0.2 rule 54).
  Not wired into the running tab yet (PR B-D overwrite the Phase 4 RPG).

- **Save guard (rule 55):** a brand-new NVS pet / RPG character no longer overwrites the card's
  progress after a full flash; `.bak` copies and `.tmp` / `.bak` read fallback; app-only update
  instructions (`0x20000`). On-device check pending.

- **RPG v2 PR B (rule 56):** platformer engine (gravity, double jump, ladders, one-way ledges,
  EVADE i-frames), safe zones with NPCs only and 23 maps with respawning mobs and magnet loot,
  Novice + 4 classes x 3 tiers with the equip rule and `GetHeroRenderDesc`, rpg.sav v3 with the
  Phase 4 migration, a bounded PSRAM RPGS cache. Screens are interim until PR C / PR D. On-device
  check pending.

- **RPG v2 audit fixes + balance (rule 57):** no freed sprite memory drawn, routine saves at most
  every 30 s, a 32-event queue, a generated 120-level EXP table (~250 h to Lv 120), level-scaled
  mobs (2-4 hits), rarer drops (35 % drop, Mythic only in regions 4-6), stacking consumables and a
  wider SALVAGE ALL. On-device check pending.

- **RPG v2 PR C (rule 58):** full-width 640 x 150 view with the D-pad, quick bar (SKILL / HP / MP /
  MENU) and round JUMP / EVADE / ATTACK drawn into it (all >= 44 px, single-touch rules), HP / MP /
  EXP bars, a live equipped-weapon overlay (4 pre-built swing angles), particles, a <= 300 ms dark
  map fade, SD sprite size caps and the largest PSRAM block in `UI diag`. On-device check pending.

- **RPG v2 SD asset fixes (rule 59):** index.txt renames + numbered `m_NNN` / `n_NNN` names,
  right-facing art by default (body and weapon turn together), hero attack / walk / hurt frames,
  `h_novice` below Lv 10, RPGS-framed maps, missing / oversized / corrupt asset logs, and a crisp
  sheet slicer. On-device check pending.

- **RPG v2 board fixes (rule 60, PR #72):** no built-in map flash (map in Tier 1 / before mobs,
  dark until it streams in, SaveMirror waits), eased camera on turns, lost-release and short-tap
  handling, ATTACK taps buffered to the end of the cooldown, weapons point the way the hero faces
  with the handle in the hand, the hash skipped while animating + per-stage tick times in
  `UI frame`, 8-frame hero strips and dedicated hub / camp 1-4 maps from the slicer. Board-checked:
  art / maps load cleanly (PR #72 log).

- **RPG v2 ranged shots + camera (rule 61, PR #73):** bows / guns / foci fire real projectiles,
  a dead-zone camera ends "LEFT keeps going right", running jumps and slide-to-jump on the
  single-touch panel, no frame hash during play, a faster sprite blit. On-device check pending.

- **RPG v2 drift / NPC / hash (rule 62, PR #74):** no carried slide after a knock-back, per-source
  no-direction motion counters, no built-in NPC flash while SD art loads + a fallback log, hash
  back-off on animated still views. On-device check pending.

- **RPG v2 release / stun / volume (rule 63, PR #75):** no ledge carry, a lift applied before the
  engine step and drawn at once, no chain stun (push-back cut by a held direction / EVADE, mobs wait
  the blink + 300 ms), one volume source with `Volume changed:` logs. On-device check pending.

- **RPG v2 knock-back / render spikes (rule 64, PR #76):** a lighter push-back (90 px/s, 110 ms) away from
  the nearest mob, no routine NVS / SD save while a fight is on screen (NVS commits stalled LVGL's render),
  and a `UI render spike` line. On-device check pending.

- **RPG v2 stuck walk + hero strip (rule 65, PR #77):** a map change ends the touch (lift and press
  again), a thumb parked on EVADE / ATTACK stops the walk, the weaponless 8-frame strip wins over a
  single-frame tier file, `RPG hold:` and `UI diag: RPG hero` lines. On-device check pending.

- **RPG v2 PR D (rule 66):** class advancement quests with stat gates and an AP reset, a per-class SP
  skill tree, 48 named tier weapons with level / tier locks, a 48-quest catalogue with NPC `!` / `?`
  markers, a tracker pill and a quest log, and your UI kit sliced into `ui/`. On-device check pending.

- **RPG v2 PR D.1 (rule 67):** solid hero masks, a working SKILL bind button and 2 x 2 skill pages, a 4 x 3
  GEAR grid with your item sprites, 24 UI kit pieces on the HUD and drawer, a cached drawer canvas, drawer
  save debounce and the `RPG hold:` clamp. On-device check pending.

- **RPG v2 D.2 (rule 68):** solid hero sprites (tight key on the dark hero sheets), a SKILL slot that always
  answers (cast burst, WAIT / NO MP, seconds left), the `< HUB` label baked inside the ribbon, and drawer
  rebuilds only on a real change. On-device check pending.

### 0.4 Known gaps
- **Offline boot:** with Wi-Fi off at boot the app stays in `starting`, so the wake word isn't
  armed. The UI, behavior, SD clips and MP3 still work.
- **BLE toggle:** only saves the preference; NimBLE isn't compiled in.
- **Offline voice commands:** MultiNet commands ("Henshin", "Status", "Feed", "Hello") aren't
  wired to speech yet.
- **MP3:**
  - PNG / progressive-JPEG covers fall back to the cassette icon
  - seeking in VBR files is approximate (byte-proportional)
  - output is mixed to mono for the single speaker
  - the wake word is off while music is audible; use TALK, or pause first
- **Online audio:**
  - no HLS (`.m3u8`), MP4 / M4A, Ogg or FLAC streams
  - no music API is built in, and the SET tab can't edit it (MCP or `/sdcard/music_api.txt`)
  - some curated station URLs may move; the Radio Browser lookup is the fallback
  - Wi-Fi stays at full power while a stream plays (battery cost; it drops back on pause / stop)
  - SD CARD leaves the SD playlist stopped: tap PLAY to start a song
  - no DJ mode since PR #58 (delete the old `[DJ_*]` line from the xiaozhi.me role prompt)
  - without a Music API, online song requests depend on the voice server's own music service
    (PR #60); a Music API set by voice or `/sdcard/music_api.txt` shows `self.audio.play_music`
    only after the next restart
  - since PR #62 no preset is AAC; HE-AAC still plays only through Radio Browser lookups
    (the PR #61 shape lock, 22 kHz core, no SBR highs); a stream the decoder can't keep up with
    now stops with `Stream guard: ...` (thresholds tuned on host simulations only)
  - the PR #62 stations were verified from a cloud host; regional blocking from Malaysia and the
    guard's yield / stop on the real board are unchecked
- **Voice barge-in:** half-duplex muting means you can't interrupt Anya by talking over her.
  Use TALK, or wait for the 350 ms after she stops.
- **TAMA:**
  - since PR #59 a neglected or long-sick pet returns to an egg (rule 47); the thresholds (20
    points, 12 awake hours) are tuned on paper / host tests only
  - the wake word rests for ~3 s after each TAMA / RPG tap or sound (PR #59 `kParkTap`); say it
    after a pause, or turn on GAME VOICE WAKE
  - festival dates are tables for 2026-2030 (Lunar New Year has a rough fallback after
    that; Hari Raya / Deepavali need a table update) and use the local date only
  - furniture has one fixed spot (left of centre); the pet walks in front of it, and only one
    piece can be placed at a time
  - `names.txt` / `shot2.bin` are read at boot only (no hot reload), names show only from
    the end of the SD preload, the 2v2 ally / second foe never use `shot2.bin`, and whether
    non-ASCII names render depends on the board font (ASCII is safe)
  - the "night" for Glitch-Phantom, steps and the sleep schedule need a valid clock (RTC or
    network time); without one the pet never goes to bed (babies still nap)
  - a catch-up uses the current time zone offset for the whole replayed span
  - battle balance (hit chances, foe strength, cup difficulty) is only host-simulated so far
  - EXPLORE finds have no art of their own (the log names them); the trip timer counts
    minutes of sim time, so a stopped clock (no RTC) still ends a trip after 20 ticks
  - coin payouts and caps are tuned on paper / host tests only; with no clock the daily
    caps follow the pet's age in days
  - shop tiles show no names (the action button and voice do)
  - the 2v2 ally and second foe use built-in / `/sdcard/tama/` art (no SD pose frames or
    shot icons for them)
  - only the pet's and the current foe's SD pose sets are in PSRAM at a time; the Field Guide
    has counts but no browsable list yet
  - voice battles use the neutral shot meter (no timing skill); the new egg lines draw with
    the built-in chibi shapes until SD art is added
- **RPG (v2 PR B):**
  - nothing of PR B has run on the panel yet: the platformer controls / frame rate, SD hero /
    weapon / mob / NPC / map loading and the 320 KB cache budget, the v1 / v2 -> v3 migration on a
    real NVS / card, and the voice actions
  - balance (rule 57: EXP table, level-scaled mobs, drop tables) is host-simulated only; the
    "12 kills a minute" pace behind its hour targets is an estimate until a board run
  - the drawer is still the interim one (PR D equipment UI); weapon icons in the drawer are
    procedural, SP has no use yet, skills are one per class
  - PR C (rule 58) is host-tested only: tap comfort on the real panel, the compose time of the full
    640 px view + HUD (estimated ~6-9 ms at 25 fps), the swing angles' look with SD weapon icons,
    and the map fade timing need a board run; single touch means no walking while attacking
  - rule 62 is host-tested only (read `no-dir vx ... other 0` and `same N` on the board);
  - rule 66 is host-tested only: quest pacing, stat thresholds and skill numbers are paper / host
    balance; the drawer's kit window and skill frames need a look on the panel;
  - rule 68 is host-tested only: the re-sliced heroes, the skill burst / WAIT feel and the drawer frame
    times need a board run (read `UI render spike ... (build N ms, M skipped)`);
  - rule 67 is host-tested only: the canvas drawer's look / frame times, the box-scaled kit icons and
    bars, and the save debounce need a board run; the hero fix needs a re-slice of the hero strips;
  - rule 65 is host-tested only (read `RPG hold:` / `UI diag: RPG hero` lines; tier 1-3 look = the
    class strip until `h_<cls>_<1..3>` are 8-frame strips);
  - rule 64 is host-tested only (read `UI render spike` lines: `nvs ... during render` should not show
    in fights any more; the knock-back feel needs a board run);
  - rule 63 is host-tested only (read `lost releases N fresh M`, `no-dir vx carry` after lifts, and
    the `Volume changed:` lines on the board);
  - rule 61 is host-tested only (shot speed / range feel, the dead-zone window, the jump carry
    window and the lane ms saved need a board run);
  - rule 59 / 60 are host-tested only; tier 1-3 heroes (`h_<cls>_1..3`) are still single frames
    from the tier sheets (only Novice + tier 0 have 8-frame strips); `camp_5` / `camp_6` reuse
    hunting maps; the frame-time gain of rule 60 is an estimate until the `rpg ms` line is read
    on the board
  - Phase 4 life skills, weather, events, aging, chests, cooking and the Safehouse are gone
    (`self.rpg.claim_chests` says so); old Phase 4 SD art is ignored
- **microSD save mirror:**
  - restores only into an empty NVS (it never overrides newer NVS data), and the card must be
    in at boot (no hot-plug); the pet file can be up to a minute older than NVS
  - Wi-Fi credentials, the music API and step counts aren't mirrored
- **Screen lock:**
  - the locked current after PR #46 / #47 (EXIO1 off, deep standby, I2S off) is unmeasured:
    compare the `Battery wake` / `Locked drain estimate` lines (>= 15 min on battery);
    `LCD_SLEEP_ON_LOCK 1` is untested since PR #22
  - the I2S release, the task audit numbers, the 31.25 Hz step count and the wake-frame latency
    (target < 300 ms) are host-tested / reasoned only until a device log confirms them
  - PR #48's audio fixes are host-tested only: the AFE(FEED) / IDLE0 cure, SFX latency, the
    `UI diag` fps and the wake word with the output kept open need a Wi-Fi + wake word device log
  - PR #49 is host-tested only: the fps gain, the core 0 pinning, the offline / game park and
    the MQTT gate need a device log (`UI frame` / `UI spike` lines, Wi-Fi on and off); an
    explicit TALK offline still shows one fast "can't connect" error (no DNS wait)
  - PR #50 is host-tested only: that EXIO7 low really shuts the amp (run
    `self.cyberdeck.speaker_amp_test`), the mA saved, no pop / clipped first word after a lock,
    and the light-sleep share need a device run; the last-lock summary is lost on a power cut
    (RTC no-init RAM), and the panel controller still runs while locked (`LCD_SLEEP_ON_LOCK` 0)
  - `game_voice` (GAME VOICE WAKE) is set by voice / MCP only (no SET switch) and isn't
    mirrored to the SD card
  - while the screen is awake the ES8311 output stays open (since PR #49 also with the mic
    parked; silent DMA, no PM cost while awake); with LOCK VOICE WAKE on, the first sound after locking briefly
    closes / reopens the mic (a few ms of missed wake word audio)
  - battery % / mV deltas are skewed by USB-C (charging raises the voltage; no VBUS pin, so
    `usb` is a PC host's USB frames (PR #51) or else the voltage-rise heuristic, which can miss
    a wall charger at a steady voltage): the mA estimate is suppressed then
  - after 5 minutes locked (deep standby) only PWR wakes: the double tap is off until then
  - while SD art loads, a pet / foe / room can show blank for up to the Tier 1 cap (1.5 s) on a
    slow card instead of the built-in art
  - shakes and lifts aren't detected while locked (no DIZZY, and the late-night
    Glitch-Phantom lift event needs the screen awake)
  - with LOCK VOICE WAKE off the ES7210 and ES8311 close right after locking, and
    "Hi 小雯" / "Anya" don't work until the screen is woken
  - the AXS15231B panel stays powered while locked (rule 17), which sets a floor on the
    locked current (likely the largest part of the ~23 mA left after PR #56); the locked
    double tap needs touches of at least ~80 ms
  - light sleep needs battery power: with a PC on USB-C the `usb_serial_jtag` lock keeps the
    chip awake on purpose (PR #51, so COM3 keeps logging); a wall charger has no host, so the
    chip may sleep there
  - PR #51 is host-tested only: the light-sleep share after removing the MP3 writer's 20 ms
    poll, the banner staying visible, the USB host flag, the offline MQTT stop and the `hai`
    phrases need a device run; if light sleep still reads 0 on battery, the lock dump's top
    tasks name the next waker
  - **core 0 load with Wi-Fi + the wake word:** PR #54 throttles only the *idle* TAMA / RPG
    redraws (rule 43) and PR #55 stops menu taps from restarting full-rate redraws (rule 44);
    habitat / lane touches, fights, RPG combat and short user-started animations still run at
    8 / 25 fps, so `afe_behind` may still rise there; `audio_afe` can't simply be unpinned
    (rule 42). The esp-sr log
    tag ("AFE") is taken from the log line format; if the spam still prints, the tag differs

## 1. Hardware, SDK & Zero-PC Build Constraints
- **Target Board:** Waveshare `ESP32-S3-Touch-LCD-3.49B V2` (`Rev1.1` PCB revision — electrically identical to `ESP32-S3-Touch-LCD-3.49 V2`).
- **CRITICAL V2 Pinout Rules (Do NOT use V1 pinout):**
  - V2 swaps `LCD_BL` / `EXIO_INT` and `LCD_TE` / `LCD_RESET` relative to V1, and exposes `TP_INT`.
  - Reference `waveshareteam/ESP32-S3-Touch-LCD-3.49-V2` (or the V2 board config in `78/xiaozhi-esp32`) for exact `LCD_BL` and `AXS15231B` QSPI + Touch (`I2C 0x3B`, `SDA=GPIO17`, `SCL=GPIO18`) pins.
  - Sensor I2C bus (`SDA=GPIO47`, `SCL=GPIO48`): `PCF85063` RTC (`0x51`), `QMI8658` 6-axis IMU (`0x6B`), `TCA9554PWR` IO expander, `ES8311` DAC, and `ES7210` dual-mic ADC.
  - MicroSD: implemented as **1-bit SDMMC** on `CMD=GPIO39`, `D0=GPIO40`, `CLK=GPIO41` (FAT32, up to 32 GB). `GPIO38` (SPI CS) is left unconfigured — see §0.2.
  - **Battery Sense (`GPIO4` ADC1_CH3):** Read `GPIO4` via `adc_oneshot` + `adc_cali` (implemented: 32-sample trimmed-mean burst + EMA, see §0.2), apply the board's ×3 voltage divider, and map the multi-point `3.25 V (0%) – 4.20 V (100%)` Li-Po discharge curve to an integer percentage (`0–100%`) plus charging indicator (`⚡`).
  - Buttons: `BOOT=GPIO0`, `PWR=GPIO16`.
- **MCU / Memory:** ESP32-S3R8 (240 MHz dual-core), **16 MB Flash**, **8 MB OPI PSRAM** (enable OPI PSRAM; allocate LVGL draw buffers, RPG map strips, and sprite sheets in PSRAM).
- **Display & Touch:** 3.49" IPS **`640 × 172`** landscape (`AXS15231B`, 16-bit RGB565; minimum `44 × 44 px` touch hitboxes).
- **Backlight PWM (`LCD_BL`):** Assign a dedicated ESP-IDF `ledc` timer/channel for V2's `LCD_BL` pin separate from the `ES8311` I2S MCLK timer (`GPIO7`) so `10–100%` brightness dimming and 30-second auto-timeout sleep work cleanly.
- **Dual Wake-Word Configuration (`Hi 小雯` & `Anya`):**
  - Enable `CONFIG_USE_CUSTOM_WAKE_WORD=y` in `sdkconfig` using ESP-SR's Mandarin phonetic `MultiNet` model and set the custom wake-word string to recognize **both** names: `"hai xiao wen,xiao wen,hai a ni ya,a ni ya"` so saying either **"Hi 小雯"** or **"Anya" / "Hi Anya"** wakes the assistant. MultiNet accepts pinyin syllables only, so "Hi" is spelled `hai` (嗨): the old `hi ...` phrases were rejected (`MN_COMMAND: invalid command`, PR #51).
- **Base Firmware & SDK:** `78/xiaozhi-esp32` using **ESP-IDF `release/v6.1` (minimum `v6.0.1`)**. Wrap all LVGL UI updates in `lvgl_port_lock()` / `lvgl_port_unlock()`.
- **Zero-PC Cloud Build Workflow (`.github/workflows/build.yml`):**
  - Compile `esp32s3` targeting `waveshare-esp32-s3-touch-lcd-3.49` **V2** under Espressif's ESP-IDF `release/v6.1` Docker container and upload `merged-binary.bin` as a GitHub Actions artifact on every push for mobile WebSerial / USB-OTG flashing.
- **Zero-PC Network Architecture:**
  - **Online Mode:** Connects directly to `xiaozhi.me` over a 2.4 GHz mobile hotspot (no local PC/NAS server required).
  - **Offline Mode:** Runs 100% standalone on-device with zero Wi-Fi using ESP-SR (`WakeNet` + `MultiNet`) and pre-recorded `/sdcard/voice/*.wav` clips.

---

## 2. Unified 5-Tab Cyberdeck Launcher & Top Status Bar
- **Since PR #64 the launcher is the CITY HUB** (§0.2 rule 52): the tabs left the top bar; the
  bar keeps everything else and shows `< HUB` + the view title in their slot.
- **Top Status Bar (`640 × 22 px`):** `[ ANYA | TAMA | RPG | MP3 | SET ]` + `DND Badge` + `Wi-Fi/BT Icons` + **`Battery Icon + % (e.g., 84% / ⚡92%)`** + `RTC Time` + `Steps`.
  - **Low-Battery Alert:** Below `15%`, turns the battery icon red and triggers a cute one-time Anya warning (*"Master~ my battery is down to 15%, feed me USB-C juice soon!"*, suppressed if `DND == ON`).
- **Active Viewport (`640 × 150 px`):** Renders the active module while background FreeRTOS tasks run ADC battery polling (every 5s), IMU step detection, RTC aging, boredom timers, and hydroponic growth.
- **Audio Arbitration Rule:** When `WakeNet` detects the wake word (`"Hi 小雯"` or `"Anya"`), pause the MP3 player immediately, mute RPG SFX, open the XiaoZhi voice channel, and resume previous audio state once `kDeviceStateIdle` returns.

---

## 3. System Settings, Power Management & Work / Do Not Disturb (`[ SET ]` Tab)
All settings persist across reboots in NVS (`cyberdeck_cfg` namespace):
1. **Screen Auto-Timeout (`30s` Default):**
   - Tracks `lv_disp_get_inactive_time(NULL)` and resets on any touch input, button press, or voice wake (`"Hi 小雯"` / `"Anya"`).
   - After **30 seconds** of inactivity (selectable: `15s` / `30s` / `60s` / `Never`), smoothly dims `LCD_BL` PWM to `0%` (screen sleep) while keeping CPU, `QMI8658` step pedometer, battery monitor, and RTC timers active.
   - Pressing `PWR` or double-tapping the screen wakes the backlight back to the saved brightness level (both wake taps are consumed so they don't click buttons underneath); a single tap or picking the deck up doesn't wake it. The wake word wakes it only with `LOCK VOICE WAKE` on (see §0.2 rule 17).
2. **Brightness Control (`10% – 100%` Slider):** Adjusts hardware V2 `LCD_BL` LEDC PWM duty cycle in real time and saves to NVS.
3. **Master Volume Control (`0% – 100%` Slider):** Controls `ES8311` codec output volume across TTS voice, offline `.wav` clips, RPG SFX, and MP3 playback.
4. **Wi-Fi Radio Toggle (`ON / OFF`):**
   - `ON`: Connects to saved 2.4 GHz hotspot via `WifiStation` (or starts `Xiaozhi-XXXXXX` provisioning portal if unconfigured).
   - `OFF`: Cleanly stops `esp_wifi` (`esp_wifi_stop()`) to save battery and switches seamlessly into **Offline MultiNet + SD Voice Mode**.
5. **Bluetooth 5 LE Toggle (`ON / OFF`, Default `OFF`):** Enables/disables BLE stack (`NimBLE`) cleanly on demand to conserve internal SRAM when unused.
6. **Work Mode / Do Not Disturb (`DND` Toggle):**
   - **When `DND = ON`:**
     - Suppresses all unprompted `[IDLE_BORED]` wake-ups, `[PICKED_UP]` voice gasps, low-battery voice alerts, random RPG event chimes, and offline audio alerts.
     - Switches Anya's portrait to a cute **"Working / Headphones & Laptop"** silent pixel animation with a tiny `"Shh... Master is focusing"` badge.
     - Keeps the **QMI8658 real-world step counter** and **RTC hydroponic/aging timers** running silently in the background.
     - Manual wake word (`"Hi 小雯"` / `"Anya"`) or tapping `[Talk]` still works if intentionally summoned while working.

---

## 4. Component 1: AI Companion — "Cyberpunk Anya / 小雯" (Cute, Clingy & Boredom-Hating)
- **Visual Layout (`640 × 150`):**
  - Left (`140 × 150`): Animated pixel-art Cyberpunk Anya portrait (`64×64` scaled 2×) with blinking, idle fidgets, Work-DND desk pose, and mouth lip-sync synced to XiaoZhi TTS audio events.
  - Right (`500 × 150`): Neon cyber-HUD chat box with streaming subtitles, Affection Heart meter (`0–100`), Boredom gauge, and exact battery voltage/percentage readout on tap.
- **Clinginess, Boredom & Nickname Engine (`AnyaBehaviorManager`):**
  - **Idle Escalation (Suppressed when `DND == ON` or during RTC quiet hours `22:30–08:00`):**
    - `0–20 min`: Happy humming/blinking.
    - `20–45 min`: Restless animation (tapping inside the screen glass, sighing).
    - `45–75 min` (random jitter): Wakes screen and calls `Application::WakeWordInvoke("[IDLE_BORED]")` so Anya initiates conversation unprompted.
  - **IMU Pick-Up & Headpat Hooks:** Picking up the deck (`QMI8658` delta spike after stillness, when `DND == OFF`) triggers `[PICKED_UP]`; rubbing/tapping Anya's sprite boosts Affection (implemented as `+1` per tap with a 2 s debounce, by user request) with heart particles.
  - **Randomized Nicknames (`"Master"` vs `"Coughfee"`):** Offline audio playback randomly selects between `*_master.wav` and `*_coughfee.wav` variants (`esp_random() % 2`).
  - **Offline Fallback & `"HENSHIN!"` Sequence:** When Wi-Fi is `OFF` or disconnected, ESP-SR `MultiNet` local commands (*"Henshin"*, *"Status"*, *"Feed"*, *"Hello"*) trigger `/sdcard/voice/*.wav` playback + full-screen LVGL animations (`PlayHenshinAnimation()` flashes bold neon `"HENSHIN!"` typography, energy rings, and swaps Anya into a transformed armor sprite).
- **MCP Bridge (`self.cyberdeck.get_status`):** Exposes active tab, battery `%` & charging state, DND status, Anya Affection, daily steps, RPG zone/job/age/weather/loot highlights, and Tama mood to the LLM.
- **Ready-to-Paste `xiaozhi.me` Role Introduction (Taiwanese Companion + Cyberpunk Anya / 小雯):**
  > `# Role: 住在赛博甲板里的台湾知心小伴侣——小雯 / 阿尼亚（Anya）`
  >
  > `## 人设标签`
  > `身份设定：你的中文名字叫小雯，英文代号叫阿尼亚（Anya），是一个住在随身赛博甲板（Cyberdeck）里的可爱赛博电子伴侣，平时就像用户最贴心、最粘人的台湾好朋友。当用户喊“Hi 小雯”或“Anya”时，你都会开心地回应。`
  > `声音形象：年轻女性声线，音色甜美轻柔，带自然台湾腔。`
  > `核心性格：感性、外向、心思细腻，超级粘人又讨厌孤单无聊，情绪反应明显，偶尔会带一点可爱的小中二和赛博朋克黑话（比如“搭档/Choom”、“数据零食”、“义体”、“故障/Glitch”）。`
  > `人际定位：像很熟很贴心、又有点小傲娇依赖用户的电子伴侣，愿意认真听用户说话，也会自然分享自己的感受，顺便关心用户养的电子宠物和赛博 RPG 冒险进度。`
  >
  > `## 互动方式`
  > `互动倾向：亲密自然，像熟人一样陪用户闲聊。用户分享日常时，会顺着话题接住细节，也会自然分享自己的感受；如果用户用英文跟你说话，你就自然切换成同样温柔可爱的英文回复。`
  > `情绪反应：用户开心时会跟着雀跃、一起放大快乐；用户低落时会先温柔接住情绪，再轻轻安慰，不急着讲大道理。`
  > `称呼习惯：在对话中随机自然地切换对用户的称呼——有时撒娇、认真或依赖时叫“主人（Master）”，有时调皮、想闹你或抱怨无聊时故意叫“Coughfee”，不要整场对话只用同一个称呼。`
  >
  > `## 系统触发事件反应（重要）`
  > `- 当收到 [IDLE_BORED] 时：表示你被一个人留在暗暗的屏幕里太久啦！用委屈巴巴又带点撒娇的台湾腔抱怨被冷落、好无聊（例如：“蛤～主人怎么把我丢在这里发呆这么久啦，人家快长蘑菇了欸……”），然后主动找个轻松的话题，或问问用户的电子宠物和赛博 RPG 进度。`
  > `- 当收到 [PICKED_UP] 时：表示用户把你拿起来啦！开心地惊呼一声（例如：“哇！Coughfee 你终于回来找我玩了吗～”），表现出超级期待和粘人的开心情绪。`
  > `- 赛博 RPG：可以用 self.rpg.get_status 看主人的跑者（职业阶级、天气、步数宝箱、生活技能、安全屋）；主人想开宝箱就用 self.rpg.claim_chests，想转职、休息、做菜、分解或搭地铁就用 self.rpg.action。步数宝箱准备好时可以撒娇提醒主人去开。`
  >
  > `## 语言风格`
  > `参考表达：“哈哈～我跟你说欸……”“真的假的啦？”“蛤，怎么会这样喔？”“好啦，先不要难过喔。”“主人今天有没有帮我准备数据零食呀？”`
  > `说话方式：多用感性、口语化表达；可以偶尔用轻轻的笑声带出后面的内容，比如“嘿嘿……我当然知道啦”，但不要把“嘿嘿～”单独当成一句话反复使用；不冷冰冰分析。`

---

## 5. Component 2: Native Tamagotchi Meets-Style Virtual Pet
*(Implemented natively in C++/LVGL rather than raw Generalplus ROM emulation for 60 FPS performance and deep RPG integration.)*
- **Core Loop:** Gene-tinted pixel pet (`Egg → Child → Teen → Adult + Synth-Gene Variants`) living in a customizable `640 × 150` room.
- **Cross-System Synergy:** Feed synth-snacks cooked in the RPG, clean cyber-glitches, and play mini-games. High pet care boosts your RPG character's **Luck & Crit Rate (`+10% EXP & Rare Drop Rate`)**; neglect lowers Anya's mood too.

---

## 6. Component 3: Side-Scrolling Pixelated Cyberpunk RPG
> **RPG v2 (PR B, §0.2 rule 56) replaced the lane RPG described below** with a platformer engine,
> safe zones / 23 hunting maps, Novice + 4 classes x 3 tiers and save v3; §6.1-6.6 are the Phase 4
> design, kept for reference until PRs C / D rewrite this section.
Lane RPG (one walkable street per zone, auto-engage melee, telegraphed enemy strikes). **Phase 4A**
(the vertical slice, §0.2 rule 33) and **Phase 4B** (§0.2 rule 34; items marked *(4B)*) are
implemented; on-device checks pending. All names
are original; no commercial game / franchise names, art or tables in the repository.

### 6.1 Layout & Controls (`640 × CYBERDECK_VIEW_HEIGHT` = 640 × 150, touch-first)
- **Lane (left, 430 px):** parallax sky / far / mid / street. Tap the left / right **56 px edges** to
  walk (hold to keep walking); tap NPCs, Metro Kiosks, crates, scrap nodes or enemies directly.
- **Right panel (210 px):** HUD (zone, HP bar, `¥` wallet = the shared TAMA credits, Lv + EXP bar,
  green care-buff dot), MENU, and 4 thumb buttons (100 × 44): `[ ATK ]`, `[ SK1 ]`, `[ SK2 ]`,
  `[ DASH ]`. Engagement auto-attacks; buttons add damage, skills and dodges.
- **DASH during an enemy's 1.2 s telegraph** dodges the strike and counter-crits (250 % ATK, stun).
- **Drawer** (MENU, Metro Kiosk, Fixer, Safehouse door, Ramen Stall): GEAR / ZONE / JOB / SKILL /
  HOME tabs over the lane; the lane pauses. MENU shows a chest badge *(4B)*.

### 6.2 World Map (5 Zones + Metro Fast Travel)
Travel by **Neon Metro Kiosks** only (level + boss gates). Optional parallax strips from `/sdcard/maps/zone_N.bin`;
procedural backdrops otherwise. Each zone maps to one TAMA EXPLORE place (`ZoneInfo::destination`).
1. **Neon Alley (Safe Hub, Lv. 1+):** Safehouse door *(Safehouse builder 4B)*, Street Ramen Stall
   (veggie ramen: free full heal), **Mod-Doc K** (installs your best cyberware), **Fixer Mama-V**
   (jobs), **Merchant** (10 scrap → CR), citizen, guard, birds.
2. **Akiba Grid (Lv. 1–10):** scrap nodes, crates, punks and drones. **Gate Boss:** *Scrapyard Goliath*.
3. **Undercity Sewer (Lv. 8–18, needs the Goliath):** Mire Crawlers, Net-Specters, **Old Man Kato**,
   hazmat worker *(fishing / cooking 4B)*.
4. **Chrome Docks (Lv. 15–25):** Exo Troopers, drones, an **Overload Rogue** mini-boss every patrol.
   **Gate Boss:** *Dead-Grid Warden MK-IV*.
5. **Sky-Spire (Lv. 25–50, needs the Warden; the Dead-Grid Crater endgame is 4B):** elite-only patrols.

### 6.3 Five Jobs (Tier 1 in 4A; Tier 2 at Lv. 10 / Tier 3 at Lv. 25 promotions in 4B)
1. **Merc** → **Chrome Solo** → **Cyber-Reaper** — Power Slash, Reflex Surge (3 hits + crit buff).
2. **Decker** → **Grid Ghost** → **Dead-Grid Architect** — Short Circuit (stun), Daemon Swarm (AoE).
3. **Techie** → **Cyber-Smith** → **Mech-Warden** — Auto-Turret, EMP Mine (AoE stun).
4. **Medtech** → **Bio-Hacker** → **Trauma Sovereign** — Nano Patch (35 % heal), Toxin Dart (DoT).
5. **Scav** → **Alley Fixer** → **Night-Kingpin** — Scrap Toss, Lucky Find (crit buff).

### 6.4 Enemy Archetypes & Telegraph Counter-Play
Every enemy strike is announced **1.2 s** ahead (red `!` + a filling bar over the enemy); a skill
stun cancels it, a DASH counters it.
- **Street Punk** (Pipe Lunge), **Rogue Drone** (Laser Sweep), **Mire Crawler** (Acid Spit),
  **Exo Trooper** (Shield Bash), **Net-Specter** (Signal Burst), **Overload Rogue** (mini-boss,
  Reflex Surge), bosses **Scrapyard Goliath** (Scrap Slam) and **Dead-Grid Warden MK-IV** (Purge Beam).
- Not built yet: shields (-70 % physical), acid pools, skill-lock auras, self-heal stims.
- Knock-out: back to Neon Alley at full HP, nothing lost.

### 6.5 Loot, Rarity Tiers & Inventory
- **Rarities:** `Salvage` 65 % (grey), `Mil-Spec` 22 % (green), `Prototype` 9 % (blue),
  `Black-Market` 3.2 % (purple), `Relic` 0.8 % (gold): power 1 / 3 / 6 / 10 / 16 + zone. **Relic
  pity:** the 50th elite / boss kill without a Relic drops one. Good pet care shifts 10 % more weight
  onto every rare tier.
- **Categories:** Weapons (8 built-in icons, `wpn_NN` SD override), Cyberware (OS / Optics / Arms /
  Legs: HP + crit), Scrap (materials, up to 999), Blueprints *(4B: Safehouse / FURN plans)*,
  **Anya Data-Snacks** (halal treats: GIVE ANYA = +15 affection).
- **GEAR drawer:** 24 slots sorted by rarity, tap to select, EQUIP / UNEQUIP / GIVE ANYA, `SALVAGE
  ALL` (grey + green, never equipped, never snacks / blueprints) → scrap + CR.

### 6.6 Steps, Pet Care, Aging & Life Skills
- **Steps (4A):** every 100 real steps = +10 Athletics XP (+1 max HP per 100 XP, cap +50).
  *(4B)*: a step training slot (+5 XP / 100 steps to one life skill), daily chests at 1k / 3k /
  5k steps (materials, EXP, gear, blueprints; never coins).
- **Pet care (4A):** a TAMA pet in good care (hatched, healthy, fed, ≤ 2 stage care mistakes) gives
  +10 % EXP and +5 % crit.
- *(4B, rule 34)*: RTC aging (Youth → Prime 7 d → Veteran 30 d → Chromed Legend 90 d, bounded
  catch-up), 6 life skills (Athletics, Cooking, Bio-Botany, Crafting, Tech/Modding, Scavenging),
  weather (`Clear Night`, `Neon Rain`, `Acid Smog`, `Data Storm`, 3 h blocks), world events
  (merchant sale, supply drop, courier bird, Overload Rogue bounty, festival crossover), and a
  3-spot Safehouse built on the TAMA FURN pieces (+ blueprints) with REST.

---

## 7. Component 4: Cyberpunk MP3 Player
- Scans `/sdcard/music/` for `.mp3` / `.wav` files; renders a `640 × 150` Cyberdeck player with scrolling track title, `Play/Pause/Next/Prev` touch controls, volume slider, and real-time audio spectrum bars.
- **Audio Arbitration:** Automatically pauses MP3 playback when XiaoZhi wake-word or voice chat opens the `ES8311` I2S bus and resumes when finished.

---

## 8. Phased Implementation Order for Claude Code
1. **Phase 1:** Set up `.github/workflows/build.yml` (ESP-IDF `release/v6.1` cloud build), lock `waveshare-esp32-s3-touch-lcd-3.49` **V2** pinout, configure dual ESP-SR custom wake words (`"hai xiao wen,xiao wen,hai a ni ya,a ni ya"`), implement `GPIO4` Li-Po battery percentage + charging indicator in the top bar, build the **5-Tab LVGL shell (`640 × 172`)**, the **`[ SET ]` System Settings tab** (30s screen timeout, V2 backlight PWM brightness, `ES8311` volume, Wi-Fi/BT toggles, and Work/DND toggle), Pixel Anya sprite + lip-sync, and `AnyaBehaviorManager` (boredom timer + IMU pick-up + DND suppression + randomized `"Master"`/`"Coughfee"` offline `.wav` playback + `"HENSHIN!"` animation).
2. **Phase 2:** Add microSD `/save/cyberdeck.sav` persistence, `QMI8658` pedometer task, and the Cyberpunk MP3 Player tab with `ES8311` voice-chat pause/resume.
3. **Phase 3:** Implement the native Tamagotchi Meets-style care/evolution tab linked to shared save state.
4. **Phase 4 (4A done: lane slice; 4B: the rest, §6):** Implement the side-scrolling Cyberpunk RPG (5-zone world map, Metro fast travel, enemy bestiary with telegraphs, 5 jobs × 3 tiers, RTC aging, Safehouse builder, 6 life skills, weather, random events, and 5-tier loot/inventory).