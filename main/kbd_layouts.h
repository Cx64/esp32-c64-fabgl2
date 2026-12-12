#pragma once

#include <stdint.h>

#if !defined(C64_HOST_TEST)
namespace fabgl {
struct KeyboardLayout;
}
#endif

/**
 * @brief Supported physical/virtual keyboard layouts selectable in the F12 OSD.
 *
 * Includes all 9 built-in FabGL2 layouts plus 5 community/retro-computing
 * layouts stored in Flash .rodata (Swedish/Finnish, Danish, Swiss German,
 * US Dvorak, and US Colemak).
 */
enum C64KbdLayoutId : uint8_t {
    C64_KBD_IT = 0,
    C64_KBD_US,
    C64_KBD_UK,
    C64_KBD_DE,
    C64_KBD_ES,
    C64_KBD_FR,
    C64_KBD_BE,
    C64_KBD_NO,
    C64_KBD_SE,
    C64_KBD_DK,
    C64_KBD_CH,
    C64_KBD_JP,
    C64_KBD_DVORAK,
    C64_KBD_COLEMAK,
    C64_KBD_COUNT
};

/** @brief Short 2-character layout code for summary bars and serial logs (e.g. "IT", "DV"). */
const char * c64_kbd_layout_code(uint8_t id);

/** @brief Compact human-readable OSD label (<= 15 chars, e.g. "DE (German)"). */
const char * c64_kbd_layout_label(uint8_t id);

/** @brief Wraps layout selection cleanly modulo C64_KBD_COUNT for positive/negative deltas. */
uint8_t c64_kbd_layout_step(uint8_t current, int delta);

/** @brief Migrates legacy boolean NVS key "kbd_it" into C64KbdLayoutId. */
uint8_t c64_kbd_layout_from_legacy(bool kbdIt);

#if !defined(C64_HOST_TEST)
/** @brief Returns the FabGL2 KeyboardLayout descriptor for the given layout ID. */
const fabgl::KeyboardLayout * c64_kbd_layout_fabgl(uint8_t id);
#endif
