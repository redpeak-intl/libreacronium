/**
 * @file ahci.c
 * @brief Драйвер AHCI (Advanced Host Controller Interface) — SATA-диски.
 *
 * AHCI — стандартный интерфейс к SATA-контроллерам (Intel ICH9/ICH10, AMD,
 * QEMU ich9-ahci и др.). Драйвер находит контроллер по классу PCI (01/06,
 * prog-if 01), поднимает линию с первым ATA-диском, читает IDENTIFY DEVICE
 * и регистрирует диск в блочном слое как sda.
 *
 * Датапас:
 *   PCI BAR5 (Abar) -> HBA_MEM
 *     [0x000..0x0FF]  Generic Host Control (GHC, PI, VS, ...)
 *     [0x100..0x17FF] 32 порта по 0x80 байт
 *   Порт:
 *     PxCLB/PxCLBU -> Command List (32 команды по 32 байта)
 *     PxFB/PxFBU   -> FIS Receive Area (256 байт)
 *     CTBA команды -> Command Table (CFIS + ACMD + PRDT)
 *
 * Чтение/запись секторов:
 *   1. заголовок команды: CFL=5, W=0/1, PRDTL и адрес Command Table;
 *   2. Register FIS H2D с командой READ/WRITE DMA EXT (0x25/0x35), LBA48;
 *   3. PRDT описывает физические адреса буферов DMA;
 *   4. PxCI = 1 << slot и ожидание обнуления PxCI;
 *   5. проверка PxTFD (ERR/DF) и PxIS (TFES/HBFS/HBDS/IFS).
 *
 * Прерывания не используются — работаем опросом, как ATA PIO. Отображение
 * памяти идентичное, поэтому виртуальные адреса буферов годятся для DMA.
 *
 * Спецификация: Serial ATA AHCI 1.3.1 (§3 HBA, §4 порты, §5 Command List,
 * §6.1.1 Register FIS H2D).
 */

#include "ahci.h"
#include "../drivers/pci.h"
#include "../video/video.h"
#include "../memory/memory.h"

/* Класс PCI: массовое хранение / SATA / режим AHCI. */
#define PCI_CLASS_MASS_STORAGE 0x01
#define PCI_SUBCLASS_SATA      0x06
#define PCI_PROGIF_AHCI        0x01

/* HBA: Generic Host Control (смещения от Abar = BAR5). */
#define HBA_GHC 0x04   /* Global Host Control */
#define HBA_PI  0x0C   /* Ports Implemented   */
#define HBA_VS  0x10   /* Version             */

#define GHC_AE  (1u << 31)  /* AHCI Enable */

/* Регистры порта: Abar + 0x100 + port * 0x80. */
#define PORT_CLB   0x00  /* Command List Base (lower)          */
#define PORT_CLBU  0x04  /* Command List Base (upper)          */
#define PORT_FB    0x08  /* FIS Receive Base (lower)           */
#define PORT_FBU   0x0C  /* FIS Receive Base (upper)           */
#define PORT_IS    0x10  /* Interrupt Status                   */
#define PORT_IE    0x14  /* Interrupt Enable                   */
#define PORT_CMD   0x18  /* Command and Status                 */
#define PORT_TFD   0x20  /* Task File Data                     */
#define PORT_SIG   0x24  /* Signature                          */
#define PORT_SSTS  0x28  /* SATA Status (SCR0)                 */
#define PORT_SCTL  0x2C  /* SATA Control (SCR2)                */
#define PORT_SERR  0x30  /* SATA Error (SCR1)                  */
#define PORT_CI    0x38  /* Command Issue                      */

/* PxCMD: биты. */
#define CMD_ST   (1u << 0)   /* Start                 */
#define CMD_SUD  (1u << 1)   /* Spin-Up Device        */
#define CMD_FRE  (1u << 4)   /* FIS Receive Enable    */
#define CMD_FR   (1u << 14)  /* FIS Receive Running   */
#define CMD_CR   (1u << 15)  /* Command List Running  */

/* PxTFD: биты. */
#define TFD_ERR  (1u << 0)
#define TFD_DRQ  (1u << 3)
#define TFD_DF   (1u << 5)
#define TFD_BSY  (1u << 7)

