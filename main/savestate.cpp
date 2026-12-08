#include "savestate.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "cartridge.h"
#include "cia1.h"
#include "cia2.h"
#include "cpu.h"
#include "vic.h"
#ifdef HAS_SND
#include "reSID.h"
#endif

static constexpr uint32_t SAVESTATE_VERSION = 1u;

struct SaveStateHeader {
    char     magic[4];
    uint32_t version;
    uint32_t payloadSize;
    uint32_t crc32;
    uint32_t flags;
    uint32_t reserved[3];
};

struct CiaSnapshotState {
    uint8_t R[0x10];
    uint8_t W[0x10];
    int32_t TOD;
    int32_t TODfrozenMillis;
    int32_t TODAlarm;
    uint8_t TODstopped;
    uint8_t TODfrozen;
    uint8_t pad[2];
};

struct C64SnapshotCore {
    /* CPU / PLA */
    uint16_t pc;
    uint8_t  sp;
    uint8_t  a;
    uint8_t  x;
    uint8_t  y;
    uint8_t  cpustatus;
    uint8_t  nmi;
    uint8_t  nmiLine;
    uint8_t  plaMode;
    uint8_t  exrom;
    uint8_t  game;
    uint8_t  exactTiming;
    uint8_t  pad0[3];
    int32_t  cyclesPending;
    uint32_t lineCycles;
    uint16_t lineCyclesAbs;
    uint16_t pad1;

    /* VIC-II */
    int32_t  intRasterLine;
    int32_t  rasterLine;
    uint16_t bank;
    uint16_t vcbase;
    uint8_t  rc;
    uint8_t  borderFlag;
    uint8_t  borderFlagH;
    uint8_t  idle;
    uint8_t  denLatch;
    uint8_t  badline;
    uint8_t  BAsignal;
    uint8_t  lineHasSprites;
    uint16_t spriteMinX;
    uint16_t spriteMaxX;
    int8_t   spriteCycles0_2;
    int8_t   spriteCycles3_7;
    int32_t  fgcollision;
    uint16_t videomatrix;
    uint8_t  vicR[0x40];
    uint8_t  lineMemChr[40];
    uint8_t  lineMemCol[40];
    uint8_t  colorRam[1024];

    /* CIA1 & CIA2 */
    CiaSnapshotState cia1;
    CiaSnapshotState cia2;

    /* SID shadow registers */
    uint8_t sidRegs[32];

    /* Cartridge mapper state */
    CartSnapshotState cart;
};

