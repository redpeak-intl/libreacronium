/**
 * @file linux/module.h
 * @brief Linux-совместимые макросы модуля поверх подсистемы модулей ядра.
 *
 * module_init()/module_exit() используют тот же механизм секций
 * (.module.init/.module.exit), что и встроенные модули ядра, поэтому
 * существующий ELF-загрузчик находит точки входа без изменений.
 */

#ifndef _LINUXKPI_LINUX_MODULE_H
#define _LINUXKPI_LINUX_MODULE_H

#include <linux/kernel.h>

/* В нашем ядре THIS_MODULE не требуется драйверами — оставляем NULL. */
struct module {
    const char *name;
};
#define THIS_MODULE ((struct module *)0)

#define module_init(fn)                                                     \
    static int (*const __kpi_module_init)(void)                             \
        __attribute__((section(".module.init"), used, aligned(4))) = (fn)

#define module_exit(fn)                                                     \
    static void (*const __kpi_module_exit)(void)                            \
        __attribute__((section(".module.exit"), used, aligned(4))) = (fn)

/* Метаданные модуля — в нашем ядре не используются, принимаем как no-op. */
#define MODULE_LICENSE(x)       static const char __kpi_license[] __attribute__((unused)) = x
#define MODULE_AUTHOR(x)        static const char __kpi_author[]  __attribute__((unused)) = x
#define MODULE_DESCRIPTION(x)   static const char __kpi_desc[]    __attribute__((unused)) = x
#define MODULE_VERSION(x)       static const char __kpi_ver[]     __attribute__((unused)) = x
#define MODULE_PARM_DESC(a, b)

typedef int (*module_param_cb_t)(const char *, void *);

#endif /* _LINUXKPI_LINUX_MODULE_H */
