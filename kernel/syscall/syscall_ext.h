/* SutureOS: Linux syscall surface, part 2 (work package W4).
 *
 * Contract: docs/kernel-userland-split.md §4.1. `kernel/syscall/syscall.c` (the
 * dispatcher + first 18 registrations) and `syscalls2.c` (the stat/process/pipe/
 * socket batch) already cover most of that list, so this file only adds the
 * numbers that were genuinely missing - the ones `linux_compat.c` maps but nothing
 * registered, which made a libc see a silent -ENOSYS:
 *
 *   17 pread64          18 pwrite64
 *   19 readv            20 writev
 *  232 epoll_wait      233 epoll_ctl      291 epoll_create1
 *  229 clock_getres    230 clock_nanosleep
 *  273 set_robust_list 302 prlimit64      334 rseq
 *
 * Linux x86_64 numbers are used verbatim. NOTE for whoever touches syscall.h
 * next: its SYS_EPOLL_* defines are the *i386* numbers (epoll_wait 215,
 * epoll_ctl 214, epoll_create1 233...), not x86_64's, so the entries below are
 * registered by literal so a reader cannot trust that header for epoll.
 *
 * Every handler follows the kernel ABI rule: failure is a negative Linux errno in
 * RAX, and a capability this kernel does not have answers -ENOSYS instead of a
 * fake success (contract §7.2).
 *
 * Registration: `syscall_ext_register()` is exported for kmain (the Lead wires it
 * there) and is also called at the end of `syscalls2_register()`, so the batch is
 * live on the current boot path without a kmain change. Calling it twice is
 * harmless - it writes the same table entries again.
 */
#ifndef SUTUREOS_SYSCALL_EXT_H
#define SUTUREOS_SYSCALL_EXT_H

#include <stitch/types.h>

/* Linux x86_64 numbers. SYS_PREAD64/PWRITE64/WRITEV/CLOCK_NANOSLEEP exist in
 * syscall.h already; the epoll numbers there are wrong (i386 values), see above. */
#define SYSEXT_PREAD64          17
#define SYSEXT_PWRITE64         18
#define SYSEXT_READV            19
#define SYSEXT_WRITEV           20
#define SYSEXT_EPOLL_WAIT       232
#define SYSEXT_EPOLL_CTL        233
#define SYSEXT_EPOLL_CREATE1    291
#define SYSEXT_CLOCK_GETRES     229
#define SYSEXT_CLOCK_NANOSLEEP  230
#define SYSEXT_SET_ROBUST_LIST  273
#define SYSEXT_PRLIMIT64        302
#define SYSEXT_RSEQ             334

/* Register the twelve entries above. Idempotent; returns the number registered. */
int syscall_ext_register(void);

/* How many numbers this file registered on the last call (0 before init). */
int syscall_ext_registered(void);

#endif /* SUTUREOS_SYSCALL_EXT_H */
