/* sys/resource.h - resource limits (W4).
 *
 * `struct rlimit` is two u64 (Linux x86_64). The kernel reports RLIM_INFINITY for
 * every resource it answers (getrlimit 97 / prlimit64 302) and only honours a
 * change for root (setrlimit 160) - that is the truth on this kernel, see
 * kernel/syscall/syscall_ext.c.
 */
#ifndef VIMTU64_SYS_RESOURCE_H
#define VIMTU64_SYS_RESOURCE_H

#include <sys/types.h>

typedef unsigned long rlim_t;

struct rlimit {
    rlim_t rlim_cur;
    rlim_t rlim_max;
};

#define RLIM_INFINITY (~(rlim_t)0)

#define RLIMIT_CPU     0
#define RLIMIT_FSIZE   1
#define RLIMIT_DATA    2
#define RLIMIT_STACK   3
#define RLIMIT_CORE    4
#define RLIMIT_RSS     5
#define RLIMIT_NPROC   6
#define RLIMIT_NOFILE  7
#define RLIMIT_MEMLOCK 8
#define RLIMIT_AS      9

int getrlimit(int resource, struct rlimit* rlim);
int setrlimit(int resource, const struct rlimit* rlim);
int prlimit(int pid, int resource, const struct rlimit* newlim,
            struct rlimit* oldlim);

#endif /* VIMTU64_SYS_RESOURCE_H */