/* PxIS: ошибки, после которых команда считается проваленной. */
#define IS_IFS   (1u << 27)
#define IS_HBDS  (1u << 28)
#define IS_HBFS  (1u << 29)
#define IS_TFES  (1u << 30)

#define SSTS_DET_MASK    0x07
#define SSTS_DET_PRESENT 0x03

#define SIG_ATA  0x00000101u  /* сигнатура обычного ATA-диска */

/* ====================================================================== */
/*  Таблицы AHCI                                                          */
/* ====================================================================== */

/* Заголовок команды в Command List (32 байта). */
struct ahci_cmd_hdr {
    uint8_t  cfl;       /* 0..4: длина CFIS в dword, 6: W (запись)   */
    uint8_t  rsvd0;
    uint16_t prdtl;     /* число записей PRDT                        */
    uint32_t prdbc;     /* переданные байты (заполняет HBA)          */
    uint32_t ctba;      /* физический адрес Command Table (lower)    */
    uint32_t ctbau;
    uint32_t rsvd1[4];
} __attribute__((packed));

/* Запись PRDT (16 байт). */
struct ahci_prdt {
    uint32_t dba;       /* физический адрес буфера (lower) */
    uint32_t dbau;
    uint32_t rsvd;
    uint32_t dbc;       /* байт - 1; бит 31: IOC           */
} __attribute__((packed));

/* Command Table: CFIS (64) + ACMD (32) + резерв (32) + PRDT. */
struct ahci_cmd_tbl {
    uint8_t  cfis[64];
    uint8_t  acmd[32];
    uint8_t  rsvd[32];
    struct ahci_prdt prdt[1];
} __attribute__((packed, aligned(128)));

/* Register FIS: host -> device (тип 0x27), 20 байт. */
struct fis_reg_h2d {
    uint8_t  fis_type;  /* 0x27                                    */
    uint8_t  pmport;    /* бит 7: C (обновить регистр), 0..3: порт PMP */
    uint8_t  command;   /* код ATA-команды                         */
    uint8_t  featurel;
    uint8_t  lba0;
    uint8_t  lba1;
    uint8_t  lba2;
    uint8_t  device;    /* бит 6: LBA mode                         */
    uint8_t  lba3;
    uint8_t  lba4;
    uint8_t  lba5;
    uint8_t  featureh;
    uint8_t  countl;
    uint8_t  counth;
    uint8_t  icc;
    uint8_t  control;
    uint8_t  rsvd[4];
} __attribute__((packed));

#define FIS_TYPE_REG_H2D  0x27
#define ATA_CMD_IDENTIFY      0xEC
#define ATA_CMD_READ_DMA_EXT  0x25
#define ATA_CMD_WRITE_DMA_EXT 0x35
#define ATA_CMD_FLUSH_EXT     0xEA

/* ====================================================================== */
/*  Состояние драйвера                                                    */
/* ====================================================================== */

#define AHCI_CMD_SLOTS      32
#define AHCI_FIS_SIZE       256
#define AHCI_CMD_LIST_SIZE  (AHCI_CMD_SLOTS * sizeof(struct ahci_cmd_hdr))

struct ahci_port {
    uint8_t              index;
    volatile uint8_t    *regs;       /* Abar + 0x100 + index * 0x80    */
    struct ahci_cmd_hdr *cmd_list;   /* выровнен на 1 KiB              */
    uint8_t             *fis_area;   /* 256 байт, выровнен на 256      */
    struct ahci_cmd_tbl *cmd_tbl;    /* выровнен на 128                */
    uint16_t             identify[256];
    uint32_t             sectors;
};

static uint8_t            *g_abar;
static struct ahci_port    g_port;
static struct block_device g_ahci_sda = { "sda", 0, 0, 0 };

/* ====================================================================== */
/*  MMIO                                                                  */
/* ====================================================================== */

static inline uint32_t mmio_rd(volatile uint8_t *base, uint32_t off) {
    return *(volatile uint32_t *)(base + off);
}

static inline void mmio_wr(volatile uint8_t *base, uint32_t off, uint32_t v) {
    *(volatile uint32_t *)(base + off) = v;
}

