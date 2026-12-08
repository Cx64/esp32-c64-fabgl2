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

#ifdef __cplusplus
}
#endif
