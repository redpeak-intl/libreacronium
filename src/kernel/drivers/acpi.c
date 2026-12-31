/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Минимум ACPI для выключения: RSDP -> RSDT -> FADT -> DSDT -> \_S5_. */
#include "acpi.h"
#include "../sched/sched.h"
#include <stdint.h>

static uint16_t inw_(uint16_t p) { uint16_t v; __asm__ volatile("inw %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static void outw_(uint16_t p, uint16_t v) { __asm__ volatile("outw %0,%1" : : "a"(v), "Nd"(p)); }
static void outb_(uint16_t p, uint8_t v) { __asm__ volatile("outb %0,%1" : : "a"(v), "Nd"(p)); }

static const uint8_t *at(uint32_t a) { return (const uint8_t *)(uintptr_t)a; }
static uint32_t u32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static int sig(const uint8_t *p, const char *s, int n) {
    while (n--) if (*p++ != (uint8_t)*s++) return 0;
    return 1;
}

static const uint8_t *find_rsdp(uint32_t from, uint32_t to) {
    for (uint32_t a = from; a < to; a += 16)
        if (sig(at(a), "RSD PTR ", 8)) return at(a);
    return 0;
}

void acpi_poweroff(void) {
    volatile uintptr_t bda = 0x40E;      /* сегмент EBDA из BIOS Data Area */
    uint32_t ebda = (uint32_t)(*(const volatile uint16_t *)bda) << 4;
    const uint8_t *rsdp = ebda ? find_rsdp(ebda, ebda + 1024) : 0;
    if (!rsdp) rsdp = find_rsdp(0xE0000, 0x100000);
    if (!rsdp) return;

    const uint8_t *rsdt = at(u32(rsdp + 16)), *fadt = 0;
    uint32_t len = u32(rsdt + 4);
    if (!sig(rsdt, "RSDT", 4) || len > 4096) return;
    for (uint32_t i = 36; i + 4 <= len; i += 4)
        if (sig(at(u32(rsdt + i)), "FACP", 4)) fadt = at(u32(rsdt + i));
    if (!fadt) return;

    const uint8_t *dsdt = at(u32(fadt + 40));
    uint32_t dlen = u32(dsdt + 4);
    if (!sig(dsdt, "DSDT", 4) || dlen > (4u << 20)) return;

    for (uint32_t i = 36; i + 12 < dlen; i++) {
        if (!sig(dsdt + i, "_S5_", 4) || dsdt[i + 4] != 0x12) continue;
        const uint8_t *p = dsdt + i + 5;
        p += 1 + (p[0] >> 6);              /* PkgLength */
        p++;                               /* NumElements */
        uint16_t type[2];
        for (int k = 0; k < 2; k++) {
            if (*p == 0x0A) p++;           /* BytePrefix */
            type[k] = *p++ & 7;
        }
        uint16_t pm1a = u32(fadt + 64), pm1b = u32(fadt + 68);
        uint16_t smi = u32(fadt + 48);
        if (!pm1a) return;
        if (!(inw_(pm1a) & 1) && smi && fadt[52]) {   /* включить режим ACPI */
            outb_(smi, fadt[52]);
            for (int t = 0; t < 300 && !(inw_(pm1a) & 1); t++) sched_sleep_ms(10);
        }
        outw_(pm1a, (type[0] << 10) | (1 << 13));
        if (pm1b) outw_(pm1b, (type[1] << 10) | (1 << 13));
        sched_sleep_ms(500);
        return;
    }
}
