/* SPDX-License-Identifier: GPL-2.0-or-later */
/** @file devfs.h @brief Виртуальный каталог /dev. */
#ifndef KERNEL_DEVFS_H
#define KERNEL_DEVFS_H
#include <stdint.h>
#include "vfs.h"

enum { DEV_NONE, DEV_NULL, DEV_ZERO, DEV_FULL, DEV_YES, DEV_NO, DEV_RANDOM,
       DEV_TTY, DEV_FB, DEV_SERIAL, DEV_LOOP, DEV_BLOCK };

/* Путь внутри /dev ("" — сам каталог) или 0, если путь не в /dev. */
const char *devfs_name(const char *abs);
/* Тип и номер устройства; DEV_NONE — такого нет. */
int  devfs_lookup(const char *name, int *minor);
int  devfs_stat(const char *name, struct vfs_node *out);
int  devfs_readdir(uint32_t index, struct vfs_node *out);
/* Число байт или код VFS_E*. */
int  devfs_read(int type, int minor, uint32_t off, uint8_t *buf, uint32_t n);
int  devfs_write(int type, const uint8_t *buf, uint32_t n);
/* /dev/loopN: только чтение, поверх обычного файла. */
int  devfs_losetup(int minor, const char *path);
#endif
