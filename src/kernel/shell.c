/**
 * @file shell.c
 * @brief Простейший командный интерпретатор ядра libreacronium.
 */

#include "fs/devfs.h"
#include "drivers/acpi.h"
#include "drivers/cputemp.h"
#include "drivers/hda.h"
#include "shell.h"
#include "gfx/i915.h"
#include "console.h"
#include "video/video.h"
#include "memory/memory.h"
#include "drivers/pit.h"
#include "drivers/pci.h"
#include "idt/idt.h"
#include "klog.h"
#include "module/module.h"
#include "fs/vfs.h"
#include "sched/sched.h"
#include "proc/proc.h"
#include "net/net.h"
#include "net/wifi/wpa.h"
#include "drivers/usb_hid.h"
#include "block/block.h"

/* kernel_panic определён в kernel.c */
void kernel_panic(const char* msg);

/* Локальные утилиты работы со строками (без стандартной библиотеки) */
static int str_len(const char *s) {
    int n = 0;
    if (!s) return 0;
    while (s[n] != '\0') n++;
    return n;
}

static int str_eq(const char *a, const char *b) {
    int i = 0;
    if (!a || !b) return 0;
    while (a[i] != '\0' && b[i] != '\0') {
        if (a[i] != b[i]) return 0;
        i++;
    }
    return a[i] == '\0' && b[i] == '\0';
}

static const char* str_skip_spaces(const char *s) {
    if (!s) return s;
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    return s;
}

/**
 * @brief Проверить, начинается ли команда с отдельного слова `verb`.
 *
 * Если да — записать в *arg указатель на остаток строки (аргумент).
 * Позволяет разбирать команды вида "insmod hello".
 */
static int parse_cmd(const char *cmd, const char *verb, const char **arg) {
    int i = 0;
    while (verb[i] != '\0') {
        if (cmd[i] != verb[i]) return 0;
        i++;
    }
    if (cmd[i] != '\0' && cmd[i] != ' ' && cmd[i] != '\t') return 0;
    *arg = str_skip_spaces(cmd + i);
    return 1;
}

/**
 * @brief Разбить аргумент на первый токен и остаток строки.
 *
 * Копирует первый токен (до пробела) в tok, возвращает указатель на
 * остаток (без ведущих пробелов). Нужно для "write FILE TEXT".
 */
static const char* split_token(const char *arg, char *tok, int tokmax) {
    const char *p = str_skip_spaces(arg);
    int i = 0;
    while (p[i] != '\0' && p[i] != ' ' && p[i] != '\t') {
        if (i < tokmax - 1) tok[i] = p[i];
        i++;
    }
    tok[i < tokmax ? i : tokmax - 1] = '\0';
    return str_skip_spaces(p + i);
}

/* Разобрать беззнаковое десятичное число (для "ping IP COUNT"). */
static uint32_t parse_u32(const char *s, uint32_t dflt) {
    uint32_t v = 0;
    int any = 0;
    if (!s) return dflt;
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (uint32_t)(*s - '0');
        s++;
        any = 1;
    }
    return any ? v : dflt;
}

/* Вывести младший байт как две шестнадцатеричные цифры (для hexdump). */
static void print_hex_byte(uint8_t b) {
    const char *hex = "0123456789abcdef";
    char s[3];
    s[0] = hex[(b >> 4) & 0xF];
    s[1] = hex[b & 0xF];
    s[2] = '\0';
    console_print(s);
}

/* Вывести 32-битное значение как 8 шестнадцатеричных цифр (адрес в hexdump). */
static void print_hex32(uint32_t v) {
    print_hex_byte((uint8_t)(v >> 24));
    print_hex_byte((uint8_t)(v >> 16));
    print_hex_byte((uint8_t)(v >> 8));
    print_hex_byte((uint8_t)v);
}

/**
 * @brief Показать содержимое файла в классическом hexdump-виде.
 *
 * Формат строки: смещение, 16 байт в hex, затем печатное представление
 * (непечатаемые байты заменяются точкой).
 */
