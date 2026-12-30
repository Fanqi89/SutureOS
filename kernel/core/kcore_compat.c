/* SutureKernel core-profile compatibility shims.
 *
 * These are the only symbols the shared kernel sources expect from the
 * excluded in-kernel application layer.  A distribution image supplies its own
 * init task (suturekernel_main) and may replace this file if it wants a real
 * shell or command dispatcher.
 */
#include <stdint.h>

#ifdef SUTUREOS_CORE_PROFILE

int shell_process_line(const char *line)
{
    (void)line;
    return -1;  /* no in-kernel shell in the core image */
}

/* tty.c is core VFS code and asks the terminal renderer for its geometry.
 * The core profile has no flanterm/renderer, only fbcon + serial output. */
int term_available(void) { return 0; }
unsigned int term_cols(void) { return 0; }
unsigned int term_rows(void) { return 0; }

/* Serial console callbacks normally provided by term/log_ring.  The core
 * profile only emits through fbcon/serial; no renderer and no log ring. */
void log_ring_putc(char c) { (void)c; }
void term_putc(char c) { (void)c; }
void term_refresh(void) {}

/* No interactive kernel input in the core image. */
int console_getc(void) { return -1; }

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
