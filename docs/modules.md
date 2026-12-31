# Модули ядра

Код: `module/`, примеры в `modules/`.

Модуль — relocatable ELF (`.ko`). Сейчас модули встроены в образ ядра: `hello`, `world`, `8139too`.

- Ядро отдаёт символы через `EXPORT_SYMBOL`.
- Модуль объявляет `module_init` и `module_exit`.
- Команды: `insmod`, `rmmod`, `modprobe`, `lsmod`, `modinfo`.

## LinuxKPI (`linuxkpi/`)

Слой совместимости **на уровне исходников**: драйверы перекомпилируются с заголовками `<linux/...>` из этого каталога. Готовые модули Linux не загружаются. Пример — `modules/8139too.c` (RTL8139).
