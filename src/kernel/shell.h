/**
 * @file shell.h
 * @brief Простейший командный интерпретатор ядра libreacronium.
 */

#ifndef KERNEL_SHELL_H
#define KERNEL_SHELL_H

/**
 * @brief Выполнить одну команду, введённую пользователем.
 *
 * @param cmd ASCIIZ-строка с командой (может быть NULL или пустой).
 */
void shell_execute(const char *cmd);

/**
 * @brief Автодополнение имени команды по префиксу (для клавиши Tab).
 *
 * @param prefix набранный префикс (ASCIIZ)
 * @param out    буфер для результата (ASCIIZ)
 * @param outmax размер буфера out
 * @return 1 — единственное совпадение (out = полное имя),
 *         2 — несколько (out = общий префикс), 0 — совпадений нет.
 */
int shell_complete(const char *prefix, char *out, int outmax);

#endif /* KERNEL_SHELL_H */


