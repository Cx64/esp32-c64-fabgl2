# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and firmware versioning is tracked in [`version.txt`](version.txt).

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
