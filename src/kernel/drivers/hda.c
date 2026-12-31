/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Intel HD Audio: CORB/RIRB, поиск пути пин -> ЦАП в любом кодеке, один
 * выходной поток. Инициализация при первом обращении. Без прерываний.
 */
#include "hda.h"
#include "pci.h"
#include "../sched/sched.h"

#define BUF_BYTES (1u << 20)

static volatile uint8_t *regs;
static uint32_t corb[256] __attribute__((aligned(1024)));
static volatile uint32_t rirb[512] __attribute__((aligned(2048)));
static int16_t pcm[BUF_BYTES / 2] __attribute__((aligned(128)));
static struct { uint64_t addr; uint32_t len, ioc; } bdl[2] __attribute__((aligned(128)));
static int rirb_rp, ready, cad;
static uint32_t sd;               /* смещение дескриптора выходного потока */
static int dacs[8], ndacs;
static volatile int busy;

static uint16_t r16(uint32_t o) { return *(volatile uint16_t *)(regs + o); }
static uint32_t r32(uint32_t o) { return *(volatile uint32_t *)(regs + o); }
static void w8(uint32_t o, uint8_t v)   { *(volatile uint8_t  *)(regs + o) = v; }
static void w16(uint32_t o, uint16_t v) { *(volatile uint16_t *)(regs + o) = v; }
static void w32(uint32_t o, uint32_t v) { *(volatile uint32_t *)(regs + o) = v; }

/* Команда кодеку; ~0 при таймауте. v: 12-битный verb<<8|data или 4-битный<<16. */
static uint32_t cmd(int nid, uint32_t v) {
    int wp = (r16(0x48) + 1) & 255;
    corb[wp] = ((uint32_t)cad << 28) | ((uint32_t)nid << 20) | v;
    w16(0x48, wp);
    for (int i = 0; i < 100; i++) {
        if ((r16(0x58) & 255) != rirb_rp) {
            rirb_rp = (rirb_rp + 1) & 255;
            w8(0x5D, 5);
            return rirb[rirb_rp * 2];
        }
        sched_sleep_ms(1);
    }
    return ~0u;
}
#define GET(nid, verb, data)  cmd(nid, ((uint32_t)(verb) << 8) | (data))
#define PARAM(nid, p)         GET(nid, 0xF00, p)
#define SET4(nid, verb, data) cmd(nid, ((uint32_t)(verb) << 16) | (data))

/* i-й вход узла (с раскрытием диапазонов "a..b") или -1. */
static int conn(int nid, int i) {
    uint32_t len = PARAM(nid, 0x0E);
    if (len == ~0u) return -1;
    int wide = !!(len & 0x80), per = wide ? 2 : 4, bits = wide ? 16 : 8;
    int flag = 1 << (bits - 1), prev = 0;
    for (int k = 0; k < (int)(len & 0x7F); k++) {
        uint32_t e = GET(nid, 0xF02, k / per * per);
        int v = (e >> ((k % per) * bits)) & (flag * 2 - 1);
        int node = v & (flag - 1), from = (v & flag) && k ? prev + 1 : node;
        for (int x = from; x <= node; x++)
            if (!i--) return x;
        prev = node;
    }
    return -1;
}

static void unmute(int nid, uint32_t caps, int input_index) {
    uint32_t base = PARAM(nid, 0x12);
    if (caps & 4) {                                  /* выходной усилитель */
        uint32_t c = (caps & 8) ? base : PARAM(1, 0x12);
        SET4(nid, 3, 0xB000 | (c & 0x7F));           /* 0 дБ */
    }
    if (input_index >= 0 && (caps & 2))
        SET4(nid, 3, 0x7000 | (input_index << 8) | (PARAM(nid, 0x0D) & 0x7F));
}

/* Найти путь от узла до ЦАП и открыть его. */
static int route(int nid, int depth) {
    uint32_t caps = PARAM(nid, 0x09);
    int type = (caps >> 20) & 15;
    if (caps == ~0u || depth > 6) return 0;
    GET(nid, 0x705, 0);                              /* питание D0 */
    if (type == 0) {                                 /* ЦАП */
        if (caps & 0x200) return 0;                  /* цифровой — пропустить */
        unmute(nid, caps, -1);
        for (int i = 0; i < ndacs; i++) if (dacs[i] == nid) return 1;
        if (ndacs < 8) dacs[ndacs++] = nid;
        return 1;
    }
    for (int i = 0; i < 32; i++) {
        int next = conn(nid, i);
        if (next < 0) break;
        if (route(next, depth + 1)) {
            if (type != 2) GET(nid, 0x701, i);       /* у микшера выбора нет */
            unmute(nid, caps, i);
            return 1;
        }
    }
    return 0;
}

