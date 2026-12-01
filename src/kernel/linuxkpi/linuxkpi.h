/**
 * @file linuxkpi.h
 * @brief Публичный (ядро-сторонний) API слоя совместимости LinuxKPI.
 *
 * Заголовки <linux/...> этого слоя используются и ядром (для реализации шима),
 * и перекомпилируемыми драйверами-модулями — благодаря этому layout структур
 * совпадает и бинарная совместимость с ядром Linux не требуется.
 *
 * Здесь объявлены только те функции, которые вызывает само ядро (net.c).
 */

#ifndef KERNEL_LINUXKPI_H
#define KERNEL_LINUXKPI_H

/**
 * @brief Опрос всех KPI-сетевых устройств (вызывается из задачи netrx).
 */
void kpi_net_poll(void);

/**
 * @brief Вывести состояние зарегистрированных KPI-интерфейсов (ifconfig/netstat).
 */
void kpi_net_dump(void);

/**
 * @brief Число зарегистрированных KPI-сетевых устройств.
 */
int kpi_net_count(void);

#endif /* KERNEL_LINUXKPI_H */
