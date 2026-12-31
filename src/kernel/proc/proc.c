/**
 * @file proc.c
 * @brief Процессы ring 3: загрузка ELF из модулей Multiboot, память, syscalls.
 *
 * Отображение ядра общее и доступно только из ring 0. Память процесса лежит
 * в PML4[1] и у каждого процесса своя. Ядро ничего не знает об оконной
 * системе: оно даёт только кадр, ввод и обмен сообщениями.
 */
#include "proc.h"
#include "../gfx/gfx.h"

#define MODULES 16

static struct module_info { char name[16]; const uint8_t *data; uint32_t size; } modules[MODULES];
static int module_count;

uint32_t proc_scan_modules(uint32_t magic, uint32_t mbi_addr, uint32_t end) {
    const uint32_t *mbi = (const uint32_t *)(uintptr_t)mbi_addr;
    if (magic != 0x2BADB002 || !(mbi[0] & (1u << 3))) return end;
    const uint32_t *m = (const uint32_t *)(uintptr_t)mbi[6];
    for (uint32_t i = 0; i < mbi[5] && module_count < MODULES; i++, m += 4) {
        struct module_info *d = &modules[module_count++];
        const char *n = (const char *)(uintptr_t)m[2];
        for (int k = 0; k < 15 && n[k] && n[k] != ' '; k++) d->name[k] = n[k];
        d->data = (const uint8_t *)(uintptr_t)m[0];
        d->size = m[1] - m[0];
        if (m[1] > end) end = m[1];
    }
    return end;
}

const void *proc_module(const char *name, uint32_t *size) {
    for (int i = 0; i < module_count; i++) {
        const char *a = modules[i].name;
        const char *b = name;
        while (*a && *a == *b) { a++; b++; }
        if (*a == '\0' && *b == '\0') {
            if (size) *size = modules[i].size;
            return modules[i].data;
        }
    }
    return 0;
}

#ifdef __x86_64__
#include "acronium.h"
#include "protocol.h"
#include "../compat/kolibri.h"
#include "../compat/linux.h"
#include "../drivers/acpi.h"
#include "../idt/idt.h"
#include "../sched/sched.h"
#include "../video/video.h"
#include "../drivers/keyboard.h"
#include "../fs/vfs.h"
#include "../net/http.h"
#include "../memory/memory.h"
#include "../sysinfo.h"

#define PROCS       12
#define USER_BASE   0x8000000000ULL
#define IMG_MAX     (32u << 20)
#define STACK_PAGES 16
#define STACK_BASE  (USER_BASE + 0x4000000)
#define PAGE        4096
#define US          7ULL            /* present | rw | user */
#define POOL_PAGES  16384           /* 64 МиБ на все процессы */
#define QUEUE       64

struct tss {
    uint32_t r0;
    uint64_t rsp[3], r1, ist[7], r2;
    uint16_t r3, iomap;
} __attribute__((packed));

static struct proc {
    task_t *task;
    char name[16];
    char arg[AC_PATH_MAX];
    int pid;
    uint64_t img_size, entry;
    int kos;                   /* программа KolibriOS */
    int lx;                    /* программа на musl (ABI Linux) */
    uint32_t kstack;
    uint64_t lsp;              /* стек программы Linux */
    struct ac_msg queue[QUEUE];
    unsigned head, tail;
} procs[PROCS];

static uint8_t pool[POOL_PAGES][PAGE] __attribute__((aligned(PAGE)));
static uint8_t owner[POOL_PAGES];      /* 0 — свободна, иначе слот+1 */
static struct proc *server;
static struct proc *last_spawned;
static int next_gen;
static struct tss tss;
static uint64_t gdt[9], kernel_cr3, kos_base;

extern void syscall_entry(void);
extern void user_enter(uint64_t rip, uint64_t rsp);
extern void user_enter32(uint64_t eip, uint64_t esp);
extern void kos_entry(void);

