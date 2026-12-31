//! Per-window application content for the Rust desktop shell (v0.58.0).
//!
//! The shell's four windows used to share one placeholder body ("SutureOS
//! 桌面外壳" + a card). This module gives each of them its own application
//! content, drawn with the existing software rasteriser:
//!
//! | accent   | window       | content                                           |
//! |----------|--------------|---------------------------------------------------|
//! | 0x4f8dff | 系统设置     | three rounded setting rows (label + value)        |
//! | 0x22c1a8 | 任务管理器   | static labels + two bars; live uptime / CPU %     |
//! | 0xf5a524 | 图片查看器   | checkerboard canvas + the real 48 px logo at 3x   |
//! | 0xe05a8a | 文本编辑器   | three numbered code lines + a caret block         |
//!
//! Two entry points, on purpose:
//!
//! * [`draw_body`] paints everything STATIC. The shell renders it once into the
//!   window layer cache (v0.51.0), so it must not read the clock: otherwise the
//!   cache would be invalidated every frame and dragging would stop being a
//!   pure blit.
//! * [`draw_live`] paints the values that change over time (the task manager's
//!   uptime and the CPU load derived from it). The shell calls it after the
//!   window compositing loop, exactly like the keyboard-focus line, so only a
//!   few glyphs are repainted per frame while the cached layer stays static.
//!
//! Cost discipline: the kernel is built with `-mno-sse`, so every f32 op goes
//! through `compiler_builtins` (soft float, ~20x slower than integer). All
//! geometry here is integer; the only per-pixel f32 that remains is inside the
//! pre-existing `Surface::round_rect` AA pass, and this module avoids it for
//! anything large (`round_row` below is an integer rounded rectangle built from
//! `rect_fill` runs plus a precomputed 8-row corner table). Only ASCII and the
//! GB2312 CJK glyph path (`Surface::text`) are used for glyphs, and nothing
//! allocates.

use crate::swrast::Surface;

/// Window accents: the shell gives every window a unique one (see `Win`).
pub const ACC_SETTINGS: u32 = 0x4f8dff;
pub const ACC_TASKMAN: u32 = 0x22c1a8;
pub const ACC_IMAGE: u32 = 0xf5a524;
pub const ACC_EDITOR: u32 = 0xe05a8a;
/// v0.60: dedicated Wayland client window (the compositor surface as a window of
/// its own instead of living inside the image viewer).
pub const ACC_WAYLAND: u32 = 0x7a5cff;
/// v0.77: desktop terminal (the 7th app, window slot 6).
pub const ACC_TERM: u32 = 0x36d399;
/// v0.77 terminal theme colours, mirrored from include/sutureos/term_theme.h:
/// prompt bright green, input white, output blue 0x5B8CFF, errors red, system
/// information / banner bright cyan.
pub const TM_COL_PROMPT: u32 = 0x33ff66;
pub const TM_COL_INPUT: u32 = 0xffffff;
pub const TM_COL_OUTPUT: u32 = 0x5b8cff;
pub const TM_COL_ERROR: u32 = 0xff4d4f;
pub const TM_COL_INFO: u32 = 0x2de2ff;

/// Window title strip height; mirrored from `shell.rs` (`TITLE_H`).
const TITLE_H: i32 = 30;
/// Body inner margin (matches the shell's chrome padding).
const PAD: i32 = 16;

const TEXT_HI: u32 = 0xecf2ff;
const TEXT_MID: u32 = 0xc2d4ec;
const TEXT_LOW: u32 = 0x93a7c1;

/* Live-value anchors, relative to the window origin. The static labels are
 * drawn by `draw_body`, the numbers by `draw_live`; sharing these constants is
 * what keeps the two halves aligned. */
const TM_UPTIME_Y: i32 = TITLE_H + 138;
const TM_UPTIME_X: i32 = 92;   /* after the 4 CJK glyphs of "运行时间" */
const TM_CPU_Y: i32 = TITLE_H + 164;
const TM_CPU_X: i32 = 46;      /* after the 3 ASCII glyphs of "CPU" */

/// Corner radius (in rows) of a setting row and its integer inset table:
/// `ROW_INSET[k]` is how many pixels the k-th row from the top/bottom edge is
/// inset, taken from `r - sqrt(r^2 - (r - k - 0.5)^2)` for r = 8 (computed
/// offline; this is the table that replaces the per-pixel sqrt).
const ROW_R: i32 = 8;
const ROW_INSET: [i32; 8] = [5, 3, 2, 1, 1, 0, 0, 0];

/* The real SutureOS logo bitmaps are generated into `kernel/gui/logo_assets.c`
 * by `scripts/mklogo_assets.py` (the 24/48/1536 PNG steps of `logo/`); the
 * shell already links them, so this is just another extern declaration of the
 * same C symbols. */
extern "C" {
    static g_logo48: [u32; 48 * 48];
    /* kernel/ipc/wl_server.c: last committed wl_surface + commit counter. */
    fn wl_server_latest_surface(w: *mut i32, h: *mut i32, stride: *mut i32,
                                px: *mut *const u8) -> i32;
    fn wl_server_commit_count() -> u32;
    /* kernel/vfs/vfs.c: whole-file read, heap buffer the caller frees. */
    fn vfs_read_file(path: *const u8, len: *mut usize) -> *mut u8;
    fn lemis_heap_free(p: *mut u8);
    /* v0.60 (task-5): every connection keeps its own last committed surface. */
    fn wl_server_surface_count() -> i32;
    fn wl_server_surface_at(idx: i32, w: *mut i32, h: *mut i32, stride: *mut i32,
                            scale: *mut i32, serial: *mut u32,
                            px: *mut *const u8) -> i32;
    fn console_printf(fmt: *const u8, ...) -> i32;
    /* kernel/security/login.c: who is logged in right now (never hard-coded). */
    fn login_current_user() -> *const u8;
    fn login_current_uid() -> u32;
    /* v0.77 desktop terminal backend: kernel/shell/guiterm.c in the kernel
     * runner, the int 0x80 GUI bridge (user/guishell/shim.c) when the shell
     * runs in ring 3. Same signatures in both. */
    fn gui_term_prompt(out: *mut u8, cap: i32) -> i32;
    fn gui_term_run(line: *const u8) -> i32;
    fn gui_term_out_count() -> i32;
    fn gui_term_out_get(idx: i32, out: *mut u8, cap: i32) -> u32;
}

/// v0.59.x: how many wl_surface commits the kernel server has seen. The shell
/// mixes this into the window layer key so opening the image viewer before a
/// client commits cannot leave a stale (logo) layer behind.
pub fn wl_epoch() -> i32 {
    unsafe { wl_server_commit_count() as i32 }
}

/// Paint the last committed Wayland surface into the image viewer body. Returns
/// false (caller falls back to the logo preview) when nothing was committed yet.
fn wayland_surface_body(s: &mut Surface<'_>, accent: u32, wx: i32, wy: i32,
                        w: i32, h: i32) -> bool {
    let mut sw: i32 = 0;
    let mut sh: i32 = 0;
    let mut stride: i32 = 0;
    let mut px: *const u8 = core::ptr::null();
    let rc = unsafe { wl_server_latest_surface(&mut sw, &mut sh, &mut stride, &mut px) };
    if rc != 1 || px.is_null() || sw <= 0 || sh <= 0 || stride < sw * 4 {
        return false;
    }
    let x0 = wx + PAD;
    let x1 = wx + w - PAD;
    let y0 = wy + TITLE_H + 8;
    if x1 - x0 < 40 || wy + h - y0 < 60 {
        return false;               /* tiny window: keep the logo preview */
    }
    /* caption + accent frame, same language as the logo preview */
    text(s, x0, y0, "Wayland surface (wl_shm)", TEXT_HI, 0xf0);
    let cy0 = y0 + 24;
    let cy1 = (wy + h - 24).max(cy0 + 8);
    s.rect_fill(x0 - 1, cy0 - 1, x1 + 1, cy0, accent, 0x70);
    s.rect_fill(x0 - 1, cy1, x1 + 1, cy1 + 1, accent, 0x70);
    s.rect_fill(x0 - 1, cy0, x0, cy1, accent, 0x70);
    s.rect_fill(x1, cy0, x1 + 1, cy1, accent, 0x70);
    /* 1:1 blit, clipped to the frame (the 360x240 window is a little shorter
     * than a 320x200 surface plus captions; the top-left region is what matters
     * and the clip is visible as the accent frame). */
    let cw = x1 - x0;
    let ch = cy1 - cy0;
    let mut logged = false;
    for dy in 0..sh {
        if dy >= ch {
            break;
        }
        let srow = unsafe { px.add((dy * stride) as usize) } as *const u32;
        for dx in 0..sw {
            if dx >= cw {
                break;
            }
            let c = unsafe { core::ptr::read_unaligned(srow.add(dx as usize)) } & 0x00ff_ffff;
            s.put((x0 + dx) as usize, (cy0 + dy) as usize, c);
        }
        logged = true;
    }
    if logged {
        unsafe {
            console_printf(b"[gui-shell] wl surface %dx%d slot 2\n\0".as_ptr(),
                           sw, sh);
        }
    }
    text(s, x0, cy1 + 6, "wl_shm ・ 320x200 ・ run wlclient", TEXT_LOW, 0xe4);
    true
}

/// v0.60: the compositor surface as a window of its own (accent `0x7a5cff`).
///
/// The image viewer still shows a committed surface (that is the v0.59
/// integration and its acceptance gate); this window is the *compositor view*:
///
/// * it never falls back to the logo - with no client it shows an explicit hint
///   card, so "no client has committed yet" stays visible instead of being
///   disguised as a picture;
/// * it reads the surface properties back from the server (`w / h / stride /
///   commits`) rather than hard-coding "320x200";
/// * the blit is integer nearest-neighbour with `scale` 2 whenever the window is
///   large enough. That is the observable half of `wl_surface.set_buffer_scale`
///   semantics: a buffer of `w x h` at scale 2 owns `2w x 2h` logical pixels, so
///   the compositor is the component that decides how big it lands on screen.
fn wayland_window_body(s: &mut Surface<'_>, accent: u32, wx: i32, wy: i32, w: i32, h: i32) {
    let x0 = wx + PAD;
    let x1 = wx + w - PAD;
    let y0 = wy + TITLE_H + 10;
    let mut sw: i32 = 0;
    let mut sh: i32 = 0;
    let mut stride: i32 = 0;
    let mut px: *const u8 = core::ptr::null();
    let rc = unsafe { wl_server_latest_surface(&mut sw, &mut sh, &mut stride, &mut px) };
    let commits = unsafe { wl_server_commit_count() };
    text(s, x0, y0, "Wayland 合成器", TEXT_HI, 0xf0);
    if rc != 1 || px.is_null() || sw <= 0 || sh <= 0 || stride < sw * 4 {
        /* no client yet: an explicit hint card (never the logo fallback) */
        let cy0 = y0 + 26;
        let cy1 = (wy + h - 20).max(cy0 + 8);
        round_row(s, x0, cy0, x1, cy1, 0xffffff, 0x14);
        text(s, x0 + 16, cy0 + 14, "暂无客户端提交 surface", TEXT_MID, 0xe8);
        if cy0 + 44 < cy1 {
            text(s, x0 + 16, cy0 + 44, "run wlclient ・ run wltwo", TEXT_LOW, 0xe0);
        }
        if cy0 + 68 < cy1 {
            text(s, x0 + 16, cy0 + 68, "wl_shm ・ XRGB8888", TEXT_LOW, 0xd8);
        }
        return;
    }
    /* integer scale: 2 when the surface fits, else 1 (nearest neighbour) */
    let avail_w = x1 - x0;
    let avail_h = wy + h - 26 - (y0 + 30);
    let scale = if sw * 2 <= avail_w && sh * 2 <= avail_h { 2 } else { 1 };
    let dw = sw * scale;
    let dh = sh * scale;
    let cx0 = x0;
    let cy0 = y0 + 30;
    if dw <= 0 || dh <= 0 || avail_h < 24 {
        return;
    }
    /* accent frame around the surface, same language as the image viewer */
    s.rect_fill(cx0 - 1, cy0 - 1, cx0 + dw + 1, cy0, accent, 0x80);
    s.rect_fill(cx0 - 1, cy0 + dh, cx0 + dw + 1, cy0 + dh + 1, accent, 0x80);
    s.rect_fill(cx0 - 1, cy0, cx0, cy0 + dh, accent, 0x80);
    s.rect_fill(cx0 + dw, cy0, cx0 + dw + 1, cy0 + dh, accent, 0x80);
    let mut rows = 0;
    for dy in 0..dh {
        let sy = dy / scale;
        if sy >= sh {
            break;
        }
        let srow = unsafe { px.add((sy * stride) as usize) } as *const u32;
        let yyy = cy0 + dy;
        if yyy >= wy + h {
            break;
        }
        for dx in 0..dw {
            if cx0 + dx >= x1 {
                break;
            }
            let sx = dx / scale;
            let c = unsafe { core::ptr::read_unaligned(srow.add(sx as usize)) } & 0x00ff_ffff;
            s.put((cx0 + dx) as usize, yyy as usize, c);
        }
        rows += 1;
    }
    if rows == 0 {
        return;
    }
    /* footer: properties read back from the server + how to drive it */
    let fy = cy0 + dh + 6;
    if fy + 18 > wy + h {
        return;
    }
    let mut b0 = [0u8; 12];
    let mut b1 = [0u8; 12];
    let mut b2 = [0u8; 12];
    let mut x = x0;
    let sw_s = u32_str(&mut b0, sw as u32);
    let sh_s = u32_str(&mut b1, sh as u32);
    x = text_at(s, x, fy, sw_s, TEXT_MID, 0xe2);
    x = text_at(s, x, fy, "x", TEXT_MID, 0xe2);
    x = text_at(s, x, fy, sh_s, TEXT_MID, 0xe2);
    x = text_at(s, x, fy, " ・ scale ", TEXT_LOW, 0xdc);
    let sc_s = u32_str(&mut b2, scale as u32);
    x = text_at(s, x, fy, sc_s, TEXT_LOW, 0xdc);
    x = text_at(s, x, fy, " ・ commit ", TEXT_LOW, 0xdc);
    let cm_s = u32_str(&mut b0, commits);
    text_at(s, x, fy, cm_s, TEXT_LOW, 0xdc);
    /* second footer line: every retained client surface (v0.60 multi-client).
     * The big blit above is the most recent commit; this line lists what the
     * server kept, so "two clients are connected" is visible in one window. */
    let fy2 = fy + 18;
    if fy2 + 16 <= wy + h {
        let mut b3 = [0u8; 12];
        let n = unsafe { wl_server_surface_count() };
        let mut x2 = x0;
        x2 = text_at(s, x2, fy2, "客户端 ", TEXT_LOW, 0xd8);
        let ns = u32_str(&mut b3, if n > 0 { n as u32 } else { 0 });
        x2 = text_at(s, x2, fy2, ns, TEXT_MID, 0xe0);
        for i in 0..n.min(3) {
            let mut iw: i32 = 0;
            let mut ih: i32 = 0;
            let mut istride: i32 = 0;
            let mut iscale: i32 = 1;
            let mut iserial: u32 = 0;
            let mut ipx: *const u8 = core::ptr::null();
            let ok = unsafe {
                wl_server_surface_at(i, &mut iw, &mut ih, &mut istride,
                                     &mut iscale, &mut iserial, &mut ipx)
            };
            if ok != 1 || iw <= 0 || ih <= 0 {
                continue;
            }
            x2 = text_at(s, x2, fy2, "  #", TEXT_LOW, 0xd0);
            let si = u32_str(&mut b3, i as u32);
            x2 = text_at(s, x2, fy2, si, TEXT_LOW, 0xd0);
            if x2 > x1 - 90 {
                break;
            }
            x2 = text_at(s, x2, fy2, " ", TEXT_LOW, 0xd0);
            let ws = u32_str(&mut b3, iw as u32);
            x2 = text_at(s, x2, fy2, ws, TEXT_LOW, 0xd0);
            x2 = text_at(s, x2, fy2, "x", TEXT_LOW, 0xd0);
            let hs = u32_str(&mut b3, ih as u32);
            x2 = text_at(s, x2, fy2, hs, TEXT_LOW, 0xd0);
            /* the scale is already on the first footer line; keeping this row
             * to "#i WxH" lets three clients fit inside the window */
        }
    }
}

