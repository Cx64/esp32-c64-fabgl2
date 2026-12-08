#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    C64_PAL_COLODORE = 0,
    C64_PAL_PEPTO    = 1,
    C64_PAL_VICE     = 2,
    C64_PAL_GREEN    = 3,
    C64_PAL_AMBER    = 4,
    C64_PAL_COUNT    = 5
} C64PaletteId;

static inline const char * c64_palette_name(uint8_t palId)
{
    switch (palId) {
    case C64_PAL_PEPTO:    return "Pepto";
    case C64_PAL_VICE:     return "VICE";
    case C64_PAL_GREEN:    return "Green CRT";
    case C64_PAL_AMBER:    return "Amber CRT";
    case C64_PAL_COLODORE:
    default:               return "Colodore";
    }
}

static const uint8_t kC64PalettesRGB888[C64_PAL_COUNT][16][3] = {
    /* 0: Colodore */
    {
        {  0,   0,   0}, {255, 255, 255}, {129,  51,  56}, {117, 206, 200},
        {142,  60, 151}, { 86, 172,  77}, { 46,  44, 155}, {237, 241, 113},
        {142,  80,  41}, { 85,  56,   0}, {196, 108, 113}, { 74,  74,  74},
        {123, 123, 123}, {169, 255, 159}, {112, 109, 235}, {178, 178, 178},
    },
    /* 1: Pepto */
    {
        {  0,   0,   0}, {255, 255, 255}, {104,  55,  43}, {112, 164, 178},
        {111,  61, 134}, { 88, 141,  67}, { 53,  40, 121}, {184, 199, 111},
        {111,  79,  37}, { 67,  57,   0}, {154, 103,  89}, { 68,  68,  68},
        {108, 108, 108}, {154, 210, 132}, {108,  94, 181}, {149, 149, 149},
    },
    /* 2: VICE */
    {
        {  0,   0,   0}, {255, 255, 255}, {170,   0,   0}, {  0, 238, 238},
        {204,  68, 204}, {  0, 204,  85}, {  0,   0, 170}, {238, 238, 119},
        {221, 136,  85}, {102,  68,   0}, {255, 119, 119}, { 51,  51,  51},
        {119, 119, 119}, {170, 255, 102}, {  0, 136, 255}, {187, 187, 187},
    },
    /* 3: Green CRT (P31 phosphor luminance ramp) */
    {
        {  0,   0,   0}, {170, 255, 170}, { 10,  85,  10}, { 60, 200,  60},
        { 15, 105,  15}, { 20, 130,  20}, {  0,  68,   0}, {120, 240, 120},
        { 15, 105,  15}, {  0,  55,   0}, { 25, 135,  25}, { 10,  85,  10},
        { 30, 145,  30}, { 85, 220,  85}, { 25, 135,  25}, { 60, 190,  60},
    },
    /* 4: Amber CRT (P3 phosphor luminance ramp) */
    {
        {  0,   0,   0}, {255, 220, 120}, {105,  60,   0}, {220, 155,  20},
        {130,  80,   0}, {155, 100,   0}, { 85,  42,   0}, {255, 200,  80},
        {130,  80,   0}, { 70,  32,   0}, {165, 105,   0}, {105,  60,   0},
        {175, 115,   0}, {240, 175,  40}, {165, 105,   0}, {210, 145,  20},
    },
};

static const uint8_t kC64PalettesRGB222[C64_PAL_COUNT][16][3] = {
    /* 0: Colodore (RGB222) */
    {
        {0, 0, 0}, {3, 3, 3}, {2, 0, 0}, {2, 3, 3},
        {2, 1, 2}, {0, 2, 1}, {0, 0, 2}, {3, 3, 1},
        {3, 2, 0}, {1, 1, 0}, {3, 1, 1}, {1, 1, 1},
        {2, 2, 2}, {2, 3, 1}, {1, 2, 3}, {3, 3, 2},
    },
    /* 1: Pepto (RGB222) */
    {
        {0, 0, 0}, {3, 3, 3}, {1, 0, 0}, {1, 2, 2},
        {1, 1, 2}, {1, 2, 1}, {0, 0, 1}, {2, 3, 1},
        {1, 1, 0}, {1, 0, 0}, {2, 1, 1}, {1, 1, 1},
        {1, 1, 1}, {2, 3, 2}, {1, 1, 2}, {2, 2, 2},
    },
    /* 2: VICE (RGB222) */
    {
        {0, 0, 0}, {3, 3, 3}, {2, 0, 0}, {0, 3, 3},
        {3, 1, 3}, {0, 3, 1}, {0, 0, 2}, {3, 3, 1},
        {3, 2, 1}, {1, 1, 0}, {3, 1, 1}, {1, 1, 1},
        {2, 2, 2}, {2, 3, 1}, {0, 2, 3}, {2, 2, 2},
    },
    /* 3: Green CRT (RGB222, crisp OSD contrast) */
    {
        {0, 0, 0}, {1, 3, 1}, {0, 1, 0}, {1, 2, 1},
        {0, 1, 0}, {0, 2, 0}, {0, 1, 0}, {2, 3, 1},
        {0, 2, 0}, {0, 1, 0}, {0, 2, 0}, {0, 1, 0},
        {0, 2, 0}, {0, 3, 0}, {1, 2, 1}, {1, 2, 0},
    },
    /* 4: Amber CRT (RGB222, crisp OSD contrast) */
    {
        {0, 0, 0}, {3, 3, 1}, {1, 1, 0}, {3, 2, 0},
        {2, 1, 0}, {2, 1, 0}, {1, 0, 0}, {3, 3, 1},
        {2, 1, 0}, {1, 0, 0}, {2, 1, 0}, {1, 1, 0},
        {2, 1, 0}, {3, 2, 0}, {2, 1, 0}, {3, 2, 0},
    },
};

static inline void c64_palette_get_rgb222(uint8_t palId, uint8_t colorIdx, uint8_t * r2, uint8_t * g2, uint8_t * b2)
{
    const uint8_t p = (palId < C64_PAL_COUNT) ? palId : static_cast<uint8_t>(C64_PAL_COLODORE);
    const uint8_t c = static_cast<uint8_t>(colorIdx & 0x0Fu);
    if (r2) *r2 = kC64PalettesRGB222[p][c][0];
    if (g2) *g2 = kC64PalettesRGB222[p][c][1];
    if (b2) *b2 = kC64PalettesRGB222[p][c][2];
}

static inline void c64_palette_get_rgb888(uint8_t palId, uint8_t colorIdx, uint8_t * r8, uint8_t * g8, uint8_t * b8)
{
    const uint8_t p = (palId < C64_PAL_COUNT) ? palId : static_cast<uint8_t>(C64_PAL_COLODORE);
    const uint8_t c = static_cast<uint8_t>(colorIdx & 0x0Fu);
    if (r8) *r8 = kC64PalettesRGB888[p][c][0];
    if (g8) *g8 = kC64PalettesRGB888[p][c][1];
    if (b8) *b8 = kC64PalettesRGB888[p][c][2];
}

static inline int16_t c64_scale_audio_sample(int16_t sample, uint8_t volPct, bool muted)
{
    if (muted || volPct == 0u) {
        return 0;
    }
    if (volPct >= 100u) {
        return sample;
    }
    return static_cast<int16_t>((static_cast<int32_t>(sample) * static_cast<int32_t>(volPct)) / 100);
}

#ifdef __cplusplus
}
#endif
