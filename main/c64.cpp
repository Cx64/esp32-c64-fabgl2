extern "C" {
#include "emuapi.h"
}
#include "Teensy64.h"
#include "c64.h"
#include "c64_fabgl_bridge.h"
#include "mouse_emu.h"
#include "esp_attr.h"
#include <string.h>

#ifdef HAS_SND
#include "reSID.h"
AudioPlaySID playSID;
#endif

using namespace std;

static void IRAM_ATTR oneRasterLine(void)
{
    static unsigned short lc = 1;

    if (c64_bridge_consume_cold_reset()) {
        c64_Init();
    }

    while (true) {
        cpu.lineStartTime = get_ccount();
        cpu.lineCycles = cpu.lineCyclesAbs = 0;

        if (!cpu.exactTiming) {
            vic_do();
        } else {
            vic_do_simple();
        }

        if (--lc == 0) {
            lc = (unsigned short)(LINEFREQ / 10); // 10 Hz
            cia1_checkRTCAlarm();
            cia2_checkRTCAlarm();
        }

        if (c64_bridge_consume_restore_nmi()) {
            cpu_nmi();
        }

        /* Pace frame and check pending PRG/D64 RAM autoload at end of frame */
        if (cpu.vic.rasterLine == 0) {
            c64_bridge_check_autoload(cpu.RAM);
            emu_DrawVsync();
        }

        if (!cpu.exactTiming) {
            break;
        }
        if (get_ccount() - cpu.exactTimingStartTime >= EXACTTIMINGDURATION * (F_CPU / 1000)) {
            cpu_disableExactTiming();
            break;
        }
    }
}

uint8_t cia1PORTA(void)
{
    uint8_t v = (uint8_t)(~cpu.cia1.R[0x02] | (cpu.cia1.R[0x00] & cpu.cia1.R[0x02]));

    /* Joystick Port 2 on CIA1 Port A ($DC00): Up=0, Down=1, Left=2, Right=3, Fire=4 */
    const int keys = emu_ReadKeys();
    if (!cpu.swapJoysticks) {
        if (keys & MASK_JOY2_UP)    v &= 0xFE;
        if (keys & MASK_JOY2_DOWN)  v &= 0xFD;
        if (keys & MASK_JOY2_LEFT)  v &= 0xFB;
        if (keys & MASK_JOY2_RIGHT) v &= 0xF7;
        if (keys & MASK_JOY2_BTN)   v &= 0xEF;
    } else {
        if (keys & MASK_JOY1_UP)    v &= 0xFE;
        if (keys & MASK_JOY1_DOWN)  v &= 0xFD;
        if (keys & MASK_JOY1_LEFT)  v &= 0xFB;
        if (keys & MASK_JOY1_RIGHT) v &= 0xF7;
        if (keys & MASK_JOY1_BTN)   v &= 0xEF;
    }

    /* Reverse keyboard matrix scan (when Port B drives 0s) */
    const uint8_t pbZeros = (uint8_t)(~cpu.cia1.R[0x01] & cpu.cia1.R[0x03]);
    if (pbZeros) {
        const uint8_t * mat = c64_bridge_get_kbd_matrix_pa_to_pb();
        for (int pa = 0; pa < 8; ++pa) {
            if (mat[pa] & pbZeros) {
                v &= (uint8_t)~(1u << pa);
            }
        }
    }

    v &= mouse_emu_get_cia1_porta_mask();
    return v;
}

uint8_t cia1PORTB(void)
{
    uint8_t v = (uint8_t)(~cpu.cia1.R[0x03] | (cpu.cia1.R[0x01] & cpu.cia1.R[0x03]));

    /* Joystick Port 1 on CIA1 Port B ($DC01) */
    const int keys = emu_ReadKeys();
    if (!cpu.swapJoysticks) {
        if (keys & MASK_JOY1_UP)    v &= 0xFE;
        if (keys & MASK_JOY1_DOWN)  v &= 0xFD;
        if (keys & MASK_JOY1_LEFT)  v &= 0xFB;
        if (keys & MASK_JOY1_RIGHT) v &= 0xF7;
        if (keys & MASK_JOY1_BTN)   v &= 0xEF;
    } else {
        if (keys & MASK_JOY2_UP)    v &= 0xFE;
        if (keys & MASK_JOY2_DOWN)  v &= 0xFD;
        if (keys & MASK_JOY2_LEFT)  v &= 0xFB;
        if (keys & MASK_JOY2_RIGHT) v &= 0xF7;
        if (keys & MASK_JOY2_BTN)   v &= 0xEF;
    }

    /* Standard keyboard matrix scan (Port A drives 0s on selected columns) */
    const uint8_t paZeros = (uint8_t)(~cpu.cia1.R[0x00] & cpu.cia1.R[0x02]);
    if (paZeros) {
        const uint8_t * mat = c64_bridge_get_kbd_matrix_pa_to_pb();
        for (int pa = 0; pa < 8; ++pa) {
            if (paZeros & (1u << pa)) {
                v &= (uint8_t)~mat[pa];
            }
        }
    }

    v &= mouse_emu_get_cia1_portb_mask();
    return v;
}

void c64_Init(void)
{
    static bool s_sidInitialized = false;

    disableEventResponder();
    resetPLA();
    resetCia1();
    resetCia2();
    resetVic();
    cpu_reset();
#ifdef HAS_SND
    if (!s_sidInitialized) {
        playSID.begin();
        s_sidInitialized = true;
    } else {
        for (int r = 0; r <= 24; ++r) {
            playSID.setreg(r, 0);
        }
    }
#endif
}

void IRAM_ATTR c64_Step(void)
{
    oneRasterLine();
}

void c64_Start(char * filename)
{
    (void)filename;
}

void c64_Input(int bClick)
{
    (void)bClick;
}

void c64_GetVicPerfState(uint8_t * out_mode, uint8_t * out_sprites)
{
    if (out_mode) {
        *out_mode = (uint8_t)((cpu.vic.ECM << 2) | (cpu.vic.BMM << 1) | cpu.vic.MCM);
    }
    if (out_sprites) {
        *out_sprites = cpu.vic.R[0x15];
    }
}

void c64_set_sid_model(bool use8580)
{
#ifdef HAS_SND
    playSID.setChipModel(use8580);
#else
    (void)use8580;
#endif
}

#ifdef HAS_SND
void SND_Process(void * stream, int len)
{
    playSID.update(stream, len);
}
#endif
