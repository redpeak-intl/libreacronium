/* SPDX-License-Identifier: GPL-2.0-or-later */
/**
 * @file linux.c
 * @brief Подмножество системных вызовов Linux x86_64: достаточно для musl
 *        static-pie, файлов, каналов, Unix-сокетов с SCM_RIGHTS, memfd, mmap и poll.
 *
 * Всё выполняется с выключенными прерываниями (один процессор), ожидание —
 * через sched_sleep_ms. Нет: fork/execve, потоков, сигналов.
 */
#ifdef __x86_64__
#include "acronium.h"
#include "linux.h"
#include "../gfx/gfx.h"
#include "kolibri.h"                 /* proc_map, proc_page, proc_exit */
#include "../memory/memory.h"
#include "../fs/vfs.h"
#include "../fs/devfs.h"
#include "../drivers/keyboard.h"
#include "../sched/sched.h"
#include "../video/video.h"

#define BASE      0x8000000000ULL
#define BRK_BASE  (BASE + 0x10000000ULL)
#define MAP_BASE  (BASE + 0x20000000ULL)
#define STACK_TOP (BASE + 0x08000000ULL)
#define STACK_SIZE (128u * 1024)
#define PAGE      4096u
#define SLOTS     8
#define FDS       32
#define FILES     64
#define SHMS      16
#define SHM_PAGES 1024               /* 4 МиБ на объект */
#define MAPS      64
#define RING      16384u
#define SHM_OWNER 254                /* страницы общей памяти не принадлежат процессу */

#define EPERM 1
#define ENOENT 2
#define EIO 5
#define EBADF 9
#define EAGAIN 11
#define ENOMEM 12
#define EFAULT 14
#define EEXIST 17
#define EINVAL 22
#define EMFILE 24
#define ENOTTY 25
#define ESPIPE 29
#define EPIPE 32
#define ENOSYS 38
#define ENOTSOCK 88
#define EADDRINUSE 98
#define ENOTCONN 107
#define EISCONN 106
#define ECONNREFUSED 111

#define O_ACCMODE 3
#define O_CREAT   0100
#define O_TRUNC   01000
#define O_APPEND  02000
#define O_NONBLOCK 04000

enum { F_FREE, F_CONSOLE, F_DISK, F_PIPE, F_SOCK, F_SHM, F_FB, F_DIR, F_DEV, F_EPOLL, F_EVENT, F_TIMER, F_SIGNAL };
#define WATCHES 16
struct watch { struct file *f; int fd; uint32_t events; uint64_t data; };

struct shm { int refs; uint32_t size; void *page[SHM_PAGES]; };

struct file {
    int type, refs, flags;
    /* диск */
    char path[108];                  /* он же имя слушающего сокета */
    uint8_t *data; uint32_t size, cap, pos; int dirty;
    /* канал/сокет */
    uint8_t *ring; uint32_t head, tail;
    struct file *peer, *backlog[4], *passed[8];
    int listening, pending, npassed, was_connected;
    struct shm *shm;
    int dev, minor;
    uint64_t count, next, interval;  /* eventfd; timerfd (в тиках) */
    struct watch watch[WATCHES];     /* epoll */
};

struct map { uint64_t va; uint32_t pages; struct shm *shm; };

static struct lproc {
    int used; uint64_t cr3, fsbase, brk, brk_end, map_next;
    struct file *fd[FDS];
    struct map maps[MAPS];
    uint8_t fpu[512] __attribute__((aligned(16)));
} lprocs[SLOTS];
static struct file files[FILES];
static struct shm shms[SHMS];
static struct lproc *fpu_owner;

uint64_t linux_kstack, linux_user_rsp;       /* для linux_entry */
extern void linux_entry(void);

/* ---- Процессор ---- */

static void wrmsr(uint32_t msr, uint64_t v) {
    __asm__ volatile("wrmsr" : : "c"(msr), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)));
}
static uint64_t rdmsr(uint32_t msr) {
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return (uint64_t)hi << 32 | lo;
}

void linux_init(void) {
    uint64_t cr0, cr4;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 = (cr0 & ~(1ULL << 2)) | (1ULL << 1);        /* EM=0, MP=1 */
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0));
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= (1ULL << 9) | (1ULL << 10);               /* FXSAVE и SSE */
    __asm__ volatile("mov %0, %%cr4" : : "r"(cr4));
    wrmsr(0xC0000080, rdmsr(0xC0000080) | 1);        /* EFER.SCE */
    wrmsr(0xC0000081, (0x10ULL << 48) | (0x08ULL << 32));
    wrmsr(0xC0000082, (uint64_t)linux_entry);
    wrmsr(0xC0000084, 0x700);                        /* гасим TF, IF, DF */
}

static struct lproc *by_cr3(uint64_t cr3) {
    for (int i = 0; i < SLOTS; i++)
        if (lprocs[i].used && lprocs[i].cr3 == cr3) return &lprocs[i];
    return 0;
}

void linux_switch(uint64_t cr3, uint64_t rsp0) {
    linux_kstack = rsp0 & ~15ULL;
    struct lproc *l = cr3 ? by_cr3(cr3) : 0;
    if (!l) return;
    wrmsr(0xC0000100, l->fsbase);                    /* TLS */
    if (fpu_owner != l) {                            /* ядро SSE не использует */
        if (fpu_owner) __asm__ volatile("fxsave64 %0" : "=m"(fpu_owner->fpu));
        __asm__ volatile("fxrstor64 %0" : : "m"(l->fpu));
        fpu_owner = l;
    }
}

/* ---- Память процесса ---- */

static uint64_t *pte(uint64_t va) {
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    uint64_t *t = (uint64_t *)(cr3 & ~0xFFFULL);
    for (int shift = 39; ; shift -= 9) {
        uint64_t *e = &t[(va >> shift) & 511];
        if (shift == 12) return e;
        if (!(*e & 1)) return 0;
        t = (uint64_t *)(*e & 0x000FFFFFFFFFF000ULL);
    }
}

static int ok(uint64_t a, uint64_t len) {
    if (a < BASE || len > (64u << 20) || a + len < a || a + len > BASE + 0x40000000ULL) return 0;
    for (uint64_t p = a & ~(uint64_t)(PAGE - 1); p < a + len; p += PAGE) {
        uint64_t *e = pte(p);
        if (!e || (*e & 5) != 5) return 0;
    }
    return 1;
}
#define U(a) ((void *)(uintptr_t)(a))

