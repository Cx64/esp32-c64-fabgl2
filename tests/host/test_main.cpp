#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "host_stubs.h"
#include "c64.h"
#include "cpu.h"
#include "cia1.h"
#include "cia2.h"
#include "vic.h"
#include "roms.h"
#include "pla.h"
#include "cartridge.h"
#include "emuapi.h"
#include "reSID.h"
#include "wifi_fileman_utils.h"
#include "c64_media_utils.h"
#include "disk_writer.h"
#include "mouse_emu.h"
#include "gamepad_emu.h"
#include "kbd_layouts.h"
#include "c64_palettes.h"
#include "c64_fabgl_bridge.h"
#include "savestate.h"
#include "screenshot.h"

void SND_Process(void * stream, int len);

#define TEST_ASSERT(cond)                                                       \
    do {                                                                        \
        if (!(cond)) {                                                          \
            fprintf(stderr, "    ASSERT FAILED (%s:%d): %s\n",                  \
                    __FILE__, __LINE__, #cond);                                 \
            return false;                                                       \
        }                                                                       \
    } while (0)

#define TEST_ASSERT_EQ(a, b)                                                    \
    do {                                                                        \
        const long long _va = (long long)(a);                                   \
        const long long _vb = (long long)(b);                                   \
        if (_va != _vb) {                                                       \
            fprintf(stderr, "    ASSERT_EQ FAILED (%s:%d): %s (%lld) != %s (%lld)\n", \
                    __FILE__, __LINE__, #a, _va, #b, _vb);                      \
            return false;                                                       \
        }                                                                       \
    } while (0)

static char screencode_to_ascii(uint8_t sc)
{
    sc &= 0x7Fu;
    if (sc == 0) return '@';
    if (sc >= 1 && sc <= 26) return (char)('A' + (sc - 1));
    if (sc == 27) return '[';
    if (sc == 29) return ']';
    if (sc >= 32 && sc <= 63) return (char)sc;
    return '?';
}

static uint8_t host_cpu_read_byte(uint16_t addr)
{
    const uint16_t savedPc = cpu.pc;
    cpu.RAM[0x0380] = 0xAD; // LDA abs
    cpu.RAM[0x0381] = (uint8_t)(addr & 0xFFu);
    cpu.RAM[0x0382] = (uint8_t)(addr >> 8);
    cpu.RAM[0x0383] = 0x4C; // JMP $0383
    cpu.RAM[0x0384] = 0x83;
    cpu.RAM[0x0385] = 0x03;
    cpu.pc          = 0x0380;
    cpu.cyclesPending = 0;
    cpu_clock(4);
    cpu.pc = savedPc;
    return cpu.a;
}

static void host_cpu_write_byte(uint16_t addr, uint8_t val)
{
    const uint16_t savedPc = cpu.pc;
    cpu.RAM[0x0380] = 0xA9; // LDA #val
    cpu.RAM[0x0381] = val;
    cpu.RAM[0x0382] = 0x8D; // STA abs
    cpu.RAM[0x0383] = (uint8_t)(addr & 0xFFu);
    cpu.RAM[0x0384] = (uint8_t)(addr >> 8);
    cpu.RAM[0x0385] = 0x4C; // JMP $0385
    cpu.RAM[0x0386] = 0x85;
    cpu.RAM[0x0387] = 0x03;
    cpu.pc          = 0x0380;
    cpu.cyclesPending = 0;
    cpu_clock(6);
    cpu.pc = savedPc;
}

static bool screen_contains(const char * needle)
{
    char text[1001];
    for (int i = 0; i < 1000; ++i) {
        text[i] = screencode_to_ascii(cpu.RAM[0x0400 + i]);
    }
    text[1000] = '\0';
    return strstr(text, needle) != nullptr;
}

static void be16(uint8_t * dst, uint16_t v)
{
    dst[0] = (uint8_t)((v >> 8) & 0xFF);
    dst[1] = (uint8_t)(v & 0xFF);
}

static void be32(uint8_t * dst, uint32_t v)
{
    dst[0] = (uint8_t)((v >> 24) & 0xFF);
    dst[1] = (uint8_t)((v >> 16) & 0xFF);
    dst[2] = (uint8_t)((v >> 8) & 0xFF);
    dst[3] = (uint8_t)(v & 0xFF);
}

struct CrtChipSpec {
    uint16_t type; // 0 = ROM, 2 = Flash/EPROM
    uint16_t bank;
    uint16_t loadAddr;
    uint16_t size;
    uint8_t  fillByte;
};

static bool write_synthetic_crt(const char *       path,
                                const char *       name,
                                uint16_t           hwType,
                                uint8_t            exrom,
                                uint8_t            game,
                                const CrtChipSpec * chips,
                                int                chipCount)
{
    FILE * f = fopen(path, "wb");
    if (!f) return false;

    uint8_t hdr[64];
    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr, "C64 CARTRIDGE   ", 16);
    be32(hdr + 0x10, 0x40);
    be16(hdr + 0x14, 0x0100);
    be16(hdr + 0x16, hwType);
    hdr[0x18] = exrom;
    hdr[0x19] = game;
    if (name) {
        snprintf(reinterpret_cast<char *>(hdr + 0x20), 32, "%s", name);
    }
    if (fwrite(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
        fclose(f);
        return false;
    }

    for (int i = 0; i < chipCount; ++i) {
        uint8_t chdr[16];
        memset(chdr, 0, sizeof(chdr));
        memcpy(chdr, "CHIP", 4);
        be32(chdr + 0x04, 16u + chips[i].size);
        be16(chdr + 0x08, chips[i].type);
        be16(chdr + 0x0A, chips[i].bank);
        be16(chdr + 0x0C, chips[i].loadAddr);
        be16(chdr + 0x0E, chips[i].size);
        if (fwrite(chdr, 1, sizeof(chdr), f) != sizeof(chdr)) {
            fclose(f);
            return false;
        }
        uint8_t * data = static_cast<uint8_t *>(malloc(chips[i].size));
        if (!data) {
            fclose(f);
            return false;
        }
        memset(data, chips[i].fillByte, chips[i].size);
        data[0] = (uint8_t)(chips[i].bank & 0xFF);
        data[1] = (uint8_t)(chips[i].loadAddr >> 8);
        if (fwrite(data, 1, chips[i].size, f) != chips[i].size) {
            free(data);
            fclose(f);
            return false;
        }
        free(data);
    }

    fclose(f);
    return true;
}

/* =========================================================================
 * Test 1: C64 cold boot -> BASIC V2 READY screen
 * ========================================================================= */
static bool test_c64_cold_boot_basic_ready(void)
{
    host_stubs_reset();
    cart_unload();
    c64_Init();

    for (int frame = 0; frame < 120; ++frame) {
        for (int line = 0; line < LINECNT; ++line) {
            c64_Step();
        }
    }

    TEST_ASSERT(g_hostVsyncCount >= 119);
    TEST_ASSERT(screen_contains("COMMODORE 64 BASIC V2"));
    TEST_ASSERT(screen_contains("38911 BASIC BYTES FREE"));
    TEST_ASSERT(screen_contains("READY."));
    return true;
}

/* =========================================================================
 * Test 2: CPU 6510 execution & PLA $00/$01 memory banking
 * ========================================================================= */
static bool test_cpu_6510_and_pla_banking(void)
{
    host_stubs_reset();
    cart_unload();
    c64_Init();

    /* Default $01=$37: BASIC ROM visible at $A000, Kernal ROM at $E000 */
    TEST_ASSERT_EQ(cpu.plaMode, 0x07);
    TEST_ASSERT_EQ(host_cpu_read_byte(0xA000), rom_basic[0]);
    TEST_ASSERT_EQ(host_cpu_read_byte(0xE000), rom_kernal[0]);

    /* Write goes to underlying RAM even when ROM is banked in for reads */
    cpu.RAM[0xA000] = 0x11;
    host_cpu_write_byte(0xA000, 0x5A);
    TEST_ASSERT_EQ(cpu.RAM[0xA000], 0x5A);
    TEST_ASSERT_EQ(host_cpu_read_byte(0xA000), rom_basic[0]);

    /* Switch $01 = $34 -> all RAM mode reveals $5A at $A000 */
    host_cpu_write_byte(0x0001, 0x34);
    TEST_ASSERT_EQ(cpu.plaMode, 0x04);
    TEST_ASSERT_EQ(host_cpu_read_byte(0xA000), 0x5A);

    /* Restore $01 = $37 */
    host_cpu_write_byte(0x0001, 0x37);
    TEST_ASSERT_EQ(cpu.plaMode, 0x07);

    /* Small 6502 routine at $C000: sum 1..10, store result at $C100, JMP $C010 */
    const uint8_t prog[] = {
        0x78,             // SEI
        0xA9, 0x00,       // LDA #$00
        0xA2, 0x0A,       // LDX #$0A
        0x18,             // CLC (loop @ $C005)
        0x86, 0xFB,       // STX $FB
        0x65, 0xFB,       // ADC $FB
        0xCA,             // DEX
        0xD0, 0xF9,       // BNE $C005
        0x8D, 0x00, 0xC1, // STA $C100
        0x4C, 0x10, 0xC0  // JMP $C010
    };
    memcpy(&cpu.RAM[0xC000], prog, sizeof(prog));
    cpu.RAM[0xC100] = 0x00;
    cpu.pc          = 0xC000;
    cpu.cyclesPending = 0;

    cpu_clock(500);

    TEST_ASSERT_EQ(cpu.RAM[0xC100], 55);
    return true;
}

/* =========================================================================
 * Test 3: CIA1 Joystick Port 1/2, Swap, and Timer A ICR
 * ========================================================================= */
static bool test_cia_timers_and_joystick(void)
{
    host_stubs_reset();
    cart_unload();
    c64_Init();

    /* Configure CIA1 DDRA/DDRB as inputs ($00) like Kernal default */
    cia1_write(0x02, 0x00);
    cia1_write(0x03, 0x00);
    cpu.swapJoysticks = 0;

    g_hostJoyMask = MASK_JOY2_UP | MASK_JOY2_BTN | MASK_JOY1_LEFT;
    TEST_ASSERT_EQ((cia1PORTA() & 0x1F), (uint8_t)(0x1F & ~(0x01 | 0x10)));
    TEST_ASSERT_EQ((cia1PORTB() & 0x1F), (uint8_t)(0x1F & ~0x04));

    /* Swap joysticks via emu_SwapJoysticks(0) */
    TEST_ASSERT_EQ(emu_SwapJoysticks(0), 1);
    TEST_ASSERT_EQ((cia1PORTA() & 0x1F), (uint8_t)(0x1F & ~0x04));
    TEST_ASSERT_EQ((cia1PORTB() & 0x1F), (uint8_t)(0x1F & ~(0x01 | 0x10)));
    TEST_ASSERT_EQ(emu_SwapJoysticks(0), 0);

    /* CIA1 Timer A one-shot underflow sets ICR bit 0 (reads clear it) */
    (void)cia1_read(0x0D);
    cia1_write(0x04, 0x04); // Latch lo = 4
    cia1_write(0x05, 0x00); // Latch hi = 0
    cia1_write(0x0D, 0x81); // Enable Timer A IRQ mask
    cia1_write(0x0E, 0x09); // Start + one-shot
    cia1_clock(10);

    const uint8_t icr1 = cia1_read(0x0D);
    const uint8_t icr2 = cia1_read(0x0D);
    TEST_ASSERT_EQ((icr1 & 0x81), 0x81);
    TEST_ASSERT_EQ((icr2 & 0x01), 0x00);
    return true;
}

/* =========================================================================
 * Test 4: VIC-II $D01E / $D01F read-only writes and read-to-clear
 * ========================================================================= */
static bool test_vic_readonly_collision_registers(void)
{
    host_stubs_reset();
    cart_unload();
    c64_Init();

    (void)vic_read(0x1E);
    (void)vic_read(0x1F);

    vic_write(0x1E, 0xFF);
    vic_write(0x1F, 0xAA);
    TEST_ASSERT_EQ(vic_read(0x1E), 0x00);
    TEST_ASSERT_EQ(vic_read(0x1F), 0x00);

    cpu.vic.R[0x1E] = 0x03;
    cpu.vic.R[0x1F] = 0x05;
    TEST_ASSERT_EQ(vic_read(0x1E), 0x03);
    TEST_ASSERT_EQ(vic_read(0x1E), 0x00);
    TEST_ASSERT_EQ(vic_read(0x1F), 0x05);
    TEST_ASSERT_EQ(vic_read(0x1F), 0x00);
    return true;
}

/* =========================================================================
 * Test 5: VIC-II Multi-sprite collision mask + Top-border sequencer (Airwolf fix)
 * ========================================================================= */
static bool run_topborder_collision_case(uint8_t d011Val,
                                         int     firstSpriteRow,
                                         int     lastSpriteRow)
{
    host_stubs_reset();
    cart_unload();
    c64_Init();

    /* Prevent Kernal IRQ handler from altering VIC registers during the test frame */
    cpu.RAM[0xC000] = 0x78; // SEI
    cpu.RAM[0xC001] = 0x4C; // JMP $C001
    cpu.RAM[0xC002] = 0x01;
    cpu.RAM[0xC003] = 0xC0;
    cpu.pc          = 0xC000;
    cpu.cpustatus  |= 0x04;

    /* Sanity check: C64 char ROM reverse space ($A0) is solid 0xFF */
    TEST_ASSERT_EQ(rom_characters[0xA0 * 8], 0xFF);

    /* Screen RAM at $0400, Charset at $1000 (VIC bank 0 Char ROM) */
    vic_write(0x18, 0x14);
    memset(&cpu.RAM[0x0400], 0xA0, 120); // Solid foreground in first 3 rows

    /* Sprite data at $2000 (pointer 0x80) and $2040 (pointer 0x81): solid ONLY in selected rows */
    memset(&cpu.RAM[0x2000], 0x00, 128);
    for (int row = firstSpriteRow; row <= lastSpriteRow; ++row) {
        cpu.RAM[0x2000 + row * 3 + 0] = 0xFF;
        cpu.RAM[0x2000 + row * 3 + 1] = 0xFF;
        cpu.RAM[0x2000 + row * 3 + 2] = 0xFF;
        cpu.RAM[0x2040 + row * 3 + 0] = 0xFF;
        cpu.RAM[0x2040 + row * 3 + 1] = 0xFF;
        cpu.RAM[0x2040 + row * 3 + 2] = 0xFF;
    }
    cpu.RAM[0x07F8] = 0x80; // Sprite 0 ptr
    cpu.RAM[0x07F9] = 0x81; // Sprite 1 ptr

    /* Place Sprite 0 (MDP=0) and Sprite 1 (MDP=1) overlapping at X=40, Y=48 */
    vic_write(0x15, 0x03); // Enable sprites 0 and 1
    vic_write(0x1B, 0x02); // Sprite 1 behind background (MDP bit 1), Sprite 0 in front
    vic_write(0x10, 0x00);
    vic_write(0x00, 40);
    vic_write(0x01, 48);
    vic_write(0x02, 40);
    vic_write(0x03, 48);
    vic_write(0x27, 1);
    vic_write(0x28, 7);

    /* Step one frame to settle rasterLine back to 0 cleanly, apply d011Val, clear collisions */
    cpu.vic.rasterLine = 0;
    vic_write(0x11, d011Val);
    (void)vic_read(0x1E);
    (void)vic_read(0x1F);

    for (int line = 0; line < LINECNT; ++line) {
        vic_do();
    }

    const uint8_t d01e = vic_read(0x1E);
    const uint8_t d01f = vic_read(0x1F);
    TEST_ASSERT_EQ((d01e & 0x03), 0x03);
    TEST_ASSERT_EQ(vic_read(0x1E), 0x00);
    TEST_ASSERT_EQ((d01f & 0x03), 0x03);
    TEST_ASSERT_EQ(vic_read(0x1F), 0x00);
    return true;
}

static bool test_vic_multisprite_and_topborder_collision(void)
{
    /* Case A: YSCROLL=0, RSEL=0 -> badline at raster 48, sprite pixels ONLY on lines 48..50 (< FIRSTDISPLAYLINE=51) */
    if (!run_topborder_collision_case(0x10, 0, 2)) {
        return false;
    }
    /* Case B: YSCROLL=3, RSEL=0 -> badline at raster 51, sprite pixels ONLY on lines 51..54 (behind borderFlag=1, firstLine=55) */
    if (!run_topborder_collision_case(0x13, 3, 6)) {
        return false;
    }
    return true;
}

/* =========================================================================
 * Test 6: Cartridge .CRT parsers & mappers
 * ========================================================================= */
static bool test_cartridge_mappers_crt(void)
{
    const char * tmpCrt = "/tmp/c64_host_test.crt";
    char errMsg[64] = {0};

    host_stubs_reset();
    cart_unload();
    c64_Init();

    /* 1. Generic 8 KB (Type 0, EXROM=0, GAME=1) */
    {
        const CrtChipSpec chips[] = { {0, 0, 0x8000, 8192, 0xA5} };
        TEST_ASSERT(write_synthetic_crt(tmpCrt, "GEN8K", 0, 0, 1, chips, 1));
        TEST_ASSERT(cart_load_crt(tmpCrt, errMsg, sizeof(errMsg)));
        unlink(tmpCrt);
        cart_reset();
        TEST_ASSERT(cart_is_loaded());
        TEST_ASSERT_EQ(cpu._exrom, 0);
        TEST_ASSERT_EQ(cpu._game, 1);
        TEST_ASSERT_EQ(host_cpu_read_byte(0x8002), 0xA5);
        cart_unload();
        TEST_ASSERT(!cart_is_loaded());
    }

    /* 2. Generic 16 KB (Type 0, EXROM=0, GAME=0) */
    {
        const CrtChipSpec chips[] = {
            {0, 0, 0x8000, 8192, 0x11},
            {0, 0, 0xA000, 8192, 0x22},
        };
        TEST_ASSERT(write_synthetic_crt(tmpCrt, "GEN16K", 0, 0, 0, chips, 2));
        TEST_ASSERT(cart_load_crt(tmpCrt, errMsg, sizeof(errMsg)));
        unlink(tmpCrt);
        cart_reset();
        TEST_ASSERT_EQ(cpu._exrom, 0);
        TEST_ASSERT_EQ(cpu._game, 0);
        TEST_ASSERT_EQ(host_cpu_read_byte(0x8002), 0x11);
        TEST_ASSERT_EQ(host_cpu_read_byte(0xA002), 0x22);
        cart_unload();
    }

    /* 3. Ocean Type 1 (Type 5, 4 banks @ $8000 via $DE00) */
    {
        const CrtChipSpec chips[] = {
            {0, 0, 0x8000, 8192, 0x30},
            {0, 1, 0x8000, 8192, 0x31},
            {0, 2, 0x8000, 8192, 0x32},
            {0, 3, 0x8000, 8192, 0x33},
        };
        TEST_ASSERT(write_synthetic_crt(tmpCrt, "OCEAN", 5, 0, 0, chips, 4));
        TEST_ASSERT(cart_load_crt(tmpCrt, errMsg, sizeof(errMsg)));
        unlink(tmpCrt);
        cart_reset();
        TEST_ASSERT_EQ(host_cpu_read_byte(0x8000), 0);
        cart_io1_write(0xDE00, 2);
        TEST_ASSERT_EQ(host_cpu_read_byte(0x8000), 2);
        TEST_ASSERT_EQ(host_cpu_read_byte(0x8002), 0x32);
        cart_unload();
    }

    /* 4. Magic Desk (Type 19, 4 banks + disable bit 0x80) */
    {
        const CrtChipSpec chips[] = {
            {0, 0, 0x8000, 8192, 0x40},
            {0, 1, 0x8000, 8192, 0x41},
            {0, 2, 0x8000, 8192, 0x42},
            {0, 3, 0x8000, 8192, 0x43},
        };
        TEST_ASSERT(write_synthetic_crt(tmpCrt, "MAGIC", 19, 0, 1, chips, 4));
        TEST_ASSERT(cart_load_crt(tmpCrt, errMsg, sizeof(errMsg)));
        unlink(tmpCrt);
        cart_reset();
        cart_io1_write(0xDE00, 3);
        TEST_ASSERT_EQ(cpu._exrom, 0);
        TEST_ASSERT_EQ(host_cpu_read_byte(0x8002), 0x43);
        cart_io1_write(0xDE00, 0x80); // Disable cartridge
        TEST_ASSERT_EQ(cpu._exrom, 1);
        cart_unload();
    }

    /* 5. EasyFlash (Type 32, 2 banks + $DE02 mode control + $DFxx 256B RAM) */
    {
        const CrtChipSpec chips[] = {
            {2, 0, 0x8000, 8192, 0x50},
            {2, 0, 0xA000, 8192, 0x60},
            {2, 1, 0x8000, 8192, 0x51},
            {2, 1, 0xE000, 8192, 0x61},
        };
        TEST_ASSERT(write_synthetic_crt(tmpCrt, "EASYFLASH", 32, 1, 0, chips, 4));
        TEST_ASSERT(cart_load_crt(tmpCrt, errMsg, sizeof(errMsg)));
        unlink(tmpCrt);
        cart_reset();
        TEST_ASSERT_EQ(cpu._exrom, 1);
        TEST_ASSERT_EQ(cpu._game, 0);
        cart_io1_write(0xDE00, 1);
        cart_io1_write(0xDE02, 0x07); // 16K mode: EXROM=0, GAME=0
        TEST_ASSERT_EQ(cpu._exrom, 0);
        TEST_ASSERT_EQ(cpu._game, 0);
        TEST_ASSERT_EQ(host_cpu_read_byte(0x8002), 0x51);
        cart_io2_write(0xDF42, 0xA7);
        TEST_ASSERT_EQ(cart_io2_read(0xDF42), 0xA7);
        cart_unload();
    }

    /* 6. Generic Ultimax (Type 0, EXROM=1, GAME=0) */
    {
        const CrtChipSpec chips[] = {
            {0, 0, 0x8000, 8192, 0x71},
            {0, 0, 0xE000, 8192, 0x79},
        };
        TEST_ASSERT(write_synthetic_crt(tmpCrt, "ULTIMAX", 0, 1, 0, chips, 2));
        TEST_ASSERT(cart_load_crt(tmpCrt, errMsg, sizeof(errMsg)));
        unlink(tmpCrt);
        cart_reset();
        TEST_ASSERT_EQ(cpu._exrom, 1);
        TEST_ASSERT_EQ(cpu._game, 0);
        TEST_ASSERT_EQ(host_cpu_read_byte(0x8002), 0x71);
        TEST_ASSERT_EQ(host_cpu_read_byte(0xE002), 0x79);
        cart_unload();
    }

    /* 7. Simons' BASIC (Type 4: starts 16K EXROM=0/GAME=0; IO1 read -> 8K; IO1 write -> 16K) */
    {
        const CrtChipSpec chips[] = {
            {0, 0, 0x8000, 8192, 0x81},
            {0, 0, 0xA000, 8192, 0x82},
        };
        TEST_ASSERT(write_synthetic_crt(tmpCrt, "SIMONS", 4, 0, 0, chips, 2));
        TEST_ASSERT(cart_load_crt(tmpCrt, errMsg, sizeof(errMsg)));
        unlink(tmpCrt);
        cart_reset();
        TEST_ASSERT_EQ(cpu._exrom, 0);
        TEST_ASSERT_EQ(cpu._game, 0);
        TEST_ASSERT_EQ(host_cpu_read_byte(0x8002), 0x81);
        TEST_ASSERT_EQ(host_cpu_read_byte(0xA002), 0x82);
        (void)cart_io1_read(0xDE00); // Switch to 8K: $A000 exposes BASIC ROM
        TEST_ASSERT_EQ(cpu._exrom, 0);
        TEST_ASSERT_EQ(cpu._game, 1);
        TEST_ASSERT_EQ(host_cpu_read_byte(0xA000), rom_basic[0]);
        cart_io1_write(0xDE00, 0);   // Switch back to 16K
        TEST_ASSERT_EQ(cpu._game, 0);
        TEST_ASSERT_EQ(host_cpu_read_byte(0xA002), 0x82);
        cart_unload();
    }

    /* 8. C64GS (Type 15: IO1 write low addr bits select bank, IO1 read resets bank 0) */
    {
        const CrtChipSpec chips[] = {
            {0, 0, 0x8000, 8192, 0x90},
            {0, 1, 0x8000, 8192, 0x91},
            {0, 2, 0x8000, 8192, 0x92},
            {0, 3, 0x8000, 8192, 0x93},
        };
        TEST_ASSERT(write_synthetic_crt(tmpCrt, "C64GS", 15, 0, 1, chips, 4));
        TEST_ASSERT(cart_load_crt(tmpCrt, errMsg, sizeof(errMsg)));
        unlink(tmpCrt);
        cart_reset();
        TEST_ASSERT_EQ(host_cpu_read_byte(0x8002), 0x90);
        cart_io1_write(0xDE03, 0);
        TEST_ASSERT_EQ(host_cpu_read_byte(0x8002), 0x93);
        (void)cart_io1_read(0xDE00);
        TEST_ASSERT_EQ(host_cpu_read_byte(0x8002), 0x90);
        cart_unload();
    }

    /* 9. Dinamic (Type 17: IO1 read low nibble selects bank) */
    {
        const CrtChipSpec chips[] = {
            {0, 0, 0x8000, 8192, 0xB0},
            {0, 1, 0x8000, 8192, 0xB1},
            {0, 2, 0x8000, 8192, 0xB2},
        };
        TEST_ASSERT(write_synthetic_crt(tmpCrt, "DINAMIC", 17, 0, 1, chips, 3));
        TEST_ASSERT(cart_load_crt(tmpCrt, errMsg, sizeof(errMsg)));
        unlink(tmpCrt);
        cart_reset();
        (void)cart_io1_read(0xDE02);
        TEST_ASSERT_EQ(host_cpu_read_byte(0x8002), 0xB2);
        /* Keep loaded to verify bad load below leaves valid cartridge intact */
    }

    /* 10. Invalid header rejected cleanly while preserving active cartridge */
    {
        FILE * bad = fopen(tmpCrt, "wb");
        TEST_ASSERT(bad != nullptr);
        fwrite("NOT_A_CRT_FILE_HEADER_1234567890", 1, 32, bad);
        fclose(bad);
        errMsg[0] = '\0';
        TEST_ASSERT(!cart_load_crt(tmpCrt, errMsg, sizeof(errMsg)));
        unlink(tmpCrt);
        TEST_ASSERT(errMsg[0] != '\0');
        TEST_ASSERT(cart_is_loaded());
        TEST_ASSERT_EQ(host_cpu_read_byte(0x8002), 0xB2);
        cart_unload();
        TEST_ASSERT(!cart_is_loaded());
    }

    return true;
}

/* =========================================================================
 * Test 7: reSID waveform generation
 * ========================================================================= */
static bool test_resid_audio_generation(void)
{
    host_stubs_reset();
    cart_unload();
    c64_Init();

    playSID.setreg(0x00, 0x00); // Freq lo
    playSID.setreg(0x01, 0x10); // Freq hi (~250 Hz)
    playSID.setreg(0x05, 0x00); // Attack=0, Decay=0
    playSID.setreg(0x06, 0xF0); // Sustain=15, Release=0
    playSID.setreg(0x18, 0x0F); // Master volume = 15
    playSID.setreg(0x04, 0x21); // Sawtooth + Gate ON

    int16_t buf[512];
    int16_t minS = 32767;
    int16_t maxS = -32768;
    for (int iter = 0; iter < 8; ++iter) {
        memset(buf, 0, sizeof(buf));
        SND_Process(buf, 443);
        for (int i = 0; i < 443; ++i) {
            if (buf[i] < minS) minS = buf[i];
            if (buf[i] > maxS) maxS = buf[i];
        }
    }

    TEST_ASSERT((maxS - minS) > 100);

    /* Overflow SPSC command ring (>512 writes) and verify clean resync recovery */
    for (int i = 0; i < 600; ++i) {
        playSID.setreg(0x00, i & 0xFF);
        playSID.setreg(0x01, 0x18);
    }
    minS = 32767;
    maxS = -32768;
    for (int iter = 0; iter < 4; ++iter) {
        memset(buf, 0, sizeof(buf));
        SND_Process(buf, 443);
        for (int i = 0; i < 443; ++i) {
            if (buf[i] < minS) minS = buf[i];
            if (buf[i] > maxS) maxS = buf[i];
        }
    }
    TEST_ASSERT((maxS - minS) > 100);
    (void)playSID.getreg(0x1B);
    (void)playSID.getreg(0x1C);
    return true;
}

/* =========================================================================
 * Test 8: Wi-Fi File Manager path validation, URL decoding, JSON escaping
 * ========================================================================= */
static bool test_wifi_fileman_utils_security_and_json(void)
{
    /* URL decode */
    char s1[] = "Bubble%20Bobble%20%28EU%29%2B1.crt";
    wifi_url_decode_in_place(s1);
    TEST_ASSERT(strcmp(s1, "Bubble Bobble (EU)+1.crt") == 0);

    /* Safe SD paths (strictly confined under /sdcard/c64) */
    TEST_ASSERT(wifi_is_safe_sdcard_path("/sdcard/c64"));
    TEST_ASSERT(wifi_is_safe_sdcard_path("/sdcard/c64/saves"));
    TEST_ASSERT(wifi_is_safe_sdcard_path("/sdcard/c64/Lemmings.crt"));
    TEST_ASSERT(!wifi_is_safe_sdcard_path(nullptr));
    TEST_ASSERT(!wifi_is_safe_sdcard_path("/sdcard"));
    TEST_ASSERT(!wifi_is_safe_sdcard_path("/sdcard/c64_other"));
    TEST_ASSERT(!wifi_is_safe_sdcard_path("/sdcard/other/a.prg"));
    TEST_ASSERT(!wifi_is_safe_sdcard_path("/etc/passwd"));
    TEST_ASSERT(!wifi_is_safe_sdcard_path("/sdcard/c64/.."));
    TEST_ASSERT(!wifi_is_safe_sdcard_path("/sdcard/c64/../secret"));
    TEST_ASSERT(!wifi_is_safe_sdcard_path("/sdcard/c64//saves"));
    TEST_ASSERT(!wifi_is_safe_sdcard_path("/sdcard/c64/."));

    /* Safe filename components */
    TEST_ASSERT(wifi_is_safe_filename_component("Airwolf.crt"));
    TEST_ASSERT(!wifi_is_safe_filename_component(nullptr));
    TEST_ASSERT(!wifi_is_safe_filename_component(""));
    TEST_ASSERT(!wifi_is_safe_filename_component("."));
    TEST_ASSERT(!wifi_is_safe_filename_component(".."));
    TEST_ASSERT(!wifi_is_safe_filename_component("a/b"));
    TEST_ASSERT(!wifi_is_safe_filename_component("a\\b"));

    /* JSON escaping (regression guard for broken quotes/control chars) */
    char out[128];
    const size_t n = wifi_json_escape_str("Game \"Test\" \\ v1\n\t", out, sizeof(out));
    TEST_ASSERT(n > 0);
    TEST_ASSERT(strcmp(out, "Game \\\"Test\\\" \\\\ v1  ") == 0);
    for (size_t i = 0; i < n; ++i) {
        TEST_ASSERT((uint8_t)out[i] >= 0x20 && (uint8_t)out[i] != 0x7F);
    }
    return true;
}

struct HostDiskReadCtx {
    const char * path;
    bool         isD81;
};

static bool host_disk_read_cb(void * ctx, uint8_t track, uint8_t sector, uint8_t out256[256])
{
    const HostDiskReadCtx * c = static_cast<const HostDiskReadCtx *>(ctx);
    return c64_disk_read_sector_file(c->path, c->isD81, track, sector, out256);
}

/* =========================================================================
 * Test 9: .D64 1541 disk geometry & sector-chain PRG extraction
 * ========================================================================= */
static bool test_d64_disk_geometry_and_chain(void)
{
    /* Verify 1541 4-zone geometry */
    TEST_ASSERT(!c64_disk_is_d81("game.d64"));
    TEST_ASSERT_EQ(c64_disk_track_sector_offset(false, 1, 0), 0L);
    TEST_ASSERT_EQ(c64_disk_track_sector_offset(false, 18, 0), 91392L);  // 17 * 21 * 256
    TEST_ASSERT_EQ(c64_disk_track_sector_offset(false, 18, 1), 91648L);
    TEST_ASSERT_EQ(c64_disk_track_sector_offset(false, 35, 16), 174592L); // 683 sectors - 1
    TEST_ASSERT_EQ(c64_disk_track_sector_offset(false, 0, 0), -1L);
    TEST_ASSERT_EQ(c64_disk_track_sector_offset(false, 41, 0), -1L);
    TEST_ASSERT_EQ(c64_disk_track_sector_offset(false, 1, 21), -1L);
    TEST_ASSERT_EQ(c64_disk_track_sector_offset(false, 18, 19), -1L);

    const char * tmpD64 = "/tmp/c64_host_test.d64";
    uint8_t * disk = static_cast<uint8_t *>(calloc(1, 174848u));
    TEST_ASSERT(disk != nullptr);

    /* 3-sector PRG chain: T17/S0 -> T17/S1 -> T17/S2 (final nextT=0, nextS=15) */
    const long offS0 = c64_disk_track_sector_offset(false, 17, 0);
    const long offS1 = c64_disk_track_sector_offset(false, 17, 1);
    const long offS2 = c64_disk_track_sector_offset(false, 17, 2);
    TEST_ASSERT(offS0 >= 0 && offS1 >= 0 && offS2 >= 0);

    disk[offS0 + 0] = 17;
    disk[offS0 + 1] = 1;
    disk[offS0 + 2] = 0x01; // Load addr lo ($0801)
    disk[offS0 + 3] = 0x08; // Load addr hi
    for (int i = 4; i < 256; ++i) {
        disk[offS0 + i] = (uint8_t)((i - 4) & 0xFF);
    }

    disk[offS1 + 0] = 17;
    disk[offS1 + 1] = 2;
    for (int i = 2; i < 256; ++i) {
        disk[offS1 + i] = (uint8_t)(0xA0 ^ (i - 2));
    }

    disk[offS2 + 0] = 0;
    disk[offS2 + 1] = 15; // Valid bytes 2..15 -> 14 bytes
    for (int i = 2; i <= 15; ++i) {
        disk[offS2 + i] = (uint8_t)(0xE0 + (i - 2));
    }

    /* Cyclic self-loop at T1/S0 to ensure cycle guard terminates cleanly */
    disk[0] = 1;
    disk[1] = 0;
    disk[2] = 0x01;
    disk[3] = 0x08;

    FILE * f = fopen(tmpD64, "wb");
    TEST_ASSERT(f != nullptr);
    TEST_ASSERT_EQ(fwrite(disk, 1, 174848u, f), 174848u);
    fclose(f);
    free(disk);

    uint8_t  outPrg[1024];
    uint16_t loadAddr = 0;
    uint32_t outLen   = 0;
    HostDiskReadCtx ctx = { tmpD64, false };
    TEST_ASSERT(c64_disk_extract_chain_cb(host_disk_read_cb, &ctx, 17, 0, &loadAddr, outPrg, sizeof(outPrg), &outLen));
    TEST_ASSERT_EQ(loadAddr, 0x0801);
    TEST_ASSERT_EQ(outLen, 520u); // 252 + 254 + 14
    TEST_ASSERT_EQ(outPrg[0], 0);
    TEST_ASSERT_EQ(outPrg[251], 251);
    TEST_ASSERT_EQ(outPrg[252], 0xA0);
    TEST_ASSERT_EQ(outPrg[506], 0xE0);
    TEST_ASSERT_EQ(outPrg[519], 0xED);

    /* Verify bounded output on cyclic chain */
    uint8_t  cycBuf[2048];
    uint16_t cycAddr = 0;
    uint32_t cycLen  = 0;
    TEST_ASSERT(c64_disk_extract_chain_cb(host_disk_read_cb, &ctx, 1, 0, &cycAddr, cycBuf, sizeof(cycBuf), &cycLen));
    TEST_ASSERT_EQ(cycAddr, 0x0801);
    TEST_ASSERT_EQ(cycLen, sizeof(cycBuf));

    unlink(tmpD64);
    return true;
}

/* =========================================================================
 * Test 10: .D81 1581 disk geometry & sector-chain PRG extraction
 * ========================================================================= */
static bool test_d81_disk_geometry_and_chain(void)
{
    TEST_ASSERT(c64_disk_is_d81("ARCHIVE.D81"));
    TEST_ASSERT_EQ(c64_disk_track_sector_offset(true, 1, 0), 0L);
    TEST_ASSERT_EQ(c64_disk_track_sector_offset(true, 40, 0), 399360L);  // 39 * 40 * 256
    TEST_ASSERT_EQ(c64_disk_track_sector_offset(true, 40, 3), 400128L);
    TEST_ASSERT_EQ(c64_disk_track_sector_offset(true, 80, 39), 818944L); // 80 * 40 * 256 - 256
    TEST_ASSERT_EQ(c64_disk_track_sector_offset(true, 0, 0), -1L);
    TEST_ASSERT_EQ(c64_disk_track_sector_offset(true, 81, 0), -1L);
    TEST_ASSERT_EQ(c64_disk_track_sector_offset(true, 1, 40), -1L);

    const char * tmpD81 = "/tmp/c64_host_test.d81";
    uint8_t * disk = static_cast<uint8_t *>(calloc(1, 819200u));
    TEST_ASSERT(disk != nullptr);

    const long offHdr = c64_disk_track_sector_offset(true, 40, 0);
    disk[offHdr + 0] = 40;
    disk[offHdr + 1] = 3;

    /* 2-sector PRG chain: T41/S0 -> T41/S1 (final nextT=0, nextS=20 -> 19 bytes) */
    const long offS0 = c64_disk_track_sector_offset(true, 41, 0);
    const long offS1 = c64_disk_track_sector_offset(true, 41, 1);
    disk[offS0 + 0] = 41;
    disk[offS0 + 1] = 1;
    disk[offS0 + 2] = 0x00; // $C000
    disk[offS0 + 3] = 0xC0;
    for (int i = 4; i < 256; ++i) {
        disk[offS0 + i] = (uint8_t)(0x40 + ((i - 4) & 0x3F));
    }
    disk[offS1 + 0] = 0;
    disk[offS1 + 1] = 20;
    for (int i = 2; i <= 20; ++i) {
        disk[offS1 + i] = (uint8_t)(0x90 + (i - 2));
    }

    FILE * f = fopen(tmpD81, "wb");
    TEST_ASSERT(f != nullptr);
    TEST_ASSERT_EQ(fwrite(disk, 1, 819200u, f), 819200u);
    fclose(f);
    free(disk);

    uint8_t  outPrg[1024];
    uint16_t loadAddr = 0;
    uint32_t outLen   = 0;
    HostDiskReadCtx ctx = { tmpD81, true };
    TEST_ASSERT(c64_disk_extract_chain_cb(host_disk_read_cb, &ctx, 41, 0, &loadAddr, outPrg, sizeof(outPrg), &outLen));
    TEST_ASSERT_EQ(loadAddr, 0xC000);
    TEST_ASSERT_EQ(outLen, 271u); // 252 + 19
    TEST_ASSERT_EQ(outPrg[0], 0x40);
    TEST_ASSERT_EQ(outPrg[252], 0x90);
    TEST_ASSERT_EQ(outPrg[270], 0xA2);

    unlink(tmpD81);
    return true;
}

/* =========================================================================
 * Test 11: .T64 tape container header validation & PRG extraction
 * ========================================================================= */
static bool test_t64_tape_header_and_extract(void)
{
    uint8_t hdr[64];
    uint16_t scanCount = 0;

    /* Invalid signature rejected */
    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr, "NOT A VALID CONTAINER", 21);
    TEST_ASSERT(!c64_t64_validate_header(hdr, &scanCount));

    /* Valid signature with used == 0 falls back to max */
    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr, "C64 tape image file", 19);
    hdr[34] = 5;
    hdr[35] = 0;
    hdr[36] = 0;
    hdr[37] = 0;
    TEST_ASSERT(c64_t64_validate_header(hdr, &scanCount));
    TEST_ASSERT_EQ(scanCount, 5);

    /* Used > 512 clamps cleanly to 512 */
    hdr[36] = 0xE8;
    hdr[37] = 0x03; // 1000
    TEST_ASSERT(c64_t64_validate_header(hdr, &scanCount));
    TEST_ASSERT_EQ(scanCount, 512);

    /* Length calculations */
    TEST_ASSERT_EQ(c64_t64_entry_len(0x0801, 0x0821, 128, 256), 32u);
    TEST_ASSERT_EQ(c64_t64_entry_len(0x0801, 0x0801, 128, 200), 72u);  // end <= start fallback
    TEST_ASSERT_EQ(c64_t64_entry_len(0x0801, 0x0810, 300, 200), 0u);   // dataOff >= fileSize
    TEST_ASSERT_EQ(c64_t64_entry_len(0xFF00, 0xFFFF, 64, 1024), 255u); // clamps within 64K

    /* Synthetic .t64 file with 2 entries and payload extraction */
    const char * tmpT64 = "/tmp/c64_host_test.t64";
    uint8_t tape[256];
    memset(tape, 0, sizeof(tape));
    memcpy(tape, "C64S tape file", 14);
    tape[34] = 2; // max entries
    tape[36] = 2; // used entries

    /* Directory entry 0 at offset 64 (unused / empty type 0) */
    tape[64] = 0;

    /* Directory entry 1 at offset 96: normal PRG ($0801..$0821) @ offset 160 */
    tape[96 + 0] = 1;    // C64s file type
    tape[96 + 1] = 0x82; // 1541 PRG
    tape[96 + 2] = 0x01; // start lo
    tape[96 + 3] = 0x08; // start hi
    tape[96 + 4] = 0x21; // end lo
    tape[96 + 5] = 0x08; // end hi
    tape[96 + 8] = 160;  // data offset 160
    memcpy(tape + 96 + 16, "TESTTAPE        ", 16);

    for (int i = 0; i < 32; ++i) {
        tape[160 + i] = (uint8_t)(0xC0 + i);
    }

    FILE * f = fopen(tmpT64, "wb");
    TEST_ASSERT(f != nullptr);
    TEST_ASSERT_EQ(fwrite(tape, 1, sizeof(tape), f), sizeof(tape));
    fclose(f);

    uint8_t  outPrg[128];
    uint32_t outLen = 0;
    const uint32_t dataLen = c64_t64_entry_len(0x0801, 0x0821, 160u, sizeof(tape));
    TEST_ASSERT_EQ(dataLen, 32u);
    TEST_ASSERT(c64_t64_extract_prg(tmpT64, 160u, 0x0801, dataLen, outPrg, sizeof(outPrg), &outLen));
    TEST_ASSERT_EQ(outLen, 32u);
    TEST_ASSERT_EQ(outPrg[0], 0xC0);
    TEST_ASSERT_EQ(outPrg[31], 0xDF);

    unlink(tmpT64);
    return true;
}

