/**
 * @file exports.c
 * @brief Экспорт символов ядра для загружаемых модулей.
 *
 * Каждая строка EXPORT_SYMBOL добавляет символ в таблицу .ksymtab,
 * по которой загрузчик разрешает неопределённые ссылки модулей.
 * Это позволяет модулю вызывать функции ядра, не слинкованные с ним
 * статически (ядро и модуль соединяются во время загрузки модуля).
 */

#include "module.h"

/* Прототипы функций ядра, которые мы хотим предоставить модулям. */
extern void     print_string(const char *str);
extern void     print_string_color(const char *str, unsigned char fg, unsigned char bg);
extern void     console_print(const char *str);
extern void     console_println(const char *str);
extern void    *kmalloc(size_t size);
extern void     kfree(void *ptr);
extern void    *krealloc(void *ptr, size_t size);
extern uint32_t pmm_alloc_page(void);
extern void     pmm_free_page(uint32_t page_addr);
extern void     pit_sleep_ms(uint32_t ms);
extern void     kernel_panic(const char *msg);

/* Символы слоя совместимости LinuxKPI (реализация в linuxkpi/linuxkpi.c).
 * Их используют драйверы, перекомпилированные под наше ядро. */
extern int      printk(const char *fmt, ...);                        /* kernel.h   */
extern void    *kzalloc(size_t size, uint32_t flags);                /* slab.h     */
extern void    *ioremap(unsigned long phys, unsigned long size);     /* io.h       */
extern void     iounmap(void *addr);                                 /* io.h       */
extern void     udelay(unsigned long usecs);                         /* delay.h    */
extern void     mdelay(unsigned long msecs);                         /* delay.h    */
extern void     msleep(unsigned int msecs);                          /* delay.h    */
extern struct sk_buff  *alloc_skb(unsigned int size, uint32_t gfp);   /* skbuff.h   */
extern void     dev_kfree_skb(struct sk_buff *skb);                  /* skbuff.h   */
extern int      pci_register_driver(struct pci_driver *drv);         /* pci.h      */
extern void     pci_unregister_driver(struct pci_driver *drv);       /* pci.h      */
extern int      pci_enable_device(struct pci_dev *dev);              /* pci.h      */
extern void     pci_disable_device(struct pci_dev *dev);             /* pci.h      */
extern void     pci_set_master(struct pci_dev *dev);                 /* pci.h      */
extern struct net_device *alloc_etherdev(int sizeof_priv);           /* netdevice.h*/
extern void     free_netdev(struct net_device *dev);                 /* netdevice.h*/
extern int      register_netdev(struct net_device *dev);             /* netdevice.h*/
extern void     unregister_netdev(struct net_device *dev);           /* netdevice.h*/
extern int      netif_rx(struct sk_buff *skb);                       /* netdevice.h*/

/* Экспортируем их модулям. */
EXPORT_SYMBOL(print_string);
EXPORT_SYMBOL(print_string_color);
EXPORT_SYMBOL(console_print);
EXPORT_SYMBOL(console_println);
EXPORT_SYMBOL(kmalloc);
EXPORT_SYMBOL(kfree);
EXPORT_SYMBOL(krealloc);
EXPORT_SYMBOL(pmm_alloc_page);
EXPORT_SYMBOL(pmm_free_page);
EXPORT_SYMBOL(pit_sleep_ms);
EXPORT_SYMBOL(kernel_panic);

/* LinuxKPI. */
EXPORT_SYMBOL(printk);
EXPORT_SYMBOL(kzalloc);
EXPORT_SYMBOL(ioremap);
EXPORT_SYMBOL(iounmap);
EXPORT_SYMBOL(udelay);
EXPORT_SYMBOL(mdelay);
EXPORT_SYMBOL(msleep);
EXPORT_SYMBOL(alloc_skb);
EXPORT_SYMBOL(dev_kfree_skb);
EXPORT_SYMBOL(pci_register_driver);
EXPORT_SYMBOL(pci_unregister_driver);
EXPORT_SYMBOL(pci_enable_device);
EXPORT_SYMBOL(pci_disable_device);
EXPORT_SYMBOL(pci_set_master);
EXPORT_SYMBOL(alloc_etherdev);
EXPORT_SYMBOL(free_netdev);
EXPORT_SYMBOL(register_netdev);
EXPORT_SYMBOL(unregister_netdev);
EXPORT_SYMBOL(netif_rx);
