/* SPDX-License-Identifier: GPL-2.0-or-later */
/**
 * @file kolibri.c
 * @brief API KolibriOS (int 0x40) поверх LibreAcronium и Z11.
 *
 * Программа работает в 32-битном режиме совместимости. Её адрес 0 — это
 * линейный адрес window (база сегментов CS/DS/ES/SS), поэтому отображение
 * ядра ей не мешает и недоступно. Окно рисуется в буфер в ядре; сервер Z11
 * забирает его по сообщению ZP_PRESENT.
 */
#ifdef __x86_64__
#include "kolibri.h"
#include "font6x9.h"
#include "../gfx/font8x16.h"
#include "../gfx/gfx.h"
#include "../drivers/pci.h"
#include "../sched/sched.h"
#include "../video/video.h"
#include "protocol.h"

#define INSTANCES 4
#define MEM_MAX   (16u << 20)
#define SKIN      22
#define PAGE      4096u

struct button { uint32_t id; int x, y, w, h; };
static struct kos {
    int used, slot, window, dirty, redraw, scancodes;
    uint64_t *pml4;
    uint32_t top, heap, mask;                 /* отображено [0, top) */
    int x, y, xsize, ysize, style, ox, oy, cw, ch;
    char title[40];
    struct button buttons[64];
    int nbuttons, button_event;
    int keys[16], khead, ktail;
    int mx, my, mb, mouse_event;
    uint32_t mouse_until;
    uint32_t pix[ZP_MAX_W * ZP_MAX_H];
} koss[INSTANCES];
static uint64_t window;

uint64_t kolibri_window(uint32_t fb) {
    for (int gb = 2; gb >= 1; gb--) {
        int busy = fb >> 30 == (uint32_t)gb;
        for (int b = 0; b < 256 && !busy; b++)
            for (int s = 0; s < 32 && !busy; s++)
                for (int f = 0; f < 8 && !busy; f++) {
                    if ((pci_config_read32(b, s, f, 0) & 0xFFFF) == 0xFFFF) continue;
                    if (pci_config_read32(b, s, f, 0x0C) & 0x007F0000) continue; /* мост */
                    for (int o = 0x10; o <= 0x24; o += 4) {
                        uint32_t bar = pci_config_read32(b, s, f, o);
                        if (!(bar & 1) && bar >> 30 == (uint32_t)gb) busy = 1;
                    }
                }
        if (!busy) return window = (uint64_t)gb << 30;
    }
    return 0;
}

static struct kos *find(int slot) {
    for (int i = 0; i < INSTANCES; i++)
        if (koss[i].used && koss[i].slot == slot) return &koss[i];
    return 0;
}

void kolibri_exit(int slot) {
    struct kos *k = find(slot);
    if (k) k->used = 0;
}

/* Указатель на память программы или 0. */
static uint8_t *mem(struct kos *k, uint32_t a, uint32_t len) {
    return a <= k->top && len <= k->top - a ? (uint8_t *)(uintptr_t)(window + a) : 0;
}

static int grow(struct kos *k, uint32_t to) {
    if (to > MEM_MAX) return -1;
    for (; k->top < to; k->top += PAGE)
        if (!proc_map(k->slot, k->pml4, window + k->top)) return -1;
    return 0;
}

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

