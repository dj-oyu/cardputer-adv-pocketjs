#pragma once

#include <stdint.h>

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

#if (defined(CONFIG_IDF_TARGET_ESP32S3) && !defined(KSN_PROC_HOST_TEST)) || defined(KSN_PIE_FILL_MODEL)
/* The caller seeds the first aligned destination pixel. Broadcasting from
 * the output avoids a stack vector or a persistent colour table. Owner task
 * only: PIE is coprocessor 3. blocks is positive and dst is 16-byte aligned. */
static void __attribute__((noinline)) fill565_blocks(uint16_t *dst, unsigned blocks) {
#ifdef KSN_PIE_FILL_MODEL
    uint16_t color = *dst;
    for (unsigned i = 0; i < blocks * 8; i++) dst[i] = color;
#else
    __asm__ volatile(
        "ee.vldbc.16 q0, %[dst]\n"
        "loopgtz %[blocks], 1f\n"
        "  ee.vst.128.ip q0, %[dst], 16\n"
        "1:\n"
        : [dst] "+&a"(dst)
        : [blocks] "a"(blocks)
        : "memory");
#endif
}
#endif

static inline void fill565(uint16_t *dst, unsigned count, uint16_t color) {
#if (defined(CONFIG_IDF_TARGET_ESP32S3) && !defined(KSN_PROC_HOST_TEST)) || defined(KSN_PIE_FILL_MODEL)
    /* PIE rounds the address down; peel up to seven pixels before using it. */
    while (count && ((uintptr_t)dst & 15u)) {
        *dst++ = color;
        count--;
    }
    unsigned blocks = count / 8;
    if (blocks) {
        *dst = color;
        fill565_blocks(dst, blocks);
        dst += blocks * 8;
        count %= 8;
    }
#endif
    while (count--) *dst++ = color;
}
