# SutureOS 桌面外壳视觉规范（v0.60 打磨目标）

用户 2026-11-03 定的方向：**统一圆角 + 轻亚克力（只用于背景与浮层）+ 微透叠层 + Win11 Fluent 为底 +
拟物化伪 3D 应用图标 + 轻微空间感（3D 只做空间感，不喧宾夺主）**。
v0.59 已把"有"做出来（圆角/亚克力/伪 3D 图标/淡入淡出），本文件是**继续打磨**时的量化口径：
所有改法都要按这里的 token 走，避免"这里圆一点、那里亮一点"式的随机漂移。

## 1. 设计 token

| 类别 | token | 值 | 说明 |
|---|---|---|---|
| 窗口圆角 | `R_WIN` | 12 px | 现有 `CORNER_COV` 表按 r=12 预计算，**不要再引入 f32 sqrt** |
| 行/按钮圆角 | `R_ROW` | 8 px | 设置行、菜单行、任务栏按钮 |
| 图标圆角 | `R_ICON` | 3 px（22 px 图标）/ 2 px（14 px 标题栏图标） | 用逐行 inset，见 `draw_app_icon` |
| 阴影 | `SHADOW_RING` | 8 环，α = 0x22…0x02 | 每环 4 个 rect_fill，只画周长 |
| 窗口体 | `BODY_ALPHA` | 0x2a 白色叠层 + 采样预模糊壁纸 | 提高可读性只能微调 ±0x04 |
| 标题条 | `TITLE_ALPHA` | 0x14 白 + 1 px accent(Q=0x2a) 下边线 | |
| 发丝边框 | `HAIRLINE` | 白 α=0x30 | 上下左右各 1 px，避开圆角区（±8 px） |
| 任务栏 | `TB_ALPHA` | 0x30 磨砂 + 0x08 白 | 顶部 1 px 高光 + 底部 1 px 暗边 |
| 浮层（开始菜单） | `MENU_ALPHA` | 0x34 磨砂 + 4 层阴影 | 打开 2 帧淡入（0x50→0x24） |
| 强调色 | `APP_ACCENTS` | `0x4f8dff` / `0x22c1a8` / `0xf5a524` / `0xe05a8a` | 蓝色留给新窗口 `0x7a5cff` |
| 文本 | `TEXT_HI/MID/LOW` | `0xecf2ff` / `0xc2d4ec` / `0x93a7c1` | GUI 用 `apps.rs` 里同一套 |

## 2. 本轮要落地的打磨点（按性价比排序）

1. **壁纸纵深**：在现有两块色斑之外，加一层极暗的边缘压角（vignette）与一条极淡的水平光带；
   壁纸同时是亚克力的采样源（`SMALL`），所以改一处两处都变。**保持暗部均值**（外观门禁与
   "最小化后该区域变暗"的断言都依赖背景足够暗）。
2. **窗口 chrome**：
   - 标题条左端加 accent 2×14 px 竖条（Fluent 的"应用身份"提示），标题文字保持 8×16；
   - 三个窗口控制按钮改成 18×18 圆角(4)块 + hover 时亮一档（hover 状态由 `hover_code` 伸入，
     注意**不要**让窗口层缓存带上 hover：hover 属于动态层）；
   - 主体加 1 px 顶部内高光 + 1 px 底部内暗边（"玻璃厚度"）。
3. **伪 3D 图标**：现有渐变盘 + 顶部高光已到位；补 1 px 内描边（亮 20%）与右下角反光，
   让图标在浅色/深色底上都"站得住"。图标尺寸不变（22 px 菜单 / 14 px 标题栏 / 48 px 商标）。
4. **任务栏**：窗口按钮圆角(8)、活跃项下划线改成 3 px 圆角条、hover 抬一档亮度；
   开始按钮保持 24 px Logo 平铺（**Logo 资产与 alpha 混合不要动**）。
