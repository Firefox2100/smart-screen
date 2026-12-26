#pragma once
#include <stdlib.h>
#define MALLOC_CAP_SPIRAM 0
static inline void *heap_caps_calloc(size_t count, size_t size, int caps)
{
    return calloc(count, size);
}
