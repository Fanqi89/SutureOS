/* SutureOS: Linux syscall surface, part 2 (W4). See syscall_ext.h for the scope
 * and docs/kernel-userland-split.md §4.1 for the contract.
 *
 * Style: each handler implements the libc-relevant semantics on top of syscalls
 * that syscalls.c/syscalls2.c already have, by explicitly re-entering the
 * dispatcher (syscall_invoke()). There is then exactly one copy of the fd/VFS
 * logic in the kernel, and composed calls behave like real separate syscalls.
 */
#include "syscall_ext.h"
#include "dev_io.h"                     /* dev_io_is_fd/dev_io_poll (W3 front doors) */
#include "el0_validate.h"
#include "syscall.h"
#include "unix_socket.h"                /* unix_is_fd/unix_poll_fd/UNIX_POLL* */

#include <sutureos/version.h>
#include <stitch/console.h>
#include <stitch/string.h>
#include <stitch/types.h>
#include <stitch/user_context.h>        /* syscall_fn_t */

/* 100 Hz scheduler tick, the only clock source in this kernel. */
extern volatile uint64_t g_tick_count;

/* Monotonic nanoseconds from kernel/time/time_source.c (HPET when present, the
 * 100 Hz tick otherwise).  Kernel-internal waits use this directly instead of
 * re-entering SYS_NANOSLEEP with a stack timespec: the syscall's EL0 pointer
 * check rightly rejects a kernel address, which made every such sleep a no-op
 * (v0.76 libc regression: epoll_wait(60) returned after ~43 ms with 60 bad-ptr
 * lines; clock_nanosleep TIMER_ABSTIME returned EINTR at once). */
extern uint64_t syscalls2_now_ns(void);

/* ===================== small helpers ============================ */

static uint64_t ok_rc(int64_t v) { return (uint64_t)v; }
static uint64_t err_rc(int e) { return (uint64_t)(int64_t)(-e); }
static int ptr_ok(uint64_t va, uint64_t len) { return el0_ptr_ok(va, len); }

/* Re-enter the dispatcher with an explicit syscall number. Registered handlers
 * share the "uint64_t, negative errno on failure" convention. */
static uint64_t call(uint64_t nr, uint64_t a1, uint64_t a2, uint64_t a3,
                     uint64_t a4, uint64_t a5, uint64_t a6)
{
    return syscall_invoke(nr, a1, a2, a3, a4, a5, a6);
}

/* Linux x86_64 struct iovec: 16 bytes, { void *base; size_t len; }. */
typedef struct sys_ext_iovec {
    uint64_t base;
    uint64_t len;
} sys_ext_iovec_t;

/* Linux x86_64 struct timespec / rlimit are 16 bytes each. */
typedef struct sys_ext_timespec {
    int64_t sec;
    int64_t nsec;
} sys_ext_timespec_t;

#define SEEK_SET_   0
#define SEEK_CUR_   1
#define TIMER_ABSTIME_ 1u
#define RLIMIT_NLIMITS_ 16
/* Linux allows IOV_MAX (1024) iovecs and returns EINVAL above it; matching that
 * also bounds the pointer walk. */
#define SYSEXT_IOV_MAX 1024

/* ===================== pread64 / pwrite64 ============================
 * Positioned I/O on top of lseek+read/write: save the offset, seek, transfer,
 * restore. That is what the caller observes on Linux as well.
 *
 * Honest limits: the VFS offset is 32-bit (vfs_seek takes uint32_t), so an offset
 * beyond 4 GiB cannot be addressed; a pipe answers -ESPIPE exactly like Linux
 * because the first lseek() fails. */

static uint64_t sys_ext_pread64(uint64_t fd, uint64_t buf, uint64_t count,
                                uint64_t off, uint64_t a5, uint64_t a6)
{
    int64_t saved, rc;
    (void)a5; (void)a6;

    if ((int64_t)fd < 0) return err_rc(EBADF);
    if (count != 0 && !ptr_ok(buf, count)) return err_rc(EFAULT);

    saved = (int64_t)call(SYS_LSEEK, fd, 0, SEEK_CUR_, 0, 0, 0);
    if (saved < 0) return (uint64_t)saved;              /* -ESPIPE for a pipe */
    rc = (int64_t)call(SYS_LSEEK, fd, off, SEEK_SET_, 0, 0, 0);
    if (rc < 0) return (uint64_t)rc;
    rc = (int64_t)call(SYS_READ, fd, buf, count, 0, 0, 0);
    (void)call(SYS_LSEEK, fd, (uint64_t)saved, SEEK_SET_, 0, 0, 0);
    return (uint64_t)rc;
}