/* =========================================================================
 * Test 12: Save State full round-trip + Ocean CRT bank + CRC32 tamper guard
 * ========================================================================= */
static bool test_savestate_roundtrip_and_crc(void)
{
    host_stubs_reset();
    cart_unload();
    c64_Init();

    /* Load a 4-bank Ocean Type 1 cartridge and select bank 2 */
    const char * tmpCrt   = "/tmp/c64_host_savestate.crt";
    const char * tmpState = "/tmp/c64_host_test_s1.c64s";
    char errMsg[64] = {0};

    const CrtChipSpec chips[] = {
        {0, 0, 0x8000, 8192, 0x10},
        {0, 1, 0x8000, 8192, 0x20},
        {0, 2, 0x8000, 8192, 0x30},
        {0, 3, 0x8000, 8192, 0x40},
    };
    TEST_ASSERT(write_synthetic_crt(tmpCrt, "OCEAN SAVE", 5, 0, 0, chips, 4));
    TEST_ASSERT(cart_load_crt(tmpCrt, errMsg, sizeof(errMsg)));
    unlink(tmpCrt);
    cart_reset();
    cart_io1_write(0xDE00, 2);

    /* Mutate RAM, Color RAM, CPU regs, VIC regs, CIA1, SID */
    for (int i = 0; i < 256; ++i) {
        cpu.RAM[0xC000 + i] = (uint8_t)(i ^ 0x5Au);
    }
    cpu.vic.COLORRAM[42] = 0x07;
    cpu.pc        = 0xC123;
    cpu.a         = 0x42;
    cpu.x         = 0x99;
    cpu.y         = 0x77;
    cpu.sp        = 0xF3;
    cpu.cpustatus = 0x35;
    vic_write(0x20, 0x02); // Border Red
    vic_write(0x21, 0x05); // Background Green
    vic_write(0x18, 0x24);
    cia1_write(0x04, 0x34);
    cia1_write(0x05, 0x12);
    playSID.setreg(0x00, 0xAB);
    playSID.setreg(0x01, 0xCD);
    playSID.setreg(0x18, 0x0E);

    char slotPath[256];
    savestate_build_slot_path("/tmp", "Ocean Game (EU).crt", 1, slotPath, sizeof(slotPath));
    TEST_ASSERT(strcmp(slotPath, "/tmp/Ocean_Game_EU_s1.c64s") == 0);

    TEST_ASSERT(savestate_save_file(tmpState, errMsg, sizeof(errMsg)));
    uint32_t stSize = 0;
    TEST_ASSERT(savestate_slot_exists(tmpState, &stSize));
    TEST_ASSERT(stSize > 66000u);

    /* Scramble machine state and switch cartridge to bank 0 */
    memset(&cpu.RAM[0xC000], 0x00, 256);
    cpu.vic.COLORRAM[42] = 0x00;
    cpu.pc = 0x0400;
    cpu.a  = 0x00;
    cpu.x  = 0x00;
    cpu.y  = 0x00;
    vic_write(0x20, 0x00);
    vic_write(0x21, 0x00);
    playSID.setreg(0x00, 0x00);
    playSID.setreg(0x18, 0x00);
    cart_io1_write(0xDE00, 0);
    TEST_ASSERT_EQ(host_cpu_read_byte(0x8002), 0x10);

    /* Load snapshot and verify bit-exact restoration */
    TEST_ASSERT(savestate_load_file(tmpState, errMsg, sizeof(errMsg)));
    for (int i = 0; i < 256; ++i) {
        TEST_ASSERT_EQ(cpu.RAM[0xC000 + i], (uint8_t)(i ^ 0x5Au));
    }
    TEST_ASSERT_EQ(cpu.vic.COLORRAM[42], 0x07);
    TEST_ASSERT_EQ(cpu.pc, 0xC123);
    TEST_ASSERT_EQ(cpu.a, 0x42);
    TEST_ASSERT_EQ(cpu.x, 0x99);
    TEST_ASSERT_EQ(cpu.y, 0x77);
    TEST_ASSERT_EQ(cpu.sp, 0xF3);
    TEST_ASSERT_EQ(cpu.vic.R[0x20] & 0x0Fu, 0x02);
    TEST_ASSERT_EQ(cpu.vic.R[0x21] & 0x0Fu, 0x05);
    TEST_ASSERT_EQ(cpu.cia1.W[0x04], 0x34);
    TEST_ASSERT_EQ(cpu.cia1.W[0x05], 0x12);
    uint8_t sidRegs[32] = {0};
    playSID.getRegs(sidRegs);
    TEST_ASSERT_EQ(sidRegs[0x00], 0xAB);
    TEST_ASSERT_EQ(sidRegs[0x01], 0xCD);
    TEST_ASSERT_EQ(sidRegs[0x18], 0x0E);
    TEST_ASSERT_EQ(host_cpu_read_byte(0x8002), 0x30); // Bank 2 restored!

    /* Flip 1 bit inside the saved file and verify CRC32 rejects without mutating RAM */
    FILE * tf = fopen(tmpState, "r+b");
    TEST_ASSERT(tf != nullptr);
    TEST_ASSERT(fseek(tf, 4096, SEEK_SET) == 0);
    int b = fgetc(tf);
    TEST_ASSERT(b != EOF);
    TEST_ASSERT(fseek(tf, 4096, SEEK_SET) == 0);
    fputc(b ^ 0x01, tf);
    fclose(tf);

    cpu.RAM[0xC005] = 0xAA;
    errMsg[0] = '\0';
    TEST_ASSERT(!savestate_load_file(tmpState, errMsg, sizeof(errMsg)));
    TEST_ASSERT(errMsg[0] != '\0');
    TEST_ASSERT_EQ(cpu.RAM[0xC005], 0xAA); // Untouched on CRC failure!

    cart_unload();
    unlink(tmpState);
    return true;
}

