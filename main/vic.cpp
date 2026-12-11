/*
  Copyright Frank Bösing, 2017

  This file is part of Teensy64.

    Teensy64 is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    Teensy64 is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Teensy64.  If not, see <http://www.gnu.org/licenses/>.

    Diese Datei ist Teil von Teensy64.

    Teensy64 ist Freie Software: Sie können es unter den Bedingungen
    der GNU General Public License, wie von der Free Software Foundation,
    Version 3 der Lizenz oder (nach Ihrer Wahl) jeder späteren
    veröffentlichten Version, weiterverbreiten und/oder modifizieren.

    Teensy64 wird in der Hoffnung, dass es nützlich sein wird, aber
    OHNE JEDE GEWÄHRLEISTUNG, bereitgestellt; sogar ohne die implizite
    Gewährleistung der MARKTFÄHIGKEIT oder EIGNUNG FÜR EINEN BESTIMMTEN ZWECK.
    Siehe die GNU General Public License für weitere Details.

    Sie sollten eine Kopie der GNU General Public License zusammen mit diesem
    Programm erhalten haben. Wenn nicht, siehe <http://www.gnu.org/licenses/>.

*/

/*
  TODOs:
  - Fix Bugs..
  - FLD  - (OK 08/17) test this more..
  - Sprite Stretching (requires "MOBcounter")
  - BA Signal -> CPU
  - xFLI
  - ...
  - DMA Delay (?) - needs partial rewrite (idle - > badline in middle of line. Is the 3.6 fast enough??)
  - optimize more
*/


#include "Teensy64.h"
#include "vic.h"
#include "esp_attr.h"
#include <string.h>
#include <math.h>
#include <stdlib.h>

#define min(a, b) (((a) < (b)) ? (a) : (b))
#define max(a, b) (((a) > (b)) ? (a) : (b)) 

static const uint16_t palette[16] = {
  0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
};

#define BORDER      	        0
#define SCREEN_HEIGHT         (200+2*BORDER)
#define SCREEN_WIDTH          320
#define LINE_MEM_WIDTH        320
#define FIRSTDISPLAYLINE      (  51 - BORDER )
#define LASTDISPLAYLINE       ( 250 + BORDER )
#define BORDER_LEFT           0
#define BORDER_RIGHT          0

typedef uint8_t tpixel;

#define MAXCYCLESSPRITES0_2       3
#define MAXCYCLESSPRITES3_7       5
#define MAXCYCLESSPRITES    (MAXCYCLESSPRITES0_2 + MAXCYCLESSPRITES3_7)


/*****************************************************************************************************/
/*****************************************************************************************************/
/*****************************************************************************************************/

void IRAM_ATTR fastFillLine(tpixel * p, const tpixel * pe, const uint16_t col, uint16_t * spl);
void IRAM_ATTR fastFillLineNoSprites(tpixel * p, const tpixel * pe, const uint16_t col);

static inline __attribute__((always_inline)) bool vic_begin_line(const uint16_t vc) {
  const bool isBadline = (!cpu.vic.idle && cpu.vic.badline);
  if (isBadline) {
    if (__builtin_expect(vc <= 984, 1)) {
      memcpy(cpu.vic.lineMemChr, &cpu.RAM[cpu.vic.videomatrix + vc], 40);
      memcpy(cpu.vic.lineMemCol, &cpu.vic.COLORRAM[vc], 40);
    } else {
      for (int i = 0; i < 40; ++i) {
        const uint16_t idx = (vc + i) & 0x3FFu;
        cpu.vic.lineMemChr[i] = cpu.RAM[cpu.vic.videomatrix + idx];
        cpu.vic.lineMemCol[i] = cpu.vic.COLORRAM[idx];
      }
    }
    cia_clockt(40);
  }
  return isBadline;
}

static inline __attribute__((always_inline)) void vic_end_line(const bool isBadline, const uint8_t x) {
  if (!isBadline && x < 40) {
    cpu_clock(40 - x);
  }
}

static const uint32_t DRAM_ATTR kNibbleMask[16] = {
  0x00000000u, 0xFF000000u, 0x00FF0000u, 0xFFFF0000u,
  0x0000FF00u, 0xFF00FF00u, 0x00FFFF00u, 0xFFFFFF00u,
  0x000000FFu, 0xFF0000FFu, 0x00FF00FFu, 0xFFFF00FFu,
  0x0000FFFFu, 0xFF00FFFFu, 0x00FFFFFFu, 0xFFFFFFFFu,
};

static inline __attribute__((always_inline)) bool vic_spl_span_empty(
    const uint16_t * spl, const uint16_t * splMin, const uint16_t * splMax) {
  if ((spl + 8 <= splMin) || (spl >= splMax)) {
    return true;
  }
  if ((reinterpret_cast<uintptr_t>(spl) & 3u) == 0) {
    const uint32_t * s32 = reinterpret_cast<const uint32_t *>(spl);
    return (s32[0] | s32[1] | s32[2] | s32[3]) == 0;
  }
  return ((spl[0] | spl[1] | spl[2] | spl[3] | spl[4] | spl[5] | spl[6] | spl[7]) == 0);
}

static inline __attribute__((always_inline)) void emit_8px_1bpp(
    tpixel * &p, const uint8_t chr, const uint8_t fg, const uint8_t bg) {
  const uint32_t bg32  = (uint32_t)bg * 0x01010101u;
  const uint32_t xor32 = (uint32_t)(fg ^ bg) * 0x01010101u;
  const uint32_t w0    = bg32 ^ (xor32 & kNibbleMask[chr >> 4]);
  const uint32_t w1    = bg32 ^ (xor32 & kNibbleMask[chr & 0x0Fu]);
  if ((reinterpret_cast<uintptr_t>(p) & 3u) == 0) {
    uint32_t * d32 = reinterpret_cast<uint32_t *>(p);
    d32[0] = w0;
    d32[1] = w1;
  } else {
    memcpy(p, &w0, 4);
    memcpy(p + 4, &w1, 4);
  }
  p += 8;
}

static inline __attribute__((always_inline)) void emit_8px_1bpp_partial(
    tpixel * &p, const tpixel * pe, const uint8_t chr, const uint8_t fg, const uint8_t bg) {
  *p++ = (chr & 0x80u) ? fg : bg; if (p >= pe) return;
  *p++ = (chr & 0x40u) ? fg : bg; if (p >= pe) return;
  *p++ = (chr & 0x20u) ? fg : bg; if (p >= pe) return;
  *p++ = (chr & 0x10u) ? fg : bg; if (p >= pe) return;
  *p++ = (chr & 0x08u) ? fg : bg; if (p >= pe) return;
  *p++ = (chr & 0x04u) ? fg : bg; if (p >= pe) return;
  *p++ = (chr & 0x02u) ? fg : bg; if (p >= pe) return;
  *p++ = (chr & 0x01u) ? fg : bg;
}

static inline __attribute__((always_inline)) void emit_8px_mc(
    tpixel * &p, const uint8_t chr, const uint8_t mc[4]) {
  const uint32_t p0 = (uint32_t)mc[(chr >> 6) & 0x03u] * 0x0101u;
  const uint32_t p1 = (uint32_t)mc[(chr >> 4) & 0x03u] * 0x0101u;
  const uint32_t p2 = (uint32_t)mc[(chr >> 2) & 0x03u] * 0x0101u;
  const uint32_t p3 = (uint32_t)mc[ chr       & 0x03u] * 0x0101u;
  const uint32_t w0 = p0 | (p1 << 16);
  const uint32_t w1 = p2 | (p3 << 16);
  if ((reinterpret_cast<uintptr_t>(p) & 3u) == 0) {
    uint32_t * d32 = reinterpret_cast<uint32_t *>(p);
    d32[0] = w0;
    d32[1] = w1;
  } else {
    memcpy(p, &w0, 4);
    memcpy(p + 4, &w1, 4);
  }
  p += 8;
}

static inline __attribute__((always_inline)) void emit_8px_mc_partial(
    tpixel * &p, const tpixel * pe, const uint8_t chr, const uint8_t mc[4]) {
  uint8_t px;
  px = mc[(chr >> 6) & 0x03u]; *p++ = px; if (p >= pe) return; *p++ = px; if (p >= pe) return;
  px = mc[(chr >> 4) & 0x03u]; *p++ = px; if (p >= pe) return; *p++ = px; if (p >= pe) return;
  px = mc[(chr >> 2) & 0x03u]; *p++ = px; if (p >= pe) return; *p++ = px; if (p >= pe) return;
  px = mc[ chr       & 0x03u]; *p++ = px; if (p >= pe) return; *p++ = px;
}


/*****************************************************************************************************/
/*****************************************************************************************************/
/*****************************************************************************************************/

#define SPRITENUM(data) (((data) >> 8) & 0xFF)
#define CHARSETPTR() cpu.vic.charsetPtr = cpu.vic.charsetPtrBase + cpu.vic.rc;
#define CYCLES(x) {if (cpu.vic.badline) {cia_clockt(x);} else {cpu_clock(x);} }

#define BADLINE(x) {if (cpu.vic.badline) { \
      cpu.vic.lineMemChr[x] = cpu.RAM[cpu.vic.videomatrix + vc + x]; \
	  cpu.vic.lineMemCol[x] = cpu.vic.COLORRAM[vc + x]; \
	  cia1_clock(1); \
	  cia2_clock(1); \
    } else { \
      cpu_clock(1); \
    } \
  };

#define SPRITEORFIXEDCOLOR() \
  sprite = *spl++; \
  if (sprite) { \
    *p++ = (tpixel)(sprite & 0x0f); \
  } else { \
    *p++ = col; \
  }


#if 0
#define PRINTOVERFLOW   \
  if (p>pe) { \
    Serial.print("VIC overflow Mode "); \
    Serial.println(mode); \
  }