int kolibri_load(int slot, uint64_t *pml4, const uint8_t *data, uint32_t size,
                 const char *path, const char *arg, uint32_t *entry, uint32_t *stack) {
    if (!window || size < 36 || le32(data) != 0x554E454D) return -1;       /* "MENU" */
    for (int i = 0; i < INSTANCES; i++)
        if (koss[i].slot == slot) koss[i].used = 0;
    struct kos *k = 0;
    for (int i = 0; !k && i < INSTANCES; i++)
        if (!koss[i].used) k = &koss[i];
    if (!k) return -1;

    uint32_t start = le32(data + 12), end = le32(data + 16), total = le32(data + 20),
             esp = le32(data + 24), params = le32(data + 28), ipath = le32(data + 32);
    if (total > MEM_MAX || size > total || end > total || start >= total || esp > total) return -1;

    /* Своя копия PDPT: все записи ядра (без U) плюс наш гигабайт. */
    uint64_t *pdpt = proc_page(slot);
    if (!pdpt) return -1;
    const uint64_t *kpml4;
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    kpml4 = (const uint64_t *)(cr3 & ~0xFFFULL);
    const uint64_t *kpdpt = (const uint64_t *)(kpml4[0] & ~0xFFFULL);
    for (int i = 0; i < 512; i++) pdpt[i] = kpdpt[i];
    pdpt[window >> 30] = 0;
    pml4[0] = (uint64_t)pdpt | 7;

    *k = (struct kos){ .used = 1, .slot = slot, .pml4 = pml4, .mask = 7, .redraw = 1 };
    total = (total + PAGE - 1) & ~(PAGE - 1);
    if (grow(k, total)) { k->used = 0; return -1; }
    for (uint32_t o = 0; o < total; o += PAGE) {          /* пишем по физ. адресам */
        uint8_t *page = proc_map(slot, pml4, window + o);
        for (uint32_t i = 0; i < PAGE && o + i < size; i++) page[i] = data[o + i];
        for (uint32_t i = 0; i < PAGE; i++) {
            uint32_t a = o + i;
            const char *s = 0;
            uint32_t base = 0;
            if (params && a >= params && a < params + 255) s = arg, base = params;
            if (ipath && a >= ipath && a < ipath + 255)    s = path, base = ipath;
            if (!s) continue;
            uint32_t n = 0;
            while (s[n] && n < a - base) n++;
            page[i] = n == a - base ? s[n] : 0;
        }
    }
    k->heap = total;
    for (int i = 0; i < 39 && path[i + 5]; i++) k->title[i] = path[i + 5];
    *entry = start;
    *stack = esp ? esp : total;
    return 0;
}

/* ---- Рисование (координаты поверхности) ---- */

static void pixel(struct kos *k, int x, int y, uint32_t c) {
    if (x >= 0 && y >= 0 && x < k->cw && y < k->ch) {
        k->pix[y * ZP_MAX_W + x] = c & 0xFFFFFF;
        k->dirty = 1;
    }
}

static void rect(struct kos *k, int x, int y, int w, int h, uint32_t c) {
    if (x < 0) w += x, x = 0;
    if (y < 0) h += y, y = 0;
    if (w > k->cw - x) w = k->cw - x;
    if (h > k->ch - y) h = k->ch - y;
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) pixel(k, x + i, y + j, c);
}

/* font: 0 — 6x9, 1 — 8x16; scale 1..8 */
static void glyph(struct kos *k, int x, int y, unsigned char ch, uint32_t c, int font, int scale) {
    int w = font ? 8 : 6, h = font ? 16 : 9;
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++)
            if (font ? font8x16[ch][j] & (0x80 >> i) : font6x9[ch][j] & (1 << i))
                rect(k, x + i * scale, y + j * scale, scale, scale, c);
}

static void present(struct kos *k) {
    if (!k->window || !k->dirty) return;
    struct ac_msg m = { .type = ZP_PRESENT };
    if (!proc_to_server(k->slot, &m)) k->dirty = 0;
}

int kolibri_surface(int slot, uint32_t *out) {
    struct kos *k = find(slot);
    if (!k) return -1;
    for (int y = 0; y < k->ch; y++)
        for (int x = 0; x < k->cw; x++) out[y * ZP_MAX_W + x] = k->pix[y * ZP_MAX_W + x];
    return 0;
}

/* ---- Окно и события ---- */

static void make_window(struct kos *k, uint32_t ebx, uint32_t ecx, uint32_t edx, uint32_t edi) {
    k->xsize = ebx & 0xFFFF;
    k->ysize = ecx & 0xFFFF;
    k->x = ebx >> 16;
    k->y = ecx >> 16;
    k->style = (edx >> 24) & 15;
    int skinned = k->style == 3 || k->style == 4, relative = !!(edx & (1u << 30));
    int w = k->xsize + 1 - (skinned ? 10 : 0), h = k->ysize + 1 - (skinned ? SKIN + 5 : 0);
    w = w < 120 ? 120 : w > ZP_MAX_W ? ZP_MAX_W : w;
    h = h < 32 ? 32 : h > ZP_MAX_H ? ZP_MAX_H : h;
    k->ox = skinned && !relative ? 5 : 0;
    k->oy = skinned && !relative ? SKIN : 0;
    if (skinned && edi) {                               /* заголовок в edi */
        const char *t;
        for (int i = 0; i < 39 && (t = (const char *)mem(k, edi + i, 1)); i++)
            if (!(k->title[i] = *t)) break;
    }
    if (!k->window) {
        k->cw = w;
        k->ch = h;
        struct ac_msg m = { .type = ZP_CREATE, .arg = { w, h } };
        for (int i = 0; i < 39; i++) m.text[i] = k->title[i];
        for (int i = 0; i < 100 && proc_to_server(k->slot, &m); i++) sched_sleep_ms(10);
        k->window = 1;
    }
    rect(k, 0, 0, k->cw, k->ch, edx);
}

