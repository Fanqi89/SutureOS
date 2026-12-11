/* SutureOS: weak fallbacks for the device front doors (W3).
 *
 * Every function answers "not handled" (0) so that the generic syscall paths
 * keep their v0.72 behaviour until W3 lands. A strong definition in
 * fbdev.c / evdev.c / dev_io.c silently overrides each one - no build script
 * edit, no call-site change.
 *
 * Keep in sync with dev_io.h. These stubs are ~free: each is a single return.
 */
#include "dev_io.h"

__attribute__((weak)) int dev_io_path_is_device(const char *path)
{
    (void)path;
    return 0;
}

__attribute__((weak)) int dev_io_is_fd(int fd)
{
    (void)fd;
    return 0;
}

__attribute__((weak)) int dev_io_open(const char *path, uint64_t flags)
{
    (void)path; (void)flags;
    return -2;                                  /* -ENOENT */
}

__attribute__((weak)) int dev_io_read(int fd, void *buf, uint64_t len)
{
    (void)fd; (void)buf; (void)len;
    return -6;                                  /* -ENXIO */
}

__attribute__((weak)) int dev_io_write(int fd, const void *buf, uint64_t len)
{
    (void)fd; (void)buf; (void)len;
    return -6;                                  /* -ENXIO */
}

__attribute__((weak)) int dev_io_close(int fd)
{
    (void)fd;
    return 0;
}

__attribute__((weak)) int dev_io_ioctl(int fd, uint64_t request, uint64_t arg)
{
    (void)fd; (void)request; (void)arg;
    return 0;                                   /* not handled -> tty path */
}

__attribute__((weak)) int dev_io_poll(int fd, uint16_t events)
{
    (void)fd; (void)events;
    return 0;
}

__attribute__((weak)) int64_t dev_io_mmap(int fd, uint64_t addr, uint64_t len,
                                          uint64_t prot, uint64_t flags,
                                          uint64_t offset)
{
    (void)fd; (void)addr; (void)len; (void)prot; (void)flags; (void)offset;
    return 0;                                   /* not handled -> memfd path */
}

__attribute__((weak)) void dev_io_init(void)
{
}

__attribute__((weak)) void dev_io_set_sleep_fn(dev_io_sleep_fn fn)
{
    (void)fn;
}
