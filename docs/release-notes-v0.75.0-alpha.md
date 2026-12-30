# SutureOS v0.75.0-alpha：SutureKernel 内核核心独立可剥离（standalone kernel core）

> 内核有了独立名字 **SutureKernel**，并第一次可以脱离 GUI、内核内终端 shell、
> 内核内应用、Wayland 服务与 Rust GUI 单独构建。**SutureKernel = 可复用的内核核心**，
> **SutureOS = 基于它的参考发行版**（类比 Linux 内核与 Linux 发行版）。

## 主题

**SutureKernel 可剥离内核核心。** 新增独立核心画像（`SUTUREOS_CORE_PROFILE`）与
`scripts/build_suturekernel.py`：只编译引导、架构、内存/调度/中断/时间、syscall、
ring-3 加载器、VFS/全部文件系统、驱动、网络、安全/用户库与基础 IPC，产出
`build/kcore/libsuturekernel.a`（119 个对象，4,934,008 B）、
`build/suturekernel.elf`（**2,272,536 B**，完整 `kernel.elf` 的 32.4%）与可启动的
`build/suturekernel.iso`（9,678,848 B）。发行层只需提供 `int suturekernel_main(void)`
入口；仓库自带 `examples/suturekernel-hello/main.c`，单独编译成 `hello_app.o` 后从静态库
之外链接，真 QEMU 启动到 `SutureKernel 0.75.0-alpha - standalone kernel core`、
16/16 自检与 `RESULT: PASS`。完整 SutureOS 仍是默认发行版，原有启动呈现、桌面外观
与全部 GUI 行为保持不变（只同步版本号）。

## ■ 关键修复（现象 → 根因 → 怎么修）

1. **完整内核链接报 `multiple definition of shell_process_line / console_getc / term_cols / log_ring_putc …`**
   → 新增的核心兼容层 `kernel/core/kcore_compat.c` 被 `scripts/build.py` 的
   `kernel/**/*.c` 通配一起编进完整发行版，而完整发行版本来已有 shell 与终端的真实定义
   → 把兼容层全部定义包进 `#ifdef SUTUREOS_CORE_PROFILE`；完整构建不定义该宏，
   真实 shell/终端符号照旧。
2. **独立核心链接报 `undefined reference to wl_sock_pump_fd`**
   → `kernel/syscall/syscalls.c` 在 read/write 的 AF_UNIX 分流里无条件调用 Wayland
   socket pump，但核心画像排除了 `wl_sock.c`/`wl_server.c` → 用
   `#ifndef SUTUREOS_CORE_PROFILE` 包住 4 处调用与两处局部声明；核心不再依赖 Wayland，
   完整发行版路径不变。
3. **独立核心仍把 GUI 桥接、vsync 与 Wayland 服务符号拖进镜像**
   → `kernel/syscall/int80.c` 的 `gui_probe()` 直接引用完整 GUI 桥与 Wayland surface
   读取 → 核心画像改用静态桩，保留 int 0x80 号 **22** 的 ABI 编号并返回 `-ENOSYS`；
   完整发行版仍走真实探针。
4. **独立核心链接报 `_binary_desktop_bin_*`、`_binary_shell_bin_*` 等未定义**
   → `kernel/syscall/ring3.c` 的内嵌程序表枚举了桌面/终端工具等全部 user blob，
   而核心只保留 `user/init.S` 自检夹具 → 核心画像下不再声明这些 blob、程序表改成
   单个占位项；`user/init.S` 仍单独编译成 `init.bin.o` 供 ring-3 自检使用。
   完整发行版的程序表一项不少。
5. **核心共享代码需要 9 个应用层符号才能链接**（`shell_process_line`、终端几何/输出
   `term_available/term_cols/term_rows/term_putc/term_refresh/log_ring_putc`、
   `console_getc`、命名 Wayland 端点 `wl_named_bind/wl_named_connect`）
   → 新增唯一兼容层 `kernel/core/kcore_compat.c`（只在核心画像编入）：无 shell 返回 -1、
   无渲染器则输出回调为空、无交互输入返回 -1、Wayland 端点返回 `-ENOSYS`。
   这把"内核核心 ↔ 应用层"的接缝变成显式的一个文件，而不是暗中链入整套 GUI。
