# SutureOS v0.77.0-alpha：终端配色与提示符 + 桌面终端应用（terminal colour theme, identity prompt & desktop terminal）

> 纯终端与桌面终端共用一套配色：**提示符亮绿、用户输入白色、命令输出蓝色
> `0x5B8CFF`、报错红色、上方系统信息亮青**。提示符统一为
> `用户名@主机名:当前目录$`，root 用 `#`，home 显示 `~`：ISO 安装镜像
> `user@suturekernel:~$`，已安装系统 `fanqi@suturekernel:~$` /
> `root@suturekernel:~#`；桌面终端的主机名是 `suture`（`user@suture:~$`）。
> **桌面原本没有终端应用**，本版补上：开始菜单第 7 行「终端」打开窗口槽 6
> 的终端窗口，命令在核心里执行、带颜色回到窗口，带 120 行回滚与独立的键盘归属。

## 主题

**终端主题。** 五个颜色收在 `include/sutureos/term_theme.h`：`TERM_THEME_PROMPT`
`0x33FF66`（亮绿）、`INPUT` `0xFFFFFF`、`OUTPUT` `0x5B8CFF`、`ERROR` `0xFF4D4F`、
`INFO` `0x2DE2FF`。内核控制台、发行版 shell、桌面终端（Rust 侧 `apps::TM_COL_*`）
引用同一组值。颜色只作用于屏幕：`term_set_fg()` 把 flanterm 的 SGR
`38;2;r;g;b` 直接写进 flanterm，不经过 `console_putc()`，串口日志与日志环
仍是纯文本。

**提示符。** `shell_format_prompt(out, cap, host)` 是唯一的格式来源：主机名
内核控制台传 `suturekernel`、桌面终端传 `suture`；用户名与 `#`/`$` 来自当前
登录身份（`login_session_user()` / `login_session_uid()`），ISO 安装镜像没有登录门，
用默认账号 `user`；当前目录等于该身份的 home 时显示 `~`，否则显示绝对路径；
`cd` 一次就刷新一次提示符。

**桌面终端。** 第 7 个窗口（槽 6）、开始菜单第 7 行「终端」，标题「终端」，
560×400 @ (232,132)，accent `0x36d399`，默认关闭（默认桌面截图像素不变）。
命令由内核的 `gui_term_run()` 经 `suturekernel_exec_line()` 在系统 shell 的同一个
会话里执行，执行期间打开控制台捕获钩子，把输出按「行 + 颜色」收走（单条命令最多
48 行 × 140 字节）；窗口把行压进 120 行静态回滚，用捕获到的颜色重绘。命令走白名单：
文件工具与系统信息类可用，其余红字拒绝。

## ■ 关键修复（现象 → 根因 → 怎么修）

1. **提示符只有一个固定串，不显示当前目录，root 与普通用户也分不清** → 旧提示符在
   `shell_init()` 里写好固定字符串，`cd` 只改 `g_cwd` 不刷新，`su`/`login` 各写各的 →
   统一由 `shell_format_prompt()` 从身份、host、home、`g_cwd` 生成
   `name@host:cwd$`（root 为 `#`）；`shell_set_cwd()` 每次改目录都刷新；新增
   `shell_enter_home()`，在控制台启动、登录门通过、`login_switch()` 成功后把 cwd
   置到该身份的 home（`vfs_mkdir_p` 兜底）；`g_shell.prompt` 64 → 128 字节。
2. **切换用户后仍停在旧用户的目录** → `login_switch()` 只换身份不换工作目录，`su`
   之后提示符该出 `~` 却显示上一个用户的路径 → `login_switch()` 成功后调用
   `shell_enter_home()`，提示符回到新身份的 home；`cd` 不带参数或 `cd ~` 也回 home。
3. **终端从上到下一个颜色，报错和正常输出混在一起** → `console_putc()` 没有前景色
   状态，flanterm 也只按默认色画 → `term_set_fg()` 发 SGR `38;2` truecolor，新增
   `console_set_fg()` / `console_get_fg()` 记住当前色；GUI 占用帧缓冲期间只记不发
   （`g_screen_enabled==0`），`console_screen_enable(1)` 回到终端时把记住的颜色补发。
4. **中文点阵不跟颜色** → 16×16 点阵由 CJK 覆盖层自己贴像素，一直用固定的
   `term_default_fg`，彩色行里的中文仍是白色 → 覆盖层每条记下绘制时的 `fg`，
   滚动重绘用记录色；新贴的字形用 `term_cur_fg`。
