#pragma once
/* Force-included: newlib has these, older glibc needs help. */
#include <string.h>
#if defined(__GLIBC__) && !__GLIBC_PREREQ(2, 38)
static inline size_t strlcpy(char *out, const char *in, size_t size)
{
    const size_t length = strlen(in);
    if (size) {
        const size_t copy = length < size - 1 ? length : size - 1;
        memcpy(out, in, copy);
        out[copy] = '\0';
    }
    return length;
}
#endif