// ---------------------------------------------------------------- editor buffer

/* v0.61: the editor window owns a REAL multi-line buffer instead of a baked-in
 * listing. The buffer lives here (window content belongs to this module); the
 * shell's key router calls `editor_key`/`editor_move`, and F5 asks for
 * `editor_snapshot()` which the shell writes to /mnt/fat/GUIEDIT.TXT through the
 * kernel VFS. Colours/geometry are unchanged integer drawing.
 *
 * v0.66: the buffer grew to 48x64 with a scrolling viewport (the window still
 * shows ~10 rows), undo/redo (four full snapshots) and a scrollbar. */

pub const ED_LINES: usize = 48;
pub const ED_COLS: usize = 64;
/// How many undo levels a full-buffer snapshot is worth (4 x 3 KiB in .bss).
const ED_UNDO_DEPTH: usize = 4;

static mut ED_BUF: [[u8; ED_COLS]; ED_LINES] = [[0u8; ED_COLS]; ED_LINES];
static mut ED_LEN: [usize; ED_LINES] = [0usize; ED_LINES];
static mut ED_ROWS: usize = 0;
static mut ED_LINE: usize = 0;
static mut ED_COL: usize = 0;
/// v0.66: first visible row of the scrolling viewport.
static mut ED_TOP: usize = 0;
/// Rows the window body managed to draw last frame (set by `editor_body`).
static mut ED_VIEW: usize = 10;
static mut ED_EPOCH: i32 = 0;
static mut ED_READY: bool = false;
/// Last mutation kind, for undo coalescing (0 none, 1 char, 2 delete, 3 enter).
static mut ED_LAST_KIND: u8 = 0;

/* v0.66: undo/redo. A snapshot is the whole buffer, the per-row lengths and the
 * caret; four of each fit comfortably in .bss (8 x 3 KiB). */
static mut ED_UNDO: [[u8; ED_LINES * ED_COLS]; ED_UNDO_DEPTH] =
    [[0u8; ED_LINES * ED_COLS]; ED_UNDO_DEPTH];
static mut ED_UNDO_LEN: [[u8; ED_LINES]; ED_UNDO_DEPTH] = [[0u8; ED_LINES]; ED_UNDO_DEPTH];
static mut ED_UNDO_META: [[u16; 3]; ED_UNDO_DEPTH] = [[0u16; 3]; ED_UNDO_DEPTH];
static mut ED_UNDO_N: usize = 0;
static mut ED_REDO: [[u8; ED_LINES * ED_COLS]; ED_UNDO_DEPTH] =
    [[0u8; ED_LINES * ED_COLS]; ED_UNDO_DEPTH];
static mut ED_REDO_LEN: [[u8; ED_LINES]; ED_UNDO_DEPTH] = [[0u8; ED_LINES]; ED_UNDO_DEPTH];
static mut ED_REDO_META: [[u16; 3]; ED_UNDO_DEPTH] = [[0u16; 3]; ED_UNDO_DEPTH];
static mut ED_REDO_N: usize = 0;

const ED_LOG_INIT: &[u8] = b"[gui-shell] editor init lines=48 cols=64\n\0";
const ED_LOG_SCROLL: &[u8] = b"[gui-shell] editor scroll %d\n\0";
const ED_LOG_UNDO: &[u8] = b"[gui-shell] editor undo %d\n\0";
const ED_LOG_UNDO_EMPTY: &[u8] = b"[gui-shell] editor undo empty\n\0";
const ED_LOG_REDO: &[u8] = b"[gui-shell] editor redo %d\n\0";
const ED_LOG_REDO_EMPTY: &[u8] = b"[gui-shell] editor redo empty\n\0";
const ED_LOG_CARET: &[u8] = b"[gui-shell] editor caret %d %d\n\0";

unsafe fn ed_seed(row: usize, text: &[u8]) {
    let n = text.len().min(ED_COLS);
    let mut k = 0;
    while k < n {
        ED_BUF[row][k] = text[k];
        k += 1;
    }
    ED_LEN[row] = n;
}

/// Copy the live buffer into one undo/redo slot.
unsafe fn ed_store(buf: *mut u8, lens: *mut u8, meta: *mut u16) {
    let mut r = 0usize;
    while r < ED_LINES {
        let mut k = 0usize;
        while k < ED_COLS {
            *buf.add(r * ED_COLS + k) = ED_BUF[r][k];
            k += 1;
        }
        *lens.add(r) = ED_LEN[r].min(ED_COLS) as u8;
        r += 1;
    }
    *meta.add(0) = ED_ROWS as u16;
    *meta.add(1) = ED_LINE as u16;
    *meta.add(2) = ED_COL as u16;
}

/// Load one undo/redo slot back into the live buffer.
unsafe fn ed_load(buf: *const u8, lens: *const u8, meta: *const u16) {
    let mut r = 0usize;
    while r < ED_LINES {
        let mut k = 0usize;
        while k < ED_COLS {
            ED_BUF[r][k] = *buf.add(r * ED_COLS + k);
            k += 1;
        }
        ED_LEN[r] = (*lens.add(r)) as usize;
        r += 1;
    }
    ED_ROWS = (*meta.add(0) as usize).min(ED_LINES);
    if ED_ROWS == 0 {
        ED_ROWS = 1;
    }
    ED_LINE = (*meta.add(1) as usize).min(ED_ROWS - 1);
    ED_COL = (*meta.add(2) as usize).min(ED_LEN[ED_LINE]);
    ED_TOP = 0;
    ed_ensure_visible();
}

unsafe fn ed_ensure_visible() {
    let view = if ED_VIEW == 0 { 1 } else { ED_VIEW };
    let before = ED_TOP;
    if ED_LINE < ED_TOP {
        ED_TOP = ED_LINE;
    }
    if ED_LINE >= ED_TOP + view {
        ED_TOP = ED_LINE + 1 - view;
    }
    let max_top = if ED_ROWS > view { ED_ROWS - view } else { 0 };
    if ED_TOP > max_top {
        ED_TOP = max_top;
    }
    if ED_TOP != before {
        /* v0.66: the viewport followed the caret (wheel/page moves log too) */
        console_printf(ED_LOG_SCROLL.as_ptr(), ED_TOP as i64);
    }
}

/// Snapshot the state before a mutation. Consecutive operations of the same kind
/// (a typing run, a backspace run) collapse into one undo step.
///
/// v0.67 BUGFIX: when the four slots were full the old code clamped the index to
/// `ED_UNDO_DEPTH` *after* writing, so the next mutation indexed `ED_UNDO[4]` on a
/// four-element array and panicked the Rust GUI. Fast batch delivery (11 Enters in
/// one frame) runs into it immediately; now the oldest step is shifted out first.
unsafe fn ed_maybe_snapshot(kind: u8) {
    if ED_LAST_KIND == kind {
        return;
    }
    ED_LAST_KIND = kind;
    if ED_UNDO_N >= ED_UNDO_DEPTH {
        /* drop the oldest snapshot: slot i+1 -> i, then keep one free slot */
        let mut i = 0usize;
        while i + 1 < ED_UNDO_DEPTH {
            let mut k = 0usize;
            while k < ED_LINES * ED_COLS {
                ED_UNDO[i][k] = ED_UNDO[i + 1][k];
                k += 1;
            }
            let mut r = 0usize;
            while r < ED_LINES {
                ED_UNDO_LEN[i][r] = ED_UNDO_LEN[i + 1][r];
                r += 1;
            }
            ED_UNDO_META[i] = ED_UNDO_META[i + 1];
            i += 1;
        }
        ED_UNDO_N = ED_UNDO_DEPTH - 1;
    }
    ed_store(ED_UNDO[ED_UNDO_N].as_mut_ptr(), ED_UNDO_LEN[ED_UNDO_N].as_mut_ptr(),
             ED_UNDO_META[ED_UNDO_N].as_mut_ptr());
    ED_UNDO_N += 1;
    ED_REDO_N = 0;                       /* a new edit invalidates the redo path */
}

/// Lazily seed the buffer with the listing v0.59 shipped, so the window looks the
/// same before the first keystroke (and every earlier pixel assertion still has
/// real text to find).
unsafe fn ed_init() {
    if ED_READY {
        return;
    }
    ED_READY = true;
    ED_ROWS = 4;
    ed_seed(0, b"fn main() {");
    ed_seed(1, b"    let mut n = 42;");
    ed_seed(2, b"    n += 1;");
    ed_seed(3, b"}");
    ED_LINE = 1;
    ED_COL = ED_LEN[1];
    ED_TOP = 0;
    ED_EPOCH = 1;
    console_printf(ED_LOG_INIT.as_ptr());
}

/// Monotonic counter the shell mixes into its damage decision (a keystroke has to
/// repaint the editor window even though no rect/geometry moved).
pub fn editor_epoch() -> i32 {
    unsafe { ED_EPOCH }
}

pub fn editor_caret() -> (i32, i32, i32) {
    unsafe {
        ed_init();
        (ED_LINE as i32, ED_COL as i32, ED_ROWS as i32)
    }
}

/// v0.66: rows currently visible in the window (the body reports it each frame).
pub fn editor_top() -> i32 {
    unsafe {
        ed_init();
        ED_TOP as i32
    }
}

/// v0.66: scroll the viewport without moving the caret (mouse wheel / PgUp-PgDn).
pub fn editor_scroll(delta: i32) {
    unsafe {
        ed_init();
        let view = if ED_VIEW == 0 { 1 } else { ED_VIEW };
        let max_top = if ED_ROWS > view { ED_ROWS - view } else { 0 };
        let mut t = ED_TOP as i32 + delta;
        if t < 0 {
            t = 0;
        }
        if t as usize > max_top {
            t = max_top as i32;
        }
        if t as usize != ED_TOP {
            ED_TOP = t as usize;
            ED_EPOCH = ED_EPOCH.wrapping_add(1);
            console_printf(ED_LOG_SCROLL.as_ptr(), ED_TOP as i64);
        }
    }
}

/// v0.66: restore the previous snapshot (the current state becomes the redo one).
pub fn editor_undo() {
    unsafe {
        ed_init();
        if ED_UNDO_N == 0 {
            console_printf(ED_LOG_UNDO_EMPTY.as_ptr());
            return;
        }
        if ED_REDO_N < ED_UNDO_DEPTH {
            ed_store(ED_REDO[ED_REDO_N].as_mut_ptr(), ED_REDO_LEN[ED_REDO_N].as_mut_ptr(),
                     ED_REDO_META[ED_REDO_N].as_mut_ptr());
            ED_REDO_N += 1;
        }
        ED_UNDO_N -= 1;
        ed_load(ED_UNDO[ED_UNDO_N].as_ptr(), ED_UNDO_LEN[ED_UNDO_N].as_ptr(),
                ED_UNDO_META[ED_UNDO_N].as_ptr());
        ED_LAST_KIND = 0;
        ED_EPOCH = ED_EPOCH.wrapping_add(1);
        console_printf(ED_LOG_UNDO.as_ptr(), ED_UNDO_N as i64);
    }
}

/// v0.66: replay the state that the last undo replaced.
pub fn editor_redo() {
    unsafe {
        ed_init();
        if ED_REDO_N == 0 {
            console_printf(ED_LOG_REDO_EMPTY.as_ptr());
            return;
        }
        if ED_UNDO_N < ED_UNDO_DEPTH {
            ed_store(ED_UNDO[ED_UNDO_N].as_mut_ptr(), ED_UNDO_LEN[ED_UNDO_N].as_mut_ptr(),
                     ED_UNDO_META[ED_UNDO_N].as_mut_ptr());
            ED_UNDO_N += 1;
        }
        ED_REDO_N -= 1;
        ed_load(ED_REDO[ED_REDO_N].as_ptr(), ED_REDO_LEN[ED_REDO_N].as_ptr(),
                ED_REDO_META[ED_REDO_N].as_ptr());
        ED_LAST_KIND = 0;
        ED_EPOCH = ED_EPOCH.wrapping_add(1);
        console_printf(ED_LOG_REDO.as_ptr(), ED_REDO_N as i64);
    }
}

unsafe fn ed_shift_right(row: usize, from: usize, n: usize) {
    let len = ED_LEN[row];
    if n == 0 || from > len || len == ED_COLS {
        return;                     /* from == len is a plain append at the end */
    }
    let n = n.min(ED_COLS - len);
    let mut k = len;
    while k > from {
        ED_BUF[row][k + n - 1] = ED_BUF[row][k - 1];
        k -= 1;
    }
    ED_LEN[row] = len + n;
}

unsafe fn ed_delete_at(row: usize, at: usize) {
    let len = ED_LEN[row];
    if at >= len {
        return;
    }
    let mut k = at;
    while k + 1 < len {
        ED_BUF[row][k] = ED_BUF[row][k + 1];
        k += 1;
    }
    ED_LEN[row] = len - 1;
    ED_BUF[row][len - 1] = 0;
}

/// One keystroke from the shell: printable ASCII, Backspace (0x08) or Enter.
pub fn editor_key(ch: u8) {
    unsafe {
        ed_init();
        if ch == 0x08 {
            if ED_COL > 0 || ED_LINE > 0 {
                ed_maybe_snapshot(2);
            }
            if ED_COL > 0 {
                ed_delete_at(ED_LINE, ED_COL - 1);
                ED_COL -= 1;
            } else if ED_LINE > 0 {
                /* join with the previous line (classic editor behaviour) */
                let prev = ED_LINE - 1;
                let plen = ED_LEN[prev];
                let cur = ED_LINE;
                let clen = ED_LEN[cur];
                let mut k = 0;
                while k < clen && plen + k < ED_COLS {
                    ED_BUF[prev][plen + k] = ED_BUF[cur][k];
                    k += 1;
                }
                ED_LEN[prev] = (plen + clen).min(ED_COLS);
                /* close the gap: shift the remaining rows up one */
                let mut r = cur;
                while r + 1 < ED_ROWS {
                    ED_LEN[r] = ED_LEN[r + 1];
                    ed_seed(r, core::slice::from_raw_parts(ED_BUF[r + 1].as_ptr(),
                                                           ED_LEN[r + 1]));
                    r += 1;
                }
                if ED_ROWS > 1 {
                    ED_ROWS -= 1;
                    ED_LEN[ED_ROWS] = 0;
                }
                ED_LINE = prev;
                ED_COL = plen;
            }
        } else if ch == 0x0a || ch == 0x0d {
            if ED_ROWS < ED_LINES {
                ed_maybe_snapshot(3);
                /* split: text right of the caret moves to the new row */
                let cur = ED_LINE;
                let len = ED_LEN[cur];
                let head = ED_COL.min(len);
                let tail = len - head;
                let mut r = ED_ROWS;
                while r > cur + 1 {
                    ED_LEN[r] = ED_LEN[r - 1];
                    ed_seed(r, core::slice::from_raw_parts(ED_BUF[r - 1].as_ptr(),
                                                           ED_LEN[r - 1]));
                    r -= 1;
                }
                ED_ROWS += 1;
                let mut k = 0;
                while k < tail && k < ED_COLS {
                    ED_BUF[cur + 1][k] = ED_BUF[cur][head + k];
                    k += 1;
                }
                ED_LEN[cur + 1] = tail.min(ED_COLS);
                ED_LEN[cur] = head;
                ED_LINE = cur + 1;
                ED_COL = 0;
            }
        } else if ch >= 0x20 && ch < 0x7f {
            if ED_LEN[ED_LINE] < ED_COLS {
                ed_maybe_snapshot(1);
                ed_shift_right(ED_LINE, ED_COL, 1);
                ED_BUF[ED_LINE][ED_COL] = ch;
                ED_COL += 1;
            }
        }
        ed_ensure_visible();
        ED_EPOCH = ED_EPOCH.wrapping_add(1);
    }
}