5. **带颜色的输出里，`sync: 2 ok, 0 failed` 这种零失败摘要会被判成错误（红字）** →
   `shell_puts()` 的行级分类只看关键词，`failed` 命中 `fail` → 先认零失败摘要
   （` 0 failed` / ` 0 failure` / ` 0 FAIL` / `fail=0` / `FAIL=0`）与 `PASS`
   （且不含 `FAIL`/`fail`）为正常输出，再查错误词表；`cat` 只走 `shell_putc`，
   `hexdump` / `grep` 打印数据本体时置 `g_shell_no_classify`，都不参与分类；
   没有换行的半行（登录提示、交互询问）保持调用者设的颜色。
6. **提示符带 `$`，既有验收脚本把它当正则行尾** → 约 50 个脚本的提示符等待串仍是
   固定串 `user@suturekernel$ `，`$` 在正则里匹配行尾，新提示符永远等不到 →
   统一改写为 `user@suturekernel:~\$ `，安装盘/持久化场景在已安装系统登录后
   等待 `root@suturekernel:~\# `（root 身份）；`verify_iso9660_read.py` 等
   原始正则里的 `$` 一并转义。

## ■ 新增（带验收数字）

- **终端配色主题**（`include/sutureos/term_theme.h`、`kernel/term/term.c`、
  `arch/x86_64/serial.c`、`kernel/core/kconsole.c`、`kernel/shell/shell.c`）：
  - 内核控制台：提示符亮绿 → 输入白 → 回车后先切输出蓝再 dispatch → 结束后提示符
    亮绿、输入白；banner 与系统信息亮青；登录门 `SutureKernel login:` / `Password:`
    亮青、输入白。
  - shell：`shell_puts()` 按行分类为蓝（输出）或红（错误），`shell_printf` 同；
    `pwd` 改走 `shell_printf`。
  - 验收 `scripts/terminal_theme_acceptance.py` **27/27 PASS**（新增，真 QEMU
    真键盘，宿主对 screendump 数像素）：
    - 纯终端：提示符 `user@suturekernel:~$ `；旧 `suturekernel# ` 不再出现；
      提示符绿 381 px、上方系统信息亮青 1231 px、`help` 输出蓝 5876 px、
      错误红 1395 / 2865 px 两处、输入白色。
    - 桌面终端：菜单第 6 行打开终端、`[gui-term] exec help rc=0`、`whoami`、
      未知命令 `foo` 被拒（串口 `[gui-term] exec foo rc=-1`）、无 PANIC；
      提示符绿 1022 px、欢迎行亮青 1321 px、`help` 蓝 10752 px、错误红
      3175 px、历史里的蓝字仍在。
- **提示符跟随身份与目录**（`shell_format_prompt()` / `shell_refresh_prompt()` /
  `shell_set_cwd()` / `shell_enter_home()`）：`user@suturekernel:~$ `、
  `root@suturekernel:~# `、`alice@suturekernel:~$ `；进入子目录后显示
  `user@suturekernel:/mnt/fat$ ` 形式的绝对路径。已安装系统的提示符跟随登录
  账号（`installer_acceptance.py` 的 root 登录段、`persistence_acceptance.py`
  的 `bob@…` 段均按此断言）。