static uint64_t read_cr3(void) { uint64_t v; __asm__ volatile("mov %%cr3,%0" : "=r"(v)); return v; }
static void write_cr3(uint64_t v) { __asm__ volatile("mov %0,%%cr3" : : "r"(v) : "memory"); }

void proc_switch(uint64_t cr3, uint64_t rsp0) {
    if (!kernel_cr3) return;
    tss.rsp[0] = rsp0;
    linux_switch(cr3, rsp0);
    uint64_t want = cr3 ? cr3 : kernel_cr3;
    if (read_cr3() != want) write_cr3(want);
    /* Сегмент данных 32-битных программ: в 64-битном коде он ничего не значит. */
    for (int i = 0; cr3 && i < PROCS; i++)          /* только для 32-битных программ */
        if (procs[i].kos && procs[i].task && procs[i].task->cr3 == cr3)
            __asm__ volatile("mov %w0, %%ds; mov %w0, %%es" : : "r"(0x43));
}

/* ---- Память ---- */

static void *page_alloc(int slot) {
    for (int i = 0; i < POOL_PAGES; i++) {
        if (owner[i]) continue;
        owner[i] = slot + 1;
        for (int k = 0; k < PAGE; k++) pool[i][k] = 0;
        return pool[i];
    }
    return 0;
}

static void pages_free(int slot) {
    for (int i = 0; i < POOL_PAGES; i++)
        if (owner[i] == slot + 1) owner[i] = 0;
}

/* Найти (или создать) страницу пользователя по виртуальному адресу. */
static uint8_t *map_page(int slot, uint64_t *pml4, uint64_t va) {
    uint64_t *t = pml4;
    for (int shift = 39; shift >= 12; shift -= 9) {
        uint64_t *e = &t[(va >> shift) & 511];
        if (!*e) {
            void *p = page_alloc(slot);
            if (!p) return 0;
            *e = (uint64_t)p | US;
        }
        t = (uint64_t *)(*e & ~0xFFFULL);
    }
    return (uint8_t *)t;
}

struct elf_header {
    uint8_t ident[16]; uint16_t type, machine; uint32_t version;
    uint64_t entry, phoff, shoff; uint32_t flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};
struct elf_segment {
    uint32_t type, flags;
    uint64_t offset, vaddr, paddr, filesz, memsz, align;
};

static int load_elf(struct proc *p, int slot, uint64_t *pml4, const struct module_info *m) {
    const struct elf_header *h = (const struct elf_header *)m->data;
    if (m->size < sizeof(*h) || h->ident[0] != 0x7F || h->ident[1] != 'E' ||
        h->ident[4] != 2 || h->machine != 62 || h->phentsize != sizeof(struct elf_segment) ||
        h->phoff > m->size || h->phnum * sizeof(struct elf_segment) > m->size - h->phoff)
        return -1;

    const struct elf_segment *seg = (const struct elf_segment *)(m->data + h->phoff);
    uint64_t top = 0;
    for (int i = 0; i < h->phnum; i++) {
        const struct elf_segment *s = &seg[i];
        if (s->type != 1) continue;
        if (s->vaddr < USER_BASE || s->memsz > IMG_MAX ||
            s->vaddr - USER_BASE > IMG_MAX - s->memsz || s->filesz > s->memsz ||
            s->offset > m->size || s->filesz > m->size - s->offset)
            return -1;
        uint64_t end = s->vaddr - USER_BASE + s->memsz;
        if (end > top) top = end;
    }
    top = (top + PAGE - 1) & ~(uint64_t)(PAGE - 1);

    for (uint64_t off = 0; off < top; off += PAGE)
        if (!map_page(slot, pml4, USER_BASE + off)) return -1;
    for (int i = 0; i < h->phnum; i++) {
        const struct elf_segment *s = &seg[i];
        if (s->type != 1) continue;
        for (uint64_t k = 0; k < s->filesz; k++) {
            uint64_t va = s->vaddr + k;
            map_page(slot, pml4, va)[va & (PAGE - 1)] = m->data[s->offset + k];
        }
    }
    /* Неканонический RIP на Intel даёт #GP в iretq, то есть уже в ядре. */
    if (h->entry < USER_BASE || h->entry - USER_BASE >= top) return -1;
    p->img_size = top;
    p->entry = h->entry;
    return 0;
}

