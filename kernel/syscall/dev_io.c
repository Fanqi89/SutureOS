/* SutureOS W3: /dev/* front-door implementation (strong definitions for
 * kernel/syscall/dev_io.h; the weak fallbacks live in dev_io_stub.c and are
 * overridden here at link time).
 *
 * Owned by W3 (docs/kernel-userland-split.md §5).  The generic syscall paths on
 * main already call these hooks:
 *   sys_open   -> dev_io_path_is_device() / dev_io_open()
 *   sys_read   -> dev_io_is_fd() / dev_io_read()
 *   sys_write  -> dev_io_is_fd() / dev_io_write()
 *   sys_close  -> dev_io_is_fd() / dev_io_close()
 *   sys_ioctl  -> dev_io_is_fd() / dev_io_ioctl()   (r != 0 -> -r)
 *   sys_poll   -> dev_io_is_fd() / dev_io_poll()
 *   sys_mmap   -> dev_io_is_fd() / dev_io_mmap()    (0 -> memfd path)
 *
 * Descriptor space: 400 + slot, slot < DEV_FD_MAX - DEV_FD_BASE (100 slots).
 *
 * Input delivery is READ-ONLY against the drivers: dev_io polls the 8042
 * through mbos_kbd_poll()/mbos_mouse_poll() (which forward aux bytes to the
 * mouse decoder), turns the bytes into evdev events and samples the pointer
 * position/buttons.  mb_kbd.c and mb_mouse.c are untouched, so the shell/GUI
 * PS/2 semantics (and the frozen input gates) cannot change.
 */
#include "dev_io.h"

/* kernel/term/term.c: 0 = stop drawing the terminal into the framebuffer.
 * The ring-0 GUI and wl_view both use it before taking the screen over. */
extern void console_screen_enable(int on);

#include <stitch/console.h>
#include <stitch/string.h>

#include "fbdev.h"
#include "evdev.h"
#include "mb_kbd.h"
#include "mb_mouse.h"
#include "el0_validate.h"
#include "../ipc/unix_socket.h"   /* UNIX_POLLIN / UNIX_POLLOUT */

extern volatile uint64_t g_tick_count;

#define DEV_SLOTS (DEV_FD_MAX - DEV_FD_BASE)

#define EBADF_  9
#define EAGAIN_ 11
#define EFAULT_ 14
#define EBUSY_  16
#define ENODEV_ 19
#define EINVAL_ 22
#define ENOSYS_ 38
#define ENOTTY_ 25
#define ENOMEM_ 12

#define DEV_KIND_NONE  0
#define DEV_KIND_FB    1
#define DEV_KIND_EVDEV 2

/* A blocking read without a scheduler sleeper polls the hardware for this long
 * per call and then returns -EAGAIN (honest degradation, see dev_io.h). */
#define DEV_POLL_MS 120u

struct dev_handle {
    int used;
    int kind;
    int opener;                  /* evdev opener index */
    int nonblock;
    uint64_t flags;
};

static struct dev_handle g_devs[DEV_SLOTS];
static dev_io_sleep_fn g_sleep_fn;
static int g_inited;
static int g_no_sleeper_logged;
static int g_open_count;

/* Pointer sampler state for REL_X/REL_Y/BTN events. */
static int g_last_x;
static int g_last_y;
static int g_last_buttons;
static int g_sampler_started;

/* ===================== helpers =========================================== */
static struct dev_handle *dev_lookup(int fd)
{
    if (fd < DEV_FD_BASE || fd >= DEV_FD_MAX) return NULL;
    if (!g_devs[fd - DEV_FD_BASE].used) return NULL;
    return &g_devs[fd - DEV_FD_BASE];
}

int dev_io_is_fd(int fd)
{
    return dev_lookup(fd) != NULL;
}

static int dev_alloc(int kind)
{
    int i;

    for (i = 0; i < DEV_SLOTS; i++) {
        if (!g_devs[i].used) {
            memset(&g_devs[i], 0, sizeof(g_devs[i]));
            g_devs[i].used = 1;
            g_devs[i].kind = kind;
            g_devs[i].opener = -1;
            return DEV_FD_BASE + i;
        }
    }
    return -ENOMEM_;
}

static void dev_free(struct dev_handle *d)
{
    if (d->kind == DEV_KIND_EVDEV && d->opener >= 0) evdev_release(d->opener);
    memset(d, 0, sizeof(*d));
    d->opener = -1;
}

/* ===================== init ============================================== */
void dev_io_init(void)
{
    int i;

    memset(g_devs, 0, sizeof(g_devs));
    for (i = 0; i < DEV_SLOTS; i++) g_devs[i].opener = -1;
    g_open_count = 0;
    g_sampler_started = 0;
    g_inited = 1;

    evdev_init();

    /* Deliberately silent: the boot presentation is frozen (docs §7).  Evidence
     * is the per-open / per-mmap log lines below. */
}

