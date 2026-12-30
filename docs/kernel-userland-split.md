# 内核 / 用户态拆分总纲（v0.73 起）

> 目标：把 GUI（合成器、窗口管理、应用）从 ring 0 搬到用户态，内核只保留
> 「帧缓冲、输入事件、IPC、进程/内存管理」这类必须在内核的东西，做法对齐 Linux。
> 本文是这条线的**唯一契约**：文件所有权、ABI、地址空间布局、门禁都在这里。

## 1. 现状（v0.72.0-alpha 实测）

| 项 | 现实 |
|---|---|
| GUI | `rust/suture-gui`（8902 行，ring 0，直接调内核 C 符号）+ `kernel/gui/*`（C 桌面 `startgui-classic`），占 `kernel.elf` ≈44% |
| 系统调用 | `syscall.c` 26 个 + `syscalls2.c` 另注册 17 个（stat/fstat/lstat/lseek/dup/dup2/dup3/ioctl/openat/fstatat/statx/statfs/wait4/pipe/pipe2/clone/vfork）。**真缺**：pread64/pwrite64(17/18)、epoll(213/232/233)、prctl；**ioctl 只有 tty**，设备派发是本轮新增的 `dev_io_*` 前门 |
| 用户内存 | `loader.c` 静态 `user_page_pool[256][512]` = **1 MiB 永不增长** |
| 用户地址空间 | 固定 16 页窗口 @ `0x40000000`（代码 8 页 + 栈 8 页），无 VMA、无懒分配、无 guard |
| 调度 | 非抢占（定时器只置 `g_need_resched`），`poll` 忙等自旋，16 任务 / 32 fd |
| 设备 | 帧缓冲、PS/2 只在 ring 0 内部可见；没有 `/dev/fb0`、没有 `/dev/input/event0`、无设备 mmap |
| 可执行 | 内建 ≤32 KiB blob（`run <name>`）；盘上 ELF 未接通 |

**结论**：用户态 GUI 现在缺 5 个物理前提（内存、阻塞/抢占、fb、输入、盘上 ELF），
这就是 M1 的全部内容。

## 2. 里程碑

| 里程碑 | 内容 | 判据 |
|---|---|---|
| **M1 / v0.73** | 内核让出资源：现代用户地址空间、真阻塞+抢占、`/dev/fb0`、`/dev/input/event0`、盘上 ELF、任务/fd 扩容 | 6 个新门禁 + 原 36 门全绿；**GUI 外观零变化**（`startgui` 仍是 Rust 外壳） |
| **M2 / v0.73** | 用户态桌面第一帧：ring 3 进程独占 `/dev/fb0`，读输入事件，画桌面场景（`run desktop` 原型） | `run desktop` 串口与光标位移验收（已完成） |
| **M3 / v0.74** | 用户态桌面接管 `startgui`：同一份 rust/suture-gui 外壳链接为 ring-3 ELF `/GUISHELL`，由 GUI 桥接探针取输入/时间/Wayland/电源（详见 `docs/ring3-desktop.md`）；窗口管理/任务栏/菜单全部在用户态，Wayland 客户端仍经内核 `wl_server` 服务 | `startgui` / `guishell` 默认走 ring-3；全套 GUI 门禁 + 安装/升级门禁通过（已完成） |
| **M4** | SDK/ABI 冻结 + 第三方桌面（v0.75 已落 **SutureKernel** 可剥离内核核心画像，见 `docs/suturekernel.md`；稳定 ABI 与第三方桌面仍待做） | 第三方程序按文档即可编译运行 |

本文件的**本轮范围只有 M1**。

## 3. 现代用户地址空间（W1 契约）

内核保持低端恒等映射（`boot.S` 已把 0..1 GiB 用 2 MiB 页恒等映射，`PDPT[0]`）。
因此用户 VA 使用 **`PDPT[1]` = 1 GiB..2 GiB 私有窗口**（每进程私有 PDPT/PD/PT）。
**内核高端迁移（high-half）不在 M1**：那要重写引导与全部物理/MMIO 路径，风险与收益不成比例，
登记为 M5。布局按 Linux 的**相对位置**镜像：

```
0x40000000  USER_CODE_BASE      ELF 镜像（.text R-X / .rodata R）
0x44000000  USER_DATA_MAX       代码+数据区上限 64 MiB
0x44000000  USER_HEAP_START     brk 堆基址（RW, NX, 懒分配）
0x50000000  USER_HEAP_MAX       = mmap 区起点
0x50000000  USER_MMAP_START     匿名/共享映射（向上增长，懒分配）
0x70000000  USER_MMAP_MAX       mmap 区上限（到顶返回 -ENOMEM，不留空隙）
0x7FF00000  USER_STACK_TOP      栈顶（向下增长，初 64 KiB，RW, NX）
0x7F000000  USER_STACK_LIMIT    栈最多 8 MiB
```

