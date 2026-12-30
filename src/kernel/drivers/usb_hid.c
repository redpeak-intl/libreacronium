/**
 * @file usb_hid.c
 * @brief UHCI (USB 1.1): HID (клавиатура/мышь) и USB Mass Storage (BOT/SCSI).
 *
 * Только корневые порты UHCI-контроллеров: без хабов и xHCI. EHCI
 * отключается (CONFIGFLAG=0), чтобы порты достались companion-контроллерам
 * UHCI; накопители и HID работают на полной скорости (12 Мбит/с).
 *
 * Инициализация и опрос флешек выполняются синхронно при загрузке
 * (usb_init), до монтирования корневой ФС: компьютер без жёсткого диска
 * может загрузить систему с FAT32-флешки. После запуска планировщика задача
 * "usb" опрашивает HID и горячее подключение.
 */
#include "usb_hid.h"
#include "pci.h"
#include "pit.h"
#include "keyboard.h"
#include "../gfx/gfx.h"
#include "../sched/sched.h"
#include "../serial.h"
#include "../block/block.h"
#include "../video/video.h"
#include <stdint.h>

#define MAX_HC    8
#define MAX_HID   8
#define MAX_HUB   8
#define MAX_MSC   2
#define MAX_PKT_TDS 32

#define T_END     1u
#define T_QH      2u
#define T_DEPTH   4u
#define TD_ACTIVE (1u << 23)
#define TD_ERRORS (0x7Eu << 16)
#define TD_STALL  (1u << 22)
#define PID_SETUP 0x2D
#define PID_IN    0x69
#define PID_OUT   0xE1

struct td { volatile uint32_t link, status, token, buffer; } __attribute__((aligned(16)));
struct qh { volatile uint32_t head, element; } __attribute__((aligned(16)));

/* Где в отчёте мыши лежат поля (биты), из дескриптора отчёта. */
struct mouse_map { int id, buttons, nbuttons, x, y, wheel, xs, ys, ws; };

struct hid {
    int used, hc, port, addr, ep, ls, proto, toggle, len;
    uint8_t report[16], prev[8];
    struct mouse_map map;
};

struct msc {
    struct block_device blk;      /* обязан быть первым полем */
    int used, online, registered;
    int hc, port, addr, iface, ls, mps0;
    int ep_in, ep_out, mps_in, mps_out;
    int toggle_in, toggle_out;
    uint32_t tag;
    uint32_t sectors;
};

/* Краткая карточка устройства для команды shell `usb`. */
#define MAX_USBDEV 16
struct usbdev_info {
    int used, hc, port, addr, low;
    uint16_t vid, pid;
    uint8_t cls;              /* bDeviceClass */
    const char *kind;         /* keyboard/mouse/storage/vendor/? */
};
static struct usbdev_info usbdevs[MAX_USBDEV];

/* port устройства за хабом = (port хаба + 1) * 16 + номер порта хаба. */
static struct hub { int used, hc, port, addr, ls, mps, ports; } hubs[MAX_HUB];

static int under(int k, int root) {
    for (;;) {
        if (k == root) return 1;
        if (k < 16) return 0;
        k = k / 16 - 1;
    }
}

static uint16_t io[MAX_HC];
static int hc_count, next_addr[MAX_HC];
static uint32_t frames[MAX_HC][1024] __attribute__((aligned(4096)));
/* В каждом контроллере: QH для каждого HID, последний — синхронный (control/bulk). */
static struct qh qhs[MAX_HC][MAX_HID + 1];
static struct td int_td[MAX_HID], ctl_td[40];
static struct td bulk_td[MAX_PKT_TDS];
static struct hid hids[MAX_HID];
static struct msc mscs[MAX_MSC];
static int usb_inited;
static volatile int sync_busy, msc_busy;

