/**
 * @file linux/etherdevice.h
 * @brief Хелперы для Ethernet-адресов (LinuxKPI).
 */

#ifndef _LINUXKPI_LINUX_ETHERDEVICE_H
#define _LINUXKPI_LINUX_ETHERDEVICE_H

#include <linux/types.h>
#include <linux/if_ether.h>

static inline int is_zero_ether_addr(const u8 *addr) {
    return !(addr[0] | addr[1] | addr[2] | addr[3] | addr[4] | addr[5]);
}

static inline int is_broadcast_ether_addr(const u8 *addr) {
    return (addr[0] & addr[1] & addr[2] & addr[3] & addr[4] & addr[5]) == 0xff;
}

static inline int is_multicast_ether_addr(const u8 *addr) {
    return addr[0] & 0x01;
}

static inline int is_valid_ether_addr(const u8 *addr) {
    return !is_multicast_ether_addr(addr) && !is_zero_ether_addr(addr);
}

static inline void eth_zero_addr(u8 *addr) {
    for (int i = 0; i < ETH_ALEN; i++) addr[i] = 0;
}

#endif /* _LINUXKPI_LINUX_ETHERDEVICE_H */
