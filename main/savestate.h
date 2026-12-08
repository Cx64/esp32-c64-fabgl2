#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

static constexpr int SAVESTATE_NUM_SLOTS = 4;

void savestate_build_slot_path(const char * savesDir,
                               const char * gameName,
                               int          slot,
                               char *       outPath,
                               size_t       outCap);

bool savestate_slot_exists(const char * path, uint32_t * outSizeBytes);
bool savestate_save_file(const char * path, char * errMsg, size_t errCap);
bool savestate_load_file(const char * path, char * errMsg, size_t errCap);

#ifdef __cplusplus
}
#endif
