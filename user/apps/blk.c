/* SutureOS W2 fixture: a read() that must *really* block, plus the regression
 * that both socketpair ends come back as distinct descriptors.
 *
 * Why the `syscall` instruction and not int 0x80: the int 0x80 gate runs on the
 * single static IRQ stack (kernel/syscall/process.c explains why it cannot
 * block), while the `syscall` gate loads a per-process kernel stack, so a
 * blocked frame is safe there. Both gates land on the same syscall table.
 *
 * Evidence is the *kernel* log, not a user-space clock (clock_gettime is still a
 * fixed-time stub):
 *   [sched] block reason=read timeout_ms=1000 in_proc=1
 *   [sched] wake reason=read status=timeout after_ms=1001 idle_ticks=97
 * so "blocked for ~1 s with >50 idle ticks" is measured by the scheduler itself.
 */
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

/* self-contained ABI stubs (this fixture must not depend on code W4 may change) */
static long sc2(long nr, long a, long b)
{
    long r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(nr), "D"(a), "S"(b) : "rcx", "r11",
                     "memory");
    return r;
}
static long sc3(long nr, long a, long b, long c)
{
    long r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(nr), "D"(a), "S"(b), "d"(c)
                     : "rcx", "r11", "memory");
    return r;
}
static long int80_2(long nr, long a, long b)
{
    long r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(nr), "D"(a), "S"(b) : "memory");
    return r;
}

#define LX_READ    0
#define LX_WRITE   1
#define LX_POLL    7
#define V64_SOCKETPAIR 10

/* kernel/ipc/unix_socket.h UNIX_POLLIN / POLLOUT (stable ABI values) */
#define POLLIN  0x0001
#define POLLOUT 0x0004

struct pollfd_abi {
    int32_t  fd;
    uint16_t events;
    uint16_t revents;
};

int main(void)
{
    int32_t fds[2] = { -1, -1 };
    char c = 0;
    long r;
    int ok = 1;
    struct pollfd_abi pfd;

    /* ---- 1. socketpair: the two ends must be different descriptors -------- */
    r = int80_2(V64_SOCKETPAIR, (long)fds, 0);
    if (r != 0 || fds[0] < 0 || fds[1] < 0) {
        printf("[blk] socketpair FAILED r=%ld\n", r);
        printf("[blk] RESULT FAIL\n");
        return 1;
    }
    printf("[blk] socketpair fds=%d,%d distinct=%d\n", (int)fds[0], (int)fds[1],
           (int)(fds[0] != fds[1]));
    if (fds[0] == fds[1]) {
        /* This is the exact v0.72 regression: both ends were fd 3, which makes
         * the pair useless for poll/epoll readiness. */
        printf("[blk] RESULT FAIL\n");
        return 1;
    }

    /* ---- 2. blocking read on an empty pair: ~1 s, then -EAGAIN ------------ */
    r = sc3(LX_READ, (long)fds[0], (long)&c, 1);
    printf("[blk] blocking read r=%ld (expect -11)\n", r);
    if (r != -11) ok = 0;

    /* ---- 3. data written afterwards must be readable at once ------------- */
    r = sc3(LX_WRITE, (long)fds[1], (long)"x", 1);
    if (r != 1) ok = 0;
    c = 0;
    r = sc3(LX_READ, (long)fds[0], (long)&c, 1);
    printf("[blk] after-write read r=%ld byte=%d (expect 1, 120)\n", r, (int)c);
    if (r != 1 || c != 'x') ok = 0;

    /* ---- 4. poll with a timeout must block, then report readiness -------- */
    pfd.fd = fds[0];
    pfd.events = POLLIN;
    pfd.revents = 0;
    r = sc3(LX_POLL, (long)&pfd, 1, 300);
    printf("[blk] poll(empty, 300ms) ready=%ld (expect 0)\n", r);
    if (r != 0) ok = 0;

    (void)sc3(LX_WRITE, (long)fds[1], (long)"y", 1);
    pfd.revents = 0;
    r = sc3(LX_POLL, (long)&pfd, 1, 300);
    printf("[blk] poll(data, 300ms) ready=%ld revents=0x%x (expect 1, 0x1)\n", r,
           (unsigned)pfd.revents);
    if (r != 1 || (pfd.revents & POLLIN) == 0) ok = 0;

    printf("[blk] RESULT %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
