/* Системный интерфейс LibreAcronium — единственное общее между ядром и программами.
 * int 0x80: rax = номер, rdi/rsi/rdx — аргументы, результат в rax. */
#ifndef ACRONIUM_UAPI_H
#define ACRONIUM_UAPI_H

#define AC_VERSION "27.01.0"

enum {
    SYS_EXIT, SYS_SLEEP, SYS_LOG,
    SYS_FB_INFO,          /* (struct ac_fb *)        — только дисплей-сервер */
    SYS_FB_PRESENT,       /* (const uint32_t *pix)   — кадр width*height */
    SYS_INPUT_READ,       /* (struct ac_input *)     -> 1, если есть событие */
    SYS_CONSOLE_READ,     /* (char[AC_CONSOLE_SIZE]) — ячейки символ+атрибут */
    SYS_SERVER_REGISTER,  /* только программа "zserver" */
    SYS_SEND,             /* (pid, const struct ac_msg *); pid 0 = сервер */
    SYS_RECV,             /* (struct ac_msg *)       -> 1, если есть */
    SYS_SPAWN,            /* (const char *имя, const char *аргумент) */
    SYS_KEY_GRAB,         /* (1|0) клавиатура серверу или оболочке — только сервер */
    SYS_KEY_READ,         /* ()                      -> код CP866 или 0 — только сервер */
    SYS_TIME_MS,          /* ()                      -> миллисекунды с загрузки */
    SYS_GETARG,           /* (char[AC_PATH_MAX])     — аргумент запуска */
    /* Файлы: пути только абсолютные, ошибка — отрицательный код AC_E*. */
    SYS_FS_READDIR,       /* (путь, номер, struct ac_dirent *) -> 1; 0 — конец */
    SYS_FS_READ,          /* (путь, буфер, размер)   -> длина файла целиком */
    SYS_FS_WRITE,         /* (путь, буфер, длина)    — создать или заменить */
    SYS_FS_MKDIR,         /* (путь) */
    SYS_FS_UNLINK,        /* (путь) — файл или пустой каталог */
    SYS_SYSINFO,          /* (struct ac_sysinfo *) */
    SYS_PCI_LIST,         /* (struct ac_pci_dev *, max) -> всего устройств */
    SYS_POWEROFF,          /* () — возвращается только при неудаче */
    SYS_HTTP_GET,         /* (const struct ac_url *, буфер, размер) -> длина */
    SYS_DISPLAY_CAN_SET,  /* ()                      -> 1, если режим меняется на ходу */
    SYS_DISPLAY_SET,      /* (ширина, высота)        — только дисплей-сервер */
    SYS_SURFACE_READ,     /* (pid, uint32_t *) кадр программы KolibriOS — только сервер */
    SYS_REBOOT           /* () — сброс через 8042; только дисплей-сервер */
};

#define AC_CONSOLE_SIZE (80 * 25 * 2)
#define AC_PATH_MAX 256
#define AC_ENOENT   -1
#define AC_EEXIST   -2
#define AC_ENOSPC   -3
#define AC_EIO      -4
#define AC_ENOTDIR  -5
#define AC_EISDIR   -6
#define AC_ENOTEMPTY -7
#define AC_EINVAL   -8
#define AC_EBIG     -9     /* файл не помещается в буфер */
#define AC_ENONET  -11    /* сети нет */
#define AC_EHOST   -12    /* имя не разрешилось */
#define AC_EBUSY   -13    /* идёт другой запрос */
#define AC_HTTP_MAX (192 * 1024)
struct ac_url { char host[128]; char path[512]; int port; };
#define AC_EROFS    -10    /* носитель только для чтения */
#define AC_KEY_UP    1
#define AC_KEY_DOWN  2
#define AC_KEY_LEFT  3
#define AC_KEY_RIGHT 4
#define AC_MSG_GONE 1     /* от ядра серверу: процесс from завершился */

struct ac_fb    { int width, height; };
/* buttons: 1 левая, 2 правая, 4 средняя; wheel: >0 — прокрутка вниз. */
struct ac_input { int x, y, buttons, wheel; };
struct ac_dirent { unsigned size; int is_dir; char name[256]; };
struct ac_msg   { int type, from, arg[5]; char text[40]; };

/* Сведения о системе для приложений (SYS_SYSINFO). */
struct ac_sysinfo {
    char version[16];            /* версия ядра/ОС, "27.01.0" */
    char arch[8];                /* "x86_64" */
    char cpu_vendor[16];         /* "GenuineIntel" */
    char cpu_brand[52];          /* модель процессора */
    unsigned long long mem_total_kb;
    unsigned long long mem_free_kb;
    unsigned long long heap_total;   /* куча ядра, байты */
    unsigned long long heap_used;
    unsigned long long disk_bytes;
    unsigned int   uptime_ms;
    int            width, height;    /* 0x0 — текстовый режим VGA */
    char display[16];            /* "i915", "VBE", "VGA" */
    char disk[16];               /* "hda", "sda" или пусто */
    char nic[16];                /* "e1000" или пусто */
    unsigned char  nic_present;
    unsigned char  nic_link;
    unsigned char  nic_mac[6];
};

/* Описание PCI-устройства (SYS_PCI_LIST). */
struct ac_pci_dev {
    unsigned short vendor_id, device_id;
    unsigned char  bus, slot, func;
    unsigned char  class_code, subclass, prog_if, revision;
    unsigned char  irq_line, reserved;
    unsigned int   bar[6];
};

#endif