/// Caret movement: 1 left, 2 right, 3 up, 4 down, 5 home, 6 end, 7 page up,
/// 8 page down (v0.66: the viewport follows the caret).
pub fn editor_move(kind: i32) {
    unsafe {
        ed_init();
        let view = if ED_VIEW == 0 { 1 } else { ED_VIEW };
        match kind {
            1 => {
                if ED_COL > 0 {
                    ED_COL -= 1;
                } else if ED_LINE > 0 {
                    ED_LINE -= 1;
                    ED_COL = ED_LEN[ED_LINE];
                }
            }
            2 => {
                if ED_COL < ED_LEN[ED_LINE] {
                    ED_COL += 1;
                } else if ED_LINE + 1 < ED_ROWS {
                    ED_LINE += 1;
                    ED_COL = 0;
                }
            }
            3 => {
                if ED_LINE > 0 {
                    ED_LINE -= 1;
                    ED_COL = ED_COL.min(ED_LEN[ED_LINE]);
                }
            }
            4 => {
                if ED_LINE + 1 < ED_ROWS {
                    ED_LINE += 1;
                    ED_COL = ED_COL.min(ED_LEN[ED_LINE]);
                }
            }
            5 => ED_COL = 0,
            6 => ED_COL = ED_LEN[ED_LINE],
            7 => {
                /* page up: move the caret one window up (and clamp it) */
                if ED_LINE >= view {
                    ED_LINE -= view;
                } else {
                    ED_LINE = 0;
                }
                ED_COL = ED_COL.min(ED_LEN[ED_LINE]);
            }
            _ => {
                if ED_LINE + view < ED_ROWS {
                    ED_LINE += view;
                } else {
                    ED_LINE = ED_ROWS - 1;
                }
                ED_COL = ED_COL.min(ED_LEN[ED_LINE]);
            }
        }
        ED_LAST_KIND = 0;               /* the next character starts a new undo group */
        ed_ensure_visible();
        ED_EPOCH = ED_EPOCH.wrapping_add(1);
        console_printf(ED_LOG_CARET.as_ptr(), ED_LINE as i64, ED_COL as i64);
    }
}

/// Copy the buffer into `out` as lines joined by '\n' plus a trailing newline.
/// Returns the byte count (0 when `out` is too small - the caller reports that
/// honestly instead of saving a truncated file).
pub fn editor_snapshot(out: &mut [u8]) -> usize {
    unsafe {
        ed_init();
        let mut n = 0usize;
        for row in 0..ED_ROWS {
            for k in 0..ED_LEN[row] {
                if n + 1 >= out.len() {
                    return 0;
                }
                out[n] = ED_BUF[row][k];
                n += 1;
            }
            if n + 1 >= out.len() {
                return 0;
            }
            out[n] = b'\n';
            n += 1;
        }
        n
    }
}

// ---------------------------------------------------------------- helpers

/// Format a `u32` into a borrowed `&str` (no allocation, no libc).
fn u32_str<'a>(buf: &'a mut [u8; 12], v: u32) -> &'a str {
    let n = fmt_u32(buf, v);
    unsafe { core::str::from_utf8_unchecked(&buf[..n]) }
}

#[inline]
fn text(s: &mut Surface<'_>, x: i32, y: i32, t: &str, c: u32, a: u32) {
    s.text(x, y, t, c, a, 1);
}

/// Like [`text`], but returns the advance width so a row can be built left to
/// right from substrings without knowing glyph metrics up front.
fn text_at(s: &mut Surface<'_>, x: i32, y: i32, t: &str, c: u32, a: u32) -> i32 {
    s.text(x, y, t, c, a, 1)
}

/// Blend `c` towards white by `pct` percent (integer only).
pub fn lighten(c: u32, pct: u32) -> u32 {
    let mix = |sh: u32| -> u32 {
        let v = (c >> sh) & 0xff;
        (v + (0xff - v) * pct / 100) & 0xff
    };
    (mix(16) << 16) | (mix(8) << 8) | mix(0)
}

/// Advance width of a string in this renderer: ASCII cells are 10 px, CJK
/// (GB2312) cells are 18 px at scale 1 (mirrors `advance_ascii`/`advance_cjk`).
/// Used to right-align the values in the settings rows.
fn text_w(t: &str) -> i32 {
    let mut w = 0;
    for b in t.bytes() {
        /* a UTF-8 lead byte of a multi-byte sequence is >= 0x80 */
        w += if b < 0x80 { 10 } else if b & 0xC0 != 0x80 { 18 } else { 0 };
    }
    w
}

/// Integer rounded rectangle: one `rect_fill` for the middle band plus one
/// 1-px-high fill per corner row, inset by the precomputed circle table. The
/// result has hard 1-px steps instead of analytic AA, which is invisible at
/// this radius and costs no soft-float sqrt per pixel.
fn round_row(s: &mut Surface<'_>, x0: i32, y0: i32, x1: i32, y1: i32, c: u32, a: u32) {
    let h = y1 - y0;
    if h <= 2 * ROW_R || x1 - x0 <= 2 * ROW_R {
        s.rect_fill(x0, y0, x1, y1, c, a);
        return;
    }
    for k in 0..ROW_R {
        let ins = ROW_INSET[k as usize];
        s.rect_fill(x0 + ins, y0 + k, x1 - ins, y0 + k + 1, c, a);
        s.rect_fill(x0 + ins, y1 - 1 - k, x1 - ins, y1 - k, c, a);
    }
    s.rect_fill(x0, y0 + ROW_R, x1, y1 - ROW_R, c, a);
}

/// Decimal formatting into a caller-provided buffer (no allocation, no libc).
fn fmt_u32(buf: &mut [u8; 12], v0: u32) -> usize {
    let mut v = v0;
    let mut tmp = [0u8; 12];
    let mut n = 0usize;
    loop {
        tmp[n] = b'0' + (v % 10) as u8;
        v /= 10;
        n += 1;
        if v == 0 || n == tmp.len() {
            break;
        }
    }
    for i in 0..n {
        buf[i] = tmp[n - 1 - i];
    }
    n
}

// ---------------------------------------------------------------- static body

/// Paint the static body of the window identified by `accent`.
///
/// `(wx, wy, w, h)` is the window rectangle; the body area is inset by `PAD`
/// on the left/right and starts below the title strip, so a maximised window
/// (1024x730) lays out correctly instead of keeping a small fixed column.
pub fn draw_body(s: &mut Surface<'_>, accent: u32, wx: i32, wy: i32, w: i32, h: i32) {
    if w < 140 || h < 90 {
        return;                     /* too small to lay out: leave the body bare */
    }
    match accent {
        ACC_SETTINGS => settings_body(s, accent, wx, wy, w, h),
        ACC_TASKMAN => taskman_body(s, accent, wx, wy, w, h),
        ACC_IMAGE => image_body(s, accent, wx, wy, w, h),
        ACC_EDITOR => editor_body(s, accent, wx, wy, w, h),
        ACC_WAYLAND => wayland_window_body(s, accent, wx, wy, w, h),
        ACC_CALC => calc_body(s, accent, wx, wy, w, h),
        ACC_TERM => term_body(s, accent, wx, wy, w, h),
        _ => generic_body(s, accent, wx, wy, w, h),
    }
}

/* ---------------- v0.72: 系统设置 is a real preference app ------------------
 * Four tabs (账户 / 外观 / 系统 / 关于) with scrollable rows inside each one.
 * apps.rs only *draws* the page and answers "which tab / which row did the
 * pointer land on"; everything with a side effect (desktop style, wallpaper,
 * animations) belongs to the shell, which owns the compositor - so the shell
 * dispatches on (tab, row) and never has to know the layout.
 *
 * The layout constants are shared by the draw and the hit tests, which is what
 * keeps a click from landing on a row that was drawn somewhere else (the v0.71
 * split between settings_body and settings_row_at was exactly that bug). */
pub const SETTINGS_TABS: usize = 4;
pub const SETTINGS_TAB_NAMES: [&str; SETTINGS_TABS] = ["账户", "外观", "系统", "关于"];
const SETTINGS_TAB_Y: i32 = TITLE_H + 10;
const SETTINGS_TAB_H: i32 = 26;
const SETTINGS_TAB_GAP: i32 = 6;
const SETTINGS_ROW_TOP: i32 = TITLE_H + 50;
const SETTINGS_ROW_H: i32 = 40;
const SETTINGS_ROW_PITCH: i32 = 46;
const SETTINGS_FOOT: i32 = 26;          /* hint line at the bottom of the body */
const SETTINGS_MAX_ROWS: i32 = 5;

static mut SETTINGS_STYLE: u8 = 0;
static mut SETTINGS_TAB: i32 = 1;       /* 外观 - the tab people open this for */
static mut SETTINGS_WALL: u8 = 0;       /* 0 = built-in wallpaper, 1 = WALL.BMP */
static mut SETTINGS_ANIM: u8 = 1;
static mut SETTINGS_SCROLL: i32 = 0;
static mut SETTINGS_H: i32 = 300;       /* last drawn window height (scroll limit) */
static mut UPTIME_BUF: [u8; 16] = [0; 16];

pub fn settings_set_style(v: u8) { unsafe { SETTINGS_STYLE = v; } }
pub fn settings_set_wall(v: u8) { unsafe { SETTINGS_WALL = v; } }
pub fn settings_get_wall() -> u8 { unsafe { SETTINGS_WALL } }
pub fn settings_set_anim(v: u8) { unsafe { SETTINGS_ANIM = v; } }
pub fn settings_get_anim() -> u8 { unsafe { SETTINGS_ANIM } }
pub fn settings_tab() -> i32 { unsafe { SETTINGS_TAB } }

/// Switch page. Resets the scroll position, because a 5-row page and a 3-row
/// page do not share a scroll range.
pub fn settings_set_tab(v: i32) {
    unsafe {
        SETTINGS_TAB = v.clamp(0, SETTINGS_TABS as i32 - 1);
        SETTINGS_SCROLL = 0;
    }
}

fn settings_tab_w(w: i32) -> i32 {
    let n = SETTINGS_TABS as i32;
    ((w - 2 * PAD) - (n - 1) * SETTINGS_TAB_GAP) / n
}

fn settings_rows_visible(h: i32) -> i32 {
    let n = (h - SETTINGS_ROW_TOP - SETTINGS_FOOT) / SETTINGS_ROW_PITCH;
    n.clamp(1, SETTINGS_MAX_ROWS)
}

/// How many rows the page has. Kept next to the row table so the two agree.
pub fn settings_row_count(t: i32) -> i32 {
    match t {
        0 => 4,          /* 账户 */
        1 => 3,          /* 外观 */
        2 => 4,          /* 系统 */
        _ => 4,          /* 关于 */
    }
}

/// `p` -> &str, bounded, so a kernel string without a NUL cannot run away.
unsafe fn cstr<'a>(p: *const u8) -> &'a str {
    if p.is_null() {
        return "?";
    }
    let mut n = 0usize;
    while n < 32 && *p.add(n) != 0 {
        n += 1;
    }
    core::str::from_utf8(core::slice::from_raw_parts(p, n)).unwrap_or("?")
}

/// Live uptime as "N s" (the shell ticks at 100 Hz).
fn uptime_str() -> &'static str {
    let secs = (crate::shell_tick() / 100u64) as u32;
    let mut d = [0u8; 12];
    let n = fmt_u32(&mut d, secs);
    unsafe {
        let b = &mut *core::ptr::addr_of_mut!(UPTIME_BUF);
        let mut m = 0usize;
        let mut k = 0usize;
        while k < n {
            b[m] = d[k];
            m += 1;
            k += 1;
        }
        b[m] = b' ';
        m += 1;
        b[m] = b's';
        m += 1;
        core::str::from_utf8(core::slice::from_raw_parts(b.as_ptr(), m)).unwrap_or("?")
    }
}

/// The (label, value) pairs of one page. Values that depend on state pick one of
/// a few static strings, so the table never has to allocate.
fn settings_rows(t: i32) -> [(&'static str, &'static str); SETTINGS_MAX_ROWS as usize] {
    match t {
        0 => {
            let (user, kind) = unsafe {
                let u = cstr(login_current_user());
                if login_current_uid() == 0 { (u, "管理员 (root)") } else { (u, "普通用户") }
            };
            [("用户名", user),
             ("登录状态", "已登录"),
             ("账户类型", kind),
             ("切换账户", "命令行 login 切换"),
             ("", "")]
        }
        1 => {
            let style = match unsafe { SETTINGS_STYLE } {
                1 => "扁平 ・ Flat",
                2 => "高对比 ・ Contrast",
                _ => "玻璃 ・ Fluent",
            };
            let wall = if unsafe { SETTINGS_WALL } == 1 {
                "图片 WALL.BMP"
            } else {
                "内置渐变（默认）"
            };
            let anim = if unsafe { SETTINGS_ANIM } == 1 { "开启" } else { "关闭" };
            [("外观风格", style),
             ("背景壁纸", wall),
             ("动画效果", anim),
             ("", ""),
             ("", "")]
        }
2 => [("系统版本", "SutureOS 0.77.0-alpha"),
              ("桌面分辨率", "1024 x 768"),
              ("运行时间", uptime_str()),
              ("桌面应用", "6 个"),
              ("", "")],
        _ => [("系统名称", "SutureOS"),
              ("内核", "SutureKernel 0.77.0-alpha"),
              ("桌面外壳", "suture-gui"),
              ("许可证", "GPL-3.0"),
              ("", "")],
    }
}

/// Window-relative (x, y) -> tab index, or -1.
pub fn settings_tab_at(x: i32, y: i32, w: i32, _h: i32) -> i32 {
    if y < SETTINGS_TAB_Y || y >= SETTINGS_TAB_Y + SETTINGS_TAB_H {
        return -1;
    }
    let tw = settings_tab_w(w);
    let mut i = 0i32;
    while i < SETTINGS_TABS as i32 {
        let x0 = PAD + i * (tw + SETTINGS_TAB_GAP);
        if x >= x0 && x < x0 + tw {
            return i;
        }
        i += 1;
    }
    -1
}

/// Window-relative (x, y) -> absolute row index of the current page, or -1.
pub fn settings_row_at(x: i32, y: i32, w: i32, h: i32) -> i32 {
    if x < PAD || x >= w - PAD {
        return -1;
    }
    let vis = settings_rows_visible(h);
    let total = settings_row_count(unsafe { SETTINGS_TAB });
    let mut k = 0i32;
    while k < vis {
        let y0 = SETTINGS_ROW_TOP + k * SETTINGS_ROW_PITCH;
        if y >= y0 && y < y0 + SETTINGS_ROW_H {
            let r = unsafe { SETTINGS_SCROLL } + k;
            if r < total {
                return r;
            }
            return -1;
        }
        k += 1;
    }
    -1
}

/// Wheel over the settings window: scroll the current page by `n` rows.
pub fn settings_scroll_by(n: i32) -> bool {
    unsafe {
        let total = settings_row_count(SETTINGS_TAB);
        let vis = settings_rows_visible(SETTINGS_H);
        let max = (total - vis).max(0);
        if max == 0 {
            return false;
        }
        let before = SETTINGS_SCROLL;
        SETTINGS_SCROLL = (SETTINGS_SCROLL + n).clamp(0, max);
        SETTINGS_SCROLL != before
    }
}

