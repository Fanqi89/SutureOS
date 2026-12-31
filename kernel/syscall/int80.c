/* SutureOS: the Vimtu64 own-ABI syscall gate (int 0x80).
 *
 * The userland in user/lib is ported from VimtuOS and speaks VimtuOS' own ABI:
 * `int $0x80` with the call number in eax and arguments in rdi/rsi/rdx/r10.
 * Rather than editing the ported libc (which would make future re-ports
 * impossible), the kernel translates that ABI onto its own Linux-numbered
 * syscall table. The gate at vector 0x80 already exists (DPL=3) and lands in
 * moos_intr_handler() -> moos_irq_dispatch(), so all this file has to do is
 * register a handler for it.
 *
 * Frame layout: `struct moos_regs` declares rax at +0x00, but this stub pushes the
 * GPRs in the order rax, rcx, rdx, rbx, rsi, rdi, rbp, r8..r15, so in memory rax
 * ends up at +0x70 (the struct's tail - vector/error/rip - is what actually
 * matches). This file therefore reads the arguments with explicit offsets; that is
 * the whole reason the ported libc could not see its own call numbers before.
 *
 * Numbers (user/lib/vimtu64.h):
 *   1 write(fd,buf,len)  2 exit(code)      3 getpid()      4 ticks()
 *   5 sleep_ms(ms)       6 open(path,flags)7 read(fd,buf,len) 8 close(fd)
 * v0.58.0 added the two named-socket calls a Wayland client needs (see
 * kernel/ipc/wl_sock.c):
 *  15 bind(sockfd, name)   -> 0 / -errno   (EADDRINUSE when the name is taken)
 *  16 connect(name)        -> new client fd / -errno
 * Everything else answers -ENOSYS, which the libc reports as an error instead of
 * silently pretending to work.
 */
#include "int80.h"

#include <stitch/console.h>
#include <stitch/string.h>
#include "intr.h"
#include "ring3.h"
#include "syscall.h"

/* Linux x86-64 numbers for the calls we forward to (see kernel/syscall/syscall.h) */
#define LX_READ   0
#define LX_WRITE  1
#define LX_OPEN   2
#define LX_CLOSE  3
#define LX_GETPID 39
#define LX_NANOSLEEP 35

#define V64_NR_WRITE    1
#define V64_NR_EXIT     2
#define V64_NR_GETPID   3
#define V64_NR_TICKS    4
#define V64_NR_SLEEP_MS 5
#define V64_NR_OPEN     6
#define V64_NR_READ     7
#define V64_NR_CLOSE    8
#define V64_NR_EXEC     9               /* own ABI: execve(path) */
/* v0.56.0: probe ABI for the Wayland prerequisites (NOT POSIX numbers). It lets
 * a ring-3 fixture drive socketpair/memfd/MAP_SHARED/SCM_RIGHTS without either
 * porting a full libc socket layer or pretending the Vimtu ABI is POSIX. */
#define V64_NR_SOCKETPAIR 10            /* int[2] out                        */
#define V64_NR_MEMFD      11            /* size -> fd                        */
#define V64_NR_MAP_SHARED 12            /* (fd, len) -> vaddr                */
#define V64_NR_SEND_FD    13            /* (sockfd, fd, buf, len) -> bytes   */
#define V64_NR_RECV_FD    14            /* (sockfd, int*outfd, buf, len)     */
/* v0.58.0: AF_UNIX *named* endpoints — how a Wayland client finds the server. */
#define V64_NR_BIND       15            /* (sockfd, name) -> 0 / -errno      */
#define V64_NR_CONNECT    16            /* (name) -> client fd / -errno      */
/* ---- v0.73: userland framebuffer / input bridge (docs/kernel-abi.md) ----
 * The int 0x80 frame does NOT preserve r10, so these take at most 3 arguments.
 *   17 ioctl(fd, request, arg)       -> 0 / -errno
 *   18 mmap(fd, len, prot)           -> vaddr; fd < 0 means anonymous private
 *   19 poll(struct pollfd*, n, ms)   -> ready count (revents written back)
 *   20 lseek(fd, offset, whence)     -> new offset / -errno
 *   21 fstat(fd, struct stat*)       -> 0 / -errno
 */
