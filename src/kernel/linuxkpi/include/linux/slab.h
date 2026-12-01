/**
 * @file linux/slab.h
 * @brief Аллокаторы LinuxKPI поверх кучи ядра.
 *
 * kmalloc/kfree/krealloc экспортируются ядром (см. exports.c). kzalloc
 * реализован в linuxkpi.c (ядро), т.к. требует обнуления памяти.
 */

#ifndef _LINUXKPI_LINUX_SLAB_H
#define _LINUXKPI_LINUX_SLAB_H

#include <linux/types.h>

/* Флаги выделения (в нашем ядре различаются слабо). */
#define GFP_KERNEL  0u
#define GFP_ATOMIC  1u
#define GFP_DMA     2u

void *kmalloc(size_t size);
void *kzalloc(size_t size, u32 flags);
void *krealloc(void *ptr, size_t size);
void  kfree(void *ptr);

/* kmalloc_array как в Linux. */
static inline void *kmalloc_array(size_t n, size_t size, u32 flags) {
    (void)flags;
    return kmalloc(n * size);
}

#endif /* _LINUXKPI_LINUX_SLAB_H */