规则：
- **每个进程一份 VMA 表**（≤32 段：type/flags/start/len），`mmap/munmap/mprotect/brk/execve` 都走它。
- **懒分配**：VMA 建立时不分配物理页，缺页时按 VMA 权限从 PMM 取页；越界/权限不符 → `SIGSEGV`（当前实现是杀进程 + 日志）。
- **guard page**：栈底与 mmap 区顶端各留 1 页不可访问，越界立刻 `#PF` 而不是静默写穿。
- **W^X**：栈与堆 `PTE_NX`；代码段不可写。`mprotect` 不能把页同时设成 W+X。
- 物理页来源从 `loader_alloc_page()`（1 MiB 静态池）改成 `moe_pmm_alloc()`；
  `munmap`/进程退出归还 PMM 并**清空 VMA**。COW 页用引用计数，归零才还。

**三个必须一并修的既有缺陷**（`docs/audit-unfinished.md:80-94`，已实测确认）：
1. `sys_brk` 的 `old == 0` 分支会把 VA 0 起按 `U=1` 映射 —— 等于把内核恒等映射的低地址页交给用户态写；brk 起始必须从 `USER_HEAP_START` 算。
2. `user_brk[SCHED_MAX_TASKS]` 在 `tid == -1`（内核上下文调用）时越界写，要用 `fd_slot()` 同款的 tid 夹取。
3. `arch/x86_64/mmu.c:35` `mmu_page_pool[8192]` 是 `uint64_t` 数组 = **64 KiB = 16 个页表页**，映射 64 MiB（=16 个 PD + 4096 个 PTE 页）会立刻耗尽；页表页必须改从 PMM 取（保留静态池作早期引导用）。

## 4. 内核对用户态的 ABI 增量

### 4.1 系统调用（Linux 编号，`arch/x86_64/syscall.S` + `kernel/syscall/syscall.c` 表）

M1 补齐最小 libc 面（编号全部用 Linux x86_64 真值）：

```
2 open 3 close 0 read 1 write 4 stat 5 fstat 6 lstat 8 lseek
9 mmap 10 mprotect 11 munmap 12 brk 16 ioctl 17 pread64 18 pwrite64
20 writev 21 access 22 pipe 24 sched_yield 32 dup 33 dup2
35 nanosleep 39 getpid 41 socket 42 connect 43 accept 57 fork 58 vfork
59 execve 60 exit 61 wait4 62 kill 63 uname 72 fcntl 74 fsync
79 getcwd 80 chdir 83 mkdir 87 unlink 89 readlink
97 getrlimit 102 getuid 104 getgid 107 geteuid 108 getegid
158 arch_prctl 186 gettid 202 futex 217 getdents64 218 set_tid_address
228 clock_gettime 230 clock_nanosleep 231 exit_group 257 openat 262 newfstatat
273 set_robust_list 302 prlimit64  318 getrandom 334 rseq
```

`ioctl` 现在是 tty-only，要改成**分派表**：先问 `/dev/fb0`、`/dev/input/event0` 的处理器，
再落 tty。未知设备/命令返回 `-ENOTTY`（不要假装成功）。

### 4.2 `/dev/fb0`（W3）

| 项 | 契约 |
|---|---|
| open | `"/dev/fb0"`，**只允许一个持有者**，第二个 `-EBUSY` |
| `FBIOGET_VSCREENINFO` 0x4600 | `struct fb_var_screeninfo`（xres/yres/xres_virtual/yres_virtual/xoffset/yoffset/bits_per_pixel/red/green/blue/transp 的 offset+length） |
| `FBIOGET_FSCREENINFO` 0x4602 | `struct fb_fix_screeninfo`（id[16]/smem_start/smem_len/line_length/visual/accel） |
| `FBIOPUT_VSCREENINFO` 0x4601 | 只接受与当前完全一致的模式，否则 `-EINVAL`（不能悄悄改分辨率） |
| `FBIOBLANK` 0x4611 | 返回 `-ENOSYS`（QEMU 无真关屏） |
| `mmap` | `MAP_SHARED` + offset 0，长度 ≤ `smem_len`，映射物理基址；PTE 置 **PWT+PCD**（绕 cache，否则写进去看不见） |
| 写回 | 无 `FBIOPUT_DAMAGE`（QEMU 无 vblank，v0.64 已定论）；用户直接写映射内存即上屏 |

