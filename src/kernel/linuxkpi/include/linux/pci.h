/**
 * @file linux/pci.h
 * @brief Linux-совместимый PCI API поверх драйвера шины ядра (drivers/pci.c).
 *
 * Драйвер описывает таблицу поддерживаемых id и структуру pci_driver, а шим
 * перебирает устройства шины, заполняет struct pci_dev (BAR-ы, IRQ) и вызывает
 * probe(). Доступ к configuration space идёт через pci_read_config_xxx и др.
 */

#ifndef _LINUXKPI_LINUX_PCI_H
#define _LINUXKPI_LINUX_PCI_H

#include <linux/types.h>
#include <linux/io.h>

#define PCI_ANY_ID (~0u)

struct pci_dev;
struct pci_driver;

struct pci_device_id {
    u32 vendor;
    u32 device;
    u32 subvendor;
    u32 subdevice;
    u32 class;
    u32 class_mask;
    unsigned long driver_data;
};

/* Помощник инициализации записи таблицы id. */
#define PCI_DEVICE(vend, dev)                                               \
    .vendor    = (vend),                                                    \
    .device    = (dev),                                                     \
    .subvendor = PCI_ANY_ID,                                                \
    .subdevice = PCI_ANY_ID

struct pci_dev {
    u16 vendor;
    u16 device;
    u8  bus;
    u8  slot;
    u8  func;
    u8  irq;

    unsigned long resource[6];        /* базовые адреса BAR-ов */
    unsigned long resource_len[6];    /* длины регионов       */
    unsigned long resource_flags[6];  /* IORESOURCE_*         */

    void *driver_data;
    const struct pci_device_id *id;
    const char *name;
};

struct pci_driver {
    const char *name;
    const struct pci_device_id *id_table;
    int  (*probe)(struct pci_dev *dev, const struct pci_device_id *id);
    void (*remove)(struct pci_dev *dev);
    void (*shutdown)(struct pci_dev *dev);
};

/* Реализовано в linuxkpi.c. */
int  pci_register_driver(struct pci_driver *drv);
void pci_unregister_driver(struct pci_driver *drv);
int  pci_enable_device(struct pci_dev *dev);
void pci_disable_device(struct pci_dev *dev);
void pci_set_master(struct pci_dev *dev);

int pci_read_config_byte(struct pci_dev *dev, int where, u8 *val);
int pci_read_config_word(struct pci_dev *dev, int where, u16 *val);
int pci_read_config_dword(struct pci_dev *dev, int where, u32 *val);
int pci_write_config_byte(struct pci_dev *dev, int where, u8 val);
int pci_write_config_word(struct pci_dev *dev, int where, u16 val);
int pci_write_config_dword(struct pci_dev *dev, int where, u32 val);

/* Инлайновые хелперы доступа к ресурсам. */
static inline unsigned long pci_resource_start(struct pci_dev *dev, int bar) {
    return dev->resource[bar];
}
static inline unsigned long pci_resource_len(struct pci_dev *dev, int bar) {
    return dev->resource_len[bar];
}
static inline unsigned long pci_resource_flags(struct pci_dev *dev, int bar) {
    return dev->resource_flags[bar];
}
static inline int pci_request_regions(struct pci_dev *dev, const char *name) {
    (void)dev; (void)name; return 0;
}
static inline void pci_release_regions(struct pci_dev *dev) { (void)dev; }
static inline void pci_set_drvdata(struct pci_dev *dev, void *data) {
    dev->driver_data = data;
}
static inline void *pci_get_drvdata(struct pci_dev *dev) {
    return dev->driver_data;
}
static inline const char *pci_name(struct pci_dev *dev) { return dev->name; }

#define MODULE_DEVICE_TABLE(type, name)

#endif /* _LINUXKPI_LINUX_PCI_H */
