#include "disk_writer.h"

#include <string.h>

namespace {

constexpr uint8_t D64_MAX_WRITE_TRACK = 35;
constexpr uint8_t D64_DIR_TRACK       = 18;
constexpr uint8_t D81_MAX_WRITE_TRACK = 80;
constexpr uint8_t D81_DIR_TRACK       = 40;
constexpr int     DIR_SCAN_GUARD      = 64;
constexpr int     CHAIN_FREE_GUARD    = 3200;

static uint8_t petscii_norm(uint8_t ch)
{
    if (ch >= 0xC1 && ch <= 0xDA) {
        return static_cast<uint8_t>(ch - 0x80);
    }
    if (ch >= 'a' && ch <= 'z') {
        return static_cast<uint8_t>(ch - 0x20);
    }
    return ch;
}

static uint8_t d64_sectors_per_track(uint8_t track)
{
    if (track < 1 || track > D64_MAX_WRITE_TRACK) {
        return 0;
    }
    static const uint8_t s_spt[36] = {
        0,
        21,21,21,21,21,21,21,21,21,21,21,21,21,21,21,21,21, // 1..17
        19,19,19,19,19,19,19,                               // 18..24
        18,18,18,18,18,18,                                  // 25..30
        17,17,17,17,17                                      // 31..35
    };
    return s_spt[track];
}

static uint8_t disk_sectors_per_track(bool isD81, uint8_t track)
{
    if (isD81) {
        return (track >= 1 && track <= D81_MAX_WRITE_TRACK) ? 40 : 0;
    }
    return d64_sectors_per_track(track);
}

static uint8_t * bam_entry_ptr(bool isD81, uint8_t bam1[256], uint8_t bam2[256], uint8_t track)
{
    if (isD81) {
        if (track >= 1 && track <= 40) {
            return &bam1[0x10 + (track - 1) * 6];
        }
        if (track >= 41 && track <= D81_MAX_WRITE_TRACK) {
            return &bam2[0x10 + (track - 41) * 6];
        }
        return nullptr;
    }
    if (track >= 1 && track <= D64_MAX_WRITE_TRACK) {
        return &bam1[4 * track];
    }
    return nullptr;
}

static bool bam_is_free(bool isD81, uint8_t bam1[256], uint8_t bam2[256], uint8_t track, uint8_t sector)
{
    const uint8_t spt = disk_sectors_per_track(isD81, track);
    if (spt == 0 || sector >= spt) {
        return false;
    }
    const uint8_t * entry = bam_entry_ptr(isD81, bam1, bam2, track);
    if (!entry) {
        return false;
    }
    const uint8_t byteIdx = static_cast<uint8_t>(1 + (sector / 8));
    const uint8_t bitMask = static_cast<uint8_t>(1u << (sector % 8));
    return (entry[byteIdx] & bitMask) != 0;
}

static void bam_set_sector(bool isD81, uint8_t bam1[256], uint8_t bam2[256], uint8_t track, uint8_t sector, bool makeFree)
{
    const uint8_t spt = disk_sectors_per_track(isD81, track);
    if (spt == 0 || sector >= spt) {
        return;
    }
    uint8_t * entry = bam_entry_ptr(isD81, bam1, bam2, track);
    if (!entry) {
        return;
    }
    const uint8_t byteIdx = static_cast<uint8_t>(1 + (sector / 8));
    const uint8_t bitMask = static_cast<uint8_t>(1u << (sector % 8));
    const bool currentlyFree = (entry[byteIdx] & bitMask) != 0;

    if (makeFree && !currentlyFree) {
        entry[byteIdx] |= bitMask;
        if (entry[0] < spt) {
            entry[0] = static_cast<uint8_t>(entry[0] + 1);
        }
    } else if (!makeFree && currentlyFree) {
        entry[byteIdx] &= static_cast<uint8_t>(~bitMask);
        if (entry[0] > 0) {
            entry[0] = static_cast<uint8_t>(entry[0] - 1);
        }
    }
}

static bool bam_load(bool isD81, c64_sector_read_fn readSec, void * ctx,
                     uint8_t bam1[256], uint8_t bam2[256],
                     uint8_t * outDirT, uint8_t * outDirS)
{
    if (isD81) {
        uint8_t hdr[256];
        if (!readSec(ctx, 40, 0, hdr) || !readSec(ctx, 40, 1, bam1) || !readSec(ctx, 40, 2, bam2)) {
            return false;
        }
        *outDirT = (hdr[0] >= 1 && hdr[0] <= D81_MAX_WRITE_TRACK) ? hdr[0] : 40;
        *outDirS = (hdr[1] < 40) ? hdr[1] : 3;
        return true;
    }
    if (!readSec(ctx, 18, 0, bam1)) {
        return false;
    }
    memset(bam2, 0, 256);
    *outDirT = 18;
    *outDirS = 1;
    return true;
}

static bool bam_flush(bool isD81, c64_sector_write_fn writeSec, void * ctx,
                      const uint8_t bam1[256], const uint8_t bam2[256])
{
    if (isD81) {
        return writeSec(ctx, 40, 1, bam1) && writeSec(ctx, 40, 2, bam2);
    }
    return writeSec(ctx, 18, 0, bam1);
}

static uint32_t bam_count_free_data_sectors(bool isD81, uint8_t bam1[256], uint8_t bam2[256])
{
    const uint8_t maxT = isD81 ? D81_MAX_WRITE_TRACK : D64_MAX_WRITE_TRACK;
    const uint8_t dirT = isD81 ? D81_DIR_TRACK : D64_DIR_TRACK;
    uint32_t total = 0;
    for (uint8_t t = 1; t <= maxT; ++t) {
        if (t == dirT) {
            continue;
        }
        const uint8_t * entry = bam_entry_ptr(isD81, bam1, bam2, t);
        if (entry) {
            total += entry[0];
        }
    }
    return total;
}

static uint32_t bam_count_free_dir_sectors(bool isD81, uint8_t bam1[256], uint8_t bam2[256])
{
    const uint8_t dirT  = isD81 ? D81_DIR_TRACK : D64_DIR_TRACK;
    const uint8_t minS  = isD81 ? 3 : 1;
    const uint8_t spt   = disk_sectors_per_track(isD81, dirT);
    uint32_t      count = 0;
    for (uint8_t s = minS; s < spt; ++s) {
        if (bam_is_free(isD81, bam1, bam2, dirT, s)) {
            ++count;
        }
    }
    return count;
}

static bool bam_alloc_dir_sector(bool isD81, uint8_t bam1[256], uint8_t bam2[256],
                                 uint8_t * outT, uint8_t * outS)
{
    const uint8_t dirT = isD81 ? D81_DIR_TRACK : D64_DIR_TRACK;
    const uint8_t minS = isD81 ? 3 : 1;
    const uint8_t spt  = disk_sectors_per_track(isD81, dirT);
    for (uint8_t s = minS; s < spt; ++s) {
        if (bam_is_free(isD81, bam1, bam2, dirT, s)) {
            bam_set_sector(isD81, bam1, bam2, dirT, s, false);
            *outT = dirT;
            *outS = s;
            return true;
        }
    }
    return false;
}

static bool bam_alloc_from_track(bool isD81, uint8_t bam1[256], uint8_t bam2[256],
                                 uint8_t track, uint8_t startSec, uint8_t * outSec)
{
    const uint8_t spt = disk_sectors_per_track(isD81, track);
    if (spt == 0) {
        return false;
    }
    uint8_t * entry = bam_entry_ptr(isD81, bam1, bam2, track);
    if (!entry || entry[0] == 0) {
        return false;
    }
    const uint8_t base = static_cast<uint8_t>(startSec % spt);
    for (uint8_t i = 0; i < spt; ++i) {
        const uint8_t s = static_cast<uint8_t>((base + i) % spt);
        if (bam_is_free(isD81, bam1, bam2, track, s)) {
            bam_set_sector(isD81, bam1, bam2, track, s, false);
            *outSec = s;
            return true;
        }
    }
    return false;
}

static bool bam_alloc_data_sector(bool isD81, uint8_t bam1[256], uint8_t bam2[256],
                                  uint8_t * lastT, uint8_t * lastS,
                                  uint8_t * outT, uint8_t * outS)
{
    const uint8_t dirT = isD81 ? D81_DIR_TRACK : D64_DIR_TRACK;
    const uint8_t maxT = isD81 ? D81_MAX_WRITE_TRACK : D64_MAX_WRITE_TRACK;
    const uint8_t ilv  = isD81 ? 1 : 10;

    if (*lastT >= 1 && *lastT <= maxT && *lastT != dirT) {
        uint8_t s = 0;
        if (bam_alloc_from_track(isD81, bam1, bam2, *lastT, static_cast<uint8_t>(*lastS + ilv), &s)) {
            *outT  = *lastT;
            *outS  = s;
            *lastS = s;
            return true;
        }
    }

    for (uint8_t delta = 1; delta <= maxT; ++delta) {
        if (dirT > delta) {
            const uint8_t tDown = static_cast<uint8_t>(dirT - delta);
            uint8_t s = 0;
            if (bam_alloc_from_track(isD81, bam1, bam2, tDown, 0, &s)) {
                *outT  = tDown;
                *outS  = s;
                *lastT = tDown;
                *lastS = s;
                return true;
            }
        }
        if (static_cast<int>(dirT) + static_cast<int>(delta) <= maxT) {
            const uint8_t tUp = static_cast<uint8_t>(dirT + delta);
            uint8_t s = 0;
            if (bam_alloc_from_track(isD81, bam1, bam2, tUp, 0, &s)) {
                *outT  = tUp;
                *outS  = s;
                *lastT = tUp;
                *lastS = s;
                return true;
            }
        }
    }
    return false;
}

static uint32_t measure_and_optionally_free_chain(bool isD81, c64_sector_read_fn readSec, void * ctx,
                                                  uint8_t bam1[256], uint8_t bam2[256],
                                                  uint8_t track, uint8_t sector, bool doFree)
{
    uint32_t count = 0;
    uint8_t  secBuf[256];
    for (int guard = 0; track != 0 && guard < CHAIN_FREE_GUARD; ++guard) {
        if (disk_sectors_per_track(isD81, track) == 0) {
            break;
        }
        if (!readSec(ctx, track, sector, secBuf)) {
            break;
        }
        if (doFree) {
            bam_set_sector(isD81, bam1, bam2, track, sector, true);
        }
        ++count;
        track  = secBuf[0];
        sector = secBuf[1];
    }
    return count;
}

static bool exact_petscii_dir_match(const uint8_t * name, uint8_t nameLen, const uint8_t dirName[16])
{
    uint8_t padded[16];
    memset(padded, 0xA0, sizeof(padded));
    const uint8_t n = (nameLen <= 16) ? nameLen : 16;
    if (n > 0) {
        memcpy(padded, name, n);
    }

    int dirLen = 16;
    while (dirLen > 0 && (dirName[dirLen - 1] == 0xA0 || dirName[dirLen - 1] == 0x00)) {
        --dirLen;
    }
    int patLen = 16;
    while (patLen > 0 && (padded[patLen - 1] == 0xA0 || padded[patLen - 1] == 0x00)) {
        --patLen;
    }
    if (dirLen != patLen) {
        return false;
    }
    for (int i = 0; i < dirLen; ++i) {
        if (petscii_norm(padded[i]) != petscii_norm(dirName[i])) {
            return false;
        }
    }
    return true;
}

static bool wildcard_dir_match(const char * pat, size_t patLen, const uint8_t dirName[16])
{
    int dirLen = 16;
    while (dirLen > 0 && (dirName[dirLen - 1] == 0xA0 || dirName[dirLen - 1] == 0x00)) {
        --dirLen;
    }
    for (size_t i = 0; ; ++i) {
        if (i >= patLen) {
            return static_cast<int>(i) == dirLen;
        }
        const uint8_t pch = static_cast<uint8_t>(pat[i]);
        if (pch == '*') {
            return true;
        }
        if (static_cast<int>(i) >= dirLen) {
            return false;
        }
        if (pch != '?' && petscii_norm(pch) != petscii_norm(dirName[i])) {
            return false;
        }
    }
}

static void populate_dir_entry(uint8_t ent[32],
                               const uint8_t * petsciiName,
                               uint8_t         nameLen,
                               uint8_t         fileType,
                               uint8_t         firstT,
                               uint8_t         firstS,
                               uint16_t        blocks)
{
    /* NEVER touch ent[0..1] (reserved for directory sector link on slot 0). */
    ent[2] = static_cast<uint8_t>(0x80u | (fileType & 0x07u));
    ent[3] = firstT;
    ent[4] = firstS;
    memset(&ent[5], 0xA0, 16);
    const uint8_t copyLen = (nameLen <= 16) ? nameLen : 16;
    if (copyLen > 0) {
        memcpy(&ent[5], petsciiName, copyLen);
    }
    memset(&ent[21], 0x00, 9);
    ent[30] = static_cast<uint8_t>(blocks & 0xFFu);
    ent[31] = static_cast<uint8_t>((blocks >> 8) & 0xFFu);
}

} // namespace

