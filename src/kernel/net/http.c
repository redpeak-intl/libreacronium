/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Простой HTTP-клиент поверх lwIP netconn для программ userspace. */
#include "http.h"
#include "net.h"
#include "acronium.h"
#include "../sched/sched.h"
#include "lwip/api.h"

static volatile int busy;           /* один запрос за раз */

static int add(char *d, int n, int max, const char *s) {
    while (*s && n < max) d[n++] = *s++;
    return n;
}

static long fetch(const char *host, int port, const char *path, char *buf, uint32_t cap) {
    ip_addr_t ip;
    if (netconn_gethostbyname(host, &ip) != ERR_OK) return AC_EHOST;
    struct netconn *c = netconn_new(NETCONN_TCP);
    if (!c) return AC_EIO;
    netconn_set_recvtimeout(c, 8000);
    long result = AC_EIO;

    static char req[1024];
    int n = add(req, 0, sizeof(req), "GET ");
    n = add(req, n, sizeof(req), path);
    n = add(req, n, sizeof(req), " HTTP/1.0\r\nHost: ");
    n = add(req, n, sizeof(req), host);
    n = add(req, n, sizeof(req), "\r\nUser-Agent: AcroniumWeb/1.0\r\n"
                                 "Accept: text/html, text/plain\r\n\r\n");
    if (netconn_connect(c, &ip, (u16_t)port) == ERR_OK &&
        netconn_write(c, req, (size_t)n, NETCONN_COPY) == ERR_OK) {
        uint32_t len = 0, start = sched_ticks();
        struct netbuf *nb;
        err_t e;
        while (len < cap && (e = netconn_recv(c, &nb)) == ERR_OK) {
            len += netbuf_copy(nb, buf + len, (u16_t)(cap - len > 0xFFFF ? 0xFFFF : cap - len));
            netbuf_delete(nb);
            if (sched_ticks() - start > 2000) break;      /* 20 с на всё */
        }
        if (len) result = (long)len;
    }
    netconn_close(c);
    netconn_delete(c);
    return result;
}

long http_get(const char *host, int port, const char *path, char *buf, uint32_t cap) {
    if (!net_is_up()) return AC_ENONET;
    uint32_t f = sched_irq_save();
    int taken = busy;
    busy = 1;
    sched_irq_restore(f);
    if (taken) return AC_EBUSY;
    long r = fetch(host, port, path, buf, cap);
    busy = 0;
    return r;
}
