/* SutureOS: scheduler statistics + the 100 Hz tick hook (W2) - see sched_stats.h. */
#include "sched_stats.h"

#include <stitch/console.h>
#include "task.h"

static sched_stats_t g_stats;

/* Set by sched_stats_on_suspend() (the sleeper is about to `hlt`), consumed by
 * the next tick: that tick arrived while the CPU was halted, i.e. it is an idle
 * tick. Volatile because the ISR reads/writes it. */
static volatile int g_halted;

void sched_stats_init(void)
{
    sched_stats_t *s = &g_stats;
    s->ticks = 0;
    s->idle_ticks = 0;
    s->context_switches = 0;
    s->preempt_hits = 0;
    s->wakeups = 0;
    s->blocks = 0;
    s->blocks_timeout = 0;
    s->block_ms_sum = 0;
    s->block_ms_max = 0;
    s->runnable = 0;
    s->task_count = 0;
    g_halted = 0;
    /* W3's /dev/input/event0 read() blocks through this sleeper (waitq.c). */
    {
        extern void sched_install_dev_io_sleeper(void);
        sched_install_dev_io_sleeper();
    }
    console_printf("[sched] stats ready (tick=%d Hz)\n", 100);
}

sched_stats_t *sched_stats(void) { return &g_stats; }

int sched_stats_idle_ticks_u32(void) { return (int)g_stats.idle_ticks; }
uint64_t sched_stats_block_ms_total(void) { return g_stats.block_ms_sum; }

void sched_stats_on_suspend(void)
{
    g_halted = 1;
}

void sched_stats_on_tick(int was_halted)
{
    g_stats.ticks++;
    if (was_halted) g_stats.idle_ticks++;
}

void sched_stats_on_switch(void)
{
    g_stats.context_switches++;
}

void sched_stats_on_wakeup(void)
{
    g_stats.wakeups++;
}

void sched_stats_on_block(const char *reason, uint64_t timeout_ms, int in_proc)
{
    g_stats.blocks++;
    /* Hot path: a 20 ms poll sleep would print 50 lines/s and turn the serial
     * log into megabytes (it did: 235 KB in one desktop session). Only every
     * 256th block is narrated; the counters below stay exact. */
    if ((g_stats.blocks & 0xFFu) == 1u)
        console_printf("[sched] block reason=%s timeout_ms=%llu in_proc=%d\n",
                       reason ? reason : "?", timeout_ms, in_proc);
}

void sched_stats_on_unblock(const char *reason, int rc, uint64_t elapsed_ms)
{
    if (rc != 0) g_stats.blocks_timeout++;
    g_stats.block_ms_sum += elapsed_ms;
    if (elapsed_ms > g_stats.block_ms_max) g_stats.block_ms_max = elapsed_ms;
    if ((g_stats.blocks & 0xFFu) == 1u)
        console_printf("[sched] wake reason=%s status=%s after_ms=%llu idle_ticks=%llu\n",
                       reason ? reason : "?", rc == 0 ? "ok" : "timeout", elapsed_ms,
                   g_stats.idle_ticks);
    /* A completed sleep is the one moment where the counters are guaranteed to
     * have moved, so this is where the acceptance gets its readable dump (it is
     * called from a syscall context, never from the ISR). */
    /* Same hot-path rule as above: a wake happens every poll timeout (20 ms),
     * so dumping the whole block here produced ~50 multi-line dumps per second
     * (184 KB of serial log in one desktop session). Narrate every 256th wake;
     * `schedstat` still prints everything on demand. */
    if ((g_stats.blocks & 0xFFu) == 1u) {
        sched_stats_report();
        {
            extern void proc_stats_report(void) __attribute__((weak));
            if (proc_stats_report != (void (*)(void))0) proc_stats_report();
        }
    }
}

void sched_stats_sample_tasks(void)
{
    int live = 0;
    int runnable = 0;
    for (int i = 0; i < SCHED_MAX_TASKS; i++) {
        const int st = sched_cpu.tasks[i].state;
        if (st == SCHED_TASK_UNUSED) continue;
        live++;
        if (st == SCHED_TASK_RUNNABLE || st == SCHED_TASK_RUNNING) runnable++;
    }
    g_stats.task_count = live;
    g_stats.runnable = runnable;
}

void sched_stats_report(void)
{
    uint32_t pc = 0, pnp = 0, pnp2 = 0, pbs = 0;
    extern void proc_preempt_stats(uint32_t *, uint32_t *, uint32_t *, uint32_t *)
        __attribute__((weak));

    sched_stats_sample_tasks();
    if (proc_preempt_stats != (void (*)(uint32_t *, uint32_t *, uint32_t *,
                                        uint32_t *))0)
        proc_preempt_stats(&pc, &pnp, &pnp2, &pbs);
    console_printf("[sched] preempt-path calls=%u no_proc=%u no_peer=%u "
                   "bad_state=%u\n", pc, pnp, pnp2, pbs);
    /* Two lines, not one: console_printf truncates around 110 characters, which
     * silently cut the tail of the single long line and made every gate that
     * parses it fail. Keep each line under that limit. */
    console_printf("[sched] stats ticks=%llu idle_ticks=%llu context_switches=%llu "
                   "runnable=%d task_count=%d\n",
                   g_stats.ticks, g_stats.idle_ticks, g_stats.context_switches,
                   g_stats.runnable, g_stats.task_count);
    console_printf("[sched] work wakeups=%llu blocks=%llu timeouts=%llu "
                   "preempt=%llu block_ms=%llu max=%llu\n",
                   g_stats.wakeups, g_stats.blocks, g_stats.blocks_timeout,
                   g_stats.preempt_hits, g_stats.block_ms_sum, g_stats.block_ms_max);
}

/* ------ the tick hook (kernel_timer_tick_c -> here, BSP, before the EOI) ----- */

/* Ring-3 preemption seam. kernel/syscall/process.c defines it; while it is
 * absent (weak, NULL) the kernel keeps the old cooperative behaviour instead of
 * pretending to preempt. */
extern void proc_tick_preempt(void) __attribute__((weak));
extern int  proc_runnable_count(void) __attribute__((weak));

void sched_tick_hook(void)
{
    const int halted = g_halted;
    g_halted = 0;
    sched_stats_on_tick(halted);

    /* Offer the tick to the process scheduler. That function must only *flag*
     * or perform a switch from a safe place - it runs with the shared 4 KiB IRQ
     * stack underneath (arch/x86_64/gdt_idt.c TSS.rsp0), so it is the seam's
     * job to know whether switching here is legal. */
    if (proc_tick_preempt != (void (*)(void))0) {
        const uint64_t before = g_stats.context_switches;
        proc_tick_preempt();
        if (g_stats.context_switches != before) g_stats.preempt_hits++;
    }
}

/* Fill `runnable` from the process scheduler when it can answer (diagnostics
 * used by the acceptance; the kernel-task count comes from the table above). */
int sched_runnable_probe(void)
{
    int n = 0;
    if (proc_runnable_count != (int (*)(void))0) n += proc_runnable_count();
    return n;
}
