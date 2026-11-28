#ifndef Teensy64_h_
#define Teensy64_h_

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define F_CPU 240000000.0
#define F_BUS 240000000.0

#include "settings.h"

#ifndef VERSION
#define VERSION "09"
#endif
#define NTSC (!PAL)
#define USBHOST (!PS2KEYBOARD)

#include "esp_system.h"
#include "esp_timer.h"

static inline unsigned long millis(void)
{
    return (unsigned long)(esp_timer_get_time() / 1000ULL);
}

extern "C" {
#include "emuapi.h"
}
#include "c64_fabgl_bridge.h"

void initMachine(void);
void resetMachine(void) __attribute__((noreturn));
void resetExternal(void);
unsigned loadFile(const char * filename);

#if PAL == 1
#define CRYSTAL             17734475.0f
#define CLOCKSPEED          (CRYSTAL / 18.0f) // 985248.61 Hz
#define CYCLESPERRASTERLINE 63
#define LINECNT             312 // Rasterlines
#define VBLANK_FIRST        300
#define VBLANK_LAST         15
#else
#define CRYSTAL             14318180.0f
#define CLOCKSPEED          (CRYSTAL / 14.0f) // 1022727.14 Hz
#define CYCLESPERRASTERLINE 64
#define LINECNT             263 // Rasterlines
#define VBLANK_FIRST        13
#define VBLANK_LAST         40
#endif

#define LINEFREQ               (CLOCKSPEED / CYCLESPERRASTERLINE)
#define REFRESHRATE            (LINEFREQ / LINECNT)
#define LINETIMER_DEFAULT_FREQ (1000000.0f / LINEFREQ)

#define MCU_C64_RATIO          ((float)F_CPU / CLOCKSPEED)
#define US_C64_CYCLE           (1000000.0f / CLOCKSPEED)
#define AUDIOSAMPLERATE        (LINEFREQ * 2)
#define ISR_PRIORITY_RASTERLINE 255

#define WRITE_ATN_CLK_DATA(value) {}
#define READ_CLK_DATA()           (0xC0)

#include "output_dac.h"
#include "cpu.h"

#endif
