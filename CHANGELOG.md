# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and firmware versioning is tracked in [`version.txt`](version.txt).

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