void proc_init(void) {
    kernel_cr3 = read_cr3();
    gdt[1] = 0x00209A0000000000ULL;   /* 0x08 код ядра */
    gdt[2] = 0x0000920000000000ULL;   /* 0x10 данные ядра */
    gdt[3] = 0x0000F20000000000ULL;   /* 0x1B данные пользователя */
    gdt[4] = 0x0020FA0000000000ULL;   /* 0x23 код пользователя */
    uint64_t base = (uint64_t)&tss, limit = sizeof(tss) - 1;
    gdt[5] = limit | ((base & 0xFFFFFF) << 16) | (0x89ULL << 40) |
             (((base >> 24) & 0xFF) << 56);
    gdt[6] = base >> 32;
    tss.iomap = sizeof(tss);          /* порты из ring 3 запрещены */

    kos_base = kolibri_window(gfx_fb_address());
    if (kos_base) {   /* 0x3B код и 0x43 данные: база kos_base, предел 16 МиБ */
        uint64_t seg = 0x0FFF | (((kos_base >> 24) & 0xFF) << 56) | (0x0CULL << 52);
        gdt[7] = seg | (0xFAULL << 40);
        gdt[8] = seg | (0xF2ULL << 40);
        idt_set_gate(0x40, (unsigned long)kos_entry);
        IDT[0x40].type_attr = 0xEE;
    }

    struct { uint16_t limit; uint64_t base; } __attribute__((packed)) gdtr =
        { sizeof(gdt) - 1, (uint64_t)gdt };
    __asm__ volatile("lgdt %0; ltr %w1" : : "m"(gdtr), "r"(0x28));

    linux_init();
    idt_set_gate(0x80, (unsigned long)syscall_entry);
    IDT[0x80].type_attr = 0xEE;       /* DPL=3 */
}

static int same(const char *a, const char *b);

static struct proc *current(void) {
    task_t *t = sched_current();
    for (int i = 0; i < PROCS; i++)
        if (procs[i].task == t && t->cr3) return &procs[i];
    return 0;
}

static int user_ok(struct proc *p, uint64_t a, uint64_t len) {
    if (a >= USER_BASE && len <= p->img_size && a - USER_BASE <= p->img_size - len) return 1;
    return a >= STACK_BASE && len <= STACK_PAGES * PAGE &&
           a - STACK_BASE <= STACK_PAGES * PAGE - len;
}

static int push(struct proc *to, const struct ac_msg *m) {
    unsigned next = (to->head + 1) % QUEUE;
    if (next == to->tail) return -1;
    to->queue[to->head] = *m;
    to->head = next;
    return 0;
}

static void finish(struct proc *p) {
    if (p->kos) kolibri_exit(p - procs);
    if (p->lx) linux_exit(p - procs);
    if (p == server) {
        server = 0;
        keyboard_grab(0);
        gfx_release();
    } else if (server) {
        struct ac_msg m = { .type = AC_MSG_GONE, .from = p->pid };
        push(server, &m);
    }
    sched_task_exit();
}

void proc_fault(const char *what) {
    struct proc *p = current();
    if (p == server) { keyboard_grab(0); gfx_release(); }
    print_string("\nprocess killed: ");
    print_string((char *)what);
    print_string("\n");
    if (p) finish(p);
    sched_task_exit();
}

struct regs { uint64_t r15, r14, r13, r12, r11, r10, r9, r8, rbp, rdi, rsi, rdx, rcx, rbx, rax; };

