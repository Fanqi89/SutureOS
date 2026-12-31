/* SutureOS ring-3 desktop shell shim (M3, v0.74).
 *
 * This program is the user-space half of the Rust desktop shell that used to
 * run inside the kernel (kernel/gui/slint_bridge.c: slint_gui_run_shell()).  It
 * links the *same* rust/suture-gui objects that the kernel links, but against
 * the user libc and with the dependencies the Rust code expects provided here:
 *
 *   - the framebuffer comes from /dev/fb0 + mmap (the same Linux-style device
 *     front door user/apps/desktop.c uses);
 *   - input, time/RTC, the Wayland publisher, font/logo glyph lookup and the
 *     display present are forwarded through the v0.74 GUI bridge (int 0x80
 *     number 22, see kernel/syscall/int80.c).  The bridge is deliberately a
 *     small, non-blocking transitional ABI: it replaces the old direct C calls
 *     from the kernel-side runner, not the Rust shell logic itself;
 *   - every frame loop detail (flags, queue sizes, clock refresh, exit codes)
 *     mirrors slint_gui_run_shell() so the existing GUI acceptance gates keep
 *     their calibrated timing and log expectations.
 *
 * The shell's own heap (lemis_heap_alloc/free) is a bump arena over a static
 * 8 MiB buffer: the default (non-Slint) Rust build never calls the global
 * allocator, only vfs_read_file returns buffers that the shell frees.  A desktop
 * session reads a handful of small files, so a monotonic arena is enough and
 * free is a no-op (honestly noted as a limitation in the release notes).
 */
#include <fcntl.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* ------------------------------------------------------- int 0x80 ABI ---- */
#define V64_NR_IOCTL 17
#define V64_NR_MMAP  18
#define V64_NR_GUI   22

#define V64_GUI_TIME_NS        1u
#define V64_GUI_TICKS          2u
#define V64_GUI_RTC_EPOCH      3u
#define V64_GUI_MOUSE_PRESENT  4u
#define V64_GUI_MOUSE_POLL     5u
#define V64_GUI_MOUSE_STATE    6u
#define V64_GUI_MOUSE_CLICK    7u
#define V64_GUI_MOUSE_WHEEL    8u
#define V64_GUI_KBD_MODS       9u
#define V64_GUI_KBD_POLL       10u
#define V64_GUI_KBD_DECODE     11u
#define V64_GUI_MOUSE_MOVE_TO  12u
#define V64_GUI_USB_IDLE       13u
#define V64_GUI_VSYNC_WAIT     14u
#define V64_GUI_VSYNC_HZ100    15u
#define V64_GUI_POWER_OFF      16u
#define V64_GUI_VGPU_PRESENT   17u
#define V64_GUI_LOGIN_NAME     18u
#define V64_GUI_LOGIN_UID      19u
#define V64_GUI_WL_PUMP        20u
#define V64_GUI_WL_LATEST_INFO 21u
#define V64_GUI_WL_LATEST_COPY 22u
#define V64_GUI_WL_COUNT       23u
#define V64_GUI_WL_AT_INFO     24u
#define V64_GUI_WL_AT_COPY     25u
#define V64_GUI_WL_COMMIT_COUNT 26u
#define V64_GUI_PUBLISH_WINDOW 27u
#define V64_GUI_PUBLISH_SWAP   28u
/* v0.77: desktop terminal. The command executes in the kernel (guiterm.c); the
 * bridge carries the line in and the captured output back out. */
#define V64_GUI_TERM_PROMPT    29u
#define V64_GUI_TERM_EXEC      30u
#define V64_GUI_TERM_OUT_COUNT 31u
#define V64_GUI_TERM_OUT_GET   32u
#define V64_GUI_TERM_RESET     33u

#define WL_MAX_CONNS 4
#define WL_MAX_BYTES (320u * 200u * 4u)

static inline long v64(long nr, long a, long b, long c)
{
    long r;
    __asm__ volatile("int $0x80"
                     : "=a"(r)
                     : "a"(nr), "D"(a), "S"(b), "d"(c)
                     : "memory");
    return r;
}

static long gui(long cmd, long a, long b)
{
    return v64(V64_NR_GUI, cmd, a, b);
}

