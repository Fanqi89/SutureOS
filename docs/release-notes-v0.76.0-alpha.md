# SutureOS v0.76.0-alpha：内核自带终端 + 独立内核版本号（built-in kernel console）

> 系统启动后默认进入 **SutureKernel 自己的内核终端**，终端上方只显示
> SutureKernel 的信息，不再显示 SutureOS 的系统信息、版本号或“输入 startgui 进入
> 桌面”的提示。`startgui` 不再写死：镜像里有 GUI 才成功、没有就报错；另提供
> 跳过终端直接进入桌面的启动项。

## 主题

**内核自带终端。** 完整版与核心版的 init 任务统一为 `suturekernel_console`
（`kernel/core/kconsole.c`）：它拥有 SutureKernel 自己的 flanterm 帧缓冲终端与
CJK 16×16 点阵、行编辑与键盘输入，提供内建内核命令 `help`/`version`/`uptime`/
`freemem`/`clear`/`echo`/`reboot`/`shutdown`。完整版把其余命令行整行交给发行版
shell（`startgui`、文件工具、应用）；核心版没有发行版 shell，`startgui` 等发行版
命令明确报“不可用”。内核拥有独立版本号 `SUTUREKERNEL_VERSION`（唯一来源
`include/sutureos/kernel_name.h`），与发行版 `SUTUREOS_VERSION` 独立。

## ■ 关键修复（现象 → 根因 → 怎么修）

1. **完整版内核终端输入 `startgui` 没有任何输出、桌面不启动**
   → `kc_dispatch()` 在解析命令名时把 `line` 指针一路推进到字符串末尾，之后
   `shell_process_line(line)` 拿到的是空字符串，入口的 `if (!line || !*line) return 0;`
   直接返回、什么都不打印
   → 在 `kc_dispatch` 入口保存原始行指针 `orig = line`，交给发行版 shell 时传
   `orig`；`startgui` 随即正常启动 Rust 桌面（串口出现 `[gui-shell] shell: loop started`）。
2. **`startgui` 的“直接进 GUI”启动项（`cmdline: gui`）不生效**
   → multiboot1 规范里 `mbi+16` 是 NUL 结尾的 cmdline 字符串指针，`mbi+20` 是
   `mods_count` 而不是长度；旧实现把 `mbi+20` 当长度，读到 `len=0` 就提前返回
   → 改为按 NUL 结尾字符串解析（`cmdline='gui'` 命中），真 QEMU 中 `cmdline: gui`
   启动项跳过内核终端、直接创建桌面任务（无 `SutureKernel console` 行，桌面主循环启动）。
3. **完整版内核链接报 `multiple definition of console_getc`**
   → `kernel/core/kconsole.c` 与 `kernel/shell/shell.c` 都定义了 `console_getc`
   → 删掉 `shell.c` 中的旧定义，`shell_run()` 的 idle 循环改用内核控制台提供的
   `console_getc()`（不再检查已无人消费的旧 shell 键盘环）。
4. **无 USB 驱动时终端输入处反复打印枚举放弃日志**
   → `usb_hid_scan()` 放弃枚举时把 `g_port_retry[port]` 重置为 0、`g_port_ccs`
   重新置位，于是每 4 次 idle 扫描都重新枚举并再次打印 “giving up”
   → 保持放弃状态（`g_port_ccs` 仍为 1），直到端口拔插（CCS=0）才重新武装；
   一次性提示只打印一次。
6. **安装完成后设定的密码会被出厂默认值覆盖，重启后登录被拒（`Login incorrect`）**
   → `installer.c` 在第 7 步调 `persist_detect()` 打开持久化镜像时，ramfs `/etc` 仍是出厂种子
   （root/root、user/user），只有 `/mnt/target/etc` 带安装向导设定的密码；同一次会话里 `sync`、
   `shutdown`、退出 GUI 各触发一次 `persist_flush()`，把种子写回 `/SUTUREOS/PERSIST/etc`，
   重启时 `persist_restore()` 先按 PERSIST 播种账户，于是安装时设的密码失效
   → 开镜后立即 `persist_restore()` 把刚写盘的账户读回 ramfs，并重跑 `userdb_init()/sudo_init()`；
   之后任何 flush 对账户文件都是 no-op。

