#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include "esp_attr.h"

#define MALLOC_CAP_SPIRAM   (1u << 0)
#define MALLOC_CAP_8BIT     (1u << 1)
#define MALLOC_CAP_INTERNAL (1u << 2)

#ifdef __cplusplus
extern "C" {
#endif

static inline void * heap_caps_malloc(size_t size, uint32_t caps)
{
    (void)caps;
    return malloc(size);
}

static inline void * heap_caps_calloc(size_t n, size_t size, uint32_t caps)
{
    (void)caps;
    return calloc(n, size);
}

static inline void heap_caps_free(void * ptr)
{
    free(ptr);
}

#ifdef __cplusplus
}
#endif
