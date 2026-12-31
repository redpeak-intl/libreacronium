/**
 * @file video.c
 * @brief Реализация функций для работы с видеопамятью в текстовом режиме VGA
 * 
 * Этот модуль предоставляет базовые функции для вывода текста на экран
 * в текстовом режиме 80x25 символов. Работает напрямую с видеопамятью
 * по адресу 0xB8000.
 */

#include "video.h"
#include "cyr_font.h"
#include "../idt/idt.h"
#include "../memory/memory.h"
#include "../klog.h"
#include "../serial.h"
#include <stdint.h>

/**
 * @brief Адрес видеопамяти в текстовом режиме VGA
 * 
 * Каждый символ на экране представлен двумя байтами:
 * - Младший байт: ASCII-код символа
 * - Старший байт: атрибуты символа (цвета переднего плана и фона)
 */
char* VIDEO_MEMORY = (char*)0xB8000;

/**
 * @brief Размер видеопамяти в текстовом режиме 80x25
 * 
 * Рассчитывается как: 80 символов * 25 строк * 2 байта на символ
 */

/**
 * @brief Текущая позиция курсора в видеопамяти
 * 
 * Хранит смещение в байтах от начала видеопамяти (0xB8000), 
 * указывающее на место, куда будет выведен следующий символ.
 * Обновляется после каждого вывода символа.
 */
unsigned int cursor_pos = 0;
/**
 * @brief Безопасное обновление позиции курсора с проверкой границ
 * @param new_pos Новая позиция курсора
 */
static void safe_update_cursor_pos(int new_pos) {
    if (new_pos < 0) new_pos = 0;
    if (new_pos >= SCREEN_SIZE) new_pos = SCREEN_SIZE - 2;
    cursor_pos = new_pos;
    update_cursor(cursor_pos / 2);
}

/**
 * @brief Прокрутка экрана на одну строку вверх.
 *
 * Сдвигает содержимое видеопамяти на одну текстовую строку вверх,
 * последнюю строку заполняет пробелами и корректирует позицию курсора.
 */
static void scroll_screen(void) {
    const unsigned int row_size = 80 * 2; /* 80 символов * 2 байта */

    /* Сдвигаем все строки, кроме первой, на одну строку вверх */
    memory_copy(
        VIDEO_MEMORY,
        VIDEO_MEMORY + row_size,
        SCREEN_SIZE - row_size
    );

    /* Очищаем последнюю строку */
    for (unsigned int i = SCREEN_SIZE - row_size; i < SCREEN_SIZE; i += 2) {
        VIDEO_MEMORY[i] = ' ';
        VIDEO_MEMORY[i + 1] = 0x07;
    }

    /* Устанавливаем курсор в начало последней строки */
    cursor_pos = SCREEN_SIZE - row_size;
    safe_update_cursor_pos(cursor_pos);
}

/**
 * @brief Включает аппаратный текстовый курсор
 * 
 * Устанавливает форму курсора с помощью регистров VGA-контроллера:
 * задаются начальная и конечная строки курсора в символе.
 * 
 * @param cursor_start Начальная строка курсора (0–15)
 * @param cursor_end Конечная строка курсора (0–15)
 * 
 * @note Эта функция напрямую обращается к VGA-портам 0x3D4/0x3D5.
 */
void enable_cursor(uint8_t cursor_start, uint8_t cursor_end) {
    write_port(0x3D4, 0x0A);
    write_port(0x3D5, (read_port(0x3D5) & 0xC0) | cursor_start);

    write_port(0x3D4, 0x0B);
    write_port(0x3D5, (read_port(0x3D5) & 0xE0) | cursor_end);
}

/**
 * @brief Отключает отображение аппаратного курсора
 * 
 * Устанавливает бит отключения курсора в регистре VGA-контроллера.
 * После вызова курсор не будет отображаться на экране.
 * 
 * @note Действует только в текстовом режиме VGA.
 */
void disable_cursor() {
    write_port(0x3D4, 0x0A);
    write_port(0x3D5, 0x20);
}