#define V64_NR_IOCTL   17
#define V64_NR_MMAP    18
#define V64_NR_POLL    19
#define V64_NR_LSEEK   20
#define V64_NR_FSTAT   21

/* ---- v0.74 (M3): GUI bridge probes for the ring-3 desktop shell ------------
 * The Rust shell moved to user space, but input, the RTC, the Wayland server,
 * the logo/font assets and the display present still live in the kernel.  This
 * is one own-ABI number with subcommands (rdi=cmd, rsi=a1, rdx=a2) rather than
 * a POSIX interface: it is the transitional bridge, and every call is cheap,
 * non-blocking and copies only through validated user pointers. */
#define V64_NR_GUI     22

#define V64_GUI_TIME_NS        1u   /* -> u64 ns (best time source)           */
#define V64_GUI_TICKS          2u   /* -> u64 g_tick_count (~100 Hz)          */
#define V64_GUI_RTC_EPOCH      3u   /* -> u64 epoch seconds                   */
#define V64_GUI_MOUSE_PRESENT  4u   /* -> int                                 */
#define V64_GUI_MOUSE_POLL     5u   /* pump PS/2 mouse                        */
#define V64_GUI_MOUSE_STATE    6u   /* a1=struct{int32 x,y,buttons}           */
#define V64_GUI_MOUSE_CLICK    7u   /* -> packed click, bit63 = present       */
#define V64_GUI_MOUSE_WHEEL    8u   /* -> wheel delta                         */
#define V64_GUI_KBD_MODS       9u   /* -> modifier mask                       */
#define V64_GUI_KBD_POLL       10u  /* -> scancode or negative                */
#define V64_GUI_KBD_DECODE     11u  /* a1=scancode -> decoded char or 0       */
#define V64_GUI_MOUSE_MOVE_TO  12u  /* a1=x a2=y                              */
#define V64_GUI_USB_IDLE       13u  /* pump USB HID controllers               */
#define V64_GUI_VSYNC_WAIT     14u  /* -> 1 edge / 0 timeout / -1 no source   */
#define V64_GUI_VSYNC_HZ100    15u  /* -> vsync Hz * 100                      */
#define V64_GUI_POWER_OFF      16u  /* ACPI S5 (does not return)              */
#define V64_GUI_VGPU_PRESENT   17u  /* virtio-gpu present (no-op otherwise)   */
#define V64_GUI_LOGIN_NAME     18u  /* a1=buf a2=cap -> len                   */
#define V64_GUI_LOGIN_UID      19u  /* -> uid                                 */
#define V64_GUI_WL_PUMP        20u  /* one wl_server desktop pump             */
#define V64_GUI_WL_LATEST_INFO 21u  /* a1=struct v64_gui_wlinfo              */
#define V64_GUI_WL_LATEST_COPY 22u  /* a1=user buffer -> bytes copied        */
#define V64_GUI_WL_COUNT       23u  /* -> retained surface count              */
#define V64_GUI_WL_AT_INFO     24u  /* a1=idx a2=info struct                  */
#define V64_GUI_WL_AT_COPY     25u  /* a1=idx a2=user buffer -> bytes         */
#define V64_GUI_WL_COMMIT_COUNT 26u /* -> commit counter                      */
#define V64_GUI_PUBLISH_WINDOW 27u  /* a1=struct v64_gui_winpub               */
#define V64_GUI_PUBLISH_SWAP   28u  /* a1=presents (guishell swapstat)        */
/* v0.77: desktop terminal (kernel/shell/guiterm.c). The command itself runs in
 * the kernel through the normal console dispatcher; these probes only hand a
 * line in and the captured output back out, through validated user pointers. */
#define V64_GUI_TERM_PROMPT    29u  /* a1=buf a2=cap -> len                   */
#define V64_GUI_TERM_EXEC      30u  /* a1=line (<=160 bytes) -> rc            */
#define V64_GUI_TERM_OUT_COUNT 31u  /* -> captured output line count          */
#define V64_GUI_TERM_OUT_GET   32u  /* a1=idx a2=line buf(160) -> colour      */
#define V64_GUI_TERM_RESET     33u  /* forget the captured output             */
#define V64_GUI_TERM_LINE_MAX  160u

struct v64_gui_wlinfo {
    int32_t  w, h, stride, scale;
    uint32_t serial;
};