/* ------------------------------------------------------------- fbdev ---- */
#define FBIOGET_VSCREENINFO 0x4600
#define FBIOGET_FSCREENINFO 0x4602

struct fb_bitfield {
    uint32_t offset, length, msb_right;
};

struct fb_var_screeninfo {
    uint32_t xres, yres, xres_virtual, yres_virtual;
    uint32_t xoffset, yoffset;
    uint32_t bits_per_pixel, grayscale;
    struct fb_bitfield red, green, blue, transp;
    uint32_t nonstd, activate, height, width;
    uint32_t accel_flags;
    uint32_t pixclock;
    uint32_t left_margin, right_margin, upper_margin, lower_margin;
    uint32_t hsync_len, vsync_len, sync, vmode, rotate, colorspace;
    uint32_t reserved[4];
};

struct fb_fix_screeninfo {
    char id[16];
    uint64_t smem_start;
    uint32_t smem_len;
    uint32_t type, type_aux, visual;
    uint16_t xpanstep, ypanstep, ywrapstep;
    uint32_t line_length;
    uint64_t mmio_start;
    uint32_t mmio_len, accel;
    uint16_t capabilities;
    uint16_t reserved[2];
};

/* ------------------------------------------------------------- probes --- */
struct gui_mouse {
    int32_t x, y, buttons;
};

struct gui_wlinfo {
    int32_t w, h, stride, scale;
    uint32_t serial;
};

struct gui_winpub {
    int32_t valid, x, y, w, h, focused;
};

static uint64_t gui_u64(long cmd)
{
    return (uint64_t)gui(cmd, 0, 0);
}

/* ---------------------------------------------------------- Rust ABI ---- */
extern uint32_t suture_gui_version(void);
extern void suture_gui_shell_step(uint32_t *fb, int32_t w, int32_t h,
                                  int32_t pitch_px, int32_t mx, int32_t my,
                                  int32_t buttons, int32_t click_x,
                                  int32_t click_y, int32_t click_btn,
                                  uint32_t now_ms, int32_t clock_hhmm,
                                  int32_t wheel);
extern void suture_gui_shell_push_key(int32_t key, int32_t ch, int32_t mods);
extern int32_t suture_gui_shell_exit(void);
extern uint32_t suture_gui_swap_report(void);
extern int32_t suture_gui_wayland_rect(int32_t *x, int32_t *y, int32_t *w,
                                       int32_t *h);
extern int32_t suture_gui_wayland_focused(void);

/* Rust reads this global as its 100 Hz tick counter. */
volatile uint64_t g_tick_count;

/* --------------------------------------------------- console / heap ----- */
int console_printf(const char *fmt, ...)
{
    va_list ap;
    int r;
    va_start(ap, fmt);
    r = vprintf(fmt, ap);
    va_end(ap);
    vimtu64_stdout_flush64();
    return r;
}

/* Monotonic 16-byte aligned bump arena for lemis_heap_alloc/free.  The default
 * Rust GUI build only frees vfs_read_file buffers; see the file header. */
static unsigned char g_heap[8u * 1024u * 1024u] __attribute__((aligned(16)));
static size_t g_heap_used;

void *lemis_heap_alloc(size_t size)
{
    size_t n = (size + 15u) & ~(size_t)15u;
    void *p;
    if (n == 0u) n = 16u;
    if (g_heap_used + n > sizeof g_heap) return NULL;
    p = g_heap + g_heap_used;
    g_heap_used += n;
    return p;
}

void lemis_heap_free(void *p)
{
    (void)p;
}

/* ---------------------------------------------------------- VFS shim ---- */
void *vfs_read_file(const char *path, size_t *len)
{
    long fd;
    long size;
    long got = 0;
    unsigned char *buf;

    if (len != NULL) *len = 0;
    if (path == NULL) return NULL;
    fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    size = lseek((int)fd, 0, SEEK_END);
    if (size < 0 || size > 4 * 1024 * 1024) {
        close((int)fd);
        return NULL;
    }
    if (lseek((int)fd, 0, SEEK_SET) < 0) {
        close((int)fd);
        return NULL;
    }
    buf = (unsigned char *)lemis_heap_alloc((size_t)size + 1u);
    if (buf == NULL) {
        close((int)fd);
        return NULL;
    }
    while (got < size) {
        long n = read((int)fd, buf + got, (size_t)(size - got));
        if (n <= 0) break;
        got += n;
    }
    close((int)fd);
    buf[got] = 0;
    if (got != size) {
        /* Short read: report what really arrived instead of pretending. */
        if (len != NULL) *len = (size_t)got;
        return buf;
    }
    if (len != NULL) *len = (size_t)size;
    return buf;
}

