# SutureOS v0.72.0-alpha

**设置变成真应用（四页签 + 滚动 + 开关）、新增第三种风格「高对比」；切换风格只改 GUI 与应用图标，背景一个像素都不动，也不再卡 2–4 秒；任务栏上点运行中的应用改成最小化/弹回；亚克力透视现在能看到叠在下面的那个窗口；实机 USB 键盘能打字了。**

同一台机器、**同一张壁纸**，只换了 GUI 风格与应用图标：

![玻璃 · Fluent（默认）](C:/Users/fanqi/Desktop/SutureOS/docs/screenshots/gui-v072-style-glass.png)

![扁平 · Flat](C:/Users/fanqi/Desktop/SutureOS/docs/screenshots/gui-v072-style-flat.png)

![高对比 · Contrast（本版新增的第三种风格）](C:/Users/fanqi/Desktop/SutureOS/docs/screenshots/gui-v072-style-contrast.png)

系统设置现在是真应用：四个页签 + 可滚动行（下图是「关于」页，账户页的用户名来自真实登录态）：

![系统设置 · 关于页](C:/Users/fanqi/Desktop/SutureOS/docs/screenshots/gui-v072-settings-about.png)

---

## ■ 关键修复（现象 → 根因 → 怎么修）

1. **切风格时背景也变了** → 壁纸缓存是"按风格重建"的（`build_caches()` 里的 flat 分支把整屏刷成纯色 `0x0e1726`）→ 壁纸改为**与风格完全无关**，只在开机或换壁纸时构建；扁平/高对比风格改为在壁纸上面画不透明面板。门禁用逐像素比对证明三种风格下壁纸差值为 **0.00**。
2. **切换风格卡 2–4 秒** → `set_style()` 每次都调 `build_caches()`，重画 1024×768 壁纸 + 256×192 box-blur → 删掉这次重建，改成**只重绘风格拥有的区域**（所有可见窗口含阴影边距 + 任务栏 + 开始菜单 + 右键菜单），日志给出 `style switch N scheduled damage repaint ms=0 (no cache rebuild)` 与 `style repaint: 4 damage rects, wallpaper untouched`；合成器 oracle 仍 0 mismatch。
3. **点任务栏上正在运行的应用会放大/缩小** → 窗口按钮的**双击**分支调用了 `request_maximize` → 双击最大化整个删除：单击时"已聚焦则最小化、否则弹回并聚焦"。最大化仍可用，入口是标题栏中间控件与右键菜单（用户要求）。
4. **亚克力的透视只看得到桌面背景** → 磨砂源 `SMALL` 只是**壁纸**的模糊镜像，所以窗口永远像浮在空桌面上 → 新增窗口栈感知的 backdrop：`WALL_SHARP`（壁纸锐利降采样）、`BD_SHARP`（按下层窗口在 z 序里逐个降采样贴入）、`SMALL`（当前要用的模糊结果）。每个窗口的 `backdrop_key` 只包含**与它相交的下层窗口**，所以别处窗口移动/重绘不会让这扇窗的玻璃层失效；拖动时走"仅壁纸"轻量路径（保持 v0.68 的实时玻璃手感），松手后跑一次完整重算。日志 `backdrop pass N: M regions, T ticks`。
5. **实机 USB 键盘完全无输入** → 内核只有 EHCI（USB 2.0）驱动，而现代实机基本只有 xHCI（USB 3.x）控制器；且 GUI 的三个帧循环只读 PS/2。修法两步：① 新增 `kernel/drivers/usb_xhci.c`（PCI 0C0330 → BIOS→OS handoff → HCRST → 命令环/事件环/ERST/DCBAA/interrupter → Enable Slot → 端口复位 → Address Device 两趟 → SET_CONFIGURATION → Configure Endpoint → boot 键鼠中断 IN 轮询 → 根端口重扫）；② 把 EHCI 与 xHCI 的 HID 报告**统一翻译成 PS/2 set-1 扫描码**注入既有输入路径（`mbos_kbd_inject_scancode` / `mbos_mouse_inject_report`，鼠标复用 16 项按键边沿队列），于是 shell、GUI、Wayland 的 `wl_keyboard`/`wl_pointer` 全部自动拿到 USB 输入，**PS/2 原路径一行未改**。
6. **高对比风格第一版面板是半透明的** → `round_rect()` 在 `r = 0` 时把每个像素的覆盖率夹到 0.5（到夹取中心的距离恒为 0，`cov = 0.5 - 0`），所谓"不透明黑面板"实际只有 50% 黑 → 直角面板改走整数 `rect_fill` + 3 px 白边（同时也是更快路径，不触发每像素软浮点 sqrt）。

