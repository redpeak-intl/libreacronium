/**
 * @file keyboard.c
 * @brief Драйвер клавиатуры PS/2
 * 
 * Реализация драйвера клавиатуры с поддержкой:
 * - Основных символов
 * - Backspace
 * - Shift + символы
 * - Caps Lock
 */

#include "keyboard.h"
#include "../gfx/gfx.h"
#include "../video/video.h"
#include "../idt/idt.h"
#include "../memory/memory.h"
#include "../shell.h"

/* Порт данных клавиатуры */
#define KEYBOARD_DATA_PORT 0x60
/* Порт статуса клавиатуры */
#define KEYBOARD_STATUS_PORT 0x64

/* Кольцевой буфер для хранения нажатых клавиш */
static char keyboard_buffer[256];
static volatile unsigned int buffer_head = 0; /* Позиция записи */
static volatile unsigned int buffer_tail = 0; /* Позиция чтения */
/* Флаг нажатия Shift */
static int shift_pressed = 0;
/* Флаг состояния Caps Lock */
static int caps_lock = 0;
/* Ожидание второго байта расширенного (E0) скан-кода */
static int e0_prefix = 0;
/* Раскладка: 0 — латиница, 1 — кириллица (ЙЦУКЕН). Переключается правым Alt. */
static int ru_layout = 0;

/**
 * Кириллическая раскладка ЙЦУКЕН (коды CP866).
 * Индекс — позиция латинской буквы 'a'..'z' на физической клавише.
 */
static const unsigned char cyr_lower[26] = {
    /*a*/ 0xE4 /*ф*/, /*b*/ 0xA8 /*и*/, /*c*/ 0xE1 /*с*/, /*d*/ 0xA2 /*в*/,
    /*e*/ 0xE3 /*у*/, /*f*/ 0xA0 /*а*/, /*g*/ 0xAF /*п*/, /*h*/ 0xE0 /*р*/,
    /*i*/ 0xE8 /*ш*/, /*j*/ 0xAE /*о*/, /*k*/ 0xAB /*л*/, /*l*/ 0xA4 /*д*/,
    /*m*/ 0xEC /*ь*/, /*n*/ 0xE2 /*т*/, /*o*/ 0xE9 /*щ*/, /*p*/ 0xA7 /*з*/,
    /*q*/ 0xA9 /*й*/, /*r*/ 0xAA /*к*/, /*s*/ 0xEB /*ы*/, /*t*/ 0xA5 /*е*/,
    /*u*/ 0xA3 /*г*/, /*v*/ 0xAC /*м*/, /*w*/ 0xE6 /*ц*/, /*x*/ 0xE7 /*ч*/,
    /*y*/ 0xAD /*н*/, /*z*/ 0xEF /*я*/
};

static const unsigned char cyr_upper[26] = {
    /*a*/ 0x94 /*Ф*/, /*b*/ 0x88 /*И*/, /*c*/ 0x91 /*С*/, /*d*/ 0x82 /*В*/,
    /*e*/ 0x93 /*У*/, /*f*/ 0x80 /*А*/, /*g*/ 0x8F /*П*/, /*h*/ 0x90 /*Р*/,
    /*i*/ 0x98 /*Ш*/, /*j*/ 0x8E /*О*/, /*k*/ 0x8B /*Л*/, /*l*/ 0x84 /*Д*/,
    /*m*/ 0x9C /*Ь*/, /*n*/ 0x92 /*Т*/, /*o*/ 0x99 /*Щ*/, /*p*/ 0x87 /*З*/,
    /*q*/ 0x89 /*Й*/, /*r*/ 0x8A /*К*/, /*s*/ 0x9B /*Ы*/, /*t*/ 0x85 /*Е*/,
    /*u*/ 0x83 /*Г*/, /*v*/ 0x8C /*М*/, /*w*/ 0x96 /*Ц*/, /*x*/ 0x97 /*Ч*/,
    /*y*/ 0x8D /*Н*/, /*z*/ 0x9F /*Я*/
};

static char grab_buffer[64];
static volatile unsigned int grab_head, grab_tail;
static volatile int grab_on;

void keyboard_grab(int on) {
    if (!on || !grab_on) grab_tail = grab_head;
    grab_on = on;
}

unsigned char keyboard_grab_read(void) {
    if (grab_head == grab_tail) return 0;
    unsigned char c = (unsigned char)grab_buffer[grab_tail];
    grab_tail = (grab_tail + 1) % sizeof(grab_buffer);
    return c;
}

/**
 * @brief Добавить символ в кольцевой буфер клавиатуры.
 * @param c ASCII-символ
 * @note Если буфер полон, символ теряется.
 */
