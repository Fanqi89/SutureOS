# SutureKernel：可独立构建的内核核心

> 从 v0.75.0-alpha 起，内核本身有了独立名称 **SutureKernel**，并可以脱离
> GUI、内核内终端外壳与应用单独构建。**SutureKernel = 内核**，
> **SutureOS = 基于它的参考发行版**（类似 Linux 内核与各个 Linux 发行版的分工）。

名称、版本与展示字符串的唯一来源是 `include/sutureos/kernel_name.h` 和
`include/sutureos/version.h`。完整 SutureOS 的启动呈现保持冻结，不打印新名字；
独立核心镜像的 banner 会明确显示 `SutureKernel <版本> - standalone kernel core`。

## 1. 两条构建线

| 构建线 | 命令 | 产物 | 用途 |
|---|---|---|---|
| 完整 SutureOS | `py -3 scripts/build.py` + `scripts/build_iso.py` | `build/kernel.elf`、`build/sutureos.iso` | 默认发行版：ring-0 fallback runner、C 桌面、ring-3 `/GUISHELL`、终端 shell、全部 GUI 应用 |
| 独立 SutureKernel | `py -3 scripts/build_suturekernel.py` | `build/kcore/libsuturekernel.a`、`build/suturekernel.elf`、`build/suturekernel.iso` | 纯内核核心 + 独立示例 init 应用，供人基于内核做自己的发行层 |

独立核心构建使用自己的 `build/kcore/`，不会覆盖完整发行的
`build/kernel.elf`、`build/system_bin/guishell` 或 `build/sutureos.iso`。

## 2. 核心镜像里有什么

* 引导与架构：`boot/*.S`、`arch/x86_64/*`（GDT/IDT、APIC/IOAPIC、HPET/PIT、
  RTC、ACPI/电源、MMU、串口）。
* 内核服务：PMM/heap/slab、EEVDF 与任务/等待队列、时间源、SMP、
  syscall 层（Linux 编号兼容面 + int 0x80 自有 ABI）、ring-3 地址空间/ELF 加载、
  VFS 与全部文件系统（ramfs、ext2/ext4、FAT32、SquashFS、ISO9660、VimtuFS2、
  MayFS、OS67、procfs/sysfs）、block/USB/NVMe/AHCI/virtio、网络栈、
  音频、安全/用户库、基础 IPC（pipe、AF_UNIX socketpair、poll、memfd、SCM_RIGHTS）、
  fbcon 文本输出与串口控制台。
* 兼容层 `kernel/core/kcore_compat.c`：只补内核共享代码在无应用层时引用的
  `shell_process_line`、终端几何/输出与命名 Wayland 端点的空桩。

**核心镜像不包含、也不链接：**

* `kernel/gui/*`：C 桌面、应用窗口、图片解码、Logo 资源、Rust GUI 桥；
* `kernel/shell/*`：内核内终端 shell；
* `kernel/term/*`：flanterm 终端渲染与 CJK 字形；
* `kernel/ipc/wl_server.c`、`wl_sock.c`：Wayland 服务与命名端点；
* `rust/suture-gui`（整个 Slint/软件渲染器静态库）与 `rust/suture-core`；
* 桌面、终端工具等内嵌 user blob；只保留 `user/init.S` 这个 ring-3 自检夹具；
* 安装器（`kernel/install/*`）。

`SUTUREOS_CORE_PROFILE` 宏只在这些边界点启用：`kernel/main/kmain.c`（核心
banner、跳过 flanterm、启动外部的 `suturekernel_main` 作为唯一 init task）、
`kernel/syscall/int80.c`（GUI 探针号 22 保留但返回 `-ENOSYS`）、
`kernel/syscall/syscalls.c`（跳过 Wayland pump 调用）和
`kernel/syscall/ring3.c`（内嵌程序表只留一个占位，不引用被排除的 blob）。
未定义该宏时完整 SutureOS 的源码路径不变。

