#include "cartridge.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "cpu.h"
#include "vic.h"

static const char * TAG = "c64_cart";

static constexpr int CART_MAX_BANKS = 128; // Up to 1 MB (128 x 8 KB)

enum CartHwType : uint16_t {
    CART_NORMAL      = 0,
    CART_SIMONS      = 4,
    CART_OCEAN       = 5,
    CART_C64GS       = 15,
    CART_DINAMIC     = 17,
    CART_MAGIC_DESK  = 19,
    CART_EASYFLASH   = 32,
};

struct CartState {
    bool      loaded;
    uint16_t  hwType;
    uint8_t   hdrExrom;
    uint8_t   hdrGame;
    uint8_t   exrom;
    uint8_t   game;
    uint8_t   curBank;
    uint16_t  numBanksPopulated;
    uint8_t   oceanBankMask;
    char      name[33];
    uint8_t * roml[CART_MAX_BANKS];
    uint8_t * romh[CART_MAX_BANKS];
    uint8_t   efRam[256];
};

EXT_RAM_BSS_ATTR static CartState s_cart;

static inline uint16_t read_be16(const uint8_t * p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint32_t read_be32(const uint8_t * p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static bool cart_is_supported_type(uint16_t hwType)
{
    switch (hwType) {
        case CART_NORMAL:
        case CART_SIMONS:
        case CART_OCEAN:
        case CART_C64GS:
        case CART_DINAMIC:
        case CART_MAGIC_DESK:
        case CART_EASYFLASH:
            return true;
        default:
            return false;
    }
}

static uint8_t * cart_alloc_bank(void)
{
    uint8_t * p = static_cast<uint8_t *>(
        heap_caps_malloc(8192, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
    );
    if (!p) {
        p = static_cast<uint8_t *>(malloc(8192));
    }
    if (p) {
        memset(p, 0xFF, 8192);
    }
    return p;
}

static void cart_free_banks(CartState & st)
{
    for (int i = 0; i < CART_MAX_BANKS; ++i) {
        if (st.romh[i] && st.romh[i] != st.roml[i]) {
            free(st.romh[i]);
        }
        if (st.roml[i]) {
            free(st.roml[i]);
        }
        st.roml[i] = nullptr;
        st.romh[i] = nullptr;
    }
}

static void cart_sync_cpu_mapping(void)
{
    if (!s_cart.loaded) {
        cpu.cartActive  = 0;
        cpu._exrom      = 1;
        cpu._game       = 1;
        cpu.cartRomL    = nullptr;
        cpu.cartRomH    = nullptr;
        cpu.rdFastLimit = 0xA000u;
        cpu.wrFastSpan  = 0xCF00u;
        vic_adrchange();
        return;
    }

    const uint8_t b = (s_cart.curBank < CART_MAX_BANKS) ? s_cart.curBank : 0;
    cpu.cartActive = 1;
    cpu._exrom     = s_cart.exrom ? 1 : 0;
    cpu._game      = s_cart.game ? 1 : 0;
    cpu.cartRomL   = s_cart.roml[b];
    cpu.cartRomH   = s_cart.romh[b];

    if (s_cart.exrom && !s_cart.game) {
        /* Ultimax mode: only $0000..$0FFF is C64 internal RAM */
        cpu.rdFastLimit = 0x1000u;
        cpu.wrFastSpan  = 0x0F00u; // $0100..$0FFF fast write, >= $1000 hits write6502_slow
    } else if (!s_cart.exrom) {
        /* 8 KB ($8000) or 16 KB ($8000 + $A000) mode */
        cpu.rdFastLimit = 0x8000u;
        cpu.wrFastSpan  = 0xCF00u;
    } else {
        /* Cartridge hidden / disabled (EXROM=1, GAME=1) */
        cpu.rdFastLimit = 0xA000u;
        cpu.wrFastSpan  = 0xCF00u;
    }
    vic_adrchange();
}

static void cart_set_err(char * errMsg, size_t errCap, const char * text)
{
    if (errMsg && errCap > 0) {
        snprintf(errMsg, errCap, "%s", text ? text : "");
    }
}

static bool cart_read_exact(FILE * f, uint8_t * dst, size_t len)
{
    return fread(dst, 1, len, f) == len;
}

static bool cart_skip_bytes(FILE * f, uint32_t count)
{
    if (count == 0) {
        return true;
    }
    return fseek(f, (long)count, SEEK_CUR) == 0;
}

extern "C" {

const char * cart_get_type_name(uint16_t hwType)
{
    switch (hwType) {
        case CART_NORMAL:     return "Generic";
        case CART_SIMONS:     return "Simons BASIC";
        case CART_OCEAN:      return "Ocean Type 1";
        case CART_C64GS:      return "C64GS";
        case CART_DINAMIC:    return "Dinamic";
        case CART_MAGIC_DESK: return "Magic Desk";
        case CART_EASYFLASH:  return "EasyFlash";
        default:              return "Unknown";
    }
}

bool cart_is_loaded(void)
{
    return s_cart.loaded;
}

const char * cart_get_name(void)
{
    return s_cart.loaded ? s_cart.name : "";
}

uint16_t cart_get_type(void)
{
    return s_cart.loaded ? s_cart.hwType : 0;
}

void cart_reset(void)
{
    if (!s_cart.loaded) {
        cart_sync_cpu_mapping();
        return;
    }

    s_cart.curBank = 0;
    memset(s_cart.efRam, 0, sizeof(s_cart.efRam));

    switch (s_cart.hwType) {
        case CART_NORMAL:
            s_cart.exrom = s_cart.hdrExrom;
            s_cart.game  = s_cart.hdrGame;
            break;
        case CART_SIMONS:
            s_cart.exrom = 0;
            s_cart.game  = 0;
            break;
        case CART_OCEAN:
            if (s_cart.numBanksPopulated > 32) {
                /* 512 KB Ocean Type 1 starts in 8 KB mode */
                s_cart.exrom = 0;
                s_cart.game  = 1;
            } else {
                s_cart.exrom = s_cart.hdrExrom ? 1 : 0;
                s_cart.game  = s_cart.hdrGame ? 1 : 0;
                if (s_cart.exrom && s_cart.game) {
                    s_cart.exrom = 0;
                    s_cart.game  = 0;
                }
            }
            break;
        case CART_C64GS:
        case CART_DINAMIC:
        case CART_MAGIC_DESK:
            s_cart.exrom = 0;
            s_cart.game  = 1;
            break;
        case CART_EASYFLASH:
            /* EasyFlash always boots in Ultimax mode (EXROM=1, GAME=0, bank 0) */
            s_cart.exrom = 1;
            s_cart.game  = 0;
            break;
        default:
            s_cart.exrom = 1;
            s_cart.game  = 1;
            break;
    }

    cart_sync_cpu_mapping();
}

void cart_unload(void)
{
    if (!s_cart.loaded) {
        return;
    }
    ESP_LOGI(TAG, "Unloading CRT '%s' (type=%u)", s_cart.name, (unsigned)s_cart.hwType);
    cart_free_banks(s_cart);
    memset(&s_cart, 0, sizeof(s_cart));
    cart_sync_cpu_mapping();
}

bool cart_load_crt(const char * path, char * errMsg, size_t errCap)
{
    cart_set_err(errMsg, errCap, "");
    if (!path || path[0] == '\0') {
        cart_set_err(errMsg, errCap, "Invalid CRT path");
        return false;
    }

    FILE * f = fopen(path, "rb");
    if (!f) {
        cart_set_err(errMsg, errCap, "Cannot open CRT file");
        return false;
    }

    uint8_t hdr[64];
    if (!cart_read_exact(f, hdr, sizeof(hdr))) {
        fclose(f);
        cart_set_err(errMsg, errCap, "Invalid CRT header");
        return false;
    }
    if (memcmp(hdr, "C64 CARTRIDGE   ", 16) != 0) {
        fclose(f);
        cart_set_err(errMsg, errCap, "Not a CRT file");
        return false;
    }

    const uint32_t hdrLen = read_be32(&hdr[16]);
    const uint16_t hwType = read_be16(&hdr[22]);
    if (hdrLen < 64 || hdrLen > 4096) {
        fclose(f);
        cart_set_err(errMsg, errCap, "Invalid CRT header length");
        return false;
    }
    if (!cart_is_supported_type(hwType)) {
        fclose(f);
        char msg[40];
        snprintf(msg, sizeof(msg), "Unsupported CRT type %u", (unsigned)hwType);
        cart_set_err(errMsg, errCap, msg);
        return false;
    }

    if (hdrLen > 64 && !cart_skip_bytes(f, hdrLen - 64)) {
        fclose(f);
        cart_set_err(errMsg, errCap, "CRT seek error");
        return false;
    }

#ifdef ESP_PLATFORM
    CartState * tmp = static_cast<CartState *>(
        heap_caps_calloc(1, sizeof(CartState), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
    );
    if (!tmp) {
        tmp = static_cast<CartState *>(calloc(1, sizeof(CartState)));
    }
#else
    CartState * tmp = static_cast<CartState *>(calloc(1, sizeof(CartState)));
#endif
    if (!tmp) {
        fclose(f);
        cart_set_err(errMsg, errCap, "Out of memory");
        return false;
    }

    tmp->hwType   = hwType;
    tmp->hdrExrom = hdr[24] ? 1 : 0;
    tmp->hdrGame  = hdr[25] ? 1 : 0;
    memcpy(tmp->name, &hdr[32], 32);
    tmp->name[32] = '\0';
    for (int i = 31; i >= 0; --i) {
        const uint8_t ch = (uint8_t)tmp->name[i];
        if (ch == 0 || ch == ' ' || ch == 0xA0) {
            tmp->name[i] = '\0';
        } else {
            break;
        }
    }
    if (tmp->name[0] == '\0') {
        const char * base = strrchr(path, '/');
        snprintf(tmp->name, sizeof(tmp->name), "%.32s", base ? (base + 1) : path);
    }

    uint32_t chipsLoaded = 0;
    uint32_t totalRomBytes = 0;
    bool hasAnyRomL = false;
    bool hasAnyRomH = false;
    uint16_t maxBankPlusOne = 0;
    bool loadErr = false;

    uint8_t chipHdr[16];
    while (fread(chipHdr, 1, sizeof(chipHdr), f) == sizeof(chipHdr)) {
        if (memcmp(chipHdr, "CHIP", 4) != 0) {
            break;
        }
        const uint32_t pktLen   = read_be32(&chipHdr[4]);
        const uint16_t bank     = read_be16(&chipHdr[10]);
        const uint16_t loadAddr = read_be16(&chipHdr[12]);
        const uint16_t romSize  = read_be16(&chipHdr[14]);

        if (pktLen < 16) {
            loadErr = true;
            cart_set_err(errMsg, errCap, "Corrupt CHIP packet");
            break;
        }

        const uint32_t payloadInFile = pktLen - 16u;
        const uint32_t dataBytes     = (romSize < payloadInFile) ? romSize : payloadInFile;

        if (bank >= CART_MAX_BANKS || dataBytes == 0) {
            if (!cart_skip_bytes(f, payloadInFile)) {
                loadErr = true;
                cart_set_err(errMsg, errCap, "CRT read error");
                break;
            }
            continue;
        }

        if (hwType == CART_OCEAN) {
            if (!tmp->roml[bank]) {
                tmp->roml[bank] = cart_alloc_bank();
                if (!tmp->roml[bank]) {
                    loadErr = true;
                    cart_set_err(errMsg, errCap, "PSRAM alloc failed");
                    break;
                }
            }
            const size_t nCopy = (dataBytes <= 8192u) ? (size_t)dataBytes : 8192u;
            if (!cart_read_exact(f, tmp->roml[bank], nCopy) ||
                !cart_skip_bytes(f, payloadInFile - (uint32_t)nCopy)) {
                loadErr = true;
                cart_set_err(errMsg, errCap, "CRT read error");
                break;
            }
            hasAnyRomL = true;
            totalRomBytes += (uint32_t)nCopy;
            ++chipsLoaded;
            if ((uint16_t)(bank + 1u) > maxBankPlusOne) {
                maxBankPlusOne = (uint16_t)(bank + 1u);
            }
            continue;
        }

        if (loadAddr == 0x8000u) {
            if (!tmp->roml[bank]) {
                tmp->roml[bank] = cart_alloc_bank();
                if (!tmp->roml[bank]) {
                    loadErr = true;
                    cart_set_err(errMsg, errCap, "PSRAM alloc failed");
                    break;
                }
            }
            const size_t nLow = (dataBytes <= 8192u) ? (size_t)dataBytes : 8192u;
            if (!cart_read_exact(f, tmp->roml[bank], nLow)) {
                loadErr = true;
                cart_set_err(errMsg, errCap, "CRT read error");
                break;
            }
            hasAnyRomL = true;
            uint32_t consumed = (uint32_t)nLow;

            if (dataBytes > 8192u) {
                if (!tmp->romh[bank]) {
                    tmp->romh[bank] = cart_alloc_bank();
                    if (!tmp->romh[bank]) {
                        loadErr = true;
                        cart_set_err(errMsg, errCap, "PSRAM alloc failed");
                        break;
                    }
                }
                size_t nHigh = (size_t)(dataBytes - 8192u);
                if (nHigh > 8192u) {
                    nHigh = 8192u;
                }
                if (!cart_read_exact(f, tmp->romh[bank], nHigh)) {
                    loadErr = true;
                    cart_set_err(errMsg, errCap, "CRT read error");
                    break;
                }
                hasAnyRomH = true;
                consumed += (uint32_t)nHigh;
            }
            if (!cart_skip_bytes(f, payloadInFile - consumed)) {
                loadErr = true;
                cart_set_err(errMsg, errCap, "CRT read error");
                break;
            }
            totalRomBytes += consumed;
            ++chipsLoaded;
            if ((uint16_t)(bank + 1u) > maxBankPlusOne) {
                maxBankPlusOne = (uint16_t)(bank + 1u);
            }
        } else if (loadAddr == 0xA000u || loadAddr == 0xE000u || loadAddr == 0xF000u) {
            if (!tmp->romh[bank]) {
                tmp->romh[bank] = cart_alloc_bank();
                if (!tmp->romh[bank]) {
                    loadErr = true;
                    cart_set_err(errMsg, errCap, "PSRAM alloc failed");
                    break;
                }
            }
            const size_t dstOff = (loadAddr == 0xF000u) ? 0x1000u : 0u;
            const size_t maxDst = 8192u - dstOff;
            const size_t nCopy  = (dataBytes <= maxDst) ? (size_t)dataBytes : maxDst;
            if (!cart_read_exact(f, tmp->romh[bank] + dstOff, nCopy) ||
                !cart_skip_bytes(f, payloadInFile - (uint32_t)nCopy)) {
                loadErr = true;
                cart_set_err(errMsg, errCap, "CRT read error");
                break;
            }
            /* Mirror 4 KB Ultimax ROMH image so both $E000 and $F000 (vectors at $FFFA-$FFFF) work */
            if (nCopy <= 4096u) {
                if (loadAddr == 0xF000u) {
                    memcpy(tmp->romh[bank], tmp->romh[bank] + 0x1000u, nCopy);
                } else if (loadAddr == 0xE000u) {
                    memcpy(tmp->romh[bank] + 0x1000u, tmp->romh[bank], nCopy);
                }
            }
            hasAnyRomH = true;
            totalRomBytes += (uint32_t)nCopy;
            ++chipsLoaded;
            if ((uint16_t)(bank + 1u) > maxBankPlusOne) {
                maxBankPlusOne = (uint16_t)(bank + 1u);
            }
        } else {
            if (!cart_skip_bytes(f, payloadInFile)) {
                loadErr = true;
                cart_set_err(errMsg, errCap, "CRT read error");
                break;
            }
        }
    }

    fclose(f);

    if (loadErr || chipsLoaded == 0) {
        if (!loadErr) {
            cart_set_err(errMsg, errCap, "Empty or unreadable CRT");
        }
        cart_free_banks(*tmp);
        free(tmp);
        return false;
    }

    tmp->numBanksPopulated = maxBankPlusOne;

    /* Ocean Type 1 mirrors ROML banks at $A000..$BFFF when GAME=0 */
    if (hwType == CART_OCEAN) {
        for (int i = 0; i < CART_MAX_BANKS; ++i) {
            if (tmp->roml[i]) {
                tmp->romh[i] = tmp->roml[i];
            }
        }
        uint8_t mask = 0;
        if (maxBankPlusOne > 0 && (maxBankPlusOne & (maxBankPlusOne - 1u)) == 0) {
            mask = (uint8_t)(maxBankPlusOne - 1u);
        } else {
            mask = 0x3Fu;
        }
        tmp->oceanBankMask = mask;
    }

    /* Infer EXROM/GAME for Generic CRTs whose header leaves both inactive (1/1) */
    if (hwType == CART_NORMAL && tmp->hdrExrom && tmp->hdrGame) {
        if (hasAnyRomL && hasAnyRomH) {
            tmp->hdrExrom = 0;
            tmp->hdrGame  = 0;
        } else if (hasAnyRomL) {
            tmp->hdrExrom = 0;
            tmp->hdrGame  = 1;
        } else if (hasAnyRomH) {
            tmp->hdrExrom = 1;
            tmp->hdrGame  = 0;
        }
    }

    tmp->loaded = true;

    /* Commit: free previous cartridge only after the new one succeeded */
    cart_free_banks(s_cart);
    memcpy(&s_cart, tmp, sizeof(CartState));
    free(tmp);

    cart_reset();
    ESP_LOGI(TAG, "Loaded CRT \"%s\" | type=%u (%s) | %u CHIPs (%u KB) | EXROM=%u GAME=%u",
             s_cart.name, (unsigned)s_cart.hwType, cart_get_type_name(s_cart.hwType),
             (unsigned)chipsLoaded, (unsigned)(totalRomBytes / 1024u),
             (unsigned)s_cart.exrom, (unsigned)s_cart.game);
    return true;
}

uint8_t cart_io1_read(uint16_t address)
{
    if (!s_cart.loaded) {
        return 0xFF;
    }

    switch (s_cart.hwType) {
        case CART_SIMONS:
            /* Read from $DE00..$DEFF switches Simons' BASIC to 8 KB mode */
            s_cart.exrom = 0;
            s_cart.game  = 1;
            cart_sync_cpu_mapping();
            return 0x00;

        case CART_C64GS:
            /* Reading IO1 selects bank 0 */
            s_cart.curBank = 0;
            cart_sync_cpu_mapping();
            return 0xFF;

        case CART_DINAMIC: {
            const uint8_t bank = (uint8_t)(address & 0x0Fu);
            s_cart.curBank = bank;
            cart_sync_cpu_mapping();
            return 0xFF;
        }

        case CART_EASYFLASH:
            /* EasyFlash IO1 registers are write-only */
            return 0x00;

        default:
            return 0xFF;
    }
}

void cart_io1_write(uint16_t address, uint8_t value)
{
    if (!s_cart.loaded) {
        return;
    }

    switch (s_cart.hwType) {
        case CART_SIMONS:
            /* Write to $DE00..$DEFF switches Simons' BASIC to 16 KB mode */
            s_cart.exrom = 0;
            s_cart.game  = 0;
            cart_sync_cpu_mapping();
            break;

        case CART_OCEAN: {
            uint8_t bank = (uint8_t)(value & 0x3Fu);
            if (s_cart.oceanBankMask != 0 && s_cart.numBanksPopulated > 0 &&
                bank >= s_cart.numBanksPopulated) {
                bank &= s_cart.oceanBankMask;
            }
            s_cart.curBank = bank;
            cart_sync_cpu_mapping();
            break;
        }

        case CART_C64GS:
            s_cart.curBank = (uint8_t)(address & 0x3Fu);
            cart_sync_cpu_mapping();
            break;

        case CART_MAGIC_DESK:
            if (value & 0x80u) {
                s_cart.exrom = 1;
                s_cart.game  = 1;
            } else {
                s_cart.exrom   = 0;
                s_cart.game    = 1;
                s_cart.curBank = (uint8_t)(value & 0x7Fu);
            }
            cart_sync_cpu_mapping();
            break;

        case CART_EASYFLASH:
            if ((address & 0x02u) == 0) {
                /* $DE00: Bank register (0..63) */
                s_cart.curBank = (uint8_t)(value & 0x3Fu);
            } else {
                /* $DE02: Control register (bit 2=GAME mode, bit 1=/EXROM, bit 0=GAME when enabled) */
                s_cart.exrom = (value & 0x02u) ? 0 : 1;
                s_cart.game  = (value & 0x04u) ? ((value & 0x01u) ? 0 : 1) : 0;
            }
            cart_sync_cpu_mapping();
            break;

        default:
            break;
    }
}

uint8_t cart_io2_read(uint16_t address)
{
    if (s_cart.loaded && s_cart.hwType == CART_EASYFLASH) {
        return s_cart.efRam[address & 0xFFu];
    }
    return 0xFF;
}

void cart_io2_write(uint16_t address, uint8_t value)
{
    if (s_cart.loaded && s_cart.hwType == CART_EASYFLASH) {
        s_cart.efRam[address & 0xFFu] = value;
    }
}

void cart_get_snapshot_state(CartSnapshotState * out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!s_cart.loaded) {
        return;
    }
    out->loaded  = 1;
    out->exrom   = s_cart.exrom ? 1 : 0;
    out->game    = s_cart.game ? 1 : 0;
    out->curBank = s_cart.curBank;
    out->hwType  = s_cart.hwType;
    memcpy(out->efRam, s_cart.efRam, sizeof(out->efRam));
}

bool cart_restore_snapshot_state(const CartSnapshotState * in)
{
    if (!in) {
        return false;
    }
    if (!in->loaded) {
        if (s_cart.loaded) {
            cart_unload();
        } else {
            cart_sync_cpu_mapping();
        }
        return true;
    }
    if (!s_cart.loaded || s_cart.hwType != in->hwType) {
        return false;
    }
    s_cart.exrom   = in->exrom ? 1 : 0;
    s_cart.game    = in->game ? 1 : 0;
    s_cart.curBank = in->curBank;
    memcpy(s_cart.efRam, in->efRam, sizeof(s_cart.efRam));
    cart_sync_cpu_mapping();
    return true;
}

} // extern "C"
