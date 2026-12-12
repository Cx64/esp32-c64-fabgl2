#include "c64_fabgl_bridge.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_app_desc.h"
#include "esp_bt.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "driver/gpio.h"
#include "driver/spi_common.h"
#include "driver/sdspi_host.h"
#include "driver/dac_continuous.h"
#include "sdmmc_cmd.h"

#include "fabgl.h"
#include "dispdrivers/vgadirectcontroller.h"
#include "comdrivers/ps2controller.h"
#include "comdrivers/blehidhost.h"
#include "devdrivers/keyboard.h"
#include "devdrivers/kbdlayouts.h"
#include "devdrivers/mouse.h"

extern "C" {
#include "emuapi.h"
}
#include "c64.h"
#include "cartridge.h"
#include "mouse_emu.h"
#include "gamepad_emu.h"
#include "savestate.h"
#include "screenshot.h"
#include "wifi_fileman.h"
#include "c64_media_utils.h"
#include "disk_writer.h"
#include "c64_palettes.h"
#include "kbd_layouts.h"

static const char * TAG = "c64_bridge";

/* =========================================================================
 * Pinout LilyGO TTGO VGA32 (ESP32-PICO-D4)
 * ========================================================================= */
#define SD_PIN_MOSI   GPIO_NUM_12
#define SD_PIN_MISO   GPIO_NUM_2
#define SD_PIN_CLK    GPIO_NUM_14
#define SD_PIN_CS     GPIO_NUM_13

/* =========================================================================
 * Video State — NO full RGB222 framebuffer in internal DRAM!
 * - Core 1 is 100% dedicated to VGADirectController::ISRHandler (zero user
 *   tasks, zero SPI/DAC interrupts, and zero PSRAM accesses inside ISR).
 * - Completed VIC-II lines are packed to 4-bit color indices (160 B/line,
 *   32,000 B total in internal SRAM) and expanded 4 scanlines per ISR via
 *   the precomputed 16-bit RGB222 pair LUT in internal DRAM.
 * ========================================================================= */
static fabgl::VGADirectController s_vgaController(false); // manual run() after LUT prefill
static fabgl::PS2Controller       s_ps2Controller;

static constexpr int SCANLINES_PER_CB  = 4; // m_linesCount = 8 (divides 200, power of 2, ~254 us ISR period)
static constexpr int C64_PACKED_STRIDE = C64_VGA_WIDTH / 2; // 160 bytes/line (2 pixels/byte)
static constexpr int OSD_COLS          = 40;
static constexpr int OSD_ROWS          = 25;

DRAM_ATTR alignas(4) static uint8_t s_vicScratchLine[C64_VGA_WIDTH + 16];
DRAM_ATTR static uint8_t *          s_packedScanlines = nullptr;
DRAM_ATTR static uint8_t            s_c64RawPalette[16];
DRAM_ATTR static uint16_t           s_c64PairLUT[256];
DRAM_ATTR static uint8_t            s_osdFont[256 * 8];
DRAM_ATTR static uint8_t            s_osdChars[OSD_ROWS * OSD_COLS];
DRAM_ATTR static uint8_t            s_osdColors[OSD_ROWS * OSD_COLS]; // (bg << 4) | fg
DRAM_ATTR static volatile bool      s_osdVisible    = false;
DRAM_ATTR static volatile bool      s_previewActive = false;

static uint8_t s_kbdLayout     = C64_KBD_IT; // Default: Italian keyboard layout (see kbd_layouts.h)
static bool s_use60HzVga       = true;  // Default: QVGA_320x240_60Hz (320x200 viewport); false = VGA_320x200_75Hz
static bool s_perfLogEnabled   = false; // Default: OFF (toggle via F8 in OSD, persisted in NVS)
static bool s_useBleInput      = false; // Default: PS/2 (toggle via F4 in OSD, persisted in NVS)
static int  s_lastBleConnCount = -1;    // Track connected BLE HID devices for live OSD refresh
static bool s_lastBleGamepadConn = false; // Track connected BLE Gamepad for live OSD refresh
static uint8_t       s_videoPalette   = C64_PAL_COLODORE;
static bool          s_sidModel8580   = false;
static uint8_t       s_audioVolumePct = 100;
static bool          s_audioMuted     = false;
static volatile bool s_warpMode       = false;

static uint8_t s_paletteRGB222[16][3];

/* =========================================================================
 * Storage & OSD File Browser (.prg and .d64 support)
 * ========================================================================= */
static constexpr const char * C64_SD_ROOT = "/sdcard/c64";

static sdmmc_card_t * s_sdCard    = nullptr;
static bool           s_sdMounted = false;
static bool           s_spiBusInit = false;
static char           s_romsDir[128] = "/sdcard/c64";
static char           s_curDir[256]  = "/sdcard/c64";
static char           s_mountedD64[256] = "";
static char           s_mountedT64[256] = "";
static char           s_selectedFile[128] = "";

/* PSRAM Disk Image Cache for mounted .d64 / .d81 images */
static constexpr uint32_t MAX_DISK_CACHE_BYTES = 1024u * 1024u;
static SemaphoreHandle_t  s_diskCacheMutex     = nullptr;
static uint8_t *          s_diskCacheData      = nullptr;
static uint32_t           s_diskCacheSize      = 0;
static char               s_diskCachePath[256] = "";

enum EntryKind : uint8_t {
    ENTRY_PARENT_DIR = 0,
    ENTRY_CRT_EJECT  = 1,
    ENTRY_DIR        = 2,
    ENTRY_PRG_FILE   = 3,
    ENTRY_D64_FILE   = 4,
    ENTRY_D64_PRG    = 5,
    ENTRY_D81_FILE   = 6,
    ENTRY_T64_FILE   = 7,
    ENTRY_T64_PRG    = 8,
    ENTRY_CRT_FILE   = 9,
};

enum BrowserView : uint8_t {
    VIEW_MAIN_MENU          = 0,
    VIEW_SD_DIR             = 1,
    VIEW_DISK               = 2,
    VIEW_T64                = 3,
    VIEW_STATES             = 4,
    VIEW_SCREENSHOT         = 5,
    VIEW_SCREENSHOT_PREVIEW = 6,
    VIEW_CONFIG             = 7,
    VIEW_WIFI               = 8,
    VIEW_BLUETOOTH          = 9,
    VIEW_SYSTEM             = 10,
};

struct BrowserEntry {
    char      name[64];
    char      disp[38];
    EntryKind kind;
    uint8_t   d64Track;
    uint8_t   d64Sector;
    uint16_t  blocks;
    uint16_t  t64LoadAddr;
    uint32_t  t64Offset;
    uint32_t  t64Len;
};

struct SnapEntry {
    char     name[64];
    uint32_t size;
};

static constexpr int MAX_BROWSER_ENTRIES = 320;
static constexpr int MAX_SNAP_ENTRIES    = 128;
EXT_RAM_BSS_ATTR static BrowserEntry s_entries[MAX_BROWSER_ENTRIES];
EXT_RAM_BSS_ATTR static SnapEntry    s_snapFiles[MAX_SNAP_ENTRIES];
static int         s_entryCount  = 0;
static int         s_selIndex    = 0;
static int         s_topIndex    = 0;
static BrowserView s_browserView = VIEW_MAIN_MENU;
static uint32_t    s_wifiLastRev = 0;
static char        s_statusMsg[41] = "UP/DN:Move | ENTER:Open | F12:Close";

/* Pending PRG RAM injection buffer in PSRAM */
EXT_RAM_BSS_ATTR static uint8_t s_pendingPrgData[65536];
static uint16_t      s_pendingPrgLoadAddr = 0;
static uint32_t      s_pendingPrgLen      = 0;
static volatile bool s_hasPendingPrg      = false;
static int           s_bootWaitFrames     = 0;

/* =========================================================================
 * Input State — C64 8x8 Keyboard Matrix & Joystick Port 2
 * ========================================================================= */
static uint8_t       s_kbdMatrixPAtoPB[8] = {0};
static uint16_t      s_joyMask            = 0;
static volatile bool s_restoreNmiPending  = false;
static volatile bool s_coldResetPending   = false;
static bool          s_prevF12Down        = false;
static bool          s_prevF11Down        = false;
static bool          s_prevPgUpDown       = false;
static bool          s_prevCtrlAltDel     = false;
static bool          s_prevQuickSave      = false;
static bool          s_prevQuickLoad      = false;
static bool          s_prevWarpToggle     = false;
static bool          s_prevScreenshot     = false;

static int           s_stateSlot          = 0;
static bool          s_stateActionMode    = false;
static int           s_stateActionIdx     = 0; // 0=Load, 1=Save, 2=Delete, 3=Back
static volatile int  s_stateReqOp         = 0; // 0=none, 1=save, 2=load, 3=delete, 4=screenshot, 5=osd_screenshot
static volatile int  s_stateReqSlot       = 1;
static volatile bool s_stateReqCloseOsd   = false;
static volatile bool s_stateUiDirty       = false;
static uint8_t       s_mouseMode          = C64_MOUSE_OFF;

static int           s_mainMenuIdx        = 0;
static int           s_settingsIdx        = 0;
static bool          s_vgaConfirmActive   = false;
static bool          s_vgaPrev60Hz        = true;
static int64_t       s_vgaConfirmDeadlineUs = 0;
static int           s_vgaLastSecShown    = -1;

static int           s_wifiMenuIdx        = 0;
static int           s_btMenuIdx          = 0;
static bool          s_btConfirmSwitch    = false;
static int           s_sysMenuIdx         = 0;
static bool          s_sysConfirmReboot   = false;

static int           s_snapCount          = 0;
static int           s_snapSelIdx         = 0; // 0=Capture Now, 1..s_snapCount=BMP files
static int           s_snapTopIdx         = 0;
static int           s_previewIdx         = 0;
static uint8_t *     s_previewBackup      = nullptr;

/* =========================================================================
 * Audio State — DAC Continuous Mono on GPIO 25 ONLY
 * ========================================================================= */
static dac_continuous_handle_t s_dacHandle  = nullptr;
static bool                    s_dacStarted = false;
static uint8_t                 s_dacConvBuf[1024];
static uint32_t                s_sidUsAccum = 0;

/* =========================================================================
 * NVS Preferences (Keyboard Layout IT/US & VGA 75Hz/60Hz)
 * ========================================================================= */
static void load_preferences(void)
{
    nvs_handle_t h;
    if (nvs_open("c64cfg", NVS_READONLY, &h) == ESP_OK) {
        uint8_t kbdMap    = C64_KBD_COUNT;
        uint8_t kbdIt     = 1;
        uint8_t vgaHz     = 60;
        uint8_t perfLog   = 0;
        uint8_t bleIn     = 0;
        uint8_t mouseMode = C64_MOUSE_OFF;
        uint8_t palette   = C64_PAL_COLODORE;
        uint8_t sid8580   = 0;
        uint8_t audVol    = 100;
        uint8_t audMute   = 0;
        if (nvs_get_u8(h, "kbd_map", &kbdMap) == ESP_OK && kbdMap < C64_KBD_COUNT) {
            s_kbdLayout = kbdMap;
        } else if (nvs_get_u8(h, "kbd_it", &kbdIt) == ESP_OK) {
            s_kbdLayout = c64_kbd_layout_from_legacy(kbdIt != 0);
        }
        if (nvs_get_u8(h, "vga_hz", &vgaHz) == ESP_OK) {
            s_use60HzVga = (vgaHz != 75);
        }
        if (nvs_get_u8(h, "perf_log", &perfLog) == ESP_OK) {
            s_perfLogEnabled = (perfLog != 0);
        }
        if (nvs_get_u8(h, "ble_in", &bleIn) == ESP_OK) {
            s_useBleInput = (bleIn != 0);
        }
        if (nvs_get_u8(h, "mouse_mode", &mouseMode) == ESP_OK && mouseMode < C64_MOUSE_MODE_COUNT) {
            s_mouseMode = mouseMode;
        }
        if (nvs_get_u8(h, "palette", &palette) == ESP_OK && palette < C64_PAL_COUNT) {
            s_videoPalette = palette;
        }
        if (nvs_get_u8(h, "sid_8580", &sid8580) == ESP_OK) {
            s_sidModel8580 = (sid8580 != 0);
        }
        if (nvs_get_u8(h, "aud_vol", &audVol) == ESP_OK && audVol <= 100) {
            s_audioVolumePct = audVol;
        }
        if (nvs_get_u8(h, "aud_mute", &audMute) == ESP_OK) {
            s_audioMuted = (audMute != 0);
        }
        nvs_close(h);
    }
    mouse_emu_set_mode(static_cast<C64MouseMode>(s_mouseMode));
    c64_set_sid_model(s_sidModel8580);
}

static void save_preferences(void)
{
    nvs_handle_t h;
    if (nvs_open("c64cfg", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "kbd_map", s_kbdLayout);
        nvs_set_u8(h, "kbd_it", (s_kbdLayout == C64_KBD_IT) ? 1 : 0);
        nvs_set_u8(h, "vga_hz", s_use60HzVga ? 60 : 75);
        nvs_set_u8(h, "perf_log", s_perfLogEnabled ? 1 : 0);
        nvs_set_u8(h, "ble_in", s_useBleInput ? 1 : 0);
        nvs_set_u8(h, "mouse_mode", s_mouseMode);
        nvs_set_u8(h, "palette", s_videoPalette);
        nvs_set_u8(h, "sid_8580", s_sidModel8580 ? 1 : 0);
        nvs_set_u8(h, "aud_vol", s_audioVolumePct);
        nvs_set_u8(h, "aud_mute", s_audioMuted ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
}

/* =========================================================================
 * Palette LUT & Core-1 Isolated VGADirectController Setup
 * ========================================================================= */
static void rebuild_palette_luts(void)
{
    for (int i = 0; i < 16; ++i) {
        s_c64RawPalette[i] = s_vgaController.createRawPixel(
            fabgl::RGB222(s_paletteRGB222[i][0], s_paletteRGB222[i][1], s_paletteRGB222[i][2])
        );
    }
    for (int b = 0; b < 256; ++b) {
        const uint16_t lo = s_c64RawPalette[b & 0x0F];
        const uint16_t hi = s_c64RawPalette[(b >> 4) & 0x0F];
        s_c64PairLUT[b]   = (uint16_t)(lo | (hi << 8));
    }
}

static void apply_video_palette(uint8_t palId, bool updateHardware)
{
    const uint8_t p = (palId < C64_PAL_COUNT) ? palId : (uint8_t)C64_PAL_COLODORE;
    for (int i = 0; i < 16; ++i) {
        c64_palette_get_rgb222(p, (uint8_t)i,
                               &s_paletteRGB222[i][0],
                               &s_paletteRGB222[i][1],
                               &s_paletteRGB222[i][2]);
    }
    if (updateHardware) {
        rebuild_palette_luts();
    }
}

static void apply_preview_palette_from_rgb888(const uint8_t palRgb888[16][3])
{
    int matchedPal = -1;
    for (int p = 0; p < C64_PAL_COUNT; ++p) {
        bool match = true;
        for (int c = 0; c < 16; ++c) {
            uint8_t r8 = 0, g8 = 0, b8 = 0;
            c64_palette_get_rgb888((uint8_t)p, (uint8_t)c, &r8, &g8, &b8);
            if (r8 != palRgb888[c][0] || g8 != palRgb888[c][1] || b8 != palRgb888[c][2]) {
                match = false;
                break;
            }
        }
        if (match) {
            matchedPal = p;
            break;
        }
    }

    for (int i = 0; i < 16; ++i) {
        uint8_t r2, g2, b2;
        if (matchedPal >= 0) {
            c64_palette_get_rgb222((uint8_t)matchedPal, (uint8_t)i, &r2, &g2, &b2);
        } else {
            r2 = (uint8_t)((palRgb888[i][0] * 3u + 127u) / 255u);
            g2 = (uint8_t)((palRgb888[i][1] * 3u + 127u) / 255u);
            b2 = (uint8_t)((palRgb888[i][2] * 3u + 127u) / 255u);
        }
        s_c64RawPalette[i] = s_vgaController.createRawPixel(fabgl::RGB222(r2, g2, b2));
    }
    for (int b = 0; b < 256; ++b) {
        const uint16_t lo = s_c64RawPalette[b & 0x0F];
        const uint16_t hi = s_c64RawPalette[(b >> 4) & 0x0F];
        s_c64PairLUT[b]   = (uint16_t)(lo | (hi << 8));
    }
}

struct VgaModeApplyCtx {
    bool              use60Hz;
    SemaphoreHandle_t doneSem;
};

static void vga_mode_worker_task(void * arg)
{
    VgaModeApplyCtx * ctx = static_cast<VgaModeApplyCtx *>(arg);
    if (ctx->use60Hz) {
        /* Standard 60 Hz 524-line VGA timing with centered 320x200 active viewport */
        s_vgaController.setResolution(QVGA_320x240_60Hz, C64_VGA_WIDTH, C64_VGA_HEIGHT);
    } else {
        /* Standard FabGL2 DirectVGA 320x200@75Hz fullscreen timing */
        s_vgaController.setResolution(VGA_320x200_75Hz);
    }

    rebuild_palette_luts();

    for (int i = 0; i < SCANLINES_PER_CB * 2; ++i) {
        volatile uint8_t * lb = s_vgaController.getDefaultScanlineBuffer(i);
        if (lb) {
            memset((void *)lb, s_c64RawPalette[6], C64_VGA_WIDTH);
        }
    }

    s_vgaController.run();
    xSemaphoreGive(ctx->doneSem);
    vTaskDelete(nullptr);
}

static void apply_vga_mode_on_core1(bool use60Hz)
{
    SemaphoreHandle_t sem = xSemaphoreCreateBinary();
    if (!sem) {
        return;
    }
    VgaModeApplyCtx ctx = { use60Hz, sem };
    /* Execute setResolution/end/run on Core 1 where ETS_I2S1_INTR_SOURCE is pinned */
    xTaskCreatePinnedToCore(vga_mode_worker_task, "vga_mode_cfg", 4096, &ctx, 5, nullptr, 1);
    xSemaphoreTake(sem, portMAX_DELAY);
    vSemaphoreDelete(sem);
}

/* =========================================================================
 * IRAM Scanline Renderer (VGADirectController Callback on Dedicated Core 1)
 * Zero PSRAM accesses: reads only internal SRAM/DRAM!
 * ========================================================================= */
static void IRAM_ATTR drawScanlineISR(void * arg, uint8_t * dest, int scanLine)
{
    (void)arg;
    const uint8_t * lut = s_c64RawPalette;

    if (s_osdVisible && !s_previewActive) {
        for (int line = 0; line < SCANLINES_PER_CB; ++line) {
            const int y = scanLine + line;
            if (y < C64_VGA_HEIGHT) {
                const int textRow  = y >> 3;
                const int glyphRow = y & 7;
                const uint8_t * rowChars  = &s_osdChars[textRow * OSD_COLS];
                const uint8_t * rowColors = &s_osdColors[textRow * OSD_COLS];
                uint8_t * rowDest = dest + line * C64_VGA_WIDTH;

                for (int col = 0; col < OSD_COLS; ++col) {
                    const uint8_t ch   = rowChars[col];
                    const uint8_t attr = rowColors[col];
                    const uint8_t fg   = lut[attr & 0x0F];
                    const uint8_t bg   = lut[(attr >> 4) & 0x0F];
                    const uint8_t bits = s_osdFont[(ch << 3) + glyphRow];

                    /* VGA_PIXELINROW(row, x) == row[x ^ 2] */
                    rowDest[0] = (bits & 0x20) ? fg : bg;
                    rowDest[1] = (bits & 0x10) ? fg : bg;
                    rowDest[2] = (bits & 0x80) ? fg : bg;
                    rowDest[3] = (bits & 0x40) ? fg : bg;
                    rowDest[4] = (bits & 0x02) ? fg : bg;
                    rowDest[5] = (bits & 0x01) ? fg : bg;
                    rowDest[6] = (bits & 0x08) ? fg : bg;
                    rowDest[7] = (bits & 0x04) ? fg : bg;
                    rowDest += 8;
                }
            }
        }
        return;
    }

    const uint8_t *  packedBase = s_packedScanlines;
    const uint16_t * pairLut    = s_c64PairLUT;
    if (!packedBase) {
        return;
    }

    for (int line = 0; line < SCANLINES_PER_CB; ++line) {
        const int y = scanLine + line;
        if (y < C64_VGA_HEIGHT) {
            const uint16_t * src16  = reinterpret_cast<const uint16_t *>(packedBase + y * C64_PACKED_STRIDE);
            uint32_t *       dest32 = reinterpret_cast<uint32_t *>(dest + line * C64_VGA_WIDTH);

            for (int i = 0; i < (C64_VGA_WIDTH / 4); ++i) {
                const uint16_t packed2 = src16[i];
                const uint32_t pair01  = pairLut[packed2 & 0xFFu];
                const uint32_t pair23  = pairLut[packed2 >> 8];
                /* Little-endian 32-bit pack matching dest[x ^ 2] */
                dest32[i] = pair23 | (pair01 << 16);
            }
        }
    }
}

/* =========================================================================
 * OSD Text Helpers
 * ========================================================================= */
static void osd_clear(uint8_t fg, uint8_t bg)
{
    memset(s_osdChars, ' ', sizeof(s_osdChars));
    memset(s_osdColors, (uint8_t)((bg << 4) | (fg & 0x0F)), sizeof(s_osdColors));
}

static void osd_print(int col, int row, const char * text, uint8_t fg, uint8_t bg)
{
    if (row < 0 || row >= OSD_ROWS || !text) {
        return;
    }
    const uint8_t attr = (uint8_t)((bg << 4) | (fg & 0x0F));
    while (*text && col < OSD_COLS) {
        if (col >= 0) {
            s_osdChars[row * OSD_COLS + col]  = (uint8_t)*text;
            s_osdColors[row * OSD_COLS + col] = attr;
        }
        ++col;
        ++text;
    }
}

static void osd_fill_row(int row, char ch, uint8_t fg, uint8_t bg)
{
    if (row < 0 || row >= OSD_ROWS) {
        return;
    }
    const uint8_t attr = (uint8_t)((bg << 4) | (fg & 0x0F));
    for (int c = 0; c < OSD_COLS; ++c) {
        s_osdChars[row * OSD_COLS + c]  = (uint8_t)ch;
        s_osdColors[row * OSD_COLS + c] = attr;
    }
}

/* =========================================================================
 * MicroSD FAT32 Mount (/sdcard on MOSI=12, MISO=2, CLK=14, CS=13)
 * ========================================================================= */
static bool mount_sdcard(void)
{
    if (s_sdMounted) {
        return true;
    }

    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SPI2_HOST;
    host.max_freq_khz = 16000;

    if (!s_spiBusInit) {
        spi_bus_config_t bus_cfg = {};
        bus_cfg.mosi_io_num     = SD_PIN_MOSI;
        bus_cfg.miso_io_num     = SD_PIN_MISO;
        bus_cfg.sclk_io_num     = SD_PIN_CLK;
        bus_cfg.quadwp_io_num   = -1;
        bus_cfg.quadhd_io_num   = -1;
        bus_cfg.data4_io_num    = -1;
        bus_cfg.data5_io_num    = -1;
        bus_cfg.data6_io_num    = -1;
        bus_cfg.data7_io_num    = -1;
        bus_cfg.max_transfer_sz = 4096;

        esp_err_t bus_err = spi_bus_initialize((spi_host_device_t)host.slot, &bus_cfg, SPI_DMA_CH_AUTO);
        if (bus_err != ESP_OK && bus_err != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "spi_bus_initialize failed: %s", esp_err_to_name(bus_err));
            return false;
        }
        s_spiBusInit = true;
    }

    gpio_pullup_en(SD_PIN_MISO);

    sdspi_device_config_t slot_config = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot_config.gpio_cs = SD_PIN_CS;
    slot_config.host_id = (spi_host_device_t)host.slot;

    esp_vfs_fat_sdmmc_mount_config_t mount_config = {};
    mount_config.format_if_mount_failed = false;
    mount_config.max_files              = 5;
    mount_config.allocation_unit_size   = 16 * 1024;

    esp_err_t ret = esp_vfs_fat_sdspi_mount("/sdcard", &host, &slot_config, &mount_config, &s_sdCard);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "SD mount on /sdcard failed (%s) — continuing without SD", esp_err_to_name(ret));
        s_sdMounted = false;
        return false;
    }

    s_sdMounted = true;
    struct stat st;
    if (stat(C64_SD_ROOT, &st) != 0) {
        mkdir(C64_SD_ROOT, 0775);
    }
    snprintf(s_romsDir, sizeof(s_romsDir), "%s", C64_SD_ROOT);
    snprintf(s_curDir, sizeof(s_curDir), "%s", C64_SD_ROOT);
    ESP_LOGI(TAG, "MicroSD mounted at /sdcard (root: %s)", s_curDir);
    return true;
}

static void ascend_sd_cur_dir(void)
{
    if (strcmp(s_curDir, C64_SD_ROOT) == 0) {
        return;
    }
    char * slash = strrchr(s_curDir, '/');
    if (slash && slash > s_curDir) {
        *slash = '\0';
        const size_t rootLen = strlen(C64_SD_ROOT);
        if (strncmp(s_curDir, C64_SD_ROOT, rootLen) != 0) {
            snprintf(s_curDir, sizeof(s_curDir), "%s", C64_SD_ROOT);
        }
    } else {
        snprintf(s_curDir, sizeof(s_curDir), "%s", C64_SD_ROOT);
    }
}

/* =========================================================================
 * D64 (1541) & D81 (1581) Disk Image Helpers
 * ========================================================================= */
static bool has_ext_ci(const char * name, const char * ext)
{
    return c64_has_ext_ci(name, ext);
}

static inline bool disk_is_d81(const char * path)
{
    return c64_disk_is_d81(path);
}

static long disk_track_sector_offset(bool isD81, uint8_t track, uint8_t sector)
{
    return c64_disk_track_sector_offset(isD81, track, sector);
}

static void disk_cache_clear(void)
{
    if (s_diskCacheMutex) {
        xSemaphoreTake(s_diskCacheMutex, portMAX_DELAY);
    }
    if (s_diskCacheData) {
        free(s_diskCacheData);
        s_diskCacheData = nullptr;
    }
    s_diskCacheSize    = 0;
    s_diskCachePath[0] = '\0';
    if (s_diskCacheMutex) {
        xSemaphoreGive(s_diskCacheMutex);
    }
}

