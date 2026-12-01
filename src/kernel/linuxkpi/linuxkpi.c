/**
 * @file linuxkpi.c
 * @brief Реализация слоя совместимости с драйверами Linux (source-level).
 *
 * Этот файл собирается В СОСТАВЕ ЯДРА и реализует функции/структуры, которые
 * объявлены в заголовках <linux/...>. Драйверы (например modules/8139too.c)
 * перекомпилируются под наше ядро, используя те же заголовки — благодаря этому
 * layout структур совпадает и бинарная совместимость с ядром Linux не нужна.
 *
 * Что здесь связывается:
 *   - printk/pr_*      → консоль ядра;
 *   - kmalloc/kzalloc  → куча ядра;
 *   - ioremap/udelay   → идентичное отображение памяти и PIT;
 *   - struct pci_driver→ шина PCI ядра (drivers/pci.c);
 *   - struct net_device→ интерфейс стека lwip (netif).
 */

#include <stdarg.h>
#include <stddef.h>

/* lwip подключаем раньше KPI: он определяет htons()/ntohl() и т.п. */
#define LWIP_DONT_PROVIDE_BYTEORDER_FUNCTIONS 1

#include "lwip/opt.h"
#include "lwip/err.h"
#include "lwip/pbuf.h"
#include "lwip/netif.h"
#include "lwip/etharp.h"
#include "lwip/tcpip.h"
#include "lwip/ip_addr.h"
#include "lwip/ip4_addr.h"
#include "netif/ethernet.h"

#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/errno.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/skbuff.h>
#include <linux/pci.h>
#include <linux/netdevice.h>
#include <linux/etherdevice.h>
#include <linux/if_ether.h>

#include "linuxkpi.h"
#include "../console.h"
#include "../video/video.h"
#include "../memory/memory.h"
#include "../drivers/pci.h"
#include "../drivers/pit.h"
#include "../net/net.h"

/* ====================================================================== */
/*  printk: минимальный vsnprintf + вывод в консоль ядра                  */
/* ====================================================================== */

struct kpi_out {
    char  *buf;
    size_t size;
    size_t pos;
};

static void kpi_put(struct kpi_out *o, char c) {
    if (o->buf && o->pos + 1 < o->size) {
        o->buf[o->pos] = c;
    }
    o->pos++;
}

static void kpi_put_padded(struct kpi_out *o, const char *s, int len,
                           int width, char pad, int left) {
    if (!left) {
        for (int i = len; i < width; i++) kpi_put(o, pad);
    }
    for (int i = 0; i < len; i++) kpi_put(o, s[i]);
    if (left) {
        for (int i = len; i < width; i++) kpi_put(o, ' ');
    }
}

/* Вывести целое число с основанием base (neg — знак для signed). */
static void kpi_put_int(struct kpi_out *o, unsigned long v, int base, int upper,
                        int neg, int width, char pad, int left) {
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char rev[32];
    int rn = 0;

    if (v == 0) {
        rev[rn++] = '0';
    }
    while (v) {
        rev[rn++] = digits[v % (unsigned long)base];
        v /= (unsigned long)base;
    }

    char out[40];
    int on = 0;
    if (neg) out[on++] = '-';
    for (int i = rn - 1; i >= 0; i--) out[on++] = rev[i];

    kpi_put_padded(o, out, on, width, pad, left);
}