static bool host_disk_write_cb(void * ctx, uint8_t track, uint8_t sector, const uint8_t in256[256])
{
    const HostDiskReadCtx * c = static_cast<const HostDiskReadCtx *>(ctx);
    const long ofs = c64_disk_track_sector_offset(c->isD81, track, sector);
    if (ofs < 0) {
        return false;
    }
    FILE * f = fopen(c->path, "r+b");
    if (!f) {
        return false;
    }
    const bool ok = (fseek(f, ofs, SEEK_SET) == 0 && fwrite(in256, 1, 256, f) == 256 && fflush(f) == 0);
    fclose(f);
    return ok;
}

static uint32_t host_count_free_blocks(const char * diskPath, bool isD81)
{
    if (!isD81) {
        uint8_t bam[256] = {};
        if (!c64_disk_read_sector_file(diskPath, false, 18, 0, bam)) {
            return 0;
        }
        uint32_t total = 0;
        for (int t = 1; t <= 35; ++t) {
            if (t != 18) {
                total += bam[4 * t];
            }
        }
        return total;
    }
    uint8_t bam1[256] = {}, bam2[256] = {};
    if (!c64_disk_read_sector_file(diskPath, true, 40, 1, bam1) ||
        !c64_disk_read_sector_file(diskPath, true, 40, 2, bam2)) {
        return 0;
    }
    uint32_t total = 0;
    for (int i = 0; i < 39; ++i) {
        total += bam1[0x10 + i * 6];
    }
    for (int i = 0; i < 40; ++i) {
        total += bam2[0x10 + i * 6];
    }
    return total;
}

