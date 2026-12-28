/**
 * @file sysinfo.c
 * @brief Сбор сведений о системе для приложений: CPU, память, дисплей, диски,
 *        сеть и список PCI-устройств.
 */
#include "sysinfo.h"
#include "memory/memory.h"
#include "gfx/gfx.h"
#include "block/block.h"
#include "drivers/e1000.h"
#include "drivers/pci.h"
#include "sched/sched.h"

static void zero_bytes(void *dst, unsigned int n) {
    unsigned char *p = (unsigned char *)dst;
    for (unsigned int i = 0; i < n; i++) p[i] = 0;
}

static void copy_str(char *dst, unsigned int cap, const char *src) {
    unsigned int i = 0;
    if (!cap) return;
    for (; i + 1 < cap && src[i]; i++) dst[i] = src[i];
    dst[i] = 0;
}

static void trim_right(char *s) {
    int n = 0;
    while (s[n]) n++;
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = 0;
}

static void cpuid_leaf(unsigned int leaf, unsigned int *a, unsigned int *b,
                       unsigned int *c, unsigned int *d) {
    __asm__ volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d)
                     : "a"(leaf), "c"(0));
}

static void read_cpu(struct ac_sysinfo *out) {
    unsigned int a, b, c, d;
    cpuid_leaf(0, &a, &b, &c, &d);

    char vendor[13];
    for (int i = 0; i < 4; i++) {
        vendor[i]     = (char)(b >> (8 * i));
        vendor[4 + i] = (char)(d >> (8 * i));
        vendor[8 + i] = (char)(c >> (8 * i));
    }
    vendor[12] = 0;
    copy_str(out->cpu_vendor, sizeof(out->cpu_vendor), vendor);

    char brand[49];
    zero_bytes(brand, sizeof(brand));
    cpuid_leaf(0x80000000u, &a, &b, &c, &d);
    if (a >= 0x80000004u) {
        for (unsigned int leaf = 0; leaf < 3; leaf++) {
            cpuid_leaf(0x80000002u + leaf, &a, &b, &c, &d);
            unsigned int regs[4] = { a, b, c, d };
            for (int r = 0; r < 4; r++)
                for (int k = 0; k < 4; k++)
                    brand[leaf * 16 + r * 4 + k] = (char)(regs[r] >> (8 * k));
        }
        brand[48] = 0;
        int start = 0;
        while (brand[start] == ' ') start++;
        if (brand[start]) {
            copy_str(out->cpu_brand, sizeof(out->cpu_brand), brand + start);
            trim_right(out->cpu_brand);
            return;
        }
    }
#ifdef __x86_64__
    copy_str(out->cpu_brand, sizeof(out->cpu_brand), "Generic x86_64 processor");
#else
    copy_str(out->cpu_brand, sizeof(out->cpu_brand), "Generic x86 processor");
#endif
}

void sysinfo_fill(struct ac_sysinfo *out) {
    zero_bytes(out, sizeof(*out));
    copy_str(out->version, sizeof(out->version), AC_VERSION);
#ifdef __x86_64__
    copy_str(out->arch, sizeof(out->arch), "x86_64");
#else
    copy_str(out->arch, sizeof(out->arch), "i686");
#endif
    read_cpu(out);

    out->mem_total_kb = (unsigned long long)physical_memory_manager.total_pages * 4ULL;
    out->mem_free_kb  = (unsigned long long)physical_memory_manager.free_pages * 4ULL;
    out->heap_total   = kernel_heap.total_size;
    out->heap_used    = kernel_heap.used_size;
    out->uptime_ms    = (unsigned int)(sched_ticks() * 10u);

    struct ac_fb fb;
    gfx_size(&fb);
    out->width  = fb.width;
    out->height = fb.height;
    copy_str(out->display, sizeof(out->display), gfx_driver());

    struct block_device *disk = block_first();
    if (disk) {
        copy_str(out->disk, sizeof(out->disk), disk->name);
        out->disk_bytes = (unsigned long long)disk->sector_count * 512ULL;
    }

    if (e1000_present()) {
        out->nic_present = 1;
        out->nic_link = e1000_link_up() ? 1 : 0;
        e1000_get_mac(out->nic_mac);
        copy_str(out->nic, sizeof(out->nic), "e1000");
    }
}

unsigned int sysinfo_pci_list(struct ac_pci_dev *out, unsigned int max) {
    unsigned int count = 0;

    for (unsigned int bus = 0; bus < 256; bus++) {
        for (unsigned int slot = 0; slot < 32; slot++) {
            uint32_t id = pci_config_read32((uint8_t)bus, (uint8_t)slot, 0, 0x00);
            if ((id & 0xFFFFu) == 0xFFFFu) continue;

            int nfunc = (pci_config_read8((uint8_t)bus, (uint8_t)slot, 0, 0x0E) & 0x80)
                        ? 8 : 1;
            for (int func = 0; func < nfunc; func++) {
                uint32_t fid = func
                    ? pci_config_read32((uint8_t)bus, (uint8_t)slot,
                                        (uint8_t)func, 0x00)
                    : id;
                if ((fid & 0xFFFFu) == 0xFFFFu) continue;

                if (out && count < max) {
                    struct ac_pci_dev *d = &out[count];
                    zero_bytes(d, sizeof(*d));
                    d->vendor_id = (unsigned short)(fid & 0xFFFFu);
                    d->device_id = (unsigned short)(fid >> 16);
                    d->bus  = (unsigned char)bus;
                    d->slot = (unsigned char)slot;
                    d->func = (unsigned char)func;

                    uint32_t cc = pci_config_read32((uint8_t)bus, (uint8_t)slot,
                                                    (uint8_t)func, 0x08);
                    d->revision   = (unsigned char)(cc & 0xFFu);
                    d->prog_if    = (unsigned char)((cc >> 8) & 0xFFu);
                    d->subclass   = (unsigned char)((cc >> 16) & 0xFFu);
                    d->class_code = (unsigned char)((cc >> 24) & 0xFFu);
                    d->irq_line   = pci_config_read8((uint8_t)bus, (uint8_t)slot,
                                                     (uint8_t)func, 0x3C);
                    for (int b = 0; b < 6; b++)
                        d->bar[b] = pci_config_read32((uint8_t)bus, (uint8_t)slot,
                                                      (uint8_t)func,
                                                      (uint8_t)(0x10 + b * 4));
                }
                count++;
            }
        }
    }
    return count;
}
