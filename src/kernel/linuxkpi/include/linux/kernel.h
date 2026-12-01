/**
 * @file linux/kernel.h
 * @brief Базовые макросы и printk для LinuxKPI.
 */

#ifndef _LINUXKPI_LINUX_KERNEL_H
#define _LINUXKPI_LINUX_KERNEL_H

#include <linux/types.h>

/* Уровни логирования (в нашем ядре не влияют на фильтрацию). */
#define KERN_EMERG   "<0>"
#define KERN_ALERT   "<1>"
#define KERN_CRIT    "<2>"
#define KERN_ERR     "<3>"
#define KERN_WARNING "<4>"
#define KERN_NOTICE  "<5>"
#define KERN_INFO    "<6>"
#define KERN_DEBUG   "<7>"

/* Форматированный вывод в консоль ядра. Реализован в linuxkpi.c. */
int printk(const char *fmt, ...);

#define pr_info(fmt, ...)  printk(KERN_INFO fmt, ##__VA_ARGS__)
#define pr_err(fmt, ...)   printk(KERN_ERR fmt, ##__VA_ARGS__)
#define pr_warn(fmt, ...)  printk(KERN_WARNING fmt, ##__VA_ARGS__)

#define ARRAY_SIZE(arr) (sizeof(arr) / sizeof((arr)[0]))

#define min(a, b) ({ __typeof__(a) _a = (a); __typeof__(b) _b = (b); _a < _b ? _a : _b; })
#define max(a, b) ({ __typeof__(a) _a = (a); __typeof__(b) _b = (b); _a > _b ? _a : _b; })
#define clamp(v, lo, hi) min(max(v, lo), hi)

#ifndef container_of
#define container_of(ptr, type, member) \
    ((type *)((char *)(ptr) - offsetof(type, member)))
#endif

#define likely(x)   __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)

#define BIT(n) (1UL << (n))
#define GENMASK(h, l) (((~0UL) << (l)) & (~0UL >> (sizeof(unsigned long) * 8 - 1 - (h))))

#define DIV_ROUND_UP(n, d) (((n) + (d) - 1) / (d))
#define roundup(x, y) ((((x) + ((y) - 1)) / (y)) * (y))

/* Порядок байт: x86 — little-endian. */
static inline u32 le32_to_cpu(u32 v) { return v; }
static inline u16 le16_to_cpu(u16 v) { return v; }
static inline u32 cpu_to_le32(u32 v) { return v; }
static inline u16 cpu_to_le16(u16 v) { return v; }

static inline u32 __swab32(u32 v) {
    return ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
           ((v & 0x00FF0000u) >> 8)  | ((v & 0xFF000000u) >> 24);
}
static inline u16 __swab16(u16 v) {
    return (u16)((v << 8) | (v >> 8));
}
#define be32_to_cpu(v) __swab32(v)
#define cpu_to_be32(v) __swab32(v)
#define be16_to_cpu(v) __swab16(v)
#define cpu_to_be16(v) __swab16(v)
#define htons(v) __swab16(v)
#define ntohs(v) __swab16(v)
#define htonl(v) __swab32(v)
#define ntohl(v) __swab32(v)

/* Заглушки служебных макросов ядра Linux. */
#define __init
#define __exit
#define __devinit
#define __devexit
#define __iomem
#define __user
#define __force
#define __must_check
#define __maybe_unused __attribute__((unused))
#define __packed __attribute__((packed))

#define BUG_ON(cond)  do { (void)sizeof(cond); } while (0)
#define WARN_ON(cond) ((void)sizeof(cond), 0)
#define BUG()         do { printk("BUG\n"); } while (0)

#define might_sleep() do {} while (0)

/* Барьеры памяти (одноядерный x86 — достаточно барьера компилятора). */
#define barrier() __asm__ volatile("" ::: "memory")
#define mb()      __asm__ volatile("" ::: "memory")
#define rmb()     __asm__ volatile("" ::: "memory")
#define wmb()     __asm__ volatile("" ::: "memory")
#define smp_mb()  barrier()
#define smp_rmb() barrier()
#define smp_wmb() barrier()

#define MODULE_ALIAS(x)
#define MODULE_FIRMWARE(x)

#endif /* _LINUXKPI_LINUX_KERNEL_H */