int vfs_write_file(const char *path, const void *buf, uint32_t len)
{
    long fd;
    uint32_t done = 0;
    const unsigned char *p = (const unsigned char *)buf;

    if (path == NULL || buf == NULL) return -22;
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -1;
    while (done < len) {
        long n = write((int)fd, p + done, (size_t)(len - done));
        if (n <= 0) {
            close((int)fd);
            return -1;
        }
        done += (uint32_t)n;
    }
    close((int)fd);
    return 0;
}

/* --------------------------------------------------- time / vsync ------- */
uint64_t suture_gui_time_ns(void)
{
    return gui_u64(V64_GUI_TIME_NS);
}

int suture_gui_vsync_wait(void)
{
    return (int)gui(V64_GUI_VSYNC_WAIT, 0, 0);
}

int suture_gui_vsync_hz100(void)
{
    return (int)gui(V64_GUI_VSYNC_HZ100, 0, 0);
}

/* --------------------------------------------------- login / power ------ */
static char g_login_user[64];

const char *login_current_user(void)
{
    long n = gui(V64_GUI_LOGIN_NAME, (long)(uintptr_t)g_login_user,
                 (long)sizeof g_login_user);
    if (n < 0 || n >= (long)sizeof g_login_user) {
        strcpy(g_login_user, "unknown");
    }
    return g_login_user;
}

uint32_t login_current_uid(void)
{
    return (uint32_t)gui(V64_GUI_LOGIN_UID, 0, 0);
}

void suture_power_off(void)
{
    (void)gui(V64_GUI_POWER_OFF, 0, 0);
    for (;;) {
        for (volatile int spin = 0; spin < 100000; spin++) { }
    }
}

/* ------------------------------------------------------ Wayland shim ---- */
/* The kernel server still owns the protocol state.  Each retained surface is
 * copied into a user buffer because the kernel's g_keep[].px is not mapped in
 * this process.  The copies are refreshed on every call; the accepted Wayland
 * gates are not throughput-bound here. */
static unsigned char g_wl_latest_px[WL_MAX_BYTES];
static unsigned char g_wl_px[WL_MAX_CONNS][WL_MAX_BYTES];

int wl_server_latest_surface(int *w, int *h, int *stride, const uint8_t **px)
{
    struct gui_wlinfo inf;
    long n;

    memset(&inf, 0, sizeof inf);
    if (gui(V64_GUI_WL_LATEST_INFO, (long)(uintptr_t)&inf, 0) != 1) return 0;
    n = gui(V64_GUI_WL_LATEST_COPY, (long)(uintptr_t)g_wl_latest_px, 0);
    if (n <= 0) return 0;
    if (w != NULL) *w = (int)inf.w;
    if (h != NULL) *h = (int)inf.h;
    if (stride != NULL) *stride = (int)inf.stride;
    if (px != NULL) *px = g_wl_latest_px;
    return 1;
}

int wl_server_surface_count(void)
{
    return (int)gui(V64_GUI_WL_COUNT, 0, 0);
}

int wl_server_surface_at(int idx, int *w, int *h, int *stride, int *scale,
                         uint32_t *serial, const uint8_t **px)
{
    struct gui_wlinfo inf;
    long n;

    if (idx < 0 || idx >= WL_MAX_CONNS) return 0;
    memset(&inf, 0, sizeof inf);
    if (gui(V64_GUI_WL_AT_INFO, (long)idx, (long)(uintptr_t)&inf) != 1) return 0;
    n = gui(V64_GUI_WL_AT_COPY, (long)idx,
            (long)(uintptr_t)g_wl_px[idx]);
    if (n <= 0) return 0;
    if (w != NULL) *w = (int)inf.w;
    if (h != NULL) *h = (int)inf.h;
    if (stride != NULL) *stride = (int)inf.stride;
    if (scale != NULL) *scale = (int)inf.scale;
    if (serial != NULL) *serial = inf.serial;
    if (px != NULL) *px = g_wl_px[idx];
    return 1;
}

