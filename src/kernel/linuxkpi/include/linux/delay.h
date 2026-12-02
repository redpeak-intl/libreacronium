/**
 * @file linux/delay.h
 * @brief Задержки LinuxKPI. Реализованы в linuxkpi.c.
 */

#ifndef _LINUXKPI_LINUX_DELAY_H
#define _LINUXKPI_LINUX_DELAY_H

void udelay(unsigned long usecs);
void mdelay(unsigned long msecs);
void msleep(unsigned int msecs);

#endif /* _LINUXKPI_LINUX_DELAY_H */