static int kpi_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap) {
    struct kpi_out o = { buf, size, 0 };

    for (const char *p = fmt; *p; p++) {
        if (*p != '%') {
            kpi_put(&o, *p);
            continue;
        }

        p++; /* пропускаем '%' */

        int left = 0;
        char pad = ' ';
        while (*p == '-' || *p == '0') {
            if (*p == '-') left = 1;
            else if (!left) pad = '0';
            p++;
        }

        int width = 0;
        while (*p >= '0' && *p <= '9') {
            width = width * 10 + (*p - '0');
            p++;
        }

        int islong = 0;
        while (*p == 'l' || *p == 'z' || *p == 'h' || *p == 't') {
            if (*p == 'l' || *p == 'z' || *p == 't') islong = 1;
            p++;
        }

        switch (*p) {
        case 'd':
        case 'i': {
            long sv = islong ? va_arg(ap, long) : (long)va_arg(ap, int);
            int neg = sv < 0;
            unsigned long uv = neg ? (unsigned long)(-(sv + 1)) + 1UL
                                   : (unsigned long)sv;
            kpi_put_int(&o, uv, 10, 0, neg, width, pad, left);
            break;
        }
        case 'u':
        case 'x':
        case 'X': {
            unsigned long uv = islong ? va_arg(ap, unsigned long)
                                      : (unsigned long)va_arg(ap, unsigned int);
            int upper = (*p == 'X');
            kpi_put_int(&o, uv, (*p == 'u') ? 10 : 16, upper, 0, width, pad, left);
            break;
        }
        case 'p': {
            unsigned long uv = (unsigned long)va_arg(ap, void *);
            char hex[2 + 16 + 1];
            int n = 0;
            hex[n++] = '0';
            hex[n++] = 'x';
            const char *digits = "0123456789abcdef";
            char rev[16];
            int rn = 0;
            if (uv == 0) rev[rn++] = '0';
            while (uv) { rev[rn++] = digits[uv & 0xF]; uv >>= 4; }
            for (int i = rn - 1; i >= 0; i--) hex[n++] = rev[i];
            kpi_put_padded(&o, hex, n, width, pad, left);
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            int len = 0;
            while (s[len]) len++;
            kpi_put_padded(&o, s, len, width, pad, left);
            break;
        }
        case 'c': {
            char c = (char)va_arg(ap, int);
            kpi_put(&o, c);
            break;
        }
        case '%': {
            kpi_put(&o, '%');
            break;
        }
        default:
            kpi_put(&o, '%');
            if (*p) kpi_put(&o, *p);
            break;
        }

        if (!*p) break;
    }

    if (buf && size > 0) {
        size_t n = o.pos < size ? o.pos : size - 1;
        buf[n] = '\0';
    }
    return (int)o.pos;
}

int printk(const char *fmt, ...) {
    /* Срезаем префикс уровня логирования вида "<3>". */
    if (fmt && fmt[0] == '<' && fmt[1] >= '0' && fmt[1] <= '7' && fmt[2] == '>') {
        fmt += 3;
    }

    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = kpi_vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    console_print(buf);
    return n;
}

/* ====================================================================== */
/*  slab: kzalloc поверх кучи ядра                                       */
/* ====================================================================== */

void *kzalloc(size_t size, u32 flags) {
    (void)flags;
    void *p = kmalloc(size);
    if (p) {
        memory_set(p, 0, size);
    }
    return p;
}

/* ====================================================================== */
/*  io / delay                                                           */
/* ====================================================================== */

void *ioremap(unsigned long phys, unsigned long size) {
    (void)size;
    /* В нашем ядре виртуальный адрес == физическому, пейджинга нет. */
    return (void *)phys;
}

void iounmap(void *addr) {
    (void)addr;
}

void udelay(unsigned long usecs) {
    /* Грубая занятая задержка (точность не критична для инициализации). */
    for (volatile unsigned long i = 0; i < usecs * 200UL; i++) {
        __asm__ volatile("" ::: "memory");
    }
}

void mdelay(unsigned long msecs) {
    pit_sleep_ms((uint32_t)msecs);
}

void msleep(unsigned int msecs) {
    pit_sleep_ms((uint32_t)msecs);
}

/* ====================================================================== */
/*  sk_buff                                                              */
/* ====================================================================== */

struct sk_buff *alloc_skb(unsigned int size, u32 gfp) {
    (void)gfp;
    struct sk_buff *skb = (struct sk_buff *)kmalloc(sizeof(struct sk_buff));
    if (!skb) return NULL;

    unsigned char *buf = (unsigned char *)kmalloc(size ? size : 1);
    if (!buf) {
        kfree(skb);
        return NULL;
    }

    skb->next = NULL;
    skb->prev = NULL;
    skb->head = buf;
    skb->data = buf;
    skb->tail = buf;
    skb->end  = buf + size;
    skb->len  = 0;
    skb->dev  = NULL;
    return skb;
}

