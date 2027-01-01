# CyberDeck AI Companion (`xiaozhi-esp32-CyberPunk`)

A custom cyberpunk pocket AI cyberdeck built on the **Waveshare ESP32-S3-Touch-LCD-3.49B (V2)**. Unlike minimal single-purpose voice assistants, this firmware combines **XiaoZhi AI** voice interaction with an offline **SD-backed virtual pet (Tamagotchi)**, **RPG mechanics**, and a **standalone MP3 player with real-time visualizers** inside a unified LVGL touchscreen interface.

---

## ✨ Key Features

### 🤖 XiaoZhi AI Voice Assistant
* **Default Persona:** Configured out-of-the-box with **小雯 (Xiao Wen)** as the AI companion and **Coughfee** as the user name (easily customizable via the XiaoZhi Web Console).
* **Hands-Free & Touch Wake:** Conversational voice assistant with live status indicators, Wi-Fi connectivity, and custom personality tuning.
* **AI Care Integration:** Interact with your virtual pet and device settings through voice commands and MCP tools.

### 🐾 Offline Cyberpunk Tamagotchi & RPG
* **SD-Backed Persistence:** Pet states, stats, and progression persist cleanly on the microSD card.
* **Evolution & Customization:** Multiple evolution lines, optional SD-card sprite frames, procedural and festival rooms, and placeable house furniture.
* **Interactive Care & Exploration:** Feed, play, tap-to-boost happiness, shop with earned currency, and send your companion on explorations.
* **Side-Scrolling Lane RPG (Phases 4A + 4B):** Walk five neon zones as one of five hand-pixelled jobs, fight telegraphed enemies with ATK / two job skills / DASH counters, ride the Metro, collect five-tier loot, and spend the same wallet as the pet. Promote jobs to Tier 2 / 3, level six life skills, cook halal dishes for the pet, open daily step chests, play through weather and world events, age your runner, and furnish a Safehouse with your TAMA furniture.

### 🎵 Standalone MP3 Player & Visualizers
* **Local SD Playback:** Plays MP3 tracks directly from the microSD card with repeat modes and album art support.
* **Cyberpunk Audio Visualizers:** Switch between `DRIVE`, `MATRIX`, and `CITY` visualizers driven by real-time audio output.

### 🖥️ Tabbed Cyberdeck UI & Hardware Controls
* **Multi-Tab Navigation:** Fast switching between AI, Music, Tamagotchi, RPG, and Settings (`SET`) views.
* **Hardware Telemetry & Power Management:** Live battery percentage, top temperature indicator, screen brightness control, sleep/lock behavior via the `PWR` button, and step/lift motion detection.

---

## 🛠️ Hardware Specifications

| Component | Details |
| :--- | :--- |
| **Board** | Waveshare ESP32-S3-Touch-LCD-3.49B (V2) |
| **MCU** | ESP32-S3 Dual-Core Xtensa LX7 (240 MHz) with Flash & PSRAM |
| **Display** | 3.49-inch Capacitive Touch LCD (`172 × 640` / `640 × 172` QSPI) |
| **Storage** | MicroSD Card via **1-bit SDMMC** (`GPIO39`, `GPIO40`, `GPIO41`) |
| **Audio** | Onboard microphone, audio codec, and external speaker via `SPK` header |
| **Battery** | 3.7V `102050` 1000 mAh Li-ion battery (~1C USB-C charging) |

---

## 📂 microSD Card Setup

Format your microSD card as **FAT32** and organize your media and game assets into the standard folders expected by the firmware:

```text
/sdcard/
├── music/          # MP3 / WAV files and album cover art
├── save/           # Written by the firmware: settings.txt, tama.sav, rpg.sav (backups of NVS)
├── tama/           # Optional pet / room / food art (tools/tama_assets.py)
├── tama_sprites/   # Optional pet pose frames + rule tables (tools/convert_tama_sprites.py)
├── rpg_assets/     # Optional RPG weapons, NPCs, effects, hero / enemy strips (scripts/convert_rpg_sprites.py)
└── maps/           # Optional RPG parallax strips zone_1.bin .. zone_5.bin
```
Everything except `music/` is optional: without it the firmware draws procedural art. Convert only art you own or are licensed to use; the converters run on your PC and nothing they produce belongs in the repository.
(Note: Keep Wi-Fi credentials and personal tokens configured locally via NVS/device setup—never commit secrets into the repository.)  

