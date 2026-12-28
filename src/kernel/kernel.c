/**
 * @file kernel.c
 * @brief Главный файл ядра - точка входа в систему
 */

 #include "acronium.h"
 #include "video/video.h"
 #include "idt/idt.h"
 #include "drivers/keyboard.h"
 #include "drivers/pit.h"
 #include "memory/memory.h"
 #include "console.h"
 #include "shell.h"
 #include "module/module.h"
 #include "block/block.h"
 #include "block/ata.h"
 #include "block/ahci.h"
 #include "fs/vfs.h"
 #include "fs/fat32.h"
 #include "sched/sched.h"
 #include "net/net.h"
#include "net/wifi/wpa.h"
 #include "serial.h"
 #include "gfx/gfx.h"
 #include "drivers/usb_hid.h"
 #include "proc/proc.h"
 #include <stdarg.h>
 #include <stdbool.h>
 
 void kernel_panic(const char* msg);
 
 /* Внешние символы для определения размера ядра */
 extern uint32_t _kernel_start;
 extern uint32_t _kernel_end;
 
 /**
  * @brief Точка входа в ядро операционной системы
  */
 void kmain(uint32_t magic, uint32_t mbi_addr) 
 {
     /* Последовательный порт — самый ранний канал вывода (QEMU: -serial file). */
     serial_init();

     /* Экран очищается один раз в самом начале. Раньше clear_screen() стоял
        после части инициализаций и стирал их сообщения — теперь весь журнал
        загрузки остаётся на экране. */
     /* В графическом режиме текст пишется в теневой буфер. */
     int gfx = gfx_init(magic, mbi_addr);

     clear_screen();

     /* Кириллица в знакогенераторе VGA (CP866, байты 0x80..0xFF). */
     if (!gfx) vga_load_cyrillic_font();

     idt_init();         // Настройка таблицы прерываний
     keyboard_init();    // Инициализация драйвера клавиатуры
     pit_init();         // Инициализация системного таймера
     
     /* Инициализация менеджера памяти */
     /* Модули загрузчика (программы) лежат после ядра — не затирать их. */
     uint32_t boot_end = proc_scan_modules(magic, mbi_addr,
                                           (uint32_t)(uintptr_t)&_kernel_end);
     pmm_init(boot_end, magic, mbi_addr);
     
     /* Инициализация кучи ядра (начинаем после ядра) */
     uint32_t heap_start = align_up(boot_end + 1024 * 1024, PAGE_SIZE); /* 1MB после ядра */
     uint32_t heap_size = 4 * 1024 * 1024; /* 4MB для кучи (сеть lwip + стеки задач) */
     heap_init(heap_start, heap_size);

     /* Вывод информации о ядре */
     const char *kernel_name = "\nLibreAcronium\n";
     const char *kernel_ver  = "version " AC_VERSION "\n";
     const char *kernel_msg = "(c) 2026 REDPEAK Software\n";

     // Название ядра с цветовым оформлением
     print_string_color(kernel_name, COLOR_GREEN, COLOR_RED);
     // Версия ядра
     print_string_color(kernel_ver, COLOR_WHITE, COLOR_BLACK);
     // Информация о копирайте
     print_string(kernel_msg);

     /* Инициализация подсистемы загружаемых модулей */
     module_subsystem_init();

     /* Блочный слой и файловые системы.
        AHCI (SATA) пробуем первым: если найден sda, он становится корневым
        диском; ATA PIO (hda) остаётся для эмуляции legacy IDE. */
     block_init();
     struct block_device *rootdev = ahci_init();
     if (!rootdev) {
         rootdev = ata_init();
     }
     /* USB Mass Storage: флешка может быть единственным накопителем. */
     usb_init();
     /* Разделы MBR/GPT: флешки и диски обычно размечены таблицей разделов. */
     {
         int raw_count = block_count();
         for (int i = 0; i < raw_count; i++)
             block_scan_partitions(block_at(i));
     }
     vfs_init();
     struct vfs_fs *rootfs = rootdev ? fat32_mount(rootdev) : 0;
     if (!rootfs) {
         for (int i = 0; i < block_count(); i++) {
             struct block_device *d = block_at(i);
             if (!d || d == rootdev) continue;
             rootfs = fat32_mount(d);
             if (rootfs) break;
         }
     }
     if (rootfs) {
         vfs_mount("/", rootfs);
     }

 
     /* Запуск тестов менеджера памяти */
     //run_memory_tests();
 
     /* Запуск тестов системного таймера */
     //run_timer_tests();

     /* Подсистема задач (потоков ядра). Инициализируется до сети, т.к. lwip
        в режиме NO_SYS=0 создаёт поток tcpip_thread через планировщик. */
     sched_init();

     /* Сеть: драйвер e1000, стек lwip, DHCP и задача опроса приёмного кольца. */
     net_init();

     /* Самопроверка мини-WPA2-PSK (PMK/PTK/EAPOL/CCMP). */
     wpa_selftest();

     /* Включаем вытесняющую многозадачность (стартуют tcpip_thread и netrx). */
     if (gfx) gfx_start();
     usb_hid_start();
     if (gfx) proc_init();
     sched_start();
     if (gfx) proc_run("zserver");

 
     /**
      * @brief Основной цикл ядра с временным псевдо-терминалом
      * 
      * @note Временный псевдо-терминал доступен ТОЛЬКО в режиме разработки (DevTest)
      *       и будет удален в финальной версии. В production-среде терминальный ввод/вывод
      *       будет доступен исключительно из userspace через системные вызовы.
      */
     while(true) {
         /* Временное приглашение командной строки */
         console_prompt();
         
         /**
          * @dev Временная функция чтения ввода (только для DevTest)
          * 
          * @note В production-реализации:
          * - Ввод будет обрабатываться через механизм прерываний
          * - Буферизация будет осуществляться в пространстве пользователя
          * - Доступ к терминалу будет через стандартные дескрипторы (stdin/stdout)
          */
         char* user_input = console_readline(128);
 
         if (user_input) {
             /* Обработка команды в shell */
             shell_execute(user_input);
 
             /* Освобождаем память, выделенную для ввода */
             kfree(user_input);
         } else {
             /* Если не удалось выделить память, ждем немного */
             pit_sleep_ms(100);
         }
         
         /* Используем hlt для экономии энергии, когда ядру нечего делать */
         /* В будущем здесь будет планировщик задач */
         __asm__ volatile("hlt");
     }
     
     /* Ядро никогда не должно достигать этой точки */
     __builtin_unreachable();
 }
 
 /**
  * @brief Аварийное завершение работы ядра (kernel panic)
  * @param msg Строка с причиной паники
  */
 void kernel_panic(const char* msg) {
     clear_screen();
     disable_cursor();
     print_string_color("KERNEL PANIC!\n", COLOR_WHITE, COLOR_RED);
     print_string_color(msg, COLOR_BLACK, COLOR_WHITE);
     while (1) {
         __asm__ volatile ("cli; hlt");
     }
 }
