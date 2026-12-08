# GEMINI.md — Hardware and Architectural Constraints (`esp32-c64-fabgl2`)

This project implements the Commodore 64 emulator (based on the MCUME / Teensy64 + reSID core) for the **LilyGO TTGO VGA32** board on native **ESP-IDF v6.x** (CMake) using **FabGL2**.

## Strict Hardware Constraints — LilyGO TTGO VGA32

1. **MCU & Memory**
   - **SoC**: `ESP32-PICO-D4` (Dual-Core Xtensa LX6 @ 240 MHz)
   - **Flash**: `4 MB` (`CONFIG_ESPTOOLPY_FLASHSIZE_4MB=y`)
   - **PSRAM & DRAM**: PSRAM enabled (`CONFIG_SPIRAM=y`, `CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y`, `CONFIG_SPIRAM_CACHE_WORKAROUND=y` for `ESP32-PICO-D4` rev `v1.0` compatibility in dual-core `even/odd` cache mode) to hold large/cold `.bss` buffers (`s_entries`, `s_pendingPrgData`), the mounted `.d64`/`.d81` disk image cache (`s_diskCacheData`), and extended heap; hot emulation state (`cpu` + `playSID`, ~66.5 KB) resides in zero-wait-state internal DRAM to guarantee full 50 Hz PAL even with 8 active sprites.

2. **Framework & Build System**
   - **Pure ESP-IDF v6.x (CMake)** (`cmake_minimum_required(VERSION 3.22)`).
   - **Zero Arduino dependencies**: no references to `Arduino.h`, `Wire`, Arduino `SD`/`SPI`, or legacy ESP-IDF v3 HALs (`component.mk`, `esp_event_loop.h`).

3. **VGA Video (`fabgl::VGADirectController`)**
   - **Controller**: `fabgl::VGADirectController` at active resolution **`320x200`** (`QVGA_320x240_60Hz` with a `320x200` viewport at 60 Hz by default, switchable from OSD via `F10` to `VGA_320x200_75Hz`).
   - **Core 1 Isolation**: `CPU1` is dedicated exclusively to `VGADirectController::ISRHandler` (`ETS_I2S1_INTR_SOURCE`, 4 scanlines per callback), while `app_main`, 6510/VIC-II/SID emulation, SD SPI, and DAC DMA run on `CPU0` (`CONFIG_ESP_MAIN_TASK_AFFINITY_CPU0=y`) to eliminate vertical jitter.
   - **Standard TTGO VGA32 VGA64 Pinout**:
     - Red (MSB, LSB): `GPIO 22`, `GPIO 21`
     - Green (MSB, LSB): `GPIO 19`, `GPIO 18`
     - Blue (MSB, LSB): `GPIO 5`, `GPIO 4`
     - HSync, VSync: `GPIO 23`, `GPIO 15`
   - **Rendering Architecture**: **scanline-by-scanline** rendering in `IRAM_ATTR` from a compact 4-bit indexed buffer (160 bytes/line in internal SRAM, zero PSRAM accesses inside the ISR) via an **RGB222** pixel-pair LUT precomputed with `createRawPixel()`, **without allocating a full RGB222 framebuffer in internal DRAM**.

