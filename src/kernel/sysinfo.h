/** @file sysinfo.h @brief Сводка о системе и перечисление PCI для userspace. */
#ifndef KERNEL_SYSINFO_H
#define KERNEL_SYSINFO_H

#include "acronium.h"

/* Заполнить struct ac_sysinfo текущим состоянием ядра. */
void sysinfo_fill(struct ac_sysinfo *out);

/* Перечислить PCI-устройства в out (не более max); возвращает всего найдено. */
unsigned int sysinfo_pci_list(struct ac_pci_dev *out, unsigned int max);

#endif /* KERNEL_SYSINFO_H */
