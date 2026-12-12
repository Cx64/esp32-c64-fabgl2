#include "kbd_layouts.h"

#if !defined(C64_HOST_TEST)
#include "fabgl.h"
#endif

namespace {

struct KbdLayoutMeta {
    const char * code;
    const char * label;
};

constexpr KbdLayoutMeta kLayoutMeta[C64_KBD_COUNT] = {
    { "IT", "IT (Italian)"    }, // C64_KBD_IT
    { "US", "US (US English)" }, // C64_KBD_US
    { "UK", "UK (UK British)" }, // C64_KBD_UK
    { "DE", "DE (German)"     }, // C64_KBD_DE
    { "ES", "ES (Spanish)"    }, // C64_KBD_ES
    { "FR", "FR (French)"     }, // C64_KBD_FR
    { "BE", "BE (Belgian)"    }, // C64_KBD_BE
    { "NO", "NO (Norwegian)"  }, // C64_KBD_NO
    { "SE", "SE (Swedish/FI)" }, // C64_KBD_SE
    { "DK", "DK (Danish)"     }, // C64_KBD_DK
    { "CH", "CH (Swiss DE)"   }, // C64_KBD_CH
    { "JP", "JP (Japanese)"   }, // C64_KBD_JP
    { "DV", "DV (US Dvorak)"  }, // C64_KBD_DVORAK
    { "CM", "CM (US Colemak)" }, // C64_KBD_COLEMAK
};

} // namespace

const char * c64_kbd_layout_code(uint8_t id)
{
    if (id >= C64_KBD_COUNT) {
        return kLayoutMeta[C64_KBD_IT].code;
    }
    return kLayoutMeta[id].code;
}

const char * c64_kbd_layout_label(uint8_t id)
{
    if (id >= C64_KBD_COUNT) {
        return kLayoutMeta[C64_KBD_IT].label;
    }
    return kLayoutMeta[id].label;
}

uint8_t c64_kbd_layout_step(uint8_t current, int delta)
{
    const int n    = (int)C64_KBD_COUNT;
    int       base = (current < C64_KBD_COUNT) ? (int)current : (int)C64_KBD_IT;
    int       rem  = delta % n;
    int       next = (base + rem + n) % n;
    return (uint8_t)next;
}

uint8_t c64_kbd_layout_from_legacy(bool kbdIt)
{
    return kbdIt ? (uint8_t)C64_KBD_IT : (uint8_t)C64_KBD_US;
}

#if !defined(C64_HOST_TEST)