static int str_in(char *dst, uint64_t a, int max) {
    for (int i = 0; i < max; i++) {
        if (!ok(a + i, 1)) return -EFAULT;
        if (!(dst[i] = *(char *)U(a + i))) return 0;
    }
    return -EINVAL;
}

static void copy(void *d, const void *s, uint32_t n) {
    uint8_t *a = d;
    const uint8_t *b = s;
    while (n--) *a++ = *b++;
}
static void zero(void *d, uint32_t n) { uint8_t *a = d; while (n--) *a++ = 0; }

static void shm_unref(struct shm *s) {
    if (!s || --s->refs) return;
    for (int i = 0; i < SHM_PAGES; i++)
        if (s->page[i]) { proc_page_free(s->page[i]); s->page[i] = 0; }
}

static int shm_resize(struct shm *s, uint64_t size) {
    if (size > SHM_PAGES * PAGE) return -ENOMEM;
    for (uint32_t i = 0; i < (size + PAGE - 1) / PAGE; i++)
        if (!s->page[i] && !(s->page[i] = proc_page(SHM_OWNER))) return -ENOMEM;
    s->size = size;
    return 0;
}

static int map_fresh(struct lproc *l, int slot, uint64_t va, uint64_t len) {
    uint64_t *pml4 = (uint64_t *)l->cr3;
    for (uint64_t o = 0; o < len; o += PAGE)
        if (!proc_map(slot, pml4, va + o)) return -ENOMEM;
    return 0;
}

static int64_t do_mmap(struct lproc *l, int slot, uint64_t len, int flags, struct file *f,
                       uint64_t off) {
    if (!len || len > (32u << 20) || (off & (PAGE - 1))) return -EINVAL;
    if (flags & 0x10) return -EINVAL;                /* MAP_FIXED не поддержан */
    len = (len + PAGE - 1) & ~(uint64_t)(PAGE - 1);
    int m = 0;
    while (m < MAPS && l->maps[m].pages) m++;
    if (m == MAPS || l->map_next + len > MAP_BASE + 0x10000000ULL) return -ENOMEM;
    uint64_t va = l->map_next;
    struct shm *shared = f && f->type == F_SHM && (flags & 1) ? f->shm : 0;
    if (shared) {
        /* вычитанием, а не off + len: сумма переполняется */
        uint64_t max = (shared->size + PAGE - 1) & ~(uint64_t)(PAGE - 1);
        if (off > max || len > max - off) return -EINVAL;
        /* таблицы создаём через proc_map, потом подменяем страницу на общую */
        for (uint64_t o = 0; o < len; o += PAGE) {
            if (!proc_map(slot, (uint64_t *)l->cr3, va + o)) return -ENOMEM;
            uint64_t *e = pte(va + o);
            proc_page_free((void *)(uintptr_t)(*e & ~0xFFFULL));
            *e = (uint64_t)(uintptr_t)shared->page[(off + o) / PAGE] | 7;
            __asm__ volatile("invlpg (%0)" : : "r"(va + o) : "memory");
        }
        shared->refs++;
    } else {
        if (map_fresh(l, slot, va, len)) return -ENOMEM;
        if (f) {                                     /* частная копия файла */
            const uint8_t *src = f->type == F_DISK ? f->data : 0;
            for (uint64_t o = 0; o < len; o++) {
                if (src && off + o < f->size) *(uint8_t *)U(va + o) = src[off + o];
                else if (f->type == F_SHM && off + o < f->shm->size)
                    *(uint8_t *)U(va + o) =
                        ((uint8_t *)f->shm->page[(off + o) / PAGE])[(off + o) % PAGE];
            }
        }
    }
    l->maps[m] = (struct map){ va, len / PAGE, shared };
    l->map_next = va + len + PAGE;                   /* пустая страница-граница */
    return va;
}

static int do_munmap(struct lproc *l, uint64_t va) {
    for (int m = 0; m < MAPS; m++) {
        struct map *p = &l->maps[m];
        if (!p->pages || p->va != va) continue;      /* только целиком */
        for (uint32_t i = 0; i < p->pages; i++) {
            uint64_t *e = pte(va + i * PAGE);
            if (!e || !(*e & 1)) continue;
            if (!p->shm) proc_page_free((void *)(uintptr_t)(*e & ~0xFFFULL));
            *e = 0;
            __asm__ volatile("invlpg (%0)" : : "r"(va + i * PAGE) : "memory");
        }
        shm_unref(p->shm);
        p->pages = 0;
        return 0;
    }
    return 0;
}

/* ---- Файлы ---- */

static struct file *file_new(int type) {
    for (int i = 0; i < FILES; i++)
        if (files[i].type == F_FREE) {
            zero(&files[i], sizeof(files[i]));
            files[i].type = type;
            if ((type == F_PIPE || type == F_SOCK) && !(files[i].ring = kmalloc(RING))) {
                files[i].type = F_FREE;
                return 0;
            }
            return &files[i];
        }
    return 0;
}

static void file_unref(struct file *f) {
    if (!f || --f->refs > 0) return;
    if (f->type == F_DISK) {
        if (f->dirty) vfs_write_file(f->path, f->data, f->size, 1);
        if (f->data) kfree(f->data);
    }
    if (f->peer) f->peer->peer = 0;
    for (int i = 0; i < f->npassed; i++) file_unref(f->passed[i]);
    for (int i = 0; i < f->pending; i++) { f->backlog[i]->refs = 1; file_unref(f->backlog[i]); }
    if (f->ring) kfree(f->ring);
    shm_unref(f->shm);
    f->type = F_FREE;
    for (int i = 0; i < FILES; i++)      /* убрать из всех epoll */
        for (int k = 0; files[i].type == F_EPOLL && k < WATCHES; k++)
            if (files[i].watch[k].f == f) files[i].watch[k].f = 0;
}

static int fd_new(struct lproc *l, struct file *f, int from) {
    for (int i = from; i < FDS; i++)
        if (!l->fd[i]) { l->fd[i] = f; f->refs++; return i; }
    return -EMFILE;
}

/* Дать дескриптор свежему файлу; не вышло — освободить. */
static int fd_give(struct lproc *l, struct file *f) {
    int n = fd_new(l, f, 0);
    if (n < 0) { f->refs = 1; file_unref(f); }
    return n;
}