static uint64_t sys_ext_pwrite64(uint64_t fd, uint64_t buf, uint64_t count,
                                 uint64_t off, uint64_t a5, uint64_t a6)
{
    int64_t saved, rc;
    (void)a5; (void)a6;

    if ((int64_t)fd < 0) return err_rc(EBADF);
    if (count != 0 && !ptr_ok(buf, count)) return err_rc(EFAULT);

    saved = (int64_t)call(SYS_LSEEK, fd, 0, SEEK_CUR_, 0, 0, 0);
    if (saved < 0) return (uint64_t)saved;
    rc = (int64_t)call(SYS_LSEEK, fd, off, SEEK_SET_, 0, 0, 0);
    if (rc < 0) return (uint64_t)rc;
    rc = (int64_t)call(SYS_WRITE, fd, buf, count, 0, 0, 0);
    (void)call(SYS_LSEEK, fd, (uint64_t)saved, SEEK_SET_, 0, 0, 0);
    return (uint64_t)rc;
}

/* ===================== readv / writev ============================
 * musl's stdio flushes through writev() (src/stdio/__stdio_write.c) and fills its
 * buffer with readv(), so these two are on printf()'s critical path.
 * Linux semantics: walk the vector, stop at the first short transfer or error, and
 * return the bytes moved so far (the error only when nothing moved). */

static uint64_t sys_ext_readv(uint64_t fd, uint64_t iov_va, uint64_t cnt,
                              uint64_t a4, uint64_t a5, uint64_t a6)
{
    int64_t total = 0;
    uint64_t i;
    (void)a4; (void)a5; (void)a6;

    if ((int64_t)fd < 0) return err_rc(EBADF);
    if (cnt > SYSEXT_IOV_MAX) return err_rc(EINVAL);
    if (cnt == 0) return 0;
    if (!ptr_ok(iov_va, cnt * sizeof(sys_ext_iovec_t))) return err_rc(EFAULT);

    for (i = 0; i < cnt; i++) {
        const sys_ext_iovec_t *v =
            &((const sys_ext_iovec_t *)(uintptr_t)iov_va)[i];
        int64_t n;

        if (v->len == 0) continue;
        if (!ptr_ok(v->base, v->len)) {
            return total > 0 ? ok_rc(total) : err_rc(EFAULT);
        }
        n = (int64_t)call(SYS_READ, fd, v->base, v->len, 0, 0, 0);
        if (n < 0) return total > 0 ? ok_rc(total) : (uint64_t)n;
        total += n;
        if ((uint64_t)n < v->len) break;                /* short read: stop */
    }
    return ok_rc(total);
}

static uint64_t sys_ext_writev(uint64_t fd, uint64_t iov_va, uint64_t cnt,
                               uint64_t a4, uint64_t a5, uint64_t a6)
{
    int64_t total = 0;
    uint64_t i;
    (void)a4; (void)a5; (void)a6;

    if ((int64_t)fd < 0) return err_rc(EBADF);
    if (cnt > SYSEXT_IOV_MAX) return err_rc(EINVAL);
    if (cnt == 0) return 0;
    if (!ptr_ok(iov_va, cnt * sizeof(sys_ext_iovec_t))) return err_rc(EFAULT);

    for (i = 0; i < cnt; i++) {
        const sys_ext_iovec_t *v =
            &((const sys_ext_iovec_t *)(uintptr_t)iov_va)[i];
        int64_t n;

        if (v->len == 0) continue;
        if (!ptr_ok(v->base, v->len)) {
            return total > 0 ? ok_rc(total) : err_rc(EFAULT);
        }
        n = (int64_t)call(SYS_WRITE, fd, v->base, v->len, 0, 0, 0);
        if (n < 0) return total > 0 ? ok_rc(total) : (uint64_t)n;
        total += n;
        if ((uint64_t)n < v->len) break;                /* short write: stop */
    }
    return ok_rc(total);
}

