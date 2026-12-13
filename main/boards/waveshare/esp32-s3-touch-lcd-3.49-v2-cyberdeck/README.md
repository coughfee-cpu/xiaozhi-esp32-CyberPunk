# Waveshare ESP32-S3-Touch-LCD-3.49B V2 — Cyberdeck Anya / 小雯

Board variant for the Waveshare **ESP32-S3-Touch-LCD-3.49B V2 (Rev1.1)**, which is
electrically identical to the ESP32-S3-Touch-LCD-3.49 V2. It reuses the V2 wiring from
`../esp32-s3-touch-lcd-3.49-v2` (never the V1 pins) and replaces the stock UI with a
640 × 172 landscape "Cyberdeck" shell.

Build (the same command the CI `cyberdeck` job runs):

```sh
python3 scripts/build.py waveshare/esp32-s3-touch-lcd-3.49-v2-cyberdeck \
    --wake-word custom \
    --custom-wake-word "hi xiao wen,xiao wen,hi a ni ya,a ni ya" \
    --custom-wake-word-display "小雯"
```

## Pinout (V2)

| Function | Pin |
| --- | --- |
| LCD (AXS15231B QSPI) | CS 9, PCLK 10, D0–D3 11–14, reset = TCA9554 EXIO5 |
| Backlight PWM | GPIO42, LEDC **TIMER_1 / CHANNEL_1**, enable = TCA9554 EXIO1 |
| Touch (I2C_NUM_1) | SDA 17, SCL 18, addr 0x3B |
| Sensor bus (I2C_NUM_0) | SDA 47, SCL 48: PCF85063 0x51, QMI8658 0x6B, TCA9554, ES8311, ES7210 |
| I2S | MCLK 7, BCLK 15, WS 46, DOUT 45, DIN 6 |
| Battery sense | GPIO4 (ADC1_CH3), divider ×3 |
| MicroSD (SDMMC 1-bit) | CLK 41, CMD 39, D0 40 (D3/CS 38 left unconfigured) |
| Buttons | BOOT 0, PWR 16 (click = screen lock / wake, hold 2 s = power off on battery; power hold = TCA9554 EXIO6) |

The backlight uses its own LEDC timer and channel so the shared `PwmBacklight`
helper (TIMER_0 / CHANNEL_0) cannot retune it. The ES8311 MCLK on GPIO7 comes from the
I2S peripheral, not LEDC.

## Wake words

The build parameters above select the ESP-SR MultiNet (`mn7_cn`) custom wake word with
four aliases. The repository keeps wake-word settings out of board `config.json` files,
so they are passed to `scripts/build.py` instead:
`"hi xiao wen,xiao wen,hi a ni ya,a ni ya"`. Saying **"Hi 小雯"**, **"小雯"**,
**"Hi Anya"** or **"Anya"** wakes the assistant. `CustomWakeWord` splits the list on
commas and registers each alias as its own MultiNet command.
The CI build also passes `--custom-wake-word-threshold 30` (default 20) so these short
phrases trigger less often on background noise.

## Audio

Same ES8311 / ES7210 setup as the stock 3.49 V2 board, with device-side AEC fed by the
ES7210 reference channel. The Cyberdeck differences are:

- **Mic gain:** 24 dB instead of 30 dB, to cut background hiss.
- **Speaker volume curve:** louder in the middle of the range.
- **Echo-tail guard:** after Anya speaks, the mic is fed as silence until 350 ms after
  the last speaker sample, so her own echo is not detected as speech.

## UI

- Top bar (640 × 22): `[ ANYA | TAMA | RPG | MP3 | SET ]`, DND badge, Wi-Fi, BT,
  battery icon + %, clock, steps. Tabs are 20 px tall but have a ~48 px touch area.
  The battery turns red below 15 %.