static bool host_find_dir_entry(const char * diskPath, bool isD81, const char * name,
                                uint8_t * outT, uint8_t * outS, uint8_t * outType, uint16_t * outBlocks)
{
    uint8_t dirT = isD81 ? 40 : 18;
    uint8_t dirS = isD81 ? 3 : 1;
    uint8_t secBuf[256];
    const size_t nameLen = strlen(name);
    for (int guard = 0; dirT != 0 && guard < 64; ++guard) {
        if (!c64_disk_read_sector_file(diskPath, isD81, dirT, dirS, secBuf)) {
            return false;
        }
        for (int slot = 0; slot < 8; ++slot) {
            const uint8_t * ent = &secBuf[slot * 32];
            const uint8_t ftype = ent[2] & 0x07;
            if (ftype == 0 || ent[3] == 0) {
                continue;
            }
            int dLen = 16;
            while (dLen > 0 && (ent[5 + dLen - 1] == 0xA0 || ent[5 + dLen - 1] == 0x00)) {
                --dLen;
            }
            if ((size_t)dLen == nameLen && memcmp(&ent[5], name, nameLen) == 0) {
                if (outT) *outT = ent[3];
                if (outS) *outS = ent[4];
                if (outType) *outType = ftype;
                if (outBlocks) *outBlocks = (uint16_t)(ent[30] | (ent[31] << 8));
                return true;
            }
        }
        dirT = secBuf[0];
        dirS = secBuf[1];
    }
    return false;
}

