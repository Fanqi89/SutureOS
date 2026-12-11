/* SutureOS W3: /dev/input/event0. See evdev.h for the ABI contract.
 *
 * Written for SutureOS (GPL-3.0) against the Linux evdev ABI as documented in
 * docs/kernel-userland-split.md §4.3.  The PS/2 set-1 -> Linux keycode table is
 * the published atkbd mapping (input-event-codes.h values); no kernel code was
 * copied.
 *
 * Design notes that matter:
 *  - ONE global ring + one monotonic sequence counter, and every opener keeps its
 *    own cursor.  A ring slot can therefore be overwritten by a later producer;
 *    a reader whose cursor fell behind by more than the ring size skips forward
 *    and counts the loss (evdev_dropped), which is exactly the "overflow drops
 *    the oldest and counts it" rule from the contract.
 *  - An opener only sees events produced AFTER it opened (cursor starts at the
 *    current head), like a real evdev node.
 *  - The producers are pure sinks: mb_kbd/mb_mouse call into this file and their
 *    own return values/state are unchanged, so the GUI and shell keep behaving
 *    exactly as before (the frozen boot presentation and the input gates depend
 *    on that).
 */
#include "evdev.h"

#include <stitch/console.h>
#include <stitch/string.h>

#include "time_source.h"   /* monotonic ns for struct input_event timestamps */
#include "el0_validate.h"  /* el0_ptr_ok: the ioctl argument is a user VA */

#define EFAULT_ 14
#define EINVAL_ 22
#define ENODEV_ 19
#define ENOMEM_ 12
#define ENOTTY_ 25

#define EVDEV_MAX_OPENERS 4

struct evdev_opener {
    int      used;
    uint32_t cursor;        /* sequence number of the next event to read */
};

static struct evdev_input_event g_ring[EVDEV_RING_SIZE];
static uint32_t g_head;                 /* total events produced (seq of next) */
static uint32_t g_dropped;
static struct evdev_opener g_openers[EVDEV_MAX_OPENERS];

/* decoder state for the scancode stream */
static int g_extended;                  /* saw E0: next byte is extended */
static int g_buttons;                   /* last mouse button mask (edges) */

/* ===================== Linux atkbd set-1 keymap ========================== */
/* The tables are built in evdev_build_keymap() from explicit indices: scancode
 * 0x00 is "no key", the break code of scancode N is N|0x80, and E0-prefixed
 * keys have their own table.  A table literal was avoided on purpose - it is
 * very easy to hide an off-by-one in one, and a reader cannot verify it. */
static uint16_t g_km[128];

/* Extended (E0-prefixed) codes. */
static uint16_t g_km_e0[128];