5. **开始菜单**：行圆角(8)、行高 38 不变、选中/悬停 accent 竖条保留；底部加一行提示
   （`↑↓ 选择 ・ Enter 打开`，`TEXT_LOW` 0xd0）。
6. **过渡**：现有"打开/最大化/还原/关闭/最小化/菜单"六种都只是整块叠暗；本轮**不重做**动画
   （保持确定性，避免破坏 `intro fade`/`anim` 断言），只允许把菜单淡入从 2 帧拉长到 3 帧
   —— 前提是现有 `menu fade` 断言允许 3 行。

## 3. 硬约束

- 内核 `-mno-sse`：**逐像素禁止 f32**（软浮点一次调用数十 µs）。圆角/阴影/渐变只能用整数与查表
  （参考 `CORNER_COV`、`XMAP/YMAP`、`ROW_INSET`）。
- 光标美术**不变**（用户明确要求）。
- 启动呈现（终端 → banner → prompt）**不变**。
- 任何视觉改动都要：
  1. 重新生成 `docs/baseline/base_gui.png`（`py -3 scripts/gui_baseline_shot.py --save-baseline`），
     并在 CHANGELOG/README 里写明"外观基线本轮重生"；
  2. `py -3 scripts/gui_appearance_check.py build/acc_desktop1.ppm --profile new` 0 像素越界；
  3. 重跑 `scripts/gui_sweep.py`，逐条修因亮度阈值变化而失败的断言（**改断言要说明理由**，
     不允许把"画面上根本看不到"的东西断言通过）。
- 像素阈值型断言（`mean_brightness(...) > 90/80/70/55`、`< 90`、`|Δ| < 4`）在打磨后必须
  逐条复核：只允许调整**由打磨本身引起**的数值，不允许放宽到失去判据意义。

## 4. 验收口径

| 门 | 判据 |
|---|---|
| 外观门禁 | `gui_appearance_check.py --profile new` 0 px（基线本轮重生） |
| 桌面/外壳 | `desktop_acceptance.py` 19/19、`slint_gui_shell_acceptance.py` 55/55 |
| 静态/交互 | `slint_gui_acceptance.py` 21/21、`slint_gui_interactive_acceptance.py` 13/13 |
| 任务栏/应用 | `apps_taskbar_acceptance.py` 9/9、`gui_apps_content_acceptance.py` 25/25 |
| 视觉人工审查 | 截图逐张看：圆角是否连续、亚克力是否透出背景、文字对比度、图标是否"站得住" |

打磨不是"看起来变了"，而是"**每一条都能被截图与数字复核**"。

## 5. 本轮落地情况（v0.59.0 之后，未发布）

| 打磨点 | 状态 | 验收 |
|---|---|---|
| 壁纸纵深（顶部冷光晕 + 六环整数晕影，亚克力源同步） | 已落地 | 外观门禁 0 像素（基线已重生） |
| 伪 3D 图标内描边/侧棱光/底部反光 | 已落地 | slint_gui_acceptance 21/21、pps_taskbar 9/9 |
| 窗口 accent 身份条 + 玻璃内高光 + 倒角控制钮 | 已落地 | 外壳 55/55、合成器 23/23（oracle 0 mismatch） |
| 任务栏圆角按钮 / 圆角活跃下划线 / 顶部发丝高光 | 已落地 | 交换链 30/30、damage 23/23 |
| 开始菜单圆角行（行距 44 px 不变） | 已落地 | 外壳 55/55（菜单几何未移动） |
| 独立 Wayland 窗口（F2） | 已落地 | wl_multi 40/40 + 截图复核 |
| 过渡动画重做 | **未做**（本轮刻意保持确定性） | — |

基线重生流程已按本文件第 3 节执行：gui_baseline_shot.py --save-baseline → 门禁 0 像素 →
scripts/gui_sweep.py 全量回归。

---

# v0.72 外观风格（三套，可切换，当前生效）

