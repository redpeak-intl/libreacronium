/**
 * @file keyboard.h
 * @brief Заголовочный файл драйвера клавиатуры PS/2
 * 
 * Содержит определения констант и объявления функций
 * для работы с клавиатурой через контроллер PS/2.
 */

#include "../video/video.h"

#ifndef KERNEL_KEYBOARD_H
#define KERNEL_KEYBOARD_H

/* Флаг отпущенной клавиши (старший бит скан-кода) */
#define KEY_RELEASED 0x80

/* Скан-коды клавиш-модификаторов */
#define KEY_SHIFT_LEFT    0x2A    /* Левый Shift */
#define KEY_SHIFT_RIGHT   0x36    /* Правый Shift */
#define KEY_CAPSLOCK      0x3A    /* Caps Lock */
#define KEY_SPACE         0x39    /* Пробел */
#define KEY_TAB           0x0F    /* Tab */

/* Префикс расширенных (E0) скан-кодов: стрелки, Right Alt и др. */
#define KEY_EXTENDED      0xE0

/* Псевдо-коды клавиш в буфере, у которых нет ASCII-представления.
   Значения лежат в области управляющих символов (< 0x20) и не могут
   быть получены обычным набором текста. */
#define KEY_UP            0x01    /* Стрелка вверх (история команд) */
#define KEY_DOWN          0x02    /* Стрелка вниз  (история команд) */

/* Команды клавиатуры */
#define KEYBOARD_CMD_SET_LEDS 0xED

/* Маски светодиодов */
#define LED_CAPS_LOCK   0x04
#define LED_NUM_LOCK    0x02
#define LED_SCROLL_LOCK 0x01

/**
 * Инициализация клавиатуры
 * Настраивает контроллер прерываний для обработки клавиатуры
 */
void keyboard_init(void);

/**
 * Основной обработчик прерывания клавиатуры
 * Вызывается при каждом нажатии/отпускании клавиши
 */
void keyboard_handler_main(void);

/**
 * Чтение символа из буфера клавиатуры
 * @return ASCII-код нажатой клавиши или 0, если буфер пуст
 */
char keyboard_read(void);

/**
 * Чтение строки с клавиатуры до нажатия Enter
 * @param max_length Максимальная длина строки (включая нулевой символ)
 * @note Поддерживает историю команд (стрелки) и автодополнение по Tab.
 */
char* read_line(unsigned int max_length);

/**
 * @brief Текущая раскладка клавиатуры.
 * @return 0 — латиница, 1 — кириллица (ЙЦУКЕН). Переключается правым Alt.
 */
int keyboard_get_layout(void);

void keyboard_process_scancode(unsigned char keycode);

/* Перенаправить ввод дисплей-серверу и читать его. */
void keyboard_grab(int on);
unsigned char keyboard_grab_read(void);

#endif /* KERNEL_KEYBOARD_H */