## ■ 新增

| 能力 | 内容 | 证据 |
|---|---|---|
| **系统设置变成真应用** | 四个页签（账户 / 外观 / 系统 / 关于）+ 行区域滚动（滚轮）+ 开关行；点击命中与绘制共用同一套布局常量 | 冒烟里逐个点开 `settings tab 0/2/3`；外观页三行分别切换风格、壁纸、动画 |
| **账户页读真实数据** | 用户名与账户类型来自 `login_current_user()/login_current_uid()`（不再是写死的 "alice"），系统页显示版本 / 分辨率 / 运行时间 / 应用数 | 界面文案随真实登录态变化 |
| **第三种风格：高对比 Contrast** | 纯黑面板、3 px 白边、直角、白字；`SHELL.CFG` 新增 `style=contrast`；风格行按 玻璃→扁平→高对比→玻璃 循环 | 冒烟三次点击分别命中 `style: flat` / `style: high contrast` / `style: glass`，且每次都只有 `style repaint`、没有 `caches rebuilt` |
| **图标随风格变** | 玻璃=伪 3D 玻璃盘（投影 + 纵向面渐变 + 顶部高光带 + 底部压暗 + 1 px 内高光 + 白字形）；扁平/高对比=平板 + 白字形（高对比再加白色外轮廓）。全部整数运算 | 门禁断言玻璃下图标"顶亮底暗"，平板下"上下一致" |
| **壁纸机制（图片）** | 设置 → 外观 → 背景壁纸：内置渐变 ↔ `/mnt/fat/WALL.BMP`。接受未压缩 BIFF BMP（24/32bpp，边长 ≤4096），最近邻缩放到 1024×768；文件不存在/格式不对时如实报告并保留内置壁纸 | 日志 `wallpaper: WALL.BMP not found (built-in kept)` / `WALL.BMP W x H decoded (scaled to 1024 x 768)` |
| **动画开关** | 设置 → 外观 → 动画效果：关闭后不再绘制打开/最小化/菜单的淡入淡出叠层（动作本身照常执行） | `settings anim 0` + 画面不再有淡出叠层 |
| **xHCI 主机控制器** | `kernel/drivers/usb_xhci.c`（1.8k 行）+ `.h`，轮询式，无中断投递 | 门禁 `usb_keyboard_acceptance.py` **30/30**；`-machine pc,i8042=off`（USB 是唯一输入源）下仍能打字、能移动指针 |
| **USB 输入进 GUI** | `slint_bridge.c` 的两个 GUI 帧循环每帧调 `usb_input_idle()` | 串口 `[gui-shell] input win=1 text=hello` 由 USB 键盘敲出 |

## ■ 验证

**同一份 ISO、一次连续 `scripts/gui_sweep.py` 全量扫 → 36/36 PASS**（串行，无并行 QEMU，无孤儿 VM；墙钟 45.3 分钟）

| 门禁 | 结果 | 门禁 | 结果 |
|---|---|---|---|
| 外观风格切换 style（v0.72 重写） | **34/34** | 桌面外壳 shell | **60/60** |
| 合成器 damage（oracle 0 mismatch） | **28/28** | 外壳行为 shellbehave | 26/26 |
| 桌面 desktop | 20/20 | 应用内容 apps_content | 23/23 |
| USB 键盘 usb_kbd（新登记） | **30/30** | 交换链 swap | 30/30 |
| 静态渲染 static | 21/21 | 交互层 interactive | 13/13 |
| 键盘归属 keyowners | 13/13 | 菜单滚动 menuscroll | 13/13 |
| C 桌面任务栏 apps_taskbar | 9/9 | 编辑器落盘 editorlive | 19/19 |
| 开始菜单 menulaunch | 10/10 | 图片浏览 imgbrowse | 9/9 |
| 计算器 calc | 28/28 | 滚轮 wheel | 9/9 |
| vsync 探测 vsync_present | 17/17 | Logo | 14/14 |
| 两套外观基线（新桌面 / C 桌面） | **0 像素** | 图片查看器 imgview / 编辑器 editor | PASS / 5/5 |
| wl_server | 28/28 | wl_protocol | 29/29 |
| wl_multi | 40/40 | wl_semantics | 38/38 |
| wl_show | 9/9 | wl_window | 11/11 |
| wlprobe | 14/14 | virtio-gpu 帧缓冲 vgpufb | 15/15 |
| GUI 中文 gui_cjk | 4/4 | unix / shm / fdpass | 18/18 / 18/18 / 21/21 |

