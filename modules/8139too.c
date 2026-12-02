/**
 * @file 8139too.c
 * @brief Драйвер RTL8139 (Realtek 10/100 Ethernet) — порт из Linux.
 *
 * Это первый драйвер, портированный на слой совместимости LinuxKPI
 * (source-level). Он НЕ входит в монолитное ядро, а собирается в отдельный
 * relocatable ELF (.ko) из этого единственного файла и подгружается в
 * рантайме (insmod/modprobe 8139too). Неопределённые символы (printk,
 * ioremap, PCI- и netdev-API) разрешаются из таблицы EXPORT_SYMBOL ядра.
 *
 * Отличия от оригинального rtl8139 из ядра Linux:
 *   - нет IRQ/NAPI: приём выполняется по опросу через ndo_rx_poll(),
 *     которую периодически вызывает задача netrx ядра;
 *   - DMA-адреса совпадают с виртуальными (identity mapping, нет IOMMU),
 *     поэтому буферы кольца выделяются обычным kmalloc с выравниванием 32;
 *   - упрощены MII/ethtool/PM-части — они не нужны для работы в QEMU.
 */

#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/errno.h>
#include <linux/slab.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/spinlock.h>
#include <linux/pci.h>
#include <linux/netdevice.h>
#include <linux/etherdevice.h>
#include <linux/if_ether.h>
#include <linux/skbuff.h>

/* ====================================================================== */
/*  Параметры драйвера                                                     */
/* ====================================================================== */

#define DRV_NAME         "8139too"
#define DRV_VERSION      "libreacronium"

/* Приёмное кольцо. 8K (=RX_BUF_IDX 0) + запас на выравнивание. */
#define RX_BUF_IDX       0
#define RX_BUF_LEN       (8192 << RX_BUF_IDX)
#define RX_BUF_PAD       16
#define RX_BUF_WRAP_PAD  2048
#define RX_BUF_TOT_LEN   (RX_BUF_LEN + RX_BUF_PAD + RX_BUF_WRAP_PAD)

#define NUM_TX_DESC      4
#define MAX_ETH_FRAME_SIZE 1792
#define TX_BUF_SIZE      MAX_ETH_FRAME_SIZE
#define TX_BUF_TOT_LEN   (TX_BUF_SIZE * NUM_TX_DESC)

#define TX_FIFO_THRESH   256
#define RX_FIFO_THRESH   7
#define RX_DMA_BURST     7
#define TX_DMA_BURST     6
#define TX_RETRY         8

#define RTL_MIN_IO_SIZE  0x80
#define RTL_RX_BUDGET    16

/* ====================================================================== */
/*  Регистры RTL8139                                                       */
/* ====================================================================== */

enum rtl8139_registers {
    MAC0        = 0x00,
    MAR0        = 0x08,
    TxStatus0   = 0x10,
    TxAddr0     = 0x20,
    RxBuf       = 0x30,
    ChipCmd     = 0x37,
    RxBufPtr    = 0x38,
    RxBufAddr   = 0x3A,
    IntrMask    = 0x3C,
    IntrStatus  = 0x3E,
    TxConfig    = 0x40,
    RxConfig    = 0x44,
    Timer       = 0x48,
    RxMissed    = 0x4C,
    Cfg9346     = 0x50,
    Config0     = 0x51,
    Config1     = 0x52,
    TimerInt    = 0x54,
    MediaStatus = 0x58,
    Config3     = 0x59,
    Config4     = 0x5A,
    HltClk      = 0x5B,
    MultiIntr   = 0x5C,
    TxSummary   = 0x60,
    BasicModeCtrl  = 0x62,
    BasicModeStatus = 0x64,
    NWayAdvert  = 0x66,
    NWayLPAR    = 0x68,
    NWayExpansion = 0x6A,
    FIFOTMS     = 0x70,
    CSCR        = 0x74,
    PARA78      = 0x78,
    FlashReg    = 0xD4,
    PARA7c      = 0x7c,
    Config5     = 0xD8,
};

enum ClearBitMasks {
    MultiIntrClear = 0xF000,
};

enum ChipCmdBits {
    CmdReset  = 0x10,
    CmdRxEnb  = 0x08,
    CmdTxEnb  = 0x04,
    RxBufEmpty = 0x01,
};

