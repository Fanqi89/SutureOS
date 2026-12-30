/* SutureOS: 基础系统调用实现 */
#include <stitch/user_context.h>
#include <stitch/console.h>
#include <stitch/types.h>
#include <stitch/string.h>
#include "task.h"
#include "vfs.h"
#include "pipe.h"        /* pipe fds are not VFS fds (kernel/ipc) */
#include "process.h"     /* PROC_SLOT_BASE: a ring-3 process gets a private fd row */
#include "el0_validate.h"
#include "dev_io.h"   /* /dev/fb0, /dev/input/event0 (W3) */
#include "syscall.h"
#include "../ipc/unix_socket.h"
#include "../ipc/scm_fd.h"
#include "mmu.h"
#include "heap.h"
#include "../sched/waitq.h"     /* W2: real blocking sleeps */
#include "../sched/sched_stats.h"

/* Upper bound on one blocking read(2) of an AF_UNIX endpoint (see sys_read). */
#define READ_BLOCK_MS 1000u

/* v0.73: the int 0x80 (Vimtu64) gate runs on a SINGLE SHARED static IRQ stack
 * (kernel/syscall/process.c documents this), so a syscall entered through it
 * must never sleep - the next interrupt would land on the same stack. Only the
 * `syscall` instruction gate has a per-process kernel stack and may block.
 * int80.c brackets its dispatch with these, and the blocking paths below fall
 * back to -EAGAIN while the depth is non-zero. This is exactly what the
 * Wayland clients (int 0x80) need: they poll and retry. */
volatile int g_int80_depth;

void sys_set_int80_depth(int d) { g_int80_depth = d; }
int sys_in_int80(void) { return g_int80_depth != 0; }

/* 文件描述符表 (每任务静态) - 存储 VFS fd
 *
 * A slot names either a VFS open file (vfs_fd), a pipe end (pipe_fd) or a
 * kernel/net socket (sock_fd). Pipes normally live in their own encoded number
 * space (kernel/ipc/pipe.c, fds >= PIPE_FD_BASE), but dup()/dup2() have to hand
 * out ordinary low descriptor numbers, so a slot can also hold one of those
 * encoded pipe fds. A socket slot holds the index of the net socket object
 * (kernel/net/net.c), which is a different number space from the descriptor. */
/* W2 (docs/kernel-userland-split.md §6): the per-task descriptor table grew
 * from 32 to 128 entries and is allocated on demand (see fd_row()), so an idle
 * kernel costs 64 pointers instead of 16 x 32 x 16 B of .bss. */
#define MAX_FDS 128
struct fd_entry {
    int vfs_fd;   /* VFS layer file descriptor, -1 when unused */
    int pipe_fd;  /* pipe end behind this slot (dup of a pipe), -1 otherwise */
    int sock_fd;  /* kernel/net socket slot behind this fd, -1 otherwise */
    uint32_t flags;  /* O_RDONLY=0, O_WRONLY=1, O_RDWR=2 + FD_FLAG_DIR */
};

/* A descriptor that names a *directory* rather than an open file. The VFS keeps
 * directory cursors in their own table (vfs_opendir/vfs_readdir/vfs_closedir), so
 * the slot records which kind it holds and every operation that would treat the
 * cursor as a file refuses it instead of indexing the open-file table with the
 * wrong number. This is what makes getdents64() reachable from ring 3: a program
 * opens a directory (O_DIRECTORY) and reads it with getdents64. */
#define FD_FLAG_DIR 0x100u
#define O_DIRECTORY_ 0x10000u

/* Per-task descriptor rows, allocated on demand (W2).
 *
 * A row is MAX_FDS entries (= 2 KiB) from the kernel heap the first time that
 * task/process touches a descriptor; at most SCHED_MAX_TASKS rows exist, so the
 * whole table costs at most 128 KiB of heap and nothing at all before it is
 * used. `fd_row()` is the only way to reach the table: the 100+ call sites below
 * all go through it, which is also what makes the row indirection safe. */
static struct fd_entry *fd_rows[SCHED_MAX_TASKS];
/* Never returned to callers as a valid row, but it keeps the code branch-free if
 * the heap is ever exhausted: an OOM descriptor operation then behaves like a
 * table full of unused slots instead of dereferencing NULL. */
static struct fd_entry fd_row_fallback[MAX_FDS];

static struct fd_entry *fd_row(int slot)
{
    struct fd_entry *r;
    int i;

    if (slot < 0 || slot >= SCHED_MAX_TASKS) return fd_row_fallback;
    r = fd_rows[slot];
    if (r != NULL) return r;
    r = (struct fd_entry *)malloc(sizeof(struct fd_entry) * MAX_FDS);
    if (r == NULL) {
        static int said;
        if (!said) {
            said = 1;
            console_printf("[fd] WARNING: no heap for a %d-entry fd row "
                           "(using the shared fallback)\n", MAX_FDS);
        }
        memset(fd_row_fallback, 0, sizeof(fd_row_fallback));
        for (i = 0; i < MAX_FDS; i++) {
            fd_row_fallback[i].vfs_fd = -1;
            fd_row_fallback[i].pipe_fd = -1;
            fd_row_fallback[i].sock_fd = -1;
        }
        return fd_row_fallback;
    }
    for (i = 0; i < MAX_FDS; i++) {
        r[i].vfs_fd = -1;
        r[i].pipe_fd = -1;
        r[i].sock_fd = -1;
        r[i].flags = 0;
    }
    fd_rows[slot] = r;
    return r;
}

/* How many rows are currently allocated (diagnostics for `[sched] stats`). */
int fd_rows_live(void)
{
    int n = 0;
    for (int i = 0; i < SCHED_MAX_TASKS; i++) if (fd_rows[i] != NULL) n++;
    return n;
}

/* defined below; used by fd_table_release() */
static void fd_close_slot(int tid, int fd);

/* Rows are created lazily by fd_row(); this only reports the initial state (the
 * kernel's own slots 0/1/2 are the console by convention, which fd_alloc() keeps
 * because it starts at 0 for kernel tasks and at 3 for ring-3 processes). */
void fd_tables_init(void) {
    for (int i = 0; i < SCHED_MAX_TASKS; i++) fd_rows[i] = NULL;
}

/* 分配空闲 fd
 *
 * Descriptors 0/1/2 mean stdin/stdout/stderr. A ring-3 process needs that rule for
 * real: `write(1, ...)` must stay the console even while files are open, otherwise
 * the first open() of a program takes slot 0, the second one takes slot 1 and the
 * program's own printf output lands inside the file it is copying. Kernel-side
 * callers keep the old "lowest free slot" rule (their 0/1/2 slots are the console
 * by convention too, and the kernel self-tests assert the numbers they get). */