static int64_t do_open(struct lproc *l, const char *path, int flags) {
    char abs[VFS_PATH_MAX];
    int i = 0;
    if (path[0] != '/') {                            /* относительно cwd */
        const char *w = vfs_getcwd();
        while (w[i] && i < VFS_PATH_MAX - 2) { abs[i] = w[i]; i++; }
        if (i > 1) abs[i++] = '/';
    }
    for (int k = 0; path[k] && i < VFS_PATH_MAX - 1; k++) abs[i++] = path[k];
    abs[i] = 0;
    const char *name = devfs_name(abs);
    if (name && name[0]) {
        int minor, type = devfs_lookup(name, &minor);
        if (!type) return -ENOENT;
        struct file *x = file_new(type == DEV_FB ? F_FB : type == DEV_TTY ? F_CONSOLE : F_DEV);
        if (!x) return -EMFILE;
        x->flags = flags;
        x->dev = type;
        x->minor = minor;
        return fd_give(l, x);
    }
    struct vfs_node n;
    int exists = vfs_stat(path, &n) == VFS_OK;
    if (!exists && !(flags & O_CREAT)) return -ENOENT;
    if (exists && n.is_dir && (flags & O_ACCMODE)) return -21;    /* EISDIR */
    struct file *f = file_new(exists && n.is_dir ? F_DIR : F_DISK);
    if (!f) return -EMFILE;
    f->flags = flags;
    for (i = 0; i < 107 && abs[i]; i++) f->path[i] = abs[i];
    if (f->type == F_DIR) return fd_give(l, f);
    if (exists && !(flags & O_TRUNC)) {
        void *d = 0;
        uint32_t len = 0;
        if (vfs_read_file(path, &d, &len) != VFS_OK) { f->type = F_FREE; return -EIO; }
        f->data = d;
        f->size = f->cap = len;
    }
    if (!exists || (flags & O_TRUNC)) {
        if (vfs_write_file(path, "", 0, 1) < 0) { f->type = F_FREE; return -EIO; }
    }
    return fd_give(l, f);
}

static uint32_t ring_used(struct file *f) { return (f->head - f->tail) % RING; }

/* Записать в очередь получателя; сколько влезло. */
static uint32_t ring_put(struct file *to, const uint8_t *src, uint32_t n) {
    uint32_t done = 0;
    while (done < n && ring_used(to) < RING - 1) {
        to->ring[to->head] = src[done++];
        to->head = (to->head + 1) % RING;
    }
    return done;
}

static int64_t do_write(struct file *f, const uint8_t *src, uint32_t n) {
    if (f->type == F_EVENT) {
        if (n < 8) return -EINVAL;
        uint64_t add = *(const uint64_t *)src;
        if (add > ~0ULL - 1 - f->count) return -EAGAIN;  /* без ожидания читателя */
        f->count += add;
        return 8;
    }
    if (f->type == F_CONSOLE) {
        for (uint32_t i = 0; i < n; ) {
            char line[128];
            uint32_t k = 0;
            while (k < 127 && i < n) line[k++] = src[i++];
            line[k] = 0;
            print_string(line);
        }
        return n;
    }
    if (f->type == F_DEV) {
        int w = devfs_write(f->dev, src, n);
        return w >= 0 ? w : w == VFS_ENOSPC ? -28 : -EPERM;
    }
    if (f->type == F_FB) {
        int w = gfx_fb_write(f->pos, src, n);
        if (w < 0) return -16;                       /* EBUSY: экран у zserver */
        f->pos += w;
        return w;
    }
    if (f->type == F_PIPE || f->type == F_SOCK) {
        uint32_t done = 0;
        while (done < n) {
            if (!f->peer) return done ? (int64_t)done : f->was_connected ? -EPIPE : -ENOTCONN;
            done += ring_put(f->peer, src + done, n - done);
            if (done < n) {
                if (f->flags & O_NONBLOCK) return done ? (int64_t)done : -EAGAIN;
                sched_sleep_ms(5);
            }
        }
        return done;
    }
    if (f->type == F_DISK) {
        if (!(f->flags & O_ACCMODE)) return -EBADF;
        if (f->flags & O_APPEND) f->pos = f->size;
        uint64_t end = (uint64_t)f->pos + n;
        if (end > (1u << 20)) return -ENOMEM;
        if (end > f->cap) {
            uint32_t cap = (end + 4095) & ~4095u;
            uint8_t *d = kmalloc(cap);
            if (!d) return -ENOMEM;
            zero(d, cap);
            if (f->data) { copy(d, f->data, f->size); kfree(f->data); }
            f->data = d;
            f->cap = cap;
        }
        copy(f->data + f->pos, src, n);
        f->pos = end;
        if (end > f->size) f->size = end;
        f->dirty = 1;
        return n;
    }
    return -EINVAL;
}

/* getdents64: f->pos — номер записи в каталоге. */
static int64_t do_getdents(struct file *f, uint8_t *dst, uint32_t n) {
    uint32_t done = 0;
    struct vfs_node node;
    int r;
    while ((r = vfs_readdir(f->path, f->pos, &node)) == 1) {
        int len = 0;
        while (len < VFS_NAME_MAX - 1 && node.name[len]) len++;
        uint32_t rec = (19 + len + 1 + 7) & ~7u;    /* ino, off, reclen, type, name */
        if (done + rec > n) return done ? (int64_t)done : -EINVAL;
        uint8_t *d = dst + done;
        zero(d, rec);
        *(uint64_t *)d = f->pos + 1;                /* 0 значит «пустая запись» */
        *(uint64_t *)(d + 8) = ++f->pos;
        *(uint16_t *)(d + 16) = rec;
        d[18] = node.is_dir ? 4 : 8;                /* DT_DIR, DT_REG */
        copy(d + 19, node.name, len);
        done += rec;
    }
    return r < 0 ? -EIO : (int64_t)done;
}

/* Канонический режим: эхо, Backspace, строка по Enter, Ctrl+D — конец ввода. */
static char tty_line[256];
static uint32_t tty_len, tty_pos;

static int64_t tty_read(struct file *f, uint8_t *dst, uint32_t n) {
    if (!n) return 0;
    while (tty_pos == tty_len) {
        tty_pos = tty_len = 0;
        for (;;) {
            char c = keyboard_read();
            if (!c) {
                if (f->flags & O_NONBLOCK) return -EAGAIN;
                sched_sleep_ms(10);
                continue;
            }
            if (c == 4) {                            /* Ctrl+D */
                if (!tty_len) return 0;
                break;
            }
            if (c == '\b') {
                if (tty_len) { tty_len--; print_string("\b"); }
                continue;
            }
            if ((uint8_t)c < 32 && c != '\n' && c != '\t') continue;
            if (c != '\n' && tty_len >= sizeof(tty_line) - 1) continue;
            tty_line[tty_len++] = c;
            char echo[2] = { c, 0 };
            print_string(echo);
            if (c == '\n') break;
        }
    }
    uint32_t done = 0;
    while (done < n && tty_pos < tty_len) dst[done++] = tty_line[tty_pos++];
    return done;
}