#define PRINTOVERFLOWS  \
  if (p>pe) { \
    Serial.print("VIC overflow (Sprite) Mode ");  \
    Serial.println(mode); \
  }
#else
#define PRINTOVERFLOW
#define PRINTOVERFLOWS
#endif

/*****************************************************************************************************/
void IRAM_ATTR mode0 (tpixel *p, const tpixel *pe, uint16_t *spl, const uint16_t vc) {
  // Standard-Textmodus(ECM/BMM/MCM=0/0/0)
  uint8_t chr, pixel;
  uint8_t fgcol;
  const uint8_t bgcol = (uint8_t)cpu.vic.B0C;
  uint8_t x = 0;

  CHARSETPTR();
  const bool isBadline = vic_begin_line(vc);

  if (cpu.vic.lineHasSprites) {
    const uint16_t * const splMin = &cpu.vic.spriteLine[cpu.vic.spriteMinX];
    const uint16_t * const splMax = &cpu.vic.spriteLine[cpu.vic.spriteMaxX];

    do {
      if (!isBadline) cpu_clock_1();

      chr = cpu.vic.charsetPtr[cpu.vic.lineMemChr[x] * 8];
      fgcol = cpu.vic.lineMemCol[x] & 0x0f;
      x++;

      if ((pe - p) >= 8 && vic_spl_span_empty(spl, splMin, splMax)) {
        emit_8px_1bpp(p, chr, fgcol, bgcol);
        spl += 8;
      } else {
        unsigned m = min(8, pe - p);
        for (unsigned i = 0; i < m; i++) {
          int sprite = *spl++;

          if (sprite) {     // Sprite: Ja
            int spritenum = SPRITENUM(sprite);
            int spritepixel = sprite & 0x0f;

            if (sprite & 0x0010) {   // Sprite: Hinter Text  MDP = 1
              if (chr & 0x80) {
                cpu.vic.fgcollision |= spritenum;
                pixel = fgcol;
              } else {
                pixel = spritepixel;
              }
            } else {            // Sprite: Vor Text //MDP = 0
              if (chr & 0x80) cpu.vic.fgcollision |= spritenum;
              pixel = spritepixel;
            }
          } else {            // Kein Sprite
            pixel = (chr & 0x80) ? fgcol : bgcol;
          }

          *p++ = pixel;
          chr = chr << 1;
        }
      }
    } while (p < pe);
    PRINTOVERFLOWS
  } else { //Keine Sprites
    const uint8_t * const cset = cpu.vic.charsetPtr;
    const uint8_t * const lmChr = cpu.vic.lineMemChr;
    const uint8_t * const lmCol = cpu.vic.lineMemCol;

    while (p < pe - 8) {
      if (!isBadline) cpu_clock_1();
      chr = cset[lmChr[x] * 8];
      fgcol = lmCol[x] & 0x0f;
      x++;
      emit_8px_1bpp(p, chr, fgcol, bgcol);
    }

    while (p < pe) {
      if (!isBadline) cpu_clock_1();
      chr = cset[lmChr[x] * 8];
      fgcol = lmCol[x] & 0x0f;
      x++;
      emit_8px_1bpp_partial(p, pe, chr, fgcol, bgcol);
    }
    PRINTOVERFLOW
  }
  vic_end_line(isBadline, x);
};

/*****************************************************************************************************/
void IRAM_ATTR mode1 (tpixel *p, const tpixel *pe, uint16_t *spl, const uint16_t vc) {
  // Multicolor-Textmodus (ECM/BMM/MCM=0/0/1)
  uint8_t fgcol, pixel;
  uint8_t colors[4];
  uint8_t chr;
  uint8_t x = 0;

  CHARSETPTR();
  const bool isBadline = vic_begin_line(vc);
  colors[0] = (uint8_t)cpu.vic.B0C;

  if (cpu.vic.lineHasSprites) {
    const uint16_t * const splMin = &cpu.vic.spriteLine[cpu.vic.spriteMinX];
    const uint16_t * const splMax = &cpu.vic.spriteLine[cpu.vic.spriteMaxX];

    do {
      if (cpu.vic.idle) {
        cpu_clock_1();
        fgcol = colors[1] = colors[2] = colors[3] = 0;
        chr = cpu.RAM[cpu.vic.bank + 0x3fff];
      } else {
        if (!isBadline) cpu_clock_1();
        fgcol = cpu.vic.lineMemCol[x] & 0x0f;
        colors[1] = cpu.vic.R[0x22] & 0x0f;
        colors[2] = cpu.vic.R[0x23] & 0x0f;
        colors[3] = fgcol & 0x07;
        chr = cpu.vic.charsetPtr[cpu.vic.lineMemChr[x] * 8];
      }

      x++;

      if ((fgcol & 0x08) == 0) { //Zeichen ist HIRES
        if ((pe - p) >= 8 && vic_spl_span_empty(spl, splMin, splMax)) {
          emit_8px_1bpp(p, chr, colors[3], colors[0]);
          spl += 8;
        } else {
          unsigned m = min(8, pe - p);
          for (unsigned i = 0; i < m; i++) {
            int sprite = *spl++;

            if (sprite) {     // Sprite: Ja
              int spritenum = SPRITENUM(sprite);
              pixel = sprite & 0x0f; //Hintergrundgrafik
              if (sprite & 0x0010) {   // MDP = 1
                if (chr & 0x80) { //Vordergrundpixel ist gesetzt
                  cpu.vic.fgcollision |= spritenum;
                  pixel = colors[3];
                }
              } else {            // MDP = 0
                if (chr & 0x80) cpu.vic.fgcollision |= spritenum; //Vordergrundpixel ist gesetzt
              }
            } else {            // Kein Sprite
              pixel = (chr & 0x80) ? colors[3] : colors[0];
            }

            *p++ = pixel;
            chr = chr << 1;
          }
        }
      } else { //Zeichen ist MULTICOLOR
        if ((pe - p) >= 8 && vic_spl_span_empty(spl, splMin, splMax)) {
          emit_8px_mc(p, chr, colors);
          spl += 8;
        } else {
          for (unsigned i = 0; i < 4; i++) {
            if (p >= pe) break;
            int c = (chr >> 6) & 0x03;
            chr = chr << 2;

            int sprite = *spl++;
            if (sprite) {    // Sprite: Ja
              int spritenum = SPRITENUM(sprite);
              pixel = sprite & 0x0f; //Hintergrundgrafik
              if (sprite & 0x0010) {  // MDP = 1
                if (c & 0x02) {  //Vordergrundpixel ist gesetzt (10/11)
                  cpu.vic.fgcollision |= spritenum;
                  pixel = colors[c];
                }
              } else {          // MDP = 0
                if (c & 0x02) cpu.vic.fgcollision |= spritenum; //Vordergrundpixel ist gesetzt
              }
            } else { // Kein Sprite
              pixel = colors[c];
            }
            *p++ = pixel;
            if (p >= pe) break;

            sprite = *spl++;
            if (sprite) {    // Sprite: Ja
              int spritenum = SPRITENUM(sprite);
              pixel = sprite & 0x0f; //Hintergrundgrafik
              if (sprite & 0x0010) {  // MDP = 1
                if (c & 0x02) { //Vordergrundpixel ist gesetzt (10/11)
                  cpu.vic.fgcollision |= spritenum;
                  pixel = colors[c];
                }
              } else {          // MDP = 0
                if (c & 0x02) cpu.vic.fgcollision |= spritenum; //Vordergrundpixel ist gesetzt
              }
            } else { // Kein Sprite
              pixel = colors[c];
            }
            *p++ = pixel;
          }
        }
      }
    } while (p < pe);
    PRINTOVERFLOWS
  } else { //Keine Sprites
    while (p < pe - 8) {
      int c;
      if (cpu.vic.idle) {
        cpu_clock_1();
        c = colors[1] = colors[2] = colors[3] = 0;
        chr = cpu.RAM[cpu.vic.bank + 0x3fff];
      } else {
        if (!isBadline) cpu_clock_1();
        colors[1] = cpu.vic.R[0x22] & 0x0f;
        colors[2] = cpu.vic.R[0x23] & 0x0f;
        chr = cpu.vic.charsetPtr[cpu.vic.lineMemChr[x] * 8];
        c = cpu.vic.lineMemCol[x] & 0x0f;
      }
      x++;

      if ((c & 0x08) == 0) { //Zeichen ist HIRES
        emit_8px_1bpp(p, chr, c & 0x07, colors[0]);
      } else { //Zeichen ist MULTICOLOR
        colors[3] = c & 0x07;
        emit_8px_mc(p, chr, colors);
      }
    }

    while (p < pe) {
      int c;
      if (cpu.vic.idle) {
        cpu_clock_1();
        c = colors[1] = colors[2] = colors[3] = 0;
        chr = cpu.RAM[cpu.vic.bank + 0x3fff];
      } else {
        if (!isBadline) cpu_clock_1();
        colors[1] = cpu.vic.R[0x22] & 0x0f;
        colors[2] = cpu.vic.R[0x23] & 0x0f;
        chr = cpu.vic.charsetPtr[cpu.vic.lineMemChr[x] * 8];
        c = cpu.vic.lineMemCol[x] & 0x0f;
      }
      x++;

      if ((c & 0x08) == 0) { //Zeichen ist HIRES
        emit_8px_1bpp_partial(p, pe, chr, c & 0x07, colors[0]);
      } else { //Zeichen ist MULTICOLOR
        colors[3] = c & 0x07;
        emit_8px_mc_partial(p, pe, chr, colors);
      }
    }
    PRINTOVERFLOW
  }
  vic_end_line(isBadline, x);
}