static void evdev_build_keymap(void)
{
    memset(g_km, 0, sizeof(g_km));
    memset(g_km_e0, 0, sizeof(g_km_e0));

    /* row 1: esc + F1..F10 are set further down (0x3B..0x44) */
    g_km[0x01] = KEY_ESC;
    g_km[0x02] = KEY_1; g_km[0x03] = 3;  g_km[0x04] = 4;  g_km[0x05] = 5;
    g_km[0x06] = 6;     g_km[0x07] = 7;  g_km[0x08] = 8;  g_km[0x09] = 9;
    g_km[0x0A] = 10;    g_km[0x0B] = KEY_0;  g_km[0x0C] = 12; g_km[0x0D] = 13;
    g_km[0x0E] = 14;    g_km[0x0F] = 15;
    g_km[0x10] = 16; g_km[0x11] = 17; g_km[0x12] = 18; g_km[0x13] = 19;
    g_km[0x14] = 20; g_km[0x15] = 21; g_km[0x16] = 22; g_km[0x17] = 23;
    g_km[0x18] = 24; g_km[0x19] = 25; g_km[0x1A] = 26; g_km[0x1B] = 27;
    g_km[0x1C] = KEY_ENTER;
    g_km[0x1D] = KEY_LEFTCTRL;
    g_km[0x1E] = KEY_A;  g_km[0x1F] = 31; g_km[0x20] = 32; g_km[0x21] = 33;
    g_km[0x22] = 34;     g_km[0x23] = 35; g_km[0x24] = 36; g_km[0x25] = 37;
    g_km[0x26] = 38;     g_km[0x27] = 39; g_km[0x28] = 40; g_km[0x29] = 41;
    g_km[0x2A] = KEY_LEFTSHIFT;
    g_km[0x2B] = 43;     g_km[0x2C] = KEY_Z; g_km[0x2D] = 45; g_km[0x2E] = 46;
    g_km[0x2F] = 47;     g_km[0x30] = 48; g_km[0x31] = 49; g_km[0x32] = 50;
    g_km[0x33] = 51;     g_km[0x34] = 52; g_km[0x35] = 53;
    g_km[0x36] = 54;     g_km[0x37] = 55; g_km[0x38] = KEY_LEFTALT;
    g_km[0x39] = KEY_SPACE;
    g_km[0x3A] = 58;                     /* capslock */
    g_km[0x3B] = KEY_F1;  g_km[0x3C] = 60; g_km[0x3D] = 61; g_km[0x3E] = 62;
    g_km[0x3F] = 63;      g_km[0x40] = 64; g_km[0x41] = 65; g_km[0x42] = 66;
    g_km[0x43] = 67;      g_km[0x44] = KEY_F10;
    g_km[0x45] = 69; g_km[0x46] = 70;    /* numlock / scrolllock */
    g_km[0x47] = 71; g_km[0x48] = 72; g_km[0x49] = 73; g_km[0x4A] = 74;
    g_km[0x4B] = 75; g_km[0x4C] = 76; g_km[0x4D] = 77; g_km[0x4E] = 78;
    g_km[0x4F] = 79; g_km[0x50] = 80; g_km[0x51] = 81; g_km[0x52] = 82;
    g_km[0x53] = 83;
    g_km[0x57] = KEY_F11; g_km[0x58] = KEY_F12;

    /* E0-prefixed (navigation cluster, right-side modifiers, keypad) */
    g_km_e0[0x1C] = KEY_KPENTER;
    g_km_e0[0x1D] = KEY_RIGHTCTRL;
    g_km_e0[0x35] = 98;                  /* KP slash */
    g_km_e0[0x38] = KEY_RIGHTALT;
    g_km_e0[0x47] = KEY_HOME;
    g_km_e0[0x48] = KEY_UP;
    g_km_e0[0x49] = KEY_PAGEUP;
    g_km_e0[0x4B] = KEY_LEFT;
    g_km_e0[0x4D] = KEY_RIGHT;
    g_km_e0[0x4F] = KEY_END;
    g_km_e0[0x50] = KEY_DOWN;
    g_km_e0[0x51] = KEY_PAGEDOWN;
    g_km_e0[0x52] = KEY_INSERT;
    g_km_e0[0x53] = KEY_DELETE;
}

/* ===================== ring ============================================== */
static void evdev_push(uint16_t type, uint16_t code, int32_t value)
{
    const uint64_t now = time_source_now_ns();
    struct evdev_input_event *e = &g_ring[g_head % EVDEV_RING_SIZE];

    e->sec = now / 1000000000ull;
    e->usec = (now % 1000000000ull) / 1000ull;
    e->type = type;
    e->code = code;
    e->value = (uint32_t)value;
    g_head++;
    /* If the write pointer overtook a reader's cursor, that reader lost events;
     * it notices (head - cursor > RING) and counts them when it next reads. */
}

static void evdev_syn(void)
{
    evdev_push(EV_SYN, SYN_REPORT, 0);
}

uint32_t evdev_dropped(void)
{
    return g_dropped;
}

int evdev_openers(void)
{
    int i, n = 0;
    for (i = 0; i < EVDEV_MAX_OPENERS; i++) if (g_openers[i].used) n++;
    return n;
}

int evdev_acquire(void)
{
    int i;

    for (i = 0; i < EVDEV_MAX_OPENERS; i++) {
        if (!g_openers[i].used) {
            g_openers[i].used = 1;
            g_openers[i].cursor = g_head;   /* only events from now on */
            return i;
        }
    }
    return -ENOMEM_;
}

void evdev_release(int handle)
{
    if (handle < 0 || handle >= EVDEV_MAX_OPENERS) return;
    g_openers[handle].used = 0;
}

int evdev_readable(int handle)
{
    if (handle < 0 || handle >= EVDEV_MAX_OPENERS) return 0;
    if (!g_openers[handle].used) return 0;
    return (g_head - g_openers[handle].cursor) != 0;
}

int evdev_read(int handle, struct evdev_input_event *out, int max)
{
    struct evdev_opener *o;
    uint32_t avail;
    int n = 0;

    if (handle < 0 || handle >= EVDEV_MAX_OPENERS) return -EINVAL_;
    o = &g_openers[handle];
    if (!o->used) return -EINVAL_;
    if (max <= 0) return -EINVAL_;

    if ((uint32_t)(g_head - o->cursor) > EVDEV_RING_SIZE) {
        /* This reader fell behind the ring: the oldest events are gone. */
        const uint32_t lost = (g_head - o->cursor) - EVDEV_RING_SIZE;
        g_dropped += lost;
        o->cursor = g_head - EVDEV_RING_SIZE;
    }
    avail = g_head - o->cursor;
    while (avail != 0 && n < max) {
        out[n++] = g_ring[o->cursor % EVDEV_RING_SIZE];
        o->cursor++;
        avail--;
    }
    return n;
}

