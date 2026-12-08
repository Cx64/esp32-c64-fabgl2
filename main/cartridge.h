#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Load a C64 .CRT cartridge image from MicroSD into PSRAM banks.
 * On failure, leaves any previously loaded cartridge untouched and writes
 * a concise human-readable error into errMsg. */
bool cart_load_crt(const char * path, char * errMsg, size_t errCap);

/* Unload any active cartridge, free its PSRAM banks, and restore normal C64 PLA mapping. */
void cart_unload(void);

/* Reset cartridge banking/lines for a cold/PLA reset (or configure no-cart defaults). */
void cart_reset(void);

bool         cart_is_loaded(void);
const char * cart_get_name(void);
uint16_t     cart_get_type(void);
const char * cart_get_type_name(uint16_t hwType);

/* Cartridge I/O1 ($DE00-$DEFF) and I/O2 ($DF00-$DFFF) hooks */
uint8_t cart_io1_read(uint16_t address);
void    cart_io1_write(uint16_t address, uint8_t value);
uint8_t cart_io2_read(uint16_t address);
void    cart_io2_write(uint16_t address, uint8_t value);

typedef struct {
    uint8_t  loaded;
    uint8_t  exrom;
    uint8_t  game;
    uint8_t  curBank;
    uint16_t hwType;
    uint16_t reserved;
    uint8_t  efRam[256];
} CartSnapshotState;

void cart_get_snapshot_state(CartSnapshotState * out);
bool cart_restore_snapshot_state(const CartSnapshotState * in);

#ifdef __cplusplus
}
#endif