/*****************************************************************************************************/
void IRAM_ATTR mode2 (tpixel *p, const tpixel *pe, uint16_t *spl, const uint16_t vc) {
  // Standard-Bitmap-Modus (ECM / BMM / MCM = 0/1/0) ("HIRES")
  uint8_t chr, pixel;
  uint8_t fgcol, bgcol;
  uint8_t x = 0;
  uint8_t * bP = cpu.vic.bitmapPtr + vc * 8 + cpu.vic.rc;
  const bool isBadline = vic_begin_line(vc);

  if (cpu.vic.lineHasSprites) {
    const uint16_t * const splMin = &cpu.vic.spriteLine[cpu.vic.spriteMinX];
    const uint16_t * const splMax = &cpu.vic.spriteLine[cpu.vic.spriteMaxX];

    do {
      if (!isBadline) cpu_clock_1();

      uint8_t t = cpu.vic.lineMemChr[x];
      fgcol = t >> 4;
      bgcol = t & 0x0f;
      chr = bP[x * 8];
      x++;

      if ((pe - p) >= 8 && vic_spl_span_empty(spl, splMin, splMax)) {
        emit_8px_1bpp(p, chr, fgcol, bgcol);
        spl += 8;
      } else {
        unsigned m = min(8, pe - p);
        for (unsigned i = 0; i < m; i++) {
          int sprite = *spl++;

          if (sprite) {     // Sprite: Ja
            int spritenum = SPRITENUM(sprite);
            pixel = sprite & 0x0f; //Hintergrundgrafik
            if (sprite & 0x0010) {   // MDP = 1
              if (chr & 0x80) { //Vordergrundpixel ist gesetzt
                cpu.vic.fgcollision |= spritenum;
                pixel = fgcol;
              }
            } else {            // MDP = 0
              if (chr & 0x80) cpu.vic.fgcollision |= spritenum; //Vordergrundpixel ist gesetzt
            }
          } else {            // Kein Sprite
            pixel = (chr & 0x80) ? fgcol : bgcol;
          }

          *p++ = pixel;
          chr = chr << 1;
        }
      }
    } while (p < pe);
    PRINTOVERFLOWS
  } else { //Keine Sprites
    while (p < pe - 8) {
      if (!isBadline) cpu_clock_1();
      uint8_t t = cpu.vic.lineMemChr[x];
      fgcol = t >> 4;
      bgcol = t & 0x0f;
      chr = bP[x * 8];
      x++;
      emit_8px_1bpp(p, chr, fgcol, bgcol);
    }
    while (p < pe) {
      if (!isBadline) cpu_clock_1();
      uint8_t t = cpu.vic.lineMemChr[x];
      fgcol = t >> 4;
      bgcol = t & 0x0f;
      chr = bP[x * 8];
      x++;
      emit_8px_1bpp_partial(p, pe, chr, fgcol, bgcol);
    }
    PRINTOVERFLOW
  }
  vic_end_line(isBadline, x);
}
/*****************************************************************************************************/
void IRAM_ATTR mode3 (tpixel *p, const tpixel *pe, uint16_t *spl, const uint16_t vc) {
  // Multicolor-Bitmap-Modus (ECM/BMM/MCM=0/1/1)
  uint8_t * bP = cpu.vic.bitmapPtr + vc * 8 + cpu.vic.rc;
  uint8_t colors[4];
  uint8_t pixel;
  uint8_t chr, x = 0;
  const bool isBadline = vic_begin_line(vc);
  colors[0] = (uint8_t)cpu.vic.B0C;

  if (cpu.vic.lineHasSprites) {
    const uint16_t * const splMin = &cpu.vic.spriteLine[cpu.vic.spriteMinX];
    const uint16_t * const splMax = &cpu.vic.spriteLine[cpu.vic.spriteMaxX];

    do {
      if (cpu.vic.idle) {
        cpu_clock_1();
        colors[1] = colors[2] = colors[3] = 0;
        chr = cpu.RAM[cpu.vic.bank + 0x3fff];
      } else {
        if (!isBadline) cpu_clock_1();
        uint8_t t = cpu.vic.lineMemChr[x];
        colors[1] = t >> 4;//10
        colors[2] = t & 0x0f; //01
        colors[3] = cpu.vic.lineMemCol[x] & 0x0f;
        chr = bP[x * 8];
      }

      x++;

      if ((pe - p) >= 8 && vic_spl_span_empty(spl, splMin, splMax)) {
        emit_8px_mc(p, chr, colors);
        spl += 8;
      } else {
        for (unsigned i = 0; i < 4; i++) {
          if (p >= pe) break;
          uint32_t c = (chr >> 6) & 0x03;
          chr = chr << 2;

          int sprite = *spl++;
          if (sprite) {    // Sprite: Ja
            int spritenum = SPRITENUM(sprite);
            pixel = sprite & 0x0f; //Hintergrundgrafik
            if (sprite & 0x0010) {  // MDP = 1
              if (c & 0x02) {  //Vordergrundpixel ist gesetzt
                cpu.vic.fgcollision |= spritenum;
                pixel = colors[c];
              }
            } else {          // MDP = 0
              if (c & 0x02) cpu.vic.fgcollision |= spritenum; //Vordergundpixel ist gesetzt
            }
          } else { // Kein Sprite
            pixel = colors[c];
          }
          *p++ = pixel;
          if (p >= pe) break;

          sprite = *spl++;
          if (sprite) {    // Sprite: Ja
            int spritenum = SPRITENUM(sprite);
            pixel = sprite & 0x0f; //Hintergrundgrafik
            if (sprite & 0x0010) {  // MDP = 1
              if (c & 0x02) {  //Vordergrundpixel ist gesetzt
                cpu.vic.fgcollision |= spritenum;
                pixel = colors[c];
              }
            } else {          // MDP = 0
              if (c & 0x02) cpu.vic.fgcollision |= spritenum; //Vordergundpixel ist gesetzt
            }
          } else { // Kein Sprite
            pixel = colors[c];
          }
          *p++ = pixel;
        }
      }
    } while (p < pe);
    PRINTOVERFLOWS
  } else { //Keine Sprites
    while (p < pe - 8) {
      if (cpu.vic.idle) {
        cpu_clock_1();
        colors[1] = colors[2] = colors[3] = 0;
        chr = cpu.RAM[cpu.vic.bank + 0x3fff];
      } else {
        if (!isBadline) cpu_clock_1();
        uint8_t t = cpu.vic.lineMemChr[x];
        colors[1] = t >> 4;//10
        colors[2] = t & 0x0f; //01
        colors[3] = cpu.vic.lineMemCol[x] & 0x0f;
        chr = bP[x * 8];
      }
      x++;
      emit_8px_mc(p, chr, colors);
    }
    while (p < pe) {
      if (cpu.vic.idle) {
        cpu_clock_1();
        colors[1] = colors[2] = colors[3] = 0;
        chr = cpu.RAM[cpu.vic.bank + 0x3fff];
      } else {
        if (!isBadline) cpu_clock_1();
        uint8_t t = cpu.vic.lineMemChr[x];
        colors[1] = t >> 4;//10
        colors[2] = t & 0x0f; //01
        colors[3] = cpu.vic.lineMemCol[x] & 0x0f;
        chr = bP[x * 8];
      }
      x++;
      emit_8px_mc_partial(p, pe, chr, colors);
    }
    PRINTOVERFLOW
  }
  vic_end_line(isBadline, x);
}
/*****************************************************************************************************/
void IRAM_ATTR mode4 (tpixel *p, const tpixel *pe, uint16_t *spl, const uint16_t vc) {
  //ECM-Textmodus (ECM/BMM/MCM=1/0/0)
  uint8_t chr, pixel;
  uint8_t fgcol, bgcol;
  uint8_t x = 0;

  CHARSETPTR();
  const bool isBadline = vic_begin_line(vc);

  if (cpu.vic.lineHasSprites) {
    const uint16_t * const splMin = &cpu.vic.spriteLine[cpu.vic.spriteMinX];
    const uint16_t * const splMax = &cpu.vic.spriteLine[cpu.vic.spriteMaxX];

    do {
      if (!isBadline) cpu_clock_1();

      uint32_t td = cpu.vic.lineMemChr[x];
      bgcol = cpu.vic.R[0x21 + ((td >> 6) & 0x03)] & 0x0f;
      chr = cpu.vic.charsetPtr[(td & 0x3f) * 8];
      fgcol = cpu.vic.lineMemCol[x] & 0x0f;
      x++;

      if ((pe - p) >= 8 && vic_spl_span_empty(spl, splMin, splMax)) {
        emit_8px_1bpp(p, chr, fgcol, bgcol);
        spl += 8;
      } else {
        unsigned m = min(8, pe - p);
        for (unsigned i = 0; i < m; i++) {
          int sprite = *spl++;

          if (sprite) {     // Sprite: Ja
            int spritenum = SPRITENUM(sprite);
            if (sprite & 0x0010) {   // Sprite: Hinter Text
              if (chr & 0x80) {
                cpu.vic.fgcollision |= spritenum;
                pixel = fgcol;
              } else pixel = sprite & 0x0f;
            } else {              // Sprite: Vor Text
              if (chr & 0x80) cpu.vic.fgcollision |= spritenum;
              pixel = sprite & 0x0f;
            }
          } else {                // Kein Sprite
            pixel = (chr & 0x80) ? fgcol : bgcol;
          }

          chr = chr << 1;
          *p++ = pixel;
        }
      }
    } while (p < pe);
    PRINTOVERFLOWS
  } else { //Keine Sprites
    const uint8_t * const cset = cpu.vic.charsetPtr;
    const uint8_t * const lmChr = cpu.vic.lineMemChr;
    const uint8_t * const lmCol = cpu.vic.lineMemCol;

    while (p < pe - 8) {
      if (!isBadline) cpu_clock_1();
      uint32_t td = lmChr[x];
      bgcol = cpu.vic.R[0x21 + ((td >> 6) & 0x03)] & 0x0f;
      chr = cset[(td & 0x3f) * 8];
      fgcol = lmCol[x] & 0x0f;
      x++;
      emit_8px_1bpp(p, chr, fgcol, bgcol);
    }
    while (p < pe) {
      if (!isBadline) cpu_clock_1();
      uint32_t td = lmChr[x];
      bgcol = cpu.vic.R[0x21 + ((td >> 6) & 0x03)] & 0x0f;
      chr = cset[(td & 0x3f) * 8];
      fgcol = lmCol[x] & 0x0f;
      x++;
      emit_8px_1bpp_partial(p, pe, chr, fgcol, bgcol);
    }
    PRINTOVERFLOW
  }
  vic_end_line(isBadline, x);
}