- **桌面终端应用**（`kernel/shell/guiterm.c/.h` + `kernel/syscall/int80.c` +
  `user/guishell/shim.c` + `rust/suture-gui/src/{apps,shell}.rs`）：
  - 窗口：`WINS` 6 → 7，`win6()` = 终端 (232,132,560,400)，title「终端」，
    accent `0x36d399`，z=7，默认关闭；`draw_app_icon` 加终端 `>_` 字形
    （菜单第 7 行、任务栏与标题栏同源）。
  - 键盘归属：`KEY_OWNERS` 加第 5 项（slot 6 → `KeySink::Term`），启动日志
    `[gui-shell] key owners=5 mask=124`；`term_keys()` 把按键交给
    `apps::term_key()`：可打印 ASCII、Backspace、Enter、Ctrl+C、Ctrl+L；
    输入行缓冲 160 字节（最多键入 120 字节）；每次提交后重新取提示符
    （`cd` 后窗口里的 `~` 同步变化）。
  - 执行通道：内核 `gui_term_run(line)` 打开 `g_console_capture` → 白名单
    （`ls cd pwd cat write append hexdump wc head tail grep stat sync persist ps
    whoami id users date uname free df mount umount cpus log mouseinfo echo
    version uptime freemem fdpass shmtest unixtest sudotest`；`help`/`clear`
    内建）→ `suturekernel_exec_line()` → 捕获行（颜色取该行首个非空白字符的前景
    色）→ 串口审计 `[gui-term] exec <cmd> rc=N lines=M`；ring-3 侧通过
    int 0x80 新号 29..33（`GUI_TERM_PROMPT/EXEC/OUT_COUNT/OUT_GET/RESET`，
    带用户指针校验）转发。白名单之外的命令红字：`term: '<cmd>' is not available
    in the desktop terminal` + `term: use the system console for this command`。
    白名单的原因：捕获在关中断的 syscall 路径里执行，阻塞（等 tick/IRQ）、交互
    （`console_getc`）或切换桌面的命令会把会话挂死或拆掉。
  - 界面：深色屏体、亮绿提示符 + 白色输入、蓝/红/亮青输出、底部块光标、欢迎行
    `SutureOS 桌面终端` 与 `输入 help 查看可用命令`（亮青）；回滚 120 行 × 140 B
    静态数组，满则丢最旧。
  - 开始菜单 8 行注册表（6 窗口 + 终端 + 退出到终端），可视 6 行 324 px 不变，
    `menu_scroll_max=2`；`gui_menu_scroll_acceptance.py` **17/17**（Down×6 →
    `menu sel 6` + `menu scroll 1 2` + 最后槽是终端绿 272 px；再 Down 选中
    退出行 994 px）、`gui_keyowners_acceptance.py` **15/15**（5 个键属主、
    终端自己消费按键、不出现 `input win=6`）、`gui_wheel_acceptance.py`
    **9/9**（滚轮 `menu scroll 1 2` / `0 2`，滚动后最后槽是终端绿 274 px）。
- **桌面外观基线**：`docs/baseline/base_gui.png` 已按新图标字形重生；
  `gui_baseline_shot.py` 复核 `RESULT: PASS (desktop unchanged)`，动态矩形外
  **0 像素**（矩形内活数据 139 px）。终端窗口默认关闭，桌面静止画面不变。

## ■ 验证

- `py -3 scripts/build.py` → `build/kernel.elf` 6,933,736 B、
  `build/system_bin/guishell` 3,522,824 B；`scripts/build_iso.py` →
  `build/sutureos.iso` 28,000,256 B（sha256 见下方产物）。
- 版本串核对：`kernel.elf` 内 `0.77.0-alpha` 命中 3 次、`0.76.0-alpha` 0 次；
  `sutureos.iso` 内 `0.77.0-alpha` 9 次、`0.76.0-alpha` 0 次。
- `py -3 scripts/terminal_theme_acceptance.py` **27/27 PASS**。
- `py -3 scripts/gui_menu_scroll_acceptance.py` **17/17**、
  `gui_keyowners_acceptance.py` **15/15**、`gui_wheel_acceptance.py` **9/9**。
- `py -3 scripts/gui_baseline_shot.py` → PASS（动态矩形外 0 像素）。
一次连续 `gui_sweep.py` 全量 **42/43 PASS**（43 门串行，2 核机器不并行）。
唯一失败项 `vgpufb` 14/15 不是产品回归：v0.77 把 banner 与系统信息改成亮青
`0x2DE2FF`，该门禁仍按旧口径统计「近白像素 > 500」（该截图白 144 px、青
1221 px）。断言已改为统计主题色（青/绿/白 ±8）像素 > 500，**同一 ISO 单跑
15/15 PASS**。

其余 42 门一次通过：memvma 24、fbdev 21、inputdev 24、elfexec 22、sched 16、
libc 23、static 21、interactive 13、shell 60、shellbehave 26、swap 30、
damage 28、apps_taskbar 9、editorlive 19、menulaunch 10、imgbrowse 9、calc 28、
wheel 9、vsync 17、keyowners 15、**term_theme 27**、menuscroll 17、desktop 20、
apps_content 23、appearance_new/classic PASS、logo 14、wl_server 28、
wl_protocol 29、wl_multi 40、wl_semantics 38、wl_show 9、wl_window 11、
wlprobe 14、style 34、gui_cjk 4、imgview、editor 5、unix 18、shm 18、fdpass 21、
usb_kbd 30。