- 冒烟 `build/smoke72.py` **24/24**（用户四条缺陷的像素级证据）。
- 开机自检 **16/16**；内核全局符号 **1453 个定义 / 0 重复**（169 个对象）。
- 用户报告的缺陷，每条都有可复算证据：三种风格壁纸逐像素差 **0.00**；切换日志 **ms=0** 且无 `caches rebuilt`；
  任务栏单击只出现 `minimize`/`restore focus`、**没有 `maximize`**；亚克力重叠区最小化前后像素差 **86–157**；
  USB 键盘在 `-machine pc,i8042=off`（PS/2 完全关闭）下仍能打字与移动指针。
- 门禁这一轮自己抓到两个真 bug（都由本版新代码引入、已修复）：`draw_live()` 用实时 tick 而不是帧内钉住的时间
  （damage 帧与 oracle 整屏重绘跨整秒时会画出不同数字）；`update_backdrops()` 重渲窗口层/重算模糊后没有把
  对应矩形加进 damage（几何没变但像素变了）。修复后 `guishell_damage_acceptance.py` 28/28、oracle mismatch=0。

## ■ 产物

- `sutureos.iso` **24,041,472 B**，sha256 `a20393c8eb65073387ecc245e1b87c950870edce4b2864346a8b99108f3eddcd`
- `kernel.elf` **6,715,784 B**
- ISO 内 `0.72.0-alpha` 命中 5 次，上一版 `0.71.0-alpha` 命中 0 次
- 直链 https://github.com/Fanqi89/SutureOS/releases/download/v0.72.0-alpha/sutureos.iso
- 发布页 https://github.com/Fanqi89/SutureOS/releases/tag/v0.72.0-alpha

## ■ 已知限制

- **xHCI 只在 QEMU 验证，实机未测**。原始缺陷来自用户真机，仍需要一次真机复测才算闭环；QEMU 的 `usb-kbd` 挂在 USB2 端口，**SuperSpeed 路径实现了但没被真实 exercising**。
- 仅 boot HID（无 HID report descriptor 解析器，非 boot 设备只记录描述符长度）；xHCI **没有大容量存储**（存储仍走 EHCI）；无 hub、无 isochronous、无中断投递（全轮询）；热插拔代码在但只验了开机枚举。
- USB 键盘**按住不会自动重复**（boot 报告只在变化时发送，PS/2 有硬件重复）；没有 LED/指示灯同步。
- 图片壁纸只接受 **BMP 24/32bpp 未压缩**（不支持 PNG/JPEG/索引色/RLE），固定缩放到 1024×768（不裁剪不留边）；**默认图片尚未选定**，所以出厂默认仍是内置渐变。
- 亚克力 backdrop 只看**与自身相交的下层窗口**；拖动期间玻璃按壁纸锚点采样（松手后校准一次）；最大化/还原过渡期间的下层窗口不参与 backdrop 采样。
- 直角样式（高对比）没有阴影与模糊，这是该风格的定义而非缺陷；三种风格都是固定色板，不支持自定义配色/圆角/字体。
- 动画开关只在本次会话生效，不写入 `SHELL.CFG`。
- 设置页的键盘导航（Tab/方向键）尚未接入，只有鼠标点击 + 滚轮。
- 全部验证在 **QEMU 11.1 + TCG** 上完成，真机未测；TCG 下帧率仍是 2–15 fps 量级，不代表真机性能。