static int fd_alloc(int tid) {
    struct fd_entry *row;

    if (tid < 0 || tid >= SCHED_MAX_TASKS) return -1;
    row = fd_row(tid);
    for (int i = (tid >= PROC_SLOT_BASE) ? 3 : 0; i < MAX_FDS; i++) {
        if (row[i].vfs_fd < 0 && row[i].pipe_fd < 0 &&
            row[i].sock_fd < 0) return i;
    }
    return -1;
}

/* Which row of fd_tables describes the caller.
 *
 * Before fork() every kernel task had its own row and that was the whole story.
 * Now a ring-3 process is not a scheduler task: the processes of one session all
 * run under the same kernel task, so indexing by sched_cpu.current would make a
 * child share its parent's descriptors (closing fd 3 in the child would close it
 * in the parent). Processes therefore use their own rows above the kernel task
 * range (process.h PROC_SLOT_BASE), and everything that touches fd_tables goes
 * through this one function. */
static int fd_slot(void)
{
    extern sched_cpu_t sched_cpu;
    extern int proc_current_slot(void);
    const int slot = proc_current_slot();

    if (slot >= 0 && slot < SCHED_MAX_TASKS) return slot;
    return sched_cpu.current;
}

/* fork(): the child gets a copy of the parent's descriptors, each holding one more
 * reference on the same open file / pipe end - exactly what dup() does, which is
 * also what fork() means in POSIX. Sockets are plain handles (see fd_dup_lowest)
 * and are copied as such. */
int fd_table_clone(int from_slot, int to_slot)
{
    if (from_slot < 0 || from_slot >= SCHED_MAX_TASKS) return -1;
    if (to_slot < 0 || to_slot >= SCHED_MAX_TASKS) return -1;
    for (int i = 0; i < MAX_FDS; i++) {
        struct fd_entry *dst = &fd_row(to_slot)[i];
        struct fd_entry *src = &fd_row(from_slot)[i];

        dst->vfs_fd = -1;
        dst->pipe_fd = -1;
        dst->sock_fd = -1;
        dst->flags = 0;
        if (src->sock_fd >= 0) {
            dst->sock_fd = src->sock_fd;
        } else if (src->pipe_fd >= 0) {
            if (pipe_ref_fd(src->pipe_fd) != 0) return -1;
            dst->pipe_fd = src->pipe_fd;
        } else if (src->vfs_fd >= 0 && (src->flags & FD_FLAG_DIR) == 0) {
            if (vfs_ref(src->vfs_fd) != VFS_OK) return -1;
            dst->vfs_fd = src->vfs_fd;
        }
        /* A directory cursor is not inherited across fork(): the VFS has no
         * refcount for a dir handle, so sharing one would let the child close the
         * parent's cursor. The child simply sees that descriptor closed. */
        dst->flags = src->flags;
        if (src->vfs_fd >= 0 && (src->flags & FD_FLAG_DIR) != 0) dst->flags = 0;
    }
    return 0;
}

/* A reaped process drops every descriptor it still held (closing one reference of
 * each shared open file). */
void fd_table_release(int slot)
{
    if (slot < 0 || slot >= SCHED_MAX_TASKS) return;
    for (int i = 0; i < MAX_FDS; i++) fd_close_slot(slot, i);
}

/* ---------------- fd table primitives shared with syscalls2.c ---------------- */

/* Pipe end behind `fd`: an encoded pipe fd (>= PIPE_FD_BASE) is returned as it
 * is, an ordinary slot holding a duplicated pipe end resolves through the
 * table. -1 when `fd` is neither.
 *
 * v0.58.0: an encoded AF_UNIX socketpair/Wayland endpoint (>= UNIX_FD_BASE) is
 * returned as it is too. Without this a ring-3 Wayland client could write a
 * request (through the int 0x80 send-msg probe ABI) but never read the reply:
 * read()/write() only knew pipes and the small descriptor table, and the unix
 * fd number is larger than both. */
int fd_pipe_end(int fd)
{
    extern sched_cpu_t sched_cpu;
    const int tid = fd_slot();

    if (pipe_is_fd(fd)) return fd;
    {
        extern int unix_is_fd(int fd);
        if (unix_is_fd(fd)) return fd;
    }
    if (fd < 0 || fd >= MAX_FDS) return -1;
    if (tid < 0 || tid >= SCHED_MAX_TASKS) return -1;
    if (fd_row(tid)[fd].pipe_fd < 0) return -1;
    return fd_row(tid)[fd].pipe_fd;
}

/* VFS fd behind a descriptor slot, or -1 (pipe ends have none). */
int fd_vfs_fd(int fd)
{
    extern sched_cpu_t sched_cpu;
    const int tid = fd_slot();

    if (fd < 0 || fd >= MAX_FDS) return -1;
    if (tid < 0 || tid >= SCHED_MAX_TASKS) return -1;
    return fd_row(tid)[fd].vfs_fd;
}

/* 1 when the descriptor names a directory cursor rather than an open file. */
int fd_is_dir(int fd)
{
    extern sched_cpu_t sched_cpu;
    const int tid = fd_slot();

    if (fd < 0 || fd >= MAX_FDS) return 0;
    if (tid < 0 || tid >= SCHED_MAX_TASKS) return 0;
    return (fd_row(tid)[fd].flags & FD_FLAG_DIR) != 0;
}

/* Kernel/net socket behind a descriptor slot, or -1 (defined below). */
int fd_sock_fd(int fd);

int fd_is_open(int fd)
{
    if (fd_pipe_end(fd) >= 0) return 1;
    if (fd_vfs_fd(fd) >= 0) return 1;
    return fd_sock_fd(fd) >= 0;
}

/* Kernel/net socket behind a descriptor slot, or -1. */
int fd_sock_fd(int fd)
{
    extern sched_cpu_t sched_cpu;
    const int tid = fd_slot();

    if (fd < 0 || fd >= MAX_FDS) return -1;
    if (tid < 0 || tid >= SCHED_MAX_TASKS) return -1;
    return fd_row(tid)[fd].sock_fd;
}

/* Install a kernel/net socket in the lowest free descriptor slot and return that
 * descriptor, or -EMFILE when the table is full. The caller owns the net socket;
 * on failure it must net_close() it. */
int fd_install_socket(int sock)
{
    extern sched_cpu_t sched_cpu;
    const int tid = fd_slot();
    int fd;

    if (sock < 0) return -9;                                 /* -EBADF */
    if (tid < 0 || tid >= SCHED_MAX_TASKS) return -9;
    fd = fd_alloc(tid);
    if (fd < 0) return -24;                                  /* -EMFILE */
    fd_row(tid)[fd].vfs_fd = -1;
    fd_row(tid)[fd].pipe_fd = -1;
    fd_row(tid)[fd].sock_fd = sock;
    fd_row(tid)[fd].flags = 0;
    return fd;
}

