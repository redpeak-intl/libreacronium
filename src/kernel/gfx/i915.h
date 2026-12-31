/** @file i915.h @brief Нативный драйвер Intel i915 для GM965/GL960 (GMA X3100). */
#ifndef GFX_I915_H
#define GFX_I915_H

#include <stdint.h>

/* Описание линейного framebuffer, захваченного у активной трубы GPU. */
struct i915_fb {
    uint8_t *addr;        /* окно GMADR (BAR2) + смещение поверхности в GTT */
    uint32_t pitch;       /* шаг строки в байтах */
    uint32_t width;
    uint32_t height;
    uint32_t pipe;        /* 0 = A, 1 = B */
    uint32_t gtt_offset;  /* графический адрес поверхности (DSPSURF) */
};

/* Найти GMA X3100 и перенять уже настроенный VBIOS/GRUB плоскостной вывод.
 * Возвращает 1, если активный линейный 32-битный framebuffer найден. */
int i915_probe(struct i915_fb *out);

/* Включить родное разрешение панели (параметр ядра "native"). */
int i915_native(struct i915_fb *out);

/* Напечатать видеокарту и режим дисплея (только чтение). */
void gpu_info(void);

#endif
