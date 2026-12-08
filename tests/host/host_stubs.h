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

void host_stubs_reset(void);