uint32_t wl_server_commit_count(void)
{
    return (uint32_t)gui(V64_GUI_WL_COMMIT_COUNT, 0, 0);
}

void wl_server_desktop_pump(void)
{
    (void)gui(V64_GUI_WL_PUMP, 0, 0);
}

/* ------------------------------------------------------- glyph access ---- */
extern const uint8_t font8x16[95 * 16];
extern int cjk16_init(void);
extern int cjk16_count(void);
extern const uint8_t *cjk16_lookup(uint32_t codepoint);

int slint_bridge_ascii(uint32_t ch, uint8_t *out16)
{
    const uint8_t *glyph;
    int i;
    if (out16 == NULL || ch < 32u || ch > 126u) return 0;
    glyph = font8x16 + (ch - 32u) * 16u;
    for (i = 0; i < 16; i++) out16[i] = glyph[i];
    return 1;
}

int slint_bridge_cjk(uint32_t codepoint, uint8_t *out32)
{
    const uint8_t *glyph;
    int i;
    if (out32 == NULL) return 0;
    if (cjk16_count() == 0) (void)cjk16_init();
    glyph = cjk16_lookup(codepoint);
    if (glyph == NULL) return 0;
    for (i = 0; i < 32; i++) out32[i] = glyph[i];
    return 1;
}

/* The logo arrays live in kernel/gui/logo_assets.c (compiled into this ELF). */
extern const uint32_t g_logo24[24 * 24];
extern const uint32_t g_logo48[48 * 48];
extern const uint32_t g_logo768[768 * 768];

/* ------------------------------------------------------------ helpers ---- */
/* ---- v0.77 desktop terminal bridge (kernel/shell/guiterm.c) ---- */
int gui_term_prompt(char *out, int cap)
{
    if (out == NULL || cap <= 0) return 0;
    return (int)v64(V64_NR_GUI, V64_GUI_TERM_PROMPT, (long)(uintptr_t)out, (long)cap);
}

int gui_term_run(const char *line)
{
    /* apps::tm_submit passes a 160-byte buffer (V64_GUI_TERM_LINE_MAX); the
     * kernel copies exactly that many bytes from the validated user pointer. */
    if (line == NULL) return -1;
    return (int)v64(V64_NR_GUI, V64_GUI_TERM_EXEC, (long)(uintptr_t)line, 0);
}

int gui_term_out_count(void)
{
    return (int)v64(V64_NR_GUI, V64_GUI_TERM_OUT_COUNT, 0, 0);
}

uint32_t gui_term_out_get(int idx, char *out, int cap)
{
    static char tmp[160];
    const long r = v64(V64_NR_GUI, V64_GUI_TERM_OUT_GET, (long)idx,
                       (long)(uintptr_t)tmp);
    if (r <= 0) {
        if (out != NULL && cap > 0) out[0] = '\0';
        return 0;
    }
    if (out != NULL && cap > 0) {
        size_t n = strlen(tmp);
        if ((int)n > cap - 1) n = (size_t)(cap - 1);
        memcpy(out, tmp, n);
        out[n] = '\0';
    }
    return (uint32_t)r;
}

void gui_term_reset(void)
{
    (void)v64(V64_NR_GUI, V64_GUI_TERM_RESET, 0, 0);
}

static int local_hhmm(int utc_hhmm)
{
    int minutes = (utc_hhmm / 100) * 60 + utc_hhmm % 100;
    minutes = (minutes + 8 * 60) % (24 * 60);
    return (minutes / 60) * 100 + minutes % 60;
}

struct kbd_event {
    int sc;
    int ch;
};