void dev_kfree_skb(struct sk_buff *skb) {
    if (!skb) return;
    if (skb->head) kfree(skb->head);
    kfree(skb);
}

/* ====================================================================== */
/*  PCI                                                                  */
/* ====================================================================== */

/* Узел списка «закреплённых» pci_dev: драйвер хранит указатель на pci_dev
 * (например 8139too в tp->pci_dev), поэтому он должен жить дольше probe(). */
struct kpi_pcidev {
    struct pci_dev dev;
    struct pci_driver *owner;
    struct kpi_pcidev *next;
};

static struct kpi_pcidev *g_pcidevs = NULL;

static int kpi_pci_id_match(const struct pci_device_id *id, u16 vendor,
                            u16 device, u32 classcode) {
    if (id->vendor != (u32)PCI_ANY_ID && id->vendor != vendor) return 0;
    if (id->device != (u32)PCI_ANY_ID && id->device != device) return 0;
    if (id->class_mask) {
        if ((classcode & id->class_mask) != (id->class & id->class_mask)) {
            return 0;
        }
    }
    return 1;
}

static void kpi_pci_fill(struct pci_dev *d, u8 bus, u8 slot, u8 func,
                         struct pci_driver *drv) {
    uint32_t idr = pci_config_read32(bus, slot, func, 0x00);

    d->vendor = (u16)(idr & 0xFFFF);
    d->device = (u16)(idr >> 16);
    d->bus    = bus;
    d->slot   = slot;
    d->func   = func;
    d->irq    = pci_config_read8(bus, slot, func, 0x3C);
    d->name   = drv->name;
    d->id     = NULL;
    d->driver_data = NULL;

    for (int i = 0; i < 6; i++) {
        uint8_t off = (uint8_t)(0x10 + i * 4);
        uint32_t bar = pci_config_read32(bus, slot, func, off);

        if (bar == 0) {
            d->resource[i] = 0;
            d->resource_len[i] = 0;
            d->resource_flags[i] = 0;
            continue;
        }

        if (bar & 0x1) {
            d->resource_flags[i] = IORESOURCE_IO;
            d->resource[i] = (unsigned long)(bar & ~0x3u);
        } else {
            d->resource_flags[i] = IORESOURCE_MEM;
            d->resource[i] = (unsigned long)(bar & ~0xFu);
        }

        /* Определяем размер региона: пишем маску и читаем, какие биты
         * адреса реализованы аппаратурой. */
        pci_config_write32(bus, slot, func, off, 0xFFFFFFFFu);
        uint32_t mask = pci_config_read32(bus, slot, func, off);
        pci_config_write32(bus, slot, func, off, bar);

        if (d->resource_flags[i] == IORESOURCE_IO) {
            d->resource_len[i] = (unsigned long)(~(mask & ~0x3u) + 1u);
        } else {
            d->resource_len[i] = (unsigned long)(~(mask & ~0xFu) + 1u);
        }
    }
}

int pci_register_driver(struct pci_driver *drv) {
    if (!drv || !drv->id_table) return -EINVAL;

    int matched = 0;

    for (uint16_t bus = 0; bus < 256; bus++) {
        for (uint8_t slot = 0; slot < 32; slot++) {
            uint32_t id0 = pci_config_read32((uint8_t)bus, slot, 0, 0x00);
            if ((id0 & 0xFFFF) == 0xFFFF) continue;

            uint8_t hdr = pci_config_read8((uint8_t)bus, slot, 0, 0x0E);
            int nfunc = (hdr & 0x80) ? 8 : 1;

            for (int f = 0; f < nfunc; f++) {
                uint32_t idr = pci_config_read32((uint8_t)bus, slot, (uint8_t)f, 0x00);
                if ((idr & 0xFFFF) == 0xFFFF) continue;

                u16 vendor = (u16)(idr & 0xFFFF);
                u16 device = (u16)(idr >> 16);
                uint32_t cc = pci_config_read32((uint8_t)bus, slot, (uint8_t)f, 0x08);
                uint32_t classcode = (cc & 0xFFFFFF00u) >> 8;

                for (const struct pci_device_id *id = drv->id_table;
                     id->vendor || id->device || id->class_mask ||
                     id->subvendor || id->subdevice;
                     id++) {
                    if (!kpi_pci_id_match(id, vendor, device, classcode)) {
                        continue;
                    }

                    struct kpi_pcidev *node =
                        (struct kpi_pcidev *)kzalloc(sizeof(struct kpi_pcidev), 0);
                    if (!node) return -ENOMEM;

                    node->owner = drv;
                    node->next = g_pcidevs;
                    g_pcidevs = node;

                    kpi_pci_fill(&node->dev, (u8)bus, slot, (u8)f, drv);
                    node->dev.id = id;

                    if (drv->probe) {
                        drv->probe(&node->dev, id);
                    }
                    matched++;
                    break; /* один id на функцию */
                }
            }
        }
    }

    return matched ? 0 : -ENODEV;
}

