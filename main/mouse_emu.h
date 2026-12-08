#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    C64_MOUSE_OFF        = 0,
    C64_MOUSE_1351       = 1,
    C64_MOUSE_PADDLE     = 2,
    C64_MOUSE_JOY1       = 3,
    C64_MOUSE_JOY2       = 4,
    C64_MOUSE_MODE_COUNT = 5
} C64MouseMode;

void         mouse_emu_reset(void);
void         mouse_emu_set_mode(C64MouseMode mode);
C64MouseMode mouse_emu_get_mode(void);
const char * mouse_emu_mode_name(C64MouseMode mode);

/* Feed FabGL MouseDelta values (+dx = right, +dy = up). */
void         mouse_emu_update(int16_t dx, int16_t dy, bool leftBtn, bool rightBtn);

/* Decay digital joystick pulse timers (call once per ~10-20ms poll cycle). */
void         mouse_emu_tick(void);

/* Read SID POTX ($D419, isPotY=false) or POTY ($D41A, isPotY=true) given CIA1 Port A ($DC00) mux state. */
uint8_t      mouse_emu_read_pot(bool isPotY, uint8_t cia1PortA);

/* Active-low bitmasks (AND directly into cia1PORTA / cia1PORTB; 0xFF = idle). */
uint8_t      mouse_emu_get_cia1_porta_mask(void); /* Control Port 2 */
uint8_t      mouse_emu_get_cia1_portb_mask(void); /* Control Port 1 */

#ifdef __cplusplus
}
#endif
