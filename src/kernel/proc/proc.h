/** @file proc.h @brief Пользовательские процессы (ring 3), только x86_64. */
#ifndef PROC_H
#define PROC_H
#include <stdint.h>

/* Запомнить модули Multiboot; возвращает первый свободный адрес после них. */
uint32_t proc_scan_modules(uint32_t magic, uint32_t mbi_addr, uint32_t end);
/* Данные модуля Multiboot по имени (например, "disk"); NULL если нет. */
const void *proc_module(const char *name, uint32_t *size);
void proc_init(void);
int  proc_run(const char *name);              /* 0 — запущен */
void proc_wait_last(void);                    /* дождаться программы tty */
void proc_fault(const char *what);            /* убить текущий процесс */
void proc_switch(uint64_t cr3, uint64_t rsp0);/* вызывается планировщиком */

#endif