static bool disk_cache_ensure(const char * path)
{
    if (!path || path[0] == '\0') {
        return false;
    }

    if (s_diskCacheMutex) {
        xSemaphoreTake(s_diskCacheMutex, portMAX_DELAY);
    }
    const bool hit = (s_diskCacheData != nullptr && strcmp(s_diskCachePath, path) == 0);
    if (s_diskCacheMutex) {
        xSemaphoreGive(s_diskCacheMutex);
    }
    if (hit) {
        return true;
    }

    FILE * f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }
    const long fsz = ftell(f);
    if (fsz <= 0 || (uint32_t)fsz > MAX_DISK_CACHE_BYTES || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return false;
    }

    /* Free previous cached image first so two full .d81 buffers never coexist */
    disk_cache_clear();

    uint8_t * buf = static_cast<uint8_t *>(
        heap_caps_malloc((size_t)fsz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
    );
    if (!buf) {
        fclose(f);
        return false;
    }

    const int64_t t0 = esp_timer_get_time();
    size_t totalRead = 0;
    while (totalRead < (size_t)fsz) {
        size_t chunk = (size_t)fsz - totalRead;
        if (chunk > 16384u) {
            chunk = 16384u;
        }
        const size_t n = fread(buf + totalRead, 1, chunk, f);
        if (n == 0) {
            break;
        }
        totalRead += n;
    }
    fclose(f);

    if (totalRead != (size_t)fsz) {
        free(buf);
        return false;
    }

    if (s_diskCacheMutex) {
        xSemaphoreTake(s_diskCacheMutex, portMAX_DELAY);
    }
    if (s_diskCacheData) {
        free(s_diskCacheData);
    }
    s_diskCacheData = buf;
    s_diskCacheSize = (uint32_t)fsz;
    snprintf(s_diskCachePath, sizeof(s_diskCachePath), "%s", path);
    if (s_diskCacheMutex) {
        xSemaphoreGive(s_diskCacheMutex);
    }

    ESP_LOGI(TAG, "Cached %s in PSRAM: %u bytes in %u ms",
             disk_is_d81(path) ? "D81" : "D64",
             (unsigned)fsz,
             (unsigned)((esp_timer_get_time() - t0) / 1000));
    return true;
}

static bool disk_read_sector(const char * path, bool isD81, uint8_t track, uint8_t sector, uint8_t out256[256])
{
    if (!path || path[0] == '\0') {
        return false;
    }
    const long ofs = disk_track_sector_offset(isD81, track, sector);
    if (ofs < 0) {
        return false;
    }

    disk_cache_ensure(path);

    bool ok = false;
    if (s_diskCacheMutex) {
        xSemaphoreTake(s_diskCacheMutex, portMAX_DELAY);
    }
    if (s_diskCacheData && strcmp(s_diskCachePath, path) == 0 && ((uint32_t)ofs + 256u) <= s_diskCacheSize) {
        memcpy(out256, s_diskCacheData + (uint32_t)ofs, 256);
        ok = true;
    }
    if (s_diskCacheMutex) {
        xSemaphoreGive(s_diskCacheMutex);
    }
    if (ok) {
        return true;
    }

    FILE * f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    ok = (fseek(f, ofs, SEEK_SET) == 0 && fread(out256, 1, 256, f) == 256);
    fclose(f);
    return ok;
}

struct BridgeDiskIoCtx {
    const char * path;
    bool         isD81;
    FILE *       fp;
};

static bool rw_disk_read_cb(void * ctx, uint8_t track, uint8_t sector, uint8_t out256[256])
{
    BridgeDiskIoCtx * c = static_cast<BridgeDiskIoCtx *>(ctx);
    if (!c || !c->path || !out256) {
        return false;
    }
    const long ofs = disk_track_sector_offset(c->isD81, track, sector);
    if (ofs < 0) {
        return false;
    }
    bool hit = false;
    if (s_diskCacheMutex) {
        xSemaphoreTake(s_diskCacheMutex, portMAX_DELAY);
    }
    if (s_diskCacheData && strcmp(s_diskCachePath, c->path) == 0 && ((uint32_t)ofs + 256u) <= s_diskCacheSize) {
        memcpy(out256, s_diskCacheData + (uint32_t)ofs, 256);
        hit = true;
    }
    if (s_diskCacheMutex) {
        xSemaphoreGive(s_diskCacheMutex);
    }
    if (hit) {
        return true;
    }
    if (!c->fp) {
        return false;
    }
    fflush(c->fp);
    return (fseek(c->fp, ofs, SEEK_SET) == 0 && fread(out256, 1, 256, c->fp) == 256);
}

static bool rw_disk_write_cb(void * ctx, uint8_t track, uint8_t sector, const uint8_t in256[256])
{
    BridgeDiskIoCtx * c = static_cast<BridgeDiskIoCtx *>(ctx);
    if (!c || !c->path || !c->fp || !in256) {
        return false;
    }
    const long ofs = disk_track_sector_offset(c->isD81, track, sector);
    if (ofs < 0) {
        return false;
    }
    if (fseek(c->fp, ofs, SEEK_SET) != 0 || fwrite(in256, 1, 256, c->fp) != 256 || fflush(c->fp) != 0) {
        return false;
    }
    if (s_diskCacheMutex) {
        xSemaphoreTake(s_diskCacheMutex, portMAX_DELAY);
    }
    if (s_diskCacheData && strcmp(s_diskCachePath, c->path) == 0 && ((uint32_t)ofs + 256u) <= s_diskCacheSize) {
        memcpy(s_diskCacheData + (uint32_t)ofs, in256, 256);
    }
    if (s_diskCacheMutex) {
        xSemaphoreGive(s_diskCacheMutex);
    }
    return true;
}

static bool disk_write_sector(const char * path, bool isD81, uint8_t track, uint8_t sector, const uint8_t in256[256])
{
    if (!path || path[0] == '\0' || !in256) {
        return false;
    }
    const long ofs = disk_track_sector_offset(isD81, track, sector);
    if (ofs < 0) {
        return false;
    }
    FILE * f = fopen(path, "r+b");
    if (!f) {
        return false;
    }
    const bool ok = (fseek(f, ofs, SEEK_SET) == 0 && fwrite(in256, 1, 256, f) == 256 && fflush(f) == 0);
    fclose(f);
    if (ok) {
        if (s_diskCacheMutex) {
            xSemaphoreTake(s_diskCacheMutex, portMAX_DELAY);
        }
        if (s_diskCacheData && strcmp(s_diskCachePath, path) == 0 && ((uint32_t)ofs + 256u) <= s_diskCacheSize) {
            memcpy(s_diskCacheData + (uint32_t)ofs, in256, 256);
        }
        if (s_diskCacheMutex) {
            xSemaphoreGive(s_diskCacheMutex);
        }
    }
    return ok;
}

static void disk_dir_start(const char * path, bool isD81, uint8_t * outT, uint8_t * outS)
{
    if (!isD81) {
        *outT = 18;
        *outS = 1;
        return;
    }
    *outT = 40;
    *outS = 3;
    uint8_t hdr[256];
    if (disk_read_sector(path, true, 40, 0, hdr)) {
        if (hdr[0] >= 1 && hdr[0] <= 80 && hdr[1] < 40) {
            *outT = hdr[0];
            *outS = hdr[1];
        }
    }
}

static int compare_entries(const void * a, const void * b)
{
    const BrowserEntry * ea = static_cast<const BrowserEntry *>(a);
    const BrowserEntry * eb = static_cast<const BrowserEntry *>(b);
    if (ea->kind == ENTRY_PARENT_DIR) return -1;
    if (eb->kind == ENTRY_PARENT_DIR) return 1;
    if (ea->kind == ENTRY_CRT_EJECT) return -1;
    if (eb->kind == ENTRY_CRT_EJECT) return 1;
    const bool aDir = (ea->kind == ENTRY_DIR);
    const bool bDir = (eb->kind == ENTRY_DIR);
    if (aDir != bDir) return aDir ? -1 : 1;
    return strcasecmp(ea->name, eb->name);
}

static void scan_d64_image(const char * d64path)
{
    c64_bridge_iec_reset();
    s_entryCount = 0;
    s_selIndex   = 0;
    s_topIndex   = 0;

    const bool   isD81   = disk_is_d81(d64path);
    const char * diskTag = isD81 ? "D81" : "D64";

    BrowserEntry & up = s_entries[s_entryCount++];
    snprintf(up.name, sizeof(up.name), "..");
    snprintf(up.disp, sizeof(up.disp), "[..] Back to SD directory");
    up.kind = ENTRY_PARENT_DIR;
    up.d64Track = 0;
    up.d64Sector = 0;
    up.blocks = 0;

    if (!disk_cache_ensure(d64path)) {
        FILE * probe = fopen(d64path, "rb");
        if (!probe) {
            snprintf(s_statusMsg, sizeof(s_statusMsg), "Error opening %s", diskTag);
            return;
        }
        fclose(probe);
    }

    uint8_t track  = 0;
    uint8_t sector = 0;
    disk_dir_start(d64path, isD81, &track, &sector);
    uint8_t secBuf[256];
    int     guard  = 0;

    while (track != 0 && guard < 64 && s_entryCount < MAX_BROWSER_ENTRIES) {
        ++guard;
        if (!disk_read_sector(d64path, isD81, track, sector, secBuf)) {
            break;
        }
        const uint8_t nextTrack  = secBuf[0];
        const uint8_t nextSector = secBuf[1];

        for (int i = 0; i < 8 && s_entryCount < MAX_BROWSER_ENTRIES; ++i) {
            const uint8_t * ent = &secBuf[i * 32];
            const uint8_t ftype = ent[2];
            if ((ftype & 0x07) != 0x02 || ent[3] == 0) {
                continue; // Only PRG entries
            }

            BrowserEntry & item = s_entries[s_entryCount++];
            int pos = 0;
            for (int c = 0; c < 16; ++c) {
                uint8_t ch = ent[5 + c];
                if (ch == 0xA0 || ch == 0x00) {
                    break;
                }
                if (ch < 0x20 || ch > 0x7E) {
                    ch = '?';
                }
                item.name[pos++] = (char)ch;
            }
            item.name[pos] = '\0';
            item.kind      = ENTRY_D64_PRG;
            item.d64Track  = ent[3];
            item.d64Sector = ent[4];
            item.blocks    = (uint16_t)(ent[30] | (ent[31] << 8));
            char dispName[19];
            memcpy(dispName, item.name, 18);
            dispName[18] = '\0';
            snprintf(item.disp, sizeof(item.disp), "%-18s  %4u BLK PRG", dispName, (unsigned)item.blocks);
        }

        track  = nextTrack;
        sector = nextSector;
    }

    const unsigned prgCount = (s_entryCount > 0) ? (unsigned)(s_entryCount - 1) : 0u;
    snprintf(s_statusMsg, sizeof(s_statusMsg), "%s (%u PRG) | ENTER: Run", diskTag, prgCount);
}

/* =========================================================================
 * T64 Tape Image Helpers
 * ========================================================================= */
static bool ci_contains_n(const char * hay, size_t hayLen, const char * needle)
{
    return c64_ci_contains_n(hay, hayLen, needle);
}

static bool t64_validate_header(const uint8_t hdr[64], uint16_t * outScanCount)
{
    return c64_t64_validate_header(hdr, outScanCount);
}

static uint32_t t64_entry_len(uint16_t startAddr, uint16_t endAddr, uint32_t dataOff, uint32_t fileSize)
{
    return c64_t64_entry_len(startAddr, endAddr, dataOff, fileSize);
}

static void scan_t64_image(const char * t64path)
{
    c64_bridge_iec_reset();
    s_entryCount = 0;
    s_selIndex   = 0;
    s_topIndex   = 0;

    BrowserEntry & up = s_entries[s_entryCount++];
    memset(&up, 0, sizeof(up));
    snprintf(up.name, sizeof(up.name), "..");
    snprintf(up.disp, sizeof(up.disp), "[..] Back to SD directory");
    up.kind = ENTRY_PARENT_DIR;

    FILE * f = fopen(t64path, "rb");
    if (!f) {
        snprintf(s_statusMsg, sizeof(s_statusMsg), "Error opening T64");
        return;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        snprintf(s_statusMsg, sizeof(s_statusMsg), "Error reading T64");
        return;
    }
    const long fsz = ftell(f);
    if (fsz < 96 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        snprintf(s_statusMsg, sizeof(s_statusMsg), "Invalid T64 file");
        return;
    }

    uint8_t hdr[64];
    uint16_t scanCount = 0;
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr) || !t64_validate_header(hdr, &scanCount)) {
        fclose(f);
        snprintf(s_statusMsg, sizeof(s_statusMsg), "Not a valid T64 image");
        return;
    }

    const uint32_t fileSize = (uint32_t)fsz;
    uint8_t ent[32];
    for (uint16_t i = 0; i < scanCount && s_entryCount < MAX_BROWSER_ENTRIES; ++i) {
        if (fread(ent, 1, sizeof(ent), f) != sizeof(ent)) {
            break;
        }
        if (ent[0] != 1) {
            continue; // Normal tape entry only
        }
        const uint16_t startAddr = (uint16_t)(ent[2] | (ent[3] << 8));
        const uint16_t endAddr   = (uint16_t)(ent[4] | (ent[5] << 8));
        const uint32_t dataOff   = (uint32_t)ent[8] | ((uint32_t)ent[9] << 8) |
                                   ((uint32_t)ent[10] << 16) | ((uint32_t)ent[11] << 24);
        const uint32_t dataLen   = t64_entry_len(startAddr, endAddr, dataOff, fileSize);
        if (dataLen == 0) {
            continue;
        }

        BrowserEntry & item = s_entries[s_entryCount++];
        memset(&item, 0, sizeof(item));
        int nameEnd = 16;
        while (nameEnd > 0 && (ent[16 + nameEnd - 1] == ' ' || ent[16 + nameEnd - 1] == 0xA0 ||
                               ent[16 + nameEnd - 1] == 0x00)) {
            --nameEnd;
        }
        for (int c = 0; c < nameEnd; ++c) {
            uint8_t ch = ent[16 + c];
            if (ch < 0x20 || ch > 0x7E) {
                ch = '?';
            }
            item.name[c] = (char)ch;
        }
        item.name[nameEnd] = '\0';
        if (item.name[0] == '\0') {
            snprintf(item.name, sizeof(item.name), "TAPE PRG %u", (unsigned)i);
        }
        item.kind        = ENTRY_T64_PRG;
        item.t64LoadAddr = startAddr;
        item.t64Offset   = dataOff;
        item.t64Len      = dataLen;
        char dispName[17];
        snprintf(dispName, sizeof(dispName), "%.16s", item.name);
        snprintf(item.disp, sizeof(item.disp), "%-16s $%04X %5uB PRG",
                 dispName, (unsigned)startAddr, (unsigned)dataLen);
    }
    fclose(f);

    const unsigned prgCount = (s_entryCount > 0) ? (unsigned)(s_entryCount - 1) : 0u;
    snprintf(s_statusMsg, sizeof(s_statusMsg), "T64 (%u PRG) | ENTER: Run", prgCount);
}

static void scan_sd_directory(void)
{
    s_entryCount  = 0;
    s_selIndex    = 0;
    s_topIndex    = 0;
    s_browserView = VIEW_SD_DIR;

    if (!s_sdMounted && !mount_sdcard()) {
        snprintf(s_statusMsg, sizeof(s_statusMsg), "SD card not found on /sdcard!");
        return;
    }

    if (strcmp(s_curDir, C64_SD_ROOT) != 0) {
        BrowserEntry & up = s_entries[s_entryCount++];
        memset(&up, 0, sizeof(up));
        snprintf(up.name, sizeof(up.name), "..");
        snprintf(up.disp, sizeof(up.disp), "[..]");
        up.kind = ENTRY_PARENT_DIR;
    }

    if (cart_is_loaded() && s_entryCount < MAX_BROWSER_ENTRIES) {
        BrowserEntry & ej = s_entries[s_entryCount++];
        memset(&ej, 0, sizeof(ej));
        snprintf(ej.name, sizeof(ej.name), "EJECT_CRT");
        snprintf(ej.disp, sizeof(ej.disp), "[EJECT CRT] %.24s", cart_get_name());
        ej.kind = ENTRY_CRT_EJECT;
    }

    DIR * dir = opendir(s_curDir);
    if (!dir) {
        snprintf(s_curDir, sizeof(s_curDir), "%s", C64_SD_ROOT);
        dir = opendir(s_curDir);
    }
    if (!dir) {
        snprintf(s_statusMsg, sizeof(s_statusMsg), "Cannot read %.18s", s_curDir);
        return;
    }

    struct dirent * de;
    while ((de = readdir(dir)) != nullptr && s_entryCount < MAX_BROWSER_ENTRIES) {
        if (de->d_name[0] == '.') {
            continue;
        }
        char full[520];
        snprintf(full, sizeof(full), "%.250s/%.255s", s_curDir, de->d_name);

        bool isDir = (de->d_type == DT_DIR);
        if (de->d_type == DT_UNKNOWN) {
            struct stat st;
            if (stat(full, &st) == 0 && S_ISDIR(st.st_mode)) {
                isDir = true;
            }
        }

        if (isDir) {
            BrowserEntry & item = s_entries[s_entryCount++];
            memset(&item, 0, sizeof(item));
            snprintf(item.name, sizeof(item.name), "%.63s", de->d_name);
            snprintf(item.disp, sizeof(item.disp), "[DIR] %.30s", de->d_name);
            item.kind = ENTRY_DIR;
        } else if (has_ext_ci(de->d_name, ".prg")) {
            BrowserEntry & item = s_entries[s_entryCount++];
            memset(&item, 0, sizeof(item));
            snprintf(item.name, sizeof(item.name), "%.63s", de->d_name);
            snprintf(item.disp, sizeof(item.disp), "      %.30s", de->d_name);
            item.kind = ENTRY_PRG_FILE;
        } else if (has_ext_ci(de->d_name, ".d64")) {
            BrowserEntry & item = s_entries[s_entryCount++];
            memset(&item, 0, sizeof(item));
            snprintf(item.name, sizeof(item.name), "%.63s", de->d_name);
            snprintf(item.disp, sizeof(item.disp), "[D64] %.30s", de->d_name);
            item.kind = ENTRY_D64_FILE;
        } else if (has_ext_ci(de->d_name, ".d81")) {
            BrowserEntry & item = s_entries[s_entryCount++];
            memset(&item, 0, sizeof(item));
            snprintf(item.name, sizeof(item.name), "%.63s", de->d_name);
            snprintf(item.disp, sizeof(item.disp), "[D81] %.30s", de->d_name);
            item.kind = ENTRY_D81_FILE;
        } else if (has_ext_ci(de->d_name, ".t64")) {
            BrowserEntry & item = s_entries[s_entryCount++];
            memset(&item, 0, sizeof(item));
            snprintf(item.name, sizeof(item.name), "%.63s", de->d_name);
            snprintf(item.disp, sizeof(item.disp), "[T64] %.30s", de->d_name);
            item.kind = ENTRY_T64_FILE;
        } else if (has_ext_ci(de->d_name, ".crt")) {
            BrowserEntry & item = s_entries[s_entryCount++];
            memset(&item, 0, sizeof(item));
            snprintf(item.name, sizeof(item.name), "%.63s", de->d_name);
            snprintf(item.disp, sizeof(item.disp), "[CRT] %.30s", de->d_name);
            item.kind = ENTRY_CRT_FILE;
        }
    }
    closedir(dir);

    if (s_entryCount > 1) {
        qsort(s_entries, s_entryCount, sizeof(BrowserEntry), compare_entries);
    }
    snprintf(s_statusMsg, sizeof(s_statusMsg), "ENTER:Open/Run | BS:Up | ESC:Main");
}

static const char * active_game_label(void)
{
    if (cart_is_loaded() && cart_get_name()[0] != '\0') {
        return cart_get_name();
    }
    if (s_selectedFile[0] != '\0') {
        return s_selectedFile;
    }
    return "BASIC";
}

static void osd_draw_chrome(const char * title,
                            const char * subtitle,
                            const char * help1,
                            const char * help2)
{
    osd_clear(14, 6);
    osd_fill_row(0, ' ', 1, 0);
    if (title) {
        const int len = (int)strlen(title);
        const int col = (len < OSD_COLS) ? ((OSD_COLS - len) / 2) : 0;
        osd_print(col, 0, title, 1, 0);
    }
    osd_fill_row(1, ' ', 7, 11);
    if (subtitle) {
        osd_print(1, 1, subtitle, 7, 11);
    }
    osd_fill_row(2, '-', 14, 6);
    osd_fill_row(21, '-', 14, 6);
    osd_fill_row(22, ' ', 13, 0);
    if (help1) {
        osd_print(1, 22, help1, 13, 0);
    }
    osd_fill_row(23, ' ', 3, 0);
    if (help2) {
        osd_print(1, 23, help2, 3, 0);
    }
    osd_fill_row(24, ' ', 7, 11);
    osd_print(1, 24, s_statusMsg, 7, 11);
}

static void osd_draw_kv_row(int          row,
                            bool         selected,
                            const char * label,
                            const char * value,
                            uint8_t      labelFg,
                            uint8_t      valueFg,
                            int          labelWidth = 16)
{
    const int lw     = (labelWidth < 1) ? 1 : ((labelWidth > 30) ? 30 : labelWidth);
    const int valMax = (3 + lw + 3 < OSD_COLS) ? (OSD_COLS - (3 + lw + 3)) : 0;

    if (selected) {
        osd_fill_row(row, ' ', 0, 13);
        osd_print(1, row, ">", 0, 13);
        char buf[41];
        if (value && value[0] != '\0' && valMax > 0) {
            snprintf(buf, sizeof(buf), "%-*.*s : %.*s",
                     lw, lw, label ? label : "", valMax, value);
        } else {
            snprintf(buf, sizeof(buf), "%.*s", OSD_COLS - 3, label ? label : "");
        }
        osd_print(3, row, buf, 0, 13);
    } else {
        char kbuf[41];
        snprintf(kbuf, sizeof(kbuf), "%-*.*s", lw, lw, label ? label : "");
        osd_print(3, row, kbuf, labelFg, 6);
        if (value && value[0] != '\0' && valMax > 0) {
            osd_print(3 + lw + 1, row, ":", 14, 6);
            char vbuf[41];
            snprintf(vbuf, sizeof(vbuf), "%.*s", valMax, value);
            osd_print(3 + lw + 3, row, vbuf, valueFg, 6);
        }
    }
}

static int compare_snap_desc(const void * a, const void * b)
{
    const SnapEntry * ea = static_cast<const SnapEntry *>(a);
    const SnapEntry * eb = static_cast<const SnapEntry *>(b);
    return strcasecmp(eb->name, ea->name);
}

static void scan_screenshots_dir(void)
{
    s_snapCount = 0;
    if (!s_sdMounted && !mount_sdcard()) {
        return;
    }
    mkdir(C64_SD_ROOT, 0775);
    mkdir("/sdcard/c64/screenshots", 0775);

    DIR * dir = opendir("/sdcard/c64/screenshots");
    if (!dir) {
        return;
    }
    struct dirent * de;
    while ((de = readdir(dir)) != nullptr && s_snapCount < MAX_SNAP_ENTRIES) {
        if (de->d_name[0] == '.' || !has_ext_ci(de->d_name, ".bmp")) {
            continue;
        }
        char full[320];
        snprintf(full, sizeof(full), "/sdcard/c64/screenshots/%.255s", de->d_name);
        struct stat st;
        if (stat(full, &st) == 0 && S_ISREG(st.st_mode)) {
            SnapEntry & e = s_snapFiles[s_snapCount++];
            snprintf(e.name, sizeof(e.name), "%.63s", de->d_name);
            e.size = (uint32_t)st.st_size;
        }
    }
    closedir(dir);

    if (s_snapCount > 1) {
        qsort(s_snapFiles, s_snapCount, sizeof(SnapEntry), compare_snap_desc);
    }
    if (s_snapSelIdx > s_snapCount) {
        s_snapSelIdx = s_snapCount;
    }
}

static void render_screenshot_osd(void);

static void exit_screenshot_preview(bool returnToMenu)
{
    s_previewActive = false;
    if (s_previewBackup) {
        if (s_packedScanlines) {
            memcpy(s_packedScanlines, s_previewBackup, (size_t)C64_VGA_HEIGHT * C64_PACKED_STRIDE);
        }
        free(s_previewBackup);
        s_previewBackup = nullptr;
    }
    rebuild_palette_luts();
    if (returnToMenu) {
        s_browserView = VIEW_SCREENSHOT;
        snprintf(s_statusMsg, sizeof(s_statusMsg), "UP/DN:Select  ENTER:Capture/View");
        render_screenshot_osd();
    }
}

