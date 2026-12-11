/* SutureOS module: task structure and scheduler (sched_ prefix)
 * Ported from: Cinux (C:\Users\fanqi\Desktop\自研操作系统\Cinux\kernel\include\sched.h)
 * Original license: GPL-3.0
 * Changes: cooperative round-robin scheduler; no priority; no SMP;
 *          task states: RUNNABLE, RUNNING, ZOMBIE; shutdown flag set
 *          when no runnable tasks found.
 *          Fixed: idle task handling, interrupt-safe tick, VMware compatibility
 *          Enhanced: full context initialization including segment bases and flags
 */
#include "task.h"
#include <stitch/string.h>
#include <stitch/console.h>
#include <stitch/selftest.h>
#include "sched_stats.h"
#include "waitq.h"

/* Physical pages for the per-task kernel stacks (W2). One page each, taken on
 * demand so the 64-slot table does not cost 256 KiB of .bss. */
extern uintptr_t moe_pmm_alloc(uint32_t n);
extern void      moe_pmm_free(uintptr_t base, uint32_t n);

sched_cpu_t sched_cpu;
volatile bool g_need_resched = false;

/* Idle task: check for reschedule flag and yield when needed.
 * W2: before halting, tell the statistics layer that the CPU is going to sleep,
 * so the next timer tick can be counted as an idle tick. */
static void idle_task(void *arg) {
    (void)arg;
    for (;;) {
        if (g_need_resched) {
            g_need_resched = false;
            sched_yield();
        }
        sched_stats_on_suspend();
        __asm__ volatile("hlt");
    }
}

/* Trampoline: called as initial rip for new tasks.
 * Sets rdi = task->arg, calls task->func, then sched_shutdown if it returns.
 * Never returns itself: it is entered via `jmp` (no return address on the
 * stack), so a `ret` here would pop garbage and crash the CPU. */
static void sched_trampoline(void) {
    sched_task_t *t = &sched_cpu.tasks[sched_cpu.current];
    t->func(t->arg);
    sched_shutdown();
    for (;;) {
        __asm__ volatile("hlt");
    }
}

/* forward declaration: the table-stress gate reuses this throw-away body */
static void sched_test_task_a(void *arg);

void sched_init(void) {
    memset(&sched_cpu, 0, sizeof(sched_cpu));
    sched_cpu.current = -1;
    sched_cpu.shutdown = false;
    sched_cpu.idle_task_id = -1;
}

int sched_create(void (*func)(void *), void *arg) {
    for (int i = 0; i < SCHED_MAX_TASKS; i++) {
        if (sched_cpu.tasks[i].state == SCHED_TASK_UNUSED) {
            sched_task_t *t = &sched_cpu.tasks[i];
            uintptr_t stack = moe_pmm_alloc(1);       /* 4 KiB kernel stack */
            if (stack == 0) return -1;
            memset(t, 0, sizeof(*t));
            t->stack = (uint64_t *)stack;
            t->state = SCHED_TASK_RUNNABLE;
            t->func = func;
            t->arg = arg;
            /* Set up initial context: rip = trampoline, rsp = stack top */
            t->context.rip = (uint64_t)sched_trampoline;
            /* Keep the stack top exactly where the old inline array put it
             * (&stack[511]); the trampoline's call/ABI alignment depends on it. */
            t->context.rsp = (uint64_t)(stack + (SCHED_STACK_WORDS - 1) * 8u);
            t->context.rflags = 0x202;  /* IF=1, bit 1 reserved=1 */
            t->context.fs_base = 0;
            t->context.kgs_base = 0;
            t->context._pad = 0;
            return i;
        }
    }
    return -1;
}

/* Release a task slot and return its stack page. Never called for the currently
 * running task (there is no task-exit path yet: sched_shutdown() only marks a
 * zombie), which is why this is only used by the table gate. */
void sched_release(int tid) {
    if (tid < 0 || tid >= SCHED_MAX_TASKS) return;
    sched_task_t *t = &sched_cpu.tasks[tid];
    if (t->stack != NULL) {
        moe_pmm_free((uintptr_t)t->stack, 1);
        t->stack = NULL;
    }
    memset(t, 0, sizeof(*t));
    t->state = SCHED_TASK_UNUSED;
    if (sched_cpu.current == tid) sched_cpu.current = -1;
}

int sched_live_tasks(void) {
    int n = 0;
    for (int i = 0; i < SCHED_MAX_TASKS; i++)
        if (sched_cpu.tasks[i].state != SCHED_TASK_UNUSED) n++;
    return n;
}

int sched_stress_task_table(int want) {
    int ids[SCHED_MAX_TASKS];
    int made = 0;
    int ok = 1;

    if (want <= 0 || want > SCHED_MAX_TASKS) return -1;
    for (int i = 0; i < want; i++) {
        ids[i] = sched_create(sched_test_task_a, NULL);
        if (ids[i] < 0) { ok = 0; break; }
        made++;
        for (int j = 0; j < i; j++)
            if (ids[j] == ids[i]) ok = 0;         /* two tasks, one slot */
        if (ids[i] >= SCHED_MAX_TASKS) ok = 0;
    }
    for (int i = 0; i < made; i++) sched_release(ids[i]);
    console_printf("[sched] task table stress created=%d slots=%d ok=%d\n",
                   made, SCHED_MAX_TASKS, ok);
    return ok ? 0 : -1;
}

