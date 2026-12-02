/**
 * @file linux/netdevice.h
 * @brief Модель сетевого устройства и его операций для LinuxKPI.
 *
 * Устройство регистрируется драйвером через register_netdev(); шим создаёт
 * поверх него интерфейс стека lwip. Передача кадров идёт через
 * ndo_start_xmit(), приём драйвер отдаёт вверх вызовом netif_rx().
 *
 * Отличие от Linux: нет NAPI/IRQ, поэтому добавлена расширенная операция
 * ndo_rx_poll() — ядро периодически опрашивает драйвер за новыми кадрами
 * (аналог работы приёма в контексте задачи опроса).
 */

#ifndef _LINUXKPI_LINUX_NETDEVICE_H
#define _LINUXKPI_LINUX_NETDEVICE_H

#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/device.h>
#include <linux/if_ether.h>
#include <linux/skbuff.h>

struct net_device;
struct net_device_ops;

/* Код возврата ndo_start_xmit(). */
typedef int netdev_tx_t;
#define NETDEV_TX_OK    0
#define NETDEV_TX_BUSY  16

/* Статистика интерфейса. */
struct net_device_stats {
    unsigned long rx_packets;
    unsigned long tx_packets;
    unsigned long rx_bytes;
    unsigned long tx_bytes;
    unsigned long rx_errors;
    unsigned long tx_errors;
    unsigned long rx_dropped;
    unsigned long tx_dropped;
    unsigned long multicast;
    unsigned long collisions;
};

struct net_device_ops {
    int  (*ndo_init)(struct net_device *dev);
    void (*ndo_uninit)(struct net_device *dev);
    int  (*ndo_open)(struct net_device *dev);
    int  (*ndo_stop)(struct net_device *dev);
    netdev_tx_t (*ndo_start_xmit)(struct sk_buff *skb, struct net_device *dev);
    void (*ndo_set_rx_mode)(struct net_device *dev);
    void (*ndo_tx_timeout)(struct net_device *dev);
    /* Расширение LibreAcronium: опрос приёма (вызывается из задачи netrx). */
    void (*ndo_rx_poll)(struct net_device *dev);
};

struct net_device {
    char          name[16];
    unsigned char dev_addr[ETH_ALEN];  /* MAC-адрес */
    unsigned char addr_len;
    unsigned int  mtu;

    unsigned long features;
    unsigned long base_addr;
    int           irq;

    const struct net_device_ops *netdev_ops;
    struct net_device_stats      stats;
    struct device                dev;

    void *kpi;   /* приватно для шима linuxkpi (не трогать в драйвере) */
};

/* Приватные данные драйвера располагаются сразу за struct net_device. */
#define netdev_priv(dev) ((void *)((char *)(dev) + sizeof(struct net_device)))

/* Реализовано в linuxkpi.c. */
struct net_device *alloc_etherdev(int sizeof_priv);
void  free_netdev(struct net_device *dev);
int   register_netdev(struct net_device *dev);
void  unregister_netdev(struct net_device *dev);
int   netif_rx(struct sk_buff *skb);

/* Инлайновые хелперы (для драйверов это no-op/алиасы). */
#define SET_NETDEV_DEV(dev, d)   do { } while (0)
#define SET_ETHTOOL_OPS(dev, o)  do { } while (0)

static inline void netif_carrier_on(struct net_device *dev)   { (void)dev; }
static inline void netif_carrier_off(struct net_device *dev)  { (void)dev; }
static inline void netif_start_queue(struct net_device *dev)  { (void)dev; }
static inline void netif_stop_queue(struct net_device *dev)   { (void)dev; }
static inline void netif_wake_queue(struct net_device *dev)   { (void)dev; }
static inline void netif_carrier_off_all(void)                { }

static inline struct sk_buff *netdev_alloc_skb(struct net_device *dev, unsigned int len) {
    (void)dev;
    return alloc_skb(len, 0);
}

#endif /* _LINUXKPI_LINUX_NETDEVICE_H */
