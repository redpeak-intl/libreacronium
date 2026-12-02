/**
 * @file linux/types.h
 * @brief Базовые типы LinuxKPI для драйверов, портируемых из Linux.
 *
 * Заголовки linuxkpi используют один и тот же набор типов и структур как в
 * ядре (при реализации шима), так и в самих драйверах-модулях. Благодаря
 * этому layout структур совпадает и не требуется бинарная совместимость
 * с ядром Linux — драйвер перекомпилируется под наше ядро.
 */

#ifndef _LINUXKPI_LINUX_TYPES_H
#define _LINUXKPI_LINUX_TYPES_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

typedef uint8_t   u8;
typedef uint16_t  u16;
typedef uint32_t  u32;
typedef uint64_t  u64;

typedef int8_t    s8;
typedef int16_t   s16;
typedef int32_t   s32;
typedef int64_t   s64;

typedef uint8_t   __u8;
typedef uint16_t  __u16;
typedef uint32_t  __u32;
typedef uint64_t  __u64;

typedef unsigned int  uint;
typedef unsigned long ulong;

/* Адрес DMA (в нашем ядре отображение идентичное → совпадает с виртуальным). */
typedef unsigned long dma_addr_t;

/* Физический адрес (для регистров NIC). */
typedef unsigned long phys_addr_t;

struct list_head {
    struct list_head *next;
    struct list_head *prev;
};

#endif /* _LINUXKPI_LINUX_TYPES_H */
