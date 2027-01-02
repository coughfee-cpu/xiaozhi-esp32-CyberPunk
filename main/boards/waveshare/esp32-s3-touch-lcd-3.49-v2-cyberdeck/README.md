# Waveshare ESP32-S3-Touch-LCD-3.49B V2 — Cyberdeck Anya / 小雯

Board variant for the Waveshare **ESP32-S3-Touch-LCD-3.49B V2 (Rev1.1)**, which is
electrically identical to the ESP32-S3-Touch-LCD-3.49 V2. It reuses the V2 wiring from
`../esp32-s3-touch-lcd-3.49-v2` (never the V1 pins) and replaces the stock UI with a
640 × 172 landscape "Cyberdeck" shell.

Build (the same command the CI `cyberdeck` job runs):

```sh
python3 scripts/build.py waveshare/esp32-s3-touch-lcd-3.49-v2-cyberdeck \
    --wake-word custom \
    --custom-wake-word "hai xiao wen,xiao wen,hai a ni ya,a ni ya" \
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
| Buttons | BOOT 0, PWR 16 (press < 0.8 s = screen lock / wake, hold 2 s = power off on battery, with a "Hold to power off..." hint at 1.2 s; the board switches off when PWR is let go; power hold = TCA9554 EXIO6). Releases are debounced (60 ms), so a bouncy contact never locks mid-hold. Interrupt-driven, so they also wake the chip from light sleep |

The backlight uses its own LEDC timer and channel so the shared `PwmBacklight`
helper (TIMER_0 / CHANNEL_0) cannot retune it. The ES8311 MCLK on GPIO7 comes from the
I2S peripheral, not LEDC.

## Wake words

The build parameters above select the ESP-SR MultiNet (`mn7_cn`) custom wake word with
four aliases. The repository keeps wake-word settings out of board `config.json` files,
so they are passed to `scripts/build.py` instead:
`"hai xiao wen,xiao wen,hai a ni ya,a ni ya"`. Saying **"Hi 小雯"**, **"小雯"**,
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
  battery icon, board temperature (°C; amber above 55, red above 65), clock and
  today's steps (QMI8658 pedometer, saved in NVS, reset each day). Tabs are 20 px tall but have a ~48 px touch area.
  The battery turns red below 15 %.
- `[ ANYA ]`: 64 × 64 pixel-art portrait drawn at 2×, with blinking, idle fidgets,
  a Work/DND desk pose, an armored Henshin pose and lip-sync while XiaoZhi speaks.
  The HUD shows live affection (AFF, with its bar) and mood (an outlined badge),
  subtitles, a wide TALK button and a battery chip (tap it to see the exact voltage).
  Subtitles wrap in a 482 px wide box that starts under the AFF / mood header row
  (its height follows the font, so the mood badge never covers a line) and fills
  the space down to TALK (3 lines);
  a longer reply shows its first lines, waits 2.5 s, then glides slowly to the end
  by itself (about 12 px/s; it can be dragged). The mood badge keeps each mood for
  at least 1.5 s, and a name too long for it glides slowly back and forth. Henshin is on a long press of the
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
  - Picking the deck up after it rested for 2 s (a smooth lift with a turn or tilt)
    while the screen is on makes her HAPPY for 4 s, with +1 AFF and a short greeting
    (each at most once a minute; the greeting only when nothing is playing and DND
    is off). Holding it in hand won't re-trigger for 15 s. It never wakes a locked
    screen.
  - MCP tools for the cloud persona:
    - `self.cyberdeck.set_affinity` (delta -5..+5)
    - `self.cyberdeck.set_mood` (HAPPY, SHY, SURPRISED, BORED, SLEEPY, ANGRY, SAD,
      DISAPPOINTED, CURIOUS, DIZZY)
    - `self.cyberdeck.get_status`
    - `self.tama.get_status` / `care` / `select_egg` / `shop_equip` / `train` /
      `battle_wild` / `colosseum` (see the TAMA section)
    - `self.audio.*`: online radio, podcasts and a music API (see "Online audio")
    - `self.music.list_tracks`: up to 30 tracks with their number, title and artist
    - `self.music.play`: `query` (title / artist text) or `index` (1-based). It opens the
      MP3 tab. Anya finishes her short confirmation, then the voice session ends (no extra
      listening turn) and the music starts. Tapping PLAY during a chat ends the session
      straight away.
    - `self.music.control`: `pause`, `resume`, `stop`, `next`, `prev`, `repeat_off`,
      `repeat_all`, `repeat_one`, `viz_drive`, `viz_matrix`, `viz_city`
- `[ SET ]`: brightness (10–100 %), volume (0–100 %), screen timeout
  (15 s / 30 s / 60 s / never), Wi-Fi, BLE, Work/DND and LOCK VOICE WAKE toggles. These
  are saved in the NVS namespace `cyberdeck_cfg`. Wi-Fi OFF stops everything Wi-Fi is
  doing at once: a reconnect attempt, the pairing hotspot and the station; the top-bar
  Wi-Fi icon disappears. Wi-Fi ON reconnects, or opens the pairing hotspot again when
  no network is saved.
- **microSD save mirror:** with a card inserted, the settings (brightness,
  volume, screen timeout, DND, LOCK VOICE WAKE, MP3 repeat / VIZ, ANYA affection)
  and the TAMA pet are also kept in `/sdcard/save/settings.txt` and
  `/sdcard/save/tama.sav` (the RPG in `/sdcard/save/rpg.sav`). Flashing
  `merged-binary.bin` at `0x0` erases NVS; on the next boot the settings come
  back from the card (only when NVS is empty) and so do the pet and the RPG
  character, with the offline time replayed. NVS stays the main store, but a
  brand-new NVS save (a GEN 1 egg choice / an untouched Lv 1 character, e.g.
  from a boot without the card) never wins over a card save with progress, so
  the card is never overwritten by it. Reads fall back to a leftover `.tmp`,
  then `<name>.bak`: the first time a boot replaces a file, the old one is kept
  as `.bak` (one generation). Without a card nothing changes. The pet file is
  refreshed at most once a minute after a save, and on a PWR power-off. For
  updates flash the `..._app_0x20000` artifact (`xiaozhi.bin`) at `0x20000`:
  it never touches NVS (root `README.md`).
- `[ TAMA ]`: Cyberpunk virtual pet (see below). The TAMA tab label blinks red
  when the pet needs care.
- `[ RPG ]`: side-scrolling lane RPG, Phases 4A + 4B (see "RPG" below).

### Responsiveness

- Touch is read at 100 Hz and LVGL runs on a 5 ms tick, so taps register on the next
  frame. Lists start scrolling after 3 px of drag (even when
  the drag starts on a button) and coast after a flick, without rubber-banding at the ends.
- The screen is drawn into two frame buffers: one frame is sent to the panel by a
  separate task on the other CPU core while the next one is drawn.
- The clock, temperature and step counter in the top bar wait while your finger is
  down or a list is scrolling, and catch up as soon as you lift it.
- Settings are written to flash 500 ms after your last change (all at once), never
  inside a tap or drag. The volume label follows your finger; the speaker volume
  follows up to 15 times a second.
- TAMA art from the SD card is loaded into PSRAM in the background after boot, so
  opening menus or equipping items never waits for the card. The habitat animation
  pauses while you scroll a list.

### Screen lock and battery

- The screen locks after the timeout or on a PWR click. Locking turns off the
  backlight, stops all drawing, and lets the chip drop its clock and enter automatic
  light sleep when nothing needs it. The panel itself stays powered (putting it to
  sleep broke it on wake), and on unlock the backlight comes on only after a fresh
  frame is drawn.
- **Unlock** with a PWR press or a **double tap** (two quick taps, lifted within
  0.5 s of each other and close together, each held at least ~0.1 s; neither tap presses anything
  underneath). The serial log shows `Touch(locked): press at (x, y)` / `Touch(locked): release`
  for every locked touch, then `Lock: first tap` / `Lock: second tap ... unlock`, or
  `Lock: tap rejected (<reason>)` (held too long, bounce, ...). A single tap, picking the
  deck up, a low battery or Anya getting bored never wakes it.
- **LOCK VOICE WAKE** (SET tab, off by default): off means the microphones, the
  wake word and the speaker codec power down right after locking (best battery). On keeps "Hi 小雯" / "Anya" working
  with the screen off (and wakes it), at the cost of the chip staying awake.
- **Music keeps playing** while locked at full quality; only the screen and the
  visualizer are off.
- **Steps keep counting** while locked: with the gyroscope off, the motion sensor
  buffers its readings (31.25 a second since PR #47) and the deck counts them every
  3 seconds with the same step filter it uses when unlocked. The pet keeps living on a once-a-minute tick and is saved every
  15 minutes (at once on power-off).
- Shakes and lifts aren't detected while locked.
- **RESET button:** a clean reboot, also on battery (the power-hold line is never
  released during boot).
- **Checking the locked current:** the serial log prints a `Locked N s:` line and the
  list of power-management locks 3 s, 20 s and 60 s after each lock. Locked and idle,
  nothing should hold the CPU or the audio path. Since PR #46 a `Power lock:` /
  `Power wake:` line lists battery mV / %, Wi-Fi, BLE, I2S, the motion sensor mode,
  backlight duty / enable, panel and touch state, and `Battery wake: 3861 mV 60 % (-13 mV,
  -1 % in 312 s)` plus `Locked drain estimate: ~N mA` compare the battery at lock and wake.
  The same values are in `self.cyberdeck.get_status` under `power`.
- **Deeper standby (PR #46):** the backlight driver's enable line also switches off while
  locked, and after 5 minutes locked with nothing playing the touch controller stops being
  polled: then only PWR unlocks (the double tap works for the first 5 minutes). When the
  microphones come back after a lock, the ES7210 is checked and re-initialised if it lost its
  setup.
- **Locked power fixes (PR #47):** once both codecs are closed the deck also switches both
  I2S channels off (they could stay on and keep the CPU from sleeping). The lock dumps now run
  on the main task and list which tasks used the CPU since the lock (`Task audit ...`, per core).
  A `Wake snapshot (before restore)` line shows the locked state as it was (deep standby,
  touch poll rate, backlight enable) and `Wake: first frame N ms after wake` the wake latency.
  `Battery lock:` / `Battery wake:` lines show the smoothed and raw mV, the shown % and the
  battery-curve %, and whether USB-C was detected; `Locked drain estimate: ~N mA` only appears
  for a lock of at least 15 minutes on battery whose mV and % agree (otherwise `none (<why>)`).
  The shown % moves 1 % per 5 s at most (only upward on USB), so it can lag the voltage.

- **Wi-Fi / wake word lag fixes (PR #48):** with Wi-Fi and the wake word running, the first
  TAMA sound used to reconfigure the speaker channel under the live microphone; the mic task
  then spun, the wake word buffer overflowed (`AFE(FEED) full`), the watchdog fired and TAMA
  sounds stayed silent until the ANYA tab. Now the speaker opens together with the mic while
  the screen is awake, a failing mic read sleeps instead of spinning, the wake word and sound
  decoder run above the UI, sounds go through a small queue (dropped after 0.4 s instead of
  playing late), the hidden ANYA portrait and unchanged TAMA / RPG frames aren't redrawn, and
  a `UI diag` line (fps, free SRAM, codec, sound queue) is logged on each tab switch and every
  30 s. A missing optional clip such as `henshin` is noted once.

- **Frame rate and offline fixes (PR #49):** the wake word and sound tasks now run on the
  other CPU core from the UI, the wake word pauses while Wi-Fi is off (nothing could answer)
  and during TAMA fights / RPG combat (say `self.cyberdeck.set_game_voice_wake` on by voice to
  keep it; TALK always works), MQTT no longer retries DNS with no network (it reconnects as
  soon as Wi-Fi does), and fights run in real time even when frames are slow. Each `UI diag`
  is followed by a `UI frame` line (render / flush / wait times, touch interval, slowest
  timer, CPU per core, top 3 tasks), and a stalled tick (>= 150 ms) logs a `UI spike` line.

- **Locked speaker amp + battery report (PR #50):** the speaker amplifier (TCA9554 EXIO7) is
  switched off while the screen is locked and nothing plays, and back on before the next sound
  (awake it stays on, so sounds are instant). The serial log now shows how much of a lock the
  chip spent in light sleep and whether the step counter's FIFO drains stayed on time (lock
  dumps at 3 s, 10 s, 60 s and 10 min). After a lock of 10 minutes or more the deck shows a
  short note on wake, e.g. `Locked 2h45m: -9% (-120 mV), ~33 mA, sleep 97.4%, +412 steps`; the
  same numbers are in `self.cyberdeck.get_status` (`power.last_lock`), so a night on battery
  reports itself without a USB log.

  **Post-flash board test (PR #50):**
  1. *Amp switch:* ask Anya to run the speaker amp test (`self.cyberdeck.speaker_amp_test`). Her
     reply should be **silent** (the amp pin is held low for 6 s), and sounds come back after
     that. If you hear the reply, report it: the pin does not switch the amp.
  2. *Lock walk (10-15 min):* note the step count, lock with PWR, walk a counted number of
     steps (e.g. 500), wake with PWR. The count should rise by about what you walked; the wake
     note and the log's `Lock summary: steps +N, fifo drains ... full 0, late 0` should agree.
  3. *Audio right after unlock:* wake with PWR and immediately (a) say "Hi 小雯" / "Anya",
     (b) tap TALK, (c) tap a TAMA button. The first word of Anya's reply and the first TAMA
     sound must be complete, with no pop or click. The log shows `Speaker amp: EXIO7 high
     (speaker open)` before the sound.
  4. *Overnight:* lock on battery as before; on wake read the note (or `power.last_lock`) and
     compare the mA with the previous ~33 mA, and check `sleep` is high (90 %+).

- **Light sleep, banner, offline fixes (PR #51)**, from the PR #50 COM3 log (light sleep
  0.0 % on every lock):
  - the MP3 player's speaker task no longer wakes every 20 ms when nothing plays (that kept
    the chip from ever light-sleeping); it sleeps until PLAY / a state change wakes it;
  - lock dumps say `light sleep N % (attempts A, slept S, ...)`: `attempts 0` means FreeRTOS
    never idled 30 ms (a busy task), `slept 0` with attempts means every sleep was too short;
  - **with a PC on the USB port the chip stays awake on purpose** (`usb_serial_jtag` lock in the
    dumps, so COM3 keeps logging); unplug it (or use a wall charger) to measure the lock. The
    battery lines say `usb yes (host)` (PC frames seen) or `usb yes (voltage)` (the voltage
    guess, e.g. a wall charger), and a reboot on USB no longer reads 98 %;
  - the wake banner is no longer wiped by the clock refresh, and every wake logs
    `Wake banner: shown` or `skipped (<reason>)`; `get_status` logs the `power.last_lock` it
    returns (with `step_buffer_drains`), and its description tells Anya about it;
  - offline, the MQTT client is stopped (no hidden retries every 15 s); it restarts when Wi-Fi
    connects;
  - wake phrases are now `hai xiao wen, xiao wen, hai a ni ya, a ni ya` (MultiNet rejected
    the old `hi ...` spellings), and a detection that arrives just after the wake word was
    parked (lock) is ignored instead of opening a session;
  - a successful EAT / SNACK / USE in FEED plays the success chirp.

  **Post-flash board test (PR #51):**
  1. *Light sleep on battery:* unplug USB, lock for >= 10 min, wake: the banner should show and
     stay ~5 s with `sleep` well above 0 %. Then ask Anya how the last lock went (she reads
     `power.last_lock`).
  2. *On COM3:* lock: the dump lists `usb_serial_jtag` as a held lock and `light sleep 0.0 %
     (attempts ...)`; that is expected with a PC attached. Battery lines say `usb yes (host)`.
  3. *Offline:* turn Wi-Fi off in [ SET ]: one `MQTT client stopped` line, then no MQTT lines
     every 15 s. TALK shows one immediate "can't connect". Turn Wi-Fi on: `Network up:
     reconnecting to MQTT server now`.
  4. *Wake words:* "Hi 小雯", "小雯", "Hi Anya", "Anya" each wake her (no `invalid command` at
     boot); lock right after speaking: no session starts while locked (`Wake word ignored:
     parked by the board` if one was queued).
  5. *FEED:* EAT a ration: a chirp after the button pop.

- **Core 0 diagnostics + locked cadence (PR #53)**, from the PR #51 COM3 log:
  - the AFE's "Ringbuffer of AFE(FEED) is full" warning is muted (errors still print); instead
    `UI diag` ends with `afe_behind N`: seconds in which the wake-word task fell behind real time
    (it should stay 0; a rising count means core 0 is overloaded);
  - a TAMA / RPG sound that can't play in time now shows as `dropped` at once instead of sitting
    in `queued`;
  - while locked, the step FIFO is drained every 3.0 s on a fixed 1 s loop (it drifted to ~3.3 s
    on battery);
  - `power.last_lock` adds `ema_mv_delta`, `usb_at_lock`, `usb_at_wake`, `fifo_full`,
    `fifo_late`, `max_gap_ms`; a missing estimate is `null` with a reason (e.g. `too_short`)
    instead of `-1`.

- **Idle redraw throttle (PR #54):** with Wi-Fi on and the wake word listening, the TAMA habitat
  and the RPG lane redraw at about 2 fps once nothing moves and the screen hasn't been touched
  for 5 s. This frees core 0 for the wake word. Touching the screen, any animation (hop, eating,
  hearts, WC flush, head shake, wall attack, coin cue), a fight, RPG combat or walking brings the
  normal 8 / 25 fps back at once; offline (wake word parked) nothing changes. The RPG world keeps
  running in real time; only its drawing slows. `UI frame` lines show `redraw idle on|off`.
- **Menu taps refresh once (PR #55):** tapping TAMA menu rows, icons or the light button, or
  using the RPG drawer, updates the screen once and keeps the slow idle rate; only touching the
  habitat / lane (or ATK / SK / DASH) brings 8 / 25 fps back for 5 s. While idle and listening,
  the pet no longer starts its wall-attack loop. `UI frame` now says why the slow rate is off:
  `redraw idle off (fight|parked|menu|touch|anim)`.
- **Lower locked drain (PR #56):** in light sleep the display, backlight, audio-clock, SD and
  I2C pins now hold their normal state instead of floating (a test build showed ~54 mA -> ~23 mA
  locked on battery); unused pins stay protected. The speaker amplifier is also switched off when
  you lock right after boot, before any sound has played. The boot log shows `Sleep GPIO: ...`.
- **TAMA sounds + music voice commands (PR #58):** a FEED EAT / SNACK / USE tap plays only the
  chirp (the click no longer goes first and pushes the chirp out); a sound waiting behind the one
  still playing may wait up to 1.2 s (0.4 s before the sound task first sees it); TAMA / RPG sounds
  also play while the app is activating (Wi-Fi on, before idle). `UI diag` splits `dropped` into
  `expired / full / blocked` plus the worst delay, and `UI frame` lists the top 5 core 0 tasks.
  "Play music" always means the microSD player; without a music API the online tool falls back to
  the card too. Radio DJ Host Mode is gone (remove the `[DJ_*]` line from your role prompt).
- **Tap sounds + Wi-Fi + pet care (PR #59):** on the TAMA / RPG tab the wake word rests while you
  tap (3 s after the last touch, 1.5 s after a sound), so every TAMA action's sound plays and the
  icons react quickly with Wi-Fi on (GAME VOICE WAKE keeps it listening). Turning Wi-Fi off and on
  rebuilds the server connection at once, `Connected to ...` shows for 4 s, and pairing mode
  quietly retries your saved network every 3 minutes while no phone is connected to the hotspot.
  DEEP CLEAN is now MEDICINE (20 credits, only when sick: `Not sick!` costs nothing). A pet with
  20 neglect points (care mistakes, plus repeated sickness, injuries and lost battles) or 12 awake
  hours of untreated sickness passes away: a farewell card and a gravestone, then a new egg; your
  credits, trophies, items, rooms and furniture stay. Pets from before this update start counting
  from 0.
- **Shots, music, radio (PR #60):** in SPAR, ADVENTURE and COLOSSEUM every fighter, the 2v2 ally
  and second foe included, fires its folder's `shot.bin` (or `shot1.bin`) and, for a DOUBLE's
  second shot, `shot2.bin`. Without a Music API set, "play online music" goes to the voice
  server's own music service again (the deck no longer swaps in the microSD card); a Music API
  set by voice or `music_api.txt` is used after the next restart. Asking for an SD song while
  the MP3 tab is open now starts it as soon as Anya stops talking (no more `HOLD: VOICE`).
  AAC+ stations (988 FM, Hitz, Fly FM, ICRT) play at normal speed and pitch, and an HTTPS
  station that won't connect (Huaiji) retries once over HTTP.
- **AAC+ radio, UFM (PR #61):** 988 FM, Hitz, Fly FM and ICRT decode as stereo at the AAC
  core rate (PR #60 mistook it for mono at 44.1 kHz, which sounded ghastly), with one locked
  shape per stream. The serial log prints one `AAC: PCM ...` line per station and an underrun
  count on every `Stream buffered` line. Huaiji (never connected) is replaced by UFM 100.3, a
  Singapore Chinese-pop station on plain MP3 96 kbit/s.
- **Calm stations, freeze guard (PR #62):** 988 FM, Hitz, Fly FM and ICRT (AAC+, they stuttered
  and Hitz / Fly FM froze the deck) are replaced by four plain-MP3 128 kbit/s calm / ballad
  stations: Mandopop Love Songs, Cantopop Love Songs, SomaFM Lush and SomaFM Folk Forward. A
  stream the deck can't decode in real time (or that never sends audio) now stops with a
  `Stream guard: ...` log line and the player goes back to stopped, instead of freezing the UI.
- **Wi-Fi OFF crash fix (PR #63):** turning Wi-Fi OFF in [ SET ] while a radio stream (playing,
  paused or just stopped) still had its connection open crashed the deck. The radio stream, any
  station lookup and the voice-server connection now close first, and the radio stops with
  "Wi-Fi off"; then Wi-Fi turns off (usually within a few hundred ms).
- **City hub (PR #64):** the deck now opens on a pixel city: tap a building (ANYA tower, TAMA pet
  house, RPG arena, MP3 boombox, SET workshop; each about 17 x 19 mm) to open it, and tap
  `< HUB` at the top left of any view to come back. The old top-bar tabs, which were easy to
  mistap, are gone. During a TAMA fight or RPG combat only the sign itself in the top bar
  returns (so fight taps never leave the game). A red `!` on the pet house (and a yellow `< HUB` label)
  means the pet needs care. To use your own city picture (640 x 150 after cropping, one
  building per 128 px column), run `tools/hub_art.py your.png --crop x0,y0,x1,y1 --out
  main/boards/waveshare/esp32-s3-touch-lcd-3.49-v2-cyberdeck/hub_art_data.cc` and rebuild.
- **Ribbon bar, sharper art, roster (PR #65):** the top bar is a dark slate purple with a red
  pixel ribbon (`HUB` on the city, `< HUB` in the views; same tap area as before). The city art
  is darker, more saturated and sharper, and no longer squeezed 4 % across. The crop must now
  match 640:150, and `--black`, `--gamma`, `--contrast`, `--saturation`, `--sharpen` and
  `--filter` tune a new picture (defaults = the built-in art). TAMA slots egg1_04, egg1_12,
  egg2_04 and egg2_12 are retired: nothing evolves into them or fights as them, and a pet on
  one of them moves to the next slot of the same stage (04 -> 03, 12 -> 11) with nothing lost.
- **RPG v2 asset format (PR A, nothing changes on screen yet):** the card layout for the coming
  RPG rewrite is fixed: `/sdcard/rpg_assets/mobs/`, `npcs/`, `items/` (`w_van_001.bin` ..
  `w_gho_100.bin`, `c_001.bin` .. `c_100.bin`) as RPGS v1 sprites, and `maps/` with 23 hunting
  maps (`map_1_1.bin` .. `map_6_3.bin`) plus `hub_city.bin` / `camp_1..6.bin` as raw 640 x 150
  RGB565 (192,000 bytes). `scripts/rpg_v2_format.py` writes both formats; see
  `docs/RPG_V2_ASSET_SPEC.md`. Keep converted files on the card, never in the repo. Your
  current `[ RPG ]` tab and its save keep working until the later PRs replace them.

### Boot and voice sessions

- The screen always starts unlocked. The backlight comes on at your saved brightness
  as soon as the first frame is drawn (within 1.5 s at the latest, even if nothing is
  drawn), and never at 0 %.
- During a voice session Wi-Fi power saving is off, so audio isn't dropped. If the
  server closes the session within 6 s of Anya starting to listen after her greeting,
  the deck reopens it once and keeps listening instead of going back to standby.
- The serial log says why every session ends (`listening -> idle: <reason>`).

## Virtual pet (`[ TAMA ]`)

- **Layout:** a 400 × 116 habitat (room, placed furniture, roaming pet, poop,
  sick / heart icons, a blinking `!` alert, credits), a 9-button icon bar
  `STAT FEED WC ! EXPL ITEM LOVE CARE VS` (42 × 44 touch targets) and a 232 px
  panel for the selected screen. The habitat animates at 8 FPS (25 FPS during
  a battle or training), only while the tab is visible and the screen is on.
- **Eggs and evolution (Stages I-VI):** 7 egg lines, all original characters:
  `egg1` Neon Bio-Egg, `egg2` Chrome Core-Egg, `egg3` Plasma Ember-Egg, `egg4`
  Tide Circuit-Egg, `egg5` Glitch Void-Egg, `egg6` Solar Prism-Egg, `egg7`
  Omega Holo-Egg. Each line has 20 forms:

  | Stage | Lasts | Next form decided by |
  |-------|-------|----------------------|
  | Egg | 3 min | hatches |
  | I (baby) | 1 h + a nap | always the line's Stage II |
  | II (in-training) | 6 h | care score: 0 / 1-2 / 3+ → one of 3 Stage III |
  | III (child) | 24 h | care score ≤ 2 and active (≥ 3,000 steps or ≥ 12 trainings) → one of 8 Stage IV |
  | IV (adult) | 36 h | ≥ 10 battles in Stage IV, then the win-ratio roll; care + trainings → one of 3 Stage V |
  | V (perfect) | 48 h | ≥ 15 battles in Stage V + roll; care ≤ 2 and ≥ 20 trainings → one of 2 Stage VI |
  | VI (ultimate) | 72 h | ≥ 20 battles in Stage VI + a Mega Masters trophy + roll → Super Ultimate |

  Care score = care mistakes + overfeeds / 3 + sleep disturbances / 2 in that
  stage (feeding a full pet is an overfeed; poking a sleeping pet is a
  disturbance, counted at most every 10 min). The win-ratio roll uses the
  pet's lifetime record: ≥ 80 % always evolves, 60-79 % half the time, 40-59 %
  a quarter, < 40 % never; a failed roll waits 12 h. Stage time runs through
  the RTC offline catch-up like everything else, and `get_status` shows the
  minutes left and what the evolution is waiting for. The first 13 slots of
  `egg1` / `egg2` are the original 26 characters, unchanged (old saves keep
  their pet; an old baby continues into Stage II, an old adult into Stage V).
- **Custom evolution rules (optional):** put `/sdcard/tama_sprites/evo_rules.txt`
  on the card to define your own branches per egg line. It's read once at boot
  with the SD art. One rule per line, CSV, `#` comments and blank lines ignored:

  ```
  # egg,from_local,to_local,min_cm,max_cm,min_train,max_train,min_overfeed,max_overfeed,min_disturb,max_disturb,min_battles[,min_area]
  3,13,4,-1,-1,-1,-1,3,-1,-1,-1,-1     # egg3 Stage II overfed 3+ times -> slot 04
  3,13,3,-1,-1,-1,-1,-1,-1,2,-1,-1     # woken 2+ times -> slot 03
  3,13,2,-1,1,-1,-1,-1,-1,-1,-1,-1     # at most 1 care mistake -> slot 02
  3,5,16,-1,-1,20,-1,-1,-1,-1,-1,-1    # Stage IV with 20+ trainings -> slot 16
  3,5,14,-1,-1,-1,9,-1,-1,-1,-1,5      # 0-9 trainings, only 5 battles needed -> slot 14
  3,14,17,-1,-1,-1,-1,-1,-1,-1,-1,-1,4 # Stage V once adventure Areas 1-4 are cleared -> slot 17
  ```

  - `egg` is 1-7 and the locals are the `NN` slots of the species ids below.
    `-1` means no limit. Every count is for the current stage only: care
    mistakes, trainings, overfeeds, sleep disturbances and battles are checked
    separately, not added into the care score.
  - When the stage ends, the first rule in file order that matches the pet's egg
    and slot, and whose limits all hold, picks the next form.
  - `min_battles` replaces the stage's battle requirement (10 / 15 / 20 from
    Stage IV, none below); `-1` keeps it. The optional 13th column `min_area`
    (`-1` or 0-7) needs that many adventure areas cleared in order; files with
    12 columns work exactly as before. The win-ratio roll and the Mega
    Masters trophy for Super Ultimate still apply.
  - If the file is missing or no rule matches, the built-in branches decide.
