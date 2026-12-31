/**
 * @file partition.c
 * @brief Разбор MBR/GPT и регистрация разделов как отдельных блочных устройств.
 *
 * Флешки и жёсткие диски обычно отформатированы не целиком («superfloppy»),
 * а с таблицей разделов. FAT32 монтируется поверх раздела, поэтому для
 * каждого раздела с FAT32 создаётся обёртка usb0p1 / hda1 / sda1 и т.п.,
 * смещающая LBA на начало раздела.
 */
#include "block.h"
#include "../video/video.h"
#include <stdint.h>

#define MAX_PARTS 8

struct part_dev {
    struct block_device blk;        /* обязан быть первым полем */
    struct block_device *parent;
    uint32_t start;
    uint32_t sectors;
    char name[24];
};

static struct part_dev parts[MAX_PARTS];
static int part_count;

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static int part_read(struct block_device *dev, uint32_t lba,
                     uint8_t *buffer, uint32_t count) {
    struct part_dev *p = (struct part_dev *)dev;
    return block_read(p->parent, p->start + lba, buffer, count);
}

static int part_write(struct block_device *dev, uint32_t lba,
                      const uint8_t *buffer, uint32_t count) {
    struct part_dev *p = (struct part_dev *)dev;
    return block_write(p->parent, p->start + lba, buffer, count);
}

static int is_fat32_bpb(const uint8_t *s) {
    if (s[510] != 0x55 || s[511] != 0xAA) return 0;
    uint16_t bps = rd16(s + 11);
    uint8_t spc = s[13], nfats = s[16];
    uint32_t fatsz = rd32(s + 36);
    uint32_t rootcl = rd32(s + 44);
    if (bps != 512 || spc == 0 || (spc & (spc - 1)) != 0 || nfats == 0)
        return 0;
    if (fatsz == 0 || rootcl < 2) return 0;
    return 1;
}

static void add_part(struct block_device *raw, int index, uint32_t start,
                     uint32_t sectors, int fat_only) {
    if (part_count >= MAX_PARTS || sectors == 0) return;
    if (start >= raw->sector_count) return;
    if (sectors > raw->sector_count - start) sectors = raw->sector_count - start;
    for (int i = 0; i < part_count; i++)
        if (parts[i].parent == raw && parts[i].start == start) return;

    if (fat_only) {
        uint8_t bs[512];
        if (block_read(raw, start, bs, 1) != 0 || !is_fat32_bpb(bs)) return;
    }

    struct part_dev *p = &parts[part_count];
    p->parent = raw;
    p->start = start;
    p->sectors = sectors;
    const char *nm = raw->name ? raw->name : "disk";
    int n = 0;
    while (nm[n] && n < 19) { p->name[n] = nm[n]; n++; }
    p->name[n++] = 'p';
    if (index >= 10) p->name[n++] = (char)('0' + index / 10);
    p->name[n++] = (char)('0' + index % 10);
    p->name[n] = 0;
    p->blk.name = p->name;
    p->blk.sector_count = sectors;
    p->blk.read = part_read;
    p->blk.write = part_write;
    if (block_register(&p->blk) != 0) return;
    part_count++;
    print_string("  - ");
    print_string(p->name);
    print_string(": ");
    print_dec((int)(sectors / 2048));
    print_string(" MiB (");
    print_dec((int)sectors);
    print_string(" sectors)\n");
}

static void scan_mbr(struct block_device *raw, const uint8_t *mbr) {
    for (int i = 0; i < 4; i++) {
        const uint8_t *e = mbr + 446 + i * 16;
        uint8_t type = e[4];
        uint32_t lba = rd32(e + 8);
        uint32_t cnt = rd32(e + 12);
        if (type == 0 || type == 0x05 || type == 0x0F || type == 0x85)
            continue;                            /* пустой или расширенный */
        /* Тип может быть 0x0B/0x0C (FAT32), 0x07 (флешки) и т.п. —
           add_part сам проверит, что по этому смещению реально FAT32. */
        add_part(raw, i + 1, lba, cnt, 1);
    }
}

static int guid_is(const uint8_t *g, const uint8_t *want) {
    for (int i = 0; i < 16; i++)
        if (g[i] != want[i]) return 0;
    return 1;
}

static void scan_gpt(struct block_device *raw) {
    /* Microsoft Basic Data Partition: EBD0A0A2-B9E5-4433-87C0-68B6B72699C7 */
    static const uint8_t basic[16] = {
        0xA2, 0x0A, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44,
        0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7
    };
    uint8_t hdr[512];
    if (block_read(raw, 1, hdr, 1) != 0) return;
    if (hdr[0] != 'E' || hdr[1] != 'F' || hdr[2] != 'I' || hdr[3] != 'P' ||
        hdr[4] != 'A' || hdr[5] != 'R' || hdr[6] != 'T')
        return;
    uint64_t ent_lba = rd64(hdr + 72);
    uint32_t ent_num = rd32(hdr + 80);
    uint32_t ent_size = rd32(hdr + 84);
    if (ent_size < 128 || ent_size > 512 || ent_num > 128) return;

    uint8_t sec[512];
    uint32_t cached = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < ent_num; i++) {
        uint64_t off = ent_lba * 512ULL + (uint64_t)i * ent_size;
        uint32_t lba = (uint32_t)(off / 512);
        if (lba != cached) {
            if (lba >= raw->sector_count) break;
            if (block_read(raw, lba, sec, 1) != 0) break;
            cached = lba;
        }
        const uint8_t *e = sec + (off % 512);
        if (!guid_is(e, basic)) continue;
        uint64_t first = rd64(e + 32);
        uint64_t last = rd64(e + 40);
        if (last < first) continue;
        uint64_t cnt = last - first + 1;
        if (first > 0xFFFFFFFFULL || cnt > 0xFFFFFFFFULL) continue;
        add_part(raw, (int)i + 1, (uint32_t)first, (uint32_t)cnt, 1);
    }
}

void block_scan_partitions(struct block_device *raw) {
    if (!raw || !raw->read) return;
    uint8_t sec0[512];
    if (block_read(raw, 0, sec0, 1) != 0) return;
    if (is_fat32_bpb(sec0)) return;             /* файловая система на весь диск */
    if (sec0[510] != 0x55 || sec0[511] != 0xAA) return;

    int has_mbr = 0, protective = 0;
    for (int i = 0; i < 4; i++) {
        const uint8_t *e = sec0 + 446 + i * 16;
        if (e[4] == 0xEE) protective = 1;
        if (e[4] != 0) has_mbr = 1;
    }
    if (protective) {
        scan_gpt(raw);
    } else if (has_mbr) {
        scan_mbr(raw, sec0);
    }
}