static bool enter_screenshot_preview(int snapIdx)
{
    if (snapIdx < 0 || snapIdx >= s_snapCount || !s_packedScanlines) {
        snprintf(s_statusMsg, sizeof(s_statusMsg), "No screenshot selected");
        return false;
    }

    const bool hadBackup = (s_previewBackup != nullptr);
    if (!hadBackup) {
        s_previewBackup = static_cast<uint8_t *>(
            heap_caps_malloc((size_t)C64_VGA_HEIGHT * C64_PACKED_STRIDE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!s_previewBackup) {
            snprintf(s_statusMsg, sizeof(s_statusMsg), "Out of PSRAM for preview!");
            return false;
        }
        memcpy(s_previewBackup, s_packedScanlines, (size_t)C64_VGA_HEIGHT * C64_PACKED_STRIDE);
    }

    char path[320];
    snprintf(path, sizeof(path), "/sdcard/c64/screenshots/%.63s", s_snapFiles[snapIdx].name);
    uint8_t palRgb888[16][3] = {};
    if (!screenshot_load_bmp4(path, s_packedScanlines, C64_VGA_WIDTH, C64_VGA_HEIGHT, palRgb888)) {
        if (s_previewBackup) {
            memcpy(s_packedScanlines, s_previewBackup, (size_t)C64_VGA_HEIGHT * C64_PACKED_STRIDE);
            free(s_previewBackup);
            s_previewBackup = nullptr;
        }
        s_previewActive = false;
        rebuild_palette_luts();
        s_browserView = VIEW_SCREENSHOT;
        snprintf(s_statusMsg, sizeof(s_statusMsg), "Invalid 320x200 4bpp BMP!");
        return false;
    }

    apply_preview_palette_from_rgb888(palRgb888);
    s_previewIdx    = snapIdx;
    s_snapSelIdx    = snapIdx + 1;
    s_browserView   = VIEW_SCREENSHOT_PREVIEW;
    s_previewActive = true;
    return true;
}

static const char * active_osd_view_label(void)
{
    switch (s_browserView) {
    case VIEW_MAIN_MENU:  return "osd_menu";
    case VIEW_SD_DIR:     return "osd_sd";
    case VIEW_DISK:       return "osd_disk";
    case VIEW_T64:        return "osd_t64";
    case VIEW_STATES:     return "osd_states";
    case VIEW_SCREENSHOT: return "osd_shot";
    case VIEW_CONFIG:     return "osd_config";
    case VIEW_WIFI:       return "osd_wifi";
    case VIEW_BLUETOOTH:  return "osd_ble";
    case VIEW_SYSTEM:     return "osd_sys";
    default:              return "osd";
    }
}

static constexpr int MAIN_MENU_COUNT = 7;

static void render_main_menu_osd(void)
{
    char titleLine[41];
    snprintf(titleLine, sizeof(titleLine), "** C64 FABGL2 v%.6s MAIN MENU **",
             esp_app_get_description()->version);
    char subLine[41];
    snprintf(subLine, sizeof(subLine), "Active: %.30s", active_game_label());

    osd_draw_chrome(titleLine, subLine,
                    "UP/DN:Move        ENTER:Open Submenu",
                    "ESC/F12:Resume Emulation");

    const char * labels[MAIN_MENU_COUNT] = {
        "SD Card Explorer",
        "Save States",
        "Screenshot",
        "Configuration",
        "Wi-Fi File Mgr",
        "Bluetooth (BLE)",
        "System",
    };

    char values[MAIN_MENU_COUNT][20];
    snprintf(values[0], sizeof(values[0]), "%.17s",
             cart_is_loaded() ? "CRT Mounted" : "PRG/D64/T64/CRT");
    snprintf(values[1], sizeof(values[1]), "4 Slots (MicroSD)");
    snprintf(values[2], sizeof(values[2]), "Capture & View");
    snprintf(values[3], sizeof(values[3]), "Video/Audio/Input");
    snprintf(values[4], sizeof(values[4]), "%.17s",
             wifi_fileman_is_active() ? "RUNNING" : "Web SD Transfer");
    if (s_useBleInput) {
        const int bleDev = fabgl::BLEHIDHost::connectedDevices();
        s_lastBleConnCount = bleDev;
        snprintf(values[5], sizeof(values[5]), "BLE (%d dev)", bleDev);
    } else {
        snprintf(values[5], sizeof(values[5]), "PS/2 Wired");
    }
    snprintf(values[6], sizeof(values[6]), "Reset/Eject/Boot");

    for (int i = 0; i < MAIN_MENU_COUNT; ++i) {
        const int row = 4 + i * 2;
        uint8_t vfg = 1;
        if (i == 4 && wifi_fileman_is_active()) vfg = 13;
        else if (i == 5 && s_useBleInput) vfg = 3;
        osd_draw_kv_row(row, i == s_mainMenuIdx, labels[i], values[i], 3, vfg);
    }

    char summary[41];
    snprintf(summary, sizeof(summary), "%s | %.8s | %s | %s | Joy:P%d",
             s_use60HzVga ? "60Hz" : "75Hz",
             c64_palette_name(s_videoPalette),
             s_sidModel8580 ? "8580" : "6581",
             c64_kbd_layout_code(s_kbdLayout),
             emu_SwapJoysticks(1));
    osd_print(1, 19, summary, 15, 6);
}

static void render_wifi_osd(const WifiFilemanStatus & st)
{
    s_wifiLastRev = st.revision;
    char titleLine[41];
    snprintf(titleLine, sizeof(titleLine), "** WI-FI FILE MANAGER (v%.6s) **",
             esp_app_get_description()->version);
    osd_draw_chrome(titleLine, "On-Demand HTTP SD Transfer (Core 0)",
                    "UP/DN:Action   ENTER:Start/Stop",
                    "ESC/BS:Stop & Back  F12:Close");

    const bool   isErr    = (st.state == WIFI_FM_ERROR);
    const bool   active   = (st.state != WIFI_FM_OFF && !isErr);
    const char * stateStr = isErr ? "ERROR"
                                  : (active ? (st.modeStr[0] ? st.modeStr : "ACTIVE") : "OFF (Standby)");
    osd_draw_kv_row(4, false, "State", stateStr, 3, isErr ? 10 : (active ? 13 : 15), 5);
    osd_draw_kv_row(5, false, "SSID", st.ssid[0] ? st.ssid : "-", 3, 1, 5);
    osd_draw_kv_row(6, false, "Pass", st.passHint[0] ? st.passHint : "-", 3, 15, 5);
    const bool hasIp = (st.ipStr[0] != '\0' && strcmp(st.ipStr, "0.0.0.0") != 0 && strcmp(st.ipStr, "-") != 0);
    char urlBuf[41];
    if (hasIp) {
        snprintf(urlBuf, sizeof(urlBuf), "http://%.28s", st.ipStr);
    } else {
        snprintf(urlBuf, sizeof(urlBuf), "-");
    }
    osd_draw_kv_row(7, false, "URL", urlBuf, 3, hasIp ? 7 : 15, 5);
    osd_draw_kv_row(8, false, "Root", s_curDir, 3, 14, 5);
    osd_draw_kv_row(9, false, "Last", st.lastAction[0] ? st.lastAction : "-", 3, 7, 5);

    osd_print(1, 11, "-- ACTIONS --", 14, 6);
    osd_draw_kv_row(12, s_wifiMenuIdx == 0,
                    active ? "Stop Wi-Fi" : "Start Wi-Fi",
                    active ? "Turn OFF" : "Auto STA/AP", 1, active ? 10 : 13, 14);
    osd_draw_kv_row(13, s_wifiMenuIdx == 1,
                    active ? "Restart SoftAP" : "Start SoftAP",
                    "Force AP Mode", 1, 7, 14);

    osd_print(1, 16, "Open URL above on PC/phone browser.", 15, 6);
    osd_print(1, 17, "Leaving this screen stops Wi-Fi.", 15, 6);
}

static void render_states_osd(void)
{
    char titleLine[41];
    snprintf(titleLine, sizeof(titleLine), "** SAVE STATES (v%.6s) **",
             esp_app_get_description()->version);
    char gameLine[41];
    snprintf(gameLine, sizeof(gameLine), "Game: %.33s", active_game_label());

    osd_draw_chrome(titleLine, gameLine,
                    s_stateActionMode ? "LT/RT:Action   ENTER:Execute"
                                      : "UP/DN:Slot     ENTER:Slot Actions",
                    s_stateActionMode ? "ESC/BS:Cancel Action"
                                      : "ESC/BS:Main Menu  F12:Close");

    bool selExists = false;
    for (int i = 0; i < SAVESTATE_NUM_SLOTS; ++i) {
        char path[256];
        savestate_build_slot_path("/sdcard/c64/saves", active_game_label(), i + 1, path, sizeof(path));
        uint32_t sz = 0;
        const bool exists = s_sdMounted && savestate_slot_exists(path, &sz);
        if (i == s_stateSlot) {
            selExists = exists;
        }

        char lbl[16];
        snprintf(lbl, sizeof(lbl), "Slot %d", i + 1);
        char val[24];
        if (exists) {
            snprintf(val, sizeof(val), "SAVED (%3u KB)", (unsigned)((sz + 1023u) / 1024u));
        } else {
            snprintf(val, sizeof(val), "EMPTY");
        }
        osd_draw_kv_row(5 + i * 2, (i == s_stateSlot), lbl, val, 3, exists ? 7 : 15, 7);
    }

    if (s_stateActionMode) {
        char actTitle[41];
        snprintf(actTitle, sizeof(actTitle), "Action on Slot %d:", s_stateSlot + 1);
        osd_print(1, 14, actTitle, 7, 6);

        const char * btns[4] = { "LOAD", "SAVE", "DELETE", "BACK" };
        const int    cols[4] = { 2, 10, 18, 28 };
        for (int b = 0; b < 4; ++b) {
            const bool disabled = (!selExists && (b == 0 || b == 2));
            const bool active   = (b == s_stateActionIdx);
            const uint8_t fg    = active ? 0 : (disabled ? 11 : 1);
            const uint8_t bg    = active ? 13 : 0;
            char txt[12];
            snprintf(txt, sizeof(txt), "[%s]", btns[b]);
            osd_print(cols[b], 15, txt, fg, bg);
        }
    } else {
        osd_print(1, 14, "Press ENTER on a slot to Load,", 14, 6);
        osd_print(1, 15, "Save, or Delete snapshot.", 14, 6);
    }

    osd_print(1, 18, "In-game: LAlt+F5 Save1  LAlt+F9 Load1", 15, 6);
}

static void render_screenshot_osd(void)
{
    char titleLine[41];
    snprintf(titleLine, sizeof(titleLine), "** SCREENSHOTS (v%.6s) **",
             esp_app_get_description()->version);
    char subLine[41];
    snprintf(subLine, sizeof(subLine), "/sdcard/c64/screenshots (%d BMP)", s_snapCount);

    osd_draw_chrome(titleLine, subLine,
                    "UP/DN:Select   ENTER:Capture / View",
                    "ESC/BS:Main Menu  F12:Close");

    const int totalItems = 1 + s_snapCount;
    constexpr int SNAP_START_ROW = 4;
    constexpr int SNAP_ROWS      = 15;

    if (s_snapSelIdx >= totalItems) {
        s_snapSelIdx = totalItems - 1;
    }
    if (s_snapSelIdx < 0) {
        s_snapSelIdx = 0;
    }
    if (s_snapSelIdx < s_snapTopIdx) {
        s_snapTopIdx = s_snapSelIdx;
    } else if (s_snapSelIdx >= s_snapTopIdx + SNAP_ROWS) {
        s_snapTopIdx = s_snapSelIdx - SNAP_ROWS + 1;
    }

    for (int i = 0; i < SNAP_ROWS; ++i) {
        const int idx = s_snapTopIdx + i;
        if (idx >= totalItems) {
            break;
        }
        const int  row = SNAP_START_ROW + i;
        const bool sel = (idx == s_snapSelIdx);
        if (idx == 0) {
            const uint8_t fg = sel ? 0 : 7;
            const uint8_t bg = sel ? 13 : 6;
            if (sel) {
                osd_fill_row(row, ' ', fg, bg);
                osd_print(1, row, ">", fg, bg);
            }
            osd_print(3, row, "[+] Capture Screenshot Now", fg, bg);
        } else {
            const SnapEntry & e = s_snapFiles[idx - 1];
            const uint8_t fg = sel ? 0 : 1;
            const uint8_t bg = sel ? 13 : 6;
            if (sel) {
                osd_fill_row(row, ' ', fg, bg);
                osd_print(1, row, ">", fg, bg);
            }
            char rowBuf[41];
            snprintf(rowBuf, sizeof(rowBuf), "%-27.27s %4uKB",
                     e.name, (unsigned)((e.size + 1023u) / 1024u));
            osd_print(3, row, rowBuf, fg, bg);
        }
    }

    if (s_snapCount == 0) {
        osd_print(3, 7, "No .BMP screenshots yet.", 15, 6);
        osd_print(3, 8, "Select [+] or press PrintScreen.", 14, 6);
    }

    osd_print(1, 20, "In-game: PrintScreen or LAlt+F1", 15, 6);
}

static constexpr int SETTINGS_ITEM_COUNT = 10;

static void render_config_osd(void)
{
    char titleLine[41];
    snprintf(titleLine, sizeof(titleLine), "** CONFIGURATION (v%.6s) **",
             esp_app_get_description()->version);
    osd_draw_chrome(titleLine, "Video, Audio, Emulation & Input (NVS)",
                    s_vgaConfirmActive ? "ENTER:Keep Mode  ESC/LT/RT:Revert"
                                       : "UP/DN:Select   LT/RT/ENT:Change",
                    s_vgaConfirmActive ? "Auto-reverts if not confirmed"
                                       : "ESC/BS:Main Menu  F12:Close");

    osd_print(1, 3, "-- VIDEO & AUDIO --", 14, 6);
    osd_print(1, 10, "-- EMULATION & INPUT --", 14, 6);
    osd_print(1, 16, "-- DIAGNOSTICS --", 14, 6);

    const int itemRows[SETTINGS_ITEM_COUNT] = {
        4, 5, 6, 7, 8,    // Video Palette, VGA Timing, SID Model, Audio Volume, Audio Mute
        11, 12, 13, 14,   // Warp Mode, Keyboard Map, Joystick Port, Mouse Port 1
        17                // Serial Perf
    };
    const char * labels[SETTINGS_ITEM_COUNT] = {
        "Video Palette",
        "VGA Timing",
        "SID Model",
        "Audio Volume",
        "Audio Mute",
        "Warp Mode",
        "Keyboard Map",
        "Joystick Port",
        "Mouse Port 1",
        "Serial Perf",
    };

    char values[SETTINGS_ITEM_COUNT][20];
    snprintf(values[0], sizeof(values[0]), "%s", c64_palette_name(s_videoPalette));
    snprintf(values[1], sizeof(values[1]), "%s", s_use60HzVga ? "60Hz (320x240)" : "75Hz (320x200)");
    snprintf(values[2], sizeof(values[2]), "%s", s_sidModel8580 ? "MOS8580" : "MOS6581");
    snprintf(values[3], sizeof(values[3]), "%u%%", (unsigned)s_audioVolumePct);
    snprintf(values[4], sizeof(values[4]), "%s", s_audioMuted ? "ON" : "OFF");
    snprintf(values[5], sizeof(values[5]), "%s", s_warpMode ? "ON (LAlt+W)" : "OFF");
    snprintf(values[6], sizeof(values[6]), "%s", c64_kbd_layout_label(s_kbdLayout));
    snprintf(values[7], sizeof(values[7]), "%s", (emu_SwapJoysticks(1) == 1) ? "Port 1 (Swap)" : "Port 2 (Std)");
    snprintf(values[8], sizeof(values[8]), "%s", mouse_emu_mode_name(static_cast<C64MouseMode>(s_mouseMode)));
    snprintf(values[9], sizeof(values[9]), "%s", s_perfLogEnabled ? "ON" : "OFF");

    const uint8_t valueFg[SETTINGS_ITEM_COUNT] = {
        1,
        s_use60HzVga ? (uint8_t)1 : (uint8_t)7,
        1,
        1,
        s_audioMuted ? (uint8_t)7 : (uint8_t)15,
        s_warpMode ? (uint8_t)7 : (uint8_t)15,
        1,
        1,
        1,
        s_perfLogEnabled ? (uint8_t)7 : (uint8_t)15,
    };

    for (int i = 0; i < SETTINGS_ITEM_COUNT; ++i) {
        osd_draw_kv_row(itemRows[i], (i == s_settingsIdx), labels[i], values[i], 3, valueFg[i], 13);
    }

    if (s_vgaConfirmActive) {
        const int64_t remUs  = s_vgaConfirmDeadlineUs - esp_timer_get_time();
        const int     secRem = (remUs > 0) ? (int)((remUs + 999999LL) / 1000000LL) : 0;
        osd_fill_row(19, ' ', 7, 0);
        osd_fill_row(20, ' ', 1, 0);
        char line19[41], line20[41];
        snprintf(line19, sizeof(line19), "Keep %s? ENTER:Save ESC:Undo",
                 s_use60HzVga ? "60Hz" : "75Hz");
        snprintf(line20, sizeof(line20), "Auto-reverting in %d sec...", secRem);
        osd_print(1, 19, line19, 7, 0);
        osd_print(1, 20, line20, 13, 0);
    }
}

static bool ble_gamepad_connected(void)
{
    fabgl::BLEGamepadState gp = {};
    return fabgl::BLEHIDHost::getGamepadState(&gp);
}

static void render_bluetooth_osd(void)
{
    char titleLine[41];
    snprintf(titleLine, sizeof(titleLine), "** BLUETOOTH & INPUT (v%.6s) **",
             esp_app_get_description()->version);
    osd_draw_chrome(titleLine, "PS/2 Wired vs BLE Kbd, Mouse & Gamepad",
                    s_btConfirmSwitch ? "ENTER:Confirm & Reboot  ESC:Cancel"
                                      : "UP/DN:Action   ENTER:Execute",
                    s_btConfirmSwitch ? "Input switch triggers reboot"
                                      : "ESC/BS:Main Menu  F12:Close");

    osd_draw_kv_row(4, false, "Input Mode",
                    s_useBleInput ? "BLE Wireless" : "PS/2 Wired",
                    3, s_useBleInput ? 3 : 1, 11);

    char devBuf[24];
    if (s_useBleInput) {
        const int bleDev = fabgl::BLEHIDHost::connectedDevices();
        s_lastBleConnCount = bleDev;
        snprintf(devBuf, sizeof(devBuf), "%d connected", bleDev);
        osd_draw_kv_row(5, false, "BLE Devices", devBuf, 3, (bleDev > 0) ? 13 : 7, 11);
    } else {
        osd_draw_kv_row(5, false, "BLE Devices", "Off (PS/2 Mode)", 3, 15, 11);
    }

    fabgl::Mouse * mouse = fabgl::PS2Controller::mouse();
    const bool mouseAvail = (mouse != nullptr && mouse->isMouseAvailable());
    osd_draw_kv_row(6, false, "Mouse HW",
                    mouseAvail ? "Detected" : (s_useBleInput ? "Standby" : "Not detected"),
                    3, mouseAvail ? 13 : 15, 11);

    if (s_useBleInput) {
        const bool gpConn = ble_gamepad_connected();
        s_lastBleGamepadConn = gpConn;
        osd_draw_kv_row(7, false, "BLE Gamepad",
                        gpConn ? "Connected" : "Standby",
                        3, gpConn ? 13 : 15, 11);
    } else {
        s_lastBleGamepadConn = false;
        osd_draw_kv_row(7, false, "BLE Gamepad", "Off (PS/2 Mode)", 3, 15, 11);
    }

    osd_print(1, 9, "-- ACTIONS --", 14, 6);
    osd_draw_kv_row(10, s_btMenuIdx == 0, "Switch Input",
                    s_useBleInput ? "-> PS/2 (Reboot)" : "-> BLE (Reboot)",
                    1, 7, 15);
    osd_draw_kv_row(11, s_btMenuIdx == 1, "Forget BLE Pair",
                    s_useBleInput ? "Clear All Bonds" : "BLE Mode Only",
                    1, s_useBleInput ? 10 : 11, 15);

    if (s_btConfirmSwitch) {
        osd_fill_row(14, ' ', 7, 0);
        osd_fill_row(15, ' ', 1, 0);
        char msg[41];
        snprintf(msg, sizeof(msg), "Switch to %s & Reboot?",
                 s_useBleInput ? "PS/2 Wired" : "BLE Wireless");
        osd_print(1, 14, msg, 7, 0);
        osd_print(1, 15, "Press ENTER to confirm, ESC to cancel", 13, 0);
    }

    osd_print(1, 19, "Failsafe: Hold BOOT or /c64/ps2.txt", 15, 6);
}

static void render_system_osd(void)
{
    char titleLine[41];
    snprintf(titleLine, sizeof(titleLine), "** SYSTEM CONTROL (v%.6s) **",
             esp_app_get_description()->version);
    osd_draw_chrome(titleLine, "Machine Reset, Cartridge & Reboot",
                    s_sysConfirmReboot ? "ENTER:Confirm Reboot  ESC:Cancel"
                                       : "UP/DN:Action   ENTER:Execute",
                    s_sysConfirmReboot ? "All unsaved C64 RAM will be lost"
                                       : "ESC/BS:Main Menu  F12:Close");

    osd_draw_kv_row(4, false, "Active Game", active_game_label(), 3, 1, 11);
    osd_draw_kv_row(5, false, "Cartridge",
                    cart_is_loaded() ? cart_get_name() : "None",
                    3, cart_is_loaded() ? 7 : 15, 11);
    osd_draw_kv_row(6, false, "Firmware",
                    esp_app_get_description()->version,
                    3, 14, 11);

    osd_print(1, 8, "-- ACTIONS --", 14, 6);
    osd_draw_kv_row(9,  s_sysMenuIdx == 0, "Cold Reset C64", "Restore BASIC", 1, 7, 15);
    osd_draw_kv_row(10, s_sysMenuIdx == 1, "Eject Cartridge",
                    cart_is_loaded() ? "Unload & Reset" : "No CRT Loaded",
                    1, cart_is_loaded() ? 10 : 11, 15);
    osd_draw_kv_row(11, s_sysMenuIdx == 2, "Reboot ESP32", "Restart Board", 1, 10, 15);

    if (s_sysConfirmReboot) {
        osd_fill_row(15, ' ', 7, 0);
        osd_fill_row(16, ' ', 1, 0);
        osd_print(1, 15, "Reboot ESP32 hardware now?", 7, 0);
        osd_print(1, 16, "Press ENTER to confirm, ESC to cancel", 13, 0);
    }
}

static void render_osd_menu(void)
{
    char titleLine[41];
    snprintf(titleLine, sizeof(titleLine), "** SD CARD EXPLORER (v%.6s) **",
             esp_app_get_description()->version);

    char pathLine[41];
    if (s_browserView == VIEW_DISK) {
        const char * base = strrchr(s_mountedD64, '/');
        snprintf(pathLine, sizeof(pathLine), "%s: %.34s",
                 disk_is_d81(s_mountedD64) ? "D81" : "D64",
                 base ? (base + 1) : s_mountedD64);
    } else if (s_browserView == VIEW_T64) {
        const char * base = strrchr(s_mountedT64, '/');
        snprintf(pathLine, sizeof(pathLine), "T64: %.34s",
                 base ? (base + 1) : s_mountedT64);
    } else {
        snprintf(pathLine, sizeof(pathLine), "DIR: %.34s", s_curDir);
    }

    osd_draw_chrome(titleLine, pathLine,
                    "UP/DN:Move  LT/RT:Page  ENTER:Open/Run",
                    "BS:Parent   ESC:Main Menu   F12:Close");

    constexpr int LIST_START_ROW = 3;
    constexpr int LIST_ROWS      = 18;

    if (s_selIndex < s_topIndex) {
        s_topIndex = s_selIndex;
    } else if (s_selIndex >= s_topIndex + LIST_ROWS) {
        s_topIndex = s_selIndex - LIST_ROWS + 1;
    }

    if (s_entryCount == 0) {
        osd_print(3, 10, "No .PRG/.D64/.D81/.T64/.CRT found", 1, 6);
        osd_print(3, 12, "Copy files to /sdcard/c64", 15, 6);
    } else {
        for (int i = 0; i < LIST_ROWS; ++i) {
            const int idx = s_topIndex + i;
            if (idx >= s_entryCount) {
                break;
            }
            const bool selected = (idx == s_selIndex);
            const EntryKind kind = s_entries[idx].kind;
            uint8_t fg = 1;
            if (selected) {
                fg = 0;
            } else if (kind == ENTRY_DIR) {
                fg = 7;
            } else if (kind == ENTRY_CRT_EJECT) {
                fg = 10;
            } else if (kind == ENTRY_CRT_FILE) {
                fg = 3;
            }
            const uint8_t bg = selected ? 13 : 6;
            if (selected) {
                osd_fill_row(LIST_START_ROW + i, ' ', fg, bg);
                osd_print(1, LIST_START_ROW + i, ">", fg, bg);
            }
            osd_print(2, LIST_START_ROW + i, s_entries[idx].disp, fg, bg);
        }
    }
}

/* =========================================================================
 * PRG & D64 Extraction + Instant C64 RAM Autoload
 * ========================================================================= */
static bool stage_prg_from_file(const char * filepath)
{
    cart_unload();
    s_mountedT64[0] = '\0';

    FILE * f = fopen(filepath, "rb");
    if (!f) {
        return false;
    }
    uint8_t hdr[2];
    if (fread(hdr, 1, 2, f) != 2) {
        fclose(f);
        return false;
    }
    const uint16_t loadAddr = (uint16_t)(hdr[0] | (hdr[1] << 8));
    const size_t maxBytes   = 65536u - (size_t)loadAddr;
    const size_t readBytes  = fread(s_pendingPrgData, 1, maxBytes, f);
    fclose(f);
    if (readBytes == 0) {
        return false;
    }

    s_pendingPrgLoadAddr = loadAddr;
    s_pendingPrgLen      = (uint32_t)readBytes;
    s_bootWaitFrames     = 90; // ~1.8s after cold reset for Kernal BASIC init
    s_hasPendingPrg      = true;
    s_coldResetPending   = true;
    ESP_LOGI(TAG, "Staged PRG '%s': $%04X (%u bytes)", filepath, loadAddr, (unsigned)readBytes);
    return true;
}

struct BridgeDiskReadCtx {
    const char * path;
    bool         isD81;
};

static bool bridge_disk_read_cb(void * ctx, uint8_t track, uint8_t sector, uint8_t out256[256])
{
    const BridgeDiskReadCtx * c = static_cast<const BridgeDiskReadCtx *>(ctx);
    return disk_read_sector(c->path, c->isD81, track, sector, out256);
}

static bool extract_d64_chain(const char * d64path, uint8_t track, uint8_t sector,
                              uint16_t * outLoadAddr, uint8_t * dstBuf, uint32_t maxLen, uint32_t * outLen)
{
    if (!d64path || d64path[0] == '\0') {
        return false;
    }
    BridgeDiskReadCtx ctx = { d64path, disk_is_d81(d64path) };
    return c64_disk_extract_chain_cb(bridge_disk_read_cb, &ctx, track, sector, outLoadAddr, dstBuf, maxLen, outLen);
}

static bool stage_prg_from_d64(const char * d64path, uint8_t track, uint8_t sector)
{
    cart_unload();
    s_mountedT64[0] = '\0';

    uint16_t loadAddr = 0;
    uint32_t len      = 0;
    if (!extract_d64_chain(d64path, track, sector, &loadAddr, s_pendingPrgData, sizeof(s_pendingPrgData), &len)) {
        return false;
    }
    s_pendingPrgLoadAddr = loadAddr;
    s_pendingPrgLen      = len;
    s_bootWaitFrames     = 90;
    s_hasPendingPrg      = true;
    s_coldResetPending   = true;
    c64_bridge_iec_reset();
    ESP_LOGI(TAG, "Staged %s PRG (T%u/S%u): $%04X (%u bytes)",
             disk_is_d81(d64path) ? "D81" : "D64", track, sector, loadAddr, (unsigned)len);
    return true;
}

static bool stage_prg_from_t64(const char * t64path, uint32_t dataOff, uint16_t loadAddr, uint32_t dataLen)
{
    if (!t64path || t64path[0] == '\0' || dataLen == 0) {
        return false;
    }
    cart_unload();
    s_mountedD64[0] = '\0';
    disk_cache_clear();

    uint32_t nRead = 0;
    if (!c64_t64_extract_prg(t64path, dataOff, loadAddr, dataLen, s_pendingPrgData, sizeof(s_pendingPrgData), &nRead)) {
        return false;
    }

    s_pendingPrgLoadAddr = loadAddr;
    s_pendingPrgLen      = nRead;
    s_bootWaitFrames     = 90;
    s_hasPendingPrg      = true;
    s_coldResetPending   = true;
    c64_bridge_iec_reset();
    ESP_LOGI(TAG, "Staged T64 PRG @ off=%u: $%04X (%u bytes)", (unsigned)dataOff, loadAddr, (unsigned)nRead);
    return true;
}

/* =========================================================================
 * C64 Keyboard Mapping (Italian & US FabGL VirtualKey -> C64 8x8 Matrix PA/PB)
 * ========================================================================= */
static inline void matrix_press(uint8_t pa_bit, uint8_t pb_bit)
{
    s_kbdMatrixPAtoPB[pa_bit & 7] |= (uint8_t)(1u << (pb_bit & 7));
}

static inline void matrix_clear_shifts(void)
{
    s_kbdMatrixPAtoPB[1] &= (uint8_t)~(1u << 7); // Clear C64 LSHIFT (PA1, PB7)
    s_kbdMatrixPAtoPB[6] &= (uint8_t)~(1u << 4); // Clear C64 RSHIFT (PA6, PB4)
}

static inline void matrix_press_unshifted(uint8_t pa_bit, uint8_t pb_bit)
{
    matrix_clear_shifts();
    matrix_press(pa_bit, pb_bit);
}

static inline void matrix_press_shifted(uint8_t pa_bit, uint8_t pb_bit)
{
    matrix_press(pa_bit, pb_bit);
    matrix_press(1, 7); // Set C64 LSHIFT
}

/*
 * Standard C64 CIA1 8x8 Keyboard Matrix:
 *   PA0: DEL(0), RETURN(1), CRSR_LR(2), F7(3), F1(4), F3(5), F5(6), CRSR_UD(7)
 *   PA1: 3(0), W(1), A(2), 4(3), Z(4), S(5), E(6), LSHIFT(7)
 *   PA2: 5(0), R(1), D(2), 6(3), C(4), F(5), T(6), X(7)
 *   PA3: 7(0), Y(1), G(2), 8(3), B(4), H(5), U(6), V(7)
 *   PA4: 9(0), I(1), J(2), 0(3), M(4), K(5), O(6), N(7)
 *   PA5: +(0), P(1), L(2), -(3), .(4), :(5), @(6), ,(7)
 *   PA6: POUND(0), *(1), ;(2), HOME(3), RSHIFT(4), =(5), UP_ARROW(6), /(7)
 *   PA7: 1(0), LEFT_ARROW(1), CTRL(2), 2(3), SPACE(4), C=(5), Q(6), STOP(7)
 */
static void update_c64_keyboard_and_joy(fabgl::Keyboard * kb, uint16_t gpJoy2Mask, bool gpSpace)
{
    memset(s_kbdMatrixPAtoPB, 0, sizeof(s_kbdMatrixPAtoPB));
    uint16_t j2 = gpJoy2Mask;

    if (!kb || !kb->isKeyboardAvailable()) {
        if (gpSpace) {
            matrix_press(7, 4);
        }
        s_joyMask = emu_SwapJoysticks(1) ? (uint16_t)(j2 << 8) : j2;
        return;
    }

    /* NOTE: Keep VK_RALT (AltGr) free for Italian @, [, ], #, ~ combinations!
     * Use VK_LALT + Arrows for C64 cursor keys while Arrows + Ctrl drive Joystick Port 2. */
    const bool lAltDown  = kb->isVKDown(fabgl::VK_LALT);
    const bool lShift    = kb->isVKDown(fabgl::VK_LSHIFT);
    const bool rShift    = kb->isVKDown(fabgl::VK_RSHIFT);
    const bool ctrlDown  = kb->isVKDown(fabgl::VK_LCTRL) || kb->isVKDown(fabgl::VK_RCTRL);

    /* Modifiers: physical Shift (for letters/C=/cursor/HOME/DEL), C= (GUI), C64 CTRL (TAB) */
    if (lShift) matrix_press(1, 7);
    if (rShift) matrix_press(6, 4);
    if (kb->isVKDown(fabgl::VK_TAB)) matrix_press(7, 2);
    if (kb->isVKDown(fabgl::VK_LGUI) || kb->isVKDown(fabgl::VK_RGUI)) matrix_press(7, 5);

    /* Joystick Port 2 on Arrow keys + Ctrl (LAlt + Arrows = C64 cursor keys for BASIC editing) */
    if (!lAltDown) {
        if (kb->isVKDown(fabgl::VK_UP)    || kb->isVKDown(fabgl::VK_KP_UP))    j2 |= MASK_JOY2_UP;
        if (kb->isVKDown(fabgl::VK_DOWN)  || kb->isVKDown(fabgl::VK_KP_DOWN))  j2 |= MASK_JOY2_DOWN;
        if (kb->isVKDown(fabgl::VK_LEFT)  || kb->isVKDown(fabgl::VK_KP_LEFT))  j2 |= MASK_JOY2_LEFT;
        if (kb->isVKDown(fabgl::VK_RIGHT) || kb->isVKDown(fabgl::VK_KP_RIGHT)) j2 |= MASK_JOY2_RIGHT;
        if (ctrlDown || kb->isVKDown(fabgl::VK_KP_0) || kb->isVKDown(fabgl::VK_KP_INSERT)) {
            j2 |= MASK_JOY2_BTN;
        }
    } else {
        if (kb->isVKDown(fabgl::VK_DOWN))  matrix_press_unshifted(0, 7);
        if (kb->isVKDown(fabgl::VK_UP))    matrix_press_shifted(0, 7);
        if (kb->isVKDown(fabgl::VK_RIGHT)) matrix_press_unshifted(0, 2);
        if (kb->isVKDown(fabgl::VK_LEFT))  matrix_press_shifted(0, 2);
    }

    if (emu_SwapJoysticks(1)) {
        s_joyMask = (uint16_t)(j2 << 8);
    } else {
        s_joyMask = j2;
    }

    /* Control / Editing / Function keys */
    if (kb->isVKDown(fabgl::VK_BACKSPACE) || kb->isVKDown(fabgl::VK_DELETE)) matrix_press(0, 0);
    if (kb->isVKDown(fabgl::VK_INSERT)) matrix_press_shifted(0, 0); // INST
    if (kb->isVKDown(fabgl::VK_RETURN) || kb->isVKDown(fabgl::VK_KP_ENTER))  matrix_press(0, 1);
    if (gpSpace || kb->isVKDown(fabgl::VK_SPACE))  matrix_press(7, 4);
    if (kb->isVKDown(fabgl::VK_ESCAPE)) matrix_press(7, 7); // RUN/STOP
    if (kb->isVKDown(fabgl::VK_HOME))   matrix_press(6, 3); // CLR/HOME (Shift+HOME = CLR)

    if (kb->isVKDown(fabgl::VK_F1)) matrix_press_unshifted(0, 4);
    if (kb->isVKDown(fabgl::VK_F2)) matrix_press_shifted(0, 4);
    if (kb->isVKDown(fabgl::VK_F3)) matrix_press_unshifted(0, 5);
    if (kb->isVKDown(fabgl::VK_F4)) matrix_press_shifted(0, 5);
    if (kb->isVKDown(fabgl::VK_F5)) matrix_press_unshifted(0, 6);
    if (kb->isVKDown(fabgl::VK_F6)) matrix_press_shifted(0, 6);
    if (kb->isVKDown(fabgl::VK_F7)) matrix_press_unshifted(0, 3);
    if (kb->isVKDown(fabgl::VK_F8)) matrix_press_shifted(0, 3);

    /* Letters A..Z (check both lowercase and uppercase VirtualKeys) */
    struct KeyMapEntry { fabgl::VirtualKey lo; fabgl::VirtualKey hi; uint8_t pa; uint8_t pb; };
    static const KeyMapEntry alphaKeys[26] = {
        {fabgl::VK_a, fabgl::VK_A, 1, 2}, {fabgl::VK_b, fabgl::VK_B, 3, 4},
        {fabgl::VK_c, fabgl::VK_C, 2, 4}, {fabgl::VK_d, fabgl::VK_D, 2, 2},
        {fabgl::VK_e, fabgl::VK_E, 1, 6}, {fabgl::VK_f, fabgl::VK_F, 2, 5},
        {fabgl::VK_g, fabgl::VK_G, 3, 2}, {fabgl::VK_h, fabgl::VK_H, 3, 5},
        {fabgl::VK_i, fabgl::VK_I, 4, 1}, {fabgl::VK_j, fabgl::VK_J, 4, 2},
        {fabgl::VK_k, fabgl::VK_K, 4, 5}, {fabgl::VK_l, fabgl::VK_L, 5, 2},
        {fabgl::VK_m, fabgl::VK_M, 4, 4}, {fabgl::VK_n, fabgl::VK_N, 4, 7},
        {fabgl::VK_o, fabgl::VK_O, 4, 6}, {fabgl::VK_p, fabgl::VK_P, 5, 1},
        {fabgl::VK_q, fabgl::VK_Q, 7, 6}, {fabgl::VK_r, fabgl::VK_R, 2, 1},
        {fabgl::VK_s, fabgl::VK_S, 1, 5}, {fabgl::VK_t, fabgl::VK_T, 2, 6},
        {fabgl::VK_u, fabgl::VK_U, 3, 6}, {fabgl::VK_v, fabgl::VK_V, 3, 7},
        {fabgl::VK_w, fabgl::VK_W, 1, 1}, {fabgl::VK_x, fabgl::VK_X, 2, 7},
        {fabgl::VK_y, fabgl::VK_Y, 3, 1}, {fabgl::VK_z, fabgl::VK_Z, 1, 4},
    };
    for (int i = 0; i < 26; ++i) {
        if (kb->isVKDown(alphaKeys[i].lo) || kb->isVKDown(alphaKeys[i].hi)) {
            matrix_press(alphaKeys[i].pa, alphaKeys[i].pb);
        }
    }

    /* Unshifted digits 0..9 */
    if (kb->isVKDown(fabgl::VK_1)) matrix_press(7, 0);
    if (kb->isVKDown(fabgl::VK_2)) matrix_press(7, 3);
    if (kb->isVKDown(fabgl::VK_3)) matrix_press(1, 0);
    if (kb->isVKDown(fabgl::VK_4)) matrix_press(1, 3);
    if (kb->isVKDown(fabgl::VK_5)) matrix_press(2, 0);
    if (kb->isVKDown(fabgl::VK_6)) matrix_press(2, 3);
    if (kb->isVKDown(fabgl::VK_7)) matrix_press(3, 0);
    if (kb->isVKDown(fabgl::VK_8)) matrix_press(3, 3);
    if (kb->isVKDown(fabgl::VK_9)) matrix_press(4, 0);
    if (kb->isVKDown(fabgl::VK_0)) matrix_press(4, 3);

    /* Symbols that are UNSHIFTED on C64 (must clear both LSHIFT and RSHIFT when pressed via Shift on IT/US) */
    if (kb->isVKDown(fabgl::VK_PLUS) || kb->isVKDown(fabgl::VK_KP_PLUS))           matrix_press_unshifted(5, 0); // +
    if (kb->isVKDown(fabgl::VK_MINUS) || kb->isVKDown(fabgl::VK_KP_MINUS))         matrix_press_unshifted(5, 3); // -
    if (kb->isVKDown(fabgl::VK_ASTERISK) || kb->isVKDown(fabgl::VK_KP_MULTIPLY))   matrix_press_unshifted(6, 1); // * (Shift + + on IT)
    if (kb->isVKDown(fabgl::VK_SLASH) || kb->isVKDown(fabgl::VK_KP_DIVIDE))        matrix_press_unshifted(6, 7); // / (Shift + 7 on IT)
    if (kb->isVKDown(fabgl::VK_EQUALS))                                            matrix_press_unshifted(6, 5); // = (Shift + 0 on IT)
    if (kb->isVKDown(fabgl::VK_POUND) || kb->isVKDown(fabgl::VK_GRAVE_u))          matrix_press_unshifted(6, 0); // £ (Shift + 3 / ù on IT)
    if (kb->isVKDown(fabgl::VK_AT) || kb->isVKDown(fabgl::VK_GRAVE_o))             matrix_press_unshifted(5, 6); // @ (AltGr + ò / ò on IT)
    if (kb->isVKDown(fabgl::VK_COLON))                                             matrix_press_unshifted(5, 5); // : (Shift + . on IT)
    if (kb->isVKDown(fabgl::VK_SEMICOLON))                                         matrix_press_unshifted(6, 2); // ; (Shift + , on IT)
    if (kb->isVKDown(fabgl::VK_COMMA))                                             matrix_press_unshifted(5, 7); // ,
    if (kb->isVKDown(fabgl::VK_PERIOD) || kb->isVKDown(fabgl::VK_KP_PERIOD))       matrix_press_unshifted(5, 4); // .
    if (kb->isVKDown(fabgl::VK_CARET) || kb->isVKDown(fabgl::VK_GRAVE_i))          matrix_press_unshifted(6, 6); // ↑ / ^ (ì or Shift+ì on IT)
    if (kb->isVKDown(fabgl::VK_BACKSLASH) || kb->isVKDown(fabgl::VK_UNDERSCORE) ||
        kb->isVKDown(fabgl::VK_GRAVEACCENT) || kb->isVKDown(fabgl::VK_YEN))        matrix_press_unshifted(7, 1); // ← (\ or ¥ on JIS / Shift+- on IT)

    /* Symbols that are SHIFTED on C64 (must force C64 LSHIFT even if unshifted/AltGr on IT keyboard) */
    if (kb->isVKDown(fabgl::VK_EXCLAIM))                                           matrix_press_shifted(7, 0); // ! = Shift+1
    if (kb->isVKDown(fabgl::VK_QUOTEDBL))                                          matrix_press_shifted(7, 3); // " = Shift+2
    if (kb->isVKDown(fabgl::VK_HASH) || kb->isVKDown(fabgl::VK_GRAVE_a))           matrix_press_shifted(1, 0); // # = AltGr+à / à on IT
    if (kb->isVKDown(fabgl::VK_DOLLAR))                                            matrix_press_shifted(1, 3); // $ = Shift+4
    if (kb->isVKDown(fabgl::VK_PERCENT))                                           matrix_press_shifted(2, 0); // % = Shift+5
    if (kb->isVKDown(fabgl::VK_AMPERSAND))                                         matrix_press_shifted(2, 3); // & = Shift+6
    if (kb->isVKDown(fabgl::VK_QUOTE))                                             matrix_press_shifted(3, 0); // ' = unshifted ' on IT
    if (kb->isVKDown(fabgl::VK_LEFTPAREN))                                         matrix_press_shifted(3, 3); // ( = Shift+8
    if (kb->isVKDown(fabgl::VK_RIGHTPAREN))                                        matrix_press_shifted(4, 0); // ) = Shift+9
    if (kb->isVKDown(fabgl::VK_QUESTION))                                          matrix_press_shifted(6, 7); // ? = Shift+' on IT
    if (kb->isVKDown(fabgl::VK_LESS))                                              matrix_press_shifted(5, 7); // < = unshifted < on IT
    if (kb->isVKDown(fabgl::VK_GREATER))                                           matrix_press_shifted(5, 4); // > = Shift+< on IT
    if (kb->isVKDown(fabgl::VK_LEFTBRACKET) || kb->isVKDown(fabgl::VK_GRAVE_e) ||
        kb->isVKDown(fabgl::VK_LEFTBRACE))                                         matrix_press_shifted(5, 5); // [ = AltGr+è / è on IT
    if (kb->isVKDown(fabgl::VK_RIGHTBRACKET) || kb->isVKDown(fabgl::VK_ACUTE_e) ||
        kb->isVKDown(fabgl::VK_RIGHTBRACE))                                        matrix_press_shifted(6, 2); // ] = AltGr++ / é on IT
    if (kb->isVKDown(fabgl::VK_TILDE) || kb->isVKDown(fabgl::VK_VERTICALBAR))      matrix_press_shifted(6, 6); // π = AltGr+5 / Shift+\ on IT
}

static void handle_osd_input(fabgl::Keyboard * kb)
{
    if (!kb || !kb->isKeyboardAvailable()) {
        return;
    }

    if (s_browserView == VIEW_MAIN_MENU) {
        fabgl::VirtualKeyItem item;
        bool redrawMain = false;
        if (s_stateUiDirty) {
            s_stateUiDirty = false;
            redrawMain     = true;
        }
        if (s_useBleInput && fabgl::BLEHIDHost::connectedDevices() != s_lastBleConnCount) {
            redrawMain = true;
        }
        while (kb->virtualKeyAvailable() > 0) {
            if (!kb->getNextVirtualKey(&item, 0)) {
                break;
            }
            if (!item.down) {
                continue;
            }
            if (item.vk == fabgl::VK_ESCAPE) {
                c64_bridge_set_menu_open(false);
                return;
            }
            if (item.vk == fabgl::VK_UP || item.vk == fabgl::VK_KP_UP) {
                s_mainMenuIdx = (s_mainMenuIdx > 0) ? (s_mainMenuIdx - 1) : (MAIN_MENU_COUNT - 1);
                redrawMain = true;
            } else if (item.vk == fabgl::VK_DOWN || item.vk == fabgl::VK_KP_DOWN) {
                s_mainMenuIdx = (s_mainMenuIdx + 1) % MAIN_MENU_COUNT;
                redrawMain = true;
            } else if (item.vk == fabgl::VK_RETURN || item.vk == fabgl::VK_KP_ENTER ||
                       item.vk == fabgl::VK_RIGHT || item.vk == fabgl::VK_KP_RIGHT) {
                switch (s_mainMenuIdx) {
                case 0: // SD Card Explorer
                    if (!s_sdMounted && !mount_sdcard()) {
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "SD card not mounted!");
                        redrawMain = true;
                    } else {
                        scan_sd_directory();
                        render_osd_menu();
                        return;
                    }
                    break;
                case 1: // Save States
                    if (!s_sdMounted && !mount_sdcard()) {
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "SD card not mounted!");
                        redrawMain = true;
                    } else {
                        s_browserView     = VIEW_STATES;
                        s_stateActionMode = false;
                        s_stateActionIdx  = 0;
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "Select slot & press ENTER");
                        render_states_osd();
                        return;
                    }
                    break;
                case 2: // Screenshot
                    s_browserView = VIEW_SCREENSHOT;
                    scan_screenshots_dir();
                    snprintf(s_statusMsg, sizeof(s_statusMsg), "ENTER:Capture or View BMP");
                    render_screenshot_osd();
                    return;
                case 3: // Configuration
                    s_browserView      = VIEW_CONFIG;
                    s_vgaConfirmActive = false;
                    s_vgaLastSecShown  = -1;
                    snprintf(s_statusMsg, sizeof(s_statusMsg), "LT/RT/ENTER to change option");
                    render_config_osd();
                    return;
                case 4: // Wi-Fi File Manager
                    if (!s_sdMounted && !mount_sdcard()) {
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "SD card not mounted!");
                        redrawMain = true;
                    } else {
                        disk_cache_clear();
                        s_browserView = VIEW_WIFI;
                        s_wifiMenuIdx = 0;
                        WifiFilemanStatus wst;
                        wifi_fileman_get_status(&wst);
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "Press ENTER to start Web Server");
                        render_wifi_osd(wst);
                        return;
                    }
                    break;
                case 5: // Bluetooth (BLE)
                    s_browserView     = VIEW_BLUETOOTH;
                    s_btMenuIdx       = 0;
                    s_btConfirmSwitch = false;
                    snprintf(s_statusMsg, sizeof(s_statusMsg), "PS/2 & BLE wireless settings");
                    render_bluetooth_osd();
                    return;
                case 6: // System
                    s_browserView      = VIEW_SYSTEM;
                    s_sysMenuIdx       = 0;
                    s_sysConfirmReboot = false;
                    snprintf(s_statusMsg, sizeof(s_statusMsg), "Machine reset & cartridge control");
                    render_system_osd();
                    return;
                default:
                    break;
                }
            }
        }
        if (redrawMain) {
            render_main_menu_osd();
        }
        return;
    }

    if (s_browserView == VIEW_WIFI) {
        wifi_fileman_poll();
        WifiFilemanStatus st;
        wifi_fileman_get_status(&st);
        bool redrawWifi = (st.revision != s_wifiLastRev);
        if (s_stateUiDirty) {
            s_stateUiDirty = false;
            redrawWifi     = true;
        }

        fabgl::VirtualKeyItem item;
        while (kb->virtualKeyAvailable() > 0) {
            if (!kb->getNextVirtualKey(&item, 0)) {
                break;
            }
            if (!item.down) {
                continue;
            }
            if (item.vk == fabgl::VK_ESCAPE || item.vk == fabgl::VK_BACKSPACE) {
                wifi_fileman_stop();
                disk_cache_clear();
                s_browserView = VIEW_MAIN_MENU;
                snprintf(s_statusMsg, sizeof(s_statusMsg), "Wi-Fi stopped");
                render_main_menu_osd();
                return;
            }
            if (item.vk == fabgl::VK_UP || item.vk == fabgl::VK_KP_UP ||
                item.vk == fabgl::VK_DOWN || item.vk == fabgl::VK_KP_DOWN) {
                s_wifiMenuIdx = (s_wifiMenuIdx == 0) ? 1 : 0;
                redrawWifi = true;
            } else if (item.vk == fabgl::VK_RETURN || item.vk == fabgl::VK_KP_ENTER) {
                wifi_fileman_get_status(&st);
                if (s_wifiMenuIdx == 0) {
                    if (st.state != WIFI_FM_OFF && st.state != WIFI_FM_ERROR) {
                        wifi_fileman_stop();
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "Wi-Fi server stopped");
                    } else {
                        wifi_fileman_start(s_curDir, false);
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "Starting Wi-Fi server...");
                    }
                } else {
                    wifi_fileman_stop();
                    wifi_fileman_start(s_curDir, true);
                    snprintf(s_statusMsg, sizeof(s_statusMsg), "Starting SoftAP mode...");
                }
                wifi_fileman_get_status(&st);
                redrawWifi = true;
            }
        }
        if (redrawWifi) {
            render_wifi_osd(st);
        }
        return;
    }

    if (s_browserView == VIEW_STATES) {
        bool redrawStates = false;
        if (s_stateUiDirty) {
            s_stateUiDirty = false;
            redrawStates   = true;
        }
        fabgl::VirtualKeyItem item;
        while (kb->virtualKeyAvailable() > 0) {
            if (!kb->getNextVirtualKey(&item, 0)) {
                break;
            }
            if (!item.down) {
                continue;
            }
            if (s_stateActionMode) {
                if (item.vk == fabgl::VK_ESCAPE || item.vk == fabgl::VK_BACKSPACE) {
                    s_stateActionMode = false;
                    redrawStates = true;
                } else if (item.vk == fabgl::VK_LEFT || item.vk == fabgl::VK_KP_LEFT ||
                           item.vk == fabgl::VK_UP || item.vk == fabgl::VK_KP_UP) {
                    s_stateActionIdx = (s_stateActionIdx + 3) % 4;
                    redrawStates = true;
                } else if (item.vk == fabgl::VK_RIGHT || item.vk == fabgl::VK_KP_RIGHT ||
                           item.vk == fabgl::VK_DOWN || item.vk == fabgl::VK_KP_DOWN) {
                    s_stateActionIdx = (s_stateActionIdx + 1) % 4;
                    redrawStates = true;
                } else if (item.vk == fabgl::VK_RETURN || item.vk == fabgl::VK_KP_ENTER) {
                    char path[256];
                    savestate_build_slot_path("/sdcard/c64/saves", active_game_label(),
                                              s_stateSlot + 1, path, sizeof(path));
                    uint32_t sz = 0;
                    const bool exists = s_sdMounted && savestate_slot_exists(path, &sz);

                    if (s_stateActionIdx == 3) { // BACK
                        s_stateActionMode = false;
                        redrawStates = true;
                    } else if (s_stateReqOp == 0) {
                        if (s_stateActionIdx == 0) { // LOAD
                            if (exists) {
                                snprintf(s_statusMsg, sizeof(s_statusMsg), "Loading Slot %d...", s_stateSlot + 1);
                                s_stateReqSlot     = s_stateSlot + 1;
                                s_stateReqCloseOsd = true;
                                s_stateReqOp       = 2;
                                s_stateActionMode  = false;
                            } else {
                                snprintf(s_statusMsg, sizeof(s_statusMsg), "Slot %d is empty!", s_stateSlot + 1);
                            }
                            redrawStates = true;
                        } else if (s_stateActionIdx == 1) { // SAVE
                            snprintf(s_statusMsg, sizeof(s_statusMsg), "Saving Slot %d...", s_stateSlot + 1);
                            s_stateReqSlot     = s_stateSlot + 1;
                            s_stateReqCloseOsd = false;
                            s_stateReqOp       = 1;
                            s_stateActionMode  = false;
                            redrawStates       = true;
                        } else if (s_stateActionIdx == 2) { // DELETE
                            if (exists) {
                                snprintf(s_statusMsg, sizeof(s_statusMsg), "Deleting Slot %d...", s_stateSlot + 1);
                                s_stateReqSlot     = s_stateSlot + 1;
                                s_stateReqCloseOsd = false;
                                s_stateReqOp       = 3;
                                s_stateActionMode  = false;
                            } else {
                                snprintf(s_statusMsg, sizeof(s_statusMsg), "Slot %d already empty!", s_stateSlot + 1);
                            }
                            redrawStates = true;
                        }
                    }
                }
            } else {
                if (item.vk == fabgl::VK_ESCAPE || item.vk == fabgl::VK_BACKSPACE) {
                    s_browserView = VIEW_MAIN_MENU;
                    snprintf(s_statusMsg, sizeof(s_statusMsg), "UP/DN:Move | ENTER:Open | F12:Close");
                    render_main_menu_osd();
                    return;
                }
                if (item.vk == fabgl::VK_UP || item.vk == fabgl::VK_KP_UP) {
                    s_stateSlot = (s_stateSlot > 0) ? (s_stateSlot - 1) : (SAVESTATE_NUM_SLOTS - 1);
                    redrawStates = true;
                } else if (item.vk == fabgl::VK_DOWN || item.vk == fabgl::VK_KP_DOWN) {
                    s_stateSlot = (s_stateSlot + 1) % SAVESTATE_NUM_SLOTS;
                    redrawStates = true;
                } else if (item.vk == fabgl::VK_RETURN || item.vk == fabgl::VK_KP_ENTER ||
                           item.vk == fabgl::VK_RIGHT || item.vk == fabgl::VK_KP_RIGHT) {
                    char path[256];
                    savestate_build_slot_path("/sdcard/c64/saves", active_game_label(),
                                              s_stateSlot + 1, path, sizeof(path));
                    uint32_t sz = 0;
                    const bool exists = s_sdMounted && savestate_slot_exists(path, &sz);
                    s_stateActionMode = true;
                    s_stateActionIdx  = exists ? 0 : 1; // Default LOAD if saved, SAVE if empty
                    redrawStates      = true;
                }
            }
        }
        if (redrawStates) {
            render_states_osd();
        }
        return;
    }

    if (s_browserView == VIEW_SCREENSHOT_PREVIEW) {
        fabgl::VirtualKeyItem item;
        while (kb->virtualKeyAvailable() > 0) {
            if (!kb->getNextVirtualKey(&item, 0)) {
                break;
            }
            if (!item.down) {
                continue;
            }
            if (item.vk == fabgl::VK_ESCAPE || item.vk == fabgl::VK_BACKSPACE ||
                item.vk == fabgl::VK_RETURN || item.vk == fabgl::VK_KP_ENTER) {
                exit_screenshot_preview(true);
                return;
            }
            if (item.vk == fabgl::VK_LEFT || item.vk == fabgl::VK_KP_LEFT ||
                item.vk == fabgl::VK_UP || item.vk == fabgl::VK_KP_UP) {
                if (s_snapCount > 0) {
                    const int prev = (s_previewIdx > 0) ? (s_previewIdx - 1) : (s_snapCount - 1);
                    if (!enter_screenshot_preview(prev)) {
                        render_screenshot_osd();
                    }
                    return;
                }
            } else if (item.vk == fabgl::VK_RIGHT || item.vk == fabgl::VK_KP_RIGHT ||
                       item.vk == fabgl::VK_DOWN || item.vk == fabgl::VK_KP_DOWN) {
                if (s_snapCount > 0) {
                    const int next = (s_previewIdx + 1) % s_snapCount;
                    if (!enter_screenshot_preview(next)) {
                        render_screenshot_osd();
                    }
                    return;
                }
            }
        }
        return;
    }

    if (s_browserView == VIEW_SCREENSHOT) {
        bool redrawSnap = false;
        if (s_stateUiDirty) {
            s_stateUiDirty = false;
            scan_screenshots_dir();
            redrawSnap = true;
        }
        fabgl::VirtualKeyItem item;
        while (kb->virtualKeyAvailable() > 0) {
            if (!kb->getNextVirtualKey(&item, 0)) {
                break;
            }
            if (!item.down) {
                continue;
            }
            if (item.vk == fabgl::VK_ESCAPE || item.vk == fabgl::VK_BACKSPACE) {
                s_browserView = VIEW_MAIN_MENU;
                snprintf(s_statusMsg, sizeof(s_statusMsg), "UP/DN:Move | ENTER:Open | F12:Close");
                render_main_menu_osd();
                return;
            }
            if (item.vk == fabgl::VK_UP || item.vk == fabgl::VK_KP_UP) {
                if (s_snapSelIdx > 0) {
                    --s_snapSelIdx;
                    redrawSnap = true;
                }
            } else if (item.vk == fabgl::VK_DOWN || item.vk == fabgl::VK_KP_DOWN) {
                if (s_snapSelIdx < s_snapCount) {
                    ++s_snapSelIdx;
                    redrawSnap = true;
                }
            } else if (item.vk == fabgl::VK_RETURN || item.vk == fabgl::VK_KP_ENTER ||
                       item.vk == fabgl::VK_RIGHT || item.vk == fabgl::VK_KP_RIGHT) {
                if (s_snapSelIdx == 0) {
                    if (!s_sdMounted && !mount_sdcard()) {
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "SD card not mounted!");
                        redrawSnap = true;
                    } else if (s_stateReqOp == 0) {
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "Saving screenshot...");
                        s_stateReqOp = 4;
                        redrawSnap   = true;
                    }
                } else {
                    if (enter_screenshot_preview(s_snapSelIdx - 1)) {
                        return;
                    }
                    redrawSnap = true;
                }
            }
        }
        if (redrawSnap) {
            render_screenshot_osd();
        }
        return;
    }

    if (s_browserView == VIEW_CONFIG) {
        bool redrawConfig = false;
        if (s_stateUiDirty) {
            s_stateUiDirty = false;
            redrawConfig   = true;
        }
        if (s_vgaConfirmActive) {
            const int64_t nowUs = esp_timer_get_time();
            if (nowUs >= s_vgaConfirmDeadlineUs) {
                s_use60HzVga       = s_vgaPrev60Hz;
                s_vgaConfirmActive = false;
                s_vgaLastSecShown  = -1;
                apply_vga_mode_on_core1(s_use60HzVga);
                snprintf(s_statusMsg, sizeof(s_statusMsg), "VGA timing reverted (timeout)");
                redrawConfig = true;
            } else {
                const int secRem = (int)((s_vgaConfirmDeadlineUs - nowUs + 999999LL) / 1000000LL);
                if (secRem != s_vgaLastSecShown) {
                    s_vgaLastSecShown = secRem;
                    redrawConfig = true;
                }
            }
        }

        fabgl::VirtualKeyItem item;
        while (kb->virtualKeyAvailable() > 0) {
            if (!kb->getNextVirtualKey(&item, 0)) {
                break;
            }
            if (!item.down) {
                continue;
            }

            if (s_vgaConfirmActive) {
                if (item.vk == fabgl::VK_RETURN || item.vk == fabgl::VK_KP_ENTER) {
                    s_vgaConfirmActive = false;
                    s_vgaLastSecShown  = -1;
                    save_preferences();
                    snprintf(s_statusMsg, sizeof(s_statusMsg), "VGA timing saved -> %s",
                             s_use60HzVga ? "60Hz" : "75Hz");
                    redrawConfig = true;
                } else if (item.vk == fabgl::VK_ESCAPE || item.vk == fabgl::VK_BACKSPACE ||
                           item.vk == fabgl::VK_LEFT || item.vk == fabgl::VK_KP_LEFT ||
                           item.vk == fabgl::VK_RIGHT || item.vk == fabgl::VK_KP_RIGHT ||
                           item.vk == fabgl::VK_SPACE) {
                    s_use60HzVga       = s_vgaPrev60Hz;
                    s_vgaConfirmActive = false;
                    s_vgaLastSecShown  = -1;
                    apply_vga_mode_on_core1(s_use60HzVga);
                    snprintf(s_statusMsg, sizeof(s_statusMsg), "VGA timing reverted");
                    redrawConfig = true;
                }
                continue;
            }

            if (item.vk == fabgl::VK_ESCAPE || item.vk == fabgl::VK_BACKSPACE) {
                s_browserView = VIEW_MAIN_MENU;
                snprintf(s_statusMsg, sizeof(s_statusMsg), "UP/DN:Move | ENTER:Open | F12:Close");
                render_main_menu_osd();
                return;
            }
            if (item.vk == fabgl::VK_UP || item.vk == fabgl::VK_KP_UP) {
                s_settingsIdx = (s_settingsIdx > 0) ? (s_settingsIdx - 1) : (SETTINGS_ITEM_COUNT - 1);
                redrawConfig = true;
            } else if (item.vk == fabgl::VK_DOWN || item.vk == fabgl::VK_KP_DOWN) {
                s_settingsIdx = (s_settingsIdx + 1) % SETTINGS_ITEM_COUNT;
                redrawConfig = true;
            } else {
                const bool goLeft = (item.vk == fabgl::VK_LEFT || item.vk == fabgl::VK_KP_LEFT);
                const bool goRight = (item.vk == fabgl::VK_RIGHT || item.vk == fabgl::VK_KP_RIGHT ||
                                      item.vk == fabgl::VK_RETURN || item.vk == fabgl::VK_KP_ENTER ||
                                      item.vk == fabgl::VK_SPACE);
                if (goLeft || goRight) {
                    const int step = goLeft ? -1 : 1;
                    switch (s_settingsIdx) {
                    case 0: // Video Palette
                        s_videoPalette = (uint8_t)(((int)s_videoPalette + step + C64_PAL_COUNT) % C64_PAL_COUNT);
                        apply_video_palette(s_videoPalette, true);
                        save_preferences();
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "Palette -> %s",
                                 c64_palette_name(s_videoPalette));
                        break;
                    case 1: // VGA Timing (8-second auto-revert confirmation)
                        s_vgaPrev60Hz          = s_use60HzVga;
                        s_use60HzVga           = !s_use60HzVga;
                        apply_vga_mode_on_core1(s_use60HzVga);
                        s_vgaConfirmActive     = true;
                        s_vgaConfirmDeadlineUs = esp_timer_get_time() + 8000000LL;
                        s_vgaLastSecShown      = 8;
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "Press ENTER within 8s to keep");
                        break;
                    case 2: // SID Model (6581 / 8580)
                        s_sidModel8580 = !s_sidModel8580;
                        c64_set_sid_model(s_sidModel8580);
                        save_preferences();
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "SID Model -> %s",
                                 s_sidModel8580 ? "MOS8580" : "MOS6581");
                        break;
                    case 3: { // Audio Volume (0..100%, step 10)
                        int v = (int)s_audioVolumePct + (step * 10);
                        if (v < 0) v = 100;
                        if (v > 100) v = 0;
                        s_audioVolumePct = (uint8_t)v;
                        save_preferences();
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "Audio Volume -> %u%%",
                                 (unsigned)s_audioVolumePct);
                        break;
                    }
                    case 4: // Audio Mute
                        s_audioMuted = !s_audioMuted;
                        save_preferences();
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "Audio Mute -> %s",
                                 s_audioMuted ? "ON" : "OFF");
                        break;
                    case 5: // Warp Mode (non-persistent)
                        s_warpMode = !s_warpMode;
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "Warp Mode -> %s",
                                 s_warpMode ? "ON" : "OFF");
                        break;
                    case 6: // Keyboard layout
                        s_kbdLayout = c64_kbd_layout_step(s_kbdLayout, step);
                        kb->setLayout(c64_kbd_layout_fabgl(s_kbdLayout));
                        save_preferences();
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "Keyboard -> %s",
                                 c64_kbd_layout_label(s_kbdLayout));
                        break;
                    case 7: // Joystick Port
                        emu_SwapJoysticks(0);
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "Joystick -> Port %d",
                                 emu_SwapJoysticks(1));
                        break;
                    case 8: // Mouse Port 1 mode
                        s_mouseMode = (uint8_t)(((int)s_mouseMode + step + C64_MOUSE_MODE_COUNT) % C64_MOUSE_MODE_COUNT);
                        mouse_emu_set_mode(static_cast<C64MouseMode>(s_mouseMode));
                        save_preferences();
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "Mouse Port 1 -> %s",
                                 mouse_emu_mode_name(static_cast<C64MouseMode>(s_mouseMode)));
                        break;
                    case 9: // Serial Perf log
                        s_perfLogEnabled = !s_perfLogEnabled;
                        save_preferences();
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "Serial Perf -> %s",
                                 s_perfLogEnabled ? "ON" : "OFF");
                        break;
                    default:
                        break;
                    }
                    redrawConfig = true;
                }
            }
        }
        if (redrawConfig) {
            render_config_osd();
        }
        return;
    }

    if (s_browserView == VIEW_BLUETOOTH) {
        bool redrawBt = false;
        if (s_stateUiDirty) {
            s_stateUiDirty = false;
            redrawBt       = true;
        }
        if (s_useBleInput &&
            (fabgl::BLEHIDHost::connectedDevices() != s_lastBleConnCount ||
             ble_gamepad_connected() != s_lastBleGamepadConn)) {
            redrawBt = true;
        }
        fabgl::VirtualKeyItem item;
        while (kb->virtualKeyAvailable() > 0) {
            if (!kb->getNextVirtualKey(&item, 0)) {
                break;
            }
            if (!item.down) {
                continue;
            }
            if (s_btConfirmSwitch) {
                if (item.vk == fabgl::VK_RETURN || item.vk == fabgl::VK_KP_ENTER) {
                    s_useBleInput     = !s_useBleInput;
                    s_btConfirmSwitch = false;
                    save_preferences();
                    snprintf(s_statusMsg, sizeof(s_statusMsg), "Input -> %s! Rebooting...",
                             s_useBleInput ? "BLE Wireless" : "PS/2");
                    render_bluetooth_osd();
                    vTaskDelay(pdMS_TO_TICKS(800));
                    esp_restart();
                    return;
                } else if (item.vk == fabgl::VK_ESCAPE || item.vk == fabgl::VK_BACKSPACE) {
                    s_btConfirmSwitch = false;
                    redrawBt = true;
                }
                continue;
            }

            if (item.vk == fabgl::VK_ESCAPE || item.vk == fabgl::VK_BACKSPACE) {
                s_browserView = VIEW_MAIN_MENU;
                snprintf(s_statusMsg, sizeof(s_statusMsg), "UP/DN:Move | ENTER:Open | F12:Close");
                render_main_menu_osd();
                return;
            }
            if (item.vk == fabgl::VK_UP || item.vk == fabgl::VK_KP_UP ||
                item.vk == fabgl::VK_DOWN || item.vk == fabgl::VK_KP_DOWN) {
                s_btMenuIdx = (s_btMenuIdx == 0) ? 1 : 0;
                redrawBt = true;
            } else if (item.vk == fabgl::VK_RETURN || item.vk == fabgl::VK_KP_ENTER) {
                if (s_btMenuIdx == 0) {
                    s_btConfirmSwitch = true;
                    redrawBt = true;
                } else {
                    if (s_useBleInput) {
                        fabgl::BLEHIDHost::forgetDevices();
                        s_lastBleConnCount = 0;
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "BLE bonds cleared - pair now!");
                    } else {
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "Switch to BLE mode first");
                    }
                    redrawBt = true;
                }
            }
        }
        if (redrawBt) {
            render_bluetooth_osd();
        }
        return;
    }

    if (s_browserView == VIEW_SYSTEM) {
        bool redrawSys = false;
        if (s_stateUiDirty) {
            s_stateUiDirty = false;
            redrawSys      = true;
        }
        fabgl::VirtualKeyItem item;
        while (kb->virtualKeyAvailable() > 0) {
            if (!kb->getNextVirtualKey(&item, 0)) {
                break;
            }
            if (!item.down) {
                continue;
            }
            if (s_sysConfirmReboot) {
                if (item.vk == fabgl::VK_RETURN || item.vk == fabgl::VK_KP_ENTER) {
                    s_sysConfirmReboot = false;
                    snprintf(s_statusMsg, sizeof(s_statusMsg), "Rebooting ESP32...");
                    render_system_osd();
                    vTaskDelay(pdMS_TO_TICKS(500));
                    esp_restart();
                    return;
                } else if (item.vk == fabgl::VK_ESCAPE || item.vk == fabgl::VK_BACKSPACE) {
                    s_sysConfirmReboot = false;
                    redrawSys = true;
                }
                continue;
            }

            if (item.vk == fabgl::VK_ESCAPE || item.vk == fabgl::VK_BACKSPACE) {
                s_browserView = VIEW_MAIN_MENU;
                snprintf(s_statusMsg, sizeof(s_statusMsg), "UP/DN:Move | ENTER:Open | F12:Close");
                render_main_menu_osd();
                return;
            }
            if (item.vk == fabgl::VK_UP || item.vk == fabgl::VK_KP_UP) {
                s_sysMenuIdx = (s_sysMenuIdx > 0) ? (s_sysMenuIdx - 1) : 2;
                redrawSys = true;
            } else if (item.vk == fabgl::VK_DOWN || item.vk == fabgl::VK_KP_DOWN) {
                s_sysMenuIdx = (s_sysMenuIdx + 1) % 3;
                redrawSys = true;
            } else if (item.vk == fabgl::VK_RETURN || item.vk == fabgl::VK_KP_ENTER) {
                if (s_sysMenuIdx == 0) { // Cold Reset C64
                    s_hasPendingPrg    = false;
                    s_coldResetPending = true;
                    s_browserView      = VIEW_MAIN_MENU;
                    s_osdVisible       = false;
                    kb->emptyVirtualKeyQueue();
                    return;
                } else if (s_sysMenuIdx == 1) { // Eject Cartridge
                    if (cart_is_loaded()) {
                        cart_unload();
                        s_hasPendingPrg    = false;
                        s_coldResetPending = true;
                        s_browserView      = VIEW_MAIN_MENU;
                        s_osdVisible       = false;
                        kb->emptyVirtualKeyQueue();
                        return;
                    } else {
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "No cartridge currently loaded");
                        redrawSys = true;
                    }
                } else { // Reboot ESP32
                    s_sysConfirmReboot = true;
                    redrawSys = true;
                }
            }
        }
        if (redrawSys) {
            render_system_osd();
        }
        return;
    }

    /* SD Card Explorer (VIEW_SD_DIR / VIEW_DISK / VIEW_T64) — zero F1..F11 direct shortcuts */
    fabgl::VirtualKeyItem item;
    bool needRedraw = false;
    if (s_stateUiDirty) {
        s_stateUiDirty = false;
        needRedraw     = true;
    }

    while (kb->virtualKeyAvailable() > 0) {
        if (!kb->getNextVirtualKey(&item, 0)) {
            break;
        }
        if (!item.down) {
            continue;
        }

        switch (item.vk) {
            case fabgl::VK_ESCAPE:
                s_browserView = VIEW_MAIN_MENU;
                snprintf(s_statusMsg, sizeof(s_statusMsg), "UP/DN:Move | ENTER:Open | F12:Close");
                render_main_menu_osd();
                return;

            case fabgl::VK_UP:
            case fabgl::VK_KP_UP:
                if (s_selIndex > 0) {
                    --s_selIndex;
                    needRedraw = true;
                }
                break;

            case fabgl::VK_DOWN:
            case fabgl::VK_KP_DOWN:
                if (s_selIndex + 1 < s_entryCount) {
                    ++s_selIndex;
                    needRedraw = true;
                }
                break;

            case fabgl::VK_PAGEUP:
            case fabgl::VK_LEFT:
                if (s_selIndex > 0) {
                    s_selIndex = (s_selIndex > 10) ? (s_selIndex - 10) : 0;
                    needRedraw = true;
                }
                break;

            case fabgl::VK_PAGEDOWN:
            case fabgl::VK_RIGHT:
                if (s_entryCount > 0 && s_selIndex + 1 < s_entryCount) {
                    s_selIndex += 10;
                    if (s_selIndex >= s_entryCount) {
                        s_selIndex = s_entryCount - 1;
                    }
                    needRedraw = true;
                }
                break;

            case fabgl::VK_BACKSPACE:
                if (s_browserView != VIEW_SD_DIR) {
                    scan_sd_directory();
                    needRedraw = true;
                } else if (strcmp(s_curDir, C64_SD_ROOT) != 0) {
                    ascend_sd_cur_dir();
                    scan_sd_directory();
                    needRedraw = true;
                } else {
                    s_browserView = VIEW_MAIN_MENU;
                    snprintf(s_statusMsg, sizeof(s_statusMsg), "UP/DN:Move | ENTER:Open | F12:Close");
                    render_main_menu_osd();
                    return;
                }
                break;

            case fabgl::VK_RETURN:
            case fabgl::VK_KP_ENTER:
                if (s_entryCount <= 0 || s_selIndex < 0 || s_selIndex >= s_entryCount) {
                    break;
                }
                {
                    const BrowserEntry & sel = s_entries[s_selIndex];
                    if (sel.kind == ENTRY_PARENT_DIR) {
                        if (s_browserView != VIEW_SD_DIR) {
                            scan_sd_directory();
                        } else {
                            ascend_sd_cur_dir();
                            scan_sd_directory();
                        }
                        needRedraw = true;
                    } else if (sel.kind == ENTRY_CRT_EJECT) {
                        cart_unload();
                        s_hasPendingPrg    = false;
                        s_coldResetPending = true;
                        s_browserView      = VIEW_MAIN_MENU;
                        s_osdVisible       = false;
                        kb->emptyVirtualKeyQueue();
                        return;
                    } else if (sel.kind == ENTRY_DIR) {
                        char nextDir[256];
                        snprintf(nextDir, sizeof(nextDir), "%.188s/%.63s", s_curDir, sel.name);
                        snprintf(s_curDir, sizeof(s_curDir), "%s", nextDir);
                        scan_sd_directory();
                        needRedraw = true;
                    } else if (sel.kind == ENTRY_D64_FILE || sel.kind == ENTRY_D81_FILE) {
                        snprintf(s_mountedD64, sizeof(s_mountedD64), "%.188s/%.63s", s_curDir, sel.name);
                        s_mountedT64[0] = '\0';
                        snprintf(s_selectedFile, sizeof(s_selectedFile), "%s", sel.name);
                        s_browserView = VIEW_DISK;
                        scan_d64_image(s_mountedD64);
                        needRedraw = true;
                    } else if (sel.kind == ENTRY_T64_FILE) {
                        snprintf(s_mountedT64, sizeof(s_mountedT64), "%.188s/%.63s", s_curDir, sel.name);
                        s_mountedD64[0] = '\0';
                        disk_cache_clear();
                        snprintf(s_selectedFile, sizeof(s_selectedFile), "%s", sel.name);
                        s_browserView = VIEW_T64;
                        scan_t64_image(s_mountedT64);
                        needRedraw = true;
                    } else if (sel.kind == ENTRY_PRG_FILE) {
                        char fullPath[384];
                        snprintf(fullPath, sizeof(fullPath), "%.250s/%.63s", s_curDir, sel.name);
                        snprintf(s_selectedFile, sizeof(s_selectedFile), "%s", sel.name);
                        s_mountedD64[0] = '\0';
                        s_mountedT64[0] = '\0';
                        disk_cache_clear();
                        if (stage_prg_from_file(fullPath)) {
                            s_browserView = VIEW_MAIN_MENU;
                            s_osdVisible  = false;
                            kb->emptyVirtualKeyQueue();
                            return;
                        }
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "Error loading PRG!");
                        needRedraw = true;
                    } else if (sel.kind == ENTRY_D64_PRG) {
                        snprintf(s_selectedFile, sizeof(s_selectedFile), "%s", sel.name);
                        if (stage_prg_from_d64(s_mountedD64, sel.d64Track, sel.d64Sector)) {
                            s_browserView = VIEW_MAIN_MENU;
                            s_osdVisible  = false;
                            kb->emptyVirtualKeyQueue();
                            return;
                        }
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "Error reading disk track!");
                        needRedraw = true;
                    } else if (sel.kind == ENTRY_T64_PRG) {
                        snprintf(s_selectedFile, sizeof(s_selectedFile), "%s", sel.name);
                        if (stage_prg_from_t64(s_mountedT64, sel.t64Offset, sel.t64LoadAddr, sel.t64Len)) {
                            s_browserView = VIEW_MAIN_MENU;
                            s_osdVisible  = false;
                            kb->emptyVirtualKeyQueue();
                            return;
                        }
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "Error reading T64 entry!");
                        needRedraw = true;
                    } else if (sel.kind == ENTRY_CRT_FILE) {
                        char fullPath[384];
                        snprintf(fullPath, sizeof(fullPath), "%.250s/%.63s", s_curDir, sel.name);
                        char errBuf[41] = {0};
                        if (cart_load_crt(fullPath, errBuf, sizeof(errBuf))) {
                            snprintf(s_selectedFile, sizeof(s_selectedFile), "%s", sel.name);
                            s_mountedD64[0]    = '\0';
                            s_mountedT64[0]    = '\0';
                            disk_cache_clear();
                            s_hasPendingPrg    = false;
                            s_coldResetPending = true;
                            s_browserView      = VIEW_MAIN_MENU;
                            s_osdVisible       = false;
                            kb->emptyVirtualKeyQueue();
                            return;
                        }
                        snprintf(s_statusMsg, sizeof(s_statusMsg), "%.40s",
                                 errBuf[0] ? errBuf : "Error loading CRT!");
                        needRedraw = true;
                    }
                }
                break;

            default:
                break;
        }
    }

    if (needRedraw) {
        render_osd_menu();
    }
}