/// Shared drawing of the page: a tab strip, the visible rows, a scrollbar when
/// the page is longer than the body, and the hint line at the bottom.
fn settings_body(s: &mut Surface<'_>, accent: u32, wx: i32, wy: i32, w: i32, h: i32) {
    unsafe { SETTINGS_H = h; }
    let x0 = wx + PAD;
    let x1 = wx + w - PAD;
    let tab = unsafe { SETTINGS_TAB };
    /* v0.72: the row tint follows the style - the glass body is a bright frosted
     * panel (a light tint would vanish into it) while the flat and high-contrast
     * bodies are dark (a dark tint would vanish there). */
    let glass = unsafe { SETTINGS_STYLE } == 0;
    let row_c = if glass { 0x0b1220u32 } else { 0xffffffu32 };
    let row_a = if glass { 0xe8u32 } else { 0x14u32 };
    /* ---- tab strip ---- */
    let tw = settings_tab_w(w);
    let mut i = 0i32;
    while i < SETTINGS_TABS as i32 {
        let tx = wx + PAD + i * (tw + SETTINGS_TAB_GAP);
        let ty = wy + SETTINGS_TAB_Y;
        let active = i == tab;
        round_row(s, tx, ty, tx + tw, ty + SETTINGS_TAB_H, row_c,
                  if active { 0xec } else { if glass { 0xb4 } else { row_a } });
        let label = SETTINGS_TAB_NAMES[i as usize];
        let lw = text_w(label);
        text(s, tx + (tw - lw) / 2, ty + 6, label,
             if active { TEXT_HI } else { TEXT_MID },
             if active { 0xff } else { 0xdc });
        if active {
            /* Fluent cue: the selected tab gets an accent underline */
            s.rect_fill(tx + 6, ty + SETTINGS_TAB_H - 3, tx + tw - 6,
                        ty + SETTINGS_TAB_H, accent, 0xff);
        }
        i += 1;
    }
    /* ---- rows ---- */
    let rows = settings_rows(tab);
    let total = settings_row_count(tab);
    let vis = settings_rows_visible(h);
    let scroll = unsafe { SETTINGS_SCROLL };
    let pill = lighten(accent, 10);
    let right = if total > vis { x1 - 10 } else { x1 };
    let mut k = 0i32;
    while k < vis {
        let r = scroll + k;
        if r >= total {
            break;
        }
        let (label, value) = rows[r as usize];
        let y = wy + SETTINGS_ROW_TOP + k * SETTINGS_ROW_PITCH;
        let y1 = y + SETTINGS_ROW_H;
        round_row(s, x0, y, right, y1, row_c, row_a);
        s.rect_fill(x0 + 12, y + 12, x0 + 16, y1 - 12, pill, 0xe8);
        text(s, x0 + 30, y + 12, label, TEXT_HI, 0xf2);
        let vx = (right - 14 - text_w(value)).max(x0 + 30 + text_w(label) + 12);
        text(s, vx, y + 12, value, TEXT_MID, 0xe2);
        k += 1;
    }
    /* ---- scrollbar (only when the page is longer than the body) ---- */
    if total > vis {
        let tx0 = x1 - 8;
        let tx1 = x1 - 4;
        let ty0 = wy + SETTINGS_ROW_TOP + 2;
        let ty1 = wy + SETTINGS_ROW_TOP + vis * SETTINGS_ROW_PITCH - 8;
        s.rect_fill(tx0, ty0, tx1, ty1, 0x000000, 0x38);
        let track = (ty1 - ty0).max(1);
        let thumb = (track * vis / total).max(16);
        let maxs = (total - vis).max(1);
        let ny = ty0 + (track - thumb) * scroll / maxs;
        s.rect_fill(tx0, ny, tx1, ny + thumb, 0xa9c4ff, 0x88);
    }
    /* ---- hint line: also where the shell paints the focus indicator ---- */
    let hint = "点击标签切换页面 ・ 点击行修改 ・ 滚轮滚动";
    text(s, x0 + 4, wy + h - 24, hint,
         if unsafe { SETTINGS_STYLE } == 0 { 0xdfe9f7 } else { TEXT_LOW }, 0xe8);
}


/* ---------------- v0.72: image wallpaper (设置 -> 外观 -> 背景壁纸) ----------
 * The user asked for the background to become a picture later, with a setting to
 * change it, and has not picked a default image yet - so the built-in gradient
 * stays the default and this path is only used when `/mnt/fat/WALL.BMP` exists.
 * Accepted subset: uncompressed BIFF BMP, 24 or 32 bpp, any size up to 4096 px
 * on a side; it is nearest-neighbour scaled to fill the desktop (no crop, no
 * letterbox, no float maths). Anything else is rejected instead of guessed. */
pub fn wall_image_load(dst: &mut [u32], w: i32, h: i32) -> bool {
    if w <= 0 || h <= 0 || dst.len() < (w * h) as usize {
        return false;
    }
    let mut len: usize = 0;
    let p = unsafe { vfs_read_file(b"/mnt/fat/WALL.BMP\0".as_ptr(), &mut len) };
    if p.is_null() {
        unsafe {
            console_printf(b"[gui-shell] wallpaper: WALL.BMP not found (built-in kept)\n\0"
                .as_ptr());
        }
        return false;
    }
    let ok = unsafe { wall_decode(p, len, dst, w, h) };
    unsafe { lemis_heap_free(p) };
    if !ok {
        unsafe {
            console_printf(b"[gui-shell] wallpaper: WALL.BMP rejected (need 24/32bpp uncompressed BIFF)\n\0"
                .as_ptr());
        }
        return false;
    }
    true
}

unsafe fn wall_decode(b: *const u8, len: usize, dst: &mut [u32], w: i32, h: i32) -> bool {
    if len < 54 {
        return false;
    }
    let buf = core::slice::from_raw_parts(b, len);
    let u32_at = |o: usize| -> u32 {
        (buf[o] as u32) | ((buf[o + 1] as u32) << 8)
            | ((buf[o + 2] as u32) << 16) | ((buf[o + 3] as u32) << 24)
    };
    let u16_at = |o: usize| -> u32 { (buf[o] as u32) | ((buf[o + 1] as u32) << 8) };
    if buf[0] != b'B' || buf[1] != b'M' {
        return false;
    }
    let off = u32_at(10) as usize;
    let hdr = u32_at(14) as usize;
    if hdr < 40 || off >= len {
        return false;
    }
    let iw = u32_at(18) as i32;
    let ih = u32_at(22) as i32;
    let bpp = u16_at(28) as i32;
    let comp = u32_at(30);
    if iw <= 0 || ih == 0 || comp != 0 || (bpp != 24 && bpp != 32) {
        return false;
    }
    if iw > 4096 || ih.abs() > 4096 {
        return false;
    }
    let top_down = ih < 0;
    let ih_abs = ih.abs();
    let stride = ((iw * bpp + 31) / 32) * 4;
    let need = off as u64 + (stride as u64) * (ih_abs as u64);
    if need > len as u64 {
        return false;
    }
    let bypp = (bpp / 8) as usize;
    let mut y = 0i32;
    while y < h {
        let sy = (y as i64 * ih_abs as i64 / h as i64) as i32;
        let row = if top_down { sy } else { ih_abs - 1 - sy };
        let base = off + row as usize * stride as usize;
        let mut x = 0i32;
        while x < w {
            let sx = (x as i64 * iw as i64 / w as i64) as i32;
            let o = base + sx as usize * bypp;
            if o + 2 < len {
                dst[(y * w + x) as usize] =
                    ((buf[o + 2] as u32) << 16) | ((buf[o + 1] as u32) << 8) | buf[o] as u32;
            }
            x += 1;
        }
        y += 1;
    }
    console_printf(b"[gui-shell] wallpaper: WALL.BMP %d x %d decoded (scaled to %d x %d)\n\0"
        .as_ptr(), iw as i64, ih_abs as i64, w as i64, h as i64);
    true
}

/// 任务管理器: static labels + two bars. The numbers are live (see
/// [`draw_live`]), which is why the labels stop before the value column.
fn taskman_body(s: &mut Surface<'_>, accent: u32, wx: i32, wy: i32, w: i32, _h: i32) {
    let x0 = wx + PAD;
    let x1 = wx + w - PAD;
    /* header */
    text(s, x0 + 4, wy + TITLE_H + 14, "进程与性能", TEXT_MID, 0xe0);
    let track_x0 = x0 + 56;
    let track_x1 = x1 - 8;
    let span = track_x1 - track_x0;
    /* bar 1: CPU */
    let mut by = wy + TITLE_H + 42;
    text(s, x0 + 4, by - 2, "CPU", TEXT_MID, 0xe8);
    s.rect_fill(track_x0, by, track_x1, by + 14, 0xffffff, 0x18);
    s.rect_fill(track_x0, by, track_x0 + span * 62 / 100, by + 14, accent, 0xd8);
    /* bar 2: memory */
    by += 30;
    text(s, x0 + 4, by - 2, "内存", TEXT_MID, 0xe8);
    s.rect_fill(track_x0, by, track_x1, by + 14, 0xffffff, 0x18);
    s.rect_fill(track_x0, by, track_x0 + span * 47 / 100, by + 14,
                lighten(accent, 40), 0xd8);
    /* separator below the bars */
    by += 34;
    s.rect_fill(x0, by, x1, by + 1, 0xffffff, 0x22);
    /* static labels for the two live values (draw_live writes the numbers) */
    text(s, x0 + 4, wy + TM_UPTIME_Y, "运行时间", TEXT_LOW, 0xe4);
    text(s, x0 + 4, wy + TM_CPU_Y, "CPU", TEXT_LOW, 0xe4);
}

/// 图片查看器: a dark checkerboard "transparent" canvas with the real 48 px
/// logo nearest-neighbour scaled 3x (144x144) centred on it, a file-name
/// caption above and the "48x48 · 3x" footer below.
/* ------------------------------------------------------------- image files
 * v0.62: the viewer shows real files from the FAT32 volume, and it can show two
 * formats: BMP (24/32bpp BIFF) and QOI ("Quite OK Image"). Left/Right in the
 * window switch between the supported files, so the acceptance can prove both
 * decoders on the same window.
 *
 * Everything is static (the crate has no allocator): one 256x256 pixel buffer is
 * plenty for the fixtures and for the small bitmaps such a volume carries. */
const IMG_MAX_W: usize = 256;
const IMG_MAX_H: usize = 256;
static mut IMG_PX: [u32; IMG_MAX_W * IMG_MAX_H] = [0; IMG_MAX_W * IMG_MAX_H];
static mut IMG_W: i32 = 0;
static mut IMG_H: i32 = 0;
static mut IMG_IDX: usize = usize::MAX;         /* usize::MAX = nothing loaded */
static mut IMG_NAME: [u8; 16] = [0; 16];
static mut IMG_NAME_LEN: usize = 0;

const IMG_COUNT: usize = 2;
const IMG_PATHS: [&[u8]; IMG_COUNT] = [b"/mnt/fat/IMG.BMP\0", b"/mnt/fat/IMG.QOI\0"];
const IMG_NAMES: [&str; IMG_COUNT] = ["IMG.BMP", "IMG.QOI"];
/* NUL-terminated copies for console_printf("%s"): a `&str` has no terminator
 * and the kernel would print whatever follows it in memory. */
const IMG_NAMES_C: [&[u8]; IMG_COUNT] = [b"IMG.BMP\0", b"IMG.QOI\0"];

#[inline]
fn rd_u16(b: &[u8], o: usize) -> u32 {
    (b[o] as u32) | ((b[o + 1] as u32) << 8)
}

#[inline]
fn rd_u32(b: &[u8], o: usize) -> u32 {
    (b[o] as u32)
        | ((b[o + 1] as u32) << 8)
        | ((b[o + 2] as u32) << 16)
        | ((b[o + 3] as u32) << 24)
}

#[inline]
fn rd_be32(b: &[u8], o: usize) -> u32 {
    ((b[o] as u32) << 24)
        | ((b[o + 1] as u32) << 16)
        | ((b[o + 2] as u32) << 8)
        | (b[o + 3] as u32)
}

#[inline]
fn pack_rgb(r: u8, g: u8, b: u8) -> u32 {
    ((r as u32) << 16) | ((g as u32) << 8) | (b as u32)
}

/// Decode a BMP into IMG_PX. Only uncompressed 24/32bpp BIFF: that is what the
/// volume carries and what a 32bpp framebuffer can blit without conversion.
unsafe fn bmp_decode(b: &[u8]) -> bool {
    if b.len() < 54 || b[0] != b'B' || b[1] != b'M' {
        return false;
    }
    let data_off = rd_u32(b, 10) as usize;
    let w = rd_u32(b, 18) as i32;
    let h_signed = rd_u32(b, 22) as i32;
    let bpp = rd_u16(b, 28) as i32;
    if rd_u32(b, 30) != 0 || w <= 0 || h_signed == 0 {
        return false;
    }
    let h = if h_signed < 0 { -h_signed } else { h_signed };
    let bytes_pp = bpp as usize / 8;
    if (bpp != 24 && bpp != 32)
        || w as usize > IMG_MAX_W
        || h as usize > IMG_MAX_H
    {
        return false;
    }
    let stride = (w as usize * bytes_pp + 3) & !3usize;
    if data_off + stride * h as usize > b.len() {
        return false;
    }
    let bottom_up = h_signed > 0;
    let dst = &mut *core::ptr::addr_of_mut!(IMG_PX);
    let mut row = 0usize;
    while row < h as usize {
        let src_row = if bottom_up { h as usize - 1 - row } else { row };
        let base = data_off + src_row * stride;
        let mut x = 0usize;
        while x < w as usize {
            let o = base + x * bytes_pp;
            dst[row * IMG_MAX_W + x] = pack_rgb(b[o + 2], b[o + 1], b[o]);
            x += 1;
        }
        row += 1;
    }
    IMG_W = w;
    IMG_H = h;
    true
}

/// Decode a QOI file into IMG_PX (the full opcode set, RGB/RGBA, 3 or 4 channels).
unsafe fn qoi_decode(b: &[u8]) -> bool {
    if b.len() < 22 || &b[0..4] != b"qoif" {
        return false;
    }
    let w = rd_be32(b, 4) as i32;
    let h = rd_be32(b, 8) as i32;
    let channels = b[12];
    if (channels != 3 && channels != 4) || w <= 0 || h <= 0 {
        return false;
    }
    if w as usize > IMG_MAX_W || h as usize > IMG_MAX_H {
        return false;
    }
    let wu = w as usize;
    let total = wu * h as usize;
    let dst = &mut *core::ptr::addr_of_mut!(IMG_PX);
    let mut index = [[0u8, 0u8, 0u8, 255u8]; 64];
    let mut px = [0u8, 0u8, 0u8, 255u8];
    let mut p = 14usize;
    let mut i = 0usize;
    while i < total {
        if p >= b.len() {
            return false;
        }
        let b1 = b[p];
        p += 1;
        let mut run = 1usize;
        if b1 == 0xfe {
            if p + 3 > b.len() {
                return false;
            }
            px[0] = b[p];
            px[1] = b[p + 1];
            px[2] = b[p + 2];
            p += 3;
        } else if b1 == 0xff {
            if p + 4 > b.len() {
                return false;
            }
            px[0] = b[p];
            px[1] = b[p + 1];
            px[2] = b[p + 2];
            px[3] = b[p + 3];
            p += 4;
        } else {
            match b1 >> 6 {
                0 => {
                    px = index[(b1 & 0x3f) as usize];
                }
                1 => {
                    let d = b1 & 0x3f;
                    px[0] = px[0].wrapping_add(((d >> 4) & 3).wrapping_sub(2));
                    px[1] = px[1].wrapping_add(((d >> 2) & 3).wrapping_sub(2));
                    px[2] = px[2].wrapping_add((d & 3).wrapping_sub(2));
                }
                2 => {
                    if p >= b.len() {
                        return false;
                    }
                    let b2 = b[p];
                    p += 1;
                    let dg = (b1 & 0x3f).wrapping_sub(32);
                    let dr = ((b2 >> 4) & 0x0f).wrapping_sub(8);
                    let db = (b2 & 0x0f).wrapping_sub(8);
                    px[0] = px[0].wrapping_add(dg).wrapping_add(dr);
                    px[1] = px[1].wrapping_add(dg);
                    px[2] = px[2].wrapping_add(dg).wrapping_add(db);
                }
                _ => {
                    run = (b1 & 0x3f) as usize + 1;
                }
            }
            let hi = ((px[0] as usize) * 3
                + (px[1] as usize) * 5
                + (px[2] as usize) * 7
                + (px[3] as usize) * 11)
                % 64;
            index[hi] = px;
        }
        let mut k = 0usize;
        while k < run && i < total {
            dst[(i / wu) * IMG_MAX_W + (i % wu)] = pack_rgb(px[0], px[1], px[2]);
            i += 1;
            k += 1;
        }
    }
    IMG_W = w;
    IMG_H = h;
    true
}

