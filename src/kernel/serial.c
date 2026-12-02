/**
 * @file serial.c
 * @brief Драйвер последовательного порта COM1 (только вывод). См. serial.h.
 */

#include "serial.h"
#include "idt/idt.h"

#define COM1 0x3F8

void serial_init(void) {
    write_port(COM1 + 1, 0x00); /* Отключить прерывания                    */
    write_port(COM1 + 3, 0x80); /* Включить DLAB для установки делителя    */
    write_port(COM1 + 0, 0x03); /* Делитель (младший байт): 38400 бод      */
    write_port(COM1 + 1, 0x00); /* Делитель (старший байт)                 */
    write_port(COM1 + 3, 0x03); /* 8 бит, без чётности, 1 стоп-бит         */
    write_port(COM1 + 2, 0xC7); /* FIFO: включить, очистить, порог 14 байт */
    write_port(COM1 + 4, 0x0B); /* DTR/RTS активны                         */
}

static int serial_tx_ready(void) {
    return read_port(COM1 + 5) & 0x20;
}

void serial_write_char(char c) {
    if (c == '\n') {
        serial_write_char('\r');
    }
    while (!serial_tx_ready()) {
        /* ждём освобождения регистра передачи */
    }
    write_port(COM1 + 0, (uint8_t)c);
}

void serial_write(const char *str) {
    if (!str) {
        return;
    }
    while (*str) {
        serial_write_char(*str++);
    }
}
