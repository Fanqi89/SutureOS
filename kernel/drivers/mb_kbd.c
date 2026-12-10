/* StitchOS module: PS/2 keyboard scancode decoder (mbos_ prefix)
 * Ported from: MandelbrotOS (C:\Users\fanqi\Desktop\自研操作系统\MandelbrotOS\src\kernel\kbd.c,
 *              C:\Users\fanqi\Desktop\自研操作系统\MandelbrotOS\src\include\kernel\kbd.h)
 * Original license: MPL-2.0 (file-level copyleft; this file remains under MPL-2.0 terms)
 * Changes:
 *   - mapndebounce()/handelescape() merged into one pure decoder
 *     mbos_kbd_decode(); the source's undefined fall-off-end returns (make
 *     codes with an empty map slot, e.g. caps) now return 0;
 *   - caps-lock case folding ADDED (source tracked no caps state): for
 *     letters caps XOR shift decides case, caps never affects symbols;
 *   - the E0 prefix now actually persists until the following byte (the
 *     source set E0ESC and cleared it again on the same 0xE0 byte because
 *     0xE0 has bit7 set, so the flag never survived);
 *   - kbdhandler()/irq_install_handler(1, ...) removed: this phase has no
 *     interrupts (kernel cli). Phase 2 wires it with
 *     moos_irq_register(33, ...) -> mbos_kbd_poll() (IRQ1 = vector 33);
 *   - gets()/malloc/printf echo and Ctrl-L cls() dropped (shell owns input);
 *   - keymaps copied verbatim from the source, only made const.
 */
#include "mb_kbd.h"
#include "mb_mouse.h"   /* mbos_mouse_feed_byte() */

#include <stitch/io.h>
#include <stitch/selftest.h>
#include <stitch/console.h>   /* console_printf (key diagnostics) */

/* ---- decoder state ---- */
static uint32_t kb_mode;      /* SHIFT | CTRL | ALT | E0ESC (MandelbrotOS) */
static bool     kb_caps;      /* StitchOS addition */

/* ---- scancode set 1 keymaps (verbatim from MandelbrotOS kbd.c) ---- */
static const char kb_map[128] = {
    0,
    0x1b, /* esc */
    '1', '2', '3', '4', '5', '6', '7', '8', '9', '0',
    '-', '=', '\b', '\t', 'q', 'w', 'e', 'r',
    't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    0, /* left ctrl */
    'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    0, /* left shift */
    '\\', 'z', 'x', 'c', 'v', 'b', 'n',
    'm', ',', '.', '/',
    0, /* right shift */
    '*',
    0,                            /* alt */
    ' ',                          /* space*/
    0,                            /* capslock */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, /* f1 ... f10 */
    0,                            /* num lock*/
    0,                            /* scroll Lock */
    0,                            /* home key */
    0,                            /* up arrow */
    0,                            /* page up */
    '-',
    0, /* left arrow */
    0,
    0, /* right arrow */
    '+',
    0, /* end key*/
    0, /* down arrow */
    0, /* page down */
    0, /* insert key */
    0, /* delete key */
    0, 0, 0,
    0, /* f11 key */
    0, /* f12 key */
    0, /* all other keys are undefined */
};

static const char kb_shift_map[128] = {
    0,
    0x1b, /* esc */
    '!', '@', '#', '$', '%', '^', '&', '*', '(', ')',
    '_', '+', '\b', '\t', 'Q', 'W', 'E', 'R',
    'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
    0, /* left control */
    'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '\"', '~',
    0, /* left shift */
    '|', 'Z', 'X', 'C', 'V', 'B', 'N',
    'M', '<', '>', '?',
    0, /* right shift */
    '*',
    0,                            /* alt */
    ' ',                          /* space bar */
    0,                            /* caps lock */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, /* f1 ... f10 */
    0,                            /* num lock*/
    0,                            /* scroll lock */
    0,                            /* home key */
    0,                            /* up arrow */
    0,                            /* page up */
    '-',
    0, /* left arrow */
    0,
    0, /* right arrow */
    '+',
    0, /* end key*/
    0, /* down arrow */
    0, /* page down */
    0, /* insert key */
    0, /* delete key */
    0, 0, 0,
    0, /* f11 key */
    0, /* f12 key */
    0, /* all other keys are undefined */
};