/* ====================================================================== */
/*  Ожидание завершения                                                   */
/* ====================================================================== */

/* Ждём обнуления бита 0 PxCI (наша команда в слоте 0 завершена). */
static int ahci_wait_ci(volatile uint8_t *p) {
    for (uint32_t i = 0; i < 20000000u; i++) {
        if ((mmio_rd(p, PORT_CI) & 1u) == 0) {
            return 0;
        }
    }
    return -1;
}

/* Ждём, пока порт не занят: BSY=0, DRQ=0. */
static int ahci_wait_idle(volatile uint8_t *p) {
    for (uint32_t i = 0; i < 20000000u; i++) {
        uint32_t tfd = mmio_rd(p, PORT_TFD);
        if (!(tfd & (TFD_BSY | TFD_DRQ))) {
            return 0;
        }
    }
    return -1;
}

/* ====================================================================== */
/*  Инициализация порта                                                   */
/* ====================================================================== */

/* Остановить порт: ST=0, FRE=0, дождаться CR=0/FR=0. */
static void ahci_port_stop(volatile uint8_t *p) {
    mmio_wr(p, PORT_CMD, mmio_rd(p, PORT_CMD) & ~CMD_ST);
    for (uint32_t i = 0; i < 1000000u; i++) {
        if (!(mmio_rd(p, PORT_CMD) & CMD_CR)) break;
    }
    mmio_wr(p, PORT_CMD, mmio_rd(p, PORT_CMD) & ~CMD_FRE);
    for (uint32_t i = 0; i < 1000000u; i++) {
        if (!(mmio_rd(p, PORT_CMD) & CMD_FR)) break;
    }
}

/* Ждём, пока на порту будет осмысленная сигнатура и BSY=0. */
static int ahci_wait_sig(volatile uint8_t *p) {
    for (uint32_t i = 0; i < 20000000u; i++) {
        uint32_t tfd = mmio_rd(p, PORT_TFD);
        uint32_t sig = mmio_rd(p, PORT_SIG);
        if (sig != 0xFFFFFFFFu && !(tfd & (TFD_BSY | TFD_DRQ))) {
            return 0;
        }
    }
    return -1;
}

/*
 * Подготовить порт: остановить, при необходимости сделать COMRESET и
 * дождаться, пока диск будет готов (link up + корректный PxSIG).
 *
 * COMRESET выполняется только если диск сразу не готов: лишний сброс
 * заставляет QEMU-диск надолго уходить в состояние инициализации.
 * Порт остаётся остановленным (ST=0, FRE=0): таблицы программируются
 * до запуска, чтобы HBA не писал FIS по нулевому адресу.
 */
static int ahci_link_up(volatile uint8_t *p) {
    ahci_port_stop(p);

    mmio_wr(p, PORT_CMD, mmio_rd(p, PORT_CMD) & ~CMD_SUD);
    mmio_wr(p, PORT_SERR, 0xFFFFFFFFu);              /* сброс ошибок */
    mmio_wr(p, PORT_CMD, mmio_rd(p, PORT_CMD) | CMD_SUD);

    /* Если устройство уже готово и поднято — сбрасывать не нужно. */
    uint32_t det = mmio_rd(p, PORT_SSTS) & SSTS_DET_MASK;
    if (det == SSTS_DET_PRESENT && ahci_wait_sig(p) == 0) {
        return 0;
    }
    if (det == 0) {
        return -1;   /* порт пуст */
    }

    /* DET=1 (~2 мс), затем DET=0 — COMRESET. */
    mmio_wr(p, PORT_SCTL, (mmio_rd(p, PORT_SCTL) & ~0xFu) | 1u);
    for (volatile uint32_t i = 0; i < 2000000u; i++) { }
    mmio_wr(p, PORT_SCTL, mmio_rd(p, PORT_SCTL) & ~0xFu);

    for (uint32_t i = 0; i < 20000000u; i++) {
        if ((mmio_rd(p, PORT_SSTS) & SSTS_DET_MASK) == SSTS_DET_PRESENT &&
            ahci_wait_sig(p) == 0) {
            return 0;
        }
    }
    return -1;
}