int main(void)
{
    static struct kbd_event kq[32];
    struct fb_var_screeninfo vi;
    struct fb_fix_screeninfo fi;
    const int fbfd = open("/dev/fb0", 0);
    const int mouse = (int)gui(V64_GUI_MOUSE_PRESENT, 0, 0) != 0;
    uint64_t boot_epoch;
    uint64_t start;
    uint64_t clock_refresh_tick = 0;
    uint32_t w;
    uint32_t h;
    uint32_t pitch_px;
    uint32_t *fb;
    int clock_utc_hhmm = 0;
    int clock_hhmm = 0;
    int frames = 0;
    int quit = 0;
    int kq_head = 0, kq_tail = 0;
    struct gui_winpub wp;

    if (fbfd < 0) {
        console_printf("[gui-shell] ring3: no /dev/fb0 (fd=%d)\n", fbfd);
        return 1;
    }
    if (v64(V64_NR_IOCTL, fbfd, FBIOGET_VSCREENINFO,
            (long)(uintptr_t)&vi) != 0 ||
        v64(V64_NR_IOCTL, fbfd, FBIOGET_FSCREENINFO,
            (long)(uintptr_t)&fi) != 0) {
        console_printf("[gui-shell] ring3: fb ioctl failed\n");
        close(fbfd);
        return 1;
    }
    if (vi.bits_per_pixel != 32u) {
        console_printf("[gui-shell] ring3: need a 32bpp framebuffer (got %u)\n",
                       vi.bits_per_pixel);
        close(fbfd);
        return 1;
    }
    w = vi.xres;
    h = vi.yres;
    if (w > 1024u) w = 1024u;
    if (h > 768u) h = 768u;
    pitch_px = fi.line_length / 4u;
    if (w == 0u || h == 0u || pitch_px < w) {
        console_printf("[gui-shell] ring3: bad fb mode %ux%u pitch=%u\n",
                       (unsigned)w, (unsigned)h, (unsigned)pitch_px);
        close(fbfd);
        return 1;
    }
    {
        const long len = (long)fi.smem_len ? (long)fi.smem_len
                                           : (long)fi.line_length * (long)vi.yres;
        const long va = v64(V64_NR_MMAP, fbfd, len, 0x3 /* READ|WRITE */);
        if (va <= 0) {
            console_printf("[gui-shell] ring3: fb mmap failed (%ld)\n", va);
            close(fbfd);
            return 1;
        }
        fb = (uint32_t *)(uintptr_t)va;
    }
    console_printf("[gui-shell] ring3: pid=%d fb %ux%u pitch_px=%u base=%p\n",
                   getpid(), (unsigned)w, (unsigned)h, (unsigned)pitch_px,
                   (void *)fb);
    (void)suture_gui_version();

    boot_epoch = gui_u64(V64_GUI_RTC_EPOCH);
    {
        uint64_t secs = boot_epoch % 86400u;
        clock_utc_hhmm = (int)((secs / 3600u) % 24u) * 100 +
                         (int)((secs / 60u) % 60u);
        clock_hhmm = local_hhmm(clock_utc_hhmm);
        console_printf("[gui-shell] clock utc=%02d:%02d local=%02d:%02d (+08:00)\n",
                       clock_utc_hhmm / 100, clock_utc_hhmm % 100,
                       clock_hhmm / 100, clock_hhmm % 100);
    }

    if (mouse) (void)gui(V64_GUI_MOUSE_MOVE_TO, (long)(w / 2u),
                         (long)(h - 120u));
    console_printf("[gui-shell] shell: loop (mouse=%d), ESC exits\n", mouse);

    g_tick_count = gui_u64(V64_GUI_TICKS);
    start = g_tick_count;

    while (!quit) {
        int mx, my, buttons, cx = -1, cy = -1, cb = 0;
        long wheel = 0, mods = 0, sc, dec, packed;
        uint32_t now_ms;
        struct gui_mouse ms;

        g_tick_count = gui_u64(V64_GUI_TICKS);
        if (frames > 20000) break;
        if (((g_tick_count - start) * 10u) > 900000u) break;

        if (mouse) {
            (void)gui(V64_GUI_MOUSE_POLL, 0, 0);
        }
        (void)gui(V64_GUI_USB_IDLE, 0, 0);

        ms.x = (int32_t)w / 2;
        ms.y = (int32_t)h / 2;
        ms.buttons = 0;
        if (mouse) (void)gui(V64_GUI_MOUSE_STATE, (long)(uintptr_t)&ms, 0);
        mx = ms.x;
        my = ms.y;
        buttons = mouse ? ms.buttons : 0;
        if (mx < 0) mx = 0;
        if (my < 0) my = 0;
        if (mx >= (int)w) mx = (int)w - 1;
        if (my >= (int)h) my = (int)h - 1;

        if (mouse) {
            packed = gui(V64_GUI_MOUSE_CLICK, 0, 0);
            if (packed & (long)(1ull << 63)) {
                cx = (int)((uint64_t)packed & 0xffffu);
                cy = (int)(((uint64_t)packed >> 16) & 0xffffu);
                cb = (int)(((uint64_t)packed >> 32) & 3u);
            }
            wheel = gui(V64_GUI_MOUSE_WHEEL, 0, 0);
        }
        mods = gui(V64_GUI_KBD_MODS, 0, 0);

        while ((sc = gui(V64_GUI_KBD_POLL, 0, 0)) >= 0) {
            dec = gui(V64_GUI_KBD_DECODE, sc, 0);
            if ((uint32_t)sc == 0x01u) {
                quit = 1;
                continue;
            }
            if ((sc & 0x80) == 0 || dec != 0) {
                const int next = (kq_tail + 1) % 32;
                if (next != kq_head) {
                    kq[kq_tail].sc = (sc & 0x80) ? -1 : (int)sc;
                    kq[kq_tail].ch = (int)dec;
                    kq_tail = next;
                }
            }
        }
        while (kq_head != kq_tail) {
            suture_gui_shell_push_key(kq[kq_head].sc, kq[kq_head].ch, (int32_t)mods);
            kq_head = (kq_head + 1) % 32;
        }

        if ((g_tick_count - clock_refresh_tick) >= 6000u) {
            const uint64_t abs = boot_epoch + (g_tick_count - start) / 100u;
            clock_refresh_tick = g_tick_count;
            clock_utc_hhmm = (int)((abs / 3600u) % 24u) * 100 +
                             (int)((abs / 60u) % 60u);
            clock_hhmm = local_hhmm(clock_utc_hhmm);
            console_printf("[gui-shell] clock update local=%02d:%02d\n",
                           clock_hhmm / 100, clock_hhmm % 100);
        }

        now_ms = (uint32_t)((g_tick_count - start) * 10u);
        suture_gui_shell_step(fb, (int32_t)w, (int32_t)h, (int32_t)pitch_px,
                              mx, my, buttons, cx, cy, cb, now_ms,
                              clock_hhmm, (int32_t)wheel);
        (void)gui(V64_GUI_VGPU_PRESENT, 0, 0);

        /* Publish the Wayland window rectangle/focus the kernel server's pump
         * should use for this ring-3 shell.  One frame of lag is harmless: the
         * kernel only consumes it inside the next shell_step(). */
        memset(&wp, 0, sizeof wp);
        if (suture_gui_wayland_rect(&wp.x, &wp.y, &wp.w, &wp.h) == 1) {
            wp.valid = 1;
            wp.focused = suture_gui_wayland_focused();
        }
        (void)gui(V64_GUI_PUBLISH_WINDOW, (long)(uintptr_t)&wp, 0);

        frames++;
        if (suture_gui_shell_exit()) {
            console_printf("[gui-shell] exit to terminal (start menu)\n");
            quit = 1;
            continue;
        }
        if ((frames % 30) == 0) {
            console_printf("[gui-shell] frame %d ms=%u pointer=%d,%d\n",
                           frames, (unsigned)now_ms, mx, my);
        }

        {
            const uint64_t t0 = g_tick_count;
            while ((g_tick_count - t0) < 3u) {
                for (volatile int spin = 0; spin < 1000; spin++) { }
                g_tick_count = gui_u64(V64_GUI_TICKS);
            }
        }
    }
    console_printf("[gui-shell] shell: exit after %d frames%s\n", frames,
                   quit ? "" : " (timeout)");

    /* Hand the swap counters and the Wayland window state back to the kernel.
     * valid=0 lets the server fall back to its terminal semantics. */
    (void)gui(V64_GUI_PUBLISH_SWAP, (long)suture_gui_swap_report(), 0);
    memset(&wp, 0, sizeof wp);
    (void)gui(V64_GUI_PUBLISH_WINDOW, (long)(uintptr_t)&wp, 0);
    close(fbfd);
    return 0;
}
