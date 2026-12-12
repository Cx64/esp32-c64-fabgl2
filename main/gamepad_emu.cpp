#include "gamepad_emu.h"
#include "emuapi.h"

#include <string.h>

namespace {

static constexpr int16_t kStickDeadzone       = 9830; // ~30% of 32767
static constexpr int64_t kOsdRepeatDelayUs    = 350000LL;
static constexpr int64_t kOsdRepeatIntervalUs = 120000LL;

static bool    s_prevMenu     = false;
static bool    s_prevView     = false;
static bool    s_prevA        = false;
static bool    s_prevB        = false;
static uint8_t s_prevDirMask  = 0;
static int64_t s_nextRepeatUs = 0;

} // namespace

uint8_t gamepad_emu_hat_to_dpad(int32_t hatVal, int32_t logicalMin)
{
    if (hatVal < logicalMin || hatVal > (logicalMin + 7)) {
        return 0;
    }
    static const uint8_t kHatLut[8] = {
        0x01, // 0: Up
        0x09, // 1: Up + Right
        0x08, // 2: Right
        0x0A, // 3: Down + Right
        0x02, // 4: Down
        0x06, // 5: Down + Left
        0x04, // 6: Left
        0x05, // 7: Up + Left
    };
    return kHatLut[hatVal - logicalMin];
}

void gamepad_emu_reset(void)
{
    s_prevMenu     = false;
    s_prevView     = false;
    s_prevA        = false;
    s_prevB        = false;
    s_prevDirMask  = 0;
    s_nextRepeatUs = 0;
}

void gamepad_emu_update(const C64GamepadRaw * raw,
                        int64_t               nowUs,
                        bool                  osdOpen,
                        C64GamepadEvents *    outEvents)
{
    if (!outEvents) {
        return;
    }
    memset(outEvents, 0, sizeof(*outEvents));

    if (!raw || !raw->connected) {
        gamepad_emu_reset();
        return;
    }

    const uint16_t btns  = raw->buttons;
    /* Upstream FabGL2 BLEGamepadState does not expose buttonMax; treat 0 as Xbox One 5.x / modern layout. */
    const bool     xbox5 = (raw->buttonMax == 0 || raw->buttonMax >= 12);

    const bool btnA    = (btns & (1u << 0)) != 0;
    const bool btnB    = (btns & (1u << 1)) != 0;
    const bool btnX    = xbox5 ? ((btns & (1u << 3)) != 0) : ((btns & (1u << 2)) != 0);
    const bool btnY    = xbox5 ? ((btns & (1u << 4)) != 0) : ((btns & (1u << 3)) != 0);
    const bool btnLB   = xbox5 ? ((btns & (1u << 6)) != 0) : ((btns & (1u << 4)) != 0);
    const bool btnRB   = xbox5 ? ((btns & (1u << 7)) != 0) : ((btns & (1u << 5)) != 0);
    const bool btnView = (xbox5 ? ((btns & (1u << 10)) != 0) : ((btns & (1u << 6)) != 0)) || raw->acBack;
    const bool btnMenu = xbox5 ? ((btns & (1u << 11)) != 0) : ((btns & (1u << 7)) != 0);
    (void)raw->acHome;

    outEvents->toggleOsd = btnMenu && !s_prevMenu;
    s_prevMenu           = btnMenu;

    const bool dirUp    = ((raw->dpad & 0x01u) != 0) || (raw->axisY < -kStickDeadzone);
    const bool dirDown  = ((raw->dpad & 0x02u) != 0) || (raw->axisY >  kStickDeadzone);
    const bool dirLeft  = ((raw->dpad & 0x04u) != 0) || (raw->axisX < -kStickDeadzone);
    const bool dirRight = ((raw->dpad & 0x08u) != 0) || (raw->axisX >  kStickDeadzone);

    const bool viewEdge = btnView && !s_prevView;
    const bool aEdge    = btnA && !s_prevA;
    const bool bEdge    = btnB && !s_prevB;
    s_prevView = btnView;
    s_prevA    = btnA;
    s_prevB    = btnB;

    if (osdOpen) {
        const uint8_t dirMask = static_cast<uint8_t>(
            (dirUp ? 0x01u : 0u) |
            (dirDown ? 0x02u : 0u) |
            ((dirLeft || btnLB) ? 0x04u : 0u) |
            ((dirRight || btnRB) ? 0x08u : 0u));

        if (dirMask == 0u) {
            s_prevDirMask  = 0;
            s_nextRepeatUs = 0;
        } else {
            uint8_t fireDirs = static_cast<uint8_t>(dirMask & static_cast<uint8_t>(~s_prevDirMask));
            if (fireDirs != 0u) {
                s_nextRepeatUs = nowUs + kOsdRepeatDelayUs;
            } else if (s_nextRepeatUs != 0 && nowUs >= s_nextRepeatUs) {
                fireDirs       = dirMask;
                s_nextRepeatUs = nowUs + kOsdRepeatIntervalUs;
            }
            s_prevDirMask       = dirMask;
            outEvents->osdUp    = (fireDirs & 0x01u) != 0;
            outEvents->osdDown  = (fireDirs & 0x02u) != 0;
            outEvents->osdLeft  = (fireDirs & 0x04u) != 0;
            outEvents->osdRight = (fireDirs & 0x08u) != 0;
        }

        outEvents->osdEnter = aEdge;
        outEvents->osdBack  = bEdge;
        outEvents->osdEsc   = viewEdge;
        return;
    }

    s_prevDirMask  = 0;
    s_nextRepeatUs = 0;

    uint16_t joyMask = 0;
    if (dirUp || btnY) joyMask |= MASK_JOY2_UP;
    if (dirDown)       joyMask |= MASK_JOY2_DOWN;
    if (dirLeft)       joyMask |= MASK_JOY2_LEFT;
    if (dirRight)      joyMask |= MASK_JOY2_RIGHT;
    if (btnA || btnB)  joyMask |= MASK_JOY2_BTN;

    outEvents->joy2Mask     = joyMask;
    outEvents->spacePressed = btnX;
    outEvents->swapJoystick = viewEdge;
}