/*****************************************************************************************************/
/* Ungültige Modi ************************************************************************************/
/*****************************************************************************************************/

void mode5 (tpixel *p, const tpixel *pe, uint16_t *spl, const uint16_t vc) {
  /*
    Ungültiger Textmodus (ECM/BMM/MCM=1/0/1)

    Das gleichzeitige Setzen der ECM- und MCM-Bits wählt keinen der
    "offiziellen" Grafikmodi des VIC, sondern erzeugt nur schwarze Pixel.
    Nichtsdestotrotz erzeugt der Grafikdatensequenzer auch in diesem Modus
    intern gültige Grafikdaten, die die Spritekollisionserkennung triggern
    können. Über den Umweg der Spritekollisionen kann man die erzeugten Daten
    auch auslesen (sehen kann man nichts, das Bild ist schwarz). Man kann so
    allerdings nur Vordergrund- und Hintergrundpixel unterscheiden, die
    Farbinformation läßt sich aus den Spritekollisionen nicht gewinnen.

    Die erzeugte Grafik entspricht der des Multicolor-Textmodus, allerdings ist
    der Zeichenvorrat genau wie im ECM-Modus auf 64 Zeichen eingeschränkt.
  */
  CHARSETPTR();

  uint8_t chr, pixel;
  uint16_t fgcol;
  uint8_t x = 0;

  if (cpu.vic.lineHasSprites) {

    do {

      BADLINE(x);

      chr = cpu.vic.charsetPtr[(cpu.vic.lineMemChr[x] & 0x3F) * 8];
      fgcol = cpu.vic.lineMemCol[x];

      x++;

      if ((fgcol & 0x08) == 0) { //Zeichen ist HIRES

        unsigned m = min(8, pe - p);
        for (unsigned i = 0; i < m; i++) {

          int sprite = *spl;
		  *spl++ = 0;

          if (sprite) {     // Sprite: Ja

            /*
              Sprite-Prioritäten (Anzeige)
              MDP = 1: Grafikhintergrund, Sprite, Vordergrund
              MDP = 0: Grafikhintergrund, Vordergrund, Sprite

              Kollision:
              Eine Kollision zwischen Sprites und anderen Grafikdaten wird erkannt,
              sobald beim Bildaufbau ein nicht transparentes Spritepixel und ein Vordergrundpixel ausgegeben wird.

            */
            int spritenum = SPRITENUM(sprite);
            pixel = sprite & 0x0f; //Hintergrundgrafik

            if (sprite & 0x0010) {   // MDP = 1
              if (chr & 0x80) { //Vordergrundpixel ist gesetzt
                cpu.vic.fgcollision |= spritenum;
                pixel = 0;
              }
            } else {            // MDP = 0
              if (chr & 0x80) cpu.vic.fgcollision |= spritenum; //Vordergrundpixel ist gesetzt
            }

          } else {            // Kein Sprite
            pixel = 0;
          }

          *p++ = cpu.vic.palette[pixel];

          chr = chr << 1;
        }

      } else {//Zeichen ist MULTICOLOR

        for (unsigned i = 0; i < 4; i++) {
          if (p >= pe) break;

          chr = chr << 2;

          int sprite = *spl;
		  *spl++ = 0;

          if (sprite) {    // Sprite: Ja
            int spritenum = SPRITENUM(sprite);
            pixel = sprite & 0x0f; //Hintergrundgrafik
            if (sprite & 0x0010) {  // MDP = 1

              if (chr & 0x80) {  //Vordergrundpixel ist gesetzt
                cpu.vic.fgcollision |= spritenum;
                pixel = 0;
              }
            } else {          // MDP = 0
              if (chr & 0x80) cpu.vic.fgcollision |= spritenum; //Vordergrundpixel ist gesetzt
            }

          } else { // Kein Sprite
            pixel = 0;

          }
          *p++ = cpu.vic.palette[pixel];
          if (p >= pe) break;

          sprite = *spl;
		  *spl++ = 0;
          //Das gleiche nochmal für das nächste Pixel
          if (sprite) {    // Sprite: Ja
            int spritenum = SPRITENUM(sprite);
            pixel = sprite & 0x0f; //Hintergrundgrafik
            if (sprite & 0x0010) {  // MDP = 1
              if (chr & 0x80) { //Vordergrundpixel ist gesetzt
                cpu.vic.fgcollision |= spritenum;
                pixel = 0;
              }
            } else {          // MDP = 0
              if (chr & 0x80) cpu.vic.fgcollision |= spritenum; //Vordergrundpixel ist gesetzt
            }
          } else { // Kein Sprite
            pixel = 0;
          }
          *p++ = cpu.vic.palette[pixel];

        }

      }

    } while (p < pe);
    PRINTOVERFLOWS

  } else { //Keine Sprites
    //Farbe immer schwarz
    const uint16_t bgcol = palette[0];
    while (p < pe - 8) {

      BADLINE(x);
      x++;
      *p++ = bgcol; *p++ = bgcol;
      *p++ = bgcol; *p++ = bgcol;
      *p++ = bgcol; *p++ = bgcol;
      *p++ = bgcol; *p++ = bgcol;

    };
    while (p < pe) {

      BADLINE(x);
      x++;
      *p++ = bgcol; if (p >= pe) break; *p++ = bgcol; if (p >= pe) break;
      *p++ = bgcol; if (p >= pe) break; *p++ = bgcol; if (p >= pe) break;
      *p++ = bgcol; if (p >= pe) break; *p++ = bgcol; if (p >= pe) break;
      *p++ = bgcol; if (p >= pe) break; *p++ = bgcol;

    };
    PRINTOVERFLOW
  }
  while (x<40) {BADLINE(x); x++;}
}
/*****************************************************************************************************/
void mode6 (tpixel *p, const tpixel *pe, uint16_t *spl, const uint16_t vc) {
  /*
    Ungültiger Bitmap-Modus 1 (ECM/BMM/MCM=1/1/0)

    Dieser Modus erzeugt nur ebenfalls nur ein schwarzes Bild, die Pixel lassen
    sich allerdings auch hier mit dem Spritekollisionstrick auslesen.

    Der Aufbau der Grafik ist im Prinzip wie im Standard-Bitmap-Modus, aber die
    Bits 9 und 10 der g-Adressen sind wegen dem gesetzten ECM-Bit immer Null,
    entsprechend besteht auch die Grafik - grob gesagt - aus vier
    "Abschnitten", die jeweils viermal wiederholt dargestellt werden.

  */

  uint8_t chr, pixel;
  uint8_t x = 0;
  uint8_t * bP = cpu.vic.bitmapPtr + vc * 8 + cpu.vic.rc;

  if (cpu.vic.lineHasSprites) {

    do {

      BADLINE(x);

      chr = bP[x * 8];

      x++;

      unsigned m = min(8, pe - p);
      for (unsigned i = 0; i < m; i++) {

        int sprite = *spl;
        *spl++ = 0;

        chr = chr << 1;
        if (sprite) {     // Sprite: Ja
          /*
             Sprite-Prioritäten (Anzeige)
             MDP = 1: Grafikhintergrund, Sprite, Vordergrund
             MDP = 0: Grafikhintergung, Vordergrund, Sprite

             Kollision:
             Eine Kollision zwischen Sprites und anderen Grafikdaten wird erkannt,
             sobald beim Bildaufbau ein nicht transparentes Spritepixel und ein Vordergrundpixel ausgegeben wird.

          */
          int spritenum = SPRITENUM(sprite);
          pixel = sprite & 0x0f; //Hintergrundgrafik
          if (sprite & 0x0010) {   // MDP = 1
            if (chr & 0x80) { //Vordergrundpixel ist gesetzt
              cpu.vic.fgcollision |= spritenum;
              pixel = 0;
            }
          } else {            // MDP = 0
            if (chr & 0x80) cpu.vic.fgcollision |= spritenum; //Vordergrundpixel ist gesetzt
          }

        } else {            // Kein Sprite
          pixel = 0;
        }

        *p++ = cpu.vic.palette[pixel];

      }

    } while (p < pe);
    PRINTOVERFLOWS

  } else { //Keine Sprites
    //Farbe immer schwarz
    const uint16_t bgcol = palette[0];
    while (p < pe - 8) {

      BADLINE(x);
      x++;
      *p++ = bgcol; *p++ = bgcol;
      *p++ = bgcol; *p++ = bgcol;
      *p++ = bgcol; *p++ = bgcol;
      *p++ = bgcol; *p++ = bgcol;

    };
    while (p < pe) {

      BADLINE(x);
      x++;
      *p++ = bgcol; if (p >= pe) break; *p++ = bgcol; if (p >= pe) break;
      *p++ = bgcol; if (p >= pe) break; *p++ = bgcol; if (p >= pe) break;
      *p++ = bgcol; if (p >= pe) break; *p++ = bgcol; if (p >= pe) break;
      *p++ = bgcol; if (p >= pe) break; *p++ = bgcol;

    };
    PRINTOVERFLOW
  }
  while (x<40) {BADLINE(x); x++;}
}
/*****************************************************************************************************/
void mode7 (tpixel *p, const tpixel *pe, uint16_t *spl, const uint16_t vc) {
  /*
    Ungültiger Bitmap-Modus 2 (ECM/BMM/MCM=1/1/1)

    Der letzte ungültige Modus liefert auch ein schwarzes Bild, das sich jedoch
    genauso mit Hilfe der Sprite-Grafik-Kollisionen "abtasten" läßt.

    Der Aufbau der Grafik ist im Prinzip wie im Multicolor-Bitmap-Modus, aber
    die Bits 9 und 10 der g-Adressen sind wegen dem gesetzten ECM-Bit immer
    Null, was sich in der Darstellung genauso wie beim ersten ungültigen
    Bitmap-Modus wiederspiegelt. Die Bitkombination "01" wird wie gewohnt zum
    Hintergrund gezählt.

  */

  uint8_t chr;
  uint8_t x = 0;
  uint16_t pixel;
  uint8_t * bP = cpu.vic.bitmapPtr + vc * 8 + cpu.vic.rc;

  if (cpu.vic.lineHasSprites) {

    do {

      BADLINE(x);

      chr = bP[x * 8];
      x++;

      for (unsigned i = 0; i < 4; i++) {
        if (p >= pe) break;

        chr = chr << 2;

        int sprite = *spl;
		*spl++ = 0;

        if (sprite) {    // Sprite: Ja
          int spritenum = SPRITENUM(sprite);
          pixel = sprite & 0x0f;//Hintergrundgrafik
          if (sprite & 0x0010) {  // MDP = 1

            if (chr & 0x80) {  //Vordergrundpixel ist gesetzt
              cpu.vic.fgcollision |= spritenum;
              pixel = 0;
            }
          } else {          // MDP = 0
            if (chr & 0x80) cpu.vic.fgcollision |= spritenum; //Vordergundpixel ist gesetzt
          }
        } else { // Kein Sprite
          pixel = 0;
        }

        *p++ = cpu.vic.palette[pixel];
        if (p >= pe) break;

        sprite = *spl;
        *spl++ = 0;

        if (sprite) {    // Sprite: Ja
          int spritenum = SPRITENUM(sprite);
          pixel = sprite & 0x0f;//Hintergrundgrafik
          if (sprite & 0x0010) {  // MDP = 1

            if (chr & 0x80) {  //Vordergrundpixel ist gesetzt
              cpu.vic.fgcollision |= spritenum;
              pixel = 0;
            }
          } else {          // MDP = 0
            if (chr & 0x80) cpu.vic.fgcollision |= spritenum; //Vordergundpixel ist gesetzt
          }
        } else { // Kein Sprite
          pixel = 0;
        }

        *p++ = cpu.vic.palette[pixel];

      }

    } while (p < pe);
    PRINTOVERFLOWS

  } else { //Keine Sprites

    const uint16_t bgcol = palette[0];
    while (p < pe - 8) {

      BADLINE(x);
      x++;
      *p++ = bgcol; *p++ = bgcol;
      *p++ = bgcol; *p++ = bgcol;
      *p++ = bgcol; *p++ = bgcol;
      *p++ = bgcol; *p++ = bgcol;

    };
    while (p < pe) {

      BADLINE(x);
      x++;
      *p++ = bgcol; if (p >= pe) break; *p++ = bgcol; if (p >= pe) break;
      *p++ = bgcol; if (p >= pe) break; *p++ = bgcol; if (p >= pe) break;
      *p++ = bgcol; if (p >= pe) break; *p++ = bgcol; if (p >= pe) break;
      *p++ = bgcol; if (p >= pe) break; *p++ = bgcol;

    };
    PRINTOVERFLOW

  }
  while (x<40) {BADLINE(x); x++;}
}
/*****************************************************************************************************/
/*****************************************************************************************************/
/*****************************************************************************************************/