static int setup_codec(void) {
    uint32_t sub = PARAM(0, 0x04);
    if (sub == ~0u) return -1;
    for (int fg = (sub >> 16) & 255, n = sub & 255; n--; fg++) {
        if ((PARAM(fg, 0x05) & 0x7F) != 1) continue; /* не аудио */
        GET(fg, 0x705, 0);
        uint32_t w = PARAM(fg, 0x04);
        ndacs = 0;
        for (int nid = (w >> 16) & 255, k = w & 255; k--; nid++) {
            uint32_t caps = PARAM(nid, 0x09);
            if (((caps >> 20) & 15) != 4) continue;  /* только пины */
            uint32_t cfg = GET(nid, 0xF1C, 0), pc = PARAM(nid, 0x0C);
            int dev = (cfg >> 20) & 15;              /* 0 line, 1 динамик, 2 наушники */
            if ((cfg >> 30) == 1 || dev > 2 || !(pc & 0x10)) continue;
            if (!route(nid, 0)) continue;
            GET(nid, 0x707, (dev == 2 && (pc & 8)) ? 0xC0 : 0x40);
            if (pc & 0x10000) GET(nid, 0x70C, 2);    /* EAPD: внешний усилитель */
        }
        if (ndacs) return 0;
    }
    return -1;
}

static int wait32(uint32_t reg, uint32_t mask, uint32_t want) {
    for (int i = 0; i < 100; i++) {
        if ((r32(reg) & mask) == want) return 0;
        sched_sleep_ms(1);
    }
    return -1;
}

static int setup_controller(uint8_t b, uint8_t s, uint8_t f) {
    uint32_t bar = pci_config_read32(b, s, f, 0x10);
    if ((bar & 1) || ((bar & 4) && pci_config_read32(b, s, f, 0x14))) return -1;
    pci_config_write32(b, s, f, 4, (pci_config_read32(b, s, f, 4) & 0xFFFF) | 0x06);
    if ((pci_config_read32(b, s, f, 0) & 0xFFFF) == 0x8086)   /* TCSEL = TC0 */
        pci_config_write32(b, s, f, 0x44, pci_config_read32(b, s, f, 0x44) & ~7u);
    regs = (volatile uint8_t *)(uintptr_t)(bar & ~0xFu);

    w32(0x08, 0);
    if (wait32(0x08, 1, 0)) return -1;
    sched_sleep_ms(2);
    w32(0x08, 1);
    if (wait32(0x08, 1, 1)) return -1;
    sched_sleep_ms(5);                                /* кодеки представляются */
    uint16_t present = r16(0x0E);

    w8(0x4C, 0); w8(0x5C, 0);
    w32(0x40, (uint32_t)(uintptr_t)corb); w32(0x44, 0);
    w32(0x50, (uint32_t)(uintptr_t)rirb); w32(0x54, 0);
    w8(0x4E, 2); w8(0x5E, 2);                         /* по 256 записей */
    w16(0x48, 0);
    w16(0x4A, 0x8000); sched_sleep_ms(1); w16(0x4A, 0);
    w16(0x58, 0x8000);
    w16(0x5A, 1);
    rirb_rp = 0;
    w8(0x4C, 2); w8(0x5C, 3);      /* DMA + статус ответа (INTCTL = 0, IRQ нет) */

    uint16_t gcap = r16(0x00);
    if (!(gcap >> 12)) return -1;                     /* нет выходных потоков */
    sd = 0x80 + ((gcap >> 8) & 15) * 0x20;
    for (cad = 0; cad < 15; cad++)
        if ((present & (1 << cad)) && !setup_codec()) return 0;
    return -1;
}

