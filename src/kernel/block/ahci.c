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
#include "../gfx/gfx.h"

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
    struct block_device  bd;         /* первым: по dev находим порт */
    uint8_t              index;
    volatile uint8_t    *regs;       /* Abar + 0x100 + index * 0x80    */
    struct ahci_cmd_hdr *cmd_list;   /* выровнен на 1 KiB              */
    uint8_t             *fis_area;   /* 256 байт, выровнен на 256      */
    struct ahci_cmd_tbl *cmd_tbl;    /* выровнен на 128                */
    uint16_t             identify[256];
    uint32_t             sectors;
};

static uint8_t            *g_abar;
#define AHCI_MAX_DISKS 4
static struct ahci_port    g_ports[AHCI_MAX_DISKS];
static int                 g_disks;
static int                 g_booting;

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

static uint64_t rdtsc(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

/* Ждать (reg & mask) == want не меньше ms миллисекунд (считая CPU до 4 ГГц). */
static int ahci_wait(volatile uint8_t *base, uint32_t off, uint32_t mask,
                     uint32_t want, uint32_t ms) {
    uint64_t end = rdtsc() + (uint64_t)ms * 4000000u;
    do {
        if ((mmio_rd(base, off) & mask) == want) return 0;
        __asm__ volatile("pause");
    } while (rdtsc() < end);
    return (mmio_rd(base, off) & mask) == want ? 0 : -1;
}

/* Строка на экран сразу: если дальше зависнет, будет видно, где именно. */
static void ahci_log(const char *what, uint32_t value) {
    print_string("    ahci: ");
    print_string(what);
    print_string(" ");
    print_hex(value);
    print_string("\n");
    if (g_booting) gfx_flush();
}

static int ahci_wait_idle(volatile uint8_t *p) {
    return ahci_wait(p, PORT_TFD, TFD_BSY | TFD_DRQ, 0, 10000);
}

/* Остановить порт: ST=0, FRE=0, дождаться CR=0/FR=0. */
static void ahci_port_stop(volatile uint8_t *p) {
    mmio_wr(p, PORT_CMD, mmio_rd(p, PORT_CMD) & ~CMD_ST);
    ahci_wait(p, PORT_CMD, CMD_CR, 0, 500);
    mmio_wr(p, PORT_CMD, mmio_rd(p, PORT_CMD) & ~CMD_FRE);
    ahci_wait(p, PORT_CMD, CMD_FR, 0, 500);
}

/*
 * Дождаться диска. CLB/FB уже запрограммированы, порт остановлен.
 * Приём FIS (FRE) включается ДО сброса: иначе ответ диска с сигнатурой
 * и статусом некуда принять, и PxTFD/PxSIG не обновятся.
 */
static int ahci_link_up(volatile uint8_t *p) {
    mmio_wr(p, PORT_CMD, mmio_rd(p, PORT_CMD) | CMD_SUD | (1u << 2) | CMD_FRE);
    int linked = !ahci_wait(p, PORT_SSTS, SSTS_DET_MASK, SSTS_DET_PRESENT, 200);
    mmio_wr(p, PORT_SERR, 0xFFFFFFFFu);
    if (linked && !ahci_wait(p, PORT_TFD, TFD_BSY | TFD_DRQ, 0, 1000) &&
        mmio_rd(p, PORT_SIG) != 0xFFFFFFFFu)
        return 0;
    if (!linked && (mmio_rd(p, PORT_SSTS) & SSTS_DET_MASK) == 0)
        return -1;   /* порт пуст */

    ahci_log("COMRESET, SSTS", mmio_rd(p, PORT_SSTS));
    mmio_wr(p, PORT_SCTL, (mmio_rd(p, PORT_SCTL) & ~0xFu) | 1u);
    uint64_t end = rdtsc() + 10000000u;              /* не меньше 2 мс */
    while (rdtsc() < end) { }
    mmio_wr(p, PORT_SCTL, mmio_rd(p, PORT_SCTL) & ~0xFu);
    if (ahci_wait(p, PORT_SSTS, SSTS_DET_MASK, SSTS_DET_PRESENT, 1000)) {
        ahci_log("no link, SSTS", mmio_rd(p, PORT_SSTS));
        return -1;
    }
    mmio_wr(p, PORT_SERR, 0xFFFFFFFFu);
    if (ahci_wait_idle(p)) {                         /* раскрутка диска */
        ahci_log("disk stays busy, TFD", mmio_rd(p, PORT_TFD));
        return -1;
    }
    return 0;
}

/* Запустить порт: ST=1, FRE=1, дождаться CR=1/FR=1.
   PxCI только для чтения-и-записи по битам слотов: писать туда маску
   «все единицы» нельзя — QEMU такие биты не сбрасывает (они висят). */
static int ahci_port_start(volatile uint8_t *p) {
    mmio_wr(p, PORT_IE, 0);             /* работаем опросом */
    mmio_wr(p, PORT_SERR, 0xFFFFFFFFu);
    mmio_wr(p, PORT_IS, 0xFFFFFFFFu);
    mmio_wr(p, PORT_CMD, mmio_rd(p, PORT_CMD) | CMD_FRE);
    mmio_wr(p, PORT_CMD, mmio_rd(p, PORT_CMD) | CMD_ST);
    return ahci_wait(p, PORT_CMD, CMD_CR, CMD_CR, 500);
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

    /* Ждём завершения или ошибки: при ошибке бит CI сам не сбросится. */
    uint64_t end = rdtsc() + 10000ull * 4000000u;
    while ((mmio_rd(p, PORT_CI) & 1u) &&
           !(mmio_rd(p, PORT_IS) & (IS_TFES | IS_HBFS | IS_HBDS | IS_IFS))) {
        if (rdtsc() > end) {
            ahci_log("command timeout, TFD", mmio_rd(p, PORT_TFD));
            ahci_port_stop(p);
            ahci_port_start(p);
            return -1;
        }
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
        ahci_port_stop(p);          /* иначе порт не примет следующую команду */
        ahci_port_start(p);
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
    struct ahci_port *ap = (struct ahci_port *)dev;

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
    struct ahci_port *ap = (struct ahci_port *)dev;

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

/* DMA-структуры, связь и IDENTIFY одного порта; при успехе диск регистрируется. */
static void ahci_setup(uint8_t index) {
    static const char *const names[AHCI_MAX_DISKS] = { "sda", "sdb", "sdc", "sdd" };
    struct ahci_port *ap = &g_ports[g_disks];
    volatile uint8_t *p = g_abar + 0x100 + (uint32_t)index * 0x80;
    ap->index = index;
    ap->regs  = p;
    if (!(mmio_rd(p, PORT_SSTS) & SSTS_DET_MASK) && !(mmio_rd(g_abar, 0) & (1u << 27)))
        return;                               /* пусто и без поочерёдной раскрутки */

    ahci_port_stop(p);
    if (!ap->cmd_list) {
        ap->cmd_list = (struct ahci_cmd_hdr *)ahci_alloc_aligned(AHCI_CMD_LIST_SIZE, 1024);
        ap->fis_area = (uint8_t *)ahci_alloc_aligned(AHCI_FIS_SIZE, 256);
        ap->cmd_tbl  = (struct ahci_cmd_tbl *)ahci_alloc_aligned(sizeof(struct ahci_cmd_tbl), 128);
    }
    if (!ap->cmd_list || !ap->fis_area || !ap->cmd_tbl) return;
    memory_set(ap->cmd_list, 0, AHCI_CMD_LIST_SIZE);
    memory_set(ap->fis_area, 0, AHCI_FIS_SIZE);
    memory_set(ap->cmd_tbl, 0, sizeof(struct ahci_cmd_tbl));
    mmio_wr(p, PORT_CLB,  (uint32_t)(uintptr_t)ap->cmd_list);
    mmio_wr(p, PORT_CLBU, 0);
    mmio_wr(p, PORT_FB,   (uint32_t)(uintptr_t)ap->fis_area);
    mmio_wr(p, PORT_FBU,  0);
    ap->cmd_list[0].ctba  = (uint32_t)(uintptr_t)ap->cmd_tbl;
    ap->cmd_list[0].ctbau = 0;

    if (ahci_link_up(p) != 0) return;
    ahci_log("port", index);
    ahci_log("signature", mmio_rd(p, PORT_SIG));
    if (mmio_rd(p, PORT_SIG) != SIG_ATA) return;          /* ATAPI, PMP */
    if (ahci_port_start(p) != 0) { ahci_log("port start failed, CMD", mmio_rd(p, PORT_CMD)); return; }
    if (ahci_identify(ap) != 0) { ahci_log("IDENTIFY failed, TFD", mmio_rd(p, PORT_TFD)); return; }

    ap->bd.name = names[g_disks];
    ap->bd.sector_count = ap->sectors;
    ap->bd.read  = ahci_read_sectors;
    ap->bd.write = ahci_write_sectors;
    if (block_register(&ap->bd) != 0) return;
    g_disks++;
    print_string("  - ");
    print_string(ap->bd.name);
    print_string(": ");
    print_dec((int)(ap->sectors / 2048));
    print_string(" MiB\n");
    gfx_flush();
}

static void ahci_bring_up(const pci_device_t *dev) {
    uint32_t bar5 = pci_bar_mmio_base(dev, 5);
    if (bar5 == 0) { print_string("    BAR5 is not MMIO\n"); return; }
    pci_enable_mmio_busmaster(dev);
    g_abar = (uint8_t *)(uintptr_t)bar5;
    mmio_wr(g_abar, HBA_GHC, mmio_rd(g_abar, HBA_GHC) | GHC_AE);

    /* Забрать контроллер у BIOS (CAP2.BOH -> BOHC). */
    if (mmio_rd(g_abar, 0x24) & 1u) {
        mmio_wr(g_abar, 0x28, mmio_rd(g_abar, 0x28) | 2u);
        if (ahci_wait(g_abar, 0x28, 1u, 0, 2000)) ahci_log("BIOS keeps HBA, BOHC", mmio_rd(g_abar, 0x28));
    }

    uint32_t pi = mmio_rd(g_abar, HBA_PI);
    ahci_log("ports mask", pi);
    for (uint8_t i = 0; i < 32 && g_disks < AHCI_MAX_DISKS; i++)
        if (pi & (1u << i)) ahci_setup(i);
}

struct block_device *ahci_init(void) {
    pci_device_t dev;

    print_string("AHCI: probing SATA controllers...\n");
    g_disks = 0;
    g_booting = 1;
    int idx = 0;
    for (; ahci_find_controller(&dev, idx) == 0; idx++)
        ahci_bring_up(&dev);
    if (!idx)
        print_string_color("AHCI: no SATA controller (BIOS SATA mode not AHCI?)\n",
                           COLOR_YELLOW, COLOR_BLACK);
    gfx_flush();
    g_booting = 0;
    return g_disks ? &g_ports[0].bd : (struct block_device *)0;
}
