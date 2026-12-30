# SutureOS M3：用户态桌面（ring-3 接管 `startgui`）

> 从 v0.74.0-alpha 起，`startgui` 的 Rust 桌面外壳不再是内核里的函数，
> 而是系统卷上的一个 ring-3 ELF（`/GUISHELL`）。内核只负责加载它、把帧缓冲
> 和输入等资源通过一个小桥接交给它；桌面代码（`rust/suture-gui`）与内核路径
> 运行的是**同一份 Rust 源码**，外观与行为保持不变。

## 1. 组成

| 文件 | 作用 |
|---|---|
| `user/guishell/shim.c` | ring-3 C 外壳：`main()` 复刻原 `slint_gui_run_shell()` 的帧循环；提供 Rust 需要的全部 extern（`console_printf`、`g_tick_count`、堆、VFS、时间/vsync、Wayland、login、电源、字体/logo、Wayland 矩形）。帧缓冲用 `/dev/fb0` + `mmap`。 |
| `user/lib/guishell.ld` | 专用链接脚本：0x40000000 起，`.bss (NOLOAD)`，无扁平 blob 的 `.image_end` 哨兵（Rust 的 ~30 MiB 静态缓冲不进文件）。 |
| `scripts/build_guishell.py` | 把 `user/guishell/shim.c`、用户 libc 目标文件、`font.c`/`cjk16.c`/`logo_assets.c` 与 `build/rust_gui/*.o`（417 个对象，含 compiler_builtins）链接成 `build/system_bin/guishell`（约 3.5 MB 文件、30.4 MB `.bss`）。由 `scripts/build.py` 自动调用。 |
| `scripts/mkfat32_testimg.py` | 测试卷根目录附带 `GUISHELL`（存在时）。 |
| `scripts/build_iso.py` | ISO 根目录附带 `GUISHELL`。 |
| `kernel/install/installer.c` | 安装与升级（覆盖式）都把 `GUISHELL` 作为系统文件复制到系统卷根。 |

内核侧改动：

- `kernel/syscall/int80.c`：新增自有 ABI `int 0x80` 号 **22**（`rdi=cmd, rsi=a1, rdx=a2`），
  把 ring-3 外壳需要的只读/低开销能力做成探针（见 §3）。
- `kernel/gui/slint_bridge.c`：发布最近一次 ring-3 会话的 swap 计数
  （`slint_gui_publish_swap`），`slint_gui_swap_report()` 优先返回它；暴露
  `slint_gui_usb_input_idle()`。
- `kernel/ipc/wl_server.c`：`wl_server_set_user_window()` 让 ring-3 外壳每帧发布
  Wayland 窗口矩形与键盘焦点（取代内核侧弱钩子）。
- `kernel/shell/shell.c`：`startgui` 优先运行 `/mnt/fat/GUISHELL`，系统卷没有该
  文件时回退内核 runner；`startgui-user` 始终跑 ring-3；`guishell` 同样优先 ring-3。
- `kernel/syscall/loader.c` / `ring3.c` / `el0_validate.c`：见 §4。

## 2. 启动流程

```
sutureos# startgui
  shell_cmd_startgui()
    vfs_stat("/mnt/fat/GUISHELL") == VFS_OK ?
      user_run_disk_elf("/mnt/fat/GUISHELL")       <- ring 3
        [bigelf] load entry=0x40000000 segments=1 total=0x41ee3000
        [gui-shell] ring3: pid=1 fb 1024x768 pitch_px=1024 base=0x60000000
        [gui-shell] clock utc=.. local=.. (+08:00)
        [gui-shell] shell: loop (mouse=1), ESC exits
        ... Rust shell frames ...
        ESC / 退出到终端 -> suture_gui_shell_exit()
        [gui-shell] shell: exit after N frames
        [gui-shell] swapstat presents=...
        /dev/fb0 close -> 内核终端恢复
      : slint_gui_run_shell()                       <- 旧系统卷的回退路径
```

`startgui` 的终端提示消息、`[gui-shell]` 日志前缀与退出码语义与之前一致。

## 3. GUI 桥接探针（`int 0x80` 号 22）

每帧调用，全部是非阻塞、只读或轻量动作；用户指针经 `el0` 页表校验。

