/**
 * @file usb_hid.c
 * @brief UHCI (USB 1.1) + HID boot protocol: клавиатура и мышь.
 *
 * Только корневые порты первых UHCI-контроллеров: без хабов и xHCI.
 * EHCI отключается, чтобы порты перешли к companion-контроллерам UHCI.
 * Всё работает опросом из задачи "usb".
 */
#include "usb_hid.h"
#include "pci.h"
#include "keyboard.h"
#include "../gfx/gfx.h"
#include "../sched/sched.h"
#include "../serial.h"
#include <stdint.h>

#define MAX_HC    4
#define MAX_HID   4
#define T_END     1u
#define T_QH      2u
#define T_DEPTH   4u
#define TD_ACTIVE (1u << 23)
#define TD_ERRORS (0x7Eu << 16)
#define PID_SETUP 0x2D
#define PID_IN    0x69
#define PID_OUT   0xE1

struct td { volatile uint32_t link, status, token, buffer; } __attribute__((aligned(16)));
struct qh { volatile uint32_t head, element; } __attribute__((aligned(16)));

struct hid {
    int used, hc, port, addr, ep, ls, proto, toggle, len;
    uint8_t report[8], prev[8];
};

static uint16_t io[MAX_HC];
static int hc_count, next_addr[MAX_HC];
static uint32_t frames[MAX_HC][1024] __attribute__((aligned(4096)));
/* В каждом контроллере: QH для каждого HID, последний — управляющий. */
static struct qh qhs[MAX_HC][MAX_HID + 1];
static struct td int_td[MAX_HID], ctl_td[40];
static struct hid hids[MAX_HID];