/* ===================== producers ========================================= */
void evdev_push_scancode(uint8_t sc)
{
    uint16_t code;
    int release;

    if (sc == 0xE0u) {                /* extended prefix: the next byte decides */
        g_extended = 1;
        return;
    }
    release = (sc & 0x80u) != 0;
    if (g_extended) {
        g_extended = 0;
        code = g_km_e0[sc & 0x7Fu];
    } else {
        code = g_km[sc & 0x7Fu];
    }
    if (code == 0) return;            /* unmapped (e.g. Pause, print screen) */

    evdev_push(EV_KEY, code, release ? 0 : 1);
    evdev_syn();
}

void evdev_push_mouse(int dx, int dy, int buttons, int wheel)
{
    const int changed = buttons != g_buttons;
    const int pressed = buttons & ~g_buttons;
    const int released = ~buttons & g_buttons & 0x07;

    if (dx != 0) evdev_push(EV_REL, REL_X, dx);
    if (dy != 0) evdev_push(EV_REL, REL_Y, dy);
    if (wheel != 0) evdev_push(EV_REL, REL_WHEEL, wheel);
    if (pressed & 0x01) evdev_push(EV_KEY, BTN_LEFT, 1);
    if (released & 0x01) evdev_push(EV_KEY, BTN_LEFT, 0);
    if (pressed & 0x02) evdev_push(EV_KEY, BTN_RIGHT, 1);
    if (released & 0x02) evdev_push(EV_KEY, BTN_RIGHT, 0);
    if (pressed & 0x04) evdev_push(EV_KEY, BTN_MIDDLE, 1);
    if (released & 0x04) evdev_push(EV_KEY, BTN_MIDDLE, 0);
    g_buttons = buttons;

    /* One packet per report: SYN_REPORT closes it even when nothing changed
     * (a pure SYN-only packet is legal and keeps the framing observable). */
    if (dx != 0 || dy != 0 || wheel != 0 || changed) evdev_syn();
}

/* ===================== ioctl ============================================= */
static const char *
evdev_name(void)
{
    return "SutureOS PS/2 keyboard+mouse";
}

int evdev_ioctl(uint64_t cmd, uint64_t arg64)
{
    void *arg = (void *)(uintptr_t)arg64;

    if (cmd == EVIOCGVERSION) {
        const uint32_t version = EV_VERSION;
        if (!arg || !el0_ptr_ok(arg64, sizeof(version))) return -EFAULT_;
        memcpy(arg, &version, sizeof(version));
        return 0;
    }
    if ((cmd & 0xFFFFu) == EVIOCGNAME_BASE && (cmd & 0x80000000u) != 0) {
        const uint32_t size = (uint32_t)((cmd >> 16) & 0x3FFFu);
        const char *name = evdev_name();
        uint32_t n = 0;
        if (!arg || size == 0 || !el0_ptr_ok(arg64, size)) return -EFAULT_;
        while (name[n] != '\0' && n + 1u < size) { ((char *)arg)[n] = name[n]; n++; }
        ((char *)arg)[n] = '\0';
        /* dev_io_ioctl's contract on main is "0 = success, != 0 = -errno", so the
         * byte count cannot be returned here (unlike Linux's ioctl return). */
        return 0;
    }
    if (cmd == EVIOCGID) {
        struct evdev_input_id id;
        if (!arg || !el0_ptr_ok(arg64, sizeof(id))) return -EFAULT_;
        id.bustype = EVDEV_BUSTYPE_I8042;
        id.vendor = 0x0002;              /* "SutureOS" test vendor id */
        id.product = 0x0001;
        id.version = 0x0100;
        memcpy(arg, &id, sizeof(id));
        return 0;
    }
    return -ENOTTY_;
}

int evdev_poll(int handle)
{
    return evdev_readable(handle) ? 0x0001 : 0;   /* POLLIN */
}

void evdev_init(void)
{
    memset(g_openers, 0, sizeof(g_openers));
    memset(g_ring, 0, sizeof(g_ring));
    g_head = 0;
    g_dropped = 0;
    g_extended = 0;
    g_buttons = 0;
    evdev_build_keymap();
}
