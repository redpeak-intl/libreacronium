/* SPDX-License-Identifier: GPL-2.0-or-later */
/**
 * @file i915.c
 * @brief Минимальный нативный драйвер Intel i915 для GM965/GL960 (GMA X3100).
 *
 * Драйвер не перепрограммирует тайминги дисплея: VBIOS и GRUB (через VBE)
 * уже выводят картинку на экран. Задача на этом этапе — найти IGD, проверить
 * глобальную таблицу GTT и забрать у активной трубы (A/B) её поверхность.
 *
 * Важно: регистры DSPSURF/DSPSIZ/... хранят не физический адрес, а
 * графический адрес (смещение в адресном пространстве GTT). Тот же самый
 * адрес доступен процессору через окно GMADR (BAR2): линейный framebuffer
 * находится по адресу GMADR + DSPSURF. Записи в него видит дисплейный
 * контроллер, поэтому gfx_present() может копировать кадр напрямую.
 *
 * Регистры GM965 (Crestline):
 *   BAR0 (GTTMMADR) — 512 КиБ MMIO (0x00000..0x7FFFF) и
 *                     512 КиБ GTT  (0x80000..0xFFFFF);
 *   BAR2 (GMADR)    — окно 256 МиБ в графическое адресное пространство;
 *   PCI config 0x52 — GGC (размер украденной памяти, GMS биты 7:4);
 *   PCI config 0x5C — физическая база украденной памяти (DSM, 1 МиБ align);
 *   MMIO 0x2020     — PGETBL_CTL (база и включение GTT);
 *   PIPECONF        — 0x70008 / 0x71008 (бит 31 — труба включена);
 *   PIPESRC         — 0x7001C / 0x7101C (размер кадра, width/height - 1);
 *   DSPCNTR         — 0x70180 / 0x71180 (бит 31 — плоскость включена,
 *                     биты 28:26 — формат, бит 10 — тайлинг);
 *   DSPSTRIDE       — 0x70188 / 0x71188 (шаг строки в байтах);
 *   DSPSURF         — 0x7019C / 0x7119C (графический адрес поверхности);
 *   DSPLINOFF       — 0x70184 / 0x71184 (линейное смещение внутри поверхности).
 */
#include "i915.h"
#include "i915_native.h"
#include "../idt/idt.h"
#include "../drivers/pci.h"
#include "../serial.h"
#include "../video/video.h"
#include "gfx.h"

#define PCI_VENDOR_INTEL 0x8086

/* PCI config GM965 */
#define IGD_GGC_OFFSET        0x52
#define IGD_DSM_OFFSET        0x5C
#define IGD_DSM_MASK          0xFFF00000u

/* MMIO окна/регистры */
#define GTTMMADR_SIZE         0x00100000u
#define GTT_MMIO_OFFSET       0x00080000u
#define GTT_PTE_COUNT         131072u     /* 512 КиБ / 4 байта */
#define PGETBL_CTL            0x2020u

#define PIPECONF_A            0x70008u
#define PIPECONF_B            0x71008u
#define PIPESRC_A             0x7001Cu
#define PIPESRC_B             0x7101Cu
#define DSPCNTR_A             0x70180u
#define DSPCNTR_B             0x71180u
#define DSPLINOFF_A           0x70184u
#define DSPLINOFF_B           0x71184u
#define DSPSTRIDE_A           0x70188u
#define DSPSTRIDE_B           0x71188u
#define DSPSURF_A             0x7019Cu
#define DSPSURF_B             0x7119Cu

#define PIPECONF_ENABLE       (1u << 31)
#define DSPCNTR_ENABLE        (1u << 31)
#define DSPCNTR_FORMAT_MASK   (0xFu << 26)
#define DSPCNTR_FORMAT_32BPP  (6u << 26)  /* BGRX8888 (XRGB8888 в памяти) */
#define DSPCNTR_TILED         (1u << 10)

/* Максимальный кадр, который умеет gfx.c/zserver. */
#define I915_MAX_WIDTH        1024u
#define I915_MAX_HEIGHT       768u

/* Размер украденной памяти по полю GMS регистра GGC (в МиБ). */
static const uint16_t stolen_mb[] = {
    0, 1, 4, 8, 16, 32, 48, 64, 128, 256, 96, 160, 224, 352
};

static void log_str(const char *s) {
    serial_write(s);
}

