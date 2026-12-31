# Changelog

All notable changes to SutureOS are documented here.
The version numbers follow [Semantic Versioning 2.0.0](https://semver.org/) and
every release is cut as an annotated git tag `v<version>` whose message also
describes the release. Tags are never moved or deleted, so all versions coexist
in the repository.

## [Unreleased]

## [v0.77.0-alpha] — 2027-01-01

发布正文见 `docs/release-notes-v0.77.0-alpha.md`。**终端配色与提示符**：纯终端与桌面终端共用一套配色 —— 提示符亮绿 `0x33FF66`、用户输入白、命令输出蓝 `0x5B8CFF`、报错红 `0xFF4D4F`、上方系统信息亮青 `0x2DE2FF`（`include/sutureos/term_theme.h`，flanterm 走 SGR `38;2` truecolor，串口日志仍是纯文本）。提示符统一为 `用户名@主机名:当前目录$`（root 为 `#`，home 显示 `~`），由 `shell_format_prompt()` 唯一生成：ISO 安装镜像 `user@suturekernel:~$ `，已安装系统 `fanqi@suturekernel:~$ ` / `root@suturekernel:~# `，桌面终端主机名 `suture`（`user@suture:~$ `）。`cd` 即时刷新提示符，`su`/`login` 切到新身份的 home；shell 输出按行分类着色（零失败摘要与 `PASS` 行豁免，`cat`/`hexdump`/`grep` 的数据不参与分类）；CJK 覆盖层记住每条字形的颜色，滚动重绘不回退成白色。

**桌面终端应用（原本没有）**：`kernel/shell/guiterm.c` + int 0x80 新号 29..33 + `rust/suture-gui` 新增窗口槽 6「终端」（560×400 @ 232,132，accent `0x36d399`，默认关闭）。开始菜单第 7 行「终端」打开、图标 `>_` 字形、`KEY_OWNERS` 第 5 项（`key owners=5 mask=124`）。命令经 `suturekernel_exec_line()` 在系统 shell 同一会话里执行，控制台捕获钩子按「行 + 颜色」回传（单命令最多 48 行 × 140 B），窗口 120 行回滚；走白名单（文件工具 + 系统信息类），其余红字拒绝并提示改用系统控制台，串口审计 `[gui-term] exec <cmd> rc=N lines=M`。开始菜单注册表 7→8 行（6 窗口 + 终端 + 退出到终端），可视 6 行 324 px 不变。

验收：新增 `scripts/terminal_theme_acceptance.py` **27/27 PASS**（纯终端与桌面终端逐色数像素）；`gui_menu_scroll_acceptance.py` 17/17、`gui_keyowners_acceptance.py` 15/15、`gui_wheel_acceptance.py` 9/9 跟上第 7 行；GUI 外观基线 `docs/baseline/base_gui.png` 已重生（动态矩形外 0 像素）；约 50 个既有脚本的提示符等待串更新为新格式与 `\$` 转义。

## [v0.76.0-alpha] — 2026-12-31

发布正文见 `docs/release-notes-v0.76.0-alpha.md`。**内核自带终端 + 独立内核版本号**：完整版与核心版默认都进入 SutureKernel 内核终端（`suturekernel_console`），终端上只显示 SutureKernel 的名称/版本，不显示 SutureOS 的系统信息、版本号或“输入 startgui 进入桌面”的提示。内建命令 `help`/`version`/`uptime`/`freemem`/`clear`/`echo`/`reboot`/`shutdown`；完整版把其余命令交给发行版 shell，核心版对 `startgui` 等发行版命令明确报不可用。`startgui` 不再写死：镜像链接了 GUI 就成功，没有就报错；`boot/limine.conf` 与安装器模板新增 `/SutureOS (direct GUI)`（`cmdline: gui`）跳过终端直接进桌面。独立内核版本号在 `include/sutureos/kernel_name.h`；PMM 管理上限 128 MiB → 1 GiB、内核堆 8 MiB → 32 MiB；修复无 USB 驱动时终端反复打印枚举放弃日志（保持放弃状态直到拔插）。新增核心验收 `kcore_acceptance.py`（26 项）与反向测试 `kcore_reverse_test.py`（15 项）。**启动后另开一个界面**：启动日志跑完后 `term_clear_full()` 清屏，再显示 SutureKernel banner 与提示符；**已安装系统需要登录**：从硬盘（`/SUTUREOS/INSTALLED`）启动时内核控制台先出 `SutureKernel login:` 与 `Password:`，凭安装向导设置的用户名与密码登录后才给 shell；**ISO 安装镜像免登录**直接进 shell；**USB 按键不再刷屏**：`[usb-hid] key ...` 调试日志默认不编译（仅 `USB_HID_KEY_LOGS` 调试构建才打印）。

另外两项：**安装向导可只装终端**：创建完账户后询问 `Install extra features and the GUI desktop? [Y/n]: `（默认 Y），选 N 时不复制 `/GUISHELL`、写不带 direct-GUI 条目的 `limine.conf`，`/SUTUREOS/INSTALLED` 多一行 `gui=no`，之后 `startgui` 如实报 "this installed system was set up without the GUI (terminal-only install)"；**epoll 超时回归修复**：`syscall_ext.c` 的 `epoll_wait` 超时循环与 `clock_nanosleep` 的 `TIMER_ABSTIME` 分支都把内核栈上的 timespec 传给 `SYS_NANOSLEEP`，被 EL0 用户指针校验拒掉（串口 60 条 `[el0] bad ptr ... len=16`），60 ms 超时实际 43 ms 就结束（`musltest` 失败）→ 改为在内核单调时钟上直接等死线（`syscalls2_now_ns()`），libc 验收回到 23/23。

再一项（安装流程的真缺陷）：**安装完成后设定的密码会被出厂默认值覆盖** —— `installer.c` 在装完后调 `persist_detect()` 打开持久化镜像，但此刻 ramfs `/etc` 仍是出厂种子（root/root、user/user），只有 `/mnt/target/etc` 带用户设定的密码；随后同一次会话里的 `sync` / `shutdown` / 退出 GUI 各触发一次 `persist_flush()`，把种子写回 `/SUTUREOS/PERSIST/etc`，重启后登录门按 PERSIST 校验，用户设定的密码被拒（`Login incorrect`）。修法：开镜后立即 `persist_restore()` 把刚写盘的账户读回 ramfs 并重跑 `userdb_init()/sudo_init()`，之后任何 flush 对账户文件都是 no-op。

## [v0.75.0-alpha] — 2026-12-30

发布正文见 `docs/release-notes-v0.75.0-alpha.md`。**内核核心独立出来：SutureKernel（可抛离 GUI、终端 shell、内核内应用、Wayland 服务与 Rust GUI 单独构建）**：`scripts/build_suturekernel.py` 产出 2.27 MB 的 `build/suturekernel.elf`、`build/kcore/libsuturekernel.a`（119 个对象）与可启动的 `build/suturekernel.iso`；独立 init 任务 `examples/suturekernel-hello/main.c`（`suturekernel_main`）从静态库外链接，真 QEMU 启动到 `SutureKernel` banner、16/16 自检与 `RESULT: PASS`，无 GUI/shell/Wayland 行。完整 SutureOS 仍是参考发行版，源码路径不变（仅在 `SUTUREOS_CORE_PROFILE` 下走核心分支）。

## [v0.74.0-alpha] — 2026-12-30

发布正文见 `docs/release-notes-v0.74.0-alpha.md`。**M3 完成：ring-3 Rust 桌面外壳接管 `startgui`/`guishell`**：同一份 `rust/suture-gui` 链接为系统卷上的 `/GUISHELL`（3.5 MB ELF，30.4 MB `.bss`），经 int 0x80 号 22 的 GUI 桥接探针取输入/时间/Wayland/电源，内核终端与外观不变；用户映像窗口扩大到 64 MiB（`USER_DATA_MAX=USER_HEAP_START=0x44000000`），修复盘上 ELF 页数计算（结束 VA 当页数）、单 RWE 段共享页权限合并、`el0_str_ok` 页表兜底；ISO/测试盘/install/upgrade 携带 `/GUISHELL`，缺 ELF 时回退内核 runner。详见 `docs/ring3-desktop.md`。

## [v0.72.0-alpha] — 2026-12-10

发布正文见 `docs/release-notes-v0.72.0-alpha.md`。**设置变真应用 + 第三种风格 + 切换只改 GUI（壁纸不动、不再卡 2–4 秒）+ 任务栏点击=最小化/弹回 + 亚克力透视下层窗口 + 实机 USB 键盘（新增 xHCI）**。

### 用户报的四个缺陷（现象 → 根因 → 修法）

1. **切风格时背景也跟着变**：`build_caches()` 里有按风格分支的壁纸绘制（flat 刷纯色 `0x0e1726`），
   所以换风格就换背景。壁纸改为**与风格无关**（只在开机/换壁纸时构建），flat/contrast 用不透明面板
   盖在上面。门禁逐像素证明三种风格下壁纸差 **0.00**。
2. **切风格卡 2–4 秒**：`set_style()` 每次调 `build_caches()` 重画 1024×768 壁纸 + 256×192 box-blur。
   删掉这次重建，改为**只重绘风格拥有的区域**（可见窗口含阴影边距 + 任务栏 + 两个弹出层），
   日志 `style switch N scheduled damage repaint ms=0 (no cache rebuild)` / `style repaint: N damage rects`。
3. **点任务栏上正在运行的应用会放大/缩小**：窗口按钮的**双击**分支调了 `request_maximize`。
   双击最大化整个删除：单击=已聚焦则最小化、否则弹回并聚焦；最大化仍走标题栏中间控件与右键菜单。
4. **亚克力只看得到桌面背景**：磨砂源只是**壁纸**的模糊镜像。新增窗口栈感知 backdrop：
   `WALL_SHARP`（锐利降采样）/ `BD_SHARP`（按下层窗口 z 序从层缓存降采样贴入）/ `SMALL`（局部模糊结果），
   `backdrop_key` 只含与自身相交的下层窗口；拖动走"仅壁纸"轻量路径，松手后完整重算。
5. **实机 USB 键盘完全无输入**：内核只有 EHCI（USB2），现代实机基本只有 xHCI（USB3），
   且 GUI 只读 PS/2。新增 `kernel/drivers/usb_xhci.c`（HCRST / 命令环 / 事件环 / ERST / DCBAA /
   interrupter / Enable Slot / 端口复位 / Address Device 两趟 / Configure Endpoint / boot HID 轮询），
   并把 EHCI+xHCI 的 HID 报告统一翻成 PS/2 set-1 扫描码注入
   （`mbos_kbd_inject_scancode` / `mbos_mouse_inject_report`，鼠标复用 16 项边沿队列），
   PS/2 原路径一行未改 → shell / GUI / `wl_keyboard` / `wl_pointer` 全部自动拿到 USB 输入。
6. **高对比风格第一版面板半透明**：`round_rect()` 在 `r = 0` 时把每像素覆盖率夹到 0.5
   （到夹取中心距离恒 0），"不透明黑"实际只有 50% 黑。直角面板改整数 `rect_fill` + 3 px 白边。

### 新增

- **系统设置变真应用**：四页签（账户 / 外观 / 系统 / 关于）+ 滚轮滚动 + 开关行；账户页读真实
  `login_current_user()/login_current_uid()`，系统页显示版本 / 分辨率 / 运行时间 / 应用数。
  绘制与命中测试共用同一套布局常量（v0.71 的两处各算一套就是那次的 bug）。
- **第三种风格 高对比 Contrast**：纯黑面板、3 px 白边、直角、白字；`SHELL.CFG` 新增 `style=contrast`；
  风格行按 玻璃→扁平→高对比→玻璃 循环。
- **图标随风格变**：玻璃=伪 3D 玻璃盘（投影 + 纵向面渐变 + 顶部高光带 + 底部压暗 + 1 px 内高光 + 白字形）；
  扁平/高对比=平板 + 白字形（高对比再加白色外轮廓）。全部整数运算（无 SSE 目标禁 f32）。
- **壁纸机制（图片）**：设置 → 外观 → 背景壁纸，内置渐变 ↔ `/mnt/fat/WALL.BMP`
  （未压缩 BIFF BMP 24/32bpp、边长 ≤4096、最近邻缩放到 1024×768）；缺失或格式不对时如实报告并保留内置壁纸。
  **默认图片仍未选定**，出厂默认是内置渐变。
- **动画开关**：关闭后不再绘制打开/最小化/菜单的淡入淡出叠层（动作照常执行）。
- **xHCI 主机控制器** + USB 输入进 GUI（两个 GUI 帧循环每帧 `usb_input_idle()`）。

### 验证

- 冒烟 `build/smoke72.py` **24/24**：任务栏最小化/弹回且从不 maximize、亚克力重叠区像素差 86–142、
  三种风格壁纸逐像素差 0.00 且窗口区域变化、切换从不 rebuild 缓存、四页签可点、无 PANIC。
- USB：`usb_keyboard_acceptance.py` **30/30**；`-machine pc,i8042=off`（USB 为唯一输入源）下仍能打字与移动指针。
- 回归：`usb_hid 14/14`、EHCI 存储 `7/7`（整盘 CRC 未变）、PS/2 编辑器 `5/5`、`apps_taskbar 9/9`、`gui_keyowners 13/13`。
- GUI 全量 `gui_sweep.py`：见发布正文（同一份 ISO 连续全量）。

### 已知限制

- xHCI 只在 QEMU 验证，**实机未测**（原始缺陷来自真机，仍需一次真机复测）；QEMU 的 usb-kbd 挂在 USB2 口，
  SuperSpeed 路径未实测；仅 boot HID；xHCI 无大容量存储 / hub / 中断投递；USB 键盘按住无自动重复。
- 图片壁纸只接受 BMP 24/32bpp 未压缩，固定缩放到 1024×768（不裁剪）；默认图片未选定。
- 亚克力 backdrop 只看与该窗口相交的下层窗口；拖动期间按壁纸锚点采样（松手校准）；
  最大化过渡期间的下层窗口不参与采样。
- 高对比风格无阴影/模糊（风格定义）；三种风格固定色板；动画开关只在本次会话生效；设置页暂无键盘导航。
- 全部验证在 QEMU 11.1 + TCG，真机未测。



（下一批 GUI / 系统改动记在这里。）

## [v0.71.0-alpha] — 2026-11-26

发布正文见 `docs/release-notes-v0.71.0-alpha.md`。**外观风格可切换**：系统设置 → 外观风格，
点一下在「玻璃 · Fluent」（默认）与「扁平 · Flat」（ConlyesOS 作者的扁平语言）之间来回切，
选择写进 `/mnt/fat/SHELL.CFG`，重启后保留。

### 两种风格 + 可交互的设置面板（v0.71）

- `shell.rs` 新增 `STYLE_GLASS`（0，默认）与 `STYLE_FLAT`（1）+ 作者色板
  （`FLAT_WALL/PANEL/TITLE/BAR/MENU/LINE/HOVER/PRESS/TEXT`）；壁纸、窗口本体、标题条、
  任务栏、开始菜单、右键菜单各有一条扁平绘制分支，玻璃路径一行未动。
- 设置窗口第二行改为 `外观风格`，值显示当前风格；`apps::settings_row_at()` 用与
  `settings_body` 同一套布局常量（`TITLE_H+20` / 52 / 62）把点击映射成行号，shell 收到后
  `set_style()` 切换。
- 持久化：`SHELL.CFG` 变成两行（`pinned=…` + `style=flat|glass`），启动时读入并重建壁纸缓存；
  日志 `shell cfg loaded: pinned=4 style=1` / `shell cfg saved: pinned=4 style=1`。
- 一致性：风格进入窗口层缓存键，切换时 `build_caches()` 重建壁纸/磨砂源并强制整屏帧。

### 三个真实 bug（本批自己写出来又修掉的）

1. 扁平窗口只剩标题栏：`draw_window` 的内容绘制在玻璃路径末尾，扁平分支 `return` 太早 →
   `apps::draw_body` 没被调用。修法：扁平分支末尾补同一调用，门禁加"扁平窗体仍有正文内容"
   的亮像素计数断言。
2. 设置行被"输入: 键入文本"横条压住：`draw_focus_line` 画在 `w.y+TITLE_H+104`，正好落在新的
   外观风格行上。修法：系统设置不再画输入条（点击驱动，不是文本框）。
3. 切换后行值仍是旧文案 / 壁纸仍是旧缓存：`settings_set_style()` 只在帧首调用，而配置在同帧稍后
   才读进 Shell；壁纸缓存是开机建一次。修法：读配置后与切换时都同步文案并失效该窗口层；
   `set_style()` 里重建缓存。

### 门禁

- 新增 `scripts/gui_style_switch_acceptance.py` **14/14**：默认玻璃（壁纸渐变通道差 >12）→
  点击切扁平（`style: flat` + `pinned=4 style=1` + 壁纸纯色差 ≤3 + 标题条/任务栏取到扁平色板
  精确色值 + 正文仍绘制）→ 再点回玻璃（渐变回来）→ 同一块盘重启断言 `style=1` 且桌面直接扁平。
  取样用"连续两次 screendump 逐字节相同"的稳定帧，避免切换重建帧被拍成半成品。

**最终验收（同一份 ISO、一次连续 `scripts/gui_sweep.py` 全量 35 门全绿）**：静态 21/21、交互 13/13、
外壳 55/55、外壳行为 26/26、交换链 30/30、合成器 28/28、C 桌面任务栏 9/9、编辑器 19/19、开始菜单 10/10、
图片浏览 9/9、计算器 28/28、滚轮 9/9、vsync 17/17、键盘归属 13/13、菜单滚动 13/13、桌面 20/20、
应用内容 23/23、两套外观 0 像素、Logo 14/14、wl_server 28/28、wl_protocol 29/29、wl_multi 40/40、
wl_semantics 38/38、wl_show 9/9、wl 窗口 11/11、wlprobe 14/14、virtio-gpu 帧缓冲 15/15、
**外观风格切换 14/14（新）**、GUI 中文 4/4、图片查看器 PASS、C 编辑器 5/5、unix 18/18、shm 18/18、
fdpass 21/21；开机自检 16/16；符号扫描 1464 全局 / 0 冲突（145 对象）；
`kernel.elf` 6,638,032 B、`sutureos.iso` 23,885,824 B（sha256 `0b5bafe7cb4913f238ad10af9c39886e980fbf8e25e770795e362ea5f1062f20`）。

**两个门禁的真问题（本轮抓到的）**：①`gui_baseline_shot.py` 用上一轮残留的测试卷截图，风格门禁把
`style=flat` 持久化后又重生成基线 → 基线变成扁平桌面，之后所有外观比较差 759k 像素；现在截图前先重建
夹具。②独立跑门禁（不经 sweep）也会继承残留测试卷，`build/run_gate.py` 现在每次尝试前重建夹具。

## [v0.70.0-alpha] — 2026-11-25

发布正文见 `docs/release-notes-v0.70.0-alpha.md`。**外部贡献合并版**：ConlyesOS 作者把
virtio-gpu 的帧缓冲模式移植过来并重绘了六个应用图标；桌面外壳风格按用户选择保持
圆角 + 轻亚克力 + Fluent 不变。

### virtio-gpu 帧缓冲模式（v0.70，外部贡献）

- 固件没给线性帧缓冲时（`-vga none -device virtio-gpu-pci`），驱动用 virtio-gpu 2D
  resource 当系统 framebuffer：8 MiB 静态 `.bss` backing（恒等映射）、
  `GET_DISPLAY_INFO → RESOURCE_CREATE_2D → ATTACH_BACKING → SET_SCANOUT(0) →
  TRANSFER_TO_HOST_2D + RESOURCE_FLUSH`；fbcon / flanterm / C 桌面 / Rust 外壳照旧绘制。
- present 模型：`virtio_gpu_fb_present/present_rect/mark_dirty/service`，ISR 只标 dirty
  （命令队列永不从中断里发），`vgpu_trylock()` 忙时跳过一帧而不是死等。
- 钩子：`kmain`（无 GOP 时 boot 入口）、`fbcon_init/fbcon_timer_tick`、`term_clear`、
  `console_putc`、`gui_render`（按 dirty 面积 present）、`slint_bridge` 三个 runner、
  `wl_view` show。
- **v0.70.1 修正（我们自己发现的真 bug）**：QEMU 11.1 的 `virtio-gpu-pci` 上报
  **1280x800**，而整套渲染器按 **1024x768** 设计（Rust 外壳直接索引固定 1024x768 缓冲）
  → 直接采用上报尺寸会让 `startgui` 崩溃（`[gui-slint] PANIC in Rust GUI`）。现在驱动把
  扫描输出夹到 1024x768（日志 `[vgpu] display 1280x800 -> framebuffer 1024x768`），三个
  Rust runner 也把 viewport 夹到 1024x768。
- 新门禁 `scripts/gui_virtio_gpu_fb_acceptance.py` **15/15**：无 GOP 启动 → `[vgpu]
  framebuffer ready … bpp=32` → `[init] fbcon initialized (virtio-gpu scanout)` → 截图尺寸
  与上报一致 + banner 像素 → `startgui` 桌面落在同一 scanout（非黑屏、多色）→ ESC 回终端；
  再加一个 `-vga std` 对照启动，断言**一行 `[vgpu]`/`[vga2d]` 都没有**（冻结启动呈现不变）。

### 图标重绘（v0.70，外部贡献）

- `rust/suture-gui/src/shell.rs::draw_app_icon` 换成作者的扁平图标：纯色 accent 圆角底板
  + 白色几何字形（设置=双滑杆、任务管理器=递增柱、图片=框+太阳+地平线、编辑器=四行文档、
  Wayland=表面+指针、计算器==号+键盘点）；16 px 标题栏另有一套紧凑字形。
- 开始菜单 / 任务栏固定按钮 / 窗口标题栏三处同时生效；`apps.rs` 的版本串同步到 0.70。
- 外观基线重生（动态矩形外 0 像素）；`desktop_acceptance.py` 里「伪 3D 图标（顶部高光、
  底部压暗）」的两条断言按新规格重写为「平板不假打光（|top-bottom| ≤ 8）」+「白字形仍存在」
  （20/20），而不是删掉检查。

### 未合入：作者同棵树里的扁平化桌面

作者还顺手把桌面改成扁平设计（纯色壁纸、不透明窗面、去亚克力/阴影/渐变/伪 3D、任务栏与
菜单重绘，并写了 `docs/gui-visual-spec.md` 的 v0.70 规范）。**按用户选择不并入**：`FLAT_*`
色板与扁平 chrome 没有进入本项目，`draw_app_icon` 只借字形。

### 来源与作者（第三方组件出处规范）

- `docs/provenance.md`（v0.70 条目，列出合入/未合入范围）、`THIRD_PARTY_LICENSES.md` §21、
  `docs/licensing-audit.md` §6、`docs/virtio-gpu.md` 末尾「来源与作者」表、
  `kernel/drivers/virtio_gpu.c` 文件头注释 —— 五处登记。
- 交付物**没有许可声明**：按「作者授权使用、条款待书面确认」记录，不得声称已获得宽松许可。
- 比对方式：87 个差异文件逐字节 + 去行尾/空白的语义比对，除 virtio-gpu / present 钩子 /
  图标 / 文档外没有其它实质改动；交付树的 `sutureos.img`（作者测试镜像）未入库。

[//]: # (v070-sweep-line)

## [v0.69.0-alpha] — 2026-11-22

发布正文见 `docs/release-notes-v0.69.0-alpha.md`。任务栏从"能点"变成"能管"：右键菜单、
固定/取消固定实时生效、固定列表写进 FAT32 卷并在下次开机读回。

### 任务栏右键菜单（v0.69）

- 右键窗口按钮弹 3–4 行（最大化/还原、最小化、关闭、固定到任务栏），右键固定图标弹 2 行
  （打开、取消固定）；左键点行执行，点别处/再次右键关闭。
- 几何与门禁共用一套公式：宽 138、行高 30、内边距 4、永远弹在任务栏上方（clamp 到屏内）。
- 日志 `ctx menu open window|pin`、`ctx act maximize|minimize|close|pin|unpin|open`。
- 内核点击队列本来就带按钮号（0=左 1=右 2=中），外壳此前忽略 `click_btn`；v0.69 起参与命中
  判定（参数名从 `_click_btn` 改为 `click_btn`）。

### 固定 / 取消固定 + 持久化（v0.69）

- `Shell.pinned` 从编译期常量 `[0,1,5,3]` 改为运行时数组（`PIN_MAX=8`），`wb_x0(sh)` 按当前
  固定数量算窗口按钮起点：4 个固定 = 250，删掉一个 = 202（固定区真的让出空间）。
- 每次变更写 `/mnt/fat/SHELL.CFG`（`pinned=0,1,5\n`），启动时 `taskbar_load()` 读回并打
  `taskbar pinned loaded N item(s) from SHELL.CFG`；文件缺失/为空时退回默认列表并如实打日志。
- 门禁从 16 项扩到 **26 项**，新增的两条硬证据：宿主独立解析 FAT32 镜像逐字节断言
  `SHELL.CFG` 内容；**同一块盘第二次开机**断言 banner 变成 `3 pinned buttons … window buttons
  from x=202`。
- 菜单/固定布局改动都可能改到任意像素 → 这些帧强制整屏重绘（与 v0.68 松手帧同一决策），
  合成器 oracle 保持 0 mismatch。

### 工程记录

- 外观基线因 About 版本串（0.68→0.69）重生；重生前 22 px 越界差异全部就是这个版本数字。
- 本轮首次 sweep 出现 3 个失败（swap 29/30、appearance_new、wl_server 23/28）：appearance 是
  版本串（已重生基线），swap 与 wl_server 是并行负载下的已知 flake，单独重跑分别 30/30、28/28。

**最终验收（同一份 ISO、一次连续 `scripts/gui_sweep.py` 全量 33 门全绿）**：静态 21/21、交互 13/13、
外壳 55/55、**外壳行为 26/26（含右键菜单与固定持久化）**、交换链 30/30、合成器 28/28、C 桌面任务栏 9/9、
编辑器 19/19、开始菜单 10/10、图片浏览 9/9、计算器 28/28、滚轮 9/9、vsync 探测 17/17、键盘归属 13/13、
菜单滚动 13/13、桌面 19/19、应用内容 23/23、两套外观 0 像素、Logo 14/14、wl_server 28/28、
wl_protocol 29/29、wl_multi 40/40、wl_semantics 38/38、wl_show 9/9、wl 窗口 11/11、wlprobe 14/14、
GUI 中文 4/4、图片查看器 PASS、C 编辑器 5/5、unix 18/18、shm 18/18、fdpass 21/21；
开机自检 16/16；符号扫描 1453 全局 / 0 冲突（145 对象）；`kernel.elf` 6,627,376 B、
`sutureos.iso` 23,865,344 B（sha256 `649f406b0ab0984901010a11dac9abc911475a5bfde26d6ade61a8b0e4ef3701`）。

**顺带修掉一个"假失败"来源**：某门超时退出时把 QEMU 留在后台（僵尸 VM 占满一颗核），下一门就会莫名其妙
塌成 `2/29`；`gui_sweep.py` 现在每门结束后按 pid 清理"本门新起的 QEMU"（只杀自己这一门 spawn 的，
不碰别人的 VM），清理后连续全量一次 33/33。

## [v0.68.0-alpha] — 2026-11-22

发布正文见 `docs/release-notes-v0.68.0-alpha.md`。三条来自真实使用的反馈：拖动时亚克力实时跟随、
放大/还原动画六个窗口一致、任务栏补成完整形态——顺带挖出「窗口 5 最小化根本不生效」的老 bug。

### 拖动：实时亚克力（v0.68）

- **现象**：拖动系统设置/任务管理器/图片查看器时磨砂背景被冻住，松手才刷新。
- **根因**：窗口层按固定锚点 `ax/ay` 渲染一次后到处 blit（v0.51/v0.52 为省重栅格化），拖动中锚点
  不动 → 玻璃始终显示"家"位置下方的壁纸。
- **修法**：拖动分支每移动帧把 `ax/ay` 重锚到当前位置并让该层失效（`WIN_KEY[bidx]=i32::MIN`），
  磨砂逐帧重采样壁纸；日志 `drag: live acrylic`。门禁比对两张拖动中途截图里**同一窗口相对位置**的
  玻璃像素（3/5 取样区域随壁纸变化）。实测拖动重绘 0–5 ticks/帧，局部呈现未退化。

### 放大/还原：一条动画路径（v0.68）

- **现象**：启动即开的三个窗口放大动画与菜单里新开的三个不一样。
- **根因**：过渡走 `composite_scaled`，把"家锚点缓存层"采样到插值矩形——依赖缓存层是否存在且尺寸
  匹配，各窗口缓存状态不同，同一条代码呈现三种效果。
- **修法**：过渡阶段直接按插值矩形渲染窗口本体（`draw_window(&tmp, true)`），六窗口同一路径；每帧
  打 `scale rect idx=N x,y w,h`。实测窗口 5 宽度 `496→672→848→1024`、窗口 0 `578→727→875→1024`
  （同一 1/4 步进律），还原对称。

### 任务栏：补成完整形态（v0.68，含一个真 bug）

- **真 bug**：`if sh.act_frames == 0 && idx >= 0 && idx < 5`——`< 5` 是 5 窗口时代的字面量残留，
  延迟执行的关闭/最小化**对窗口 5 从不生效**（淡出一下又回来、焦点不走）。改成 `idx < WINS as i32`
  后 `anim minimize 5` → `minimize 5` → `anim done 1 5` → `restore focus 5` 全部出现。
- **固定应用区**：`PINNED = [0,1,5,3]`（系统设置/任务管理器/计算器/文本编辑器），复用 `draw_app_icon`
  的伪 3D 字形；只在应用未打开时出现（打开后由窗口按钮代表），悬停用**负 hover id**（不新增 damage
  状态），点击 = `launch_window`（日志 `pin launch <slot> <pin>`）。
- **布局**：`[开始 8..42] [固定应用 50..242] [窗口按钮 250..] [时钟]`，启动日志
  `[gui-shell] taskbar: 4 pinned buttons from x=50, window buttons from x=250`。
- 老门禁跟布局改：`slint_gui_shell_acceptance.py` 的 `WB0/WB1` 118/222→250/354，第三枚按钮坐标按
  `WB0` 计算（55/55 仍全过）；`apps_taskbar` 9/9、`menulaunch` 10/10；外观基线重生（0 像素越界）。
- 新门禁 `scripts/gui_shell_behave_acceptance.py` **16/16**。

**最终验收（同一份 ISO，一次连续 `scripts/gui_sweep.py` 全量 33 门全绿）**：静态 21/21、交互 13/13、
外壳 55/55、**外壳行为 16/16（新）**、交换链 30/30、**合成器 28/28**、C 桌面任务栏 9/9、编辑器 19/19、
开始菜单 10/10、图片浏览 9/9、计算器 28/28、滚轮 9/9、vsync 探测 17/17、键盘归属 13/13、
菜单滚动 13/13、桌面 19/19、应用内容 23/23、两套外观门禁 0 像素、Logo 14/14、wl_server 28/28、
wl_protocol 29/29、wl_multi 40/40、wl_semantics 38/38、wl_show 9/9、wl 窗口 11/11、wlprobe 14/14、
GUI 中文 4/4、图片查看器 PASS、C 编辑器 5/5、unix 18/18、shm 18/18、fdpass 21/21；
开机自检 16/16；符号扫描 1453 全局 / 0 冲突（145 对象）；产物 `kernel.elf` 6,622,632 B、
`sutureos.iso` 23,853,056 B（sha256 `b363d57ac01b1ed482bccb993d1eb8a8c3cd87ce8405bb447c949cfd98a97fa7`）。

## [v0.67.0-alpha] — 2026-11-22

发布正文见 `docs/release-notes-v0.67.0-alpha.md`。本版把输入层从「每帧一个按键」改成
「按事件推、每帧排空」，于是快速打字不再丢键——而这一改同时把一个潜伏的 Rust 越界 panic 打了出来。

### 输入层：批量按键投递（v0.67）

- **问题**：桥每帧只从 32 项事件队列里取一个事件交给 `suture_gui_shell_step(..., key, ch)`，
  其余等下一帧；TCG 下每帧 100–300 ms，30 ms/键的输入远快于消费速度 → 队列满丢最旧（v0.66 门禁
  被迫 0.45 s/键 才稳定）。
- **修法**：新增 push ABI `suture_gui_shell_push_key(key, ch, mods)`，事件进外壳内 64 项队列；
  `shell_step` 渲染前**排空整条队列**（原来的 per-key 逻辑抽成 `handle_key()`）；桥把本帧读到的
  事件全部推入，一帧只渲染一次。`shell_step` 参数从 16 个减回 14 个。
- **实测**：30 ms/键（约 33 键/秒）连续输入**零丢失**；门禁断言日志里没有 `key queue overflow`。

### 撤销栈越界 panic（v0.67，真 bug）

- **现象**：快速投递一上来就 `[gui-slint] PANIC in Rust GUI`（撤销/回车连发后立刻死）。
- **根因**：`ed_maybe_snapshot()` 在 4 个撤销槽满后把索引 `min` 到 `ED_UNDO_DEPTH`（=4），下一次
  编辑却写 `ED_UNDO[4]`——4 元素数组越界 → panic。v0.66 每次只处理一个键、快照很少连续填满，
  所以从未触发。
- **修法**：满时把最老的快照整体前移一格（i+1 → i）再写最后一个槽，变成真正的 4 级环形语义。

### Ctrl+Shift+Z = 重做（v0.67）

- `mb_kbd.c`：`Ctrl+Shift+<字母>` → `0x80 | (base & 0x1f)`（Ctrl+Shift+Z = 0x9A）；`editor_keys`
  把 0x9A 接到 `editor_redo()`，与 Ctrl+Y 并存；日志 `editor ctrl <sc> <ch>` 可证（ch=154）。

### 门禁：`gui_editor_live_acceptance.py` **19/19**

- 按键间隔 0.45 s → **0.03 s**，新增 11 字符快速 burst（`quick brown`）；
- 新增「shell 从未丢过队列按键」（断言无 overflow 行）与「Ctrl+Shift+Z 到达 editor_redo」；
- 仍逐字节比对宿主解析的 FAT32 镜像（16 行 / 71 字节）、视口滚动/滚轮回滚/PageUp 落点。

**最终验收（同一份 ISO，一次连续 `scripts/gui_sweep.py` 全量 32 门全绿）**：静态 21/21、交互 13/13、
外壳 55/55、交换链 30/30、合成器 28/28、C 桌面任务栏 9/9、**编辑器落盘 19/19**、开始菜单 10/10、
图片浏览 9/9、计算器 28/28、滚轮 9/9、vsync 探测 17/17、键盘归属 13/13、菜单滚动 13/13、桌面 19/19、
应用内容 23/23、两套外观门禁 0 像素、Logo 14/14、wl_server 28/28、wl_protocol 29/29、wl_multi 40/40、
wl_semantics 38/38、wl_show 9/9、wl 窗口 11/11、wlprobe 14/14、GUI 中文 4/4、图片查看器 PASS、
C 编辑器 5/5、unix 18/18、shm 18/18、fdpass 21/21；开机自检 16/16；
符号扫描 1453 全局 / 0 冲突（145 对象）；产物 `kernel.elf` 6,622,944 B、
`sutureos.iso` 23,853,056 B（sha256 `49a56f323a209da2dc9a176bc9b8ab9e0ac8e1d0b04afb7a1692e2684b069d51`）。

## [v0.66.0-alpha] — 2026-11-22

发布正文见 `docs/release-notes-v0.66.0-alpha.md`。本版把桌面编辑器做实（48×64 缓冲、滚动视口、
撤销/重做），并修掉一个会让 Ctrl 快捷键悄悄失效的输入层竞态。

### 桌面编辑器：缓冲 / 视口 / 撤销重做（v0.66）

- **缓冲**：`ED_LINES 10→48`、`ED_COLS 38→64`（3 KiB）。窗口只有 8 行可视高度（330×230 扣标题栏
  与状态栏：`(230-34-40)/18 = 8`），新增 `ED_TOP` 视口起点、`ED_VIEW`（当前帧实画行数）、
  `editor_scroll(delta)`；右侧 3 px 滚动条，状态栏 `Ln x/y Col c ・ F5 ・ ^Z/^Y`；
  `editor_move` 增加 7=PageUp / 8=PageDown，所有移动后自动把视口拉回光标。
- **撤销 / 重做**：4 级整缓冲快照（缓冲 + 每行长度 + 光标，3 KiB/级，undo/redo 各 4 级在 .bss）。
  `ED_LAST_KIND` 把连续同类操作合并成一步（连打一段字算一次、连按退格算一次），光标移动切分历史，
  任何新编辑清空 redo 栈。日志 `editor undo <剩余>` / `editor redo <剩余>` / `editor undo empty`。
- **视口可观测**：`ed_ensure_visible()` 以前改 `ED_TOP` 不打日志，门禁看不见滚动；现在每次变化都打
  `[gui-shell] editor scroll <top>`（含「跟随光标」的自动滚动）。
- **滚轮**：焦点在编辑器时一格 = 3 行视口滚动（与菜单/图片查看器同一符号约定），不移动光标。
- 门禁 `scripts/gui_editor_live_acceptance.py` 重写为 **18/18**。

### 输入层：Ctrl 快捷键的竞态（v0.66，真 bug）

- **现象**：按 Ctrl+Z 不撤销，反而在正文里插入 `z`（宿主解析出来的文件是 `abczzyzz`）。
- **根因**：外壳每帧只取一次 `mbos_kbd_mod_state()` 快照，而 QMP 把 `ctrl down / z down / z up /
  ctrl up` 一次性发完；等外壳从按键队列里取出这封信，Ctrl 早已释放 → mods=0。
- **修法**：在 **PS/2 解码器**里把 Ctrl+字母折成经典 ASCII 控制码（Ctrl+Z=0x1A、Ctrl+Y=0x19、
  Ctrl+S=0x13）——修饰键状态由**同一个字节**生效，不存在跨帧竞态；外壳按控制码路由
  `editor_undo / editor_redo / editor_save`。ABI 同时增加 `mods`（SHIFT/CTRL/ALT），日志
  `editor ctrl <sc> <ch>` 让门禁能断言「是修饰键而不是字母」。

**最终验收（同一份 ISO，一次连续 `scripts/gui_sweep.py` 全量 32 门全绿）**：静态 21/21、交互 13/13、
外壳 55/55、交换链 30/30、合成器 28/28、C 桌面任务栏 9/9、**编辑器落盘 18/18**、开始菜单 10/10、
图片浏览 9/9、计算器 28/28、滚轮 9/9、vsync 探测 17/17、键盘归属 13/13、菜单滚动 13/13、桌面 19/19、
应用内容 23/23、两套外观门禁 0 像素、Logo 14/14、wl_server 28/28、wl_protocol 29/29、wl_multi 40/40、
wl_semantics 38/38、wl_show 9/9、wl 窗口 11/11、wlprobe 14/14、GUI 中文 4/4、图片查看器 PASS、
C 编辑器 5/5、unix 18/18、shm 18/18、fdpass 21/21；开机自检 16/16；
符号扫描 1453 全局 / 0 冲突（145 对象）；产物 `kernel.elf` 6,622,528 B、
`sutureos.iso` 23,853,056 B（sha256 `dba9fd866690843ed9ef9e6fcee830bff3f862ee6d722ffb7be342fa748dfc2c`）。

## [v0.65.0-alpha] — 2026-11-22

发布正文见 `docs/release-notes-v0.65.0-alpha.md`。本版两件事：**PS/2 滚轮真的接进桌面**（菜单一格一行、
图片查看器翻页、PageUp/PageDown 翻页），以及**计算器补上括号 / 连按等号 / 千分位**。

### PS/2 滚轮全链路（v0.65）

- **根因**：`mb_mouse.c` 把包长度写死 3 字节，而 IntelliMouse 模式发 4 字节包 → 第 4 字节被当成下一包
  首字节，整条流失去同步，滚轮事件全被丢弃。
- **修法**：加标准 IntelliMouse 握手（`0xF5` 停止上报 → 魔术采样率 200/100/80 → `0xF2` 重读 id），
  id=3/4 才切 4 字节包；第 4 字节按 4 位补码取 Z（`(int8_t)b >> 4`）累加（±64 夹紧），
  `mbos_mouse_take_wheel()` 每帧取一次；`mouseinfo` 打印 `device id=0x3 (wheel) packet=4 bytes`。
- **外壳接线**：`suture_gui_shell_step()` 新增 `wheel` 参数（C 侧每帧 `take_wheel()`）；菜单打开时
  一格一行（单帧最多 3 格，`menu scroll`）、图片查看器聚焦时上滚=上一张/下滚=下一张
  （`image shift 2/1` + `image: loaded …`）；日志 `[gui-shell] wheel <delta> menu=<0/1>`。
  PageUp/PageDown 一次翻「可视行数」。
- **实测结论（重要）**：QEMU 11.1 的 PS/2 模型**只投递 wheel-up（z=−1），wheel-down 不产生任何包**
  （三次独立探针，见 `docs/wheel.md`）→ 所以端到端只验证上滚方向；正方向由内核 `mouseinfo wheel`
  用**合成 4 字节包走真实解码器**覆盖（z=+1 / z=−1 / 跨包累加 → PASS）。PS/2 约定「负=远离用户（上滚）」，
  第一版写反了，是门禁抓到并修正的。
- 新门禁 `scripts/gui_wheel_acceptance.py` **9/9**：id=0x3 / 4 字节包、合成包双向自检 PASS、
  菜单滚轮回到第 0 行、图片查看器滚轮切到 `IMG.QOI`、滚动后第 7 行真的画在最后一格（灰 352 px）。

### 计算器：括号 / 重复等号 / 千分位（v0.65）

- **括号**：8 层栈（每层存一份累加器+运算符）；`(` 压栈开子式、`)` 结算子式并把结果当外层操作数、
  `=` 自动闭合未闭合的层；严格左到右（与既有平面模型一致，不假装有优先级）。日志 `calc paren <深度>`。
- **重复等号**：记住 `last_op/last_rhs`，裸 `=` 重复应用（`5+3=`→8、`=`→11、`=`→14），日志 `calc repeat`；
  `42=`（只采纳键入值）与清屏/`AC`/错误不设置重复态。
- **千分位**：结算值按三位加 `,`（`1,000,000`），超过 13 列自动退回纯数字；键入过程保持原样。
  新增 `calc show <text>` 日志，门禁逐字核对而不是 OCR。
- **键板 6 行 → 7 行 / 35 槽**（新行放 `(` `)`，其余空槽不绘制不响应），窗口 330 → **360 px**
  （格子仍 36 px 高）；`calc_layout()` = `(7, 5, 16, 92, 57, 36)`。
- 门禁 `scripts/gui_calc_acceptance.py` 扩到 **28/28**（v0.64 的 21 项全保留 + 括号键盘/键板、
  重复等号三连、千分位、35 槽与 36 px 格高）。

### Wayland 输入：按键变化改成边沿队列（v0.65）

- **现象**：`scripts/wl_multi_acceptance.py` 偶发 33/40，`wl_pointer.button` press/release 一条都没有，
  连带 `pointer.leave`、客户端 `RESULT PASS`、宿主 `WLTWO.BIN` 逐字节比对都挂。
- **根因**：Wayland 泵每轮只**采样一次** `mbos_mouse_buttons()`，两轮之间发生的 press+release 就永远看不到；
  而 QMP monitor 的 `mouse_button 1;mouse_button 0` 是紧贴着发的（v0.64 那次通过只是时序运气）。
- **修法**：`mb_mouse.c` 把每次按键变化入队（16 项，溢出丢最旧），新增 `mbos_mouse_take_button()`
  逐条取出；`wl_server.c` 的桌面泵与终端泵都按队列**回放**每次转换（终端泵每轮取一次、每个 pointer
  对象各自回放）。修复后同一门禁单独跑 **40/40**，全量 sweep 里也 **40/40**。

**最终验收（同一份 ISO，一次连续 `scripts/gui_sweep.py` 全量 32 门全绿）**：静态 21/21、交互 13/13、
外壳 55/55、交换链 30/30、合成器 28/28、C 桌面任务栏 9/9、编辑器落盘 12/12、开始菜单 10/10、
图片浏览 9/9、**计算器 28/28**、**滚轮 9/9**、**vsync 探测 17/17**、键盘归属 13/13、菜单滚动 13/13、
桌面 19/19、应用内容 23/23、两套外观门禁 0 像素、Logo 14/14、wl_server 28/28、wl_protocol 29/29、
**wl_multi 40/40**、wl_semantics 38/38、wl_show 9/9、wl 窗口 11/11、wlprobe 14/14、GUI 中文 4/4、
图片查看器 PASS、C 编辑器 5/5、unix 18/18、shm 18/18、fdpass 21/21；
开机自检 16/16；符号扫描 1453 全局 / 0 冲突（145 对象）；产物 `kernel.elf` 6,620,552 B、
`sutureos.iso` 23,848,960 B（sha256 `3317a38ae2ac4c3b88635d31de0d4b9e6b8a41b7077d546b46026de3155684fb`）。

## [v0.64.0-alpha] — 2026-11-21

发布正文见 `docs/release-notes-v0.64.0-alpha.md`。本版四件事：开始菜单能长到 7 行以上（可视 6 行 +
滚动 + 第 7 行「退出到终端」）、计算器升级为定点小数/百分比/内存键且鼠标可点、把「焦点窗口拥有按键」
收成一张注册表、给 present 路径加上垂直回扫探测与两套延迟直方图（**实测 QEMU 没有可用 vblank 源，
如实降级，不冒充**）。

### 键盘归属注册表（v0.64）

- **一份表决定两件事**：`rust/suture-gui/src/shell.rs` 新增 `KEY_OWNERS`（目前 4 项：图片查看器
  slot 2 / 文本编辑器 3 / Wayland 视图 4 / 计算器 5），条目带 `(slot, accent, name, sink)`。
  帧循环不再走 `if editor … else if calc … else if image …` 的链，而是查表分派
  （`key_owner_for()` + `dispatch_owned_key()`）；`draw_focus_line()` 也不再手写
  `fi != 2 && fi != 3 && fi != 4 && fi != 5`，改为「在表里就不画输入行」。
- 启动打一行 `[gui-shell] key owners=4 mask=60`（mask = 每个拥有者的窗口槽位 bit），门禁按它
  断言 shell 真的在走这张表。**v0.63 的 bug（计算器键盘板被输入提示行压住）根因就是这两份清单
  各自维护、改一处忘一处**，现在不可能再漂移。
- 新门禁 `scripts/gui_keyowners_acceptance.py` **13/13**：普通窗口仍拿到一行输入带
  （`input win=1 text=abc` + `input commit 1 3`）、编辑器 `editor key`、图片 `image shift 1`、
  计算器 `calc key`、Wayland 视图既不画输入行也不吃键（无 `input win=4`），且四个拥有者的窗口
  都不出现 `input win=N`。

### 开始菜单滚动，7 行以上不再顶出屏幕（v0.64）

- 面板高度原来 = `46 + 项数×44 + 14`，第 7 项会把面板顶到屏幕外。现在 **可视 6 行固定 324 px**
  （既有验收的全部像素坐标一个都没动：面板上沿 y=398、行 0 从 y=444 起），超出部分滚动：
  `MENU_VISIBLE = 6` + `menu_scroll` 状态 + `menu_visible_rows()/menu_scroll_max()`。
- 第 7 行是**动作行**「退出到终端」而不是窗口：`MENU_ROWS` 变成 `{label, accent, target}` 表，
  `MenuTarget::Window(slot)` / `MenuTarget::ExitToTerminal`；`menu_activate()` 负责分派。
  选到动作行按 Enter → `menu: exit to terminal` → C 侧 runner 下一帧见到
  `suture_gui_shell_exit()` 返回 1，打 `exit to terminal (start menu)` 退出桌面（与 ESC 同一条路）。
- 滚动交互：↑/↓ 移动选择并自动把选择滚进可视区、Home/End 跳到首/末行、面板右缘的滚动条
  （轨道 + 按比例的滑块）可点，点上半 = 上滚、下半 = 下滚；每次滚动打 `menu scroll <offset> <max>`。
- damage 侧 `Snap` 新增 `menu_scroll`，滚动时只重合成菜单面板。
- 新门禁 `scripts/gui_menu_scroll_acceptance.py` **13/13**：面板仍是 6 行（上沿 398）、滚动前
  第 7 行不在屏上（灰 accent 像素 0）、↓×6 后第 7 行进入最后一个槽位且 slot 0 变成第 1 行
  （青 317 px vs 蓝 104 px）、`menu scroll 1 1`、Home/End、滚动条上下半点击、Enter 退出后
  终端提示符回来。

### 计算器：定点小数 / 百分比 / 内存 / 鼠标可点（v0.64）

- 数值模型：内部 `i64` 定点、单位 1/10000，显示最多 4 位小数（去尾随 0，整数不带小数点）；
  乘除走 i128 中间值再折算，统一饱和到 i64（不 panic、全程无 f32）。除零进错误态。
- `%` 语义（与手机计算器一致并写进文档）：待定运算符是 `+`/`-` **且已键入操作数** 时取
  「累加器的 e%」（`a*e/1e6`）并立即结算；否则 `e = e/100` 保留待定符。
- 内存 MC/MR/M+/M-（`C` 不清内存、`AC` 全清，有内存时显示条右侧画 accent 的 `M` 标记）、
  `±`、`DEL`、`CE`、`00`、`√`(整数 isqrt)、`x²`、`1÷x`；键板 5×6=30 槽。
- **鼠标可点**：按钮从 4×4 变成 5×6，窗口 300×260 → **320×330**；`apps.rs` 暴露
  `calc_keypad_hit(relx,rely,w,h)` / `calc_tap(slot)` / `calc_slot_center(slot)` / `calc_layout()`
  （返回 `(rows 6, cols 5, grid 16,92, cell 57,37)`），`shell.rs` 只在窗口体点击分支里加十行：
  `hw == 5` 时把屏幕坐标换算成窗口内坐标查槽位 → `calc_tap()` → 失效窗口层 + 注入 damage。
  键盘与鼠标走同一套状态机与同一套日志。
- 日志：`calc value <scaled>`（负数先打符号）、`calc error (division by zero)`、`calc clear`、
  `calc mem plus/recall/minus/clear <scaled>`、`calc tap <slot>`、首帧一次
  `calc layout rows=6 cols=5 slots=30 grid=16,92 cell=57,37`。
- 门禁 `scripts/gui_calc_acceptance.py` 重写为 **21/21**：`12.5+30.25=`→`calc value 427500`、
  `9*9=`→810000、`7-10=`→-30000（负号单独打印）、`1/4=`→2500、`8/0=`→错误、`50+10%`→550000、
  `200*10%`→200000、三次 `calc clear`、≥8 条 `calc tap`、鼠标点 7 + 8 = 得 `calc value 150000`、
  `calc mem plus 150000` → `C` → `calc mem recall 150000` → `MC` → `calc mem recall 0`、
  显示条亮像素 356 / 键板 363 种颜色（真画出来了）、无 `input win=5`、无 PANIC。

### 垂直回扫探测 + present 延迟直方图（v0.64，含如实结论）

- 新驱动 `kernel/gui/vsync.c/.h`（由并行队友实现，488+125 行）：读 VGA 兼容状态口 `0x3DA` bit3
  的上升沿、用 HPET 纳秒时基锁存 60 个沿算实测周期、读 CRTC 时序寄存器做标称值交叉验证，
  **速率不在 40–120 Hz 就拒绝**（不能把端口读速度当成刷新率）。`vsync_present()` 等待有界
  （≈40 ms + 自旋上限），`vsync_selftest()`/`vsync_math_selftest()` 各自自检；`vsynctest`
  shell 命令把「实测 vs 标称 vs 原始 1 秒采样」全部打出来。
- present 路径（`rust/suture-gui/src/shell.rs` + `kernel/gui/slint_bridge.c`）每次上屏前调用一次
  有界等待，并把结果记进 `SwapState`：新增 `vsync_edges/timeouts/unavail`、实测刷新率
  `vsync_hz100`、**等待直方图**（<0.5/2/6/12/≥12 ms）与**产出→上屏延迟直方图**
  （<17/34/50/100/≥100 ms），每 30 帧打一行 `[gui-shell] vsync: mode=… hz=… edges=… wait_hist=… lat_hist=…`，
  `guishell swapstat` 末尾也带这些字段。`slint_bridge.c` 里用弱符号兜底，驱动没链接时也能编译。
- **实测结论（关键，如实写）**：**QEMU 上没有可用的真 vblank**。`-display none` 与 `-display gtk`
  两种配置下，`0x3DA` bit3 都是「每读一次就翻转」：7 轮复现里 `high` 恒等于 `samples/2`
  （实测 111259–280426 Hz，随轮询速度变化），逐字证据见 `docs/vsync.md`；根因是 QEMU v11.1.0
  `hw/display/vga.c:406-411` 的 `VGA_IS1_RC` 分支只做 toggle（`vga_dumb_retrace()`），真正按时钟
  算的 `vga_precise_retrace()` 只在非默认的 `vga_retrace_method==PRECISE` 下启用。
  所以驱动在 QEMU 上诚实判 `source=none`、`vsync_hz100()==0`、`vsync_present()` 返回 -1，
  节拍继续用 HPET 16.67 ms 网格；`mode=off`、每次上屏记一次 `unavailable`。
  **真机 0x3DA bit3 是文档化的垂直回扫标志，代码按此实现，但本机无法验证真机行为，不外推。**
- 新门禁 `scripts/gui_vsync_present_acceptance.py` **17/17**：先跑 `vsynctest` 拿到探测结论
  （`[vsync] math:` PASS + `source=none` + 实测 27 万 Hz + 1 秒原始采样 `high>0`），再进桌面；
  断言 present 路径的 mode 与探测结论一致、`edges+timeouts+unavailable == presents`、
  等待直方图求和 == edges、延迟直方图求和 == presents-1、等待最大值 ≤40 ms、
  `guishell swapstat` 与逐帧行是同一批计数器。

**最终验收（同一份 ISO，一次连续 `scripts/gui_sweep.py` 全量 31 门全绿）**：静态 21/21、交互 13/13、
外壳 55/55、交换链 30/30、合成器 28/28、C 桌面任务栏 9/9、编辑器落盘 12/12、开始菜单 10/10、
图片浏览 9/9、**计算器 21/21**、**vsync 探测 17/17**、**键盘归属 13/13**、**菜单滚动 13/13**、
桌面 19/19、应用内容 23/23、两套外观门禁 0 像素、Logo 14/14、wl_server 28/28、wl_protocol 29/29、
wl_multi 40/40、wl_semantics 38/38、wl_show 9/9、wl 窗口 11/11、wlprobe 14/14、GUI 中文 4/4、
图片查看器 PASS、C 编辑器 5/5、unix 18/18、shm 18/18、fdpass 21/21；
开机自检 16/16；符号扫描 1447 全局 / 0 冲突（145 对象）；产物 `kernel.elf` 6,607,000 B、
`sutureos.iso` 23,824,384 B（sha256 `b89ede95c0443770db6b37de525efbf8d8277289ad9c2fe785e022edd7f4b7ab`）。
## [v0.63.0-alpha] — 2026-11-21

发布正文见 `docs/release-notes-v0.63.0-alpha.md`；本版把 v0.60–v0.63 四个内部批次合并发布：
桌面文本编辑器真编辑（缓冲区/光标/方向键/F5 落盘）、图片查看器 BMP+QOI 双解码与左右切换、
计算器成为第 6 个应用、开始菜单 6 行动态几何、damage 32×32 tile 网格、
Wayland 完整 US keymap / repeat_info / memfd 引用计数。
验收：同一 ISO 一次连续 28 门 GUI 全绿、自检 16/16、符号 1435/0；
产物 `sutureos.iso` 23,742,464 B sha256 `31ed2f53…390dcc`。

### GUI 第四轮（v0.63 未发布）：第 6 个应用「计算器」

- **计算器（window 5，开始菜单第 6 行）**：整数四则运算（i64 饱和加减乘、除零进错误态），
  键盘输入（数字、`+ - * /`、`=`、`c` 清空、Backspace 退格），显示条 + 4×4 键盘布局
  （7 8 9 /、4 5 6 *、1 2 3 -、C 0 = +），待定运算符的按键用强调色高亮。
  每次 `=` 打一行 `[gui-shell] calc result N`（负数单独打符号——内核 `%d` 是按无符号读的，
  直接传 -3 会变成 4294967293），除零打 `calc error (division by zero)`，清空打 `calc clear`。
- **窗口表示从 5 涨到 6，并把散落的"5"收成一个常量**：新增 `const WINS: usize = 6;`，
  所有窗口索引数组/循环/边界改成用它（`wins`、`WinSnap`、`input/ilen`、`WIN_CACHE`、`WIN_KEY`、
  `LAYER_WH`、z 序排序数组与两层循环、Tab 焦点循环、动作/淡入/缩放/拖动索引检查、
  `wb_rect`/`hit_win` 签名）——下一个应用不必再逐个找字面量。
- **菜单第 6 行**：面板高度 = 46 + 项数×44 + 14，6 行 = 324 px（5 行 280 → 6 行 324，再上移 44 px，
  行 0 从 y=488 变 444）；新 accent `0xff6a4d` 与第 6 种伪 3D 字形（两条 "=" 杠）。
  新行**追加在最后**，所以图片查看器(row 2)/编辑器(row 3)/Wayland(row 4) 的行号不变，
  既有验收只需改面板常量。
- **新增 `scripts/gui_calc_acceptance.py` 10/10**：真键盘 `12+30=`→`calc result 42`、
  `9*9=`→81、`7-10=`→**-3**（负数路径）、`8/0=`→错误、`c`×3 清空、显示条文字像素、
  4×4 键盘板像素（23582 px）、无 PANIC。**shift 符号用 QMP 的 `shift`+基础键同时按下**
  （QKeyCode 没有 "shift-equal"），顺带验证内核 `kb_shift_map`。
- 4 个外壳验收脚本的 MENU 常量 280→324、编辑器门禁点击行 639→595、图片浏览门禁 items_y 488→444、
  开始菜单门禁 N_ITEMS 5→6（含第 6 个 accent）。
- **最终验收（同一份 ISO，一次连续 `gui_sweep.py` 全量 28 门全绿）**：静态 21/21、交互 13/13、
  外壳 55/55、交换链 30/30、合成器 28/28、C 桌面任务栏 9/9、编辑器落盘 12/12、开始菜单 10/10、
  图片浏览 9/9、**计算器 10/10**、桌面 19/19、应用内容 23/23、两套外观门禁 0 像素、Logo 14/14、
  wl_server 28/28、wl_protocol 29/29、wl_multi 40/40、wl_semantics 38/38、wl_show 9/9、
  wl 窗口 11/11、wlprobe 14/14、GUI 中文 4/4、图片查看器 PASS、C 编辑器 5/5、
  unix 18/18、shm 18/18、fdpass 21/21；开机自检 16/16、符号 1435 全局 / 0 冲突（144 对象）；
  产物 `kernel.elf` 6,567,600 B、`sutureos.iso` 23,742,464 B
  （sha256 `f36f0077f616be2e2b4d96cec5db6de6fce5b23b6623916e0a2aa258f3e2c4dd`，未发布）。
  说明：本轮第一次全量跑是 27/28（只有合成器门禁 27/28，单独重跑 28/28）；随后又发现"计算器窗口上
  还压着输入提示行"这个视觉问题（截图 y≈384），修掉后重跑得到上面这次 28/28。



### 图片查看器：BMP + QOI 双解码与左右切换（v0.62 未发布）

- 上一轮只能显示 BMP。这个 FAT32 夹具里其实有两个真实文件（`IMG.BMP` 24bpp BIFF、
  `IMG.QOI` "Quite OK Image" RGB 码流），现在都给解析：`apps.rs` 新增 QOI 解码器
  （RGB/RGBA 全 opcode：INDEX/DIFF/LUMA/RUN，3 或 4 通道，magic `qoif`，上限 256×256），
  文件按扩展名选解码器，页脚永远写"真的解出来的那个文件"的名字、尺寸和整数缩放倍数。
- **左右方向键浏览**：图片窗口拿到键盘焦点时 `Left/Right` 调 `image_shift(±1)` 切到下一个/
  上一个受支持文件并重新解码，外壳把该窗口层缓存置失效、并注入该窗口的 damage
  （与编辑器用的是同一套 `dirty_*` 钩子；其它键仍落回原来的一行输入带，`input win=N` 行为未动）。
  这同时补上一个真实缺口：此前只有编辑器窗口消费键盘，其它窗口的按键全部变成输入带文字。
- 新增 `scripts/gui_image_browse_acceptance.py` **9/9**：从开始菜单打开图片窗口 →
  日志/像素双证 `IMG.BMP` 四象限 → `Right` → `IMG.QOI` 四象限（证明 QOI 解码）→
  标题/页脚像素差证明 caption 跟着文件变 → `Left` → 回到 BMP（caption 差 0.00）。
- 顺手修的两个日志 bug：`console_printf("%s", IMG_NAMES[idx].as_ptr())` 用 `&str` 指针给 `%s`，
  **不是 NUL 结尾** → 一路读到后面内存，实测把整个桌面文字打进串口；改为 NUL 结尾的字节串。
  `image shift` 日志原本把 `-1` 打成 `4294967295`（参数按无符号读），改成 1=下一张 / 2=上一张。

### Wayland 资源与协议收尾（v0.62 未发布）

- **完整 US keymap**：精简布局补上数字行 `1`–`0` 及全部 Shift 符号与 `-=[];',./\` 反引号，
  数字/标点显式 `TWO_LEVEL`、字母 `ALPHABETIC`；仍是 `format=1 XKB_V1` 一段文本，
  从 2614 B 增到 **3936 B**（3–6 KiB 带内）。**四层一致**：服务端 `keymap prepared` 行、
  `wl_keyboard.keymap` 事件行、`wltwo` 读回、**宿主脚本内嵌同一文本独立重算**，FNV-1a 均为
  `48c3b318`。
- **`wl_keyboard.repeat_info(rate, delay)`**：keymap 之后、enter 之前下发 `rate=30 delay=400`
  （字符/秒、毫秒），客户端打印并与服务端数值比对（协议 v≥4 才发）。
- **memfd 引用计数与回收**：`kernel/ipc/memfd.c` 新增 `memfd_ref/memfd_unref/memfd_live_count`
  （既有语义零改动），服务器在 pool/buffer/连接三个释放点减引用，归零才关；导出
  `wl_server_memfd_live()`，每个生命周期事件打 `[wl] memfd live=N (reason)`。实测序列
  `3 →(keymap released) 2 →(buffer destroyed) 2 →(最后一个 buffer) 1 →(连接释放) 0`——
  pool 销毁时若仍有活 buffer **不降**，连接释放后**回 0**。
  - 两个关键决策：①本内核 SCM_RIGHTS 传的是同一编码号、socket 层没有引用计数，所以描述符是
    **移交**（`create_pool` 不再额外 ref，服务器接管创建者那份引用），否则永远到不了 0；
    ②ring-3 退出后 unix 对端不报 EOF，桌面 pump 里把"桌面窗口在屏时仍标 used 的槽"判为死槽并
    `conn_release`（`[wl] desktop pump: reclaiming stale connection slot N`）——这既让 memfd 真能
    回 0，也顺手修掉槽位永久泄漏。该判断依赖"单任务内核"前提，代码注释已写明多任务客户端到位后
    必须换成真正的 liveness 检查。
- `scripts/wl_win_semantics_acceptance.py` 从 30 项扩到 **38/38**（repeat_info×3、memfd live×5）。
  回归：wl_server 28/28、wl_protocol 29/29、wl_multi 40/40、wl_semantics 38/38、wl_show 9/9、
  wl_window 11/11、wl_probe 14/14、unix 18/18、shm 18/18、fdpass 21/21。
- **最终验收（同一份 ISO，一次连续 `gui_sweep.py` 全量 27 门全绿）**：静态 21/21、
  交互 13/13、外壳 55/55、交换链 30/30、合成器 28/28、C 桌面任务栏 9/9、
  编辑器实时落盘 12/12、**开始菜单 10/10**、**图片浏览 9/9**、桌面 19/19、应用内容 23/23、两套外观门禁 0 像素、
  Logo 14/14、wl_server 28/28、wl_protocol 29/29、wl_multi 40/40、
  **wl_semantics 38/38（0 skip）**、wl_show 9/9、wl 窗口 11/11、wlprobe 14/14、
  GUI 中文 4/4、图片查看器 PASS、C 编辑器 5/5、unix 18/18、shm 18/18、fdpass 21/21；
  开机自检 16/16、符号 **1435 全局 / 0 冲突（144 对象）**；
  产物 `kernel.elf` 6,563,968 B、`sutureos.iso` 23,738,368 B
  （sha256 `8841e708965da3e27775e9fa81128a3f9aa4028bc353316afdcf4ccdda90d708`，未发布）。
  说明：本轮此前有一次 22/26 的 `sweep`，其中 shell/editorlive/wl_server/wl_multi 四门失败——
  当时队友的 Wayland 回归正在并行跑 QEMU，2 核机器上双实例争抢导致假失败；单独重跑四门全绿，
  随后在无并行负载下跑出上面这一次 26/26。

- 如实限制：keymap 只**发送**不解释（内核无 XKB 引擎，客户端只做 hash 校验；无 dead key、
  无多布局）；repeat_info 只**告知**（不做自动重复）；关闭但仍被映射的 memfd 不归还物理页
  （`mapped` 标志，上限 4 对象 × 64 页 = 1 MiB，避免服务器 close 后客户端 mapping 变 use-after-free）。

### GUI 第三轮（v0.62 未发布）：图片查看器读真实文件 + 开始菜单第五行

- **图片查看器打开真实文件**：看板里最后一个"画死图"的窗口。新增 Rust 侧 BMP 解码
  （24/32bpp BIFF、自底向上/自顶向下、上限 256×256，静态像素缓冲），经内核
  `vfs_read_file()` 读 `/mnt/fat/IMG.BMP`（`lemis_heap_free` 释放），按整数最近邻放大到画布居中，
  标题栏显示文件名、页脚显示 `IMG.BMP · 32×32 · scale 4`；读不到或格式不支持时**回退**到原来的 Logo
  预览（Wayland surface 仍优先于两者）。验收 `gui_apps_content_acceptance.py` 直接沿四象限采样：
  红色/绿色/蓝色/白色四个点必须与夹具 `IMG.BMP` 的颜色一致（解码→缩放→上屏端到端）。
- **开始菜单第 5 行 = Wayland 客户端**：这个窗口以前只能按 F2 打开，在界面上等于不存在。现在开始
  菜单是应用的唯一入口，加入 "Wayland 客户端" 一行；菜单面板锚定任务栏，所以高度改成
  `46 + 项数×44 + 14` 随注册表增长（4 行 236 px → 5 行 280 px，整体上移 44 px），绘制/命中/伤害矩形
  全部走 `menu_h()/menu_y()/menu_rect()` 三个函数，不再有第二份几何副本。伪 3D 图标新增第 5 种字形
  （accent `0x7a5cff`，方块 + 指针点）。F2 保留为快捷键，语义变为 open → minimize → restore。
- **新增 `scripts/gui_menu_launch_acceptance.py` 10/10**：真 QEMU 点开始按钮 → 截图断言面板上边缘在
  y=442（旧 4 行位置 y=486 处已无面板）、5 行各自画出自己的 accent 图标（色块像素计数）→ 点第 5 行 →
  日志 `menu launch 4` + 紫色标题条像素 → F2 两次走 minimize/restore。**这条门禁把"菜单项与几何同源"
  变成可验证的事实，而不是注释里的承诺。**
- 验收脚本随之更新：4 个 Rust 外壳脚本的 MENU 常量 236→280、编辑器门禁点击行 y 683→639；
  `apps_content` 的图片检查改为四象限颜色断言（25→23 项，旧 4 项合成 3 项更强的断言）；
  `logo_acceptance` 的面板色差容差按实测从 26 放到 45（菜单上移 44 px 后图标下方面板压在更亮的壁纸区，
  实测蓝色差 42；"白色幽灵"仍由 `clear_white == 0` 严格卡住）。

### GUI 第二轮（v0.61 未发布）：桌面文本编辑器真编辑 + damage tile 网格 + 活数据遮挡修复

- **桌面文本编辑器真编辑**：`apps.rs` 新增多行缓冲区（10 行 × 38 列）与
  `editor_key/editor_move/editor_snapshot/editor_caret`；`editor_body` 改画真实缓冲区
  （行号、当前行高亮、光标块、"Ln x, Col y ・ N 行 ・ F5 保存" 状态栏）。焦点在编辑器窗口时
  按键路由到缓冲区（可打印字符、Backspace、Enter、左右上下、Home/End），**F5 经内核 VFS
  `vfs_write_file` 把缓冲区写进 `/mnt/fat/GUIEDIT.TXT`**（串口日志 `editor saved N bytes rc=0`）。
  新增 `scripts/gui_editor_live_acceptance.py` **12/12**：真 QEMU 真键盘输入 → F5 → 宿主解析
  FAT32 镜像逐字节比对（不信任客人自述），并断言输入文本在屏幕上可见。
- **修活数据穿透上层窗口**：任务管理器的 uptime/CPU%/心跳点原本在所有窗口层之后统一绘制，
  会穿到叠在上面的窗口里（实测心跳点出现在编辑器窗口 (858,342)）。改为每个窗口的活数据紧跟
  自己的层、按 z 序绘制，上层窗口自然覆盖；验收加像素断言（该处 cyan 像素必须为 0）。
- **damage 合并细化（tile 网格）**：`Damage` 改为 32×32 tile 位图（32×24）为唯一真源，
  `add()` 置位后按行扫描 + 纵向合并重建矩形表（上限 16 块，满了折叠进最后一块，只会多画不会漏画），
  替代原来"最多 6 块、满了退化成整屏包围盒"。实测（30 帧窗口）安静窗口 ~250 tiles / 4 块矩形 /
  permille 132，含菜单与拖动的窗口 permille 446；oracle 仍 0 mismatch。
  `guishell_damage_acceptance.py` 扩到 **28/28**。
  随之修正光标快路径判据：tile 粒度下斜向移动会触到 4 个 tile（4096 px），像素预算会误判，
  改为 `tile_count() <= 4`。
- **桌面 Wayland pump 钩子**：本内核 GUI 外壳跑在 shell 线程里，`startgui` 期间不能同时跑 ring-3
  Wayland 客户端，而服务端只在客户端 syscall 路径里 pump → 桌面上的 Wayland 窗口收不到指针事件。
  外壳帧循环现在每帧调用弱符号 `wl_server_desktop_pump()`（空实现由 `slint_bridge.c` 提供），
  服务端据此按真实窗口矩形把指针映射进保留 surface 并打与活路径一致的 enter/motion/leave 日志。
- **Wayland 窗口摆放与输入语义**：`wl_pointer` 的 enter/motion/leave 改为按 Wayland 窗口在屏幕上
  的矩形换算成 **surface 局部坐标**（`local = (mouse - window_origin) / buffer_scale`，窗口内才发
  enter/motion、离开发 leave）；窗口矩形优先取 Rust 外壳的 `suture_gui_wayland_rect()`（桌面运行时
  `source=shell`），终端里跑活客户端时退化为默认 (250,330,440,330)。键盘按
  `suture_gui_wayland_focused()` 门控，未聚焦时丢键并计数（`[wl] keyboard key gated ... gated=N`）。
- **keymap 真实下发**：2614 B 精简 XKB keymap 写进 memfd，通过 SCM_RIGHTS 在
  `wl_keyboard.keymap(format=1, size=2614, fd=..)` 发给客户端，客户端 map_shared 后算 FNV-1a；
  服务端、客户端、宿主三方一致（`43d6be15`）。
- **buffer 生命周期**：release 每 attach 周期只发一次；`wl_buffer.destroy` 后该 surface 不可再
  attach；`wl_shm_pool.destroy` 保留 fd（已建 buffer 仍可 attach+commit，但 create_buffer 被拒）；
  新增 `wl_server_buffer_stats()`（实测 created=2 released=4 destroyed=1 skipped=0）。
- **两个真 bug（桌面 pump 一直跑不起来的根因）**：
  - **连接槽泄漏**：`wl_server_pump()` 读到 0（对端关闭）只 break，`g_conns[i].used` 永远为 1 →
    4 槽连接表会耗尽，且"有活连接就 return"的 desktop pump 永久早退。修：`conn_release()` 在 EOF
    后（先 dispatch 完缓冲请求）释放槽，**保留 g_keep[] 里的 surface**（桌面继续显示最后一帧）。
  - **归属判据错**：本内核 ring-3 退出后 unix 对端仍不报 EOF，槽看着还活着；改为按"谁拥有输入
    设备"判定——先取窗口矩形，`source=shell` 时 shell 拥有输入、单任务内核下没有客户端能在 pump，
    桌面 pump 必须跑；只有终端路径才尊重"活连接独占两条流"。
- 验收（同一份 ISO，scripts/gui_sweep.py 全量 25 门；其中 apps_content 因旧断言锚点过时先 FAIL，
  修正锚点后单跑 25/25）：静态 **21/21**、交互 **13/13**、外壳 **55/55**、交换链 **30/30**、
  合成器 **28/28**、C 桌面任务栏 **9/9**、编辑器 **12/12**、桌面 **19/19**、应用内容 **25/25**、
  两套外观门禁 **0 像素**、Logo **14/14**、Wayland 服务端 **28/28**、协议 **29/29**、
  多客户端 **40/40**、**窗口摆放/输入语义 30/30**、wlshow **9/9**、wl 窗口 **11/11**、
  wlprobe **14/14**、GUI 中文 **4/4**、图片查看器 PASS、C 编辑器 **5/5**、unix **18/18**、
  shm **18/18**、fdpass **21/21**；开机自检 **16/16**，符号 **1431 全局 / 0 冲突（144 对象）**。
  产物：kernel.elf 6,551,248 B、sutureos.iso 23,709,696 B
  （sha256 70c75f42f9dff9a8b614e51fb336ba841a8baa63ad68ba8021b22844585d8bb3，未发布）。

### Wayland 进桌面窗口 + 协议补全 + 双缓冲交换链（v0.59.0 之后）

- **Wayland surface 进入桌面窗口**：图片查看器现在直接绘制内核 Wayland 服务端最后一次 commit 的
  `wl_surface`（1:1 裁剪 + accent 边框 + `Wayland surface (wl_shm)` 标注；没有 commit 时仍显示
  Logo 预览）。窗口层缓存键里混入 `wl_server_commit_count()`，客户端再 commit 会自动重栅格化。
  新增 `scripts/wl_desktop_window_acceptance.py` **11/11**（真实鼠标开菜单→打开窗口→像素统计：
  8159 个高饱和样本、4304 种颜色、边框 100% 暖色）。
- **Wayland 协议补全**：`wl_surface.frame` → 下一次 commit 发 `wl_callback.done(serial)`；
  `damage`/`damage_buffer` 累计并折进 commit 行；`wl_display.error`/`delete_id`；
  `wl_seat.get_pointer` 变成真 wl_pointer（enter/motion/button 取自内核鼠标快照）。ring-3
  `run wlclient` 扩展为两次 commit + frame 回调 + seat 事件 + 未知对象触发 error（客户端 37 项自检）。
  `scripts/wl_protocol_acceptance.py` **29/29**：宿主独立重算两帧 FNV-1a（frame1 `c7763445` 与
  `WL.BIN` 256000 B 逐字节一致；frame2 `e6601b45` 与内核第二条 commit 一致）。
- **交换链 + vsync 模拟**：`FRAME_A`/`FRAME_B` 双场景缓冲 + FRONT 指针，所有渲染路径画后台缓冲，
  present 时翻页、整帧拷贝到 framebuffer 后再画光标（screendump 不可能拍到半帧）；10 ms 闸门 +
  合并（pending 帧在 idle 分支冲刷，不丢帧）；每 30 帧打
  `[gui-shell] swap presents=N gens=G skipped=S interval_ms=M`，新增 `guishell swapstat` 输出守恒关系
  `rendered == scene + skipped`。`scripts/guishell_swap_acceptance.py` **19/19**（指针快速移动
  16.3 presents/s；桌面外观 0 像素越界）。
- 回归（同一份最终 ISO 真跑）：Wayland 29/29、28/28、9/9、wlwin 11/11、swap 19/19、桌面 **19/19**、
  外壳 **55/55**、应用内容 **25/25**、Logo **14/14**、静态 **21/21**、交互 **13/13**、C 桌面 **9/9**、
  两套外观门禁 **0 像素**、自检 **16/16**、符号 **1407 / 0 冲突**。
  产物：`kernel.elf` 6,483,096 B、`sutureos.iso` 23,574,528 B（未发布）。
- 如实限制：`skipped` 实测恒为 0（外壳循环每帧 ≥3 ticks=30 ms 节流，帧进不到 10 ms 闸门，合并机制
  已实现但正常操作不触发）；仍无真 vsync/三缓冲；`wl_pointer` 是快照不是事件流（无 leave/后续
  motion/`wl_pointer.frame`）；`wl_keyboard` 仍 inert；damage 只累计不驱动局部重绘；WL.BIN 存
  frame 1，frame 2 由宿主按"改 32×32 块"重算校验。

### GUI 收尾：三缓冲 + 60 Hz 节拍、damage 局部重绘、多客户端 Wayland 与真输入事件流、Wayland 独立窗口、视觉打磨

- **三缓冲 + 高频时基节拍**：`FRAME_A/B/C` + `DRAW/READY/PRESENTED/FREE` 状态机（每帧校验
  "呈现源必须是 READY、没有缓冲仍在 DRAW"，`buf_checks=.. buf_bad=0`）；呈现对齐 60 Hz 网格
  （`FRAME_NS=16_666_667`，时基来自 HPET `time_source_now_ns()`），统计
  presents/presented/skipped/deferred/dropped/jitter_us/latency 与间隔直方图，`guishell swapstat`
  输出全部字段，守恒式 `rendered == presented + skipped + pending`。
- **damage 驱动局部重绘**：唯一合成入口 `compose_rect()`——壁纸矩形拷贝 → 窗口层（含阴影）→
  `apps::draw_live` → 三处淡入淡出 → 焦点输入行 → 任务栏整条 → 开始菜单整块；**全屏重绘就是
  一个全覆盖 rect**，两条路径构造同源。每 ≤20 个 damage 帧 + 结构性变化跑 oracle：整屏重画到空闲
  缓冲逐像素比对（`damage: identical` / `MISMATCH at x,y`），不一致就用 oracle 帧修复
  （实测 `oracle=9.. mismatch=0`）。纯指针/空闲帧重绘占比 **permille 4–5（0.4–0.5% 屏幕）**，
  拖动重绘 **0–1 ticks（0–10 ms，旧整屏 ≈117 ms）**。
- **半帧（撕裂）检测（诚实版）**：没有扫描线中断，present 后按固定采样（96 点 + 跳过光标框）比对
  "刚呈现的缓冲"与 framebuffer，不一致记 `tear: partial present at x,y`；本轮 `tear=13,919 采样 /
  tear_bad=0`，另有验收连续 20 次在 present 过程中 screendump，与参考桌面 **0 像素差异**。
- **多客户端 Wayland**：每个连接独立保留自己最后一次 commit 的 surface（像素副本 + w/h/stride/
  scale/serial），新增 `wl_server_surface_count()/_at()`，旧 `wl_server_latest_surface()` 语义不变
  （`wlshow`/图片查看器不动）；新 ring-3 客户端 `run wltwo` 单进程开两条连接
  （160×100@2x + 96×64@1x 子 surface），导出 WLTWO.BIN/WLTWO2.BIN 供宿主逐字节比对。
- **`wl_keyboard` / `wl_pointer` 真事件流**：`kernel/drivers/mb_kbd.c` 在解码路径镜像进 64 项环
  （`mbos_kbd_poll()` 语义不变，shell/GUI 照旧消费），server pump 发
  `keymap(NO_KEYMAP)/enter/modifiers/key(evdev=sc+8, press+release)/leave`；指针改为
  enter/motion/button(两沿)/leave + `wl_pointer.frame`（v5+ 绑定才发）的持续事件流。
  实测一次打字 8 press + 9 release、8 个不同 keycode；指针 motion 3 / button 1/1 / frame 6 / leave 1。
- **`set_buffer_scale` / `wl_region` / `wl_subcompositor`/`wl_subsurface` 语义**：
  `wl_surface.set_buffer_scale(2)` 记录并导出（commit 行 `scale=2 logical=80x50`）；
  `wl_region.add/subtract` 面积累计（8000→9600→9500）+ opaque/input 面积上报；子 surface 记录
  父子与相对偏移（`pos=24,16`）。**都是语义**：不做裁剪、不做合成，报告里如实写明。
- **Wayland 独立窗口**：新窗口（accent `0x7a5cff`）"Wayland 客户端"，**F2 开关**（开始菜单保持
  4 行不变，避免移动被冻结的菜单几何与被它锚定的验收坐标）；内容按整数最近邻 1:1/2x 显示 surface、
  页脚显示 `WxH ・ scale ・ commit` 与"客户端 N #i WxH"（多客户端可观测）；无客户端时显示提示卡，
  **不回退 Logo**（"没有客户端"要看得见）。窗口层缓存键混入 commit 计数，客户端再 commit 即重栅格化。
- **视觉打磨（基线本轮重生）**：壁纸加顶部冷光晕 + 六环整数晕影（亚克力采样源同步），伪 3D 图标加
  内描边/侧棱光/底部反光，窗口加 2 px accent 身份条 + 玻璃内高光 + 22px 倒角控制钮，任务栏圆角
  按钮/圆角活跃下划线/顶部发丝高光，开始菜单圆角行。`docs/baseline/base_gui.png` 已按新外观重生，
  门禁仍然 **0 像素**越界；token 与硬约束写在 `docs/gui-visual-spec.md`。
- **修的真 bug**（现象 → 根因）：
  - 关窗后画面残留旧窗口 → 动画计数在快照之后才推进，SNAP 记成"已关闭"而画的是"还在淡出"，
    下一帧 diff 认为无需重绘；改为**快照在动画计数推进之前**拍摄。
  - 被节拍推迟的 present 丢 damage → 被下一帧取代后那份矩形从未 blit；改为 **ACCUM 累积到真正上屏**。
  - `blit_logo_region` 绕过 `Surface::clip` → 写到自己 rect 之外污染相邻像素（oracle 抓到 px=45 级差异）；
    加 `in_clip()` 判断。
  - `draw_live` 心跳点相位与活数据刷新不同帧 → 把喂给它的时钟钉在 `live_tick*1000`，既保持观感又让
    oracle 能验证该区域。
  - **`mmap(addr=NULL)` 二次映射覆盖前一次 PTE**（memfd A 24576B 与 B 64000B 落到重叠区间，透过 A 读到
    B 的数据）→ 新增 `user_map_alloc()` 单调下降游标，memfd 与匿名两条分支都从游标取窗口
    （munmap 不还窗口，作为已知限制记录）；`wltwo` 把它变成常驻断言（不重叠 + 第一次映射数据未变）。
- **验收（同一份最终 ISO 真跑）**：静态 **21/21**、交互 **13/13**、外壳 **55/55**、交换链 **30/30**、
  合成器 **23/23**、C 桌面应用/任务栏 **9/9**、桌面 **19/19**、应用内容 **25/25**、Logo **14/14**、
  Wayland 服务端 **28/28**、协议 **29/29**、多客户端 **40/40**、wlshow **9/9**、Wayland 窗口 **11/11**、
  wlprobe **14/14**、GUI 中文 4/4、图片查看器 4/4、编辑器 5/5、unix **18/18**、shm **18/18**、
  fdpass **21/21**，两套外观门禁 **0 像素**，开机自检 **16/16**，符号 **1421 全局 / 0 冲突（144 对象）**。
  产物：`kernel.elf` 6,512,328 B、`sutureos.iso` 23,631,872 B
  （sha256 `828fcd13ffe92fc2dbfe894a2da8917f9d78a6c73731e1db9eee23419aef0a81`，未发布）。
- **已知限制**：没有真 vsync 源（60 Hz 是 HPET 墙上时钟网格，present 是同步 blit，"对齐"只保证不早于
  槽边界）；`dropped` 是软件推断（错槽/被取代帧，空闲期不计）；oracle 是抽样时点（≤20 damage 帧 +
  结构性变化，非每帧）；damage 合并 ≤6 块、满了退化成包围盒（偏多但不丢）；最大化/还原 4 帧过渡仍整屏；
  3-tick 节奏下三缓冲轮转罕见（`deferred=0 carry=0`，第三缓冲主要作状态机/oracle 脚手架）；
  `wl_keyboard.keymap` 是 NO_KEYMAP（内核无 XKB 数据）；键盘第一拍可能先发一条 key 再发 enter；
  `wl_pointer` 坐标被夹进 surface（无窗口命中测试）；region/subsurface 只记录不合成；连接上限 4、
  surface 上限 320×200；`mmap` 窗口不回收。

## [v0.59.0-alpha]

### 桌面换代：`startgui` 改为 Rust 桌面外壳 + 最小 Wayland 服务端

- **`startgui` 现在启动 Rust 桌面外壳**（圆角窗口 + 轻亚克力 + 任务栏 + 开始菜单 + 伪 3D 应用图标）；
  原 C 桌面完整保留为 **`startgui-classic`**（`startgui test` 仍走它的指针自检，Rust 未链接时如实回退并打日志）。
  启动方式未变：滚动英文日志 → 系统名 banner → 黑底白字终端 → 显式输入 `startgui`。
- **视觉方向落地**（用户 2026-11-21 批准）：拟物化伪 3D 应用图标——开始菜单 22px、窗口标题栏 14px，
  纵向渐变盘 + 顶部高光 + 底部暗边 + 投影，四个应用各自 accent（蓝/青/橙/粉）；标题栏加 accent 下划线。
- **Logo 透明通道修复**：`scripts/mklogo_assets.py` 曾用 `convert('RGB')` 丢掉 alpha，机上每个 Logo
  都垫着一块白色方块；现在生成 0xAARRGGBB 并在外壳里 alpha 混合（不透明像素与 PNG 完全一致、
  透明像素 0 个纯白、透明区均值跟随背景）。
- **键盘输入队列**：一帧里从 8042 读到的多个按键不再只保留最后一个（修复快速连打丢字，实测 "hello"→"hllo"）。
- **每窗真实应用内容**：系统设置三行设置项、任务管理器实时 uptime/CPU% + 两条进度条、
  图片查看器棋盘格 + 真实 48px Logo 3× + 文件名标注、文本编辑器三行带行号代码 + 光标块。
- **最小 Wayland 服务端**：named AF_UNIX 端点（bind/connect，int 0x80 号 15/16）+ wl_display/
  wl_registry/wl_callback/wl_compositor/wl_surface/wl_shm/wl_shm_pool/wl_buffer/wl_seat 子集；
  ring-3 `run wlclient` 用 SCM_RIGHTS 交付 memfd，commit 时服务端从 memfd 读像素并算 FNV-1a；
  新增 `wlshow` 命令把最后 commit 的 wl_surface 整屏呈现（整数最近邻缩放 + accent 边框）。
- **外观基线换代**：新桌面冻结为 `docs/baseline/base_gui.png`，C 桌面基线迁到
  `docs/baseline/base_gui_classic.png`；`gui_appearance_check.py` 支持 `--profile new|classic`。
- 验收：桌面 **19/19**、外壳 **55/55**、应用内容 **25/25**、Logo **14/14**、Wayland 服务端 **28/28**、
  wlshow **9/9**、静态 **21/21**、交互 **13/13**、C 桌面 **9/9**、两套外观门禁 **0 像素**、
  自检 **16/16**、符号 **1405 / 0 冲突**。
- 产物：`kernel.elf` 6,400,672 B、`sutureos.iso` 23,410,688 B（版本号仍 `0.58.0-alpha`，未发布）。

### 新 GUI（Rust 外壳）第二轮：阴影合成、窗口内键盘焦点、真实过渡

- 修复窗口阴影变成黑色硬边（v0.46 起层缓存把阴影烘在黑色背景上，窗周实测 (0,0,0)）：
  阴影改为按距离查表的 8 层像素环，逐帧 alpha 合成到场景，层缓存只保留不透明窗体，
  圆角 AA 用所在位置的壁纸预填。验收断言：阴影带 == 壁纸 × (1-α)
  （band (85,82,196) vs 期望 (85,82,196)）、上层窗口阴影正确压暗下层窗口体
  （shaded (136,107,216) vs body (148,118,237)）。
- 新增窗口内键盘焦点与可编辑行：点击窗口取得焦点，可打印字符进入该窗口的输入行，
  `Enter` 提交（串口 `[gui-shell] input win=N text=...`）、`Backspace` 退格、
  `Tab` 在可见窗口间循环焦点（`focus cycle N`）；输入行只在焦点窗口内绘制，
  窗口层缓存保持静态。
- 最大化/还原改为真正的几何过渡：4 帧内把窗口体层最近邻采样到插值矩形
  （几何立即到目标，点击命中不受动画影响），结束后接原有 3 帧淡入；
  `scale begin` / `scale N` / `scale done` 可验收。
- 关机键 `S` → **`F10`**（外壳现在接受可打印文本，必须把 `S` 留给窗口输入）。
- 验收：外壳 **55/55**（新增阴影 2、Tab 焦点 1、过渡 3、键盘输入 3、确定性最小化 1）；
  `logo_acceptance` **12/12**（改用 F10）；静态 **21/21**、交互 **13/13**、C 桌面 **9/9**、
  外观门禁 0 像素。C 桌面与冻结的启动呈现未改动。
- 版本号推进到 `0.58.0-alpha`（未发布）。

### 新 GUI（Rust 外壳）与 Logo 资产（上一轮，未发布）

- 修复 `guishell` 关闭按钮点击路由：点击命中改用点击坐标而非当前指针，z 序改为单调计数器
  （菜单启动与聚焦同帧不再产生相同 z），关闭按钮现在稳定生效；外壳验收 **42/42**。
- 新增 `scripts/mklogo_assets.py`：把 `logo/` 尺寸阶梯编译成 `kernel/gui/logo_assets.c`
  （24px 开始按钮图标、48px 开始菜单图标、768px 关机动画图；运行时不解码 PNG）。
- `guishell` 开始按钮与开始菜单头部改用真实 Logo，逐像素验收：24px 图标 0/576 像素差异，
  48px 图标 0/2304 像素差异。
- 新增 `S` 键关机动画（v0.58.0 起改为 `F10`，因为外壳开始接受窗口文本输入）：暗化桌面 → 显示 768px Logo → 3×3 分块逆序收起 → ACPI S5 关机；
  `scripts/logo_acceptance.py` **12/12**（含 QEMU 真关机）。
- C 桌面与启动呈现不变：`gui_baseline_shot` 动态矩形外 **0 像素**；自检 **16/16**；
  `symbol-scan` 1385 符号 / 0 冲突。

## [v0.57.0-alpha]

**十二域移植收尾：补齐文件系统、USB HID、虚拟显示、音频、DHCP/DNS 与自写 BIOS 引导链等能力（全部真机 QEMU 验收）。**

### 新增

- 自写 64 位 BIOS 引导链（MBR → stage2 → long mode），与 Limine 共用同一 `kernel.elf`；`selfboot_acceptance` 25/25。
- 真实 HPET、HPET 校准 LAPIC 定时器、通用时基 `time_source`（`hpet_acceptance` 13/13、`time_source_acceptance` 10/10）。
- 文件系统：ext4 只读（44/44 + 宿主 217/217）、VimtuFS2 只读（62/62 + 173/173）、OS67 Minix-v1 只读（14/14 + 128/128）、MayFS 可写（27/27 + 42/42 + recovery 13/13）；合成 procfs（9/9）与 sysfs（9/9）。
- 存储/外设：USB HID 键盘鼠标 + 热插拔（14/14）、SB16 + 8237 DMA（23/23）、AC'97 输出音量（7/7）、HDA 输出音量（9/9）。
- 图形：virtio-gpu 2D（27/27）与 VMware SVGA II 2D（34/34），均为显式 opt-in、默认启动不触碰。
- 网络：DHCP 客户端 + DNS 解析（17/17）。
- 文档：`docs/porting-domains-report.md`、`docs/porting-final-summary.md`、`docs/porting-source-map.md`（64 个候选来源状态表）、双语 README。

### 修复

- `moos_intr` 自检长期 13/14：中断处理对异常向量重复计数；删除重复计数后开机自检 16/16。
- procfs 所有读取被拒：`VFS_O_RDONLY` 位掩码把只读打开误判为写；改为按 `mode = flags & 3` 只拒绝 WRONLY/RDWR。
- DHCP/DNS 永远超时：`net_recvfrom(MSG_DONTWAIT)` 在 `net_dgram_recv()` 之前返回 `-EAGAIN`，轮询路径不驱动 RX 环；改为自行 `net_poll()` 并有界等待。
- USB HID 描述符解析失败：EHCI qTD token 的剩余字节在 bits 30:16，且 HID report descriptor 需 `bmRequestType=0x81`。
- SB16 不发声：`0xC0` 单周期 DMA 命令必须带 format 字节，且方波累加器需 `+= 2*freq`；DMA 缓冲需独立 64 KiB 对齐段（24 位地址总线）。
- FAT32 `sync` 未真正刷盘：补 `blk_flush()`。
- mmap 失败路径可能映射物理页 0：改为回滚并返回 `-ENOMEM`；munmap 回收非 memfd 帧。

### 验收

`selfboot 25/25 · hpet 13/13（自检 16/16）· time_source 10/10 · procfs 9/9 · sysfs 9/9 · sb16 23/23 · ac97 音量 7/7 · hda 音量 9/9 · usb_hid 14/14（存储 7/7）· virtio-gpu 27/27 · vmsvga 34/34 · dhcpdns 17/17 · ext4 44/44 + 宿主 217/217 · vimtufs2 62/62 + 宿主 173/173 · os67fs 14/14 + 宿主 128/128 · mayfs 27/27 + 宿主 42/42 + recovery 13/13 · GUI 外观 0 像素 · symbol-scan 1381 符号 0 冲突`

### 已知限制

见 `docs/release-notes-v0.57.0-alpha.md` 的「已知限制」一节；要点：UEFI 启动未验证、virtio-gpu/vmsvga 仅 2D 且上限 1024×768、ext4/VimtuFS2/OS67FS 只读、MayFS 单文件上限 4095 字节、部分驱动仅 QEMU 验证。

## [v0.56.0-alpha]

**四个 Wayland 前置能力首次从 ring 3 跑通：wlprobe 探针（14/14）。**

### Added
- `user/apps/wlprobe.c`：ring-3 探针（socketpair → memfd → MAP_SHARED → SCM_RIGHTS）。
- `kernel/syscall/int80.c`：探针 ABI 号 10..14（socketpair/memfd/map_shared/send_fd/recv_fd）。
- `kernel/syscall/ring3.c`：登记 `wlprobe` blob；`scripts/wlprobe_acceptance.py` 验收。

### Verification
- `wlprobe` **14/14**；回归：unix 18/18、shm 18/18、fdpass 21/21、外壳 42/42、静态 21/21、
  交互 13/13、C 桌面 9/9、FAT32 宿主 20/20、内核 13/14。

### Limits
- 探针 ABI 而非 POSIX（无 sockaddr/bind/listen/accept/完整 msghdr）；长度打包、单次 ≤4 KiB/≤1 fd；
  描述符无 refcount；VFS fd 不可传；最小 wl server 与替换 C 桌面未开始。

## [v0.55.0-alpha]

**Wayland 第三块前置：SCM_RIGHTS（socket 上传 fd，验收 21/21）——四个内核前置至此全部落地。**

### Added
- `kernel/ipc/scm_fd.c/.h`：描述符队列 + `scmfd_selftest`。
- `kernel/syscall/syscalls.c`：`sendmsg`(46)/`recvmsg`(47)，解析/回填 SCM_RIGHTS cmsg。
- `kernel/shell/shell.c`：`fdpass` 命令；`scripts/fdpass_acceptance.py` 宿主验收。

### Verification
- `fdpass_acceptance` **21/21**；`unix_acceptance` 18/18、`shm_acceptance` 18/18；
  回归：外壳 42/42、静态 21/21、交互 13/13、C 桌面 9/9、FAT32 宿主 20/20、内核 13/14。

### Limits
- 描述符沿用编码号、无 refcount、VFS fd 不能传；sendmsg 数据/iovec/fd 数量上限；
  用户态 ftruncate(memfd) 未接线；自检在 ring 0；ring-3 夹具、最小 wl server、替换 C 桌面未开始。

## [v0.54.0-alpha]

**Wayland 第二块前置：memfd + MAP_SHARED（共享内存自检 18/18）。**

### Added
- `kernel/ipc/memfd.c/.h`：memfd 对象（号段 300+）、`memfd_resize`、`memfd_map/unmap`（共享物理页）、
  `memfd_read/write`、`memfd_selftest`。
- `kernel/syscall/mem.c`：`sys_memfd_create`(319)、`sys_mmap`(9) 的 `MAP_SHARED` + memfd 路径。
- `kernel/shell/shell.c`：`shmtest` 命令；`scripts/shm_acceptance.py` 宿主验收。

### Verification
- `shm_acceptance.py` **18/18**（两处映射双向可见、无越界）；回归：`unix_acceptance` 18/18、
  外壳 42/42、静态 21/21、交互 13/13、C 桌面 9/9、FAT32 宿主 20/20、内核 13/14。

### Limits
- 无 SCM_RIGHTS；memfd fd 未进描述符表；用户态 ftruncate 未接线；4×64 页上限；
  自检在 ring 0；最小 wl server 与 ring-3 夹具未开始。

## [v0.53.0-alpha]

**Wayland 前置第一步：AF_UNIX socketpair + poll(2)（内核自检 15 项、宿主验收 18/18）。**

### Added
- `kernel/ipc/unix_socket.c/.h`：socketpair（双向环形缓冲、EOF/EPIPE/EAGAIN 语义）与 poll 就绪查询。
- `kernel/syscall/syscalls.c`：Linux 号 `socketpair=53`、`poll=7` 注册 + fd 表接入 + 用户指针校验。
- `kernel/main/kmain.c`：启动日志 `[syscall] AF_UNIX socketpair + poll registered (2)`。
- `kernel/shell/shell.c`：`unixtest` 命令；`scripts/unix_acceptance.py` 宿主验收。

### Verification
- `unix_acceptance.py` **18/18**；回归：外壳 42/42、静态 21/21、交互 13/13、C 桌面 9/9、
  FAT32 宿主 20/20、内核 13/14、rust core PASS。

### Limits
- 无 SCM_RIGHTS / memfd / MAP_SHARED / bind-listen-accept；poll 非真阻塞；仅 AF_UNIX stream；
  无 ring-3 夹具；最小 wl server 未开始；C 桌面仍是 startgui。

## [v0.52.0-alpha]

**过渡动画补齐：开始菜单 2 帧淡入、最大化/还原 3 帧淡入；拖动底纹锚点固定（落点校准一次）；验收 42/42。**

### Added
- `rust/suture-gui/src/shell.rs`：`menu_intro`（菜单淡入 + 空闲判据）、最大化/还原复用 intro 淡入、
  `Win.ax/ay` 固定玻璃锚点、拖动结束移动到落点并重新栅格化一次。
- `scripts/slint_gui_shell_acceptance.py`：扩到 42 项。

### Verification
- 外壳 **42/42**；拖动重绘 4–9 ticks（典型 6）；窗口阶段 205 ticks/30 帧；
  回归：静态 21/21、交互 13/13、C 桌面 9/9、外观 0 像素、内核 13/14。

### Limits
- 过渡是整块叠暗（非缩放/滑动）；落点重栅格化一次（~40 ms）；层不透明；无 vsync；
  时区写死 +08:00；键盘只在菜单内；Wayland 前置与替换 C 桌面未开始。

## [v0.51.0-alpha]

**窗口层与位置解耦：拖动 = 纯 blit（5–7 ticks / 50–70 ms），窗口阶段 280→205 ticks；验收 40/40。**

### Added
- `rust/suture-gui/src/shell.rs`：`Win.sox/soy` + `frosted_at()`（磨砂采样锚点）、`draw_window_shadow()`、
  `render_window_layer()`（按 home 锚点渲染含阴影的层）、`composite_window_layer()`（行 memcpy 贴层）、
  `layer_key()`（只含 w/h/slot），松手时按新位置重新锚定。

### Verification
- 外壳 **40/40**；拖动重绘稳态 **5–7 ticks**；回归：静态 21/21、交互 13/13、C 桌面 9/9、
  外观 0 像素、内核 13/14。

### Limits
- 磨砂按 home 锚点采样（拖动中固定、落点重新锚定）；层不透明（重叠时阴影带内为变暗壁纸）；
  无 vsync；最大化/还原与菜单无动画；时区写死 +08:00；Wayland 前置与替换 C 桌面未开始。

## [v0.50.0-alpha]

**图层合成器第一刀：拖动复用窗口层 + 任务栏层缓存 + 部分呈现 + 采样校验和；拖动重绘 ≈117 ms → 60–80 ms；验收 40/40。**

### Added
- `rust/suture-gui/src/shell.rs`：`drag_reuse`（拖动中 blit 窗口层，拖动结束强制终点重绘）、
  `taskbar_key()/blit_taskbar()/save_taskbar()`（任务栏整条缓存）、拖动时只呈现旧/新矩形、
  校验和每 8 像素采样、`drag repaint` 分段日志。
- `scripts/slint_gui_shell_acceptance.py`：扩到 40 项。

### Verification
- 外壳 **40/40**；拖动重绘稳态 **6–8 ticks（60–80 ms）**，任务栏 38→20 ticks/30 帧；
  回归：静态 21/21、交互 13/13、C 桌面 9/9、外观 0 像素、内核 13/14。

### Limits
- 拖动中磨砂底纹停在起点（合成器语义，松手后校准）；无 vsync，仍有滞后；任务栏缓存键未含标题；
  最大化/还原与菜单无动画；时区写死 +08:00；Wayland 前置与替换 C 桌面未开始。

## [v0.49.0-alpha]

**关闭/最小化 2 帧淡出（延迟执行）+ Slint 路线定稿（长期自写渲染器）；验收 38/38。**

### Added
- `rust/suture-gui/src/shell.rs`：`begin_act()` + 关闭/最小化前 2 帧淡出，动作延迟到动画结束后执行
  （`anim minimize/close` → `anim done`），动画期间不跳过空闲帧。
- `docs/slint-route-decision.md`：Slint 卡点证据、软浮点代价、自写渲染器达标数据与重新评估条件。
- `scripts/slint_gui_shell_acceptance.py`：扩到 38 项。

### Verification
- 外壳 **38/38**；`profile/30 ... win=282 bar=28`（未回退）；
  回归：静态 21/21、交互 13/13、C 桌面 9/9、外观 0 像素、内核 13/14。

### Limits
- 淡出为整块压暗；最大化/还原与菜单无动画；拖动仍重建窗口缓存（图层合成器 B36 待做）；
  时区写死 +08:00；圆角整数查表；键盘只在菜单内。

## [v0.48.0-alpha]

**窗口打开 3 帧淡入 + 任务栏本地时钟（UTC+08:00，每分钟刷新）；验收 37/37。**

### Added
- `rust/suture-gui/src/shell.rs`：`intro_frames/intro_idx` + 窗口打开淡入（淡入期间不跳过空闲帧）。
- `kernel/gui/slint_bridge.c`：`clock_local_from_utc()`（固定 +08:00）、启动日志
  `clock utc=.. local=.. (+08:00)`、每 6000 tick 刷新 `clock update local=..`。
- `scripts/slint_gui_shell_acceptance.py`：扩到 37 项。

### Verification
- 外壳 **37/37**；`profile/30 ... win=213`（v0.47 280，未回退）；
  回归：静态 21/21、交互 13/13、C 桌面 9/9、外观 0 像素、内核 13/14。

### Limits
- 只有打开窗口有淡入；关闭/最小化/最大化无动画；淡入是整块压暗；时区写死 +08:00；
  拖动仍重建窗口缓存（图层合成器未开始）。

## [v0.47.0-alpha]

**掐掉圆角 AA 的软浮点 `sqrt`（覆盖率查表）：frosted 165→17 ticks/4 次绘制，窗口阶段 916→280 ticks/30 帧，整屏重绘 ≈330→117 ms；验收 35/35。**

### Fixed
- `rust/suture-gui/src/shell.rs`：`CORNER_COV[16][16]` 预计算圆角覆盖率，圆角带不再 per-pixel 调用
  `fsqrt`（无 SSE 目标上每次都是软浮点调用）；内部区域纯整数循环。

### Added
- 分段计时日志 `[gui-shell] wsplit shadow=/frosted=/chrome= ticks (x4)` 常驻，供后续性能对比。

### Verification
- 外壳 **35/35**；`frosted=16`（v0.46 `173`）、`win=280`（v0.46 `916`）；
  回归：静态 21/21、交互 13/13、C 桌面 9/9、外观 0 像素、内核 13/14。

### Limits
- 圆角按整数像素中心查表（1 px 级精度）；整屏重绘仍 ~117 ms（下一步：图层合成器）；
  默认两窗口重叠处不缓存；时钟 UTC 只读一次；键盘只在菜单内；无过渡动画。

## [v0.46.0-alpha]

**窗口层缓存（几何键，含阴影）：窗口阶段 1416→916 ticks/30 帧（−35%）；修掉循环帧数上限与一条靠错因通过的断言；验收 35/35。**

### Added
- `rust/suture-gui/src/shell.rs`：`win_key()`/`blit_window_cache()`/`save_window_cache()`；命中即 blit，
  否则重画回填；profile 增加 `full/hit/miss`。
- `scripts/slint_gui_shell_acceptance.py`：扩到 35 项。

### Fixed
- 外壳循环安全网 `frames > 2400` → `20000` + 15 分钟上限（快帧路径会让旧上限在验收中途触发）。
- `closed window is gone` 断言改为与启动前基线比较（旧 `<85` 实为壁纸亮度）。

### Verification
- 外壳 **35/35**；`profile/30: full=30 hit=27 miss=27 win=916 bar=97`（v0.45 win=1416）；
  回归：静态 21/21、交互 13/13、C 桌面 9/9、外观 0 像素、内核 13/14。

### Limits
- 默认两窗口互相重叠 → 重叠不缓存；拖动/最大化每帧重建；整屏重绘 ~330 ms（TCG 混合 ≈80 ns/px）。
  下一步：图层合成器。

## [v0.45.0-alpha]

**指针移动快路径：光标从场景缓存分离、直接合成进 framebuffer；指针移动 2–4 → 13–14 fps；验收 34/34。**

### Added
- `rust/suture-gui/src/shell.rs`：`FRAME` 只存不含光标的场景；`blit_rect()`/`draw_cursor()`/`hover_code()`；
  纯指针移动走 fast path（恢复旧/新光标矩形 + 画箭头，日志 `cursor: fast path frames=N`）。
- `scripts/slint_gui_shell_acceptance.py`：扩到 34 项。

### Verification
- 外壳 **34/34**；串口心跳 30 帧 2150–2310ms → **13.0–14.0 fps**；回归：静态 21/21、交互 13/13、
  C 桌面 9/9、外观 0 像素、内核 13/14。

### Limits
- 快路径只覆盖纯指针移动；悬停切换/拖动/窗口开关仍整屏重绘 ~2 fps；光标形状固定；
  场景缓存 1024x768；时钟 UTC 只读一次；键盘只在菜单内。

## [v0.44.0-alpha]

**任务栏真实 RTC 时钟（UTC，内核点阵绘制；原写死 12:00）；外壳验收 33/33。**

### Added
- `kernel/gui/slint_bridge.c`：从 `rtc_now_epoch()`/`rtc_format_epoch()` 解析 `HH:MM`，日志
  `[gui-shell] clock=HH:MM`，经新参数 `clock_hhmm` 传给 Rust。
- `rust/suture-gui/src/shell.rs`：用 `font8x16` 逐字符绘制真实时间；页脚版本 v0.44。
- `scripts/slint_gui_shell_acceptance.py`：扩到 33 项。

### Verification
- 外壳 **33/33**（clock=11:09 UTC）；回归：静态 21/21、交互 13/13、C 桌面 9/9、外观 0 像素、内核 13/14。

### Limits
- 时钟 UTC、只读一次；交互仍整屏重绘 ~2 fps；键盘只在菜单内；无过渡动画。
- **失败并回退**：脏矩形局部重绘（菜单区域变黑）、软件光标快路径（拖拽/点击失效）——根因见路线图 B30。

## [v0.43.0-alpha]

**开始菜单可用键盘：↑/↓ 选择、Enter 启动（与鼠标共用 launch 路径）；外壳验收 32/32。**

### Added
- `kernel/gui/slint_bridge.c`：shell 循环把最后一个 make-code 按键传入 Rust（`shell_step(..., now_ms, key)`）。
- `rust/suture-gui/src/shell.rs`：菜单键盘导航（↑0x48/↓0x50/Enter0x1C，循环选择、`menu sel N`/`menu enter N`），
  `launch_window()` 统一鼠标与键盘启动路径，选中项独立底色。
- `scripts/slint_gui_shell_acceptance.py`：扩到 32 项。

### Verification
- 外壳 **32/32**（menu sel 1/2、menu enter 2 + launch 2 + 窗口 124.6）；回归：静态 21/21、交互 13/13、
  C 桌面 9/9、外观 0 像素。

### Limits
- 键盘只在菜单内；一次只传最后一个按键；无过渡动画；**脏矩形局部重绘尝试失败已回退**（菜单区域变黑），
  交互帧率仍约 2 fps。

## [v0.42.0-alpha]

**桌面外壳可用：4 个窗口、开始菜单启动应用、关闭按钮、空闲跳帧；验收 30/30。**

### Added
- `rust/suture-gui/src/shell.rs`：窗口 2→4；菜单行启动/恢复/聚焦窗口；关闭按钮（任务栏按钮消失、焦点移交）；
  z 序排序；空闲跳帧（状态指纹不变即跳过整帧）；页脚版本 v0.42。
- `scripts/slint_gui_shell_acceptance.py`：扩到 30 项（菜单启动、关闭、空闲跳帧、取消最大化）。

### Verification
- 外壳 **30/30**（启动窗口亮度 124.6、关闭后 0.0、idle 跳帧日志、双击最大化/还原、ESC 退出、无 PANIC）；
  回归：静态 21/21、交互 13/13、C 桌面 9/9、外观 0 像素、内核 13/14。

### Limits
- 交互时整屏重绘（~2 fps，脏矩形未做）；菜单启动窗口内容占位；关闭无确认；无过渡动画。

## [v0.41.0-alpha]

**新渲染器接管桌面外壳：两个窗口 + 任务栏（开始/窗口按钮/时钟）+ 开始菜单；拖动、最小化/恢复、
双击最大化全部可用；验收 23/23。**

### Added
- `rust/suture-gui/src/shell.rs`：窗口状态机、任务栏命中、开始菜单、拖动与双击判定；窗口/任务栏/菜单
  用 256x192 模糊壁纸做真磨砂（整数坐标映射）；双缓冲呈现；整数 `rect_fill` 快路径。
- `kernel/gui/slint_bridge.c`：`slint_gui_run_shell()`；shell 命令 `guishell`。
- `scripts/slint_gui_shell_acceptance.py`（23 项，真 QMP 鼠标/键盘 + 像素断言）。

### Verification
- 外壳 **23/23**（拖动/最小化/恢复/双击最大化/开始菜单/退出）；回归：静态 21/21、交互 13/13、
  C 桌面 9/9、外观门禁 0 像素、内核 13/14；帧时间 1.9s → ~0.5s（TCG）。

### Limits
- 约 2 fps、无脏矩形；窗口内容占位；菜单项不可点；无过渡动画；不与 C 桌面共享状态。

## [v0.40.0-alpha]

**新渲染器活了：鼠标悬停高亮、点击涟漪、箭头光标、面板淡入；交互验收 13/13。**

### Added
- `kernel/gui/slint_bridge.c`：`slint_gui_run_interactive()`（轮询 PS/2 鼠标/键盘、每帧一帧渲染、30fps
  有界自旋、ESC 退出、帧数上限）；`guislint` 画完静态帧后进入交互循环。
- `rust/suture-gui/src/lib.rs`：`suture_gui_interactive_step()`、场景缓存（3 MiB .bss，一次渲染多帧复用）、
  `suture_gui_cache_seed()`；动效（淡入/悬停高亮+蓝色指示条/点击涟漪）。
- `swrast.rs`：`cursor()` 箭头光标。
- `scripts/slint_gui_interactive_acceptance.py`：真 QMP 鼠标/键盘 + 像素断言（13 项）。

### Verification
- 交互 **13/13**（hover row 0/1、click at、涟漪 6400px、光标 528px、ESC 退出、无 PANIC）；
  静态像素 **21/21**；C 桌面 9/9、外观门禁 0 像素、内核 13/14。

### Limits
- 仅两行列表可交互；无 vsync/双缓冲（可能撕裂）；场景缓存限 1024x768；无键盘焦点；仍是 prototype。

## [v0.39.0-alpha]

**轻亚克力：面板/卡片显示真正被模糊的背景（可分离 box blur），验收 21/21。**

### Added
- `rust/suture-gui/src/swrast.rs`：`acrylic_blur()` 两遍可分离 box blur，临时缓冲只覆盖模糊矩形（≈0.85 MiB .bss）；
  通道分别累加再打包（打包值求和的进位会造成通道串扰，第一版因此出现彩色条带）。
- 场景：面板 r=18、卡片 r=14 先模糊背景再叠半透明填充；模糊只写面板内部（外部只读），投影保持不变。

### Verification
- `scripts/slint_gui_acceptance.py` **21/21**：面板内背景硬边最大跳变 2、面板外 177、面板叠色对比；
  原 18 项（圆角/半透明/假阴影/伪 3D/5 项字形）保持通过；C 桌面 9/9、外观门禁 0 像素、内核 13/14。

### Limits
- 静态单帧模糊（无动态背景重算）；半径固定、无分层/噪点；模糊上限 1024x480 硬编码；仍静态样板帧。

## [v0.38.0-alpha]

**新渲染器接上文字：中文（GB2312 16×16）与英文（8×16）驱动自内核既有字体资产，
字形逐像素验收 18/18。**

### Added
- `rust/suture-gui/src/swrast.rs`：`text()`（UTF-8 解码、逐字符取字形、按 scale 最近邻放大、alpha 合成）。
- `kernel/gui/slint_bridge.c/.h`：`slint_bridge_ascii/cjk/cjk_ready` 把 `font8x16` 与 cjk16 位图交给 Rust，
  不做字体复制。
- 样板场景文字：标题/副标题/两行列表/卡片两行；移除与文字重叠的占位条。

### Verification
- `scripts/slint_gui_acceptance.py` **18/18**：设 hit=232、圆 hit=83、账 hit=74、个 hit=25（miss 全 0），
  原 13 项像素检查保持通过；C 桌面 9/9、外观门禁 0 像素、内核 13/14。

### Limits
- 仅 GB2312 + ASCII 32..126；最近邻放大；无换行/裁剪/排版；仍静态样板帧。

## [v0.37.0-alpha]

**GUI 重做第一步：新风格第一帧原型合入主仓（Rust 软件光栅器）+ `--gc-sections` 减重。**
`guislint` 把一张"圆角 + 轻亚克力 + 微透叠层 + Fluent 底 + 拟物化伪 3D 图标"的静态样板画进
framebuffer，像素断言 13/13；C 桌面与启动呈现零改动。

### Added
- `rust/suture-gui/`（no_std staticlib, `x86_64-unknown-none`）：`swrast.rs` 软光栅器（圆角/渐变/alpha/
  4 层假阴影/伪 3D 高光）+ 平台适配 `lib.rs`。
- `kernel/gui/slint_bridge.c/.h` + shell `guislint` 命令（画一帧并保持，ESC/10s 返回终端）。
- `scripts/build.py`：417 个 Rust 对象提取 + `@link.rsp` + `--gc-sections`（4,956,200 → 3,364,744 B）。
- `scripts/slint_gui_acceptance.py`（13 项）、`docs/screenshots/slint-prototype-v0.37.0.png`。

### Verification
- slint_gui **13/13**（圆角 |d| 69/67/73/107、半透明 |d| 196、假阴影 68.3→89.3→102.0、图标高光 223.4）；
  C 桌面 apps_taskbar 9/9、外观门禁 0 像素、内核 13/14、`[rust] core` PASS、FAT32 21/21。

### Limits
- 手写光栅器而非 Slint（Slint render 卡死/Text panic，`--features slint` 可复现）；无文字/动效/输入；
  无真模糊；只支持 32bpp；Rust GUI 仍 ring 0；Wayland 前置未做。

## [v0.36.0-alpha]

**系统升级（只做覆盖）+ Rust 系统层第一步。**

### Added
- `kernel/install/installer.c`：`installer_upgrade()` —— 按内容找装好的系统卷（`/SUTUREOS/INSTALLED`），
  从 ISO 覆盖 `/kernel.elf`、`/limine-bios.sys`、重新生成 `/limine.conf`，重刷 MBR + Limine stage2，
  写 `/SUTUREOS/VERSION`；`/etc`、`/home`、`/root`、`/SUTUREOS/PERSIST` 一律不动；复用 bulk 写模式加速。
- `shell.c`：`upgrade` 命令（root）。
- `rust/suture-core`（no_std staticlib, `x86_64-unknown-none`）+ `kernel/rust/probe.c`（weak 回退 + 探针）
  + `scripts/build.py` 提取 ar 成员链接（GNU 长名表 `//` + `/NNN`）。
- `scripts/upgrade_acceptance.py`（四阶段，11 项）。

### Verification
- upgrade **11/11**：装 v0.35 → 升级到 v0.36 → 宿主 `/KERNEL.ELF` 与 `build/kernel.elf` 逐字节相同、
  PERSIST marker 保留 → 只挂盘启动 banner `0.36.0-alpha` 且 marker 仍在、无 PANIC。
- Rust 核心：`[rust] core v10000 linked, selftest=2171600cbe2b2b8c expected=... PASS`。
- 回归：内核 13/14、FAT32 21/21、apps_taskbar 9/9、GUI 外观门禁 0 像素。

### Limits
- 覆盖式升级（无回滚/签名/版本校验）；`/etc` 模板不更新；仅 BIOS/MBR+Limine；需 ISO 启动；
  Rust 核心只验证链接与 ABI（Slint/Smithay 未接入）；既有 ATA 偶发超时（重跑即过）。

## [v0.35.0-alpha]

**数据持久化：安装到硬盘后 `/etc`、`/home`、`/root` 双向镜像到系统卷 `/SUTUREOS/PERSIST`，
开机恢复、sync/shutdown/reboot/退出 GUI 时落盘，重启不再丢数据。三阶段验收 32/32。**

### Added
- `kernel/fs/persist.c/.h`：`persist_detect/restore/flush`，VFS 递归双向镜像（有界），flush 末尾 sync 系统卷。
- `kernel/install/installer.c`：安装时建 PERSIST 骨架并把新卷挂 `/mnt/sys` + `persist_detect()`（同一会话即生效）。
- `kernel/main/kmain.c`：开机优先从 PERSIST 恢复，旧卷退回 `/mnt/sys/etc` 播种；重建 /home、/root、/home/<user>。
- `kernel/shell/shell.c`：`sync`/`shutdown`/`reboot`/退出 GUI 前 flush；新增 `persist [flush]` 命令。
- `scripts/persistence_acceptance.py`（32 项，三阶段）、`docs/PERSISTENCE.md`。

### Verification
- persistence **32/32**（含宿主解析 PERSIST 文件 + 重启后 `su bob` 成功）；安装器 56/56；内核 13/14；
  FAT32 21/21；apps_taskbar 9/9；多用户 54/54；GUI 外观门禁 0 像素；启动呈现前 297 行逐字节相同。

### Limits
- 只复制不删除同步；有界（深≤6/目录≤64/次≤256/文件≤128KiB）；无属主元数据；非原子写；
  只镜像首个系统卷；每次全量重写；既有 ATA 偶发 flush timeout。

## [v0.34.0-alpha]

**桌面外壳第一批：应用注册表（开始菜单运行时生成）+ 固定任务栏应用 + 窗口最小化/最大化完整可用
（点任务栏按钮在还原↔最小化间切换、最大化真正改几何、m/n 快捷键）。**

### Added
- `kernel/gui/apps.c`：`g_app_registry[]`（app_id/label/pinned）+ `gui_app_registry()`。
- `kernel/gui/gui.c`：`gui_start_menu_build()` 从注册表生成菜单（运行时项数决定高度与命中）；
  任务栏改为「开始 → 固定应用（≤4）→ 运行窗口（≤6）→ 时钟/用户/FPS」，`gui_taskbar_layout()` 统一几何；
  固定按钮点击 `gui_activate_app()`；窗口按钮点击在还原↔最小化间切换。
- `gui_flip_window()` 真正实现最大化/还原（`norm_x/y/w/h` → 1024×728）；双击标题栏、标题栏按钮、`m` 共用。
- 快捷键 `m`（最大化/还原）、`n`（最小化焦点窗口）。
- `scripts/apps_taskbar_acceptance.py`（9/9）。

### Verification
- apps_taskbar **9/9**、外观门禁 0 像素（基线按要求更新）、图片查看器 PASS、编辑器 5/5、
  切换用户 13/13、任务栏旧用例 7/7、内核 13/14、FAT32 21/21。

### Limits
- 固定 ≤4、窗口按钮 ≤6、标题截断；无任务栏右键菜单；最大化纯几何；菜单最多 18 项无分页；
  GUI 大改按用户要求暂缓。

## [v0.33.0-alpha]

**ISO 变成真正的系统安装盘：`install` 终端向导真实写盘（MBR + Limine BIOS 引导 + FAT32 + 系统文件），
装完只用硬盘即可启动，安装时设的密码/用户重启后仍有效。三阶段宿主侧验收 56/56。
顺带修掉既有 FAT32「目录项首簇丢失高字节」的 bug。**

### Added
- `kernel/install/installer.c/.h`：终端安装向导（选盘/`yes` 二次确认/root 密码可空/可选普通用户）+ 真实写盘。
- `kernel/fs/fatfs_format.c`：最小 FAT32 格式化器（引导扇区/备份/FSInfo/双 FAT/根簇清零/读回校验）。
- `kernel/fs/fatfs.c`：分区偏移 `start_lba`、`fatfs_mount_auto()`（超软盘优先再扫 MBR 0x0B/0x0C/0x0E）、
  安装写盘加速（FAT 链游标/整簇写/bulk 模式）。
- `kernel/main/kmain.c`：`/SUTUREOS/INSTALLED` 标记 → 同卷挂 `/mnt/sys` 并播种 `/etc`、重跑 userdb/sudo。
- `kernel/shell/shell.c`：`install` 命令（root）。
- `scripts/installer_acceptance.py`（三阶段）：ISO 安装 → 宿主解析镜像 → 无 ISO 从硬盘启动 + `su alice`。
- `docs/INSTALLER.md`：磁盘布局、shadow 空密码语义、`/etc` 播种、限制。

### Fixed
- FAT32 目录项首簇只解析 `ent[26]`（丢 `ent[27]<<8`）→ 首簇 ≥256 的文件读错数据；装真系统才暴露
  （`/etc/passwd` 读成内核机器码）。改为 4 字节解析。

### Verification
- 安装器 **56/56**（MBR/分区/FAT32 几何/引导区与 `limine-bios-hdd.h` 逐字节/kernel sha256/limine.conf/
  `/etc` 哈希 `hashlib.pbkdf2_hmac` 重验/`/SUTUREOS/INSTALLED`）；空密码路径 `root:!:0` 亦验。
- 阶段 3 只挂硬盘启动：`[sys] installed system volume ... seeded 5 file(s)` → `su alice` 成功、`whoami`=alice。
- 回归：内核 13/14、FAT32 21/21、多用户 54/54、GUI 切换 13/13、任务栏 7/7、图查看器/编辑器 PASS、
  外观门禁 0 像素、启动呈现前 286 行逐字节相同。

### Limits
- 仅 BIOS/MBR + Limine（无 UEFI/GRUB）；单 FAT32 分区；无 LUKS/LVM/swap/包选择/网络安装；
  最小盘 35 MiB；安装 60–90 s；终端向导；无日志落盘/进度百分比；多系统共存未做；
  装到已有数据的盘会覆盖分区表（默认不选第一块盘 + `yes` 确认）。

## [v0.32.0-alpha]

**多用户：`useradd`/`userdel`/`users`/`passwd -l/-u/-d`/`login`/`su -` + GUI Switch User 对话框；
`/etc/shadow` 密码三态（哈希/空=免密/`!`=锁定）有唯一判定入口；非 root 写 `/etc`、`/root` 被拒绝。
验收 54/54（shell）+ 13/13（GUI 切换），宿主用 hashlib 重算 PBKDF2 验证哈希。**

### Added
- `kernel/security/login.c/.h`：统一认证/切换引擎（失败不改身份、清 sudo 票据、刷新提示符、
  `su -` 切 home、root 免密）；`login`/`su` 走同一实现。
- `kernel/security/userdb.c/.h`：add/remove/save（三文件重写）、uid≥1000、锁定/免密/清密码、
  密码状态 API、组表访问器。
- `kernel/shell/shell.c`：useradd/userdel/users/passwd/login 命令；`/etc`、`/root` 写保护。
- `kernel/gui/apps.c`：懒创建 Switch User 对话框；开始菜单 8 项；任务栏用户改用 `login_current_user()`。
- `scripts/multiuser_acceptance.py`、`scripts/switch_user_acceptance.py`、`docs/multiuser.md`。

### Verification
- multiuser **54/54**、switch user **13/13**、FAT32 宿主 **21/21**、sudotest **23/23**、
  任务栏 7/7、图片查看器 PASS、编辑器 5/5、内核 13/14。

### Limits
- 无 PAM/login.defs/groupadd/usermod；userdel 不删 home；上限 16；盐非 CSPRNG；
  `/etc` 保护是 shell 策略层；GUI 对话框仅键盘；开始菜单 7→8 项（GUI 测试几何已同步）。

## [v0.31.0-alpha]

**任务栏增强 + 快捷键（用户 2026-11-03 要求的界面更新）：每个窗口一个任务栏按钮（点击置顶/聚焦、
最小化可点回）、RTC 实时时钟、当前用户显示；Windows/Super 键开关开始菜单，ESC 先关菜单。
外观基线按用户要求更新（重新生成 base_gui.png），风格仍全部是 SutureOS 自绘。**

### Added
- `kernel/gui/gui.c`：任务栏窗口按钮（`gui_taskbar_windows`/`gui_taskbar_btn_rect`）、
  RTC 时钟、当前用户（`cred_euid` → `userdb_by_uid`）、任务栏点击聚焦。
- Windows/Super 键（E0 5B/5C，只认 make code）切换开始菜单；ESC 在菜单打开时只关菜单。
- `scripts/taskbar_acceptance.py`（7/7）；`docs/baseline/base_gui.png` 按用户要求重新生成；
  外观门禁新增任务栏 live 区域。

### Verification
- 任务栏渲染（按钮/时钟/用户/FPS）+ Win 键开关菜单 + 点击按钮聚焦 → 7/7 PASS；
  外观门禁动态矩形外 0 像素；图片查看器/GUI 中文/文本编辑器回归全 PASS。

### Limits
- 最多 6 个按钮、标题截断 14 字符；无右键菜单/托盘/显示桌面；时钟只有 HH:MM。

## [v0.30.0-alpha]

**SquashFS 支持多卷：FAT32 / ext2 / squashfs 三种真实文件系统全部做到一次启动多卷同时挂载。
本批收尾跑了全套回归门禁。启动呈现与 GUI 外观未变。**

### Added
- `kernel/fs/squashfs.c/.h`：`g_squashfs_fs`/`g_squashfs_mount` → `[4]` 数组 + 当前卷指针；
  `squashfs_select_volume/current_volume/volume_count/unmount_drive`；mount 返回卷槽号；
  句柄带 `vol`（所有认领点）。
- `kernel/fs/squashfs_vfs.c`：挂载点表 `g_squash_mnts[4]`，每操作选卷，unmount 按挂载点定位。
- `scripts/multivol_squashfs_acceptance.py`：双卷 + 宿主双镜像 83/83。

### Verification (full sweep on this ISO)
- 内核 13/14；FAT32 宿主 21/21 + 四自检；EXT2 多卷 12/12；SquashFS 多卷 7/7；
  USB 只读 5/5 + 写 8/8；HDA WAV 6/6；终端 CJK 10/10；GUI CJK 4/4；wget 8/8；
  文本工具 7/7；编辑器 5/5；sync 6/6；GUI 外观门禁 0 像素。

### Limits
- 卷槽 4、挂载点不可嵌套、句柄表 8+8；squashfs 只读（无 xz/zstd/xattr/>4KiB 块）；
  第二卷需在 AHCI/NVMe/VirtIO；USB 热插拔/HID 与 virtio-gpu 增强仍待做。

## [v0.29.0-alpha]

**EXT2 支持多卷（两个卷同时挂载、独立读写）；同时修掉上一轮暴露的跨卷写入 bug：
O_CREAT 写句柄漏记所属卷，导致写入落到第一个卷并覆盖其数据块。宿主双镜像验证
"卷 2 拿到写入、卷 1 一字未变"。启动呈现与 GUI 外观未变。**

### Fixed
- `kernel/fs/ext2.c`：所有句柄认领点（只读 open / O_CREAT 写 open / opendir）都记录
  `f->vol = g_cur_ext2_vol`——缺失的那一处让所有写操作都切到卷 0，串卷覆盖卷 0 的数据。

### Added
- `kernel/fs/ext2.c/.h`：`g_ext2_fss[4]` + 当前卷指针；`ext2_select_volume / current_volume /
  volume_count / unmount_drive`；`ext2_mount`、`ext2_mount_ramdisk` 返回卷槽号；句柄带 vol。
- `kernel/fs/ext2_vfs.c`：挂载点表 `g_ext2_mnts[4]` + 每操作选卷；unmount 按挂载点定位；
  VFS 写自检改用挂载点表。
- `scripts/multivol_ext2_acceptance.py`：双 ext2 卷 + 交叉写 + 宿主双镜像逐字节（含"卷 1 不得含卷 2 文本"断言）。

### Verification
- `mount ext2 4 /mnt/e2`（AHCI drive 4）→ 两卷独立 ls/cat → 写卷 2 + umount →
  宿主卷 1 写验证器 **40/40**、卷 2 fixture **35/35**、卷 2 变化 48 字节、卷 1 无卷 2 文本
  → **12/12 PASS**；内核 13/14、FAT32 宿主 21/21、GUI 外观门禁 0 像素。

### Limits
- 卷槽 4；挂载点不可嵌套；句柄表 8+8；仅 ext2；squashfs 仍单卷；第二卷需在 AHCI/NVMe/VirtIO 上。

## [v0.28.0-alpha]

**新增 `sync`：写盘不再必须 umount（FAT32 FSInfo / ext2 计数是延迟写的）。验收刻意不卸载，
宿主解析原始镜像逐字节确认。启动呈现与 GUI 外观未变。**

### Added
- `kernel/shell/shell.c`：`shell_cmd_sync()` —— 遍历 `vfs_list_mounts()` 逐个 `vfs_sync()`，
  逐卷报告结果与汇总，失败返回非 0。
- `scripts/sync_acceptance.py`：write → sync → cat（不 umount）+ 宿主侧 FAT32 逐字节校验。

### Not shipped (honest)
- ext2 多卷尝试：结构改动可跑通（两卷同挂、各自读写），但宿主写验证器在卷 1 报
  `artifact content byte-exact` 失败，怀疑多卷切换下写路径串卷；根因未查明，**已整体回退**，
  记录在 docs/porting-roadmap.md B12。

### Verification
- guest `sync: /mnt/fat (fat32) ok` + `sync: 1 ok, 0 failed`；宿主 `SYNC.TXT` 内容逐字节一致
  → **6/6 PASS**；内核 13/14、FAT32 宿主 21/21、GUI 外观门禁 0 像素。

## [v0.27.0-alpha]

**Intel HDA 音频（B9）：控制器 + CORB/RIRB verb + codec 枚举 + 音频输出路径 + 环形 BDL 播放，
QEMU 里真实出声；宿主侧解析 WAV 证明 48 kHz/2ch/16bit、1.002 s、0.5000 FS、440.01 Hz。
启动呈现与 GUI 外观未变。**

### Added
- `kernel/drivers/hda.c`（1236 行）+ `hda.h`：PCI 探测 / BAR0 MMIO / GCTL 复位 / CORB-RIRB DMA verb /
  codec-AFG-widget 枚举 / 输出引脚→转换器路径 DFS / amp+EAPD+PIN_OUT_ENABLE / SD0 环形 BDL 播放 /
  正弦合成；骨架 PlantOS（MIT），改动逐条记在文件头。
- `scripts/verify_hda_wav.py`：宿主侧 WAV 校验（采样率/声道/位深/时长/峰值/频率）。
- `kmain.c` 接入（无设备只多一行日志）；shell 新增 `hdatest [freq] [ms]`。

### Fixed / learned (QEMU 实测)
- CORB 第一条命令必须写在索引 1（复位后 WP=0，写回 0 无命令）。
- RINTCNT 是每批响应数；必须 RINTCNT=1 + RIRB 响应状态位 + 每条响应 W1C 清 RIRBSTS。
- SD_CTL 的 RUN 是 bit1(0x02)；stream tag 在 bits23:20。
- GET_PARAMETER id 与输出 SD0 基址（0x100）按规范取值。

### Verification
- 有 HDA：codec 枚举 → 播放 → `selftest: PASS played 48000 frames @48000 Hz`；
  宿主 WAV **6/6 PASS**（48000/2ch/16bit/1.002 s/0.5 FS/440.01 Hz）。
- 无 HDA：模板差异仅 `+[hda] no controller`；13/14 自检、FAT32 21/21、外观门禁 0 像素；警告零新增。

### Limits
- 仅 QEMU 验证（真机未测）；单 codec/单输出 pin；无采集、无音量控件、无中断；
  固定 48 kHz/16-bit/立体声；单次 ≤1 s；WAV 含 600 ms drain 静音尾巴；有 HDA 时开机 +1~2 s。

## [v0.26.0-alpha]

**命令行补齐五个文本工具：`wc` / `head` / `tail` / `grep` / `stat`（全部走公开 VFS，四种文件系统
一致可用）；验收用 shell 自己造多行文件再逐条断言，宿主侧解析 FAT32 镜像逐字节复核。
启动呈现与 GUI 外观未变。**

### Added
- `kernel/shell/shell.c`：`wc`（行/词/字节流式统计）、`head`（前 n 行）、`tail`（最后 n 行，
  偏移窗口 + vfs_seek 回读）、`grep`（字面子串 + 行号 + 命中计数）、`stat`（类型/大小）。
- `scripts/textutils_acceptance.py`：QMP 注入 10 条命令 + 串口断言 + 宿主侧 FAT32 逐字节校验。

### Verification
- `wc` → `5 10 53`；`head 2` 只前两行；`tail 2` 只后两行；`grep alpha` → 2 处带行号；
  `stat` → regular file / 53 bytes → **7/7 PASS**；宿主 `TXT.TXT` 逐字节一致。
- 回归：内核 13/14、FAT32 宿主 21/21、无 PANIC、GUI 外观门禁 0 像素。

### Limits
- grep 非正则、区分大小写、无 -i/-v；单行 >512 字节截断；tail 窗口 64 行；无管道；tail 扫两遍。

## [v0.25.0-alpha]

**第五个桌面应用：Text Editor —— 开始菜单打开、真实键盘输入、回车保存到 /mnt/fat/EDIT.TXT，
宿主解析 FAT32 镜像逐字节验证。启动呈现与默认桌面外观未变。**

### Added
- `kernel/gui/apps.c`：`APP_ID_EDT=7` 文本编辑器（加载/插入/退格/换行保存/光标/状态行，
  1 KiB 缓冲，SutureOS 自绘）；开始菜单新增 `Text Editor`（懒创建，默认桌面不变）。
- `scripts/editor_acceptance.py`：真实点击 + 键盘注入 + 宿主侧 FAT32 逐字节校验。

### Fixed
- GUI 的 `q`/`r` 全局快捷键会在文本窗口抢走正文输入（"editor" 丢 r、q 直接退出桌面）：
  现在只在没有文本输入窗口获得焦点时生效；Ctrl+S(0x13) 也转发给 `on_key`。

### Verification
- 点菜单 → 窗口创建 → 输入 `hello editor 42` + 回车 → `[edit] saved 17 bytes` →
  宿主 `EDIT.TXT` = `hello editor 42\n` 逐字节相同 → **5/5 PASS**。
- 回归：内核 13/14、FAT32 宿主 21/21、图片查看器 + GUI 中文 4/4、外观门禁 0 像素。

### Limits
- 回车即保存（解码器不报 CTRL）；固定文件路径；无打开/另存为、无方向键编辑、无撤销/粘贴、
  1 KiB 缓冲、无 CJK 输入。

## [v0.24.0-alpha]

**FAT32 驱动支持多卷：`/mnt/fat`（IDE）与 `/mnt/usb`（U 盘）同一次启动里同时可读可写，
移除 v0.23.0 里如实标注的"fatfs 单卷"限制；宿主解析两个镜像证明写入落在正确卷。
启动呈现与 GUI 外观不变。**

### Changed
- `kernel/fs/fatfs.c`：单卷 `g_vol` → `g_vols[4]` + 当前卷指针；新增
  `fatfs_select_volume/fatfs_current_volume/fatfs_volume_count`；`fatfs_mount()` 返回卷槽号；
  `fatfs_unmount(drive)` 按驱动器清槽并关闭该卷句柄；文件/目录句柄记录所属卷。
- `kernel/fs/fatfs_vfs.c`：挂载点表 `g_mnts[4]` + 前缀匹配 `vol_path()`，每操作先选卷。
- `kernel/main/kmain.c`：USB 挂载段的卷限制文案更新。

### Added
- `scripts/multivol_acceptance.py`：双卷同挂 + 交叉写 + 宿主侧两镜像逐字节校验。

### Verification
- 双卷同挂并各自 `ls`/`cat` 正确；`/mnt/fat` 挂着时写 `/mnt/usb/mv.txt` 成功 → 宿主
  U 盘镜像内容逐字节一致、IDE 卷内容不变 → **12/12 PASS**。
- 单卷回归：FAT32 宿主 21/21、USB 宿主 5/5、内核 13/14、终端中文 10/10、wget 8/8、
  GUI 外观门禁 0 像素。

### Limits
- 卷槽上限 4；挂载点不可嵌套；句柄表仍全局 8+8；ext2/squashfs 仍单卷；无新增并发锁。

## [v0.23.0-alpha]

**第一次把 U 盘当盘用：EHCI（USB 2.0）主控 + 高速枚举 + BOT/SCSI 读写 → 块设备 drive 16 →
FAT32 自动挂 `/mnt/usb`，可 `ls`/`cat`/`write`；宿主侧解析 U 盘镜像逐扇区逐字节验证。
启动呈现与 GUI 外观未变。**

### Added
- `kernel/drivers/usb_ehci.c`（1430 行）+ `usb_ehci.h`：EHCI 端口复位/枚举、异步 QH/qTD、
  BOT、SCSI（INQUIRY/READ CAPACITY/READ(10)/WRITE(10)/TUR/SYNC CACHE）、`blk_register` drive 16、
  开机自检。骨架 HanOS（MIT），BOT 流程参照 HBOS（GPL-3.0），改动见文件头。
- `block.h`：`BLK_TYPE_USB=7`、`BLK_DRIVE_USB=16`；`kmain.c`：`usb_probe()` + `/mnt/usb` 挂载/自检。
- `scripts/mk_usb_testimg.py`、`scripts/verify_usb_disk.py`（宿主侧独立校验）。
- `scripts/mkfont_cjk.py`：字体路径加绝对候选，修掉 git worktree 下构建失败。

### Fixed
- PORTSC 偏移漏加 CAPLENGTH → 读到全 0（看起来像没插设备）。
- CBW/CSW 与数据阶段共用 bounce buffer → CSW 覆盖数据（INQUIRY vendor 空、READ CAPACITY 异常）。
- 高速判据不读 QEMU 恒为 0 的 `PORTSC.PSPD`，改用"复位释放后 PED=1"。

### Verification
- 有 USB：枚举→`storage: 71680 blocks x 512`→`mount /mnt/usb OK`→`selftest PASS`；`ls` 4 条目；
  `write`+`cat`+`umount` 后宿主 `verify_usb_disk.py --allow-write` **8/8**（6 扇区变化全在合法区域、
  W.TXT 逐字节正确、原文件未变）。
- 只读启动整盘 CRC32 `93F4BB22` 未变 → 5/5。
- 无 USB：只多 `[usb] no controller`；13/14 自检、FAT32 21/21、wget 8/8、终端中文 10/10、
  GUI 中文 4/4、外观门禁 0 像素。

### Limits
- 仅高速设备；第一台 mass storage、LUN 0；仅开机枚举无热插拔；无 EHCI HID；fatfs 单卷
  （同时挂 IDE FAT32 时 `/mnt/usb` skipped 并如实失败）；USB CRC 错误路径未验。

## [v0.22.0-alpha]

**第一次能把网上的文件下载进本地盘：`wget http://<ipv4>[:port]/<path> [outfile]`（HTTP/1.0 GET
over 内核 TCP 客户端，边收边写 VFS，Content-Length 校验）。宿主起真实 HTTP 服务器、事后解析
FAT32 镜像逐字节比对相同。启动呈现与 GUI 外观未变。**

### Added
- `kernel/shell/shell.c`：`shell_cmd_wget()` —— URL 解析、HTTP 请求/响应头处理、`Content-Length`
  校验、流式写盘；只接受 IPv4 字面量。
- `scripts/wget_acceptance.py`：宿主 ThreadingHTTPServer + QMP 注入 + 宿主侧 FAT32 解析比对。

### Verification
- guest：`HTTP 200, content-length=3072` → `wrote 3072 bytes`；文本文件 `cat` 内容一致。
- 宿主：`DL.BIN` sha256 与服务端文件完全相同；`HELLO2.TXT` 逐字节相同 → **8/8 PASS**。
- 回归：内核自检 13/14、FAT32 三自检 PASS、终端中文 10/10、GUI 中文 4/4、外观门禁 0 像素。

### Limits
- 仅 IPv4 字面量；HTTP/1.0 GET only（无 HTTPS/POST/重定向/chunked/续传/代理）；响应头 2 KiB
  上限；超时 5 秒；无进度显示。USB 存储在独立分支开发中。

## [v0.21.0-alpha]

**中文从终端走进窗口：GUI 文本绘制支持 UTF-8 与 16×16 点阵（复用 GB2312 子集），图片查看器
底部显示 `缩放 xN`，宿主截图逐像素断言。启动呈现与默认桌面外观未变。**

### Added
- `kernel/gui/gui.c`：`gui_draw_text()` 增加 UTF-8 解码与宽字符 16×16 点阵绘制（两格宽，走
  既有 `gui_px()` 裁剪）；字体子集复用 `kernel/term/cjk16.c`。
- 图片查看器页脚 `scale xN` → `缩放 xN`（新建窗口，不影响默认桌面）。
- `scripts/gui_cjk_acceptance.py`：QMP 点开始菜单 → Image Viewer → 截图 → 按页脚颜色与
  16×16 点阵精确匹配“缩/放”。

### Verification
- GUI：checks=4 ok=4（缩(161,402)、放(177,402) 逐像素相同）。
- 终端回归：10/10（`ls` 中文名 + 滚动后仍精确）。
- 回归：内核自检 13/14、FAT32 三自检 PASS、无 PANIC；外观门禁 0 像素。

### Limits
- 仅新建窗口内中文；窗口标题/开始菜单/默认应用仍英文（冻结外观）。
- GB2312 子集、位图 16×16 不缩放、无输入法、GUI 文本不折行。

## [v0.20.0-alpha]

**终端第一次能显示中文：GB2312 全集 16×16 点阵（7443 字形，SIL OFL-1.1 字体，构建期渲染），
UTF-8 流式解码 + 双宽排布 + 滚动安全的覆盖层；宿主在截图上按 16×16 逐像素断言。
启动呈现与 GUI 外观未变。**

### Added
- `kernel/term/cjk16.c/.h`：16×16 点阵 blob 解析 + 二分查找 + framebuffer 贴图。
- `scripts/mkfont_cjk.py`：构建期从 OFL 字体渲染 GB2312 全集 → `build/font_cjk.bin`（构建自动执行）。
- `kernel/term/term.c`：UTF-8 流式解码、宽字符双空格排布、512 条覆盖层（滚动上移重绘）、
  flush-before-blit 顺序；`flanterm_backends/fb.c/.h` 只读 metrics 访问器。
- `scripts/cjk_terminal_acceptance.py`：启动 + `ls` + 截图 + numpy 全屏字形匹配 + 滚动复验。
- `docs/licenses/OFL-1.1.txt` + provenance/licensing-audit 字体条目。

### Fixed
- 中文首版渲染成实心块/滚动后丢失：点阵写在 framebuffer 后仍 flush 双缓冲栅格，空格被重画；
  → 先 flush 再贴像素，滚动时覆盖层整体上移并重绘。
- 多字节 UTF-8 序列在 term_putc/term_write 之间被拆散：→ term.c 统一流式解码。

### Verification
- 宿主像素断言：`中文长名` 四字形与点阵逐像素相同（中(3,368) 文(21,368) 长(48,368) 名(66,368)）；
  30 回车滚动后仍逐像素相同、整体上移整 7 行 → **10/10 PASS**。
- 回归：内核自检 13/14、FAT32 三自检 PASS、无 PANIC、GUI 外观门禁 0 像素。

### Limits
- 仅 GB2312（7443 字形）；位图固定 16×16；GUI 尚无中文；覆盖层 512 字形、只跟踪滚动；
  中文输入不支持。

## [v0.19.0-alpha]

**终端第一次能自己写文件（`write` / `append` / `hexdump`），只用公开 VFS API，ramfs/FAT32/ext2
一致生效；内容由宿主侧独立解析镜像逐字节核对。启动呈现与 GUI 外观未变。**

### Added
- `write <file> <text...>`：创建/整体替换文本文件，自动补行尾换行，回显字节数。
- `append <file> <text...>`：追加一行（读出 → 补换行 → 整文件写回），回显新大小。
- `hexdump <file> [offset] [length]`：偏移 + 16 字节 hex + ASCII 视图，支持十进制/0x 参数。
- `scripts/shell_text_tools_acceptance.py`：QMP 注入三条命令 + 8 条断言 + 宿主 FAT32 解析。

### Verification
- guest：`write ... (23 bytes)`、`append ... now 36 bytes`、`cat` 两行、`hexdump` 偏移+hex+ASCII。
- 宿主：`NOTE.TXT` 内容与 `"hello shell text tools\nsecond line\n"` 逐字节相同，原夹具文件仍在。
- 回归：内核自检 13/14、FAT32 三自检 PASS、无 PANIC、GUI 外观门禁 0 像素。

### Limits
- write/append 是整文件重写（VFS 无 append 标志），append 上限 2 KiB、write 单行 512 字节。
- CJK 显示仍未进版：本轮做了字体子集 + flanterm 宽字符钩子但渲染成实心块，已整体回退（不发半成品）。

## [v0.18.0-alpha]

**桌面多了图片查看器（BMP/QOI 解码，SutureOS 自绘界面、按需创建所以默认截图不变）；
ring-3 用户态第一次有可用的文件工具（8 个程序 + fork/execve/wait4 的子进程模型）；
修掉一个真 FAT32 bug：目录长到第二个簇以后，新建条目在查找/列目录里“看不见”。
启动呈现与 GUI 外观未变。**

### Added
- **图片查看器**（`kernel/gui/apps.c` + 新增 `img_bmp.c`/`img_qoi.c`/`imgdecode.h`）：
  BMP 1/4/8/16/24/32bpp（BIFF_RGB、top-down/底行优先）与 QOI 全 opcode，无 malloc、有界、
  600×480 上限；状态行显示 `文件 宽x高 格式 (位深)`，整数倍最近邻缩放居中；窗口内点击切换图源。
  解码算法参考 HBOS `src/bmp.c`（GPL-3.0）/ PlantOS `src/plic/qoi.c`（MIT），重写而非拷贝。
- **懒启动**（`gui.h`/`gui.c`/`apps.c`）：开始菜单第一次点图片查看器才 `gui_create_window()`，
  默认桌面仍是 3 个窗口，冻结基线截图逐像素不变。
- **ring-3 文件工具 8 个**：`rls/rcat/rcp/rmv/rrm/rmkdir/rtouch/rdf`（`user/apps/r3tool.h` 薄封装，
  直调 Linux 号系统调用、返回真 -errno）；`ushell` 命令表扩展。
- **内核 ring-3 基础设施三处补齐**：目录 fd + `getdents64`（`FD_FLAG_DIR`、read/write 返 EISDIR、
  fork 不继承游标）、`execve` 的 argv 启动帧、ring-3 fd 从 3 起分配。
- 脚本：`scripts/imgview_acceptance.py`、`scripts/ring3_tools_acceptance.py`；`mkfat32_testimg.py`
  新增 `IMG.BMP`/`IMG.QOI` 夹具。

### Fixed
- **FAT32 多簇目录的目录结尾判定**：`dir_find`/`dir_find_lfn`/`readdir`/`rmdir`/unlink 的 LFN 扫描
  都把第一个 `0x00` 槽当目录结尾；目录长大到第二个簇后，老簇尾部全是 `0x00`，新条目永远扫不到
  （表现为 rename 报成功但新名字打不开、unlink 失败、留下孤儿簇）。新增 `dir_cluster_is_last()`
  查 FAT 链，只有链的最后一个簇的 `0x00` 才算结尾。
- `scripts/verify_fat32_write.py` 同步：读整条根目录链、接受合法的多簇根目录、孤儿簇统计
  把整条根链算作 live。

### Verification
- 图片查看器：真实鼠标（QMP）点开始菜单 → Image Viewer → `[img] decoded /mnt/fat/IMG.BMP 32x32 bmp bpp=24`，
  截图四象限像素精确匹配；点击切换 QOI → `[img] switched to /mnt/fat/IMG.QOI (32x32)` 同样匹配。
- ring-3 工具：`ushell` 22 条命令自断言 **37/37**；宿主 `verify_fat32_write.py` **21/21**；
  无 PANIC、无 user fault；`run probe/hello/forktest` 仍 PASS。
- FAT32：lfn-write 自检 PASS（含 rename/unlink），宿主 21/21，根目录链合法（fat[2]=0x1b）、0 孤儿簇。
- 回归：内核自检 13/14、FAT32 三个自检 PASS、GUI 默认桌面 3 窗口、外观门禁动态矩形外 **0 像素**。

### Limits
- 图片查看器无文件浏览器（冻结 chrome 无列表控件），固定候选路径；最大 600×480；最近邻缩放。
- ring-3：`run` 不能传参；`-r` 递归删除如实拒绝；跨目录 rename 被 VFS 拒绝；touch 不改 mtime；
  `rdf` 是 SutureOS 方言 statfs（两个 u64）。
- FAT32 多簇目录空出的整簇不回收（留作目录空间）；终端仍无 CJK 字体。

## [v0.17.0-alpha]

**系统卷能写了：ext2 从只读驱动变成真正可写（建文件/建目录/删/改名/大文件写）；
根内存盘从 64 节点 / 单文件 2 KiB 扩到 512 节点 / 单文件 256 KiB（堆上按 4 KiB 块增长）。
启动呈现与 GUI 外观未变。**

### Added
- **ext2 可写**（`kernel/fs/ext2.c` 1078 → 2958 行、`ext2.h` 415、`ext2_vfs.c` 516）：
  位图块/inode 分配（每次写后按位图重算组描述符与超级块空闲计数并落盘）、直接+单+双间接写、
  追加/覆盖/truncate（含空洞）、create/mkdir/rmdir/unlink/rename（同目录+跨目录、POSIX 覆盖、
  目录 `..` 改写、祖先环检查、nlink/used_dirs）、VFS 默认 rw 挂载 + `df` 实测计数。
  算法参考 XJ380 / Deshab-OS 的 ext4 实现（Apache-2.0，只读参考，未拷代码）。
- **ext2 写自检 / VFS 写自检 / 位图一致性自检**。
- **ramfs 扩容**（`kernel/vfs/vfs.h`、`vfs.c`）：节点 64→512、单目录子项 64→128；文件数据改为
  堆上 4 KiB 块增长（256 KiB/文件上限，rm 释放）；`df` 按实际分配统计；开机自检写 64 KiB
  并逐字节读回 + 创建 100 个文件。
- **`scripts/verify_ext2_write.py`**（711 行）：独立 ext2 解析器（位图/sb/GDT 计数、inode
  直接+单+双间接块逐字节、目录链、父 nlink、孤儿/重复块、原始文件未改动）。

### Verification
- 1 KiB ext2：写自检 PASS、位图一致、VFS 写自检 PASS；宿主 **44/44**（276 块双间接产物）。
- 4 KiB ext2：同样 PASS → 宿主 **44/44**；同镜像二次启动再验 **44/44**。
- 只读回归：干净镜像 **47/47**、4 KiB **35/35**、三间接夹具 **16/16**。
- ramfs：`[ramfs] capacity self-test: big=65536 bytes chunks=16 files=100 nodes=104/512`，
  `[selftest][xj_vfs] PASS`；shell `df` 131072 1K-blocks、mkdir/touch/ls 正常。
- 回归：FAT32 长名写 + 宿主 21/21、网卡验收两卡 PASS、自检 13/14、无 PANIC；
  GUI 外观门禁动态矩形外 **0 像素**。

### Limits
- ext2 三间接块写入/释放如实拒绝（ENOTSUP）；只写主超级块/GDT（备份副本不更新）；
  4 KiB 测试卷覆盖不到双间接；每次写全量重算位图并 flush，挂 ext2 盘时开机变慢（≥30 s）；
  时间戳不更新、无 symlink/硬链接/xattr、文件上限 4 GiB。
- ramfs 仍是内存盘（256 KiB/文件、512 节点、重启丢数据）。

## [v0.16.0-alpha]

**按 docs/porting-roadmap.md 开始批量移植：光驱数据盘能读（ATAPI + ISO9660）、系统第一次能出声
（AC'97）、FAT32 长文件名能创建/改名/删除（写侧）。启动呈现与 GUI 外观未变。**

### Added
- **ATAPI 光驱 + ISO9660 只读文件系统**：`kernel/drivers/atapi.c/.h`（PIO 轮询：
  IDENTIFY PACKET/PACKET+CDB/READ(10)/READ CAPACITY/REQUEST SENSE，注册只读 blk_device
  驱动号 12..15、2048B 块）+ `kernel/fs/iso9660.c/.h` + `kernel/fs/iso9660_vfs.c`。
  开机扫整段卷描述符集、用 El Torito 引导记录区分启动盘，自动挂 `/mnt/cd`。
  来源：Uinxed-Kernel（Apache-2.0）+ CoolPotOS（MIT）。
- **AC'97 声卡 PCM 输出**：`kernel/drivers/ac97.c/.h`，PCI 探测 + NAM codec + NABM PCM OUT
  32 条 BDL 轮询播放 16-bit 48 kHz；shell 新增 `beep`。来源：HBOS（GPL-3.0）。
- **FAT32 VFAT 长名写侧**（`kernel/fs/fatfs.c`）：自写 LFN 链（N|0x40…1 物理顺序、
  13 个 UTF-16 单元/条、短名校验和）、唯一 8.3 别名、删除/改名清链；UTF-16→UTF-8 读回，
  非 ASCII 长名可按原串打开。规则来源：PlantOS 的 ChaN FatFs 血统（MIT）。
- 验收脚本：`scripts/mkiso9660_testcd.py`、`scripts/verify_iso9660_read.py`（224 项）、
  `scripts/verify_ac97_wav.py`；`scripts/gui_appearance_check.py` 新增 `--live-shot`
  （用同一构建的第二次截图学习"活数据掩码"）。
- `docs/porting-roadmap.md`：素材库 50 仓库的可移植项分 B1..B10 批次。

### Fixed
- `fatfs_open(create)` 永远走不到长名创建分支（`path_resolve` 对不存在的长名直接 ENOENT）
  → 新增"父目录 + 长名组件"解析路径。
- unlink/rmdir 只删短名条目、长名链变孤儿 → 删除/改名时先标记整条 LFN 链。
- 长名写测试后 FSInfo 与实测差 1 簇 → 自检末尾补 `vfs_sync()`。
- 外观门禁误报：Task Manager 活数据数字超出旧动态矩形（pristine v0.15.0 也报 29 px）
  → 门禁升级为"动态矩形 + 双次运行活数据掩码"。

### Verification
- ISO9660：`mount drive=15 vol=SUTURE_CD files=4`、`selftest PASS`；三级目录 / 跨 3 块
  4680 B 文件 / 60 条目录项全部命中；宿主 `verify_iso9660_read.py` **224/224**。
- AC'97：WAV 实录 **48000 Hz / 1.000 s / 0.5000 FS / 440.01 Hz** 全 PASS。
- FAT32：`lfn-write self-test PASS (create=1 readdir=1 rename=1 unlink=1 utf8=1)`；
  宿主 `verify_fat32_write.py` **21/21**。
- 回归：自检 13/14、`syscalls: 81`、`nic_acceptance.py` 两网卡 PASS、无 PANIC；
  GUI 外观门禁矩形外 **0 像素**。

### Limits
- ISO9660 只读、仅主卷（Joliet/Rock Ridge/multi-extent/UDF 未做）、大写 8.3 名、单卷单挂；
  ATAPI 仅 PIO、单条 READ(10) ≤8 块、无换盘检测。
- AC'97 单次 ≤2.0 s、原生 48 kHz、纯轮询、不录音；MMIO BAR 分支未真机验证。
- FAT32 长名写仍限同目录 rename；非 ASCII 名终端显示乱码（无 CJK 字体，下一批做）。
- About 窗口 "14 upstream hobby OS projects" 属冻结外观文案，未改；真实上游数（16）见 README。

## [v0.15.0-alpha]

**两块从素材库移植的真实能力：Intel e1000 网卡（VMware 下第一次有网络）+ FAT32 VFAT 长文件名
读取；启动方式与 GUI 外观未变（有门禁脚本证明）。**

> 版本号从 v0.11.5 跳到 v0.15.0：`v0.12.0/0.13.0/0.14.0-alpha` 三个 tag 指向上一轮被判
> "外观被改动"且从未合入 main 的 `wip/all-ports` 提交；按发布纪律旧 tag 不移动不删除，
> 因此新版本使用未占用的 0.15.0，与旧 tag 共存。

### Added
- **Intel e1000 (8254x) 网卡驱动**（`kernel/drivers/e1000.c` 354 行 + `e1000.h`）：
  移植自 **Cinux** `kernel/driver/net/e1000.cpp`（**MIT**）。VMware Workstation 只提供
  e1000 虚拟网卡，此前 VMware 下完全没有网络。
- **链路层分发**（`kernel/net/net.c`）：新增 `ll_send()` / `ll_poll_rx()`，IP 栈不再直连
  RTL8139；选择顺序为 **RTL8139 优先、e1000 回退**（VMware 只有 e1000）。
- **FAT32 VFAT 长文件名读侧**（`kernel/fs/fatfs.c` +243 行）：`readdir` 拼回长名（`ls` 可见），
  新增 `resolve_component()` 让 `open/stat/cat` 也能用长名打开（wip 分支只做了显示这一半）；
  校验和不匹配的链丢弃，删除/改名时清理链。
- **长名开机自检**：`[fat32] lfn self-test PASS (open=1 payload=1 readdir=1)`。
- **`scripts/nic_acceptance.py`**：分别用 `-device rtl8139` 与 `-device e1000` 启动，
  注入 `ping 10.0.2.2`，断言链路行与 ≥3 条回复；两块网卡各自 PASS。
- **`scripts/gui_appearance_check.py`**：外观门禁，只容忍文档化的动态数值矩形。
- **`e1000_diag()`**：netstat / 自检超时时输出 GPRC/RDH/RDT/描述符状态。
- **文档**：`docs/audit-unfinished.md`（未完成项审计：P0=7/P1=19/P2=30 + 21 处过期文档条目）、
  `docs/port-candidates.md`（50 个开源自制 OS 的移植候选与许可评估）、
  `docs/licensing-audit.md`（上游许可证实读核对表）。

### Fixed
- **wip 分支不可直接 merge**：它基于 v0.11.0，merge 会删掉 v0.11.1–v0.11.5 的
  fork/socket/signal/GUI 工作；本版在 v0.11.5 上重新实现。
- **e1000 出处许可写错**：头注释原写 "Cinux GPL-3.0"，实际 Cinux/LICENSE 为 **MIT**，已改正。

### Verification
- `py -3 scripts/nic_acceptance.py` → **overall PASS**：rtl8139 开机自检
  `[net] selftest ping 10.0.2.2 -> reply in 1178 us` + 交互 ping 3/3；
  e1000 `[net] e1000 found at 0xfebc0000` + 交互 ping 3/3。
- `py -3 scripts/verify_fat32_write.py build/fat32_ata.img build/fat32.img` → **17/17**。
- FAT32 `ops self-test PASS (3/3)`、模块自检 `13/14`（`moos_intr` 为既有项）、
  `syscalls: 81 registered`、无 PANIC、启动日志 266 行（基线同）。
- GUI 外观：`scripts/gui_appearance_check.py` → 动态矩形外差异 **0 像素**。

### Limits
- **e1000 开机自检 ping 在 QEMU 11.1 下超时**（`GPRC=0`，设备模型不投递），同一次启动里
  交互 ping 3/3 正常；wip 上一轮同样复现，非本版引入。验收以 `scripts/nic_acceptance.py` 为准。
- e1000 为轮询驱动；FAT32 长名只读，写侧仍是 8.3；VMware 真正上网仍需先 `dhcp`。
- **SpiritFoxOS 上游没有 LICENSE 文件**：历史网络/块设备模块出处依据不足，已登记
  `docs/licensing-audit.md` 作为待确认项（本版新增代码不再从其拷代码）。

## [v0.11.5-alpha]

**GUI 窗口可以拖动、缩放、关闭了**（界面外观不变）。

### Fixed
- **拖动跳跃**：`gui_drag_begin_move/resize` 用"排队的点击坐标"算抓取偏移，而
  `gui_handle_mouse()` 先刷新实时指针再排空点击队列，同帧内的位移不在点击记录里
  → 第一帧跳一大截（实测按在 x=221、指针在 x=100，窗口被甩 100px）。改为以**实时指针**
  为基准并钳进屏幕。
- **右键误触发**：`gui_click_at()` 完全忽略 button，PS/2 的 bit1（右键）会开始标题栏拖动、
  在红色 x 上还会**关闭窗口**。现在只认左键，并记录 `g_click_right`。
- **指针回跳**：`gui_pointer_moved()` 把可见指针倒回排队的点击位置，导致拖动手势拿到旧位置。
  已删除该回跳。

### Verification
- 真 QEMU 交互（QMP 注入鼠标 + 截图分析）：拖动 `[gui] drag: 'Task Manager' at 24,24`
  标题栏像素恰好 +120/+80、旧矩形为纯桌面渐变、全桌面 0 残留像素；缩放
  `[gui] resize: 'Task Manager' 330x260` 边框恰好 +100/+60、0 残留；关闭
  `[gui] window closed:` 后矩形变桌面渐变，开始菜单可重新打开。
- 外观：与 `docs/baseline/base_gui.png` 对比，317 px 差异在动态文字区内，另有 78 px
  在 2 个簇内且都证实是动态文本（Task Manager 的 PMM 数字、About 的版本号数字——
  基线是 v0.11.0 截图，当前是 v0.11.4）；默认画面新增像素 = 0。
- 回归：启动日志 265 行、`syscalls: 81 registered`、自检 13/14、FAT32 ops PASS、
  无 PANIC。

## [v0.11.4-alpha]

**真正的多进程**：fork（写时复制）+ wait4 回收 + getppid，ring-3 shell 也能 fork/wait。
启动呈现与 GUI 外观零变化。

### Added
- **进程表与协作式进程调度**（`kernel/syscall/process.c/.h`）：每个进程 =
  {userspace_t + 16 KiB PMM 内核栈 + 预构建 user_context_t}；切换是
  push rbx/rbp/r12-r15 -> swap rsp -> pop -> ret，再切 CR3 与 `%gs:8`。
  子进程以 RUNNABLE 状态挂在一个手工构造的帧上，`ret` 落到 `proc_child_start` -> iretq
  且 `rax=0`。
- **fork + COW**（`userspace.c`）：PTE 软件位 9 = `PTE_COW`，父子共享同一批物理页并
  置只读；缺页时按 160 项"物理帧 -> 引用计数"表决定"复制"还是"仅恢复写权限"。
  CPL=3 与 CPL=0 两种缺页都先走 COW 再考虑信号。
- **wait4（61）/ getppid（110）/ getpid** 真实现：子进程退出成僵尸，父进程 wait4 拿
  `status = sig<<8 | code` 并回收槽位、地址空间与 fd；无子进程返回 `-ECHILD`，
  `WNOHANG` 支持。fd 表与 signal 槽位随 fork 克隆。
- **forktest**（`user/apps/forktest.c`）ring-3 验收程序；ring-3 shell 新增 `fork` 命令。
  另注册 clone(56)/vfork(58)/setpgid(109)/getpgrp(111)/getsid(124) -> **81 个系统调用**。

### Fixed
- **子进程经 int 0x80 退出会把 GS MSR 对留在"用户侧"**（该门不做 swapgs），父进程恢复后
  的 swapgs 反转了这对 MSR，下一次 syscall 从线性地址 8 取内核栈（RSP=0xf000ff53f000e2c3）
  导致整机停止打印；现在每次进程切换都把 GS_BASE/KERNEL_GS_BASE 归一化到内核侧。
- 删除 mmu.c 里从静态 MMU 池复制且无引用计数的 COW 辅助函数（双重释放风险）。

### Verification
- 干净重建 build=0、ISO 生成；启动日志 **265 行 == 基线**、`syscalls: 81 registered`、
  自检 13/14、`ring3 9/9`、`userspace 9/9`、FAT32 写+ops PASS、无 PANIC。
- `run forktest`：父 pid=1/子 pid=2、子写 'C' 后父仍读到 'Q'（COW 成立）、
  `wait4 -> pid=2 status=0x2a (code=42)`、无子进程时 `-ECHILD`、第二个子进程 status 0x7，
  `RESULT PASS`，退出 0；ring-3 shell `fork` 同样 PASS；`run sigtest` 回归 PASS。

### Limits
- 协作式调度（fork 返回 / wait4 阻塞 / yield / exit 才是切换点），无抢占；自旋子进程会
  饿死兄弟。
- 一次只有一个会话，root 退出会销毁存活子进程；fork 只复制 16 页用户窗口（mmap/brk 区
  不继承）；clone(CLONE_VM)/线程返回 `-EINVAL`，vfork == fork。
- wait4 status 编码是 `sig<<8|code`（不是 Linux 的 `(code&0xff)<<8`）。

## [v0.11.3-alpha]

补完第 4、5 项：socket 系统调用 + DHCP/DNS 客户端 + 真正的 signal 语义（sigframe +
rt_sigreturn）。启动呈现与 GUI 外观零变化。

### Added
- **socket 系统调用家族**（`kernel/syscall/sockets.c/.h`）：socket/connect/accept/sendto/
  recvfrom/sendmsg/recvmsg/shutdown/bind/listen/getsockname/getpeername/setsockopt/
  getsockopt 注册到内核既有 UDP/TCP 对象上，带用户指针校验；socket fd 进入 fd 表。
  `syscalls: 76 registered`（v0.11.2 为 62）。
- **DHCP 客户端**（`kernel/net/dhcp.c/.h`）：DISCOVER/REQUEST over UDP 68->67，解析
  OFFER/ACK 后写入 IP/掩码/网关/DNS。**只在 shell 命令 `dhcp` 时运行，不在开机阶段发起。**
- **DNS 解析器**（`kernel/net/dns.c/.h`）：A 查询构造 + 应答解析，`nslookup <name>` 触发。
- **signal 真语义**（`kernel/syscall/signal.c`）：进入 handler 前在用户栈上构造 sigframe
  （保存完整上下文 + 返回跳板），`rt_sigreturn` 从 sigframe 恢复全部寄存器与
  rip/rsp/rflags，handler 返回后精确回到被打断处；`sigaction`/`sigprocmask` 掩码真实
  生效；`SIG_DFL` 仍是终止该进程（不停机）。
- **ring-3 验收程序 `user/apps/sigtest.c`**：安装 SIGUSR1 handler -> `kill(getpid())`
  -> 校验 handler 运行并通过跳板返回 -> 成功退出 0；注册进内建程序表（`run sigtest`）。

### Verification
- 启动日志：`syscalls: 76 registered`、自检 13/14、`ring3 selftest 9/9`、
  `userspace selftest 9/9`、`[fat32] write self-test PASS`、无 PANIC；
  **启动日志行数 265 == 基线 265，零增删行**（只有数据值不同）。
- 新自检全部"成功不打印、失败才打印"。
- GUI 目录零改动，启动 print 序列未改动。

## [v0.11.2-alpha]

补完 5 项未完成系统调用中的前 3 项（dup/*at/ioctl+tty）。**启动呈现与 GUI 外观零变化。**

### Added
- **`dup`/`dup2`/`dup3`（32/33/292）**：fd 表新增"复制条目"能力；`dup` 取最小空闲 fd，
  `dup2` 指定目标 fd（已打开先关闭），管道端点复制会正确增加读写引用计数以保持
  EOF 语义；不再返回 `-ENOSYS`。
- **`creat`（85）**：等价 `open(path, O_CREAT|O_WRONLY|O_TRUNC)`。
- **`openat`/`mkdirat`/`unlinkat`/`renameat`/`fstatat`（257/258/263/264/262）**：
  `AT_FDCWD` 走当前 cwd，真实 dirfd 经 fd 表解析后拼接相对路径，再复用非 `*at` 版本
  的 VFS 实现。
- **`statx`（332）**：填充 `struct statx` 基础统计（mask=STATX_BASIC_STATS），
  时间戳按秒/纳秒给出。
- **最小 tty 层（`kernel/vfs/tty.c`/`.h`）**：fd 0/1/2 视为控制台 tty，
  `ioctl` 支持 `TCGETS/TCSETS/TCSETSW/TCSETSF`（termios 存取）、`TIOCGWINSZ`
  （返回控制台行列数）、`TCFLSH`；其它请求仍返回 `-ENOTTY`。原来所有 `ioctl`
  都是 `-ENOTTY`。

### Verification
- 启动日志：`syscalls: 62 registered`（v0.11.1 为 56，新增 6 个）。
- 回归不变：自检 13/14（`moos_intr` 既有判定）、`ring3 selftest 9/9`、
  `userspace selftest 9/9`、无 PANIC。
- 新增自检（**成功不打印**，失败才打印）：dup 双写同一文件、dup2 到固定 fd、
  `openat(AT_FDCWD,..)` 与非 at 版本一致、`statx` 返回 size>0、`ioctl(TCGETS)`/`TIOCGWINSZ` 成功。

### Not in this release
- **socket 家族（41-50）与 DHCP/DNS**：未做（下一批）
- **signal 真语义（sigframe + `rt_sigreturn`）**：未做（下一批）；当前 `SIG_DFL` 只杀进程、
  handler 仍只改 rip

## [v0.11.1-alpha]

补完三项"未完成/坏了"的部分，**启动呈现与 GUI 外观零变化**（见验证）。

### Fixed
- **用户态 ABI 号段冲突（真 bug）**：`user/lib/vimtu64.h` 把 9/10/11 声明为
  `FB_MAP`/`FB_FLIP`/`FB_PRESENT`、12/13/14 为 `INPUT_POLL`/`SHM_CREATE`/`SHM_MAP`，
  而内核 `int80.c:47` 把 **9 用作 execve**——用户一调 `fb_map()` 就会执行 execve。
  内核尚未实现这 6 个功能，现改为保留号段 `0x40..0x45` 并注明"调用返回 -ENOSYS"。
- **`SIG_DFL` 会停机整机**：`signal.c` 的默认动作原本调 `sched_shutdown()`，任何
  `SIG_DFL` 投递都会关掉整台机器。现在只终止该用户程序（退出码 128+sig），
  内核上下文的投递直接丢弃。

### Added
- **`mprotect`（系统调用 10）**：真实的 PTE 权限变更（W/NX 位）+ TLB 刷新；
  未映射页返回 `-ENOMEM`，非页对齐/零长返回 `-EINVAL`。
- **`munmap` 真实解除映射**：原实现是空壳（只 `return 0`）。现在清 PTE 并刷 TLB，
  unmap 后再访问会缺页而不是"静默还能用"（物理页暂不归还 PMM，注释已写明）。

### Verification
- 新增开机自检（成功时**不打印**，失败才打印，保持启动日志与基线一致）：
  `mmap -> mprotect -> munmap` 往返 + ABI 号段检查 = PASS。
- 回归不变：自检 13/14、`syscalls: 56 registered`、`ring3 selftest 9/9`、
  `userspace selftest 9/9`、FAT32 写+目录操作 PASS。
- **外观未变（按新规矩逐项验）**：
  - 终端截图与 `docs/baseline/base_terminal.png` **逐像素完全相同**（`bbox=None`）
  - GUI 截图与基线差异仅在 `(44,102)-(352,221)` = Task Manager 的实时计数器文字
    （运行时长/帧数），窗口、任务栏、配色、字体均一致
  - 启动日志逐行对比：仅内核地址（+0x1000）、PMM 空闲页数（-1）、RTC 时间不同，
    流程与文案完全一致

## [v0.11.0-alpha]

The userspace becomes real: interrupts stay enabled at CPL=3, every program runs in
its own address space (CR3 switch), `execve` replaces a running program, and there is
an interactive ring-3 shell.

### Added
- **Per-process address spaces** (`kernel/syscall/userspace.c`): a real PML4 per
  program - kernel map shared, the 1 GiB..2 GiB slot (free in the kernel map) gets a
  private PDPT/PD/PT for the user window at 0x40000000, so two processes can use the
  same VA and see different pages. CR3 is switched on entry to ring 3 and back on
  exit. Page-table pages come from the PMM (the static MMU pool ran out after a few
  runs), and are released on exit.
- **Ring 3 runs with IF=1**: hardware interrupts are delivered while a program is at
  CPL=3 (the timer keeps ticking), so userspace is preemptible in principle.
- **`execve`** as own-ABI `int 0x80` number 9: rebuilds the current address space
  with another built-in program and rewrites the interrupt frame (rip/rsp/rax) so
  `iretq` lands at the new entry point. Used by the shell's `hello`/`probe` commands.
- **Ring-3 interactive shell** (`user/apps/shell.c`, 6889 B): reads commands through
  `int 0x80` read(fd=0) (the kernel echoes them), and supports help/hello/probe/
  crash/pid/ticks/exec/exit. The kernel shell enters it with `ushell`.
- **Console input for ring 3**: `int 0x80` read on fd 0 is routed to the keyboard
  ring with echo and backspace handling.
- **`userspace_selftest`** (9 checks) wired into the boot log.

### Fixed
- **`el0_enter_user_saved` switched CR3 after zeroing the registers**, which cleared
  `%rdi` (the PML4 argument) - so CR3 was never switched and ring 3 ran on the kernel
  map where 0x40000000 is unmapped (QEMU: CPL=3 #PF err=0x14 at 0x40000000 forever).
- **The window is at 1 GiB, i.e. PML4 index 0** (not 1, which starts at 512 GiB), so
  the private PDPT belongs in `pml4[0]`.
- **#PF from CPL=3** was handled by the COW path, which ended in
  `sig_send(current=-1, SIGSEGV)` and re-executed the faulting instruction forever.
  A user-mode page fault now kills the program (exit 128+14) and the kernel survives:
  `[ring3] user #PF at 0x100000 (err=0x7) -> killed (exit 142)`.
- **GS MSRs are saved/restored across ring 3**: a `syscall`-initiated exit
  (`SYS_EXIT`) long-jumps out of the entry path and skipped the matching `swapgs`,
  leaving GS swapped for the next entry.
- Two shell input bugs: the prompt was reprinted on every `-EAGAIN`, and a single
  keystroke was treated as a command (read(0) returns as soon as one char is
  available, so the shell accumulates until newline).

### Verification
- `userspace selftest: RESULT PASS (9/9)`, `ring3 selftest 9/9`,
  `int80 selftest 2/2`, regression otherwise unchanged (self-tests 13/14, rtc 8/8,
  pipe 16/16, FAT32 write+ops PASS, host 17/17, AP online, ping, mouse, sudo 23/23).
- Interactive ring-3 shell transcript: `help`/`ticks`/`pid` work, `hello` execve's the
  libc program in the same address space, `crash` (write to kernel memory) is killed
  with exit 142 while the kernel survives, and `ushell` can be re-entered repeatedly.

### Known limitations
- No `fork`/`wait4`: one process at a time (the scheduler still has the known
  dual-scheduler problem), so the shell cannot run a program in the background and
  return to itself - `execve` replaces it.
- The userspace helpers are in the kernel image (no ELF loader on the boot path yet).
- Interrupts *during* a syscall stay disabled (the ISR stub frame handling at CPL=3
  is exercised by the timer, not by nested re-entry).

## [v0.10.1-alpha]

The ported userland libc runs. v0.10.0 shipped the port with one diagnosed blocker
(the `int 0x80` frame layout); this patch fixes it and enables the programs.

### Fixed
- **The `int 0x80` frame offsets.** `struct moos_regs` declares `rax` at +0x00, but
  the shared ISR stub pushes the GPRs as `rax, rcx, rdx, rbx, rsi, rdi, rbp,
  r8..r15`, so in memory the layout is `r15 ... rcx, rax` - i.e. rax is at **+0x70**
  (the struct's tail, vector +0x78 / error +0x80 / rip +0x88, is what really
  matches, which is why every existing handler worked). `kernel/syscall/int80.c`
  now reads the arguments and writes the result with explicit offsets
  (`FRAME_RAX/RDI/RSI/RDX`). Before this, the handler saw `nr=0` / `nr=-38` and the
  libc programs hung in ring 3 with no output.

### Verification: the ported libc runs
```
[user] running 'probe': va=0x40000000 len=10249 stack=0x4000fff0
[probe] 1 int80 write ok
[probe] 2 puts ok
[probe] 3 printf ok argc=1 argv0=user64
[probe] 4 malloc ok len=32 str=abcdefghijklmnopqrstuvwxyzabcdef
[probe] 5 pid=0 ticks=1792728129
[probe] 6 exiting with 7
[user] 'probe' exited with 7
[user] running 'hello': va=0x40000000 len=5161 stack=0x4000fff0
hello from Vimtu64 C userland
[HELLO] argc=1 argv0=user64 pid=0 ticks=1792728129
[user] 'hello' exited with 0
int80 selftest: RESULT PASS (2/2)   (14 calls served, 0 -ENOSYS)
```
That is: a C program built against the ported libc runs at CPL=3, its `printf`
reaches the console through `int 0x80` -> `write(2)`, `malloc` and `string.h`
work, and its exit code comes back to the kernel.

### Regression
self-tests 13/14, rtc 8/8, pipe 16/16, ring3test 9/9, FAT32 write+ops PASS, host
17/17, AP 1 online, RTL8139 ping, PS/2 mouse, sudo 23/23 - all unchanged.

## [v0.10.0-alpha]

Ported a real userland libc from VimtuOS and wired the machinery to run it, which
uncovered and fixed three genuine kernel bugs. The ported programs themselves are
**not runnable yet** - the `int 0x80` own-ABI gate reads the wrong call number
(diagnosed below) - so this release ships the infrastructure and the kernel fixes,
not the milestone.

### Added
- **`user/lib/`** - VimtuOS' minimal libc, ported nearly verbatim (GPL-3.0, same
  project family): `string.c`, `stdlib.c` (real `malloc`/`free` free-list arena),
  `stdio.c` (buffered `printf`/`puts`), `syscall.c`/`syscall.S` (own ABI +
  Linux-number fallbacks), `crt0.S` (entry, `main(argc,argv,envp)`, `exit`), and
  its headers (`stdio.h`, `stdlib.h`, `string.h`, `unistd.h`, `errno.h`,
  `unistd.h`, `vimtu64.h`, `sys/types.h`, `sys/stat.h`, ...).
- **`user/lib/user.ld`** - flat-blob linker script at VA `0x40000000` (VimtuOS used
  4 GiB); `.text.start` first, `.l*` sections for `-mcmodel=large`, `.image_end`
  sentinel so the `.bss` tail is part of the blob.
- **`user/apps/hello.c`** and **`user/apps/probe.c`** (staged acceptance program:
  int-0x80 write -> puts -> printf -> malloc -> getpid/ticks -> exit(7)).
- **Build integration**: `scripts/build.py` compiles the libc once, links each app
  with the flat-blob script and embeds the blob in the kernel image
  (`_binary_<name>_bin_start/end/size`), 32 KiB load-window limit enforced.
- **`kernel/syscall/int80.c`** - the Vimtu64 own-ABI gate on vector 0x80 (DPL=3):
  write/read/open/close/getpid/ticks/sleep_ms/exit forwarded onto the Linux-numbered
  syscall table; everything else answers -ENOSYS.
- **`mmu_map_user_pages()` / `mmu_prepare_user_range()`** - map a fixed user VA
  window onto PMM pages (U/S=1, W for data, NX for stack), which is what a program
  linked at an absolute address needs.
- **`user_run_blob()` / `user_run_builtin()` / shell `run`** - the general ring-3
  program launcher (the v0.9.0 runtime only knew the one embedded asm blob).

### Fixed (all three found by this work)
- **`IA32_EFER.NXE` was never set.** `mmu_map_user_pages()` marks the user stack
  non-executable with PTE bit 63; with NXE off that bit is *reserved*, so every
  stack access raised a reserved-bit #PF. Symptom: the machine stopped silently
  right after "zeroed page 7" (QEMU `-d int` showed `v=0e CR2=0x0`).
- **`el0_resume_kernel()` violated the C ABI** (SysV): it restored only `rsp` and
  returned, leaving `rbx`/`rbp`/`r12-r15` holding whatever the user program left
  in them, so the caller's locals were garbage (`console_printf("%s", name)` with
  name == -38 -> #PF inside `console_printf`, CR2=0xffffffffffffffda). It now
  saves those registers in `el0_enter_user_saved()` and pops them on the way back.
- **`sys_exit()` indexed `sched_cpu.tasks[tid]` with `tid == -1`** when the kernel
  itself is the caller (the ring-3 programs run from kmain), writing out of bounds
  and corrupting kernel state. Guarded like the fd syscalls.

### Known blocker (why the ported programs do not run yet)
`int 0x80` *works* - the asm probe program calls `getpid` through it and gets an
answer - but for the libc programs the handler reads the wrong call number
(`nr=0` / `nr=-38` in the log). The reason: `struct moos_regs` declares `rax` at
offset +0x00, while the shared ISR stub pushes `rax` first, so it lands at +0x70.
The proper fix is a dedicated `int 0x80` stub that passes `(nr, a1, a2, a3)` to C
in registers instead of through that frame. Until then `user_run_builtin()`
refuses to start the libc programs (running one hangs the machine) and says so.

### Verification
- Regression unchanged and green: self-tests 13/14, FAT32 write+ops PASS, host
  17/17, AP 1 online, RTL8139 ping, PS/2 mouse, rtc 8/8, pipe 16/16, sudo 23/23,
  `ring3test` 9/9, and the asm ring-3 program still prints
  `hello from ring 3` / `int80 getpid=3` / `uname sysname=Linux` and exits 42.
- `hello` (5161 B) and `probe` (10249 B) build and link at 0x40000000 and are
  embedded in the kernel; the loader maps them, copies them and enters ring 3
  (QEMU `-d int` shows the calls), but the own-ABI frame bug stops them there.

## [v0.9.0-alpha]

**Ring 3 runs.** The audit's biggest gap - "everything is in ring 0, there is no
userland" - is closed: a real CPL=3 program executes, makes syscalls through the
`syscall` instruction, gets kernel data copied into its own buffer, and returns
an exit code to the kernel.

### Added
- **`user/init.S`**: the first user program (334-byte flat image, no libc). It
  calls `write(1, ...)`, `uname()`, `getpid()` and `exit(42)`.
- **`kernel/syscall/ring3.c`**: the ring-3 runtime - PMM-owned user pages mapped
  with U/S=1, SSE enabled (CR4.OSFXSR|OSXMMEXCPT, CR0.EM/TS clear), GS base set up
  for the syscall entry, `el0_validate` armed, 16 KiB dedicated syscall stack.
- **`el0_enter_user_saved()` / `el0_resume_kernel()`**: enter CPL=3 and come back
  when the program exits (`sys_exit` recognises a ring-3 caller).
- **Fault isolation**: an exception taken at CPL=3 kills the user program with
  Linux's `128+signal` convention and the kernel keeps running instead of
  panicking (or, worse, re-executing the fault forever).
- **`ring3` / `ring3test`** shell commands + a boot-time run with a 9-check
  acceptance suite.

### Fixed (each of these blocked ring 3)
- **`el0_enter_user()` was broken three ways** and had never been called: it
  pushed/popped its two arguments in the wrong order (CR3 got the *context
  pointer*), every `user_context_t` offset was wrong (fs_base read from offset
  112 = rax), and it built an iret frame then executed `sysretq`. Rewritten for a
  single address space with `iretq`.
- **`syscall.S` built an incomplete frame** (only the 15 GPRs), so `ctx->cs` /
  `ctx->rip` were read from stale stack - which is why the signal-delivery hook
  never fired. It now saves a complete `user_context_t` and returns with `iretq`.
- **`IA32_EFER.SCE` was never set**, so the very first `syscall` raised #UD
  (vector 6 at user rip+0x1c). Also fixed `STAR`: the SYSCALL field held 0x10
  (kernel *data*) instead of 0x08 (kernel *code*), and the SYSRET field was wrong.
- **`fd_tables_init()` was never called**: the per-task fd table was all zeros,
  so `write(1)` did not take the stdout path and `open()` from ring 3 would always
  have failed with EMFILE.
- **`sched_cpu.current == -1`** while the kernel itself makes syscalls (the
  boot-time ring-3 run) indexed `fd_tables[-1]` out of bounds and swallowed the
  program's output. fd 1/2 are now resolved before the table lookup, and every
  fd syscall validates the task slot.
- **The ring-3 syscall ran on the launcher's stack**, overwriting the return
  address that `el0_enter_user_saved()` had saved - so `exit(60)` "returned" into
  garbage (observed: kernel #UD at rip=0x3). It has a dedicated stack now.

### Verification
- Boot log with the program running end to end:
  ```
  [ring3] entering CPL=3: entry=0x0000000000daa000 ...
  hello from ring 3
  uname sysname=Linux
  pid=0
  [ring3] the user program returned (exit=42)
  [  OK  ] ring3: first user program ran, exit=42
  ```
- `ring3test`: **9/9 PASS** (blob, user pages, SSE, FPU flags, GS base, program
  ran, exit code 42, user PTE U=1, kernel text U=0).
- Regression unchanged: self-tests 13/14, FAT32 write+ops PASS, host 17/17,
  AP 1 online, RTL8139 ping, PS/2 mouse, rtc 8/8, pipe 16/16, sudo 23/23.

### Known limitations
- The program runs with **IF=0**: a hardware interrupt taken at CPL=3 does not
  return correctly yet (the legacy same-CPL ISR stubs assume the kernel frame),
  so interrupts are re-enabled only after control is back in ring 0. The program
  needs no timer; a real ring-3 preemptive path is the next step.
- One shared page table with U/S bits rather than a per-process address space, so
  no `fork`/`execve` of a second image yet; the ELF loader (`loader.c`) is wired
  to the new entry but unused by the boot path.
- Still no libc in ring 3 (the program is hand-written assembly), and
  `dup`/`ftruncate`/`readlink`/`symlink` remain `-ENOSYS` as documented in
  v0.8.0-alpha.

## [v0.8.0-alpha]

The ring-0 half of the audit's "unfinished" list: the syscall surface a libc
needs, a real wall clock, pipes, file-management commands, and signal delivery
wired into the one return path this kernel has.

### Added
- **56 syscalls registered** (was 22). New: `stat`/`fstat`/`lstat`, `access`,
  `lseek`, `ioctl`, `dup`/`dup2`, `fsync`/`fdatasync`/`sync`, `truncate`,
  `statfs`, `chdir`/`getcwd`, `mkdir`/`rmdir`/`unlink`/`rename`, `getdents64`,
  `chmod`/`umask`, `getpid`/`gettid`/`getppid`, `getuid`/`geteuid`/`getgid`/
  `getegid`/`setuid`/`setgid`, `uname`, `gettimeofday`/`time`/`clock_gettime`
  (now the real clock)/`nanosleep`/`times`, `kill`/`wait4`/`exit_group`,
  `sysinfo`/`getrlimit`/`setrlimit`/`prctl`/`sched_getaffinity`/`getcpu`,
  `pipe`/`pipe2`. Relative paths resolve against the cwd, `stat` fills Linux's
  byte-exact 144-byte `struct stat`, and `uname` reports `sysname = "Linux"` with
  release `6.1.0-sutureos` so a libc's checks pass.
- **CMOS RTC driver** (`arch/x86_64/rtc.c`): the wall clock was faked (a constant
  1234567890); it now reads the RTC once at boot (BCD/binary, 12h/24h, century
  register) and anchors the tick counter on it. `date` prints real UTC.
- **Pipes** (`kernel/ipc/pipe.c`): pipe fds live in their own number space and
  `read`/`write`/`close` route to them; EOF when writers close, `-EPIPE` with no
  readers, short writes when full, bounded wait when empty.
- **Shell**: `rm`, `mkdir`, `rmdir`, `touch`, `cp`, `mv`, `date`, `uname`, `free`,
  and three acceptance commands `systest` / `pipetest` / `rtctest`.
- **Signal delivery**: `sig_check_pending()` is called on the syscall return path
  for user tasks (it had no call site at all), and `kill(2)` delivers into it.

### Fixed
- **ramfs `rename` was a stub** returning `VFS_EPERM`: implemented as a
  same-directory rename (what `mv a b` in one directory needs) with EEXIST/EXDEV
  checks, which is what made `systest`'s rename check fail at first.
- **RTC 12-hour decoding**: the PM flag (bit 7) was still present when the hour
  was converted, so "1 PM" became 141 instead of 13. Strip it before converting.
- RTC init decoded the year twice (BCD-decoding an already-binary year), which
  made every read look implausible and left `date` at 1970-01-01.
- `date` padding: this kernel's `snprintf` has no `0` flag, so the formatter now
  pads manually (`2026-10-22 23:04:11 UTC`, not `2026-10- 1  1: 4:11`).
- The self tests used `%-43s`, which `console_printf` prints literally (its
  formatter has no `-` flag) - replaced with plain `%s`.

### Verification
- `systest`: **39/39 PASS** (stat/lseek/read/write/fstat, mkdir/getdents64/
  unlink/rmdir, rename, chdir/getcwd, getpid/getuid/geteuid, uname, real
  clock_gettime/gettimeofday/time, pipe over the syscall path, sysinfo,
  getrlimit, sync, and the honest -ENOSYS/-ENOTTY answers).
- `pipetest`: **16/16 PASS**; `rtctest`: **8/8 PASS** (BCD/binary/12h/leap/format).
- Interactive: `date` -> `2026-10-22 23:06:17 UTC`; `mkdir /demo`, `touch`,
  `cp /etc/motd /demo/b.txt` (92 bytes), `ls` (a.txt, b.txt), `mv` (c.txt),
  `rm`, `rmdir`, `free`, `uname -a` all worked.
- Regression unchanged: self-tests 13/14, FAT32 write+ops PASS, host 17/17,
  AP 1 online, RTL8139 ping, PS/2 mouse, sudo 23/23.

### Still open (the ring-3 half, next batch)
- No userland yet: `/init` is never executed, `dynlink.c` is unreferenced, and
  `dup`/`dup2`/`ftruncate`/`readlink`/`symlink` answer `-ENOSYS` because the fd
  table has no dup API and the VFS has no symlinks. e1000 (VMware networking),
  FAT32 LFN, ext2 write and the GUI work are untouched.

## [v0.7.0-alpha]

First real privilege model: uids/gids, `/etc/passwd` + `/etc/shadow` with hashed
passwords, a `/etc/sudoers` policy parser, and a `sudo` that behaves like Linux's
sudo (ticket cache, 3 password tries, NOPASSWD, `-l/-k/-v/-u/-i`, audit log).

### Added
- **Crypto primitives** (`lib/sha256.c`, `include/stitch/sha256.h`): SHA-256
  (FIPS 180-4), HMAC-SHA256 (RFC 2104) and PBKDF2-HMAC-SHA256 (RFC 2898), all
  covered by known-answer self-tests that run at every boot - a broken hash would
  otherwise let every password through.
- **User database** (`kernel/security/userdb.c`): parses `/etc/passwd`,
  `/etc/group` (Linux formats) and `/etc/shadow`, seeding them on first boot with
  `root`/`root` (uid 0) and `user`/`user` (uid 1000, member of `wheel`). Password
  hashes are salted PBKDF2-HMAC-SHA256 stored as
  `$sutureos$pbkdf2-sha256$<iters>$<salt>$<hash>` - deliberately not Linux's
  crypt format, because it is not one.
- **Credentials** (`kernel/security/creds.c`): per-task uid/euid/suid/gid/egid
  (Linux shape). `cred_set_euid(0)` fails for a normal user on purpose; only
  `cred_escalate_root()` - called by sudo after authentication - may raise it.
- **sudo** (`kernel/security/sudo.c`, `sudoers.c`): Linux sudo's contract -
  `sudoers` syntax (`user`/`%group HOST=(RUNAS:GROUP) [NOPASSWD:] CMND`, `Defaults
  timestamp_timeout`/`passwd_tries`), timestamp ticket cache (15 min, `-k`
  invalidates, `-v` refreshes), 3 attempts with `Sorry, try again.` and
  `sudo: 3 incorrect password attempts`, both denial messages, `sudo -l`,
  `sudo -u`, `sudo -i`, and one audit line per invocation in `/var/log/sudo.log`.
- **Shell**: `su [user]`, `whoami`, `id`, `passwd [user]` (two hidden prompts),
  `sudotest` (23-check acceptance), a prompt that shows the identity
  (`sutureos# ` as root, `user@sutureos$ ` otherwise) and real permission checks
  on the privileged commands `mount`/`umount`/`shutdown`/`reboot`/`kill`.

### Fixed
- **ramfs files were capped at 64 bytes** (`uint32_t data[16]`): `/etc/motd` had
  silently been truncated and `/etc/passwd` could not exist at all. Nodes now
  carry `XJ_VFS_MAX_FILE_SIZE` (2048) bytes - this is what made the user database
  possible.
- **Dropped keystrokes at typing speed**: the 8042 has a one-byte output buffer
  and the shell read it once per idle iteration, *after* draining the SMP work
  queue and the NIC ring, so fast input was lost (typing `su user` arrived as
  `user`). A 64-byte input ring is filled with a burst of polls and drained by
  `console_getc()`; the keyboard is now serviced before the other idle work.
- PBKDF2 iterations lowered from 10000 to 2000: 10k cost ~1 s per verification,
  which stalled the shell (and made the password prompt feel broken).

### Verification
- `sudotest`: **23/23 PASS** (hashes, accounts, shadow round-trip, policy,
  ticket, credentials, audit log).
- Interactive QEMU transcript: `su user` -> `user@sutureos$`; `mount ...` denied
  with `permission denied (are you root? try 'sudo mount')`; `sudo -l` lists the
  policy after the password; `sudo mount fat32 0 /mnt/sudomnt` actually mounts and
  logs `RUN user=user runas=root cmd=mount ...`; a second `sudo` runs without a
  password (ticket); `sudo -k` forces the prompt again; 3 wrong passwords produce
  `sudo: 3 incorrect password attempts`; `su root` restores `sutureos#`.
- Regression: self-tests 13/14, FAT32 write+ops PASS, host verifier 17/17,
  AP online, RTL8139 ping, PS/2 mouse - unchanged.

### Known limitations (stated, not hidden)
- This is a **policy layer, not a security boundary**: every task still runs in
  ring 0 and the shell is the only user, so kernel code can bypass sudo. It
  becomes a real boundary when ring-3 userland lands; the cred API already has
  Linux's uid/euid/suid shape so the switch is mechanical.
- Linux sudo itself is a setuid userspace program built on PAM/crypt(3)/termios.
  None of those exist here (no libc in the image, 22 syscalls), so the behaviour
  was ported rather than the binary; password hashing is PBKDF2-HMAC-SHA256
  instead of yescrypt, and there is no secure RNG yet (salts mix the TSC, a
  counter and the user name).
- No `sudoedit`, no PAM modules, no LDAP, no `Defaults` beyond the two above, no
  per-command argument granularity beyond the command name.

## [v0.6.2-alpha]

Keyboard fix release. Typing lost characters (the shell's first keystroke after
boot, and whole words depending on mouse traffic) and the desktop froze a few
seconds after `startgui`, which also made it look like "the keyboard does not
work". Both root causes are documented below.

### Fixed
- **Keyboard starvation (characters/words swallowed)**: the 8042 output buffer
  is shared by keyboard and mouse, and `mbos_kbd_poll()` returned `-1` on an aux
  (mouse) byte *without reading it*. The buffer therefore stayed full and the
  keyboard byte behind it was never read, so typing died until an IRQ1 handler
  happened to consume the aux byte as a scancode. Reproduced on the released
  v0.6.1-alpha: typing `startgui` at the prompt produced no input at all.
  `mbos_kbd_poll()` now drains aux bytes into the mouse decoder
  (`mbos_mouse_feed_byte()`) and returns only scancodes.
- **GUI froze ~4 s after startgui** (frames stopped while `g_tick_count` kept
  advancing, so the desktop looked dead and ignored the keyboard): the frame
  loop called `sched_yield()`, which switches to a stale EEVDF context that
  never comes back. Removed; `gui_pace()` already blocks for one tick.
- **Mouse was initialised twice** (once at boot, again on GUI entry): the second
  `0x20` config-byte read returned a pending data byte (observed `0x9e`) and its
  `0xF6` went unanswered. GUI entry now only queries `mbos_mouse_present()`.
- **`scripts/build.py` / `build_iso.py` hardcoded ROOT** to the main checkout, so
  building from a git worktree silently compiled the wrong sources into the main
  `build/` dir and left stale objects that got linked into a later build (which
  surfaced as an intermittent "hangs after `[SMP] starting AP 1`"). ROOT now
  follows the script location, with `SUTUREOS_ROOT` as an override.

### Added
- `[kbd] key #n sc=.. ch=..` diagnostics (first 12 keys) and a `[gui] frame=..`
  heartbeat every 1000 frames: they separate "the byte never arrived" from "it
  decoded to 0" and "the loop died" from "the timer died" in serial-only runs.

## [v0.6.1-alpha]

Fixup release: the About window was still printing a hardcoded `v0.5.0-alpha`,
so a stale version string was baked into the ISO. Found by the new release
verification, which now also proves the version string is inside the artifact.

### Fixed
- GUI "About SutureOS" reads the version from `include/sutureos/version.h`
  instead of a literal, so the ISO can no longer ship an old version string.

### Added
- `scripts/verify_release.ps1`: proves a release is real - version string inside
  the ISO (and the previous version gone), asset `size`/`digest` read back from
  the API by asset NAME, optional byte-range download-back, every OLD release
  compared against a pre-publish snapshot, and the git side in sync.
- `scripts/publish_all.ps1`: the whole release in one command (snapshot ->
  commit/tag/push -> GitHub Release + ISO -> verification).
- `docs/RELEASING.md` documents the sequence and the checks.

## [v0.6.0-alpha] - unreleased

Kernel hardening on real hypervisors, a much more complete network stack, the
SquashFS filesystem, the boot-presentation rework and a usable GUI pointer.

### Fixed
- **AHCI/SATA on VMware**: the driver treated a lingering `DRQ` bit at command
  completion as a failure (`tf not idle after completion`), which made every
  read fail and left FAT32/ext2/SquashFS unmountable. Completion is now judged
  by `ERR`/`DF` + the fatal `PxIS` bits only, with a bounded settle wait and a
  sticky "device quirk" flag so the wait is paid once.
- **ACPI with a lot of RAM (hang right after `[SMP] BSP LAPIC timer armed`)**:
  with 4 GiB the firmware places the RSDT/MADT above the kernel's identity map
  and the first dereference froze the boot. ACPI structures are now mapped on
  demand (`acpi_touch()`), every length is validated before walking, and the
  MADT subtable walk stops on a zero-length entry instead of spinning.
- Terminal clear actually clears: flanterm does not implement `ESC[2J`, so the
  clear was a no-op; it now erases row by row (`ESC[<row>;1H` + `ESC[2K`), flushes
  the pending double buffer first, and wipes the framebuffer pixels that the
  early fbcon log left behind.

### Added
- **TCP passive open** (`tcp_listen`/`tcp_listen_accept`) plus a one-slot
  out-of-order reassembly buffer, verified by three independent acceptance
  paths (guest as client 7/7 + 6/6, guest as server through QEMU `hostfwd` 8/8,
  and an in-kernel injected-segment self-test `tcpooo`).
- **Socket ABI for `SOCK_STREAM`**: `socket/bind/listen/accept/connect/send/recv/
  shutdown/close` now route to the TCP stack; `tcpapi` echoes through that ABI
  only (8/8).
- **SquashFS 4.0 read-only driver** (gzip data blocks, compressed and raw
  metadata, fragments, id table, fast/extended symlinks), with a shared RFC1951
  inflate extracted from the deb code. Verified by a self-written image
  generator, an independent verifier (83/83) and a host harness that compiles
  the real driver (138/138).
- **Boot presentation**: Limine boots straight into the kernel (no menu), the
  English log scrolls, then the screen is cleared and a SutureOS banner is
  printed before the shell prompt; `startgui` enters the desktop.
- **Console log ring** (128 lines) and `log` / `dmesg` commands that auto-scroll
  to the newest line.
- **PS/2 mouse driver** (8042 aux port, polled), an on-screen arrow pointer, the
  taskbar system name turned into a **start button whose menu pops upwards**
  (Task Manager / Calculator / About SutureOS / Exit to terminal), clickable
  title-bar buttons and client-area clicks forwarded to apps.
- `mouseinfo` diagnostics (8042 status, config byte, device id, packet counts)
  and `startgui test` (pointer self-test through the real packet decoder).
- Host-side harnesses: `vmware_boot.ps1`, `vmware_ui_probe.ps1`,
  `tcp_server_acceptance.py` and a single-sourced version header
  (`include/sutureos/version.h`, also parsed by the ISO manifest).

### Changed
- FAT32 ops self-test now also covers `mkdir`/`rmdir`, `rename` and `unlink`
  (host verifier extended to 17 checks, including "no orphaned cluster chains").

## [v0.5.0-alpha]

Snapshot that the repository started from: GUI framework with Task Manager /
Calculator / About, TCP/IP + UDP/ICMP, several filesystems, SMP bring-up and the
Limine-based ISO. (Tagged retroactively on the commit whose message reads
"完成GUI、TCP/IP、多文件系统等重大更新，升版至 v0.5.0-alpha".)

## [v0.1.0-alpha]

Initial commit: bootable 64-bit kernel with 12/12 self-tests passing.
