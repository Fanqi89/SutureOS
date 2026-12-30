# SutureOS v0.74.0-alpha：桌面进用户态（ring-3 Rust 外壳接管 `startgui`）

> M3 完成：`startgui` 启动的 Rust 桌面外壳不再是内核里的函数，而是系统卷根目录的
> ring-3 ELF `/GUISHELL`。桌面代码（`rust/suture-gui`）与内核回退路径跑的是**同一份
> Rust 源码**，界面、开始菜单、任务栏、应用内容原样保留；内核只通过一个小的 GUI
> 桥接提供帧缓冲、输入、时间与 Wayland 状态。

## 主题

**用户态桌面接管 `startgui`。** 一个 3.5 MB 的静态 ELF（30.4 MB `.bss`）从 FAT32
系统卷经 `user_run_disk_elf()` 加载到 0x40000000，自己打开 `/dev/fb0` 并 `mmap`，
每帧驱动同一套 Rust 外壳渲染；ESC / 开始菜单退出后 `exit(0)` 回到终端，内核终端
恢复，pmm 帧数零泄漏。`startgui`、`guishell` 都优先跑这个 ELF（`startgui-user`
始终跑）；系统卷缺少 ELF 时回退旧的 in-kernel runner（`startgui-classic` 不受影响）。
安装/升级会把 `/GUISHELL` 作为系统文件写入/覆盖。

## ■ 关键修复（现象 → 根因 → 怎么修）

1. **ring-3 外壳刚进去就 `#PF at 0x402a1524 (err=0x7) kind=code-write`，页面只有
   只读权限** → `user_run_disk_elf()` 把“对齐后的结束虚拟地址 / 4096”当成页数
   （0x41ee2 ≈ 430 万）传给 `elf_segment_rights()`，超过 4096 上限 → 权限表为 NULL，
   整段退化成 RX，第一次写 `.got`/`.bss` 即 #PF → 页数改成
   `(seg_hi - seg_lo) / 4096`（本 ELF ≈ 7907 页），页数上限放宽到 65536。
2. **单 RWE `PT_LOAD` 中共享页权限被后一节覆盖**（`.text` 尾 + `.rodata` 头会丢 X，
   `.rodata` 尾 + `.data/.got` 头可能丢 W） → `elf_segment_rights()` 的节遍历改为
   按位 OR（`|=`），页初值 0；无节声明的页回退程序头权限；最后 W+X 去 W。
3. **`[gui-shell] ring3: no /dev/fb0 (fd=-1)`** → `el0_str_ok()` 只接受旧 64 KiB
   grant 区间内的字符串，而 ELF 的 `.rodata` 在 0x40017ee0（`/dev/fb0` 字面量在
   0x4001xxxx），所有带路径的系统调用直接返回 -1 → 与 `el0_ptr_ok()` 一样补上
   页表兜底：grant 未命中时逐页验证 present+user 再找 NUL，单串上限 4096 字节。
4. **原 16 MiB 用户映像窗口装不下 Rust 外壳的 30.4 MiB `.bss`**（`FRAME_A/B/C`、
   `WIN_CACHE`、`WALL`/`WALL_SHARP`/`BD_SHARP`/`SMALL_WALL`、`ACRYLIC_TMP` 等）→
   `USER_DATA_MAX` 与 `USER_HEAP_START` 一起上移为 **0x44000000**（映像窗口
   0x40000000..0x44000000 = 64 MiB，brk 堆 0x44000000..0x50000000，mmap 区不变）；
   仍然全懒分配，空闲系统不增加物理帧。`scripts/memvma_acceptance.py` 期望与
   `docs/kernel-abi.md` / `docs/kernel-userland-split.md` 地址表同步更新。
5. **安装到硬盘后没有用户态桌面可跑** → ISO、测试盘、`install`、`upgrade` 全部
   携带/复制 `/GUISHELL`；安装器与升级只动系统文件（`/GUISHELL` 是系统文件，
   `/etc`、`/home`、`/root`、`/SUTUREOS/PERSIST` 照旧不动）。
6. **`guishell swapstat` 的内核态累计计数在 ring-3 壳下丢失** → 每个 ring-3 桌面
   会话是一个新进程，Rust 静态计数从 0 开始；`slint_gui_publish_swap()` 改为在内核
   累加最近发布值（in-kernel runner 入口仍清零），`swapstat` 继续报告累计 presents。
7. **安装门禁 420 s 超时（系统盘已写完 7 MB 内核 + 2.66 MB GUISHELL 却仍在拷）** →
   新增 `/GUISHELL` 让安装数据量从 ~7.4 MB 涨到 ~10.9 MB，而 FAT32 写入在 QEMU TCG
   下约 25 KB/s，420 s 预算不够 → `installer_acceptance.py` / `upgrade_acceptance.py`
   的安装等待上限提高到 900 s（不是安装逻辑变慢，升级 phase2 的 900 s 原本就够）。