enum TxStatusBits {
    TxHostOwns   = 0x2000,
    TxUnderrun   = 0x4000,
    TxStatOK     = 0x8000,
    TxOutOfWindow = 0x20000000,
    TxAborted    = 0x40000000,
    TxCarrierLost = 0x80000000,
};

enum RxStatusBits {
    RxMulticast = 0x8000,
    RxPhysical  = 0x4000,
    RxBroadcast = 0x2000,
    RxBadSymbol = 0x0020,
    RxRunt      = 0x0010,
    RxTooLong   = 0x0008,
    RxCRCErr    = 0x0004,
    RxBadAlign  = 0x0002,
    RxStatusOK  = 0x0001,
};

/* Биты RxConfig. */
enum rx_mode_bits {
    AcceptErr       = 0x20,
    AcceptRunt      = 0x10,
    AcceptBroadcast = 0x08,
    AcceptMulticast = 0x04,
    AcceptMyPhys    = 0x02,
    AcceptAllPhys   = 0x01,
};

/* Биты TxConfig. */
enum tx_config_bits {
    TxIFGShift    = 24,
    TxIFG96       = (3 << TxIFGShift),
    TxLoopBack    = (1 << 18) | (1 << 17),
    TxCRC         = (1 << 16),
    TxClearAbt    = (1 << 0),
    TxDMAShift    = 8,
    TxRetryShift  = 4,
};

/* Биты RxConfig. */
enum rx_config_bits {
    RxCfgFIFOShift = 13,
    RxCfgDMAShift  = 8,
    RxCfgRcv8K     = 0,
    RxCfgRcv16K    = (1 << 11),
    RxCfgRcv32K    = (1 << 12),
    RxCfgRcv64K    = (1 << 11) | (1 << 12),
    RxNoWrap       = (1 << 7),
};

enum Cfg9346Bits {
    Cfg9346_Lock   = 0x00,
    Cfg9346_Unlock = 0xC0,
};

enum Config1Bits {
    Cfg1_PM_Enable = 0x01,
    Cfg1_VPD_Enable = 0x02,
    Cfg1_PIO       = 0x04,
    Cfg1_MMIO      = 0x08,
    SLEEP          = (1 << 1),
    PWRDN          = (1 << 0),
};

/* ====================================================================== */
/*  EEPROM (bit-bang через Cfg9346)                                        */
/* ====================================================================== */

#define EE_SHIFT_CLK  0x04
#define EE_CS         0x08
#define EE_DATA_WRITE 0x02
#define EE_DATA_READ  0x01
#define EE_ENB        (0x80 | EE_CS)
#define EE_READ_CMD   6

/* ====================================================================== */
/*  Доступ к регистрам MMIO                                                */
/* ====================================================================== */

#define RTL_R8(io, reg)   readb((const volatile void *)((const u8 *)(io) + (reg)))
#define RTL_R16(io, reg)  readw((const volatile void *)((const u8 *)(io) + (reg)))
#define RTL_R32(io, reg)  readl((const volatile void *)((const u8 *)(io) + (reg)))
#define RTL_W8(io, reg, v)  writeb((u8)(v), (volatile void *)((u8 *)(io) + (reg)))
#define RTL_W16(io, reg, v) writew((u16)(v), (volatile void *)((u8 *)(io) + (reg)))
#define RTL_W32(io, reg, v) writel((u32)(v), (volatile void *)((u8 *)(io) + (reg)))

/* ====================================================================== */
/*  Состояние драйвера                                                     */
/* ====================================================================== */

struct rtl8139_private {
    struct pci_dev *pci_dev;
    void           *mmio_addr;

    unsigned char  *rx_ring;        /* выровненное приёмное кольцо */
    unsigned char  *rx_ring_alloc;  /* исходный указатель (для kfree) */
    unsigned char  *tx_bufs;        /* выровненные Tx-буферы */
    unsigned char  *tx_bufs_alloc;
    unsigned char  *tx_buf[NUM_TX_DESC];

    unsigned int    cur_rx;
    unsigned int    cur_tx;
    unsigned int    dirty_tx;

