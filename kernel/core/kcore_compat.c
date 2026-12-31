/* SutureKernel core-profile compatibility shims.
 *
 * Only the *application-layer* seams live here.  The core keeps its own
 * terminal (kernel/term: flanterm + CJK + log ring) and its own kernel console
 * (kernel/core/kconsole.c), so terminal symbols are real and NOT stubbed.
 *
 * shell_process_line() is the single seam shared kernel code expects from the
 * SutureOS shell (sudo/login call it).  In the core there is no distribution
 * shell: the kernel console handles its own commands instead.
 */
#include <stdint.h>

#ifdef SUTUREOS_CORE_PROFILE

int shell_process_line(const char *line)
{
    (void)line;
    return -1;  /* no distribution shell linked in the core image */
}

/* Named Wayland endpoints are part of the optional GUI service layer.  The
 * core keeps the reserved probe ABI numbers but reports ENOSYS. */
int wl_named_bind(int fd, const char *name)
{
    (void)fd;
    (void)name;
    return -38;
}

int wl_named_connect(const char *name)
{
    (void)name;
    return -38;
}

#endif /* SUTUREOS_CORE_PROFILE */