### 4.3 `/dev/input/event0`（W3）

evdev 子集，`struct input_event` = 24 字节（x86_64：`timeval` 16 + type u16 + code u16 + value u32）。

| type | code |
|---|---|
| `EV_SYN` 0 | `SYN_REPORT` 0（每个事件包结束） |
| `EV_KEY` 1 | Linux `KEY_*`（ESC=1、1..0=2..11、Q=16..、ENTER=28、LSHIFT=42、LCTRL=29、LALT=56、SPACE=57、F1..F12=59..88、方向键 103..108） |
| `EV_REL` 2 | `REL_X` 0 / `REL_Y` 1 / `REL_WHEEL` 8 |

- 每个打开者**独立读游标**（多消费者不互相吞事件），内核侧 256 事件环，溢出丢最旧并计数。
- `read` 返回整数个事件；无事件时**阻塞**（W2 的等待队列），`O_NONBLOCK` 时 `-EAGAIN`。
- `poll` → `POLLIN`。
- ioctl：`EVIOCGVERSION` 0x80044501、`EVIOCGNAME(len)` 0x80xx4506、`EVIOCGID` 0x80084502。
- PS/2 set-1 扫描码 → Linux keycode 的转换表必须在 `evdev.c` 里，**不要**改 `mb_kbd` 的输出语义
  （`mb_kbd` 同时喂 GUI 与 shell，改它会破坏外观/交互门禁）。

## 5. 工作包与文件所有权（只改自己名下的文件）

| 包 | 负责人 | 独占文件（其他人不许改） |
|---|---|---|
| **W1 进程地址空间** | k-mem | `kernel/syscall/userspace.{c,h}`、`loader.c`、`ring3.c`、`kernel/syscall/mem.c`、`arch/x86_64/mmu.c` |
| **W2 调度阻塞/抢占** | k-sched | `kernel/sched/*`、`kernel/main/init.c`、`kernel/syscall/syscalls.c`、`kernel/ipc/unix_socket.c`、`arch/x86_64/context_switch.S` |
| **W3 设备** | k-dev | `kernel/drivers/fbdev.{c,h}`、`evdev.{c,h}`（新建）、`kernel/syscall/dev_io.{c,h}`（新建）、`kernel/drivers/mb_kbd.c`、`mb_mouse.c` |
| **W4 syscall 面 + libc** | u-syslibc | `kernel/syscall/syscall_ext.{c,h}`（新建）、`kernel/syscall/syscalls2.c`、`user/lib/**`、`user/apps/**`、`tools/musl/**` |
| 集成/文档/门禁 | Lead | `kernel/main/kmain.c`、`scripts/**`、`docs/**`、`build.py`、`version.h`、`kernel/gui/**`（仅修 bug 且外观不变） |

补充规则：
- 每包只导出一个 `xxx_init()`，由 Lead 在 `kmain.c` 里接线（**队友不要改 kmain.c**）。
- 新建 `.c` 只要放在 `kernel/` 下就会被 `build.py` 自动 glob 到，不需要改构建脚本。
- **不许动**：`rust/suture-gui/**`（外观冻结）、`kernel/gui/**` 的绘制逻辑、启动呈现（终端/banner）。
- 谁需要别人的接口，先在本文补充契约（Lead 统一改），不直接改别人的文件。

## 6. 门禁（每个包必须交「代码 + 门禁脚本 + 串口证据」）

| 门禁 | 脚本 | 通过判据 |
|---|---|---|
| 进程地址空间 | `scripts/memvma_acceptance.py` | ring3 `run memvma`：mmap 64 MiB 逐页写入回读、munmap 后 PMM 空闲页回到基线 ±2、越界访问被杀（有日志）、栈 guard 触发 `#PF` |
| 阻塞/抢占 | `scripts/sched_acceptance.py` | 两 ring3 自旋进程心跳交替增长（抢占）；1 s 阻塞 read 期间 idle tick > 50（真睡眠）；`schedstat` 计数守恒 |
| fb0 | `scripts/fbdev_acceptance.py` | `run fbtest` 打开 `/dev/fb0` → ioctl 取模式 → mmap → 画 200×100 红块 + 1 px 白边 → 宿主截图**该区域精确红、区域外 0 像素变化**；第二个打开者 `-EBUSY` |
| input | `scripts/inputdev_acceptance.py` | QMP 注入键盘/鼠标 → `run evtest` 读到对应 keycode 与 `REL_X/Y` 累积值精确、`EV_SYN` 分隔正确 |
| 盘上 ELF | `scripts/elfexec_acceptance.py` | 从 FAT32 `/system/bin/hello` 加载 **>1 MiB** ELF（含 1 MiB 数据段）跑通并校验和匹配；旧 `run hello` 仍 PASS |
| 扩容量 | 并入 sched 门禁 | 建 40 个任务不崩、fd 表按任务独立 |

