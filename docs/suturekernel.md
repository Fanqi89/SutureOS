# SutureKernel：可独立构建的内核核心

> 从 v0.75.0-alpha 起，内核本身有了独立名称 **SutureKernel**，并可以脱离
> GUI、内核内终端外壳与应用单独构建。**SutureKernel = 内核**，
> **SutureOS = 基于它的参考发行版**（类似 Linux 内核与各个 Linux 发行版的分工）。
>
> **v0.76.0-alpha 起：两条构建线默认都进入 SutureKernel 自己的内核终端
> （kernel console），终端上只显示 SutureKernel 的名称/版本，不显示 SutureOS
> 的系统信息、版本号或“输入 startgui 进入桌面”的提示。**

名称、版本与展示字符串的唯一来源是 `include/sutureos/kernel_name.h`（内核版本
`SUTUREKERNEL_VERSION`）和 `include/sutureos/version.h`（发行版版本
`SUTUREOS_VERSION`）。两者独立递增，可以不同步。

## 1. 两条构建线

| 构建线 | 命令 | 产物 | 用途 |
|---|---|---|---|
| 完整 SutureOS | `py -3 scripts/build.py` + `scripts/build_iso.py` | `build/kernel.elf`、`build/sutureos.iso` | 默认发行版：内核终端 + 发行版 shell、ring-3 `/GUISHELL` 桌面、GUI 应用 |
| 独立 SutureKernel | `py -3 scripts/build_suturekernel.py` | `build/kcore/libsuturekernel.a`、`build/suturekernel.elf`、`build/suturekernel.iso` | 纯内核核心 + 内置内核控制台，供人基于内核做自己的发行层 |

独立核心构建使用自己的 `build/kcore/`，不会覆盖完整发行的
`build/kernel.elf`、`build/system_bin/guishell` 或 `build/sutureos.iso`。

## 2. 默认入口：内核终端（两条线共用）

完整版与核心版的 init 任务都是 `suturekernel_console`（`kernel/core/kconsole.c`）：

* 拥有 SutureKernel 自己的终端：flanterm 帧缓冲渲染 + CJK 16×16 点阵
  （`kernel/term/{term.c,cjk16.c,log_ring.c}` 与 vendored flanterm）。
* 行编辑器：可打印 ASCII、Backspace、Enter、Ctrl+C、Ctrl+L；提示符
  `suturekernel# `（核心版）；完整版跟随登录身份，形如 `user@suturekernel:~$ ` /
  `root@suturekernel:~# `（v0.77 起，配色见 `include/sutureos/term_theme.h`）。
* 键盘输入来自核心键盘驱动（PS/2 + USB HID 注入的扫描码路径）。
* 内建命令（纯内核服务实现）：`help`、`version`、`uptime`、`freemem`、
  `clear`、`echo`、`reboot`、`shutdown`。
* **完整版（发行版构建）**：其余命令整行交给发行版 shell
  （`shell_process_line`），由发行版决定 `startgui`、文件工具、应用等是否存在。
* **核心版**：不存在发行版 shell；`startgui`、`guishell`、`desktop`、`run`、
  `install` 等发行版命令会明确报错
  `SutureKernel: '<cmd>' is not available: this is the SutureKernel core image`，
  不会假装运行。

### `startgui` 不写死

`startgui` 是否成功取决于当前镜像**实际链接**了什么：

* 基于该内核、链接了 GUI 的发行版镜像 → `startgui` 成功启动桌面；
* 没有 GUI 的镜像 → `startgui` 报错（`startgui: this image has no GUI ...`）；
* 核心镜像 → 内核控制台直接报“该命令不可用”。

### 直接进 GUI 的启动项

`boot/limine.conf` 与安装器模板都提供 `/SutureOS (direct GUI)` 条目
（`cmdline: gui`）。`kmain.c` 的 `suture_boot_mode_gui()` 解析 multiboot1
命令行（`mbi+16` 是 NUL 结尾的字符串指针，`flags` bit2 有效），命中 `gui` 或
`suturekernel.gui=1` 时跳过内核终端、直接创建 `suturekernel_gui` 任务进入桌面；
否则进入默认的内核终端。核心镜像没有 GUI，因此没有该分支。

### 启动后的屏幕与登录

* 启动日志跑完后，控制台先 `term_clear_full()` 清屏，再在**新的一屏**显示
  `SutureKernel console` banner 与提示符（不再和最后一行日志挤在一起）。
* **ISO 安装镜像**（live 体验）：没有 `/SUTUREOS/INSTALLED`，不要求登录，
  直接进入 shell。
* **安装到硬盘后的系统**：kmain 识别 `/SUTUREOS/INSTALLED` 并调用
  `sutureboot_set_installed(1)`；控制台先显示 `SutureKernel login: `，再显示
  `Password: `，凭安装向导设置的用户名与密码（`login_authenticate` /
  `login_switch`）登录成功后才进入 shell。免密账户（shadow 字段为空）按既有
  语义直接通过。

## 3. 核心镜像里有什么