/* Create and start the idle task (must be called before enabling interrupts) */
int sched_create_idle(void) {
    int id = sched_create(idle_task, NULL);
    if (id >= 0) {
        sched_cpu.idle_task_id = id;
        sched_cpu.tasks[id].state = SCHED_TASK_RUNNING;
        sched_cpu.current = id;
        /* Initialize idle task context fully */
        sched_cpu.tasks[id].context.fs_base = 0;
        sched_cpu.tasks[id].context.kgs_base = 0;
        sched_cpu.tasks[id].context._pad = 0;
        sched_cpu.tasks[id].context.rflags = 0x202;
    }
    return id;
}

void sched_yield(void) {
    /* Save current context, pick next runnable task, switch to it. */
    if (sched_cpu.current >= 0) {
        sched_cpu.tasks[sched_cpu.current].state = SCHED_TASK_RUNNABLE;
    }
    int next = -1;
    for (int i = 1; i <= SCHED_MAX_TASKS; i++) {
        int idx = (sched_cpu.current + i) % SCHED_MAX_TASKS;
        if (sched_cpu.tasks[idx].state == SCHED_TASK_RUNNABLE) {
            next = idx;
            break;
        }
    }
    if (next < 0) {
        sched_cpu.shutdown = true;
        return;
    }
    int prev = sched_cpu.current;
    sched_cpu.current = next;
    sched_cpu.tasks[next].state = SCHED_TASK_RUNNING;
    sched_stats_on_switch();
    if (prev >= 0) {
        cinux_context_switch(&sched_cpu.tasks[prev].context, &sched_cpu.tasks[next].context);
    } else {
        /* First switch: just load the new context. */
        cinux_context_switch(NULL, &sched_cpu.tasks[next].context);
    }
}

/* Called from timer ISR (vector 0x20) to trigger a scheduler tick.
 * Must be safe to call from interrupt context. */
void sched_tick(void)
{
    /* Just set the reschedule flag, don't do context switch in interrupt context */
    g_need_resched = true;
}

void sched_shutdown(void) {
    if (sched_cpu.current >= 0) {
        sched_cpu.tasks[sched_cpu.current].state = SCHED_TASK_ZOMBIE;
    }
    sched_cpu.shutdown = true;
}

void sched_start(void) {
    /* Poll until shutdown flag is set. */
    while (!sched_cpu.shutdown) {
        if (g_need_resched) {
            g_need_resched = false;
            sched_yield();
        }
        __asm__ volatile("hlt");
    }
}

/* ---- self test ---- */
static void sched_test_task_a(void *arg) {
    (void)arg;
    for (int i = 0; i < 3; i++) sched_yield();
}

static void sched_test_task_b(void *arg) {
    (void)arg;
    for (int i = 0; i < 3; i++) sched_yield();
}

void st_sched_test(void) {
    sched_init();
    bool pass = true;

    int tid_a = sched_create(sched_test_task_a, NULL);
    int tid_b = sched_create(sched_test_task_b, NULL);
    if (tid_a < 0 || tid_b < 0) pass = false;

    /* Note: we can't actually run the scheduler in a self-test without
     * disrupting the kernel. Just verify task creation. */
    if (sched_cpu.tasks[tid_a].state != SCHED_TASK_RUNNABLE) pass = false;
    if (sched_cpu.tasks[tid_b].state != SCHED_TASK_RUNNABLE) pass = false;

    /* Clean up. */
    sched_cpu.tasks[tid_a].state = SCHED_TASK_UNUSED;
    sched_cpu.tasks[tid_b].state = SCHED_TASK_UNUSED;
    sched_cpu.current = -1;
    sched_cpu.shutdown = false;
    sched_cpu.idle_task_id = -1;

    st_run("sched", pass);
}

/* 为用户任务初始化 user_context_t：入口、栈、参数 */
void user_context_init(user_context_t *ctx,
                       uint64_t entry, uint64_t stack_top,
                       uint64_t arg)
{
    memset(ctx, 0, sizeof(*ctx));
    ctx->rip   = entry;
    ctx->rsp   = stack_top;
    ctx->rflags = 0x202;            /* IF=1, reserved bit */
    ctx->cs    = 0x23;              /* 用户代码段 | DPL=3 */
    ctx->ss    = 0x2B;              /* 用户数据段 | DPL=3 */
    ctx->rdi   = arg;               /* 第一个参数 */
    ctx->fs_base = 0;
    ctx->gs_base = 0;
}

/* 保存用户 PML4 到 task 结构（用于 EL0 切换） */
void task_set_user_pml4(int tid, uint64_t pml4)
{
    if (tid >= 0 && tid < SCHED_MAX_TASKS) {
        extern sched_cpu_t sched_cpu;
        /* 复用 kgs_base 字段存用户 PML4 */
        sched_cpu.tasks[tid].context.kgs_base = pml4;
    }
}