/* Source shift() helper: modifier mask carried by this scancode, 0 = none.
 * An E0-prefixed byte only re-maps ctrl/alt (extended 0x1D/0x38), exactly
 * like the source - extended shift bytes are ignored there too. */
static uint8_t mod_of(uint8_t sc)
{
    const uint8_t ch = (uint8_t)(sc & 0x7Fu);

    if (kb_mode & MBOS_KBD_E0ESC) {
        switch (ch) {
        case 0x1D: return MBOS_KBD_CTRL;
        case 0x38: return MBOS_KBD_ALT;
        default:   return 0;
        }
    }
    switch (ch) {
    case 0x2A:                     /* left shift  */
    case 0x36: return MBOS_KBD_SHIFT; /* right shift */
    case 0x1D: return MBOS_KBD_CTRL;
    case 0x38: return MBOS_KBD_ALT;
    default:   return 0;
    }
}

void mbos_kbd_init(void)
{
    kb_mode = 0;
    kb_caps = false;
}

/* ==================== decoded-scancode mirror ====================
 * The wl_keyboard event source (kernel/ipc/wl_server.c) needs the real key
 * stream, but mbos_kbd_poll() is the shell's / GUI's polling path and keeps its
 * exact semantics.  Every scancode is therefore *also* pushed into this ring,
 * and the Wayland server pops from it inside its own pump.  A full ring drops
 * the newest entry and only costs a Wayland event - never a shell/GUI key. */
static struct {
    uint8_t  sc;
    uint32_t tick;
} g_kbd_mirror[MBOS_KBD_MIRROR_SIZE];
static volatile uint32_t g_kbd_mirror_head;      /* producer */
static volatile uint32_t g_kbd_mirror_tail;      /* consumer */
static volatile uint32_t g_kbd_mirror_dropped;
extern volatile uint64_t g_tick_count;

static void mirror_push(uint8_t sc)
{
    const uint32_t head = g_kbd_mirror_head;
    const uint32_t next = (head + 1u) % MBOS_KBD_MIRROR_SIZE;

    if (next == g_kbd_mirror_tail) {             /* full: drop the newest */
        g_kbd_mirror_dropped++;
        return;
    }
    g_kbd_mirror[head].sc = sc;
    g_kbd_mirror[head].tick = (uint32_t)g_tick_count;
    g_kbd_mirror_head = next;
}

void mbos_kbd_mirror_reset(void)
{
    g_kbd_mirror_head = 0;
    g_kbd_mirror_tail = 0;
    g_kbd_mirror_dropped = 0;
}

int mbos_kbd_mirror_pop(uint8_t *sc, uint32_t *tick)
{
    const uint32_t tail = g_kbd_mirror_tail;

    if (tail == g_kbd_mirror_head) return 0;
    if (sc) *sc = g_kbd_mirror[tail].sc;
    if (tick) *tick = g_kbd_mirror[tail].tick;
    g_kbd_mirror_tail = (tail + 1u) % MBOS_KBD_MIRROR_SIZE;
    return 1;
}

uint32_t mbos_kbd_mirror_dropped(void)
{
    return g_kbd_mirror_dropped;
}

uint32_t mbos_kbd_mod_state(void)
{
    uint32_t m = kb_mode & (MBOS_KBD_SHIFT | MBOS_KBD_CTRL | MBOS_KBD_ALT);

    if (kb_caps) m |= MBOS_KBD_CAPS_BIT;
    return m;
}

/* ==================== injected (USB HID) scancodes ====================
 * Dedicated single-producer/single-consumer ring in front of the 8042 poll.
 * Producers: the USB HID class driver (one of two controllers, never both at
 * once). Consumers: console_getc()/shell_kbd_fill(), the GUI runners, and the
 * wl_keyboard mirror (indirectly, through mbos_kbd_decode()). */
static uint8_t g_inject[MBOS_KBD_INJECT_SIZE];
static volatile uint32_t g_inject_head;      /* producer */
static volatile uint32_t g_inject_tail;      /* consumer */
static volatile uint32_t g_inject_dropped;