/* Запустить порт: ST=1, FRE=1, дождаться CR=1/FR=1.
   PxCI только для чтения-и-записи по битам слотов: писать туда маску
   «все единицы» нельзя — QEMU такие биты не сбрасывает (они висят). */
static int ahci_port_start(volatile uint8_t *p) {
    mmio_wr(p, PORT_IE, 0);             /* работаем опросом */
    mmio_wr(p, PORT_IS, 0xFFFFFFFFu);
    mmio_wr(p, PORT_CMD, mmio_rd(p, PORT_CMD) | CMD_ST | CMD_FRE);
    for (uint32_t i = 0; i < 2000000u; i++) {
        uint32_t v = mmio_rd(p, PORT_CMD);
        if ((v & CMD_CR) && (v & CMD_FR)) {
            return 0;
        }
    }
    return -1;
}

/* ====================================================================== */
/*  Выполнение ATA-команд                                                 */
/* ====================================================================== */

/* Заполнить CFIS регистровым FIS host-to-device. */
static void ahci_build_fis(struct ahci_port *ap, uint8_t cmd,
                           uint64_t lba, uint16_t count) {
    struct fis_reg_h2d *fis = (struct fis_reg_h2d *)ap->cmd_tbl->cfis;

    memory_set(ap->cmd_tbl->cfis, 0, sizeof(ap->cmd_tbl->cfis));

    fis->fis_type = FIS_TYPE_REG_H2D;
    fis->pmport   = 0x80;               /* C=1: обновить регистр команды */
    fis->command  = cmd;
    fis->device   = 0x40;               /* LBA mode */

    fis->lba0 = (uint8_t)(lba);
    fis->lba1 = (uint8_t)(lba >> 8);
    fis->lba2 = (uint8_t)(lba >> 16);
    fis->lba3 = (uint8_t)(lba >> 24);
    fis->lba4 = (uint8_t)(lba >> 32);
    fis->lba5 = (uint8_t)(lba >> 40);

    fis->countl = (uint8_t)(count & 0xFF);
    fis->counth = (uint8_t)(count >> 8);
}

/*
 * Отправить одну команду и дождаться её завершения.
 * buffer/bytes — DMA-буфер (NULL для команд без данных);
 * write — направление передачи (1: host -> device).
 */
static int ahci_send_cmd(struct ahci_port *ap, void *buffer,
                         uint32_t bytes, int write) {
    volatile uint8_t *p = ap->regs;
    struct ahci_cmd_hdr *hdr = &ap->cmd_list[0];

    if (ahci_wait_idle(p) != 0) {
        return -1;
    }

    if (buffer && bytes) {
        ap->cmd_tbl->prdt[0].dba  = (uint32_t)(uintptr_t)buffer;
        ap->cmd_tbl->prdt[0].dbau = 0;
        ap->cmd_tbl->prdt[0].rsvd = 0;
        ap->cmd_tbl->prdt[0].dbc  = bytes - 1;
        hdr->prdtl = 1;
    } else {
        hdr->prdtl = 0;
    }
    hdr->cfl   = (uint8_t)(5 | (write ? 0x40 : 0));  /* 5 dword CFIS + W */
    hdr->prdbc = 0;

    mmio_wr(p, PORT_IS, 0xFFFFFFFFu);   /* сбросить статусы прерываний */
    mmio_wr(p, PORT_CI, 1u);            /* запустить слот 0 */

    if (ahci_wait_ci(p) != 0) {
        return -1;
    }

    uint32_t tfd = mmio_rd(p, PORT_TFD);
    uint32_t is  = mmio_rd(p, PORT_IS);
    if ((tfd & (TFD_ERR | TFD_DF)) ||
        (is & (IS_TFES | IS_HBFS | IS_HBDS | IS_IFS))) {
        print_string("      cmd err: TFD ");
        print_hex(tfd);
        print_string(" IS ");
        print_hex(is);
        print_string(" SERR ");
        print_hex(mmio_rd(p, PORT_SERR));
        print_string(" CMD ");
        print_hex(mmio_rd(p, PORT_CMD));
        print_string(" PRDBC ");
        print_hex(ap->cmd_list[0].prdbc);
        print_string("\n");
        return -1;
    }
    return 0;
}