/**
 * @brief Обновляет позицию аппаратного курсора
 * 
 * Перемещает курсор в заданную позицию на экране, рассчитанную как 
 * offset (номер символа от начала экрана).
 * 
 * @param pos Смещение символа в видеопамяти (0–1999 для экрана 80x25)
 * 
 * @note Значение указывается в символах, а не в байтах.
 */
void update_cursor(int pos) {
    write_port(0x3D4, 0x0F);
    write_port(0x3D5, (uint8_t)(pos & 0xFF));
    write_port(0x3D4, 0x0E);
    write_port(0x3D5, (uint8_t)((pos >> 8) & 0xFF));
}


/**
 * @brief Очищает экран, заполняя его пробелами
 * 
 * Функция проходит по всей видеопамяти и устанавливает:
 * - В четные ячейки: ASCII-код пробела (0x20)
 * - В нечетные ячейки: атрибут символа (0x07 - светло-серый на черном фоне)
 * 
 * @note Атрибут 0x07 означает:
 *       - Биты 0-2: цвет текста (7 - светло-серый)
 *       - Бит 3: интенсивность (0 - обычная)
 *       - Биты 4-6: цвет фона (0 - черный)
 *       - Бит 7: мигание (0 - выключено)
 */
void clear_screen(void) 
{
    for (unsigned i = 0; i < SCREEN_SIZE; i += 2) {
        VIDEO_MEMORY[i] = ' ';
        VIDEO_MEMORY[i+1] = 0x07;
    }
    disable_cursor();
    cursor_pos = 0; // Сбрасываем позицию курсора
}

/**
 * @brief Перевести один символ UTF-8 в байт знакогенератора VGA (CP866).
 *
 * Исходники ядра хранятся в UTF-8, а знакогенератор загружен в CP866
 * (см. vga_load_cyrillic_font): кириллица занимает байты 0x80..0xFF.
 * Здесь кириллица U+0400..U+04FF переводится в соответствующие байты
 * CP866, чтобы русские строки-литералы выводились корректно.
 *
 * Обрабатываются только двухбайтовые последовательности (ведущий байт
 * 0xC2..0xDF). Коды драйвера клавиатуры (CP866: 0x80..0xAF, 0xE0..0xEF,
 * 0xF0..0xF1) в этот диапазон не попадают, поэтому уже готовые символы
 * (ввод с клавиатуры, ASCII) проходят без искажений.
 *
 * @param p Указатель на текущую позицию в строке; сдвигается на длину
 *          разобранной последовательности.
 * @return Байт для записи в видеопамять.
 */
static unsigned char utf8_to_cp866(const char **p) {
    const unsigned char *s = (const unsigned char *)*p;
    unsigned char c = s[0];

    if (c >= 0xC2 && c <= 0xDF && (s[1] & 0xC0) == 0x80) {
        unsigned int cp = ((unsigned int)(c & 0x1F) << 6) | (s[1] & 0x3F);
        (*p) += 2;

        if (cp == 0x0401) return 0xF0; /* Ё */
        if (cp == 0x0451) return 0xF1; /* ё */
        if (cp >= 0x0410 && cp <= 0x043F) return (unsigned char)(0x80 + (cp - 0x0410));
        if (cp >= 0x0440 && cp <= 0x044F) return (unsigned char)(0xE0 + (cp - 0x0440));
        return '?'; /* прочие двухбайтовые символы не поддерживаются */
    }

    (*p)++;
    return c;
}

/**
 * @brief Выводит строку на экран в текущей позиции
 * 
 * Функция выводит строку ASCIIZ (завершающуюся нулем) в видеопамять,
 * используя стандартный атрибут 0x07 (светло-серый на черном фоне).
 * 
 * @param str Указатель на строку для вывода (должна завершаться нулем)
 * 
 * @note Обрабатывает символ переноса строки ('\n')
 * @note При достижении конца экрана выполняется сброс позиции в начало
 */