void mbos_kbd_inject_scancode(uint8_t sc)
{
    const uint32_t head = g_inject_head;
    const uint32_t next = (head + 1u) % MBOS_KBD_INJECT_SIZE;

    if (next == g_inject_tail) {                 /* full: drop the newest */
        g_inject_dropped++;
        return;
    }
    g_inject[head] = sc;
    g_inject_head = next;
}

uint32_t mbos_kbd_inject_dropped(void)
{
    return g_inject_dropped;
}

int mbos_kbd_decode(uint8_t scancode)
{
    const uint8_t sc = scancode;
    uint8_t mod;
    char base, shifted;

    /* Mirror first: every byte the decoder sees (make and break) is published
     * to the Wayland input ring as well.  Nothing below changes. */
    mirror_push(sc);

    /* E0 prefix: remember it for the next byte, produce nothing */
    if (MBOS_KBD_IS_ESCAPE(sc)) {
        kb_mode |= MBOS_KBD_E0ESC;
        return 0;
    }

    /* modifier make/break updates state only (source shift() path) */
    mod = mod_of(sc);
    if (mod != 0) {
        if (MBOS_KBD_IS_RELEASE(sc))
            kb_mode &= ~mod;
        else
            kb_mode |= mod;
        kb_mode &= ~MBOS_KBD_E0ESC;      /* one byte consumed after E0 */
        return 0;
    }

    /* caps lock: toggle on make, ignore the break (StitchOS addition) */
    if ((sc & 0x7Fu) == MBOS_KBD_CAPS) {
        if (!MBOS_KBD_IS_RELEASE(sc))
            kb_caps = !kb_caps;
        kb_mode &= ~MBOS_KBD_E0ESC;
        return 0;
    }

    /* break codes never produce characters */
    if (MBOS_KBD_IS_RELEASE(sc)) {
        kb_mode &= ~MBOS_KBD_E0ESC;
        return 0;
    }
    kb_mode &= ~MBOS_KBD_E0ESC;

    base   = kb_map[sc & 0x7Fu];
    shifted = kb_shift_map[sc & 0x7Fu];
    if (base == 0)
        return 0;                       /* unmapped make code */

    /* case folding: letters use caps XOR shift, everything else shift only */
    {
        bool shift_on = (kb_mode & MBOS_KBD_SHIFT) != 0;

        /* v0.66: Ctrl+<letter> becomes the classic ASCII control code (Ctrl+Z =
         * 0x1A, Ctrl+Y = 0x19, Ctrl+S = 0x13). Decoding it here is race-free: a
         * consumer that only sampled the modifier mask a frame later would see
         * Ctrl already released (both edges arrive in the same burst). */
        if ((kb_mode & MBOS_KBD_CTRL) != 0 && base >= 'a' && base <= 'z') {
            int code = (int)(unsigned char)(base & 0x1f);

            /* v0.67: Ctrl+Shift+<letter> keeps its own code (0x80 | control) so
             * Ctrl+Shift+Z can mean "redo" next to Ctrl+Z. */
            if ((kb_mode & MBOS_KBD_SHIFT) != 0)
                code |= 0x80;
            return code;
        }
        if (base >= 'a' && base <= 'z')
            shift_on = shift_on != kb_caps;
        return (int)(unsigned char)(shift_on ? shifted : base);
    }
}

/* ==================== IRQ1 bookkeeping ====================
 * IRQ1 is now actually delivered (the IOAPIC routes the 8259 cascade as ExtINT),
 * but measurements on this machine show it stops after ~2 interrupts, and - more
 * importantly - having the handler read the 8042 races the polled reader: the
 * shell can pass the output-buffer-full test and then lose the byte to the
 * interrupt (measured: a 27-character shell command arrived as 18 characters,
 * i.e. WORSE than pure polling). So the handler only *counts* the interrupt and
 * the single consumer of 0x60 stays the polling path. The counters keep the
 * delivery state visible through `kbdstat`. */
static volatile uint32_t g_kbd_irqs, g_kbd_drops;
static volatile int      g_kbd_irq_on;      /* 1 = the 8042 asserts IRQ1 */

void mbos_kbd_irq_handler(void)
{
    g_kbd_irqs++;
    /* Intentionally does NOT read 0x60: see the comment above. */
}

