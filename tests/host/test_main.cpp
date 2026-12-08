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
#include "vic.h"
#include "roms.h"
#include "pla.h"
#include "cartridge.h"
#include "emuapi.h"
#include "reSID.h"
#include "wifi_fileman_utils.h"
#include "c64_media_utils.h"
#include "savestate.h"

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

    /* Safe SD paths */
    TEST_ASSERT(wifi_is_safe_sdcard_path("/sdcard"));
    TEST_ASSERT(wifi_is_safe_sdcard_path("/sdcard/c64/Lemmings.crt"));
    TEST_ASSERT(!wifi_is_safe_sdcard_path(nullptr));
    TEST_ASSERT(!wifi_is_safe_sdcard_path("/sdcard2"));
    TEST_ASSERT(!wifi_is_safe_sdcard_path("/etc/passwd"));
    TEST_ASSERT(!wifi_is_safe_sdcard_path("/sdcard/.."));
    TEST_ASSERT(!wifi_is_safe_sdcard_path("/sdcard/c64/../secret"));
    TEST_ASSERT(!wifi_is_safe_sdcard_path("/sdcard//c64"));
    TEST_ASSERT(!wifi_is_safe_sdcard_path("/sdcard/."));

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