void print_string(const char* str) {
    klog_feed(str);
    serial_write(str);

    const char *p = str;
    while (*p) {
        unsigned char c = utf8_to_cp866(&p);

        if (c == '\n') {
            cursor_pos = ((cursor_pos / 160) + 1) * 160;
            if (cursor_pos >= SCREEN_SIZE) {
                scroll_screen();
            }
            continue;
        }
        else if (c == '\b') {
            if (cursor_pos >= 2) {
                cursor_pos -= 2;
                VIDEO_MEMORY[cursor_pos] = ' ';
                VIDEO_MEMORY[cursor_pos + 1] = 0x07;
            }
            continue;
        }

        VIDEO_MEMORY[cursor_pos] = (char)c;
        VIDEO_MEMORY[cursor_pos + 1] = 0x07;
        cursor_pos += 2;
        
        if (cursor_pos >= SCREEN_SIZE) {
            scroll_screen();
        }

        safe_update_cursor_pos(cursor_pos);
    }
}

/**
 * @brief Выводит цветную строку на экран
 * 
 * Функция выводит строку ASCIIZ с указанными цветами текста и фона.
 * 
 * @param str Указатель на строку для вывода
 * @param fg_color Цвет текста (используйте COLOR_* константы)
 * @param bg_color Цвет фона (используйте COLOR_* константы)
 * 
 * @note Цвета комбинируются в атрибут символа по формуле: (bg_color << 4) | fg_color
 * @note Поддерживает перенос строки ('\n') и автоматический сброс позиции при переполнении
 */
void print_string_color(const char* str, unsigned char fg_color, unsigned char bg_color)
{
    unsigned char attribute = (bg_color << 4) | (fg_color & 0x0F);

    klog_feed(str);
    /* Зеркалим цветной вывод на COM1, как это делает print_string:
       иначе числа (print_dec/print_hex) и цветные статусы не попадают
       в serial-лог и тесты в QEMU остаются слепыми. */
    serial_write(str);

    const char *p = str;
    while (*p) {
        unsigned char c = utf8_to_cp866(&p);

        if (c == '\n') {
            cursor_pos = ((cursor_pos / 160) + 1) * 160;
            if (cursor_pos >= SCREEN_SIZE) {
                scroll_screen();
            }
            continue;
        }
        
        VIDEO_MEMORY[cursor_pos] = (char)c;
        VIDEO_MEMORY[cursor_pos + 1] = attribute;
        cursor_pos += 2;
        
        if (cursor_pos >= SCREEN_SIZE) {
            scroll_screen();
        }
    }
    safe_update_cursor_pos(cursor_pos);
}

// Статические переменные для хранения текущего цвета
static unsigned char current_fg_color = COLOR_WHITE;
static unsigned char current_bg_color = COLOR_BLACK;

/**
 * @brief Устанавливает текущий цвет для выводимого текста.
 * @param fg_color Цвет текста
 * @param bg_color Цвет фона
 */
void set_color(unsigned char fg_color, unsigned char bg_color) {
    current_fg_color = fg_color;
    current_bg_color = bg_color;
}

/**
 * @brief Выводит на экран десятичное число.
 * @param n Число для вывода
 */
void print_dec(int n) {
    if (n == 0) {
        char str[2] = {'0', '\0'};
        print_string_color(str, current_fg_color, current_bg_color);
        return;
    }

    char buffer[50];
    int i = 0;
    unsigned int num;
    int is_negative = 0;

    if (n < 0) {
        is_negative = 1;
        /* Приводим через unsigned, чтобы корректно обработать INT_MIN */
        num = (unsigned int)(-(unsigned int)n);
    } else {
        num = (unsigned int)n;
    }

    while (num != 0) {
        buffer[i++] = (num % 10) + '0';
        num = num / 10;
    }

    if (is_negative) {
        buffer[i++] = '-';
    }
    
    // Переворачиваем строку
    for (int j = 0; j < i / 2; j++) {
        char temp = buffer[j];
        buffer[j] = buffer[i - j - 1];
        buffer[i - j - 1] = temp;
    }
    buffer[i] = '\0';

    print_string_color(buffer, current_fg_color, current_bg_color);
}

/**
 * @brief Выводит на экран шестнадцатеричное число.
 * @param n Число для вывода
 */
