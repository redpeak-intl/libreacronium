/**
 * @file linux/interrupt.h
 * @brief Примитивы прерываний LinuxKPI.
 *
 * В текущем ядре драйверы работают в режиме опроса, аппаратные прерывания
 * от NIC не подключаются. Здесь — минимальные заглушки, чтобы код драйвера
 * компилировался без изменений.
 */

#ifndef _LINUXKPI_LINUX_INTERRUPT_H
#define _LINUXKPI_LINUX_INTERRUPT_H

#include <linux/types.h>

#define IRQ_NONE    0
#define IRQ_HANDLED 1

typedef int irqreturn_t;
typedef irqreturn_t (*irq_handler_t)(int irq, void *dev_id);

#define IRQF_SHARED 0x80

static inline unsigned long local_irq_save(void) {
    unsigned long flags;
#if defined(__x86_64__)
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) :: "memory");
#else
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
#endif
    return flags;
}

static inline void local_irq_restore(unsigned long flags) {
#if defined(__x86_64__)
    __asm__ volatile("pushq %0; popfq" :: "r"(flags) : "memory");
#else
    __asm__ volatile("pushl %0; popfl" :: "r"(flags) : "memory");
#endif
}

static inline void local_irq_disable(void) { __asm__ volatile("cli" ::: "memory"); }
static inline void local_irq_enable(void)  { __asm__ volatile("sti" ::: "memory"); }

#define disable_irq(n)   do { } while (0)
#define enable_irq(n)    do { } while (0)

#endif /* _LINUXKPI_LINUX_INTERRUPT_H */
