/* SPDX-License-Identifier: GPL-2.0-or-later */
/**
 * @file devfs.c
 * @brief /dev без диска: символьные устройства, диски и loop (только чтение).
 */
#include "devfs.h"
#include "../block/block.h"
#include "../memory/memory.h"
#include "../sched/sched.h"
#include "../serial.h"
#include "../video/video.h"

#define LOOPS 8

static const struct { const char *name; int type; } chars[] = {
    { "null", DEV_NULL }, { "zero", DEV_ZERO }, { "full", DEV_FULL },
    { "yes", DEV_YES }, { "no", DEV_NO },
    { "random", DEV_RANDOM }, { "urandom", DEV_RANDOM },
    { "console", DEV_TTY }, { "tty", DEV_TTY }, { "tty1", DEV_TTY }, { "tty2", DEV_TTY },
    { "fb0", DEV_FB }, { "ttyS0", DEV_SERIAL },
};
#define CHARS ((int)(sizeof(chars) / sizeof(chars[0])))

static char loop_file[LOOPS][108];

static int same(const char *a, const char *b) {
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

static void set_name(struct vfs_node *out, const char *name) {
    for (uint32_t i = 0; i < sizeof(*out); i++) ((char *)out)[i] = 0;
    for (int i = 0; i < VFS_NAME_MAX - 1 && name[i]; i++) out->name[i] = name[i];
}

const char *devfs_name(const char *p) {
    if (p[0] != '/' || p[1] != 'd' || p[2] != 'e' || p[3] != 'v') return 0;
    if (!p[4]) return p + 4;
    return p[4] == '/' ? p + 5 : 0;
}

int devfs_lookup(const char *name, int *minor) {
    *minor = 0;
    for (int i = 0; i < CHARS; i++)
        if (same(name, chars[i].name)) return chars[i].type;
    if (name[0] == 'l' && name[1] == 'o' && name[2] == 'o' && name[3] == 'p' &&
        name[4] >= '0' && name[4] < '0' + LOOPS && !name[5]) {
        *minor = name[4] - '0';
        return DEV_LOOP;
    }
    for (int i = 0; i < block_count(); i++)
        if (same(name, block_at(i)->name)) { *minor = i; return DEV_BLOCK; }
    return DEV_NONE;
}

int devfs_stat(const char *name, struct vfs_node *out) {
    int minor;
    if (!name[0]) { set_name(out, "dev"); out->is_dir = 1; return VFS_OK; }
    if (devfs_lookup(name, &minor) == DEV_NONE) return VFS_ENOENT;
    set_name(out, name);
    return VFS_OK;
}

/* 1 — запись есть, 0 — конец. */
int devfs_readdir(uint32_t index, struct vfs_node *out) {
    if (index < CHARS) { set_name(out, chars[index].name); return 1; }
    index -= CHARS;
    if (index < LOOPS) {
        char n[] = "loop0";
        n[4] += index;
        set_name(out, n);
        return 1;
    }
    index -= LOOPS;
    if (index < (uint32_t)block_count()) { set_name(out, block_at(index)->name); return 1; }
    return 0;
}

static int read_loop(int minor, uint32_t off, uint8_t *buf, uint32_t n) {
    void *data = 0;
    uint32_t len = 0, k = 0;
    if (!loop_file[minor][0]) return VFS_ENOENT;
    int r = vfs_read_file(loop_file[minor], &data, &len);
    if (r != VFS_OK) return r;
    for (; k < n && off + k < len; k++) buf[k] = ((uint8_t *)data)[off + k];
    if (data) kfree(data);
    return k;
}

static int read_block(int minor, uint32_t off, uint8_t *buf, uint32_t n) {
    static uint8_t sector[BLOCK_SECTOR_SIZE];
    struct block_device *d = block_at(minor);
    uint32_t done = 0;
    while (d && done < n) {
        uint32_t pos = off + done, lba = pos / BLOCK_SECTOR_SIZE;
        if (lba >= d->sector_count) break;
        if (block_read(d, lba, sector, 1)) return done ? (int)done : VFS_EIO;
        for (uint32_t i = pos % BLOCK_SECTOR_SIZE; i < BLOCK_SECTOR_SIZE && done < n; i++)
            buf[done++] = sector[i];
    }
    return done;
}

int devfs_read(int type, int minor, uint32_t off, uint8_t *buf, uint32_t n) {
    static uint64_t seed = 0x9E3779B97F4A7C15ULL;
    switch (type) {
    case DEV_NULL: return 0;
    case DEV_ZERO: case DEV_FULL:
        for (uint32_t i = 0; i < n; i++) buf[i] = 0;
        return n;
    case DEV_YES: case DEV_NO: {
        const char *s = type == DEV_YES ? "y\n" : "n\n";
        for (uint32_t i = 0; i < n; i++) buf[i] = s[(off + i) & 1];
        return n;
    }
    case DEV_RANDOM:                                 /* не криптостойко */
        for (uint32_t i = 0; i < n; i++) {
            seed = (seed ^ sched_ticks()) * 6364136223846793005ULL + 1;
            buf[i] = seed >> 33;
        }
        return n;
    case DEV_LOOP:  return read_loop(minor, off, buf, n);
    case DEV_BLOCK: return read_block(minor, off, buf, n);
    }
    return VFS_EINVAL;
}

int devfs_write(int type, const uint8_t *buf, uint32_t n) {
    switch (type) {
    case DEV_NULL: case DEV_ZERO: case DEV_YES: case DEV_NO: case DEV_RANDOM:
        return n;
    case DEV_FULL: return VFS_ENOSPC;
    case DEV_TTY: case DEV_SERIAL:
        for (uint32_t i = 0; i < n; i++) {
            char s[2] = { (char)buf[i], 0 };
            if (type == DEV_TTY) print_string(s);
            else serial_write_char(s[0]);
        }
        return n;
    }
    return VFS_EROFS;                /* диски, loop и fb0 отсюда не пишем */
}

int devfs_losetup(int minor, const char *path) {
    struct vfs_node node;
    if (minor < 0 || minor >= LOOPS) return VFS_EINVAL;
    int r = vfs_stat(path, &node);
    if (r != VFS_OK) return r;
    if (node.is_dir) return VFS_EISDIR;
    if (devfs_name(path)) return VFS_EINVAL;         /* loop на loop — рекурсия */
    int i = 0;
    for (; i < 107 && path[i]; i++) loop_file[minor][i] = path[i];
    if (path[i]) { loop_file[minor][0] = 0; return VFS_EINVAL; }
    loop_file[minor][i] = 0;
    return VFS_OK;
}