/* Сколько раз сработал таймер с прошлого чтения. */
static uint64_t expired(struct file *f) {
    uint64_t now = sched_ticks();
    if (!f->next || now < f->next) return 0;
    return f->interval ? (now - f->next) / f->interval + 1 : 1;
}

static int64_t do_read(struct file *f, uint8_t *dst, uint32_t n) {
    if (f->type == F_SIGNAL) return -EAGAIN;         /* сигналов в ядре нет */
    if (f->type == F_EVENT || f->type == F_TIMER) {
        if (n < 8) return -EINVAL;
        uint64_t v;
        while (!(v = f->type == F_EVENT ? f->count : expired(f))) {
            if (f->flags & O_NONBLOCK) return -EAGAIN;
            sched_sleep_ms(5);
        }
        if (f->type == F_TIMER) f->next = f->interval ? f->next + v * f->interval : 0;
        else if (f->flags & 1) { v = 1; f->count--; }    /* EFD_SEMAPHORE */
        else f->count = 0;
        *(uint64_t *)dst = v;
        return 8;
    }
    if (f->type == F_DIR) return -21;
    if (f->type == F_CONSOLE) return tty_read(f, dst, n);
    if (f->type == F_DEV) {
        int r = devfs_read(f->dev, f->minor, f->pos, dst, n);
        if (r < 0) return -EIO;
        f->pos += r;
        return r;
    }
    if (f->type == F_PIPE || f->type == F_SOCK) {
        while (!ring_used(f) && n) {
            if (!f->peer) return f->was_connected ? 0 : -ENOTCONN;
            if (f->flags & O_NONBLOCK) return -EAGAIN;
            sched_sleep_ms(5);
        }
        uint32_t done = 0;
        while (done < n && ring_used(f)) {
            dst[done++] = f->ring[f->tail];
            f->tail = (f->tail + 1) % RING;
        }
        return done;
    }
    if (f->type == F_DISK) {
        if (f->pos >= f->size) return 0;
        if (n > f->size - f->pos) n = f->size - f->pos;
        copy(dst, f->data + f->pos, n);
        f->pos += n;
        return n;
    }
    return -EINVAL;
}

struct iovec { uint64_t base, len; };

static int64_t vectors(struct file *f, uint64_t iov, uint64_t count, int write) {
    if (count > 64 || !ok(iov, count * 16)) return -EFAULT;
    int64_t total = 0;
    for (uint64_t i = 0; i < count; i++) {
        struct iovec v = ((struct iovec *)U(iov))[i];
        if (!v.len) continue;
        if (!ok(v.base, v.len)) return total ? total : -EFAULT;
        int64_t r = write ? do_write(f, U(v.base), v.len) : do_read(f, U(v.base), v.len);
        if (r < 0) return total ? total : r;
        total += r;
        if ((uint64_t)r < v.len) break;
    }
    return total;
}

/* ---- Сокеты ---- */

static void pair(struct file *a, struct file *b) {
    a->peer = b;
    b->peer = a;
    a->was_connected = b->was_connected = 1;
}

struct msghdr { uint64_t name; uint32_t namelen, p0; uint64_t iov, iovlen, control, controllen;
                int flags, p1; };
struct cmsg { uint32_t len, pad; int level, type; int fd[]; };

static int64_t do_sendmsg(struct lproc *l, struct file *f, uint64_t um) {
    if (!ok(um, sizeof(struct msghdr))) return -EFAULT;
    struct msghdr m = *(struct msghdr *)U(um);
    uint32_t clen = (uint32_t)m.controllen;
    if (clen >= 16) {
        if (!ok(m.control, clen)) return -EFAULT;
        struct cmsg *c = U(m.control);
        if (c->level == 1 && c->type == 1 && c->len >= 16 && c->len <= clen) {
            if (!f->peer) return -ENOTCONN;
            int n = (c->len - 16) / 4;
            if (n > 8 - f->peer->npassed) return -EAGAIN;
            for (int i = 0; i < n; i++)
                if (c->fd[i] < 0 || c->fd[i] >= FDS || !l->fd[c->fd[i]]) return -EBADF;
            for (int i = 0; i < n; i++) {
                struct file *x = l->fd[c->fd[i]];
                x->refs++;
                f->peer->passed[f->peer->npassed++] = x;
            }
        }
    }
    return vectors(f, m.iov, (uint32_t)m.iovlen, 1);
}

static int64_t do_recvmsg(struct lproc *l, struct file *f, uint64_t um) {
    if (!ok(um, sizeof(struct msghdr))) return -EFAULT;
    struct msghdr *m = U(um);
    int64_t r = vectors(f, m->iov, (uint32_t)m->iovlen, 0);
    if (r < 0) return r;
    uint32_t room = (uint32_t)m->controllen, used = 0;
    if (f->npassed && room >= 20 && ok(m->control, room)) {
        struct cmsg *c = U(m->control);
        int n = 0;
        while (n < f->npassed && 16 + (n + 1) * 4 <= (int)room) {
            int fd = fd_new(l, f->passed[n], 0);
            if (fd < 0) break;
            c->fd[n++] = fd;
        }
        for (int i = 0; i < f->npassed; i++) file_unref(f->passed[i]);
        f->npassed = 0;
        c->len = 16 + n * 4;
        c->pad = 0;
        c->level = 1;
        c->type = 1;
        used = (c->len + 7) & ~7u;
        if (used > room) used = room;
    }
    m->controllen = used;
    m->flags = 0;
    return r;
}

/* ---- poll ---- */

static int ready(struct file *f, int want) {
    int r = 0;
    if (f->type == F_PIPE || f->type == F_SOCK) {
        if (f->listening) return f->pending ? want & 1 : 0;
        if (ring_used(f) || (!f->peer && f->was_connected)) r |= 1;
        if (f->peer && ring_used(f->peer) < RING - 1) r |= 4;
        if (!f->peer && f->was_connected) r |= 0x10;
    } else if (f->type == F_EVENT) r = (f->count ? 1 : 0) | 4;
    else if (f->type == F_TIMER) r = expired(f) ? 1 : 0;
    else if (f->type == F_SIGNAL || f->type == F_EPOLL) r = 0;
    else r = 1 | 4;
    return r & (want | 0x18);
}