void pci_unregister_driver(struct pci_driver *drv) {
    struct kpi_pcidev **pp = &g_pcidevs;
    while (*pp) {
        struct kpi_pcidev *node = *pp;
        if (node->owner == drv) {
            if (drv->remove) drv->remove(&node->dev);
            *pp = node->next;
            kfree(node);
        } else {
            pp = &node->next;
        }
    }
}

int pci_enable_device(struct pci_dev *dev) {
    if (!dev) return -EINVAL;
    uint32_t c = pci_config_read32(dev->bus, dev->slot, dev->func, 0x04);
    u16 cmd = (u16)(c & 0xFFFF);
    cmd |= 0x0001; /* I/O Space Enable  */
    cmd |= 0x0002; /* Memory Space Enable */
    c = (c & 0xFFFF0000u) | cmd;
    pci_config_write32(dev->bus, dev->slot, dev->func, 0x04, c);
    return 0;
}

void pci_disable_device(struct pci_dev *dev) {
    (void)dev;
}

void pci_set_master(struct pci_dev *dev) {
    if (!dev) return;
    uint32_t c = pci_config_read32(dev->bus, dev->slot, dev->func, 0x04);
    u16 cmd = (u16)(c & 0xFFFF);
    cmd |= 0x0004; /* Bus Master Enable */
    c = (c & 0xFFFF0000u) | cmd;
    pci_config_write32(dev->bus, dev->slot, dev->func, 0x04, c);
}

int pci_read_config_byte(struct pci_dev *dev, int where, u8 *val) {
    if (!dev || !val) return -EINVAL;
    *val = pci_config_read8(dev->bus, dev->slot, dev->func, (uint8_t)where);
    return 0;
}

int pci_read_config_word(struct pci_dev *dev, int where, u16 *val) {
    if (!dev || !val) return -EINVAL;
    *val = pci_config_read16(dev->bus, dev->slot, dev->func, (uint8_t)where);
    return 0;
}

int pci_read_config_dword(struct pci_dev *dev, int where, u32 *val) {
    if (!dev || !val) return -EINVAL;
    *val = pci_config_read32(dev->bus, dev->slot, dev->func, (uint8_t)where);
    return 0;
}

int pci_write_config_dword(struct pci_dev *dev, int where, u32 val) {
    if (!dev) return -EINVAL;
    pci_config_write32(dev->bus, dev->slot, dev->func, (uint8_t)where, val);
    return 0;
}

int pci_write_config_word(struct pci_dev *dev, int where, u16 val) {
    if (!dev) return -EINVAL;
    uint32_t old = pci_config_read32(dev->bus, dev->slot, dev->func, (uint8_t)where);
    uint32_t shift = (uint32_t)(where & 2) * 8;
    uint32_t mask = 0xFFFFu << shift;
    uint32_t nv = (old & ~mask) | ((uint32_t)val << shift);
    pci_config_write32(dev->bus, dev->slot, dev->func, (uint8_t)where, nv);
    return 0;
}

int pci_write_config_byte(struct pci_dev *dev, int where, u8 val) {
    if (!dev) return -EINVAL;
    uint32_t old = pci_config_read32(dev->bus, dev->slot, dev->func, (uint8_t)where);
    uint32_t shift = (uint32_t)(where & 3) * 8;
    uint32_t mask = 0xFFu << shift;
    uint32_t nv = (old & ~mask) | ((uint32_t)val << shift);
    pci_config_write32(dev->bus, dev->slot, dev->func, (uint8_t)where, nv);
    return 0;
}

