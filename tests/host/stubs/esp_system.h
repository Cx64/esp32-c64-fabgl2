#pragma once

#include <stdlib.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline void esp_restart(void)
{
    abort();
}

#ifdef __cplusplus
}
#endif