typedef void (*modes_t)( tpixel *p, const tpixel *pe, uint16_t *spl, const uint16_t vc ); //Funktionspointer
const modes_t DRAM_ATTR modes[8] = {mode0, mode1, mode2, mode3, mode4, mode5, mode6, mode7};


static inline __attribute__((always_inline)) void vic_latch_fg_collision(void) {
  if (cpu.vic.fgcollision) {
    if (cpu.vic.MD == 0) {
      cpu.vic.R[0x19] |= 2 | ((cpu.vic.R[0x1a] & 2) << 6);
    }
    cpu.vic.MD |= (uint8_t)cpu.vic.fgcollision;
  }
}

void IRAM_ATTR vic_do(void) {

  uint16_t vc;
  uint16_t xscroll;
  tpixel *pe;
  tpixel *p;
  uint16_t *spl;
  uint8_t mode;

  /*****************************************************************************************************/
  /* Linecounter ***************************************************************************************/
  /*****************************************************************************************************/
  /*
    ?PEEK(678) NTSC =0
    ?PEEK(678) PAL = 1
  */

  if ( cpu.vic.rasterLine >= LINECNT - 1 ) {
    cpu.vic.rasterLine = 0;
    cpu.vic.vcbase = 0;
    cpu.vic.denLatch = 0;
  } else  cpu.vic.rasterLine++;

  int r = cpu.vic.rasterLine;

  if (r == cpu.vic.intRasterLine )//Set Rasterline-Interrupt
    cpu.vic.R[0x19] |= 1 | ((cpu.vic.R[0x1a] & 1) << 7);

  /*****************************************************************************************************/
  /* Badlines ******************************************************************************************/
  /*****************************************************************************************************/
  /*
    Ein Bad-Line-Zustand liegt in einem beliebigen Taktzyklus vor, wenn an der
    negativen Flanke von ø0 zu Beginn des Zyklus RASTER >= $30 und RASTER <=
    $f7 und die unteren drei Bits von RASTER mit YSCROLL übereinstimmen und in
    einem beliebigen Zyklus von Rasterzeile $30 das DEN-Bit gesetzt war.

    (default 3)
    yscroll : POKE 53265, PEEK(53265) AND 248 OR 1:POKE 1024,0
    yscroll : poke 53265, peek(53265) and 248 or 1

    DEN : POKE 53265, PEEK(53265) AND 224 Bildschirm aus

    Die einzige Verwendung von YSCROLL ist der Vergleich mit r in der Badline

  */

  if (r == 0x30 ) cpu.vic.denLatch |= cpu.vic.DEN;

  /* 3.7.2
    2. In der ersten Phase von Zyklus 14 jeder Zeile wird VC mit VCBASE geladen
     (VCBASE->VC) und VMLI gelöscht. Wenn zu diesem Zeitpunkt ein
     Bad-Line-Zustand vorliegt, wird zusätzlich RC auf Null gesetzt.
  */

  vc = cpu.vic.vcbase;

  cpu.vic.badline = (cpu.vic.denLatch && (r >= 0x30) && (r <= 0xf7) && ( (r & 0x07) == cpu.vic.YSCROLL));

  if (cpu.vic.badline) {
    cpu.vic.idle = 0;
    cpu.vic.rc = 0;
  }

  /*****************************************************************************************************/
  /*****************************************************************************************************/
#if 1
  {
    int t = MAXCYCLESSPRITES3_7 - cpu.vic.spriteCycles3_7;
    if (t > 0) cpu_clock(t);
    if (cpu.vic.spriteCycles3_7 > 0) cia_clockt(cpu.vic.spriteCycles3_7);
  }
#endif

   //HBlank:
   cpu_clock(10);

#ifdef ADDITIONALCYCLES
  cpu_clock(ADDITIONALCYCLES);
#endif

  //cpu.vic.videomatrix =  cpu.vic.bank + (unsigned)(cpu.vic.R[0x18] & 0xf0) * 64;

  /* Rand oben /unten **********************************************************************************/
  /*
    RSEL  Höhe des Anzeigefensters  Erste Zeile   Letzte Zeile
    0 24 Textzeilen/192 Pixel 55 ($37)  246 ($f6) = 192 sichtbare Zeilen, der Rest ist Rand oder unsichtbar
    1 25 Textzeilen/200 Pixel 51 ($33)  250 ($fa) = 200 sichtbare Zeilen, der Rest ist Rand oder unsichtbar
  */

  if (cpu.vic.borderFlag) {
    int firstLine = (cpu.vic.RSEL) ? 0x33 : 0x37;
    if ((cpu.vic.DEN) && (r == firstLine)) cpu.vic.borderFlag = false;
  } else {
    int lastLine = (cpu.vic.RSEL) ? 0xfb : 0xf7;
    if (r == lastLine) cpu.vic.borderFlag = true;
  }

  if (r < FIRSTDISPLAYLINE || r > LASTDISPLAYLINE ) {
    if (r >= 0x30 && r < FIRSTDISPLAYLINE && !cpu.vic.idle) {
      cpu.vic.fgcollision = 0;
      const uint8_t xs = cpu.vic.XSCROLL;
      p = c64_bridge_line_buffer(0);
      pe = p + SCREEN_WIDTH;
      spl = &cpu.vic.spriteLine[24 + xs];
      mode = (cpu.vic.ECM << 2) | (cpu.vic.BMM << 1) | cpu.vic.MCM;
      modes[mode](p + xs, pe, spl, vc);
      vc = (vc + 40) & 0x3ff;
      vic_latch_fg_collision();
      cpu_clock(3);
    } else if (r == 0) {
      cpu_clock(CYCLESPERRASTERLINE - 10 - 2 - MAXCYCLESSPRITES - 1); // (minus hblank l + r)
    } else {
      cpu_clock(CYCLESPERRASTERLINE - 10 - 2 - MAXCYCLESSPRITES);
    }
    goto noDisplayIncRC;
  }

  //max_x =  (!cpu.vic.CSEL) ? 40:38;
  //p = SCREENMEM + (r - FIRSTDISPLAYLINE) * LINE_MEM_WIDTH;
  p = c64_bridge_line_buffer((r - FIRSTDISPLAYLINE));
  pe = p + SCREEN_WIDTH;
  //Left Screenborder: Cycle 10
  spl = &cpu.vic.spriteLine[24];
  cpu_clock(6);


  if (cpu.vic.borderFlag) {
    if (!cpu.vic.idle) {
      cpu.vic.fgcollision = 0;
      const uint8_t xs = cpu.vic.XSCROLL;
      mode = (cpu.vic.ECM << 2) | (cpu.vic.BMM << 1) | cpu.vic.MCM;
      modes[mode](p + xs, pe, spl + xs, vc);
      vc = (vc + 40) & 0x3ff;
      vic_latch_fg_collision();
      memset(p, (uint8_t)cpu.vic.colors[0], SCREEN_WIDTH);
      cpu_clock(5);
    } else {
      cpu_clock(5);
      fastFillLineNoSprites(p, pe + BORDER_RIGHT, cpu.vic.colors[0]);
    }
    c64_bridge_commit_line(r - FIRSTDISPLAYLINE);
    goto noDisplayIncRC;
  }


  /*****************************************************************************************************/
  /* DISPLAY *******************************************************************************************/
  /*****************************************************************************************************/


  //max_x =  (!cpu.vic.CSEL) ? 40:38;
  //X-Scrolling:

  xscroll = cpu.vic.XSCROLL;

  if (xscroll > 0) {
    uint16_t col = cpu.vic.colors[0];

    if (!cpu.vic.CSEL) {
      cpu_clock(1);
      uint16_t sprite;
      for (int i = 0; i < xscroll; i++) {
        SPRITEORFIXEDCOLOR();
      }
    } else {
      spl += xscroll;
      for (unsigned i = 0; i < xscroll; i++) {
        *p++ = col;
      }

    }
  }

  /*****************************************************************************************************/
  /*****************************************************************************************************/
  /*****************************************************************************************************/


  cpu.vic.fgcollision = 0;
  mode = (cpu.vic.ECM << 2) | (cpu.vic.BMM << 1) | cpu.vic.MCM;

  if ( !cpu.vic.idle)  {

#if 0
    static uint8_t omode = 99;
    if (mode != omode) {
      Serial.print("Graphicsmode:");
      Serial.println(mode);
      omode = mode;
    }
#endif

    modes[mode](p, pe, spl, vc);
    vc = (vc + 40) & 0x3ff;

  } else {
	  /*
3.7.3.9. Idle-Zustand
---------------------

Im Idle-Zustand liest der VIC die Grafikdaten von Adresse $3fff (bzw. $39ff
bei gesetztem ECM-Bit) und stellt sie im ausgewählten Grafikmodus dar,
wobei aber die Videomatrix-Daten (normalerweise in den c-Zugriffen gelesen)
nur aus "0"-Bits bestehen. Es wird also immer wiederholt das Byte an
Adresse $3fff/$39ff ausgegeben.

c-Zugriff

 Es werden keine c-Zugriffe ausgeführt.

 Daten

 +----+----+----+----+----+----+----+----+----+----+----+----+
 | 11 | 10 |  9 |  8 |  7 |  6 |  5 |  4 |  3 |  2 |  1 |  0 |
 +----+----+----+----+----+----+----+----+----+----+----+----+
 |  0 |  0 |  0 |  0 |  0 |  0 |  0 |  0 |  0 |  0 |  0 |  0 |
 +----+----+----+----+----+----+----+----+----+----+----+----+

g-Zugriff

 Adressen (ECM=0)

 +----+----+----+----+----+----+----+----+----+----+----+----+----+----+
 | 13 | 12 | 11 | 10 |  9 |  8 |  7 |  6 |  5 |  4 |  3 |  2 |  1 |  0 |
 +----+----+----+----+----+----+----+----+----+----+----+----+----+----+
 |  1 |  1 |  1 |  1 |  1 |  1 |  1 |  1 |  1 |  1 |  1 |  1 |  1 |  1 |
 +----+----+----+----+----+----+----+----+----+----+----+----+----+----+

 Adressen (ECM=1)

 +----+----+----+----+----+----+----+----+----+----+----+----+----+----+
 | 13 | 12 | 11 | 10 |  9 |  8 |  7 |  6 |  5 |  4 |  3 |  2 |  1 |  0 |
 +----+----+----+----+----+----+----+----+----+----+----+----+----+----+
 |  1 |  1 |  1 |  0 |  0 |  1 |  1 |  1 |  1 |  1 |  1 |  1 |  1 |  1 |
 +----+----+----+----+----+----+----+----+----+----+----+----+----+----+

 Daten

 +----+----+----+----+----+----+----+----+
 |  7 |  6 |  5 |  4 |  3 |  2 |  1 |  0 |
 +----+----+----+----+----+----+----+----+
 |         8 Pixel (1 Bit/Pixel)         | Standard-Textmodus/
 |                                       | Multicolor-Textmodus/
 | "0": Hintergrundfarbe 0 ($d021)       | ECM-Textmodus
 | "1": Schwarz                          |
 +---------------------------------------+
 |         8 Pixel (1 Bit/Pixel)         | Standard-Bitmap-Modus/
 |                                       | Ungültiger Textmodus/
 | "0": Schwarz (Hintergrund)            | Ungültiger Bitmap-Modus 1
 | "1": Schwarz (Vordergrund)            |
 +---------------------------------------+
 |         4 Pixel (2 Bit/Pixel)         | Multicolor-Bitmap-Modus
 |                                       |
 | "00": Hintergrundfarbe 0 ($d021)      |
 | "01": Schwarz (Hintergrund)           |
 | "10": Schwarz (Vordergrund)           |
 | "11": Schwarz (Vordergrund)           |
 +---------------------------------------+
 |         4 Pixel (2 Bit/Pixel)         | Ungültiger Bitmap-Modus 2
 |                                       |
 | "00": Schwarz (Hintergrund)           |
 | "01": Schwarz (Hintergrund)           |
 | "10": Schwarz (Vordergrund)           |
 | "11": Schwarz (Vordergrund)           |
 +---------------------------------------+
*/ 
	//Modes 1 & 3
    if (mode == 1 || mode == 3) {
		modes[mode](p, pe, spl, vc);
    } else {//TODO: all other modes
	fastFillLine(p, pe, cpu.vic.palette[0], spl);
	}
  }

  /*
    Bei den MBC- und MMC-Interrupts löst jeweils nur die erste Kollision einen
    Interrupt aus (d.h. wenn die Kollisionsregister $d01e bzw. $d01f vor der
    Kollision den Inhalt Null hatten). Um nach einer Kollision weitere
    Interrupts auszulösen, muß das betreffende Register erst durch Auslesen
    gelöscht werden.
  */

  vic_latch_fg_collision();

  /*****************************************************************************************************/

  if (!cpu.vic.CSEL) {
    cpu_clock(1);
    uint16_t col = cpu.vic.colors[0];
    //p = &screen[r - FIRSTDISPLAYLINE][0];
    //p = SCREENMEM +  (r - FIRSTDISPLAYLINE) * LINE_MEM_WIDTH  + BORDER_LEFT;
    p = c64_bridge_line_buffer((r - FIRSTDISPLAYLINE));
#if 0
    // Sprites im Rand
    uint16_t sprite;
    uint16_t * spl;
    spl = &cpu.vic.spriteLine[24 + xscroll];

    SPRITEORFIXEDCOLOR()
    SPRITEORFIXEDCOLOR()
    SPRITEORFIXEDCOLOR()
    SPRITEORFIXEDCOLOR()
    SPRITEORFIXEDCOLOR()
    SPRITEORFIXEDCOLOR()
    SPRITEORFIXEDCOLOR() //7
#else
    //keine Sprites im Rand
    *p++ = col; *p++ = col; *p++ = col; *p++ = col;
    *p++ = col; *p++ = col; *p = col;

#endif

    //Rand rechts:
    //p = &screen[r - FIRSTDISPLAYLINE][SCREEN_WIDTH - 9];
	//p = SCREENMEM +  (r - FIRSTDISPLAYLINE) * LINE_MEM_WIDTH + SCREEN_WIDTH - 9 + BORDER_LEFT;
	p = c64_bridge_line_buffer((r - FIRSTDISPLAYLINE)) + SCREEN_WIDTH - 9 + BORDER_LEFT;
  pe = p + 9;

#if 0
    // Sprites im Rand
    spl = &cpu.vic.spriteLine[24 + SCREEN_WIDTH - 9 + xscroll];
    while (p < pe) {
      SPRITEORFIXEDCOLOR();
    }
#else
    //keine Sprites im Rand
    while (p < pe) {
      *p++ = col;
    }
#endif

  }

  c64_bridge_commit_line(r - FIRSTDISPLAYLINE);

//Rechter Rand nach CSEL, im Textbereich
cpu_clock(5);


noDisplayIncRC:
  /* 3.7.2
    5. In der ersten Phase von Zyklus 58 wird geprüft, ob RC=7 ist. Wenn ja,
     geht die Videologik in den Idle-Zustand und VCBASE wird mit VC geladen
     (VC->VCBASE). Ist die Videologik danach im Display-Zustand (liegt ein
     Bad-Line-Zustand vor, ist dies immer der Fall), wird RC erhöht.
  */

  if (cpu.vic.rc == 7) {
    cpu.vic.idle = 1;
    cpu.vic.vcbase = vc;
  }
  //Ist dies richtig ??
  if ((!cpu.vic.idle) || (cpu.vic.denLatch && (r >= 0x30) && (r <= 0xf7) && ( (r & 0x07) == cpu.vic.YSCROLL))) {
    cpu.vic.rc = (cpu.vic.rc + 1) & 0x07;
  }


  /*****************************************************************************************************/
  /* Sprites *******************************************************************************************/
  /*****************************************************************************************************/

  cpu.vic.spriteCycles0_2 = 0;
  cpu.vic.spriteCycles3_7 = 0;

  if (cpu.vic.lineHasSprites) {
    cpu.vic.lineHasSprites = 0;
    if (cpu.vic.spriteMaxX > cpu.vic.spriteMinX) {
      memset(&cpu.vic.spriteLine[cpu.vic.spriteMinX], 0,
             (size_t)(cpu.vic.spriteMaxX - cpu.vic.spriteMinX) * sizeof(uint16_t));
    }
    cpu.vic.spriteMinX = 0;
    cpu.vic.spriteMaxX = 0;
  }

  uint32_t spriteYCheck = cpu.vic.R[0x15]; //Sprite enabled Register

  if (spriteYCheck) {

    unsigned short R17 = cpu.vic.R[0x17]; //Sprite-y-expansion
    unsigned char collision = 0;
    short lastSpriteNum = 0;
    uint16_t minX = SPRITE_MAX_X + 48;
    uint16_t maxX = 0;

    #define SET_SPR_PIXEL(dst, col) do { \
      const uint16_t _prev = *(dst); \
      if (_prev == 0) { *(dst) = (col); } \
      else { *(dst) = (uint16_t)(_prev | maskHi); collision |= (uint8_t)((_prev >> 8) | b); } \
    } while (0)

    for (unsigned short i = 0; i < 8; i++) {
      if (!spriteYCheck) break;

      unsigned b = 1 << i;

      if (spriteYCheck & b )  {
        spriteYCheck &= ~b;
        short y = cpu.vic.R[i * 2 + 1];

        if ( (r >= y ) && //y-Position > Sprite-y ?
             (((r < y + 21) && (~R17 & b )) || // ohne y-expansion
              ((r < y + 2 * 21 ) && (R17 & b ))) ) //mit y-expansion
        {

          //Sprite Cycles
          if (i < 3) {
            if (!lastSpriteNum) cpu.vic.spriteCycles0_2 += 1;
            cpu.vic.spriteCycles0_2 += 2;
          } else {
            if (!lastSpriteNum) cpu.vic.spriteCycles3_7 += 1;
            cpu.vic.spriteCycles3_7 += 2;
          }
          lastSpriteNum = i;
          //Sprite Cycles END


          if (r < 47 || r > LASTDISPLAYLINE - 1) continue;

          uint16_t x =  (((cpu.vic.R[0x10] >> i) & 1) << 8) | cpu.vic.R[i * 2];
          if (x >= SPRITE_MAX_X) continue;

          unsigned short lineOfSprite = r - y;
          if (R17 & b) lineOfSprite = lineOfSprite / 2; // Y-Expansion
          unsigned short spriteadr = cpu.vic.bank | cpu.RAM[cpu.vic.videomatrix + (1024 - 8) + i] << 6 | (lineOfSprite * 3);
          uint32_t spriteData = ((uint32_t)cpu.RAM[ spriteadr ] << 16) | ((uint32_t)cpu.RAM[ spriteadr + 1 ] << 8) | ((uint32_t)cpu.RAM[ spriteadr + 2 ]);

          if (!spriteData) continue;
          cpu.vic.lineHasSprites = 1;
          if (x < minX) minX = x;

          uint16_t * slp = &cpu.vic.spriteLine[x]; //Sprite-Line-Pointer
          const uint16_t maskHi   = (uint16_t)(b << 8); // Bits 8..15: sprite occupancy bitmask
          const uint16_t prioFlag = (cpu.vic.MDP & b) ? 0x0010u : 0u; // Bit 4: background priority MDP
          const uint16_t upperWord = (uint16_t)(maskHi | prioFlag);
          uint32_t bits = spriteData << 8;

          //Sprite in Spritezeile schreiben:
          if ((cpu.vic.MMC & b) == 0) { // NO MULTICOLOR
            const uint16_t color = upperWord | (cpu.vic.R[0x27 + i] & 0x0Fu);

            if ((cpu.vic.MXE & b) == 0) { // NO MULTICOLOR, NO SPRITE-EXPANSION
              while (bits) {
                const int lz = __builtin_clz(bits);
                slp  += lz;
                bits <<= lz;
                SET_SPR_PIXEL(slp, color);
                bits <<= 1;
                ++slp;
              }
            } else {    // NO MULTICOLOR, SPRITE-EXPANSION
              while (bits) {
                const int lz = __builtin_clz(bits);
                slp  += (lz << 1);
                bits <<= lz;
                SET_SPR_PIXEL(slp, color);
                SET_SPR_PIXEL(slp + 1, color);
                bits <<= 1;
                slp += 2;
              }
            }
          } else { // MULTICOLOR
            const uint16_t colors[4] = {
              0,
              (uint16_t)(upperWord | (cpu.vic.R[0x25] & 0x0Fu)),
              (uint16_t)(upperWord | (cpu.vic.R[0x27 + i] & 0x0Fu)),
              (uint16_t)(upperWord | (cpu.vic.R[0x26] & 0x0Fu)),
            };

            if ((cpu.vic.MXE & b) == 0) { // MULTICOLOR, NO SPRITE-EXPANSION
              while (bits) {
                const int pairLz = __builtin_clz(bits) >> 1;
                slp  += (pairLz << 1);
                bits <<= (pairLz << 1);
                const uint32_t c = bits >> 30;
                bits <<= 2;
                const uint16_t col = colors[c];
                SET_SPR_PIXEL(slp, col);
                SET_SPR_PIXEL(slp + 1, col);
                slp += 2;
              }
            } else {    // MULTICOLOR, SPRITE-EXPANSION
              while (bits) {
                const int pairLz = __builtin_clz(bits) >> 1;
                slp  += (pairLz << 2);
                bits <<= (pairLz << 1);
                const uint32_t c = bits >> 30;
                bits <<= 2;
                const uint16_t col = colors[c];
                SET_SPR_PIXEL(slp, col);
                SET_SPR_PIXEL(slp + 1, col);
                SET_SPR_PIXEL(slp + 2, col);
                SET_SPR_PIXEL(slp + 3, col);
                slp += 4;
              }
            }
          }

          const uint16_t endX = (uint16_t)(slp - cpu.vic.spriteLine);
          if (endX > maxX) maxX = endX;
        }
        else lastSpriteNum = 0;
      }

    }

    #undef SET_SPR_PIXEL

    if (cpu.vic.lineHasSprites) {
      cpu.vic.spriteMinX = minX;
      cpu.vic.spriteMaxX = maxX;
    }

    if (collision) {
      if (cpu.vic.MM == 0) {
        cpu.vic.R[0x19] |= 4 | ((cpu.vic.R[0x1a] & 4) << 5 );
      }
      cpu.vic.MM |= collision;
    }

  }
  /*****************************************************************************************************/