static uint16_t inw_(uint16_t p) { uint16_t v; __asm__ volatile("inw %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static void outw_(uint16_t p, uint16_t v) { __asm__ volatile("outw %0,%1" : : "a"(v), "Nd"(p)); }
static void outl_(uint16_t p, uint32_t v) { __asm__ volatile("outl %0,%1" : : "a"(v), "Nd"(p)); }
static uint32_t phys(const volatile void *p) { return (uint32_t)(uintptr_t)p; }

static void td_fill(struct td *t, int pid, int addr, int ep, int toggle,
                    const void *buf, int len, int ls) {
    t->link   = T_END;
    t->token  = pid | (addr << 8) | (ep << 15) | ((uint32_t)toggle << 19) |
                ((uint32_t)((len - 1) & 0x7FF) << 21);
    t->buffer = phys(buf);
    t->status = TD_ACTIVE | (3u << 27) | (ls ? 1u << 26 : 0);
}

/* Управляющая передача; 0 — успех. */
static int control(int hc, int addr, int ls, int mps, uint8_t type, uint8_t req,
                   uint16_t value, uint16_t index, void *data, uint16_t len) {
    static uint8_t setup[8];
    setup[0] = type;          setup[1] = req;
    setup[2] = value & 0xFF;  setup[3] = value >> 8;
    setup[4] = index & 0xFF;  setup[5] = index >> 8;
    setup[6] = len & 0xFF;    setup[7] = len >> 8;

    int n = 0, toggle = 1, in = type & 0x80;
    td_fill(&ctl_td[n++], PID_SETUP, addr, 0, 0, setup, 8, ls);
    for (int off = 0; off < len && n < 39; off += mps, toggle ^= 1)
        td_fill(&ctl_td[n++], in ? PID_IN : PID_OUT, addr, 0, toggle,
                (uint8_t *)data + off, len - off < mps ? len - off : mps, ls);
    td_fill(&ctl_td[n++], (in && len) ? PID_OUT : PID_IN, addr, 0, 1, 0, 0, ls);
    for (int i = 0; i < n - 1; i++) ctl_td[i].link = phys(&ctl_td[i + 1]) | T_DEPTH;

    qhs[hc][MAX_HID].element = phys(&ctl_td[0]);
    int ok = -1;
    for (int ms = 0; ms < 500; ms += 10) {
        sched_sleep_ms(10);
        int failed = 0;
        for (int i = 0; i < n; i++)
            if (!(ctl_td[i].status & TD_ACTIVE) && (ctl_td[i].status & TD_ERRORS))
                failed = 1;
        if (failed) break;
        if (!(ctl_td[n - 1].status & TD_ACTIVE)) { ok = 0; break; }
    }
    qhs[hc][MAX_HID].element = T_END;
    sched_sleep_ms(10); /* контроллер должен отпустить TD */
    return ok;
}

static void arm(int i) {
    struct hid *h = &hids[i];
    td_fill(&int_td[i], PID_IN, h->addr, h->ep, h->toggle, h->report, h->len, h->ls);
    qhs[h->hc][i].element = phys(&int_td[i]);
}

static void enumerate(int hc, int port, int ls) {
    static uint8_t desc[256];
    if (control(hc, 0, ls, 8, 0x80, 6, 0x0100, 0, desc, 8)) return;
    int mps = desc[7] ? desc[7] : 8;
    int addr = next_addr[hc]++ % 127 + 1;
    if (control(hc, 0, ls, mps, 0x00, 5, addr, 0, 0, 0)) return;
    sched_sleep_ms(10);
    if (control(hc, addr, ls, mps, 0x80, 6, 0x0200, 0, desc, 9)) return;
    int total = desc[2] | (desc[3] << 8), config = desc[5];
    if (total > (int)sizeof(desc)) total = sizeof(desc);
    if (control(hc, addr, ls, mps, 0x80, 6, 0x0200, 0, desc, total)) return;
    if (control(hc, addr, ls, mps, 0x00, 9, config, 0, 0, 0)) return;

    int proto = 0, iface = 0;
    for (int p = 0; p + 1 < total && desc[p] >= 2 && p + desc[p] <= total; p += desc[p]) {
        const uint8_t *d = &desc[p];
        if (d[1] == 4 && d[0] >= 9) {              /* интерфейс */
            iface = d[2];
            proto = (d[5] == 3 && d[6] == 1) ? d[7] : 0;
        } else if (d[1] == 5 && d[0] >= 7 && (proto == 1 || proto == 2) &&
                   (d[2] & 0x80) && (d[3] & 3) == 3) { /* interrupt IN */
            int i = 0;
            while (i < MAX_HID && hids[i].used) i++;
            if (i == MAX_HID) return;
            control(hc, addr, ls, mps, 0x21, 0x0B, 0, iface, 0, 0); /* boot protocol */
            control(hc, addr, ls, mps, 0x21, 0x0A, 0, iface, 0, 0); /* idle = 0 */
            struct hid *h = &hids[i];
            *h = (struct hid){ .used = 1, .hc = hc, .port = port, .addr = addr,
                               .ep = d[2] & 15, .ls = ls, .proto = proto,
                               .len = d[4] < 8 ? d[4] : 8 };
            arm(i);
            serial_write(proto == 1 ? "usb: keyboard\n" : "usb: mouse\n");
            proto = 0;
        }
    }
}

static void check_port(int hc, int port, int first) {
    uint16_t reg = io[hc] + 0x10 + port * 2;
    uint16_t s = inw_(reg);
    if (!first && !(s & 0x02)) return;          /* ничего не изменилось */

    for (int i = 0; i < MAX_HID; i++)
        if (hids[i].used && hids[i].hc == hc && hids[i].port == port) {
            qhs[hc][i].element = T_END;
            hids[i].used = 0;
        }
    outw_(reg, 0x0A);                           /* сбросить флаги изменений */
    if (!(s & 0x01)) return;

    sched_sleep_ms(100);                        /* дребезг контактов */
    outw_(reg, 0x200); sched_sleep_ms(50);      /* reset */
    outw_(reg, 0);     sched_sleep_ms(10);
    outw_(reg, 0x0E);  sched_sleep_ms(20);      /* enable */
    s = inw_(reg);
    if ((s & 0x05) == 0x05) enumerate(hc, port, !!(s & 0x100));
}

/* Коды HID 0x04..0x39 → скан-коды PS/2 (набор 1). */
static const uint8_t scancode[] = {
    0x1E,0x30,0x2E,0x20,0x12,0x21,0x22,0x23,0x17,0x24,0x25,0x26,0x32,
    0x31,0x18,0x19,0x10,0x13,0x1F,0x14,0x16,0x2F,0x11,0x2D,0x15,0x2C,
    0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0A,0x0B,
    0x1C,0x01,0x0E,0x0F,0x39,0x0C,0x0D,0x1A,0x1B,0x2B,0x2B,0x27,0x28,
    0x29,0x33,0x34,0x35,0x3A
};

static void key(uint8_t code, int extended) {
    uint32_t f = sched_irq_save();
    if (extended) keyboard_process_scancode(0xE0);
    keyboard_process_scancode(code);
    sched_irq_restore(f);
}

static void keyboard_report(struct hid *h) {
    const uint8_t *r = h->report;
    if (r[2] == 1) return;                      /* слишком много клавиш */
    uint8_t changed = r[0] ^ h->prev[0];
    if (changed & 0x02) key(r[0] & 0x02 ? 0x2A : 0xAA, 0);
    if (changed & 0x20) key(r[0] & 0x20 ? 0x36 : 0xB6, 0);
    if (changed & r[0] & 0x40) key(0x38, 1);    /* правый Alt — раскладка */
    for (int i = 2; i < 8; i++) {
        uint8_t u = r[i];
        int held = 0;
        for (int j = 2; j < 8; j++) held |= h->prev[j] == u;
        if (!u || held) continue;
        if (u >= 4 && u <= 0x39) key(scancode[u - 4], 0);
        else if (u == 0x52) key(0x48, 1);       /* вверх */
        else if (u == 0x51) key(0x50, 1);       /* вниз */
    }
    for (int i = 0; i < 8; i++) h->prev[i] = r[i];
}

static void poll(void) {
    for (int i = 0; i < MAX_HID; i++) {
        struct hid *h = &hids[i];
        if (!h->used || (int_td[i].status & TD_ACTIVE)) continue;
        uint32_t st = int_td[i].status;
        int got = (st + 1) & 0x7FF;
        if (!(st & TD_ERRORS)) {
            if (h->proto == 1 && got >= 8) keyboard_report(h);
            if (h->proto == 2 && got >= 3)
                gfx_mouse_move((int8_t)h->report[1], (int8_t)h->report[2],
                               h->report[0] & 7);
            h->toggle ^= 1;
        }
        if (st & (1u << 22)) { h->used = 0; continue; } /* STALL/отключено */
        arm(i);
    }
}

/* Забрать EHCI у BIOS и отдать порты контроллерам UHCI. */
static void ehci_release(uint8_t b, uint8_t s, uint8_t f) {
    uint32_t base = pci_config_read32(b, s, f, 0x10) & ~0xFFu;
    if (!base) return;
    pci_config_write32(b, s, f, 4, (pci_config_read32(b, s, f, 4) & 0xFFFF) | 0x06);
    volatile uint32_t *cap = (volatile uint32_t *)(uintptr_t)base;
    uint8_t eecp = (cap[2] >> 8) & 0xFF;
    if (eecp >= 0x40 && (pci_config_read32(b, s, f, eecp) & 0xFF) == 1) {
        pci_config_write32(b, s, f, eecp, pci_config_read32(b, s, f, eecp) | (1u << 24));
        for (int i = 0; i < 100 && (pci_config_read32(b, s, f, eecp) & (1u << 16)); i++)
            sched_sleep_ms(10);
        pci_config_write32(b, s, f, eecp + 4, 0);   /* отключить SMI */
    }
    volatile uint32_t *op = (volatile uint32_t *)(uintptr_t)(base + (cap[0] & 0xFF));
    op[0] &= ~1u;       /* стоп */
    sched_sleep_ms(20);
    op[16] = 0;         /* CONFIGFLAG = 0 */
}

static void uhci_setup(uint8_t b, uint8_t s, uint8_t f) {
    uint32_t bar = pci_config_read32(b, s, f, 0x20);
    if (!(bar & 1) || hc_count == MAX_HC) return;
    int n = hc_count++;
    io[n] = bar & 0xFFE0;
    pci_config_write32(b, s, f, 4, (pci_config_read32(b, s, f, 4) & 0xFFFF) | 0x05);
    pci_config_write32(b, s, f, 0xC0, 0x8F00);  /* выключить эмуляцию BIOS */

    outw_(io[n], 0x04); sched_sleep_ms(50);     /* глобальный сброс */
    outw_(io[n], 0);    sched_sleep_ms(10);
    outw_(io[n] + 4, 0);                        /* без прерываний: опрос */

    for (int i = 0; i <= MAX_HID; i++) {
        qhs[n][i].head    = i < MAX_HID ? phys(&qhs[n][i + 1]) | T_QH : T_END;
        qhs[n][i].element = T_END;
    }
    for (int i = 0; i < 1024; i++) frames[n][i] = phys(&qhs[n][0]) | T_QH;
    outl_(io[n] + 8, phys(frames[n]));
    outw_(io[n] + 6, 0);
    outw_(io[n], 0xC1);                         /* run, configured, 64 байта */
    sched_sleep_ms(20);
}

static void pci_scan(int prog_if, void (*fn)(uint8_t, uint8_t, uint8_t)) {
    for (int b = 0; b < 256; b++)
        for (int s = 0; s < 32; s++)
            for (int f = 0; f < 8; f++) {
                if ((pci_config_read32(b, s, f, 0) & 0xFFFF) == 0xFFFF) continue;
                if ((pci_config_read32(b, s, f, 8) >> 8) == (0x0C0300u | prog_if))
                    fn(b, s, f);
            }
}

static void usb_task(void *arg) {
    (void)arg;
    pci_scan(0x20, ehci_release);
    pci_scan(0x00, uhci_setup);
    for (int c = 0; c < hc_count; c++)
        for (int p = 0; p < 2; p++) check_port(c, p, 1);

    for (int tick = 0;; tick++) {
        poll();
        if (tick % 50 == 0)
            for (int c = 0; c < hc_count; c++)
                for (int p = 0; p < 2; p++) check_port(c, p, 0);
        sched_sleep_ms(10);
    }
}

void usb_hid_start(void) {
    sched_create("usb", usb_task, 0, 8192);
}
