/**
 * @file linux/io.h
 * @brief Доступ к MMIO/IO-регистрам для LinuxKPI.
 *
 * В нашем ядре отображение памяти идентичное (виртуальный адрес == физический)
 * и пейджинга нет, поэтому ioremap() — это просто приведение типа. Доступ к
 * регистрам выполняется через volatile-указатели; компилятор не «съест»
 * обращения благодаря volatile-квалификатору.
 */

#ifndef _LINUXKPI_LINUX_IO_H
#define _LINUXKPI_LINUX_IO_H

#include <linux/types.h>

/* Флаги ресурсов (как в Linux <linux/ioport.h>). */
#define IORESOURCE_IO   0x00000100UL
#define IORESOURCE_MEM  0x00000200UL

/* Отображение физического адреса MMIO. Реализовано в linuxkpi.c. */
void *ioremap(unsigned long phys, unsigned long size);
void  iounmap(void *addr);

/* ------------------------------------------------------------------ */
/* Доступ к регистрам (MMIO)                                          */
/* ------------------------------------------------------------------ */

static inline u8 readb(const volatile void *addr)  { return *(const volatile u8 *)addr; }
static inline u16 readw(const volatile void *addr) { return *(const volatile u16 *)addr; }
static inline u32 readl(const volatile void *addr) { return *(const volatile u32 *)addr; }
static inline u64 readq(const volatile void *addr) { return *(const volatile u64 *)addr; }

static inline void writeb(u8 v, volatile void *addr)  { *(volatile u8 *)addr = v; }
static inline void writew(u16 v, volatile void *addr) { *(volatile u16 *)addr = v; }
static inline void writel(u32 v, volatile void *addr) { *(volatile u32 *)addr = v; }
static inline void writeq(u64 v, volatile void *addr) { *(volatile u64 *)addr = v; }

/* Длинные алиасы имён, используемые драйверами (ioread32 и т.п.). */
static inline u8  ioread8(const volatile void *a)  { return readb(a); }
static inline u16 ioread16(const volatile void *a) { return readw(a); }
static inline u32 ioread32(const volatile void *a) { return readl(a); }

static inline void iowrite8(u8 v, volatile void *a)  { writeb(v, a); }
static inline void iowrite16(u16 v, volatile void *a) { writew(v, a); }
static inline void iowrite32(u32 v, volatile void *a) { writel(v, a); }

static inline void ioread8_rep(const volatile void *a, void *dst, unsigned long n) {
    u8 *d = (u8 *)dst;
    for (unsigned long i = 0; i < n; i++) d[i] = ioread8(a);
}
static inline void iowrite8_rep(volatile void *a, const void *src, unsigned long n) {
    const u8 *s = (const u8 *)src;
    for (unsigned long i = 0; i < n; i++) iowrite8(s[i], a);
}

#endif /* _LINUXKPI_LINUX_IO_H */