5. **`suturekernel_gui` 调用 `slint_gui_linked` 未声明导致编译失败**
   → 在 `suturekernel_gui` 内补 `extern int slint_gui_linked(void);` 声明。
6. **终端上仍显示 SutureOS 的 ASCII 标识与版本号、以及“输入 startgui”的提示**
   → `kmain.c` 的启动 banner 与 boot log 标题仍打印 SutureOS 名称/版本；`help`
   里也出现 `startgui` 与 SutureOS 字样
   → banner 改为只打印 `SutureKernel <版本>`；boot log 标题改为
   `=== SutureKernel boot log ===`；`help` 的发行版说明改为中性表述（不再点名
   `startgui` 或系统版本）。真 QEMU 串口日志中已无 `SutureOS` 字样。

## ■ 新增（带验收数字）

- **提示符跟随身份**：控制台打印的提示符来自发行版 shell 刷新的 `g_shell.prompt`
  （root 为 `suturekernel# `，`su`/`login` 之后为 `user@suturekernel$ `），
  核心版没有发行版 shell，恒为 `suturekernel# `。
- **内核控制台成为两条构建线的默认入口**：`suturekernel_console` 内建命令
  `help`/`version`/`uptime`/`freemem`/`clear`/`echo`/`reboot`/`shutdown`；提示符
  `suturekernel# `；banner `SutureKernel console - type 'help' for commands` +
  `SutureKernel 0.76.0-alpha`。完整版中其余命令转 `shell_process_line`。
- **`startgui` 不再写死**：`shell_cmd_startgui` 先查 `slint_gui_linked()`，无 GUI 时
  打印 `startgui: this image has no GUI (Rust desktop not linked)` 并返回 -1；
  核心版在 `kc_dispatch` 的 `kc_distro_only` 列表里直接报
  `SutureKernel: 'startgui' is not available: this is the SutureKernel core image`。
- **直接进 GUI 的启动项**：`boot/limine.conf` 与安装器模板 `k_limine_conf` 新增
  `/SutureOS (direct GUI)`（`cmdline: gui`）；`kmain.c` 的
  `suture_boot_mode_gui()` 识别 `gui` 或 `suturekernel.gui=1`，命中则创建
  `suturekernel_gui` 任务直接进入桌面；核心版没有该分支。
- **独立内核版本号**：`include/sutureos/kernel_name.h` 增加
  `SUTUREKERNEL_VERSION_{MAJOR,MINOR,PATCH}`、`SUTUREKERNEL_VERSION`、
  `SUTUREKERNEL_BANNER`；当前 `SutureKernel 0.76.0-alpha`。
- **资源上限扩大**：PMM 管理上限 128 MiB → **1024 MiB**；内核堆 8 MiB →
  **32 MiB**（`KERNEL_HEAP_PAGES 8192`，启动日志 `heap 32 MiB`）。
- **核心验收重写** `scripts/kcore_acceptance.py`（**26/26 PASS**）：核心 ELF/归档
  含内核终端与控制台符号与对象（`kconsole.c.o`、`term.c.o`、`cjk16.c.o`、
  `log_ring.c.o`、`flanterm`），不含 GUI/发行版 shell/安装器/Wayland/Logo/Rust GUI；
  真 QEMU 启动默认进入内核控制台、banner 仅 `SutureKernel 0.76.0-alpha`、无
  `type 'startgui'` 提示、16/16 自检、`help`/`version`/`freemem` 有响应、
  `startgui` 报告不可用且未启动桌面。
- **反向测试** `scripts/kcore_reverse_test.py`（**15/15 PASS**）：完整版
  `kernel.elf` 交给核心符号审计必被拒（命中 16 个 GUI/shell/Wayland 符号）；
  把真实的被排除对象（`shell.c.o`、`gui.c.o`、`wl_server.c.o`、`slint_bridge.c.o`）
  注入核心归档副本，成员审计必须判 FAIL；未污染的核心产物作为对照 PASS。