从 v0.71 起桌面可以切换外观风格，v0.72 增加到三套；切换入口是
**系统设置 → 外观 → 外观风格**（点一下循环 玻璃 → 扁平 → 高对比 → 玻璃），
选择写进 `/mnt/fat/SHELL.CFG` 的 `style=` 行（`glass` / `flat` / `contrast`），重启保留。
默认值 = 玻璃，外观基线 `docs/baseline/base_gui.png` 钉的就是它。

**v0.72 的两条硬规则（用户明确要求）：**

1. **切换只改 GUI 风格与应用图标，背景不变。** 壁纸（以及由它派生的 `WALL_SHARP` /
   `SMALL` / `SMALL_WALL` 镜像）与风格完全无关，只在开机或换壁纸时构建；
   扁平/高对比风格是在**同一张壁纸**上画不透明面板。任何"按风格重建壁纸"的代码都是 bug。
2. **切换只重绘受损区，不再重建缓存。** `set_style()` 只做三件事：设 `STYLE`、失效所有窗口层、
   置 `style_dirty`；下一帧把"风格拥有的区域"（所有可见窗口含阴影边距 + 任务栏 + 开始菜单 +
   右键菜单）加进 damage。它**不再调用 `build_caches()`** —— 旧实现每切一次就要重画
   1024×768 壁纸 + 256×192 box-blur，QEMU TCG 下卡 2–4 秒。

| 风格 | 值 | token | 说明 |
|---|---|---|---|
| 玻璃 · Fluent | `STYLE_GLASS = 0` | `SHADOW_RING`、`frosted()` | v0.37–v0.70 的外观：渐变壁纸 + 两个柔光色块 + 六环晕影、亚克力窗体、8 层柔和阴影、半透明任务栏/开始菜单/右键菜单、伪 3D 应用图标 |
| 扁平 · Flat | `STYLE_FLAT = 1` | `FLAT_PANEL/TITLE/BAR/MENU/LINE/HOVER/PRESS/TEXT` | ConlyesOS 作者在 v0.70 交付的扁平语言：不透明面板、1 px 发丝线、无阴影无模糊、10 px 圆角、accent 是唯一彩色身份线索 |
| 高对比 · Contrast | `STYLE_CONTRAST = 2` | `CON_PANEL/TITLE/BAR/MENU/LINE/HOVER/PRESS/TEXT` + `CON_ACCENT` | v0.72 新增的无障碍风格：纯黑面板（`0x000000`）、**3 px 白色边框**、直角（radius 0）、白字、无阴影无模糊。唯一能扛住投影仪/劣质 TN 屏的一套 |

> 壁纸是**所有风格共用**的同一条 token（v0.72 起不再有 `FLAT_WALL`）。
> 风格只决定"盖在壁纸上的是什么"。

## 规则（扁平 / 高对比）

1. **不透明**：所有 chrome 表面 alpha=255，窗后不透视、不采样预模糊壁纸。
   提示：不要用 `round_rect(…, r = 0.0, …)` 画直角面板——该路径在 `r = 0` 时
   把每像素覆盖率夹到 0.5（到夹取中心的距离恒为 0），结果是 50% 半透明。
   直角面板一律走 `opaque_panel()`（整数 `rect_fill` + N px 边框）。
2. **无深度错觉**：没有投影、没有内高光、没有渐变；扁平风格层次由 1 px 分隔线 +
   三档色阶（面板 `0x161d29` → 标题条 `0x1f2734` → 发丝线 `0x2b3547`）表达；
   高对比风格由 3 px 白边 + 纯黑面 + 白字表达（对比度优先）。
3. **accent 唯一**：每个应用只有一个 accent 色，只出现在图标底板与标题条左侧 2 px 身份条。
   高对比风格里 accent 保留应用本色，但图标再加一圈白色轮廓，保证不靠颜色也能分辨。