4. **PS/2 & C64 Wireless Input (`fabgl::PS2Controller` / `fabgl::BLEHIDHost`)**
   - **Configuration**: `fabgl::PS2Controller` initialized with `fabgl::PS2Preset::KeyboardPort0_MousePort1` and **`fabgl::ItalianLayout` (`IT`)** by default (toggleable `IT`/`US` from OSD via `F9`). Defaults to wired PS/2 via the ULP FSM coprocessor (`CONFIG_ULP_COPROC_ENABLED=y`, `CONFIG_ULP_COPROC_RESERVE_MEM=4096`) and releases unused BT memory via `esp_bt_mem_release(ESP_BT_MODE_BTDM)`; can be switched via **`F4`** in the `F12` OSD (persisted in NVS `c64cfg/ble_in`, reboots cleanly) to **C64 Wireless Mode** using FabGL2 v2.0.0's NimBLE Core-0 `BLEHIDHost` (`F5` clears bonded devices; holding `BOOT`/`GPIO 0` at boot or placing `/sdcard/c64/ps2.txt` reverts to PS/2).
   - **TTGO VGA32 PS/2 Pinout** (ULP FSM mode):
     - Port 0 (Keyboard): `CLK = GPIO 33`, `DATA = GPIO 32`
     - Port 1 (Mouse): `CLK = GPIO 26`, `DATA = GPIO 27`
   - **Emulator Mapping**:
     - Full C64 8x8 keyboard matrix with Italian layout symbol translation (`Shift`, `AltGr`, accented keys, `LAlt + Arrows` for C64 cursor keys).
     - **Joystick Port 2** mapped to **Arrow keys** + **Ctrl** (Fire).
     - **Port 1 Mouse (PS/2 & BLE)**: Selectable in `F12 -> F2 Settings` (`OFF` / `1351` via SID `$D419`/`$D41A` + CIA1 Port 1 buttons / `PADDLE` / `JOY1` / `JOY2`, persisted in NVS `c64cfg/mouse_mode`).
     - **`F12` key**: open/close OSD menu for browsing/loading `.prg`, `.d64`, `.d81`, `.t64`, `.crt` inside `/sdcard/c64` (`F1` saves screenshot; `F2` opens Settings; `F3` Save States; `F4` toggles `PS/2` ↔ `BLE`; `F5` clears BLE bonds in BLE mode; `F6` toggles Core-0 Wi-Fi Web File Manager; `F7` / `[EJECT CRT]` unloads cartridge).

5. **Audio (`driver/dac_continuous.h`)**
   - **Mono Output exclusively on `GPIO 25`**: channel `DAC_CHANNEL_MASK_CH0` via the official ESP-IDF v6 `driver/dac_continuous.h` driver at **`22050 Hz`** (SID synthesis via `reSID`).
   - **STRICT PROHIBITION on `GPIO 26`**: `GPIO 26` (`DAC_CHAN_1`) is physically wired to the PS/2 Mouse `CLK` line on the TTGO VGA32 and **must NEVER be touched by the DAC**.
   - **LEGACY API PROHIBITION**: never use legacy `driver/i2s.h` or `i2s_set_dac_mode`. Use `DAC_DIGI_CLK_SRC_DEFAULT` to avoid interfering with the APLL used by FabGL2's VGA pixel clock.

6. **MicroSD Storage (`esp_vfs_fat_sdspi_mount`)**
   - FAT32 filesystem mounted at `/sdcard` via SPI bus (`SPI2_HOST`) and `esp_vfs_fat_sdspi_mount`, with all emulator reads, writes, save states (`/sdcard/c64/saves/`), screenshots (`/sdcard/c64/screenshots/`), Web File Manager access, and config/recovery files strictly confined inside `/sdcard/c64` (auto-created on mount).
   - **TTGO VGA32 MicroSD SPI Pinout**:
     - `MOSI = GPIO 12`
     - `MISO = GPIO 2` (with pull-up enabled)
     - `CLK  = GPIO 14`
     - `CS   = GPIO 13`

7. **Partition Table (`partitions.csv`)**
   - Custom **4 MB** Flash layout, compatible with SD multi-boot bootloaders:
     - `nvs` (`data`, `nvs`): `0x9000`, `0x5000` (20 KB)
     - `otadata` (`data`, `ota`): `0xe000`, `0x2000` (8 KB)
     - `factory` (`app`, `factory`): offset `0x10000`, size `0x1E0000` (~1.875 MB)
     - `ota_0` (`app`, `ota_0`): offset `0x1F0000`, size `0x200000` (2 MB)
