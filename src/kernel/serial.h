/**
 * @file serial.h
 * @brief Последовательный порт COM1 — текстовый вывод журнала наружу.
 *
 * У ядра нет serial-консоли как устройства ввода, но вывод в COM1 очень
 * полезен: QEMU можно запустить с `-serial file:serial.log`, и тогда весь
 * журнал ядра сохраняется в файл (удобно для отладки и автотестов).
 */

#ifndef KERNEL_SERIAL_H
#define KERNEL_SERIAL_H

#include <stdint.h>

/* Инициализация COM1 (38400 8N1). Вызывается в самом начале kmain. */
void serial_init(void);

/* Вывести один символ ('\n' автоматически дополняется '\r'). */
void serial_write_char(char c);

/* Вывести ASCIIZ-строку в COM1. */
void serial_write(const char *str);

#endif /* KERNEL_SERIAL_H */