static uint32_t crc32_update(uint32_t crc, const void * data, size_t len)
{
    const uint8_t * p = static_cast<const uint8_t *>(data);
    crc = ~crc;
    for (size_t i = 0; i < len; ++i) {
        crc ^= p[i];
        for (int b = 0; b < 8; ++b) {
            const uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

static void set_err(char * errMsg, size_t errCap, const char * msg)
{
    if (errMsg && errCap > 0) {
        snprintf(errMsg, errCap, "%s", msg ? msg : "");
    }
}

static void capture_cia(const tcia & src, CiaSnapshotState * dst)
{
    memcpy(dst->R, src.R, sizeof(dst->R));
    memcpy(dst->W, src.W, sizeof(dst->W));
    dst->TOD             = src.TOD;
    dst->TODfrozenMillis = src.TODfrozenMillis;
    dst->TODAlarm        = src.TODAlarm;
    dst->TODstopped      = src.TODstopped;
    dst->TODfrozen       = src.TODfrozen;
    dst->pad[0]          = 0;
    dst->pad[1]          = 0;
}

static void restore_cia(const CiaSnapshotState * src, tcia & dst)
{
    memcpy(dst.R, src->R, sizeof(dst.R));
    memcpy(dst.W, src->W, sizeof(dst.W));
    dst.TOD             = src->TOD;
    dst.TODfrozenMillis = src->TODfrozenMillis;
    dst.TODAlarm        = src->TODAlarm;
    dst.TODstopped      = src->TODstopped;
    dst.TODfrozen       = src->TODfrozen;
}

void savestate_build_slot_path(const char * savesDir,
                               const char * gameName,
                               int          slot,
                               char *       outPath,
                               size_t       outCap)
{
    if (!outPath || outCap == 0) {
        return;
    }
    const char * dir = (savesDir && savesDir[0]) ? savesDir : "/sdcard/c64/saves";
    if (slot < 1) slot = 1;
    if (slot > SAVESTATE_NUM_SLOTS) slot = SAVESTATE_NUM_SLOTS;

    char rawName[64] = "";
    if (gameName && gameName[0]) {
        const char * slash = strrchr(gameName, '/');
        snprintf(rawName, sizeof(rawName), "%s", slash ? (slash + 1) : gameName);
    }
    char * dot = strrchr(rawName, '.');
    if (dot && dot != rawName) {
        *dot = '\0';
    }

    char stem[32];
    size_t outLen = 0;
    for (size_t i = 0; rawName[i] != '\0' && outLen < sizeof(stem) - 1; ++i) {
        const unsigned char c = (unsigned char)rawName[i];
        if (isalnum(c) || c == '_' || c == '-') {
            stem[outLen++] = (char)c;
        } else if (c == ' ' || c == '.') {
            if (outLen == 0 || stem[outLen - 1] != '_') {
                stem[outLen++] = '_';
            }
        }
    }
    while (outLen > 0 && stem[outLen - 1] == '_') {
        --outLen;
    }
    stem[outLen] = '\0';
    if (outLen == 0) {
        snprintf(stem, sizeof(stem), "basic");
    }

    snprintf(outPath, outCap, "%s/%s_s%d.c64s", dir, stem, slot);
}

bool savestate_slot_exists(const char * path, uint32_t * outSizeBytes)
{
    if (!path || path[0] == '\0') {
        if (outSizeBytes) *outSizeBytes = 0;
        return false;
    }
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
        if (outSizeBytes) *outSizeBytes = 0;
        return false;
    }
    if (outSizeBytes) {
        *outSizeBytes = (uint32_t)st.st_size;
    }
    return true;
}

bool savestate_save_file(const char * path, char * errMsg, size_t errCap)
{
    set_err(errMsg, errCap, "");
    if (!path || path[0] == '\0') {
        set_err(errMsg, errCap, "Invalid path");
        return false;
    }

    C64SnapshotCore * core = static_cast<C64SnapshotCore *>(calloc(1, sizeof(C64SnapshotCore)));
    if (!core) {
        set_err(errMsg, errCap, "Out of memory");
        return false;
    }

    core->pc            = cpu.pc;
    core->sp            = cpu.sp;
    core->a             = cpu.a;
    core->x             = cpu.x;
    core->y             = cpu.y;
    core->cpustatus     = cpu.cpustatus;
    core->nmi           = cpu.nmi;
    core->nmiLine       = cpu.nmiLine;
    core->plaMode       = cpu.plaMode;
    core->exrom         = cpu._exrom ? 1 : 0;
    core->game          = cpu._game ? 1 : 0;
    core->exactTiming   = cpu.exactTiming;
    core->cyclesPending = cpu.cyclesPending;
    core->lineCycles    = (uint32_t)cpu.lineCycles;
    core->lineCyclesAbs = cpu.lineCyclesAbs;

    core->intRasterLine   = cpu.vic.intRasterLine;
    core->rasterLine      = cpu.vic.rasterLine;
    core->bank            = cpu.vic.bank;
    core->vcbase          = cpu.vic.vcbase;
    core->rc              = cpu.vic.rc;
    core->borderFlag      = cpu.vic.borderFlag;
    core->borderFlagH     = cpu.vic.borderFlagH;
    core->idle            = cpu.vic.idle;
    core->denLatch        = cpu.vic.denLatch;
    core->badline         = cpu.vic.badline;
    core->BAsignal        = cpu.vic.BAsignal;
    core->lineHasSprites  = cpu.vic.lineHasSprites;
    core->spriteMinX      = cpu.vic.spriteMinX;
    core->spriteMaxX      = cpu.vic.spriteMaxX;
    core->spriteCycles0_2 = cpu.vic.spriteCycles0_2;
    core->spriteCycles3_7 = cpu.vic.spriteCycles3_7;
    core->fgcollision     = cpu.vic.fgcollision;
    core->videomatrix     = cpu.vic.videomatrix;
    memcpy(core->vicR, cpu.vic.R, sizeof(core->vicR));
    memcpy(core->lineMemChr, cpu.vic.lineMemChr, sizeof(core->lineMemChr));
    memcpy(core->lineMemCol, cpu.vic.lineMemCol, sizeof(core->lineMemCol));
    memcpy(core->colorRam, cpu.vic.COLORRAM, sizeof(core->colorRam));

    capture_cia(cpu.cia1, &core->cia1);
    capture_cia(cpu.cia2, &core->cia2);

#ifdef HAS_SND
    playSID.getRegs(core->sidRegs);
#endif
    cart_get_snapshot_state(&core->cart);

    uint32_t crc = 0;
    crc = crc32_update(crc, core, sizeof(C64SnapshotCore));
    crc = crc32_update(crc, cpu.RAM, RAMSIZE);

    SaveStateHeader hdr;
    memset(&hdr, 0, sizeof(hdr));
    memcpy(hdr.magic, "C64S", 4);
    hdr.version     = SAVESTATE_VERSION;
    hdr.payloadSize = (uint32_t)(sizeof(C64SnapshotCore) + RAMSIZE);
    hdr.crc32       = crc;

    FILE * f = fopen(path, "wb");
    if (!f) {
        free(core);
        set_err(errMsg, errCap, "Cannot write state file");
        return false;
    }

    bool ok = (fwrite(&hdr, 1, sizeof(hdr), f) == sizeof(hdr)) &&
              (fwrite(core, 1, sizeof(C64SnapshotCore), f) == sizeof(C64SnapshotCore));
    if (ok) {
        for (size_t off = 0; off < RAMSIZE; off += 1024u) {
            if (fwrite(cpu.RAM + off, 1, 1024u, f) != 1024u) {
                ok = false;
                break;
            }
        }
    }
    if (fflush(f) != 0) {
        ok = false;
    }
    fclose(f);
    free(core);

    if (!ok) {
        set_err(errMsg, errCap, "Write error");
        return false;
    }
    return true;
}

bool savestate_load_file(const char * path, char * errMsg, size_t errCap)
{
    set_err(errMsg, errCap, "");
    if (!path || path[0] == '\0') {
        set_err(errMsg, errCap, "Invalid path");
        return false;
    }

    FILE * f = fopen(path, "rb");
    if (!f) {
        set_err(errMsg, errCap, "Slot is empty");
        return false;
    }

    SaveStateHeader hdr;
    if (fread(&hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
        fclose(f);
        set_err(errMsg, errCap, "Truncated header");
        return false;
    }
    if (memcmp(hdr.magic, "C64S", 4) != 0 ||
        hdr.version != SAVESTATE_VERSION ||
        hdr.payloadSize != (uint32_t)(sizeof(C64SnapshotCore) + RAMSIZE)) {
        fclose(f);
        set_err(errMsg, errCap, "Incompatible state");
        return false;
    }

    C64SnapshotCore * core = static_cast<C64SnapshotCore *>(malloc(sizeof(C64SnapshotCore)));
    if (!core) {
        fclose(f);
        set_err(errMsg, errCap, "Out of memory");
        return false;
    }
    if (fread(core, 1, sizeof(C64SnapshotCore), f) != sizeof(C64SnapshotCore)) {
        free(core);
        fclose(f);
        set_err(errMsg, errCap, "Truncated state");
        return false;
    }

    /* Validate CRC32 across core + RAM BEFORE touching live machine state */
    uint32_t crc = crc32_update(0, core, sizeof(C64SnapshotCore));
    uint8_t chunk[1024];
    for (size_t off = 0; off < RAMSIZE; off += sizeof(chunk)) {
        if (fread(chunk, 1, sizeof(chunk), f) != sizeof(chunk)) {
            free(core);
            fclose(f);
            set_err(errMsg, errCap, "Truncated RAM data");
            return false;
        }
        crc = crc32_update(crc, chunk, sizeof(chunk));
    }
    if (crc != hdr.crc32) {
        free(core);
        fclose(f);
        set_err(errMsg, errCap, "Corrupt state (CRC)");
        return false;
    }

    /* Verify cartridge compatibility BEFORE overwriting machine state */
    if (!cart_restore_snapshot_state(&core->cart)) {
        free(core);
        fclose(f);
        set_err(errMsg, errCap, "Load matching CRT first!");
        return false;
    }

    if (fseek(f, (long)(sizeof(SaveStateHeader) + sizeof(C64SnapshotCore)), SEEK_SET) != 0) {
        free(core);
        fclose(f);
        set_err(errMsg, errCap, "Seek failed");
        return false;
    }
    for (size_t off = 0; off < RAMSIZE; off += 1024u) {
        if (fread(cpu.RAM + off, 1, 1024u, f) != 1024u) {
            free(core);
            fclose(f);
            set_err(errMsg, errCap, "RAM read error");
            return false;
        }
    }
    fclose(f);

    cpu.pc            = core->pc;
    cpu.sp            = core->sp;
    cpu.a             = core->a;
    cpu.x             = core->x;
    cpu.y             = core->y;
    cpu.cpustatus     = core->cpustatus;
    cpu.nmi           = core->nmi;
    cpu.nmiLine       = core->nmiLine;
    cpu.plaMode       = core->plaMode;
    cpu._exrom        = core->exrom ? 1 : 0;
    cpu._game         = core->game ? 1 : 0;
    cpu.exactTiming   = core->exactTiming;
    cpu.cyclesPending = core->cyclesPending;
    cpu.lineCycles    = core->lineCycles;
    cpu.lineCyclesAbs = core->lineCyclesAbs;

    cpu.vic.intRasterLine   = core->intRasterLine;
    cpu.vic.rasterLine      = core->rasterLine;
    cpu.vic.bank            = core->bank;
    cpu.vic.vcbase          = core->vcbase;
    cpu.vic.rc              = core->rc;
    cpu.vic.borderFlag      = core->borderFlag;
    cpu.vic.borderFlagH     = core->borderFlagH;
    cpu.vic.idle            = core->idle;
    cpu.vic.denLatch        = core->denLatch;
    cpu.vic.badline         = core->badline;
    cpu.vic.BAsignal        = core->BAsignal;
    cpu.vic.lineHasSprites  = core->lineHasSprites;
    cpu.vic.spriteMinX      = core->spriteMinX;
    cpu.vic.spriteMaxX      = core->spriteMaxX;
    cpu.vic.spriteCycles0_2 = core->spriteCycles0_2;
    cpu.vic.spriteCycles3_7 = core->spriteCycles3_7;
    cpu.vic.fgcollision     = core->fgcollision;
    cpu.vic.videomatrix     = core->videomatrix;
    memcpy(cpu.vic.R, core->vicR, sizeof(cpu.vic.R));
    memcpy(cpu.vic.lineMemChr, core->lineMemChr, sizeof(cpu.vic.lineMemChr));
    memcpy(cpu.vic.lineMemCol, core->lineMemCol, sizeof(cpu.vic.lineMemCol));
    memcpy(cpu.vic.COLORRAM, core->colorRam, sizeof(cpu.vic.COLORRAM));
    memset(cpu.vic.spriteLine, 0, sizeof(cpu.vic.spriteLine));
    for (int i = 0; i < 15; ++i) {
        cpu.vic.colors[i] = cpu.vic.palette[cpu.vic.R[0x20 + i] & 0x0Fu];
    }

    restore_cia(&core->cia1, cpu.cia1);
    restore_cia(&core->cia2, cpu.cia2);

#ifdef HAS_SND
    playSID.restoreRegs(core->sidRegs);
#endif

    /* Refresh VIC charset/bitmap pointers and CPU fast-path after state load */
    if (!core->cart.loaded) {
        cpu.rdFastLimit = 0xA000u;
        cpu.wrFastSpan  = 0xCF00u;
    }
    vic_adrchange();

    free(core);
    return true;
}
