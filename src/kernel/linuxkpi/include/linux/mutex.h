/**
 * @file linux/mutex.h
 * @brief Мьютексы LinuxKPI (заглушки, один процессор).
 */

#ifndef _LINUXKPI_LINUX_MUTEX_H
#define _LINUXKPI_LINUX_MUTEX_H

struct mutex {
    int dummy;
};

#define DEFINE_MUTEX(x) struct mutex x = { 0 }

static inline void mutex_init(struct mutex *m)   { (void)m; }
static inline void mutex_lock(struct mutex *m)   { (void)m; }
static inline int  mutex_trylock(struct mutex *m){ (void)m; return 1; }
static inline void mutex_unlock(struct mutex *m) { (void)m; }

#endif /* _LINUXKPI_LINUX_MUTEX_H */