struct pollfd { int fd; short events, revents; };

static int64_t do_poll(struct lproc *l, uint64_t ufds, uint64_t n, int64_t ms) {
    if (n > FDS || !ok(ufds, n * 8)) return -EFAULT;
    struct pollfd *p = U(ufds);
    uint32_t start = sched_ticks();
    for (;;) {
        int hits = 0;
        for (uint64_t i = 0; i < n; i++) {
            p[i].revents = 0;
            if (p[i].fd < 0) continue;
            struct file *f = p[i].fd < FDS ? l->fd[p[i].fd] : 0;
            p[i].revents = f ? ready(f, p[i].events) : 0x20;
            hits += !!p[i].revents;
        }
        if (hits || (ms >= 0 && (int64_t)(sched_ticks() - start) * 10 >= ms)) return hits;
        sched_sleep_ms(5);
    }
}

/* ---- epoll, eventfd, timerfd ---- */

struct epoll_ev { uint32_t events; uint64_t data; } __attribute__((packed));

static int64_t do_epoll_ctl(struct lproc *l, struct file *ep, int op, uint64_t fd,
                            uint64_t uev) {
    struct file *f = fd < FDS ? l->fd[fd] : 0;
    if (!f) return -EBADF;
    if (ep->type != F_EPOLL || f == ep) return -EINVAL;
    struct watch *w = 0, *empty = 0;
    for (int i = 0; i < WATCHES; i++) {
        if (ep->watch[i].f == f && ep->watch[i].fd == (int)fd) w = &ep->watch[i];
        else if (!ep->watch[i].f && !empty) empty = &ep->watch[i];
    }
    if (op == 2) { if (!w) return -ENOENT; w->f = 0; return 0; }       /* DEL */
    if (op != 1 && op != 3) return -EINVAL;
    if (!ok(uev, sizeof(struct epoll_ev))) return -EFAULT;
    if (op == 1 && w) return -EEXIST;
    if (op == 3 && !w) return -ENOENT;
    if (!w && !(w = empty)) return -ENOMEM;
    struct epoll_ev e = *(struct epoll_ev *)U(uev);
    *w = (struct watch){ f, fd, e.events, e.data };
    return 0;
}

/* Только срабатывание по уровню и EPOLLONESHOT; EPOLLET не поддержан. */
static int64_t do_epoll_wait(struct file *ep, uint64_t uev, int max, int ms) {
    if (ep->type != F_EPOLL || max <= 0) return -EINVAL;
    if (max > WATCHES) max = WATCHES;
    if (!ok(uev, max * sizeof(struct epoll_ev))) return -EFAULT;
    struct epoll_ev *out = U(uev);
    uint32_t start = sched_ticks();
    for (;;) {
        int hits = 0;
        for (int i = 0; i < WATCHES && hits < max; i++) {
            struct watch *w = &ep->watch[i];
            if (!w->f || !(w->events & 0x3FFFFFFF)) continue;
            int r = ready(w->f, w->events & 0x1F);
            if (!r) continue;
            out[hits].events = r;
            out[hits++].data = w->data;
            if (w->events & (1u << 30)) w->events &= 1u << 30;
        }
        if (hits || (ms >= 0 && (int64_t)(sched_ticks() - start) * 10 >= ms)) return hits;
        sched_sleep_ms(5);
    }
}

static int64_t new_event_file(struct lproc *l, int type, int flags, uint64_t count) {
    struct file *f = file_new(type);
    if (!f) return -EMFILE;
    f->flags = flags;
    f->count = count;
    return fd_give(l, f);
}

/* itimerspec: {interval сек, нс; value сек, нс} */
static uint64_t to_ticks(const uint64_t *ts) {
    uint64_t sec = ts[0] > (1ULL << 32) ? 1ULL << 32 : ts[0];
    return sec * 100 + (ts[1] + 9999999) / 10000000;
}

static int64_t do_settime(struct file *f, int flags, uint64_t unew, uint64_t uold) {
    if (f->type != F_TIMER) return -EINVAL;
    if (!ok(unew, 32) || (uold && !ok(uold, 32))) return -EFAULT;
    uint64_t v[4];
    copy(v, U(unew), 32);
    if (uold) {
        uint64_t now = sched_ticks(), left = f->next > now ? f->next - now : 0;
        uint64_t o[4] = { f->interval / 100, f->interval % 100 * 10000000,
                          left / 100, left % 100 * 10000000 };
        copy(U(uold), o, 32);
    }
    f->interval = to_ticks(v);
    uint64_t value = to_ticks(v + 2);
    f->next = !value ? 0 : (flags & 1) ? value : sched_ticks() + value;
    return 0;
}

/* ---- Диспетчер ---- */

static void fill_stat(uint64_t u, uint32_t mode, uint64_t size) {
    zero(U(u), 144);
    *(uint64_t *)U(u + 16) = 1;
    *(uint32_t *)U(u + 24) = mode;
    *(uint64_t *)U(u + 48) = size;
    *(uint64_t *)U(u + 56) = PAGE;
}

static int is_dev(const char *p) {
    const char *name = devfs_name(p);
    return name && name[0];
}

static int64_t path_stat(uint64_t upath, uint64_t ust) {
    char path[108];
    struct vfs_node n;
    if (str_in(path, upath, sizeof(path)) || !ok(ust, 144)) return -EFAULT;
    if (vfs_stat(path, &n) != VFS_OK) return -ENOENT;
    fill_stat(ust, n.is_dir ? 040755 : is_dev(path) ? 020666 : 0100755, n.size);
    return 0;
}