/* Lazy init: kmain calls dev_io_init() (Lead wires it), but every front door
 * also self-initialises so the module works even if that line is missing. */
static void dev_ensure_init(void)
{
    if (!g_inited) dev_io_init();
}

void dev_io_set_sleep_fn(dev_io_sleep_fn fn)
{
    g_sleep_fn = fn;
}

/* ===================== path / open / close =============================== */
int dev_io_path_is_device(const char *path)
{
    if (path == NULL) return 0;
    return strcmp(path, "/dev/fb0") == 0 ||
           strcmp(path, "/dev/input/event0") == 0 ||
           strcmp(path, "/dev/input/mice") == 0;
}

int dev_io_open(const char *path, uint64_t flags)
{
    int fd;

    dev_ensure_init();
    if (path == NULL) return -EINVAL_;

    if (strcmp(path, "/dev/fb0") == 0) {
        const int rc = fbdev_open();
        if (rc != 0) {
            console_printf("[dev] open(\"/dev/fb0\") refused: %s\n",
                           (rc == -EBUSY_) ? "already held (-EBUSY)"
                                           : "no framebuffer (-ENODEV)");
            return rc;
        }
        fd = dev_alloc(DEV_KIND_FB);
        if (fd < 0) {
            (void)fbdev_close();
            return fd;
        }
        {
            struct dev_handle *d = dev_lookup(fd);
            d->flags = flags;
            d->nonblock = (flags & 0x800u) != 0;      /* O_NONBLOCK */
            g_open_count++;
            /* The screen now belongs to user space: stop the kernel terminal
             * from painting over it (serial output keeps working). */
            console_screen_enable(0);
            console_printf("[dev] /dev/fb0 opened fd=%d mode=%s (single holder, console handed to user space)\n",
                           (int64_t)fd, fbdev_mode_text(),
                           d->nonblock ? "O_NONBLOCK" : "blocking");
        }
        return fd;
    }

    if (strcmp(path, "/dev/input/event0") == 0 ||
        strcmp(path, "/dev/input/mice") == 0) {
        const int h = evdev_acquire();
        if (h < 0) {
            console_printf("[dev] open(\"%s\") refused: no free opener\n", path);
            return h;
        }
        fd = dev_alloc(DEV_KIND_EVDEV);
        if (fd < 0) {
            evdev_release(h);
            return fd;
        }
        {
            struct dev_handle *d = dev_lookup(fd);
            d->opener = h;
            d->flags = flags;
            d->nonblock = (flags & 0x800u) != 0;
            g_open_count++;
            /* Baseline for the pointer sampler: only motion AFTER this open is
             * reported (an opener must not inherit the boot cursor position as
             * a huge REL jump). */
            if (!g_sampler_started) {
                g_last_x = mbos_mouse_x();
                g_last_y = mbos_mouse_y();
                g_last_buttons = mbos_mouse_buttons();
                g_sampler_started = 1;
            }
            console_printf("[dev] %s opened fd=%d opener=%d%s\n",
                           path, (int64_t)fd, (int64_t)h,
                           d->nonblock ? " (O_NONBLOCK)" : " (blocking)");
        }
        return fd;
    }

    return -ENODEV_;
}

int dev_io_close(int fd)
{
    struct dev_handle *d = dev_lookup(fd);

    if (d == NULL) return -EBADF_;
    if (d->kind == DEV_KIND_FB) {
        (void)fbdev_close();
        console_screen_enable(1);              /* hand the screen back to the terminal */
        console_printf("[dev] /dev/fb0 closed (fd=%d), console restored\n", (int64_t)fd);
    } else if (d->kind == DEV_KIND_EVDEV) {
        console_printf("[dev] /dev/input/event0 closed (fd=%d opener=%d)\n",
                       (int64_t)fd, (int64_t)d->opener);
    }
    dev_free(d);
    return 0;
}

/* ===================== input pump (read-only on the drivers) ============= */
static void dev_pump_inputs(void)
{
    int guard = 0;
    int sc;

    /* mbos_kbd_poll() drains the shared 8042 buffer and forwards aux (mouse)
     * bytes to the mouse decoder, so this one loop feeds both devices. */
    while ((sc = mbos_kbd_poll()) >= 0 && guard++ < 64) {
        /* Every byte taken from the 8042 MUST also go through the decoder:
         * mbos_kbd_decode() publishes it to the wl_keyboard mirror that
         * kernel/ipc/wl_server.c drains with mbos_kbd_mirror_pop().  Without
         * this the dev pump would silently swallow key events whenever a ring-3
         * program reads /dev/input/event0 (e.g. the M2 desktop), and the
         * Wayland server would see an empty keyboard stream.  The decoded
         * character is discarded on purpose: this pump is not a console. */
        (void)mbos_kbd_decode((uint8_t)sc);
        evdev_push_scancode((uint8_t)sc);
    }
    mbos_mouse_poll();

    if (g_sampler_started) {
        const int x = mbos_mouse_x();
        const int y = mbos_mouse_y();
        const int b = mbos_mouse_buttons();

        if (x != g_last_x || y != g_last_y || b != g_last_buttons) {
            evdev_push_mouse(x - g_last_x, y - g_last_y, b, 0);
            g_last_x = x;
            g_last_y = y;
            g_last_buttons = b;
        }
    }
}

