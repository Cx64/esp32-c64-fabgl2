#pragma once

#include <stdbool.h>
#include <stdint.h>

extern uint8_t  g_hostFramebuffer[200][320];
extern uint32_t g_hostVsyncCount;
extern uint16_t g_hostJoyMask;
extern uint8_t  g_hostKbdMatrix[8];
extern bool     g_hostRestoreNmi;
extern bool     g_hostColdReset;
extern uint64_t g_hostAudioSamples;

typedef int (*HostKernalSaveFn)(const char *    req_name,
                                uint8_t         req_len,
                                uint8_t         secondary_addr,
                                uint16_t        start_addr,
                                uint32_t        data_len,
                                const uint8_t * ram64k);
extern HostKernalSaveFn g_hostKernalSaveFn;

void host_stubs_reset(void);