6. **核心构建找不到 `ap_trampoline.bin.o`**
   → 构建脚本把它生成在临时目录，却又从 `build/kcore/obj` 打包 → 修正为从临时目录
   加入归档；同时核心自检所需的 `init.bin.o` 也随归档产出，核心镜像保持 119 个对象。

## ■ 新增（带验收数字）

- **命名契约**：`include/sutureos/kernel_name.h` 定义 `SUTUREKERNEL_NAME "SutureKernel"`
  与描述宏。**SutureKernel = 内核核心，SutureOS = 参考发行版**；完整 SutureOS 冻结的
  启动呈现不打印新名字，独立核心镜像 banner 打印
  `SutureKernel <版本> - standalone kernel core` 与发行版说明。
- **独立核心构建线** `scripts/build_suturekernel.py`：源集合为 `boot/*.S`、
  `arch/x86_64/*`、`lib/*`、`kernel/{main,mm,interrupts,sched,time,smp,drivers,fs,vfs,pkg,net,security,syscall,rust,core}`
  及 `kernel/ipc/{pipe,fifo,memfd,scm_fd,unix_socket}.c`；编译参数增加
  `-DSUTUREOS_CORE_PROFILE -ffunction-sections -fdata-sections`，链接使用
  `boot/linker.ld --gc-sections`；使用独立 `build/kcore/`，不覆盖 `build/kernel.elf`、
  `build/system_bin/guishell` 或 `build/sutureos.iso`。
  - 产物：`build/kcore/libsuturekernel.a` **4,934,008 B / 119 对象**；
    `build/suturekernel.elf` **2,272,536 B**；`build/suturekernel.iso` **9,678,848 B**
    （Limine BIOS+UEFI 最小 ISO）。
  - 排除：`kernel/gui/*`、`kernel/shell/*`、`kernel/term/*`、`kernel/install/*`、
    `kernel/ipc/wl_server.c`、`kernel/ipc/wl_sock.c`、整个 `rust/suture-gui` 与
    `rust/suture-core`、桌面/终端工具内嵌 user blob；只保留 `user/init.S` 自检夹具。
- **发行层接入示例** `examples/suturekernel-hello/main.c`：实现 `int suturekernel_main(void)`，
  独立编译 `hello_app.o` 后与 `libsuturekernel.a` 链接；示例读取内核
  `moe_pmm_free_count()`、`time_source_now_ns()`、`g_tick_count`，输出
  `evidence: pmm_free_pages=27362 tick=549 ns=7909820600`、
  `adopter init task ran; no GUI or shell linked` 与 `RESULT: PASS`。
- **独立核心验收** `scripts/kcore_acceptance.py`：产物/符号/归档审计 + 真 QEMU 启动，
  **19/19 PASS**。关键结果：核心符号齐（`kernel_main`、`moe_pmm_free_count`、
  `syscall_init` 等）、ELF 中 GUI/Rust-GUI/shell/Wayland/终端符号 0 泄漏、归档排除
  模块 0 混入且 119 对象、`suturekernel_main` 来自归档外 `hello_app.o`、核心 ELF
  2,272,536 B ≤ 完整 7,013,792 B 的一半、banner 显示当前 `0.75.0-alpha`、
  核心模块自检 16/16、调度器创建 init 任务、示例证据来自活内核服务、`RESULT: PASS`、
  无 PANIC、无桌面/shell/Wayland 启动行。
- **文档** `docs/suturekernel.md`：命名契约、两条构建线、核心内含/排除清单、
  `suturekernel_main` 接入示意、真 QEMU 验收命令与已知边界；README 架构与构建命令
  增加 SutureKernel 入口；`docs/kernel-userland-split.md` 的 M4 行登记本版部分进展。