/* ---- Интерфейс для слоя KolibriOS ---- */
uint8_t *proc_map(int slot, uint64_t *pml4, uint64_t va) { return map_page(slot, pml4, va); }
void *proc_page(int slot) { return page_alloc(slot); }
void proc_page_free(void *page) {
    uint64_t i = ((uint8_t *)page - pool[0]) / PAGE;
    if ((uint8_t *)page >= pool[0] && i < POOL_PAGES) owner[i] = 0;
}
void proc_exit(void) { struct proc *p = current(); if (p) finish(p); }
int proc_to_server(int slot, struct ac_msg *m) {
    if (!server) return -1;
    m->from = procs[slot].pid;
    return push(server, m);
}
int proc_recv(int slot, struct ac_msg *m) {
    struct proc *p = &procs[slot];
    if (p->head == p->tail) return 0;
    *m = p->queue[p->tail];
    p->tail = (p->tail + 1) % QUEUE;
    return 1;
}
void kos_handler(struct kos_regs *r) {
    struct proc *p = current();
    if (p && p->kos) kolibri_syscall(p - procs, r);
    else proc_fault("int 0x40 from a native program");
}

/* Строка из памяти процесса; -1, если адрес чужой или строка длиннее буфера. */
static int user_string(struct proc *p, uint64_t a, char *out, int max) {
    for (int i = 0; i < max && user_ok(p, a + i, 1); i++)
        if (!(out[i] = *(const char *)(a + i))) return 0;
    return -1;
}

static int spawn(const char *name, const char *arg);

static int64_t fs_call(struct proc *p, uint64_t nr, uint64_t a, uint64_t b, uint64_t c) {
    char path[AC_PATH_MAX];
    if (user_string(p, a, path, sizeof(path)) || path[0] != '/') return AC_EINVAL;
    switch (nr) {
    case SYS_FS_READDIR: {
        struct vfs_node n;
        if (!user_ok(p, c, sizeof(struct ac_dirent))) return AC_EINVAL;
        int r = vfs_readdir(path, (uint32_t)b, &n);
        if (r != 1) return r;
        struct ac_dirent *d = (struct ac_dirent *)c;
        int i = 0;
        for (; i < 255 && n.name[i]; i++) d->name[i] = n.name[i];
        d->name[i] = 0;
        d->size = n.size;
        d->is_dir = n.is_dir;
        return 1;
    }
    case SYS_FS_READ: {
        struct vfs_node n;
        int r = vfs_stat(path, &n);
        if (r != VFS_OK) return r;
        if (n.is_dir) return AC_EISDIR;
        if (n.size > c) return AC_EBIG;
        if (!user_ok(p, b, c)) return AC_EINVAL;
        void *data = 0;
        uint32_t len = 0;
        r = vfs_read_file(path, &data, &len);
        if (r != VFS_OK) return r;
        if (len > c) len = c;
        for (uint32_t i = 0; i < len; i++) ((char *)b)[i] = ((char *)data)[i];
        if (data) kfree(data);
        return len;
    }
    case SYS_FS_WRITE: {
        if (c && !user_ok(p, b, c)) return AC_EINVAL;
        int r = vfs_write_file(path, (const void *)b, (uint32_t)c, 1);
        return r < 0 ? r : 0;
    }
    case SYS_FS_MKDIR:  return vfs_mkdir(path);
    case SYS_FS_UNLINK: return vfs_unlink(path);
    }
    return AC_EINVAL;
}