static void push_key(struct kos *k, int code) {
    int next = (k->khead + 1) % 16;
    if (next != k->ktail) { k->keys[k->khead] = code; k->khead = next; }
}

static void pump(struct kos *k) {
    struct ac_msg m;
    while (proc_recv(k->slot, &m)) {
        if (m.type == ZP_CLOSE) proc_exit();
        if (m.type == ZP_KEY) {
            static const uint8_t arrows[] = { 0, 178, 177, 176, 179 };
            int c = m.arg[0];
            if (c >= 1 && c <= 4) c = arrows[c];
            else if (c == '\n') c = 13;
            push_key(k, c);
        }
        if (m.type == ZP_CLICK || m.type == ZP_RCLICK || m.type == ZP_DRAG) {
            k->my = m.arg[1] + (k->style >= 3 ? SKIN : 0);
            k->mx = m.arg[0] + (k->style >= 3 ? 5 : 0);
            k->mb = m.type == ZP_RCLICK ? 2 : 1;
            k->mouse_until = sched_ticks() + 12;
            k->mouse_event = 1;
            int sx = m.arg[0] + k->ox, sy = m.arg[1] + k->oy;    /* координаты программы */
            for (int i = k->nbuttons - 1; m.type == ZP_CLICK && i >= 0; i--) {
                struct button *b = &k->buttons[i];
                if (sx >= b->x && sx <= b->x + b->w && sy >= b->y && sy <= b->y + b->h) {
                    k->button_event = b->id + 1;
                    break;
                }
            }
        }
    }
}

static uint32_t next_event(struct kos *k) {
    pump(k);
    present(k);
    if (k->redraw && (k->mask & 1)) { k->redraw = 0; return 1; }
    if (k->khead != k->ktail && (k->mask & 2)) return 2;
    if (k->button_event && (k->mask & 4)) return 3;
    if (k->mouse_event && (k->mask & 0x20)) { k->mouse_event = 0; return 6; }
    return 0;
}

/* Координата программы -> поверхность. */
#define SX(v) ((int)(int16_t)(v) - k->ox)
#define SY(v) ((int)(int16_t)(v) - k->oy)

static void image(struct kos *k, uint32_t ptr, int w, int h, int x, int y, int bpp,
                  uint32_t palette, int pad) {
    int bits = bpp == 1 || bpp == 4 || bpp == 8 || bpp == 24 || bpp == 32 ? bpp : 0;
    if (!bits || w <= 0 || h <= 0 || w > 2048 || h > 2048 || pad < 0 || pad > 65536) return;
    uint32_t row = (w * bits + 7) / 8;
    for (int j = 0; j < h; j++) {
        const uint8_t *p = mem(k, ptr + j * (row + pad), row);
        if (!p) return;
        for (int i = 0; i < w; i++) {
            uint32_t c;
            if (bits >= 24) {
                const uint8_t *s = p + i * (bits / 8);
                c = s[0] | s[1] << 8 | s[2] << 16;
            } else {
                int v = bits == 8 ? p[i] : bits == 4 ? (p[i / 2] >> (i & 1 ? 0 : 4)) & 15
                                  : (p[i / 8] >> (7 - (i & 7))) & 1;
                const uint8_t *e = mem(k, palette + v * 4, 4);
                if (!e) return;
                c = le32(e);
            }
            pixel(k, x + i, y + j, c);
        }
    }
}

