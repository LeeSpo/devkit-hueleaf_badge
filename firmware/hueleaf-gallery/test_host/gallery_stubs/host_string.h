#pragma once
/* ESP-IDF provides strlcpy, but some host C libraries do not. */
#include <string.h>
static inline size_t host_strlcpy(char *dst, const char *src, size_t size)
{
    size_t len = strlen(src);
    if (size) {
        size_t copied = len < size ? len : size - 1;
        memcpy(dst, src, copied);
        dst[copied] = 0;
    }
    return len;
}
#undef strlcpy
#define strlcpy host_strlcpy