static void log_hex(uint64_t v, int digits) {
    static const char hex[] = "0123456789abcdef";
    for (int i = digits - 1; i >= 0; i--)
        serial_write_char(hex[(v >> (i * 4)) & 0xF]);
}

static void log_dec(uint32_t v) {
    char buf[11];
    int i = 0;
    if (!v) { serial_write_char('0'); return; }
    while (v && i < 10) { buf[i++] = (char)('0' + v % 10); v /= 10; }
    while (i--) serial_write_char(buf[i]);
}

static uint64_t pci_bar_addr(const pci_device_t *dev, int index) {
    uint32_t raw = dev->bar[index];
    uint32_t lo = raw & ~0xFu;
    if (((raw >> 1) & 3u) == 2u) {      /* 64-битный BAR */
        uint32_t hi = pci_config_read32(dev->bus, dev->slot, dev->func,
                                        (uint8_t)(0x10 + (index + 1) * 4));
        return ((uint64_t)hi << 32) | lo;
    }
    return lo;
}

static int is_gm965_id(uint16_t id) {
    /* GM965/GL960 (X3100) и GME965/GLE960. */
    return id == 0x2A02 || id == 0x2A03 || id == 0x2A12 || id == 0x2A13;
}

int i915_probe(struct i915_fb *out) {
    static const uint16_t ids[] = { 0x2A02, 0x2A03, 0x2A12, 0x2A13 };
    pci_device_t dev;
    int found = 0;

    for (unsigned i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
        if (pci_find_device(PCI_VENDOR_INTEL, ids[i], &dev) == 0) {
            found = 1;
            break;
        }
    }
    if (!found || !is_gm965_id(dev.device_id)) return 0;

    log_str("i915: Intel GMA X3100 (GM965/GL960) ");
    log_hex(dev.vendor_id, 4); serial_write_char(':');
    log_hex(dev.device_id, 4);
    log_str(" at PCI ");
    log_dec(dev.bus); serial_write_char(':'); log_dec(dev.slot);
    serial_write_char('.'); log_dec(dev.func);
    serial_write_char('\n');

    uint64_t mmio_addr = pci_bar_addr(&dev, 0);
    uint64_t gmadr_addr = pci_bar_addr(&dev, 2);

    if (!mmio_addr || (mmio_addr & 0xFFFFF) || mmio_addr + GTTMMADR_SIZE > 0x100000000ull ||
        !gmadr_addr || gmadr_addr >= 0x100000000ull) {
        log_str("i915: BAR0/BAR2 missing or above 4 GiB, using Multiboot framebuffer\n");
        return 0;
    }

    /* Включаем memory space + bus mastering. */
    pci_enable_mmio_busmaster(&dev);

    uint16_t ggc = pci_config_read16(dev.bus, dev.slot, dev.func, IGD_GGC_OFFSET);
    uint32_t stolen_base = pci_config_read32(dev.bus, dev.slot, dev.func,
                                             IGD_DSM_OFFSET) & IGD_DSM_MASK;
    unsigned gms = (ggc >> 4) & 0xFu;
    uint32_t stolen_size = gms < (sizeof(stolen_mb) / sizeof(stolen_mb[0]))
                         ? (uint32_t)stolen_mb[gms] * 1024u * 1024u : 0;

    volatile uint32_t *mmio = (volatile uint32_t *)(uintptr_t)mmio_addr;
    volatile uint32_t *gtt  = (volatile uint32_t *)(uintptr_t)(mmio_addr + GTT_MMIO_OFFSET);

    log_str("i915: MMIO=0x"); log_hex(mmio_addr, 8);
    log_str(" aperture=0x"); log_hex(gmadr_addr, 8);
    log_str(" stolen=0x"); log_hex(stolen_base, 8);
    log_str(" ("); log_dec(stolen_size >> 20); log_str(" MiB)\n");

    uint32_t pgetbl = mmio[PGETBL_CTL / 4];
    log_str("i915: GTT PGETBL_CTL=0x"); log_hex(pgetbl, 8);
    if (!(pgetbl & 1u)) {
        log_str(" (disabled, cannot adopt display)\n");
        return 0;
    }
    log_str(" (enabled, gtt_phys=0x"); log_hex(pgetbl & 0xFFFFF000u, 8);
    log_str(")\n");

    static const uint32_t pipeconf_reg[2] = { PIPECONF_A, PIPECONF_B };
    static const uint32_t pipesrc_reg[2]  = { PIPESRC_A, PIPESRC_B };
    static const uint32_t dspcntr_reg[2]  = { DSPCNTR_A, DSPCNTR_B };
    static const uint32_t dsplinoff_reg[2]= { DSPLINOFF_A, DSPLINOFF_B };
    static const uint32_t dspstride_reg[2]= { DSPSTRIDE_A, DSPSTRIDE_B };
    static const uint32_t dspsurf_reg[2]  = { DSPSURF_A, DSPSURF_B };

    for (unsigned pipe = 0; pipe < 2; pipe++) {
        uint32_t pipeconf = mmio[pipeconf_reg[pipe] / 4];
        uint32_t dspcntr  = mmio[dspcntr_reg[pipe] / 4];
        if (!(pipeconf & PIPECONF_ENABLE) || !(dspcntr & DSPCNTR_ENABLE)) continue;

        uint32_t pipesrc  = mmio[pipesrc_reg[pipe] / 4];
        uint32_t stride   = mmio[dspstride_reg[pipe] / 4] & 0xFFFFFFC0u;
        uint32_t surf     = mmio[dspsurf_reg[pipe] / 4] & 0xFFFFF000u;
        uint32_t linoff   = mmio[dsplinoff_reg[pipe] / 4];
        uint32_t width    = ((pipesrc >> 16) & 0xFFFu) + 1;
        uint32_t height   = (pipesrc & 0xFFFu) + 1;

        log_str("i915: pipe "); serial_write_char((char)('A' + pipe));
        log_str(" active: "); log_dec(width); serial_write_char('x'); log_dec(height);
        log_str(" stride="); log_dec(stride);
        log_str(" surf=0x"); log_hex(surf, 8);
        log_str(" dspcntr=0x"); log_hex(dspcntr, 8);
        serial_write_char('\n');

        if ((dspcntr & DSPCNTR_FORMAT_MASK) != DSPCNTR_FORMAT_32BPP) {
            log_str("i915: unsupported pixel format (need 32bpp)\n");
            continue;
        }
        if (dspcntr & DSPCNTR_TILED) {
            log_str("i915: tiled surface unsupported\n");
            continue;
        }
        if (linoff != 0) {
            log_str("i915: panned surface unsupported\n");
            continue;
        }
        if (width < 640 || height < 400 || width > I915_MAX_WIDTH || height > I915_MAX_HEIGHT) {
            log_str("i915: mode outside supported 640x400..1024x768\n");
            continue;
        }
        if (stride < width * 4 || stride > 0x4000) {
            log_str("i915: bad stride\n");
            continue;
        }

        uint64_t fb_bytes = (uint64_t)stride * height;
        if (gmadr_addr + surf + fb_bytes > 0x100000000ull) {
            log_str("i915: framebuffer outside identity-mapped 4 GiB\n");
            continue;
        }

        /* Убеждаемся, что GTT действительно отображает страницы кадра. */
        uint32_t first_page = surf >> 12;
        uint32_t last_page  = (uint32_t)((surf + fb_bytes + 4095) >> 12) - 1;
        if (last_page >= GTT_PTE_COUNT) {
            log_str("i915: framebuffer outside GTT\n");
            continue;
        }
        uint32_t pte_first = gtt[first_page];
        uint32_t pte_last  = gtt[last_page];
        if (!(pte_first & 1u) || !(pte_last & 1u)) {
            log_str("i915: GTT entries are not present\n");
            continue;
        }
        uint64_t phys_first = (uint64_t)(pte_first & 0xFFFFF000u) |
                              ((uint64_t)(pte_first & 0x7F0u) << 28);
        uint64_t phys_last  = (uint64_t)(pte_last & 0xFFFFF000u) |
                              ((uint64_t)(pte_last & 0x7F0u) << 28);
        log_str("i915: GTT page 0x"); log_hex(first_page, 5);
        log_str(" -> phys 0x"); log_hex(phys_first, 9);
        log_str(" .. 0x"); log_hex(phys_last, 9);
        log_str("\n");

        out->addr       = (uint8_t *)(uintptr_t)(gmadr_addr + surf);
        out->pitch      = stride;
        out->width      = width;
        out->height     = height;
        out->pipe       = pipe;
        out->gtt_offset = surf;

        log_str("i915: framebuffer via GMADR at 0x");
        log_hex(gmadr_addr + surf, 8);
        log_str(", "); log_dec(width); serial_write_char('x'); log_dec(height);
        log_str("x32, pitch "); log_dec(stride);
        log_str(" bytes\n");
        return 1;
    }

    log_str("i915: no suitable active display plane, using Multiboot framebuffer\n");
    return 0;
}

