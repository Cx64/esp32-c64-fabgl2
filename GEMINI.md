# GEMINI.md — Vincoli Hardware e Architetturali (`esp32-c64-fabgl2`)

Questo progetto implementa l'emulatore Commodore 64 (basato sul core MCUME / Teensy64 + reSID) per la scheda **LilyGO TTGO VGA32** su **ESP-IDF v6.x** nativo (CMake) utilizzando **FabGL2**.

## Vincoli Hardware Tassativi — LilyGO TTGO VGA32

1. **MCU e Memoria**
   - **SoC**: `ESP32-PICO-D4` (Dual-Core Xtensa LX6 @ 240 MHz)
   - **Flash**: `4 MB` (`CONFIG_ESPTOOLPY_FLASHSIZE_4MB=y`)
   - **PSRAM & DRAM**: PSRAM abilitata (`CONFIG_SPIRAM=y`, `CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y`, `CONFIG_SPIRAM_CACHE_WORKAROUND=y` per compatibilità con `ESP32-PICO-D4` rev `v1.0` in modalità cache `even/odd` su entrambi i core) per ospitare i buffer `.bss` grandi/cold (`s_entries`, `s_pendingPrgData`) e l'heap esteso; lo stato hot di emulazione (`cpu` + `playSID`, ~66.5 KB) risiede invece in DRAM interna a zero wait-state per garantire 50 Hz PAL pieni anche con 8 sprite attivi.

2. **Framework e Build System**
   - **ESP-IDF v6.x puro (CMake)** (`cmake_minimum_required(VERSION 3.22)`).
   - **Zero dipendenze Arduino**: vietato qualsiasi riferimento ad `Arduino.h`, `Wire`, `SD`, `SPI` Arduino o vecchi HAL ESP-IDF v3 (`component.mk`, `esp_event_loop.h`).

3. **Video VGA (`fabgl::VGADirectController`)**
   - **Controller**: `fabgl::VGADirectController` a risoluzione attiva **`320x200`** (`QVGA_320x240_60Hz` con viewport `320x200` a 60 Hz di default, commutabile da OSD con `F10` su `VGA_320x200_75Hz`).
   - **Isolamento Core 1**: `CPU1` è dedicato esclusivamente all'ISR `VGADirectController::ISRHandler` (`ETS_I2S1_INTR_SOURCE`, 4 scanline per callback), mentre `app_main`, emulazione 6510/VIC-II/SID, SD SPI e DAC DMA girano su `CPU0` (`CONFIG_ESP_MAIN_TASK_AFFINITY_CPU0=y`) per azzerare il jitter verticale.
   - **Pinout VGA64 standard TTGO VGA32**:
     - Red (MSB, LSB): `GPIO 22`, `GPIO 21`
     - Green (MSB, LSB): `GPIO 19`, `GPIO 18`
     - Blue (MSB, LSB): `GPIO 5`, `GPIO 4`
     - HSync, VSync: `GPIO 23`, `GPIO 15`
   - **Architettura di rendering**: rendering **scanline-by-scanline** in `IRAM_ATTR` da buffer indicizzato compatto a 4 bit (160 byte/riga in SRAM interna, zero accessi PSRAM nell'ISR) tramite LUT **RGB222** a coppie di pixel pre-calcolata con `createRawPixel()`, **senza allocare un framebuffer completo RGB222 in DRAM interna**.

4. **Input PS/2 (`fabgl::PS2Controller`)**
   - **Configurazione**: `fabgl::PS2Controller` inizializzato con `fabgl::PS2Preset::KeyboardPort0_MousePort1` e layout **`fabgl::ItalianLayout` (`IT`)** di default (commutabile `IT`/`US` da OSD con `F9`).
   - **Pinout PS/2 TTGO VGA32** (gestito dal coprocessore ULP FSM, `CONFIG_ULP_COPROC_ENABLED=y`, `CONFIG_ULP_COPROC_RESERVE_MEM=4096`):
     - Porta 0 (Tastiera): `CLK = GPIO 33`, `DATA = GPIO 32`
     - Porta 1 (Mouse): `CLK = GPIO 26`, `DATA = GPIO 27`
   - **Mappatura Emulatore**:
     - Matrice tastiera C64 8x8 completa con traduzione simboli layout italiano (`Shift`, `AltGr`, lettere accentate, `LAlt + Frecce` per i tasti cursore C64).
     - **Joystick Porta 2** emulato su tasti **Frecce direzionali** + **Ctrl** (Fuoco).
     - Tasto **`F12`**: apertura/chiusura menu OSD per selezione e caricamento file `.prg` e `.d64` da `/sdcard`.

5. **Audio (`driver/dac_continuous.h`)**
   - **Uscita Mono esclusiva su `GPIO 25`**: canale `DAC_CHANNEL_MASK_CH0` tramite il driver ufficiale ESP-IDF v6 `driver/dac_continuous.h` a **`22050 Hz`** (sintesi SID tramite `reSID`).
   - **DIVIETO ASSOLUTO su `GPIO 26`**: `GPIO 26` (`DAC_CHAN_1`) è fisicamente collegato alla linea `CLK` della porta PS/2 Mouse sulla TTGO VGA32 e **NON deve mai essere toccato dal DAC**.
   - **DIVIETO API legacy**: non usare mai `driver/i2s.h` legacy né `i2s_set_dac_mode`. Usare `DAC_DIGI_CLK_SRC_DEFAULT` per non interferire con l'APLL usato dal pixel clock VGA di FabGL2.

6. **Storage MicroSD (`esp_vfs_fat_sdspi_mount`)**
   - Filesystem FAT32 montato su `/sdcard` tramite bus SPI (`SPI2_HOST`) e `esp_vfs_fat_sdspi_mount`.
   - **Pinout SPI MicroSD TTGO VGA32**:
     - `MOSI = GPIO 12`
     - `MISO = GPIO 2` (con pull-up abilitato)
     - `CLK  = GPIO 14`
     - `CS   = GPIO 13`

7. **Tabella delle Partizioni (`partitions.csv`)**
   - Layout custom per Flash da **4 MB**, compatibile con bootloader multi-boot da SD:
     - `nvs` (`data`, `nvs`): `0x9000`, `0x5000` (20 KB)
     - `otadata` (`data`, `ota`): `0xe000`, `0x2000` (8 KB)
     - `factory` (`app`, `factory`): offset `0x10000`, dimensione `1M` (`0x100000`)
     - `ota_0` (`app`, `ota_0`): offset `0x110000`, dimensione `0x2E0000` (~2.87 MB)
