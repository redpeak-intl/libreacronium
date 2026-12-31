/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Родное разрешение панели ноутбука на GM965.
 *
 * BIOS уже гонит панель на родных таймингах, а картинку меньшего размера
 * растягивает panel fitter. Достаточно увеличить источник и выключить fitter.
 * Порядок отключения и включения взят из драйвера i915 ядра Linux (MIT):
 * i9xx_crtc_disable / i9xx_crtc_enable, intel_disable_transcoder,
 * i9xx_plane_disable_arm. PLL и порт LVDS не трогаются. Идея растянуть
 * источник без смены таймингов известна по vidintel из KolibriOS (CleverMouse).
 *
 * Части, следующие i915:
 * Copyright (c) 2006-2007 Intel Corporation
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#include "i915_native.h"

#define LVDS          (0x61180 / 4)
#define PFIT_CONTROL  (0x61230 / 4)
#define ON            (1u << 31)
#define PIPE_ACTIVE   (1u << 30)          /* PIPECONF: труба ещё работает */

#define HTOTAL(p)     ((0x60000 + (p) * 0x1000) / 4)
#define VTOTAL(p)     ((0x6000C + (p) * 0x1000) / 4)
#define PIPESRC(p)    ((0x6001C + (p) * 0x1000) / 4)
#define PIPECONF(p)   ((0x70008 + (p) * 0x1000) / 4)
#define CURCNTR(p)    ((0x70080 + (p) * 0x40) / 4)
#define CURBASE(p)    ((0x70084 + (p) * 0x40) / 4)
#define DSPCNTR(p)    ((0x70180 + (p) * 0x1000) / 4)
#define DSPLINOFF(p)  ((0x70184 + (p) * 0x1000) / 4)
#define DSPSTRIDE(p)  ((0x70188 + (p) * 0x1000) / 4)
#define DSPSURF(p)    ((0x7019C + (p) * 0x1000) / 4)

static void plane_disable(volatile uint32_t *r, int p, uint32_t cntr) {
    r[DSPCNTR(p)] = cntr & ~ON;
    r[DSPSURF(p)] = 0;                      /* запись адреса применяет DSPCNTR */
}

static void plane_enable(volatile uint32_t *r, int p, uint32_t cntr, uint32_t surf) {
    r[DSPCNTR(p)] = cntr;
    r[DSPSURF(p)] = surf;
}

/* 1 — труба остановилась (бит состояния PIPECONF, ждём до 100 мс). */
static int pipe_disable(volatile uint32_t *r, int p, uint32_t conf,
                        void (*delay_ms)(uint32_t)) {
    r[PIPECONF(p)] = conf & ~ON;
    for (int i = 0; i < 100; i++) {
        if (!(r[PIPECONF(p)] & PIPE_ACTIVE)) return 1;
        delay_ms(1);
    }
    return 0;
}

const char *i915_native_program(volatile uint32_t *r, const volatile uint32_t *gtt,
                                uint32_t stolen, uint32_t stolen_size,
                                void (*delay_ms)(uint32_t), struct i915_mode *m) {
    uint32_t lvds = r[LVDS];
    if (!(lvds & ON)) return "no LVDS panel";
    int p = (lvds >> 30) & 1;
    uint32_t conf = r[PIPECONF(p)], cntr = r[DSPCNTR(p)], fit = r[PFIT_CONTROL];
    if (!(conf & ON) || !(cntr & ON)) return "panel pipe is off";
    if (((cntr >> 26) & 0xF) != 6 || (cntr & (1u << 10))) return "plane is not linear 32bpp";
    if (!(fit & ON) || (int)((fit >> 29) & 3) != p) return "panel fitter is off (already native?)";

    uint32_t w = (r[HTOTAL(p)] & 0x1FFF) + 1, h = (r[VTOTAL(p)] & 0x1FFF) + 1;
    uint32_t src = r[PIPESRC(p)];
    uint32_t sw = ((src >> 16) & 0xFFF) + 1, sh = (src & 0xFFF) + 1;
    if (w < sw || h < sh || (w == sw && h == sh) || w > 2560 || h > 1600)
        return "unexpected panel timings";

    uint32_t stride = ((w * 4) + 63) & ~63u;
    uint32_t surf = r[DSPSURF(p)] & ~0xFFFu;
    if (r[DSPLINOFF(p)]) return "panned surface";
    uint64_t end = (uint64_t)surf + (uint64_t)stride * h;
    if (end > stolen_size) return "framebuffer does not fit in stolen memory";
    for (uint32_t page = surf >> 12; page < (uint32_t)((end + 4095) >> 12); page++) {
        uint32_t pte = gtt[page];
        if (!(pte & 1) || (pte & ~0xFFFu) < stolen || (pte & ~0xFFFu) - stolen >= stolen_size)
            return "GTT does not map the whole framebuffer";
    }

    r[CURCNTR(p)] &= ~0x27u;
    r[CURBASE(p)] = 0;                      /* запись базы применяет CURCNTR */
    plane_disable(r, p, cntr);
    delay_ms(30);                           /* плоскость гаснет к концу кадра */
    int off = pipe_disable(r, p, conf, delay_ms);
    if (off) {                              /* fitter меняют только при стоящей трубе */
        r[PFIT_CONTROL] = fit & ~ON;
        r[PIPESRC(p)] = ((w - 1) << 16) | (h - 1);
        r[DSPSTRIDE(p)] = stride;
        r[DSPLINOFF(p)] = 0;
    }
    r[PIPECONF(p)] = conf;
    delay_ms(30);
    plane_enable(r, p, cntr, surf);
    if (!off) return "pipe did not stop";

    m->width = w; m->height = h; m->stride = stride; m->surf = surf;
    return 0;
}