static void shell_hexdump(const char *path) {
    void *buf = 0;
    uint32_t n = 0;
    int r = vfs_read_file(path, &buf, &n);
    if (r != VFS_OK) {
        console_print("hexdump: ");
        console_println(vfs_strerror(r));
        return;
    }
    const uint8_t *p = (const uint8_t *)buf;
    for (uint32_t off = 0; off < n; off += 16) {
        print_hex32(off);
        console_print("  ");
        for (uint32_t i = 0; i < 16; i++) {
            if (off + i < n) print_hex_byte(p[off + i]);
            else console_print("  ");
            console_print(" ");
            if (i == 7) console_print(" ");
        }
        console_print(" |");
        for (uint32_t i = 0; i < 16 && off + i < n; i++) {
            uint8_t c = p[off + i];
            char s[2] = { (c >= 0x20 && c < 0x7F) ? (char)c : '.', '\0' };
            console_print(s);
        }
        console_println("|");
    }
    if (n == 0) {
        console_println("(empty file)");
    }
    if (buf) kfree(buf);
}

/* Имена всех команд shell (для автодополнения по Tab). NULL — конец списка. */
static const char *shell_command_names[] = {
    "help", "clear", "meminfo", "heapinfo", "free", "timerinfo", "uptime",
    "lspci", "dmesg", "lsmod", "modinfo", "insmod", "modprobe", "rmmod",
    "ls", "cd", "pwd", "cat", "hexdump", "mkdir", "rm", "cp", "mv",
    "write", "echo", "mount", "ifconfig", "netstat", "ping", "dhcp", "wpa",
    "usb", "blocks", "gpu", "losetup",
    "sched", "run", "reboot", "poweroff", "temp", "beep", "play", "panic",
    (const char *)0
};

/* Начинается ли s с префикса prefix. */
static int starts_with(const char *s, const char *prefix) {
    while (*prefix) {
        if (*s != *prefix) return 0;
        s++;
        prefix++;
    }
    return 1;
}

int shell_complete(const char *prefix, char *out, int outmax) {
    int matches = 0;
    const char *only = 0;
    for (int i = 0; shell_command_names[i]; i++) {
        if (starts_with(shell_command_names[i], prefix)) {
            matches++;
            only = shell_command_names[i];
        }
    }
    if (matches == 0) {
        return 0;
    }
    if (matches == 1) {
        int i = 0;
        while (only[i] && i < outmax - 1) { out[i] = only[i]; i++; }
        out[i] = '\0';
        return 1;
    }
    /* Несколько совпадений — вычислим их общий префикс. */
    int n = 0;
    const char *base = (const char *)0;
    for (int i = 0; shell_command_names[i]; i++) {
        if (starts_with(shell_command_names[i], prefix)) {
            base = shell_command_names[i];
            break;
        }
    }
    while (base && base[n]) {
        char c = base[n];
        int ok = 1;
        for (int i = 0; shell_command_names[i]; i++) {
            if (starts_with(shell_command_names[i], prefix) &&
                shell_command_names[i][n] != c) {
                ok = 0;
                break;
            }
        }
        if (!ok) break;
        n++;
    }
    if (n >= outmax) n = outmax - 1;
    for (int i = 0; i < n; i++) out[i] = base[i];
    out[n] = '\0';
    return 2;
}

static void shell_print_help(void) {
    console_println("");
    console_println("libreacronium shell commands:");
    console_println("  help      - show this help");
    console_println("  clear     - clear screen");
    console_println("  meminfo   - show physical memory info");
    console_println("  heapinfo  - show kernel heap info");
    console_println("  free      - show memory usage summary");
    console_println("  timerinfo - show PIT timer info");
    console_println("  uptime    - show time since boot");
    console_println("  lspci     - list PCI devices");
    console_println("  dmesg     - show kernel log (dmesg -c to clear)");
    console_println("  lsmod     - list loaded modules");
    console_println("  modinfo N - show info about module N");
    console_println("  insmod N  - load module N (no dependencies)");
    console_println("  modprobe N- load module N with dependencies");
    console_println("  rmmod N   - unload module N");
    console_println("  ls [path] - list directory");
    console_println("  cd [path] - change directory");
    console_println("  pwd       - print working directory");
    console_println("  cat FILE  - print file contents");
    console_println("  hexdump F - print file contents as hex");
    console_println("  mkdir DIR - create directory");
    console_println("  rm PATH   - remove file/directory");
    console_println("  cp SRC DST- copy file");
    console_println("  mv SRC DST- move/rename file");
    console_println("  write F T - create/overwrite file F with text T");
    console_println("  echo TEXT - print TEXT");
    console_println("  mount     - list mounted filesystems");
    console_println("  losetup N F - attach file F to /dev/loopN (read-only)");
    console_println("  ifconfig  - show network interface");
    console_println("  netstat   - show network stats and tasks");
    console_println("  ping IP   - send ICMP echo: ping IP [count]");
    console_println("  dhcp      - restart DHCP client");
    console_println("  wpa       - WPA2-PSK self-test / Wi-Fi status");
    console_println("  run NAME  - run a userspace program (GFX, x86_64)");
        console_println("  sched     - list kernel tasks");
    console_println("  reboot    - reboot the machine");
        console_println("  poweroff  - turn the machine off (ACPI)");
        console_println("  temp      - CPU temperature");
        console_println("  beep      - test tone (HD Audio)");
        console_println("  play F    - play a WAV file");
    console_println("  panic     - trigger kernel panic");
}