static int64_t dispatch(struct lproc *l, int slot, struct lx_regs *r) {
    uint64_t a = r->rdi, b = r->rsi, c = r->rdx, d = r->r10, e = r->r8, g = r->r9;
    uint64_t n = r->rax;
    struct file *f = a < FDS ? l->fd[a] : 0;
    char path[108];

    switch (n) {
    case 0:  if (!f) return -EBADF; return ok(b, c) ? do_read(f, U(b), c) : -EFAULT;
    case 1:  if (!f) return -EBADF; return ok(b, c) ? do_write(f, U(b), c) : -EFAULT;
    case 19: if (!f) return -EBADF; return vectors(f, b, c, 0);
    case 20: if (!f) return -EBADF; return vectors(f, b, c, 1);
    case 2:  return str_in(path, a, sizeof(path)) ? -EFAULT : do_open(l, path, b);
    case 257: return str_in(path, b, sizeof(path)) ? -EFAULT : do_open(l, path, c);
    case 3:  if (!f) return -EBADF; l->fd[a] = 0; file_unref(f); return 0;
    case 4: case 6: return path_stat(a, b);
    case 262:
        if (str_in(path, b, sizeof(path))) return -EFAULT;
        if (path[0]) return path_stat(b, c);
        /* fall through: AT_EMPTY_PATH */
        b = c;
    case 5:
        if (!f) return -EBADF;
        if (!ok(b, 144)) return -EFAULT;
        fill_stat(b, f->type == F_DIR ? 040755 : f->type == F_DISK || f->type == F_SHM ? 0100644 : f->type == F_PIPE ? 010600
                     : f->type == F_SOCK ? 0140600 : 020600,
                  f->type == F_SHM ? f->shm->size : f->size);
        return 0;
    case 7:  return do_poll(l, a, b, (int)c);
    case 271: {
        int64_t ms = -1;
        if (c) {
            if (!ok(c, 16)) return -EFAULT;
            ms = ((uint64_t *)U(c))[0] * 1000 + ((uint64_t *)U(c))[1] / 1000000;
        }
        return do_poll(l, a, b, ms);
    }
    case 217:
        if (!f) return -EBADF;
        if (f->type != F_DIR) return -20;                        /* ENOTDIR */
        if (!ok(b, c)) return -EFAULT;
        return do_getdents(f, U(b), c);
    case 8: {
        if (!f) return -EBADF;
        if (f->type != F_DISK && f->type != F_SHM && f->type != F_DEV) return -ESPIPE;
        int64_t pos = (int64_t)b + (c == 1 ? f->pos : c == 2 ? (f->type == F_SHM ? f->shm->size
                                                                : f->size) : 0);
        if (c > 2 || pos < 0 || pos > (1 << 24)) return -EINVAL;
        return f->pos = pos;
    }
    case 9: {
        struct file *src = (d & 0x20) || e >= FDS ? 0 : l->fd[e];
        if (!(d & 0x20) && !src) return -EBADF;
        return do_mmap(l, slot, b, d, src, g);
    }
    case 10: return 0;                               /* права пока не различаем */
    case 11: return do_munmap(l, a);
    case 12:
        if (a >= BRK_BASE && a <= BRK_BASE + (32u << 20)) {
            while (l->brk_end < a) {
                if (map_fresh(l, slot, l->brk_end, PAGE)) return l->brk;
                l->brk_end += PAGE;
            }
            l->brk = a;
        }
        return l->brk;
    case 13: case 14: case 28: case 54: case 131: return 0;   /* сигналы и madvise */
    case 16:
        if (!f) return -EBADF;
        if (f->type == F_FB && b == 0x4600) {        /* FBIOGET_VSCREENINFO */
            if (!ok(c, 160)) return -EFAULT;
            struct ac_fb s;
            gfx_size(&s);
            uint32_t *v = U(c);
            for (int i = 0; i < 40; i++) v[i] = 0;
            v[0] = v[2] = s.width; v[1] = v[3] = s.height; v[6] = 32;
            return 0;
        }
        if (f->type != F_CONSOLE || b != 0x5413 || !ok(c, 8)) return -ENOTTY;
        ((uint16_t *)U(c))[0] = 25; ((uint16_t *)U(c))[1] = 80;
        ((uint32_t *)U(c))[1] = 0;
        return 0;
    case 21: return str_in(path, a, sizeof(path)) ? -EFAULT
                    : vfs_stat(path, &(struct vfs_node){0}) == VFS_OK ? 0 : -ENOENT;
    case 22: case 293: {
        if (!ok(a, 8)) return -EFAULT;
        struct file *rd = file_new(F_PIPE), *wr = rd ? (rd->refs = 1, file_new(F_PIPE)) : 0;
        if (!wr) { if (rd) file_unref(rd); return -EMFILE; }
        rd->refs = 0;
        pair(rd, wr);
        if (n == 293) rd->flags = wr->flags = b & O_NONBLOCK;
        int x = fd_give(l, rd), y = fd_give(l, wr);
        if (x < 0 || y < 0) return -EMFILE;
        ((int *)U(a))[0] = x; ((int *)U(a))[1] = y;
        return 0;
    }
    case 24: sched_sleep_ms(1); return 0;
    case 213: case 291: return new_event_file(l, F_EPOLL, 0, 0);
    case 233: if (!f) return -EBADF; return do_epoll_ctl(l, f, b, c, d);
    case 232: case 281: if (!f) return -EBADF; return do_epoll_wait(f, b, (int)c, (int)d);
    case 284: return new_event_file(l, F_EVENT, 0, (uint32_t)a);
    case 290: return new_event_file(l, F_EVENT, b & (O_NONBLOCK | 1), (uint32_t)a);
    case 283: return new_event_file(l, F_TIMER, b & O_NONBLOCK, 0);
    case 286: if (!f) return -EBADF; return do_settime(f, b, c, d);
    case 282: case 289:                              /* заглушка: не срабатывает */
        if ((int)a != -1) return f && f->type == F_SIGNAL ? (int64_t)a : -EINVAL;
        return new_event_file(l, F_SIGNAL, n == 289 ? d & O_NONBLOCK : 0, 0);
    case 55:                                         /* SO_PEERCRED */
        if (!f || f->type != F_SOCK) return -ENOTSOCK;
        if (b != 1 || c != 17 || !ok(d, 12) || !ok(e, 4)) return -EINVAL;
        ((int *)U(d))[0] = 1; ((int *)U(d))[1] = 0; ((int *)U(d))[2] = 0;
        *(uint32_t *)U(e) = 12;
        return 0;
    case 73: return f ? 0 : -EBADF;                  /* flock: один пользователь */
    case 32: if (!f) return -EBADF; return fd_new(l, f, 0);
    case 33: case 292:
        if (!f || b >= FDS) return -EBADF;
        if (a == b) return b;
        if (l->fd[b]) file_unref(l->fd[b]);
        l->fd[b] = f;
        f->refs++;
        return b;
    case 35: case 230: {
        uint64_t ts = n == 35 ? a : c;
        if (!ok(ts, 16)) return -EFAULT;
        uint64_t *t = U(ts);
        uint64_t ms = t[0] * 1000 + t[1] / 1000000;
        if (n == 230 && (b & 1)) {                   /* абсолютное время */
            uint64_t now = (uint64_t)sched_ticks() * 10;
            ms = ms > now ? ms - now : 0;
        }
        sched_sleep_ms(ms > 100000 ? 100000 : ms);
        return 0;
    }
    case 39: case 110: case 186: case 218: return n == 110 ? 1 : slot + 1;
    case 41:
        if (a != 1 || (b & 15) != 1) return -EINVAL; /* только AF_UNIX STREAM */
        {
            struct file *s = file_new(F_SOCK);
            if (!s) return -EMFILE;
            s->flags = b & O_NONBLOCK;
            return fd_give(l, s);
        }
    case 49: case 42: {
        if (!f || f->type != F_SOCK) return -ENOTSOCK;
        if (c < 3 || c > 110 || !ok(b, c) || *(uint16_t *)U(b) != 1) return -EINVAL;
        zero(path, sizeof(path));
        for (uint64_t i = 0; i + 2 < c && i < 107; i++)
            if (!(path[i] = *(char *)U(b + 2 + i))) break;
        struct file *srv = 0;
        for (int i = 0; i < FILES && !srv; i++)
            if (files[i].type == F_SOCK && files[i].path[0]) {
                int k = 0;
                while (path[k] && path[k] == files[i].path[k]) k++;
                if (!path[k] && !files[i].path[k]) srv = &files[i];
            }
        if (n == 49) {
            if (srv) return -EADDRINUSE;
            copy(f->path, path, sizeof(path));
            return 0;
        }
        if (!srv || !srv->listening || srv->pending == 4) return -ECONNREFUSED;
        /* повторный connect оставил бы у старого партнёра висячий peer */
        if (f->was_connected || f->listening) return -EISCONN;
        struct file *s = file_new(F_SOCK);
        if (!s) return -ENOMEM;
        pair(f, s);
        srv->backlog[srv->pending++] = s;
        return 0;
    }
    case 50:
        if (!f || !f->path[0]) return -EINVAL;
        f->listening = 1;
        return 0;
    case 43: case 288: {
        if (!f || !f->listening) return -EINVAL;
        while (!f->pending) {
            if (f->flags & O_NONBLOCK) return -EAGAIN;
            sched_sleep_ms(5);
        }
        struct file *s = f->backlog[0];
        for (int i = 1; i < f->pending; i++) f->backlog[i - 1] = f->backlog[i];
        f->pending--;
        if (n == 288) s->flags = d & O_NONBLOCK;
        if (b && c && ok(c, 4)) *(uint32_t *)U(c) = 0;
        return fd_give(l, s);
    }
    case 44: case 45: case 46: case 47: {
        if (!f) return -EBADF;
        uint64_t mf = n >= 46 ? c : d;               /* флаги вызова */
        int old = f->flags;
        if (mf & 0x40) f->flags |= O_NONBLOCK;       /* MSG_DONTWAIT */
        int64_t res = n == 46 ? do_sendmsg(l, f, b) : n == 47 ? do_recvmsg(l, f, b)
                    : !ok(b, c) ? -EFAULT : n == 44 ? do_write(f, U(b), c) : do_read(f, U(b), c);
        f->flags = old;
        return res;
    }
    case 48: if (!f) return -EBADF; if (f->peer) { f->peer->peer = 0; f->peer = 0; } return 0;
    case 53: {
        if (a != 1 || (b & 15) != 1 || !ok(d, 8)) return -EINVAL;
        struct file *x = file_new(F_SOCK), *y = x ? (x->refs = 1, file_new(F_SOCK)) : 0;
        if (!y) { if (x) file_unref(x); return -EMFILE; }
        x->refs = 0;
        pair(x, y);
        x->flags = y->flags = b & O_NONBLOCK;
        int i = fd_give(l, x), j = fd_give(l, y);
        if (i < 0 || j < 0) return -EMFILE;
        ((int *)U(d))[0] = i; ((int *)U(d))[1] = j;
        return 0;
    }
    case 60: case 231: case 200: case 234: proc_exit(); return 0;
    case 63: {
        if (!ok(a, 390)) return -EFAULT;
        zero(U(a), 390);
        const char *v[] = { "LibreAcronium", "acronium", AC_VERSION, "#1", "x86_64" };
        for (int i = 0; i < 5; i++)
            for (int k = 0; v[i][k]; k++) ((char *)U(a))[i * 65 + k] = v[i][k];
        return 0;
    }
    case 72:
        if (!f) return -EBADF;
        if (b == 0 || b == 1030) return fd_new(l, f, c < FDS ? c : 0);
        if (b == 1 || b == 2) return 0;              /* CLOEXEC: execve нет */
        if (b == 3) return f->flags;
        if (b == 4) { f->flags = (f->flags & O_ACCMODE) | (c & (O_NONBLOCK | O_APPEND)); return 0; }
        return -EINVAL;
    case 77: if (!f || f->type != F_SHM) return -EINVAL; return shm_resize(f->shm, b);
    case 79: {
        if (!b) return -EINVAL;
        if (!ok(a, b)) return -EFAULT;
        const char *w = vfs_getcwd();
        uint64_t i = 0;
        for (; w[i] && i + 1 < b; i++) ((char *)U(a))[i] = w[i];
        ((char *)U(a))[i] = 0;
        return i + 1;
    }
    case 83: return str_in(path, a, sizeof(path)) ? -EFAULT : vfs_mkdir(path) ? -EIO : 0;
    case 87: return str_in(path, a, sizeof(path)) ? -EFAULT : vfs_unlink(path) ? -ENOENT : 0;
    case 96: case 228: {
        uint64_t u = n == 96 ? a : b;
        if (!ok(u, 16)) return -EFAULT;
        uint64_t t = sched_ticks();                  /* от загрузки: часов RTC нет */
        ((uint64_t *)U(u))[0] = t / 100;
        ((uint64_t *)U(u))[1] = (t % 100) * (n == 96 ? 10000 : 10000000);
        return 0;
    }
    case 102: case 104: case 107: case 108: return 0;
    case 158:
        if (a == 0x1002 && b < 0x800000000000ULL) { l->fsbase = b; wrmsr(0xC0000100, b); return 0; }
        return -EINVAL;
    case 202: return (b & 15) == 1 || (b & 15) == 10 ? 0 : -EAGAIN;   /* потоков нет */
    case 318: {
        if (!ok(a, b)) return -EFAULT;
        static uint64_t seed = 0x9E3779B97F4A7C15ULL;
        for (uint64_t i = 0; i < b; i++) {
            seed = (seed ^ sched_ticks()) * 6364136223846793005ULL + 1;
            ((uint8_t *)U(a))[i] = seed >> 33;       /* не криптостойко */
        }
        return b;
    }
    case 319: {
        struct shm *s = 0;
        for (int i = 0; i < SHMS && !s; i++) if (!shms[i].refs) s = &shms[i];
        struct file *x = s ? file_new(F_SHM) : 0;
        if (!x) return -EMFILE;
        s->refs = 1;
        s->size = 0;
        x->shm = s;
        return fd_give(l, x);
    }
    }
    {
        char msg[] = "linux: unsupported syscall 000\n";
        msg[27] += n / 100 % 10; msg[28] += n / 10 % 10; msg[29] += n % 10;
        print_string(msg);
    }
    return -ENOSYS;
}