| cmd | 名称 | 说明 |
|---|---|---|
| 1–3 | TIME_NS / TICKS / RTC_EPOCH | 时基、100 Hz tick、RTC |
| 4–8 | MOUSE_PRESENT / POLL / STATE / CLICK / WHEEL | PS/2+USB 鼠标输入 |
| 9–11 | KBD_MODS / POLL / DECODE | 键盘（解码折叠 Ctrl 控制码） |
| 12 | MOUSE_MOVE_TO | 启动时把指针放到 (w/2, h-120) |
| 13 | USB_IDLE | 每帧 USB HID 泵 |
| 14–15 | VSYNC_WAIT / VSYNC_HZ100 | QEMU 无真回扫时如实返回不可用 |
| 16 | POWER_OFF | F10 / 关机动画结束后的 S5 关机 |
| 17 | VGPU_PRESENT | virtio-gpu / vmsvga 呈现钩子 |
| 18–19 | LOGIN_NAME / LOGIN_UID | 当前登录用户 |
| 20 | WL_PUMP | `wl_server_desktop_pump()` |
| 21–26 | WL_LATEST_INFO / COPY / COUNT / AT_INFO / AT_COPY / COMMIT_COUNT | 读取 Wayland 已提交 surface（最大 320x200x4） |
| 27 | PUBLISH_WINDOW | 每帧发布 Wayland 窗口矩形/焦点 |
| 28 | PUBLISH_SWAP | 退出时回传本会话 present 计数（内核累加） |

## 4. 地址空间 / ELF 加载器（M3 必需修复）

1. **映像窗口 16 MiB → 64 MiB**：`USER_DATA_MAX = USER_HEAP_START = 0x44000000`
   （`kernel/syscall/userspace.h`）。Rust 外壳的 `.bss` 约 30.4 MiB（`FRAME_A/B/C`、
   `WIN_CACHE`、`WALL`/`WALL_SHARP`/`BD_SHARP`/`SMALL_WALL`、`ACRYLIC_TMP` 等），
   原 16 MiB 装不下。brk 堆基址随之上移，仍止于 0x50000000（mmap 区起点）；所有页
   仍是懒分配，空闲系统不多占帧。
2. **ELF 页数计算**：`user_run_disk_elf()` 原来把“对齐后的结束虚拟地址 / 4096”
   当页数传给 `elf_segment_rights()`（0x41ee2 = 430 万），超过权限表上限后整段
   退化为 RX，写 `.got`/`.bss` 的第一次写就 #PF（`kind=code-write`）。改为
   `(seg_hi - seg_lo) / 4096`，上限放宽到 65536 页。
3. **逐页权限合并**：单 RWE `PT_LOAD` 里 `.text` 尾与 `.rodata` 头、`.rodata` 尾与
   `.data/.got` 头共享页。`elf_segment_rights()` 改为按位 OR（不再后节覆盖前节），
   末尾 W+X 去 W；没有节声明的页回退到程序头权限。
4. **用户字符串校验兜底**：`el0_str_ok()` 原来只认旧 64 KiB grant 范围，
   映像超过它后 `open("/dev/fb0")` 等带路径的系统调用直接 -1。现在与
   `el0_ptr_ok()` 一样，grant 未命中时逐页查页表（present+user），单串上限 4096 字节。

## 5. 已知限制（如实）

- **桥接是过渡 ABI**：输入/Wayland/时间/电源等仍由内核提供，通过探针转发；
  它不是 POSIX/Linux 接口，也没有多桌面客户端并发的输入路由。
- **shim 堆是 8 MiB 单调 bump arena**：`lemis_heap_free()` 为空操作；每次
  `vfs_read_file` 分配后不回收。一次桌面会话读取量很小（配置文件、图片），
  但长时间反复切换大文件（各 ≤4 MiB）理论上可耗尽。
- **Rust 静态状态属于每个 ring-3 进程**：每次 `startgui`/`guishell` 都是新的进程，
  Rust 打印的 `[gui-shell] swapstat` 是该会话自身的统计；内核把每次会话的 presents
  累加，供 `guishell swapstat` 命令报告自上次内核 runner 以来的累计值（in-kernel
  runner 入口清零）。
- **回退路径**：系统卷没有 `/mnt/fat/GUISHELL` 时（旧安装盘升级前的状态）
  `startgui`/`guishell` 回退到内核 runner；`startgui-user` 不回退。
- `GUI_SHELL` ELF 是单 LOAD、文件内 RWX 段；页级 W^X 由 loader 的逐页权限实现
  （数据页 NX、代码页 RX），但 ELF 程序头本身不是 W^X 分段。
- 仍为单核 2 核 QEMU 验证，真机未测；`wl_pointer`/`wl_keyboard` 的已知限制沿用
  v0.73。`startgui-classic`（C 桌面）与 `guishell swapstat` 命令文本不变。