- `[ ANYA ]`: 64 × 64 pixel-art portrait drawn at 2×, with blinking, idle fidgets,
  a Work/DND desk pose, an armored Henshin pose and lip-sync while XiaoZhi speaks.
  The HUD shows subtitles, live affection (AFF) and mood, a wide TALK button and a
  battery chip (tap it to see the exact voltage). Henshin is on a long press of the
  portrait or BOOT.
  - AFF +1 when you tap the portrait (2 s anti-spam) and when a voice chat starts
    (once per 2 min). Saved in NVS.
  - Mood: LISTENING / HAPPY while talking, BORED after 5 min idle, SLEEPY after
    30 min or during quiet hours.
  - Expressions:
    - ANGRY: furrowed brows, red blush and a vein mark.
    - SAD: droopy eyes and a tear.
    - DISAPPOINTED: half-lidded stare and a sweat drop.
    - CURIOUS: tilted head and a `?` sparkle.
    - Also SHY and SURPRISED.
  - Where expressions come from:
    - XiaoZhi's emotions: `happy`, `angry`, `sad` / `crying`,
      `confused` / `thinking` / `curious`, `surprised` and more. Each shows for 6 s.
    - The cloud persona, through `set_mood`.
  - Shaking the deck (|a| > 2.2 g on 2+ samples within 400 ms, polled at 20 Hz)
    plays a 3 s DIZZY head-spin: `@_@` eyes, circling stars and a head wobble.
  - MCP tools for the cloud persona:
    - `self.cyberdeck.set_affinity` (delta -5..+5)
    - `self.cyberdeck.set_mood` (HAPPY, SHY, SURPRISED, BORED, SLEEPY, ANGRY, SAD,
      DISAPPOINTED, CURIOUS, DIZZY)
    - `self.cyberdeck.get_status`
    - `self.music.list_tracks`: up to 30 tracks with their number, title and artist
    - `self.music.play`: `query` (title / artist text) or `index` (1-based). It opens the
      MP3 tab. Anya finishes her short confirmation, then the voice session ends (no extra
      listening turn) and the music starts. Tapping PLAY during a chat ends the session
      straight away.
    - `self.music.control`: `pause`, `resume`, `stop`, `next`, `prev`, `repeat_off`,
      `repeat_all`, `repeat_one`, `viz_drive`, `viz_matrix`, `viz_city`
- `[ SET ]`: brightness (10–100 %), volume (0–100 %), screen timeout
  (15 s / 30 s / 60 s / never), Wi-Fi, BLE and Work/DND toggles. These are saved in the
  NVS namespace `cyberdeck_cfg`.
- `[ TAMA ]`, `[ RPG ]`: placeholders for later phases.

## MP3 player (`[ MP3 ]`)

- **Music files:** put `.mp3` / `.wav` (16-bit PCM) files in `/sdcard/music/`
  (one level of sub-folders is scanned) or the card root. Up to 256 tracks are
  sorted by path. With no card, or no files, the tab shows
  `NO SD / ADD .MP3 TO /MUSIC`; insert a card and tap **RESCAN**.
- **Playback:**
  - A decoder task (core 1, priority 6, above LVGL) reads the card in 8 KB
    chunks, decodes MP3 with `esp_audio_codec` and resamples to the ES8311
    rate, mixing stereo to mono for the single speaker.
  - It fills a 64 KB PSRAM buffer (~1.4 s). A writer task (core 1, priority 7)
    feeds the speaker from that buffer, so SD or screen work can't cause dropouts.
  - The master volume applies.
- **Voice chat comes first:** music holds while XiaoZhi is connecting,
  listening or speaking, while an offline voice clip plays, or while TTS is
  queued, then resumes by itself.
- **Speaker:** every output (TTS, music, SD clips) goes through a 150 Hz
  high-pass (the small speaker rasps on sub-bass) and a peak limiter at
  ~80 % of full scale. Volume tops out at -3 dB (70 % = -6 dB). The ES8311 DAC no longer gets esp_codec_dev's +3.6 dB
  boost, so loud replies don't clip. Music is resampled to the codec's 24 kHz,
  so pitch and speed are exact.