    u32             tx_flag;
    u32             rx_config;

    spinlock_t      lock;
    unsigned char   dev_addr[ETH_ALEN];
};

/* ====================================================================== */
/*  Вспомогательные операции с кольцами                                    */
/* ====================================================================== */

static void rtl8139_chip_reset(struct rtl8139_private *tp) {
    void *io = tp->mmio_addr;
    int i;

    RTL_W8(io, ChipCmd, CmdReset);
    for (i = 1000; i > 0; i--) {
        barrier();
        if ((RTL_R8(io, ChipCmd) & CmdReset) == 0) break;
        udelay(10);
    }
}

static int rtl8139_read_eeprom(struct rtl8139_private *tp, int location,
                               int addr_len) {
    void *io = tp->mmio_addr;
    int i;
    unsigned retval = 0;
    int read_cmd = location | (EE_READ_CMD << addr_len);

    RTL_W8(io, Cfg9346, EE_ENB & ~EE_CS);
    RTL_W8(io, Cfg9346, EE_ENB);
    (void)RTL_R8(io, Cfg9346);

    /* Выдвигаем биты команды чтения. */
    for (i = 4 + addr_len; i >= 0; i--) {
        int dataval = (read_cmd & (1 << i)) ? EE_DATA_WRITE : 0;
        RTL_W8(io, Cfg9346, EE_ENB | dataval);
        (void)RTL_R8(io, Cfg9346);
        RTL_W8(io, Cfg9346, EE_ENB | dataval | EE_SHIFT_CLK);
        (void)RTL_R8(io, Cfg9346);
    }
    RTL_W8(io, Cfg9346, EE_ENB);
    (void)RTL_R8(io, Cfg9346);

    for (i = 16; i > 0; i--) {
        RTL_W8(io, Cfg9346, EE_ENB | EE_SHIFT_CLK);
        (void)RTL_R8(io, Cfg9346);
        retval = (retval << 1) | ((RTL_R8(io, Cfg9346) & EE_DATA_READ) ? 1 : 0);
        RTL_W8(io, Cfg9346, EE_ENB);
        (void)RTL_R8(io, Cfg9346);
    }

    /* Завершаем доступ к EEPROM. */
    RTL_W8(io, Cfg9346, 0);
    (void)RTL_R8(io, Cfg9346);

    return (int)retval;
}

static void rtl8139_init_ring(struct net_device *dev) {
    struct rtl8139_private *tp = netdev_priv(dev);
    int i;

    tp->cur_rx   = 0;
    tp->cur_tx   = 0;
    tp->dirty_tx = 0;

    for (i = 0; i < NUM_TX_DESC; i++) {
        tp->tx_buf[i] = tp->tx_bufs + i * TX_BUF_SIZE;
    }
}

/* Запуск/переинициализация железа. */
static void rtl8139_hw_start(struct net_device *dev) {
    struct rtl8139_private *tp = netdev_priv(dev);
    void *io = tp->mmio_addr;
    u32 i;
    u8 tmp;

    rtl8139_chip_reset(tp);

    /* Разблокируем запись Config[01234]. */
    RTL_W8(io, Cfg9346, Cfg9346_Unlock);

    /* Восстанавливаем MAC-адрес. */
    RTL_W32(io, MAC0 + 0,
            (u32)dev->dev_addr[0] | ((u32)dev->dev_addr[1] << 8) |
            ((u32)dev->dev_addr[2] << 16) | ((u32)dev->dev_addr[3] << 24));
    RTL_W16(io, MAC0 + 4,
            (u16)((u32)dev->dev_addr[4] | ((u32)dev->dev_addr[5] << 8)));

    tp->cur_rx = 0;

    /* Адрес приёмного кольца (DMA == виртуальный адрес). */
    RTL_W32(io, RxBuf, (u32)(unsigned long)tp->rx_ring);

    /* Tx/Rx нужно включить до установки порогов передачи. */
    RTL_W8(io, ChipCmd, CmdRxEnb | CmdTxEnb);

    tp->rx_config = (RX_BUF_IDX == 0 ? RxCfgRcv8K : RxCfgRcv32K) | RxNoWrap |
                    (RX_FIFO_THRESH << RxCfgFIFOShift) |
                    (RX_DMA_BURST << RxCfgDMAShift) |
                    AcceptBroadcast | AcceptMyPhys;
    RTL_W32(io, RxConfig, tp->rx_config);
    RTL_W32(io, TxConfig,
            TxIFG96 | (TX_DMA_BURST << TxDMAShift) | (TX_RETRY << TxRetryShift));

    RTL_W8(io, Cfg9346, Cfg9346_Lock);

    /* Адреса Tx-буферов. */
    for (i = 0; i < NUM_TX_DESC; i++) {
        RTL_W32(io, TxAddr0 + (i * 4), (u32)(unsigned long)tp->tx_buf[i]);
    }

    RTL_W32(io, RxMissed, 0);
    RTL_W16(io, MultiIntr, (u16)(RTL_R16(io, MultiIntr) & MultiIntrClear));

    /* Работаем по опросу — аппаратные прерывания не используем. */
    RTL_W16(io, IntrMask, 0);

    tmp = RTL_R8(io, ChipCmd);
    if ((!(tmp & CmdRxEnb)) || (!(tmp & CmdTxEnb))) {
        RTL_W8(io, ChipCmd, CmdRxEnb | CmdTxEnb);
    }
}

