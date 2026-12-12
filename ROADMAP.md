# Roadmap

Planned and candidate enhancements for **esp32-c64-fabgl2** on the **LilyGO TTGO VGA32** (`ESP32-PICO-D4`, PSRAM, MicroSD, VGA, PS/2, and GPIO 25 DAC).

---

### 1. ~~Cartridge (`.CRT`) & Tape Container (`.T64`) Support~~ *(Implemented in v0.7)*
- **`.CRT` Cartridges**: Leverages PLA/CPU fast-path banking and PSRAM to support **Generic** (8 KB / 16 KB / Ultimax), **Simons' BASIC**, **Ocean Type 1** (up to 512 KB), **C64GS**, **Dinamic**, **Magic Desk**, and **EasyFlash** (up to 1 MB) `.crt` cartridges, with `F7` / `[EJECT CRT]` ejection.
- **`.T64` Tape Containers**: `.t64` directory parsing, instant PRG staging, and Kernal `LOAD` lookups directly in the `F12` OSD browser.

### 2. ~~Save States (Instant Snapshots)~~ *(Implemented in v0.10)*
- Captures and restores the full C64 machine state (~67 KB with IEEE CRC32 validation: 64 KB main RAM, 1 KB Color RAM, MOS 6510/PLA registers, VIC-II state, CIA1/CIA2 timers/TOD, `reSID` register shadow, and cartridge bank/EasyFlash RAM) under `/sdcard/c64/saves/`.
- Accessible via **`F3`** inside the `F12` OSD menu (4 per-game slots: Save, Load, Delete) and **`LAlt + F5`** / **`LAlt + F9`** Quick Save / Quick Load hotkeys during emulation.

### 3. ~~`SAVE` Support to MicroSD (and `.D64` / `.D81` Write-Back)~~ *(Implemented in v0.11)*
- Extended Virtual IEC Device 8 & Kernal traps with **`SAVE` (`$FFD8`)**, sequential/program write channels (`OPEN ...,W` / `CIOUT` / `CLOSE`), `S:` / `S0:` scratch, and `U2` / `B-W` block write commands.
- Automatically writes `.prg` / `.seq` / `.usr` files either back into the mounted `.d64` / `.d81` disk image (with full 1541/1581 BAM allocation, `@0:` overwrite, directory expansion, and immediate PSRAM + MicroSD sync) or directly as standalone files in the active MicroSD folder.

### 4. ~~PS/2 Mouse Support (Commodore 1351 / Paddle / Joystick)~~ *(Implemented in v0.12)*
- Uses the reserved **PS/2 Port 1 (Mouse)** on `GPIO 26/27` (kept free by routing DAC audio strictly to `GPIO 25`) as well as **BLE Wireless Mice** via `FabGL2 v2.0.0`.
- Emulates a proportional **Commodore 1351** mouse via SID `POTX`/`POTY` (`$D419`/`$D41A`, 7-bit modulo-128 offset-by-64) + Left/Right buttons on Control Port 1, **Analog Paddles**, and **Digital Joystick Mouse** (`JOY1`/`JOY2`), persisted in NVS (`c64cfg/mouse_mode`) and configurable via **`F2`** Settings in the `F12` OSD.

### 5. ~~OSD Video Palettes, SID Model Switch & Warp Mode~~ *(Implemented in v0.13)*
- **VIC-II Video Palettes** (persisted in NVS `c64cfg/palette`, applied live via `F2` Settings): **Colodore**, **Pepto**, **VICE**, **Green CRT**, and **Amber CRT** (quantized cleanly for RGB222 VGA).
- **`reSID` Chip Toggle & Audio Controls** (persisted in NVS `c64cfg/sid_8580`, `aud_vol`, `aud_mute`): live switch between **`MOS6581`** and **`MOS8580`** (combined waveforms, DC offsets, and 8580 filter curve), plus **`0..100%`** master volume and mute.
- **Warp / Turbo Mode**: lifts the 50.125 Hz PAL frame cap cleanly (pausing audio pacing and yielding safely to Core 0 watchdog), toggled via **`Left Alt + W`** during emulation or inside **`F2` Settings**.

### 6. ~~Pixel-Perfect Screenshots to MicroSD~~ *(Implemented in v0.14)*
- Dumps the 4-bit `320×200` indexed SRAM framebuffer directly into pixel-perfect 4-bpp uncompressed `.bmp` files (32,118 bytes with the active palette's 24-bit RGB888 table) under `/sdcard/c64/screenshots/` (`<game>_0001.bmp`).
- Triggered via **`F1`** inside the `F12` OSD menu or **`PrintScreen`** / **`Left Alt + F1`** during emulation with zero heap allocation spikes.

### 7. ~~On-Demand Wi-Fi Web File Manager~~ *(Implemented in v0.8)*
- Wi-Fi AP/STA HTTP file manager toggled via `F6` inside the `F12` OSD—and **completely stopped during emulation** so Wi-Fi imposes zero CPU, IRAM, or audio/VGA timing overhead.
- Supports home Wi-Fi STA credentials (NVS `c64wifi` or `/sdcard/c64/wifi.txt`) with 10-second fallback to SoftAP (`C64-VGA32` / `commodore64` at `http://192.168.4.1`), multi-file drag-and-drop uploads, downloads, rename, mkdir, and delete without removing the card from the LEGO enclosure.

### 8. ~~C64 Wireless Mode (Bluetooth LE Keyboard & Mouse)~~ *(Implemented in v0.9)*
- Uses **FabGL2 v2.0.0** `BLEHIDHost` (NimBLE BLE-only host & controller pinned to Core 0, PSRAM dynamic allocations, Just Works pairing, persistent NVS bonding) to map Bluetooth LE HID keyboards and mice onto `PS2Controller`'s virtual ports.
- Toggled between **PS/2** and **BLE Wireless** via **`F4`** inside the `F12` OSD menu (persisted in NVS `c64cfg/ble_in` and applied cleanly across reboot), with **`F5`** (`Unpair`) calling `BLEHIDHost::forgetDevices()`, a live connected-device counter in the OSD, automatic `esp_bt_mem_release(ESP_BT_MODE_BTDM)` when running in PS/2 mode, and failsafe PS/2 recovery via holding `BOOT` (`GPIO 0`) at power-on or creating `/sdcard/c64/ps2.txt`.

### 9. ~~Bluetooth Gamepad Support (BLE HID)~~ *(Implemented in v0.18)*
- Added wireless BLE HID gamepad support (Microsoft Xbox One firmware 5.x and generic BLE HOGP gamepads) via **FabGL2** `BLEHIDHost` and [`main/gamepad_emu.cpp`](main/gamepad_emu.cpp), mapping D-Pad + Left Stick (deadzone), `A`/`B` Fire, `Y` Up/Jump, `X` Space, `View` Joystick Swap, and `Menu` (`F12` OSD + full OSD navigation).
- Runs within the existing 2-connection / 4-bond NimBLE internal-DRAM budget alongside `reSID` on Core 1 and the Wi-Fi Web File Manager.