🚀 Building & Flashing
This project is built with ESP-IDF and supports automated firmware builds via GitHub Actions (merged-binary.bin).

Option 1: Flash Pre-Built Release (merged-binary.bin)
Download the latest merged-binary.bin from the Releases or Actions tab.

Connect your Waveshare ESP32-S3-Touch-LCD-3.49B via USB-C.

Flash to offset 0x0 using esptool.py or the Espressif Flash Download Tool:
```
esptool.py --chip esp32s3 --baud 921600 write_flash 0x0 merged-binary.bin
```
`merged-binary.bin` is the whole flash image: it also rewrites the `nvs` partition (`0x9000`,
filled with `0xFF`), so Wi-Fi, settings and the NVS copies of the TAMA / RPG saves are erased
(the microSD mirror in `/sdcard/save/` brings the saves and settings back; keep the card in on the
first boot). Use it for a first install only.

Updates: flash the app-only artifact (`..._app_0x20000`, the file `xiaozhi.bin` inside the zip) at
`0x20000`. This never touches NVS:
```
esptool.py --chip esp32s3 --baud 921600 write_flash 0x20000 xiaozhi.bin
```
If the device ever installed an OTA update and now runs from `ota_1`, erase only the OTA selector
(`0xd000`, 8 KB; NVS stays) so it boots the image you just wrote:
```
esptool.py --chip esp32s3 erase_region 0xd000 0x2000
```
The app-only image doesn't update the `assets` partition (`0x800000`: fonts, the wake-word
model); after a change there, use `merged-binary.bin` once more.
Option 2: Build from Source (ESP-IDF)
```
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

🎭 Default AI Persona & How to Customize Names
By default, this setup is configured so the AI assistant is named 小雯 (Xiao Wen) and addresses the user as Coughfee.

If you flash this firmware onto your own device and want to change either name, you can do so through the XiaoZhi Web Console without recompiling the code:

1. Log in to xiaozhi.me and open the Console.

2. Locate your paired device card and click Configure Role.

3. Change the AI's Name: Edit the Assistant Name field (default: 小雯 (Xiao Wen)) to whatever name you prefer.

4. Change What the AI Calls You: In the Role Introduction (System Prompt) box, replace Coughfee with your own name:
```
You are {{assistant_name}} (default: 小雯 / Xiao Wen), a sharp and helpful cyberpunk AI companion.
The user's name is Coughfee—always address them by name naturally.
```
5. Click Save and restart your ESP32-S3 to apply the changes.

Note on Wake Words: The assistant nickname in the console only changes how the AI refers to itself in conversation—it does not change the on-chip offline wake word (ESP-SR). If you want to change the spoken wake phrase itself (rather than using touch/button wake), customize the wake word option under Xiaozhi Assistant in idf.py menuconfig before building.

🗺️ Roadmap
[x] Phase 1: Core XiaoZhi AI voice integration, 1-bit SDMMC (GPIO39/40/41), tabbed LVGL UI, battery & power management

[x] Phase 2: SD-card MP3 player, DRIVE / MATRIX / CITY visualizers, album art, and audio optimization

[x] Phase 3: Offline cyberpunk Tamagotchi, evolution trees, battles, shop/inventory, house furniture, and exploration

[x] Phase 4A: Side-scrolling lane RPG slice (5 zones, Metro, telegraphed combat, 5 jobs Tier 1, loot + Relic pity, shared wallet, rpg.sav)

[x] Phase 4B: Hero pixel art, Tier 2-3 jobs, 6 life skills, weather & events, RTC aging, daily step chests, Safehouse FURN spots, SD hero / enemy art, RPG voice actions (on-device check pending)

[x] Polish: no built-in sprite flash while SD art loads (Tier 1 preload, pack.bin), projectiles point at their targets, locked-drain diagnostics + deep standby (on-device check pending)

🙏 Credits & Acknowledgements
Built upon the open-source XiaoZhi ESP32 voice assistant framework.

Powered by ESP-IDF and LVGL.
