SHELL := /bin/bash

# Целевая архитектура: i686 (32-бит) или x86_64 (amd64, 64-бит).
# Переключается через `make ARCH=x86_64 ...`; по умолчанию собирается i686.
ARCH ?= i686

ifeq ($(filter $(ARCH),i686 x86_64),)
$(error Unsupported ARCH=$(ARCH). Use i686 or x86_64)
endif

# Директории
SRCDIR := src
BUILDDIR := build
OBJDIR := $(BUILDDIR)/$(ARCH)

# GFX=1 — графический режим (framebuffer + мышь). Загрузка только через GRUB (make iso).
ifeq ($(GFX),1)
OBJDIR := $(BUILDDIR)/$(ARCH)-gfx
endif

# Загружаемые модули (.ko) — собираются отдельно и встраиваются в образ ядра.
# Исходники лежат в modules/, имя модуля = имя файла без расширения.
MODULES := hello world 8139too

# Архитектурно-зависимые параметры сборки
ifeq ($(ARCH),x86_64)
  NASMFLAGS   := -f elf64 -g
  CFLAGS      := -m64 -c -ffreestanding -nostdlib -Wall -Wextra -g \
                 -mno-red-zone -mno-sse -mno-mmx -mno-avx -mno-80387 \
                 -fno-pic -fno-pie -fno-stack-protector -mno-stack-arg-probe -fcf-protection=none
  MODULE_CFLAGS := -m64 -c -ffreestanding -nostdlib -Wall -Wextra -O2 \
                 -mno-red-zone -mno-sse -mno-mmx -mno-avx -mno-80387 \
                 -fno-pic -fno-pie -fno-common -fno-stack-protector \
                 -fno-asynchronous-unwind-tables -Isrc/kernel/module \
                 -Isrc/kernel/linuxkpi/include
  LDFORMAT    := elf_x86_64
  LINKER      := linker64.ld
  BLOB_FORMAT := elf64-x86-64
  BLOB_ARCH   := i386:x86-64
  QEMU        := qemu-system-x86_64
  BOOT_ASM    := src/boot/boot64.asm
  IDT_ASM     := src/kernel/idt/idt_load64.asm \
                 src/kernel/idt/exception_handlers64.asm \
                 src/kernel/sched/sched_switch64.asm
  KERNEL      := kernel-x86_64
else
  NASMFLAGS   := -f elf32 -g
  CFLAGS      := -m32 -c -ffreestanding -nostdlib -Wall -Wextra -g
  MODULE_CFLAGS := -m32 -c -ffreestanding -nostdlib -Wall -Wextra -O2 \
                 -fno-pic -fno-pie -fno-common -fno-stack-protector \
                 -fno-asynchronous-unwind-tables -Isrc/kernel/module \
                 -Isrc/kernel/linuxkpi/include
  LDFORMAT    := elf_i386
  LINKER      := linker.ld
  BLOB_FORMAT := elf32-i386
  BLOB_ARCH   := i386
  QEMU        := qemu-system-i386
  BOOT_ASM    := src/boot/boot.asm
  IDT_ASM     := src/kernel/idt/idt_load.asm \
                 src/kernel/idt/exception_handlers.asm \
                 src/kernel/sched/sched_switch.asm
  KERNEL      := kernel-i686
endif

# Компиляторы и утилиты
NASM    := nasm
CC      := gcc
LD      := ld
OBJCOPY := objcopy
GDB     := gdb

ifeq ($(GFX),1)
NASMFLAGS += -DGFX
endif

# Программы userspace для ISO (модули Multiboot; имя модуля — имя файла без .elf).
USERSPACE ?=

# Доп. Multiboot-модули для ISO: пары "<файл>:<имя-модуля>". Файл копируется
# в /boot образа и объявляется в grub.cfg как `module /boot/<файл> <имя>`.
# Пример (корневая ФС с флешки): BOOT_MODULES=/path/disk.img:disk
BOOT_MODULES ?=