- **Half duplex:** while Anya speaks (and for 350 ms after), the mic feeds
  silence to the voice pipeline. Her own voice can't cut her off, but you
  can't talk over her either; use TALK.
- **Wake word during music:** while music is audible, wake-word / AFE
  inference is paused to free CPU, so say "Hi 小雯" only after pausing, or tap
  **TALK** on the ANYA tab. It comes back as soon as playback pauses or stops.
- **Layout:** 96 × 96 cover, title, artist / album, current and next lyric line,
  seek bar (`mm:ss / mm:ss`, drag to seek), **PREV / PLAY / NEXT**,
  **RPT** (`OFF` → `ALL` → `ONE`, saved in NVS) and **VIZ** (also tap the
  visualizer).
- **Metadata:**
  - ID3v2.2–2.4 (`TIT2`, `TPE1`, `TALB`, `APIC`) and ID3v1 are read.
  - When the artist tag is missing, a title tag of the form "Artist - Title" is
    split; otherwise the file name is parsed (`Artist - Title.mp3`).
  - File names may use ` - `, en/em dashes or underscores, and may start with a
    track number (`01 - `, `01. `).
  - LRCLIB lookups drop "(Official Video)", "[MV]" or "(Remastered)"-style tails.
- **Cover art:** the embedded JPEG `APIC` picture, else `cover.jpg` /
  `folder.jpg` in the track's folder, decoded in PSRAM and centre-cropped. PNG
  or progressive JPEG covers show the cassette icon instead.
- **Visualizers:** `DRIVE` (synthwave road, sports car, tail-light trails,
  horizon EQ), `MATRIX` (hex / katakana rain) and `CITY` (parallax skyline,
  neon signs, flying traffic, rooftop EQ towers). All follow the music's level
  and 8 spectrum bands, measured on the samples being played, and redraw at up
  to 15 FPS, only while the tab is visible and the screen is on.
- **Lyrics:**
  - A `<track>.lrc` file next to the track is used first, so lyrics work offline.
  - Otherwise, with Wi-Fi connected, the deck asks [LRCLIB](https://lrclib.net)
    (`/api/get`, then `/api/search` by track + artist, then free-text `q=`) with
    `User-Agent: XiaoZhi-Cyberdeck/1.0`.
  - Synced lyrics highlight the current line; plain lyrics scroll evenly over
    the track.
  - Downloaded lyrics are saved as `<track>.lrc` beside the track.

## Offline voice clips

Put 16-bit PCM WAV files (mono or stereo, any sample rate) in `/sdcard/voice/`:

```
henshin_master.wav   henshin_coughfee.wav
bored_master.wav     bored_coughfee.wav
picked_up_master.wav picked_up_coughfee.wav
low_battery_master.wav ...
status_*.wav  feed_*.wav  hello_*.wav
```

Each event picks the `_master` or `_coughfee` variant at random. A plain
`<event>.wav` is used if neither variant exists.

## Calibration notes

- `BATTERY_DIVIDER_RATIO` in `config.h` is 3.0, the same as Waveshare's V2 ADC demo.
  Check it against a multimeter.
- **Battery reading:** each 5 s poll averages a burst of 32 ADC reads, dropping the
  highest and lowest quarter. An exponential moving average then removes load sag.
- **Battery curve:** 4.20 V 100 %, 4.06 V 90 %, 3.95 V 75 %, 3.82 V 50 %, 3.70 V 25 %,
  3.55 V 10 %, 3.25 V 0 %.
- **Shown percentage:**
  - It changes by at most 1 % per poll.
  - While discharging it doesn't creep back up.
  - While charging it rises at most 1 % per 30 s, after subtracting the ~0.1 V that
    the charger adds.
- The board has no VBUS or charger status pin, so the deck treats a sustained voltage
  rise, or a reading above a full cell, as charging.
- If touch comes out mirrored after the landscape rotation, change
  `DISPLAY_LANDSCAPE_ROTATION` to `LV_DISPLAY_ROTATION_270`.