- **Custom display names (optional, PR #52):** put `/sdcard/tama_sprites/names.txt`
  on the card to rename species on screen and in voice replies. One name per line,
  `#` comments and blank lines ignored:

  ```
  # egg<E>_<NN>=CustomName   (E 1-7, NN 00-19, names up to 23 bytes)
  egg1_01=CustomName
  egg1_02=Another Name
  ```

  - It's read once at boot (up to 140 names, 8 KB). Bad lines are skipped and
    the first one is logged (`names.txt: N bad line(s), first at line L`).
  - Names are cosmetic: nothing is saved, the pet isn't reset, and removing
    the file brings the built-in names back. Bedtimes and evolutions still
    follow the built-in species, so a rename never changes how a pet behaves.
  - ASCII names are safest; other characters depend on the screen font.
- **Mixed DOUBLE projectiles (optional, PR #52):** a species folder can hold a
  second shot, `/sdcard/tama_sprites/egg<E>_<NN>/shot2.bin` (16 x 16, same format
  as `shot.bin`, e.g. `tools/convert_tama_fx.py sheet.png --single N --to
  <card>/tama_sprites/egg1_01/shot2.bin`). A DOUBLE then fires `shot.bin` first
  and `shot2.bin` second; SINGLE and CRITICAL keep `shot.bin`. Without it both
  DOUBLE shots use `shot.bin`. It's a loose file (not part of `pack.bin`) and is
  used for your pet and the main foe (not the 2v2 extras).
- **Keep your card files out of git:** `.gitignore` covers `out_sd/`, `sdcard/`,
  `sd_staging/`, `tama_sprites/`, `rpg_assets/`, `names.txt`, the SD `.txt` tables,
  `*.bin` and `*.sav`, so local names and converted art can't be committed by
  accident.
  - `to_local` must be a later stage than `from_local`. Lines that break the
    format are skipped, and the serial log shows how many and the first line
    number.
  - `self.tama.get_status` shows `custom_rules` (rules loaded) and
    `custom_rule_next` (the form a matching rule would give now).
- **Species ids** (`egg<E>_<NN>`, used by `get_status.species_id` and the
  `/sdcard/tama_sprites/` folders):

  | Slot `NN` | Stage | `egg1` Neon Bio-Egg | `egg2` Chrome Core-Egg | `egg3` Plasma Ember-Egg | `egg4` Tide Circuit-Egg | `egg5` Glitch Void-Egg | `egg6` Solar Prism-Egg | `egg7` Omega Holo-Egg |
  |---|---|---|---|---|---|---|---|---|
  | `00` | Egg | Neon Bio-Egg | Chrome Core-Egg | Plasma Ember-Egg | Tide Circuit-Egg | Glitch Void-Egg | Solar Prism-Egg | Omega Holo-Egg |
  | `01` | I | Bit-Slime | Micro-Bot | Ember-Mote | Drip-Drop | Null-Blip | Sun-Speck | Holo-Bit |
  | `13` | II | Glow-Larva | Bolt-Bug | Ember-Kit | Ripple-Kit | Bit-Wisp | Glim-Kit | Glitch-Kit |
  | `02` | III | Volt-Kit | Drone-Pup | Flare-Pup | Bubble-Bot | Hex-Imp | Halo-Bot | Pixel-Fox |
  | `03` | III | Byte-Pug | Servo-Cub | Cinder-Bot | Reef-Pup | Static-Bat | Lumi-Pup | Synth-Bot |
  | `04` | III | Static-Grub | Rust-Cube | Soot-Grub | Kelp-Worm | Bug-Crawler | Prism-Moth | Cassette-CRT |
  | `05` | IV | Kitsune-Prime | Valkyrie-X | Blaze-Lynx | Surf-Lynx | Shade-Cat | Sun-Lion | Arcade-Knight |
  | `06` | IV | Neko-Runner | Chrono-Owl | Magma-Ape | Coral-Knight | Wraith-Knight | Angel-Knight | Vapor-Cat |
  | `07` | IV | Oni-Striker | Rex-Blaster | Pyro-Tengu | Hydro-Owl | Virus-Viper | Dawn-Hawk | Holo-Tengu |
  | `08` | IV | Raijin-Wolf | Aegis-Knight | Furnace-Can | Eel-Byte | Trojan-Cube | Mirror-Cube | Laser-Viper |
  | `09` | IV | Cyber-Tengu | Neon-Mantis | Ash-Viper | Abyss-Orb | Grim-Owl | Star-Orb | Disco-Orb |
  | `10` | IV | Plasma-Lynx | Orbit-Sphinx | Kiln-Knight | Tank-Crab | Daemon-Ape | Gilded-Ape | Synth-Ape |
  | `11` | IV | Viper-Byte | Giga-Gorilla | Spark-Mantis | Mist-Mantis | Phase-Orb | Beam-Serpent | Neon-Locust |
  | `12` | IV | Sludge-Byte | Scrap-Can | Smog-Slime | Bilge-Slime | Glitch-Ooze | Wax-Blob | Lag-Slime |
  | `14` | V | Kitsune-Nova | Valkyrie-Zero | Inferno-Wolf | Tsunami-Wolf | Nightmare-Lynx | Radiant-Lion | Chroma-Wolf |
  | `15` | V | Oni-Warlord | Titan-Gorilla | Phoenix-Drive | Kraken-Core | Rootkit-Lord | Seraph-Guard | Mega-Arcade |
  | `16` | V | Hydra-Byte | Owl-Oracle | Volcano-Golem | Leviathan-Mk2 | Worm-Hydra | Aurora-Moth | Hologram-Hydra |
  | `17` | VI | Raijin-Emperor | Aegis-Paladin | Solar-Dragoon | Trident-Paladin | Blackout-Dragon | Corona-Sphinx | Synthwave-Titan |
  | `18` | VI | Neon-Leviathan | Orbit-Colossus | Pyre-Sovereign | Deep-Sea-Titan | Abyss-Emperor | Zenith-Archon | Vector-Dragon |
  | `19` | Super | Omni-Kitsune | Mecha-Seraph | Nova-Phoenix | Ocean-Seraph | Zero-Day | Prism-Sovereign | Omega-Glitch |

- **Look:** every character is a chibi: a big round head (about 60 % of the
  figure), small body with stubby paws and feet, glossy 2 × 3 eyes with a white
  catchlight (LED / visor eyes for the machines), pink cheeks, 2-tone cell
  shading and a 1 px `#0D0A1A` outline, with neon accents. Eggs are patterned
  and show glowing cracks while they wobble. Teens: fox kit (Volt-Kit), pug with
  a headset (Byte-Pug), pixel caterpillar (Static-Grub), floppy-eared robo-pup
  (Drone-Pup), bear-bot (Servo-Cub) and a retro CRT buddy (Rust-Cube).
- **Tap to pet:** tap the pet in the habitat. It always hops and a heart floats
  up, with a chirp.
- **Sounds:** pet taps, icon / row / light buttons (pop), a new `!` alert
  (exclamation), battle and training hits (buzz) and results (win: success,
  loss: buzz). They play whenever the speaker is free: idle, and also while the
  deck is still starting up or pairing Wi-Fi, but not during a voice chat,
  activation, music or an SD clip, or with DND on. Taps and hits are at most
  one every 150 ms. Happiness goes up by 1 at most once every 18 s; taps in between are
  just affection.
- **Care rules:** the world advances in one-minute ticks. Hunger drops every
  60 min (babies 30), happiness every 75 min (babies 45, twice as fast when
  sick), and a poop appears every 3 h (babies 1 h, max 4). Hunger or happiness at 0
  for 15 min is a care mistake (then one per hour). 3+ poops for 30 min makes the
  pet sick. The `!` alert shows at hunger ≤ 1, happiness ≤ 1, poop ≥ 2 or sick.
- **Always running:** the pet's clock ticks from a background task whether the
  screen is on, locked (PWR) or timed out: every second while the screen is on,
  once a minute while it is locked (the simulation works in whole minutes, so
  nothing is lost). Only the habitat drawing pauses while you can't see it.
- **Offline aging:** the save keeps the last simulated RTC (PCF85063) minute,
  and is written at once on a 2 s PWR power-off and before any reboot. On boot
  the missed minutes are replayed in order (up to 7 days), each at its real
  local time, so the pet ages, evolves, gets hungry and goes to bed exactly as
  if the deck had stayed on. With ANYA DAY CARE on, she cares for it (and turns
  the lights off at bedtime) the whole time, so it grows up with no care
  mistakes. The habitat then shows "Back after 9h12m (slept 7h)" and
  `self.tama.get_status` reports an `offline_catch_up` summary. Before the
  clock is set it ticks from uptime (and has no bedtimes).
- **Sleep cycle:** bedtimes follow the RTC:

  | Stage | Asleep |
  |-------|--------|
  | I-II | 20:00–07:00; Stage I also naps 30 min after 1 h awake (it evolves when it wakes from it) |
  | III | 21:00–07:30 |
  | IV-Super | 22:00–08:00 (night owls Neko-Runner, Viper-Byte and Chrono-Owl: 23:30–09:00) |

  At bedtime the pet stops roaming, climbs into bed with Zzz floating up, and
  the `!` alert blinks until you tap **LIGHTS OFF** (WC, CARE or the `!`
  screen, or the light button in the habitat's top-right corner). Lights off dims the room to a night palette and pauses hunger,
  happiness, poop and neglect until morning, when it wakes and the lights come
  back on. Leaving the lights on keeps the needs dropping and, after 30 min,
  costs 1 care mistake (once a night). A sleeping pet can't eat, play, explore
  or mate (cleaning still works), and taps only get a "Shh...". Evolutions due
  at night happen when it wakes up.
- **WAKE:** while the pet sleeps the habitat's light button turns into an
  amber sun (and STAT, WC and CARE show **WAKE UP**). Waking it counts one sleep
  disturbance (the `disturb` column of `evo_rules.txt`, and the built-in care
  score). At night the lights come on and it stays up 30 min, then falls asleep
  again; a Stage I nap that is cut short still counts as its nap. Voice:
  `self.tama.care` with `action` `wake`.
- **Light button** (habitat, top right, 34 × 30 with a 48 × 44 touch area):
  bulb = lights on (tap: off), moon = lights off (tap: on), amber sun = asleep
  (tap: WAKE). Hidden for an egg and during battles.
- **Icon bar:** the 9 screens are pixel icons (bar chart STAT, fork + knife
  FEED, drop WC, warning `!`, map pin EXPL, gift ITEM, heart LOVE, house CARE,
  crossed blades VS). The open screen is a filled cyan tile.
- **Screens:**
  - **STAT:** species and stage, GEN, age, hunger / happiness segments, poop,
    care mistakes, credits, stage steps, favourite meal + snack, PLAY (+1
    happiness and a small tip).
  - **FEED:** 10 meals (hunger): Cyber-Ration (free), Synth-Noodles, Byte-Burger,
    Nano-Bento, Tempura-Chips, Katsu-Don (chicken), Plasma-Curry, Data-Dumplings,
    Grid-Wrap, Wagyu-Skewer. 10 snacks (happiness): Neon-Boba, Plasma-Donut,
    Volt-Candy, Matcha-Agar, Holo-Mochi, Byte-Pudding, Cyber-Taiyaki, Pixel-Ice,
    Spark-Cookie, Yuzu-Fizz. No pork, gelatin or alcohol. FEED is an icon
    grid with three tabs, FOOD (rice bowl) / SNACK (cupcake) / SUPP (bottle),
    the same as the SHOP's. It lists only what you can eat now: the free
    Cyber-Ration (`FREE`) and everything you bought (`x2`, ...); empty tabs
    point to the SHOP. Tap a tile to select it (white border), then press the
    button under the grid, which names the item: EAT / USE. The eaten item
    appears next to the pet; a full or sick pet shakes its head.
  - **Favourites:** each of the 133 characters has a favourite meal and snack
    (marked `<3` in yellow). Eating one gives +1 extra happiness, a bigger
    celebration jump and a burst of hearts.
  - **WC:** CLEAN POOP (free), DEEP CLEAN (20 credits, also cures sickness)
    and LIGHTS ON / OFF. Cleaning plays a flush: water floods the floor, a
    foamy wave washes the piles off-screen, then sparkles.
  - **!:** what's wrong, with a one-tap fix for each.
  - **EXPLORE (map pin, Stage II+):** an outing. Pick one of 5 place icons
    (Neon Alley, Akiba Grid, Chrome Docks, Sky-Spire, Undercity Sewer), then GO
    (-1 hunger heart; no DP, weight or battle record). The pet comes back after
    20 minutes **or** 300 steps walked, whichever comes first: the card shows
    `MM:SS left` and `n / 300 steps` with two bars, and a small map pin under the
    light button on the habitat (blinking green when it's back). CANCEL brings
    it home early (hunger refunded, no find). CLAIM shows the find: a heart from
    one of the place's NPCs, 5-40 CR (`explore` coins, 80 CR a day), a meal /
    snack / supplement for FEED, a furniture piece you don't own yet for HOME > FURN,
    or a wild foe that followed it home (fight it from SPAR's `WILD` slot, with
    the normal battle costs). Sick, starving or sleeping pets can't leave; a
    trip survives a reboot.
  - **SHOP (ITEM icon):** five pixel-icon tabs, BG (framed picture) / FOOD
    (rice bowl) / SNACK (cupcake) / SUPP (bottle) / FURN (armchair); your wallet
    is in the title. Only things for sale are shown: tiles with their own art
    (room thumbnails, furniture, food icons) and a price; a
    magenta dot marks SEASON. Tap a tile to select it, then press BUY under the
    grid (a tile tap never buys). At most 5 items per tab, a new pick every day
    (seeded by the date, or the pet's age without a clock). During a festival
    its room and furniture piece are featured with a SEASON badge (Christmas
    Dec 15-31: the Mini Fireplace). Rooms and furniture you own never show up
    here: buying one frees
    its slot for another, and a tab where you own everything says so. Food,
    snacks and supplements (Vitamin Drop, Stamina Tea +2 DP, Electrolyte Drink,
    Strength Tonic, Protein Bite, Herbal Balm cures) can always be restocked.
  - **Festivals:** Christmas (Dec 15-31), New Year (Jan 1-7), Lunar New Year,
    Hari Raya, Halloween (Oct 20-31) and Deepavali get their own animated room
    with AUTO (snow, fireworks, lanterns, pelita lamps, bats, diyas). Without a
    valid clock the normal room shows. Buying or picking a room by hand turns
    AUTO off: during a festival the BG shelf then says so, and the AUTO tile in
    HOME > BG carries the SEASON dot. With the lights off at night the
    festival lights still glow. `self.tama.get_status` reports `date`
    (`unknown` without a clock), `time_synced`, `active_season`, `room` and
    `room_mode`, and the serial log prints a `Clock: date ...` line at boot and
    on every date change.
  - **LOVE:** hearts (0-5) for the 10 explore NPCs plus 2 hidden visitors:
    Glitch-Phantom (lift or shake the deck between 22:00 and 04:00, once a night)
    and Solar-Kitsune (3,000+ steps in a day). Each row shows the full name and
    five heart pips (hidden visitors in yellow; unmet ones as `???` with a
    short hint). Tap a friend to select them: the bar at the bottom says
    `MATE <name>`. At 5/5 a Stage IV+ pet can **MATE** (not while asleep, sick
    or injured, out exploring or with an unclaimed EXPLORE find): the egg
    picker opens right away, the next generation (GEN + 1) inherits the
    partner's accent colour, and the furniture stays in the room.
  - **VS:** four entries: TRAIN, SPAR, ADVENTURE and COLOSSEUM (below), plus
    the battle record and the Field Guide. All four open at Stage II (Baby II);
    an Egg / Stage I pet sees `AT STAGE II` on each row and a tap says so.
  - **HOME (house icon):** three tabs. BG (picture): AUTO (the festival room
    in season, else your room; a SEASON dot on festival days) plus every room
    you own; SET puts one up. FURN (armchair): NONE plus every furniture piece
    you own; PLACE / REMOVE (one piece at a time). A yellow border marks what
    is in use.
    ANYA CARE (house): ANYA DAY CARE on / off. Anya feeds, plays, cleans and
    cures for free on every tick, offline too, and turns the lights off at
    bedtime, so no care mistakes happen. LIGHTS ON / OFF is here too.
- **Training and battles (VS screen):**
  - **TRAIN** (Stage II / Baby II and later, as often as you like while the
    pet is awake and healthy; no cooldown, hungry pets may train; weight never
    blocks it). Stage I (Baby I, the first hatched form) can't train yet: its
    TRAIN row reads `AT STAGE II` and a tap says how long until Stage II. The habitat shows a
    gauge sweeping SINGLE → DOUBLE → CRITICAL; tap the habitat 3 times (DOUBLE
    or CRITICAL hits the dummy). TRAIN costs no DP, never injures and never
    counts as a battle. Every
    session counts as a training (it steers evolution) and burns 2 g of weight
    (never below the stage's minimum: 5 / 10 / 15 / 20 / 30 / 40 / 50 g from
    Stage I to Super); 2+ hits in the lit zones also fill an effort heart and
    a strength heart (max 4 each). Meals add 1 g, snacks 2 g. STAT shows
    effort, strength and weight. From Stage III a training
    may meet a **wild foe** (15 % + 1 % per 200 steps walked today, up to
    50 %): the SPAR row then reads `WILD <name>!` and fights it.
  - **Shot meter:** before every attack (TRAIN, SPAR, ADVENTURE, COLOSSEUM)
    a 1-100 meter sweeps across the top of the habitat with its value and a
    time bar. Tap the habitat to lock it. In a 2v2 tag round lock METER 1
    (your pet, green `1`) then METER 2 (the CPU ally, cyan `2`). No tap in
    4 s locks it at 40 (a SINGLE), so a fight never waits forever. The bar
    has three coloured bands, each exactly its outcome: green SINGLE (1-49,
    one pip: 1 projectile, 1 HP), cyan DOUBLE (50-84, two pips: 2 staggered
    projectiles, one roll for 2 HP), hot-pink CRITICAL (85-100, four pips: one big
    projectile flickering white / hot pink for 4 HP, the only best attack),
    with a divider at each cutoff. Stage I-II pets still blow the bubble. Like
    the classic v-pets, the pet and the first foe show their `angry` pose once,
    in the intro when they first meet that opponent; then they idle (also
    while the meter sweeps and on prompts), switch to `attack` while their own
    shot flies, `hurt` when hit or beaten and `happy` when they win.
  - **Battle (1v1):** pet on the left, foe on the right, 10 HP pips over each,
    at most 6 rounds. The gauge stop is the shot meter (1-100): SINGLE (1-49)
    fires one shot for 1 HP, DOUBLE (50-84) two shots on one roll for 2 HP
    (both land or both miss, never 1 HP), CRITICAL (85-100) one shot for 4 HP; foes and the 2v2 ally use
    the same table. The pet shoots first, then
    the foe if it still stands; 0 HP ends it at once. After round 6 more HP
    wins, then higher power, then a coin flip.
  - **Power decides who hits, never how hard:** effective power = base power
    (4-238) + 4 per strength heart (up to +16), but only the base power at
    weight 99 or with 0 hunger hearts. The attacker with the attribute
    advantage (Vaccine > Virus > Data > Vaccine; Free is neutral) adds +32 for
    that shot. A shot hits with power / (power + foe's power), kept within
    15-85 %. STAT shows the attribute, effective power and DP.
  - **DP and battle costs:** every battle (SPAR, a wild fight, a cup round, an
    adventure wave) costs 1 DP of 10, burns 4 g (never below the stage's
    minimum) and injures the pet 15 % of the time, win or lose (it shows as
    sick; DEEP CLEAN on WC cures it, and an injury ends a cup or adventure
    run). DP refills when the pet falls asleep or naps; each snack adds 1. At
    0 DP or injured, battles are refused with what to do. A win gives XP,
    credits (Bits), +1 happiness and a Field Guide entry; every battle costs
    1 hunger. FORFEIT counts as a loss.
  - **SPAR:** a random foe of about the pet's stage, any time (Stage II+).
  - **COLOSSEUM:** each cup row shows `1v1` / `2v2`, the stage it needs and
    `[T]` once its trophy is won (Mega Masters, trophy 4, is pink until won:
    it unlocks Super Ultimate). A cup in progress shows CONTINUE (round
    progress) and LEAVE. Rookie Cup (Stage II+, 3 rounds), Champion Cup (IV+, 3),
    Ultimate Cup (V+, 4), Mega Masters (VI+, 4). Rounds get harder; a loss
    ends the run. Winning gives a trophy, credits (150 / 300 / 500 / 1000)
    and, the first time, Neon Headphones / the Arcade room / a Gold Crown /
    the Dead-Grid room + Gold Halo. Trophies are kept as ids (Mega Masters =
    4, needed for Super Ultimate). Two 2v2 **tag cups** (Tag Cup IV+, 3
    rounds; Tag Masters VI+, 4): the pet and a stage-matched CPU ally (left)
    face two foes (right); each team has one 30 HP pool bar, and a match
    counts as one battle. Between rounds a FIGHT / EXIT prompt waits (tap the
    habitat or FIGHT); winning the last round shows a trophy banner.
  - **ADVENTURE:** Areas 1-7 with `[OPEN]` / `[LOCK]` / `[CLEAR]` badges,
    3 waves each (the third a boss), harder area by area. Area n opens once
    Area n - 1 is cleared; clearing Area 7 shows `ALL 7 AREAS CLEARED`
    (`area_7_cleared`). Between waves a prompt shows the wave pips (the boss
    in red), the next foe, DP and the costs: FIGHT (or tap the habitat) or
    EXIT. Leaving the VS screen or the pet falling asleep keeps the run:
    CONTINUE picks it up. An area clear shows a flag banner.
  - **Optional battle tables** in `/sdcard/tama_sprites/` (read once at boot
    with `evo_rules.txt`; CSV, `#` comments and blank lines ignored, bad lines
    skipped and logged with the first bad line number):
    - `battle_stats.txt`: `egg,local,attr,base_power` (`attr` = `vaccine` /
      `data` / `virus` / `free`, `base_power` 4-238). Without it every form
      is Free with a power by stage (4 / 8 / 16 / 40 / 80 / 130 / 180 / 238
      from Egg to Super).
    - `adventure.txt`: `area,wave,egg,local,is_boss,ai_meter` (area 1-7, wave
      1-3, `is_boss` 0 / 1, `ai_meter` 1-100 = the foe's average shot meter).
      An area not in the file uses the built-in waves.
    - `colosseum.txt`: `cup,mode,round,egg1,local1,egg2,local2,ai_meter1,
      ai_meter2,trophy_id` (cups 1-6, `mode` = `1v1` / `2v2`, rounds 1-4,
      trophy 1-16; 1v1 rows have `egg2`, `local2` and `ai_meter2` = 0). A cup
      not in the file uses the built-in bracket (trophy id = cup number).
- **Credits (¥):** 100 to start. A floating `+¥N` appears under the wallet
  whenever you earn (held until a fight leaves the screen). Daily caps reset
  with the date (the pet's age in days without a clock).

  | Source | Pays | Daily cap |
  |---|---|---|
  | Steps | 1 per 50 steps, plus 10 per 500 steps walked today | bonus 100 |
  | TRAIN | 2 hits 10, 3 hits 15 (still no DP, no injury, no record) | 150 |
  | SPAR / wild | 5 + 5 × foe stage for a win + 15 bonus; a loss 1 + 3 | DP-limited |
  | ADVENTURE | base + 8 + 2 × area per wave; boss wave 50 × area + 20 + 10 × area; first clear of an area 60 × area once (Area 7 + 500 more) | DP-limited |
  | COLOSSEUM | base + 10 + 10 × cup per round; champion purse (150 / 300 / 500 / 1000, Tag 400 / Tag Masters 1200) + Mega Masters 400 / Tag 150 / Tag Masters 300 | DP-limited |
  | WC | 3 per pile flushed, DEEP CLEAN cure 15 | 40 |
  | Evolving | 20 × the new stage number (I 20 ... Super 140), once per stage | - |
  | EXPLORE | 5-40 per coin find on a claimed trip (a capped find becomes an item) | 80 |
  | Play | tips as before | - |

  `self.tama.get_status` has an `earnings` object: today per source, the
  caps, today's total and the lifetime total.
- **Body language:** a refused action (asleep, too full, no money...) makes
  the pet shake its head left-right 4 times (1.6 s; SD `refuse` pose if the
  frame set has one, else its idle frame flipped).
  Every other walk ends at a habitat wall (alternating left / right); there
  it faces the wall and does its attack pose twice (SD `attack` frame, else a
  4 px lunge), once per arrival, then walks back. Both are
  silent and cosmetic, only while awake and healthy, and stop for fights,
  sleep, eating and the WC flush.
- **Saving:** NVS namespace `tama`, blob `pet` (versioned; v2 grew the menu, v3
  added the sleep cycle, v4 the Stage I-VI fields, training, battle record,
  cups, trophies and Field Guide, v5 DP, adventure areas and trophy ids,
  v6 the grouped shop, v7 the coin counters (an old save keeps everything
  and starts with today's counters at 0), v8 the EXPLORE trip and its coin
  counter (a v7 save loads with every field kept and no trip running; PR #42
  keeps v8 and turns owned / worn wearables and accessories into furniture);
  v1-v4 saves, in NVS or the microSD mirror, are migrated with everything
  kept: a v4 pet keeps its stage and record, gets full DP, and cups it already
  won count as trophy ids). Actions and events are saved within a
  second; time-only changes every 5 min (lost minutes are replayed from the
  saved time anyway), and at once on PWR power-off or a reboot.
- **Art on the microSD card (optional):** the firmware draws every sprite,
  room and furniture piece procedurally. `python3 tools/tama_assets.py --out <card>`
  writes richer versions to `/sdcard/tama/` (`pet/pet_<egg>_<nn>.bin` 64 × 32
  two-frame sheets, `bg/bg_01..10.bin`
  400 × 116), loaded into PSRAM when needed. `--from-png art.png --to file.bin`
  converts your own art (alpha = transparent). Food icons:
  `food/meal_01..10.bin` and `food/snack_01..10.bin`, 20 × 20. The generated
  pets and food icons are pixel-identical to the built-in art (a unit test
  checks this); edit the .bin files to customise them. The format is "TMA1", u16 width,
  u16 height, then RGB565 little-endian, with 0xF81F as the transparent colour.
- **Pose frame sets (optional):** `/sdcard/tama_sprites/<species_id>/<pose>.bin`,
  32 × 32 each, poses `idle_0 idle_1 eat_0 eat_1 sleep_0 sleep_1 refuse happy
  angry hurt_0 hurt_1 attack` plus optional `sad`, `cutin`, `sick_0`,
  `sick_1`, `angry_0` and `angry_1`. Once per new opponent, in the fight's
  intro, the pet shows `angry.bin`, else `angry_0` / `angry_1`, else its idle
  frame, else `attack`; the first foe does the same with its own set. A sick or injured pet shows `hurt_0` / `hurt_1` (alternating), else
  `sick_0` / `sick_1`, else its idle frame with a green tint and a shiver; the
  skull floats beside it. Only a species with no frames at all uses the
  built-in sick art. The pet's and
  the current foe's sets are loaded into PSRAM by a background task when
  needed (never on the UI thread); a missing pose uses the idle frame, and a
  missing set the built-in art. They are used for eating, happy hops,
  refusals, sadness, sleeping (instead of closing the eyes), attacks and hits.
  Make them from your own pixel-art sheets with
  `python3 tools/convert_tama_sprites.py sheet.png --map rows.txt --out <card>`:
  it finds a magenta (`#FF00FF`) cell grid by itself (`--show-grid` prints
  it), keys out the background, crops each row to a common box, scales it to
  32 × 32 and writes one folder per mapped row (`ROW SPECIES_ID` lines, e.g.
  `0 egg3_01`). Sheets are taken as facing left (the usual vpet style) and the
  frames are turned to face right; pass `--face right` for a sheet that already
  faces right. Each folder gets a `facing.txt` (`right`). The firmware mirrors
  every frame set so the pet faces its food when eating and faces the foe (and
  its own shots) in battles: a folder without `facing.txt` (converted before it
  existed) is taken as facing left, unless `/sdcard/tama_sprites/facing.txt`
  says otherwise. Only convert art you have the rights to use.
- **Loading without the flash (PR #46):** the deck lists the card's sprite folders once at
  boot and loads the current pet's frames (and the RPG hero + weapon) first, within about
  1.5 s; until a frame set is in memory the pet is held / left out instead of showing the
  built-in art for a moment. The built-in art only appears for what the card doesn't have.
  The converter also writes `pack.bin` (all poses + `shot.bin` in one file, faster to load;
  `--no-pack` to skip, `--repack <card>/tama_sprites` to add it to existing folders).
- **Battle projectiles (optional):** `/sdcard/tama_sprites/fx/shot_00.bin` ..
  `shot_43.bin` (16 × 16 TMA1, loaded into PSRAM with the other SD art).
  Stage I-II pets always blow `shot_00` (the bubble); Stage III and later use
  `shot_<(egg × 5 + slot) mod 43 + 1>`, where egg is 0-6 and slot is the `NN` of
  the species id. A species folder can hold its own
  `/sdcard/tama_sprites/egg<E>_<NN>/shot.bin`, which wins. The shot flies in an
  arc from the attacker's attack pose to the defender, drawn 2×. Shot icons are
  taken to point left (like most icon sheets) and are mirrored whenever they fly right,
  so every shot points at its target: the player's toward the foe, the foe's back
  (PR #46; before, both flew backwards). Dark pixels take the attacker's accent colour, so monochrome
  icons show up on the dark arenas. A CRITICAL is drawn 3× and flickers white /
  hot pink. A missing file uses the built-in glowing orb. Make the set from your
  own icon sheet with
  `python3 tools/convert_tama_fx.py attacks.png --out <card> [--preview fx.png]`:
  it finds the light tiles (e.g. 11 × 4 on light gray with white gaps), keys out
  the tile colour and white, detects the icons' own pixel grid (an 8 × 8 icon
  becomes exact 2 × 2 blocks) and writes `shot_00..` row by row.
  `--single N --to <card>/tama_sprites/egg3_14/shot.bin` writes one species'
  shot; `--show-grid` prints what it found.
- **Voice / MCP:**
  - `self.tama.get_status`: species, stage, generation, hunger, happiness, poop,
    sickness, credits, care mistakes, alert and reasons, day care, `furniture` / `furniture_id` (also as `accessory`), room,
    favourite meal and snack, `sleep` (`awake` / `sleeping` / `napping`),
    `lights_on`, `bedtime` (e.g. `22:00-08:00`) and, after a long time off,
    `offline_catch_up` (minutes, slept minutes, decay-paused minutes, care
    mistakes added, day-care actions, evolution). Also included in
    `self.cyberdeck.get_status` as `tama`.
    It also has `species_id`, `stage_number`, `attribute` / `attr`,
    `base_power`, `effective_power`, `dp` / `max_dp`, `battle_stats` (rows
    loaded from `battle_stats.txt`), `areas_cleared` (0-7) and
    `areas_cleared_bits`, `area_7_cleared`, `cm`, `trainings`,
    `effort`, `battles` / `wins` / `win_ratio`, `xp`, `encounters`,
    `trophies` (per cup), `trophy_ids`, `field_guide` (seen / beaten / total), a waiting
    `wild_foe_waiting`, `evolution` (minutes, care mistakes, overfeeds, sleep
    disturbances and steps in this stage, minutes to the next stage and what it
    is `waiting_for`), `inventory` (meals, snacks, furniture and rooms
    owned) and `relationships` (hearts with everyone met, `can_mate`).
  - `self.tama.care` (`action`, optional `item`): `feed_food`, `feed_snack`
    (`item` names a meal or snack, e.g. `Synth-Noodles`, `Neon-Boba`; else a
    stocked favourite first), `pet`, `clean_poop`, `clean_room`, `play`,
    `daycare_on`, `daycare_off`, `explore` (starts a trip: `item` = one of the
    5 places, else random; while away it reports progress, once back it claims;
    `item` = `status` / `claim` / `cancel`), `explore_cancel`, `mate` (`item` = partner, else the first with 5/5 hearts),
    `lights_off`, `lights_on`.
  - `self.tama.select_egg` (`egg` = `egg_1`..`egg_7` or a name word such as
    `neon_bio`, `chrome_core`, `plasma`, `tide`, `glitch`, `solar`, `omega`; `restart`):
    picks the egg for a new game or after mating. `restart = true` replaces a
    living pet with a new generation-1 egg (credits, items and hearts reset).
  - `self.tama.shop_equip` (`action` = `list` / `buy` / `equip` / `unequip`,
    `category` = `food` / `snack` / `furn` (old `wear` / `acc` still work) /
    `room` or empty, `item` = a name such as "retro tv" or a 1-based number). Equipping something not owned
    buys it first when affordable. Names are matched loosely by `tama_voice.*`
    (host-tested).
  - `self.tama.train` (`fight`, default true): one training session (counts
    as 2 of 3 hits); a wild foe it meets is fought at once with automatic
    gauge stops.
  - `self.tama.battle_wild`: fight the waiting wild foe, or a new one.
  - `self.tama.colosseum` (`cup` = `rookie` / `champion` / `ultimate` /
    `mega_masters` / `tag` / `tag_masters`): runs the whole cup automatically;
    a loss or an injury ends it. Voice battles use the neutral shot meter (50).
  - `self.tama.adventure` (`area` 1-7): runs the area's waves automatically.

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
- **Layout:** 96 × 96 cover, title, artist, album,
  seek bar (`mm:ss / mm:ss`, drag to seek), **PREV / PLAY / NEXT**,
  **RPT** (`OFF` → `ALL` → `ONE`, saved in NVS), the visualizer mode button
  (`DRIVE` / `MATRIX` / `CITY`; also tap the visualizer), and two source icon
  buttons: **RADIO** (radio icon: the station list) and **SD CARD** (card icon:
  leaves radio / podcasts / online music: stops the stream, clears the
  online queue and reloads the microSD playlist, stopped). The active source is a
  filled tile: RADIO while a stream plays or the station list is open, SD CARD
  otherwise. **RESCAN** is on the "NO SD" panel.
- **Metadata:**
  - ID3v2.2–2.4 (`TIT2`, `TPE1`, `TALB`, `APIC`) and ID3v1 are read.
  - When the artist tag is missing, a title tag of the form "Artist - Title" is
    split; otherwise the file name is parsed (`Artist - Title.mp3`).
  - File names may use ` - `, en/em dashes or underscores, and may start with a
    track number (`01 - `, `01. `).
- **Cover art:** the embedded JPEG `APIC` picture, else `cover.jpg` /
  `folder.jpg` in the track's folder, decoded in PSRAM and centre-cropped. PNG
  or progressive JPEG covers show the cassette icon instead.
- **Visualizers:** `DRIVE` (synthwave road, sports car, tail-light trails,
  horizon EQ), `MATRIX` (hex / katakana rain) and `CITY` (parallax skyline,
  neon signs, flying traffic, rooftop EQ towers). All follow the music's level
  and 8 spectrum bands, measured on the samples being played, and redraw at up
  to 15 FPS, only while the tab is visible and the screen is on.


## Online audio (radio, podcasts, music API)

Streams play through the same decoder / writer pipeline as the SD files (24 kHz
ES8311, 150 Hz high-pass, limiter, voice-chat holds). Network work runs on
core 0: a fetch task (`net_audio`, priority 4) fills a 128 KB PSRAM byte ring,
and a lookup worker (`online_audio`, priority 2) does searches. Decoding stays
on core 1. Formats: MP3 and AAC / AAC+ (ADTS) over HTTP or HTTPS, chunked or not,
`.m3u` / `.pls` playlists and redirects. HLS (`.m3u8`), MP4 / M4A, Ogg and FLAC
are not supported. Wi-Fi must be on.

- **Radio** (`self.audio.play_radio`, or **RADIO** on the MP3 tab): 21 built-in
  stations, all at or below 128 kbit/s (Cyberpunk / synthwave: Darksynth Radio,
  SomaFM Vaporwaves, DEF CON Radio, Space Station Soma, Synphaera, Groove Salad;
  Calm / sad / soothing: Mandopop Love Songs, Cantopop Love Songs, SomaFM Lush,
  SomaFM Folk Forward; Malaysia: BFM 89.9; Japan: J-Pop Powerplay, Shonan Beach
  FM, Vocaloid Radio; Singapore: UFM 100.3; UK: Capital FM, Heart
  UK, Absolute; USA: KEXP, WNYC, Radio Paradise). Stations without a fixed URL,
  and anything else ("radio from Brazil", "jazz"), are looked up on the public
  [Radio Browser](https://www.radio-browser.info/) API by name, country or tag
  (MP3 / AAC only; streams up to 128 kbit/s first, then unknown bitrates, then
  higher; most votes within each). Decoding starts once 24 KB is buffered, and
  Wi-Fi power save stays off while a stream plays (back on pause or stop). The time shows `LIVE`; the ICY
  `StreamTitle` replaces the title. NEXT / PREV switch stations. After a voice
  chat or a pause, live radio skips the stale buffer.
- **Podcasts** (`self.audio.play_podcast`): iTunes podcast search, then the
  show's RSS feed (newest MP3 `<enclosure>` first). NEXT plays the next older
  episode.
- **Online music** (`self.audio.play_music`): needs a music API **you** run or
  trust; none is built in. Set it with `self.audio.set_music_api` (url, type,
  source) or a `/sdcard/music_api.txt` file (line 1 URL, line 2 type, line 3
  source; read at boot). Types:
  - `netease`: [NeteaseCloudMusicApi](https://github.com/Binaryify/NeteaseCloudMusicApi)
    (`/cloudsearch`, then `/song/url/v1`)
  - `meting`: Meting API (`server=…&type=search`); `source` netease, qq (tencent),
    kugou, kuwo or baidu
  - `gd`: GD Studio style `api.php` (`types=search`, then `types=url`)
  - `xiaozhi`: a XiaoZhi music proxy (`/stream_pcm?song=&artist=`)
  - `auto` guesses from the URL. The first three search results are tried; NEXT
    plays the next one. Saved in NVS (`music_api`, `music_api_t`, `music_src`).
  - **Without a music API** (PR #58) it plays the microSD library instead: a track
    matching the query, else resume / the first track, and replies `source: microsd`.
    A plain "play music / 播放音乐" goes to `self.music.play` (the SD player); the
    online tool is only for an explicit "stream it online".
- **No DJ mode** (PR #58): Radio DJ Host Mode (`self.audio.start_dj_session`,
  `[DJ_*]` cues) was removed. If your xiaozhi.me role prompt still has the
  `[DJ_START]` / `[DJ_NEXT]` / `[DJ_RADIO]` line, delete it.
- `self.cyberdeck.get_status` `mp3` reports `source`, `live`, `buffering`,
  `error` and the configured `music_api`.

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

## RPG (v2 engine, PR B)

A side-view platformer RPG on the `[ RPG ]` tab (640 × 150). All names are original; every
consumable is halal. PR B replaced the Phase 4 lane RPG (Metro zones, jobs 1-3, life skills,
weather, chests, Safehouse) with the v2 engine; PR C drew the full-width view and touch controls,
and PR D redoes the drawer (equipment UI). Asset contract: [`docs/RPG_V2_ASSET_SPEC.md`](../../../../docs/RPG_V2_ASSET_SPEC.md).

**Progression (PR D).** Level, class and quests:

- **Advancing** needs the level, the right place, the class's quest done and its stats (stats as
  the STATS tab shows them, tier bonus included). The MENU > CLASS tab lists each line with a tick;
  tap the stats line to jump to STATS.

  | Next tier | Level | Where | Quest giver | Primary | Secondary |
  |-----------|-------|-------|-------------|---------|-----------|
  | 1 (pick a class) | 10 | Neon hub only | Class Trainer, hub | 20 | — |
  | 2 | 30 | any safe zone | Gatekeeper, camp 3 | 50 | 20 |
  | 3 | 60 | any safe zone | Gatekeeper, camp 4 | 100 | 35 |

  Primary: Vanguard STR, Striker DEX, Cipher INT, Ghost LUK. Secondary: Vanguard DEX, Striker STR,
  Cipher LUK, Ghost DEX. You earn 5 AP per level, and each tier needs at most 40 % of the AP you
  have by then. **RESET AP** (STATS) gives every point back: the first time free, then 50 scrap.
- **Skills** (MENU > SKILL): 1 SP per level, a tree per class (6 nodes, Novice 2) with ranks 1-5,
  prerequisites and tier / level locks; SET ON SKILL picks what the SKILL button fires; RESET SKILLS
  is free.
- **Weapons**: every weapon number belongs to one of 48 named kinds (4 classes × 6 tiers × 2), e.g.
  "Neon Maul". Higher tiers need a higher level and job tier; GEAR shows ATK, the stat it scales
  with and its range, or the exact lock in red.
- **Quests**: 48 (12 class trials, 6 guide, 10 story, 14 hunts / bounties, 6 daily camp patrols).
  NPCs show a gold `!` (available), a cyan `?` (ready to turn in) or `...` (in progress). The pill at
  the top middle shows the tracked quest (tap: the quest log with ACTIVE / AVAIL / DONE, ACCEPT,
  TURN IN, TRACK, ABANDON). Up to 4 active quests.
- **UI kit** (optional): `ui/*.bin` sliced from your own `ui_02_panel_kit.jpg`
  (`scripts/slice_rpg_sheets.py --only ui`) skins the drawer window, steel buttons / cards, the GEAR
  grid, banners, the NPC markers, the skill frames, the HP / MP / XP bars, the coin / pouch / star
  icons and every HUD / tab icon (24 pieces; the 4 `pf_*` tiles are for a later update); without it
  everything is drawn the built-in way.
- **Drawer (PR D.1)**: GEAR is a 4 × 3 grid (12 a page, `n/N >` pages) with your `items/w_*.bin`
  sprites and a detail card; SKILL shows 4 skills a page with LEARN, a bind button (SET ON SKILL /
  EQUIPPED: tap again to go back to the class skill / LEARN FIRST / PASSIVE) and RESET SKILLS.
  Drawer taps save 2.5 s after the last tap, or when you close the drawer.

**Screen (PR C).** The whole 640 × 150 view is the map; the hero's feet line is y 112 and the
controls are drawn in the band below and at the sides (every hit box is at least 44 × 44 px, none
overlap, none touch the `< HUB` corner):

| Control | Hit box (x, y, w, h) | Skin | Use |
|---------|----------------------|------|-----|
| D-pad | 0, 52, 124, 98 | four 28 px keys | hold LEFT / RIGHT to walk (slide your thumb to turn), UP climbs / talks / takes a portal, a quick DOWN tap (< 250 ms) drops through a ledge, a held DOWN climbs down |
| SKILL | 226, 100, 46, 50 | 34 px square | the class skill (cooldown wipe, MP cost) |
| HP / MP | 272 / 318, 100, 46, 50 | 34 px square | drink the smallest HP / MP potion (on release; `xN` count) |
| MENU | 364, 100, 46, 50 | 34 px square | the drawer (on release; yellow dot = stat points / advancement) |
| JUMP | 412, 60, 76, 90 | 42 px round | jump, again in the air from tier 1 (glows while the double jump is left) |
| EVADE | 488, 60, 76, 90 | 42 px round | 0.35 s invulnerable, 1.8 s cooldown wipe |
| ATTACK | 564, 60, 76, 90 | 52 px round | swing; hold to keep swinging; hits a mob just behind you too |

Anywhere else on the map = talk / portal. Top left: the map name; top right: level, the shared
wallet and a green care-buff dot; bottom middle: HP / MP / EXP bars. The panel reads one finger at
a time, so each control acts on press-down (JUMP, EVADE, ATTACK, SKILL) or on release (potions,
MENU; slide off to cancel), and a tapped skin stays lit 140 ms. The drawer (GEAR / ZONE / JOB /
STATS) pauses the map while it is open.

**World.** `hub_city` and `camp_1..6` are safe zones: NPCs only (trainer, merchant, blacksmith,
medic, gatekeeper, ...), no mobs, no loot. `map_1_1 .. map_6_3` (23 maps) have mobs and loot
only, one-way ledges, ladders and ropes, and portals to the next map or the camp. A map opens at
its `min_lvl`; from a map you can always go back to its camp or the hub. A knock-out sends you to
the region's camp at full HP, nothing lost.

**Combat.** Fixed 20 ms physics (gravity, coyote time, jump buffer, double jump from tier 1).
EVADE: 0.35 s of invulnerability, 1.8 s cooldown. Mobs patrol, chase, wind up and hit on contact;
a killed mob respawns in its slot after 4-8 s. Drops bounce, then fly to you within 72 px, or after
2 s from anywhere on the map (a full bag leaves them on the ground).

**Classes.** Every character starts as a **Novice**: any Common weapon (numbers 001-030) of any
class plus every consumable. At Lv 10 in `hub_city` (the trainer) pick a class; from then on you
can equip every rarity of that class's weapons only:

| Class | Stat | Tier 1 (Lv 10, hub) | Tier 2 (Lv 30, hub / camp) | Tier 3 (Lv 60, safe zone) |
|-------|------|---------------------|----------------------------|---------------------------|
| Vanguard | STR | Vanguard | Ironclad | Aegis Lord |
| Striker | DEX | Striker | Deadeye | Storm Ranger |
| Cipher | INT | Cipher | Arcanist | Grand Oracle |
| Ghost | LUK | Ghost | Nightblade | Phantom Reaper |

Each level gives 5 AP (STATS tab) and 1 SP. The hero sprite comes from
`rpg_assets/hero/h_novice.bin` (fallbacks `h_van_0`, `h_str_0`, `h_cip_0`, `h_gho_0`) or
`h_<van|str|cip|gho>_<1..3>.bin`; the equipped weapon from `items/w_<cls>_<001..100>.bin`,
anchored to the hand per class and tier and mirrored with the facing (turned to 4 swing angles
once per equip). Missing files = procedural art. Size caps (a bigger file is ignored): hero
strips up to 8 square frames of 48 × 48 (384 × 48), mobs up to 3 frames of 64 × 64, item icons
24 × 24, NPCs 32 × 48. Draw map art with the ground at y 112. While a map streams in the view
stays dark for at most 0.3 s, then the map fades in (or the built-in backdrop shows).

**Loot.** 35 % of kills drop something (45 % with the pet-care buff): a consumable (55 %), scrap
(20 %) or a weapon (25 %). 6 rarities by item number (Common 1-30 ... Mythic 97-100), weighted by
the map's region tier (`rpg_loot_types.h`): Legendary weapons start in region 3, Mythic in region 4
(a Mythic about every 6 h of hunting in region 6). Consumables stack: one item per rarity for HP and
one for MP. GEAR: tap a slot, then EQUIP / USE / GIVE ANYA (a consumable, +15 affection) or
UNEQUIP; SALVAGE turns Common / Uncommon weapons, and Rare weapons of another class once you
have one, into scrap and credits (Epic or better is never salvaged).

**Levels.** The EXP table (`scripts/rpg_balance.py` -> `rpg_balance_tables.h`) plans kills per
level: Lv 10 in ~10 min, Lv 30 in ~3 h, Lv 60 in ~18 h, Lv 120 in ~250 h at about 12 kills a
minute. Mob HP, damage and EXP follow the mob's level: an on-level character needs 2-4 hits, and a
hit takes ~7 % of max HP. Steps never give level EXP.

**Shared progress.** Credits go to the TAMA wallet (daily cap 250 from the RPG). A pet in good
care gives +10 % EXP and +5 % crit; every 100 real steps give +10 Athletics XP (more max HP).

**Saves.** NVS namespace `rpg`, mirrored to `/sdcard/save/rpg.sav` (save **v3**, 320 bytes).
Kills, level-ups, pickups, potions and steps are saved at most every 30 s; defeats, travel,
advancing, stat points, equipment, gifts and salvage at once; PWR power-off always saves.
Phase 4 saves (v1 184 bytes, v2 256 bytes) migrate on load: level, EXP, HP, coins, kills, steps and
the items that map to v2 keys are kept (weapons by kind / rarity, Data-Snacks as consumables,
cyberware / materials as scrap); the character becomes a Novice in `hub_city` with 5 AP per past
level. A brand-new Lv 1 Novice counts as "fresh" for the card restore (rule 55), so a full flash
never overwrites the card's progress. `tama.sav` is not touched.

**Optional art** (RPGS v1, see `docs/RPG_V2_ASSET_SPEC.md` for the exact tree): slice your own
sheets with `py scripts\slice_rpg_sheets.py --raw <sheets> --out <folder> --preview` (Pillow only;
crisp area-reduce + palette snap, feet on the bottom row) and copy the folder's contents to
`<card>/rpg_assets/`; check a card folder with `python3 scripts/rpg_v2_format.py check <folder>`.
Mobs / NPCs may use numbered names (`mobs/m_001.bin`, `npcs/n_001.bin`) or any name through
`rpg_assets/index.txt` (`mob_1_1=mobs/m_013.bin left`, `hub_city=maps/map_1_1.bin`). Art faces
right unless tagged `left` (or `<folder>/facing.txt`). Hero strips: 0 idle, 1-4 walk, 5-6 attack,
7 hurt; a single frame leans / lunges on attacks. Below Lv 10 the hero always uses
`hero/h_novice.bin`. Every missing, oversized or corrupt file prints one `UI diag: RPG asset ...`
line with the names tried; the RPG tab's `UI frame` line ends with the art counts and the map
result. The old Phase 4 TMA1 files on the card are ignored.

**MCP.** `self.cyberdeck.get_status` has an `rpg` summary (map, class / tier title, level, HP,
weapon, care buff, SD art counts, credits today / 250); `self.rpg.get_status` returns the full
state (stats, AP / SP, inventory, `can_advance`). `self.rpg.action` does `travel` (map id / name /
`hub` / `camp`), `rest` (safe zones), `salvage` and `advance` (class name or 1-4).
`self.rpg.claim_chests` stays registered but answers that chests are retired in RPG v2.

**Not yet tested on hardware (PR B):** the platformer controls and frame rate on the panel, SD
hero / weapon / mob / NPC / map loading and the PSRAM cache budget, the v1 / v2 -> v3 migration on
a real NVS / card, and the voice actions.