/* ====================================================================== */
/*  net_device ⇄ lwip netif                                              */
/* ====================================================================== */

struct kpi_netdev {
    struct net_device *dev;
    struct netif       netif;
    struct kpi_netdev *next;
};

static struct kpi_netdev *g_kpi_devs = NULL;
static int                g_kpi_count = 0;

/* --- Передача: lwip pbuf → ndo_start_xmit() --- */
static err_t kpi_linkoutput(struct netif *netif, struct pbuf *p) {
    struct kpi_netdev *kn = (struct kpi_netdev *)netif->state;
    if (!kn || !kn->dev || !kn->dev->netdev_ops ||
        !kn->dev->netdev_ops->ndo_start_xmit) {
        return ERR_IF;
    }

    struct net_device *dev = kn->dev;
    unsigned int len = p->tot_len;

    struct sk_buff *skb = alloc_skb(len, GFP_KERNEL);
    if (!skb) return ERR_MEM;

    unsigned char *dst = skb->data;
    for (struct pbuf *q = p; q != NULL; q = q->next) {
        memory_copy(dst, q->payload, q->len);
        dst += q->len;
    }
    skb->len = len;
    skb->dev = dev;

    /* ndo_start_xmit «потребляет» skb (освобождает его сам, как в Linux). */
    dev->netdev_ops->ndo_start_xmit(skb, dev);
    return ERR_OK;
}

static err_t kpi_netif_init(struct netif *netif) {
    struct kpi_netdev *kn = (struct kpi_netdev *)netif->state;
    struct net_device *dev = kn->dev;

    netif->name[0] = 'r';
    netif->name[1] = 'k';
    netif->output     = etharp_output;
    netif->linkoutput = kpi_linkoutput;
    netif->mtu        = (u16_t)(dev->mtu ? dev->mtu : 1500);
    netif->hwaddr_len = ETH_ALEN;
    for (int i = 0; i < ETH_ALEN; i++) {
        netif->hwaddr[i] = dev->dev_addr[i];
    }
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP |
                   NETIF_FLAG_ETHERNET | NETIF_FLAG_LINK_UP;
    return ERR_OK;
}

struct net_device *alloc_etherdev(int sizeof_priv) {
    size_t priv = (sizeof_priv > 0) ? (size_t)sizeof_priv : 0;
    struct net_device *dev =
        (struct net_device *)kzalloc(sizeof(struct net_device) + priv, GFP_KERNEL);
    if (!dev) return NULL;

    dev->addr_len = ETH_ALEN;
    dev->mtu      = 1500;
    dev->kpi      = NULL;
    dev->netdev_ops = NULL;
    return dev;
}

void free_netdev(struct net_device *dev) {
    if (!dev) return;
    kfree(dev);
}

/* --- Регистрация netif выполняется в контексте tcpip_thread --- */
struct kpi_reg_ctx {
    struct kpi_netdev *kn;
    int rc;
};

static void kpi_register_cb(void *arg) {
    struct kpi_reg_ctx *ctx = (struct kpi_reg_ctx *)arg;
    struct kpi_netdev *kn = ctx->kn;

    ip4_addr_t any;
    IP4_ADDR(&any, 0, 0, 0, 0);

    if (netif_add(&kn->netif, &any, &any, &any, kn,
                  kpi_netif_init, tcpip_input) == NULL) {
        ctx->rc = -1;
        return;
    }
    netif_set_up(&kn->netif);
    netif_set_link_up(&kn->netif);
    ctx->rc = 0;
}

