/* SutureOS W2 fixture: two ring-3 children that spin on the CPU and emit one
 * heartbeat letter each, so the only thing that can make them alternate is the
 * *timer* preempting a running ring-3 process.
 *
 * A cooperative scheduler (what v0.72 had) runs child A to completion first:
 * the log between the markers is "A" x40 followed by "B" x40, exactly one
 * A->B transition. With W2 preemption the letters interleave (ABAB...), which
 * the acceptance measures together with the kernel's
 *   [sched] preempt from=<pid> to=<pid>
 * lines (the 100 Hz tick taking the CPU away from a running ring-3 process).
 *
 * The spin between heartbeats is pure user-mode work: no syscall, no yield.
 */
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

#define HEARTBEATS 40
#define SPIN_ITERS 400000u

static void heartbeat(char who)
{
    for (uint32_t i = 0; i < HEARTBEATS; i++) {
        volatile uint32_t x = 0;
        for (uint32_t k = 0; k < SPIN_ITERS; k++) x += k;     /* burn CPU */
        if (x == 0xFFFFFFFFu) printf("?");
        (void)write(1, &who, 1);                              /* one letter */
    }
}

int main(void)
{
    int a = 0, b = 0;
    int st = 0;

    printf("[preempt] begin\n");
    a = fork();
    if (a == 0) {
        heartbeat('A');
        _exit(0);
    }
    b = fork();
    if (b == 0) {
        heartbeat('B');
        _exit(0);
    }
    if (a <= 0 || b <= 0) {
        printf("[preempt] fork failed a=%d b=%d\n", a, b);
        printf("[preempt] RESULT FAIL\n");
        return 1;
    }
    (void)wait4(a, &st, 0, 0);
    (void)wait4(b, &st, 0, 0);
    printf("\n[preempt] end pids=%d,%d\n", a, b);
    printf("[preempt] RESULT PASS\n");
    return 0;
}