/* Утилизируем завершённые передачи (аналог tx_interrupt). */
static void rtl8139_tx_clean(struct rtl8139_private *tp) {
    void *io = tp->mmio_addr;

    while (tp->dirty_tx < tp->cur_tx) {
        unsigned int entry = tp->dirty_tx % NUM_TX_DESC;
        u32 status = RTL_R32(io, TxStatus0 + (entry * 4));
        if (!(status & (TxStatOK | TxUnderrun | TxAborted))) {
            break;
        }
        tp->dirty_tx++;
    }
}

/* ====================================================================== */
/*  net_device_ops                                                         */
/* ====================================================================== */

static netdev_tx_t rtl8139_start_xmit(struct sk_buff *skb, struct net_device *dev) {
    struct rtl8139_private *tp = netdev_priv(dev);
    void *io = tp->mmio_addr;
    unsigned int entry = tp->cur_tx % NUM_TX_DESC;
    unsigned int len = skb->len;
    unsigned int send_len = len;
    unsigned char *buf = tp->tx_buf[entry];
    unsigned int i;
    unsigned long flags;

    /* Нет свободного дескриптора — кадр теряется (очередь переполнена). */
    if (tp->cur_tx - tp->dirty_tx >= NUM_TX_DESC || len > TX_BUF_SIZE) {
        dev->stats.tx_dropped++;
        dev_kfree_skb(skb);
        return NETDEV_TX_OK;
    }

    /* У чипа нет auto-pad: кадр короче 60 байт дополняем нулями. */
    if (len < ETH_ZLEN) {
        for (i = 0; i < ETH_ZLEN; i++) buf[i] = 0;
        send_len = ETH_ZLEN;
    }
    for (i = 0; i < len; i++) buf[i] = skb->data[i];
    dev_kfree_skb(skb);

    spin_lock_irqsave(&tp->lock, flags);
    /* Запись в TxStatus0 запускает DMA-передачу из tx_buf[entry]. */
    wmb();
    RTL_W32(io, TxStatus0 + (entry * 4), tp->tx_flag | send_len);
    tp->cur_tx++;
    spin_unlock_irqrestore(&tp->lock, flags);

    dev->stats.tx_packets++;
    dev->stats.tx_bytes += len;
    return NETDEV_TX_OK;
}