**DoD（M1）**：6 门 + 原 `gui_sweep` 36 门全绿、`startgui` 外观与基线 **0 像素差异**、自检 16/16。

## 7. 红线

1. **外观冻结**：启动呈现与 `startgui` 的 GUI 外观一个像素都不许变；M1 不碰 GUI 绘制代码。
   `docs/baseline/base_gui.png` 不重生（除非 Lead 明确要求）。
2. **不许假装**：能力没跑通就如实报 `-ENOSYS`/`-ENOTTY` 并写进 release notes，不许静默降级成"成功"。
3. **QEMU 不是真机**：所有结论标注「QEMU 验证」，真机未测就写未测。
4. 每个提交必须能单独构建；不许把别人的文件当草稿改。

## 8. 许可与来源

SutureOS 本体是 **GPL-3.0**。因此 `C:\Users\fanqi\Desktop\自研操作系统` 里 **GPL-3.0 / MIT / Apache-2.0 / BSD / MPL-2.0 / Unlicense** 的项目可以**合法移植**；
**GPL-2.0-only 与 AGPL-3.0 只能读不能拷**（hudos、DragonOS、Utopia、Reedx、Nilix、UniOS）。
移植必须在 `docs/provenance.md` 登记：上游仓库 URL、作者、许可、接入版本、改了哪些地方。
自写优先；移植只用于"这块别人已经做对且比我们强"的地方（musl、evdev 键码表、box-blur）。

### 8.1 已核实的可移植候选（2026-12-11 实读 LICENSE + 本地代码量级）

| 类别 | 候选 | 许可 | 用法 |
|---|---|---|---|
| VMA / mmap | `自研操作系统/Lnxrm/kernel/mm/vma.c` + `include/mm/vma.h` + `kernel/core/syscall.c` 的 mmap/munmap 段 | Apache-2.0 | **移植骨架**：VMA 表 + 自顶向下 gap 扫描 + munmap 逐页归还 + split |
| VMA 备选 | `Uinxed-Kernel/kernel/syscall/mmap.c`（vm_area 链表 + 设备/memfd 后端 + mremap） | Apache-2.0 | 功能最全，耦合 `mmap_lock`/`process_t`，可作参考 |
| fbdev | `Uinxed-Kernel/drivers/gpu/fbdev/video.c`（含 `video_fb_mmap`） | Apache-2.0 | **移植骨架**：Uinxed 是唯一"fb0 + mmap 都真实现"的候选；SutureOS 需另加单持有者/PWT+PCD/模式只读 |
| fbdev 参考 | `CoolPotOS/src/driver/fb.c`、`TextOS/src/kernel/dev/fbdev.c` | MIT | 只有 ioctl / 设备节点注册的最小写法 |
| evdev + 键码表 | `SpiritFoxOS/recovered/graphics/input/{keyboard.c,evdev.c,input_core.c}` | GPL-3.0 | **移植键码表**（128 项 set-1 + E0 扩展）与"每客户端独立事件环"语义 |
| 用户态消费端参考 | `MayOS/.../linux/desktop.c`（open fb0 → mmap → poll evdev → read input_event） | MIT | M2 合成器的最小闭环样本 |
| 用户态 WM 结构 | `VimtuOS/user/wm/{wm.c,wmpanel.c}`（ring3 独占全屏 + shm 背景快照 + 拖拽） | GPL-3.0 | **只借结构不借像素**（外观红线） |
| musl 构建 | `HanOS/3rdparty/musl/{build.sh,syscall_arch.h}`（musl 1.2.5 覆盖两文件法） | MIT | 首选模板（Windows 可用） |
| musl 实测树 | `VimtuOS/third_party/musl`（2699 文件 + `config.mak` + `musl_archive_win.py` + 4 GiB 重定位踩坑记录） | musl MIT | **Windows+clang 下唯一有实证的路线**；musl 侧只给 `libc.a`，`_start` 用我们自己的 `crt0.S` |

**不可移植**（许可不兼容，已实读）：DragonOS / Utopia / Utopia-2024 / Reedx-Kernel / HunDunOS = GPL-2.0-only；hudos 无 LICENSE 文件（README 写 GPLv2，授权链不完整）；UniOS / Nilix = AGPL-3.0；KunOS/QNOS/C-UnknownOS/SaylterOS/aether-naos/GrapeOS-Course/FunsOS 无 LICENSE 文件。
