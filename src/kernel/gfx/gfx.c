/**
 * @file gfx.c
 * @brief Графическая консоль: framebuffer 32 bpp, шрифт CP866, курсор мыши.
 *
 * Консоль ядра по-прежнему пишет «VGA-символы», но в теневой буфер;
 * задача gfx переносит его на экран.
 */
#include "gfx.h"
#include "i915.h"
#include "font8x16.h"
#include "../video/video.h"
#include "../idt/idt.h"
#include "../sched/sched.h"
#include "../serial.h"

#define MAX_W 2560
#define MAX_H 1600

struct mb_info {
    uint32_t flags, unused[21];
    uint64_t fb_addr;
    uint32_t fb_pitch, fb_width, fb_height;
    uint8_t  fb_bpp, fb_type;
} __attribute__((packed));

static uint8_t *fb;
static uint32_t pitch, width, height;
static const char *fb_driver = "VGA";
static char text[80 * 25 * 2];

static volatile int mx, my, buttons, dirty = 1;

static const uint32_t palette[16] = {
    0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xAA5500, 0xAAAAAA,
    0x555555, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF
};

int gfx_init(uint32_t magic, uint32_t mbi_addr) {
    const struct mb_info *mb = (const struct mb_info *)(uintptr_t)mbi_addr;
    struct i915_fb igpu;

    /* Основной путь: загрузчик (GRUB) уже выставил графический режим и отдал
       линейный framebuffer через Multiboot. Именно эту поверхность видит
       дисплей (GRUB только что рисовал в неё свой текст), поэтому рисуем
       напрямую в неё — это самый надёжный источник кадра. */
    if (magic == 0x2BADB002 && (mb->flags & (1u << 12)) &&
        mb->fb_type == 1 && mb->fb_bpp == 32 && !(mb->fb_addr >> 32) &&
        mb->fb_width >= 640 && mb->fb_height >= 400) {
        fb     = (uint8_t *)(uintptr_t)mb->fb_addr;
        pitch  = mb->fb_pitch;
        width  = mb->fb_width  < MAX_W ? mb->fb_width  : MAX_W;
        height = mb->fb_height < MAX_H ? mb->fb_height : MAX_H;
        mx = width / 2;
        my = height / 2;
        fb_driver = "VBE";
        VIDEO_MEMORY = text;
        serial_write("gfx: multiboot framebuffer OK\n");
        return 1;
    }

    /* Фолбэк для реального железа: нативный i915 (GMA X3100/GM965). Нужен,
       если загрузчик не отдал framebuffer, но дисплейная труба уже активна —
       тогда забираем её поверхность через окно GMADR/GTT. */
    if (i915_probe(&igpu)) {
        fb     = igpu.addr;
        pitch  = igpu.pitch;
        width  = igpu.width;
        height = igpu.height;
        mx = width / 2;
        my = height / 2;
        fb_driver = "i915";
        VIDEO_MEMORY = text;
        serial_write("gfx: i915 framebuffer OK\n");
        return 1;
    }

    return 0;
}

/* Очередь событий мыши: пишут обработчики, читает дисплей-сервер. */
#define QUEUE 64
static struct ac_input queue[QUEUE];
static volatile unsigned q_head, q_tail;
static volatile int claimed;    /* экраном владеет сервер из userspace */
static volatile int tty;        /* ... но сейчас показан tty */

int gfx_is_tty(void) { return tty; }
static void mouse_event(int wheel);
void gfx_set_tty(int on) {
    if (!claimed || tty == on) return;
    tty = on;
    dirty = 1;
    if (!on) mouse_event(0);    /* сервер перерисует экран */
}

static void mouse_event(int wheel) {
    unsigned next = (q_head + 1) % QUEUE;
    if (next == q_tail) return;
    queue[q_head] = (struct ac_input){ mx, my, buttons, wheel };
    q_head = next;
}

int gfx_claim(void) {
    if (!fb) return 0;
    claimed = 1;
    tty = 0;
    q_tail = q_head;
    return 1;
}

void gfx_release(void) { claimed = 0; tty = 0; dirty = 1; }

void gfx_size(struct ac_fb *out) { out->width = width; out->height = height; }

const char *gfx_driver(void) { return fb_driver; }

void gfx_present(const uint32_t *pix) {
    if (tty) return;
    /* Кадр передаётся словами по 64 бита: вдвое меньше записей в TCG. */
    for (uint32_t y = 0; y < height; y++) {
        uint64_t *dst = (uint64_t *)(uintptr_t)(fb + y * pitch);
        const uint32_t *src = pix + y * width;
        uint32_t x = 0;
        for (; x + 1 < width; x += 2) {
            uint64_t v = (uint64_t)src[x] | ((uint64_t)src[x + 1] << 32);
            *dst++ = v;
        }
        if (x < width) ((volatile uint32_t *)(uintptr_t)dst)[0] = src[x];
    }
}

int gfx_input(struct ac_input *out) {
    if (tty) q_tail = q_head;          /* в tty графике ввод не нужен */
    if (q_tail == q_head) return 0;
    *out = queue[q_tail];
    q_tail = (q_tail + 1) % QUEUE;
    return 1;
}

void gfx_console(char *out) {
    for (unsigned i = 0; i < sizeof(text); i++) out[i] = text[i];
}