/* Сеть ждёт долго: копируем запрос в ядро и разрешаем прерывания. */
static int64_t http_call(struct proc *p, uint64_t a, uint64_t b, uint64_t cap) {
    static char data[AC_HTTP_MAX];
    static int owner;
    static struct ac_url url;
    if (cap > AC_HTTP_MAX) cap = AC_HTTP_MAX;
    if (!user_ok(p, a, sizeof(url)) || !user_ok(p, b, cap)) return AC_EINVAL;
    if (owner) return AC_EBUSY;
    owner = 1;
    for (unsigned i = 0; i < sizeof(url); i++) ((char *)&url)[i] = ((const char *)a)[i];
    url.host[sizeof(url.host) - 1] = 0;
    url.path[sizeof(url.path) - 1] = 0;
    __asm__ volatile("sti");
    long n = http_get(url.host, url.port, url.path, data, (uint32_t)cap);
    __asm__ volatile("cli");
    for (long i = 0; i < n; i++) ((char *)b)[i] = data[i];
    owner = 0;
    return n;
}

void syscall_handler(struct regs *r) {
    struct proc *p = current();
    if (!p) return;
    uint64_t a = r->rdi, b = r->rsi, ret = (uint64_t)-1;

    switch (r->rax) {
    case SYS_EXIT:
        finish(p);
        break;
    case SYS_SLEEP:
        sched_sleep_ms(a > 10000 ? 10000 : (uint32_t)a);
        ret = 0;
        break;
    case SYS_LOG: {
        char line[80];
        int i = 0;
        for (; i < 79 && user_ok(p, a + i, 1) && *(const char *)(a + i); i++)
            line[i] = *(const char *)(a + i);
        line[i] = 0;
        print_string(line);
        ret = 0;
        break;
    }
    case SYS_SERVER_REGISTER:
        if (!server && same(p->name, "zserver") && gfx_claim()) {
            server = p;
            ret = 0;
        }
        break;
    case SYS_FB_INFO:
        if (p == server && user_ok(p, a, sizeof(struct ac_fb))) {
            gfx_size((struct ac_fb *)a);
            ret = 0;
        }
        break;
    case SYS_FB_PRESENT: {
        struct ac_fb fb;
        gfx_size(&fb);
        if (p == server && user_ok(p, a, (uint64_t)fb.width * fb.height * 4)) {
            __asm__ volatile("sti");       /* копирование кадра долгое */
            gfx_present((const uint32_t *)a);
            __asm__ volatile("cli");
            ret = 0;
        }
        break;
    }
    case SYS_INPUT_READ:
        if (p == server && user_ok(p, a, sizeof(struct ac_input)))
            ret = gfx_input((struct ac_input *)a);
        break;
    case SYS_CONSOLE_READ:
        if (p == server && user_ok(p, a, AC_CONSOLE_SIZE)) {
            gfx_console((char *)a);
            ret = 0;
        }
        break;
    case SYS_SEND: {
        if (!server || !user_ok(p, b, sizeof(struct ac_msg))) break;
        struct proc *to = a == 0 ? server : 0;
        for (int i = 0; !to && i < PROCS; i++)    /* клиенту пишет только сервер */
            if (p == server && procs[i].pid == (int)a && procs[i].task &&
                procs[i].task->state != TASK_DEAD)
                to = &procs[i];
        if (to) {
            struct ac_msg m = *(const struct ac_msg *)b;
            m.from = p->pid;                      /* подделать нельзя */
            ret = push(to, &m);
        }
        break;
    }
    case SYS_RECV:
        if (user_ok(p, a, sizeof(struct ac_msg))) {
            ret = p->head != p->tail;
            if (ret) {
                *(struct ac_msg *)a = p->queue[p->tail];
                p->tail = (p->tail + 1) % QUEUE;
            }
        }
        break;
    case SYS_REBOOT:
        if (p == server) {
            uint8_t st;
            do __asm__ volatile("inb $0x64, %0" : "=a"(st)); while (st & 2);
            __asm__ volatile("outb %0, $0x64" : : "a"((uint8_t)0xFE));
        }
        break;
    case SYS_POWEROFF:
        acpi_poweroff();
        break;
    case SYS_DISPLAY_CAN_SET:
        ret = gfx_can_set_mode();
        break;
    case SYS_DISPLAY_SET:
        if (p == server && a <= 2560 && b <= 1600) ret = gfx_set_mode((int)a, (int)b);
        break;
    case SYS_SPAWN: {
        char name[16], arg[AC_PATH_MAX] = "";
        if (user_string(p, a, name, sizeof(name))) break;
        if (b && user_string(p, b, arg, sizeof(arg))) break;
        ret = spawn(name, arg);
        break;
    }
    case SYS_GETARG:
        if (user_ok(p, a, AC_PATH_MAX)) {
            for (int i = 0; i < AC_PATH_MAX; i++) ((char *)a)[i] = p->arg[i];
            ret = 0;
        }
        break;
    case SYS_SYSINFO:
        if (user_ok(p, a, sizeof(struct ac_sysinfo))) {
            struct ac_sysinfo info;
            sysinfo_fill(&info);
            char *dst = (char *)a;
            const char *src = (const char *)&info;
            for (unsigned i = 0; i < sizeof(info); i++) dst[i] = src[i];
            ret = 0;
        }
        break;
    case SYS_PCI_LIST: {
        uint64_t max = b > 64 ? 64 : b;
        if (max && !user_ok(p, a, max * sizeof(struct ac_pci_dev))) break;
        ret = sysinfo_pci_list(max ? (struct ac_pci_dev *)a : 0,
                               (unsigned int)max);
        break;
    }
    case SYS_FS_READDIR: case SYS_FS_READ: case SYS_FS_WRITE:
    case SYS_FS_MKDIR:   case SYS_FS_UNLINK:
        ret = fs_call(p, r->rax, a, b, r->rdx);
        break;
    case SYS_KEY_GRAB:
        if (p == server) { keyboard_grab(a != 0); ret = 0; }
        break;
    case SYS_KEY_READ:
        if (p == server) ret = keyboard_grab_read();
        break;
    case SYS_HTTP_GET:
        ret = http_call(p, a, b, r->rdx);
        break;
    case SYS_SURFACE_READ:
        if (p == server && user_ok(p, b, (uint64_t)ZP_MAX_W * ZP_MAX_H * 4))
            for (int i = 0; i < PROCS; i++)
                if (procs[i].pid == (int)a && procs[i].kos && procs[i].task &&
                    procs[i].task->state != TASK_DEAD)
                    ret = kolibri_surface(i, (uint32_t *)b);
        break;
    case SYS_TIME_MS:
        ret = (uint64_t)sched_ticks() * 10;   /* таймер 100 Гц */
        break;
    }
    r->rax = ret;
}