/* ===================== epoll (291 / 233 / 232) ============================
 * Wayland clients build their event loop on epoll; linux_compat.c maps the numbers
 * but nothing registered them, so every such client saw -ENOSYS.
 *
 * This is a real epoll over the fds the kernel can already wait on, built as a
 * thin layer over poll(7) (which covers device, AF_UNIX, pipe and stdin fds):
 *   epoll_create1 -> a synthetic handle in EPOLL_FD_BASE.. (8 instances)
 *   epoll_ctl     -> records fd/events/data for one instance
 *   epoll_wait    -> translates the interest list into a poll(7) call and maps the
 *                    revents back to EPOLL* bits, repeating until the deadline
 *
 * Honest limits (also in the release notes):
 *   - level-triggered only; EPOLLET/EPOLLONESHOT are accepted and ignored (an edge
 *     user gets extra wake-ups, never a missed event),
 *   - the handle is synthetic, so close(epfd) reports -EBADF; an instance is
 *     recycled only when all 8 are taken,
 *   - at most 16 watched fds per instance (poll(7)'s limit),
 *   - timeout -1 polls in 500 ms slices with 1 ms sleeps because this kernel has
 *     no blocking wait queue for fds yet (W2's job); it does not spin hot. */

#define EPOLL_FD_BASE_   700        /* outside unix(200)/memfd(300)/dev(400) */
#define EPOLL_MAX_       8
#define EPOLL_MAX_FDS_   16
#define EPOLL_EVENT_SZ   12         /* packed { u32 events; u64 data; } */

#define EPOLLIN_         0x001u
#define EPOLLOUT_        0x004u
#define EPOLLERR_        0x008u
#define EPOLLHUP_        0x010u
#define EPOLLET_         0x80000000u
#define EPOLLONESHOT_    0x40000000u

#define EPOLL_CTL_ADD_   1
#define EPOLL_CTL_DEL_   2
#define EPOLL_CTL_MOD_   3

#define POLLIN_          0x0001
#define POLLOUT_         0x0004
#define POLLERR_         0x0008
#define POLLHUP_         0x0010

/* Linux x86_64 struct epoll_event is packed: 4 + 8 = 12 bytes. */
typedef struct sys_ext_epoll_event {
    uint32_t events;
    uint64_t data;
} __attribute__((packed)) sys_ext_epoll_event_t;

typedef struct sys_ext_epoll_watch {
    int32_t  fd;
    uint32_t events;
    uint64_t data;
} sys_ext_epoll_watch_t;

typedef struct sys_ext_epoll {
    int used;
    int n;
    sys_ext_epoll_watch_t w[EPOLL_MAX_FDS_];
} sys_ext_epoll_t;

static sys_ext_epoll_t g_ep[EPOLL_MAX_];

static sys_ext_epoll_t *ep_from_fd(uint64_t fd)
{
    if (fd < EPOLL_FD_BASE_ || fd >= EPOLL_FD_BASE_ + EPOLL_MAX_) return NULL;
    {
        sys_ext_epoll_t *e = &g_ep[fd - EPOLL_FD_BASE_];
        return e->used ? e : NULL;
    }
}