- **版本同步**：`include/sutureos/version.h` MINOR 74→75；GUI About 硬编码
  `SutureOS 0.75.0-alpha` 同步；CHANGELOG 增加 v0.75.0-alpha 条目。

## ■ 验证

- **独立核心验收**（最终 v0.75 构建）：`kcore_acceptance.py` **19/19 PASS**，
  见 `build/kcore-acceptance.log` 与串口 `build/serial_kcore.log`；
  核心模块自检 **16/16**，示例 init 证据 `pmm_free_pages=27362 tick=549 ns=7909820600`。
- **完整发行版构建**：`scripts/build.py` 成功，`kernel.elf` **7,013,792 B**、
  `GUISHELL` **3,516,968 B**；`scripts/build_iso.py` 成功，最终 ISO
  **28,153,856 B**。ISO 内新版本串 `0.75.0-alpha` 命中 **6**、旧串
  `0.74.0-alpha` 命中 **0**。
- **完整发行版真实启动**（外观截图同次 QEMU 串口，`build/serial_desktop_shot.log`）：
  `[stitch] selftests: 16/16 passed` / `all self-tests PASSED`、banner
  `version 0.75.0-alpha`、`[gui-shell] shell: loop started`，无 PANIC。
- **外观基线**：按 v0.75 版本串重生 `docs/baseline/base_gui.png`；随后复跑
  `gui_baseline_shot.py`：动态矩形外差异 **0 像素**（动态矩形内 164 像素为
  uptime/CPU 等活数据，学习到的活数据掩码 200 像素）→ **PASS（desktop unchanged）**。
- **全量 GUI / 存储回归 sweep**：同一最终 ISO 上运行 42 门；**首轮一次连续 36/42 PASS**
  （失败 6 门：wheel 4/9、vsync_present 8/9、menuscroll 4/13、desktop 19/20、
  wl_server 23/28、wl_protocol 5/29；失败门均为 `rc=1` 且未出 PANIC）。
  这 6 门在同一最终 ISO 上**逐门单独重跑全部通过**：desktop **20/20**、wheel **9/9**、
  vsync_present **17/17**、menuscroll **13/13**、wl_server **28/28**、
  wl_protocol **29/29**；未修改代码或断言，首轮失败归因为持续 TCG 跑批下的时序/等待
  不足。**42 门在最终 ISO 上均通过，但不是一次连续全绿**，如实记录。
  首轮通过的 36 门计数：M1-vma 24/24、M1-fb0 21/21、M1-evdev 24/24、M1-elfdisk 22/22、
  M1-sched 16/16、M1-libc 23/23、static 21/21、interactive 13/13、shell 60/60、
  shellbehave 26/26、swap 30/30、damage 28/28、apps_taskbar 9/9、editorlive 19/19、
  menulaunch 10/10、imgbrowse 9/9、calc 28/28、keyowners 13/13、apps_content 23/23、
  appearance_new PASS、appearance_classic PASS、logo 14/14、wl_multi 40/40、
  wl_semantics 38/38、wl_show 9/9、wl_window 11/11、wlprobe 14/14、vgpufb 15/15、
  style 34/34、gui_cjk 4/4、imgview PASS、editor 5/5、unix 18/18、shm 18/18、
  fdpass 21/21、usb_kbd 30/30。
- **安装 / 升级门禁**（同一最终 ISO 串行实测）：
  - 安装 `installer_acceptance.py`：**58/58 PASS**（ISO 内真键盘安装 → 宿主逐字节核对
    `/KERNEL.ELF`、`/GUISHELL`、MBR/Limine/FAT32/账号哈希 → 只从安装盘启动、`su alice`
    成功）。日志 `build/installer-v0.75.log`。
  - 升级 `upgrade_acceptance.py`：**13/13 PASS**（v0.35 安装基线 → 新 ISO 覆盖升级 →
    宿主核对 `/KERNEL.ELF` 7,013,792 B sha256 `76834785fa408e27…` 与构建产物逐字节相同、
    `/GUISHELL` 3,516,968 B 相同、PERSIST 用户标记保留 → 无 ISO 独立启动 banner 为
    `0.75.0-alpha`、无 PANIC）。日志 `build/upgrade-v0.75.log`。