#if 0
  {
    int t = MAXCYCLESSPRITES0_2 - cpu.vic.spriteCycles0_2;
    if (t > 0) cpu_clock(t);
    if (cpu.vic.spriteCycles0_2 > 0) cia_clockt(cpu.vic.spriteCycles0_2);
  }
#endif

   //HBlank:
#if PAL
   cpu_clock(2);
#else
   cpu_clock(3);
#endif


#if 0
   if (cpu.vic.idle) {
	   Serial.print("Cycles line ");
	   Serial.print(r);
	   Serial.print(": ");
	   Serial.println(cpu.lineCyclesAbs);
   }
#endif


  return;
}

/*****************************************************************************************************/
/*****************************************************************************************************/
/*****************************************************************************************************/
void fastFillLineNoSprites(tpixel * p, const tpixel * pe, const uint16_t col) {
  int i = 0;

  while (p < pe) {
		*p++ = col;
		i = (i + 1) & 0x07;
		if (!i) {
      if (cpu.vic.badline) cia_clockt(1);
      else cpu_clock_1();
    }
  }
}

void fastFillLine(tpixel * p, const tpixel * pe, const uint16_t col, uint16_t *  spl) {
  if (spl != NULL && cpu.vic.lineHasSprites) {
	int i = 0;
	uint16_t sprite;
    while ( p < pe ) {
		SPRITEORFIXEDCOLOR();
		i = (i + 1) & 0x07;
		if (!i) {
      if (cpu.vic.badline) cia_clockt(1);
      else cpu_clock_1();
    }
    };

  } else {

    fastFillLineNoSprites(p, pe, col);

  }
}