/* =========================================================================
 * Scanline Nibble-Packing Helper (320 indices -> 160 bytes in internal SRAM)
 * ========================================================================= */
static inline void pack_line_to_sram(int line, const uint8_t * src)
{
    if (line < 0 || line >= C64_VGA_HEIGHT || !s_packedScanlines || !src) {
        return;
    }
    uint8_t * const dstBytes = s_packedScanlines + line * C64_PACKED_STRIDE;
    if (((reinterpret_cast<uintptr_t>(src) | reinterpret_cast<uintptr_t>(dstBytes)) & 3u) == 0) {
        const uint32_t * src32 = reinterpret_cast<const uint32_t *>(src);
        uint32_t *       dst32 = reinterpret_cast<uint32_t *>(dstBytes);
        for (int i = 0; i < (C64_VGA_WIDTH / 8); ++i) {
            const uint32_t idxA = src32[i * 2];
            const uint32_t idxB = src32[i * 2 + 1];
            const uint32_t lo16 = (idxA & 0x0Fu) | ((idxA >> 4) & 0xF0u) |
                                  ((idxA >> 8) & 0x0F00u) | ((idxA >> 12) & 0xF000u);
            const uint32_t hi16 = (idxB & 0x0Fu) | ((idxB >> 4) & 0xF0u) |
                                  ((idxB >> 8) & 0x0F00u) | ((idxB >> 12) & 0xF000u);
            dst32[i] = lo16 | (hi16 << 16);
        }
    } else if ((reinterpret_cast<uintptr_t>(src) & 3u) == 0) {
        const uint32_t * src32 = reinterpret_cast<const uint32_t *>(src);
        uint16_t *       dst16 = reinterpret_cast<uint16_t *>(dstBytes);
        for (int i = 0; i < (C64_VGA_WIDTH / 4); ++i) {
            const uint32_t idx4 = src32[i];
            const uint32_t b0   = (idx4 & 0x0Fu) | ((idx4 >> 4) & 0xF0u);
            const uint32_t b1   = ((idx4 >> 16) & 0x0Fu) | ((idx4 >> 20) & 0xF0u);
            dst16[i]            = (uint16_t)(b0 | (b1 << 8));
        }
    } else {
        for (int x = 0, j = 0; x < C64_VGA_WIDTH; x += 2, ++j) {
            dstBytes[j] = (uint8_t)((src[x] & 0x0Fu) | ((src[x + 1] & 0x0Fu) << 4));
        }
    }
}

