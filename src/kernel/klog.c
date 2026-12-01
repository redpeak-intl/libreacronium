/**
 * @file klog.c
 * @brief Кольцевой буфер журнала ядра. См. klog.h.
 */

#include "klog.h"
#include "console.h"
#include "drivers/pit.h"

/* Одна запись журнала: отметка времени и текст строки. */
struct klog_entry {
    uint32_t time_ms;
    char     text[KLOG_LINE_LEN];
};

/* Кольцевой буфер завершённых строк. */
static struct klog_entry g_klog[KLOG_LINES];
static uint32_t g_head = 0;      /* индекс следующей записи        */
static uint32_t g_count = 0;     /* число валидных строк (<=LINES) */
static int      g_capture = 1;   /* ведётся ли запись              */

/* Текущая (ещё не завершённая) строка. */
static char     g_cur[KLOG_LINE_LEN];
static uint32_t g_cur_len = 0;
static uint32_t g_cur_time = 0;

void klog_set_capture(int on) {
    g_capture = on ? 1 : 0;
}

/* Зафиксировать текущую строку в кольцевом буфере. */
static void klog_commit(void) {
    struct klog_entry *e = &g_klog[g_head];

    e->time_ms = g_cur_time;
    for (uint32_t i = 0; i < g_cur_len; i++) {
        e->text[i] = g_cur[i];
    }
    e->text[g_cur_len] = '\0';

    g_head = (g_head + 1) % KLOG_LINES;
    if (g_count < KLOG_LINES) {
        g_count++;
    }
    g_cur_len = 0;
}

void klog_feed(const char *str) {
    if (!g_capture || !str) {
        return;
    }

    while (*str) {
        char c = *str++;

        if (c == '\n') {
            klog_commit();
            continue;
        }
        if (c == '\b') {
            if (g_cur_len > 0) {
                g_cur_len--;
            }
            continue;
        }

        if (g_cur_len == 0) {
            g_cur_time = pit_get_time_ms();
        }

        if (g_cur_len < KLOG_LINE_LEN - 1) {
            g_cur[g_cur_len++] = c;
        } else {
            /* Строка не влезает — фиксируем и продолжаем с новой. */
            klog_commit();
            g_cur_time = pit_get_time_ms();
            g_cur[g_cur_len++] = c;
        }
    }
}

/* Вывести беззнаковое число фиксированной ширины с ведущими нулями. */
static void klog_print_pad(uint32_t v, int width) {
    char buf[12];
    int n = 0;
    if (v == 0) {
        buf[n++] = '0';
    }
    while (v > 0 && n < (int)sizeof(buf)) {
        buf[n++] = (char)('0' + (v % 10));
        v /= 10;
    }
    for (int i = n; i < width; i++) {
        console_print("0");
    }
    char out[12];
    int m = 0;
    for (int i = n - 1; i >= 0; i--) {
        out[m++] = buf[i];
    }
    out[m] = '\0';
    console_print(out);
}

void klog_dump(void) {
    /* Приостановить запись, чтобы вывод dmesg не попал в сам журнал. */
    int saved = g_capture;
    g_capture = 0;

    if (g_count == 0) {
        console_println("dmesg: log is empty");
        g_capture = saved;
        return;
    }

    uint32_t start = (g_head + KLOG_LINES - g_count) % KLOG_LINES;
    for (uint32_t i = 0; i < g_count; i++) {
        const struct klog_entry *e = &g_klog[(start + i) % KLOG_LINES];

        console_print("[");
        klog_print_pad(e->time_ms / 1000, 5);
        console_print(".");
        klog_print_pad(e->time_ms % 1000, 3);
        console_print("] ");
        console_println(e->text);
    }

    g_capture = saved;
}

void klog_clear(void) {
    int saved = g_capture;
    g_capture = 0;

    g_head = 0;
    g_count = 0;
    g_cur_len = 0;

    console_println("dmesg: log cleared");
    g_capture = saved;
}