/// Load one supported file by index. On success the caption name is recorded, so
/// the window can never claim a file it did not decode.
unsafe fn img_load_idx(idx: usize) -> bool {
    let mut len: usize = 0;
    let p = vfs_read_file(IMG_PATHS[idx].as_ptr(), &mut len);
    if p.is_null() {
        console_printf(b"[gui-shell] image: %s not found\n\0".as_ptr(),
                       IMG_NAMES_C[idx].as_ptr());
        return false;
    }
    let ok = {
        let b = core::slice::from_raw_parts(p, len);
        let decoded = if idx == 0 { bmp_decode(b) } else { qoi_decode(b) };
        if decoded {
            console_printf(
                b"[gui-shell] image: loaded %s %dx%d (%d bytes)\n\0".as_ptr(),
                IMG_NAMES_C[idx].as_ptr(), IMG_W, IMG_H, len as i32);
        }
        decoded
    };
    lemis_heap_free(p);
    if ok {
        IMG_IDX = idx;
        let name = IMG_NAMES[idx].as_bytes();
        let mut k = 0usize;
        while k < name.len() && k < 15 {
            IMG_NAME[k] = name[k];
            k += 1;
        }
        IMG_NAME_LEN = k;
    }
    ok
}

/// Switch to the next (dir > 0) or previous (dir < 0) supported file. Returns true
/// when a different file was decoded - the shell then invalidates the window layer.
pub fn image_shift(dir: i32) -> bool {
    unsafe {
        let start = if IMG_IDX == usize::MAX { 0 } else { IMG_IDX };
        let mut step = 1usize;
        while step <= IMG_COUNT {
            let idx = if dir >= 0 {
                (start + step) % IMG_COUNT
            } else {
                (start + IMG_COUNT - step) % IMG_COUNT
            };
            if idx != IMG_IDX && img_load_idx(idx) {
                return true;
            }
            step += 1;
        }
        false
    }
}

/// True when the window is currently showing a decoded file.
pub fn image_ready() -> bool {
    unsafe { IMG_IDX != usize::MAX }
}

fn img_name() -> &'static str {
    unsafe { core::str::from_utf8_unchecked(&IMG_NAME[..IMG_NAME_LEN]) }
}

fn image_body(s: &mut Surface<'_>, accent: u32, wx: i32, wy: i32, w: i32, h: i32) {
    /* a committed Wayland surface wins over any file preview - that is the
     * compositor integration (ring-3 client's shm buffer shown in a window). */
    if wayland_surface_body(s, accent, wx, wy, w, h) {
        return;
    }
    unsafe {
        if IMG_IDX == usize::MAX {
            /* first paint: load the first supported file once */
            let _ = img_load_idx(0) || img_load_idx(1);
        }
    }
    let x0 = wx + PAD;
    let x1 = wx + w - PAD;
    let have_img = image_ready();
    if have_img {
        let (iw, ih) = unsafe { (IMG_W, IMG_H) };
        let name = img_name();
        text(s, x0, wy + TITLE_H + 8, name, TEXT_MID, 0xf0);
        let cy0 = wy + TITLE_H + 30;
        let avail_w = x1 - x0;
        let avail_h = (wy + h - 26) - cy0;
        if avail_w < 8 || avail_h < 8 {
            return;
        }
        let mut scale = (avail_w / iw).min(avail_h / ih);
        if scale < 1 {
            scale = 1;
        }
        let dw = iw * scale;
        let dh = ih * scale;
        let ox = x0 + (avail_w - dw) / 2;
        let oy = cy0 + (avail_h - dh) / 2;
        /* matte behind the picture so a small image does not float on glass */
        s.rect_fill(x0, cy0, x1, cy0 + avail_h, 0x2a3038, 0xff);
        s.rect_fill(ox - 1, oy - 1, ox + dw + 1, oy, accent, 0x80);
        s.rect_fill(ox - 1, oy + dh, ox + dw + 1, oy + dh + 1, accent, 0x80);
        s.rect_fill(ox - 1, oy, ox, oy + dh, accent, 0x80);
        s.rect_fill(ox + dw, oy, ox + dw + 1, oy + dh, accent, 0x80);
        let px = unsafe { &*core::ptr::addr_of!(IMG_PX) };
        let mut dy = 0i32;
        while dy < dh {
            let sy = (dy / scale) as usize;
            let mut dx = 0i32;
            while dx < dw {
                let sx = (dx / scale) as usize;
                let c = px[sy * IMG_MAX_W + sx];
                s.put((ox + dx) as usize, (oy + dy) as usize, c);
                dx += 1;
            }
            dy += 1;
        }
        /* caption: real name, decoded size, zoom factor, and the hint for browsing */
        let cy_cap = cy0 + avail_h + 6;
        let alpha = 0xe4u32;
        let mut b1 = [0u8; 12];
        let mut b2 = [0u8; 12];
        let mut b3 = [0u8; 12];
        let s_w = u32_str(&mut b1, iw as u32);
        let s_h = u32_str(&mut b2, ih as u32);
        let s_sc = u32_str(&mut b3, scale as u32);
        let mut cx = text_at(s, x0, cy_cap, name, TEXT_LOW, alpha);
        cx = text_at(s, cx, cy_cap, "  \u{00b7}  ", TEXT_LOW, alpha);
        cx = text_at(s, cx, cy_cap, s_w, TEXT_LOW, alpha);
        cx = text_at(s, cx, cy_cap, "x", TEXT_LOW, alpha);
        cx = text_at(s, cx, cy_cap, s_h, TEXT_LOW, alpha);
        cx = text_at(s, cx, cy_cap, "  \u{00b7}  scale ", TEXT_LOW, alpha);
        cx = text_at(s, cx, cy_cap, s_sc, TEXT_LOW, alpha);
        let _ = text_at(s, cx, cy_cap, "  \u{00b7}  \u{2190}\u{2192}", TEXT_LOW, 0x88);
        let _ = w;
        return;
    }
    text(s, x0, wy + TITLE_H + 8, "SutureOS_logo_1536.png", TEXT_MID, 0xf0);
    let cy0 = wy + TITLE_H + 30;
    let logo = 144;
    let cy1 = cy0 + logo;
    if cy1 + 22 > wy + h {
        return;                     /* small window: no room for the canvas */
    }
    /* 1 px accent frame around the canvas */
    s.rect_fill(x0 - 1, cy0 - 1, x1 + 1, cy0, accent, 0x70);
    s.rect_fill(x0 - 1, cy1, x1 + 1, cy1 + 1, accent, 0x70);
    s.rect_fill(x0 - 1, cy0, x0, cy1, accent, 0x70);
    s.rect_fill(x1, cy0, x1 + 1, cy1, accent, 0x70);
    let cw = x1 - x0;
    let cells = cw / 8;
    for row in 0..(logo / 8) {
        for col in 0..cells {
            let c = if ((row + col) & 1) == 0 { 0x4a525c } else { 0x5a636e };
            let cx0 = x0 + col * 8;
            let cyy = cy0 + row * 8;
            s.rect_fill(cx0, cyy, cx0 + 8, cyy + 8, c, 0xff);
        }
    }
    let lx = x0 + (cw - logo) / 2;
    for dy in 0..logo {
        let sy = (dy / 3) as usize;
        for dx in 0..logo {
            let sx = (dx / 3) as usize;
            let src = unsafe { g_logo48[sy * 48 + sx] } & 0x00ff_ffff;
            let r = (src >> 16) & 0xff;
            let g = (src >> 8) & 0xff;
            let b = src & 0xff;
            if r >= 244 && g >= 244 && b >= 244 {
                continue;
            }
            s.put((lx + dx) as usize, (cy0 + dy) as usize, src);
        }
    }
    text(s, x0, cy1 + 6, "no IMG.BMP / IMG.QOI on the volume", TEXT_LOW, 0xe4);
}

/// 文本编辑器: , a current-line highlight and a caret
/// block, plus a status bar.
/// 计算器（v0.63）：整数四则运算 + 键盘输入 + 4x4 键盘布局。
/// 计算器（v0.64）：定点小数 + 百分比 + 内存键 + 鼠标可点。
///
/// ## 数值模型
/// 内部一律 `i64`，单位 1/10000（1.5 == 15000，0.75 == 7500）。加减是整数加减；
/// 乘除把 `i128` 当中间值再折回 10000，最后 clamp 到 `i64`，**不 panic**。
/// 显示最多 4 位小数、去尾随 0、整数不带小数点。
/// 逐像素绘制路径里没有任何 f32：内核以 -mno-sse 编译，一次软浮点调用是几十 µs。
pub const ACC_CALC: u32 = 0xff6a4d;

/// 数值单位：1/10000。
const CAL_SCALE: i64 = 10_000;
/// 小数位上限（键入与显示共用）。
const CAL_DEC: i32 = 4;
/// 键入长度上限（含 '.' 与 '-'）；`MR`/百分比写回的规范化文本可以更长。
const CAL_MAXLEN: usize = 12;
const CAL_ROWS: i32 = 7;
const CAL_COLS: i32 = 5;
/// v0.65: parenthesis nesting limit (each level keeps one accumulator + operator).
const CAL_DEPTH: usize = 8;
/// Display columns the strip can show at 2x (10 px per ASCII glyph, 288 px wide).
const CAL_DISPLAY_COLS: usize = 13;
/// 计算器窗口的标准尺寸（与 shell.rs 的 `win5` 一致）：键槽中心与布局上报按它算。
const CAL_WIN_W: i32 = 320;
const CAL_WIN_H: i32 = 360;
/// 显示条高度，以及显示条与键盘板的间距。
const CAL_DISP_H: i32 = 44;
const CAL_GAP: i32 = 10;

/// 键盘板，行优先：`slot = row * CAL_COLS + col`。
///
/// | MC | MR | M+ | M- | C   |
/// | 7  | 8  | 9  | /  | DEL |
/// | 4  | 5  | 6  | *  | ±   |
/// | 1  | 2  | 3  | -  | %   |
/// | 0  | .  | =  | +  | 00  |
/// | CE | AC | √  | x2 | 1/x |
const CAL_KEYS: [[&str; 5]; 7] = [
    ["MC", "MR", "M+", "M-", "C"],
    ["7", "8", "9", "/", "DEL"],
    ["4", "5", "6", "*", "±"],
    ["1", "2", "3", "-", "%"],
    ["0", ".", "=", "+", "00"],
    ["CE", "AC", "√", "x2", "1/x"],
    /* v0.65: parentheses. The three trailing cells are intentionally empty (the
     * body skips empty labels), which keeps the 5-column layout intact. */
    ["(", ")", "", "", ""],
];

/* state: accumulator, pending operator, the operand being typed, error flag */
static mut CAL_ACC: i64 = 0;
static mut CAL_OP: u8 = 0;             /* 0, b'+', b'-', b'*', b'/' */
static mut CAL_EDIT: [u8; 24] = [b'0'; 24];
static mut CAL_EDIT_LEN: u32 = 0;      /* 0 = nothing typed since the operator */
static mut CAL_ERR: bool = false;
static mut CAL_MEM: i64 = 0;
static mut CAL_MEM_HAS: bool = false;
/* v0.65: parentheses (one saved accumulator + operator per level) */
static mut CAL_ACC_STK: [i64; CAL_DEPTH] = [0; CAL_DEPTH];
static mut CAL_OP_STK: [u8; CAL_DEPTH] = [0; CAL_DEPTH];
static mut CAL_DEPTH_USED: usize = 0;
/* v0.65: repeat-equals state (last settled operator and its right operand) */
static mut CAL_LAST_OP: u8 = 0;
static mut CAL_LAST_RHS: i64 = 0;
static mut CAL_LAYOUT_LOGGED: bool = false;
static mut CAL_TXT: [u8; 24] = [b'0'; 24];
static mut CAL_TXT_LEN: usize = 1;

/* Serial-log format strings. The kernel's `%d` reads an int64_t (lib/kprintf.c),
 * so every numeric argument is passed as i64 and a negative number is logged as
 * an explicit '-' sign plus its magnitude. */
const CAL_LOG_VALUE_P: &[u8] = b"[gui-shell] calc value %d\n\0";
const CAL_LOG_VALUE_N: &[u8] = b"[gui-shell] calc value -%d\n\0";
const CAL_LOG_MEM_RECALL_P: &[u8] = b"[gui-shell] calc mem recall %d\n\0";
const CAL_LOG_MEM_RECALL_N: &[u8] = b"[gui-shell] calc mem recall -%d\n\0";
const CAL_LOG_MEM_PLUS_P: &[u8] = b"[gui-shell] calc mem plus %d\n\0";
const CAL_LOG_MEM_PLUS_N: &[u8] = b"[gui-shell] calc mem plus -%d\n\0";
const CAL_LOG_MEM_MINUS_P: &[u8] = b"[gui-shell] calc mem minus %d\n\0";
const CAL_LOG_MEM_MINUS_N: &[u8] = b"[gui-shell] calc mem minus -%d\n\0";
const CAL_LOG_CLEAR: &[u8] = b"[gui-shell] calc clear\n\0";
const CAL_LOG_MEM_CLEAR: &[u8] = b"[gui-shell] calc mem clear\n\0";
const CAL_LOG_DIV0: &[u8] = b"[gui-shell] calc error (division by zero)\n\0";
const CAL_LOG_TAP: &[u8] = b"[gui-shell] calc tap %d\n\0";
const CAL_LOG_LAYOUT: &[u8] = b"[gui-shell] calc layout rows=%d cols=%d slots=%d grid=%d,%d cell=%d,%d\n\0";
const CAL_LOG_PAREN: &[u8] = b"[gui-shell] calc paren %d\n\0";
const CAL_LOG_REPEAT: &[u8] = b"[gui-shell] calc repeat %d\n\0";
/* v0.65: the exact text painted on the strip after a settle - lets the gate
 * prove digit grouping ("1,000,000") without OCR'ing the framebuffer. */
const CAL_LOG_SHOW: &[u8] = b"[gui-shell] calc show %s\n\0";

