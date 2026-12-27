#ifndef EDGE223_COPY_H
#define EDGE223_COPY_H
#include <stdint.h>
#include <string.h>

/* Separate storage only: job buffers, cache planes and ring uploads.
 * Issue 128 bytes per iteration in complete sequential stores. Never
 * read back the write-combined ring or touch bytes outside the span. */
static __attribute__((noinline)) void edge_copy_span(uint8_t *__restrict dst, const uint8_t *__restrict src, size_t bytes)
{
#ifdef __clang__
#pragma clang loop unroll(disable)
#endif
    while (bytes >= 128) {
#ifdef __clang__
        __builtin_memcpy_inline(dst, src, 32);
        __builtin_memcpy_inline(dst + 32, src + 32, 32);
        __builtin_memcpy_inline(dst + 64, src + 64, 32);
        __builtin_memcpy_inline(dst + 96, src + 96, 32);
#else
        __builtin_memcpy(dst, src, 128);
#endif
        dst += 128;
        src += 128;
        bytes -= 128;
    }
    if (bytes) memcpy(dst, src, bytes);
}
#endif