/* Контроллеров бывает несколько (HDMI и аналоговый) — берём первый с выходом. */
static int hda_init(void) {
    if (ready) return 0;
    for (int b = 0; b < 256; b++)
        for (int s = 0; s < 32; s++)
            for (int f = 0; f < 8; f++) {
                if ((pci_config_read32(b, s, f, 0) & 0xFFFF) == 0xFFFF) continue;
                if ((pci_config_read32(b, s, f, 8) >> 16) != 0x0403) continue;
                if (!setup_controller(b, s, f)) { ready = 1; return 0; }
            }
    return -1;
}

static int play(uint32_t bytes, uint32_t rate) {
    uint16_t fmt = rate == 44100 ? 0x4011 : 0x0011;   /* 16 бит, стерео */
    w8(sd, 1); sched_sleep_ms(1); w8(sd, 0); sched_sleep_ms(1);
    bytes &= ~255u;
    if (bytes < 256) return -1;
    uint32_t first = (bytes / 2) & ~127u;
    bdl[0].addr = (uintptr_t)pcm;               bdl[0].len = first;
    bdl[1].addr = (uintptr_t)pcm + first;       bdl[1].len = bytes - first;
    w32(sd + 0x18, (uint32_t)(uintptr_t)bdl); w32(sd + 0x1C, 0);
    w32(sd + 0x08, bytes);
    w16(sd + 0x0C, 1);
    w16(sd + 0x12, fmt);
    w32(sd, 1u << 20);                                /* поток номер 1 */
    for (int i = 0; i < ndacs; i++) {
        SET4(dacs[i], 2, fmt);
        GET(dacs[i], 0x706, 0x10);
    }
    __asm__ volatile("mfence" ::: "memory");
    w32(sd, (1u << 20) | 2);                          /* RUN */
    sched_sleep_ms((uint32_t)(bytes / 4) * 1000 / rate);
    w32(sd, 1u << 20);
    return 0;
}

static int lock(void) {
    uint32_t f = sched_irq_save();
    int ok = !busy;
    busy = 1;
    sched_irq_restore(f);
    return ok;
}

int hda_beep(uint32_t hz, uint32_t ms) {
    if (hz < 20 || hz > 20000 || !lock()) return -1;
    int rc = -1;
    if (!hda_init()) {
        if (ms > 5000) ms = 5000;
        uint32_t frames = 48 * ms, half = 24000 / hz;
        for (uint32_t i = 0; i < frames; i++)
            pcm[i * 2] = pcm[i * 2 + 1] = (i / half) & 1 ? 4000 : -4000;
        rc = play(frames * 4, 48000);
    }
    busy = 0;
    return rc;
}

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

int hda_play_wav(const uint8_t *d, uint32_t size) {
    if (size < 44 || le32(d) != 0x46464952 || le32(d + 8) != 0x45564157) return -1;
    uint32_t rate = 0, channels = 0, off = 12;
    const uint8_t *data = 0;
    uint32_t len = 0;
    while (off + 8 <= size) {
        uint32_t id = le32(d + off), n = le32(d + off + 4);
        if (n > size - off - 8) n = size - off - 8;
        if (id == 0x20746D66 && n >= 16) {            /* "fmt " */
            if ((d[off + 8] | d[off + 9] << 8) != 1 || d[off + 22] != 16) return -1;
            channels = d[off + 10];
            rate = le32(d + off + 12);
        } else if (id == 0x61746164) { data = d + off + 8; len = n; }
        off += 8 + n + (n & 1);
    }
    if (!data || (rate != 44100 && rate != 48000) || channels < 1 || channels > 2 || !lock())
        return -1;
    int rc = -1;
    if (!hda_init()) {
        uint32_t step = channels * 2, frames = len / step, done = 0;
        rc = 0;
        while (done < frames && !rc) {                /* кусками по буферу */
            uint32_t n = frames - done;
            if (n > BUF_BYTES / 4) n = BUF_BYTES / 4;
            for (uint32_t i = 0; i < n; i++)
                for (int c = 0; c < 2; c++) {
                    const uint8_t *s = data + (done + i) * step + (channels == 2 ? c * 2 : 0);
                    pcm[i * 2 + c] = (int16_t)(s[0] | s[1] << 8);
                }
            for (uint32_t i = n * 2; i < ((n * 2 + 127) & ~127u); i++) pcm[i] = 0;
            rc = play((n * 4 + 255) & ~255u, rate);
            done += n;
        }
    }
    busy = 0;
    return rc;
}
