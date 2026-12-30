/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Intel: цифровой термодатчик (MSR). AMD 10h-16h: северный мост, функция 3. */
#include "cputemp.h"
#include "pci.h"
#include <stdint.h>

static void cpuid(uint32_t leaf, uint32_t r[4]) {
    __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(0));
}
static uint64_t rdmsr(uint32_t msr) {
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}

int cpu_temperature(int *approx) {
    uint32_t r[4], id[4];
    *approx = 0;
    cpuid(0, r);
    uint32_t max = r[0], vendor = r[1];
    cpuid(1, id);
    int family = (id[0] >> 8) & 15, model = (id[0] >> 4) & 15;
    if (family == 6 || family == 15) model |= (id[0] >> 12) & 0xF0;
    if (family == 15) family += (id[0] >> 20) & 0xFF;

    if (vendor == 0x756E6547 && max >= 6) {            /* "Genu" */
        cpuid(6, r);
        if (!(r[0] & 1)) return -1;
        uint64_t st = rdmsr(0x19C);
        if (!(st & (1u << 31))) return -1;
        int tjmax = 0;
        /* MSR 0x1A2 есть с Nehalem; на более старых чтение вызывает #GP. */
        if (family == 6 && model >= 0x1A && model != 0x1C)
            tjmax = (rdmsr(0x1A2) >> 16) & 0xFF;
        if (!tjmax) { tjmax = 100; *approx = 1; }
        return tjmax - (int)((st >> 16) & 0x7F);
    }
    if (vendor == 0x68747541 && family >= 0x10 && family <= 0x16) {   /* "Auth" */
        if ((pci_config_read32(0, 24, 3, 0) & 0xFFFF) != 0x1022) return -1;
        *approx = 1;                                    /* Tctl, не градусы ядра */
        return (int)(pci_config_read32(0, 24, 3, 0xA4) >> 21) / 8;
    }
    return -1;
}
