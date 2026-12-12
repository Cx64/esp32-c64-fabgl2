#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool     connected;
    int16_t  axisX;      /* Normalized -32767..+32767 (left negative, right positive) */
    int16_t  axisY;      /* Normalized -32767..+32767 (up negative, down positive) */
    uint8_t  dpad;       /* bit0=Up, bit1=Down, bit2=Left, bit3=Right */
    uint16_t buttons;    /* bit (usage - 1) for HID Button Usage 1..16 */
    uint8_t  buttonMax;  /* Highest HID Button usage declared in report descriptor */
    bool     acBack;     /* Consumer Usage 0x0224 (View / Back) */
    bool     acHome;     /* Consumer Usage 0x0223 (Xbox / Home) */
} C64GamepadRaw;

typedef struct {
    uint16_t joy2Mask;
    bool     spacePressed;
    bool     toggleOsd;
    bool     swapJoystick;
    bool     osdUp;
    bool     osdDown;
    bool     osdLeft;
    bool     osdRight;
    bool     osdEnter;
    bool     osdBack;
    bool     osdEsc;
} C64GamepadEvents;

uint8_t gamepad_emu_hat_to_dpad(int32_t hatVal, int32_t logicalMin);
void gamepad_emu_reset(void);
void gamepad_emu_update(const C64GamepadRaw * raw,
                        int64_t               nowUs,
                        bool                  osdOpen,
                        C64GamepadEvents *    outEvents);

#ifdef __cplusplus
}
#endif