uint32_t mbos_kbd_irq_count(void)  { return g_kbd_irqs; }
uint32_t mbos_kbd_dropped_count(void) { return g_kbd_drops; }

/* Ask the 8042 to assert IRQ1 (configuration byte bit 0). Every wait is
 * bounded: the controller may be absent on an exotic machine. */
void mbos_kbd_enable_irq(void)
{
    uint32_t spins;
    uint8_t  cfg;

    /* Flush anything already sitting in the output buffer first, so the first
     * interrupt does not carry a stale byte. */
    for (spins = 0; spins < 100000u; spins++) {
        if ((inb(MBOS_KBD_STAT) & MBOS_KBD_STAT_OBF) == 0)
            break;
        (void)inb(MBOS_KBD_DATA);
    }

    /* Command 0x20: read the configuration byte. */
    for (spins = 0; spins < 100000u; spins++)
        if ((inb(MBOS_KBD_STAT) & 0x02u) == 0) break;
    outb(MBOS_KBD_CMD, 0x20);
    for (spins = 0; spins < 100000u; spins++)
        if ((inb(MBOS_KBD_STAT) & MBOS_KBD_STAT_OBF) != 0) break;
    if ((inb(MBOS_KBD_STAT) & MBOS_KBD_STAT_OBF) == 0)
        return;                                  /* no 8042: stay polled */
    cfg = inb(MBOS_KBD_DATA);

    cfg |= 0x01u;                                /* enable IRQ1            */
    cfg &= (uint8_t)~0x10u;                      /* enable the keyboard clk */

    /* Command 0x60: write the configuration byte back. */
    for (spins = 0; spins < 100000u; spins++)
        if ((inb(MBOS_KBD_STAT) & 0x02u) == 0) break;
    outb(MBOS_KBD_CMD, 0x60);
    for (spins = 0; spins < 100000u; spins++)
        if ((inb(MBOS_KBD_STAT) & 0x02u) == 0) break;
    outb(MBOS_KBD_DATA, cfg);

    /* Record that IRQ1 is enabled (diagnostics only: the polling path remains
     * the single consumer of 0x60 - see the handler comment). */
    g_kbd_irq_on = 1;
}

int mbos_kbd_poll(void)
{
    /* Single consumer of 0x60 for the KEYBOARD: the polling path (see the IRQ1
     * comment above - the handler must not read the port, it only counts).
     *
     * The 8042 output buffer is SHARED with the PS/2 mouse: status bit 5 says
     * the byte came from the aux port. Such a byte must still be READ here and
     * handed to the mouse driver - if it is left in the buffer the buffer stays
     * full forever, the keyboard byte behind it can never be read and typing
     * dies (observed: the first character after boot was swallowed, and typing
     * only recovered when an IRQ1 handler happened to read the aux byte as if it
     * were a scancode). So: drain aux bytes into the mouse, return only
     * scancodes. */
    /* Injected (USB HID) bytes come first: a machine whose only keyboard is
     * USB has nothing on the PS/2 port, and this keeps the injected stream and
     * the hardware stream strictly ordered for the decoder. */
    {
        const uint32_t tail = g_inject_tail;
        if (tail != g_inject_head) {
            const uint8_t sc = g_inject[tail];
            g_inject_tail = (tail + 1u) % MBOS_KBD_INJECT_SIZE;
            return (int)sc;
        }
    }

    for (int guard = 0; guard < 16; guard++) {
        const uint8_t st = inb(MBOS_KBD_STAT);
        if ((st & MBOS_KBD_STAT_OBF) == 0)
            return -1;                  /* nothing to read */
        if ((st & 0x20u) != 0) {
            /* aux (mouse) byte: consume it so the buffer drains, and let the
             * mouse driver decode it out of band */
            mbos_mouse_feed_byte(inb(MBOS_KBD_DATA));
            continue;
        }
        return (int)inb(MBOS_KBD_DATA);
    }
    return -1;                          /* pathological flood: nothing for us */
}

/* ---- key-delivery diagnostics ----
 * "the GUI ignores my keys" has two very different causes: the byte never
 * reaches the poller, or it is decoded to 0 and dropped. Logging the first few
 * (raw scancode, decoded char) pairs tells them apart from the serial log. */
static uint32_t g_key_log_count;

