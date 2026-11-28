#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"

#include "emuapi.h"
#include "c64_fabgl_bridge.h"

#ifdef HAS_SND
#include "AudioPlaySystem.h"
extern AudioPlaySystem audio;
#endif

static FILE *   s_lastFileOpened = nullptr;
static bool     s_joySwapped     = false;
static uint16_t s_lastKeyState   = 0;
static int      s_fskip          = 0;
static char     s_selection[128] = "";

void toggleMenu(bool on)
{
    c64_bridge_set_menu_open(on);
}

bool menuActive(void)
{
    return c64_bridge_menu_is_open();
}

int handleMenu(unsigned short bClick)
{
    (void)bClick;
    return c64_bridge_menu_is_open() ? ACTION_NONE : ACTION_RUNTFT;
}

char * menuSelection(void)
{
    snprintf(s_selection, sizeof(s_selection), "%s", c64_bridge_selected_file());
    return s_selection;
}

void emu_init(void)
{
    c64_bridge_init();
    emu_InitJoysticks();
}

void emu_printf(const char * text)
{
    if (text) {
        printf("%s\n", text);
    }
}

void emu_printi(int val)
{
    printf("%d\n", val);
}

void * emu_Malloc(int size)
{
    void * retval = heap_caps_malloc((size_t)size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!retval) {
        retval = malloc((size_t)size);
    }
    if (!retval) {
        printf("emu_Malloc failed (%d bytes)\n", size);
    }
    return retval;
}

void emu_Free(void * pt)
{
    free(pt);
}

static void build_rom_filepath(char * dst, size_t dstSize, const char * filename)
{
    if (!filename) {
        dst[0] = '\0';
        return;
    }
    if (filename[0] == '/') {
        snprintf(dst, dstSize, "%s", filename);
    } else {
        snprintf(dst, dstSize, "%s/%s", c64_bridge_roms_dir(), filename);
    }
}

int emu_FileOpen(const char * filename)
{
    if (s_lastFileOpened) {
        fclose(s_lastFileOpened);
        s_lastFileOpened = nullptr;
    }
    char filepath[256];
    build_rom_filepath(filepath, sizeof(filepath), filename);
    s_lastFileOpened = fopen(filepath, "rb");
    return (s_lastFileOpened != nullptr) ? 1 : 0;
}

int emu_FileRead(char * buf, int size)
{
    if (!s_lastFileOpened || !buf || size <= 0) {
        return 0;
    }
    return (int)fread(buf, 1, (size_t)size, s_lastFileOpened);
}

unsigned char emu_FileGetc(void)
{
    unsigned char c = 0;
    if (s_lastFileOpened) {
        (void)fread(&c, 1, 1, s_lastFileOpened);
    }
    return c;
}

void emu_FileClose(void)
{
    if (s_lastFileOpened) {
        fclose(s_lastFileOpened);
        s_lastFileOpened = nullptr;
    }
}

int emu_FileSize(const char * filename)
{
    char filepath[256];
    build_rom_filepath(filepath, sizeof(filepath), filename);
    FILE * file = fopen(filepath, "rb");
    if (!file) {
        return 0;
    }
    fseek(file, 0L, SEEK_END);
    long sz = ftell(file);
    fclose(file);
    return (sz > 0) ? (int)sz : 0;
}

int emu_FileSeek(int seek)
{
    if (s_lastFileOpened) {
        fseek(s_lastFileOpened, (long)seek, SEEK_SET);
    }
    return seek;
}

int emu_LoadFile(const char * filename, char * buf, int size)
{
    int filesize = emu_FileSize(filename);
    if (filesize <= 0 || size < filesize || !buf) {
        return 0;
    }
    char filepath[256];
    build_rom_filepath(filepath, sizeof(filepath), filename);
    FILE * file = fopen(filepath, "rb");
    if (!file) {
        return 0;
    }
    int readBytes = (int)fread(buf, 1, (size_t)filesize, file);
    fclose(file);
    return readBytes;
}

int emu_LoadFileSeek(const char * filename, char * buf, int size, int seek)
{
    if (!buf || size <= 0) {
        return 0;
    }
    char filepath[256];
    build_rom_filepath(filepath, sizeof(filepath), filename);
    FILE * file = fopen(filepath, "rb");
    if (!file) {
        return 0;
    }
    fseek(file, (long)seek, SEEK_SET);
    int readBytes = (int)fread(buf, 1, (size_t)size, file);
    fclose(file);
    return readBytes;
}

int emu_ReadAnalogJoyX(int min, int max)
{
    return (min + max) / 2;
}

int emu_ReadAnalogJoyY(int min, int max)
{
    return (min + max) / 2;
}

int emu_SwapJoysticks(int statusOnly)
{
    if (!statusOnly) {
        s_joySwapped = !s_joySwapped;
    }
    return s_joySwapped ? 1 : 0;
}

int emu_GetPad(void)
{
    return (s_joySwapped ? 1 : 0) << 7;
}

int emu_ReadKeys(void)
{
    return (int)c64_bridge_read_joystick_mask();
}

unsigned short emu_DebounceLocalKeys(void)
{
    uint16_t cur   = (uint16_t)emu_ReadKeys();
    uint16_t click = (uint16_t)(cur & ~s_lastKeyState);
    s_lastKeyState = cur;
    return click;
}

int emu_ReadI2CKeyboard(void)
{
    return 0;
}

void emu_InitJoysticks(void)
{
}

int emu_setKeymap(int index)
{
    (void)index;
    return 0;
}

void emu_SetPaletteEntry(unsigned char r, unsigned char g, unsigned char b, int index)
{
    c64_bridge_set_palette(index, r, g, b);
}

void emu_DrawVsync(void)
{
    s_fskip = (s_fskip + 1) & VID_FRAME_SKIP;
    c64_bridge_pace_frame();
}

void emu_DrawLine(unsigned char * VBuf, int width, int height, int line)
{
    (void)height;
    if (s_fskip == 0) {
        c64_bridge_draw_line(line, VBuf, width);
    }
}

void emu_DrawScreen(unsigned char * VBuf, int width, int height, int stride)
{
    if (s_fskip == 0 && VBuf) {
        const int maxLines = (height < C64_VGA_HEIGHT) ? height : C64_VGA_HEIGHT;
        for (int y = 0; y < maxLines; ++y) {
            c64_bridge_draw_line(y, VBuf + y * stride, width);
        }
    }
}

int emu_FrameSkip(void)
{
    return s_fskip;
}

void * emu_LineBuffer(int line)
{
    return (void *)c64_bridge_line_buffer(line);
}

#ifdef HAS_SND
void emu_sndInit(void)
{
    c64_bridge_audio_init(C64_AUDIO_SAMPLERATE);
}

void emu_sndPlaySound(int chan, int volume, int freq)
{
    if (chan < 6) {
        audio.sound(chan, freq, volume);
    }
}

void emu_sndPlayBuzz(int size, int val)
{
    (void)size;
    (void)val;
}
#endif