static int host_kernal_save_to_tmp(const char *    req_name,
                                   uint8_t         req_len,
                                   uint8_t         secondary_addr,
                                   uint16_t        start_addr,
                                   uint32_t        data_len,
                                   const uint8_t * ram64k)
{
    (void)secondary_addr;
    C64SaveSpec spec = {};
    if (!c64_parse_cbm_save_spec(req_name, req_len, 2, &spec)) {
        return -2;
    }
    const uint8_t hdr[2] = { (uint8_t)(start_addr & 0xFFu), (uint8_t)(start_addr >> 8) };
    char outPath[384] = {};
    return c64_save_standalone_file("/tmp", spec.petsciiName, spec.nameLen, ".prg",
                                    hdr, sizeof(hdr), &ram64k[start_addr], data_len,
                                    outPath, sizeof(outPath)) ? 0 : -4;
}

/* =========================================================================
 * Test 13: D64/D81 write-back, overwrite, scratch, & Kernal SAVE ($FFD8)
 * ========================================================================= */
static bool test_disk_writeback_d64_d81_and_kernal_save(void)
{
    /* 1. CBM filename parser & MicroSD path sanitizer */
    C64SaveSpec spec = {};
    TEST_ASSERT(c64_parse_cbm_save_spec("@0:HISCORE,P,W", 14, 1, &spec));
    TEST_ASSERT(spec.replace);
    TEST_ASSERT(spec.isWrite);
    TEST_ASSERT(spec.hasExplicitType);
    TEST_ASSERT_EQ(spec.fileType, 2);
    TEST_ASSERT_EQ(spec.nameLen, 7);
    TEST_ASSERT(memcmp(spec.petsciiName, "HISCORE", 7) == 0);

    TEST_ASSERT(c64_parse_cbm_save_spec("DATA,S,R", 8, 2, &spec));
    TEST_ASSERT(!spec.replace);
    TEST_ASSERT(!spec.isWrite);
    TEST_ASSERT_EQ(spec.fileType, 1);
    TEST_ASSERT(memcmp(spec.petsciiName, "DATA", 4) == 0);

    TEST_ASSERT(!c64_parse_cbm_save_spec("@0:", 3, 2, &spec));

    char safeName[64] = {};
    TEST_ASSERT(c64_sanitize_sd_filename((const uint8_t *)"../EVIL/GAME?", 13, ".prg", safeName, sizeof(safeName)));
    TEST_ASSERT(strchr(safeName, '/') == nullptr);
    TEST_ASSERT(c64_has_ext_ci(safeName, ".prg"));

    /* 2. .D64 write-back, exists guard, @ overwrite, & scratch */
    const char * tmpD64 = "/tmp/c64_host_rw.d64";
    uint8_t * d64Buf = static_cast<uint8_t *>(malloc(174848u));
    TEST_ASSERT(d64Buf != nullptr);
    TEST_ASSERT(c64_disk_format_empty(d64Buf, 174848u, false, "TEST64", "64"));
    FILE * f = fopen(tmpD64, "wb");
    TEST_ASSERT(f != nullptr);
    TEST_ASSERT_EQ(fwrite(d64Buf, 1, 174848u, f), 174848u);
    fclose(f);
    free(d64Buf);

    const uint32_t d64OrigFree = host_count_free_blocks(tmpD64, false);
    TEST_ASSERT_EQ(d64OrigFree, 664u);

    uint8_t payload600[600];
    for (int i = 0; i < 600; ++i) {
        payload600[i] = (uint8_t)((i * 7 + 3) & 0xFF);
    }
    const uint8_t hdr0801[2] = {0x01, 0x08};
    HostDiskReadCtx d64Ctx = { tmpD64, false };
    uint16_t blocks = 0;
    TEST_ASSERT_EQ(c64_disk_write_file(false, host_disk_read_cb, host_disk_write_cb, &d64Ctx,
                                       (const uint8_t *)"SAVE1", 5, 2, false,
                                       hdr0801, 2, payload600, sizeof(payload600), &blocks),
                   C64_DISK_OK);
    TEST_ASSERT_EQ(blocks, 3u); // 602 bytes -> ceil(602/254) = 3 sectors
    TEST_ASSERT_EQ(host_count_free_blocks(tmpD64, false), d64OrigFree - 3u);

    uint8_t fT = 0, fS = 0, fType = 0;
    uint16_t fBlocks = 0;
    TEST_ASSERT(host_find_dir_entry(tmpD64, false, "SAVE1", &fT, &fS, &fType, &fBlocks));
    TEST_ASSERT_EQ(fType, 2u);
    TEST_ASSERT_EQ(fBlocks, 3u);

    uint8_t readBack[1024];
    uint16_t readAddr = 0;
    uint32_t readLen  = 0;
    TEST_ASSERT(c64_disk_extract_chain_cb(host_disk_read_cb, &d64Ctx, fT, fS, &readAddr, readBack, sizeof(readBack), &readLen));
    TEST_ASSERT_EQ(readAddr, 0x0801);
    TEST_ASSERT_EQ(readLen, 600u);
    TEST_ASSERT(memcmp(readBack, payload600, 600) == 0);

    /* Without '@' overwrite must return C64_DISK_ERR_EXISTS */
    TEST_ASSERT_EQ(c64_disk_write_file(false, host_disk_read_cb, host_disk_write_cb, &d64Ctx,
                                       (const uint8_t *)"SAVE1", 5, 2, false,
                                       hdr0801, 2, payload600, 120, &blocks),
                   C64_DISK_ERR_EXISTS);

    /* With '@' overwrite must free old 3 blocks and allocate new 1 block */
    uint8_t payload120[120];
    for (int i = 0; i < 120; ++i) {
        payload120[i] = (uint8_t)(0xE0 ^ i);
    }
    const uint8_t hdrC000[2] = {0x00, 0xC0};
    TEST_ASSERT_EQ(c64_disk_write_file(false, host_disk_read_cb, host_disk_write_cb, &d64Ctx,
                                       (const uint8_t *)"SAVE1", 5, 2, true,
                                       hdrC000, 2, payload120, sizeof(payload120), &blocks),
                   C64_DISK_OK);
    TEST_ASSERT_EQ(blocks, 1u);
    TEST_ASSERT_EQ(host_count_free_blocks(tmpD64, false), d64OrigFree - 1u);
    TEST_ASSERT(host_find_dir_entry(tmpD64, false, "SAVE1", &fT, &fS, &fType, &fBlocks));
    TEST_ASSERT(c64_disk_extract_chain_cb(host_disk_read_cb, &d64Ctx, fT, fS, &readAddr, readBack, sizeof(readBack), &readLen));
    TEST_ASSERT_EQ(readAddr, 0xC000);
    TEST_ASSERT_EQ(readLen, 120u);
    TEST_ASSERT(memcmp(readBack, payload120, 120) == 0);

    uint8_t scratched = 0;
    TEST_ASSERT_EQ(c64_disk_scratch_file(false, host_disk_read_cb, host_disk_write_cb, &d64Ctx, "0:SAVE*", &scratched),
                   C64_DISK_OK);
    TEST_ASSERT_EQ(scratched, 1u);
    TEST_ASSERT_EQ(host_count_free_blocks(tmpD64, false), d64OrigFree);
    unlink(tmpD64);

    /* 3. .D81 write-back, overwrite, & scratch */
    const char * tmpD81 = "/tmp/c64_host_rw.d81";
    uint8_t * d81Buf = static_cast<uint8_t *>(malloc(819200u));
    TEST_ASSERT(d81Buf != nullptr);
    TEST_ASSERT(c64_disk_format_empty(d81Buf, 819200u, true, "TEST81", "81"));
    f = fopen(tmpD81, "wb");
    TEST_ASSERT(f != nullptr);
    TEST_ASSERT_EQ(fwrite(d81Buf, 1, 819200u, f), 819200u);
    fclose(f);
    free(d81Buf);

    const uint32_t d81OrigFree = host_count_free_blocks(tmpD81, true);
    TEST_ASSERT_EQ(d81OrigFree, 79u * 40u); // 3160 free data blocks

    uint8_t payload800[800];
    for (int i = 0; i < 800; ++i) {
        payload800[i] = (uint8_t)((i * 11) & 0xFF);
    }
    HostDiskReadCtx d81Ctx = { tmpD81, true };
    TEST_ASSERT_EQ(c64_disk_write_file(true, host_disk_read_cb, host_disk_write_cb, &d81Ctx,
                                       (const uint8_t *)"BIG81", 5, 2, false,
                                       hdr0801, 2, payload800, sizeof(payload800), &blocks),
                   C64_DISK_OK);
    TEST_ASSERT_EQ(blocks, 4u); // 802 bytes -> ceil(802/254) = 4 sectors
    TEST_ASSERT_EQ(host_count_free_blocks(tmpD81, true), d81OrigFree - 4u);
    TEST_ASSERT(host_find_dir_entry(tmpD81, true, "BIG81", &fT, &fS, &fType, &fBlocks));
    TEST_ASSERT(c64_disk_extract_chain_cb(host_disk_read_cb, &d81Ctx, fT, fS, &readAddr, readBack, sizeof(readBack), &readLen));
    TEST_ASSERT_EQ(readAddr, 0x0801);
    TEST_ASSERT_EQ(readLen, 800u);
    TEST_ASSERT(memcmp(readBack, payload800, 800) == 0);

    TEST_ASSERT_EQ(c64_disk_scratch_file(true, host_disk_read_cb, host_disk_write_cb, &d81Ctx, "BIG81", &scratched),
                   C64_DISK_OK);
    TEST_ASSERT_EQ(scratched, 1u);
    TEST_ASSERT_EQ(host_count_free_blocks(tmpD81, true), d81OrigFree);
    unlink(tmpD81);

    /* 4. Real 6502 Kernal SAVE ($FFD8 -> patchSAVE) + standalone .prg verify */
    host_stubs_reset();
    cart_unload();
    c64_Init();
    g_hostKernalSaveFn = host_kernal_save_to_tmp;

    const char * progName = "MYPROG";
    memcpy(&cpu.RAM[0x0350], progName, 6);
    cpu.RAM[0xB7] = 6;
    cpu.RAM[0xBB] = 0x50;
    cpu.RAM[0xBC] = 0x03;
    cpu.RAM[0xBA] = 8;
    cpu.RAM[0xB9] = 1;
    cpu.RAM[0xFB] = 0x00;
    cpu.RAM[0xFC] = 0xC0;
    for (int i = 0; i < 32; ++i) {
        cpu.RAM[0xC000 + i] = (uint8_t)(0xA0 + i);
    }

    /* $0360: LDA #$FB; LDX #$20; LDY #$C0; JSR $FFD8; NOP; $0369: JMP $0369 */
    const uint8_t routine[] = {
        0xA9, 0xFB,       // LDA #$FB
        0xA2, 0x20,       // LDX #$20
        0xA0, 0xC0,       // LDY #$C0
        0x20, 0xD8, 0xFF, // JSR $FFD8
        0xEA,             // NOP
        0x4C, 0x6A, 0x03  // JMP $036A
    };
    memcpy(&cpu.RAM[0x0360], routine, sizeof(routine));
    cpu.sp = 0xFF;
    cpu.cpustatus = 0x25; // Carry intentionally set prior to JSR $FFD8
    cpu.pc = 0x0360;
    cpu.cyclesPending = 0;
    cpu_clock(40);

    TEST_ASSERT_EQ(cpu.cpustatus & 0x01, 0); // Carry cleared = OK
    TEST_ASSERT_EQ(cpu.RAM[0x90], 0x00);
    TEST_ASSERT_EQ(cpu.RAM[0xC1], 0x00);
    TEST_ASSERT_EQ(cpu.RAM[0xC2], 0xC0);
    TEST_ASSERT_EQ(cpu.RAM[0xAE], 0x20);
    TEST_ASSERT_EQ(cpu.RAM[0xAF], 0xC0);

    const char * tmpPrg = "/tmp/MYPROG.prg";
    FILE * pf = fopen(tmpPrg, "rb");
    TEST_ASSERT(pf != nullptr);
    uint8_t prgDisk[64] = {};
    TEST_ASSERT_EQ(fread(prgDisk, 1, sizeof(prgDisk), pf), 34u);
    fclose(pf);
    unlink(tmpPrg);

    TEST_ASSERT_EQ(prgDisk[0], 0x00);
    TEST_ASSERT_EQ(prgDisk[1], 0xC0);
    TEST_ASSERT_EQ(prgDisk[2], 0xA0);
    TEST_ASSERT_EQ(prgDisk[33], 0xBF);

    return true;
}