/* ===================== read / write ===================================== */
static int dev_read_events(struct dev_handle *d, void *buf, uint64_t len)
{
    struct evdev_input_event events[16];
    const int max = (int)(len / sizeof(struct evdev_input_event));
    int got;

    if (len < sizeof(struct evdev_input_event)) return -EINVAL_;
    got = evdev_read(d->opener, events, (max > 16) ? 16 : max);
    if (got < 0) return got;
    memcpy(buf, events, (size_t)got * sizeof(struct evdev_input_event));
    return got * (int)sizeof(struct evdev_input_event);
}

int dev_io_read(int fd, void *buf, uint64_t len)
{
    struct dev_handle *d = dev_lookup(fd);

    if (d == NULL) return -EBADF_;
    if (!buf || len == 0) return -EINVAL_;
    if (!el0_ptr_ok((uint64_t)(uintptr_t)buf, len)) return -EFAULT_;

    if (d->kind == DEV_KIND_FB) {
        /* The framebuffer's data path is mmap; a positional read() has no
         * meaningful semantics in this driver, so say so instead of returning
         * garbage pixels. */
        return -ENOSYS_;
    }

    for (;;) {
        const uint64_t t0 = g_tick_count;
        int n;

        dev_pump_inputs();
        n = dev_read_events(d, buf, len);
        if (n != 0) return n;                 /* >0 events or a hard error */
        if (d->nonblock) return -EAGAIN_;

        if (g_sleep_fn != NULL) {
            const int r = g_sleep_fn(fd, (int)DEV_POLL_MS);
            if (r < 0) return r;              /* -EINTR */
            continue;                         /* re-check: readable now? */
        }

        /* No scheduler sleeper yet (W2): poll the hardware for a bounded time
         * and then report -EAGAIN.  This is degraded polling, not a real block,
         * and it is logged once so nobody can mistake it for one. */
        if (!g_no_sleeper_logged) {
            g_no_sleeper_logged = 1;
            console_printf("[dev] no scheduler sleeper installed: event0 read() "
                           "falls back to %u ms polling (W2)\n",
                           (uint64_t)DEV_POLL_MS);
        }
        {
            uint32_t spins = 0;
            while ((g_tick_count - t0) < (uint64_t)(DEV_POLL_MS / 10u) &&
                   spins++ < 200000u) {
                dev_pump_inputs();
                n = dev_read_events(d, buf, len);
                if (n != 0) return n;
            }
        }
        return -EAGAIN_;
    }
}

int dev_io_write(int fd, const void *buf, uint64_t len)
{
    struct dev_handle *d = dev_lookup(fd);

    if (d == NULL) return -EBADF_;
    if (d->kind == DEV_KIND_FB) return fbdev_write(buf, len);
    return -EINVAL_;                    /* evdev has no output direction */
}

/* ===================== ioctl ============================================ */
int dev_io_ioctl(int fd, uint64_t request, uint64_t arg)
{
    struct dev_handle *d = dev_lookup(fd);

    if (d == NULL) return -ENOTTY_;
    if (d->kind == DEV_KIND_FB) return fbdev_ioctl(request, arg);
    return evdev_ioctl(request, arg);
}

/* ===================== mmap ============================================= */
int64_t dev_io_mmap(int fd, uint64_t addr, uint64_t len, uint64_t prot,
                    uint64_t flags, uint64_t offset)
{
    struct dev_handle *d = dev_lookup(fd);
    uint64_t va = 0;
    int rc;

    if (d == NULL) return 0;             /* not ours: 0 -> caller's memfd path */
    if (d->kind != DEV_KIND_FB) return 0;  /* evdev is not mmap-able */
    rc = fbdev_mmap(addr, len, prot, flags, offset, &va);
    if (rc != 0) return rc;
    console_printf("[dev] /dev/fb0 mmap -> 0x%x len=%u (PWT|PCD, uncached)\n",
                   va, len);
    return (int64_t)va;
}

/* ===================== poll ============================================= */
int dev_io_poll(int fd, uint16_t events)
{
    struct dev_handle *d = dev_lookup(fd);

    (void)events;
    if (d == NULL) return 0;
    if (d->kind == DEV_KIND_FB) return UNIX_POLLOUT;
    /* poll() MUST drain the 8042 first: events are produced by dev_pump_inputs()
     * (read() calls it too), so without this a user program that only polls
     * never sees a keystroke or a mouse move - the ring-3 desktop's cursor
     * stayed frozen at 512,384 until this was fixed. */
    dev_pump_inputs();
    return evdev_poll(d->opener) ? UNIX_POLLIN : 0;
}
