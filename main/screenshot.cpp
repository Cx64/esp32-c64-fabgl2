#include "screenshot.h"
#include "c64_palettes.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

namespace {

static uint16_t get_le16(const uint8_t * src)
{
    return static_cast<uint16_t>(src[0]) |
           (static_cast<uint16_t>(src[1]) << 8);
}

static uint32_t get_le32(const uint8_t * src)
{
    return static_cast<uint32_t>(src[0]) |
           (static_cast<uint32_t>(src[1]) << 8) |
           (static_cast<uint32_t>(src[2]) << 16) |
           (static_cast<uint32_t>(src[3]) << 24);
}

static void put_le16(uint8_t * dst, uint16_t v)
{
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

static void put_le32(uint8_t * dst, uint32_t v)
{
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    dst[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

static void sanitize_base_label(const char * label, char * out, size_t outCap)
{
    if (!out || outCap == 0) {
        return;
    }
    if (!label || label[0] == '\0') {
        snprintf(out, outCap, "c64");
        return;
    }

    /* Strip directory prefix if any and trailing extension */
    const char * base = strrchr(label, '/');
    const char * start = base ? (base + 1) : label;
    const char * dot   = strrchr(start, '.');
    const size_t rawLen = (dot && dot > start) ? static_cast<size_t>(dot - start) : strlen(start);

    size_t pos = 0;
    bool prevUnderscore = false;
    const size_t maxChars = (outCap > 21) ? 20 : (outCap - 1);
    for (size_t i = 0; i < rawLen && pos < maxChars; ++i) {
        const unsigned char c = static_cast<unsigned char>(start[i]);
        if (isalnum(c) || c == '-') {
            out[pos++]     = static_cast<char>(c);
            prevUnderscore = false;
        } else if (!prevUnderscore && pos > 0) {
            out[pos++]     = '_';
            prevUnderscore = true;
        }
    }
    while (pos > 0 && out[pos - 1] == '_') {
        --pos;
    }
    if (pos == 0) {
        snprintf(out, outCap, "c64");
        return;
    }
    out[pos] = '\0';
}

} // namespace

extern "C" {

bool screenshot_build_next_path(const char * dir,
                                const char * gameLabel,
                                char *       outPath,
                                size_t       outCap)
{
    if (!dir || dir[0] == '\0' || !outPath || outCap < 32) {
        return false;
    }
    char base[32];
    sanitize_base_label(gameLabel, base, sizeof(base));

    for (unsigned idx = 1; idx <= 9999u; ++idx) {
        char candidate[320];
        snprintf(candidate, sizeof(candidate), "%.240s/%.24s_%04u.bmp", dir, base, idx);
        struct stat st;
        if (stat(candidate, &st) != 0) {
            if (strlen(candidate) + 1u > outCap) {
                return false;
            }
            snprintf(outPath, outCap, "%s", candidate);
            return true;
        }
    }
    return false;
}

bool screenshot_save_bmp4(const char *    outPath,
                          const uint8_t * packedScanlines,
                          uint16_t        width,
                          uint16_t        height,
                          uint8_t         paletteId)
{
    if (!outPath || outPath[0] == '\0' || !packedScanlines) {
        return false;
    }
    if (width == 0 || (width % 2u) != 0 || width > 640u || height == 0 || height > 480u) {
        return false;
    }

    const uint32_t packedStride = static_cast<uint32_t>(width) / 2u;
    const uint32_t bmpRowStride = (packedStride + 3u) & ~3u;
    const uint32_t pixelBytes   = bmpRowStride * static_cast<uint32_t>(height);
    const uint32_t headerBytes  = 14u + 40u + 64u; // File + Info + 16*BGRA = 118
    const uint32_t fileSize     = headerBytes + pixelBytes;

    uint8_t hdr[118];
    memset(hdr, 0, sizeof(hdr));

    /* BITMAPFILEHEADER (14 bytes) */
    hdr[0] = 'B';
    hdr[1] = 'M';
    put_le32(&hdr[2], fileSize);
    put_le32(&hdr[10], headerBytes);

    /* BITMAPINFOHEADER (40 bytes) */
    put_le32(&hdr[14], 40u);
    put_le32(&hdr[18], static_cast<uint32_t>(width));
    put_le32(&hdr[22], static_cast<uint32_t>(height));
    put_le16(&hdr[26], 1u);
    put_le16(&hdr[28], 4u);
    put_le32(&hdr[30], 0u); // BI_RGB
    put_le32(&hdr[34], pixelBytes);
    put_le32(&hdr[38], 2835u);
    put_le32(&hdr[42], 2835u);
    put_le32(&hdr[46], 16u);
    put_le32(&hdr[50], 16u);

    /* 16-entry BGRA palette (64 bytes) */
    for (uint8_t c = 0; c < 16u; ++c) {
        uint8_t r8 = 0, g8 = 0, b8 = 0;
        c64_palette_get_rgb888(paletteId, c, &r8, &g8, &b8);
        const size_t off = 54u + static_cast<size_t>(c) * 4u;
        hdr[off + 0] = b8;
        hdr[off + 1] = g8;
        hdr[off + 2] = r8;
        hdr[off + 3] = 0;
    }

    FILE * f = fopen(outPath, "wb");
    if (!f) {
        return false;
    }

    bool ok = (fwrite(hdr, 1, sizeof(hdr), f) == sizeof(hdr));
    uint8_t rowBuf[324]; // Max 640px -> 320 packed bytes aligned to 4
    for (int32_t y = static_cast<int32_t>(height) - 1; ok && y >= 0; --y) {
        const uint8_t * srcRow = packedScanlines + static_cast<size_t>(y) * packedStride;
        for (uint32_t j = 0; j < packedStride; ++j) {
            const uint8_t p = srcRow[j];
            /* Packed SRAM has low nibble = left px, high nibble = right px;
             * 4-bpp BMP expects high nibble = left px, low nibble = right px. */
            rowBuf[j] = static_cast<uint8_t>(((p & 0x0Fu) << 4) | ((p >> 4) & 0x0Fu));
        }
        for (uint32_t j = packedStride; j < bmpRowStride; ++j) {
            rowBuf[j] = 0;
        }
        if (fwrite(rowBuf, 1, bmpRowStride, f) != bmpRowStride) {
            ok = false;
        }
    }

    if (fflush(f) != 0) {
        ok = false;
    }
    if (fclose(f) != 0) {
        ok = false;
    }
    return ok;
}

bool screenshot_load_bmp4(const char * inPath,
                          uint8_t *    outPackedScanlines,
                          uint16_t     expectedWidth,
                          uint16_t     expectedHeight,
                          uint8_t      outPaletteRGB888[16][3])
{
    if (!inPath || inPath[0] == '\0' || !outPackedScanlines) {
        return false;
    }
    if (expectedWidth == 0 || (expectedWidth % 2u) != 0 || expectedWidth > 640u ||
        expectedHeight == 0 || expectedHeight > 480u) {
        return false;
    }

    FILE * f = fopen(inPath, "rb");
    if (!f) {
        return false;
    }

    uint8_t hdr[54];
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
        fclose(f);
        return false;
    }
    if (hdr[0] != 'B' || hdr[1] != 'M') {
        fclose(f);
        return false;
    }

    const uint32_t bfOffBits  = get_le32(&hdr[10]);
    const uint32_t biSize     = get_le32(&hdr[14]);
    const int32_t  biWidth    = static_cast<int32_t>(get_le32(&hdr[18]));
    const int32_t  biHeight   = static_cast<int32_t>(get_le32(&hdr[22]));
    const uint16_t biPlanes   = get_le16(&hdr[26]);
    const uint16_t biBitCount = get_le16(&hdr[28]);
    const uint32_t biComp     = get_le32(&hdr[30]);
    const uint32_t biClrUsed  = get_le32(&hdr[46]);

    const bool topDown = (biHeight < 0);
    const uint32_t absHeight = topDown ? static_cast<uint32_t>(-static_cast<int64_t>(biHeight))
                                       : static_cast<uint32_t>(biHeight);

    if (biSize < 40u ||
        biWidth != static_cast<int32_t>(expectedWidth) ||
        absHeight != static_cast<uint32_t>(expectedHeight) ||
        biPlanes != 1u ||
        biBitCount != 4u ||
        biComp != 0u ||
        bfOffBits < (14u + biSize)) {
        fclose(f);
        return false;
    }

    if (outPaletteRGB888) {
        for (uint8_t c = 0; c < 16u; ++c) {
            c64_palette_get_rgb888(C64_PAL_COLODORE, c,
                                   &outPaletteRGB888[c][0],
                                   &outPaletteRGB888[c][1],
                                   &outPaletteRGB888[c][2]);
        }
        uint32_t palEntries = (biClrUsed > 0u && biClrUsed <= 16u) ? biClrUsed : 16u;
        if (fseek(f, static_cast<long>(14u + biSize), SEEK_SET) == 0) {
            uint8_t bgra[16 * 4];
            if (fread(bgra, 1, palEntries * 4u, f) == palEntries * 4u) {
                for (uint32_t c = 0; c < palEntries; ++c) {
                    outPaletteRGB888[c][0] = bgra[c * 4u + 2u];
                    outPaletteRGB888[c][1] = bgra[c * 4u + 1u];
                    outPaletteRGB888[c][2] = bgra[c * 4u + 0u];
                }
            }
        }
    }

    if (fseek(f, static_cast<long>(bfOffBits), SEEK_SET) != 0) {
        fclose(f);
        return false;
    }

    const uint32_t packedStride = static_cast<uint32_t>(expectedWidth) / 2u;
    const uint32_t bmpRowStride = (packedStride + 3u) & ~3u;
    uint8_t rowBuf[324];
    bool ok = true;

    for (uint32_t r = 0; r < static_cast<uint32_t>(expectedHeight); ++r) {
        if (fread(rowBuf, 1, bmpRowStride, f) != bmpRowStride) {
            ok = false;
            break;
        }
        const uint32_t dstY = topDown ? r : (static_cast<uint32_t>(expectedHeight) - 1u - r);
        uint8_t * dstRow = outPackedScanlines + static_cast<size_t>(dstY) * packedStride;
        for (uint32_t j = 0; j < packedStride; ++j) {
            const uint8_t b = rowBuf[j];
            /* BMP stores high nibble = left px, low nibble = right px;
             * packed SRAM stores low nibble = left px, high nibble = right px. */
            dstRow[j] = static_cast<uint8_t>(((b >> 4) & 0x0Fu) | ((b & 0x0Fu) << 4));
        }
    }

    fclose(f);
    return ok;
}

bool screenshot_rasterize_osd_text(const uint8_t * osdChars,
                                   const uint8_t * osdColors,
                                   const uint8_t * font8x8,
                                   uint16_t        cols,
                                   uint16_t        rows,
                                   uint8_t *       outPackedScanlines)
{
    if (!osdChars || !osdColors || !font8x8 || !outPackedScanlines) {
        return false;
    }
    if (cols == 0 || cols > 80u || rows == 0 || rows > 60u) {
        return false;
    }

    const size_t packedStride = static_cast<size_t>(cols) * 4u;
    for (uint16_t row = 0; row < rows; ++row) {
        for (uint16_t col = 0; col < cols; ++col) {
            const size_t  cell = static_cast<size_t>(row) * cols + col;
            const uint8_t ch   = osdChars[cell];
            const uint8_t attr = osdColors[cell];
            const uint8_t fg   = attr & 0x0Fu;
            const uint8_t bg   = static_cast<uint8_t>((attr >> 4) & 0x0Fu);
            const uint8_t * glyph = &font8x8[static_cast<size_t>(ch) << 3];

            for (uint16_t gy = 0; gy < 8u; ++gy) {
                const uint8_t bits = glyph[gy];
                uint8_t * dst = outPackedScanlines +
                                (static_cast<size_t>(row) * 8u + gy) * packedStride +
                                static_cast<size_t>(col) * 4u;
                dst[0] = static_cast<uint8_t>(((bits & 0x80u) ? fg : bg) |
                                              (((bits & 0x40u) ? fg : bg) << 4));
                dst[1] = static_cast<uint8_t>(((bits & 0x20u) ? fg : bg) |
                                              (((bits & 0x10u) ? fg : bg) << 4));
                dst[2] = static_cast<uint8_t>(((bits & 0x08u) ? fg : bg) |
                                              (((bits & 0x04u) ? fg : bg) << 4));
                dst[3] = static_cast<uint8_t>(((bits & 0x02u) ? fg : bg) |
                                              (((bits & 0x01u) ? fg : bg) << 4));
            }
        }
    }
    return true;
}

} // extern "C"
