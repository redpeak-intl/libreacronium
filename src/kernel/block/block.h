/**
 * @file block.h
 * @brief Блочный слой: абстракция над устройствами хранения.
 *
 * Файловые системы (FAT32 и будущие) работают не с «железом», а с
 * устройством блока: умеет читать/писать сектора по LBA. Конкретный
 * драйвер (ATA PIO, RAM-диск, ...) подставляет свою реализацию.
 *
 * Это и есть «не монолит»: ФС и драйвер диска знают только этот интерфейс.
 */

#ifndef KERNEL_BLOCK_H
#define KERNEL_BLOCK_H

#include <stdint.h>

/* Стандартный размер сектора. */
#define BLOCK_SECTOR_SIZE 512

/**
 * @brief Блочное устройство.
 */
struct block_device {
    const char *name;          /* имя устройства ("hda")                */
    uint32_t    sector_count;  /* число секторов                        */
    int       (*read)(struct block_device *dev, uint32_t lba,
                      uint8_t *buffer, uint32_t count);
    int       (*write)(struct block_device *dev, uint32_t lba,
                       const uint8_t *buffer, uint32_t count);
};

/**
 * @brief Инициализировать блочный слой (и, при желании, драйверы).
 */
void block_init(void);

/**
 * @brief Зарегистрировать блочное устройство в таблице.
 * @return 0 при успехе, -1 если таблица заполнена.
 */
int block_register(struct block_device *dev);

/**
 * @brief Найти устройство по имени.
 * @return Указатель на устройство или NULL.
 */
struct block_device *block_get(const char *name);

/**
 * @brief Первое зарегистрированное устройство (или NULL).
 */
struct block_device *block_first(void);

/**
 * @brief Число зарегистрированных устройств и доступ по индексу
 *        (для выбора корневого диска и обхода всех накопителей).
 */
int block_count(void);
struct block_device *block_at(int index);

/**
 * @brief Найти MBR/GPT-разделы с FAT32 на устройстве и зарегистрировать
 *        их как отдельные блочные устройства (raw->name + "p1", ...).
 */
void block_scan_partitions(struct block_device *raw);

/**
 * @brief Зарегистрировать RAM-диск поверх готового образа (например,
 *        Multiboot-модуля disk.img — корневой ФС при загрузке с USB).
 * @return устройство или NULL при ошибке.
 */
struct block_device *ramdisk_init(const char *name, const void *data, uint32_t size);

/**
 * @brief Прочитать/записать сектора через устройство.
 * @return 0 при успехе, -1 при выходе за границы устройства.
 */
int block_read(struct block_device *dev, uint32_t lba, void *buffer, uint32_t count);
int block_write(struct block_device *dev, uint32_t lba, const void *buffer, uint32_t count);

/**
 * @brief Вывести список блочных устройств.
 */
void block_dump_info(void);

#endif /* KERNEL_BLOCK_H */