/* Drop whatever a slot holds (used by dup2() before it overwrites it). */
static void fd_close_slot(int tid, int fd)
{
    extern int net_close(int fd);

    if (tid < 0 || tid >= SCHED_MAX_TASKS) return;
    if (fd < 0 || fd >= MAX_FDS) return;
    if (fd_row(tid)[fd].sock_fd >= 0) {
        (void)net_close(fd_row(tid)[fd].sock_fd);
    } else if (fd_row(tid)[fd].pipe_fd >= 0) {
        (void)pipe_close_fd(fd_row(tid)[fd].pipe_fd);
    } else if (fd_row(tid)[fd].vfs_fd >= 0) {
        if ((fd_row(tid)[fd].flags & FD_FLAG_DIR) != 0)
            (void)vfs_closedir(fd_row(tid)[fd].vfs_fd);
        else
            (void)vfs_close(fd_row(tid)[fd].vfs_fd);
    }
    fd_row(tid)[fd].vfs_fd = -1;
    fd_row(tid)[fd].pipe_fd = -1;
    fd_row(tid)[fd].sock_fd = -1;
    fd_row(tid)[fd].flags = 0;
}

/* dup(): the lowest free descriptor naming the same open file (same offset) or
 * the same pipe end. Returns the new fd or -errno. */
int fd_dup_lowest(int oldfd)
{
    extern sched_cpu_t sched_cpu;
    const int tid = fd_slot();
    int pfd, newfd;

    if (tid < 0 || tid >= SCHED_MAX_TASKS) return -9;       /* -EBADF */
    pfd = fd_pipe_end(oldfd);
    if (pfd >= 0) {
        newfd = fd_alloc(tid);
        if (newfd < 0) return -24;                          /* -EMFILE */
        if (pipe_ref_fd(pfd) != 0) return -9;
        fd_row(tid)[newfd].vfs_fd = -1;
        fd_row(tid)[newfd].pipe_fd = pfd;
        fd_row(tid)[newfd].sock_fd = -1;
        fd_row(tid)[newfd].flags = 0;
        return newfd;
    }
    if (oldfd < 0 || oldfd >= MAX_FDS) return -9;
    if (fd_row(tid)[oldfd].sock_fd >= 0) {
        /* A socket slot is a plain handle, not a refcounted open file: the
         * duplicate names the same net socket and the first close() retires it
         * (a second close then sees a closed slot). Documented, not pretended. */
        newfd = fd_alloc(tid);
        if (newfd < 0) return -24;
        fd_row(tid)[newfd].vfs_fd = -1;
        fd_row(tid)[newfd].pipe_fd = -1;
        fd_row(tid)[newfd].sock_fd = fd_row(tid)[oldfd].sock_fd;
        fd_row(tid)[newfd].flags = 0;
        return newfd;
    }
    if (fd_row(tid)[oldfd].vfs_fd < 0) return -9;
    /* A directory cursor cannot be duplicated: the VFS dir table has no reference
     * count, so two descriptors naming one cursor could not be closed safely. */
    if ((fd_row(tid)[oldfd].flags & FD_FLAG_DIR) != 0) return -9;   /* -EBADF */
    newfd = fd_alloc(tid);
    if (newfd < 0) return -24;
    if (vfs_ref(fd_row(tid)[oldfd].vfs_fd) != VFS_OK) return -5;  /* -EIO */
    fd_row(tid)[newfd].vfs_fd = fd_row(tid)[oldfd].vfs_fd;
    fd_row(tid)[newfd].pipe_fd = -1;
    fd_row(tid)[newfd].sock_fd = -1;
    fd_row(tid)[newfd].flags = fd_row(tid)[oldfd].flags;
    return newfd;
}

/* dup2()/dup3(): close newfd when open, then make it a duplicate of oldfd.
 * newfd must be an ordinary descriptor slot: the encoded pipe numbers are a
 * fixed function of (pipe slot, end), so they cannot be remapped to a requested
 * number. Returns newfd or -errno. */
int fd_dup_to(int oldfd, int newfd)
{
    extern sched_cpu_t sched_cpu;
    const int tid = fd_slot();
    int pfd;

    if (tid < 0 || tid >= SCHED_MAX_TASKS) return -9;       /* -EBADF */
    if (newfd < 0 || newfd >= MAX_FDS) return -9;
    if (oldfd == newfd) return fd_is_open(oldfd) ? newfd : -9;
    pfd = fd_pipe_end(oldfd);
    if (pfd >= 0) {
        fd_close_slot(tid, newfd);
        if (pipe_ref_fd(pfd) != 0) return -9;
        fd_row(tid)[newfd].vfs_fd = -1;
        fd_row(tid)[newfd].pipe_fd = pfd;
        fd_row(tid)[newfd].sock_fd = -1;
        fd_row(tid)[newfd].flags = 0;
        return newfd;
    }
    if (oldfd < 0 || oldfd >= MAX_FDS) return -9;
    if (fd_row(tid)[oldfd].sock_fd >= 0) {
        fd_close_slot(tid, newfd);
        fd_row(tid)[newfd].vfs_fd = -1;
        fd_row(tid)[newfd].pipe_fd = -1;
        fd_row(tid)[newfd].sock_fd = fd_row(tid)[oldfd].sock_fd;
        fd_row(tid)[newfd].flags = 0;
        return newfd;
    }
    if (fd_row(tid)[oldfd].vfs_fd < 0) return -9;
    if ((fd_row(tid)[oldfd].flags & FD_FLAG_DIR) != 0) return -9;   /* -EBADF, see dup() */
    fd_close_slot(tid, newfd);
    if (vfs_ref(fd_row(tid)[oldfd].vfs_fd) != VFS_OK) return -5;
    fd_row(tid)[newfd].vfs_fd = fd_row(tid)[oldfd].vfs_fd;
    fd_row(tid)[newfd].pipe_fd = -1;
    fd_row(tid)[newfd].sock_fd = -1;
    fd_row(tid)[newfd].flags = fd_row(tid)[oldfd].flags;
    return newfd;
}