void shell_execute(const char *cmd) {
    /* Копия строки с обрезкой ведущих и завершающих пробелов: shell должен
       прощать хвостовые пробелы (в частности, после автодополнения по Tab,
       которое дописывает пробел в конце имени команды). */
    char line[160];
    cmd = str_skip_spaces(cmd);
    int n = 0;
    while (cmd[n] != '\0' && n < (int)sizeof(line) - 1) {
        line[n] = cmd[n];
        n++;
    }
    while (n > 0 && (line[n - 1] == ' ' || line[n - 1] == '\t')) {
        n--;
    }
    line[n] = '\0';
    cmd = line;
    if (n == 0) {
        /* пустой ввод — ничего не делаем */
        return;
    }

    const char *arg = 0;

    if (str_eq(cmd, "help")) {
        shell_print_help();
    } else if (str_eq(cmd, "clear")) {
        clear_screen();
    } else if (str_eq(cmd, "meminfo")) {
        pmm_dump_info();
    } else if (str_eq(cmd, "heapinfo")) {
        heap_dump_info();
    } else if (str_eq(cmd, "timerinfo")) {
        pit_dump_info();
    } else if (str_eq(cmd, "lspci")) {
        pci_dump_devices();
    } else if (str_eq(cmd, "free")) {
        uint32_t tp = physical_memory_manager.total_pages;
        uint32_t fp = physical_memory_manager.free_pages;
        console_println("              total        used        free");
        console_print("Mem:   ");
        print_dec((int)(tp * 4));
        console_print("K       ");
        print_dec((int)((tp - fp) * 4));
        console_print("K       ");
        print_dec((int)(fp * 4));
        console_println("K");
        console_print("Heap:  ");
        print_dec((int)(kernel_heap.total_size / 1024));
        console_print("K       ");
        print_dec((int)(kernel_heap.used_size / 1024));
        console_print("K       ");
        print_dec((int)((kernel_heap.total_size - kernel_heap.used_size) / 1024));
        console_println("K");
    } else if (str_eq(cmd, "uptime")) {
        uint32_t s = pit_get_time_ms() / 1000;
        console_print("up ");
        print_dec((int)(s / 3600));
        console_print("h ");
        print_dec((int)((s / 60) % 60));
        console_print("m ");
        print_dec((int)(s % 60));
        console_print("s  (");
        print_dec((int)pit_get_ticks());
        console_println(" ticks)");
    } else if (parse_cmd(cmd, "echo", &arg)) {
        console_println(arg);
    } else if (parse_cmd(cmd, "dmesg", &arg)) {
        if (str_eq(arg, "-c")) {
            klog_clear();
        } else {
            klog_dump();
        }
    } else if (str_eq(cmd, "lsmod")) {
        module_list();
    } else if (parse_cmd(cmd, "modinfo", &arg)) {
        char name[64];
        split_token(arg, name, sizeof(name));
        module_info(name);
    } else if (parse_cmd(cmd, "insmod", &arg)) {
        module_load(arg);
    } else if (parse_cmd(cmd, "modprobe", &arg)) {
        module_probe(arg);
    } else if (parse_cmd(cmd, "rmmod", &arg)) {
        module_unload(arg);
    } else if (parse_cmd(cmd, "ls", &arg)) {
        int r = vfs_list(arg[0] ? arg : ".");
        if (r != VFS_OK) {
            console_print("ls: ");
            console_println(vfs_strerror(r));
        }
    } else if (parse_cmd(cmd, "cd", &arg)) {
        int r = vfs_chdir(arg[0] ? arg : "/");
        if (r != VFS_OK) {
            console_print("cd: ");
            console_println(vfs_strerror(r));
        }
    } else if (str_eq(cmd, "pwd")) {
        console_println(vfs_getcwd());
    } else if (parse_cmd(cmd, "cat", &arg)) {
        if (!arg[0]) {
            console_println("cat: missing operand");
        } else {
            char name[128];
            split_token(arg, name, sizeof(name));
            void *buf = 0;
            uint32_t n = 0;
            int r = vfs_read_file(name, &buf, &n);
            if (r != VFS_OK) {
                console_print("cat: ");
                console_println(vfs_strerror(r));
            } else {
                if (buf && n > 0) {
                    console_print((const char *)buf);
                    console_println("");
                } else {
                    console_println("(empty file)");
                }
                if (buf) kfree(buf);
            }
        }
    } else if (parse_cmd(cmd, "mkdir", &arg)) {
        if (!arg[0]) {
            console_println("mkdir: missing operand");
        } else {
            char name[128];
            split_token(arg, name, sizeof(name));
            int r = vfs_mkdir(name);
            if (r != VFS_OK) {
                console_print("mkdir: ");
                console_println(vfs_strerror(r));
            }
        }
    } else if (parse_cmd(cmd, "rm", &arg)) {
        if (!arg[0]) {
            console_println("rm: missing operand");
        } else {
            char name[128];
            split_token(arg, name, sizeof(name));
            int r = vfs_unlink(name);
            if (r != VFS_OK) {
                console_print("rm: ");
                console_println(vfs_strerror(r));
            }
        }
    } else if (parse_cmd(cmd, "write", &arg)) {
        char name[128];
        const char *text = split_token(arg, name, sizeof(name));
        if (!name[0]) {
            console_println("write: usage: write FILE TEXT");
        } else {
            int r = vfs_write_file(name, text, (uint32_t)str_len(text), 1);
            if (r < 0) {
                console_print("write: ");
                console_println(vfs_strerror(r));
            } else {
                console_print("wrote ");
                print_dec(r);
                console_println(" bytes");
            }
        }
    } else if (parse_cmd(cmd, "hexdump", &arg)) {
        char name[128];
        split_token(arg, name, sizeof(name));
        if (!name[0]) {
            console_println("hexdump: missing operand");
        } else {
            shell_hexdump(name);
        }
    } else if (parse_cmd(cmd, "cp", &arg)) {
        char src[128], dst[128];
        const char *rest = split_token(arg, src, sizeof(src));
        split_token(rest, dst, sizeof(dst));
        if (!src[0] || !dst[0]) {
            console_println("cp: usage: cp SRC DST");
        } else {
            void *buf = 0;
            uint32_t n = 0;
            int r = vfs_read_file(src, &buf, &n);
            if (r != VFS_OK) {
                console_print("cp: ");
                console_println(vfs_strerror(r));
            } else {
                int w = vfs_write_file(dst, buf ? buf : "", n, 1);
                if (w < 0) {
                    console_print("cp: ");
                    console_println(vfs_strerror(w));
                }
                if (buf) kfree(buf);
            }
        }
    } else if (parse_cmd(cmd, "mv", &arg)) {
        char src[128], dst[128];
        const char *rest = split_token(arg, src, sizeof(src));
        split_token(rest, dst, sizeof(dst));
        if (!src[0] || !dst[0]) {
            console_println("mv: usage: mv SRC DST");
        } else {
            void *buf = 0;
            uint32_t n = 0;
            int r = vfs_read_file(src, &buf, &n);
            if (r != VFS_OK) {
                console_print("mv: ");
                console_println(vfs_strerror(r));
            } else {
                int w = vfs_write_file(dst, buf ? buf : "", n, 1);
                if (w < 0) {
                    console_print("mv: ");
                    console_println(vfs_strerror(w));
                } else {
                    int u = vfs_unlink(src);
                    if (u != VFS_OK) {
                        console_print("mv: ");
                        console_println(vfs_strerror(u));
                    }
                }
                if (buf) kfree(buf);
            }
        }
    } else if (str_eq(cmd, "mount")) {
        vfs_list_mounts();
    } else if (str_eq(cmd, "wpa")) {
        console_println("WPA2-PSK: PMK/PTK/EAPOL/CCMP + mini-supplicant");
        console_println(wpa_selftest() == 0 ? "wpa: self-test OK" : "wpa: self-test FAILED");
        console_println("wifi: RTL8811CU driver is not implemented yet");
    } else if (str_eq(cmd, "usb")) {
        usb_list_devices();
    } else if (str_eq(cmd, "gpu")) {
        gpu_info();
    } else if (str_eq(cmd, "blocks")) {
        block_dump_info();
    } else if (str_eq(cmd, "ifconfig")) {
        net_ifconfig();
    } else if (str_eq(cmd, "netstat")) {
        net_stat();
    } else if (parse_cmd(cmd, "run", &arg)) {
        /* "run prog &" — не ждать программу */
        char cmdline[160];
        int n = 0, bg = 0;
        while (arg[n] && n < (int)sizeof(cmdline) - 1) { cmdline[n] = arg[n]; n++; }
        while (n && cmdline[n - 1] == ' ') n--;
        if (n && cmdline[n - 1] == '&') { bg = 1; n--; }
        while (n && cmdline[n - 1] == ' ') n--;
        cmdline[n] = 0;
        if (proc_run(cmdline) != 0) console_println("run: no such program (GFX, x86_64)");
        else if (!bg) proc_wait_last();
    } else if (parse_cmd(cmd, "losetup", &arg)) {
        /* losetup N PATH: /dev/loopN читает файл PATH */
        if (arg[0] < '0' || arg[0] > '7' || arg[1] != ' ' ||
            devfs_losetup(arg[0] - '0', arg + 2) != VFS_OK)
            console_println("losetup: usage: losetup 0..7 FILE");
    } else if (str_eq(cmd, "sched")) {
        sched_dump();
    } else if (str_eq(cmd, "dhcp")) {
        if (net_dhcp_renew() == 0) {
            console_println("dhcp: client restarted");
        } else {
            console_println("dhcp: network unavailable");
        }
    } else if (parse_cmd(cmd, "ping", &arg)) {
        char host[64];
        const char *rest = split_token(arg, host, sizeof(host));
        if (!host[0]) {
            console_println("ping: usage: ping IP [count]");
        } else {
            net_ping(host, parse_u32(rest, 4));
        }
    } else if (str_eq(cmd, "reboot")) {
        console_println("Rebooting...");
        /* Сброс через контроллер клавиатуры 8042 (команда 0xFE). */
        while (read_port(0x64) & 0x02) {
            /* ждём готовности входного буфера */
        }
        write_port(0x64, 0xFE);
        /* Если сброс не сработал — уходим в плотный halt. */
        for (;;) {
            __asm__ volatile("cli; hlt");
        }
    } else if (str_eq(cmd, "poweroff")) {
        console_println("Powering off...");
        acpi_poweroff();
        console_println("poweroff: ACPI power off failed");
    } else if (str_eq(cmd, "temp")) {
        int approx, t = cpu_temperature(&approx);
        if (t < 0) console_println("temp: no supported CPU sensor");
        else {
            char s[8] = { 0 };
            int i = 0;
            if (t >= 100) s[i++] = '0' + t / 100;
            if (t >= 10) s[i++] = '0' + t / 10 % 10;
            s[i] = '0' + t % 10;
            console_print(approx ? "CPU: about " : "CPU: ");
            console_print(s);
            console_println(" C");
        }
    } else if (str_eq(cmd, "beep")) {
        if (hda_beep(880, 500)) console_println("beep: no HD Audio output");
    } else if (parse_cmd(cmd, "play", &arg)) {
        void *data = 0;
        uint32_t len = 0;
        if (vfs_read_file(arg, &data, &len)) console_println("play: cannot read file");
        else {
            if (hda_play_wav(data, len))
                console_println("play: need 16-bit PCM WAV 44.1/48 kHz and HD Audio");
            kfree(data);
        }
    } else if (str_eq(cmd, "panic")) {
        kernel_panic("Manual panic triggered from shell.\n");
    } else {
        console_print("Unknown command: ");
        console_print(cmd);
        console_println("");
        console_println("Type 'help' for list of commands.");
    }
}


