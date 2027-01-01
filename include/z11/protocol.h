/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Протокол Z11: struct ac_msg, type = одно из значений ниже. */
#ifndef Z_PROTOCOL_H
#define Z_PROTOCOL_H
#define ZSERVER_VERSION "0.4.0-dev"
enum {
    ZP_CREATE = 16,  /* клиент: arg = {w, h}, text = заголовок */
    ZP_FILL,         /* клиент: arg = {x, y, w, h, цвет} */
    ZP_TEXT,         /* клиент: arg = {x, y, fg, bg}, text */
    ZP_CREATED,      /* сервер: arg[0] = 0 — окно есть */
    ZP_CLICK,        /* сервер: arg = {x, y} */
    ZP_CLOSE,        /* сервер: окно закрыто */
    ZP_DRAG,         /* сервер: кнопка зажата, arg = {x, y} */
    ZP_KEY,          /* сервер: arg[0] = код CP866 */
    ZP_RCLICK,       /* сервер: правая кнопка, arg = {x, y} */
    ZP_SCROLL,       /* сервер: колесо, arg[0] > 0 — вниз */
    ZP_DISPLAY,      /* клиент: arg = {ZPD_*, значение, значение2} */
    ZP_DISPLAY_STATE,/* сервер: arg = {ширина, высота, масштаб, цвет, смена режима} */
    ZP_PRESENT,      /* ядро за программу KolibriOS: забрать кадр SYS_SURFACE_READ */
    ZP_ICON          /* клиент: arg = {x, y}, text = имя значка 24x24 */
};
enum { ZPD_QUERY, ZPD_MODE, ZPD_SCALE, ZPD_COLOR, ZPD_ANIM };
#define ZP_MAX_W 640
#define ZP_MAX_H 520
#endif