- **核心构建隔离**：独立核心构建不改写 `build/kernel.elf`、
  `build/system_bin/guishell`、`build/sutureos.iso`。

## ■ 产物

- 完整发行镜像：**`sutureos.iso` 28,153,856 B**
  - sha256：`e998370d98d06258cba69bf87b59781b585a7d28b853266c64658548a881451f`
  - 下载直链：https://github.com/Fanqi89/SutureOS/releases/download/v0.75.0-alpha/sutureos.iso
  - 发布页：https://github.com/Fanqi89/SutureOS/releases/tag/v0.75.0-alpha
- 完整内核：`build/kernel.elf` 7,013,792 B，sha256
  `76834785fa408e27ac977bcc178647d48caa88898d3548d6902a951062a35f85`
- ring-3 桌面外壳：`build/system_bin/guishell` 3,516,968 B，sha256
  `dc0f1ef05d6062a5a918d9c6ac1002e98dfdd4dc55cf4bcd2bcbc89674e16274`
- **SutureKernel 独立核心产物**（由 `scripts/build_suturekernel.py` 生成）：
  - `build/suturekernel.elf` 2,272,536 B，sha256
    `3e912569499e58e0e20b4c88e04600bcff18e5c8e47491ac35ddcb205cf109cd`
  - `build/kcore/libsuturekernel.a` 4,934,008 B（119 对象），sha256
    `cc13412e7dc84f9b0d18575be03c16cf1e704dfa34c2e31cdadef49a537767cd`
  - `build/suturekernel.iso` 9,678,848 B（Limine BIOS+UEFI），sha256
    `3389d27d35ddfdc1832bc84c206aab1fde5184fe76f85b5956abb6e4f20166bd`

## ■ 已知限制（如实）

1. **核心仍是单体源码 + 一个核心构建画像**：驱动/文件系统/网络/安全/用户库全部编进核心，
   尚未做 Kconfig 式逐驱动裁剪；可剥离的是 GUI、终端渲染器、内核内 shell/应用、
   Wayland 服务、安装器与 Rust GUI。
2. **核心镜像没有交互式输入、终端渲染器和 shell**：`console_getc()` 返回 -1，
   `term_*` 渲染回调为空；发行层必须提供自己的 init/运行环境（示例只做启动证据与 hlt 循环）。
3. **还不是稳定二进制 ABI / SDK**：当前是"源码级可替换入口 + 静态库链接"；
   M4 的 ABI 冻结、稳定 SDK 与第三方桌面仍待完成，不能宣称第三方二进制程序可直接运行。
4. **安全/用户库仍保留，但依赖 shell 的路径是兼容空实现**：核心不提供完整登录/用户交互，
   也不因此宣称内核安全边界已完整；沿用 SutureOS 的 ring-3/凭据现状。
5. **核心画像的 int 0x80 号 22 GUI 桥接探针返回 `-ENOSYS`**：完整 SutureOS 的 GUI
   仍靠内核内 Wayland server 与该探针工作；核心本身不链接任何 GUI 实现。
6. **完整 SutureOS 的既有边界不变**：ring-3 桌面仍经过渡 GUI 桥接取输入/时间/
   Wayland/电源；QEMU 无真 vblank（`source=none`，沿用 v0.64 结论）；真机未测。

## ■ 里程碑状态

- M1（内核让出资源）：已完成。
- M2（用户态桌面第一帧）：已完成。
- M3（用户态桌面接管 `startgui`）：已完成。
- **内核独立/命名（目标要求）**：本版落地 —— **SutureKernel** 名称与边界契约、
  可剥离核心构建、静态库与发行层 init 示例、真 QEMU 19/19 验收。
- **M4（SDK/ABI 冻结 + 第三方桌面）**：**部分完成**；稳定 ABI / SDK 冻结与第三方桌面
  仍为后续工作。