/// Format a scaled value with up to 4 decimals, trailing zeros stripped and no
/// decimal point on integers. Returns the byte length.
fn cal_fmt(out: &mut [u8; 24], v: i64) -> usize {
    let neg = v < 0;
    let mag: u128 = if neg { (v as i128).unsigned_abs() } else { v as u128 };
    let ip = mag / CAL_SCALE as u128;
    let frac = (mag % CAL_SCALE as u128) as u32;
    let mut tmp = [0u8; 24];
    let mut n = 24usize;
    let mut q = ip;
    if q == 0 {
        n -= 1;
        tmp[n] = b'0';
    }
    while q > 0 {
        n -= 1;
        tmp[n] = b'0' + (q % 10) as u8;
        q /= 10;
    }
    let mut k = 0usize;
    if neg {
        out[k] = b'-';
        k += 1;
    }
    while n < 24 && k < 23 {
        out[k] = tmp[n];
        k += 1;
        n += 1;
    }
    let mut fd = [0u8; 4];
    fd[0] = b'0' + ((frac / 1000) % 10) as u8;
    fd[1] = b'0' + ((frac / 100) % 10) as u8;
    fd[2] = b'0' + ((frac / 10) % 10) as u8;
    fd[3] = b'0' + (frac % 10) as u8;
    let mut fl = 4usize;
    while fl > 0 && fd[fl - 1] == b'0' {
        fl -= 1;
    }
    if fl > 0 && k < 23 {
        out[k] = b'.';
        k += 1;
        let mut j = 0usize;
        while j < fl && k < 24 {
            out[k] = fd[j];
            k += 1;
            j += 1;
        }
    }
    k
}

/// Saturating i128 -> i64 (every arithmetic path funnels through this).
fn cal_clamp(v: i128) -> i64 {
    if v > i64::MAX as i128 {
        i64::MAX
    } else if v < i64::MIN as i128 {
        i64::MIN
    } else {
        v as i64
    }
}

/// Parse an entry like `-12.5` / `0.` / `7` into 1/10000 units.
fn cal_parse(bytes: &[u8]) -> i64 {
    let mut neg = false;
    let mut i = 0usize;
    if i < bytes.len() && bytes[i] == b'-' {
        neg = true;
        i += 1;
    }
    let mut ip: i128 = 0;
    let mut frac: i128 = 0;
    let mut fd: i128 = CAL_SCALE as i128;
    let mut after = false;
    while i < bytes.len() {
        let c = bytes[i];
        if c == b'.' {
            after = true;
        } else if c.is_ascii_digit() {
            let d = (c - b'0') as i128;
            if after {
                fd /= 10;
                frac += d * fd;
            } else {
                ip = ip * 10 + d;
                if ip > (i64::MAX as i128) / CAL_SCALE as i128 {
                    ip = (i64::MAX as i128) / CAL_SCALE as i128;
                }
            }
        }
        i += 1;
    }
    let v = ip * CAL_SCALE as i128 + frac;
    cal_clamp(if neg { -v } else { v })
}

/// Integer square root (binary), used by the `√` key: no f32 anywhere.
fn cal_isqrt(x: u128) -> u128 {
    let mut rem = x;
    let mut root: u128 = 0;
    let mut bit: u128 = 1u128 << 126;
    while bit > rem {
        bit >>= 2;
    }
    while bit != 0 {
        if rem >= root + bit {
            rem -= root + bit;
            root = (root >> 1) + bit;
        } else {
            root >>= 1;
        }
        bit >>= 2;
    }
    root
}

/// Keypad geometry for a window of `w` x `h`: (cell_w, cell_h, grid_y_off).
/// `grid_y_off` and the x offset (`PAD`) are window-relative.
fn cal_metrics(w: i32, h: i32) -> (i32, i32, i32) {
    let x0 = PAD;
    let x1 = w - PAD;
    let dy1 = TITLE_H + 8 + CAL_DISP_H;
    let gy = dy1 + CAL_GAP;
    let bottom = h - 12;
    let cw = ((x1 - x0) / CAL_COLS).max(1);
    let ch = ((bottom - gy) / CAL_ROWS).max(1);
    (cw, ch, gy)
}

/// Number of key slots on the pad (`rows * cols`).
pub fn calc_slots() -> i32 {
    CAL_ROWS * CAL_COLS
}

/// `(rows, cols, grid_x_off, grid_y_off, cell_w, cell_h)`, window-relative.
pub fn calc_layout() -> (i32, i32, i32, i32, i32, i32) {
    let (cw, ch, gy) = cal_metrics(CAL_WIN_W, CAL_WIN_H);
    (CAL_ROWS, CAL_COLS, PAD, gy, cw, ch)
}

/// Centre of a key slot in window-relative pixels (canonical 320x330 window).
pub fn calc_slot_center(slot: i32) -> (i32, i32) {
    if slot < 0 || slot >= calc_slots() {
        return (-1, -1);
    }
    let (cw, ch, gy) = cal_metrics(CAL_WIN_W, CAL_WIN_H);
    let row = slot / CAL_COLS;
    let col = slot % CAL_COLS;
    (PAD + col * cw + cw / 2, gy + row * ch + ch / 2)
}

/// Window-relative point -> slot number, or -1 when the point misses the pad.
pub fn calc_keypad_hit(relx: i32, rely: i32, w: i32, h: i32) -> i32 {
    let (cw, ch, gy) = cal_metrics(w, h);
    let x0 = PAD;
    let span = cw * CAL_COLS;
    if relx < x0 || relx >= x0 + span {
        return -1;
    }
    if rely < gy || rely >= gy + ch * CAL_ROWS {
        return -1;
    }
    ((rely - gy) / ch) * CAL_COLS + ((relx - x0) / cw)
}

/// Pending-operator code for a keypad label (0 = not an arithmetic operator).
fn cal_label_op(label: &str) -> u32 {
    match label {
        "+" => b'+' as u32,
        "-" => b'-' as u32,
        "*" => b'*' as u32,
        "/" => b'/' as u32,
        _ => 0,
    }
}

/// Pixel width of a keypad label at scale 1 (ASCII 10 px, wide glyph 18 px).
fn cal_label_w(label: &str) -> i32 {
    let mut n = 0i32;
    for ch in label.chars() {
        n += if (ch as u32) < 0x80 { 10 } else { 18 };
    }
    n
}

unsafe fn cal_log_pair(pos: &[u8], neg: &[u8], v: i64) {
    if v < 0 {
        console_printf(neg.as_ptr(), v.saturating_neg());
    } else {
        console_printf(pos.as_ptr(), v);
    }
}

unsafe fn cal_log_value(v: i64) {
    cal_log_pair(CAL_LOG_VALUE_P, CAL_LOG_VALUE_N, v);
}

/// Caret slice of the entry field (length `CAL_EDIT_LEN`).
unsafe fn cal_edit_slice<'a>() -> &'a [u8] {
    let e: &[u8; 24] = &*core::ptr::addr_of!(CAL_EDIT);
    &e[..CAL_EDIT_LEN as usize]
}

unsafe fn cal_edit_clear() {
    CAL_EDIT_LEN = 0;
}

unsafe fn cal_entry() -> i64 {
    cal_parse(cal_edit_slice())
}

/// Write a value back into the entry field as normalised text (MR / % / √ ...).
unsafe fn cal_set_entry(v: i64) {
    let mut buf = [0u8; 24];
    let n = cal_fmt(&mut buf, v);
    let edit = &mut *core::ptr::addr_of_mut!(CAL_EDIT);
    let mut k = 0usize;
    while k < n {
        edit[k] = buf[k];
        k += 1;
    }
    CAL_EDIT_LEN = k as u32;
}

/// v0.65: format with ',' every three integer digits. Returns 0 when the
/// grouped form would not fit the display strip (the caller falls back).
unsafe fn cal_fmt_group(out: &mut [u8; 24], v: i64) -> usize {
    let mut plain = [0u8; 24];
    let n = cal_fmt(&mut plain, v);
    let neg = n > 0 && plain[0] == b'-';
    let start = if neg { 1usize } else { 0 };
    let mut ip = 0usize;
    while start + ip < n && plain[start + ip] != b'.' {
        ip += 1;
    }
    let extra = if ip > 3 { (ip - 1) / 3 } else { 0 };
    if n + extra > CAL_DISPLAY_COLS {
        return 0;
    }
    let mut k = 0usize;
    if neg {
        out[0] = b'-';
        k = 1;
    }
    let mut i = 0usize;
    while i < ip {
        out[k] = plain[start + i];
        k += 1;
        i += 1;
        let left = ip - i;
        if left > 0 && left % 3 == 0 {
            out[k] = b',';
            k += 1;
        }
    }
    while start + ip < n {
        out[k] = plain[start + ip];
        k += 1;
        ip += 1;
    }
    k
}

unsafe fn cal_refresh() {
    let txt = &mut *core::ptr::addr_of_mut!(CAL_TXT);
    if CAL_EDIT_LEN > 0 {
        let edit = &*core::ptr::addr_of!(CAL_EDIT);
        let mut k = 0usize;
        while k < CAL_EDIT_LEN as usize && k < 24 {
            txt[k] = edit[k];
            k += 1;
        }
        CAL_TXT_LEN = k;
    } else {
        /* v0.65: settled values get digit grouping; if it does not fit the
         * strip (CAL_DISPLAY_COLS) the plain form is used instead */
        let mut buf = [0u8; 24];
        let mut n = cal_fmt_group(&mut buf, CAL_ACC);
        if n == 0 {
            n = cal_fmt(&mut buf, CAL_ACC);
        }
        let mut k = 0usize;
        while k < n {
            txt[k] = buf[k];
            k += 1;
        }
        CAL_TXT_LEN = n;
    }
}

/// Apply the pending operation with the typed operand. `false` = division by zero.
unsafe fn cal_apply() -> bool {
    let e = cal_entry();
    if CAL_OP == 0 {
        CAL_ACC = e;
        return true;
    }
    let a = CAL_ACC as i128;
    let r: i128 = match CAL_OP {
        b'+' => a + e as i128,
        b'-' => a - e as i128,
        b'*' => a * e as i128 / CAL_SCALE as i128,
        b'/' => {
            if e == 0 {
                return false;
            }
            a * CAL_SCALE as i128 / e as i128
        }
        _ => a,
    };
    CAL_ACC = cal_clamp(r);
    true
}

/// v0.65: open a parenthesis level. Anything typed so far is settled first, so
/// `2+3*(` means "2+3, then a fresh sub-expression" (the model is strictly
/// left-to-right, exactly like the flat accumulator it replaces).
unsafe fn cal_lparen() {
    if CAL_ERR {
        cal_reset_after_error();
    }
    if CAL_DEPTH_USED >= CAL_DEPTH {
        return;
    }
    if CAL_EDIT_LEN > 0 {
        if !cal_apply() {
            cal_set_error();
            return;
        }
        cal_edit_clear();
    }
    CAL_ACC_STK[CAL_DEPTH_USED] = CAL_ACC;
    CAL_OP_STK[CAL_DEPTH_USED] = CAL_OP;
    CAL_DEPTH_USED += 1;
    CAL_ACC = 0;
    CAL_OP = 0;
    CAL_EDIT_LEN = 0;
    cal_refresh();
    console_printf(CAL_LOG_PAREN.as_ptr(), CAL_DEPTH_USED as i64);
}

/// v0.65: close a parenthesis level: settle the inner expression, restore the
/// outer accumulator/operator and leave the inner value as the pending operand.
unsafe fn cal_rparen() {
    if CAL_ERR || CAL_DEPTH_USED == 0 {
        return;
    }
    if CAL_EDIT_LEN > 0 {
        if !cal_apply() {
            cal_set_error();
            return;
        }
        cal_edit_clear();
    }
    let inner = CAL_ACC;
    CAL_DEPTH_USED -= 1;
    CAL_ACC = CAL_ACC_STK[CAL_DEPTH_USED];
    CAL_OP = CAL_OP_STK[CAL_DEPTH_USED];
    cal_set_entry(inner);
    cal_refresh();
    console_printf(CAL_LOG_PAREN.as_ptr(), CAL_DEPTH_USED as i64);
}

unsafe fn cal_set_error() {
    CAL_ERR = true;
    CAL_ACC = 0;
    CAL_OP = 0;
    CAL_EDIT_LEN = 0;
    cal_refresh();
    console_printf(CAL_LOG_DIV0.as_ptr());
}

unsafe fn cal_reset_after_error() {
    CAL_ERR = false;
    CAL_ACC = 0;
    CAL_OP = 0;
    CAL_EDIT_LEN = 0;
    /* v0.65: a clear also drops every open parenthesis and the repeat state */
    CAL_DEPTH_USED = 0;
    CAL_LAST_OP = 0;
    CAL_LAST_RHS = 0;
}

/* ---------------- entry editing ---------------- */

unsafe fn cal_digit(d: u8) {
    if CAL_ERR {
        cal_reset_after_error();
    }
    let edit = &mut *core::ptr::addr_of_mut!(CAL_EDIT);
    let len = CAL_EDIT_LEN as usize;
    let mut dot = -1i32;
    let mut i = 0usize;
    while i < len {
        if edit[i] == b'.' {
            dot = i as i32;
        }
        i += 1;
    }
    if dot >= 0 && (len as i32 - dot - 1) >= CAL_DEC {
        return;                     /* at most 4 decimals */
    }
    if len >= CAL_MAXLEN {
        return;
    }
    if len == 0 {
        edit[0] = b'0' + d;
        CAL_EDIT_LEN = 1;
        return;
    }
    if len == 1 && edit[0] == b'0' && d != 0 {
        edit[0] = b'0' + d;         /* no leading zero: "0" then "5" -> "5" */
        return;
    }
    edit[len] = b'0' + d;
    CAL_EDIT_LEN = len as u32 + 1;
}

unsafe fn cal_dot() {
    if CAL_ERR {
        cal_reset_after_error();
    }
    let edit = &mut *core::ptr::addr_of_mut!(CAL_EDIT);
    let len = CAL_EDIT_LEN as usize;
    let mut i = 0usize;
    while i < len {
        if edit[i] == b'.' {
            return;                 /* second '.' is ignored */
        }
        i += 1;
    }
    if len >= CAL_MAXLEN {
        return;
    }
    if len == 0 {
        edit[0] = b'0';
        edit[1] = b'.';
        CAL_EDIT_LEN = 2;
        return;
    }
    edit[len] = b'.';
    CAL_EDIT_LEN = len as u32 + 1;
}

unsafe fn cal_sign() {
    if CAL_ERR {
        return;
    }
    let edit = &mut *core::ptr::addr_of_mut!(CAL_EDIT);
    let len = CAL_EDIT_LEN as usize;
    if len == 0 {
        edit[0] = b'0';
        CAL_EDIT_LEN = 1;
        return;
    }
    if edit[0] == b'-' {
        let mut i = 1usize;
        while i < len {
            edit[i - 1] = edit[i];
            i += 1;
        }
        CAL_EDIT_LEN = len as u32 - 1;
    } else {
        if len + 1 > CAL_MAXLEN {
            return;
        }
        let mut i = len;
        while i > 0 {
            edit[i] = edit[i - 1];
            i -= 1;
        }
        edit[0] = b'-';
        CAL_EDIT_LEN = len as u32 + 1;
    }
}

unsafe fn cal_backspace() {
    if CAL_ERR {
        cal_reset_after_error();
        cal_refresh();
        return;
    }
    if CAL_EDIT_LEN > 0 {
        CAL_EDIT_LEN -= 1;          /* '.' is just one more character */
    }
    cal_refresh();
}

/* ---------------- operators / percent / equals ---------------- */

unsafe fn cal_operator(c: u8) {
    if CAL_ERR {
        return;
    }
    if CAL_EDIT_LEN > 0 {
        let ok = cal_apply();
        cal_edit_clear();
        if !ok {
            cal_set_error();
            return;
        }
    } else if CAL_OP == 0 {
        CAL_ACC = 0;
    }
    CAL_OP = c;
    cal_refresh();
}