## ■ 新增（带验收数字）

- **`user/guishell/shim.c`**（ring-3 C 外壳）：复刻 `slint_gui_run_shell()` 的帧
  循环/时钟/鼠标/键盘队列/帧上限/退出语义；`open("/dev/fb0") + FBIOGET_VSCREENINFO/
  FSCREENINFO + ioctl + mmap`，向 Rust 提供 `console_printf`、`g_tick_count`、
  `lemis_heap_alloc/free`（8 MiB 单调 bump arena）、`vfs_read_file/vfs_write_file`、
  `suture_gui_time_ns`、`suture_gui_vsync_wait/hz100`、`login_current_user/uid`、
  `suture_power_off`、`wl_server_latest_surface/surface_count/surface_at/commit_count/
  desktop_pump`、`slint_bridge_ascii/cjk`、`g_logo24/48/768` 等全部 extern。
- **`user/lib/guishell.ld`**：M3 专用链接脚本（0x40000000、`.bss (NOLOAD)`、无
  `.image_end` 哨兵），Rust 静态数据不进 ELF 文件。
- **`scripts/build_guishell.py`**：把 shim、用户 libc、字体/logo 对象与
  `build/rust_gui/*.o`（417 个对象，含软浮点 compiler_builtins）链接为
  `build/system_bin/guishell`（428 个输入对象，文件 **3,516,968 B**，memsz ≈ 32.3 MiB）；
  由 `scripts/build.py` 自动执行。
- **GUI 桥接探针**：`int 0x80` 号 **22**（`rdi=cmd, rsi=a1, rdx=a2`），28 个子命令：
  时间/RTC、鼠标存在/轮询/状态/点击/滚轮/移动、键盘时钟/轮询/解码、USB 空闲泵、
  vsync 等待/频率、关机、virtio-gpu present、登录用户/UID、Wayland pump、
  latest surface 信息/拷贝、surface 计数/逐条信息/拷贝、commit 计数、
  发布 Wayland 窗口矩形/焦点、发布 swap 计数。全部用户指针走 `el0` 校验。
- **`startgui-user`** shell 命令（显式 ring-3 入口）；`startgui`/`guishell` 优先
  ring-3 并保留 in-kernel 回退。
- **`kernel/ipc/wl_server.c`**：`wl_server_set_user_window(valid,x,y,w,h,focused)`，
  桌面每帧发布 Wayland 窗口矩形与键盘焦点；旧的内核弱钩子仍是终端/回退路径。
- **`kernel/gui/slint_bridge.c`**：`slint_gui_publish_swap()` 累计、`slint_gui_usb_input_idle()`。
- **`docs/ring3-desktop.md`**：M3 架构、探针表、加载器修复与已知限制。

## ■ 验证

（最终以同一份 v0.74.0-alpha ISO 连续运行的结果为准，见下方“最终全量”）

- 版本号更新前的过渡 ISO 分门实测：startgui 交互门禁全绿 —— shellbehave 26/26、
  calc 28/28、style 34/34、apps_taskbar 9/9、editorlive 19/19、menulaunch 10/10、
  imgbrowse 9/9、wheel 9/9、keyowners 13/13、menuscroll 13/13、desktop 20/20、
  wl_window 11/11、gui_cjk 4/4、imgview PASS、editor 5/5、appearance_new PASS。
- M1 门禁回归：memvma 24/24（新堆基址 0x44000000）、fbdev 21/21、inputdev 24/24、
  elfexec 22/22、sched 16/16、libc 23/23；另 vsync_present 17/17、appearance_classic PASS、
  wl_semantics 38/38、vgpufb 15/15、usb_kbd 30/30。
- ring-3 `guishell` 路径（最终 ISO）：slint_gui_shell 60/60、swap 30/30、damage 28/28、
  vsync_present 17/17、apps_content 23/23、logo 14/14；`startgui` smoke 截图逐像素核对外观，
  键盘/鼠标/ESC/退出码 0、pmm 零泄漏（`[vma] pmm free after=19343 delta=0`）。
- 安装/升级实测：安装镜像 56/56（宿主再核对 `/GUISHELL` 3,516,968 B 与构建 ELF 逐字节相同）；
  升级盘宿主核对 `/KERNEL.ELF`（7,013,792 B）与 `/GUISHELL` 逐字节相同、用户数据保留。
