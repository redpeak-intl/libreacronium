[![GPLv2+ License](https://img.shields.io/badge/License-GPL%20v2+-yellow.svg)](https://www.gnu.org/licenses/old-licenses/gpl-2.0.txt)
![Repo Stars](https://img.shields.io/github/stars/redpeak-intl/libreacronium)
![Repo Forks](https://img.shields.io/github/forks/redpeak-intl/libreacronium)
![Releases](https://img.shields.io/github/v/release/redpeak-intl/libreacronium)

<h3 align="center">LibreAcronium</h3>
<h3 align="center">Уважаемое сообщество! REDPEAK Software поздравляет всех с наступающим Новым Годом. Желаем вам всех благ и хорошего кода в грядущем 2027 году! Релиз версии ядра LibreAcronium 27.01.0 будет выпущен 1 января 2027 года. Еще раз с наступающим !! 💪🥳🎄</h3>

<h3 align="center">
  <img width="800" style="border-radius:5px;" alt="screenshot" src="screenshots/09.12-stable.png">
</h3>

# LibreAcronium (cn-speedster)

**LibreAcronium** — экспериментальное ядро операционной системы для архитектуры x86
(i686 и x86_64), написанное на C и ассемблере NASM. Проект создан для исследования
низкоуровневых технологий, обучения системному программированию и проверки новых
концепций в области ОС.

> 🇬🇧 [English version](README_EN.md)

## Возможности

| Подсистема | Реализовано |
|------------|-------------|
| Загрузка | Multiboot1 + GRUB; 32-бит (i686) и 64-бит с long mode (x86_64) |
| Прерывания | IDT, обработка исключений CPU, IRQ |
| Таймер | PIT (100 Гц): тики, аптайм, задержки |
| Память | Менеджер физических страниц (PMM) + куча ядра (4 МиБ) |
| Ввод | Драйвер PS/2-клавиатуры; латиница и кириллица (ЙЦУКЕН, переключение правым Alt) |
| Вывод | VGA-текст (80×25) с кириллическим знакогенератором (CP866) + последовательный порт (COM1) |
| Журнал | Кольцевой журнал ядра — `klog` / `dmesg` |
| Файловая система | VFS + FAT32 |
| Диск | Блочный слой + ATA (PIO) + AHCI (SATA) |
| Планировщик | Простой круговой (round-robin) планировщик задач |
| Сеть | Стек lwIP, драйвер e1000, DHCP, ICMP (`ping`) |
| Модули | Загружаемые `.ko` (relocatable ELF), экспорт символов, встроенные модули `hello`, `world`, `8139too` |
| LinuxKPI | Слой совместимости с исходниками драйверов Linux; портирован драйвер RTL8139 (`8139too`) |
| Shell | Встроенный командный интерпретатор: история команд (↑/↓) и автодополнение по Tab |

## Быстрый старт

```
git clone https://github.com/redpeak-intl/libreacronium.git
cd libreacronium
make all
make run
```

`make all` собирает оба образа ядра — `kernel-i686` и `kernel-x86_64` — в корне проекта.

## Зависимости

```
# Debian/Ubuntu
sudo apt-get install build-essential nasm gcc-multilib qemu-system-x86 gdb
```

```
# Arch Linux
sudo pacman -S base-devel nasm qemu gdb gcc-multilib
```

```
# Fedora/RHEL
sudo dnf install @development-tools nasm qemu gdb
```

```
# Альт Линукс (Сизиф)
su -
apt-get install nasm qemu gdb gcc
```

## Сборка и запуск

```
make i686              # 32-битное ядро (kernel-i686), по умолчанию
make x86_64            # 64-битное ядро (kernel-x86_64)
make all               # обе архитектуры
make run               # запуск в QEMU (текущая ARCH)
make ARCH=x86_64 run   # запуск 64-битного ядра в QEMU
make clean             # очистка build/ и собранных ядер
make help              # справка по целям
```

QEMU запускается с двумя сетевыми адаптерами: `e1000` (в сети пользователя с
DHCP-сервером slirp) и `rtl8139` — для проверки драйвера, портированного через
слой LinuxKPI.

## Отладка

```
make debug
# в другом терминале:
gdb -x .gdbinit kernel-i686
```

QEMU стартует с флагами `-s -S` и ждёт подключения GDB на порту `:1234`.

## Команды shell

| Команда | Назначение |
|---------|------------|
| `help` | список команд |
| `clear` | очистить экран |
| `meminfo` / `heapinfo` / `free` | состояние физической памяти и кучи |
| `timerinfo` / `uptime` | состояние таймера и время работы |
| `lspci` | список PCI-устройств |
| `dmesg [-c]` | журнал ядра (`-c` — очистить) |
| `lsmod` | список загруженных модулей |
| `modinfo F` | сведения о модуле |
| `insmod F` / `modprobe NAME` | загрузить модуль |
| `rmmod NAME` | выгрузить модуль |
| `ls [DIR]` | содержимое каталога |
| `cd DIR` / `pwd` | навигация по ФС |
| `cat F` | вывести файл |
| `hexdump F` | шестнадцатеричный дамп файла |
| `mkdir DIR` | создать каталог |
| `rm F` | удалить файл |
| `write F TEXT` | записать текст в файл |
| `cp SRC DST` / `mv SRC DST` | копировать / переместить файл |
| `echo TEXT` | вывести текст |
| `mount` | список смонтированных ФС |
| `ifconfig` / `netstat` | состояние сети |
| `dhcp` | запросить адрес по DHCP |
| `ping HOST [N]` | ICMP echo |
| `sched` | состояние планировщика |
| `reboot` / `panic` | перезагрузка / тест паники ядра |

## Модули и LinuxKPI

Ядро поддерживает загружаемые модули в формате relocatable ELF (`.ko`). Исходники
модулей лежат в `modules/`, имя модуля совпадает с именем файла. При сборке `.ko`
встраивается в образ ядра как блок данных (секция `.kmod`) и загружается командами
`insmod` / `modprobe`.

Слой **LinuxKPI** (`src/kernel/linuxkpi/`) предоставляет совместимые на уровне
исходного кода заголовки Linux (`linux/*.h`), что позволяет портировать драйверы
Linux почти без изменений. В качестве проверки портирован драйвер **RTL8139**
(`modules/8139too.c`), доступный как сетевой интерфейс `rk0`.

## Структура репозитория

```
src/
  boot/          загрузчики (i686 / x86_64)
  kernel/
    drivers/     клавиатура, PIT, PCI, e1000 (и README по драйверам)
    idt/         IDT и обработчики исключений
    memory/      PMM, куча, утилиты
    block/       блочный слой, ATA и AHCI
    fs/          VFS и FAT32
    module/      загрузчик .ko, ELF, экспорт символов
    linuxkpi/    слой совместимости с драйверами Linux
    net/         сеть: lwIP, e1000, ethernetif
    sched/       планировщик
    video/       VGA-текст и шрифты
    kernel.c     точка входа и инициализация подсистем
    shell.c      командный интерпретатор
    klog.c       журнал ядра
    serial.c     вывод на COM1
modules/         исходники загружаемых модулей (.ko)
```

## Текущее состояние

Ядро работает в режиме ядра (ring 0): пользовательского пространства и системных
вызовов пока нет, отображение памяти — identity mapping без пейджинга. Это активная
экспериментальная ветка; API и внутренние интерфейсы могут меняться.

## Лицензия

Этот репозиторий, включая все его содержимое, подпроекты, модули и компоненты,
лицензирован в соответствии с [GNU GPL v2+](https://www.gnu.org/licenses/old-licenses/gpl-2.0.txt),
если явно не указано иное. Сторонние библиотеки, включённые в этот репозиторий,
могут подчиняться их собственным лицензиям.