/* =========================================================================
 * Test 14: Commodore 1351 mouse, Paddle, & Joystick mouse emulation
 * ========================================================================= */
static bool test_mouse_1351_paddle_and_joystick_emu(void)
{
    host_stubs_reset();
    cart_unload();
    c64_Init();

    /* Select Port 1 pots on CIA1 PA6 ($DC00 bit 6 = 1) */
    host_cpu_write_byte(0xDC02, 0xFF);
    host_cpu_write_byte(0xDC03, 0x00);
    host_cpu_write_byte(0xDC00, 0x40);

    /* OFF mode reads 0xFF on SID POTX/POTY */
    mouse_emu_set_mode(C64_MOUSE_OFF);
    TEST_ASSERT_EQ(host_cpu_read_byte(0xD419), 0xFF);
    TEST_ASSERT_EQ(host_cpu_read_byte(0xD41A), 0xFF);

    /* Commodore 1351 mode: 7-bit modulo-128 offset by 64 ([64, 191]) + Left=Fire, Right=Up */
    mouse_emu_set_mode(C64_MOUSE_1351);
    TEST_ASSERT_EQ(host_cpu_read_byte(0xD419), 64);
    TEST_ASSERT_EQ(host_cpu_read_byte(0xD41A), 64);

    mouse_emu_update(10, 20, true, false);
    TEST_ASSERT_EQ(host_cpu_read_byte(0xD419), 74);
    TEST_ASSERT_EQ(host_cpu_read_byte(0xD41A), 84);
    uint8_t pb = host_cpu_read_byte(0xDC01);
    TEST_ASSERT_EQ(pb & 0x10, 0);    // Left button -> Port 1 Fire LOW
    TEST_ASSERT_EQ(pb & 0x01, 0x01); // Right button not pressed -> Up HIGH

    mouse_emu_update(120, -25, false, true);
    const uint8_t px = host_cpu_read_byte(0xD419);
    const uint8_t py = host_cpu_read_byte(0xD41A);
    TEST_ASSERT_EQ(px, 66);  // 64 + ((10 + 120) & 0x7F)
    TEST_ASSERT_EQ(py, 187); // 64 + ((20 - 25) & 0x7F)
    TEST_ASSERT(px >= 64 && px <= 191);
    TEST_ASSERT(py >= 64 && py <= 191);
    pb = host_cpu_read_byte(0xDC01);
    TEST_ASSERT_EQ(pb & 0x10, 0x10); // Fire HIGH
    TEST_ASSERT_EQ(pb & 0x01, 0);    // Right button -> Up LOW

    /* Switching CD4066 mux away from Port 1 ($DC00 PA6 = 0) reads 0xFF */
    host_cpu_write_byte(0xDC00, 0x80);
    TEST_ASSERT_EQ(host_cpu_read_byte(0xD419), 0xFF);
    TEST_ASSERT_EQ(host_cpu_read_byte(0xD41A), 0xFF);

    /* Paddle mode clamping + Paddle 1/2 fire bits (Port 1 Left/Right = bits 2/3) */
    host_cpu_write_byte(0xDC00, 0x40);
    mouse_emu_set_mode(C64_MOUSE_PADDLE);
    mouse_emu_update(300, 300, true, true);
    TEST_ASSERT_EQ(host_cpu_read_byte(0xD419), 0);
    TEST_ASSERT_EQ(host_cpu_read_byte(0xD41A), 255);
    pb = host_cpu_read_byte(0xDC01);
    TEST_ASSERT_EQ(pb & 0x0C, 0); // Bits 2 & 3 pulled LOW

    /* Joystick Port 2 emulation + tick pulse decay */
    host_cpu_write_byte(0xDC02, 0x00); // Input mode on CIA1 Port A to read Port 2 joystick
    mouse_emu_set_mode(C64_MOUSE_JOY2);
    mouse_emu_update(5, 5, true, false);
    const uint8_t paActive = host_cpu_read_byte(0xDC00);
    TEST_ASSERT_EQ(paActive & 0x19, 0); // Up(0x01) + Right(0x08) + Fire(0x10) pulled LOW

    mouse_emu_update(0, 0, false, false);
    for (int i = 0; i < 6; ++i) {
        mouse_emu_tick();
    }
    TEST_ASSERT_EQ(host_cpu_read_byte(0xDC00), 0xFF);

    mouse_emu_set_mode(C64_MOUSE_OFF);
    return true;
}

/* =========================================================================
 * Test 15: Video palettes, 6581/8580 SID model, volume/mute, & Warp mode
 * ========================================================================= */
static bool test_palettes_sid_model_volume_and_warp(void)
{
    /* 1. Palette table validation (RGB222 & RGB888) */
    for (uint8_t p = 0; p < C64_PAL_COUNT; ++p) {
        const char * pname = c64_palette_name(p);
        TEST_ASSERT(pname != nullptr && pname[0] != '\0');
        for (uint8_t c = 0; c < 16; ++c) {
            uint8_t r2 = 9, g2 = 9, b2 = 9;
            c64_palette_get_rgb222(p, c, &r2, &g2, &b2);
            TEST_ASSERT(r2 <= 3 && g2 <= 3 && b2 <= 3);
        }
        uint8_t r0 = 1, g0 = 1, b0 = 1;
        uint8_t r1 = 0, g1 = 0, b1 = 0;
        c64_palette_get_rgb222(p, 0, &r0, &g0, &b0);
        c64_palette_get_rgb222(p, 1, &r1, &g1, &b1);
        TEST_ASSERT(r0 == 0 && g0 == 0 && b0 == 0);
        TEST_ASSERT((r1 + g1 + b1) > 0);
    }

    uint8_t gr = 0, gg = 0, gb = 0;
    c64_palette_get_rgb888(C64_PAL_GREEN, 12, &gr, &gg, &gb);
    TEST_ASSERT(gg > gr && gg > gb);
    uint8_t ar = 0, ag = 0, ab = 0;
    c64_palette_get_rgb888(C64_PAL_AMBER, 12, &ar, &ag, &ab);
    TEST_ASSERT(ar >= ag && ab == 0);

    /* 2. Master volume & mute scaling */
    TEST_ASSERT_EQ(c64_scale_audio_sample(20000, 100, false), 20000);
    TEST_ASSERT_EQ(c64_scale_audio_sample(20000, 50, false), 10000);
    TEST_ASSERT_EQ(c64_scale_audio_sample(-20000, 50, false), -10000);
    TEST_ASSERT_EQ(c64_scale_audio_sample(20000, 0, false), 0);
    TEST_ASSERT_EQ(c64_scale_audio_sample(20000, 100, true), 0);

    /* 3. reSID MOS6581 vs MOS8580 switching (combined waveform + filter cutoff) */
    host_stubs_reset();
    c64_Init();

    auto render_voice1 = [](bool use8580, int16_t * outBuf, int nSamples) {
        playSID.setChipModel(use8580);
        playSID.reset();
        playSID.setreg(0x00, 0x00); // Freq lo
        playSID.setreg(0x01, 0x20); // Freq hi
        playSID.setreg(0x02, 0x00); // PW lo
        playSID.setreg(0x03, 0x08); // PW hi = 50%
        playSID.setreg(0x05, 0x00); // Attack=0, Decay=0
        playSID.setreg(0x06, 0xF0); // Sustain=15
        playSID.setreg(0x15, 0x00); // FC lo
        playSID.setreg(0x16, 0x40); // FC hi
        playSID.setreg(0x17, 0xF1); // Resonance=15, filter voice 1
        playSID.setreg(0x18, 0x1F); // LP filter + vol=15
        playSID.setreg(0x04, 0x61); // Gate + Pulse + Sawtooth combined waveform
        SND_Process(outBuf, nSamples);
    };

    int16_t buf6581[443] = {};
    int16_t buf8580[443] = {};
    render_voice1(false, buf6581, 443);
    TEST_ASSERT(!playSID.isChipModel8580());
    render_voice1(true, buf8580, 443);
    TEST_ASSERT(playSID.isChipModel8580());

    int64_t energy6581 = 0, energy8580 = 0, diffSum = 0;
    for (int i = 0; i < 443; ++i) {
        energy6581 += (buf6581[i] >= 0) ? buf6581[i] : -buf6581[i];
        energy8580 += (buf8580[i] >= 0) ? buf8580[i] : -buf8580[i];
        int32_t d = (int32_t)buf6581[i] - (int32_t)buf8580[i];
        diffSum += (d >= 0) ? d : -d;
    }
    TEST_ASSERT(energy6581 > 10000);
    TEST_ASSERT(energy8580 > 10000);
    TEST_ASSERT(diffSum > 10000); // 6581 & 8580 must synthesize distinctly different waveforms/filters

    playSID.setChipModel(false);

    /* 4. Warp mode toggle flag */
    TEST_ASSERT(!c64_bridge_is_warp_mode());
    c64_bridge_set_warp_mode(true);
    TEST_ASSERT(c64_bridge_is_warp_mode());
    c64_bridge_set_warp_mode(false);
    TEST_ASSERT(!c64_bridge_is_warp_mode());

    return true;
}

/* =========================================================================
 * Test 16: Pixel-perfect 4-bit indexed BMP screenshot writer
 * ========================================================================= */
static bool test_screenshot_bmp4_pixel_perfect(void)
{
    uint8_t * fb = static_cast<uint8_t *>(calloc(1, 32000u));
    TEST_ASSERT(fb != nullptr);
    for (int y = 0; y < 200; ++y) {
        for (int j = 0; j < 160; ++j) {
            const uint8_t pxL = (uint8_t)((y + j) & 0x0Fu);
            const uint8_t pxR = (uint8_t)((y + j + 1) & 0x0Fu);
            fb[y * 160 + j] = (uint8_t)(pxL | (pxR << 4));
        }
    }
    /* Known markers on top row y=0 (Red=2 left, Yellow=7 right -> 0x72)
     * and bottom row y=199 (LightBlue=14 left, Blue=6 right -> 0x6E) */
    fb[0]           = 0x72;
    fb[199 * 160]   = 0x6E;

    /* Clean any leftover test BMP files first */
    unlink("/tmp/Turrican_II_0001.bmp");
    unlink("/tmp/Turrican_II_0002.bmp");

    char path1[256] = {};
    TEST_ASSERT(screenshot_build_next_path("/tmp", "Turrican II.d81", path1, sizeof(path1)));
    TEST_ASSERT(strcmp(path1, "/tmp/Turrican_II_0001.bmp") == 0);

    TEST_ASSERT(screenshot_save_bmp4(path1, fb, 320, 200, C64_PAL_COLODORE));
    free(fb);

    FILE * f = fopen(path1, "rb");
    TEST_ASSERT(f != nullptr);
    TEST_ASSERT(fseek(f, 0, SEEK_END) == 0);
    const long fsz = ftell(f);
    TEST_ASSERT_EQ(fsz, 32118L);
    TEST_ASSERT(fseek(f, 0, SEEK_SET) == 0);
    uint8_t * bmp = static_cast<uint8_t *>(malloc((size_t)fsz));
    TEST_ASSERT(bmp != nullptr);
    TEST_ASSERT_EQ(fread(bmp, 1, (size_t)fsz, f), (size_t)fsz);
    fclose(f);

    /* Verify BITMAPFILEHEADER & BITMAPINFOHEADER */
    TEST_ASSERT_EQ(bmp[0], 'B');
    TEST_ASSERT_EQ(bmp[1], 'M');
    const uint32_t bfSize    = (uint32_t)bmp[2] | ((uint32_t)bmp[3] << 8) | ((uint32_t)bmp[4] << 16) | ((uint32_t)bmp[5] << 24);
    const uint32_t bfOffBits = (uint32_t)bmp[10] | ((uint32_t)bmp[11] << 8) | ((uint32_t)bmp[12] << 16) | ((uint32_t)bmp[13] << 24);
    const uint32_t biWidth   = (uint32_t)bmp[18] | ((uint32_t)bmp[19] << 8) | ((uint32_t)bmp[20] << 16) | ((uint32_t)bmp[21] << 24);
    const uint32_t biHeight  = (uint32_t)bmp[22] | ((uint32_t)bmp[23] << 8) | ((uint32_t)bmp[24] << 16) | ((uint32_t)bmp[25] << 24);
    const uint16_t biBpp     = (uint16_t)(bmp[28] | (bmp[29] << 8));
    const uint32_t biComp    = (uint32_t)bmp[30] | ((uint32_t)bmp[31] << 8) | ((uint32_t)bmp[32] << 16) | ((uint32_t)bmp[33] << 24);
    const uint32_t biSizeImg = (uint32_t)bmp[34] | ((uint32_t)bmp[35] << 8) | ((uint32_t)bmp[36] << 16) | ((uint32_t)bmp[37] << 24);
    const uint32_t biClrUsed = (uint32_t)bmp[46] | ((uint32_t)bmp[47] << 8) | ((uint32_t)bmp[48] << 16) | ((uint32_t)bmp[49] << 24);
    TEST_ASSERT_EQ(bfSize, 32118u);
    TEST_ASSERT_EQ(bfOffBits, 118u);
    TEST_ASSERT_EQ(biWidth, 320u);
    TEST_ASSERT_EQ(biHeight, 200u);
    TEST_ASSERT_EQ(biBpp, 4u);
    TEST_ASSERT_EQ(biComp, 0u);
    TEST_ASSERT_EQ(biSizeImg, 32000u);
    TEST_ASSERT_EQ(biClrUsed, 16u);

    /* Palette entry 2 (Colodore Red {129, 51, 56}) stored in BGRA = {56, 51, 129, 0} */
    const size_t pal2Off = 54u + 2u * 4u;
    TEST_ASSERT_EQ(bmp[pal2Off + 0], kC64PalettesRGB888[C64_PAL_COLODORE][2][2]); // B
    TEST_ASSERT_EQ(bmp[pal2Off + 1], kC64PalettesRGB888[C64_PAL_COLODORE][2][1]); // G
    TEST_ASSERT_EQ(bmp[pal2Off + 2], kC64PalettesRGB888[C64_PAL_COLODORE][2][0]); // R
    TEST_ASSERT_EQ(bmp[pal2Off + 3], 0);

    /* Bottom-up pixel layout + high-nibble-left BMP order */
    TEST_ASSERT_EQ(bmp[118], 0xE6);               // y=199, left=14, right=6
    TEST_ASSERT_EQ(bmp[118 + 199 * 160], 0x27);   // y=0,   left=2,  right=7
    free(bmp);

    /* Second build_next_path increments to _0002.bmp while _0001.bmp exists */
    char path2[256] = {};
    TEST_ASSERT(screenshot_build_next_path("/tmp", "Turrican II.d81", path2, sizeof(path2)));
    TEST_ASSERT(strcmp(path2, "/tmp/Turrican_II_0002.bmp") == 0);

    unlink(path1);
    return true;
}

