/* SutureOS: scheduler statistics + the tick hook (W2, kernel/sched).
 *
 * Two jobs, both needed by the W2 acceptance:
 *
 * 1. `sched_stats()` - the counters the contract asks for: idle ticks,
 *    context switches, runnable tasks, plus sleep/wake/preempt counters. The
 *    timer hook (kernel/main/init.c) feeds idle/last-tick, the wait queues feed
 *    block/wake, the process scheduler feeds context switches (through
 *    sched_stats_on_switch(), called from the seam when it exists).
 *
 * 2. `sched_tick_hook()` - called once per 100 Hz tick from the timer ISR, on
 *    the BSP, *after* g_tick_count was bumped and *before* the EOI. It
 *      - counts an idle tick when the CPU was halted in a blocking wait
 *        (the sleeper sets the flag just before `hlt`),
 *      - offers the tick to the ring-3 preemption seam
 *        (proc_tick_preempt(), weak: absent until kernel/syscall/process.c
 *        exports it),
 *      - keeps the "last observed tick" so the report can show a real rate.
 *
 * Nothing here switches stacks or tasks from interrupt context: the hook only
 * counts and (through the seam) flags a reschedule. That keeps the shared
 * 4 KiB IRQ stack (arch/x86_64/gdt_idt.c TSS.rsp0) safe.
 */
#ifndef SUTUREOS_SCHED_STATS_H
#define SUTUREOS_SCHED_STATS_H

#include <stitch/types.h>

typedef struct sched_stats {
    uint64_t ticks;             /* timer ticks seen by the hook */
    uint64_t idle_ticks;        /* ticks that arrived while the CPU was halted */
    uint64_t context_switches;   /* task/process switches (seam-reported) */
    uint64_t preempt_hits;       /* ticks that preempted a ring-3 process */
    uint64_t wakeups;            /* wait queue broadcasts */
    uint64_t blocks;             /* slept calls */
    uint64_t blocks_timeout;     /* ... of which timed out */
    uint64_t block_ms_sum;       /* total time spent blocked */
    uint64_t block_ms_max;
    int      runnable;           /* runnable tasks at the last report */
    int      task_count;         /* live scheduler tasks at the last report */
} sched_stats_t;

/* Zero everything. Called from kernel_arch_init() (kernel/main/init.c). */
void sched_stats_init(void);

/* --- producers ---------------------------------------------------------- */
void sched_stats_on_tick(int was_halted);          /* from the timer ISR */
void sched_stats_on_suspend(void);                 /* about to `hlt` */
void sched_stats_on_switch(void);                  /* a context switch happened */
void sched_stats_on_wakeup(void);                  /* waitq_wake() */
void sched_stats_on_block(const char *reason, uint64_t timeout_ms, int in_proc);
void sched_stats_on_unblock(const char *reason, int rc, uint64_t elapsed_ms);

/* Called from kernel_timer_tick_c() on the BSP. */
void sched_tick_hook(void);

/* --- accessors ---------------------------------------------------------- */
sched_stats_t *sched_stats(void);
int      sched_stats_idle_ticks_u32(void);
uint64_t sched_stats_block_ms_total(void);

/* Fill runnable/task_count from the scheduler table and print one line:
 *   [sched] stats ticks=.. idle_ticks=.. context_switches=.. runnable=..
 *           task_count=.. wakeups=.. blocks=.. blocks_timeout=.. preempt=..
 *           block_ms=.. block_ms_max=..
 * Safe to call from any kernel context (no allocation, no locks). */
void sched_stats_report(void);

/* Proactively count how many scheduler tasks are RUNNABLE/RUNNING and how many
 * slots are live (used by the report and by the 40-task gate). */
void sched_stats_sample_tasks(void);

#endif /* SUTUREOS_SCHED_STATS_H */
