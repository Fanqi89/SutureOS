/* SutureOS W3: /dev/input/event0 — the evdev subset from
 * docs/kernel-userland-split.md §4.3.
 *
 *   struct input_event = 24 bytes: u64 sec, u64 usec, u16 type, u16 code, u32 value
 *   EV_SYN 0 / SYN_REPORT 0     end of one event packet
 *   EV_KEY 1 / Linux KEY_*      PS/2 set-1 scancode -> Linux keycode table
 *   EV_REL 2 / REL_X 0, REL_Y 1, REL_WHEEL 8
 *
 *   read            integer number of events; per-opener cursor; O_NONBLOCK
 *                   gives -EAGAIN when empty, blocking waits (dev_io owns the
 *                   wait/timeout policy so W2 can plug a real wait queue in)
 *   ioctl           EVIOCGVERSION / EVIOCGNAME(len) / EVIOCGID
 *   poll            POLLIN when this opener has events
 *
 * The PS/2 scancode stream comes from kernel/drivers/mb_kbd.c through a raw
 * sink that does NOT change what mbos_kbd_poll() returns (GUI and shell keep
 * seeing exactly the same scancodes); the pointer comes from mb_mouse.c through
 * an event sink on the 3/4-byte packet decoder.
 *
 * The keycode table is the classic Linux atkbd set-1 map (public ABI, no code
 * copied from any kernel).
 */
#ifndef SUTUREOS_EVDEV_H
#define SUTUREOS_EVDEV_H

#include <stitch/types.h>

/* ---- Linux input ABI (uapi/linux/input-event-codes.h) -------------------- */
#define EV_SYN 0u
#define EV_KEY 1u
#define EV_REL 2u

#define SYN_REPORT 0u

#define KEY_ESC           1u
#define KEY_1             2u
#define KEY_0            11u
#define KEY_ENTER        28u
#define KEY_LEFTCTRL     29u
#define KEY_A            30u
#define KEY_Z            44u
#define KEY_LEFTSHIFT    42u
#define KEY_LEFTALT      56u
#define KEY_SPACE        57u
#define KEY_F1           59u
#define KEY_F10          68u
#define KEY_F11          87u
#define KEY_F12          88u
#define KEY_HOME        102u
#define KEY_UP          103u
#define KEY_PAGEUP      104u
#define KEY_LEFT        105u
#define KEY_RIGHT       106u
#define KEY_END         107u
#define KEY_DOWN        108u
#define KEY_PAGEDOWN    109u
#define KEY_INSERT      110u
#define KEY_DELETE      111u
#define KEY_RIGHTCTRL    97u
#define KEY_RIGHTALT    100u
#define KEY_KPENTER      96u

#define REL_X     0u
#define REL_Y     1u
#define REL_WHEEL 8u

#define BTN_LEFT   272u
#define BTN_RIGHT  273u
#define BTN_MIDDLE 274u

#define EV_VERSION 0x00010001u

#define EVIOCGVERSION 0x80044501u
/* EVIOCGNAME(len) = _IOC(_IOC_READ, 'E', 0x06, len): 0x80 <len:14> 45 06 */
#define EVIOCGNAME_BASE 0x4506u
#define EVIOCGID        0x80084502u

struct evdev_input_event {          /* 24 bytes, x86_64 */
    uint64_t sec;                   /* +0  */
    uint64_t usec;                  /* +8  */
    uint16_t type;                  /* +16 */
    uint16_t code;                  /* +18 */
    uint32_t value;                 /* +20 */
};

struct evdev_input_id {
    uint16_t bustype;               /* BUS_I8042 = 0x11 */
    uint16_t vendor;
    uint16_t product;
    uint16_t version;
};

#define EVDEV_BUSTYPE_I8042 0x11u

#define EVDEV_RING_SIZE 256         /* events kept for late/blocking readers */

/* ---- driver API (called by kernel/syscall/dev_io.c) ---------------------- */
void evdev_init(void);

/* One independent reader. Returns a handle index (>=0) or a negative errno. */
int  evdev_acquire(void);
void evdev_release(int handle);
/* Number of events this handle can read right now. */
int  evdev_readable(int handle);
/* Copies up to `max` events; returns the count (0 when nothing is pending). */
int  evdev_read(int handle, struct evdev_input_event *out, int max);
int  evdev_ioctl(uint64_t cmd, uint64_t arg);   /* 0 / -errno; arg = user VA */
int  evdev_poll(int handle);

/* Producers: the PS/2 (or USB-HID-injected) scancode stream and mouse packets. */
void evdev_push_scancode(uint8_t sc);
void evdev_push_mouse(int dx, int dy, int buttons, int wheel);

uint32_t evdev_dropped(void);       /* events lost because the ring overwrote */
int  evdev_openers(void);

#endif /* SUTUREOS_EVDEV_H */
