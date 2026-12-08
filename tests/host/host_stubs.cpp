#include "host_stubs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "emuapi.h"
#include "c64_fabgl_bridge.h"

uint8_t  g_hostFramebuffer[200][320];
uint32_t g_hostVsyncCount   = 0;
uint16_t g_hostJoyMask      = 0;
uint8_t  g_hostKbdMatrix[8] = {0};
bool     g_hostRestoreNmi   = false;
bool     g_hostColdReset    = false;
uint64_t g_hostAudioSamples = 0;
HostKernalSaveFn g_hostKernalSaveFn = nullptr;
static bool      s_hostWarpMode     = false;

static uint8_t s_hostLineBuf[336];
static int     s_hostFrameSkip = 0;

void host_stubs_reset(void)
{
    memset(g_hostFramebuffer, 0, sizeof(g_hostFramebuffer));
    memset(s_hostLineBuf, 0, sizeof(s_hostLineBuf));
    memset(g_hostKbdMatrix, 0, sizeof(g_hostKbdMatrix));
    g_hostVsyncCount   = 0;
    g_hostJoyMask      = 0;
    g_hostRestoreNmi   = false;
    g_hostColdReset    = false;
    g_hostAudioSamples = 0;
    g_hostKernalSaveFn = nullptr;
    s_hostWarpMode     = false;
    s_hostFrameSkip    = 0;
}