/*****************************************************************************************************/
/*****************************************************************************************************/
/*****************************************************************************************************/

void vic_displaySimpleModeScreen(void) {
}


void vic_do_simple(void) {
  uint16_t vc;
  int cycles = 0;

if ( cpu.vic.rasterLine >= LINECNT - 1 ) {

    //reSID sound needs much time - too much to keep everything in sync and with stable refreshrate
    //but it is not called very often, so most of the time, we have more time than needed.
    //We can measure the time needed for a frame and calc a correction factor to speed things up.
    unsigned long m = fbmicros();
    cpu.vic.neededTime = (m - cpu.vic.timeStart);
    cpu.vic.timeStart = m;
    cpu.vic.lineClock.setIntervalFast(LINETIMER_DEFAULT_FREQ - ((float)cpu.vic.neededTime / (float)LINECNT - LINETIMER_DEFAULT_FREQ ));

    cpu.vic.rasterLine = 0;
    cpu.vic.vcbase = 0;
    cpu.vic.denLatch = 0;

  } else  {
	  cpu.vic.rasterLine++;
	  cpu_clock(1);
	  cycles += 1;
  }

  int r = cpu.vic.rasterLine;

  if (r == cpu.vic.intRasterLine )//Set Rasterline-Interrupt
    cpu.vic.R[0x19] |= 1 | ((cpu.vic.R[0x1a] & 1) << 7);

  cpu_clock(9);
  cycles += 9;

  if (r == 0x30 ) cpu.vic.denLatch |= cpu.vic.DEN;

  vc = cpu.vic.vcbase;

  cpu.vic.badline = (cpu.vic.denLatch && (r >= 0x30) && (r <= 0xf7) && ( (r & 0x07) == cpu.vic.YSCROLL));

  if (cpu.vic.badline) {
    cpu.vic.idle = 0;
    cpu.vic.rc = 0;
  }


  /* Rand oben /unten **********************************************************************************/
  /*
    RSEL  Höhe des Anzeigefensters  Erste Zeile   Letzte Zeile
    0 24 Textzeilen/192 Pixel 55 ($37)  246 ($f6) = 192 sichtbare Zeilen, der Rest ist Rand oder unsichtbar
    1 25 Textzeilen/200 Pixel 51 ($33)  250 ($fa) = 200 sichtbare Zeilen, der Rest ist Rand oder unsichtbar
  */

  if (cpu.vic.borderFlag) {
    int firstLine = (cpu.vic.RSEL) ? 0x33 : 0x37;
    if ((cpu.vic.DEN) && (r == firstLine)) cpu.vic.borderFlag = false;
  } else {
    int lastLine = (cpu.vic.RSEL) ? 0xfb : 0xf7;
    if (r == lastLine) cpu.vic.borderFlag = true;
  }


 //left screenborder
 cpu_clock(6);
 cycles += 6;

 CYCLES(40);
 cycles += 40;
 vc += 40;

 //right screenborder
 cpu_clock(4); //1
 cycles += 4;


  if (cpu.vic.rc == 7) {
    cpu.vic.idle = 1;
    cpu.vic.vcbase = vc;
  }
  //Ist dies richtig ??
  if ((!cpu.vic.idle) || (cpu.vic.denLatch && (r >= 0x30) && (r <= 0xf7) && ( (r & 0x07) == cpu.vic.YSCROLL))) {
    cpu.vic.rc = (cpu.vic.rc + 1) & 0x07;
  }

  cpu_clock(3); //1
 cycles += 3;

 int cyclesleft = CYCLESPERRASTERLINE - cycles;
 if (cyclesleft) cpu_clock(cyclesleft);

}