static uint16_t inw_(uint16_t p) { uint16_t v; __asm__ volatile("inw %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static void outw_(uint16_t p, uint16_t v) { __asm__ volatile("outw %0,%1" : : "a"(v), "Nd"(p)); }
static void outl_(uint16_t p, uint32_t v) { __asm__ volatile("outl %0,%1" : : "a"(v), "Nd"(p)); }
static uint32_t phys(const volatile void *p) { return (uint32_t)(uintptr_t)p; }

static void usb_delay_ms(uint32_t ms) {
    if (ms == 0) return;
    if (sched_running()) {
        sched_sleep_ms(ms);
        return;
    }
    /* До старта планировщика pit_sleep_ms(короткое) возвращается сразу
       (0 тиков); считаем тики с округлением вверх, как минимум один. */
    uint32_t freq = pit_get_frequency();
    if (freq == 0) freq = 100;
    uint32_t ticks = (ms * freq + 999) / 1000;
    if (ticks == 0) ticks = 1;
    pit_sleep_ticks(ticks);
}

static void lock_take(volatile int *l) {
    for (;;) {
        uint32_t f = sched_irq_save();
        if (!*l) { *l = 1; sched_irq_restore(f); return; }
        sched_irq_restore(f);
        if (sched_running()) sched_sleep_ms(1);
        else __asm__ volatile("pause");
    }
}

static void lock_drop(volatile int *l) {
    uint32_t f = sched_irq_save();
    *l = 0;
    sched_irq_restore(f);
}

static void td_fill(struct td *t, int pid, int addr, int ep, int toggle,
                    const void *buf, int len, int ls) {
    t->link   = T_END;
    t->token  = pid | (addr << 8) | (ep << 15) | ((uint32_t)toggle << 19) |
                ((uint32_t)((len - 1) & 0x7FF) << 21);
    t->buffer = phys(buf);
    t->status = TD_ACTIVE | (3u << 27) | (ls ? 1u << 26 : 0);
}

/* Управляющая передача; 0 — успех. */
static int control_raw(int hc, int addr, int ls, int mps, uint8_t type, uint8_t req,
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
    uint32_t start = pit_get_ticks();
    for (;;) {
        int failed = 0;
        for (int i = 0; i < n; i++)
            if (!(ctl_td[i].status & TD_ACTIVE) && (ctl_td[i].status & TD_ERRORS))
                failed = 1;
        if (failed) break;
        if (!(ctl_td[n - 1].status & TD_ACTIVE)) { ok = 0; break; }
        if ((int32_t)(pit_get_ticks() - start) > 300) break;  /* 3 c */
        __asm__ volatile("pause");
    }
    qhs[hc][MAX_HID].element = T_END;
    usb_delay_ms(2); /* контроллер должен отпустить TD */
    return ok;
}

static int control(int hc, int addr, int ls, int mps, uint8_t type, uint8_t req,
                   uint16_t value, uint16_t index, void *data, uint16_t len) {
    lock_take(&sync_busy);
    int r = control_raw(hc, addr, ls, mps, type, req, value, index, data, len);
    lock_drop(&sync_busy);
    return r;
}

/* ---------------------------------------------------------------- */
/* Массовая передача (bulk) через UHCI                              */
/* ---------------------------------------------------------------- */

/* 0 — успех, -1 — ошибка/таймаут, -2 — STALL (нужен сброс recovery). */
static int bulk_xfer(int hc, int addr, int ls, int ep, int mps, int in,
                     int *toggle, const void *out, void *inb, int len) {
    if (mps <= 0 || mps > 64 || len <= 0) return -1;
    const uint8_t *src = (const uint8_t *)out;
    uint8_t *dst = (uint8_t *)inb;
    int tog = *toggle;
    int off = 0;

    lock_take(&sync_busy);
    while (off < len) {
        int remain = len - off;
        int npkt = (remain + mps - 1) / mps;
        if (npkt > MAX_PKT_TDS) npkt = MAX_PKT_TDS;
        int chunk = remain < npkt * mps ? remain : npkt * mps;
        int t = tog;
        int pkt_off = 0;

        for (int i = 0; i < npkt; i++) {
            int alen = mps;
            if (chunk - pkt_off < alen) alen = chunk - pkt_off;
            const void *buf = in ? (void *)(dst + off + pkt_off)
                                 : (const void *)(src + off + pkt_off);
            td_fill(&bulk_td[i], in ? PID_IN : PID_OUT, addr, ep, t, buf, alen, ls);
            bulk_td[i].link = (i + 1 < npkt)
                ? (phys(&bulk_td[i + 1]) | T_DEPTH) : T_END;
            t ^= 1;
            pkt_off += alen;
        }

        qhs[hc][MAX_HID].element = phys(&bulk_td[0]);
        int result = -1;
        uint32_t t0 = pit_get_ticks();
        for (;;) {
            int done = 1;
            for (int i = 0; i < npkt; i++) {
                uint32_t st = bulk_td[i].status;
                if (st & TD_ACTIVE) { done = 0; continue; }
                if (st & TD_ERRORS) {
                    result = (st & TD_STALL) ? -2 : -1;
                    done = 1;
                    goto xfer_done;
                }
            }
            if (done) { result = 0; break; }
            if ((int32_t)(pit_get_ticks() - t0) > 1000) break;  /* 10 c */
            __asm__ volatile("pause");
        }
    xfer_done:
        qhs[hc][MAX_HID].element = T_END;
        usb_delay_ms(1);
        if (result != 0) {
            lock_drop(&sync_busy);
            return result;
        }
        tog = t;
        off += chunk;
    }
    *toggle = tog;
    lock_drop(&sync_busy);
    return 0;
}

/* ---------------------------------------------------------------- */
/* USB Mass Storage: Bulk-Only Transport + минимальный SCSI         */
/* ---------------------------------------------------------------- */

static const char *const msc_names[MAX_MSC] = { "usb0", "usb1" };

static void be16_put(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v;
}
static void be32_put(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}
static uint32_t be32_get(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}
static void zero_bytes(void *p, int n) {
    uint8_t *b = (uint8_t *)p;
    for (int i = 0; i < n; i++) b[i] = 0;
}

static int msc_try_cmd(struct msc *m, const uint8_t *cb, int cb_len,
                       uint32_t data_len, int data_in, void *data) {
    uint8_t cbw[31];
    uint8_t csw[13];

    zero_bytes(cbw, sizeof(cbw));
    cbw[0] = 0x55; cbw[1] = 0x53; cbw[2] = 0x42; cbw[3] = 0x43; /* USBC */
    cbw[4] = (uint8_t)m->tag;         cbw[5] = (uint8_t)(m->tag >> 8);
    cbw[6] = (uint8_t)(m->tag >> 16); cbw[7] = (uint8_t)(m->tag >> 24);
    cbw[8] = (uint8_t)data_len;         cbw[9] = (uint8_t)(data_len >> 8);
    cbw[10] = (uint8_t)(data_len >> 16); cbw[11] = (uint8_t)(data_len >> 24);
    cbw[12] = data_in ? 0x80 : 0x00;
    cbw[13] = 0;                      /* LUN 0 */
    cbw[14] = (uint8_t)cb_len;
    for (int i = 0; i < cb_len && i < 16; i++) cbw[15 + i] = cb[i];
    m->tag++;

    int r = bulk_xfer(m->hc, m->addr, m->ls, m->ep_out, m->mps_out, 0,
                      &m->toggle_out, cbw, 0, 31);
    if (r != 0) return r;
    if (data_len) {
        r = bulk_xfer(m->hc, m->addr, m->ls,
                      data_in ? m->ep_in : m->ep_out,
                      data_in ? m->mps_in : m->mps_out, data_in,
                      data_in ? &m->toggle_in : &m->toggle_out,
                      data_in ? 0 : data, data_in ? data : 0, (int)data_len);
        if (r != 0) return r;
    }
    r = bulk_xfer(m->hc, m->addr, m->ls, m->ep_in, m->mps_in, 1,
                  &m->toggle_in, 0, csw, 13);
    if (r != 0) return r;

    if (csw[0] != 0x55 || csw[1] != 0x53 || csw[2] != 0x42 || csw[3] != 0x53)
        return -1;
    uint32_t tag = (uint32_t)csw[4] | ((uint32_t)csw[5] << 8) |
                   ((uint32_t)csw[6] << 16) | ((uint32_t)csw[7] << 24);
    if (tag != m->tag - 1) return -1;
    if (csw[12] == 0) return 0;
    if (csw[12] == 1) return 1;
    return -1;
}

/* Сброс BOT после STALL: Mass Storage Reset + CLEAR_FEATURE(HALT). */
static void msc_reset(struct msc *m) {
    control(m->hc, m->addr, m->ls, m->mps0, 0x21, 0xFF, 0, (uint16_t)m->iface, 0, 0);
    usb_delay_ms(10);
    control(m->hc, m->addr, m->ls, m->mps0, 0x02, 0x01, 0, (uint16_t)m->ep_in, 0, 0);
    control(m->hc, m->addr, m->ls, m->mps0, 0x02, 0x01, 0, (uint16_t)m->ep_out, 0, 0);
    usb_delay_ms(10);
    m->toggle_in = 0;
    m->toggle_out = 0;
}

/* SCSI-команда с блокировкой и однократным recovery при STALL. */
static int msc_cmd(struct msc *m, const uint8_t *cb, int cb_len,
                   uint32_t data_len, int data_in, void *data) {
    if (!m->used) return -1;
    lock_take(&msc_busy);
    int r = msc_try_cmd(m, cb, cb_len, data_len, data_in, data);
    if (r == -2) {
        msc_reset(m);
        r = msc_try_cmd(m, cb, cb_len, data_len, data_in, data);
    }
    lock_drop(&msc_busy);
    return r;
}

static int msc_request_sense(struct msc *m) {
    uint8_t cb[16], sense[18];
    zero_bytes(cb, sizeof(cb));
    zero_bytes(sense, sizeof(sense));
    cb[0] = 0x03; cb[4] = sizeof(sense);
    return msc_cmd(m, cb, 6, sizeof(sense), 1, sense);
}

static int msc_blk_read(struct block_device *dev, uint32_t lba,
                        uint8_t *buffer, uint32_t count) {
    struct msc *m = (struct msc *)dev;
    uint32_t done = 0;
    while (done < count) {
        uint32_t chunk = count - done;
        if (chunk > 16) chunk = 16;
        uint8_t cb[16];
        zero_bytes(cb, sizeof(cb));
        cb[0] = 0x28;                       /* READ(10) */
        be32_put(&cb[2], lba + done);
        be16_put(&cb[7], chunk);
        int r = msc_cmd(m, cb, 10, chunk * 512u, 1, buffer + done * 512u);
        if (r == 1) {
            msc_request_sense(m);
            return -1;
        }
        if (r != 0) return -1;
        done += chunk;
    }
    return 0;
}

static int msc_blk_write(struct block_device *dev, uint32_t lba,
                         const uint8_t *buffer, uint32_t count) {
    struct msc *m = (struct msc *)dev;
    uint32_t done = 0;
    while (done < count) {
        uint32_t chunk = count - done;
        if (chunk > 16) chunk = 16;
        uint8_t cb[16];
        zero_bytes(cb, sizeof(cb));
        cb[0] = 0x2A;                       /* WRITE(10) */
        be32_put(&cb[2], lba + done);
        be16_put(&cb[7], chunk);
        int r = msc_cmd(m, cb, 10, chunk * 512u, 0, (void *)(buffer + done * 512u));
        if (r == 1) {
            msc_request_sense(m);
            return -1;
        }
        if (r != 0) return -1;
        done += chunk;
    }
    /* Сбросить кэш устройства на флешку. */
    uint8_t sync[16];
    zero_bytes(sync, sizeof(sync));
    sync[0] = 0x35;                         /* SYNCHRONIZE CACHE(10) */
    msc_cmd(m, sync, 10, 0, 0, 0);
    return 0;
}

static void trim_copy(char *dst, int cap, const uint8_t *src, int len) {
    int n = 0;
    while (len > 0 && (src[len - 1] == ' ' || src[len - 1] == 0)) len--;
    while (n < len && n < cap - 1) {
        uint8_t c = src[n];
        dst[n] = (c >= 32 && c < 127) ? (char)c : '?';
        n++;
    }
    dst[n] = 0;
}

static int msc_attach(int hc, int port, int addr, int ls, int mps0, int iface,
                      int ep_in, int mps_in, int ep_out, int mps_out) {
    int i = 0;
    while (i < MAX_MSC && mscs[i].used) i++;
    if (i == MAX_MSC) {
        serial_write("usb: too many storage devices\n");
        return -1;
    }
    struct msc *m = &mscs[i];
    m->used = 1;
    m->online = 0;
    m->hc = hc; m->port = port; m->addr = addr; m->ls = ls; m->mps0 = mps0;
    m->iface = iface;
    m->ep_in = ep_in; m->ep_out = ep_out;
    m->mps_in = mps_in > 64 ? 64 : mps_in;
    m->mps_out = mps_out > 64 ? 64 : mps_out;
    m->toggle_in = 0;
    m->toggle_out = 0;
    m->tag = 1;
    m->sectors = 0;

    serial_write("usb: mass storage ");
    serial_write(msc_names[i]);
    serial_write("\n");
    usb_delay_ms(50);

    uint8_t cb[16], buf[64];
    int ready = 0;
    for (int t = 0; t < 20 && !ready; t++) {
        zero_bytes(cb, sizeof(cb));
        int r = msc_cmd(m, cb, 6, 0, 0, 0);       /* TEST UNIT READY */
        if (r == 0) { ready = 1; break; }
        if (r == 1) msc_request_sense(m);
        usb_delay_ms(100);
    }
    if (!ready) {
        serial_write("usb: storage not ready\n");
        m->used = 0;
        return -1;
    }

    zero_bytes(buf, sizeof(buf));
    zero_bytes(cb, sizeof(cb));
    cb[0] = 0x12; cb[4] = 36;                     /* INQUIRY */
    int r = msc_cmd(m, cb, 6, 36, 1, buf);
    if (r != 0) {
        serial_write("usb: inquiry failed\n");
        m->used = 0;
        return -1;
    }
    char vendor[12], product[20];
    trim_copy(vendor, sizeof(vendor), buf + 8, 8);
    trim_copy(product, sizeof(product), buf + 16, 16);
    serial_write("usb: storage "); serial_write(vendor);
    serial_write(" "); serial_write(product); serial_write("\n");

    zero_bytes(buf, sizeof(buf));
    zero_bytes(cb, sizeof(cb));
    cb[0] = 0x25;                                 /* READ CAPACITY(10) */
    r = msc_cmd(m, cb, 10, 8, 1, buf);
    if (r == 1) {
        zero_bytes(cb, sizeof(cb));
        cb[0] = 0x03; cb[4] = 18;
        msc_cmd(m, cb, 6, 18, 1, buf);
        zero_bytes(buf, sizeof(buf));
        zero_bytes(cb, sizeof(cb));
        cb[0] = 0x25;
        r = msc_cmd(m, cb, 10, 8, 1, buf);
    }
    if (r != 0) {
        serial_write("usb: read capacity failed\n");
        m->used = 0;
        return -1;
    }
    uint32_t last_lba = be32_get(buf);
    uint32_t block_len = be32_get(buf + 4);
    if (block_len != 512 || last_lba == 0 || last_lba == 0xFFFFFFFFu) {
        serial_write("usb: unsupported sector size/capacity\n");
        m->used = 0;
        return -1;
    }
    m->sectors = last_lba + 1;
    m->online = 1;

    if (!m->registered) {
        m->blk.name = msc_names[i];
        m->blk.read = msc_blk_read;
        m->blk.write = msc_blk_write;
        m->registered = 1;
        m->blk.sector_count = m->sectors;
        if (block_register(&m->blk) != 0) {
            serial_write("usb: block register failed\n");
            m->online = 0;
            m->used = 0;
            return -1;
        }
    } else {
        m->blk.sector_count = m->sectors;
    }

    print_string("USB storage ");
    print_string(msc_names[i]);
    print_string(": ");
    print_dec((int)(m->sectors / 2048));
    print_string(" MiB (");
    print_dec((int)m->sectors);
    print_string(" sectors)");
    if (vendor[0] || product[0]) {
        print_string(" [");
        print_string(vendor);
        if (product[0]) { print_string(" "); print_string(product); }
        print_string("]");
    }
    print_string("\n");
    return 0;
}

static void msc_detach(int hc, int port) {
    for (int i = 0; i < MAX_MSC; i++) {
        struct msc *m = &mscs[i];
        if (m->used && m->hc == hc && under(m->port, port)) {
            m->online = 0;
            m->used = 0;
            m->blk.sector_count = 0;
            serial_write("usb: storage removed\n");
        }
    }
}

/* ---------------------------------------------------------------- */
/* Реестр устройств (для команды shell `usb`)                        */
/* ---------------------------------------------------------------- */

static void dev_record(int hc, int port, int addr, int low,
                       uint16_t vid, uint16_t pid, uint8_t cls, const char *kind) {
    int slot = -1, free_slot = -1;
    for (int i = 0; i < MAX_USBDEV; i++) {
        if (usbdevs[i].used && usbdevs[i].hc == hc && usbdevs[i].port == port) { slot = i; break; }
        if (!usbdevs[i].used && free_slot < 0) free_slot = i;
    }
    if (slot < 0) slot = free_slot;
    if (slot < 0) return;
    usbdevs[slot].used = 1;
    usbdevs[slot].hc = hc; usbdevs[slot].port = port; usbdevs[slot].addr = addr;
    usbdevs[slot].low = low;
    usbdevs[slot].vid = vid; usbdevs[slot].pid = pid;
    usbdevs[slot].cls = cls; usbdevs[slot].kind = kind;
}

static void dev_detach(int hc, int port) {
    for (int i = 0; i < MAX_USBDEV; i++)
        if (usbdevs[i].used && usbdevs[i].hc == hc && under(usbdevs[i].port, port))
            usbdevs[i].used = 0;
}

/* Печать устройства по индексу (0 — вернуть 1, если что-то напечатали). */
static int dev_print(int i) {
    struct usbdev_info *d = &usbdevs[i];
    static const char hexd[] = "0123456789abcdef";
    char s[6];
    if (!d->used) return 0;

    print_string("  hc"); print_dec(d->hc);
    print_string(" port"); print_dec(d->port);
    print_string(" addr"); print_dec(d->addr);
    print_string(d->low ? " low " : " full ");
    print_string(d->kind);

    /* vid:pid и class в hex */
    print_string(" id=");
    s[0] = hexd[(d->vid >> 12) & 0xF]; s[1] = hexd[(d->vid >> 8) & 0xF];
    s[2] = hexd[(d->vid >> 4) & 0xF];  s[3] = hexd[d->vid & 0xF]; s[4] = 0; print_string(s);
    print_string(":");
    s[0] = hexd[(d->pid >> 12) & 0xF]; s[1] = hexd[(d->pid >> 8) & 0xF];
    s[2] = hexd[(d->pid >> 4) & 0xF];  s[3] = hexd[d->pid & 0xF]; s[4] = 0; print_string(s);
    print_string(" class=");
    s[0] = hexd[d->cls >> 4]; s[1] = hexd[d->cls & 0xF]; s[2] = 0; print_string(s);
    print_string("\n");
    return 1;
}

void usb_list_devices(void) {
    print_string("USB: ");
    print_dec(hc_count);
    print_string(" UHCI controller(s)\n");
    int n = 0;
    for (int i = 0; i < MAX_USBDEV; i++)
        n += dev_print(i);
    if (!n) print_string("  (no devices attached)\n");
}

/* ---------------------------------------------------------------- */
/* HID (boot protocol)                                               */
/* ---------------------------------------------------------------- */

/* Разбор дескриптора отчёта; 0 — нашли X и Y. */
static int parse_mouse(const uint8_t *d, int len, struct mouse_map *m) {
    int page = 0, size = 0, count = 0, id = 0, bit = 0, usage[8], n = 0;
    *m = (struct mouse_map){ .buttons = -1, .x = -1, .y = -1, .wheel = -1 };
    for (int p = 0; p < len; ) {
        int tag = d[p] & 0xFC, sz = d[p] & 3;
        if (sz == 3) sz = 4;
        if (p + 1 + sz > len) break;
        uint32_t v = 0;
        for (int i = 0; i < sz; i++) v |= (uint32_t)d[p + 1 + i] << (8 * i);
        p += 1 + sz;
        if (tag == 0x04) page = v;
        else if (tag == 0x74) size = v;
        else if (tag == 0x94) count = v;
        else if (tag == 0x84) { id = v; bit = 0; }
        else if (tag == 0x08 && n < 8) usage[n++] = v;
        else if (tag == 0x80) {                       /* Input */
            if (size > 32 || count > 64) return -1;
            if (!(v & 1) && page == 9 && size == 1 && m->buttons < 0) {
                m->buttons = bit; m->nbuttons = count < 3 ? count : 3;
            }
            for (int i = 0; !(v & 1) && page == 1 && n && i < count; i++) {
                int u = usage[i < n ? i : n - 1], at = bit + i * size;
                if (u == 0x30 && m->x < 0) { m->x = at; m->xs = size; m->id = id; }
                if (u == 0x31 && m->y < 0) { m->y = at; m->ys = size; }
                if (u == 0x38 && m->wheel < 0) { m->wheel = at; m->ws = size; }
            }
            bit += size * count;
            n = 0;
        } else if (tag == 0x90 || tag == 0xB0 || tag == 0xA0 || tag == 0xC0) n = 0;
    }
    return m->x >= 0 && m->y >= 0 ? 0 : -1;
}

static int field(const uint8_t *r, int bytes, int at, int size) {
    if (at < 0 || size < 1 || size > 24 || at + size > bytes * 8) return 0;
    int v = 0;
    for (int i = 0; i < size; i++) v |= ((r[(at + i) / 8] >> ((at + i) % 8)) & 1) << i;
    if (size > 1 && (v & (1 << (size - 1)))) v -= 1 << size;
    return v;
}

static void mouse_report(struct hid *h, int got) {
    const struct mouse_map *m = &h->map;
    const uint8_t *r = h->report;
    if (m->x < 0) {                  /* boot protocol: колесо, если прислали */
        if (got >= 3)
            gfx_mouse_move((int8_t)r[1], (int8_t)r[2], r[0] & 7,
                           got >= 4 ? -(int8_t)r[3] : 0);
        return;
    }
    if (m->id) { if (got < 1 || r[0] != m->id) return; r++; got--; }
    int btn = 0;
    for (int i = 0; i < m->nbuttons; i++)
        if (m->buttons + i < got * 8)
            btn |= ((r[(m->buttons + i) / 8] >> ((m->buttons + i) % 8)) & 1) << i;
    gfx_mouse_move(field(r, got, m->x, m->xs), field(r, got, m->y, m->ys),
                   btn, -field(r, got, m->wheel, m->ws));
}

static void arm(int i) {
    struct hid *h = &hids[i];
    td_fill(&int_td[i], PID_IN, h->addr, h->ep, h->toggle, h->report, h->len, h->ls);
    qhs[h->hc][i].element = phys(&int_td[i]);
}

static void hub_attach(int hc, int port, int addr, int ls, int mps);

static int enumerate(int hc, int port, int ls) {
    static uint8_t desc[256];
    if (control(hc, 0, ls, 8, 0x80, 6, 0x0100, 0, desc, 8)) return -1;
    int mps = desc[7] ? desc[7] : 8;
    int addr = next_addr[hc]++ % 127 + 1;
    if (control(hc, 0, ls, mps, 0x00, 5, addr, 0, 0, 0)) return -1;
    usb_delay_ms(10);
    if (control(hc, addr, ls, mps, 0x80, 6, 0x0100, 0, desc, 18)) return -1;
    int dev_cls = desc[4];
    uint16_t vid = (uint16_t)(desc[8] | (desc[9] << 8));
    uint16_t pid = (uint16_t)(desc[10] | (desc[11] << 8));
    if (control(hc, addr, ls, mps, 0x80, 6, 0x0200, 0, desc, 9)) return -1;
    int total = desc[2] | (desc[3] << 8), config = desc[5];
    if (total > (int)sizeof(desc)) total = sizeof(desc);
    if (control(hc, addr, ls, mps, 0x80, 6, 0x0200, 0, desc, total)) return -1;
    if (control(hc, addr, ls, mps, 0x00, 9, config, 0, 0, 0)) return -1;

    int hid_proto = 0, hid_iface = 0, rd_len = 0;
    int iface_class = -1, iface_sub = -1, iface_proto = -1;
    int bulk_in = 0, bulk_out = 0, mps_in = 0, mps_out = 0, msc_iface = 0;
    const char *kind = "?";
    int saw_vendor = 0;

    for (int p = 0; p + 1 < total && desc[p] >= 2 && p + desc[p] <= total; p += desc[p]) {
        const uint8_t *d = &desc[p];
        if (d[1] == 4 && d[0] >= 9) {              /* интерфейс */
            hid_iface = d[2];
            iface_class = d[5];
            iface_sub   = d[6];
            iface_proto = d[7];
            hid_proto = (iface_class == 3 && iface_sub == 1) ? iface_proto : 0;
            if (iface_class == 8 && iface_sub == 6 && iface_proto == 0x50)
                msc_iface = d[2];
            if (iface_class == 0xFF) saw_vendor = 1;
        } else if (d[1] == 0x21 && d[0] >= 9) {    /* HID */
            rd_len = d[7] | (d[8] << 8);
        } else if (d[1] == 5 && d[0] >= 7) {       /* endpoint */
            int epaddr = d[2];
            int attr = d[3] & 3;
            int epmps = (d[4] | (d[5] << 8)) & 0x7FF;
            if (hid_proto && attr == 3 && (epaddr & 0x80)) {
                int i = 0;
                while (i < MAX_HID && hids[i].used) i++;
                if (i == MAX_HID) continue;
                struct mouse_map map = { .x = -1 };
                static uint8_t rd[256];
                if (0 && hid_proto == 2 && rd_len > 0 && rd_len <= (int)sizeof(rd) &&
                    !control(hc, addr, ls, mps, 0x81, 6, 0x2200, (uint16_t)hid_iface, rd, rd_len) &&
                    !parse_mouse(rd, rd_len, &map))
                    control(hc, addr, ls, mps, 0x21, 0x0B, 1, (uint16_t)hid_iface, 0, 0); /* report */
                else {
                    map.x = -1;
                    control(hc, addr, ls, mps, 0x21, 0x0B, 0, (uint16_t)hid_iface, 0, 0); /* boot */
                }
                control(hc, addr, ls, mps, 0x21, 0x0A, 0, (uint16_t)hid_iface, 0, 0); /* idle = 0 */
                struct hid *h = &hids[i];
                *h = (struct hid){ .used = 1, .hc = hc, .port = port, .addr = addr,
                                   .ep = epaddr & 15, .ls = ls, .proto = hid_proto,
                                   .len = d[4] < 8 ? d[4] : 8, .map = map };
                arm(i);
                kind = (hid_proto == 1) ? "keyboard" : "mouse";
                serial_write(hid_proto == 1 ? "usb: keyboard\n" : "usb: mouse\n");
                hid_proto = 0;
            } else if (iface_class == 8 && iface_sub == 6 && iface_proto == 0x50 && attr == 2) {
                if (epaddr & 0x80) { bulk_in = epaddr & 15; mps_in = epmps; }
                else               { bulk_out = epaddr & 15; mps_out = epmps; }
            }
        }
    }
    if (bulk_in && bulk_out) kind = "storage";
    if (kind[0] == '?' && saw_vendor) kind = "vendor";
    if (dev_cls == 9) kind = "hub";
    dev_record(hc, port, addr, ls, vid, pid, (uint8_t)dev_cls, kind);
    if (dev_cls == 9) { hub_attach(hc, port, addr, ls, mps); return 0; }
    if (bulk_in && bulk_out)
        return msc_attach(hc, port, addr, ls, mps, msc_iface,
                          bulk_in, mps_in, bulk_out, mps_out);
    return 0;
}

/* Убрать всё, что было на порту и за ним. */
static void detach(int hc, int port) {
    for (int i = 0; i < MAX_HID; i++)
        if (hids[i].used && hids[i].hc == hc && under(hids[i].port, port)) {
            qhs[hc][i].element = T_END;
            hids[i].used = 0;
        }
    for (int i = 0; i < MAX_HUB; i++)
        if (hubs[i].used && hubs[i].hc == hc && under(hubs[i].port, port))
            hubs[i].used = 0;
    msc_detach(hc, port);
    dev_detach(hc, port);
}

/* ---- Хабы ---- */

static int hub_req(struct hub *h, int type, int req, int value, int n, void *data, int len) {
    return control(h->hc, h->addr, h->ls, h->mps, type, req, value, n, data, len);
}

static void hub_port(struct hub *h, int n, int first) {
    static uint8_t st[4];
    if (hub_req(h, 0xA3, 0, 0, n, st, 4)) return;
    int status = st[0] | st[1] << 8, change = st[2] | st[3] << 8;
    if (!first && !(change & 1)) return;
    int key_ = (h->port + 1) * 16 + n;
    hub_req(h, 0x23, 1, 16, n, 0, 0);                 /* C_PORT_CONNECTION */
    detach(h->hc, key_);
    if (!(status & 1)) return;
    usb_delay_ms(100);
    if (hub_req(h, 0x23, 3, 4, n, 0, 0)) return;      /* PORT_RESET */
    for (int t = 0; t < 20; t++) {
        usb_delay_ms(20);
        if (hub_req(h, 0xA3, 0, 0, n, st, 4)) return;
        if (st[2] & 0x10) break;                      /* C_PORT_RESET */
    }
    hub_req(h, 0x23, 1, 20, n, 0, 0);
    usb_delay_ms(20);
    if (!hub_req(h, 0xA3, 0, 0, n, st, 4) && (st[0] & 2))
        enumerate(h->hc, key_, !!(st[1] & 2));
}

static void hub_attach(int hc, int port, int addr, int ls, int mps) {
    static uint8_t d[8];
    int i = 0;
    while (i < MAX_HUB && hubs[i].used) i++;
    if (i == MAX_HUB || port >= 16 * 16 * 16) return; /* не глубже спецификации */
    struct hub *h = &hubs[i];
    *h = (struct hub){ .used = 1, .hc = hc, .port = port, .addr = addr, .ls = ls, .mps = mps };
    if (hub_req(h, 0xA0, 6, 0x2900, 0, d, 8)) { h->used = 0; return; }
    h->ports = d[2] > 15 ? 15 : d[2];
    int good = d[5] * 2;
    serial_write("usb: hub\n");
    for (int n = 1; n <= h->ports; n++) hub_req(h, 0x23, 3, 8, n, 0, 0); /* PORT_POWER */
    usb_delay_ms(good + 100);
    for (int n = 1; n <= h->ports && h->used; n++) hub_port(h, n, 1);
}

static void check_hubs(void) {
    for (int i = 0; i < MAX_HUB; i++)
        for (int n = 1; hubs[i].used && n <= hubs[i].ports; n++)
            hub_port(&hubs[i], n, 0);
}

static void check_port(int hc, int port, int first) {
    uint16_t reg = io[hc] + 0x10 + port * 2;
    uint16_t s = inw_(reg);
    if (!first && !(s & 0x02)) return;          /* ничего не изменилось */

    detach(hc, port);
    outw_(reg, 0x0A);                           /* сбросить флаги изменений */
    if (!(s & 0x01)) return;

    usb_delay_ms(100);                          /* дребезг контактов */
    for (int attempt = 0; attempt < 3; attempt++) {
        outw_(reg, 0x200); usb_delay_ms(50);    /* reset */
        outw_(reg, 0);     usb_delay_ms(10);
        outw_(reg, 0x0E);  usb_delay_ms(20);    /* enable */
        s = inw_(reg);
        if ((s & 0x05) == 0x05 && enumerate(hc, port, !!(s & 0x100)) == 0)
            return;
        if (!(inw_(reg) & 0x01)) return;        /* устройство отключили */
        usb_delay_ms(200);
    }
    serial_write("usb: port enumeration failed\n");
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
    if (changed & 0x01) key(r[0] & 0x01 ? 0x1D : 0x9D, 0);   /* Ctrl */
    if (changed & 0x10) key(r[0] & 0x10 ? 0x1D : 0x9D, 1);
    if (changed & 0x04) key(r[0] & 0x04 ? 0x38 : 0xB8, 0);   /* левый Alt */
    if (changed & 0x02) key(r[0] & 0x02 ? 0x2A : 0xAA, 0);
    if (changed & 0x20) key(r[0] & 0x20 ? 0x36 : 0xB6, 0);
    if (changed & r[0] & 0x40) key(0x38, 1);    /* правый Alt — раскладка */
    for (int i = 2; i < 8; i++) {
        uint8_t u = r[i];
        int held = 0;
        for (int j = 2; j < 8; j++) held |= h->prev[j] == u;
        if (!u || held) continue;
        if (u >= 4 && u <= 0x39) key(scancode[u - 4], 0);
        else if (u == 0x3A || u == 0x3B) key(0x3B + u - 0x3A, 0); /* F1, F2 */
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
            if (h->proto == 2) mouse_report(h, got);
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
            usb_delay_ms(10);
        pci_config_write32(b, s, f, eecp + 4, 0);   /* отключить SMI */
    }
    volatile uint32_t *op = (volatile uint32_t *)(uintptr_t)(base + (cap[0] & 0xFF));
    op[0] &= ~1u;       /* стоп */
    usb_delay_ms(20);
    op[16] = 0;         /* CONFIGFLAG = 0 */
}

static void uhci_setup(uint8_t b, uint8_t s, uint8_t f) {
    uint32_t bar = pci_config_read32(b, s, f, 0x20);
    if (!(bar & 1) || hc_count == MAX_HC) return;
    int n = hc_count++;
    io[n] = bar & 0xFFE0;
    pci_config_write32(b, s, f, 4, (pci_config_read32(b, s, f, 4) & 0xFFFF) | 0x05);
    pci_config_write32(b, s, f, 0xC0, 0x8F00);  /* выключить эмуляцию BIOS */

    outw_(io[n], 0x04); usb_delay_ms(50);       /* глобальный сброс */
    outw_(io[n], 0);    usb_delay_ms(10);
    outw_(io[n] + 4, 0);                        /* без прерываний: опрос */

    for (int i = 0; i <= MAX_HID; i++) {
        qhs[n][i].head    = i < MAX_HID ? phys(&qhs[n][i + 1]) | T_QH : T_END;
        qhs[n][i].element = T_END;
    }
    for (int i = 0; i < 1024; i++) frames[n][i] = phys(&qhs[n][0]) | T_QH;
    outl_(io[n] + 8, phys(frames[n]));
    outw_(io[n] + 6, 0);
    outw_(io[n], 0xC1);                         /* run, configured, 64 байта */
    usb_delay_ms(20);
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

/* Синхронная инициализация USB (до монтирования корня). */
void usb_init(void) {
    if (usb_inited) return;
    usb_inited = 1;
    pci_scan(0x20, ehci_release);
    pci_scan(0x00, uhci_setup);
    serial_write("usb: uhci controllers\n");
    /* Дать устройствам время подключиться (порт после сброса контроллера
       может ещё не показывать наличие устройства). */
    for (int wait = 0; wait < 100; wait++) {
        int any = 0;
        for (int c = 0; c < hc_count; c++)
            for (int p = 0; p < 2; p++)
                if (inw_(io[c] + 0x10 + p * 2) & 0x01) any = 1;
        if (any) break;
        usb_delay_ms(10);
    }
    for (int c = 0; c < hc_count; c++)
        for (int p = 0; p < 2; p++) check_port(c, p, 1);
    print_string("USB: ");
    print_dec(hc_count);
    print_string(" UHCI controller(s)\n");
}

static void usb_task(void *arg) {
    (void)arg;
    for (int tick = 0;; tick++) {
        poll();
        if (tick % 50 == 0)
            for (int c = 0; c < hc_count; c++)
                for (int p = 0; p < 2; p++) check_port(c, p, 0);
        if (tick % 50 == 25) check_hubs();
        sched_sleep_ms(10);
    }
}

void usb_hid_start(void) {
    usb_init();
    sched_create("usb", usb_task, 0, 8192);
}