void linux_handler(struct lx_regs *r) {
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    struct lproc *l = by_cr3(cr3);
    if (!l) { proc_exit(); return; }
    r->rax = dispatch(l, l - lprocs, r);
}

void linux_exit(int slot) {
    if (slot < 0 || slot >= SLOTS || !lprocs[slot].used) return;
    struct lproc *l = &lprocs[slot];
    for (int i = 0; i < FDS; i++)
        if (l->fd[i]) { file_unref(l->fd[i]); l->fd[i] = 0; }
    for (int i = 0; i < MAPS; i++) shm_unref(l->maps[i].pages ? l->maps[i].shm : 0);
    l->used = 0;
    if (fpu_owner == l) fpu_owner = 0;
}

/* ---- Загрузка ---- */

struct eh { uint8_t ident[16]; uint16_t type, machine; uint32_t version;
            uint64_t entry, phoff, shoff; uint32_t flags;
            uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx; };
struct ph { uint32_t type, flags; uint64_t offset, vaddr, paddr, filesz, memsz, align; };

int linux_is_image(const uint8_t *d, uint32_t size) {
    const struct eh *h = (const void *)d;
    return size > sizeof(*h) && d[0] == 0x7F && d[1] == 'E' && d[2] == 'L' && d[4] == 2 &&
           h->type == 3 && h->machine == 62;
}