extern "C" {

bool c64_parse_cbm_save_spec(const char * rawSpec, size_t rawLen, uint8_t defaultType, C64SaveSpec * outSpec)
{
    if (!rawSpec || !outSpec || rawLen == 0) {
        return false;
    }
    memset(outSpec, 0, sizeof(*outSpec));
    outSpec->fileType = (defaultType >= 1 && defaultType <= 3) ? defaultType : 2;

    char buf[80];
    size_t copyLen = (rawLen < sizeof(buf) - 1) ? rawLen : (sizeof(buf) - 1);
    memcpy(buf, rawSpec, copyLen);
    buf[copyLen] = '\0';

    while (copyLen > 0 && (buf[copyLen - 1] == '\r' || buf[copyLen - 1] == '\n')) {
        buf[--copyLen] = '\0';
    }

    const char * p = buf;
    if (*p == '@') {
        outSpec->replace = true;
        ++p;
    }

    const char * colon = strchr(p, ':');
    if (colon) {
        bool drivePrefix = true;
        for (const char * d = p; d < colon; ++d) {
            if (*d < '0' || *d > '9') {
                drivePrefix = false;
                break;
            }
        }
        if (drivePrefix) {
            p = colon + 1;
        }
    }

    /* Parse optional trailing ',P', ',S', ',U', ',W', ',R' options */
    char * nameEnd = strchr(const_cast<char *>(p), ',');
    size_t baseLen = 0;
    if (nameEnd) {
        baseLen = static_cast<size_t>(nameEnd - p);
        const char * opt = nameEnd;
        while (opt && *opt == ',') {
            ++opt;
            if (*opt != '\0') {
                const uint8_t c = petscii_norm(static_cast<uint8_t>(*opt));
                if (c == 'P') {
                    outSpec->fileType        = 2;
                    outSpec->hasExplicitType = true;
                } else if (c == 'S') {
                    outSpec->fileType        = 1;
                    outSpec->hasExplicitType = true;
                } else if (c == 'U') {
                    outSpec->fileType        = 3;
                    outSpec->hasExplicitType = true;
                } else if (c == 'W') {
                    outSpec->isWrite = true;
                } else if (c == 'R') {
                    outSpec->isWrite = false;
                }
            }
            opt = strchr(opt, ',');
        }
    } else {
        baseLen = strlen(p);
    }

    if (baseLen == 0) {
        return false;
    }
    if (baseLen > 16) {
        baseLen = 16;
    }
    memcpy(outSpec->petsciiName, p, baseLen);
    outSpec->petsciiName[baseLen] = '\0';
    outSpec->nameLen              = static_cast<uint8_t>(baseLen);
    return true;
}

bool c64_sanitize_sd_filename(const uint8_t * petsciiName,
                              uint8_t         petsciiLen,
                              const char *    defaultExt,
                              char *          outName,
                              size_t          outCap)
{
    if (!petsciiName || petsciiLen == 0 || !outName || outCap < 8) {
        return false;
    }

    char clean[64];
    size_t pos = 0;
    const uint8_t n = (petsciiLen <= 32) ? petsciiLen : 32;
    for (uint8_t i = 0; i < n && pos < sizeof(clean) - 1; ++i) {
        uint8_t c = petsciiName[i];
        if (c >= 0xC1 && c <= 0xDA) {
            c = static_cast<uint8_t>(c - 0x80); // Shifted PETSCII A..Z
        }
        if (c < 0x20 || c >= 0x7F ||
            c == '/' || c == '\\' || c == ':' || c == '*' ||
            c == '?' || c == '"'  || c == '<' || c == '>' || c == '|') {
            clean[pos++] = '_';
        } else {
            clean[pos++] = static_cast<char>(c);
        }
    }
    clean[pos] = '\0';

    /* Trim leading/trailing spaces and dots so FAT32 and path safety stay airtight */
    size_t start = 0;
    while (clean[start] == ' ' || clean[start] == '.') {
        ++start;
    }
    size_t end = pos;
    while (end > start && (clean[end - 1] == ' ' || clean[end - 1] == '.')) {
        --end;
    }
    if (end <= start) {
        return false;
    }
    const size_t cleanLen = end - start;
    char trimmed[64];
    memcpy(trimmed, &clean[start], cleanLen);
    trimmed[cleanLen] = '\0';

    if (strcmp(trimmed, ".") == 0 || strcmp(trimmed, "..") == 0) {
        return false;
    }

    const bool needExt = (defaultExt && defaultExt[0] != '\0' && !c64_has_ext_ci(trimmed, defaultExt));
    if (needExt) {
        const size_t extLen = strlen(defaultExt);
        if (cleanLen + extLen + 1 > outCap) {
            return false;
        }
        snprintf(outName, outCap, "%s%s", trimmed, defaultExt);
    } else {
        if (cleanLen + 1 > outCap) {
            return false;
        }
        snprintf(outName, outCap, "%s", trimmed);
    }
    return true;
}

bool c64_save_standalone_file(const char *    dirPath,
                              const uint8_t * petsciiName,
                              uint8_t         petsciiLen,
                              const char *    defaultExt,
                              const uint8_t * prefix,
                              uint32_t        prefixLen,
                              const uint8_t * data,
                              uint32_t        dataLen,
                              char *          outSavedPath,
                              size_t          outSavedPathCap)
{
    if (!dirPath || dirPath[0] == '\0') {
        return false;
    }
    char safeName[64];
    if (!c64_sanitize_sd_filename(petsciiName, petsciiLen, defaultExt, safeName, sizeof(safeName))) {
        return false;
    }
    char fullPath[384];
    snprintf(fullPath, sizeof(fullPath), "%.250s/%.63s", dirPath, safeName);

    FILE * f = fopen(fullPath, "wb");
    if (!f) {
        return false;
    }
    bool ok = true;
    if (prefixLen > 0) {
        if (!prefix || fwrite(prefix, 1, prefixLen, f) != prefixLen) {
            ok = false;
        }
    }
    if (ok && dataLen > 0) {
        if (!data || fwrite(data, 1, dataLen, f) != dataLen) {
            ok = false;
        }
    }
    if (fflush(f) != 0) {
        ok = false;
    }
    if (fclose(f) != 0) {
        ok = false;
    }
    if (ok && outSavedPath && outSavedPathCap > 0) {
        snprintf(outSavedPath, outSavedPathCap, "%s", fullPath);
    }
    return ok;
}

C64DiskErr c64_disk_write_file(bool                 isD81,
                               c64_sector_read_fn   readSec,
                               c64_sector_write_fn  writeSec,
                               void *               ctx,
                               const uint8_t *      petsciiName,
                               uint8_t              nameLen,
                               uint8_t              fileType,
                               bool                 allowOverwrite,
                               const uint8_t *      prefix,
                               uint32_t             prefixLen,
                               const uint8_t *      data,
                               uint32_t             dataLen,
                               uint16_t *           outBlocks)
{
    if (!readSec || !writeSec || !petsciiName || nameLen == 0) {
        return C64_DISK_ERR_SYNTAX;
    }
    if (prefixLen > 0 && !prefix) {
        return C64_DISK_ERR_IO;
    }
    if (dataLen > 0 && !data) {
        return C64_DISK_ERR_IO;
    }

    uint8_t bam1[256], bam2[256];
    uint8_t dirT = 0, dirS = 0;
    if (!bam_load(isD81, readSec, ctx, bam1, bam2, &dirT, &dirS)) {
        return C64_DISK_ERR_IO;
    }

    /* Scan directory for existing match or first free/scratched slot */
    bool    foundExisting = false;
    uint8_t exDirT = 0, exDirS = 0, exSlot = 0;
    uint8_t oldDataT = 0, oldDataS = 0;

    bool    foundEmpty = false;
    uint8_t emDirT = 0, emDirS = 0, emSlot = 0;

    uint8_t lastDirT = dirT, lastDirS = dirS;
    uint8_t scanT = dirT, scanS = dirS;
    uint8_t dirSec[256];

    for (int guard = 0; scanT != 0 && guard < DIR_SCAN_GUARD; ++guard) {
        if (!readSec(ctx, scanT, scanS, dirSec)) {
            return C64_DISK_ERR_IO;
        }
        lastDirT = scanT;
        lastDirS = scanS;
        for (uint8_t slot = 0; slot < 8; ++slot) {
            const uint8_t * ent = &dirSec[slot * 32];
            const uint8_t ftype = ent[2] & 0x07;
            if (ftype != 0 && ent[3] != 0) {
                if (!foundExisting && exact_petscii_dir_match(petsciiName, nameLen, &ent[5])) {
                    foundExisting = true;
                    exDirT        = scanT;
                    exDirS        = scanS;
                    exSlot        = slot;
                    oldDataT      = ent[3];
                    oldDataS      = ent[4];
                }
            } else if (!foundEmpty && ent[2] == 0x00) {
                foundEmpty = true;
                emDirT     = scanT;
                emDirS     = scanS;
                emSlot     = slot;
            }
        }
        scanT = dirSec[0];
        scanS = dirSec[1];
    }

    if (foundExisting && !allowOverwrite) {
        return C64_DISK_ERR_EXISTS;
    }

    const uint32_t totalBytes    = prefixLen + dataLen;
    const uint32_t neededSectors = (totalBytes == 0) ? 1u : ((totalBytes + 253u) / 254u);
    if (neededSectors > 65535u) {
        return C64_DISK_ERR_FULL;
    }

    if (!foundExisting && !foundEmpty && bam_count_free_dir_sectors(isD81, bam1, bam2) == 0) {
        return C64_DISK_ERR_FULL;
    }

    uint32_t freeData = bam_count_free_data_sectors(isD81, bam1, bam2);
    bool freedOldBeforeWrite = false;
    if (freeData < neededSectors) {
        if (foundExisting && oldDataT != 0) {
            const uint32_t oldSectors =
                measure_and_optionally_free_chain(isD81, readSec, ctx, bam1, bam2, oldDataT, oldDataS, false);
            if (freeData + oldSectors < neededSectors) {
                return C64_DISK_ERR_FULL;
            }
            measure_and_optionally_free_chain(isD81, readSec, ctx, bam1, bam2, oldDataT, oldDataS, true);
            freedOldBeforeWrite = true;
        } else {
            return C64_DISK_ERR_FULL;
        }
    }

    /* Pre-allocate the sector chain from BAM */
    uint8_t * chainT = new uint8_t[neededSectors];
    uint8_t * chainS = new uint8_t[neededSectors];
    if (!chainT || !chainS) {
        delete[] chainT;
        delete[] chainS;
        return C64_DISK_ERR_IO;
    }

    uint8_t lastAllocT = 0, lastAllocS = 0;
    for (uint32_t idx = 0; idx < neededSectors; ++idx) {
        if (!bam_alloc_data_sector(isD81, bam1, bam2, &lastAllocT, &lastAllocS, &chainT[idx], &chainS[idx])) {
            delete[] chainT;
            delete[] chainS;
            return C64_DISK_ERR_FULL;
        }
    }

    /* Stream prefix + data across the allocated sector chain */
    uint32_t offset = 0;
    for (uint32_t idx = 0; idx < neededSectors; ++idx) {
        uint8_t secBuf[256];
        memset(secBuf, 0, sizeof(secBuf));

        const uint32_t remain   = (totalBytes > offset) ? (totalBytes - offset) : 0u;
        const uint32_t chunkLen = (remain >= 254u) ? 254u : remain;

        if (idx + 1u < neededSectors) {
            secBuf[0] = chainT[idx + 1u];
            secBuf[1] = chainS[idx + 1u];
        } else {
            secBuf[0] = 0;
            secBuf[1] = static_cast<uint8_t>(1u + chunkLen);
        }

        for (uint32_t b = 0; b < chunkLen; ++b) {
            const uint32_t gPos = offset + b;
            secBuf[2u + b] = (gPos < prefixLen) ? prefix[gPos] : data[gPos - prefixLen];
        }
        offset += chunkLen;

        if (!writeSec(ctx, chainT[idx], chainS[idx], secBuf)) {
            delete[] chainT;
            delete[] chainS;
            return C64_DISK_ERR_IO;
        }
    }

    const uint8_t firstT = chainT[0];
    const uint8_t firstS = chainS[0];
    delete[] chainT;
    delete[] chainS;

    /* Update existing directory slot, fill empty slot, or append new directory sector */
    if (foundExisting) {
        if (!readSec(ctx, exDirT, exDirS, dirSec)) {
            return C64_DISK_ERR_IO;
        }
        populate_dir_entry(&dirSec[exSlot * 32], petsciiName, nameLen, fileType,
                           firstT, firstS, static_cast<uint16_t>(neededSectors));
        if (!writeSec(ctx, exDirT, exDirS, dirSec)) {
            return C64_DISK_ERR_IO;
        }
        if (!freedOldBeforeWrite && oldDataT != 0) {
            measure_and_optionally_free_chain(isD81, readSec, ctx, bam1, bam2, oldDataT, oldDataS, true);
        }
    } else if (foundEmpty) {
        if (!readSec(ctx, emDirT, emDirS, dirSec)) {
            return C64_DISK_ERR_IO;
        }
        populate_dir_entry(&dirSec[emSlot * 32], petsciiName, nameLen, fileType,
                           firstT, firstS, static_cast<uint16_t>(neededSectors));
        if (!writeSec(ctx, emDirT, emDirS, dirSec)) {
            return C64_DISK_ERR_IO;
        }
    } else {
        uint8_t newDirT = 0, newDirS = 0;
        if (!bam_alloc_dir_sector(isD81, bam1, bam2, &newDirT, &newDirS)) {
            return C64_DISK_ERR_FULL;
        }
        if (!readSec(ctx, lastDirT, lastDirS, dirSec)) {
            return C64_DISK_ERR_IO;
        }
        dirSec[0] = newDirT;
        dirSec[1] = newDirS;
        if (!writeSec(ctx, lastDirT, lastDirS, dirSec)) {
            return C64_DISK_ERR_IO;
        }
        uint8_t newDirSec[256];
        memset(newDirSec, 0, sizeof(newDirSec));
        newDirSec[0] = 0;
        newDirSec[1] = 0xFF;
        populate_dir_entry(&newDirSec[0], petsciiName, nameLen, fileType,
                           firstT, firstS, static_cast<uint16_t>(neededSectors));
        if (!writeSec(ctx, newDirT, newDirS, newDirSec)) {
            return C64_DISK_ERR_IO;
        }
    }

    if (!bam_flush(isD81, writeSec, ctx, bam1, bam2)) {
        return C64_DISK_ERR_IO;
    }

    if (outBlocks) {
        *outBlocks = static_cast<uint16_t>(neededSectors);
    }
    return C64_DISK_OK;
}

C64DiskErr c64_disk_scratch_file(bool                isD81,
                                 c64_sector_read_fn  readSec,
                                 c64_sector_write_fn writeSec,
                                 void *              ctx,
                                 const char *        pattern,
                                 uint8_t *           outScratched)
{
    if (outScratched) {
        *outScratched = 0;
    }
    if (!readSec || !writeSec || !pattern || pattern[0] == '\0') {
        return C64_DISK_ERR_SYNTAX;
    }

    C64SaveSpec spec;
    if (!c64_parse_cbm_save_spec(pattern, strlen(pattern), 2, &spec)) {
        return C64_DISK_ERR_SYNTAX;
    }

    uint8_t bam1[256], bam2[256];
    uint8_t scanT = 0, scanS = 0;
    if (!bam_load(isD81, readSec, ctx, bam1, bam2, &scanT, &scanS)) {
        return C64_DISK_ERR_IO;
    }

    uint8_t scratchedCount = 0;
    uint8_t dirSec[256];
    for (int guard = 0; scanT != 0 && guard < DIR_SCAN_GUARD; ++guard) {
        if (!readSec(ctx, scanT, scanS, dirSec)) {
            return C64_DISK_ERR_IO;
        }
        bool dirDirty = false;
        for (uint8_t slot = 0; slot < 8; ++slot) {
            uint8_t * ent = &dirSec[slot * 32];
            const uint8_t ftype = ent[2] & 0x07;
            if (ftype == 0 || ent[3] == 0) {
                continue;
            }
            if (spec.hasExplicitType && ftype != spec.fileType) {
                continue;
            }
            if (!wildcard_dir_match(reinterpret_cast<const char *>(spec.petsciiName),
                                    spec.nameLen,
                                    &ent[5])) {
                continue;
            }
            measure_and_optionally_free_chain(isD81, readSec, ctx, bam1, bam2, ent[3], ent[4], true);
            ent[2] = 0x00; // Scratched (preserve ent[0..1] for slot 0!)
            memset(&ent[3], 0x00, 29);
            dirDirty = true;
            if (scratchedCount < 255) {
                ++scratchedCount;
            }
        }
        if (dirDirty && !writeSec(ctx, scanT, scanS, dirSec)) {
            return C64_DISK_ERR_IO;
        }
        scanT = dirSec[0];
        scanS = dirSec[1];
    }

    if (scratchedCount > 0 && !bam_flush(isD81, writeSec, ctx, bam1, bam2)) {
        return C64_DISK_ERR_IO;
    }
    if (outScratched) {
        *outScratched = scratchedCount;
    }
    return (scratchedCount > 0) ? C64_DISK_OK : C64_DISK_ERR_NOT_FOUND;
}

bool c64_disk_format_empty(uint8_t *    diskBuf,
                           size_t       bufSize,
                           bool         isD81,
                           const char * diskName,
                           const char * diskId)
{
    if (!diskBuf) {
        return false;
    }
    const size_t expectedSize = isD81 ? 819200u : 174848u;
    if (bufSize < expectedSize) {
        return false;
    }
    memset(diskBuf, 0, expectedSize);

    const char * safeName = (diskName && diskName[0]) ? diskName : "C64 DISK";
    const char * safeId   = (diskId && diskId[0]) ? diskId : "01";
    const size_t nLen     = strlen(safeName);

    if (!isD81) {
        const long offBam = c64_disk_track_sector_offset(false, 18, 0);
        const long offDir = c64_disk_track_sector_offset(false, 18, 1);
        if (offBam < 0 || offDir < 0) {
            return false;
        }
        uint8_t * bam = &diskBuf[offBam];
        bam[0] = 18;
        bam[1] = 1;
        bam[2] = 'A';
        for (uint8_t t = 1; t <= D64_MAX_WRITE_TRACK; ++t) {
            const uint8_t spt = d64_sectors_per_track(t);
            uint8_t * e = &bam[4 * t];
            e[0] = spt;
            for (uint8_t s = 0; s < spt; ++s) {
                e[1 + (s / 8)] |= static_cast<uint8_t>(1u << (s % 8));
            }
        }
        uint8_t dummyBam2[256] = {};
        bam_set_sector(false, bam, dummyBam2, 18, 0, false);
        bam_set_sector(false, bam, dummyBam2, 18, 1, false);

        memset(&bam[0x90], 0xA0, 27);
        for (size_t i = 0; i < 16 && i < nLen; ++i) {
            bam[0x90 + i] = static_cast<uint8_t>(safeName[i]);
        }
        bam[0xA2] = static_cast<uint8_t>(safeId[0]);
        bam[0xA3] = static_cast<uint8_t>(safeId[1] ? safeId[1] : ' ');
        bam[0xA5] = '2';
        bam[0xA6] = 'A';

        diskBuf[offDir + 0] = 0;
        diskBuf[offDir + 1] = 0xFF;
        return true;
    }

    const long offHdr  = c64_disk_track_sector_offset(true, 40, 0);
    const long offBam1 = c64_disk_track_sector_offset(true, 40, 1);
    const long offBam2 = c64_disk_track_sector_offset(true, 40, 2);
    const long offDir  = c64_disk_track_sector_offset(true, 40, 3);
    if (offHdr < 0 || offBam1 < 0 || offBam2 < 0 || offDir < 0) {
        return false;
    }

    uint8_t * hdr  = &diskBuf[offHdr];
    uint8_t * bam1 = &diskBuf[offBam1];
    uint8_t * bam2 = &diskBuf[offBam2];

    hdr[0] = 40;
    hdr[1] = 3;
    hdr[2] = 'D';
    memset(&hdr[0x04], 0xA0, 25);
    for (size_t i = 0; i < 16 && i < nLen; ++i) {
        hdr[0x04 + i] = static_cast<uint8_t>(safeName[i]);
    }
    hdr[0x16] = static_cast<uint8_t>(safeId[0]);
    hdr[0x17] = static_cast<uint8_t>(safeId[1] ? safeId[1] : ' ');
    hdr[0x19] = '3';
    hdr[0x1A] = 'D';

    bam1[0] = 40; bam1[1] = 2; bam1[2] = 'D'; bam1[3] = 0xBB;
    bam1[4] = hdr[0x16]; bam1[5] = hdr[0x17]; bam1[6] = 0xC0;
    bam2[0] = 0; bam2[1] = 0xFF; bam2[2] = 'D'; bam2[3] = 0xBB;
    bam2[4] = hdr[0x16]; bam2[5] = hdr[0x17]; bam2[6] = 0xC0;

    for (uint8_t t = 1; t <= D81_MAX_WRITE_TRACK; ++t) {
        uint8_t * e = (t <= 40) ? &bam1[0x10 + (t - 1) * 6] : &bam2[0x10 + (t - 41) * 6];
        e[0] = 40;
        memset(&e[1], 0xFF, 5);
    }
    for (uint8_t s = 0; s <= 3; ++s) {
        bam_set_sector(true, bam1, bam2, 40, s, false);
    }

    diskBuf[offDir + 0] = 0;
    diskBuf[offDir + 1] = 0xFF;
    return true;
}

} // extern "C"
