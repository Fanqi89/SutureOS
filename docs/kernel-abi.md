# SutureOS 内核 ABI（v1 草案，随 M1 冻结）

> 这一份是**给用户态程序看的**：进程启动契约、地址空间布局、系统调用面、
> 设备 ABI、IPC 与错误码。只写「现在真的能依赖」的东西，未实现的一律列在
> §8，不做暗示。契约的设计背景见 [kernel-userland-split.md](kernel-userland-split.md)。

## 1. 版本策略

- ABI 版本号与内核版本解耦：`SUTUREOS_ABI_VERSION`（当前 `1`，`uname().version` 尾部带）。
- **只增不改**：已发布的 syscall 编号、结构体字段偏移、ioctl 编号不重排、不改变语义。
  新增能力一律用新编号。破坏性改动必须 `SUTUREOS_ABI_VERSION + 1` 并在 release notes 明写。
- 内核可以回答 `-ENOSYS`/`-ENOTTY`，**不允许**「假装成功」：一个返回 0 的调用必须真的完成了它承诺的副作用。

## 2. 进程启动契约

`execve()` 成功后，用户态看到：

| 项 | 值 |
|---|---|
| 入口 | ELF `e_entry`（M1 起从盘上 `/system/bin/<name>` 加载静态 ELF；旧的内建 blob `run <name>` 仍走 `_start`） |
| 栈顶 | `USER_STACK_TOP` 向下，初始 64 KiB；`%rsp` 16 字节对齐 |
| 栈内容 | `[argc][argv[0..argc-1]][NULL][envp...][NULL]`（`crt0` 按 `[rsp] ∈ 1..16` 识别） |
| 初始寄存器 | 除 `%rsp`/`%rip`/`%rflags` 外全为 0；`RFLAGS.IF = 1`（用户态可收中断） |
| 权限 | CPL=3；无 `IOPL`；无 `syscall` 指令入口（用 `int 0x80` 或 `syscall` 门，见 §3.1） |
| 文件描述符 | 0/1/2 = 控制台；3 起为用户分配（ring3 进程从 3 开始） |
| TLS | `arch_prctl(ARCH_SET_FS)` 可用；`IA32_FS_BASE` 每进程独立 |

## 3. 系统调用

### 3.1 入口

- **`int 0x80`**（主入口，DPL=3）：`%rax` = Linux 编号，参数 `%rdi %rsi %rdx %r10 %r8 %r9`；
  **限制**：中断帧只保存 rdi/rsi/rdx（r10 不保存），所以**第 4 个及之后的参数不可靠**，
  需要 3 个以上参数的调用请用 `syscall` 入口或把参数打包进指针结构（v0.56 `wlprobe` 的
  `send_fd` 就是这么做的：`(len<<16)|fd`）。
- **`syscall` 指令**（若 IDT/MSR 已配置）：`%rax` 编号，返回 `%rax`；失败为 `-errno`。
- 返回值：`>=0` 成功（字节数/fd/地址），`<0` 为负 errno（例如 `-2` = ENOENT）。

### 3.2 已注册的编号（按能力分组；编号 = Linux x86_64 真值）

| 组 | 编号 |
|---|---|
| 基础 IO | 0 read, 1 write, 2 open, 3 close, 8 lseek, 16 ioctl, 20 writev, 74 fsync |
| 文件元数据 | 4 stat, 5 fstat, 6 lstat, 217 getdents64, 257 openat, 262 newfstatat, 82 rename, 83 mkdir, 84 rmdir, 87 unlink, 89 readlink, 137 statfs |
| 内存 | 9 mmap, 10 mprotect, 11 munmap, 12 brk, 28 madvise |
| 进程 | 13 rt_sigaction, 14 rt_sigprocmask, 15 rt_sigreturn, 24 sched_yield, 39 getpid, 57 fork, 58 vfork, 59 execve, 60 exit, 61 wait4, 62 kill, 63 uname, 102 getuid, 104 getgid, 107 geteuid, 108 getegid, 186 gettid, 218 set_tid_address, 231 exit_group |
| 时间/随机 | 228 clock_gettime, 318 getrandom |
| IPC（Wayland 前置） | 7 poll, 22 pipe, 32 dup, 33 dup2, 53 socketpair, 46 sendmsg, 47 recvmsg, 319 memfd_create |
| 杂项 | 72 fcntl, 79 getcwd, 80 chdir, 158 arch_prctl, 202 futex, 273 set_robust_list |