unsafe fn cal_equals() {
    if CAL_ERR {
        return;
    }
    /* v0.65: `=` auto-closes any parenthesis the user left open */
    while CAL_DEPTH_USED > 0 {
        cal_rparen();
        if CAL_ERR {
            return;
        }
    }
    if CAL_OP != 0 {
        let op = CAL_OP;
        let rhs = cal_entry();
        let ok = cal_apply();
        CAL_OP = 0;
        cal_edit_clear();
        if ok {
            /* remember it so the next bare '=' repeats this operation */
            CAL_LAST_OP = op;
            CAL_LAST_RHS = rhs;
            cal_refresh();
            cal_log_value(CAL_ACC);
            cal_log_show();
        } else {
            cal_set_error();
        }
    } else if CAL_EDIT_LEN > 0 {
        /* "42=" just settles the typed number (no repeat state) */
        let v = cal_entry();
        CAL_ACC = v;
        cal_edit_clear();
        CAL_LAST_OP = 0;
        cal_refresh();
        cal_log_value(v);
        cal_log_show();
    } else if CAL_LAST_OP != 0 {
        /* v0.65: repeat-equals: apply the last `acc OP rhs` again */
        let op = CAL_LAST_OP;
        let rhs = CAL_LAST_RHS;
        CAL_OP = op;
        cal_set_entry(rhs);
        let ok = cal_apply();
        CAL_OP = 0;
        cal_edit_clear();
        if ok {
            cal_refresh();
            cal_log_value(CAL_ACC);
            cal_log_show();
            console_printf(CAL_LOG_REPEAT.as_ptr(), op as i64);
        } else {
            cal_set_error();
        }
    }
}

/// `%` semantics: with a pending `+`/`-` and a typed operand it takes that
/// percentage *of the accumulator* and settles the operation; otherwise the
/// operand is simply divided by 100 (which is what `*`, `/` and "no pending
/// operator" mean).
unsafe fn cal_percent() {
    if CAL_ERR || CAL_EDIT_LEN == 0 {
        return;
    }
    let e = cal_entry();
    if CAL_OP == b'+' || CAL_OP == b'-' {
        /* term = acc * entry / 1000000 (entry is the percentage x10000) */
        let term = cal_clamp((CAL_ACC as i128) * (e as i128) / 1_000_000);
        let r = if CAL_OP == b'+' {
            cal_clamp(CAL_ACC as i128 + term as i128)
        } else {
            cal_clamp(CAL_ACC as i128 - term as i128)
        };
        CAL_ACC = r;
        CAL_OP = 0;
        cal_edit_clear();
        cal_refresh();
        cal_log_value(r);
    } else {
        let v = e / 100;
        cal_set_entry(v);
        cal_refresh();
    }
}

/* ---------------- clear / memory / extras ---------------- */

unsafe fn cal_clear() {
    cal_reset_after_error();
    cal_refresh();
    console_printf(CAL_LOG_CLEAR.as_ptr());
}

unsafe fn cal_clear_entry() {
    CAL_EDIT_LEN = 0;
    if CAL_ERR {
        cal_reset_after_error();
    }
    cal_refresh();
}

unsafe fn cal_clear_all() {
    cal_reset_after_error();
    cal_refresh();
    console_printf(CAL_LOG_CLEAR.as_ptr());
    if CAL_MEM_HAS || CAL_MEM != 0 {
        CAL_MEM = 0;
        CAL_MEM_HAS = false;
        console_printf(CAL_LOG_MEM_CLEAR.as_ptr());
    }
}

unsafe fn cal_zeros(n: i32) {
    let mut i = 0;
    while i < n {
        cal_digit(0);
        i += 1;
    }
    cal_refresh();
}

/// The number the memory keys act on: the typed operand, else the accumulator.
unsafe fn cal_cur() -> i64 {
    if CAL_EDIT_LEN > 0 {
        cal_entry()
    } else {
        CAL_ACC
    }
}

unsafe fn cal_mem_clear() {
    CAL_MEM = 0;
    CAL_MEM_HAS = false;
    console_printf(CAL_LOG_MEM_CLEAR.as_ptr());
}

unsafe fn cal_mem_recall() {
    let v = CAL_MEM;
    cal_set_entry(v);
    cal_refresh();
    cal_log_pair(CAL_LOG_MEM_RECALL_P, CAL_LOG_MEM_RECALL_N, v);
}

unsafe fn cal_mem_add() {
    let v = cal_clamp(CAL_MEM as i128 + cal_cur() as i128);
    CAL_MEM = v;
    CAL_MEM_HAS = true;
    cal_refresh();
    cal_log_pair(CAL_LOG_MEM_PLUS_P, CAL_LOG_MEM_PLUS_N, v);
}

unsafe fn cal_mem_sub() {
    let v = cal_clamp(CAL_MEM as i128 - cal_cur() as i128);
    CAL_MEM = v;
    CAL_MEM_HAS = true;
    cal_refresh();
    cal_log_pair(CAL_LOG_MEM_MINUS_P, CAL_LOG_MEM_MINUS_N, v);
}

/// `√` (1), `x2` (2) and `1/x` (3) on the current number.
unsafe fn cal_unary(kind: i32) {
    if CAL_ERR {
        return;
    }
    let cur = cal_cur();
    let v = match kind {
        1 => {
            let x = if cur < 0 { 0u128 } else { (cur as u128) * (CAL_SCALE as u128) };
            cal_clamp(cal_isqrt(x) as i128)
        }
        2 => cal_clamp((cur as i128) * (cur as i128) / CAL_SCALE as i128),
        _ => {
            if cur == 0 {
                cal_set_error();
                return;
            }
            cal_clamp((CAL_SCALE as i128) * (CAL_SCALE as i128) / cur as i128)
        }
    };
    cal_set_entry(v);
    cal_refresh();
}

/// Handle one key. `key` is the raw scancode, `ch` the decoded ASCII (0 when the
/// scancode has no character). Returns true when the key was consumed.
pub fn calc_key(key: i32, ch: i32) -> bool {
    let _ = key;
    if ch <= 0 || ch > 255 {
        return false;
    }
    let c = ch as u8;
    unsafe {
        match c {
            b'0'..=b'9' => {
                cal_digit(c - b'0');
                cal_refresh();
                true
            }
            b'.' => {
                cal_dot();
                cal_refresh();
                true
            }
            b'+' | b'-' | b'*' | b'/' => {
                cal_operator(c);
                true
            }
            b'=' | 10 | 13 => {
                cal_equals();
                true
            }
            b'%' => {
                cal_percent();
                true
            }
            /* v0.65: parentheses */
            b'(' => {
                cal_lparen();
                true
            }
            b')' => {
                cal_rparen();
                true
            }
            b'c' | b'C' => {
                cal_clear();
                true
            }
            8 => {
                cal_backspace();
                true
            }
            b's' => {
                cal_sign();
                cal_refresh();
                true
            }
            b'l' => {
                cal_mem_clear();
                true
            }
            b'r' => {
                cal_mem_recall();
                true
            }
            b'm' => {
                cal_mem_add();
                true
            }
            b'n' => {
                cal_mem_sub();
                true
            }
            _ => false,
        }
    }
}

/// Press one keypad slot (the mouse path). Logs `calc tap <slot>` first so the
/// acceptance gate can prove the click really landed on the pad.
pub fn calc_tap(slot: i32) -> bool {
    if slot < 0 || slot >= calc_slots() {
        return false;
    }
    let label = CAL_KEYS[(slot / CAL_COLS) as usize][(slot % CAL_COLS) as usize];
    unsafe {
        console_printf(CAL_LOG_TAP.as_ptr(), slot as i64);
    }
    match label {
        "0" | "1" | "2" | "3" | "4" | "5" | "6" | "7" | "8" | "9" => {
            calc_key(0, label.as_bytes()[0] as i32);
        }
        "." => {
            calc_key(0, b'.' as i32);
        }
        "+" => {
            calc_key(0, b'+' as i32);
        }
        "-" => {
            calc_key(0, b'-' as i32);
        }
        "*" => {
            calc_key(0, b'*' as i32);
        }
        "/" => {
            calc_key(0, b'/' as i32);
        }
        "=" => {
            calc_key(0, b'=' as i32);
        }
        "%" => {
            calc_key(0, b'%' as i32);
        }
        "C" => {
            calc_key(0, b'c' as i32);
        }
        "DEL" => {
            calc_key(0, 8);
        }
        "±" => {
            calc_key(0, b's' as i32);
        }
        "MC" => {
            calc_key(0, b'l' as i32);
        }
        "MR" => {
            calc_key(0, b'r' as i32);
        }
        "M+" => {
            calc_key(0, b'm' as i32);
        }
        "M-" => {
            calc_key(0, b'n' as i32);
        }
        "00" => unsafe {
            cal_zeros(2);
        },
        "CE" => unsafe {
            cal_clear_entry();
        },
        "AC" => unsafe {
            cal_clear_all();
        },
        "√" => unsafe {
            cal_unary(1);
        },
        "x2" => unsafe {
            cal_unary(2);
        },
        "1/x" => unsafe {
            cal_unary(3);
        },
        "(" => unsafe {
            cal_lparen();
        },
        ")" => unsafe {
            cal_rparen();
        },
        _ => {}
    }
    true
}

/// Log the current display text, NUL-terminated for the kernel's %s.
unsafe fn cal_log_show() {
    let txt = &mut *core::ptr::addr_of_mut!(CAL_TXT);
    let n = CAL_TXT_LEN;
    if n < txt.len() {
        txt[n] = 0;
        console_printf(CAL_LOG_SHOW.as_ptr(), txt.as_ptr());
    }
}

unsafe fn cal_text() -> &'static str {
    if CAL_ERR {
        return "err";
    }
    let txt: &[u8; 24] = &*core::ptr::addr_of!(CAL_TXT);
    core::str::from_utf8_unchecked(&txt[..CAL_TXT_LEN])
}

fn calc_body(s: &mut Surface<'_>, accent: u32, wx: i32, wy: i32, w: i32, h: i32) {
    let (cw, ch, gy) = cal_metrics(w, h);
    let x0 = wx + PAD;
    let x1 = x0 + cw * CAL_COLS;
    let dy0 = wy + TITLE_H + 8;
    let dy1 = dy0 + CAL_DISP_H;
    unsafe {
        if !CAL_LAYOUT_LOGGED {
            CAL_LAYOUT_LOGGED = true;
            console_printf(CAL_LOG_LAYOUT.as_ptr(), CAL_ROWS as i64, CAL_COLS as i64,
                           calc_slots() as i64, PAD as i64, gy as i64, cw as i64,
                           ch as i64);
        }
    }
    if x1 - x0 < 60 || dy1 > wy + h - 20 {
        return;
    }
    /* display strip */
    s.rect_fill(x0, dy0, x1, dy1, 0x1c2028, 0xf0);
    s.rect_fill(x0, dy0, x1, dy0 + 1, accent, 0x90);
    let (txt, mem) = unsafe { (cal_text(), CAL_MEM_HAS) };
    let tw = 20 * txt.chars().count() as i32;
    let reserve = if mem { 24 } else { 0 };
    let right = x1 - 8 - reserve;
    let tx = if right - tw > x0 + 4 { right - tw } else { x0 + 4 };
    s.text(tx, dy0 + 12, txt, 0xffe6c8, 0xff, 2);
    if mem {
        /* memory marker on the right edge of the strip */
        s.rect_fill(x1 - 20, dy0 + 10, x1 - 6, dy0 + 30, accent, 0x38);
        s.text(x1 - 16, dy0 + 14, "M", accent, 0xff, 1);
    }

    /* 6 x 5 keypad */
    let mut row = 0i32;
    while row < CAL_ROWS {
        let mut col = 0i32;
        while col < CAL_COLS {
            let label = CAL_KEYS[row as usize][col as usize];
            if label.is_empty() {
                col += 1;
                continue;           /* v0.65: blank cell, no plate and no hit */
            }
            let gx = x0 + col * cw;
            let gyy = wy + gy + row * ch;
            let pad = 4;
            let cx0 = gx + pad;
            let cy0 = gyy + pad;
            let cx1 = gx + cw - pad;
            let cy1 = gyy + ch - pad;
            if cx1 > cx0 && cy1 > cy0 {
                let opc = cal_label_op(label);
                let pending = unsafe { CAL_OP as u32 } == opc && opc != 0;
                let plate = if pending { lighten(accent, 30) } else { 0x2a3140 };
                s.rect_fill(cx0, cy0, cx1, cy1, plate, 0xff);
                s.rect_fill(cx0, cy0, cx1, cy0 + 1, 0xffffff, 0x2c);
                let fg = if opc != 0 || label == "C" || label == "AC" || label == "CE" {
                    0xffd9a8
                } else if label == "MC" || label == "MR" || label == "M+"
                    || label == "M-" {
                    0x9fb6d8
                } else {
                    0xe8eef8
                };
                let lw = cal_label_w(label);
                s.text(cx0 + ((cx1 - cx0) - lw) / 2,
                       cy0 + ((cy1 - cy0) - 16) / 2, label, fg, 0xf0, 1);
            }
            col += 1;
        }
        row += 1;
    }
}
fn editor_body(s: &mut Surface<'_>, accent: u32, wx: i32, wy: i32, w: i32, h: i32) {
    let x0 = wx + PAD;
    let x1 = wx + w - PAD;
    let y0 = wy + TITLE_H + 10;
    let (cur_line, cur_col, rows) = editor_caret();
    if y0 + 3 * 18 + 42 > wy + h {
        return;                     /* small window: no room for the listing */
    }
    let rows_u = rows.max(1) as usize;
    let visible = (((wy + h - 34 - y0) / 18).max(1) as usize).min(rows_u);
    /* v0.66: tell the scroll logic how many rows fit, then draw from ED_TOP */
    let start = unsafe {
        ED_VIEW = visible;
        ed_ensure_visible();
        ED_TOP
    };
    let view = visible;
    /* line-number gutter */
    s.rect_fill(x0, y0, x0 + 28, y0 + 18 * view as i32, 0x000000, 0x34);
    let mut row = 0usize;
    while row < view {
        let erow = start + row;
        if erow >= rows_u {
            break;
        }
        let ly = y0 + 4 + row as i32 * 18;
        if erow == cur_line as usize {
            /* current line highlight (the caret line) */
            s.rect_fill(x0 + 28, ly - 1, x1, ly + 17, 0xffffff, 0x0a);
        }
        let mut nb = [0u8; 12];
        let label = u32_str(&mut nb, (erow + 1) as u32);
        text(s, x0 + 4, ly, label, TEXT_LOW, 0xc0);
        let (line, len) = unsafe { (&ED_BUF[erow], ED_LEN[erow]) };
        let mut tx = x0 + 36;
        let mut k = 0usize;
        while k < len {
            let ch = line[k] as char;
            tx += s.char_ascii(tx, ly, ch, TEXT_HI, 0xf0, 1);
            k += 1;
            if tx > x1 - 12 {
                break;
            }
        }
        if erow == cur_line as usize {
            let cx = x0 + 36 + cur_col.min(len as i32) * 10;
            s.rect_fill(cx, ly, cx + 2, ly + 16, accent, 0xf0);
        }
        row += 1;
    }
    /* v0.66: scrollbar (only when the buffer is taller than the window) */
    if rows_u > view {
        let tx0 = x1 - 3;
        let tx1 = x1 - 1;
        let track_h = 18 * view as i32;
        s.rect_fill(tx0, y0, tx1, y0 + track_h, 0x000000, 0x38);
        let thumb_h = (track_h * view as i32 / rows as i32).max(14);
        let max_top = (rows_u - view) as i32;
        let ny = if max_top > 0 {
            y0 + (track_h - thumb_h) * start as i32 / max_top
        } else {
            y0
        };
        s.rect_fill(tx0, ny, tx1, ny + thumb_h, accent, 0xa8);
    }
    /* status bar along the window's bottom edge: Ln/Col + how to save */
    let sy = wy + h - 26;
    s.rect_fill(x0, sy - 7, x1, sy - 6, 0xffffff, 0x1c);
    s.rect_fill(x0, sy - 5, x1, sy + 18, 0x000000, 0x1c);
    let mut b0 = [0u8; 12];
    let mut b1 = [0u8; 12];
    let mut b2 = [0u8; 12];
    let mut b3 = [0u8; 12];
    let mut x = x0 + 2;
    x = text_at(s, x, sy, "Ln ", TEXT_LOW, 0xd0);
    x = text_at(s, x, sy, u32_str(&mut b0, (cur_line + 1) as u32), TEXT_LOW, 0xd0);
    x = text_at(s, x, sy, "/", TEXT_LOW, 0xc0);
    x = text_at(s, x, sy, u32_str(&mut b1, rows as u32), TEXT_LOW, 0xd0);
    x = text_at(s, x, sy, " Col ", TEXT_LOW, 0xd0);
    x = text_at(s, x, sy, u32_str(&mut b2, (cur_col + 1) as u32), TEXT_LOW, 0xd0);
    x = text_at(s, x, sy, " ・ F5 ・ ^Z/^Y", TEXT_LOW, 0xc8);
    let _ = (x, b3);
}

