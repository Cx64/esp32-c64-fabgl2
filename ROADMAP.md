# Roadmap

Planned and candidate enhancements for **esp32-c64-fabgl2** on the **LilyGO TTGO VGA32** (`ESP32-PICO-D4`, PSRAM, MicroSD, VGA, PS/2, and GPIO 25 DAC).

---

### 1. Cartridge (`.CRT`) & Tape Container (`.T64`) Support
- **`.CRT` Cartridges**: Leverage the existing PLA hooks (`r_crtL` / `r_crtH` in [`main/pla.cpp`](main/pla.cpp)) and PSRAM to support popular cartridge mappers—including **Normal 8/16 KB**, **Magic Desk**, **Ocean**, and **EasyFlash** (up to 1 MB)—enabling instant-boot cartridges and modern multi-load releases with zero fastloader overhead.
- **`.T64` Tape Containers**: Add `.t64` directory parsing and program loading directly in the `F12` OSD browser.

### 2. Save States (Instant Snapshots)
- Capture and restore the full machine state (~70–80 KB: 64 KB main RAM, 1 KB Color RAM, and MOS 6510, VIC-II, CIA1, CIA2, SID, and PLA registers) to MicroSD slots stored alongside each game.
- Accessible via dedicated hotkeys (e.g., Quick Save / Quick Load) and the `F12` OSD menu.

### 3. `SAVE` Support to MicroSD (and `.D64` / `.D81` Write-Back)
- Extend the Virtual IEC Device 8 Kernal traps with **`SAVE`** (and write channels) to save BASIC programs or game high scores as `.prg` files on MicroSD.
- Optionally support sector write-back and flushing to mounted `.d64` / `.d81` disk images.

### 4. PS/2 Mouse Support (Commodore 1351 / Paddle / Joystick)
- Utilize the already-reserved **PS/2 Port 1 (Mouse)** on `GPIO 26/27` (kept free by routing DAC audio to `GPIO 25`) via `FabGL2` ULP support.
- Emulate a proportional **Commodore 1351** mouse via SID `POTX`/`POTY` (`$D419`/`$D41A`) for GEOS and mouse-driven games, with optional paddle or digital joystick emulation modes.

### 5. OSD Video Palettes, SID Model Switch & Warp Mode
- **VIC-II Video Palettes** (persisted in NVS): Select between multiple color palettes such as **Colodore**, **Pepto**, **VICE**, and **Monochrome Green / Amber** for a classic phosphor monitor look.
- **`reSID` Chip Toggle & Audio Controls**: Switch between **`MOS6581`** and **`MOS8580`** SID filter/chip models, plus master volume and mute controls in the `F12` OSD.
- **Warp / Turbo Mode**: Temporarily lift the 50.125 Hz PAL frame cap to speed up decrunching, slow disk reads, or long BASIC computations.

### 6. Pixel-Perfect Screenshots to MicroSD
- Dump the 4-bit `320×200` indexed SRAM framebuffer directly into pixel-perfect `.bmp` (or `.png`) files under `/sdcard/screenshots/` via a dedicated hotkey or `F12` OSD action, with minimal memory and CPU overhead.

### 7. On-Demand Wi-Fi Web File Manager
- Optional Wi-Fi AP/STA HTTP file manager toggleable from the `F12` OSD—and kept **completely disabled during emulation** so Wi-Fi imposes zero CPU, IRAM, or audio/VGA timing overhead.
- Lets you upload, rename, and organize `.prg`, `.d64`, `.d81`, and `.crt` files on MicroSD from any PC or smartphone browser without removing the card from the LEGO enclosure.

### 8. Bluetooth Gamepad Support (BLE / Classic)
- Add wireless gamepad support (e.g., 8BitDo or standard BLE HID controllers) mapped to C64 Joystick Ports 1 & 2.
- Requires profiling the ESP32 Bluetooth stack's internal DRAM/IRAM footprint alongside PSRAM, VGA DMA, and `reSID` budgets.