# Общие пути включения для исходников ядра (относительно корня проекта).
# Протокол Z11 нужен слою совместимости с KolibriOS.
ZSERVER_PROTO ?= ../zserver/lib
# Запасная копия протокола: ядро собирается и без соседнего zserver.
KINCLUDES := -Iinclude -I$(ZSERVER_PROTO) -Iinclude/z11 -Isrc/kernel -Isrc/kernel/net \
             -Isrc/kernel/net/lwip/include -Isrc/kernel/net/lwip/port \
             -Isrc/kernel/linuxkpi/include
CFLAGS += $(KINCLUDES)
# Оптимизация. Ключи после -O2 запрещают преобразования, опасные для ядра:
# вольное приведение указателей, выкидывание проверок на NULL и замену
# циклов на вызовы memset/memcpy (в том числе внутри них самих).
CFLAGS += -O2 -fno-strict-aliasing -fno-delete-null-pointer-checks \
          -fno-tree-loop-distribute-patterns

LDFLAGS := -m $(LDFORMAT) -T $(LINKER)

# Параметры сборки загрузочного образа (CD/DVD и USB) через GRUB (BIOS).
# GRUB_DIR — каталог BIOS-модулей GRUB (boot_hybrid.img, cdboot.img, *.mod).
GRUB_DIR ?= /usr/lib64/grub/i386-pc
GRUB_MODULES := biosdisk iso9660 part_msdos part_gpt search search_label \
                configfile normal multiboot echo test ls cat vbe reboot halt gzio
ISO := acronium-$(ARCH).iso

# Устройства QEMU: e1000 в пользовательской сети (DHCP-сервер slirp) и
# rtl8139 — для проверки драйвера, портированного через слой LinuxKPI.
QEMU_NET := -netdev user,id=net0 -device e1000,netdev=net0 \
            -netdev user,id=net1 -device rtl8139,netdev=net1

# Полные флаги для QEMU (включая режим вывода и ядро)
QEMUFLAGS_RUN := -display gtk -kernel $(KERNEL) $(QEMU_NET)
QEMUFLAGS_DEBUG := -display gtk -kernel $(KERNEL) $(QEMU_NET) -s -S