## 3. 别人的发行层如何接到内核上

核心静态库 `build/kcore/libsuturekernel.a` 里有 `boot/*.o`、核心对象和兼容层；
`kernel_main` 只依赖一个由发行层提供的入口：

```c
int suturekernel_main(void);
```

仓库自带最小示例 `examples/suturekernel-hello/main.c`。它不参与归档编译，而是
被 `scripts/build_suturekernel.py` 单独编译成 `hello_app.o` 后与
`libsuturekernel.a`、`boot/linker.ld` 链接；示例里读取内核服务
（`moe_pmm_free_count()`、`time_source_now_ns()`、`g_tick_count`）并输出自己的
banner 与结果。替换这一个入口（以及自行添加的文件 / 驱动 / 用户态程序）就可以
形成独立的发行层镜像，不需要改内核源码。

最小接线示意（所有源文件保持 C ABI，尚未冻结为稳定的外部二进制 ABI）：

```python
# 伪代码：完整命令见 scripts/build_suturekernel.py 的 main()
cflags = [... 公共编译参数 ..., "-DSUTUREOS_CORE_PROFILE",
          "-ffunction-sections", "-fdata-sections"]
cc("my_os_init.c", "hello_app.o")
ar("libsuturekernel.a", core_objects)          # 内核对象
ld("-T", "boot/linker.ld", "--gc-sections",
   "-o", "my_os.elf", "--start-group", "hello_app.o",
   "libsuturekernel.a", "--end-group")
```

当前是**源码级可替换 + 静态库链接**；`M4` 的完整 ABI 冻结 / 稳定 SDK 仍是后续工作。

## 4. 真 QEMU 验收

```bash
py -3 scripts/build_suturekernel.py
py -3 scripts/kcore_acceptance.py
```

`kcore_acceptance.py`（v0.75 起）检查三件事：

1. 产物存在；`suturekernel.elf` 比完整 `kernel.elf` 至少小一半；
2. 符号与归档审计：排除 GUI/Rust GUI/shell/Wayland/终端/Logo 对象，
   存在 `kernel_main`、`moe_pmm_free_count`、`syscall_init`，且外部
   `suturekernel_main` 确实来自归档之外的 `hello_app.o`；
3. 用 `scripts/qemu_boot.ps1` 真启动 `build/suturekernel.iso`（Limine）：
   `SutureKernel <版本>` banner、16/16 核心自检、`init task created`、
   示例 init 的 `pmm_free_pages/tick/ns` 证据与 `RESULT: PASS`、无 PANIC，
   且串口里没有 `[gui-shell]`、`[gui]` 或 Wayland 服务启动行。

## 5. 已知边界（如实）

* 内核核心仍是**单体源码 + 一个核心构建画像**：驱动/文件系统/网络/安全等全部编进
  核心，尚未做 Kconfig 式的逐驱动裁剪；可剥离的是 GUI、终端渲染器、内核内 shell/
  应用、Wayland 服务、安装器与 Rust GUI。
* 核心镜像没有交互式输入（`console_getc()` 返回 -1），没有终端渲染器，也没有
  shell；发行层要自己提供运行环境/init 任务。
* `kernel/security` 等仍保留，但一些依赖 shell 回调的函数由 `kcore_compat.c`
  提供空实现；这只是应用层接缝，不表示内核安全边界已完整（沿用 SutureOS 的
  ring-3/凭据现状）。
* `int 0x80` 号 22（GUI 桥接探针）保留编号但核心画像返回 `-ENOSYS`；完整 SutureOS
  的 GUI 仍通过它和内核里的 Wayland server 工作。
* `scripts/build.py` 不开 `SUTUREOS_CORE_PROFILE`，所以完整发行版的启动呈现、
  ring-0 fallback、C 桌面与 `/GUISHELL` 行为不变；其 v0.75 版本串由
  `include/sutureos/version.h` 同步。
