/** @file linux.h @brief Системные вызовы в формате Linux x86_64 для программ на musl. */
#ifndef COMPAT_LINUX_H
#define COMPAT_LINUX_H
#include <stdint.h>

/* Порядок push в linux_entry; rip/rflags/rsp дальше лежат в кадре iretq. */
struct lx_regs { uint64_t r15, r14, r13, r12, r11, r10, r9, r8, rbp, rdi, rsi, rdx, rcx, rbx, rax; };

void linux_init(void);                        /* MSR для syscall, включить SSE */
int  linux_is_image(const uint8_t *data, uint32_t size);
/* Загрузить static-PIE ELF и построить стек; 0 — успех. */
int  linux_load(int slot, uint64_t *pml4, const uint8_t *data, uint32_t size,
                const char *name, const char *arg, uint64_t *entry, uint64_t *rsp);
void linux_exit(int slot);                    /* закрыть файлы и отображения */
void linux_switch(uint64_t cr3, uint64_t rsp0);

#endif