/* Текстовая консоль ядра: tty, а также пока нет дисплей-сервера. */
static void render(void) {
    int k = width / 640 < height / 400 ? width / 640 : height / 400;
    if (k < 1) k = 1;
    int ox = ((int)width - 640 * k) / 2, oy = ((int)height - 400 * k) / 2;
    for (uint32_t y = 0; y < height; y++) {
        volatile uint32_t *dst = (volatile uint32_t *)(fb + y * pitch);
        for (uint32_t x = 0; x < width; x++) {
            int cx = (int)x - ox, cy = (int)y - oy;
            uint32_t color = 0;
            if (cx >= 0 && cy >= 0 && cx < 640 * k && cy < 400 * k) {
                cx /= k; cy /= k;
                const uint8_t *cell = (const uint8_t *)&text[(cy / 16 * 80 + cx / 8) * 2];
                color = font8x16[cell[0]][cy % 16] & (0x80 >> (cx % 8))
                            ? palette[cell[1] & 15] : palette[(cell[1] >> 4) & 7];
            }
            dst[x] = color;
        }
    }
}

/* Отрисовать теневой буфер немедленно. До запуска планировщика задача gfx не
   работает, поэтому экран остаётся чёрным; этот вызов показывает уже
   напечатанные сообщения (и прогресс длинной инициализации). */
void gfx_flush(void) {
    if (!fb) return;
    dirty = 0;
    render();
}

void gfx_mouse_move(int dx, int dy, int btn, int wheel) {
    uint32_t flags = sched_irq_save();
    int x = mx + dx, y = my + dy;
    mx = x < 0 ? 0 : x >= (int)width  ? (int)width - 1  : x;
    my = y < 0 ? 0 : y >= (int)height ? (int)height - 1 : y;
    buttons = btn;
    mouse_event(wheel);
    sched_irq_restore(flags);
}

/* ---- Мышь PS/2 (IRQ12) ---- */

static void ps2_wait_write(void) { for (int i = 0; i < 100000 && (read_port(0x64) & 2); i++); }
static void ps2_wait_read(void)  { for (int i = 0; i < 100000 && !(read_port(0x64) & 1); i++); }

static void ps2_command(uint8_t c) { ps2_wait_write(); write_port(0x64, c); }
static void ps2_data(uint8_t d)    { ps2_wait_write(); write_port(0x60, d); }

static void mouse_command(uint8_t c) {
    ps2_command(0xD4);
    ps2_data(c);
    ps2_wait_read();
    (void)read_port(0x60); /* ACK */
}

static int packet_size = 3;

void mouse_handler_main(void) {
    static uint8_t packet[4];
    static int n;
    uint8_t status = read_port(0x64);

    if ((status & 0x21) == 0x21) {
        packet[n] = read_port(0x60);
        if (n == 0 && !(packet[0] & 0x08)) {
            /* потеряна синхронизация — ждём первый байт */
        } else if (++n == packet_size) {
            n = 0;
            if (!(packet[0] & 0xC0)) {
                int x = mx + packet[1] - ((packet[0] & 0x10) ? 256 : 0);
                int y = my - (packet[2] - ((packet[0] & 0x20) ? 256 : 0));
                mx = x < 0 ? 0 : x >= (int)width  ? (int)width - 1  : x;
                my = y < 0 ? 0 : y >= (int)height ? (int)height - 1 : y;
                buttons = packet[0] & 7;
                int z = packet_size == 4 ? (int8_t)packet[3] : 0;
                mouse_event(z);
            }
        }
    }
    write_port(0xA0, 0x20);
    write_port(0x20, 0x20);
}

extern void mouse_irq(void);

static void mouse_init(void) {
    uint32_t flags = sched_irq_save();
    ps2_command(0xA8);                 /* включить второй порт */
    ps2_command(0x20);
    ps2_wait_read();
    uint8_t cfg = read_port(0x60);
    ps2_command(0x60);
    ps2_data((cfg | 0x02) & ~0x20);    /* разрешить IRQ12 и тактирование */
    mouse_command(0xF6);               /* настройки по умолчанию */
    /* "Стук" IntelliMouse: после него мышь с колесом отвечает ID 3. */
    static const uint8_t rates[] = { 200, 100, 80 };
    (void)rates;                       /* ПРОВЕРКА: без колеса, как раньше */
    mouse_command(0xF4);               /* начать передачу */
    idt_set_gate(0x2C, (unsigned long)mouse_irq);
    write_port(0x21, read_port(0x21) & ~0x04); /* каскад */
    write_port(0xA1, read_port(0xA1) & ~0x10); /* IRQ12 */
    sched_irq_restore(flags);
}

static void gfx_task(void *arg) {
    (void)arg;
    uint32_t last = 0;
    for (;;) {
        uint32_t sum = 0;
        for (unsigned i = 0; i < sizeof(text); i++) sum = sum * 31 + (uint8_t)text[i];
        if ((!claimed || tty) && (dirty || sum != last)) {
            dirty = 0;
            last = sum;
            render();
        }
        sched_sleep_ms(30);
    }
}

void gfx_start(void) {
    mouse_init();
    sched_create("gfx", gfx_task, 0, 8192);
}