namespace {

using namespace fabgl;

/* -------------------------------------------------------------------------
 * Swedish / Finnish (SE/FI ISO-8859-1)
 * ------------------------------------------------------------------------- */
const KeyboardLayout kSwedishLayout = {
    "SE",
    "Swedish/Finnish",
    &USLayout,
    {
        { 0x0E, VK_SECTION },
        { 0x4E, VK_PLUS },
        { 0x55, VK_ACUTEACCENT },
        { 0x54, VK_aring },
        { 0x5B, VK_DIAERESIS },
        { 0x4C, VK_UMLAUT_o },
        { 0x52, VK_UMLAUT_a },
        { 0x5D, VK_QUOTE },
        { 0x61, VK_LESS },
        { 0x4A, VK_MINUS },
    },
    {},
    {
        { VK_2,           { 0, 0, 0, 1 }, VK_QUOTEDBL },
        { VK_4,           { 0, 0, 0, 1 }, VK_CURRENCY },
        { VK_6,           { 0, 0, 0, 1 }, VK_AMPERSAND },
        { VK_7,           { 0, 0, 0, 1 }, VK_SLASH },
        { VK_8,           { 0, 0, 0, 1 }, VK_LEFTPAREN },
        { VK_9,           { 0, 0, 0, 1 }, VK_RIGHTPAREN },
        { VK_0,           { 0, 0, 0, 1 }, VK_EQUALS },
        { VK_PLUS,        { 0, 0, 0, 1 }, VK_QUESTION },
        { VK_ACUTEACCENT, { 0, 0, 0, 1 }, VK_GRAVEACCENT },
        { VK_aring,       { 0, 0, 0, 1 }, VK_ARING },
        { VK_DIAERESIS,   { 0, 0, 0, 1 }, VK_CARET },
        { VK_UMLAUT_o,    { 0, 0, 0, 1 }, VK_UMLAUT_O },
        { VK_UMLAUT_a,    { 0, 0, 0, 1 }, VK_UMLAUT_A },
        { VK_QUOTE,       { 0, 0, 0, 1 }, VK_ASTERISK },
        { VK_LESS,        { 0, 0, 0, 1 }, VK_GREATER },
        { VK_COMMA,       { 0, 0, 0, 1 }, VK_SEMICOLON },
        { VK_PERIOD,      { 0, 0, 0, 1 }, VK_COLON },
        { VK_MINUS,       { 0, 0, 0, 1 }, VK_UNDERSCORE },
        { VK_2,           { 0, 0, 1, 0 }, VK_AT },
        { VK_3,           { 0, 0, 1, 0 }, VK_POUND },
        { VK_4,           { 0, 0, 1, 0 }, VK_DOLLAR },
        { VK_5,           { 0, 0, 1, 0 }, VK_EURO },
        { VK_7,           { 0, 0, 1, 0 }, VK_LEFTBRACE },
        { VK_8,           { 0, 0, 1, 0 }, VK_LEFTBRACKET },
        { VK_9,           { 0, 0, 1, 0 }, VK_RIGHTBRACKET },
        { VK_0,           { 0, 0, 1, 0 }, VK_RIGHTBRACE },
        { VK_PLUS,        { 0, 0, 1, 0 }, VK_BACKSLASH },
        { VK_DIAERESIS,   { 0, 0, 1, 0 }, VK_TILDE },
        { VK_LESS,        { 0, 0, 1, 0 }, VK_VERTICALBAR },
        { VK_e,           { 0, 0, 1, 0 }, VK_EURO },
    },
    {},
    {},
};

/* -------------------------------------------------------------------------
 * Danish (DK)
 * ------------------------------------------------------------------------- */
const KeyboardLayout kDanishLayout = {
    "DK",
    "Danish",
    &USLayout,
    {
        { 0x0E, VK_SECTION },
        { 0x4E, VK_PLUS },
        { 0x55, VK_ACUTEACCENT },
        { 0x54, VK_aring },
        { 0x5B, VK_DIAERESIS },
        { 0x4C, VK_aelig },
        { 0x52, VK_oslash },
        { 0x5D, VK_QUOTE },
        { 0x61, VK_LESS },
        { 0x4A, VK_MINUS },
    },
    {},
    {
        { VK_2,           { 0, 0, 0, 1 }, VK_QUOTEDBL },
        { VK_4,           { 0, 0, 0, 1 }, VK_CURRENCY },
        { VK_6,           { 0, 0, 0, 1 }, VK_AMPERSAND },
        { VK_7,           { 0, 0, 0, 1 }, VK_SLASH },
        { VK_8,           { 0, 0, 0, 1 }, VK_LEFTPAREN },
        { VK_9,           { 0, 0, 0, 1 }, VK_RIGHTPAREN },
        { VK_0,           { 0, 0, 0, 1 }, VK_EQUALS },
        { VK_PLUS,        { 0, 0, 0, 1 }, VK_QUESTION },
        { VK_ACUTEACCENT, { 0, 0, 0, 1 }, VK_GRAVEACCENT },
        { VK_aring,       { 0, 0, 0, 1 }, VK_ARING },
        { VK_DIAERESIS,   { 0, 0, 0, 1 }, VK_CARET },
        { VK_aelig,       { 0, 0, 0, 1 }, VK_AELIG },
        { VK_oslash,      { 0, 0, 0, 1 }, VK_OSLASH },
        { VK_QUOTE,       { 0, 0, 0, 1 }, VK_ASTERISK },
        { VK_LESS,        { 0, 0, 0, 1 }, VK_GREATER },
        { VK_COMMA,       { 0, 0, 0, 1 }, VK_SEMICOLON },
        { VK_PERIOD,      { 0, 0, 0, 1 }, VK_COLON },
        { VK_MINUS,       { 0, 0, 0, 1 }, VK_UNDERSCORE },
        { VK_2,           { 0, 0, 1, 0 }, VK_AT },
        { VK_3,           { 0, 0, 1, 0 }, VK_POUND },
        { VK_4,           { 0, 0, 1, 0 }, VK_DOLLAR },
        { VK_5,           { 0, 0, 1, 0 }, VK_EURO },
        { VK_7,           { 0, 0, 1, 0 }, VK_LEFTBRACE },
        { VK_8,           { 0, 0, 1, 0 }, VK_LEFTBRACKET },
        { VK_9,           { 0, 0, 1, 0 }, VK_RIGHTBRACKET },
        { VK_0,           { 0, 0, 1, 0 }, VK_RIGHTBRACE },
        { VK_ACUTEACCENT, { 0, 0, 1, 0 }, VK_VERTICALBAR },
        { VK_DIAERESIS,   { 0, 0, 1, 0 }, VK_TILDE },
        { VK_LESS,        { 0, 0, 1, 0 }, VK_BACKSLASH },
        { VK_e,           { 0, 0, 1, 0 }, VK_EURO },
    },
    {},
    {},
};

/* -------------------------------------------------------------------------
 * Swiss German (CH - QWERTZ)
 * ------------------------------------------------------------------------- */
const KeyboardLayout kSwissGermanLayout = {
    "CH",
    "Swiss German",
    &USLayout,
    {
        { 0x0E, VK_SECTION },
        { 0x4E, VK_QUOTE },
        { 0x55, VK_CARET },
        { 0x54, VK_UMLAUT_u },
        { 0x5B, VK_DIAERESIS },
        { 0x4C, VK_UMLAUT_o },
        { 0x52, VK_UMLAUT_a },
        { 0x5D, VK_DOLLAR },
        { 0x61, VK_LESS },
        { 0x4A, VK_MINUS },
        { 0x35, VK_z },
        { 0x1A, VK_y },
    },
    {},
    {
        { VK_1,         { 0, 0, 0, 1 }, VK_PLUS },
        { VK_2,         { 0, 0, 0, 1 }, VK_QUOTEDBL },
        { VK_3,         { 0, 0, 0, 1 }, VK_ASTERISK },
        { VK_4,         { 0, 0, 0, 1 }, VK_CEDILLA_c },
        { VK_5,         { 0, 0, 0, 1 }, VK_PERCENT },
        { VK_6,         { 0, 0, 0, 1 }, VK_AMPERSAND },
        { VK_7,         { 0, 0, 0, 1 }, VK_SLASH },
        { VK_8,         { 0, 0, 0, 1 }, VK_LEFTPAREN },
        { VK_9,         { 0, 0, 0, 1 }, VK_RIGHTPAREN },
        { VK_0,         { 0, 0, 0, 1 }, VK_EQUALS },
        { VK_QUOTE,     { 0, 0, 0, 1 }, VK_QUESTION },
        { VK_CARET,     { 0, 0, 0, 1 }, VK_GRAVEACCENT },
        { VK_UMLAUT_u,  { 0, 0, 0, 1 }, VK_GRAVE_e },
        { VK_DIAERESIS, { 0, 0, 0, 1 }, VK_EXCLAIM },
        { VK_UMLAUT_o,  { 0, 0, 0, 1 }, VK_ACUTE_e },
        { VK_UMLAUT_a,  { 0, 0, 0, 1 }, VK_GRAVE_a },
        { VK_DOLLAR,    { 0, 0, 0, 1 }, VK_POUND },
        { VK_LESS,      { 0, 0, 0, 1 }, VK_GREATER },
        { VK_COMMA,     { 0, 0, 0, 1 }, VK_SEMICOLON },
        { VK_PERIOD,    { 0, 0, 0, 1 }, VK_COLON },
        { VK_MINUS,     { 0, 0, 0, 1 }, VK_UNDERSCORE },
        { VK_1,         { 0, 0, 1, 0 }, VK_VERTICALBAR },
        { VK_2,         { 0, 0, 1, 0 }, VK_AT },
        { VK_3,         { 0, 0, 1, 0 }, VK_HASH },
        { VK_6,         { 0, 0, 1, 0 }, VK_NEGATION },
        { VK_7,         { 0, 0, 1, 0 }, VK_VERTICALBAR },
        { VK_CARET,     { 0, 0, 1, 0 }, VK_TILDE },
        { VK_UMLAUT_u,  { 0, 0, 1, 0 }, VK_LEFTBRACKET },
        { VK_DIAERESIS, { 0, 0, 1, 0 }, VK_RIGHTBRACKET },
        { VK_UMLAUT_a,  { 0, 0, 1, 0 }, VK_LEFTBRACE },
        { VK_DOLLAR,    { 0, 0, 1, 0 }, VK_RIGHTBRACE },
        { VK_LESS,      { 0, 0, 1, 0 }, VK_BACKSLASH },
        { VK_e,         { 0, 0, 1, 0 }, VK_EURO },
    },
    {},
    {},
};

/* -------------------------------------------------------------------------
 * US Dvorak (ANSI Dvorak — inherits shifted symbols from USLayout)
 * ------------------------------------------------------------------------- */
const KeyboardLayout kDvorakLayout = {
    "DV",
    "US Dvorak",
    &USLayout,
    {
        { 0x4E, VK_LEFTBRACKET },
        { 0x55, VK_RIGHTBRACKET },
        { 0x15, VK_QUOTE },
        { 0x1D, VK_COMMA },
        { 0x24, VK_PERIOD },
        { 0x2D, VK_p },
        { 0x2C, VK_y },
        { 0x35, VK_f },
        { 0x3C, VK_g },
        { 0x43, VK_c },
        { 0x44, VK_r },
        { 0x4D, VK_l },
        { 0x54, VK_SLASH },
        { 0x5B, VK_EQUALS },
        { 0x1B, VK_o },
        { 0x23, VK_e },
        { 0x2B, VK_u },
        { 0x34, VK_i },
        { 0x33, VK_d },
        { 0x3B, VK_h },
        { 0x42, VK_t },
        { 0x4B, VK_n },
        { 0x4C, VK_s },
        { 0x52, VK_MINUS },
        { 0x1A, VK_SEMICOLON },
        { 0x22, VK_q },
        { 0x21, VK_j },
        { 0x2A, VK_k },
        { 0x32, VK_x },
        { 0x31, VK_b },
        { 0x41, VK_w },
        { 0x49, VK_v },
        { 0x4A, VK_z },
    },
    {},
    {},
    {},
    {},
};

/* -------------------------------------------------------------------------
 * US Colemak (ANSI Colemak — inherits shifted symbols from USLayout)
 * ------------------------------------------------------------------------- */
const KeyboardLayout kColemakLayout = {
    "CM",
    "US Colemak",
    &USLayout,
    {
        { 0x24, VK_f },
        { 0x2D, VK_p },
        { 0x2C, VK_g },
        { 0x35, VK_j },
        { 0x3C, VK_l },
        { 0x43, VK_u },
        { 0x44, VK_y },
        { 0x4D, VK_SEMICOLON },
        { 0x1B, VK_r },
        { 0x23, VK_s },
        { 0x2B, VK_t },
        { 0x34, VK_d },
        { 0x3B, VK_n },
        { 0x42, VK_e },
        { 0x4B, VK_i },
        { 0x4C, VK_o },
        { 0x31, VK_k },
    },
    {},
    {},
    {},
    {},
};

const KeyboardLayout * const kFabglLayouts[C64_KBD_COUNT] = {
    &ItalianLayout,      // C64_KBD_IT
    &USLayout,           // C64_KBD_US
    &UKLayout,           // C64_KBD_UK
    &GermanLayout,       // C64_KBD_DE
    &SpanishLayout,      // C64_KBD_ES
    &FrenchLayout,       // C64_KBD_FR
    &BelgianLayout,      // C64_KBD_BE
    &NorwegianLayout,    // C64_KBD_NO
    &kSwedishLayout,     // C64_KBD_SE
    &kDanishLayout,      // C64_KBD_DK
    &kSwissGermanLayout, // C64_KBD_CH
    &JapaneseLayout,     // C64_KBD_JP
    &kDvorakLayout,      // C64_KBD_DVORAK
    &kColemakLayout,     // C64_KBD_COLEMAK
};

} // namespace

const fabgl::KeyboardLayout * c64_kbd_layout_fabgl(uint8_t id)
{
    if (id >= C64_KBD_COUNT) {
        return kFabglLayouts[C64_KBD_IT];
    }
    return kFabglLayouts[id];
}

#endif // !C64_HOST_TEST
