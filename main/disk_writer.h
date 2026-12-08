#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "c64_media_utils.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef bool (*c64_sector_write_fn)(void * ctx, uint8_t track, uint8_t sector, const uint8_t in256[256]);

typedef enum {
    C64_DISK_OK            = 0,
    C64_DISK_ERR_SYNTAX    = 30,
    C64_DISK_ERR_NOT_FOUND = 62,
    C64_DISK_ERR_EXISTS    = 63,
    C64_DISK_ERR_FULL      = 72,
    C64_DISK_ERR_IO        = 74
} C64DiskErr;

typedef struct {
    uint8_t petsciiName[17]; /* Null-terminated raw PETSCII filename (max 16 chars) */
    uint8_t nameLen;
    uint8_t fileType;        /* 1 = SEQ, 2 = PRG, 3 = USR */
    bool    replace;         /* '@' overwrite prefix present */
    bool    isWrite;         /* ',W' mode suffix present */
    bool    hasExplicitType; /* ',P' / ',S' / ',U' suffix present */
} C64SaveSpec;

/* Parse CBM DOS filename syntax (optional '@' prefix, '0:'/'1:'/':' drive prefix,
 * and ',P'/ ',S'/ ',U'/ ',R'/ ',W' type/direction modifiers). */
bool c64_parse_cbm_save_spec(const char * rawSpec, size_t rawLen, uint8_t defaultType, C64SaveSpec * outSpec);

/* Convert a 1..16 byte PETSCII filename into a safe FAT32 basename on MicroSD,
 * optionally appending defaultExt (e.g. ".prg") if not already present. */
bool c64_sanitize_sd_filename(const uint8_t * petsciiName,
                              uint8_t         petsciiLen,
                              const char *    defaultExt,
                              char *          outName,
                              size_t          outCap);

/* Save a standalone file directly to dirPath on MicroSD (or host path). */
bool c64_save_standalone_file(const char *    dirPath,
                              const uint8_t * petsciiName,
                              uint8_t         petsciiLen,
                              const char *    defaultExt,
                              const uint8_t * prefix,
                              uint32_t        prefixLen,
                              const uint8_t * data,
                              uint32_t        dataLen,
                              char *          outSavedPath,
                              size_t          outSavedPathCap);

/* Write (or overwrite when allowOverwrite=true) a file inside a mounted .D64 or .D81
 * image using the provided sector read/write callbacks. */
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
                               uint16_t *           outBlocks);

/* Scratch ('S0:PATTERN' / 'S:PATTERN') matching files inside a mounted .D64 or .D81 image. */
C64DiskErr c64_disk_scratch_file(bool                isD81,
                                 c64_sector_read_fn  readSec,
                                 c64_sector_write_fn writeSec,
                                 void *              ctx,
                                 const char *        pattern,
                                 uint8_t *           outScratched);

/* Format a preallocated buffer (174,848 B for D64, 819,200 B for D81) as an empty disk. */
bool c64_disk_format_empty(uint8_t *    diskBuf,
                           size_t       bufSize,
                           bool         isD81,
                           const char * diskName,
                           const char * diskId);

#ifdef __cplusplus
}
#endif