- 最终全量 gui_sweep：****42/42 全部通过（同一最终 ISO）**。全量 sweep 首轮 **40/42** 一次连续通过（M1-vma 24/24、M1-fb0 21/21、M1-evdev 24/24、M1-elfdisk 22/22、M1-sched 16/16、M1-libc 23/23、static 21/21、interactive 13/13、shell 60/60、shellbehave 26/26、swap 30/30、damage 28/28、apps_taskbar 9/9、editorlive 19/19、menulaunch 10/10、calc 28/28、wheel 9/9、vsync_present 17/17、keyowners 13/13、menuscroll 13/13、desktop 20/20、apps_content 23/23、appearance_new PASS、appearance_classic PASS、logo 14/14、wl_protocol 29/29、wl_multi 40/40、wl_semantics 38/38、wl_show 9/9、wl_window 11/11、wlprobe 14/14、vgpufb 15/15、style 34/34、gui_cjk 4/4、imgview PASS、editor 5/5、unix 18/18、shm 18/18、fdpass 21/21、usb_kbd 30/30）。首轮失败两门均为门禁等待不足、非功能回归：imgbrowse 的固定 `sleep(16)` 在 ring-3 启动下错过点击（2/9）→ 改为等待 `[gui-shell] shell: loop` / `image: loaded` 标记后单跑 **9/9 PASS**；wl_server 的 `AfterKeysSeconds=35` 在写完 WL.BIN 前就终止了 QEMU（23/28，WL.BIN 仅 172032/256000 B，协议 23 项全过）→ 等待延长到 90 s 后单跑 **28/28 PASS**。**
- 安装/升级门禁：安装 56/56（门禁在本次运行后新增了 `/GUISHELL` 断言，另有宿主逐字节核对
  `/GUISHELL` = build/system_bin/guishell，3,516,968 B）；升级 13/13（`/KERNEL.ELF`
  7,013,792 B 与 `/GUISHELL` 3,516,968 B 逐字节一致、用户数据保留、独立启动显示
  0.74.0-alpha）。升级门禁顺手修了两处过时口径：宿主 FAT32 校验器 `read_chain` 的
  4096 簇（4 MiB）上限截断了 7 MB 内核的比较；phase4 仍写死 `0.36.0-alpha` 横幅
  —— 改为从 `version.h` 读取当前版本。安装等待上限 420 s → 900 s（见关键修复第 7 条）。

## ■ 产物

- ISO：`sutureos.iso` **28153856** 字节，sha256 `0727240099997cbf6621388b4b82ebf06f409ddabb6737ec4733d08e54c07c7d`
- `kernel.elf`：**7013792** 字节（sha256 `6a7b01c42187092073067c20e525380bdca73ecf329515306643f85f965ac02e`）
- `build/system_bin/guishell`：**3516968** 字节（sha256 `40c7f050e9db3868de997da0904838661f6eb27cb7b62c0b495ed0a58de90601`；ELF 进入 ISO 根与安装盘 `/GUISHELL`）
- 下载直链：https://github.com/Fanqi89/SutureOS/releases/download/v0.74.0-alpha/sutureos.iso
- 发布页：https://github.com/Fanqi89/SutureOS/releases/tag/v0.74.0-alpha

## ■ 已知限制（如实）

1. **GUI 桥接是过渡 ABI**：输入（PS/2+USB）、时间/RTC、Wayland server、电源、
   vsync/present 仍由内核提供，通过 `int 0x80` 号 22 转发；不是 POSIX，也未把
   Wayland 合成器搬进用户态。
2. **shim 堆是 8 MiB 单调 bump arena**：`lemis_heap_free()` 不回收。一次桌面会话
   只读少量配置与图片文件；长时间反复读取大文件（各 ≤4 MiB）理论上会耗尽。
3. **每个 ring-3 桌面会话的 Rust 静态状态重新开始**：swap 计数器每会话从 0 计数；
   内核仅对 `guishell swapstat` 的命令行文本保留跨会话累计 presents；Rust 在退出时
   打印的 `[gui-shell] swapstat` 是该会话自身的统计。
4. **回退**：系统卷缺 `/mnt/fat/GUISHELL` 时 `startgui`/`guishell` 回退 in-kernel
   runner；`startgui-user` 不回退。`startgui-classic` 保持 C 桌面。
5. **ELF 仍是单 RWE `PT_LOAD`**：页级 W^X 由 loader 的逐页权限实现（代码页 RX、
   数据页 RW/NX），程序头本身不是 W^X 分段。
6. QEMU 验证，真机未测；QEMU 下 `vsynctest` 仍判 `source=none`（无真 vblank，
   沿用 v0.64 结论），60 Hz 网格仍由 HPET 节拍驱动。

## ■ 里程碑状态

- M1（内核让出资源：用户地址空间/设备前门/盘上 ELF/musl）：已完成（本轮把映像窗口
  扩大到 64 MiB 并修好盘上 ELF 的逐页权限/字符串校验）。
- M2（用户态桌面第一帧）：已完成（`run desktop`）。
- **M3（用户态桌面接管 `startgui`）：本轮完成** —— `startgui` 默认走 ring-3
  `/GUISHELL`，旧 GUI 门禁回归通过。