struct v64_gui_winpub {
    int32_t valid, x, y, w, h, focused;
};

struct v64_gui_mouse {
    int32_t x, y, buttons;
};

/* Largest retained wl_surface the server can hand back (wl_server.h: 320x200). */
#define V64_GUI_WL_MAX_BYTES (320u * 200u * 4u)

#define V64_PROT_READ   0x1u
#define V64_PROT_WRITE  0x2u
#define V64_MAP_SHARED    0x01u
#define V64_MAP_PRIVATE   0x02u
#define V64_MAP_ANONYMOUS 0x20u

#define V64_WRITE_MAX 1024u

/* Real frame offsets for this stub (see the file header note). The stub pops the
 * GPRs in reverse before iretq, so writing the return value to FRAME_RAX is what
 * the user program sees in rax. */
#define FRAME_RAX 0x70u
#define FRAME_RDI 0x48u
#define FRAME_RSI 0x50u
#define FRAME_RDX 0x60u

static uint64_t frame_get(const struct moos_regs *f, unsigned off)
{
    return *(const uint64_t *)(const void *)((const uint8_t *)f + off);
}

static void frame_set(struct moos_regs *f, unsigned off, uint64_t v)
{
    *(uint64_t *)(void *)((uint8_t *)f + off) = v;
}

static uint32_t g_calls;
static uint32_t g_denied;

uint32_t int80_call_count(void) { return g_calls; }
uint32_t int80_denied_count(void) { return g_denied; }

/* Same CPL=3 pointer rule the syscall layer uses (no-op until ring 3 is armed). */
static int user_ptr_ok(const void *p, uint64_t len)
{
    extern int el0_ptr_ok(uint64_t va, uint64_t len);
    return el0_ptr_ok((uint64_t)(uintptr_t)p, len);
}

#ifdef SUTUREOS_CORE_PROFILE
/* The standalone SutureKernel profile links no GUI bridge, Wayland server,
 * Rust GUI or vsync module.  Keep the ABI number reserved (returns -ENOSYS)
 * so a later distribution can add the probe module without renumbering. */