本轮同时修了三处门禁口径（都不是产品缺陷）：`persistence_acceptance.py` 的
phase 3 没有登录门步骤、自检基线还停在 13/14（现改为 16/16）；
`installer_acceptance.py` 的 `wait_ready()` 只认 `$` 结尾的提示符，root 登录后
是 `root@suturekernel:~#`（改为同时接受 `$` 与 `#`）；
`gui_virtio_gpu_fb_acceptance.py` 的 banner 像素按主题色统计。
安装 `installer_acceptance.py` **60/60**（ISO 真键盘装到 128 MiB 盘 → 宿主解镜像
核对 MBR/分区/FAT32 几何/kernel 与 guishell 逐字节/limine.conf/两个账户的
PBKDF2 → 只挂装好的盘启动，登录门 `SutureKernel login:` →
`root@suturekernel:~#` 提示符，`su alice` 与 `login alice` 都通过）；
终端-only 安装 `nogui_install_acceptance.py` **15/15**（不复制 /GUISHELL，
`startgui` 如实报 terminal-only）；持久化 `persistence_acceptance.py` **33/33**
（两次真启动：PERSIST 恢复 6 个文件、`bob` 账户与 NOTE.TXT 存活、`su bob` 得到
`bob@suturekernel:~$`）；覆盖式升级 `upgrade_acceptance.py` **13/13**（用 v0.35
旧 ISO 装盘 → v0.77 的 `upgrade` → `/KERNEL.ELF` 与 `build/kernel.elf` 逐字节
相同、PERSIST 标记保留、不带 ISO 启动报 SutureKernel 0.77.0-alpha）。
独立内核核心（`scripts/build_suturekernel.py` 重建）：`kcore_acceptance.py`
**26/26**（核心 2,660,656 B = 完整版 6,933,736 B 的 38%；banner 只报
SutureKernel 0.77.0-alpha、提示符 `suturekernel#`，核心自检 16/16，无
GUI/发行版 shell/Wayland 符号泄漏），反向测试 `kcore_reverse_test.py`
**15/15**（完整版 ELF 与注入的 shell.c.o / gui.c.o / wl_server.c.o /
slint_bridge.c.o 全部被符号与归档成员审计拒绝）。版本校验改为按当前主版本号，
不再硬编码 0.76.0。

## ■ 产物

- ISO 文件名：`sutureos.iso`，28000256 B
- sha256：`fe6285289746e24aac52230355fc4661b82e5ecdd6c58151d615b2e291d8c4d5`
- 下载直链：`https://github.com/Fanqi89/SutureOS/releases/download/v0.77.0-alpha/sutureos.iso`
- 发布页：`https://github.com/Fanqi89/SutureOS/releases/tag/v0.77.0-alpha`

## ■ 已知限制

- 桌面终端是白名单制：只允许列出的文件工具与系统信息命令；网络、音频、电源、
  安装、账户（`su` / `login` / `passwd` / `sudo` …）与 `startgui` 只能在系统控制台用，
  其它命令红字拒绝并提示改用系统控制台。
- 桌面终端没有管道、重定向、通配符、命令历史、方向键历史与 Tab 补全；输入行
  160 字节；单条命令的输出最多保留 48 行、每行 140 字节；回滚 120 行满则丢最旧。
- 桌面终端与系统控制台共用同一个 shell 会话（cwd 等状态），不是独立进程。
- 输出配色是行级关键词分类：含 `error` / `fail` / `cannot` 等词的行会变红
  （即使它只是普通文本）；零失败摘要与 `PASS` 行已豁免；`cat` / `hexdump` /
  `grep` 的数据本体不参与分类。
- 主机名是固定的：纯终端 `suturekernel`、桌面终端 `suture`，不读系统配置；
  提示符只在 cwd 恰等于该身份 home 时显示 `~`，子目录显示绝对路径而不是 `~/x`。
- 独立内核核心（SutureKernel core）没有发行版 shell，提示符仍是 `suturekernel# `
  （现在同样是亮绿色）。
- 终端窗口默认关闭，不占默认桌面像素；窗口里的文字只走内置 ASCII 8×16 与
  GB2312 16×16 点阵，不做换行排版（超长行按 140 字节截断）。