static void rtl8139_rx_poll(struct net_device *dev) {
    struct rtl8139_private *tp = netdev_priv(dev);
    void *io = tp->mmio_addr;
    unsigned char *rx_ring = tp->rx_ring;
    unsigned int cur_rx = tp->cur_rx;
    int received = 0;

    if (!rx_ring) return;

    rtl8139_tx_clean(tp);

    while (received < RTL_RX_BUDGET && (RTL_R8(io, ChipCmd) & RxBufEmpty) == 0) {
        u32 ring_offset = cur_rx % RX_BUF_LEN;
        u32 rx_status;
        unsigned int rx_size, pkt_size;
        struct sk_buff *skb;
        unsigned int i;

        rmb();
        rx_status = *(u32 *)(rx_ring + ring_offset);
        rx_size   = rx_status >> 16;
        pkt_size  = (rx_size >= 4) ? (rx_size - 4) : 0;

        /* Ошибка/мусор в кольце — перезапускаем приём. */
        if (rx_size > (MAX_ETH_FRAME_SIZE + 4) || rx_size < 8 ||
            !(rx_status & RxStatusOK)) {
            dev->stats.rx_errors++;
            rtl8139_hw_start(dev);
            return;
        }

        skb = alloc_skb(pkt_size ? pkt_size : 1, GFP_ATOMIC);
        if (skb) {
            unsigned char *d = skb->data;
            for (i = 0; i < pkt_size; i++) {
                d[i] = rx_ring[ring_offset + 4 + i];
            }
            skb->len  = pkt_size;
            skb->tail = skb->data + pkt_size;
            skb->dev  = dev;

            dev->stats.rx_packets++;
            dev->stats.rx_bytes += pkt_size;
            netif_rx(skb);
        } else {
            dev->stats.rx_dropped++;
        }

        /* Продвигаем указатель кольца (с учётом 4-байтного статуса). */
        cur_rx = (cur_rx + rx_size + 4 + 3) & ~3u;
        RTL_W16(io, RxBufPtr, (u16)(cur_rx - 16));
        received++;
    }

    tp->cur_rx = cur_rx;
}

static int rtl8139_open(struct net_device *dev) {
    struct rtl8139_private *tp = netdev_priv(dev);

    tp->rx_ring_alloc = (unsigned char *)kmalloc(RX_BUF_TOT_LEN + 32);
    tp->tx_bufs_alloc = (unsigned char *)kmalloc(TX_BUF_TOT_LEN + 32);
    if (!tp->rx_ring_alloc || !tp->tx_bufs_alloc) {
        pr_err(DRV_NAME ": не удалось выделить буферы кольца\n");
        return -ENOMEM;
    }

    /* Кольца должны быть выровнены на 32 байта (требование RTL8139). */
    tp->rx_ring = (unsigned char *)(((unsigned long)tp->rx_ring_alloc + 31) & ~31UL);
    tp->tx_bufs = (unsigned char *)(((unsigned long)tp->tx_bufs_alloc + 31) & ~31UL);

    rtl8139_init_ring(dev);
    rtl8139_hw_start(dev);

    pr_info(DRV_NAME ": %s запущен, MMIO %08lx IRQ %d\n",
            dev->name, (unsigned long)dev->base_addr, dev->irq);
    return 0;
}

static int rtl8139_stop(struct net_device *dev) {
    struct rtl8139_private *tp = netdev_priv(dev);
    void *io = tp->mmio_addr;

    RTL_W8(io, ChipCmd, 0);
    RTL_W16(io, IntrMask, 0);

    if (tp->rx_ring_alloc) {
        kfree(tp->rx_ring_alloc);
        tp->rx_ring_alloc = NULL;
        tp->rx_ring = NULL;
    }
    if (tp->tx_bufs_alloc) {
        kfree(tp->tx_bufs_alloc);
        tp->tx_bufs_alloc = NULL;
        tp->tx_bufs = NULL;
    }
    return 0;
}

static const struct net_device_ops rtl8139_netdev_ops = {
    .ndo_open       = rtl8139_open,
    .ndo_stop       = rtl8139_stop,
    .ndo_start_xmit = rtl8139_start_xmit,
    .ndo_rx_poll    = rtl8139_rx_poll,
};

/* ====================================================================== */
/*  PCI                                                                    */
/* ====================================================================== */

static const struct pci_device_id rtl8139_pci_tbl[] = {
    { PCI_DEVICE(0x10ec, 0x8139) },
    { PCI_DEVICE(0x10ec, 0x8129) },
    { 0 }
};