/*****************************************************************************************************/
/*****************************************************************************************************/
/*****************************************************************************************************/

void installPalette(void) {
 memcpy(cpu.vic.palette, (void*)palette, sizeof(cpu.vic.palette));
}


/*****************************************************************************************************/
/*****************************************************************************************************/
/*****************************************************************************************************/

void vic_adrchange(void) {
  uint8_t r18 = cpu.vic.R[0x18];
  cpu.vic.videomatrix =  cpu.vic.bank + (unsigned)(r18 & 0xf0) * 64;

  const bool ultimax = (cpu._exrom && !cpu._game && cpu.cartRomH != nullptr);

  unsigned charsetAddr = r18 & 0x0e;
  unsigned charsetOff  = charsetAddr * 0x400u + cpu.vic.bank;
  if (ultimax && ((charsetOff & 0x3000u) == 0x3000u)) {
    cpu.vic.charsetPtrBase = (uint8_t *)(cpu.cartRomH + 0x1000u + (charsetOff & 0x0FFFu));
  } else if ((cpu.vic.bank & 0x4000) == 0) {
    if (charsetAddr == 0x04) cpu.vic.charsetPtrBase =  ((uint8_t *)&rom_characters);
    else if (charsetAddr == 0x06) cpu.vic.charsetPtrBase =  ((uint8_t *)&rom_characters) + 0x800;
    else
      cpu.vic.charsetPtrBase = &cpu.RAM[charsetOff];
  } else {
    cpu.vic.charsetPtrBase = &cpu.RAM[charsetOff];
  }

  unsigned bitmapOffset = cpu.vic.bank | ((r18 & 0x08) * 0x400);
  if ((cpu.vic.R[0x11] & 0x60) == 0x60) bitmapOffset &= 0xf9ff;
  if (ultimax && ((bitmapOffset & 0x3000u) == 0x3000u)) {
    cpu.vic.bitmapPtr = (uint8_t *)(cpu.cartRomH + 0x1000u + (bitmapOffset & 0x0FFFu));
  } else {
    cpu.vic.bitmapPtr = (uint8_t *)&cpu.RAM[bitmapOffset];
  }

}
/*****************************************************************************************************/
void vic_write(uint32_t address, uint8_t value) {

  address &= 0x3F;

  switch (address) {
    case 0x11 :
      cpu.vic.R[address] = value;
      cpu.vic.intRasterLine = (cpu.vic.intRasterLine & 0xff) | ((((uint16_t) value) << 1) & 0x100);
      if (cpu.vic.rasterLine == 0x30 ) cpu.vic.denLatch |= value & 0x10;
      {
        const int firstLine = (value & 0x08) ? 0x33 : 0x37;
        if ((value & 0x10) && cpu.vic.rasterLine == firstLine) {
          cpu.vic.borderFlag = false;
        }
      }

      cpu.vic.badline = (cpu.vic.denLatch && (cpu.vic.rasterLine >= 0x30) && (cpu.vic.rasterLine <= 0xf7) && ( (cpu.vic.rasterLine & 0x07) == (value & 0x07)));

    if (cpu.vic.badline) {
    cpu.vic.idle = 0;
    }

    vic_adrchange();

      break;
    case 0x12 :
      cpu.vic.intRasterLine = (cpu.vic.intRasterLine & 0x100) | value;
      cpu.vic.R[address] = value;
      break;
    case 0x18 :
      cpu.vic.R[address] = value;
      vic_adrchange();
      break;
    case 0x19 : //IRQs
      cpu.vic.R[0x19] &= (uint8_t)(~value & 0x0f);
      if (cpu.vic.R[0x19] & cpu.vic.R[0x1a] & 0x0f) {
        cpu.vic.R[0x19] |= 0x80;
      }
      break;
    case 0x1A : //IRQ Mask
      cpu.vic.R[address] = value & 0x0f;
      if (cpu.vic.R[0x19] & cpu.vic.R[0x1a] & 0x0f) {
        cpu.vic.R[0x19] |= 0x80;
      } else {
        cpu.vic.R[0x19] &= 0x7f;
      }
      break;
    case 0x1e:
    case 0x1f:
      /* $D01E and $D01F are read-only on real hardware (cleared only on read) */
      break;
    case 0x20 ... 0x2E:
      cpu.vic.R[address] = value & 0x0f;
      cpu.vic.colors[address - 0x20] = cpu.vic.palette[value & 0x0f];
      break;
    case 0x2F ... 0x3F:
      break;
    default :
      cpu.vic.R[address] = value;
      break;
  }

  //#if DEBUGVIC
#if 0
  Serial.print("VIC ");
  Serial.print(address, HEX);
  Serial.print("=");
  Serial.println(value, HEX);
  //logAddr(address, value, 1);
#endif
}

/*****************************************************************************************************/
/*****************************************************************************************************/
/*****************************************************************************************************/

uint8_t vic_read(uint32_t address) {
  uint8_t ret;

  address &= 0x3F;
  switch (address) {

    case 0x11:
      ret = (cpu.vic.R[address] & 0x7F) | ((cpu.vic.rasterLine & 0x100) >> 1);
      break;
    case 0x12:
      ret = cpu.vic.rasterLine;
      break;
    case 0x16:
      ret = cpu.vic.R[address] | 0xC0;
      break;
    case 0x18:
      ret = cpu.vic.R[address] | 0x01;
      break;
    case 0x19:
      ret = cpu.vic.R[address] | 0x70;
      break;
    case 0x1a:
      ret = cpu.vic.R[address] | 0xF0;
      break;
    case 0x1e:
    case 0x1f:
      ret = cpu.vic.R[address];
      cpu.vic.R[address] = 0;
      break;
    case 0x20 ... 0x2E:
      ret = cpu.vic.R[address] | 0xF0;
      break;
    case 0x2F ... 0x3F:
      ret = 0xFF;
      break;
    default:
      ret = cpu.vic.R[address];
      break;
  }

#if DEBUGVIC
  Serial.print("VIC ");
  logAddr(address, ret, 0);
#endif
  return ret;
}

/*****************************************************************************************************/
/*****************************************************************************************************/
/*****************************************************************************************************/

void resetVic(void) {
  enableCycleCounter();

  cpu.vic.intRasterLine = 0;
  cpu.vic.rasterLine = 0;
  cpu.vic.lineHasSprites = 0;
  memset(&cpu.RAM[0x400], 0, 1000);
  memset(&cpu.vic, 0, sizeof(cpu.vic));
  


  installPalette();  

  //http://dustlayer.com/vic-ii/2013/4/22/when-visibility-matters
  cpu.vic.R[0x11] = 0x9B;
  cpu.vic.R[0x16] = 0x08;
  cpu.vic.R[0x18] = 0x14;
  cpu.vic.R[0x19] = 0x0f;

  for (unsigned i = 0; i < sizeof(cpu.vic.COLORRAM); i++)
    cpu.vic.COLORRAM[i] = (rand() & 0x0F);

  cpu.RAM[0x39FF] = 0x0;
  cpu.RAM[0x3FFF] = 0x0;
  cpu.RAM[0x39FF + 16384] = 0x0;
  cpu.RAM[0x3FFF + 16384] = 0x0;
  cpu.RAM[0x39FF + 32768] = 0x0;
  cpu.RAM[0x3FFF + 32768] = 0x0;
  cpu.RAM[0x39FF + 49152] = 0x0;
  cpu.RAM[0x3FFF + 49152] = 0x0;

  vic_adrchange();
}


/*
  ?PEEK(678) NTSC =0
  ?PEEK(678) PAL = 1
  PRINT TIME$
*/
/*
          Raster-  Takt-   sichtb.  sichtbare
  VIC-II  System  zeilen   zyklen  Zeilen   Pixel/Zeile
  -------------------------------------------------------
  6569    PAL    312     63    284     403
  6567R8  NTSC   263     65    235     418
  6567R56A  NTSC   262   64    234     411
*/
