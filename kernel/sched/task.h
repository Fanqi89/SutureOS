/* SutureOS module: task structure and scheduler (sched_ prefix)
 * Ported from: Cinux (C:\Users\fanqi\Desktop\自研操作系统\Cinux\kernel\include\sched.h)
 * Original license: GPL-3.0
 * Changes: cooperative round-robin scheduler; no priority; no SMP;
 *          task states: RUNNABLE, RUNNING, ZOMBIE; shutdown flag set
 *          when no runnable tasks found.
 */
#ifndef STITCH_SCHED_H
#define STITCH_SCHED_H

#include <stitch/types.h>
#include <stitch/cpu_context.h>
#include <stitch/user_context.h>

/* W2 (docs/kernel-userland-split.md §6): the task table grew from 16 to 64
 * slots. The per-task 4 KiB kernel stack is no longer inlined in the struct
 * (64 x 4 KiB = 256 KiB of .bss plus a 256 KiB memset inside sched_init):
 * sched_create() takes one page from the PMM on demand and sched_release()
 * gives it back, so the table itself stays small and the boot log can state
 * `max_tasks=64 stack=heap`. */
#define SCHED_MAX_TASKS 64
#define SCHED_STACK_WORDS 512        /* 4 KiB kernel stack per task */

typedef enum sched_task_state {
    SCHED_TASK_UNUSED = 0,
    SCHED_TASK_RUNNABLE,
    SCHED_TASK_RUNNING,
    SCHED_TASK_ZOMBIE,
} sched_task_state_t;

typedef struct sched_task {
    cinux_cpu_context_t context;
    sched_task_state_t  state;
    void              (*func)(void *);
    void               *arg;
    uint64_t           *stack;       /* 4 KiB kernel stack, PMM-allocated */
} sched_task_t;

typedef struct sched_cpu {
    sched_task_t tasks[SCHED_MAX_TASKS];
    int current;
    bool shutdown;
    int idle_task_id;
} sched_cpu_t;

extern volatile bool g_need_resched;
extern sched_cpu_t sched_cpu;

void sched_init(void);
int  sched_create(void (*func)(void *), void *arg);
int  sched_create_idle(void);
/* Release a task slot created by sched_create()/sched_create_idle() and give its
 * kernel stack page back to the PMM. The idle task and the shell never call
 * this; it exists for the 40-task table gate and for a future task exit path. */
void sched_release(int tid);
/* Live (non-UNUSED) task slots, diagnostics for `[sched] stats`. */
int  sched_live_tasks(void);
/* Create `want` throw-away tasks, verify the ids are distinct and inside the
 * table, then release them. Prints one line:
 *   [sched] task table stress created=N slots=64 ok=1
 * Returns 0 on success, -1 when the table could not hold them. */
int  sched_stress_task_table(int want);
void sched_yield(void);
void sched_shutdown(void);
void sched_start(void);
void sched_tick(void);

void st_sched_test(void);
void st_eevdf_test(void);

/* EEVDF 调度器接口 */
void sched_eevdf_init(void);
int sched_eevdf_create(void (*func)(void *), void *arg, int nice);
void sched_eevdf_yield(void);
void sched_eevdf_tick(void);
void sched_eevdf_start(void);
void eevdf_init_cpu_idle(struct sched_task *idle_task);

/* 用户任务上下文初始化 */
void user_context_init(user_context_t *ctx,
                       uint64_t entry, uint64_t stack_top,
                       uint64_t arg);

#endif /* STITCH_SCHED_H */