/// Unknown accent: a plain labeled body, so a future window never looks broken.
fn generic_body(s: &mut Surface<'_>, accent: u32, wx: i32, wy: i32, w: i32, h: i32) {
    let x0 = wx + PAD;
    let x1 = wx + w - PAD;
    let y1 = (wy + TITLE_H + 76).min(wy + h - 14);
    round_row(s, x0, wy + TITLE_H + 20, x1, y1, 0xffffff, 0x14);
    s.rect_fill(x0 + 12, wy + TITLE_H + 36, x0 + 16, wy + TITLE_H + 60,
                lighten(accent, 10), 0xe8);
    text(s, x0 + 30, wy + TITLE_H + 32, "SutureOS", TEXT_HI, 0xf2);
    text(s, x0 + 30, wy + TITLE_H + 52, "应用内容", TEXT_MID, 0xe0);
}

// ---------------------------------------------------------------- live layer

/// Paint the values that change over time. Called by the shell after the window
/// compositing loop, so it lands on top of the cached body layer.
///
/// Only the task manager has live values: the uptime in seconds
/// (`shell_tick() / 100`, i.e. the kernel tick counter at 100 Hz) and a
/// deterministic CPU-load figure derived from it. `now_ms` (milliseconds since
/// the shell loop started) drives the blinking "live" dot.
pub fn draw_live(s: &mut Surface<'_>, accent: u32, wx: i32, wy: i32, w: i32, h: i32,
                 now_ms: u32) {
    if w < 140 || h < 90 || accent != ACC_TASKMAN {
        return;
    }
    let x0 = wx + PAD;
    let x1 = wx + w - PAD;
    /* v0.72 BUGFIX: the live numbers must come from the frame's pinned time, not
     * from a fresh shell_tick() read. A damage frame repaints only some
     * rectangles and the oracle then repaints the whole screen ~50-100 ms later;
     * if that crossed a second boundary the two passes drew different digits and
     * the damage oracle reported a MISMATCH (real failure, caught by
     * guishell_damage_acceptance.py). now_ms is ctx.live_now, which shell_step
     * pins to the integer second. */
    let secs = now_ms / 1000;
    /* Deterministic "load": a real measurement would need instrumentation the
     * shell does not have, and a constant would be honest but dead. This is
     * documented as synthetic in the report. */
    let pct = 21u32.wrapping_add(secs.wrapping_mul(37) % 57);

    let mut digits = [0u8; 12];
    let mut line = [0u8; 24];

    let n = fmt_u32(&mut digits, secs);
    let mut m = 0usize;
    for i in 0..n { line[m] = digits[i]; m += 1; }
    line[m] = b' '; m += 1;
    line[m] = b's'; m += 1;
    let uptime = core::str::from_utf8(&line[..m]).unwrap_or("?");
    text(s, x0 + 4 + TM_UPTIME_X, wy + TM_UPTIME_Y, uptime,
         lighten(accent, 55), 0xf2);

    let n = fmt_u32(&mut digits, pct);
    let mut m = 0usize;
    for i in 0..n { line[m] = digits[i]; m += 1; }
    line[m] = b' '; m += 1;
    line[m] = b'%'; m += 1;
    let cpu = core::str::from_utf8(&line[..m]).unwrap_or("?");
    text(s, x0 + 4 + TM_CPU_X, wy + TM_CPU_Y, cpu, TEXT_HI, 0xf2);

    /* live indicator: alternates every 500 ms (the shell repaints on the second
     * boundary, so this reads as a once-a-second heartbeat) */
    let on = (now_ms / 500) & 1 == 0;
    let dot = if on { 0x7cf0c8 } else { 0x2f6b5d };
    s.rect_fill(x1 - 12, wy + TITLE_H + 12, x1 - 4, wy + TITLE_H + 20, dot, 0xf0);
}

// ============================================================ v0.77 terminal
//
// 桌面终端（窗口槽 6）：一个真正的命令终端。命令在核心里执行（guiterm.c 或
// ring-3 的 int 0x80 GUI 桥），这里只负责界面：
//   - 自己画亮绿色的提示符（user@suture:~$ / root@suture:~#）与白色的用户输入；
//   - 把捕获到的输出按主题色渲染：命令输出 0x5B8CFF 蓝、报错红、系统信息亮青；
//   - 维护静态回滚缓冲（不分配内存，最多 TM_HIST 行，满则丢最旧）。
//
// 颜色语义与纯终端完全一致（include/sutureos/term_theme.h）。

const TM_PITCH: i32 = 18;
const TM_LINE_CAP: usize = 140;
const TM_HIST: usize = 120;
const TM_IN_CAP: usize = 120;

static mut TM_LINES: [[u8; TM_LINE_CAP]; TM_HIST] = [[0u8; TM_LINE_CAP]; TM_HIST];
static mut TM_LLEN: [u8; TM_HIST] = [0u8; TM_HIST];
static mut TM_LCOL: [u32; TM_HIST] = [0u32; TM_HIST];
/// leading bytes of a line that belong to the echoed prompt (drawn green)
static mut TM_LPRO: [u8; TM_HIST] = [0u8; TM_HIST];
static mut TM_N: usize = 0;
/// input line: 160 bytes so the GUI bridge can always copy the fixed ABI size
static mut TM_IN: [u8; 160] = [0u8; 160];
static mut TM_IN_LEN: usize = 0;
static mut TM_PROMPT: [u8; 128] = [0u8; 128];
static mut TM_READY: bool = false;

unsafe fn tm_strlen(buf: *const u8, cap: usize) -> usize {
    let mut n = 0usize;
    while n < cap && *buf.add(n) != 0 {
        n += 1;
    }
    n
}

/// Refresh the prompt text from the kernel (it changes with cd / su / user).
unsafe fn tm_refresh_prompt() {
    let mut n = gui_term_prompt(TM_PROMPT.as_mut_ptr(), TM_PROMPT.len() as i32);
    if n < 0 {
        n = 0;
    }
    if n as usize >= TM_PROMPT.len() {
        n = (TM_PROMPT.len() - 1) as i32;
        TM_PROMPT[n as usize] = 0;
    }
    TM_PROMPT[n as usize] = 0;
}

unsafe fn tm_push(text: &[u8], color: u32, prompt_len: usize) {
    if TM_N >= TM_HIST {
        let mut i = 0usize;
        while i + 1 < TM_HIST {
            let mut k = 0usize;
            while k < TM_LINE_CAP {
                TM_LINES[i][k] = TM_LINES[i + 1][k];
                k += 1;
            }
            TM_LLEN[i] = TM_LLEN[i + 1];
            TM_LCOL[i] = TM_LCOL[i + 1];
            TM_LPRO[i] = TM_LPRO[i + 1];
            i += 1;
        }
        TM_N = TM_HIST - 1;
    }
    let n = if text.len() > TM_LINE_CAP - 1 { TM_LINE_CAP - 1 } else { text.len() };
    let mut k = 0usize;
    while k < TM_LINE_CAP {
        TM_LINES[TM_N][k] = 0;
        k += 1;
    }
    let mut k = 0usize;
    while k < n {
        TM_LINES[TM_N][k] = text[k];
        k += 1;
    }
    TM_LLEN[TM_N] = n as u8;
    TM_LCOL[TM_N] = color;
    TM_LPRO[TM_N] = if prompt_len > n { n as u8 } else { prompt_len as u8 };
    TM_N += 1;
}

unsafe fn tm_init() {
    if TM_READY {
        return;
    }
    TM_READY = true;
    TM_N = 0;
    TM_IN_LEN = 0;
    tm_refresh_prompt();
    tm_push("SutureOS 桌面终端".as_bytes(), TM_COL_INFO, 0);
    tm_push("输入 help 查看可用命令".as_bytes(), TM_COL_INFO, 0);
}

pub fn term_ready() -> bool {
    unsafe { TM_READY }
}

unsafe fn tm_clear_history() {
    TM_N = 0;
}

unsafe fn tm_is_clear(line: &[u8]) -> bool {
    let mut i = 0usize;
    while i < line.len() && (line[i] == b' ' || line[i] == b'\t') {
        i += 1;
    }
    let cmd = b"clear";
    let mut k = 0usize;
    while k < cmd.len() {
        if i + k >= line.len() || line[i + k] != cmd[k] {
            return false;
        }
        k += 1;
    }
    let mut j = i + cmd.len();
    while j < line.len() {
        if line[j] != b' ' && line[j] != b'\t' && line[j] != b'\r' {
            return false;
        }
        j += 1;
    }
    true
}

unsafe fn tm_submit() {
    tm_refresh_prompt();
    let plen = tm_strlen(TM_PROMPT.as_ptr(), TM_PROMPT.len());
    /* Echo the prompt + what was typed as a history line (prompt green, the
     * typed command white). */
    if TM_IN_LEN > 0 {
        let mut line = [0u8; 160];
        let mut n = 0usize;
        let mut k = 0usize;
        while k < plen && n < 150 {
            line[n] = TM_PROMPT[k];
            n += 1;
            k += 1;
        }
        let mut k = 0usize;
        while k < TM_IN_LEN && n < 150 {
            line[n] = TM_IN[k];
            n += 1;
            k += 1;
        }
        tm_push(&line[..n], TM_COL_INPUT, plen);
    } else {
        tm_push(&TM_PROMPT[..plen], TM_COL_INPUT, plen);
    }

    let cmd_len = TM_IN_LEN;
    let mut cmd = [0u8; 160];
    let mut k = 0usize;
    while k < cmd_len && k < 159 {
        cmd[k] = TM_IN[k];
        k += 1;
    }
    cmd[k] = 0;
    TM_IN_LEN = 0;
    TM_IN[0] = 0;
    if cmd_len == 0 {
        return;
    }
    if tm_is_clear(&cmd[..cmd_len]) {
        tm_clear_history();
        console_printf(b"[gui-shell] term clear\n\0".as_ptr());
        /* also drop the echoed prompt line so the window is really empty */
        return;
    }
    let rc = gui_term_run(cmd.as_ptr());
    let cnt = gui_term_out_count();
    let mut i = 0i32;
    let mut buf = [0u8; 160];
    while i < cnt {
        let col = gui_term_out_get(i, buf.as_mut_ptr(), buf.len() as i32);
        let n = tm_strlen(buf.as_ptr(), buf.len());
        tm_push(&buf[..n], if col != 0 { col } else { TM_COL_OUTPUT }, 0);
        i += 1;
    }
    console_printf(b"[gui-shell] term exec rc=%d lines=%d\n\0".as_ptr(),
                   rc as i64, cnt as i64);
}

/// One key event from the shell: printable ASCII, Backspace (0x08), Enter
/// (0x0a/0x0d), Ctrl+C (0x03) and Ctrl+L (0x0c). Returns true when the
/// terminal consumed the key (the shell then invalidates the window layer).
pub fn term_key(key: i32, ch: i32) -> bool {
    let _ = key;
    unsafe {
        tm_init();
        if ch == 0x08 {
            if TM_IN_LEN > 0 {
                TM_IN_LEN -= 1;
                TM_IN[TM_IN_LEN] = 0;
            }
            return true;
        }
        if ch == 0x0a || ch == 0x0d {
            tm_submit();
            return true;
        }
        if ch == 0x03 {
            if TM_IN_LEN > 0 {
                TM_IN_LEN = 0;
                TM_IN[0] = 0;
            }
            tm_push(b"^C", TM_COL_OUTPUT, 0);
            return true;
        }
        if ch == 0x0c {
            TM_N = 0;
            TM_IN_LEN = 0;
            TM_IN[0] = 0;
            return true;
        }
        if ch >= 0x20 && ch < 0x7f && TM_IN_LEN < TM_IN_CAP {
            TM_IN[TM_IN_LEN] = ch as u8;
            TM_IN_LEN += 1;
            TM_IN[TM_IN_LEN] = 0;
            return true;
        }
        false
    }
}

/// Test hook: number of scrollback lines currently held.
pub fn term_line_count() -> i32 {
    unsafe { TM_N as i32 }
}

unsafe fn tm_draw_line(s: &mut Surface<'_>, x: i32, y: i32, i: usize) {
    let n = TM_LLEN[i] as usize;
    let plen = TM_LPRO[i] as usize;
    if n == 0 {
        return;
    }
    if plen > 0 && plen <= n {
        let p = core::str::from_utf8(&TM_LINES[i][..plen]).unwrap_or("");
        let mut pen = s.text(x, y, p, TM_COL_PROMPT, 0xff, 1);
        if n > plen {
            let rest = core::str::from_utf8(&TM_LINES[i][plen..n]).unwrap_or("");
            pen = s.text(pen, y, rest, TM_COL_INPUT, 0xff, 1);
        }
        let _ = pen;
    } else {
        let t = core::str::from_utf8(&TM_LINES[i][..n]).unwrap_or("");
        let _ = s.text(x, y, t, TM_LCOL[i], 0xff, 1);
    }
}

/// The terminal window body: a dark screen area inside the window, the last
/// N scrollback lines, and the live prompt line (green prompt, white input,
/// block cursor) at the bottom.
fn term_body(s: &mut Surface<'_>, accent: u32, wx: i32, wy: i32, w: i32, h: i32) {
    unsafe {
        tm_init();
        let x0 = wx + PAD;
        let x1 = wx + w - PAD;
        let y0 = wy + TITLE_H + 10;
        let y1 = wy + h - PAD;
        if x1 - x0 < 80 || y1 - y0 < TM_PITCH + 4 {
            return;
        }
        /* the terminal screen: near-black, slightly translucent over the glass */
        s.rect_fill(x0, y0, x1, y1, 0x0a0f17, 0xf4);
        s.rect_fill(x0, y0, x1, y0 + 1, accent, 0x80);
        s.rect_fill(x0, y1 - 1, x1, y1, accent, 0x30);

        tm_refresh_prompt();
        let rows = ((y1 - y0 - 12) / TM_PITCH).max(1) as usize;
        let body_rows = rows - 1;
        let total = TM_N;
        let start = if total > body_rows { total - body_rows } else { 0 };
        let mut y = y0 + 6;
        let mut i = start;
        while i < total {
            tm_draw_line(s, x0 + 10, y, i);
            y += TM_PITCH;
            i += 1;
        }
        /* live prompt line on the last row */
        let py = y0 + 6 + body_rows as i32 * TM_PITCH;
        let plen = tm_strlen(TM_PROMPT.as_ptr(), TM_PROMPT.len());
        let prompt = core::str::from_utf8(&TM_PROMPT[..plen]).unwrap_or("");
        let mut pen = s.text(x0 + 10, py, prompt, TM_COL_PROMPT, 0xff, 1);
        let mut k = 0usize;
        while k < TM_IN_LEN && pen < x1 - 18 {
            pen += s.char_ascii(pen, py, TM_IN[k] as char, TM_COL_INPUT, 0xff, 1);
            k += 1;
        }
        if pen < x1 - 10 {
            s.rect_fill(pen, py, pen + 8, py + 16, TM_COL_INPUT, 0xe0);
        }
    }
}