static void show(const char *name, uint32_t a) {
    print_string(name);
    print_dec((int)a);
}

static const char *native_status = "not requested";

static void delay_ms(uint32_t ms) {             /* таймера ещё нет */
    for (uint32_t i = 0; i < ms * 1000; i++) read_port(0x80);
}

int i915_native(struct i915_fb *out) {
    pci_device_t dev;
    if (pci_find_device(PCI_VENDOR_INTEL, 0x2A02, &dev) &&
        pci_find_device(PCI_VENDOR_INTEL, 0x2A12, &dev)) {
        native_status = "no GM965";
        return 0;
    }
    uint64_t mmio = pci_bar_addr(&dev, 0), gmadr = pci_bar_addr(&dev, 2);
    if (!mmio || !gmadr || mmio >= 0xFFF00000u || gmadr >= 0xF0000000u) {
        native_status = "bad BARs";
        return 0;
    }
    pci_enable_mmio_busmaster(&dev);
    unsigned gms = (pci_config_read16(dev.bus, dev.slot, dev.func, IGD_GGC_OFFSET) >> 4) & 0xF;
    uint32_t size = gms < sizeof(stolen_mb) / sizeof(stolen_mb[0]) ? (uint32_t)stolen_mb[gms] << 20 : 0;
    uint32_t base = pci_config_read32(dev.bus, dev.slot, dev.func, IGD_DSM_OFFSET) & IGD_DSM_MASK;

    struct i915_mode m;
    const char *err = i915_native_program((volatile uint32_t *)(uintptr_t)mmio,
        (volatile uint32_t *)(uintptr_t)(mmio + GTT_MMIO_OFFSET), base, size, delay_ms, &m);
    native_status = err ? err : "switched";
    log_str("i915: native mode: "); log_str(native_status); serial_write_char('\n');
    if (err) return 0;
    out->addr = (uint8_t *)(uintptr_t)(gmadr + m.surf);
    out->pitch = m.stride;
    out->width = m.width;
    out->height = m.height;
    out->gtt_offset = m.surf;
    return 1;
}

