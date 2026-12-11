/* SutureOS: wait queues + real blocking sleeps (W2, kernel/sched).
 *
 * The kernel used to have exactly one way to wait for a condition: spin with
 * `pause` until a tick counter ran out (see kernel/syscall/syscalls.c's old
 * poll, kernel/ipc/pipe.c's bounded read). That is not sleeping: the CPU is
 * busy, the idle task never runs and "idle ticks" cannot be measured.
 *
 * This module gives the kernel a real blocking primitive:
 *
 *   waitq_wait(q, reason, timeout_ms)
 *     1. snapshot the queue generation,
 *     2. while the generation is unchanged and the deadline has not passed:
 *        - yield to another ring-3 process when one is runnable
 *          (proc_yield(), exported by kernel/syscall/process.c),
 *        - otherwise `sti; hlt` so the CPU really halts until the next
 *          interrupt. The timer hook then counts an idle tick.
 *     3. return 0 when woken, -ETIMEDOUT (110) on timeout.
 *
 * Wakeups are event driven from the producer side (unix_socket.c calls
 * waitq_wake() when bytes arrive or the peer closes); the sleeper itself
 * re-checks its condition at every tick, i.e. wake *detection* has 100 Hz
 * granularity. That is a documented limitation, not a hidden spin loop.
 *
 * Interrupt safety: the sleeper runs on the caller's own kernel stack (a
 * `syscall`-gate frame). `hlt` is only entered with interrupts enabled for the
 * duration of the halt; the previous IF state is restored afterwards. No code
 * in this file switches stacks or processes from interrupt context.
 */
#ifndef SUTUREOS_SCHED_WAITQ_H
#define SUTUREOS_SCHED_WAITQ_H

#include <stitch/types.h>

/* -ETIMEDOUT; kept local so this header does not drag in errno.h */
#define WAITQ_ETIMEDOUT 110

/* A wait queue is just a rendezvous point plus a generation counter: a sleeper
 * remembers the generation it saw and wakes up as soon as it changes. Nothing
 * is allocated, so a queue can live in .bss or in a driver structure. */
typedef struct waitq {
    const char *name;
    uint32_t    waiters;    /* live sleepers, diagnostics only */
    uint32_t    wakes;      /* total wake broadcasts, diagnostics only */
    uint32_t    generation; /* bumped by every wake */
} waitq_t;

void waitq_init(waitq_t *q, const char *name);

/* Sleep until `q` is woken or `timeout_ms` elapses. Returns 0 when woken and
 * -WAITQ_ETIMEDOUT on timeout. Outside a ring-3 session (the shell itself) the
 * caller gets the same semantics: it halts instead of yielding. */
int waitq_wait(waitq_t *q, const char *reason, uint64_t timeout_ms);

/* Wake every current sleeper (bumps the generation). Safe from any context that
 * may call into the kernel; it touches two integers only. */
void waitq_wake(waitq_t *q);

/* Shared wait queue for IPC readiness: unix_socket.c / pipe producers wake it,
 * read()/poll() sleep on it. One queue keeps the wake path allocation-free; a
 * spurious wakeup only costs one extra readiness scan. */
waitq_t *ipc_waitq(void);

/* Number of sleepers currently blocked on any queue (diagnostics). */
uint32_t waitq_total_waiters(void);

/* Milliseconds since boot, derived from the 100 Hz system tick. */
uint64_t waitq_now_ms(void);

/* Halt the CPU until the next interrupt with interrupts enabled. Used by the
 * blocking loop and by the kernel idle task; counts one suspend/suspend-resume
 * pair for the statistics. */
void sched_halt_until_irq(void);

#endif /* SUTUREOS_SCHED_WAITQ_H */