static void number(struct kos *k, uint32_t ebx, uint32_t ecx, uint32_t edx, uint32_t esi,
                   uint32_t edi) {
    uint32_t v = ecx;
    if (ebx & 0xFF) {
        const uint8_t *p = mem(k, ecx, 4);
        if (!p) return;
        v = le32(p);
    }
    int base = ((ebx >> 8) & 0xFF) == 1 ? 16 : ((ebx >> 8) & 0xFF) == 2 ? 2 : 10;
    int digits = (ebx >> 16) & 63, strip = !!(ebx & (1u << 31));
    if (digits > 32) digits = 32;
    char s[33];
    for (int i = digits - 1; i >= 0; i--) { s[i] = "0123456789ABCDEF"[v % base]; v /= base; }
    int from = 0;
    while (strip && from < digits - 1 && s[from] == '0') from++;
    int font = !!(esi & (1u << 28)), w = font ? 8 : 6;
    int x = SX(edx >> 16), y = SY(edx);
    if (esi & (1u << 30)) rect(k, x, y, (digits - from) * w, font ? 16 : 9, edi);
    for (int i = from; i < digits; i++, x += w) glyph(k, x, y, s[i], esi, font, 1);
}

static uint32_t screen(void) {
    struct ac_fb fb;
    gfx_size(&fb);
    return (uint32_t)(fb.width - 1) << 16 | (fb.height - 1);
}

static uint32_t bcd(uint32_t v) { return v % 10 + v / 10 % 10 * 16; }