- **核心镜像大小**：`build/suturekernel.elf` 2,657,808 B、归档 126 对象
  5,428,636 B、`build/suturekernel.iso` 10,063,872 B（核心仍不超过完整版的一半）。

- **启动后另开一屏**：启动日志结束后控制台先 `term_clear_full()` 清屏，再显示
  banner 与提示符，不再和最后一行日志挤在同一屏。
- **已安装系统需要登录，ISO 免登录**：从硬盘（`/SUTUREOS/INSTALLED`）启动时
  控制台先显示 `SutureKernel login:` / `Password:`，凭安装向导设置的用户名与
  密码登录后才进入 shell（`sutureboot_set_installed(1)` + `login_authenticate` /
  `login_switch`）；ISO 安装镜像没有该标记，直接进 shell。
- **USB 按键静默**：`[usb-hid] key down=... ascii=... mods=...` 调试日志默认不编译
  （仅 `USB_HID_KEY_LOGS` 调试构建才打印），按键不再在终端刷屏。

- **安装向导新增「是否安装额外功能与 GUI 界面」**：安装时回答 `N` 得到纯终端
  SutureKernel 系统（不复制 `/GUISHELL`、limine.conf 没有 direct GUI 条目、
  `INSTALLED` 标记写 `gui=no`），`startgui` 明确报「this installed system was
  set up without the GUI」并拒绝启动桌面；默认 `Y` 仍是完整 SutureOS。
  `scripts/nogui_install_acceptance.py` **15/15 PASS** 验证选择 N 的整条链路。
- **ISO 与已安装系统的启动区别**：ISO 安装镜像免登录直接进 shell；安装到硬盘
  后（limine.conf 的 `installed` 标记）启动先要求 `SutureKernel login:` /
  `Password:`。`installer_acceptance.py` **60/60 PASS**（含硬盘启动的 root
  登录、`login alice` 用安装密码验证哈希）。

## ■ 验证

- `py -3 scripts/build.py` → `build/kernel.elf` 7,031,672 B；`scripts/build_iso.py`
  → `build/sutureos.iso` 28,190,720 B（sha256 见下方产物）。
- `py -3 scripts/kcore_acceptance.py` **26/26 PASS**。
- `py -3 scripts/kcore_reverse_test.py` **15/15 PASS**。
- 真 QEMU（完整版）：默认进入 `suturekernel#`；`help`/`version` 有输出；
  `startgui` 启动桌面；串口无 `SutureOS` 字样；`cmdline: gui` 启动项跳过终端直接进桌面。
- GUI 外观门禁：`docs/baseline/base_gui.png` 已重生，动态矩形外 **0 像素**。
- 完整版 GUI sweep 结果见发布页正文（同一最终 ISO）。

## ■ 产物

- ISO 文件名：`sutureos.iso`，28190720 B
- sha256：`70fe5144e314307e244ce221965112702f580931181264fc5d277a422fa8b9bb`
- 下载直链：`https://github.com/Fanqi89/SutureOS/releases/download/v0.76.0-alpha/sutureos.iso`
- 发布页：`https://github.com/Fanqi89/SutureOS/releases/tag/v0.76.0-alpha`

## ■ 已知限制

- 内核控制台的行编辑只支持可打印 ASCII、Backspace、Enter、Ctrl+C、Ctrl+L；
  不支持方向键历史、Ctrl+U/W、Tab 补全。
- 核心镜像没有桌面、没有发行版 shell、没有用户态应用；发行版命令（`startgui`
  等）在核心版只报告不可用。
- “直接进 GUI”启动项（`cmdline: gui`）在核心镜像没有效果（没有 GUI 可进）。
- 内核版本与发行版版本当前同为 `0.76.0-alpha`，两者独立递增但本版同步。
- 反向测试的注入对象来自完整版 `build/obj/`（`shell.c.o`、`gui.c.o`、
  `wl_server.c.o`、`slint_bridge.c.o`），归档副本写在 `build/kcore-reverse/`，
  不修改原始核心归档。
