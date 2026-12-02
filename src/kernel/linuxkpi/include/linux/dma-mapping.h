/**
 * @file linux/dma-mapping.h
 * @brief DMA-хелперы LinuxKPI.
 *
 * В нашем ядре нет IOMMU и нет трансляции адресов, поэтому «DMA-адрес»
 * совпадает с виртуальным (== физическим) адресом буфера. Функции отображения
 * — no-op, возвращают тот же указатель.
 */

#ifndef _LINUXKPI_LINUX_DMA_MAPPING_H
#define _LINUXKPI_LINUX_DMA_MAPPING_H

#include <linux/types.h>

struct device;

#define DMA_BIDIRECTIONAL 0
#define DMA_TO_DEVICE     1
#define DMA_FROM_DEVICE   2
#define DMA_NONE          3

static inline dma_addr_t dma_map_single(struct device *dev, void *ptr,
                                        size_t size, int dir) {
    (void)dev; (void)size; (void)dir;
    return (dma_addr_t)(unsigned long)ptr;
}

static inline void dma_unmap_single(struct device *dev, dma_addr_t addr,
                                    size_t size, int dir) {
    (void)dev; (void)addr; (void)size; (void)dir;
}

static inline void dma_sync_single_for_cpu(struct device *dev, dma_addr_t addr,
                                           size_t size, int dir) {
    (void)dev; (void)addr; (void)size; (void)dir;
}

static inline void dma_sync_single_for_device(struct device *dev, dma_addr_t addr,
                                              size_t size, int dir) {
    (void)dev; (void)addr; (void)size; (void)dir;
}

#endif /* _LINUXKPI_LINUX_DMA_MAPPING_H */
