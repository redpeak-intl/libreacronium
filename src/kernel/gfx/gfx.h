/** @file gfx.h @brief Framebuffer (Multiboot) и мышь PS/2. */
#ifndef GFX_H
#define GFX_H
#include <stdint.h>
#include "acronium.h"

int  gfx_init(uint32_t magic, uint32_t mbi_addr); /* 1 — графика есть */
void gfx_start(void);                             /* мышь + задача отрисовки */
void gfx_flush(void);                             /* отрисовать кадр сейчас */

/* Движение мыши в экранных координатах (dy вниз). */
void gfx_mouse_move(int dx, int dy, int btn, int wheel);

/* Полноэкранный tty (Ctrl+Alt+F2) и возврат в графику (Ctrl+Alt+F1). */
void gfx_set_tty(int on);
int  gfx_is_tty(void);

/* Для дисплей-сервера (через системные вызовы). */
int  gfx_claim(void);
void gfx_release(void);
void gfx_size(struct ac_fb *out);
const char *gfx_driver(void);                  /* "i915", "VBE" или "VGA" */
void gfx_present(const uint32_t *pix);
int  gfx_input(struct ac_input *out);
void gfx_console(char *out);
uint32_t gfx_fb_address(void);
/* /dev/fb0: запись по байтовому смещению в кадре width*height*4; -1 — экран занят. */
int  gfx_fb_write(uint32_t off, const uint8_t *src, uint32_t n);
/* Смена режима на ходу: только адаптеры Bochs VBE (QEMU, VirtualBox, Bochs). */
int  gfx_can_set_mode(void);
int  gfx_set_mode(int w, int h);          /* 0 — успех */

#endif