/* Команда shell `gpu`: только читает регистры, ничего не меняет. */
void gpu_info(void) {
    struct ac_fb now;
    gfx_size(&now);
    print_string("screen: ");
    print_string(gfx_driver());
    show(" ", now.width);
    show("x", now.height);
    print_string("\nnative mode: ");
    print_string(native_status);
    print_string("\n");
    for (int b = 0; b < 256; b++)
        for (int s = 0; s < 32; s++) {
            uint32_t id = pci_config_read32(b, s, 0, 0);
            if ((id & 0xFFFF) == 0xFFFF || (pci_config_read32(b, s, 0, 8) >> 24) != 3) continue;
            print_string("gpu: ");
            print_hex(id & 0xFFFF);
            print_string(":");
            print_hex(id >> 16);
            print_string("\n");
            if ((id & 0xFFFF) != PCI_VENDOR_INTEL || !is_gm965_id(id >> 16)) continue;
            uint32_t bar = pci_config_read32(b, s, 0, 0x10) & ~0xFu;
            if (!bar) continue;
            volatile uint32_t *r = (volatile uint32_t *)(uintptr_t)bar;
            for (int p = 0; p < 2; p++) {
                uint32_t base = p ? 0x61000 : 0x60000;
                if (!(r[(p ? PIPECONF_B : PIPECONF_A) / 4] & PIPECONF_ENABLE)) continue;
                uint32_t src = r[(p ? PIPESRC_B : PIPESRC_A) / 4];
                show("  pipe ", p);
                show(": panel ", (r[base / 4] & 0x1FFF) + 1);          /* HTOTAL: active */
                show("x", (r[(base + 0xC) / 4] & 0x1FFF) + 1);         /* VTOTAL: active */
                show(", picture ", ((src >> 16) & 0xFFF) + 1);
                show("x", (src & 0xFFF) + 1);
                print_string("\n");
            }
            print_string("  panel fitter ");
            print_hex(r[0x61230 / 4]);
            print_string(", LVDS ");
            print_hex(r[0x61180 / 4]);
            print_string("\n");
        }
}