/* =========================================================================
 * Test 17: 4-bit BMP screenshot loader round-trip & negative validation
 * ========================================================================= */
static bool test_screenshot_bmp4_load_roundtrip(void)
{
    uint8_t * srcFb = static_cast<uint8_t *>(calloc(1, 32000u));
    uint8_t * dstFb = static_cast<uint8_t *>(calloc(1, 32000u));
    TEST_ASSERT(srcFb != nullptr && dstFb != nullptr);

    for (int y = 0; y < 200; ++y) {
        for (int j = 0; j < 160; ++j) {
            const uint8_t pxL = static_cast<uint8_t>((y * 3 + j) & 0x0Fu);
            const uint8_t pxR = static_cast<uint8_t>((y * 5 + j + 7) & 0x0Fu);
            srcFb[y * 160 + j] = static_cast<uint8_t>(pxL | (pxR << 4));
        }
    }

    const uint8_t pals[2] = { C64_PAL_COLODORE, C64_PAL_AMBER };
    const char * pathA = "/tmp/test_roundtrip_col.bmp";
    const char * pathB = "/tmp/test_roundtrip_amb.bmp";
    const char * paths[2] = { pathA, pathB };

    for (int k = 0; k < 2; ++k) {
        unlink(paths[k]);
        TEST_ASSERT(screenshot_save_bmp4(paths[k], srcFb, 320, 200, pals[k]));
        memset(dstFb, 0xFF, 32000u);
        uint8_t loadedPal[16][3] = {};
        TEST_ASSERT(screenshot_load_bmp4(paths[k], dstFb, 320, 200, loadedPal));
        TEST_ASSERT(memcmp(srcFb, dstFb, 32000u) == 0);
        for (uint8_t c = 0; c < 16u; ++c) {
            uint8_t r8 = 0, g8 = 0, b8 = 0;
            c64_palette_get_rgb888(pals[k], c, &r8, &g8, &b8);
            TEST_ASSERT_EQ(loadedPal[c][0], r8);
            TEST_ASSERT_EQ(loadedPal[c][1], g8);
            TEST_ASSERT_EQ(loadedPal[c][2], b8);
        }
    }

    /* Negative cases */
    TEST_ASSERT(!screenshot_load_bmp4("/tmp/nonexistent_bmp4_test.bmp", dstFb, 320, 200, nullptr));
    TEST_ASSERT(!screenshot_load_bmp4(pathA, dstFb, 320, 240, nullptr)); // wrong height

    const char * badMagicPath = "/tmp/test_bad_magic.bmp";
    FILE * bf = fopen(badMagicPath, "wb");
    TEST_ASSERT(bf != nullptr);
    uint8_t junk[128] = {};
    fwrite(junk, 1, sizeof(junk), bf);
    fclose(bf);
    TEST_ASSERT(!screenshot_load_bmp4(badMagicPath, dstFb, 320, 200, nullptr));

    const char * truncPath = "/tmp/test_trunc.bmp";
    FILE * rf = fopen(pathA, "rb");
    TEST_ASSERT(rf != nullptr);
    uint8_t partial[1024] = {};
    TEST_ASSERT(fread(partial, 1, sizeof(partial), rf) == sizeof(partial));
    fclose(rf);
    FILE * tf = fopen(truncPath, "wb");
    TEST_ASSERT(tf != nullptr);
    fwrite(partial, 1, sizeof(partial), tf);
    fclose(tf);
    TEST_ASSERT(!screenshot_load_bmp4(truncPath, dstFb, 320, 200, nullptr));

    unlink(pathA);
    unlink(pathB);
    unlink(badMagicPath);
    unlink(truncPath);

    /* Rasterize 40x25 OSD text grid -> BMP4 save -> load round-trip */
    uint8_t * osdChars  = static_cast<uint8_t *>(calloc(1, 40u * 25u));
    uint8_t * osdColors = static_cast<uint8_t *>(calloc(1, 40u * 25u));
    uint8_t * osdFont   = static_cast<uint8_t *>(calloc(1, 256u * 8u));
    TEST_ASSERT(osdChars != nullptr && osdColors != nullptr && osdFont != nullptr);

    memset(osdChars, ' ', 40u * 25u);
    memset(osdColors, 0x6E, 40u * 25u); // bg=6 (blue), fg=14 (lt blue)
    osdChars[0]  = 'A';
    osdColors[0] = 0x0F; // bg=0, fg=15
    osdFont[('A' << 3) + 0] = 0xAA; // 10101010 -> fg,bg alternating
    osdFont[('A' << 3) + 1] = 0xF0; // 11110000 -> left 4 fg, right 4 bg

    memset(srcFb, 0, 32000u);
    memset(dstFb, 0xFF, 32000u);
    TEST_ASSERT(screenshot_rasterize_osd_text(osdChars, osdColors, osdFont, 40, 25, srcFb));
    /* Row 0, cell 0, x=0..7: 0xAA -> each nibble pair is fg(0xF) left, bg(0x0) right => 0x0F */
    TEST_ASSERT_EQ(srcFb[0], 0x0F);
    TEST_ASSERT_EQ(srcFb[1], 0x0F);
    TEST_ASSERT_EQ(srcFb[2], 0x0F);
    TEST_ASSERT_EQ(srcFb[3], 0x0F);
    /* Row 1, cell 0, x=0..7: 0xF0 -> left 4 pixels fg(0xF), right 4 pixels bg(0x0) */
    TEST_ASSERT_EQ(srcFb[160], 0xFF);
    TEST_ASSERT_EQ(srcFb[161], 0xFF);
    TEST_ASSERT_EQ(srcFb[162], 0x00);
    TEST_ASSERT_EQ(srcFb[163], 0x00);

    const char * osdPath = "/tmp/test_osd_snap.bmp";
    unlink(osdPath);
    TEST_ASSERT(screenshot_save_bmp4(osdPath, srcFb, 320, 200, C64_PAL_COLODORE));
    TEST_ASSERT(screenshot_load_bmp4(osdPath, dstFb, 320, 200, nullptr));
    TEST_ASSERT(memcmp(srcFb, dstFb, 32000u) == 0);
    unlink(osdPath);
    free(osdChars);
    free(osdColors);
    free(osdFont);

    free(srcFb);
    free(dstFb);
    return true;
}

/* =========================================================================
 * Test 18: BLE Gamepad (Xbox One 5.x & generic) + OSD navigation mapping
 * ========================================================================= */
static bool test_ble_gamepad_xbox_and_osd_nav(void)
{
    /* Hat switch LUT: Xbox (logicalMin=1) and standard HID (logicalMin=0) */
    TEST_ASSERT_EQ(gamepad_emu_hat_to_dpad(0, 1), 0u);     // released
    TEST_ASSERT_EQ(gamepad_emu_hat_to_dpad(1, 1), 0x01u);  // Up
    TEST_ASSERT_EQ(gamepad_emu_hat_to_dpad(2, 1), 0x09u);  // Up|Right
    TEST_ASSERT_EQ(gamepad_emu_hat_to_dpad(5, 1), 0x02u);  // Down
    TEST_ASSERT_EQ(gamepad_emu_hat_to_dpad(8, 1), 0x05u);  // Up|Left
    TEST_ASSERT_EQ(gamepad_emu_hat_to_dpad(9, 1), 0u);     // out of range
    TEST_ASSERT_EQ(gamepad_emu_hat_to_dpad(0, 0), 0x01u);  // std Up
    TEST_ASSERT_EQ(gamepad_emu_hat_to_dpad(4, 0), 0x02u);  // std Down
    TEST_ASSERT_EQ(gamepad_emu_hat_to_dpad(8, 0), 0u);     // std released

    gamepad_emu_reset();
    C64GamepadRaw raw = {};
    C64GamepadEvents ev = {};

    /* Xbox 5.x (buttonMax=15): A(0), B(1), X(3), Y(4), View(10/acBack), Menu(11) */
    raw.connected = true;
    raw.buttonMax = 15;
    raw.buttons   = (1u << 0); // A -> Fire
    gamepad_emu_update(&raw, 1000, false, &ev);
    TEST_ASSERT_EQ(ev.joy2Mask, (uint16_t)MASK_JOY2_BTN);
    TEST_ASSERT(!ev.spacePressed);

    raw.buttons = (1u << 1); // B -> Fire
    gamepad_emu_update(&raw, 2000, false, &ev);
    TEST_ASSERT_EQ(ev.joy2Mask, (uint16_t)MASK_JOY2_BTN);

    raw.buttons = (1u << 3) | (1u << 4); // X -> Space, Y -> Up
    gamepad_emu_update(&raw, 3000, false, &ev);
    TEST_ASSERT(ev.spacePressed);
    TEST_ASSERT_EQ(ev.joy2Mask, (uint16_t)MASK_JOY2_UP);

    /* View (acBack) & Menu edge-triggered */
    raw.buttons = (1u << 11);
    raw.acBack  = true;
    gamepad_emu_update(&raw, 4000, false, &ev);
    TEST_ASSERT(ev.toggleOsd);
    TEST_ASSERT(ev.swapJoystick);
    gamepad_emu_update(&raw, 5000, false, &ev);
    TEST_ASSERT(!ev.toggleOsd);
    TEST_ASSERT(!ev.swapJoystick);

    /* Generic 10-button pad (buttonMax=10): X(2), Y(3), View(6), Menu(7) */
    gamepad_emu_reset();
    memset(&raw, 0, sizeof(raw));
    raw.connected = true;
    raw.buttonMax = 10;
    raw.buttons   = (1u << 2) | (1u << 3) | (1u << 6) | (1u << 7);
    gamepad_emu_update(&raw, 1000, false, &ev);
    TEST_ASSERT(ev.spacePressed);
    TEST_ASSERT_EQ(ev.joy2Mask, (uint16_t)MASK_JOY2_UP);
    TEST_ASSERT(ev.swapJoystick);
    TEST_ASSERT(ev.toggleOsd);

    /* Upstream FabGL2 BLEGamepadState omits buttonMax (0 -> Xbox 5.x default) */
    gamepad_emu_reset();
    memset(&raw, 0, sizeof(raw));
    raw.connected = true;
    raw.buttonMax = 0;
    raw.buttons   = (1u << 3) | (1u << 4) | (1u << 11);
    raw.acBack    = true;
    gamepad_emu_update(&raw, 1000, false, &ev);
    TEST_ASSERT(ev.spacePressed);
    TEST_ASSERT_EQ(ev.joy2Mask, (uint16_t)MASK_JOY2_UP);
    TEST_ASSERT(ev.swapJoystick);
    TEST_ASSERT(ev.toggleOsd);

    /* Analog deadzone: +/-8000 ignored, +/-25000 active */
    memset(&raw, 0, sizeof(raw));
    raw.connected = true;
    raw.buttonMax = 15;
    raw.axisX     = 8000;
    raw.axisY     = -8000;
    gamepad_emu_update(&raw, 10000, false, &ev);
    TEST_ASSERT_EQ(ev.joy2Mask, 0u);

    raw.axisX = -25000;
    raw.axisY = 25000;
    gamepad_emu_update(&raw, 20000, false, &ev);
    TEST_ASSERT_EQ(ev.joy2Mask, (uint16_t)(MASK_JOY2_LEFT | MASK_JOY2_DOWN));

    /* OSD navigation: initial edge + auto-repeat (350ms delay, 120ms interval) */
    gamepad_emu_reset();
    memset(&raw, 0, sizeof(raw));
    raw.connected = true;
    raw.buttonMax = 15;
    raw.dpad      = 0x02; // Down
    gamepad_emu_update(&raw, 0, true, &ev);
    TEST_ASSERT(ev.osdDown);
    gamepad_emu_update(&raw, 100000, true, &ev);
    TEST_ASSERT(!ev.osdDown);
    gamepad_emu_update(&raw, 400000, true, &ev);
    TEST_ASSERT(ev.osdDown);
    gamepad_emu_update(&raw, 530000, true, &ev);
    TEST_ASSERT(ev.osdDown);

    /* OSD action buttons: A->Enter, B->Back, View->Esc, Menu->toggleOsd */
    raw.dpad    = 0;
    raw.buttons = (1u << 0) | (1u << 1) | (1u << 10) | (1u << 11);
    gamepad_emu_update(&raw, 600000, true, &ev);
    TEST_ASSERT(ev.osdEnter);
    TEST_ASSERT(ev.osdBack);
    TEST_ASSERT(ev.osdEsc);
    TEST_ASSERT(ev.toggleOsd);

    return true;
}

