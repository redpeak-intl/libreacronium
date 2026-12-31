[![GPLv2+ License](https://img.shields.io/badge/License-GPL%20v2+-yellow.svg)](https://www.gnu.org/licenses/old-licenses/gpl-2.0.txt)
![Repo Stars](https://img.shields.io/github/stars/redpeak-intl/libreacronium)
![Repo Forks](https://img.shields.io/github/forks/redpeak-intl/libreacronium)
![Releases](https://img.shields.io/github/v/release/redpeak-intl/libreacronium)

<h3 align="center">LibreAcronium</h3>

<h3 align="center">
  <img width="800" style="border-radius:5px;" alt="screenshot" src="screenshots/09.12-stable.png">
</h3>

# LibreAcronium (codename speedster)

**LibreAcronium** is an experimental operating system kernel for the x86
architecture (i686 and x86_64), written in C and NASM assembly. The project is
meant for exploring low-level technology, learning systems programming, and
trying out new OS concepts.

> 🇷🇺 [Русская версия](README.MD)

## Features

| Subsystem | Implemented |
|-----------|-------------|
| Boot | Multiboot1 + GRUB; 32-bit (i686) and 64-bit long mode (x86_64) |
| Interrupts | IDT, CPU exception handling, IRQs |
| Timer | PIT (100 Hz): ticks, uptime, delays |
| Memory | Physical memory manager (PMM) + kernel heap (4 MiB) |
| Input | PS/2 keyboard driver; Latin and Cyrillic (ЙЦУКЕН, toggled with right Alt) |
| Output | VGA text mode (80×25) with a Cyrillic character generator (CP866) + serial port (COM1) |
| Logging | Kernel ring log — `klog` / `dmesg` |
| Filesystem | VFS + FAT32 |
| Disk | Block layer + ATA (PIO) + AHCI (SATA) |
| Scheduler | Simple round-robin task scheduler |
| Networking | lwIP stack, e1000 driver, DHCP, ICMP (`ping`) |
| Modules | Loadable `.ko` (relocatable ELF), symbol export, bundled modules `hello`, `world`, `8139too` |
| LinuxKPI | Source-level Linux driver compatibility layer; RTL8139 driver (`8139too`) ported |
| Shell | Built-in command interpreter with command history (↑/↓) and Tab completion |

## Quick start

```
git clone https://github.com/redpeak-intl/libreacronium.git
cd libreacronium
make all
make run
```

`make all` builds both kernel images — `kernel-i686` and `kernel-x86_64` — in the
project root.

## Dependencies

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
# ALT Linux (Sisyphus)
su -
apt-get install nasm qemu gdb gcc
```

## Build and run

```
make i686              # 32-bit kernel (kernel-i686), the default
make x86_64            # 64-bit kernel (kernel-x86_64)
make all               # both architectures
make run               # run in QEMU (current ARCH)
make ARCH=x86_64 run   # run the 64-bit kernel in QEMU
make clean             # remove build/ and the built kernels
make help              # list targets
```

QEMU is started with two network adapters: `e1000` (on the user-mode network with
the slirp DHCP server) and `rtl8139` — to exercise the driver ported through the
LinuxKPI layer.

## Debugging

```
make debug
# in another terminal:
gdb -x .gdbinit kernel-i686
```

QEMU starts with `-s -S` and waits for GDB to connect on port `:1234`.

## Shell commands

| Command | Purpose |
|---------|---------|
| `help` | list commands |
| `clear` | clear the screen |
| `meminfo` / `heapinfo` / `free` | physical memory and heap status |
| `timerinfo` / `uptime` | timer status and uptime |
| `lspci` | list PCI devices |
| `dmesg [-c]` | kernel log (`-c` clears it) |
| `lsmod` | list loaded modules |
| `modinfo F` | module information |
| `insmod F` / `modprobe NAME` | load a module |
| `rmmod NAME` | unload a module |
| `ls [DIR]` | list a directory |
| `cd DIR` / `pwd` | navigate the filesystem |
| `cat F` | print a file |
| `hexdump F` | hexadecimal dump of a file |
| `mkdir DIR` | create a directory |
| `rm F` | remove a file |
| `write F TEXT` | write text to a file |
| `cp SRC DST` / `mv SRC DST` | copy / move a file |
| `echo TEXT` | print text |
| `mount` | list mounted filesystems |
| `ifconfig` / `netstat` | network status |
| `dhcp` | obtain an address over DHCP |
| `ping HOST [N]` | ICMP echo |
| `sched` | scheduler status |
| `reboot` / `panic` | reboot / kernel panic test |

## Modules and LinuxKPI

The kernel supports loadable modules in relocatable ELF format (`.ko`). Module
sources live in `modules/`, and the module name matches the file name. During the
build, the `.ko` is embedded into the kernel image as a data block (the `.kmod`
section) and can be loaded with `insmod` / `modprobe`.

The **LinuxKPI** layer (`src/kernel/linuxkpi/`) provides source-level compatible
Linux headers (`linux/*.h`), which makes it possible to port Linux drivers almost
unchanged. As a proof of concept, the **RTL8139** driver (`modules/8139too.c`) has
been ported and is available as the `rk0` network interface.

## Repository layout

```
src/
  boot/          bootloaders (i686 / x86_64)
  kernel/
    drivers/     keyboard, PIT, PCI, e1000 (plus a drivers README)
    idt/         IDT and exception handlers
    memory/      PMM, heap, utilities
    block/       block layer, ATA and AHCI
    fs/          VFS and FAT32
    module/      .ko loader, ELF, symbol export
    linuxkpi/    Linux driver compatibility layer
    net/         networking: lwIP, e1000, ethernetif
    sched/       scheduler
    video/       VGA text mode and fonts
    kernel.c     entry point and subsystem initialization
    shell.c      command interpreter
    klog.c       kernel log
    serial.c     COM1 output
modules/         sources of the loadable modules (.ko)
```

## Current state

The kernel runs in kernel mode (ring 0): there is no user space or system calls
yet, and memory is identity-mapped without paging. This is an active experimental
branch, so APIs and internal interfaces may change.

## License

This repository, including all of its contents, subprojects, modules and
components, is licensed under the [GNU GPL v2 or later](https://www.gnu.org/licenses/old-licenses/gpl-2.0.txt)
unless explicitly stated otherwise. Third-party libraries included in this
repository may be subject to their own licenses.
