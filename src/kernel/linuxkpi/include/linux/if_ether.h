/**
 * @file linux/if_ether.h
 * @brief Константы Ethernet для LinuxKPI.
 */

#ifndef _LINUXKPI_LINUX_IF_ETHER_H
#define _LINUXKPI_LINUX_IF_ETHER_H

#define ETH_ALEN       6   /* длина MAC-адреса */
#define ETH_HLEN       14  /* длина Ethernet-заголовка */
#define ETH_ZLEN       60  /* минимальная длина кадра без CRC */
#define ETH_DATA_LEN   1500
#define ETH_FRAME_LEN  1514

#define ETH_P_IP    0x0800
#define ETH_P_ARP   0x0806

#endif /* _LINUXKPI_LINUX_IF_ETHER_H */