* 引导与架构：`boot/*.S`、`arch/x86_64/*`（GDT/IDT、APIC/IOAPIC、HPET/PIT、
  RTC、ACPI/电源、MMU、串口）。
* 内核服务：PMM/heap/slab、EEVDF 与任务/等待队列、时间源、SMP、
  syscall 层（Linux 编号兼容面 + int 0x80 自有 ABI）、ring-3 地址空间/ELF 加载、
  VFS 与全部文件系统（ramfs、ext2/ext4、FAT32、SquashFS、ISO9660、VimtuFS2、
  MayFS、OS67、procfs/sysfs）、block/USB/NVMe/AHCI/virtio、网络栈、
  音频、安全/用户库、基础 IPC（pipe、AF_UNIX socketpair、poll、memfd、SCM_RIGHTS）。
* **内核终端**：`kernel/term/term.c`、`cjk16.c`、`log_ring.c` 与 vendored
  flanterm（含 `flanterm_backends`）；`boot_banner.c`（发行版启动呈现）除外。
* **内核控制台**：`kernel/core/kconsole.c`（默认 init 任务，见上）。
* 兼容层 `kernel/core/kcore_compat.c`：只补内核共享代码在无应用层时引用的
  `shell_process_line`、命名 Wayland 端点的空桩（终端符号是真实实现，不再是桩）。

**核心镜像不包含、也不链接：**

* `kernel/gui/*`：C 桌面、应用窗口、图片解码、Logo 资源、Rust GUI 桥；
* `kernel/shell/*`：发行版终端 shell 与全部面向用户态的命令；
* `kernel/install/*`：安装器；
* `kernel/ipc/wl_server.c`、`wl_sock.c`、`wl_view.c`：Wayland 服务与命名端点；
* `rust/suture-gui`（整个 Slint/软件渲染器静态库）与 `rust/suture-core`；
* 桌面、终端工具等内嵌 user blob；只保留 `user/init.S` 这个 ring-3 自检夹具。

`SUTUREOS_CORE_PROFILE` 宏只在这些边界点启用：`kernel/main/kmain.c`（核心
banner、启动内置内核控制台而非发行版 shell）、`kernel/syscall/int80.c`
（GUI 探针号 22 保留但返回 `-ENOSYS`）、`kernel/syscall/syscalls.c`（跳过
Wayland pump 调用）和 `kernel/syscall/ring3.c`（内嵌程序表只留一个占位，
不引用被排除的 blob）。未定义该宏时完整 SutureOS 的源码路径不变。

## 4. 别人的发行层如何接到内核上

核心静态库 `build/kcore/libsuturekernel.a` 里有 `boot/*.o`、核心对象和兼容层。
**默认 init 任务是内核自带的 `suturekernel_console`**，所以核心镜像开箱就有
终端；一个发行层也可以把自己的入口对象与静态库链接，替换 init 任务：

```c
int suturekernel_main(void);
```

仓库自带可选示例 `examples/suturekernel-hello/main.c`（不参与归档编译，单独
编译成 `hello_app.o` 后与 `libsuturekernel.a`、`boot/linker.ld` 链接），演示了
如何读取内核服务（`moe_pmm_free_count()`、`time_source_now_ns()`、
`g_tick_count`）并输出自己的 banner 与结果。替换入口（以及自行添加的文件 /
驱动 / 用户态程序）就可以形成独立的发行层镜像，不需要改内核源码。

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

## 5. 内存与资源上限（v0.76）

* PMM 管理上限提高到 **1 GiB**（128 MiB → 1024 MiB）。
* 内核堆提高到 **32 MiB**（8 MiB → 32 MiB，`KERNEL_HEAP_PAGES 8192`），
  启动日志 `heap 32 MiB`。
* 无 USB 控制器 / 无 HID 时不再刷屏：`usb_hid_init` 与 `usb_xhci_init` 的一次性
  提示只打印一次；枚举放弃状态在拔插前保持，不会每 4 次 idle 扫描重复
  “giving up”。

## 6. 验收

```bash
py -3 scripts/build_suturekernel.py     # 核心 + 归档 + ISO
py -3 scripts/kcore_acceptance.py       # 核心验收（静态边界 + 真 QEMU 启动）
py -3 scripts/kcore_reverse_test.py     # 反向测试（注入被剥离模块必须被拒）
```

* `kcore_acceptance.py`：核验核心 ELF/归档含内核终端与控制台、不含 GUI/
  发行版 shell/Wayland/Rust GUI；真 QEMU 启动进入内核控制台，banner 只显示
  `SutureKernel 0.76.0-alpha`（无 SutureOS 名称/版本、无 `type startgui` 提示），
  16/16 自检通过，内建 `help`/`version`/`freemem` 有响应，`startgui` 报告不可用。
* `kcore_reverse_test.py`：把完整版 `kernel.elf` 交给核心符号审计必须判 FAIL
  （含 GUI/shell/Wayland 符号）；把真实的被排除对象（`shell.c.o`、`gui.c.o`、
  `wl_server.c.o`、`slint_bridge.c.o`）注入核心归档副本后，成员审计必须判 FAIL；
  未污染的核心产物作为对照必须 PASS。