static uint64_t gui_probe(uint64_t cmd, uint64_t a1, uint64_t a2)
{
    (void)cmd;
    (void)a1;
    (void)a2;
    return (uint64_t)(int64_t)-38;  /* -ENOSYS */
}
#else
static uint64_t gui_probe(uint64_t cmd, uint64_t a1, uint64_t a2)
{
    switch (cmd) {
    case V64_GUI_TIME_NS: {
        extern uint64_t time_source_now_ns(void);
        return time_source_now_ns();
    }
    case V64_GUI_TICKS: {
        extern volatile uint64_t g_tick_count;
        return g_tick_count;
    }
    case V64_GUI_RTC_EPOCH: {
        extern uint64_t rtc_now_epoch(void);
        return rtc_now_epoch();
    }
    case V64_GUI_MOUSE_PRESENT: {
        extern int mbos_mouse_present(void);
        return (uint64_t)(int64_t)mbos_mouse_present();
    }
    case V64_GUI_MOUSE_POLL: {
        extern void mbos_mouse_poll(void);
        mbos_mouse_poll();
        return 0;
    }
    case V64_GUI_MOUSE_STATE: {
        extern int mbos_mouse_x(void), mbos_mouse_y(void), mbos_mouse_buttons(void);
        struct v64_gui_mouse st;
        if (a1 == 0 || !user_ptr_ok((const void *)(uintptr_t)a1, sizeof st))
            return (uint64_t)-14;
        st.x = mbos_mouse_x();
        st.y = mbos_mouse_y();
        st.buttons = mbos_mouse_buttons();
        memcpy((void *)(uintptr_t)a1, &st, sizeof st);
        return 0;
    }
    case V64_GUI_MOUSE_CLICK: {
        extern int mbos_mouse_take_click(int *, int *, int *);
        int cx = -1, cy = -1, cb = 0;
        if (!mbos_mouse_take_click(&cx, &cy, &cb)) return 0;
        return (1ull << 63) | ((uint64_t)(uint32_t)cx) |
               ((uint64_t)(uint32_t)cy << 16) | ((uint64_t)(uint32_t)cb << 32);
    }
    case V64_GUI_MOUSE_WHEEL: {
        extern int mbos_mouse_take_wheel(void);
        return (uint64_t)(int64_t)mbos_mouse_take_wheel();
    }
    case V64_GUI_KBD_MODS: {
        extern uint32_t mbos_kbd_mod_state(void);
        return (uint64_t)mbos_kbd_mod_state();
    }
    case V64_GUI_KBD_POLL: {
        extern int mbos_kbd_poll(void);
        return (uint64_t)(int64_t)mbos_kbd_poll();
    }
    case V64_GUI_KBD_DECODE: {
        extern int mbos_kbd_decode(unsigned char scancode);
        return (uint64_t)(int64_t)mbos_kbd_decode((unsigned char)a1);
    }
    case V64_GUI_MOUSE_MOVE_TO: {
        extern void mbos_mouse_move_to(int x, int y);
        mbos_mouse_move_to((int)a1, (int)a2);
        return 0;
    }
    case V64_GUI_USB_IDLE: {
        extern void slint_gui_usb_input_idle(void);
        slint_gui_usb_input_idle();
        return 0;
    }
    case V64_GUI_VSYNC_WAIT: {
        extern int vsync_present(void);
        return (uint64_t)(int64_t)vsync_present();
    }
    case V64_GUI_VSYNC_HZ100: {
        extern int vsync_hz100(void);
        return (uint64_t)(int64_t)vsync_hz100();
    }
    case V64_GUI_POWER_OFF: {
        extern void suture_power_off(void);
        suture_power_off();
        return 0;
    }
    case V64_GUI_VGPU_PRESENT: {
        extern void virtio_gpu_fb_present(void);
        virtio_gpu_fb_present();
        return 0;
    }
    case V64_GUI_LOGIN_NAME: {
        extern const char *login_current_user(void);
        const char *u = login_current_user();
        uint64_t n;
        if (a1 == 0 || a2 == 0 || !user_ptr_ok((const void *)(uintptr_t)a1, a2))
            return (uint64_t)-14;
        if (u == NULL) u = "";
        n = strlen(u);
        if (n + 1 > a2) n = a2 - 1;
        memcpy((void *)(uintptr_t)a1, u, (size_t)n);
        ((char *)(uintptr_t)a1)[n] = '\0';
        return n;
    }
    case V64_GUI_LOGIN_UID: {
        extern uint32_t login_current_uid(void);
        return (uint64_t)login_current_uid();
    }
    case V64_GUI_WL_PUMP: {
        extern void wl_server_desktop_pump(void);
        wl_server_desktop_pump();
        return 0;
    }
    case V64_GUI_WL_LATEST_INFO: {
        extern int wl_server_latest_surface(int *w, int *h, int *stride,
                                            const uint8_t **px);
        struct v64_gui_wlinfo inf;
        int w = 0, h = 0, stride = 0;
        const uint8_t *px = NULL;
        if (a1 == 0 || !user_ptr_ok((const void *)(uintptr_t)a1, sizeof inf))
            return (uint64_t)-14;
        if (!wl_server_latest_surface(&w, &h, &stride, &px)) return 0;
        inf.w = w;
        inf.h = h;
        inf.stride = stride;
        inf.scale = 1;
        inf.serial = 0;
        memcpy((void *)(uintptr_t)a1, &inf, sizeof inf);
        return 1;
    }
    case V64_GUI_WL_LATEST_COPY: {
        extern int wl_server_latest_surface(int *w, int *h, int *stride,
                                            const uint8_t **px);
        int w = 0, h = 0, stride = 0;
        const uint8_t *px = NULL;
        uint32_t bytes;
        if (!wl_server_latest_surface(&w, &h, &stride, &px) || px == NULL) return 0;
        if (w <= 0 || h <= 0 || stride <= 0) return 0;
        bytes = (uint32_t)stride * (uint32_t)h;
        if (bytes == 0 || bytes > V64_GUI_WL_MAX_BYTES) return 0;
        if (a1 == 0 || !user_ptr_ok((const void *)(uintptr_t)a1, bytes))
            return (uint64_t)-14;
        memcpy((void *)(uintptr_t)a1, px, bytes);
        return bytes;
    }
    case V64_GUI_WL_COUNT: {
        extern int wl_server_surface_count(void);
        return (uint64_t)(int64_t)wl_server_surface_count();
    }
    case V64_GUI_WL_AT_INFO: {
        extern int wl_server_surface_at(int idx, int *w, int *h, int *stride,
                                        int *scale, uint32_t *serial,
                                        const uint8_t **px);
        struct v64_gui_wlinfo inf;
        int w = 0, h = 0, stride = 0, scale = 1;
        uint32_t serial = 0;
        const uint8_t *px = NULL;
        if (a2 == 0 || !user_ptr_ok((const void *)(uintptr_t)a2, sizeof inf))
            return (uint64_t)-14;
        if (!wl_server_surface_at((int)a1, &w, &h, &stride, &scale, &serial, &px))
            return 0;
        inf.w = w;
        inf.h = h;
        inf.stride = stride;
        inf.scale = scale;
        inf.serial = serial;
        memcpy((void *)(uintptr_t)a2, &inf, sizeof inf);
        return 1;
    }
    case V64_GUI_WL_AT_COPY: {
        extern int wl_server_surface_at(int idx, int *w, int *h, int *stride,
                                        int *scale, uint32_t *serial,
                                        const uint8_t **px);
        int w = 0, h = 0, stride = 0, scale = 1;
        uint32_t serial = 0;
        const uint8_t *px = NULL;
        uint32_t bytes;
        if (!wl_server_surface_at((int)a1, &w, &h, &stride, &scale, &serial, &px) ||
            px == NULL)
            return 0;
        if (w <= 0 || h <= 0 || stride <= 0) return 0;
        bytes = (uint32_t)stride * (uint32_t)h;
        if (bytes == 0 || bytes > V64_GUI_WL_MAX_BYTES) return 0;
        if (a2 == 0 || !user_ptr_ok((const void *)(uintptr_t)a2, bytes))
            return (uint64_t)-14;
        memcpy((void *)(uintptr_t)a2, px, bytes);
        return bytes;
    }
    case V64_GUI_WL_COMMIT_COUNT: {
        extern uint32_t wl_server_commit_count(void);
        return (uint64_t)wl_server_commit_count();
    }
    case V64_GUI_PUBLISH_WINDOW: {
        extern void wl_server_set_user_window(int valid, int x, int y, int w,
                                              int h, int focused);
        struct v64_gui_winpub wp;
        if (a1 == 0 || !user_ptr_ok((const void *)(uintptr_t)a1, sizeof wp))
            return (uint64_t)-14;
        memcpy(&wp, (const void *)(uintptr_t)a1, sizeof wp);
        wl_server_set_user_window(wp.valid, wp.x, wp.y, wp.w, wp.h, wp.focused);
        return 0;
    }
    case V64_GUI_PUBLISH_SWAP: {
        extern void slint_gui_publish_swap(uint32_t presents);
        slint_gui_publish_swap((uint32_t)a1);
        return 0;
    }
    case V64_GUI_TERM_PROMPT: {
        extern int gui_term_prompt(char *out, int cap);
        if (a1 == 0 || a2 == 0 || !user_ptr_ok((const void *)(uintptr_t)a1, a2))
            return (uint64_t)-14;
        if (a2 > 255) a2 = 255;
        return (uint64_t)(int64_t)gui_term_prompt((char *)(uintptr_t)a1, (int)a2);
    }
    case V64_GUI_TERM_EXEC: {
        extern int gui_term_run(const char *line);
        char line[V64_GUI_TERM_LINE_MAX];
        if (a1 == 0 || !user_ptr_ok((const void *)(uintptr_t)a1,
                                    V64_GUI_TERM_LINE_MAX))
            return (uint64_t)-14;
        memcpy(line, (const void *)(uintptr_t)a1, V64_GUI_TERM_LINE_MAX);
        line[V64_GUI_TERM_LINE_MAX - 1] = '\0';
        return (uint64_t)(int64_t)gui_term_run(line);
    }
    case V64_GUI_TERM_OUT_COUNT: {
        extern int gui_term_out_count(void);
        return (uint64_t)(int64_t)gui_term_out_count();
    }
    case V64_GUI_TERM_OUT_GET: {
        extern int gui_term_out_get(int idx, char *out, int cap);
        int color;
        if (a2 == 0 || !user_ptr_ok((const void *)(uintptr_t)a2,
                                    V64_GUI_TERM_LINE_MAX))
            return (uint64_t)-14;
        color = gui_term_out_get((int)a1, (char *)(uintptr_t)a2,
                                 (int)V64_GUI_TERM_LINE_MAX);
        return (uint64_t)(int64_t)color;
    }
    case V64_GUI_TERM_RESET: {
        extern void gui_term_reset(void);
        gui_term_reset();
        return 0;
    }
    default:
        return (uint64_t)-22;
    }
}
#endif

