/** @file kolibri.h @brief Запуск программ KolibriOS (MENUET01) в режиме совместимости. */
#ifndef KOLIBRI_H
#define KOLIBRI_H
#include <stdint.h>
#include "acronium.h"

/* Регистры в порядке, в котором их кладёт int 0x40. */
struct kos_regs { uint64_t r15, r14, r13, r12, r11, r10, r9, r8, rbp, rdi, rsi, rdx, rcx, rbx, rax; };

/* Что слою нужно от подсистемы процессов (proc.c). */
uint8_t *proc_map(int slot, uint64_t *pml4, uint64_t va);
void    *proc_page(int slot);
int      proc_to_server(int slot, struct ac_msg *m);   /* -1 — сервера нет или очередь полна */
int      proc_recv(int slot, struct ac_msg *m);
void     proc_exit(void);
void     proc_page_free(void *page);

/* Загрузить образ в пустую pml4; 0 — успех. */
int  kolibri_load(int slot, uint64_t *pml4, const uint8_t *data, uint32_t size,
                  const char *path, const char *arg, uint32_t *entry, uint32_t *stack);
void kolibri_syscall(int slot, struct kos_regs *r);
/* Скопировать кадр окна (ZP_MAX_W в строке) для дисплей-сервера. */
int  kolibri_surface(int slot, uint32_t *out);
void kolibri_exit(int slot);
/* Выбрать свободный гигабайт адресов под программы; 0 — нет. */
uint64_t kolibri_window(uint32_t framebuffer);

#endif