**权威来源**是 `kernel/syscall/syscall.c` 的注册表 + `kernel/syscall/syscalls.c`
（`syscall_unix_register`）+ `kernel/syscall/syscalls2.c`（`syscalls2_register`）；
编号常量在 `kernel/syscall/syscall.h`。本表是快照，不是替代。

### 3.3 语义约定（我们真的保证的部分）

- `read`/`write` 在 0/1/2 上是控制台；`read` 有一个字符就返回，不等到整行。
- `open` 成功返回 `>=3`；目录走 `vfs_opendir` 游标（`getdents64` 用），目录上 `read` = `-EISDIR`。
- `fork` 复制地址空间（COW）；子进程返回 0，父进程返回 pid；`wait4` 取状态。
- `execve` 替换镜像；路径 `name args...` 的 argv 构造沿用 v0.18 的帧约定。
- `poll` 的 `POLLIN/POLLOUT/POLLHUP/POLLERR` 与 Linux 同值；**M1 起为真阻塞**（M1 之前是忙等）。
- `mmap` 支持 `MAP_ANONYMOUS|MAP_PRIVATE` 与 `MAP_SHARED`+memfd/设备；`addr=0` 由内核选地址。
- `munmap` 归还物理页；`mprotect` 改权限（不许 W+X）。

## 4. 地址空间布局（M1 起）

```
0x40000000  USER_CODE_BASE     ELF / blob 代码（R-X）
0x40100000  USER_DATA         .data/.bss（RW, NX）
0x44000000  USER_DATA_MAX     代码+数据区上限 64 MiB
0x44000000  USER_HEAP_START   brk 堆（RW, NX, 懒分配）
0x50000000  USER_HEAP_MAX     = mmap 区起点
0x50000000  USER_MMAP_START   匿名/共享映射（懒分配）
0x70000000  USER_MMAP_MAX     mmap 区上限
0x7FF00000  USER_STACK_TOP    栈顶（向下增长，初 64 KiB）
0x7F000000  USER_STACK_LIMIT  栈最多 8 MiB
```

- 每进程私有页表（PML4 复制内核半），`1 GiB..2 GiB` 这一 PDPT 是私有的；内核仍恒等映射低端（`PDPT[0]`）。
- 栈底与 mmap 顶端各一页 guard（不可访问），触到即 `#PF` → 进程被杀（不是静默越界）。
- 这段是**现代布局在低端恒等映射约束下的镜像**（Linux 的 0x400000 起代码、高地址栈、中间 mmap 的相对关系保留）。
  内核迁到 high-half 是后续里程碑（M5），届时用户基址会下移到 Linux 原值。

## 5. 设备 ABI

### 5.1 `/dev/fb0`

| 操作 | 契约 |
|---|---|
| `open("/dev/fb0", O_RDWR)` | 只允许一个持有者；第二个 `-EBUSY` |
| `ioctl(FBIOGET_VSCREENINFO=0x4600, struct fb_var_screeninfo*)` | 返回真实模式 |
| `ioctl(FBIOGET_FSCREENINFO=0x4602, struct fb_fix_screeninfo*)` | `smem_start/smem_len/line_length` |
| `ioctl(FBIOPUT_VSCREENINFO=0x4601, ...)` | 只接受与当前**完全一致**的模式，否则 `-EINVAL` |
| `ioctl(FBIOBLANK=0x4611, ...)` | `-ENOSYS`（QEMU 无真关屏） |
| `mmap(NULL, smem_len, PROT_READ|PROT_WRITE, MAP_SHARED, fd, 0)` | 返回映射 VA；PTE 置 PWT+PCD（绕 cache） |

结构体按 Linux 布局；24/32bpp 都支持，`line_length` 可能 > `xres*4`（用 pitch 算行）。

### 5.2 `/dev/input/event0`

```c
struct input_event { uint64_t sec, usec; uint16_t type, code; uint32_t value; }; /* 24 B */
```