static void int80_handler(struct moos_regs *f)
{
    const uint64_t nr = frame_get(f, FRAME_RAX);
    uint64_t ret;

    g_calls++;
    /* Mark that we are on the shared static IRQ stack: syscall paths that could
     * sleep (AF_UNIX read) must degrade to -EAGAIN instead of blocking. */
    {
        extern void sys_set_int80_depth(int);
        sys_set_int80_depth(1);
    }

    switch (nr) {
    case V64_NR_WRITE: {
        const uint64_t fd = frame_get(f, FRAME_RDI), buf = frame_get(f, FRAME_RSI),
                      len = frame_get(f, FRAME_RDX);
        if (len > V64_WRITE_MAX) { ret = (uint64_t)-1; break; }
        if (!user_ptr_ok((const void *)(uintptr_t)buf, len)) { ret = (uint64_t)-3; break; }
        ret = syscall_invoke(LX_WRITE, fd, buf, len, 0, 0, 0);
        break;
    }
    case V64_NR_READ: {
        const uint64_t fd = frame_get(f, FRAME_RDI), buf = frame_get(f, FRAME_RSI),
                      len = frame_get(f, FRAME_RDX);
        if (!user_ptr_ok((const void *)(uintptr_t)buf, len)) { ret = (uint64_t)-3; break; }
        if (fd == 0) {
            /* fd 0 = console: this is what lets a ring-3 shell read commands */
            extern int user_console_read(char *out, unsigned n);
            ret = (uint64_t)(int64_t)user_console_read((char *)(uintptr_t)buf,
                                                       (unsigned)len);
            break;
        }
        ret = syscall_invoke(LX_READ, fd, buf, len, 0, 0, 0);
        break;
    }
    case V64_NR_OPEN: {
        const uint64_t path = frame_get(f, FRAME_RDI);
        if (!user_ptr_ok((const void *)0, 0) || path == 0) { ret = (uint64_t)-3; break; }
        ret = syscall_invoke(LX_OPEN, path, 0 /* O_RDONLY */, 0, 0, 0, 0);
        break;
    }
    case V64_NR_CLOSE:
        ret = syscall_invoke(LX_CLOSE, frame_get(f, FRAME_RDI), 0, 0, 0, 0, 0);
        break;
    case V64_NR_GETPID:
        ret = syscall_invoke(LX_GETPID, 0, 0, 0, 0, 0, 0);
        break;
    case V64_NR_TICKS:
        ret = syscall_invoke(SYS_TIME, 0, 0, 0, 0, 0, 0);   /* epoch seconds */
        break;
    case V64_NR_SLEEP_MS: {
        const uint64_t ms = frame_get(f, FRAME_RDI);
        if (ms == 0) { ret = 0; break; }
        /* No timer wheel yet: bounded busy wait, the same way nanosleep works. */
        {
            extern uint64_t rtc_uptime_seconds(void);
            const uint64_t start = rtc_uptime_seconds();
            const uint64_t want = (ms + 999u) / 1000u;
            while ((rtc_uptime_seconds() - start) < want) {
                for (volatile int spin = 0; spin < 20000; spin++) {
                    __asm__ volatile("pause");
                }
            }
        }
        ret = 0;
        break;
    }
    case V64_NR_EXEC: {
        const uint64_t path = frame_get(f, FRAME_RDI);
        extern int user_exec_from_frame(const char *path, void *frame);
        ret = (uint64_t)(int64_t)user_exec_from_frame((const char *)(uintptr_t)path, f);
        break;
    }
    case V64_NR_BIND:
    {
        /* Named endpoint: wl_sock.c keeps the name table, wl_server.c the protocol.
         * A ring-3 caller can create socketpairs (number 10) and bind a name, and
         * connect() finds the compositor's endpoint by name. */
        extern int wl_named_bind(int fd, const char *name);
        const int sock = (int)frame_get(f, FRAME_RDI);
        const uint64_t namep = frame_get(f, FRAME_RSI);
        if (namep == 0 || !user_ptr_ok((const void *)(uintptr_t)namep, 2)) {
            ret = (uint64_t)-14;            /* -EFAULT */
            break;
        }
        ret = (uint64_t)(int64_t)wl_named_bind(sock,
                                               (const char *)(uintptr_t)namep);
        break;
    }
    case V64_NR_CONNECT:
    {
        extern int wl_named_connect(const char *name);
        const uint64_t namep = frame_get(f, FRAME_RDI);
        if (namep == 0 || !user_ptr_ok((const void *)(uintptr_t)namep, 2)) {
            ret = (uint64_t)-14;
            break;
        }
        ret = (uint64_t)(int64_t)wl_named_connect((const char *)(uintptr_t)namep);
        break;
    }
    /* ---- v0.73: userland framebuffer / input bridge ---------------------- */
    case V64_NR_IOCTL: {
        ret = syscall_invoke(SYS_IOCTL, frame_get(f, FRAME_RDI),
                             frame_get(f, FRAME_RSI), frame_get(f, FRAME_RDX),
                             0, 0, 0);
        break;
    }
    case V64_NR_MMAP: {
        /* (fd, len, prot): fd<0 asks for anonymous private memory. */
        const int64_t fd = (int64_t)(int32_t)frame_get(f, FRAME_RDI);
        const uint64_t len = frame_get(f, FRAME_RSI);
        const uint64_t prot = frame_get(f, FRAME_RDX) &
                              (V64_PROT_READ | V64_PROT_WRITE);
        if (fd < 0)
            ret = syscall_invoke(SYS_MMAP, 0, len, prot,
                                 V64_MAP_PRIVATE | V64_MAP_ANONYMOUS, 0, 0);
        else
            ret = syscall_invoke(SYS_MMAP, 0, len, prot, V64_MAP_SHARED,
                                 (uint64_t)fd, 0);
        break;
    }
    case V64_NR_POLL:
        ret = syscall_invoke(SYS_POLL, frame_get(f, FRAME_RDI),
                             frame_get(f, FRAME_RSI), frame_get(f, FRAME_RDX),
                             0, 0, 0);
        break;
    case V64_NR_LSEEK:
        ret = syscall_invoke(SYS_LSEEK, frame_get(f, FRAME_RDI),
                             frame_get(f, FRAME_RSI), frame_get(f, FRAME_RDX),
                             0, 0, 0);
        break;
    case V64_NR_FSTAT:
        ret = syscall_invoke(SYS_FSTAT, frame_get(f, FRAME_RDI),
                             frame_get(f, FRAME_RSI), 0, 0, 0, 0);
        break;
    case V64_NR_GUI:
        ret = gui_probe(frame_get(f, FRAME_RDI), frame_get(f, FRAME_RSI),
                        frame_get(f, FRAME_RDX));
        break;

    case V64_NR_EXIT:
        /* Leave the iretq frame behind and resume the kernel launcher. */
        if (ring3_active()) {
            /* v0.73: this path never reaches the epilogue below, so clear the
             * int80-depth marker here - otherwise it stays 1 forever and every
             * later blocking read degrades to -EAGAIN (run blk never slept). */
            sys_set_int80_depth(0);
            ring3_exit_user(frame_get(f, FRAME_RDI));   /* does not return */
        }
        ret = 0;
        break;
    case V64_NR_SOCKETPAIR:
    {
        extern int unix_socketpair(int fds[2]);
        int fds[2];
        const uint64_t out = frame_get(f, FRAME_RDI);
        if (out == 0) { ret = (uint64_t)-22; break; }
        if (unix_socketpair(fds) != 0) { ret = (uint64_t)-24; break; }
        memcpy((void *)(uintptr_t)out, fds, sizeof fds);
        ret = 0;
        break;
    }
    case V64_NR_MEMFD:
    {
        extern int memfd_create_obj(void);
        extern int memfd_resize(int fd, uint64_t bytes);
        const uint64_t size = frame_get(f, FRAME_RDI);
        int fd = memfd_create_obj();
        if (fd < 0) { ret = (uint64_t)-24; break; }
        if (memfd_resize(fd, size ? size : 4096) != 0) { ret = (uint64_t)-12; break; }
        ret = (uint64_t)(int64_t)fd;
        break;
    }
    case V64_NR_MAP_SHARED:
    {
        extern int memfd_is_fd(int fd);
        extern int memfd_map(uint64_t vaddr, int fd, uint64_t len, int writable);
        extern uint64_t sys_mmap(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
        const int fd = (int)frame_get(f, FRAME_RDI);
        const uint64_t len = frame_get(f, FRAME_RSI);
        if (!memfd_is_fd(fd) || len == 0) { ret = (uint64_t)-22; break; }
        /* 0x01 = MAP_SHARED, 0x02 = PROT_WRITE, addr 0 -> kernel picks */
        ret = sys_mmap(0, len, 0x2, 0x1, (uint64_t)fd, 0);
        break;
    }
    case V64_NR_SEND_FD:
    {
        extern int unix_write_fd(int fd, const void *buf, uint32_t len);
        extern int unix_send_fds(int fd, const int *fds, int n);
        /* The stub only carries rdi/rsi/rdx, so the length travels packed in the
         * second argument: (len << 16) | fd. Documented as probe ABI. */
        const int sock = (int)frame_get(f, FRAME_RDI);
        const uint64_t packed = frame_get(f, FRAME_RSI);
        const int pass = (int)(packed & 0xFFFFu);
        const uint32_t len = (uint32_t)(packed >> 16);
        const uint64_t buf = frame_get(f, FRAME_RDX);
        int w;
        if (len == 0 || len > 4096 || buf == 0) { ret = (uint64_t)-22; break; }
        w = unix_write_fd(sock, (const void *)(uintptr_t)buf, len);
        if (w < 0) { ret = (uint64_t)(int64_t)w; break; }
        if (unix_send_fds(sock, &pass, 1) != 0) { ret = (uint64_t)-22; break; }
        ret = (uint64_t)(int64_t)w;
        break;
    }
    case V64_NR_RECV_FD:
    {
        extern int unix_read_fd(int fd, void *buf, uint32_t len);
        extern int unix_recv_fds(int fd, int *out, int max);
        const int sock = (int)frame_get(f, FRAME_RDI);
        const uint64_t outfd = frame_get(f, FRAME_RSI);
        const uint64_t buf = frame_get(f, FRAME_RDX);
        int r;
        if (buf == 0) { ret = (uint64_t)-22; break; }
        r = unix_read_fd(sock, (void *)(uintptr_t)buf, 4096u);
        if (r < 0) { ret = (uint64_t)(int64_t)r; break; }
        {
            int fd = -1;
            if (unix_recv_fds(sock, &fd, 1) != 1) { ret = (uint64_t)-11; break; }
            if (outfd) memcpy((void *)(uintptr_t)outfd, &fd, sizeof fd);
        }
        ret = (uint64_t)(int64_t)r;
        break;
    }
    default:
        g_denied++;
        ret = (uint64_t)-38;                /* -ENOSYS */
        break;
    }

    {
        extern void sys_set_int80_depth(int);
        sys_set_int80_depth(0);
    }
    frame_set(f, FRAME_RAX, ret);
}

int int80_init(void)
{
    extern void moos_irq_register(int vec, moos_irq_fn fn);
    moos_irq_register(0x80, int80_handler);
    return 0;
}

/* Acceptance: the gate is installed, and every number the ported libc uses has a
 * real implementation (no -ENOSYS for 1..8). */
int int80_selftest(void)
{
    uint32_t ok = 0, total = 0;

    total++;
    if (int80_call_count() > 0) ok++;
    console_printf("int80 selftest: the ported libc made calls (n=%u) ... %s\n",
                   (int64_t)g_calls, (int80_call_count() > 0) ? "PASS" : "FAIL");

    total++;
    {
        const int clean = (g_denied == 0);
        if (clean) ok++;
        console_printf("int80 selftest: no -ENOSYS from the libc (denied=%u) ... %s\n",
                       (int64_t)g_denied, clean ? "PASS" : "FAIL");
    }

    console_printf("int80 selftest: RESULT %s (%u/%u)\n",
                   (ok == total) ? "PASS" : "FAIL", (int64_t)ok, (int64_t)total);
    return (ok == total) ? 0 : 1;
}