extern "C" {

void c64_bridge_init(void) {}
bool c64_bridge_sd_mounted(void) { return false; }
const char * c64_bridge_roms_dir(void) { return "/tmp"; }

uint8_t * c64_bridge_line_buffer(int line)
{
    (void)line;
    return s_hostLineBuf;
}

void c64_bridge_commit_line(int line)
{
    if (line >= 0 && line < C64_VGA_HEIGHT) {
        memcpy(g_hostFramebuffer[line], s_hostLineBuf, C64_VGA_WIDTH);
    }
}

void c64_bridge_draw_line(int line, const uint8_t * buf, int width)
{
    if (line >= 0 && line < C64_VGA_HEIGHT && buf && width > 0) {
        const int n = (width < C64_VGA_WIDTH) ? width : C64_VGA_WIDTH;
        memcpy(g_hostFramebuffer[line], buf, (size_t)n);
    }
}

void c64_bridge_set_palette(int index, uint8_t r, uint8_t g, uint8_t b)
{
    (void)index;
    (void)r;
    (void)g;
    (void)b;
}

void c64_bridge_clear_screen(uint8_t color_index)
{
    memset(g_hostFramebuffer, color_index, sizeof(g_hostFramebuffer));
}

void c64_bridge_pace_frame(void)
{
    ++g_hostVsyncCount;
}

void c64_bridge_poll_input(void) {}
bool c64_bridge_menu_is_open(void) { return false; }
void c64_bridge_set_menu_open(bool open) { (void)open; }
uint16_t c64_bridge_read_joystick_mask(void) { return g_hostJoyMask; }
const uint8_t * c64_bridge_get_kbd_matrix_pa_to_pb(void) { return g_hostKbdMatrix; }

bool c64_bridge_consume_restore_nmi(void)
{
    const bool pending = g_hostRestoreNmi;
    g_hostRestoreNmi = false;
    return pending;
}

bool c64_bridge_consume_cold_reset(void)
{
    const bool pending = g_hostColdReset;
    g_hostColdReset = false;
    return pending;
}

void c64_bridge_service_state_ops(void) {}

const char * c64_bridge_selected_file(void) { return ""; }

int c64_bridge_kernal_load(const char * req_name,
                           uint8_t      req_len,
                           uint8_t      secondary_addr,
                           uint16_t     req_load_addr,
                           bool         verify_only,
                           uint8_t *    ram64k,
                           uint16_t *   out_load_addr,
                           uint16_t *   out_end_addr)
{
    (void)req_name;
    (void)req_len;
    (void)secondary_addr;
    (void)req_load_addr;
    (void)verify_only;
    (void)ram64k;
    (void)out_load_addr;
    (void)out_end_addr;
    return 0;
}

int c64_bridge_kernal_save(const char *    req_name,
                           uint8_t         req_len,
                           uint8_t         secondary_addr,
                           uint16_t        start_addr,
                           uint32_t        data_len,
                           const uint8_t * ram64k)
{
    if (g_hostKernalSaveFn) {
        return g_hostKernalSaveFn(req_name, req_len, secondary_addr, start_addr, data_len, ram64k);
    }
    (void)req_name;
    (void)req_len;
    (void)secondary_addr;
    (void)start_addr;
    (void)data_len;
    (void)ram64k;
    return -3;
}

void c64_bridge_check_autoload(uint8_t * ram64k) { (void)ram64k; }

void c64_bridge_iec_reset(void) {}
void c64_bridge_iec_listen(uint8_t dev, uint8_t * io_status) { (void)dev; if (io_status) *io_status = 0x80; }
void c64_bridge_iec_talk(uint8_t dev, uint8_t * io_status) { (void)dev; if (io_status) *io_status = 0x80; }
void c64_bridge_iec_second(uint8_t cmd, uint8_t * io_status) { (void)cmd; if (io_status) *io_status = 0; }
void c64_bridge_iec_tksa(uint8_t cmd, uint8_t * io_status) { (void)cmd; if (io_status) *io_status = 0; }
void c64_bridge_iec_ciout(uint8_t byte, uint8_t * io_status) { (void)byte; if (io_status) *io_status = 0; }
void c64_bridge_iec_unlsn(uint8_t * io_status) { if (io_status) *io_status = 0; }
void c64_bridge_iec_untlk(uint8_t * io_status) { if (io_status) *io_status = 0; }
uint8_t c64_bridge_iec_acptr(uint8_t * io_status) { if (io_status) *io_status = 0x42; return 0; }

bool c64_bridge_audio_init(uint32_t sample_rate_hz) { (void)sample_rate_hz; return true; }
void c64_bridge_audio_submit_s16(const int16_t * samples, size_t count) { (void)samples; g_hostAudioSamples += count; }
void c64_bridge_audio_silence(size_t count) { g_hostAudioSamples += count; }
void c64_bridge_audio_stop(void) {}
void c64_bridge_record_sid_us(uint32_t us) { (void)us; }

bool c64_bridge_is_warp_mode(void) { return s_hostWarpMode; }
void c64_bridge_set_warp_mode(bool enabled) { s_hostWarpMode = enabled; }

/* emuapi.h stubs */
void emu_init(void) {}
void emu_printf(const char * text) { if (text) printf("%s\n", text); }
void emu_printi(int val) { printf("%d\n", val); }
void * emu_Malloc(int size) { return malloc((size_t)size); }
void emu_Free(void * pt) { free(pt); }

int emu_FileOpen(const char * filename) { (void)filename; return 0; }
int emu_FileRead(char * buf, int size) { (void)buf; (void)size; return 0; }
unsigned char emu_FileGetc(void) { return 0; }
int emu_FileSeek(int seek) { return seek; }
void emu_FileClose(void) {}
int emu_FileSize(const char * filename) { (void)filename; return 0; }
int emu_LoadFile(const char * filename, char * buf, int size) { (void)filename; (void)buf; (void)size; return 0; }
int emu_LoadFileSeek(const char * filename, char * buf, int size, int seek) { (void)filename; (void)buf; (void)size; (void)seek; return 0; }

void emu_InitJoysticks(void) {}

int emu_SwapJoysticks(int statusOnly)
{
    if (!statusOnly) {
        cpu.swapJoysticks = cpu.swapJoysticks ? 0 : 1;
    }
    return cpu.swapJoysticks ? 1 : 0;
}

unsigned short emu_DebounceLocalKeys(void) { return 0; }
int emu_ReadKeys(void) { return (int)g_hostJoyMask; }
int emu_GetPad(void) { return (cpu.swapJoysticks ? 1 : 0) << 7; }
int emu_ReadAnalogJoyX(int min, int max) { return (min + max) / 2; }
int emu_ReadAnalogJoyY(int min, int max) { return (min + max) / 2; }
int emu_ReadI2CKeyboard(void) { return 0; }
int emu_setKeymap(int index) { (void)index; return 0; }

void toggleMenu(bool on) { (void)on; }
bool menuActive(void) { return false; }
int handleMenu(unsigned short bClick) { (void)bClick; return ACTION_RUNTFT; }
char * menuSelection(void) { static char s[] = ""; return s; }

void emu_sndInit(void) {}
void emu_sndPlaySound(int chan, int volume, int freq) { (void)chan; (void)volume; (void)freq; }
void emu_sndPlayBuzz(int size, int val) { (void)size; (void)val; }

void emu_SetPaletteEntry(unsigned char r, unsigned char g, unsigned char b, int index)
{
    (void)r;
    (void)g;
    (void)b;
    (void)index;
}

void emu_DrawScreen(unsigned char * VBuf, int width, int height, int stride)
{
    if (VBuf && width > 0 && height > 0) {
        const int maxH = (height < C64_VGA_HEIGHT) ? height : C64_VGA_HEIGHT;
        const int maxW = (width < C64_VGA_WIDTH) ? width : C64_VGA_WIDTH;
        for (int y = 0; y < maxH; ++y) {
            memcpy(g_hostFramebuffer[y], VBuf + y * stride, (size_t)maxW);
        }
    }
}

void emu_DrawLine(unsigned char * VBuf, int width, int height, int line)
{
    (void)height;
    c64_bridge_draw_line(line, VBuf, width);
}

void emu_DrawVsync(void)
{
    s_hostFrameSkip = (s_hostFrameSkip + 1) & VID_FRAME_SKIP;
    c64_bridge_pace_frame();
}

int emu_FrameSkip(void) { return s_hostFrameSkip; }
void * emu_LineBuffer(int line) { return c64_bridge_line_buffer(line); }

} // extern "C"
