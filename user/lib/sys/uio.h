/* sys/uio.h - vectored I/O (W4, docs/kernel-userland-split.md section 4.1).
 *
 * `struct iovec` is the Linux x86_64 layout (16 bytes: pointer + length), which
 * is what kernel/syscall/syscall_ext.c walks for readv(19)/writev(20). musl's
 * stdio flushes through writev(), so this is on printf()'s path.
 */
#ifndef VIMTU64_SYS_UIO_H
#define VIMTU64_SYS_UIO_H

#include <stddef.h>
#include <sys/types.h>

struct iovec {
    void*  iov_base;
    size_t iov_len;
};

#define IOV_MAX 1024

ssize_t readv(int fd, const struct iovec* iov, int iovcnt);
ssize_t writev(int fd, const struct iovec* iov, int iovcnt);

#endif /* VIMTU64_SYS_UIO_H */