void kolibri_syscall(int slot, struct kos_regs *r) {
    struct kos *k = find(slot);
    if (!k) { proc_exit(); return; }
    uint32_t a = r->rax, b = r->rbx, c = r->rcx, d = r->rdx, si = r->rsi, di = r->rdi;
    uint32_t ret = a;
    pump(k);

    switch (a) {
    case 0xFFFFFFFF: proc_exit(); break;
    case 0:  make_window(k, b, c, d, di); break;
    case 1:  pixel(k, SX(b), SY(c), d); break;
    case 2:
        present(k);
        ret = 1;
        if (k->khead != k->ktail) {
            ret = (uint32_t)(k->keys[k->ktail] & 0xFF) << 8;
            k->ktail = (k->ktail + 1) % 16;
        }
        break;
    case 3: {
        uint32_t s = sched_ticks() / 100;
        ret = bcd(s / 3600 % 24) | bcd(s / 60 % 60) << 8 | bcd(s % 60) << 16;
        break;
    }
    case 4: {
        int font = (c >> 28) & 3 ? 1 : 0, scale = ((c >> 24) & 7) + 1;
        int x = SX(b >> 16), y = SY(b), z = !!(c & (1u << 31));
        uint32_t n = z ? 1024 : si > 1024 ? 1024 : si;
        for (uint32_t i = 0; i < n; i++, x += (font ? 8 : 6) * scale) {
            const uint8_t *p = mem(k, d + i, 1);
            if (!p || (z && !*p)) break;
            if (c & (1u << 30)) rect(k, x, y, (font ? 8 : 6) * scale, (font ? 16 : 9) * scale, di);
            glyph(k, x, y, *p, c, font, scale);
        }
        break;
    }
    case 5:
        present(k);
        sched_sleep_ms((b > 1000 ? 1000 : b) * 10);
        break;
    case 7:  image(k, b, c >> 16, c & 0xFFFF, SX(d >> 16), SY(d), 24, 0, 0); break;
    case 65: image(k, b, c >> 16, c & 0xFFFF, SX(d >> 16), SY(d), si, di, r->rbp); break;
    case 8:
        if (d & (1u << 31)) {                          /* удалить кнопку */
            for (int i = 0; i < k->nbuttons; i++)
                if (k->buttons[i].id == (d & 0xFFFFFF)) k->buttons[i].w = k->buttons[i].h = -1;
            break;
        }
        if (k->nbuttons < 64)
            k->buttons[k->nbuttons++] = (struct button){ d & 0xFFFFFF, (int16_t)(b >> 16),
                (int16_t)(c >> 16), b & 0xFFFF, c & 0xFFFF };
        if (!(d & (1u << 29)))
            rect(k, SX(b >> 16), SY(c >> 16), (b & 0xFFFF) + 1, (c & 0xFFFF) + 1, si);
        break;
    case 9: {
        uint8_t *p = mem(k, b, 1024);
        if (!p) break;
        for (int i = 0; i < 1024; i++) p[i] = 0;
        uint32_t *q = (uint32_t *)(void *)(p + 34);
        q[0] = k->x; q[1] = k->y; q[2] = k->xsize; q[3] = k->ysize;
        *(uint32_t *)(void *)(p + 30) = slot + 1;
        q = (uint32_t *)(void *)(p + 54);
        q[0] = k->style >= 3 ? 5 : 0; q[1] = k->style >= 3 ? SKIN : 0;
        q[2] = k->cw ? k->cw - 1 : 0; q[3] = k->ch ? k->ch - 1 : 0;
        ret = 2;
        break;
    }
    case 10: while (!(ret = next_event(k))) sched_sleep_ms(10); break;
    case 11: ret = next_event(k); break;
    case 23:
        for (uint32_t t = 0; !(ret = next_event(k)) && t < b; t++) sched_sleep_ms(10);
        break;
    case 12:
        if (b == 1) k->nbuttons = 0;
        else present(k);
        break;
    case 13:
        rect(k, SX(b >> 16), SY(c >> 16), b & 0xFFFF, c & 0xFFFF, d);
        break;
    case 14: ret = screen(); break;
    case 17:
        ret = 1;
        if (k->button_event) { ret = (uint32_t)(k->button_event - 1) << 8; k->button_event = 0; }
        break;
    case 18: ret = 0; break;
    case 26: ret = b == 9 ? sched_ticks() : 0; break;
    case 29: ret = 0x00290C26; break;                  /* 29.12.26 */
    case 37:
        if ((int32_t)(sched_ticks() - k->mouse_until) > 0) k->mb = 0;
        ret = b == 2 || b == 3 ? (uint32_t)k->mb : (uint32_t)(k->mx << 16 | (k->my & 0xFFFF));
        break;
    case 38: {
        int x = SX(b >> 16), x2 = SX(b), y = SY(c >> 16), y2 = SY(c);
        int dx = x2 > x ? x2 - x : x - x2, dy = y2 > y ? y - y2 : y2 - y;
        int err = dx + dy;
        for (int n = 0; n < 4096; n++) {
            pixel(k, x, y, d);
            if (x == x2 && y == y2) break;
            int e = 2 * err;
            if (e >= dy) err += dy, x += x2 > x ? 1 : -1;
            if (e <= dx) err += dx, y += y2 > y ? 1 : -1;
        }
        break;
    }
    case 40: ret = k->mask; k->mask = b; break;
    case 47: number(k, b, c, d, si, di); break;
    case 48:
        if (b == 3) {                                   /* системные цвета */
            static const uint32_t col[10] = { 0x2F6FD0, 0x2F6FD0, 0x2F6FD0, 0x2F6FD0, 0xFFFFFF,
                                              0xD8D8D8, 0xB0B8C0, 0x000000, 0x000000, 0x808080 };
            uint32_t n = d > sizeof(col) ? sizeof(col) : d & ~3u;
            uint8_t *p = mem(k, c, n);
            for (uint32_t i = 0; p && i < n; i++) p[i] = ((const uint8_t *)col)[i];
        } else if (b == 4) ret = SKIN;
        break;
    case 63: break;
    case 66:
        ret = 0;
        if (b == 1) k->scancodes = c;
        else if (b == 2) ret = k->scancodes;
        break;
    case 67: break;
    case 68:
        ret = 0;
        if (b == 11) ret = MEM_MAX - k->top;
        else if (b == 12 && c && c < MEM_MAX) {         /* выделение без освобождения */
            uint32_t at = (k->heap + 15) & ~15u;
            if (at + c <= MEM_MAX && !grow(k, (at + c + PAGE - 1) & ~(PAGE - 1))) {
                ret = at;
                k->heap = at + c;
            }
        } else if (b == 13) ret = 1;
        break;
    case 70: ret = 2; break;                            /* файлы пока не поддержаны */
    case 71:
        if (b == 1)
            for (int i = 0; i < 39; i++) {
                const uint8_t *p = mem(k, c + i, 1);
                if (!p || !(k->title[i] = *p)) break;
            }
        break;
    default: {
        print_string("kolibri: unsupported function\n");
        ret = 0xFFFFFFFF;
    }
    }
    r->rax = ret;
    if (a == 70 || a == 68) r->rbx = 0;
}
#endif
