/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NET_HTTP_H
#define NET_HTTP_H
#include <stdint.h>

/* GET по HTTP/1.0 без TLS. Ответ целиком (заголовки и тело) в buf, не больше
 * cap байт. Возвращает длину или отрицательный AC_E*. Вызывать с включёнными
 * прерываниями: ждёт сеть. */
long http_get(const char *host, int port, const char *path, char *buf, uint32_t cap);

#endif