/* ====================================================================== */
/*  Блочный интерфейс                                                     */
/* ====================================================================== */

#define AHCI_MAX_SECTORS_PER_CMD 128u   /* 64 KiB на команду */

static int ahci_read_sectors(struct block_device *dev, uint32_t lba,
                             uint8_t *buffer, uint32_t count) {
    struct ahci_port *ap = &g_port;
    (void)dev;

    if (count == 0) return 0;
    if (lba >= ap->sectors || count > ap->sectors - lba) return -1;

    while (count > 0) {
        uint32_t chunk = count > AHCI_MAX_SECTORS_PER_CMD
                       ? AHCI_MAX_SECTORS_PER_CMD : count;

        ahci_build_fis(ap, ATA_CMD_READ_DMA_EXT, lba, (uint16_t)chunk);
        if (ahci_send_cmd(ap, buffer, chunk * 512, 0) != 0) {
            return -1;
        }

        lba    += chunk;
        buffer += chunk * 512;
        count  -= chunk;
    }
    return 0;
}

static int ahci_write_sectors(struct block_device *dev, uint32_t lba,
                              const uint8_t *buffer, uint32_t count) {
    struct ahci_port *ap = &g_port;
    (void)dev;

    if (count == 0) return 0;
    if (lba >= ap->sectors || count > ap->sectors - lba) return -1;

    while (count > 0) {
        uint32_t chunk = count > AHCI_MAX_SECTORS_PER_CMD
                       ? AHCI_MAX_SECTORS_PER_CMD : count;

        ahci_build_fis(ap, ATA_CMD_WRITE_DMA_EXT, lba, (uint16_t)chunk);
        if (ahci_send_cmd(ap, (void *)buffer, chunk * 512, 1) != 0) {
            return -1;
        }

        lba    += chunk;
        buffer += chunk * 512;
        count  -= chunk;
    }

    /* Сброс кэша записи (FLUSH CACHE EXT) — как в ata.c. */
    ahci_build_fis(ap, ATA_CMD_FLUSH_EXT, 0, 0);
    if (ahci_send_cmd(ap, NULL, 0, 0) != 0) {
        return -1;
    }
    return 0;
}

/* ====================================================================== */
/*  Идентификация диска                                                   */
/* ====================================================================== */

/*
 * IDENTIFY DEVICE: 256 слов (512 байт) приходят по DMA в ap->identify.
 * Ёмкость — LBA48 (слова 100..103); если нулевая — LBA28 (60..61).
 */
static int ahci_identify(struct ahci_port *ap) {
    ahci_build_fis(ap, ATA_CMD_IDENTIFY, 0, 1);
    if (ahci_send_cmd(ap, ap->identify, 512, 0) != 0) {
        return -1;
    }

    uint64_t lba48 = 0;
    lba48 |= (uint64_t)ap->identify[100];
    lba48 |= (uint64_t)ap->identify[101] << 16;
    lba48 |= (uint64_t)ap->identify[102] << 32;
    lba48 |= (uint64_t)ap->identify[103] << 48;

    uint64_t lba28 = 0;
    lba28 |= (uint64_t)ap->identify[60];
    lba28 |= (uint64_t)ap->identify[61] << 16;

    uint64_t sectors = lba48 ? lba48 : lba28;
    if (sectors == 0) {
        return -1;
    }
    if (sectors > 0xFFFFFFFFull) {
        sectors = 0xFFFFFFFFull;
    }
    ap->sectors = (uint32_t)sectors;
    return 0;
}

/* ====================================================================== */
/*  Выделение DMA-структур                                                */
/* ====================================================================== */

/* Выделить блок памяти, выровненный по align (адрес виртуальный). */
static void *ahci_alloc_aligned(uint32_t size, uint32_t align) {
    void *raw = kmalloc(size + align);
    if (!raw) {
        return NULL;
    }
    uintptr_t p = (uintptr_t)raw;
    p = (p + align - 1) & ~(uintptr_t)(align - 1);
    return (void *)p;
}