void mbos_kbd_key_log_note(int sc, int ch)
{
    if (g_key_log_count >= 12) {
        return;
    }
    g_key_log_count++;
    console_printf("[kbd] key #%u sc=0x%x ch=0x%x\n",
                   (uint64_t)g_key_log_count, (uint64_t)(uint32_t)sc,
                   (uint64_t)(uint32_t)ch);
}

uint32_t mbos_kbd_key_log_count(void) { return g_key_log_count; }

uint32_t mbos_kbd_fallback_count(void) { return g_kbd_drops; }
int      mbos_kbd_irq_active(void)     { return g_kbd_irq_on; }

/* ==================== self test ==================== */
/* Synthetic scancode sequences only - no hardware, no IRQ (kernel is cli).
 * Source irq handler idea kept for phase 2: irq_install_handler(1, kbdhandler)
 * becomes moos_irq_register(33, handler) with the handler calling
 * mbos_kbd_poll() + mbos_kbd_decode(). */
void st_mbos_kbd_test(void)
{
    bool ok = true;

    mbos_kbd_init();

    /* 1) 'A' key (set1 0x1E make, 0x9E break) decodes to 'a'; break is silent */
    ok = ok && (mbos_kbd_decode(0x1E) == 'a');
    ok = ok && (mbos_kbd_decode(0x9E) == 0);

    /* 2) hold left shift + 'A' -> 'A'; releasing shift restores 'a' */
    ok = ok && (mbos_kbd_decode(0x2A) == 0);     /* LShift make  */
    ok = ok && (mbos_kbd_decode(0x1E) == 'A');
    ok = ok && (mbos_kbd_decode(0x9E) == 0);     /* 'A' break silent */
    ok = ok && (mbos_kbd_decode(0xAA) == 0);     /* LShift break */
    ok = ok && (mbos_kbd_decode(0x1E) == 'a');

    /* 3) caps on: letter keys upper-case even without shift ... */
    ok = ok && (mbos_kbd_decode(0x3A) == 0);     /* caps make toggles on */
    ok = ok && (mbos_kbd_decode(0xBA) == 0);     /* caps break: no toggle, no char */
    ok = ok && (mbos_kbd_decode(0x1E) == 'A');
    ok = ok && (mbos_kbd_decode(0x1E) == 'A');   /* still on (no autorepeat toggle) */
    /*    ... shift + caps flips letters back, symbols stay shifted */
    ok = ok && (mbos_kbd_decode(0x2A) == 0);
    ok = ok && (mbos_kbd_decode(0x1E) == 'a');
    ok = ok && (mbos_kbd_decode(0x02) == '!');   /* symbol keys ignore caps (still shifted) */
    ok = ok && (mbos_kbd_decode(0xAA) == 0);
    ok = ok && (mbos_kbd_decode(0x3A) == 0);     /* caps make toggles off */
    ok = ok && (mbos_kbd_decode(0x1E) == 'a');

    /* 4) break codes never produce characters (fresh state) */
    mbos_kbd_init();
    ok = ok && (mbos_kbd_decode(0x9E) == 0);
    ok = ok && (mbos_kbd_decode(0xAA) == 0);
    ok = ok && (mbos_kbd_decode(0xBA) == 0);
    ok = ok && (mbos_kbd_decode(0x1E) == 'a');   /* still decodes after breaks */

    /* 5) USB HID injection: a queued set-1 byte is what the PS/2 poll returns
     *    next, so the shell/GUI/wl_keyboard path cannot tell the two sources
     *    apart. (The line is idle at boot, so this cannot steal a real key.) */
    mbos_kbd_init();
    {
        int drained = 0;
        while (mbos_kbd_poll() >= 0 && drained++ < 64) { }
    }
    mbos_kbd_inject_scancode(0xE0);
    mbos_kbd_inject_scancode(0x48);
    mbos_kbd_inject_scancode(0xE0);
    mbos_kbd_inject_scancode(0xC8);
    ok = ok && (mbos_kbd_poll() == 0xE0);
    ok = ok && (mbos_kbd_poll() == 0x48);
    ok = ok && (mbos_kbd_poll() == 0xE0);
    ok = ok && (mbos_kbd_poll() == 0xC8);

    st_run("mandelbrot_kbd", ok);
}
