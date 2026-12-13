# esp32-c64-fabgl2

[![Release](https://img.shields.io/github/v/release/Cx64/esp32-c64-fabgl2?color=blue)](https://github.com/Cx64/esp32-c64-fabgl2/releases)
[![Web Flasher](https://img.shields.io/badge/%E2%9A%A1_Web_Flasher-ESP_Web_Tools-6c5eb5)](https://cx64.github.io/esp32-c64-fabgl2/)
[![Target](https://img.shields.io/badge/Target-ESP32%20%2F%20TTGO%20VGA32-success)](https://github.com/LilyGO/TTGO-VGA32)
[![Framework](https://img.shields.io/badge/ESP--IDF-v6.x%20%2B%20FabGL2-orange)](https://github.com/fdivitto/FabGL2)
[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)

A Commodore 64 emulator for the **LilyGO TTGO VGA32** (`ESP32-PICO-D4`, 4 MB Flash, PSRAM), ported from [MCUME](https://github.com/Jean-MarcHarvengt/MCUME) (`esp32c64` / [Teensy64](https://github.com/FrankBoesing/Teensy64) + [reSID](https://github.com/daglem/reSID)) to **pure [ESP-IDF v6.x](https://github.com/espressif/esp-idf) (CMake)** using **[FabGL2](https://github.com/fdivitto/FabGL2)**, with zero Arduino dependencies.

<p align="center">
  <img src="images/c64_demo.gif" alt="esp32-c64-fabgl2 live hardware VGA capture: BASIC V2, F12 OSD menu, and Super Pipeline gameplay" width="640"><br>
  <em>Real hardware VGA capture from LilyGO TTGO VGA32 (<code>v0.19.1</code>): C64 BASIC V2, <code>F12</code> OSD hub, and Super Pipeline running at <code>50.1 Hz</code> PAL</em>
</p>

<details>
<summary><strong>&#9654; Watch full 2-minute VGA + SID audio video capture (960&times;720)</strong></summary>

https://github.com/user-attachments/assets/d1d8269b-f16f-4658-a650-6874b2a07390

</details>

## Features

- **Full C64 Emulation Core**: MOS 6510 CPU, VIC-II scanline renderer (5 selectable palettes: **Colodore**, **Pepto**, **VICE**, **Green CRT**, **Amber CRT**), CIA1/CIA2, PLA memory banking, **reSID** audio synthesis (`MOS6581` ↔ `MOS8580` switchable + Volume/Mute) at `22050 Hz` mono, and **Warp Mode** (`Left Alt + W`).
- **Flicker-Free VGA Output**: Uses `fabgl::VGADirectController` with a `320x200` active viewport on `QVGA_320x240_60Hz` (`60 Hz`) by default, switchable to `VGA_320x200_75Hz` (`75 Hz`) inside **`F12` → Configuration** (with 8-second auto-revert safety, saved in NVS).
- **Isolated Dual-Core Architecture**:
  - **CPU1**: Dedicated to `VGADirectController::ISRHandler` (`IRAM_ATTR` Level-1 interrupt, 4 scanlines per callback) plus the lower-priority pure-compute **reSID** synthesis worker (`AudioPlaySystem` ping-pong buffer + lock-free SPSC command ring). To prevent PSRAM cache stalls inside the VGA interrupt, completed scanlines are packed into a compact 31.25 KB 4-bit nibble index buffer in internal SRAM (`160 B/line`) and expanded on the fly via a precomputed RGB222 pair LUT—without allocating a full RGB222 framebuffer in internal DRAM.
  - **CPU0**: Configured via `CONFIG_ESP_MAIN_TASK_AFFINITY_CPU0=y` to run the C64 CPU/VIC/CIA/PLA core, PS/2 & BLE HID input, MicroSD SPI transfers, optional Wi-Fi Web File Manager, and DAC DMA—sustaining full `50.1 Hz` PAL even with simultaneous BLE keyboard and `133 Hz` BLE mouse input.
- **PS/2 & C64 Wireless Mode (BLE HID) with Keyboard, Mouse, and Gamepad Support**: Driven by `fabgl::PS2Controller` (`PS2Preset::KeyboardPort0_MousePort1`) either physically on the ULP FSM coprocessor (default) or wirelessly via **FabGL2** `fabgl::BLEHIDHost` (Bluetooth LE HID keyboards, mice, and gamepads—including **Microsoft Xbox One firmware 5.x** controllers—supporting 2 simultaneous connections and up to 4 persistent NVS bonds, managed via **`F12` → Bluetooth (BLE)**). Defaults to **Italian (`IT`) layout**, selectable across **14 layouts** (`IT`, `US`, `UK`, `DE`, `ES`, `FR`, `BE`, `NO`, `SE`, `DK`, `CH`, `JP`, `DV` Dvorak, `CM` Colemak) in **`F12` → Configuration** and persisted in NVS, with full C64 8×8 keyboard matrix mapping, Joystick Port 2 emulation (keyboard, BLE gamepad, or mouse), and selectable Port 1 Mouse emulation (**Commodore 1351** via `$D419`/`$D41A`, **Paddle**, **`JOY1`**, **`JOY2`**).
- **Hierarchical `F12` OSD Hub, Cartridges & Virtual IEC Drive**: Pressing `F12` opens a clean 7-submenu hub (**SD Card Explorer**, **Save States**, **Screenshot** gallery & fullscreen BMP viewer, **Configuration**, **Wi-Fi File Manager**, **Bluetooth (BLE)**, and **System**). Browse `.prg` files, subdirectories, `.d64` (1541) / `.d81` (1581) disk images, `.t64` tape containers, and `.crt` cartridges inside `/sdcard/c64` on MicroSD (auto-created on mount, keeping all C64 files isolated from the card root). Selecting a `.prg`/tape entry triggers a cold reset and injects it into C64 RAM once `READY.` appears, queuing `RUN`. `.crt` cartridges (Generic 8/16 KB/Ultimax, Simons' BASIC, Ocean Type 1, C64GS, Dinamic, Magic Desk, and EasyFlash up to 1 MB) bank directly out of PSRAM with ejection via **System** / `[EJECT CRT]`. Multi-file disk/tape titles and disk saves are served via Virtual 1541/1581 IEC Device 8 & Kernal traps (`LOAD`, `SAVE`, `@0:` overwrite, `S0:` scratch, `OPEN`/`CHKIN`/`CHKOUT`/`CHRIN`/`CHROUT`/`CLOSE`, directory `"$"`, and `U1`/`U2`/`B-R`/`B-W` sector access) backed by a **PSRAM disk image cache** (~175 KB `.d64` / 800 KB `.d81` buffered on mount and synced back to MicroSD on writes).
- **ESP-IDF v6 Continuous DAC Audio**: Mono output strictly on **`GPIO 25`** (`DAC_CHANNEL_MASK_CH0`, `DAC_DIGI_CLK_SRC_DEFAULT`) via `driver/dac_continuous.h` so it never conflicts with the VGA APLL or PS/2 Mouse `CLK` (`GPIO 26`).
- **On-Demand Wi-Fi Web File Manager (`F12` → Wi-Fi File Mgr)**: Start a lightweight Core-0 HTTP file server right from the `F12` menu to upload (drag & drop), download, rename, create folders, and delete files under `/sdcard/c64` (including its subdirectories) from any PC or phone browser—without removing the SD card from the enclosure. Connects to your home Wi-Fi (configured in the Web UI or `/sdcard/c64/wifi.txt`) or falls back automatically to SoftAP (`C64-VGA32` / `commodore64` at `http://192.168.4.1`), and shuts down completely on exit (`0%` overhead during emulation).
- **ESP32 Rev `v1.0` Compatibility**: Built with `CONFIG_SPIRAM=y`, `CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y`, and `CONFIG_SPIRAM_CACHE_WORKAROUND=y` for reliable PSRAM access on the `ESP32-PICO-D4`.

## Hardware & Pinout (LilyGO TTGO VGA32)

| Subsystem | Signal / Pin | GPIO | Notes |
| :--- | :--- | :--- | :--- |
| **VGA (RGB222)** | Red (MSB, LSB) | `GPIO 22`, `GPIO 21` | Standard TTGO VGA32 6-bit VGA |
| | Green (MSB, LSB) | `GPIO 19`, `GPIO 18` | |
| | Blue (MSB, LSB) | `GPIO 5`, `GPIO 4` | |
| | HSync, VSync | `GPIO 23`, `GPIO 15` | |
| **PS/2 Port 0 (Keyboard)** | `CLK`, `DATA` | `GPIO 33`, `GPIO 32` | Handled by ULP FSM (`CONFIG_ULP_COPROC_ENABLED=y`) |
| **PS/2 Port 1 (Mouse)** | `CLK`, `DATA` | `GPIO 26`, `GPIO 27` | Reserved for PS/2 Port 1 |
| **Audio DAC (Mono)** | `DAC_CHAN_0` | `GPIO 25` | `GPIO 26` is **never** used by DAC |
| **MicroSD (`SPI2_HOST`)** | `MOSI`, `MISO`, `CLK`, `CS` | `GPIO 12`, `GPIO 2`, `GPIO 14`, `GPIO 13` | FAT32 mounted at `/sdcard` (`MISO` pull-up enabled) |

## Controls & Keyboard Mapping

### Emulation Mode

| Key / Combination | Function |
| :--- | :--- |
| **`F12`** | Open / close OSD file selector |
| **`Arrow Keys` + `Ctrl`** (or Numpad `0` / `Ins`) | Joystick Port 2 directions + Fire |
| **`Left Alt` + `Arrow Keys`** | C64 Cursor keys (`CRSR` Up/Down/Left/Right) for BASIC editing |
| **`F11`** | Swap Joystick Port 1 / Port 2 |
| **`Left Alt + F5`** | Quick Save Snapshot (Slot 1, `/sdcard/c64/saves/`) |
| **`Left Alt + F9`** | Quick Load Snapshot (Slot 1, `/sdcard/c64/saves/`) |
| **`Left Alt + W`** | Toggle Warp / Turbo Mode (uncapped speed) |
| **`PrintScreen`** / **`Left Alt + F1`** | Save pixel-perfect 4-bit `.bmp` Screenshot (`/sdcard/c64/screenshots/`, works in-game and on live OSD screens) |
| **`F1` – `F8`** | C64 Function keys `F1` – `F8` |
| **`Esc`** | `RUN/STOP` |
| **`Tab`** | C64 `CTRL` key |
| **`Win` / `GUI`** | Commodore (`C=`) key |
| **`Home`** / **`Shift + Home`** | `HOME` / `CLR` |
| **`Backspace`** / **`Del`** | `DEL` |
| **`Ins`** | `INST` (`Shift + DEL`) |
| **`PageUp`** | `RESTORE` (NMI) |
| **`Ctrl + Alt + Del`** | Cold Reset C64 |

> **Italian Layout Note**: `AltGr` (`Right Alt`) is kept free for Italian third-level characters (`AltGr + ò` → `@`, `AltGr + è` → `[`, `AltGr + +` → `]`, `AltGr + à` → `#`, `AltGr + 5` → `~`), with direct fallbacks on accented keys (`ò` → `@`, `è` → `[`, `é` → `]`, `à` → `#`, `ù` → `£`, `ì` → `^`).

### OSD Menu & Submenus (`F12`)

Press **`F12`** anytime to open the Main Menu hub (navigation uses uniform keys across all screens; `F1`–`F11` shortcuts are disabled inside the OSD):

| Key | Action |
| :--- | :--- |
| **`Up` / `Down`** | Move cursor |
| **`Left` / `Right`** | Change option value / jump 10 items in Explorer / switch action or preview image |
| **`Enter`** | Open submenu / execute action / launch file / view screenshot fullscreen |
| **`Backspace`** | Go up one directory or return to the previous menu |
| **`Esc` / `F12`** | Return to Main Menu (`Esc` in submenus) or close OSD (`F12` anywhere / `Esc` in Main Menu) |
| **`PrintScreen` / `Left Alt + F1`** | Capture the active OSD screen directly to `/sdcard/c64/screenshots/osd_<view>_XXXX.bmp` |

**Main Menu Submenus:**
1. **SD Card Explorer**: Browse `/sdcard/c64`, subdirectories, `.d64`/`.d81` disks, `.t64` tapes, `.prg` programs, and `.crt` cartridges.
2. **Save States**: Manage 4 per-game MicroSD slots (`/sdcard/c64/saves/`) with inline **`[LOAD]`**, **`[SAVE]`**, **`[DELETE]`**, and **`[BACK]`** actions.
3. **Screenshot**: Capture clean 4-bit `.bmp` screenshots (`/sdcard/c64/screenshots/`) and browse/view saved `.bmp` files fullscreen with `Left`/`Right` cycling.
4. **Configuration**: Configure `Video Palette`, `VGA Timing` (8-second auto-revert confirmation), `SID Model` (`MOS6581`/`MOS8580`), `Audio Volume`/`Mute`, `Warp Mode`, `Keyboard Map` (14 layouts: `IT`, `US`, `UK`, `DE`, `ES`, `FR`, `BE`, `NO`, `SE`, `DK`, `CH`, `JP`, `DV` Dvorak, `CM` Colemak), `Joystick Port`, `Mouse Port 1`, and `Serial Perf`.
5. **Wi-Fi File Mgr**: Start/stop the HTTP Web File Manager or launch in SoftAP mode (auto-stops on exit).
6. **Bluetooth (BLE)**: Switch between **PS/2** and **BLE Wireless** (with reboot confirmation) and unpair bonded BLE devices.
7. **System**: Trigger **Cold Reset C64**, **Eject Cartridge**, or **Reboot ESP32** (with confirmation).

### BLE Gamepad Controls (Xbox One 5.x / BLE HOGP)

When running in **BLE Wireless** mode (`2` simultaneous connections, up to `4` paired devices stored in NVS), hold the controller's **Sync** button until the logo blinks rapidly (with at least 1 BLE slot free) to pair automatically:

| Controller Input | In-Game Action | OSD Menu (`F12`) Action |
| :--- | :--- | :--- |
| **D-Pad / Left Stick** | Joystick Up / Down / Left / Right | Navigate menu items & options (with auto-repeat) |
| **`A` / `B`** | Joystick Fire | `A`: Confirm / Enter &nbsp;\|&nbsp; `B`: Back / Parent |
| **`Y`** | Joystick Up (Jump) | — |
| **`X`** | C64 `SPACE` | — |
| **`LB` / `RB`** | — | Left / Right (Page jump / Toggle value) |
| **`View`** (`Back`) | Swap Joystick Port 1 / Port 2 | `Esc` (Return to Main Menu / Cancel) |
| **`Menu`** (`Start`) | Toggle `F12` OSD Menu | Toggle / Close `F12` OSD Menu |

## MicroSD Card Setup

1. Format a MicroSD card as **FAT32**.
2. Place your `.prg`, `.d64`, `.d81`, `.t64`, and `.crt` files inside `/c64` on the card (all C64 reads, saves, snapshots under `/c64/saves/`, screenshots under `/c64/screenshots/`, and Web File Manager actions are strictly confined inside `/sdcard/c64`, which is auto-created at boot).
3. Insert the card into the TTGO VGA32 slot and press **`F12`** while running to browse and launch programs.

### Disk & Fastloader Compatibility

- **Supported**: Single-file `.prg` programs, `.t64` tape containers, `.crt` cartridges (Normal 8/16 KB/Ultimax, Simons' BASIC, Ocean Type 1, C64GS, Dinamic, Magic Desk, EasyFlash), and multi-file `.d64` (1541) / `.d81` (1581, 800 KB) disk images using standard Kernal/IEC disk routines (`LOAD`, `SAVE`, `@0:` overwrite, `S0:` scratch, `OPEN`/`CHKIN`/`CHKOUT`/`CHRIN`/`CHROUT`/`CLOSE`, directory `"$"`, and direct `U1`/`U2`/`B-R`/`B-W` sector access)—equivalent to an **SD2IEC** or **VICE with True Drive Emulation disabled**.
- **Not supported**: **Custom 1541 CPU fastloaders (`M-W` / `M-E`) and True Drive Emulation**. Games or cracks that upload and execute 6502 code inside a real 1541 drive (such as IRQ fastloaders) are not supported; for multi-load titles, use **1581 `.d81`** / **SD2IEC / Kernal-loader patched `.d64`** images or single-file `.prg` versions.

## Quick Flash (No Build Required)

Try the emulator on a **LilyGO TTGO VGA32** in ~60 seconds without installing ESP-IDF:

- **Browser Web Flasher (Chrome / Edge / Opera)**: Open the **[ESP Web Tools Installer](https://cx64.github.io/esp32-c64-fabgl2/)**, connect your TTGO VGA32 via USB, and click **Connect & Flash TTGO VGA32**.
- **One-Command CLI Flash (`esptool`)**: Download `esp32-c64-fabgl2-v<version>-merged.bin` from [GitHub Releases](https://github.com/Cx64/esp32-c64-fabgl2/releases) and flash directly at `0x0`:
  ```bash
  python -m esptool --chip esp32 -p /dev/ttyACM0 -b 460800 write-flash 0x0 esp32-c64-fabgl2-v0.19.2-merged.bin
  ```
- **MicroSD Multi-Boot Launchers**: Use the standalone `esp32-c64-fabgl2-v<version>-app.bin` asset from [GitHub Releases](https://github.com/Cx64/esp32-c64-fabgl2/releases) (app partition only, `0x10000` / factory layout compatible).

## Building & Flashing

### Prerequisites

- **[ESP-IDF v6.x](https://github.com/espressif/esp-idf)** (tested with `v6.1.1`)
- **[FabGL2](https://github.com/fdivitto/FabGL2)** placed alongside this repository directory (`../FabGL2/components/fabgl` or `../FabGL2-main`, automatically detected by [`CMakeLists.txt`](CMakeLists.txt))

### Clone & Build

```bash
git clone https://github.com/Cx64/esp32-c64-fabgl2.git
cd esp32-c64-fabgl2
```

Activate ESP-IDF and build/flash:

**Bash / Zsh:**
```bash
source /opt/esp-idf/export.sh
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

**Fish:**
```fish
source /opt/esp-idf/export.fish
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

*(Replace `/dev/ttyACM0` with your board's serial port, e.g. `/dev/ttyUSB0` or `COMx`.)*

## Automated Testing

A three-level automated test suite is included via [`scripts/test.sh`](scripts/test.sh):

- **Level 1 (`--host`)**: Compiles the real C64 core (`cpu`, `vic`, `pla`, `cia1`/`2`, `cartridge`, `savestate`, `screenshot`, `disk_writer`, `mouse_emu`, `gamepad_emu`, `kbd_layouts`, `reSID`, `c64_palettes`, `c64_media_utils`, `wifi_fileman_utils`) natively on Linux with **ASan/UBSan** (`tests/host/`) and runs `20` unit/regression tests covering cold boot to `READY.`, 6510/PLA banking, exact CIA timer period & 63-cycle PAL scanline timing, CIA1 timers & joysticks, VIC-II multi-sprite & top-border collisions, all 7 `.crt` mappers + Ultimax, `.d64` / `.d81` disk read & write-back + Kernal `SAVE`, `.t64` tape extraction, CRC32 save states, 4-bit `.bmp` screenshots (including OSD text rasterization), Commodore 1351/Paddle/Joystick mouse emulation, Xbox 5.x / BLE HOGP gamepad & OSD navigation, 14-layout keyboard registry & wrapping, video palettes, `MOS6581`/`MOS8580` audio synthesis & scaling, and URL/path security + JSON escaping.
- **Level 2 (`--firmware`)**: Runs `idf.py build` and executes [`tools/check_build.py`](tools/check_build.py) to verify version consistency (`version.txt` ↔ `esp_app_desc`), Flash/IRAM/DRAM headroom budgets, critical `sdkconfig` flags, and static TTGO VGA32 hardware constraints.
- **Level 3 (`--hil [PORT]`)**: Resets the connected TTGO VGA32 board over USB serial via [`tests/hil/smoke_test.py`](tests/hil/smoke_test.py) and verifies boot version, PSRAM OK, MicroSD mount, Core-1 isolated `Bridge ready:` banner, single boot, and zero panics/watchdogs.

```bash
./scripts/test.sh --host            # Fast ~2s host C++ test suite (no board required)
./scripts/test.sh --firmware        # ESP-IDF build + memory/hardware guardrail
./scripts/test.sh --all             # Run Level 1 + Level 2
./scripts/test.sh --hil             # Run Level 3 live hardware smoke test on /dev/ttyACM0
./scripts/test.sh --full            # Run Level 1 + Level 2 + Level 3 HIL
```

## Partition Table

Defined in [`partitions.csv`](partitions.csv) for 4 MB Flash and compatible with SD multi-boot bootloaders:

| Label | Type | SubType | Offset | Size |
| :--- | :--- | :--- | :--- | :--- |
| `nvs` | `data` | `nvs` | `0x9000` | `0x5000` (20 KB) |
| `otadata` | `data` | `ota` | `0xe000` | `0x2000` (8 KB) |
| `factory` | `app` | `factory` | `0x10000` | `0x1E0000` (~1.875 MB) |
| `ota_0` | `app` | `ota_0` | `0x1F0000` | `0x200000` (2 MB) |

## Versioning

The firmware version is tracked in [`version.txt`](version.txt), which ESP-IDF automatically embeds into the application descriptor (`App version` at boot and in the `F12` OSD header). Release notes are maintained in [`CHANGELOG.md`](CHANGELOG.md). To bump the version, update [`version.txt`](version.txt) and [`CHANGELOG.md`](CHANGELOG.md) (and optionally create a matching Git tag, e.g. `git tag v0.4`).

## Project Structure

- [`CMakeLists.txt`](CMakeLists.txt) — Root ESP-IDF CMake project configuration and FabGL2 component discovery
- [`version.txt`](version.txt) — Application version string read by ESP-IDF at build time
- [`CHANGELOG.md`](CHANGELOG.md) — Release history and changelog
- [`ROADMAP.md`](ROADMAP.md) — Planned features and future enhancements
- [`sdkconfig.defaults`](sdkconfig.defaults) — Default configuration (4 MB Flash, PSRAM + rev1 cache workaround, `CPU0` main task affinity, ULP FSM, FATFS LFN, Core-0 Wi-Fi/NimBLE + SW coexistence)
- [`partitions.csv`](partitions.csv) — Custom 4 MB partition table (`factory` 1.875 MB + `ota_0` 2 MB)
- [`GEMINI.md`](GEMINI.md) — Hardware and architectural constraints for TTGO VGA32
- [`main/c64_fabgl_bridge.h`](main/c64_fabgl_bridge.h) / [`main/c64_fabgl_bridge.cpp`](main/c64_fabgl_bridge.cpp) — FabGL2 VGA/PS2 bridge, OSD browser & Settings, `.prg`/`.d64`/`.d81`/`.t64` loader, MicroSD SPI mount, and `dac_continuous` audio output
- [`main/c64_palettes.h`](main/c64_palettes.h) — VIC-II color palettes (Colodore, Pepto, VICE, Green/Amber CRT) and audio volume scaling
- [`main/cartridge.h`](main/cartridge.h) / [`main/cartridge.cpp`](main/cartridge.cpp) — `.CRT` cartridge parser and PSRAM mapper engine (Generic, Simons' BASIC, Ocean Type 1, C64GS, Dinamic, Magic Desk, EasyFlash)
- [`main/disk_writer.h`](main/disk_writer.h) / [`main/disk_writer.cpp`](main/disk_writer.cpp) — Portable `.D64`/`.D81` BAM/directory write-back, scratch, and MicroSD `SAVE` helper
- [`main/gamepad_emu.h`](main/gamepad_emu.h) / [`main/gamepad_emu.cpp`](main/gamepad_emu.cpp) — Portable BLE HID Gamepad translator (Xbox One 5.x + generic BLE HOGP) for C64 Joystick & OSD navigation
- [`main/kbd_layouts.h`](main/kbd_layouts.h) / [`main/kbd_layouts.cpp`](main/kbd_layouts.cpp) — 14-layout PS/2 & BLE HID keyboard registry (`IT`, `US`, `UK`, `DE`, `ES`, `FR`, `BE`, `NO`, `SE`, `DK`, `CH`, `JP`, `DV` Dvorak, `CM` Colemak)
- [`main/mouse_emu.h`](main/mouse_emu.h) / [`main/mouse_emu.cpp`](main/mouse_emu.cpp) — Portable Commodore 1351 (`POTX`/`POTY`), Paddle, and Mouse-to-Joystick emulator
- [`main/savestate.h`](main/savestate.h) / [`main/savestate.cpp`](main/savestate.cpp) — Portable CRC32-validated C64 save-state snapshot engine (`/sdcard/c64/saves/`)
- [`main/screenshot.h`](main/screenshot.h) / [`main/screenshot.cpp`](main/screenshot.cpp) — Portable 4-bit indexed `.bmp` screenshot writer & OSD rasterizer (`/sdcard/c64/screenshots/`)
- [`main/wifi_fileman.h`](main/wifi_fileman.h) / [`main/wifi_fileman.cpp`](main/wifi_fileman.cpp) — On-demand Core-0 Wi-Fi AP/STA + `esp_http_server` SD card web file manager
- [`main/go.cpp`](main/go.cpp) — Dual-core task orchestration (`CPU0` I/O & audio task alongside C64 main loop)
- [`main/emuapi.cpp`](main/emuapi.cpp) — Emulator hardware abstraction layer adapted to the FabGL2 bridge
- [`main/AudioPlaySystem.cpp`](main/AudioPlaySystem.cpp) — Audio mixer offloading `reSID` synthesis to Core 1 via lock-free SPSC ring & ping-pong buffer
- [`main/reSID/`](main/reSID) — reSID C++ SID sound synthesis engine
- [`scripts/build_release_bins.sh`](scripts/build_release_bins.sh) — Packages `merged.bin`, `app.bin`, `SHA256SUMS.txt`, and refreshes the `docs/` Web Flasher binary
- [`docs/`](docs/index.html) — GitHub Pages **ESP Web Tools** browser installer (`index.html`, `manifest.json`, `firmware/`)

## Upstream Contributions

Bug fixes and hardware improvements developed for this emulator have been contributed back to upstream **[FabGL2](https://github.com/fdivitto/FabGL2)** and merged in [`fdivitto/FabGL2@be67ee3`](https://github.com/fdivitto/FabGL2/commit/be67ee318197fc7805a2bd1d915e80fc96b8dc1b):

- **NimBLE `0x23E` Reconnect Deadlock Fix** ([`fdivitto/FabGL2#3`](https://github.com/fdivitto/FabGL2/issues/3)): Identified and fixed `s_connecting` staying permanently `true` when ESP-IDF v6 NimBLE reports a failed connection attempt (`BLE_ERR_CONN_ESTABLISHMENT`) solely via `BLE_GAP_EVENT_DISCONNECT`, allowing BLE scanning and auto-reconnection to resume cleanly.
- **BLE HID Gamepad Support** ([`fdivitto/FabGL2#4`](https://github.com/fdivitto/FabGL2/issues/4)): Proposed generic BLE HOGP + Microsoft Xbox One (firmware 5.x) gamepad support in `BLEHIDHost` (including unsigned 16-bit `logicalMax` descriptor parsing, Hat Switch D-pad decoding, and Consumer Page `AC Home`/`AC Back`), adopted upstream as opt-in `BLEHIDHost::setGamepadEnabled()` + `GameControllerBLE`.

## Built With

- **AI Development Environment**: [Google Antigravity](https://antigravity.google/) (`agy`)
- **LLM**: Google Gemini (Gemini 4)
- **Framework & SDK**: [ESP-IDF v6.x](https://github.com/espressif/esp-idf) (CMake) + [FabGL2](https://github.com/fdivitto/FabGL2)

## Credits & License

- **[MCUME (`esp32c64`)](https://github.com/Jean-MarcHarvengt/MCUME)** by Jean-Marc Harvengt
- **[Teensy64](https://github.com/FrankBoesing/Teensy64)** by Frank Bösing
- **[reSID](https://github.com/daglem/reSID)** by Dag Lem
- **[FabGL2](https://github.com/fdivitto/FabGL2)** (documentation: [fabglib.org](http://www.fabglib.org)) display and PS/2 drivers
- **[ESP-IDF](https://github.com/espressif/esp-idf)** by Espressif Systems

This project is licensed under the **GNU General Public License v3.0** — see [`LICENSE`](LICENSE) for details.

> **ROM Notice**: The embedded Commodore 64 BASIC, KERNAL, and CHARGEN ROM images (`main/roms.cpp`, inherited from MCUME / Teensy64) remain the property of their respective copyright holders and are included strictly for historical preservation and educational use.

## Emulator Features & OSD Interface

Press **`F12`** anytime during emulation to open the unified **Main Menu** hub and configure storage, save states, screenshots, video/audio/input options, Wi-Fi transfers, Bluetooth LE HID pairing, and system control—all rendered flicker-free on hardware (`800×600` nearest-neighbor captures from `/sdcard/c64/screenshots/`):

<table>
  <tr>
    <td width="50%" align="center" valign="top">
      <img src="images/osd_main_menu.png" alt="F12 OSD Main Menu Hub" width="400"><br>
      <strong>Main Menu (<code>F12</code>)</strong>: Central hub with active game/cartridge banner, 7 submenus, and live VGA, palette, SID, layout, joystick summary bar
    </td>
    <td width="50%" align="center" valign="top">
      <img src="images/osd_sd_explorer.png" alt="SD Card Explorer" width="400"><br>
      <strong>SD Card Explorer</strong>: Hierarchical browser inside <code>/sdcard/c64</code> supporting <code>.prg</code>, <code>.crt</code>, <code>.d64</code> (1541), <code>.d81</code> (1581), and <code>.t64</code> containers
    </td>
  </tr>
  <tr>
    <td width="50%" align="center" valign="top">
      <img src="images/osd_save_states.png" alt="Save States Manager" width="400"><br>
      <strong>Save States</strong>: 4 per-game MicroSD snapshot slots (<code>/sdcard/c64/saves/</code>) with CRC32 validation, inline Load/Save/Delete, and <code>LAlt+F5</code>/<code>F9</code> hotkeys
    </td>
    <td width="50%" align="center" valign="top">
      <img src="images/osd_screenshots.png" alt="Screenshot Gallery &amp; Capture" width="400"><br>
      <strong>Screenshot Gallery</strong>: Capture 4-bit <code>.bmp</code> frames or open saved screenshots fullscreen with their original 16-color palette
    </td>
  </tr>
  <tr>
    <td width="50%" align="center" valign="top">
      <img src="images/osd_configuration.png" alt="Configuration Menu" width="400"><br>
      <strong>Configuration</strong>: Real-time Video Palette (5 presets), VGA Timing (<code>60Hz</code>/<code>75Hz</code> with 8s safety revert), <code>6581</code>/<code>8580</code> SID, Volume/Mute, Warp, 14 Keyboard Maps, Joystick &amp; Mouse Port 1 (<code>1351</code>, <code>Paddle</code>, <code>JOY1</code>, <code>JOY2</code>)
    </td>
    <td width="50%" align="center" valign="top">
      <img src="images/osd_wifi_fileman.png" alt="Wi-Fi Web File Manager" width="400"><br>
      <strong>Wi-Fi File Manager</strong>: On-demand Core-0 HTTP server (<code>Auto STA/AP</code>) to upload, download, rename, and organize <code>/sdcard/c64</code> from any browser with zero overhead when closed
    </td>
  </tr>
  <tr>
    <td width="50%" align="center" valign="top">
      <img src="images/osd_bluetooth.png" alt="Bluetooth &amp; PS/2 Input Settings" width="400"><br>
      <strong>Bluetooth (BLE) &amp; Input</strong>: Switch between wired PS/2 (ULP FSM) and NimBLE BLE HID keyboards, mice, and gamepads with reboot confirmation and bond management
    </td>
    <td width="50%" align="center" valign="top">
      <img src="images/osd_system.png" alt="System Control" width="400"><br>
      <strong>System Control</strong>: Inspect active game/cartridge/firmware info and trigger C64 Cold Reset, CRT Eject, or ESP32 Reboot
    </td>
  </tr>
</table>

## Hardware & Screenshots Gallery

> **Yes, that's a LEGO case!** The white enclosure housing the LilyGO TTGO VGA32 is 100% custom-built out of LEGO bricks—complete with a hinged side flap for quick access to the audio and USB power ports. Truly *brick-solid* retro hardware!

<table>
  <tr>
    <td width="50%" align="center" valign="top">
      <img src="images/ttgo_vga32_top.jpg" alt="LilyGO TTGO VGA32 v1.4 top view" width="400"><br>
      <em>LilyGO TTGO VGA32 v1.4 top view: ESP32-PICO, MicroSD slot, Micro-USB, 3.5 mm audio, VGA, and PS/2 ports</em>
    </td>
    <td width="50%" align="center" valign="top">
      <img src="images/ttgo_vga32_bottom.jpg" alt="LilyGO TTGO VGA32 v1.4 bottom view" width="400"><br>
      <em>LilyGO TTGO VGA32 v1.4 bottom view with VGA, PS/2, and expansion GPIO pinout silkscreen</em>
    </td>
  </tr>
  <tr>
    <td width="50%" align="center" valign="top">
      <img src="images/desk_setup_basic_v2.jpg" alt="Desk setup running C64 BASIC V2" width="400"><br>
      <em>Full setup running Commodore 64 BASIC V2 (<code>38911 BASIC BYTES FREE</code>)</em>
    </td>
    <td width="50%" align="center" valign="top">
      <img src="images/turrican2_gameplay.jpg" alt="Turrican II gameplay" width="400"><br>
      <em>Turrican II running from <code>.d81</code> (<code>50.1 Hz</code> PAL, sprites &amp; HUD)</em>
    </td>
  </tr>
  <tr>
    <td width="50%" align="center" valign="top">
      <img src="images/hardware_ttgo_vga32_closeup.jpg" alt="TTGO VGA32 hardware closeup" width="400"><br>
      <em>LilyGO TTGO VGA32 in its custom LEGO brick enclosure with PS/2 keyboard, VGA, GPIO 25 audio, and USB power</em>
    </td>
    <td width="50%" align="center" valign="top">
      <img src="images/hardware_vga_hdmi_wiring.jpg" alt="VGA-to-HDMI wiring setup" width="400"><br>
      <em>Wiring detail with VGA-to-HDMI adapter, audio jack, and USB power bank</em>
    </td>
  </tr>
  <tr>
    <td colspan="2" align="center" valign="top">
      <img src="images/esp32_bt_devices.jpg" alt="C64 Wireless Mode with 3 compatible Microsoft BLE HID devices: keyboard, mouse, and Xbox One controller" width="640"><br>
      <em>C64 Wireless Mode (<code>v0.18</code>): TTGO VGA32 in LEGO case with 3 compatible Microsoft BLE HID devices (keyboard, mouse, and Xbox One controller — up to <code>2 connected</code> simultaneously, 4 NVS bonds)</em>
    </td>
  </tr>
</table>
