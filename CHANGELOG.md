# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and firmware versioning is tracked in [`version.txt`](version.txt).

## [0.19.2] - 2026-12-13

### Fixed
- **CIA1 / CIA2 Continuous Timer Period (`reload + 1`)** ([`main/cia1.cpp`](main/cia1.cpp), [`main/cia2.cpp`](main/cia2.cpp)): fixed continuous-mode Timer A/B reload arithmetic to use the real MOS 6526 period (`reload + 1` instead of `reload`), eliminating a 1-cycle-per-scanline drift on 63-cycle PAL timers (`$3E`).
- **Exact Scanline Cycle Accounting in `vic_do()`** ([`main/vic.cpp`](main/vic.cpp)):
  - Rebalanced every scanline path (border/VBlank, `r == 0`, active display, `borderFlag`, `CSEL=0`, `XSCROLL`, `fastFillLine`/`fastFillLineNoSprites`, and `spriteCycles0_2`/`spriteCycles3_7` via `bool prevSpriteActive`) to clock exact `CYCLESPERRASTERLINE` (`63` PAL / `64` NTSC) cycles.
  - Fixes CIA-synchronized raster stabilization routines (e.g. Linus Åkesson's *Nine* demo now completes cleanly without `CPU JAM @ $A001`) while reclaiming ~663 phantom CPU cycles per PAL frame (~1.5–2.5 ms/frame speedup on ESP32 hardware).

### Added
- Level 1 host regression test `cia_vic_exact_scanline_cycles` in [`tests/host/test_main.cpp`](tests/host/test_main.cpp) verifying zero drift across 63,000 cycles on CIA1/CIA2 Timer A/B and exact `312 × 63 = 19,656` cycles/frame across display, `CSEL=0` + `XSCROLL` + 8-sprite, and idle border modes (`20/20` passing with ASan/UBSan).

## [0.19.1] - 2026-12-12

### Added
- Prebuilt binary packaging script [`scripts/build_release_bins.sh`](scripts/build_release_bins.sh) generating `esp32-c64-fabgl2-v<ver>-merged.bin`, `esp32-c64-fabgl2-v<ver>-app.bin`, and `SHA256SUMS.txt` in `dist/`.
- Browser-based **ESP Web Tools** flasher in [`docs/`](docs/index.html) (`manifest.json` + merged `4 MB` flash image) for 60-second USB flashing via GitHub Pages with zero local ESP-IDF setup.
- Added README badges, **Quick Flash (No Build Required)** instructions, **Upstream Contributions** section (linking [`fdivitto/FabGL2@be67ee3`](https://github.com/fdivitto/FabGL2/commit/be67ee318197fc7805a2bd1d915e80fc96b8dc1b), `#3`, and `#4`), and transparent C64 ROM notice in [`README.md`](README.md).

### Fixed
- **Wi-Fi File Manager Internal DRAM OOM Panic** ([`main/wifi_fileman.cpp`](main/wifi_fileman.cpp), [`main/cartridge.cpp`](main/cartridge.cpp), [`sdkconfig.defaults`](sdkconfig.defaults), [`sdkconfig`](sdkconfig)): lowered `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` (`16384` → `4096`), moved temporary `CartState` and HTTP handler buffers to PSRAM, lazily initialized `esp_netif` STA/AP interfaces, trimmed Wi-Fi static/mgmt buffers (`static_rx_buf_num=2`, `static_tx_buf_num=2`, `rx_mgmt_buf_num=2`, `mgmt_sbuf_num=8`, AMPDU disabled), and added a `4096 B` internal DRAM headroom guard before `httpd_start()` to prevent `thread_sem_init: out of memory` NULL dereference crashes in `lwip_select()` when launching Wi-Fi after gameplay alongside BLE HID.

## [0.19] - 2026-12-12

### Added
- **14 Selectable Keyboard Layouts** ([`main/kbd_layouts.h`](main/kbd_layouts.h), [`main/kbd_layouts.cpp`](main/kbd_layouts.cpp), [`main/c64_fabgl_bridge.cpp`](main/c64_fabgl_bridge.cpp)):
  - Expanded **`F12` → Configuration → `Keyboard Map`** from 2 (`IT`/`US`) to **14 layouts**: `IT` (Italian), `US` (US English), `UK` (UK British), `DE` (German), `ES` (Spanish), `FR` (French), `BE` (Belgian), `NO` (Norwegian), `SE` (Swedish/Finnish), `DK` (Danish), `CH` (Swiss German), `JP` (Japanese JIS), `DV` (US Dvorak), and `CM` (US Colemak), combining all 9 built-in **FabGL2** layouts with 5 Flash `.rodata` community layouts (zero DRAM/IRAM impact).
  - Persists selection under NVS key `"kbd_map"` with automatic fallback migration from legacy `"kbd_it"`, displays the 2-char layout code in the Main Menu summary bar, and maps Japanese JIS `¥` (`VK_YEN`) to C64 `←`.
- Expanded Level 1 host test suite to **`19/19`** passing with ASan/UBSan ([`tests/host/test_main.cpp`](tests/host/test_main.cpp)), adding `test_keyboard_layouts_registry` and `buttonMax == 0` BLE gamepad coverage.

### Changed
- Adapted BLE HID gamepad integration ([`main/c64_fabgl_bridge.cpp`](main/c64_fabgl_bridge.cpp), [`main/gamepad_emu.cpp`](main/gamepad_emu.cpp)) to upstream **FabGL2** (`be67ee3`), using opt-in `BLEHIDHost::setGamepadEnabled(true)` in BLE mode (`false` in PS/2 mode), the upstream `BLEGamepadState` fields (`x`, `y`, `dpad`, `buttons`, `back`, `home`), and `buttonMax == 0` defaulting to the Xbox One 5.x / modern BLE HID layout; verified on real hardware.
- Updated [`README.md`](README.md) for all 14 keyboard layouts and `19` Level 1 tests.

## [0.18] - 2026-12-12

### Added
- **BLE HID Gamepad Support (Xbox One firmware 5.x & generic BLE HOGP)** ([`main/gamepad_emu.h`](main/gamepad_emu.h), [`main/gamepad_emu.cpp`](main/gamepad_emu.cpp), [`main/c64_fabgl_bridge.cpp`](main/c64_fabgl_bridge.cpp)):
  - Added portable `gamepad_emu` translation layer backed by **FabGL2** `BLEHIDHost` gamepad support (`Appearance` `0x03C3`/`0x03C4` + HOGP `0x1812`, 16-bit unsigned axis normalization, Hat Switch LUT, 16 buttons isolated from virtual mouse, and Consumer `AC Back`/`AC Home` multi-report handling).
  - Maps **D-Pad / Left Analog Stick** (30% deadzone) to C64 Joystick directions, **`A`/`B`** to Fire, **`Y`** to Up/Jump, **`X`** to `Space`, **`View`** to Joystick Port 1/2 Swap, and **`Menu`** to `F12` OSD toggle with full OSD menu navigation (`D-Pad`/Stick/`LB`/`RB` auto-repeat, `A` = Enter, `B` = Back, `View` = Esc) and a live **`BLE Gamepad`** row in **`F12` → Bluetooth (BLE)** (keeping 2 simultaneous BLE connections and 4 persistent NVS bonds).
- **Live OSD Screenshot Capture** ([`main/screenshot.h`](main/screenshot.h), [`main/screenshot.cpp`](main/screenshot.cpp), [`main/c64_fabgl_bridge.cpp`](main/c64_fabgl_bridge.cpp)):
  - Pressing `PrintScreen` or `Left Alt + F1` inside any OSD screen now captures a pixel-perfect `320×200` 4-bpp `.bmp` directly via `screenshot_rasterize_osd_text()` into `/sdcard/c64/screenshots/osd_<view>_XXXX.bmp`.
- Expanded Level 1 host test suite to **`18/18`** passing with ASan/UBSan ([`tests/host/test_main.cpp`](tests/host/test_main.cpp)), adding `test_ble_gamepad_xbox_and_osd_nav` and OSD text rasterization round-trip coverage.

### Changed
- Trimmed Wi-Fi static buffers (`static_tx_buf_num = 4`, `static_rx_buf_num = 3`) and hardened `esp_http_server` (`7168 B` stack with `6144 B` fallback, `max_open_sockets = 4`, heap-allocated path/sort buffers, and non-recursive insertion sort in `/api/list`) in [`main/wifi_fileman.cpp`](main/wifi_fileman.cpp) so the Wi-Fi Web File Manager runs stably alongside BLE without stack overflows, and improved `WIFI_FM_ERROR` / assigned IP display in [`main/c64_fabgl_bridge.cpp`](main/c64_fabgl_bridge.cpp).
- Updated [`README.md`](README.md) with the `Emulator Features & OSD Interface` gallery (8× `800×600` pixel-art PNG captures), optimized progressive JPEG hardware photos (including simultaneous Microsoft BLE keyboard, mouse, and Xbox One controller setup), and BLE Gamepad controls; completed item 9 in [`ROADMAP.md`](ROADMAP.md).

## [0.16] - 2026-12-11

### Added
- **Structured `F12` OSD Main Menu Hub & Screenshot Gallery Viewer** ([`main/c64_fabgl_bridge.cpp`](main/c64_fabgl_bridge.cpp), [`main/screenshot.h`](main/screenshot.h), [`main/screenshot.cpp`](main/screenshot.cpp)):
  - Reorganized the `F12` OSD into a clean 7-entry Main Menu (**SD Card Explorer**, **Save States**, **Screenshot**, **Configuration**, **Wi-Fi File Mgr**, **Bluetooth (BLE)**, and **System**) with uniform 5-key navigation (`Up`/`Down`/`Left`/`Right`/`Enter`/`Esc`/`Backspace`) across every view.
  - Added `screenshot_load_bmp4()` and an interactive **Screenshot Gallery & Fullscreen Viewer** under the `Screenshot` submenu (`/sdcard/c64/screenshots/`): capture new `.bmp` snapshots or open any saved `.bmp` fullscreen with its original 16-color palette (`Left`/`Right` cycles images, `Esc`/`Enter`/`Backspace` restores the live frame without PSRAM leaks).
  - Added an **8-second auto-revert confirmation** when switching `VGA Timing` (`60Hz` ↔ `75Hz`) inside `Configuration` to prevent permanent black screens on HDMI adapters.
  - Added inline `[LOAD]` / `[SAVE]` / `[DELETE]` / `[BACK]` action selection in **Save States**, explicit confirmation prompts before reboots in **Bluetooth (BLE)** and **System**, and unified high-contrast black header/footer chrome with distinct label/value colors across all OSD screens.

### Changed
- Offloaded `reSID` audio synthesis to Core 1 via a lock-free SPSC register command ring in [`main/reSID/reSID.h`](main/reSID/reSID.h) / [`main/reSID/reSID.cpp`](main/reSID/reSID.cpp) and a ping-pong double buffer in [`main/AudioPlaySystem.cpp`](main/AudioPlaySystem.cpp), freeing ~2.5–3.0 ms/frame on Core 0 without preempting Core 1's Level-1 VGA scanline ISR.
- Moved NimBLE host allocations to internal DRAM (`CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_INTERNAL=y` in [`sdkconfig.defaults`](sdkconfig.defaults) and [`tools/check_build.py`](tools/check_build.py)), optimized [`main/vic.cpp`](main/vic.cpp) (`__builtin_clz` / Xtensa `NSAU` sprite skip + branchless 32-bit pixel emission) and [`main/c64_fabgl_bridge.cpp`](main/c64_fabgl_bridge.cpp) (`32-bit` SRAM line packing), and clamped `c64_bridge_pace_frame()` catch-up debt to `60 ms` (~3 PAL frames).
- Removed legacy `F1`–`F11` direct shortcuts inside the OSD in favor of the menu/submenu structure, while keeping all in-game emulation hotkeys (`F11`, `PageUp`, `Ctrl+Alt+Del`, `Left Alt + W`, `PrintScreen` / `Left Alt + F1`, `Left Alt + F5`/`F9`).
- Expanded Level 1 host unit tests (`17/17` passing with ASan/UBSan in [`tests/host/test_main.cpp`](tests/host/test_main.cpp)) with `test_screenshot_bmp4_load_roundtrip`.
- Updated [`README.md`](README.md) for the `v0.16` OSD navigation.

## [0.15] - 2026-12-09

### Changed
- **Confined MicroSD Storage to `/sdcard/c64`** ([`main/c64_fabgl_bridge.cpp`](main/c64_fabgl_bridge.cpp), [`main/wifi_fileman.cpp`](main/wifi_fileman.cpp), [`main/wifi_fileman_utils.h`](main/wifi_fileman_utils.h), [`main/savestate.cpp`](main/savestate.cpp)):
  - Automatically creates `/sdcard/c64` on MicroSD mount and confines all C64 emulator I/O inside it—protecting shared/multi-boot root files on `/sdcard`.
  - Moved Save States to `/sdcard/c64/saves/`, Screenshots to `/sdcard/c64/screenshots/`, optional Wi-Fi credentials to `/sdcard/c64/wifi.txt`, and PS/2 recovery file to `/sdcard/c64/ps2.txt`.
  - Rooted the `F12` OSD file browser and the `F6` Wi-Fi Web File Manager at `/sdcard/c64` with full navigation into any subdirectory beneath `/sdcard/c64` and server/UI guards preventing ascent above `/sdcard/c64`.
  - Updated Level 1 path security tests (`test_wifi_fileman_utils_security_and_json`) and documentation ([`README.md`](README.md), [`ROADMAP.md`](ROADMAP.md), [`GEMINI.md`](GEMINI.md)) for `v0.15`.

## [0.14] - 2026-12-08

### Added
- **Pixel-Perfect Screenshots to MicroSD** ([`main/screenshot.h`](main/screenshot.h) / [`main/screenshot.cpp`](main/screenshot.cpp)):
  - Captures the 4-bit `320×200` indexed SRAM framebuffer (`s_packedScanlines`) directly into compact 32,118-byte 4-bpp uncompressed **`.bmp`** images under `/sdcard/screenshots/` (`<game>_0001.bmp` auto-incremented), paired with the full 24-bit RGB888 color table of the active palette (`Colodore`, `Pepto`, `VICE`, `Green CRT`, `Amber CRT`).
  - Triggered via **`F1`** (`F1:Snp`) inside the `F12` OSD menu or **`PrintScreen`** / **`Left Alt + F1`** during emulation, executed safely between frames on `main_task` with zero heap spikes.

### Changed
- Updated [`ROADMAP.md`](ROADMAP.md), [`README.md`](README.md), [`main/CMakeLists.txt`](main/CMakeLists.txt), and Level 1 host tests (`16/16` passing with ASan/UBSan in [`tests/host/test_main.cpp`](tests/host/test_main.cpp)) for `v0.14`.

## [0.13] - 2026-12-08

### Added
- **OSD Video Palettes, `reSID` 6581/8580 Switch, Volume/Mute & Warp Mode** ([`main/c64_palettes.h`](main/c64_palettes.h)):
  - Added 5 live-switchable VIC-II color palettes (**Colodore**, **Pepto**, **VICE**, **Green CRT**, **Amber CRT**) persisted in NVS (`c64cfg/palette`) and configurable inside **`F2` Settings**.
  - Re-enabled `MOS6581` ↔ `MOS8580` chip model switching in [`main/reSID/`](main/reSID/) (combined waveform tables, DC offsets, and Flash-backed 8580 piecewise-linear filter cutoff curve without DRAM bloat), persisted in NVS (`c64cfg/sid_8580`).
  - Added Master Volume (`0%..100%` in 10% steps) and Mute toggle (`c64cfg/aud_vol`, `c64cfg/aud_mute`) applied in [`main/c64_fabgl_bridge.cpp`](main/c64_fabgl_bridge.cpp).
  - Added **Warp / Turbo Mode** (`c64_bridge_is_warp_mode()` / `c64_bridge_set_warp_mode()`), toggled via **`Left Alt + W`** during emulation or inside **`F2` Settings** (lifts the 50.125 Hz PAL frame cap, mutes DAC audio during warp, and yields safely to Core 0 every 8 frames).

### Changed
- Expanded `VIEW_SETTINGS` (`F2`) in [`main/c64_fabgl_bridge.cpp`](main/c64_fabgl_bridge.cpp) to 11 configurable rows covering Video, Audio, Warp, Mouse, Input Mode, Keyboard, VGA, Joystick, and Serial Telemetry.
- Updated [`ROADMAP.md`](ROADMAP.md), [`README.md`](README.md), and Level 1 host tests (`15/15` passing with ASan/UBSan in [`tests/host/test_main.cpp`](tests/host/test_main.cpp)) for `v0.13`.

## [0.12] - 2026-12-08

### Added
- **PS/2 & BLE Mouse Support (Commodore 1351 / Paddle / Joystick)** ([`main/mouse_emu.h`](main/mouse_emu.h) / [`main/mouse_emu.cpp`](main/mouse_emu.cpp)):
  - Polls `fabgl::PS2Controller::mouse()` (both wired PS/2 Port 1 on `GPIO 26/27` and BLE HID mice via FabGL2 v2.0.0) in [`main/c64_fabgl_bridge.cpp`](main/c64_fabgl_bridge.cpp) without impacting ULP/BLE coexistence.
  - Supports 5 selectable modes persisted in NVS (`c64cfg/mouse_mode`): **`OFF`**, **`1351`** (proportional SID `POTX`/`POTY` `$D419`/`$D41A` CD4066-muxed `[64..191]` + CIA1 Port 1 Left=Fire/Right=Up), **`PADDLE`** (clamped analog paddles + Paddle 1/2 fire bits), **`JOY1`**, and **`JOY2`**.
- **Unified Settings Sub-Menu (`F2` in `F12` OSD)**:
  - Added `VIEW_SETTINGS` screen showing Mouse Port 1 mode (and live mouse hardware status), Input Mode (`PS/2` ↔ `BLE`), Keyboard Layout (`IT` ↔ `US`), VGA Timing (`60Hz` ↔ `75Hz`), Joystick Port (`1`/`2`), and Serial `Perf:` log.

### Changed
- Wired `$D419`/`$D41A` SID POT reads in [`main/cpu.cpp`](main/cpu.cpp) and active-low CIA1 mouse/joystick/paddle masks in [`main/c64.cpp`](main/c64.cpp).
- Updated [`ROADMAP.md`](ROADMAP.md), [`README.md`](README.md), [`GEMINI.md`](GEMINI.md), [`main/CMakeLists.txt`](main/CMakeLists.txt), and Level 1 host tests (`14/14` passing with ASan/UBSan) for `v0.12`.

## [0.11] - 2026-12-08

### Added
- **`SAVE` Support to MicroSD & `.D64`/`.D81` Disk Write-Back** ([`main/disk_writer.h`](main/disk_writer.h) / [`main/disk_writer.cpp`](main/disk_writer.cpp)):
  - Wired Kernal **`SAVE` (`$FFD8`)** in [`main/patches.cpp`](main/patches.cpp) and `c64_bridge_kernal_save()` in [`main/c64_fabgl_bridge.cpp`](main/c64_fabgl_bridge.cpp) to save BASIC programs and memory regions directly to MicroSD (`.prg`) when no disk is mounted, or inside mounted `.d64` (1541) / `.d81` (1581) images with full BAM allocation, `@0:` overwrite replacement, directory extension, and immediate PSRAM cache + MicroSD synchronization.
  - Extended Virtual IEC Device 8 with **write channels** (`OPEN ...,W`, `OPEN 1,8,1,...`, `CIOUT`, `CLOSE`), standalone MicroSD `OPEN ...,R` fallback, **`S:` / `S0:`** scratch command, and **`U2` / `UB` / `B-W`** direct sector writes.

### Changed
- Updated [`ROADMAP.md`](ROADMAP.md), [`README.md`](README.md), [`main/CMakeLists.txt`](main/CMakeLists.txt), and Level 1 host tests (`13/13` passing with ASan/UBSan in [`tests/host/test_main.cpp`](tests/host/test_main.cpp)) for `v0.11`.

## [0.10] - 2026-12-08

### Added
- **Save States (Instant Snapshots)** ([`main/savestate.h`](main/savestate.h) / [`main/savestate.cpp`](main/savestate.cpp)):
  - Captures and restores full C64 machine state (~67 KB `.c64s` binary format with IEEE CRC32 integrity verification prior to mutating live RAM): 64 KB main RAM, 1 KB Color RAM, CPU 6510 + PLA banking, VIC-II state + palette LUT sync, CIA1/CIA2 timers & TOD, `reSID` register shadow replay (`AudioPlaySID::getRegs()` / `restoreRegs()`), and active `.crt` bank / EasyFlash RAM state.
  - Added 4 per-game MicroSD snapshot slots under `/sdcard/saves/` via **`F3`** in the `F12` OSD menu (`S`/`Enter` Save, `L` Load, `Del` Delete) plus **`Left Alt + F5`** (Quick Save Slot 1) and **`Left Alt + F9`** (Quick Load Slot 1) during emulation.
  - Synchronized save/load requests safely onto `main_task` via `c64_bridge_service_state_ops()` between frames.

### Changed
- Updated [`ROADMAP.md`](ROADMAP.md), [`README.md`](README.md), [`main/CMakeLists.txt`](main/CMakeLists.txt), and Level 1 host tests ([`tests/host/test_main.cpp`](tests/host/test_main.cpp)) for `v0.10`.

## [0.9] - 2026-12-08

### Added
- **C64 Wireless Mode (Bluetooth LE Keyboard & Mouse)** via **FabGL2 v2.0.0** `fabgl::BLEHIDHost` ([`main/c64_fabgl_bridge.cpp`](main/c64_fabgl_bridge.cpp)):
  - Toggle input mode between wired **PS/2** (default) and **BLE Wireless** using **`F4`** inside the `F12` OSD menu (persisted in NVS under `c64cfg/ble_in`, triggers an automatic reboot to cleanly reconfigure the ULP PS/2 vs. virtual BLE ports).
  - Live connected BLE HID device counter (`F4:In:BLE(n)` / `F4:BLE(n)`) and **`F5` (`Unpair`)** inside the OSD menu calling `BLEHIDHost::forgetDevices()` (supports Just Works pairing and persistent NVS bonding).
  - Frees unused Bluetooth controller/host memory via `esp_bt_mem_release(ESP_BT_MODE_BTDM)` automatically when booting in PS/2 mode.
  - Added dual failsafe PS/2 recovery before BLE init: hold **`BOOT` (`GPIO 0`)** at power-on or place an empty `/sdcard/ps2.txt` file on MicroSD (auto-deleted after reverting).
  - Configured Core-0 BLE-only NimBLE with PSRAM allocations (`CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL=y`), low-speed IRAM savings (`CONFIG_BT_NIMBLE_LOW_SPEED_MODE=y`), and Wi-Fi/BLE SW coexistence (`CONFIG_ESP_COEX_SW_COEXIST_ENABLE=y`) in [`sdkconfig.defaults`](sdkconfig.defaults).

### Changed
- Resized [`partitions.csv`](partitions.csv) (`factory` expanded from `0x100000` to `0x1E0000` (~1.875 MB); `ota_0` shifted to `0x1F0000` with size `0x200000` / 2 MB) while preserving `nvs` and `otadata` offsets to retain existing settings and Wi-Fi credentials.
- Updated [`main/CMakeLists.txt`](main/CMakeLists.txt) (`bt` component requirement), [`ROADMAP.md`](ROADMAP.md), [`README.md`](README.md), and [`GEMINI.md`](GEMINI.md) for `v0.9`.
- Optimized static internal memory budget for BLE + Wi-Fi coexistence: moved read-only C64 ROM tables ([`main/roms.cpp`](main/roms.cpp)) to Flash `.rodata` (+20 KB DRAM) and the 6510 execution loop ([`main/cpu.cpp`](main/cpu.cpp)) to Flash `-O2` (+16 KB IRAM), while keeping VIC-II (`vic.cpp`), `reSID` (`sid.cc`), and Core-1 `drawScanlineISR` in IRAM.

## [0.8.1] - 2026-11-29

### Fixed
- **VIC-II Sprite Collisions & Top-Border Sequencer** ([`main/vic.cpp`](main/vic.cpp)), hardware-verified on *Airwolf* (`.crt`):
  - Replaced single-sprite ID tracking in `spriteLine[]` with an 8-bit multi-sprite occupancy mask (`SPRITENUM`) and preserved sprite-to-background priority (`MDP`) separately so overlapping sprites no longer hide collisions or corruption behind other sprites.
  - Aligned sprite Y range checks across top/bottom borders (`r < 47 || r > LASTDISPLAYLINE - 1`) to match active raster lines.
  - Kept the VIC-II sequencer (`vc += 40`), character/bitmap fetch, and `$D01F` sprite-to-foreground collision latching active behind `borderFlag` (lines `48..50` and active non-idle frames), resolving missing ceiling/top-border collisions.
  - Made `$D01E` and `$D01F` collision registers strictly read-only on CPU writes (reads continue to clear them).

## [0.8] - 2026-11-29

### Added
- **On-Demand Wi-Fi Web File Manager** ([`main/wifi_fileman.h`](main/wifi_fileman.h) / [`main/wifi_fileman.cpp`](main/wifi_fileman.cpp)), toggled via **`F6`** inside the `F12` OSD menu and completely stopped whenever returning to C64 emulation (`F12` / `Esc` / `F6`):
  - **SoftAP & Home Wi-Fi STA**: Automatically connects to saved home Wi-Fi credentials from NVS (`c64wifi`) or `/sdcard/wifi.txt` with a 10-second fallback to SoftAP (`C64-VGA32` / `commodore64`, `192.168.4.1`); **`F5`** forces SoftAP immediately.
  - **Self-contained Web UI** (`esp_http_server`, Core 0 only): Browse `/sdcard`, multi-file drag-and-drop uploads with progress bar, downloads, folder creation, renaming, deletion, and in-browser Wi-Fi credential setup—without removing the MicroSD card from the LEGO case.
  - Live VGA OSD status screen showing active mode, SSID, password/URL, and last SD action.
- Added Core-0 Wi-Fi/lwIP Kconfig defaults in [`sdkconfig.defaults`](sdkconfig.defaults) (IRAM optimizations off, PSRAM Wi-Fi/lwIP buffers, WPA3/Enterprise trimmed, and global `-Os` optimization with `-O2` preserved on `main/` to fit cleanly inside the 1 MB `factory` partition).

### Changed
- Updated `README.md`, `GEMINI.md`, and `ROADMAP.md` for `v0.8`.

## [0.7] - 2026-11-29

### Added
- Commodore 64 **`.CRT` cartridge** engine ([`main/cartridge.h`](main/cartridge.h) / [`main/cartridge.cpp`](main/cartridge.cpp)) backed by 8 KB PSRAM banks (up to 1 MB / 128 banks) and zero-overhead CPU fast-path banking (`cpu.rdFastLimit` / `cpu.wrFastSpan` in [`main/cpu.cpp`](main/cpu.cpp), [`main/pla.cpp`](main/pla.cpp), and Ultimax VIC-II ROMH charset/bitmap mapping in [`main/vic.cpp`](main/vic.cpp)).
- Supported `.CRT` hardware mappers: **Generic / Normal** (`0`: 8 KB, 16 KB, Ultimax), **Simons' BASIC** (`4`), **Ocean Type 1** (`5`: up to 512 KB), **C64GS / System 3** (`15`), **Dinamic** (`17`), **Magic Desk** (`19`: up to 1 MB), and **EasyFlash** (`32`: up to 1 MB + 256 B I/O2 SRAM + Ultimax boot mode).
- **`[EJECT CRT]`** entry and **`F7`** shortcut inside the `F12` OSD menu to cleanly unload the active cartridge and cold-reset to C64 BASIC.
- Commodore 64 **`.T64` tape container** support across the `F12` OSD browser (`[T64]` view with entry load addresses and sizes), instant PRG staging/autoload, and Kernal `LOAD` (`$FFD5`) lookups.

### Changed
- Updated `README.md`, `GEMINI.md`, and `ROADMAP.md` for `v0.7` (`.CRT` and `.T64` support).

## [0.6] - 2026-11-28

### Added
- Thread-safe PSRAM disk image cache (`s_diskCacheData`, mutex-protected, up to 1 MB) for the currently mounted `.d64` (~175 KB) or `.d81` (~800 KB) image: loads the image once sequentially in 16 KB chunks on mount and serves all subsequent directory scans, PRG autoloads, Kernal `LOAD`s, IEC file opens, `LOAD"$",8`, and `U1`/`B-R` sector reads directly from PSRAM via `memcpy`, with automatic cleanup on image switch or standalone `.prg` load and automatic SD fallback (hardware-verified near-instant multi-file loading on *Turrican II* `.d81`).

### Changed
- Updated `README.md` and `GEMINI.md` to document the PSRAM disk image cache.

## [0.5] - 2026-11-28

### Added
- Commodore 1581 `.d81` (800 KB, 80 tracks × 40 sectors) disk image support across the `F12` OSD browser (`[D81]`, up to 320 entries in PSRAM), instant PRG autoload, Kernal `LOAD` (`$FFD5`), and Virtual IEC Device 8 (`OPEN`/`CHKIN`/`CHRIN`/`CLOSE`, `LOAD"$",8` using `T40/S0` header and `T40/S1`+`T40/S2` BAM free blocks, `U1`/`B-R` direct sector reads, and `73,COPYRIGHT CBM DOS V10 1581,00,00` on `UI`/`UJ`; hardware-verified on *Turrican II* `.d81` at locked `50.1 fps`).
- `F8` toggle inside the `F12` OSD menu for 5-second serial `Perf:` telemetry (OFF by default, persisted in NVS under `"perf_log"`).

### Changed
- Updated `README.md` and `GEMINI.md` to document `.d81` disk image support and the `F8` OSD `Perf:` toggle.

## [0.4] - 2026-11-28

### Fixed
- Implemented 6502/6510 Read-Modify-Write (RMW) I/O dummy writes (`$D000..$DFFF`) across official (`ASL`/`LSR`/`ROL`/`ROR`/`INC`/`DEC`) and undocumented (`SLO`/`RLA`/`SRE`/`RRA`/`DCP`/`ISB`) instructions so VIC-II raster IRQ acknowledgments via `DEC $D019` / `ASL $D019` / `LSR $D019` / `INC $D019` clear `$D019` instead of triggering infinite VIC-II IRQ storms (hardware-verified on *Turrican II* intro & title bitmap screen).
- Fixed 6510 I/O port DDR (`$00`) pull-up handling when updating `cpu.plaMode` on writes to `$00` and `$01`.
- Fixed undocumented 6502 opcodes `0x1C` (3-byte `NOP abs,X` with page-cross cycle) and `0xEB` (`USBC #imm` without corrupting its immediate operand byte).
- Fixed VIC-II sprite rendering and priority/collision in `mode1` (multicolor text `c & 0x02` bit-pair check), `mode2` (hires bitmap sprite shift alignment and cell background color `bgcol`), and `mode4` (ECM background-priority sprite pixel).
- Fixed CIA1 & CIA2 Timer A/B HI (`$DC05/$DC07`, `$DD05/$DD07`) writes to reload the full 16-bit latch when the timer is stopped.

## [0.3] - 2026-11-28

### Added
- Virtual 1541 IEC Device 8 Kernal traps (`TALK`/`LISTEN`/`SECOND`/`TKSA`/`TKATN`/`CIOUT`/`UNTLK`/`UNLSN`/`ACPTR`) supporting `OPEN`/`CHKIN`/`CHRIN`/`CLOSE` on `.d64` files (`PRG`/`SEQ`/`USR`), direct sector buffers (`#`/`#n`), synthesized BASIC directory listings (`LOAD"$",8` and `OPEN` `"$"`), and channel 15 DOS commands (`U1`/`UA`/`B-R`, `B-P`, `I`/`I0`, `UI`/`UJ`, error status channel, and fastloader `M-W`/`M-E` warning logs) backed by PSRAM channel buffers.

### Fixed
- Fixed multi-file `.d64` Kernal `LOAD` (`$FFD5`): exit via `$F5A9` (`CLC; LDX $AE; LDY $AF; RTS`) instead of `$F12B`, update `$90` (`STATUS = $40`), `$C3/$C4`, and `$AE/$AF`, respect secondary address `SA=0` vs `SA!=0` and `VERIFY` (`A!=0`), parse CBM DOS filenames (`@`, `0:`/`1:`/`:`, `,P`/`,S`/`,U`, `?`/`*` wildcards, shifted PETSCII `$C1..$DA`), and skip SD fallback when a `.d64` is mounted.
- Fixed CIA1/CIA2 `$DC0D`/`$DD0D` ICR bit-7 release when disabling IRQ/NMI mask bits (`STA $DC0D` with bit 7 cleared) and cleared pending `$DC0D` flags in `patchLOAD()` to match Kernal `ACPTR`, eliminating infinite CIA1 IRQ storms in games with custom raster IRQs (verified on multi-part *Karateka* `.d64`).
- Fixed CIA2 `$DD00`/`$DD02` (`DDRA`) open-collector IEC loopback and VIC-II bank switching via `$DD02`.
- Fixed VIC-II `$D019`/`$D01A` IRQ bit-7 maintenance, vertical border opening when `DEN=1` is written on `firstLine` (`$33`/`$37`), and exact 312-line PAL raster wrap (`0..311`).

## [0.2] - 2026-11-28

### Changed
- Moved hot C64 emulator state (`cpu`, `playSID`) and C64 ROMs (`rom_basic`, `rom_kernal`, `rom_characters`) into zero-wait-state internal DRAM (`DRAM_ATTR` / `.dram0.bss`).
- Rewrote the 6502 CPU core (`main/cpu.cpp`) as a compact IRAM-resident computed-goto interpreter (`DRAM_ATTR` dispatch table) with inline PLA banking (`cpu.plaMode`) and fast-path CIA timer clocking (`cia_clock_fast`), shrinking `cpu_clock` to ~14 KB IRAM and eliminating SPI Flash cache thrashing.
- Placed VIC-II and raster hot paths (`vic_do`, `mode0..mode4`, `oneRasterLine`, `c64_bridge_commit_line`) in IRAM, batched badline CIA clocking (`cia_clockt(40)`), added 8-pixel empty-sprite fast paths across `mode0..mode4` (including ECM `mode4`) with horizontal sprite-span `[spriteMinX, spriteMaxX]` tracking, and removed redundant identity palette lookups.
- Optimized `reSID`: moved `SID::clock`, `SID::clock_fast`, and `SID::output` into IRAM, disabled the 16 kHz external RC filter (above Nyquist at `22050 Hz`), and added a zero-state filter short-circuit plus a no-sync oscillator fast path.
- Hardware-verified locked `50.1 fps` PAL emulation on LilyGO TTGO VGA32 (`~12–14 ms/frame`, `sid ~1.7 ms/f`) even with 8 active sprites in `mode1`/`mode4`.

### Added
- 5-second serial `Perf:` telemetry (`fps`, average/max emulation ms/frame, SID ms/frame, VIC graphics mode, and `$D015` sprite enable mask).

### Fixed
- Fixed sprite shift-loop bounds (`spriteData` masking/early exit) and padded `spriteLine` (`SPRITE_MAX_X + 48`) to prevent right-edge X-expanded sprite overruns.
- Fixed CIA1/CIA2 timer underflow wraparound when clocked in multi-cycle batches.

## [0.1] - 2026-11-28

### Added
- Ported Commodore 64 emulator (MCUME / Teensy64 + reSID) to pure ESP-IDF v6.x (CMake) and FabGL2 for LilyGO TTGO VGA32 (`ESP32-PICO-D4`, 4 MB Flash, PSRAM).
- Flicker-free VGA output via `fabgl::VGADirectController` (`QVGA_320x240_60Hz` with `320x200` active viewport by default, toggleable to `VGA_320x200_75Hz` with `F10` in OSD and persisted in NVS).
- Isolated dual-core architecture dedicating `CPU1` to `VGADirectController::ISRHandler` (4 scanlines/callback, zero PSRAM reads in ISR via internal SRAM 4-bit nibble scanline buffer + RGB222 pair LUT) while running C64 emulation, reSID, PS/2, SD SPI, and DAC DMA on `CPU0`.
- PS/2 keyboard support via `fabgl::PS2Controller` (ULP FSM) with Italian (`IT`) layout by default (toggleable `IT`/`US` with `F9` in OSD and persisted in NVS), complete C64 8×8 matrix translation, and Joystick Port 2 emulation on Arrow keys + Ctrl.
- `F12` OSD file selector for `.prg` files and `.d64` disk images on MicroSD (`/sdcard`), with cold-reset PRG injection after `READY.` and Kernal `LOAD` trap (`device 8` / `device 1`).
- Mono `22050 Hz` continuous DAC audio output strictly on `GPIO 25` (`DAC_CHANNEL_MASK_CH0`, `DAC_DIGI_CLK_SRC_DEFAULT`).
- Custom 4 MB multi-boot-compatible partition table (`nvs`, `otadata`, `factory` 1 MB, `ota_0` ~2.87 MB) and ESP32 rev `v1.0` PSRAM cache workaround (`CONFIG_SPIRAM_CACHE_WORKAROUND=y`).
- Project version tracking (`version.txt`, runtime boot banner, and OSD header) and `README.md`.