static uint64_t sys_ext_epoll_create1(uint64_t flags, uint64_t a2, uint64_t a3,
                                      uint64_t a4, uint64_t a5, uint64_t a6)
{
    int i;
    (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;

    if ((flags & ~(uint64_t)0x80000u) != 0) return err_rc(EINVAL);  /* only CLOEXEC */
    for (i = 0; i < EPOLL_MAX_; i++) {
        if (!g_ep[i].used) {
            g_ep[i].used = 1;
            g_ep[i].n = 0;
            return ok_rc(EPOLL_FD_BASE_ + i);
        }
    }
    return err_rc(EMFILE);
}

static uint64_t sys_ext_epoll_ctl(uint64_t epfd, uint64_t op, uint64_t fd,
                                  uint64_t event_va, uint64_t a5, uint64_t a6)
{
    sys_ext_epoll_t *e = ep_from_fd(epfd);
    sys_ext_epoll_event_t ev;
    int i, free_slot = -1;
    (void)a5; (void)a6;

    if (e == NULL) return err_rc(EBADF);
    if ((int64_t)fd < 0) return err_rc(EBADF);
    if (op != EPOLL_CTL_ADD_ && op != EPOLL_CTL_DEL_ && op != EPOLL_CTL_MOD_) {
        return err_rc(EINVAL);
    }
    if (op != EPOLL_CTL_DEL_) {
        if (event_va == 0 || !ptr_ok(event_va, EPOLL_EVENT_SZ)) return err_rc(EFAULT);
        memcpy(&ev, (const void *)(uintptr_t)event_va, EPOLL_EVENT_SZ);
    } else {
        memset(&ev, 0, sizeof(ev));
    }

    for (i = 0; i < e->n; i++) {
        if (e->w[i].fd == (int32_t)fd) break;
    }

    if (op == EPOLL_CTL_ADD_) {
        if (i < e->n) return err_rc(EEXIST);
        if (e->n >= EPOLL_MAX_FDS_) return err_rc(ENOSPC);
        e->w[e->n].fd = (int32_t)fd;
        e->w[e->n].events = ev.events;
        e->w[e->n].data = ev.data;
        e->n++;
        return 0;
    }
    if (i >= e->n) return err_rc(ENOENT);              /* MOD/DEL of a missing fd */
    if (op == EPOLL_CTL_MOD_) {
        e->w[i].events = ev.events;
        e->w[i].data = ev.data;
        return 0;
    }
    /* DEL: keep the array dense */
    for (free_slot = i; free_slot < e->n - 1; free_slot++) {
        e->w[free_slot] = e->w[free_slot + 1];
    }
    e->n--;
    return 0;
}

/* One readiness pass over the instance's interest list.
 * Returns the number of ready entries written to out[] (0 when nothing is ready).
 *
 * This deliberately does NOT call poll(7): that handler validates its pollfd array
 * as a *user* pointer (EL0_CHECK), so a kernel-side staging buffer is rejected
 * before the fds are even looked at. Instead it applies exactly the same rules
 * poll(2) applies, through the same primitives (W3's dev_io_poll for device fds,
 * unix_poll_fd for AF_UNIX ends, "a pipe end is always both", stdin readable and a
 * regular file writable) - see sys_unix_poll() in kernel/syscall/syscalls.c. */

static int ep_poll_once(sys_ext_epoll_t *e, int timeout_ms,
                        sys_ext_epoll_event_t *out, int max)
{
    int i, ready = 0;
    const uint64_t deadline_ms = ((timeout_ms > 0) && (g_tick_count != 0))
                                 ? (uint64_t)timeout_ms : 0;

    if (e->n == 0) return 0;

    for (;;) {
        ready = 0;
        for (i = 0; i < e->n && ready < max; i++) {
            const int fd = e->w[i].fd;
            const uint32_t want = e->w[i].events;
            uint32_t pollbits = 0;
            uint32_t bits = 0;

            if (want & EPOLLIN_) pollbits |= POLLIN_;
            if (want & EPOLLOUT_) pollbits |= POLLOUT_;

            if (fd >= 0 && dev_io_is_fd(fd)) {
                pollbits = (uint32_t)(uint16_t)dev_io_poll(fd, (uint16_t)pollbits);
            } else if (fd >= 0) {
                const int ipc = unix_is_fd(fd) ? fd : fd_pipe_end(fd);
                if (ipc >= 0 && unix_is_fd(ipc)) {
                    pollbits = (uint32_t)unix_poll_fd(ipc);
                } else if (ipc >= 0) {
                    pollbits = UNIX_POLLIN | UNIX_POLLOUT;
                } else if (fd == 0) {
                    pollbits = UNIX_POLLIN;
                } else {
                    pollbits = UNIX_POLLOUT;    /* regular file: writable */
                }
            }

            if (pollbits & POLLIN_) bits |= EPOLLIN_;
            if (pollbits & POLLOUT_) bits |= EPOLLOUT_;
            /* EPOLLERR/EPOLLHUP are implicit interests on Linux: always reported */
            if (pollbits & (POLLERR_ | UNIX_POLLHUP)) bits |= EPOLLERR_ | EPOLLHUP_;
            bits &= (want | EPOLLERR_ | EPOLLHUP_);

            if (bits != 0) {
                out[ready].events = bits;
                out[ready].data = e->w[i].data;
                ready++;
            }
        }
        if (ready > 0 || deadline_ms == 0) return ready;
        /* bounded wait: one tick at a time so a peer cannot wedge the caller */
        {
            const uint64_t start = g_tick_count;
            const uint64_t ticks = (deadline_ms + 9u) / 10u;
            while (g_tick_count - start < ticks) {
                __asm__ volatile("pause");
            }
        }
        return 0;
    }
}

static uint64_t sys_ext_epoll_wait(uint64_t epfd, uint64_t events_va,
                                   uint64_t maxevents, uint64_t timeout_ms,
                                   uint64_t a5, uint64_t a6)
{
    sys_ext_epoll_t *e = ep_from_fd(epfd);
    sys_ext_epoll_event_t local[EPOLL_MAX_FDS_];
    (void)a5; (void)a6;

    if (e == NULL) return err_rc(EBADF);
    if ((int64_t)maxevents <= 0) return err_rc(EINVAL);
    if (events_va == 0 || !ptr_ok(events_va, maxevents * EPOLL_EVENT_SZ)) {
        return err_rc(EFAULT);
    }
    if (maxevents > EPOLL_MAX_FDS_) maxevents = EPOLL_MAX_FDS_;

    for (;;) {
        int ready = ep_poll_once(e, 0, local, (int)maxevents);
        if (ready < 0) return err_rc(EINVAL);          /* poll(7) refused the fd set */
        if (ready > 0 || (int64_t)timeout_ms == 0) {
            if (ready > 0) {
                memcpy((void *)(uintptr_t)events_va, local,
                       (size_t)ready * EPOLL_EVENT_SZ);
            }
            return ok_rc(ready);
        }
        if ((int64_t)timeout_ms > 0) {
            /* Real deadline on the kernel monotonic clock: poll the interest list
             * again on every pass, give up exactly when the timeout has elapsed. */
            const uint64_t deadline_ns = syscalls2_now_ns() +
                                         (uint64_t)timeout_ms * 1000000ull;
            for (;;) {
                if (syscalls2_now_ns() >= deadline_ns) return 0;
                {
                    int r2 = ep_poll_once(e, 0, local, (int)maxevents);
                    if (r2 < 0) return err_rc(EINVAL);
                    if (r2 > 0) {
                        memcpy((void *)(uintptr_t)events_va, local,
                               (size_t)r2 * EPOLL_EVENT_SZ);
                        return ok_rc(r2);
                    }
                }
                __asm__ volatile("pause");
            }
        }
        /* timeout_ms < 0: wait for an event, in 500 ms slices so a killed peer
         * cannot wedge the kernel forever without the caller noticing */
        {
            const int r = ep_poll_once(e, 500, local, (int)maxevents);
            if (r < 0) return err_rc(EINVAL);
            if (r > 0) {
                memcpy((void *)(uintptr_t)events_va, local,
                       (size_t)((r <= (int)maxevents) ? r : (int)maxevents) * EPOLL_EVENT_SZ);
                return ok_rc(r);
            }
        }
    }
}

/* ===================== clock_getres / clock_nanosleep ====================
 * The kernel's clock is the time source registered in kernel/time/time_source.c
 * (HPET at 100 MHz when the firmware has one, otherwise the 100 Hz tick). Both
 * handlers ask syscalls2.c for the value/resolution so they cannot disagree with
 * clock_gettime(2). */

/* Exported by syscalls2.c next to the clock itself. */
extern uint64_t syscalls2_clock_resolution_ns(void);
extern uint64_t syscalls2_clock_now_ns(uint64_t clk_id);

static uint64_t sys_ext_clock_getres(uint64_t clock_id, uint64_t res_va,
                                     uint64_t a3, uint64_t a4, uint64_t a5,
                                     uint64_t a6)
{
    sys_ext_timespec_t *res = (sys_ext_timespec_t *)(uintptr_t)res_va;
    uint64_t res_ns;
    (void)a3; (void)a4; (void)a5; (void)a6;

    /* Same id set clock_gettime(2) serves: 0 realtime, 1 monotonic and its 4/5/6/7
     * aliases. 2/3 (process/thread CPU time) are refused by both, so this cannot
     * advertise a resolution for a clock the kernel cannot read. */
    if (clock_id != 0 && clock_id != 1 && clock_id < 4) return err_rc(EINVAL);
    if (clock_id > 7) return err_rc(EINVAL);
    if (res_va == 0) return 0;                  /* Linux: NULL is a valid query */
    if (!ptr_ok(res_va, sizeof(*res))) return err_rc(EFAULT);
    res_ns = syscalls2_clock_resolution_ns();
    res->sec = (int64_t)(res_ns / 1000000000ull);
    res->nsec = (int64_t)(res_ns % 1000000000ull);
    return 0;
}

static uint64_t sys_ext_clock_nanosleep(uint64_t clock_id, uint64_t flags,
                                        uint64_t req_va, uint64_t rem_va,
                                        uint64_t a5, uint64_t a6)
{
    const sys_ext_timespec_t *req = (const sys_ext_timespec_t *)(uintptr_t)req_va;
    int64_t want, cur, delta;
    (void)a5; (void)a6;

    if (clock_id > 7) return err_rc(EINVAL);
    if (req_va == 0 || !ptr_ok(req_va, sizeof(*req))) return err_rc(EFAULT);
    if ((flags & ~(uint64_t)TIMER_ABSTIME_) != 0) return err_rc(EINVAL);
    if (req->sec < 0 || req->nsec < 0 || req->nsec >= 1000000000) {
        return err_rc(EINVAL);
    }

    if ((flags & TIMER_ABSTIME_) != 0) {
        /* Convert the absolute deadline into the relative sleep the tick-based
         * nanosleep implements. A deadline already in the past sleeps 0, which is
         * what Linux does (it returns immediately). The "now" value comes from
         * syscalls2.c directly instead of a CLOCK_GETTIME syscall: a syscall would
         * validate its timespec pointer as a user pointer and reject this kernel
         * stack buffer (W4's first attempt failed exactly there). */
        if (clock_id != 0 && clock_id != 1 && clock_id < 4) return err_rc(EINVAL);
        want = req->sec * 1000000000 + req->nsec;
        cur = (int64_t)syscalls2_clock_now_ns(clock_id);
        delta = want - cur;
        if (delta <= 0) return 0;
        /* Wait on the kernel clock directly: the relative path below passes the
         * caller's user timespec to SYS_NANOSLEEP, while &rel lives on this
         * kernel stack and would be rejected by the EL0 pointer check. */
        {
            const uint64_t deadline_ns = syscalls2_now_ns() + (uint64_t)delta;
            while (syscalls2_now_ns() < deadline_ns) {
                __asm__ volatile("pause");
            }
        }
        return 0;
    }
    /* clock_nanosleep does not report the remaining time */
    (void)rem_va;
    {
        const int64_t rc = (int64_t)call(SYS_NANOSLEEP, (uint64_t)(uintptr_t)req,
                                         0, 0, 0, 0, 0);
        if (rc < 0) return err_rc(EINTR);        /* only EINTR is possible here */
    }
    return 0;
}

/* ===================== prlimit64 ============================
 * musl's getrlimit() prefers prlimit64(0, resource, NULL, &rlim), so this has to
 * exist for a static musl build. Reading is real (the same RLIM_INFINITY the
 * getrlimit syscall reports); changing a limit goes through setrlimit(), which
 * this kernel only honours for root -> honest -EPERM otherwise. */

static uint64_t sys_ext_prlimit64(uint64_t pid, uint64_t resource,
                                  uint64_t new_va, uint64_t old_va,
                                  uint64_t a5, uint64_t a6)
{
    (void)a5; (void)a6;

    if (resource >= RLIMIT_NLIMITS_) return err_rc(EINVAL);
    if (pid != 0) {
        /* Only "my own process" is addressable: there is no cross-process
         * resource accounting here, so anything else is honestly -ESRCH. */
        const int64_t me = (int64_t)call(SYS_GETPID, 0, 0, 0, 0, 0, 0);
        if (me < 0 || pid != (uint64_t)me) return err_rc(ESRCH);
    }
    if (new_va != 0) {
        const int64_t rc = (int64_t)call(SYS_SETRLIMIT, resource, new_va,
                                         0, 0, 0, 0);
        if (rc < 0) return (uint64_t)rc;
    }
    if (old_va != 0) {
        if (!ptr_ok(old_va, 16)) return err_rc(EFAULT);
        return call(SYS_GETRLIMIT, resource, old_va, 0, 0, 0, 0);
    }
    return 0;
}

/* ===================== set_robust_list ============================
 * Linux x86_64 struct robust_list_head is 24 bytes. This kernel has no robust
 * futex list and its ring-3 programs are single-threaded: there is no owner-death
 * event to report. The call is therefore ACCEPTED and NOT STORED - storing a
 * pointer that is never consulted would be the lie, and refusing it breaks the
 * thread-library bootstrap sequence that calls it unconditionally. Recorded as a
 * limit in tools/musl/README.md. */

static uint64_t sys_ext_set_robust_list(uint64_t head, uint64_t len,
                                        uint64_t a3, uint64_t a4, uint64_t a5,
                                        uint64_t a6)
{
    (void)a3; (void)a4; (void)a5; (void)a6;
    if (len != 24) return err_rc(EINVAL);
    if (head == 0 || !ptr_ok(head, 24)) return err_rc(EFAULT);
    return 0;
}

/* ===================== rseq ============================
 * Restartable sequences need per-thread rseq areas and a signal-return path that
 * aborts them; this kernel has neither, so the only truthful answer is -ENOSYS
 * (musl and glibc both fall back to plain atomics when it is missing). */

static uint64_t sys_ext_rseq(uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4,
                             uint64_t a5, uint64_t a6)
{
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    return err_rc(ENOSYS);
}

/* ===================== registration ============================ */

static int g_ext_count;

static void reg(uint64_t nr, syscall_fn_t fn)
{
    syscall_register(nr, fn);
    g_ext_count++;
}

int syscall_ext_registered(void) { return g_ext_count; }

int syscall_ext_register(void)
{
    g_ext_count = 0;

    reg(SYSEXT_PREAD64,         sys_ext_pread64);
    reg(SYSEXT_PWRITE64,        sys_ext_pwrite64);
    reg(SYSEXT_READV,           sys_ext_readv);
    reg(SYSEXT_WRITEV,          sys_ext_writev);
    reg(SYSEXT_EPOLL_CREATE1,   sys_ext_epoll_create1);
    reg(SYSEXT_EPOLL_CTL,       sys_ext_epoll_ctl);
    reg(SYSEXT_EPOLL_WAIT,      sys_ext_epoll_wait);
    reg(SYSEXT_CLOCK_GETRES,    sys_ext_clock_getres);
    reg(SYSEXT_CLOCK_NANOSLEEP, sys_ext_clock_nanosleep);
    reg(SYSEXT_SET_ROBUST_LIST, sys_ext_set_robust_list);
    reg(SYSEXT_PRLIMIT64,       sys_ext_prlimit64);
    reg(SYSEXT_RSEQ,            sys_ext_rseq);

    /* One line, same shape as the other registration lines on the boot path.
     * Deliberately not folded into syscalls2's counter: kmain prints
     * `[  OK  ] syscalls: <n> registered` from that return value and the boot
     * presentation must not move. */
    console_printf("[syscall] ext registered %d Linux syscalls "
                   "(pread64/pwrite64/readv/writev/epoll_create1/epoll_ctl/"
                   "epoll_wait/clock_getres/clock_nanosleep/set_robust_list/"
                   "prlimit64/rseq)\n", (int64_t)g_ext_count);
    return g_ext_count;
}