void print_hex(uint32_t n) {
    if (n == 0) {
        char str[4] = {'0', 'x', '0', '\0'};
        print_string_color(str, current_fg_color, current_bg_color);
        return;
    }

    char buffer[12]; // "0x" + 8 hex digits + '\0'
    int i = 0;
    
    // Добавляем префикс "0x"
    buffer[i++] = '0';
    buffer[i++] = 'x';
    
    // Находим позицию первой ненулевой цифры
    int first_digit = 0;
    for (int shift = 28; shift >= 0; shift -= 4) {
        uint8_t digit = (n >> shift) & 0xF;
        if (digit != 0 || first_digit) {
            first_digit = 1;
            buffer[i++] = (digit < 10) ? (digit + '0') : (digit - 10 + 'a');
        }
    }
    
    // Если все цифры были нулевыми, выводим хотя бы одну
    if (i == 2) {
        buffer[i++] = '0';
    }
    
    buffer[i] = '\0';
    print_string_color(buffer, current_fg_color, current_bg_color);
}

/**
 * @brief Загрузить кириллические глифы (CP866) в знакогенератор VGA.
 *
 * Работает через переотображение плоскости 2 знакогенератора в окно
 * 0xA0000 (регистры Sequencer/Graphics Controller). В VGA-тексте каждому
 * символу отведено 32 байта (8 пикселей x 32 строки, из которых видно 16).
 * Поэтому глиф символа c лежит по смещению c*32.
 *
 * Нижняя половина (0x00..0x7F) не изменяется — латиница остаётся как есть.
 * Пустые (нулевые) глифы пропускаются: их исходное изображение сохраняется.
 */
void vga_load_cyrillic_font(void) {
    unsigned char seq2, seq4, gc4, gc5, gc6;

    /* Сохранить затрагиваемые регистры. */
    write_port(0x3C4, 0x02); seq2 = read_port(0x3C5);
    write_port(0x3C4, 0x04); seq4 = read_port(0x3C5);
    write_port(0x3CE, 0x04); gc4  = read_port(0x3CF);
    write_port(0x3CE, 0x05); gc5  = read_port(0x3CF);
    write_port(0x3CE, 0x06); gc6  = read_port(0x3CF);

    /* Отобразить плоскость 2 в окно 0xA0000 и разрешить запись только в неё. */
    write_port(0x3C4, 0x00); write_port(0x3C5, 0x01); /* сброс синхронизации         */
    write_port(0x3C4, 0x02); write_port(0x3C5, 0x04); /* маска записи: плоскость 2   */
    write_port(0x3C4, 0x04); write_port(0x3C5, 0x06); /* последовательный доступ     */
    write_port(0x3C4, 0x00); write_port(0x3C5, 0x03); /* выйти из сброса             */
    write_port(0x3CE, 0x04); write_port(0x3CF, 0x02); /* читать плоскость 2          */
    write_port(0x3CE, 0x05); write_port(0x3CF, 0x00); /* режим: сдвиг 0              */
    write_port(0x3CE, 0x06); write_port(0x3CF, 0x04); /* окно A0000 на 64K           */

    volatile unsigned char *font = (volatile unsigned char *)0xA0000;
    for (int i = 0; i < 128; i++) {
        const uint8_t *g = vga_cyr_font[i];

        int nonzero = 0;
        for (int k = 0; k < 16; k++) {
            if (g[k]) { nonzero = 1; break; }
        }
        if (!nonzero) {
            continue; /* нет глифа — не трогаем исходный символ */
        }

        unsigned int base = (unsigned int)(128 + i) * 32;
        for (int r = 0; r < 16; r++) {
            font[base + r] = g[r];
        }
        for (int r = 16; r < 32; r++) {
            font[base + r] = 0; /* невидимые строки 16..31 — погасить */
        }
    }

    /* Восстановить регистры. */
    write_port(0x3C4, 0x00); write_port(0x3C5, 0x01);
    write_port(0x3C4, 0x02); write_port(0x3C5, seq2);
    write_port(0x3C4, 0x04); write_port(0x3C5, seq4);
    write_port(0x3C4, 0x00); write_port(0x3C5, 0x03);
    write_port(0x3CE, 0x04); write_port(0x3CF, gc4);
    write_port(0x3CE, 0x05); write_port(0x3CF, gc5);
    write_port(0x3CE, 0x06); write_port(0x3CF, gc6);
}