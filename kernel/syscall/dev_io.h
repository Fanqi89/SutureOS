/* SutureOS: device front doors for user space (/dev/fb0, /dev/input/event0).
 *
 * W3 (docs/kernel-userland-split.md §4.2/§4.3) lives behind this header. The
 * kernel's generic syscall paths call these hooks unconditionally; the weak
 * stubs in dev_io_stub.c answer "not handled" (0) so the kernel keeps working
 * exactly as before until W3 replaces them with strong definitions.
 *
 * Return convention (every hook):
 *   > 0     handled, the value is the result (fd, byte count, mapped VA, ...)
 *   == 0    not handled - the caller falls through to its normal path
 *   < 0     handled, the request failed with -errno
 *
 * Descriptor space: kind 200.. unix sockets, 300.. memfds, 400.. devices.
 */
#ifndef SUTUREOS_DEV_IO_H
#define SUTUREOS_DEV_IO_H

#include <stitch/types.h>

#define DEV_FD_BASE 400
#define DEV_FD_MAX  500

/* True when `path` is a device this module owns ("/dev/fb0",
 * "/dev/input/event0"). Used by open(2) before it touches the VFS. */
int dev_io_path_is_device(const char *path);

/* 1 when `fd` was handed out by dev_io_open(). */
int dev_io_is_fd(int fd);

/* open(2) front door. Returns a device fd (>= DEV_FD_BASE) or -errno. */
int dev_io_open(const char *path, uint64_t flags);

/* read(2)/write(2) on a device fd: >=0 bytes, or -errno (-EAGAIN when
 * O_NONBLOCK is set and no event is pending). */
int dev_io_read(int fd, void *buf, uint64_t len);
int dev_io_write(int fd, const void *buf, uint64_t len);

/* close(2): 0 or -errno. */
int dev_io_close(int fd);

/* ioctl(2): 0 = success, -errno on failure, -ENOTTY = this device does not
 * implement the request. (Unlike the other hooks, ioctl has no "not handled"
 * value: the generic path only calls it for a device fd it already owns, and
 * the caller maps a negative return straight to the user.) */
int dev_io_ioctl(int fd, uint64_t request, uint64_t arg);

/* poll(2): a UNIX_POLL* bit mask (see kernel/ipc/unix_socket.h). */
int dev_io_poll(int fd, uint16_t events);

/* mmap(2) of a device fd: the user VA on success, or a negative errno. */
int64_t dev_io_mmap(int fd, uint64_t addr, uint64_t len, uint64_t prot,
                    uint64_t flags, uint64_t offset);

/* Called once from kmain (Lead wires it). */
void dev_io_init(void);

/* Blocking: the scheduler (W2) installs a sleeper here. dev_io_read() calls it
 * when a read would block and O_NONBLOCK is clear. fn returns 0 once the fd is
 * readable (or the timeout expired) and -EINTR when the task was interrupted.
 * A NULL fn means "no scheduler support yet": dev_io_read() then degrades to
 * -EAGAIN and says so in the log instead of pretending it blocked. */
typedef int (*dev_io_sleep_fn)(int fd, int timeout_ms);
void dev_io_set_sleep_fn(dev_io_sleep_fn fn);

#endif
