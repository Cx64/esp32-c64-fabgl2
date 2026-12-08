#include "mouse_emu.h"

namespace {

static C64MouseMode s_mode      = C64_MOUSE_OFF;
static uint8_t      s_pos1351X  = 0;
static uint8_t      s_pos1351Y  = 0;
static uint8_t      s_paddleX   = 128;
static uint8_t      s_paddleY   = 128;
static bool         s_btnLeft   = false;
static bool         s_btnRight  = false;
static int16_t      s_accumX    = 0;
static int16_t      s_accumY    = 0;
static int8_t       s_joyDirX   = 0; // -1 = left, +1 = right
static int8_t       s_joyDirY   = 0; // +1 = up, -1 = down
static uint8_t      s_joyTimerX = 0;
static uint8_t      s_joyTimerY = 0;

static uint8_t build_joy_mask(void)
{
    uint8_t mask = 0xFFu;
    if (s_joyDirY > 0) mask &= static_cast<uint8_t>(~0x01u); // Up
    if (s_joyDirY < 0) mask &= static_cast<uint8_t>(~0x02u); // Down
    if (s_joyDirX < 0) mask &= static_cast<uint8_t>(~0x04u); // Left
    if (s_joyDirX > 0) mask &= static_cast<uint8_t>(~0x08u); // Right
    if (s_btnLeft || s_btnRight) {
        mask &= static_cast<uint8_t>(~0x10u); // Fire
    }
    return mask;
}

} // namespace

extern "C" {

void mouse_emu_reset(void)
{
    s_pos1351X  = 0;
    s_pos1351Y  = 0;
    s_paddleX   = 128;
    s_paddleY   = 128;
    s_btnLeft   = false;
    s_btnRight  = false;
    s_accumX    = 0;
    s_accumY    = 0;
    s_joyDirX   = 0;
    s_joyDirY   = 0;
    s_joyTimerX = 0;
    s_joyTimerY = 0;
}

void mouse_emu_set_mode(C64MouseMode mode)
{
    if (static_cast<unsigned>(mode) >= static_cast<unsigned>(C64_MOUSE_MODE_COUNT)) {
        mode = C64_MOUSE_OFF;
    }
    s_mode = mode;
    mouse_emu_reset();
}

C64MouseMode mouse_emu_get_mode(void)
{
    return s_mode;
}

const char * mouse_emu_mode_name(C64MouseMode mode)
{
    switch (mode) {
    case C64_MOUSE_1351:   return "1351";
    case C64_MOUSE_PADDLE: return "PADDLE";
    case C64_MOUSE_JOY1:   return "JOY1";
    case C64_MOUSE_JOY2:   return "JOY2";
    case C64_MOUSE_OFF:
    default:               return "OFF";
    }
}

void mouse_emu_update(int16_t dx, int16_t dy, bool leftBtn, bool rightBtn)
{
    s_btnLeft  = leftBtn;
    s_btnRight = rightBtn;

    switch (s_mode) {
    case C64_MOUSE_1351:
        s_pos1351X = static_cast<uint8_t>((static_cast<uint32_t>(s_pos1351X) +
                                           static_cast<uint32_t>(static_cast<int32_t>(dx))) & 0x7Fu);
        s_pos1351Y = static_cast<uint8_t>((static_cast<uint32_t>(s_pos1351Y) +
                                           static_cast<uint32_t>(static_cast<int32_t>(dy))) & 0x7Fu);
        break;

    case C64_MOUSE_PADDLE: {
        int32_t px = static_cast<int32_t>(s_paddleX) - static_cast<int32_t>(dx);
        int32_t py = static_cast<int32_t>(s_paddleY) + static_cast<int32_t>(dy);
        if (px < 0) px = 0;
        if (px > 255) px = 255;
        if (py < 0) py = 0;
        if (py > 255) py = 255;
        s_paddleX = static_cast<uint8_t>(px);
        s_paddleY = static_cast<uint8_t>(py);
        break;
    }

    case C64_MOUSE_JOY1:
    case C64_MOUSE_JOY2:
        s_accumX = static_cast<int16_t>(s_accumX + dx);
        s_accumY = static_cast<int16_t>(s_accumY + dy);
        if (s_accumX >= 2) {
            s_joyDirX   = 1;
            s_joyTimerX = 4;
            s_accumX    = 0;
        } else if (s_accumX <= -2) {
            s_joyDirX   = -1;
            s_joyTimerX = 4;
            s_accumX    = 0;
        }
        if (s_accumY >= 2) {
            s_joyDirY   = 1;
            s_joyTimerY = 4;
            s_accumY    = 0;
        } else if (s_accumY <= -2) {
            s_joyDirY   = -1;
            s_joyTimerY = 4;
            s_accumY    = 0;
        }
        break;

    case C64_MOUSE_OFF:
    default:
        break;
    }
}

void mouse_emu_tick(void)
{
    if (s_joyTimerX > 0) {
        --s_joyTimerX;
        if (s_joyTimerX == 0) {
            s_joyDirX = 0;
        }
    } else if (s_accumX > 0) {
        --s_accumX;
    } else if (s_accumX < 0) {
        ++s_accumX;
    }

    if (s_joyTimerY > 0) {
        --s_joyTimerY;
        if (s_joyTimerY == 0) {
            s_joyDirY = 0;
        }
    } else if (s_accumY > 0) {
        --s_accumY;
    } else if (s_accumY < 0) {
        ++s_accumY;
    }
}

uint8_t mouse_emu_read_pot(bool isPotY, uint8_t cia1PortA)
{
    /* C64 CD4066 analog switch selects Control Port 1 POTX/POTY when PA6 ($DC00 bit 6) is HIGH */
    if ((cia1PortA & 0x40u) == 0u) {
        return 0xFFu;
    }
    if (s_mode == C64_MOUSE_1351) {
        return static_cast<uint8_t>(64u + (isPotY ? s_pos1351Y : s_pos1351X));
    }
    if (s_mode == C64_MOUSE_PADDLE) {
        return isPotY ? s_paddleY : s_paddleX;
    }
    return 0xFFu;
}

uint8_t mouse_emu_get_cia1_porta_mask(void)
{
    if (s_mode == C64_MOUSE_JOY2) {
        return build_joy_mask();
    }
    return 0xFFu;
}

uint8_t mouse_emu_get_cia1_portb_mask(void)
{
    if (s_mode == C64_MOUSE_1351) {
        uint8_t mask = 0xFFu;
        if (s_btnLeft)  mask &= static_cast<uint8_t>(~0x10u); // Fire
        if (s_btnRight) mask &= static_cast<uint8_t>(~0x01u); // Up
        return mask;
    }
    if (s_mode == C64_MOUSE_PADDLE) {
        uint8_t mask = 0xFFu;
        if (s_btnLeft)  mask &= static_cast<uint8_t>(~0x04u); // Paddle 1 Fire
        if (s_btnRight) mask &= static_cast<uint8_t>(~0x08u); // Paddle 2 Fire
        return mask;
    }
    if (s_mode == C64_MOUSE_JOY1) {
        return build_joy_mask();
    }
    return 0xFFu;
}

} // extern "C"
