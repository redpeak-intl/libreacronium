/** @file exfat.h @brief exFAT только для чтения (FatFs R0.16), смонтирован в /mnt. */
#ifndef KERNEL_EXFAT_H
#define KERNEL_EXFAT_H
#include "vfs.h"

/* 1 — на устройстве нашёлся exFAT (целиком или в разделе MBR/GPT). */
int exfat_mount(struct block_device *dev);
int exfat_mounted(void);

/* path — внутри тома ("" — корень). Вызывать под блокировкой VFS. */
int exfat_stat(const char *path, struct vfs_node *out);
int exfat_readdir(const char *path, uint32_t index, struct vfs_node *out);
int exfat_read(const char *path, void *buf, uint32_t max, uint32_t *got);
#endif