static void proc_start(void *arg) {
    struct proc *p = arg;
    if (p->kos) user_enter32(p->entry, p->kstack);
    if (p->lx) {
        __asm__ volatile("cli");
        linux_switch(read_cr3(), (uint64_t)sched_current()->stack_base + sched_current()->stack_size);
        user_enter(p->entry, p->lsp);
    }
    user_enter(p->entry, STACK_BASE + STACK_PAGES * PAGE - 8);
}

static int same(const char *a, const char *b) {
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

/* Программа — модуль Multiboot, а если такого нет — файл /bin/<имя>.elf. */
static int spawn(const char *name, const char *arg) {
    const struct module_info *m = 0;
    for (int i = 0; i < module_count; i++)
        if (same(modules[i].name, name)) m = &modules[i];
    if (!kernel_cr3) return -1;

    struct module_info file = { .data = 0 };
    void *data = 0;
    if (!m) {
        char path[32] = "/bin/";
        int n = 5;
        for (int i = 0; name[i]; i++) {
            if (name[i] == '/' || i >= 15) return -1;
            path[n++] = name[i];
        }
        for (const char *e = ".elf"; *e; e++) path[n++] = *e;
        path[n] = 0;
        if (vfs_read_file(path, &data, &file.size) != VFS_OK || !data) {
            for (int i = 0; i < 3; i++) path[n - 3 + i] = "kex"[i];   /* KolibriOS */
            if (vfs_read_file(path, &data, &file.size) != VFS_OK || !data) return -1;
        }
        file.data = data;
        m = &file;
    }

    uint32_t flags = sched_irq_save();
    int i = 0;
    while (i < PROCS && procs[i].task && procs[i].task->state != TASK_DEAD) i++;
    if (i == PROCS) { sched_irq_restore(flags); if (data) kfree(data); return -1; }
    struct proc *p = &procs[i];
    if (p->task) { sched_reap(p->task); p->task = 0; }
    pages_free(i);

    uint64_t *pml4 = page_alloc(i);
    p->kos = m->size > 8 && m->data[0] == 'M' && m->data[1] == 'E' && m->data[2] == 'N';
    p->lx = !p->kos && linux_is_image(m->data, m->size);
    int ok;
    if (p->lx) {
        uint64_t entry = 0, sp = 0;
        ok = pml4 != 0;
        if (ok) pml4[0] = ((const uint64_t *)kernel_cr3)[0];
        ok = ok && !linux_load(i, pml4, m->data, m->size, name, arg, &entry, &sp);
        p->entry = entry;
        p->lsp = sp;
        p->img_size = 0;
    } else if (p->kos) {
        char path[32] = "/bin/";
        for (int k = 0; k < 15 && name[k]; k++) path[5 + k] = name[k];
        uint32_t entry = 0, stack = 0;
        ok = pml4 && !kolibri_load(i, pml4, m->data, m->size, path, arg, &entry, &stack);
        p->entry = entry;
        p->kstack = stack;
        p->img_size = 0;
    } else ok = pml4 && load_elf(p, i, pml4, m) == 0;
    for (int k = 0; ok && k < STACK_PAGES; k++)
        ok = map_page(i, pml4, STACK_BASE + k * PAGE) != 0;
    if (ok) {
        if (!p->kos) pml4[0] = ((const uint64_t *)kernel_cr3)[0];
        int k = 0;
        for (; k < 15 && name[k]; k++) p->name[k] = name[k];
        p->name[k] = 0;
        p->head = p->tail = 0;
        for (k = 0; k < AC_PATH_MAX - 1 && arg[k]; k++) p->arg[k] = arg[k];
        for (; k < AC_PATH_MAX; k++) p->arg[k] = 0;
        p->pid = ++next_gen * PROCS + i + 1;
        p->task = sched_create(p->name, proc_start, p, 16384);
        if (p->task) p->task->cr3 = (uint64_t)pml4;
    }
    if (!ok || !p->task) pages_free(i);
    else last_spawned = p;
    sched_irq_restore(flags);
    if (data) kfree(data);
    return ok && p->task ? 0 : -1;
}

/* "имя аргументы": имя до первого пробела, остальное уходит программе. */
/* Ждать программу Linux, запущенную из tty: пока она жива, клавиатура её. */
void proc_wait_last(void) {
    struct proc *p = last_spawned;
    last_spawned = 0;
    if (!p || !p->lx) return;
    int pid = p->pid;
    while (p->pid == pid && p->task && p->task->state != TASK_DEAD) sched_sleep_ms(20);
}

int proc_run(const char *line) {
    char name[16];
    int n = 0;
    while (line[n] && line[n] != ' ' && n < 15) { name[n] = line[n]; n++; }
    if (line[n] && line[n] != ' ') return -1;
    name[n] = 0;
    while (line[n] == ' ') n++;
    return spawn(name, line + n);
}
#else
void proc_init(void) {}
int  proc_run(const char *name) { (void)name; return -1; }
void proc_fault(const char *what) { (void)what; }
void proc_wait_last(void) {}
void proc_switch(uint64_t cr3, uint64_t rsp0) { (void)cr3; (void)rsp0; }
#endif