static int rtl8139_probe(struct pci_dev *pdev, const struct pci_device_id *id) {
    struct net_device *dev;
    struct rtl8139_private *tp;
    void *io;
    unsigned long mmio_start, mmio_len;
    int bar = -1;
    int rc, i, addr_len;

    (void)id;

    rc = pci_enable_device(pdev);
    if (rc) {
        return rc;
    }
    pci_set_master(pdev);

    /* Ищем MMIO-BAR (в QEMU у rtl8139 это BAR1). */
    for (i = 0; i < 6; i++) {
        if (pci_resource_len(pdev, i) &&
            (pci_resource_flags(pdev, i) & IORESOURCE_MEM)) {
            bar = i;
            break;
        }
    }
    if (bar < 0 || pci_resource_len(pdev, bar) < RTL_MIN_IO_SIZE) {
        pr_err(DRV_NAME ": не найден MMIO-регион\n");
        return -ENODEV;
    }

    mmio_start = pci_resource_start(pdev, bar);
    mmio_len   = pci_resource_len(pdev, bar);
    io = ioremap(mmio_start, mmio_len);
    if (!io) {
        pr_err(DRV_NAME ": ioremap() не удался\n");
        return -ENOMEM;
    }

    dev = alloc_etherdev(sizeof(struct rtl8139_private));
    if (!dev) {
        iounmap(io);
        return -ENOMEM;
    }

    tp = netdev_priv(dev);
    tp->pci_dev   = pdev;
    tp->mmio_addr = io;
    spin_lock_init(&tp->lock);
    tp->tx_flag = (TX_FIFO_THRESH << 11) & 0x003f0000;

    /* Имя интерфейса ядра (без printf). */
    dev->name[0] = 'r'; dev->name[1] = 'k'; dev->name[2] = '0'; dev->name[3] = '\0';
    dev->base_addr = mmio_start;
    dev->irq       = pdev->irq;

    /* Выводим чип из спящего режима и сбрасываем. */
    RTL_W8(io, HltClk, 'R');
    rtl8139_chip_reset(tp);

    /* Читаем MAC из EEPROM (как это делает оригинальный драйвер). */
    addr_len = (rtl8139_read_eeprom(tp, 0, 8) == 0x8129) ? 8 : 6;
    for (i = 0; i < 3; i++) {
        u16 w = (u16)rtl8139_read_eeprom(tp, i + 7, addr_len);
        dev->dev_addr[i * 2]     = (unsigned char)(w & 0xff);
        dev->dev_addr[i * 2 + 1] = (unsigned char)(w >> 8);
    }

    dev->netdev_ops = &rtl8139_netdev_ops;

    rc = register_netdev(dev);
    if (rc) {
        pr_err(DRV_NAME ": register_netdev() не удался\n");
        free_netdev(dev);
        iounmap(io);
        return rc;
    }

    pci_set_drvdata(pdev, dev);
    pr_info(DRV_NAME ": RTL8139 обнаружен по адресу %02x:%02x.%x\n",
            pdev->bus, pdev->slot, pdev->func);
    return 0;
}

static void rtl8139_remove(struct pci_dev *pdev) {
    struct net_device *dev = (struct net_device *)pci_get_drvdata(pdev);
    struct rtl8139_private *tp;

    if (!dev) return;

    tp = netdev_priv(dev);
    unregister_netdev(dev);
    if (tp->mmio_addr) {
        iounmap(tp->mmio_addr);
        tp->mmio_addr = NULL;
    }
    free_netdev(dev);
    pci_disable_device(pdev);
}

static struct pci_driver rtl8139_pci_driver = {
    .name     = DRV_NAME,
    .id_table = rtl8139_pci_tbl,
    .probe    = rtl8139_probe,
    .remove   = rtl8139_remove,
};

/* ====================================================================== */
/*  Точки входа модуля                                                     */
/* ====================================================================== */

static int rtl8139_init(void) {
    int rc = pci_register_driver(&rtl8139_pci_driver);
    if (rc) {
        pr_info(DRV_NAME ": RTL8139 не найден на шине PCI\n");
    }
    return 0;
}

static void rtl8139_exit(void) {
    pci_unregister_driver(&rtl8139_pci_driver);
    pr_info(DRV_NAME ": драйвер выгружен\n");
}

module_init(rtl8139_init);
module_exit(rtl8139_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("LibreAcronium");
MODULE_DESCRIPTION("Realtek RTL8139 Fast Ethernet driver (LinuxKPI port)");
MODULE_VERSION(DRV_VERSION);