| type | code |
|---|---|
| `EV_SYN`=0 | `SYN_REPORT`=0（每个包以它结束） |
| `EV_KEY`=1 | `KEY_ESC`=1、`KEY_1..0`=2..11、`KEY_Q`=16..、`KEY_ENTER`=28、`KEY_LEFTCTRL`=29、`KEY_LEFTSHIFT`=42、`KEY_LEFTALT`=56、`KEY_SPACE`=57、`KEY_F1..F12`=59..88、`KEY_UP..RIGHT`=103..106、`KEY_LEFTMETA`=125 |
| `EV_REL`=2 | `REL_X`=0、`REL_Y`=1、`REL_WHEEL`=8 |

- 每个打开者**独立游标**，事件不互相吞；内核 256 事件环，溢出丢最旧并计数（日志 `[evdev] dropped N`）。
- `read` 无事件时阻塞（M1 起）；`O_NONBLOCK` 时 `-EAGAIN`。`poll` → `POLLIN`。
- ioctl：`EVIOCGVERSION` 0x80044501、`EVIOCGNAME(len)` 0x80xx4506、`EVIOCGID` 0x80084502。

## 6. IPC（合成器与客户端之间）

- `socketpair(AF_UNIX, SOCK_STREAM, 0, int[2])` → 双向字节流，`poll` 可用。
- `memfd_create(name, 0)` → 匿名共享内存 fd；`mmap(..., MAP_SHARED, fd, 0)` 同一对象映射多次共享物理页。
- `sendmsg`/`recvmsg` 支持 `SCM_RIGHTS`（最多 8 个描述符/次）：客户端把 memfd 交给合成器。
- **限制**：只支持已经在上面的四件套；`bind/listen/accept`、`AF_INET` 之外的地址族不在 ABI 承诺内。

### 6.1 M3 GUI 桥接（过渡 ABI）

`int 0x80` 号 **22**（`rdi=cmd, rsi=a1, rdx=a2`）是 ring-3 桌面外壳
（`/GUISHELL`，见 `docs/ring3-desktop.md`）向内核请求输入、时间/RTC、vsync/present、
登录用户、Wayland pump/surface 读取、发布 Wayland 窗口矩形/焦点与 swap 计数的探针面。
共 28 个子命令（1..28），全部非阻塞、轻量，用户指针经 `el0` 页表校验；它不是 POSIX
接口，也不在 M1 的 syscall 承诺之内，后续随合成器迁入用户态而收敛。

## 7. 错误码

返回负 errno：`1 EPERM, 2 ENOENT, 5 EIO, 6 ENXIO, 9 EBADF, 11 EAGAIN, 12 ENOMEM, 13 EACCES,
14 EFAULT, 17 EEXIST, 18 EXDEV, 20 ENOTDIR, 21 EISDIR, 22 EINVAL, 25 ENOTTY, 28 ENOSPC,
34 ERANGE, 38 ENOSYS, 39 ENOTEMPTY`。映射表在 `kernel/syscall/syscalls.c` 的 `err_from_vfs()`。

## 8. 不承诺 / 未实现（截至 M1）

- `pread64`/`pwrite64`、`epoll_*`、`prctl`：未注册（调用返回 `-ENOSYS`）。
- `clone()` 无线程语义（只当轻量 fork 用，不共享地址空间）；POSIX 线程不可用。
- 信号：`rt_sigaction` 表存在，但只有 `SIGSEGV`/`SIGKILL` 在故障/退出路径被真正用上，没有异步投递与 `sigreturn` 语义保证。
- 文件 back 的 `mmap`（`MAP_SHARED` 普通文件）、`O_DIRECT`、`fallocate`：无。
- 设备只承诺 `fb0` 与 `input/event0`；`/dev/null`、`/dev/zero`、`/dev/tty` 未提供。
- 无 `ptrace`、无 `seccomp`、无 `cgroup`、无 `epoll`、无 64 位 `time_t` 兼容之外的时钟细节。

## 9. 变更流程

1. 新增 syscall/ioctl/结构体 → 在本文件加一行 + 在 `kernel/syscall/syscall.h` 加编号常量。
2. 同一提交里必须有对应门禁脚本（`scripts/*_acceptance.py`）证明行为。
3. 发布前 `docs/RELEASING.md` 的 11 项自证照常跑；ABI 变更写进 release notes 的「■接口」段。
