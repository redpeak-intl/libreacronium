/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef GFX_I915_NATIVE_H
#define GFX_I915_NATIVE_H
#include <stdint.h>

struct i915_mode { uint32_t width, height, stride, surf; };

/* 0 — переключено, *m заполнен; иначе причина отказа (экран не менялся или
 * восстановлен). r — регистры (BAR0), gtt — таблица GTT. */
const char *i915_native_program(volatile uint32_t *r, const volatile uint32_t *gtt,
                                uint32_t stolen, uint32_t stolen_size,
                                void (*delay_ms)(uint32_t), struct i915_mode *m);
#endif
