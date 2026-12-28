/* Системный интерфейс LibreAcronium — единственное общее между ядром и программами.
 * int 0x80: rax = номер, rdi/rsi/rdx — аргументы, результат в rax. */
#ifndef ACRONIUM_UAPI_H
#define ACRONIUM_UAPI_H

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
    SYS_FS_UNLINK         /* (путь) — файл или пустой каталог */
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
#define AC_KEY_UP    1
#define AC_KEY_DOWN  2
#define AC_KEY_LEFT  3
#define AC_KEY_RIGHT 4
#define AC_MSG_GONE 1     /* от ядра серверу: процесс from завершился */

struct ac_fb    { int width, height; };
struct ac_input { int x, y, buttons; };
struct ac_dirent { unsigned size; int is_dir; char name[64]; };
struct ac_msg   { int type, from, arg[5]; char text[40]; };

#endif
