#include "screenshot.h"
#include "c64_palettes.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

namespace {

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

} // extern "C"
