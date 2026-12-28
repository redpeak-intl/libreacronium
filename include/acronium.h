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
    SYS_SPAWN,            /* (const char *имя)       — только дисплей-сервер */
    SYS_KEY_GRAB,         /* (1|0) клавиатура серверу или оболочке — только сервер */
    SYS_KEY_READ,         /* ()                      -> код CP866 или 0 — только сервер */
    SYS_TIME_MS           /* ()                      -> миллисекунды с загрузки */
};

#define AC_CONSOLE_SIZE (80 * 25 * 2)
#define AC_MSG_GONE 1     /* от ядра серверу: процесс from завершился */

struct ac_fb    { int width, height; };
struct ac_input { int x, y, buttons; };
struct ac_msg   { int type, from, arg[5]; char text[40]; };

#endif
