/* unistd.h - POSIX 基础调用（Vimtu64 用户态 C 运行时）
 *
 * 实现分工（每条都写清了走哪条路径，因为两条路径的错误码口径不同）：
 *   write/read/open/close/exit/_exit/getpid/dup?  -> 自有 ABI（int 0x80）
 *   lseek/stat/getcwd/unlink                      -> Linux 兼容路径（syscall 指令）：
 *                                                    自有 ABI **没有**这些号，内核只在
 *                                                    Linux 号段实现了它们（返回 -errno）
 *   chdir                                         -> 内核两条路径都没有 -> -1 + errno=ENOSYS
 *   做不到的一律返回 -1 并置 errno（不假装成功，见 errno.h 的说明）。 */
#ifndef VIMTU64_UNISTD_H
#define VIMTU64_UNISTD_H

#include <stddef.h>
#include <sys/types.h>

#define STDIN_FILENO  0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2

#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

ssize_t read(int fd, void* buf, size_t len);
ssize_t write(int fd, const void* buf, size_t len);
int     close(int fd);
int     unlink(const char* path);
int     chdir(const char* path);
char*   getcwd(char* buf, size_t size);
off_t   lseek(int fd, off_t off, int whence);

int     getpid(void);
unsigned sleep(unsigned seconds);          /* 秒 -> 内核 ms 睡眠（向上取整到 ms） */
int     usleep(unsigned long usec);        /* 微秒 -> 内核 ms 睡眠（向上取整到 ms） */
void    _exit(int code) __attribute__((noreturn));

/* 内核时钟（自有 ABI 4）：PIT tick 数，250Hz —— 供 time.h 用 */
unsigned long vimtu64_ticks(void);
int           vimtu64_sleep_ms(unsigned ms);   /* 自有 ABI 5 */

/* ---- ★ A4-5：fork/wait4（信号演示与 ring3 shell 的 run 用；Linux 号段 57/61，返回 -errno）---- */
int     fork(void);
/* wait4 的 status 由内核按 **sig<<8 | code** 填写（见 kernel/syscall/process.c 的
 * proc_wait4）：正常退出时 sig=0，退出码就在低字节 —— `status & 0xFF`。
 * 被信号打死时高字节是信号号、低字节是内核记录的 128+sig（见 signal.c 的 SIG_DFL 路径）。
 * 这里**不是** Linux 的 (code&0xff)<<8 编码，所以不能用 WEXITSTATUS 宏去取。 */
int     wait4(int pid, int* status, int options, void* rusage);
/* getppid（Linux 号段 110）：fork 记录的真实父进程 pid，0 表示由内核启动。 */
int     getppid(void);
/* ---- 内存映射（Linux 号段 9）：编辑器用它拿大块文本缓冲（user/lib 的堆只有 4 KiB）。
 *      prot: 1=READ 2=WRITE；flags: 0x22 = MAP_PRIVATE|MAP_ANONYMOUS（本内核只认 len/prot/flags）---- */
void*   mmap(void* addr, size_t len, int prot, int flags, int fd, long off);
/* ---- 终端 ioctl（Linux 号段 16）：TCGETS/TCSETS（raw 模式）、TIOCGWINSZ ---- */
int     ioctl(int fd, unsigned long req, void* arg);
/* ---- W4: the rest of the Linux surface this libc gained ----
 * dup(32)/dup2(33)/pipe(22) are real (kernel/syscall/syscalls2.c);
 * pread64(17)/pwrite64(18) are real positioned I/O built on lseek+read/write,
 * so their offset is limited to the kernel's 32-bit VFS seek. readv/writev live
 * in <sys/uio.h> (POSIX), included here for convenience. */
#include <sys/uio.h>

int     dup(int fd);
int     dup2(int oldfd, int newfd);
int     pipe(int fds[2]);
ssize_t pread(int fd, void* buf, size_t count, off_t offset);
ssize_t pwrite(int fd, const void* buf, size_t count, off_t offset);

#endif /* VIMTU64_UNISTD_H */