/* ====================================================================== */
/*  Обнаружение и инициализация                                           */
/* ====================================================================== */

/* Найти контроллер: class 01 / subclass 06 / prog-if 01.
 * start_dev — с какого найденного номера продолжать перебор (для обхода
 * нескольких HBA: у QEMU q35 есть встроенный ICH9 и добавленный -device). */
static int ahci_find_controller(pci_device_t *out, int start_dev) {
    int seen = 0;
    for (uint16_t bus = 0; bus < 256; bus++) {
        for (uint8_t slot = 0; slot < 32; slot++) {
            uint32_t id = pci_config_read32((uint8_t)bus, slot, 0, 0x00);
            if ((id & 0xFFFF) == 0xFFFF) {
                continue;
            }

            uint8_t hdr = pci_config_read8((uint8_t)bus, slot, 0, 0x0E);
            int nfunc = (hdr & 0x80) ? 8 : 1;

            for (int f = 0; f < nfunc; f++) {
                id = pci_config_read32((uint8_t)bus, slot, (uint8_t)f, 0x00);
                if ((id & 0xFFFF) == 0xFFFF) {
                    continue;
                }

                uint32_t cc = pci_config_read32((uint8_t)bus, slot,
                                                (uint8_t)f, 0x08);
                uint8_t class_code = (uint8_t)(cc >> 24);
                uint8_t subclass   = (uint8_t)(cc >> 16);
                uint8_t prog_if    = (uint8_t)(cc >> 8);

                if (class_code != PCI_CLASS_MASS_STORAGE ||
                    subclass   != PCI_SUBCLASS_SATA ||
                    prog_if    != PCI_PROGIF_AHCI) {
                    continue;
                }

                if (seen++ < start_dev) {
                    continue;   /* этот контроллер уже пробовали */
                }

                out->bus       = (uint8_t)bus;
                out->slot      = slot;
                out->func      = (uint8_t)f;
                out->vendor_id = (uint16_t)(id & 0xFFFF);
                out->device_id = (uint16_t)(id >> 16);
                out->revision  = (uint8_t)(cc & 0xFF);
                out->prog_if   = prog_if;
                out->subclass  = subclass;
                out->class_code= class_code;
                out->irq_line  = pci_config_read8((uint8_t)bus, slot,
                                                  (uint8_t)f, 0x3C);
                for (int b = 0; b < 6; b++) {
                    out->bar[b] = pci_config_read32((uint8_t)bus, slot,
                                                    (uint8_t)f,
                                                    (uint8_t)(0x10 + b * 4));
                }
                return 0;
            }
        }
    }
    return -1;
}

/*
 * Поднять один контроллер: включить AHCI, найти порт с диском,
 * запрограммировать DMA-структуры и выполнить IDENTIFY.
 * Возвращает 0 при успехе.
 */
