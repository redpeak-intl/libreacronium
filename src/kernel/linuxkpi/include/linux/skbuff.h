/**
 * @file linux/skbuff.h
 * @brief Упрощённый сетевой буфер (struct sk_buff) для LinuxKPI.
 *
 * Драйверы Linux работают с сокет-буферами sk_buff. Нам достаточно линейного
 * буфера: голова (head), область данных (data..tail), общий объём (end) и
 * длина. Никаких фрагментов/нелинейных буферов не поддерживается.
 */

#ifndef _LINUXKPI_LINUX_SKBUFF_H
#define _LINUXKPI_LINUX_SKBUFF_H

#include <linux/types.h>

struct net_device;

struct sk_buff {
    struct sk_buff *next;
    struct sk_buff *prev;

    unsigned char  *head;   /* начало выделенного буфера */
    unsigned char  *data;   /* начало данных             */
    unsigned char  *tail;   /* конец данных              */
    unsigned char  *end;    /* конец буфера              */

    unsigned int    len;    /* длина данных              */

    struct net_device *dev; /* устройство-источник/приёмник */
};

#define NET_SKB_PAD  16
#define NET_IP_ALIGN 2

/* Выделить/освободить буфер (реализовано в linuxkpi.c). */
struct sk_buff *alloc_skb(unsigned int size, u32 gfp);
void dev_kfree_skb(struct sk_buff *skb);

/* Резервирование места в начале (для заголовков). */
static inline void skb_reserve(struct sk_buff *skb, int len) {
    skb->data += len;
    skb->tail += len;
}

/* Добавить данные в конец буфера, вернуть указатель на начало области. */
static inline unsigned char *skb_put(struct sk_buff *skb, unsigned int len) {
    unsigned char *tmp = skb->tail;
    skb->tail += len;
    skb->len  += len;
    return tmp;
}

static inline unsigned int skb_headroom(const struct sk_buff *skb) {
    return (unsigned int)(skb->data - skb->head);
}

static inline unsigned int skb_tailroom(const struct sk_buff *skb) {
    return (unsigned int)(skb->end - skb->tail);
}

static inline unsigned char *skb_tail_pointer(const struct sk_buff *skb) {
    return skb->tail;
}

static inline void skb_reset_tail_pointer(struct sk_buff *skb) {
    skb->tail = skb->data;
}

#endif /* _LINUXKPI_LINUX_SKBUFF_H */
