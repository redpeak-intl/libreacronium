/**
 * @file exfat.c
 * @brief Прослойка между VFS и FatFs. Записи нет: FatFs собрана с
 * FF_FS_READONLY, то есть кода записи в сборке нет.
 */
#include "exfat.h"
#include "fatfs/ff.h"
#include "fatfs/diskio.h"

static FATFS volume;
static struct block_device *disk;
static int mounted;

/* Том "0:" -> диск 0, раздел выбирается перебором (0 — диск целиком/авто). */
PARTITION VolToPart[FF_VOLUMES] = { { 0, 0 } };

DSTATUS disk_initialize(BYTE drive) { return drive == 0 && disk ? STA_PROTECT : STA_NOINIT; }
DSTATUS disk_status(BYTE drive)     { return disk_initialize(drive); }

DRESULT disk_read(BYTE drive, BYTE *buf, LBA_t sector, UINT count) {
    if (drive || !disk) return RES_NOTRDY;
    if (sector >> 32) return RES_PARERR;           /* блочный слой: до 2 ТиБ */
    while (count) {                                 /* ATA PIO: счётчик 8 бит */
        UINT n = count > 64 ? 64 : count;
        if (block_read(disk, (uint32_t)sector, buf, n)) return RES_ERROR;
        sector += n; buf += n * 512; count -= n;
    }
    return RES_OK;
}

static int error(FRESULT r) {
    if (r == FR_OK) return VFS_OK;
    if (r == FR_NO_FILE || r == FR_NO_PATH || r == FR_INVALID_NAME) return VFS_ENOENT;
    return VFS_EIO;
}

int exfat_mounted(void) { return mounted; }

int exfat_mount(struct block_device *dev) {
    if (mounted) return 0;
    disk = dev;
    /* Разделы перебираем все: перед exFAT может стоять FAT32 (например, EFI). */
    for (BYTE part = 0; part <= 16; part++) {
        VolToPart[0].pt = part;
        FRESULT r = f_mount(&volume, "", 1);
        if (r == FR_OK && volume.fs_type == FS_EXFAT) return mounted = 1;
        f_mount(0, "", 0);
        if (r == FR_DISK_ERR) break;       /* не повторять сбойное чтение 17 раз */
    }
    disk = 0;
    return 0;
}

static void fill(const FILINFO *i, struct vfs_node *out) {
    int n = 0;
    for (; n < VFS_NAME_MAX - 1 && i->fname[n]; n++) out->name[n] = i->fname[n];
    out->name[n] = 0;
    out->is_dir = (i->fattrib & AM_DIR) != 0;
    out->size = i->fsize > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)i->fsize;
}

int exfat_stat(const char *path, struct vfs_node *out) {
    static FILINFO info;
    if (!*path) {                                   /* f_stat не умеет корень */
        out->name[0] = '/'; out->name[1] = 0;
        out->is_dir = 1; out->size = 0;
        return VFS_OK;
    }
    FRESULT r = f_stat(path, &info);
    if (r == FR_OK) fill(&info, out);
    return error(r);
}

/* Программы листают каталог по номеру: помним позицию, чтобы не читать его
 * заново на каждую запись. */
int exfat_readdir(const char *path, uint32_t index, struct vfs_node *out) {
    static DIR dir;
    static FILINFO info;
    static char cached[VFS_PATH_MAX];
    static uint32_t next;
    static int open;

    int same = open && index >= next;
    for (int i = 0; same; i++) {
        if (cached[i] != path[i]) same = 0;
        if (!path[i]) break;
    }
    if (!same) {
        open = 0;
        FRESULT r = f_opendir(&dir, path);
        if (r != FR_OK) return r == FR_NO_PATH ? VFS_ENOENT : VFS_EIO;
        int i = 0;
        for (; i < VFS_PATH_MAX - 1 && path[i]; i++) cached[i] = path[i];
        cached[i] = 0;
        next = 0;
        open = 1;
    }
    for (;;) {
        if (f_readdir(&dir, &info) != FR_OK) { open = 0; return VFS_EIO; }
        if (!info.fname[0]) { open = 0; return 0; }
        if (next++ == index) { fill(&info, out); return 1; }
    }
}

int exfat_read(const char *path, void *buf, uint32_t max, uint32_t *got) {
    static FIL file;
    FRESULT r = f_open(&file, path, FA_READ);
    if (r != FR_OK) return error(r);
    UINT n = 0;
    r = f_read(&file, buf, max, &n);
    f_close(&file);
    *got = n;
    return error(r);
}