static int ahci_bring_up(const pci_device_t *dev) {
    uint32_t raw_bar = dev->bar[5];
    int bar_is_64 = ((raw_bar & 0x6) == 0x4) && (dev->func < 5);

    /* BAR5 — база HBA_MEM. 64-битный BAR для нашего ядра даёт 32-битную
       часть (выше 4 GiB MMIO не адресуется без пейджинга). */
    uint32_t bar5 = pci_bar_mmio_base(dev, 5);
    if (bar5 == 0) {
        print_string("    BAR5 is not MMIO");
        if (bar_is_64) print_string(" (64-bit)");
        print_string("\n");
        return -1;
    }

    pci_enable_mmio_busmaster(dev);
    g_abar = (uint8_t *)(uintptr_t)bar5;

    /* Включаем AHCI-режим. */
    mmio_wr(g_abar, HBA_GHC, mmio_rd(g_abar, HBA_GHC) | GHC_AE);

    uint32_t pi = mmio_rd(g_abar, HBA_PI);

    print_string("  - ");
    print_dec(dev->bus); print_string(":");
    print_dec(dev->slot); print_string(".");
    print_dec(dev->func);
    print_string(" VS ");
    print_hex(mmio_rd(g_abar, HBA_VS));
    print_string(" PI ");
    print_hex(pi);
    print_string("\n");

    /* Ищем порт с обычным ATA-диском; пустые пропускаем. */
    int port = -1;
    for (uint8_t i = 0; i < 32; i++) {
        if (!(pi & (1u << i))) {
            continue;
        }

        volatile uint8_t *p = g_abar + 0x100 + (uint32_t)i * 0x80;

        if (ahci_link_up(p) != 0) {
            continue;
        }
        /* ATAPI (0xEB140101) и PMP (0xC33C0101) пока не поддерживаются. */
        if (mmio_rd(p, PORT_SIG) != SIG_ATA) {
            continue;
        }

        g_port.index = i;
        g_port.regs  = p;
        port = i;
        break;
    }

    if (port < 0) {
        return -1;
    }

    print_string("  - port ");
    print_dec(port);
    print_string(": SATA disk present\n");

    /* DMA-структуры: командный лист, FIS-область, командная таблица. */
    g_port.cmd_list = (struct ahci_cmd_hdr *)ahci_alloc_aligned(
        AHCI_CMD_LIST_SIZE, 1024);
    g_port.fis_area = (uint8_t *)ahci_alloc_aligned(AHCI_FIS_SIZE, 256);
    g_port.cmd_tbl  = (struct ahci_cmd_tbl *)ahci_alloc_aligned(
        sizeof(struct ahci_cmd_tbl), 128);

    if (!g_port.cmd_list || !g_port.fis_area || !g_port.cmd_tbl) {
        print_string_color("out of memory\n", COLOR_YELLOW, COLOR_BLACK);
        return -1;
    }
    memory_set(g_port.cmd_list, 0, AHCI_CMD_LIST_SIZE);
    memory_set(g_port.fis_area, 0, AHCI_FIS_SIZE);
    memory_set(g_port.cmd_tbl, 0, sizeof(struct ahci_cmd_tbl));

    /* Таблицы программируются при остановленном порте. */
    volatile uint8_t *p = g_port.regs;
    ahci_port_stop(p);
    mmio_wr(p, PORT_CLB,  (uint32_t)(uintptr_t)g_port.cmd_list);
    mmio_wr(p, PORT_CLBU, 0);
    mmio_wr(p, PORT_FB,   (uint32_t)(uintptr_t)g_port.fis_area);
    mmio_wr(p, PORT_FBU,  0);

    g_port.cmd_list[0].ctba  = (uint32_t)(uintptr_t)g_port.cmd_tbl;
    g_port.cmd_list[0].ctbau = 0;

    if (ahci_port_start(p) != 0) {
        print_string_color("port start failed\n", COLOR_YELLOW, COLOR_BLACK);
        return -1;
    }

    if (ahci_identify(&g_port) != 0) {
        print_string_color("IDENTIFY failed\n", COLOR_YELLOW, COLOR_BLACK);
        return -1;
    }
    return 0;
}

struct block_device *ahci_init(void) {
    pci_device_t dev;

    print_string("AHCI: probing SATA controllers...\n");

    /*
     * Контроллеров AHCI может быть несколько (в QEMU q35 — встроенный
     * ICH9 и добавленный через -device). Берём первый, на котором есть
     * ATA-диск; пустые пропускаем.
     */
    for (int idx = 0; ; idx++) {
        if (ahci_find_controller(&dev, idx) != 0) {
            if (idx == 0) {
                print_string_color("AHCI: no SATA controller\n",
                                   COLOR_YELLOW, COLOR_BLACK);
            }
            return (struct block_device *)0;
        }
        if (ahci_bring_up(&dev) == 0) {
            break;
        }
    }

    g_ahci_sda.sector_count = g_port.sectors;
    g_ahci_sda.read  = ahci_read_sectors;
    g_ahci_sda.write = ahci_write_sectors;

    if (block_register(&g_ahci_sda) != 0) {
        print_string_color("register failed\n", COLOR_YELLOW, COLOR_BLACK);
        return (struct block_device *)0;
    }

    print_string("  - sda: ");
    print_dec((int)(g_port.sectors / 2048));
    print_string(" MiB (");
    print_dec((int)g_port.sectors);
    print_string(" sectors)\n");

    return &g_ahci_sda;
}