# Поиск исходников (arch-зависимые asm выбираются по ARCH)
ASM_SOURCES := $(BOOT_ASM) $(IDT_ASM)
C_SOURCES = $(wildcard src/kernel/*.c) \
            $(wildcard src/kernel/video/*.c) \
            $(wildcard src/kernel/gfx/*.c) \
            $(wildcard src/kernel/proc/*.c) \
            $(wildcard src/kernel/compat/*.c) \
            $(wildcard src/kernel/idt/*.c) \
            $(wildcard src/kernel/drivers/*.c) \
            $(wildcard src/kernel/memory/*.c) \
            $(wildcard src/kernel/module/*.c) \
            $(wildcard src/kernel/block/*.c) \
            $(wildcard src/kernel/fs/*.c) \
            $(wildcard src/kernel/fs/fatfs/*.c) \
            $(wildcard src/kernel/sched/*.c) \
            $(wildcard src/kernel/net/*.c) \
            $(wildcard src/kernel/net/wifi/*.c) \
            $(wildcard src/kernel/net/lwip/core/*.c) \
            $(wildcard src/kernel/net/lwip/core/ipv4/*.c) \
            $(wildcard src/kernel/net/lwip/api/*.c) \
            src/kernel/net/lwip/netif/ethernet.c \
            $(wildcard src/kernel/net/lwip/port/*.c) \
            $(wildcard src/kernel/linuxkpi/*.c)

MODULE_KO := $(patsubst %, $(OBJDIR)/modules/%.ko, $(MODULES))
MODULE_BLOBS := $(patsubst %, $(OBJDIR)/modules/%_blob.o, $(MODULES))

# Не удалять промежуточные .ko — их удобно смотреть через readelf/objdump.
.PRECIOUS: $(MODULE_KO)

# Переход в ring 3 (только x86_64).
ifeq ($(ARCH),x86_64)
ASM_SOURCES += src/kernel/proc/syscall64.asm
endif

# Объектные файлы (в build/$(ARCH)/)
ASM_OBJECTS = $(patsubst src/%.asm, $(OBJDIR)/%.o, $(ASM_SOURCES))
C_OBJECTS = $(patsubst src/%.c, $(OBJDIR)/%.o, $(C_SOURCES))
OBJECTS = $(ASM_OBJECTS) $(C_OBJECTS) $(MODULE_BLOBS)

# Основные цели
.PHONY: all i686 x86_64 clean run debug iso iso-clean help

# Сборка обоих таргетов
all: i686 x86_64

# Сборка отдельного таргета (рекурсивный вызов с нужной ARCH)
i686:
	@$(MAKE) --no-print-directory ARCH=i686 kernel-i686

x86_64:
	@$(MAKE) --no-print-directory ARCH=x86_64 kernel-x86_64

# Сборка загрузочного образа (гибридный CD/DVD + USB) с текущим ядром.
# Образ грузится через GRUB (legacy BIOS) как с оптического диска, так и с
# USB-накопителя: запись на флешку — `dd if=$(ISO) of=/dev/sdX bs=4M`.
iso: $(KERNEL)
	@echo -e "\n💿 \033[1;36mBuilding boot image $(ISO) ($(ARCH))...\033[0m"
	@rm -rf $(BUILDDIR)/iso
	@mkdir -p $(BUILDDIR)/iso/boot/grub
	@cp $(KERNEL) $(BUILDDIR)/iso/boot/
	@printf 'set timeout=0\nmenuentry "libreacronium $(ARCH)" {\n    multiboot /boot/%s $(CMDLINE)\n    boot\n}\n' "$(KERNEL)" > $(BUILDDIR)/iso/boot/grub/grub.cfg
	@for f in $(USERSPACE); do n=$$(basename $$f .elf); cp $$f $(BUILDDIR)/iso/boot/; \
	    sed -i "s|^    boot$$|    module /boot/$$n.elf $$n\n    boot|" $(BUILDDIR)/iso/boot/grub/grub.cfg; done
	@for m in $(BOOT_MODULES); do f=$${m%%:*}; n=$${m##*:}; b=$$(basename $$f); \
	    gzip -9 -n -c $$f > $(BUILDDIR)/iso/boot/$$b; \
	    sed -i "s|^    boot$$|    module /boot/$$b $$n\n    boot|" $(BUILDDIR)/iso/boot/grub/grub.cfg; done
	@cp $(GRUB_DIR)/*.mod $(GRUB_DIR)/*.lst $(BUILDDIR)/iso/boot/grub/ 2>/dev/null || true
	@grub-mkimage -O i386-pc -p /boot/grub -o $(BUILDDIR)/core.img $(GRUB_MODULES)
	@cat $(GRUB_DIR)/cdboot.img $(BUILDDIR)/core.img > $(BUILDDIR)/iso/boot/grub/eltorito.img
	@xorriso -as mkisofs -o $(ISO) -V ACRONIUM \
	    -b boot/grub/eltorito.img -no-emul-boot -boot-load-size 4 -boot-info-table \
	    --grub2-boot-info --grub2-mbr $(GRUB_DIR)/boot_hybrid.img \
	    $(BUILDDIR)/iso >/dev/null
	@echo -e "✅ \033[1;32mDone: $(ISO)\033[0m"

# Удаление собранного образа
iso-clean:
	@rm -f $(ISO)

# Запуск в QEMU (для текущей ARCH)
run: $(KERNEL)
	@echo -e "\n🚀 \033[1;36mStarting kernel ($(KERNEL)) in QEMU...\033[0m"
	@$(QEMU) $(QEMUFLAGS_RUN)

# Отладка (QEMU + GDB, для текущей ARCH)
debug: $(KERNEL)
	@echo -e "\n🐞 \033[1;35mDebugging ($(KERNEL)):\033[0m"
	@echo -e "  1. QEMU waits for GDB connection on port :1234"
	@echo -e "  2. In another terminal run: \033[1;33mgdb -x .gdbinit $(KERNEL)\033[0m"
	@$(QEMU) $(QEMUFLAGS_DEBUG)

# Линковка ядра текущей архитектуры
$(KERNEL): $(OBJECTS)
	@echo -e "\n🔗 \033[1;34mLinking $(ARCH)...\033[0m"
	@$(LD) $(LDFLAGS) -o $@ $(OBJECTS)
	@echo -e "✅ \033[1;32mBuilt: $@\033[0m"

# Правила компиляции
$(OBJDIR)/%.o: $(SRCDIR)/%.asm
	@mkdir -p $(dir $@)
	@echo -e "🔨 \033[1;34mASM [$(ARCH)]:\033[0m $< → $@"
	@$(NASM) $(NASMFLAGS) $< -o $@

$(OBJDIR)/%.o: $(SRCDIR)/%.c
	@mkdir -p $(dir $@)
	@echo -e "🔧 \033[1;34mC [$(ARCH)]:\033[0m $< → $@"
	@$(CC) $(CFLAGS) $< -o $@

# Компиляция модуля в relocatable ELF (.ko)
$(OBJDIR)/modules/%.ko: modules/%.c
	@mkdir -p $(dir $@)
	@echo -e "🧩 \033[1;33mMOD [$(ARCH)]:\033[0m $< → $@"
	@$(CC) $(MODULE_CFLAGS) $< -o $@

# Встраивание .ko в образ ядра как «сырой» блок данных (.kmod)
$(OBJDIR)/modules/%_blob.o: $(OBJDIR)/modules/%.ko
	@cd $(dir $@) && $(OBJCOPY) -I binary -O $(BLOB_FORMAT) -B $(BLOB_ARCH) \
	    --rename-section .data=.kmod,alloc,load,readonly,data,contents \
	    --add-section .note.GNU-stack=/dev/null \
	    --set-section-flags .note.GNU-stack=noload,readonly \
	    --redefine-sym _binary_$*_ko_start=kmod_$*_start \
	    --redefine-sym _binary_$*_ko_end=kmod_$*_end \
	    $*.ko $*_blob.o
	@echo -e "📦 \033[1;33mEMBED [$(ARCH)]:\033[0m $*.ko → $@"

# Очистка
clean:
	@echo -e "\n🧹 \033[1;31mRemoving build/ and kernel-*...\033[0m"
	@rm -rf $(BUILDDIR) kernel kernel-i686 kernel-x86_64

# Помощь
help:
	@echo -e "\n\033[1;35m📜 Help:\033[0m"
	@echo -e "  \033[1;36mmake all\033[0m              — build the kernel for both architectures (i686 + x86_64)"
	@echo -e "  \033[1;36mmake i686\033[0m             — build only the 32-bit kernel (kernel-i686)"
	@echo -e "  \033[1;36mmake x86_64\033[0m           — build only the 64-bit kernel (kernel-x86_64)"
	@echo -e "  \033[1;36mmake ARCH=x86_64 run\033[0m   — run the selected architecture in QEMU"
	@echo -e "  \033[1;36mmake iso\033[0m             — build the boot image (CD/DVD + USB)"
	@echo -e "  \033[1;36mmake iso-clean\033[0m       — remove the boot image"
	@echo -e "  \033[1;36mmake debug\033[0m            — debugging (QEMU + GDB)"
	@echo -e "  \033[1;36mmake clean\033[0m            — clean the project"
	@echo -e "  \033[1;36mmake help\033[0m             — this help"
	@echo -e "\n\033[3mHappy hacking! 🚀\033[0m"
