#pragma once

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef bool (*c64_sector_read_fn)(void * ctx, uint8_t track, uint8_t sector, uint8_t out256[256]);

static inline bool c64_has_ext_ci(const char * name, const char * ext)
{
    if (!name || !ext) {
        return false;
    }
    const char * dot = strrchr(name, '.');
    return dot && strcasecmp(dot, ext) == 0;
}

static inline bool c64_disk_is_d81(const char * path)
{
    return path && c64_has_ext_ci(path, ".d81");
}

static inline long c64_disk_track_sector_offset(bool isD81, uint8_t track, uint8_t sector)
{
    if (isD81) {
        if (track < 1 || track > 80 || sector >= 40) {
            return -1;
        }
        return ((long)(track - 1) * 40L + (long)sector) * 256L;
    }
    if (track < 1 || track > 40) {
        return -1;
    }
    static const uint8_t sectors_per_track[41] = {
        0,
        21,21,21,21,21,21,21,21,21,21,21,21,21,21,21,21,21, // 1..17
        19,19,19,19,19,19,19,                               // 18..24
        18,18,18,18,18,18,                                  // 25..30
        17,17,17,17,17,                                     // 31..35
        17,17,17,17,17                                      // 36..40
    };
    if (sector >= sectors_per_track[track]) {
        return -1;
    }
    long total_sectors = 0;
    for (uint8_t t = 1; t < track; ++t) {
        total_sectors += sectors_per_track[t];
    }
    total_sectors += sector;
    return total_sectors * 256L;
}

static inline bool c64_disk_read_sector_file(const char * path, bool isD81, uint8_t track, uint8_t sector, uint8_t out256[256])
{
    if (!path || path[0] == '\0' || !out256) {
        return false;
    }
    const long ofs = c64_disk_track_sector_offset(isD81, track, sector);
    if (ofs < 0) {
        return false;
    }
    FILE * f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    const bool ok = (fseek(f, ofs, SEEK_SET) == 0 && fread(out256, 1, 256, f) == 256);
    fclose(f);
    return ok;
}

static inline bool c64_disk_extract_chain_cb(c64_sector_read_fn readSec,
                                             void *             ctx,
                                             uint8_t            track,
                                             uint8_t            sector,
                                             uint16_t *         outLoadAddr,
                                             uint8_t *          dstBuf,
                                             uint32_t           maxLen,
                                             uint32_t *         outLen)
{
    if (!readSec || !outLoadAddr || !dstBuf || !outLen) {
        return false;
    }
    uint8_t  secBuf[256];
    bool     firstSector = true;
    uint32_t written     = 0;
    uint16_t loadAddr    = 0x0801;
    int      guard       = 0;

    while (track != 0 && guard < 1024) {
        ++guard;
        if (!readSec(ctx, track, sector, secBuf)) {
            return false;
        }
        const uint8_t nextT = secBuf[0];
        const uint8_t nextS = secBuf[1];
        const int validEnd  = (nextT == 0) ? (int)nextS : 255;
        int dataStart       = 2;

        if (firstSector) {
            if (validEnd < 3) {
                return false;
            }
            loadAddr    = (uint16_t)(secBuf[2] | (secBuf[3] << 8));
            dataStart   = 4;
            firstSector = false;
        }

        for (int i = dataStart; i <= validEnd && i < 256; ++i) {
            if (written < maxLen && ((uint32_t)loadAddr + written) < 65536u) {
                dstBuf[written++] = secBuf[i];
            }
        }
        track  = nextT;
        sector = nextS;
    }

    if (firstSector || written == 0) {
        return false;
    }
    *outLoadAddr = loadAddr;
    *outLen      = written;
    return true;
}

static inline bool c64_ci_contains_n(const char * hay, size_t hayLen, const char * needle)
{
    if (!hay || !needle) {
        return false;
    }
    const size_t nLen = strlen(needle);
    if (nLen == 0 || hayLen < nLen) {
        return false;
    }
    for (size_t i = 0; i <= hayLen - nLen; ++i) {
        bool match = true;
        for (size_t j = 0; j < nLen; ++j) {
            if (tolower((unsigned char)hay[i + j]) != tolower((unsigned char)needle[j])) {
                match = false;
                break;
            }
        }
        if (match) {
            return true;
        }
    }
    return false;
}

static inline bool c64_t64_validate_header(const uint8_t hdr[64], uint16_t * outScanCount)
{
    if (!hdr) {
        return false;
    }
    const char * sig = reinterpret_cast<const char *>(hdr);
    if (!c64_ci_contains_n(sig, 32, "c64") || !c64_ci_contains_n(sig, 32, "tape")) {
        return false;
    }
    const uint16_t maxEntries  = (uint16_t)(hdr[34] | (hdr[35] << 8));
    const uint16_t usedEntries = (uint16_t)(hdr[36] | (hdr[37] << 8));
    uint16_t count = (usedEntries > 0) ? usedEntries : maxEntries;
    if (count == 0) {
        count = 1;
    }
    if (count > 512) {
        count = 512;
    }
    if (outScanCount) {
        *outScanCount = count;
    }
    return true;
}

static inline uint32_t c64_t64_entry_len(uint16_t startAddr, uint16_t endAddr, uint32_t dataOff, uint32_t fileSize)
{
    if (dataOff >= fileSize) {
        return 0;
    }
    const uint32_t availLen = fileSize - dataOff;
    const uint32_t hdrLen   = (endAddr > startAddr) ? (uint32_t)(endAddr - startAddr) : 0u;
    uint32_t len = (hdrLen > 0u && hdrLen <= availLen) ? hdrLen : availLen;
    const uint32_t maxMem = 65536u - (uint32_t)startAddr;
    if (len > maxMem) {
        len = maxMem;
    }
    return len;
}

static inline bool c64_t64_extract_prg(const char * t64path,
                                       uint32_t     dataOff,
                                       uint16_t     loadAddr,
                                       uint32_t     dataLen,
                                       uint8_t *    dstBuf,
                                       uint32_t     maxLen,
                                       uint32_t *   outLen)
{
    if (!t64path || t64path[0] == '\0' || dataLen == 0 || !dstBuf || maxLen == 0 || !outLen) {
        return false;
    }
    FILE * f = fopen(t64path, "rb");
    if (!f) {
        return false;
    }
    if (fseek(f, (long)dataOff, SEEK_SET) != 0) {
        fclose(f);
        return false;
    }
    uint32_t wantLen = dataLen;
    const uint32_t maxMem = 65536u - (uint32_t)loadAddr;
    if (wantLen > maxMem) {
        wantLen = maxMem;
    }
    if (wantLen > maxLen) {
        wantLen = maxLen;
    }
    const size_t nRead = fread(dstBuf, 1, (size_t)wantLen, f);
    fclose(f);
    if (nRead == 0) {
        return false;
    }
    *outLen = (uint32_t)nRead;
    return true;
}

#ifdef __cplusplus
}
#endif