static bool test_keyboard_layouts_registry(void)
{
    TEST_ASSERT_EQ(C64_KBD_COUNT, 14);

    /* Every layout ID must have a unique 2-char code and a compact OSD label (<= 19 chars). */
    for (int i = 0; i < C64_KBD_COUNT; ++i) {
        const char * code  = c64_kbd_layout_code((uint8_t)i);
        const char * label = c64_kbd_layout_label((uint8_t)i);
        TEST_ASSERT(code != nullptr && strlen(code) == 2);
        TEST_ASSERT(label != nullptr && strlen(label) > 0 && strlen(label) <= 19);
        for (int j = 0; j < i; ++j) {
            TEST_ASSERT(strcmp(code, c64_kbd_layout_code((uint8_t)j)) != 0);
        }
    }

    /* Out-of-range ID falls back cleanly to Italian default. */
    TEST_ASSERT(strcmp(c64_kbd_layout_code(C64_KBD_COUNT), "IT") == 0);
    TEST_ASSERT(strcmp(c64_kbd_layout_code(255), "IT") == 0);
    TEST_ASSERT(strcmp(c64_kbd_layout_label(255), "IT (Italian)") == 0);

    /* Step helper wraps cleanly both forward and backward across all 14 layouts. */
    TEST_ASSERT_EQ(c64_kbd_layout_step(C64_KBD_IT, -1), (uint8_t)C64_KBD_COLEMAK);
    TEST_ASSERT_EQ(c64_kbd_layout_step(C64_KBD_COLEMAK, +1), (uint8_t)C64_KBD_IT);
    uint8_t cur = C64_KBD_IT;
    for (int i = 0; i < C64_KBD_COUNT; ++i) {
        cur = c64_kbd_layout_step(cur, +1);
    }
    TEST_ASSERT_EQ(cur, (uint8_t)C64_KBD_IT);
    for (int i = 0; i < C64_KBD_COUNT; ++i) {
        cur = c64_kbd_layout_step(cur, -1);
    }
    TEST_ASSERT_EQ(cur, (uint8_t)C64_KBD_IT);

    /* Legacy NVS boolean migration */
    TEST_ASSERT_EQ(c64_kbd_layout_from_legacy(true), (uint8_t)C64_KBD_IT);
    TEST_ASSERT_EQ(c64_kbd_layout_from_legacy(false), (uint8_t)C64_KBD_US);
    return true;
}

/* =========================================================================
 * Test 20: Exact CIA continuous timer period (reload + 1) & VIC scanline cycles
 * ========================================================================= */
static bool test_cia_vic_exact_scanline_cycles(void)
{
    host_stubs_reset();
    cart_unload();
    c64_Init();

    /* 1. CIA1 & CIA2 continuous-mode Timer A & Timer B with latch 62 ($3E) must have period 63 */
    const uint16_t latch = 62;
    cia1_write(0x04, (uint8_t)latch);
    cia1_write(0x05, 0x00);
    cia1_write(0x06, (uint8_t)latch);
    cia1_write(0x07, 0x00);
    cia1_write(0x0E, 0x11); // Force-load + start Timer A continuous
    cia1_write(0x0F, 0x11); // Force-load + start Timer B continuous

    cia2_write(0x04, (uint8_t)latch);
    cia2_write(0x05, 0x00);
    cia2_write(0x06, (uint8_t)latch);
    cia2_write(0x07, 0x00);
    cia2_write(0x0E, 0x11);
    cia2_write(0x0F, 0x11);

    /* Single-cycle stepping: 62 -> 0 after 62 ticks, then reloads to 62 on tick 63 */
    for (int i = 0; i < 62; ++i) {
        cia1_clock(1);
        cia2_clock(1);
    }
    TEST_ASSERT_EQ(cia1_read(0x04), 0x00);
    TEST_ASSERT_EQ(cia1_read(0x06), 0x00);
    TEST_ASSERT_EQ(cia2_read(0x04), 0x00);
    TEST_ASSERT_EQ(cia2_read(0x06), 0x00);

    cia1_clock(1);
    cia2_clock(1);
    TEST_ASSERT_EQ(cia1_read(0x04), latch);
    TEST_ASSERT_EQ(cia1_read(0x06), latch);
    TEST_ASSERT_EQ(cia2_read(0x04), latch);
    TEST_ASSERT_EQ(cia2_read(0x06), latch);

    /* Zero cumulative drift after 1000 * 63 = 63,000 single-cycle ticks */
    for (int i = 0; i < 1000 * 63; ++i) {
        cia1_clock(1);
        cia2_clock(1);
    }
    TEST_ASSERT_EQ(cia1_read(0x04), latch);
    TEST_ASSERT_EQ(cia1_read(0x06), latch);
    TEST_ASSERT_EQ(cia2_read(0x04), latch);
    TEST_ASSERT_EQ(cia2_read(0x06), latch);

    /* Zero cumulative drift with batched stepping (9000 * 7 = 63,000 cycles) */
    for (int i = 0; i < 9000; ++i) {
        cia1_clock(7);
        cia2_clock(7);
    }
    TEST_ASSERT_EQ(cia1_read(0x04), latch);
    TEST_ASSERT_EQ(cia1_read(0x06), latch);
    TEST_ASSERT_EQ(cia2_read(0x04), latch);
    TEST_ASSERT_EQ(cia2_read(0x06), latch);

    /* 2. Full PAL frame (312 vic_do calls) must advance CIA1 Timer B by 312 * 63 = 19,656 cycles */
    host_stubs_reset();
    cart_unload();
    c64_Init();

    /* Run a tight RAM loop ($1000: NOP; JMP $1000) with interrupts masked so ROM doesn't perturb timers */
    cpu.RAM[0x01] = 0x35;
    cpu.plaMode = 0x05;
    cpu.cpustatus |= 0x04; // I flag set
    cpu.RAM[0x1000] = 0xEA; // NOP
    cpu.RAM[0x1001] = 0x4C; // JMP $1000
    cpu.RAM[0x1002] = 0x00;
    cpu.RAM[0x1003] = 0x10;
    cpu.pc = 0x1000;

    auto measure_frame_cycles = [&](void) -> int {
        while (cpu.vic.rasterLine != LINECNT - 1) {
            vic_do();
        }
        cia1_write(0x06, 0xFF);
        cia1_write(0x07, 0xFF);
        cia1_write(0x0F, 0x11); // Force-load $FFFF & run continuous
        const uint16_t tStart = (uint16_t)cia1_read(0x06) | ((uint16_t)cia1_read(0x07) << 8);
        const int pStart = cpu.cyclesPending;
        for (int l = 0; l < LINECNT; ++l) {
            vic_do();
        }
        const uint16_t tEnd = (uint16_t)cia1_read(0x06) | ((uint16_t)cia1_read(0x07) << 8);
        const int pEnd = cpu.cyclesPending;
        return (int)((uint16_t)(tStart - tEnd)) + (pEnd - pStart);
    };

    /* Case A: Default display screen */
    TEST_ASSERT_EQ(measure_frame_cycles(), LINECNT * CYCLESPERRASTERLINE);

    /* Case B: CSEL = 0, XSCROLL = 5, DEN = 1, all 8 sprites enabled across active lines */
    vic_write(0x11, 0x1B); // DEN=1, RSEL=1, YSCROLL=3
    vic_write(0x16, 0x05); // CSEL=0 (38 cols), XSCROLL=5
    for (int s = 0; s < 8; ++s) {
        vic_write((uint32_t)(s * 2), (uint8_t)(40 + s * 24));
        vic_write((uint32_t)(s * 2 + 1), (uint8_t)(60 + s * 5));
    }
    vic_write(0x15, 0xFF);
    TEST_ASSERT_EQ(measure_frame_cycles(), LINECNT * CYCLESPERRASTERLINE);

    /* Case C: DEN = 0 (full border / idle) */
    vic_write(0x15, 0x00);
    vic_write(0x11, 0x0B); // DEN=0
    TEST_ASSERT_EQ(measure_frame_cycles(), LINECNT * CYCLESPERRASTERLINE);

    return true;
}

struct TestCase {
    const char * name;
    bool (*fn)(void);
};

int main(void)
{
    const TestCase tests[] = {
        { "c64_cold_boot_basic_ready",          test_c64_cold_boot_basic_ready },
        { "cpu_6510_and_pla_banking",           test_cpu_6510_and_pla_banking },
        { "cia_timers_and_joystick",            test_cia_timers_and_joystick },
        { "vic_readonly_collision_registers",   test_vic_readonly_collision_registers },
        { "vic_multisprite_topborder_collision", test_vic_multisprite_and_topborder_collision },
        { "cartridge_mappers_crt",              test_cartridge_mappers_crt },
        { "resid_audio_generation",             test_resid_audio_generation },
        { "wifi_fileman_utils_security_json",   test_wifi_fileman_utils_security_and_json },
        { "d64_disk_geometry_and_chain",        test_d64_disk_geometry_and_chain },
        { "d81_disk_geometry_and_chain",        test_d81_disk_geometry_and_chain },
        { "t64_tape_header_and_extract",        test_t64_tape_header_and_extract },
        { "savestate_roundtrip_and_crc",        test_savestate_roundtrip_and_crc },
        { "disk_writeback_d64_d81_and_save",    test_disk_writeback_d64_d81_and_kernal_save },
        { "mouse_1351_paddle_and_joystick_emu", test_mouse_1351_paddle_and_joystick_emu },
        { "palettes_sid_model_volume_and_warp", test_palettes_sid_model_volume_and_warp },
        { "screenshot_bmp4_pixel_perfect",      test_screenshot_bmp4_pixel_perfect },
        { "screenshot_bmp4_load_roundtrip",     test_screenshot_bmp4_load_roundtrip },
        { "ble_gamepad_xbox_and_osd_nav",       test_ble_gamepad_xbox_and_osd_nav },
        { "keyboard_layouts_registry",          test_keyboard_layouts_registry },
        { "cia_vic_exact_scanline_cycles",      test_cia_vic_exact_scanline_cycles },
    };

    const int total = (int)(sizeof(tests) / sizeof(tests[0]));
    int passed = 0;
    printf("=== Level 1 Host Test Suite (%d tests) ===\n", total);
    for (int i = 0; i < total; ++i) {
        if (tests[i].fn()) {
            printf("  [PASS] %s\n", tests[i].name);
            ++passed;
        } else {
            printf("  [FAIL] %s\n", tests[i].name);
        }
    }
    printf("=== Result: %d/%d passed ===\n", passed, total);
    return (passed == total) ? 0 : 1;
}
