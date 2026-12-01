/**
 * @file linux/device.h
 * @brief Минимальная модель устройства LinuxKPI.
 *
 * Полноценная модель драйверов/шин Linux нам не нужна: драйвер получает
 * struct pci_dev от шима, а struct device используется лишь как «якорь»
 * для сообщений dev_*(). Поэтому здесь только имя и логирующие макросы.
 */

#ifndef _LINUXKPI_LINUX_DEVICE_H
#define _LINUXKPI_LINUX_DEVICE_H

#include <linux/types.h>
#include <linux/kernel.h>

struct device {
    const char *init_name;
};

#define dev_name(dev) ((dev)->init_name)

#define dev_err(dev, fmt, ...)  printk(KERN_ERR  fmt, ##__VA_ARGS__)
#define dev_warn(dev, fmt, ...) printk(KERN_WARNING fmt, ##__VA_ARGS__)
#define dev_info(dev, fmt, ...) printk(KERN_INFO fmt, ##__VA_ARGS__)
#define dev_dbg(dev, fmt, ...)  printk(KERN_DEBUG fmt, ##__VA_ARGS__)

#endif /* _LINUXKPI_LINUX_DEVICE_H */