4. **切换必须"重画"但只重画风格拥有的区域**：风格进入窗口层缓存键（`layer_key`），
   切换时失效所有窗口层并把窗口/任务栏/弹出层加进 damage；壁纸与磨砂镜像是
   风格无关的，**不重建**。不允许两套风格的像素混在同一帧里，也不允许为了切换去重建壁纸。

## 亚克力 backdrop（v0.72）

玻璃风格的磨砂不再只采样壁纸：`update_backdrops()` 在窗口栈变化时按 z 序把
**下层窗口**从各自的层缓存降采样（4:1 最近邻）贴进 `BD_SHARP`，再只对当前窗口
自己的矩形做 box-blur 写进 `SMALL`。

- `backdrop_key` 只包含**与该窗口相交**的下层窗口（槽号 + 几何 + 锚点），
  所以别处窗口移动或重绘不会让这扇窗的玻璃层失效（任务管理器心跳这类活数据也不进键）。
- 拖动期间不重贴不重渲（保持 v0.68 的"实时玻璃"手感：按当前锚点采样壁纸），
  松手后跑一次完整重算。
- 任务栏与两个弹出层的模糊按"壁纸 + 全部窗口"重算，因为它们盖在所有窗口之上。
- 8 条规则不变：任何"内容整体变但几何不变"的结构性变化必须整屏重绘，否则 oracle 会抓。

## 已知限制

- 三种固定风格，不支持自定义配色/圆角/字体。
- 壁纸图片只接受 BMP 24/32bpp 未压缩（`/mnt/fat/WALL.BMP`），最近邻缩放到 1024×768；
  默认图片尚未选定，出厂仍是内置渐变。
- 扁平/高对比风格没有独立的外观基线，只有 `gui_style_switch_acceptance.py` 的
  像素色值断言 + "三种风格壁纸逐像素相同"断言；基线仍钉在玻璃（默认）风格。
- 玻璃风格的 backdrop 只看与窗口相交的下层窗口；最大化/还原过渡期间的下层窗口不参与采样。
- 图标随风格换（玻璃=伪 3D 盘、扁平/高对比=平板+白字形），但字形集合是同一套。
- 动画开关只在本次会话生效，不写入 `SHELL.CFG`。

# 桌面终端与终端主题（v0.77）

## 颜色 token

纯终端（内核控制台、发行版 shell）与桌面终端（Rust 窗口）共用同一组颜色，唯一来源
`include/sutureos/term_theme.h`；Rust 侧的镜像常量在 `rust/suture-gui/src/apps.rs`
（`TM_COL_*`），改动必须两处同步。

| 用途 | 常量 | 值 | 出现在哪里 |
|---|---|---|---|
| 提示符 | `TERM_THEME_PROMPT` | `0x33FF66` 亮绿 | 控制台与桌面终端的 `name@host:cwd$` |
| 用户输入 | `TERM_THEME_INPUT` | `0xFFFFFF` 白 | 提示符之后键入的字符 |
| 命令输出 | `TERM_THEME_OUTPUT` | `0x5B8CFF` 蓝 | 回车后到命令结束的全部输出 |
| 报错 | `TERM_THEME_ERROR` | `0xFF4D4F` 红 | 分类器判为错误行、白名单拒绝行 |
| 系统信息 | `TERM_THEME_INFO` | `0x2DE2FF` 亮青 | banner、`help` 标题、登录门提示、终端欢迎行 |

颜色只作用于屏幕：`term_set_fg()` 把 flanterm 的 SGR `38;2;r;g;b` 直接写进 flanterm
句柄，**不经过 `console_putc()`**，所以串口日志和日志环仍是纯文本（`grep` 串口日志不会
碰到转义序列）。GUI 占用帧缓冲期间 `console_set_fg()` 只记住值不发送，
`console_screen_enable(1)` 回到终端时把记住的颜色补发。

## 提示符格式

`user@host:cwd$`，root 为 `#`：

