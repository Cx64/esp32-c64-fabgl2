#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Build the next non-existing auto-incremented screenshot path:
 * e.g. "<dir>/<sanitized_base>_0001.bmp" .. "_9999.bmp". */
bool screenshot_build_next_path(const char * dir,
                                const char * gameLabel,
                                char *       outPath,
                                size_t       outCap);

/* Write a 4-bit indexed uncompressed BMP (32,118 bytes for 320x200) directly from
 * the C64 packed 4-bit nibble framebuffer (low nibble = left pixel, high nibble = right pixel)
 * using the full 24-bit RGB888 color table of paletteId (c64_palettes.h). */
bool screenshot_save_bmp4(const char *    outPath,
                          const uint8_t * packedScanlines,
                          uint16_t        width,
                          uint16_t        height,
                          uint8_t         paletteId);

/* Load a 4-bit uncompressed indexed BMP created by screenshot_save_bmp4() back into
 * a packed 4-bit nibble framebuffer (low nibble = left pixel, high nibble = right pixel)
 * and optionally extracts its 16 RGB888 palette entries. */
bool screenshot_load_bmp4(const char * inPath,
                          uint8_t *    outPackedScanlines,
                          uint16_t     expectedWidth,
                          uint16_t     expectedHeight,
                          uint8_t      outPaletteRGB888[16][3]);

/* Rasterize an OSD character/color grid (attr = (bg << 4) | fg) using an 8x8 1-bpp
 * MSB-first font (256 * 8 bytes) into a packed 4-bit nibble framebuffer (width = cols * 8,
 * height = rows * 8, low nibble = left pixel, high nibble = right pixel). */
bool screenshot_rasterize_osd_text(const uint8_t * osdChars,
                                   const uint8_t * osdColors,
                                   const uint8_t * font8x8,
                                   uint16_t        cols,
                                   uint16_t        rows,
                                   uint8_t *       outPackedScanlines);

#ifdef __cplusplus
}
#endif