/* =========================================================================
 * Public C/C++ Bridge API Implementation
 * ========================================================================= */
extern "C" {

void c64_bridge_init(void)
{
    ESP_LOGI(TAG, "Initializing C64 FabGL2 hardware bridge (TTGO VGA32)...");

    if (!s_diskCacheMutex) {
        s_diskCacheMutex = xSemaphoreCreateMutex();
    }
    load_preferences();
    apply_video_palette(s_videoPalette, false);
    memcpy(s_osdFont, fabgl::FONT_8x8.data, sizeof(s_osdFont));

    /* Allocate 32,000-byte 4-bit nibble scanline index buffer in internal SRAM
     * (avoids both a 64 KB DRAM RGB222 framebuffer AND any PSRAM stall inside ISR!) */
    if (!s_packedScanlines) {
        s_packedScanlines = static_cast<uint8_t *>(
            heap_caps_malloc(C64_VGA_HEIGHT * C64_PACKED_STRIDE, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
        );
    }
    if (!s_packedScanlines) {
        ESP_LOGE(TAG, "Internal SRAM alloc failed for packed scanlines, falling back to SPIRAM");
        s_packedScanlines = static_cast<uint8_t *>(
            heap_caps_malloc(C64_VGA_HEIGHT * C64_PACKED_STRIDE, MALLOC_CAP_8BIT)
        );
    }
    c64_bridge_clear_screen(6); // C64 Blue

    /* 1. Video: fabgl::VGADirectController @ 320x200 (ISR pinned exclusively to Core 1) */
    s_vgaController.begin();
    s_vgaController.setScanlinesPerCallBack(SCANLINES_PER_CB);
    s_vgaController.setDrawScanlineCallback(drawScanlineISR, nullptr);
    apply_vga_mode_on_core1(s_use60HzVga);

    /* 2. Storage: MicroSD FAT32 on /sdcard (MOSI=12, MISO=2, CLK=14, CS=13) — SPI2 ISR on Core 0 */
    mount_sdcard();

    /* 3. Input: PS/2 (ULP FSM) or C64 Wireless Mode (BLE HID on Core 0), with PS/2 failsafe recovery */
    if (s_useBleInput) {
        struct stat st;
        if (s_sdMounted && stat("/sdcard/c64/ps2.txt", &st) == 0) {
            s_useBleInput = false;
            save_preferences();
            unlink("/sdcard/c64/ps2.txt");
            ESP_LOGW(TAG, "Recovery file /sdcard/c64/ps2.txt found: reverting input mode to PS/2");
        } else {
            gpio_config_t ioConf = {};
            ioConf.pin_bit_mask = (1ULL << GPIO_NUM_0);
            ioConf.mode         = GPIO_MODE_INPUT;
            ioConf.pull_up_en   = GPIO_PULLUP_ENABLE;
            gpio_config(&ioConf);
            if (gpio_get_level(GPIO_NUM_0) == 0) {
                vTaskDelay(pdMS_TO_TICKS(50));
                if (gpio_get_level(GPIO_NUM_0) == 0) {
                    s_useBleInput = false;
                    save_preferences();
                    ESP_LOGW(TAG, "BOOT/IO0 held at boot: reverting input mode to PS/2");
                }
            }
        }
    }

    if (s_useBleInput) {
        fabgl::BLEHIDHost::setGamepadEnabled(true);
        fabgl::PS2Controller::setBluetoothInput(true);
        ESP_LOGI(TAG, "C64 Wireless Mode (BLE HID) active: put BLE keyboard/mouse/gamepad in pairing mode (revert: F12->Bluetooth, hold IO0 at boot, or create /sdcard/c64/ps2.txt)");
    } else {
        fabgl::BLEHIDHost::setGamepadEnabled(false);
        fabgl::PS2Controller::setBluetoothInput(false);
        esp_err_t btRel = esp_bt_mem_release(ESP_BT_MODE_BTDM);
        if (btRel == ESP_OK) {
            ESP_LOGI(TAG, "PS/2 mode: released unused Bluetooth controller/host memory");
        }
    }

    s_ps2Controller.begin(fabgl::PS2Preset::KeyboardPort0_MousePort1, fabgl::KbdMode::CreateVirtualKeysQueue);
    if (s_ps2Controller.keyboard()) {
        s_ps2Controller.keyboard()->setLayout(c64_kbd_layout_fabgl(s_kbdLayout));
    }
    if (!s_useBleInput && s_ps2Controller.mouse() && s_ps2Controller.mouse()->isMouseAvailable()) {
        s_ps2Controller.mouse()->setSampleRate(40);
    }

    /* 4. Audio: DAC Continuous mono ONLY on GPIO 25 (DAC_CHANNEL_MASK_CH0) @ 22050 Hz — I2S0 ISR on Core 0 */
    c64_bridge_audio_init(C64_AUDIO_SAMPLERATE);

    const fabgl::Mouse * bootMouse = s_ps2Controller.mouse();
    ESP_LOGI(TAG, "Bridge ready: VGA %s (Core 1 ISR isolated), Input=%s(%s), Mouse=%s(%s), SD=%s, DAC=GPIO25@22050Hz",
             s_use60HzVga ? "320x240@60Hz(320x200)" : "320x200@75Hz",
             s_useBleInput ? "BLE" : "PS/2",
             c64_kbd_layout_code(s_kbdLayout),
             mouse_emu_mode_name(static_cast<C64MouseMode>(s_mouseMode)),
             (bootMouse && const_cast<fabgl::Mouse *>(bootMouse)->isMouseAvailable()) ? "ok" : "none",
             s_sdMounted ? "mounted" : "not present");
}

bool c64_bridge_sd_mounted(void)
{
    return s_sdMounted;
}

const char * c64_bridge_roms_dir(void)
{
    return s_romsDir;
}

uint8_t * IRAM_ATTR c64_bridge_line_buffer(int line)
{
    (void)line;
    return s_vicScratchLine;
}

void IRAM_ATTR c64_bridge_commit_line(int line)
{
    pack_line_to_sram(line, s_vicScratchLine);
}

void c64_bridge_draw_line(int line, const uint8_t * buf, int width)
{
    if (line < 0 || line >= C64_VGA_HEIGHT || !buf) {
        return;
    }
    if (buf == s_vicScratchLine && width >= C64_VGA_WIDTH) {
        pack_line_to_sram(line, s_vicScratchLine);
        return;
    }
    const int copyW = (width < C64_VGA_WIDTH) ? width : C64_VGA_WIDTH;
    memcpy(s_vicScratchLine, buf, (size_t)copyW);
    if (copyW < C64_VGA_WIDTH) {
        memset(s_vicScratchLine + copyW, 0, (size_t)(C64_VGA_WIDTH - copyW));
    }
    pack_line_to_sram(line, s_vicScratchLine);
}

void c64_bridge_set_palette(int index, uint8_t r, uint8_t g, uint8_t b)
{
    if (index >= 0 && index < 16) {
        s_paletteRGB222[index][0] = (uint8_t)(r >> 6);
        s_paletteRGB222[index][1] = (uint8_t)(g >> 6);
        s_paletteRGB222[index][2] = (uint8_t)(b >> 6);
        rebuild_palette_luts();
    }
}

void c64_bridge_clear_screen(uint8_t color_index)
{
    const uint8_t nib    = (uint8_t)(color_index & 0x0F);
    const uint8_t packed = (uint8_t)(nib | (nib << 4));
    if (s_packedScanlines) {
        memset(s_packedScanlines, packed, C64_VGA_HEIGHT * C64_PACKED_STRIDE);
    }
    memset(s_vicScratchLine, nib, sizeof(s_vicScratchLine));
}

void c64_bridge_record_sid_us(uint32_t us)
{
    __atomic_fetch_add(&s_sidUsAccum, us, __ATOMIC_RELAXED);
}

bool c64_bridge_is_warp_mode(void)
{
    return s_warpMode;
}

void c64_bridge_set_warp_mode(bool enabled)
{
    s_warpMode = enabled;
}

void c64_bridge_pace_frame(void)
{
    static int64_t  s_nextFrameUs     = 0;
    static int64_t  s_lastWorkStartUs = 0;
    static int64_t  s_statWindowUs    = 0;
    static uint64_t s_workUsAccum     = 0;
    static uint32_t s_maxWorkUs       = 0;
    static uint32_t s_statFrames      = 0;
    static uint32_t s_warpYieldCtr    = 0;
    constexpr int64_t PAL_FRAME_US    = 19950; // 50.125 Hz PAL C64

    const int64_t now = esp_timer_get_time();
    if (s_lastWorkStartUs != 0) {
        const uint32_t workUs = (uint32_t)(now - s_lastWorkStartUs);
        s_workUsAccum += workUs;
        if (workUs > s_maxWorkUs) {
            s_maxWorkUs = workUs;
        }
        ++s_statFrames;
        if (s_statFrames >= 250) {
            const uint32_t sidUs = __atomic_exchange_n(&s_sidUsAccum, 0, __ATOMIC_RELAXED);
            if (s_perfLogEnabled) {
                const int64_t elapsedUs = now - s_statWindowUs;
                const double  fps       = (elapsedUs > 0) ? ((double)s_statFrames * 1000000.0 / (double)elapsedUs) : 0.0;
                const double  avgWorkMs = (double)s_workUsAccum / ((double)s_statFrames * 1000.0);
                const double  maxWorkMs = (double)s_maxWorkUs / 1000.0;
                const double  avgSidMs  = (double)sidUs / ((double)s_statFrames * 1000.0);
                uint8_t       gmode     = 0;
                uint8_t       sprMask   = 0;
                c64_GetVicPerfState(&gmode, &sprMask);
                ESP_LOGI(TAG, "Perf: %.1f fps | emu=%.1fms (max=%.1fms) | sid=%.1fms/f | mode=%u spr=0x%02X",
                         fps, avgWorkMs, maxWorkMs, avgSidMs, (unsigned)gmode, (unsigned)sprMask);
            }
            s_statWindowUs = now;
            s_workUsAccum  = 0;
            s_maxWorkUs    = 0;
            s_statFrames   = 0;
        }
    } else {
        s_statWindowUs = now;
    }

    if (s_warpMode) {
        s_nextFrameUs = 0;
        if ((++s_warpYieldCtr & 7u) == 0u) {
            vTaskDelay(1);
        }
        s_lastWorkStartUs = esp_timer_get_time();
        return;
    }

    if (s_nextFrameUs == 0 || (now - s_nextFrameUs) > 60000) {
        s_nextFrameUs     = now + PAL_FRAME_US;
        s_lastWorkStartUs = esp_timer_get_time();
        return;
    }
    const int64_t remainUs = s_nextFrameUs - now;
    if (remainUs > 1500) {
        vTaskDelay(pdMS_TO_TICKS((uint32_t)(remainUs / 1000)));
    }
    s_nextFrameUs    += PAL_FRAME_US;
    s_lastWorkStartUs = esp_timer_get_time();
}

void c64_bridge_set_menu_open(bool open)
{
    if (open == s_osdVisible) {
        return;
    }
    fabgl::Keyboard * kb = fabgl::PS2Controller::keyboard();
    if (kb) {
        kb->emptyVirtualKeyQueue();
    }
    if (open) {
        memset(s_kbdMatrixPAtoPB, 0, sizeof(s_kbdMatrixPAtoPB));
        s_joyMask          = 0;
        mouse_emu_reset();
        s_stateActionMode  = false;
        s_vgaConfirmActive = false;
        s_vgaLastSecShown  = -1;
        s_btConfirmSwitch  = false;
        s_sysConfirmReboot = false;
        s_browserView      = VIEW_MAIN_MENU;
        snprintf(s_statusMsg, sizeof(s_statusMsg), "UP/DN:Move | ENTER:Open | F12:Close");
        render_main_menu_osd();
        s_osdVisible = true;
    } else {
        if (s_vgaConfirmActive) {
            s_use60HzVga       = s_vgaPrev60Hz;
            s_vgaConfirmActive = false;
            s_vgaLastSecShown  = -1;
            apply_vga_mode_on_core1(s_use60HzVga);
        }
        if (s_previewActive || s_previewBackup) {
            exit_screenshot_preview(false);
        }
        if (wifi_fileman_is_active() || s_browserView == VIEW_WIFI) {
            wifi_fileman_stop();
            disk_cache_clear();
        }
        s_stateActionMode  = false;
        s_btConfirmSwitch  = false;
        s_sysConfirmReboot = false;
        s_browserView      = VIEW_MAIN_MENU;
        s_osdVisible       = false;
    }
}

bool c64_bridge_menu_is_open(void)
{
    return s_osdVisible;
}

void c64_bridge_poll_input(void)
{
    fabgl::Mouse * mouse = fabgl::PS2Controller::mouse();
    if (mouse) {
        int drained = 0;
        while (drained < 4 && mouse->deltaAvailable()) {
            fabgl::MouseDelta d;
            if (!mouse->getNextDelta(&d, 0)) {
                break;
            }
            if (!s_osdVisible) {
                mouse_emu_update(d.deltaX, d.deltaY, d.buttons.left != 0, d.buttons.right != 0);
            }
            ++drained;
        }
        if (!s_osdVisible) {
            mouse_emu_tick();
        }
    }

    C64GamepadEvents gpEv = {};
    if (s_useBleInput) {
        fabgl::BLEGamepadState gp = {};
        fabgl::BLEHIDHost::getGamepadState(&gp);
        C64GamepadRaw raw = {};
        raw.connected = gp.connected;
        raw.axisX     = gp.x;
        raw.axisY     = gp.y;
        raw.dpad      = gp.dpad;
        raw.buttons   = static_cast<uint16_t>(gp.buttons & 0xFFFFu);
        raw.buttonMax = 0; // Upstream FabGL2 BLEGamepadState uses Xbox 5.x default mapping
        raw.acBack    = gp.back;
        raw.acHome    = gp.home;
        gamepad_emu_update(&raw, esp_timer_get_time(), s_osdVisible, &gpEv);
    }

    if (gpEv.toggleOsd) {
        c64_bridge_set_menu_open(!s_osdVisible);
        return;
    }

    fabgl::Keyboard * kb = fabgl::PS2Controller::keyboard();
    if (s_osdVisible && kb) {
        auto inject_tap = [kb](fabgl::VirtualKey vk) {
            kb->injectVirtualKey(vk, true);
            kb->injectVirtualKey(vk, false);
        };
        if (gpEv.osdUp)    inject_tap(fabgl::VK_UP);
        if (gpEv.osdDown)  inject_tap(fabgl::VK_DOWN);
        if (gpEv.osdLeft)  inject_tap(fabgl::VK_LEFT);
        if (gpEv.osdRight) inject_tap(fabgl::VK_RIGHT);
        if (gpEv.osdEnter) inject_tap(fabgl::VK_RETURN);
        if (gpEv.osdBack)  inject_tap(fabgl::VK_BACKSPACE);
        if (gpEv.osdEsc)   inject_tap(fabgl::VK_ESCAPE);
    }

    if (!kb || !kb->isKeyboardAvailable()) {
        if (!s_osdVisible) {
            if (gpEv.swapJoystick) {
                emu_SwapJoysticks(0);
            }
            update_c64_keyboard_and_joy(nullptr, gpEv.joy2Mask, gpEv.spacePressed);
        }
        return;
    }

    /* F12 edge detection -> toggle .prg / .d64 OSD file menu */
    const bool f12Down = kb->isVKDown(fabgl::VK_F12);
    if (f12Down && !s_prevF12Down) {
        s_prevF12Down = true;
        c64_bridge_set_menu_open(!s_osdVisible);
        return;
    }
    s_prevF12Down = f12Down;

    /* PrintScreen / Left Alt + F1 -> Screenshot (emulator frame or active OSD screen) */
    const bool lAltDown = kb->isVKDown(fabgl::VK_LALT);
    const bool takeSnap = kb->isVKDown(fabgl::VK_PRINTSCREEN) || (lAltDown && kb->isVKDown(fabgl::VK_F1));
    if (takeSnap && !s_prevScreenshot && s_stateReqOp == 0) {
        s_prevScreenshot = true;
        s_stateReqOp     = (s_osdVisible && !s_previewActive) ? 5 : 4;
        return;
    }
    s_prevScreenshot = takeSnap;

    if (s_osdVisible) {
        handle_osd_input(kb);
        return;
    }

    /* Drain VK queue while in emulator mode so it never fills up */
    while (kb->virtualKeyAvailable() > 0) {
        fabgl::VirtualKeyItem dummy;
        if (!kb->getNextVirtualKey(&dummy, 0)) {
            break;
        }
    }

    /* F11 -> Swap Joysticks Port 1 / Port 2 */
    const bool f11Down = kb->isVKDown(fabgl::VK_F11);
    if (f11Down && !s_prevF11Down) {
        emu_SwapJoysticks(0);
    }
    s_prevF11Down = f11Down;

    /* PageUp -> C64 RESTORE (NMI) */
    const bool pgUpDown = kb->isVKDown(fabgl::VK_PAGEUP);
    if (pgUpDown && !s_prevPgUpDown) {
        s_restoreNmiPending = true;
    }
    s_prevPgUpDown = pgUpDown;

    /* Ctrl + Alt + Delete -> Cold Reset C64 (edge-triggered) */
    const bool ctrlAltDel = (kb->isVKDown(fabgl::VK_LCTRL) || kb->isVKDown(fabgl::VK_RCTRL)) &&
                            (kb->isVKDown(fabgl::VK_LALT)  || kb->isVKDown(fabgl::VK_RALT)) &&
                            kb->isVKDown(fabgl::VK_DELETE);
    if (ctrlAltDel && !s_prevCtrlAltDel) {
        s_prevCtrlAltDel   = true;
        s_coldResetPending = true;
        return;
    }
    s_prevCtrlAltDel = ctrlAltDel;

    /* Left Alt + W -> Warp, Left Alt + F5/F9 -> Save/Load */
    const bool warpToggle = lAltDown && kb->isVKDown(fabgl::VK_w);
    if (warpToggle && !s_prevWarpToggle) {
        s_prevWarpToggle = true;
        s_warpMode       = !s_warpMode;
        ESP_LOGI(TAG, "Warp Mode: %s", s_warpMode ? "ON" : "OFF");
        return;
    }
    s_prevWarpToggle = warpToggle;
    const bool quickSave = lAltDown && kb->isVKDown(fabgl::VK_F5);
    const bool quickLoad = lAltDown && kb->isVKDown(fabgl::VK_F9);
    if (quickSave && !s_prevQuickSave && s_stateReqOp == 0) {
        s_prevQuickSave    = true;
        s_stateReqSlot     = 1;
        s_stateReqCloseOsd = false;
        s_stateReqOp       = 1;
        return;
    }
    s_prevQuickSave = quickSave;
    if (quickLoad && !s_prevQuickLoad && s_stateReqOp == 0) {
        s_prevQuickLoad    = true;
        s_stateReqSlot     = 1;
        s_stateReqCloseOsd = false;
        s_stateReqOp       = 2;
        return;
    }
    s_prevQuickLoad = quickLoad;

    if (gpEv.swapJoystick) {
        emu_SwapJoysticks(0);
    }
    update_c64_keyboard_and_joy(kb, gpEv.joy2Mask, gpEv.spacePressed);
}

uint16_t c64_bridge_read_joystick_mask(void)
{
    return s_joyMask;
}

const uint8_t * c64_bridge_get_kbd_matrix_pa_to_pb(void)
{
    return s_kbdMatrixPAtoPB;
}

bool c64_bridge_consume_restore_nmi(void)
{
    if (s_restoreNmiPending) {
        s_restoreNmiPending = false;
        return true;
    }
    return false;
}

bool c64_bridge_consume_cold_reset(void)
{
    if (s_coldResetPending) {
        s_coldResetPending = false;
        c64_bridge_iec_reset();
        return true;
    }
    return false;
}

void c64_bridge_service_state_ops(void)
{
    const int op = s_stateReqOp;
    if (op == 0) {
        return;
    }
    const int  slot     = s_stateReqSlot;
    const bool closeOsd = s_stateReqCloseOsd;

    if (!s_sdMounted && !mount_sdcard()) {
        snprintf(s_statusMsg, sizeof(s_statusMsg), "SD card not mounted!");
        s_stateReqOp   = 0;
        s_stateUiDirty = true;
        return;
    }

    mkdir(C64_SD_ROOT, 0775);

    if (op == 4) {
        mkdir("/sdcard/c64/screenshots", 0775);
        char snapPath[256];
        if (screenshot_build_next_path("/sdcard/c64/screenshots", active_game_label(), snapPath, sizeof(snapPath)) &&
            screenshot_save_bmp4(snapPath, s_packedScanlines, C64_VGA_WIDTH, C64_VGA_HEIGHT, s_videoPalette)) {
            const char * base = strrchr(snapPath, '/');
            snprintf(s_statusMsg, sizeof(s_statusMsg), "Saved: %.32s", base ? (base + 1) : snapPath);
            ESP_LOGI(TAG, "Screenshot saved: %s", snapPath);
        } else {
            snprintf(s_statusMsg, sizeof(s_statusMsg), "Screenshot save failed!");
            ESP_LOGE(TAG, "Screenshot capture failed");
        }
        s_stateUiDirty = true;
        s_stateReqOp   = 0;
        return;
    }

    if (op == 5) {
        mkdir("/sdcard/c64/screenshots", 0775);
        uint8_t * tmpPacked = static_cast<uint8_t *>(
            heap_caps_malloc(C64_PACKED_STRIDE * C64_VGA_HEIGHT, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!tmpPacked) {
            tmpPacked = static_cast<uint8_t *>(malloc(C64_PACKED_STRIDE * C64_VGA_HEIGHT));
        }
        char snapPath[256];
        if (tmpPacked &&
            screenshot_rasterize_osd_text(s_osdChars, s_osdColors, s_osdFont,
                                          OSD_COLS, OSD_ROWS, tmpPacked) &&
            screenshot_build_next_path("/sdcard/c64/screenshots", active_osd_view_label(),
                                       snapPath, sizeof(snapPath)) &&
            screenshot_save_bmp4(snapPath, tmpPacked, C64_VGA_WIDTH, C64_VGA_HEIGHT, s_videoPalette)) {
            const char * base = strrchr(snapPath, '/');
            snprintf(s_statusMsg, sizeof(s_statusMsg), "Saved: %.32s", base ? (base + 1) : snapPath);
            ESP_LOGI(TAG, "OSD screenshot saved: %s", snapPath);
        } else {
            snprintf(s_statusMsg, sizeof(s_statusMsg), "OSD screenshot failed!");
            ESP_LOGE(TAG, "OSD screenshot capture failed");
        }
        free(tmpPacked);
        s_stateUiDirty = true;
        s_stateReqOp   = 0;
        return;
    }

    mkdir("/sdcard/c64/saves", 0775);
    char path[256];
    savestate_build_slot_path("/sdcard/c64/saves", active_game_label(), slot, path, sizeof(path));

    char errMsg[41] = {0};
    if (op == 1) {
        if (savestate_save_file(path, errMsg, sizeof(errMsg))) {
            snprintf(s_statusMsg, sizeof(s_statusMsg), "Saved Slot %d OK", slot);
            ESP_LOGI(TAG, "Saved state slot %d: %s", slot, path);
        } else {
            snprintf(s_statusMsg, sizeof(s_statusMsg), "%.40s", errMsg[0] ? errMsg : "Save failed");
            ESP_LOGE(TAG, "Save state failed (%s): %s", path, s_statusMsg);
        }
        s_stateUiDirty = true;
    } else if (op == 2) {
        if (savestate_load_file(path, errMsg, sizeof(errMsg))) {
            s_hasPendingPrg = false;
            snprintf(s_statusMsg, sizeof(s_statusMsg), "Loaded Slot %d OK", slot);
            ESP_LOGI(TAG, "Loaded state slot %d: %s", slot, path);
            if (closeOsd) {
                fabgl::Keyboard * kb = fabgl::PS2Controller::keyboard();
                if (kb) {
                    kb->emptyVirtualKeyQueue();
                }
                s_browserView = VIEW_MAIN_MENU;
                s_osdVisible  = false;
            } else {
                s_stateUiDirty = true;
            }
        } else {
            snprintf(s_statusMsg, sizeof(s_statusMsg), "%.40s", errMsg[0] ? errMsg : "Load failed");
            ESP_LOGE(TAG, "Load state failed (%s): %s", path, s_statusMsg);
            s_stateUiDirty = true;
        }
    } else if (op == 3) {
        if (unlink(path) == 0) {
            snprintf(s_statusMsg, sizeof(s_statusMsg), "Deleted Slot %d", slot);
            ESP_LOGI(TAG, "Deleted state slot %d: %s", slot, path);
        } else {
            snprintf(s_statusMsg, sizeof(s_statusMsg), "Slot %d already empty", slot);
        }
        s_stateUiDirty = true;
    }

    s_stateReqOp = 0;
}

const char * c64_bridge_selected_file(void)
{
    return s_selectedFile;
}

void c64_bridge_check_autoload(uint8_t * ram64k)
{
    if (!s_hasPendingPrg || !ram64k) {
        return;
    }
    if (s_bootWaitFrames > 0) {
        --s_bootWaitFrames;
        return;
    }
    /* Wait until the Kernal/BASIC cold start has completely finished: the banner init ends with an
     * implicit NEW (which would wipe the PRG), so inject only once "READY." is on screen ($0400..$07E7).
     * Screen codes: R=18 E=5 A=1 D=4 Y=25 .=46 */
    static const uint8_t ready[6] = {18, 5, 1, 4, 25, 46};
    bool isReady = false;
    for (int i = 0x0400; i <= 0x07E7 - 6 && !isReady; ++i) {
        isReady = (memcmp(&ram64k[i], ready, sizeof(ready)) == 0);
    }
    if (!isReady || ram64k[0x2B] != 0x01 || ram64k[0x2C] != 0x08) {
        return;
    }

    const uint16_t startAddr = s_pendingPrgLoadAddr;
    const uint32_t maxCopy   = 65536u - (uint32_t)startAddr;
    const uint32_t copyLen   = (s_pendingPrgLen <= maxCopy) ? s_pendingPrgLen : maxCopy;

    memcpy(&ram64k[startAddr], s_pendingPrgData, copyLen);
    const uint16_t endAddr = (uint16_t)(startAddr + copyLen);

    /* Update BASIC VARTAB ($2D/$2E), ARYTAB ($2F/$30), STREND ($31/$32), Kernal EAL ($AE/$AF) */
    ram64k[0x2D] = ram64k[0x2F] = ram64k[0x31] = ram64k[0xAE] = (uint8_t)(endAddr & 0xFF);
    ram64k[0x2E] = ram64k[0x30] = ram64k[0x32] = ram64k[0xAF] = (uint8_t)((endAddr >> 8) & 0xFF);

    /* Push "RUN\r" into C64 Kernal keyboard buffer ($0277..$027A, count at $C6) */
    ram64k[0x0277] = 'R';
    ram64k[0x0278] = 'U';
    ram64k[0x0279] = 'N';
    ram64k[0x027A] = 13;
    ram64k[0x00C6] = 4;

    s_hasPendingPrg = false;
    ESP_LOGI(TAG, "Injected PRG at $%04X..$%04X and queued RUN", startAddr, endAddr);
}

static uint8_t petscii_norm(uint8_t ch)
{
    if (ch >= 0xC1 && ch <= 0xDA) {
        return (uint8_t)(ch - 0x80);
    }
    if (ch >= 'a' && ch <= 'z') {
        return (uint8_t)(ch - 0x20);
    }
    return ch;
}

static bool d64_name_match(const char * pat, const uint8_t dirName[16])
{
    int dirLen = 16;
    while (dirLen > 0 && (dirName[dirLen - 1] == 0xA0 || dirName[dirLen - 1] == 0x00)) {
        --dirLen;
    }
    for (int i = 0; ; ++i) {
        const uint8_t pch = (uint8_t)pat[i];
        if (pch == '*') {
            return true;
        }
        if (pch == '\0') {
            return i == dirLen;
        }
        if (i >= dirLen) {
            return false;
        }
        if (pch != '?' && petscii_norm(pch) != petscii_norm(dirName[i])) {
            return false;
        }
    }
}

static void parse_cbm_load_spec(const char * cleanName, const char ** outPat, int * outWantedType)
{
    const char * p = cleanName;
    while (*p == '@') {
        ++p;
    }
    const char * colon = strchr(p, ':');
    if (colon) {
        bool drivePrefix = true;
        for (const char * d = p; d < colon; ++d) {
            if (*d < '0' || *d > '9') {
                drivePrefix = false;
                break;
            }
        }
        if (drivePrefix) {
            p = colon + 1;
        }
    }

    static char patBuf[64];
    size_t len = strlen(p);
    if (len >= sizeof(patBuf)) {
        len = sizeof(patBuf) - 1;
    }
    memcpy(patBuf, p, len);
    patBuf[len] = '\0';

    int wantedType = -1; // -1 = any (PRG preferred)
    char * comma = strchr(patBuf, ',');
    if (comma) {
        *comma = '\0';
        const uint8_t t = petscii_norm((uint8_t)comma[1]);
        if (t == 'P') {
            wantedType = 2; // PRG
        } else if (t == 'S') {
            wantedType = 1; // SEQ
        } else if (t == 'U') {
            wantedType = 3; // USR
        } else if (t == 'D') {
            wantedType = 0; // DEL
        }
    }

    *outPat        = patBuf;
    *outWantedType = wantedType;
}

static bool find_d64_entry(const char * d64path, const char * cleanName,
                           uint8_t * outT, uint8_t * outS, uint8_t * outType)
{
    if (!d64path || d64path[0] == '\0') {
        return false;
    }
    const char * pat = NULL;
    int wantedType   = -1;
    parse_cbm_load_spec(cleanName ? cleanName : "", &pat, &wantedType);
    const bool wildcard = (pat[0] == '\0' || strcmp(pat, "*") == 0);

    const bool isD81 = disk_is_d81(d64path);
    uint8_t t = 0, s = 0, secBuf[256];
    disk_dir_start(d64path, isD81, &t, &s);
    uint8_t foundT = 0, foundS = 0, foundType = 0;
    uint8_t fbT = 0, fbS = 0, fbType = 0;

    for (int guard = 0; t != 0 && guard < 64 && foundT == 0; ++guard) {
        if (!disk_read_sector(d64path, isD81, t, s, secBuf)) {
            break;
        }
        for (int i = 0; i < 8; ++i) {
            const uint8_t * ent = &secBuf[i * 32];
            const uint8_t ftype = ent[2] & 0x07;
            if (ftype < 1 || ftype > 3 || ent[3] == 0) {
                continue;
            }
            if (wantedType >= 0 && ftype != (uint8_t)wantedType) {
                continue;
            }
            const bool matched = wildcard ? true : d64_name_match(pat, &ent[5]);
            if (!matched) {
                continue;
            }
            if (wantedType >= 0 || ftype == 0x02) {
                foundT    = ent[3];
                foundS    = ent[4];
                foundType = ftype;
                break;
            }
            if (fbT == 0) {
                fbT    = ent[3];
                fbS    = ent[4];
                fbType = ftype;
            }
        }
        t = secBuf[0];
        s = secBuf[1];
    }

    if (foundT == 0 && fbT != 0) {
        foundT    = fbT;
        foundS    = fbS;
        foundType = fbType;
    }
    if (foundT == 0) {
        return false;
    }
    if (outT) *outT = foundT;
    if (outS) *outS = foundS;
    if (outType) *outType = foundType;
    return true;
}

int c64_bridge_kernal_load(const char * req_name,
                           uint8_t      req_len,
                           uint8_t      secondary_addr,
                           uint16_t     req_load_addr,
                           bool         verify_only,
                           uint8_t *    ram64k,
                           uint16_t *   out_load_addr,
                           uint16_t *   out_end_addr)
{
    if (!ram64k || !out_load_addr || !out_end_addr) {
        return 0;
    }

    char cleanName[64] = {0};
    char logName[64]   = {0};
    const int copyLen = (req_len < sizeof(cleanName) - 1) ? req_len : (int)(sizeof(cleanName) - 1);
    for (int i = 0; i < copyLen && req_name; ++i) {
        const uint8_t ch = (uint8_t)req_name[i];
        cleanName[i] = (char)ch;
        const uint8_t nch = petscii_norm(ch);
        logName[i] = (nch >= 0x20 && nch < 0x7F) ? (char)nch : '.';
    }
    cleanName[copyLen] = '\0';
    logName[copyLen]   = '\0';

    ESP_LOGI(TAG, "KERNAL LOAD: name=\"%s\" len=%u sa=%u req=$%04X verify=%d img=\"%s\"",
             logName, (unsigned)req_len, (unsigned)secondary_addr, req_load_addr,
             verify_only ? 1 : 0, s_mountedD64[0] ? s_mountedD64 : "(none)");

    /* 1. If a .d64 / .d81 disk image is currently mounted, only search inside that image */
    if (s_mountedD64[0] != '\0') {
        const char * diskTag = disk_is_d81(s_mountedD64) ? "D81" : "D64";
        uint8_t foundT = 0, foundS = 0, foundType = 0;
        if (find_d64_entry(s_mountedD64, cleanName, &foundT, &foundS, &foundType)) {
            uint16_t hdrLoadAddr = 0;
            uint32_t dataLen     = 0;
            if (extract_d64_chain(s_mountedD64, foundT, foundS, &hdrLoadAddr,
                                  s_pendingPrgData, sizeof(s_pendingPrgData), &dataLen)) {
                const uint16_t dstAddr = (secondary_addr == 0) ? req_load_addr : hdrLoadAddr;
                const uint32_t maxCopy = 65536u - (uint32_t)dstAddr;
                const uint32_t n       = (dataLen <= maxCopy) ? dataLen : maxCopy;
                if (!verify_only) {
                    memcpy(&ram64k[dstAddr], s_pendingPrgData, n);
                }
                *out_load_addr = dstAddr;
                *out_end_addr  = (uint16_t)(dstAddr + n);
                ESP_LOGI(TAG, "KERNAL LOAD hit %s T%u/S%u (type=%u) -> $%04X..$%04X (%u bytes)%s",
                         diskTag, foundT, foundS, foundType, dstAddr, *out_end_addr, (unsigned)n,
                         verify_only ? " [VERIFY]" : "");
                return 1;
            }
        }
        ESP_LOGI(TAG, "KERNAL LOAD: \"%s\" NOT FOUND in %s", logName, diskTag);
        return 0;
    }

    /* 2. If a .t64 tape image is currently active, search its tape directory */
    if (s_mountedT64[0] != '\0') {
        FILE * f = fopen(s_mountedT64, "rb");
        if (f) {
            if (fseek(f, 0, SEEK_END) == 0) {
                const long fsz = ftell(f);
                uint8_t hdr[64];
                uint16_t scanCount = 0;
                if (fsz >= 96 && fseek(f, 0, SEEK_SET) == 0 &&
                    fread(hdr, 1, sizeof(hdr), f) == sizeof(hdr) &&
                    t64_validate_header(hdr, &scanCount)) {
                    const uint32_t fileSize = (uint32_t)fsz;
                    const char * pat = nullptr;
                    int wantedType = -1;
                    parse_cbm_load_spec(cleanName, &pat, &wantedType);
                    const bool wildcard = (pat[0] == '\0' || strcmp(pat, "*") == 0);
                    uint8_t ent[32];
                    for (uint16_t i = 0; i < scanCount; ++i) {
                        if (fread(ent, 1, sizeof(ent), f) != sizeof(ent)) {
                            break;
                        }
                        if (ent[0] != 1) {
                            continue;
                        }
                        uint8_t normName[16];
                        memcpy(normName, &ent[16], 16);
                        for (int k = 15; k >= 0; --k) {
                            if (normName[k] == ' ' || normName[k] == 0x00 || normName[k] == 0xA0) {
                                normName[k] = 0xA0;
                            } else {
                                break;
                            }
                        }
                        if (!wildcard && !d64_name_match(pat, normName)) {
                            continue;
                        }
                        const uint16_t startAddr = (uint16_t)(ent[2] | (ent[3] << 8));
                        const uint16_t endAddr   = (uint16_t)(ent[4] | (ent[5] << 8));
                        const uint32_t dataOff   = (uint32_t)ent[8] | ((uint32_t)ent[9] << 8) |
                                                   ((uint32_t)ent[10] << 16) | ((uint32_t)ent[11] << 24);
                        const uint32_t dataLen   = t64_entry_len(startAddr, endAddr, dataOff, fileSize);
                        if (dataLen == 0) {
                            continue;
                        }
                        const uint16_t dstAddr = (secondary_addr == 0) ? req_load_addr : startAddr;
                        const size_t   maxCopy = 65536u - (size_t)dstAddr;
                        const size_t   wantLen = (dataLen <= maxCopy) ? (size_t)dataLen : maxCopy;
                        uint8_t *      dstBuf  = verify_only ? s_pendingPrgData : &ram64k[dstAddr];
                        if (fseek(f, (long)dataOff, SEEK_SET) == 0 &&
                            fread(dstBuf, 1, wantLen, f) == wantLen) {
                            fclose(f);
                            *out_load_addr = dstAddr;
                            *out_end_addr  = (uint16_t)(dstAddr + wantLen);
                            ESP_LOGI(TAG, "KERNAL LOAD hit T64 off=%u -> $%04X..$%04X (%u bytes)%s",
                                     (unsigned)dataOff, dstAddr, *out_end_addr, (unsigned)wantLen,
                                     verify_only ? " [VERIFY]" : "");
                            return 1;
                        }
                        break;
                    }
                }
            }
            fclose(f);
        }
        ESP_LOGI(TAG, "KERNAL LOAD: \"%s\" NOT FOUND in T64", logName);
        return 0;
    }

    /* 3. Fallback: load standalone .prg from current SD folder (only when no .d64/.t64 is mounted) */
    if (!s_sdMounted) {
        return 0;
    }
    const char * target = (cleanName[0] != '\0' && strcmp(cleanName, "*") != 0) ? cleanName : s_selectedFile;
    if (!target || target[0] == '\0') {
        return 0;
    }

    char tryPath[384];
    snprintf(tryPath, sizeof(tryPath), "%.250s/%.63s", s_curDir, target);
    FILE * f = fopen(tryPath, "rb");
    if (!f && !has_ext_ci(target, ".prg")) {
        snprintf(tryPath, sizeof(tryPath), "%.250s/%.63s.prg", s_curDir, target);
        f = fopen(tryPath, "rb");
    }
    if (!f && !has_ext_ci(target, ".PRG")) {
        snprintf(tryPath, sizeof(tryPath), "%.250s/%.63s.PRG", s_curDir, target);
        f = fopen(tryPath, "rb");
    }
    if (!f) {
        ESP_LOGI(TAG, "KERNAL LOAD: \"%s\" NOT FOUND on SD", logName);
        return 0;
    }

    uint8_t hdr[2];
    if (fread(hdr, 1, 2, f) != 2) {
        fclose(f);
        return 0;
    }
    const uint16_t hdrAddr = (uint16_t)(hdr[0] | (hdr[1] << 8));
    const uint16_t dstAddr = (secondary_addr == 0) ? req_load_addr : hdrAddr;
    const size_t   maxRead = 65536u - (size_t)dstAddr;
    uint8_t *      dstBuf  = verify_only ? s_pendingPrgData : &ram64k[dstAddr];
    const size_t   nRead   = fread(dstBuf, 1, maxRead, f);
    fclose(f);
    if (nRead == 0) {
        return 0;
    }
    *out_load_addr = dstAddr;
    *out_end_addr  = (uint16_t)(dstAddr + nRead);
    ESP_LOGI(TAG, "KERNAL LOAD hit SD \"%s\" -> $%04X..$%04X (%u bytes)%s",
             target, dstAddr, *out_end_addr, (unsigned)nRead, verify_only ? " [VERIFY]" : "");
    return 1;
}

/* =========================================================================
 * Virtual 1541 IEC Device 8 (OPEN / CHKIN / CHRIN / GET# / U1 / U2 / B-R / B-W / $)
 * ========================================================================= */
struct IecChannel {
    bool      open;
    bool      isDirectBuf;
    bool      writeMode;
    uint8_t * data;
    uint32_t  len;
    uint32_t  cap;
    uint32_t  pos;
    uint8_t   writeType;
    bool      writeReplace;
    uint8_t   writeName[17];
    uint8_t   writeNameLen;
};

static IecChannel s_iecCh[16]     = {};
static uint8_t    s_iecDev        = 0;
static uint8_t    s_iecSa         = 0;
static bool       s_iecListening  = false;
static bool       s_iecTalking    = false;
static bool       s_iecOpening    = false;
static char       s_iecNameBuf[64]= {};
static uint8_t    s_iecNameLen    = 0;
static char       s_iecErrBuf[64] = "00, OK,00,00\r";
static uint8_t    s_iecErrLen     = 13;
static uint8_t    s_iecErrPos     = 0;

static uint8_t * iec_alloc(size_t sz)
{
    uint8_t * p = static_cast<uint8_t *>(heap_caps_malloc(sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    return p ? p : static_cast<uint8_t *>(malloc(sz));
}

static void iec_set_error(const char * msg)
{
    size_t len = strlen(msg);
    if (len >= sizeof(s_iecErrBuf)) {
        len = sizeof(s_iecErrBuf) - 1;
    }
    memcpy(s_iecErrBuf, msg, len);
    s_iecErrBuf[len] = '\0';
    s_iecErrLen      = (uint8_t)len;
    s_iecErrPos      = 0;
}

static const char * disk_err_to_iec_msg(C64DiskErr err)
{
    switch (err) {
    case C64_DISK_OK:            return "00, OK,00,00\r";
    case C64_DISK_ERR_SYNTAX:    return "30,SYNTAX ERROR,00,00\r";
    case C64_DISK_ERR_NOT_FOUND: return "62, FILE NOT FOUND,00,00\r";
    case C64_DISK_ERR_EXISTS:    return "63,FILE EXISTS,00,00\r";
    case C64_DISK_ERR_FULL:      return "72,DISK FULL,00,00\r";
    case C64_DISK_ERR_IO:
    default:                     return "74,DRIVE NOT READY,00,00\r";
    }
}

static const char * cbm_type_ext(uint8_t fileType)
{
    switch (fileType) {
    case 1:  return ".seq";
    case 3:  return ".usr";
    case 2:
    default: return ".prg";
    }
}

static void iec_flush_write_channel(IecChannel & ch)
{
    ch.writeMode = false;
    if (ch.writeNameLen == 0) {
        return;
    }

    char logName[32];
    const uint8_t nLog = (ch.writeNameLen < sizeof(logName) - 1) ? ch.writeNameLen : (uint8_t)(sizeof(logName) - 1);
    for (uint8_t i = 0; i < nLog; ++i) {
        const uint8_t c = petscii_norm(ch.writeName[i]);
        logName[i] = (c >= 0x20 && c < 0x7F) ? (char)c : '.';
    }
    logName[nLog] = '\0';

    if (s_mountedD64[0] != '\0') {
        disk_cache_ensure(s_mountedD64);
        FILE * fp = fopen(s_mountedD64, "r+b");
        if (!fp) {
            iec_set_error("74,DRIVE NOT READY,00,00\r");
            return;
        }
        BridgeDiskIoCtx ctx = { s_mountedD64, disk_is_d81(s_mountedD64), fp };
        uint16_t blocks = 0;
        const C64DiskErr err = c64_disk_write_file(
            ctx.isD81, rw_disk_read_cb, rw_disk_write_cb, &ctx,
            ch.writeName, ch.writeNameLen, ch.writeType, ch.writeReplace,
            nullptr, 0, ch.data, ch.len, &blocks
        );
        fclose(fp);
        iec_set_error(disk_err_to_iec_msg(err));
        ESP_LOGI(TAG, "IEC WRITE \"%s\" -> %s (%u bytes, %u blocks, err=%d)",
                 logName, ctx.isD81 ? "D81" : "D64", (unsigned)ch.len, (unsigned)blocks, (int)err);
        return;
    }

    if (!s_sdMounted) {
        iec_set_error("74,DRIVE NOT READY,00,00\r");
        return;
    }

    char savedPath[384] = {};
    if (c64_save_standalone_file(s_curDir, ch.writeName, ch.writeNameLen,
                                 cbm_type_ext(ch.writeType),
                                 nullptr, 0, ch.data, ch.len,
                                 savedPath, sizeof(savedPath))) {
        iec_set_error("00, OK,00,00\r");
        ESP_LOGI(TAG, "IEC WRITE \"%s\" -> SD \"%s\" (%u bytes)", logName, savedPath, (unsigned)ch.len);
    } else {
        iec_set_error("74,DRIVE NOT READY,00,00\r");
    }
}

static void iec_close_channel(uint8_t sa)
{
    IecChannel & ch = s_iecCh[sa & 0x0F];
    if (ch.open && ch.writeMode) {
        iec_flush_write_channel(ch);
    }
    if (ch.data) {
        free(ch.data);
        ch.data = nullptr;
    }
    ch.open         = false;
    ch.isDirectBuf  = false;
    ch.writeMode    = false;
    ch.len          = 0;
    ch.cap          = 0;
    ch.pos          = 0;
    ch.writeType    = 0;
    ch.writeReplace = false;
    ch.writeNameLen = 0;
    ch.writeName[0] = '\0';
}

int c64_bridge_kernal_save(const char *    req_name,
                           uint8_t         req_len,
                           uint8_t         secondary_addr,
                           uint16_t        start_addr,
                           uint32_t        data_len,
                           const uint8_t * ram64k)
{
    (void)secondary_addr;
    if (!ram64k || !req_name || req_len == 0) {
        iec_set_error("34,SYNTAX ERROR,00,00\r");
        return -2;
    }

    C64SaveSpec spec = {};
    if (!c64_parse_cbm_save_spec(req_name, req_len, 2, &spec)) {
        iec_set_error("34,SYNTAX ERROR,00,00\r");
        return -2;
    }

    const uint32_t maxMem = 65536u - (uint32_t)start_addr;
    if (data_len > maxMem) {
        data_len = maxMem;
    }

    char logName[32];
    const uint8_t nLog = (spec.nameLen < sizeof(logName) - 1) ? spec.nameLen : (uint8_t)(sizeof(logName) - 1);
    for (uint8_t i = 0; i < nLog; ++i) {
        const uint8_t c = petscii_norm(spec.petsciiName[i]);
        logName[i] = (c >= 0x20 && c < 0x7F) ? (char)c : '.';
    }
    logName[nLog] = '\0';

    const uint8_t prgHdr[2] = {
        (uint8_t)(start_addr & 0xFFu),
        (uint8_t)((start_addr >> 8) & 0xFFu)
    };

    if (s_mountedD64[0] != '\0') {
        disk_cache_ensure(s_mountedD64);
        FILE * fp = fopen(s_mountedD64, "r+b");
        if (!fp) {
            iec_set_error("74,DRIVE NOT READY,00,00\r");
            return -3;
        }
        BridgeDiskIoCtx ctx = { s_mountedD64, disk_is_d81(s_mountedD64), fp };
        uint16_t blocks = 0;
        const C64DiskErr err = c64_disk_write_file(
            ctx.isD81, rw_disk_read_cb, rw_disk_write_cb, &ctx,
            spec.petsciiName, spec.nameLen, spec.fileType, spec.replace,
            prgHdr, sizeof(prgHdr), &ram64k[start_addr], data_len, &blocks
        );
        fclose(fp);
        iec_set_error(disk_err_to_iec_msg(err));
        if (err == C64_DISK_OK) {
            ESP_LOGI(TAG, "KERNAL SAVE \"%s\"%s -> %s $%04X..$%04X (%u bytes, %u blocks)",
                     logName, spec.replace ? " [@]" : "",
                     ctx.isD81 ? "D81" : "D64",
                     start_addr, (uint16_t)(start_addr + data_len),
                     (unsigned)data_len, (unsigned)blocks);
            return 0;
        }
        ESP_LOGW(TAG, "KERNAL SAVE \"%s\" -> %s failed (err=%d)",
                 logName, ctx.isD81 ? "D81" : "D64", (int)err);
        return -4;
    }

    if (!s_sdMounted) {
        iec_set_error("74,DRIVE NOT READY,00,00\r");
        return -3;
    }

    char savedPath[384] = {};
    if (!c64_save_standalone_file(s_curDir, spec.petsciiName, spec.nameLen, ".prg",
                                  prgHdr, sizeof(prgHdr), &ram64k[start_addr], data_len,
                                  savedPath, sizeof(savedPath))) {
        iec_set_error("74,DRIVE NOT READY,00,00\r");
        return -4;
    }
    iec_set_error("00, OK,00,00\r");
    ESP_LOGI(TAG, "KERNAL SAVE \"%s\" -> SD \"%s\" ($%04X..$%04X, %u bytes)",
             logName, savedPath, start_addr, (uint16_t)(start_addr + data_len), (unsigned)data_len);
    return 0;
}

static void iec_sanitize_log(const char * in, uint8_t len, char * out, size_t outCap)
{
    size_t maxCopy = (outCap > 1) ? (outCap - 1) : 0;
    size_t n = (len < maxCopy) ? len : maxCopy;
    for (size_t i = 0; i < n; ++i) {
        const uint8_t ch = petscii_norm((uint8_t)in[i]);
        out[i] = (ch >= 0x20 && ch < 0x7F) ? (char)ch : '.';
    }
    out[n] = '\0';
}

static bool extract_d64_chain_raw(const char * d64path, uint8_t track, uint8_t sector,
                                  uint8_t ** outBuf, uint32_t * outLen)
{
    if (!d64path || d64path[0] == '\0') {
        return false;
    }

    const bool isD81 = disk_is_d81(d64path);
    constexpr uint32_t MAX_CHAIN_BYTES = 512u * 1024u;
    uint32_t cap = 4096;
    uint8_t * buf = iec_alloc(cap);
    if (!buf) {
        return false;
    }

    uint8_t  secBuf[256];
    uint32_t written = 0;
    int      guard   = 0;
    bool     ok      = false;

    while (track != 0 && guard < 3200) {
        ++guard;
        if (!disk_read_sector(d64path, isD81, track, sector, secBuf)) {
            break;
        }
        const uint8_t nextT = secBuf[0];
        const uint8_t nextS = secBuf[1];
        const int validEnd  = (nextT == 0) ? (int)nextS : 255;

        for (int i = 2; i <= validEnd && i < 256; ++i) {
            if (written >= MAX_CHAIN_BYTES) {
                break;
            }
            if (written >= cap) {
                const uint32_t newCap = (cap * 2 <= MAX_CHAIN_BYTES) ? (cap * 2) : MAX_CHAIN_BYTES;
                uint8_t * nb = iec_alloc(newCap);
                if (!nb) {
                    free(buf);
                    return false;
                }
                memcpy(nb, buf, written);
                free(buf);
                buf = nb;
                cap = newCap;
            }
            buf[written++] = secBuf[i];
        }
        if (nextT == 0) {
            ok = true;
            break;
        }
        track  = nextT;
        sector = nextS;
    }

    if (!ok || written == 0) {
        free(buf);
        return false;
    }
    *outBuf = buf;
    *outLen = written;
    return true;
}

static bool build_d64_directory_prg(const char * d64path, uint8_t ** outBuf, uint32_t * outLen)
{
    if (!d64path || d64path[0] == '\0') {
        return false;
    }
    const bool isD81 = disk_is_d81(d64path);
    uint8_t hdr[256];
    if (!disk_read_sector(d64path, isD81, isD81 ? 40 : 18, 0, hdr)) {
        return false;
    }

    constexpr uint32_t DIR_CAP = 24576;
    uint8_t * buf = iec_alloc(DIR_CAP);
    if (!buf) {
        return false;
    }

    uint32_t pos = 0;
    auto push = [&](uint8_t b) {
        if (pos < DIR_CAP) {
            buf[pos++] = b;
        }
    };

    const int nameBase = isD81 ? 0x04 : 0x90;
    const int idBase   = isD81 ? 0x16 : 0xA2;

    // BASIC load address $0401 + disk header line
    push(0x01); push(0x04);
    push(0x01); push(0x01); // dummy link
    push(0x00); push(0x00); // drive 0
    push(0x12);             // RVS ON
    push('"');
    for (int i = 0; i < 16; ++i) {
        const uint8_t c = hdr[nameBase + i];
        push((c == 0xA0 || c == 0x00) ? ' ' : c);
    }
    push('"');
    push(' ');
    for (int i = 0; i < 5; ++i) {
        const uint8_t c = hdr[idBase + i];
        push((c == 0xA0 || c == 0x00) ? ' ' : c);
    }
    push(0x00);

    uint16_t freeBlocks = 0;
    if (isD81) {
        uint8_t bam1[256], bam2[256];
        if (disk_read_sector(d64path, true, 40, 1, bam1)) {
            for (int i = 0; i < 39; ++i) { // Tracks 1..39 (exclude system track 40)
                freeBlocks += bam1[0x10 + i * 6];
            }
        }
        if (disk_read_sector(d64path, true, 40, 2, bam2)) {
            for (int i = 0; i < 40; ++i) { // Tracks 41..80
                freeBlocks += bam2[0x10 + i * 6];
            }
        }
    } else {
        for (int t = 1; t <= 35; ++t) {
            if (t != 18) {
                freeBlocks += hdr[4 * t];
            }
        }
    }

    static const char * const kTypeStr[6] = {"DEL", "SEQ", "PRG", "USR", "REL", "CBM"};
    uint8_t t = 0, s = 0, secBuf[256];
    disk_dir_start(d64path, isD81, &t, &s);
    for (int guard = 0; t != 0 && guard < 64 && pos + 64 < DIR_CAP; ++guard) {
        if (!disk_read_sector(d64path, isD81, t, s, secBuf)) {
            break;
        }
        for (int i = 0; i < 8 && pos + 48 < DIR_CAP; ++i) {
            const uint8_t * ent   = &secBuf[i * 32];
            const uint8_t   ftype = ent[2] & 0x07;
            if (ftype < 1 || ftype > 5 || ent[3] == 0) {
                continue;
            }
            const uint16_t blocks = (uint16_t)(ent[30] | (ent[31] << 8));
            push(0x01); push(0x01);
            push((uint8_t)(blocks & 0xFF));
            push((uint8_t)((blocks >> 8) & 0xFF));
            if (blocks < 10)   push(' ');
            if (blocks < 100)  push(' ');
            if (blocks < 1000) push(' ');
            push('"');
            int nameLen = 16;
            while (nameLen > 0 && (ent[5 + nameLen - 1] == 0xA0 || ent[5 + nameLen - 1] == 0x00)) {
                --nameLen;
            }
            for (int c = 0; c < nameLen; ++c) {
                push(ent[5 + c]);
            }
            push('"');
            for (int c = nameLen; c < 16; ++c) {
                push(' ');
            }
            push((ent[2] & 0x80) ? ' ' : '*');
            const char * ts = kTypeStr[ftype];
            push((uint8_t)ts[0]); push((uint8_t)ts[1]); push((uint8_t)ts[2]);
            push((ent[2] & 0x40) ? '<' : ' ');
            push(0x00);
        }
        t = secBuf[0];
        s = secBuf[1];
    }

    if (pos + 32 < DIR_CAP) {
        push(0x01); push(0x01);
        push((uint8_t)(freeBlocks & 0xFF));
        push((uint8_t)((freeBlocks >> 8) & 0xFF));
        const char * footer = "BLOCKS FREE.             ";
        for (int i = 0; footer[i] != '\0'; ++i) {
            push((uint8_t)footer[i]);
        }
        push(0x00);
    }
    push(0x00); push(0x00);

    *outBuf = buf;
    *outLen = pos;
    return true;
}

static int iec_parse_uints(const char * p, unsigned * outVals, int maxVals)
{
    int count = 0;
    while (*p && count < maxVals) {
        while (*p && (*p < '0' || *p > '9')) {
            ++p;
        }
        if (*p < '0' || *p > '9') {
            break;
        }
        unsigned v = 0;
        while (*p >= '0' && *p <= '9') {
            v = v * 10u + (unsigned)(*p - '0');
            ++p;
        }
        outVals[count++] = v;
    }
    return count;
}

static void iec_open_channel(uint8_t sa)
{
    sa &= 0x0F;
    iec_close_channel(sa);

    char logName[64];
    iec_sanitize_log(s_iecNameBuf, s_iecNameLen, logName, sizeof(logName));

    if (s_iecNameLen == 0) {
        iec_set_error("34,SYNTAX ERROR,00,00\r");
        return;
    }

    if (s_iecNameBuf[0] == '#') {
        uint8_t * buf = iec_alloc(256);
        if (!buf) {
            iec_set_error("70,NO CHANNEL,00,00\r");
            return;
        }
        memset(buf, 0, 256);
        s_iecCh[sa].data        = buf;
        s_iecCh[sa].len         = 256;
        s_iecCh[sa].cap         = 256;
        s_iecCh[sa].pos         = 0;
        s_iecCh[sa].isDirectBuf = true;
        s_iecCh[sa].writeMode   = false;
        s_iecCh[sa].open        = true;
        iec_set_error("00, OK,00,00\r");
        ESP_LOGI(TAG, "IEC OPEN sa=%u name=\"%s\" -> direct buffer", (unsigned)sa, logName);
        return;
    }

    if (s_iecNameBuf[0] != '$') {
        C64SaveSpec spec = {};
        if (c64_parse_cbm_save_spec(s_iecNameBuf, s_iecNameLen, (sa <= 1) ? 2 : 1, &spec) &&
            (sa == 1 || spec.isWrite)) {
            if (s_mountedD64[0] == '\0' && !s_sdMounted) {
                iec_set_error("74,DRIVE NOT READY,00,00\r");
                return;
            }
            constexpr uint32_t INIT_CAP = 4096;
            uint8_t * buf = iec_alloc(INIT_CAP);
            if (!buf) {
                iec_set_error("70,NO CHANNEL,00,00\r");
                return;
            }
            s_iecCh[sa].data         = buf;
            s_iecCh[sa].len          = 0;
            s_iecCh[sa].cap          = INIT_CAP;
            s_iecCh[sa].pos          = 0;
            s_iecCh[sa].isDirectBuf  = false;
            s_iecCh[sa].writeMode    = true;
            s_iecCh[sa].writeType    = spec.fileType;
            s_iecCh[sa].writeReplace = spec.replace;
            s_iecCh[sa].writeNameLen = spec.nameLen;
            memcpy(s_iecCh[sa].writeName, spec.petsciiName, sizeof(spec.petsciiName));
            s_iecCh[sa].open         = true;
            iec_set_error("00, OK,00,00\r");
            ESP_LOGI(TAG, "IEC OPEN sa=%u name=\"%s\" -> WRITE channel (type=%u)",
                     (unsigned)sa, logName, (unsigned)spec.fileType);
            return;
        }
    }

    if (s_mountedD64[0] == '\0') {
        if (s_sdMounted && s_iecNameBuf[0] != '$') {
            C64SaveSpec spec = {};
            if (c64_parse_cbm_save_spec(s_iecNameBuf, s_iecNameLen, 1, &spec)) {
                char baseName[64];
                if (c64_sanitize_sd_filename(spec.petsciiName, spec.nameLen, nullptr, baseName, sizeof(baseName))) {
                    const char * exts[4] = {"", ".seq", ".prg", ".usr"};
                    FILE * f = nullptr;
                    char tryPath[384];
                    for (int e = 0; e < 4 && !f; ++e) {
                        snprintf(tryPath, sizeof(tryPath), "%.250s/%.48s%s", s_curDir, baseName, exts[e]);
                        f = fopen(tryPath, "rb");
                    }
                    if (f) {
                        if (fseek(f, 0, SEEK_END) == 0) {
                            const long fsz = ftell(f);
                            if (fsz >= 0 && fsz <= 262144L && fseek(f, 0, SEEK_SET) == 0) {
                                const uint32_t allocSz = (fsz > 0) ? (uint32_t)fsz : 1u;
                                uint8_t * buf = iec_alloc(allocSz);
                                if (buf && (fsz == 0 || fread(buf, 1, (size_t)fsz, f) == (size_t)fsz)) {
                                    fclose(f);
                                    s_iecCh[sa].data        = buf;
                                    s_iecCh[sa].len         = (uint32_t)fsz;
                                    s_iecCh[sa].cap         = allocSz;
                                    s_iecCh[sa].pos         = 0;
                                    s_iecCh[sa].isDirectBuf = false;
                                    s_iecCh[sa].writeMode   = false;
                                    s_iecCh[sa].open        = true;
                                    iec_set_error("00, OK,00,00\r");
                                    ESP_LOGI(TAG, "IEC OPEN sa=%u name=\"%s\" -> SD read (%ld bytes)",
                                             (unsigned)sa, logName, fsz);
                                    return;
                                }
                                free(buf);
                            }
                        }
                        fclose(f);
                    }
                    iec_set_error("62, FILE NOT FOUND,00,00\r");
                    return;
                }
            }
        }
        iec_set_error("74,DRIVE NOT READY,00,00\r");
        ESP_LOGI(TAG, "IEC OPEN sa=%u name=\"%s\" -> no disk image mounted", (unsigned)sa, logName);
        return;
    }

    if (s_iecNameBuf[0] == '$') {
        uint8_t * buf = nullptr;
        uint32_t  len = 0;
        if (build_d64_directory_prg(s_mountedD64, &buf, &len)) {
            s_iecCh[sa].data        = buf;
            s_iecCh[sa].len         = len;
            s_iecCh[sa].pos         = 0;
            s_iecCh[sa].isDirectBuf = false;
            s_iecCh[sa].open        = true;
            iec_set_error("00, OK,00,00\r");
            ESP_LOGI(TAG, "IEC OPEN sa=%u name=\"%s\" -> %s directory (%u bytes)",
                     (unsigned)sa, logName, disk_is_d81(s_mountedD64) ? "D81" : "D64", (unsigned)len);
            return;
        }
        iec_set_error("74,DRIVE NOT READY,00,00\r");
        return;
    }

    uint8_t foundT = 0, foundS = 0, foundType = 0;
    if (find_d64_entry(s_mountedD64, s_iecNameBuf, &foundT, &foundS, &foundType)) {
        uint8_t * buf = nullptr;
        uint32_t  len = 0;
        if (extract_d64_chain_raw(s_mountedD64, foundT, foundS, &buf, &len)) {
            s_iecCh[sa].data        = buf;
            s_iecCh[sa].len         = len;
            s_iecCh[sa].pos         = 0;
            s_iecCh[sa].isDirectBuf = false;
            s_iecCh[sa].open        = true;
            iec_set_error("00, OK,00,00\r");
            ESP_LOGI(TAG, "IEC OPEN sa=%u name=\"%s\" -> T%u/S%u type=%u (%u bytes)",
                     (unsigned)sa, logName, foundT, foundS, foundType, (unsigned)len);
            return;
        }
    }

    iec_set_error("62, FILE NOT FOUND,00,00\r");
    ESP_LOGI(TAG, "IEC OPEN sa=%u name=\"%s\" -> FILE NOT FOUND", (unsigned)sa, logName);
}

static void iec_exec_dos_cmd(void)
{
    char cmdBuf[64];
    const uint8_t rawLen = (s_iecNameLen < sizeof(cmdBuf) - 1) ? s_iecNameLen : (uint8_t)(sizeof(cmdBuf) - 1);
    memcpy(cmdBuf, s_iecNameBuf, rawLen);
    cmdBuf[rawLen] = '\0';

    char logCmd[64];
    iec_sanitize_log(cmdBuf, rawLen, logCmd, sizeof(logCmd));

    int trimLen = rawLen;
    while (trimLen > 0 && (cmdBuf[trimLen - 1] == '\r' || cmdBuf[trimLen - 1] == '\n' || cmdBuf[trimLen - 1] == ' ')) {
        cmdBuf[--trimLen] = '\0';
    }
    if (trimLen == 0) {
        return;
    }

    // Check fastloader / 1541 CPU commands first
    if (strncasecmp(cmdBuf, "M-W", 3) == 0 || strncasecmp(cmdBuf, "M-E", 3) == 0 ||
        strncasecmp(cmdBuf, "M-R", 3) == 0 || strncasecmp(cmdBuf, "B-E", 3) == 0) {
        ESP_LOGW(TAG, "IEC1541: unsupported 1541 CPU fastloader cmd \"%s\" (len=%u)",
                 logCmd, (unsigned)rawLen);
        iec_set_error("30,SYNTAX ERROR,00,00\r");
        return;
    }

    ESP_LOGI(TAG, "IEC1541 CMD: \"%s\" (len=%u)", logCmd, (unsigned)rawLen);

    if (strncasecmp(cmdBuf, "U1", 2) == 0 || strncasecmp(cmdBuf, "UA", 2) == 0 ||
        strncasecmp(cmdBuf, "B-R", 3) == 0) {
        const char * args = (cmdBuf[1] == '-') ? &cmdBuf[3] : &cmdBuf[2];
        unsigned vals[4] = {};
        if (iec_parse_uints(args, vals, 4) != 4 || s_mountedD64[0] == '\0') {
            iec_set_error("30,SYNTAX ERROR,00,00\r");
            return;
        }
        const uint8_t chIdx = (uint8_t)(vals[0] & 0x0Fu);
        const bool isD81    = disk_is_d81(s_mountedD64);
        if (disk_track_sector_offset(isD81, (uint8_t)vals[2], (uint8_t)vals[3]) < 0) {
            iec_set_error("66,ILLEGAL TRACK OR SECTOR,00,00\r");
            return;
        }
        if (!s_iecCh[chIdx].data) {
            s_iecCh[chIdx].data = iec_alloc(256);
            if (!s_iecCh[chIdx].data) {
                iec_set_error("70,NO CHANNEL,00,00\r");
                return;
            }
        }
        if (!disk_read_sector(s_mountedD64, isD81, (uint8_t)vals[2], (uint8_t)vals[3], s_iecCh[chIdx].data)) {
            iec_set_error("21,READ ERROR,00,00\r");
            return;
        }
        s_iecCh[chIdx].open        = true;
        s_iecCh[chIdx].isDirectBuf = true;
        s_iecCh[chIdx].writeMode   = false;
        s_iecCh[chIdx].len         = 256;
        s_iecCh[chIdx].cap         = 256;
        s_iecCh[chIdx].pos         = 0;
        iec_set_error("00, OK,00,00\r");
        ESP_LOGI(TAG, "IEC1541 U1/B-R: T%u/S%u -> ch=%u", vals[2], vals[3], (unsigned)chIdx);
        return;
    }

    if (strncasecmp(cmdBuf, "U2", 2) == 0 || strncasecmp(cmdBuf, "UB", 2) == 0 ||
        strncasecmp(cmdBuf, "B-W", 3) == 0) {
        const char * args = (cmdBuf[1] == '-') ? &cmdBuf[3] : &cmdBuf[2];
        unsigned vals[4] = {};
        if (iec_parse_uints(args, vals, 4) != 4 || s_mountedD64[0] == '\0') {
            iec_set_error("30,SYNTAX ERROR,00,00\r");
            return;
        }
        const uint8_t chIdx = (uint8_t)(vals[0] & 0x0Fu);
        const bool isD81    = disk_is_d81(s_mountedD64);
        if (disk_track_sector_offset(isD81, (uint8_t)vals[2], (uint8_t)vals[3]) < 0) {
            iec_set_error("66,ILLEGAL TRACK OR SECTOR,00,00\r");
            return;
        }
        if (!s_iecCh[chIdx].open || !s_iecCh[chIdx].data || s_iecCh[chIdx].len < 256) {
            iec_set_error("70,NO CHANNEL,00,00\r");
            return;
        }
        if (!disk_write_sector(s_mountedD64, isD81, (uint8_t)vals[2], (uint8_t)vals[3], s_iecCh[chIdx].data)) {
            iec_set_error("25,WRITE ERROR,00,00\r");
            return;
        }
        iec_set_error("00, OK,00,00\r");
        ESP_LOGI(TAG, "IEC1541 U2/B-W: ch=%u -> T%u/S%u", (unsigned)chIdx, vals[2], vals[3]);
        return;
    }

    if (cmdBuf[0] == 'S' || cmdBuf[0] == 's') {
        const char * pat = &cmdBuf[1];
        if (s_mountedD64[0] != '\0') {
            disk_cache_ensure(s_mountedD64);
            FILE * fp = fopen(s_mountedD64, "r+b");
            if (!fp) {
                iec_set_error("74,DRIVE NOT READY,00,00\r");
                return;
            }
            BridgeDiskIoCtx ctx = { s_mountedD64, disk_is_d81(s_mountedD64), fp };
            uint8_t scratched = 0;
            const C64DiskErr err = c64_disk_scratch_file(
                ctx.isD81, rw_disk_read_cb, rw_disk_write_cb, &ctx, pat, &scratched
            );
            fclose(fp);
            if (err == C64_DISK_OK || err == C64_DISK_ERR_NOT_FOUND) {
                char okMsg[40];
                snprintf(okMsg, sizeof(okMsg), "01,FILES SCRATCHED,%02u,00\r", (unsigned)scratched);
                iec_set_error(okMsg);
            } else {
                iec_set_error(disk_err_to_iec_msg(err));
            }
            ESP_LOGI(TAG, "IEC1541 SCRATCH \"%s\" -> %u file(s)", logCmd, (unsigned)scratched);
            return;
        }
        if (s_sdMounted) {
            C64SaveSpec spec = {};
            uint8_t scratched = 0;
            if (c64_parse_cbm_save_spec(pat, strlen(pat), 2, &spec)) {
                char baseName[64];
                if (c64_sanitize_sd_filename(spec.petsciiName, spec.nameLen, nullptr, baseName, sizeof(baseName))) {
                    const char * exts[4] = {"", ".prg", ".seq", ".usr"};
                    char tryPath[384];
                    for (int e = 0; e < 4; ++e) {
                        snprintf(tryPath, sizeof(tryPath), "%.250s/%.48s%s", s_curDir, baseName, exts[e]);
                        if (unlink(tryPath) == 0) {
                            ++scratched;
                        }
                    }
                }
            }
            char okMsg[40];
            snprintf(okMsg, sizeof(okMsg), "01,FILES SCRATCHED,%02u,00\r", (unsigned)scratched);
            iec_set_error(okMsg);
            return;
        }
        iec_set_error("74,DRIVE NOT READY,00,00\r");
        return;
    }

    if (strncasecmp(cmdBuf, "B-P", 3) == 0) {
        unsigned vals[2] = {};
        if (iec_parse_uints(&cmdBuf[3], vals, 2) == 2) {
            IecChannel & ch = s_iecCh[vals[0] & 0x0Fu];
            if (ch.open && ch.data) {
                ch.pos = (vals[1] < ch.len) ? vals[1] : ch.len;
            }
            iec_set_error("00, OK,00,00\r");
        } else {
            iec_set_error("30,SYNTAX ERROR,00,00\r");
        }
        return;
    }

    if (strcasecmp(cmdBuf, "I") == 0 || strcasecmp(cmdBuf, "I0") == 0 || strcasecmp(cmdBuf, "I0:") == 0) {
        iec_set_error("00, OK,00,00\r");
        return;
    }

    if (strncasecmp(cmdBuf, "UI", 2) == 0 || strncasecmp(cmdBuf, "UJ", 2) == 0) {
        iec_set_error(disk_is_d81(s_mountedD64)
                          ? "73,COPYRIGHT CBM DOS V10 1581,00,00\r"
                          : "73,CBM DOS V2.6 1541,00,00\r");
        return;
    }

    iec_set_error("30,SYNTAX ERROR,00,00\r");
}

void c64_bridge_iec_reset(void)
{
    for (int i = 0; i < 16; ++i) {
        iec_close_channel((uint8_t)i);
    }
    s_iecDev       = 0;
    s_iecSa        = 0;
    s_iecListening = false;
    s_iecTalking   = false;
    s_iecOpening   = false;
    s_iecNameLen   = 0;
    s_iecNameBuf[0] = '\0';
    iec_set_error("00, OK,00,00\r");
}

void c64_bridge_iec_listen(uint8_t dev, uint8_t * io_status)
{
    s_iecDev       = dev & 0x1F;
    s_iecListening = true;
    s_iecTalking   = false;
    s_iecOpening   = false;
    s_iecNameLen   = 0;
    if (s_iecDev != 8 && io_status) {
        *io_status |= 0x80; // Device Not Present
    }
}

void c64_bridge_iec_talk(uint8_t dev, uint8_t * io_status)
{
    s_iecDev       = dev & 0x1F;
    s_iecTalking   = true;
    s_iecListening = false;
    s_iecOpening   = false;
    if (s_iecDev != 8 && io_status) {
        *io_status |= 0x80; // Device Not Present
    }
}

void c64_bridge_iec_second(uint8_t cmd, uint8_t * io_status)
{
    if (s_iecDev != 8) {
        if (io_status) {
            *io_status |= 0x80;
        }
        return;
    }
    const uint8_t cmdType = cmd & 0xF0;
    s_iecSa = cmd & 0x0F;
    if (cmdType == 0xE0) {
        iec_close_channel(s_iecSa);
        s_iecOpening = false;
    } else if (cmdType == 0xF0 || s_iecSa == 15) {
        s_iecOpening    = true;
        s_iecNameLen    = 0;
        s_iecNameBuf[0] = '\0';
    } else {
        s_iecOpening = false;
    }
}

void c64_bridge_iec_tksa(uint8_t cmd, uint8_t * io_status)
{
    if (s_iecDev != 8) {
        if (io_status) {
            *io_status |= 0x80;
        }
        return;
    }
    s_iecSa = cmd & 0x0F;
}

void c64_bridge_iec_ciout(uint8_t byte, uint8_t * io_status)
{
    if (s_iecDev != 8) {
        if (io_status) {
            *io_status |= 0x80;
        }
        return;
    }
    if (s_iecOpening) {
        if (s_iecNameLen < sizeof(s_iecNameBuf) - 1) {
            s_iecNameBuf[s_iecNameLen++] = (char)byte;
            s_iecNameBuf[s_iecNameLen]   = '\0';
        }
        return;
    }
    if (!s_iecListening) {
        return;
    }
    IecChannel & ch = s_iecCh[s_iecSa & 0x0F];
    if (!ch.open) {
        return;
    }
    if (ch.writeMode) {
        constexpr uint32_t MAX_WRITE_BYTES = 262144u;
        if (ch.len >= ch.cap) {
            if (ch.cap >= MAX_WRITE_BYTES) {
                if (io_status) {
                    *io_status |= 0x01; // Write error
                }
                return;
            }
            const uint32_t newCap = (ch.cap * 2u <= MAX_WRITE_BYTES) ? (ch.cap * 2u) : MAX_WRITE_BYTES;
            uint8_t * nb = iec_alloc(newCap);
            if (!nb) {
                if (io_status) {
                    *io_status |= 0x01;
                }
                return;
            }
            if (ch.len > 0 && ch.data) {
                memcpy(nb, ch.data, ch.len);
            }
            free(ch.data);
            ch.data = nb;
            ch.cap  = newCap;
        }
        ch.data[ch.len++] = byte;
    } else if (ch.isDirectBuf && ch.data && ch.pos < ch.len) {
        ch.data[ch.pos++] = byte;
    }
}

void c64_bridge_iec_unlsn(uint8_t * io_status)
{
    (void)io_status;
    if (s_iecListening && s_iecDev == 8 && s_iecOpening) {
        s_iecNameBuf[s_iecNameLen] = '\0';
        if (s_iecSa == 15) {
            if (s_iecNameLen > 0) {
                iec_exec_dos_cmd();
            }
        } else {
            iec_open_channel(s_iecSa);
        }
    }
    s_iecListening = false;
    s_iecOpening   = false;
}

void c64_bridge_iec_untlk(uint8_t * io_status)
{
    (void)io_status;
    if (s_iecTalking && s_iecDev == 8 && s_iecSa == 15 && s_iecErrPos >= s_iecErrLen) {
        iec_set_error("00, OK,00,00\r");
    }
    s_iecTalking = false;
}

uint8_t c64_bridge_iec_acptr(uint8_t * io_status)
{
    if (s_iecDev != 8) {
        if (io_status) {
            *io_status |= 0x82; // Timeout + DNP
        }
        return 0x00;
    }

    if (s_iecSa == 15) {
        if (s_iecErrPos >= s_iecErrLen) {
            if (io_status) {
                *io_status |= 0x42;
            }
            iec_set_error("00, OK,00,00\r");
            return 0x0D;
        }
        const uint8_t b = (uint8_t)s_iecErrBuf[s_iecErrPos++];
        if (s_iecErrPos >= s_iecErrLen && io_status) {
            *io_status |= 0x40; // EOI
        }
        return b;
    }

    IecChannel & ch = s_iecCh[s_iecSa & 0x0F];
    if (!ch.open || !ch.data || ch.pos >= ch.len) {
        if (io_status) {
            *io_status |= 0x42; // EOI + Read Timeout (EOF)
        }
        return 0x0D;
    }
    const uint8_t b = ch.data[ch.pos++];
    if (ch.pos >= ch.len && io_status) {
        *io_status |= 0x40; // EOI on last byte
    }
    return b;
}

/* =========================================================================
 * DAC Continuous Audio on GPIO 25 ONLY (DAC_CHANNEL_MASK_CH0 @ 22050 Hz)
 * NEVER touch GPIO 26 (PS/2 Mouse CLK on TTGO VGA32)!
 * ========================================================================= */
bool c64_bridge_audio_init(uint32_t sample_rate_hz)
{
    if (s_dacStarted && s_dacHandle != nullptr) {
        return true;
    }

    dac_continuous_config_t cont_cfg = {};
    cont_cfg.chan_mask = DAC_CHANNEL_MASK_CH0;      // Exclusively GPIO 25!
    cont_cfg.desc_num  = 6;
    cont_cfg.buf_size  = 512;
    cont_cfg.freq_hz   = sample_rate_hz ? sample_rate_hz : C64_AUDIO_SAMPLERATE;
    cont_cfg.offset    = 0;
    cont_cfg.clk_src   = DAC_DIGI_CLK_SRC_DEFAULT;  // Keep APLL untouched for FabGL2 VGA!
    cont_cfg.chan_mode = DAC_CHANNEL_MODE_SIMUL;

    esp_err_t err = dac_continuous_new_channels(&cont_cfg, &s_dacHandle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "dac_continuous_new_channels failed: %s", esp_err_to_name(err));
        s_dacHandle = nullptr;
        return false;
    }

    err = dac_continuous_enable(s_dacHandle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "dac_continuous_enable failed: %s", esp_err_to_name(err));
        dac_continuous_del_channels(s_dacHandle);
        s_dacHandle = nullptr;
        return false;
    }

    s_dacStarted = true;
    c64_bridge_audio_silence(512);
    return true;
}

void c64_bridge_audio_submit_s16(const int16_t * samples, size_t count)
{
    if (!s_dacStarted || !s_dacHandle || !samples || count == 0) {
        vTaskDelay(pdMS_TO_TICKS(15));
        return;
    }

    if (s_osdVisible || s_audioMuted || s_audioVolumePct == 0 || s_warpMode) {
        c64_bridge_audio_silence(count);
        return;
    }

    size_t offset = 0;
    while (offset < count) {
        size_t chunk = count - offset;
        if (chunk > sizeof(s_dacConvBuf)) {
            chunk = sizeof(s_dacConvBuf);
        }
        for (size_t i = 0; i < chunk; ++i) {
            const int32_t s = c64_scale_audio_sample(samples[offset + i], s_audioVolumePct, false);
            s_dacConvBuf[i] = (uint8_t)((s + 32768) >> 8);
        }
        size_t bytesLoaded = 0;
        dac_continuous_write(s_dacHandle, s_dacConvBuf, chunk, &bytesLoaded, pdMS_TO_TICKS(50));
        offset += chunk;
    }
}

void c64_bridge_audio_silence(size_t count)
{
    if (!s_dacStarted || !s_dacHandle || count == 0) {
        vTaskDelay(pdMS_TO_TICKS(15));
        return;
    }
    if (count > sizeof(s_dacConvBuf)) {
        count = sizeof(s_dacConvBuf);
    }
    memset(s_dacConvBuf, 128, count);
    size_t bytesLoaded = 0;
    dac_continuous_write(s_dacHandle, s_dacConvBuf, count, &bytesLoaded, pdMS_TO_TICKS(20));
    if (s_osdVisible) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void c64_bridge_audio_stop(void)
{
    if (s_dacHandle) {
        if (s_dacStarted) {
            dac_continuous_disable(s_dacHandle);
            s_dacStarted = false;
        }
        dac_continuous_del_channels(s_dacHandle);
        s_dacHandle = nullptr;
    }
}

} // extern "C"