uint64_t sys_read(uint64_t fd, uint64_t buf, uint64_t len,
                  uint64_t a4, uint64_t a5, uint64_t a6)
{
    (void)a4; (void)a5; (void)a6;
    extern sched_cpu_t sched_cpu;
    int tid = fd_slot();
    /* pipes live in their own fd space (kernel/ipc/pipe.c), and dup()/dup2() can
     * also park a pipe end in an ordinary descriptor slot */
    {
        const int pfd = fd_pipe_end((int)fd);
        if (pfd >= 0) {
            EL0_CHECK(buf, len);
            if (unix_is_fd(pfd)) {
#ifndef SUTUREOS_CORE_PROFILE
                extern void wl_sock_pump_fd(int fd);
#endif
                /* W2: a blocking read. Without data the caller used to get
                 * -EAGAIN immediately; now it sleeps on the IPC wait queue (the
                 * peer's write/close wakes it) for at most READ_BLOCK_MS. The
                 * bound exists because this kernel has no signal delivery for
                 * ring-3 yet, so an uninterruptible read could never be broken -
                 * documented rather than hidden. */
                for (;;) {
                    if (sys_in_int80()) {
                        /* shared IRQ stack: never sleep here (see above) */
#ifndef SUTUREOS_CORE_PROFILE
                        wl_sock_pump_fd(pfd);
#endif
                        return (uint64_t)(int64_t)unix_read_fd(
                            pfd, (void *)(uintptr_t)buf, (uint32_t)len);
                    }
                    const int r = unix_read_fd(pfd, (void *)(uintptr_t)buf,
                                               (uint32_t)len);
#ifndef SUTUREOS_CORE_PROFILE
                    wl_sock_pump_fd(pfd);   /* dispatch pending Wayland requests */
#endif
                    if (r != -11) return (uint64_t)(int64_t)r;   /* not -EAGAIN */
                    if (waitq_wait(ipc_waitq(), "read", READ_BLOCK_MS) != 0)
                        return (uint64_t)(int64_t)r;             /* timed out */
                }
            }
            return (uint64_t)(int64_t)pipe_read_fd(pfd, (void *)(uintptr_t)buf,
                                                  (uint32_t)len);
        }
    }
    if (dev_io_is_fd((int)fd)) {
        EL0_CHECK(buf, len);
        return (uint64_t)(int64_t)dev_io_read((int)fd, (void *)(uintptr_t)buf, len);
    }
    if (fd >= MAX_FDS) return (uint64_t)-1;
    if (tid < 0 || tid >= SCHED_MAX_TASKS) return (uint64_t)(int64_t)(-9);
    /* A socket descriptor behaves like read(2) on a connected socket. */
    if (fd_row(tid)[fd].sock_fd >= 0) {
        extern int net_recv(int, void *, size_t, int);
        EL0_CHECK(buf, len);
        return (uint64_t)(int64_t)net_recv(fd_row(tid)[fd].sock_fd,
                                           (void *)(uintptr_t)buf, (size_t)len, 0);
    }
    struct fd_entry *f = &fd_row(tid)[fd];
    if (f->vfs_fd < 0) return (uint64_t)-1;
    if ((f->flags & FD_FLAG_DIR) != 0) return (uint64_t)(int64_t)(-21);  /* -EISDIR */
    EL0_CHECK(buf, len);
    int ret = vfs_read(f->vfs_fd, (void *)(uintptr_t)buf, (uint32_t)len);
    return ret;
}

uint64_t sys_write(uint64_t fd, uint64_t buf, uint64_t len,
                   uint64_t a4, uint64_t a5, uint64_t a6)
{
    (void)a4; (void)a5; (void)a6;
    extern sched_cpu_t sched_cpu;
    int tid = fd_slot();
    {
        const int pfd = fd_pipe_end((int)fd);
        if (pfd >= 0) {
            EL0_CHECK(buf, len);
            if (unix_is_fd(pfd)) {
#ifndef SUTUREOS_CORE_PROFILE
                extern void wl_sock_pump_fd(int fd);
#endif
                const int64_t w = unix_write_fd(pfd, (const void *)(uintptr_t)buf,
                                                (uint32_t)len);
#ifndef SUTUREOS_CORE_PROFILE
                wl_sock_pump_fd(pfd);       /* dispatch pending Wayland requests */
#endif
                return (uint64_t)w;
            }
            return (uint64_t)(int64_t)pipe_write_fd(pfd, (const void *)(uintptr_t)buf,
                                                   (uint32_t)len);
        }
    }
    if (dev_io_is_fd((int)fd)) {
        EL0_CHECK(buf, len);
        return (uint64_t)(int64_t)dev_io_write((int)fd, (const void *)(uintptr_t)buf, len);
    }
    if (fd >= MAX_FDS) return (uint64_t)-1;
    /* fd 1/2 are the console whenever they are not a real opened file (or a
     * dup'ed pipe end, which has to win: `dup2(pipe_write, 1)` is redirection).
     * This has to be decided before indexing the per-task table: the kernel
     * itself makes syscalls with sched_cpu.current == -1 (e.g. the boot-time
     * ring-3 run), and fd_row(-1) used to read out of bounds and swallow the
     * output. */
    {
        const int valid_tid = (tid >= 0 && tid < SCHED_MAX_TASKS);
        if ((fd == 1 || fd == 2) &&
            (!valid_tid ||
             (fd_row(tid)[fd].vfs_fd < 0 && fd_row(tid)[fd].pipe_fd < 0))) {
            EL0_CHECK(buf, len);
            const char *s = (const char *)(uintptr_t)buf;
            for (uint64_t i = 0; i < len; i++) {
                if (s[i] == '\0') break;
                console_putc(s[i]);
            }
            return len;
        }
        if (!valid_tid) return (uint64_t)(int64_t)(-9);      /* -EBADF */
    }
    /* A socket descriptor behaves like write(2) on a connected socket. */
    if (fd_row(tid)[fd].sock_fd >= 0) {
        extern int net_send(int, const void *, size_t, int);
        EL0_CHECK(buf, len);
        return (uint64_t)(int64_t)net_send(fd_row(tid)[fd].sock_fd,
                                           (const void *)(uintptr_t)buf,
                                           (size_t)len, 0);
    }
    struct fd_entry *f = &fd_row(tid)[fd];
    if (f->vfs_fd < 0) return (uint64_t)-1;
    if ((f->flags & FD_FLAG_DIR) != 0) return (uint64_t)(int64_t)(-21);  /* -EISDIR */
    EL0_CHECK(buf, len);
    int ret = vfs_write(f->vfs_fd, (const void *)(uintptr_t)buf, (uint32_t)len);
    return ret;
}

uint64_t sys_open(uint64_t path_ptr, uint64_t flags, uint64_t mode,
                  uint64_t a4, uint64_t a5, uint64_t a6)
{
    (void)mode; (void)a4; (void)a5; (void)a6;
    extern sched_cpu_t sched_cpu;
    int tid = fd_slot();
    EL0_STR((const char *)(uintptr_t)path_ptr);
    const char *path = (const char *)(uintptr_t)path_ptr;

    /* /dev/fb0 and /dev/input/event0 are synthetic: no VFS inode. */
    if (dev_io_path_is_device(path)) {
        return (uint64_t)(int64_t)dev_io_open(path, flags);
    }

    int vfs_flags = VFS_O_RDONLY;
    if ((flags & 3) == 1) vfs_flags = VFS_O_WRONLY;
    else if ((flags & 3) == 2) vfs_flags = VFS_O_RDWR;
    if (flags & 0x40) vfs_flags |= VFS_O_CREAT;  /* O_CREAT */
    if (flags & 0x200) vfs_flags |= VFS_O_TRUNC; /* O_TRUNC */
    
    int vfs_fd = vfs_open(path, vfs_flags);
    int is_dir = 0;
    if (vfs_fd < 0) {
        /* A directory is not an open file in this VFS: open(2) of one has to hand
         * back a directory cursor (vfs_opendir) instead, which is what Linux does
         * and what getdents64() needs. Only attempted after vfs_open() refused, so
         * the fast path for regular files is unchanged. */
        vfs_stat_t dst;
        if (vfs_stat(path, &dst) == VFS_OK && dst.type == VFS_NODE_DIR) {
            vfs_fd = vfs_opendir(path);
            is_dir = 1;
        }
        if (vfs_fd < 0) return (uint64_t)-2;  /* ENOENT */
    }
    /* O_DIRECTORY on a regular file is -ENOTDIR (POSIX). */
    if ((flags & O_DIRECTORY_) != 0 && !is_dir) {
        (void)vfs_close(vfs_fd);
        return (uint64_t)(int64_t)(-20);      /* -ENOTDIR */
    }
    
    int fd = fd_alloc(fd_slot());
    if (fd < 0) {
        if (is_dir) (void)vfs_closedir(vfs_fd); else (void)vfs_close(vfs_fd);
        return (uint64_t)-1;  /* EMFILE */
    }
    fd_row(tid)[fd].vfs_fd = vfs_fd;
    fd_row(tid)[fd].pipe_fd = -1;
    fd_row(tid)[fd].sock_fd = -1;
    fd_row(tid)[fd].flags = (flags & 3) | (is_dir ? FD_FLAG_DIR : 0);
    return fd;
}