| 场景 | 提示符 |
|---|---|
| ISO 安装镜像（免登录） | `user@suturekernel:~$ ` |
| 已安装系统，普通用户 | `fanqi@suturekernel:~$ ` |
| 已安装系统，root | `root@suturekernel:~# ` |
| 桌面终端（普通用户 / root） | `user@suture:~$ ` / `root@suture:~# ` |
| 独立内核核心（无发行版 shell） | `suturekernel# ` |
| 当前目录不在 home | `user@suturekernel:/mnt/fat$ ` |

唯一生成点是 `shell_format_prompt(out, cap, host)`；主机名由调用方给（控制台
`suturekernel`、桌面终端 `suture`），用户名与 `$`/`#` 来自 `login_session_user()` /
`login_session_uid()`，`cwd` 恰好等于该身份 home 时显示 `~`（子目录显示绝对路径，
不缩写 `~/x`）。`shell_set_cwd()` 每次改目录都刷新提示符；`shell_enter_home()` 在控制台
启动、登录门通过、`login_switch()` 成功后把 cwd 置到该身份的 home。

## 桌面终端窗口

| 项 | 值 |
|---|---|
| 窗口槽 | 6（`WINS` 7，最后一个） |
| 几何 | `x=232, y=132, w=560, h=400`（`win6()`），默认 `open=false` |
| 标题 / accent | 「终端」 / `ACC_TERM = 0x36d399`（青绿） |
| 图标字形 | `>_`（22 px 菜单与 14 px 标题栏同一函数 `draw_app_icon`） |
| 键盘归属 | `KEY_OWNERS` 第 5 项 → `KeySink::Term`（启动日志 `key owners=5 mask=124`） |
| 开始菜单 | 第 7 行「终端」（注册表 8 行：6 窗口 + 终端 + 退出到终端） |

窗口体：深色屏体 + 120 行 × 140 字节静态回滚（满则丢最旧）+ 底部块光标；提示符画亮绿、
键入画白，捕获到的输出按行用记录的颜色绘制（蓝/红/亮青）。欢迎两行
`SutureOS 桌面终端` 与 `输入 help 查看可用命令` 用亮青。窗口默认关闭，所以默认桌面
截图逐像素不变（外观基线不因它移动）。

## 输出分类规则

`shell_puts()` / `shell_printf()` 每调用一次算一条消息（实际是一行）：

1. 没有换行 → 交互提示或半行写，**保持调用者设置的颜色**（例如 `login_read_line`
   提示后接白色输入）；
2. 零失败摘要 → 蓝：含 ` 0 failed`、` 0 failure`、` 0 FAIL`、`fail=0`、`FAIL=0`；
3. `PASS` 且不含 `FAIL`/`fail` → 蓝；
4. 命中错误词表（`FAIL`/`fail`/`error`/`cannot`/`not found`/`denied`/`invalid`/
   `Usage:`/`timeout`/`unsupported`/`WARNING`/`no space` …）→ 红；
5. 其余 → 蓝。

命令自己 dump 用户数据时不参与分类：`cat` 只走 `shell_putc`，`hexdump` / `grep`
打印数据本体期间置 `g_shell_no_classify`。桌面终端拿到的是分类后的颜色（捕获钩子
`g_console_capture` 带 `fg` 参数），行颜色取该行首个非空白字符时的前景色。

## 桌面终端命令白名单

命令在 `gui_term_run()` 经 `suturekernel_exec_line()` 执行，执行上下文是 int 0x80
GUI 桥（关中断），因此只允许非阻塞、非交互、不切换桌面的命令：
`ls cd pwd cat write append hexdump wc head tail grep stat sync persist ps whoami id
users date uname free df mount umount cpus log mouseinfo echo version uptime freemem
fdpass shmtest unixtest sudotest`，以及内建 `help` / `clear`。白名单之外红字两条：
`term: '<cmd>' is not available in the desktop terminal` /
`term: use the system console for this command`。每次执行都在串口留
`[gui-term] exec <cmd> rc=N lines=M` 作为审计证据。
