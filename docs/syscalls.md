# Системные вызовы

## Родной интерфейс

Описан в `include/acronium.h`. Вызов `int 0x80`: номер в `rax`, аргументы в `rdi`, `rsi`, `rdx`, результат в `rax`. Ошибки — отрицательные `AC_E*`, пути к файлам только абсолютные.

| Группа | Вызовы |
|---|---|
| Процесс | `EXIT`, `SLEEP`, `SPAWN`, `GETARG`, `TIME_MS`, `LOG` |
| Сообщения | `SERVER_REGISTER`, `SEND`, `RECV` |
| Экран и ввод | `FB_INFO`, `FB_PRESENT`, `INPUT_READ`, `KEY_GRAB`, `KEY_READ`, `CONSOLE_READ`, `DISPLAY_CAN_SET`, `DISPLAY_SET`, `SURFACE_READ` |
| Файлы | `FS_READDIR`, `FS_READ`, `FS_WRITE`, `FS_MKDIR`, `FS_UNLINK` |
| Система | `SYSINFO`, `PCI_LIST`, `POWEROFF`, `HTTP_GET` |

Имена даны без префикса `SYS_`. `FB_INFO`, `DISPLAY_SET`, `KEY_*`, `SURFACE_READ` и регистрация сервера доступны только дисплей-серверу.

## Linux x86_64 (`compat/linux.c`)

Инструкция `syscall`. Подмножества достаточно для musl static-PIE: файлы, каналы, Unix-сокеты с `SCM_RIGHTS`, `memfd`, `mmap`, `poll`, время, `futex`. Часть вызовов — заглушки.

Нет `fork`/`execve`, потоков и сигналов. Лимиты: 8 процессов, 32 дескриптора на процесс, 64 открытых файла, 16 объектов общей памяти по 4 МиБ.

## KolibriOS (`compat/kolibri.c`)

Программы формата `MENUET01`, вызовы через `int 0x40`. Есть окна, рисование и события; работа с файлами (функция 70) пока не поддержана.