static void keyboard_push(char c) {
    if (grab_on && !gfx_is_tty()) {      /* клавиатурой владеет дисплей-сервер */
        unsigned int n = (grab_head + 1) % sizeof(grab_buffer);
        if (n != grab_tail) { grab_buffer[grab_head] = c; grab_head = n; }
        return;
    }
    unsigned int next = (buffer_head + 1) & (sizeof(keyboard_buffer) - 1);
    if (next != buffer_tail) {
        keyboard_buffer[buffer_head] = c;
        buffer_head = next;
    }
}

/**
 * Основная карта символов (без модификаторов)
 * Индекс - скан-код, значение - ASCII символ
 */
static const char keyboard_map[128] = {
    0,  27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    0, 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    0, '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0,
    '*', 0, ' ', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, '7', '8', '9', '-',
    '4', '5', '6', '+', '1', '2', '3', '0', '.', 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

/**
 * Карта символов с нажатым Shift
 * Индекс - скан-код, значение - ASCII символ
 */
static const char keyboard_map_shift[128] = {
    0,  27, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
    '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
    0, 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~',
    0, '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0,
    '*', 0, ' ', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, '7', '8', '9', '-',
    '4', '5', '6', '+', '1', '2', '3', '0', '.', 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

/**
 * Управление светодиодами клавиатуры
 * @param leds Битовая маска светодиодов (LED_CAPS_LOCK, LED_NUM_LOCK, LED_SCROLL_LOCK)
 */
static void keyboard_set_leds(uint8_t leds) {
    uint32_t timeout;

    // Ждем, пока клавиатура будет готова принять команду (с ограничением,
    // чтобы не зависнуть внутри обработчика прерывания)
    timeout = 100000;
    while ((read_port(KEYBOARD_STATUS_PORT) & 0x02) && --timeout);
    if (timeout == 0) return;
    write_port(KEYBOARD_DATA_PORT, KEYBOARD_CMD_SET_LEDS);
    
    // Ждем подтверждения
    timeout = 100000;
    while ((read_port(KEYBOARD_STATUS_PORT) & 0x02) && --timeout);
    if (timeout == 0) return;
    write_port(KEYBOARD_DATA_PORT, leds);
}

/**
 * Инициализация клавиатуры
 * Размаскировка прерывания клавиатуры в PIC
 */
void keyboard_init(void) {
    print_string("Keyboard Initialization... ");  // Добавлено: статусное сообщение
    
    unsigned char mask = read_port(0x21) & 0xFD;
    write_port(0x21, mask);

    // Инициализация светодиодов
    keyboard_set_leds(0);  // Все светодиоды выключены
    
    /* Упрощенная проверка - если маска изменилась */
    if ((read_port(0x21) & 0x02) == 0) {
        print_string_color("OK\n", COLOR_GREEN, COLOR_BLACK);  // Добавлено: успешный статус
    } else {
        print_string_color("FAILED\n", COLOR_RED, COLOR_BLACK);  // Добавлено: статус ошибки
    }
}

/**
 * Разбор одного скан-кода (набор 1). Общий для PS/2 и USB.
 */
void keyboard_process_scancode(unsigned char keycode) {
    /* Ctrl+Alt+F1 — графика, Ctrl+Alt+F2 — tty. */
    static int ctrl, alt;
    if (keycode != KEY_EXTENDED) {
        int down = !(keycode & KEY_RELEASED), code = keycode & 0x7F;
        if (code == 0x1D) ctrl = down;                  /* левый и правый */
        if (code == 0x38 && !e0_prefix) alt = down;     /* только левый */
        if (ctrl && alt && down && !e0_prefix && (code == 0x3B || code == 0x3C)) {
            gfx_set_tty(code == 0x3C);
            return;
        }
    }

    /* Ctrl+D в tty: конец ввода. */
    if (ctrl && (!grab_on || gfx_is_tty()) && keycode == 0x20) {
        keyboard_push(4);
        return;
    }

    /* Расширенные (E0-префиксные) клавиши: стрелки, Right Alt и др. */
    if (keycode == KEY_EXTENDED) {
        e0_prefix = 1;
        return;
    }
    if (e0_prefix) {
        e0_prefix = 0;
        if (!(keycode & KEY_RELEASED)) {
            switch (keycode) {
            case 0x48: keyboard_push(KEY_UP);   break; /* стрелка вверх */
            case 0x50: keyboard_push(KEY_DOWN); break; /* стрелка вниз  */
            case 0x4B: if (grab_on) keyboard_push(3); break; /* влево  */
            case 0x4D: if (grab_on) keyboard_push(4); break; /* вправо */
            case 0x38: ru_layout = !ru_layout;  break; /* Right Alt — смена раскладки */
            default: break;
            }
        }
        return;
    }

    // Обработка модификаторов
    if (keycode == KEY_SHIFT_LEFT || keycode == KEY_SHIFT_RIGHT || 
        keycode == (KEY_SHIFT_LEFT | KEY_RELEASED) || 
        keycode == (KEY_SHIFT_RIGHT | KEY_RELEASED)) {
        shift_pressed = !(keycode & KEY_RELEASED);
    }
    else if (keycode == KEY_CAPSLOCK && !(keycode & KEY_RELEASED)) {
        caps_lock = !caps_lock;
        // Обновляем светодиод
        keyboard_set_leds(caps_lock ? LED_CAPS_LOCK : 0);
    }
    // Обработка пробела
    else if (keycode == KEY_SPACE && !(keycode & KEY_RELEASED)) {
        keyboard_push(' ');
    }
    // Обработка обычных клавиш
    else if (!(keycode & KEY_RELEASED) && keycode < 128) {
        if (keycode == KEY_TAB) {
            /* Tab — отдельный код: обработка (автодополнение) в read_line. */
            keyboard_push('\t');
        } else {
            char base = keyboard_map[keycode];
            char c = 0;
            int upper = shift_pressed ^ caps_lock;

            if (base >= 'a' && base <= 'z') {
                if (ru_layout) {
                    c = (char)(upper ? cyr_upper[base - 'a']
                                     : cyr_lower[base - 'a']);
                } else {
                    c = upper ? (char)(base - 32) : base;
                }
            } else if (ru_layout) {
                /* Русские символы на клавишах пунктуации (CP866). */
                int handled = 1;
                switch (base) {
                case '[':  c = shift_pressed ? (char)0x95 /* Х */ : (char)0xE5 /* х */; break;
                case ']':  c = shift_pressed ? (char)0x9A /* Ъ */ : (char)0xEA /* ъ */; break;
                case ';':  c = shift_pressed ? (char)0x86 /* Ж */ : (char)0xA6 /* ж */; break;
                case '\'': c = shift_pressed ? (char)0x9D /* Э */ : (char)0xED /* э */; break;
                case '`':  c = shift_pressed ? (char)0xF0 /* Ё */ : (char)0xF1 /* ё */; break;
                case ',':  c = shift_pressed ? (char)0x81 /* Б */ : (char)0xA1 /* б */; break;
                case '.':  c = shift_pressed ? (char)0x9E /* Ю */ : (char)0xEE /* ю */; break;
                default:   handled = 0; break;
                }
                if (!handled) {
                    /* Для остальных клавиш Caps Lock не действует */
                    c = shift_pressed ? keyboard_map_shift[keycode] : base;
                }
            } else {
                /* Для остальных клавиш Caps Lock не действует */
                c = shift_pressed ? keyboard_map_shift[keycode] : base;
            }

            if (c != 0) {
                keyboard_push(c);
            }
        }
    }
}

/** Обработчик прерывания клавиатуры PS/2 */
void keyboard_handler_main(void) {
    if (read_port(KEYBOARD_STATUS_PORT) & 0x01) {
        keyboard_process_scancode(read_port(KEYBOARD_DATA_PORT));
    }
    write_port(0x20, 0x20);
}

int keyboard_get_layout(void) {
    return ru_layout;
}

/**
 * Чтение символа из буфера клавиатуры
 * @return Символ или 0, если буфер пуст
 */
char keyboard_read(void) {
    if (buffer_head == buffer_tail) {
        return 0; /* Буфер пуст */
    }

    char key = keyboard_buffer[buffer_tail];
    buffer_tail = (buffer_tail + 1) & (sizeof(keyboard_buffer) - 1);

    return key;
}

/* ---- История команд и редактирование строки ---- */

#define HISTORY_MAX 16
#define HISTORY_LEN 128

static char history[HISTORY_MAX][HISTORY_LEN];
static int  history_count = 0;

/* Локальные строковые утилиты (без stdlib). */
static int k_str_len(const char *s) {
    int n = 0;
    while (s && s[n]) n++;
    return n;
}

static int k_str_eq(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == '\0' && *b == '\0';
}

static void k_str_copy(char *dst, const char *src, unsigned int max) {
    unsigned int i = 0;
    while (src[i] && i + 1 < max) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

/**
 * @brief Добавить команду в историю (для стрелок ↑/↓).
 *
 * Пустые строки и повтор последней не сохраняются. При переполнении
 * самая старая запись вытесняется.
 */
static void history_add(const char *line) {
    if (!line || line[0] == '\0') return;
    if (history_count > 0 && k_str_eq(history[history_count - 1], line)) return;
    if (history_count < HISTORY_MAX) {
        k_str_copy(history[history_count++], line, HISTORY_LEN);
    } else {
        for (int i = 1; i < HISTORY_MAX; i++) {
            k_str_copy(history[i - 1], history[i], HISTORY_LEN);
        }
        k_str_copy(history[HISTORY_MAX - 1], line, HISTORY_LEN);
    }
}

/**
 * @brief Перерисовать редактируемую строку, начиная с позиции start.
 *
 * Используется при листании истории и автодополнении по Tab. Стирает
 * остаток экранной строки и выводит новый текст. Пишет прямо в видеопамять,
 * чтобы не засорять журнал ядра (dmesg) служебным «перерисовыванием».
 */
static void line_redraw(unsigned int start, const char *text) {
    unsigned int row_end = ((start / 160) + 1) * 160;
    if (row_end > SCREEN_SIZE) row_end = SCREEN_SIZE;
    for (unsigned int p = start; p < row_end; p += 2) {
        VIDEO_MEMORY[p] = ' ';
        VIDEO_MEMORY[p + 1] = 0x07;
    }
    cursor_pos = start;
    while (*text && cursor_pos < row_end) {
        VIDEO_MEMORY[cursor_pos] = *text++;
        VIDEO_MEMORY[cursor_pos + 1] = 0x07;
        cursor_pos += 2;
    }
    update_cursor(cursor_pos / 2);
}

/**
 * @brief Чтение строки с клавиатуры до нажатия Enter
 * @param max_length Максимальная длина строки (включая нулевой символ)
 * @return Указатель на выделенную память с введенной строкой или NULL при ошибке
 * @note Вызывающий код должен освободить память с помощью kfree().
 *       Поддерживаются история команд (стрелки ↑/↓) и автодополнение (Tab).
 */
char* read_line(unsigned int max_length) {
    /* Выделяем динамический буфер */
    char* buffer = (char*)kmalloc(max_length);
    if (!buffer) {
        return NULL; /* Не удалось выделить память */
    }

    unsigned int pos = 0;
    const unsigned int start = cursor_pos; /* где начинается ввод (после приглашения) */
    int hist_index = history_count;        /* == history_count: редактируем новую строку */
    char draft[HISTORY_LEN];               /* набранное до листания истории */

    buffer[0] = '\0';
    draft[0] = '\0';

    enable_cursor(0, 15);
    update_cursor(cursor_pos / 2);

    while(1) {
        char input = keyboard_read();
        if (input == 0) {
            /* Если нет ввода, используем hlt для экономии энергии */
            /* Процессор будет пробужден прерыванием от клавиатуры */
            __asm__ volatile("hlt");
            continue;
        }

        if (input == KEY_UP) {
            if (history_count == 0) continue;
            if (hist_index == history_count) {
                /* запоминаем текущую набранную (ещё не сохранённую) строку */
                k_str_copy(draft, buffer, HISTORY_LEN);
            }
            if (hist_index > 0) {
                hist_index--;
                k_str_copy(buffer, history[hist_index], max_length);
                pos = (unsigned int)k_str_len(buffer);
                line_redraw(start, buffer);
            }
            continue;
        }

        if (input == KEY_DOWN) {
            if (history_count == 0 || hist_index >= history_count) continue;
            hist_index++;
            if (hist_index == history_count) {
                k_str_copy(buffer, draft, max_length);
            } else {
                k_str_copy(buffer, history[hist_index], max_length);
            }
            pos = (unsigned int)k_str_len(buffer);
            line_redraw(start, buffer);
            continue;
        }

        if (input == '\t') {
            /* Автодополнение по таблице команд shell. */
            char comp[HISTORY_LEN];
            int r = shell_complete(buffer, comp, sizeof(comp));
            int clen = k_str_len(comp);
            if (r == 1) {
                /* Единственное совпадение — дополнить и добавить пробел. */
                k_str_copy(buffer, comp, max_length);
                pos = (unsigned int)k_str_len(buffer);
                if (pos + 1 < max_length) { buffer[pos++] = ' '; buffer[pos] = '\0'; }
                line_redraw(start, buffer);
            } else if (r == 2 && clen > (int)pos) {
                /* Несколько совпадений — дополнить до общего префикса. */
                k_str_copy(buffer, comp, max_length);
                pos = (unsigned int)k_str_len(buffer);
                line_redraw(start, buffer);
            }
            continue;
        }

        if (input == '\n') {
            buffer[pos] = '\0';
            print_string("\n");
            history_add(buffer);
            disable_cursor();
            return buffer;  /* Возвращаем указатель на динамический буфер */
        }
        else if (input == '\b') {
            if (pos > 0) {
                pos--;
                buffer[pos] = '\0';
                /* Эхо стирания — через print_string, чтобы журнал ядра (dmesg)
                   видел backspace так же, как экран. */
                print_string("\b");
            }
            update_cursor(cursor_pos / 2);
        }
        else if (pos < max_length - 1) {
            buffer[pos++] = input;
            buffer[pos] = '\0';
            char str[2] = {input, '\0'};
            print_string(str);
            if (cursor_pos >= SCREEN_SIZE){
                cursor_pos = SCREEN_SIZE - 2;
            }
            update_cursor(cursor_pos / 2);
        }
    }
}