int register_netdev(struct net_device *dev) {
    if (!dev) return -EINVAL;
    if (!net_is_up()) {
        console_println("linuxkpi: сетевой стек не инициализирован");
        return -ENODEV;
    }

    struct kpi_netdev *kn =
        (struct kpi_netdev *)kzalloc(sizeof(struct kpi_netdev), GFP_KERNEL);
    if (!kn) return -ENOMEM;

    kn->dev = dev;
    dev->kpi = kn;

    struct kpi_reg_ctx ctx;
    ctx.kn = kn;
    ctx.rc = -1;
    tcpip_callback_wait(kpi_register_cb, &ctx);

    if (ctx.rc != 0) {
        dev->kpi = NULL;
        kfree(kn);
        return -EIO;
    }

    if (dev->netdev_ops && dev->netdev_ops->ndo_init) {
        dev->netdev_ops->ndo_init(dev);
    }
    if (dev->netdev_ops && dev->netdev_ops->ndo_open) {
        if (dev->netdev_ops->ndo_open(dev) != 0) {
            console_println("linuxkpi: ndo_open() завершился ошибкой");
        }
    }

    kn->next = g_kpi_devs;
    g_kpi_devs = kn;
    g_kpi_count++;
    return 0;
}

static void kpi_unregister_cb(void *arg) {
    struct kpi_netdev *kn = (struct kpi_netdev *)arg;
    netif_set_down(&kn->netif);
    netif_remove(&kn->netif);
}

void unregister_netdev(struct net_device *dev) {
    if (!dev || !dev->kpi) return;
    struct kpi_netdev *kn = (struct kpi_netdev *)dev->kpi;

    if (dev->netdev_ops && dev->netdev_ops->ndo_stop) {
        dev->netdev_ops->ndo_stop(dev);
    }
    tcpip_callback_wait(kpi_unregister_cb, kn);

    struct kpi_netdev **pp = &g_kpi_devs;
    while (*pp) {
        if (*pp == kn) {
            *pp = kn->next;
            if (g_kpi_count > 0) g_kpi_count--;
            break;
        }
        pp = &(*pp)->next;
    }

    dev->kpi = NULL;
    kfree(kn);
}

/* --- Приём: драйвер вызывает netif_rx(skb) --- */
int netif_rx(struct sk_buff *skb) {
    if (!skb) return 0;

    struct net_device *dev = skb->dev;
    if (!dev || !dev->kpi) {
        dev_kfree_skb(skb);
        return 0;
    }

    struct kpi_netdev *kn = (struct kpi_netdev *)dev->kpi;

    struct pbuf *p = pbuf_alloc(PBUF_RAW, (u16_t)skb->len, PBUF_POOL);
    if (p) {
        if (pbuf_take(p, skb->data, (u16_t)skb->len) == ERR_OK) {
            if (kn->netif.input(p, &kn->netif) != ERR_OK) {
                pbuf_free(p);
            }
        } else {
            pbuf_free(p);
        }
    }

    dev_kfree_skb(skb);
    return 0;
}

/* ====================================================================== */
/*  Ядро-сторонний API (вызывается из net.c)                              */
/* ====================================================================== */

void kpi_net_poll(void) {
    for (struct kpi_netdev *kn = g_kpi_devs; kn; kn = kn->next) {
        struct net_device *dev = kn->dev;
        if (dev->netdev_ops && dev->netdev_ops->ndo_rx_poll) {
            dev->netdev_ops->ndo_rx_poll(dev);
        }
    }
}

static void kpi_print_mac(const unsigned char *mac) {
    const char *hex = "0123456789abcdef";
    for (int i = 0; i < ETH_ALEN; i++) {
        if (i) print_string(":");
        char s[3];
        s[0] = hex[(mac[i] >> 4) & 0xF];
        s[1] = hex[mac[i] & 0xF];
        s[2] = '\0';
        print_string(s);
    }
}

void kpi_net_dump(void) {
    for (struct kpi_netdev *kn = g_kpi_devs; kn; kn = kn->next) {
        struct net_device *dev = kn->dev;

        print_string("rk0: MAC ");
        kpi_print_mac(dev->dev_addr);
        print_string("\n");
        print_string("      link UP (linuxkpi)\n");
        print_string("      inet ");
        {
            const ip4_addr_t *ip = netif_ip4_addr(&kn->netif);
            print_string(ip4addr_ntoa(ip));
        }
        print_string("\n");
        print_string("      rx=");
        print_dec((int)dev->stats.rx_packets);
        print_string(" packets  tx=");
        print_dec((int)dev->stats.tx_packets);
        print_string(" packets\n");
    }
}

int kpi_net_count(void) {
    return g_kpi_count;
}
