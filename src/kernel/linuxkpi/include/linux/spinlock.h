/**
 * @file linux/spinlock.h
 * @brief Спинлоки LinuxKPI.
 *
 * В нашем ядре один процессор, поэтому спинлоки сами по себе ничего не
 * синхронизируют. Однако _irqsave/_irqrestore-варианты корректно сохраняют
 * и восстанавливают флаг прерываний (cli/sti), что позволяет безопасно
 * выполнять критическую секцию относительно обработчиков IRQ.
 */

#ifndef _LINUXKPI_LINUX_SPINLOCK_H
#define _LINUXKPI_LINUX_SPINLOCK_H

#include <linux/types.h>

typedef struct {
    volatile int lock;
} spinlock_t;

#define DEFINE_SPINLOCK(x)     spinlock_t x = { 0 }
#define SPIN_LOCK_UNLOCKED     { 0 }

static inline void spin_lock_init(spinlock_t *lock) { lock->lock = 0; }
static inline int  spin_trylock(spinlock_t *lock)   { (void)lock; return 1; }
static inline void spin_lock(spinlock_t *lock)      { (void)lock; }
static inline void spin_unlock(spinlock_t *lock)    { (void)lock; }
static inline void spin_lock_bh(spinlock_t *lock)   { (void)lock; }
static inline void spin_unlock_bh(spinlock_t *lock) { (void)lock; }

static inline unsigned long kpi_irq_save(void) {
    unsigned long flags;
#if defined(__x86_64__)
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) :: "memory");
#else
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
#endif
    return flags;
}

static inline void kpi_irq_restore(unsigned long flags) {
#if defined(__x86_64__)
    __asm__ volatile("pushq %0; popfq" :: "r"(flags) : "memory");
#else
    __asm__ volatile("pushl %0; popfl" :: "r"(flags) : "memory");
#endif
}

/* В Linux spin_lock_irqsave — макрос (модифицирует flags по ссылке). */
#define spin_lock_irqsave(lock, flags)   do { (void)(lock); (flags) = kpi_irq_save(); } while (0)
#define spin_unlock_irqrestore(lock, flags) do { (void)(lock); kpi_irq_restore(flags); } while (0)

typedef struct { volatile int lock; } rwlock_t;
#define DEFINE_RWLOCK(x) rwlock_t x = { 0 }
static inline void read_lock(rwlock_t *l)   { (void)l; }
static inline void read_unlock(rwlock_t *l) { (void)l; }
static inline void write_lock(rwlock_t *l)  { (void)l; }
static inline void write_unlock(rwlock_t *l){ (void)l; }

#endif /* _LINUXKPI_LINUX_SPINLOCK_H */