int linux_load(int slot, uint64_t *pml4, const uint8_t *data, uint32_t size,
               const char *name, const char *arg, uint64_t *entry, uint64_t *rsp) {
    const struct eh *h = (const void *)data;
    if (slot >= SLOTS || h->phentsize != sizeof(struct ph) || h->phoff > size ||
        h->phnum > 32 || h->phnum * sizeof(struct ph) > size - h->phoff)
        return -1;
    const struct ph *ph = (const void *)(data + h->phoff);
    uint64_t phdr = 0;
    for (int i = 0; i < h->phnum; i++) {
        const struct ph *s = &ph[i];
        if (s->type != 1) continue;
        if (s->vaddr > (32u << 20) || s->memsz > (32u << 20) - s->vaddr ||
            s->filesz > s->memsz || s->offset > size || s->filesz > size - s->offset)
            return -1;
        for (uint64_t a = s->vaddr & ~4095ULL; a < s->vaddr + s->memsz; a += PAGE)
            if (!proc_map(slot, pml4, BASE + a)) return -1;
        for (uint64_t k = 0; k < s->filesz; k++) {
            uint64_t a = BASE + s->vaddr + k;
            proc_map(slot, pml4, a & ~4095ULL)[a & 4095] = data[s->offset + k];
        }
        if (h->phoff >= s->offset && h->phoff < s->offset + s->filesz)
            phdr = BASE + s->vaddr + h->phoff - s->offset;
    }
    if (h->entry >= (32u << 20) || !phdr) return -1;

    /* Стек: строки сверху, ниже argc, argv, envp и auxv. */
    for (uint64_t a = STACK_TOP - STACK_SIZE; a < STACK_TOP; a += PAGE)
        if (!proc_map(slot, pml4, a)) return -1;
    uint64_t sp = STACK_TOP, argv[16];
    int argc = 0;
    #define POKE(va, byte) (proc_map(slot, pml4, (va) & ~4095ULL)[(va) & 4095] = (byte))
    const char *words[2] = { name, arg };
    for (int w = 0; w < 2; w++)
        for (const char *p = words[w]; *p && argc < 15; ) {
            while (*p == ' ') p++;
            int len = 0;
            while (p[len] && p[len] != ' ' && len < 127) len++;
            if (!len) break;
            sp -= len + 1;
            for (int i = 0; i <= len; i++) POKE(sp + i, i < len ? p[i] : 0);
            argv[argc++] = sp;
            p += len;
        }
    sp = (sp - 16) & ~15ULL;
    uint64_t random = sp;
    for (int i = 0; i < 16; i++) POKE(random + i, (uint8_t)(sched_ticks() * 37 + i * 113));

    uint64_t v[48];
    int n = 0;
    v[n++] = argc;
    for (int i = 0; i < argc; i++) v[n++] = argv[i];
    v[n++] = 0;                                      /* конец argv */
    v[n++] = 0;                                      /* пустое окружение */
    uint64_t aux[] = { 3, phdr, 4, sizeof(struct ph), 5, h->phnum, 6, PAGE,
                       9, BASE + h->entry, 25, random, 23, 0, 0, 0 };
    for (unsigned i = 0; i < sizeof(aux) / 8; i++) v[n++] = aux[i];
    sp = (sp - n * 8) & ~15ULL;
    for (int i = 0; i < n * 8; i++) POKE(sp + i, (uint8_t)(v[i / 8] >> (8 * (i % 8))));
    #undef POKE

    struct lproc *l = &lprocs[slot];
    zero(l, sizeof(*l));
    l->cr3 = (uint64_t)pml4;
    l->brk = l->brk_end = BRK_BASE;
    l->map_next = MAP_BASE;
    *(uint16_t *)(l->fpu + 0) = 0x037F;              /* FCW */
    *(uint32_t *)(l->fpu + 24) = 0x1F80;             /* MXCSR */
    tty_len = tty_pos = 0;
    struct file *con = file_new(F_CONSOLE);
    if (!con) return -1;
    for (int i = 0; i < 3; i++) { l->fd[i] = con; con->refs++; }
    l->used = 1;
    *entry = BASE + h->entry;
    *rsp = sp;
    return 0;
}
#endif
