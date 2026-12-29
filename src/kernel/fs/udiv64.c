/* SPDX-License-Identifier: GPL-2.0-or-later */
/* 64-битное деление для i686: libgcc с ядром не линкуется, а FatFs оно нужно. */
#ifdef __i386__
#include <stdint.h>

static uint64_t divmod(uint64_t n, uint64_t d, uint64_t *rem) {
    uint64_t q = 0, r = 0;
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1);
        if (r >= d) { r -= d; q |= 1ULL << i; }
    }
    if (rem) *rem = r;
    return q;
}

uint64_t __udivdi3(uint64_t n, uint64_t d) { return divmod(n, d, 0); }
uint64_t __umoddi3(uint64_t n, uint64_t d) { uint64_t r; divmod(n, d, &r); return r; }
#endif