uint64_t sys_close(uint64_t fd, uint64_t a2, uint64_t a3,
                   uint64_t a4, uint64_t a5, uint64_t a6)
{
    (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    extern sched_cpu_t sched_cpu;
    int tid = fd_slot();
    {
        const int pfd = fd_pipe_end((int)fd);
        if (pfd >= 0) {
            const int r = unix_is_fd(pfd) ? unix_close_fd(pfd) : pipe_close_fd(pfd);
            /* a slot-held pipe end (dup of a pipe) also frees its descriptor */
            if (fd < MAX_FDS && !pipe_is_fd((int)fd) &&
                tid >= 0 && tid < SCHED_MAX_TASKS) {
                fd_row(tid)[fd].vfs_fd = -1;
                fd_row(tid)[fd].pipe_fd = -1;
                fd_row(tid)[fd].sock_fd = -1;
                fd_row(tid)[fd].flags = 0;
            }
            return (uint64_t)(int64_t)r;
        }
    }
    if (dev_io_is_fd((int)fd)) {
        return (uint64_t)(int64_t)dev_io_close((int)fd);
    }
    if (fd >= MAX_FDS) return (uint64_t)-1;
    if (tid < 0 || tid >= SCHED_MAX_TASKS) return (uint64_t)(int64_t)(-9);
    /* close() must retire a socket descriptor too: net_close() shuts the TCP
     * connection or drops the datagram staging slot, then the descriptor frees. */
    if (fd_row(tid)[fd].sock_fd >= 0) {
        extern int net_close(int fd);
        const int r = net_close(fd_row(tid)[fd].sock_fd);
        fd_row(tid)[fd].vfs_fd = -1;
        fd_row(tid)[fd].pipe_fd = -1;
        fd_row(tid)[fd].sock_fd = -1;
        fd_row(tid)[fd].flags = 0;
        return (uint64_t)(int64_t)r;
    }
    if (fd_row(tid)[fd].vfs_fd < 0) return (uint64_t)-1;
    /* A directory cursor is closed in the VFS dir table, not as an open file. */
    if ((fd_row(tid)[fd].flags & FD_FLAG_DIR) != 0) {
        const int r = vfs_closedir(fd_row(tid)[fd].vfs_fd);
        fd_row(tid)[fd].vfs_fd = -1;
        fd_row(tid)[fd].flags = 0;
        return (uint64_t)(int64_t)r;
    }
    int ret = vfs_close(fd_row(tid)[fd].vfs_fd);
    fd_row(tid)[fd].vfs_fd = -1;
    fd_row(tid)[fd].pipe_fd = -1;
    fd_row(tid)[fd].sock_fd = -1;
    fd_row(tid)[fd].flags = 0;
    return ret;
}

/* fork(2): the real thing, implemented in kernel/syscall/process.c.
 *
 * The old body below created a *kernel sched task* and copied cinux_cpu_context_t
 * fields, which cannot work for a ring-3 process: a task starts at
 * sched_trampoline() from nothing, while a forked child has to resume inside the
 * parent's syscall frame with rax = 0 and its own copy-on-write address space.
 * process.c owns the process table, the kernel-stack switch and the COW window.
 *
 * The parent's user_context_t comes from the `syscall` gate (syscall_current_ctx),
 * so fork() returns the child's pid here and 0 in the child without either side
 * needing a special return path. */
uint64_t sys_fork(uint64_t a1, uint64_t a2, uint64_t a3,
                  uint64_t a4, uint64_t a5, uint64_t a6)
{
    extern user_context_t *syscall_current_ctx(void);
    extern int proc_fork(user_context_t *parent_ctx);
    user_context_t *ctx = syscall_current_ctx();

    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;

    /* fork() is only meaningful for a ring-3 process; the kernel task has no user
     * image to copy (and no frame to return through). */
    if (ctx == NULL || (ctx->cs & 3u) != 3u) return (uint64_t)(int64_t)(-38); /* -ENOSYS */

    return (uint64_t)(int64_t)proc_fork(ctx);
}

uint64_t sys_exit(uint64_t code, uint64_t a2, uint64_t a3,
                  uint64_t a4, uint64_t a5, uint64_t a6)
{
    (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    extern sched_cpu_t sched_cpu;
    extern int ring3_active(void);
    extern void ring3_exit_user(uint64_t code);
    int tid = sched_cpu.current;
    if (tid >= 0 && tid < SCHED_MAX_TASKS) {
        sched_cpu.tasks[tid].state = SCHED_TASK_ZOMBIE;
    }
    /* A ring-3 program exiting must come back to its kernel launcher, not power
     * the machine off. */
    if (ring3_active()) {
        ring3_exit_user(code);          /* does not return */
    }
    sched_cpu.shutdown = true;
    return code;
}

uint64_t sys_yield(uint64_t a1, uint64_t a2, uint64_t a3,
                   uint64_t a4, uint64_t a5, uint64_t a6)
{
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    extern sched_cpu_t sched_cpu;
    extern int proc_current_pid(void);
    extern void proc_yield(void);

    /* A ring-3 process must yield to its *siblings*, not to the kernel scheduler:
     * kernel/sched/task.c holds no context for a process, and its cooperative
     * round-robin would resume a task whose stack no longer exists (the historical
     * "sched_yield jumps to 0x3" failure). */
    if (proc_current_pid() >= 0) {
        proc_yield();
        return 0;
    }
    sched_yield();
    return 0;
}

/* 简易 execve：加载 ELF 用户程序 */
uint64_t sys_execve(uint64_t path_ptr, uint64_t argv_ptr, uint64_t envp_ptr,
                    uint64_t a4, uint64_t a5, uint64_t a6)
{
    (void)argv_ptr; (void)envp_ptr; (void)a4; (void)a5; (void)a6;
    extern sched_cpu_t sched_cpu;
    int tid = sched_cpu.current;
    EL0_STR((const char *)(uintptr_t)path_ptr);
    const char *path = (const char *)(uintptr_t)path_ptr;
    
    /* 使用 loader 模块加载 ELF */
    extern uint64_t elf_load_user(const void *buf, uint64_t len, uint64_t *entry, uint64_t *base, uint64_t *end);
    
    /* Open file via VFS */
    int vfs_fd = vfs_open(path, VFS_O_RDONLY);
    if (vfs_fd < 0) return (uint64_t)-2;  /* ENOENT */
    
    /* Get file size via stat */
    vfs_stat_t st;
    if (vfs_stat(path, &st) != VFS_OK) {
        vfs_close(vfs_fd);
        return (uint64_t)-2;
    }
    uint64_t size = st.size;
    
    /* 读取文件到缓冲区 */
    void *buf = lemis_heap_alloc(size);
    if (!buf) {
        vfs_close(vfs_fd);
        return (uint64_t)-12;  /* ENOMEM */
    }
    
    int ret = vfs_read(vfs_fd, buf, (uint32_t)size);
    vfs_close(vfs_fd);
    if (ret < 0) {
        lemis_heap_free(buf);
        return (uint64_t)-5;  /* EIO */
    }
    
    uint64_t entry = 0, base = 0, end = 0;
    ret = elf_load_user(buf, size, &entry, &base, &end);
    lemis_heap_free(buf);
    
    if (ret < 0) return (uint64_t)ret;
    
    /* 更新当前任务上下文为新程序入口 */
    sched_task_t *t = &sched_cpu.tasks[tid];
    t->context.rip = entry;
    t->context.rsp = 0x7FFFFFFFF000;  /* 用户栈顶 (简化) */
    t->context.rflags = 0x202;
    /* cs/ss 在 cinux_cpu_context_t 中不存在，由 syscall 入口处理 */
    
    /* 设置用户页表 */
    extern void task_set_user_pml4(int, uint64_t);
    task_set_user_pml4(tid, base);
    
    return 0;
}

/* ==================== musl 专用系统调用 ==================== */

/* clock_gettime - musl 用于时间获取 */
uint64_t sys_clock_gettime(uint64_t clk_id, uint64_t tp, uint64_t a3,
                           uint64_t a4, uint64_t a5, uint64_t a6)
{
    (void)a3; (void)a4; (void)a5; (void)a6;
    extern sched_cpu_t sched_cpu;
    int tid = sched_cpu.current;
    EL0_CHECK((void*)(uintptr_t)tp, sizeof(uint64_t)*2);  /* timespec = 2*uint64 */
    
    /* 简化实现：返回固定时间 */
    uint64_t *ts = (uint64_t*)(uintptr_t)tp;
    ts[0] = 1234567890;  /* tv_sec */
    ts[1] = 0;           /* tv_nsec */
    
    return 0;
}

/* getrandom - musl 用于随机数 */
uint64_t sys_getrandom(uint64_t buf, uint64_t len, uint64_t flags,
                       uint64_t a4, uint64_t a5, uint64_t a6)
{
    (void)flags; (void)a4; (void)a5; (void)a6;
    extern sched_cpu_t sched_cpu;
    int tid = sched_cpu.current;
    EL0_CHECK((void*)(uintptr_t)buf, len);
    
    /* 简化实现：填充伪随机数据 */
    uint8_t *dst = (uint8_t*)(uintptr_t)buf;
    static uint64_t seed = 0xDEADBEEFCAFEBABE;
    for (uint64_t i = 0; i < len; i++) {
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        dst[i] = (uint8_t)(seed >> 56);
    }
    
    return len;
}

/* arch_prctl - musl 用于设置 FS/GS base (TLS) */
uint64_t sys_arch_prctl(uint64_t code, uint64_t addr, uint64_t a3,
                        uint64_t a4, uint64_t a5, uint64_t a6)
{
    (void)a3; (void)a4; (void)a5; (void)a6;
    extern sched_cpu_t sched_cpu;
    int tid = sched_cpu.current;
    
    if (code == 0x1001) {  /* ARCH_SET_FS */
        sched_cpu.tasks[tid].context.fs_base = addr;
        /* 写 MSR */
        __asm__ volatile("wrmsr" :: "c"(0xC0000100), "a"((uint32_t)addr), "d"(addr >> 32));
        return 0;
    } else if (code == 0x1002) {  /* ARCH_SET_GS */
        sched_cpu.tasks[tid].context.gs_base = addr;
        __asm__ volatile("wrmsr" :: "c"(0xC0000101), "a"((uint32_t)addr), "d"(addr >> 32));
        return 0;
    } else if (code == 0x1003) {  /* ARCH_GET_FS */
        *(uint64_t*)(uintptr_t)addr = sched_cpu.tasks[tid].context.fs_base;
        return 0;
    } else if (code == 0x1004) {  /* ARCH_GET_GS */
        *(uint64_t*)(uintptr_t)addr = sched_cpu.tasks[tid].context.gs_base;
        return 0;
    }
    return (uint64_t)-1;  /* EINVAL */
}

/* set_tid_address - musl 用于线程清理 */
uint64_t sys_set_tid_address(uint64_t tidptr, uint64_t a2, uint64_t a3,
                             uint64_t a4, uint64_t a5, uint64_t a6)
{
    (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    extern sched_cpu_t sched_cpu;
    int tid = sched_cpu.current;
    
    /* 存储 tid 指针，用于退出时清理 */
    sched_cpu.tasks[tid].context.kgs_base = tidptr;  /* 复用字段 */
    return tid + 1;  /* 返回 PID */
}

/* futex - musl pthread 同步原语 */
uint64_t sys_futex(uint64_t uaddr, uint64_t op, uint64_t val, uint64_t timeout,
                   uint64_t uaddr2, uint64_t val3)
{
    (void)uaddr; (void)op; (void)val; (void)timeout; (void)uaddr2; (void)val3;
    /* 简化实现：总是返回成功 */
    return 0;
}

/* madvise - 内存建议 */
uint64_t sys_madvise(uint64_t addr, uint64_t len, uint64_t advice,
                     uint64_t a4, uint64_t a5, uint64_t a6)
{
    (void)addr; (void)len; (void)advice; (void)a4; (void)a5; (void)a6;
    /* 简化实现：总是返回成功 */
    return 0;
}

/* fcntl - 文件控制 */
uint64_t sys_fcntl(uint64_t fd, uint64_t cmd, uint64_t arg,
                   uint64_t a4, uint64_t a5, uint64_t a6)
{
    (void)fd; (void)cmd; (void)arg; (void)a4; (void)a5; (void)a6;
    /* 简化实现：总是返回 0 */
    return 0;
}

/* exit_group - 进程组退出 */
uint64_t sys_exit_group(uint64_t code, uint64_t a2, uint64_t a3,
                        uint64_t a4, uint64_t a5, uint64_t a6)
{
    (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    extern sched_cpu_t sched_cpu;
    int tid = sched_cpu.current;
    sched_cpu.tasks[tid].state = SCHED_TASK_ZOMBIE;
    sched_cpu.shutdown = true;
    return code;
}

/* ---- v0.53.0: AF_UNIX socketpair(53) + poll(7), the first Wayland pieces -----
 * Implemented here (not in syscalls2.c) because the descriptor table and its
 * static helpers live in this file. User buffers are validated with the same
 * EL0_CHECK the other fd syscalls use. */
#define AF_UNIX_    1
#define SOCKSTREAM_ 1
#define SOCKSEQPKT_ 5
#define EOPNOTSUPP_ 95

struct pollfd_abi { int32_t fd; int16_t events; int16_t revents; };
extern volatile uint64_t g_tick_count;

static uint64_t sys_unix_socketpair(uint64_t domain, uint64_t type, uint64_t proto,
                                    uint64_t sv_out, uint64_t a5, uint64_t a6)
{
    extern sched_cpu_t sched_cpu;
    const int tid = fd_slot();
    int fds[2];
    int fd0, fd1;
    int32_t pair[2];

    (void)proto; (void)a5; (void)a6;
    if (tid < 0 || tid >= SCHED_MAX_TASKS) return (uint64_t)(int64_t)-9;
    if (domain != AF_UNIX_) return (uint64_t)(int64_t)-EOPNOTSUPP_;
    if (type != SOCKSTREAM_ && type != SOCKSEQPKT_) return (uint64_t)(int64_t)-EOPNOTSUPP_;
    if (sv_out == 0) return (uint64_t)(int64_t)-22;
    EL0_CHECK(sv_out, sizeof pair);

    if (unix_socketpair(fds) != 0) return (uint64_t)(int64_t)-24;
    /* W2 fix: fd_alloc() answers "lowest free slot", so both ends must not be
     * allocated before either is claimed - that handed out the *same* descriptor
     * for both ends (observed fds=3,3 from ring 3, which made a socketpair
     * useless for poll/epoll readiness: the two ends were indistinguishable).
     * Claim end 0 in the table first, then allocate end 1. */
    fd0 = fd_alloc(tid);
    if (fd0 >= 0) {
        struct fd_entry *r0 = fd_row(tid) + fd0;
        r0->vfs_fd = -1;
        r0->pipe_fd = fds[0];
        r0->sock_fd = -1;
        r0->flags = 0;
    }
    fd1 = fd_alloc(tid);
    if (fd0 < 0 || fd1 < 0) {
        if (fd0 >= 0) fd_close_slot(tid, fd0);
        if (fd1 >= 0) fd_close_slot(tid, fd1);
        (void)unix_close_fd(fds[0]);
        (void)unix_close_fd(fds[1]);
        return (uint64_t)(int64_t)-24;
    }
    /* end 0 was claimed above so the second fd_alloc() cannot reuse it */
    {
        struct fd_entry *r1 = fd_row(tid) + fd1;
        r1->vfs_fd = -1;
        r1->pipe_fd = fds[1];
        r1->sock_fd = -1;
        r1->flags = 0;
    }

    pair[0] = fd0;
    pair[1] = fd1;
    /* Same descriptor twice would make the two ends indistinguishable to poll()/
     * epoll(): never hand that out, and say so instead of returning a poisoned
     * pair. */
    if (fd0 == fd1) {
        (void)fd_close_slot(tid, fd0);
        (void)unix_close_fd(fds[0]);
        (void)unix_close_fd(fds[1]);
        return (uint64_t)(int64_t)-24;
    }
    memcpy((void *)(uintptr_t)sv_out, pair, sizeof pair);
    return 0;
}

/* One readiness pass over a pollfd array; fills revents and returns the number
 * of ready descriptors. Split out so the blocking path can re-scan after every
 * wakeup without copying the dispatch twice. */
static int poll_scan(struct pollfd_abi *pfd, int n)
{
    int ready = 0;

    for (int i = 0; i < n; i++) {
        const int fd = pfd[i].fd;
        int ev = 0;

        if (fd >= 0 && dev_io_is_fd(fd)) {
            ev = dev_io_poll(fd, (uint16_t)pfd[i].events);
        } else if (fd >= 0) {
            const int ipc = unix_is_fd(fd) ? fd : fd_pipe_end(fd);
            if (ipc >= 0 && unix_is_fd(ipc)) {
                ev = unix_poll_fd(ipc);
            } else if (ipc >= 0) {
                ev = UNIX_POLLIN | UNIX_POLLOUT;
            } else if (fd == 0) {
                ev = UNIX_POLLIN;
            } else {
                ev = UNIX_POLLOUT;
            }
        }
        pfd[i].revents = (int16_t)(ev & (int)pfd[i].events);
        if (pfd[i].revents) ready++;
    }
    return ready;
}

static uint64_t sys_unix_poll(uint64_t fds_ptr, uint64_t nfds, uint64_t timeout_ms,
                              uint64_t a4, uint64_t a5, uint64_t a6)
{
    struct pollfd_abi pfd[16];
    int n = (int)nfds;
    int ready;

    (void)a4; (void)a5; (void)a6;
    if (nfds == 0 || fds_ptr == 0) return 0;
    if (n < 0) return (uint64_t)(int64_t)-22;
    if (n > 16) n = 16;
    EL0_CHECK(fds_ptr, (uint64_t)n * sizeof pfd[0]);
    memcpy(pfd, (const void *)(uintptr_t)fds_ptr, (uint64_t)n * sizeof pfd[0]);

    ready = poll_scan(pfd, n);
    if (ready == 0 && timeout_ms > 0) {
        /* W2: really block (the old code spun on g_tick_count with `pause`, which
         * kept the CPU busy and made "idle ticks while sleeping" meaningless).
         * The sleeper halts the CPU (or yields to a runnable sibling process) and
         * is woken by unix_socket.c / the device layer through the IPC wait
         * queue; a spurious wakeup just costs one more readiness scan. */
        const uint64_t deadline = waitq_now_ms() + timeout_ms;
        for (;;) {
            uint64_t now = waitq_now_ms();
            int rc;
            if (now >= deadline) break;
            rc = waitq_wait(ipc_waitq(), "poll", deadline - now);
            ready = poll_scan(pfd, n);
            if (ready > 0) break;
            if (rc != 0) break;              /* timed out */
        }
    }
    memcpy((void *)(uintptr_t)fds_ptr, pfd, (uint64_t)n * sizeof pfd[0]);
    return (uint64_t)(int64_t)ready;
}

/* Called from kmain after syscalls2_register(). */
static uint64_t sys_unix_sendmsg(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
static uint64_t sys_unix_recvmsg(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

int syscall_unix_register(void)
{
    extern uint64_t sys_memfd_create(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t);
    extern uint64_t sys_mmap(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                             uint64_t);
    syscall_register(7, sys_unix_poll);          /* poll(2) */
    syscall_register(53, sys_unix_socketpair);   /* socketpair(AF_UNIX) */
    syscall_register(319, sys_memfd_create);     /* memfd_create */
    syscall_register(46, sys_unix_sendmsg);      /* sendmsg (SCM_RIGHTS) */
    syscall_register(47, sys_unix_recvmsg);      /* recvmsg (SCM_RIGHTS) */
    syscall_register(9, sys_mmap);               /* mmap (re-registered for MAP_SHARED) */
    return 6;
}

/* ---- v0.55.0: sendmsg/recvmsg with SCM_RIGHTS (Wayland prerequisite 3) ------
 * x86_64 msghdr layout: name(8) namelen(4+4) iov(8) iovlen(8) control(8)
 * controllen(8) flags(4+4) = 56 bytes. We accept at most 8 iovecs and 4 KiB of
 * data, and at most 4 passed descriptors per call. */
struct iovec_abi { uint64_t base; uint64_t len; };
struct msghdr_abi {
    uint64_t name; uint32_t namelen; uint32_t pad0;
    uint64_t iov; uint64_t iovlen;
    uint64_t control; uint64_t controllen;
    uint32_t flags; uint32_t pad1;
};
struct cmsghdr_abi { uint64_t len; int32_t level; int32_t type; };

static uint64_t sys_unix_sendmsg(uint64_t fd, uint64_t msg_ptr, uint64_t flags,
                                 uint64_t a4, uint64_t a5, uint64_t a6)
{
    struct msghdr_abi mh;
    struct iovec_abi iov[8];
    uint8_t buf[4096];
    uint64_t total = 0;
    uint32_t n;

    (void)flags; (void)a4; (void)a5; (void)a6;
    if (msg_ptr == 0) return (uint64_t)(int64_t)-22;
    EL0_CHECK(msg_ptr, sizeof mh);
    memcpy(&mh, (const void *)(uintptr_t)msg_ptr, sizeof mh);
    n = (uint32_t)mh.iovlen;
    if (n == 0 || n > 8 || mh.iov == 0) return (uint64_t)(int64_t)-22;
    EL0_CHECK(mh.iov, (uint64_t)n * sizeof iov[0]);
    memcpy(iov, (const void *)(uintptr_t)mh.iov, (uint64_t)n * sizeof iov[0]);

    for (uint32_t i = 0; i < n && total < sizeof buf; i++) {
        uint64_t len = iov[i].len;
        if (len > sizeof buf - total) len = sizeof buf - total;
        if (len == 0) continue;
        EL0_CHECK(iov[i].base, len);
        memcpy(buf + total, (const void *)(uintptr_t)iov[i].base, len);
        total += len;
    }
    if (total > 0) {
        const int w = unix_is_fd((int)fd) ? unix_write_fd((int)fd, buf, (uint32_t)total)
                                          : -22;
        if (w < 0) return (uint64_t)(int64_t)w;
    }
    /* ancillary data: walk the control buffer looking for SCM_RIGHTS */
    if (mh.control != 0 && mh.controllen >= 16) {
        uint32_t off = 0;
        EL0_CHECK(mh.control, mh.controllen);
        while (off + 16 <= mh.controllen) {
            struct cmsghdr_abi ch;
            memcpy(&ch, (const void *)(uintptr_t)(mh.control + off), sizeof ch);
            if (ch.len < 16 || off + ch.len > mh.controllen) break;
            if (ch.level == SCM_SOL_SOCKET_ && ch.type == SCM_RIGHTS_) {
                const uint32_t nfd = (uint32_t)((ch.len - 16) / 4);
                int fds[4];
                if (nfd > 4) return (uint64_t)(int64_t)-22;
                memcpy(fds, (const void *)(uintptr_t)(mh.control + off + 16),
                       (uint64_t)nfd * 4);
                {
                    const int r = unix_send_fds((int)fd, fds, (int)nfd);
                    if (r < 0) return (uint64_t)(int64_t)r;
                }
            }
            off += (uint32_t)((ch.len + 7) & ~7ull);
        }
    }
    return total;
}

static uint64_t sys_unix_recvmsg(uint64_t fd, uint64_t msg_ptr, uint64_t flags,
                                 uint64_t a4, uint64_t a5, uint64_t a6)
{
    struct msghdr_abi mh;
    struct iovec_abi iov[8];
    uint8_t buf[4096];
    uint32_t n;
    int got;

    (void)flags; (void)a4; (void)a5; (void)a6;
    if (msg_ptr == 0 || !unix_is_fd((int)fd)) return (uint64_t)(int64_t)-22;
    EL0_CHECK(msg_ptr, sizeof mh);
    memcpy(&mh, (const void *)(uintptr_t)msg_ptr, sizeof mh);
    n = (uint32_t)mh.iovlen;
    if (n == 0 || n > 8 || mh.iov == 0) return (uint64_t)(int64_t)-22;
    EL0_CHECK(mh.iov, (uint64_t)n * sizeof iov[0]);
    memcpy(iov, (const void *)(uintptr_t)mh.iov, (uint64_t)n * sizeof iov[0]);

    got = unix_read_fd((int)fd, buf, sizeof buf);
    if (got < 0) return (uint64_t)(int64_t)got;

    {
        uint64_t left = (uint64_t)got;
        uint64_t off = 0;
        for (uint32_t i = 0; i < n && left > 0; i++) {
            uint64_t len = iov[i].len;
            if (len > left) len = left;
            if (len == 0) continue;
            EL0_CHECK(iov[i].base, len);
            memcpy((void *)(uintptr_t)iov[i].base, buf + off, len);
            off += len;
            left -= len;
            iov[i].len = len;
        }
        EL0_CHECK(mh.iov, (uint64_t)n * sizeof iov[0]);
        memcpy((void *)(uintptr_t)mh.iov, iov, (uint64_t)n * sizeof iov[0]);
    }

    /* hand any queued descriptors over in a SCM_RIGHTS cmsg */
    if (mh.control != 0 && mh.controllen >= 16) {
        int fds[4];
        const int nfd = unix_recv_fds((int)fd, fds, 4);
        if (nfd > 0) {
            struct cmsghdr_abi ch;
            const uint64_t clen = 16 + (uint64_t)nfd * 4;
            ch.len = clen;
            ch.level = SCM_SOL_SOCKET_;
            ch.type = SCM_RIGHTS_;
            EL0_CHECK(mh.control, clen);
            memcpy((void *)(uintptr_t)mh.control, &ch, sizeof ch);
            memcpy((void *)(uintptr_t)(mh.control + 16), fds, (uint64_t)nfd * 4);
            mh.controllen = (uint32_t)((clen + 7) & ~7ull);
        } else {
            mh.controllen = 0;
        }
        EL0_CHECK(msg_ptr, sizeof mh);
        memcpy((void *)(uintptr_t)msg_ptr, &mh, sizeof mh);
    }
    return (uint64_t)(int64_t)got;
}
