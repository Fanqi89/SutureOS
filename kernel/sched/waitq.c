/* SutureOS: wait queues + real blocking sleeps (W2) - see waitq.h. */
#include "waitq.h"

#include <stitch/console.h>
#include <stitch/string.h>
#include "sched_stats.h"
#include "../syscall/dev_io.h"     /* dev_io_sleep_fn: the device layer's sleeper */
#include "../ipc/unix_socket.h" /* UNIX_POLLIN for the device readiness probe */

extern volatile uint64_t g_tick_count;

/* The one queue IPC producers wake and IPC consumers sleep on. */
static waitq_t g_ipc_wq;

waitq_t *ipc_waitq(void)
{
    if (g_ipc_wq.name == NULL) waitq_init(&g_ipc_wq, "ipc");
    return &g_ipc_wq;
}

void waitq_init(waitq_t *q, const char *name)
{
    if (q == NULL) return;
    q->name = name;
    q->waiters = 0;
    q->wakes = 0;
    q->generation = 1;      /* 0 means "uninitialised" */
}

uint64_t waitq_now_ms(void)
{
    return g_tick_count * 10ull;    /* the system tick is programmed to 100 Hz */
}

void waitq_wake(waitq_t *q)
{
    if (q == NULL) return;
    if (q->generation == 0) q->generation = 1;
    q->generation++;
    q->wakes++;
    sched_stats_on_wakeup();
}

uint32_t waitq_total_waiters(void)
{
    return g_ipc_wq.waiters;
}

/* Halt until the next interrupt, leaving IF as we found it.
 *
 * The timer ISR keeps running while halted (that is the point), and it only
 * touches counters plus the reschedule flag, so no stack switch happens here. */
void sched_halt_until_irq(void)
{
    uint64_t flags;

    __asm__ volatile("pushfq; popq %0" : "=r"(flags));
    sched_stats_on_suspend();
    __asm__ volatile("sti; hlt; cli" : : : "memory");
    if ((flags & 0x200ull) != 0) __asm__ volatile("sti" : : : "memory");
}

int waitq_wait(waitq_t *q, const char *reason, uint64_t timeout_ms)
{
    /* proc_yield()/proc_current_pid() are the process scheduler's public
     * surface; both are no-ops outside a ring-3 session. */
    extern void proc_yield(void);
    extern int  proc_current_pid(void);

    const uint32_t gen = q ? q->generation : 0;
    const uint64_t start = waitq_now_ms();
    const uint64_t deadline = start + timeout_ms;
    const int in_proc = (proc_current_pid() > 0);
    int rc = 0;

    if (q == NULL) return 0;
    if (timeout_ms == 0) return -WAITQ_ETIMEDOUT;

    if (q->generation == 0) q->generation = 1;
    q->waiters++;
    sched_stats_on_block(reason, timeout_ms, in_proc);

    for (;;) {
        if (q->generation != gen) { rc = 0; break; }
        if (waitq_now_ms() >= deadline) { rc = -WAITQ_ETIMEDOUT; break; }
        /* Let a sibling process use the CPU while we wait. */
        if (in_proc) proc_yield();
        /* Really sleep: the CPU halts until the next interrupt. */
        sched_halt_until_irq();
    }

    if (q->waiters > 0) q->waiters--;
    sched_stats_on_unblock(reason, rc, waitq_now_ms() - start);
    return rc;
}

/* ---- device-layer sleeper (dev_io_sleep_fn, see kernel/syscall/dev_io.h) ----
 *
 * W3's /dev/input/event0 read() wants to block until an event is pending. The
 * device layer owns the readiness predicate (dev_io_poll), so the scheduler only
 * provides the sleeping: poll the predicate, and while it is not ready sleep for
 * a short slice. Input events are produced by the PS/2 polling path, which has
 * no wake hook of its own, hence the 10 ms slice (one system tick) instead of a
 * pure event wait - that is the documented granularity, not a spin: the CPU is
 * halted between checks.
 */
/* What dev_io_read() calls. Returns 0 once the fd is readable (or the timeout
 * expired) and -EINTR only when a sleep was interrupted - this kernel has no
 * signal delivery to ring 3 yet, so in practice it always answers 0. */
static int sched_dev_io_sleep(int fd, int timeout_ms)
{
    const uint64_t start = waitq_now_ms();
    const uint64_t deadline = start + (uint64_t)(timeout_ms > 0 ? timeout_ms : 0);

    if (timeout_ms <= 0) return 0;
    for (;;) {
        if ((dev_io_poll(fd, UNIX_POLLIN) & UNIX_POLLIN) != 0) return 0;
        if (waitq_now_ms() >= deadline) return 0;
        (void)waitq_wait(ipc_waitq(), "devio", 10);
    }
}

/* Called by sched_stats_init() (kernel/sched/sched_stats.c), i.e. before the
 * scheduler starts, so a device read that blocks after boot always finds it. */
void sched_install_dev_io_sleeper(void)
{
    /* dev_io_set_sleep_fn() is W3's (kernel/syscall/dev_io.c): it stores the
     * pointer its read() path calls when no event is pending. */
    dev_io_set_sleep_fn(sched_dev_io_sleep);
}
